"""The mouse's sensitivity and inversions are the game's settings (system/controls), and - and = change the game's value.

host/nn_hid.c's mouse_sens_keys is compiled as it is, around a stand-in of the game (its mouse_sensitivity and
game_setting_set) and of the keyboard, and run: - and = set mouse_sensitivity to 80% and 125% of what the game holds, in
percent on the setting's steps (10 to 500 in tens, which the stand-in holds as the game does), once a press; HOS_MOUSE_SENS wins over the game and keeps the keys' value in
<user>/mouse_sens.txt instead; a mouse_sens.txt from before moves into the game's setting once, while the setting is
its default, and is renamed mouse_sens.txt.moved. The sources are read for the rest: system/controls' declarations of
the three, and the host reading the game's snapshot where the mouse is used (host/nn_hid.c's stick,
host/mouse_native.c).

python -I -B tests/test_mouse_settings.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block  # noqa: E402
from area_settings import HOS_SETTING_C, setting  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
enum { VK_ADD = 0x6B, VK_SUBTRACT = 0x6D, VK_OEM_PLUS = 0xBB, VK_OEM_MINUS = 0xBD };
static int held[256];
static int key(int vk) { return held[vk & 255]; }
/* the game: its mouse_sensitivity (percent), and each game_setting_set it is handed */
static int sensitivity = 100, sets, set_value = -1;
static char set_key[64];
static void game_setting_set(const char *key, int value) {
    snprintf(set_key, sizeof set_key, "%s", key);
    set_value = value, sets++;
    /* (as the game keeps it: a value off the declaration's range or steps, 10 to 500 in tens, is refused) */
    if (!strcmp(key, "mouse_sensitivity") && value >= 10 && value <= 500 && value % 10 == 0) sensitivity = value;
}
int setting_value(const char *field, int otherwise) { return !strcmp(field, "mouse_sensitivity") ? sensitivity : otherwise; }
HOS_SETTING_H
/* <user>/mouse_sens.txt, as host/hos_atomic_file.h writes it */
static char written[64];
static int writes;
static int hos_atomic_write(const char *path, const void *data, size_t size) {
    (void)path;
    CHECK(size < sizeof written);
    memcpy(written, data, size), written[size] = 0, writes++;
    return 0;
}
static void hos_log(const char *fmt, ...) { (void)fmt; }
const char *hos_user_dir;
CUT
/* a press of vk, let go at the next read */
static void press(int vk) {
    held[vk] = 1, mouse_sens_keys();
    held[vk] = 0, mouse_sens_keys();
}
static void sets_to(int vk, int want) {
    const int before = sets;
    press(vk);
    CHECK(sets == before + 1 && !strcmp(set_key, "mouse_sensitivity") && set_value == want && sensitivity == want);
}
static int exists(const char *folder, const char *name) {
    char path[600];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE *f = fopen(path, "r");
    const int there = f != NULL;
    if (f) fclose(f);
    return there;
}
int main(int argc, char **argv) {
    CHECK(argc >= 2);
    if (!strcmp(argv[1], "keys")) {   /* (no HOS_MOUSE_SENS, no mouse_sens.txt) */
        mouse_sens_keys();
        CHECK(sets == 0 && hos_mouse_sens == 1.0);   /* (read from the game, nothing set) */
        sets_to(VK_OEM_MINUS, 80);
        sets_to(VK_OEM_PLUS, 100);
        sets_to(VK_ADD, 130);        /* (125% of 100, on the setting's step) */
        sets_to(VK_SUBTRACT, 100);   /* (80% of 130, likewise) */
        /* held: one change, not one a read */
        held[VK_OEM_MINUS] = 1;
        for (int i = 0; i < 5; i++) mouse_sens_keys();
        held[VK_OEM_MINUS] = 0;
        mouse_sens_keys();
        CHECK(sets == 5 && sensitivity == 80);
        /* the game's own change (its row) is what the next press starts from, and the ends hold */
        sensitivity = 480;
        sets_to(VK_OEM_PLUS, 500);
        sets_to(VK_OEM_PLUS, 500);
        sensitivity = 10;
        sets_to(VK_OEM_MINUS, 10);
        /* a press not at its end moves at least one step, where 125% or 80% would round back to the same value */
        sets_to(VK_OEM_PLUS, 20);    /* (12.5 rounds to 10) */
        sets_to(VK_OEM_MINUS, 10);   /* (16 rounds to 20) */
        sensitivity = 490;
        sets_to(VK_OEM_PLUS, 500);
        CHECK(writes == 0);   /* (the file is HOS_MOUSE_SENS's alone) */
    } else if (!strcmp(argv[1], "env")) {   /* (HOS_MOUSE_SENS=2 set by the check) */
        hos_mouse_sens = 2;   /* (as mouse_setup reads it) */
        press(VK_OEM_PLUS);
        CHECK(sets == 0 && fabs(hos_mouse_sens - 2.5) < 1e-9 && writes == 1 && !strcmp(written, "2.500\n"));
        press(VK_OEM_MINUS);
        CHECK(sets == 0 && fabs(hos_mouse_sens - 2.0) < 1e-9 && writes == 2 && !strcmp(written, "2.000\n"));
    } else if (!strcmp(argv[1], "moved") || !strcmp(argv[1], "kept")) {   /* (argv[2]: a <user> with a mouse_sens.txt) */
        CHECK(argc == 3);
        const int moved = !strcmp(argv[1], "moved");
        hos_user_dir = argv[2];
        sens_from_file = 1, hos_mouse_sens = 1.37;   /* (as mouse_setup read the file) */
        if (!moved) sensitivity = 120;   /* (the player's own value: not replaced) */
        mouse_sens_keys();
        if (moved) CHECK(sets == 1 && !strcmp(set_key, "mouse_sensitivity") && set_value == 140 && sensitivity == 140);
        else CHECK(sets == 0 && sensitivity == 120 && fabs(hos_mouse_sens - 1.2) < 1e-9);
        CHECK(!exists(argv[2], "mouse_sens.txt") && exists(argv[2], "mouse_sens.txt.moved"));
        mouse_sens_keys();
        CHECK(sets == moved);   /* (once) */
    } else {
        CHECK(!"no such case");
    }
    printf("PASS %s\n", argv[1]);
    return 0;
}
"""


