"""Direct3D 12: the game's clears of its bound targets are cut by the scissor, as its draws are and as the Vulkan back end's clears,
and a clear of some color channels is drawn.

They cleared the whole target whatever the scissor was, and those of some channels were left out. gpu/d3d12/d3d_clear_rect.h is run here: the scissor of a target at the game's size
and of one held smaller (RX_D3D12_MAX_RT_DIM), one partly or wholly outside, one without a size (all of the target); and what a clear does
with it: nothing, a part, or the whole with no rectangle. Then the source: both clears ask, and the clear of a part of a depth is not
kept as the depth the target was cleared to. A masked clear whose pipeline
has no memory left for the driver's compiler is left out, and asked for again by the next one. No GPU, driver or game file;
xbox/app/test/test_renderer.cpp looks at the pixels.

python -I -B tests/test_d3d12_clear_rect.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

replay = (ROOT / "gpu/d3d12/d3d_replay.cpp").read_text(encoding="utf-8")
CUT = (block(replay, "ClearPart clear_cut(const Queue& q, const Attachment& a, D3D12_RECT& r) {") + "\n" +
       block(replay, "void clear_color(Queue& q, const nvn_p_clear_color& c) {") + "\n" +
       block(replay, "void clear_ds(Queue& q, const nvn_p_clear_ds& c) {"))

# (the pipeline of a masked clear: the memory is asked for before the clear is noted as tried)
masked = block((ROOT / "gpu/d3d12/d3d_draw.cpp").read_text(encoding="utf-8"),
               "bool clear_color_masked(const Attachment& a, int mask, const float rgba[4], const D3D12_RECT& r) {")
asked, noted, made = (masked.find(s) for s in ("!memory_there(pipeline_bytes(", "made.try_emplace(", "CreateGraphicsPipelineState("))
if not 0 < asked < noted < made:
    raise SystemExit("FAILED: clear_color_masked makes its pipeline without asking for the memory first, or remembers that there was none")

PROGRAM = r"""
#include "d3d_clear_rect.h"
#include <cstdio>
#include <cstdlib>
#include <string>
using namespace d3d;
#define NEED(c) do { if (!(c)) printf("FAIL line %d: %s\n", __LINE__, #c), std::exit(1); } while (0)
struct D3D12_RECT { long left, top, right, bottom; };
bool is(const D3D12_RECT& r, long a, long b, long c, long d) { return r.left == a && r.top == b && r.right == c && r.bottom == d; }

// what the cut functions are made of: each call leaves its name in `did`
using LONG = long; using UINT8 = uint8_t;
enum D3D12_CLEAR_FLAGS { D3D12_CLEAR_FLAG_DEPTH = 1, D3D12_CLEAR_FLAG_STENCIL = 2 };
enum { D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_DEPTH_WRITE };
struct nvn_p_clear_color { int32_t index, mask; float rgba[4]; };
struct nvn_p_clear_ds { float depth; int32_t depth_mask, stencil, stencil_mask; };
struct Target { struct { uint32_t width = 64, height = 32; } d; uint32_t phys_w = 0, phys_h = 0; float scale_x = 1, scale_y = 1; bool depth = false, stencil = true, e5 = false; };
struct Attachment { Target* t = nullptr; uint32_t level = 0; int view = 0; };
struct Queue { bool render_enabled = true; Attachment color[8], depth; int unmade[8]{}; struct { int32_t scissor[4]{}; } s; };
std::string did;
D3D12_RECT rect;
struct ID3D12GraphicsCommandList {
    void clear(unsigned n, const D3D12_RECT* r) { NEED((n == 1) == (r != nullptr)); did += n ? " part" : " whole"; if (n) rect = *r; }
    void ClearRenderTargetView(int, const float*, unsigned n, const D3D12_RECT* r) { clear(n, r); }
    void ClearDepthStencilView(int, D3D12_CLEAR_FLAGS, float, UINT8, unsigned n, const D3D12_RECT* r) { clear(n, r); }
} list;
ID3D12GraphicsCommandList* cmd() { return &list; }
bool env_on(const char*) { return std::getenv("ALL") != nullptr; }
void target_level_state(Target*, uint32_t, uint32_t, int) { did += " state"; }
void target_rendered(Target*) { did += " written"; }
void compute_depth_clear(Target*, uint32_t, float) { did += " copy cleared"; }
void compute_depth_written(Target*) { did += " copy old"; }
void light_cleared(int i, const float c[4]) { did += " none there " + std::to_string(i) + (c[0] == 1 ? " ones" : ""); }
void depth_cleared(float) { did += " depth known"; }
bool clear_color_masked(const Attachment&, int mask, const float*, const D3D12_RECT& r) { return did += " mask " + std::to_string(mask), rect = r, true; }
@CUT@

