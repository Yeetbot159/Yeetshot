/* (longshot) Pause in background: the Gameplay tab's row, system/gameplay's pause_in_background (game/mods/gameplay
   mod.toml), read from the game's settings (host/game_settings.h); off by default.
   While another window has the focus, or the game's window is minimised, the game holds at the start of its next frame and
   stays held until its window is in front again, or the player asks to quit (hos_background_close_asked): no game logic,
   no frames rendered or presented, no sound, and the CPU and the GPU all but idle.

   Where it holds: hos_vi_native_acquire (host/nn_vi.c), the first host code of every game frame (play, menus, loads and
   movies alike), on the game's main thread, outside the game's locks, its virtual core already given up: where the console
   blocks for a free window texture. The thread waits on an event there, which the window's focus changes set
   (host/display.c, host/posix/display_sdl.c), with a timeout of PAUSE_LOOK_MS to look again for an overlay gone: nothing
   spins. The game's workers wait for the main thread; the renderer, its presenter and frame generation's display thread get
   no new frame and wait for one; the GPU finishes the last frame and idles. Nothing of the presents is changed: the last one
   stays on the screen, and the swapchain is never touched (the Alt+Tab holds of #1482 and #2083 are the presenter's own).
   The audio renderer (host/nn_audio.c) fades its last frame out, then mixes nothing and signals the game's sound thread no
   more until the game goes on; its voices go on from the sample they stopped at, without a burst.

   When it goes on: the frame after the hold starts as after a load. The real-time step drops a frame over 0.25 s and the
   pacing paces from now (nn_vi.c realtime_step, hos_vi_native_presented), so the game does not catch up; the renderer
   leaves the frame that spans the hold out of its frame times and the performance summary (rx_option_set
   HOS_OPT_BACKGROUND_PAUSED: gpu/vk/vk_fps.cpp); a movie playing goes on from its picture, its clock leaving the hold
   out as its sound does (hos_background_held_ns, host/nn_video.c movie_now), so nothing is skipped to catch up; the GPU
   hang watch counts only work sent and not finished, so a hold
   is no hang to it. Controllers held through it read as they are when it ends.

   Which windows count as the game's: the game's own; another normal one does not; an overlay (a tool or no-activate window:
   Steam's, Discord's, a toast) counts as the game's only while the last normal window in front was the game's, as
   host/nn_hid.c game_in_front and host/nn_audio.c's Mute in background decide it. Not in front for PAUSE_SETTLE_NS before
   the game holds: Windows' foreground is nobody's for a moment while it hands it over.
   Pause in background wins over Controller in background (and HOS_INPUT_BACKGROUND): a held game can't be played, so the
   host reads that row as off while this one is on (host/nn_hid.c PADS_IN_BACKGROUND_SETTING), and the decision here does
   not ask for it. It keeps the sound off behind other windows as Mute in background does (host/nn_audio.c
   audio_player_gain): silence too in the moment before a hold. Never in a run without a window to come back to: HOS_HEADLESS, HOS_WINDOW_NOACTIVATE (a test run opened behind
   the window in front), an input recording played back (HOS_INPUT_PLAY). tests/test_pause_background.py */
#include "hos.h"
#include "background_pause.h"
#include "../gpu/vk/vk_api.h"   /* (HOS_OPT_BACKGROUND_PAUSED) */
#include "game_settings.h"     /* (system/gameplay's pause_in_background, from the game's settings) */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

void rx_option_set(int id, int value);

enum { PAUSE_LOOK_MS = 250 };
static const int64_t PAUSE_SETTLE_NS = 200000000LL;
static const int64_t PAUSE_RETRY_NS = 5000000000LL;

/* ---- the decisions (plain functions: tests/test_pause_background.py compiles them) ------------------------------- */
/* Whether the game's window counts as in front: ours, or an overlay over it while the last normal window in front was
   ours (*last_normal_was_us keeps that between calls) */
