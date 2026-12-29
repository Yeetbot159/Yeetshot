// (longshot) What the renderer does as the process nears RX_D3D12_HARD_LIMIT_MB, the memory a console lets the app have (past it
// an allocation fails, and the graphics driver may stop): how near it is, and how many shaders are made at once then. No Windows
// call here: tests/test_d3d12_pressure.py runs it.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>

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

/// Whether another worker takes the place of one that is stuck in the driver's compiler, which keeps its memory, some hundred MB:
/// 8 at most. Near the limit only when every worker is stuck (`free` the ones that are not): one goes on, as pressure_workers says
inline bool pressure_replaces(int level, int free, int replaced) { return replaced < 8 && (level < 1 || free <= 0); }

/// How long until the memory is counted again, in ms (a count takes some 50 ms): a scene's load takes some 400 MB in a few seconds
inline int pressure_count_ms(uint64_t used_mb, uint64_t limit_mb) {
    return limit_mb && used_mb + 900 >= limit_mb ? 500 : 2000;
}

/// The memory in use now, from two counts, each some time old: the process's own (its private memory, which takes some 50 ms) and
/// the console's, the one its limit is held to, which has the game's code in it too. What the renderer made since a count is
/// added to it, and the larger counts: three textures made between two counts went past the limit unseen. Any thread
class MemoryCount {
public:
    enum Of { kOwn, kConsole };
    /// A count, in bytes, by ask() (0: it does not say, nothing changes). What was made before it is in it; what is made while it
    /// runs may be or not, and stays added. One at a time: two that took back the same bytes would have made it less than none
    template <class Ask>
    void count(Of i, Ask&& ask) {
        std::lock_guard<std::mutex> one(at_[i].counting);
        const uint64_t before = at_[i].made.load(std::memory_order_relaxed);
        const uint64_t bytes = ask();
        if (!bytes) return;
        at_[i].bytes.store(bytes, std::memory_order_relaxed);
        at_[i].made.fetch_sub(before, std::memory_order_relaxed);
    }
    void add(uint64_t bytes) {
        for (Count& c : at_) c.made.fetch_add(bytes, std::memory_order_relaxed);
    }
    uint64_t now() const { return (std::max)(sum(at_[kOwn]), sum(at_[kConsole])); }
    /// Whether that many more stay within the limit (0: none is set)
    bool fits(uint64_t bytes, uint64_t limit) const { return !limit || now() + bytes <= limit; }

private:
    struct Count {
        std::atomic<uint64_t> bytes{0}, made{0};
        std::mutex counting;
    } at_[2];
    static uint64_t sum(const Count& c) { return c.bytes.load(std::memory_order_relaxed) + c.made.load(std::memory_order_relaxed); }
};

/// The ranges of memory [lo, hi) no copy could be made of for want of room, each tried again after a while, not at the next draw
/// that needs it: at the limit every one of some thousand draws a frame tried again, and each try asks the system for the range's
/// pages and gives the renderer's spare resources up. What needs less than was refused is tried at once. One thread at a time
class NoRoom {
public:
    static constexpr int64_t kWaitNs = 100'000'000;
    void refused(uint64_t lo, uint64_t hi, int64_t now) {
        if (at_.size() >= 1024) std::erase_if(at_, [now](const auto& r) { return now - r.second.at >= kWaitNs; });
        at_[lo] = {hi, now};
    }
    bool waits(uint64_t lo, uint64_t hi, int64_t now) {
        const auto it = at_.find(lo);
        if (it == at_.end()) return false;
        if (now - it->second.at < kWaitNs) return hi >= it->second.hi;
        at_.erase(it);
        return false;
    }

private:
    struct Refused {
        uint64_t hi;
        int64_t at;
    };
    std::map<uint64_t, Refused> at_;
};

}  // namespace d3d
