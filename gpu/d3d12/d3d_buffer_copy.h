// (longshot) The game's buffer copies and large clears made on the GPU, in the stream's order (RX_D3D12_GPU_COPIES, d3d_draw.cpp buffer_copy_gpu,
// docs/d3d12.md section 5.3): which way each goes. What can't go there is done on the CPU once the GPU passed the submit, as before,
// and nothing that touches such a late write may overtake it. No Direct3D here: tests/test_d3d12_buffer_copy.py runs it
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace d3d::buffer_copy {

constexpr uint64_t kMost = 16ull << 20;          // (a copy or clear on the GPU, at most)
constexpr uint64_t kMostSnapshot = 4ull << 20;   // (bytes of memory the GPU has not opened, taken through the upload ring)
constexpr uint64_t kSmallClear = 256;            // (no larger: a counter's. Cleared at once on the CPU, for the conditions read there, and again late)
constexpr uint64_t kPattern = 64 << 10;

/// The memory the CPU writes, or reads, for the stream once the GPU passed a submit (d3d_replay.cpp Deferred), until it did
class Late {
    struct Range {
        uint64_t value, lo, hi;
    };
    std::vector<Range> v;

public:
    void add(uint64_t value, uint64_t lo, uint64_t n) {
        if (n) v.push_back({value, lo, lo + n});
    }
    /// Whether one not done yet (done: the last value that is) touches the n bytes at lo
    bool over(uint64_t lo, uint64_t n, uint64_t done) {
        v.erase(std::remove_if(v.begin(), v.end(), [&](const Range& r) { return r.value <= done; }), v.end());
        return std::any_of(v.begin(), v.end(), [&](const Range& r) { return r.lo < lo + n && lo < r.hi; });
    }
    size_t size() const { return v.size(); }
};

/// How much of a range the buffers opened for the GPU hold
enum class Held { None, Part, All };

enum class Way {
    Cpu,        // late, as before
    Direct,     // from one buffer to another
    Scratch,    // within one buffer: no state lets a copy read and write the same
    Snapshot,   // from the upload ring: memory only the CPU wrote, as it is now
};
/// A copy of n bytes. to: the destination's; nothing on the GPU reads memory it has not opened, so that one stays late
inline Way way(Held from, Held to, bool one_buffer, uint64_t src, uint64_t dst, uint64_t n) {
    if (!n || n > kMost || to != Held::All || from == Held::Part) return Way::Cpu;
    if (src < dst + n && dst < src + n) return Way::Cpu;
    if (from == Held::None) return n <= kMostSnapshot ? Way::Snapshot : Way::Cpu;
    return one_buffer ? Way::Scratch : Way::Direct;
}

/// A clear of n bytes to a word, as copies of a pattern `have` bytes long (whole words): f(offset, bytes)
template <class F>
void pieces(uint64_t n, uint64_t have, F&& f) {
    for (uint64_t at = 0; at < n; at += have) f(at, std::min<uint64_t>(have, n - at));
}
inline uint64_t pattern_bytes(uint64_t n) { return std::min<uint64_t>(kPattern, (n + 3) & ~3ull); }

}  // namespace d3d::buffer_copy
