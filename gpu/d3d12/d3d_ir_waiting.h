// (longshot) The memory that programs queued for a worker hold: each keeps the IR of its stages until its SPIR-V is made. A castle's load
// queued some 320 at once on a Series S, and near the limit the workers make one at a time, so what waited kept the memory full
// (https://github.com/yeetbot159/yeetshot/issues/89; tests/test_d3d12_shader_waiting.py)
#pragma once
#include <atomic>
#include <cstdint>

namespace d3d {

class IrWaiting {
    std::atomic<uint64_t> bytes_{0};

public:
    static constexpr uint64_t kMost = 96ull << 20, kMostNear = 24ull << 20;
    uint64_t bytes() const { return bytes_.load(std::memory_order_relaxed); }
    void add(uint64_t n) { bytes_.fetch_add(n, std::memory_order_relaxed); }
    void begun(uint64_t n) { bytes_.fetch_sub(n, std::memory_order_relaxed); }
    /// Whether one more of n bytes is made at once by who asks, not queued. level: memory_level. At the limit itself (3) none is: its
    /// memory is not there, and each would be waited for
    bool full(uint64_t n, int level) const { return level < 3 && bytes() + n > (level ? kMostNear : kMost); }
};
inline IrWaiting ir_waiting;

}  // namespace d3d
