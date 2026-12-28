"""Xbox: a movie goes on from its picture after the console suspended the app (Home, another app), as its sound does. The movie's
clock is the wall's less the holds (host/nn_video.c movie_now, host/background_pause.c), and the time the app was frozen was not
one: the pictures skipped ahead by it. Compiles the clock's own functions, and checks that the window's side tells of both ends:

python -I -B tests/test_xbox_suspend_movie.py [--cc gcc]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <stdint.h>
#include <stdio.h>
typedef long LONG;
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static int locked;
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; locked++; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; locked--; }
static int64_t now;
static int64_t hos_now_ns(void) { return now; }
static volatile LONG pause_held;
/* PRODUCTION */
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
int main(void) {
    const int64_t s = 1000000000;
    now = 100 * s; const int64_t at = movie_now();
    now = 101 * s; NEED(movie_now() == at + s);
    hos_background_suspended(1);                   /* (the clock stands from here: the app may be frozen at once) */
    now = 401 * s; NEED(movie_now() == at + s);    /* (and before the window's thread has taken the resume) */
    hos_background_suspended(0);
    NEED(movie_now() == at + s);
    now = 402 * s; NEED(movie_now() == at + 2 * s);
    hos_background_suspended(0);                   /* (a resume alone, or two suspends: nothing counted twice) */
    NEED(movie_now() == at + 2 * s);
    hos_background_suspended(1); now = 403 * s; hos_background_suspended(1); now = 404 * s; hos_background_suspended(0);
    NEED(movie_now() == at + 2 * s);
    /* (held by Pause in background meanwhile: the hold ends when the game goes on, not at the resume) */
    pause_clock(now, 0), pause_held = 1;
    hos_background_suspended(1); now = 405 * s; hos_background_suspended(0); now = 406 * s;
    NEED(movie_now() == at + 2 * s);
    pause_held = 0, pause_clock(0, now);
    now = 407 * s; NEED(movie_now() == at + 3 * s && !locked);
    return 0;
}
'''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", default="gcc")
    a = ap.parse_args()
    pause = (ROOT / "host" / "background_pause.c").read_text(encoding="utf-8")
    video = (ROOT / "host" / "nn_video.c").read_text(encoding="utf-8")
    window = (ROOT / "host" / "uwp" / "display_uwp.c").read_text(encoding="utf-8")
    suspend = between(window, "case LONGSHOT_UWP_EV_SUSPEND:", "break;")
    resume = between(window, "case LONGSHOT_UWP_EV_RESUME:", "break;")
    assert "hos_background_suspended(1);" in suspend and "hos_background_suspended(0);" in resume, \
        "the time the console suspended the app counts in a movie's clock: its pictures skip ahead of its sound"
    assert "rx_option_set(HOS_OPT_BACKGROUND_PAUSED, 1);" in resume, "the FPS counter counts the suspended time as a frame"
    code = "\n".join([between(pause, "static SRWLOCK pause_time_lock", "int64_t hos_background_held_ns(void) {"),
                      block(pause, "int64_t hos_background_held_ns(void) {"), block(pause, "static void pause_clock("),
                      block(pause, "void hos_background_suspended("), block(video, "static int64_t movie_now(void) {")])
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / "t.c", Path(tmp) / "t.exe"
        src.write_text(FIXTURE.replace("/* PRODUCTION */", code), encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        assert r.returncode == 0, r.stdout + r.stderr
    print("xbox suspend, a movie's clock: ok")


if __name__ == "__main__":
    main()
