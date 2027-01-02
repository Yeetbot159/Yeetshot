// (longshot) A draw with no target bound at all: a fragment shader that only writes storage. It runs over the viewport's area, as the Vulkan back
// end's (gpu/vk/vk_draw.cpp bare_targets). Portable C++ (tests/test_d3d12_bare_draw.py).
#pragma once
#include <algorithm>
#include <cstdint>

namespace d3d {

/// Whether a NOP_SET_RT (nvn_p_set_rt) binds nothing. A target the game binds and there is none of here is no such case: what is drawn for it
/// stays left out
template <class SetRt>
bool binds_no_target(const SetRt& rt) {
    for (int i = 0; i < rt.n && i < 8; i++)
        if (rt.color[i]) return false;
    return !rt.depth;
}

/// The area such a draw has: up to the far corner of its first viewport (x, y, width, height), at most D3D12's largest target
inline void bare_area(const float vp[4], uint32_t* width, uint32_t* height) {
    const auto far_edge = [](float at, float size) {
        const float e = std::max(at, at + size);   // (a negative size: the viewport reaches back from `at`)
        return e >= 1.0f ? (uint32_t)std::min(e, 16384.0f) : 1u;   // (no number: 1)
    };
    *width = far_edge(vp[0], vp[2]), *height = far_edge(vp[1], vp[3]);
}

}  // namespace d3d
