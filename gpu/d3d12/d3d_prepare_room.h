// (longshot) Whether Precompile goes on making the draws' pipelines beside one the driver takes long over (d3d_drawlist.cpp; docs/d3d12.md
// section 3.9). They may hold so much memory, as the game needs the rest. But a large one takes hundreds of MB only while it is made, more
// than all of them may hold: at each of those, some 24, the step waited until it was made and made nothing beside it, 2,103 of a Series
// S's 2,718 s. So past the line it goes on while those begun since the last count under it fit, at what one holds at most. No Direct3D
// here: tests/test_d3d12_draws_held.py runs it.
#pragma once

#include <algorithm>
#include <cstdint>

namespace d3d {

/// What a made one holds, at most: 4,699 of them took under 250 MB, 6,526 some 325
constexpr uint64_t kPipeHeldKb = 96;

class PrepareRoom {
public:
    PrepareRoom(uint64_t from_mb, uint64_t most_mb) : line_(from_mb + most_mb), held_kb_(from_mb << 10) {}
    bool over(uint64_t used_mb) const { return used_mb > line_; }
    /// One more is begun
    void began() { held_kb_ += kPipeHeldKb; }
    /// The memory in use, which has all of them in it
    void counted(uint64_t used_mb) { held_kb_ = (std::min)(held_kb_, used_mb << 10); }
    /// Whether the made ones are under the line for certain, whatever is in use
    bool goes_on() const { return held_kb_ <= line_ << 10; }

private:
    uint64_t line_, held_kb_;
};

}  // namespace d3d
