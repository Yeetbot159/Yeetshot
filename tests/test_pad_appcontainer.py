"""Windows AppContainer pads use the builder instead of local device initialization.

Compile the real pads_start with stand-ins: Windows uses the builder when available,
while other Windows processes and non-Windows initialize SDL as before.
This checks startup policy, not hardware access, button mapping, motion or rumble.
Run: python -I tests/test_pad_appcontainer.py [--cc clang]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "{cc}"]
FIXTURE = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if TEST_WINDOWS
#ifndef _WIN32
#define _WIN32
#endif
#else
#undef _WIN32
#endif
#define HOS_SDL_GAMEPAD 0x2000
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL: %s\n", #x); exit(1); } } while (0)
int confined, remote, initialized, wgi, calls, init_ok = 1;
int hos_sandbox_confined(void) { return confined; }
int game_builder_pads_remote(void) { return remote; }
void hos_sdl_hint(const char *key, const char *value) {
    if (!strcmp(key, "SDL_JOYSTICK_WGI")) {
        CHECK(!initialized);
        CHECK(!strcmp(value, "1"));
        wgi = 1; calls++;
    }
}
int hos_sdl_init(unsigned flags) {
    CHECK(flags == HOS_SDL_GAMEPAD);
    CHECK(!remote && !wgi);   /* (both systems: the pads are the builder's whenever it serves the slot, game_builder_pads_remote) */
    initialized = 1;
    return init_ok;
}
int env_on(const char *key) { (void)key; return 0; }
int hos_sdl_knows_steam_pads(void) { return 0; }
int steam_pads_without_valve(const char *in, char *out, size_t cap) {
    (void)in; (void)out; (void)cap; return 0;
}
int hos_sdl_hint_override(const char *key, const char *value) { (void)key; (void)value; return 0; }
const char *hos_sdl_error(void) { return "fixture error"; }
void hos_log(const char *fmt, ...) { (void)fmt; }
PAD_START
int main(void) {
    /* (the builder's pads hinge on its slot, confined or not: an unconfined game with the slot opens no controller either) */
    for (confined = 0; confined <= 1; confined++) {
      for (remote = 0; remote <= 1; remote++) {
        for (init_ok = 0; init_ok <= 1; init_ok++) {
            initialized = wgi = calls = 0;
            CHECK(pads_start() == (remote ? 1 : init_ok));
            CHECK(initialized == !remote);
            CHECK(!calls);
        }
      }
    }
    puts("ok: controller backend policy and initialization order");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC") or shutil.which("clang") or "cc")
    args = parser.parse_args()
    source = (ROOT / "host/pad_sdl.c").read_text(encoding="utf-8")
    fixture = FIXTURE.replace("PAD_START", block(source, "static int pads_start(void)"))
    # (the Switch 2 Pro over USB is the builder's: build_core::switch2. The game has no driver of its own)
    assert "hos_switch2" not in source and "switch2_start" not in source, "host/pad_sdl.c starts no Switch 2 driver"
    with tempfile.TemporaryDirectory(prefix="pad-appcontainer-") as tmp:
        c = Path(tmp) / "test.c"
        c.write_text(fixture, encoding="utf-8")
        for windows in (True, False):
            exe = Path(tmp) / ("windows.exe" if windows else "non-windows.exe")
            subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-DTEST_WINDOWS=" + str(int(windows)), str(c), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
