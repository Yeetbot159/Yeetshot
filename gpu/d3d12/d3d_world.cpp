// (longshot) The mods' world layer on this back end (d3d_world.h). gpu/vk/vk_world_layer.cpp is the Vulkan back end's: the same lists,
// quads, shaders and depth model, which hold no Vulkan; here are their textures, buffers, pipelines and draws. What needs no GPU is in
// d3d_world_plan.h.
//
//  - once a present the game side's list is copied when it changed (world_present): what it names is valid only until it has
//    changed twice
//  - at the gameplay upscale, whichever upscaler drew it, the list is drawn into its picture with the scene's own camera, the
//    jitter taken out, each pixel tested against the scene's depth in the shader (world_draw): models first, with a depth of their
//    own between them, then the shapes
//  - the quads go through the upload ring each frame as a root descriptor; images and meshes are copied once, a few MB a frame
//
// A World root with occlude "depth" (a mod's UI standing in the scene) is not drawn here: it stays over the picture.
#include "d3d_world.h"

#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "d3d_draw.h"
#include "d3d_pass_image.h"
#include "d3d_recorder.h"
#include "d3d_retry.h"
#include "d3d_shader.h"
#include "d3d_temporal.h"
#include "d3d_world_plan.h"

#include "../vk/shaders/model_frag_spv.h"
#include "../vk/shaders/model_vert_spv.h"
#include "../vk/shaders/world_frag_spv.h"
#include "../vk/shaders/world_vert_spv.h"

// (the font's letters: stb_truetype (third_party/stb), a private copy in this file only)
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../../third_party/stb/imstb_truetype.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

// (the builder's generated ui_fonts.cpp: the bundled fonts, as d3d_ui_paint.cpp names them)
extern const unsigned longshot_font_strong_size;
extern const unsigned char longshot_font_strong[];

