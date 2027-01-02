"""Direct3D 12: the Sharpness row sharpens a frame's picture once. XeSS and FSR 3.1 draw the gameplay upscale once a frame, and a later
pass of the game's network into the same picture leaves it as it is; each such pass sharpened it again. Compiles the two functions
cut from gpu/d3d12/d3d_temporal.cpp and d3d_upscale.cpp, with stand-ins for the GPU; no GPU, driver or game file:

python -I -B tests/test_d3d12_sharpen_once.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between, block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

PROGRAM = r"""
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
enum { NVN_FORMAT_R11G11B10F = 1, NVN_FORMAT_OTHER = 2 };
struct nvn_tex { struct { uint32_t width, height; int format; } d; uint64_t gpu; };
struct nvn_view {};
struct LsSettings { int sharpness; } row{50};
const LsSettings* settings_now() { return &row; }
template <class... A> void logf(const char*, A...) {}
// ---- the upscaler
struct Chain {
    uint32_t out_w = 0, out_h = 0;
    int64_t last_frame = 0;
    uint64_t last_out = 0;
    bool kept = false;
    int failed = 0;
} chain;
Chain& st() { return chain; }
std::atomic<bool> temporal_on{true};
std::atomic<int> engine{2};
int64_t present = 1;
int64_t presents_now() { return present; }
bool has_failed(const Chain& s, int) { return s.failed != 0; }
void release_retired(Chain&) {}
void tidy(bool) {}
int drawn = 0, sharpened = 0;
bool refused = false;   // (it cannot draw this frame: the stand-in does)
@KEPT@
@UPSCALE@
    if (refused) return false;
    s.last_frame = now, s.last_out = out.gpu, drawn++;
    return true;
}
// ---- the row
struct Copy { bool res = true; };
Copy& copy_of() { static Copy c; return c; }
void copy_drop(Copy& c) { c.res = false; }
const char* sharpen(const nvn_tex&, const nvn_view*, int) { return sharpened++, nullptr; }
@SHARPEN@
// a pass of the gameplay network, as d3d_draw.cpp's upscale_stub takes it
void pass(uint64_t into) {
    const nvn_tex in{{640, 360, NVN_FORMAT_OTHER}, 1}, out{{1280, 720, NVN_FORMAT_R11G11B10F}, into};
    if (temporal_on) (void)temporal_upscale(7, in, nullptr, out, nullptr);   // (else the stand-in, which draws it whole)
    sharpen_upscale(out, nullptr);
}
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s (%d drawn, %d sharpened)\n", __LINE__, #c, drawn, sharpened), 1; } while (0)
int main() {
    pass(16);
    NEED(drawn == 1 && sharpened == 1);
    pass(16), pass(16);
    NEED(drawn == 1 && sharpened == 1);   // (the picture it kept is sharpened already)
    present++, pass(16);
    NEED(drawn == 2 && sharpened == 2);   // (the next frame's)
    pass(32);
    NEED(drawn == 3 && sharpened == 3);   // (another picture in that frame)
    pass(32);
    NEED(drawn == 3 && sharpened == 3);
    // the stand-in draws the picture again at each pass, so each is sharpened: a frame refused, one failed for good, the row off
    present++, refused = true, pass(32), pass(32);
    NEED(drawn == 3 && sharpened == 5);
    refused = false, pass(32), pass(32);
    NEED(drawn == 4 && sharpened == 6);
    chain.failed = 1, pass(32);
    NEED(sharpened == 7);
    chain.failed = 0, pass(32);
    NEED(sharpened == 7);
    temporal_on = false, pass(32);
    NEED(sharpened == 8);
    return 0;
}
"""
temporal = (ROOT / "gpu/d3d12/d3d_temporal.cpp").read_text(encoding="utf-8")
upscale = (ROOT / "gpu/d3d12/d3d_upscale.cpp").read_text(encoding="utf-8")
PROGRAM = PROGRAM.replace("@KEPT@", block(temporal, "bool temporal_kept()") if "bool temporal_kept()" in temporal else "")
# (up to where it draws: what follows needs the GPU)
PROGRAM = PROGRAM.replace("@UPSCALE@", between(temporal, "bool temporal_upscale(", "    // (each frame's own camera,"))
PROGRAM = PROGRAM.replace("@SHARPEN@", block(upscale, "void sharpen_upscale("))

with tempfile.TemporaryDirectory(prefix="longshot-sharpen-once-") as tmp:
    src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
    src.write_text(PROGRAM)
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-w", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    if r.returncode:
        raise SystemExit(r.stdout + r.stderr or f"exit code {r.returncode}")
print("PASS: the Sharpness row sharpens each picture once on Direct3D 12")
