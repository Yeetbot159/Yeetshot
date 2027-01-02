// (longshot) The mods' output effects on this back end (d3d_effects.h; docs/d3d12.md section 10.1, docs/dev/reference/
// architecture.md#screen-effects for the rules, gpu/vk/vk_effects.cpp the Vulkan back end's). At present, in place of the copy of
// the game's picture into the swapchain's buffer, each effect's passes draw a full-screen triangle each: the mod's fragment shader,
// its SPIR-V checked against the effect template (gpu/vk/fx_spirv.h) and translated by Mesa as the game's are, over the vertex stage
// of this file's (shaders/effect.vert). A pass draws into an image of its own, at the size and in the format the mod asked for; the
// last effect's last pass into the swapchain's buffer itself, so that one effect takes no image of the picture's size, and two
// take one. This back end presents SDR alone: an effect that could take nits gets the SDR picture.
//
// Screen effects (gfx.effect) at afterUpscale and beforeHud are drawn by the same passes over the picture the gameplay upscale made,
// after the Sharpness row: the picture is copied, each effect draws into the other of two images in the picture's own format, and the
// last one goes back through the Vulkan back end's pass that keeps it finite (fx_store.comp). Those at beforeUpscale are drawn the
// same way into the upscale's input, before any upscaler reads it: it is the square root of the colour, squared on the way in
// (fx_load.comp) and rooted again on the way back. Those that sample the scene's depth, and those after a program's draws, are not
// drawn here yet: each is told to its mod as not supported, with why.
#include "d3d_effects.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "d3d_draw.h"
#include "d3d_effects_plan.h"
#include "d3d_recorder.h"
#include "d3d_retry.h"
#include "d3d_settings.h"
#include "d3d_shader.h"

#include "../vk/fx_spirv.h"
#include "../vk/shaders/fx_copy_frag_spv.h"   // (an effect's before/after line: the picture as it was given, left of it)
#include "../vk/shaders/fx_load_comp_spv.h"    // (the upscale's input as the colour it stands for)
#include "../vk/shaders/fx_store_comp_spv.h"   // (the screen effects' picture back into the game's)
#include "shaders/effect_uv_vert_spv.h"
#include "shaders/effect_vert_spv.h"

namespace d3d {
namespace {

using fx_plan::Size;

constexpr uint32_t kRuntimeWords = 12;   // (dxil_spirv_vertex_runtime_data, as d3d_draw.cpp's root signature has it)
constexpr UINT kTables = 1024;       // (tables of GAME_OUT_INPUTS views: an effect's pass takes one a frame)
constexpr uint64_t kAgain = 120;     // (presents between two tries of an image there was no room for)
constexpr int kSaid = 60;            // (GPU times after which an effect's is logged)
constexpr int kRing = 4;             // (GPU times an effect has in flight)
constexpr DXGI_FORMAT kPicture = DXGI_FORMAT_R11G11B10_FLOAT;   // (the gameplay upscale's picture)
enum RootParam : UINT { kPushParam, kRuntimeParam, kViewsParam, kSamplersParam };   // (then a sampler for each input)

struct Image {
    ID3D12Resource* res = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    Size size;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_RENDER_TARGET;
};
/// A full-screen pass: its fragment stage, and its pipeline for each format it has drawn
struct FxPass {
    std::vector<uint8_t> dxil;
    bool uv = false;          // (the vertex stage that gives uv)
    uint32_t declared = 0;    // (its textures' bindings, a bit each)
    std::vector<std::pair<DXGI_FORMAT, ID3D12PipelineState*>> pipes;
};
struct Step {
    GameOutStep out{};
    uint32_t push_bytes = 0;
    uint8_t params[MKWVK_FX_PARAM_BYTES]{};
    FxPass pass;
    Image image;              // (its own; the last pass draws the next effect's picture, or the swapchain's buffer)
};
struct Effect {
    MkwVkEffect e{};          // (the game side's last copy)
    std::vector<Step> steps;
    int when = GAME_OUT_ALWAYS;
    float split = -1.0f;
    bool failed = false;      // (stopped for the session)
    bool unsupported = false; // (not drawn as things are now)
    std::string why;
    int slot = -1;            // (its timestamps: slot * kRing * 2 on)
    struct Stamp {
        uint64_t due = 0;     // (the timeline's value it is written at; 0: free)
    } ring[kRing];
    fx_plan::Time time;
    uint64_t ran = 0;         // (the present it was last drawn in)
    int told_state = -1;
    uint32_t told_us = 0;
    uint64_t told_at = 0;

