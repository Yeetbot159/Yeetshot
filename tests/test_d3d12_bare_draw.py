"""A draw with no target bound runs, for what its fragment shader stores (gpu/d3d12/d3d_bare_draw.h, d3d_draw.cpp bare_targets). It was left out,
"no target", in five of every six pictures of each console's log; the Vulkan back end runs it over the viewport's area:
- what binds nothing: no colour and no depth target. One the game binds and there is none of here is another case, and stays left out;
- the area: the first viewport's far corner, 1 to 16,384, also for a viewport of negative size or of no numbers;
- draws and mesh draws both, and RX_D3D12_BARE_DRAWS=0 has the old rule.
No GPU, driver or game file:

python -I -B tests/test_d3d12_bare_draw.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

draw = (ROOT / "gpu/d3d12/d3d_draw.cpp").read_text(encoding="utf-8")
replay = (ROOT / "gpu/d3d12/d3d_replay.cpp").read_text(encoding="utf-8")
if draw.count("if (!draw_targets(color, depth, &tg) && !bare_targets(s, &tg)) return left(st_other, \"no target\");") != 2:
    sys.exit("a draw or a mesh draw with no target bound is left out")
at = replay.index("case NOP_SET_RT:")
if "q.s.no_targets = binds_no_target(*s);" not in replay[at:replay.index("case NOP_CLEAR_COLOR:", at)]:
    sys.exit("NOP_SET_RT does not say that it binds nothing")

PROGRAM = r"""
#include "d3d_bare_draw.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
using namespace d3d;
static int env_int(const char*, int) { const char* e = std::getenv("RX_D3D12_BARE_DRAWS"); return e ? std::atoi(e) : 1; }
template <class... A> static void logf(const char*, A...) {}
struct State { float viewport[16][4]{}; bool no_targets = false; };
struct DrawTargets { uint32_t width = 0, height = 0; };
@CUT@
struct Tex {};
struct SetRt { int n = 0; Tex* color[8]{}; Tex* depth = nullptr; };
static int bad;
#define CHECK(c) do { if (!(c)) ++bad, std::printf("FAIL line %d: %s\n", __LINE__, #c); } while (0)
int main(int argc, char**) {
    Tex t;
    SetRt none, gap, one, ds, stale;
    gap.n = 3, one.n = 2, one.color[1] = &t, ds.depth = &t, stale.color[2] = &t;   // (stale: past n, not bound)
    CHECK(binds_no_target(none) && binds_no_target(gap) && binds_no_target(stale));
    CHECK(!binds_no_target(one) && !binds_no_target(ds));
    const auto area = [](float x, float y, float w, float h, uint32_t ww, uint32_t hh) {
        const float vp[4] = {x, y, w, h};
        uint32_t gw = 0, gh = 0;
        bare_area(vp, &gw, &gh);
        return gw == ww && gh == hh;
    };
    CHECK(area(0, 0, 256, 128, 256, 128));
    CHECK(area(16, 8, 256, 128, 272, 136));
    CHECK(area(0, 128, 256, -128, 256, 128));
    CHECK(area(0, 0, 0, 0, 1, 1));
    CHECK(area(-50, 0, 20, 1e9f, 1, 16384));
    CHECK(area(NAN, 0, 64, NAN, 1, 1));
    State s;
    s.viewport[0][2] = 64, s.viewport[0][3] = 32;
    DrawTargets g;
    CHECK(!bare_targets(s, &g) && !g.width);   // (a target bound that could not be made)
    s.no_targets = true;
    CHECK(bare_targets(s, &g) == (argc < 2));
    CHECK(argc > 1 ? !g.width : g.width == 64 && g.height == 32);
    return bad != 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "bare.cpp", Path(tmp) / "bare.exe"
    src.write_text(PROGRAM.replace("@CUT@", block(draw, "bool bare_targets(const State& s, DrawTargets* g) {")), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'gpu/d3d12'}", str(src), "-o", str(exe)], check=True)
    env = {k: v for k, v in os.environ.items() if k != "RX_D3D12_BARE_DRAWS"}
    for args, more in (([], {}), (["off"], {"RX_D3D12_BARE_DRAWS": "0"})):
        if subprocess.run([str(exe), *args], env=env | more).returncode:
            sys.exit("the rule or its area is wrong")
print("ok")
