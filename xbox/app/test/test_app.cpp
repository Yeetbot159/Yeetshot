// The launcher's portable parts on a PC: the console models, the two modes' settings and how they are written into
// longshot_options.ini, the build estimate, finding game folders on a drive (a temporary folder standing in for it),
// launcher.ini's settings round trip, and the renderer choice RX_D3D12.
#include <deque>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

// (windows.h's two macros, which launcher.cpp has: a std::max( in a header fails here, not after the 17 minutes before the package)
#undef min
#undef max
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))
#include "../build_progress.h"
#include "../crash_report.h"
#include "../game_files.h"
#include "../graphics_retry.h"
#include "../gamepad_keys.h"
#include "../last_run.h"
#include "../launcher_log.h"
#include "../memory_limit.h"
#include "../page_cover.h"
#include "../page_marks.h"
#include "../modules.h"
#include "../notes_layout.h"
#include "../optimise_progress.h"
#include "../prepare_progress.h"
#include "../profiles.h"
#include "../save_backup.h"
#include "../share_pipelines.h"
#include "../settings.h"
#include "../recorder_sound.h"
#include "../speakers.h"
#include "../update.h"
#include "../waited_call.h"
#include "../../../host/uwp/uwp_log.h"
#undef min
#undef max

namespace fs = std::filesystem;
namespace lx = longshot_xbox;

static int failures;

#define CHECK(cond, what)                                      \
    do {                                                       \
        bool ok_ = (cond);                                     \
        std::printf("%s: %s\n", ok_ ? "ok  " : "FAIL", what);  \
        if (!ok_) ++failures;                                  \
    } while (0)

static void touch(const fs::path& p, size_t bytes) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f << std::string(bytes, 'x');
}

static std::string profile_env(const lx::Profile& p, const std::string& name) {
    for (const auto& [key, value] : p.env)
        if (key == name) return value;
    return {};
}

// The text of a version 4 or 5, level L, mask 7 QR code without errors, read as a phone does: the squares in their zigzag, unmasked
static std::string read_qr(bool nightly) {
    const int n = lx::qr_size(nightly);
    auto fixed = [n](int x, int y) {   // (the three corners with the format beside them, the timing lines, the alignment square)
        return (x < 9 && y < 9) || (x >= n - 8 && y < 9) || (x < 9 && y >= n - 8) || x == 6 || y == 6 ||
               (x >= n - 9 && x <= n - 5 && y >= n - 9 && y <= n - 5);
    };
    std::vector<int> bits;
    bool up = true;
    for (int right = n - 1; right > 0; right -= 2, up = !up) {
        if (right == 6) --right;
        for (int i = 0; i < n; ++i)
            for (int x : {right, right - 1}) {
                const int y = up ? n - 1 - i : i;
                if (!fixed(x, y)) bits.push_back(int(lx::qr_dark(nightly, x, y)) ^ int(((x + y) % 2 + x * y % 3) % 2 == 0));
            }
    }
    auto take = [&, at = size_t(0)](int count) mutable {
        int v = 0;
        while (count--) v = v << 1 | (at < bits.size() ? bits[at] : 0), ++at;
        return v;
    };
    if (take(4) != 4) return "not bytes";
    std::string out(size_t(take(8)), ' ');
    for (char& c : out) c = char(take(8));
    return out;
}

// The saves' copies on the drive
static void test_save_backup() {
    const fs::path root = fs::temp_directory_path() / "longshot-saves", local = root / "app", drive = root / "usb";
    const fs::path backups = lx::save_backups_folder(drive), save = local / "save" / "0001" / "slot0.sav";
    fs::remove_all(root);
    auto write = [](const fs::path& p, const std::string& s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    auto read = [](const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), {});
    };
    auto count = [&] {
        size_t n = 0;
        std::error_code ec;
        for (fs::directory_iterator it(backups, ec), end; !ec && it != end; it.increment(ec)) ++n;
        return n;
    };
    CHECK(!lx::back_up_saves(local, backups, "2026-12-28 10-00-00").made && !fs::exists(backups) && lx::restore_saves(local, backups).empty(),
          "no saves and no copies: nothing is made or put back");
    write(save, "one");
    CHECK(lx::back_up_saves(local, backups, "2026-12-28 10-00-00").made && read(backups / "2026-12-28 10-00-00" / "0001" / "slot0.sav") == "one",
          "the saves are copied to the drive");
    CHECK(!lx::back_up_saves(local, backups, "2026-12-28 11-00-00").made && count() == 1, "not again while they are the same");
    write(save, "two");
    CHECK(lx::back_up_saves(local, backups, "2026-12-28 12-00-00").made && count() == 2, "but once they changed, the size the same or not");
    CHECK(lx::restore_saves(local, backups).empty() && read(save) == "two", "nothing is put back over a save");
    write(local / "save-work" / "0001.journal", "x");
    write(save, "half");
    const lx::SaveCopy half = lx::back_up_saves(local, backups, "2026-12-28 13-00-00");
    CHECK(!half.made && !half.why.empty() && count() == 2, "a save the game was still writing is not copied");
    fs::remove_all(local);
    fs::create_directories(local / "save" / "0001");
    fs::create_directories(backups / "2026-12-28 14-00-00");
    write(backups / "2026-12-28 15-00-00.part" / "0001" / "slot0.sav", "cut");
    write(backups / "my own" / "0001" / "slot0.sav", "mine");
    fs::create_directories(backups / fs::path(L"\x30bb\x30fc\x30d6"));   // (a name most code pages have not)
    CHECK(lx::restore_saves(local, backups) == "2026-12-28 12-00-00" && read(save) == "two",
          "an app with none gets the newest whole copy back, not an empty or unfinished one");
    for (int i = 10; i < 20; ++i) write(save, "n" + std::to_string(i)), lx::back_up_saves(local, backups, "2026-12-29 10-00-" + std::to_string(i), 3);
    CHECK(!fs::exists(backups / "2026-12-28 12-00-00") && fs::exists(backups / "2026-12-29 10-00-17") && !fs::exists(backups / "2026-12-29 10-00-16") &&
              read(backups / "2026-12-29 10-00-19" / "0001" / "slot0.sav") == "n19",
          "the newest ones are kept");
    CHECK(read(backups / "my own" / "0001" / "slot0.sav") == "mine", "and a folder of the player's own is left alone");
    write(save, "early");
    CHECK(lx::back_up_saves(local, backups, "2020-01-01 00-00-00", 3).made && fs::exists(backups / "2020-01-01 00-00-00"),
          "a copy made with the clock set back is not taken for the oldest and deleted");
    CHECK(lx::save_detail::copies(backups).size() == 3, "and no more than are to stay");
    fs::remove_all(root);
}

static void test_app_type() {
    const uint64_t gb = 1ull << 30;
    CHECK(lx::app_type_note(gb, gb).find("App type to Game") != std::string::npos && lx::app_type_note(gb, gb).find("1024 MB") != std::string::npos,
          "an app the console runs as an App is told what to set");
    CHECK(lx::app_type_note(5 * gb, 5 * gb).empty() && lx::app_type_note(2 * gb, 5 * gb).empty() && lx::app_type_note(0, 0).empty(),
          "not one that runs as a Game, whose limit may begin lower, nor when it is not known");
}

// The Update row: GitHub's answer, a module that is whole, and what A does
static void test_update() {
    CHECK(read_qr(false) == lx::kDownload && read_qr(true) == lx::kNightlyDownload, "the QR codes on the page are the newest packages' links");
    CHECK(lx::newer("v4.0.46.0", "v4.0.45.0") && lx::newer("v4.0.100.0", "v4.0.99.0") && lx::newer("xbox-v4.1", "v4.0.99.9"),
          "a later version is newer, by its numbers and not its letters");
    CHECK(!lx::newer("v4.0.45.0", "v4.0.45.0") && !lx::newer("xbox-v4.0.45", "v4.0.45.0") && !lx::newer("v4.0.44.0", "v4.0.45.0"),
          "the same version, however it is written, and an earlier one are not");
    CHECK(!lx::newer("", "v4.0.45.0") && !lx::newer("v4.0.46.0", "?") && !lx::newer("v4..6", "v1.0") && !lx::newer("v99999999999.0", "v1.0") &&
              !lx::newer("v4.0.46-rc1", "v1.0"),
          "what is no version is never newer");

    const std::string answer = R"({
  "url": "https://api.github.com/repos/Yeetbot159/Yeetshot/releases/1",
  "tag_name": "xbox-v4.0.46",
  "assets": [{"name": "Longshot.msix",
    "browser_download_url": "https://github.com/Yeetbot159/Yeetshot/releases/download/xbox-v4.0.46/Longshot.msix"}],
  "body": "text"})";
    const lx::Release out = lx::newest_release(answer);
    CHECK(out.version == "v4.0.46.0" && out.ready, "GitHub's answer: the version and that its package is there");
    const lx::Release early = lx::newest_release(
        R"({"tag_name":"xbox-v4.0.46","assets":[],"body":"see \"x/releases/download/xbox-v4.0.46/Longshot.msix\" \"tag_name\":\"xbox-v9.9\""})");
    CHECK(early.version == "v4.0.46.0" && !early.ready, "a release whose package is not made yet, whatever its text says");
    CHECK(lx::newest_release(R"({"tag_name":"pc-v9.0.0"})").version.empty() && lx::newest_release("").version.empty() &&
              lx::newest_release(R"({"message":"API rate limit exceeded"})").version.empty(),
          "another kind of release, no answer and a refusal are no version");

    // a nightly is told of the newest nightly, and a stable of the newest stable
    CHECK(lx::is_nightly("v4.5.1.220") && !lx::is_nightly("v4.5.2.0") && !lx::is_nightly("v4.5.2") && !lx::is_nightly(""), "a nightly by its fourth number");
    CHECK(lx::newest_url("v4.5.1.220") == std::string(lx::kNewestNightly) && lx::newest_url("v4.5.2.0") == std::string(lx::kNewestRelease) &&
              lx::newest_url("") == std::string(lx::kNewestRelease), "each asks about its own");
    const std::string nightly = R"j({"tag_name":"xbox-nightly","name":"Nightly, a test build (v4.5.2.221)","assets":[{"name":"Longshot.msix",
      "browser_download_url":"https://github.com/Yeetbot159/Yeetshot/releases/download/xbox-nightly/Longshot.msix"}],"body":"(v9.9.9.9)"})j";
    const lx::Release night = lx::newest_release(nightly);
    CHECK(night.version == "v4.5.2.221" && night.ready, "the nightly's version is its title's, as its tag names none");
    CHECK(lx::update_step("v4.5.1.220", night, lx::Game::current) == lx::UpdateStep::install &&
              lx::update_step("v4.5.2.221", night, lx::Game::current) == lx::UpdateStep::nothing, "an older nightly is told of it, and itself is not");
    CHECK(lx::newest_release(R"j({"tag_name":"xbox-nightly","name":"Nightly"})j").version.empty() &&
              lx::newest_release(R"j({"tag_name":"xbox-nightly","name":") (v"})j").version.empty() &&
              !lx::newest_release(R"j({"tag_name":"xbox-nightly","name":"Nightly (v4.5.2.221)","assets":[]})j").ready,
          "a title with no version, and a nightly whose package is being changed");

    const fs::path dir = fs::temp_directory_path() / "longshot-update", module = dir / "longshot_game.dll";
    fs::remove_all(dir);
    fs::create_directories(dir);
    // (a Windows program of one part, 0x400 to 0x600)
    std::string pe(0x600, '\0');
    pe[0] = 'M', pe[1] = 'Z', pe[0x3c] = '\x80';
    pe[0x80] = 'P', pe[0x81] = 'E', pe[0x86] = 1, pe[0x94] = '\xf0';
    const size_t part = 0x80 + 24 + 0xf0;
    pe[part + 17] = 2, pe[part + 21] = 4;
    auto write = [&](const std::string& s) { std::ofstream(module, std::ios::binary) << s; };
    const std::string now = "v4.0.46.0";
    CHECK(lx::game_state(module, "", now) == lx::Game::none, "no module: no game");
    write(pe);
    CHECK(lx::game_state(module, now, now) == lx::Game::current, "a whole module of this version");
    CHECK(lx::game_state(module, "v4.0.45.0", now) == lx::Game::old && lx::game_state(module, "", now) == lx::Game::old,
          "a whole one of another version, or from before builds wrote theirs");
    write(pe.substr(0, 0x5ff));
    CHECK(lx::game_state(module, now, now) == lx::Game::damaged, "one that is cut short is not whole, whoever built it");
    bool all = true;
    for (size_t n : {0, 1, 0xff, 0x100, 0x180}) {
        write(pe.substr(0, n));
        all &= !lx::whole_module(module);
    }
    std::string far = pe;
    far[0x3c] = far[0x3d] = far[0x3e] = far[0x3f] = '\xff';
    write(far), all &= !lx::whole_module(module);
    write(std::string(0x600, 'x')), all &= !lx::whole_module(module);
    CHECK(all, "nor one whose head is cut or is no program's");

    const fs::path work = dir / "work";
    CHECK(!lx::compiled_files_kept(work), "no work folder: everything is compiled");
    fs::create_directories(work / "build");
    CHECK(!lx::compiled_files_kept(work), "nor with an empty one");
    touch(work / "build" / "a.o", 1);
    CHECK(lx::compiled_files_kept(work), "the last build's files are there: only what is new is");
    fs::remove_all(dir);

    const uint64_t gb = 1ull << 30;
    CHECK(lx::short_of_room(5 * gb, false).empty() && lx::short_of_room(4 * gb, true).empty(), "room enough for a first build, and for a later one");
    CHECK(lx::short_of_room(4 * gb, false).find("4.0 GB free") != std::string::npos && lx::short_of_room(4 * gb, false).find("4.5 GB") != std::string::npos &&
              !lx::short_of_room(3 * gb, true).empty() && !lx::short_of_room(0, true).empty(),
          "too little is said, with what there is and what it takes");
    {
        lx::Twice stop;
        CHECK(!stop.press(1000, 8000) && stop.press(9000, 8000), "a second press soon after the first counts");
        CHECK(!stop.press(9100, 8000), "the next is a first one again");
        CHECK(!stop.press(20000, 8000) && stop.press(20001, 8000), "and so is one that comes too late");
        lx::Twice start;
        CHECK(!start.press(0, 8000) && start.press(0, 8000), "also as the console starts");
    }

    using lx::Game;
    using lx::UpdateStep;
    const std::string old = "v4.0.45.0";
    CHECK(lx::update_step(old, out, Game::old) == UpdateStep::install && lx::update_step(old, out, Game::none) == UpdateStep::install,
          "a newer launcher comes first: a game built by this one would be old at once");
    CHECK(lx::update_step(old, early, Game::old) == UpdateStep::game && lx::update_step(now, out, Game::old) == UpdateStep::game &&
              lx::update_step(old, {}, Game::old) == UpdateStep::game,
          "else the game, also when the package is not there yet or GitHub does not answer");
    CHECK(lx::update_step(now, out, Game::none) == UpdateStep::build && lx::update_step(now, out, Game::damaged) == UpdateStep::build,
          "a game that was never finished, or is damaged, takes a Build and not an update");
    CHECK(lx::update_step(now, out, Game::current) == UpdateStep::nothing, "and nothing when all is new");
    CHECK(lx::update_row(old, out, true, Game::current, old).find("v4.0.46.0 is out") != std::string::npos &&
              lx::update_row(old, early, true, Game::current, old).find("on its way") != std::string::npos &&
              lx::update_row(now, out, true, Game::old, old).find(old) != std::string::npos &&
              lx::update_row(now, {}, false, Game::current, now).find("launcher and") == std::string::npos,
          "the row says each, and does not call a launcher new it has not asked about");
}

