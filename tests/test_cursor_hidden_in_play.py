"""The cursor over the game's window hides in play, not only in the game's menus, once the pads or the keys are used
(host/display.c gm_cursor_shown), and after the mouse has been still for the idle delay while the window is in front; it
shows again when the mouse is used. It is shown when the window opens. While it is hidden a move of a few pixels does not
bring it back, and neither does the window moving under it. The Insert menu keeps its own pointer and the game's menus
theirs (so a click under them needs no move first), and a move under them counts as the mouse used. Coming back to the
window with a still mouse starts the delay again, and so does letting the captured mouse go; a click that closes the
Insert menu is the mouse used.

The cursor's own functions, the capture's, the Insert menu's click and the window timer's last lines are compiled from
display.c with authored stand-ins for the Win32 calls and run; the window procedure's three conditions are read as text
(tests/test_screensaver.py runs its timer branch).

python -I -B tests/test_cursor_hidden_in_play.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from area_settings import HOS_SETTING_C  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
DISPLAY = (ROOT / "host" / "display.c").read_text(encoding="utf-8")
CC = "gcc"


def case(label):
    start = DISPLAY.index(f"case {label}:")
    end = DISPLAY.index("\n    case ", start + 1)
    return DISPLAY[start:end]


def function(signature):
    start = DISPLAY.index(signature)
    end = DISPLAY.index("{", start) + 1
    depth = 1
    while depth:
        depth += (DISPLAY[end] == "{") - (DISPLAY[end] == "}")
        end += 1
    return DISPLAY[start:end]


FIXTURE = r'''
#include <stdint.h>
#include <stdio.h>
typedef long LONG;
typedef int64_t LONG64;
typedef unsigned long DWORD;
typedef unsigned UINT;
typedef void *HWND;
typedef intptr_t LPARAM;
typedef struct { LONG x, y; } POINT;
typedef struct { LONG left, top, right, bottom; } RECT;
typedef struct { DWORD cbSize, dwFlags; HWND hwndTrack; DWORD dwHoverTime; } TRACKMOUSEEVENT;
#define TME_LEAVE 2u
#define TME_CANCEL 0x80000000u
#define HOS_MOUSE_LEFT 1u
#define TRUE 1
#define FALSE 0
#define LOWORD(v) ((unsigned)(v) & 0xffff)
#define HIWORD(v) (((unsigned)(v) >> 16) & 0xffff)
static LONG64 InterlockedExchange64(volatile LONG64 *t, LONG64 v) { const LONG64 was = *t; *t = v; return was; }
static LONG InterlockedExchange(volatile LONG *t, LONG v) { const LONG was = *t; *t = v; return was; }
static LONG64 InterlockedCompareExchange64(volatile LONG64 *t, LONG64 v, LONG64 c) {
    const LONG64 was = *t;
    if (was == c) *t = v;
    return was;
}
static int64_t now_ns = 1000, input_ns;
static int64_t hos_now_ns(void) { return ++now_ns; }
int64_t hos_player_input_ns(void) { return input_ns; }
/* (the window, its focus and the two menus: the idle rule reads them) */
HWND hwnd = (HWND)(uintptr_t)1;
int menu_open, game_menu_open;
static int focus = 1;
HWND GetForegroundWindow(void) { return focus ? hwnd : NULL; }
volatile LONG mouse_captured;
/* (the capture and the Insert menu's click: what they ask of Windows and of the pointer does nothing here) */
volatile LONG mouse_dx, mouse_dy;
int esc_had_capture, pointer_tracking, cursor_hidden, pointer, game_pointer;
int captured_before_menu;
volatile LONG game_menu_mouse;
#define hos_pointer_reset(p) ((void)(p))
void hos_input_clear_toggles(void) {}
int GetCursorPos(POINT *p) { p->x = p->y = 0; return 1; }
static int shapes;
static void cursor_shape_now(HWND w) { (void)w; shapes++; }
@SETTINGS@
int setting_value(const char *field, int otherwise) { (void)field; return otherwise; }
/* (a clip Windows refuses is asked of the builder: here Windows takes every one) */
static int builder_clip;
static DWORD GetLastError(void) { return 0; }
static int game_builder_clip_cursor(int on) { (void)on; return -1; }
static void hos_log(const char *fmt, ...) { (void)fmt; }
int TrackMouseEvent(TRACKMOUSEEVENT *t) { (void)t; return 1; }
int GetClientRect(HWND w, RECT *r) { (void)w; r->left = r->top = 0, r->right = 1280, r->bottom = 720; return 1; }
int MapWindowPoints(HWND from, HWND to, POINT *p, UINT n) { (void)from, (void)to, (void)p, (void)n; return 0; }
int ClipCursor(const RECT *r) { (void)r; return 1; }
int ShowCursor(int show) { return show; }
void pointer_update(HWND w, uint32_t pressed, int wheel) { (void)w, (void)pressed, (void)wheel; }
HWND SetCapture(HWND w) { return w; }
void pointer_publish_at(HWND w, POINT at, uint32_t pressed, int wheel) { (void)w, (void)at, (void)pressed, (void)wheel; }
static int offs;
static void gm_cursor_off(HWND w) { (void)w; offs++; }   /* (turned off over the window at once) */
static int at_x, at_y;
static UINT dpi = 96;
static DWORD GetMessagePos(void) { return (DWORD)((at_x & 0xffff) | ((unsigned)(at_y & 0xffff) << 16)); }
static UINT window_dpi(HWND w) { (void)w; return dpi; }
static int MulDiv(int a, int b, int c) { return (int)(((int64_t)a * b + c / 2) / c); }
@CURSOR@
static void timer(HWND w) {   /* (the window's timer, WM_TIMER: its last lines) */
@TIMER@
}
static int shown(void) { timer(hwnd); return gm_cursor_shown(); }   /* (the timer asked, then the cursor) */
static void pad(void) { input_ns = ++now_ns; }
static void move(int x, int y) { at_x = x, at_y = y; gm_mouse_moved(NULL); }
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main(void) {
    CHECK(gm_cursor_shown());                       /* the window opens with its cursor shown */
    move(500, 400); CHECK(gm_cursor_shown());
    pad(); CHECK(!gm_cursor_shown());               /* the first pad or key input hides it */
    move(500, 400); CHECK(!gm_cursor_shown());      /* a repeat at rest, or the window moved under it */
    move(503, 396); CHECK(!gm_cursor_shown());      /* within 4 pixels of where it was hidden */
    move(496, 404); CHECK(!gm_cursor_shown());      /* (from that point, not from the last move) */
    move(505, 400); CHECK(gm_cursor_shown());       /* past them: the mouse used */
    pad(); CHECK(!gm_cursor_shown());
    move(505, 395); CHECK(gm_cursor_shown());       /* either axis */
    move(506, 395); pad(); CHECK(!gm_cursor_shown());
    move(-300, 395); CHECK(gm_cursor_shown());      /* a screen left of the first one: negative coordinates */
    move(-301, 395); CHECK(gm_cursor_shown());      /* shown: every move is the mouse in use, */
    pad(); move(-301, 395); CHECK(!gm_cursor_shown());
    move(-302, 395); CHECK(!gm_cursor_shown());     /* and the pad after it hides it again */
    dpi = 192;                                      /* the slack follows the window's dpi: 8 pixels at 200% */
    move(-309, 395); CHECK(!gm_cursor_shown());
    move(-310, 395); CHECK(gm_cursor_shown());
    pad(); CHECK(!gm_cursor_shown());
    gm_mouse_used(); CHECK(gm_cursor_shown());      /* a button pressed in the game's menus */
    /* the idle delay (asked by the window's timer): still and in front, hidden; a move brings it back, and a menu or the
       focus keeps it */
    gm_mouse_used(); CHECK(shown());
    now_ns += 3000000000LL; offs = 0; CHECK(!shown() && offs == 1);   /* the mouse still past the delay: hidden, at once */
    shapes = 0; menus_mouse(hwnd, 1, 0); CHECK(shapes == 1);           /* open by key, without a move: apply the menu cursor */
    menus_mouse(hwnd, 0, 0); CHECK(!shown());                         /* the idle-hidden state remains after closing */
    move(900, 400); CHECK(shown());                                    /* a move brings it back */
    gm_mouse_used(); now_ns += 1000000000LL; CHECK(shown());           /* under the delay: shown */
    menu_open = 1; now_ns += 3000000000LL; CHECK(shown());             /* the Insert menu's clicks need it */
    move(901, 400); menu_open = 0; CHECK(shown());   /* so a one-pixel move under it counted: closed, shown */
    menu_open = 1; now_ns += 3000000000LL; CHECK(shown());
    menu_open = 0; CHECK(!shown());                  /* closed by a key, the mouse still: hidden */
    menu_open = 1; now_ns += 3000000000LL; timer(hwnd);
    menu_press(hwnd, 0, HOS_MOUSE_LEFT); menu_open = 0; CHECK(shown());   /* closed by its own click: the mouse used */
    now_ns += 1000000000LL; CHECK(shown());
    now_ns += 2000000000LL; CHECK(!shown());         /* and the delay from that click */
    gm_mouse_used(); game_menu_open = 1; now_ns += 3000000000LL; CHECK(shown());   /* the game menus' pointing too */
    game_menu_open = 0; CHECK(!shown());
    gm_mouse_used(); focus = 0; now_ns += 3000000000LL; CHECK(shown());   /* without the focus: not hidden */
    focus = 1; CHECK(shown());                       /* back in front (Alt+Tab): the delay starts again */
    now_ns += 1000000000LL; CHECK(shown());
    now_ns += 2000000000LL; CHECK(!shown());         /* and past it, hidden */
    focus = 0; timer(hwnd); focus = 1; CHECK(shown());   /* hidden by the delay, away and back: shown, the delay again */
    now_ns += 1000000000LL; CHECK(shown());
    now_ns += 2000000000LL; CHECK(!shown());
    focus = 0; gm_focus_changed(0); focus = 1; gm_focus_changed(1); CHECK(shown()); /* both events between ticks */
    now_ns += 3000000000LL; CHECK(!shown());
    gm_mouse_used(); pad(); CHECK(!shown());
    focus = 0; gm_focus_changed(0); focus = 1; gm_focus_changed(1); CHECK(!shown()); /* pad-hidden stays hidden */
    focus = 0; timer(hwnd); focus = 1; CHECK(!shown());   /* hidden by the pads, away and back: still hidden */
    gm_mouse_used(); game_menu_open = 1; gm_shown = 0;    /* a game menu opened: hidden till the mouse is used there */
    focus = 0; timer(hwnd); focus = 1; CHECK(!shown());   /* away and back keeps it so */
    game_menu_open = 0;
    gm_mouse_used(); mouse_capture(hwnd, 1); CHECK(mouse_captured);
    now_ns += 3000000000LL; CHECK(shown());          /* the captured mouse is the camera's, not the free one */
    mouse_capture(hwnd, 0); CHECK(shown());          /* let go past the delay: shown, the delay starts now */
    now_ns += 1000000000LL; CHECK(shown());
    now_ns += 2000000000LL; CHECK(!shown());         /* and past it, hidden */
    gm_mouse_used(); mouse_capture(hwnd, 1); pad(); mouse_capture(hwnd, 0);
    CHECK(!shown());                                 /* a pad used while captured: hidden when let go */
    CHECK(!gm_move_counts(1, 5, 5, 5, 5, 4) && gm_move_counts(1, 5, 6, 5, 5, 4));
    CHECK(!gm_move_counts(0, 9, 1, 5, 5, 4) && gm_move_counts(0, 10, 5, 5, 5, 4) && gm_move_counts(0, 5, 0, 5, 5, 4));
    printf("PASS\n");
    return 0;
}
'''


class CursorHiddenInPlayTests(unittest.TestCase):
    def test_the_cursor_is_shown_until_the_pads_and_hidden_until_a_real_move(self):
        start = DISPLAY.index("static volatile LONG gm_shown")
        state = DISPLAY[start:DISPLAY.index("static int gm_move_counts(", start)]
        state = state[:state.rindex("/*")]   # (without the next function's comment)
        cursor = "\n".join([state, function("static int gm_move_counts("), function("static void gm_mouse_moved(HWND w)"),
                            function("static void mouse_capture(HWND w, int on) {"),
                            function("static void menu_press(HWND w, LPARAM lp, LONG bit) {"),
                            function("static void menus_mouse(HWND w, int insert_open, int game_open) {")])
        # (the timer's lines after the game's menus are closed: the idle delay asked, and the cursor turned off at once)
        timer_body = case("WM_TIMER")
        closed = "menus_mouse(w, menu_open, 0);\n"
        start = timer_body.index(closed) + len(closed)
        timer = timer_body[start:timer_body.index("return 0;", start)]
        with tempfile.TemporaryDirectory(prefix="longshot-cursor-") as temp:
            source, executable = Path(temp) / "fixture.c", Path(temp) / "fixture.exe"
            source.write_text(FIXTURE.replace("@SETTINGS@", HOS_SETTING_C).replace("@CURSOR@", cursor).replace("@TIMER@", timer), encoding="utf-8")
            subprocess.run([CC, "-std=c11", "-O0", "-Wall", "-Wextra", "-Werror", str(source), "-o", str(executable)], check=True)
            run = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_set_cursor_hides_it_outside_the_game_menus(self):
        body = case("WM_SETCURSOR")
        self.assertIn("gm_idle_tick(w);\n        if ((mouse_captured", body)   # (the idle delay asked first, as the timer does)
        self.assertIn("(mouse_captured || (!menu_open && !gm_cursor_shown()))", body)
        self.assertNotIn("game_menu_open", body)

    def test_focus_events_feed_the_idle_rule(self):
        self.assertIn("gm_focus_changed(1);", case("WM_SETFOCUS"))
        self.assertIn("gm_focus_changed(0);", case("WM_KILLFOCUS"))

    def test_a_move_counts_in_play_and_under_the_insert_menu(self):
        body = case("WM_MOUSEMOVE")
        self.assertIn("if (mouse_captured) return 0;\n        gm_mouse_moved(w);", body)
        self.assertNotIn("menu_open", body.split("gm_mouse_moved(w);")[0])

    def test_the_pads_hide_it_at_once_in_play(self):
        body = case("WM_TIMER")
        line = next(l for l in body.splitlines() if "gm_cursor_off(w);" in l)
        self.assertNotIn("game_menu_open", line)
        self.assertIn("!menu_open && !gm_cursor_shown()", line)
        self.assertIn("GetForegroundWindow() == w", line)

    def test_a_game_menu_hides_it_at_the_screen_point(self):
        # (the point a move is measured from is a screen point everywhere: not turned into a client point here)
        body = function("static void menus_mouse(HWND w, int insert_open, int game_open)")
        hide = body[body.index("GetCursorPos(&at);"):body.index("gm_my = at.y;")]
        self.assertNotIn("ScreenToClient", hide)
        self.assertIn("InterlockedExchange(&gm_shown, 0), gm_mx = at.x", hide)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args, rest = parser.parse_known_args()
    CC = args.cc
    unittest.main(argv=sys.argv[:1] + rest)
