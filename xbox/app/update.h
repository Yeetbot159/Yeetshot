// The Update row: whether a newer launcher is out, whether the game is whole and which version built it, and so what A does.
// A new launcher is installed from the Device Portal, never by the app itself: the portal registers it for the console's default
// account and the app runs as another, so an install from inside leaves two versions on the console, and it may open neither
// (seen by another app's author on a Series console: github.com/JulianDr14/jadyx, pull request 14).
// Portable (no WinRT): xbox/app/test/test_app.cpp.
#pragma once
#include <array>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "build_progress.h"

namespace longshot_xbox {

inline constexpr char kNewestRelease[] = "https://api.github.com/repos/Yeetbot159/Yeetshot/releases/latest";
inline constexpr char kReleasePage[] = "github.com/Yeetbot159/Yeetshot/releases";
inline constexpr char kDownload[] = "https://github.com/Yeetbot159/Yeetshot/releases/latest/download/Longshot.msix";
/// A nightly looks at the nightly, whose link stays the same while its files change, and a stable at the newest stable
inline constexpr char kNewestNightly[] = "https://api.github.com/repos/Yeetbot159/Yeetshot/releases/tags/xbox-nightly";
inline constexpr char kNightlyDownload[] = "https://github.com/Yeetbot159/Yeetshot/releases/download/xbox-nightly/Longshot.msix";
/// Those links as QR codes (version 4 and 5, level L, mask 7), a row each, its leftmost square the highest of its bits. The test reads
/// them back
inline constexpr std::array<uint64_t, 33> kDownloadQr = {
    0x1fcee637full, 0x105f79b41ull, 0x17512935dull, 0x17474635dull, 0x175e70f5dull, 0x10593b841ull, 0x1fd55557full,
    0x1f4db00ull,   0x1a65c2e76ull, 0xea9991c9ull,  0x4e1d2cd9ull,  0x1d9b96f13ull, 0x667b93c9ull,  0xfb40f17full,
    0xad3547caull,  0xc17bcc6aull,  0x5d04ed51ull,  0xb1758b8cull,  0x1dcc881bbull, 0x5314fb98ull,  0xfe972a2aull,
    0xe3d009c5ull,  0x196583409ull, 0xf34f2d3bull,  0x12d7889f0ull, 0x198bb11ull,   0x1fd2cd152ull, 0x104ccd910ull,
    0x174419df0ull, 0x175754e77ull, 0x174081fffull, 0x105528b70ull, 0x1fdfd29b2ull};
inline constexpr std::array<uint64_t, 37> kNightlyQr = {
    0x1fc44a267full, 0x105c183641ull, 0x175069045dull, 0x174990465dull, 0x175d0cab5dull, 0x10553f4b41ull, 0x1fd555557full,
    0x16bdf300ull, 0x1a6359be76ull, 0xbb11fedull, 0xcefe34595ull, 0xa2793b9cbull, 0x8e67bbbc1ull, 0xc9ef34921ull,
    0x4d6d1a0b9ull, 0x8322dca1aull, 0x1eddbbc3e5ull, 0x188dd8b457ull, 0x1d574848ebull, 0x1e1978b606ull, 0x105432bc51ull,
    0x90a599cc1ull, 0x12481b49efull, 0x1e3844ae80ull, 0x13dd0bccc3ull, 0x49f0f5949ull, 0x13d505ad5dull, 0xb2dffefa2ull,
    0x195ae9d1fcull, 0x1c197911ull, 0x1fdc954f57ull, 0x104688f115ull, 0x174373bdf3ull, 0x175b81993cull, 0x1747ca9b13ull,
    0x105bb49b10ull, 0x1fde4bbb3bull};
inline constexpr int qr_size(bool nightly) { return int(nightly ? kNightlyQr.size() : kDownloadQr.size()); }
inline bool qr_dark(bool nightly, int x, int y) {
    return (nightly ? kNightlyQr[size_t(y)] : kDownloadQr[size_t(y)]) >> (qr_size(nightly) - 1 - x) & 1;
}

/// "xbox-v4.0.45", "v4.0.45.0": its four numbers (those not there are 0). false: not a version
inline bool version_numbers(const std::string& s, std::array<unsigned, 4>& out) {
    out = {};
    size_t i = s.rfind('v');
    i = i == std::string::npos ? 0 : i + 1;
    for (size_t n = 0; n < 4; ++n) {
        if (i >= s.size() || !std::isdigit((unsigned char)s[i])) return false;
        for (; i < s.size() && std::isdigit((unsigned char)s[i]); ++i) {
            out[n] = out[n] * 10 + unsigned(s[i] - '0');
            if (out[n] > 65535) return false;   // (a package's numbers have 16 bits)
        }
        if (i == s.size()) return true;
        if (s[i++] != '.') return false;
    }
    return false;
}
inline bool newer(const std::string& a, const std::string& b) {
    std::array<unsigned, 4> x, y;
    return version_numbers(a, x) && version_numbers(b, y) && x > y;
}

/// A nightly's fourth number is its build's ("v4.5.2.221"), a stable's 0 (release.yml, "Read the version")
inline bool is_nightly(const std::string& version) {
    std::array<unsigned, 4> v;
    return version_numbers(version, v) && v[3];
}
/// What GitHub is asked by this version
inline const char* newest_url(const std::string& version) { return is_nightly(version) ? kNewestNightly : kNewestRelease; }

/// The newest release, from GitHub's answer: its version as the app writes its own ("v4.0.45.0"). ready: its Longshot.msix can be
/// downloaded (a release is out for the best part of an hour before its files are). "" for an answer that is not an Xbox release's
struct Release {
    std::string version;
    bool ready = false;
};
inline Release newest_release(const std::string& json) {
    const std::string tag = json_text(json, "tag_name");
    std::array<unsigned, 4> v;
    if (tag == "xbox-nightly") {   // (its tag stays: its title ends in its version, "(v4.5.2.221)", set once its files are there)
        const std::string title = json_text(json, "name");
        const size_t at = title.rfind("(v"), end = title.rfind(')');
        if (at == std::string::npos || end == std::string::npos || end < at || !version_numbers(title.substr(at + 1, end - at - 1), v)) return {};
    } else if (tag.rfind("xbox-v", 0) || !version_numbers(tag, v)) return {};
    Release r;
    r.version = "v" + std::to_string(v[0]) + "." + std::to_string(v[1]) + "." + std::to_string(v[2]) + "." + std::to_string(v[3]);
    // (the link of the file itself: GitHub names it once the file is there, and a release's text cannot hold this unescaped)
    r.ready = json.find("/releases/download/" + tag + "/Longshot.msix\"") != std::string::npos;
    return r;
}

/// Whether a module is all there: a Windows program names where its last part ends, and one cut short (a full drive, a drive pulled
/// out) is smaller than that
inline bool whole_module(const std::filesystem::path& file) {
    std::error_code ec;
    const uint64_t size = std::filesystem::file_size(file, ec);
    if (ec || size < 0x100) return false;
    std::ifstream f(file, std::ios::binary);
    std::vector<unsigned char> b(size_t(size < 4096 ? size : 4096));
    if (!f.read(reinterpret_cast<char*>(b.data()), std::streamsize(b.size()))) return false;
    auto u16 = [&](size_t at) { return at + 2 <= b.size() ? uint32_t(b[at] | b[at + 1] << 8) : 0u; };
    auto u32 = [&](size_t at) { return u16(at) | u16(at + 2) << 16; };
    const size_t pe = u32(0x3c);
    if (u16(0) != 0x5a4d || pe > b.size() - 24 || u32(pe) != 0x4550) return false;
    const unsigned sections = u16(pe + 6);
    const size_t table = pe + 24 + u16(pe + 20);
    if (!sections || table + size_t(sections) * 40 > b.size()) return false;
    for (unsigned i = 0; i < sections; ++i) {
        const size_t s = table + i * 40;
        if (uint64_t(u32(s + 16)) + u32(s + 20) > size) return false;
    }
    return true;
}

/// The game in a Build storage. none: no build has finished there; damaged: its file is cut short; old: whole, built by another
/// version of the app; current: whole, and this version's
enum class Game { none, damaged, old, current };
inline Game game_state(const std::filesystem::path& module, const std::string& built, const std::string& version) {
    std::error_code ec;
    if (!std::filesystem::exists(module, ec)) return Game::none;
    if (!whole_module(module)) return Game::damaged;
    return built == version ? Game::current : Game::old;
}

/// Whether the files a build compiled are still in its work folder: with them an update compiles only what is new
inline bool compiled_files_kept(const std::filesystem::path& work) {
    std::error_code ec;
    for (const auto& dir : {work / "store" / "compile" / "v1" / "objects", work / "build"}) {
        const std::filesystem::directory_iterator it(dir, ec);
        if (!ec && it != std::filesystem::directory_iterator()) return true;
    }
    return false;
}

/// What to say when a Build has too little room on its drive, "" when there is enough: the builder's own figures (doctor.rs, needs):
/// 3 GB of work for a first build and 2 GB for a later one, 0.6 GB for its tools, 1 GB for the game folder
inline std::string short_of_room(uint64_t free, bool compiled) {
    const uint64_t mb = 1 << 20, need = (compiled ? 3686 : 4710) * mb;
    if (free >= need) return {};
    auto gb = [&](uint64_t b) {
        const uint64_t tenths = b * 10 / (1024 * mb);
        return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " GB";
    };
    return "The Build storage has " + gb(free) + " free, and a build needs about " + gb(need) + ".";
}

/// What A on the Update row does. install: shows how to install the launcher that is out (the game after it: a build by this one would
/// be old at once); build: the game is not there, or not whole; game: builds what changed in it
enum class UpdateStep { install, build, game, nothing };
inline UpdateStep update_step(const std::string& version, const Release& newest, Game game) {
    if (newest.ready && newer(newest.version, version)) return UpdateStep::install;
    if (game == Game::none || game == Game::damaged) return UpdateStep::build;
    return game == Game::old ? UpdateStep::game : UpdateStep::nothing;
}

/// The Update row's text. asked: GitHub has answered since the app started
inline std::string update_row(const std::string& version, const Release& newest, bool asked, Game game, const std::string& built) {
    switch (update_step(version, newest, game)) {
    case UpdateStep::install: return "Launcher " + newest.version + " is out: A shows how to install it";
    case UpdateStep::build: return game == Game::none ? "No finished game yet: press Build" : "The game's file is damaged: press Build";
    case UpdateStep::game: return "Game from " + (built.empty() ? std::string("an older version") : built) + ": A updates it";
    case UpdateStep::nothing: break;
    }
    if (newer(newest.version, version)) return "Launcher " + newest.version + " is on its way: try again later";
    return asked ? "The launcher and the game are up to date" : "The game is up to date: A looks for a new launcher";
}

}  // namespace longshot_xbox