// The controller by the window's key events, until Windows.Gaming.Input shows a press (gamepad_keys.h)
static void test_gamepad_keys() {
    uint8_t keys[256] = {};
    auto one = [&](unsigned vk) {
        std::fill(std::begin(keys), std::end(keys), uint8_t(0));
        keys[vk] = 1;
        return lx::gamepad_from_keys(keys);
    };
    const struct { unsigned vk; uint32_t button; const char* what; } buttons[] = {
        {0xC3, 0x1000, "A"}, {0xC4, 0x2000, "B"}, {0xC5, 0x4000, "X"}, {0xC6, 0x8000, "Y"}, {0xC7, 0x0200, "right shoulder"},
        {0xC8, 0x0100, "left shoulder"}, {0xCB, 0x0001, "up"}, {0xCC, 0x0002, "down"}, {0xCD, 0x0004, "left"},
        {0xCE, 0x0008, "right"}, {0xCF, 0x0010, "Menu"}, {0xD0, 0x0020, "View"}, {0xD1, 0x0040, "left stick pressed"},
        {0xD2, 0x0080, "right stick pressed"}};
    for (const auto& b : buttons) CHECK(one(b.vk).buttons == b.button, b.what);
    CHECK(one(0xC9).left_trigger == 255 && one(0xCA).right_trigger == 255, "the triggers");
    CHECK(one(0xD3).thumb_ly > 0 && one(0xD4).thumb_ly < 0 && one(0xD5).thumb_lx > 0 && one(0xD6).thumb_lx < 0, "the left stick");
    CHECK(one(0xD7).thumb_ry > 0 && one(0xD8).thumb_ry < 0 && one(0xD9).thumb_rx > 0 && one(0xDA).thumb_rx < 0, "the right stick");

    std::fill(std::begin(keys), std::end(keys), uint8_t(0));
    LongshotUwpGamepad g{}, idle{}, held{};
    idle.connected = held.connected = 1, idle.thumb_lx = 900, held.buttons = 0x2000, held.thumb_lx = 20000;
    lx::GamepadSource s;
    CHECK(!s.choose(0, 0, g, keys), "no reader and no key: no controller");
    s.key_down('A');
    CHECK(!s.choose(0, 0, g, keys), "a keyboard's key is not a controller");
    keys[0xC3] = 1;
    s.key_down(0xC3);
    CHECK(s.choose(0, 0, g, keys) && g.buttons == 0x1000 && s.keys_played(), "the reader has none: the window's A is the game's");
    g = idle;
    CHECK(s.choose(0, 1, g, keys) && g.buttons == 0x1000, "the reader's shows nothing: the window's A is the game's");
    g = {};
    CHECK(!s.choose(1, 0, g, keys), "the keys are one controller, not four");
    keys[0xC3] = 0;
    g = idle;
    CHECK(s.choose(0, 1, g, keys) && g.buttons == 0 && g.thumb_lx == 900, "let go: the reader's own reading");
    g = {};
    CHECK(s.choose(0, 0, g, keys) && g.connected && !g.buttons, "let go with no reader: still connected, nothing held");
    g = held;
    CHECK(s.choose(0, 1, g, keys) && g.buttons == 0x2000 && s.reader_works(), "the reader shows a press: it is the game's");
    keys[0xC3] = keys[0xD6] = 1;
    g = held;
    CHECK(s.choose(0, 1, g, keys) && g.buttons == 0x2000 && g.thumb_lx == 20000, "from then on the keys change nothing");
    g = {};
    CHECK(!s.choose(0, 0, g, keys), "and a controller switched off is gone");

    lx::GamepadSource t;   // (the console's own XInput, against the keys)
    t.key_down(0xC3);
    g = {};
    CHECK(t.choose(0, 0, g, keys) && t.by_keys(), "the keys gave this reading");
    CHECK(!t.system_wins(true, idle), "a system's XInput that shows nothing does not take their place");
    CHECK(t.system_wins(true, held) && t.system_wins(true, idle), "one that shows a press does, and keeps it at rest");
    CHECK(!t.system_wins(false, held), "but not with its controller gone");
    std::fill(std::begin(keys), std::end(keys), uint8_t(0));
    g = held;
    CHECK(t.choose(0, 1, g, keys) && !t.by_keys(), "the reader's own reading is not the keys'");
}

static void test_copies_in_the_way() {
    namespace fs = std::filesystem;
    const fs::path game = fs::temp_directory_path() / "longshot-test-copies";
    fs::remove_all(game);
    const auto now = fs::file_time_type::clock::now();
    auto copy = [&](const char* name, int hours_ago) {
        fs::create_directories(game / name / "Pack");
        std::ofstream(game / name / "Pack" / "a", std::ios::binary) << std::string(1000, 'x');
        fs::last_write_time(game / name, now - std::chrono::hours(hours_ago));
        return game / name;
    };
    const fs::path newer = copy("romfs-optimised", 1), older = copy("romfs-optimised-2", 9), source = copy("romfs-optimised-3", 20);
    copy("romfs", 30), copy("work", 30);
    using Paths = std::vector<fs::path>;
    CHECK(lx::copies_in_the_way(game, source, 5000, 5000) == Paths{}, "with room enough no earlier copy is removed");
    CHECK(lx::copies_in_the_way(game, source, 4500, 5000) == Paths{older}, "the oldest copy alone, when that is room enough");
    CHECK((lx::copies_in_the_way(game, source, 3500, 5000) == Paths{older, newer}), "both when it takes both, never the source or another folder");
    CHECK(lx::copies_in_the_way(game, source, 2000, 5000) == Paths{}, "none when the new copy would not fit even then");
    fs::remove_all(game);
}

// (launcher.ini: the scan's thread and the window's both save it, and the app can be closed at any moment)
static void test_write_file() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "longshot-test-write";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path at = dir / "launcher.ini";
    const std::string a(200000, 'a'), b(90000, 'b');
    CHECK(lx::write_file(at, a), "a file is written");
    std::atomic<bool> stop{false};
    std::thread one([&] { while (!stop) lx::write_file(at, a); }), two([&] { while (!stop) lx::write_file(at, b); });
    bool whole = true;
    for (int i = 0; i < 500 && whole; ++i) {
        std::string now = a;
        if (std::ifstream f(at, std::ios::binary); f)   // (Windows opens none while another takes its place)
            now.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        whole = now == a || now == b;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));   // (nobody has it open all the time)
    }
    stop = true;
    one.join(), two.join();
    CHECK(whole, "a settings file is the old one or the new one at any moment, with two threads saving it");
    CHECK(std::distance(fs::directory_iterator(dir), fs::directory_iterator()) == 1, "nothing is left beside it");
    CHECK(!lx::write_file(dir / "none" / "x", a), "a file that cannot be written is said");
    fs::remove_all(dir);
}

static void test_last_work() {
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / "longshot-test-last-work.txt", kept = fs::path(file).replace_extension("kept");
    fs::remove(file);
    using What = lx::LastWork::What;
    // (the app ends in the middle: the file as it was then is what the next start finds)
    auto cut = [&](What what, bool left, bool back) {
        {
            lx::LastWork w(file);
            lx::LastWork::Going going(w, what);
            if (left) w.suspended(true);
            if (back) w.suspended(false);
            CHECK(w.before().empty(), "work that goes on is not said to be cut short, as by a rescan");
            fs::copy_file(file, kept, fs::copy_options::overwrite_existing);
        }
        CHECK(!fs::exists(file), "work that ended leaves nothing, however it ended");
        fs::rename(kept, file);
        return lx::LastWork(file).before();
    };
    const std::string closed = cut(What::build, true, false), crashed = cut(What::build, true, true), copy = cut(What::optimise, false, false);
    CHECK(closed.find("build was cut short: the console closed") != std::string::npos && closed.find("press Build") != std::string::npos, "a build the console closed");
    CHECK(crashed.find("build was cut short: YeetShot was closed or stopped") != std::string::npos, "one that ended on the screen");
    CHECK(copy.find("Optimise ROMFS was cut short") != std::string::npos && copy.find("not whole") != std::string::npos, "the optimiser's copy");
    const std::string shaders = cut(What::prepare, true, false);
    CHECK(shaders.find("Precompile was cut short: the console closed") != std::string::npos && shaders.find("press Update") != std::string::npos, "Precompile's shaders");
    CHECK(lx::LastWork(file).before().empty(), "said once, and nothing when nothing ran");
    std::ofstream(file) << "running\n";
    CHECK(lx::LastWork(file).before().empty(), "a file that is not whole says nothing");
    { lx::LastWork nowhere; lx::LastWork::Going going(nowhere, What::build); }
}

// (issues 19 and 21: "Graphics device lost: ... start it again" was written on the page, and the game's last picture stood over it)
static void test_lost_picture() {
    const char* line = "d3d12: device lost: Present failed (0x887a0005): the device was removed (0x887a0006). Nothing more is drawn";
    const char* advice = uwp_log_advice(line);
    CHECK(advice && lx::start_failed(advice) && lx::start_failed(line), "what the game's window says of a lost device is taken as the end of its picture");
    CHECK(!uwp_log_advice(line), "said once");
    CHECK(lx::page_takes_over(true, true, true), "the page comes back over a picture that never moves again");
    CHECK(!lx::page_takes_over(true, false, true), "not over a game that goes on");
    CHECK(!lx::page_takes_over(true, true, false), "nor when it is the page that shows: once is enough");
    CHECK(!lx::page_takes_over(false, true, true), "nor when no game runs");
    CHECK(lx::closes_lost_game(0xCF, true, true, false) && lx::closes_lost_game(0x1B, true, true, false), "that page's one button closes the app");
    CHECK(!lx::closes_lost_game(0xCF, true, false, true) && !lx::closes_lost_game(0xCF, true, false, false) &&
              !lx::closes_lost_game(0xCF, true, true, true) && !lx::closes_lost_game(0xCF, false, true, false),
          "never a game that plays or starts, nor the page with no game");
    CHECK(!lx::closes_lost_game(0xC3, true, true, false), "A, pressed through what people say, does not");
}

// (5.1 on every console: what people say is in the centre alone, and nobody spoke: issue 31)
static void test_speakers() {
    float m[6 * lx::kMostSpeakers];
    auto on = [&](int source, int speaker) { return m[source + 6 * speaker]; };
    CHECK(lx::speaker_matrix(2, 0x3, m), "a TV");
    CHECK(on(0, 0) == 1 && on(0, 1) == 0 && on(1, 1) == 1 && on(2, 0) > 0.7f && on(2, 0) == on(2, 1) && on(4, 0) > 0.7f &&
              on(4, 1) == 0 && on(5, 1) > 0.7f && on(3, 0) == 0.5f, "the centre is on both sides, what is behind on its own");
    CHECK(lx::speaker_matrix(2, 0, m) && on(2, 1) > 0.7f, "two with no names are a TV's");
    CHECK(lx::speaker_matrix(6, 0x3F, m), "5.1");
    for (int s = 0; s < 6; s++)
        for (int d = 0; d < 6; d++) CHECK(on(s, d) == (s == d ? 1.0f : 0.0f), "5.1 is as the game made it");
    CHECK(lx::speaker_matrix(6, 0x60F, m) && on(4, 4) == 1 && on(5, 5) == 1, "5.1 with its pair at the sides");
    CHECK(lx::speaker_matrix(8, 0x63F, m) && on(2, 2) == 1 && on(4, 4) == 1 && on(5, 5) == 1 && on(4, 6) == 0, "7.1");
    CHECK(lx::speaker_matrix(4, 0x33, m) && on(2, 0) > 0.7f && on(4, 2) == 1 && on(5, 3) == 1, "four with no centre");
    for (uint32_t mask : {0x3u, 0xBu, 0x7u, 0x33u, 0x3Fu, 0x60Fu, 0x63Fu, 0xFFu}) {
        uint32_t n = 0;
        for (uint32_t b = mask; b; b &= b - 1) n++;
        CHECK(lx::speaker_matrix(n, mask, m), "a layout with a front pair");
        for (int s = 0; s < 6; s++) {
            float sum = 0;
            for (uint32_t d = 0; d < n; d++) sum += on(s, int(d));
            CHECK(sum >= 0.7f, "no channel of the game's is lost");
        }
    }
    CHECK(!lx::speaker_matrix(1, 0x4, m) && !lx::speaker_matrix(8, 0, m) && !lx::speaker_matrix(6, 0x3, m) && !lx::speaker_matrix(9, 0x7FF, m),
          "what is not known is Windows' to mix");
}

// The recording's sound: mixed down and as loud as it is played, at the file's rate, and one run without a hole beside the picture
static void test_recorder_sound() {
    const int16_t two[] = {1000, -1000, 3000, -3000}, five[] = {100, 200, 1000, 0, 0, 400}, loud[] = {30000, 30000, 30000, 30000, 30000, 30000};
    CHECK((lx::sound_to_stereo(two, 2, 2, 48000, 1) == std::vector<int16_t>{1000, -1000, 3000, -3000}), "two channels are as they are");
    CHECK((lx::sound_to_stereo(two, 2, 2, 48000, 0.5f) == std::vector<int16_t>{500, -500, 1500, -1500}), "and as loud as the game plays them");
    CHECK((lx::sound_to_stereo(two, 2, 2, 24000, 1) == std::vector<int16_t>{1000, -1000, 2000, -2000, 3000, -3000, 3000, -3000}), "another rate is made the file's");
    CHECK((lx::sound_to_stereo(two, 4, 1, 48000, 1) == std::vector<int16_t>{1000, 1000, -1000, -1000, 3000, 3000, -3000, -3000}), "one channel is on both sides");
    CHECK((lx::sound_to_stereo(five, 1, 6, 48000, 1) == std::vector<int16_t>{807, 1190}), "what people say is heard: 5.1's centre on both sides");
    CHECK((lx::sound_to_stereo(loud, 1, 6, 48000, 1) == std::vector<int16_t>{32767, 32767}), "too loud is the loudest there is, not turned over");
    CHECK(lx::sound_to_stereo(two, 1, 4, 48000, 1).empty() && lx::sound_to_stereo(two, 0, 2, 48000, 1).empty() && lx::sound_to_stereo(two, 1, 2, 0, 1).empty(),
          "what nobody knows is left out");

    lx::SoundClock c;
    lx::SoundClock::Place p = c.place(4800, 1000);
    CHECK(p.silence == 4800 && !p.drop && c.end() == 5800, "the first sound is where it was heard");
    p = c.place(5800 + 2000, 1000);
    CHECK(!p.silence && !p.drop && c.end() == 6800, "the next goes right behind it, not where a clock that is a little off says");
    p = c.place(5000, 1000);
    CHECK(!p.silence && !p.drop && c.end() == 7800, "nor is anything cut for that");
    p = c.place(7800 + 48000, 1000);
    CHECK(p.silence == 48000 && c.end() == 56800, "a second without sound is a second of silence");
    CHECK(c.quiet(56800 + 20000) == 0 && c.quiet(56800 + 48000) == 36000 && c.end() == 92800, "while none comes, silence follows the picture a little behind");
    p = c.place(92800 - 6000, 10000);
    CHECK(p.drop == 6000 && c.end() == 96800, "sound that is late loses what its place has already");
    p = c.place(96800 - 50000, 1000);
    CHECK(p.drop == 1000 && c.end() == 96800, "all of it, when that is over");
    lx::SoundClock early;
    p = early.place(-300, 1000);
    CHECK(p.drop == 300 && early.end() == 700, "what was heard before the recording began is not in it");
}

