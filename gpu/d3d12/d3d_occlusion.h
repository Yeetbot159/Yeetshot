// (longshot) The game's occlusion queries (RX_D3D12_OCC_QUERIES): what of them needs no Direct3D. The game culls by them: it resets
// the samples-passed counter, draws an object's box into the depth alone, and has the count written to memory (rx_nvn.h
// NOP_RESET_COUNTER, NOP_REPORT_COUNTER), which it reads once its fence says so. As the Vulkan back end counts them (vk_replay.cpp
// "Real occlusion counts"): each draw from a reset to its report gets a query of its own, and a run whose count is not certain
// stays "visible", 4096: a wrong 0 is an object that vanishes, a wrong 4096 one drawn for nothing. tests/test_d3d12_occlusion.py
// runs this file.
#pragma once
#include <atomic>
#include <cstdint>
#include <deque>

namespace d3d {

constexpr uint64_t kOccVisible = 4096;     // (what every report says until its count is known)
constexpr uint64_t kOccUnread = ~0ull;     // (a query's word before the GPU wrote it: never a count)
constexpr uint32_t kOccRunMost = 256;      // (the most queries of one report: one that draws more is no box)

/// The draws from a queue's samples-passed reset to its report (a queue's state; replay_mu)
struct OccRun {
    uint64_t first = 0;   // (its queries' numbers: [first, first + n))
    uint32_t n = 0;
    bool open = false;
    bool unknown = false;   // (a draw of it was not counted: its report stays "visible")

    void reset() { *this = {}, open = true; }
    /// Query q is the next of its draws'. Another queue's in between: what the run counted is no longer one piece
    void took(uint64_t q) {
        if (!n) first = q;
        else if (q != first + n) unknown = true;
        n++;
    }
    bool full() const { return n >= kOccRunMost; }
    bool counted() const { return open && n && !unknown; }
};

/// The queries' numbers, handed out in turn and used again once the GPU is past the command list that had them, and their counts as
/// the GPU copied them (words: one for each of the heap's queries, in memory both see). replay_mu's, but for sum
class OccRing {
public:
    void start(volatile uint64_t* words, uint64_t size) { words_ = words, size_ = size; }

    /// A query for a draw that is recorded now; false when the GPU still has them all. passed(): the last list it finished
    template <class Passed>
    bool take(Passed&& passed, uint64_t* q) {
        const uint64_t at = next_.load(std::memory_order_relaxed);
        if (at - tail_ >= size_)
            for (const uint64_t done = passed(); !sent_.empty() && sent_.front().value <= done; sent_.pop_front()) tail_ = sent_.front().end;
        if (at - tail_ >= size_) return false;
        // (the number first, then the word: sum, on its thread, looks at them the other way round)
        next_.store(at + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        words_[at % size_] = kOccUnread;
        *q = at;
        return true;
    }
    /// The open list ends, as the GPU's timeline value `value`: copy(slot, count) for each piece of the heap it used (two where they
    /// wrap)
    template <class Copy>
    void list_ends(uint64_t value, Copy&& copy) {
        const uint64_t end = next_.load(std::memory_order_relaxed);
        if (end == listed_) return;
        const uint64_t slot = listed_ % size_, n = end - listed_, head = n < size_ - slot ? n : size_ - slot;
        copy(slot, head);
        if (n > head) copy(0, n - head);
        sent_.push_back({end, value});
        listed_ = end;
    }
    /// (any thread, the GPU past the lists they were in) the counts of [first, first + n) together; false when one is not there: its
    /// list never ran (a lost device), or its number was given to another draw since
    bool sum(uint64_t first, uint64_t n, uint64_t* out) const {
        uint64_t total = 0;
        bool all = true;
        for (uint64_t i = 0; i < n; i++) {
            const uint64_t w = words_[(first + i) % size_];
            if (w == kOccUnread) all = false;
            else total += w;
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (!all || next_.load(std::memory_order_relaxed) - first > size_) return false;
        *out = total;
        return true;
    }

private:
    struct Sent {
        uint64_t end, value;
    };
    volatile uint64_t* words_ = nullptr;
    uint64_t size_ = 0, tail_ = 0, listed_ = 0;   // (tail_: the first number the GPU may still have)
    std::atomic<uint64_t> next_{0};
    std::deque<Sent> sent_;
};

/// Whether a slot still holds the "visible" its report wrote, time and all: a newer report, or the game's own write, stands
inline bool occ_slot_waits(const uint64_t now[2], uint64_t time) { return now[0] == kOccVisible && now[1] == time; }

}  // namespace d3d