namespace d3d {

std::atomic<bool> world_on{false};

namespace {
namespace wl = world_layer;
using namespace world_plan;

constexpr int kFontPx = 48;              // (the font baked at this line height: a billboard's text is scaled from it)
constexpr uint32_t kRuntimeWords = 12;   // (dxil_spirv_vertex_runtime_data, as d3d_draw.cpp's root signature has it)
constexpr uint32_t kPushRoot = kPushFloats + 1;   // (the layer's push block, then a model's draw)
constexpr UINT kTextures = 1024, kDepths = 16;    // (views: a slot for each texture, and a ring for the scene's depth, one a draw)
constexpr int64_t kAgain = 120;          // (presents between two tries of what there was no room for)
enum RootParam : UINT { kPush, kRuntime, kVerts, kDraws, kTexture, kDepth, kParams };

struct Tex {
    pass_image::Image im;
    int slot = -1;             // (its view's)
    uint64_t rows = 0;         // (those copied so far)
    int64_t again = 0;         // (the present it is asked for again at, where there was no room)
    bool ready = false;
};
/// A model's mesh: its vertices, then its indices, in one buffer
struct Mesh {
    ID3D12Resource* buffer = nullptr;
    uint64_t vertex_bytes = 0, index_bytes = 0, done = 0;
    int64_t again = 0;
    std::deque<Tex> tex;
    bool ready = false;
};
struct Dead {
    uint64_t at;
    IUnknown* what;
    int slot;
    D3D12_CPU_DESCRIPTOR_HANDLE dsv;
};
/// The shapes' stages and pipelines, or the models'
struct Kind {
    ID3D12RootSignature* root = nullptr;
    Stage vertex, fragment;
    bool tried = false, made = false;
    std::unordered_map<int, ID3D12PipelineState*> pipes;   // (by the picture's format and, for models, whether depth is written)
};

struct Layer {
    std::mutex mu;
    bool limited = false;              // (the process has a limit of its own: a console)
    uint64_t gen = 0, serial = 0, built = 0;
    int64_t retake = 0;                // (the present the same list is taken again at: something had no memory. 0: none)
    bool ever = false;
    int64_t present = 0;
    Kept kept;
    world_list::Store store;
    world_list::List list;
    world_models::Store mstore;
    world_models::List mlist;
    std::vector<wl::Quad> quads;
    std::vector<wl::Group> groups;
    std::vector<ModelDraw> mdraws;
    bool needs_font = false, font_tried = false;
    wl::Glyph glyphs[wl::kChars]{};
    float ascent = 0;
    std::vector<uint8_t> font_pixels;  // (until uploaded)
    uint32_t font_w = 0, font_h = 0;
    Tex font, white;
    std::unordered_map<uint32_t, Tex> images;   // (by the renderer's id: world_list.h Image)
    std::unordered_map<uint64_t, Mesh> meshes;  // (by the game side's)
    Kind shapes, models;
    ID3D12DescriptorHeap* views = nullptr;
    UINT step = 0;
    bool heap_tried = false;
    std::vector<int> free_slots;
    int next_slot = 0;
    uint64_t depth_used[kDepths]{};
    UINT next_depth = 0;
    ID3D12Resource* depth = nullptr;   // (the models' own)
    D3D12_CPU_DESCRIPTOR_HANDLE depth_dsv{};
    uint32_t depth_w = 0, depth_h = 0;
    int64_t depth_again = 0;
    std::vector<Dead> dead;
    const char* told = nullptr;        // (the last reason the layer was not drawn, said when it changes)
    bool drew_once = false, drew_models = false, said_left = false, said_cut = false;
    int64_t drawn_at = -1;             // (the present it was last drawn in, and into which picture)
    uint64_t drawn_into = 0;
};
Layer& st() {
    static Layer* s = new Layer;   // (never destroyed: the process's end frees it)
    return *s;
}

bool kill_switch() {   // (RX_VK_WORLD=0, the Vulkan back end's: no mod's world layer is drawn, for an A/B)
    static const bool off = env_int("RX_VK_WORLD", 1) == 0;
    return off;
}

void later(Layer& s, IUnknown* what, int slot = -1, D3D12_CPU_DESCRIPTOR_HANDLE dsv = {}) {
    if (what || slot >= 0 || dsv.ptr) s.dead.push_back({dev.signaled + 1, what, slot, dsv});
}
void free_dead(Layer& s) {
    if (s.dead.empty()) return;
    const uint64_t done = dev.fence ? dev.fence->GetCompletedValue() : 0;
    std::erase_if(s.dead, [&](const Dead& x) {
        if (x.at > done) return false;
        if (x.what) x.what->Release();
        if (x.slot >= 0) s.free_slots.push_back(x.slot);
        if (x.dsv.ptr) dsv_heap.release(x.dsv);
        return true;
    });
}
void drop(Layer& s, Tex& t) {
    later(s, std::exchange(t.im.res.p, nullptr), t.slot);
    t.slot = -1, t.rows = 0, t.ready = false;
}
void drop(Layer& s, Mesh& m) {
    for (Tex& t : m.tex) drop(s, t);
    later(s, std::exchange(m.buffer, nullptr));
}
void drop_depth(Layer& s) {
    later(s, std::exchange(s.depth, nullptr), -1, std::exchange(s.depth_dsv, D3D12_CPU_DESCRIPTOR_HANDLE{}));
}

void not_drawn(Layer& s, const char* why) {
    if (why == s.told) return;
    s.told = why;
    logf("d3d12: mods' world layer: not drawn this frame (%s); said again when the reason changes", why);
}

// ---------------------------------------------------------------- what is made once

/// The views' heap: the textures', then the ring of the scene's depth
bool make_heap(Layer& s) {
    if (s.heap_tried) return s.views != nullptr;
    s.heap_tried = true;
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, hd.NumDescriptors = kTextures + kDepths;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (!device_ok(dev.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s.views)), "CreateDescriptorHeap (the mods' world layer's views)")) {
        s.views = nullptr;
        return false;
    }
    s.step = dev.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return true;
}
D3D12_CPU_DESCRIPTOR_HANDLE cpu_at(const Layer& s, UINT slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = cpu_start(s.views);
    return h.ptr += (SIZE_T)slot * s.step, h;
}
D3D12_GPU_DESCRIPTOR_HANDLE gpu_at(const Layer& s, UINT slot) {
    D3D12_GPU_DESCRIPTOR_HANDLE h = gpu_start(s.views);
    return h.ptr += (UINT64)slot * s.step, h;
}

