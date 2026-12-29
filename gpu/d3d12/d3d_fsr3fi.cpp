// (longshot) AMD FSR 3.1's frame interpolation and the optical flow it runs on: AMD's own passes (third_party/fidelityfx-sdk, with
// Longshot's patches of gpu/vk/shaders/recipes.toml), translated to DXIL here. What each pass binds, the images, the constants, the
// order and the sizes are gpu/vk/vk_fsr3fi.cpp's: a change there belongs here too (tests/test_d3d12_fsr3.py holds the two together).
// One made frame, half way: the back end shows no more than one between two of the game's (d3d_framegen.cpp).
#include "d3d_fsr3fi.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <thread>
#include <utility>
#include <vector>

#include "../vk/shaders/fsr3_fi_disocclusion_mask_comp_spv.h"
#include "../vk/shaders/fsr3_fi_game_motion_vector_field_comp_spv.h"
#include "../vk/shaders/fsr3_fi_game_vector_field_inpainting_pyramid_nowave_comp_spv.h"
#include "../vk/shaders/fsr3_fi_inpainting_comp_spv.h"
#include "../vk/shaders/fsr3_fi_inpainting_pyramid_nowave_comp_spv.h"
#include "../vk/shaders/fsr3_fi_interpolate_comp_spv.h"
#include "../vk/shaders/fsr3_fi_optical_flow_vector_field_comp_spv.h"
#include "../vk/shaders/fsr3_fi_reconstruct_and_dilate_comp_spv.h"
#include "../vk/shaders/fsr3_fi_reconstruct_previous_depth_comp_spv.h"
#include "../vk/shaders/fsr3_fi_setup_comp_spv.h"
#include "../vk/shaders/fsr3_of_compute_optical_flow_v5_comp_spv.h"
#include "../vk/shaders/fsr3_of_compute_scd_divergence_comp_spv.h"
#include "../vk/shaders/fsr3_of_filter_optical_flow_v5_comp_spv.h"
#include "../vk/shaders/fsr3_of_generate_scd_histogram_comp_spv.h"
#include "../vk/shaders/fsr3_of_luminance_pyramid_nowave_comp_spv.h"
#include "../vk/shaders/fsr3_of_prepare_luma_comp_spv.h"
#include "../vk/shaders/fsr3_of_scale_optical_flow_v5_comp_spv.h"

