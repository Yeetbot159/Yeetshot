"""Direct3D 12: a mesh draw whose colour is left out does not leave its depth behind, white in the picture.

The game draws a culled list twice: its depth alone, then its colour where that depth is. With the depth and no colour the sky is
painted into the shape. The depth was held while the colour's pipelines were made, but not when they never were: a stage the
console's driver refused, or one left out as too large. gpu/d3d12/d3d_mesh_lists.h, run here:
- held while the colour draw is left out, for whatever reason, and for 120 presents after; let go once it is drawn;
- another colour draw of the same list that is drawn keeps its depth beside one that never is;
- the lists kept stay few.
And mesh_one tells it of every way out. No GPU, driver or game file:

python -I -B tests/test_d3d12_mesh_lists.py [--cxx g++]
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
mesh = block(code, "static bool mesh_one(const State& s, const Attachment color[8], const Attachment& depth, const MeshArgs& m)")
at = mesh.find("MeshLeft ends{p->key, m.indirect, role};")
need(at >= 0, "a mesh draw left out for good does not say so to its list: its depth is drawn, white in the picture")
rest = mesh[at:]
need(re.search(r"role == MeshRole::DepthOnly && mesh_lists\.held\(m\.indirect,", rest), "a depth-only draw does not ask whether its colour is left out")
need(rest.count("ends.drawn = true") == 2, "a mesh draw that is drawn, on its own or in a batch, counts as left out")
need("no pipeline for its task or mesh stage" in rest and "its program does not translate" in rest, "a way out for good comes before the list is told")
guard = re.search(r"struct MeshLeft \{.*?\n\};", code, re.S)
need(guard and "mesh_lists.drew(list, now) : mesh_lists.left(list, for_good, now)" in guard.group(0), "the list is not told on every way out")

TEST = r'''
#include "d3d_mesh_lists.h"
#include <cstdio>
#include <cstdlib>
using d3d::MeshLists;
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
int main() {
    MeshLists m;
    NEED(!m.held(1, 0));
    m.left(1, false, 10);                                   // (its pipelines are being made)
    NEED(m.held(1, 10) && m.held(1, 130) && !m.held(1, 131) && !m.held(2, 10));
    m.drew(1, 20);
    NEED(!m.held(1, 20));
    for (int64_t t = 200; t < 1000; t++) {
        m.left(3, true, t);
        NEED(m.held(3, t + 1));
    }   // (never made)
    m.drew(4, 50), m.left(4, true, 50);                     // (one colour draw drawn, another never)
    NEED(!m.held(4, 51));
    m.left(4, true, 171);
    NEED(m.held(4, 171));                                   // (the first no longer is)
    m.drew(5, 60), m.left(5, false, 61);                    // (one left out for now holds it all the same)
    NEED(m.held(5, 62));
    for (uint64_t i = 0; i < 100000; i++) m.left(1000 + i, true, 2000 + (int64_t)i);
    NEED(m.size() <= 4097 && m.held(1000 + 99999, 2000 + 99999));
    puts("ok");
}
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "m.cpp", Path(d) / "m.exe"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0 and "ok" in r.stdout, "the lists: " + r.stdout + r.stderr)
print("PASS: a mesh draw whose colour is left out leaves its depth out too, whatever left it out")
