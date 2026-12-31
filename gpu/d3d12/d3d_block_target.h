// (longshot) A block-compressed texture the game draws into as raw integers, a texel a block: the slices of two 64 x 64 x 64 BC4 noise
// volumes, once as an area loads, through RGBA16UI views. D3D12 makes no compressed texture a render target, so the blocks are drawn
// into a texture of their own and copied over (d3d_texture.cpp attachment_for, blocks_take). No device in here:
// tests/test_d3d12_block_target.py
#pragma once

#include <algorithm>
#include <cstdint>
#include <dxgiformat.h>

namespace d3d {

/// A compressed family's bytes a block; 0: another format
inline uint32_t block_bytes(DXGI_FORMAT family) {
    switch (family) {
    case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC4_TYPELESS: return 8;
    case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC6H_TYPELESS:
    case DXGI_FORMAT_BC7_TYPELESS:
        return 16;
    default: return 0;
    }
}

/// Whether a view of that format has a texture of that family's blocks as its texels: the formats D3D12 copies blocks from
inline bool raw_blocks(DXGI_FORMAT family, DXGI_FORMAT view) {
    const uint32_t b = block_bytes(family);
    return (b == 8 && (view == DXGI_FORMAT_R16G16B16A16_UINT || view == DXGI_FORMAT_R32G32_UINT)) || (b == 16 && view == DXGI_FORMAT_R32G32B32A32_UINT);
}

/// The blocks along a side of that many texels
inline uint32_t blocks_along(uint32_t texels) { return (std::max(1u, texels) + 3) / 4; }

/// The part of a level both hold, in blocks, of the texture's w x h texels: none for one smaller than a block, and never past the
/// target's own level, a block short where the texture's size is no power of two
inline bool blocks_level(uint32_t w, uint32_t h, uint32_t level, uint32_t* bw, uint32_t* bh) {
    if (level > 31 || (w >> level) < 4 || (h >> level) < 4) return false;
    *bw = std::min((w >> level) / 4, std::max(1u, blocks_along(w) >> level));
    *bh = std::min((h >> level) / 4, std::max(1u, blocks_along(h) >> level));
    return true;
}

}  // namespace d3d