int main(int argc, char**) {
    Target c, z;
    z.depth = true;
    Queue q;
    q.color[2].t = &c, q.depth.t = &z;
    const auto color = [&](int x, int y, int w, int h) { did.clear(), q.s.scissor[0] = x, q.s.scissor[1] = y, q.s.scissor[2] = w, q.s.scissor[3] = h, clear_color(q, {2, 15, {}}); };
    const auto depth = [&](int x, int y, int w, int h) { color(x, y, w, h), did.clear(), clear_ds(q, {1, 1, 0, 0}); };
    if (argc > 1) {   // (RX_D3D12_NO_CLEAR_SCISSOR)
        color(8, 4, 16, 8);
        NEED(did == " state written whole");
        did.clear(), clear_color(q, {2, 7, {}});
        NEED(did.empty());   // (RX_D3D12_NO_MASKED_CLEARS)
        return 0;
    }
    const int32_t part[4] = {10, 20, 30, 40}, none[4] = {10, 20, 0, 40}, out[4] = {-5, -6, 20, 20}, past[4] = {100, 0, 10, 10};
    NEED(is(scissor_rect<D3D12_RECT>(part, 1, 1, 64, 64), 10, 20, 40, 60) && is(scissor_rect<D3D12_RECT>(part, 1, 1, 32, 32), 10, 20, 32, 32));
    NEED(is(scissor_rect<D3D12_RECT>(part, 0.5f, 0.25f, 64, 64), 5, 5, 20, 15) && is(scissor_rect<D3D12_RECT>(none, 1, 1, 64, 64), 0, 0, 64, 64));
    NEED(is(scissor_rect<D3D12_RECT>(out, 1, 1, 64, 64), 0, 0, 15, 14) && clear_part(scissor_rect<D3D12_RECT>(past, 1, 1, 64, 64), 64, 64) == ClearPart::none);

    const int32_t odd[4] = {0, 0, 3, 5};   // (half a texel more counts as one)
    NEED(is(scissor_rect<D3D12_RECT>(odd, 0.5f, 0.5f, 64, 64), 0, 0, 2, 3));

    color(0, 0, 0, 0);
    NEED(did == " state written whole");
    color(0, 0, 64, 32);
    NEED(did == " state written whole");
    color(-4, -4, 400, 400);
    NEED(did == " state written whole");
    color(8, 4, 16, 8);
    NEED(did == " state written part" && is(rect, 8, 4, 24, 12));
    color(64, 0, 8, 8);
    NEED(did.empty());   // (nothing of it: not even marked as written)
    q.color[2].level = 1;
    color(0, 0, 32, 16);
    NEED(did == " state written whole");   // (the level's size)
    q.color[2].level = 0, c.phys_w = 32, c.phys_h = 16, c.scale_x = c.scale_y = 0.5f;
    color(8, 4, 16, 8);
    NEED(did == " state written part" && is(rect, 4, 2, 12, 6));
    depth(0, 0, 64, 32);
    NEED(did == " state written whole copy cleared depth known");
    depth(0, 0, 64, 31);
    NEED(did == " state written part copy old" && is(rect, 0, 0, 64, 31));
    depth(0, 40, 64, 31);
    NEED(did.empty());
    did.clear(), q.s.scissor[1] = 0, clear_ds(q, {1, 0, 0, 255});
    NEED(did == " state written part");   // (the stencil alone: the depth is as it was)
    did.clear(), clear_ds(q, {1, 0, 0, 0});
    NEED(did.empty());
    // some channels: the same rectangle, drawn; none: nothing
    c = {};
    did.clear(), q.s.scissor[0] = 8, q.s.scissor[1] = 4, q.s.scissor[2] = 16, q.s.scissor[3] = 8, clear_color(q, {2, 7, {}});
    NEED(did == " mask 7" && is(rect, 8, 4, 24, 12));
    did.clear(), q.s.scissor[2] = 0, clear_color(q, {2, 8, {}});
    NEED(did == " mask 8" && is(rect, 0, 0, 64, 32));
    did.clear(), clear_color(q, {2, 0, {}});
    NEED(did.empty());
    // a target there was no room for: its clear of all channels is kept (d3d_light_whole.h)
    q.unmade[3] = 7;
    did.clear(), clear_color(q, {3, 15, {1, 1, 1, 1}});
    NEED(did == " none there 7 ones");
    did.clear(), clear_color(q, {3, 7, {1, 1, 1, 1}});
    NEED(did.empty());
    q.render_enabled = false, color(0, 0, 0, 0);
    NEED(did.empty());
    puts("ok: the scissor cuts the game's clears, and a part of a depth is not taken for all of it");
}
""".replace("@CUT@", CUT)
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t"
    src.write_text(PROGRAM, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-I", str(ROOT / "gpu" / "d3d12"), str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print((r.stdout + r.stderr).strip())
    if not r.returncode:
        r = subprocess.run([str(exe), "off"], capture_output=True, text=True, timeout=60, env={"ALL": "1"})
        print((r.stdout + r.stderr).strip(), end="")
    raise SystemExit(r.returncode)
