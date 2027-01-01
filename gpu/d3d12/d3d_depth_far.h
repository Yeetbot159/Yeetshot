// (longshot) What a depth texture reads as when the picture drawn into it is not there: its render target could not be made or was
// let go, or the pass that draws it was left out while its pipelines were made (d3d_texture.cpp texture_srv). Direct3D reads 0 where
// nothing is bound, which is the nearest depth there is: a shadow map then puts all its light reaches in the shade, for as long as it
// lacks. A Series S's log had 10 to 35 such reads a picture as its memory ran out, the sun's maps among them
// (https://github.com/yeetbot159/yeetshot/issues/45: black flashes). The clear before the pass leaves the farthest depth, with nothing
// in the way of the light, so that is what is read. No Direct3D here: tests/test_d3d12_depth_far.py runs it. Replay_mu's.
#pragma once
#include <cstdint>
#include <unordered_map>
#include <unordered_set>

namespace d3d {

/// Whether a render target was refused (at: the presents counted then, and 1; 0: never) in this picture or the three before it: what is
/// in the depth targets since may not be what the game put there
inline bool refused_lately(uint64_t at, uint64_t now) { return at && now < at + 3; }

class DepthFar {
public:
    /// The game cleared a whole depth target to this
    void cleared(float depth) { far_is_one_ = depth == 1.0f, seen_ = true; }
    /// Whether the farthest depth is 1, as the game's own clears have it: with none seen, or one to 0, a read of 0 stays
    bool one() const { return seen_ && far_is_one_; }

    /// The depth target at this address went, or could not be made, at this generation of the CPU's writes; whether that is news
    bool lost(uint64_t gpu, uint32_t gen) {
        if (lost_.size() >= kMost) lost_.clear();   // (the reads there are 0 again, as before)
        return lost_.insert_or_assign(gpu, gen).second;
    }
    /// A render target is made at it
    void made(uint64_t gpu) { lost_.erase(gpu), refused_.erase(gpu); }
    /// There was no room for one: what the game cleared there meanwhile is not in the one made next (d3d_texture.cpp depth_begins)
    void refused(uint64_t gpu) {
        if (refused_.size() >= kMost) refused_.clear();
        refused_.insert(gpu);
    }
    bool was_refused(uint64_t gpu) const { return refused_.count(gpu) != 0; }
    /// Whether one is missing there, and since which generation
    bool missing(uint64_t gpu, uint32_t* gen) const {
        const auto it = lost_.find(gpu);
        if (it == lost_.end()) return false;
        return *gen = it->second, true;
    }

private:
    static constexpr size_t kMost = 4096;
    bool seen_ = false, far_is_one_ = false;
    std::unordered_map<uint64_t, uint32_t> lost_;
    std::unordered_set<uint64_t> refused_;
};

}  // namespace d3d
