"""Direct3D 12: the FPS counter has numbers. The counter is the system mod fps-counter, which draws what the renderer's frame_stats
hands it (game/settings_caps.h LsFrameStats); this back end answered "none", so the counter showed nothing on the console.
Compiles gpu/d3d12/d3d_stats.cpp with stand-ins for the back end's counters and vk_fps.cpp's frames; no GPU, driver or game file:

python -I -B tests/test_d3d12_frame_stats.py [--cxx g++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

STANDINS = r'''
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include "game/settings_abi.h"
#include "game/settings_caps.h"
#include "gpu/vk/fps_stats.h"
#include "gpu/vk/upscale_route.h"
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
struct MkwVkHost { int64_t (*now_ns)(); };
int64_t clock_now = 5000000000;
namespace mkwvk {
extern const MkwVkHost* host;
std::atomic<int> fps_level_now{0};
std::atomic<bool> fps_load_now{false};
fps_stats::Ring<fps_stats::kRing> ring;
int64_t fps_clock() { return clock_now; }
fps_stats::Summary fps_summary(int64_t now, int64_t window, int64_t low) { return fps_stats::summarize(ring, now, window, low); }
float fps_graph(int64_t now, int count, fps_stats::Frame* f, bool* marks, double* scroll) {
    static int idx[512];
    fps_stats::columns(ring, now, fps_stats::kGraphWindow, count, idx, marks, scroll);
    for (int c = 0; c < count; c++) f[c] = idx[c] >= 0 ? ring.back(idx[c]) : fps_stats::Frame{};
    return 0;
}
int fps_samples(int64_t since, int64_t, int cap, fps_stats::Frame* out) {
    int n = 0;
    while (n < ring.size() && n < cap && ring.back(n).at_ns > since) n++;
    for (int i = 0; i < n; i++) out[i] = ring.back(n - 1 - i);
    return n;
}
int64_t slot_wait_ns() { return clock_now / 100; }
int64_t draws_so_far = 0;
void draw_stats(int64_t* d, int64_t* s, int64_t* c, int64_t* p) { *d = draws_so_far, *s = 0, *c = 0, *p = 7; }
namespace upscale_route {
int wants = 0;
bool drawn = true;
void want() { wants++; }
bool latest(Sample* s, int64_t) { *s = {Route::StandIn, 0, true, 640, 360, 1280, 720}; return drawn; }
}
}
namespace d3d {
std::mutex replay_mu;
struct { std::string name = "SraKmd ", driver = "1.2.3.4"; } dev;
int64_t submit_ns() { return 0; }
int64_t gpu_total = 0;
int64_t gpu_time_total() { return gpu_total; }
uint64_t process_memory_mb() { return 4700; }
void draw_counts(int64_t* p, int64_t* m) { *p = *m = 0; }
void texture_stats(int64_t* made, void*, void*, void*, void*, void*) { *made = 12; }
enum { kWorkUpload };
struct WorkTotals { int64_t amount[1]; };
WorkTotals work_totals() { return {}; }
bool video_memory_use(uint64_t* u, uint64_t* b) { *u = 3ull << 30, *b = 4ull << 30; return true; }
LsSettings set{};
const LsSettings* settings_now() { return &set; }
}
'''
MAIN = r'''
int main() {
    static const MkwVkHost h{[] { return clock_now + 1000000000000; }};
    mkwvk::host = &h;
    static LsFrameStats st{};
    // (a frame each 25 ms, 40 fps, 100 draws in each, with a reader asking as the mod does)
    const auto play = [&](int frames, int detail) {
        for (int i = 0; i < frames; i++) {
            clock_now += 25000000, mkwvk::draws_so_far += 100;
            if (mkwvk::fps_load_now) d3d::gpu_total += 20000000;   // (timed only while the load is asked for)
            mkwvk::fps_stats::Frame f;
            f.at_ns = clock_now, f.ms = 25.0f, f.gpu_ms = 20.0f;
            mkwvk::ring.push(f);
            if (detail && !d3d::frame_stats(&st, detail)) return false;
            d3d::stats_present();
        }
        return true;
    };
    NEED(d3d::frame_stats(&st, 0) == 0);   // (before the first picture: not "0 FPS")
    play(4, 0);
    NEED(mkwvk::fps_level_now == 0);       // (nobody asks: nothing measured)
    NEED(play(80, LS_STATS_FPS) && st.size == sizeof st && st.layout == LS_CAPS_LAYOUT);
    NEED((st.detail & 15) == LS_STATS_FPS && std::fabs(st.fps - 40) < 0.5 && st.game_fps == st.fps && !st.framegen);
    NEED(std::fabs(st.target_ms - 1000.0 / 60) < 0.01);   // (the cap's row at 60)
    NEED(st.version[0] && !strcmp(st.gpu, "SraKmd") && strstr(st.driver, "1.2.3.4") && !st.render[0][0]);
    NEED(play(80, LS_STATS_DEV | LS_STATS_RENDER) && mkwvk::fps_level_now == LS_STATS_DEV && mkwvk::upscale_route::wants);
    NEED(std::fabs(st.frame_ms - 25) < 0.01 && std::fabs(st.low_fps - 40) < 0.1 && std::fabs(st.gpu_ms - 20) < 0.01);
    NEED(!strcmp(st.dev[mkwvk::fps_stats::kDraws], "100") && !strcmp(st.dev[mkwvk::fps_stats::kVram], "3.0 of 4.0 GB"));
    NEED(!st.vram_over && !strcmp(st.dev[mkwvk::fps_stats::kPipelines], "7"));
    NEED(!strcmp(st.render[0], "Resolution 640x360 to 1280x720 (50%)") && strstr(st.render[1], "FXAA"));
    int columns = 0;
    for (const LsStatsColumn& c : st.columns) columns += c.ms > 24 && c.ms < 26;
    NEED(columns > 25 && st.slot_ns > 1000000000000);
    static LsStatsColumn got[8];
    NEED(d3d::frame_samples(got, 8, 0) == 8 && got[7].at_ns == clock_now + 1000000000000 && got[0].at_ns < got[7].at_ns);
    // (the load beside the rate alone: the GPU's timestamps and none of the Breakdown's work, the memory from what is counted)
    NEED(!mkwvk::fps_load_now && !st.vram_mb && !st.ram_mb);
    play(100, 0);
    NEED(play(120, LS_STATS_FPS | LS_STATS_LOAD) && mkwvk::fps_level_now == LS_STATS_FPS && mkwvk::fps_load_now);
    NEED(st.detail == (LS_STATS_FPS | LS_STATS_LOAD) && std::fabs(st.gpu_load - 80) < 3 && st.vram_mb == 3072);
    NEED(st.vram_limit_mb == 4096 && st.ram_mb == 4700);
    // (a game built before the load: its struct ends at gpu_load, and nothing past it is touched)
    static LsFrameStats old{};
    old.size = offsetof(LsFrameStats, gpu_load), old.gpu_load = 12345, old.vram_limit_mb = 54321;
    NEED(d3d::frame_stats(&old, LS_STATS_FPS) && old.fps == st.fps && old.slot_ns == st.slot_ns && old.layout == LS_CAPS_LAYOUT);
    NEED(old.size == offsetof(LsFrameStats, gpu_load) && old.gpu_load == 12345 && old.vram_limit_mb == 54321);
    play(100, 0);
    NEED(!mkwvk::fps_load_now && mkwvk::fps_level_now == 0 && d3d::frame_stats(&st, 0) == 1 && !st.detail);   // (the counter off: measured no more)
    puts("PASS: the FPS counter's numbers on Direct3D 12");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    d3d = ROOT / "gpu" / "d3d12"
    api = (d3d / "d3d_api.cpp").read_text(encoding="utf-8")
    if "return frame_stats(out, detail);" not in api or "return frame_samples(out, cap, since_ns);" not in api:
        raise SystemExit("RED: d3d_api.cpp answers the FPS counter with no numbers")
    shown = block(api, "void api_present(const nvn_tex* t, const int crop[4]) {")
    if "stats_present();" not in shown or shown.index("fps_presented();") > shown.index("stats_present();"):
        raise SystemExit("RED: the counter's numbers are not made at the present, after its frame")
    if "upscale_route::wanted()" not in block((d3d / "d3d_draw.cpp").read_text(encoding="utf-8"), "bool upscale_stub(const State& s) {"):
        raise SystemExit("RED: the gameplay upscale is not told to the counter's render lines")
    source = re.sub(r'#include "[^\n]*', "", (d3d / "d3d_stats.cpp").read_text(encoding="utf-8"))   # (the stand-ins above)
    with tempfile.TemporaryDirectory(prefix="longshot-d3d12-stats-") as tmp:
        src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
        src.write_text(STANDINS + "const MkwVkHost* mkwvk::host;\n" + source + MAIN, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-I", str(ROOT), str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=60)


if __name__ == "__main__":
    main()
