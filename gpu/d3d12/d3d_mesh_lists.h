// (longshot) The culled lists whose colour draw was left out: a mesh draw's depth-only draw of the same list is then left out too
// (d3d_draw.cpp mesh_one, as the Vulkan back end's fallback_list_hold). Depth with no colour has the sky painted into it: a white
// shape in place of the thing, or the sky through the grass. Replay_mu's; tests/test_d3d12_mesh_lists.py runs it.
#pragma once
#include <cstdint>
#include <iterator>
#include <unordered_map>

namespace d3d {

class MeshLists {
public:
    static constexpr int64_t kKept = 120;   // (presents: a list no colour draw takes any more is let go)

    /// A colour draw of the list (its indirect arguments' address) was left out at this present. for_good: not while something of it
    /// is made, but for a reason that stays, such as a stage the driver refused
    void left(uint64_t list, bool for_good, int64_t now) {
        List& l = at(list, now);
        l.left = now, l.for_good = for_good;
    }
    /// One was drawn
    void drew(uint64_t list, int64_t now) {
        List& l = at(list, now);
        l.drew = now, l.left = kNever;
    }
    /// Whether the list's depth-only draw is left out as well. Not when another colour draw of it is drawn beside one that never is:
    /// that one needs the depth
    bool held(uint64_t list, int64_t now) const {
        const auto it = lists_.find(list);
        if (it == lists_.end()) return false;
        const List& l = it->second;
        return now - l.left <= kKept && !(l.for_good && now - l.drew <= kKept);
    }
    size_t size() const { return lists_.size(); }

private:
    static constexpr int64_t kNever = INT64_MIN / 2;
    static constexpr size_t kMost = 4096;
    struct List {
        int64_t left = kNever, drew = kNever;
        bool for_good = false;
    };
    List& at(uint64_t list, int64_t now) {
        if (lists_.size() >= kMost)
            for (auto it = lists_.begin(); it != lists_.end();)
                it = now - it->second.left > kKept && now - it->second.drew > kKept ? lists_.erase(it) : std::next(it);
        return lists_[list];
    }
    std::unordered_map<uint64_t, List> lists_;
};

}  // namespace d3d
