// (longshot) The things of ordinary draws whose colour is left out: the draw of their depth alone is then left out too (d3d_draw.cpp
// draw_one), as d3d_mesh_lists.h does for a mesh draw's list. The game draws a character's meshes into the scene's depth first, then
// their colour where that depth is. With the depth and no colour the sky is painted into the shape: a player of
// https://github.com/yeetbot159/yeetshot/issues/44 saw water, characters and Link far too bright, with some 93 draws and dispatches a
// picture left out as their pipelines were made. No Direct3D here: tests/test_d3d12_draw_depths.py runs it. Replay_mu's.
#pragma once
#include <cstdint>
#include <iterator>
#include <unordered_map>

namespace d3d {

/// What a draw draws, and into which depth: 0 for one that is not followed (its vertices alone do not tell a thing: a pass over the
/// screen draws three with whatever buffer was bound). A shadow's depth is another target, and another thing
inline uint64_t draw_thing(const void* depth, uint64_t vertices, uint64_t indices, int first, int count, int base_vertex) {
    if (!depth || !indices || !vertices) return 0;
    uint64_t h = 1469598103934665603ull;
    for (const uint64_t v : {(uint64_t)(uintptr_t)depth, vertices, indices, (uint64_t)(uint32_t)first << 32 | (uint32_t)count, (uint64_t)(uint32_t)base_vertex})
        h = (h ^ v) * 1099511628211ull, h ^= h >> 32;
    return h ? h : 1;
}

class DrawDepths {
public:
    static constexpr int64_t kKept = 120;   // (presents: a thing no colour draw takes any more is let go)

    /// A colour draw of the thing was left out at this present, for whatever reason
    void left(uint64_t thing, int64_t now) {
        if (!thing) return;
        if (things_.size() >= kMost)
            for (auto it = things_.begin(); it != things_.end();) it = now - it->second.left > kKept ? things_.erase(it) : std::next(it);
        if (things_.size() >= 2 * kMost) return;   // (so many at once: the rest as if nothing were known)
        things_[thing].left = now;
    }
    /// One was drawn. (only a thing one was left out of is looked at: in play next to none is)
    void drew(uint64_t thing, int64_t now) {
        if (things_.empty() || !thing) return;
        if (const auto it = things_.find(thing); it != things_.end()) it->second.drew = now;
    }
    /// Whether its depth is left out as well: the last present that had a colour draw of it drew none. One colour draw beside another
    /// that is left out needs the depth, and paints the shape
    bool held(uint64_t thing, int64_t now) const {
        if (things_.empty() || !thing) return false;
        const auto it = things_.find(thing);
        return it != things_.end() && now - it->second.left <= kKept && it->second.drew < it->second.left;
    }
    size_t size() const { return things_.size(); }

private:
    static constexpr size_t kMost = 4096;
    struct Thing {
        int64_t left = 0, drew = INT64_MIN;
    };
    std::unordered_map<uint64_t, Thing> things_;
};

}  // namespace d3d
