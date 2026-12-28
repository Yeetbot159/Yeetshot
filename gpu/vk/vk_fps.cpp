// (longshot) The FPS counter's measurements (vk_fps.h): the game's frames, present to present on the thread that presents,
// into a ring of the last seconds; from Breakdown on, where each frame's time went. The game simulates on its main thread and
// records its frame on its presentation thread, which presents: the parts are that thread's. The renderer's time is its
// entries' (submit, present, finish, which replay on the calling thread), less the waits inside them; the waits for the GPU
// are the recording slots', the fences', the swapchain's frame fence, the game's own present poll (the host's, MkwVkHost
// slept_ns) and a present that waited for the frame's copy (NVIDIA on Linux: vk_replay.cpp present_out; the presenter
// thread's wait for it); the pacing is the window acquire's sleep, the game's other sleeps, vsync (the swapchain's acquire
// and present) and Reflex's or Anti-Lag 2's wait; the game is the rest, its own code on that thread and its waits for its
// main thread.
#include "vk_fps.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>

#include "vk_draw.h"
#include "vk_internal.h"

namespace mkwvk {

std::atomic<int> fps_level_now{0};
std::atomic<bool> fps_load_now{false};
const bool fps_traced = getenv("RX_VK_FRAME_TRACE") && atoi(getenv("RX_VK_FRAME_TRACE"));
int64_t gpu_time_ns();     // (vk_replay.cpp: the GPU's time in the timed recordings so far)
int64_t slot_wait_ns();    // (and the replay's waits for a recording slot: inside the renderer's entries, on this thread)

namespace {

namespace fs = fps_stats;

struct ThreadTimes {
    int64_t render = 0;   // (in the renderer's entries, their waits taken out)
    int64_t wait[fs::kParts] = {};
    int64_t waits = 0;    // (every wait: what an entry takes out)
    int depth = 0;        // (entries open: only the outermost counts)
    bool presenter = false;          // (the thread that presents, whose frame is split)
    int gpu_kind = fs::kGpuWait;     // (what a GPU wait on it is now, FpsFenceWait)
};
thread_local ThreadTimes tt;
std::atomic<int64_t> other_wait[2];   // (the fence waits of the game's other threads, kWaitRender and kWaitGpu)
std::atomic<int64_t> rt_wait[fs::kRtParts];   // (the render thread's waits by kind)
std::atomic<bool> rt_running{false};
thread_local bool on_render_thread = false;
thread_local bool rt_wait_sum = false;   // (fps_rt_wait_sum: on the render thread only)
thread_local int64_t rt_waited = 0, rt_waited_kind[fs::kRtParts];   // (in all, and by kind)

std::mutex ring_mu;
fs::Ring<fs::kRing> ring;
fs::Frame last_frame;   // (the frame trace's: fps_last_frame, on the presenting thread)

}   // namespace

int64_t fps_clock() { return prof_now(); }

int fps_gpu_wait_kind() { return tt.gpu_kind; }
void fps_render_thread() { on_render_thread = true, rt_running.store(true); }
bool fps_render_thread_on() { return rt_running.load(std::memory_order_relaxed); }
void fps_rt_wait_sum() { rt_wait_sum = on_render_thread; }
int64_t fps_rt_waited() { return rt_waited; }
int64_t fps_rt_waited(int kind) { return kind >= 0 && kind < fs::kRtParts ? rt_waited_kind[kind] : 0; }
FpsRtWait::FpsRtWait(int k)
    : kind(k), t0(0), lane(k > fs::kRtWork && k < fs::kRtParts && on_render_thread && fps_breakdown_on()) {   // (kind -1: never)
    if (lane || rt_wait_sum) t0 = fps_clock();
}
FpsRtWait::~FpsRtWait() {
    if (!t0) return;
    const int64_t ns = fps_clock() - t0;
    if (rt_wait_sum) {
        rt_waited += ns;
        if (kind >= 0 && kind < fs::kRtParts) rt_waited_kind[kind] += ns;
    }
    if (lane && kind > fs::kRtWork && kind < fs::kRtParts) rt_wait[kind].fetch_add(ns, std::memory_order_relaxed);
}
FpsFenceWait::FpsFenceWait(bool recorded) : saved(tt.gpu_kind) { tt.gpu_kind = recorded ? fs::kWaitGpu : fs::kWaitRender; }
FpsFenceWait::~FpsFenceWait() { tt.gpu_kind = saved; }

void fps_wait(int part, int64_t ns) {
    if (ns <= 0 || part < 0 || part >= fs::kParts) return;
    if ((part == fs::kWaitRender || part == fs::kWaitGpu) && !tt.presenter) {
        other_wait[part == fs::kWaitGpu].fetch_add(ns, std::memory_order_relaxed);
        return;
    }
    tt.wait[part] += ns;
    tt.waits += ns;
}

FpsRender::FpsRender() : on(fps_breakdown_on()) {
    if (!on || tt.depth++) return;
    t0 = fps_clock(), w0 = tt.waits;
}
FpsRender::~FpsRender() {
    if (!on || --tt.depth) return;
    tt.render += fps_clock() - t0 - (tt.waits - w0);
}

namespace {
std::atomic<bool> hold_gap{false};   // (fps_hold_gap: set by the game's thread, taken at the next present)
} // namespace
void fps_hold_gap() { hold_gap.store(true, std::memory_order_release); }

fs::Frame fps_last_frame() {
    std::lock_guard lk(ring_mu);   // (with the render thread, read there)
    return last_frame;
}

void fps_presented() {
    static const bool perf_ticked = perf_report_init();   // (the launcher's tick, read at the first present)
    const bool perf = perf_ticked && perf_measure.load(std::memory_order_relaxed);   // (off again if unticked in play)
    // (the frame trace measures as the Breakdown does, whatever the counter shows)
    const int level = fps_traced ? std::max<int>(fps_level_now.load(std::memory_order_relaxed), fs::kBreakdown)
                                 : fps_level_now.load(std::memory_order_relaxed);
    // (the last frame's state, for the next one: on the presenting thread only)
    static int64_t last_at = 0, last_render = 0, last_wait[fs::kParts] = {}, last_slept[2] = {}, last_gpu = 0, last_pipes = 0,
                   last_left = 0, last_slot = 0;
    static int last_level = 0;
    static int64_t last_other[2] = {}, last_rt[fs::kRtParts] = {};
    tt.presenter = true;
    if (hold_gap.exchange(false, std::memory_order_acq_rel)) last_at = 0;   // (a hold in the background: no frame across it)
    {   // (the host times its sleeps only while the Breakdown shows: told when that changes)
        static int told = 0;
        const int on = level >= fs::kBreakdown || perf;
        if (on != told && host->fps_timing) host->fps_timing(on), told = on;
    }
    if (level < fs::kFrameTime && !perf) {
        last_at = 0, last_level = level;
        return;
    }
    const int64_t now = fps_clock();
    const bool breakdown = level >= fs::kBreakdown || perf;
    int64_t slept[2] = {0, 0}, gpu = 0, pipes = 0, left = 0, slot = 0;
    double wait_ms = 0;   // (the draws' waits for a translation, in all: the performance summary's too)
    int64_t waits = 0;   // (how many draws waited; the perf summary's per-cause detail)
    if (breakdown) {
        if (host->slept_ns) host->slept_ns(slept);
        gpu = gpu_time_ns(), slot = slot_wait_ns();
        int64_t d = 0, sk = 0, di = 0;
        draw_stats(&d, &sk, &di, &pipes);
        draw_stats3(&left, &waits, &wait_ms);
    }
    if (last_at) {
        fs::Frame f;
        f.at_ns = now;
        const double ms = (now - last_at) / 1e6;
        f.ms = (float)ms;   // (the Breakdown's first frame: its time, without parts)
        if (breakdown && (last_level >= fs::kBreakdown || perf)) {   // (the parts from the Breakdown's first whole frame on)
            const auto d = [](int64_t a, int64_t b) { return std::max<int64_t>(a - b, 0) / 1e6; };
            // (the recording slots' waits are inside the renderer's entries, timed by the replay itself: moved to the GPU's)
            const double slots = d(slot, last_slot);
            fs::split(f, ms, d(tt.render, last_render) - slots,
                      d(tt.wait[fs::kGpuWait], last_wait[fs::kGpuWait]) + d(slept[0], last_slept[0]) + slots,
                      d(tt.wait[fs::kPace], last_wait[fs::kPace]) + d(slept[1], last_slept[1]),
                      d(tt.wait[fs::kWaitRender], last_wait[fs::kWaitRender]), d(tt.wait[fs::kWaitGpu], last_wait[fs::kWaitGpu]),
                      d(other_wait[0].load(std::memory_order_relaxed), last_other[0]),
                      d(other_wait[1].load(std::memory_order_relaxed), last_other[1]),
                      d(tt.wait[fs::kWaitMain], last_wait[fs::kWaitMain]));
            f.gpu_ms = (float)d(gpu, last_gpu);
            if (rt_running.load(std::memory_order_relaxed)) {   // (the render thread's frame over the same span)
                double waits = 0;
                for (int k = fs::kRtGpu; k < fs::kRtParts; k++)
                    waits += f.rt[k] = (float)std::min(ms, d(rt_wait[k].load(std::memory_order_relaxed), last_rt[k]));
                const double scale = waits > ms && waits > 0 ? ms / waits : 1.0;
                for (int k = fs::kRtGpu; k < fs::kRtParts; k++) f.rt[k] = (float)(f.rt[k] * scale);
                f.rt[fs::kRtWork] = (float)std::max(0.0, ms - waits * scale);
            }
            f.pipelines = (uint16_t)std::clamp<int64_t>(pipes - last_pipes, 0, 65535);
            f.left_out = (uint16_t)std::clamp<int64_t>(left - last_left, 0, 65535);
        }
        if (perf && f.ms > 0) perf_frame(f, wait_ms, waits);   // (two presents in the same clock tick: not a frame)
        {
            std::lock_guard lk(ring_mu);
            last_frame = f;
            if (f.ms > 0) ring.push(f);   // (two presents in the same clock tick: not a frame)
        }
    }
    last_at = now, last_level = level;
    last_render = tt.render, last_gpu = gpu, last_pipes = pipes, last_left = left, last_slot = slot;
    for (int p = 0; p < fs::kParts; p++) last_wait[p] = tt.wait[p];
    last_other[0] = other_wait[0].load(std::memory_order_relaxed), last_other[1] = other_wait[1].load(std::memory_order_relaxed);
    for (int k = 0; k < fs::kRtParts; k++) last_rt[k] = rt_wait[k].load(std::memory_order_relaxed);
    last_slept[0] = slept[0], last_slept[1] = slept[1];
}

fs::Summary fps_summary(int64_t now, int64_t window, int64_t low_window) {
    std::lock_guard lk(ring_mu);
    return fs::summarize(ring, now, window, low_window);
}

int fps_samples(int64_t since, int64_t now, int cap, fs::Frame* out) {
    if (cap <= 0) return 0;
    std::lock_guard lk(ring_mu);
    int n = 0;   // (the newest frames after since, within the graph's window: at most cap)
    while (n < ring.size() && n < cap) {
        const fs::Frame& f = ring.back(n);
        if (f.at_ns <= since || now - f.at_ns > fs::kGraphWindow) break;
        n++;
    }
    for (int i = 0; i < n; i++) out[i] = ring.back(n - 1 - i);   // (oldest first)
    return n;
}

float fps_graph(int64_t now, int count, fs::Frame* frames, bool* marks, double* scroll) {
    static thread_local int idx[512];
    count = std::min(count, 512);
    float slowest = 0;
    std::lock_guard lk(ring_mu);
    fs::columns(ring, now, fs::kGraphWindow, count, idx, marks, scroll);
    for (int c = 0; c < count; c++) {
        frames[c] = idx[c] >= 0 ? ring.back(idx[c]) : fs::Frame{};
        slowest = std::max(slowest, frames[c].ms);
    }
    return slowest;
}

} // namespace mkwvk
