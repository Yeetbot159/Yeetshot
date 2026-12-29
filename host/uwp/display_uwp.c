/* (xbox) The game's window on the console: what host/display.c is on Windows and host/posix/display_sdl.c on Linux.
   The window is the app's CoreWindow, on the app's own thread (xbox/app); this side reads its events through the
   platform table (uwp_platform.h) on a thread of its own, starts the renderer with a window bridge (gpu/vk/vk_api.h
   MkwVkWindow) whose surface the app makes, and passes on sizes, focus, typed text and the app's closing.

   There is no mouse on the console: the mouse calls answer "none", and the game is played with the controller
   (host/nn_hid.c). A USB keyboard works, through the app's key table (host/uwp/win32_uwp.c GetAsyncKeyState). */
#include "../hos.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "../../gpu/vk/compat/longshot_env.h"
#include "../../gpu/vk/vk_api.h"
#include "../background_pause.h"   /* (hos_background_suspended) */
#include "../game_settings.h"   /* (hos_input_held) */
#include "uwp_log.h"
#include "uwp_platform.h"
#include "uwp_status.h"

int rx_start(void *window);
void rx_resize(int width, int height);
void rx_close_asked(void);
void rx_option_set(int id, int value);
void hos_window_closed_exit(void);
void hos_restart_ask(void);
void hos_input_clear_toggles(void);
int hos_text_focus(void);
void hos_text_put(uint32_t c);
void hos_text_put_utf8(const char *s, int first_line);

volatile LONG64 hos_present_count;   /* (nvn_native.c: the game's presents) */

/* ---- the mouse: none ---- */
int hos_mouse_take(int32_t *dx, int32_t *dy) {
    *dx = *dy = 0;
    return 0;
}
void hos_mouse_give_back(int32_t dx, int32_t dy) { (void)dx, (void)dy; }
int hos_mouse_pointer(MkwVkPointer *out) {
    memset(out, 0, sizeof *out);
    return 0;
}
void hos_mouse_game_menu(void) {}
void hos_mouse_game_menu_gone(void) {}
int hos_mouse_in_game_menu(void) { return 0; }   /* (no mouse on the console) */
int hos_mouse_wheel_take(void) { return 0; }
int hos_mouse_game_pointer(int *x, int *y, int *w, int *h, uint32_t *pressed, int *wheel) {
    *x = *y = *w = *h = 0, *pressed = 0, *wheel = 0;
    return 0;
}

/* ---- the clipboard into the Insert menu's text field ---- */
void hos_display_paste(void) {
    char text[1024];
    if (hos_text_focus() && hos_uwp && hos_uwp->clipboard_get && hos_uwp->clipboard_get(text, sizeof text)) hos_text_put_utf8(text, 1);
}
/* (the game wrote the clipboard: host/uwp/win32_uwp.c's SetClipboardData already gave it to the app, so the display has
   nothing more to do; and the first frame needs no window shown or hidden) */
void hos_display_clipboard(void) {}
void hos_display_first_frame(void) {}

/* ---- the rest of the desktop's window, none on the console ---- */

void hos_monitor_prepare(void) {}
void hos_display_cursor(uint32_t shape) { (void)shape; }
void hos_display_text_area(void) {}
int hos_mouse_left_held(void) { return 0; }
int hos_window_minimized(void) { return 0; }
int hos_window_menu_mouse(int free, int esc_opened) {
    (void)free, (void)esc_opened;
    return 0;
}
/* (the menu's Restart and Quit, from the game's thread: taken by display_main, which closes as when the console does. After a
   Restart the app is asked to have the console start it again; where it does not, the player opens it) */
static volatile LONG close_wanted;   /* (1 quit, 2 restart) */
void hos_window_restart(void) { InterlockedExchange(&close_wanted, 2); }
void hos_window_quit(void) { InterlockedExchange(&close_wanted, 1); }
/* (all closed and saved: the app's platform_restart. It returns only where the console did not) */
void hos_uwp_restart(void) {
    if (hos_uwp && hos_uwp->log) hos_uwp->log("status: restart");
}

int hos_screen_primary(int *width, int *height) {
    if (hos_uwp && hos_uwp->window_size) {
        hos_uwp->window_size(width, height);
        return 1;
    }
    return 0;
}
int hos_screen_mode(int index, int *width, int *height) {
    return index == 0 ? hos_screen_primary(width, height) : 0;
}

/* ---- the mods' popped-out system windows: none (the app is the only window) ---- */

int hos_display_popouts_able(void) { return 0; }
int hos_display_popouts(const struct MkwUiPopoutAsk *want, uint32_t nwant, MkwVkPopout *got, uint32_t max) {
    (void)want, (void)nwant, (void)got, (void)max;
    return 0;
}
void hos_display_popout_show(uint64_t key, const void *bgra, uint32_t w, uint32_t h, uint32_t stride) {
    (void)key, (void)bgra, (void)w, (void)h, (void)stride;
}

