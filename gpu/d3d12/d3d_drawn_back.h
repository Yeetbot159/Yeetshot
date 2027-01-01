// (longshot) The texels of a small texture the GPU drew into the game's memory (gpu/vk/drawn_writeback.h has the rule and why: the game
// moves its terrain's drawn tiles with a CPU copy of their memory). d3d_texture.cpp copies the target into a buffer the CPU reads and,
// once the GPU is past that, lays its levels out as the storage has them and gives them to publish. Needs no Direct3D:
// tests/test_d3d12_drawn_back.py runs this file.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "../vk/drawn_writeback.h"

namespace d3d {

/// When a target was drawn, in presents counted from 1. The same one is drawn into again for the next tile at its address, so a drawing
/// begins with the first draw after a rest longer than the wait for its write-back; one drawn every frame is always in the same
struct DrawnSpan {
    uint64_t first = 0, last = 0;   // (0: never)
    uint64_t back_for = 0;          // (the `last` its texels went into memory for, or were left out for)
    uint64_t back_hash = 0;         // (its memory as its last write-back left it)
    uint64_t id = 0;                // (its target's own: another one can have its address)
    bool noted = false;             // (in the list of those to look at)
    void drew(uint64_t present) {
        if (!last || present > last + drawn_writeback::kFrames) first = present;
        last = present;
    }
};

using MemoryRuns = std::vector<std::pair<uint64_t, uint64_t>>;   // (offsets [a, b) from the texture's start, in order)

/// bytes [at, at + n) of a texture's storage into `to` (all of its storage as it was read), but not where the CPU wrote since the drawing
inline void put_level(std::vector<uint8_t>& to, uint64_t at, const uint8_t* bytes, uint64_t n, const MemoryRuns& cpu) {
    if (at >= to.size()) return;
    const uint64_t end = std::min<uint64_t>(at + n, to.size());
    uint64_t p = at;
    const auto put = [&](uint64_t a, uint64_t b) { if (a < b) std::memcpy(to.data() + a, bytes + (a - at), (size_t)(b - a)); };
    for (const auto& [a, b] : cpu) {
        if (b <= p) continue;
        if (a >= end) break;
        put(p, a), p = std::max(p, b);
    }
    put(p, end);
}

/// Memory at gpu from `was` to `now`, all of it or none: each word only where it still is as `was` has it, and where a thread of the game
/// wrote one meanwhile, the words that went in come out again. span(address, &bytes there): the memory; wrote(pointer, bytes): it changed
template <class Span, class Wrote>
bool publish(uint64_t gpu, const std::vector<uint8_t>& was, const std::vector<uint8_t>& now, Span&& span, Wrote&& wrote) {
    std::vector<uint8_t> went(was.size());
    const auto swap = [&](const uint8_t* from, const uint8_t* to, bool undo) {
        bool all = true;
        for (uint64_t at = 0; at < was.size();) {
            uint64_t there = 0;
            uint8_t* const p = span(gpu + at, &there);
            if (!p || !there) return false;
            const uint64_t n = std::min<uint64_t>(there, was.size() - at);
            all &= drawn_writeback::swap_words(p, from + at, to + at, (size_t)n, undo ? nullptr : went.data() + at, undo ? went.data() + at : nullptr) == 0;
            wrote(p, n);
            at += n;
        }
        return all;
    };
    if (swap(was.data(), now.data(), false)) return true;
    swap(now.data(), was.data(), true);
    return false;
}

}  // namespace d3d
