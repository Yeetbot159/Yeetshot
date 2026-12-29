// (longshot) Frame generation on the Direct3D 12 back end: what AMD FSR 3.1's interpolation (d3d_fsr3fi.cpp) is given, and what is laid
// over the frame it makes. The depth and the motion are the FSR 3.1 upscale's (d3d_temporal.cpp), so the upscaler runs with it.
//
// The game draws its HUD into the scene's picture after the upscale. Moved with the scene the HUD smears, so what is interpolated is the
// picture before it (kept as the upscale leaves it), and this frame's HUD goes over the made frame by how see-through each of its pixels
// is: gpu/vk/vk_framegen.cpp hud_source's shaders and rules (fg_hud, fg_hud_layer, fg_hud_composite). A frame whose picture before the HUD
// is not there interpolates the picture as presented, and the passes keep what stands still.
#include "d3d_framegen.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <utility>
#include <vector>

#include "d3d_draw.h"
#include "d3d_fsr3fi.h"
#include "d3d_options.h"
#include "d3d_temporal.h"
#include "d3d_ui.h"
#include "d3d_xefg.h"
#include "../vk/shaders/fg_hud_comp_spv.h"
#include "../vk/shaders/fg_hud_composite_rgba8_comp_spv.h"
#include "../vk/shaders/fg_hud_layer_rgba8_comp_spv.h"

