"""Direct3D 12's dynamic resolution (gpu/d3d12/d3d_drs.h, d3d_drs.cpp): with Render resolution on Auto the 3D's size follows the GPU's
time, by the Vulkan back end's controller (gpu/vk/drs.h; its own rules are tests/test_drs.py's). Compiles both files with stand-ins for
the clock, the counters and the settings, plays presents through them and checks:
- a GPU too slow for the rate asked brings the size down, a fast one lets it back up, and a game the CPU holds back keeps it;
- the means are a frame's, over about a second, and a window with a stop in it is dropped;
- the floor is the row's, and 42 % is the upscalers' that take it;
- while frames are made between the game's, half the screen's rate is asked of the GPU; with V-Sync on, the screen's;
- a fixed share, XeSS's Native AA and RX_D3D12_DRS=0 step nothing, and Auto chosen again starts at the full size;
- the stop is its upscaler's alone: another one's first frames are whole.
No GPU, driver or game file:

python -I -B tests/test_d3d12_dynamic_resolution.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

PROGRAM = r"""
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "d3d_drs.h"
#include "d3d_settings.h"
#include "../vk/fps_stats.h"
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
int64_t clock_ns = 1, gpu_ns = 0, drawn = 0;
int refresh = 60000, steps = 0;
bool making = false, full = false;
LsSettings rows{};
bool no_rows = false;
namespace mkwvk {
int64_t fps_clock() { return clock_ns; }
void draw_stats(int64_t* a, int64_t* b, int64_t* c, int64_t* d) { *a = drawn, *b = *c = *d = 0; }
}
namespace d3d {
int env_int(const char* n, int other) { const char* v = getenv(n); return v ? atoi(v) : other; }
int64_t gpu_time_total() { return gpu_ns; }
int present_refresh_mhz() { return refresh; }
bool framegen_making() { return making; }
bool temporal_full_scale() { return full; }
bool temporal_xess_runs() { return false; }
const LsSettings* settings_now() { return no_rows ? nullptr : &rows; }
void logf(const char*, ...) { steps++; }
}
/* PRODUCTION */
using namespace d3d;
namespace ur = mkwvk::upscaler_rows;
/// seconds of play at a frame each frame_ms, the GPU's part gpu_ms
void play(double seconds, double frame_ms, double gpu_ms, int draws = 900) {
    for (double t = 0; t < seconds * 1000; t += frame_ms)
        clock_ns += (int64_t)(frame_ms * 1e6), gpu_ns += (int64_t)(gpu_ms * 1e6), drawn += draws, drs_present();
}
int at(int upscaler = ur::GAME) { return ur::percent(drs_resolution(upscaler)); }
void again() { rows.resolution = 1, drs_present(), rows.resolution = 0; }
int main(int argc, char**) {
    rows.drs_min_scale = 2;
    if (argc > 1) {   // (RX_D3D12_DRS=0)
        play(20, 50, 48);
        CHECK(!drs_allowed() && !drs_wanted() && at() == 0);
        return puts("ok"), 0;
    }
    {
        DrsWindow w;
        DrsWindow::Means m;
        CHECK(!w.present(1000, 5, 7, &m));
        int64_t t = 1000, g = 5, d = 7;
        int n = 0;
        do t += 50'000'000, g += 30'000'000, d += 400, n++; while (!w.present(t, g, d, &m));
        CHECK(n == 20 && m.gpu_ms == 30 && m.draws == 400 && m.fps == 20);
        for (int i = 0; i < 4; i++) CHECK(!w.present(t += 900'000'000, g, d, &m));   // (3.6 s: a stop in it)
        n = 0;
        do t += 250'000'000, n++; while (!w.present(t, g, d, &m));
        CHECK(n == 4 && m.fps == 4);   // (and the next starts after it)
    }
    no_rows = true;
    play(5, 50, 48);
    CHECK(!drs_wanted() && at() == 0);
    no_rows = false;
    CHECK(drs_wanted());
    play(2, 16, 10);
    CHECK(at() == 100);
    play(20, 50, 10);   // (20 a second, the GPU idle most of it: the CPU's fault)
    CHECK(at() == 100 && steps == 0);
    play(10, 50, 48);
    CHECK(at() < 100 && steps > 0);
    play(60, 60, 58);
    CHECK(at() == 50);   // (the floor)
    play(90, 16, 4);
    CHECK(at() == 100);
    again();
    CHECK(at() == 0);

    rows.dlss = ur::FSR3, rows.drs_min_scale = 1;
    play(60, 60, 58);
    CHECK(at(ur::FSR3) == 42 && at(ur::GAME) == 0);
    rows.drs_min_scale = 0, play(60, 60, 58);
    CHECK(at(ur::FSR3) == 33);
    rows.dlss = ur::GAME, rows.drs_min_scale = 2;
    CHECK(at(ur::GAME) == 0);
    play(2, 16, 10);
    CHECK(at(ur::GAME) == 100 && at(ur::FSR3) == 0);

    again();
    making = true;   // (30 a second, each followed by a made one: 28 ms of the GPU is in time)
    play(40, 33.4, 28);
    CHECK(at() == 100);
    making = false, again();
    play(40, 33.4, 28);
    CHECK(at() < 100);
    again();
    rows.frame_rate_cap = 3, refresh = 60000, rows.vsync = 1;   // (a cap of 120 on a screen of 60: 12 ms is in time with V-Sync on)
    play(40, 16.7, 12);
    CHECK(at() == 100);
    rows.vsync = 2, again();
    play(40, 16.7, 12);
    CHECK(at() < 100);
    rows.frame_rate_cap = 0, rows.vsync = 0;

    full = true, drs_present();
    CHECK(!drs_wanted() && at() == 0);
    full = false, rows.resolution = 2;
    play(20, 60, 58);
    CHECK(!drs_wanted() && at() == 0);
    puts("ok");
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    source = (ROOT / "gpu/d3d12/d3d_drs.cpp").read_text(encoding="utf-8")
    source = re.sub(r'#include "[^\n]*', "", source)   # (Direct3D's headers: the stand-ins above)
    with tempfile.TemporaryDirectory(prefix="longshot-d3d12-drs-") as tmp:
        src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t"
        src.write_text(PROGRAM.replace("/* PRODUCTION */", source), encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-I", str(ROOT), "-I", str(ROOT / "gpu/d3d12"), str(src), "-o", str(exe)],
                       check=True)
        clean = {k: v for k, v in os.environ.items() if k not in ("RX_D3D12_DRS", "HOS_RES_SCALE", "HOS_FPS_MAX")}
        for more, env in (([], {}), (["off"], {"RX_D3D12_DRS": "0"}), (["off"], {"HOS_RES_SCALE": "0.5"})):
            r = subprocess.run([str(exe), *more], capture_output=True, text=True, timeout=60, env=clean | env)
            if r.returncode or r.stdout.strip() != "ok":
                raise SystemExit(f"FAILED {env}: {r.stdout}{r.stderr}")
    print("PASS: Direct3D 12's dynamic resolution")


if __name__ == "__main__":
    main()
