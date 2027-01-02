// (longshot) The Direct3D 12 back end's textures (docs/d3d12.md, sections 5 and 8):
//
//  - Render targets: one D3D12 texture for each NVN texture description at an address that clears, draws and presents use, made
//    cleared to 0 as the Vulkan back end's start. The resource is of its format's typeless family and the views name the format:
//    a texture drawn as UNORM and sampled as sRGB is the same texels. Of one sample in a format with typed UAVs it is made with
//    unordered access too: a storage image a shader binds is the render target at its address (texture_uav).
//  - Sampled textures: the render target at the texture's address when there is one of its size and format family (what the GPU
//    drew is the content: gpu/vk/vk_texture.cpp, one image per storage); else a texture of its own, uploaded from guest memory
//    when first sampled and again when the CPU wrote its storage since (d3d_memory.cpp's page generations). Block linear storage
//    is unswizzled on the CPU (suyu's UnswizzleTexture: the Switch 2's GOB), ASTC decoded to RGBA8 on the GPU (the Vulkan back
//    end's decoder: upload_astc) or else on the CPU (suyu's decoder), and 3-component formats widened to 4. A render target
//    the GPU only cleared takes the CPU's writes into it (font caches).
//  - The op stream's texture copies (gpu/vk/vk_xfer.cpp): a buffer's rows into a texture, a texture into another, on the GPU
//    between the resources above; what the GPU wrote is a texture's content from then on.
//  - The CPU's texel copies (ReadTexels, WriteTexels), which read and write the texture's storage in guest memory as the Vulkan
//    back end does (gpu/vk/vk_texture.cpp texture_read_texels).
#include "d3d_internal.h"
#include "d3d_target_habit.h"
#include "d3d_draw.h"
#include "d3d_int_image.h"
#include "d3d_code.h"
#include "d3d_pressure.h"
#include "d3d_ir_waiting.h"
#include "d3d_target_age.h"
#include "d3d_block_target.h"
#include "d3d_depth_far.h"
#include "d3d_light_whole.h"
#include "d3d_stand_in.h"
#include "d3d_drawn_back.h"
#include "d3d_retry.h"
#include "../vk/vk_new.h"   // (NewNothrow)
#include "d3d_recorder.h"
#include "d3d_scaled_copy.h"
#include "d3d_texture_packs.h"
#include "d3d_texture_packs_plan.h"
#include "d3d_texels_back.h"
#include "shaders/scaled_copy_comp_spv.h"

#include <span>

#include "common/common_types.h"
#include "video_core/textures/astc.h"
#include "video_core/textures/decoders.h"
#include "../vk/target_overlap.h"
#include "../vk/texture_budget.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <new>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace d3d {

// ---------------------------------------------------------------- formats

// The DXGI format a render target of an NVN format has; UNKNOWN for formats with none here yet
DXGI_FORMAT dxgi_format(int f, bool* depth, bool* stencil) {
    *depth = *stencil = false;
    switch (f) {
    case NVN_FORMAT_R8: return DXGI_FORMAT_R8_UNORM;
    case NVN_FORMAT_R8SN: return DXGI_FORMAT_R8_SNORM;
    case NVN_FORMAT_R8UI: return DXGI_FORMAT_R8_UINT;
    case NVN_FORMAT_R16F: return DXGI_FORMAT_R16_FLOAT;
    case NVN_FORMAT_R16: return DXGI_FORMAT_R16_UNORM;
    case NVN_FORMAT_R16UI: return DXGI_FORMAT_R16_UINT;
    case NVN_FORMAT_R32F: return DXGI_FORMAT_R32_FLOAT;
    case NVN_FORMAT_R32UI: return DXGI_FORMAT_R32_UINT;
    case NVN_FORMAT_R32I: return DXGI_FORMAT_R32_SINT;
    case NVN_FORMAT_RG8: return DXGI_FORMAT_R8G8_UNORM;
    case NVN_FORMAT_RG16F: return DXGI_FORMAT_R16G16_FLOAT;
    case NVN_FORMAT_RG16: return DXGI_FORMAT_R16G16_UNORM;
    case NVN_FORMAT_RG16UI: return DXGI_FORMAT_R16G16_UINT;
    case NVN_FORMAT_RG32F: return DXGI_FORMAT_R32G32_FLOAT;
    case NVN_FORMAT_RG32UI: return DXGI_FORMAT_R32G32_UINT;
    case NVN_FORMAT_RGBA8: case NVN_FORMAT_RGBX8: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case NVN_FORMAT_RGBA8_SRGB: case NVN_FORMAT_RGBX8_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case NVN_FORMAT_RGBA8UI: return DXGI_FORMAT_R8G8B8A8_UINT;
    case NVN_FORMAT_RGBA16F: case NVN_FORMAT_RGBX16F: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case NVN_FORMAT_RGBA16: return DXGI_FORMAT_R16G16B16A16_UNORM;
    case NVN_FORMAT_RGBA16UI: return DXGI_FORMAT_R16G16B16A16_UINT;
    case NVN_FORMAT_RGBA32F: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case NVN_FORMAT_RGBA32UI: return DXGI_FORMAT_R32G32B32A32_UINT;
    case NVN_FORMAT_RGB10A2: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case NVN_FORMAT_R11G11B10F: return DXGI_FORMAT_R11G11B10_FLOAT;
    case NVN_FORMAT_BGRA8: case NVN_FORMAT_BGRX8: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case NVN_FORMAT_BGRA8_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    case NVN_FORMAT_BGR565: return DXGI_FORMAT_B5G6R5_UNORM;
    case NVN_FORMAT_BGR5A1: return DXGI_FORMAT_B5G5R5A1_UNORM;
    case NVN_FORMAT_DEPTH16: *depth = true; return DXGI_FORMAT_D16_UNORM;
    case NVN_FORMAT_DEPTH24: *depth = true; return DXGI_FORMAT_D24_UNORM_S8_UINT;   // (no D24X8 in DXGI)
    case NVN_FORMAT_DEPTH32F: *depth = true; return DXGI_FORMAT_D32_FLOAT;
    case NVN_FORMAT_DEPTH24_STENCIL8: *depth = *stencil = true; return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case NVN_FORMAT_DEPTH32F_STENCIL8: *depth = *stencil = true; return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    case NVN_FORMAT_STENCIL8: *depth = *stencil = true; return DXGI_FORMAT_D24_UNORM_S8_UINT;   // (no stencil-only format)
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

uint32_t format_bytes(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_R10G10B10A2_UNORM: return 4;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return 8;
    default: return 0;
    }
}

namespace {

/// The typeless format a format's views share (its own when it has none): a resource made in it takes views of any of them
DXGI_FORMAT family(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R8G8B8A8_SNORM: case DXGI_FORMAT_R8G8B8A8_SINT:
        return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT: case DXGI_FORMAT_R16G16B16A16_SNORM: case DXGI_FORMAT_R16G16B16A16_SINT:
        return DXGI_FORMAT_R16G16B16A16_TYPELESS;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: case DXGI_FORMAT_R32G32B32A32_FLOAT: case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
        return DXGI_FORMAT_R32G32B32A32_TYPELESS;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_UINT:
        return DXGI_FORMAT_R10G10B10A2_TYPELESS;
    case DXGI_FORMAT_R8_TYPELESS: case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R8_SNORM:
    case DXGI_FORMAT_R8_SINT:
        return DXGI_FORMAT_R8_TYPELESS;
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R16_SNORM: case DXGI_FORMAT_R16_SINT:
        return DXGI_FORMAT_R16_TYPELESS;
    case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
        return DXGI_FORMAT_R32_TYPELESS;
    case DXGI_FORMAT_R8G8_TYPELESS: case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R8G8_UINT: case DXGI_FORMAT_R8G8_SNORM:
    case DXGI_FORMAT_R8G8_SINT:
        return DXGI_FORMAT_R8G8_TYPELESS;
    case DXGI_FORMAT_R16G16_TYPELESS: case DXGI_FORMAT_R16G16_FLOAT: case DXGI_FORMAT_R16G16_UNORM: case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SNORM: case DXGI_FORMAT_R16G16_SINT:
        return DXGI_FORMAT_R16G16_TYPELESS;
    case DXGI_FORMAT_R32G32_TYPELESS: case DXGI_FORMAT_R32G32_FLOAT: case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_SINT:
        return DXGI_FORMAT_R32G32_TYPELESS;
    case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
        return DXGI_FORMAT_R24G8_TYPELESS;
    case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
    case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
        return DXGI_FORMAT_R32G8X24_TYPELESS;
    case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB: return DXGI_FORMAT_BC1_TYPELESS;
    case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB: return DXGI_FORMAT_BC2_TYPELESS;
    case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB: return DXGI_FORMAT_BC3_TYPELESS;
    case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM: return DXGI_FORMAT_BC4_TYPELESS;
    case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM: return DXGI_FORMAT_BC5_TYPELESS;
    case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16: return DXGI_FORMAT_BC6H_TYPELESS;
    case DXGI_FORMAT_BC7_TYPELESS: case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB: return DXGI_FORMAT_BC7_TYPELESS;
    default: return f;
    }
}

/// How a sampled texture of an NVN format is held (gpu/vk/vk_formats.cpp vk_format, bit for bit): the resource's format (the
/// family), the view's, and what an upload does to the texels
struct SampleFormat {
    DXGI_FORMAT res = DXGI_FORMAT_UNKNOWN, view = DXGI_FORMAT_UNKNOWN;
    uint8_t widen = 0;        // bytes a texel of a 3-component format the upload widens to 4 components (3: to 4, 12: to 16)
    bool astc = false;        // decoded to RGBA8 on upload
    bool swap_rb = false;     // the DXGI format's R and B are the NVN format's B and R: swapped in the view's mapping
    bool alpha_one = false;   // no alpha in the format: A reads 1 (the X formats; the Vulkan back end's view swizzle)
    bool depth = false;       // (no upload: what the GPU draws is its content)
};

SampleFormat sample_format(int f) {
    SampleFormat s;
    const auto as = [&s](DXGI_FORMAT view) {
        s.view = view, s.res = family(view);
        return s;
    };
    if (f >= 0x79 && f <= 0x94) {   // (ASTC: the 14 block sizes, then their sRGB twins)
        s.astc = true;
        return as(f >= 0x87 ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM);
    }
    switch (f) {
    case NVN_FORMAT_R8: return as(DXGI_FORMAT_R8_UNORM);
    case NVN_FORMAT_R8SN: return as(DXGI_FORMAT_R8_SNORM);
    case NVN_FORMAT_R8UI: return as(DXGI_FORMAT_R8_UINT);
    case NVN_FORMAT_R8I: return as(DXGI_FORMAT_R8_SINT);
    case NVN_FORMAT_R16F: return as(DXGI_FORMAT_R16_FLOAT);
    case NVN_FORMAT_R16: return as(DXGI_FORMAT_R16_UNORM);
    case NVN_FORMAT_R16SN: return as(DXGI_FORMAT_R16_SNORM);
    case NVN_FORMAT_R16UI: return as(DXGI_FORMAT_R16_UINT);
    case NVN_FORMAT_R16I: return as(DXGI_FORMAT_R16_SINT);
    case NVN_FORMAT_R32F: return as(DXGI_FORMAT_R32_FLOAT);
    case NVN_FORMAT_R32UI: return as(DXGI_FORMAT_R32_UINT);
    case NVN_FORMAT_R32I: return as(DXGI_FORMAT_R32_SINT);
    case NVN_FORMAT_RG8: return as(DXGI_FORMAT_R8G8_UNORM);
    case NVN_FORMAT_RG8SN: return as(DXGI_FORMAT_R8G8_SNORM);
    case NVN_FORMAT_RG8UI: return as(DXGI_FORMAT_R8G8_UINT);
    case NVN_FORMAT_RG8I: return as(DXGI_FORMAT_R8G8_SINT);
    case NVN_FORMAT_RG16F: return as(DXGI_FORMAT_R16G16_FLOAT);
    case NVN_FORMAT_RG16: return as(DXGI_FORMAT_R16G16_UNORM);
    case NVN_FORMAT_RG16SN: return as(DXGI_FORMAT_R16G16_SNORM);
    case NVN_FORMAT_RG16UI: return as(DXGI_FORMAT_R16G16_UINT);
    case NVN_FORMAT_RG16I: return as(DXGI_FORMAT_R16G16_SINT);
    case NVN_FORMAT_RG32F: return as(DXGI_FORMAT_R32G32_FLOAT);
    case NVN_FORMAT_RG32UI: return as(DXGI_FORMAT_R32G32_UINT);
    case NVN_FORMAT_RG32I: return as(DXGI_FORMAT_R32G32_SINT);
    case NVN_FORMAT_RGB32F: s.widen = 12, s.alpha_one = true; return as(DXGI_FORMAT_R32G32B32A32_FLOAT);
    case NVN_FORMAT_RGB8: s.widen = 3, s.alpha_one = true; return as(DXGI_FORMAT_R8G8B8A8_UNORM);
    case NVN_FORMAT_RGB8SN: s.widen = 3, s.alpha_one = true; return as(DXGI_FORMAT_R8G8B8A8_SNORM);
    case NVN_FORMAT_RGB8UI: s.widen = 3, s.alpha_one = true; return as(DXGI_FORMAT_R8G8B8A8_UINT);
    case NVN_FORMAT_RGB8I: s.widen = 3, s.alpha_one = true; return as(DXGI_FORMAT_R8G8B8A8_SINT);
    case NVN_FORMAT_RGBX8: s.alpha_one = true; return as(DXGI_FORMAT_R8G8B8A8_UNORM);
    case NVN_FORMAT_RGBX8SN: s.alpha_one = true; return as(DXGI_FORMAT_R8G8B8A8_SNORM);
    case NVN_FORMAT_RGBX8UI: s.alpha_one = true; return as(DXGI_FORMAT_R8G8B8A8_UINT);
    case NVN_FORMAT_RGBX8I: s.alpha_one = true; return as(DXGI_FORMAT_R8G8B8A8_SINT);
    case NVN_FORMAT_RGBX8_SRGB: s.alpha_one = true; return as(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    case NVN_FORMAT_RGBA8: return as(DXGI_FORMAT_R8G8B8A8_UNORM);
    case NVN_FORMAT_RGBA8SN: return as(DXGI_FORMAT_R8G8B8A8_SNORM);
    case NVN_FORMAT_RGBA8UI: return as(DXGI_FORMAT_R8G8B8A8_UINT);
    case NVN_FORMAT_RGBA8I: return as(DXGI_FORMAT_R8G8B8A8_SINT);
    case NVN_FORMAT_RGBA8_SRGB: return as(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    case NVN_FORMAT_RGBX16F: s.alpha_one = true; return as(DXGI_FORMAT_R16G16B16A16_FLOAT);
    case NVN_FORMAT_RGBX16: s.alpha_one = true; return as(DXGI_FORMAT_R16G16B16A16_UNORM);
    case NVN_FORMAT_RGBX16SN: s.alpha_one = true; return as(DXGI_FORMAT_R16G16B16A16_SNORM);
    case NVN_FORMAT_RGBX16UI: s.alpha_one = true; return as(DXGI_FORMAT_R16G16B16A16_UINT);
    case NVN_FORMAT_RGBX16I: s.alpha_one = true; return as(DXGI_FORMAT_R16G16B16A16_SINT);
    case NVN_FORMAT_RGBA16F: return as(DXGI_FORMAT_R16G16B16A16_FLOAT);
    case NVN_FORMAT_RGBA16: return as(DXGI_FORMAT_R16G16B16A16_UNORM);
    case NVN_FORMAT_RGBA16SN: return as(DXGI_FORMAT_R16G16B16A16_SNORM);
    case NVN_FORMAT_RGBA16UI: return as(DXGI_FORMAT_R16G16B16A16_UINT);
    case NVN_FORMAT_RGBA16I: return as(DXGI_FORMAT_R16G16B16A16_SINT);
    case NVN_FORMAT_RGBX32F: s.alpha_one = true; return as(DXGI_FORMAT_R32G32B32A32_FLOAT);
    case NVN_FORMAT_RGBX32UI: s.alpha_one = true; return as(DXGI_FORMAT_R32G32B32A32_UINT);
    case NVN_FORMAT_RGBX32I: s.alpha_one = true; return as(DXGI_FORMAT_R32G32B32A32_SINT);
    case NVN_FORMAT_RGBA32F: return as(DXGI_FORMAT_R32G32B32A32_FLOAT);
    case NVN_FORMAT_RGBA32UI: return as(DXGI_FORMAT_R32G32B32A32_UINT);
    case NVN_FORMAT_RGBA32I: return as(DXGI_FORMAT_R32G32B32A32_SINT);
    case NVN_FORMAT_RGB10A2: return as(DXGI_FORMAT_R10G10B10A2_UNORM);       // (A2B10G10R10_PACK32: the same bits)
    case NVN_FORMAT_RGB10A2UI: return as(DXGI_FORMAT_R10G10B10A2_UINT);
    case NVN_FORMAT_R11G11B10F: return as(DXGI_FORMAT_R11G11B10_FLOAT);      // (B10G11R11_UFLOAT_PACK32)
    case NVN_FORMAT_RGB9E5F: return as(DXGI_FORMAT_R9G9B9E5_SHAREDEXP);      // (E5B9G9R9_UFLOAT_PACK32)
    case NVN_FORMAT_RGBA4: s.swap_rb = true; return as(DXGI_FORMAT_B4G4R4A4_UNORM);   // (A4B4G4R4_PACK16: R in bits 0-3)
    // (the 5-5-5 formats: DXGI's B5G5R5A1 holds B in bits 0-4, BGR5A1's and BGR5's; RGB5A1 and RGB5 have R there, so their
    // views swap R and B, as the Vulkan back end's do. The X5 ones read alpha as one. A1BGR5, alpha in bit 0: no DXGI format)
    case NVN_FORMAT_RGB5A1: s.swap_rb = true; return as(DXGI_FORMAT_B5G5R5A1_UNORM);   // (A1R5G5B5_PACK16 swapped)
    case NVN_FORMAT_RGB5: s.swap_rb = true, s.alpha_one = true; return as(DXGI_FORMAT_B5G5R5A1_UNORM);
    case NVN_FORMAT_RGB565: s.swap_rb = true; return as(DXGI_FORMAT_B5G6R5_UNORM);    // (B5G6R5_PACK16: R in bits 0-4)
    case NVN_FORMAT_BGR565: return as(DXGI_FORMAT_B5G6R5_UNORM);             // (R5G6B5_PACK16: the same bits)
    case NVN_FORMAT_BGR5A1: return as(DXGI_FORMAT_B5G5R5A1_UNORM);           // (as its render targets, dxgi_format)
    case NVN_FORMAT_BGR5: s.alpha_one = true; return as(DXGI_FORMAT_B5G5R5A1_UNORM);
    case NVN_FORMAT_BGRX8: s.alpha_one = true; return as(DXGI_FORMAT_B8G8R8A8_UNORM);
    case NVN_FORMAT_BGRX8_SRGB: s.alpha_one = true; return as(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    case NVN_FORMAT_BGRA8: return as(DXGI_FORMAT_B8G8R8A8_UNORM);
    case NVN_FORMAT_BGRA8_SRGB: return as(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    case NVN_FORMAT_RGB_DXT1: s.alpha_one = true; return as(DXGI_FORMAT_BC1_UNORM);
    case NVN_FORMAT_RGB_DXT1_SRGB: s.alpha_one = true; return as(DXGI_FORMAT_BC1_UNORM_SRGB);
    case NVN_FORMAT_RGBA_DXT1: return as(DXGI_FORMAT_BC1_UNORM);
    case NVN_FORMAT_RGBA_DXT1_SRGB: return as(DXGI_FORMAT_BC1_UNORM_SRGB);
    case NVN_FORMAT_RGBA_DXT3: return as(DXGI_FORMAT_BC2_UNORM);
    case NVN_FORMAT_RGBA_DXT3_SRGB: return as(DXGI_FORMAT_BC2_UNORM_SRGB);
    case NVN_FORMAT_RGBA_DXT5: return as(DXGI_FORMAT_BC3_UNORM);
    case NVN_FORMAT_RGBA_DXT5_SRGB: return as(DXGI_FORMAT_BC3_UNORM_SRGB);
    case NVN_FORMAT_RGTC1_UNORM: return as(DXGI_FORMAT_BC4_UNORM);
    case NVN_FORMAT_RGTC1_SNORM: return as(DXGI_FORMAT_BC4_SNORM);
    case NVN_FORMAT_RGTC2_UNORM: return as(DXGI_FORMAT_BC5_UNORM);
    case NVN_FORMAT_RGTC2_SNORM: return as(DXGI_FORMAT_BC5_SNORM);
    case NVN_FORMAT_BPTC_UNORM: return as(DXGI_FORMAT_BC7_UNORM);
    case NVN_FORMAT_BPTC_UNORM_SRGB: return as(DXGI_FORMAT_BC7_UNORM_SRGB);
    case NVN_FORMAT_BPTC_SFLOAT: return as(DXGI_FORMAT_BC6H_SF16);
    case NVN_FORMAT_BPTC_UFLOAT: return as(DXGI_FORMAT_BC6H_UF16);
    case NVN_FORMAT_DEPTH16: s.depth = true; return as(DXGI_FORMAT_R16_UNORM);
    case NVN_FORMAT_DEPTH32F: s.depth = true; return as(DXGI_FORMAT_R32_FLOAT);
    case NVN_FORMAT_DEPTH24: case NVN_FORMAT_DEPTH24_STENCIL8: s.depth = true; return as(DXGI_FORMAT_R24_UNORM_X8_TYPELESS);
    case NVN_FORMAT_DEPTH32F_STENCIL8: s.depth = true; return as(DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS);
    default: return s;   // (the stencil-only format, the ones the Vulkan back end leaves out too)
    }
}

/// The view's component mapping: the texture's swizzle, or the view's (gpu/vk/vk_texture.cpp texture_view)
UINT mapping(const nvn_texdesc& d, const nvn_view* v, const SampleFormat& f) {
    unsigned sw[4] = {d.swizzle_r, d.swizzle_g, d.swizzle_b, d.swizzle_a};
    if (v && v->set_swizzle)
        for (int i = 0; i < 4; i++) sw[i] = v->swz[i];
    const auto component = [&f](unsigned s) -> UINT {
        switch (s) {
        case NVN_TEXTURE_SWIZZLE_ZERO: return D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0;
        case NVN_TEXTURE_SWIZZLE_ONE: return D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1;
        case NVN_TEXTURE_SWIZZLE_R: return f.swap_rb ? D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_2
                                                     : D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0;
        case NVN_TEXTURE_SWIZZLE_G: return D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_1;
        case NVN_TEXTURE_SWIZZLE_B: return f.swap_rb ? D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0
                                                     : D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_2;
        case NVN_TEXTURE_SWIZZLE_A: return f.alpha_one ? D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1
                                                       : D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_3;
        default: return D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0;
        }
    };
    return D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(component(sw[0]), component(sw[1]), component(sw[2]), component(sw[3]));
}

constexpr D3D12_RESOURCE_STATES kSampled =
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

void transition(ID3D12Resource* res, D3D12_RESOURCE_STATES& state, D3D12_RESOURCE_STATES to) {
    if (!res || state == to) return;
    ID3D12GraphicsCommandList* c = cmd();
    if (!c) return;
    count_barriers(kBarrierTexture, 1);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = state;
    b.Transition.StateAfter = to;
    c->ResourceBarrier(1, &b);
    state = to;
}

/// The format a storage image of a view format is written in: an sRGB one's UNORM twin (no UAV takes sRGB; the NVN driver's stores
/// do not encode either), UNKNOWN for the formats no UAV takes
DXGI_FORMAT uav_format(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_D24_UNORM_S8_UINT: case DXGI_FORMAT_D32_FLOAT: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        return DXGI_FORMAT_UNKNOWN;
    default:
        switch (family(f)) {
        case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC4_TYPELESS:
        case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC7_TYPELESS:
            return DXGI_FORMAT_UNKNOWN;
        default: return f;
        }
    }
}

/// Whether a render target of that family is made castable to R32_UINT (and an R11G11B10F one to R9G9B9E5_SHAREDEXP too) when it
/// takes storage and the device casts: target_for
bool castable_family(DXGI_FORMAT fam) {
    return fam == DXGI_FORMAT_R11G11B10_FLOAT || fam == DXGI_FORMAT_R8G8B8A8_TYPELESS;
}

/// The unsigned integer format of a family (what an integer shader's image of a UNORM or float texture is viewed as)
DXGI_FORMAT integer_of(DXGI_FORMAT fam) {
    switch (fam) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UINT;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_UINT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_UINT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UINT;
    case DXGI_FORMAT_R8_TYPELESS: return DXGI_FORMAT_R8_UINT;
    case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_UINT;
    case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_UINT;
    case DXGI_FORMAT_R8G8_TYPELESS: return DXGI_FORMAT_R8G8_UINT;
    case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_UINT;
    case DXGI_FORMAT_R32G32_TYPELESS: return DXGI_FORMAT_R32G32_UINT;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}
bool is_integer(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R8G8B8A8_SINT: case DXGI_FORMAT_R16G16B16A16_UINT: case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT: case DXGI_FORMAT_R10G10B10A2_UINT: case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SINT: case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R16_SINT: case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R8G8_UINT: case DXGI_FORMAT_R8G8_SINT: case DXGI_FORMAT_R16G16_UINT: case DXGI_FORMAT_R16G16_SINT:
    case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_SINT:
        return true;
    default: return false;
    }
}

/// The formats a device with TypedUAVLoadAdditionalFormats loads from a typed UAV, all of them by Direct3D's word (R32_FLOAT, _UINT
/// and _SINT on every device)
bool loads_with_the_cap(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT: case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_UINT: case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R8G8B8A8_SINT:
    case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R8_SINT:
        return true;
    default: return false;
    }
}

/// What a format's UAVs do on this device: 1 a typed UAV, 2 its stores, 4 its loads (CheckFeatureSupport, asked once a format)
enum : uint32_t { kUavView = 1, kUavStore = 2, kUavLoad = 4 };
uint32_t uav_support(DXGI_FORMAT f) {
    static std::unordered_map<int, uint32_t> known;
    if (f == DXGI_FORMAT_UNKNOWN) return 0;
    if (const auto it = known.find((int)f); it != known.end()) return it->second;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT fs{f, D3D12_FORMAT_SUPPORT1_NONE, D3D12_FORMAT_SUPPORT2_NONE};
    uint32_t r = 0;
    const HRESULT hr = dev.dev->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &fs, sizeof fs);
    // (a removed device answers no question: said as what it is, here, where it is first met. As "no typed UAV of that format" it
    // led the reports of issues 21, 26 and 27 away from the hang)
    if (FAILED(dev.dev->GetDeviceRemovedReason())) {
        device_ok(FAILED(hr) ? hr : DXGI_ERROR_DEVICE_REMOVED, "CheckFeatureSupport");
        return 0;
    }
    if (SUCCEEDED(hr)) {
        if (fs.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) r |= kUavView;
        if (fs.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) r |= kUavStore;
        if (fs.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) r |= kUavLoad;
        // (a Series S has the cap, and its R16G16B16A16_FLOAT images were not bound all the same, issue 30)
        if ((r & kUavView) && dev.caps.typed_loads && loads_with_the_cap(f)) r |= kUavLoad;
        // (and a driver with the cap that denies one the cap promises says nothing of the others either: a Series S's names no load
        // but the 32-bit formats', and its R16G16_FLOAT images, a pair of 256 x 256 the game reads and stores each frame, were left
        // out, stores and all. The view is the one its stores take)
        if ((r & kUavStore) && !(r & kUavLoad) && dev.caps.typed_loads) {
            D3D12_FEATURE_DATA_FORMAT_SUPPORT p{DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_FORMAT_SUPPORT1_NONE, D3D12_FORMAT_SUPPORT2_NONE};
            if (SUCCEEDED(dev.dev->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &p, sizeof p)) &&
                (p.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) && !(p.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD))
                r |= kUavLoad;
        }
    }
    if (r != (kUavView | kUavStore | kUavLoad)) {
        static int told;
        if (told++ < 24)
            logf("d3d12: DXGI format %d as a storage image: typed UAV %d, stores %d, loads %d (the driver said %#lx: %#x, %#x)", (int)f,
                 !!(r & kUavView), !!(r & kUavStore), !!(r & kUavLoad), (unsigned long)hr, (unsigned)fs.Support1, (unsigned)fs.Support2);
    }
    return known[(int)f] = r;
}

// ---------------------------------------------------------------- render targets

std::unordered_map<uint64_t, std::vector<std::unique_ptr<Target>>> targets;   // (by storage address)
size_t n_targets;
uint64_t use_count;
uint64_t target_bytes = 0;   // (replay_mu) the targets' VRAM
uint64_t targets_now = 0;    // (replay_mu) the presents counted (textures_frame): a target's age
uint64_t found_gen = 1;      // (replay_mu) a render target made or let go, or a texture let go: what texture_srv found goes (TexFound)

// doc: docs/d3d12.md#88-a-render-targets-levels
/// (target_for) The texture a render target was made for, asked again: its description, its levels too (0 counted as 1), as the
/// Vulkan back end keys its images (gpu/vk/vk_texture.cpp). The game draws its depth of field's chain of 3 levels where a texture of
/// its shape but 1 or 2 levels was drawn: taken for that one's target, its last levels were left out (target_view)
bool same(const nvn_texdesc& a, const nvn_texdesc& b) {
    return a.target == b.target && a.format == b.format && a.width == b.width && a.height == b.height && a.depth == b.depth &&
           std::max(a.samples, 1) == std::max(b.samples, 1) && std::max(1u, a.levels) == std::max(1u, b.levels);
}

/// The render target that holds a sampled texture's texels: at its address, of its size, samples and format family (and 3D when
/// it is), the newest of its levels; of none of its levels, the newest of the others
Target* target_sampled(const nvn_tex* t, DXGI_FORMAT fam) {
    const auto it = targets.find(t->gpu);
    if (it == targets.end()) return nullptr;
    const bool volume = t->d.target == NVN_TEXTURE_TARGET_3D;
    const uint32_t levels = std::max(1u, t->d.levels);
    Target* best = nullptr;
    bool best_levels = false;   // (best is of its levels)
    for (auto& x : it->second) {
        if (x->d.width != t->d.width || x->d.height != t->d.height || std::max(x->d.samples, 1) != std::max(t->d.samples, 1) ||
            family(x->format) != fam || (x->d.target == NVN_TEXTURE_TARGET_3D) != volume)
            continue;
        const bool its_levels = std::max(1u, x->d.levels) == levels;
        if (!best || (its_levels && !best_levels) || (its_levels == best_levels && x->used > best->used))
            best = x.get(), best_levels = its_levels;
    }
    if (best) best->used_present = targets_now;
    return best;
}

bool array_target(int target) {   // (a cube map's target is a 2D array of its faces, which its views draw into one at a time)
    return target == NVN_TEXTURE_TARGET_2D_ARRAY || target == NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY ||
           target == NVN_TEXTURE_TARGET_CUBEMAP || target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY;
}
uint32_t target_layers(const nvn_texdesc& d) {   // (the resource's: an array's layers, at most D3D12's 2048)
    return array_target(d.target) ? std::max(1u, std::min(d.depth, 2048u)) : 1;
}
/// What a view of a target picks from: an array's layers, or a 3D target's slices (a 3D image the compute passes store to: the
/// froxel volumes the lighting passes fill)
uint32_t target_slices(const nvn_texdesc& d) {
    return d.target == NVN_TEXTURE_TARGET_3D ? std::max(1u, d.depth) : target_layers(d);
}
/// A resource's layers as an upload or a view counts them: a 3D resource's slices are its one subresource's depth
uint32_t res_layers(const D3D12_RESOURCE_DESC& rd) {
    return rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : std::max<uint32_t>(1, rd.DepthOrArraySize);
}

}  // namespace

Target* target_held(const nvn_tex* t) {
    if (!t || !t->gpu) return nullptr;
    bool depth, stencil;
    if (t->d.format != NVN_FORMAT_RGB9E5F) return target_sampled(t, family(dxgi_format(t->d.format, &depth, &stencil)));
    nvn_tex kept = *t;   // (what a shader stored as RGB9E5: texture_uav)
    kept.d.format = NVN_FORMAT_R11G11B10F;
    return target_sampled(&kept, family(DXGI_FORMAT_R11G11B10_FLOAT));
}

// RX_D3D12_DUMP_TARGETS=<folder>: the render targets and storage images the draw log's frame used (drawn into, cleared,
// sampled, stored to or copied), each one's first level as the frame left it, written to the folder as DDS files
// (<present>_<address>_<width>x<height>x<layers>_<DXGI format>.dds) once the GPU is done: what each pass made, to look at
// offline. Multisampled ones and those over 64 MB are left out, and 1 GB in all
namespace {
std::unordered_set<const Target*> dump_set;   // (replay_mu) the frame's targets
const char* dump_dir() {
    static const char* dir = [] {
        const char* e = getenv("RX_D3D12_DUMP_TARGETS");
        return e && *e ? e : nullptr;
    }();
    return dir;
}
void dump_note(const Target* t) {
    if (dump_dir() && draw_log_on()) dump_set.insert(t);
}
}  // namespace

