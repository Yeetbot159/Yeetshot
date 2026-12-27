/* (xbox) The game module's two exports, which the app (xbox/app) calls once it has loaded it (xbox/loader):
   longshot_uwp_set_platform with its table (uwp_platform.h), then longshot_uwp_main on a thread of its own, which is the
   game's main (host/hos_main.c, compiled with -Dmain=hos_uwp_game_main in a UWP build) and does not return while the
   game runs. The app gives the game's command line as a PC's launcher does: the image beside the build, --romfs the
   player's romfs folder on the drive, --user the app's LocalState. */
#include <windows.h>
#include <io.h>
#include <stdio.h>
#include <string.h>

#include "uwp_log.h"
#include "uwp_platform.h"

const LongshotUwpPlatform *hos_uwp;

int hos_uwp_game_main(int argc, char **argv);

__declspec(dllexport) int longshot_uwp_set_platform(const LongshotUwpPlatform *p) {
    if (!p || p->version != LONGSHOT_UWP_PLATFORM_VERSION) return 0;
    hos_uwp = p;
    return 1;
}

/* The game's log, longshot_log.txt beside launcher.log (uwp_log.h): stderr is that file from here on, for the C runtime and for
   what writes to the handle itself (a crash's last lines, host/hos_thread.c log_drain_raw; the mods' Rust). The run before it is
   kept as longshot_log_previous.txt, so that a second try does not lose the first one's. The launcher's log says where it is */
static void log_open(void) {
    char path[1024], before[1024], said[1200];
    WCHAR wide[1024], wide_before[1024];
    if (!uwp_log_path(hos_uwp->work_folder, "longshot_log.txt", path, sizeof path) ||
        !uwp_log_path(hos_uwp->work_folder, "longshot_log_previous.txt", before, sizeof before) ||
        !MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 1024) || !MultiByteToWideChar(CP_UTF8, 0, before, -1, wide_before, 1024))
        return;
    (void)!_wfreopen(L"NUL", L"w", stderr);   /* (a game played before in this app has the file open still) */
    MoveFileExW(wide, wide_before, MOVEFILE_REPLACE_EXISTING);
    if (_wfreopen(wide, L"w", stderr)) {
        setvbuf(stderr, NULL, _IONBF, 0);   /* (as stderr is: the lines come in batches already) */
        SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(_fileno(stderr)));
        snprintf(said, sizeof said, "The game's own log: %s", path);
    } else {
        snprintf(said, sizeof said, "The game's own log could not be made at %s (error %lu).", path, (unsigned long)GetLastError());
    }
    if (hos_uwp->message) hos_uwp->message(NULL, said);
}

__declspec(dllexport) int longshot_uwp_main(int argc, char **argv) {
    if (!hos_uwp) return 1;
    log_open();
    return hos_uwp_game_main(argc, argv);
}