/// The push block, Mesa's runtime data (zeros: every draw's first vertex is its buffer's first), the vertex stage's two arrays as root
/// descriptors, the texture and the scene's depth. The samplers never change: linear at the edge (a model's repeating), and the
/// depth's, which texelFetch does not use
bool make_root(Kind& k, bool repeat) {
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    D3D12_ROOT_PARAMETER params[kParams]{};
    for (const UINT i : {kPush, kRuntime}) {
        params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[i].Constants.RegisterSpace = i == kPush ? kPushSpace : kRuntimeSpace;
        params[i].Constants.Num32BitValues = i == kPush ? kPushRoot : kRuntimeWords;
    }
    for (const UINT i : {kVerts, kDraws}) {   // (storage buffers: in their class's space, read-only ones as shader resources)
        params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[i].Descriptor.ShaderRegister = i - kVerts, params[i].Descriptor.RegisterSpace = kClassSpace[kUav];
        params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    }
    for (const UINT i : {kTexture, kDepth}) {
        D3D12_DESCRIPTOR_RANGE& r = ranges[i - kTexture];
        r.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, r.NumDescriptors = 1;
        r.BaseShaderRegister = i - kTexture, r.RegisterSpace = kClassSpace[kSrv];
        params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[i].DescriptorTable.NumDescriptorRanges = 1, params[i].DescriptorTable.pDescriptorRanges = &r;
        params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    for (UINT i = 0; i < 2; i++) {
        D3D12_STATIC_SAMPLER_DESC& d = samplers[i];
        d.Filter = i ? D3D12_FILTER_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        d.AddressU = d.AddressV = d.AddressW = repeat && !i ? D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        d.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS, d.MaxLOD = D3D12_FLOAT32_MAX;
        d.ShaderRegister = i, d.RegisterSpace = kClassSpace[kSampler], d.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    D3D12_ROOT_SIGNATURE_DESC d{};
    d.NumParameters = kParams, d.pParameters = params, d.NumStaticSamplers = 2, d.pStaticSamplers = samplers;
    Ref<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, blob.put(), err.put()))) {
        logf("d3d12: mods' world layer: the root signature: %s", err ? (const char*)err->GetBufferPointer() : "?");
        return false;
    }
    return device_ok(dev.dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&k.root)),
                     "CreateRootSignature (the mods' world layer)");
}

/// A kind's two stages and its root signature, once. false: not here (said once), or no memory for it now (asked again)
bool make_kind(Kind& k, bool models) {
    if (k.tried) return k.made;
    if (!memory_there(kTranslateBytes, 0)) return false;
    k.tried = true;
    const auto words = [&](bool vertex) {
        return vertex ? models ? std::vector<uint32_t>(std::begin(MODEL_VERT_SPV), std::end(MODEL_VERT_SPV))
                               : std::vector<uint32_t>(std::begin(WORLD_VERT_SPV), std::end(WORLD_VERT_SPV))
               : models ? std::vector<uint32_t>(std::begin(MODEL_FRAG_SPV), std::end(MODEL_FRAG_SPV))
                        : std::vector<uint32_t>(std::begin(WORLD_FRAG_SPV), std::end(WORLD_FRAG_SPV));
    };
    std::string why;
    bool ok = builtin_stage(words(true), true, k.vertex, why) && builtin_stage(words(false), false, k.fragment, why);
    const auto takes = [](const Stage& st, uint32_t srvs, uint32_t buffers) {
        return !st.count[kCbv] && st.count[kSrv] == srvs && st.count[kUav] == buffers;
    };
    if (ok && (!takes(k.vertex, 0, models ? 2 : 1) || !takes(k.fragment, 2, 0))) ok = false, why = "its registers are others";
    if (ok && !stages_link(fx_plan::signature(k.vertex.dxil, "OSG1"), fx_plan::signature(k.fragment.dxil, "ISG1")))
        ok = false, why = "its stages do not link";
    if (ok && !make_root(k, models)) ok = false, why = "its root signature was not made";
    if (!ok) logf("d3d12: mods' world layer: no %s drawn here: %s", models ? "model is" : "shape is", why.c_str());
    return k.made = ok;
}

/// The kind's pipeline into a picture of this format: alpha blended, the picture's own alpha kept. A model's tests a depth of its own,
/// written by the opaque and masked parts (write), not by the blended ones; both its sides are drawn
ID3D12PipelineState* pipeline(Kind& k, bool models, bool write, DXGI_FORMAT format) {
    const int key = (int)format * 2 + (write ? 1 : 0);
    if (const auto it = k.pipes.find(key); it != k.pipes.end()) return it->second;
    // (none left for the driver's compiler: it writes null and closes the app, as d3d_draw.cpp's pipelines are kept from)
    if (!memory_there(pipeline_bytes(k.vertex.dxil.size() + k.fragment.dxil.size()), 0)) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = k.root;
    d.VS = {k.vertex.dxil.data(), k.vertex.dxil.size()};
    d.PS = {k.fragment.dxil.data(), k.fragment.dxil.size()};
    D3D12_RENDER_TARGET_BLEND_DESC& b = d.BlendState.RenderTarget[0];
    b.BlendEnable = TRUE;
    b.SrcBlend = D3D12_BLEND_SRC_ALPHA, b.DestBlend = D3D12_BLEND_INV_SRC_ALPHA, b.BlendOp = D3D12_BLEND_OP_ADD;
    b.SrcBlendAlpha = D3D12_BLEND_ZERO, b.DestBlendAlpha = D3D12_BLEND_ONE, b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    b.LogicOp = D3D12_LOGIC_OP_NOOP, b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID, d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.FrontCounterClockwise = TRUE, d.RasterizerState.DepthClipEnable = TRUE;
    if (models) {
        d.DepthStencilState.DepthEnable = TRUE, d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        d.DepthStencilState.DepthWriteMask = write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
        d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    }
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1, d.RTVFormats[0] = format, d.SampleDesc.Count = 1;
    ID3D12PipelineState* pipe = nullptr;
    if (!device_ok(dev.dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pipe)), "CreateGraphicsPipelineState (the mods' world layer)"))
        pipe = nullptr;
    else name_object(pipe, "the mods' world layer's %s (DXGI format %d)", models ? "models" : "shapes", (int)format);
    return k.pipes[key] = pipe;
}

