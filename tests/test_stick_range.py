"""The sticks' range is the player's: the Insert menu's "Stick range" row (stick_range in longshot_options.ini), issue 88.

A pad's driver need not report the whole way on an ordinary full push (SDL's Switch driver maps the largest value an
axis has reported to 32767), and the game needs the whole way for some moves: Link rolls only from a full tilt. The row
says at what share of a pad's own range a stick counts as fully tilted. SDL and XInput share the scaling, which keeps a
stick's direction. The scaling is checked alone (gcc); the row is system/controls' declaration, which the host reads
from the game's snapshot (#2434).

python -I -B tests/test_stick_range.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
from area_settings import setting, abi_field   # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    hid = (ROOT / "host" / "nn_hid.c").read_text(encoding="utf-8")
    sdl = (ROOT / "host" / "pad_sdl.c").read_text(encoding="utf-8")
    settings = (ROOT / "docs" / "user" / "graphics-and-controls.md").read_text(encoding="utf-8")

    # (once a pad, after its dead zone: the scaling twice would make 90% act as 81%; XInput's pads are read on their own
    # thread, by xinput_poll, and pads_read only takes that reading)
    pads = block(hid, "static int xinput_poll(")   # (it returns the count: the keyboard policy's Auto)
    check("hos_stick_range(" not in block(hid, "static void pads_read(") and pads.count("hos_stick_range(") == 1 and
          pads.index("hos_filter_stick(thumb[2], thumb[3], zone, v + 2)") <
          pads.index("hos_stick_range(HOS_SETTING(stick_range, 100), v)"),
          "XInput must scale both sticks once with the menu's range, after the dead zone")
    poll = block(sdl, "static void pads_poll")
    check(poll.count("hos_stick_range(") == 1 and
          poll.rindex("hos_filter_stick(") < poll.index("hos_stick_range(HOS_SETTING(stick_range, 100), v)"),
          "SDL must scale both sticks once with the menu's range, after the dead zone")
    # (#2434: the game owns the setting; system/controls declares it, the host reads the game's snapshot)
    decl = setting("stick_range")
    check(decl is not None and decl.get("type") == "slider" and decl.get("store") == "options",
          "system/controls (game/mods/controls/mod.toml) declares no stick_range slider kept in the options file")
    check((decl.get("min"), decl.get("max"), decl.get("step"), decl.get("default"), decl.get("unit")) ==
          (70, 100, 5, 100, "%"), "the Stick range row is not 70% to 100% in steps of 5, 100% by default")
    check(decl.get("presetExempt") is True,
          "the row is not presetExempt: changing the range would set the quality preset to Custom")
    check("host" in decl.get("abi", []) and abi_field("stick_range"),
          "the host cannot read stick_range from the game's snapshot (abi host, game/settings_abi.h)")
    check("| | Stick range | 70% to 100%, in steps of 5 | 100% |" in settings and "**Stick range:**" in settings,
          "docs/user/graphics-and-controls.md has no Stick range row and note")

    c = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef long LONG;
#define InterlockedExchange(p, v) (*(p) = (v))
static volatile LONG pad_left_raw[2];
''' + block(hid, "void hos_stick_range(") + r'''
static void expect(int percent, int32_t lx, int32_t ly, int32_t rx, int32_t ry, int32_t wlx, int32_t wly, int32_t wrx, int32_t wry) {
    int32_t v[4] = {lx, ly, rx, ry};
    const LONG before[2] = {pad_left_raw[0], pad_left_raw[1]};
    hos_stick_range(percent, v);
    if (v[0] != wlx || v[1] != wly || v[2] != wrx || v[3] != wry) {
        fprintf(stderr, "%d%%: (%ld, %ld, %ld, %ld) became (%ld, %ld, %ld, %ld), wanted (%ld, %ld, %ld, %ld)\n", percent,
                (long)lx, (long)ly, (long)rx, (long)ry, (long)v[0], (long)v[1], (long)v[2], (long)v[3],
                (long)wlx, (long)wly, (long)wrx, (long)wry);
        exit(1);
    }
    /* (the left stick as the pad gave it, for HOS_STICK_LOG: kept when it moved, left as it was by one at rest) */
    const LONG want[2] = {lx || ly ? lx : before[0], lx || ly ? ly : before[1]};
    if (pad_left_raw[0] != want[0] || pad_left_raw[1] != want[1]) {
        fprintf(stderr, "%d%%: the left stick as the pad gave it was not kept\n", percent);
        exit(1);
    }
}

static int64_t iabs64(int64_t v) { return v < 0 ? -v : v; }

int main(void) {
    /* 100%, and anything that is no percent of the row's: the sticks as the pad reports them */
    const int same[] = {100, 101, 69, 0, -5, 1000};
    for (int k = 0; k < 6; k++) {
        expect(same[k], 0, 31000, -32767, 12, 0, 31000, -32767, 12);
        expect(same[k], 23170, -23170, 0, 0, 23170, -23170, 0, 0);
    }
    /* On an axis: the whole way from that share of it on, in proportion below it; each stick by itself */
    expect(90, 0, 29491, 0, 0, 0, 32767, 0, 0);
    expect(90, 0, 31000, 0, 0, 0, 32767, 0, 0);      /* (a Switch Pro Controller's ordinary full push, #88) */
    expect(90, 0, 32767, 0, 0, 0, 32767, 0, 0);
    expect(90, 0, -30400, 0, 0, 0, -32767, 0, 0);
    expect(90, 9000, 0, 0, -18000, 10000, 0, 0, -20000);
    expect(80, 0, 0, 16000, 0, 0, 0, 20000, 0);
    expect(70, -22937, 0, 0, 0, -32767, 0, 0, 0);
    expect(90, 0, 0, 0, 0, 0, 0, 0, 0);
    /* Two pads polled in turn, the second at rest: the log keeps the moving pad's left stick, not 0, 0 */
    expect(90, 1200, 31000, 0, 0, 1268, 32767, 0, 0);
    expect(90, 0, 0, 0, 0, 0, 0, 0, 0);
    if (pad_left_raw[0] != 1200 || pad_left_raw[1] != 31000) {
        fprintf(stderr, "a second pad at rest overwrote the first pad's left stick for the log\n");
        return 1;
    }
    /* A stick past an axis's end comes back along its own direction */
    expect(90, 2000, 31000, 0, 0, 2114, 32767, 0, 0);
    expect(90, -32767, 32767, 0, 0, -32767, 32767, 0, 0);   /* (a square gate's corner stays the corner) */
    expect(90, 23170, -23170, 0, 0, 25744, -25744, 0, 0);   /* (a round gate's diagonal grows as an axis does) */
    /* Everywhere: never less than the pad gave, never past an axis's end, the same angle, the same on every side */
    for (int percent = 70; percent < 100; percent += 5)
        for (int32_t x = -32767; x <= 32767; x += 331)
            for (int32_t y = -32767; y <= 32767; y += 337) {
                int32_t v[4] = {x, y, -y, x}, m[4] = {-x, -y, y, -x};
                hos_stick_range(percent, v);
                hos_stick_range(percent, m);
                for (int k = 0; k < 4; k++) {
                    const int32_t in = k == 0 ? x : k == 1 ? y : k == 2 ? -y : x;
                    if (v[k] > 32767 || v[k] < -32767 || iabs64(v[k]) < iabs64(in) || (int64_t)v[k] * in < 0 || m[k] != -v[k]) {
                        fprintf(stderr, "%d%%: (%ld, %ld) gave %ld on axis %d\n", percent, (long)x, (long)y, (long)v[k], k);
                        exit(1);
                    }
                }
                /* (the angle: the cross product of in and out is no more than the rounding of two integer divisions) */
                if (iabs64((int64_t)x * v[1] - (int64_t)y * v[0]) > 2 * (iabs64(x) + iabs64(y)) + 2 ||
                    v[2] != -v[1] || v[3] != v[0]) {
                    fprintf(stderr, "%d%%: (%ld, %ld) turned to (%ld, %ld)\n", percent, (long)x, (long)y, (long)v[0], (long)v[1]);
                    exit(1);
                }
            }
    puts("stick: the range scales each stick along its direction, to an axis's end and no further; 100% changes nothing");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="stick-range-") as tmp:
        path = Path(tmp) / "range.c"
        path.write_text(c, encoding="utf-8")
        exe = Path(tmp) / "range.exe"
        subprocess.run([a.cc, "-std=c11", "-O1", "-Wall", "-Werror", "-o", str(exe), str(path)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stdout.write(r.stdout)
        check(r.returncode == 0, "range.c: " + r.stderr.strip())
    print("ok")


if __name__ == "__main__":
    main()