// doc: docs/d3d12.md#84-dead-render-targets
// The resources of the dead render targets, kept for the next target asked of the same description and format
// (RX_D3D12_TARGET_POOL_MB, 256: the most kept; 0: none, each let go with its target and each new target's made). The game makes a
// frame's targets one after another in a scratch heap whose offsets shift from frame to frame, so each is a new target here and
// as many of the frame before go (targets_dead): at the save about 9 a frame, each a committed resource made on the replay's
// thread, through the kernel, and let go a few presents later. One taken from here is cleared to 0 as a new one is. Kept
// kPoolPresents presents at most, the oldest let go first past the most
namespace {
D3D12_RESOURCE_ALLOCATION_INFO allocation_of(const D3D12_RESOURCE_DESC& rd);   // (with the sampled textures')
void pool_gone(uint64_t bytes);          // (its memory is not in use any more: memory_room)
constexpr uint64_t kPoolPresents = 60;   // (as replaced_unused on a PC: a shape a few presents apart is taken again)
struct Pooled {
    D3D12_RESOURCE_DESC asked{};
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    Ref<ID3D12Resource> res;
    std::vector<D3D12_RESOURCE_STATES> level_states;   // (as its target left them)
    uint64_t bytes = 0, pooled_at = 0;                  // (pooled_at: the presents counted when it came here)
    bool castable = false, uav = false;
};
std::vector<std::unique_ptr<Pooled>> pool;   // (replay_mu) the oldest first
// (replay_mu) dead targets' integer images, for the next target of their size and format: the oldest first, kIntsKept at most
std::vector<std::unique_ptr<IntImage, IntImageGone>> ints_pool;
constexpr size_t kIntsKept = 8;
uint64_t ints_bytes = 0;                     // (replay_mu) all of them, the targets' too
uint64_t pool_bytes = 0;                     // (replay_mu)
int64_t st_pool_taken = 0;                   // (replay_mu) targets made of a pooled resource
int64_t st_target_new = 0;                   // (replay_mu) targets made of a new one, and how many of each width, height and NVN format
std::map<std::tuple<uint32_t, uint32_t, int>, uint32_t> new_shapes;

bool same_ask(const D3D12_RESOURCE_DESC& a, const D3D12_RESOURCE_DESC& b) {
    return a.Dimension == b.Dimension && a.Alignment == b.Alignment && a.Width == b.Width && a.Height == b.Height &&
           a.DepthOrArraySize == b.DepthOrArraySize && a.MipLevels == b.MipLevels && a.Format == b.Format &&
           a.SampleDesc.Count == b.SampleDesc.Count && a.SampleDesc.Quality == b.SampleDesc.Quality && a.Layout == b.Layout &&
           a.Flags == b.Flags;
}

/// (any thread) RX_D3D12_TARGET_POOL_MB in bytes: read at each put and take, so HOS_AB may flip it
uint64_t pool_most() {
    static const int mb = env_int("RX_D3D12_TARGET_POOL_MB", 256);
    const bool ab = host && host->ab_value;
    return (uint64_t)std::max(0, ab ? host->ab_value("RX_D3D12_TARGET_POOL_MB", mb) : mb) << 20;
}

/// (replay_mu) the pooled resources past most, or kept so many presents, let go: the oldest first
void pool_trim(uint64_t most, uint64_t presents = kPoolPresents) {
    size_t n = 0;
    uint64_t gone = 0;
    while (n < pool.size() && (pool_bytes > most || pool[n]->pooled_at + presents <= targets_now))
        gone += pool[n]->bytes, pool_bytes -= std::min(pool_bytes, pool[n]->bytes), n++;
    pool.erase(pool.begin(), pool.begin() + (ptrdiff_t)n);
    if (gone) pool_gone(gone);
    n = 0;
    while (n < ints_pool.size() && (!most || ints_pool.size() - n > kIntsKept || ints_pool[n]->kept_at + kPoolPresents <= targets_now)) n++;
    ints_pool.erase(ints_pool.begin(), ints_pool.begin() + (ptrdiff_t)n);
}

/// (replay_mu) The integer image beside a target of one layer (its first level): the pool's, else a new one. false: none
bool ints_for(Target* t) {
    if (t->ints) return true;
    const D3D12_RESOURCE_DESC rd = desc_of(t->res.get());
    for (size_t i = ints_pool.size(); i-- > 0;) {
        IntImage& x = *ints_pool[i];
        if (x.w != rd.Width || x.h != rd.Height || x.format != rd.Format) continue;
        t->ints = std::move(ints_pool[i]);
        ints_pool.erase(ints_pool.begin() + (ptrdiff_t)i);
        return true;
    }
    if (!memory_room(int_image_bytes((uint32_t)rd.Width, rd.Height, rd.Format), "a target's integer image", true)) return false;
    std::unique_ptr<IntImage, IntImageGone> x(new IntImage);
    const HRESULT hr = int_image_make(dev.dev.get(), (uint32_t)rd.Width, rd.Height, rd.Format, *x);
    ints_bytes += x->bytes;
    if (!device_ok(hr, "CreateCommittedResource (a target's integer image)")) return false;
    static int told;
    if (told++ < 4)
        logf("d3d12: 32-bit integers a shader stores into a render target (NVN format %#x, %ux%u) go through an image beside it: this "
             "device casts no formats", t->d.format, t->d.width, t->d.height);
    t->ints = std::move(x);
    return true;
}

/// (replay_mu) What the last op stored as integers, into the target itself (ints_new)
void ints_settle(Target* t) {
    t->ints_new = false;   // (first: target_level_state looks at it)
    target_level_state(t, 0, 1, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList* c = cmd();
    if (!c) return;
    int_image_give(c, *t->ints, t->res.get(), t->e5);
    list_copied();
}

/// (replay_mu, target_free: the GPU is past its last use) a dead target's resource kept for the next target asked of its
/// description and format; left with the target (let go with it) when the pool is off
void pool_put(Target& y) {
    const uint64_t most = pressure_pool_keep(memory_level(), pool_most());
    if (!y.res || dev.lost || y.bytes > most) {
        if (y.res) y.res.reset(), pool_gone(y.bytes);   // (now, not with the target a few lines on: its memory counts as gone from here)
        return pool_trim(most);
    }
    auto p = std::make_unique<Pooled>();
    p->asked = y.asked, p->format = y.format;
    p->res.p = y.res.p, y.res.p = nullptr;   // (the reference moves: Ref is not copied)
    p->level_states = std::move(y.level_states);
    p->bytes = y.bytes, p->pooled_at = targets_now, p->castable = y.castable, p->uav = y.uav;
    pool_bytes += p->bytes;
    pool.push_back(std::move(p));
    pool_trim(most);
}

/// (replay_mu) The newest pooled resource asked of that description and format, into x (its resource, its levels' states, its
/// bytes, whether it is castable and a storage image): false when none is
bool pool_take(const D3D12_RESOURCE_DESC& asked, DXGI_FORMAT format, Target& x) {
    if (pool.empty()) return false;
    if (!pool_most()) return pool_trim(0), false;
    for (size_t i = pool.size(); i-- > 0;) {
        Pooled& p = *pool[i];
        if (p.format != format || !same_ask(p.asked, asked)) continue;
        x.res.reset();
        x.res.p = p.res.p, p.res.p = nullptr;
        x.level_states = std::move(p.level_states);
        x.bytes = p.bytes, x.castable = p.castable, x.uav = p.uav;
        pool_bytes -= std::min(pool_bytes, p.bytes);
        pool.erase(pool.begin() + (ptrdiff_t)i);
        st_pool_taken++;
        return true;
    }
    return false;
}
}  // namespace

void IntImageGone::operator()(IntImage* x) const {
    ints_bytes -= std::min(ints_bytes, x->bytes);
    delete x;
}

uint64_t ops_done = 0;

size_t target_count() { return n_targets; }

void view_levels(uint32_t levels, const nvn_view* v, uint32_t* first, uint32_t* count) {
    levels = std::max(1u, levels);
    *first = std::min<uint32_t>(v && v->set_levels ? v->base_level : 0, levels - 1);
    *count = std::clamp<uint32_t>(v && v->set_levels && v->nlevels ? v->nlevels : levels - *first, 1, levels - *first);
}

void target_level_state(Target* t, uint32_t first, uint32_t count, D3D12_RESOURCE_STATES to) {
    if (!t || !t->res || t->level_states.empty()) return;
    dump_note(t);   // (RX_D3D12_DUMP_TARGETS)
    if (t->ints_new && t->ints_op != ops_done) ints_settle(t);
    std::vector<D3D12_RESOURCE_STATES>& st = t->level_states;
    const uint32_t n = (uint32_t)st.size();
    first = std::min(first, n - 1);
    count = std::min(count, n - first);
    // (none to change: no list asked for, so that a mesh batch waiting stays so; cmd records it before anything else)
    if (std::all_of(st.begin() + first, st.begin() + first + count, [to](D3D12_RESOURCE_STATES s) { return s == to; })) return;
    ID3D12GraphicsCommandList* c = cmd();
    if (!c) return;
    // (all its levels asked while they agree: one barrier for the whole resource)
    if (first == 0 && count == n && std::all_of(st.begin(), st.end(), [&](D3D12_RESOURCE_STATES s) { return s == st[0]; })) {
        if (st[0] != to) {
            count_barriers(kBarrierTexture, 1);
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = t->res.get();
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = st[0];
            b.Transition.StateAfter = to;
            c->ResourceBarrier(1, &b);
        }
        std::fill(st.begin(), st.end(), to);
        return;
    }
    // (else each subresource of those levels: every layer, and a depth-stencil format's stencil plane too)
    const uint32_t layers = res_layers(desc_of(t->res.get())), planes = t->stencil ? 2 : 1;
    std::vector<D3D12_RESOURCE_BARRIER> bs;
    for (uint32_t m = first; m < first + count; m++) {
        if (st[m] == to) continue;
        for (uint32_t p = 0; p < planes; p++)
            for (uint32_t a = 0; a < layers; a++) {
                D3D12_RESOURCE_BARRIER b{};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource = t->res.get();
                b.Transition.Subresource = m + a * n + p * n * layers;   // (D3D12CalcSubresource)
                b.Transition.StateBefore = st[m];
                b.Transition.StateAfter = to;
                bs.push_back(b);
            }
        st[m] = to;
    }
    if (!bs.empty()) count_barriers(kBarrierTexture, (int64_t)bs.size()), c->ResourceBarrier((UINT)bs.size(), bs.data());
}

void target_state(Target* t, D3D12_RESOURCE_STATES to) {
    target_level_state(t, 0, ~0u, to);
}

bool target_level_is(const Target* t, uint32_t level, D3D12_RESOURCE_STATES s) {
    if (!t || !t->res || t->level_states.empty()) return true;
    if (t->ints_new && t->ints_op != ops_done) return false;   // (target_level_state settles them)
    return t->level_states[std::min<size_t>(level, t->level_states.size() - 1)] == s;
}

namespace {
DepthFar depth_far;   // (replay_mu)
/// The depth target at this address is not there (any more): what was found for a texture there is looked for again
void depth_lost(uint64_t gpu) {
    if (depth_far.lost(gpu, memory_generation())) found_gen++;
}
}  // namespace
void depth_cleared(float depth) { depth_far.cleared(depth); }

// doc: docs/d3d12.md#818-light-that-is-not-there
namespace {
LightWhole light_whole;   // (replay_mu)
bool light_whole_on() {
    static const bool on = env_int("RX_D3D12_LIGHT_WHOLE", 1) != 0;
    return on;
}
/// What a colour target just made holds: 0, or ones where the game cleared it to those while there was no room for it. What is drawn there
/// with MIN stayed 0: no light in the whole scene
float light_begins(const nvn_tex* t) {
    uint32_t since = 0;
    return light_whole_on() && light_whole.holds(light_image(t), &since) ? 1.0f : 0.0f;
}
}  // namespace
LightImage light_image(const nvn_tex* t) {
    if (!t || t->d.target != NVN_TEXTURE_TARGET_2D || t->d.samples > 1 || (t->d.format != NVN_FORMAT_R8 && t->d.format != NVN_FORMAT_RGBA8)) return {};
    return {t->gpu, (int)t->d.format, (uint32_t)t->d.width, (uint32_t)t->d.height};
}
void light_unmade(const nvn_tex* t) {
    const LightImage i = light_image(t);
    if (!light_factor(i)) return;
    if (const auto it = targets.find(i.gpu); it != targets.end())
        for (const auto& x : it->second)
            if (same(x->d, t->d)) return;   // (one is there, with an earlier picture's)
    if (light_whole.lost(i, memory_generation())) found_gen++;
}
void light_cleared(const LightImage& i, const float rgba[4]) {
    if (light_whole.cleared(i, rgba, memory_generation())) found_gen++;
}
static uint64_t target_refused_at = 0;   // (replay_mu) the presents counted as one was last refused, and 1; 0: none yet
/// There was no room for a render target, by the count of the memory or by the driver's own word
static void target_not_made(uint64_t gpu, bool depth) {
    if (depth) depth_lost(gpu), depth_far.refused(gpu);
    target_refused_at = targets_now + 1;
}
bool targets_refused_lately() { return refused_lately(target_refused_at, targets_now); }
/// What a depth target just made at this address holds: 0, or the farthest depth when there was no room for it a moment ago. The game's
/// clear went nowhere then, and over a 0, the nearest, nothing of the scene is drawn: black but for what has no depth
static float depth_begins(uint64_t gpu) {
    static const bool on = env_int("RX_D3D12_DEPTH_FAR", 1) != 0;
    return on && depth_far.one() && depth_far.was_refused(gpu) ? 1.0f : 0.0f;
}

/// (replay_mu) Whether t, just made, is one that is made again for every frame (Target::habit)
bool target_habit(const Target& t) {
    static const bool on = env_int("RX_D3D12_TARGET_HABIT", 1) != 0;
    static TargetHabits habits;
    if (!on) return false;
    uint64_t key = t.gpu;
    for (const uint64_t w : {(uint64_t)t.d.width << 32 | (uint32_t)t.d.height, (uint64_t)t.d.format << 32 | (uint32_t)t.d.samples,
                             (uint64_t)t.levels << 32 | (uint32_t)target_slices(t.d)})
        key = (key ^ w) * 0x9e3779b97f4a7c15ull, key ^= key >> 29;
    int64_t now = 0;
    frame_info(&now, nullptr, nullptr, nullptr);
    return habits.made(key, now);
}

Target* target_for(const nvn_tex* t) {
    if (!t || !t->gpu || !t->d.width || !t->d.height) return nullptr;
    if (const auto it = targets.find(t->gpu); it != targets.end())
        for (auto& x : it->second)
            if (same(x->d, t->d)) {
                x->used = ++use_count;
                x->used_present = targets_now;
                return x.get();
            }
    bool depth = false, stencil = false;
    const DXGI_FORMAT format = dxgi_format(t->d.format, &depth, &stencil);
    const int target = t->d.target;
    const bool flat = target == NVN_TEXTURE_TARGET_2D || target == NVN_TEXTURE_TARGET_RECTANGLE ||
                      target == NVN_TEXTURE_TARGET_2D_MULTISAMPLE || array_target(target);
    // (a 3D one: colour, of D3D12's 3D sizes)
    const bool volume = target == NVN_TEXTURE_TARGET_3D && !depth && std::max({t->d.width, t->d.height, t->d.depth}) <= 2048;
    if (format == DXGI_FORMAT_UNKNOWN || !(flat || volume) || dev.lost) {
        static int logged;
        if (logged++ < 32)
            logf("d3d12: no render target for NVN format %#x, target %d (%ux%u): its clears and presents are left out",
                 t->d.format, target, t->d.width, t->d.height);
        return nullptr;
    }
    auto x = std::make_unique<Target>();
    x->gpu = t->gpu;
    x->size = t->L.size, x->layer_size = t->L.layer_size;
    x->d = t->d;
    x->format = format;
    x->depth = depth;
    x->stencil = stencil;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = volume ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = t->d.width;
    rd.Height = t->d.height;
    rd.DepthOrArraySize = (UINT16)target_slices(t->d);
    static const uint32_t max_any_dim = (uint32_t)std::max(0, env_int("RX_D3D12_MAX_RT_DIM", 0));
    static const uint32_t max_map_dim = (uint32_t)std::max(0, env_int("RX_D3D12_MAX_MAP_DIM", 0));
    const uint32_t max_rt_dim = held_most(max_any_dim, max_map_dim, rd.Width, rd.Height);
    static const bool clamp_all = env_on("RX_D3D12_MAX_RT_DIM_ALL");
    static const uint32_t max_vol_dim = (uint32_t)std::max(0, env_int("RX_D3D12_MAX_VOL_DIM", 0));
    static const uint32_t max_vol_depth = (uint32_t)std::max(0, env_int("RX_D3D12_MAX_VOL_DEPTH", 0));
    if (volume && (max_vol_dim > 0 || max_vol_depth > 0)) {
        bool changed = false;
        if (max_vol_dim > 0 && (rd.Width > max_vol_dim || rd.Height > max_vol_dim)) {
            const double sc = (double)max_vol_dim / (double)std::max<UINT64>(rd.Width, rd.Height);
            rd.Width = std::max<UINT64>(1, (UINT64)(rd.Width * sc + 0.5));
            rd.Height = std::max<UINT>(1, (UINT)(rd.Height * sc + 0.5));
            x->scale_x = (float)rd.Width / (float)t->d.width;
            x->scale_y = (float)rd.Height / (float)t->d.height;
            changed = true;
        }
        if (max_vol_depth > 0 && rd.DepthOrArraySize > max_vol_depth) {
            rd.DepthOrArraySize = (UINT16)max_vol_depth;
            changed = true;
        }
        if (changed) {
            static std::unordered_set<uint64_t> logged_vol;
            const uint64_t ck = ((uint64_t)t->d.width << 40) | ((uint64_t)t->d.height << 20) | (uint64_t)t->d.depth;
            if (logged_vol.insert(ck).second)
                logf("d3d12: volume RT clamped %ux%ux%u -> %llux%ux%u",
                     t->d.width, t->d.height, t->d.depth, (unsigned long long)rd.Width, rd.Height, (unsigned)rd.DepthOrArraySize);
        }
    }
    // (colour is held whole: held_smaller, d3d_scaled_copy.h)
    // (do not clamp non-square depth targets unless RX_D3D12_MAX_RT_DIM_ALL is set: clamping a 1536x864 depth target
    //  to 1280x720 while its paired color target or copy stays 1536x864 fails ID3D12GraphicsCommandList::Close with 0x80070057)
    if (!volume && held_smaller(max_rt_dim, rd.Width, rd.Height, depth, clamp_all)) {
        const double sc = (double)max_rt_dim / (double)std::max<UINT64>(rd.Width, rd.Height);
        rd.Width = std::max<UINT64>(1, (UINT64)(rd.Width * sc + 0.5));
        rd.Height = std::max<UINT>(1, (UINT)(rd.Height * sc + 0.5));
        x->scale_x = (float)rd.Width / (float)t->d.width;
        x->scale_y = (float)rd.Height / (float)t->d.height;
        static std::unordered_set<uint64_t> logged_clamps;
        const uint64_t ck = ((uint64_t)t->d.width << 32) | (uint64_t)t->d.height;
        if (logged_clamps.insert(ck).second)
            logf("d3d12: RX_D3D12_MAX_RT_DIM=%u: clamped %ux%u -> %llux%u",
                 max_rt_dim, t->d.width, t->d.height, (unsigned long long)rd.Width, rd.Height);
    }
    if (const uint64_t side = volume ? rd.Width : held_shared(max_rt_dim, rd.Width, rd.Height, depth); side != rd.Width) {
        rd.Width = side, rd.Height = (UINT)side;
        x->scale_x = (float)side / (float)t->d.width, x->scale_y = (float)side / (float)t->d.height;
    }
    x->phys_w = (uint32_t)rd.Width;
    x->phys_h = (uint32_t)rd.Height;
    const bool array = array_target(target);
    const UINT samples = (UINT)std::max(t->d.samples, 1);
    // (the texture's levels: clears, draws and presents take the first, views of the others draw a chain of mips into them, as the
    // ambient light's cube maps and the bloom's chain are made)
    uint32_t full = 1;
    for (uint32_t m = std::max<uint32_t>({x->phys_w, x->phys_h, volume ? t->d.depth : 1u}); m > 1; m >>= 1) full++;
    x->levels = samples > 1 ? 1 : std::clamp<uint32_t>(t->d.levels, 1, full);
    rd.MipLevels = (UINT16)x->levels;
    rd.Format = family(format);
    rd.SampleDesc.Count = samples;
    rd.Flags = depth ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    // (colour of one sample in a format with typed UAVs: a storage image too, which any compute pass may write; the Vulkan back
    // end's images of one sample take storage use the same way, gpu/vk/vk_texture.cpp)
    if (!depth && samples == 1 && (uav_support(uav_format(format)) & kUavView)) rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_CLEAR_VALUE cv{};
    cv.Format = format;
    const D3D12_RESOURCE_STATES initial = depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
    // (an R11G11B10F or RGBA8 one that takes storage, with relaxed format casting: also viewed as R32_UINT, and the R11G11B10F one
    // as R9G9B9E5_SHAREDEXP. The pass before the game's gameplay upscaler stores its input over the scene's target as RGB9E5 integers,
    // which the upscaler samples as RGB9E5, and the pass before it packs integers into an RGBA8 image: without these views both
    // stores were left out, and the upscale stand-in read the scene as if it were that encoded input, squared it, and the frame
    // came out a fifth as bright. The Vulkan back end's images are mutable to the formats of their size class:
    // gpu/vk/vk_texture.cpp. Made in the COMMON layout: the only one legacy barriers take a texture from (the debug layer's 1350),
    // then to RENDER_TARGET for its first clear)
    x->asked = rd;   // (a dead target's resource asked the same, pooled, takes the place of a new one: pool_take)
    const bool pooled = pool_take(rd, format, *x);
    if (!pooled)
        if (const uint64_t takes = allocation_of(rd).SizeInBytes; takes != ~0ull && !memory_room(takes, "a render target", true)) {
            target_not_made(t->gpu, depth);
            return nullptr;
        }
    HRESULT hr = pooled ? S_OK : E_FAIL;
    if (!pooled && dev.caps.relaxed_casting && samples == 1 && (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) && castable_family(rd.Format)) {
        // (a list names every format the resource is viewed in, its own family's too: the debug layer refuses any other view)
        static const DXGI_FORMAT r11[] = {DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R9G9B9E5_SHAREDEXP};
        static const DXGI_FORMAT rgba8[] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UINT,
                                            DXGI_FORMAT_R8G8B8A8_SNORM, DXGI_FORMAT_R8G8B8A8_SINT,   DXGI_FORMAT_R32_UINT};
        const bool is_r11 = rd.Format == DXGI_FORMAT_R11G11B10_FLOAT;
        const DXGI_FORMAT* casts = is_r11 ? r11 : rgba8;
        const UINT32 ncasts = is_r11 ? (UINT32)std::size(r11) : (UINT32)std::size(rgba8);
        D3D12_RESOURCE_DESC1 rd1{};
        rd1.Dimension = rd.Dimension, rd1.Alignment = rd.Alignment, rd1.Width = rd.Width, rd1.Height = rd.Height;
        rd1.DepthOrArraySize = rd.DepthOrArraySize, rd1.MipLevels = rd.MipLevels, rd1.Format = rd.Format;
        rd1.SampleDesc = rd.SampleDesc, rd1.Layout = rd.Layout, rd1.Flags = rd.Flags;
        hr = dev.dev10->CreateCommittedResource3(&hp, D3D12_HEAP_FLAG_NONE, &rd1, D3D12_BARRIER_LAYOUT_COMMON, &cv, nullptr,
                                                 ncasts, casts, IID_PPV_ARGS(x->res.put()));
        x->castable = SUCCEEDED(hr);
        static int logged;
        if (FAILED(hr) && !dev.lost && logged++ < 4)   // (made as any other then)
            logf("d3d12: a render target (DXGI %d, %ux%u) is not made castable (%#lx): no 32-bit integer stores into it", (int)format,
                 t->d.width, t->d.height, (unsigned long)hr);
    }
    if (!pooled && !x->castable)
        hr = dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initial, &cv, IID_PPV_ARGS(x->res.put()));
    if (FAILED(hr) && (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) && !dev.lost) {   // (refused with it: without)
        static int logged;
        if (logged++ < 8)
            logf("d3d12: a render target (DXGI %d, %ux%u) is not made with unordered access (%#lx): no storage image of it", (int)format,
                 t->d.width, t->d.height, (unsigned long)hr);
        rd.Flags &= ~D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        hr = dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initial, &cv, IID_PPV_ARGS(x->res.put()));
    }
    if (!device_ok(hr, "CreateCommittedResource (a render target)")) {
        target_not_made(t->gpu, depth);
        return nullptr;
    }
    if (!pooled) {   // (a pooled one's are as its last target left them)
        st_target_new++;
        if (new_shapes.size() < 4096 || new_shapes.count({x->phys_w, x->phys_h, t->d.format})) new_shapes[{x->phys_w, x->phys_h, t->d.format}]++;
#if defined(_MSC_VER) || !defined(_WIN32)
        const D3D12_RESOURCE_ALLOCATION_INFO ai = dev.dev->GetResourceAllocationInfo(0, 1, &rd);
#else
        D3D12_RESOURCE_ALLOCATION_INFO ai{};   // (MinGW's headers return the struct through a pointer, as desc_of's GetDesc)
        dev.dev->GetResourceAllocationInfo(&ai, 0, 1, &rd);
#endif
        x->bytes = ai.SizeInBytes == ~0ull ? 0 : ai.SizeInBytes;
        x->level_states.assign(x->levels, x->castable ? D3D12_RESOURCE_STATE_COMMON : initial);
        x->uav = (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0;
    }
    x->used_present = targets_now;
    name_object(x->res.get(), "target %#llx %ux%ux%u, NVN format %#x", (unsigned long long)t->gpu, t->d.width, t->d.height, t->d.depth,
                (unsigned)t->d.format);
    ID3D12GraphicsCommandList* c = cmd();
    if (depth) {
        if (!dsv_heap.alloc(&x->view)) return target_not_made(t->gpu, depth), nullptr;
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = format;
        if (samples > 1 && array)
            dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY, dv.Texture2DMSArray.ArraySize = rd.DepthOrArraySize;
        else if (samples > 1) dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
        else if (array) dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY, dv.Texture2DArray.ArraySize = rd.DepthOrArraySize;
        else dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        view_dsv(x->res.get(), &dv, x->view);
        if (c) target_state(x.get(), D3D12_RESOURCE_STATE_DEPTH_WRITE);   // (a pooled one from where its last target left it)
        if (c)
            c->ClearDepthStencilView(x->view, (D3D12_CLEAR_FLAGS)(D3D12_CLEAR_FLAG_DEPTH | (stencil ? D3D12_CLEAR_FLAG_STENCIL : 0)),
                                     depth_begins(t->gpu), 0, 0, nullptr);
    } else {
        if (!rtv_heap.alloc(&x->view)) return target_not_made(t->gpu, depth), nullptr;
        D3D12_RENDER_TARGET_VIEW_DESC rv{};
        rv.Format = format;
        if (samples > 1 && array)
            rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY, rv.Texture2DMSArray.ArraySize = rd.DepthOrArraySize;
        else if (samples > 1) rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
        else if (array) rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY, rv.Texture2DArray.ArraySize = rd.DepthOrArraySize;
        else if (volume) rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D, rv.Texture3D.WSize = rd.DepthOrArraySize;
        else rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        view_rtv(x->res.get(), &rv, x->view);
        const float begins = light_begins(t), zero[4] = {begins, begins, begins, begins};
        if (c) target_state(x.get(), D3D12_RESOURCE_STATE_RENDER_TARGET);   // (a castable one from COMMON, a pooled one from its last)
        if (c) c->ClearRenderTargetView(x->view, zero, 0, nullptr);
    }
    x->used = ++use_count;
    x->upload_gen = memory_generation();   // (what the CPU writes into it from here on is taken while no draw wrote it)
    // (in the map and counted once it is made: one that could not be leaves no address with none, and no bytes counted)
    n_targets++, target_bytes += x->bytes;
    depth_far.made(t->gpu), light_whole.made(t->gpu);
    x->habit = target_habit(*x);
    auto& at = targets[t->gpu];
    at.push_back(std::move(x));
    found_gen++;
    return at.back().get();
}

namespace {
std::vector<std::pair<uint64_t, Target*>> drawn_noted;   // (replay_mu: storage, target; drawn_back_frame)
/// t's texels are the GPU's from now on: noted for a write-back into the game's memory when the rule takes it (drawn_writeback::noted)
void target_drew(Target* t) {
    if (!drawn_writeback::noted(t->gpu, t->size, t->levels)) return;
    static const bool on = env_on("RX_D3D12_DRAWN_WRITE_BACK");
    static uint64_t ids = 0;
    if (!on) return;
    if (!t->span.id) t->span.id = ++ids;
    t->span.drew(targets_now + 1), t->span_gen = memory_generation();
    if (!t->span.noted) t->span.noted = true, drawn_noted.push_back({t->gpu, t});
}
}  // namespace

void target_rendered(Target* t) {
    if (!t) return;
    t->writes++;
    // (a use as well: a target a queue kept bound across a present is drawn into with no new binding, target_for's stamp)
    t->used_present = t->written_present = targets_now;
    target_drew(t);
    if (t->first_present >= 0) return;
    frame_info(&t->first_present, nullptr, nullptr, nullptr);
}

Attachment target_view(Target* t, const nvn_view* v) {
    Attachment a;
    if (!t) return a;
    a.t = t, a.view = t->view, a.format = t->format;
    a.first_layer = 0, a.layers = target_slices(t->d);
    if (!v) return a;
    const uint32_t level = v->set_levels ? v->base_level : 0;   // (the view's first level: the one drawn into)
    if (level >= t->levels) {
        static int logged;
        if (logged++ < 8)
            logf("d3d12: a view of level %u of a render target of %u (%ux%u): what is drawn into it is left out", level, t->levels,
                 t->d.width, t->d.height);
        return Attachment{};
    }
    DXGI_FORMAT f = t->format;
    if (v->set_format && v->format != t->d.format) {
        bool depth = false, stencil = false;
        const DXGI_FORMAT vf = dxgi_format(v->format, &depth, &stencil);
        if (vf != DXGI_FORMAT_UNKNOWN && depth == t->depth && family(vf) == family(t->format)) f = vf;
        else {
            static int logged;
            if (logged++ < 8)
                logf("d3d12: a view of a render target (DXGI %d, %ux%u) as NVN format %#x (DXGI %d): drawn in the target's own format",
                     (int)t->format, t->d.width, t->d.height, v->format, (int)vf);
        }
    }
    const bool volume = t->d.target == NVN_TEXTURE_TARGET_3D;
    // (a 3D target's slices at that level: half as many a level down)
    const uint32_t layers = volume ? std::max(1u, target_slices(t->d) >> level) : target_slices(t->d);
    uint32_t first = 0, count = layers;
    if (v->set_layers) {
        first = std::min<uint32_t>(v->min_layer, layers - 1);
        count = v->nlayers ? std::clamp<uint32_t>(v->nlayers, 1, layers - first) : layers - first;
    }
    a.first_layer = first, a.layers = count;
    if (f == t->format && first == 0 && count == layers && level == 0) return a;
    a.level = level;
    const uint64_t key = (uint64_t)f | (uint64_t)first << 16 | (uint64_t)count << 32 | (uint64_t)level << 48;
    for (const auto& [k, h] : t->views)
        if (k == key) return a.view = h, a.format = f, a;
    D3D12_CPU_DESCRIPTOR_HANDLE h{};
    if (!(t->depth ? dsv_heap : rtv_heap).alloc(&h)) {
        static int logged;
        if (logged++ < 4) logf("d3d12: no room for another render target view: the target's own is used");
        return a;
    }
    const bool array = array_target(t->d.target), ms = std::max(t->d.samples, 1) > 1;
    if (t->depth) {
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = f;
        if (ms && array)
            dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY, dv.Texture2DMSArray.FirstArraySlice = first,
            dv.Texture2DMSArray.ArraySize = count;
        else if (ms) dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
        else if (array)
            dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY, dv.Texture2DArray.MipSlice = level,
            dv.Texture2DArray.FirstArraySlice = first, dv.Texture2DArray.ArraySize = count;
        else dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D, dv.Texture2D.MipSlice = level;
        view_dsv(t->res.get(), &dv, h);
    } else {
        D3D12_RENDER_TARGET_VIEW_DESC rv{};
        rv.Format = f;
        if (ms && array)
            rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY, rv.Texture2DMSArray.FirstArraySlice = first,
            rv.Texture2DMSArray.ArraySize = count;
        else if (ms) rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
        else if (array)
            rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY, rv.Texture2DArray.MipSlice = level,
            rv.Texture2DArray.FirstArraySlice = first, rv.Texture2DArray.ArraySize = count;
        else if (volume)
            rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D, rv.Texture3D.MipSlice = level, rv.Texture3D.FirstWSlice = first,
            rv.Texture3D.WSize = count;
        else rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D, rv.Texture2D.MipSlice = level;
        view_rtv(t->res.get(), &rv, h);
    }
    t->views.emplace_back(key, h);
    a.view = h, a.format = f;
    return a;
}

