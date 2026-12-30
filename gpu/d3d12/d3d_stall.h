// (longshot) What the renderer waits for, so that a picture that stands still says why in the log: each long wait is written in
// a table while it lasts, and a thread of its own (d3d_stall.cpp) reads the table once a second. The counting is in ticks of
// that thread, not in the clock's time: a console stops the whole app, its threads too, and a wait is not longer for it.
// No Windows call here: tests/test_d3d12_stall.py runs it.
#pragma once
#include <atomic>
#include <cstdint>

namespace d3d {

/// The waits under way: any thread's, a few atomic stores each
class WaitTable {
public:
    static constexpr int kMost = 48;
    static constexpr uint32_t kSay[3] = {5, 20, 60};   // (ticks after which a wait is told)

    /// The wait's place, -1 when the table is full (it is then not told). what: a literal
    int begin(const char* what, uint64_t key) {
        for (int i = 0; i < kMost; i++) {
            Row& r = rows_[i];
            if (r.taken.load(std::memory_order_relaxed) || r.taken.exchange(true, std::memory_order_acquire)) continue;
            r.key.store(key, std::memory_order_relaxed);
            r.since.store(now_.load(std::memory_order_relaxed), std::memory_order_relaxed);
            r.said.store(0, std::memory_order_relaxed);
            r.what.store(what, std::memory_order_release);
            return i;
        }
        return -1;
    }
    void end(int i) {
        if (i < 0) return;
        rows_[i].what.store(nullptr, std::memory_order_relaxed);
        rows_[i].taken.store(false, std::memory_order_release);
    }
    /// (the watching thread) A second more: tell(what, key, seconds) for each wait that reached the next of kSay
    template <class Tell>
    void tick(Tell&& tell) {
        const uint32_t now = now_.fetch_add(1, std::memory_order_relaxed) + 1;
        for (Row& r : rows_) {
            const char* const what = r.what.load(std::memory_order_acquire);
            if (!what) continue;
            const uint32_t for_s = now - r.since.load(std::memory_order_relaxed);
            const int said = r.said.load(std::memory_order_relaxed);
            if (said >= 3 || for_s < kSay[said]) continue;
            r.said.store(said + 1, std::memory_order_relaxed);
            tell(what, r.key.load(std::memory_order_relaxed), for_s);
        }
    }

private:
    struct Row {
        std::atomic<bool> taken{false};
        std::atomic<const char*> what{nullptr};
        std::atomic<uint64_t> key{0};
        std::atomic<uint32_t> since{0};
        std::atomic<int> said{0};
    };
    Row rows_[kMost];
    std::atomic<uint32_t> now_{0};
};

/// Whether the GPU stands still: a value of the timeline sent to it and not reached, the same one, look after look
class GpuStill {
public:
    /// How many looks in a row it stood still. all_sent: the queue has all the work up to `signaled`
    int look(uint64_t reached, uint64_t signaled, bool all_sent) {
        if (!all_sent || reached >= signaled || reached != last_) looks_ = 0;
        else looks_++;
        last_ = reached;
        return looks_;
    }

private:
    uint64_t last_ = ~0ull;
    int looks_ = 0;
};

extern WaitTable waits;

/// A wait, or work another thread may wait for, for as long as this lives
struct Waiting {
    explicit Waiting(const char* what, uint64_t key = 0) : at(waits.begin(what, key)) {}
    ~Waiting() { waits.end(at); }
    Waiting(const Waiting&) = delete;
    Waiting& operator=(const Waiting&) = delete;
    const int at;
};

/// What the submit being replayed waited for so far (the replay's thread writes it, the watching one says it when a submit takes long)
struct SubmitWaits {
    std::atomic<int> n{0}, gone{0};   // pipelines waited for, and draws and dispatches that went on without theirs
    std::atomic<int64_t> ns{0};       // the first ones' time
    void begin() { n = 0, gone = 0, ns = 0; }
};
extern SubmitWaits submit_waits;

/// The watching thread, started once with the device
void stall_start();

}  // namespace d3d
