// (longshot) Recording the game's picture on the console: the row Record gameplay (game/mods/gameplay/mod.toml). Thirty times a second
// the picture shown, with the mods' output effects and without the menu, is made 1280x720 NV12 by a pass (shaders/record_nv12.comp) and
// copied into a buffer the CPU reads; a present or two later the app gets it (LongshotRecord, xbox/app/recorder.h) and makes the video
// with the sound it plays. Nothing waits: with no buffer free, or no room in the app, that picture is left out. The image and the buffers
// (7 MB) are there only while it records. doc: docs/d3d12.md section 10
#include "d3d_record.h"

#include <array>
#include <cstdio>

#include "d3d_pass_image.h"
#include "d3d_record_rules.h"
#include "d3d_ui_paint.h"
#include "shaders/record_nv12_comp_spv.h"

namespace d3d {
namespace {

using namespace longshot_record;
static_assert(kWidth % 256 == 0, "the image's rows are the buffer's: Direct3D's pitch is a multiple of 256");

constexpr int kBuffers = 3;
constexpr uint32_t kTexels = kWidth / 4, kRows = kHeight * 3 / 2;
constexpr int64_t kSecond = 1'000'000'000;

RecordPace pace;
RecordRow row;
RecordMemory memory;
RecordRing<kBuffers> ring;
Ref<ID3D12Resource>& buffer(int i) {   // (never destroyed, as the device)
    static auto& b = *new std::array<Ref<ID3D12Resource>, kBuffers>;
    return b[(size_t)i];
}
int64_t taken_at[kBuffers];
pass_image::Image& image = *new pass_image::Image;
pass_image::Image& shown_copy = *new pass_image::Image;   // (the picture of the output effects: the swapchain's buffers are read by no shader)
uint64_t copy_due = 0;                                    // (the fence's value the two images were last used at)
int64_t started = 0, said_at = 0;
const char* said = nullptr;
int left_out = 0;

int app(int what, const Picture* p = nullptr) {
    using Record = int(WINAPI*)(int, const Picture*);
    static const Record ask = [] {
        HMODULE m = LoadLibraryA("dcomp.dll");   // (the console app's; a PC's own has no such export)
        return m ? reinterpret_cast<Record>(reinterpret_cast<void*>(GetProcAddress(m, "LongshotRecord"))) : nullptr;
    }();
    return ask ? ask(what, p) : kNone;
}

void say(const char* what) { said = what, said_at = work_clock(); }

bool buffer_ready(int i) {
    if (buffer(i)) return true;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = kBytes;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1, bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return memory_room(kBytes, "the recording's readback") &&
           device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      IID_PPV_ARGS(buffer(i).put())),
                     "CreateCommittedResource (the recording's readback)");
}
bool image_ready(pass_image::Image& im, DXGI_FORMAT format, uint32_t w, uint32_t h, const char* what, bool stored) {
    if (im.res && im.format == format && im.width == w && im.height == h) return true;
    if (im.res) return false;   // (of another size: let go by clear_up once the GPU is done with it)
    return memory_room(pass_image::image_bytes(format, w, h), what) && pass_image::make(im, format, w, h, what, 1, stored);
}

/// What the recording held, given back once the GPU is done with it
void clear_up(uint64_t completed) {
    if (!ring.idle() || copy_due > completed) return;
    for (int i = 0; i < kBuffers; i++) buffer(i).reset();
    image.res.reset();
    shown_copy.res.reset();
}

/// The pictures the GPU is done with, to the app in their order. keep: false: the recording is over, they are dropped
void hand_over(uint64_t completed, bool keep) {
    for (int i; (i = ring.done(completed)) >= 0; ring.free(i)) {
        void* p = nullptr;
        const D3D12_RANGE whole{0, kBytes}, none{0, 0};
        if (!keep || FAILED(buffer(i)->Map(0, &whole, &p)) || !p) continue;
        const Picture picture{sizeof(Picture), kBytes, static_cast<const uint8_t*>(p), taken_at[i]};
        app(kPicture, &picture);
        buffer(i)->Unmap(0, &none);
    }
}

}  // namespace

bool record_present() {
    if (!host || !host->game_setting_get || dev.lost || !dev.fence) return false;
    const bool wanted = host->game_setting_get("record_gameplay") != 0;
    const uint64_t completed = dev.fence->GetCompletedValue();
    const auto what = row.step(wanted, wanted ? app(kState) : kOff);
    const auto row_off = [] {
        if (host->game_setting_set) host->game_setting_set("record_gameplay", 0);
    };
    switch (what) {
    case RecordRow::Do::nothing:
        hand_over(completed, false);
        if (image.res || shown_copy.res) clear_up(completed);
        return false;
    case RecordRow::Do::start:
        pace.begin(), memory.begin(), left_out = 0, started = work_clock(), said = nullptr;
        if (memory_level() >= 2) {
            logf("d3d12: recording: not begun, %llu MB of %llu in use", (unsigned long long)process_memory_mb(), (unsigned long long)memory_limit_mb());
            row.end(), row_off(), say("Not recording: no memory");
            return false;
        }
        logf("d3d12: recording: the row is On, the app answers %d", app(kStart));
        return false;
    case RecordRow::Do::stop:
        hand_over(completed, true);
        app(kStop);
        logf("d3d12: recording: the row is Off after %.0f s, %d pictures left out here", (double)(work_clock() - started) / 1e9, left_out);
        say("Recording saved");
        return false;
    case RecordRow::Do::ended:
        logf("d3d12: recording: ended by the app (%d) after %.0f s", app(kState), (double)(work_clock() - started) / 1e9);
        say("Recording stopped"), row_off();
        return false;
    case RecordRow::Do::record: break;
    }
    hand_over(completed, true);
    if (memory.gone(memory_level())) {
        app(kStop);
        logf("d3d12: recording: ended, the memory is at its limit (%llu MB)", (unsigned long long)process_memory_mb());
        row.end(), row_off(), say("Recording saved: no memory for more");
        return false;
    }
    return pace.due(work_clock());
}