// doc: docs/d3d12.md#814-compressed-textures-drawn-into
/// Whether a view of that NVN format draws the blocks of a compressed texture of that one
bool draws_blocks(int nvn, int view) {
    static const bool on = env_int("RX_D3D12_BLOCK_TARGETS", 1) != 0;
    if (!on || !view || view == nvn) return false;
    bool depth = false, stencil = false;
    return raw_blocks(sample_format(nvn).res, dxgi_format(view, &depth, &stencil));
}

Attachment attachment_for(const nvn_tex* t, const nvn_view* v) {
    if (!t || !v || !v->set_format || !draws_blocks((int)t->d.format, (int)v->format)) return target_view(target_for(t), v);
    nvn_tex blocks = *t;
    blocks.d.format = v->format;
    blocks.d.width = blocks_along(t->d.width), blocks.d.height = blocks_along(t->d.height);
    nvn_view its = *v;
    its.set_format = 0;
    Target* const x = target_for(&blocks);
    const Attachment a = target_view(x, &its);
    if (a.t) {
        x->block_levels |= 1u << a.level;
        static int logged;
        if (logged++ < 4)
            logf("d3d12: a compressed texture (NVN format %#x, %ux%ux%u) is drawn into as raw blocks: into a target of %ux%u, copied over",
                 (unsigned)t->d.format, t->d.width, t->d.height, t->d.depth, blocks.d.width, blocks.d.height);
    }
    return a;
}

DXGI_FORMAT colour_format(const nvn_tex* t, const nvn_view* v) {
    if (!t || !t->gpu || !t->d.width || !t->d.height) return DXGI_FORMAT_UNKNOWN;
    return drawn_format((int)t->d.format, v && v->set_format ? (int)v->format : 0, false);
}

DXGI_FORMAT drawn_format(int nvn, int view, bool want_depth) {
    bool depth = false, stencil = false;
    const DXGI_FORMAT format = dxgi_format(!want_depth && draws_blocks(nvn, view) ? view : nvn, &depth, &stencil);   // (attachment_for's, target_for's)
    if (depth != want_depth || format == DXGI_FORMAT_UNKNOWN) return DXGI_FORMAT_UNKNOWN;
    if (view && view != nvn) {   // (target_view's: a view's format of the target's family)
        const DXGI_FORMAT vf = dxgi_format(view, &depth, &stencil);
        if (vf != DXGI_FORMAT_UNKNOWN && depth == want_depth && family(vf) == family(format)) return vf;
    }
    return format;
}

DXGI_FORMAT depth_format(const nvn_tex* t, const nvn_view* v) {
    if (!t || !t->gpu || !t->d.width || !t->d.height) return DXGI_FORMAT_UNKNOWN;
    return drawn_format((int)t->d.format, v && v->set_format ? (int)v->format : 0, true);
}

D3D12_CPU_DESCRIPTOR_HANDLE depth_view_read_only(const Attachment& a) {
    Target* t = a.t;
    if (!t || !t->depth || !t->res || !a.view.ptr) return {};
    for (const auto& [w, h] : t->read_only)
        if (w == a.view.ptr) return h;
    // (the view it twins: the target's own, its whole first level; else one of target_view's, its key the view's shape)
    const bool volume = t->d.target == NVN_TEXTURE_TARGET_3D;
    DXGI_FORMAT f = t->format;
    uint32_t level = 0, first = 0, count = volume ? std::max(1u, target_slices(t->d)) : target_slices(t->d);
    if (a.view.ptr != t->view.ptr) {
        const auto it = std::find_if(t->views.begin(), t->views.end(), [&](const auto& v) { return v.second.ptr == a.view.ptr; });
        if (it == t->views.end()) return {};
        f = (DXGI_FORMAT)(it->first & 0xFFFF), first = (uint32_t)(it->first >> 16 & 0xFFFF);
        count = (uint32_t)(it->first >> 32 & 0xFFFF), level = (uint32_t)(it->first >> 48 & 0xFFFF);
    }
    D3D12_CPU_DESCRIPTOR_HANDLE h{};
    if (!dsv_heap.alloc(&h)) {
        static int logged;
        if (logged++ < 4) logf("d3d12: no room for a read-only depth view: the depth target is bound as it is");
        return {};
    }
    const bool array = array_target(t->d.target), ms = std::max(t->d.samples, 1) > 1;
    D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
    dv.Format = f;
    dv.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH | (t->stencil ? D3D12_DSV_FLAG_READ_ONLY_STENCIL : D3D12_DSV_FLAG_NONE);
    if (ms && array)
        dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY, dv.Texture2DMSArray.FirstArraySlice = first,
        dv.Texture2DMSArray.ArraySize = count;
    else if (ms) dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
    else if (array)
        dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY, dv.Texture2DArray.MipSlice = level,
        dv.Texture2DArray.FirstArraySlice = first, dv.Texture2DArray.ArraySize = count;
    else dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D, dv.Texture2D.MipSlice = level;
    view_dsv(t->res.get(), &dv, h);
    t->read_only.emplace_back(a.view.ptr, h);
    return h;
}

Target* draw_depth = nullptr;
uint32_t draw_depth_level = 0;
bool draw_depth_sampled = false;
DrawColour draw_colour;

// ---------------------------------------------------------------- sampled textures

namespace {

/// A texture of its own, for sampled textures no render target holds (gpu/vk/vk_texture.cpp's image key: storage, shape,
/// layout and format family; a cube map and a 2D array of its layers are one, as are sRGB and UNORM), and what its upload does
/// to the texels (the Vulkan back end's format_class). Without the upload, one texture held for another at its storage and
/// shape answered for it: at the save's spot an ASTC 5x5 texture answered an ASTC 8x6 sRGB one's draws, its texels decoded
/// for 5x5 blocks (tests/test_d3d12_texture_upload_key.py)
struct Key {
    uint64_t gpu;
    uint32_t target, width, height, depth, levels, layout;
    uint16_t samples;
    uint16_t upload;   // (0: the texels as they are; 3 or 12: widened from that many bytes a texel, SampleFormat::widen;
                       // kAstc + the block size's index, 0-13: decoded, an sRGB twin alike, as the decoder has no sRGB)
    DXGI_FORMAT fam;
    static constexpr uint16_t kAstc = 0x100;
    bool operator==(const Key& o) const { return !std::memcmp(this, &o, sizeof *this); }
};
/// (8 bytes at a time, each mixed in with MurmurHash3's two multiplies, as d3d_draw.cpp's hash_bytes, and its finish: the low
/// bits pick TexFound's slot. A byte at a time, with a multiply after each, it was a third of sampled's lookups' time)
struct KeyHash {
    size_t operator()(const Key& k) const {
        static_assert(sizeof(Key) == 40, "a key of five words, no padding");
        uint64_t w[5];
        std::memcpy(w, &k, sizeof w);
        uint64_t h = 0xcbf29ce484222325ull;
        for (uint64_t x : w) {
            x *= 0x87c37b91114253d5ull, x = x << 31 | x >> 33, x *= 0x4cf5ad432745937full;
            h ^= x, h = (h << 27 | h >> 37) * 5 + 0x52dce729;
        }
        h ^= h >> 33, h *= 0xff51afd7ed558ccdull, h ^= h >> 33;
        return (size_t)h;
    }
};

// doc: docs/d3d12.md#87-textures-memory
// (replay_mu) The sampled textures of 8 MB or less are placed in heaps of 64 MB, not made a committed resource each: making one
// went through the kernel (win32u.dll under D3D12Core, 0.3 ms and more), and the market's and the field's new textures, ~30
// in a frame every ~90 frames, made those frames 10-15 ms longer (the Vulkan back end places its images in larger allocations:
// VMA). A texture takes the first free range that fits, in the first heap that has one, 4 KB aligned where the device grants it
// (64 KB else); one let go gives its range back once the GPU passed the timeline's next value, and a heap left empty goes, but
// for one. What the textures let go leave free inside the heaps the driver still counts: tex_compact gives it back, moving the
// textures of the emptiest heap into the others. RX_D3D12_TEX_HEAPS=0: a committed resource each, as before; 2: only the small
// ones placed (those the device takes 4 KB aligned: a committed resource takes 64 KB however small its texture is), in heaps of
// 4 MB compacted sooner, for a console: what its heaps leave free is a few MB, where the larger textures' would be hundreds
// (tests/test_d3d12_tex_heaps.py)
/// RX_D3D12_TEX_HEAPS as the run began with it (tex_heaps_on: whether HOS_AB has it on now)
int tex_heaps_mode() {
    static const int mode = env_int("RX_D3D12_TEX_HEAPS", 1);
    return mode;
}
bool tex_heaps_small() { return tex_heaps_mode() == 2; }
constexpr uint64_t kTexHeapBytesLarge = 16ull << 20, kTexHeapBytesSmall = 4ull << 20, kTexPlacedMax = 8ull << 20;   // (heap halved again: 32 -> 16 MB; <=8 MB textures still fit)
uint64_t tex_heap_bytes() { return tex_heaps_small() ? kTexHeapBytesSmall : kTexHeapBytesLarge; }
struct TexRanges {                       // (a heap's books)
    std::map<uint64_t, uint64_t> free;   // (offset: bytes; none touches another)
    uint64_t used = 0;                   // (tex_heap_bytes less the free: the textures' ranges, and those let go not back yet)
};
struct TexHeap : TexRanges {
    Ref<ID3D12Heap> heap;   // (null: it went, and its slot is the next new heap's)
};
std::deque<TexHeap> tex_heaps;   // (a texture names its heap by its index: the slots never move)
struct TexDying {
    uint32_t heap;
    uint64_t at, bytes, value;   // (back into the heap's free ranges once the timeline passed value)
};
std::vector<TexDying> tex_dying;
struct TexGrave {
    Ref<ID3D12Resource> res;   // (a moved texture's old resource: released once the timeline passed value)
    uint64_t value = 0;
};
std::deque<TexGrave> tex_graves;         // (in the order let go: their values never fall)
int32_t tex_draining = -1;               // (the heap tex_compact empties: no texture is placed in it; -1: none)
std::vector<uint32_t> tex_drain_order;   // (the heaps its textures go to, fullest first when it was chosen)
bool tex_compact_stuck = false;          // (the last look found no heap whose textures fit in the others' free ranges)
int64_t st_tex_placed = 0, st_tex_heaps_made = 0, st_tex_heaps_gone = 0, st_tex_moved = 0, st_tex_moved_bytes = 0,
        st_tex_drained = 0;

/// A range back into its heap's free ones, joined to those it touches
void heap_give(TexRanges& h, uint64_t at, uint64_t bytes) {
    h.used -= std::min(h.used, bytes);
    auto next = h.free.lower_bound(at);
    if (next != h.free.end() && next->first == at + bytes) bytes += next->second, next = h.free.erase(next);
    if (next != h.free.begin()) {
        const auto prev = std::prev(next);
        if (prev->first + prev->second == at) {
            prev->second += bytes;
            return;
        }
    }
    h.free.emplace_hint(next, at, bytes);
}

/// The ranges let go and the moved textures' old resources that the GPU is past (the timeline's completed value): the ranges
/// back into their heaps, the resources released
void tex_reclaim() {
    if ((tex_dying.empty() && tex_graves.empty()) || !dev.fence) return;
    const uint64_t done = dev.fence->GetCompletedValue();
    size_t n = 0;
    for (size_t i = 0; i < tex_dying.size(); i++) {
        const TexDying d = tex_dying[i];
        if (d.value <= done) heap_give(tex_heaps[d.heap], d.at, d.bytes);
        else tex_dying[n++] = d;
    }
    tex_dying.resize(n);
    while (!tex_graves.empty() && tex_graves.front().value <= done) tex_graves.pop_front();
}

/// `bytes` at a multiple of `align` taken of a heap: the first free range that holds them. false: none does
bool heap_take(TexRanges& h, uint64_t bytes, uint64_t align, uint64_t* at) {
    if (tex_heap_bytes() - h.used < bytes) return false;
    for (auto it = h.free.begin(); it != h.free.end(); ++it) {
        const uint64_t from = it->first, end = from + it->second, start = (from + align - 1) & ~(align - 1);
        if (start + bytes > end) continue;
        h.free.erase(it);
        if (start > from) h.free.emplace(from, start - from);
        if (start + bytes < end) h.free.emplace(start + bytes, end - start - bytes);
        h.used += bytes;
        *at = start;
        return true;
    }
    return false;
}

/// A heap of tex_heap_bytes for sampled textures, not zeroed where the runtime takes that (each texture placed is written whole
/// before a draw reads it: tex_refresh uploads it, a copy writes all of it (held_for), or it is a moved one's copy)
bool tex_heap_create(Ref<ID3D12Heap>& out) {
    if (!memory_room(tex_heap_bytes(), "a heap of sampled textures")) return false;
    static bool not_zeroed = true;   // (CREATE_NOT_ZEROED: refused by runtimes before Windows 10 2004's)
    D3D12_HEAP_DESC hd{};
    hd.SizeInBytes = tex_heap_bytes();
    hd.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    hd.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
    if (!not_zeroed) return device_ok(dev.dev->CreateHeap(&hd, IID_PPV_ARGS(out.put())), "CreateHeap (sampled textures)");
    hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES | D3D12_HEAP_FLAG_CREATE_NOT_ZEROED;
    if (SUCCEEDED(dev.dev->CreateHeap(&hd, IID_PPV_ARGS(out.put())))) return true;
    hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
    if (!device_ok(dev.dev->CreateHeap(&hd, IID_PPV_ARGS(out.put())), "CreateHeap (sampled textures)")) return false;
    not_zeroed = false;   // (refused with it, made without: zeroed from now on)
    logf("d3d12: the sampled textures' heaps are made zeroed (this runtime takes no D3D12_HEAP_FLAG_CREATE_NOT_ZEROED)");
    return true;
}

/// `bytes` at a multiple of `align` in a heap of sampled textures: the first free range that holds them, in the first heap
/// that has one (not the one being emptied), else in a new heap (in the slot of one that went, if any). false: no heap could
/// be made
bool tex_place(uint64_t bytes, uint64_t align, uint32_t* heap, uint64_t* at) {
    if (!bytes || bytes > tex_heap_bytes() || !align || (align & (align - 1)) || align > D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT)
        return false;
    tex_reclaim();
    for (uint32_t i = 0; i < (uint32_t)tex_heaps.size(); i++)
        if ((int32_t)i != tex_draining && tex_heaps[i].heap && heap_take(tex_heaps[i], bytes, align, at)) return *heap = i, true;
    uint32_t i = 0;
    while (i < tex_heaps.size() && tex_heaps[i].heap) i++;
    if (i == tex_heaps.size()) tex_heaps.emplace_back();
    TexHeap& h = tex_heaps[i];
    if (!tex_heap_create(h.heap)) return false;
    h.free.clear();
    h.free.emplace(0, tex_heap_bytes());
    h.used = 0;
    st_tex_heaps_made++;
    name_object(h.heap.get(), "sampled textures' heap %u", i);
    *heap = i;
    return heap_take(h, bytes, align, at);
}

/// (~Tex, tex_move) A placed texture's range let go: back into its heap once the GPU passed the timeline's next value (the list
/// open now, which may have taken it, is sent with that value)
void tex_let_go(uint32_t heap, uint64_t at, uint64_t bytes) { tex_dying.push_back({heap, at, bytes, dev.signaled + 1}); }

/// (textures_frame, each present) The ranges let go and the old resources that the GPU is past given back, the heap being
/// emptied let go of once it is, and the heaps left empty let go but the first: kept for the next textures
void tex_heaps_trim() {
    tex_reclaim();
    if (tex_draining >= 0 && (!tex_heaps[tex_draining].heap || !tex_heaps[tex_draining].used)) tex_draining = -1;
    bool spare = false;
    for (TexHeap& h : tex_heaps) {
        if (!h.heap || h.used) continue;
        if (!spare) {
            spare = true;
            continue;
        }
        h.heap.reset(), h.free.clear();
        st_tex_heaps_gone++;
    }
}

/// The bytes of the heaps no texture holds: the process's VRAM, which the textures let go give back only through tex_compact
uint64_t tex_heaps_free() {
    uint64_t n = 0;
    for (const TexHeap& h : tex_heaps)
        if (h.heap) n += tex_heap_bytes() - h.used;
    return n;
}

/// What moving textures (tex_compact) can give back of the heaps' free bytes: those of the heaps that hold any, but a heap's
/// worth (the textures moved go to the free ranges of the others, and the last of them is seldom filled)
uint64_t tex_heaps_returnable() {
    uint64_t n = 0;
    for (const TexHeap& h : tex_heaps)
        if (h.heap && h.used) n += tex_heap_bytes() - h.used;
    return n > tex_heap_bytes() ? n - tex_heap_bytes() : 0;
}

/// (tex_compact) Whether textures of these bytes and alignments (`need`, sorted here largest first) all fit in the free ranges
/// of the heaps that hold textures but `from`, taken as tex_place_moved takes them: in the heaps of `order` (made here, fullest
/// first), tried on copies of their books
bool heaps_hold(uint32_t from, std::vector<std::pair<uint64_t, uint64_t>>& need, std::vector<uint32_t>& order) {
    std::sort(need.begin(), need.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    order.clear();
    for (uint32_t i = 0; i < (uint32_t)tex_heaps.size(); i++)
        if (i != from && tex_heaps[i].heap && tex_heaps[i].used) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [](uint32_t a, uint32_t b) { return tex_heaps[a].used > tex_heaps[b].used; });
    static std::vector<TexRanges> room;
    room.clear();
    for (uint32_t i : order) room.push_back(tex_heaps[i]);
    for (const auto& [bytes, align] : need) {
        uint64_t at = 0;
        size_t r = 0;
        while (r < room.size() && !heap_take(room[r], bytes, align, &at)) r++;
        if (r == room.size()) return false;
    }
    return true;
}

/// (tex_move) A range for a texture moved out of the heap being emptied: the first free range that holds it in the heaps of
/// tex_drain_order, in that order; never a new heap. false: none has one
bool tex_place_moved(uint64_t bytes, uint64_t align, uint32_t* heap, uint64_t* at) {
    tex_reclaim();
    for (uint32_t i : tex_drain_order)
        if (tex_heaps[i].heap && heap_take(tex_heaps[i], bytes, align, at)) return *heap = i, true;
    return false;
}

/// Whether a sampled texture made now is placed in a heap (RX_D3D12_TEX_HEAPS, on unless =0): read at each one made, so HOS_AB
/// may flip it; one placed stays where it is until it goes
bool tex_heaps_on() {
    const bool env = tex_heaps_mode() != 0;
    const bool ab = host && host->ab_value;
    return ab ? host->ab_value("RX_D3D12_TEX_HEAPS", env) != 0 : env;
}

/// What a resource of that description takes of a heap: its bytes and its alignment
D3D12_RESOURCE_ALLOCATION_INFO allocation_of(const D3D12_RESOURCE_DESC& rd) {
#if defined(_MSC_VER) || !defined(_WIN32)
    return dev.dev->GetResourceAllocationInfo(0, 1, &rd);
#else
    D3D12_RESOURCE_ALLOCATION_INFO ai{};   // (MinGW's headers return the struct through a pointer, as desc_of's GetDesc)
    dev.dev->GetResourceAllocationInfo(&ai, 0, 1, &rd);
    return ai;
#endif
}

/// (tex_make) A sampled texture's resource placed in a heap, when it takes kTexPlacedMax or less: 4 KB aligned where the device
/// grants that of it (asked as Microsoft's D3D12SmallResources sample asks), 64 KB else. Its heap, offset, bytes and alignment;
/// false: larger, or not placed (a committed resource then)
bool tex_place_res(const D3D12_RESOURCE_DESC& rd, Ref<ID3D12Resource>& res, uint32_t* heap, uint64_t* at, uint64_t* bytes,
                   uint64_t* align) {
    D3D12_RESOURCE_DESC pd = rd;
    pd.Alignment = D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT;
    D3D12_RESOURCE_ALLOCATION_INFO ai = allocation_of(pd);
    if (ai.Alignment != D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT || ai.SizeInBytes == ~0ull) {
        if (tex_heaps_small()) return false;   // (as much in a heap as committed)
        pd.Alignment = 0;
        ai = allocation_of(pd);
    }
    if (!ai.SizeInBytes || ai.SizeInBytes == ~0ull || ai.SizeInBytes > kTexPlacedMax) return false;
    const uint64_t aligned = ai.Alignment ? ai.Alignment : D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    if (!tex_place(ai.SizeInBytes, aligned, heap, at)) return false;
    if (!device_ok(dev.dev->CreatePlacedResource(tex_heaps[*heap].heap.get(), *at, &pd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(res.put())),
                   "CreatePlacedResource (a sampled texture)")) {
        heap_give(tex_heaps[*heap], *at, ai.SizeInBytes);   // (no texture there: back at once)
        return false;
    }
    *bytes = ai.SizeInBytes, *align = aligned;
    st_tex_placed++;
    return true;
}

uint64_t tex_stood = 0;   // (replay_mu) the bytes of the textures that went past the limit (stand_in)

struct Tex {
    nvn_texdesc d{};
    nvn_texlayout L{};
    uint64_t gpu = 0;
    SampleFormat f{};
    Ref<ID3D12Resource> res;   // (null: none could be made; asked again, it is not tried again)
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_DEST;
    uint32_t levels = 1, layers = 1;   // (the resource's; a 3D texture's slices are its one layer's)
    uint32_t upload_gen = 0;           // (the memory generation it was last uploaded at)
    uint32_t checked_gen = 0;          // (the generation its storage was last checked at: once a collection)
    uint64_t mapping = 0;              // (a virtual pool's: where its pages were mapped at the upload, storage_mapping)
    uint32_t vmap_seen = 0;            // (the mappings' generation that was last checked)
    uint64_t gpu_wrote = 0;            // (when the GPU last copied into it, as use_count counts: newer than a target's use, it is current)
    bool uploaded = false;
    bool zeros = false;        // (its storage is all zero, and it is held small while it is: zero_size, tex_whole)
    bool zeros_over = false;   // (something was written there since, and there was no room for it at its own size yet)
    uint32_t skip = 0;         // (held without so many of its largest levels, there being no room: stand_in)
    uint64_t whole_bytes = 0, grow_at = 0;   // (such a one's bytes at its own size, and the present it is next tried at: stand_in_grow)
    uint64_t stood = 0;        // (its part of tex_stood)
    bool astc_gpu = false;     // (made with unordered access: its ASTC blocks are decoded on the GPU, upload_astc)
    uint64_t bytes = 0;        // (its VRAM)
    uint64_t used_frame = 0;   // (the presents counted when a draw, a copy or an upload last took it: textures_frame's age)
    SrvCache srvs;             // (its SRVs made so far)
    std::vector<std::unique_ptr<FlatCopy>> flats;
    uint32_t uploads = 0;      // (how many there were: what a texture pack's image stands for is looked up after each)
    PackUse pack;              // (the texture pack's image that stands for it where a draw samples it: d3d_texture_packs.h)
    int32_t heap = -1;         // (placed: its heap in tex_heaps, its range `span` bytes at `at`, `align` aligned; -1: committed)
    uint64_t at = 0, span = 0, align = 0;
    uint64_t moved_at = 0;     // (the timeline's value of the list that copied it where it is, tex_move: let go once past it)
    ~Tex() {
        tex_stood -= stood;
        if (heap >= 0) tex_let_go((uint32_t)heap, at, span);   // (its resource let go after: the range back once the GPU is past)
    }
};
std::unordered_map<Key, std::unique_ptr<Tex>, KeyHash> sampled;
// (replay_mu) What texture_srv found a texture as, by its key: with no render target at its address, its texture in sampled;
// with one render target there, of its shape, that target. Draws take the same textures over and over, and finding them
// again, sampled's lookup and target_sampled's, took 4.9 % of the replay threads' time on the CPU standing still in Castle
// Town's market, most of it waiting for memory: a lookup in either follows three pointers or more, one here reads a slot.
// Kept while found_gen stands (tests/test_d3d12_texture_found.py)
struct TexFound {
    Key key;
    Tex* tex;       // (no render target at its address: its texture in sampled)
    Target* rt;     // (one render target at its address, of its shape and family: that one)
    uint64_t gen;   // (found_gen when found: another, none)
};
constexpr size_t kTexFound = 16384;   // (by the key's hash: the ~3000 textures the market holds share about one slot in six)
TexFound tex_found[kTexFound];
/// (replay_mu, RX_D3D12_MEMOS & 4) What texture_srv found for a texture id (texture_view's), a slot each by the id, while the id's
/// registration stays (texture_version: the same texture and view) and found_gen stands (what tex_found holds stands): the
/// texture's formats and mapping, and its render target or texture
struct SrvMemo {
    int id = -1;
    uint32_t version = 0;
    uint64_t gen = 0;
    SampleFormat tf, vf;
    UINT map = 0;
    Target* rt = nullptr;
    Tex* tex = nullptr;
};
constexpr int kSrvMemo = 4096;
std::unique_ptr<SrvMemo[]> srv_memo;
int64_t st_srv_memo = 0, st_srv_asked = 0;   // (replay_mu: rings_line's window, srv_memo_counts)
uint64_t tex_bytes = 0;   // (replay_mu) the VRAM of sampled's textures
uint64_t tex_now = 0;     // (replay_mu) the presents counted: a texture's age
std::unordered_set<uint64_t> tex_gone;   // (replay_mu) the keys' hashes of textures the budget let go: those made again are counted
int64_t st_evicted = 0, st_evicted_bytes = 0, st_remade = 0;
int64_t st_upload_other = 0;   // (replay_mu) textures made where one of another upload is held (upload_other)
std::atomic<int64_t> st_frame_ns{0};   // (textures_frame's time: the performance summary's tex_frame_ms)

/// A texture a draw, a copy or an upload takes, in the frame that ends at the next present
void tex_used(Tex* x) { x->used_frame = tex_now; }
std::atomic<int64_t> st_textures{0}, st_uploads{0}, st_upload_bytes{0}, st_refused{0};   // (api_stats reads them)
int unaligned_blocks = -1;   // (D3D12_OPTIONS8: a block-compressed texture's size other than whole blocks)

// doc: docs/d3d12.md#87-textures-memory
// (replay_mu) The heaps' free space given back to the driver. A texture let go leaves its range free inside its heap, and a
// heap goes only once empty, so the driver went on counting what the budget let go: 1.4-1.9 GB free inside 65 heaps after the
// field's textures came in, the process past what the driver allows (11.2 of 11.0 GB), the field's frames longer than with a
// committed resource each. Once their free bytes, but a heap's worth, come to kCompactFrom (kCompactPressedFrom past 90% of
// what the driver allows), the heap that holds the fewest bytes is emptied: its textures moved, largest first, a few each
// present, into the free ranges of the fullest heaps (a copy on the GPU each, their views made again), and once empty it goes
// (tex_heaps_trim). Only a heap whose textures all fit there, tried on copies of the heaps' books first (the Vulkan back end
// compacts its textures' blocks the same way: VMA's defragmentation, vram_compact.h) (tests/test_d3d12_tex_heaps.py)
constexpr uint64_t kCompactFrom = 256ull << 20, kCompactPressedFrom = 128ull << 20, kCompactSmallFrom = 12ull << 20, kMoveBytesAPresent = 16ull << 20;
constexpr size_t kMovesAPresent = 16, kCompactTried = 4;
constexpr uint64_t kStuckPresents = 100;   // (a look that found no heap to empty: the next one that many presents later)

/// A placed texture moved to a range of another heap (tex_place_moved): a resource placed there, the old one's texels copied
/// into it on the GPU, the old one and its range let go once the GPU passed the list open now. false: no room, or none made
/// (the texture stays as it was)
bool tex_move(Tex* x) {
    if (x->heap < 0 || !x->res) return false;
    const D3D12_RESOURCE_DESC rd = desc_of(x->res.get());
    uint32_t heap = 0;
    uint64_t at = 0;
    if (!tex_place_moved(x->span, x->align, &heap, &at)) return false;
    Ref<ID3D12Resource> res;
    if (!device_ok(dev.dev->CreatePlacedResource(tex_heaps[heap].heap.get(), at, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(res.put())),
                   "CreatePlacedResource (a sampled texture moved)")) {
        heap_give(tex_heaps[heap], at, x->span);   // (no texture there: back at once)
        return false;
    }
    transition(x->res.get(), x->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList* c = cmd();
    if (!c || x->state != D3D12_RESOURCE_STATE_COPY_SOURCE) {   // (no list: the device is lost)
        res.reset();
        heap_give(tex_heaps[heap], at, x->span);
        return false;
    }
    c->CopyResource(res.get(), x->res.get());
    list_copied();
    tex_graves.emplace_back();   // (the old one: the list open now reads it)
    tex_graves.back().value = dev.signaled + 1;
    tex_graves.back().res.p = x->res.p, x->res.p = res.p, res.p = nullptr;
    name_object(x->res.get(), "texture %#llx, moved", (unsigned long long)x->gpu);
    tex_let_go((uint32_t)x->heap, x->at, x->span);
    x->heap = (int32_t)heap, x->at = at, x->moved_at = dev.signaled + 1;
    x->state = D3D12_RESOURCE_STATE_COPY_DEST;
    x->srvs.e.clear(), x->srvs.next = 0;   // (views of the old one)
    st_tex_moved++, st_tex_moved_bytes += (int64_t)x->span;
    return true;
}

/// (textures_frame, each present) The heap being emptied: kMovesAPresent of its textures moved (kMoveBytesAPresent at most),
/// largest first. None being emptied, at a look (every 10 presents): one chosen, when the heaps' returnable bytes come to
/// kCompactFrom (kCompactPressedFrom when pressed: past 90% of what the driver allows), of the kCompactTried that hold the
/// fewest bytes the first whose textures all fit in the others'
void tex_compact(bool look, bool pressed) {
    static std::vector<Tex*> in;
    if (tex_draining >= 0) {
        in.clear();
        for (const auto& [k, x] : sampled)
            if (x && x->heap == tex_draining && x->res) in.push_back(x.get());
        if (in.empty()) return;   // (all moved: it goes once the GPU is past their ranges, tex_heaps_trim)
        std::sort(in.begin(), in.end(), [](const Tex* a, const Tex* b) { return a->span > b->span; });
        size_t n = 0;
        uint64_t bytes = 0;
        for (; n < in.size() && n < kMovesAPresent && bytes < kMoveBytesAPresent; n++) {
            if (!tex_move(in[n])) {   // (no room any more: what is left stays, and the heap takes textures again)
                tex_draining = -1;
                return;
            }
            bytes += in[n]->span;
        }
        if (n == in.size()) st_tex_drained++;
        return;
    }
    static uint64_t stuck_at = 0;
    if (!look || (tex_compact_stuck && tex_now < stuck_at + kStuckPresents)) return;
    if (tex_heaps_returnable() < (tex_heaps_small() ? kCompactSmallFrom : pressed ? kCompactPressedFrom : kCompactFrom)) {
        tex_compact_stuck = false;
        return;
    }
    static std::vector<std::vector<std::pair<uint64_t, uint64_t>>> held;   // (each heap's textures: bytes, alignment)
    for (auto& h : held) h.clear();
    held.resize(tex_heaps.size());
    for (const auto& [k, x] : sampled)
        if (x && x->heap >= 0 && x->res) held[x->heap].push_back({x->span, x->align});
    static std::vector<uint32_t> fewest;
    fewest.clear();
    for (uint32_t i = 0; i < (uint32_t)tex_heaps.size(); i++)
        if (tex_heaps[i].heap && tex_heaps[i].used) fewest.push_back(i);
    std::stable_sort(fewest.begin(), fewest.end(), [](uint32_t a, uint32_t b) { return tex_heaps[a].used < tex_heaps[b].used; });
    for (size_t n = 0; n < fewest.size() && n < kCompactTried; n++)
        if (heaps_hold(fewest[n], held[fewest[n]], tex_drain_order)) {
            tex_draining = (int32_t)fewest[n];
            tex_compact_stuck = false;
            return;
        }
    tex_compact_stuck = true, stuck_at = tex_now;
}

Key key_of(const nvn_tex* t, DXGI_FORMAT fam) {
    Key k;
    std::memset(&k, 0, sizeof k);   // (the padding too: compared and hashed as bytes)
    k.gpu = t->gpu;
    k.target = (uint32_t)t->d.target;
    if (k.target == NVN_TEXTURE_TARGET_CUBEMAP || k.target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY) k.target = NVN_TEXTURE_TARGET_2D_ARRAY;
    if (k.target == NVN_TEXTURE_TARGET_RECTANGLE) k.target = NVN_TEXTURE_TARGET_2D;
    k.width = t->d.width, k.height = t->d.height;
    k.depth = t->d.target == NVN_TEXTURE_TARGET_3D ? t->d.depth : t->L.layers;
    k.levels = std::max(1u, t->d.levels);
    k.samples = (uint16_t)std::max(t->d.samples, 1);
    k.layout = nvn_tex_is_linear(&t->d) ? 0x80000000u | (t->d.stride ? t->d.stride : host->tex_linear_stride(&t->d))
                                        : t->L.tileH | t->L.tileD << 4;
    const SampleFormat f = sample_format(t->d.format);
    k.upload = (uint16_t)(f.astc ? Key::kAstc + (t->d.format - 0x79) % 14 : f.widen);
    k.fam = fam;
    return k;
}

/// (tex_make) A texture made where one of another upload is held at its storage and shape (Key::upload), which answered for it
/// before the key held the upload. Counted (textures_line) and told, the first 8 and then at each power of two. Each upload
/// keeps its own texture there: lookups going from one to the other make neither again
void upload_other(const Key& key, const nvn_tex* t) {
    static constexpr uint16_t kPlain[] = {0, 3, 12};   // (as they are, and widened; then Key::kAstc's 14 block sizes)
    for (int i = 0; i < 3 + 14; i++) {
        Key o = key;
        o.upload = (uint16_t)(i < 3 ? kPlain[i] : Key::kAstc + (i - 3));
        if (o.upload == key.upload) continue;
        const auto it = sampled.find(o);
        if (it == sampled.end() || !it->second) continue;
        const int64_t n = ++st_upload_other;
        if (n <= 8 || !(n & (n - 1)))
            logf("d3d12: a texture made where one of another upload is held at its storage and shape (NVN format %#x, the held "
                 "one's %#x; %ux%u, %u levels): %lld so far",
                 (unsigned)t->d.format, (unsigned)it->second->d.format, t->d.width, t->d.height, std::max(1u, t->d.levels),
                 (long long)n);
        return;
    }
}

/// A level's shape in the storage (gpu/vk/vk_texture.cpp level_geo)
struct LevelGeo {
    uint64_t offset;            // from the storage's start
    uint32_t w, h, d;           // texels
    uint32_t tw, th, td;        // blocks
    unsigned tile_h, tile_d;    // block height / depth (log2 GOBs)
    uint64_t swizzled;          // bytes of one layer of it in the storage
};
LevelGeo level_geo(const nvn_texdesc& d, int bw, int bh, int bpb, uint32_t level) {
    LevelGeo g{};
    g.offset = host->tex_level_offset(&d, level);
    const bool one_d = d.target == NVN_TEXTURE_TARGET_1D || d.target == NVN_TEXTURE_TARGET_1D_ARRAY;
    const uint32_t w0 = std::max(1u, d.width), h0 = one_d ? 1 : std::max(1u, d.height);
    const uint32_t d0 = d.target == NVN_TEXTURE_TARGET_3D ? std::max(1u, d.depth) : 1;
    g.w = std::max(1u, w0 >> level), g.h = std::max(1u, h0 >> level), g.d = std::max(1u, d0 >> level);
    g.tw = (g.w + bw - 1) / bw, g.th = (g.h + bh - 1) / bh, g.td = g.d;
    host->tex_level_tiles(&d, level, &g.tile_h, &g.tile_d);
    const uint64_t gobs_x = ((uint64_t)g.tw * bpb + 63) / 64;
    const uint64_t rows_y = (g.th + (8ull << g.tile_h) - 1) >> (3 + g.tile_h);
    const uint64_t slices = (g.td + (1ull << g.tile_d) - 1) >> g.tile_d;
    g.swizzled = gobs_x * rows_y * slices * (512ull << (g.tile_h + g.tile_d));
    return g;
}

/// n bytes of guest memory from gpu, of which the texture's storage holds the first `held` (zero past them, and where nothing is
/// mapped): in place when they are all there, else a copy in scratch
const uint8_t* guest_span(uint64_t gpu, uint64_t n, uint64_t held, std::vector<uint8_t>& scratch) {
    uint64_t avail = 0;
    if (held >= n)
        if (const uint8_t* p = host->gpu_ptr(gpu, &avail); p && avail >= n) return p;
    scratch.assign(n, 0);
    const uint64_t k = std::min(n, held);
    for (uint64_t at = 0; at < k; at += 0x10000) host->gpu_read(gpu + at, scratch.data() + at, std::min<uint64_t>(0x10000, k - at));
    return scratch.data();
}

/// The bytes from a layer of a texture's storage to the next as the GPU's ASTC decoder reads them: a layer's, or for one layer
/// at least its levels' (`chain`)
uint64_t astc_stride(const nvn_texlayout& L, uint32_t layers, uint64_t chain) {
    return layers > 1 ? L.layer_size : std::max<uint64_t>(L.layer_size, chain);
}

/// Whether the GPU's ASTC decoder takes a texture of `levels` levels and `layers` layers (upload_astc): ASTC in block-linear
/// storage, 2D (a 2D array's layers, a cube's faces), each level at a multiple of 16 bytes, a layer's levels within
/// kAstcRunBytes and before the next layer
bool astc_fits(const nvn_texdesc& d, const nvn_texlayout& L, uint32_t levels, uint32_t layers) {
    switch (d.target) {
    case NVN_TEXTURE_TARGET_2D: case NVN_TEXTURE_TARGET_2D_ARRAY: case NVN_TEXTURE_TARGET_RECTANGLE:
    case NVN_TEXTURE_TARGET_CUBEMAP: case NVN_TEXTURE_TARGET_CUBEMAP_ARRAY: break;
    default: return false;
    }
    if (nvn_tex_is_linear(&d)) return false;
    int bw = 1, bh = 1;
    const int bpb = host->fmt_bpb(d.format, &bw, &bh);
    if (bpb != 16 || bw < 4 || bh < 4) return false;
    uint64_t chain = 0;
    for (uint32_t level = 0; level < levels; level++) {
        const LevelGeo g = level_geo(d, bw, bh, bpb, level);
        if ((g.offset & 15) || g.td != 1) return false;
        chain = std::max(chain, g.offset + g.swizzled);
    }
    const uint64_t stride = astc_stride(L, layers, chain);
    return chain && chain <= kAstcRunBytes && stride >= chain && stride <= 0xFFFFFFFFull;
}

/// Whether the GPU's decoder has the memory for a texture's largest run of layers now (astc_room). Without it the CPU decodes the texture, into the same
/// texels: near a console's limit it would else be missing, and its storage copied again at each draw
bool astc_has_room(const Tex& x) {
    int bw = 1, bh = 1;
    const int bpb = host->fmt_bpb(x.d.format, &bw, &bh);
    uint64_t chain = 0;
    for (uint32_t level = 0; level < x.levels; level++) {
        const LevelGeo g = level_geo(x.d, bw, bh, bpb, level + x.skip);
        chain = std::max(chain, g.offset + g.swizzled);
    }
    const uint64_t stride = astc_stride(x.L, x.layers, chain);
    return astc_room((uint64_t)(astc_layers_a_run(chain, stride, x.layers, memory_limit_mb() != 0) - 1) * stride + chain);
}

/// (tex_refresh) A texture's ASTC blocks decoded on the GPU (docs/d3d12.md section 8.3): its storage copied as the game laid it
/// out into the upload ring, a run of layers at a time (kAstcRunBytes at most), and each level of the run's layers decoded into
/// the texture (astc_decode), which is in UNORDERED_ACCESS. false: the ring had no room, or no views were taken
bool upload_astc(Tex* x) {
    struct Timed {
        int64_t t0 = work_clock(), bytes0 = st_upload_bytes.load();
        ~Timed() {
            const int64_t ns = work_clock() - t0, bytes = st_upload_bytes.load() - bytes0;
            work_add(kWorkUpload, ns, bytes);
            work_add(kWorkAstcGpu, ns, bytes);
        }
    } timed;
    int bw = 1, bh = 1;
    const int bpb = host->fmt_bpb(x->d.format, &bw, &bh);
    std::vector<AstcLevel> levels;
    uint64_t chain = 0;
    for (uint32_t level = 0; level < x->levels; level++) {
        const LevelGeo g = level_geo(x->d, bw, bh, bpb, level + x->skip);
        chain = std::max(chain, g.offset + g.swizzled);
        AstcLevel a;
        a.level = level, a.offset = g.offset;
        a.groups[0] = (g.tw + 7) / 8, a.groups[1] = (g.th + 7) / 8;
        levels.push_back(a);
    }
    const uint64_t stride = astc_stride(x->L, x->layers, chain);
    for (size_t i = 0; i < levels.size(); i++) {   // (as gpu/vk/vk_texture.cpp upload_astc_gpu pushes them)
        const LevelGeo g = level_geo(x->d, bw, bh, bpb, (uint32_t)i + x->skip);
        uint32_t* push = levels[i].push;
        const uint32_t gobs_x = (g.tw * 16 + 63) >> 6;
        push[0] = (uint32_t)bw, push[1] = (uint32_t)bh;
        push[2] = (uint32_t)stride;
        push[4] = 9 + g.tile_h + g.tile_d;
        push[3] = gobs_x << push[4];
        push[5] = g.tile_h;
        push[6] = (1u << g.tile_h) - 1;
        push[7] = 1;
        push[8] = g.tw, push[9] = g.th;
        push[10] = x->d.format >= 0x87 && x->d.format <= 0x94;   // (the NVN ASTC formats' sRGB half: vk_texture.cpp astc_nvn_srgb)
    }
    const uint32_t per_run = astc_layers_a_run(chain, stride, x->layers, memory_limit_mb() != 0);
    std::vector<uint8_t> scratch;
    for (uint32_t layer0 = 0; layer0 < x->layers; layer0 += per_run) {
        const uint32_t n = std::min(per_run, x->layers - layer0);
        const uint64_t from = (uint64_t)layer0 * stride, bytes = (uint64_t)(n - 1) * stride + chain;
        const uint8_t* src = guest_span(x->gpu + from, bytes, from < x->L.size ? x->L.size - from : 0, scratch);
        ID3D12Resource* buf = nullptr;
        uint64_t off = 0;
        uint8_t* p = ring_upload(bytes, 256, &buf, &off);
        if (!p) return false;
        std::memcpy(p, src, bytes);
        st_upload_bytes += (int64_t)bytes;
        if (!astc_decode(x->res.get(), buf, off, bytes, layer0, n, levels)) return false;
    }
    return true;
}

/// The texels of a texture's storage in guest memory into res, through the upload ring: its first `levels` levels of each of its
/// `layers` layers (a 3D texture's slices are in its one layer). res is in COPY_DEST. false: the ring had no room. skip: res is
/// without so many of the largest levels (stand_in)
bool upload_texels(ID3D12Resource* res, uint64_t gpu, const nvn_texdesc& d, const nvn_texlayout& L, const SampleFormat& f,
                   uint32_t levels, uint32_t layers, uint32_t skip = 0) {
    struct Timed {
        int64_t t0 = work_clock(), bytes0 = st_upload_bytes.load();
        ~Timed() { work_add(kWorkUpload, work_clock() - t0, st_upload_bytes.load() - bytes0); }
    } timed;
    int bw = 1, bh = 1;
    const int bpb = host->fmt_bpb(d.format, &bw, &bh);
    if (bpb <= 0 || bw <= 0 || bh <= 0) return false;
    const bool linear = nvn_tex_is_linear(&d);
    const uint32_t stride = linear ? (d.stride ? d.stride : host->tex_linear_stride(&d)) : 0;
    const D3D12_RESOURCE_DESC rd = desc_of(res);
    std::vector<uint8_t> scratch, blocks, out;
    for (uint32_t level = 0; level < levels; level++) {
        const LevelGeo g = level_geo(d, bw, bh, bpb, level + skip);
        for (uint32_t layer = 0; layer < layers; layer++) {
            const uint64_t from = g.offset + (uint64_t)layer * L.layer_size;
            const uint64_t block_bytes = (uint64_t)g.tw * g.th * g.td * bpb;
            if (!block_bytes || block_bytes > (1ull << 30)) continue;
            blocks.assign(block_bytes, 0);
            if (from < L.size) {
                if (linear) {   // (rows at the storage's stride)
                    const uint64_t row = (uint64_t)g.tw * bpb;
                    const uint8_t* src = guest_span(gpu + from, (uint64_t)stride * (g.th - 1) + row, L.size - from, scratch);
                    for (uint32_t y = 0; y < g.th; y++) std::memcpy(blocks.data() + y * row, src + (uint64_t)y * stride, row);
                } else {
                    const uint8_t* src = guest_span(gpu + from, g.swizzled, L.size - from, scratch);
                    Tegra::Texture::UnswizzleTexture(std::span<uint8_t>(blocks.data(), block_bytes),
                                                     std::span<const uint8_t>(src, g.swizzled), (uint32_t)bpb, g.tw, g.th, g.td,
                                                     g.tile_h, g.tile_d, 1);
                }
            }
            const uint8_t* data = blocks.data();
            uint64_t row_bytes = (uint64_t)g.tw * bpb;   // (a row of blocks, as data holds it)
            uint32_t rows = g.th;
            if (f.astc) {
                out.assign((uint64_t)g.w * g.h * g.d * 4, 0);
                const int64_t t0 = work_clock();   // (a row of blocks a job, on the decoder's workers: RX_ASTC_THREADS)
                Tegra::Texture::ASTC::Decompress(std::span<const uint8_t>(blocks.data(), block_bytes), g.w, g.h, g.d,
                                                 (uint32_t)bw, (uint32_t)bh, std::span<uint8_t>(out.data(), out.size()));
                work_add(kWorkAstc, work_clock() - t0, (int64_t)out.size());
                data = out.data(), row_bytes = (uint64_t)g.w * 4, rows = g.h;
            } else if (f.widen) {
                const uint32_t to = f.widen == 3 ? 4 : 16;
                const uint64_t n = (uint64_t)g.tw * g.th * g.td;
                out.assign(n * to, 0);
                for (uint64_t i = 0; i < n; i++) std::memcpy(out.data() + i * to, blocks.data() + i * f.widen, f.widen);
                data = out.data(), row_bytes = (uint64_t)g.tw * to;
            }
            // (where D3D12 wants the subresource's rows: GetCopyableFootprints' row pitch and alignment)
            const UINT sub = rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? level : level + layer * rd.MipLevels;
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
            UINT nrows = 0;
            UINT64 row_size = 0, bytes = 0;
            dev.dev->GetCopyableFootprints(&rd, sub, 1, 0, &fp, &nrows, &row_size, &bytes);
            if (!bytes || bytes == ~0ull) continue;
            ID3D12Resource* buf = nullptr;
            uint64_t off = 0;
            uint8_t* p = ring_upload(bytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &buf, &off);
            if (!p) return false;
            const uint64_t n = std::min<uint64_t>(row_bytes, row_size);
            for (UINT z = 0; z < fp.Footprint.Depth; z++)
                for (UINT y = 0; y < nrows; y++) {
                    uint8_t* to = p + ((uint64_t)z * nrows + y) * fp.Footprint.RowPitch;
                    const bool have = y < rows && z < g.td;
                    if (have) std::memcpy(to, data + ((uint64_t)z * rows + y) * row_bytes, n);
                    if (!have || n < row_size) std::memset(to + (have ? n : 0), 0, row_size - (have ? n : 0));
                }
            fp.Offset = off;
            D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
            dst.pResource = res;
            dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst.SubresourceIndex = sub;
            src.pResource = buf;
            src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            src.PlacedFootprint = fp;
            if (ID3D12GraphicsCommandList* c = cmd()) c->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr), list_copied();   // (after the ring's take)
            st_upload_bytes += (int64_t)bytes;
        }
    }
    return true;
}

bool storage_all_zero(uint64_t gpu, uint64_t size);

// doc: docs/d3d12.md#819-a-texture-there-is-no-room-for
/// (tex_make) There is no room for x, of `takes` bytes as rd has it: rd without its largest levels, for as long as there is none
/// (d3d_stand_in.h). whole: a copy names its texels, all of it or none. false: it is left out
bool stand_in(Tex* x, D3D12_RESOURCE_DESC& rd, uint64_t takes, bool whole, uint32_t bw, uint32_t bh) {
    static const bool on = env_int("RX_D3D12_STAND_INS", 1) != 0;
    const bool flat = rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && !x->zeros;
    const bool blocks = bw > 1 && !x->f.astc && !unaligned_blocks;
    const int skip = !on ? -1 : stand_in_skip(takes, x->d.width, x->d.height, flat ? rd.MipLevels : 1, blocks ? bw : 1, blocks ? bh : 1);
    if (skip < 0) return false;
    if (skip && whole) return false;
    D3D12_RESOURCE_DESC less = rd;
    if (skip) {
        less.Width = std::max(1u, x->d.width >> skip), less.Height = std::max(1u, x->d.height >> skip);
        less.MipLevels = (UINT16)(rd.MipLevels - skip);
    }
    const uint64_t bytes = allocation_of(less).SizeInBytes;
    if (bytes == ~0ull || bytes > 2 * stand_in_most(takes) || !stand_in_room(bytes)) return false;
    rd = less, x->skip = (uint32_t)skip, x->whole_bytes = takes, x->stood = bytes, tex_stood += bytes;
    static int64_t n = 0;
    if (skip && (++n <= 16 || n % 1000 == 0))
        logf("d3d12: a texture of %.1f MB there is no room for (NVN format %#x, target %d, %ux%u, %u layers, %u levels) is held without its "
             "%d largest levels until there is: %.2f MB (RX_D3D12_STAND_INS; %lld so far, %.1f MB in them now)", (double)takes / 1048576.0,
             x->d.format, x->d.target, x->d.width, x->d.height, (unsigned)rd.DepthOrArraySize, x->d.levels, skip, (double)bytes / 1048576.0,
             (long long)n, (double)tex_stood / 1048576.0);
    return true;
}

/// A texture's resource made (null: none; logged). whole: at its own size, though its storage is all zero (a copy's side)
Tex* tex_make(const nvn_tex* t, const SampleFormat& f, std::unique_ptr<Tex>& slot, bool whole = false) {
    // (one there was no room for is tried again after a while, not at each draw that samples it: some 1,600 tries a picture, each with
    // the driver asked for its size, in a Series S's log at 7 fps, https://github.com/yeetbot159/yeetshot/issues/59)
    static NoRoom no_room;   // (replay_mu)
    const uint64_t storage_end = t->gpu + std::max<uint64_t>(t->L.size, 1);
    if (no_room.waits(t->gpu, storage_end, work_clock())) return slot.reset(), nullptr;
    slot = std::make_unique<Tex>();
    Tex* x = slot.get();
    x->d = t->d, x->L = t->L, x->gpu = t->gpu, x->f = f;
    int bw = 1, bh = 1;
    const int bpb = host->fmt_bpb(t->d.format, &bw, &bh);
    const int target = t->d.target;
    const char* why = nullptr;
    D3D12_RESOURCE_DESC rd{};
    uint32_t w = std::max(1u, t->d.width), h = std::max(1u, t->d.height), depth = 1;
    uint32_t layers = std::max(1u, t->L.layers);
    switch (target) {
    case NVN_TEXTURE_TARGET_1D: case NVN_TEXTURE_TARGET_1D_ARRAY: rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE1D, h = 1; break;
    case NVN_TEXTURE_TARGET_3D: rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D, depth = std::max(1u, t->d.depth), layers = 1; break;
    case NVN_TEXTURE_TARGET_2D_MULTISAMPLE: case NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY: why = "multisampled (only drawn ones)"; break;
    default: rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; break;
    }
    if (bpb <= 0) why = "no block size";
    // (a depth texture no draw made: D16 and D32F storage holds the texels as R16_UNORM and R32_FLOAT read them, uploaded as the
    // Vulkan back end uploads them; the packed depth-stencil formats only as drawn)
    else if (f.depth && f.view != DXGI_FORMAT_R16_UNORM && f.view != DXGI_FORMAT_R32_FLOAT)
        why = "a packed depth-stencil format (only drawn ones)";
    else if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? std::max({w, h, depth}) > 2048
                                                                : w > 16384 || h > 16384 || layers > 2048)
        why = "larger than D3D12's textures";
    if (why) {
        static int logged;
        if (logged++ < 32)
            logf("d3d12: a sampled texture (NVN format %#x, target %d, %ux%ux%u) is left out: %s", t->d.format, target,
                 t->d.width, t->d.height, t->d.depth, why);
        st_refused++;
        return nullptr;
    }
    if (bw > 1 && !f.astc) {   // (block-compressed: a size of whole blocks, unless the device takes others)
        if (unaligned_blocks < 0) {
            D3D12_FEATURE_DATA_D3D12_OPTIONS8 o8{};
            unaligned_blocks = SUCCEEDED(dev.dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS8, &o8, sizeof o8)) &&
                               o8.UnalignedBlockTexturesSupported;
            logf("d3d12: block-compressed textures of sizes other than whole blocks: %s",
                 unaligned_blocks ? "taken as they are" : "rounded up (their last blocks' texels sample past the edge)");
        }
        if (!unaligned_blocks) w = (w + bw - 1) / bw * bw, h = (h + bh - 1) / bh * bh;
    }
    uint32_t full = 1;   // (the most levels a texture of its size has)
    for (uint32_t m = std::max({w, h, depth}); m > 1; m >>= 1) full++;
    const uint32_t levels = std::min(std::max(1u, t->d.levels), full);
    // (under a console's memory limit; an ASTC block of zeros is no zero texel)
    const uint32_t zeros_at = memory_generation();   // (before its storage is read: what is written meanwhile is seen after)
    if (!whole && memory_limit_mb() && rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && !f.astc) {
        uint32_t sw = w, sh = h;
        zero_size(sw, sh, levels, (uint32_t)bw, (uint32_t)bh);
        if (sw != w && storage_all_zero(t->gpu, t->L.size)) w = sw, h = sh, x->zeros = true;
    }
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = (UINT16)(rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? depth : layers);
    rd.MipLevels = (UINT16)levels;
    rd.Format = f.res;
    rd.SampleDesc.Count = 1;
    // (ASTC the GPU decodes: written through a UAV of each level, docs/d3d12.md section 8.3)
    x->astc_gpu = f.astc && rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && astc_fits(t->d, t->L, levels, layers) &&
                  astc_gpu_ready();
    if (x->astc_gpu) rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    uint32_t heap = 0;
    uint64_t at = 0, span = 0, align = 0;
    if (!x->zeros && tex_heaps_on() && tex_place_res(rd, x->res, &heap, &at, &span, &align)) {   // (8 MB or less: in a heap, docs/d3d12.md 8.7)
        x->heap = (int32_t)heap, x->at = at, x->span = x->bytes = span, x->align = align;
    } else {
        const uint64_t takes = allocation_of(rd).SizeInBytes;
        if (takes != ~0ull && !memory_room(takes, "a sampled texture") && !stand_in(x, rd, takes, whole, (uint32_t)bw, (uint32_t)bh)) {
            no_room.refused(t->gpu, storage_end, work_clock());
            slot.reset();   // (nothing kept of it: asked for again, it is tried again)
            return nullptr;
        }
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        const HRESULT hr = dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                            IID_PPV_ARGS(x->res.put()));
        if (!device_ok(hr, "CreateCommittedResource (a sampled texture)")) {
            static int logged;
            if (logged++ < 32)
                logf("d3d12: (that texture: NVN format %#x as DXGI %d, target %d, %ux%ux%u, %u levels)", t->d.format, (int)f.res,
                     target, w, h, rd.DepthOrArraySize, levels);
            st_refused++;
            if (hr == E_OUTOFMEMORY) no_room.refused(t->gpu, storage_end, work_clock()), slot.reset();
            return nullptr;
        }
        const D3D12_RESOURCE_ALLOCATION_INFO ai = allocation_of(rd);
        x->bytes = ai.SizeInBytes == ~0ull ? 0 : ai.SizeInBytes;
    }
    name_object(x->res.get(), "texture %#llx %ux%ux%u, NVN format %#x", (unsigned long long)t->gpu, w, h, rd.DepthOrArraySize,
                (unsigned)t->d.format);
    tex_bytes += x->bytes;
    const Key key = key_of(t, f.res);
    if (tex_gone.count(KeyHash{}(key))) st_remade++;
    upload_other(key, t);
    x->levels = rd.MipLevels;
    x->layers = rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : layers;
    st_textures++;
    if (x->zeros) {   // (a new committed resource holds zeros: current with no upload)
        x->uploaded = true;
        x->upload_gen = x->checked_gen = zeros_at;
        x->mapping = storage_mapping(x->gpu, x->L.size), x->vmap_seen = vmap_generation();
        static int told;
        if (told++ < 8)
            logf("d3d12: a texture of %ux%u whose storage is all zero is held at %ux%u until something is written there: %.1f MB, not "
                 "%.1f", t->d.width, t->d.height, w, h, (double)x->bytes / 1048576.0, (double)t->L.size / 1048576.0);
    }
    return x;
}