/* ---- the renderer's window bridge ---- */
static int create_surface(void *window, void *instance, void *surface) {
    (void)window;
    return hos_uwp && hos_uwp->create_vk_surface ? hos_uwp->create_vk_surface(instance, surface) : 0;
}
static void drawable_size(void *window, int *width, int *height) {
    (void)window;
    *width = *height = 0;
    if (hos_uwp && hos_uwp->window_size) hos_uwp->window_size(width, height);
}
static int refresh_mhz(void *window) {
    (void)window;
    return hos_uwp && hos_uwp->refresh_mhz ? hos_uwp->refresh_mhz() : 0;
}
static MkwVkWindow vk_window = {MKWVK_WINDOW_VERSION, create_surface, drawable_size, NULL, refresh_mhz, drawable_size};

static volatile int renderer;
static HANDLE renderer_up;

void hos_renderer_wait(void) {
    if (env_on("HOS_NO_RENDERER_WAIT")) return;
    if (renderer_up) WaitForSingleObject(renderer_up, INFINITE);
}

/* The game crashed and its log is written: the app notes it and has the console start it again, on the page that says so
   (xbox/app/launcher.cpp). It returns only where the console did not, some seconds later: the app then ends as it did */
void hos_uwp_crashed(void) {
    if (hos_uwp && hos_uwp->log) hos_uwp->log("status: crashed");
}

/* A line of the game's log (host/hos_thread.c): the ones that say what became of the picture go into the launcher's log too */
void hos_uwp_log_line(const char *line) {
    if (!hos_uwp || !hos_uwp->message) return;
    /* (the run ends as it was asked to: xbox/app/last_run.h then has nothing to say of it) */
    if (hos_uwp->log && (!strncmp(line, "stop: close work done", 21) || !strcmp(line, "svcExitProcess"))) hos_uwp->log("status: closed");
    if (!strcmp(line, "d3d12: the app ends here")) hos_uwp_crashed();   /* (d3d_ends.h, its last line) */
    if (uwp_log_notice(line)) hos_uwp->message(NULL, line);
    const char *advice = uwp_log_advice(line);
    if (advice) hos_uwp->message(NULL, advice);
}

/* The game as it runs, a line a minute in both logs (uwp_status.h), a picture that stands still, and:
   no picture a while after the start, said in the launcher's log with how far it got: the player sees the launcher's page and hears
   the music, and nothing else tells a renderer still starting from a game that shows nothing. On a thread of its own, as the one
   that starts the renderer may be what is stuck. Read only: it changes nothing */
int rx_control_frame_info(int64_t *presents, int64_t *draws, int *width, int *height);
void hos_process_memory(uint64_t *private_bytes, uint64_t *working_set);
void hos_pad_counts(uint64_t *read, uint64_t *given, int64_t *last_ns);
int hos_xinput_pads(void);
extern volatile int64_t hos_hid_last_read;
void hos_thread_dump_short(void);
void hos_memory_map_say(void);   /* (mkw_glue.c) */

static void status_read(UwpStatus *s, int seconds) {
    int64_t shown = 0, draws = 0, press = 0;
    int w = 0, h = 0;
    uint64_t memory = 0, working_set = 0, read = 0, given = 0;
    const unsigned long long most = s->most_mb;
    memset(s, 0, sizeof *s);
    s->seconds = seconds;
    SYSTEMTIME t;
    GetLocalTime(&t);
    snprintf(s->clock, sizeof s->clock, "%02u:%02u:%02u", t.wHour % 24u, t.wMinute % 60u, t.wSecond % 60u);
    s->renderer = rx_control_frame_info(&shown, &draws, &w, &h);
    s->asked = hos_present_count, s->shown = shown, s->draws = draws;
    hos_process_memory(&memory, &working_set);
    s->memory_mb = memory >> 20, s->limit_mb = hos_uwp->memory_limit >> 20;
    s->most_mb = most > s->memory_mb ? most : s->memory_mb;
    hos_pad_counts(&read, &given, &press);
    const int64_t now = hos_now_ns(), ask = hos_hid_last_read;
    s->pads = hos_xinput_pads(), s->read = read, s->given = given;
    s->last_press = press ? (now - press) / 1e9 : -1, s->last_ask = ask ? (now - ask) / 1e9 : -1;
    s->menu = hos_input_held();
}

static void status_say(const char *line) {
    hos_log("%s", line);
    if (hos_uwp->log) hos_uwp->log(line);   /* (launcher.log, and not on the launcher's page) */
}

