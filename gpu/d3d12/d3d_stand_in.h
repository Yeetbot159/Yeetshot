// (longshot) A texture there is no room for, held without its largest levels until there is: near a console's memory limit a texture
// was left out whole, and a surface with none is black or not there. The ground's sets are one array of 35 to 64 MB each, which
// never fit: the memory stood at 5,000 to 5,025 MB where textures may go to 4,992 (829,325 refused in one session,
// https://github.com/yeetbot159/yeetshot/issues/90). No Direct3D here: tests/test_d3d12_stand_in.py runs it.
#pragma once
#include <algorithm>
#include <cstdint>

namespace d3d {

/// What one may take: a sixty-fourth, or as little as is not worth leaving out. And all together, which go this far past the limit: under
/// where the picture's targets may (d3d_pressure.h kTargetsPastMb)
constexpr uint64_t kStandInLeast = 256 << 10, kStandInsMost = 32 << 20, kStandInsPastMb = 16;
constexpr uint64_t stand_in_most(uint64_t whole) { return (std::max)(kStandInLeast, whole / 64); }

/// How many of the largest levels a texture of `whole` bytes is held without, so that it takes stand_in_most of them. 0: it is as small
/// whole. -1: it has not the levels, or (blocks: its blocks' size, where the device takes whole ones alone) not at a size of blocks
inline int stand_in_skip(uint64_t whole, uint32_t w, uint32_t h, uint32_t levels, uint32_t block_w, uint32_t block_h) {
    const uint64_t most = stand_in_most(whole);
    for (uint32_t skip = 0; skip < levels && skip < 16; skip++) {
        if (skip && (((w >> skip) ? (w >> skip) % block_w : 1) || ((h >> skip) ? (h >> skip) % block_h : 1))) return -1;
        if (whole >> (2 * skip) <= most) return (int)skip;
    }
    return -1;
}

/// A view's levels [base, base + n) of the whole texture as those of one held without its `skip` largest: the nearest it has
inline void stand_in_levels(uint32_t skip, uint32_t& base, uint32_t& n) {
    const uint32_t end = base + n, from = (std::max)(base, skip);
    n = end > from ? end - from : 1, base = from - skip;
}

}  // namespace d3d