/// A texture held small while its storage was all zero (zero_size) made at its own size, for what is written now: x stays where it
/// is, what found it holds it. false: no room for it (x stays as it was)
bool tex_whole(Tex* x) {
    nvn_tex t{};
    t.d = x->d, t.L = x->L, t.gpu = x->gpu;
    std::unique_ptr<Tex> made;
    if (!tex_make(&t, x->f, made, true) || !made->res) return false;
    tex_bytes -= std::min(tex_bytes, x->bytes);
    tex_graves.emplace_back();   // (the small one: the list open now may read it)
    tex_graves.back().value = dev.signaled + 1;
    tex_graves.back().res.p = x->res.p, x->res.p = made->res.p, made->res.p = nullptr;
    x->state = made->state, x->bytes = made->bytes, x->levels = made->levels, x->layers = made->layers, x->astc_gpu = made->astc_gpu;
    x->heap = made->heap, x->at = made->at, x->span = made->span, x->align = made->align, made->heap = -1;
    x->srvs.e.clear(), x->srvs.next = 0;   // (views of the small one)
    x->uploaded = x->zeros = x->zeros_over = false;
    x->skip = 0, std::swap(x->stood, made->stood);
    return true;
}

/// (texture_srv) x, held without its largest levels, made at its own size once it fits: one a present, and each tried every half second
void stand_in_grow(Tex* x) {
    static uint64_t last = 0;
    if (tex_now < x->grow_at || tex_now == last) return;
    x->grow_at = tex_now + 15;
    if (texture_fits(x->whole_bytes) && tex_whole(x)) last = tex_now;
}

/// v as a view of x, which has not its largest levels
const nvn_view* stand_in_view(const Tex& x, const nvn_view* v, nvn_view* less) {
    if (!x.skip || !v || !v->set_levels) return v;
    uint32_t base = v->base_level, n = v->nlevels ? v->nlevels : 255;
    stand_in_levels(x.skip, base, n);
    *less = *v, less->base_level = (uint8_t)base, less->nlevels = (uint8_t)n;
    return less;
}

// (the SRVs make_srv made of render targets and textures, in a CPU-only heap: one made again for the same view of the same
// resource is copied from there. Making one took 72.5 ns on the B580 and copying one 5.9 (dxprobe views), and in Castle Town's
// market, standing still, making them for each draw was 7 % of the replay threads' time on the CPU. Full, the heap is written
// again from its start, and those kept before are made again as they come)
constexpr uint32_t kSrvsKept = 65536;   // (in the heap)
constexpr size_t kSrvsEach = 16;        // (of one resource: the oldest goes for the next)
struct SrvStore {
    Ref<ID3D12DescriptorHeap> heap;
    D3D12_CPU_DESCRIPTOR_HANDLE start{};
    UINT step = 0;
    uint32_t next = 0, round = 1;
    bool tried = false;
} srv_store;

/// A slot of the CPU-only heap for an SRV to keep: false when there is no heap
bool srv_slot(D3D12_CPU_DESCRIPTOR_HANDLE* out) {
    if (!srv_store.tried) {
        srv_store.tried = true;
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = kSrvsKept;
        if (device_ok(dev.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(srv_store.heap.put())), "CreateDescriptorHeap (SRVs kept)")) {
            name_object(srv_store.heap.get(), "the SRVs kept");
            srv_store.start = cpu_start(srv_store.heap.get());
            srv_store.step = dev.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
    }
    if (!srv_store.heap) return false;
    if (srv_store.next == kSrvsKept) srv_store.next = 0, srv_store.round++;
    out->ptr = srv_store.start.ptr + (SIZE_T)srv_store.next++ * srv_store.step;
    return true;
}

/// An SRV of res at `at`: the view's levels and layers of it, in the shader's dimension. false: that dimension does not fit res.
/// kept: res's SRVs made before (its target's or texture's), copied when one was made for the same view
bool make_srv(ID3D12Resource* res, DXGI_FORMAT format, UINT map, const nvn_view* v, D3D12_SRV_DIMENSION dim,
              D3D12_CPU_DESCRIPTOR_HANDLE at, SrvCache* kept) {
    const uint32_t lv = v && v->set_levels ? (uint32_t)v->base_level | (uint32_t)v->nlevels << 8 : ~0u;
    const uint64_t ly = v && v->set_layers ? (uint64_t)v->min_layer | (uint64_t)v->nlayers << 16 : ~0ull;
    if (kept)
        for (const SrvCache::Entry& e : kept->e)
            if (e.round == srv_store.round && e.format == format && e.map == map && e.dim == dim && e.levels == lv && e.layers == ly) {
                view_copy(1, at, e.at, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                return true;
            }
    const D3D12_RESOURCE_DESC rd = desc_of(res);
    const bool ms = rd.SampleDesc.Count > 1, flat = rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    const uint32_t levels = std::max<uint32_t>(1, rd.MipLevels);
    const uint32_t layers = rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : std::max<uint32_t>(1, rd.DepthOrArraySize);
    const uint32_t level0 = std::min<uint32_t>(v && v->set_levels ? v->base_level : 0, levels - 1);
    const uint32_t nlevels = std::clamp<uint32_t>(v && v->set_levels && v->nlevels ? v->nlevels : levels - level0, 1, levels - level0);
    const uint32_t layer0 = std::min<uint32_t>(v && v->set_layers ? v->min_layer : 0, layers - 1);
    const uint32_t nlayers = std::clamp<uint32_t>(v && v->set_layers && v->nlayers ? v->nlayers : layers - layer0, 1, layers - layer0);
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = format;
    d.ViewDimension = dim;
    d.Shader4ComponentMapping = map;
    switch (dim) {
    case D3D12_SRV_DIMENSION_TEXTURE1D:
        if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE1D) return false;
        d.Texture1D.MostDetailedMip = level0, d.Texture1D.MipLevels = nlevels;
        break;
    case D3D12_SRV_DIMENSION_TEXTURE1DARRAY:
        if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE1D) return false;
        d.Texture1DArray.MostDetailedMip = level0, d.Texture1DArray.MipLevels = nlevels;
        d.Texture1DArray.FirstArraySlice = layer0, d.Texture1DArray.ArraySize = nlayers;
        break;
    case D3D12_SRV_DIMENSION_TEXTURE2D:   // (a 2D view takes the first layer: a later one needs an array view the shader has not)
        if (!flat || ms) return false;
        d.Texture2D.MostDetailedMip = level0, d.Texture2D.MipLevels = nlevels;
        break;
    case D3D12_SRV_DIMENSION_TEXTURE2DARRAY:
        if (!flat || ms) return false;
        d.Texture2DArray.MostDetailedMip = level0, d.Texture2DArray.MipLevels = nlevels;
        d.Texture2DArray.FirstArraySlice = layer0, d.Texture2DArray.ArraySize = nlayers;
        break;
    case D3D12_SRV_DIMENSION_TEXTURE2DMS:
        if (!flat || !ms) return false;
        break;
    case D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY:
        if (!flat || !ms) return false;
        d.Texture2DMSArray.FirstArraySlice = layer0, d.Texture2DMSArray.ArraySize = nlayers;
        break;
    case D3D12_SRV_DIMENSION_TEXTURE3D:
        if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE3D) return false;
        d.Texture3D.MostDetailedMip = level0, d.Texture3D.MipLevels = nlevels;
        break;
    case D3D12_SRV_DIMENSION_TEXTURECUBE:   // (from the first layer: a cube view has no first layer of its own)
        if (!flat || ms || layers < 6) return false;
        d.TextureCube.MostDetailedMip = level0, d.TextureCube.MipLevels = nlevels;
        break;
    case D3D12_SRV_DIMENSION_TEXTURECUBEARRAY:
        if (!flat || ms || layer0 + 6 > layers) return false;
        d.TextureCubeArray.MostDetailedMip = level0, d.TextureCubeArray.MipLevels = nlevels;
        d.TextureCubeArray.First2DArrayFace = layer0;
        d.TextureCubeArray.NumCubes = std::max(1u, std::min(nlayers, layers - layer0) / 6);
        break;
    default: return false;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE own{};
    if (!kept || !srv_slot(&own)) {
        view_srv(res, &d, at);
        return true;
    }
    view_srv(res, &d, own);
    view_copy(1, at, own, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const SrvCache::Entry made{format, map, dim, lv, ly, srv_store.round, own};
    for (SrvCache::Entry& e : kept->e)
        if (e.round != srv_store.round) {   // (one the heap went round past: its place)
            e = made;
            return true;
        }
    if (kept->e.size() < kSrvsEach) kept->e.push_back(made);
    else kept->e[kept->next++ % kSrvsEach] = made;
    return true;
}

