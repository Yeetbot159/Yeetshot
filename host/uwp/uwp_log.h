/* (xbox) Where the game's log goes on the console, and which of its lines the launcher's log gets too. No Windows call here:
   tests/test_xbox_game_log.py compiles this file as it is.

   On a PC the builder keeps what the game writes to stderr as longshot_log.txt. The Xbox app has no such parent, and its stderr
   goes nowhere: uwp_entry.c opens the file itself, beside the launcher's own launcher.log and build.log. */
#ifndef LONGSHOT_UWP_LOG_H
#define LONGSHOT_UWP_LOG_H
#include <stddef.h>
#include <string.h>

/* <drive>\Longshot\work gives <drive>\Longshot\<name>. 0 when there is no folder above it, or no room */
static inline int uwp_log_path(const char *work, const char *name, char *out, size_t size) {
    size_t n = work ? strlen(work) : 0;
    const size_t extra = strlen(name);
    while (n && (work[n - 1] == '\\' || work[n - 1] == '/')) n--;
    while (n && work[n - 1] != '\\' && work[n - 1] != '/') n--;
    if (!n || n + extra + 1 > size) return 0;
    memcpy(out, work, n);
    memcpy(out + n, name, extra + 1);
    return 1;
}

/* Whether a line of the game's log goes into the launcher's log as well: what says why there is no picture. A player sends that
   file first. Each kind a few times at most, as the launcher shows the last lines and writes them to a USB drive one by one.
   (two threads at once may count one line for two: one line more or less) */
static inline int uwp_log_notice(const char *line) {
    static struct {
        const char *starts, *holds;
        int left;
    } kinds[] = {
        {"d3d12: device lost", NULL, 2},
        {"rx: ", NULL, 6},
        {"report: gpu ", NULL, 1},
        {"d3d12: started on", NULL, 1},
        {"d3d12: the GPU cannot use the game's memory in place", NULL, 1},
        {"d3d12: the first picture", NULL, 1},
        {"d3d12: ", " failed (0x", 8},
        {"d3d12: draws: ", "nothing is drawn", 2},
        {"mem: ", "refused", 3},
        {"mem: ", "out of memory", 1},
        {"CRASH: exception", NULL, 2},
        {"FATAL: ", NULL, 2},
    };
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++)
        if (!strncmp(line, kinds[i].starts, strlen(kinds[i].starts)) && (!kinds[i].holds || strstr(line, kinds[i].holds)))
            return kinds[i].left > 0 && kinds[i].left-- > 0;
    return 0;
}

/* What a line of the game's log means for the player, in words, once; NULL for the others */
static inline const char *uwp_log_advice(const char *line) {
    static int told;
    if (told || strncmp(line, "d3d12: device lost: ", 20)) return NULL;
    told = 1;
    return "Graphics device lost: the console's graphics driver stopped, so no more pictures will come. Close the app and start it "
           "again: where the log says what the driver stopped in, the next start leaves that out. If it still happens after a "
           "few starts, send longshot_log.txt and launcher.log from the drive's Longshot folder.";
}
#endif
