// (longshot) Why draws and dispatches are left out, counted by reason: the log said how many, and a player's log could not tell a
// dispatch with nothing to do from an effect that is missing. No Direct3D here: tests/test_d3d12_left_out.py runs it.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace d3d {

/// Any thread notes; one thread asks (line). The reasons are string literals: a slot is a text's for good
class WhyCount {
public:
    void note(const char* why) {
        for (Slot& s : slots_) {
            const char* has = s.why.load(std::memory_order_acquire);
            if (!has && s.why.compare_exchange_strong(has, why)) has = why;   // (else has: what another thread put there)
            if (has != why && std::strcmp(has, why)) continue;
            s.n.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        others_.fetch_add(1, std::memory_order_relaxed);
    }
    /// The reasons since the last call, the most first ("120 its pipeline is being made, 3 no pipeline"); empty: none
    std::string line() {
        std::vector<std::pair<int64_t, const char*>> v;
        for (Slot& s : slots_)
            if (const char* why = s.why.load(std::memory_order_acquire))
                if (const int64_t n = s.n.exchange(0, std::memory_order_relaxed)) v.push_back({n, why});
        if (const int64_t n = others_.exchange(0, std::memory_order_relaxed)) v.push_back({n, "for other reasons"});
        std::stable_sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::string out;
        for (const auto& [n, why] : v) out += (out.empty() ? "" : ", ") + std::to_string(n) + " " + why;
        return out;
    }

private:
    struct Slot {
        std::atomic<const char*> why{nullptr};
        std::atomic<int64_t> n{0};
    };
    std::array<Slot, 48> slots_;
    std::atomic<int64_t> others_{0};
};

}  // namespace d3d
