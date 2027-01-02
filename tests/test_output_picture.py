#!/usr/bin/env python3
"""The picture the renderer is told before (or without) the widescreen picture: host/hos_wide_size.h hos_wide_shown, which
host/rx_backend.c host_output_picture takes for a chosen size and for the game's own, so --prepare-shaders prepares the size
the game then plays at on a screen that is not 16:9."""
import os
import shutil, subprocess, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
C = r"""
#include <assert.h>
#include "hos_wide_size.h"
static void is(unsigned ow, unsigned oh, int follow, int sw, int sh, unsigned w, unsigned h) {
    unsigned a = 0, b = 0;
    hos_wide_shown(ow, oh, follow, sw, sh, 5120.0 * 2160.0, &a, &b);
    assert(a == w && b == h);
}
int main(void) {
    is(2560, 1440, 1, 3440, 1440, 3440, 1440);   /* a chosen 16:9 size on a 21:9 screen */
    is(2560, 1440, 0, 3440, 1440, 2560, 1440);   /* the Aspect ratio says 16:9 */
    is(2560, 1440, 1, 1920, 1080, 2560, 1440);
    is(2560, 1440, 1, 1920, 1200, 2304, 1440);   /* 16:10 */
    is(2560, 1440, 1, 0, 0, 2560, 1440);         /* the screen not known */
    is(2560, 1080, 0, 1920, 1080, 2560, 1080);   /* a shape of its own */
    return 0;
}
"""
cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
if not cc:
    print("SKIP: no C compiler")
    raise SystemExit(0)
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d, "t.c"), Path(d, "t")
    src.write_text(C)
    subprocess.run([cc, "-I", str(ROOT / "host"), str(src), "-o", str(exe), *([] if os.name == "nt" else ["-lm"])], check=True)
    subprocess.run([str(exe)], check=True)
rx = (ROOT / "host" / "rx_backend.c").read_text()
body = rx.split("static void host_output_picture(", 1)[1].split("static void host_wide_sides(", 1)[0]
assert "hos_wide_shown(" in body and "handheld_profile" in body
print("ok")
