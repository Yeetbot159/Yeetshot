// (longshot) The compute pipelines an earlier run's driver took long to make, made ahead of the game asking for them
// (docs/d3d12.md section 3.7; d3d_pipestore.cpp warm_begin): which of them is waiting, being made or made, and who gets it. No D3D12
// here: tests/test_d3d12_warm.py runs it.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace d3d {

/// Whether a pipeline that took `ns` is one to make ahead: a second or more, and it did end within the minute after which a
/// program's is not asked for again (d3d_jobs.cpp kEndless)
inline bool worth_warming(int64_t ns) { return ns >= 1'000'000'000 && ns < 60'000'000'000; }

/// Key: what a pipeline is known by; Made: a handle to it, null when the driver refused it
template <class Key, class Hash, class Made>
class WarmTable {
public:
    void add(const Key& k) {
        std::lock_guard<std::mutex> g(mu);
        all.try_emplace(k);
        any = true;
    }
    /// The idle lane is about to make k on `thread`. false: the game asked for it first, and makes it itself
    bool begin(const Key& k, void* thread) {
        std::lock_guard<std::mutex> g(mu);
        const auto it = all.find(k);
        if (it == all.end() || it->second.state != kWaiting) return false;
        it->second.state = kMaking, it->second.thread = thread;
        return true;
    }
    void end(const Key& k, Made made) {
        {
            std::lock_guard<std::mutex> g(mu);
            Entry& e = all[k];
            e.state = kMade, e.made = made, e.thread = nullptr;
        }
        cv.notify_all();
    }
    /// The game asks for k: what was made of it. One being made is waited for, hurry(its thread) first, not made a second time
    /// beside it. Nothing: not one of these, refused, or not begun, which is the caller's to make then
    template <class Hurry>
    std::optional<Made> take(const Key& k, Hurry&& hurry) {
        std::unique_lock<std::mutex> lk(mu);
        if (!any) return std::nullopt;
        const auto it = all.find(k);
        if (it == all.end()) return std::nullopt;
        Entry& e = it->second;   // (stays where it is: none is erased)
        if (e.state == kWaiting) e.state = kTaken;
        if (e.state == kTaken) return std::nullopt;
        if (e.state == kMaking) {
            hurry(e.thread);
            cv.wait(lk, [&] { return e.state == kMade; });
        }
        if (!e.made) return std::nullopt;
        return e.made;
    }

private:
    enum State { kWaiting, kMaking, kMade, kTaken };
    struct Entry {
        State state = kWaiting;
        void* thread = nullptr;
        Made made{};
    };
    std::mutex mu;
    std::condition_variable cv;
    std::unordered_map<Key, Entry, Hash> all;
    bool any = false;
};

}  // namespace d3d
