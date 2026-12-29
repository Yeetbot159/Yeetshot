// (longshot) The performance summary (gpu/vk/perf_report.cpp) stubbed: it reads Vulkan device properties, which the
// Direct3D 12 back end has none of, and main's perf senders (perf_curl.cpp / perf_os_win.cpp) moved to the Rust launcher.
// Also the mkwvk measurement bridge the FPS counter (vk_fps.cpp) reads: this back end's counters, where the fork kept them
// in d3d_menu_stubs.cpp's namespace mkwvk. perf_measure off: the frames are not sampled for a summary.
#include <atomic>

#include "../vk/vk_fps.h"
#include "d3d_draw.h"
#include "d3d_internal.h"

namespace mkwvk {

std::atomic<bool> perf_measure{false};
bool perf_report_init() { return false; }
void perf_report_final(int) {}
void perf_frame(const fps_stats::Frame&, double, int64_t) {}

const MkwVkHost* host = nullptr;

int64_t gpu_time_ns() { return d3d::gpu_time_total(); }   // (the FPS counter's GPU time, d3d_device.cpp's timestamps)
int64_t slot_wait_ns() {
    const d3d::WorkTotals t = d3d::work_totals();
    return t.ns[d3d::kWorkRingWait] + t.ns[d3d::kWorkSlotWait];
}
void draw_stats(int64_t* draws, int64_t* skipped, int64_t* dispatches, int64_t* pipelines) {
    int64_t drawn = 0;
    d3d::draw_stats(&drawn, nullptr, nullptr, nullptr);
    const int64_t dispatched = d3d::dispatches_recorded();
    if (draws) *draws = drawn - dispatched;   // (d3d_draw.cpp counts a dispatch drawn too)
    if (skipped) *skipped = d3d::draws_skipped();
    if (dispatches) *dispatches = dispatched;
    if (pipelines) {
        const d3d::WorkTotals w = d3d::work_totals();
        *pipelines = w.n[d3d::kWorkPipeline] + w.n[d3d::kWorkCompute];
    }
}
void draw_stats3(int64_t* pending_skips, int64_t* waits, double* wait_ms) {
    const d3d::WorkTotals w = d3d::work_totals();
    if (pending_skips) *pending_skips = w.n[d3d::kWorkLeftPending] + w.n[d3d::kWorkLeftDispatch] + w.n[d3d::kWorkLeftMesh];
    if (waits) *waits = w.n[d3d::kWorkWaitProgram] + w.n[d3d::kWorkWaitPipeline];
    if (wait_ms) *wait_ms = (double)(w.ns[d3d::kWorkWaitProgram] + w.ns[d3d::kWorkWaitPipeline]) / 1e6;
}

}  // namespace mkwvk