def read(*parts):
    return (ROOT.joinpath(*parts)).read_text(encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    args = parser.parse_args()
    hid, native = read("host", "nn_hid.c"), read("host", "mouse_native.c")
    keys = block(hid, "static void mouse_sens_keys(")
    if "HOS_MOUSE_SENS" not in keys:
        raise SystemExit("HOS_MOUSE_SENS no longer wins over the game's setting")
    if "rx_option_set(" in keys:   # (#2434 f: the renderer took it, and its save no longer handed it to the game)
        raise SystemExit("- and = hand the sensitivity to the renderer, which keeps no setting, not to the game")
    if "HOS_SETTING(invert_mouse_vertical, 0)" not in hid or "HOS_SETTING(invert_mouse_vertical, 0)" not in native:
        raise SystemExit("the menu's inversion is not read by both mouse paths")
    if "HOS_SETTING(invert_mouse_horizontal, 0)" not in hid or "HOS_SETTING(invert_mouse_horizontal, 0)" not in native:
        raise SystemExit("the menu's horizontal inversion is not read by both mouse paths")
    # (the game owns the three: system/controls declares them, for the host, none of them the quality preset's)
    sens = setting("mouse_sensitivity")
    if not sens or (sens.get("type"), sens.get("min"), sens.get("max"), sens.get("step"), sens.get("default")) != \
            ("slider", 10, 500, 10, 100):
        raise SystemExit("system/controls: mouse_sensitivity is not a slider of 10 to 500 in tens, 100 by default "
                         "(host/nn_hid.c mouse_sens_set puts the keys' value on those steps)")
    for key in ("mouse_sensitivity", "invert_mouse_vertical", "invert_mouse_horizontal"):
        decl = setting(key)
        if not decl or decl.get("presetExempt") is not True or "host" not in decl.get("abi", []):
            raise SystemExit("system/controls: %s is not the host's, outside the quality preset" % key)
        if key != "mouse_sensitivity" and (decl.get("type") != "toggle" or decl.get("default", False)):
            raise SystemExit("system/controls: %s is not a toggle, off by default" % key)

    # (mouse_sens_keys and what it calls, from the sensitivity's global to its end, as host/nn_hid.c has them)
    cut = between(hid, "double hos_mouse_sens = 0;", "static void mouse_sens_keys(") + keys
    fixture = FIXTURE.replace("HOS_SETTING_H", HOS_SETTING_C).replace("CUT", cut)
    env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_MOUSE_")}
    with tempfile.TemporaryDirectory(prefix="mouse-settings-") as tmp:
        tmp = Path(tmp)
        (tmp / "t.c").write_text(fixture, encoding="utf-8")
        exe = tmp / "t.exe"
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(tmp / "t.c"),
                        "-o", str(exe), *([] if os.name == "nt" else ["-lm"])], check=True)
        subprocess.run([str(exe), "keys"], env=env, check=True)
        subprocess.run([str(exe), "env"], env=dict(env, HOS_MOUSE_SENS="2"), check=True)
        for case in ("moved", "kept"):
            user = tmp / case
            user.mkdir()
            (user / "mouse_sens.txt").write_text("1.5\n", encoding="utf-8")
            subprocess.run([str(exe), case, str(user)], env=env, check=True)
    print("PASS: - and = set the game's mouse_sensitivity, 10 to 500; HOS_MOUSE_SENS keeps its own file; an old file "
          "moves into the game once; the inversions are read by both mouse paths")


if __name__ == "__main__":
    main()