static int pause_front_decide(int ours, int overlay, int *last_normal_was_us) {
    if (ours) return *last_normal_was_us = 1;
    if (overlay && *last_normal_was_us) return 1;
    *last_normal_was_us = 0;
    return 0;
}
/* Whether the game is to be held: the row on, its window in front once already (a start never holds: the launcher's
   window is hidden until the first frame, and Windows may not give a new window the focus), and its window minimised or
   not in front. Controller in background is not asked: this row wins over it */
static int pause_wanted(int option, int was_front, int front, int minimized) {
    return option && was_front && (minimized || !front);
}
/* Whether to hold now: wanted for PAUSE_SETTLE_NS on end (*since: when it was first wanted, 0 while it is not) */
static int pause_due(int wanted, int64_t now, int64_t *since) {
    if (!wanted) return *since = 0, 0;
    if (!*since) *since = now;
    return now - *since >= PAUSE_SETTLE_NS;
}

/* ---- the state --------------------------------------------------------------------------------------------------- */
static HANDLE pause_wake;      /* (auto-reset: the window's focus changed) */
static HANDLE pause_resumed;   /* (manual-reset: set while the game runs) */
static volatile LONG pause_held;
static volatile LONG pause_closing;   /* (the player asked to quit: hos_background_close_asked. Never held again) */
static SRWLOCK pause_time_lock = SRWLOCK_INIT;
static int64_t pause_total_ns, pause_from_ns;   /* (the holds so far, and when the one now began, 0 none: the lock's) */

int64_t hos_background_held_ns(void) {
    AcquireSRWLockExclusive(&pause_time_lock);
    const int64_t held = pause_total_ns + (pause_from_ns ? hos_now_ns() - pause_from_ns : 0);
    ReleaseSRWLockExclusive(&pause_time_lock);
    return held;
}
static void pause_clock(int64_t from, int64_t to) {   /* (a hold begins: from; it ends: to, its time added) */
    AcquireSRWLockExclusive(&pause_time_lock);
    if (to) pause_total_ns += to - pause_from_ns, pause_from_ns = 0;
    else pause_from_ns = from;
    ReleaseSRWLockExclusive(&pause_time_lock);
}

/* (xbox) The console suspends the app, its sound with it (1), and lets it go on (0): that time is a hold to a movie's clock too.
   Told at both ends (host/uwp/display_uwp.c), so the clock stands before the app is frozen and until the resume is known. A hold
   of the row's under way keeps its own end */
void hos_background_suspended(int suspended) {
    AcquireSRWLockExclusive(&pause_time_lock);
    const int64_t now = hos_now_ns();
    if (suspended && !pause_from_ns) pause_from_ns = now;
    else if (!suspended && pause_from_ns && !pause_held) pause_total_ns += now - pause_from_ns, pause_from_ns = 0;
    ReleaseSRWLockExclusive(&pause_time_lock);
}

