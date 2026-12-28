"""Xbox: the menu's Quit and Restart close the game. The game side asks the window for both (hos_window_quit, hos_window_restart), and the
console's (host/uwp/display_uwp.c) did nothing: the player confirmed "Quit the game now?" and the game went on. They close it as the
console does, on the display's thread: the renderer told first, then the exit that waits for a save being written.
Compiles the file's own functions with stand-ins; no console, driver or game file:

python -I -B tests/test_xbox_menu_quit.py [--cc gcc]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WINAPI
typedef unsigned long DWORD;
typedef int LONG;
typedef void *LPVOID;
#define InterlockedExchange(p, v) __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST)
#include "host/uwp/uwp_platform.h"
static char order[64];
static int asked, turns, restart_marked;
static int poll_event(LongshotUwpEvent *out) { (void)out; return 0; }   /* (the console itself closes nothing) */
static LongshotUwpPlatform table = {.poll_event = poll_event};
const LongshotUwpPlatform *hos_uwp = &table;
static int vk_window, renderer, renderer_up;
static int rx_start(void *w) { (void)w; return 1; }
static void rx_resize(int w, int h) { (void)w, (void)h; }
enum { HOS_OPT_BACKGROUND_PAUSED = 171 };
static void rx_option_set(int id, int value) { (void)id, (void)value; }
static void hos_background_suspended(int suspended) { (void)suspended; }
static void rx_close_asked(void) { strcat(order, "renderer "); }
void hos_restart_ask(void) { restart_marked = 1; }
static void hos_window_closed_exit(void) {
    strcat(order, "exit");
    const int ok = !strcmp(order, "renderer exit") && restart_marked == (asked == 2) && turns >= 2;
    printf("%s: %s closes the game\n", ok ? "PASS" : "FAIL", asked == 2 ? "Restart" : "Quit");
    exit(!ok);
}
static void hos_input_clear_toggles(void) {}
static int hos_text_focus(void) { return 0; }
static void hos_text_put(uint32_t c) { (void)c; }
static void hos_log(const char *f, ...) { (void)f; }
static void hos_log_flush(void) {}
static void SetEvent(int e) { (void)e; }
void hos_window_restart(void);
void hos_window_quit(void);
static void Sleep(int ms) {   /* (the game's thread, while the display's waits) */
    (void)ms;
    if (++turns == 2) asked == 2 ? hos_window_restart() : hos_window_quit();
    if (turns > 10) printf("RED: the menu's button is taken and the game goes on\n"), exit(1);
}
/* PRODUCTION */
int main(int argc, char **argv) {
    asked = argc > 1 ? atoi(argv[1]) : 1;
    return (int)display_main(NULL);
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    text = (ROOT / "host/uwp/display_uwp.c").read_text(encoding="utf-8")
    state = [line for line in text.splitlines() if line.startswith("static volatile LONG close_wanted")]
    cut = "\n".join(state + [block(text, m) for m in ("void hos_window_restart(void) {", "void hos_window_quit(void) {",
                                                      "static DWORD WINAPI display_main(void *p) {")])
    with tempfile.TemporaryDirectory(prefix="longshot-xbox-quit-") as tmp:
        src, exe = Path(tmp) / "t.c", Path(tmp) / "t.exe"
        src.write_text(FIXTURE.replace("/* PRODUCTION */", cut), encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-I", str(ROOT), str(src), "-o", str(exe)], check=True)
        for button in ("1", "2"):
            if subprocess.run([str(exe), button], timeout=60).returncode:
                raise SystemExit(1)


if __name__ == "__main__":
    main()
