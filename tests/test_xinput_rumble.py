"""The game's vibration reaches a controller only XInput has (host/nn_hid.c xinput_motors, host/pad_sdl.c hos_pad_motors).

SDL played every rumble. The Xbox package has no SDL, so there nothing ever turned a motor: the vibration was mixed, kept in
rumble_low and rumble_high, and read by nobody. Production's mixing and the XInput thread's code are compiled with fakes for the
clock, the menu's settings and XInput. Checked: a vibration turns the motors of the controller that is there and no empty slot's,
once per change; Off, a strength of 0 and Vibration strength count; a controller plugged in while it rumbles gets it; it stops when
XInput's pads are not wanted any more.

On the Xbox the app can turn a controller's four motors, the triggers' too (hos_pad_four; xbox/app/modules.cpp xinput_four, which
is compiled as well). Checked with a stand-in for RenHDrum: Xbox direct rumble plays its four values and keeps them between its changes; that row off, Basic,
Off, a strength of 0, HOS_RUMBLE_BACKEND=motors and an app or a slot that has no such motors play the two grips as before, with the
triggers stopped; the player's settings reach RenHDrum; each controller has a mix of its own, closed when it goes.

python -I -B tests/test_xinput_rumble.py   (CC: the compiler, else clang or gcc)
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
hid = (ROOT / "host/nn_hid.c").read_text(encoding="utf-8")
pad = (ROOT / "host/pad_sdl.c").read_text(encoding="utf-8")
for text, name in ((hid, "static void xinput_motors("), (pad, "void hos_pad_motors(")):
    if name not in text:
        raise SystemExit(f"FAIL: no {name}...): the game's vibration never reaches a controller SDL does not have")

PROGRAM = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define WINAPI
typedef uint32_t DWORD;
typedef uint16_t WORD;
typedef int LONG;
#define XUSER_MAX_COUNT 4
typedef struct { WORD wLeftMotorSpeed, wRightMotorSpeed; } XINPUT_VIBRATION;
typedef DWORD(WINAPI *XInputSetStateFn)(DWORD, XINPUT_VIBRATION *);
#include <stdlib.h>
#include "vibration.h"
#include "rumble_renhdrum.h"
#define ERROR_SUCCESS 0
#define InterlockedExchange(p, v) (*(p) = (v))
static int set_vibration = VIB_MODE_AUTO, set_rumble_strength = 100;
static int set_dualsense_hd_haptics = 1, set_dualsense_crisp_notes = 1, set_rumble_low_boost, set_xbox_rumble_direct;
static int set_xbox_rumble_detail = 50, set_xbox_rumble_accents = 50, set_xbox_trigger_mix = 20;
#define HOS_SETTING(field, otherwise) (set_##field)
static volatile LONG rumble_low, rumble_high;
static int64_t rumble_test_until, now_ns = 1000000000LL;
static uint64_t rumble_mod;
static int64_t hos_now_ns(void) { return now_ns; }
static int calls[XUSER_MAX_COUNT];
static XINPUT_VIBRATION last[XUSER_MAX_COUNT];
static DWORD WINAPI fake_set(DWORD user, XINPUT_VIBRATION *v) { calls[user]++, last[user] = *v; return 0; }
static XInputSetStateFn xinput_set = fake_set;
typedef DWORD(WINAPI *XInputSetMotorsFn)(DWORD, const uint16_t motors[4]);
static XInputSetMotorsFn xinput_set_four;   /* (NULL at first: a PC) */
static int four_calls[XUSER_MAX_COUNT], no_triggers;
static uint16_t four_last[XUSER_MAX_COUNT][4];
static DWORD fake_four(DWORD user, const uint16_t m[4]) {
    if (no_triggers) return 50;
    four_calls[user]++, memcpy(four_last[user], m, 8);
    return 0;
}
/* (RenHDrum: a pad it has opened gets next[], once, when due) */
static int vib_force = -1, vibration_status_now, rh_there = 1, opened, due_now;
static void *open_pads[8];
static uint16_t next[4];
static struct { int testing, percent; float mod; RhOptions o; } told;
static int vib_rh_for(int kind) { return kind == VIB_PAD_XBOX && rh_there && vib_force != VIB_FORCE_MOTORS; }
void *rh_usb_owner(void) { return NULL; }
int hos_pad_speaker_pad_rumble_percent(void *pad) { return 100; }
void rh_tick(int64_t now, int testing, float mod, int percent, int usb, int hd) { told.testing = testing, told.mod = mod, told.percent = percent; }
void rh_options(const RhOptions *o) { told.o = *o; }
static int pad_at(void *pad) { for (int i = 0; i < 8; i++) if (open_pads[i] == pad) return i; return -1; }
int rh_pad_open(void *pad, int backend, int bluetooth, int pro) {
    int i = pad_at(NULL);
    if (backend != VIB_RH_XBOX || pad_at(pad) >= 0 || i < 0) return 0;
    open_pads[i] = pad, opened++;
    return 1;
}
void rh_pad_close(void *pad) { int i = pad_at(pad); if (i >= 0) open_pads[i] = NULL, opened--; }
int rh_xbox_poll(void *pad, int64_t now, uint16_t m[4]) {
    if (pad_at(pad) < 0 || !due_now) return 0;
    memcpy(m, next, sizeof next);
    return 1;
}
#define FOUR(p, a, b, c, d) (four_last[p][0] == (a) && four_last[p][1] == (b) && four_last[p][2] == (c) && four_last[p][3] == (d))
@CUT@
#define xinput_motors(there, play) xinput_motors(there, play, now_ns)
int main(void) {
    int bad = 0;
#define CHECK(x, what) do { if (!(x)) bad = 1, printf("FAIL: %s\n", what); } while (0)
#define IS(p, l, r) (last[p].wLeftMotorSpeed == (l) && last[p].wRightMotorSpeed == (r))
    int there[XUSER_MAX_COUNT] = {1};
    xinput_motors(there, 1);
    CHECK(!calls[0], "a still controller is told nothing");
    rumble_low = 0x8000, rumble_high = 0x2000;
    for (int i = 0; i < 5; i++) xinput_motors(there, 1);
    CHECK(IS(0, 0x8000, 0x2000), "the game's vibration turns the motors: the heavy one left, the light one right");
    CHECK(calls[0] == 1, "the same strength is sent once");
    CHECK(!calls[1] && !calls[2] && !calls[3], "no empty slot is asked");
    there[1] = 1;
    xinput_motors(there, 1);
    CHECK(IS(1, 0x8000, 0x2000), "a controller that comes while it rumbles rumbles too");
    set_rumble_strength = 50;
    xinput_motors(there, 1);
    CHECK(IS(0, 0x4000, 0x1000), "Vibration strength counts");
    set_rumble_strength = 0;
    xinput_motors(there, 1);
    CHECK(IS(0, 0, 0), "a strength of 0 is Off");
    set_rumble_strength = 100, set_vibration = VIB_MODE_OFF;
    xinput_motors(there, 1);
    CHECK(IS(0, 0, 0), "Vibration Off is off");
    set_vibration = VIB_MODE_AUTO;
    xinput_motors(there, 1);
    CHECK(IS(0, 0x8000, 0x2000), "on again");
    there[0] = 0;
    xinput_motors(there, 1);
    there[0] = 1, last[0] = (XINPUT_VIBRATION){0, 0};
    xinput_motors(there, 1);
    CHECK(IS(0, 0x8000, 0x2000), "a controller that went and came back rumbles again");
    xinput_motors(there, 0);
    CHECK(IS(0, 0, 0) && IS(1, 0, 0), "it stops when XInput's pads are not wanted");
    rumble_low = rumble_high = 0;
    rumble_test_until = now_ns + 1;
    xinput_motors(there, 1);
    CHECK(IS(0, 0xC000, 0xC000), "Test vibration plays");
    rumble_test_until = 0;
    xinput_motors(there, 1);
    CHECK(IS(0, 0, 0), "and ends");
    rumble_mod = (uint64_t)(now_ns / 1000000 + 50) << 16 | 0x1234;
    xinput_motors(there, 1);
    CHECK(IS(0, 0x1234, 0x1234), "a mod's rumble plays");
    CHECK(!opened && vibration_status_now == 0, "no RenHDrum mix where the app has no four motors");

    /* ---- the Xbox app: four motors ---- */
    rumble_mod = 0, rumble_low = 0x8000, rumble_high = 0x2000;
    there[1] = 0;
    xinput_motors(there, 0);
    xinput_set_four = fake_four;
    memset(calls, 0, sizeof calls), memset(last, 0, sizeof last);
    next[0] = 100, next[1] = 200, next[2] = 300, next[3] = 400, due_now = 1;
    xinput_motors(there, 1);
    CHECK(IS(0, 0x8000, 0x2000) && calls[0] == 1 && !four_calls[0] && !opened, "Xbox direct rumble off: the two grips as before");
    CHECK(vibration_status_now == vibration_status(VIB_PAD_XBOX, VIB_SAY_MOTORS), "and the Controls page says so");
    calls[0] = 0, set_xbox_rumble_direct = 1;
    xinput_motors(there, 1);
    CHECK(FOUR(0, 100, 200, 300, 400) && four_calls[0] == 1 && !calls[0], "Xbox direct rumble plays RenHDrum's four motors, the triggers' too");
    CHECK(opened == 1 && !four_calls[1] && !four_calls[2] && !four_calls[3], "a mix for the controller that is there, no other");
    CHECK(vibration_status_now == vibration_status(VIB_PAD_XBOX, VIB_SAY_FOUR), "the Controls page says four motors");
    due_now = 0;
    for (int i = 0; i < 5; i++) xinput_motors(there, 1);
    CHECK(four_calls[0] == 1 && !calls[0], "between RenHDrum's changes the motors stay as they are, unsent");
    set_rumble_strength = 150, set_xbox_trigger_mix = 75, set_rumble_low_boost = 30;
    rumble_test_until = now_ns + 1;
    xinput_motors(there, 1);
    CHECK(told.percent == 150 && told.o.xbox_trigger_mix == 75 && told.o.low_boost == 30 && told.testing && told.mod < 0, "RenHDrum is told the settings and the test");
    rumble_test_until = 0, set_rumble_strength = 100;
    rumble_mod = (uint64_t)(now_ns / 1000000 + 50) << 16 | 0xFFFF;
    xinput_motors(there, 1);
    CHECK(!told.testing && told.mod == 1.0f, "and a mod's rumble");
    rumble_mod = 0;
    CHECK(told.o.xbox_direct, "the direct mix is the one RenHDrum plays");
    due_now = 1, next[2] = 500;
    xinput_motors(there, 1);
    CHECK(opened == 1 && FOUR(0, 100, 200, 500, 400), "its next values play");
    set_xbox_rumble_direct = 0, calls[0] = 0;
    xinput_motors(there, 1);
    CHECK(!opened && IS(0, 0x8000, 0x2000) && calls[0] == 1, "the row turned off gives the two grips back");
    set_xbox_rumble_direct = 1, due_now = 0;
    xinput_motors(there, 1);
    CHECK(opened == 1 && FOUR(0, 0, 0, 0, 0), "and on again, nothing of the last time is left on");
    calls[0] = 0;
    due_now = 1, there[1] = 1;
    xinput_motors(there, 1);
    CHECK(opened == 2 && FOUR(1, 100, 200, 500, 400), "a second controller has a mix of its own");
    there[1] = 0;
    xinput_motors(there, 1);
    CHECK(opened == 1, "which goes with it");
    rumble_low = rumble_high = 0, next[0] = next[1] = 0;
    xinput_motors(there, 1);
    last[0].wLeftMotorSpeed = 1;
    set_vibration = VIB_MODE_BASIC;
    xinput_motors(there, 1);
    CHECK(FOUR(0, 0, 0, 500, 400) && IS(0, 0, 0) && calls[0] == 1, "triggers that played alone are stopped by a change to Basic");
    set_vibration = VIB_MODE_AUTO, next[0] = 100, next[1] = 200, rumble_low = 0x8000, rumble_high = 0x2000, calls[0] = 0;
    xinput_motors(there, 1);
    set_vibration = VIB_MODE_BASIC;
    xinput_motors(there, 1);
    CHECK(IS(0, 0x8000, 0x2000) && calls[0] == 1 && !opened, "Basic plays the two grips (XInputSetState stops the triggers)");
    CHECK(vibration_status_now == vibration_status(VIB_PAD_XBOX, VIB_SAY_MOTORS), "and the Controls page says so");
    set_vibration = VIB_MODE_OFF;
    xinput_motors(there, 1);
    CHECK(IS(0, 0, 0) && !opened && vibration_status_now == vibration_status(VIB_PAD_XBOX, VIB_SAY_OFF), "Off is off");
    set_vibration = VIB_MODE_AUTO, set_rumble_strength = 0;
    xinput_motors(there, 1);
    CHECK(IS(0, 0, 0) && !opened, "so is a strength of 0");
    set_rumble_strength = 100, rh_there = 0;
    xinput_motors(there, 1);
    CHECK(IS(0, 0x8000, 0x2000) && !opened, "without RenHDrum the two grips play");
    rh_there = 1, vib_force = VIB_FORCE_MOTORS;
    xinput_motors(there, 1);
    CHECK(IS(0, 0x8000, 0x2000) && !opened, "HOS_RUMBLE_BACKEND=motors too");
    vib_force = VIB_FORCE_AUTO, no_triggers = 1, last[0] = (XINPUT_VIBRATION){0, 0};
    xinput_motors(there, 1);
    CHECK(!opened, "a slot the app can't reach so has no mix");
    rumble_low = 0x9000;
    xinput_motors(there, 1);
    CHECK(IS(0, 0x9000, 0x2000) && !opened, "its two grips play");
    no_triggers = 0;
    xinput_motors(there, 1);
    CHECK(!opened, "it is not asked again at once");
    now_ns += 1000000000LL;
    xinput_motors(there, 1);
    CHECK(opened == 1 && FOUR(0, 100, 200, 500, 400), "it is a second later");
    xinput_motors(there, 0);
    CHECK(!opened && IS(0, 0, 0), "all four stop when the pads are not wanted");
    xinput_motors(there, 1);
    four_over = 1;
    rumble_low = rumble_high = 0;
    xinput_motors(there, 1);
    CHECK(!opened && IS(0, 0, 0), "and at the game's end");
    xinput_set = NULL;
    xinput_motors(there, 1);   /* (no XInputSetState: nothing to call) */
    return bad;
}
"""

