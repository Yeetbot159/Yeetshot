"""Direct3D 12: an ordinary draw whose colour is left out does not leave its depth behind, far too bright in the picture.

The game draws a character's meshes twice: their depth alone, then their colour where that depth is. With the depth and no colour the sky
is painted into the shape. Mesh draws' lists were held (tests/test_d3d12_mesh_lists.py), ordinary draws were not, and a player of issue
44 saw water, characters and Link far too bright while pipelines were made. gpu/d3d12/d3d_draw_depths.h, run here:
- a thing's depth is held from the present after its colour was left out, and let go once it is drawn, or after 120 presents;
- another colour draw of the thing that is drawn beside it keeps its depth;
- a shadow's depth, another part of the mesh and a pass over the screen are other things, and those kept stay few.
And draw_one, cut from the source, tells it of every way out. No GPU, driver or game file:

python -I -B tests/test_d3d12_draw_depths.py [--cxx g++]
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
D3D = ROOT / "gpu" / "d3d12"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


code = re.sub(r"//[^\n]*", "", (D3D / "d3d_draw.cpp").read_text(encoding="utf-8"))
draw = block(code, "static bool draw_one(const State& s, const Attachment color[8], const Attachment& depth, const DrawArgs& a) {")
at = draw.find("ColourLeft ends{colours ? thing : 0};")
need(at >= 0, "a thing's colour left out is not remembered: its depth is drawn, white in the picture")
rest = draw[at:]
for way in ("its program does not translate", "it hung the GPU in an earlier run", "its program is being translated", "its pipeline is being made", "no pipeline"):
    need(way in rest, f"a colour draw is left out ({way}) before what it draws is told")
hold = re.search(r'if \(!colours && s\.ds\.dt && s\.ds\.dw && draw_depths\.held\(thing, presents_now\(\)\) && skippable\(\)\)\s*return left_pending\(', rest)
need(hold, "a draw of the depth alone does not ask whether its colour is left out")
need(rest.index("program_wait_ahead(*p)") < hold.start() < rest.index("graphics_pipeline("), "the depth is held before it is known whether its shaders write memory")
need(rest.count("return ends.drawn = true;") == 1 and "return true;" not in rest.replace("ends.drawn = true;", ""), "a draw that is drawn counts as left out")
left = re.search(r"struct ColourLeft \{.*?\n\};", code, re.S).group(0)

TEST = r'''
#include "d3d_draw_depths.h"
#include <cstdio>
#include <cstdlib>
using namespace d3d;
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
int64_t now = 0;
int64_t presents_now() { return now; }
DrawDepths draw_depths;
@LEFT@
/// One present of a thing: its depth alone, then a colour draw for each of `made`. Whether the depth was drawn
template <class... Made> bool present(uint64_t thing, Made... made) {
    now++;
    const bool depth = !draw_depths.held(thing, presents_now());
    ([&] { ColourLeft ends{thing}; if (made) ends.drawn = true; }(), ...);
    return depth;
}
int main() {
    int scene, shadow;
    const uint64_t link = draw_thing(&scene, 0x1000, 0x2000, 0, 300, 0);
    NEED(link && link != draw_thing(&shadow, 0x1000, 0x2000, 0, 300, 0) && link != draw_thing(&scene, 0x1000, 0x2000, 300, 300, 0));
    NEED(link != draw_thing(&scene, 0x1000, 0x2000, 0, 300, 4) && link != draw_thing(&scene, 0x1100, 0x2000, 0, 300, 0));
    NEED(!draw_thing(nullptr, 1, 2, 0, 3, 0) && !draw_thing(&scene, 1, 0, 0, 3, 0) && !draw_thing(&scene, 0, 1, 0, 3, 0));
    NEED(!draw_depths.held(link, 0) && !draw_depths.held(0, 0));
    NEED(present(link, true) && draw_depths.size() == 0);      // (all is made: nothing is kept)
    NEED(present(link, false));                                // (its colour is not known to be missing yet)
    for (int i = 0; i < 500; i++) NEED(!present(link, false)); // (being made, or never made)
    NEED(!present(link, true) && present(link, true));         // (made: its depth is back with the next present)
    present(link, false);
    NEED(!present(link, false));                               // (another pipeline of it now, after a switch of its state)
    for (int i = 0; i < 5; i++) present(link, true, false);    // (one colour draw of it is drawn, another is not)
    NEED(present(link, true, false) && present(link, false, true) && present(link, true));
    present(link, false);
    now += DrawDepths::kKept - 1;
    NEED(present(link) == false && present(link) == true);     // (no colour draw takes it any more)
    { ColourLeft none{0}; }
    NEED(!draw_depths.held(0, now));
    for (uint64_t i = 1; i <= 100000; i++) draw_depths.left(1000 + i, now += i % 16 == 0);
    NEED(draw_depths.size() <= 8192 && draw_depths.held(1000 + 100000, now));
    for (uint64_t i = 1; i <= 100000; i++) draw_depths.left(900000 + i, now);
    NEED(draw_depths.size() <= 8192);
    puts("ok");
}
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t.exe"
    src.write_text(TEST.replace("@LEFT@", left), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0 and "ok" in r.stdout, "the things: " + r.stdout + r.stderr)
print("PASS: a draw whose colour is left out leaves its depth out too")