// (A held on Build for half a second was "A twice", and stopped the build)
static void test_held_keys() {
    // held for 2 s, as the window sends it: 500 ms, then every 33. told: whether it says that they are repeats
    auto held = [](unsigned vk, bool told) {
        lx::PageKeys keys;
        int taken = keys.takes(vk, false, 5000);
        for (uint64_t t = 5500; t < 7000; t += 33) taken += keys.takes(vk, told, t);
        return taken;
    };
    for (bool told : {true, false}) {
        for (unsigned vk : {0xC3u, 0xC4u, 0xC6u, 0xC7u, 0xC8u, 0x0Du, 0x09u, 0x52u})   // A, B, Y, the shoulders; Enter, Tab, R
            CHECK(held(vk, told) == 1, "a button held is pressed once");
        for (unsigned vk : {0xCBu, 0xCCu, 0xCDu, 0xCEu, 0xD3u, 0xD4u, 0xD5u, 0xD6u, 0x25u, 0x26u, 0x27u, 0x28u})   // the D-pad, the left stick, the arrows
            CHECK(held(vk, told) > 40, "a direction held goes on through the rows");
    }
    lx::PageKeys keys;
    CHECK(keys.takes(0xC3, false, 1000), "a press");
    keys.released(0xC3);
    CHECK(keys.takes(0xC3, false, 1100), "a quick second press counts");
    CHECK(keys.takes(0xC4, false, 1120), "and another button beside it");
    CHECK(keys.takes(0xC3, false, 9000), "a press after one whose release went elsewhere counts");
}

static void test_memory_limit() {
    CHECK(lx::limit_to_keep(5024, 5120) == 5024 && lx::limit_to_keep(5120, 5120) == 5024 && lx::limit_to_keep(4600, 5120) == 4600,
          "the game's limit stays under the console's, whatever the row says");
    CHECK(lx::limit_to_keep(5120, 0) == 5024 && lx::limit_to_keep(0, 5120) == 5024 && lx::limit_to_keep(-1, 0) == 5024,
          "nor is there ever none, with a console that does not say or a row that is no number");
    CHECK(lx::limit_to_keep(5024, 0) == 5024 && lx::limit_to_keep(5024, 13312) == 5024, "and is the row's own where that is less or not known");
    CHECK(lx::room_for_game(5024) == 4096 && lx::room_for_game(4600) == 3672, "a lower limit has the game let go of areas sooner");
    CHECK(lx::code_to_look_at(2000, 5024, 600) == 0 && lx::code_to_look_at(4100, 0, 600) == 0, "with room the game's code stays in memory");
    const size_t some = lx::code_to_look_at(4300, 5024, 600), more = lx::code_to_look_at(4600, 5024, 600), all = lx::code_to_look_at(5058, 5024, 600);
    CHECK(some && some < more && more < all && all * 64 * 2 * 5 >= 600 * 1024, "near the limit more of it goes: all 0.6 GB in some 5 s");
    for (const uint64_t used : {4378, 4531, 4748, 4848, 4868}) CHECK(!lx::code_to_look_at(used, 5024, 187), "what the game runs in play stays");
    CHECK(!lx::code_to_look_at(5100, 5024, 128) && lx::code_to_look_at(5100, 5024, 129) && lx::code_to_look_at(4600, 5024, 257),
          "never all of it, and what is more than that still goes");
    constexpr uint64_t MB = 1 << 20;
    lx::ConsoleCount c;
    CHECK(c.count(4700 * MB, 4600 * MB, 0) == 4700 * MB && c.count(5021 * MB, 4900 * MB, 100) == 5021 * MB, "the console's count is the one used");
    CHECK(c.count(5021 * MB, 4890 * MB, 90000) == 5021 * MB, "the same one again too, while nothing changes");
    CHECK(c.count(5021 * MB, 4300 * MB, 90100) == 4421 * MB, "but not one that stands still as the app's memory falls");
    CHECK(c.count(5021 * MB, 4900 * MB, 90200) == 5021 * MB, "the app's own then, with what the console counted beside it");
    CHECK(c.count(0, 4200 * MB, 90300) == 4321 * MB, "as when the console does not answer");
    CHECK(c.count(4400 * MB, 4200 * MB, 90400) == 4400 * MB && c.count(0, 4250 * MB, 90500) == 4450 * MB, "until it answers again");
    lx::ConsoleCount none;
    CHECK(none.count(0, 0, 0) == 0 && none.count(0, 3000 * MB, 1) == 3000 * MB && none.count(3100 * MB, 0, 2) == 3100 * MB, "one of the two is enough");
}

// The launcher's page after the driver stopped: a device at once, then less and less often, in software from the third
static void test_graphics_retry() {
    lx::GraphicsRetry r;
    std::vector<uint64_t> at;
    std::vector<int> software, said;
    for (uint64_t now = 1000000; now < 1000000 + 300000; now += 16)   // (five minutes of frames, each device refused)
        if (r.due(now)) {
            at.push_back(now);
            if (r.software()) software.push_back(r.tries());
            if (r.say()) said.push_back(r.tries());
        }
    CHECK(at.size() >= 12 && at.size() <= 16 && at[0] == 1000000, "a device the driver refuses is asked for at once, then seldom");
    CHECK(at[1] - at[0] < 1100 && at[2] - at[1] < 2100 && at.back() - at[at.size() - 2] < 30100, "after 1, 2 ... at most 30 seconds");
    CHECK(!software.empty() && software[0] == 3 && software.size() == at.size() - 2, "from the third try on, in software");
    CHECK(said.size() == 3 && said[1] == 3 && said[2] == 10, "the log says three of them, not each");
    CHECK(r.due(1000000 + 3600000) && r.tries() == 1 && !r.software(), "a loss an hour later starts again with the card");
}

// The menu's graphics under the game's picture (page_cover.h): let go of, and back when the page is needed
static void test_page_cover() {
    using Do = lx::PageCover::Do;
    lx::PageCover c;
    CHECK(c.step(1000, false, true) == Do::nothing && c.step(90000, false, true) == Do::nothing, "a page that shows keeps its graphics");
    CHECK(c.step(100000, true, false) == Do::nothing && c.step(102000, true, false) == Do::nothing, "not at the game's first picture yet");
    CHECK(c.step(103000, true, false) == Do::let_go && c.step(200000, true, false) == Do::nothing && c.gone(), "then once");
    CHECK(c.step(200016, false, false) == Do::nothing && c.step(200500, true, false) == Do::nothing, "a new size of the game's picture brings nothing back");
    CHECK(c.step(201000, false, false) == Do::nothing && c.step(203000, false, false) == Do::take_back && !c.gone(), "a picture that stays away does");
    CHECK(c.step(300000, true, false) == Do::nothing && c.step(303000, true, false) == Do::let_go && c.step(303016, false, true) == Do::take_back,
          "and at once when the game ended or the driver stopped");
}

// The memory of a game's last minute (last_run.h), as the next start finds it, and what it says of a silent end
static void test_last_minute() {
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / "longshot-test-last-minute.txt";
    fs::remove(file);
    { lx::LastMinute nowhere; nowhere.begin(), nowhere.add({"21:16:29", 1, 1, 1}); CHECK(nowhere.read().empty(), "no file: nothing, and no fault"); }
    auto held = std::make_unique<lx::LastMinute>(file);   // (Windows removes no file that is open)
    lx::LastMinute& w = *held;
    w.add({"21:16:29", 1, 1, 1});
    CHECK(w.read().empty(), "no game ran");
    w.begin();
    for (uint64_t i = 0; i < 300; ++i) {
        char t[16];
        snprintf(t, sizeof t, "21:%02u:%02u", unsigned(i / 120), unsigned(i / 2 % 60));
        w.add({t, 4000 + i, 3900 + i, 128});
    }
    // (another reader while the file is still held: as after an app that was ended)
    const auto all = lx::LastMinute(file).read();
    CHECK(all.size() == 120 && all.front().used_mb == 4180 && all.back().used_mb == 4299 && all.back().time == "21:02:29" && all.back().own_mb == 4199 &&
              all.back().code_mb == 128, "the last minute alone, in order");
    CHECK(fs::file_size(file) == 120 * 64, "the file does not grow");
    CHECK(lx::last_seconds(all) == "4281, 4283, 4285, 4287, 4289, 4291, 4293, 4295, 4297, 4299 MB" && lx::last_seconds({}).empty(), "the last ten seconds");
    auto judged = [&](std::vector<lx::LastMinute::Sample> last, const std::string& log) {
        lx::CrashSaid said = lx::what_crashed(log, "");
        lx::judge_memory(said, last, 5120);
        return said;
    };
    using Why = lx::CrashSaid::Why;
    CHECK(judged(all, "").why == Why::unknown && judged({}, "").why == Why::unknown, "room to the end: the reason stays unknown");
    const auto full = judged({{"a", 4700}, {"b", 5071}, {"c", 5060}}, "");
    CHECK(full.why == Why::memory && full.line.find("5071 of 5120 MB") != std::string::npos && full.what.find("memory was full") != std::string::npos, "full at the end");
    CHECK(judged({{"a", 5100}, {"b", 1}, {"c", 1}, {"d", 1}, {"e", 1}, {"f", 1}, {"g", 1}}, "").why == Why::unknown, "full earlier is no reason");
    CHECK(judged({{"b", 5071}}, "[hos Main] CRASH: exception 0xc0000005\n").why == Why::error, "what the log says comes first");
    // (the ends of issues 39 and 40: free before and after, in GB with one decimal, and the game's MB)
    CHECK(lx::console_copy_mb(23244, 18739, 4351) == 4505 && lx::console_copy_mb(18739, 13926, 4680) && lx::console_copy_mb(20889, 15667, 5091), "the console's copy of a game");
    CHECK(!lx::console_copy_mb(23244, 23244, 4677) && !lx::console_copy_mb(0, 13926, 4680) && !lx::console_copy_mb(13926, 18739, 4680) &&
              !lx::console_copy_mb(26521, 23244, 4677) && !lx::console_copy_mb(23244, 11000, 4680) && !lx::console_copy_mb(300, 200, 0),
          "none: closed by the player, not known, room made, a store of shaders, a big install, no game yet");
    CHECK(lx::status_mb("none yet") == 0 && lx::status_mb(" MB in use") == 0, "a status with no memory in it");
    auto copied = judged({{"a", 4680}}, "");
    lx::judge_copy(copied, 4813);
    CHECK(copied.what.find("4.7 GB") != std::string::npos && !copied.advice.empty(), "and what is said of it");
    auto known = judged({{"b", 5071}}, "");
    lx::judge_copy(known, 5000);
    CHECK(known.what.find("memory was full") != std::string::npos, "a reason that is known stays");
    // (issue 42: 5 s of nothing at the very end, its memory not full; a window that answers, or a full memory, is another end)
    auto frozen = judged({{"b", 4581}}, "");
    lx::judge_frozen(frozen, {{"14:18:30", 4581, 4566, 194, 0}, {"14:18:35", 4563, 4547, 194, 4047}});
    CHECK(frozen.why == lx::CrashSaid::Why::unknown && frozen.what.find("crash dump") != std::string::npos, "a crash the console held still for");
    auto quick = judged({{"b", 4581}}, "");
    const std::string before = quick.what;
    lx::judge_frozen(quick, {{"14:18:29", 4581, 4566, 194, 0}, {"14:18:30", 4581, 4566, 194, 16}});
    lx::judge_frozen(quick, {});
    CHECK(quick.what == before, "one that did not stand still");
    auto filled = judged({{"b", 5071}}, "");
    lx::judge_frozen(filled, {{"14:18:30", 5071, 5060, 194, 0}, {"14:18:35", 5071, 5060, 194, 4047}});
    CHECK(filled.what.find("memory was full") != std::string::npos, "a full memory stays the reason");
    CHECK(lx::stood_still({{"10:28:46"}, {"10:28:47"}, {"10:29:08"}, {"10:29:14"}}) == "Nothing ran for 21 s, from 10:28:47 to 10:29:08", "the longest gap");
    CHECK(lx::stood_still({{"23:59:58"}, {"00:00:05"}}) == "Nothing ran for 7 s, from 23:59:58 to 00:00:05", "over midnight");
    CHECK(lx::stood_still(all).empty() && lx::stood_still({}).empty() && lx::stood_still({{"a"}, {"10:00:00"}, {"09:59:59"}}).empty(), "no gap; no time; a clock set back");
    w.begin();
    CHECK(w.read().empty(), "the next game's starts empty");
    w.add({"10:28:47", 14680, 14664, 1127, 12345678, 4294967295, 1167});
    const auto one = lx::LastMinute(file).read();
    CHECK(one.size() == 1 && one[0].window_ms == 12345678 && one[0].refused == 4294967295 && one[0].error == 1167, "how long the window did not answer, and what was refused: the longest line fits");
    w.begin();
    lx::LastMinute().begin();
    held.reset();
    fs::remove(file);
}