static DWORD WINAPI picture_watch(void *p) {
    (void)p;
    static const int at[] = {60, 180, 600};   /* (seconds: the first start prepares the shaders and can take minutes) */
    UwpStatus now = {0}, before = {0};
    UwpStill still = {0};
    char said[700];
    size_t i = 0;
    int stops = 0;
    for (int s = 0;;) {
        for (int k = 0; k < 5; k++) Sleep(1000);
        s += 5;
        status_read(&now, s);
        if (i < sizeof at / sizeof *at && now.renderer && now.shown > 0) i = sizeof at / sizeof *at;
        if (i < sizeof at / sizeof *at && s >= at[i]) {
            i++;
            snprintf(said, sizeof said,
                     "No picture after %d seconds: the renderer %s, the game asked for %lld frames, %lld were shown, %lld draws; "
                     "%llu MB of memory in use, the console gives %llu MB.",
                     s, now.renderer ? "runs" : renderer_up && WaitForSingleObject(renderer_up, 0) == WAIT_OBJECT_0 ? "did not start" : "is still starting",
                     now.asked, now.shown, now.draws, now.memory_mb, now.limit_mb);
            hos_log("display: %s", said);
            if (hos_uwp->message) hos_uwp->message(NULL, said);
        }
        const int since = still.since, stood = uwp_still(&still, s, now.shown, now.asked);
        if (stood && stops < 5) {   /* (a few a run: each has a line for every thread) */
            if (stood == 1) {
                snprintf(said, sizeof said, "status: %s, THE PICTURE STANDS STILL for %d s, at frame %lld: %s", now.clock, s - since,
                         now.shown, uwp_still_side(&still, now.asked));
                status_say(said);
                hos_log("status: where each of the game's threads last called out:");
                hos_thread_dump_short();
                hos_log_flush();
            } else {
                stops++;
                snprintf(said, sizeof said, "status: %s, the picture moves again after %d s", now.clock, s - since);
                status_say(said);
            }
        }
        if (s % 60 == 0) {
            uwp_status_line(said, sizeof said, &now, &before);
            status_say(said);
            hos_memory_map_say();   /* (what the MB in use are) */
            hos_log_flush();   /* (what the console ends for its memory writes nothing more) */
            before = now;
        }
    }
}

static DWORD WINAPI display_main(void *p) {
    (void)p;
    renderer = rx_start(&vk_window);
    if (!renderer) {
        hos_log("display: the renderer did not start: the screen stays black");
        if (hos_uwp->message)   /* (else the player hears the music over the launcher's page and is told nothing) */
            hos_uwp->message(NULL, "The Direct3D 12 renderer did not start, so the game has sound and no picture. The lines before "
                                   "it in the game's log (longshot_log.txt) say why.");
        hos_log_flush();
    }
    SetEvent(renderer_up);
    for (;;) {
        const LONG wanted = close_wanted;
        if (wanted) {
            hos_log("display: the menu's %s: the game closes", wanted == 2 ? "Restart" : "Quit");
            if (wanted == 2) hos_restart_ask();
            rx_close_asked();
            hos_window_closed_exit();
        }
        LongshotUwpEvent e;
        while (hos_uwp->poll_event(&e)) {
            switch (e.type) {
            case LONGSHOT_UWP_EV_CLOSE:
                if (e.a) hos_restart_ask();   /* (to be started again: xbox/app/launcher.cpp close_lost_game) */
                rx_close_asked();
                hos_window_closed_exit();
                break;
            case LONGSHOT_UWP_EV_RESIZE:
                if (renderer) rx_resize(e.a, e.b);
                break;
            case LONGSHOT_UWP_EV_FOCUS:
                if (!e.a) hos_input_clear_toggles();
                break;
            case LONGSHOT_UWP_EV_SUSPEND:
                hos_background_suspended(1);
                hos_log("display: suspended by the console");
                hos_log_flush();
                break;
            case LONGSHOT_UWP_EV_RESUME:
                rx_option_set(HOS_OPT_BACKGROUND_PAUSED, 1);   /* (the FPS counter: the time away is no frame) */
                hos_background_suspended(0);
                hos_log("display: resumed by the console");
                break;
            case LONGSHOT_UWP_EV_TEXT:
                if (hos_text_focus()) hos_text_put((uint32_t)e.a);
                break;
            }
        }
        Sleep(4);
    }
    return 0;
}

void hos_display_start(void) {
    if (env_on("HOS_HEADLESS") || !hos_uwp) {   /* no window: the renderer still draws, offscreen */
        rx_start(NULL);
        return;
    }
    int w = 0, h = 0;
    drawable_size(NULL, &w, &h);
    SYSTEMTIME t;
    GetLocalTime(&t);
    hos_log("display: started at %02u:%02u:%02u, console model %u, %llu MB for the app, a %dx%d window, %d.%03d Hz", t.wHour, t.wMinute,
            t.wSecond, (unsigned)hos_uwp->model, (unsigned long long)(hos_uwp->memory_limit >> 20), w, h, refresh_mhz(NULL) / 1000,
            refresh_mhz(NULL) % 1000);
    renderer_up = CreateEventA(NULL, TRUE, FALSE, NULL);
    CloseHandle(CreateThread(NULL, 0, display_main, NULL, 0, NULL));
    HANDLE watch = CreateThread(NULL, 0, picture_watch, NULL, 0, NULL);
    if (watch) CloseHandle(watch);
}
