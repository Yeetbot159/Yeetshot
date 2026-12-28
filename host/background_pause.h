/* (longshot) Pause in background (host/background_pause.c): the game held while its window is behind another one or
   minimised, when the Insert menu's row asks for it */
#ifndef LONGSHOT_BACKGROUND_PAUSE_H
#define LONGSHOT_BACKGROUND_PAUSE_H

#include <stdint.h>

/* The game's main thread, at the start of each frame (host/nn_vi.c hos_vi_native_acquire): returns at once while the game
   is in front; held here while it is not and the row is on */
void hos_background_pause_point(void);
/* 1 while the game is held (the audio renderer's mixer, host/nn_audio.c) */
int hos_background_paused(void);
/* The time the game has been held so far, ns, the hold going on included: a clock that leaves the holds out is
   hos_now_ns() less it (host/nn_video.c, a movie's) */
int64_t hos_background_held_ns(void);
/* (xbox) The console suspends the app (1), or it goes on (0): a hold to a movie's clock */
void hos_background_suspended(int suspended);
/* Waits at most ms for the game to go on; 1 when it has */
int hos_background_pause_wait(unsigned ms);
/* The window's focus or its minimised state changed (host/display.c, host/posix/display_sdl.c): a held game looks again */
void hos_background_focus_changed(void);
/* The player asked to quit (host/rx_backend.c rx_close_asked): a held game goes on, and is never held again */
void hos_background_close_asked(void);
/* 1 while the game's window is minimised (host/display.c; 0 where it is not known: host/posix/display_sdl.c) */
int hos_window_minimized(void);

#endif