    bool output() const { return e.point == MKWVK_FX_OUTPUT; }
};
const char* kind(const Effect& ef) { return ef.output() ? "output " : ""; }   // (in the log's lines)

struct Fx {
    std::mutex mu;
    uint64_t gen = 0, present = 0;
    bool ever = false, world = true;
    std::vector<Effect> fx;   // (in the game side's order: the order they run)
    bool slots[MKWVK_FX_MAX]{};
    bool tried = false, made = false;
    ID3D12RootSignature* root = nullptr;
    std::vector<uint8_t> vertex[2];                  // (without uv, with)
    std::vector<fx_plan::Linked> given[2];           // (what each gives the fragment stage)
    FxPass copy;
    ID3D12DescriptorHeap *views = nullptr, *samplers = nullptr;
    UINT view_step = 0, sampler_step = 0, next_table = 0;
    uint64_t table_used[kTables]{};
    ID3D12QueryHeap* times = nullptr;
    ID3D12Resource* times_read = nullptr;
    const uint64_t* times_at = nullptr;
    uint64_t hz = 0;
    Image between[2];                                // (an effect's picture for the next one)
    struct Turns {                                   // (one side of the upscale's screen effects)
        Image im[2];                                 // (their pictures, by turns)
        uint64_t at = 0, into = 0;                   // (the present they were last drawn in, and over which picture)
    } screen, scene;
    const Target* scene_in = nullptr;                // (the picture of scene's: compared until target_live, and its writes with them on it)
    uint64_t scene_writes = 0;
    Image cropped;                                   // (the part of the game's texture that is shown, where that is not all)
    struct Dead {
        uint64_t at;
        IUnknown* what;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    };
    std::vector<Dead> dead;                          // (let go, an image's view with it, once the GPU passed the value)
    std::unordered_set<uint64_t> player_off;
    uint32_t budget_us = MKWVK_FX_BUDGET_US;
    uint64_t again_at = 0;   // (an image was refused: none is asked for again before this present)
};
Fx& st() {
    static Fx* s = new Fx;   // (never destroyed: the process's end frees it)
    return *s;
}

std::atomic<bool> screen_on{false}, scene_on{false};   // (a screen effect runs after the upscale, before it: what the upscale asks first)

bool kill_switch() {   // (RX_VK_FX=0, the Vulkan back end's: no mod's effect is drawn, for an A/B)
    static const bool off = env_int("RX_VK_FX", 1) == 0;
    return off;
}

void later(Fx& s, IUnknown* o, D3D12_CPU_DESCRIPTOR_HANDLE rtv = {}) {
    if (o || rtv.ptr) s.dead.push_back({dev.signaled + 1, o, rtv});
}
void free_dead(Fx& s) {
    if (s.dead.empty()) return;
    const uint64_t done = dev.fence ? dev.fence->GetCompletedValue() : 0;
    std::erase_if(s.dead, [done](const Fx::Dead& x) {
        if (x.at > done) return false;
        if (x.what) x.what->Release();
        if (x.rtv.ptr) rtv_heap.release(x.rtv);
        return true;
    });
}
void drop(Fx& s, Image& im) {
    later(s, im.res, im.rtv);
    im = {};
}
void drop(Fx& s, FxPass& p) {
    for (auto& [f, pipe] : p.pipes) later(s, pipe);
    p.pipes.clear();
}
void drop(Fx& s, Effect& ef) {
    for (Step& t : ef.steps) drop(s, t.pass), drop(s, t.image);
    ef.steps.clear();
    if (ef.slot >= 0) s.slots[ef.slot] = false, ef.slot = -1;
}

DXGI_FORMAT image_format(uint32_t f) {
    return f == GAME_OUT_RGBA8 ? DXGI_FORMAT_R8G8B8A8_UNORM : f == GAME_OUT_RGBA32F ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
}

/// An image of this size and format: the one there, or a new one in its place. false: not made (logged)
bool make(Fx& s, Image& im, DXGI_FORMAT format, Size z, const char* what, bool stored = false) {   // (stored: a compute pass writes it too)
    if (im.res && im.format == format && im.size.w == z.w && im.size.h == z.h) return true;
    drop(s, im);
    // (never the last of a console's memory: the driver does not outlive a refused allocation)
    if (s.present < s.again_at) return false;
    s.again_at = s.present + kAgain;
    const uint64_t bytes = (uint64_t)z.w * z.h * (format == DXGI_FORMAT_R32G32B32A32_FLOAT ? 16 : format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4);
    if (!memory_there((size_t)bytes, 0)) return false;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = z.w, rd.Height = z.h, rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.Format = format;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | (stored ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE);
    if (!rtv_heap.alloc(&im.rtv)) return im = {}, false;
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                                    IID_PPV_ARGS(&im.res)),
                   "CreateCommittedResource (a mod's effect's image)")) {
        im.res = nullptr;
        drop(s, im);
        return false;
    }
    name_object(im.res, "a mod's effect: %s", what);
    view_rtv(im.res, nullptr, im.rtv);
    im.format = format, im.size = z, im.state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    s.again_at = 0;
    return true;
}

/// A fragment stage's SPIR-V translated, with the vertex stage that links with it
bool translate(Fx& s, const uint32_t* words, size_t n, uint32_t declared, FxPass& p, std::string& why) {
    Stage stage;
    try {
        const MayRunOut may_run_out;   // (a mod's effect can come with the console's memory full: Mesa does not outlive a refused allocation)
        if (!builtin_stage(std::vector<uint32_t>(words, words + n), false, stage, why)) return false;
    } catch (const std::bad_alloc&) {
        return why = "no memory left to translate it", false;
    }
    if (stage.count[kCbv] || stage.count[kUav] || stage.count[kSrv] > GAME_OUT_INPUTS) return why = "it binds more than its inputs", false;
    const std::vector<uint8_t>& dxil = stage.dxil;
    p.dxil = dxil, p.declared = declared;
    const std::vector<fx_plan::Linked> read = fx_plan::signature(p.dxil, "ISG1");
    for (const bool uv : {false, true})
        if (fx_plan::links(s.given[uv], read)) return p.uv = uv, true;
    return why = "it reads what no vertex stage here gives", false;
}

/// The pass's pipeline for a target of this format, made the first time
ID3D12PipelineState* pipeline(Fx& s, FxPass& p, DXGI_FORMAT format) {
    for (const auto& [f, pipe] : p.pipes)
        if (f == format) return pipe;
    // (none left for the driver's compiler: it writes null and closes the app, as d3d_draw.cpp's pipelines are kept from)
    if (!memory_there(pipeline_bytes(p.dxil.size()), 2000)) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = s.root;
    d.VS = {s.vertex[p.uv].data(), s.vertex[p.uv].size()};
    d.PS = {p.dxil.data(), p.dxil.size()};
    D3D12_RENDER_TARGET_BLEND_DESC& b = d.BlendState.RenderTarget[0];
    b.SrcBlend = b.SrcBlendAlpha = D3D12_BLEND_ONE, b.DestBlend = b.DestBlendAlpha = D3D12_BLEND_ZERO;
    b.BlendOp = b.BlendOpAlpha = D3D12_BLEND_OP_ADD, b.LogicOp = D3D12_LOGIC_OP_NOOP;
    b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID, d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1, d.RTVFormats[0] = format;
    d.SampleDesc.Count = 1;
    ID3D12PipelineState* pipe = nullptr;
    if (!device_ok(dev.dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pipe)), "CreateGraphicsPipelineState (a mod's effect)")) return nullptr;
    name_object(pipe, "a mod's effect (DXGI format %d)", (int)format);
    p.pipes.emplace_back(format, pipe);
    return pipe;
}

