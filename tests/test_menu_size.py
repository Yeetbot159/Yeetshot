"""Menu size is Small, Medium or Large, Medium by default, whatever the input:

    python -I -B tests/test_menu_size.py

It was Auto by default, Large in fullscreen at 1080 lines and up while a controller opened the menu: the menu changed size
with the input that opened it. The banner (the logo and the name at its left, the version at its right) is the game
side's menu frame, laid out at the menu's unit. The unit is the game's (api services/menu_input.rs unit, whose test the_menu_s_unit runs it); read here from the
source and the interface area mod's declaration. Game-free.
"""
import argparse
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from menu_model_fixture import menu_sources  # noqa: E402
from area_settings import setting  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    argparse.ArgumentParser(description=__doc__).parse_args()
    unit = (ROOT / "game/crates/api/src/services/menu_input.rs").read_text(encoding="utf-8")
    menu = menu_sources()

    # (#2434 f: the row is the interface area mod's declaration; the renderer reads it from the game's snapshot where it
    # draws, and ui::unit takes any other value as Medium)
    row = setting("menu_size")
    check(row is not None and row.get("options") == ["Small", "Medium", "Large"] and row.get("first") == 1
          and row.get("default") == 1, "the Menu size row is not Small to Large (saved 1 to 3), Medium by default")
    glue = (ROOT / "game/crates/longshot-game/src/menu_input.rs").read_text(encoding="utf-8")
    check("menu::unit(h, menu_size)" in glue and "s.menu_size" in glue, "the menu is not laid out at the game's Menu size")
    check("pub fn unit(h: f32, size: i32)" in unit and "1 => 0.78," in unit and "3 => 1.2," in unit and "_ => 0.9," in unit,
          "a Menu size out of 1 to 3 is not Medium")
    check("auto_pad" not in menu and "auto_large" not in menu, "Menu size still follows the input")
    store = (ROOT / "game/crates/longshot-game/src/options_store.rs").read_text(encoding="utf-8")
    check('doc.value_text("menu_size").is_some_and(|t| atoi(t) == 0)' in store and 'set(values, "menu_size", 2);' in store,
          "an options file's menu_size=0 (Auto) does not load as Medium (options_store.rs)")

    # (the banner is the game side's now: the menu's frame, longshot-game screens/menu_frame.rs, at the menu's unit)
    frame = (ROOT / "game/crates/longshot-game/src/screens/menu_frame.rs").read_text(encoding="utf-8")
    view = menu[menu.index("int fill_startup_view(LsStartupView* out) {"):]
    check("version_text(LONGSHOT_VERSION)" in view and 'getenv("LONGSHOT_BUILD_NAME")' in view,
          "the banner's version (as players see it, version_text) and a run's LONGSHOT_BUILD_NAME are not handed over")
    check('"YeetShot"' in frame and "LOGO_SRC" in frame and "&f.version" in frame and "&f.run_name" in frame,
          "the banner is not the Longshot logo and name at its left, the version and the run's name at its right")
    print("ok")


if __name__ == "__main__":
    main()