/// Whether a big texture's storage (32 MB and more) is all zero, read where it is on a few threads, stopping at the first byte that
/// is not; false when it is smaller, or not in guest memory in one piece (gpu/vk/vk_texture.cpp upload_all_zero). What the game
/// never used is only reserved: it is zero, and a look at it would make the system back it. The 288 and 32 MB of two shadow maps
/// nothing had written were in use so on a Series S from an area's load to its first picture (reclaim_zero_sweep), and 64 MB more
/// as another was closed at its memory limit (issue 41)
bool storage_all_zero(uint64_t gpu, uint64_t size) {
    if (size < (32ull << 20)) return false;
    uint64_t avail = 0;
    const uint8_t* p = host->gpu_ptr(gpu, &avail);
    if (!p || avail < size) return false;
    const int64_t t0 = work_clock();
    uint64_t untouched = 0;
    constexpr uint64_t kPiece = 65536;
    std::vector<std::pair<uint64_t, uint64_t>> used;   // (the pieces to read)
    for (uint64_t at = 0; at < size;) {
        MEMORY_BASIC_INFORMATION mi{};
        const bool known = VirtualQuery(p + at, &mi, sizeof mi) == sizeof mi;
        const uint64_t end = known ? std::min(size, (uint64_t)(static_cast<const uint8_t*>(mi.BaseAddress) + mi.RegionSize - p)) : size;
        if (!known || mi.State != MEM_RESERVE)
            for (uint64_t i = at; i < end; i += kPiece) used.push_back({i, std::min(end, i + kPiece)});
        else
            untouched += end - at;
        at = end;
    }
    std::atomic<bool> found{false};
    std::atomic<size_t> next{0};
    const unsigned n = (unsigned)std::min<size_t>(std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u), used.size() / 64 + 1);
    const auto part = [&] {
        for (size_t k; !found.load(std::memory_order_relaxed) && (k = next.fetch_add(1, std::memory_order_relaxed)) < used.size();) {
            auto [i, end] = used[k];
            uint64_t acc = 0;
            for (; i + 8 <= end; i += 8) {
                uint64_t w;
                std::memcpy(&w, p + i, 8);
                acc |= w;
            }
            for (; i < end; i++) acc |= p[i];
            if (acc) found.store(true, std::memory_order_relaxed);
        }
    };
    std::vector<std::thread> th;
    for (unsigned k = 1; k < n; k++) th.emplace_back(part);
    part();
    for (auto& t : th) t.join();
    static int told;
    if (told++ < 8)
        logf("d3d12: a texture's storage of %llu MB is %s (checked in %.1f ms; %llu MB of it never used, not read)",
             (unsigned long long)(size >> 20),
             found.load() ? "not all zero: uploaded" : "all zero: not uploaded, a new resource holds zeros",
             (double)(work_clock() - t0) / 1e6, (unsigned long long)(untouched >> 20));
    return !found.load();
}

/// A texture of its own brought up to date with guest memory: uploaded when new, when the CPU wrote its storage since, or when a
/// virtual pool's pages under it were mapped elsewhere. false: the ring had no room
bool tex_refresh(Tex* x) {
    const uint32_t gen = memory_generation();
    bool stale = !x->uploaded;
    // (a generation's check is kept only once it passed: an upload that fails leaves it unadvanced, so the next draw in the
    // same generation tries again rather than taking the old resource as current)
    if (!stale && x->checked_gen != gen) {
        if (storage_written_since(x->gpu, x->L.size, x->upload_gen))
            stale = true;
        else
            x->checked_gen = gen;
    }
    if (!stale && x->mapping) {   // (a virtual pool's pages mapped elsewhere since: other memory at its address)
        const uint32_t vg = vmap_generation();
        if (vg != x->vmap_seen) {
            if (storage_mapping(x->gpu, x->L.size) != x->mapping)
                stale = true;
            else
                x->vmap_seen = vg;
        }
    }
    if (!stale) return true;
    if (x->zeros && (x->zeros_over = x->zeros_over || !storage_all_zero(x->gpu, x->L.size)) && !tex_whole(x)) return false;
    // (a new committed one of all-zero storage: the resource is zero already. The 12288 x 12288 D16 shadow map's 288 MB, fresh
    // and zero, are more than the upload ring holds. One placed in a heap holds what was there before it: always written)
    if (!x->zeros && (x->uploaded || x->heap >= 0 || !storage_all_zero(x->gpu, x->L.size))) {
        if (x->astc_gpu && astc_has_room(*x)) {
            transition(x->res.get(), x->state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            if (!upload_astc(x)) return false;
        } else {
            transition(x->res.get(), x->state, D3D12_RESOURCE_STATE_COPY_DEST);
            if (!upload_texels(x->res.get(), x->gpu, x->d, x->L, x->f, x->levels, x->layers, x->skip)) return false;
        }
    }
    x->uploaded = true;
    x->upload_gen = x->checked_gen = gen;
    x->mapping = storage_mapping(x->gpu, x->L.size);
    x->vmap_seen = vmap_generation();
    x->uploads++;
    st_uploads++;
    return true;
}

/// A render target the GPU only cleared takes what the CPU wrote into its storage since (the Vulkan back end's font caches)
void target_refresh(Target* rt, const nvn_tex* t, const SampleFormat& tf) {
    if (rt->drawn && rt->span.mem_hash && t->L.size == rt->size && std::max(1u, t->d.levels) == rt->levels) {   // (d3d_drawn_back.h)
        static int64_t moved = 0;
        const uint32_t gen = memory_generation();
        if (moved_in(rt->span, gen, rt->size, [&](uint32_t since) { return storage_written_since(rt->gpu, rt->size, since); },
                     [&](std::vector<uint8_t>& now) { return host->gpu_read(rt->gpu, now.data(), now.size()); },
                     [&] {
                         target_state(rt, D3D12_RESOURCE_STATE_COPY_DEST);
                         return upload_texels(rt->res.get(), t->gpu, t->d, t->L, tf, rt->levels, res_layers(desc_of(rt->res.get())));
                     })) {
            rt->upload_gen = gen, rt->writes++, st_uploads++;
            if (moved++ < 12 || moved % 200 == 0)
                logf("d3d12: the game moved %lld textures into memory the GPU had drawn: taken, the last %ux%u NVN %#x at %#llx", (long long)moved,
                     rt->d.width, rt->d.height, (unsigned)rt->d.format, (unsigned long long)rt->gpu);
        }
        return;
    }
    if (rt->drawn || rt->depth || !storage_written_since(t->gpu, t->L.size, rt->upload_gen)) return;
    target_state(rt, D3D12_RESOURCE_STATE_COPY_DEST);
    if (upload_texels(rt->res.get(), t->gpu, t->d, t->L, tf, 1, res_layers(desc_of(rt->res.get()))))
        rt->upload_gen = memory_generation(), rt->writes++;
    st_uploads++;
}

/// The view texture_srv makes of rt, levels [level0, level0 + *nlevels), when the draw whose tables are taken draws into rt
/// (draw_colour): a view over a level it draws into after others is cut to the levels before it (*nlevels, and `narrow`, the
/// view with those levels: its LOD still from level0, a read of a level before reads the same texels), and those levels alone
/// are moved; the drawn one stays in RENDER_TARGET for bind_targets. A view from the drawn level marks its slot: unbound when
/// the draw does not write it (it is left in kSampled and not bound), feedback when it does (no D3D12 state allows it)
const nvn_view* colour_view(const Target* rt, const nvn_view* v, uint32_t level0, uint32_t* nlevels, nvn_view* narrow) {
    DrawColour& c = draw_colour;
    bool cut = false;
    for (uint32_t i = 0; i < c.n; i++) {
        if (c.t[i] != rt) continue;
        const uint32_t drawn = c.level[i];
        if (drawn < level0 || drawn >= level0 + *nlevels) continue;   // (a level it does not sample: the chain's next)
        if (drawn > level0) *nlevels = drawn - level0, cut = true;
        else if (c.written >> i & 1) c.feedback |= (uint8_t)(1u << i);
        else c.unbound |= (uint8_t)(1u << i);
    }
    if (!cut) return v;
    *narrow = v ? *v : nvn_view{};
    narrow->set_levels = 1, narrow->base_level = (uint8_t)level0, narrow->nlevels = (uint8_t)*nlevels;
    return narrow;
}

void refused(const char* why, const nvn_tex* t, D3D12_SRV_DIMENSION dim) {
    st_refused++;
    // (each texture and reason once: one 4x4 texture took all of the lines of a tester's log, every frame)
    static std::vector<std::array<uint64_t, 2>> told;
    const std::array<uint64_t, 2> what{(uint64_t)t->gpu, (uint64_t)(uintptr_t)why * 16 + (uint64_t)dim};
    if (told.size() < 48 && std::find(told.begin(), told.end(), what) == told.end()) {
        told.push_back(what);
        logf("d3d12: a sampled texture (NVN format %#x, target %d, %ux%u at %#llx) is not sampled as dimension %d: %s", t->d.format,
             t->d.target, t->d.width, t->d.height, (unsigned long long)t->gpu, (int)dim, why);
    }
}

}  // namespace

void srv_memo_counts(int64_t out[2]) {
    out[0] = st_srv_memo, out[1] = st_srv_asked;
    st_srv_memo = st_srv_asked = 0;
}

namespace {
/// Whether a shader's plain 2D or cube view of t starts at a later layer, or is of a 3D texture (FlatCopy)
bool flat_wanted(const nvn_tex* t, const nvn_view* v, D3D12_SRV_DIMENSION dim) {
    if (dim != D3D12_SRV_DIMENSION_TEXTURE2D && dim != D3D12_SRV_DIMENSION_TEXTURECUBE) return false;
    return (v && v->set_layers && v->min_layer) || (t->d.target == NVN_TEXTURE_TARGET_3D && dim == D3D12_SRV_DIMENSION_TEXTURE2D);
}

/// (replay_mu) That view, through a copy of the layer or the first slice, made again when `writes` moved since the last one. res is rt's, or
/// x's. false: none could be made
bool flat_srv(ID3D12Resource* res, Target* rt, Tex* x, uint64_t writes, std::vector<std::unique_ptr<FlatCopy>>& flats, DXGI_FORMAT format,
              UINT map, const nvn_view* v, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    constexpr size_t kFlats = 8;
    const D3D12_RESOURCE_DESC rd = desc_of(res);
    const bool volume = rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    if ((!volume && rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) || rd.SampleDesc.Count > 1) return false;
    const uint32_t layers = res_layers(rd), layer = volume ? 0 : std::min<uint32_t>(v && v->set_layers ? v->min_layer : 0, layers - 1);
    const uint32_t w = (uint32_t)rd.Width, h = rd.Height, n = dim == D3D12_SRV_DIMENSION_TEXTURECUBE ? 6 : 1;
    if (layer + n > layers) return false;
    const bool bc = (rd.Format >= DXGI_FORMAT_BC1_TYPELESS && rd.Format <= DXGI_FORMAT_BC5_SNORM) ||
                    (rd.Format >= DXGI_FORMAT_BC6H_TYPELESS && rd.Format <= DXGI_FORMAT_BC7_UNORM_SRGB);
    FlatCopy* f = nullptr;
    for (const auto& e : flats)
        if (e->w == w && e->h == h && e->layer == layer && e->layers == n) f = e.get();   // (its format and levels are the texture's for good)
    if (!f) {
        static uint64_t no_room = ~0ull;   // (the present it was last refused at: not asked again in it)
        if (flats.size() >= kFlats || no_room == targets_now) return false;
        D3D12_RESOURCE_DESC fd = rd;
        fd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, fd.DepthOrArraySize = (UINT16)n, fd.Alignment = 0;
        fd.Flags = D3D12_RESOURCE_FLAG_NONE, fd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        const uint64_t takes = allocation_of(fd).SizeInBytes;
        if (takes == ~0ull || !memory_room(takes, "a copy of one layer")) return no_room = targets_now, false;
        auto made = std::make_unique<FlatCopy>();
        made->w = w, made->h = h, made->layer = layer, made->layers = n;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &fd, made->state, nullptr, IID_PPV_ARGS(made->res.put())),
                       "CreateCommittedResource (a copy of one layer)"))
            return false;
        name_object(made->res.get(), "a copy of layer %u, %ux%u", layer, w, h);
        static int told;
        if (told++ < 16)
            logf("d3d12: a shader samples %s of a texture (DXGI format %d, %ux%u, %u levels) as a plain %s: through a copy of %llu KB",
                 volume ? "the first slice" : layer ? "a later layer" : "what it writes", (int)rd.Format, w, h, (unsigned)rd.MipLevels,
                 n > 1 ? "cube" : "2D one", (unsigned long long)takes >> 10);
        flats.push_back(std::move(made));
        f = flats.back().get();
    }
    if (f->of != res || f->at != writes) {
        ID3D12GraphicsCommandList* c = cmd();
        if (!c) return false;
        transition(f->res.get(), f->state, D3D12_RESOURCE_STATE_COPY_DEST);
        const uint32_t levels = std::max<uint32_t>(1, rd.MipLevels);
        for (uint32_t m = 0; m < levels; m++) {
            // (the level's state as it was: the same op may have it bound)
            const D3D12_RESOURCE_STATES was = rt ? rt->level_states[std::min<size_t>(m, rt->level_states.size() - 1)] : x->state;
            if (rt) target_level_state(rt, m, 1, D3D12_RESOURCE_STATE_COPY_SOURCE);
            else transition(res, x->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION to{}, from{};
            to.pResource = f->res.get(), to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            from.pResource = res, from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            const auto side = [&](uint32_t s) { return bc ? (std::max(1u, s >> m) + 3) & ~3u : std::max(1u, s >> m); };   // (whole blocks)
            const D3D12_BOX slice{0, 0, 0, side(w), side(h), 1};
            for (uint32_t k = 0; k < n; k++) {
                to.SubresourceIndex = m + k * levels, from.SubresourceIndex = m + (layer + k) * levels;
                c->CopyTextureRegion(&to, 0, 0, 0, &from, volume ? &slice : nullptr);
            }
            if (rt) target_level_state(rt, m, 1, was);
        }
        if (x) transition(res, x->state, kSampled);
        list_copied();
        f->of = res, f->at = writes;
    }
    transition(f->res.get(), f->state, kSampled);
    nvn_view one{};
    if (v) one = *v;
    one.set_layers = 0;
    if (volume) {   // (one level, as the Vulkan back end's)
        one.base_level = one.set_levels ? one.base_level : 0;
        one.set_levels = 1, one.nlevels = 1;
    }
    return make_srv(f->res.get(), format, map, &one, dim, at, &f->srvs);
}

/// A texture to clear to ones, one level, its RTV at `view`
HRESULT ones_texture(ID3D12Device* d, D3D12_CPU_DESCRIPTOR_HANDLE view, DXGI_FORMAT format, UINT w, UINT h, UINT16 layers, ID3D12Resource** out) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w, rd.Height = h, rd.DepthOrArraySize = layers, rd.MipLevels = 1;
    rd.Format = format;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE cv{};
    cv.Format = rd.Format;
    for (float& c : cv.Color) c = 1.0f;
    const HRESULT hr = d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv, IID_PPV_ARGS(out));
    if (FAILED(hr)) return hr;
    D3D12_RENDER_TARGET_VIEW_DESC v{};
    v.Format = rd.Format;
    v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
    v.Texture2DArray.ArraySize = layers;
    d->CreateRenderTargetView(*out, &v, view);
    return S_OK;
}

/// A view of a texture of ones for t, its channels by `map`. One as large as t where a plain 2D texture is read (d3d_light_whole.h
/// ones_size): a texel past its edge reads 0, whatever the view says. Else, and with no memory for it, one texel in each of six layers,
/// which every shape a depth map is sampled in fits. false: there is none
bool ones_srv(const nvn_tex* t, bool compared, UINT map, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    struct Ones {
        Ref<ID3D12Resource> res;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        SrvCache srvs;
    };
    static std::map<OnesSize, Ones> all;   // (the smallest key is the six layers'; one there was no room for is not tried again)
    const auto view = [&](const OnesSize& k) {
        // (a comparison sampler takes no R8)
        const DXGI_FORMAT format = !k.w ? DXGI_FORMAT_R32_FLOAT : k.compared ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
        auto it = all.find(k);
        if (it == all.end()) {
            ID3D12GraphicsCommandList* c = cmd();
            if (!c) return false;
            it = all.try_emplace(k).first;
            D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
            if (rtv_heap.alloc(&rtv) && SUCCEEDED(ones_texture(dev.dev.get(), rtv, format, std::max(1u, k.w), std::max(1u, k.h), k.w ? 1 : 6, it->second.res.put()))) {
                const float ones[4] = {1, 1, 1, 1};
                c->ClearRenderTargetView(rtv, ones, 0, nullptr);
            } else {
                logf("d3d12: no texture of ones of %ux%u: what reads one by its texels reads 0", k.w, k.h);
            }
        }
        Ones& o = it->second;
        if (!o.res) return false;
        transition(o.res.get(), o.state, kSampled);
        return make_srv(o.res.get(), format, map, nullptr, dim, at, &o.srvs);
    };
    const OnesSize own = dim == D3D12_SRV_DIMENSION_TEXTURE2D ? ones_size(t->d.width, t->d.height, compared) : OnesSize{};
    return (own.w && (all.size() < 12 || all.count(own)) && view(own)) || view(OnesSize{});
}

/// (texture_srv) The view of an image the light is multiplied by that is not there: ones (d3d_light_whole.h). false: not such a one, or
/// the CPU wrote there since
bool light_whole_srv(const nvn_tex* t, const SampleFormat& f, UINT map, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    static const bool on = env_int("RX_D3D12_LIGHT_WHOLE", 1) != 0;
    uint32_t since = 0;
    if (!on || is_integer(f.view) || !light_whole.holds(light_image(t), &since) || storage_written_since(t->gpu, t->L.size, since)) return false;
    if (!ones_srv(t, false, light_map(t->d.format == NVN_FORMAT_R8, map), dim, at)) return false;
    static uint64_t n = 0;
    if (++n <= 8 || n % 20000 == 0)
        logf("d3d12: an image the light is multiplied by (NVN format %#x, %ux%u at %#llx) is not there: it reads as all of the light, not "
             "none (RX_D3D12_LIGHT_WHOLE; %llu so far)", t->d.format, t->d.width, t->d.height, (unsigned long long)t->gpu, (unsigned long long)n);
    return true;
}

// doc: docs/d3d12.md#813-a-depth-texture-with-no-picture
/// (texture_srv) The view of a depth texture whose picture is not there: the farthest depth (d3d_depth_far.h). false: not a depth
/// texture's depth, or the game's farthest is not known to be 1
bool depth_far_srv(const nvn_tex* t, DXGI_FORMAT view, UINT map, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    static const bool on = env_int("RX_D3D12_DEPTH_FAR", 1) != 0;
    if (!on || !depth_far.one()) return false;
    bool depth = false, stencil = false;
    dxgi_format(t->d.format, &depth, &stencil);
    if (!depth || !(view == DXGI_FORMAT_R32_FLOAT || view == DXGI_FORMAT_R16_UNORM || view == DXGI_FORMAT_R24_UNORM_X8_TYPELESS ||
                    view == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS))
        return false;
    if (!ones_srv(t, true, map, dim, at)) return false;
    static uint64_t n = 0;
    if (++n <= 8 || n % 20000 == 0)
        logf("d3d12: a depth texture (NVN format %#x, %ux%u at %#llx) has no picture: it reads as the farthest depth, not the nearest "
             "(RX_D3D12_DEPTH_FAR; %llu so far)", t->d.format, t->d.width, t->d.height, (unsigned long long)t->gpu, (unsigned long long)n);
    return true;
}
}  // namespace

