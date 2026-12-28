// (longshot) The guest memory that dispatches left out were to write (d3d_draw.cpp LeftOut: whatever left them out). An indirect
// dispatch or mesh draw whose group counts lie there is left out too: they are whatever the memory held, and a GPU given such a
// count runs until its driver calls it hung (https://github.com/yeetbot159/yeetshot/issues/21;
// tests/test_d3d12_unwritten_args.py). Replay_mu's.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace d3d {

class Unwritten {
    struct Range {
        uint64_t lo, hi;
        int64_t present;   // (when it was left out)
    };
    static constexpr int64_t kKept = 120;     // (presents: a dispatch no longer in the frame holds nothing up for good)
    static constexpr size_t kMost = 1024;     // (the oldest go first)
    std::vector<Range> v;

public:
    bool empty() const { return v.empty(); }
    size_t size() const { return v.size(); }

    /// A dispatch that writes [lo, hi) was left out at this present
    void left(uint64_t lo, uint64_t hi, int64_t present) {
        if (lo >= hi) return;
        for (Range& r : v)
            if (r.lo == lo && r.hi == hi) return void(r.present = present);
        if (v.size() >= kMost) v.erase(v.begin(), v.begin() + kMost / 4);
        v.push_back({lo, hi, present});
    }

    /// One that ran wrote [lo, hi)
    void written(uint64_t lo, uint64_t hi) {
        for (size_t i = v.size(); i-- > 0;) {   // (from the end: what a cut adds there is not looked at again)
            const Range r = v[i];
            if (r.hi <= lo || hi <= r.lo) continue;
            v[i] = v.back(), v.pop_back();
            if (r.lo < lo) v.push_back({r.lo, lo, r.present});
            if (hi < r.hi) v.push_back({hi, r.hi, r.present});
        }
    }

    /// Whether any of the n bytes at addr are such a dispatch's
    bool holds(uint64_t addr, uint64_t n, int64_t present) {
        if (v.empty()) return false;
        v.erase(std::remove_if(v.begin(), v.end(), [&](const Range& r) { return present - r.present > kKept; }), v.end());
        return std::any_of(v.begin(), v.end(), [&](const Range& r) { return r.lo < addr + n && addr < r.hi; });
    }
};

}  // namespace d3d
