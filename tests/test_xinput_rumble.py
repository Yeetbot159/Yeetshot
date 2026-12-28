"""The game's vibration reaches a controller only XInput has (host/nn_hid.c xinput_motors, host/pad_sdl.c hos_pad_motors).

SDL played every rumble. The Xbox package has no SDL, so there nothing ever turned a motor: the vibration was mixed, kept in
rumble_low and rumble_high, and read by nobody. Production's mixing and the XInput thread's code are compiled with fakes for the
clock, the menu's settings and XInput. Checked: a vibration turns the motors of the controller that is there and no empty slot's,
once per change; Off, a strength of 0 and Vibration strength count; a controller plugged in while it rumbles gets it; it stops when
XInput's pads are not wanted any more.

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
enum { VIB_MODE_AUTO, VIB_MODE_BASIC, VIB_MODE_OFF };
static int set_vibration = VIB_MODE_AUTO, set_rumble_strength = 100;
#define HOS_SETTING(field, otherwise) (set_##field)
static volatile LONG rumble_low, rumble_high;
static int64_t rumble_test_until, now_ns = 1000000000LL;
static uint64_t rumble_mod;
static int64_t hos_now_ns(void) { return now_ns; }
static int calls[XUSER_MAX_COUNT];
static XINPUT_VIBRATION last[XUSER_MAX_COUNT];
static DWORD WINAPI fake_set(DWORD user, XINPUT_VIBRATION *v) { calls[user]++, last[user] = *v; return 0; }
static XInputSetStateFn xinput_set = fake_set;
@CUT@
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
    xinput_set = NULL;
    xinput_motors(there, 1);   /* (no XInputSetState: nothing to call) */
    return bad;
}
"""

cuts = [block(pad, "static void rumble_strength("), block(pad, "void hos_pad_motors("), block(hid, "static void xinput_motors(")]
cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
if not cc:
    raise SystemExit("no C compiler (CC)")
with tempfile.TemporaryDirectory() as tmp:
    source, program = Path(tmp) / "rumble.c", Path(tmp) / "rumble.exe"
    source.write_text(PROGRAM.replace("@CUT@", "\n".join(cuts)), encoding="utf-8")
    subprocess.run([cc, "-w", "-O1", str(source), "-o", str(program)], check=True)
    if subprocess.run([str(program)]).returncode:
        raise SystemExit(1)
# (the thread that reads the pads plays them: while they are wanted, and still once after)
thread = block(hid, "static DWORD WINAPI xinput_main(")
if "xinput_motors(" not in thread:
    raise SystemExit("FAIL: xinput_main never plays the vibration")
# (the console's app answers XInputSetState too, on the controller the reading came from)
if 'strcmp(name, "XInputSetState")' not in (ROOT / "xbox/app/modules.cpp").read_text(encoding="utf-8"):
    raise SystemExit("FAIL: xbox/app/modules.cpp has no XInputSetState of its own: a pad of the system's XInput gets no rumble")
print("ok: the game's vibration turns an XInput controller's motors, once a change, and stops")
