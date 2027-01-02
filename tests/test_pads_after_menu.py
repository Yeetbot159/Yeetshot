"""After the Insert menu the pads wait input by input, not all at once (host/nn_hid.c, read_input).

The press that closes the menu, and every pad input still down from it, must not reach the game until let go. Each
waits on its own: one that stays down (a worn trigger, a Guide button, something resting on a second pad) used to keep
every button and both sticks of every pad from the game. Production's pads_read, bound_pad_buttons and read_input's
pad block are compiled with fakes for SDL, XInput and the clock; no device is read.

python -I -B tests/test_pads_after_menu.py [--cc gcc]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/area_settings.py: python -I leaves this folder off the path)
from area_settings import HOS_SETTING_C   # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


# (read_input's pad block keeps the pads' right stick for Invert aiming, #1084: tests/test_aim_invert.py checks it)
AIM_STUB = r"""static int32_t pad_aim[2];   /* (Invert aiming's record of the pads' right stick, #1084: test_aim_invert.py) */
static void pads_stick_in(int32_t stick[4], const int32_t ps[4]);
"""

PRELUDE = r"""#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
typedef long LONG;
typedef uint16_t WORD;
typedef uint32_t DWORD;
typedef void *HMODULE;
#define WINAPI
#define ERROR_SUCCESS 0
#define XUSER_MAX_COUNT 4
enum { XINPUT_GAMEPAD_DPAD_UP = 1, XINPUT_GAMEPAD_DPAD_DOWN = 2, XINPUT_GAMEPAD_DPAD_LEFT = 4, XINPUT_GAMEPAD_DPAD_RIGHT = 8,
       XINPUT_GAMEPAD_START = 16, XINPUT_GAMEPAD_BACK = 32, XINPUT_GAMEPAD_LEFT_THUMB = 64, XINPUT_GAMEPAD_RIGHT_THUMB = 128,
       XINPUT_GAMEPAD_LEFT_SHOULDER = 256, XINPUT_GAMEPAD_RIGHT_SHOULDER = 512, XINPUT_GAMEPAD_A = 4096,
       XINPUT_GAMEPAD_B = 8192, XINPUT_GAMEPAD_X = 16384, XINPUT_GAMEPAD_Y = 32768 };
typedef struct { WORD wButtons; uint8_t bLeftTrigger, bRightTrigger; int16_t sThumbLX, sThumbLY, sThumbRX, sThumbRY; } XINPUT_GAMEPAD;
typedef struct { DWORD dwPacketNumber; XINPUT_GAMEPAD Gamepad; } XINPUT_STATE;
typedef struct { WORD wLeftMotorSpeed, wRightMotorSpeed; } XINPUT_VIBRATION;
typedef DWORD(WINAPI *XInputGetStateFn)(DWORD, XINPUT_STATE *);
typedef DWORD(WINAPI *XInputSetStateFn)(DWORD, XINPUT_VIBRATION *);
static XInputSetStateFn xinput_set;   /* (nor its vibration) */
static DWORD(WINAPI *xinput_set_four)(DWORD, const uint16_t motors[4]);
int hos_pad_four(int slot, int use, int64_t now, uint16_t out[4]) { (void)slot, (void)use, (void)now, (void)out; return 0; }
void hos_pad_motors(uint16_t out[2]) { out[0] = out[1] = 0; }
static XInputGetStateFn xinput_get;   /* (no XInput: SDL has the pads) */
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x800
static HMODULE LoadLibraryA(const char *name) { (void)name; return NULL; }
static HMODULE LoadLibraryExA(const char *name, void *file, unsigned flags) { (void)name; (void)file; (void)flags; return NULL; }
static void *GetProcAddress(HMODULE m, const char *name) { (void)m; (void)name; return NULL; }
static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG o = *p; *p = v; return o; }
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static void AcquireSRWLockShared(SRWLOCK *p) { (void)p; }
static void ReleaseSRWLockShared(SRWLOCK *p) { (void)p; }
static void AcquireSRWLockExclusive(SRWLOCK *p) { (void)p; }
static void ReleaseSRWLockExclusive(SRWLOCK *p) { (void)p; }
typedef void *HANDLE;
typedef DWORD(WINAPI *LPTHREAD_START_ROUTINE)(void *);
static HANDLE CreateThread(void *a, size_t s, LPTHREAD_START_ROUTINE fn, void *arg, DWORD f, DWORD *id) { (void)a; (void)s; (void)fn; (void)arg; (void)f; (void)id; return NULL; }
static int CloseHandle(HANDLE h) { (void)h; return 1; }
static void Sleep(DWORD ms) { (void)ms; }
void hos_host_thread_register_self(const char *name) { (void)name; }
static void hos_log(const char *format, ...) { (void)format; }
static int64_t now_ns = 1000000000LL;
static int64_t hos_now_ns(void) { return now_ns; }
static int menu_open;
int setting_value(const char *field, int otherwise) {
    return !strcmp(field, "input_held") ? menu_open
         : !strcmp(field, "stick_dead_zone") || !strcmp(field, "invert_camera_x") || !strcmp(field, "invert_camera_y") ? 0
         : otherwise;
}
static uint64_t pads_down;      /* (by position, 1 << HOS_PAD_*: every pad SDL has, merged as pad_sdl.c merges them) */
static int32_t pads_stick[4];
int hos_sdl_pads(uint64_t *buttons, int32_t stick[4], int *deck_builtin_input) { (void)deck_builtin_input; *buttons |= pads_down; memcpy(stick, pads_stick, sizeof pads_stick); return 2; }
static void player_used(void) {}
static void binds_load(void) {}
static void binds_fresh(void) {}
static int pad_bind[HOS_KEY_N][2] = {[HOS_KEY_TOGGLE_HUD] = {-1, -1}};
static int sampled_pad(int i, int k) { return pad_bind[i][k]; }
static LONG hud_bind_generation;
static uint64_t oc_consumed_pads;
static volatile LONG pad_count_now;
static int sprint_now;   /* (Sprint's gamepad input, read with the pads: tests/test_sprint.py) */
static int sprint_read(void) { return sprint_now; }
""" + AIM_STUB

MAIN = r"""
/* one read of the game's: what the pads give it */
static uint64_t game(int32_t stick[4]) {
    now_ns += 16000000;   /* (past pads_read's 2 ms cache) */
    uint64_t buttons = 0;
    memset(stick, 0, 4 * sizeof *stick);
    sprint_now = 0;   /* read_input clears the sampled state before its pad block */
    game_pads(&buttons, stick);
    return buttons;
}
#define PAD(p) (1ULL << HOS_PAD_##p)
#define SW(b) (1ULL << HOS_SW_##b)

