/* (longshot) The game's close: the window's (host/display.c's WM_CLOSE, host/posix/display_sdl.c's quit), the control
   bridge's quit and relaunch (host/control.c) and the game's own quit (hos_quit) end here. The Insert menu's Restart now
   has the options and the pipeline cache saved, then the game asks the window to close for a restart (hos_window_restart: WM_APP + 9, hos_restart_ask); the
   window closes as when the player closes it, and at its end the game asks the builder that started it to start it again
   (the channel's restart op, game/game.h game_restart_via_builder), then exits normally. The game never starts a process
   of itself: only the builder starts it (docs/dev/reference/build.md, "Only the builder starts the game"). */
#include "hos.h"
#include "../game/game.h"   /* (the game's hooks this file calls: game_shutdown, game_restart_via_builder) */
#include <windows.h>

/* (1: the menu asked for a restart, the builder is asked at the window's close; 2: the builder took it already,
   hos_restart_now: the control bridge's relaunch, which says the outcome before the close) */
static volatile LONG restart_asked;

void hos_restart_ask(void) { InterlockedCompareExchange(&restart_asked, 1, 0); }

int hos_restart_now(void) {
    if (!game_restart_via_builder()) return 0;
    InterlockedExchange(&restart_asked, 2);
    return 1;
}

/* Shared tail after rx_close_asked returned. No process exit or restart here: the Windows stop worker must
   keep its watchdog alive until all explicit close work and the log flush have returned. */
void hos_close_finish(void) {
    /* Track elapsed host close tail time so slow shutdown phases are visible in longshot_log.txt. */
    const int64_t t0 = hos_now_ns();
    void hos_input_movie_close(void);   /* (input_movie.c: an input recording's last run, and a playback's count) */
    hos_input_movie_close();
    void hos_pad_speaker_shutdown(void);   /* (longshot) host/pad_speaker.c: the DualSense's sound goes back to its jack */
    hos_pad_speaker_shutdown();
    void hos_fs_wait_writes(void);   /* (nn_fs.c: a file the game is writing, up to 3 s) */
    hos_fs_wait_writes();
    void hos_fs_hold_saves(void);   /* (nn_fs.c: then a save being committed, up to 3 s; none starts after) */
    hos_fs_hold_saves();
    void hos_sdl_vibration_shutdown(void);
    hos_sdl_vibration_shutdown();
    void game_shutdown(void);   /* (longshot) game/game.h: the mods' stores written */
    game_shutdown();
    void hos_net_finish(void);   /* (longshot) host/net_link.c: the mods' network link closed, its engine waited for (2 s) */
    hos_net_finish();
    hos_log("stop: close work done (host tail %.0f ms; a file being written and a save being committed waited for, at most 3 s each)",
            (double)(hos_now_ns() - t0) / 1e6);
    hos_ab_end();   /* (longshot) HOS_AB: the sides' sums in the log (host/hos_ab.c) */
    hos_log_flush();
    void hos_vi_present_trace_end(void);
    hos_vi_present_trace_end();
    void hos_crash_clean_end(void);
    hos_crash_clean_end();
}

/* (longshot) The game quits with an exit code (game_host.h's hos_quit: the game's test mode's end, game/crates/longshot-game/
   src/mod_tests.rs): as the control bridge's quit, on a thread of its own, since the close waits for work of the main
   thread's, from which the game side asks. Once */
static volatile LONG quit_asked;
static int quit_code;
void rx_close_asked(void);   /* (rx_backend.c) */
static DWORD WINAPI quit_thread(LPVOID unused) {
    (void)unused;
    rx_close_asked();
    hos_log("quit: the game exits with %d", quit_code);
    hos_close_finish();
    ExitProcess((UINT)quit_code);
    return 0;
}
void hos_quit(int code) {
    if (InterlockedExchange(&quit_asked, 1)) return;
    quit_code = code;
    HANDLE t = CreateThread(NULL, 0, quit_thread, NULL, 0, NULL);
    if (t) {
        CloseHandle(t);
        return;
    }
    hos_close_finish();   /* (no thread: the close from here, the window's work not waited for) */
    ExitProcess((UINT)code);
}

/* The window was closed (host/display.c's WM_CLOSE, host/posix/display_sdl.c's quit): the game exits, and when the
   menu asked for a restart, the builder is asked once to start it again (to build it first when a mod's code waits for
   that). Asked before the close, so its log line is in the close's flush */
void hos_window_closed_exit(void) {
    const LONG again = restart_asked;
    hos_log(again ? "display: window closed for a restart (the Insert menu's Restart now)" : "display: window closed, exiting");
#ifndef LONGSHOT_UWP
    if (again == 1 && !game_restart_via_builder())
        hos_log("restart: the builder did not take the restart: the game only exits");
#endif
    hos_close_finish();
#ifdef LONGSHOT_UWP
    void hos_uwp_restart(void);   /* (uwp/display_uwp.c: no builder there, the console starts the app again. Last: it may end us) */
    if (again) hos_uwp_restart();
#endif
    ExitProcess(0);
}