namespace d3d {
namespace {
using namespace pass_image;

enum PassId {
    kOfPrepareLuma, kOfPyramid, kOfHistogram, kOfDivergence, kOfSearch, kOfFilter, kOfScale,
    kDilate, kSetup, kPreviousDepth, kGameField, kGamePyramid, kFlowField, kDisocclusion, kInterpolate, kFramePyramid, kInpainting,
    kPasses
};
struct PassInfo {
    const char* name;
    const uint32_t* spv;
    size_t words;
    uint32_t constants, textures, images, samplers;   // (images: the counters' buffer among them)
};
#define PASS(name, spv, u, t, i, s) PassInfo{"FSR 3.1 frame generation's " name, spv, sizeof spv / 4, u, t, i, s}
const PassInfo kPass[kPasses] = {
    PASS("prepare_luma", FSR3_OF_PREPARE_LUMA_COMP_SPV, 1, 1, 1, 0),
    PASS("luminance_pyramid", FSR3_OF_LUMINANCE_PYRAMID_NOWAVE_COMP_SPV, 2, 0, 7, 0),
    PASS("scd_histogram", FSR3_OF_GENERATE_SCD_HISTOGRAM_COMP_SPV, 1, 1, 1, 0),
    PASS("scd_divergence", FSR3_OF_COMPUTE_SCD_DIVERGENCE_COMP_SPV, 1, 0, 4, 0),
    PASS("flow_search", FSR3_OF_COMPUTE_OPTICAL_FLOW_V5_COMP_SPV, 1, 2, 2, 0),
    PASS("flow_filter", FSR3_OF_FILTER_OPTICAL_FLOW_V5_COMP_SPV, 1, 1, 1, 0),
    PASS("flow_scale", FSR3_OF_SCALE_OPTICAL_FLOW_V5_COMP_SPV, 1, 3, 2, 0),
    PASS("reconstruct_and_dilate", FSR3_FI_RECONSTRUCT_AND_DILATE_COMP_SPV, 1, 2, 3, 1),
    PASS("setup", FSR3_FI_SETUP_COMP_SPV, 1, 1, 6, 1),
    PASS("reconstruct_previous_depth", FSR3_FI_RECONSTRUCT_PREVIOUS_DEPTH_COMP_SPV, 1, 4, 1, 1),
    PASS("game_vector_field", FSR3_FI_GAME_MOTION_VECTOR_FIELD_COMP_SPV, 1, 5, 2, 1),
    PASS("game_vector_field_pyramid", FSR3_FI_GAME_VECTOR_FIELD_INPAINTING_PYRAMID_NOWAVE_COMP_SPV, 2, 2, 14, 1),
    PASS("flow_vector_field", FSR3_FI_OPTICAL_FLOW_VECTOR_FIELD_COMP_SPV, 1, 5, 2, 1),
    PASS("disocclusion_mask", FSR3_FI_DISOCCLUSION_MASK_COMP_SPV, 1, 7, 1, 1),
    PASS("interpolate", FSR3_FI_INTERPOLATE_COMP_SPV, 1, 8, 2, 1),
    PASS("inpainting_pyramid", FSR3_FI_INPAINTING_PYRAMID_NOWAVE_COMP_SPV, 2, 1, 14, 1),
    PASS("inpainting", FSR3_FI_INPAINTING_COMP_SPV, 1, 4, 1, 1),
};
#undef PASS

std::atomic<int> made{0};        // (fsr3fi_state)
BuiltinPass* passes[kPasses];   // (written before made is 4)

/// cbFI, as gpu/vk/vk_fsr3fi.cpp Constants
struct Constants {
    int32_t render_size[2], display_size[2];
    float display_size_rcp[2];
    float camera_near, camera_far;
    int32_t upscaler_target_size[2];
    int32_t mode, reset;
    float device_to_view_depth[4];
    float delta_time;
    int32_t hudless_attached_factor, distortion_field_size[2];
    float optical_flow_scale[2];
    int32_t optical_flow_block_size;
    uint32_t dispatch_flags;
    int32_t max_render_size[2];
    int32_t optical_flow_half_res_mode, num_instances;
    int32_t interpolation_rect_base[2], interpolation_rect_size[2];
    float debug_bar_color[3];
    uint32_t back_buffer_transfer_function;
    float min_max_luminance[2];
    float tan_half_fov;
    float interpolation_t;
    float jitter[2], motion_vector_scale[2];
};
static_assert(sizeof(Constants) == 176, "cbFI's layout");
struct PyramidConstants {
    uint32_t mips, num_work_groups, work_group_offset[2];
};
struct OfConstants {
    int32_t input_luma_resolution[2];
    uint32_t pyramid_level, pyramid_level_count;
    int32_t frame_index;
    uint32_t back_buffer_transfer_function;
    float min_max_luminance[2];
};
static_assert(sizeof(OfConstants) == 32, "cbOF's layout");
struct OfSpdConstants {
    uint32_t mips, num_work_groups, work_group_offset[2], num_work_groups_pyramid, pad0, pad1, pad2;
};

constexpr uint32_t kKeepStatic = 1u << 16;   // (the patched passes': the HUD kept where it is, vk_fsr3fi.cpp)
constexpr uint32_t kOfLevels = 7, kOfBlockSize = 8, kPyramidMips = 13, kScdHistogramWidth = 256 * (3 * 3);
constexpr uint32_t kCountersBytes = 16;

/// What a pass binds: an image, at one level (every level without it); null: the counters' buffer
struct At {
    Image* im = nullptr;
    uint32_t level = ~0u;
    At() = default;
    At(Image& i, uint32_t l = ~0u) : im(&i), level(l) {}
};

struct FiImages {
    Image luma[2], flow[2][kOfLevels], vector, confidence, histogram, previous_histogram, scd_temp, scd_output;
    Image dilated_depth, dilated_motion, depth_previous, depth_made, game_x, game_y, flow_x, flow_y, disocclusion, pyramid, previous,
        distortion, made;
    Ref<ID3D12Resource> counters;   // (a raw buffer, always in UNORDERED_ACCESS)
    uint32_t rw = 0, rh = 0, dw = 0, dh = 0;
    uint32_t flow_w[kOfLevels]{}, flow_h[kOfLevels]{};
    bool whole = false, fresh = true, hudless = false;
    uint32_t parity = 0;
    int32_t frame_index = 0;
    std::chrono::steady_clock::time_point last{};
    std::vector<std::pair<uint64_t, ID3D12Resource*>> gone;
    ViewHeap clears;   // (the cleared images' views where no shader sees them)
    D3D12_CPU_DESCRIPTOR_HANDLE clear_at[6 + 2 * kOfLevels]{};
    std::vector<Image*> images() {
        std::vector<Image*> a{&luma[0], &luma[1], &vector, &confidence, &histogram, &previous_histogram, &scd_temp, &scd_output, &dilated_depth,
                              &dilated_motion, &depth_previous, &depth_made, &game_x, &game_y, &flow_x, &flow_y, &disocclusion, &pyramid,
                              &previous, &distortion, &made};
        for (auto& f : flow)
            for (Image& i : f) a.push_back(&i);
        return a;
    }
};
FiImages& st() {
    static FiImages& s = *new FiImages;   // (never destroyed, as the device)
    return s;
}
enum ClearSlot { kClearDepthPrevious, kClearDepthMade, kClearTemp, kClearOutput, kClearHistogram, kClearPreviousHistogram, kClearLuma };

void drop(FiImages& s) {
    const auto let_go = [&](Ref<ID3D12Resource>& r) {
        if (r) s.gone.emplace_back(dev.signaled + 1, std::exchange(r.p, nullptr));
    };
    for (Image* im : s.images()) let_go(im->res), im->width = im->height = 0;
    let_go(s.counters);
    s.whole = false;
    s.rw = s.rh = s.dw = s.dh = 0;
}

void tidy(FiImages& s, bool all) {
    if (all) drop(s);
    if (s.gone.empty()) return;
    const uint64_t done = dev.fence ? dev.fence->GetCompletedValue() : 0;
    std::erase_if(s.gone, [done](const auto& x) { return x.first <= done && (x.second->Release(), true); });
}

bool make_images(FiImages& s, uint32_t rw, uint32_t rh, uint32_t dw, uint32_t dh) {
    struct Want {
        Image* im;
        DXGI_FORMAT format;
        uint32_t w, h, levels = 1;
    };
    // (the flow's levels halve rounding up, so each is an image of its own; the luma's halve rounding down, as levels do)
    s.flow_w[0] = (dw + kOfBlockSize - 1) / kOfBlockSize, s.flow_h[0] = (dh + kOfBlockSize - 1) / kOfBlockSize;
    for (uint32_t l = 1; l < kOfLevels; l++) s.flow_w[l] = (s.flow_w[l - 1] + 1) / 2, s.flow_h[l] = (s.flow_h[l - 1] + 1) / 2;
    const auto levels = [](uint32_t w, uint32_t h, uint32_t most) {
        return std::min(most, (uint32_t)std::floor(std::log2((float)std::max(w, h))) + 1u);
    };
    const uint32_t pw = std::max(1u, dw / 2), ph = std::max(1u, dh / 2);
    constexpr DXGI_FORMAT kUint = DXGI_FORMAT_R32_UINT, kFlow = DXGI_FORMAT_R16G16_SINT;
    std::vector<Want> want{
        {&s.vector, kFlow, s.flow_w[0], s.flow_h[0]}, {&s.confidence, kUint, s.flow_w[0], s.flow_h[0]},
        {&s.histogram, kUint, kScdHistogramWidth, 1}, {&s.previous_histogram, DXGI_FORMAT_R32_FLOAT, kScdHistogramWidth, 1},
        {&s.scd_temp, kUint, 3, 1}, {&s.scd_output, kUint, 3, 1},
        {&s.dilated_depth, DXGI_FORMAT_R32_FLOAT, rw, rh}, {&s.dilated_motion, DXGI_FORMAT_R16G16_FLOAT, rw, rh},
        {&s.depth_previous, kUint, rw, rh}, {&s.depth_made, kUint, rw, rh}, {&s.game_x, kUint, rw, rh}, {&s.game_y, kUint, rw, rh},
        {&s.flow_x, kUint, rw, rh}, {&s.flow_y, kUint, rw, rh}, {&s.disocclusion, DXGI_FORMAT_R8G8_UNORM, rw, rh},
        {&s.pyramid, DXGI_FORMAT_R16G16B16A16_FLOAT, pw, ph, levels(pw, ph, kPyramidMips)},
        {&s.previous, DXGI_FORMAT_R8G8B8A8_UNORM, dw, dh}, {&s.distortion, DXGI_FORMAT_R8G8_UNORM, 1, 1},
        {&s.made, DXGI_FORMAT_R8G8B8A8_UNORM, dw, dh}};
    for (uint32_t i = 0; i < 2; i++) {
        want.push_back({&s.luma[i], DXGI_FORMAT_R8_UINT, dw, dh, levels(dw, dh, kOfLevels)});
        for (uint32_t l = 0; l < kOfLevels; l++) want.push_back({&s.flow[i][l], kFlow, s.flow_w[l], s.flow_h[l]});
    }
    uint64_t bytes = 0;
    for (const Want& k : want) bytes += image_bytes(k.format, k.w, k.h, k.levels);
    if (!memory_room(bytes, "AMD FSR 3.1 frame generation's images")) return false;
    for (const Want& k : want)
        if (!make(*k.im, k.format, k.w, k.h, "CreateCommittedResource (an image of FSR 3.1 frame generation's)", k.levels)) return false;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = kCountersBytes;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1, bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR, bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    // (a buffer starts in COMMON whatever is asked, and is promoted to UNORDERED_ACCESS as it is used)
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                    IID_PPV_ARGS(s.counters.put())),
                   "CreateCommittedResource (FSR 3.1 frame generation's counters)"))
        return false;
    if (!s.clears.heap) {
        if (!s.clears.create(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, (UINT)std::size(s.clear_at))) return false;
        for (D3D12_CPU_DESCRIPTOR_HANDLE& h : s.clear_at) s.clears.alloc(&h);
    }
    uav(s.depth_previous, s.clear_at[kClearDepthPrevious]), uav(s.depth_made, s.clear_at[kClearDepthMade]);
    uav(s.scd_temp, s.clear_at[kClearTemp]), uav(s.scd_output, s.clear_at[kClearOutput]);
    uav(s.histogram, s.clear_at[kClearHistogram]), uav(s.previous_histogram, s.clear_at[kClearPreviousHistogram]);
    for (uint32_t i = 0; i < 2; i++)
        for (uint32_t l = 0; l < s.luma[i].levels; l++) uav(s.luma[i], s.clear_at[kClearLuma + i * kOfLevels + l], l);
    s.rw = rw, s.rh = rh, s.dw = dw, s.dh = dh;
    s.whole = s.fresh = true, s.parity = 0, s.frame_index = 0;
    if (&s == &st())
        logf("d3d12: AMD FSR 3.1 frame generation: %ux%u from the depth and motion of %ux%u, %.1f MB of images", dw, dh, rw, rh,
             (double)bytes / 1048576.0);
    return true;
}