// ---------------------------------------------------------------- textures and meshes

/// The bundled Libertinus Sans Bold's letters from U+0020 to U+00FF in one channel, the first time a list has a text
bool bake_font(Layer& s) {
    if (s.font_tried) return s.font_w != 0;
    s.font_tried = true;
    stbtt_fontinfo info;
    if (!longshot_font_strong_size || !stbtt_InitFont(&info, longshot_font_strong, 0))
        return logf("d3d12: mods' world layer: the bundled font could not be read: billboards' texts are not drawn"), false;
    std::vector<stbtt_bakedchar> baked(wl::kChars);
    for (const uint32_t h : {512u, 1024u}) {
        s.font_pixels.assign((size_t)1024 * h, 0);
        if (stbtt_BakeFontBitmap(longshot_font_strong, 0, (float)kFontPx, s.font_pixels.data(), 1024, (int)h, wl::kFirstChar, wl::kChars,
                                 baked.data()) <= 0)
            continue;
        s.font_w = 1024, s.font_h = h;
        break;
    }
    if (!s.font_w) {
        std::vector<uint8_t>().swap(s.font_pixels);
        return logf("d3d12: mods' world layer: the font's letters did not fit their atlas: billboards' texts are not drawn"), false;
    }
    int ascent = 0, descent = 0, gap = 0;
    stbtt_GetFontVMetrics(&info, &ascent, &descent, &gap);
    s.ascent = (float)ascent * stbtt_ScaleForPixelHeight(&info, (float)kFontPx);
    for (int i = 0; i < wl::kChars; i++) {
        const stbtt_bakedchar& b = baked[(size_t)i];
        s.glyphs[i] = {(float)b.x0, (float)b.y0, (float)b.x1, (float)b.y1, b.xoff, b.yoff, b.xadvance};
    }
    return true;
}

/// t of w x h texels from pixels (bpp bytes each), some of its rows a frame: true once it is all there
bool upload(Layer& s, Tex& t, const uint8_t* pixels, uint32_t w, uint32_t h, DXGI_FORMAT format, uint64_t& budget) {
    if (t.ready) return true;
    if (!pixels || s.present < t.again) return false;
    const uint32_t bpp = pass_image::texel_bytes(format);
    if (!t.im.res) {
        if (t.slot < 0) {
            if (s.free_slots.empty() && s.next_slot >= (int)kTextures) return false;
            if (s.free_slots.empty()) t.slot = s.next_slot++;
            else t.slot = s.free_slots.back(), s.free_slots.pop_back();
        }
        t.again = s.present + kAgain;
        if (!memory_room(image_bytes(w, h), "a texture of the mods' world layer") ||
            !pass_image::make(t.im, format, w, h, "CreateCommittedResource (the mods' world layer's texture)", 1, false))
            return false;
        name_object(t.im.res.get(), "the mods' world layer: a texture, %ux%u", w, h);
        t.again = 0;
        pass_image::srv(t.im, cpu_at(s, (UINT)t.slot));
    }
    const uint64_t pitch = ((uint64_t)w * bpp + 255) & ~255ull;
    while (const uint64_t n = next_rows(t.rows, h, pitch, budget)) {
        ID3D12Resource* from = nullptr;
        uint64_t at = 0;
        uint8_t* const p = ring_upload(pitch * n, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &from, &at);
        ID3D12GraphicsCommandList* const l = p ? cmd() : nullptr;
        if (!l) return false;
        for (uint64_t y = 0; y < n; y++) std::memcpy(p + y * pitch, pixels + (t.rows + y) * w * bpp, (size_t)w * bpp);
        D3D12_TEXTURE_COPY_LOCATION a{}, d{};
        a.pResource = from, a.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        a.PlacedFootprint.Offset = at, a.PlacedFootprint.Footprint = {format, w, (UINT)n, 1, (UINT)pitch};
        d.pResource = t.im.res.get(), d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        l->CopyTextureRegion(&d, 0, (UINT)t.rows, 0, &a, nullptr);
        list_copied();
        t.rows += n, budget -= pitch * n;
    }
    if (t.rows < h) return false;
    ID3D12GraphicsCommandList* const l = cmd();
    if (!l) return false;
    std::vector<D3D12_RESOURCE_BARRIER> b;
    pass_image::to(t.im, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, b), pass_image::flush_barriers(l, b);
    return t.ready = true;
}

