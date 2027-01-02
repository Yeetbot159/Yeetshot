#include "settings.h"

#include "launcher_words.h"

#include <cstdlib>
#include <sstream>

namespace longshot_xbox {

namespace {

// (the legacy game= line's folder and its romfs/ or exefs/ child. The line is written by older launchers from a Windows
// path, so it is joined as one: the UTF-8 bytes are kept as they are, and no filesystem call is needed)
std::string child(const std::string& folder, const char* name) {
    std::string out = folder;
    if (!out.empty() && out.back() != '\\' && out.back() != '/') out += '\\';
    return out + name;
}

int parse_int_clamped(const std::string& s, int fallback, int lo, int hi) {
    if (s.empty()) return fallback;
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || v < lo || v > hi) return fallback;
    return int(v);
}

bool parse_bool(const std::string& s, bool fallback) {
    if (s == "1" || s == "true" || s == "on") return true;
    if (s == "0" || s == "false" || s == "off") return false;
    return fallback;
}

}  // namespace

const std::vector<Language>& game_languages() {
    static const std::vector<Language> all = {
        {"", "As set in the game"},      {"en-US", "English (US)"},       {"en-GB", "English (UK)"},
        {"fr", "French (France)"},       {"fr-CA", "French (Canada)"},    {"de", "German"},
        {"it", "Italian"},               {"es", "Spanish (Spain)"},       {"es-419", "Spanish (Latin America)"},
        {"pt-BR", "Portuguese (Brazil)"}, {"nl", "Dutch"},                {"pl", "Polish"},
        {"ru", "Russian"},               {"ja", "Japanese"},              {"ko", "Korean"},
        {"zh-Hans", "Chinese (Simplified)"}, {"zh-Hant", "Chinese (Traditional)"},
    };
    return all;
}

const char* language_name(const std::string& code) {
    for (const Language& l : game_languages())
        if (code == l.code) return l.name;
    return game_languages().front().name;
}

const char* overlay_name(const std::string& overlay) {
    return overlay == "off" ? "Off" : overlay == "fps" ? "FPS" : overlay == "full" ? "FPS, CPU, GPU, RAM, VRAM" : "As set in the game";
}

const char* upscaler_name(const std::string& upscaler) {
    return upscaler == "fsr1" ? "AMD FSR 1" : upscaler == "fsr31" ? "AMD FSR 3.1" : "As set in the game";
}

const char* frame_generation_name(const std::string& frame_generation) {
    return frame_generation == "off" ? "Off" : frame_generation == "on" ? "On (AMD FSR 3.1)" : "As set in the game";
}

void reset_tuning_defaults(AppSettings& s) {
    const AppSettings d;
    s.output_res = d.output_res;
    s.shadow_res = d.shadow_res;
    s.rt_pool_mb = d.rt_pool_mb;
    s.vram_budget_mb = d.vram_budget_mb;
    s.tex_budget_mb = d.tex_budget_mb;
    s.max_rt_dim = d.max_rt_dim;
    s.max_vol_dim = d.max_vol_dim;
    s.max_vol_depth = d.max_vol_depth;
    s.hard_limit_mb = d.hard_limit_mb;
    s.skip_title = d.skip_title;
    s.skip_movies = d.skip_movies;
    s.reclaim_zero = d.reclaim_zero;
    s.split_sparse = d.split_sparse;
    s.occlusion_queries = d.occlusion_queries;
    s.ground_tiles = d.ground_tiles;
    s.vram_log = d.vram_log;
}

void recommend(AppSettings& s) {
    const bool title = s.skip_title, movies = s.skip_movies, log = s.vram_log;
    reset_tuning_defaults(s);
    s.skip_title = title, s.skip_movies = movies, s.vram_log = log;
    s.upscaler = "fsr1", s.frame_generation = "off";
}

const char* skipped_threads(const AppSettings& s) { return s.skip_movies ? "VibrationThread" : ""; }

