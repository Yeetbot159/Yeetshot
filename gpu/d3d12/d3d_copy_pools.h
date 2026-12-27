// (longshot) Guest memory where the GPU cannot use it in place: an Xbox Series S refuses OpenExistingHeapFromAddress1. The
// game's pools then have a copy in memory of Direct3D's own, which the GPU reads and writes, and this keeps the two the same:
// - what the CPU wrote (the host's write watch: collected) goes into the copy;
// - what the GPU wrote goes back to guest memory once the GPU passed it (retired), before the game is told its work is done.
// A page both write is the hard case: copying it whole either way would undo the other's words. So a page a shader may write
// (mark) keeps a third copy, its bytes as both sides last had them, and a word that differs from it says whose it is.
// No Direct3D here: tests/test_d3d12_copy_pools.py runs it on plain memory.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace d3d {

/// n bytes (whole words) of guest memory g, its copy c and what both last held b, made the same: a word the GPU changed (c is not
/// b) goes to g, else one the CPU changed to c. The GPU wins a word both changed. Whether g changed
inline bool copy_merge(uint8_t* g, uint8_t* c, uint8_t* b, size_t n) {
    bool any = false;
    for (size_t at = 0; at < n; at += 64) {
        const size_t k = std::min<size_t>(64, n - at);
        if (!std::memcmp(c + at, b + at, k) && !std::memcmp(g + at, b + at, k)) continue;
        for (size_t i = at; i < at + k; i += 4) {
            uint32_t gw, cw, bw;
            std::memcpy(&gw, g + i, 4), std::memcpy(&cw, c + i, 4), std::memcpy(&bw, b + i, 4);
            if (cw != bw) {
                if (gw != cw) std::memcpy(g + i, &cw, 4), any = true;
                std::memcpy(b + i, &cw, 4);
            } else if (gw != bw) {
                std::memcpy(c + i, &gw, 4), std::memcpy(b + i, &gw, 4);
            }
        }
    }
    return any;
}

class CopyPools {
public:
    static constexpr uint64_t kPage = 4096, kSmall = 256 << 10;
    /// At most this many bytes of third copies: pages past it take the CPU's writes whole, and keep the GPU's to themselves
    explicit CopyPools(uint64_t base_cap) : cap(base_cap) {}

    /// Guest memory [lo, hi) (whole pages, at g) copied into c, which the GPU uses from now on. An older copy of some of it is
    /// what those bytes come from, and what the GPU still writes there by fence value `value` is brought over when it passed.
    /// What the older copy holds outside [lo, hi) stays its own (a pool beside this one)
    void add(uint64_t lo, uint64_t hi, uint8_t* g, uint8_t* c, uint64_t value) {
        if (lo >= hi) return;
        std::lock_guard lk(mu);
        std::memcpy(c, g, (size_t)(hi - lo));
        std::vector<std::unique_ptr<Run>> rest;
        for (auto it = runs.begin(); it != runs.end();) {
            Run& r = *it->second;
            if (r.hi <= lo || r.lo >= hi) {
                ++it;
                continue;
            }
            if (r.lo < lo) rest.push_back(part(r, r.lo, lo));
            if (r.hi > hi) rest.push_back(part(r, hi, r.hi));
            auto under = part(r, std::max(lo, r.lo), std::min(hi, r.hi));
            it = runs.erase(it);
            for (uint64_t p = under->lo; p < under->hi; p += kPage) {
                if (!under->base[(p - under->lo) / kPage]) continue;   // (the CPU's alone: guest memory has it)
                merge(*under, p);
                std::memcpy(c + (p - lo), under->g + (p - under->lo), kPage);
            }
            flag(*under, false);
            under->until = value;
            old.push_back(std::move(under));
        }
        for (auto& r : rest) {
            const uint64_t at_lo = r->lo;
            runs[at_lo] = std::move(r);
        }
        auto r = std::make_unique<Run>();
        r->lo = lo, r->hi = hi, r->g = g, r->c = c;
        r->base.resize((size_t)((hi - lo) / kPage));
        runs[lo] = std::move(r);
        // (what shaders were already said to write there: mark passes over a range it knows)
        for (const auto& [range, last] : written) third(std::max(lo, range.first), std::min(hi, range.second));
        for (const auto& [a, b] : large) third(std::max(lo, a), std::min(hi, b));
    }

    /// The copy in the n bytes at c is going: what the GPU wrote there last brought over (where another took its place), and the
    /// rest, with the game's pool freed, dropped
    void drop(const uint8_t* c, uint64_t n) {
        std::lock_guard lk(mu);
        const auto in = [&](const Run& r) { return r.c >= c && r.c < c + n; };
        for (size_t i = 0; i < old.size();) {
            if (!in(*old[i])) {
                i++;
                continue;
            }
            bring(*old[i]);
            free_bases(*old[i]);
            old.erase(old.begin() + (std::ptrdiff_t)i);
        }
        for (auto it = runs.begin(); it != runs.end();) {
            if (!in(*it->second)) {
                ++it;
                continue;
            }
            flag(*it->second, false);
            free_bases(*it->second);
            it = runs.erase(it);
        }
    }