/// A mesh's buffer and textures, those not there yet: true once it is all there, and its copies in memory let go
bool upload(Layer& s, Mesh& g, world_models::Mesh& m, uint64_t& budget) {
    if (g.ready) return true;
    if (s.present < g.again) return false;
    if (!g.buffer) {
        g.vertex_bytes = (uint64_t)m.vertex_count * world_models::kFloats * 4, g.index_bytes = (uint64_t)m.index_count * 4;
        g.again = s.present + kAgain;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, bd.Width = g.vertex_bytes + g.index_bytes;
        bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1, bd.SampleDesc.Count = 1, bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (!memory_room(bd.Width, "a model of the mods' world layer")) return false;
        if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                        IID_PPV_ARGS(&g.buffer)), "CreateCommittedResource (the mods' world layer's model)"))
            return g.buffer = nullptr, false;
        name_object(g.buffer, "the mods' world layer: a model's mesh");
        g.again = 0;
        for (size_t i = 0; i < m.textures.size(); i++) g.tex.emplace_back();
    }
    const uint64_t all = g.vertex_bytes + g.index_bytes;
    while (const uint64_t n = next_rows(g.done, all, 1, budget)) {
        ID3D12Resource* from = nullptr;
        uint64_t at = 0;
        uint8_t* const p = ring_upload(n, 16, &from, &at);
        ID3D12GraphicsCommandList* const l = p ? cmd() : nullptr;
        if (!l) return false;
        const uint64_t v = g.done < g.vertex_bytes ? std::min(n, g.vertex_bytes - g.done) : 0;   // (of them vertices)
        if (v) std::memcpy(p, (const uint8_t*)m.vertices.data() + g.done, v);
        if (n > v) std::memcpy(p + v, (const uint8_t*)m.indices.data() + (g.done + v - g.vertex_bytes), n - v);
        l->CopyBufferRegion(g.buffer, g.done, from, at, n);
        list_copied();
        g.done += n, budget -= n;
        if (g.done < all) continue;
        D3D12_RESOURCE_BARRIER b{};   // (a buffer: in COMMON again at each list's end, promoted to what a list reads it as)
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {g.buffer, 0, D3D12_RESOURCE_STATE_COPY_DEST,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_INDEX_BUFFER};
        l->ResourceBarrier(1, &b);
    }
    bool there = g.done >= all;
    for (size_t i = 0; i < m.textures.size(); i++)
        there &= upload(s, g.tex[i], m.textures[i].rgba.data(), m.textures[i].w, m.textures[i].h, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, budget);
    if (!there) return false;
    std::vector<float>().swap(m.vertices), std::vector<uint32_t>().swap(m.indices);
    for (world_models::Texture& t : m.textures) std::vector<uint8_t>().swap(t.rgba);
    return m.uploaded = g.ready = true;
}

/// The models' depth, at the picture's size
bool make_depth(Layer& s, uint32_t w, uint32_t h) {
    if (s.depth && s.depth_w == w && s.depth_h == h) return true;
    drop_depth(s);
    if (s.present < s.depth_again) return false;
    s.depth_again = s.present + kAgain;
    if (!memory_room((uint64_t)w * h * 4, "the depth of the mods' models") || !dsv_heap.alloc(&s.depth_dsv)) return false;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, rd.Width = w, rd.Height = h, rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_D32_FLOAT, rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    D3D12_CLEAR_VALUE far_{};
    far_.Format = rd.Format, far_.DepthStencil.Depth = 1.0f;
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_DEPTH_WRITE, &far_, IID_PPV_ARGS(&s.depth)),
                   "CreateCommittedResource (the depth of the mods' models)")) {
        s.depth = nullptr;
        return drop_depth(s), false;
    }
    name_object(s.depth, "the mods' world layer: the models' depth");
    view_dsv(s.depth, nullptr, s.depth_dsv);
    s.depth_w = w, s.depth_h = h, s.depth_again = 0;
    return true;
}

