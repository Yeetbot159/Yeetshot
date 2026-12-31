// The two console modes, Series S and Series X: what the game is set to on each, how the builder runs on each, and how
// the app tells them apart. Portable C++ (no WinRT), so a PC test checks it (xbox/app/test).
//
// What the consoles give a UWP Game in Developer Mode (Microsoft's "System resources for UWP apps and games on Xbox", and
// reports from developers for the Series X's larger figure; the probe measures the real one, xbox/README.md):
//
//                  Series S                           Series X
//   CPU            8 Zen 2 cores, 3.4 GHz with SMT    8 Zen 2 cores, 3.66 GHz with SMT
//   for a Game     4 cores of its own, 2 shared       the same
//   GPU            RDNA 2, 20 CUs, 4 TFLOPS           RDNA 2, 52 CUs, 12.15 TFLOPS
//   memory         10 GB, 224 GB/s                    16 GB, 560 GB/s
//   for a Game     about 5 GB, CPU and GPU together   about 8 GB reported (5 GB documented)
//   Direct3D 12    feature level 11.0, shader model 6.4 at most, on both
//   aimed at       1440p (Microsoft's advice)         4K
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace longshot_xbox {

enum class Model { unknown, series_s, series_x, series_x_devkit, xbox_one };

// GetGamingDeviceModelInformation's deviceId (gamingdeviceinformation.h), as reported since the April 2022 recovery.
constexpr uint32_t kDeviceSeriesS = 0x1D27FABB;
constexpr uint32_t kDeviceSeriesX = 0x2F7A3DFF;
constexpr uint32_t kDeviceSeriesXDevkit = 0xDE8A5661;

Model model_from_device_id(bool microsoft, uint32_t device_id);   // (vendorId GAMING_DEVICE_VENDOR_ID_MICROSOFT)
const char* model_name(Model m);

enum class Mode { automatic, series_s, series_x };
const char* mode_key(Mode m);   // (launcher.ini's mode=)
Mode mode_from_key(const std::string& key);

struct Profile {
    const char* key;            // "series_s", "series_x"
    const char* name;           // "Series S"
    const char* summary;        // one line for the launcher
    uint32_t memory_mb;         // what a Game is expected to get, CPU and GPU together
    uint32_t renderer_memory_mb; // maximum VMA allocation budget for this profile
    unsigned compile_jobs;      // files the on-console builder compiles at once (0.8-1.7 GB each)
    std::vector<std::pair<std::string, std::string>> options;   // the game's settings the mode sets (game_settings)
    std::vector<std::pair<std::string, std::string>> env;       // environment for the game's start
};

const Profile& series_s();
const Profile& series_x();
// The mode the player chose; Auto picks by the console, and an unknown console gets the Series S's (the safer one).
const Profile& profile_for(Mode mode, Model console);
uint32_t renderer_memory_cap_mb(const Profile& profile, uint64_t expected_limit_bytes);
// What to tell a player whose console gives the app the memory of an App (about 1 GB) and not of a Game (about 5 GB): "" when it is
// enough, or not known. The two limits are the one now and the one the console expects to give (it can begin lower and grow)
std::string app_type_note(uint64_t limit_bytes, uint64_t expected_limit_bytes);

// The text of the game's settings/launcher.ini (longshot-game settings_file::LAUNCHER_FILE): the profile's lines, the
// Output resolution row, and the Game language, Performance overlay, Upscaler and Frame generation rows' (settings.h; no line for an empty one: as set in the
// game). The game sets a line over its own settings.toml only when it is another than at its last start, so
// what the player chose in the game's menu stays until they change the mode here.
std::string game_settings(const Profile& p, const std::string& output_res, const std::string& game_language = {},
                          const std::string& overlay = {}, const std::string& upscaler = {}, const std::string& frame_generation = {});
// "640x360": what the profile draws the 3D at with that output size ("": the game chooses).
std::string scene_size(const Profile& p, const std::string& output_res);
// settings.toml without the game's record of those lines, so its next start sets each of them again (Reset defaults, Recommended).
std::string forget_game_settings(const std::string& toml);

// Hours the on-console build is expected to take: the PC's known build time scaled by the CPU benchmark (bench.h) and
// by the files compiled at once. pc_minutes and pc_bench_all_ms are a PC's, console_bench_one_ms the console's.
double build_hours(double pc_minutes, double pc_bench_all_ms, unsigned pc_threads, double console_bench_one_ms, unsigned jobs);

}  // namespace longshot_xbox