/// The passes' root signature: the params, Mesa's runtime data (the vertex stage's first vertex: zeros), the inputs' views as one
/// table, and a table for each input's sampler, as each may be another of the four
bool make_root(Fx& s) {
    D3D12_DESCRIPTOR_RANGE ranges[1 + GAME_OUT_INPUTS]{};
    D3D12_ROOT_PARAMETER params[kSamplersParam + GAME_OUT_INPUTS]{};
    for (const UINT i : {kPushParam, kRuntimeParam}) {
        params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[i].Constants.RegisterSpace = i == kPushParam ? kPushSpace : kRuntimeSpace;
        params[i].Constants.Num32BitValues = i == kPushParam ? MKWVK_FX_PARAM_BYTES / 4 : kRuntimeWords;
        params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }
    for (UINT i = 0; i < 1 + GAME_OUT_INPUTS; i++) {
        ranges[i].RangeType = i ? D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER : D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[i].NumDescriptors = i ? 1 : GAME_OUT_INPUTS;
        ranges[i].BaseShaderRegister = i ? i - 1 : 0;
        ranges[i].RegisterSpace = kClassSpace[i ? kSampler : kSrv];
        D3D12_ROOT_PARAMETER& p = params[kViewsParam + i];
        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p.DescriptorTable.NumDescriptorRanges = 1, p.DescriptorTable.pDescriptorRanges = &ranges[i];
        p.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    D3D12_ROOT_SIGNATURE_DESC d{};
    d.NumParameters = kSamplersParam + GAME_OUT_INPUTS, d.pParameters = params;
    Ref<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, blob.put(), err.put()))) {
        logf("d3d12: screen effects: the root signature: %s", err ? (const char*)err->GetBufferPointer() : "?");
        return false;
    }
    if (!device_ok(dev.dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&s.root)),
                   "CreateRootSignature (the mods' effects)"))
        return false;
    name_object(s.root, "the mods' effects' root signature");
    return true;
}

UINT sampler_at(bool nearest, bool black) { return (nearest ? 1 : 0) + (black ? 2 : 0); }
bool make_heaps(Fx& s) {
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, hd.NumDescriptors = kTables * GAME_OUT_INPUTS;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (!device_ok(dev.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s.views)), "CreateDescriptorHeap (the mods' effects' inputs)")) return false;
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, hd.NumDescriptors = 4;
    if (!device_ok(dev.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s.samplers)), "CreateDescriptorHeap (the mods' effects' samplers)")) return false;
    s.view_step = dev.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    s.sampler_step = dev.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    for (const bool nearest : {false, true})
        for (const bool black : {false, true}) {   // (a black edge: opaque black outside, as the CRT filters were written for)
            D3D12_SAMPLER_DESC d{};
            d.Filter = nearest ? D3D12_FILTER_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            d.AddressU = d.AddressV = d.AddressW = black ? D3D12_TEXTURE_ADDRESS_MODE_BORDER : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            d.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            d.BorderColor[3] = 1.0f;
            D3D12_CPU_DESCRIPTOR_HANDLE at = cpu_start(s.samplers);
            at.ptr += (SIZE_T)sampler_at(nearest, black) * s.sampler_step;
            view_sampler(&d, at);
        }
    return true;
}
/// The effects' GPU times: two timestamps each time one is drawn. Without them they run unmeasured
void make_times(Fx& s) {
    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, qd.Count = MKWVK_FX_MAX * kRing * 2;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, rd.Width = 8ull * qd.Count;
    rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1, rd.SampleDesc.Count = 1, rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* p = nullptr;
    const D3D12_RANGE all{0, (SIZE_T)rd.Width};
    if (FAILED(dev.queue->GetTimestampFrequency(&s.hz)) || !s.hz ||
        !device_ok(dev.dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&s.times)), "CreateQueryHeap (the mods' effects' GPU time)") ||
        !device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&s.times_read)),
                   "CreateCommittedResource (the mods' effects' GPU time)") ||
        FAILED(s.times_read->Map(0, &all, &p)))
        return;
    s.times_at = static_cast<const uint64_t*>(p);
}

/// What every effect shares, once: false (and never tried again) when it cannot be made
bool make_shared(Fx& s) {
    if (s.tried) return s.made;
    s.tried = true;
    std::string why;
    const auto vertex = [&](bool uv, const uint32_t* words, size_t n) {
        Stage stage;
        if (!builtin_stage(std::vector<uint32_t>(words, words + n), true, stage, why)) return false;
        const std::vector<uint8_t>& dxil = stage.dxil;
        s.vertex[uv] = dxil, s.given[uv] = fx_plan::signature(s.vertex[uv], "OSG1");
        return true;
    };
    if (!vertex(false, EFFECT_VERT_SPV, std::size(EFFECT_VERT_SPV)) || !vertex(true, EFFECT_UV_VERT_SPV, std::size(EFFECT_UV_VERT_SPV)) ||
        !translate(s, FX_COPY_FRAG_SPV, std::size(FX_COPY_FRAG_SPV), 1, s.copy, why)) {
        logf("d3d12: screen effects: their own shaders do not translate (%s): no mod's effect is drawn", why.c_str());
        return false;
    }
    if (!make_root(s) || !make_heaps(s)) {
        logf("d3d12: screen effects: what they share was not made: no mod's effect is drawn");
        return false;
    }
    make_times(s);
    if (const LsSettings* now = settings_now(); now && now->fx_budget_us > 0) s.budget_us = (uint32_t)now->fx_budget_us;
    logf("d3d12: screen effects: ready (budget %u us an effect a frame%s)", s.budget_us, s.times_at ? "" : "; no GPU timestamps here: not measured");
    return s.made = true;
}

