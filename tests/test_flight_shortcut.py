"""The no-clip flight's double-tap (host/nn_hid.c flight_jump_shortcut) toggles flight only when the player turned
Double-tap to fly on, and only on the game's Jump button, X. Enable cheats alone must not arm it: players double-pressed
B in play (closing a text box) and began to fly, with the No-clip flight row Off.

Compiles the function cut from the source with stand-ins for the settings, the clock and the log:
python -I tests/test_flight_shortcut.py [--cc gcc]"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]

STUBS = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static int cheats, row, armed, ready = 1;
static int64_t now = 1000000000;
static int game_setting_get(const char *key) {
    if (!strcmp(key, "debug_tools")) return cheats;
    if (!strcmp(key, "no-clip_flight")) return row;
    if (!strcmp(key, "double-tap_to_fly")) return armed;
    return 0;
}
static void game_setting_set(const char *key, int v) { if (!strcmp(key, "no-clip_flight")) row = v; }
static int game_flight_shortcut_ready(void) { return ready; }
static int game_in_front(void) { return 1; }
static int notes;
static int game_note_wait(void) { return notes; }
static int64_t hos_now_ns(void) { return now; }
#define hos_log(...) ((void)0)
'''

CHECKS = r'''
static int failed;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failed = 1; } } while (0)

/* one read with these buttons, 50 ms after the last: what the game is left with */
static uint64_t read_pad(uint64_t buttons) {
    now += 50000000;
    flight_jump_shortcut(&buttons, flight_mode(), 0, 0);
    return buttons;
}
static void double_tap(int button) {
    now += 1000000000;
    read_pad(0);
    read_pad(1ULL << button);
    read_pad(0);
    read_pad(1ULL << button);
    read_pad(0);
}

int main(void) {
    cheats = 1;   /* Enable cheats alone */
    double_tap(B_B);
    CHECK(row == 0);
    double_tap(B_X);
    CHECK(row == 0);

    armed = 1;   /* Double-tap to fly on */
    double_tap(B_B);
    CHECK(row == 0);
    double_tap(B_X);
    CHECK(row == 1);   /* took off */
    double_tap(B_X);
    CHECK(row == 0);   /* landed */

    ready = 0;   /* an event plays */
    double_tap(B_X);
    CHECK(row == 0);
    ready = 1;

    notes = 1;   /* the ocarina is out: X is a note */
    double_tap(B_X);
    CHECK(row == 0);
    notes = 0;

    cheats = 0;   /* the tools off */
    double_tap(B_X);
    CHECK(row == 0);

    cheats = 1, armed = 0, row = 1;   /* flight from its row, no shortcut: still flying, and the taps are climbing */
    uint64_t none = 0;
    CHECK(flight_jump_shortcut(&none, flight_mode(), 0, 0) == 1);
    double_tap(B_X);
    CHECK(row == 1);

    if (!failed) puts("flight shortcut: armed by its own row only, on X");
    return failed;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    source = (ROOT / "host/nn_hid.c").read_text(encoding="utf-8")
    buttons = between(source, "enum { B_A = 0", "};") + "};\n"
    cut = between(source, "static int flight_mode(void)", "/* Menu, capture, focus and rebinding")
    with tempfile.TemporaryDirectory(prefix="flight-shortcut-") as tmp:
        c, exe = Path(tmp) / "flight.c", Path(tmp) / "flight.exe"
        c.write_text(STUBS + buttons + cut + CHECKS, encoding="utf-8")
        subprocess.run([args.cc, "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(c), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
