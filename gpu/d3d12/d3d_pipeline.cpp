// (longshot) The Direct3D 12 back end's pipeline state (d3d_pipeline.h): the bound NVN state as D3D12's pipeline descriptions, as
// gpu/vk/vk_draw.cpp makes Vulkan's (compare_op .. vertex_format, build_graphics, dynamic_state, sampler_make), with its reasons.
//
// Vulkan sets much of this at each draw (dynamic state); D3D12 keeps it in the pipeline. So a field that does nothing here (a
// disabled blend's factors, a stencil test's masks when there is none) takes its default: one pipeline for each state that draws
// differently. What the Vulkan back end decides from the device, the menu or the targets' sizes (its vendor fixes, the shadow
// maps' bias, the upscalers' LOD bias, its RX_VK_ switches) is not a function of the state: the draw's, not here.
#include "d3d_pipeline.h"

#include "d3d_depth_bias.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace d3d {

namespace {

// ---- NVN state to D3D12 (gpu/vk/vk_draw.cpp compare_op, stencil_op, blend_factor, blend_op)

// (NVN's comparison functions and stencil operations are D3D12's numbers: NEVER = 1 .. ALWAYS = 8, KEEP = 1 .. DECR_WRAP = 8,
// NVN's INCR and DECR saturating as D3D12's INCR_SAT and DECR_SAT)
static_assert((int)NVN_COMPARE_FUNC_NEVER == (int)D3D12_COMPARISON_FUNC_NEVER &&
                  (int)NVN_COMPARE_FUNC_GEQUAL == (int)D3D12_COMPARISON_FUNC_GREATER_EQUAL &&
                  (int)NVN_COMPARE_FUNC_ALWAYS == (int)D3D12_COMPARISON_FUNC_ALWAYS,
              "NVN's comparison functions are D3D12's");
static_assert((int)NVN_STENCIL_OP_KEEP == (int)D3D12_STENCIL_OP_KEEP &&
                  (int)NVN_STENCIL_OP_INCR == (int)D3D12_STENCIL_OP_INCR_SAT &&
                  (int)NVN_STENCIL_OP_INCR_WRAP == (int)D3D12_STENCIL_OP_INCR &&
                  (int)NVN_STENCIL_OP_DECR_WRAP == (int)D3D12_STENCIL_OP_DECR,
              "NVN's stencil operations are D3D12's");

D3D12_COMPARISON_FUNC compare_func(uint32_t f) {
    return f >= 1 && f <= 8 ? (D3D12_COMPARISON_FUNC)f : D3D12_COMPARISON_FUNC_ALWAYS;   // (another value: ALWAYS, as on Vulkan)
}
D3D12_STENCIL_OP stencil_op(uint32_t o) {
    return o >= 1 && o <= 8 ? (D3D12_STENCIL_OP)o : D3D12_STENCIL_OP_KEEP;
}
/// alpha: the alpha channel's factor. D3D12 takes no colour factor there; a colour factor's alpha (its meaning there in NVN and
/// Vulkan) is the alpha factor, exactly
D3D12_BLEND blend_factor(uint32_t f, bool alpha) {
    switch (f) {
    case NVN_BLEND_FUNC_ZERO: return D3D12_BLEND_ZERO;
    case NVN_BLEND_FUNC_ONE: return D3D12_BLEND_ONE;
    case NVN_BLEND_FUNC_SRC_COLOR: return alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_SRC_COLOR;
    case NVN_BLEND_FUNC_ONE_MINUS_SRC_COLOR: return alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_INV_SRC_COLOR;
    case NVN_BLEND_FUNC_SRC_ALPHA: return D3D12_BLEND_SRC_ALPHA;
    case NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA: return D3D12_BLEND_INV_SRC_ALPHA;
    case NVN_BLEND_FUNC_DST_ALPHA: return D3D12_BLEND_DEST_ALPHA;
    case NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA: return D3D12_BLEND_INV_DEST_ALPHA;
    case NVN_BLEND_FUNC_DST_COLOR: return alpha ? D3D12_BLEND_DEST_ALPHA : D3D12_BLEND_DEST_COLOR;
    case NVN_BLEND_FUNC_ONE_MINUS_DST_COLOR: return alpha ? D3D12_BLEND_INV_DEST_ALPHA : D3D12_BLEND_INV_DEST_COLOR;
    case NVN_BLEND_FUNC_SRC_ALPHA_SATURATE: return D3D12_BLEND_SRC_ALPHA_SAT;
    // (the blend constant: BLEND_FACTOR is its colour in a colour factor and its alpha in an alpha one. Its alpha in a colour
    // factor is D3D12's ALPHA_FACTOR, which needs the device's AlphaBlendFactorSupported (D3D12_FEATURE_D3D12_OPTIONS13), and
    // nothing here may ask the device: the whole constant there, the same while its colour equals its alpha)
    case NVN_BLEND_FUNC_CONSTANT_COLOR: case NVN_BLEND_FUNC_CONSTANT_ALPHA: return D3D12_BLEND_BLEND_FACTOR;
    case NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_COLOR: case NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_ALPHA:
        return D3D12_BLEND_INV_BLEND_FACTOR;
    case NVN_BLEND_FUNC_SRC1_COLOR: return alpha ? D3D12_BLEND_SRC1_ALPHA : D3D12_BLEND_SRC1_COLOR;
    case NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR: return alpha ? D3D12_BLEND_INV_SRC1_ALPHA : D3D12_BLEND_INV_SRC1_COLOR;
    case NVN_BLEND_FUNC_SRC1_ALPHA: return D3D12_BLEND_SRC1_ALPHA;
    case NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA: return D3D12_BLEND_INV_SRC1_ALPHA;
    default: return D3D12_BLEND_ONE;
    }
}
D3D12_BLEND_OP blend_op(uint32_t e) {
    switch (e) {
    case NVN_BLEND_EQUATION_SUB: return D3D12_BLEND_OP_SUBTRACT;
    case NVN_BLEND_EQUATION_REVERSE_SUB: return D3D12_BLEND_OP_REV_SUBTRACT;
    case NVN_BLEND_EQUATION_MIN: return D3D12_BLEND_OP_MIN;
    case NVN_BLEND_EQUATION_MAX: return D3D12_BLEND_OP_MAX;
    default: return D3D12_BLEND_OP_ADD;
    }
}
/// NVN's logic operations (OpenGL's order, CLEAR .. SET) as D3D12's
D3D12_LOGIC_OP logic_op(uint32_t o) {
    static constexpr D3D12_LOGIC_OP ops[16] = {
        D3D12_LOGIC_OP_CLEAR, D3D12_LOGIC_OP_AND, D3D12_LOGIC_OP_AND_REVERSE, D3D12_LOGIC_OP_COPY,
        D3D12_LOGIC_OP_AND_INVERTED, D3D12_LOGIC_OP_NOOP, D3D12_LOGIC_OP_XOR, D3D12_LOGIC_OP_OR,
        D3D12_LOGIC_OP_NOR, D3D12_LOGIC_OP_EQUIV, D3D12_LOGIC_OP_INVERT, D3D12_LOGIC_OP_OR_REVERSE,
        D3D12_LOGIC_OP_COPY_INVERTED, D3D12_LOGIC_OP_OR_INVERTED, D3D12_LOGIC_OP_NAND, D3D12_LOGIC_OP_SET};
    return ops[o & 15];
}

// ---- formats

/// 1: an unsigned integer format, 2: a signed integer one, 0: neither. D3D12 blends neither, and its logic operations take the
/// unsigned ones alone
int integer_kind(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32_UINT: case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R10G10B10A2_UINT: case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R8G8_UINT: case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R8_UINT:
        return 1;
    case DXGI_FORMAT_R32G32B32A32_SINT: case DXGI_FORMAT_R32G32B32_SINT: case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32G32_SINT: case DXGI_FORMAT_R8G8B8A8_SINT: case DXGI_FORMAT_R16G16_SINT: case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R8G8_SINT: case DXGI_FORMAT_R16_SINT: case DXGI_FORMAT_R8_SINT:
        return 2;
    default: return 0;
    }
}
// (the depth target's aspects, as vk_draw.cpp's depth_aspect and has_stencil read its format)
bool has_depth(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_D16_UNORM || f == DXGI_FORMAT_D24_UNORM_S8_UINT || f == DXGI_FORMAT_D32_FLOAT ||
           f == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
}
bool has_stencil(DXGI_FORMAT f) { return f == DXGI_FORMAT_D24_UNORM_S8_UINT || f == DXGI_FORMAT_D32_FLOAT_S8X24_UINT; }
/// The bytes an input element of a format vertex_format gives reads
uint32_t element_bytes(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_SNORM: case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R8_SINT: return 1;
    case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_SNORM: case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SINT: case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R8G8_SNORM: case DXGI_FORMAT_R8G8_UINT:
    case DXGI_FORMAT_R8G8_SINT:
        return 2;
    case DXGI_FORMAT_R32G32_FLOAT: case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_SINT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT: case DXGI_FORMAT_R16G16B16A16_SINT:
        return 8;
    case DXGI_FORMAT_R32G32B32_FLOAT: case DXGI_FORMAT_R32G32B32_UINT: case DXGI_FORMAT_R32G32B32_SINT: return 12;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT: return 16;
    default: return 4;   // (R32, R16G16, R8G8B8A8, R10G10B10A2, R11G11B10, B8G8R8A8)
    }
}
/// How the vertex stage reads an attribute (d3d_shader.cpp attribute_type_of, which needs Eden's headers): 0 as float, 1 as
/// unsigned integers, 2 as signed ones. The scaled formats (*_UI2F, *_I2F) read as integers: the shaders convert them; so
/// does RGB10A2SN, read unsigned (d3d_shader.cpp unpack_patch)
int attribute_kind(uint32_t vattr) {
    nvn_va_st a;
    std::memcpy(&a, &vattr, sizeof a);
    switch (a.fmt) {
    case NVN_FORMAT_R8UI: case NVN_FORMAT_RG8UI: case NVN_FORMAT_RGB8UI: case NVN_FORMAT_RGBA8UI:
    case NVN_FORMAT_R16UI: case NVN_FORMAT_RG16UI: case NVN_FORMAT_RGB16UI: case NVN_FORMAT_RGBA16UI:
    case NVN_FORMAT_R32UI: case NVN_FORMAT_RG32UI: case NVN_FORMAT_RGB32UI: case NVN_FORMAT_RGBA32UI:
    case NVN_FORMAT_RGB10A2UI: case NVN_FORMAT_RGB10A2_UI2F: case NVN_FORMAT_RGB10A2SN:
        return 1;
    case NVN_FORMAT_R8I: case NVN_FORMAT_RG8I: case NVN_FORMAT_RGB8I: case NVN_FORMAT_RGBA8I:
    case NVN_FORMAT_R16I: case NVN_FORMAT_RG16I: case NVN_FORMAT_RGB16I: case NVN_FORMAT_RGBA16I:
    case NVN_FORMAT_R32I: case NVN_FORMAT_RG32I: case NVN_FORMAT_RGB32I: case NVN_FORMAT_RGBA32I:
    case NVN_FORMAT_RGB10A2I: case NVN_FORMAT_RGB10A2_I2F:
        return 2;
    default:
        if (a.fmt >= NVN_FORMAT_R8_UI2F && a.fmt <= NVN_FORMAT_RGBA32_I2F) return ((a.fmt - NVN_FORMAT_R8_UI2F) & 1) ? 2 : 1;
        return 0;
    }
}