/// An effect's passes translated, a screen effect's one pass among them: true, or false with ef.why
bool make_effect(Fx& s, Effect& ef, std::vector<fx_list::TakenStep>& steps) {
    const auto t0 = std::chrono::steady_clock::now();
    size_t words = 0;
    for (size_t k = 0; k < steps.size(); k++) {
        fx_list::TakenStep& t = steps[k];
        FxShaderInfo info;
        char refused[300];
        // (the game side checked these words as the mod made the effect; checked again before Mesa or a driver sees them)
        if (!fx_spirv_check(t.words.data(), t.words.size(), &info, refused, sizeof refused))
            return ef.why = "pass " + std::to_string(k) + "'s shader breaks the template: " + refused, false;
        if (info.push_bytes != t.push_bytes) return ef.why = "a pass's params block is not the one the game side read", false;
        if (info.inputs & ~((1u << t.out.ninputs) - 1)) return ef.why = "a pass's shader samples a binding its inputs do not give", false;
        Step& step = ef.steps.emplace_back();
        step.out = t.out, step.push_bytes = t.push_bytes;
        std::memcpy(step.params, t.params, sizeof step.params);
        std::string why;
        if (!translate(s, t.words.data(), t.words.size(), info.inputs, step.pass, why))
            return ef.why = "pass " + std::to_string(k) + "'s shader does not translate: " + why, false;
        // (the last pass's pipeline: made for the swapchain's format, as it is first drawn; a screen effect's for the picture's)
        const DXGI_FORMAT into = ef.output() ? image_format(t.out.format) : kPicture;
        if ((k + 1 < steps.size() || !ef.output()) && !pipeline(s, step.pass, into)) return ef.why = "the driver did not make a pass's pipeline", false;
        words += t.words.size();
    }
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    logf("d3d12: screen effects: %s's %seffect %016llx made (%zu passes, %zu words; %lld ms)", ef.e.mod, kind(ef), (unsigned long long)ef.e.id,
         ef.steps.size(), words, ms);
    return true;
}

/// The game side's list taken again: effects kept by id, new ones made, gone ones let go
void refresh(Fx& s, const GamePassList* l) {
    std::vector<fx_list::Taken> list = fx_list::take(l, FX_SPIRV_MAX_WORDS);
    std::vector<Effect> next;
    next.reserve(list.size());
    for (fx_list::Taken& t : list) {
        const bool output = t.e.point == MKWVK_FX_OUTPUT;
        if (!output && !t.why) {   // (one pass over the picture)
            fx_list::TakenStep& one = t.steps.emplace_back();
            one.out = fx_plan::screen_step(), one.push_bytes = t.e.push_bytes, one.words = std::move(t.words);
            std::memcpy(one.params, t.e.params, sizeof one.params);
        }
        const auto it = std::find_if(s.fx.begin(), s.fx.end(), [&](const Effect& x) { return x.e.id == t.e.id; });
        if (it != s.fx.end()) {
            next.push_back(std::move(*it));
            s.fx.erase(it);
            if (t.why) continue;
            Effect& kept = next.back();   // (its params, its switch and its line; an effect's shaders never change)
            kept.e = t.e, kept.when = t.when, kept.split = t.split;
            if (kept.steps.size() == t.steps.size())
                for (size_t k = 0; k < t.steps.size(); k++) std::memcpy(kept.steps[k].params, t.steps[k].params, MKWVK_FX_PARAM_BYTES);
            continue;
        }
        Effect ef;
        ef.e = t.e, ef.when = t.when, ef.split = t.split;
        for (int k = 0; k < MKWVK_FX_MAX && ef.slot < 0; k++)
            if (!s.slots[k]) s.slots[k] = true, ef.slot = k;
        if (t.why) {
            ef.failed = true, ef.why = t.why;
        } else if (const char* const why = output ? nullptr : fx_plan::point_why(ef.e.point, t.depth.depth)) {
            ef.unsupported = true, ef.why = why;
            logf("d3d12: screen effects: %s's effect %016llx is not drawn: %s", ef.e.mod, (unsigned long long)ef.e.id, ef.why.c_str());
        } else if (!make_shared(s)) {
            ef.failed = true, ef.why = "the renderer cannot draw screen effects on this device";
        } else if (!make_effect(s, ef, t.steps)) {
            ef.failed = true;
        }
        if (ef.failed) logf("d3d12: screen effects: %s's effect %016llx is stopped: %s", ef.e.mod, (unsigned long long)ef.e.id, ef.why.c_str());
        next.push_back(std::move(ef));
    }
    for (Effect& gone : s.fx) drop(s, gone);
    s.fx = std::move(next);
    std::erase_if(s.player_off, [&](uint64_t id) { return std::none_of(s.fx.begin(), s.fx.end(), [&](const Effect& x) { return x.e.id == id; }); });
}

/// Whether the effect runs now: the mod's switch and the player's on, not stopped
bool runs(const Fx& s, const Effect& ef) {
    return ef.e.on && !ef.failed && !ef.steps.empty() && !kill_switch() && !s.player_off.count(ef.e.id);
}
int state_of(const Fx& s, const Effect& ef, const char** why) {
    const bool off = s.player_off.count(ef.e.id) != 0;
    *why = !ef.failed && off ? "switched off by the player (the Mods tab)" : ef.why.empty() ? nullptr : ef.why.c_str();
    return fx_plan::state_of(ef.failed, off, ef.unsupported, ef.e.on, ef.ran, s.present);
}

/// An effect's state at this present: not drawn as things are (with why), or drawn
void note_drawable(Effect& ef, const char* why) {
    const bool was = ef.unsupported;
    ef.unsupported = why != nullptr;
    if (why && (!was || ef.why != why)) {
        ef.why = why;
        logf("d3d12: screen effects: %s's %seffect %016llx is not drawn now: %s", ef.e.mod, kind(ef), (unsigned long long)ef.e.id, why);
    }
    if (!why && was) ef.why.clear();
}

