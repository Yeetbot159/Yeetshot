// (longshot) The temporal upscaler's frame chain on the Direct3D 12 back end (docs/d3d12.md section 9): Intel XeSS draws the game's
// gameplay upscale, a network of compute passes that does not run here (its matrix multiplies do not translate: d3d_draw.cpp
// upscale_stub, whose stand-in draws it otherwise). The Vulkan back end's chain (gpu/vk/vk_temporal.cpp) is the reference;
// what is shared is the game's side of it: the scene camera's block (scene_camera.h), the camera math (dlss_math.h), the sizes
// an upscale takes (dlss_checks.h), the prep and out passes (gpu/vk/shaders/dlss_prep.comp, dlss_out.comp, translated here by
// builtin_pass) and the host's jitter (temporal_jitter.h).
//
//  - the scene: each draw into an R11G11B10F target with a depth target, whose vertex stage's uniform buffer 0 holds a
//    perspective camera's block for that target's size, 1 to 3 times smaller than the upscale's output (temporal_note_scene):
//    the frame's largest gives its camera and its depth target
//  - at the upscale (temporal_upscale), XeSS's inputs at the render size, in one pass (dlss_prep.comp): the colour, the
//    network's input as it samples it (the square root of the tonemapped scene: LDR); the depth, as a float image; and the
//    camera's motion, the scene depth taken back through the frame before's camera (dlss_math.h reprojection, this frame's
//    jitter off)
//  - over that, the motion of what moves by itself (actors_draw): the scene's skinned draws, kept with their poses as they are drawn
//    (temporal_note_actor), each drawn again with its pose of the frame the engine drew last (d3d_actor_motion.h). Without it, in
//    its first frame or with RX_D3D12_NO_ACTOR_MOTION=1, a draw has the motion of what is behind it
//  - XeSS's picture at the output's size (d3d_xess.cpp), squared back into the network's output (dlss_out.comp)
//  - the jitter: while XeSS draws, the host shears the game's projection by a sub-pixel offset each frame
//    (temporal_jitter_sample, host/rx_backend.c hos_dlss_jitter_clip), read back from the camera's block. It is made for the
//    render size XeSS drew last: a frame the game's dynamic resolution drew larger has it past half a pixel at the sequence's
//    edges, held at the half when a little past (kJitterSlack), else drawn by the stand-in
// A new history (XeSS's reset) on the first frame, after a gap of more than two presents, when the motion cannot be made, and
// when XeSS's context is made again. Anything missing on a frame leaves it to the stand-in, the reason logged when it changes.
// The Upscaler row switches it in the game (temporal_follow, at each gameplay upscale): chosen, XeSS draws from the next
// frame once Intel's library is here (asked on a thread of its own the first time); left, its context and images go and
// the stand-in draws (or, at the row's Off, a plain linear stretch: temporal_stretch)
#include "d3d_temporal.h"
#include "d3d_recorder.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "d3d_draw.h"
#include "d3d_fsr3.h"
#include "d3d_options.h"
#include "d3d_pass_image.h"
#include "d3d_xefg.h"
#include "d3d_xess.h"
#include "../vk/dlss_checks.h"
#include "../vk/dlss_math.h"
#include "../vk/scene_camera.h"
#include "../vk/temporal_jitter.h"
#include "../vk/upscaler_rows.h"
#include "../vk/shaders/dlss_out_comp_spv.h"
#include "../vk/shaders/dlss_prep_comp_spv.h"

