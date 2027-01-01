// (longshot) What the game's scissor leaves of a target: the draws' scissor rectangle and, as the Vulkan back end has it (vk_draw.cpp
// clear_rect), the part a clear of the bound targets reaches. Needs no Direct3D: tests/test_d3d12_clear_rect.py runs this file.
#pragma once
#include <algorithm>
#include <cstdint>

namespace d3d {

/// The scissor (x, y, width, height, in the game's texels; no size: all of it) in the texels of a target held width x height, scale_x
/// and scale_y of the game's (RX_D3D12_MAX_RT_DIM). Rect: D3D12_RECT
template <class Rect>
Rect scissor_rect(const int32_t scissor[4], float scale_x, float scale_y, uint32_t width, uint32_t height) {
    using L = decltype(Rect::left);
    Rect r{0, 0, (L)width, (L)height};
    if (scissor[2] > 0 && scissor[3] > 0) {
        r.left = std::max<L>(0, (L)(scissor[0] * scale_x));
        r.top = std::max<L>(0, (L)(scissor[1] * scale_y));
        r.right = std::max<L>(r.left, std::min<L>((L)((scissor[0] + scissor[2]) * scale_x + 0.5f), (L)width));
        r.bottom = std::max<L>(r.top, std::min<L>((L)((scissor[1] + scissor[3]) * scale_y + 0.5f), (L)height));
    }
    return r;
}

enum class ClearPart { none, some, whole };
/// How much of a target of this size a clear cut to r reaches: none, it is not made; whole, it needs no rectangle
template <class Rect>
ClearPart clear_part(const Rect& r, uint32_t width, uint32_t height) {
    if (r.right <= r.left || r.bottom <= r.top) return ClearPart::none;
    return r.left <= 0 && r.top <= 0 && (uint32_t)r.right >= width && (uint32_t)r.bottom >= height ? ClearPart::whole : ClearPart::some;
}

}  // namespace d3d
