// (longshot) The game's indirect draws (NOP_DRAW_INDIRECT): what the GPU reads of their arguments (d3d_draw.cpp draw_args_take,
// docs/d3d12.md section 4.4, tests/test_d3d12_draw_indirect.py). The shaders read the base vertex, the base instance and the draw's
// number from root constants (SV_VertexID holds no base), so a record here is those three words and the game's words after them
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace d3d::indirect {

constexpr uint32_t kBase = 0, kDrawId = 2, kArgs = 3, kWords = 8;   // (a record's words: the base vertex and instance, the number, the draw's)
constexpr uint32_t kRecordBytes = kWords * 4;
constexpr uint64_t kIndexRoom = 16ull << 20;   // (the indices looked for from a draw's index buffer on, where the pool is open in parts)
constexpr uint32_t kMostDraws = 4096;   // (one call's: each has two copies recorded)

/// A call's draws: how many at most, and how far apart the game's records are. why: not one this can draw
struct Plan {
    uint32_t draws = 0, stride = 0, bytes = 0;   // (bytes: a record's that are read)
    const char* why = nullptr;
    /// (from the first record to the last one's end)
    uint64_t span() const { return draws ? (uint64_t)(draws - 1) * stride + bytes : 0; }
};

/// As the Vulkan back end reads them: one draw at least, records no closer than they are long, nothing for a negative count or stride
inline Plan plan(int max, int stride, bool indexed) {
    Plan p;
    p.bytes = indexed ? 20 : 16;
    if (max < 0 || stride < 0) return p.why = "a negative count or stride", p;
    if ((uint32_t)std::max(max, 1) > kMostDraws) return p.why = "more draws than there are records", p;
    p.draws = (uint32_t)std::max(max, 1), p.stride = std::max((uint32_t)stride, p.bytes);
    return p;
}

struct Copy {
    uint64_t to, from, bytes;
};
/// Draw k's two copies: its words as they are, and its last two, the base vertex (the first one, without indices) and the base instance
inline void copies(const Plan& p, uint32_t k, Copy out[2]) {
    const uint64_t to = (uint64_t)k * kRecordBytes, from = (uint64_t)k * p.stride;
    out[0] = {to + kArgs * 4, from, p.bytes};
    out[1] = {to + kBase * 4, from + p.bytes - 8, 8};
}

/// The records before their copies: each draw's number, the rest 0
inline void numbered(uint32_t* words, uint32_t draws) {
    for (uint32_t k = 0; k < draws; k++)
        for (uint32_t w = 0; w < kWords; w++) words[(size_t)k * kWords + w] = w == kDrawId ? k : 0;
}

}  // namespace d3d::indirect