D3D12_PRIMITIVE_TOPOLOGY_TYPE topology_type(D3D_PRIMITIVE_TOPOLOGY t) {
    switch (t) {
    case D3D_PRIMITIVE_TOPOLOGY_POINTLIST: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    case D3D_PRIMITIVE_TOPOLOGY_LINELIST: case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP: case D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:
    case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    default: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    }
}

D3D12_TEXTURE_ADDRESS_MODE wrap(uint8_t w) {
    switch (w) {
    case NVN_WRAP_MODE_REPEAT: return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    case NVN_WRAP_MODE_MIRRORED_REPEAT: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
    // (mirrored once, then the border: neither API has it. The border, as on Vulkan)
    case NVN_WRAP_MODE_CLAMP_TO_BORDER: case NVN_WRAP_MODE_MIRROR_CLAMP_TO_BORDER: return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    case NVN_WRAP_MODE_MIRROR_CLAMP: case NVN_WRAP_MODE_MIRROR_CLAMP_TO_EDGE: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE;
    default: return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    }
}

float finite_or_0(float x) { return std::isfinite(x) ? x : 0.0f; }   // (D3D12 refuses a NaN where the game's state may hold one)

}  // namespace

// ---- the fixed-function state (build_graphics, dynamic_state)

int depth_bias_bits = 0;
void bias_shared(D3D12_RASTERIZER_DESC& r) {
    if (!depth_bias_bits) return;
    if (r.DepthBias > -(1 << 24) && r.DepthBias < 1 << 24) r.DepthBias = (INT)bias_rounded((float)r.DepthBias, depth_bias_bits);   // (exact as floats)
    r.DepthBiasClamp = bias_rounded(r.DepthBiasClamp, depth_bias_bits);
    r.SlopeScaledDepthBias = bias_rounded(r.SlopeScaledDepthBias, depth_bias_bits);
}

