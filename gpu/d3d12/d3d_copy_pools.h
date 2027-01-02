// (longshot) Guest memory where the GPU cannot use it in place: an Xbox Series S refuses OpenExistingHeapFromAddress1. The
// game's pools then have a copy in memory of Direct3D's own, which the GPU reads and writes, and this keeps the two the same:
// - what the CPU wrote (the host's write watch: collected) goes into the copy;
// - what the GPU wrote goes back to guest memory once the GPU passed it (retired), before the game is told its work is done.
// A page both write is the hard case: copying it whole either way would undo the other's words. So a page a shader may write
// (mark) keeps a third copy, its bytes as both sides last had them, and a word that differs from it says whose it is.
// Guest pages that are only reserved (the game never touched them, or freed them) are not read: a read would commit them, and
// they hold zeros. On a console with 5 GB for everything, a page and its copy would be paid for before the game used it.
// No Direct3D here: tests/test_d3d12_copy_pools.py runs it on plain memory.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#ifdef __AVX2__
#include <immintrin.h>
#endif

namespace d3d {

/// n bytes (whole words) of guest memory g, its copy c and what both last held b, made the same: a word the GPU changed (c is not
/// b) goes to g, else one the CPU changed to c. The GPU wins a word both changed. Whether g changed. A word is stored only on the
/// side it goes to: the CPU, and the GPU, may be writing the words beside it
inline bool copy_merge(uint8_t* g, uint8_t* c, uint8_t* b, size_t n) {
    bool any = false;
    size_t at = 0;
#ifdef __AVX2__
    const auto load = [](const uint8_t* p) { return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)); };
    for (; at + 128 <= n; at += 128) {
        __m256i differs = _mm256_setzero_si256();
        for (size_t i = at; i < at + 128; i += 32) {
            const __m256i old = load(b + i);
            differs = _mm256_or_si256(differs, _mm256_or_si256(_mm256_xor_si256(load(c + i), old), _mm256_xor_si256(load(g + i), old)));
        }
        if (_mm256_testz_si256(differs, differs)) continue;
        for (size_t i = at; i < at + 128; i += 32) {
            const __m256i gw = load(g + i), cw = load(c + i), old = load(b + i), ones = _mm256_set1_epi32(-1);
            const __m256i gpu = _mm256_xor_si256(_mm256_cmpeq_epi32(cw, old), ones);
            const __m256i to_g = _mm256_andnot_si256(_mm256_cmpeq_epi32(gw, cw), gpu);
            const __m256i to_c = _mm256_andnot_si256(_mm256_or_si256(gpu, _mm256_cmpeq_epi32(gw, old)), ones);
            if (!_mm256_testz_si256(to_g, to_g)) _mm256_maskstore_epi32(reinterpret_cast<int*>(g + i), to_g, cw), any = true;
            if (!_mm256_testz_si256(to_c, to_c)) _mm256_maskstore_epi32(reinterpret_cast<int*>(c + i), to_c, gw);
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(b + i), _mm256_blendv_epi8(gw, cw, gpu));
        }
    }
