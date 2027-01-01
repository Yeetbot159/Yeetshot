"""Direct3D 12: the log says why a program's draws take more than one pipeline, and the console makes none twice.

A Series S made 2,463 pipelines of draws in one run, 31 minutes of its driver's work, and its log could not say of how many programs.
gpu/d3d12/d3d_pipe_variety.h, run here: each new pipeline of a program is counted by what sets it apart from the nearest it had.
And in gpu/d3d12/d3d_draw.cpp:
- each pipeline made for a draw is counted once, by every part of its key;
- one that another program had made with the same shaders and state is taken, not made again, on the console alone: elsewhere the
  pipeline store's are swapped for others later. No GPU, driver or game file:

python -I -B tests/test_d3d12_pipe_variety.py [--cxx g++]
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


TEST = r'''
#include <cstdio>
#include "d3d_pipe_variety.h"
using namespace d3d;
int main() {
    PipeVariety v;
    if (!v.line().empty()) return 1;
    v.made(7, {1, 1, 1, 1, 1, 1});
    v.made(7, {1, 1, 2, 1, 1, 1});   // (another bias)
    v.made(7, {1, 1, 3, 1, 1, 1});   // (and another)
    v.made(7, {2, 1, 3, 1, 1, 1});   // (other targets than the third, not than the first)
    v.made(7, {3, 9, 1, 1, 1, 1});   // (two parts from the nearest)
    v.made(8, {5, 5, 5, 5, 5, 5});   // (another program's first: apart from nothing)
    puts(v.line().c_str());
    return v.line().empty() && v.most_of() == 7 ? 0 : 1;   // (said once)
}
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "v.cpp", Path(d) / "v.exe"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    want = ("6 pipelines of 2 programs, the most of one 5; the others differ by the targets 1, the vertices 0, the depth bias 2, "
            "the rasterizer 0, the blending 0, the depth and stencil 0, several of these 1")
    need(r.returncode == 0 and r.stdout.strip() == want, "the count: " + r.stdout + r.stderr)

draw = re.sub(r"//[^\n]*", "", (D3D / "d3d_draw.cpp").read_text(encoding="utf-8"))
keyed = draw[draw.index("Pipe* graphics_pipeline_keyed("):]
found, counted = keyed.index("return pipe_again(it->second.get());"), keyed.index("pipe_variety.made(")
need(found < counted < keyed.index("pe->job = job_push(pipe_job(pe, "), "a pipeline the program has is counted as made")
parts = block(draw, "PipeParts pipe_parts(const Fixed& fx, const InputLayout& il, const DXGI_FORMAT rtv[8], UINT nrt, DXGI_FORMAT dsv, int samples)")
for part in ("rtv", "nrt", "dsv", "samples", "fx.raster", "fx.blend", "fx.depth", "fx.strip_cut", "fx.topology_type", "il.e"):
    need(part in parts, "the count leaves out what a pipeline is keyed by: " + part)
make = block(draw, "HRESULT make_pipeline(const Desc& d, Ref<ID3D12PipelineState>& out, bool* stored)")
need("if (pipestore_remakes()) return pipeline_new(d, pipe_key(d), out, stored);" in make, "pipelines are shared where one may be swapped for another")
need(make.index("same.find(") < make.index("pipeline_new(d, key, out, stored)") < make.index("same.emplace("), "one made before is not looked for first")
need(make.count("AddRef()") == 2, "a pipeline two programs have goes with the first")
need("pipelines_variety()" in (D3D / "d3d_present.cpp").read_text(encoding="utf-8"), "the log does not say it")
print("PASS: the log says why a program takes more than one pipeline, and the console makes none twice")