/// The GPU times there by now, judged
void read_times(Fx& s, Effect& ef, uint64_t done) {
    for (int r = 0; s.times_at && ef.slot >= 0 && r < kRing; r++) {
        if (!ef.ring[r].due || ef.ring[r].due > done) continue;
        ef.ring[r].due = 0;
        const uint64_t* const q = s.times_at + (size_t)(ef.slot * kRing + r) * 2;
        const double us = q[1] > q[0] ? (double)(q[1] - q[0]) * 1e6 / (double)s.hz : 0.0;
        const bool over = fx_plan::measured(ef.time, us, s.budget_us);
        if (ef.time.samples == kSaid)   // (once: what a system mod's, never stopped for it, costs this GPU)
            logf("d3d12: screen effects: %s's %seffect %016llx takes %.2f ms of GPU time a frame", ef.e.mod, kind(ef), (unsigned long long)ef.e.id,
                 ef.time.avg_us / 1000.0);
        if (!over || ef.failed || fx_plan::budget_exempt(ef.e.mod)) continue;
        char why[160];
        snprintf(why, sizeof why, "over its GPU time budget: %.2f ms a frame, more than %.2f ms",
                 (ef.time.samples >= fx_plan::kSamples ? ef.time.avg_us : us) / 1000.0, s.budget_us / 1000.0);
        ef.failed = true, ef.why = why;
        logf("d3d12: screen effects: %s's effect %016llx is stopped: %s", ef.e.mod, (unsigned long long)ef.e.id, why);
    }
}

struct Report {
    uint64_t id;
    int state;
    uint32_t us;
    std::string why;
    bool has_why;
};

void to(Image& im, D3D12_RESOURCE_STATES state, std::vector<D3D12_RESOURCE_BARRIER>& b) {
    if (im.state == state) return;
    D3D12_RESOURCE_BARRIER x{};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition.pResource = im.res;
    x.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    x.Transition.StateBefore = im.state, x.Transition.StateAfter = state;
    b.push_back(x);
    im.state = state;
}
void send(ID3D12GraphicsCommandList* l, std::vector<D3D12_RESOURCE_BARRIER>& b) {
    if (!b.empty()) l->ResourceBarrier((UINT)b.size(), b.data());
    b.clear();
}

struct Sampled {
    ID3D12Resource* res = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    Size size;
};
struct Bound {
    Sampled from;
    UINT sampler = 0;
};

/// One full-screen triangle: p over columns x0 to x1 of the target set, its inputs by register
void draw(Fx& s, ID3D12GraphicsCommandList* l, ID3D12PipelineState* pipe, const Bound (&in)[GAME_OUT_INPUTS], const void* push, Size target,
          uint32_t x0, uint32_t x1) {
    const UINT table = s.next_table;
    s.next_table = (table + 1) % kTables;
    if (s.table_used[table] && s.table_used[table] <= dev.signaled) gpu_wait(s.table_used[table]);   // (a thousand passes behind: never so far)
    s.table_used[table] = dev.signaled + 1;
    D3D12_CPU_DESCRIPTOR_HANDLE at = cpu_start(s.views);
    D3D12_GPU_DESCRIPTOR_HANDLE views = gpu_start(s.views), samplers = gpu_start(s.samplers);
    at.ptr += (SIZE_T)table * GAME_OUT_INPUTS * s.view_step;
    views.ptr += (UINT64)table * GAME_OUT_INPUTS * s.view_step;
    l->SetPipelineState(pipe);
    l->SetGraphicsRoot32BitConstants(kPushParam, MKWVK_FX_PARAM_BYTES / 4, push, 0);
    for (UINT i = 0; i < GAME_OUT_INPUTS; i++, at.ptr += s.view_step) {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = in[i].from.format, d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, d.Texture2D.MipLevels = 1;
        view_srv(in[i].from.res, &d, at);
        D3D12_GPU_DESCRIPTOR_HANDLE h = samplers;
        h.ptr += (UINT64)in[i].sampler * s.sampler_step;
        l->SetGraphicsRootDescriptorTable(kSamplersParam + i, h);
    }
    l->SetGraphicsRootDescriptorTable(kViewsParam, views);
    const D3D12_VIEWPORT vp{0, 0, (float)target.w, (float)target.h, 0.0f, 1.0f};
    const D3D12_RECT sc{(LONG)x0, 0, (LONG)x1, (LONG)target.h};
    l->RSSetViewports(1, &vp), l->RSSetScissorRects(1, &sc);
    l->DrawInstanced(3, 1, 0, 0);
}
/// What the passes after it on the list share
void begin(Fx& s, ID3D12GraphicsCommandList* l) {
    ID3D12DescriptorHeap* const heaps[2] = {s.views, s.samplers};
    const uint32_t none[kRuntimeWords]{};
    l->SetDescriptorHeaps(2, heaps);
    l->SetGraphicsRootSignature(s.root);
    l->SetGraphicsRoot32BitConstants(kRuntimeParam, kRuntimeWords, none, 0);
    l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}
/// An effect's GPU time taken from here to its end (-1: none free, or no timestamps)
int time_begin(Fx& s, const Effect& ef, ID3D12GraphicsCommandList* l) {
    for (int r = 0; s.times_at && ef.slot >= 0 && r < kRing; r++)
        if (!ef.ring[r].due) return l->EndQuery(s.times, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)(ef.slot * kRing + r) * 2), r;
    return -1;
}
void time_end(Fx& s, Effect& ef, ID3D12GraphicsCommandList* l, int timed) {
    if (timed < 0) return;
    const UINT q = (UINT)(ef.slot * kRing + timed) * 2;
    l->EndQuery(s.times, D3D12_QUERY_TYPE_TIMESTAMP, q + 1);
    l->ResolveQueryData(s.times, D3D12_QUERY_TYPE_TIMESTAMP, q, 2, s.times_read, 8ull * q);
    ef.ring[timed].due = dev.signaled + 1;
}