// What a crash is said to be, and its report (crash_report.h)
static void test_crash_report() {
    using Why = lx::CrashSaid::Why;
    const std::string start = "23:00:00  The game module loads: 2.1 GB at 0, starting\n";
    auto why = [&](const std::string& game, const std::string& launcher = {}) { return lx::what_crashed(game, launcher); };
    CHECK(why("").why == Why::unknown && !why("").what.empty() && !why("").advice.empty() && why("").line.empty(), "no last line: said so");
    CHECK(why("[hos host] status: fine\n[hos Main] CRASH: exception 0xc0000005 (read 0x10, guest 0x0) at game+0x10\n[hos Main] CRASH: host backtrace: a\n").line ==
              "CRASH: exception 0xc0000005 (read 0x10, guest 0x0) at game+0x10", "a crash's own line, without the thread");
    CHECK(why("[hos Main] CRASH: exception 0xc0000005\n").why == Why::error, "an error of the program");
    CHECK(why("[hos host] mem: a thread's stack ran out, all 1024 KB of it: driver.dll+0x10\n[hos host] status: fine\n").why == Why::error &&
              why("[hos host] mem: a thread's stack ran out, all 1024 KB of it: driver.dll+0x10\n[hos A] CRASH: exception 0xc0000005\n").line == "CRASH: exception 0xc0000005",
          "a thread whose stack ran out, which has no crash line of its own (issue 42)");
    CHECK(why("[hos host] d3d12: program 1 not translated: std::bad_alloc\n").why == Why::memory, "issue 33: memory");
    CHECK(why("[hos host] d3d12: program 1 not translated: std::bad_alloc\n[hos Main] CRASH: exception 0xc0000005\n").why == Why::memory, "a crash right after memory was refused");
    CHECK(why("d3d12: FATAL: a C++ exception nothing could catch: std::bad_alloc: std::bad_alloc\r\n").why == Why::memory, "a last word about memory");
    CHECK(why("[hos A] FATAL: the renderer's C++ allocations: refused for 5 s with 2100 MB of commit left\n").why == Why::memory &&
              why("[hos A] mem: commit of 0x10000 bytes at 0x1 failed (error 1455)\n[hos A] CRASH: exception 0xc0000005\n").why == Why::memory,
          "memory refused for good, as the host says it");
    CHECK(why("[hos A] mem: x: 9 bytes of host memory at the commit limit allocated after 50 ms (1 so far)\n[hos A] CRASH: exception 0xc0000005\n").why == Why::error,
          "memory that came after a wait is no reason");
    std::string far = "x not translated: std::bad_alloc\n";
    for (int i = 0; i < 100; ++i) far += "status\n";
    CHECK(why(far).why == Why::unknown, "memory refused long before says nothing of the end");
    const auto lost = why("[hos P] d3d12: device lost: the device was removed\n[hos P] d3d12: device lost: DRED\n[hos Main] CRASH: exception 0xc0000005\n");
    CHECK(lost.why == Why::driver && lost.line == "d3d12: device lost: the device was removed", "a driver that stopped comes before what it broke");
    CHECK(why("", "YeetShot ended itself. FATAL: abort()\n" + start).why == Why::unknown, "the crash of a game before is not this one's");
    CHECK(why("", start + "YeetShot ended itself. FATAL: abort()\n").why == Why::error, "the launcher's last words count");
    const auto lcrash = why("", start + "23:12:58  CRASH: exception 0xc0000005 (read 0x0) at longshot_d3d12.dll+0x1234 (tid 9, rip 0x1 rsp 0x2)\n");
    CHECK(lcrash.why == Why::error && lcrash.line.find("CRASH: exception 0xc0000005") != std::string::npos &&
              lcrash.line.find("longshot_d3d12.dll+0x1234") != std::string::npos,
          "a launcher VEH CRASH line counts for the current run");
    CHECK(why("[hos x] FATAL: " + std::string(900, 'a')).line.size() == 220, "a long line is cut");

    const fs::path dir = fs::temp_directory_path() / "longshot-crash-reports";
    fs::remove_all(dir);
    fs::create_directories(dir);
    { std::ofstream f(dir / "log.txt", std::ios::binary); f << "first line\nsecond line\nthird line\n"; }
    CHECK(lx::last_lines(dir / "log.txt", 1000).size() == 34 && lx::last_lines(dir / "log.txt", 15) == "third line\n", "whole lines from the end");
    CHECK(lx::last_lines(dir / "none.txt", 1000).empty(), "no log: nothing");
    { std::ofstream f(dir / "crash_notes.md"); f << "the player's own"; }
    fs::path last;
    for (int i = 0; i < 12; ++i) {
        std::tm t{};
        t.tm_year = 126, t.tm_mon = 11, t.tm_mday = 29, t.tm_hour = 23, t.tm_min = i, t.tm_sec = 5;
        last = lx::save_crash_report(dir, t, lost, "YeetShot v4.1.1.0, Xbox Series S", "v4.1.1.0", "4100 MB in use", "the game's lines\n", "", {{"23:10:43", 5060, 4990, 128}, {"23:11:04", 5071, 5001, 128, 21040, 37, 1167}},
                                     "in a dispatch of program 6977fe01e8c8b426\n\n\n\n");
    }
    CHECK(last.filename() == "crash_2026-12-29_23-11-05.txt" && fs::exists(last) && !fs::exists(dir / "crash_2026-12-29_23-01-05.txt") &&
              fs::exists(dir / "crash_2026-12-29_23-02-05.txt") && fs::exists(dir / "crash_notes.md"), "the newest ten stay, and no other file is touched");
    const std::string text = lx::last_lines(last, 100000);
    CHECK(text.find("graphics driver stopped") != std::string::npos && text.find("4100 MB in use") != std::string::npos && text.find("the game's lines") != std::string::npos &&
              text.find("(there is none)") != std::string::npos && text.find("23:11:04  5071  5001  128  21040\n") != std::string::npos &&
              text.find("Nothing ran for 21 s, from 23:10:43 to 23:11:04\n") != std::string::npos &&
              text.find("37 times, the last with error 1167\n") != std::string::npos &&
              text.find("graphics processor did last ====\nin a dispatch of program 6977fe01e8c8b426\n\n====") != std::string::npos, "it holds what happened, the memory and the logs' lines");
    CHECK(fs::exists(lx::save_crash_report(dir, std::tm{}, lost, "", "", "", "", "")), "a console with no date has its report too");
    { std::ofstream f(dir / "file"); f << 1; }
    CHECK(lx::save_crash_report(dir / "file" / "in", std::tm{}, lost, "", "", "", "", "").empty(), "a folder that cannot be made: said, not thrown");
    fs::remove_all(dir);
}

// The page marks of a game module (page_marks.h): its table found by its shape, and no other thing taken for one
static void test_page_marks() {
    constexpr size_t kSize = 0x9800000;   // (152 MB: the marks' 144 and the headers. calloc: only what is written is there)
    std::unique_ptr<uint8_t, decltype(&free)> mem((uint8_t*)calloc(kSize, 1), &free);
    uint8_t* const image = mem.get();
    const auto put = [&](size_t at, uint64_t v, size_t n = 8) { std::memcpy(image + at, &v, n); };
    put(0x3C, 0x80, 4), put(0x80, 0x4550, 4), put(0x86, 3, 2), put(0x94, 240, 2);
    const auto section = [&](int i, uint32_t at, uint32_t virt, uint32_t raw, uint32_t kind) {
        const size_t h = 0x80 + 24 + 240 + i * 40;
        put(h + 8, virt, 4), put(h + 12, at, 4), put(h + 16, raw, 4), put(h + 36, kind, 4);
    };
    section(0, 0x1000, 0x1000, 0x1000, 0x60000020);      // .text
    section(1, 0x2000, 0x1000, 0x1000, 0x40000040);      // .rdata
    section(2, 0x10000, 0x9700000, 0, 0xC0000080);       // .bss
    const uint64_t base = (uint64_t)(uintptr_t)image;
    const auto table = [&](size_t at, uint64_t dirty, uint64_t gpu, uint64_t pages) {
        put(at, 2, 4), put(at + 4, 88, 4), put(at + 8, base + 0x1010), put(at + 16, base + 0x1020);
        put(at + 24, dirty), put(at + 32, gpu), put(at + 72, 0x10000000000), put(at + 80, pages);
    };
    const uint64_t dirty = base + 0x20000, gpu = dirty + 0x8000000;
    table(0x1100, dirty, gpu, 0x8000000);
    CHECK(!lx::find_page_marks(image, kSize).dirty, "what looks like the table in the code is not taken: the code is not looked at");
    table(0x2108, dirty, gpu, 0x8000000);
    const lx::PageMarks m = lx::find_page_marks(image, kSize);
    CHECK(m.dirty == image + 0x20000 && m.gpu_pages == m.dirty + 0x8000000 && m.dirty_bytes == 128u << 20 && m.gpu_bytes == 16u << 20,
          "the game module's page marks are found: 128 MB and 16 MB");
    table(0x2108, dirty, gpu, 0x4000000);
    const bool other_pages = lx::find_page_marks(image, kSize).dirty;
    table(0x2108, dirty, base + kSize - 0x1000, 0x8000000);
    const bool outside = lx::find_page_marks(image, kSize).dirty;
    table(0x2108, dirty, dirty + 0x100000, 0x8000000);
    const bool over = lx::find_page_marks(image, kSize).dirty;
    CHECK(!other_pages && !outside && !over, "a table of another size, past the module's end, or whose two marks overlap is not taken");
    table(0x2108, dirty, gpu, 0x8000000);
    table(0x2800, dirty, gpu, 0x8000000);
    CHECK(!lx::find_page_marks(image, kSize).dirty, "two tables: neither is taken");
    CHECK(!lx::find_page_marks(image, 0x200).dirty && (put(0x3C, 0xFFFFFFF0, 4), !lx::find_page_marks(image, kSize).dirty),
          "a header cut short or broken: nothing is read past the end");
}