bool clear(Image& im, D3D12_CPU_DESCRIPTOR_HANDLE kept, const float* floats = nullptr, uint32_t level = 0) {
    return builtin_clear([&](D3D12_CPU_DESCRIPTOR_HANDLE at) { uav(im, at, level); }, kept, im.res.get(), floats);
}

void counters_view(const FiImages& s, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.NumElements = kCountersBytes / 4, d.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    view_uav(s.counters.get(), nullptr, &d, at);
}

/// One pass: textures and images in the order of their bindings
template <class A, class B = PyramidConstants>
bool run(FiImages& s, PassId id, std::initializer_list<At> textures, std::initializer_list<At> images, const A& a, uint32_t gx, uint32_t gy,
         const B& second = {}, uint32_t gz = 1) {
    ID3D12GraphicsCommandList* l = cmd();
    if (!l || textures.size() != kPass[id].textures || images.size() != kPass[id].images) return false;
    thread_local std::vector<D3D12_RESOURCE_BARRIER> b;
    for (const At& t : textures) to(*t.im, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, b);
    for (const At& i : images)
        if (i.im) to(*i.im, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, b);
    flush_barriers(l, b);
    D3D12_SAMPLER_DESC linear{};
    linear.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    linear.AddressU = linear.AddressV = linear.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    linear.MaxAnisotropy = 1, linear.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER, linear.MaxLOD = D3D12_FLOAT32_MAX;
    const void* const constants[2] = {&a, &second};
    const uint32_t bytes[2] = {sizeof a, sizeof second};
    return builtin_dispatch(
        passes[id],
        [&](const D3D12_CPU_DESCRIPTOR_HANDLE* at) {
            for (const At& t : textures) srv(*t.im, *at++, t.level);
            for (const At& i : images) i.im ? uav(*i.im, *at++, i.level == ~0u ? 0 : i.level) : counters_view(s, *at++);
            return true;
        },
        &linear, nullptr, 0, std::max(1u, gx), std::max(1u, gy), constants, bytes, gz);
}