#endif
    for (; at < n; at += 64) {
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

/// The whole blocks [first, second) to open next in a pool that is open in runs (sorted, r->lo and r->hi), so that one buffer holds
/// [lo, hi) of it: with the runs it reaches into, whose place it takes, and room past it, a quarter of it and 1 MB at least, up to
/// the pool's end. parts: a pool there was no room for whole. A run beside it stays as it is then: every neighbour taken in would be
/// copied again, both copies there at once, until the parts are the whole pool there is no room for
template <class Runs>
std::pair<uint64_t, uint64_t> next_run(const Runs& runs, uint64_t lo, uint64_t hi, uint64_t end, uint64_t block, bool parts) {
    uint64_t a = lo & ~(block - 1), b = std::min((hi + block - 1) & ~(block - 1), end);
    const auto hull = [&] {
        for (bool more = true; more;) {
            more = false;
            for (const auto& r : runs)
                if ((parts ? r->lo < b && r->hi > a : r->lo <= b && r->hi >= a) && (r->lo < a || r->hi > b))
                    a = std::min(a, r->lo), b = std::max(b, r->hi), more = true;
        }
    };
    hull();
    uint64_t to = std::min(end, b + std::max<uint64_t>(1ull << 20, (b - a) / 4 & ~(block - 1)));
    if (parts)
        for (const auto& r : runs)
            if (r->lo >= b) to = std::min(to, r->lo);
    b = to;
    if (!parts) hull();
    return {a, b};
}

/// Whether all n bytes at p are zero
inline bool block_all_zero(const uint8_t* p, size_t n) {
    return !n || (!p[0] && (n == 1 || !std::memcmp(p, p + 1, n - 1)));
}

/// Merge adjacent sorted runs separated by the smallest gaps until at most max_runs remain
inline void coalesce_runs(std::vector<std::pair<uint64_t, uint64_t>>& runs, size_t max_runs) {
    while (runs.size() > max_runs) {
        size_t best = 0;
        uint64_t best_gap = runs[1].first - runs[0].second;
        for (size_t i = 1; i + 1 < runs.size(); ++i) {
            const uint64_t gap = runs[i + 1].first - runs[i].second;
            if (gap < best_gap) best = i, best_gap = gap;
        }
        runs[best].second = runs[best + 1].second;
        runs.erase(runs.begin() + (std::ptrdiff_t)(best + 1));
    }
}

/// How many of the n bytes at p are in blocks of 64 KB with nothing but zeros in them
inline uint64_t zero_blocks(const uint8_t* p, uint64_t n) {
    constexpr uint64_t kBlock = 64 << 10;
    uint64_t zero = 0;
    for (uint64_t at = 0; at < n; at += kBlock) {
        const size_t k = (size_t)std::min(kBlock, n - at);
        if (block_all_zero(p + at, k)) zero += k;
    }
    return zero;
}

class CopyPools {
public:
    static constexpr uint64_t kPage = 4096, kSmall = 256 << 10;
    /// At most this many bytes of third copies: pages past it take the CPU's writes whole, and keep the GPU's to themselves
    /// held_at(p, n, &held): how many of the n bytes of guest memory from p on are alike, all with memory behind them (held) or
    /// all without; null: all of guest memory has
    using HeldAt = uint64_t (*)(const uint8_t* p, uint64_t n, bool* held);
    explicit CopyPools(uint64_t base_cap, HeldAt held = nullptr) : cap(base_cap), held_at(held) {}

    /// Guest memory [lo, hi) (whole pages, at g) copied into c (zeros until now), which the GPU uses from now on. An older copy of some of it is
    /// what those bytes come from, and what the GPU still writes there by fence value `value` is brought over when it passed.
    /// What the older copy holds outside [lo, hi) stays its own (a pool beside this one). empty: how much of it holds nothing but zeros
    void add(uint64_t lo, uint64_t hi, uint8_t* g, uint8_t* c, uint64_t value, uint64_t* empty = nullptr) {
        if (lo >= hi) return;
        const Front lk(*this);
        for (uint64_t at = 0; at < hi - lo;) {
            bool held = true;
            const uint64_t n = alike(g + at, hi - lo - at, &held);
            if (held) std::memcpy(c + at, g + at, (size_t)n);
            if (empty) *empty += held ? zero_blocks(g + at, n) : n;
            at += n;
        }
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
                if (!merge(*under, p)) continue;   // (the GPU wrote nothing there: guest memory has it)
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
        for (const Marked& m : large) third(std::max(lo, m.lo), std::min(hi, m.hi));
    }

    /// The copy in the n bytes at c is going: what the GPU wrote there last brought over (where another took its place), and the
    /// rest, with the game's pool freed, dropped
    void drop(const uint8_t* c, uint64_t n) {
        const Front lk(*this);
        bool freed = false;
        const auto in = [&](const Run& r) { return r.c >= c && r.c < c + n; };
        for (size_t i = 0; i < old.size();) {
            if (!in(*old[i])) {
                i++;
                continue;
            }
            bring(*old[i]);
            if (free_bases(*old[i])) freed = true;
            old.erase(old.begin() + (std::ptrdiff_t)i);
        }
        for (auto it = runs.begin(); it != runs.end();) {
            if (!in(*it->second)) {
                ++it;
                continue;
            }
            flag(*it->second, false);
            if (free_bases(*it->second)) freed = true;
            it = runs.erase(it);
        }
        if (freed && cap_hit) retry_third();
    }

    /// Work recorded for fence value `value` may write [lo, hi). One thread at a time (the replay's: a draw's written views, most of
    /// them marked at this value before, which takes no lock)
    void mark(uint64_t lo, uint64_t hi, uint64_t value) {
        if (lo >= hi) return;
        lo &= ~(kPage - 1), hi = (hi + kPage - 1) & ~(kPage - 1);
        // (what is known of a range is forgotten once its value passed, and never while it is the open list's)
        Marked& seen = marked[((lo / kPage) * 0x9E3779B97F4A7C15ull ^ (hi / kPage) * 0xC2B2AE3D27D4EB4Full) >> 56];
        if (seen.lo == lo && seen.hi == hi && seen.value == value) return;
        const Front lk(*this);
        seen = {lo, hi, value};
        if (hi - lo <= kSmall) {
            const auto [it, fresh] = written.try_emplace({lo, hi}, value);
            it->second = value;
            if (!fresh) return;
        } else {
            for (Marked& m : large)
                if (m.lo <= lo && m.hi >= hi) {
                    m.value = std::max(m.value, value);
                    return;
                }
            large.push_back({lo, hi, value});
        }
        third(lo, hi);
    }

    /// mark, for work that is not a shader's: only while half the third copies stay for theirs. false: nothing is marked. In ranges
    /// retired brings back before the game hears of them, however large it is
    bool mark_spare(uint64_t lo, uint64_t hi, uint64_t value) {
        lo &= ~(kPage - 1), hi = (hi + kPage - 1) & ~(kPage - 1);
        {
            const Front lk(*this);
            uint64_t need = 0, held = 0;
            each(lo, hi, [&](Run& r, uint64_t p) { held += kPage, need += r.base[(p - r.lo) / kPage] ? 0 : kPage; });
            if (held != hi - lo || (need && bases + need > cap / 2)) return false;
        }
        for (uint64_t p = lo; p < hi; p += kSmall) mark(p, std::min(hi, p + kSmall), value);
        return true;
    }

    struct Pass;
    /// What the game freed last (any thread, before each time it frees), for the passes to forget
    struct Freed {
        static constexpr uint64_t kLast = 64;
        void add(const uint8_t* lo, const uint8_t* hi) {
            std::lock_guard lk(mu);
            const uint64_t n = count.load(std::memory_order_relaxed);
            last[n % kLast] = {lo, hi};
            count.store(n + 1, std::memory_order_release);
        }

    private:
        friend struct Pass;
        std::mutex mu;
        std::atomic<uint64_t> count{0};
        std::array<std::pair<const uint8_t*, const uint8_t*>, kLast> last{};
    };

    /// Guest memory one pass over the CPU's writes was told has memory behind it: held_at walks all that is alike from a page on
    /// (Windows, page by page), and asked for every written run it was most of what a pass took. Only what is held is kept, and
    /// until the game frees it (again): a page it frees meanwhile is committed again by the read, as one freed just after the
    /// question is
    struct Pass {
        /// A pass begins: of what the ones before were told, what the game freed since is forgotten (all of it, when that was more
        /// than Freed keeps), and each answer after kKept passes (one asked for between Freed::add and the freeing is wrong until
        /// then). Each pass asked anew, at every submit: 4 % of the replay thread's time on a Series S. One answer kept, and
        /// forgotten with whatever the game freed: still asked 1.2 times a submit on a Series X, over half of what a pass took
        static constexpr int kKept = 32;
        static constexpr size_t kRanges = 16;
        void begin(Freed& freed) {
            for (Range& r : ranges)
                if (r.from && ++r.passes >= kKept) r = {};
            if (freed.count.load(std::memory_order_acquire) == seen) return;
            std::lock_guard lk(freed.mu);
            const uint64_t n = freed.count.load(std::memory_order_relaxed);
            if (n - seen > Freed::kLast) ranges.fill({});
            else
                for (; seen < n; seen++) forget(freed.last[seen % Freed::kLast].first, freed.last[seen % Freed::kLast].second);
            seen = n;
        }

    private:
        friend class CopyPools;
        struct Range {
            const uint8_t *from = nullptr, *to = nullptr;
            int passes = 0;
        };
        /// The end of the known range p is in; null: none
        const uint8_t* known(const uint8_t* p) const {
            for (const Range& r : ranges)
                if (p >= r.from && p < r.to) return r.to;
            return nullptr;
        }
        /// (in a free place, else the oldest's)
        void keep(const Range& k) {
            if (k.from >= k.to) return;
            Range* at = &ranges[0];
            for (Range& r : ranges) {
                if (!r.from) {
                    at = &r;
                    break;
                }
                if (r.passes > at->passes) at = &r;
            }
            *at = k;
        }
        void forget(const uint8_t* lo, const uint8_t* hi) {
            for (Range& r : ranges) {
                if (!r.from || hi <= r.from || lo >= r.to) continue;
                const Range was = r;
                r = {};
                // (the two sides of it; the second may take another's place, which only costs a question)
                if (was.from < lo) keep({was.from, lo, was.passes});
                if (hi < was.to) keep({hi, was.to, was.passes});
            }
        }
        std::array<Range, kRanges> ranges{};
        uint64_t seen = 0;
    };

    /// The CPU wrote pages of [lo, hi)
    void collected(uint64_t lo, uint64_t hi, Pass* pass = nullptr) {
        const Front lk(*this);
        uint64_t known = 0;   // (guest pages before it, from the last asked about on, are as `held` says)
        bool held = true;
        const Run* of = nullptr;
        each(lo, hi, [&](Run& r, uint64_t p) {
            uint8_t *const g = r.g + (p - r.lo), *const c = r.c + (p - r.lo), *const b = r.base[(p - r.lo) / kPage].get();
            if (&r != of || p >= known) of = &r, known = p + alike(g, std::min(hi, r.hi) - p, &held, pass);
            if (held) {
                if (b) copy_merge(g, c, b, kPage);
                else std::memcpy(c, g, kPage);
            } else if (b && std::memcmp(c, b, kPage)) {   // (freed with the GPU's words on their way back: they go there)
                copy_merge(g, c, b, kPage);
            } else {
                std::memset(c, 0, kPage);
                if (b) std::memset(b, 0, kPage);
            }
        });
    }

    /// The GPU passed fence value `value`: what the work up to it wrote goes back to guest memory. A range is looked at once more
    /// after the next value: the draw that marked it may have gone into the list after the one that was open. One thread at a
    /// time; the lock is let go between parts of kSlice, so that the draws' thread does not wait for all of it
    void retired(uint64_t value) {
        {
            std::lock_guard lk(mu);
            passed = std::max(passed, value);
            bool freed = false;
            for (size_t i = 0; i < old.size();) {
                if (old[i]->until > value) {
                    i++;
                    continue;
                }
                bring(*old[i]);
                if (free_bases(*old[i])) freed = true;
                old.erase(old.begin() + (std::ptrdiff_t)i);
            }
            due.clear();
            for (auto it = written.begin(); it != written.end();) {   // (by start: views that overlap are one range)
                if (it->second > value) {
                    ++it;
                    continue;
                }
                const auto [lo, hi] = it->first;
                if (!due.empty() && lo <= due.back().second) due.back().second = std::max(due.back().second, hi);
                else due.push_back({lo, hi});
                it = it->second < value ? written.erase(it) : std::next(it);
            }
            if (freed && cap_hit) retry_third();
        }
        for (const auto& [lo, hi] : due)
            for (uint64_t p = lo; p < hi; p += kSlice) {
                while (waiting.load(std::memory_order_acquire)) std::this_thread::yield();
                std::lock_guard lk(mu);
                merge_range(p, std::min(hi, p + kSlice));
            }
    }

    /// (after each present, on the retirer's thread) The large ranges, `most` bytes of them a call, one after the other: the game is
    /// not known to read them. One is forgotten once it was looked at whole after its work had passed, as the small ones are
    void step(uint64_t most) {
        for (size_t left = ~size_t{0}; most && left;) {
            while (waiting.load(std::memory_order_acquire)) std::this_thread::yield();
            std::lock_guard lk(mu);
            left = std::min(left, large.size());   // (each at most once a call)
            if (!left) return;
            const Marked m = large.front();
            if (!at) at = m.lo, at_passed = passed;
            const uint64_t n = std::min({most, kSlice, m.hi - at});
            merge_range(at, at + n);
            most -= n, at += n;
            if (at < m.hi) continue;
            at = 0, left--;
            large.erase(large.begin());
            if (m.value >= at_passed) large.push_back(m);
        }
    }

    /// The first byte of [lo, hi) whose page has a third copy; hi: none has (any thread, no lock)
    uint64_t clear_to(uint64_t lo, uint64_t hi) const {
        for (uint64_t p = lo / kPage; p * kPage < hi;) {
            const std::atomic<uint64_t>* const f = p / kFlags < kChunks ? flags[p / kFlags].load(std::memory_order_acquire) : nullptr;
            if (!f) {   // (none in this chunk)
                p = (p / kFlags + 1) * kFlags;
                continue;
            }
            if (const uint64_t w = f[p % kFlags / 64].load(std::memory_order_acquire) >> (p % 64))
                return std::min(hi, std::max(lo, (p + (uint64_t)std::countr_zero(w)) * kPage));
            p = (p | 63) + 1;
        }
        return hi;
    }
    /// Whether a page of [lo, hi) has a third copy (any thread, no lock)
    bool shared(uint64_t lo, uint64_t hi) const { return clear_to(lo, hi) < hi; }

    /// Guest memory [lo, lo + n), read into dst already, with the GPU's words over it that have not gone back yet
    void overlay(uint64_t lo, uint8_t* dst, uint64_t n) {
        const Front lk(*this);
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
        const Front lk(*this);
        each(lo, lo + n, [&](Run& r, uint64_t p) {
            const uint64_t from = std::max(p, lo), to = std::min(p + kPage, lo + n);
            std::memcpy(r.c + (from - r.lo), src + (from - lo), (size_t)(to - from));
            if (uint8_t* const b = r.base[(p - r.lo) / kPage].get()) std::memcpy(b + (from - p), src + (from - lo), (size_t)(to - from));
        });
    }

    uint64_t base_bytes() const { return bases; }

private:
    struct Marked {
        uint64_t lo = 0, hi = 0, value = 0;
    };
    /// The lock, for all but the retirer's merges: they wait for whoever wants it
    struct Front {
        CopyPools& p;
        explicit Front(CopyPools& of) : p(of) {
            p.waiting.fetch_add(1, std::memory_order_acq_rel);
            p.mu.lock();
            p.waiting.fetch_sub(1, std::memory_order_acq_rel);
        }
        ~Front() { p.mu.unlock(); }
        Front(const Front&) = delete;
        Front& operator=(const Front&) = delete;
    };
    static constexpr uint64_t kSlice = 64 << 10;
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
            if (b) return;
            if (bases + kPage > cap) {
                cap_hit = true;
                return;
            }
            b = std::make_unique<uint8_t[]>(kPage);
            // (the copy, not guest memory: a word the CPU wrote since the last collection still has to go across)
            std::memcpy(b.get(), r.c + (p - r.lo), kPage);
            bases += kPage;
            flag(p, true);
        });
    }
    /// Re-try third copies for tracked ranges once retiring or dropping freed base pages (mu held)
    void retry_third() {
        cap_hit = false;
        for (const auto& [range, last] : written) third(range.first, range.second);
        for (const Marked& m : large) third(m.lo, m.hi);
    }
    /// What the GPU wrote in page p, if anything (whether it did), to guest memory: which is not looked at otherwise, as what the
    /// CPU wrote there comes with the collection of its writes
    bool merge(Run& r, uint64_t p) {
        uint8_t *const c = r.c + (p - r.lo), *const b = r.base[(p - r.lo) / kPage].get();
        if (!b || !std::memcmp(c, b, kPage)) return false;
        copy_merge(r.g + (p - r.lo), c, b, kPage);
        return true;
    }
    void merge_range(uint64_t lo, uint64_t hi) {
        each(lo, hi, [&](Run& r, uint64_t p) { merge(r, p); });
    }
    /// How many of the n bytes of guest memory at p, whole pages, have memory behind them or not as the first (held)
    uint64_t alike(const uint8_t* p, uint64_t n, bool* held, Pass* pass = nullptr) const {
        *held = true;
        if (!held_at) return n;
        if (pass)
            if (const uint8_t* const to = pass->known(p)) return std::min(n, (uint64_t)(to - p));
        const uint64_t all = std::max(kPage, held_at(p, n, held) & ~(kPage - 1));
        if (pass && *held) pass->keep({p, p + all});
        return std::min(n, all);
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
    bool free_bases(Run& r) {
        bool freed = false;
        for (auto& b : r.base)
            if (b) b.reset(), bases -= kPage, freed = true;
        return freed;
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
    std::vector<Marked> large;                       // (the others, and the last value that does)
    uint64_t at = 0, at_passed = 0;                  // (where step goes on in the first of large; what had passed as it began it)
    uint64_t passed = 0;
    std::vector<std::pair<uint64_t, uint64_t>> due;  // (retired's)
    std::array<Marked, 256> marked{};                // (mark's: the ranges marked last)
    std::atomic<int> waiting{0};
    std::atomic<uint64_t> bases{0};
    bool cap_hit = false;
    const uint64_t cap;
    const HeldAt held_at;
    std::atomic<std::atomic<uint64_t>*> flags[kChunks]{};
    std::vector<std::unique_ptr<std::atomic<uint64_t>[]>> chunks;
};

}  // namespace d3d
