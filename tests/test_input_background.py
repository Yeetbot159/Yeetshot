"""Exercise real scripted parsing, routing and Npad serialization with authored files/API spies.

The parser, LIVE reader, input routing and Npad writer are extracted unmodified from production. Clock,
foreground-window, keyboard, mouse and pad APIs are fakes; no real device, desktop or game is accessed.
Each case starts a fresh process because production caches environment settings. Frame-clock cases retain holds
through a seven-second wall pause, test native-frame boundaries/live offsets/slot reuse, and keep default/0/empty controls.

Controllers counted only while the game's window was in front, so a game streamed from a screen of its own (Sunshine
and Moonlight), or left running behind another window, ignored the pad. The Insert menu's "Controller in background"
row, or HOS_INPUT_BACKGROUND=1, lets the pads through; the keyboard and mouse stay with the window in front.

menu-side-buttons: while one of the game's menus has the mouse, its side buttons stay their controls' (Mouse 4 on A
confirms a choice, Longshot #1306); the left button stays that menu's click.

held-input: an input held down is the player's input (the game menus' cursor hides by it) when it goes down, not at every
read while it stays down, so the mouse's hover works while ZL is held for the ocarina's song sheet (Longshot #1253).

Every Npad state is checked to carry the buttons alone, with no stick direction bits (16-23) whatever the sticks: with
them, the left stick pushed forward (bit 17) reached the game's controllers as a held D-pad bit, and A pressed while
running forward did not roll (sprint's cases: A with the stick fully forward). stick-directions: each stick pushed all the
way in each direction and diagonal with A held, and the D-pad's four with the stick forward: the buttons alone, and the
D-pad still reaches the state.

python -I -B tests/test_input_background.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
from compiler_command import compiler_command, parse_compiler  # noqa: E402
from area_settings import HOS_SETTING_C, setting  # noqa: E402

# (env_on, the switches' rule, before the code cut out of the sources: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(Path(__file__).resolve().parents[1] / "gpu" / "vk" / "compat" / "longshot_env.h")

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
CASES = ("foreground", "script-background", "script-background-switch", "headless", "noactivate", "live-background",
         "no-script-background", "exclusive-foreground", "exclusive-background", "pads-env", "pads-menu", "pads-off",
         "frame-hold", "live-frame", "reuse-frame", "wall", "zero", "empty", "hold-toggle", "hold-mouse", "hold-background", "walk-toggle",
         "hold-taps", "menu-side-buttons", "deck-mouse", "deck-motion", "item-choice-motion", "held-input", "sprint-toggle",
         "stick-directions")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=None)
    p.add_argument("--case", choices=CASES)
    a = p.parse_args()
    hid = (ROOT / "host" / "nn_hid.c").read_text(encoding="utf-8")
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")

    read = block(hid, "static void read_input(")
    behind = read[read.index("if (!input_in_front)"):]
    behind = behind[:behind.index("goto done;") + len("goto done;")]
    # (forget counted presses and disarm buttons so they must be released before counting again. It reads nothing of
    # the player's devices; any other mention of them still fails below)
    behind = behind.replace("memset(mouse_counts, 0, sizeof mouse_counts);", "")
    behind = behind.replace("memset(mouse_armed, 0, sizeof mouse_armed);", "")
    if "pads_in_background(" not in behind or "pads_read(" not in behind:
        raise SystemExit("behind another window the pads are never read")
    if "key(" in behind or "mouse" in behind:
        raise SystemExit("behind another window the keyboard or mouse would reach the game")
    if "t.option = " in replay:   # (#2434 f, MKWVK 75: the host reads the game's snapshot, below)
        raise SystemExit("vk_replay.cpp: the renderer still answers settings by number (t.option)")
    # (read_input reads it through PADS_IN_BACKGROUND_SETTING: Controller in background, off while Pause in background is on)
    reads = "HOS_SETTING(controller_in_background, 0)" in read or (
        "PADS_IN_BACKGROUND_SETTING" in read and "HOS_SETTING(controller_in_background, 0)" in hid)
    if not reads:
        raise SystemExit("read_input does not read Controller in background from the game's settings (#2434)")
    decl = setting("controller_in_background")
    if not decl or decl.get("type") != "toggle" or "host" not in decl.get("abi", []) or decl.get("default", False):
        raise SystemExit("system/controls declares no Controller in background toggle, off, for the host")

    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    constants = block(hid, "enum { B_A") + ";\n" + block(api, "enum { HOS_SW_A") + ";\n"
    constants += block(hid, "enum { B_SPRINT") + ";\n"   # (a script's SPRINT: Sprint's key)
    constants += block(hid, "enum { SPRINT_BLOCKED") + ";\n"   # (why Sprint takes no press: the sprint-walk mod's, game.h)
    constants += block(api, "enum { HOS_PAD_SOUTH") + ";\n"   # (Sprint's gamepad input)
    constants += block(api, "enum { HOS_KEY_MOVE_UP") + ";\n"   # (the keys-only controls, and Sprint)
    constants += "static volatile long pad_count_now;\n"
    constants += block(api, "enum { HOS_BIND_PAD") + ";\n"   # (the live input's !bind)
    constants += HOS_SETTING_C   # (the game's settings, by their keys: the fixture's setting_value)
    # (Controller in background as read_input reads it: host/nn_hid.c's macro, as written there)
    at = hid.index("#define PADS_IN_BACKGROUND_SETTING")
    constants += hid[at:hid.index(")\n", hid.index("pause_in_background", at)) + 2]
    for name in ("STATE_SIZE", "NPAD_NO1", "ATTR_CONNECTED"):
        matches = re.findall(r"^#define " + name + r"\s+[^\n]+", hid, re.M)
        assert len(matches) == 1, name
        constants += matches[0] + "\n"
    start = hid.index("typedef struct { int64_t start_ms, end_ms;")
    script = block(hid, "static void scripted_input(")
    end = hid.index(script) + len(script)
    cheat_state = re.search(r"^static uint64_t flight_input;\nstatic uint64_t free_camera_axes;\nstatic int free_camera_height;\n"
                            r"static int move_stick_held;[^\n]*\nstatic int sprint_now;", hid, re.M).group(0)
    cheat_state += "\n" + block(hid, "enum { SPRINT_KEY") + ";\n"   # (Sprint; its gamepad input leaves the HUD shortcut's out)
    cheat_state += "static uint64_t hud_pad_mask(void);\n" + block(hid, "static int pad_sprint_down(")
    # (npad_states hands Sprint's input to game.h's hos_sprint_input, the sprint-walk system mod's, which the game's
    # buttons pass through (its own tests: game/mods/sprint-walk's machine.rs); here a spy notes what it is handed)
    cheat_state += """