/// The game's frame f on the open list, and the made one (st().made) unless it is a reset. false: cut short, the history lost
bool record(FiImages& s, const Fsr3FiFrame& f, bool reset, float frame_ms) {
    const int32_t rw = (int32_t)s.rw, rh = (int32_t)s.rh, dw = (int32_t)s.dw, dh = (int32_t)s.dh;
    Constants k{};
    k.render_size[0] = k.max_render_size[0] = rw, k.render_size[1] = k.max_render_size[1] = rh;
    k.display_size[0] = k.upscaler_target_size[0] = k.interpolation_rect_size[0] = dw;
    k.display_size[1] = k.upscaler_target_size[1] = k.interpolation_rect_size[1] = dh;
    k.display_size_rcp[0] = k.optical_flow_scale[0] = 1.0f / (float)dw, k.display_size_rcp[1] = k.optical_flow_scale[1] = 1.0f / (float)dh;
    k.camera_near = f.camera.near_plane, k.camera_far = f.camera.far_plane;
    k.reset = reset ? 1 : 0;
    std::memcpy(k.device_to_view_depth, f.camera.device_to_view_depth, sizeof k.device_to_view_depth);
    k.delta_time = frame_ms;
    k.hudless_attached_factor = f.hudless ? 1 : 0;
    k.distortion_field_size[0] = k.distortion_field_size[1] = 1;
    k.optical_flow_block_size = (int32_t)kOfBlockSize;
    k.dispatch_flags = f.hudless ? 0u : kKeepStatic;   // (the HUD on the picture: kept where both frames have it)
    k.num_instances = 1;
    k.min_max_luminance[1] = 1.0f;
    k.tan_half_fov = f.camera.tan_half_fov_x;
    k.interpolation_t = 0.5f;
    k.jitter[0] = f.jitter[0], k.jitter[1] = f.jitter[1];
    k.motion_vector_scale[0] = 1.0f / (float)rw, k.motion_vector_scale[1] = 1.0f / (float)rh;
    const auto spd = [](uint32_t w, uint32_t h, uint32_t* gx, uint32_t* gy) {
        *gx = (w - 1) / 64 + 1, *gy = (h - 1) / 64 + 1;
        return PyramidConstants{(uint32_t)std::min(std::floor(std::log2((float)std::max(w, h))), 12.0f), *gx * *gy, {}};
    };
    uint32_t game_x, game_y, frame_x, frame_y;
    const PyramidConstants game = spd(s.rw, s.rh, &game_x, &game_y), frame = spd(s.dw, s.dh, &frame_x, &frame_y);
    s.frame_index = reset ? 0 : s.frame_index + 1;
    OfConstants of{};
    of.input_luma_resolution[0] = dw, of.input_luma_resolution[1] = dh;
    of.pyramid_level_count = kOfLevels, of.frame_index = s.frame_index, of.min_max_luminance[1] = 1.0f;
    OfSpdConstants of_spd{};
    of_spd.mips = 4, of_spd.num_work_groups = of_spd.num_work_groups_pyramid = frame_x * frame_y;

    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return false;
    std::vector<D3D12_RESOURCE_BARRIER> b;
    for (Image* im : {&s.depth_previous, &s.depth_made, &s.scd_temp, &s.scd_output, &s.histogram, &s.previous_histogram, &s.luma[0], &s.luma[1]})
        to(*im, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, b);
    flush_barriers(l, b);
    const float zero[4]{};
    bool ok = clear(s.depth_previous, s.clear_at[kClearDepthPrevious]) && clear(s.depth_made, s.clear_at[kClearDepthMade]);
    if (reset && ok) {
        ok = clear(s.scd_temp, s.clear_at[kClearTemp]) && clear(s.scd_output, s.clear_at[kClearOutput]) &&
             clear(s.histogram, s.clear_at[kClearHistogram]) && clear(s.previous_histogram, s.clear_at[kClearPreviousHistogram], zero);
        for (uint32_t i = 0; i < 2; i++)
            for (uint32_t v = 0; v < s.luma[i].levels && ok; v++) ok = clear(s.luma[i], s.clear_at[kClearLuma + i * kOfLevels + v], nullptr, v);
    }
    if (!ok || !(l = cmd())) return false;
    stores_seen(l);

    // the optical flow, over this frame's luma and the frame before's
    const auto groups = [](uint32_t size, uint32_t tile) { return (std::max(1u, size) + tile - 1) / tile; };
    const uint32_t p = s.parity, q = p ^ 1u;
    const auto luma = [&](uint32_t i, uint32_t v) { return At(s.luma[i], std::min(v, s.luma[i].levels - 1)); };
    ok = run(s, kOfPrepareLuma, {*f.color}, {luma(p, 0)}, of, groups(groups(s.dw, 2), 16), groups(groups(s.dh, 2), 16)) &&
         run(s, kOfPyramid, {}, {luma(p, 0), luma(p, 1), luma(p, 2), luma(p, 3), luma(p, 4), luma(p, 5), luma(p, 6)}, of, frame_x, frame_y,
             of_spd) &&
         run(s, kOfHistogram, {s.luma[p]}, {s.histogram}, of, groups(s.dw / 4 / 3, 32), 16, PyramidConstants{}, 3 * 3) &&
         run(s, kOfDivergence, {}, {s.histogram, s.previous_histogram, s.scd_temp, s.scd_output}, of, 3 * 3, 3);
    for (int v = (int)kOfLevels - 1; v >= 0 && ok; v--) {   // (from the coarsest level down, the two flow images changing places)
        const uint32_t n = (uint32_t)v, x = (p ^ n) & 1u, y = x ^ 1u;
        OfConstants at = of;
        at.pyramid_level = n;
        ok = run(s, kOfSearch, {luma(p, n), luma(q, n)}, {s.flow[x][n], s.scd_output}, at, (groups(std::max(1u, s.dw >> n), 4) * 16 + 63) / 64,
                 groups(std::max(1u, s.dh >> n), 16)) &&
             run(s, kOfFilter, {s.flow[x][n]}, {n ? s.flow[y][n] : s.vector}, at, groups(s.flow_w[n], 16), groups(s.flow_h[n], 4));
        if (n && ok)
            ok = run(s, kOfScale, {luma(p, n), luma(q, n), s.flow[y][n]}, {s.flow[y][n - 1], s.scd_output}, at, groups(s.flow_w[n - 1], 4),
                     groups(s.flow_h[n - 1], 4));
    }

    // the interpolation. (a reset has no frame before: its setup alone, which starts the counters)
    const uint32_t rx = groups(s.rw, 8), ry = groups(s.rh, 8), dx = groups(s.dw, 8), dy = groups(s.dh, 8);
    const auto pyr = [&](uint32_t v) { return At(s.pyramid, std::min(v, s.pyramid.levels - 1)); };
    ok = ok && run(s, kDilate, {*f.motion, *f.depth}, {s.depth_previous, s.dilated_motion, s.dilated_depth}, k, rx, ry) &&
         run(s, kSetup, {s.scd_output}, {s.game_x, s.game_y, s.flow_x, s.flow_y, s.disocclusion, At()}, k, rx, ry);
    if (!reset)
        ok = ok &&
             run(s, kPreviousDepth, {s.dilated_motion, s.dilated_depth, *f.color, s.distortion}, {s.depth_made}, k, rx, ry) &&
             run(s, kGameField, {s.dilated_motion, s.dilated_depth, s.previous, *f.color, s.distortion}, {s.game_x, s.game_y}, k, rx, ry) &&
             run(s, kGamePyramid, {s.game_x, s.game_y},
                 {At(), pyr(0), pyr(1), pyr(2), pyr(3), pyr(4), pyr(5), pyr(6), pyr(7), pyr(8), pyr(9), pyr(10), pyr(11), pyr(12)}, k, game_x,
                 game_y, game) &&
             run(s, kFlowField, {s.vector, s.confidence, s.dilated_depth, s.previous, *f.color}, {s.flow_x, s.flow_y}, k, groups(s.flow_w[0], 8),
                 groups(s.flow_h[0], 8)) &&
             run(s, kDisocclusion, {s.game_x, s.game_y, s.depth_previous, s.dilated_depth, s.depth_made, s.pyramid, s.distortion},
                 {s.disocclusion}, k, rx, ry) &&
             run(s, kInterpolate, {s.game_x, s.game_y, s.flow_x, s.flow_y, s.previous, *f.color, s.disocclusion, s.pyramid}, {At(), s.made}, k, dx,
                 dy) &&
             run(s, kFramePyramid, {s.made},
                 {At(), pyr(0), pyr(1), pyr(2), pyr(3), pyr(4), pyr(5), pyr(6), pyr(7), pyr(8), pyr(9), pyr(10), pyr(11), pyr(12)}, k, frame_x,
                 frame_y, frame) &&
             // (its present is the same colour: d3d_framegen.cpp lays the HUD over the made frame itself)
             run(s, kInpainting, {s.scd_output, s.pyramid, *f.color, *f.color}, {s.made}, k, dx, dy);
    if (!ok || !(l = cmd())) return false;
    to(*f.color, D3D12_RESOURCE_STATE_COPY_SOURCE, b), to(s.previous, D3D12_RESOURCE_STATE_COPY_DEST, b), flush_barriers(l, b);
    l->CopyResource(s.previous.res.get(), f.color->res.get());
    list_copied();
    s.parity = q;
    return true;
}