/// The screen effects of run over a picture of the gameplay upscale's: null, or why none was drawn. scene: its input, the square root of
/// the colour, which the game's pass stores as RGB9E5 bits; it is left as R11G11B10F, as texture_srv then reads it. Else its output
const char* screen(Fx& s, Fx::Turns& by, const std::vector<Effect*>& run, const nvn_tex& pic, const nvn_view* view, bool scene) {
    static const bool limited = env_int("RX_D3D12_HARD_LIMIT_MB", 0) > 0;
    const uint32_t w = std::max(1u, (uint32_t)pic.d.width), h = std::max(1u, (uint32_t)pic.d.height);
    nvn_tex held = pic;
    held.d.format = NVN_FORMAT_R11G11B10F;
    if (pic.d.format != held.d.format && (!scene || pic.d.format != NVN_FORMAT_RGB9E5F)) return "the picture is of another format";
    const auto shape_why = [&](const Target* t) -> const char* {
        if (!t || !t->res) return "the picture is no render target";
        const D3D12_RESOURCE_DESC rd = desc_of(t->res.get());
        const bool same = rd.Width == w && rd.Height == h && rd.Format == kPicture && rd.SampleDesc.Count == 1 && rd.DepthOrArraySize == 1;
        return same ? nullptr : "the picture is held in another shape";
    };
    Target* t = nullptr;
    if (!scene)   // (the scene's below, once it was read: a picture with no target yet gets an empty one)
        if (const char* const why = shape_why(t = target_for(&held))) return why;
    const Fx::Turns& other = scene ? s.screen : s.scene;
    const uint64_t beside = other.im[0].res ? fx_plan::screen_bytes(other.im[0].size.w, other.im[0].size.h) : 0;
    if (fx_plan::screen_bytes(w, h) + beside > fx_plan::images_most(limited)) return "its images would take more than effects may here";
    // (each kept: builtin_pass knows a shader by its words' place)
    static const std::vector<uint32_t> load_words = fx_plan::constant_on(FX_LOAD_COMP_SPV, std::size(FX_LOAD_COMP_SPV)),
                                       root_words = fx_plan::constant_on(FX_STORE_COMP_SPV, std::size(FX_STORE_COMP_SPV));
    BuiltinPass* const store =
        scene ? builtin_pass("the mods' screen effects' last pass before the upscale (fx_store.comp)", root_words.data(), root_words.size(), 1, 1)
              : builtin_pass("the mods' screen effects' last pass (fx_store.comp)", FX_STORE_COMP_SPV, std::size(FX_STORE_COMP_SPV), 1, 1);
    BuiltinPass* const load = scene ? builtin_pass("the mods' screen effects' first pass (fx_load.comp)", load_words.data(), load_words.size(), 1, 1) : nullptr;
    if (!store || (scene && !load)) return "the renderer's own pass does not translate";
    const Size size{w, h};
    for (Image& im : by.im)
        if (!make(s, im, kPicture, size, scene ? "a screen effect's picture before the upscale" : "a screen effect's picture", scene && &im == by.im))
            return "no room for its images";
    const int32_t push[2] = {(int32_t)w, (int32_t)h};
    D3D12_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT, sampler.MaxAnisotropy = 1, sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    std::vector<D3D12_RESOURCE_BARRIER> b;
    ID3D12GraphicsCommandList* l = nullptr;
    if (scene) {
        if (!(l = cmd())) return "no command list";
        to(by.im[0], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, b), send(l, b);
        const bool loaded = builtin_dispatch(
            load,
            [&](const D3D12_CPU_DESCRIPTOR_HANDLE* views) {
                D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
                ud.Format = kPicture, ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                view_uav(by.im[0].res, nullptr, &ud, views[1]);
                return texture_srv(&pic, view, D3D12_SRV_DIMENSION_TEXTURE2D, views[0]);
            },
            &sampler, push, sizeof push, (w + 7) / 8, (h + 7) / 8);
        if (!loaded) return "the picture was refused as a texture";
        if (const char* const why = shape_why(t = target_for(&held))) return why;
        if (!(l = cmd())) return "no command list";   // (the views may have sent the list on)
    } else {
        target_level_state(t, 0, 1, D3D12_RESOURCE_STATE_COPY_SOURCE);
        if (!(l = cmd())) return "no command list";
        to(by.im[0], D3D12_RESOURCE_STATE_COPY_DEST, b), send(l, b);
        D3D12_TEXTURE_COPY_LOCATION d{}, from{};
        d.pResource = by.im[0].res, d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.pResource = t->res.get(), from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        l->CopyTextureRegion(&d, 0, 0, 0, &from, nullptr), list_copied();
    }
    begin(s, l);
    int at = 0;
    for (Effect* ef : run) {
        Image &given = by.im[at], &made = by.im[at ^ 1];
        Step& step = ef->steps[0];
        const int timed = time_begin(s, *ef, l);
        to(given, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, b), to(made, D3D12_RESOURCE_STATE_RENDER_TARGET, b), send(l, b);
        l->OMSetRenderTargets(1, &made.rtv, FALSE, nullptr);
        Bound in[GAME_OUT_INPUTS];
        for (Bound& x : in) x = {{given.res, given.format, size}, sampler_at(false, false)};
        draw(s, l, pipeline(s, step.pass, kPicture), in, step.params, size, 0, w);
        time_end(s, *ef, l, timed);
        ef->ran = s.present;
        at ^= 1;
    }
    Image& last = by.im[at];
    to(last, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, b), send(l, b);
    list_state_lost();
    ImageUse use;
    use.as = kPicture, use.written = true;
    const bool stored = builtin_dispatch(
        store,
        [&](const D3D12_CPU_DESCRIPTOR_HANDLE* views) {
            D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = kPicture, sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, sd.Texture2D.MipLevels = 1;
            view_srv(last.res, &sd, views[0]);
            return texture_uav(&held, scene ? nullptr : view, use, views[1]);
        },
        &sampler, push, sizeof push, (w + 7) / 8, (h + 7) / 8);
    if (!stored) return "the picture was refused as a storage image";
    by.at = s.present, by.into = pic.gpu;
    if (scene) s.scene_in = t, s.scene_writes = t->writes;
    return nullptr;
}

}  // namespace

void effects_scene(const nvn_tex& in, const nvn_view* view) {
    if (!scene_on.load(std::memory_order_relaxed)) return;
    Fx& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    std::vector<Effect*> run;
    for (Effect& ef : s.fx)
        if (ef.e.point == MKWVK_FX_BEFORE_UPSCALE && runs(s, ef)) run.push_back(&ef);
    if (!s.made || run.empty()) return;
    // (they are in the picture itself: nothing wrote it since, so they are not drawn over themselves)
    if (s.scene.into == in.gpu && s.scene_in && target_live(in.gpu, s.scene_in) && s.scene_in->writes == s.scene_writes) {
        for (Effect* ef : run) ef->ran = s.present;
        return void(s.scene.at = s.present);
    }
    const char* const why = screen(s, s.scene, run, in, view, true);
    for (Effect* ef : run) note_drawable(*ef, why);
}

