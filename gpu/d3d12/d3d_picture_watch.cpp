// (longshot) Nine texels of the 3D scene, of it upscaled and of the picture shown, copied into a buffer the CPU reads once the GPU is
// past them: ten times a second, 27 copies of one texel. What they say, and when the log is told: d3d_picture_watch.h.
// RX_D3D12_PICTURE_WATCH=0: off.
#include "d3d_picture_watch.h"

#include <optional>
#include <algorithm>
#include <cmath>
#include <utility>

#include "d3d_draw.h"
#include "d3d_internal.h"

namespace d3d {
namespace {

constexpr int64_t kEvery = 100'000'000;                               // (ns)
constexpr int64_t kWatchEvery = 2'000'000'000;                        // (PictureWatch's looks: what stays, not a flash)
constexpr uint32_t kPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;       // (a row's: 256)
constexpr uint32_t kStep = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;    // (from one texel's place to the next: 512)
constexpr int kRounds = 3;                                            // (looks the GPU may not be past yet)
constexpr uint32_t kRoundBytes = kStep * kLooks * kPlaces;

struct Round {
    TexelKind kinds[kPlaces]{};
    uint64_t value = 0;   // (0: free)
    int64_t present = 0, ns = 0;
    std::string left;     // (what was left out since the look before)
    std::optional<float> exposure;   // (the game's own, its last pass's: how much it brightens the scene; none: not drawn)
    bool cut = false;     // (pools_read_short)
};
struct Watch {
    Ref<ID3D12Resource> buffer;
    const uint8_t* seen = nullptr;
    bool off = false, due = false;
    int64_t last = 0, watched = 0;
    Round open, rounds[kRounds];
    int at = 0;   // (the round the open look's texels go to)
    PictureWatch log;
    std::optional<float> exposure;   // (the last one with a picture)
    FlashWatch flash;
};
Watch& watch() {
    static Watch& w = *new Watch;   // (never destroyed, as the device)
    return w;
}

bool ready(Watch& w) {
    if (w.off || w.seen) return !w.off;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = (UINT64)kRoundBytes * kRounds, bd.Height = 1, bd.DepthOrArraySize = 1, bd.MipLevels = 1, bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* p = nullptr;
    // (a diagnostic: refused, it is off, and nothing else asks why)
    if (FAILED(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                IID_PPV_ARGS(w.buffer.put()))) ||
        FAILED(w.buffer->Map(0, nullptr, &p)) || !p) {
        w.buffer.reset();
        return w.off = true, false;
    }
    name_object(w.buffer.get(), "the looks at the picture");
    w.seen = static_cast<const uint8_t*>(p);
    return true;
}

TexelKind kind_of(const Target& t) {
    switch (t.format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return TexelKind::rgba8;
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return TexelKind::bgra8;
    case DXGI_FORMAT_R10G10B10A2_UNORM: return TexelKind::rgb10a2;
    case DXGI_FORMAT_R11G11B10_FLOAT: return t.e5 ? TexelKind::rgb9e5 : TexelKind::r11g11b10f;   // (e5: the bits a shader stored)
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return TexelKind::rgba16f;
    default: return TexelKind::none;
    }
}