namespace d3d {

std::atomic<bool> temporal_on{false};

namespace {

/// The engines the chain runs, one at a time, the row's: Intel XeSS (its library beside the game) and AMD FSR 3.1 (AMD's passes, built
/// in: the console's)
enum Engine : int { kNone = 0, kXess = 1, kFsr3 = 2 };
std::atomic<int> engine{kNone};    // (the one that draws while temporal_on)
const char* name_of(int e) { return e == kFsr3 ? "AMD FSR 3.1" : "Intel XeSS"; }
const char* name() { return name_of(engine.load(std::memory_order_relaxed)); }
Engine wanted() { return options_xess() ? kXess : options_fsr3() ? kFsr3 : kNone; }

std::atomic<bool> native{false};   // (XeSS's Native AA asked for: temporal_start, then temporal_follow from the row)
std::atomic<int> here{-1};         // (temporal_xess_here: -1 not asked, 0 being asked, 1 here, 2 not here)
std::atomic<bool> retry{false};    // (temporal_retry: taken by temporal_follow)

namespace sc = mkwvk::scene_camera;
namespace am = actor_motion;
using namespace pass_image;

/// How far past half a pixel a frame's jitter may be and still be drawn by XeSS, held at the half (temporal_upscale): a
/// sixteenth of a pixel, that frame's samples placed that much off
constexpr float kJitterSlack = 1.0f / 16.0f;
/// The frames XeSS draws between the summaries in the log (Chain::Window)
constexpr uint32_t kWindow = 600;

/// The frame's jitter as XeSS takes it, in render pixels (x right and y down), from the camera's (clip space: the host made it
/// for the render size it was last given) at the render size rw x rh, into out: 1 within half a pixel; 2 a little past it,
/// by kJitterSlack at the most, and held at the half; 0 further, or not a number (the stand-in draws the frame)
int xess_jitter(const float clip[2], uint32_t rw, uint32_t rh, float out[2]) {
    mkwvk::dlss_math::jitter_to_pixels(clip, rw, rh, out);
    const float x = std::fabs(out[0]), y = std::fabs(out[1]);   // (each its own: std::max would drop a y that is no number)
    if (!(x <= 0.5f + kJitterSlack && y <= 0.5f + kJitterSlack)) return 0;
    out[0] = std::clamp(out[0], -0.5f, 0.5f), out[1] = std::clamp(out[1], -0.5f, 0.5f);
    return x > 0.5f || y > 0.5f ? 2 : 1;
}

/// The scene's camera and depth target, from its largest draw of the frame
struct Scene {
    sc::Camera cam;
    bool valid = false;
    int64_t frame = -1;              // (the presents counted when it was taken)
    uint32_t width = 0, height = 0;  // (its target's area)
    Target* depth = nullptr;         // (compared, not followed, until target_live says it is there)
    uint64_t depth_gpu = 0;
    int64_t layered = -1;            // (the presents counted when the world layer took it: that frame's alone)
};

struct Chain {
    Scene scene;
    TemporalScene drawn;   // (temporal_scene: of last_frame, where the engine was FSR 3.1)
    int64_t drawn_at = -1;
    uint32_t out_w = 0, out_h = 0;   // the gameplay upscale's output, as last seen (the scene's draws are 1 to 3 times smaller)
    Image color, depth, motion, output;
    std::vector<std::pair<uint64_t, ID3D12Resource*>> retired;   // (images made again: let go once the GPU is past the value)
    int64_t last_frame = 0;          // the presents counted when XeSS last drew (0: none, a new history)
    uint64_t last_out = 0;           // (the picture it drew into then)
    bool kept = false;               // (the last pass found it drawn already: temporal_kept)
    float last_vp[16]{}, last_jitter[2]{};
    const char* reason = nullptr;    // why it did not draw the last time it did not
    uint64_t repeats = 0;
    bool drew_before = false, told_camera = false, told_jitter = false, told_actors = false;
    am::Frame actors, before;          // (the scene's skinned draws since the last upscale, and those of last_frame)
    std::chrono::steady_clock::time_point before_time;
    am::BonesKnown bones;              // (of each model seen)
    /// What the frames XeSS drew had, logged every kWindow of them: the game's dynamic resolution's sizes, and the frames whose
    /// jitter it took past half a pixel
    struct Window {
        uint32_t frames = 0, sizes = 0, held = 0, skipped = 0;
        uint32_t min_w = ~0u, min_h = ~0u, max_w = 0, max_h = 0;
        uint64_t actors = 0, moved = 0;   // (the skinned draws kept, and those whose own motion was drawn)
    } window;
    uint32_t last_w = 0, last_h = 0;   // (the render size XeSS drew last)
    std::atomic<int> failed{0};        // (a bit an engine, for good: the stand-in from then on; read by the host's thread, the jitter)
    mkwvk::TemporalJitter jitter;
};
Chain& st() {
    static Chain& s = *new Chain;   // (never destroyed: Longshot leaves through ExitProcess with the device alive)
    return s;
}

bool has_failed(const Chain& s, int e) { return s.failed.load(std::memory_order_relaxed) >> e & 1; }

/// Not this time: the reason logged when it changes (then every 600th time), the stand-in draws
bool fail(Chain& s, const char* why) {
    if (why != s.reason || ++s.repeats % 600 == 0)
        logf("d3d12: %s: not this frame (%s): the upscale stand-in draws it", name(), why);
    if (why != s.reason) s.reason = why, s.repeats = 0;
    return false;
}

/// The images let go that the GPU is past: released
void release_retired(Chain& s) {
    if (s.retired.empty()) return;
    const uint64_t done = dev.fence ? dev.fence->GetCompletedValue() : 0;
    auto keep = s.retired.begin();
    for (auto& r : s.retired)
        if (r.first <= done) r.second->Release();
        else *keep++ = r;
    s.retired.erase(keep, s.retired.end());
}

/// An image of the chain let go: released once the GPU is past the open list (release_retired)
void let_go(Chain& s, Image& im) {
    if (im.res) s.retired.push_back({dev.signaled + 1, std::exchange(im.res.p, nullptr)});
    im.format = DXGI_FORMAT_UNKNOWN, im.width = im.height = 0, im.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
}

/// What the engine that draws keeps, let go (all), or what the GPU is past of it, released
void tidy(bool all) {
    xess_tidy(all);
    fsr3_tidy(all);
}

/// For good: the stand-in from now on (why logged); the engine's context and the chain's images let go, released as the GPU passes
/// the open list (temporal_upscale's start, which the gameplay upscale still reaches each frame)
bool stop(Chain& s, const char* why) {
    s.failed |= 1 << engine.load();
    logf("d3d12: %s: %s: the upscale stand-in from now on", name(), why);
    for (Image* im : {&s.color, &s.depth, &s.motion, &s.output}) let_go(s, *im);
    tidy(true);
    return false;
}

/// An image of the chain at w x h (made again at another size, the old one let go once the GPU is past the open list)
bool make(Chain& s, Image& im, DXGI_FORMAT format, uint32_t w, uint32_t h, const char* what, bool drawn_into = false) {
    if (im.res && im.width == w && im.height == h && im.format == format) return true;
    let_go(s, im);
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w, rd.Height = h, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.Format = format;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (drawn_into) rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                    IID_PPV_ARGS(im.res.put())),
                   what)) {
        im.res.reset();
        return false;
    }
    im.format = format, im.width = w, im.height = h;
    return true;
}

