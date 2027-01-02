"""XInput is read off the game's thread (host/nn_hid.c, pads_read and the XInput code before it).

With no controller SDL reads, pads_read asked XInput for its pads, and each second it asked all four empty slots again,
in one read on the game's thread. XInputGetState on an empty slot is slow on Windows (it looks for the device again),
so players on a keyboard and mouse got a hitch every second, and plugging in a controller "raised the frame rate".

Production's pads_read and everything nn_hid.c puts between xinput_pads_now and it (on main, nothing: the XInput loop
was inside pads_read) are compiled with fakes for SDL (no pads), the clock and XInputGetState, and called on this
thread for 1.5 s as the game calls it. The fake has a controller in slot 0 holding A and the three others empty, and
records which thread asks it. Checked: the game's thread never asks XInput, and the controller's A still reaches
pads_read's reading. No device is read.

python -I -B tests/test_xinput_thread.py [--cc gcc]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
from area_settings import HOS_SETTING_C   # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")

PRELUDE = r"""#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
typedef long LONG;
typedef uint16_t WORD;
typedef uint32_t DWORD;
typedef void *HMODULE;
typedef void *HANDLE;
#define WINAPI
#define ERROR_SUCCESS 0
#define ERROR_DEVICE_NOT_CONNECTED 1167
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
static volatile int motors_set;
static DWORD WINAPI fake_motors(DWORD user, XINPUT_VIBRATION *v) { if (!user && v->wLeftMotorSpeed == 77) motors_set++; return ERROR_SUCCESS; }
static XInputSetStateFn xinput_set = fake_motors;
static DWORD(WINAPI *xinput_set_four)(DWORD, const uint16_t motors[4]);   /* (NULL: a PC) */
int hos_pad_four(int slot, int use, int64_t now, uint16_t out[4]) { (void)slot, (void)use, (void)now, (void)out; return 0; }
void hos_pad_motors(uint16_t out[2]) { out[0] = 77, out[1] = 0; }   /* (pad_sdl.c's: the game's vibration) */

/* the game's thread, and what the fake XInput saw */
static pthread_t game_thread;
static volatile int asked_on_game, asked_elsewhere, empty_asked_elsewhere;
static int fake_connected = 1, fake_buttons = 1;   /* (an idle pad has no buttons) */
static DWORD WINAPI fake_xinput(DWORD user, XINPUT_STATE *s) {
    if (pthread_equal(pthread_self(), game_thread)) __atomic_add_fetch(&asked_on_game, 1, __ATOMIC_RELAXED);
    else {
        __atomic_add_fetch(&asked_elsewhere, 1, __ATOMIC_RELAXED);
        if (user) __atomic_add_fetch(&empty_asked_elsewhere, 1, __ATOMIC_RELAXED);
    }
    if (user) return ERROR_DEVICE_NOT_CONNECTED;   /* (slots 1 to 3: empty) */
    if (!fake_connected) return ERROR_DEVICE_NOT_CONNECTED;
    memset(s, 0, sizeof *s);
    if (fake_buttons) s->Gamepad.wButtons = XINPUT_GAMEPAD_A;
    return ERROR_SUCCESS;
}
static XInputGetStateFn xinput_get = fake_xinput;

