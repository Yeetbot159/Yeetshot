"""The Insert menu's Keyboard row: Auto, On or Off.

Steam Input's Desktop layout sends a pad's stick and buttons to a focused window as key presses (left stick to the
arrow keys, A to Enter, View to Tab, Menu to Escape). With the keyboard's controls read as the game's, walking moved
the camera and View and Menu both pressed Plus on a Steam Deck in Desktop Mode. On, the default, reads the keyboard
beside a controller; Auto counts its bindings only while no controller is connected, which is the Desktop Mode
workaround; Off drops them, except in the menu with no controller connected, so the row can still be changed.

key() and keyboard_counts() are extracted unmodified from host/nn_hid.c; the option, keyboard and pad-count APIs are
fakes. No device, desktop or game is accessed.

python -I -B tests/test_keyboard_option.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")

# (name, menu open, the row's value, a controller is connected, the key is down, a mouse button, expected)
CASES = (
    ("auto-no-pad-key-down", 0, 0, 0, 1, 0, 1),
    ("auto-pad-key-down", 0, 0, 1, 1, 0, 0),
    ("auto-pad-mouse-button", 0, 0, 1, 0, 1, 1),
    ("on-no-pad", 0, 1, 0, 1, 0, 1),
    ("on-pad", 0, 1, 1, 1, 0, 1),
    ("off-no-pad", 0, 2, 0, 1, 0, 0),
    ("off-pad", 0, 2, 1, 1, 0, 0),
    ("off-menu-open", 1, 2, 0, 1, 0, 0),
    ("auto-menu-open", 1, 0, 0, 1, 0, 0),
    ("auto-key-up", 0, 0, 0, 0, 0, 0),
)

# keyboard_counts() itself, which the menu's own key intake and the text fields ask: (name, menu open, the row's
# value, a controller is connected, expected). -1 is no snapshot from the game yet, which must mean On.
COUNT_CASES = (
    ("on-pad", 0, 1, 1, 1),
    ("on-no-pad", 0, 1, 0, 1),
    ("auto-pad", 0, 0, 1, 0),
    ("auto-no-pad", 0, 0, 0, 1),
    ("off-no-pad", 0, 2, 0, 0),
    ("off-pad", 0, 2, 1, 0),
    ("auto-menu-pad", 1, 0, 1, 0),
    ("off-menu-pad", 1, 2, 1, 0),
    ("off-menu-no-pad-recovers", 1, 2, 0, 1),
    ("auto-menu-no-pad", 1, 0, 0, 1),
    ("no-answer-means-on", 0, -1, 1, 1),
)


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    hid = (ROOT / "host" / "nn_hid.c").read_text(encoding="utf-8")
    # (#2434) the row is the controls system mod's setting, kept as keyboard=, which the host reads from the game's snapshot
    sys.path.insert(0, str(ROOT / "scripts"))
    from devtools import mod_manifest
    row = next((s for s in mod_manifest.read(ROOT / "game" / "mods" / "controls").get("settings", []) if s["id"] == "keyboard"),
               None)
    if not row or row.get("options") != ["Auto", "On", "Off"] or row.get("default") != 1 or "host" not in row.get("abi", []):
        raise SystemExit("the Insert menu has no Keyboard row (game/mods/controls: Auto, On, Off; On the default; the host's)")

    key = block(hid, "static int key(")
    counts = block(hid, "static int keyboard_counts(")
    if "pad_count_now" not in counts:
        raise SystemExit("Auto does not look at whether a controller is connected")
    if "HOS_SETTING(keyboard," not in counts:
        raise SystemExit("the keyboard's controls do not consult the Keyboard row")
    if "VK_LBUTTON" not in counts and "0x01" not in counts:
        raise SystemExit("a mouse button is treated as the keyboard's")

    constants = """\
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int LONG;
typedef short SHORT;
static volatile LONG pad_count_now;
static int menu_open, keyboard_mode, key_down, mouse_button;
/* (host/game_settings.h: the game's snapshot's keyboard, else the default before the game's first; the menu holds the input) */
#define HOS_SETTING(field, otherwise) \\
    (strcmp(#field, "keyboard") ? (abort(), 0) : keyboard_mode < 0 ? (otherwise) : keyboard_mode)
static int hos_input_held(void) { return menu_open; }
SHORT GetAsyncKeyState(int vk) {
    const int button = vk >= 0x01 && vk <= 0x06 && vk != 0x03;
    return (button ? mouse_button : key_down) ? (SHORT)0x8000 : 0;
}
"""

    body = constants + counts + "\n" + key + """
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv) {
    if (argc != 6 && argc != 7) return 2;
    keyboard_mode = atoi(argv[1]);
    menu_open = atoi(argv[2]);
    pad_count_now = atoi(argv[3]);
    key_down = atoi(argv[4]);
    mouse_button = atoi(argv[5]);
    printf("%d\\n", key(mouse_button ? 0x01 : 0x26));   /* (VK_LBUTTON, or VK_UP: a camera key) */
    if (argc == 7) printf("%d\\n", keyboard_counts(0x26));   /* (VK_UP through the menu's own path) */
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="keyboard-option-") as tmp:
        folder = Path(tmp).resolve()
        src = folder / "fixture.c"
        src.write_text(body, encoding="utf-8")
        exe = folder / "fixture.exe"
        build = subprocess.run([a.cc, "-std=c11", "-include", ENV_ON_H, "-Wall", "-Wextra", "-Werror",
                                str(src), "-o", str(exe)], capture_output=True, text=True)
        sys.stdout.write(build.stdout)
        sys.stderr.write(build.stderr)
        build.check_returncode()
        for name, menu_open_, mode, pads, down, mouse, want in CASES:
            got = subprocess.run([str(exe), str(mode), str(menu_open_), str(pads), str(down), str(mouse)],
                                 capture_output=True, text=True)
            got.check_returncode()
            value = int(got.stdout.strip())
            if value != want:
                raise SystemExit("FAIL %s: key() = %d, want %d" % (name, value, want))
        for name, menu_open_, mode, pads, want in COUNT_CASES:
            got = subprocess.run([str(exe), str(mode), str(menu_open_), str(pads), "1", "0", "counts"],
                                 capture_output=True, text=True)
            got.check_returncode()
            value = int(got.stdout.strip().split("\n")[-1])
            if value != want:
                raise SystemExit("FAIL %s: keyboard_counts() = %d, want %d" % (name, value, want))
    print("keyboard option: %d cases pass" % (len(CASES) + len(COUNT_CASES)))


if __name__ == "__main__":
    main()