APP = r"""
// (C's headers alone: a runner's clang can be older than what Visual Studio's C++ library takes)
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define WINAPI
using DWORD = uint32_t;
using HMODULE = void*;
enum { ERROR_SUCCESS = 0, ERROR_NOT_SUPPORTED = 50, ERROR_INVALID_PARAMETER = 87 };
using Lookup = void* (*)(const char*);
using Motors = void (*)(uint32_t, uint16_t, uint16_t, uint16_t, uint16_t);
Lookup g_win32 = nullptr;
Motors g_motors = nullptr;
bool g_from_system[4];
DWORD xinput_state(DWORD, void*) { return 0; }
DWORD xinput_rumble(DWORD, void*) { return 0; }
int asked_windows;
HMODULE open_windows(const char*) { return asked_windows++, nullptr; }
void* GetProcAddress(HMODULE, const char*) { return nullptr; }
@CUT@
int got[5];
int main() {
    int bad = 0;
#define CHECK(x, what) do { if (!(x)) bad = 1, printf("FAIL: %s\n", what); } while (0)
    CHECK(!xinput_lookup("LongshotSetMotors") && !asked_windows, "no four motors where the app gave none");
    g_motors = [](uint32_t u, uint16_t a, uint16_t b, uint16_t c, uint16_t d) { got[0] = u, got[1] = a, got[2] = b, got[3] = c, got[4] = d; };
    auto f = (DWORD(*)(DWORD, const uint16_t*))xinput_lookup("LongshotSetMotors");
    const uint16_t m[4] = {1, 2, 3, 4};
    CHECK(f, "the app answers LongshotSetMotors");
    if (!f) return 1;
    CHECK(!f(2, m) && got[0] == 2 && got[1] == 1 && got[2] == 2 && got[3] == 3 && got[4] == 4, "its motors in order: grips, triggers");
    got[0] = -1, g_from_system[2] = true;
    CHECK(f(2, m) && got[0] == -1, "a slot of the system's XInput says no: the game's two motors go there");
    CHECK(f(4, m) && f(0, nullptr) && got[0] == -1, "no slot past the fourth, no motors of nothing");
    return bad;
}
"""

