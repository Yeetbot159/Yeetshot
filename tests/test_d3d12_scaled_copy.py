"""Direct3D 12, the console's: a copy into or out of a render target held smaller than the game's texture (RX_D3D12_MAX_RT_DIM)
stays inside it, and the targets copies write (colour ones: a font's cache of letters, an atlas) are held whole. A copy named the
game's texels whatever the target's size was, and one past its edge had Direct3D refuse the whole command list. Compiles
gpu/d3d12/d3d_scaled_copy.h; no GPU, driver or game file:

python -I -B tests/test_d3d12_scaled_copy.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

PROGRAM = r"""
#include "d3d_scaled_copy.h"
#include <cstdio>
using namespace d3d;
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
int main() {
    // which targets are held smaller: square shadow maps past the size, no colour one unless all are asked
    NEED(held_smaller(1024, 2048, 2048, true, false) && !held_smaller(1024, 1024, 1024, true, false));
    NEED(!held_smaller(1024, 2048, 2048, false, false) && !held_smaller(1024, 4096, 4096, false, false));
    NEED(!held_smaller(1024, 1536, 864, true, false) && !held_smaller(0, 4096, 4096, true, true));
    NEED(held_smaller(1024, 1536, 864, false, true) && held_smaller(1024, 1536, 864, true, true));
    // a target of its own size: the region as asked, cut at the edge
    uint32_t x = 100, w = 50;
    NEED(scaled_span(2048, 2048, x, w) && x == 100 && w == 50);
    x = 2000, w = 100;
    NEED(scaled_span(2048, 2048, x, w) && x == 2000 && w == 48);
    // half the size: a part past the smaller one's edge lands inside it, a whole one is the whole of it
    x = 1500, w = 32;
    NEED(scaled_span(2048, 1024, x, w) && x == 750 && w == 16);
    x = 0, w = 2048;
    NEED(scaled_span(2048, 1024, x, w) && x == 0 && w == 1024);
    x = 2048, w = 1;
    NEED(!scaled_span(2048, 1024, x, w));
    // every region of every size stays inside, and neighbours meet
    for (uint32_t logical : {1u, 2u, 3u, 160u, 1500u, 2048u, 4096u})
        for (uint32_t physical : {1u, 2u, 72u, 128u, 1024u, 2048u, 4096u})
            for (uint32_t from = 0; from < logical; from += 1 + logical / 37)
                for (uint32_t size : {1u, 2u, 63u, 512u, 4096u}) {
                    uint32_t f = from, n = size, f2 = from + size, n2 = size;
                    NEED(scaled_span(logical, physical, f, n) && n && f + n <= physical);
                    if (physical >= logical && f2 < logical) NEED(scaled_span(logical, physical, f2, n2) && f2 == f + n);
                }
    return 0;
}
"""

with tempfile.TemporaryDirectory(prefix="longshot-scaled-copy-") as tmp:
    src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
    src.write_text(PROGRAM)
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "d3d12"), str(src), "-o", str(exe)],
                   check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    if r.returncode:
        raise SystemExit(r.stdout + r.stderr or "failed: %d" % r.returncode)

source = (ROOT / "gpu/d3d12/d3d_texture.cpp").read_text(encoding="utf-8")
for name, call, copy in (("copy_b2t", "side_held(at, h.rd)", "CopyTextureRegion("),
                         ("copy_t2t", "side_held(s, hs.rd) || !side_held(d, hd.rd)", "ResolveSubresource(")):
    body = source[source.index("void %s(" % name):]
    if not 0 < body.find(call) < body.index(copy):
        raise SystemExit("FAIL: %s copies without asking where its region lies in the target held" % name)
if "held_smaller(max_rt_dim, rd.Width, rd.Height, depth, clamp_all)" not in source:
    raise SystemExit("FAIL: d3d_texture.cpp makes render targets smaller by another rule than held_smaller")
print("PASS: copies stay inside a render target held smaller, and the colour ones are held whole")