Image* frame(FiImages& s, const Fsr3FiFrame& f, const char** why) {
    if (!f.color || !f.depth || !f.motion || !(f.camera.device_to_view_depth[1] > 0.0f)) return *why = "no inputs", nullptr;
    const uint32_t rw = f.depth->width, rh = f.depth->height, dw = f.color->width, dh = f.color->height;
    if (!s.whole || s.rw != rw || s.rh != rh || s.dw != dw || s.dh != dh) {
        drop(s);
        if (!make_images(s, rw, rh, dw, dh)) return drop(s), *why = "no room for its images", nullptr;
    }
    const auto now = std::chrono::steady_clock::now();
    const bool reset = f.reset || s.fresh || s.hudless != f.hudless;
    const float ms = reset ? 16.667f : std::clamp(std::chrono::duration<float, std::milli>(now - s.last).count(), 1.0f, 250.0f);
    s.last = now, s.hudless = f.hudless;
    s.whole = false;   // (until all of it is recorded: made again after a frame cut short)
    if (!record(s, f, reset, ms)) return *why = "a pass was not recorded", nullptr;
    s.whole = true, s.fresh = false;
    return reset ? (*why = "", nullptr) : &s.made;
}

void make_passes() {
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kPasses; i++) {
        const PassInfo& p = kPass[i];
        passes[i] = builtin_make(p.name, p.spv, p.words, p.constants, p.textures, p.images, p.samplers);
        if (!passes[i]) {
            logf("d3d12: AMD FSR 3.1 frame generation does not run here: %s was not made", p.name);
            made.store(3);
            return;
        }
    }
    logf("d3d12: AMD FSR 3.1 frame generation: its passes are made (%.1f s)",
         std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    made.store(4);
}