cuts = [block(pad, "static void rumble_strength("), block(pad, "static void rh_follow("), block(pad, "void hos_pad_motors("),
        "static volatile LONG four_over;", block(pad, "int hos_pad_four("), block(hid, "static void xinput_motors(")]
cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
if not cc:
    raise SystemExit("no C compiler (CC)")
with tempfile.TemporaryDirectory() as tmp:
    source, program = Path(tmp) / "rumble.c", Path(tmp) / "rumble.exe"
    source.write_text(PROGRAM.replace("@CUT@", "\n".join(cuts)), encoding="utf-8")
    subprocess.run([cc, "-w", "-O1", "-I", str(ROOT / "host"), str(source), "-o", str(program)], check=True)
    if subprocess.run([str(program)]).returncode:
        raise SystemExit(1)
    modules = (ROOT / "xbox/app/modules.cpp").read_text(encoding="utf-8")
    cxx = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("c++")
    if not cxx:
        raise SystemExit("no C++ compiler (CXX)")
    source, program = Path(tmp) / "app.cpp", Path(tmp) / "app.exe"
    source.write_text(APP.replace("@CUT@", block(modules, "DWORD WINAPI xinput_four(") + "\n" + block(modules, "void* xinput_lookup(")), encoding="utf-8")
    subprocess.run([cxx, "-std=c++20", "-w", "-O1", str(source), "-o", str(program)], check=True)
    if subprocess.run([str(program)]).returncode:
        raise SystemExit(1)