/// The prep's and the out pass's sampler: the nearest texel, clamped (the Vulkan back end's point sampler)
D3D12_SAMPLER_DESC point_sampler() {
    D3D12_SAMPLER_DESC d{};
    d.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    d.AddressU = d.AddressV = d.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    d.MaxAnisotropy = 1;
    d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    d.MaxLOD = D3D12_FLOAT32_MAX;
    return d;
}

int64_t presents_now() {
    int64_t now = 0;
    frame_info(&now, nullptr, nullptr, nullptr);
    return now;
}

bool actors_on() {
    static const bool on = [] {
        const bool off = env_on("RX_D3D12_NO_ACTOR_MOTION");
        if (off) logf("d3d12: RX_D3D12_NO_ACTOR_MOTION: the upscaler has the camera's motion alone, as before");
        return !off;
    }();
    return on;
}

/// The skinned draws of this frame's scene (now, drawn against the camera's depth) that the frame the engine drew last has too, drawn into
/// the motion image over the camera's motion. previous: that frame's camera without its jitter
void actors_draw(Chain& s, const am::Frame& now, const sc::Camera& cam, const float previous[16], Target* depth, uint32_t w, uint32_t h) {
    if (now.actors.empty()) return;
    const double between = std::chrono::duration<double>(std::chrono::steady_clock::now() - s.before_time).count();
    const std::vector<int> pair = am::pairs(now.actors, s.before.actors, am::reach(between));
    std::vector<ActorDraw> draws;
    for (size_t i = 0; i < pair.size(); i++) {
        const am::Actor& a = now.actors[i];
        if (pair[i] < 0) continue;
        const am::Layout& k = a.model.layout;
        ActorDraw d{&a.model, {}, {a.nbones, (uint32_t)k.sets, k.formats, am::kTolerance, {(float)w, (float)h}, {cam.jitter[0], cam.jitter[1]},
                                  am::depth_step(depth->d.format)}};
        am::constants(cam.current, previous, now.pose(a), s.before.pose(s.before.actors[(size_t)pair[i]]), a.nbones, &d.constants);
        draws.push_back(std::move(d));
    }
    s.window.actors += now.actors.size();
    if (draws.empty()) return;
    std::vector<D3D12_RESOURCE_BARRIER> b;
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return;
    to(s.motion, D3D12_RESOURCE_STATE_RENDER_TARGET, b), flush_barriers(l, b);
    const int drawn = actor_motion_draw(s.motion.res.get(), depth, w, h, draws);
    s.window.moved += (uint64_t)drawn;
    if (drawn && !s.told_actors) {
        s.told_actors = true;
        logf("d3d12: %s: actor motion: %d of the scene's %zu skinned draws have their own motion", name(), drawn, now.actors.size());
    }
}

}  // namespace

namespace {

/// The probe itself (temporal_probe's thread, or temporal_start's): Intel's library and a context, then the first frame's
/// context made ahead. here is stored last, so a thread that reads it as 1 finds the context made ahead (xess_prepare takes it
/// only once the chain is on, which takes here's 1 first)
void probe_now() {
    const bool ok = xess_probe();
    if (ok && options_xess()) xess_prebuild();   // (not for a menu that asks what to offer: a context takes video memory)
    here.store(ok ? 1 : 2);
}

}  // namespace

