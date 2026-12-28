// The frame statistics a mod reads (longshot/stats: the FPS counter is the system mod fps-counter): the frames counted,
// the frame time's parts and the counter's footer.
#include "settings/internal.h"

namespace mkwvk {

/// (longshot) Who made the made frames lately (vk_framegen.cpp framegen_maker), with Frame generation on; nullptr: none made.
/// One name each for the FPS counter, "<engine> FG", as on the Frame generation by row; "DLSS FG paused" where DLSS FG
/// showed the game's frames alone (the game's own menus: vk_dlss.cpp dlss_fg_holds). DLSS FG under NVIDIA Streamline too,
/// where the row reads DLSS FG (Streamline): the counter is drawn under the banner while the menu is open, and at Large in
/// a 16:9 window a longer name covers the help box's title; the row's choice and line say Streamline (framegen_dlss_name)
const char* framegen_maker_name() {
    if (framegen_running() < 1) return nullptr;
    switch (framegen_maker()) {
    case FgMaker::Dlss: return "DLSS FG";
    case FgMaker::Fsr3: return "FSR 3.1 FG";
    case FgMaker::BuiltIn: return "Built-in FG";
    case FgMaker::DlssPaused: return "DLSS FG paused";
    default: return nullptr;
    }
}

std::atomic<int64_t> game_frames{0}, shown_frames{0};
// The FPS counter is the system mod fps-counter's (game/mods/fps-counter), drawn on the mods' UI from longshot/stats:
// renderer_tick writes what a mod asked for into stats_now (stats_fill), fill_frame_stats hands a copy to the game's thread
std::mutex stats_mu;
LsFrameStats stats_now{};
std::atomic<int> stats_asked{0};   // (the most detail asked since the last second began: LS_STATS_*, the bits over them)
/// The FPS counter's target frame time, ms: the Game frame rate cap row's (HOS_FPS_MAX over it, as host/nn_vi.c, which follows
/// the row in play), or the display's refresh with V-Sync On and no frame generation when that is slower; 0 for none (Uncapped
/// without V-Sync)
/// The frame rate cap in effect: HOS_FPS_MAX's over the Game frame rate cap row's
int fps_cap_now() {
    static const int env_max = getenv("HOS_FPS_MAX") ? std::max(1, atoi(getenv("HOS_FPS_MAX"))) : 0;
    return fps_stats::cap_rate(settings_now().frame_rate_cap, env_max, settings_now().frame_rate_cap_custom);
}
double fps_target_ms() {
    const int cap = fps_cap_now();
    const bool fifo = vsync_row() == 1 && framegen_running() == 0;
    return fps_stats::target_ms_for(cap, fifo, fifo ? (display_refresh_mhz() + 500) / 1000 : 0);
}


/// The processor's name without its marks, clock and core count: "Intel(R) Core(TM) i7-8700K CPU @ 3.70GHz" is "Intel Core
/// i7-8700K", "AMD Ryzen 5 5600X 6-Core Processor" is "AMD Ryzen 5 5600X"
static std::string hardware_cpu_name(std::string t) {
    for (const char* mark : {"(R)", "(TM)", "(tm)"})
        for (size_t at; (at = t.find(mark)) != std::string::npos;) t.erase(at, strlen(mark));
    if (const size_t at = t.find(" @ "); at != std::string::npos) t.erase(at);
    while (!t.empty() && t.back() == ' ') t.pop_back();
    const auto drop_end = [&](const char* w) {
        const size_t n = strlen(w);
        if (t.size() > n && t.compare(t.size() - n, n, w) == 0) t.erase(t.size() - n);
    };
    drop_end(" Processor");
    drop_end(" CPU");
    if (const size_t sp = t.rfind(' '); sp != std::string::npos && t.size() > 5 && t.compare(t.size() - 5, 5, "-Core") == 0) t.erase(sp);
    std::string out;
    for (char ch : t)
        if (ch != ' ' || (!out.empty() && out.back() != ' ')) out += ch;
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

/// The GPU's name without its marks and the driver's note in brackets at its end, which the driver line says:
/// "AMD Radeon RX 6750 XT (RADV NAVI22)" is "AMD Radeon RX 6750 XT", "Intel(R) Arc(tm) A770 Graphics (DG2)" "Intel Arc A770 Graphics"
static std::string hardware_gpu_name(std::string t) {
    for (const char* mark : {"(R)", "(TM)", "(tm)"})
        for (size_t at; (at = t.find(mark)) != std::string::npos;) t.erase(at, strlen(mark));
    while (!t.empty() && t.back() == ' ') t.pop_back();
    if (const size_t open = t.rfind(" ("); open != std::string::npos && open > 0 && !t.empty() && t.back() == ')') t.erase(open);
    return t;
}

/// The FPS counter's footer lines under the driver: the gameplay upscale as it was last drawn (upscale_route.h, published by
/// whichever path drew it, within the last half second), with the Upscaler and Render resolution rows for what was asked for
static void fps_render_lines(std::string out[2]) {
    upscale_route::Sample r;
    const bool drawn = upscale_route::latest(&r, fps_stats::kSecond / 2);
    upscale_route::footer_lines(drawn ? &r : nullptr, std::clamp(upscaler(), 0, ur::kUpscalers - 1), opts.resolution, out);
}

/// A start-up screen's text in the menu's language (i18n::engine): its key's translation, filled with its values once
/// (vk_progress.h ProgressText: "%s / %s pipelines" with its counts, "about %d s left" with its seconds)

double target_frame_ms() { return fps_target_ms(); }   // (the performance summary's: perf_report.cpp)
int frame_rate_cap_now() { return fps_cap_now(); }          // (likewise: its fps_cap label; the game's snapshot, any thread)

void note_shown_frame(bool game_frame, int shown) {
    if (shown) shown_frames.fetch_add(shown, std::memory_order_relaxed);
    if (game_frame) game_frames.fetch_add(1, std::memory_order_relaxed);
}

static void stats_put(char* out, size_t n, const std::string& t) {
    size_t k = std::min(t.size(), n - 1);
    while (k > 0 && k < t.size() && ((unsigned char)t[k] & 0xC0) == 0x80) k--;
    std::memcpy(out, t.data(), k);
    out[k] = 0;
}

/// The numbers longshot/stats hands a mod (LsFrameStats), four times a second at the detail asked (fps_stats.h Level): the
/// game's frame time over the last half second and the 1% low over 10 s; the Breakdown's parts and the GPU's time over the
/// half second, the shaders built and the draws left out over the graph's 4 s; at Dev the renderer's counters every half
/// second, by the frames presented in that time
static void fps_texts(int64_t now, int level, LsFrameStats& out) {
    namespace fs = fps_stats;
    out.target_ms = fps_target_ms();
    if (level < fs::kFrameTime) return;
    const fs::Summary half = fps_summary(now, fs::kSecond / 2, fs::kLowWindow);
    out.frames = (uint32_t)half.frames;
    out.frame_ms = half.frames ? half.avg_ms : 0;
    out.low_fps = half.low_fps;
    if (level < fs::kBreakdown) return;
    static_assert(LS_STATS_PARTS == fs::kParts && LS_STATS_RT_PARTS == fs::kRtParts && LS_STATS_DEV_LINES == fs::kDevLines);
    for (int p = 0; p < fs::kParts; p++) out.part[p] = half.part[p];
    out.gpu_ms = half.gpu_ms;
    for (int k = 0; k < fs::kRtParts; k++) out.rt[k] = half.rt[k];
    out.render_thread = half.rt[fs::kRtWork] + half.rt[fs::kRtGpu] + half.rt[fs::kRtIdle] > 0;
    const fs::Summary graph = fps_summary(now, fs::kGraphWindow, 0);
    out.shaders_built = graph.pipelines;
    out.draws_left_out = graph.left_out;
    if (level < fs::kDev) {
        out.nr[0][0] = out.nr[1][0] = 0;   // (DLSS 5's lines are the Dev level's)
        return;
    }
    // (Dev: the renderer's counters since the last time, every half second, by the frames presented in that time)
    static int64_t at = 0, last[8] = {};
    if (at && now - at < fs::kSecond / 2 && now >= at) return;
    int64_t draws = 0, skipped = 0, dispatches = 0, pipelines = 0, passes = 0, mesh = 0, uploads = 0, astc = 0, bytes = 0;
    double pipeline_ms = 0;
    draw_stats(&draws, &skipped, &dispatches, &pipelines);
    draw_stats2(&passes, &mesh, &pipeline_ms);
    texture_stats(&uploads, &astc, &bytes);
    int64_t mirrors = 0, sync_b = 0, sync_c = 0, wb_b = 0;
    uint64_t mirror_mb = 0;
    memory_stats(&mirrors, &mirror_mb, &sync_b, &sync_c, &wb_b);
    const int64_t counts[8] = {draws, dispatches, passes, skipped, bytes, slot_wait_ns(), prof_ns[PROF_QSUBMIT], wb_b};
    const bool first = !at || now < at || now - at > 2 * fs::kSecond;   // (Dev just chosen again: no stretch from before)
    const double seconds = first ? 0 : (double)(now - at) / fs::kSecond;
    const int frames = first ? 0 : fps_summary(now, now - at, 0).frames;
    uint64_t used = 0, allowed = 0;
    const bool known = vram_usage(&used, &allowed) && dev.memory_budget;   // (the status line asks the driver anew: vram_usage_now)
    out.vram_over = known && allowed && used > allowed;
    char (*t)[32] = out.dev;
    fs::vram_line(t[fs::kVram], sizeof t[0], used, allowed, known);
    fs::textures_line(t[fs::kTextures], sizeof t[0], texture_count(), texture_bytes());
    fs::per_frame_line(t[fs::kDraws], sizeof t[0], counts[0] - last[0], frames);
    fs::per_frame_line(t[fs::kDispatches], sizeof t[0], counts[1] - last[1], frames);
    fs::per_frame_line(t[fs::kPasses], sizeof t[0], counts[2] - last[2], frames);
    fs::per_frame_line(t[fs::kSkipped], sizeof t[0], counts[3] - last[3], frames);
    fs::rate_line(t[fs::kUploads], sizeof t[0], counts[4] - last[4], seconds);
    snprintf(t[fs::kPipelines], sizeof t[0], "%lld", (long long)pipelines);
    const auto per_frame = [&](int line, int64_t d, double unit, const char* fmt) {   // (ms or MB a frame; "-" with no frames yet)
        if (frames > 0) snprintf(t[line], sizeof t[0], fmt, d / unit / frames);
        else snprintf(t[line], sizeof t[0], "-");
    };
    per_frame(fs::kSlotWait, counts[5] - last[5], 1e6, "%.2f ms");
    per_frame(fs::kQueueSubmit, counts[6] - last[6], 1e6, "%.2f ms");
    per_frame(fs::kWriteBack, counts[7] - last[7], 1048576.0, "%.1f MB");
    // (DLSS 5 evaluating: its GPU time a frame over the stretch, "-" before one was measured all through it, and the
    // memory it holds; "" while it does not run, and the fps-counter mod shows no line)
    static uint64_t nr_ns = 0, nr_samples = 0;
    static bool nr_was_active = false;
    const dlss_nr::MetricsView nr = dlss_nr_metrics();
    if (nr.active) {
        const bool measured = nr.timing_valid && nr_was_active && !first && nr.samples > nr_samples && nr.gpu_ns >= nr_ns;
        if (measured) fs::frame_time_text(out.nr[0], sizeof out.nr[0], double(nr.gpu_ns - nr_ns) / double(nr.samples - nr_samples) / 1e6);
        else snprintf(out.nr[0], sizeof out.nr[0], "-");
        snprintf(out.nr[1], sizeof out.nr[1], "%.2f GB", fs::dev_gb(nr.owned_bytes));
    } else {
        out.nr[0][0] = out.nr[1][0] = 0;
    }
    if (nr.timing_valid) nr_ns = nr.gpu_ns, nr_samples = nr.samples;
    nr_was_active = nr.active;
    at = now;
    std::memcpy(last, counts, sizeof last);
}

/// The footer's lines (LsFrameStats version, cpu, gpu, driver, render): the version and the hardware once, the render lines
/// (the render size, the upscaler and its anti-aliasing as the last frame drew them) while asked
static void stats_footer(bool render, LsFrameStats& out) {
    if (!out.version[0]) {
        stats_put(out.version, sizeof out.version, std::string("Longshot ") + version_text(LONGSHOT_VERSION));
        stats_put(out.cpu, sizeof out.cpu, hardware_cpu_name(bug_report::cpu_name()));
        stats_put(out.gpu, sizeof out.gpu, hardware_gpu_name(device_name_text()));
        stats_put(out.driver, sizeof out.driver, driver_text());
    }
    if (!render) {
        out.render[0][0] = out.render[1][0] = 0;
        return;
    }
    std::string now[2];
    fps_render_lines(now);
    for (int i = 0; i < 2; i++) stats_put(out.render[i], sizeof out.render[i], now[i]);
}

/// The load (LS_STATS_LOAD), once a second: the GPU's time by its timestamps, the video memory as the driver counts it. The
/// CPU's and the memory's are the host's (host/rx_backend.c rx_frame_stats)
int64_t gpu_time_ns();   // (vk_replay.cpp)
static void stats_load(int64_t now, LsFrameStats& out) {
    static fps_stats::GpuLoad gpu;
    if (!gpu.step(now, gpu_time_ns())) return;
    out.gpu_load = gpu.percent;
    uint64_t used = 0, allowed = 0;
    const bool known = vram_usage_now(&used, &allowed);
    out.vram_mb = known ? (uint32_t)(used >> 20) : 0, out.vram_limit_mb = known ? (uint32_t)(allowed >> 20) : 0;
}

int fill_frame_samples(LsStatsColumn* out, int cap, int64_t since_ns) {
    namespace fs = fps_stats;
    if (!out || cap <= 0 || !host || !host->now_ns) return 0;
    if (startup_on.load(std::memory_order_acquire)) return 0;
    // (the ring's clock is fps_clock's: one offset to the host's, read together)
    const int64_t now = fps_clock(), off = host->now_ns() - now;
    static thread_local std::vector<fs::Frame> got;
    got.resize((size_t)std::min(cap, LS_STATS_SAMPLES));
    const int n = fps_samples(since_ns - off, now, (int)got.size(), got.data());
    for (int i = 0; i < n; i++) {
        const fs::Frame& f = got[(size_t)i];
        LsStatsColumn& c = out[i];
        c.at_ns = f.at_ns + off, c.ms = f.ms, c.marked = f.pipelines || f.left_out;
        for (int p = 0; p < fs::kParts; p++) c.part[p] = f.part[p];
        for (int k = 0; k < fs::kRtParts; k++) c.rt[k] = f.rt[k];
    }
    return n;
}

int fill_frame_stats(LsFrameStats* out, int detail) {
    if (!out) return 0;
    if (detail > 0) {   // (the most detail any reader asked this second, and the render lines if one did)
        int was = stats_asked.load(std::memory_order_relaxed), want;
        do want = std::max(was & 15, detail & 15) | ((was | detail) & (LS_STATS_RENDER | LS_STATS_LOAD));
        while (want != was && !stats_asked.compare_exchange_weak(was, want, std::memory_order_relaxed));
        if (detail & LS_STATS_RENDER) upscale_route::want();   // (the drawing paths publish what they drew while it is read)
    }
    if (startup_on.load(std::memory_order_acquire)) return 0;   // (no game frames yet: not "0 FPS" over the start-up screen)
    {
        std::lock_guard<std::mutex> lk(stats_mu);
        fps_stats::give(out, stats_now);
    }
    out->layout = LS_CAPS_LAYOUT;
    return 1;
}

/// (renderer_tick, the present's thread) The statistics a mod reads, measured at the most detail asked within the last second
/// (vk_fps.cpp measures nothing while none asks): the rates every half second, the lines four times a second, the graph's
/// columns sixty times
bool fps_take(int64_t now, int64_t shown, int64_t game, int64_t* next, int64_t* last_shown, int64_t* last_game,
              double* shown_rate, double* game_rate);
void stats_tick() {
    namespace fs = fps_stats;
    static int64_t window_at = 0;
    static int held = 0;   // (what the last second asked)
    const int64_t clock = fps_clock();
    if (clock - window_at >= fs::kSecond || clock < window_at) window_at = clock, held = stats_asked.exchange(0, std::memory_order_relaxed);
    const int asked = stats_asked.load(std::memory_order_relaxed);
    const int bits = (held | asked) & (LS_STATS_RENDER | LS_STATS_LOAD);
    const int want = std::max(held & 15, asked & 15) | bits;
    const int level = fs::level_of(want & 15);
    fps_level_now.store(level, std::memory_order_relaxed);   // (what vk_fps.cpp measures)
    static LsFrameStats work{};
    static int64_t next = 0, last_game = 0, last_shown = 0, texts_next = 0, graph_at = 0;
    if (!level) {
        if (work.detail) {
            work = LsFrameStats{}, next = texts_next = graph_at = 0;
            std::lock_guard<std::mutex> lk(stats_mu);
            stats_now = work;
        }
        return;
    }
    bool changed = (int)work.detail != (level | bits);
    work.detail = level | bits;
    const int64_t now = prof_now();
    double shown = 0, game = 0;
    if (fps_take(now, shown_frames.load(), game_frames.load(), &next, &last_shown, &last_game, &shown, &game)) {
        work.fps = shown;
        work.framegen = framegen_running() >= 1;   // (as it runs: a change that waits for a restart, not yet)
        work.game_fps = work.framegen ? game : shown;   // (the game's own against its cap, with frame generation too)
        const char* who = work.framegen ? framegen_maker_name() : nullptr;   // (DLSS FG, FSR 3.1 FG or Built-in FG, or DLSS FG paused)
        stats_put(work.framegen_by, sizeof work.framegen_by, who ? who : "");
        changed = true;
    }
    if (now >= texts_next) {   // (the lines past the number: four times a second, each over the last half second)
        texts_next = now + fs::kSecond / 4;
        fps_texts(clock, level, work);
        stats_footer((want & LS_STATS_RENDER) != 0, work);
        if (want & LS_STATS_LOAD) stats_load(clock, work);
        changed = true;
    }
    // (the columns from the ring at most 60 times a second: at the cap Uncapped's 1000 fps, 4 s of frames each present cost
    // more than the reading; a 4 s graph moves a column every 62.5 ms)
    if (level >= fs::kGraph && (clock - graph_at >= fs::kSecond / 60 || clock < graph_at)) {
        graph_at = clock;
        static fs::Frame col[LS_STATS_COLUMNS];
        static bool mark[LS_STATS_COLUMNS];
        (void)fps_graph(clock, LS_STATS_COLUMNS, col, mark, &work.scroll);   // (fixed slots, scrolled by how far into the newest one now is)
        // (the newest slot's start on the host's clock, hos_now_ns: longshot/time's now() and the UI's presents', so a mod
        // slides its graph by it; stamped by the
        // slot, so it is the same to the ns at every reading: the renderer's slot start moved by one offset between the
        // clocks, taken again only when they part by a millisecond (a mod finds a column read twice by its stamp, and
        // a graph stamped by it slides without a jerk)
        const int64_t host_now = host && host->now_ns ? host->now_ns() : 0;
        static int64_t clock_offset = 0;
        const int64_t span = fs::kGraphWindow / LS_STATS_COLUMNS, offset = host_now - clock;
        if (!clock_offset || offset - clock_offset > 1000000 || clock_offset - offset > 1000000) clock_offset = offset;
        work.slot_ns = host_now ? clock / span * span + clock_offset : 0;
        for (int i = 0; i < LS_STATS_COLUMNS; i++) {
            LsStatsColumn& c = work.columns[i];
            c.at_ns = col[i].ms > 0 ? col[i].at_ns : 0, c.ms = col[i].ms, c.marked = mark[i];
            for (int p = 0; p < fs::kParts; p++) c.part[p] = col[i].part[p];
            for (int k = 0; k < fs::kRtParts; k++) c.rt[k] = col[i].rt[k];
        }
        changed = true;
    }
    if (changed) {
        std::lock_guard<std::mutex> lk(stats_mu);
        stats_now = work;
    }
}

/// A rate over the half-second that just ended. The first call only starts that interval: the frames since launch,
/// divided by one second, were shown as the rate the moment the counter was turned on.
bool fps_take(int64_t now, int64_t shown, int64_t game, int64_t* next, int64_t* last_shown, int64_t* last_game,
              double* shown_rate, double* game_rate) {
    if (now < *next) return false;
    const bool have = *next != 0;
    if (have) {
        const double secs = (now - *next + 500000000) / 1e9;
        *shown_rate = (shown - *last_shown) / secs;
        *game_rate = (game - *last_game) / secs;
    }
    *last_shown = shown;
    *last_game = game;
    *next = now + 500000000;
    return have;
}

} // namespace mkwvk
