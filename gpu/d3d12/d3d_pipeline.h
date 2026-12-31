// (longshot) The Direct3D 12 back end's pipeline state (d3d_pipeline.cpp): the bound NVN state as D3D12's fixed-function
// descriptions, the input layout and the samplers, as gpu/vk/vk_draw.cpp makes them for Vulkan (build_graphics, dynamic_state,
// sampler_make). Pure functions of the state: no device, nothing kept. Where D3D12 cannot do what Vulkan does, the closest it
// can, with the reason beside it.
#pragma once

#include "d3d_internal.h"

namespace d3d {

/// The fixed-function part of a graphics pipeline for the bound state
struct Fixed {
    D3D12_BLEND_DESC blend{};
    D3D12_RASTERIZER_DESC raster{};
    D3D12_DEPTH_STENCIL_DESC depth{};
    UINT sample_mask = 0xFFFFFFFFu;
    D3D12_PRIMITIVE_TOPOLOGY_TYPE topology_type = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    D3D12_INDEX_BUFFER_STRIP_CUT_VALUE strip_cut = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
};
/// (RX_D3D12_BIAS_BITS, roots_ready) The significant bits of a depth bias a pipeline is made with (d3d_depth_bias.h); 0: all
extern int depth_bias_bits;
/// r's depth bias rounded so: what is made ahead and what a draw asks for alike
void bias_shared(D3D12_RASTERIZER_DESC& r);
/// rtv: the colour targets' formats (DXGI_FORMAT_UNKNOWN: none at that index); dsv: the depth target's (UNKNOWN: none);
/// samples: the targets' sample count (1 when not multisampled); nvn_prim: the NVN primitive the pipeline draws (after the
/// draw's conversions below); index_type: the draw's NVN index type (0 u8, 1 u16, 2 u32), -1 when not indexed
void fixed_state(const State& s, int nvn_prim, int index_type, const DXGI_FORMAT rtv[8], DXGI_FORMAT dsv, int samples,
                 Fixed* out);

/// The primitive topology a draw of nvn_prim is made with, and the NVN primitive it is drawn as. Quads, polygons and
/// triangle fans become triangle lists and line loops line strips (the draw makes the indices); a quad strip is drawn as a
/// triangle strip. false: one this back end does not draw (patches; adjacency is fine if D3D12 has it)
bool topology_of(int nvn_prim, D3D_PRIMITIVE_TOPOLOGY* topology, int* drawn_as);

/// A vertex attribute's DXGI format for the input assembler (DXGI_FORMAT_UNKNOWN: none). The *_UI2F / *_I2F formats are read
/// as integers (the shaders convert them, Eden's support_scaled_attributes is off). wide: set when D3D12 has no format of the
/// attribute's size (8- and 16-bit three-component formats) and the four-component one is given in its place
DXGI_FORMAT vertex_format(int nvn_format, bool* wide);

/// The input layout for a vertex stage that reads the attribute locations in `locations` (a bit each). Each element:
/// SemanticName "TEXCOORD", SemanticIndex = the location (Mesa's spirv_to_dxil names vertex inputs so), InputSlot = the
/// attribute's stream, per-instance with the stream's divisor when it has one. An attribute the stage reads that the draw
/// leaves unset (no format, past nvattr, or its stream has no buffer: s.vbuf[stream].address == 0) reads slot kConstantSlot
/// at AlignedByteOffset 0 (float (0,0,0,1): DXGI_FORMAT_R32G32B32A32_FLOAT), 16 (unsigned (0,0,0,1): ..._UINT) or 32
/// (signed (0,0,0,1): ..._SINT), matching the type the shader reads it as (d3d_shader.h attribute_type_of(s.vattr[i]); an
/// unset attribute reads as float); the draw binds a 48-byte buffer there with stride 0
constexpr UINT kConstantSlot = 16;
struct InputLayout {
    D3D12_INPUT_ELEMENT_DESC e[16]{};
    UINT n = 0;
    uint32_t streams = 0;    // the vertex buffer slots the elements read, a bit each (not kConstantSlot)
    uint32_t constant = 0;   // the locations given (0, 0, 0, 1), a bit each
    uint32_t wide = 0;       // the locations read with a wider format (vertex_format's wide), a bit each
};
void input_layout(const State& s, uint32_t locations, InputLayout* out);

/// A sampler for NVN's sampler parameters (comparison, reduction, anisotropy, border colour, LOD clamps and bias)
void sampler_desc(const nvn_samp_par& p, D3D12_SAMPLER_DESC* out);
/// The same for a shader's sampler. compare: the shader samples with a depth reference, and the sampler compares, with the
/// game's function or LEQUAL when it set none (D3D12 takes the comparison from the sampler: the Vulkan back end's sampler_make
/// does the same). min_aniso: at least that many times anisotropic filtering for the linear filters with mip levels (the
/// Vulkan back end's Anisotropic filtering row; 0: the game's own). The one above takes the game's compare mode and anisotropy
void sampler_desc(const nvn_samp_par& p, bool compare, uint32_t min_aniso, D3D12_SAMPLER_DESC* out);

}  // namespace d3d