void temporal_probe() {
    int expected = -1;
    if (options_xess_never() || !here.compare_exchange_strong(expected, 0)) return;
    std::thread(probe_now).detach();
}

int temporal_xess_here() { return here.load(); }

bool temporal_xess_runs() { return here.load() == 1 && !has_failed(st(), kXess); }

void temporal_retry() { retry.store(true); }

void temporal_start() {
    const Engine e = wanted();
    if (e == kFsr3) fsr3_start();   // (its passes are made meanwhile: temporal_follow turns it on once they are)
    if (e != kXess) return;
    int expected = -1;
    if (here.compare_exchange_strong(expected, 0)) probe_now();   // (at the start: before the game's first frame needs it)
    if (here.load() != 1) {   // (2: not here; 0: being asked elsewhere, temporal_follow turns it on once it is)
        if (here.load() == 2) logf("d3d12: Intel XeSS: asked for, not here: the gameplay upscale stays the stand-in");
        return;
    }
    native = options_xess_native();
    engine = kXess;
    temporal_on = true;
    logf("d3d12: Intel XeSS draws the game's gameplay upscale once it has the scene's camera and depth (%s)",
         native ? "its Native AA: the 3D at the output's size" : "Intel XeSS");
}

void temporal_follow() {
    Chain& s = st();
    if (retry.exchange(false) && s.failed.load()) {   // (the row changed: a failed engine tries again, as on Vulkan)
        s.failed = 0, s.reason = nullptr, s.repeats = 0;
        logf("d3d12: the upscaler: tried again (the Upscaler row changed)");
    }
    const int now = temporal_on ? engine.load() : kNone;
    int want = wanted();
    if (has_failed(s, want)) want = kNone;
    if (now != kNone && want != now) {
        temporal_on = false;
        s.last_frame = 0, s.scene.valid = false, s.reason = nullptr;
        if (!has_failed(s, now)) {   // (a failure let them go: stop)
            for (Image* im : {&s.color, &s.depth, &s.motion, &s.output}) let_go(s, *im);
            tidy(true);
            logf("d3d12: %s: off (the Upscaler row)%s", name_of(now),
                 want != kNone ? "" : temporal_stretch() ? ": a plain linear stretch from now on" : ": the upscale stand-in from now on");
        }
    }
    if (want == kXess && !temporal_on) {
        const int h = here.load();
        if (h < 0) temporal_probe();   // (the row chose it before the menu asked: the next frames draw it once here)
        if (h != 1) return;
    }
    if (want == kFsr3 && !temporal_on) {
        fsr3_start(), fsr3_try();
        if (fsr3_state() != 2) return;
    }
    native = want == kXess && options_xess_native();   // (its Native AA in or out: xess_prepare makes its context again)
    if (want != kNone && !temporal_on) {
        s.last_frame = 0, s.scene.valid = false;   // (a new history, from the next frame's scene on)
        s.drew_before = s.told_camera = false, s.window = {};
        engine = want;
        temporal_on = true;
        logf("d3d12: %s draws the game's gameplay upscale from the next frame (the Upscaler row%s)", name(),
             native.load() ? ": its Native AA" : "");
    }
    if (!temporal_on) release_retired(s), tidy(false);   // (what was let go, released as the GPU passes it)
}

bool temporal_stretch() { return options_upscaler_off() && !temporal_on; }

int temporal_drawing() {
    namespace ur = mkwvk::upscaler_rows;
    const int e = temporal_on ? engine.load() : kNone;
    if (e == kNone || has_failed(st(), e)) return ur::GAME;
    return e == kFsr3 ? ur::FSR3 : native ? ur::XESS_AA : ur::XESS;
}

bool temporal_full_scale() { return temporal_on && native && !has_failed(st(), engine.load()); }

void temporal_note_scene(const Target* color0, DXGI_FORMAT format, uint32_t width, uint32_t height, Target* depth,
                         uint32_t depth_level, uint64_t camera, uint64_t camera_size) {
    // (only a size the gameplay upscale's output can come from: 1 to 3 times smaller. A smaller target with a camera (the pause
    // screen's model views, a reflection) is never the scene; one this size that is not either is left by the checks below: the
    // format, the camera's own size and perspective, the largest in the frame, and the upscale's input)
    if (!color0 || !depth || depth_level || !camera || camera_size < sc::kBytes || format != DXGI_FORMAT_R11G11B10_FLOAT) return;
    Chain& s = st();
    if (!mkwvk::dlss_checks::scene_size_fits(width, height, s.out_w, s.out_h)) return;
    const int64_t now = presents_now();
    Scene& k = s.scene;
    if (k.valid && k.frame == now && (uint64_t)width * height <= (uint64_t)k.width * k.height) return;   // (the largest wins)
    float c[sc::kBytes / 4];
    ub_read(camera, c, sizeof c);   // (as the draw reads it: the stream's uniform updates over the game's memory)
    sc::Camera cam;
    if (!sc::parse(c, width, height, &cam)) return;
    k.cam = cam, k.valid = true, k.frame = now, k.width = width, k.height = height, k.depth = depth, k.depth_gpu = depth->gpu;
    k.layered = -1;
}