void fixed_state(const State& s, int nvn_prim, int index_type, const DXGI_FORMAT rtv[8], DXGI_FORMAT dsv, int samples,
                 Fixed* out) {
    Fixed f;
    D3D_PRIMITIVE_TOPOLOGY topo = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    const bool drawable = topology_of(nvn_prim, &topo, nullptr);
    if (drawable) f.topology_type = topology_type(topo);   // (patches are not drawn: topology_of)
    const bool polygons = f.topology_type == D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    // Rasterizer discard, and both faces culled (polygons only, in both APIs), have no D3D12 state. The closest is a pipeline
    // that writes nothing: no colour channel, no depth, no stencil. Its fragment stage still runs, so its storage writes and the
    // occlusion counts are not Vulkan's, which rasterizes nothing (the draw may leave such a draw out instead)
    const bool nothing = s.raster_discard || (polygons && s.poly.cull == NVN_FACE_FRONT_AND_BACK);

    // Colour: the blend attachments and the state's channel masks. The draw takes out the channels the fragment stage leaves
    // unwritten, as vk_draw.cpp's target_write_mask does from the program (Maxwell keeps their texels; D3D12, as Vulkan, writes
    // undefined values)
    D3D12_BLEND_DESC& b = f.blend;
    b.AlphaToCoverageEnable = s.ms.a2c != 0 && !nothing;
    b.IndependentBlendEnable = TRUE;
    D3D12_RENDER_TARGET_BLEND_DESC off{};
    off.SrcBlend = off.SrcBlendAlpha = D3D12_BLEND_ONE;
    off.DestBlend = off.DestBlendAlpha = D3D12_BLEND_ZERO;
    off.BlendOp = off.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    off.LogicOp = D3D12_LOGIC_OP_NOOP;
    for (int i = 0; i < 8; i++) {
        D3D12_RENDER_TARGET_BLEND_DESC& t = b.RenderTarget[i];
        t = off;   // (every one valid: D3D12 checks the factors of the targets that are not there too)
        const DXGI_FORMAT format = rtv ? rtv[i] : DXGI_FORMAT_UNKNOWN;
        if (format == DXGI_FORMAT_UNKNOWN || nothing) continue;
        t.RenderTargetWriteMask = (UINT8)((s.chmask.mask >> (4 * i)) & 0xF);   // (r 1 g 2 b 4 a 8 in both)
        if (!((s.color.blend_en >> i) & 1) || integer_kind(format)) continue;   // (an integer format does not blend)
        const nvn_blend_st& n = s.blend[i];
        t.BlendEnable = TRUE;
        t.BlendOp = blend_op(n.eq_rgb), t.BlendOpAlpha = blend_op(n.eq_a);
        // (MIN and MAX take no factors: ONE, so that the ones they ignore make no other pipeline)
        const bool rgb_factors = t.BlendOp != D3D12_BLEND_OP_MIN && t.BlendOp != D3D12_BLEND_OP_MAX;
        const bool a_factors = t.BlendOpAlpha != D3D12_BLEND_OP_MIN && t.BlendOpAlpha != D3D12_BLEND_OP_MAX;
        t.SrcBlend = rgb_factors ? blend_factor(n.src_rgb, false) : D3D12_BLEND_ONE;
        t.DestBlend = rgb_factors ? blend_factor(n.dst_rgb, false) : D3D12_BLEND_ONE;
        t.SrcBlendAlpha = a_factors ? blend_factor(n.src_a, true) : D3D12_BLEND_ONE;
        t.DestBlendAlpha = a_factors ? blend_factor(n.dst_a, true) : D3D12_BLEND_ONE;
    }
    // NVN's logic operation (COPY: none). D3D12 has them on unsigned integer targets alone, with one blend state for every
    // target (IndependentBlendEnable FALSE): where the bound targets allow that, the game's; elsewhere none, as the Vulkan back
    // end draws every one
    if (s.color.logic_op != NVN_LOGIC_OP_COPY && !nothing) {
        int first = -1;
        bool fits = true;
        for (int i = 0; i < 8; i++) {
            const DXGI_FORMAT format = rtv ? rtv[i] : DXGI_FORMAT_UNKNOWN;
            if (format == DXGI_FORMAT_UNKNOWN) continue;
            if (first < 0) first = i;
            fits = fits && integer_kind(format) == 1 &&
                   b.RenderTarget[i].RenderTargetWriteMask == b.RenderTarget[first].RenderTargetWriteMask;
        }
        if (first >= 0 && fits) {
            D3D12_RENDER_TARGET_BLEND_DESC t = b.RenderTarget[first];
            t.LogicOpEnable = TRUE;
            t.LogicOp = logic_op(s.color.logic_op);
            b.IndependentBlendEnable = FALSE;
            for (D3D12_RENDER_TARGET_BLEND_DESC& rt : b.RenderTarget) rt = t;
        }
    }

    // Rasterization
    D3D12_RASTERIZER_DESC& r = f.raster;
    // (D3D12 has no point mode: the edges, which pass through the points, are the closest)
    r.FillMode = s.poly.mode == NVN_POLYGON_MODE_POINT || s.poly.mode == NVN_POLYGON_MODE_LINE ? D3D12_FILL_MODE_WIREFRAME
                                                                                               : D3D12_FILL_MODE_SOLID;
    r.CullMode = s.poly.cull == NVN_FACE_FRONT ? D3D12_CULL_MODE_FRONT
               : s.poly.cull == NVN_FACE_BACK  ? D3D12_CULL_MODE_BACK
                                               : D3D12_CULL_MODE_NONE;   // (both: `nothing` above)
    // NVN's NDC has +y up as D3D's, and the draw's viewport height is positive: the image of the Vulkan back end's flipped
    // viewport, so the front face maps straight across, as there
    r.FrontCounterClockwise = s.poly.front == NVN_FRONT_FACE_CCW;
    // Polygon offset (NOP_POLY_OFFSET: factor, units, clamp), on polygons only, as NVN and Vulkan bias them. D3D12's constant
    // bias is an integer: the game's units rounded (a float one is D3D12_RASTERIZER_DESC1's, through the pipeline stream)
    if (s.poly.offset_en && polygons && !nothing) {
        r.DepthBias = (INT)std::lround(std::clamp(finite_or_0(s.poly_offset[1]), -2.0e9f, 2.0e9f));
        r.DepthBiasClamp = finite_or_0(s.poly_offset[2]);
        r.SlopeScaledDepthBias = finite_or_0(s.poly_offset[0]);
        bias_shared(r);
    }
    r.DepthClipEnable = !s.depth_clamp;   // (unclipped, depth is clamped to the viewport's range: Vulkan's depth clamp)
    r.MultisampleEnable = samples > 1;    // (lines on a multisampled target as quadrilaterals; triangles do not read it)
    r.AntialiasedLineEnable = FALSE;
    r.ForcedSampleCount = 0;
    r.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;

    // Depth and stencil: the target's aspects decide, as dynamic_state's. (dsv alone: NVN's DEPTH24 and STENCIL8 targets are both
    // D24_UNORM_S8_UINT (d3d_texture.cpp), so the draw turns off the aspect its target lacks)
    D3D12_DEPTH_STENCIL_DESC& d = f.depth;
    const D3D12_DEPTH_STENCILOP_DESC keep{D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                                          D3D12_COMPARISON_FUNC_ALWAYS};
    d.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    d.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    d.StencilReadMask = d.StencilWriteMask = 0xFF;
    d.FrontFace = d.BackFace = keep;
    d.DepthEnable = has_depth(dsv) && s.ds.dt && !nothing;
    if (d.DepthEnable) {   // (no test, no write: in both APIs)
        d.DepthFunc = compare_func(s.ds.df);
        d.DepthWriteMask = s.ds.dw ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    }
    d.StencilEnable = has_stencil(dsv) && s.ds.st && !nothing;
    if (d.StencilEnable) {
        // (D3D12 has one read mask and one write mask for both faces: the front face's. Each face its own needs
        // D3D12_DEPTH_STENCIL_DESC2 and the device's IndependentFrontAndBackStencilRefMaskSupported, in
        // D3D12_FEATURE_D3D12_OPTIONS14)
        d.StencilReadMask = (UINT8)(s.stencil_value_mask[0] & 0xFF);
        d.StencilWriteMask = (UINT8)(s.stencil_mask[0] & 0xFF);
        d.FrontFace = {stencil_op(s.ds.fail_f), stencil_op(s.ds.zfail_f), stencil_op(s.ds.zpass_f), compare_func(s.ds.sf_f)};
        d.BackFace = {stencil_op(s.ds.fail_b), stencil_op(s.ds.zfail_b), stencil_op(s.ds.zpass_b), compare_func(s.ds.sf_b)};
    }

    // Primitive restart, by dynamic_state's rule: none for lists of points, lines or triangles. D3D12 cuts at all ones, as Vulkan
    // does: NVN's restart index is read by neither. 8-bit indices are drawn as 16-bit ones (D3D12 has no 8-bit index buffer),
    // their 0xFF made 0xFFFF
    const bool list = topo == D3D_PRIMITIVE_TOPOLOGY_POINTLIST || topo == D3D_PRIMITIVE_TOPOLOGY_LINELIST ||
                      topo == D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    if (s.restart && drawable && !list && index_type >= 0)
        f.strip_cut = index_type == NVN_INDEX_TYPE_UNSIGNED_INT ? D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF
                                                                : D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF;
    *out = f;
}