// The file of pipelines for other players: what play asked for and the package has not, and nothing but that and the console's name
static void test_share_pipelines() {
    namespace ds = d3d::drawshare;
    const fs::path at = fs::temp_directory_path() / "longshot-share-test";
    fs::remove_all(at);
    fs::create_directories(at);
    const fs::path noted = at / "draws.bin", shared = at / "shared.txt", file = at / lx::kShareFile;
    lx::PipelinesToShare p = lx::pipelines_to_share(noted, shared, "an Xbox Series S");
    CHECK(!p.asked && p.text.empty() && lx::share_file_write(file, p) && !fs::exists(file), "no game played: no file");
    CHECK(lx::share_said(p, true, "x").find("play for a while") != std::string::npos, "and the row says why");
    {
        d3d::DrawStates d;
        d.open(noted.string());
        for (uint64_t i = 1; i <= 3000; i++) {
            d3d::DrawState s;
            s.program = i * 0x9E3779B97F4A7C15ull, s.code = i * 0x10001, s.seen[3] = uint32_t(i % 7), s.hidden[2] = uint32_t(i % 90), s.elements = 1, s.element[1] = uint32_t(i % 5);
            d.add(s);
        }
    }
    p = lx::pipelines_to_share(noted, shared, "an Xbox Series S");
    CHECK(p.asked == 3000 && p.fresh == 3000 && lx::share_file_write(file, p) && lx::share_bytes_of(file) == p.text, "a file of 3,000");
    CHECK(p.text.rfind("3000 pipelines of an Xbox Series S\nYSP1 3000 ", 0) == 0 && p.text.size() < 80000, "its first line says whose, and it is small");
    std::vector<d3d::DrawState> all = ds::read_parts(p.text, 5000);
    CHECK(all.size() == 3000 && all[2999].program == 3000 * 0x9E3779B97F4A7C15ull && all[2999].code == 3000 && all[2999].element[1] == 0, "each is in it, in play's order");
    std::ofstream(shared, std::ios::binary) << "2990 pipelines of 2 players\n" << ds::part(all.data(), 2990);
    p = lx::pipelines_to_share(noted, shared, "an Xbox Series S");
    CHECK(p.asked == 3000 && p.fresh == 10 && lx::share_file_write(file, p) && lx::share_bytes_of(file) == p.text, "those of the package are left out");
    CHECK(lx::share_said(p, true, "E:\\x.txt").find("10 pipelines are in E:\\x.txt. Attach that file") == 0, "the row says what to do with it");
    std::ofstream(shared, std::ios::binary) << ds::part(all.data(), 3000);
    p = lx::pipelines_to_share(noted, shared, "an Xbox Series S");
    CHECK(p.asked == 3000 && p.text.empty() && lx::share_file_write(file, p) && !fs::exists(file), "all of them shared: no file");
    fs::remove_all(at);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // (a check that ends the program is the last one named)
    test_gamepad_keys();
    test_share_pipelines();
    test_held_keys();
    test_last_work();
    test_lost_picture();
    test_speakers();
    test_recorder_sound();
    test_write_file();
    test_copies_in_the_way();
    CHECK(lx::model_from_device_id(true, lx::kDeviceSeriesS) == lx::Model::series_s, "Series S id");
    CHECK(lx::model_from_device_id(true, lx::kDeviceSeriesX) == lx::Model::series_x, "Series X id");
    CHECK(lx::model_from_device_id(true, 0x12345678) == lx::Model::unknown, "an unknown id is unknown");
    CHECK(lx::model_from_device_id(false, lx::kDeviceSeriesX) == lx::Model::unknown, "another vendor is unknown");

    CHECK(&lx::profile_for(lx::Mode::automatic, lx::Model::series_x) == &lx::series_x(), "Auto on a Series X: Series X");
    CHECK(&lx::profile_for(lx::Mode::automatic, lx::Model::series_x_devkit) == &lx::series_x(), "Auto on a dev kit: Series X");
    CHECK(&lx::profile_for(lx::Mode::automatic, lx::Model::series_s) == &lx::series_s(), "Auto on a Series S: Series S");
    CHECK(&lx::profile_for(lx::Mode::automatic, lx::Model::unknown) == &lx::series_s(), "Auto on an unknown console: Series S");
    CHECK(&lx::profile_for(lx::Mode::series_x, lx::Model::series_s) == &lx::series_x(), "a chosen mode wins over the console");
    CHECK(lx::mode_from_key(lx::mode_key(lx::Mode::series_x)) == lx::Mode::series_x && lx::mode_from_key("junk") == lx::Mode::automatic,
          "mode keys round-trip, junk is Auto");
    CHECK(std::string(lx::mode_key(lx::Mode::automatic)) == "auto" && std::string(lx::mode_key(lx::Mode::series_s)) == "series_s" &&
              std::string(lx::mode_key(lx::Mode::series_x)) == "series_x",
          "the mode keys launcher.ini saves");
    CHECK(lx::model_from_device_id(true, lx::kDeviceSeriesXDevkit) == lx::Model::series_x_devkit &&
              lx::model_from_device_id(true, 0x768BAE26) == lx::Model::xbox_one &&
              std::string(lx::model_name(lx::Model::series_x_devkit)) == "Xbox Series X dev kit" &&
              std::string(lx::model_name(lx::Model::xbox_one)) == "Xbox One family",
          "the dev kit and Xbox One ids and their names");

    {   // (the build's progress bar, from longshot-builder's own lines)
        lx::BuildProgress b;
        const uint64_t t = 1000;   // (ms)
        CHECK(b.fraction < 0 && b.words(t).empty() && b.left(t).empty(), "no bar before the builder says anything");
        b.line(R"({"v":1,"type":"progress","stage":"read","fraction":0.5,"overall":0.075})", t);
        CHECK(b.words(t) == "7.5%  |  working out the time left" && b.reached(t + 60000) == b.fraction,
              "the build's share, not the step's, before the forecast, and no pace made up");
        b.line(R"({"v":1,"type":"compile_plan","changed":2,"total":3})", t);
        b.line(R"({"v":1,"type":"unit","name":"lifted_1.ll","seconds":0.0,"result":"cached"})", t);
        b.line(R"({"v":1,"type":"unit","name":"lifted_2.ll","seconds":4.0,"result":"failed"})", t);
        b.line(R"({"v":1,"type":"unit","name":"lifted_2.ll","seconds":9.0,"result":"retried"})", t);
        const uint64_t u = t + 12 * 60000;
        b.line(R"({"v":1,"type":"build_progress","fraction":0.42,"seconds":1061})", u);
        CHECK(b.words(u) == "42.0%  |  2 of 3 files  |  12 min so far  |  about 18 min left", "the share, the files and the times");
        // (a builder that says nothing for longer than any step takes: the words tell the player, where the bar alone looked fine)
        CHECK(b.words(u + 360000).find("no news") == std::string::npos &&
                  b.words(u + 720000) == "65.4%  |  2 of 3 files  |  24 min so far  |  about 6 min left  |  no news for 12 min",
              "a build that hangs is told from one that works");
        // (the player leaves the app for two hours: the console suspends it, and the build stands still)
        lx::BuildProgress away = b;
        away.paused(7200000);
        CHECK(away.words(u + 7200000) == b.words(u) && away.reached(u + 7200000 + 60000) == b.reached(u + 60000),
              "the time away is not the build's");
        // (nothing said for 5 minutes, as while the game links: the bar and the time go on, neither to its end)
        CHECK(b.left(u + 300000) == "about 13 min left" && b.reached(u + 300000) > 0.53 && b.reached(u + 300000) < 0.60,
              "both go on between the builder's lines");
        CHECK(b.left(u + 9000000) == "taking longer than expected" && b.reached(u + 9000000) < 0.95, "a step longer than thought is not done");
        // (issue 23: a second build, its files all compiled, had 76 s left as it began to link; the link and the finish took ten
        // minutes, and the bar stood at 99.0% with "about a minute left" from the second one on: it looked hung, and was closed)
        lx::BuildProgress again;
        again.line(R"({"v":1,"type":"build_progress","fraction":0.6,"seconds":76})", t);
        double before = again.reached(t);
        bool moves = true;
        for (int minute = 1; minute <= 10; minute++) {
            const double now = again.reached(t + minute * 60000);
            moves &= now > before + 0.001 && now < 0.97;
            before = now;
        }
        CHECK(moves && again.words(t + 300000).find("99.0%") == std::string::npos &&
                  again.left(t + 300000) == "taking longer than expected",
              "a step that takes many times what was thought does not stand at 99%");
        b.line(R"({"v":1,"type":"progress","stage":"compile","fraction":0.9,"overall":0.8})", u);
        b.line(R"({"v":1,"type":"build_progress","fraction":0.40,"seconds":7500})", u);
        CHECK(b.words(u) == "42.0%  |  2 of 3 files  |  12 min so far  |  about 2 h 5 min left",
              "the bar follows the forecast and never goes back");
        b.line(R"({"v":1,"type":"build_progress","fraction":1.0,"seconds":0})", u);
        CHECK(b.fraction < 1, "not full before the build is done");
        // (issue 41: the link waits for the console between its tries, and the player sees that it does)
        lx::BuildProgress waits = b;
        const std::string had = waits.words(u);
        waits.line(R"x({"v":1,"type":"log","text":"  (the linker could not open a file, the system is short of memory or resources: linking again in 20 s, try 3)"})x", u);
        waits.line(R"({"v":1,"type":"log","text":"    lld: error: could not open a file"})", u);
        CHECK(waits.words(u + 5000).find("  |  the console refused a file: try 3 in 15 s") != std::string::npos &&
                  waits.words(u + 21000).find("  |  try 3 is running") != std::string::npos && had.find("try") == std::string::npos,
              "a link that waits for its next try is told from one that hangs");
        // (issue 43: the files are copied into one first, minutes on a USB drive, and the screen said nothing of it)
        lx::BuildProgress joins = b;
        const auto says = [&](const char* text) { joins.line(std::string(R"({"v":1,"type":"log","text":")") + text + "\"}", u); };
        says("  (the game's files into one for the linker: 340 of 1240 MB)");
        CHECK(joins.words(u).find("  |  joining the files: 340 of 1240 MB") != std::string::npos, "how far the copy is");
        says("  (the game's files are in one: the drive writes the last of it)");
        CHECK(joins.words(u).find("  |  joining the files: the drive writes the last of it") != std::string::npos, "and what it waits for");
        says("  (the linker runs)");
        CHECK(joins.words(u).find("  |  the linker is running") != std::string::npos, "then the linker");
        says("  (the linker runs: 12 min, it works)");
        CHECK(joins.words(u).find("  |  the linker is running: 12 min, it works") != std::string::npos, "a slow one is told");
        CHECK(!joins.left_behind, "nothing is left behind");
        says("  (the linker runs: 19 min, it did nothing for 7 min)");
        CHECK(joins.words(u).find("  |  the linker is running: 19 min, it did nothing for 7 min") != std::string::npos, "from one that hangs");
        says("  (the linker runs: 2 min, it did nothing for 2 min, 340 MB of the game written, if it stays so the next one starts by itself)");
        CHECK(joins.words(u).find("340 MB of the game written, if it stays so the next one starts by itself") != std::string::npos, "and that nobody has to close the app");
        says("  (the linker could not open a file: linking again in 20 s, try 2)");
        CHECK(joins.words(u + 5000).find("try 2 in 15 s") != std::string::npos && joins.words(u).find("the linker is") == std::string::npos, "its wait");
        says("  (the linker runs)");
        CHECK(joins.words(u + 21000).find("  |  the linker is running (try 2)") != std::string::npos, "and its next try");
        says("  (a stopped linker is still there and holds memory: restart the console before you play)");
        CHECK(joins.left_behind, "one that could not be stopped is told with the finished game (issue 47)");
        // (the first step standing still: what to do, not the file it is at, which is for the log)
        lx::BuildProgress reads;
        reads.line(R"({"v":1,"type":"build_progress","fraction":0.0009,"seconds":0})", u);
        reads.line(R"x({"v":1,"type":"log","text":"  (reading your game files takes longer than usual: 6 min, it did nothing for 5 min: restart the console, then build again) at copying E:\\Longshot\\game\\exefs\\main"})x", u);
        CHECK(reads.words(u).ends_with("  |  reading your game files takes longer than usual: 6 min, it did nothing for 5 min: restart the console, then build again"),
              "the first step says that it stands still");
        reads.line(R"({"v":1,"type":"stage","stage":"lift","text":"Translating the game's code"})", u);
        CHECK(reads.words(u).find("reading") == std::string::npos, "and no more once it is over");
        // (one that stood still is followed by the next at once: no file was refused)
        lx::BuildProgress stood = b;
        stood.line(R"x({"v":1,"type":"log","text":"  (the next one has one thread, which takes longer: linking again in 0 s, try 2)"})x", u);
        stood.line(R"x({"v":1,"type":"log","text":"  (the linker runs: 4 min, it works)"})x", u);
        CHECK(stood.words(u).find("  |  the linker is running: 4 min, it works (try 2)") != std::string::npos && stood.words(u).find("refused") == std::string::npos,
              "a linker that stood still is not a refused file");
        joins.line(R"({"v":1,"type":"stage","stage":"finish","text":"Finishing"})", u + 30000);
        CHECK(joins.words(u + 30000).find("link") == std::string::npos, "nothing of it once the next step begins");
        lx::BuildProgress next = waits;
        next.line(R"({"v":1,"type":"stage","stage":"finish","text":"Finishing"})", u + 30000);
        CHECK(next.words(u + 30000).find("try") == std::string::npos, "no try once the next step begins");
        waits.line(R"({"v":1,"type":"done","folder":"x","seconds":812.0})", u + 30000);
        CHECK(waits.words(u + 30000).find("try") == std::string::npos, "no try once it is done");
        b.line("clang: error: not a line of JSON \"type\":", u);
        b.line(R"({"v":1,"type":"done","folder":"x","seconds":812.0})", u);
        CHECK(b.fraction == 1 && b.words(u) == "100.0%  |  2 of 3 files  |  12 min so far", "full when it is done");

        // (the bar drawn 60 times a second: it glides, and is where the work is within two seconds)
        lx::MovingBar m;
        CHECK(m.at(-1, 1) < 0 && m.at(0.5, 1000) == 0, "it starts at its left");
        double was = 0, most = 0;
        for (uint64_t ms = 1016; ms < 3000; ms += 16) {
            const double x = m.at(0.5, ms);
            CHECK(x >= was, "never back");
            most = (std::max)(most, x - was), was = x;
        }
        CHECK(most < 0.03 && was > 0.49 && was <= 0.5, "no jump, and it gets there");
        CHECK(m.at(0.2, 3100) == was && m.at(-1, 3200) < 0 && m.at(0.9, 3300) == 0, "not back within one work; the next starts anew");
    }

    CHECK(lx::json_text(R"({"v":1,"type":"error","text":"clang: \"a.o\" in E:\\Longshot\\work\nis not for \u001bit"})", "text") ==
              R"(clang: "a.o" in E:\Longshot\work is not for  it)" &&
              lx::json_text(R"({"type":"log"})", "text").empty() && lx::json_text(R"({"text":"cut short\)", "text") == "cut short\\",
          "a builder's message is whole past a quoted name, its paths as they are");
    {   // (Optimise ROMFS: one bar over its steps)
        lx::OptimiseProgress o;
        CHECK(o.fraction < 0 && o.words().empty(), "no bar before the optimiser starts");
        o.begin(lx::OptimiseProgress::copy);
        o.bytes(4ull << 30, 16ull << 30);
        CHECK(o.words() == "5%  |  step 1 of 6  |  4.0 of 16.0 GB", "the copy's share and its bytes");
        o.begin(lx::OptimiseProgress::mips);   // (the downscaler was not in the package)
        CHECK(o.words() == "30%  |  step 3 of 6", "a step left out is behind it");
        CHECK(o.line("progress: 100/200") && o.words() == "47%  |  step 3 of 6  |  100 of 200 files", "an optimiser's own line moves it");
        CHECK(!o.line("  500 mip-dropped, 0 skipped") && !o.line("progress: soon") && !o.line("progress: 5") && !o.line("progress: 5/x") && !o.line(""), "its other lines are messages");
        o.begin(lx::OptimiseProgress::sizes);
        CHECK(o.line("progress: 0/0") && o.line("progress: 9/3") && o.fraction == 1, "never past the end");
        const double at = o.fraction;
        o.begin(lx::OptimiseProgress::copy);
        CHECK(o.fraction == at, "nor back");
    }

    // (Precompile: each step's bar, and the time left at the pace of its last two minutes)
    {
        lx::PrepareProgress o;
        const uint64_t t = 5000;
        CHECK(o.fraction < 0 && o.words(t).empty() && o.left().empty(), "no bar before Precompile starts");
        // (a second start: the first 10,000 are there already and go by in a second, then 10 programs a second)
        o.at({LONGSHOT_PREPARE_SHADERS, 0, 38809, 0, 388090000}, t);
        o.at({LONGSHOT_PREPARE_SHADERS, 10000, 38809, 100000000, 388090000}, t + 1000);
        CHECK(o.words(t + 1000) == "Step 1 of 3: shaders  |  25.7%  |  10000 of 38809  |  working out the time left", "no guess from what was there");
        const auto on = [&](uint32_t from, uint32_t to) {
            for (uint32_t s = from; s <= to; s++) o.at({LONGSHOT_PREPARE_SHADERS, 10000 + s * 10, 38809, 100000000 + s * 100000ull, 388090000}, t + 1000 + s * 1000);
        };
        on(1, 300);
        CHECK(o.words(t + 301000) == "Step 1 of 3: shaders  |  33.4%  |  13000 of 38809  |  5 min so far  |  about 43 min left", "the pace now, not the start's");
        lx::PrepareProgress away = o;
        away.paused(3600000);
        CHECK(away.words(t + 301000 + 3600000) == o.words(t + 301000), "the time out of the app is not Precompile's");
        for (uint32_t s = 301; s <= 480; s++) o.at({LONGSHOT_PREPARE_SHADERS, 13000, 38809, 130000000, 388090000}, t + 1000 + s * 1000);
        CHECK(o.left() == "taking longer than expected", "one that sticks is said");
        o.at({LONGSHOT_PREPARE_PIPELINES, 0, 300, 0, 9000000}, t + 500000);
        CHECK(o.fraction == 0 && o.words(t + 500000) == "Step 2 of 3: pipelines  |  0.0%  |  0 of 300  |  8 min so far  |  working out the time left", "the second step has a bar of its own");
        o.at({LONGSHOT_PREPARE_PIPELINES, 300, 300, 9000000, 9000000}, t + 560000);
        CHECK(o.fraction == 1 && o.left().empty(), "whole when it is done");
        o.at({LONGSHOT_PREPARE_UNSEEN, 30, 300, 100, 1000}, t);
        CHECK(o.words(t).find("What you have met is made, now the rest  |  10.0%  |  30 of 300") == 0, "a fourth part, which a player need not wait for");
        lx::PrepareProgress none;
        none.at({LONGSHOT_PREPARE_PIPELINES, 0, 0, 0, 0}, t);
        CHECK(none.fraction == 0 && none.left() == "working out the time left", "a step with nothing to do");
        CHECK(lx::prepare_room(0) == 5ull << 30 && lx::prepare_room(2ull << 30) == 3ull << 30 && lx::prepare_room(9ull << 30) == 1ull << 30,
              "the storage it asks for, less what is there");
        LongshotPrepareGot g{};
        g.shaders = 1, g.pipelines = 40, g.shaders_kept = 12;
        CHECK(lx::prepare_said(g, false).find("1 shader and 40 pipelines made, 12 shaders were there from before. Press Play now") != std::string::npos, "what came of it");
        g.pipelines_saved = 1, g.pipelines_kept = 7;
        CHECK(lx::prepare_said(g, false).find("12 shaders and 7 pipelines were there from before. All of it is kept, also when YeetShot closes") != std::string::npos, "pipelines on the disk");
        g.memory_short = 1;
        CHECK(lx::prepare_said(g, false).find("press Update again") != std::string::npos, "the rest of them");
        g.memory_short = g.pipelines_saved = g.pipelines_kept = 0, g.result = LONGSHOT_PREPARE_STOPPED;
        CHECK(lx::prepare_said(g, true).find("storage is nearly full") != std::string::npos && lx::prepare_said(g, false).find("goes on from there") != std::string::npos,
              "stopped for the room, or by the player");

        const fs::path cache = fs::temp_directory_path() / "longshot_test_kept";
        fs::remove_all(cache);
        fs::create_directories(cache);
        const auto store = [&](size_t bytes) { std::ofstream(cache / "longshot_d3d12_pipelines.bin", std::ios::binary) << std::string(bytes, 'x'); };
        const std::string trial_at = (cache / "longshot_d3d12_store_trial.bin").string();
        d3d::StoreTrial trial;
        store(100000);
        CHECK(!lx::pipelines_kept(cache), "no trial yet: Play asks for Precompile");
        trial.open(trial_at, 7);
        trial.set(d3d::StoreTrial::kWorks);
        CHECK(lx::pipelines_kept(cache), "the console keeps them: Play starts at once");
        store(16);
        CHECK(!lx::pipelines_kept(cache), "a store with nothing in it");
        CHECK(!lx::forget_pipelines(cache / "none"), "nothing to forget");
        store(5000);
        std::ofstream(cache / "longshot_d3d12_draws_made.bin", std::ios::binary) << "12345";
        std::ofstream(cache / "longshot_d3d12_draws.bin", std::ios::binary) << "what play asked for";
        CHECK(lx::forget_pipelines(cache) == 5005 && !lx::pipelines_kept(cache) && !fs::exists(cache / "longshot_d3d12_draws_made.bin"), "Recompile pipelines begins with none");
        CHECK(fs::exists(cache / "longshot_d3d12_draws.bin") && fs::exists(trial_at), "and keeps what play asked for, and what the console can");
        store(100000);
        trial.lost();
        CHECK(lx::pipelines_kept(cache), "on still after one loss");
        trial.set(d3d::StoreTrial::kOff);
        CHECK(!lx::pipelines_kept(cache), "a console that cannot (issue 42), whatever its file holds");
        fs::remove_all(cache);
    }
    CHECK(lx::python_noise("Failed to find real location of S:\\Program Files\\WindowsApps\\Longshot\\python\\python.exe") &&
              !lx::python_noise("Traceback (most recent call last):"),
          "Python's word on its own path is not shown as the optimiser's");
    CHECK(lx::start_words(7) == "Starting the game  |  7 s" && lx::start_words(125) == "Starting the game  |  2 min 05 s",
          "how long the game's start has taken");
    CHECK(lx::start_failed("The Direct3D 12 renderer did not start, so the game has sound and no picture.") &&
              !lx::start_failed("No picture after 60 seconds: the renderer is still starting") &&
              !lx::start_failed("rx: the Direct3D 12 back end did not start: Vulkan instead"),
          "the start's bar stops once no picture will come, not before");

    // (the Renderer row: what launcher.ini saves, what it reads back, and RX_D3D12, the switch play() gives the game
    // module before it loads it: 1 the native Direct3D 12 back end, 0 the Vulkan back end over Mesa's Dozen)
    CHECK(std::string(lx::modules::renderer_settings_key(lx::modules::Renderer::d3d12)) == "d3d12" &&
              std::string(lx::modules::renderer_settings_key(lx::modules::Renderer::vulkan_dozen)) == "vulkan",
          "the renderer's launcher.ini keys");
    CHECK(lx::modules::renderer_from_settings_key("d3d12") == lx::modules::Renderer::d3d12 &&
              lx::modules::renderer_from_settings_key("vulkan") == lx::modules::Renderer::vulkan_dozen &&
              lx::modules::renderer_from_settings_key("junk") == lx::modules::Renderer::vulkan_dozen,
          "renderer keys round-trip, junk is Vulkan + Dozen");
    CHECK(std::wstring(lx::modules::renderer_env_value(lx::modules::Renderer::d3d12)) == L"1" &&
              std::wstring(lx::modules::renderer_env_value(lx::modules::Renderer::vulkan_dozen)) == L"0",
          "RX_D3D12 is 1 only for the Direct3D 12 back end");
    CHECK(std::string(lx::modules::renderer_display_name(lx::modules::Renderer::d3d12)) == "D3D12" &&
              std::string(lx::modules::renderer_display_name(lx::modules::Renderer::vulkan_dozen)) == "Vulkan + Dozen",
          "the Renderer row's two names");

    // (the package decides: a release built for the Direct3D 12 back end alone must start on D3D12, and offer no renderer
    // whose DLLs it does not carry; one with both keeps the player's saved choice)
    using lx::modules::Renderer;
    const Renderer d3d = Renderer::d3d12, vk = Renderer::vulkan_dozen;
    CHECK(lx::modules::renderer_for_package(vk, false, true) == d3d &&
              lx::modules::renderer_for_package(d3d, false, true) == d3d &&
              lx::modules::renderer_for_package(vk, true, false) == vk &&
              lx::modules::renderer_for_package(d3d, true, false) == vk,
          "a package with one renderer starts on it, whatever was saved");
    CHECK(lx::modules::renderer_for_package(d3d, true, true) == d3d && lx::modules::renderer_for_package(vk, true, true) == vk,
          "a package with both keeps the saved renderer");
    CHECK(lx::modules::renderer_for_package(d3d, false, false) == vk,
          "a package with neither keeps the old Vulkan default (and Play says so)");
    CHECK(lx::modules::renderer_toggle(vk, false, true) == d3d && lx::modules::renderer_toggle(d3d, false, true) == d3d &&
              lx::modules::renderer_toggle(d3d, true, false) == vk && lx::modules::renderer_toggle(vk, true, false) == vk,
          "the Renderer row does not move to a renderer the package lacks");
    CHECK(lx::modules::renderer_toggle(vk, true, true) == d3d && lx::modules::renderer_toggle(d3d, true, true) == vk,
          "with both renderers the row switches and switches back");
    // (the console package's D3D12 memory defaults: low budgets, no working set capped or trimmed: the console has no
    // page file for what that puts out; Vulkan gets none)
    CHECK(lx::modules::renderer_lean_memory(d3d) && !lx::modules::renderer_lean_memory(vk),
          "the Direct3D 12 back end is started with RX_D3D12_LEAN_MEMORY on a console; the Vulkan one is not");
    {
        auto memory = [](const char* name) {
            for (const auto& [key, value] : lx::modules::renderer_memory_env(d3d))
                if (key == name) return value;
            return std::string();
        };
        CHECK(memory("HOS_WS_CAP_MB").empty() && memory("HOS_WS_FLOOR_MB") == "0" &&
                  memory("HOS_MEMORY_MB") == "9809" && memory("RX_D3D12_LEAN_MEMORY") == "1" &&
                  memory("RX_D3D12_TEXTURE_BUDGET_MB") == "512" && memory("RX_D3D12_MIRROR_MB") == "0" &&
                  memory("RX_D3D12_MIRRORS") == "0" && memory("RX_D3D12_MIRROR_PAGES") == "0" &&
                  memory("RX_D3D12_MESH_BATCH") == "0" && memory("RX_D3D12_LAZY_POOLS") == "3" &&
                  memory("RX_D3D12_MAX_RT_DIM") == "1024" && memory("RX_D3D12_MAX_MAP_DIM") == "2048" && memory("RX_D3D12_MAX_RT_DIM_ALL") == "0" &&
                  memory("RX_D3D12_MAX_VOL_DIM") == "128" && memory("RX_D3D12_MAX_VOL_DEPTH") == "0" &&
                  memory("RX_D3D12_SPLIT_SPARSE_POOLS") == "1" && memory("RX_D3D12_RECLAIM_ZERO") == "1" &&
                  memory("RX_D3D12_VIEWS") == "131072" && memory("RX_D3D12_FB_PAYLOAD_MB") == "4" &&
                  memory("HOS_RT_POOL_MB").empty() && memory("HOS_RESOURCE_BUDGET_MB") == "1856" && memory("HOS_RESOURCE_ROOM_MB") == "4096" &&
                  memory("HOS_SKIP_THREAD_NAMES").empty() && memory("HOS_DAV1D_THREADS") == "2" &&
                  memory("RX_D3D12_UPLOAD_MB") == "32" && memory("RX_D3D12_STORAGE_MB") == "8" &&
                  memory("RX_D3D12_BOUNCE_MB") == "16" && memory("RX_D3D12_VRAM_BUDGET_MB") == "0" &&
                  memory("RX_D3D12_HARD_LIMIT_MB") == "5024" &&
                  memory("RX_D3D12_PIPELINE_STORE") == "2" && memory("RX_D3D12_PIPELINE_STORE_MB") == "1024" && memory("RX_D3D12_TARGET_POOL_MB") == "64" &&
                  memory("RX_D3D12_BOUNCE_HOMES") == "0" && memory("RX_D3D12_BOUNCE_CAP_MB") == "2" &&
                  memory("RX_D3D12_LIVE_BOUNCE").empty() && memory("RX_D3D12_WORKERS") == "3" && memory("RX_D3D12_BIAS_BITS") == "5" && memory("RX_D3D12_DRAWS_AHEAD") == "30" &&
                  memory("RX_D3D12_COMPUTE_WAIT") == "1" && memory("RX_D3D12_CRUMBS") == "1" && memory("RX_D3D12_SKIP_HUNG") == "1" &&
                  memory("RX_D3D12_LEAVE_OUT") == "78ccf14779ec3efb,abccf81b45c5eb50" &&
                  memory("RX_D3D12_PIPE_WAIT_S") == "20" && memory("RX_D3D12_STALL_S") == "20" && memory("RX_D3D12_PIPES_AHEAD") == "1" &&
                  memory("RX_D3D12_COMPUTE_TABLE_ALONE") == "1" && memory("RX_D3D12_SSBO_LOOP") == "1" &&
                  memory("RX_D3D12_STUCK_S") == "15" && memory("RX_D3D12_COMPUTE_MOST_KB") == "216" && memory("RX_D3D12_WARM_COMPUTE") == "1" &&
                  memory("RX_D3D12_WS_TRIM_MB") == "0",
              "the Direct3D 12 low-memory profile sets the verified <5 GB Series S caps, sparse split, zero reclaim, rings and tight caches");
        CHECK(lx::modules::renderer_memory_env(vk).empty(), "the Vulkan back end gets no D3D12 memory switches");
    }
    CHECK(lx::series_s().memory_mb < lx::series_x().memory_mb && lx::series_s().compile_jobs < lx::series_x().compile_jobs,
          "the Series S asks for less than the Series X");
    CHECK(lx::series_s().memory_mb == 5120 && lx::series_s().renderer_memory_mb == 2048 && lx::series_s().compile_jobs == 1 &&
              lx::renderer_memory_cap_mb(lx::series_s(), 5ull << 30) == 2048 &&
              profile_env(lx::series_s(), "RX_VK_VRAM_MB") == "768" &&
              profile_env(lx::series_s(), "RX_VK_MIRROR_MB") == "256" &&
              profile_env(lx::series_s(), "RX_VK_IMAGE_PREALLOC") == "0" &&
              profile_env(lx::series_s(), "RX_VK_WORKERS") == "1" &&
              profile_env(lx::series_s(), "RX_VK_LOAD_WORKERS") == "1",
          "the Series S profile caps renderer memory and limits worker concurrency");
    CHECK(lx::series_x().renderer_memory_mb == 4096 &&
              lx::renderer_memory_cap_mb(lx::series_x(), 5ull << 30) == 2560 &&
              lx::renderer_memory_cap_mb(lx::series_x(), 8ull << 30) == 4096 &&
              lx::renderer_memory_cap_mb(lx::series_x(), 1ull << 20) == 1 &&
              lx::renderer_memory_cap_mb(lx::series_x(), 0) == 2048 &&
              profile_env(lx::series_x(), "RX_VK_WORKERS") == "2" &&
              profile_env(lx::series_x(), "RX_VK_LOAD_WORKERS") == "2" &&
              profile_env(lx::series_x(), "RX_VK_MIRROR_MB") == "512",
          "the Series X profile scales its renderer cap to the expected app limit");

    // (settings/launcher.ini, which the game reads over its own settings: longshot-game settings_now.rs tests that side of it)
    CHECK(lx::game_settings(lx::series_s(), "1920x1080") ==
              "quality_preset=1\nresolution=4\nupscaling=0\nsharpness=30\nframe_pacing=1\ngame_speed=1\nmemory_budget=1\n"
              "frame_rate_cap=0\nhandheld_profile=0\nanisotropic_filtering=0\noutput_res=1920x1080\n",
          "the game gets the mode's settings and the Output resolution row's");
    CHECK(lx::game_settings(lx::series_x(), "1280x720").find("quality_preset=2\n") == 0, "another mode, another preset");
    {
        const auto ends = [](const std::string& s, const std::string& with) {
            return s.size() >= with.size() && s.compare(s.size() - with.size(), with.size(), with) == 0;
        };
        CHECK(ends(lx::game_settings(lx::series_s(), "1280x720", "pt-BR", "full"),
                   "output_res=1280x720\ngame_language=pt-BR\nfps_counter=1\nfps_counter_load=1\n") &&
                  ends(lx::game_settings(lx::series_s(), "1280x720", "", "fps"), "1280x720\nfps_counter=1\nfps_counter_load=0\n") &&
                  ends(lx::game_settings(lx::series_s(), "1280x720", "ja", "off"), "ja\nfps_counter=0\nfps_counter_load=0\n"),
              "the game gets the language and the overlay chosen in the launcher, and no line for one left to the game");
        CHECK(ends(lx::game_settings(lx::series_s(), "1280x720", "", "", "fsr31"), "1280x720\ndlss=3\n") &&
                  ends(lx::game_settings(lx::series_s(), "1280x720", "", "", "fsr1"), "1280x720\ndlss=0\n"),
              "the game gets the upscaler chosen in the launcher, by its Upscaler row's value");
        CHECK(ends(lx::game_settings(lx::series_s(), "1280x720", "", "", "fsr31", "on"), "dlss=3\nframe_generation=2\n") &&
                  ends(lx::game_settings(lx::series_s(), "1280x720", "", "", "", "off"), "1280x720\nframe_generation=0\n"),
              "and frame generation, by its row's value");
        lx::AppSettings s;
        s.game_language = "es-419", s.overlay = "full", s.upscaler = "fsr31", s.frame_generation = "on";
        const lx::AppSettings back = lx::parse_settings(lx::format_settings(s));
        CHECK(back.game_language == "es-419" && back.overlay == "full" && back.upscaler == "fsr31" && back.frame_generation == "on", "all four are kept");
        const lx::AppSettings junk = lx::parse_settings("game_language=xx\noverlay=loud\nupscaler=fsr9\nframe_generation=9\n");
        CHECK(junk.game_language.empty() && junk.overlay.empty() && junk.upscaler.empty() && junk.frame_generation.empty(), "a language the game has not, or no overlay, is as set in the game");
        lx::reset_tuning_defaults(s);
        CHECK(s.game_language == "es-419" && s.overlay == "full" && s.upscaler == "fsr31" && s.frame_generation == "on", "Reset defaults leaves them");
        CHECK(lx::game_languages().size() == 17 && std::string(lx::language_name("zh-Hans")) == "Chinese (Simplified)" &&
                  std::string(lx::language_name("")) == "As set in the game",
              "the game's 16 languages");
    }
    {   // (the Recommended row)
        CHECK(lx::scene_size(lx::series_s(), "1280x720") == "640x360" && lx::scene_size(lx::series_x(), "1280x720") == "960x540" &&
                  lx::scene_size(lx::series_s(), "1920x1080") == "960x540" && lx::scene_size(lx::series_s(), "") == "",
              "the 3D's size, as the mode's share of the output");
        lx::Profile two_thirds = lx::series_s(), its_own = two_thirds;
        two_thirds.options = {{"resolution", "3"}}, its_own.options = {{"resolution", "0"}};
        CHECK(lx::scene_size(two_thirds, "1280x720") == "854x480" && lx::scene_size(its_own, "1280x720").empty(), "two thirds, and the game's own choice");
        lx::AppSettings s = lx::parse_settings("mode=series_x\nromfs=E:\\romfs\noutput_res=1920x1080\nshadow_res=2048\ntex_budget_mb=64\nupscaler=fsr31\n"
                                               "frame_generation=on\ngame_language=de\noverlay=fps\nskip_title=1\nskip_movies=1\nvram_log=1\nbuild_storage=internal\n");
        lx::recommend(s);
        CHECK(s.output_res == "1280x720" && s.shadow_res == 1024 && s.tex_budget_mb == 512 && s.upscaler == "fsr1" && s.frame_generation == "off",
              "Recommended sets what costs speed or memory");
        CHECK(s.mode == lx::Mode::series_x && s.romfs == "E:\\romfs" && s.game_language == "de" && s.overlay == "fps" && s.skip_title &&
                  s.skip_movies && s.vram_log && s.build_storage == "internal",
              "and leaves the player's own choices");
        lx::AppSettings fresh;   // (a new install: the same tuning, so nothing but the two rows' own words differs)
        lx::AppSettings pressed;
        lx::recommend(pressed);
        pressed.upscaler.clear(), pressed.frame_generation.clear();
        CHECK(lx::format_settings(fresh) == lx::format_settings(pressed), "a new install starts with the recommended settings");
    }
    CHECK(profile_env(lx::series_s(), "RX_VK_AUTO_PRESET") == "0" && profile_env(lx::series_x(), "RX_VK_AUTO_PRESET") == "0",
          "a first start's Auto does not take the mode's place");
    {
        const std::string toml = "[graphics]\nsharpness = 40\n\n[lines]\nlauncher_read = \"quality_preset=1;output_res=1280x720\"\n"
                                 "launcher_reads = 2\nkey_b = 66\n";
        CHECK(lx::forget_game_settings(toml) == "[graphics]\nsharpness = 40\n\n[lines]\nlauncher_reads = 2\nkey_b = 66\n",
              "Reset defaults makes the game take them again, and leaves the player's other settings");
        CHECK(lx::forget_game_settings("").empty() && lx::forget_game_settings("a = 1\n") == "a = 1\n", "nothing to forget, nothing changed");
    }

    // (launcher.log)
    {
        const fs::path dir = fs::temp_directory_path() / "longshot-launcher-log";
        fs::remove_all(dir);
        const fs::path file = dir / "Longshot" / "launcher.log", old = dir / "Longshot" / "launcher_previous.log";
        const auto read = [](const fs::path& p) {
            std::ifstream f(p, std::ios::binary);
            std::string s((std::istreambuf_iterator<char>(f)), {});
            std::erase(s, '\r');
            return s;
        };
        std::tm t{};
        t.tm_year = 126, t.tm_mon = 11, t.tm_mday = 27, t.tm_hour = 22, t.tm_min = 5, t.tm_sec = 9;
        {
            lx::LauncherLog log;
            log.add(file, "one", "Longshot v1, Xbox Series S", t);
            log.add(file, "two", "Longshot v1, Xbox Series S", t);
        }
        const std::string first = "\n==== Longshot v1, Xbox Series S, 2026-12-27 22:05:09 ====\n22:05:09  one\n22:05:09  two\n";
        CHECK(read(file) == first, "launcher.log says which app, console and time it is once, and each line's time");
        lx::LauncherLog().add(file, "three", "b", t);
        CHECK(read(file) == first + "\n==== b, 2026-12-27 22:05:09 ====\n22:05:09  three\n" && !fs::exists(old), "the next start is added to it");
        std::ofstream(file, std::ios::app) << std::string(lx::LauncherLog::kMost, 'x');
        for (int i = 0; i < 2; ++i) {   // (twice: over the previous one there is)
            std::ofstream(file, std::ios::app) << std::string(lx::LauncherLog::kMost, 'x');
            lx::LauncherLog().add(file, "four", "c", t);
            CHECK(read(file) == "\n==== c, 2026-12-27 22:05:09 ====\n22:05:09  four\n" && fs::file_size(old) > lx::LauncherLog::kMost,
                  "a long one is kept once, and begun again");
        }
        lx::LauncherLog lost;   // (a drive that is not there: nothing thrown; there again, its first line says it all)
        std::ofstream(dir / "file") << "x";
        lost.add(dir / "file" / "launcher.log", "x", "d", t);
        fs::remove(dir / "file");
        lost.add(dir / "file" / "launcher.log", "y", "d", t);
        CHECK(read(dir / "file" / "launcher.log").find("==== d,") == 1, "a drive that comes back gets the line about the app too");
        fs::remove_all(dir);
    }

    // (the game's last run: what the next start says of one that nobody closed)
    {
        const fs::path dir = fs::temp_directory_path() / "longshot-last-run", file = dir / "last_run.txt";
        fs::remove_all(dir);
        fs::create_directories(dir);
        CHECK(!lx::LastRun(file).before().crashed, "no run before: nothing to say");
        {
            lx::LastRun run(file);
            run.status("status: too early");
            CHECK(!fs::exists(file), "a status with no game kept nothing");
            run.started("v4.0.43.0");
            run.status("status: 22:05:09, 3:00 in: 4100 MB in use");
            CHECK(!run.before().crashed && fs::exists(file), "the run that goes on is not the one before");
        }
        const lx::LastRun::Before said = lx::LastRun(file).before();
        CHECK(said.crashed && said.version == "v4.0.43.0" && said.status.find("4100 MB in use") != std::string::npos, "a game that just stopped is told, with its last status");
        CHECK(!lx::LastRun(file).before().crashed, "and once");
        {
            lx::LastRun run(file);
            run.started("v");
            run.suspended(true);
        }
        CHECK(!lx::LastRun(file).before().crashed, "one the console froze first was closed as usual");
        {
            lx::LastRun run(file);
            run.started("v4.1.1.140", 18739);
            run.status("status: 10:28:32, 30:00 in: 4680 MB in use (most 5022) of 5120");
            run.suspended(true);
        }
        const lx::LastRun::Before paused = lx::LastRun(file).before();
        CHECK(!paused.crashed && paused.paused && paused.free_mb == 18739 && paused.version == "v4.1.1.140" && lx::status_mb(paused.status) == 4680,
              "but what it had is kept, for the storage to say more");
        CHECK(!lx::LastRun(file).before().paused, "once too");
        {   // (what the graphics processor did last speaks against a program at the next start: only after a crash)
            const fs::path diary = dir / "d3d12_gpu_last.txt";
            const std::vector<lx::LastMinute::Sample> memory{{"10:28:47", 4700, 4600, 130}};
            const auto left = [&](const lx::LastRun::Before& run, uint64_t free_now) {
                std::ofstream(diary) << "still 24";
                const lx::RunEnd end = lx::run_end(run, free_now, memory, diary);
                return std::tuple(end.crashed, end.copy_mb, fs::exists(diary));
            };
            CHECK(left(paused, 18739) == std::tuple(false, 0u, false), "the player closed it: a program that stood still then is not left out");
            CHECK(left(paused, 14039) == std::tuple(true, 4700u, true), "the console closed it, and kept a copy: the report and the next start read it");
            CHECK(left({true, "v", "status"}, 18739) == std::tuple(true, 0u, true), "it crashed: so too");
            CHECK(left({}, 18739) == std::tuple(false, 0u, true), "no run before: nothing to judge");
        }
        {
            lx::LastRun run(file);
            run.started("v");
            run.suspended(true), run.suspended(false);
        }
        CHECK(lx::LastRun(file).before().crashed, "but not one that went on after it");
        {
            lx::LastRun run(file);
            run.started("v");
            CHECK(run.crashed() && !run.crashed(), "a crash is noted once");
            run.suspended(true);
        }
        CHECK(lx::LastRun(file).before().crashed, "and stays one as the console freezes the app to start it again");
        {
            lx::LastRun run(file);
            run.started("v");
            run.ended();
            CHECK(!run.crashed(), "a crash after the game closed starts nothing again");
            run.status("status: late");
            run.suspended(false);
        }
        CHECK(!fs::exists(file) && !lx::LastRun(file).before().crashed, "a game that ended itself leaves nothing");
        fs::remove_all(dir);
    }

    // (launcher.ini: what the launcher saves and reads back -- the mode, the renderer and the two chosen folders)
    {
        lx::AppSettings s;
        s.mode = lx::Mode::series_x;
        s.renderer = lx::modules::Renderer::d3d12;
        s.romfs = "E:\\OoT\\romfs";
        s.exefs = "E:\\OoT\\exefs";
        const std::string text = lx::format_settings(s);
        CHECK(text == "mode=series_x\nrenderer=d3d12\nromfs=E:\\OoT\\romfs\nexefs=E:\\OoT\\exefs\n",
              "launcher.ini is written in the launcher's order");
        const lx::AppSettings back = lx::parse_settings(text);
        CHECK(back.mode == lx::Mode::series_x && back.renderer == lx::modules::Renderer::d3d12 && back.romfs == s.romfs &&
                  back.exefs == s.exefs,
              "launcher.ini round-trips its four lines");
        const lx::AppSettings crlf = lx::parse_settings("mode=auto\r\nrenderer=vulkan\r\nromfs=D:\\g\\romfs\r\nexefs=\r\n");
        CHECK(crlf.mode == lx::Mode::automatic && crlf.renderer == lx::modules::Renderer::vulkan_dozen &&
                  crlf.romfs == "D:\\g\\romfs" && crlf.exefs.empty(),
              "a Windows line ending and an empty folder are read");
        const lx::AppSettings junk = lx::parse_settings("mode=series_z\nrenderer=metal\n");
        CHECK(junk.mode == lx::Mode::automatic && junk.renderer == lx::modules::Renderer::vulkan_dozen,
              "a mode or renderer this version does not know falls back to the safe one");
        const lx::AppSettings legacy = lx::parse_settings("game=D:\\games\\OoT\n");
        CHECK(legacy.romfs == "D:\\games\\OoT\\romfs" && legacy.exefs == "D:\\games\\OoT\\exefs",
              "an old game= line still gives its romfs and exefs folders");
        const lx::AppSettings separate = lx::parse_settings("game=D:\\old\nromfs=E:\\new\\romfs\n");
        CHECK(separate.romfs == "E:\\new\\romfs" && separate.exefs == "D:\\old\\exefs",
              "a saved folder wins over the old line's");
        lx::AppSettings custom;
        custom.mode = lx::Mode::series_s;
        custom.renderer = d3d;
        custom.output_res = "1536x864";
        custom.shadow_res = 512;
        custom.rt_pool_mb = 768;
        custom.vram_budget_mb = 512;
        custom.tex_budget_mb = 32;
        custom.max_rt_dim = 1600;
        custom.max_vol_dim = 256;
        custom.max_vol_depth = 64;
        custom.hard_limit_mb = 4800;
        custom.skip_title = true;
        CHECK(std::string(lx::skipped_threads(custom)).empty(), "Rumble ON: every thread of the game's starts");
        custom.skip_movies = true;
        CHECK(std::string(lx::skipped_threads(custom)) == "VibrationThread", "Rumble OFF: the vibration thread does not");
        custom.reclaim_zero = false;
        custom.split_sparse = false;
        custom.occlusion_queries = true;
        custom.ground_tiles = true;
        custom.vram_log = true;
        custom.build_storage = "internal";
        custom.log_storage = "internal";
        custom.launcher_language = "pl";
        const lx::AppSettings parsed = lx::parse_settings(lx::format_settings(custom));
        CHECK(parsed.output_res == "1536x864" && parsed.shadow_res == 512 && parsed.rt_pool_mb == 768 &&
                  parsed.vram_budget_mb == 512 &&
                  parsed.tex_budget_mb == 32 && parsed.max_rt_dim == 1600 && parsed.max_vol_dim == 256 &&
                  parsed.max_vol_depth == 64 && parsed.hard_limit_mb == 4800 && parsed.skip_title && parsed.skip_movies &&
                  !parsed.reclaim_zero && !parsed.split_sparse && parsed.occlusion_queries && parsed.ground_tiles && parsed.vram_log &&
                  parsed.build_storage == "internal" &&
                  parsed.log_storage == "internal" && parsed.launcher_language == "pl",
              "launcher.ini round-trips all Graphics and Advanced tuning settings");
        lx::AppSettings reset = parsed;
        lx::reset_tuning_defaults(reset);
        CHECK(reset.mode == lx::Mode::series_s && reset.renderer == d3d && reset.output_res == "1280x720" &&
                  reset.rt_pool_mb == 0 && reset.vram_budget_mb == 0 && reset.tex_budget_mb == 512 &&
                  reset.max_rt_dim == 1024 && reset.shadow_res == 1024 && reset.hard_limit_mb == 5024 &&
                  reset.max_vol_dim == 128 && reset.max_vol_depth == 0 && reset.reclaim_zero &&
                  reset.split_sparse && !reset.occlusion_queries && !reset.ground_tiles && !reset.skip_movies && !reset.vram_log &&
                  reset.build_storage == "internal" &&
                  reset.log_storage == "internal" && reset.launcher_language == "pl",
              "reset_tuning_defaults restores the verified <5 GB Series S profile without losing mode/renderer");
        CHECK(lx::log_folder("E:/", "Q:/LocalState", "external") == fs::path("E:/") / "Longshot" &&
                  lx::log_folder("E:/", "Q:/LocalState", "internal") == fs::path("Q:/LocalState") / "Longshot" &&
                  lx::log_folder({}, "Q:/LocalState", "external") == fs::path("Q:/LocalState") / "Longshot",
              "log_folder picks external USB drive or internal LocalState, falling back to internal without a drive");
    }

    // (a console as fast per thread as the PC, one file at a time: the PC's 15 minutes times its 24 threads, scaled by
    // 587 ms with all threads against 259 ms on one)
    const double h = lx::build_hours(15, 587, 24, 259, 1);
    CHECK(h > 2.5 && h < 2.9, "the build estimate scales by threads and benchmark");
    CHECK(lx::build_hours(15, 587, 24, 259, 2) < h, "two files at a time is quicker");
    CHECK(lx::build_hours(0, 587, 24, 259, 1) == 0, "no estimate without figures");

    const fs::path drive = fs::temp_directory_path() / "longshot_xbox_test_drive";
    const fs::path other_drive = fs::temp_directory_path() / "longshot_xbox_test_drive_other";
    fs::remove_all(drive);
    fs::remove_all(other_drive);
    touch(drive / "OoT" / "romfs" / "a.bin", 1000);
    touch(drive / "OoT" / "exefs" / "main", 10);
    touch(drive / "games" / "copy2" / "romfs" / "b.bin", 500);
    touch(drive / "games" / "copy2" / "exefs" / "main", 10);
    touch(other_drive / "only-exefs" / "exefs" / "main", 10);
    touch(drive / "a" / "b" / "c" / "romfs" / "deep.bin", 1);   // (three levels down: past the search)
    touch(drive / "a" / "b" / "c" / "exefs" / "main", 1);
    touch(drive / "half" / "romfs" / "x.bin", 1);                // (no exefs\main)
    touch(drive / "Longshot" / "work" / "romfs" / "y.bin", 1);   // (the build's own folder is never a game)
    touch(drive / "Longshot" / "work" / "exefs" / "main", 1);
    touch(drive / "Longshot" / "game" / "romfs" / "c.bin", 250);
    touch(drive / "Longshot" / "game" / "romfs-optimised" / "optimised.bin", 50);
    touch(drive / "Longshot" / "game" / "romfs-optimised-2" / "half.bin", 5);   // (the app was closed while it made this copy)
    touch(drive / "Longshot" / "game" / "romfs-optimised-2" / "Longshot-optimising.txt", 1);
    touch(drive / "Longshot" / "game" / "ExeFS" / "main", 10);
    auto romfs = lx::find_romfs_folders({drive});
    bool oot = false, copy2 = false, half = false, installed_romfs = false, optimised_romfs = false;
    for (const auto& f : romfs) {
        oot |= f.folder == drive / "OoT" / "romfs" && lx::folder_bytes(f.folder) == 1000;
        copy2 |= f.folder == drive / "games" / "copy2" / "romfs" && lx::folder_bytes(f.folder) == 500;
        half |= f.folder == drive / "half" / "romfs" && lx::folder_bytes(f.folder) == 1;
        installed_romfs |= f.folder == drive / "Longshot" / "game" / "romfs" && lx::folder_bytes(f.folder) == 250;
        optimised_romfs |= f.folder == drive / "Longshot" / "game" / "romfs-optimised" && lx::folder_bytes(f.folder) == 50;
    }
    CHECK(romfs.size() == 5 && oot && copy2 && half && installed_romfs && optimised_romfs,
          "ROMFS folders include Longshot/game and its full romfs-optimised output, not an unfinished one nor the build work folder");
    {   // (an optimised copy of before 4.0.43: its original is the ROMFS with the same size table, until its own is lowered)
        const fs::path source = drive / "OoT" / "romfs", copy = drive / "Longshot" / "game" / "romfs-optimised";
        const auto table = [](const fs::path& r) { return r / "System" / "Resource" / "ResourceSizeTable.Product.110.rsizetable.zs"; };
        const std::vector<fs::path> found = {copy, drive / "games" / "copy2" / "romfs", source};
        CHECK(lx::optimised_copy(copy) && !lx::optimised_copy(source) && lx::original_of(copy, found).empty(), "no table, no original");
        touch(table(source), 300);
        touch(table(copy), 300);
        touch(table(drive / "games" / "copy2" / "romfs"), 200);   // (another game's)
        for (const fs::path& r : {source, copy})   // (a name that Windows' own code page cannot write: string() threw for it)
            touch(r / "System" / "Resource" / fs::path(L"\u30bc\u30eb\u30c0 \u017b.zs"), 10);
        CHECK(lx::original_of(copy, found) == source, "an optimised copy's original is found by its size table");
        CHECK(lx::original_of(copy, {copy, drive / "games" / "copy2" / "romfs"}).empty(), "and is not guessed when it is not there");
        touch(table(copy), 290);
        CHECK(lx::original_of(copy, found).empty(), "a copy whose table is lowered needs nothing");
        CHECK(lx::optimised_by_old_tool(copy) && !lx::optimised_by_old_tool(source), "a copy without the texture tool's mark is an old one, the original is none");
        touch(copy / "YeetShot-mips.txt", 2);
        CHECK(!lx::optimised_by_old_tool(copy), "and one with it is not");
        fs::remove(copy / "YeetShot-mips.txt");
    }
    const auto exefs = lx::find_exefs_folders({drive, other_drive});
    bool oot_exefs = false, copy2_exefs = false, separate_exefs = false, installed_exefs = false;
    for (const auto& f : exefs) {
        oot_exefs |= f.folder == drive / "OoT" / "exefs";
        copy2_exefs |= f.folder == drive / "games" / "copy2" / "exefs";
        separate_exefs |= f.folder == other_drive / "only-exefs" / "exefs" && f.drive_root == other_drive;
        installed_exefs |= f.folder == drive / "Longshot" / "game" / "ExeFS";
    }
    CHECK(exefs.size() == 4 && oot_exefs && copy2_exefs && separate_exefs && installed_exefs,
          "ExeFS folders include Longshot/game and can be on another drive");
    CHECK(lx::module_path(drive) == drive / "Longshot" / "game" / "longshot_game.dll", "the module's place on the drive");
    // (issue 15: an update's build failed to link, and the module of the version before went on being played, unsaid)
    {
        std::error_code e;
        fs::create_directories(lx::game_out(drive), e);
        CHECK(lx::built_with(drive).empty(), "a module no finished build named has no version");
        { std::ofstream(lx::built_with_path(drive), std::ios::binary) << "v4.0.43.0\r\n"; }
        CHECK(lx::built_with(drive) == "v4.0.43.0", "the version that built the module is read back");
        CHECK(lx::old_module_note("v4.0.43.0", "v4.0.43.0").empty() && lx::old_module_note("", "").empty(),
              "this version's own module is not warned about");
        CHECK(lx::old_module_note("v4.0.39.0", "v4.0.43.0").find("controller") != std::string::npos,
              "an old game's note says why the controller may do nothing");
        CHECK(lx::old_module_note("v4.0.39.0", "v4.0.43.0").find("v4.0.39.0") != std::string::npos &&
                  lx::old_module_note("", "v4.0.43.0").find("choose Update") != std::string::npos,
              "an older version's module is, with what to press");
        // (issue 89: a game built by 4.3.0 in an app of 4.4.0 closed each time the save was loaded, which the player took for a broken save)
        const std::string ask = lx::play_old_module("v4.3.0.180", "v4.5.3.0");
        CHECK(ask.find("v4.3.0.180") != std::string::npos && ask.find("press Update") != std::string::npos && ask.find("press Play again") != std::string::npos &&
                  ask.find("saves") != std::string::npos,
              "Play asks once before it starts a game another version built, and says what to press");
        CHECK(!lx::play_old_module("", "v4.5.3.0").empty(), "one of an app before 4.0.43 too");
        CHECK(lx::play_old_module("v4.5.3.0", "v4.5.3.0").empty() && lx::play_old_module("v4.3.0.180", "").empty(), "this version's own game starts at once");
    }
    CHECK(lx::shader_cache_folder(drive) == drive / "cache" && lx::shader_cache_folder("S:/state").string().find("WindowsApps") == std::string::npos,
          "the shader cache is in the app's own folder");
    CHECK(lx::work_folder(drive) == drive / "Longshot" / "work" && lx::game_out(drive) == drive / "Longshot" / "game" &&
              lx::module_path(drive).parent_path() == lx::game_out(drive),
          "build output and the module stay under Longshot on the ROMFS drive");

    // (how far the search goes, and what it passes over: its depth, its folder names' case, Windows' own folders)
    const fs::path depth_drive = fs::temp_directory_path() / "longshot_xbox_test_depth";
    fs::remove_all(depth_drive);
    touch(depth_drive / "one" / "romfs" / "a.bin", 1);
    touch(depth_drive / "two" / "three" / "romfs" / "b.bin", 1);
    touch(depth_drive / "four" / "five" / "six" / "romfs" / "c.bin", 1);
    const auto by_default = lx::find_romfs_folders({depth_drive});
    CHECK(by_default.size() == 2 && by_default[0].folder == depth_drive / "one" / "romfs" &&
              by_default[1].folder == depth_drive / "two" / "three" / "romfs",
          "the default search finds romfs two folders down, not three, and sorts them");
    CHECK(lx::find_romfs_folders({depth_drive}, 1).size() == 1, "a depth of one stops below the first level");
    CHECK(lx::find_romfs_folders({depth_drive}, 3).size() == 3, "a deeper search finds the third-level folder");
    touch(depth_drive / "Case" / "ROMFS" / "a.bin", 2);
    touch(depth_drive / "System Volume Information" / "romfs" / "a.bin", 1);
    touch(depth_drive / "$RECYCLE.BIN" / "romfs" / "a.bin", 1);
    bool case_found = false, system_found = false;
    for (const auto& f : lx::find_romfs_folders({depth_drive})) {
        case_found |= f.folder == depth_drive / "Case" / "ROMFS" && lx::folder_bytes(f.folder) == 2;
        const std::wstring parent = f.folder.parent_path().filename().wstring();
        system_found |= parent == L"System Volume Information" || parent == L"$RECYCLE.BIN";
    }
    CHECK(case_found, "a ROMFS folder's name is matched whatever its case");
    CHECK(!system_found, "Windows' own folders on the drive are skipped");
    // (an ExeFS folder needs its main file; its name's case does not matter)
    touch(depth_drive / "good" / "exefs" / "main", 10);
    touch(depth_drive / "mixed" / "ExeFS" / "main", 11);
    touch(depth_drive / "nomain" / "exefs" / "other.bin", 12);
    const auto exefs_found = lx::find_exefs_folders({depth_drive});
    bool good = false, mixed = false, nomain = false;
    for (const auto& f : exefs_found) {
        good |= f.folder == depth_drive / "good" / "exefs" && f.drive_root == depth_drive;
        mixed |= f.folder == depth_drive / "mixed" / "ExeFS";
        nomain |= f.folder == depth_drive / "nomain" / "exefs";
    }
    CHECK(exefs_found.size() == 2 && good && mixed && !nomain,
          "an ExeFS folder needs main, whatever the case of its name, and its size is not counted");
    fs::remove_all(depth_drive);
    fs::remove_all(drive);
    fs::remove_all(other_drive);

    // (which folders the rows start on. The player of that photo had three ROMFS folders, the one in Longshot/game not whole)
    {
        const fs::path d = fs::temp_directory_path() / "longshot_xbox_test_choice", game = d / "Longshot" / "game";
        fs::remove_all(d);
        const auto whole = [](const fs::path& romfs, const char* heap) {
            touch(romfs / "Pack" / "ZsDic.pack.zs", 1);
            touch(romfs / "System" / "Resource" / "a", 1);
            touch(romfs / "System" / "HeapSize" / heap, 1);
        };
        touch(d / "Dump" / "ExeFS" / "main", 1);
        touch(game / "ExeFS" / "main", 1);
        touch(game / "romfs" / "Pack" / "ZsDic.pack.zs", 1);   // (a copy broken off)
        whole(game / "romfs-optimised", "Product.Nin_Ounce_NVN2.HeapDef.byml.zs");
        whole(game / "romfs-optimised-2", "Default.Nin_Ounce_NVN2.HeapDef.byml.zs");
        const auto found_romfs = lx::find_romfs_folders({d}), found_exefs = lx::find_exefs_folders({d});
        CHECK(found_romfs.size() == 3 && found_exefs.size() == 2 && found_romfs[0].missing == "System/Resource" && found_romfs[1].missing.empty() &&
                  found_romfs[2].missing.empty(),
              "a ROMFS that is not whole is known by the first file it lacks");
        const auto pick = [&](const fs::path& r, const fs::path& e) {
            const auto c = lx::choose_folders(found_romfs, found_exefs, r, e);
            return std::pair(found_romfs[c.romfs].folder.filename().string(), found_exefs[c.exefs].folder.parent_path().filename().string());
        };
        CHECK(pick({}, {}) == std::pair(std::string("romfs-optimised"), std::string("game")), "the first choice is a whole ROMFS and the ExeFS beside it");
        CHECK(pick(game / "romfs", d / "Dump" / "ExeFS") == std::pair(std::string("romfs-optimised"), std::string("Dump")),
              "a last choice that is not whole gives way to one that is; the ExeFS stays the player's");
        CHECK(pick(game / "romfs-optimised-2", {}) == std::pair(std::string("romfs-optimised-2"), std::string("game")),
              "the player's last choice is kept");
        const std::vector<lx::DataFolder> broken(found_romfs.begin(), found_romfs.begin() + 1);
        CHECK(lx::choose_folders(broken, found_exefs, {}, {}).romfs == 0 && lx::choose_folders({}, {}, {}, {}).romfs == -1,
              "the only ROMFS there is chosen, whole or not; none when there is none");
        fs::remove_all(d);
    }

    // (the Activity's messages. A player's photo of 4.0.43 shows an error cut after its second line, before the words that
    // say what to do, with most of the box empty)
    {
        const auto five = lx::place_notes({20, 20, 20, 90, 20}, 400, 10);
        CHECK(five.size() == 5 && five[0].note == 0 && five[0].y == 0 && five[3].y == 90 && five[3].h == 90 && five[4].y == 190,
              "a long message has all its lines, and the next one goes under them");
        const auto full = lx::place_notes({20, 20, 20, 90, 20}, 150, 10);
        CHECK(full.size() == 3 && full[0].note == 2 && full[0].y == 0 && full[2].note == 4 && full[2].y + full[2].h == 150,
              "a box that is too small loses its oldest messages");
        const auto one = lx::place_notes({20, 900}, 300, 10);
        CHECK(one.size() == 1 && one[0].note == 1 && one[0].h == 300, "the newest message is there, however long");
        CHECK(lx::place_notes({}, 300, 10).empty(), "no message, nothing to place");
    }

    // (a call for the window's thread: its answer comes back; one that thread comes to after the wait is over is not run, and
    // one still running then finishes on what it owns. With the caller's own variables both wrote to a stack frame that was gone)
    {
        using namespace std::chrono_literals;
        auto now = [](std::function<void()> run) { std::thread(run).join(); };
        CHECK(lx::call_waited<int>(now, [] { return 7; }, 5s) == 7, "a waited call's answer comes back");
        CHECK(!lx::call_waited<int>(now, []() -> int { throw 1; }, 5s) &&
                  !lx::call_waited<int>([](std::function<void()>) { throw 1; }, [] { return 7; }, 5s),
              "a waited call that throws, or a thread that takes none, gives nothing");
        std::function<void()> late;
        auto ran = std::make_shared<std::atomic<int>>(0);
        const bool nothing = !lx::call_waited<int>([&](std::function<void()> run) { late = std::move(run); }, [ran] { return ++*ran; }, 20ms);
        late();
        CHECK(nothing && *ran == 0, "a waited call given up is not run afterwards");
        std::thread slow;
        const bool over = !lx::call_waited<int>([&](std::function<void()> run) { slow = std::thread(run); },
                                                [ran] { std::this_thread::sleep_for(200ms); return ++*ran; }, 20ms);
        slow.join();
        CHECK(over && *ran == 1, "a waited call still running when the wait ends finishes by itself");
    }

    test_app_type();
    test_memory_limit();
    test_page_marks();
    test_graphics_retry();
    test_page_cover();
    test_last_minute();
    test_crash_report();
    test_save_backup();
    test_update();

    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures != 0;
}