// ---------------------------------------------------------------- the passes tried (fsr3fi_try)

constexpr uint32_t kTryRender = 128, kTryShown = 256, kTryFrames = 4;
constexpr float kTryStep = 8.0f;   // (the pattern's way to the right from frame to frame, in pixels shown)

struct Trial {
    FiImages images;
    Image color[kTryFrames], depth, motion;
    Answer answer;
};

/// The trial's pattern where it has gone `gone` pixels to the right: smooth waves, no two of its colours alike
float trial_wave(int channel, float x, float y, float gone) {
    x -= gone;
    return channel == 0   ? 0.5f + 0.3f * std::sin(x * 0.13f) * std::cos(y * 0.07f)
           : channel == 1 ? 0.5f + 0.3f * std::sin(x * 0.09f + y * 0.11f)
                          : 0.5f + 0.2f * std::cos(x * 0.05f - y * 0.06f);
}

bool trial_record(Trial& t) {
    constexpr const char* what = "CreateCommittedResource (FSR 3.1 frame generation's trial)";
    if (!make(t.depth, DXGI_FORMAT_R32_FLOAT, kTryRender, kTryRender, what) ||
        !make(t.motion, DXGI_FORMAT_R16G16_FLOAT, kTryRender, kTryRender, what) || !put_texels(t.depth, [](uint32_t, uint32_t, uint8_t* texel) {
            const float d = 0.1f;
            std::memcpy(texel, &d, 4);
        }))
        return false;
    if (!put_texels(t.motion, [](uint32_t, uint32_t, uint8_t* texel) {   // (to the frame before: to the left, 4 render pixels)
            static_assert(kTryStep * kTryRender / kTryShown == 4.0f);
            const uint16_t v[2] = {0xC400, 0};   // (-4 as a half)
            std::memcpy(texel, v, 4);
        }))
        return false;
    Fsr3FiFrame f;
    const float projection[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, -20, 0, 0, -1, 0};   // (90 degrees, near 10, no far plane)
    if (!mkwvk::fsr3_math::camera_from_projection(projection, f.camera)) return false;
    f.depth = &t.depth, f.motion = &t.motion, f.hudless = true;
    Image* out = nullptr;
    for (uint32_t i = 0; i < kTryFrames; i++) {
        if (!make(t.color[i], DXGI_FORMAT_R8G8B8A8_UNORM, kTryShown, kTryShown, what) ||
            !put_texels(t.color[i], [i](uint32_t x, uint32_t y, uint8_t* texel) {
                for (int c = 0; c < 3; c++) texel[c] = (uint8_t)std::lround(trial_wave(c, (float)x, (float)y, kTryStep * (float)i) * 255.0f);
                texel[3] = 255;
            }))
            return false;
        f.color = &t.color[i];
        const char* why = "";
        out = frame(t.images, f, &why);
        if (!out && i) return logf("d3d12: AMD FSR 3.1 frame generation's trial made none: %s", *why ? why : "it started over"), false;
    }
    return ask(t.answer, *out);
}