WorldScene temporal_world_scene(const nvn_tex& in, const nvn_tex& out) {
    Chain& s = st();
    s.out_w = std::max(1u, out.d.width), s.out_h = std::max(1u, out.d.height);   // (what the next scene draws are taken against)
    Scene& k = s.scene;
    const int64_t now = presents_now();
    WorldScene w;
    if (!k.valid || now - k.frame > 1 || (k.layered >= 0 && k.layered != now)) return w;   // (never the frame before's)
    if (k.width != in.d.width || k.height != in.d.height || !target_live(k.depth_gpu, k.depth)) return w;
    if (k.depth->d.width < k.width || k.depth->d.height < k.height || std::max(k.depth->d.samples, 1) != 1) return w;
    k.layered = now;
    std::memcpy(w.view_projection, k.cam.current, sizeof w.view_projection);
    std::memcpy(w.projection, k.cam.projection, sizeof w.projection);
    w.jitter[0] = k.cam.jitter[0], w.jitter[1] = k.cam.jitter[1];
    w.width = k.width, w.height = k.height, w.depth = k.depth;
    return w;
}

void temporal_note_actor(const State& s, const DrawArgs& a, DXGI_FORMAT format, uint32_t width, uint32_t height, const Target* depth) {
    const nvn_p_bind_buf &bones = s.ubo[0][3], &object = s.ubo[0][1];   // (NVN's bindings: the palette, and the object's origin at 0x40)
    if (s.nvattr < 7 || format != DXGI_FORMAT_R11G11B10_FLOAT || !bones.addr || bones.size < 48 || bones.size % 48 || !object.addr ||
        object.size < 0x4c || !actors_on())
        return;
    Chain& c = st();
    if (!mkwvk::dlss_checks::scene_size_fits(width, height, c.out_w, c.out_h)) return;
    nvn_va_st attributes[16];
    static_assert(sizeof attributes == sizeof s.vattr);
    std::memcpy(attributes, s.vattr, sizeof attributes);
    am::Model m;
    if (!am::skinned_layout(attributes, std::min(s.nvattr, 16), &m.layout)) return;
    m.vbuf = s.vbuf[0].address, m.vsize = s.vbuf[0].size, m.stride = s.vstream[0].stride;
    m.ibuf = a.ibuf, m.itype = a.itype, m.count = a.count, m.base_vertex = a.base_vertex;
    if (s.restart) m.restart = s.restart_index;
    if (!m.valid() || s.vstream[0].divisor) return;
    const int64_t now = presents_now();
    const uint32_t used = c.bones.of(m, now, [](uint64_t from, void* to, size_t n) { ub_read(from, to, n); });
    const uint32_t nbones = std::min(used, (uint32_t)std::min<uint64_t>(bones.size / 48, am::kMaxBones));
    if (!nbones) return;
    c.actors.begin(now);
    // (its pose as this draw reads it: the stream's uniform updates over the game's memory)
    uint8_t pose[am::pose_bytes(am::kMaxBones)];
    std::memset(pose, 0, 16);
    ub_read(object.addr + 0x40, pose, 12), ub_read(bones.addr, pose + 16, (size_t)nbones * 48);
    c.actors.add(m, depth, pose, nbones);
}

bool temporal_kept() { return temporal_on && st().kept; }