static int spy_sprint_on, spy_sprint_down, spy_sprint_l3, spy_sprint_toggle, spy_sprint_reset, spy_sprint_blocked;
uint64_t hos_sprint_input(uint64_t buttons, int on, int down, int l3, int toggle, int reset, int blocked) {
    spy_sprint_on = on, spy_sprint_down = down, spy_sprint_l3 = l3, spy_sprint_toggle = toggle;
    spy_sprint_reset = reset, spy_sprint_blocked = blocked;
    return buttons;
}
"""
    cheat_spies = """
void game_live_cheat(int action) { (void)action; CHECK(!"unexpected live cheat"); }
int game_flight_shortcut_ready(void) { CHECK(!"unexpected cheat readiness query"); return 0; }
void rx_option_set(int id, int value) { (void)id; (void)value; CHECK(!"unexpected cheat option change"); }
/* (the sprint-walk system mod's Walk, game.h game_walk_read and game_walk_stick: a stand-in that does what the mod does
   (game/mods/sprint-walk's walk.rs, which tests it), with the fixture's Walk mode and Walk speed rows, so the cases
   check the host reads the Walk key and the movement keys as before and hands them over) */
static int walk_on, walk_was_down = 1;
int game_walk_read(int down, int readable) {
    const int toggle = walk_mode == 1;
    if (!toggle) walk_on = 0;
    if (!readable) {
        walk_was_down = 1;
        return toggle && walk_on;
    }
    if (toggle && down && !walk_was_down) walk_on = !walk_on;
    walk_was_down = down;
    return toggle ? walk_on : down;
}
void game_walk_stick(int x, int y, int walking, int32_t out[2]) {
    const int percent = walking ? (walk_speed >= 15 && walk_speed <= 90 ? walk_speed : 45) : 0;
    const int32_t tilt = percent ? (int32_t)(32767LL * percent * (x && y ? 7071 : 10000) / 1000000) : 32767;
    out[0] = x * tilt, out[1] = y * tilt;
}
/* (the ocarina's note wait, game.h: the fixture's hos_oc_wait, never set here) */
int game_note_wait(void) { return hos_oc_wait; }
int game_note_wait_poll(void) { return hos_oc_wait; }
int game_note_kind(void) { return hos_oc_last_kind; }
void hos_gameplay_hud_toggle(void) { CHECK(hud_on_mouse && "unexpected HUD toggle with the shortcut unbound"); hud_toggles++; }
"""
    # (the host's own stick, for the game's menus' mouse (game_core::menus): none here; the player's input time it hides
    # the mouse by: not looked at. Its presses, hos_hid_tap and host_taps, are production's, below)
    host_spies = """
