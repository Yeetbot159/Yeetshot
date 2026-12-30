"""Direct3D 12: while the replay waits for one pipeline, those the frame asks for after it are started beside it.

Kokiri Forest's first frame waited 84 s for 338 pipelines, each asked for only once the one before it was made, with two of the
console's three workers idle (https://github.com/yeetbot159/yeetshot/issues/36). translate_ahead reads the op stream on, and asks for the
later draws' pipelines with the formats their targets will have. They are found again only by the same key, so the formats read ahead
(target_formats_ahead, run here as it is) must be the ones draw_targets gives the draw: gaps, a view at two slots, another format, samples.

    python -I -B tests/test_d3d12_pipes_ahead.py [--cxx <compiler>]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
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


draw = (D3D / "d3d_draw.cpp").read_text(encoding="utf-8")
replay = (D3D / "d3d_replay.cpp").read_text(encoding="utf-8")
wait = block(draw, "bool pipe_wait(Pipe& pe)")
need("if (pipes_ahead()) translate_ahead();" in wait and wait.index("translate_ahead()") < wait.index("job_wait_most("),
     "the replay waits for a pipeline before the later ones are started")
need('env_int("RX_D3D12_PIPES_AHEAD", 0)' in block(replay, "bool pipes_ahead()"), "on where nothing asked for it")
need('{"RX_D3D12_PIPES_AHEAD", "1"}' in (ROOT / "xbox/app/modules.h").read_text(encoding="utf-8"), "the console does not start them")
look = block(replay, "void translate_ahead()")
need("a.missed = true" in look and "a.missed && t0 - a.looked >= kAgainNs" in look,
     "a draw whose program was being translated as it was read is not looked at again")
ahead = block(draw, "const void* op_ahead(const State& s, const AheadOp& op, const TargetFormats& tg, int64_t* pipes)")
one = block(draw, "static bool draw_one(const State& s, const Attachment color[8], const Attachment& depth, const DrawArgs& a)")
fixed = "fixed_state(s, drawn_as, strip_index(%s, drawn_as), tg.rtv, tg.dsv, tg.samples, &fx);"
need(fixed % "op.draw" in ahead and fixed % "a" in one, "a draw's fixed state is not asked for the same way ahead")
need("graphics_pipeline(*p, fx, il, tg.rtv, tg.nrt, tg.dsv, tg.samples)" in ahead and
     "graphics_pipeline(*p, fx, il, tg.rtv, tg.nrt, tg.dsv, tg.samples)" in one, "a draw's pipeline is not asked for the same way ahead")
need("pipe_wait(" not in ahead and "job_wait" not in ahead, "reading ahead waits")

TEST = r'''
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); return 1; } } while (0)
using UINT = unsigned;
enum DXGI_FORMAT { DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R8G8B8A8_UNORM, F16, FUINT, D32 };
struct nvn_texdesc { int format, samples; };
struct nvn_tex { nvn_texdesc d; };
struct nvn_view { int set_format, format; };
struct nvn_p_set_rt { int32_t n; const nvn_tex* color[8]; nvn_view cview[8]; uint8_t has_cview[8]; const nvn_tex* depth; nvn_view dview; uint8_t has_dview; };
DXGI_FORMAT of(const nvn_tex* t, const nvn_view* v, bool depth) {
    if (!t) return DXGI_FORMAT_UNKNOWN;
    const int f = v && v->set_format ? v->format : t->d.format;
    return (f == D32) == depth ? (DXGI_FORMAT)f : DXGI_FORMAT_UNKNOWN;
}
DXGI_FORMAT colour_format(const nvn_tex* t, const nvn_view* v) { return of(t, v, false); }
DXGI_FORMAT depth_format(const nvn_tex* t, const nvn_view* v) { return of(t, v, true); }
uint8_t color_type(DXGI_FORMAT f) { return f == FUINT ? 3 : 1; }
@STRUCT@;
@AHEAD@
struct DrawArgs { int prim = 0; bool indexed = false; int itype = 0; };
enum { NVN_DRAW_PRIMITIVE_QUAD_STRIP = 9 };
@CONVERTED@
@STRIP@
int main() {
    const nvn_tex a{{F16, 0}}, b{{FUINT, 4}}, d{{D32, 4}}, e{{D32, 0}};
    TargetFormats t;
    nvn_p_set_rt rt{};
    rt.n = 4, rt.color[0] = &a, rt.color[2] = &b, rt.color[3] = &a, rt.color[5] = &a;   // (1: a gap; 3: the view of 0 again; 5: past n)
    target_formats_ahead(rt, &t);
    NEED(t.nrt == 3 && t.rtv[0] == F16 && t.rtv[1] == DXGI_FORMAT_R8G8B8A8_UNORM && t.rtv[2] == FUINT && t.rtv[3] == DXGI_FORMAT_UNKNOWN);
    NEED(t.types[0] == 1 && !t.types[1] && t.types[2] == 3 && !t.types[3] && t.samples == 4 && t.dsv == DXGI_FORMAT_UNKNOWN);
    rt.has_cview[3] = 1, rt.cview[3] = {1, DXGI_FORMAT_R8G8B8A8_UNORM};   // (another view of it)
    rt.depth = &e;
    target_formats_ahead(rt, &t);
    NEED(t.nrt == 4 && t.rtv[3] == DXGI_FORMAT_R8G8B8A8_UNORM && t.dsv == D32 && t.samples == 1);
    rt = {}, rt.depth = &d;
    target_formats_ahead(rt, &t);
    NEED(!t.nrt && t.rtv[0] == DXGI_FORMAT_UNKNOWN && !t.types[0] && t.dsv == D32 && t.samples == 4);
    rt.color[0] = &d, rt.n = 1, rt.depth = &a;   // (each in the other's place: neither)
    target_formats_ahead(rt, &t);
    NEED(!t.nrt && t.dsv == DXGI_FORMAT_UNKNOWN && t.samples == 1);
    NEED(strip_index({5, false, 0}, 5) == -1 && strip_index({5, true, 0}, 5) == 1 && strip_index({5, true, 1}, 5) == 1);
    NEED(strip_index({5, true, 2}, 5) == 2 && strip_index({7, false, 0}, 4) == 2 && strip_index({9, false, 0}, 5) == -1);
    puts("ok");
}
'''
head = (D3D / "d3d_draw.h").read_text(encoding="utf-8")
code = (TEST.replace("@STRUCT@", block(head, "struct TargetFormats"))
        .replace("@AHEAD@", block(draw, "void target_formats_ahead(const nvn_p_set_rt& rt, TargetFormats* out)"))
        .replace("@CONVERTED@", re.search(r"bool prim_converted\(.*\n", draw)[0])
        .replace("@STRIP@", block(draw, "int strip_index(const DrawArgs& a, int drawn_as)")))
with tempfile.TemporaryDirectory() as t:
    src, exe = Path(t) / "t.cpp", Path(t) / "t.exe"
    src.write_text(code, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0 and "ok" in r.stdout, r.stdout + r.stderr)
print("ok: the later pipelines are asked for as their draws will ask, and started before the wait")
