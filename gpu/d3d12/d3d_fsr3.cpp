// (longshot) AMD FSR 3.1's upscaler: AMD's own passes (third_party/fidelityfx-sdk), as the Vulkan back end compiles them
// (gpu/vk/shaders/fsr3_*_comp_spv.h), translated to DXIL here. What each pass binds, the images' formats and sizes, the constants and
// the order are gpu/vk/vk_fsr3.cpp's, which has them from AMD's ffx_fsr3upscaler.cpp: a change there belongs here too
// (tests/test_d3d12_fsr3.py holds the two together).
//
// The pyramids are the variants without wave operations, which need nothing of the driver that the other passes do not.
#include "d3d_fsr3.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <thread>
#include <utility>
#include <vector>

#include "../vk/shaders/fsr3_accumulate_comp_spv.h"
#include "../vk/shaders/fsr3_luma_instability_comp_spv.h"
#include "../vk/shaders/fsr3_luma_pyramid_nowave_comp_spv.h"
#include "../vk/shaders/fsr3_prepare_inputs_comp_spv.h"
#include "../vk/shaders/fsr3_prepare_reactivity_comp_spv.h"
#include "../vk/shaders/fsr3_shading_change_comp_spv.h"
#include "../vk/shaders/fsr3_shading_change_pyramid_nowave_comp_spv.h"

