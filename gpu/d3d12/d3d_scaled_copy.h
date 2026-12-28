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

}  // namespace d3d