namespace {
/// The levels a pass drew of a compressed texture's blocks copied into it: the rest of it holds what guest memory does. D3D12 copies
/// between a compressed format and an integer one of a block's bytes, a texel a block
void copy_blocks(ID3D12GraphicsCommandList* c, ID3D12Resource* from, uint32_t from_levels, ID3D12Resource* to, uint32_t to_levels, uint32_t drawn,
                 uint32_t w, uint32_t h, uint32_t depth, uint32_t layers) {
    for (uint32_t m = 0; m < std::min(from_levels, to_levels); m++) {
        uint32_t bw = 0, bh = 0;
        if (!(drawn >> m & 1) || !blocks_level(w, h, m, &bw, &bh)) continue;
        for (uint32_t a = 0; a < layers; a++) {
            D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
            dst.pResource = to, dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, dst.SubresourceIndex = m + a * to_levels;
            src.pResource = from, src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, src.SubresourceIndex = m + a * from_levels;
            const D3D12_BOX box{0, 0, 0, bw, bh, std::max(1u, depth >> m)};
            c->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
        }
    }
}

/// (replay_mu) A compressed texture whose blocks were drawn into y since it last had them: they are copied into its own. Its
/// texture; null: there was no room for it
Tex* blocks_take(Target* y, const nvn_tex* t, const SampleFormat& f, std::unique_ptr<Tex>& slot) {
    Tex* const x = slot ? slot.get() : tex_make(t, f, slot, true);
    if (!x || !x->res || ((x->zeros || x->skip) && !tex_whole(x)) || !tex_refresh(x)) return nullptr;
    ID3D12GraphicsCommandList* const c = cmd();
    if (!c) return nullptr;
    const bool volume = t->d.target == NVN_TEXTURE_TARGET_3D;
    target_state(y, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(x->res.get(), x->state, D3D12_RESOURCE_STATE_COPY_DEST);
    copy_blocks(c, y->res.get(), y->levels, x->res.get(), x->levels, y->block_levels, t->d.width, t->d.height, volume ? t->d.depth : 1,
                volume ? 1 : std::min(x->layers, target_slices(y->d)));
    list_copied();
    x->gpu_wrote = ++use_count;
    x->upload_gen = x->checked_gen = memory_generation();
    y->blocks_taken = y->writes;
    return x;
}

// doc: docs/d3d12.md#816-texture-packs
/// (texture_srv, for a draw) An SRV at `at` of the texture pack's image that stands for x, for a view of the whole of it in a format 8
/// bits a channel stand for: the game's swizzle, but no swap of R and B, which is for how the game's own texels are held. false: none,
/// or its image is not on the GPU yet; the game's own is sampled then
bool pack_srv(Tex* x, const nvn_tex* t, const nvn_view* v, SampleFormat vf, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    if (x->gpu_wrote) {   // (the GPU's content)
        pack_let_go(x->pack);
        return false;
    }
    if (t->d.target != NVN_TEXTURE_TARGET_2D && t->d.target != NVN_TEXTURE_TARGET_2D_ARRAY) return false;
    if (dim != D3D12_SRV_DIMENSION_TEXTURE2D && dim != D3D12_SRV_DIMENSION_TEXTURE2DARRAY) return false;
    const bool whole = (!v || !v->set_levels || (!v->base_level && (!v->nlevels || v->nlevels >= x->levels + x->skip))) && (!v || !v->set_layers || !v->min_layer);
    const packs::PackFormat is = packs::pack_format(x->f.view, x->f.alpha_one), as = packs::pack_format(vf.view, vf.alpha_one);
    if (x->layers != 1 || t->d.samples > 1 || !whole || !as.kind) return false;
    SrvCache* views = nullptr;
    int held = 0;
    ID3D12Resource* const res =
        pack_image(x->pack, {x->gpu, x->L.size, x->uploads, is.kind, is.channels, t->d.width, t->d.height, (int)t->d.format}, &views, &held);
    if (!res) return false;
    vf.swap_rb = false;
    return make_srv(res, packs::view_format((packs::Held)held, as.kind == 2), packs::pack_mapping(mapping(t->d, v, vf), as.channels), nullptr, dim, at, views);
}
}  // namespace

bool texture_srv(const nvn_tex* t, const nvn_view* v, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at, int id,
                 uint32_t version, bool drawn) {
    if (!t || !t->gpu || t->d.target == NVN_TEXTURE_TARGET_BUFFER || dev.lost) return false;
    if (t->d.format == NVN_FORMAT_RGB9E5F) {   // (what a shader stored as RGB9E5 is kept in an R11G11B10F target: texture_uav)
        nvn_tex kept = *t;
        kept.d.format = NVN_FORMAT_R11G11B10F;
        if (Target* rt = target_sampled(&kept, family(DXGI_FORMAT_R11G11B10_FLOAT))) {
            if (!rt->e5 || !(rt->castable || (rt->ints && rt->ints->e5))) return texture_srv(&kept, v, dim, at);   // (floats stored there: as R11G11B10F)
            if (!rt->castable) {   // (its bits in an image of that format, one level of one layer: ints_settle)
                target_level_state(rt, 0, 1, kSampled);
                IntImage& x = *rt->ints;
                if (x.e5_state != kSampled)
                    if (ID3D12GraphicsCommandList* c = cmd()) int_image_state(c, x.e5.get(), x.e5_state, kSampled);
                nvn_view whole{};
                if (v) whole = *v;
                whole.set_levels = 1, whole.base_level = 0, whole.nlevels = 1;
                if (make_srv(x.e5.get(), DXGI_FORMAT_R9G9B9E5_SHAREDEXP, mapping(t->d, v, sample_format(t->d.format)), &whole, dim, at,
                             &x.srvs))
                    return true;
                refused("a render target's integers there, as RGB9E5", t, dim);
                return false;
            }
            // (RGB9E5 bits a shader stored as integers: sampled as RGB9E5, through its castable view)
            uint32_t level0, nlevels;
            view_levels(rt->levels, v, &level0, &nlevels);
            nvn_view narrow;
            const nvn_view* sv = colour_view(rt, v, level0, &nlevels, &narrow);
            target_level_state(rt, level0, nlevels, kSampled);
            if (make_srv(rt->res.get(), DXGI_FORMAT_R9G9B9E5_SHAREDEXP, mapping(t->d, v, sample_format(t->d.format)), sv, dim, at,
                         &rt->srvs))
                return true;
            refused("a render target there, as RGB9E5", t, dim);
            return false;
        }
    }
    // (RX_D3D12_MEMOS & 4) what the id found while its registration and what was found stand: the slot's formats, mapping and
    // target or texture, its key and tex_found's slot not looked at
    SrvMemo* memo = nullptr;
    if (id >= 0 && memos_now.load(std::memory_order_relaxed) & 4) {
        if (!srv_memo) srv_memo.reset(new SrvMemo[kSrvMemo]);
        memo = &srv_memo[id & (kSrvMemo - 1)];
        st_srv_asked++;
    }
    const bool hit = memo && memo->id == id && memo->version == version && memo->gen == found_gen;
    SampleFormat tf, vf;
    UINT map = 0;
    Key key{};   // (a miss's: a hit is known, its texture or target in hand)
    TexFound* found = nullptr;
    bool known = true;
    Target* rt = nullptr;
    if (hit) {
        st_srv_memo++;
        tf = memo->tf, vf = memo->vf, map = memo->map, known = true, rt = memo->rt;
    } else {
        tf = sample_format(t->d.format);
        if (tf.view == DXGI_FORMAT_UNKNOWN) {
            static uint8_t seen[256];
            if (t->d.format >= 0 && t->d.format < 256 && seen[t->d.format]++ < 1)
                logf("d3d12: NVN format %#x has no DXGI format here: its textures are not sampled", t->d.format);
            st_refused++;
            return false;
        }
        // (a view in another format of the family: that format; one outside it, the texture's own)
        vf = v && v->set_format ? sample_format(v->format) : tf;
        if (vf.view == DXGI_FORMAT_UNKNOWN || family(vf.view) != tf.res) vf = tf;
        map = mapping(t->d, v, vf);
        key = key_of(t, tf.res);
        found = &tex_found[KeyHash{}(key) & (kTexFound - 1)];
        known = found->gen == found_gen && found->key == key;
        rt = known ? found->rt : target_sampled(t, tf.res);
    }
    // (kept for the id once tex_found keeps it: what it found stands until found_gen moves)
    const auto remember = [&](Target* r, Tex* x) {
        if (memo && !hit) *memo = {id, version, found_gen, tf, vf, map, r, x};
    };
    if (known && rt) rt->used_present = targets_now;   // (target_sampled's mark of a use)
    if (rt) {
        if (!known) {   // (the only target at its address: no other is newer)
            const auto it = targets.find(t->gpu);
            if (it != targets.end() && it->second.size() == 1) *found = {key, nullptr, rt, found_gen}, remember(rt, nullptr);
        } else {
            remember(rt, nullptr);
        }
        target_refresh(rt, t, tf);
        if (flat_wanted(t, v, dim) && flat_srv(rt->res.get(), rt, nullptr, rt->writes, rt->flats, vf.view, map, v, dim, at)) return true;
        uint32_t level0, nlevels;   // (only the levels it samples: another may be drawn into meanwhile, the next of a chain)
        view_levels(rt->levels, v, &level0, &nlevels);
        // (the level the draw writes: a copy of it, with room for one)
        static const int feed_most = std::max(0, env_int("RX_D3D12_FEEDBACK_COPY", 0));
        if (feed_most && dim == D3D12_SRV_DIMENSION_TEXTURE2D && t->d.target != NVN_TEXTURE_TARGET_3D && feeds_back(draw_colour, rt, level0) &&
            flat_srv(rt->res.get(), rt, nullptr, rt->feed.of(rt->writes, targets_now, feed_most), rt->flats, vf.view, map, v, dim, at))
            return draw_colour.copied = true;
        nvn_view narrow;   // (a colour target the draw draws into: the levels before the one it draws, colour_view)
        const nvn_view* sv = colour_view(rt, v, level0, &nlevels, &narrow);
        // (the level the draw tests depth against: bound read-only for it, bind_targets, in DEPTH_READ as well)
        const bool own_depth = rt == draw_depth && level0 <= draw_depth_level && draw_depth_level < level0 + nlevels;
        if (own_depth) draw_depth_sampled = true;
        target_level_state(rt, level0, nlevels, own_depth ? kDepthSampled : kSampled);
        if (make_srv(rt->res.get(), vf.view, map, sv, dim, at, &rt->srvs)) return true;
        refused("a render target there", t, dim);
        return false;
    }
    Tex* x = hit ? memo->tex : known ? found->tex : nullptr;
    if (x && !hit) remember(nullptr, x);
    if (!x) {
        bool alone = true;   // (no render target at its address)
        if (const auto it = targets.find(t->gpu); it != targets.end() && !it->second.empty()) {
            // (render targets of other shapes hold its storage: it reads as zero, as the Vulkan back end's, until the CPU writes
            // it or the GPU copies into it after them: the movie's luma, in the virtual pool the title menu draws its labels in)
            alone = false;
            Target* newest = nullptr;
            for (const auto& y : it->second)
                if (!newest || y->used > newest->used) newest = y.get();
            const bool blocks = newest->block_levels && newest->d.width == blocks_along(t->d.width) && newest->d.height == blocks_along(t->d.height) &&
                                draws_blocks((int)t->d.format, (int)newest->d.format);
            if (blocks && newest->writes != newest->blocks_taken && !blocks_take(newest, t, tf, sampled[key])) return false;
            const auto had = sampled.find(key);
            const bool copied_since = had != sampled.end() && had->second && had->second->gpu_wrote &&
                                      (blocks || had->second->gpu_wrote > newest->used);
            if (!copied_since && !storage_written_since(t->gpu, t->L.size, newest->upload_gen)) {
                if (depth_far_srv(t, vf.view, map, dim, at) || light_whole_srv(t, vf, map, dim, at)) return true;
                refused("render targets of another shape or format there", t, dim);
                return false;
            }
        }
        auto& slot = sampled[key];
        uint32_t since = 0;   // (its depth target went: its storage has none of what was drawn, and reads as zero)
        if (alone && depth_far.missing(t->gpu, &since) && !(slot && slot->gpu_wrote) && !storage_written_since(t->gpu, t->L.size, since) &&
            depth_far_srv(t, vf.view, map, dim, at))
            return true;
        if (alone && !(slot && slot->gpu_wrote) && light_whole_srv(t, vf, map, dim, at)) return true;
        x = slot ? slot.get() : tex_make(t, tf, slot);
        if (x && alone) *found = {key, x, nullptr, found_gen}, remember(nullptr, x);
    }
    if (!x || !x->res) return false;
    tex_used(x);
    if (x->skip) stand_in_grow(x);
    if (!tex_refresh(x)) return false;
    if (drawn && packs_on() && pack_srv(x, t, v, vf, dim, at)) return true;
    transition(x->res.get(), x->state, kSampled);
    if (!x->skip && flat_wanted(t, v, dim) &&
        flat_srv(x->res.get(), nullptr, x, x->gpu_wrote + x->upload_gen * 0x9e3779b97f4a7c15ull, x->flats, vf.view, map, v, dim, at))
        return true;
    nvn_view less;
    if (make_srv(x->res.get(), vf.view, map, stand_in_view(*x, v, &less), dim, at, &x->srvs)) return true;
    refused("its shape", t, dim);
    return false;
}

bool texture_uav(const nvn_tex* t, const nvn_view* v, const ImageUse& u, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    if (!t || !t->gpu || t->d.target == NVN_TEXTURE_TARGET_BUFFER || dev.lost) return false;
    // (D3D12 has no RGB9E5 UAV: a storage image of it is kept as R11G11B10F, as the Vulkan back end keeps it in a B10G11R11 image
    // (gpu/vk/vk_draw.cpp upscale_stub): the gameplay upscale network's input, which the pass before it stores as RGB9E5 over the
    // scene's R11G11B10F target. What samples it as RGB9E5 then reads that, texture_srv)
    // (one a shader stores integers to, its RGB9E5 bits packed: as R32_UINT through the R11G11B10F target's castable view, sampled
    // back as RGB9E5 by texture_srv)
    nvn_tex kept;
    const bool e5_bits = t->d.format == NVN_FORMAT_RGB9E5F && (u.integer || u.as == DXGI_FORMAT_R32_UINT);
    if (t->d.format == NVN_FORMAT_RGB9E5F && (u.as == DXGI_FORMAT_UNKNOWN || e5_bits)) {
        kept = *t;
        kept.d.format = NVN_FORMAT_R11G11B10F;
        t = &kept;
    }
    const SampleFormat tf = sample_format(t->d.format);
    SampleFormat vf = v && v->set_format ? sample_format(v->format) : tf;
    if (vf.view == DXGI_FORMAT_UNKNOWN || family(vf.view) != tf.res) vf = tf;
    // (the shader's own format when it names one; else the view's, as integers when the shader reads integers)
    DXGI_FORMAT f = u.as != DXGI_FORMAT_UNKNOWN ? u.as : uav_format(vf.view);
    if (u.as == DXGI_FORMAT_UNKNOWN && u.integer && f != DXGI_FORMAT_UNKNOWN && !is_integer(f)) f = integer_of(tf.res);
    // (an RGBA8 image through the game's R32UI view: whole texels, not a byte of each)
    const bool view_u32 = u.as == DXGI_FORMAT_UNKNOWN && u.integer && v && v->set_format && v->format == NVN_FORMAT_R32UI;
    if (e5_bits || (view_u32 && castable_family(tf.res))) f = DXGI_FORMAT_R32_UINT;
    // (32-bit integers into a target of another format of 32 bits: through its castable R32_UINT view, target_for)
    const bool cast_u32 = f == DXGI_FORMAT_R32_UINT && family(f) != tf.res && castable_family(tf.res);
    const uint32_t sup = uav_support(f);
    if (dev.lost) return false;
    const uint32_t layer0 = v && v->set_layers ? v->min_layer : 0;
    const char* why = nullptr;
    if (tf.view == DXGI_FORMAT_UNKNOWN || tf.depth || tf.astc || tf.widen || tf.swap_rb) why = "its format";
    else if (!cast_u32 && (f == DXGI_FORMAT_UNKNOWN || family(f) != tf.res))
        why = "the shader's image format is not of its format's family";
    else if (!(sup & kUavView) || (u.written && !(sup & kUavStore)) || (u.read && !(sup & kUavLoad)))
        why = "no typed UAV of that format here";
    else if (u.dim != D3D12_UAV_DIMENSION_TEXTURE2D && u.dim != D3D12_UAV_DIMENSION_TEXTURE2DARRAY &&
             u.dim != D3D12_UAV_DIMENSION_TEXTURE3D)
        why = "a dimension other than 2D or 3D";
    else if ((u.dim == D3D12_UAV_DIMENSION_TEXTURE3D) != (t->d.target == NVN_TEXTURE_TARGET_3D))
        why = "a 3D image of a texture that is not 3D, or the reverse";
    else if (u.dim == D3D12_UAV_DIMENSION_TEXTURE2D && layer0) why = "a 2D view of a later layer";
    else if (std::max(t->d.samples, 1) > 1) why = "multisampled";
    const uint32_t level = v && v->set_levels ? v->base_level : 0;   // (the view's first level: the one stored to)
    Target* x = nullptr;
    bool fresh = false;
    if (!why) {
        x = target_sampled(t, tf.res);
        if (!x) {
            const size_t before = n_targets;
            x = target_for(t);
            fresh = x && n_targets != before;
        }
        if (!x) why = "no render target of it", light_unmade(t);
        else if (!x->uav) why = "its render target has no unordered access";
        else if (cast_u32 && !x->castable && (level || u.dim != D3D12_UAV_DIMENSION_TEXTURE2D || target_slices(x->d) != 1))
            why = "32-bit integers into another format, a later level or layer, and its render target is not castable";
        else if (level >= x->levels) why = "a level past its render target's";
    }
    if (why) {
        static int logged;
        if (logged++ < 32)
            logf("d3d12: a storage image (NVN format %#x, target %d, %ux%u at %#llx; the shader's format %d, dimension %d) is not "
                 "bound: %s", t->d.format, t->d.target, t->d.width, t->d.height, (unsigned long long)t->gpu, (int)f, (int)u.dim, why);
        st_refused++;
        return false;
    }
    // (a new one the shader loads from, or one only cleared that the CPU wrote since: guest memory's texels first)
    if (fresh && u.read) {
        target_state(x, D3D12_RESOURCE_STATE_COPY_DEST);
        if (upload_texels(x->res.get(), t->gpu, t->d, t->L, tf, 1, res_layers(desc_of(x->res.get()))))
            x->upload_gen = memory_generation();
        st_uploads++;
    } else {
        target_refresh(x, t, tf);
    }
    if (cast_u32 && !x->castable) {   // (through the integer image beside it: d3d_int_image.h)
        if (!ints_for(x)) return st_refused++, false;
        if (!x->ints_new) {   // (its texels first: those the shader reads or leaves alone. Its state as it was: the same op may sample it)
            const D3D12_RESOURCE_STATES was = x->level_states[0];
            target_level_state(x, 0, 1, D3D12_RESOURCE_STATE_COPY_SOURCE);
            if (ID3D12GraphicsCommandList* c = cmd()) int_image_take(c, *x->ints, x->res.get()), list_copied();
            target_level_state(x, 0, 1, was);
        }
        if (ID3D12GraphicsCommandList* c = cmd())
            int_image_state(c, x->ints->ints.get(), x->ints->ints_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (u.written) {
            x->ints_new = true, x->ints_op = ops_done;
            x->drawn = true, x->used = ++use_count, x->e5 = e5_bits, x->written_present = targets_now, x->writes++, target_drew(x);
        }
        D3D12_UNORDERED_ACCESS_VIEW_DESC id{};
        id.Format = DXGI_FORMAT_R32_UINT, id.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        view_uav(x->ints->ints.get(), nullptr, &id, at);
        return true;
    }
    target_level_state(x, level, 1, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);   // (its level only: a chain samples the one before)
    if (u.written) x->drawn = true, x->used = ++use_count, x->e5 = e5_bits, x->written_present = targets_now, x->writes++, target_drew(x);
    const D3D12_RESOURCE_DESC rd = desc_of(x->res.get());
    const uint32_t layers = res_layers(rd);
    const uint32_t first = std::min(layer0, layers - 1);
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = f;
    if (u.dim == D3D12_UAV_DIMENSION_TEXTURE3D) {   // (all its slices at that level)
        if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE3D) return false;
        d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        d.Texture3D.MipSlice = level;
        d.Texture3D.WSize = std::max(1u, (uint32_t)rd.DepthOrArraySize >> level);
    } else if (u.dim == D3D12_UAV_DIMENSION_TEXTURE2D) {   // (the first layer: as make_srv's 2D views)
        d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        d.Texture2D.MipSlice = level;
    } else {
        d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        d.Texture2DArray.MipSlice = level;
        d.Texture2DArray.FirstArraySlice = first;
        d.Texture2DArray.ArraySize =
            std::clamp<uint32_t>(v && v->set_layers && v->nlayers ? v->nlayers : layers - first, 1, layers - first);
    }
    view_uav(x->res.get(), nullptr, &d, at);
    return true;
}

bool depth_srv(Target* t, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    if (!t || !t->depth || !t->res || std::max(t->d.samples, 1) != 1 || dev.lost) return false;
    const SampleFormat tf = sample_format(t->d.format);
    if (tf.view == DXGI_FORMAT_UNKNOWN || !tf.depth) return false;
    nvn_view first{};   // (its first level and layer)
    first.set_levels = 1, first.base_level = 0, first.nlevels = 1;
    first.set_layers = 1, first.min_layer = 0, first.nlayers = 1;
    target_level_state(t, 0, 1, kSampled);
    t->used_present = targets_now;
    return make_srv(t->res.get(), tf.view, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, &first, D3D12_SRV_DIMENSION_TEXTURE2D, at,
                    &t->srvs);
}

bool target_live(uint64_t gpu, const Target* t) {
    const auto it = targets.find(gpu);
    if (it == targets.end()) return false;
    for (const auto& x : it->second)
        if (x.get() == t) return true;
    return false;
}

// ---------------------------------------------------------------- the op stream's texture copies

namespace {

std::atomic<int64_t> st_copies{0}, st_copies_skipped{0};

/// A copy left out: counted, and the first few of each kind logged
void skipped(int kind, const char* why, const nvn_tex* t) {
    static int logged[9];
    st_copies_skipped++;
    if (kind < 0 || kind >= 9 || logged[kind]++ >= 4) return;
    logf("d3d12: a texture copy is left out: %s (NVN format %#x, target %d, %ux%u x%u at %#llx)", why, t ? t->d.format : 0,
         t ? t->d.target : 0, t ? t->d.width : 0, t ? t->d.height : 0, t ? t->L.layers : 0,
         (unsigned long long)(t ? t->gpu : 0));
}

/// One side of a copy: its level, layers (or a 3D texture's slices) and region in texels (gpu/vk/vk_xfer.cpp resolve)
struct Side {
    uint32_t level = 0, layer = 0, layers = 1;
    uint32_t x = 0, y = 0, z = 0, w = 0, h = 0, d = 1;
    uint32_t lw = 1, lh = 1;   // (the level's size)
    int bw = 1, bh = 1, bpb = 0;
    bool vol = false;
    uint32_t images() const { return vol ? d : layers; }
};

bool side_of(const nvn_tex* t, const nvn_view* v, const NVNcopyRegion& r, Side& s) {
    s.bpb = host->fmt_bpb(t->d.format, &s.bw, &s.bh);
    if (s.bpb <= 0 || s.bw <= 0 || s.bh <= 0 || r.xoffset < 0 || r.yoffset < 0 || r.zoffset < 0) return false;
    const nvn_texdesc& d = t->d;
    s.vol = d.target == NVN_TEXTURE_TARGET_3D;
    const bool one_d = d.target == NVN_TEXTURE_TARGET_1D || d.target == NVN_TEXTURE_TARGET_1D_ARRAY;
    s.level = v && v->set_levels ? v->base_level : 0;
    s.lw = std::max(1u, d.width >> s.level), s.lh = one_d ? 1 : std::max(1u, d.height >> s.level);
    const uint32_t ld = s.vol ? std::max(1u, d.depth >> s.level) : 1;
    s.x = (uint32_t)r.xoffset, s.y = (uint32_t)r.yoffset;
    if (s.x >= s.lw || s.y >= s.lh) return false;
    s.w = std::min<uint32_t>(r.width > 0 ? (uint32_t)r.width : s.lw - s.x, s.lw - s.x);
    s.h = std::min<uint32_t>(r.height > 0 ? (uint32_t)r.height : s.lh - s.y, s.lh - s.y);
    const uint32_t count = (uint32_t)std::max(1, r.depth);
    if (s.vol) {
        s.z = (uint32_t)r.zoffset;
        if (s.z >= ld) return false;
        s.d = std::min(count, ld - s.z), s.layer = 0, s.layers = 1;
    } else {
        const uint64_t first = (uint64_t)(v && v->set_layers ? v->min_layer : 0) + (uint64_t)r.zoffset;
        const uint32_t n = std::max(1u, t->L.layers);
        if (first >= n) return false;
        s.layer = (uint32_t)first, s.layers = std::min<uint32_t>(count, n - s.layer);
    }
    return s.w && s.h && !(s.x % (uint32_t)s.bw) && !(s.y % (uint32_t)s.bh);
}

/// The side's region in the resource that holds it, which may be smaller than the game's texture (d3d_scaled_copy.h); s then names
/// the resource's texels. false: it does not lie in it
bool side_held(Side& s, const D3D12_RESOURCE_DESC& rd) {
    const uint32_t pw = (uint32_t)std::max<UINT64>(1, rd.Width >> s.level), ph = std::max<UINT>(1, rd.Height >> s.level);
    // (a block-compressed level is held as whole blocks: no render target, and never smaller)
    if (s.bw > 1 || s.bh > 1) return s.x < pw && s.y < ph;
    if (!scaled_span(s.lw, pw, s.x, s.w) || !scaled_span(s.lh, ph, s.y, s.h)) return false;
    s.lw = pw, s.lh = ph;
    return !s.vol || s.z + s.d <= std::max<uint32_t>(1, rd.DepthOrArraySize >> s.level);
}

/// Whether a copy writes all of a texture of one level and one layer (a new one is not uploaded first)
bool writes_all(const nvn_tex* t, const Side& s) {
    return std::max(1u, t->d.levels) == 1 && std::max(1u, t->L.layers) == 1 && !s.vol && !s.x && !s.y && s.w == s.lw && s.h == s.lh;
}

/// (clear_texture) The region's layers, or a volume's slices, of its level, as a view of the target
nvn_view cleared_view(const nvn_p_clear_tex& c, const Side& s) {
    nvn_view v = c.has_view ? c.view : nvn_view{};
    v.set_levels = 1, v.base_level = (uint8_t)s.level, v.nlevels = 1;
    v.set_layers = 1, v.min_layer = (uint16_t)(s.vol ? s.z : s.layer), v.nlayers = (uint16_t)(s.vol ? s.d : s.layers);
    return v;
}

/// The resource that holds a texture's texels for a copy: the render target at its address of its size and format family, else
/// its texture of its own, made and brought up to date with guest memory (unless the copy writes all of it)
struct Held {
    ID3D12Resource* res = nullptr;
    Target* target = nullptr;
    Tex* tex = nullptr;
    SampleFormat f;
    D3D12_RESOURCE_DESC rd{};
    void state(D3D12_RESOURCE_STATES to) {
        if (target) target_state(target, to);
        else if (tex) transition(tex->res.get(), tex->state, to);
    }
    /// What the GPU wrote is its content: a render target counts as drawn, a texture of its own takes the CPU's writes into its
    /// storage only from now on
    void written() {
        if (target) {
            target->drawn = true, target->used = ++use_count, target->e5 = false, target->written_present = targets_now;
            target->writes++, target_drew(target);
        } else if (tex) {
            tex->gpu_wrote = ++use_count;
            tex->uploaded = true;   // (a copy of all of a new one: current with no upload, held_for's all)
            tex->upload_gen = tex->checked_gen = memory_generation();
            tex->mapping = storage_mapping(tex->gpu, tex->L.size), tex->vmap_seen = vmap_generation();
        }
    }
    UINT sub(const Side& s, uint32_t k) const {   // (the k-th image's subresource)
        return s.vol ? s.level : s.level + (s.layer + k) * rd.MipLevels;
    }
    /// The side's first n images alone from `from` to `to` (a copy within one resource: the rest stay in `from`, the state the
    /// back end keeps for the whole; they go back to it once copied)
    void images_state(const Side& s, uint32_t n, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) const {
        ID3D12GraphicsCommandList* c = cmd();
        if (!c || !n) return;
        std::vector<D3D12_RESOURCE_BARRIER> bs(n);
        for (uint32_t k = 0; k < n; k++) {
            bs[k].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bs[k].Transition.pResource = res;
            bs[k].Transition.Subresource = sub(s, k);
            bs[k].Transition.StateBefore = from, bs[k].Transition.StateAfter = to;
        }
        count_barriers(kBarrierTexture, n);
        c->ResourceBarrier(n, bs.data());
    }
};

bool held_for(const nvn_tex* t, bool all, Held& h) {
    h = Held{};
    h.f = sample_format(t->d.format);
    if (h.f.view == DXGI_FORMAT_UNKNOWN) return false;
    if (Target* rt = target_sampled(t, h.f.res)) {
        target_refresh(rt, t, h.f);
        h.target = rt, h.res = rt->res.get();
    } else {
        auto& slot = sampled[key_of(t, h.f.res)];
        Tex* x = slot ? slot.get() : tex_make(t, h.f, slot, true);
        if (!x || !x->res || ((x->zeros || x->skip) && !tex_whole(x))) return false;   // (a copy names its texels: at its own size)
        tex_used(x);
        // (a copy that writes all of a new one: not uploaded first. Current once the copy is recorded, Held::written; a copy
        // left out after this leaves it to be uploaded at its next use)
        if (!(all && !x->uploaded) && !tex_refresh(x)) return false;
        h.tex = x, h.res = x->res.get();
    }
    h.rd = desc_of(h.res);
    return true;
}

/// A copy that scales, or between texel sizes: a pass over the destination's region (scaled_copy.comp), as the Vulkan back end's
/// vkCmdBlitImage (gpu/vk/vk_xfer.cpp). One image of a 2D colour texture into another's; the destination is a render target from
/// here on, as any the GPU writes. Else why it is not made (null: made)
const char* scaled_copy(const nvn_p_copy_tt& p, const Side& s, const Side& d) {
    const SampleFormat sf = sample_format(p.src->d.format), df = sample_format(p.dst->d.format);
    const auto flat = [](const nvn_tex* t) {
        return t->d.target == NVN_TEXTURE_TARGET_2D || t->d.target == NVN_TEXTURE_TARGET_RECTANGLE || t->d.target == NVN_TEXTURE_TARGET_2D_ARRAY;
    };
    const auto colour = [](const Side& x, const SampleFormat& f) {
        return x.bw == 1 && x.bh == 1 && f.view != DXGI_FORMAT_UNKNOWN && !f.depth && !f.astc && !is_integer(f.view);
    };
    if (!flat(p.src) || !flat(p.dst) || s.layer || d.layer || std::min(s.layers, d.layers) != 1)
        return "a scaled texture copy other than of one 2D image (not made yet)";
    if (!colour(s, sf) || !colour(d, df)) return "a scaled texture copy of a format it does not take (not made yet)";
    if (std::max(p.src->d.samples, 1) > 1 || std::max(p.dst->d.samples, 1) > 1) return "a scaled copy of a multisampled texture";
    if (p.src->gpu == p.dst->gpu) return "a scaled copy within one texture";
    if (s.level >= (uint32_t)std::max(1, (int)p.src->d.levels) || d.level >= (uint32_t)std::max(1, (int)p.dst->d.levels))
        return "a scaled copy of a level its texture has not";
    // (a part of a texture that is no render target yet: what is around the part would be lost with the new one)
    if (!writes_all(p.dst, d) && !target_sampled(p.dst, df.res)) return "a scaled copy into a part of a texture that is no render target";
    static BuiltinPass* const pass =
        builtin_pass("a scaled texture copy (scaled_copy.comp)", SCALED_COPY_COMP_SPV, sizeof SCALED_COPY_COMP_SPV / 4, 1, 1);
    if (!pass) return "its pass does not translate";
    const auto image = [](uint32_t level) {   // (that level of the first layer, its channels as stored: a blit takes no swizzle)
        nvn_view v{};
        v.set_levels = 1, v.base_level = (uint8_t)level, v.nlevels = 1;
        v.set_layers = 1, v.min_layer = 0, v.nlayers = 1;
        v.set_swizzle = 1, v.swz[0] = NVN_TEXTURE_SWIZZLE_R, v.swz[1] = NVN_TEXTURE_SWIZZLE_G, v.swz[2] = NVN_TEXTURE_SWIZZLE_B,
        v.swz[3] = NVN_TEXTURE_SWIZZLE_A;
        return v;
    };
    const nvn_view sv = image(s.level), dv = image(d.level);
    const bool srgb = uav_format(df.view) != df.view;   // (its UAV is the UNORM one: the shader encodes)
    const ScaledPush push = scaled_push(s.x, s.y, s.w, s.h, s.lw, s.lh, d.x, d.y, d.w, d.h, srgb);
    D3D12_SAMPLER_DESC sampler{};
    // (32-bit floats are not filtered on every card)
    const bool wide = sf.res == DXGI_FORMAT_R32_TYPELESS || sf.res == DXGI_FORMAT_R32G32_TYPELESS ||
                      sf.res == DXGI_FORMAT_R32G32B32_TYPELESS || sf.res == DXGI_FORMAT_R32G32B32A32_TYPELESS;
    sampler.Filter = (p.flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT) && !wide ? D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT
                                                                          : D3D12_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1, sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER, sampler.MaxLOD = D3D12_FLOAT32_MAX;
    ImageUse use;
    use.written = true;
    const bool made = builtin_dispatch(
        pass,
        [&](const D3D12_CPU_DESCRIPTOR_HANDLE* at) {
            if (!texture_srv(p.src, &sv, D3D12_SRV_DIMENSION_TEXTURE2D, at[0], -1, 0) || !texture_uav(p.dst, &dv, use, at[1])) return false;
            const Target* t = target_sampled(p.dst, df.res);   // (one held smaller, RX_D3D12_MAX_RT_DIM_ALL: not its texels)
            return !t || desc_of(t->res.get()).Width == p.dst->d.width;
        },
        &sampler, &push, sizeof push, (d.w + 7) / 8, (d.h + 7) / 8);
    return made ? nullptr : "a scaled texture copy whose source or destination was refused";
}

}  // namespace

void copy_b2t(const nvn_p_copy_bt& p, int64_t stride) {
    const nvn_tex* t = p.tex;
    if (!t || !t->gpu || !p.buf || dev.lost) return;
    Side s;
    if (!side_of(t, p.has_view ? &p.view : nullptr, p.r, s)) return skipped(0, "a buffer-to-texture region outside its texture", t);
    const uint32_t wb = (s.w + s.bw - 1) / s.bw, hb = (s.h + s.bh - 1) / s.bh;
    const uint64_t packed = (uint64_t)wb * s.bpb, row = stride > 0 ? (uint64_t)stride : packed;
    if (row < packed) return skipped(1, "a buffer-to-texture copy's stride is shorter than its rows", t);
    Held h;
    if (!held_for(t, writes_all(t, s), h)) return skipped(2, "a buffer-to-texture copy into a texture there is none of", t);
    if (h.f.depth || (h.target && h.target->depth)) return skipped(3, "a buffer-to-texture copy into a depth texture", t);
    if (s.level >= h.rd.MipLevels || (!s.vol && s.layer + s.layers > h.rd.DepthOrArraySize))
        return skipped(4, "a buffer-to-texture copy into a level or layer its texture here has not", t);
    {   // (a buffer's texels are the game's size: into a target held smaller they do not fit, d3d_scaled_copy.h)
        Side at = s;
        if (!side_held(at, h.rd) || (s.bw == 1 && s.bh == 1 && (at.lw != s.lw || at.lh != s.lh)))
            return skipped(8, "a buffer-to-texture copy into a render target held smaller", t);
    }
    // (the rows as the resource holds them: ASTC decoded to RGBA8, 3 components widened to 4, else the blocks as they are)
    const uint32_t to = h.f.widen == 3 ? 4 : h.f.widen ? 16 : 0;
    const uint64_t out_row = h.f.astc ? (uint64_t)s.w * 4 : h.f.widen ? (uint64_t)wb * to : packed;
    const uint32_t out_rows = h.f.astc ? s.h : hb;
    const uint64_t pitch = (out_row + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(uint64_t)(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
    const uint64_t span = row * (hb - 1) + packed;
    std::vector<uint8_t> scratch, blocks, conv;
    h.state(D3D12_RESOURCE_STATE_COPY_DEST);
    for (uint32_t k = 0; k < s.images(); k++) {
        const uint8_t* src = guest_span(p.buf + (uint64_t)k * hb * row, span, span, scratch);
        const uint8_t* data = src;
        uint64_t data_row = row;
        if (h.f.astc) {
            blocks.resize((size_t)(packed * hb));
            for (uint32_t y = 0; y < hb; y++) std::memcpy(blocks.data() + y * packed, src + y * row, packed);
            conv.assign((size_t)s.w * s.h * 4, 0);
            Tegra::Texture::ASTC::DecompressSerial(std::span<const uint8_t>(blocks.data(), blocks.size()), s.w, s.h, 1,
                                                   (uint32_t)s.bw, (uint32_t)s.bh, std::span<uint8_t>(conv.data(), conv.size()));
            data = conv.data(), data_row = out_row;
        } else if (h.f.widen) {
            conv.assign((size_t)(out_row * hb), 0);
            for (uint32_t y = 0; y < hb; y++)
                for (uint32_t x = 0; x < wb; x++)
                    std::memcpy(conv.data() + y * out_row + (uint64_t)x * to, src + y * row + (uint64_t)x * h.f.widen, h.f.widen);
            data = conv.data(), data_row = out_row;
        }
        ID3D12Resource* buf = nullptr;
        uint64_t off = 0;
        uint8_t* q = ring_upload(pitch * out_rows, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &buf, &off);
        if (!q) return skipped(5, "the upload ring has no room for a buffer-to-texture copy", t);
        for (uint32_t y = 0; y < out_rows; y++) std::memcpy(q + y * pitch, data + y * data_row, out_row);
        D3D12_TEXTURE_COPY_LOCATION dst{}, from{};
        dst.pResource = h.res;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = h.sub(s, k);
        from.pResource = buf;
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint.Offset = off;
        from.PlacedFootprint.Footprint = {h.rd.Format, h.f.astc ? s.w : wb * (uint32_t)s.bw, h.f.astc ? s.h : hb * (uint32_t)s.bh, 1,
                                          (UINT)pitch};
        if (ID3D12GraphicsCommandList* c = cmd()) c->CopyTextureRegion(&dst, s.x, s.y, s.vol ? s.z + k : 0, &from, nullptr), list_copied();
    }
    h.written();
    st_copies++;
}

struct TexelsBack {
    TexelRows rows;
    Ref<ID3D12Resource> buf;
};

std::shared_ptr<TexelsBack> copy_t2b(const nvn_p_copy_bt& p, int64_t stride) {
    const nvn_tex* t = p.tex;
    if (!t || !t->gpu || !p.buf || dev.lost) return nullptr;
    const auto left_out = [t](const char* why) { return skipped(6, why, t), nullptr; };
    static const bool off = env_on("RX_D3D12_NO_TEXTURE_READBACK");
    if (off) return left_out("a texture-to-buffer copy (RX_D3D12_NO_TEXTURE_READBACK)");
    Side s;
    if (!side_of(t, p.has_view ? &p.view : nullptr, p.r, s)) return left_out("a texture-to-buffer region outside its texture");
    auto b = std::make_shared<TexelsBack>();
    TexelRows& r = b->rows;
    const uint32_t wb = (s.w + s.bw - 1) / s.bw, hb = (s.h + s.bh - 1) / s.bh;
    r.dst = p.buf, r.packed = (uint64_t)wb * s.bpb, r.row = stride > 0 ? (uint64_t)stride : r.packed;
    r.rows = hb, r.images = s.images();
    if (r.row < r.packed) return left_out("a texture-to-buffer copy's stride is shorter than its rows");
    Held h;
    if (!held_for(t, false, h)) return left_out("a texture-to-buffer copy of a texture there is none of");
    if (h.f.astc) return left_out("a texture-to-buffer copy of a decoded ASTC texture");   // (as the Vulkan back end)
    if (h.rd.SampleDesc.Count > 1) return left_out("a texture-to-buffer copy of a multisampled texture");
    if (s.level >= h.rd.MipLevels || (!s.vol && s.layer + s.layers > h.rd.DepthOrArraySize))
        return left_out("a texture-to-buffer copy of a level or layer its texture here has not");
    {   // (the buffer takes the texels at the game's size: a target held smaller has others, d3d_scaled_copy.h)
        Side at = s;
        if (!side_held(at, h.rd) || (s.bw == 1 && s.bh == 1 && (at.lw != s.lw || at.lh != s.lh)))
            return left_out("a texture-to-buffer copy of a render target held smaller");
    }
    // (a depth is copied as the color format of its bits; one with a stencil has them in two planes, the game in one word)
    DXGI_FORMAT as = h.rd.Format;
    switch (as) {
    case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: as = DXGI_FORMAT_R32_FLOAT; break;
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM: as = DXGI_FORMAT_R16_UNORM; break;
    case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return left_out("a texture-to-buffer copy of a depth with a stencil (not made yet)");
    default: break;
    }
    if (h.f.widen) r.narrow = h.f.widen, r.wide = h.f.widen == 3 ? 4 : 16;
    const uint64_t held_row = h.f.widen ? (uint64_t)wb * r.wide : r.packed;
    r.pitch = (held_row + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(uint64_t)(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
    // (each image at an offset Direct3D takes: a multiple of 512)
    const uint64_t image = (r.pitch * hb + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) & ~(uint64_t)(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);
    r.image = image;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = r.held(), bd.Height = 1, bd.DepthOrArraySize = 1, bd.MipLevels = 1, bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12GraphicsCommandList* c = cmd();
    if (!c || !memory_room(bd.Width, "a texture-to-buffer copy") ||
        FAILED(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(b->buf.put()))))
        return left_out("no memory for a texture-to-buffer copy");
    name_object(b->buf.get(), "a texture-to-buffer copy's texels");
    h.state(D3D12_RESOURCE_STATE_COPY_SOURCE);
    for (uint32_t k = 0; k < s.images(); k++) {
        D3D12_TEXTURE_COPY_LOCATION dst{}, from{};
        dst.pResource = b->buf.get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Offset = k * image;
        dst.PlacedFootprint.Footprint = {as, wb * (uint32_t)s.bw, hb * (uint32_t)s.bh, 1, (UINT)r.pitch};
        from.pResource = h.res;
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.SubresourceIndex = h.sub(s, k);
        const uint32_t z = s.vol ? s.z + k : 0;
        const D3D12_BOX box{s.x, s.y, z, s.x + wb * (uint32_t)s.bw, s.y + hb * (uint32_t)s.bh, z + 1};
        c->CopyTextureRegion(&dst, 0, 0, 0, &from, &box), list_copied();
    }
    homes_stream_write(r.dst, r.span(), "a texture-to-buffer copy (on the CPU, once the GPU passed it)");
    st_copies++;
    return b;
}

void texels_range(const TexelsBack& b, uint64_t* dst, uint64_t* size) { *dst = b.rows.dst, *size = b.rows.span(); }

void texels_back(TexelsBack& b, uint64_t* dst, uint64_t* size) {
    texels_range(b, dst, size);
    void* p = nullptr;
    const D3D12_RANGE all{0, (SIZE_T)b.rows.held()}, none{0, 0};
    if (dev.lost || FAILED(b.buf->Map(0, &all, &p)) || !p) return;
    texels_back(b.rows, static_cast<const uint8_t*>(p), [](uint64_t at, const uint8_t* bytes, uint64_t n) { host->gpu_write(at, bytes, n); });
    b.buf->Unmap(0, &none);
}

void clear_texture(const nvn_p_clear_tex& c) {
    Target* t = target_for(c.tex);
    Side s;
    if (!t || !side_of(c.tex, c.has_view ? &c.view : nullptr, c.r, s) || !side_held(s, desc_of(t->res.get()))) return;
    const nvn_view v = cleared_view(c, s);
    const Attachment a = target_view(t, &v);
    if (!a.t) return;
    if (a.view.ptr == t->view.ptr && (a.level != 0 || a.first_layer != 0 || a.layers != target_slices(t->d))) return;   // (no room for its view)
    const D3D12_RECT rect{(LONG)s.x, (LONG)s.y, (LONG)(s.x + s.w), (LONG)(s.y + s.h)};
    target_level_state(t, a.level, 1, t->depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET);
    t->e5 = false;
    target_rendered(t);
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return;
    if (t->depth) {
        const float depth = std::clamp(c.c.f[0], 0.0f, 1.0f);
        l->ClearDepthStencilView(a.view, D3D12_CLEAR_FLAG_DEPTH, depth, 0, 1, &rect);
        if (!s.x && !s.y && s.w == s.lw && s.h == s.lh && a.layers == target_slices(t->d)) compute_depth_clear(t, a.level, depth), depth_cleared(depth);
        return;
    }
    float rgba[4];
    for (int i = 0; i < 4; i++) rgba[i] = c.is_uint ? (float)c.c.u[i] : c.c.f[i];
    l->ClearRenderTargetView(a.view, rgba, 1, &rect);
}

void copy_t2t(const nvn_p_copy_tt& p) {
    if (!p.src || !p.dst || !p.src->gpu || !p.dst->gpu || dev.lost) return;
    Side s, d;
    if (!side_of(p.src, p.has_sv ? &p.sv : nullptr, p.sr, s) || !side_of(p.dst, p.has_dv ? &p.dv : nullptr, p.dr, d))
        return skipped(0, "a texture-to-texture region outside its texture", p.dst);
    static const bool no_scaled = env_on("RX_D3D12_NO_SCALED_COPY");
    if (!no_scaled && !s.vol && !d.vol && scaled_pass(s.w, s.h, s.bpb, d.w, d.h, d.bpb) && std::max(p.src->d.samples, 1) == 1) {
        if (const char* why = scaled_copy(p, s, d)) return skipped(7, why, p.dst);
        static bool told;
        if (!told) {
            told = true;
            logf("d3d12: scaled texture copies are drawn by a pass: %ux%u to %ux%u, NVN formats %#x to %#x (RX_D3D12_NO_SCALED_COPY=1: "
                 "left out)", s.w, s.h, d.w, d.h, p.src->d.format, p.dst->d.format);
        }
        st_copies++;
        return;
    }
    Held hs, hd;
    if (!held_for(p.src, false, hs)) return skipped(2, "a texture-to-texture copy from a texture there is none of", p.src);
    if (!held_for(p.dst, writes_all(p.dst, d) && s.w == d.w && s.h == d.h, hd))
        return skipped(2, "a texture-to-texture copy into a texture there is none of", p.dst);
    if (s.level >= hs.rd.MipLevels || d.level >= hd.rd.MipLevels)
        return skipped(4, "a texture-to-texture copy of a level its texture here has not", p.dst);
    const bool asked_same = s.w == d.w && s.h == d.h;
    if (!side_held(s, hs.rd) || !side_held(d, hd.rd)) return skipped(8, "a texture-to-texture region outside the target held smaller", p.dst);
    // (both held smaller alike: a part of one rounded a texel longer than the other's)
    const auto near_same = [](uint32_t a, uint32_t b) { return a + 1 >= b && b + 1 >= a; };
    if (asked_same && near_same(s.w, d.w) && near_same(s.h, d.h)) s.w = d.w = std::min(s.w, d.w), s.h = d.h = std::min(s.h, d.h);
    const auto room = [](const Side& x, const Held& h) -> uint32_t {   // (the images the resource has from the side's first)
        return x.vol ? 1u : (uint32_t)h.rd.DepthOrArraySize - std::min<uint32_t>(x.layer, h.rd.DepthOrArraySize);
    };
    const uint32_t n = std::min<uint32_t>({s.images(), d.images(), room(s, hs), room(d, hd)});
    // (within one resource: its source images in COPY_SOURCE and its destination's in COPY_DEST at once, so none may be both)
    const bool one = hs.res == hd.res;
    if (one && s.level == d.level && (s.vol || (s.layer < d.layer + n && d.layer < s.layer + n)))
        return skipped(7, "a texture copy within one subresource, or between overlapping layers of one level", p.dst);
    ID3D12GraphicsCommandList* c = cmd();
    if (!c || !n) return;
    const bool same_size = s.w == d.w && s.h == d.h && s.d == d.d;
    const UINT ss = hs.rd.SampleDesc.Count, ds = hd.rd.SampleDesc.Count;
    if (ss > 1 && ds == 1) {   // (a resolve: of whole subresources of one size)
        if (!same_size || s.x || s.y || d.x || d.y || s.w != s.lw || s.h != s.lh || family(hs.f.view) != family(hd.f.view))
            return skipped(7, "a resolve of part of a texture or into another size or format", p.dst);
        hs.state(D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        hd.state(D3D12_RESOURCE_STATE_RESOLVE_DEST);
        for (uint32_t k = 0; k < n; k++) c->ResolveSubresource(hd.res, hd.sub(d, k), hs.res, hs.sub(s, k), hd.f.view), list_copied();
    } else if (same_size && ss == ds && hs.rd.Format == hd.rd.Format && (ss == 1 || (!s.x && !s.y && s.w == s.lw && s.h == s.lh))) {
        // (within one resource, all of it COPY_SOURCE but the destination's images, COPY_DEST while they are copied into)
        hs.state(D3D12_RESOURCE_STATE_COPY_SOURCE);
        if (one) hd.images_state(d, n, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        else hd.state(D3D12_RESOURCE_STATE_COPY_DEST);
        for (uint32_t k = 0; k < n; k++) {
            D3D12_TEXTURE_COPY_LOCATION to{}, from{};
            to.pResource = hd.res, to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, to.SubresourceIndex = hd.sub(d, k);
            from.pResource = hs.res, from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, from.SubresourceIndex = hs.sub(s, k);
            const uint32_t sz = s.vol ? s.z : 0;
            const D3D12_BOX box{s.x, s.y, sz, s.x + s.w, s.y + s.h, sz + s.d};
            c->CopyTextureRegion(&to, d.x, d.y, d.vol ? d.z : 0, &from, ss > 1 ? nullptr : &box), list_copied();
        }
        if (one) hd.images_state(d, n, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    } else {   // (between formats of other families, or a volume's: scaled_copy takes neither)
        return skipped(7, "a texture-to-texture copy between formats, or a volume's scaled one (not made yet)", p.dst);
    }
    hd.written();
    st_copies++;
}

void texture_stats(int64_t* textures, int64_t* uploads, int64_t* upload_mb, int64_t* refused_n, int64_t* copies,
                   int64_t* copies_skipped) {
    if (textures) *textures = st_textures;
    if (uploads) *uploads = st_uploads;
    if (upload_mb) *upload_mb = st_upload_bytes >> 20;
    if (refused_n) *refused_n = st_refused;
    if (copies) *copies = st_copies;
    if (copies_skipped) *copies_skipped = st_copies_skipped;
}

int64_t st_dead = 0, st_dead_bytes = 0;   // (replay_mu) the dead render targets let go
// (the presents one drawn over from its own start goes unused before it goes: the game makes a target in turn with one of another
// shape at its start, a shadow map's of another size or the scene's at another resolution, and takes it again a few presents
// later. Let go after one present, the market's walk made one 128 x 128 depth target 2,161 times, every 8 presents. The Vulkan
// back end keeps those until past its budget, then 60 presents unused: vk_texture.cpp's eviction, RX_VK_EVICT_MIN_UNUSED)
// Here: replaced_unused (d3d_target_age.h), fewer on the console

/// (replay_mu) A render target gone: its views given back and its resource pooled for the next target of its shape, or let go
/// (the GPU is past its last use)
void target_free(Target* y) {
    if (mesh_batch_pending) mesh_batch_emit();   // (its members hold targets and their views: recorded while they are)
    ViewHeap& h = y->depth ? dsv_heap : rtv_heap;
    h.release(y->view);
    for (const auto& [k, v] : y->views) h.release(v);
    for (const auto& [k, v] : y->read_only) dsv_heap.release(v);
    dump_set.erase(y);
    compute_depth_target_freed(y);
    if (y->ints) {
        y->ints->kept_at = targets_now;
        ints_pool.push_back(std::move(y->ints));
    }
    pool_put(*y);
    target_bytes -= std::min(target_bytes, y->bytes);
    n_targets--;
    st_dead++, st_dead_bytes += (int64_t)y->bytes;
    found_gen++;
    const auto it = targets.find(y->gpu);
    if (it == targets.end()) return;
    const uint64_t gpu = y->gpu;   // (y ends with its place)
    const bool pictured = y->depth && y->first_present >= 0;
    auto& at = it->second;
    at.erase(std::remove_if(at.begin(), at.end(), [y](const std::unique_ptr<Target>& x) { return x.get() == y; }), at.end());
    if (!at.empty()) return;
    targets.erase(it);
    if (pictured) depth_lost(gpu);
}

// doc: docs/d3d12.md#84-dead-render-targets
/// (replay_mu, after each present) The dead render targets let go: the game makes a frame's targets one after another in a scratch heap
/// whose offsets shift from frame to frame, so each is a target of its own here, and one another target was drawn over since its
/// last use holds nothing any more. One of one level and layer goes once the GPU is past the frame that last took it and no queue
/// has it bound: drawn over from other starts, an eighth of it or more between them (their parts added up, an overlap once),
/// once a present went by without it (gpu/vk/target_overlap.h, the Vulkan back end's rule, gpu/vk/dead_targets.h); drawn over
/// from its own start, once 60 went by without it, 8 or 4 on the console (replaced_unused). Kept, the market's camera turning added 1 GB of them in
/// 5 s, past what the driver allows: it paged, 4 fps. RX_D3D12_KEEP_TARGETS=1: all kept, as before
void targets_dead(uint64_t now, uint64_t done, const uint64_t signaled_at[64]) {
    static const bool keep = env_on("RX_D3D12_KEEP_TARGETS");
    if (keep || dump_dir() || targets.empty()) return;
    static std::vector<Target*> all, dead;
    all.clear(), dead.clear();
    static const bool budget = env_int("RX_D3D12_VRAM_BUDGET_MB", 0) > 0;
    const uint64_t kept_for = replaced_unused(budget, memory_limit_mb(), memory_level());
    uint64_t widest = 0;
    for (const auto& [addr, at] : targets)
        for (const auto& x : at) all.push_back(x.get()), widest = std::max(widest, x->size);
    std::sort(all.begin(), all.end(), [](const Target* a, const Target* b) { return a->gpu < b->gpu; });
    for (Target* y : all) {
        if (!y->size || y->used_present >= now) continue;
        const bool single = y->levels == 1 && target_slices(y->d) == 1;
        // (the timeline's value at the present after its last use; one older than the 64 kept: the oldest kept, later still)
        const uint64_t need = now - y->used_present < 63 ? signaled_at[(y->used_present + 1) % 64] : signaled_at[(now - 62) % 64];
        if (done < need) continue;
        const uint64_t lo = y->gpu, hi = y->gpu + y->size;
        auto j = std::lower_bound(all.begin(), all.end(), lo > widest ? lo - widest : 0,
                                  [](const Target* a, uint64_t v) { return a->gpu < v; });
        const bool long_unused = now - y->used_present >= kept_for;
        mkwvk::target_overlap::ShiftedOver shifted{lo, hi, y->used_present};   // (fed in start order, as it takes them)
        bool over = false;
        for (; j != all.end() && (*j)->gpu < hi && !over; ++j) {
            const Target* x = *j;
            if (x == y || x->written_present <= y->used_present) continue;
            if (x->gpu == lo) {
                over = long_unused && (single || x->size >= y->size);
            } else if (single) {
                shifted.add(x->gpu, x->gpu + x->size, x->written_present);
                over = shifted.an_eighth();
            }
        }
        if (over && !target_bound(y)) dead.push_back(y);
    }
    for (Target* y : dead) target_free(y);
}

// doc: docs/d3d12.md#81-texture-budget
/// (replay_mu, after each present) The sampled textures held to a budget of VRAM, as the Vulkan back end holds its texture cache
/// (gpu/vk/texture_budget.h, the same rule by the card): past it, or past 90% of what the driver allows the process, those unused
/// longest go, 4 s unused at least (1 s past 95%), and only once the GPU ran the frame that last took them. Only textures of the
/// game's memory go: one the GPU copied into is kept (its texels are nowhere else), and a texture taken again is uploaded again.
/// Unbounded, Zora's River took 17 GB of a 12 GB card's VRAM (10.8 GB allowed): the driver paged, ~12 fps, and the device was
/// lost in a draw. RX_D3D12_TEXTURE_BUDGET_MB=<n>: that budget (0: none)
int64_t textures_frame_ns() { return st_frame_ns.load(std::memory_order_relaxed); }
int64_t textures_evicted() { return st_evicted; }

// ---- RX_D3D12_WS_TRIM_MB: the process's working set kept under a ceiling the renderer enforces itself

/// Windows' working-set quota (HOS_WS_CAP_MB, host/ws_floor.h) is a maximum the memory manager only enforces when the system is
/// short of memory: with RAM free a game grows straight past it (measured on this PC: a 4,000 MB quota, 8,800 MB resident,
/// 18 GB of RAM free). A player's limit has to hold whatever else the PC is doing, so the renderer can trim itself: every
/// RX_D3D12_WS_TRIM_PRESENTS presents (120: two seconds at 60) a working set over RX_D3D12_WS_TRIM_MB is trimmed with
/// EmptyWorkingSet, which drops the pages nothing is using without changing the quota; they fault back in as they are touched.
/// The cost is the faults after a trim, not lost work. Off unless RX_D3D12_WS_TRIM_MB is set. RX_D3D12_WS_TRIM_PRESENTS=0
/// trims at every present (the right reading for a measurement, not for play).
namespace {

/// PROCESS_MEMORY_COUNTERS, x86-64 (psapi.h's), so that nothing of psapi is imported: kernel32's K32* exports are looked up.
struct WsCounters {
    unsigned long cb, page_faults;
    uint64_t peak_ws, ws, quota_peak_paged, quota_paged, quota_peak_nonpaged, quota_nonpaged, pagefile, peak_pagefile;
};
using GetWsCountersFn = int(WINAPI*)(void*, WsCounters*, unsigned long);
using EmptyWsFn = int(WINAPI*)(void*);

template <typename Fn>
Fn kernel32_fn(const char* name) {
    HMODULE k = GetModuleHandleA("kernel32.dll");
    return k ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(k, name))) : nullptr;
}

uint64_t working_set_bytes() {
    static const GetWsCountersFn fn = kernel32_fn<GetWsCountersFn>("K32GetProcessMemoryInfo");
    if (!fn) return 0;
    WsCounters c{};
    c.cb = sizeof c;
    return fn(GetCurrentProcess(), &c, sizeof c) ? c.ws : 0;
}

/// Every MEM_PRIVATE committed region of the process: the same shared RAM+VRAM total the Xbox app and the PC monitor
/// measure with VirtualQueryEx. (K32GetProcessMemoryInfo's pagefile figure left ~200 MB of WC/VRAM out at a load and
/// over-reported at idle, so the <5 GB governor could sit at 5,175 MB while it read 4,950.)
uint64_t private_commit_bytes() {
    uint64_t total = 0;
    const uint8_t* at = (const uint8_t*)0x10000;
    MEMORY_BASIC_INFORMATION mi{};
    while (at < (const uint8_t*)0x7FFFFFFF0000ull) {
        if (!VirtualQuery(at, &mi, sizeof mi)) break;
        if (mi.State == MEM_COMMIT && mi.Type == MEM_PRIVATE) total += mi.RegionSize;
        const uint8_t* next = (const uint8_t*)mi.BaseAddress + mi.RegionSize;
        if (next <= at) break;
        at = next;
    }
    return total;
}

MemoryCount memory;                                      // (what is in use, as last counted and made since)
std::atomic<uint64_t (*)()> console_bytes{nullptr};       // (longshot_d3d12_memory_asks: what the console counts)

/// What the console counts of the app, asked now (some microseconds); nothing on a PC
void console_count() {
    if (uint64_t (*const ask)() = console_bytes.load(std::memory_order_acquire)) memory.count(MemoryCount::kConsole, ask);
}
/// The process's own count, where the console says nothing (console_count first): walking the address space holds off whoever allocates
/// meanwhile, and near the limit it was walked twice a second for a count that is the smaller one. In a Series S's log the pools'
/// openings and the collections, which allocate, had pauses of 90 to 190 ms in nearly every 5 s from there on, and none before
void own_count() {
    memory.count(MemoryCount::kOwn, [] { return memory.of(MemoryCount::kConsole) ? uint64_t{0} : private_commit_bytes(); });
}
void pool_gone(uint64_t bytes) { memory.gone(bytes); }
std::atomic<bool> own_wanted{false};                      // (memory_room: hard_limit_level's thread counts at once)

/// The heaps' memory that was freed and is kept for the next allocation, given back to the system: a shader's conversion frees
/// tens of MB that way, which count against the limit still. The process's every heap (HeapOptimizeResources; Windows 8.1)
void heaps_give_back() {
    using HeapSetFn = int(WINAPI*)(void*, int, void*, size_t);
    static const HeapSetFn set = kernel32_fn<HeapSetFn>("HeapSetInformation");
    struct {
        unsigned long version, flags;
    } how{1, 0};
    constexpr int kOptimizeResources = 3;
    if (set) set(nullptr, kOptimizeResources, &how, sizeof how);
}

/// One allocation's wait: it was refused `tries` times. Returns for another try, or throws, or ends the app with a line in the log
void allocation_waits(int tries, size_t bytes) {
    static std::atomic<int> told{0};
    if (mkwvk::t_new_nothrow) throw std::bad_alloc();   // (a nothrow new with a fallback for its null)
    const bool may = t_may_run_out > 0;
    if (!refused_again(tries, may)) {
        if (may) throw std::bad_alloc();
        logf("d3d12: no memory for the renderer in 5 s (%zu KB asked for), %llu MB in use: the app cannot go on", bytes >> 10,
             (unsigned long long)(private_commit_bytes() >> 20));
        if (host && host->out_of_memory) host->out_of_memory("the renderer's C++ allocations");   // (does not return)
        throw std::bad_alloc();
    }
    if (tries % 10 == 0) heaps_give_back();   // (twice a second)
    if (!tries && told++ < 8)
        logf("d3d12: the system refused the renderer memory (%zu KB), %llu MB in use: asked again for up to %d s", bytes >> 10,
             (unsigned long long)(private_commit_bytes() >> 20), may ? 1 : 5);
    std::this_thread::sleep_for(std::chrono::milliseconds(kRefusedMs));
}

uint64_t hard_limit_mb() {
    static const uint64_t mb = (uint64_t)std::max(0, env_int("RX_D3D12_HARD_LIMIT_MB", 0));
    return mb;
}

/// (RX_D3D12_HARD_LIMIT_MB=<n>, e.g. 5000): d3d_pressure.h's level. Where the console does not say what is in use, the sweep
/// (own_count) takes ~50 ms with 5,000 regions, so a thread of its own samples it every 2 s, every half near the limit: no frame is held while it runs, and the governor sees a sample at
/// most that old. The same thread gives the heaps' free memory back while the level is not 0, every 10 s
int hard_limit_level(uint64_t* out_priv_mb = nullptr) {
    const uint64_t limit_mb = hard_limit_mb();
    if (!limit_mb) return 0;
    static const bool started = [] {
        std::thread([] {
            int64_t gave_at = 0;
            bool said = false;
            uint64_t told_mb = 0;
            for (;;) {
                console_count();
                own_count();
                const uint64_t mb = memory.now() >> 20;
                // (each 100 MB more near the limit, a line of its own: past what the console allows it closes the app at once, and
                // the log's last lines are all that says why)
                if (mb + 700 >= hard_limit_mb() && mb >= told_mb + 100) {
                    uint64_t gpu = 0, budget = 0;
                    video_memory_use(&gpu, &budget);
                    logf("d3d12: %llu MB in use of %llu, %d shaders and pipelines being made, %zu waiting; %llu MB of it the GPU's, %llu MB "
                         "the shaders' code, %llu MB the waiting shaders'", (unsigned long long)mb, (unsigned long long)hard_limit_mb(), jobs_running(), jobs_waiting(),
                         (unsigned long long)(gpu >> 20), (unsigned long long)(code_store().bytes().first >> 20), (unsigned long long)(ir_waiting.bytes() >> 20));
                    told_mb = mb;
                }
                told_mb = std::min(told_mb, mb + 100);   // (come down since: the next rise is said again)
                const int64_t now = work_clock();
                // (at the limit itself the slow ones no draw asked for too, hundreds of MB of them: the next allocation may fail, and
                // the console's driver gave up in one, https://github.com/yeetbot159/yeetshot/issues/38)
                // (and while a large one that is drawn with waits for the room)
                if (pressure_level(mb, hard_limit_mb()) >= 3 || jobs_starved()) warm_drop(true);
                if (pressure_large_go(mb, hard_limit_mb())) warm_drop_large();
                if (pressure_level(mb, hard_limit_mb()) && (!gave_at || now - gave_at > 10'000'000'000)) {
                    warm_drop(false);
                    heaps_give_back();
                    gave_at = now;
                    if (!said)
                        logf("d3d12: %llu MB in use, the limit is %llu: one shader is made at a time, and the heaps' free memory goes "
                             "back (%llu MB in use after it)", (unsigned long long)mb, (unsigned long long)hard_limit_mb(),
                             (unsigned long long)(private_commit_bytes() >> 20));
                    said = true;
                }
                for (int ms = pressure_count_ms(mb, hard_limit_mb()); ms > 0 && !own_wanted.exchange(false, std::memory_order_relaxed); ms -= 100) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    console_count();
                }
            }
        }).detach();
        return true;
    }();
    (void)started;
    const uint64_t last_mb = memory.now() >> 20;
    if (out_priv_mb) *out_priv_mb = last_mb;
    return pressure_level(last_mb, limit_mb);
}

}  // namespace

bool memory_there(size_t bytes, int ms) {
    // (committed and let go at once, never touched: some microseconds. What else asks meanwhile may still take it)
    const auto there = [&] {
        void* const p = VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        return p && VirtualFree(p, 0, MEM_RELEASE);
    };
    if (there()) return true;
    if (ms <= 0) return false;   // (only asked: pipe_again)
    static std::atomic<int> told{0};
    if (told++ < 16)
        logf("d3d12: the system has no %zu MB left for a shader, %llu MB in use: waited for up to %.1f s", bytes >> 20,
             (unsigned long long)(private_commit_bytes() >> 20), ms / 1000.0);
    heaps_give_back();
    for (; ms > 0; ms -= kRefusedMs) {
        std::this_thread::sleep_for(std::chrono::milliseconds(kRefusedMs));
        if (there()) return true;
    }
    return false;
}

bool pipeline_memory(size_t dxil) {
    static PipelineWaits waits;
    const bool there = memory_there(pipeline_bytes(dxil), waits.next());
    waits.ended(there);
    return there;
}

int memory_level() { return hard_limit_level(); }
uint64_t process_memory_mb() { return hard_limit_mb() ? memory.now() >> 20 : 0; }
uint64_t memory_recount_mb() {
    if (!hard_limit_mb()) return 0;
    heaps_give_back();
    console_count(), own_count();
    return process_memory_mb();
}
uint64_t memory_limit_mb() { return hard_limit_mb(); }

static bool room_refused = false;   // (replay_mu) a target, a texture or a copy found no room since textures_frame last looked

bool memory_room(uint64_t bytes, const char* what, bool target) {
    uint64_t limit = hard_limit_mb() << 20;
    if (!limit) return true;
    if (dev.lost) return false;   // (nothing is made any more: 46,000 copies were tried and counted in a player's log, issue 29)
    // (jobs_running is asked only where it matters. The targets' part counts there too: without it textures filled that part first)
    const int making = memory.fits(bytes + ((kCompilerMb + kTargetsMb) << 20), limit) ? 0 : jobs_running();
    limit = pressure_room_mb(hard_limit_mb(), making, target, bytes) << 20;
    hard_limit_level();   // (its thread counts from the first call on)
    if (!memory.fits(bytes, limit)) {
        pool_trim(target ? 0 : pressure_pool_keep(2, pool_most()));   // (the resources kept for the next targets first; a texture leaves the last pictures' to those)
        static int64_t own_at = 0, console_at = 0;
        const int64_t now = work_clock();
        if (!console_at || now - console_at > 5'000'000) console_at = now, console_count();
        // (the process's own takes some 50 ms. Counted here every 250 ms, that was a sixth of the replay's time for as long as something
        // found no room, and changed nothing: the console's count is the larger, https://github.com/yeetbot159/yeetshot/issues/59. Here
        // only where the console does not say; else its thread counts, when that count, with what was made since, is all in the way)
        if (const uint64_t says = memory.of(MemoryCount::kConsole); !says) {
            if (!own_at || now - own_at > 250'000'000) own_at = now, own_count();
        } else if (says + bytes <= limit && !memory.fits(bytes, limit)) {
            own_wanted.store(true, std::memory_order_relaxed);
        }
        // (the picture before pipelines nothing draws with: 109 targets were refused in a Series S's log at 4,930 MB, where the slow ones
        // made ahead went only at 5,024, https://github.com/yeetbot159/yeetshot/issues/39. A few at a time: some took minutes to make)
        for (int i = 0; target && i < 2 && !memory.fits(bytes, limit) && warm_give(); i++) {}
    }
    if (!memory.fits(bytes, limit)) {
        room_refused = true;   // (textures_frame lets some go for the next)
        // (after the first ones a line every 5 s: some 1,400 of them were in a player's log, issue 34)
        static int64_t refused = 0, said_at = 0;
        const int64_t now = work_clock();
        if (++refused <= 16 || now - said_at > 5'000'000'000) {
            said_at = now;
            logf("d3d12: no room for %s of %.1f MB: %llu MB in use (%llu by the process's own count, %llu by the console's), the limit is "
                 "%llu now (RX_D3D12_HARD_LIMIT_MB); left out until there is (%lld so far)", what, (double)bytes / 1048576.0,
                 (unsigned long long)(memory.now() >> 20), (unsigned long long)(memory.of(MemoryCount::kOwn) >> 20),
                 (unsigned long long)(memory.of(MemoryCount::kConsole) >> 20), (unsigned long long)(limit >> 20), (long long)refused);
        }
        return false;
    }
    memory.add(bytes);
    return true;
}

/// (replay_mu) Room for a texture that is held small, or is as small whole: past the limit, all of them together kStandInsMost
bool stand_in_room(uint64_t bytes) {
    if (!hard_limit_mb() || tex_stood + bytes > kStandInsMost || !memory.fits(bytes, (hard_limit_mb() + kStandInsPastMb) << 20)) return false;
    memory.add(bytes);
    return true;
}
/// (replay_mu) Whether a texture of so many bytes would find room now. No: others that no picture used lately go for it
bool texture_fits(uint64_t bytes) {
    const bool fits = memory.fits(bytes, pressure_room_mb(hard_limit_mb(), jobs_running(), false) << 20);
    room_refused = room_refused || !fits;
    return fits;
}

// For the launcher (xbox/app/launcher.cpp), by name: what the console counts of the app's memory, in bytes, 0 when it does not say.
// Asked on any thread, until the process ends
extern "C" __declspec(dllexport) void longshot_d3d12_memory_asks(uint64_t (*used_bytes)()) {
    console_bytes.store(used_bytes, std::memory_order_release);
    console_count();
}

void ws_trim_present(uint64_t present) {
    // (RX_D3D12_WS_CAP_MB: after shader preparation, when the first frames present, make the working set's quota a hard
    // maximum of this many MB. HOS_WS_CAP_MB at startup would cap shader preparation too.)
    static const int64_t cap = (int64_t)std::max(0, env_int("RX_D3D12_WS_CAP_MB", 0)) << 20;
    if (cap) {
        static bool applied = false;
        if (!applied) {
            applied = true;
            if (SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)1 << 20, (SIZE_T)cap,
                                           QUOTA_LIMITS_HARDWS_MIN_DISABLE | QUOTA_LIMITS_HARDWS_MAX_ENABLE))
                logf("d3d12: working-set cap %lld MB applied after shader preparation (RX_D3D12_WS_CAP_MB)", (long long)(cap >> 20));
            else
                logf("d3d12: the %lld MB working-set cap was refused (error %lu)", (long long)(cap >> 20), GetLastError());
        }
    }
    static const int64_t ceiling = (int64_t)std::max(0, env_int("RX_D3D12_WS_TRIM_MB", 0)) << 20;
    static const int64_t every = std::max(1, env_int("RX_D3D12_WS_TRIM_PRESENTS", 120));
    if (!ceiling) return;
    static const EmptyWsFn empty = kernel32_fn<EmptyWsFn>("K32EmptyWorkingSet");
    static uint64_t calls = 0, trims = 0, before_min = UINT64_MAX, before_max = 0;
    if (++calls % (uint64_t)every) return;
    const uint64_t before = working_set_bytes();
    if (!before) return;
    before_min = std::min(before_min, before), before_max = std::max(before_max, before);
    if ((int64_t)before > ceiling && empty && empty(GetCurrentProcess())) {
        trims++;
        if (present % 600 == 0)
            logf("d3d12: working set trimmed (RX_D3D12_WS_TRIM_MB): %llu MB before, %llu MB after; %llu trims, %llu MB/%llu MB "
                 "the lesser/largest seen", (unsigned long long)(before >> 20), (unsigned long long)(working_set_bytes() >> 20),
                 (unsigned long long)trims, (unsigned long long)(before_min >> 20), (unsigned long long)(before_max >> 20));
    }
}

// ---- what the GPU drew into small textures with levels, into the game's memory (d3d_drawn_back.h) ----
namespace {
struct DrawnBatch {
    struct Part { uint32_t level, layer, rows, slices; LevelGeo g; uint64_t at, pitch, row; };
    struct One { uint64_t gpu; Target* t; uint64_t id, last; std::vector<Part> parts; };
    uint64_t value = 0;   // (the list its copies are in)
    Ref<ID3D12Resource> buf;
    uint64_t bytes = 0;
    std::vector<One> ones;
};
std::deque<std::unique_ptr<DrawnBatch>> drawn_batches;
constexpr size_t kDrawnBatches = 4;   // (open at once: with the GPU that far behind, the targets due wait)
int64_t st_back = 0, st_back_bytes = 0, st_back_cpu = 0, st_back_dropped = 0;

bool target_alive(uint64_t gpu, const Target* t, uint64_t id) {
    const auto it = targets.find(gpu);
    if (it == targets.end()) return false;
    for (const auto& x : it->second)
        if (x.get() == t) return !id || x->span.id == id;
    return false;
}

/// The newest drawing into another target whose storage overlaps t's, as DrawnSpan counts (0: none)
uint64_t drawn_over(const Target& t) {
    uint64_t newest = 0;
    for (const auto& [gpu, at] : targets) {
        if (gpu >= t.gpu + t.size) continue;
        for (const auto& o : at)
            if (o.get() != &t && (o->drawn || o->first_present >= 0) && o->gpu + o->size > t.gpu) newest = std::max(newest, o->written_present + 1);
    }
    return newest;
}

/// Where each level and layer of t goes in the batch's buffer, past `bytes`. false: not one whose texels are the storage's as they are
bool drawn_parts(const Target& t, uint64_t* bytes, std::vector<DrawnBatch::Part>* parts) {
    const bool smaller = (t.phys_w && t.phys_w != t.d.width) || (t.phys_h && t.phys_h != t.d.height);   // (RX_D3D12_MAX_RT_DIM)
    if (t.depth || smaller || t.block_levels || t.d.samples > 1 || nvn_tex_is_linear(&t.d) || t.levels != std::max(1u, t.d.levels)) return false;
    int bw = 1, bh = 1;
    const int bpb = host->fmt_bpb(t.d.format, &bw, &bh);
    const D3D12_RESOURCE_DESC rd = desc_of(t.res.get());
    const uint32_t layers = res_layers(rd);
    if (bpb <= 0 || bw != 1 || bh != 1 || (layers > 1 && !t.layer_size)) return false;
    for (uint32_t level = 0; level < t.levels; level++)
        for (uint32_t layer = 0; layer < layers; layer++) {
            DrawnBatch::Part p{level, layer, 0, 0, level_geo(t.d, bw, bh, bpb, level), 0, 0, 0};
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
            UINT rows = 0;
            UINT64 row = 0, n = 0;
            *bytes = (*bytes + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) & ~(uint64_t)(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);
            dev.dev->GetCopyableFootprints(&rd, level + layer * rd.MipLevels, 1, *bytes, &fp, &rows, &row, &n);
            // (held with the same bytes a texel: a format with three components is held with four)
            if (!n || n == ~0ull || rows != p.g.th || fp.Footprint.Depth != p.g.td || row != (uint64_t)p.g.tw * bpb) return false;
            p.rows = rows, p.slices = fp.Footprint.Depth, p.at = fp.Offset, p.pitch = fp.Footprint.RowPitch, p.row = row;
            *bytes = p.at + p.pitch * p.rows * p.slices;
            parts->push_back(p);
        }
    return true;
}

/// One target's texels (`from`: the batch's buffer) into its memory. false: the CPU's is there, and nothing was written
bool drawn_write(Target& t, const DrawnBatch::One& one, const uint8_t* from) {
    std::vector<uint8_t> was((size_t)t.size), again((size_t)t.size);
    const uint32_t gen = memory_generation();   // (before its memory is read: what is written meanwhile is seen after, moved_in)
    if (!host->gpu_read(t.gpu, was.data(), was.size()) || !drawn_writeback::may_write(was.data(), was.size(), t.span.back_hash)) return false;
    MemoryRuns cpu;
    memory_written_runs(t.gpu, t.size, t.span_gen, &cpu);
    for (auto& [a, b] : cpu) a = a > t.gpu ? a - t.gpu : 0, b = b > t.gpu ? b - t.gpu : 0;
    std::vector<uint8_t> now = was, rows, laid;
    for (const DrawnBatch::Part& p : one.parts) {
        const uint64_t at = p.g.offset + p.layer * t.layer_size;
        if (at >= t.size) continue;
        rows.resize((size_t)(p.row * p.rows * p.slices));
        for (uint64_t y = 0; y < (uint64_t)p.rows * p.slices; y++) std::memcpy(rows.data() + y * p.row, from + p.at + y * p.pitch, (size_t)p.row);
        laid.assign((size_t)p.g.swizzled, 0);   // (what lies between its texels: as it is)
        std::memcpy(laid.data(), was.data() + at, (size_t)std::min<uint64_t>(p.g.swizzled, t.size - at));
        Tegra::Texture::SwizzleTexture(std::span<uint8_t>(laid), std::span<const uint8_t>(rows), (uint32_t)(p.row / p.g.tw), p.g.tw, p.g.th,
                                       p.g.td, p.g.tile_h, p.g.tile_d);
        put_level(now, at, laid.data(), laid.size(), cpu);
    }
    // (its memory once more, the layout took its time; then each word only where it still is as it was)
    if (!host->gpu_read(t.gpu, again.data(), again.size()) || again != was) return false;
    const bool in = publish(t.gpu, was, now, [](uint64_t gpu, uint64_t* there) { return host->gpu_ptr(gpu, there); },
                            [](const void* p, uint64_t n) { host->mark_written(p, n); });
    cbuf_retired_write(t.gpu, t.size);   // (the uniform copies over it are made again)
    if (in) t.span.back_hash = t.span.mem_hash = drawn_writeback::hash(now.data(), now.size()), t.span.mem_gen = gen;
    return in;
}

/// The batches the GPU is past: each target's texels into its memory, if it is still as it was copied
void drawn_back_finish() {
    const uint64_t done = dev.fence->GetCompletedValue();
    while (!drawn_batches.empty() && drawn_batches.front()->value <= done) {
        const std::unique_ptr<DrawnBatch> held = std::move(drawn_batches.front());
        const DrawnBatch& b = *held;
        drawn_batches.pop_front();
        void* map = nullptr;
        const D3D12_RANGE all{0, (SIZE_T)b.bytes}, none{0, 0};
        if (FAILED(b.buf->Map(0, &all, &map)) || !map) continue;
        const int64_t t0 = work_clock(), had = st_back;
        for (const DrawnBatch::One& one : b.ones) {
            Target* const t = target_alive(one.gpu, one.t, one.id) ? one.t : nullptr;
            if (!t || t->span.last != one.last || drawn_over(*t) >= one.last) {
                st_back_dropped++;
                continue;
            }
            t->span.back_for = one.last;   // (or the CPU's memory now: not tried again for this drawing)
            if (drawn_write(*t, one, static_cast<const uint8_t*>(map))) st_back++, st_back_bytes += (int64_t)t->size;
            else st_back_cpu++;
        }
        b.buf->Unmap(0, &none);
        static int64_t told = 0;
        if (told++ < 12 || told % 200 == 0)
            logf("d3d12: %lld of %zu small textures the GPU drew written into their memory in %.1f ms (%lld so far, %lld KB; %lld left, the CPU "
                 "wrote their memory since; %lld dropped, drawn over or gone)", (long long)(st_back - had), b.ones.size(),
                 (double)(work_clock() - t0) / 1e6, (long long)st_back, (long long)(st_back_bytes >> 10), (long long)st_back_cpu,
                 (long long)st_back_dropped);
    }
}

// doc: docs/d3d12-memory-and-visibility.md#3b-what-the-gpu-drew-in-the-games-memory
/// (textures_frame) Those drawn in one go and left alone since: copied in the open list, and into memory once the GPU is past it.
/// Nothing waits for the GPU
void drawn_back_frame() {
    if (drawn_batches.empty() && drawn_noted.empty()) return;
    drawn_back_finish();
    if (drawn_batches.size() >= kDrawnBatches || dev.lost) return;
    std::vector<std::pair<uint64_t, Target*>> noted;
    noted.swap(drawn_noted);
    auto made = std::make_unique<DrawnBatch>();
    DrawnBatch& b = *made;
    for (const auto& [gpu, t] : noted) {
        if (!target_alive(gpu, t, 0) || !t->span.noted) continue;
        const DrawnSpan& s = t->span;
        const auto when = drawn_writeback::due(targets_now + 1, s.first, s.last, s.back_for, t->drawn, !t->drawn, drawn_over(*t));
        if (when == drawn_writeback::When::Wait) {
            drawn_noted.push_back({gpu, t});
            continue;
        }
        t->span.noted = false;
        DrawnBatch::One one{gpu, t, s.id, s.last, {}};
        uint64_t bytes = b.bytes;
        if (when == drawn_writeback::When::Now && drawn_parts(*t, &bytes, &one.parts)) b.bytes = bytes, b.ones.push_back(std::move(one));
    }
    if (b.ones.empty()) return;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = b.bytes, bd.Height = 1, bd.DepthOrArraySize = 1, bd.MipLevels = 1, bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (!memory_room(b.bytes, "drawn textures' texels, for the game's memory") ||
        FAILED(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                IID_PPV_ARGS(b.buf.put()))))
        return;   // (no memory: their texels stay out of the game's, as before this)
    name_object(b.buf.get(), "drawn textures' texels, for the game's memory");
    for (const DrawnBatch::One& one : b.ones) {
        target_level_state(one.t, 0, one.t->levels, D3D12_RESOURCE_STATE_COPY_SOURCE);
        ID3D12GraphicsCommandList* const c = cmd();
        if (!c) return;
        const D3D12_RESOURCE_DESC rd = desc_of(one.t->res.get());
        for (const DrawnBatch::Part& p : one.parts) {
            D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
            const UINT sub = p.level + p.layer * rd.MipLevels;
            dst.pResource = b.buf.get(), dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            dev.dev->GetCopyableFootprints(&rd, sub, 1, p.at, &dst.PlacedFootprint, nullptr, nullptr, nullptr);
            src.pResource = one.t->res.get(), src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, src.SubresourceIndex = sub;
            c->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr), list_copied();
        }
    }
    b.value = dev.signaled + 1;   // (the open list's)
    drawn_batches.push_back(std::move(made));
}
}  // namespace

void textures_frame(int64_t present) {
    struct Timed {
        int64_t t0 = work_clock();
        ~Timed() { st_frame_ns.fetch_add(work_clock() - t0, std::memory_order_relaxed); }
    } timed;
    tex_now = targets_now = (uint64_t)std::max<int64_t>(present, 0);
    // (the timeline's value at each of the last 64 presents: what a texture last taken in the frame before one needs the GPU past)
    static uint64_t signaled_at[64];
    static uint64_t recorded = 0;
    for (uint64_t p = std::max<uint64_t>(recorded + 1, tex_now > 63 ? tex_now - 63 : 0); p <= tex_now; p++)
        signaled_at[p % 64] = dev.signaled;
    recorded = tex_now;
    drawn_back_frame();
    const int hlevel = hard_limit_level();
    pool_trim(pressure_pool_keep(hlevel, pool_most()), pressure_pool_presents(hlevel, kPoolPresents));   // (the pooled resources kept kPoolPresents let go; near the limit, all but the last pictures')
    tex_heaps_trim();         // (the placed textures' ranges the GPU is past back, the empty heaps but one let go)
    if (dev.fence) targets_dead(tex_now, dev.fence->GetCompletedValue(), signaled_at);
    static Ref<IDXGIAdapter3> a3;
    static uint64_t budget = 0;
    static bool looked = false;
    if (!looked) {
        looked = true;
        uint64_t vram = 0, allowed = 0, ram = 0;
        DXGI_ADAPTER_DESC1 ad{};
        if (dev.adapter && SUCCEEDED(dev.adapter->GetDesc1(&ad))) vram = ad.DedicatedVideoMemory;
        DXGI_QUERY_VIDEO_MEMORY_INFO local{};
        if (dev.adapter && SUCCEEDED(dev.adapter->QueryInterface(IID_PPV_ARGS(a3.put()))) &&
            SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)))
            allowed = local.Budget;
        MEMORYSTATUSEX ms{};
        ms.dwLength = sizeof ms;
        if (GlobalMemoryStatusEx(&ms)) ram = ms.ullTotalPhys;
        // (RX_D3D12_LEAN_MEMORY gives it a small-machine value when it is not set itself: d3d_device.cpp env_int)
        const int mb = env_int_lean("RX_D3D12_TEXTURE_BUDGET_MB", -1);
        budget = mb >= 0 ? (uint64_t)std::max(0, mb) << 20 : mkwvk::texture_rule::dedicated_bytes(allowed, vram, ram);
        if (budget)
            logf("d3d12: textures: a budget of %llu MB of VRAM (the card's %llu MB, %llu MB allowed): past it, those unused longest go",
                 (unsigned long long)(budget >> 20), (unsigned long long)(vram >> 20), (unsigned long long)(allowed >> 20));
        else
            logf("d3d12: textures: no budget (RX_D3D12_TEXTURE_BUDGET_MB=0): none goes");
    }
    packs_frame(hlevel);      // (the texture packs' images: decoded ones to the GPU, those nothing uses let go)
    static const uint64_t cap_mb = (uint64_t)std::max(0, env_int("RX_D3D12_VRAM_BUDGET_MB", 0));
    const bool look = (tex_now % (hlevel >= 2 ? 8 : (cap_mb > 0 ? 12 : 16))) == 0;
    DXGI_QUERY_VIDEO_MEMORY_INFO local{};
    const bool known = look && a3 && SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)) && local.Budget;
    const uint64_t eff_budget = (known && cap_mb) ? std::min(local.Budget, cap_mb << 20) : local.Budget;
    tex_compact(look, hlevel >= 1 || (known && local.CurrentUsage > eff_budget / 10 * 9));   // (the heaps' free bytes given back, section 8.7)
    if (!budget || !look) return;
    const uint64_t held = tex_bytes + packs_held();   // (the texture packs' images with them)
    uint64_t over = held > budget ? held - budget / 16 * 15 : 0;
    bool pressed = hlevel >= 1;
    if (known) {
        // (what tex_compact gives back of the heaps' free bytes is not counted: letting more textures go for it gives no more
        // back. Counted while no heap's textures fit in the others: then only letting textures go makes room)
        const uint64_t usage = local.CurrentUsage - std::min(local.CurrentUsage, tex_compact_stuck ? 0 : tex_heaps_returnable());
        if (usage > eff_budget / 10 * 9) {
            pressed = pressed || (usage > eff_budget / 20 * 19);
            over = std::max(over, usage - eff_budget / 100 * 85);
        }
    }
    // (RX_D3D12_HARD_LIMIT_MB) Near the process's committed+VRAM ceiling, trim the texture cache toward a smaller
    // static working set. The min_age below keeps the textures the last frames used: forcing over=tex_bytes and
    // min_age=1 at hlevel 2/3 re-uploaded Market's entire active working set every frame (2.38M evictions, 1-9 fps).
    // The keep values (pressure_textures_keep) stay above Market's ~280 MB steady set and only shed textures older than the
    // min_age, so a load spike trims a few cold textures instead of starting evict/re-upload churn that grows the
    // driver's RW slabs until the total can never fall under the limit again.
    if (hlevel >= 1) {
        const uint64_t keep = pressure_textures_keep(hlevel, jobs_starved());
        if (tex_bytes > keep) over = std::max(over, tex_bytes - keep);
    }
    // (the min_age below holds here too: what the last frames used stays)
    over = std::max(over, pressure_textures_go(tex_bytes, room_refused));
    room_refused = false;
    if (!over) return;
    const uint64_t done = dev.fence->GetCompletedValue();
    const uint64_t min_age = hlevel >= 3 ? 60 : (hlevel == 2 ? 90 : (hlevel == 1 ? 120 : (pressed ? (cap_mb > 0 ? 60 : 90) : 120)));
    static std::vector<std::pair<uint64_t, const Key*>> old;
    old.clear();
    for (const auto& [k, x] : sampled)
        if (x && x->res && !x->gpu_wrote && x->used_frame + min_age <= tex_now && done >= signaled_at[(x->used_frame + 1) % 64] &&
            done >= x->moved_at)
            old.push_back({x->used_frame, &k});
    std::sort(old.begin(), old.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<Key> gone;
    uint64_t freed = 0;
    for (const auto& [frame, k] : old) {
        if (freed >= over) break;
        freed += sampled.find(*k)->second->bytes;
        gone.push_back(*k);
    }
    for (const Key& k : gone) {
        const auto it = sampled.find(k);
        tex_bytes -= std::min(tex_bytes, it->second->bytes);
        if (tex_gone.size() > 200000) tex_gone.clear();
        tex_gone.insert(KeyHash{}(k));
        sampled.erase(it);
        found_gen++;
    }
    st_evicted += (int64_t)gone.size(), st_evicted_bytes += (int64_t)freed;
}

