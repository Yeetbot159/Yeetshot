/* (xbox) What the console's logs say about a game that runs: a line a minute, and what stopped when the picture stands still. A
   report has only these files to go by: without a line like this one a freeze, a game closed for its memory and a controller nobody
   hears all look the same. No Windows call here: tests/test_xbox_game_log.py compiles this file as it is. */
#ifndef LONGSHOT_UWP_STATUS_H
#define LONGSHOT_UWP_STATUS_H
#include <stdio.h>
#include <string.h>

typedef struct UwpStatus {
    int seconds;                      /* since the start */
    char clock[16];                   /* the time of day, as launcher.log has it */
    int renderer;                     /* 1: it runs */
    long long asked, shown, draws;    /* the frames the game asked for, those shown, the draws */
    unsigned long long memory_mb, most_mb, limit_mb;
    int pads;                         /* the controllers there */
    unsigned long long read, given;   /* the presses read from them, and those the game was given */
    double last_press, last_ask;      /* seconds since the last press, and since the game asked for the controller; < 0: never */
    int menu;                         /* 1: the game's own menu has the controller */
} UwpStatus;

/* `before`: a minute ago, for the frames a second */
static inline int uwp_status_line(char *out, size_t size, const UwpStatus *s, const UwpStatus *before) {
    char pad[200], ago[64] = "";
    const int span = s->seconds - before->seconds;
    if (s->last_press >= 0) snprintf(ago, sizeof ago, ", the last %.0f s ago", s->last_press);
    if (!s->pads && !s->read) snprintf(pad, sizeof pad, "no controller seen");
    else
        snprintf(pad, sizeof pad, "%s, %llu presses read%s, %llu given to the game%s", s->pads ? "controller there" : "controller gone",
                 s->read, ago, s->given, s->menu ? " (the Insert menu has it now)" : "");
    int n = snprintf(out, size,
                     "status: %s, %d:%02d in: %lld frames shown of %lld asked for (%.1f a second), %lld draws, %llu MB in use (most %llu) of %llu; %s",
                     s->clock, s->seconds / 60, s->seconds % 60, s->shown, s->asked,
                     span > 0 ? (double)(s->shown - before->shown) / span : 0.0, s->draws, s->memory_mb, s->most_mb, s->limit_mb, pad);
    if (n > 0 && (size_t)n < size && (s->last_ask < 0 || s->last_ask > 5))
        n += s->last_ask < 0 ? snprintf(out + n, size - (size_t)n, "; the game has not asked for the controller yet")
                             : snprintf(out + n, size - (size_t)n, "; the game has not asked for the controller for %.0f s", s->last_ask);
    return n;
}

/* The picture that stands still, once a stop: 1 as it is found (after `kUwpStill` seconds), 2 as it moves again, else 0. Before the
   first picture there is none to stand still: display_uwp.c says that itself */
enum { kUwpStill = 45 };
typedef struct UwpStill {
    long long shown, asked;   /* as the picture last changed */
    int since, said;
} UwpStill;
static inline int uwp_still(UwpStill *w, int seconds, long long shown, long long asked) {
    if (shown != w->shown || !shown) {
        const int moved = w->said;
        w->shown = shown, w->asked = asked, w->since = seconds, w->said = 0;
        return moved ? 2 : 0;
    }
    if (w->said || seconds - w->since < kUwpStill) return 0;
    w->said = 1;
    return 1;
}
/* Which side stopped: the game that asks for no frame, or the renderer that shows none of those it is asked for */
static inline const char *uwp_still_side(const UwpStill *w, long long asked) {
    return asked > w->asked ? "the game still asks for frames, so the renderer or the graphics driver stopped"
                            : "the game asks for none, so the game stopped (or waits for the renderer)";
}
#endif
