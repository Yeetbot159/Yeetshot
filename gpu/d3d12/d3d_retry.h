// (longshot) A program whose translation ran out of memory (std::bad_alloc) is not one that does not translate: on a console at its
// memory limit six were taken for that in a player's log, and kept so in the program cache, their draws left out in every later run
// too. When d3d_shader.cpp's program_for tries one again. No Direct3D here: tests/test_d3d12_memory_failures.py runs it
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <new>

namespace d3d {

/// Whether a translation that threw e may be whole another time
inline bool out_of_memory(const std::exception& e) { return dynamic_cast<const std::bad_alloc*>(&e) != nullptr; }

/// Whether a program that ran out of memory at `failed_at`, its `tries`-th time, is translated again at `now` (nanoseconds): a
/// second after the first, twice as long after each, a minute at most (each try takes the memory the game is short of)
inline bool translate_again(size_t tries, int64_t failed_at, int64_t now) {
    int64_t wait = 1'000'000'000;
    for (size_t i = 1; i < tries && wait < 60'000'000'000; i++) wait *= 2;
    return now - failed_at >= (wait < 60'000'000'000 ? wait : 60'000'000'000);
}

/// (this thread) Work that a std::bad_alloc only puts off, such as a translation: a refused allocation is waited for shortly
inline constinit thread_local int t_may_run_out = 0;
struct MayRunOut {
    MayRunOut() { t_may_run_out++; }
    ~MayRunOut() { t_may_run_out--; }
    MayRunOut(const MayRunOut&) = delete;
    MayRunOut& operator=(const MayRunOut&) = delete;
};

constexpr int kRefusedMs = 50;   // (between two tries of a refused allocation)
/// Whether an allocation refused `tries` times, kRefusedMs apart, is tried once more: for 5 s, as the game's own are
/// (host/mkw_glue.c hos_alloc_failed), and for 1 s where running out is only put off
inline bool refused_again(int tries, bool may_run_out) { return tries < (may_run_out ? 1000 : 5000) / kRefusedMs; }

/// (d3d_texture.cpp; any thread) Whether so many bytes can be had of the system now, or within `ms`. For what cannot go on without:
/// Mesa and the driver's compiler read the null a refused malloc gives them
bool memory_there(size_t bytes, int ms);
constexpr size_t kTranslateBytes = 48u << 20;   // (what a large shader's conversion takes at its most, about)
constexpr size_t kPipelineBytes = 64u << 20;    // (a pipeline's, but for the few the driver takes hundreds for)
/// The memory a pipeline of so many bytes of DXIL is waited for with: 8 MB and half a MB for each KB. All were waited for with
/// kPipelineBytes: with 51 MB left, for the last minute of a Series S's session, each of them took 5.1 s, the ones of 4 KB too, one
/// after the other, and the picture stood still for 21.7 s once (https://github.com/yeetbot159/yeetshot/issues/59)
constexpr size_t pipeline_bytes(size_t dxil) { return dxil >= kPipelineBytes / 512 ? kPipelineBytes : (std::min)(kPipelineBytes, (size_t{8} << 20) + dxil * 512); }

/// How long the next pipeline waits for its memory: all of kMost, but once that brought none, kShort until one finds it again. It is
/// made all the same afterwards. Any thread
class PipelineWaits {
public:
    static constexpr int kMost = 5000, kShort = 250;   // (ms)
    int next() const { return vain_.load(std::memory_order_relaxed) ? kShort : kMost; }
    void ended(bool there) { vain_.store(!there, std::memory_order_relaxed); }

private:
    std::atomic<bool> vain_{false};
};
/// When a pipeline there was no memory for is made after all: a second after it was skipped, and where there was still no room for one,
/// none is looked at for a quarter of a second (each draw asks). One thread (replay_mu)
class SkippedPipelines {
public:
    static constexpr int64_t kAgainNs = 1'000'000'000, kNoRoomNs = 250'000'000;
    /// Whether one skipped at `skipped_at` is tried now. room(): whether there is memory for it, asked only when it is its time
    template <class Room>
    bool again(int64_t skipped_at, int64_t now, Room&& room) {
        if (now - skipped_at < kAgainNs || now < next_) return false;
        if (room()) return true;
        next_ = now + kNoRoomNs;
        return false;
    }

private:
    int64_t next_ = 0;
};
/// (d3d_texture.cpp; a worker) Room for the driver to make a pipeline of so many bytes of DXIL, waited for. false: none left, skip compiling
bool pipeline_memory(size_t dxil);

}  // namespace d3d
