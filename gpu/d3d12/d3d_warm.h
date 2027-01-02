// (longshot) The compute pipelines an earlier run's driver took long to make, made ahead of the game asking for them
// (docs/d3d12.md section 3.7; d3d_pipestore.cpp warm_begin): which of them is waiting, being made or made, and who gets it. No D3D12
// here: tests/test_d3d12_warm.py runs it.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace d3d {

/// Whether a pipeline that took `ns` is one to make ahead: a quarter of a second or more, and it did end. Kokiri Forest asks for some
/// hundred of those at once, and the game goes at a picture in 10 s until they are made (issue 36). Past a minute and a half a compute one is
/// not, and past four a graphics one: the others would wait behind it
inline bool worth_warming(int64_t ns, bool graphics) { return ns >= 250'000'000 && ns < (graphics ? 240 : 90) * 1'000'000'000ll; }
/// Whether a graphics one is made after all the others: two of Kokiri Forest's take a Series S 64 to 113 s each, at every start, with what
/// they draw missing until then, and with the others behind them those would be missing too
inline bool warm_last(int64_t ns) { return ns >= 30'000'000'000; }
/// Whether it is a slow one, which is kept when memory is short
inline bool warm_slow(int64_t ns) { return ns >= 1'000'000'000; }
/// (bytes of its shaders) Whether near the memory limit it could not be made again: what is larger than d3d_pressure.h's kSmallPipe waits there for
/// the 80 to 200 MB its making takes, and may wait for the whole session. Kept it takes little: 7,830 let go gave back 107 MB in a Series
/// X's log, then 1,700 waited and 13 million draws were left out (https://github.com/yeetbot159/yeetshot/issues/90)
inline bool warm_large(size_t bytes) { return bytes > 32 * 1024; }
/// Whether there is a place for it beside the `kept` ones: the last quarter is the slow ones'
constexpr size_t kWarmMost = 512;
inline bool warm_place(size_t kept, int64_t ns) { return kept < (warm_slow(ns) ? kWarmMost : kWarmMost - kWarmMost / 4); }

/// Key: what a pipeline is known by; Made: a handle to it, null when the driver refused it
template <class Key, class Hash, class Made>
class WarmTable {
public:
    void add(const Key& k) {
        std::lock_guard<std::mutex> g(mu);
        all.try_emplace(k);
        any = true;
    }
    /// As add, then begin: k is about to be made on `thread`, whether an earlier run knew of it or not. false: it is made, being made,
    /// or the game's
    bool begin_new(const Key& k, void* thread) {
        add(k);
        return begin(k, thread);
    }
    /// The idle lane is about to make k on `thread`. false: the game asked for it first, and makes it itself
    bool begin(const Key& k, void* thread) {
        std::lock_guard<std::mutex> g(mu);
        const auto it = all.find(k);
        if (it == all.end() || it->second.state != kWaiting) return false;
        it->second.state = kMaking, it->second.thread = thread;
        return true;
    }
    /// slow: it is a warm_slow one, which drop leaves; large: a warm_large one, which only drop_large takes
    void end(const Key& k, Made made, bool slow, bool large = false) {
        {
            std::lock_guard<std::mutex> g(mu);
            Entry& e = all[k];
            e.state = kMade, e.made = made, e.thread = nullptr;
            e.spare = !made ? kNone : large ? kLarge : slow ? kSlow : kQuick;
            count(e.spare, 1);
        }
        cv.notify_all();
    }
    /// Memory is short: those made ahead that the game has not asked for go, each to free(made), the slow ones only with `all`, at the
    /// limit itself, slow_most of them at most. It makes them itself when it does. How many went
    template <class Free>
    size_t drop(Free&& free, bool all_of_them = false, size_t slow_most = SIZE_MAX) {
        if (!spares.load(std::memory_order_relaxed) && !(all_of_them && slows.load(std::memory_order_relaxed))) return 0;
        std::lock_guard<std::mutex> g(mu);
        size_t n = 0, slow = 0;
        for (auto& [k, e] : all) {
            const bool is_slow = e.spare == kSlow;
            if (e.spare == kNone || e.spare == kLarge || (is_slow && (!all_of_them || slow >= slow_most))) continue;
            free(e.made), e.made = Made{}, e.state = kTaken, e.spare = kNone, n++, slow += is_slow;
        }
        spares = 0, slows -= slow;
        return n;
    }
    /// The console's own end is near: `most` of the large ones the game has not asked for go
    template <class Free>
    size_t drop_large(Free&& free, size_t most) {
        if (!larges.load(std::memory_order_relaxed)) return 0;
        std::lock_guard<std::mutex> g(mu);
        size_t n = 0;
        for (auto& [k, e] : all) {
            if (n >= most) break;
            if (e.spare != kLarge) continue;
            free(e.made), e.made = Made{}, e.state = kTaken, e.spare = kNone, n++;
        }
        larges -= n;
        return n;
    }
    /// How many of the large ones it has not asked for are kept
    size_t large_kept() const { return larges.load(std::memory_order_relaxed); }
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
        count(e.spare, -1), e.spare = kNone;
        return e.made;
    }

private:
    enum State { kWaiting, kMaking, kMade, kTaken };
    enum Spare : uint8_t { kNone, kQuick, kSlow, kLarge };   // (made, and not asked for yet)
    struct Entry {
        State state = kWaiting;
        void* thread = nullptr;
        Made made{};
        Spare spare = kNone;
    };
    void count(Spare s, int n) {
        if (s != kNone) (s == kLarge ? larges : s == kSlow ? slows : spares) += (size_t)n;
    }
    std::atomic<size_t> spares{0}, slows{0}, larges{0};   // (how many are kQuick, kSlow, kLarge)
    std::mutex mu;
    std::condition_variable cv;
    std::unordered_map<Key, Entry, Hash> all;
    bool any = false;
};

}  // namespace d3d