namespace d3d {
namespace {
using namespace pass_image;

enum PassId { kPrepareInputs, kLumaPyramid, kShadingChangePyramid, kShadingChange, kPrepareReactivity, kLumaInstability, kAccumulate, kPasses };
struct PassInfo {
    const char* name;
    const uint32_t* spv;
    size_t words;
    uint32_t constants, textures, images;
};
#define PASS(name, spv, u, t, i) PassInfo{"FSR 3.1's " name, spv, sizeof spv / 4, u, t, i}
const PassInfo kPass[kPasses] = {
    PASS("prepare_inputs", FSR3_PREPARE_INPUTS_COMP_SPV, 1, 3, 5),
    PASS("luma_pyramid", FSR3_LUMA_PYRAMID_NOWAVE_COMP_SPV, 2, 2, 9),
    PASS("shading_change_pyramid", FSR3_SHADING_CHANGE_PYRAMID_NOWAVE_COMP_SPV, 2, 4, 7),
    PASS("shading_change", FSR3_SHADING_CHANGE_COMP_SPV, 1, 1, 1),
    PASS("prepare_reactivity", FSR3_PREPARE_REACTIVITY_COMP_SPV, 1, 9, 3),
    PASS("luma_instability", FSR3_LUMA_INSTABILITY_COMP_SPV, 1, 7, 2),
    PASS("accumulate", FSR3_ACCUMULATE_COMP_SPV, 1, 9, 3),
};
#undef PASS

std::atomic<int> made{0};        // (fsr3_state)
BuiltinPass* passes[kPasses];   // (written before made is 4)

/// cbFSR3Upscaler (ffx_fsr3upscaler_callbacks_glsl.h), as gpu/vk/vk_fsr3.cpp Constants
struct Constants {
    int32_t render_size[2], previous_render_size[2], upscale_size[2], previous_upscale_size[2], max_render_size[2], max_upscale_size[2];
    float device_to_view_depth[4];
    float jitter[2], previous_jitter[2], motion_vector_scale[2], downscale_factor[2], motion_vector_jitter_cancellation[2];
    float tan_half_fov, jitter_phase_count, delta_time, delta_pre_exposure, view_space_to_meters, frame_index;
    float velocity_factor, reactiveness_scale, shading_change_scale, accumulation_added_per_frame, min_disocclusion_accumulation;
};
static_assert(sizeof(Constants) == 148, "cbFSR3Upscaler's layout");
struct SpdConstants {
    uint32_t mips, num_work_groups, work_group_offset[2], render_size[2];
};
constexpr uint32_t kSpdLevels = 6;

/// An image of the passes, and the level bound where they write one
struct At {
    Image* im;
    uint32_t level = 0;
    At(Image& i, uint32_t l = 0) : im(&i), level(l) {}
};

struct Fsr3Images {
    // (the pairs change places each frame)
    Image accumulation[2], luma[2], luma_history[2], upscaled[2];
    Image farthest_depth, shading_change, new_locks, spd_mips, farthest_depth_mip1, dilated_motion, dilated_depth, nearest_depth,
        reactive_masks, frame_info, spd_atomic, lanczos, no_reactive;
    uint32_t rw = 0, rh = 0, ow = 0, oh = 0;
    bool whole = false;   // (every image there)
    bool lut = false;     // (the Lanczos weights are in theirs)
    bool fresh = true;    // (no frame drawn since they were made)
    uint32_t parity = 0;
    float previous_jitter[2]{}, frame_index = 0.0f;
    std::chrono::steady_clock::time_point last{};
    std::vector<std::pair<uint64_t, ID3D12Resource*>> gone;
    ViewHeap clears;      // (the cleared images' views where no shader sees them, as Direct3D wants them)
    D3D12_CPU_DESCRIPTOR_HANDLE clear_at[4 + kSpdLevels + 1]{};
    std::vector<Image*> images() {
        std::vector<Image*> a{&farthest_depth, &shading_change, &new_locks, &spd_mips, &farthest_depth_mip1, &dilated_motion, &dilated_depth,
                              &nearest_depth, &reactive_masks, &frame_info, &spd_atomic, &lanczos, &no_reactive};
        for (int i = 0; i < 2; i++) a.insert(a.end(), {&accumulation[i], &luma[i], &luma_history[i], &upscaled[i]});
        return a;
    }
};
Fsr3Images& st() {
    static Fsr3Images& s = *new Fsr3Images;   // (never destroyed, as the device)
    return s;
}
enum ClearSlot { kClearNearest, kClearAtomic, kClearInfo, kClearAccumulation, kClearMips = kClearAccumulation + 2 };

void drop(Fsr3Images& s) {
    for (Image* im : s.images()) {
        if (im->res) s.gone.emplace_back(dev.signaled + 1, std::exchange(im->res.p, nullptr));
        im->width = im->height = im->levels = 0;
    }
    s.whole = s.lut = false;
    s.rw = s.rh = s.ow = s.oh = 0;
}

bool make_images(Fsr3Images& s, uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh) {
    struct Want {
        Image* im;
        DXGI_FORMAT format;
        uint32_t w, h, levels;
    };
    const uint32_t hw = std::max(1u, rw / 2), hh = std::max(1u, rh / 2);
    const uint32_t spd = std::min((uint32_t)std::floor(std::log2((float)std::max(hw, hh))) + 1, kSpdLevels);
    std::vector<Want> want{
        {&s.farthest_depth, DXGI_FORMAT_R16_FLOAT, rw, rh, 1}, {&s.shading_change, DXGI_FORMAT_R8_UNORM, hw, hh, 1},
        {&s.new_locks, DXGI_FORMAT_R8_UNORM, ow, oh, 1}, {&s.spd_mips, DXGI_FORMAT_R16G16_FLOAT, hw, hh, spd},
        {&s.farthest_depth_mip1, DXGI_FORMAT_R16_FLOAT, hw, hh, 1}, {&s.dilated_motion, DXGI_FORMAT_R16G16_FLOAT, rw, rh, 1},
        {&s.dilated_depth, DXGI_FORMAT_R32_FLOAT, rw, rh, 1}, {&s.nearest_depth, DXGI_FORMAT_R32_UINT, rw, rh, 1},
        {&s.reactive_masks, DXGI_FORMAT_R8G8B8A8_UNORM, rw, rh, 1}, {&s.frame_info, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 1, 1},
        {&s.spd_atomic, DXGI_FORMAT_R32_UINT, 1, 1, 1}, {&s.lanczos, DXGI_FORMAT_R16_SNORM, 128, 1, 1},
        {&s.no_reactive, DXGI_FORMAT_R8_UNORM, 1, 1, 1}};
    for (int i = 0; i < 2; i++) {
        want.push_back({&s.accumulation[i], DXGI_FORMAT_R8_UNORM, rw, rh, 1});
        want.push_back({&s.luma[i], DXGI_FORMAT_R16_FLOAT, rw, rh, 1});
        want.push_back({&s.luma_history[i], DXGI_FORMAT_R8G8B8A8_UNORM, rw, rh, 1});
        want.push_back({&s.upscaled[i], DXGI_FORMAT_R16G16B16A16_FLOAT, ow, oh, 1});
    }
    uint64_t bytes = 0;
    for (const Want& k : want) bytes += image_bytes(k.format, k.w, k.h, k.levels);
    if (!memory_room(bytes, "AMD FSR 3.1's images")) return false;
    for (const Want& k : want)   // (the weights and the empty mask are only read)
        if (!make(*k.im, k.format, k.w, k.h, "CreateCommittedResource (an image of AMD FSR 3.1's)", k.levels,
                  k.im != &s.lanczos && k.im != &s.no_reactive))
            return false;
    if (!s.clears.heap) {
        if (!s.clears.create(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, (UINT)std::size(s.clear_at))) return false;
        for (D3D12_CPU_DESCRIPTOR_HANDLE& h : s.clear_at) s.clears.alloc(&h);
    }
    uav(s.nearest_depth, s.clear_at[kClearNearest]), uav(s.spd_atomic, s.clear_at[kClearAtomic]), uav(s.frame_info, s.clear_at[kClearInfo]);
    for (int i = 0; i < 2; i++) uav(s.accumulation[i], s.clear_at[kClearAccumulation + i]);
    for (uint32_t k = 0; k < spd; k++) uav(s.spd_mips, s.clear_at[kClearMips + k], k);
    if (&s == &st()) logf("d3d12: AMD FSR 3.1: %ux%u to %ux%u, %.1f MB of images", rw, rh, ow, oh, (double)bytes / 1048576.0);
    return true;
}

bool clear(Fsr3Images& s, Image& im, int slot, const float* floats, uint32_t level = 0) {
    return builtin_clear([&](D3D12_CPU_DESCRIPTOR_HANDLE at) { uav(im, at, level); }, s.clear_at[slot], im.res.get(), floats);
}

/// The Lanczos weights accumulate reads: 128 of them, as AMD's library makes them
bool put_weights(Fsr3Images& s) {
    ID3D12Resource* from = nullptr;
    uint64_t at = 0;
    uint8_t* const p = ring_upload(256, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &from, &at);
    ID3D12GraphicsCommandList* l = p ? cmd() : nullptr;
    if (!l) return false;
    int16_t w[128];
    for (int i = 0; i < 128; i++) {
        const float x = 2.0f * (float)i / 127.0f, px = 3.14159265358979f * x;
        const float y = std::abs(x) < FLT_EPSILON ? 1.0f : (std::sin(px) / px) * (std::sin(0.5f * px) / (0.5f * px));
        w[i] = (int16_t)std::lround(y * 32767.0f);
    }
    std::memcpy(p, w, sizeof w);
    D3D12_TEXTURE_COPY_LOCATION a{}, b{};
    a.pResource = from, a.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    a.PlacedFootprint.Offset = at;
    a.PlacedFootprint.Footprint = {DXGI_FORMAT_R16_SNORM, 128, 1, 1, 256};
    b.pResource = s.lanczos.res.get(), b.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    l->CopyTextureRegion(&b, 0, 0, 0, &a, nullptr);
    list_copied();
    return s.lut = true;
}

/// One pass: its textures and images in their states, then its dispatch
bool run(PassId id, std::initializer_list<At> textures, std::initializer_list<At> images, const Constants& k, const SpdConstants& spd,
         uint32_t gx, uint32_t gy) {
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return false;
    thread_local std::vector<D3D12_RESOURCE_BARRIER> b;
    for (const At& t : textures) to(*t.im, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, b);
    for (const At& i : images) to(*i.im, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, b);
    flush_barriers(l, b);
    D3D12_SAMPLER_DESC samplers[2]{};   // (AMD's two, at bindings 1000 and 1001: the nearest texel, and linear)
    for (D3D12_SAMPLER_DESC& d : samplers) {
        d.AddressU = d.AddressV = d.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        d.MaxAnisotropy = 1, d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER, d.MaxLOD = D3D12_FLOAT32_MAX;
    }
    samplers[0].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT, samplers[1].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    const void* const constants[2] = {&k, &spd};
    const uint32_t bytes[2] = {sizeof k, sizeof spd};
    return builtin_dispatch(
        passes[id],
        [&](const D3D12_CPU_DESCRIPTOR_HANDLE* at) {
            for (const At& t : textures) srv(*t.im, *at++);
            for (const At& i : images) uav(*i.im, *at++, i.level);
            return true;
        },
        samplers, nullptr, 0, std::max(1u, gx), std::max(1u, gy), constants, bytes);
}

void make_passes() {
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kPasses; i++) {
        const PassInfo& p = kPass[i];
        passes[i] = builtin_make(p.name, p.spv, p.words, p.constants, p.textures, p.images, 2);
        if (!passes[i]) {
            logf("d3d12: AMD FSR 3.1 does not run here: %s was not made", p.name);
            made.store(3);
            return;
        }
    }
    logf("d3d12: AMD FSR 3.1: its passes are made (%.1f s)", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    made.store(4);
}

}  // namespace

void fsr3_start() {
    int expected = 0;
    if (made.compare_exchange_strong(expected, 1)) std::thread(make_passes).detach();
}

int fsr3_state() { return made.load(); }

static void tidy(Fsr3Images& s, bool all) {
    if (all) drop(s);
    if (s.gone.empty()) return;
    const uint64_t done = dev.fence ? dev.fence->GetCompletedValue() : 0;
    std::erase_if(s.gone, [done](const auto& x) { return x.first <= done && (x.second->Release(), true); });
}

void fsr3_tidy(bool all) { tidy(st(), all); }

static int prepare(Fsr3Images& s, uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh, const char** why) {
    if (s.whole && s.rw == rw && s.rh == rh && s.ow == ow && s.oh == oh) return 1;
    drop(s);
    if (!make_images(s, rw, rh, ow, oh)) {
        drop(s);
        return *why = "no room for its images", 0;
    }
    s.rw = rw, s.rh = rh, s.ow = ow, s.oh = oh;
    s.whole = s.fresh = true, s.parity = 0;
    return 2;
}

int fsr3_prepare(uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh, const char** why) {
    if (made.load() != 2) return *why = "its passes are not ready", 0;
    return prepare(st(), rw, rh, ow, oh, why);
}

static bool execute(Fsr3Images& s, const Fsr3Frame& f) {
    if (!s.whole || !f.color || !f.depth || !f.motion || !f.output) return false;
    const bool reset = f.reset || s.fresh;
    const auto now = std::chrono::steady_clock::now();
    const float seconds = reset ? 1.0f / 60.0f : std::clamp(std::chrono::duration<float>(now - s.last).count(), 0.0f, 0.25f);
    s.last = now;

    Constants k{};
    const int32_t render[2] = {(int32_t)s.rw, (int32_t)s.rh}, upscale[2] = {(int32_t)s.ow, (int32_t)s.oh};
    for (int i = 0; i < 2; i++) {   // (one size while its images stand: the frame before's too)
        k.render_size[i] = k.previous_render_size[i] = k.max_render_size[i] = render[i];
        k.upscale_size[i] = k.previous_upscale_size[i] = k.max_upscale_size[i] = upscale[i];
        k.jitter[i] = f.jitter[i];
        k.previous_jitter[i] = s.fresh ? f.jitter[i] : s.previous_jitter[i];
        k.motion_vector_scale[i] = 1.0f / (float)render[i];
        k.downscale_factor[i] = (float)render[i] / (float)upscale[i];
        s.previous_jitter[i] = f.jitter[i];
    }
    std::memcpy(k.device_to_view_depth, f.camera.device_to_view_depth, sizeof k.device_to_view_depth);
    k.tan_half_fov = f.camera.tan_half_fov_x;
    k.jitter_phase_count = (float)std::max(1u, f.jitter_phases);
    k.delta_time = seconds;
    k.delta_pre_exposure = 1.0f;
    k.view_space_to_meters = 1.0f;
    s.frame_index = reset ? 0.0f : s.frame_index + 1.0f;
    k.frame_index = s.frame_index;
    k.velocity_factor = k.reactiveness_scale = k.shading_change_scale = 1.0f;   // (AMD's own values from here)
    k.accumulation_added_per_frame = 1.0f / 3.0f;
    k.min_disocclusion_accumulation = -1.0f / 3.0f;
    const uint32_t spd_x = (s.rw - 1) / 64 + 1, spd_y = (s.rh - 1) / 64 + 1;
    SpdConstants spd{};
    spd.mips = (uint32_t)std::min(std::floor(std::log2((float)std::max(s.rw, s.rh))), 12.0f);
    spd.num_work_groups = spd_x * spd_y;
    spd.render_size[0] = s.rw, spd.render_size[1] = s.rh;

    s.whole = false;   // (until every pass is recorded: a frame cut short leaves no history worth keeping)
    if (!s.lut && !put_weights(s)) return false;
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return false;
    std::vector<D3D12_RESOURCE_BARRIER> b;
    const uint32_t p = s.parity, q = p ^ 1u;
    for (Image* im : {&s.nearest_depth, &s.spd_atomic, &s.spd_mips, &s.accumulation[p], &s.frame_info})
        to(*im, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, b);
    flush_barriers(l, b);
    const float zero[4]{}, info[4] = {-1.0f, 1.0f, 0.0f, 0.0f};
    bool ok = clear(s, s.nearest_depth, kClearNearest, nullptr) && clear(s, s.spd_atomic, kClearAtomic, nullptr);
    for (uint32_t i = 0; i < s.spd_mips.levels && ok; i++) ok = clear(s, s.spd_mips, kClearMips + (int)i, zero, i);
    if (reset && ok) ok = clear(s, s.accumulation[p], kClearAccumulation + (int)p, zero) && clear(s, s.frame_info, kClearInfo, info);
    if (!ok || !(l = cmd())) return false;
    stores_seen(l);

    const auto mip = [&](uint32_t level) { return At(s.spd_mips, std::min(level, s.spd_mips.levels - 1)); };
    const auto groups = [](uint32_t size) { return (std::max(1u, size) + 7) / 8; };
    Image& luma = s.luma[p];
    ok = run(kPrepareInputs, {*f.motion, *f.depth, *f.color}, {s.dilated_motion, s.dilated_depth, s.nearest_depth, s.farthest_depth, luma}, k,
             spd, groups(s.rw), groups(s.rh)) &&
         run(kLumaPyramid, {luma, s.farthest_depth},
             {s.spd_atomic, s.frame_info, mip(0), mip(1), mip(2), mip(3), mip(4), mip(5), s.farthest_depth_mip1}, k, spd, spd_x, spd_y);
    // (both pyramids count their groups in the one counter, and the last one through makes the small levels: from 0 for each)
    ok = ok && clear(s, s.spd_atomic, kClearAtomic, nullptr);
    if (!ok || !(l = cmd())) return false;
    stores_seen(l);
    ok = run(kShadingChangePyramid, {luma, s.luma[q], s.dilated_motion, s.frame_info},
             {s.spd_atomic, mip(0), mip(1), mip(2), mip(3), mip(4), mip(5)}, k, spd, spd_x, spd_y) &&
         run(kShadingChange, {s.spd_mips}, {s.shading_change}, k, spd, groups(s.rw / 2), groups(s.rh / 2)) &&
         run(kPrepareReactivity,
             {s.nearest_depth, s.dilated_motion, s.dilated_depth, s.no_reactive, s.no_reactive, s.accumulation[p], s.shading_change, luma,
              s.frame_info},
             {s.reactive_masks, s.new_locks, s.accumulation[q]}, k, spd, groups(s.rw), groups(s.rh)) &&
         run(kLumaInstability, {s.frame_info, s.reactive_masks, s.dilated_motion, s.frame_info, s.luma_history[p], s.farthest_depth_mip1, luma},
             {s.luma_history[q], s.farthest_depth}, k, spd, groups(s.rw), groups(s.rh)) &&
         run(kAccumulate,
             {s.frame_info, s.reactive_masks, s.dilated_motion, s.upscaled[p], s.lanczos, s.farthest_depth_mip1, luma, s.farthest_depth, *f.color},
             {s.upscaled[q], *f.output, s.new_locks}, k, spd, groups(s.ow), groups(s.oh));
    if (!ok) return false;
    s.parity = q;
    s.whole = true, s.fresh = false;
    return true;
}

bool fsr3_execute(const Fsr3Frame& f) { return execute(st(), f); }

// ---------------------------------------------------------------- the passes tried (fsr3_try)

namespace {
constexpr uint32_t kTryIn = 64, kTryOut = 128, kTryFrames = 6;
constexpr float kTryLeft[3] = {0.75f, 0.25f, 0.125f}, kTryRight[3] = {0.125f, 0.25f, 0.75f};   // (its two halves)

struct Trial {
    Fsr3Images images;
    Image color, depth, motion, output;
    Answer answer;
};

uint16_t half_of(float v) {   // (a normal half: the trial's own values)
    uint32_t b;
    std::memcpy(&b, &v, 4);
    return v == 0.0f ? 0 : (uint16_t)((b >> 16 & 0x8000) | (((b >> 23 & 255) - 112) << 10) | (b >> 13 & 1023));
}
float float_of(uint16_t h) {
    const int e = h >> 10 & 31;
    const float m = (float)(h & 1023) / 1024.0f;
    const float v = e == 31 ? NAN : e ? std::ldexp(1.0f + m, e - 15) : std::ldexp(m, -14);
    return h & 0x8000 ? -v : v;
}

bool trial_record(Trial& t) {
    constexpr const char* what = "CreateCommittedResource (AMD FSR 3.1's trial)";
    if (!make(t.color, DXGI_FORMAT_R16G16B16A16_FLOAT, kTryIn, kTryIn, what) || !make(t.depth, DXGI_FORMAT_R32_FLOAT, kTryIn, kTryIn, what) ||
        !make(t.motion, DXGI_FORMAT_R16G16_FLOAT, kTryIn, kTryIn, what) ||
        !make(t.output, DXGI_FORMAT_R16G16B16A16_FLOAT, kTryOut, kTryOut, what))
        return false;
    const char* why = "";
    if (!prepare(t.images, kTryIn, kTryIn, kTryOut, kTryOut, &why)) return false;
    // (a still picture of two halves on a plane in front of a camera of 90 degrees)
    Fsr3Frame f;
    const float projection[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, -20, 0, 0, -1, 0};   // (near 10, no far plane)
    if (!mkwvk::fsr3_math::camera_from_projection(projection, f.camera)) return false;
    const bool filled = put_texels(t.color, [](uint32_t x, uint32_t, uint8_t* texel) {
        const float* c = x < kTryIn / 2 ? kTryLeft : kTryRight;
        const uint16_t v[4] = {half_of(c[0]), half_of(c[1]), half_of(c[2]), half_of(1.0f)};
        std::memcpy(texel, v, 8);
    }) && put_texels(t.depth, [](uint32_t, uint32_t, uint8_t* texel) {
        const float d = 0.1f;
        std::memcpy(texel, &d, 4);
    });
    if (!filled) return false;
    f.color = &t.color, f.depth = &t.depth, f.motion = &t.motion, f.output = &t.output;
    f.jitter_phases = 32;
    for (uint32_t i = 0; i < kTryFrames; i++) {
        f.jitter[0] = i & 1 ? 0.25f : -0.25f, f.jitter[1] = i & 2 ? 0.25f : -0.25f;
        if (!execute(t.images, f)) return false;
    }
    return ask(t.answer, t.output);
}

/// Whether each half came out in its colour, a border and the seam left out
bool trial_right(Trial& t) {
    uint32_t wrong = 0, seen = 0;
    float first[3]{};
    const bool there = read(t.answer, [&](const uint8_t* p, uint32_t pitch) {
        for (uint32_t y = 16; y < kTryOut - 16; y++)
            for (uint32_t x = 16; x < kTryOut - 16; x++) {
                if (x >= kTryOut / 2 - 12 && x < kTryOut / 2 + 12) continue;
                uint16_t v[4];
                std::memcpy(v, p + (size_t)y * pitch + x * 8, 8);
                const float* c = x < kTryOut / 2 ? kTryLeft : kTryRight;
                bool ok = true;
                for (int i = 0; i < 3; i++) ok = ok && std::fabs(float_of(v[i]) - c[i]) <= 0.05f;   // (a NaN is not)
                if (!ok && !wrong++)
                    for (int i = 0; i < 3; i++) first[i] = float_of(v[i]);
                seen++;
            }
    });
    if (wrong) logf("d3d12: AMD FSR 3.1's trial: %u of %u pixels are not the picture's, the first %.3f %.3f %.3f", wrong, seen, first[0], first[1], first[2]);
    return there && wrong * 50 <= seen;
}
}  // namespace

void fsr3_try() {
    static Trial* t = nullptr;   // (replay_mu)
    if (made.load() != 4) return;
    if (!t) {
        t = new Trial;
        if (!trial_record(*t)) {   // (what the open list has of it stays: a GPU may still read it)
            logf("d3d12: AMD FSR 3.1 does not run here: its trial was not recorded");
            made.store(3);
        }
        return;
    }
    if (!t->answer.there()) return;
    const bool right = trial_right(*t);
    delete std::exchange(t, nullptr);
    logf(right ? "d3d12: AMD FSR 3.1: ready (its trial's picture is right)"
               : "d3d12: AMD FSR 3.1 does not run here: its trial's picture is wrong, so the upscale stand-in stays");
    made.store(right ? 2 : 3);
}

}  // namespace d3d
