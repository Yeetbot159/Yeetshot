// (longshot) The FPS counter's numbers on this back end (MkwVkRenderer.frame_stats and .frame_samples, game/settings_caps.h
// LsFrameStats): the counter is the system mod fps-counter's, which draws what longshot/stats reads here. The frames are
// vk_fps.cpp's, built in; the counters this back end's; the rates, windows and texts as the Vulkan back end's (gpu/vk/vk_stats.cpp),
// which reads Vulkan's device and the menu's options and so is not built in.
#include <algorithm>
#include <atomic>
#include <cpuid.h>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "d3d_draw.h"
#include "d3d_internal.h"
#include "d3d_settings.h"
#include "d3d_stats.h"
#include "../vk/upscale_route.h"
#include "../vk/vk_fps.h"

namespace mkwvk {
extern const MkwVkHost* host;   // (d3d_perf_stubs.cpp, with the two below)
void draw_stats(int64_t* draws, int64_t* skipped, int64_t* dispatches, int64_t* pipelines);
int64_t slot_wait_ns();
}

namespace d3d {
namespace {
namespace fs = mkwvk::fps_stats;
namespace route = mkwvk::upscale_route;

std::mutex stats_mu;
LsFrameStats stats_now{};              // (stats_mu) what a reader gets
std::atomic<int> stats_asked{0};       // (the most detail asked since the last second began: LS_STATS_*, the bits over them)
std::atomic<bool> presented{false};    // (a picture was shown: before, no "0 FPS")

void put(char* out, size_t n, std::string t) {
    while (!t.empty() && t.back() == ' ') t.pop_back();
    if (t.size() >= n) {
        size_t k = n - 1;
        while (k && ((unsigned char)t[k] & 0xC0) == 0x80) k--;   // (no UTF-8 letter cut in two)
        t.resize(k);
    }
    std::memcpy(out, t.c_str(), t.size() + 1);
}

std::string cpu_name() {
    unsigned w[12]{};
    for (unsigned i = 0; i < 3; i++)
        if (!__get_cpuid(0x80000002u + i, &w[i * 4], &w[i * 4 + 1], &w[i * 4 + 2], &w[i * 4 + 3])) return "";
    char t[sizeof w + 1]{};
    std::memcpy(t, w, sizeof w);
    return t + std::strspn(t, " ");
}

/// The frame time aimed for: the Game frame rate cap row's, or HOS_FPS_MAX's over it (host/nn_vi.c); 0: none
double target_ms() {
    static const int env_max = getenv("HOS_FPS_MAX") ? std::max(1, atoi(getenv("HOS_FPS_MAX"))) : 0;
    const LsSettings* s = settings_now();
    return fs::target_ms_for(s ? fs::cap_rate(s->frame_rate_cap, env_max, s->frame_rate_cap_custom) : fs::cap_rate(0, env_max),
                             false, 0);
}

/// The Dev level's lines: the counters since the last time, every half second, by the frames presented in it
void dev_lines(int64_t now, LsFrameStats& out) {
    static int64_t at = 0, last[7]{};
    if (at && now >= at && now - at < fs::kSecond / 2) return;
    int64_t draws = 0, skipped = 0, dispatches = 0, pipelines = 0, passes = 0, mesh = 0, made = 0;
    mkwvk::draw_stats(&draws, &skipped, &dispatches, &pipelines);
    {
        std::lock_guard<std::mutex> lk(replay_mu);
        draw_counts(&passes, &mesh);
        texture_stats(&made, nullptr, nullptr, nullptr, nullptr, nullptr);
    }
    const int64_t counts[7] = {draws, dispatches, passes, skipped, work_totals().amount[kWorkUpload], mkwvk::slot_wait_ns(),
                               submit_ns()};
    const bool first = !at || now < at || now - at > 2 * fs::kSecond;   // (Dev just chosen again: no stretch from before)
    const double seconds = first ? 0 : (double)(now - at) / fs::kSecond;
    const int frames = first ? 0 : mkwvk::fps_summary(now, now - at, 0).frames;
    uint64_t used = 0, allowed = 0;
    const bool known = video_memory_use(&used, &allowed);
    out.vram_over = known && allowed && used > allowed;
    char(*t)[32] = out.dev;
    constexpr size_t n = sizeof t[0];
    const auto moved = [&](int i) { return counts[i] - last[i]; };
    const auto time_line = [&](int line, int i) {
        if (frames > 0) snprintf(t[line], n, "%.2f ms", (double)moved(i) / 1e6 / frames);
        else snprintf(t[line], n, "-");
    };
    fs::vram_line(t[fs::kVram], n, used, allowed, known);
    snprintf(t[fs::kTextures], n, "%lld", (long long)made);   // (made so far: their bytes are not counted here)
    fs::per_frame_line(t[fs::kDraws], n, moved(0), frames);
    fs::per_frame_line(t[fs::kDispatches], n, moved(1), frames);
    fs::per_frame_line(t[fs::kPasses], n, moved(2), frames);
    fs::per_frame_line(t[fs::kSkipped], n, moved(3), frames);
    fs::rate_line(t[fs::kUploads], n, moved(4), seconds);
    snprintf(t[fs::kPipelines], n, "%lld", (long long)pipelines);
    time_line(fs::kSlotWait, 5);
    time_line(fs::kQueueSubmit, 6);
    snprintf(t[fs::kWriteBack], n, "-");   // (no write-backs: the GPU's writes are in guest memory)
    at = now;
    std::memcpy(last, counts, sizeof last);
}

/// The load (LS_STATS_LOAD), once a second: the GPU's time by its lists' timestamps, the memory from what is counted anyway (the
/// memory limit's own sample; DXGI's), so the counter costs none. The CPU's is the host's (host/rx_backend.c rx_frame_stats)
void load(int64_t now, LsFrameStats& out) {
    static fs::GpuLoad gpu;
    if (!gpu.step(now, gpu_time_total())) return;
    out.gpu_load = gpu.percent;
    uint64_t used = 0, allowed = 0;
    const bool known = video_memory_use(&used, &allowed);
    out.vram_mb = known ? (uint32_t)(used >> 20) : 0, out.vram_limit_mb = known ? (uint32_t)(allowed >> 20) : 0;
    out.ram_mb = (uint32_t)process_memory_mb();
}

/// The lines past the frame rate, each over the last half second, and the footer's
void lines(int64_t now, int level, bool render, LsFrameStats& out) {
    static_assert(LS_STATS_PARTS == fs::kParts && LS_STATS_RT_PARTS == fs::kRtParts && LS_STATS_DEV_LINES == fs::kDevLines);
    out.target_ms = target_ms();
    if (!out.version[0]) {
        put(out.version, sizeof out.version, "Longshot (Direct3D 12)");
        put(out.cpu, sizeof out.cpu, cpu_name());
        put(out.gpu, sizeof out.gpu, dev.name);
        put(out.driver, sizeof out.driver, "Driver " + (dev.driver.empty() ? std::string("?") : dev.driver));
    }
    out.render[0][0] = out.render[1][0] = 0;
    if (render) {
        route::Sample r;
        const bool drawn = route::latest(&r, fs::kSecond / 2);
        const LsSettings* s = settings_now();
        std::string text[2];
        route::footer_lines(drawn ? &r : nullptr, s ? s->dlss : 0, s ? s->resolution : 0, text);
        for (int i = 0; i < 2; i++) put(out.render[i], sizeof out.render[i], text[i]);
    }
    if (level < fs::kFrameTime) return;
    const fs::Summary half = mkwvk::fps_summary(now, fs::kSecond / 2, fs::kLowWindow);
    out.frames = (uint32_t)half.frames;
    out.frame_ms = half.frames ? half.avg_ms : 0;
    out.low_fps = half.low_fps;
    if (level < fs::kBreakdown) return;
    for (int p = 0; p < fs::kParts; p++) out.part[p] = half.part[p];
    out.gpu_ms = half.gpu_ms;
    for (int k = 0; k < fs::kRtParts; k++) out.rt[k] = half.rt[k];
    out.render_thread = half.rt[fs::kRtWork] + half.rt[fs::kRtGpu] + half.rt[fs::kRtIdle] > 0;
    const fs::Summary graph = mkwvk::fps_summary(now, fs::kGraphWindow, 0);
    out.shaders_built = graph.pipelines;
    out.draws_left_out = graph.left_out;
    if (level >= fs::kDev) dev_lines(now, out);
}

void column(const fs::Frame& f, bool marked, int64_t at, LsStatsColumn& c) {
    c.at_ns = at, c.ms = f.ms, c.marked = marked;
    for (int p = 0; p < fs::kParts; p++) c.part[p] = f.part[p];
    for (int k = 0; k < fs::kRtParts; k++) c.rt[k] = f.rt[k];
}
}  // namespace

int frame_samples(LsStatsColumn* out, int cap, int64_t since_ns) {
    if (!out || cap <= 0 || !mkwvk::host || !mkwvk::host->now_ns || !presented.load(std::memory_order_acquire)) return 0;
    const int64_t now = mkwvk::fps_clock(), off = mkwvk::host->now_ns() - now;   // (the ring's clock to the host's)
    static thread_local std::vector<fs::Frame> got;
    got.resize((size_t)std::min(cap, LS_STATS_SAMPLES));
    const int n = mkwvk::fps_samples(since_ns - off, now, (int)got.size(), got.data());
    for (int i = 0; i < n; i++) {
        const fs::Frame& f = got[(size_t)i];
        column(f, f.pipelines || f.left_out, f.at_ns + off, out[i]);
    }
    return n;
}

int frame_stats(LsFrameStats* out, int detail) {
    if (!out) return 0;
    if (detail > 0) {
        int was = stats_asked.load(std::memory_order_relaxed), want;
        do want = std::max(was & 15, detail & 15) | ((was | detail) & (LS_STATS_RENDER | LS_STATS_LOAD));
        while (want != was && !stats_asked.compare_exchange_weak(was, want, std::memory_order_relaxed));
        if (detail & LS_STATS_RENDER) route::want();   // (the upscale's pass says what it drew while it is read)
    }
    if (!presented.load(std::memory_order_acquire)) return 0;
    {
        std::lock_guard<std::mutex> lk(stats_mu);
        fs::give(out, stats_now);
    }
    out->layout = LS_CAPS_LAYOUT;
    return 1;
}

void stats_present() {
    static int64_t window_at = 0, frames = 0;
    static int held = 0;   // (what the last second asked)
    frames++;
    presented.store(true, std::memory_order_release);
    const int64_t now = mkwvk::fps_clock();
    if (now - window_at >= fs::kSecond || now < window_at)
        window_at = now, held = stats_asked.exchange(0, std::memory_order_relaxed);
    const int asked = stats_asked.load(std::memory_order_relaxed);
    const int level = fs::level_of(std::max(held & 15, asked & 15));
    const int render = (held | asked) & LS_STATS_RENDER, loaded = (held | asked) & LS_STATS_LOAD, bits = render | loaded;
    mkwvk::fps_level_now.store(level, std::memory_order_relaxed);   // (what vk_fps.cpp measures)
    mkwvk::fps_load_now.store(level && loaded, std::memory_order_relaxed);   // (and cmd's timestamps alone, for the GPU's share)
    static LsFrameStats work{};
    static int64_t rate_at = 0, rate_frames = 0, lines_at = 0, graph_at = 0;
    if (!level) {
        if (work.detail) {
            work = LsFrameStats{}, rate_at = lines_at = graph_at = 0;
            std::lock_guard<std::mutex> lk(stats_mu);
            stats_now = work;
        }
        return;
    }
    bool changed = work.detail != (uint32_t)(level | bits);
    work.detail = (uint32_t)(level | bits);
    if (!rate_at || now < rate_at || now - rate_at >= fs::kSecond / 2) {   // (the rate over the half second that just ended)
        if (rate_at && now > rate_at) work.fps = work.game_fps = (double)(frames - rate_frames) * fs::kSecond / (double)(now - rate_at);
        rate_at = now, rate_frames = frames, changed = true;
    }
    if (now - lines_at >= fs::kSecond / 4 || now < lines_at) lines_at = now, lines(now, level, render != 0, work), loaded ? load(now, work) : void(), changed = true;
    // (the graph's columns at most 60 times a second; the newest slot's start on the host's clock, stamped by the slot so that a
    // mod slides its graph by it without a jerk: gpu/vk/vk_stats.cpp stats_tick)
    if (level >= fs::kGraph && (now - graph_at >= fs::kSecond / 60 || now < graph_at)) {
        graph_at = now, changed = true;
        static fs::Frame col[LS_STATS_COLUMNS];
        static bool mark[LS_STATS_COLUMNS];
        (void)mkwvk::fps_graph(now, LS_STATS_COLUMNS, col, mark, &work.scroll);
        static int64_t clock_offset = 0;
        const int64_t host_now = mkwvk::host && mkwvk::host->now_ns ? mkwvk::host->now_ns() : 0;
        const int64_t span = fs::kGraphWindow / LS_STATS_COLUMNS, offset = host_now - now;
        if (!clock_offset || offset - clock_offset > 1000000 || clock_offset - offset > 1000000) clock_offset = offset;
        work.slot_ns = host_now ? now / span * span + clock_offset : 0;
        for (int i = 0; i < LS_STATS_COLUMNS; i++) column(col[i], mark[i], col[i].ms > 0 ? col[i].at_ns : 0, work.columns[i]);
    }
    if (changed) {
        std::lock_guard<std::mutex> lk(stats_mu);
        stats_now = work;
    }
}

}  // namespace d3d