    /// Work recorded for fence value `value` may write [lo, hi)
    void mark(uint64_t lo, uint64_t hi, uint64_t value) {
        if (lo >= hi) return;
        lo &= ~(kPage - 1), hi = (hi + kPage - 1) & ~(kPage - 1);
        std::lock_guard lk(mu);
        const bool small = hi - lo <= kSmall;
        if (small) {
            const auto [it, fresh] = written.try_emplace({lo, hi}, value);
            if (!fresh) {
                it->second = value;
                return;
            }
        } else {
            for (auto& [a, b] : large)
                if (a <= lo && b >= hi) return;
            large.push_back({lo, hi});
        }
        third(lo, hi);
    }

    /// The CPU wrote pages of [lo, hi)
    void collected(uint64_t lo, uint64_t hi) {
        std::lock_guard lk(mu);
        each(lo, hi, [&](Run& r, uint64_t p) {
            if (r.base[(p - r.lo) / kPage]) merge(r, p);
            else std::memcpy(r.c + (p - r.lo), r.g + (p - r.lo), kPage);
        });
    }

    /// The GPU passed fence value `value`: what the work up to it wrote goes back to guest memory. A range is looked at once more
    /// after the next value: the draw that marked it may have gone into the list after the one that was open
    void retired(uint64_t value) {
        std::lock_guard lk(mu);
        for (size_t i = 0; i < old.size();) {
            if (old[i]->until > value) {
                i++;
                continue;
            }
            bring(*old[i]);
            free_bases(*old[i]);
            old.erase(old.begin() + (std::ptrdiff_t)i);
        }
        for (auto it = written.begin(); it != written.end();) {
            if (it->second > value) {
                ++it;
                continue;
            }
            merge_range(it->first.first, it->first.second);
            it = it->second < value ? written.erase(it) : std::next(it);
        }
    }

    /// (each present) The large ranges, `most` bytes of them a call, one after the other: the game is not known to read them
    void step(uint64_t most) {
        std::lock_guard lk(mu);
        while (most && !large.empty()) {
            auto& [lo, hi] = large.front();
            const uint64_t n = std::min(most, hi - std::max(lo, at));
            const uint64_t from = std::max(lo, at);
            merge_range(from, from + n);
            most -= n, at = from + n;
            if (at >= hi) at = 0, large.erase(large.begin());   // (marked again by the next draw that may write it)
        }
    }

    /// Whether a page of [lo, hi) has a third copy (any thread, no lock)
    bool shared(uint64_t lo, uint64_t hi) const {
        for (uint64_t p = lo / kPage; p <= (hi - 1) / kPage; p++) {
            const std::atomic<uint64_t>* const f = p / kFlags < kChunks ? flags[p / kFlags].load(std::memory_order_acquire) : nullptr;
            if (f && f[p % kFlags / 64].load(std::memory_order_acquire) >> (p % 64) & 1) return true;
        }
        return false;
    }

    /// Guest memory [lo, lo + n), read into dst already, with the GPU's words over it that have not gone back yet
    void overlay(uint64_t lo, uint8_t* dst, uint64_t n) {
        std::lock_guard lk(mu);
        each(lo, lo + n, [&](Run& r, uint64_t p) {
            const uint8_t* const b = r.base[(p - r.lo) / kPage].get();
            if (!b) return;
            const uint8_t* const c = r.c + (p - r.lo);
            const uint64_t from = std::max(p, lo), to = std::min(p + kPage, lo + n);
            for (uint64_t w = (from - p) & ~3ull; w < to - p; w += 4) {
                if (!std::memcmp(c + w, b + w, 4)) continue;
                for (uint64_t i = std::max(w, from - p); i < std::min(w + 4, to - p); i++) dst[p + i - lo] = c[i];
            }
        });
    }

    /// The CPU's side of the back end writes n bytes at lo: in the copy too, as both sides' (guest memory is the caller's)
    void write(uint64_t lo, const uint8_t* src, uint64_t n) {
        std::lock_guard lk(mu);
        each(lo, lo + n, [&](Run& r, uint64_t p) {
            const uint64_t from = std::max(p, lo), to = std::min(p + kPage, lo + n);
            std::memcpy(r.c + (from - r.lo), src + (from - lo), (size_t)(to - from));
            if (uint8_t* const b = r.base[(p - r.lo) / kPage].get()) std::memcpy(b + (from - p), src + (from - lo), (size_t)(to - from));
        });
    }

    uint64_t base_bytes() const { return bases; }

private:
    struct Run {
        uint64_t lo = 0, hi = 0, until = 0;
        uint8_t* g = nullptr;
        uint8_t* c = nullptr;
        std::vector<std::unique_ptr<uint8_t[]>> base;   // (by page: null, no shader writes it)
    };
    static constexpr uint64_t kFlags = 1 << 15, kChunks = 1 << 13;   // (128 MB a chunk, 1 TB)

