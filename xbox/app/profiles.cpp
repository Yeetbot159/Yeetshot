#include "profiles.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <sstream>

namespace longshot_xbox {

Model model_from_device_id(bool microsoft, uint32_t device_id) {
    if (!microsoft) return Model::unknown;
    switch (device_id) {
    case kDeviceSeriesS: return Model::series_s;
    case kDeviceSeriesX: return Model::series_x;
    case kDeviceSeriesXDevkit: return Model::series_x_devkit;
    case 0x768BAE26: case 0x2A7361D9: case 0x5AD617C7: case 0x10F7CDE3: return Model::xbox_one;   // (One, One S, One X, its dev kit)
    default: return Model::unknown;
    }
}

const char* model_name(Model m) {
    switch (m) {
    case Model::series_s: return "Xbox Series S";
    case Model::series_x: return "Xbox Series X";
    case Model::series_x_devkit: return "Xbox Series X dev kit";
    case Model::xbox_one: return "Xbox One family";
    default: return "unknown console";
    }
}

const char* mode_key(Mode m) {
    return m == Mode::series_s ? "series_s" : m == Mode::series_x ? "series_x" : "auto";
}

Mode mode_from_key(const std::string& key) {
    if (key == "series_s") return Mode::series_s;
    if (key == "series_x") return Mode::series_x;
    return Mode::automatic;
}

// (quality_preset: 1 Minimum (4GB), 2 Low (6GB), and the rows such a preset sets when it is chosen in the menu (longshot-game
// engine_rules::PRESETS), as the game sets the lines alone: but not Minimum's handheld size (the Output resolution row says it), nor
// its filter and sharpening (Auto's plain window scale, the lightest). anisotropic_filtering 0 is the game's own, as before the
// renderer read the row: the menu's default, 16x, takes GPU time. resolution 4 is 50 %, 640x360 of 1280x720, for a playable
// frame rate. frame_rate_cap 0 is 60, the safe one;
// RX_VK_AUTO_PRESET=0: a first start's own choice for "this PC" would take the preset's place;
// RX_VK_MEMORY_MB limits VMA allocations across all heaps, leaving room for the game and host; RX_VK_VRAM_MB is the texture
// budget; RX_VK_MIRROR_MB caps imported-pool mirrors separately against the app's shared-memory limit;
// RX_VK_IMAGE_PREALLOC=0 drops the start-up's image pool, which on a PC took GPU memory the console does not have,
// xbox/README.md "Memory on a PC")
const Profile& series_s() {
    static const Profile p{
        "series_s",
        "Series S",
        "Minimum preset, 60 fps, <5 GB Series S shared RAM+VRAM target; one build job",
        5120,
        2048,
        1,
        {{"quality_preset", "1"}, {"resolution", "4"}, {"upscaling", "0"}, {"sharpness", "30"}, {"frame_pacing", "1"},
         {"game_speed", "1"}, {"memory_budget", "1"}, {"frame_rate_cap", "0"}, {"handheld_profile", "0"},
         {"anisotropic_filtering", "0"}},
        {{"RX_VK_VRAM_MB", "768"}, {"RX_VK_MIRROR_MB", "256"}, {"RX_VK_IMAGE_PREALLOC", "0"},
         {"RX_VK_AUTO_PRESET", "0"},
         {"RX_VK_WORKERS", "1"}, {"RX_VK_LOAD_WORKERS", "1"}},
    };
    return p;
}

const Profile& series_x() {
    static const Profile p{
        "series_x",
        "Series X",
        "Low preset, 60 fps, up to 4 GB renderer cap, 1.5 GB textures, 512 MB mirrors; two build jobs",
        8192,
        4096,
        2,
        {{"quality_preset", "2"}, {"resolution", "2"}, {"upscaling", "2"}, {"sharpness", "30"}, {"frame_pacing", "1"},
         {"game_speed", "1"}, {"memory_budget", "2"}, {"frame_rate_cap", "0"}, {"handheld_profile", "0"},
         {"anisotropic_filtering", "0"}},
        {{"RX_VK_VRAM_MB", "1536"}, {"RX_VK_MIRROR_MB", "512"}, {"RX_VK_IMAGE_PREALLOC", "0"},
         {"RX_VK_AUTO_PRESET", "0"},
         {"RX_VK_WORKERS", "2"}, {"RX_VK_LOAD_WORKERS", "2"}},
    };
    return p;
}

const Profile& profile_for(Mode mode, Model console) {
    if (mode == Mode::series_s) return series_s();
    if (mode == Mode::series_x) return series_x();
    return console == Model::series_x || console == Model::series_x_devkit ? series_x() : series_s();
}

uint32_t renderer_memory_cap_mb(const Profile& profile, uint64_t expected_limit_bytes) {
    constexpr uint64_t kMB = 1ull << 20;
    const uint32_t fallback = std::min(profile.renderer_memory_mb, 2048u);
    if (!expected_limit_bytes) return fallback;
    const uint64_t half_expected_mb = std::max<uint64_t>(1, expected_limit_bytes / kMB / 2);
    return static_cast<uint32_t>(std::min<uint64_t>(profile.renderer_memory_mb, half_expected_mb));
}

std::string app_type_note(uint64_t limit_bytes, uint64_t expected_limit_bytes) {
    const uint64_t most = std::max(limit_bytes, expected_limit_bytes);
    if (!most || most >= (4ull << 30)) return {};
    return "The console gives YeetShot only " + std::to_string(most >> 20) + " MB, too little for the game: it runs as an App. In Dev Home "
           "select YeetShot, press View, choose View details and set App type to Game, then start it again.";
}

std::string game_settings(const Profile& p, const std::string& output_res, const std::string& game_language, const std::string& overlay,
                          const std::string& upscaler, const std::string& frame_generation) {
    std::string out;
    for (const auto& [key, value] : p.options) out += key + "=" + value + "\n";
    out += "output_res=" + output_res + "\n";
    // (the keys of the system mods' settings: system/interface's Game language, system/fps-counter's two)
    if (!game_language.empty()) out += "game_language=" + game_language + "\n";
    if (!overlay.empty())
        out += std::string("fps_counter=") + (overlay == "off" ? "0" : "1") + "\nfps_counter_load=" + (overlay == "full" ? "1" : "0") + "\n";
    if (!upscaler.empty()) out += std::string("dlss=") + (upscaler == "fsr31" ? "3" : "0") + "\n";   // (the Upscaler row: upscaler_rows.h)
    if (!frame_generation.empty()) out += std::string("frame_generation=") + (frame_generation == "on" ? "2" : "0") + "\n";   // (Fixed, 2x)
    return out;
}

std::string scene_size(const Profile& p, const std::string& output_res) {
    // (the shares of system/graphics' Render resolution row, by its values; 0: the game's own choice from frame to frame)
    static constexpr int kShares[] = {0, 100, 75, 67, 50, 58, 33, 42, 83, 92};
    unsigned w = 0, h = 0, at = 0;
    for (const auto& [key, value] : p.options)
        if (key == "resolution") at = unsigned(std::strtoul(value.c_str(), nullptr, 10));
    if (at >= std::size(kShares) || !kShares[at] || std::sscanf(output_res.c_str(), "%ux%u", &w, &h) != 2) return {};
    // (67 % is two thirds, as the renderer draws it; its sizes are even)
    const auto of = [&](unsigned side) { return kShares[at] == 67 ? (side * 2 / 3 + 1) & ~1u : (side * kShares[at] / 100 + 1) & ~1u; };
    return std::to_string(of(w)) + "x" + std::to_string(of(h));
}

std::string forget_game_settings(const std::string& toml) {
    std::string out, line;
    std::istringstream in(toml);
    while (std::getline(in, line)) {
        const size_t key = line.find_first_not_of(" \t");
        if (key != std::string::npos && line.compare(key, 13, "launcher_read") == 0) {
            const size_t next = line.find_first_not_of(" \t", key + 13);
            if (next != std::string::npos && line[next] == '=') continue;
        }
        out += line + "\n";
    }
    return out;
}

double build_hours(double pc_minutes, double pc_bench_all_ms, unsigned pc_threads, double console_bench_one_ms, unsigned jobs) {
    if (pc_minutes <= 0 || pc_bench_all_ms <= 0 || pc_threads == 0 || console_bench_one_ms <= 0 || jobs == 0) return 0;
    // (the PC compiled with every thread: its work in "one-thread benchmark units" is minutes * threads / its time per
    // thread when all ran; the console does that work jobs at a time, each at its one-thread speed)
    const double pc_work = pc_minutes * pc_threads / pc_bench_all_ms;
    return pc_work * console_bench_one_ms / jobs / 60.0;
}

}  // namespace longshot_xbox