void effects_screen(const nvn_tex& out, const nvn_view* view, bool kept) {
    if (!screen_on.load(std::memory_order_relaxed)) return;
    Fx& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.made || (kept && s.screen.at == s.present && s.screen.into == out.gpu)) return;
    std::vector<Effect*> run;
    for (const int point : {MKWVK_FX_AFTER_UPSCALE, MKWVK_FX_BEFORE_HUD})
        for (Effect& ef : s.fx)
            if (ef.e.point == point && runs(s, ef)) run.push_back(&ef);
    if (run.empty()) return;
    const char* const why = screen(s, s.screen, run, out, view, false);
    for (Effect* ef : run) note_drawable(*ef, why);
}

void effects_present(bool world) {
    if (!host || !host->game_post_passes || !host->game_post_report) return;
    const GamePassList* const l = host->game_post_passes();
    const uint64_t gen = l ? l->generation : 0;
    Fx& s = st();
    std::vector<Report> reports;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        s.present++, s.world = world;
        if (!s.ever) {
            if (gen == s.gen) return;
            if (!fx_list::any_shader(l)) return void(s.gen = gen);
            s.ever = true;
            refresh(s, l), s.gen = gen;
        }
        free_dead(s);
        if (gen != s.gen) s.gen = gen, refresh(s, l);
        const uint64_t done = dev.fence ? dev.fence->GetCompletedValue() : 0;
        bool screen_runs = false, scene_runs = false;
        for (Effect& ef : s.fx) {
            read_times(s, ef, done);
            if (!ef.output() && s.made && runs(s, ef)) (ef.e.point == MKWVK_FX_BEFORE_UPSCALE ? scene_runs : screen_runs) = true;
            if (!runs(s, ef))   // (its images' memory given back while it is off)
                for (Step& t : ef.steps) drop(s, t.image);
            const char* why = nullptr;
            const int state = state_of(s, ef, &why);
            const uint32_t us = ef.time.samples ? std::max(1u, (uint32_t)ef.time.avg_us) : 0;
            if (state == ef.told_state && (us == ef.told_us || s.present - ef.told_at < 60)) continue;   // (told as it changes, its time once a second)
            ef.told_state = state, ef.told_us = us, ef.told_at = s.present;
            reports.push_back({ef.e.id, state, us, why ? why : "", why != nullptr});
        }
        screen_on = screen_runs, scene_on = scene_runs;
        // (their images' memory given back when none runs, and in the menus, where the game has no gameplay upscale)
        for (const auto& [by, run] : {std::pair{&s.screen, screen_runs}, std::pair{&s.scene, scene_runs}})
            if (!run || s.present - by->at > kAgain)
                for (Image& im : by->im) drop(s, im);
    }
    for (const Report& r : reports) host->game_post_report(r.id, r.state, r.us, r.has_why ? r.why.c_str() : nullptr);
}

bool effects_on() {
    Fx& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    const bool on = s.ever && s.made && std::any_of(s.fx.begin(), s.fx.end(), [&](const Effect& ef) { return ef.output() && runs(s, ef); });
    if (!on && s.ever) drop(s, s.between[0]), drop(s, s.between[1]), drop(s, s.cropped);
    return on;
}