    Run* run_of(uint64_t p) {
        auto it = runs.upper_bound(p);
        if (it == runs.begin()) return nullptr;
        --it;
        return p < it->second->hi ? it->second.get() : nullptr;
    }
    /// f(run, page) for each page of [lo, hi) that has a copy
    template <class F> void each(uint64_t lo, uint64_t hi, F&& f) {
        for (uint64_t p = lo & ~(kPage - 1); p < hi;) {
            Run* const r = run_of(p);
            if (!r) {
                const auto next = runs.upper_bound(p);
                if (next == runs.end()) return;
                p = next->first;
                continue;
            }
            for (const uint64_t end = std::min(hi, r->hi); p < end; p += kPage) f(*r, p);
        }
    }
    /// The pages [lo, hi) of r as a run of their own, with their third copies
    static std::unique_ptr<Run> part(Run& r, uint64_t lo, uint64_t hi) {
        auto n = std::make_unique<Run>();
        n->lo = lo, n->hi = hi, n->until = r.until, n->g = r.g + (lo - r.lo), n->c = r.c + (lo - r.lo);
        const auto from = r.base.begin() + (std::ptrdiff_t)((lo - r.lo) / kPage);
        n->base.assign(std::make_move_iterator(from), std::make_move_iterator(from + (std::ptrdiff_t)((hi - lo) / kPage)));
        return n;
    }
    /// Third copies of the pages of [lo, hi) that have none, up to the cap
    void third(uint64_t lo, uint64_t hi) {
        each(lo, hi, [&](Run& r, uint64_t p) {
            auto& b = r.base[(p - r.lo) / kPage];
            if (b || bases + kPage > cap) return;
            b = std::make_unique<uint8_t[]>(kPage);
            // (the copy, not guest memory: a word the CPU wrote since the last collection still has to go across)
            std::memcpy(b.get(), r.c + (p - r.lo), kPage);
            bases += kPage;
            flag(p, true);
        });
    }
    bool merge(Run& r, uint64_t p) {
        return copy_merge(r.g + (p - r.lo), r.c + (p - r.lo), r.base[(p - r.lo) / kPage].get(), kPage);
    }
    void merge_range(uint64_t lo, uint64_t hi) {
        each(lo, hi, [&](Run& r, uint64_t p) {
            if (r.base[(p - r.lo) / kPage]) merge(r, p);
        });
    }
    /// What the GPU wrote into an older copy, into guest memory and the copy in its place
    void bring(Run& r) {
        for (uint64_t p = r.lo; p < r.hi; p += kPage) {
            uint8_t* const b = r.base[(p - r.lo) / kPage].get();
            if (!b) continue;
            Run* const now = run_of(p);
            if (!now) continue;   // (the game freed it: nothing goes there)
            const uint8_t* const c = r.c + (p - r.lo);
            uint8_t* const nb = now->base[(p - now->lo) / kPage].get();
            for (uint64_t i = 0; i < kPage; i += 4) {
                if (!std::memcmp(c + i, b + i, 4)) continue;
                std::memcpy(r.g + (p - r.lo) + i, c + i, 4);
                std::memcpy(now->c + (p - now->lo) + i, c + i, 4);
                if (nb) std::memcpy(nb + i, c + i, 4);
            }
        }
    }
    void free_bases(Run& r) {
        for (auto& b : r.base)
            if (b) b.reset(), bases -= kPage;
    }
    void flag(Run& r, bool on) {
        for (uint64_t p = r.lo; p < r.hi; p += kPage)
            if (r.base[(p - r.lo) / kPage]) flag(p, on);
    }
    void flag(uint64_t gpu, bool on) {
        const uint64_t p = gpu / kPage;
        if (p / kFlags >= kChunks) return;
        std::atomic<uint64_t>* f = flags[p / kFlags].load(std::memory_order_relaxed);
        if (!f) {
            chunks.push_back(std::make_unique<std::atomic<uint64_t>[]>(kFlags / 64));
            f = chunks.back().get();
            flags[p / kFlags].store(f, std::memory_order_release);
        }
        if (on) f[p % kFlags / 64].fetch_or(1ull << (p % 64), std::memory_order_release);
        else f[p % kFlags / 64].fetch_and(~(1ull << (p % 64)), std::memory_order_release);
    }

    std::mutex mu;
    std::map<uint64_t, std::unique_ptr<Run>> runs;   // (by start; none overlap)
    std::vector<std::unique_ptr<Run>> old;           // (another copy took their place; the GPU may still write them)
    std::map<std::pair<uint64_t, uint64_t>, uint64_t> written;   // (small ranges work writes, and the last value that does)
    std::vector<std::pair<uint64_t, uint64_t>> large;
    uint64_t at = 0;                                 // (where step goes on in the first of large)
    std::atomic<uint64_t> bases{0};
    const uint64_t cap;
    std::atomic<std::atomic<uint64_t>*> flags[kChunks]{};
    std::vector<std::unique_ptr<std::atomic<uint64_t>[]>> chunks;
};

}  // namespace d3d
