"""Direct3D 12: the menu's Render resolution and Upscaler rows reach the game, as on Vulkan. The host takes the 3D's scale from the
renderer's status (host/nn_vi.c realtime_step: LsRendererStatus.dynres, dynres_scale); left at 0 there, the game drew its 3D at the
output's full size whatever the row or the console's mode said. And Game's own is not Off: Off alone is the plain stretch without
edge smoothing. Compiles gpu/d3d12/d3d_settings.h's rules and d3d_settings.cpp; no GPU, driver or game file:

python -I -B tests/test_d3d12_render_resolution.py [--cxx g++]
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

PROGRAM = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "game/settings_abi.h"
#include "game/settings_caps.h"
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
/* PRODUCTION */
using namespace d3d;
static bool full = false;
namespace d3d {
bool temporal_full_scale() { return full; }
static int stands_for = -1, stands_at = 0;
bool drs_allowed() { return true; }
int drs_resolution(int upscaler) { return upscaler == stands_for ? stands_at : 0; }
void logf(const char*, ...) {}
}
static const MkwVkHost the_host{[](uint32_t* w, uint32_t* h) { *w = 1280, *h = 720; }};
const MkwVkHost* mkwvk::host = &the_host;
int main() {
    LsRendererStatus st{};
    settings_status(&st);
    NEED(st.dynres == 1);   // (no snapshot yet: the game's own, as the host has it with no status)
    NEED(!options_upscaler_off() && !game_aa_off());
    static LsSettings a{}, b{};
    a.size = b.size = sizeof(LsSettings), a.layout = b.layout = LS_SETTINGS_LAYOUT;
    LsSettings wrong = a;
    wrong.layout++;
    NEED(!settings_taken(nullptr) && !settings_taken(&wrong) && !settings_now());
    const auto scale = [&](int upscaler, int resolution) {
        b = a, b.dlss = upscaler, b.resolution = resolution;
        if (!settings_taken(&b)) return -1;
        st = {};
        settings_status(&st);
        return st.dynres ? -2 : st.dynres_scale;
    };
    NEED(scale(0, 4) == 5000);    // (50 %: the console's Series S mode)
    NEED(st.render_size[4][0] == 640 && st.render_size[4][1] == 360 && st.render_size[1][0] == 1280 && !st.render_size[0][0]);
    NEED(scale(0, 2) == 7500);    // (75 %: its Series X mode)
    NEED(scale(0, 1) == 10000 && scale(0, 3) == 6667);
    NEED(scale(0, 6) == 5000);    // (33 %: the least of Game's own, as on Vulkan)
    NEED(scale(6, 6) == 3333 && scale(10, 6) == 3333);   // (Off and MAKO Scaler have 33 %)
    NEED(!options_fsr3());
    NEED(scale(3, 6) == 3333 && options_fsr3() && scale(3, 3) == 6667);   // (AMD FSR 3.1's own steps, which it draws here)
    NEED(scale(2, 4) == 5000);    // (a saved DLAA, which is not here: the game's own draws, at the row's share)
    NEED(scale(0, 0) == 10000 && scale(0, 99) == 10000);   // (Auto: whole, as it was)
    stands_for = 0, stands_at = 4;   // (dynamic resolution: where it stands for this upscaler, and no say over a fixed share)
    NEED(scale(0, 0) == 5000 && scale(1, 0) == 5000 && scale(3, 0) == 10000 && scale(0, 2) == 7500);
    stands_for = 3, stands_at = 7;
    NEED(scale(3, 0) == 4167 && scale(0, 0) == 10000);   // (42 %, which is no step of the row's own: 5 twelfths)
    full = true;
    NEED(scale(3, 0) == 10000);
    NEED(scale(0, 4) == 10000);   // (XeSS's Native AA)
    full = false;
    NEED(scale(6, 4) == 5000 && options_upscaler_off());
    NEED(scale(0, 4) == 5000 && !options_upscaler_off());
    b.game_aa = 1;
    NEED(game_aa_off());
    puts("PASS: Render resolution and Upscaler on Direct3D 12");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    d3d = ROOT / "gpu" / "d3d12"
    status = block((d3d / "d3d_api.cpp").read_text(encoding="utf-8"), "int api_renderer_status(LsRendererStatus* out) {")
    if "settings_status(out);" not in status:
        raise SystemExit("RED: the status leaves dynres_scale at 0: the 3D is drawn at full size whatever Render resolution says")
    if "options_upscaler_off" in (d3d / "d3d_menu_stubs.cpp").read_text(encoding="utf-8"):
        raise SystemExit("RED: the Upscaler row reads as Off whatever it says: no edge smoothing")
    source = (d3d / "d3d_settings.cpp").read_text(encoding="utf-8")
    source = re.sub(r'#include "d3d_(?:internal|temporal)\.h"', "", source)   # (Direct3D's headers: the stand-ins above)
    declared = ("struct MkwVkHost { void (*output_picture)(uint32_t* width, uint32_t* height); };\n"
                "namespace d3d { bool temporal_full_scale(); void logf(const char*, ...); }\n")
    with tempfile.TemporaryDirectory(prefix="longshot-d3d12-res-") as tmp:
        src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
        src.write_text(PROGRAM.replace("/* PRODUCTION */", declared + source), encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-I", str(ROOT), "-I", str(d3d),
                        "-I", str(ROOT / "gpu" / "vk"), str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=60)


if __name__ == "__main__":
    main()
