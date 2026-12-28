// (longshot) What the renderer does as the process nears RX_D3D12_HARD_LIMIT_MB, the memory a console lets the app have (past it
// an allocation fails, and the graphics driver may stop): how near it is, and how many shaders are made at once then. No Windows
// call here: tests/test_d3d12_pressure.py runs it.
#pragma once
#include <cstdint>

namespace d3d {

/// 0 normal, 1 soft (the limit less 400 MB), 2 hard (less 150 MB), 3 at the limit. No limit (0): always 0
inline int pressure_level(uint64_t used_mb, uint64_t limit_mb) {
    if (!limit_mb) return 0;
    if (used_mb >= limit_mb) return 3;
    if (limit_mb > 150 && used_mb >= limit_mb - 150) return 2;
    if (limit_mb > 400 && used_mb >= limit_mb - 400) return 1;
    return 0;
}

/// How many of `workers` threads may make a program's DXIL or a pipeline at once: each takes tens of MB, a large one some
/// hundred, while it does. One near the limit: never none, as the replay waits for some of them
inline int pressure_workers(int level, int workers) { return level >= 1 && workers > 1 ? 1 : workers; }

/// How long until the memory is counted again, in ms (a count takes some 50 ms): a scene's load takes some 400 MB in a few seconds
inline int pressure_count_ms(uint64_t used_mb, uint64_t limit_mb) {
    return limit_mb && used_mb + 900 >= limit_mb ? 500 : 2000;
}

}  // namespace d3d
