"""Direct3D 12: which upscales AMD FSR 1's edge-following pass takes (gpu/d3d12/d3d_upscale.h), its constants against AMD's own
(third_party/fidelityfx-sdk ffxFsrPopulateEasuConstants), and the size the sun's shadow maps are held at (d3d_scaled_copy.h held_most:
RX_D3D12_MAX_MAP_DIM). No GPU, driver or game file:

python -I -B tests/test_d3d12_upscale.py [--cxx g++]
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
#include "gpu/d3d12/d3d_scaled_copy.h"
#include "gpu/d3d12/d3d_upscale.h"
#include <cmath>
#include <cstdio>
#include <cstring>
// (what AMD's function needs of its core header)
#define FFX_STATIC static
#define FFX_PARAMETER_INOUT
#define FFX_PARAMETER_IN
#define FfxFloat32 float
typedef unsigned FfxUInt32x4[4];
static unsigned ffxAsUInt32(float f) { unsigned u; std::memcpy(&u, &f, 4); return u; }
static float ffxReciprocal(float f) { return 1.0f / f; }
#define FFX_BROADCAST_FLOAT32(x) float(x)
@AMD@
using namespace d3d;
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
int main() {
    // the fixed shares it draws, at each output the launcher offers: 50, 58 and 67 %, not 33 % and not 75 % or more
    const unsigned outs[][2] = {{1280, 720}, {1536, 864}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
    for (const auto& o : outs) {
        for (const int twelfths : {6, 7, 8}) NEED(easu_takes((o[0] * twelfths + 11) / 12, (o[1] * twelfths + 11) / 12, o[0], o[1]));
        for (const int twelfths : {4, 9, 10, 12}) NEED(!easu_takes(o[0] * twelfths / 12, o[1] * twelfths / 12, o[0], o[1]));
        const unsigned w = o[0] * 2 / 3, h = o[1] * 2 / 3;
        const EasuPush mine = easu_push(w, h, o[0], o[1]);
        FfxUInt32x4 con[4];
        ffxFsrPopulateEasuConstants(con[0], con[1], con[2], con[3], (float)w, (float)h, (float)w, (float)h, (float)o[0], (float)o[1]);
        float theirs[16];
        std::memcpy(theirs, con, sizeof theirs);
        for (int k = 0; k < 14; k++) NEED(std::fabs(theirs[k] - mine.con[k]) < 1e-6f);   // (the last two are not read)
        NEED(mine.size[0] == (int)o[0] && mine.size[1] == (int)o[1]);
    }
    NEED(!easu_takes(0, 0, 1280, 720));
    // the sun's maps keep up to the maps' size; everything else, and all without a size at all, as before
    NEED(held_most(1024, 2048, 4096, 4096) == 2048 && held_most(1024, 2048, 12288, 12288) == 2048);
    NEED(held_most(1024, 2048, 1917, 1917) == 1024 && held_most(1024, 2048, 4096, 1024) == 1024);
    NEED(held_most(1024, 0, 4096, 4096) == 1024 && held_most(0, 2048, 4096, 4096) == 0);
    return 0;
}
"""

fsr1 = (ROOT / "third_party/fidelityfx-sdk/include/FidelityFX/gpu/fsr1/ffx_fsr1.h").read_text(encoding="utf-8")
start = fsr1.index("FFX_STATIC void ffxFsrPopulateEasuConstants(")
PROGRAM = PROGRAM.replace("@AMD@", fsr1[start:fsr1.index("\n}\n", start) + 3])

with tempfile.TemporaryDirectory(prefix="longshot-upscale-") as tmp:
    src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
    src.write_text(PROGRAM)
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-w", "-I", str(ROOT), str(src),
                    "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    if r.returncode:
        raise SystemExit(r.stdout + r.stderr or "failed: %d" % r.returncode)
print("PASS: FSR 1 takes the fixed shares it should with AMD's own constants, and the sun's maps keep their size")
