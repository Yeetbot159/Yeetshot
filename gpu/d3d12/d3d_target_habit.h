// (longshot) Which render targets the game draws anew in every picture. A draw whose pipeline is not made yet may be left out where the
// next picture draws it again (d3d_draw.cpp may_leave_out); into a new target it is waited for, as what the game draws once, a shadow map
// or a probe it keeps, would lack it for good. Near a console's memory limit the targets a picture is through with are let go and made
// again in the next, some 250 a second: each looked new, and the picture stood still up to 8 s at a time for draws it makes every time
// (issues 41 and 42). So what counts is the place: the same target, in one picture after another. No device in here:
// tests/test_d3d12_target_habit.py
#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <unordered_map>

namespace d3d {

/// One thread at a time (replay_mu)
class TargetHabits {
public:
    static constexpr int kPictures = 30;     // (in so many one after another: the game draws it in every one)
    static constexpr int64_t kGap = 2;       // (presents: two targets taken in turn are drawn into in every other one)
    static constexpr size_t kMost = 1024;

    /// A target is made for a draw, at that present; key: its place and what it is. Whether every picture makes it
    bool made(uint64_t key, int64_t present) {
        if (seen_.size() >= kMost && !seen_.count(key)) forget(present);
        Seen& s = seen_[key];
        if (!s.pictures || present < s.last || present - s.last > kGap) s.pictures = 1;
        else if (present > s.last && s.pictures < kPictures) s.pictures++;
        s.last = present;
        return s.pictures >= kPictures;
    }
    size_t size() const { return seen_.size(); }

private:
    struct Seen {
        int64_t last = 0;
        int pictures = 0;
    };
    void forget(int64_t present) {
        for (auto it = seen_.begin(); it != seen_.end();) it = present - it->second.last > kGap || present < it->second.last ? seen_.erase(it) : std::next(it);
        if (seen_.size() >= kMost) seen_.clear();
    }
    std::unordered_map<uint64_t, Seen> seen_;
};

/// Whether a draw is more than one shape over the whole picture (a triangle or a quad): without one of those a new target has nothing in it
inline bool draws_a_part(int64_t vertices) { return vertices > 6; }

}  // namespace d3d