static void host_stick_read(int32_t stick[4]) { (void)stick; }
int hos_pad_touch_presses(void) { return 0; }   /* (pad_sdl.c's touchpad as Map and Pause, and R2 for the Hookshot) */
int hos_pad_r2_pull(void) { return 0; }
static int32_t pad_aim[2];   /* (Invert aiming's record of the pads' right stick, #1084: test_aim_invert.py) */
static void pads_stick_in(int32_t stick[4], const int32_t ps[4]);
static void aim_invert(uint64_t buttons, int32_t stick[4]) { (void)buttons, (void)stick; }   /* (npad_states' Invert aiming, #1084: test_aim_invert.py) */
uint64_t game_hookshot_input(uint64_t buttons, int pull, int deep_fire, int cancel, int blocked) {
    (void)pull, (void)deep_fire, (void)cancel, (void)blocked;
    return buttons;
}
static void host_drag_read(int32_t stick[4]) { (void)stick; }
static void player_used(void) { player_stamps++; }
static int flight_mode(void) { return -1; }   /* (the Debug tools off: no flight, no free camera) */
static int free_camera_on(void) { return 0; }
static int game_setting_get(const char *key) { (void)key; return 0; }
static void game_setting_set(const char *key, int value) { (void)key; (void)value; }
static void hos_pad_hook(int connected, uint64_t *buttons, int32_t stick[4]) { (void)connected; (void)buttons; (void)stick; }
static void oc_track(uint64_t word) { (void)word; }   /* (the songs' note buttons, for game-core's ocarina: not these cases') */
static void game_menu_input(uint64_t buttons) { (void)buttons; }   /* (the panel's waiting page turn, dropped by a close: game-core's menus.rs) */
"""
    actual = "\n".join(("static HoldToggle toggles;", re.search(r"^static volatile uint64_t presses_given;", hid, re.M).group(0), cheat_state, cheat_spies, host_spies, block(hid, "static int keyboard_counts("), block(hid, "static int key("), block(hid, "static int kmap_down("),
        block(hid, "static int game_in_front("), hid[start:end],
        re.search(r"^static SRWLOCK tap_lock = SRWLOCK_INIT;\nstatic char tap_text\[256\];", hid, re.M).group(0),
        block(hid, "void hos_hid_tap("), block(hid, "static void host_taps(void) {"), block(hid, "static void stick_max("), block(hid, "static void pads_stick_in("),
        block(hid, "static int pads_in_background("),
        # (the bound keys' helpers read_input calls: a mouse button counts from a press made while the mouse is captured)
        block(hid, "static int mouse_vk_slot("), re.search(r"^static int mouse_armed\[5\], mouse_counts\[5\];", hid, re.M).group(0),
        block(hid, "static void mouse_buttons_arm("), block(hid, "static int bound_down("),
        block(hid, "static uint64_t hud_pad_mask("), block(hid, "static void hud_shortcut("),
        block(hid, "static void oc_notes("), block(hid, "static uint64_t oc_pad_word("),
        block(hid, "static int flight_jump_shortcut("), read,
        # (HOS_STICK_LOG's line for each press of Action with the stick held: off here, npad_states calls it)
        "#include <math.h>\nstatic volatile LONG pad_left_raw[2];", block(hid, "static void stick_witness("),
        block(hid, "static void npad_states(")))
    glue = (ROOT / "host/mkw_glue.c").read_text(encoding="utf-8")
    actual += "\n" + "\n".join(block(glue, "uint64_t " + name + "(")
                                  for name in ("hos_title_input", "hos_frame_step_buttons"))
    env = os.environ.copy()
    for name in list(env):
        # (HOS_MOUSE_* as well: read_input reads HOS_MOUSE_NATIVE itself, overriding the fixture's mouse_mode)
        if name.startswith(("HOS_INPUT_", "HOS_MOUSE_")) or name in ("HOS_HEADLESS", "HOS_WINDOW_NOACTIVATE"):
            del env[name]
    flags = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if os.name == "nt" else 0
    def run(command, environment=None):
        result = subprocess.run(command, env=environment, capture_output=True, text=True,
                                encoding="utf-8", errors="replace", creationflags=flags)
        print(result.stdout, end="")
        print(result.stderr, end="", file=sys.stderr)
        result.check_returncode()
    with tempfile.TemporaryDirectory(prefix="input-background-") as tmp:
        folder = Path(tmp).resolve()
        assert folder.parent == Path(tempfile.gettempdir()).resolve() and folder.name.startswith("input-background-")
        (folder / "input_constants.inc").write_text(constants, encoding="utf-8")
        (folder / "input_actual.inc").write_text(actual, encoding="utf-8")
        exe = folder / "fixture.exe"
        # Production's button table deliberately leaves its unused axis fields zero-initialized.
        cc = parse_compiler(a.cc) if a.cc else compiler_command("CC", "gcc", "clang")
        if not cc or not cc[0]:
            raise SystemExit("missing C compiler (set CC or install gcc or clang)")
        run(cc + ["-std=c11", "-include", ENV_ON_H, "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
             "-D_CRT_SECURE_NO_WARNINGS",
             "-I" + str(folder), str(ROOT / "tests/input_background_test.c"), "-o", str(exe)]
            + ([] if os.name == "nt" else ["-lm"]))   # (sqrt, the stick's length: libm is its own library on Linux)
        for case in ((a.case,) if a.case else CASES):
            case_env = dict(env)
            if case not in ("live-background", "no-script-background", "live-frame", "reuse-frame", "hold-toggle", "hold-mouse", "hold-background", "walk-toggle", "hold-taps", "menu-side-buttons", "deck-mouse", "deck-motion", "item-choice-motion", "held-input", "sprint-toggle", "stick-directions"):
                case_env["HOS_INPUT_SCRIPT"] = "0:A+LUP/200"
            if case in ("frame-hold", "live-frame", "reuse-frame"):
                case_env["HOS_INPUT_FRAME_CLOCK"] = "1"
            elif case in ("zero", "empty"):
                case_env["HOS_INPUT_FRAME_CLOCK"] = "0" if case == "zero" else ""
            if case.startswith("exclusive-") or case in ("frame-hold", "wall", "zero", "empty"):
                case_env["HOS_INPUT_EXCLUSIVE"] = "1"
            if case in ("pads-env", "pads-off"):
                case_env["HOS_INPUT_BACKGROUND"] = "1" if case == "pads-env" else "0"
            if case == "script-background-switch":   # (the player typing in another window: still kept out)
                case_env["HOS_INPUT_SCRIPT_BACKGROUND"] = "1"
            if case == "headless":
                case_env["HOS_HEADLESS"] = "1"
            if case == "noactivate":
                case_env["HOS_WINDOW_NOACTIVATE"] = "1"
            if case in ("live-background", "live-frame"):
                live = folder / (case + ".txt")
                live.write_bytes(b"")
                case_env["HOS_INPUT_LIVE"] = str(live)
            run([str(exe), case], case_env)
        assert folder.parent == Path(tempfile.gettempdir()).resolve() and folder.name.startswith("input-background-")


if __name__ == "__main__":
    main()