# (the thread that reads the pads plays them: while they are wanted, and still once after)
thread = block(hid, "static DWORD WINAPI xinput_main(")
if "xinput_motors(" not in thread:
    raise SystemExit("FAIL: xinput_main never plays the vibration")
# (the console's app answers XInputSetState too, on the controller the reading came from)
if 'strcmp(name, "XInputSetState")' not in (ROOT / "xbox/app/modules.cpp").read_text(encoding="utf-8"):
    raise SystemExit("FAIL: xbox/app/modules.cpp has no XInputSetState of its own: a pad of the system's XInput gets no rumble")
# (the two sides ask for and answer the same name, and the app gives its Windows.Gaming.Input call)
if 'GetProcAddress(x, "LongshotSetMotors")' not in hid:
    raise SystemExit("FAIL: host/nn_hid.c does not ask the app for the four motors")
if "lx::modules::set_motors(lx::platform_motors);" not in (ROOT / "xbox/app/launcher.cpp").read_text(encoding="utf-8"):
    raise SystemExit("FAIL: xbox/app/launcher.cpp gives no four motors")
wgi = block((ROOT / "xbox/app/platform.cpp").read_text(encoding="utf-8"), "void platform_motors(")
for motor, value in (("LeftMotor", "left"), ("RightMotor", "right"), ("LeftTrigger", "left_trigger"), ("RightTrigger", "right_trigger")):
    if f"vib.{motor} = double({value}) / 65535.0;" not in wgi:
        raise SystemExit(f"FAIL: xbox/app/platform.cpp platform_motors does not set {motor} from {value}")
print("ok: the game's vibration turns an XInput controller's motors, on the Xbox its triggers' too, once a change, and stops")
