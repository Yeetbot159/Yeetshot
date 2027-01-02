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
    // (the shadow map that changes its size nearly every frame: below the most, too, it is held at few sizes, never smaller, never past the most)
    NEED(held_shared(1024, 957, 957, true) == 1024 && held_shared(1024, 880, 880, true) == 896 && held_shared(1024, 1000, 1000, true) == 1024);
    {
        uint32_t sizes = 0, last = 0;
        for (uint32_t w = 129; w < 1024; w++) {
            const uint32_t h = held_shared(1024, w, w, true);
            NEED(h >= w && h < w + 128 && h <= 1024);
            if (w % 64) sizes += h != last, last = h;
        }
        NEED(sizes == 7);
    }
    // (the game's fixed ones, 384, 512, 768 and the like, colour, another shape, and a PC, which has no most: as they are)
    NEED(held_shared(1024, 384, 384, true) == 384 && held_shared(1024, 320, 320, true) == 320 && held_shared(1024, 1024, 1024, true) == 1024);
    NEED(held_shared(1024, 957, 957, false) == 957 && held_shared(1024, 957, 540, true) == 957 && held_shared(0, 957, 957, true) == 957);
    NEED(held_shared(1024, 100, 100, true) == 100 && held_shared(1000, 957, 957, true) == 957 && held_shared(1024, 1917, 1917, true) == 1917);
    // a texture of zeros: small, its shape kept, room for its levels, whole blocks
    const auto zero = [](uint32_t w, uint32_t h, uint32_t levels, uint32_t b) { zero_size(w, h, levels, b, b); return (uint64_t)w << 32 | h; };
    const auto wh = [](uint64_t w, uint64_t h) { return w << 32 | h; };
    NEED(zero(12288, 12288, 1, 1) == wh(96, 96) && zero(4096, 1024, 1, 1) == wh(64, 16) && zero(64, 64, 1, 1) == wh(64, 64));
    NEED(zero(4096, 4096, 13, 1) == wh(4096, 4096) && zero(4096, 4096, 10, 1) == wh(512, 512) && zero(4097, 4096, 1, 1) == wh(4097, 4096));
    NEED(zero(8192, 8, 1, 4) == wh(4096, 4) && zero(6144, 6144, 1, 4) == wh(96, 96));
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
    // which copies are a pass that scales: other sizes, or other texel sizes; one size of both is a copy of the bits
    NEED(scaled_pass(1536, 864, 4, 1280, 720, 4) && scaled_pass(64, 64, 4, 64, 64, 8) && scaled_pass(64, 64, 4, 64, 32, 4));
    NEED(!scaled_pass(64, 64, 4, 64, 64, 4));
    // a pass's texels lie inside the source's region, from its corner to its end, whatever the sizes
    struct R { uint32_t at, size, level; };
    for (const R& s : {R{0, 1536, 1536}, R{100, 200, 1536}, R{1535, 1, 1536}, R{0, 1, 1}})
        for (uint32_t n : {1u, 7u, 720u, 1280u, 4096u}) {
            const ScaledPush q = scaled_push(s.at, s.at, s.size, s.size, s.level, s.level, 5, 6, n, n, true);
            NEED(q.at[0] == 5 && q.at[1] == 6 && q.size[0] == (int)n && q.size[1] == (int)n && q.srgb == 1);
            for (uint32_t i = 0; i < n; i++) {
                const double x = (q.from[0] + (i + 0.5) * q.step[0]) * s.level, want = s.at + (i + 0.5) * s.size / n;
                NEED(x > s.at && x < s.at + s.size && x - want < 0.01 && want - x < 0.01);
                NEED(q.from[0] == q.from[1] && q.step[0] == q.step[1]);
            }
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
if "held_shared(max_rt_dim, rd.Width, rd.Height, depth)" not in source:
    raise SystemExit("FAIL: d3d_texture.cpp makes a render target of its own for each size a shadow map passes through")
if "held_smaller(max_rt_dim, rd.Width, rd.Height, depth, clamp_all)" not in source:
    raise SystemExit("FAIL: d3d_texture.cpp makes render targets smaller by another rule than held_smaller")
def body(name):
    at = source.index(name)
    return source[at:source.index("\n}\n", at)]


# (sampled textures of zeros held small, zero_size: made anew, not in a heap that holds what was there; at their own size for what
# is written there and for a copy, which names its texels)
make, refresh, held = body("Tex* tex_make("), body("bool tex_refresh("), body("bool held_for(")
for ok, why in (("!whole && memory_limit_mb()" in make, "a texture of zeros is held small with no console limit, or for a copy"),
                ("!x->zeros && tex_heaps_on()" in make, "a texture of zeros is placed where another one's texels are"),
                (make.index("zeros_at = memory_generation()") < make.index("storage_all_zero("), "what is written as it is looked at is missed"),
                (0 < refresh.find("!tex_whole(x)) return false") < refresh.index("upload_texels("), "an upload into the small one"),
                ("tex_make(t, h.f, slot, true)" in held and "(x->zeros || x->skip) && !tex_whole(x)" in held, "a copy into the small one")):
    if not ok:
        raise SystemExit("FAIL: " + why)
print("PASS: copies stay inside a render target held smaller, and the colour ones are held whole; a texture of zeros is held small")
