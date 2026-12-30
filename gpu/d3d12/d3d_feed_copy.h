// (longshot) A draw that samples the colour target it writes. Direct3D 12 has no resource state for that: what it reads is undefined, and
// AMD's chips compress a target as it is written, so a read of a block being written may be anything. In the log of
// https://github.com/yeetbot159/yeetshot/issues/41 four draws a picture did, up to some hundred while walking, most into the scene, whose player
// saw very bright spots. With RX_D3D12_FEEDBACK_COPY such a draw samples a copy of the target made just before it. No Direct3D here:
// tests/test_d3d12_feedback_copy.py runs it.
#pragma once

#include <cstdint>

namespace d3d {

/// (one a target) Which of the target's writes its copy is to be of. Each draw has the picture as the one before left it, up to `most`
/// copies a present: each ends a command list. The draws after them sample the last one, a little of the present's drawing behind
struct FeedCopies {
    uint64_t of(uint64_t writes, uint64_t present, int most) {
        if (!any || present != at_present) any = true, at_present = present, made = 0, was = writes + 1;   // (none yet: not equal)
        if (was != writes && made < most) was = writes, made++;
        return was;
    }

private:
    uint64_t at_present = 0, was = 0;
    int made = 0;
    bool any = false;
};

/// Whether a draw into `n` colour targets samples target i's level where it writes it: a view of rt from level0 on, and the draw's own of
/// that level (T, a DrawColour; a view of several levels that ends in the drawn one is cut instead, colour_view)
template <class T, class Rt>
bool feeds_back(const T& c, const Rt* rt, uint32_t level0) {
    for (uint32_t i = 0; i < c.n; i++)
        if (c.t[i] == rt && c.level[i] == level0 && c.written >> i & 1) return true;
    return false;
}

}  // namespace d3d