/// The quads made again from the list (it changed), the images it no longer names let go
void rebuild(Layer& s) {
    const MkwVkWorldList& l = s.list.l;
    s.needs_font = false;
    for (uint32_t i = 0; i < l.nitems; i++) s.needs_font |= l.items[i].kind == MKWVK_WORLD_TEXT_ITEM;
    const bool font = s.needs_font && bake_font(s);
    wl::build(l, font ? s.glyphs : nullptr, (float)s.font_w, (float)s.font_h, (float)kFontPx, s.ascent, s.quads, s.groups);
    if (const size_t left = cut(s.quads, s.groups, quads_most(s.limited)); left && !s.said_cut) {
        s.said_cut = true;
        logf("d3d12: mods' world layer: %zu quads past the %zu a frame draws here are left out", left, quads_most(s.limited));
    }
    s.built = s.serial;
}

/// What the list draws with and is not there yet, copied: the white texel, the font, its images, its models' meshes. false: not even the texel
bool upload_all(Layer& s) {
    uint64_t budget = frame_bytes(s.limited);
    static const uint8_t white[4] = {255, 255, 255, 255};
    if (!upload(s, s.white, white, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, budget)) return false;
    if (s.needs_font && s.font_w && upload(s, s.font, s.font_pixels.data(), s.font_w, s.font_h, DXGI_FORMAT_R8_UNORM, budget))
        std::vector<uint8_t>().swap(s.font_pixels);
    for (MkwVkUiImage& im : s.list.images) {
        if (!im.rgba || !upload(s, s.images[im.id], im.rgba, im.w, im.h, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, budget)) continue;
        im.rgba = nullptr;   // (there: the copy in memory let go. Its id stays, so that it is not copied again)
        for (auto& [id, kept] : s.store.images)
            if (kept.id == im.id) std::vector<uint8_t>().swap(kept.rgba);
    }
    for (const world_models::Instance& in : s.mlist.items)
        if (const auto m = s.mstore.meshes.find(in.mesh); m != s.mstore.meshes.end()) upload(s, s.meshes[in.mesh], m->second, budget);
    return true;
}

const Tex* texture_of_group(Layer& s, uint32_t texture) {
    if (!texture) return &s.white;
    if (texture == 1) return s.font.ready ? &s.font : nullptr;
    if (texture - 2 >= s.list.images.size()) return nullptr;
    const auto it = s.images.find(s.list.images[texture - 2].id);
    return it != s.images.end() && it->second.ready ? &it->second : nullptr;
}

/// A part of a model to draw: [0] the opaque and masked ones, then the blended ones
struct Part {
    const Mesh* mesh;
    const world_models::Part* part;
    const Tex* texture;
    uint32_t draw;
};
void models_list(Layer& s, std::vector<Part> (&parts)[2]) {
    s.mdraws.clear();
    for (const world_models::Instance& in : s.mlist.items) {
        const auto g = s.meshes.find(in.mesh);
        const auto m = s.mstore.meshes.find(in.mesh);
        if (g == s.meshes.end() || !g->second.ready || m == s.mstore.meshes.end()) continue;
        for (const world_models::Part& p : m->second.parts) {
            if (s.mdraws.size() >= parts_most(s.limited)) return;
            const Tex* const t = p.texture >= 0 && (size_t)p.texture < g->second.tex.size() ? &g->second.tex[(size_t)p.texture] : nullptr;
            parts[p.alpha == GAME_MODEL_BLEND].push_back({&g->second, &p, t ? t : &s.white, (uint32_t)s.mdraws.size()});
            s.mdraws.push_back(model_draw(in, p, t != nullptr));
        }
    }
}

}  // namespace

// ---------------------------------------------------------------- once a present, and at the upscale