#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x800
static HMODULE LoadLibraryExA(const char *name, void *file, unsigned flags) { (void)name; (void)file; (void)flags; return NULL; }
static HMODULE LoadLibraryA(const char *name) { (void)name; return NULL; }
static void *GetProcAddress(HMODULE m, const char *name) { (void)m; (void)name; return NULL; }
static LONG InterlockedExchange(volatile LONG *p, LONG v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
typedef pthread_rwlock_t SRWLOCK;
#define SRWLOCK_INIT PTHREAD_RWLOCK_INITIALIZER
static void AcquireSRWLockShared(SRWLOCK *p) { pthread_rwlock_rdlock(p); }
static void ReleaseSRWLockShared(SRWLOCK *p) { pthread_rwlock_unlock(p); }
static void AcquireSRWLockExclusive(SRWLOCK *p) { pthread_rwlock_wrlock(p); }
static void ReleaseSRWLockExclusive(SRWLOCK *p) { pthread_rwlock_unlock(p); }
typedef DWORD(WINAPI *LPTHREAD_START_ROUTINE)(void *);
struct start { LPTHREAD_START_ROUTINE fn; void *arg; };
static void *thread_start(void *p) { struct start s = *(struct start *)p; free(p); s.fn(s.arg); return NULL; }
static HANDLE CreateThread(void *attr, size_t stack, LPTHREAD_START_ROUTINE fn, void *arg, DWORD flags, DWORD *id) {
    (void)attr; (void)stack; (void)flags; (void)id;
    struct start *s = malloc(sizeof *s);
    s->fn = fn, s->arg = arg;
    pthread_t t;
    if (pthread_create(&t, NULL, thread_start, s)) return NULL;
    pthread_detach(t);
    return (HANDLE)1;
}
static int CloseHandle(HANDLE h) { (void)h; return 1; }
static void Sleep(DWORD ms) { struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L}; nanosleep(&t, NULL); }
void hos_host_thread_register_self(const char *name) { (void)name; }
static void hos_log(const char *format, ...) { (void)format; }
static int64_t hos_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}
int setting_value(const char *field, int otherwise) {
    return !strcmp(field, "stick_dead_zone") || !strcmp(field, "invert_camera_x") || !strcmp(field, "invert_camera_y") ? 0
         : otherwise;
}
int hos_sdl_pads(uint64_t *buttons, int32_t stick[4], int *deck_builtin_input) {   /* (SDL has no pads) */
    (void)buttons; (void)stick; (void)deck_builtin_input;
    return 0;
}
static void binds_load(void) {}
static void binds_fresh(void) {}
static int pad_bind[HOS_KEY_N][2] = {[HOS_KEY_TOGGLE_HUD] = {-1, -1}};
static int sampled_pad(int i, int k) { return pad_bind[i][k]; }
static LONG hud_bind_generation;
static uint64_t oc_consumed_pads;
"""

MAIN = r"""
int main(void) {
    for (int i = 0; i < HOS_SW_N; i++) pad_bind[i][0] = pad_default[i], pad_bind[i][1] = -1;
    game_thread = pthread_self();
    const int64_t start = hos_now_ns();
    int a_seen = 0;
    while (hos_now_ns() - start < 1500000000LL) {   /* (past the empty slots' one-second retry) */
        uint64_t buttons = 0;
        int32_t stick[4] = {0};
        pads_read(&buttons, stick, NULL);
        a_seen |= (__atomic_load_n(&pad_raw_now, __ATOMIC_RELAXED) >> HOS_PAD_SOUTH) & 1;
        Sleep(3);   /* (past pads_read's 2 ms cache) */
    }
    if (asked_on_game)
        fprintf(stderr, "the game's thread asked XInputGetState %d times (%d elsewhere)\n", asked_on_game, asked_elsewhere);
    CHECK(asked_on_game == 0);
    CHECK(asked_elsewhere > 0);
    CHECK(empty_asked_elsewhere >= 6);   /* (the three empty slots, asked again after a second, by the thread) */
    CHECK(a_seen);
    CHECK(motors_set == 1);   /* (the vibration, by the same thread, once while it does not change: tests/test_xinput_rumble.py) */
    /* (the keyboard policy's count: an idle XInput-only controller is a controller, and an unplugged one is not) */
    fake_buttons = 0;
    Sleep(120);
    { uint64_t b = 0; int32_t st[4] = {0}; pads_read(&b, st, NULL); }
    CHECK(__atomic_load_n(&pad_count_now, __ATOMIC_RELAXED) == 1);
    fake_connected = 0;
    Sleep(1200);   /* (the disconnected slot is asked again after one second) */
    { uint64_t b = 0; int32_t st[4] = {0}; pads_read(&b, st, NULL); }
    CHECK(__atomic_load_n(&pad_count_now, __ATOMIC_RELAXED) == 0);
    puts("PASS: XInput is read on a thread of its own, never the game's, and its pad still reaches pads_read; an idle "
         "XInput-only controller counts as one, and its unplug counts as none");
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    hid = (ROOT / "host" / "nn_hid.c").read_text(encoding="utf-8")
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    state = hid[hid.index("static volatile LONG pad_raw_now;"):hid.index("uint32_t hos_pad_raw(")]
    # (the shared keyboard policy declares pad_count_now earlier in nn_hid.c, outside this slice)
    state += "\nstatic volatile LONG pad_count_now;   /* (the keyboard policy's; declared earlier in nn_hid.c) */\n" \
        if "pad_count_now" not in state else ""
    # (the XInput code before pads_read: on main only xinput_pads_now and hos_xinput_pads)
    xinput = hid[hid.index("static volatile LONG xinput_pads_now;"):hid.index("static void pads_read(")]
    code = "\n".join((
        block(api, "enum { HOS_SW_A") + ";", block(api, "enum { HOS_PAD_SOUTH") + ";",
        block(api, "enum { HOS_KEY_MOVE_UP") + ";",
        re.search(r"^enum \{ HOS_PAD_TOUCHPAD = \d+ \};", api, re.M).group(0),
        PRELUDE,
        HOS_SETTING_C,
        "static const signed char pad_default[HOS_SW_N] = {1, 0, 3, 2, 7, 8, 9, 10, 15, 16, 6, 4, 13, 11, 14, 12};",
        block(hid, "static void stick_max("), block(hid, "static uint64_t hud_pad_mask("),
        block(hid, "static uint64_t bound_pad_buttons("), state,
        block(hid, "void hos_filter_stick("), "void hos_stick_range(int percent, int32_t v[4]);",
        block(hid, "static volatile LONG pad_left_raw["),
        xinput,
        block(hid, "static void pads_read("),
        MAIN))
    with tempfile.TemporaryDirectory(prefix="longshot-xinput-thread-") as tmp:
        src = Path(tmp) / "t.c"
        src.write_text(code, encoding="utf-8")
        exe = Path(tmp) / "t.exe"
        # (_POSIX_C_SOURCE before longshot_env.h's own includes, for pthread_rwlock_t; the state cut out of nn_hid.c has
        # variables and functions only the rest of the file uses)
        subprocess.run([a.cc, "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-include", ENV_ON_H, "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-function", "-Wno-unused-variable", "-pthread", "-o", str(exe), str(src)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
        if r.returncode:
            raise SystemExit(1)


if __name__ == "__main__":
    main()