AppSettings parse_settings(const std::string& ini) {
    AppSettings s;
    std::istringstream in(ini);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("mode=", 0) == 0) s.mode = mode_from_key(line.substr(5));
        else if (line.rfind("renderer=", 0) == 0) s.renderer = modules::renderer_from_settings_key(line.substr(9));
        else if (line.rfind("romfs=", 0) == 0) s.romfs = line.substr(6);
        else if (line.rfind("exefs=", 0) == 0) s.exefs = line.substr(6);
        else if (line.rfind("game=", 0) == 0) s.legacy_game = line.substr(5);
        else if (line.rfind("build_storage=", 0) == 0) {
            const std::string v = line.substr(14);
            if (v == "internal" || v == "external") s.build_storage = v;
        }
        else if (line.rfind("log_storage=", 0) == 0) {
            const std::string v = line.substr(12);
            if (v == "internal" || v == "external") s.log_storage = v;
        }
        else if (line.rfind("game_language=", 0) == 0) {
            for (const Language& l : game_languages())
                if (line.substr(14) == l.code) s.game_language = l.code;
        }
        else if (line.rfind("launcher_language=", 0) == 0) {
            for (const LauncherLanguage& l : kLauncherLanguages)
                if (line.substr(18) == l.code) s.launcher_language = l.code;
        }
        else if (line.rfind("overlay=", 0) == 0) {
            const std::string v = line.substr(8);
            if (v == "off" || v == "fps" || v == "full") s.overlay = v;
        }
        else if (line.rfind("upscaler=", 0) == 0) {
            const std::string v = line.substr(9);
            if (v == "fsr1" || v == "fsr31") s.upscaler = v;
        }
        else if (line.rfind("frame_generation=", 0) == 0) {
            const std::string v = line.substr(17);
            if (v == "off" || v == "on") s.frame_generation = v;
        }
        else if (line.rfind("output_res=", 0) == 0) {
            const std::string v = line.substr(11);
            if (v == "1280x720" || v == "1536x864" || v == "1920x1080" || v == "2048x1152") s.output_res = v;
        }
        else if (line.rfind("shadow_res=", 0) == 0) s.shadow_res = parse_int_clamped(line.substr(11), s.shadow_res, 512, 2048);
        else if (line.rfind("rt_pool_mb=", 0) == 0) s.rt_pool_mb = parse_int_clamped(line.substr(11), s.rt_pool_mb, 0, 2048);
        else if (line.rfind("vram_budget_mb=", 0) == 0) s.vram_budget_mb = parse_int_clamped(line.substr(15), s.vram_budget_mb, 0, 2048);
        else if (line.rfind("tex_budget_mb=", 0) == 0) s.tex_budget_mb = parse_int_clamped(line.substr(14), s.tex_budget_mb, 16, 1024);
        else if (line.rfind("max_rt_dim=", 0) == 0) s.max_rt_dim = parse_int_clamped(line.substr(11), s.max_rt_dim, 1024, 4096);
        else if (line.rfind("max_vol_dim=", 0) == 0) s.max_vol_dim = parse_int_clamped(line.substr(12), s.max_vol_dim, 64, 512);
        else if (line.rfind("max_vol_depth=", 0) == 0) s.max_vol_depth = parse_int_clamped(line.substr(14), s.max_vol_depth, 0, 96);
        else if (line.rfind("hard_limit_mb=", 0) == 0) s.hard_limit_mb = parse_int_clamped(line.substr(14), s.hard_limit_mb, 4000, 8192);
        else if (line.rfind("skip_title=", 0) == 0) s.skip_title = parse_bool(line.substr(11), s.skip_title);
        else if (line.rfind("skip_movies=", 0) == 0) s.skip_movies = parse_bool(line.substr(12), s.skip_movies);
        else if (line.rfind("reclaim_zero=", 0) == 0) s.reclaim_zero = parse_bool(line.substr(13), s.reclaim_zero);
        else if (line.rfind("split_sparse=", 0) == 0) s.split_sparse = parse_bool(line.substr(13), s.split_sparse);
        else if (line.rfind("ground_tiles=", 0) == 0) s.ground_tiles = parse_bool(line.substr(13), s.ground_tiles);
        else if (line.rfind("occlusion_queries=", 0) == 0) s.occlusion_queries = parse_bool(line.substr(18), s.occlusion_queries);
        else if (line.rfind("vram_log=", 0) == 0) s.vram_log = parse_bool(line.substr(9), s.vram_log);
    }
    if (s.romfs.empty() && !s.legacy_game.empty()) s.romfs = child(s.legacy_game, "romfs");
    if (s.exefs.empty() && !s.legacy_game.empty()) s.exefs = child(s.legacy_game, "exefs");
    return s;
}