int main(void) {
    for (int i = 0; i < HOS_SW_N; i++) pad_bind[i][0] = pad_default[i], pad_bind[i][1] = -1;
    int32_t s[4];
    CHECK(game(s) == 0);
    pads_down = PAD(SOUTH); CHECK(game(s) == SW(B));   /* (by position: the bottom face button is the Switch's B) */
    pads_down = 0; CHECK(game(s) == 0);

    /* Sprint held through closing the menu waits for release, even while moving. */
    pad_bind[HOS_SW_LS][0] = -1;   /* the automatic layout moved L3 from LS to Sprint */
    pad_bind[HOS_KEY_SPRINT][0] = HOS_PAD_LSTICK;
    pad_bind[HOS_KEY_SPRINT][1] = -1;
    menu_open = 1; pads_down = PAD(LSTICK); pads_stick[0] = 30000; CHECK(game(s) == 0);
    menu_open = 0; CHECK(game(s) == 0 && sprint_now == 0 && s[0] == 30000);
    CHECK(game(s) == 0 && sprint_now == 0);
    pads_down = 0; CHECK(game(s) == 0 && sprint_now == 0);
    /* (#2038: the left stick's press is SPRINT_PAD | SPRINT_L3, so L3 is told from another pad button) */
    pads_down = PAD(LSTICK); CHECK(game(s) == 0 && sprint_now == (SPRINT_PAD | SPRINT_L3));
    pads_down = 0; pads_stick[0] = 0; CHECK(game(s) == 0);

    /* A trigger that stays down through the menu (worn, or past its rest), the menu closed with East (A) */
    menu_open = 1;
    pads_down = PAD(LTRIGGER); CHECK(game(s) == 0);
    pads_stick[0] = 30000; pads_down |= PAD(EAST); CHECK(game(s) == 0 && s[0] == 0);   /* (the menu's own, sticks too) */
    menu_open = 0;
    CHECK(game(s) == 0);                    /* the press that closed it and the trigger wait, */
    CHECK(s[0] == 30000);                   /* the sticks count at once, */
    pads_down = PAD(LTRIGGER); pads_stick[0] = 0;
    CHECK(game(s) == 0);
    pads_down |= PAD(SOUTH); CHECK(game(s) == SW(B));   /* and another button counts with the trigger still down, */
    pads_down = PAD(LTRIGGER) | PAD(EAST); CHECK(game(s) == SW(A));   /* also the one that closed it, pressed again */
    pads_down = 0; CHECK(game(s) == 0);
    pads_down = PAD(LTRIGGER); CHECK(game(s) == SW(ZL));   /* the trigger once it was let go */
    pads_down = 0; CHECK(game(s) == 0);

    /* The menu closed by a press no read saw while it was open: it waits too */
    menu_open = 1; CHECK(game(s) == 0);
    menu_open = 0; pads_down = PAD(EAST); CHECK(game(s) == 0);
    CHECK(game(s) == 0);
    pads_down = 0; CHECK(game(s) == 0);
    pads_down = PAD(EAST); CHECK(game(s) == SW(A));
    pads_down = 0; CHECK(game(s) == 0);

    /* Something resting on a second pad: its button waits, the first pad's count */
    menu_open = 1; pads_down = PAD(NORTH); CHECK(game(s) == 0);
    menu_open = 0; CHECK(game(s) == 0);
    pads_down |= PAD(WEST) | PAD(DOWN); CHECK(game(s) == (SW(Y) | SW(DOWN)));
    pads_down = 0; CHECK(game(s) == 0);
    puts("PASS: after the Insert menu each pad input waits until let go; the others and the sticks count at once");
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    hid = (ROOT / "host" / "nn_hid.c").read_text(encoding="utf-8")
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    read = block(hid, "static void read_input(")
    pads = block(read, "{   /* (longshot) while the Insert menu is open the pads are its own")
    state = hid[hid.index("static volatile LONG pad_raw_now;"):hid.index("uint32_t hos_pad_raw(")]
    # (#1563) pads_read also reports how many controllers are connected: the Keyboard row's Auto reads it
    state = "static volatile LONG pad_count_now;\n" + state
    code = "\n".join((
        block(api, "enum { HOS_SW_A") + ";", block(api, "enum { HOS_PAD_SOUTH") + ";",
        block(api, "enum { HOS_KEY_MOVE_UP") + ";",
        re.search(r"^enum \{ HOS_PAD_TOUCHPAD = \d+ \};", api, re.M).group(0),
        # (#2038 added SPRINT_L3: the test's hand-copied enum had only SPRINT_PAD, so the cut pad_sprint_down did not
        #  compile. Cut nn_hid.c's own, as the HOS_ ones come from vk_api.h, so the next constant cannot drift again)
        block(hid, "enum { SPRINT_KEY = 1") + ";",
        PRELUDE, HOS_SETTING_C,   # (#2434: the host reads the game's snapshot by field)
        "static const signed char pad_default[HOS_SW_N] = {1, 0, 3, 2, 7, 8, 9, 10, 15, 16, 6, 4, 13, 11, 14, 12};",
        block(hid, "static void stick_max("), block(hid, "static void pads_stick_in("), block(hid, "static uint64_t hud_pad_mask("),
        block(hid, "static uint64_t bound_pad_buttons("), state,
        block(hid, "static int pad_sprint_down("),
        block(hid, "void hos_filter_stick("),
        # (the Stick range row's scaling, which xinput_poll, the XInput thread's read, calls after the dead zone: the
        # game's snapshot by field, HOS_SETTING(stick_range, ...), which answers with its default, 100, changing nothing)
        "static volatile LONG pad_left_raw[2];", block(hid, "void hos_stick_range("),
        # (the XInput code before pads_read: its thread and its reading; never started here, SDL has the pads)
        hid[hid.index("static volatile LONG xinput_pads_now;"):hid.index("static void pads_read(")],
        block(hid, "static void pads_read("),
        # (read_input's `down`, the buttons down at this read, which the cut block fills for the player's input check below it;
        #  deck_builtin_input is read_input's local the cut block passes to pads_read)
        "static void game_pads(uint64_t *buttons, int32_t stick[4]) {\n    uint64_t down = 0;\n    int deck_builtin_input = 0;\n    (void)deck_builtin_input;\n    " + pads + "\n    (void)down;\n}",
        MAIN))
    with tempfile.TemporaryDirectory(prefix="longshot-pads-after-menu-") as tmp:
        src = Path(tmp) / "t.c"
        src.write_text(code, encoding="utf-8")
        exe = Path(tmp) / "t.exe"
        subprocess.run([a.cc, "-std=c11", "-include", ENV_ON_H, "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-o", str(exe), str(src)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
        if r.returncode:
            raise SystemExit(1)


if __name__ == "__main__":
    main()
