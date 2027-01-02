// (longshot) A copy's region in a render target held smaller than the game's texture (RX_D3D12_MAX_RT_DIM, RX_D3D12_MAX_VOL_DIM):
// the game names texels of its texture, and Direct3D refuses the whole command list, every other upload and draw in it with it,
// for one copy past the resource's edge. No Direct3D here: tests/test_d3d12_scaled_copy.py runs it.
#pragma once

#include <algorithm>
#include <cstdint>

namespace d3d {

/// One axis of a copy: the game's `from` and `size` in a level `logical` long, held `physical` long. false: nothing of it is there
inline bool scaled_span(uint32_t logical, uint32_t physical, uint32_t& from, uint32_t& size) {
    if (!logical || !physical || !size || from >= logical) return false;
    if (logical != physical) {
        const uint64_t end = std::min<uint64_t>(logical, (uint64_t)from + size);
        const uint64_t a = ((uint64_t)from * physical + logical / 2) / logical, b = (end * physical + logical / 2) / logical;
        from = (uint32_t)std::min<uint64_t>(a, physical - 1);
        size = (uint32_t)std::max<uint64_t>(1, b > from ? b - from : 1);
    }
    size = std::min(size, physical - from);
    return size != 0;
}

/// Whether a render target of these sizes is held smaller: a depth one, a shadow map, which draws fill and shaders read by its
/// own 0 to 1 coordinates. A colour one is written by copies and compute passes at the game's texels (the letters of a font's
/// cache, an atlas): those past the smaller one's edge were lost. `all`: RX_D3D12_MAX_RT_DIM_ALL, any shape and kind
inline bool held_smaller(uint32_t most, uint64_t w, uint64_t h, bool depth, bool all) {
    return most && (all || (depth && w == h)) && (w > most || h > most);
}

/// The most a side of a render target w x h may have: `maps` (RX_D3D12_MAX_MAP_DIM) for the game's shadow maps of 4096 and more,
/// of which it has two that keep their size; `most` for the others, one of which changes its size nearly every frame, each a
/// resource of its own unless they are all held at one size
inline uint32_t held_most(uint32_t most, uint32_t maps, uint64_t w, uint64_t h) {
    return most && w == h && w >= 4096 ? std::max(most, maps) : most;
}

/// The side a square depth target below `most` is held at: the next multiple of 128, for that shadow map that changes its size. At 957,
/// then 956, each was a new resource that none let go before fitted, and near the memory limit some found no room. One of a multiple
/// of 64 is the game's own fixed size, and keeps it
inline uint64_t held_shared(uint32_t most, uint64_t w, uint64_t h, bool depth) {
    if (!depth || w != h || w <= 128 || w >= most || w % 64 == 0) return w;
    const uint64_t up = (w + 127) / 128 * 128;
    return up <= most ? up : w;
}

/// The size a sampled 2D texture whose storage is all zero is held at while it is: every texel of it reads the same, and the game's
/// 12288 x 12288 shadow map, sampled before anything drew it, took 288 MB of the console's memory for zeros. Halved, its shape
/// kept, down to 64 texels, whole blocks (bw x bh) and room for its `levels`
inline void zero_size(uint32_t& w, uint32_t& h, uint32_t levels, uint32_t bw, uint32_t bh) {
    const uint32_t least = std::max(64u, levels > 1 ? 1u << std::min(levels - 1, 31u) : 1u);
    while (std::max(w, h) / 2 >= least && !(w & 1) && !(h & 1) && (w / 2) % bw == 0 && (h / 2) % bh == 0) w /= 2, h /= 2;
}

/// Whether a copy between these regions is a pass of the back end's own (scaled_copy.comp): of other sizes, or, of one size, of
/// other texel sizes. One size and one texel size is a copy of the bits, also between formats, as the Vulkan back end's
inline bool scaled_pass(uint32_t sw, uint32_t sh, int s_bytes, uint32_t dw, uint32_t dh, int d_bytes) {
    return sw != dw || sh != dh || s_bytes != d_bytes;
}

/// scaled_copy.comp's push constants
struct ScaledPush {
    float from[2], step[2];
    int32_t at[2], size[2];
    uint32_t srgb;
};
static_assert(sizeof(ScaledPush) == 9 * 4);

/// The region x, y, w, h of a source level lw x lh, scaled into the region dx, dy, dw, dh
inline ScaledPush scaled_push(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t lw, uint32_t lh, uint32_t dx, uint32_t dy,
                              uint32_t dw, uint32_t dh, bool srgb) {
    return {{(float)x / (float)lw, (float)y / (float)lh},
            {(float)w / ((float)dw * (float)lw), (float)h / ((float)dh * (float)lh)},
            {(int32_t)dx, (int32_t)dy},
            {(int32_t)dw, (int32_t)dh},
            srgb ? 1u : 0u};
}

}  // namespace d3d