bool temporal_upscale(uint64_t program, const nvn_tex& in, const nvn_view* in_view, const nvn_tex& out, const nvn_view* out_view) {
    Chain& s = st();
    const uint32_t ow = std::max(1u, out.d.width), oh = std::max(1u, out.d.height);
    const uint32_t rw = in.d.width, rh = in.d.height;
    s.out_w = ow, s.out_h = oh;   // (what the next scene draws are taken against)
    s.kept = false;
    release_retired(s), tidy(false);   // (before the failure's return: what stop let go is released too)
    const int run = engine.load();
    if (has_failed(s, run)) return false;
    const int64_t now = presents_now();
    // (a later pass of the network into the picture XeSS drew this frame: it is drawn, and its history is not run twice)
    if (s.last_frame == now && now && s.last_out == out.gpu) return s.kept = true;
    // (each frame's own camera, as the Vulkan back end's: a frame whose scene was not noted is not drawn with the camera, jitter
    // and depth of the one before)
    const Scene k = s.scene;
    s.scene.valid = false;
    am::Frame actors = std::move(s.actors);   // (kept below as the next frame's `before` if the engine draws this one)
    s.actors = {};
    if (!k.valid || now - k.frame > 1) return fail(s, "no scene camera this frame");
    if (rw != k.width || rh != k.height) return fail(s, "the input is not the scene's size");
    if (!target_live(k.depth_gpu, k.depth)) return fail(s, "the scene's depth target was let go");
    if (k.depth->d.width != rw || k.depth->d.height != rh || std::max(k.depth->d.samples, 1) != 1)
        return fail(s, "unexpected scene depth");
    actors.only(k.depth);
    if (!mkwvk::dlss_checks::scene_size_fits(rw, rh, ow, oh)) return fail(s, "unexpected output");
    // (the jitter in render pixels, x right and y down. The host made it for the render size it was last given (the publish
    // below, a frame or two behind); when the game's dynamic resolution draws this frame larger, the offset grows with it,
    // past half a pixel at the sequence's edges, which XeSS refuses (xess_d3d12.h: each in [-0.5, 0.5]). A little past is held
    // at the half (kJitterSlack); further, the stand-in draws this frame, the history kept for the next (the motion is taken
    // to the frame XeSS drew last), and the host is given this size)
    float jitter[2];
    const int fit = xess_jitter(k.cam.jitter, rw, rh, jitter);
    if (!fit) {
        s.jitter.publish(rw, rh, (uint32_t)dlss_jitter_phases(rw, rh, ow, oh), (uint64_t)now);
        s.window.skipped++;
        if (!s.told_jitter) {
            s.told_jitter = true;
            logf("d3d12: %s: not this frame (its jitter %+.3f %+.3f px, past half a pixel: the scene grew to %ux%u "
                 "since the jitter was made): the upscale stand-in draws it; counted from now on",
                 name(), jitter[0], jitter[1], rw, rh);
        }
        return false;
    }
    if (fit == 2) s.window.held++;
    static BuiltinPass* const prep =
        builtin_pass("the upscaler's inputs (dlss_prep.comp)", DLSS_PREP_COMP_SPV, sizeof DLSS_PREP_COMP_SPV / 4, 2, 3);
    static BuiltinPass* const outp =
        builtin_pass("the upscaler's picture into the game's (dlss_out.comp)", DLSS_OUT_COMP_SPV, sizeof DLSS_OUT_COMP_SPV / 4, 1, 1);
    if (!prep || !outp) return stop(s, "its passes do not translate");
    uint32_t iw = rw, ih = rh;
    const char* why = nullptr;
    // (FSR's passes take the depth reversed, 1 at the near plane: fsr3_math.h)
    mkwvk::fsr3_math::Camera camera;
    if (run == kFsr3 && !mkwvk::fsr3_math::camera_from_projection(k.cam.projection, camera)) return fail(s, "the scene's projection is not one it takes");
    const int ready = run == kFsr3 ? fsr3_prepare(rw, rh, ow, oh, &why) : xess_prepare(rw, rh, ow, oh, native, &iw, &ih, &why);
    if (ready < 0) return stop(s, why ? why : "it failed");
    if (ready == 0) return fail(s, why ? why : "not this frame");
    if (ready == 2) s.last_frame = 0;   // (made just now: a new history, also when an image below is not made this frame)
    if (!make(s, s.color, DXGI_FORMAT_R16G16B16A16_FLOAT, iw, ih, "CreateCommittedResource (the upscaler's colour)") ||
        !make(s, s.depth, DXGI_FORMAT_R32_FLOAT, iw, ih, "CreateCommittedResource (the upscaler's depth)") ||
        !make(s, s.motion, DXGI_FORMAT_R16G16_FLOAT, iw, ih, "CreateCommittedResource (the upscaler's motion)", actors_on()) ||
        !make(s, s.output, DXGI_FORMAT_R16G16B16A16_FLOAT, ow, oh, "CreateCommittedResource (the upscaler's picture)"))
        return fail(s, "its images were not made");

    // (the motion without the jitter: from this frame's jittered clip space to the frame before's without its jitter. A jitter
    // moves clip x by jitter * w: taken off the previous matrix's first two rows)
    bool reset = !s.last_frame || now - s.last_frame > 2;
    struct {
        float reproject[16];
        float jitter[2];
        int32_t size[2];
        int32_t flags;
    } pc{};
    static_assert(sizeof pc == 21 * 4, "dlss_prep.comp's push constants");
    float previous[16];
    std::memcpy(previous, s.last_vp, sizeof previous);
    mkwvk::dlss_math::unjitter(previous, s.last_jitter);
    const bool motion = !reset && mkwvk::dlss_math::reprojection(k.cam.current, previous, pc.reproject);
    if (!motion) reset = true;   // (without a valid reprojection, the history has no mapping to this camera)
    pc.jitter[0] = k.cam.jitter[0], pc.jitter[1] = k.cam.jitter[1];
    pc.size[0] = (int32_t)rw, pc.size[1] = (int32_t)rh;
    pc.flags = (motion ? 1 : 0) | (camera.flip_depth ? 8 : 0);

    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return false;
    std::vector<D3D12_RESOURCE_BARRIER> b;
    b.reserve(4);
    for (Image* im : {&s.color, &s.depth, &s.motion, &s.output}) to(*im, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, b);
    flush_barriers(l, b);
    const D3D12_SAMPLER_DESC samplers[2] = {point_sampler(), point_sampler()};
    // (its views: the scene as the network samples it and its depth, then the colour, depth and motion it writes)
    const bool prepped = builtin_dispatch(
        prep,
        [&](const D3D12_CPU_DESCRIPTOR_HANDLE* at) {
            if (!texture_srv(&in, in_view, D3D12_SRV_DIMENSION_TEXTURE2D, at[0]) || !depth_srv(k.depth, at[1])) return false;
            uav(s.color, at[2]), uav(s.depth, at[3]), uav(s.motion, at[4]);
            return true;
        },
        samplers, &pc, sizeof pc, (rw + 7) / 8, (rh + 7) / 8);
    if (!prepped) return fail(s, "its inputs were not made: the scene or its depth was refused");
    if (motion) actors_draw(s, actors, k.cam, previous, k.depth, rw, rh);
    const char* const look = getenv("RX_VK_DLSS_DEBUG");
    if (look && !std::strcmp(look, "motion")) {   // (the motion in the picture's place, as on Vulkan)
        if (!(l = cmd())) return false;
        to(s.motion, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, b), flush_barriers(l, b);
        pc.flags = 4;
        builtin_dispatch(
            prep,
            [&](const D3D12_CPU_DESCRIPTOR_HANDLE* at) {
                if (!texture_srv(&in, in_view, D3D12_SRV_DIMENSION_TEXTURE2D, at[0]) || !depth_srv(k.depth, at[1])) return false;
                uav(s.color, at[2]), uav(s.depth, at[3]), uav(s.motion, at[4]);
                return true;
            },
            samplers, &pc, sizeof pc, (rw + 7) / 8, (rh + 7) / 8);
    }
    if (!(l = cmd())) return false;   // (the dispatch may have sent the list on and opened another)
    for (Image* im : {&s.color, &s.depth, &s.motion}) to(*im, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, b);
    flush_barriers(l, b);

    bool drawn;
    if (run == kFsr3) {
        Fsr3Frame f;
        f.color = &s.color, f.depth = &s.depth, f.motion = &s.motion, f.output = &s.output;
        f.jitter[0] = jitter[0], f.jitter[1] = jitter[1];
        f.jitter_phases = (uint32_t)std::max(1, dlss_jitter_phases(rw, rh, ow, oh));
        f.camera = camera, f.reset = reset;
        drawn = fsr3_execute(f);
        if (!(l = cmd())) return false;   // (its dispatches may have sent the list on)
    } else {
        XessFrame f;
        f.color = s.color.res.get(), f.depth = s.depth.res.get(), f.motion = s.motion.res.get(), f.output = s.output.res.get();
        f.render_w = rw, f.render_h = rh;
        f.jitter[0] = jitter[0], f.jitter[1] = jitter[1];
        f.reset = reset;
        drawn = xess_execute(cmd_direct(), f);   // (the list itself: Intel records on it, RX_D3D12_RECORDER settled)
        // (Intel's passes set descriptor heaps, a root signature and pipelines of their own: the next draw or dispatch sets this
        // back end's again; and may copy, after which the next draw begins a list of its own, as after a copy of this back end's)
        list_state_lost();
        list_copied();
    }
    for (Image* im : {&s.color, &s.depth, &s.motion}) to(*im, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, b);
    if (!drawn) {
        flush_barriers(l, b);
        s.last_frame = 0;
        return run == kFsr3 ? fail(s, "a pass was not recorded") : stop(s, "its execution failed");
    }
    to(s.output, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, b);
    flush_barriers(l, b);
    if (run == kXess && xefg_proxy()) {   // (XeSS Frame Generation: the frame's depth and motion, as they are until the present: d3d_xefg.cpp)
        XefgFrame g;
        g.depth = s.depth.res.get(), g.motion = s.motion.res.get(), g.state = s.depth.state;
        g.render_w = rw, g.render_h = rh;
        std::memcpy(g.projection, k.cam.projection, sizeof g.projection);
        std::memcpy(g.view_projection, k.cam.current, sizeof g.view_projection);
        g.clip_jitter[0] = k.cam.jitter[0], g.clip_jitter[1] = k.cam.jitter[1];
        g.jitter[0] = jitter[0], g.jitter[1] = jitter[1];
        g.reset = reset;
        if (s.motion.state == g.state) xefg_tag(g);
    }
    if (!s.told_camera && k.cam.near_z > 0.0f) {
        s.told_camera = true;
        logf("d3d12: %s: the scene's camera: near %.3f, far %.1f, vertical field of view %.1f degrees", name(), k.cam.near_z,
             k.cam.far_z, k.cam.fov_y * 57.29578f);
    }
    // (XeSS's picture, square-root encoded as its input was, squared back into the network's output: its R11G11B10F image)
    const int32_t opc[2] = {(int32_t)ow, (int32_t)oh};
    const D3D12_SAMPLER_DESC osamp = point_sampler();
    const bool written = builtin_dispatch(
        outp,
        [&](const D3D12_CPU_DESCRIPTOR_HANDLE* at) {
            srv(s.output, at[0]);
            ImageUse u;
            u.as = DXGI_FORMAT_R11G11B10_FLOAT;
            u.written = true;
            return texture_uav(&out, out_view, u, at[1]);
        },
        &osamp, opc, sizeof opc, (ow + 7) / 8, (oh + 7) / 8);
    if ((l = cmd())) {
        to(s.output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, b);
        flush_barriers(l, b);
    }
    // (the history goes on whatever the out pass did: XeSS drew this frame)
    if (run == kFsr3) {
        s.drawn.depth = &s.depth, s.drawn.motion = &s.motion, s.drawn.camera = camera, s.drawn.reset = reset;
        s.drawn.jitter[0] = jitter[0], s.drawn.jitter[1] = jitter[1];
        s.drawn_at = now;
    }
    s.last_frame = now, s.last_out = out.gpu;
    s.before = std::move(actors), s.before_time = std::chrono::steady_clock::now();
    std::memcpy(s.last_vp, k.cam.current, sizeof s.last_vp);
    s.last_jitter[0] = k.cam.jitter[0], s.last_jitter[1] = k.cam.jitter[1];
    s.jitter.publish(rw, rh, (uint32_t)dlss_jitter_phases(rw, rh, ow, oh), (uint64_t)now);
    Chain::Window& w = s.window;
    if (s.last_w && (s.last_w != rw || s.last_h != rh)) w.sizes++;
    s.last_w = rw, s.last_h = rh;
    w.min_w = std::min(w.min_w, rw), w.min_h = std::min(w.min_h, rh), w.max_w = std::max(w.max_w, rw), w.max_h = std::max(w.max_h, rh);
    if (++w.frames == kWindow) {
        logf("d3d12: %s: its last %u frames: render sizes %ux%u to %ux%u (%u changes of size); the jitter past half a "
             "pixel in %u of them, held at the half, and in %u more the stand-in drew",
             name(), w.frames, w.min_w, w.min_h, w.max_w, w.max_h, w.sizes, w.held, w.skipped);
        if (w.actors)
            logf("d3d12: %s: actor motion: of %.1f skinned draws a frame %.1f had their own motion", name(), (double)w.actors / w.frames,
                 (double)w.moved / w.frames);
        w = Chain::Window{};
    }
    if (!written) return fail(s, "its picture was not written: the network's output was refused");
    if (s.reason) logf("d3d12: %s draws the upscale again (present %lld)", name(), (long long)now);
    s.reason = nullptr;
    if (!s.drew_before) {
        s.drew_before = true;
        logf("d3d12: %s draws the game's upscale: %ux%u -> %ux%u (%s), at program %llu", name(), rw, rh, ow, oh, run == kXess ? xess_preset_name() : "its own passes",
             (unsigned long long)program);
    }
    return true;
}

const TemporalScene* temporal_scene(int64_t now) {
    const Chain& s = st();
    return temporal_on && engine.load() == kFsr3 && s.drawn_at == now && s.depth.res && s.motion.res ? &s.drawn : nullptr;
}

MkwVkJitter temporal_jitter_sample() {
    Chain& s = st();
    if (!temporal_on || has_failed(s, engine.load())) return {};
    return s.jitter.read((uint64_t)presents_now());
}

}  // namespace d3d
