/* The player's settings file, settings.toml (options_path.h; written by the game alone, which hands the host and the renderer
   its lines: game_setting_line, game/game.h). The builder chooses it and says it in its channel's hello
   (build_core::channel::Start's settings; build_core::settings_folder): the profile's settings/settings.toml (LONGSHOT_PROFILE,
   which longshot-builder's play sets: host/longshot_profile.h), else the game folder's settings/settings.toml (config/ in an
   organized build). It makes the folder, moves an older Longshot's file into it once and copies the game folder's
   longshot_options.ini into a profile with no settings once, before the game starts, where the player's folders can still be
   written; the game chooses, moves and copies nothing (game_builder_said, game/game.h). Under the builder the profile's
   settings/ is read alone by the confined game (docs/dev/reference/sandbox.md): the builder writes settings.toml (its channel's
   settings_write). The build's own choice stays in the game folder's file: compile_shaders=, which longshot-builder writes there
   (gpu/vk/vk_draw.cpp compile_all).

   On the Xbox (LONGSHOT_UWP) the app loads the game itself, with no builder and no channel: the file is settings/settings.toml
   in the app's LocalState, its folder made here. The app's rows come in the launcher.ini beside it (xbox/app/launcher.cpp;
   longshot-game settings_file::LAUNCHER_FILE). */
#include "hos_paths.h"   /* (first: windows.h, host/posix's on Linux) */
#include <stdio.h>
#include <string.h>
#include "options_path.h"
#include "../game/game.h"   /* (game_builder_said: the builder's choice) */
#ifdef LONGSHOT_UWP
#include "uwp_platform.h"   /* (hos_uwp->local_folder) */
#endif

void hos_log(const char *fmt, ...);   /* (hos.h; declared here so a test builds this file alone) */

static char file[HOS_PATH_CAP];
static int chosen;

void hos_options_choose(void) {
    if (chosen) return;
    chosen = 1;
#ifdef LONGSHOT_UWP
#ifdef _WIN32
#define SEP "\\"
#else
#define SEP "/"   /* (tests/test_options_path.py on Linux) */
#endif
    const char *local = hos_uwp ? hos_uwp->local_folder : NULL;
    const size_t n = local ? strlen(local) : 0;
    if (!n || n + sizeof(SEP "settings" SEP "settings.toml") > sizeof file) return;
    snprintf(file, sizeof file, "%s" SEP "settings", local);
    CreateDirectoryA(file, NULL);
    strcat(file, SEP "settings.toml");
#else
    if (game_builder_said("settings", file, sizeof file) <= 0) file[0] = 0;   /* (none said: every setting at its default) */
#endif
}

const char *hos_options_file(void) { return file; }

void hos_options_log(void) {
    static int done;
    if (done) return;
    done = 1;
    /* (where it is, for a report: longshot-builder share reads it from this line) */
    hos_log("options: the settings file is %s", file[0] ? file : "none (every setting at its default, nothing saved)");
}