void record_take(ID3D12Resource* res, DXGI_FORMAT format, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                 const std::function<void(D3D12_RESOURCE_STATES)>& state) {
    const int slot = ring.take();
    if (slot < 0 || !res || !w || !h) return void(left_out++);
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    BuiltinPass* const pass =
        builtin_pass("the recording's pass (record_nv12.comp)", RECORD_NV12_COMP_SPV, sizeof RECORD_NV12_COMP_SPV / 4, 1, 1);
    if (!pass || !buffer_ready(slot) ||
        !image_ready(image, DXGI_FORMAT_R8G8B8A8_UNORM, kTexels, kRows, "the recording's picture", true))
        return void(left_out++);
    std::vector<D3D12_RESOURCE_BARRIER> b;
    const auto turn = [&](D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER t{};
        t.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        t.Transition.pResource = res, t.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        t.Transition.StateBefore = from, t.Transition.StateAfter = to;
        b.push_back(t);
    };
    if (!state) {
        if (!image_ready(shown_copy, format, w, h, "the recording's copy of the picture", false)) {
            if (copy_due <= dev.fence->GetCompletedValue()) shown_copy.res.reset();   // (of another size: the next one's)
            return void(left_out++);
        }
        ID3D12GraphicsCommandList* l = cmd();
        if (!l) return;
        turn(D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        pass_image::to(shown_copy, D3D12_RESOURCE_STATE_COPY_DEST, b), pass_image::flush_barriers(l, b);
        D3D12_TEXTURE_COPY_LOCATION to{}, from{};
        to.pResource = shown_copy.res.get(), to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.pResource = res, from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        const D3D12_BOX box{x, y, 0, x + w, y + h, 1};
        l->CopyTextureRegion(&to, 0, 0, 0, &from, &box), list_copied();
        turn(D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        pass_image::to(shown_copy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, b), pass_image::flush_barriers(l, b);
        res = shown_copy.res.get(), x = y = 0;
    } else {
        state(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    const D3D12_RESOURCE_DESC rd = desc_of(res);
    const RecordPlace place = record_place(w, h);
    const struct Push {
        float from[2], step[2];
        int32_t place[4];
        uint32_t fine;
    } push{{(float)x / (float)rd.Width, (float)y / (float)rd.Height},
           {(float)w / (float)place.w / (float)rd.Width, (float)h / (float)place.h / (float)rd.Height},
           {place.x, place.y, place.w, place.h},
           w * 4 > (uint32_t)place.w * 5 ? 1u : 0u};
    static_assert(sizeof push == 36, "record_nv12.comp's push constants");
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return;
    pass_image::to(image, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, b), pass_image::flush_barriers(l, b);
    D3D12_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1, sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    const bool drawn = builtin_dispatch(
        pass,
        [&](const D3D12_CPU_DESCRIPTOR_HANDLE* at) {
            D3D12_SHADER_RESOURCE_VIEW_DESC d{};
            d.Format = format;
            d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            d.Texture2D.MipLevels = 1;
            view_srv(res, &d, at[0]);
            pass_image::uav(image, at[1]);
            return true;
        },
        &sampler, &push, sizeof push, (kTexels + 7) / 8, (kRows + 7) / 8);
    copy_due = dev.signaled + 1;
    l = cmd();   // (the views may have sent the list on)
    if (!drawn || !l) return void(left_out++);
    pass_image::to(image, D3D12_RESOURCE_STATE_COPY_SOURCE, b), pass_image::flush_barriers(l, b);
    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
    to.pResource = buffer(slot).get(), to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kTexels, kRows, 1, kWidth};
    from.pResource = image.res.get(), from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    l->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr), list_copied();
    taken_at[slot] = now.QuadPart;
    ring.sent(slot, copy_due = dev.signaled + 1);
}

bool record_mark() {
    if (said && work_clock() - said_at > 5 * kSecond) said = nullptr;
    return said || image.res;
}

void record_mark_draw(mkwvk::paint::List* dl, uint32_t w, uint32_t h) {
    using namespace mkwvk;
    paint::Font* const font = ui::fonts().strong;
    if (!dl || !font) return;
    char text[64];
    if (said) std::snprintf(text, sizeof text, "%s", said);
    else {
        const long long s = (long long)((work_clock() - started) / kSecond);
        std::snprintf(text, sizeof text, "REC %lld:%02lld", s / 60, s % 60);
    }
    const float px = (float)h / 40.0f, r = px * 0.3f, pad = px * 0.5f;
    const float wide = font->CalcTextSizeA(px, 1e9f, 0, text).x + r * 2 + pad * 3;
    const paint::Vec2 a((float)w - wide - px, px), z((float)w - px, px * 2 + pad);
    dl->AddRectFilled(a, z, paint::rgba(0, 0, 0, 150), pad);
    dl->AddCircleFilled({a.x + pad + r, (a.y + z.y) * 0.5f}, r, said ? paint::rgba(200, 200, 200) : paint::rgba(230, 40, 40));
    dl->AddText(font, px, {a.x + pad * 2 + r * 2, a.y + pad * 0.5f}, paint::rgba(255, 255, 255), text);
}

}  // namespace d3d
