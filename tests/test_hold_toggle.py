"""Press edges latch once; menu/focus/pause reset requires release before rearming.

The pause menu's focus hook that drops the latch where the menus have no mouse (Linux) is the game side's
(game/crates/game-core's menus.rs focus): read from its source here."""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    menus = (ROOT / "game/crates/game-core/src/menus.rs").read_text(encoding="utf-8")
    focus = menus[menus.index("pub fn focus(screen: u64, pane: u64, lr: u64) {"):]
    focus = focus[:focus.index("\n}\n")]
    without_mouse = focus[focus.index("if !MOUSE_MENUS {"):focus.index("return;")]
    if "host_sys::input::clear_toggles();" not in without_mouse:
        raise SystemExit("FAIL: the pause menu's focus does not drop the latch where its menus have no mouse")
    code = r'''
#include "host/hold_toggle.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    HoldToggle s = {0};
    const uint64_t r = 1 << 7, zl = 1 << 8;
    assert(hold_toggle_apply(&s, r, r, 0) == r);
    assert(hold_toggle_apply(&s, r, r, 0) == r); /* repeat is not a new press */
    assert(hold_toggle_apply(&s, 0, r, 0) == r);
    assert(hold_toggle_apply(&s, r, r, 0) == 0);
    hold_toggle_apply(&s, 0, r, 0);
    assert(hold_toggle_apply(&s, r | zl, r | zl, 0) == (r | zl));
    assert(hold_toggle_apply(&s, 0, r | zl, 1) == 0); /* menu hides physical input */
    assert(hold_toggle_apply(&s, r | zl, r | zl, 0) == 0); /* still held at resume */
    hold_toggle_apply(&s, 0, r | zl, 0);
    assert(hold_toggle_apply(&s, r, r | zl, 0) == r);
    assert(hold_toggle_apply(&s, 0, 0, 0) == 0); /* disabling drops the latch */
    assert(hold_toggle_apply(&s, r, 0, 0) == r); /* Off is ordinary input */
    assert(hold_toggle_apply(&s, 0, 0, 0) == 0);
    puts("toggle: press=down repeat=down release=down press=up; reset=up held-after-reset=up");
}'''
    with tempfile.TemporaryDirectory(prefix="hold-toggle-") as tmp:
        source, exe = Path(tmp) / "toggle.c", Path(tmp) / "toggle.exe"
        source.write_text(code, encoding="utf-8")
        subprocess.run([args.cc, "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT), str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
