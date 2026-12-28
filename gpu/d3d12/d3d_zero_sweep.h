// (longshot) Which 64 KB blocks of a pool the game holds hold nothing but zeros (d3d_memory.cpp reclaim_zero_sweep, on the thread
// that presents). Only a pool nearly all of whose blocks do gives them back, so the look ends at the block that says this one is
// not: read whole each time, the game's pools were over 500 MB every 120 presents on an Xbox Series S, for nothing given back.
// No Direct3D here: tests/test_d3d12_zero_sweep.py runs it on plain memory
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace d3d {

constexpr uint64_t kZeroBlock = 64 << 10;

/// Whether the block at p holds zeros alone (its first words said no for nearly every block in use)
inline bool zero_block(const uint8_t* p) {
    uint64_t first;
    std::memcpy(&first, p, sizeof first);
    return !first && !std::memcmp(p, p + sizeof first, (size_t)(kZeroBlock - sizeof first));
}

/// Whether at least 95 % of these blocks (addresses from base) hold zeros alone; those that do then are in zero. *looked: how many
/// blocks it took to say
inline bool mostly_zero(const uint8_t* base, const std::vector<uint64_t>& blocks, std::vector<uint64_t>* zero, size_t* looked) {
    const size_t others_most = blocks.size() * 5 / 100;
    size_t others = 0;
    zero->clear(), *looked = 0;
    for (const uint64_t b : blocks) {
        ++*looked;
        if (zero_block(base + b)) zero->push_back(b);
        else if (++others > others_most) return false;
    }
    return !blocks.empty();
}

}  // namespace d3d
