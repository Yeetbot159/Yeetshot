"""A depth texture whose picture is not there reads as the farthest depth, not the nearest (gpu/d3d12/d3d_depth_far.h, d3d_texture.cpp
texture_srv). Nothing bound reads 0: a shadow map then has all its light in the shade, and a Series S's player saw black flashes as
its memory ran out (issue 45):
- the farthest depth is what the game clears whole depth targets to, and only 1 is one; with no clear seen a read of 0 stays;
- a depth target that went or could not be made is missing until one is made there, and the CPU's writes since are not hidden;
- texture_srv asks for it before it gives up, and before it makes a texture of storage that holds nothing;
- a depth target made after there was no room for it begins as the farthest depth: the game's clear in between went nowhere, and over
  the 0 it began with nothing of the scene was drawn;
- RX_D3D12_DEPTH_FAR=0 has the reads of 0 back.
No GPU, driver or game file (tests/test_d3d12_warp.py makes the texture on Windows' own):

python -I -B tests/test_d3d12_depth_far.py [--cxx g++]
"""
import argparse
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

texture = (ROOT / "gpu/d3d12/d3d_texture.cpp").read_text(encoding="utf-8")
replay = (ROOT / "gpu/d3d12/d3d_replay.cpp").read_text(encoding="utf-8")


def order(text, what, *parts):
    at = -1
    for part in parts:
        at = text.find(part, at + 1)
        if at < 0:
            sys.exit(f"{what}: no {part!r} after the one before it")


srv = block(texture, "bool texture_srv(const nvn_tex* t, const nvn_view* v, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at, int id,")
order(srv, "texture_srv", "depth_far_srv(t, vf.view, map, dim, at)", 'refused("render targets of another shape or format there"',
      "depth_far.missing(t->gpu, &since)", "storage_written_since(t->gpu, t->L.size, since)", "depth_far_srv(t, vf.view, map, dim, at)", "tex_make(")
order(block(texture, "Target* target_for(const nvn_tex* t) {"), "target_for", '"a render target", true)', "depth_lost(t->gpu), depth_far.refused(t->gpu)",
      "ClearDepthStencilView(x->view", "depth_begins(t->gpu), 0, 0, nullptr)", "depth_far.made(t->gpu)")
order(block(texture, "void target_free(Target* y) {"), "target_free", "const uint64_t gpu = y->gpu", "at.erase(", "depth_lost(gpu)")
order(block(replay, "void clear_ds(Queue& q, const nvn_p_clear_ds& c) {"), "clear_ds", "flags & D3D12_CLEAR_FLAG_DEPTH) compute_depth_clear", "depth_cleared(c.depth)")
order(block(texture, "bool depth_far_srv("), "depth_far_srv", 'env_int("RX_D3D12_DEPTH_FAR", 1)', "!on || !depth_far.one()", "return false")

CPP = r"""
#include "d3d_depth_far.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
using namespace d3d;
static DepthFar depth_far;
static int env_int(const char*, int) { return DEPTH_FAR; }
BEGINS
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
int main() {
    DepthFar f;
    uint32_t gen = 77;
    CHECK(!f.one());   // (nothing known yet)
    f.cleared(1.0f);
    CHECK(f.one());
    f.cleared(0.0f);   // (a reversed depth: 0 is its farthest, which nothing bound reads as)
    CHECK(!f.one());
    f.cleared(0.5f);
    CHECK(!f.one());
    f.cleared(1.0f);
    CHECK(!f.missing(0x1000, &gen) && gen == 77);
    CHECK(f.lost(0x1000, 5));
    CHECK(f.missing(0x1000, &gen) && gen == 5);
    CHECK(!f.lost(0x1000, 9));   // (refused each picture: news once, so what is found for textures is not thrown away each time)
    CHECK(f.missing(0x1000, &gen) && gen == 9);
    CHECK(!f.missing(0x2000, &gen));
    f.made(0x1000);
    CHECK(!f.missing(0x1000, &gen));
    CHECK(f.lost(0x1000, 10));
    for (uint64_t i = 0; i < 100000; i++) f.lost(0x10000 + i, 1);   // (bounded)
    CHECK(!f.missing(0x1000, &gen) && f.missing(0x10000 + 99999, &gen));
    CHECK(depth_begins(0x1000) == 0.0f);   // (made on first use: 0, as before)
    depth_far.refused(0x1000);
    CHECK(depth_begins(0x1000) == 0.0f);   // (no clear of the game's seen: not known which is far)
    depth_far.cleared(1.0f);
    CHECK(depth_begins(0x1000) == (DEPTH_FAR ? 1.0f : 0.0f) && depth_begins(0x2000) == 0.0f);
    depth_far.made(0x1000);
    CHECK(depth_begins(0x1000) == 0.0f);   // (once: the next one there is another picture's)
    depth_far.refused(0x1000), depth_far.cleared(0.0f);
    CHECK(depth_begins(0x1000) == 0.0f);   // (a reversed depth)
    for (uint64_t i = 0; i < 100000; i++) depth_far.refused(0x10000 + i);
    CHECK(!depth_far.was_refused(0x1000));
    std::puts("ok");
}
"""
CPP = CPP.replace("BEGINS", block(texture, "static float depth_begins(uint64_t gpu) {"))
with tempfile.TemporaryDirectory() as d:
    for on in (1, 0):
        src, exe = Path(d) / "t.cpp", Path(d) / f"t{on}"
        src.write_text(CPP, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-DDEPTH_FAR={on}", "-I", str(ROOT / "gpu/d3d12"), str(src),
                        "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        if r.stdout.strip() != "ok":
            sys.exit(r.stdout or "failed")
print("a depth texture with no picture reads as the farthest depth, and one made late begins with it")