void world_present() {
    if (!host || !host->game_world_draws || kill_switch()) return;
    const GameWorldList* const g = host->game_world_draws();
    const GameWorldModelList* const mg = host->game_world_models ? host->game_world_models() : nullptr;
    const uint64_t gen = g ? g->generation : 0;
    Layer& s = st();
    std::lock_guard lk(s.mu);
    frame_info(&s.present, nullptr, nullptr, nullptr);
    free_dead(s);
    if (!g || (gen == s.gen && !(s.retake && s.present >= s.retake))) return;
    s.gen = gen, s.retake = 0;
    if (!s.ever && !g->count && (!mg || !mg->count)) return;   // (no mod ever drew in the world)
    s.ever = true, s.limited = memory_limit_mb() != 0;
    // (a copy is made of each new one, until the GPU has it: never the last of a console's memory)
    const auto room = [&](uint64_t id, bool mesh, uint64_t bytes) {
        if (mesh ? s.mstore.meshes.count(id) != 0 : s.store.images.count(id) != 0) return true;
        if (memory_there((size_t)bytes, 0)) return true;
        return s.retake = s.present + kAgain, false;
    };
    keep(g, mg, kept_most(s.limited), room, s.kept);
    if ((s.kept.images_left || s.kept.meshes_left) && !s.said_left) {
        s.said_left = true;
        logf("d3d12: mods' world layer: %u images and %u models are not drawn: no memory for them now, or more than the %llu MB it may take",
             s.kept.images_left, s.kept.meshes_left, (unsigned long long)(kept_most(s.limited) >> 20));
    }
    world_list::make(&s.kept.draws, ++s.serial, s.store, s.list);
    world_models::make(&s.kept.models, s.mstore, s.mlist);
    std::erase_if(s.images, [&](auto& x) {
        const bool named = std::any_of(s.list.images.begin(), s.list.images.end(), [&](const MkwVkUiImage& im) { return im.id == x.first; });
        return !named && (drop(s, x.second), true);
    });
    std::erase_if(s.meshes, [&](auto& x) { return !s.mstore.meshes.count(x.first) && (drop(s, x.second), true); });
    if (s.mlist.items.empty()) drop_depth(s);
    world_on.store(s.list.l.nitems || !s.mlist.items.empty(), std::memory_order_relaxed);
}