std::string format_settings(const AppSettings& s) {
    const AppSettings d;
    std::string out = std::string("mode=") + mode_key(s.mode) + "\nrenderer=" + modules::renderer_settings_key(s.renderer) +
                      "\nromfs=" + s.romfs + "\nexefs=" + s.exefs + "\n";
    if (s.output_res != d.output_res) out += "output_res=" + s.output_res + "\n";
    if (s.shadow_res != d.shadow_res) out += "shadow_res=" + std::to_string(s.shadow_res) + "\n";
    if (s.rt_pool_mb != d.rt_pool_mb) out += "rt_pool_mb=" + std::to_string(s.rt_pool_mb) + "\n";
    if (s.vram_budget_mb != d.vram_budget_mb) out += "vram_budget_mb=" + std::to_string(s.vram_budget_mb) + "\n";
    if (s.tex_budget_mb != d.tex_budget_mb) out += "tex_budget_mb=" + std::to_string(s.tex_budget_mb) + "\n";
    if (s.max_rt_dim != d.max_rt_dim) out += "max_rt_dim=" + std::to_string(s.max_rt_dim) + "\n";
    if (s.max_vol_dim != d.max_vol_dim) out += "max_vol_dim=" + std::to_string(s.max_vol_dim) + "\n";
    if (s.max_vol_depth != d.max_vol_depth) out += "max_vol_depth=" + std::to_string(s.max_vol_depth) + "\n";
    if (s.hard_limit_mb != d.hard_limit_mb) out += "hard_limit_mb=" + std::to_string(s.hard_limit_mb) + "\n";
    if (s.skip_title != d.skip_title) out += std::string("skip_title=") + (s.skip_title ? "1\n" : "0\n");
    if (s.skip_movies != d.skip_movies) out += std::string("skip_movies=") + (s.skip_movies ? "1\n" : "0\n");
    if (s.reclaim_zero != d.reclaim_zero) out += std::string("reclaim_zero=") + (s.reclaim_zero ? "1\n" : "0\n");
    if (s.split_sparse != d.split_sparse) out += std::string("split_sparse=") + (s.split_sparse ? "1\n" : "0\n");
    if (s.ground_tiles != d.ground_tiles) out += std::string("ground_tiles=") + (s.ground_tiles ? "1\n" : "0\n");
    if (s.occlusion_queries != d.occlusion_queries) out += std::string("occlusion_queries=") + (s.occlusion_queries ? "1\n" : "0\n");
    if (s.vram_log != d.vram_log) out += std::string("vram_log=") + (s.vram_log ? "1\n" : "0\n");
    if (!s.game_language.empty()) out += "game_language=" + s.game_language + "\n";
    if (!s.launcher_language.empty()) out += "launcher_language=" + s.launcher_language + "\n";
    if (!s.overlay.empty()) out += "overlay=" + s.overlay + "\n";
    if (!s.upscaler.empty()) out += "upscaler=" + s.upscaler + "\n";
    if (!s.frame_generation.empty()) out += "frame_generation=" + s.frame_generation + "\n";
    if (s.build_storage != d.build_storage) out += "build_storage=" + s.build_storage + "\n";
    if (s.log_storage != d.log_storage) out += "log_storage=" + s.log_storage + "\n";
    return out;
}

}  // namespace longshot_xbox
