"""The sticks' dead zone is the player's: the Insert menu's "Stick dead zone" row (stick_dead_zone in
longshot_options.ini), issue 752.

SDL and XInput share a circular dead zone so diagonal stick inputs retain their direction (#1480).
The filter is compiled alone (gcc); the row is system/controls' declaration, its line read by the game
(longshot-game options_store.rs, whose tests hold a choice to its range).

python -I -B tests/test_stick_dead_zone.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
from area_settings import setting, abi_field   # noqa: E402

# (env_on, the switches' rule, before the code cut out of the sources: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(Path(__file__).resolve().parents[1] / "gpu" / "vk" / "compat" / "longshot_env.h")

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
THRESHOLDS = [7849, 1638, 3277, 4915, 6553, 9830]   # (Default, then 5% ... 30% of 32767)


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def run(compiler, src, name, tmp, flags):
    path = Path(tmp) / name
    path.write_text(src, encoding="utf-8")
    exe = Path(tmp) / (name + ".exe")
    subprocess.run([compiler, *flags, "-Wall", "-Werror", "-o", str(exe), str(path)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stdout.write(r.stdout)
    check(r.returncode == 0, name + ": " + r.stderr.strip())


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    hid = (ROOT / "host" / "nn_hid.c").read_text(encoding="utf-8")
    sdl = (ROOT / "host" / "pad_sdl.c").read_text(encoding="utf-8")
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    settings = (ROOT / "docs" / "user" / "graphics-and-controls.md").read_text(encoding="utf-8")

    pads = block(hid, "static int xinput_poll(")   # (XInput's pads, read off the game's thread)
    check("HOS_SETTING(stick_dead_zone, 0)" in pads and "hos_filter_stick(thumb[0], thumb[1], zone, v)" in pads and
          "hos_filter_stick(thumb[2], thumb[3], zone, v + 2)" in pads,
          "XInput must filter both sticks with the menu's dead zone")
    poll = block(sdl, "static void pads_poll")
    check("HOS_SETTING(stick_dead_zone, 0)" in poll and
          "hos_filter_stick(hos_sdl_pad_axis(gc, AX_LX), hos_sdl_pad_axis(gc, AX_LY), z, v)" in poll and
          "hos_filter_stick(hos_sdl_pad_axis(gc, AX_RX), hos_sdl_pad_axis(gc, AX_RY), z, v + 2)" in poll,
          "SDL must filter both sticks with the menu's dead zone")
    check("t.option = " not in replay, "vk_replay.cpp: the renderer still answers settings by number (t.option, #2434 f)")
    # (#2434: the game owns the setting; system/controls declares it, the host reads the game's snapshot)
    decl = setting("stick_dead_zone")
    check(decl is not None and decl.get("type") == "choice" and decl.get("store") == "options",
          "system/controls (game/mods/controls/mod.toml) declares no stick_dead_zone choice kept in the options file")
    check(not decl.get("default"), "the option's default is not 0 (Default)")
    check(decl.get("options") == ["Default (24%)", "5%", "10%", "15%", "20%", "30%"] and decl.get("default", 0) == 0,
          "stick_dead_zone's choices are not Default (24%) ... 30%, Default first")
    check(decl.get("presetExempt") is True, "stick_dead_zone is not presetExempt: it would set the quality preset to Custom")
    check("host" in decl.get("abi", []) and abi_field("stick_dead_zone"),
          "the host cannot read stick_dead_zone from the game's snapshot (abi host, game/settings_abi.h)")
    check("| | Stick dead zone | Default (24%), 5%, 10%, 15%, 20%, 30% | Default (24%) |" in settings,
          "docs/user/graphics-and-controls.md's settings table has no Stick dead zone row")

    c = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
''' + block(hid, "void hos_filter_stick(") + r'''
static void expect(int16_t x, int16_t y, int zone, int32_t want_x, int32_t want_y) {
    int32_t stick[2];
    hos_filter_stick(x, y, zone, stick);
    if (stick[0] != want_x || stick[1] != want_y) {
        fprintf(stderr, "zone %d: (%d, %d) became (%ld, %ld), wanted (%ld, %ld)\n",
                zone, x, y, (long)stick[0], (long)stick[1], (long)want_x, (long)want_y);
        exit(1);
    }
}

int main(void) {
    static const int32_t t[6] = {''' + ", ".join(map(str, THRESHOLDS)) + r'''};
    for (int z = 0; z < 6; z++) {
        /* On an axis, every input has the same threshold and output as before. */
        for (int32_t i = -32768; i <= 32767; i++) {
            const int32_t a = i < -32767 ? -32767 : i;
            const int32_t want = (a > t[z] || a < -t[z]) ? a : 0;
            expect((int16_t)i, 0, z, want, 0);
            expect(0, (int16_t)i, z, 0, want);
        }
        const int16_t inside = t[z] / 2, diagonal = 3 * t[z] / 4;
        expect(inside, -inside, z, 0, 0);
        expect(diagonal, diagonal, z, diagonal, diagonal);
        expect(-diagonal, diagonal, z, -diagonal, diagonal);
        expect(diagonal, -diagonal, z, diagonal, -diagonal);
        expect(-diagonal, -diagonal, z, -diagonal, -diagonal);
        expect(-32768, -32768, z, -32767, -32767);
        expect(23170, -23170, z, 23170, -23170);   /* (full tilt on a diagonal keeps its whole magnitude) */
        expect(-32767, 32767, z, -32767, 32767);
    }
    expect(12000, 4000, 0, 12000, 4000);   /* (the smaller component used to be zeroed) */
    expect(2949, 3932, 3, 0, 0);           /* (3-4-5 triangle exactly on the radius 4915) */
    expect(2949, 3933, 3, 2949, 3933);
    const int bad[] = {-1, 6, 99, -2147483647 - 1};
    for (int k = 0; k < 4; k++) {
        expect(7849, 0, bad[k], 0, 0);
        expect(7849, 1, bad[k], 7849, 1);
    }
    puts("stick: circular cutoff preserves direction and keeps all six thresholds");
    return 0;
}
'''

    # (the options file's line, read and held to 0..5 by the game: options_store.rs's
    # values_are_read_by_their_codecs_and_held_to_their_ranges, for every choice by its declaration)
    with tempfile.TemporaryDirectory(prefix="stick-dead-zone-") as tmp:
        run(a.cc, c, "stick.c", tmp, ["-std=c11", "-include", ENV_ON_H, "-O1"])
    print("ok")


if __name__ == "__main__":
    main()