bool effects_draw(const EffectsPicture& p, ID3D12Resource* buffer, D3D12_CPU_DESCRIPTOR_HANDLE view, DXGI_FORMAT format) {
    Fx& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.made || !p.res || !p.w || !p.h || !buffer) return false;
    const Size size{p.w, p.h};
    static const bool limited = env_int("RX_D3D12_HARD_LIMIT_MB", 0) > 0;
    // which are drawn: those on, in this frame's world or not, whose images fit beside the ones before them: a pass's own, and the
    // picture itself between two effects (two at most, in turn) or cut out of the game's texture
    std::vector<Effect*> run;
    const uint64_t whole = (uint64_t)p.w * p.h * 4;
    uint64_t held = p.whole ? 0 : whole;
    for (Effect& ef : s.fx) {
        if (!ef.output() || !runs(s, ef)) continue;
        std::vector<GameOutStep> steps;
        for (const Step& t : ef.steps) steps.push_back(t.out);
        const bool now = fx_plan::drawn_now(ef.when, s.world);
        const uint64_t bytes = fx_plan::images_bytes(steps, p.w, p.h) + (now && (run.size() == 1 || run.size() == 2) ? whole : 0);
        const uint64_t most = fx_plan::images_most(limited);
        char why[160] = "";
        if (format == DXGI_FORMAT_R16G16B16A16_FLOAT)
            snprintf(why, sizeof why, "the game presents a half-float picture: output effects take an SDR one");
        else if (!fx_plan::sides_fit(steps, p.w, p.h) || held + bytes > most)
            snprintf(why, sizeof why, "its images would take %llu MB: output effects may take %llu MB together here",
                     (unsigned long long)((held + bytes + (1 << 20) - 1) >> 20), (unsigned long long)(most >> 20));
        if (*why) {
            note_drawable(ef, why);
            for (Step& t : ef.steps) drop(s, t.image);
            continue;
        }
        held += bytes;
        if (now) run.push_back(&ef);
        else note_drawable(ef, nullptr);
    }
    if (run.empty()) return false;
    // their images and pipelines, before anything is recorded
    const char* why = nullptr;
    if (!p.whole && !make(s, s.cropped, p.format, size, "the picture shown")) why = "no room for its images";
    for (size_t i = 0; i < 2 && !why; i++) {
        if (run.size() < i + 2) drop(s, s.between[i]);
        else if (!make(s, s.between[i], format, size, "the picture between two effects")) why = "no room for its images";
    }
    for (size_t i = 0; i < run.size() && !why; i++)
        for (size_t k = 0; k < run[i]->steps.size() && !why; k++) {
            Step& t = run[i]->steps[k];
            const bool last = k + 1 == run[i]->steps.size();
            const fx_list::StepSize z = fx_list::step_size(t.out, false, p.w, p.h);
            if (!last && !make(s, t.image, image_format(t.out.format), {z.w, z.h}, "a pass's image")) why = "no room for its images";
            if (last && !pipeline(s, t.pass, format)) {   // (as it is made: in the swapchain's format)
                Effect& ef = *run[i];
                ef.failed = true, ef.why = "the driver did not make a pass's pipeline";
                logf("d3d12: screen effects: %s's effect %016llx is stopped: %s", ef.e.mod, (unsigned long long)ef.e.id, ef.why.c_str());
                return false;   // (the next present draws the others)
            }
            if (last && run[i]->split >= 0.0f && !pipeline(s, s.copy, format)) why = "the driver did not make the line's pipeline";
        }
    ID3D12GraphicsCommandList* const l = why ? nullptr : cmd();
    if (!l) {
        for (Effect* ef : run)
            if (why) note_drawable(*ef, why);
        return false;
    }
    for (Effect* ef : run) note_drawable(*ef, nullptr);

    std::vector<D3D12_RESOURCE_BARRIER> b;
    Sampled picture{p.res, p.format, size};
    if (p.whole) {
        p.state(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    } else {
        p.state(D3D12_RESOURCE_STATE_COPY_SOURCE);
        to(s.cropped, D3D12_RESOURCE_STATE_COPY_DEST, b), send(l, b);
        D3D12_TEXTURE_COPY_LOCATION d{}, from{};
        d.pResource = s.cropped.res, d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.pResource = p.res, from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        const D3D12_BOX box{p.x, p.y, 0, p.x + p.w, p.y + p.h, 1};
        l->CopyTextureRegion(&d, 0, 0, 0, &from, &box), list_copied();
        to(s.cropped, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, b);
        picture = {s.cropped.res, p.format, size};
    }
    Image shown;   // (the swapchain's buffer, as one of these)
    shown.res = buffer, shown.rtv = view, shown.format = format, shown.size = size, shown.state = D3D12_RESOURCE_STATE_PRESENT;
    begin(s, l);
    for (size_t i = 0; i < run.size(); i++) {
        Effect& ef = *run[i];
        Image& made = i + 1 == run.size() ? shown : s.between[i & 1];
        const int timed = time_begin(s, ef, l);
        for (size_t k = 0; k < ef.steps.size(); k++) {
            Step& t = ef.steps[k];
            const bool last = k + 1 == ef.steps.size();
            Image& target = last ? made : t.image;
            Bound in[GAME_OUT_INPUTS];
            Size first;
            for (Bound& x : in) x.from = picture;   // (the registers the shader does not read: a view all the same)
            for (uint32_t n = 0; n < t.out.ninputs; n++) {
                const int from = fx_plan::source_of(t.out.inputs[n], (uint32_t)k);
                Sampled x = picture;
                if (from >= 0) {
                    Image& im = ef.steps[(size_t)from].image;
                    to(im, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, b);
                    x = {im.res, im.format, im.size};
                }
                if (!n) first = x.size;
                if (t.pass.declared >> n & 1)
                    in[fx_plan::register_of(t.pass.declared, n)] = {x, sampler_at(t.out.inputs[n].nearest, t.out.inputs[n].black_edge)};
            }
            to(target, D3D12_RESOURCE_STATE_RENDER_TARGET, b), send(l, b);
            l->OMSetRenderTargets(1, &target.rtv, FALSE, nullptr);
            uint8_t block[MKWVK_FX_PARAM_BYTES];
            std::memcpy(block, t.params, sizeof block);
            fx_plan::fill(block, t.out, first, target.size, size, s.world);
            // (a split: the picture as the effect was given it left of the line, its last pass right of it)
            const uint32_t line = last ? fx_plan::split_at(ef.split, target.size.w) : 0;
            if (line) {
                Bound given[GAME_OUT_INPUTS];
                for (Bound& x : given) x.from = picture;
                const float z[MKWVK_FX_PARAM_BYTES / 4]{(float)target.size.w, (float)target.size.h, 1.0f / (float)target.size.w, 1.0f / (float)target.size.h};
                draw(s, l, pipeline(s, s.copy, target.format), given, z, target.size, 0, line);
            }
            if (line < target.size.w) draw(s, l, pipeline(s, t.pass, target.format), in, block, target.size, line, target.size.w);
        }
        time_end(s, ef, l, timed);
        ef.ran = s.present;
        to(made, i + 1 == run.size() ? D3D12_RESOURCE_STATE_PRESENT : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, b), send(l, b);
        picture = {made.res, made.format, size};
    }
    list_state_lost();
    return true;
}

int effects_of(const char* mod, LsEffectStatus* out, int cap) {
    if (!mod || !*mod) return 0;
    Fx& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    int n = 0;
    for (const Effect& ef : s.fx) {
        if (std::strncmp(ef.e.mod, mod, MKWVK_FX_MOD - 1)) continue;
        if (out && n < cap) {
            LsEffectStatus& e = out[n] = LsEffectStatus{};
            const char* why = nullptr;
            e.state = (uint8_t)state_of(s, ef, &why);
            e.point = (uint8_t)ef.e.point, e.on = ef.e.on ? 1 : 0, e.player_on = s.player_off.count(ef.e.id) ? 0 : 1;
            e.gpu_us = ef.time.samples ? (uint32_t)ef.time.avg_us : 0;
            if (why) std::memcpy(e.why, why, fx_plan::cut(why, sizeof e.why - 1));
        }
        n++;
    }
    return n;
}

bool effects_player(const char* mod, int index, bool on) {
    if (!mod || !*mod || index < 0) return false;
    Fx& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    for (const Effect& ef : s.fx) {
        if (std::strncmp(ef.e.mod, mod, MKWVK_FX_MOD - 1) || index--) continue;
        if (on) s.player_off.erase(ef.e.id);
        else s.player_off.insert(ef.e.id);
        logf("d3d12: screen effects: effect %016llx switched %s by the player", (unsigned long long)ef.e.id, on ? "on" : "off");
        return true;
    }
    return false;
}

}  // namespace d3d