std::string textures_line() {
    unsigned heaps = 0;
    for (const TexHeap& h : tex_heaps) heaps += h.heap ? 1 : 0;
    char b[512];
    snprintf(b, sizeof b,
             "textures: %zu held, %llu MB; %lld let go (%lld MB), %lld of them made again; %lld made where one of another "
             "upload is held; %lld placed in heaps, %u heaps of %llu MB held (%llu MB of them free), %lld made, %lld let go; "
             "%lld moved (%lld MB), %lld heaps emptied",
             sampled.size(), (unsigned long long)(tex_bytes >> 20), (long long)st_evicted, (long long)(st_evicted_bytes >> 20),
             (long long)st_remade, (long long)st_upload_other, (long long)st_tex_placed, heaps,
             (unsigned long long)(tex_heap_bytes() >> 20),
             (unsigned long long)(tex_heaps_free() >> 20), (long long)st_tex_heaps_made, (long long)st_tex_heaps_gone,
             (long long)st_tex_moved, (long long)(st_tex_moved_bytes >> 20), (long long)st_tex_drained);
    return b + packs_line();
}

std::string targets_new_line() {
    std::vector<std::pair<uint32_t, std::tuple<uint32_t, uint32_t, int>>> often;   // (what the pool has none of again and again)
    for (const auto& [k, n] : new_shapes) often.push_back({n, k});
    std::sort(often.begin(), often.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::string anew;
    for (size_t i = 0; i < often.size() && i < 4; i++) {
        char s[64];
        snprintf(s, sizeof s, "%s%ux%u NVN %#x x%u", i ? ", " : "", std::get<0>(often[i].second), std::get<1>(often[i].second), (unsigned)std::get<2>(often[i].second),
                 often[i].first);
        anew += s;
    }
    return std::to_string(st_target_new) + " of " + std::to_string(new_shapes.size()) + " shapes, most often " + (anew.empty() ? "none" : anew);
}

std::string targets_line() {
    uint64_t idle = 0, idle_bytes = 0, behind = 0, behind_bytes = 0;
    std::map<std::tuple<uint32_t, uint32_t, int>, std::pair<uint64_t, uint64_t>> sizes;   // (width, height, NVN format: count, bytes)
    for (const auto& [addr, at] : targets) {
        uint64_t newest = 0;
        for (const auto& x : at) newest = std::max(newest, x->used);
        for (const auto& x : at) {
            if (x->used_present + 600 <= targets_now) idle++, idle_bytes += x->bytes;
            if (x->used != newest) behind++, behind_bytes += x->bytes;
            auto& s = sizes[{x->d.width, x->d.height, x->d.format}];
            s.first++, s.second += x->bytes;
        }
    }
    std::vector<std::pair<uint64_t, std::tuple<uint32_t, uint32_t, int, uint64_t>>> top;   // (bytes: width, height, format, count)
    for (const auto& [k, v] : sizes) top.push_back({v.second, {std::get<0>(k), std::get<1>(k), std::get<2>(k), v.first}});
    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::string most;
    for (size_t i = 0; i < top.size() && i < 4; i++) {
        char s[96];
        const auto& [w, h, f, n] = top[i].second;
        snprintf(s, sizeof s, "%s%ux%u NVN %#x x%llu %llu MB", i ? ", " : "", w, h, (unsigned)f, (unsigned long long)n,
                 (unsigned long long)(top[i].first >> 20));
        most += s;
    }
    char b[720];
    snprintf(b, sizeof b, "render targets: %zu at %zu addresses, %llu MB; %llu not used in 600 presents (%llu MB); %llu behind a newer one "
             "at their address (%llu MB); %lld dead ones let go (%lld MB), %lld made of their resources, %zu of those kept (%llu MB); "
             "the most: %s", n_targets, targets.size(),
             (unsigned long long)(target_bytes >> 20), (unsigned long long)idle, (unsigned long long)(idle_bytes >> 20),
             (unsigned long long)behind, (unsigned long long)(behind_bytes >> 20), (long long)st_dead, (long long)(st_dead_bytes >> 20),
             (long long)st_pool_taken, pool.size(), (unsigned long long)(pool_bytes >> 20), most.c_str());
    return b;
}

uint64_t targets_vram_census() {
    uint64_t heaps_total = 0;
    uint32_t heaps_live = 0;
    for (const TexHeap& h : tex_heaps)
        if (h.heap) heaps_total += tex_heap_bytes(), heaps_live++;
    uint64_t tex_committed = 0;
    for (const auto& [_, t] : sampled)
        if (t && t->heap < 0) tex_committed += t->bytes;
    uint64_t rt_finalized = 0;
    std::vector<const Target*> all;
    all.reserve(n_targets);
    for (const auto& [_, at] : targets)
        for (const auto& x : at) {
            all.push_back(x.get());
            if (x->released_present >= 0) rt_finalized += x->bytes;
        }
    std::sort(all.begin(), all.end(), [](const Target* a, const Target* b) { return a->bytes > b->bytes; });
    logf("d3d12: vram census: textures held %.1f MB (%u heaps = %.1f MB, unplaced committed %.1f MB)",
         tex_bytes / 1048576.0, heaps_live, heaps_total / 1048576.0, tex_committed / 1048576.0);
    logf("d3d12: vram census: render targets %.1f MB (%zu live, finalized %.1f MB), target pool %.1f MB (%zu kept)",
         target_bytes / 1048576.0, n_targets, rt_finalized / 1048576.0, pool_bytes / 1048576.0, pool.size());
    for (size_t i = 0; i < all.size() && i < 10; i++) {
        const Target* x = all[i];
        logf("d3d12: vram census:   RT[%zu] %ux%u (phys %ux%u) t=%d d=%u l=%u fmt=%#x %7.1f MB idle=%lld finalized=%s",
             i, x->d.width, x->d.height, x->phys_w, x->phys_h, (int)x->d.target, (unsigned)target_slices(x->d),
             (unsigned)x->levels, (unsigned)x->d.format, x->bytes / 1048576.0,
             (long long)(targets_now - x->used_present), x->released_present >= 0 ? "yes" : "no");
    }
    return heaps_total + tex_committed + target_bytes + pool_bytes + ints_bytes;
}

// doc: docs/d3d12.md#84-dead-render-targets
// The game finalizes a texture when it is done with it (nvn_texture_released). Its render target is kept all the same: the game makes a
// new texture over the same storage and samples what was drawn there. But one no draw, clear, copy or sample took since, for
// kReleasedIdle presents, holds VRAM for nothing the frame shows, and nothing draws over a shadow map of a scene the game left
// (targets_dead's rule): a route of six areas left 6 shadow maps of 3072 x 3072 and 400 to 850 MB of such targets, an hour's
// play 18 and 800 MB. While the driver's allowance is short (textures_frame's own bound: past 90% of it), the largest of them
// go, down to 85%. Their texels are in no memory (no write-back here): a texture made over that storage later reads what guest
// memory holds, as after the Vulkan back end's eviction of a target it cannot write back. RX_D3D12_KEEP_FINALIZED=1: all kept
static uint64_t released_idle_presents() {
    static const uint64_t n = env_int("RX_D3D12_VRAM_BUDGET_MB", 0) > 0 ? 2 : (env_on("RX_D3D12_LEAN_MEMORY") ? 60 : 1800);
    return n;
}
#define kReleasedIdle released_idle_presents()
std::mutex released_mu;
std::vector<uint64_t> released_new;   // (released_mu) the storage of the textures finalized since the last present
int64_t st_released_gone = 0, st_released_gone_bytes = 0;   // (replay_mu)

void target_released_note(const nvn_tex* t) {
    if (!t || !t->gpu) return;
    std::lock_guard<std::mutex> g(released_mu);
    released_new.push_back(t->gpu);
}

/// Whether a target finalized at `released` (-1: not), last used at `used`, may go at `now`: nothing took it since the game let
/// it go, for kReleasedIdle presents
bool released_idle(int64_t released, uint64_t used, uint64_t now) {
    return released >= 0 && used <= (uint64_t)released && now >= (uint64_t)released + kReleasedIdle;
}

void targets_pressure(int64_t present) {
    static const bool keep = env_on("RX_D3D12_KEEP_FINALIZED");
    const uint64_t now = (uint64_t)std::max<int64_t>(present, 0);
    static std::vector<uint64_t> fresh;
    {
        std::lock_guard<std::mutex> g(released_mu);
        fresh.swap(released_new);
    }
    for (const uint64_t addr : fresh) {
        const auto it = targets.find(addr);
        if (it == targets.end()) continue;
        for (const auto& x : it->second)   // (finalized again after a use: counted from now)
            if (x->released_present < 0 || x->used_present > (uint64_t)x->released_present) x->released_present = (int64_t)now;
    }
    fresh.clear();
    uint64_t priv_mb = 0;
    const int hlevel = hard_limit_level(&priv_mb);
    if (keep || dump_dir() || (hlevel < 2 && now % (env_int("RX_D3D12_VRAM_BUDGET_MB", 0) > 0 ? 4 : 10))) return;
    static Ref<IDXGIAdapter3> a3;
    if (!a3 && (!dev.adapter || FAILED(dev.adapter->QueryInterface(IID_PPV_ARGS(a3.put()))))) return;
    DXGI_QUERY_VIDEO_MEMORY_INFO local{};
    const bool known = SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)) && local.Budget;
    static std::vector<Target*> idle;
    idle.clear();
    uint64_t idle_bytes = 0, finalized = 0, finalized_bytes = 0;
    const uint64_t cap_mb = (uint64_t)std::max(0, env_int("RX_D3D12_VRAM_BUDGET_MB", 0));
    const uint64_t stale_idle_presents = hlevel >= 3 ? 120 : (hlevel == 2 ? 180 : (hlevel == 1 ? 300 : (cap_mb > 0 ? 600 : 0)));
    const uint64_t soft = released_soft(hlevel);   // (the console, some 400 MB before its limit: these alone, however much video memory there is)
    const uint64_t console_idle = released_console(memory_limit_mb(), hlevel);
    static std::vector<Target*> gone;
    gone.clear();
    for (const auto& [addr, at] : targets)
        for (const auto& x : at) {
            if (x->released_present >= 0 && x->used_present <= (uint64_t)x->released_present) finalized++, finalized_bytes += x->bytes;
            const bool fin_idle = released_idle(x->released_present, x->used_present, now);
            if (soft && fin_idle && now >= (uint64_t)x->released_present + soft && !target_bound(x.get())) {
                gone.push_back(x.get());
                continue;
            }
            if (console_idle && fin_idle && now >= (uint64_t)x->released_present + console_idle && !target_bound(x.get())) {
                gone.push_back(x.get());
                continue;
            }
            // (blocks no one sampled yet are nowhere else: attachment_for)
            const bool unfin_stale = stale_idle_presents && x->used_present + stale_idle_presents <= now && (!x->block_levels || x->writes == x->blocks_taken);
            if ((fin_idle || unfin_stale) && !target_bound(x.get()))
                idle.push_back(x.get()), idle_bytes += x->bytes;
        }
    for (Target* y : gone) {
        st_released_gone++, st_released_gone_bytes += (int64_t)y->bytes;
        target_free(y);
    }
    uint64_t over = 0;
    const uint64_t eff_budget = (known && cap_mb) ? std::min(local.Budget, cap_mb << 20) : local.Budget;
    if (known && local.CurrentUsage > eff_budget / 10 * 9) over = local.CurrentUsage - eff_budget / 100 * 85;
    if (hlevel >= 3) over = UINT64_MAX;
    else if (hlevel >= 2) over = std::max(over, idle_bytes);
    uint64_t freed = 0, n = 0;
    if (over && !idle.empty()) {
        std::sort(idle.begin(), idle.end(), [](const Target* a, const Target* b) { return a->bytes > b->bytes; });
        for (Target* y : idle) {
            if (freed >= over) break;
            freed += y->bytes, n++;
            target_free(y);
        }
        st_released_gone += (int64_t)n, st_released_gone_bytes += (int64_t)freed;
    }
    if (hlevel >= 2 && n && now % 120 == 0)   // (nothing let go: 1,090 such lines in one tester's log)
        logf("d3d12: hard limit %d MB tier %d (private=%llu MB): freed %llu idle RTs (%llu MB)",
             env_int("RX_D3D12_HARD_LIMIT_MB", 0), hlevel, (unsigned long long)priv_mb,
             (unsigned long long)n, (unsigned long long)(freed >> 20));
    if (now % 600 == 0 && (finalized || st_released_gone))
        logf("d3d12: render targets of textures the game finalized: %llu held unused since (%llu MB), %zu of them %llu presents "
             "or more (%llu MB); %lld let go while memory was short (%lld MB)",
             (unsigned long long)finalized, (unsigned long long)(finalized_bytes >> 20), idle.size(),
             (unsigned long long)kReleasedIdle, (unsigned long long)(idle_bytes >> 20), (long long)st_released_gone,
             (long long)(st_released_gone_bytes >> 20));
}