bool topology_of(int nvn_prim, D3D_PRIMITIVE_TOPOLOGY* topology, int* drawn_as) {
    D3D_PRIMITIVE_TOPOLOGY t = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    int as = nvn_prim;
    switch (nvn_prim) {
    case NVN_DRAW_PRIMITIVE_POINTS: t = D3D_PRIMITIVE_TOPOLOGY_POINTLIST; break;
    case NVN_DRAW_PRIMITIVE_LINES: t = D3D_PRIMITIVE_TOPOLOGY_LINELIST; break;
    case NVN_DRAW_PRIMITIVE_LINE_LOOP: t = D3D_PRIMITIVE_TOPOLOGY_LINESTRIP, as = NVN_DRAW_PRIMITIVE_LINE_STRIP; break;
    case NVN_DRAW_PRIMITIVE_LINE_STRIP: t = D3D_PRIMITIVE_TOPOLOGY_LINESTRIP; break;
    case NVN_DRAW_PRIMITIVE_TRIANGLES: t = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP: t = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP; break;
    // (D3D12's fans need the device's TriangleFanSupported, in D3D12_FEATURE_D3D12_OPTIONS15: triangle lists, whose indices the
    // draw makes, as for quads and polygons)
    case NVN_DRAW_PRIMITIVE_TRIANGLE_FAN: case NVN_DRAW_PRIMITIVE_QUADS: case NVN_DRAW_PRIMITIVE_POLYGON:
        t = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, as = NVN_DRAW_PRIMITIVE_TRIANGLES;
        break;
    // (a quad strip's quads are the triangle strip's pairs of triangles; the draw leaves out an odd last vertex)
    case NVN_DRAW_PRIMITIVE_QUAD_STRIP: t = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, as = NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP; break;
    case NVN_DRAW_PRIMITIVE_LINES_ADJACENCY: t = D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ; break;
    case NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY: t = D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ; break;
    case NVN_DRAW_PRIMITIVE_TRIANGLES_ADJACENCY: t = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ; break;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP_ADJACENCY: t = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ; break;
    default: break;   // (patches: this back end has no tessellation stages)
    }
    if (topology) *topology = t;
    if (drawn_as) *drawn_as = as;
    return t != D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
}

