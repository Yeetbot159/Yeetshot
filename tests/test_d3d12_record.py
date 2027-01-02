"""Direct3D 12 on the Xbox: recording the game's picture (gpu/d3d12/d3d_record_rules.h): which presents are taken, the buffers the
pictures come back in, what the menu's row and the app's answers lead to, when the memory ends it, and where a picture of another
shape lies. No GPU and no game file:

    python -I -B tests/test_d3d12_record.py
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CPP = r"""
#include <cstdio>
#include "gpu/d3d12/d3d_record_rules.h"
using namespace d3d;
using Do = RecordRow::Do;
int bad;
#define CHECK(x) do { if (!(x)) printf("FAIL line %d: %s\n", __LINE__, #x), bad++; } while (0)

int taken(double fps, double seconds, double jitter = 0) {
    RecordPace p;
    p.begin();
    int n = 0;
    for (int i = 0; i < int(fps * seconds); i++) n += p.due(int64_t((i / fps + (i % 2 ? jitter : 0)) * 1e9) + 1);
    return n;
}

int main() {
    // 30 a second of a faster game, each one of a slower or as fast, and no burst after a stop
    CHECK(taken(60, 10) >= 299 && taken(60, 10) <= 301);
    CHECK(taken(120, 10) >= 299 && taken(120, 10) <= 301);
    CHECK(taken(45, 10) >= 290 && taken(45, 10) <= 301);
    CHECK(taken(30, 10) == 300 && taken(20, 10) == 200);
    CHECK(taken(30, 10, 0.006) == 300);
    RecordPace p;
    p.begin();
    CHECK(p.due(0) && !p.due(1'000'000) && p.due(5'000'000'000) && !p.due(5'010'000'000) && p.due(5'034'000'000));
    p.begin();
    CHECK(p.due(5'035'000'000));

    // the buffers: in the order they were sent, none twice, none waited for
    RecordRing<3> r;
    CHECK(r.idle() && r.take() == 0 && r.done(100) == -1);
    r.sent(0, 10), r.sent(r.take(), 11), r.sent(r.take(), 12);
    CHECK(r.take() == -1 && !r.idle() && r.done(9) == -1);
    CHECK(r.done(11) == 0);
    r.free(0);
    r.sent(r.take(), 13);
    CHECK(r.done(100) == 1);
    r.free(1);
    CHECK(r.done(100) == 2);
    r.free(2);
    CHECK(r.done(12) == -1 && r.done(13) == 0);
    r.free(0);
    CHECK(r.idle());

    // the row: begun once, ended by the player; ended by the app it stays ended until the row was Off
    using namespace longshot_record;
    RecordRow w;
    CHECK(w.step(false, kOff) == Do::nothing);
    CHECK(w.step(true, kOff) == Do::start && w.step(true, kStarting) == Do::record && w.step(true, kOn) == Do::record);
    CHECK(w.step(false, kOn) == Do::stop && w.step(false, kOff) == Do::nothing);
    for (int app : {kFailed, kOff, kNone}) {
        CHECK(w.step(true, kOff) == Do::start && w.step(true, app) == Do::ended);
        CHECK(w.step(true, app) == Do::nothing && w.step(true, kOn) == Do::nothing);   // (the game changes the row some frames later)
        CHECK(w.step(false, app) == Do::nothing);
    }
    CHECK(w.step(true, kOff) == Do::start);
    w.end();
    CHECK(w.step(true, kOn) == Do::nothing && w.step(false, kOn) == Do::nothing && w.step(true, kOff) == Do::start);

    // the memory: at its limit for a while, not once
    RecordMemory m;
    m.begin();
    bool gone = false;
    for (int i = 0; i < 300; i++) gone |= m.gone(i % 20 ? 3 : 2);
    CHECK(!gone);
    for (int i = 0; i < 45; i++) gone = m.gone(3);
    CHECK(gone);

    const auto lies = [](uint32_t w, uint32_t h, int x, int y, int pw, int ph) {
        const RecordPlace p = record_place(w, h);
        return p.x == x && p.y == y && p.w == pw && p.h == ph;
    };
    CHECK(lies(1920, 1080, 0, 0, 1280, 720) && lies(640, 360, 0, 0, 1280, 720) && lies(3840, 2160, 0, 0, 1280, 720));
    CHECK(lies(2560, 1080, 0, 90, 1280, 540) && lies(640, 720, 320, 0, 640, 720) && lies(0, 9, 0, 0, 0, 0));
    for (uint32_t w = 1; w < 3000; w += 37)
        for (uint32_t h = 1; h < 2200; h += 41) {
            const RecordPlace p = record_place(w, h);
            if (p.x < 0 || p.y < 0 || p.w < 2 || p.h < 2 || p.x + p.w > 1280 || p.y + p.h > 720 || (p.x | p.y | p.w | p.h) & 1) return printf("FAIL: %u x %u\n", w, h), 1;
        }
    if (!bad) printf("ok\n");
    return bad != 0;
}
"""
cxx = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++")
if not cxx:
    raise SystemExit("no C++ compiler (set CXX)")
with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
    src, exe = Path(d) / "t.cpp", Path(d) / ("t.exe" if os.name == "nt" else "t")
    src.write_text(CPP, encoding="utf-8")
    subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-I", str(ROOT), str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    print(r.stdout.strip())
    if r.returncode or r.stdout.strip() != "ok":
        raise SystemExit("FAIL: the recording's rules")