void world_draw(const nvn_tex& out, const nvn_view* view, const WorldScene& scene, bool kept) {
    if (!world_on.load(std::memory_order_relaxed)) return;
    Layer& s = st();
    std::lock_guard lk(s.mu);
    int64_t now = 0;
    frame_info(&now, nullptr, nullptr, nullptr);
    if (kept && s.drawn_at == now && s.drawn_into == out.gpu) return;
    if (!scene.depth) return not_drawn(s, "no 3D scene this frame");
    const world_depth::Model model = world_depth::model_of(scene.projection);
    if (!model.ok) return not_drawn(s, "the scene's projection is not a perspective one");
    const Attachment a = attachment_for(&out, view);
    if (!a.t || a.t->depth || a.level || a.layers != 1 || std::max(a.t->d.samples, 1) != 1) return not_drawn(s, "the picture is not one plain 2D image");
    if (!make_heap(s)) return not_drawn(s, "its views' heap was not made");
    const bool has_models = !s.mlist.items.empty() && make_kind(s.models, true);
    if (!make_kind(s.shapes, false) && !has_models) return not_drawn(s, "its shaders are not there");
    if (s.built != s.serial) rebuild(s);
    if (!upload_all(s)) return not_drawn(s, "no room for what it draws with");

    const uint32_t w = a.t->phys_w ? a.t->phys_w : a.t->d.width, h = a.t->phys_h ? a.t->phys_h : a.t->d.height;
    std::vector<Part> parts[2];
    ID3D12PipelineState *const shapes = s.shapes.made && !s.quads.empty() ? pipeline(s.shapes, false, false, a.format) : nullptr,
                        *const opaque = has_models ? pipeline(s.models, true, true, a.format) : nullptr,
                        *const blended = has_models ? pipeline(s.models, true, false, a.format) : nullptr;
    if (opaque && blended && make_depth(s, w, h)) models_list(s, parts);
    const size_t model_parts = parts[0].size() + parts[1].size();
    if (!shapes && !model_parts) return;   // (still waiting: images or meshes on their way)

    // (the views and the states first, then the ring once, for both arrays: taking from it may send the list, and what was taken before
    // would be the sent list's. The depth's slot: sixteen draws behind, never so far)
    const UINT slot = s.next_depth;
    s.next_depth = (slot + 1) % kDepths;
    if (s.depth_used[slot] && s.depth_used[slot] <= dev.signaled) gpu_wait(s.depth_used[slot]);
    if (!depth_srv(scene.depth, cpu_at(s, kTextures + slot))) return not_drawn(s, "the scene's depth is not an image it can sample");
    target_level_state(a.t, a.level, 1, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const uint64_t quads_bytes = shapes ? s.quads.size() * sizeof(wl::Quad) : 0, draws_bytes = model_parts ? s.mdraws.size() * sizeof(ModelDraw) : 0;
    ID3D12Resource* ring = nullptr;
    uint64_t at = 0;
    uint8_t* const p = ring_upload(quads_bytes + draws_bytes, 256, &ring, &at);
    ID3D12GraphicsCommandList* const l = p ? cmd() : nullptr;
    if (!l) return not_drawn(s, "no room in the upload ring");
    s.depth_used[slot] = dev.signaled + 1;
    if (quads_bytes) std::memcpy(p, s.quads.data(), quads_bytes);
    if (draws_bytes) std::memcpy(p + quads_bytes, s.mdraws.data(), draws_bytes);
    const D3D12_GPU_VIRTUAL_ADDRESS quads_at = ring->GetGPUVirtualAddress() + at, draws_at = quads_at + quads_bytes;

    a.t->drawn = true, a.t->e5 = false;
    target_rendered(a.t);
    float push[kPushRoot]{};
    push_block(push, scene.view_projection, scene.projection, scene.jitter, model, w, h, scene.width, scene.height);
    const auto begin = [&](const Kind& k, const D3D12_CPU_DESCRIPTOR_HANDLE* depth) {
        const uint32_t zeros[kRuntimeWords]{};
        l->SetDescriptorHeaps(1, &s.views);
        l->SetGraphicsRootSignature(k.root);
        l->SetGraphicsRoot32BitConstants(kPush, kPushRoot, push, 0);
        l->SetGraphicsRoot32BitConstants(kRuntime, kRuntimeWords, zeros, 0);
        l->SetGraphicsRootDescriptorTable(kDepth, gpu_at(s, kTextures + slot));
        l->OMSetRenderTargets(1, &a.view, FALSE, depth);
        const D3D12_VIEWPORT vp{0, 0, (float)w, (float)h, 0.0f, 1.0f};
        const D3D12_RECT sc{0, 0, (LONG)w, (LONG)h};
        l->RSSetViewports(1, &vp), l->RSSetScissorRects(1, &sc);
        l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    };
    if (model_parts) {
        begin(s.models, &s.depth_dsv);
        l->ClearDepthStencilView(s.depth_dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        l->SetGraphicsRootShaderResourceView(kDraws, draws_at);
        for (int pass = 0; pass < 2; pass++) {
            if (!parts[pass].empty()) l->SetPipelineState(pass ? blended : opaque);
            for (const Part& x : parts[pass]) {
                const D3D12_GPU_VIRTUAL_ADDRESS mesh = x.mesh->buffer->GetGPUVirtualAddress();
                const D3D12_INDEX_BUFFER_VIEW ib{mesh + x.mesh->vertex_bytes, (UINT)x.mesh->index_bytes, DXGI_FORMAT_R32_UINT};
                l->SetGraphicsRoot32BitConstants(kPush, 1, &x.draw, kPushFloats);
                l->SetGraphicsRootShaderResourceView(kVerts, mesh);
                l->SetGraphicsRootDescriptorTable(kTexture, gpu_at(s, (UINT)x.texture->slot));
                l->IASetIndexBuffer(&ib);
                l->DrawIndexedInstanced(x.part->count, 1, x.part->first, 0, 0);
            }
        }
    }
    size_t drawn = 0;
    if (shapes) {
        begin(s.shapes, nullptr);
        l->SetPipelineState(shapes);
        l->SetGraphicsRootShaderResourceView(kDraws, quads_at);   // (the models' alone: set to something all the same)
        for (const wl::Group& g : s.groups) {
            const Tex* const t = texture_of_group(s, g.texture);
            if (!t) continue;   // (on its way)
            l->SetGraphicsRootShaderResourceView(kVerts, quads_at + (uint64_t)g.first * sizeof(wl::Quad));
            l->SetGraphicsRootDescriptorTable(kTexture, gpu_at(s, (UINT)t->slot));
            l->DrawInstanced(g.count * 6, 1, 0, 0);
            drawn += g.count;
        }
    }
    list_state_lost();   // (its heap, root signature, pipelines and targets: the next draw sets this back end's again)
    pass_step("the mods' world layer");
    s.drawn_at = now, s.drawn_into = out.gpu;
    if (s.told) s.told = nullptr, logf("d3d12: mods' world layer: drawn again");
    if (drawn && !s.drew_once)
        s.drew_once = true, logf("d3d12: mods' world layer: drawn (%zu quads in %zu groups) on the picture, %ux%u, the scene %ux%u", drawn,
                                 s.groups.size(), w, h, scene.width, scene.height);
    if (model_parts && !s.drew_models)
        s.drew_models = true, logf("d3d12: mods' world layer: models drawn (%zu models, %zu parts, %llu triangles)", s.mlist.items.size(),
                                   model_parts, (unsigned long long)s.mlist.triangles);
}

}  // namespace d3d