// ---- vertex input (build_graphics's)

DXGI_FORMAT vertex_format(int f, bool* wide) {
    if (wide) *wide = false;
    // (vk_draw.cpp vertex_format's table: each size in NVN's order, unorm or float, snorm, uint, sint)
    static constexpr DXGI_FORMAT r8[] = {DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_SNORM, DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_SINT};
    static constexpr DXGI_FORMAT r16[] = {DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_SNORM,
                                          DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16_SINT};
    static constexpr DXGI_FORMAT r32[] = {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_SINT};
    static constexpr DXGI_FORMAT rg8[] = {DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8_SNORM, DXGI_FORMAT_R8G8_UINT,
                                          DXGI_FORMAT_R8G8_SINT};
    static constexpr DXGI_FORMAT rg16[] = {DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_SNORM,
                                           DXGI_FORMAT_R16G16_UINT, DXGI_FORMAT_R16G16_SINT};
    static constexpr DXGI_FORMAT rg32[] = {DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32_UINT, DXGI_FORMAT_R32G32_SINT};
    // (DXGI has no 8- or 16-bit three-component formats: the four-component ones, their 4th read past the attribute, as the
    // Vulkan back end does where the device lacks them (supported_vertex_format))
    static constexpr DXGI_FORMAT rgb8[] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_SNORM, DXGI_FORMAT_R8G8B8A8_UINT,
                                           DXGI_FORMAT_R8G8B8A8_SINT};
    static constexpr DXGI_FORMAT rgb16[] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_UNORM,
                                            DXGI_FORMAT_R16G16B16A16_SNORM, DXGI_FORMAT_R16G16B16A16_UINT,
                                            DXGI_FORMAT_R16G16B16A16_SINT};
    static constexpr DXGI_FORMAT rgb32[] = {DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32_UINT, DXGI_FORMAT_R32G32B32_SINT};
    static constexpr DXGI_FORMAT rgba8[] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_SNORM, DXGI_FORMAT_R8G8B8A8_UINT,
                                            DXGI_FORMAT_R8G8B8A8_SINT};
    static constexpr DXGI_FORMAT rgba16[] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_UNORM,
                                             DXGI_FORMAT_R16G16B16A16_SNORM, DXGI_FORMAT_R16G16B16A16_UINT,
                                             DXGI_FORMAT_R16G16B16A16_SINT};
    static constexpr DXGI_FORMAT rgba32[] = {DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32A32_UINT,
                                             DXGI_FORMAT_R32G32B32A32_SINT};
    static const struct { int lo, n; const DXGI_FORMAT* f; bool wide; } ranges[] = {
        {NVN_FORMAT_R8, 4, r8, false},       {NVN_FORMAT_R16F, 5, r16, false},     {NVN_FORMAT_R32F, 3, r32, false},
        {NVN_FORMAT_RG8, 4, rg8, false},     {NVN_FORMAT_RG16F, 5, rg16, false},   {NVN_FORMAT_RG32F, 3, rg32, false},
        {NVN_FORMAT_RGB8, 4, rgb8, true},    {NVN_FORMAT_RGB16F, 5, rgb16, true},  {NVN_FORMAT_RGB32F, 3, rgb32, false},
        {NVN_FORMAT_RGBA8, 4, rgba8, false}, {NVN_FORMAT_RGBA16F, 5, rgba16, false}, {NVN_FORMAT_RGBA32F, 3, rgba32, false}};
    for (const auto& r : ranges)
        if (f >= r.lo && f < r.lo + r.n) {
            if (wide) *wide = r.wide;
            return r.f[f - r.lo];
        }
    if (f >= NVN_FORMAT_R8_UI2F && f <= NVN_FORMAT_RGBA32_I2F) {   // (unsigned and signed by turns, in the sizes above)
        static constexpr DXGI_FORMAT us[12] = {
            DXGI_FORMAT_R8_UINT,           DXGI_FORMAT_R16_UINT,          DXGI_FORMAT_R32_UINT,
            DXGI_FORMAT_R8G8_UINT,         DXGI_FORMAT_R16G16_UINT,       DXGI_FORMAT_R32G32_UINT,
            DXGI_FORMAT_R8G8B8A8_UINT,     DXGI_FORMAT_R16G16B16A16_UINT, DXGI_FORMAT_R32G32B32_UINT,
            DXGI_FORMAT_R8G8B8A8_UINT,     DXGI_FORMAT_R16G16B16A16_UINT, DXGI_FORMAT_R32G32B32A32_UINT};
        static constexpr DXGI_FORMAT ss[12] = {
            DXGI_FORMAT_R8_SINT,           DXGI_FORMAT_R16_SINT,          DXGI_FORMAT_R32_SINT,
            DXGI_FORMAT_R8G8_SINT,         DXGI_FORMAT_R16G16_SINT,       DXGI_FORMAT_R32G32_SINT,
            DXGI_FORMAT_R8G8B8A8_SINT,     DXGI_FORMAT_R16G16B16A16_SINT, DXGI_FORMAT_R32G32B32_SINT,
            DXGI_FORMAT_R8G8B8A8_SINT,     DXGI_FORMAT_R16G16B16A16_SINT, DXGI_FORMAT_R32G32B32A32_SINT};
        const int k = (f - NVN_FORMAT_R8_UI2F) / 2;
        if (wide) *wide = k == 6 || k == 7;   // (RGB8, RGB16)
        return (((f - NVN_FORMAT_R8_UI2F) & 1) ? ss : us)[k];
    }
    switch (f) {
    case NVN_FORMAT_RGB10A2: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case NVN_FORMAT_RGB10A2UI: case NVN_FORMAT_RGB10A2_UI2F: return DXGI_FORMAT_R10G10B10A2_UINT;
    // (DXGI has no signed 10:10:10:2 format. The integer ones are read unsigned, their values from 0 up right; the normalized one
    // (RGB10A2SN, a mesh's normals often) is read unsigned too, and the vertex stage decodes it: d3d_shader.cpp unpack_patch)
    case NVN_FORMAT_RGB10A2I: case NVN_FORMAT_RGB10A2_I2F: case NVN_FORMAT_RGB10A2SN: return DXGI_FORMAT_R10G10B10A2_UINT;
    case NVN_FORMAT_R11G11B10F: return DXGI_FORMAT_R11G11B10_FLOAT;
    case NVN_FORMAT_BGRA8: case NVN_FORMAT_BGRX8: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case NVN_FORMAT_RGBX8: return DXGI_FORMAT_R8G8B8A8_UNORM;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

void input_layout(const State& s, uint32_t locations, InputLayout* out) {
    InputLayout l;
    for (uint32_t i = 0; i < 16; i++) {
        if (!((locations >> i) & 1)) continue;
        nvn_va_st a;
        std::memcpy(&a, &s.vattr[i], sizeof a);
        bool wide = false;
        const DXGI_FORMAT f = (int)i < s.nvattr ? vertex_format((int)a.fmt, &wide) : DXGI_FORMAT_UNKNOWN;
        const uint32_t offset = a.offset & 0x3FFF;   // (as the Vulkan back end reads it)
        D3D12_INPUT_ELEMENT_DESC& e = l.e[l.n++];
        e.SemanticName = "TEXCOORD";
        e.SemanticIndex = i;
        // (a D3D12 vertex is at most 2048 bytes (D3D12_REQ_MULTI_ELEMENT_STRUCTURE_SIZE_IN_BYTES), NVN's offsets go to 0x3FFF:
        // an element past it reads the constant, where D3D12 would refuse the pipeline)
        if (f == DXGI_FORMAT_UNKNOWN || a.stream >= 16 || !s.vbuf[a.stream].address ||
            offset + element_bytes(f) > (uint32_t)D3D12_REQ_MULTI_ELEMENT_STRUCTURE_SIZE_IN_BYTES) {
            // (as the stage reads it: d3d_shader.cpp declares each input by attribute_type_of(s.vattr[i]), whatever nvattr says;
            // the zeros past nvattr read as float)
            static constexpr DXGI_FORMAT constant[3] = {DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32A32_UINT,
                                                        DXGI_FORMAT_R32G32B32A32_SINT};
            const int kind = attribute_kind(s.vattr[i]);
            e.Format = constant[kind];
            e.InputSlot = kConstantSlot;
            e.AlignedByteOffset = 16u * (UINT)kind;
            e.InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
            e.InstanceDataStepRate = 0;
            l.constant |= 1u << i;
            continue;
        }
        // (a divisor: one element per that many instances, D3D12's step rate. Vulkan needed VK_EXT_vertex_attribute_divisor for
        // one over 1)
        const uint32_t divisor = s.vstream[a.stream].divisor;
        e.Format = f;
        e.InputSlot = a.stream;
        e.AlignedByteOffset = offset;
        e.InputSlotClass = divisor ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA : D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        e.InstanceDataStepRate = divisor;
        l.streams |= 1u << a.stream;
        if (wide) l.wide |= 1u << i;
    }
    *out = l;
}

// ---- samplers (sampler_make's create info)

void sampler_desc(const nvn_samp_par& p, D3D12_SAMPLER_DESC* out) {
    sampler_desc(p, p.cmp_mode != NVN_COMPARE_MODE_NONE, 0, out);
}

void sampler_desc(const nvn_samp_par& p, bool compare, uint32_t min_aniso, D3D12_SAMPLER_DESC* out) {
    D3D12_SAMPLER_DESC d{};
    D3D12_FILTER_TYPE magf = p.magf == NVN_MAG_FILTER_NEAREST ? D3D12_FILTER_TYPE_POINT : D3D12_FILTER_TYPE_LINEAR;
    D3D12_FILTER_TYPE minf = p.minf == NVN_MIN_FILTER_NEAREST || p.minf == NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST ||
                                     p.minf == NVN_MIN_FILTER_NEAREST_MIPMAP_LINEAR
                                 ? D3D12_FILTER_TYPE_POINT
                                 : D3D12_FILTER_TYPE_LINEAR;
    const D3D12_FILTER_TYPE mipf = p.minf == NVN_MIN_FILTER_NEAREST_MIPMAP_LINEAR || p.minf == NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR
                                       ? D3D12_FILTER_TYPE_LINEAR
                                       : D3D12_FILTER_TYPE_POINT;
    const bool levels = p.minf != NVN_MIN_FILTER_NEAREST && p.minf != NVN_MIN_FILTER_LINEAR;   // (a mipmap filter)
    // Anisotropy: the game's, at least min_aniso for a linear filter with mip levels. D3D12's anisotropic filter is linear in
    // every way, its levels too, so it is taken only where the game's filters are linear (a nearest one stays nearest) and have
    // levels (one level, clamped as below, would be blended with the next); there nearest levels become linear ones (anisotropy
    // with nearest levels needs AnisoFilterWithPointMipSupported, in D3D12_FEATURE_D3D12_OPTIONS19)
    float aniso = p.aniso;
    if (min_aniso && minf == D3D12_FILTER_TYPE_LINEAR && levels) aniso = std::max((float)min_aniso, aniso);
    const bool anisotropic = aniso > 1.0f && minf == D3D12_FILTER_TYPE_LINEAR && magf == D3D12_FILTER_TYPE_LINEAR && levels;
    // Comparison: for a shader that compares, whatever the game's compare mode says (a depth-reference sample through a sampler
    // that does not compare is undefined: the Vulkan back end's amd-fix). The game's function, LEQUAL when it set none
    const bool game_compares = p.cmp_mode != NVN_COMPARE_MODE_NONE;
    d.ComparisonFunc = (game_compares || (p.cmp_func >= 1 && p.cmp_func <= 8)) ? compare_func(p.cmp_func)
                                                                               : D3D12_COMPARISON_FUNC_LESS_EQUAL;
    D3D12_FILTER_REDUCTION_TYPE reduction = D3D12_FILTER_REDUCTION_TYPE_STANDARD;
    if (compare) {
        reduction = D3D12_FILTER_REDUCTION_TYPE_COMPARISON;
        // (a comparison through a nearest filter is one test a pixel, shadow edges in stair steps. Linear, the four nearest
        // texels are tested and blended (percentage-closer filtering), as the Vulkan back end's RX_VK_SHADOW_PCF does by default)
        minf = magf = D3D12_FILTER_TYPE_LINEAR;
    } else if (p.reduction) {   // (min / max filtering)
        reduction = p.reduction == NVN_SAMPLER_REDUCTION_MIN ? D3D12_FILTER_REDUCTION_TYPE_MINIMUM
                                                             : D3D12_FILTER_REDUCTION_TYPE_MAXIMUM;
    }
    d.Filter = anisotropic ? D3D12_ENCODE_ANISOTROPIC_FILTER(reduction) : D3D12_ENCODE_BASIC_FILTER(minf, magf, mipf, reduction);
    d.MaxAnisotropy = anisotropic ? (UINT)(std::clamp(aniso, 1.0f, (float)D3D12_MAX_MAXANISOTROPY) + 0.5f) : 1u;
    d.AddressU = wrap(p.ws), d.AddressV = wrap(p.wt), d.AddressW = wrap(p.wr);
    d.MipLODBias = std::clamp(finite_or_0(p.lod_bias), D3D12_MIP_LOD_BIAS_MIN, D3D12_MIP_LOD_BIAS_MAX);
    d.MinLOD = std::clamp(finite_or_0(p.lod_min), 0.0f, D3D12_FLOAT32_MAX);
    // (no mipmap filter: the base level only, as NVN samples it)
    const float lod_max = std::isnan(p.lod_max) ? 0.0f : std::min(p.lod_max, D3D12_FLOAT32_MAX);
    d.MaxLOD = levels ? std::max(d.MinLOD, lod_max) : d.MinLOD + 0.25f;
    // (any border colour as it is: Vulkan needed VK_EXT_custom_border_color past black and white)
    std::memcpy(d.BorderColor, p.border, sizeof d.BorderColor);
    *out = d;
}

}  // namespace d3d