// ---------------------------------------------------------------- the CPU's texel copies

// ReadTexels / WriteTexels: the CPU's copy of a region of a texture's storage in guest memory (block linear: the Switch 2's
// GOB swizzle; or pitch linear). As gpu/vk/vk_texture.cpp texture_read_texels, with the host's layout functions.
void texels(const nvn_tex* t, unsigned level, unsigned layer0, const NVNcopyRegion* r, uint8_t* data, uint64_t row,
            uint64_t img, bool write) {
    if (!t || !t->gpu || !r || !data) return;
    int bw = 1, bh = 1;
    const int bpb = host->fmt_bpb(t->d.format, &bw, &bh);
    if (bpb <= 0 || bw <= 0 || bh <= 0) return;
    const nvn_texdesc& d = t->d;
    const uint32_t lw = (std::max(1u, d.width >> level) + bw - 1) / bw;
    const uint32_t lh = d.target == NVN_TEXTURE_TARGET_1D || d.target == NVN_TEXTURE_TARGET_1D_ARRAY
                            ? 1
                            : (std::max(1u, d.height >> level) + bh - 1) / bh;
    const bool vol = d.target == NVN_TEXTURE_TARGET_3D;
    const uint64_t base = t->gpu + host->tex_level_offset(&d, level);
    unsigned th = 0, td = 0;
    host->tex_level_tiles(&d, level, &th, &td);
    const uint32_t x0 = (uint32_t)std::max(0, r->xoffset) / bw, y0 = (uint32_t)std::max(0, r->yoffset) / bh;
    const uint32_t w = (uint32_t)(std::max(0, r->width) + bw - 1) / bw, h = (uint32_t)(std::max(0, r->height) + bh - 1) / bh;
    const uint32_t z0 = (uint32_t)std::max(0, r->zoffset), dd = (uint32_t)std::max(1, r->depth);
    const uint64_t pitch = row ? row : (uint64_t)w * bpb, image = img ? img : pitch * h;
    const bool linear = nvn_tex_is_linear(&d);
    const uint32_t stride = linear ? (d.stride ? d.stride : host->tex_linear_stride(&d)) : 0;
    const uint64_t gobs_x = ((uint64_t)lw * bpb + 63) >> 6;
    const uint64_t rows_y = (lh + (8u << th) - 1) >> (3 + th);
    const uint64_t block = 512ull << (th + td);
    for (uint32_t k = 0; k < dd; k++) {
        const uint32_t z = vol ? z0 + k : 0;
        const uint64_t layer_base = base + (vol ? 0 : (uint64_t)(layer0 + z0 + k) * t->L.layer_size);
        for (uint32_t y = 0; y < h && y0 + y < lh; y++) {
            uint8_t* line = data + k * image + y * pitch;
            const uint32_t yy = y0 + y;
            for (uint32_t xb = 0; xb < (uint64_t)w * bpb;) {
                const uint32_t xbyte = x0 * bpb + xb;
                uint64_t off;
                uint32_t run;
                if (linear) {
                    off = (uint64_t)yy * stride + xbyte;
                    run = w * bpb - xb;
                } else {   // (16 bytes of a GOB row are contiguous)
                    const uint64_t gob = ((xbyte & 63) >> 5) << 8 | ((yy & 7) >> 2) << 7 | ((xbyte & 31) >> 4) << 6 |
                                         ((yy >> 1) & 1) << 5 | (yy & 1) << 4 | (xbyte & 15);
                    off = (uint64_t)(z >> td) * gobs_x * rows_y * block + (uint64_t)(yy >> (3 + th)) * gobs_x * block +
                          (uint64_t)(xbyte >> 6) * block + ((uint64_t)(z & ((1u << td) - 1)) << (9 + th)) +
                          ((uint64_t)((yy >> 3) & ((1u << th) - 1)) << 9) + gob;
                    run = std::min<uint32_t>(16 - (xbyte & 15), w * bpb - xb);
                }
                if (write) host->gpu_write(layer_base + off, line + xb, run);
                else host->gpu_read(layer_base + off, line + xb, run);
                xb += run;
            }
        }
    }
}

// ---------------------------------------------------------------- RX_D3D12_DUMP_TARGETS

namespace {
struct Dumped {
    Ref<ID3D12Resource> rb;
    std::string path;
    D3D12_RESOURCE_DESC rd{};
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> fp;
    std::vector<UINT> rows;
    std::vector<UINT64> row_bytes;
    UINT64 size = 0;
};

/// The format a dump's file names: a depth format's as a colour format of its bits (its first plane's)
DXGI_FORMAT dump_format(DXGI_FORMAT view) {
    switch (view) {
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
    case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    default: return view;
    }
}

/// A DDS file (its DX10 header) of a dump's layers, their rows without the copy's padding
bool write_dds(const Dumped& d, const uint8_t* base) {
    const bool volume = d.rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    uint32_t h[1 + 31 + 5]{};
    std::memcpy(&h[0], "DDS ", 4);
    h[1] = 124;                                                 // (dwSize)
    h[2] = 0x1 | 0x2 | 0x4 | 0x1000 | (volume ? 0x800000 : 0);  // (caps, height, width, pixel format, depth)
    h[3] = d.rd.Height;
    h[4] = (uint32_t)d.rd.Width;
    h[5] = d.row_bytes.empty() ? 0 : (uint32_t)d.row_bytes[0];
    h[6] = volume ? d.rd.DepthOrArraySize : 0;
    h[7] = 1;                                                   // (one level)
    h[19] = 32;                                                 // (the pixel format: a DX10 header follows)
    h[20] = 0x4;
    std::memcpy(&h[21], "DX10", 4);
    h[27] = 0x1000 | (volume ? 0x8 : 0);
    h[28] = volume ? 0x200000 : 0;
    h[32] = (uint32_t)d.format;                                 // (DX10: format, dimension, flags, layers)
    h[33] = volume ? 4 : 3;
    h[35] = volume ? 1 : (uint32_t)d.fp.size();
    FILE* f = _wfopen(widen(d.path.c_str()).c_str(), L"wb");
    if (!f) return false;
    fwrite(h, 1, sizeof h, f);
    for (size_t a = 0; a < d.fp.size(); a++) {
        const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& fp = d.fp[a];
        for (UINT z = 0; z < fp.Footprint.Depth; z++)
            for (UINT r = 0; r < d.rows[a]; r++)
                fwrite(base + fp.Offset + ((UINT64)z * d.rows[a] + r) * fp.Footprint.RowPitch, 1, (size_t)d.row_bytes[a], f);
    }
    const bool ok = !ferror(f);
    return fclose(f) == 0 && ok;
}
}  // namespace

std::function<void()> targets_dump(int64_t present) {
    const char* dir = dump_dir();
    if (!dir || dump_set.empty()) return nullptr;
    ID3D12GraphicsCommandList* c = cmd();
    if (!c) return nullptr;
    auto out = std::make_shared<std::vector<std::unique_ptr<Dumped>>>();
    uint64_t total = 0, left = 0;
    for (auto& [address, list] : targets)
        for (auto& x : list) {
            if (!dump_set.count(x.get()) || !x->res) continue;
            auto dp = std::make_unique<Dumped>();
            Dumped& d = *dp;
            d.rd = desc_of(x->res.get());
            const UINT layers = res_layers(d.rd);
            d.fp.resize(layers), d.rows.resize(layers), d.row_bytes.resize(layers);
            UINT64 at = 0;
            bool ok = d.rd.SampleDesc.Count == 1;
            for (UINT a = 0; ok && a < layers; a++) {   // (each layer's first level: subresources a level count apart)
                UINT64 bytes = 0;
                dev.dev->GetCopyableFootprints(&d.rd, a * d.rd.MipLevels, 1, at, &d.fp[a], &d.rows[a], &d.row_bytes[a], &bytes);
                ok = bytes != ~0ull;
                at = (at + bytes + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) & ~(UINT64)(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);
            }
            if (!ok || at > (64ull << 20) || total + at > (1ull << 30)) {
                left++;
                continue;
            }
            D3D12_RESOURCE_DESC bd{};
            bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            bd.Width = at;
            bd.Height = 1;
            bd.DepthOrArraySize = 1;
            bd.MipLevels = 1;
            bd.SampleDesc.Count = 1;
            bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            D3D12_HEAP_PROPERTIES hp{};
            hp.Type = D3D12_HEAP_TYPE_READBACK;
            if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                            IID_PPV_ARGS(d.rb.put())),
                           "CreateCommittedResource (RX_D3D12_DUMP_TARGETS)")) {
                left++;
                continue;
            }
            target_state(x.get(), D3D12_RESOURCE_STATE_COPY_SOURCE);
            for (UINT a = 0; a < layers; a++) {
                D3D12_TEXTURE_COPY_LOCATION to{}, from{};
                to.pResource = d.rb.get();
                to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                to.PlacedFootprint = d.fp[a];
                from.pResource = x->res.get();
                from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                from.SubresourceIndex = a * d.rd.MipLevels;
                c->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            }
            d.format = dump_format(x->format);
            d.size = at;
            char name[160];
            snprintf(name, sizeof name, "/%lld_%llx_%llux%ux%u_%d.dds", (long long)present, (unsigned long long)x->gpu,
                     (unsigned long long)d.rd.Width, d.rd.Height, (unsigned)d.rd.DepthOrArraySize, (int)d.format);
            d.path = std::string(dir) + name;
            total += at;
            out->push_back(std::move(dp));
        }
    dump_set.clear();
    logf("d3d12: RX_D3D12_DUMP_TARGETS: the frame's %zu targets are copied out (%llu MB), %llu left out", out->size(),
         (unsigned long long)(total >> 20), (unsigned long long)left);
    return [out] {
        std::thread([out] {
            size_t written = 0;
            for (const auto& dp : *out) {
                const Dumped& d = *dp;
                void* p = nullptr;
                const D3D12_RANGE whole{0, (SIZE_T)d.size};
                if (FAILED(d.rb->Map(0, &whole, &p)) || !p) continue;
                written += write_dds(d, static_cast<const uint8_t*>(p)) ? 1 : 0;
                const D3D12_RANGE none{0, 0};
                d.rb->Unmap(0, &none);
            }
            logf("d3d12: RX_D3D12_DUMP_TARGETS: %zu of %zu files written", written, out->size());
        }).detach();
    };
}

}  // namespace d3d

// The renderer's C++ allocations wait for memory when refused, and say so. The first one refused threw std::bad_alloc, which little
// but a translation catches: the app closed with no last line (https://github.com/yeetbot159/yeetshot/issues/33). The tries are
// counted here, each allocation's its own: a std::new_handler is not told whether the one before was had, and many that were each
// had after a wait used up the 5 s between them
void* operator new(size_t n) {
    for (int tries = 0;; tries++) {
        if (void* p = std::malloc(n ? n : 1)) return p;
        d3d::allocation_waits(tries, n);
    }
}
void operator delete(void* p) noexcept { std::free(p); }