void take(Place place, Target* t, uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
    Watch& w = watch();
    if (!t || !t->res || t->depth || std::max(t->d.samples, 1) > 1 || width < 3 || height < 3) return;
    const TexelKind k = kind_of(*t);
    ID3D12GraphicsCommandList* c = k == TexelKind::none ? nullptr : cmd();
    if (!c) return;
    target_state(t, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
    to.pResource = w.buffer.get(), to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint.Footprint = {t->format, 1, 1, 1, kPitch};
    from.pResource = t->res.get(), from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    for (uint32_t i = 0; i < kLooks; i++) {
        const uint32_t px = x + width * (2 * (i % 3) + 1) / 6, py = y + height * (2 * (i / 3) + 1) / 6;
        to.PlacedFootprint.Offset = (UINT64)kRoundBytes * (uint32_t)w.at + kStep * (kLooks * (uint32_t)place + i);
        const D3D12_BOX box{px, py, 0, px + 1, py + 1, 1};
        c->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
    }
    list_copied();
    w.open.kinds[(size_t)place] = k;
}

void take_whole(Place place, Target* t) {
    if (!t || !t->res) return;
    const D3D12_RESOURCE_DESC rd = desc_of(t->res.get());
    take(place, t, 0, 0, (uint32_t)rd.Width, rd.Height);
}

bool looking() { return watch().due && !dev.lost; }

/// What a white picture can come from: the game's exposure gone wrong, or light read as 0 past a pool's part (pool_widen)
std::string causes(std::optional<float> now, std::optional<float> before, bool cut) {
    const auto said = [](std::optional<float> v) -> std::string {
        if (!v) return "not known";
        if (std::isnan(*v)) return "not a number";   // (kept from picture to picture, it makes each one after it white)
        char b[32];
        snprintf(b, sizeof b, "%.3g", (double)*v);
        return b;
    };
    return "; the game's exposure is " + said(now) + ", and was " + said(before) + " with a picture" +
           (cut ? "; what shaders read through a pointer is cut short (no room for a pool's parts as one)" : "");
}

}  // namespace

void picture_watch_scene(const nvn_tex& scene, const nvn_tex& upscaled) {
    if (!looking()) return;
    take_whole(Place::scene, target_held(&scene));
    take_whole(Place::upscaled, target_held(&upscaled));
}

bool picture_watch_looks() { return looking(); }
void picture_watch_exposure(float exposure) { watch().open.exposure = exposure; }

void picture_watch_shown(Target* src, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (looking()) take(Place::shown, src, x, y, w, h);
}

void picture_watch_present(int64_t number, uint64_t value) {
    static const bool on = env_int("RX_D3D12_PICTURE_WATCH", 1) != 0;
    if (!on || dev.lost || !dev.fence) return;
    Watch& w = watch();
    if (w.due) {
        w.due = false;
        w.open.value = value, w.open.present = number, w.open.ns = work_clock(), w.open.left = left_out_lately(), w.open.cut = pools_read_short();
        w.rounds[w.at] = std::move(w.open), w.open = {};
        w.at = (w.at + 1) % kRounds;
    }
    const uint64_t done = dev.fence->GetCompletedValue();
    for (int i = 0; i < kRounds; i++) {   // (the oldest first)
        const int r = (w.at + i) % kRounds;
        Round& one = w.rounds[r];
        if (!one.value || one.value > done) continue;
        Looks looks;
        for (size_t p = 0; p < kPlaces; p++) {
            if (one.kinds[p] == TexelKind::none) continue;
            std::array<Texel, kLooks> t;
            for (size_t j = 0; j < kLooks; j++) t[j] = texel_of(one.kinds[p], w.seen + kRoundBytes * (size_t)r + kStep * (kLooks * p + j));
            looks[p] = look_of(t);
        }
        const Round was = std::exchange(one, {});
        if (const std::string line = w.flash.saw(looks[(size_t)Place::scene], looks[(size_t)Place::shown], was.present, was.ns, was.left); !line.empty())
            logf("d3d12: %s", line.c_str());
        if (was.ns - w.watched < kWatchEvery) continue;
        w.watched = was.ns;
        const Seen shown = looks[(size_t)Place::shown].seen;
        if (const std::string line = w.log.saw(looks, was.present); !line.empty())
            logf("d3d12: %s%s", line.c_str(), shown == Seen::white ? causes(was.exposure, w.exposure, was.cut).c_str() : "");
        if (shown == Seen::picture && was.exposure) w.exposure = was.exposure;
    }
    // (the next frame is looked at once a tenth of a second is over and a round is free)
    if (const int64_t now = work_clock(); now - w.last >= kEvery && !w.rounds[w.at].value && ready(w)) w.last = now, w.due = true;
}

}  // namespace d3d