namespace d3d {
namespace {
using namespace pass_image;

struct Hud {
    Image before[2], after[2], shown, hudless, mask, fit, layer;   // (before and after: this frame's at k, the last one's at k ^ 1)
    std::vector<std::pair<uint64_t, ID3D12Resource*>> gone;
    uint32_t w = 0, h = 0;
    int k = 0;
    int64_t at = -1, last = -1;   // (the frame before[k] is of; the one of the pair before)
    Target* target = nullptr;     // (the picture's, compared until target_live says it is there)
    uint64_t gpu = 0;
    std::vector<Image*> images() { return {&before[0], &before[1], &after[0], &after[1], &shown, &hudless, &mask, &fit, &layer}; }
};
Hud& hud() {
    static Hud& h = *new Hud;   // (never destroyed, as the device)
    return h;
}

std::atomic<bool> making{false};
bool paced = false;                              // (the pace is on: framegen_pace's was_on)
int64_t last_frame = -1;                         // (the last of the game's frames the interpolation was given)
int64_t work_ns = 0, shown_at = 0;               // (the time a frame needs, framegen_work; when the last frame's presents were done)
int64_t cpu_ns = 0, gpu_ns = 0, gpu_seen = 0;    // (its two parts, smoothed; the GPU's time counted so far)
const char* told = nullptr;
uint64_t frames_made = 0, frames_asked = 0;

int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void hud_tidy(Hud& h, bool all) {
    if (all) {
        for (Image* im : h.images()) {
            if (im->res) h.gone.emplace_back(dev.signaled + 1, std::exchange(im->res.p, nullptr));
            im->width = im->height = 0;
        }
        h.w = h.h = 0, h.at = h.last = -1, h.target = nullptr;
    }
    if (h.gone.empty()) return;
    const uint64_t done = dev.fence ? dev.fence->GetCompletedValue() : 0;
    std::erase_if(h.gone, [done](const auto& x) { return x.first <= done && (x.second->Release(), true); });
}

bool hud_images(Hud& h, uint32_t w, uint32_t ht) {
    if (h.w == w && h.h == ht) return true;
    hud_tidy(h, true);
    constexpr DXGI_FORMAT kScene = DXGI_FORMAT_R11G11B10_FLOAT, kShown = DXGI_FORMAT_R8G8B8A8_UNORM;
    constexpr const char* what = "CreateCommittedResource (an image of frame generation's HUD)";
    static int64_t failed_at = 0;   // (not asked again each frame while there is no room)
    if (failed_at && now_ns() - failed_at < 5'000'000'000) return false;
    failed_at = 0;
    bool ok = memory_room((uint64_t)w * ht * 40, "frame generation's HUD");
    for (int i = 0; i < 2 && ok; i++) ok = make(h.before[i], kScene, w, ht, what) && make(h.after[i], kScene, w, ht, what);
    for (Image* im : {&h.shown, &h.hudless, &h.mask, &h.layer}) ok = ok && make(*im, kShown, w, ht, what);
    ok = ok && make(h.fit, DXGI_FORMAT_R16G16B16A16_FLOAT, w, ht, what);
    if (!ok) return failed_at = now_ns(), hud_tidy(h, true), false;
    h.w = w, h.h = ht;
    logf("d3d12: frame generation: the HUD's images made, %ux%u", w, ht);
    return true;
}

/// A render target's picture (from x, y, as large as the image) copied into an image
bool copy_from(Target* t, uint32_t x, uint32_t y, Image& im) {
    target_state(t, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return false;
    std::vector<D3D12_RESOURCE_BARRIER> b;
    to(im, D3D12_RESOURCE_STATE_COPY_DEST, b), flush_barriers(l, b);
    D3D12_TEXTURE_COPY_LOCATION from{}, into{};
    from.pResource = t->res.get(), from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    into.pResource = im.res.get(), into.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const D3D12_BOX box{x, y, 0, x + im.width, y + im.height, 1};
    l->CopyTextureRegion(&into, 0, 0, 0, &from, &box), list_copied();
    return true;
}

/// Whether a target's texels are a w x h picture of this format, as they are
bool holds(const Target* t, uint32_t w, uint32_t h, DXGI_FORMAT format) {
    if (!t || !t->res) return false;
    const D3D12_RESOURCE_DESC d = desc_of(t->res.get());
    return d.Width == w && d.Height == h && d.Format == format && d.SampleDesc.Count == 1;
}

/// One of the HUD's passes: textures (read texel by texel) and images
bool pass(BuiltinPass* p, std::initializer_list<Image*> textures, std::initializer_list<Image*> images, const void* push, uint32_t bytes,
          uint32_t w, uint32_t h) {
    ID3D12GraphicsCommandList* l = p ? cmd() : nullptr;
    if (!l) return false;
    std::vector<D3D12_RESOURCE_BARRIER> b;
    for (Image* t : textures) to(*t, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, b);
    for (Image* i : images) to(*i, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, b);
    flush_barriers(l, b);
    D3D12_SAMPLER_DESC samplers[4]{};
    for (D3D12_SAMPLER_DESC& s : samplers) {
        s.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        s.MaxAnisotropy = 1, s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    }
    return builtin_dispatch(
        p,
        [&](const D3D12_CPU_DESCRIPTOR_HANDLE* at) {
            for (Image* t : textures) srv(*t, *at++);
            for (Image* i : images) uav(*i, *at++);
            return true;
        },
        samplers, push, bytes, (w + 7) / 8, (h + 7) / 8);
}

/// This frame's picture without its HUD (hudless) and how see-through the HUD is (layer). false: not known, the picture as presented
bool hud_split(Hud& h, const mkwvk::PresentSourceRect& r, int64_t now) {
    static BuiltinPass* const split = builtin_pass("frame generation's HUD (fg_hud.comp)", FG_HUD_COMP_SPV, sizeof FG_HUD_COMP_SPV / 4, 3, 2);
    static BuiltinPass* const learn = builtin_pass("frame generation's HUD layer (fg_hud_layer.comp)", FG_HUD_LAYER_RGBA8_COMP_SPV,
                                                   sizeof FG_HUD_LAYER_RGBA8_COMP_SPV / 4, 4, 2);
    if (!split || !learn || h.at != now || !target_live(h.gpu, h.target)) return false;
    // (the picture before the HUD is the size of the one presented: r is where the screen's is in both)
    if (r.x || r.y || r.w != h.w || r.h != h.h || !holds(h.target, h.w, h.h, DXGI_FORMAT_R11G11B10_FLOAT)) return false;
    const int k = h.k, j = k ^ 1;
    if (!copy_from(h.target, 0, 0, h.after[k])) return false;
    const bool before = h.last == now - 1;
    const int32_t push[5] = {0, 0, (int32_t)h.w, (int32_t)h.h, 0}, learned[5] = {0, 0, (int32_t)h.w, (int32_t)h.h, before ? 1 : 0};
    Image& b0 = before ? h.before[j] : h.before[k];
    Image& a0 = before ? h.after[j] : h.after[k];
    return pass(split, {&h.shown, &h.before[k], &h.after[k]}, {&h.mask, &h.hudless}, push, sizeof push, h.w, h.h) &&
           pass(learn, {&h.before[k], &h.after[k], &b0, &a0}, {&h.fit, &h.layer}, learned, sizeof learned, h.w, h.h);
}

/// A plane that stands still, for framegen_still
const TemporalScene* still_scene() {
    static Image* const depth = new Image;
    static Image* const motion = new Image;
    static TemporalScene s;
    if (s.depth) return &s;
    constexpr const char* what = "CreateCommittedResource (frame generation's still scene)";
    const float projection[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, -20, 0, 0, -1, 0};   // (90 degrees, near 10, no far plane)
    if (!make(*depth, DXGI_FORMAT_R32_FLOAT, 128, 72, what) || !make(*motion, DXGI_FORMAT_R16G16_FLOAT, 128, 72, what) ||
        !put_texels(*depth, [](uint32_t, uint32_t, uint8_t* texel) {
            const float d = 0.1f;
            std::memcpy(texel, &d, 4);
        }) || !mkwvk::fsr3_math::camera_from_projection(projection, s.camera))
        return nullptr;
    s.depth = depth, s.motion = motion;
    return &s;
}

Image* none(const char* why) {
    making = false;
    if (why != told) logf("d3d12: frame generation: none now (%s)", why);
    told = why;
    return nullptr;
}
}  // namespace

bool framegen_wanted() { return options_fsr3_framegen() && fsr3fi_state() != 3 && !xefg_proxy(); }
bool framegen_making() { return making; }
bool framegen_still() {
    static const bool on = env_on("RX_D3D12_FRAMEGEN_STILL");
    return on;
}

void framegen_scene(const nvn_tex& out) {
    if (!framegen_wanted() || fsr3fi_state() != 2 || !work_ns) return;   // (work_ns: a frame was timed)
    const uint32_t w = std::max(1u, (uint32_t)out.d.width), ht = std::max(1u, (uint32_t)out.d.height);
    Target* const t = target_for(&out);
    Hud& h = hud();
    // (the images are the size of the picture shown, made by framegen_frame. An upscale of another size is not split from its HUD
    // (hud_split), and its images made here were made again there: twice a frame)
    if (h.w != w || h.h != ht || !holds(t, w, ht, DXGI_FORMAT_R11G11B10_FLOAT)) return;
    int64_t now = 0;
    frame_info(&now, nullptr, nullptr, nullptr);
    if (h.at != now) h.last = h.at, h.k ^= 1;   // (a later pass into the same frame's picture: copied again over the first)
    if (!copy_from(t, 0, 0, h.before[h.k])) return;
    h.at = now, h.target = t, h.gpu = t->gpu;
}

Image* framegen_frame(Target* src, const mkwvk::PresentSourceRect& r, int64_t now, FramegenPace* pace) {
    Hud& h = hud();
    if (!framegen_wanted()) {
        if (h.w || told || making) fsr3fi_tidy(true), hud_tidy(h, true), last_frame = -1, told = nullptr, making = paced = false;
        else fsr3fi_tidy(false), hud_tidy(h, false);
        return nullptr;
    }
    fsr3fi_start(), fsr3fi_try();
    fsr3fi_tidy(false), hud_tidy(h, false);
    frames_asked++;
    if (fsr3fi_state() != 2) return none("its passes are being made");
    if (mkwvk::ui_modal()) return none("the menu is open");
    if (!src || !src->res || (src->format != DXGI_FORMAT_R8G8B8A8_UNORM && src->format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) return none("a picture of a format it does not take");
    const int mhz = present_refresh_mhz();
    *pace = framegen_pace(work_ns, 1'000'000'000'000 / (mhz > 1000 ? mhz : 60'000), paced);
    paced = pace->on;
    if (framegen_still()) pace->on = true, pace->made = pace->game = 1;
    if (!pace->on) return none("the game keeps up with the screen by itself");
    const TemporalScene* scene = temporal_scene(now);
    if (!scene && framegen_still()) scene = still_scene();
    if (!scene) return none("no gameplay upscale by AMD FSR 3.1 in this frame");
    if (!hud_images(h, r.w, r.h)) return none("no room for its images");
    if (!copy_from(src, r.x, r.y, h.shown)) return none("no command list");
    const bool split = hud_split(h, r, now);
    Fsr3FiFrame f;
    f.color = split ? &h.hudless : &h.shown, f.depth = scene->depth, f.motion = scene->motion;
    f.jitter[0] = scene->jitter[0], f.jitter[1] = scene->jitter[1];
    f.camera = scene->camera, f.hudless = split;
    f.reset = scene->reset || last_frame != now - 1;
    last_frame = now;
    const char* why = "";
    Image* const made = fsr3fi_frame(f, &why);
    if (!made) return *why ? none(why) : nullptr;   // (a cut: the next frame has this one before it)
    if (split) {
        static BuiltinPass* const over = builtin_pass("frame generation's HUD over it (fg_hud_composite.comp)", FG_HUD_COMPOSITE_RGBA8_COMP_SPV,
                                                      sizeof FG_HUD_COMPOSITE_RGBA8_COMP_SPV / 4, 2, 1);
        const int32_t push[3] = {(int32_t)h.w, (int32_t)h.h, 0};
        if (!pass(over, {&h.shown, &h.layer}, {made}, push, sizeof push, h.w, h.h)) return none("the HUD's pass was not recorded");
    }
    if (!making.exchange(true) && told != why)
        logf("d3d12: frame generation: AMD FSR 3.1 makes a frame between each two of the game's (%ux%u, %s; the game's own %.1f ms a frame, the "
             "GPU's %.1f)", r.w, r.h, split ? "the HUD apart" : "the HUD in it", (double)cpu_ns / 1e6, (double)gpu_ns / 1e6);
    told = why;
    frames_made++;
    return made;
}

void framegen_presented(int64_t blocked_ns) {
    if (!framegen_wanted()) {
        work_ns = shown_at = cpu_ns = gpu_ns = 0;
        return;
    }
    const int64_t now = now_ns();
    const int64_t took = now - shown_at, gpu_all = gpu_time_total(), gpu = gpu_all - std::exchange(gpu_seen, gpu_all);
    if (shown_at && took > 0 && took < 250'000'000 && gpu < 250'000'000) {   // (not over a loading's hitch)
        const auto smooth = [](int64_t was, int64_t is) { return was ? (was * 7 + is) / 8 : is; };
        cpu_ns = smooth(cpu_ns, std::max<int64_t>(1, took - blocked_ns)), gpu_ns = smooth(gpu_ns, gpu);
        work_ns = framegen_work(cpu_ns, gpu_ns);
    }
    shown_at = now;
    if (frames_asked >= 600) {
        logf("d3d12: frame generation: %llu made in the game's last %llu frames, its own time %.1f ms a frame, the GPU's %.1f", (unsigned long long)frames_made,
             (unsigned long long)frames_asked, (double)cpu_ns / 1e6, (double)gpu_ns / 1e6);
        frames_made = frames_asked = 0;
    }
}

}  // namespace d3d