static int game_window_in_front(void) {   /* (the main thread's only: its own state, not game_in_front's) */
    static int last_normal_was_us = 1;
    DWORD pid = 0;
    HWND w = GetForegroundWindow();
    if (!w) return 0;   /* (nobody's for a moment: not in front, the overlay rule's state kept) */
    GetWindowThreadProcessId(w, &pid);
    const int ours = pid == GetCurrentProcessId();
    const int overlay = !ours && (GetWindowLongPtrA(w, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0;
    return pause_front_decide(ours, overlay, &last_normal_was_us);
}

static int pause_now_wanted(int *minimized) {
    static int was_front;
    *minimized = hos_window_minimized();
    const int front = game_window_in_front() && !*minimized;
    const int wanted = !__atomic_load_n(&pause_closing, __ATOMIC_ACQUIRE) &&
                       pause_wanted(HOS_SETTING(pause_in_background, 0), was_front, front, *minimized);
    was_front |= front;
    return wanted;
}

int hos_background_paused(void) { return __atomic_load_n(&pause_held, __ATOMIC_ACQUIRE) != 0; }

int hos_background_pause_wait(unsigned ms) {
    if (!hos_background_paused()) return 1;
    HANDLE e = __atomic_load_n(&pause_resumed, __ATOMIC_ACQUIRE);
    if (e) WaitForSingleObject(e, ms);
    else Sleep(ms);
    return !hos_background_paused();
}

void hos_background_focus_changed(void) {
    HANDLE e = __atomic_load_n(&pause_wake, __ATOMIC_ACQUIRE);
    if (e) SetEvent(e);
}

/* The player asked to quit (host/rx_backend.c rx_close_asked, before the renderer's close): a held game goes on and is
   never held again, so the close's work that waits for frames to be presented gets them, as in play (DLSS 5 let go
   once its frames are done on the GPU: gpu/vk/vk_dlss.cpp dlss_nr_close); held, the process would end with it made */
void hos_background_close_asked(void) {
    __atomic_store_n(&pause_closing, 1, __ATOMIC_RELEASE);
    hos_background_focus_changed();
}

void hos_background_pause_point(void) {
    static int never = -1;
    static int64_t since;
    static int64_t retry_at;
    static int allocation_reported;
    if (never < 0) {
        const char *play = getenv("HOS_INPUT_PLAY");
        never = env_on("HOS_HEADLESS") || env_on("HOS_WINDOW_NOACTIVATE") || (play && *play);
        if (never == 1 && HOS_SETTING(pause_in_background, 0))
            hos_log("pause: Pause in background is on, but not in this run (no window to come back to: HOS_HEADLESS, "
                    "HOS_WINDOW_NOACTIVATE or HOS_INPUT_PLAY)");
    }
    if (never || !HOS_SETTING(pause_in_background, 0)) {   /* (the row off: one call a frame, nothing else) */
        since = 0;
        return;
    }
    int minimized = 0;
    const int wanted = pause_now_wanted(&minimized);
    if (!__atomic_load_n(&pause_wake, __ATOMIC_ACQUIRE)) {
        const int64_t now = hos_now_ns();
        if (retry_at && now < retry_at) return;
        HANDLE resumed = CreateEventA(NULL, TRUE, TRUE, NULL);
        HANDLE wake = resumed ? CreateEventA(NULL, FALSE, FALSE, NULL) : NULL;
        if (!resumed || !wake) {
            if (!allocation_reported) {
                hos_log("pause: its events could not be made (error %lu): retrying", (unsigned long)GetLastError());
                allocation_reported = 1;
            }
            if (resumed) CloseHandle(resumed);
            if (wake) CloseHandle(wake);
            retry_at = now + PAUSE_RETRY_NS;
            return;
        }
        __atomic_store_n(&pause_resumed, resumed, __ATOMIC_RELEASE);
        __atomic_store_n(&pause_wake, wake, __ATOMIC_RELEASE);
    }
    if (!pause_due(wanted, hos_now_ns(), &since)) return;
    since = 0;
    const int64_t from = hos_now_ns();
    hos_log("pause: the game is held: its window is %s (Pause in background)",
            minimized ? "minimised" : "behind another window");
    hos_log_flush();
    ResetEvent(pause_resumed);
    pause_clock(from, 0);
    __atomic_store_n(&pause_held, 1, __ATOMIC_RELEASE);
    while (pause_now_wanted(&minimized)) WaitForSingleObject(pause_wake, PAUSE_LOOK_MS);
    pause_clock(0, hos_now_ns());   /* (a movie's clock leaves the hold out: host/nn_video.c movie_now) */
    rx_option_set(HOS_OPT_BACKGROUND_PAUSED, 1);   /* (before this frame's present: the frame across the hold is no frame) */
    __atomic_store_n(&pause_held, 0, __ATOMIC_RELEASE);
    SetEvent(pause_resumed);
    hos_log("pause: the game goes on after %.1f s held%s", (double)(hos_now_ns() - from) / 1e9,
            __atomic_load_n(&pause_closing, __ATOMIC_ACQUIRE) ? " (the game is closing)" : "");
}
