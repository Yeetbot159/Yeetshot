// launcher.ini, the launcher's own settings in LocalState: the mode and the renderer the player chose, and the game
// folders the scan found (so the rows show them on relaunch). Portable (no WinRT), so a PC test reads back what the
// launcher saves (xbox/app/test/test_app.cpp).
#pragma once
#include <string>
#include <vector>

#include "modules.h"
#include "profiles.h"

namespace longshot_xbox {

struct AppSettings {
    Mode mode = Mode::automatic;
    modules::Renderer renderer = modules::Renderer::vulkan_dozen;
    std::string romfs;        // (the ROMFS folder as saved; empty until one is chosen)
    std::string exefs;
    std::string legacy_game;  // (launcher.ini's old game= line: one folder whose romfs/ and exefs/ were used)
    std::string build_storage = "external";  // "external": the ROMFS drive (USB); "internal": the app's local storage (console internal drive)
    std::string log_storage = "external";    // "external": Longshot\ on the ROMFS drive (USB); "internal": Longshot\ in the app's local storage

    // The game's own settings the launcher offers too; empty: as set in the game, and nothing is written for them (profiles.h
    // game_settings). Reset defaults leaves them.
    std::string game_language;   // (a code of game_languages(): "fr", "pt-BR")
    std::string launcher_language;   // (this launcher's own, not the game's: a code of kLauncherLanguages; empty: the console's. launcher_words.h)
    std::string overlay;         // ("off", "fps" the FPS counter, "full" with the CPU, GPU, RAM and VRAM lines)
    std::string upscaler;        // ("fsr1" the game's own row, which AMD FSR 1 draws on D3D12, "fsr31" AMD FSR 3.1)
    std::string frame_generation;   // ("off", "on": AMD FSR 3.1's, a made frame between each two of the game's, on D3D12)

    // Extended Xbox graphics & memory tuning (defaults match the verified <5 GB Series S/X Dev Mode profile).
    std::string output_res = "1280x720";
    int shadow_res = 1024;
    int rt_pool_mb = 0;        // 0: the host scales the game's render-target pool with the output (512 at 2560x1440, more at 4K); 305 is the value that crashes Castle Town's guard-house conversation/camera
    int vram_budget_mb = 0;    // 0: the DXGI budget (and RX_D3D12_HARD_LIMIT_MB) decides
    int tex_budget_mb = 512;
    int max_rt_dim = 1024;
    int max_vol_dim = 128;
    int max_vol_depth = 0;
    int hard_limit_mb = 5024;  // RX_D3D12_HARD_LIMIT_MB: the governor trims at limit-400/-150/limit (Xbox dev mode max 5,024 MB)
    bool skip_title = false;
    bool skip_movies = false;  // (the Rumble row, OFF: the vibration thread is not started. The key is the older launchers')
    bool reclaim_zero = true;
    bool split_sparse = true;
    bool ground_tiles = false;       // RX_D3D12_DRAWN_WRITE_BACK (a test: not confirmed on a console)
    bool occlusion_queries = false;  // RX_D3D12_OCC_QUERIES (a test: objects may vanish; not confirmed on a console)
    bool vram_log = false;
};

// The game's languages (romfs/Mals), by the code its Game language setting is kept as, and as the row shows them: English names, which
// the launcher's font has whatever the console's language. The first is "": as set in the game.
struct Language {
    const char *code, *name;
};
const std::vector<Language>& game_languages();
const char* language_name(const std::string& code);
// "off" ... as the Performance overlay row shows it
const char* overlay_name(const std::string& overlay);
// "fsr1" ... as the Upscaler row shows it
const char* upscaler_name(const std::string& upscaler);
// "off" ... as the Frame generation row shows it
const char* frame_generation_name(const std::string& frame_generation);

// Reset only the tuning fields back to the verified <5 GB Series S profile (preserving mode, renderer, and folders).
void reset_tuning_defaults(AppSettings& s);

// The configuration that runs best, which a new install starts with (the Recommended row): the tuning's defaults, the lightest upscaler
// and no frame generation. The player's own choices stay: folders, mode, language, overlay, Rumble, Skip title and the log.
void recommend(AppSettings& s);

// The game's threads that are not started, by name (HOS_SKIP_THREAD_NAMES), with either renderer: the vibration thread with Rumble OFF.
// "": all of them are
const char* skipped_threads(const AppSettings& s);

// What launcher.ini's lines say. A mode or renderer line it does not know is the default; a legacy game= line fills the
// folders it named when they are not there themselves (as launcher.ini's older versions wrote it).
AppSettings parse_settings(const std::string& ini);

// launcher.ini's text: mode=, renderer=, romfs= and exefs=, in that order (each line ending in "\n"),
// followed by any extended tuning lines that differ from the defaults.
std::string format_settings(const AppSettings& s);

}  // namespace longshot_xbox