/// Whether the last made frame has the pattern half way between its two frames, a border left out, and is neither of the two
bool trial_right(const Trial& t) {
    double half = 0, before = 0, after = 0;
    uint32_t seen = 0;
    const bool there = read(t.answer, [&](const uint8_t* p, uint32_t pitch) {
        for (uint32_t y = 32; y < kTryShown - 32; y++)
            for (uint32_t x = 32; x < kTryShown - 32; x++, seen++)
                for (int c = 0; c < 3; c++) {
                    const float v = (float)p[(size_t)y * pitch + x * 4 + (uint32_t)c] / 255.0f, last = kTryStep * (kTryFrames - 1);
                    const auto off = [&](float gone) { return std::fabs(v - trial_wave(c, (float)x, (float)y, gone)); };
                    half += off(last - kTryStep / 2), before += off(last - kTryStep), after += off(last);
                }
    });
    if (!there || !seen) return false;
    const double n = seen * 3.0;
    logf("d3d12: AMD FSR 3.1 frame generation's trial: its frame is %.4f from the picture half way, %.4f from the one before, %.4f from the "
         "one after", half / n, before / n, after / n);
    return half / n < 0.02 && half * 2 < before && half * 2 < after;
}
}  // namespace

void fsr3fi_start() {
    int expected = 0;
    if (made.compare_exchange_strong(expected, 1)) std::thread(make_passes).detach();
}

int fsr3fi_state() { return made.load(); }

void fsr3fi_tidy(bool all) { tidy(st(), all); }

Image* fsr3fi_frame(const Fsr3FiFrame& f, const char** why) {
    if (made.load() != 2) return *why = "its passes are not ready", nullptr;
    return frame(st(), f, why);
}

void fsr3fi_try() {
    static Trial* t = nullptr;   // (replay_mu)
    if (made.load() != 4) return;
    if (!t) {
        t = new Trial;
        if (!trial_record(*t)) {   // (what the open list has of it stays: a GPU may still read it)
            logf("d3d12: AMD FSR 3.1 frame generation does not run here: its trial was not recorded");
            made.store(3);
        }
        return;
    }
    if (!t->answer.there()) return;
    const bool right = trial_right(*t);
    delete std::exchange(t, nullptr);
    logf(right ? "d3d12: AMD FSR 3.1 frame generation: ready (its trial's picture is right)"
               : "d3d12: AMD FSR 3.1 frame generation does not run here: its trial's picture is wrong");
    made.store(right ? 2 : 3);
}

}  // namespace d3d
