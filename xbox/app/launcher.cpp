// Longshot on Xbox Series X|S: the launcher. One screen, driven by the controller (or a keyboard):
//
//   Console     the model, read from the console (GetGamingDeviceModelInformation), and the memory it gives the app
//   Mode        Auto, Series S or Series X: the game's settings and the builder's pace for that console (profiles.h)
//   Game files  the player's romfs and exefs folders, found on their USB drive (game_files.h)
//   Build       uses the package's Python and llvm-mingw toolchain to build the game from them on the console
//   Update      looks for a newer launcher on GitHub and shows how to install it, or builds what changed in the game (update.h)
//   Play        loads the game module the build left on the drive (xbox/loader), and will start the game
//
// The mode's settings go to settings\launcher.ini in LocalState at each start of the game, which reads them over its own.
#include <windows.h>
#include <d2d1_3.h>
#include <d3d11_3.h>
#include <dwrite_3.h>
#include <dxgi1_6.h>
#include <gamingdeviceinformation.h>
#include <wincodec.h>

#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Display.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.System.Display.h>
#include <winrt/Windows.System.Profile.h>
#include <winrt/Windows.System.UserProfile.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Windows.Web.Http.Headers.h>
#include <winrt/Windows.Web.Http.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "../../gpu/d3d12/d3d_ends.h"
#include "../loader/pe_loader.h"
#include "../probe/bench.h"
#include "build_progress.h"
#include "optimise_progress.h"
#include "prepare_progress.h"
#include "dcomp_shim.h"
#include "game_files.h"
#include "graphics_retry.h"
#include "gamepad_keys.h"
#include "crash_report.h"
#include "last_run.h"
#include "page_cover.h"
#include "launcher_log.h"
#include "memory_limit.h"
#include "page_marks.h"
#include "modules.h"
#include "launcher_words.h"
#include "notes_layout.h"
#include "whats_new.h"
#include "platform.h"
#include "present.h"
#include "profiles.h"
#include "recorder.h"
#include "recording_probe.h"
#include "save_backup.h"
#include "settings.h"
#include "share_pipelines.h"
#include "update.h"

using namespace winrt;
using namespace winrt::Windows::ApplicationModel::Core;
using namespace winrt::Windows::UI::Core;
using winrt::Windows::System::VirtualKey;
namespace fs = std::filesystem;
namespace lx = longshot_xbox;

namespace {

// (a PC's build for the estimate: docs/getting-started.md's "about 15 minutes on a 12-core desktop", and the benchmark
// on such a PC, 24 threads, xbox/README.md)
constexpr double kPcBuildMinutes = 15, kPcBenchAllMs = 587;
constexpr unsigned kPcThreads = 24;

// ---- the screen's palette: the background, the two panel weights, the accent, the text's three weights and the edges.
// (one place for all of it; every colour the drawing uses is one of these)
const D2D1_COLOR_F kBackground{0.031f, 0.055f, 0.047f, 1};   // #08110c
const D2D1_COLOR_F kPanel{0.055f, 0.090f, 0.075f, 1};        // #0e1713
const D2D1_COLOR_F kTile{0.078f, 0.125f, 0.102f, 1};         // #14201a
const D2D1_COLOR_F kTileFocused{0.110f, 0.192f, 0.145f, 1};  // #1c3125
const D2D1_COLOR_F kEdge{0.140f, 0.212f, 0.173f, 1};         // #24362c
const D2D1_COLOR_F kEdgeFocused{0.330f, 0.500f, 0.280f, 1};  // #547f47
const D2D1_COLOR_F kAccent{0.650f, 0.850f, 0.420f, 1};       // #a6d96b, the hookshot's green
const D2D1_COLOR_F kForeground{0.910f, 0.949f, 0.914f, 1};   // #e8f2e9
const D2D1_COLOR_F kValue{0.800f, 0.882f, 0.812f, 1};        // #cce1cf
const D2D1_COLOR_F kDim{0.557f, 0.639f, 0.584f, 1};          // #8ea395
const D2D1_COLOR_F kQuiet{0.392f, 0.478f, 0.420f, 1};        // #647a6b

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::atomic<int> g_words{0};   // (the launcher's language, its place in kLauncherLanguages: choose_words)
std::string tr(const std::string& s) { return lx::in_language(g_words, s); }

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream s;
    s << f.rdbuf();
    return s.str();
}

using lx::write_file;

std::string mb(uint64_t bytes) {
    char b[32];
    snprintf(b, sizeof b, "%.1f GB", double(bytes) / (1ull << 30));
    return b;
}

// ---- the launcher's state, shared by the window and the worker ----

fs::path local_folder;

enum class Work { none, optimise, build, play, prepare };   // (what the console is busy with: one at a time)

struct State {
    std::mutex m;
    lx::Model model = lx::Model::unknown;
    uint64_t memory_limit = 0;
    uint64_t expected_memory_limit = 0;
    lx::Mode mode = lx::Mode::automatic;
    lx::modules::Renderer renderer = lx::modules::Renderer::vulkan_dozen;
    lx::AppSettings tuning;   // (extended Graphics & Advanced settings persisted in launcher.ini)
    std::vector<fs::path> drives;
    std::vector<lx::DataFolder> romfs_folders, exefs_folders;
    int romfs = -1, exefs = -1;
    bool scanning = false;
    Work work = Work::none;
    lx::BuildProgress build;   // (of the build that runs; empty while none does)
    lx::OptimiseProgress optimise;   // (of Optimise ROMFS, the same)
    lx::PrepareProgress prepare;     // (of Precompile, the same)
    std::vector<std::string> notes;   // (the panel under the rows)
    std::string version = "?";        // (the package's, "v4.0.42.0")
    std::string system = "?";         // (the console's own version, "10.0.26100.1")
    lx::Release newest;       // (the newest launcher on GitHub, once it has answered: asked)
    bool asked = false, asking = false, install_page = false;
    struct Crash {   // (the pop-up of a game that crashed)
        bool shown = false, now = false;   // (now: the game is still there, behind the page, with no picture to come)
        lx::CrashSaid said;
        std::string status, file;          // (its last status line; where the report is, "" when it could not be saved)
    } crash;
    HANDLE builder = nullptr;   // (the build's process while it runs, and whether the player had it stopped)
    bool stopping = false;
    lx::Twice stop_asked, room_asked, play_asked, recompile_asked;
    lx::Game game = lx::Game::none;   // (the one in the chosen storage, and the version that built it: draw() looks)
    std::string built;
    lx::LauncherLog file;
    wchar_t file_now[520] = L"";   // (m) launcher.log as it was last written to, for the line of an app that ends itself

    void note(const std::string& s) { write(s, true); }
    void log(const std::string& s) { write(s, false); }   // (launcher.log alone: what a report needs and the page does not)

    std::string about() {   // (what this app runs on, for the logs' and the reports' head)
        std::lock_guard lk(m);
        return about_locked();
    }

private:
    std::string about_locked() const {
        return "YeetShot " + version + ", " + lx::model_name(model) + ", system " + system + ", " + std::to_string(memory_limit >> 20) + " MB for the app, " +
               lx::modules::renderer_display_name(renderer) + ", " + lx::mode_key(mode);
    }
    void write(const std::string& s, bool show) {
        // (the Activity's own log: on the ROMFS drive's Longshot\launcher.log while a ROMFS is selected, else in the
        // LocalState; a tester can copy it off the console. Written past the lock: the window takes it for every frame it draws)
        fs::path log;
        std::string about;
        {
            std::lock_guard lk(m);
            if (show) notes.push_back(s);
            if (notes.size() > 14) notes.erase(notes.begin());
            about = about_locked();
            const fs::path drive = romfs >= 0 && romfs < int(romfs_folders.size()) ? romfs_folders[romfs].drive_root : fs::path{};
            const fs::path dir = lx::log_folder(drive, local_folder, tuning.log_storage);
            if (!dir.empty()) log = dir / "launcher.log";
        }
        if (log.empty()) return;
        if (log.native().size() < 520) {
            std::lock_guard lk(m);
            wcscpy_s(file_now, log.c_str());
        }
        const std::time_t t = std::time(nullptr);
        std::tm now{};
        localtime_s(&now, &t);
        file.add(log, s, about, now);
    }
};

State S;

// (the Launcher language row's, or the console's own)
void choose_words() {
    std::vector<std::string> console;
    try {
        for (const auto& l : winrt::Windows::System::UserProfile::GlobalizationPreferences::Languages()) console.push_back(narrow(std::wstring(l)));
    } catch (...) {}
    std::lock_guard lk(S.m);
    g_words = lx::launcher_language(S.tuning.launcher_language, console);
}
lx::LastRun g_last_run;   // (its file: Run)
lx::LastWork g_last_work;
lx::LastMinute g_last_minute;
std::atomic<uint64_t> g_window_round{0};   // (when the window's thread last went round)

// (what the graphics processor did last: the renderer writes it as the game runs, and reads it at its next start)
fs::path gpu_diary() { return lx::shader_cache_folder(local_folder) / "d3d12_gpu_last.txt"; }

// A game that crashed: its report is saved, and the page shows the pop-up of it. now: it is still there, with no picture to come
// copy_mb: what the console's copy of it took of the app's own storage, or 0
void crash_shown(const std::string& version, const std::string& status, bool now, uint64_t copy_mb = 0) {
    fs::path log_dir, log;
    uint64_t allowed = 0;
    {
        std::lock_guard lk(S.m);
        allowed = S.memory_limit >> 20;
        fs::path drive;
        if (S.romfs >= 0 && S.romfs < int(S.romfs_folders.size()))
            drive = S.romfs_folders[S.romfs].drive_root.empty() ? S.romfs_folders[S.romfs].folder.root_path() : S.romfs_folders[S.romfs].drive_root;
        log_dir = lx::log_folder(drive, local_folder, S.tuning.log_storage);
        log = S.file_now;
    }
    constexpr std::uintmax_t kGameLog = 256u << 10, kLauncherLog = 64u << 10;
    const std::string game = lx::last_lines(log_dir / "longshot_log.txt", kGameLog), launcher = lx::last_lines(log, kLauncherLog);
    lx::CrashSaid said = lx::what_crashed(game, launcher);
    const std::vector<lx::LastMinute::Sample> memory = g_last_minute.read();
    if (!now) lx::judge_memory(said, memory, allowed), lx::judge_frozen(said, memory), lx::judge_copy(said, copy_mb);
    const std::time_t t = std::time(nullptr);
    std::tm at{};
    localtime_s(&at, &t);
    const std::string about = S.about(), gpu = lx::last_lines(gpu_diary(), 4096);
    fs::path file = lx::save_crash_report(log_dir / "crash_reports", at, said, about, version, status, game, launcher, memory, gpu);
    if (file.empty()) file = lx::save_crash_report(local_folder / "Longshot" / "crash_reports", at, said, about, version, status, game, launcher, memory, gpu);
    const std::string where = narrow(file.wstring());
    S.note("The game crashed (" + version + "). " + said.what + (where.empty() ? " The report could not be saved." : " The report: " + where));
    S.log("Its last status: " + status);
    if (!memory.empty()) S.log("Its memory in the last seconds, to " + memory.back().time + ": " + lx::last_seconds(memory) + ".");
    if (const std::string still = lx::stood_still(memory); !still.empty()) S.log(still + ".");
    if (copy_mb) S.log("The app's own storage has " + std::to_string(copy_mb) + " MB less than as the game started: a copy of its memory, most likely.");
    std::lock_guard lk(S.m);
    S.crash = {true, now, said, status.rfind("status: ", 0) == 0 ? status.substr(8) : status, where};
}

// The game's own word that it crashed, its log written: the console starts the app again on the pop-up. Any of its threads, once
void game_crashed() {
    static std::atomic<bool> once{false};
    if (!once.exchange(true) && g_last_run.crashed()) lx::platform_restart();
}

// "2026-12-28 09:14, 784.0 MB" of a file, in the console's own time, or "not there"
std::string file_facts(const fs::path& p) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    SYSTEMTIME utc{}, t{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) || !FileTimeToSystemTime(&a.ftLastWriteTime, &utc)) return "not there";
    if (!SystemTimeToTzSpecificLocalTime(nullptr, &utc, &t)) t = utc;
    char b[64];
    snprintf(b, sizeof b, "%04u-%02u-%02u %02u:%02u, %.1f MB", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             double(uint64_t(a.nFileSizeHigh) << 32 | a.nFileSizeLow) / (1 << 20));
    return b;
}
std::string free_space(const fs::path& p) {
    std::error_code ec;
    const auto s = fs::space(p, ec);
    return ec ? "unknown (" + ec.message() + ")" : mb(s.available);
}

// (MB free in the app's own storage; 0: not known)
uint64_t own_free_mb() {
    std::error_code ec;
    const auto s = fs::space(local_folder, ec);
    return ec ? 0 : s.available >> 20;
}

// The end of the work S.work was set for, however its function is left: an exception kept every row refused as busy until the app was
// started again
struct Working {
    Working() = default;
    Working(const Working&) = delete;
    ~Working() {
        std::lock_guard lk(S.m);
        S.work = Work::none, S.build = {}, S.optimise = {}, S.prepare = {}, S.stopping = false;
    }
};
fs::path package_folder;
bool g_has_vulkan = true, g_has_d3d12 = false;   // (what the installed package carries; detect_package_renderers sets them)
std::atomic<bool> g_playing{false}, g_start_failed{false};   // (failed: it runs, and said no picture will come)
std::atomic<uint64_t> g_play_since{0};   // (GetTickCount64 as the game was started)

// (the package the app runs from: the renderer row's choices and its default follow what is actually in it, so a package
// built for the Direct3D 12 back end alone starts on D3D12 and offers no Vulkan the console has no Dozen for)
void detect_package_renderers() {
    std::error_code ec;
    try {
        package_folder = fs::path(winrt::Windows::ApplicationModel::Package::Current().InstalledLocation().Path().c_str());
    } catch (...) {
        package_folder.clear();
    }
    g_has_vulkan = fs::exists(package_folder / "longshot_vk.dll", ec) && fs::exists(package_folder / "vulkan_dzn.dll", ec);
    g_has_d3d12 = fs::exists(package_folder / "longshot_d3d12.dll", ec);
}

fs::path drive_of(const fs::path& p) {
    std::lock_guard lk(S.m);
    for (const auto& folder : S.romfs_folders)
        if (folder.folder == p && !folder.drive_root.empty()) return folder.drive_root;
    for (const auto& folder : S.exefs_folders)
        if (folder.folder == p && !folder.drive_root.empty()) return folder.drive_root;
    return p.root_path();
}

void save_settings() {
    static std::mutex one;   // (the scan's thread saves too: the last to write is the last to have read)
    std::lock_guard saving(one);
    lx::AppSettings settings;
    {
        std::lock_guard lk(S.m);
        settings = S.tuning;
        settings.mode = S.mode;
        settings.renderer = S.renderer;
        if (S.romfs >= 0 && S.romfs < int(S.romfs_folders.size())) settings.romfs = narrow(S.romfs_folders[S.romfs].folder.wstring());
        if (S.exefs >= 0 && S.exefs < int(S.exefs_folders.size())) settings.exefs = narrow(S.exefs_folders[S.exefs].folder.wstring());
    }
    write_file(local_folder / "launcher.ini", lx::format_settings(settings));
}

// (Auto picks by console, but if Dev Mode caps app memory at <= 5.5 GB — e.g. Series X reporting 5.0 GB in
// standard Dev Mode — fall back to the safe <5 GB Series S profile with 1 build job)
const lx::Profile& active_profile(lx::Mode mode, lx::Model model, uint64_t memory_limit) {
    constexpr uint64_t kDevModeFiveGbCap = (5ull << 30) + (512ull << 20);
    if (mode == lx::Mode::automatic && memory_limit > 0 && memory_limit <= kDevModeFiveGbCap)
        return lx::series_s();
    return lx::profile_for(mode, model);
}

// (settings/ in LocalState: the game's own settings.toml, and beside it the launcher.ini its start reads, host/options_path.c)
fs::path game_settings_folder() { return local_folder / "settings"; }

// (recording_probe.h. The file is there before it is asked: an answer that closes the app is not asked for again)
void ask_about_recording() {
    std::string version;
    {
        std::lock_guard lk(S.m);
        version = S.version;
    }
    const fs::path kept = local_folder / "recording_probe.txt";
    std::string said = read_file(kept);
    if (said.rfind(version + "\n", 0) != 0) {
        std::ofstream(kept, std::ios::binary) << version << "\nrecording: asked, and the app closed before the answer";
        said = version + "\n" + lx::recording_probe();
        std::ofstream(kept, std::ios::binary) << said;
    }
    S.log(said.substr(version.size() + 1));
}

void load_settings(std::string& romfs, std::string& exefs) {
    const lx::AppSettings settings = lx::parse_settings(read_file(local_folder / "launcher.ini"));
    S.mode = settings.mode;
    S.renderer = settings.renderer;
    S.tuning = settings;
    romfs = settings.romfs;
    exefs = settings.exefs;
}

lx::Model read_model() {
    GAMING_DEVICE_MODEL_INFORMATION info{};
    if (FAILED(GetGamingDeviceModelInformation(&info))) return lx::Model::unknown;
    return lx::model_from_device_id(info.vendorId == GAMING_DEVICE_VENDOR_ID_MICROSOFT, uint32_t(info.deviceId));
}

// The saves' copies on the drive (save_backup.h): made when they changed, put back when the app has none
void keep_saves(const fs::path& drive) {
    static std::mutex one;   // (a rescan while Play loads)
    if (drive.empty() || g_playing) return;
    std::lock_guard lk(one);
    try {   // (whatever a drive does, the game starts)
        const fs::path backups = lx::save_backups_folder(drive);
        if (const std::string from = lx::restore_saves(local_folder, backups); !from.empty())
            return S.note("The app had no saves: the copy of " + from + " on your drive is put back.");
        const std::time_t t = std::time(nullptr);
        std::tm now{};
        char stamp[32];
        if (localtime_s(&now, &t) || !std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H-%M-%S", &now)) return;
        const lx::SaveCopy copy = lx::back_up_saves(local_folder, backups, stamp);
        if (copy.made) S.log("Saves: copied to " + narrow((backups / stamp).wstring()) + ".");
        else if (!copy.why.empty()) S.log("Saves: no copy made: " + copy.why + ".");
    } catch (const std::exception& e) {
        S.log(std::string("Saves: no copy made: ") + e.what() + ".");
    }
}

void share_pipelines(bool pressed);

// quiet: one the app makes by itself, for a drive plugged in later: said only when it finds something
void scan_drives(const std::string& wanted_romfs, const std::string& wanted_exefs, bool quiet = false) {
    {
        std::lock_guard lk(S.m);
        if (S.scanning) return;
        S.scanning = true;
    }
    // (any early return or exception must clear the flag, or the UI would say "Scanning USB storage..." forever)
    struct ScanDone {
        ~ScanDone() {
            std::lock_guard lk(S.m);
            S.scanning = false;
        }
    } scan_done;
    std::vector<fs::path> drives;
    try {
        auto folders = winrt::Windows::Storage::KnownFolders::RemovableDevices().GetFoldersAsync().get();
        for (auto const& f : folders) drives.emplace_back(std::wstring(f.Path()));
    } catch (...) {}
    // On the Series S probe, RemovableDevices was empty and E:\ did not exist, while D:\Drives did.
    // Xbox exposes some attached volumes beneath that directory instead of as a Win32 drive letter.
    if (drives.empty()) {
        std::error_code ec;
        const fs::path xbox_drives = L"D:\\Drives";
        for (fs::directory_iterator it(xbox_drives, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (it->is_directory(e2)) drives.push_back(it->path());
        }
        if (drives.empty() && GetFileAttributesW(L"E:\\") != INVALID_FILE_ATTRIBUTES) drives.emplace_back(L"E:\\");
    }
    // (a PC, for the local test: no removable drives and no Xbox mount, so scan the fixed drives too; the game folders are
    // expected at <drive>\Longshot\game\romfs and <drive>\Longshot\game\ExeFS)
    if (drives.empty()) {
        DWORD bits = GetLogicalDrives();
        for (int d = 0; d < 26; ++d) {
            if (!(bits & (1 << d))) continue;
            std::wstring root = std::wstring(1, wchar_t('A' + d)) + L":\\";
            if (GetDriveTypeW(root.c_str()) == DRIVE_FIXED) drives.emplace_back(root);
        }
    }
    auto romfs_folders = lx::find_romfs_folders(drives);
    auto exefs_folders = lx::find_exefs_folders(drives);
    const size_t romfs_count = romfs_folders.size(), exefs_count = exefs_folders.size();
    if (quiet && !romfs_count && !exefs_count) return;
    {   // (debug: what the scan saw, for the local PC test)
        std::string dbg = "drives:";
        for (auto& d : drives) dbg += " " + narrow(d.wstring());
        dbg += " | romfs=" + std::to_string(romfs_count) + " exefs=" + std::to_string(exefs_count);
        for (auto& f : romfs_folders) dbg += "\n  romfs: " + narrow(f.folder.wstring());
        for (auto& f : exefs_folders) dbg += "\n  exefs: " + narrow(f.folder.wstring());
        write_file(local_folder / "scan-debug.txt", dbg);
    }
    const auto [romfs, exefs] = lx::choose_folders(romfs_folders, exefs_folders, fs::path(widen(wanted_romfs)), fs::path(widen(wanted_exefs)));
    // (before the rows have the folders: Play waits for them)
    bool loading;
    {
        std::lock_guard lk(S.m);
        loading = S.work == Work::play;   // (Play copies them itself, before the game has them)
    }
    if (romfs >= 0 && !loading) keep_saves(romfs_folders[romfs].drive_root);
    {
        std::lock_guard lk(S.m);
        S.drives = drives;
        S.romfs_folders = std::move(romfs_folders);
        S.exefs_folders = std::move(exefs_folders);
        S.romfs = romfs;
        S.exefs = exefs;
    }
    S.note(romfs < 0 && exefs < 0
               ? "No game folders found. Expected Longshot\\game\\romfs and "
                 "Longshot\\game\\ExeFS\\main; press A to rescan."
               : "Found " + std::to_string(romfs_count) + " ROMFS and " + std::to_string(exefs_count) + " ExeFS folder(s).");
    // (now, not at the app's start: launcher.log is on the drive the scan found)
    if (!g_playing) {
        // (the drive with the game's log not there yet: the scan that finds it says it)
        if (romfs >= 0) {
            const lx::LastRun::Before run = g_last_run.before();
            const lx::RunEnd end = lx::run_end(run, own_free_mb(), g_last_minute.read(), gpu_diary());
            if (end.crashed) crash_shown(run.version, run.status, false, end.copy_mb);
        }
        if (const std::string work = g_last_work.before(); !work.empty()) S.note(work);
        share_pipelines(false);
    }
    save_settings();   // (persist the first scan's selection, so the folders show up on relaunch too)
}

// (a worker thread: any exception escaping a detached std::thread terminates the app; report it instead)
template <class F>
void start_background(F&& fn) {
    std::thread([f = std::forward<F>(fn)] {
        try {
            winrt::init_apartment();
            f();
        } catch (const std::exception& e) {
            S.note(std::string("Background task failed: ") + e.what());
        } catch (const winrt::hresult_error& e) {
            S.note("Background task failed: " + narrow(std::wstring(e.message())));
        } catch (...) {
            S.note("Background task failed.");
        }
    }).detach();
}

// Run a packaged Python optimiser and pass its output to the launcher's notes. BFRES prints one "skipped:" line
// per model it cannot handle (thousands on a retail RomFS); those are left out of the UI, while the final summary
// still shows the counts. Returns the process's exit code, or DWORD(-1) when it could not be started.
static DWORD run_python_tool(const fs::path& py_exe, const fs::path& script, const std::wstring& args, bool hide_skipped) {
    std::wstring cmd = L"\"" + py_exe.wstring() + L"\" -I \"" + script.wstring() + L"\" " + args;
    HANDLE r_pipe = nullptr, w_pipe = nullptr;
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    if (!CreatePipe(&r_pipe, &w_pipe, &sa, 0)) {
        S.note("Could not create pipe for the optimiser's output.");
        return DWORD(-1);
    }
    SetHandleInformation(r_pipe, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof si};
    si.dwFlags |= STARTF_USESTDHANDLES;
    si.hStdOutput = w_pipe;
    si.hStdError = w_pipe;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(py_exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        const DWORD error = GetLastError();
        S.note("CreateProcessW failed (" + std::to_string(error) + ").");
        CloseHandle(r_pipe);
        CloseHandle(w_pipe);
        return DWORD(-1);
    }
    CloseHandle(w_pipe);

    std::string line_buf;
    char buf[256];
    DWORD read_bytes = 0;
    auto note_line = [&] {
        bool progress = false;
        {
            std::lock_guard lk(S.m);
            progress = S.optimise.line(line_buf);
        }
        if (!progress && !line_buf.empty() && !lx::python_noise(line_buf) &&
            (!hide_skipped || line_buf.find("skipped:") == std::string::npos))
            S.note(line_buf);
        line_buf.clear();
    };
    while (ReadFile(r_pipe, buf, sizeof buf, &read_bytes, nullptr) && read_bytes > 0) {
        for (DWORD i = 0; i < read_bytes; ++i) {
            if (buf[i] == '\n')
                note_line();
            else if (buf[i] != '\r')
                line_buf.push_back(buf[i]);
        }
    }
    note_line();
    CloseHandle(r_pipe);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return exit_code;
}

// (what a build or Optimise ROMFS says of a copy the older texture tool made)
constexpr const char* kOldCopy =
    "This optimised ROMFS was made by a version before 4.3.1, which could leave wrong textures in files that hold several. "
    "To mend it, choose the original folder in the ROMFS row, press Optimise ROMFS, then Build.";

void run_romfs_optimise() {
    fs::path romfs_folder;
    bool no_romfs = false;
    std::uintmax_t romfs_bytes = 0;
    {
        std::lock_guard lk(S.m);
        if (S.work != Work::none || g_playing) return;
        no_romfs = S.romfs < 0 || S.romfs >= int(S.romfs_folders.size());
        if (!no_romfs) {
            romfs_folder = S.romfs_folders[S.romfs].folder;
            S.work = Work::optimise;
        }
    }
    if (no_romfs) {
        S.note("Select a ROMFS folder before optimising.");
        return;
    }
    Working working;
    auto begin = [](lx::OptimiseProgress::Step step) {
        std::lock_guard lk(S.m);
        S.optimise.begin(step);
    };
    // (a ROMFS optimised on a PC (the PC optimiser writes YeetShot-romfs-optimised.txt) or an earlier optimised copy
    // named romfs-optimised*: use it directly, no new copy)
    // One made before 4.0.43 still has the original's size table: that step alone is done then, where the original is there too
    fs::path original;
    if (lx::optimised_copy(romfs_folder)) {
        std::vector<fs::path> others;
        {
            std::lock_guard lk(S.m);
            for (const auto& f : S.romfs_folders) others.push_back(f.folder);
        }
        original = lx::original_of(romfs_folder, others);
        if (original.empty()) {
            S.note("This ROMFS is already optimised (a PC-made or earlier optimised copy): using it directly, no new copy. "
                   "For a new copy, choose the original folder in the ROMFS row first.");
            if (lx::optimised_by_old_tool(romfs_folder)) S.note(kOldCopy);
            return;
        }
    }

    std::wstring pkg_dir = winrt::Windows::ApplicationModel::Package::Current().InstalledLocation().Path().c_str();
    fs::path tools_pkg = fs::path(pkg_dir) / "tools";
    fs::path drive = drive_of(romfs_folder);
    fs::path drive_tools = drive / "Longshot" / "tools";

    fs::path py_exe, script, downscale_script, model_script, heap_script;
    std::error_code ec;
    if (fs::exists(tools_pkg / "python" / "python.exe", ec) &&
        fs::exists(tools_pkg / "romfs-optimise" / "bntx_mipdrop_batch.py", ec)) {
        py_exe = tools_pkg / "python" / "python.exe";
        script = tools_pkg / "romfs-optimise" / "bntx_mipdrop_batch.py";
    } else if (!drive_tools.empty() && fs::exists(drive_tools / "python" / "python.exe", ec) &&
               fs::exists(drive_tools / "romfs-optimise" / "bntx_mipdrop_batch.py", ec)) {
        py_exe = drive_tools / "python" / "python.exe";
        script = drive_tools / "romfs-optimise" / "bntx_mipdrop_batch.py";
    }
    if (py_exe.empty() || !fs::exists(py_exe, ec) || script.empty() || !fs::exists(script, ec)) {
        S.note("The ROMFS optimiser (Python and scripts/romfs-optimise) is not in the app or USB drive.");
        return;
    }
    if (fs::exists(tools_pkg / "romfs-optimise" / "bntx_downscale.py", ec))
        downscale_script = tools_pkg / "romfs-optimise" / "bntx_downscale.py";
    else if (!drive_tools.empty() && fs::exists(drive_tools / "romfs-optimise" / "bntx_downscale.py", ec))
        downscale_script = drive_tools / "romfs-optimise" / "bntx_downscale.py";
    if (fs::exists(tools_pkg / "model-optimise" / "optimise_romfs.py", ec))
        model_script = tools_pkg / "model-optimise" / "optimise_romfs.py";
    else if (!drive_tools.empty() && fs::exists(drive_tools / "model-optimise" / "optimise_romfs.py", ec))
        model_script = drive_tools / "model-optimise" / "optimise_romfs.py";
    if (fs::exists(tools_pkg / "romfs-optimise" / "heapdef_patch.py", ec))
        heap_script = tools_pkg / "romfs-optimise" / "heapdef_patch.py";
    else if (!drive_tools.empty() && fs::exists(drive_tools / "romfs-optimise" / "heapdef_patch.py", ec))
        heap_script = drive_tools / "romfs-optimise" / "heapdef_patch.py";
    fs::path sizes_script;
    if (fs::exists(tools_pkg / "romfs-optimise" / "size_table.py", ec))
        sizes_script = tools_pkg / "romfs-optimise" / "size_table.py";
    else if (!drive_tools.empty() && fs::exists(drive_tools / "romfs-optimise" / "size_table.py", ec))
        sizes_script = drive_tools / "romfs-optimise" / "size_table.py";
    // (last: it goes by what the other steps left. The copy plays without it, and takes more memory)
    auto lower_sizes = [&](const fs::path& source, const fs::path& copy) {
        if (sizes_script.empty()) {
            S.note("The size table step is not in the app's tools; the game sets aside as much memory as before.");
            return;
        }
        S.note("Lowering the game's resource size table to the smaller files...");
        begin(lx::OptimiseProgress::sizes);
        SetEnvironmentVariableW(L"ROMFS_ROOT", source.c_str());
        const DWORD code = run_python_tool(py_exe, sizes_script, L"\"" + source.wstring() + L"\" \"" + copy.wstring() + L"\"", false);
        if (code == 0)
            S.note("The size table is lowered: the game sets aside less memory.");
        else
            S.note("The size table step finished with exit code " + std::to_string(code) + "; the ROMFS is still usable.");
    };
    if (!original.empty()) {
        S.note("This ROMFS is already optimised, by a version that left the game's size table as it was. Doing that step alone, "
               "from " + narrow(original.wstring()) + ".");
        lower_sizes(original, romfs_folder);
        return;
    }
    fs::path rbake_script;
    if (fs::exists(tools_pkg / "romfs-optimise" / "rbake_pass.py", ec))
        rbake_script = tools_pkg / "romfs-optimise" / "rbake_pass.py";
    else if (!drive_tools.empty() && fs::exists(drive_tools / "romfs-optimise" / "rbake_pass.py", ec))
        rbake_script = drive_tools / "romfs-optimise" / "rbake_pass.py";

    // (the optimisers write only the files they change: make a new full copy of the selected ROMFS first, so the
    // result is a complete game folder the ROMFS row can select and build. A new name each run keeps a previous
    // optimised copy, which the player may be using as the source, intact.)
    fs::path game = lx::game_out(drive);
    // (a copy the app was closed in the middle of, or that failed: it is no game folder, and only takes the room of the new one)
    {
        std::vector<fs::path> unfinished;
        std::error_code ce;
        for (fs::directory_iterator it(game, fs::directory_options::skip_permission_denied, ce), end; !ce && it != end; it.increment(ce))
            if (narrow(it->path().filename().wstring()).rfind("romfs-optimised", 0) == 0 && lx::unfinished_copy(it->path()))
                unfinished.push_back(it->path());
        for (const fs::path& p : unfinished) {
            S.note("Removing the unfinished copy " + narrow(p.wstring()) + "...");
            std::error_code rm_ec;
            fs::remove_all(p, rm_ec);
        }
    }
    fs::path out = game / "romfs-optimised";
    std::error_code output_ec;
    for (int n = 2; fs::exists(out, output_ec); ++n) out = game / ("romfs-optimised-" + std::to_string(n));
    S.note("Adding up the size of the ROMFS. On a USB drive that takes some minutes...");
    romfs_bytes = lx::folder_bytes(romfs_folder);
    // (the earlier optimised copies are this launcher's own: on a drive that is short of room they make way for the new one)
    {
        std::error_code sp_ec;
        const fs::space_info si = fs::space(drive, sp_ec);
        if (!sp_ec) {
            for (const fs::path& p : lx::copies_in_the_way(game, romfs_folder, si.available, romfs_bytes + (1ull << 30))) {
                S.note("Removing the earlier optimised copy " + narrow(p.wstring()) + ", for the new one to fit...");
                std::error_code rm_ec;
                fs::remove_all(p, rm_ec);
            }
        }
    }
    // (the copy needs the ROMFS's size free before the optimisers run in it; say so before a long copy fills the drive)
    {
        std::error_code sp_ec;
        const fs::space_info si = fs::space(drive, sp_ec);
        const std::uintmax_t margin = 1ull << 30;
        if (!sp_ec && si.available < romfs_bytes + margin) {
            std::string copies;
            std::error_code ce;
            for (fs::directory_iterator it(game, fs::directory_options::skip_permission_denied, ce), end;
                 !ce && it != end; it.increment(ce)) {
                const std::string name = narrow(it->path().filename().wstring());
                if (ce) break;
                if (name.rfind("romfs-optimised", 0) == 0) copies += (copies.empty() ? "" : ", ") + name;
            }
            S.note("Not enough free space on this drive to copy the ROMFS before optimising: " +
                   std::to_string((romfs_bytes + margin) >> 20) + " MB needed, " +
                   std::to_string(si.available >> 20) + " MB free. The launcher keeps each earlier copy under " +
                   narrow(game.wstring()) + (copies.empty() ? std::string() : " (" + copies + ")") +
                   ": delete the old ones (keep the one you play) or free space and try again.");
            return;
        }
    }
    const lx::LastWork::Going going(g_last_work, lx::LastWork::What::optimise);
    {
        S.note("Copying the selected ROMFS to " + narrow(out.wstring()) +
               " before optimising (a full playable copy)...");
        std::error_code ec;
        fs::create_directories(out, ec);
        if (ec) {
            S.note("Could not make " + narrow(out.wstring()) + " on the ROMFS drive: " + ec.message() +
                   ". Is the drive writable?");
            return;
        }
        // (first in and last out: a copy that still has it is not offered as a game's ROMFS)
        write_file(lx::unfinished_mark(out), "YeetShot is making this copy. If the app was closed meanwhile, it is not whole: delete it.\n");
        begin(lx::OptimiseProgress::copy);
        std::uintmax_t copied = 0;
        for (fs::recursive_directory_iterator it(romfs_folder, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            const fs::path destination = out / it->path().lexically_relative(romfs_folder);
            std::error_code entry_ec;
            if (it->is_directory(entry_ec)) {
                fs::create_directories(destination, entry_ec);
            } else if (it->is_regular_file(entry_ec)) {
                fs::create_directories(destination.parent_path(), entry_ec);
                if (!entry_ec) fs::copy_file(it->path(), destination, fs::copy_options::overwrite_existing, entry_ec);
            }
            if (entry_ec) {
                S.note("Could not copy " + narrow(it->path().wstring()) + ": " + entry_ec.message());
                return;
            }
            if (it->is_regular_file(entry_ec)) copied += it->file_size(entry_ec);
            std::lock_guard lk(S.m);
            S.optimise.bytes(copied, romfs_bytes);
        }
        if (ec) {
            S.note("Could not read the selected ROMFS: " + ec.message());
            return;
        }
    }
    // (the dictionaries come from the player's own romfs, Pack\ZsDic.pack.zs)
    SetEnvironmentVariableW(L"ROMFS_ROOT", romfs_folder.c_str());

    // (in the copy, before its mips are dropped: a file can hold textures for both steps, and each writes the whole file)
    const std::wstring in_copy = L"\"" + out.wstring() + L"\" \"" + out.wstring() + L"\"";
    DWORD exit_code = 0;
    if (!downscale_script.empty()) {
        S.note("Downscaling the single-mip UI atlases...");
        begin(lx::OptimiseProgress::downscale);
        exit_code = run_python_tool(py_exe, downscale_script, in_copy + L" --jobs 1", false);
        if (exit_code == 0) {
            S.note("UI atlases downscaled.");
        } else {
            S.note("The single-mip BNTX downscaler finished with exit code " + std::to_string(exit_code) + "; continuing.");
        }
    }
    // (up to 5 of each texture's top mips: the oversized levels across all world textures, for <5 GB Series S RAM+VRAM. In one go:
    // each file is read, unpacked and packed once)
    S.note("Dropping the top five mips of every texture...");
    begin(lx::OptimiseProgress::mips);
    exit_code = run_python_tool(py_exe, script, in_copy + L" --passes 5 --jobs 1", false);
    if (exit_code != 0) {
        if (exit_code != DWORD(-1)) S.note("The texture optimiser finished with exit code " + std::to_string(exit_code) + ".");
        S.note("The unfinished copy cannot be played; the next Optimise ROMFS removes it.");
        return;
    }
    if (!rbake_script.empty()) {
        S.note("Keeping the RBake lightmaps full size: the current game stops loading a save when they are downscaled.");
    }
    begin(lx::OptimiseProgress::heaps);
    if (!heap_script.empty()) {
        S.note("Trimming the game's own heap definitions (TextureHeap and other large pools)...");
        const std::wstring heap_args = L"\"" + out.wstring() + L"\"";
        exit_code = run_python_tool(py_exe, heap_script, heap_args, false);
        if (exit_code == 0) {
            S.note("Heap definitions trimmed; the game will allocate smaller pools.");
        } else {
            S.note("The heap definition patch finished with exit code " + std::to_string(exit_code) +
                   "; the ROMFS is still usable.");
        }
    } else {
        S.note("The heap definition patch is not in the app's tools; the ROMFS keeps its original heap sizes.");
    }
    // (the copy is whole: the ROMFS row offers it, and has it selected)
    auto whole = [&] {
        std::error_code mark_ec;
        if (!fs::remove(lx::unfinished_mark(out), mark_ec) && mark_ec)
            S.note("Could not remove " + narrow(lx::unfinished_mark(out).wstring()) + ": delete it to play this copy.");
        std::string exefs;
        {
            std::lock_guard lk(S.m);
            if (S.exefs >= 0 && S.exefs < int(S.exefs_folders.size())) exefs = narrow(S.exefs_folders[S.exefs].folder.wstring());
        }
        scan_drives(narrow(out.wstring()), exefs);
    };
    if (model_script.empty()) {
        lower_sizes(romfs_folder, out);
        whole();
        S.note("The BFRES model optimiser (scripts/model-optimise) is not in the app or USB drive; the texture-only "
               "result is in " + narrow(out.wstring()) + ", now selected in the ROMFS row.");
        return;
    }

    S.note("Dropping the BFRES models' lower LODs (keep 1; no vertex welding)...");
    begin(lx::OptimiseProgress::models);
    const std::wstring model_args = L"\"" + romfs_folder.wstring() + L"\" \"" + out.wstring() +
                                    L"\" --keep-lods 1 --cell 0 --jobs 1";
    exit_code = run_python_tool(py_exe, model_script, model_args, true);
    lower_sizes(romfs_folder, out);
    whole();
    if (exit_code == 0) {
        S.note("Optimised romfs written to " + narrow(out.wstring()) +
               " (textures, BFRES models and the game's heap definitions). It is selected in the ROMFS row: press Build.");
    } else {
        S.note("The BFRES model optimiser finished with exit code " + std::to_string(exit_code) +
               "; the texture-optimised romfs is in " + narrow(out.wstring()) + ", now selected in the ROMFS row.");
    }
}

struct Settings;
std::string needs_restart(const fs::path* module, const Settings* settings);   // (Precompile's, below)
void restart_for(const std::string& why, const char* then);

std::atomic<bool> g_game_built{false};   // (a build has just finished: what runs next makes its shaders and pipelines)
// row: the one pressed, Build or Update
void run_or_measure_build(const char* row) {
    lx::Mode mode;
    lx::Model model;
    uint64_t memory_limit;
    fs::path romfs_folder, exefs_folder;
    std::string build_storage;
    {
        std::lock_guard lk(S.m);
        if (S.work != Work::none || g_playing) return;
        if (S.romfs >= 0 && S.romfs < int(S.romfs_folders.size())) romfs_folder = S.romfs_folders[S.romfs].folder;
        if (S.exefs >= 0 && S.exefs < int(S.exefs_folders.size())) exefs_folder = S.exefs_folders[S.exefs].folder;
        mode = S.mode, model = S.model, memory_limit = S.memory_limit;
        build_storage = S.tuning.build_storage;
        S.work = Work::build;
    }
    Working working;
    if (const std::string why = needs_restart(nullptr, nullptr); !why.empty()) return restart_for(why, row);
    const lx::Profile& p = active_profile(mode, model, memory_limit);

    // Look for the packaged builder, then the optional copy on the ROMFS drive.
    std::wstring pkg_dir = winrt::Windows::ApplicationModel::Package::Current().InstalledLocation().Path().c_str();
    fs::path tools_pkg = fs::path(pkg_dir) / "tools";
    fs::path drive = romfs_folder.empty() ? fs::path() : drive_of(romfs_folder);
    fs::path drive_tools = drive.empty() ? fs::path() : (drive / "Longshot" / "tools");
    // (the storage the build writes to: the ROMFS drive or the app's local storage on the console's internal drive)
    const fs::path base = build_storage == "internal" ? local_folder : drive;

    fs::path builder, mingw_dir;
    std::error_code ec;

    // 1. Check the packaged builder, then the optional copy on the ROMFS drive.
    if (fs::exists(tools_pkg / "longshot-builder.exe", ec) && fs::exists(tools_pkg / "llvm-mingw", ec)) {
        builder = tools_pkg / "longshot-builder.exe";
        mingw_dir = tools_pkg / "llvm-mingw";
    } else if (!drive_tools.empty() && fs::exists(drive_tools / "longshot-builder.exe", ec) &&
               fs::exists(drive_tools / "llvm-mingw", ec)) {
        builder = drive_tools / "longshot-builder.exe";
        mingw_dir = drive_tools / "llvm-mingw";
    }
    if (!romfs_folder.empty() && !exefs_folder.empty() && !builder.empty() && fs::exists(builder, ec)) {
        const uint64_t build_since = GetTickCount64();
        const lx::LastWork::Going going(g_last_work, lx::LastWork::What::build);
        if (lx::optimised_by_old_tool(romfs_folder)) S.note(kOldCopy);
        S.note(std::string("Building from selected ROMFS and ExeFS on console in ") + p.name + " mode (" +
               std::to_string(p.compile_jobs) + " job(s))...");
        fs::path out = lx::game_out(base);
        fs::path work = lx::work_folder(base);
        {
            // (the app makes them first: the builder then only fills them, and a folder that cannot be made is said as
            // such, not as the builder's own os error 5)
            std::error_code ec2;
            fs::create_directories(out, ec2);
            fs::create_directories(work, ec2);
            if (ec2) {
                S.note("Could not make " + narrow((out).wstring()) + " or " + narrow(work.wstring()) +
                       " in the build storage: " + ec2.message() + ". Is the storage writable?");
                return;
            }
        }

        {   // (a drive that fills up stops the build an hour in: said before, and tried all the same when Build is pressed again)
            std::error_code se;
            const auto room = fs::space(base, se);
            const std::string low = se ? std::string() : lx::short_of_room(room.available, lx::compiled_files_kept(work));
            bool go = low.empty();
            if (!go) {
                std::lock_guard lk(S.m);
                go = S.room_asked.press(GetTickCount64(), 60000);
            }
            if (!go) return S.note(low + " Make room, or choose the other Build storage. To try all the same, press it again.");
        }
        S.log("Build: ROMFS " + narrow(romfs_folder.wstring()) + ", ExeFS " + narrow(exefs_folder.wstring()) + ", into " +
              narrow(out.wstring()) + " (" + free_space(base) + " free), tools " + narrow(builder.wstring()) + "; the game there now: " +
              file_facts(lx::module_path(base)) + ", built by " + lx::built_with_text(base) + ".");
        SetEnvironmentVariableW(L"LONGSHOT_XBOX", L"1");
        SetEnvironmentVariableW(L"LONGSHOT_MINGW", mingw_dir.c_str());
        // (the package's own tools, not the builder's pack's copy: an AppContainer cannot execute a program unpacked
        // into its cache (the build log's clang-23: Permission denied), while the package folder's files execute)
        SetEnvironmentVariableW(L"LONGSHOT_OWN_TOOLS", L"1");
        {
            const fs::path ffmpeg = tools_pkg / "ffmpeg";
            const fs::path headers = tools_pkg / "headers";
            const fs::path sdl = tools_pkg / "third_party" / "sdl2";
            if (fs::exists(ffmpeg, ec)) SetEnvironmentVariableW(L"LONGSHOT_FFMPEG", ffmpeg.c_str());
            if (fs::exists(headers, ec)) SetEnvironmentVariableW(L"LONGSHOT_HEADERS", headers.c_str());
            if (fs::exists(sdl, ec)) SetEnvironmentVariableW(L"LONGSHOT_SDL_DIR", sdl.c_str());
        }
        // (the builder's cache (its unpacked sources and tools) follows the chosen storage: the ROMFS drive's
        // Longshot\cache\longshot-builder, or the internal storage's; the default is the app's sandboxed %LOCALAPPDATA%)
        const fs::path cache = base / "Longshot" / "cache" / "longshot-builder";
        SetEnvironmentVariableW(L"LONGSHOT_CACHE", cache.c_str());
        // (the link driver makes temporary files in TMP/TEMP: keep them in the build's own writable work folder,
        // rather than the app's restricted temp, so the full link can finish on the console)
        {
            const fs::path build_tmp = work / "tmp";
            std::error_code te;
            fs::create_directories(build_tmp, te);
            if (!te) {
                SetEnvironmentVariableW(L"TMP", build_tmp.c_str());
                SetEnvironmentVariableW(L"TEMP", build_tmp.c_str());
            }
        }
        // The Series S probe measured a 5,120 MB app limit and a 4,864 MB commit ceiling. Compile one
        // translation unit at a time and leave headroom for the linker.
        SetEnvironmentVariableW(L"LONGSHOT_MEM_LIMIT_GB", L"3.0");
        SetEnvironmentVariableW(L"LONGSHOT_MEM_RESERVE_GB", L"1.5");

        // (the Rust builder: ROMFS and ExeFS given apart, events as JSON Lines on stdout; keep --store on the writable drive)
        std::error_code store_ec;
        const fs::path store = work / "store";
        fs::create_directories(store, store_ec);
        // (the player's ROMFS may sit in the build's game folder, Longshot\game\romfs or a copy beside it: the builder
        // reads the one it is given and leaves every other as it is)
        std::wstring cmd = L"\"" + builder.wstring() + L"\" dev build" +
                           L" --romfs \"" + romfs_folder.wstring() + L"\" --exefs \"" + exefs_folder.wstring() +
                           L"\" --out \"" + out.wstring() + L"\" --work \"" + work.wstring() +
                           L"\" --store \"" + store.wstring() +
                           L"\" --no-prepare-shaders --jobs " + std::to_wstring(p.compile_jobs) + L" --output json";
        // (write the build log to the chosen log storage: External = <drive>\Longshot\build.log, Internal = LocalState\Longshot\build.log)
        std::string log_storage;
        {
            std::lock_guard lk(S.m);
            log_storage = S.tuning.log_storage;
        }
        const fs::path log_dir = lx::log_folder(drive, local_folder, log_storage);
        if (!log_dir.empty()) {
            std::error_code le;
            fs::create_directories(log_dir, le);
            if (!le)
                cmd += L" --log \"" + (log_dir / "build.log").wstring() + L"\"";
        }

        // (a link that failed without the linker's own error, the objects not at fault, is retried once: the builder
        // keeps the lift and the objects and only links again)
        DWORD exit_code = 0;
        bool drive_fault = false;   // (the builder's drive_error: the drive could not read its own files)
        for (int attempt = 1; attempt <= 2; ++attempt) {
            HANDLE r_pipe, w_pipe;
            SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
            if (!CreatePipe(&r_pipe, &w_pipe, &sa, 0)) {
                S.note("Could not create pipe for build output.");
                return;
            }
            SetHandleInformation(r_pipe, HANDLE_FLAG_INHERIT, 0);

            STARTUPINFOW si{sizeof si};
            si.dwFlags |= STARTF_USESTDHANDLES;
            si.hStdOutput = w_pipe;
            si.hStdError = w_pipe;
            PROCESS_INFORMATION pi{};
            std::wstring cmd_line = cmd;

            if (!CreateProcessW(builder.c_str(), cmd_line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
                DWORD err = GetLastError();
                S.note("CreateProcessW failed (" + std::to_string(err) + ").");
                CloseHandle(r_pipe);
                CloseHandle(w_pipe);
                return;
            }
            CloseHandle(w_pipe);
            {
                std::lock_guard lk(S.m);
                S.builder = pi.hProcess;
            }

            bool link_retry = false;
            drive_fault = false;
            std::string line_buf;
            char buf[256];
            DWORD read_bytes = 0;
            while (ReadFile(r_pipe, buf, sizeof buf, &read_bytes, nullptr) && read_bytes > 0) {
                for (DWORD i = 0; i < read_bytes; ++i) {
                    if (buf[i] == '\n') {
                        if (!line_buf.empty()) {
                            {
                                std::lock_guard lk(S.m);
                                S.build.line(line_buf, GetTickCount64());
                            }
                            const std::string type = lx::json_text(line_buf, "type");
                            if (type == "stage") {
                                const std::string text = lx::json_text(line_buf, "text");
                                const std::string stage = lx::json_text(line_buf, "stage");
                                S.note(text.empty() ? stage : text);
                            } else if (type == "log") {
                                const std::string text = lx::json_text(line_buf, "text");
                                S.note(text);
                                if (attempt == 1 && text.find("not for its objects' sake") != std::string::npos) link_retry = true;
                            } else if (type == "error") {
                                S.note("Error: " + lx::json_text(line_buf, "text"));
                                drive_fault = lx::json_text(line_buf, "code") == "drive_error";
                            } else if (type == "warning") {
                                S.note("Warning: " + lx::json_text(line_buf, "text"));
                            } else if (type == "done") {
                                S.note("Build complete! YeetShot's game module is ready. Press A on Play to start.");
                            }
                            line_buf.clear();
                        }
                    } else if (buf[i] != '\r') {
                        line_buf.push_back(buf[i]);
                    }
                }
            }
            CloseHandle(r_pipe);
            WaitForSingleObject(pi.hProcess, INFINITE);
            GetExitCodeProcess(pi.hProcess, &exit_code);
            bool stopped;
            {
                std::lock_guard lk(S.m);
                S.builder = nullptr;   // (before its handle is closed: stop_build() takes it from there)
                stopped = S.stopping && exit_code == ERROR_CANCELLED;
            }
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            if (stopped) {
                S.log("Build: stopped by the player after " + std::to_string((GetTickCount64() - build_since) / 60000) + " min.");
                return S.note("The build is stopped. What it compiled is kept: Build goes on from there. A game you built before still plays.");
            }

            if (exit_code == 0 || !link_retry || attempt == 2) break;
            S.note("The link failed, the objects not at fault: the next build links again - retrying once...");
            {
                std::lock_guard lk(S.m);
                S.build = {};
            }
        }

        S.log("Build: ended with " + std::to_string(exit_code) + " after " + std::to_string((GetTickCount64() - build_since) / 60000) +
              " min, " + free_space(base) + " free; the game there now: " + file_facts(lx::module_path(base)) + ".");
        if (exit_code != 0) {
            if (exit_code == 0xC0000135u)
                S.note("Build failed to start: missing DLL on console (0xC0000135).");
            else
                S.note("Build finished with exit code " + std::to_string(exit_code) + ".");
            std::error_code ec;
            if (drive_fault)   // (Build again stops at the same file until the drive is repaired)
                S.note("The drive has errors. Repair it on a PC first, then press Build again. A game you built before is still there, but it "
                       "may be damaged too.");
            else if (fs::exists(lx::module_path(base), ec))
                S.note("The build did not finish, so the game is still the one built before: Play starts that one. Press Build "
                       "again: it goes on from what is compiled already.");
        } else {
            bool left;
            {
                std::lock_guard lk(S.m);
                write_file(lx::built_with_path(base), S.version + "\n");
                left = S.build.left_behind;
            }
            g_game_built = !left;   // (what could not be stopped holds the memory they need)
            if (left)
                S.note("The game is built. Restart the console before you play: a program of the build could not be stopped, and it holds memory "
                       "the game needs.");
        }
        return;
    }

    if (romfs_folder.empty() || exefs_folder.empty()) {
        S.note("Select both a ROMFS folder and an ExeFS folder before building. The ExeFS folder is the game dump's "
               "exefs folder (it holds the main file); the launcher scans the USB drives - press A on the ExeFS row to "
               "rescan.");
        return;
    }
    // (measure and provide the estimate: the builder is not in the package or on the drive)
    S.note("Measuring this console's CPU (about ten seconds)...");
    auto b = bench::run();
    double hours = lx::build_hours(kPcBuildMinutes, kPcBenchAllMs, kPcThreads, b.one_ms, p.compile_jobs);
    char line[256];
    snprintf(line, sizeof line, "CPU: %.0f ms on one thread. Building here in %s mode (%u file(s) at a time): roughly %.1f hours.",
             b.one_ms, p.name, p.compile_jobs, hours);
    S.note(line);
    if (!builder.empty() && fs::exists(builder, ec)) {
        S.note("The package's tools are here, but its on-console builder is not: build the game module on a PC for now.");
    } else {
        S.note("Build tools (longshot-builder.exe and llvm-mingw) were not found in the app or USB drive.");
    }
}

// A on the Build row while it builds: the second press stops it. The compilers end with the builder (its job, build-core's sys.rs)
void stop_build() {
    bool again = false;
    {
        std::lock_guard lk(S.m);
        if (S.work != Work::build || !S.builder || S.stopping) return;
        again = S.stop_asked.press(GetTickCount64(), 8000);
        if (again) S.stopping = TerminateProcess(S.builder, ERROR_CANCELLED) != 0;
    }
    S.note(again ? "Stopping the build..." : "Press A on Build once more to stop the build. What is compiled is kept.");
}

// Asks GitHub for the newest launcher. What went wrong, "" when it answered (also with another thread asking already)
std::string ask_github() {
    {
        std::lock_guard lk(S.m);
        if (S.asking) return {};
        S.asking = true;
    }
    struct Asked {
        ~Asked() {
            std::lock_guard lk(S.m);
            S.asking = false;
        }
    } asked;
    try {
        winrt::Windows::Web::Http::HttpClient http;
        std::string version;
        {
            std::lock_guard lk(S.m);
            version = S.version;
        }
        // (GitHub refuses a request that names no program)
        http.DefaultRequestHeaders().TryAppendWithoutValidation(L"User-Agent", L"YeetShot");
        const auto get = http.GetAsync(winrt::Windows::Foundation::Uri(widen(lx::newest_url(version))));
        if (get.wait_for(std::chrono::seconds(20)) == winrt::Windows::Foundation::AsyncStatus::Started) {
            get.Cancel();
            return "no answer in 20 seconds";
        }
        const auto answer = get.GetResults();
        if (!answer.IsSuccessStatusCode()) return "it answered " + std::to_string(int(answer.StatusCode()));
        const lx::Release newest = lx::newest_release(narrow(std::wstring(answer.Content().ReadAsStringAsync().get())));
        if (newest.version.empty()) return "its newest release is not an Xbox one";
        S.log(std::string("Update: the newest ") + (lx::is_nightly(version) ? "nightly" : "stable") + " launcher on GitHub is " + newest.version + (newest.ready ? "." : ", its package not there yet."));
        std::lock_guard lk(S.m);
        S.newest = newest, S.asked = true;
        return {};
    } catch (const winrt::hresult_error& e) {
        char code[16];
        snprintf(code, sizeof code, "0x%08x", unsigned(int32_t(e.code())));
        return "no connection (" + std::string(code) + ")";
    }
}

// (as the app starts: said only when there is something to install)
void look_for_launcher() {
    const std::string why = ask_github();
    if (!why.empty()) return S.log("Update: GitHub was not asked at the start: " + why + ".");
    std::string version;
    lx::Release newest;
    {
        std::lock_guard lk(S.m);
        version = S.version, newest = S.newest;
    }
    if (newest.ready && lx::newer(newest.version, version))
        S.note("Launcher " + newest.version + " is out: choose Update to see how to install it.");
}

void prepare(bool pressed);
// The Build row's A: the game, then its shaders and pipelines (Precompile)
void build_game() {
    g_game_built = false;
    run_or_measure_build("Build");
    if (g_game_built.exchange(false)) prepare(false);
}

// The Update row's A: a launcher that is out, or else the game where it is an older version's, and then what is missing of its shaders and pipelines
void run_update() {
    {
        std::lock_guard lk(S.m);
        if (S.work != Work::none || S.asking || g_playing) return;
    }
    if (const std::string why = ask_github(); !why.empty())
        S.note("GitHub could not say whether there is a new launcher: " + why + ".");
    std::string version;
    lx::Release newest;
    fs::path base;
    {
        std::lock_guard lk(S.m);
        version = S.version, newest = S.newest;
        if (S.tuning.build_storage == "internal") base = local_folder;
        else if (S.romfs >= 0 && S.romfs < int(S.romfs_folders.size())) {
            base = S.romfs_folders[S.romfs].drive_root;
            if (base.empty()) base = S.romfs_folders[S.romfs].folder.root_path();
        }
    }
    const std::string built = base.empty() ? std::string() : lx::built_with(base);
    const lx::Game game = base.empty() ? lx::Game::none : lx::game_state(lx::module_path(base), built, version);
    switch (lx::update_step(version, newest, game)) {
    case lx::UpdateStep::install: {
        S.log("Update: how to install " + newest.version + " is shown.");
        std::lock_guard lk(S.m);
        S.install_page = true;
        return;
    }
    case lx::UpdateStep::build:
        if (base.empty()) S.note("Select a ROMFS folder first: the game is on its drive.");
        else if (game == lx::Game::damaged)
            S.note("The game's file at " + narrow(lx::module_path(base).wstring()) + " is damaged or not all there. Press Build: it goes on "
                   "from what is compiled already.");
        else
            S.note("No Build has finished in this Build storage, so there is no game to update. Press Build: it goes on from what is compiled "
                   "already.");
        return;
    case lx::UpdateStep::nothing:
        S.note("The game is up to date: " + version + " built it.");
        return prepare(false);
    case lx::UpdateStep::game: break;
    }
    S.note("Updating the game from " + (built.empty() ? std::string("an older version") : built) + " to " + version + ". " +
           (lx::compiled_files_kept(lx::work_folder(base))
                ? "Only what changed is compiled; joining it into the game takes the most time. The game you have stays until the new one is done."
                : "The files compiled before are gone from the work folder, so this takes as long as the first Build."));
    g_game_built = false;
    run_or_measure_build("Update");
    if (g_game_built.exchange(false)) prepare(false);
}

// ---- the game: the module built on the drive, its main on a thread of its own ----

CoreWindow g_window{nullptr};

struct GameStart {
    int (*main)(int, char**);
    std::vector<std::string> args;
};

DWORD WINAPI game_thread(void* p) {
    auto* g = static_cast<GameStart*>(p);
    std::vector<char*> argv;
    for (auto& a : g->args) argv.push_back(a.data());
    argv.push_back(nullptr);
    const int code = g->main(int(g->args.size()), argv.data());
    g_last_run.ended();
    S.note("The game ended (" + std::to_string(code) + ").");
    g_playing = false;
    return 0;
}

// (the process's private memory, some microseconds; 0: not known)
uint64_t own_memory() {
    struct Counters {
        DWORD cb, faults;
        SIZE_T peak_working_set, working_set, peak_paged, paged, peak_nonpaged, nonpaged, pagefile, peak_pagefile, private_usage;
    } c{};
    using Ask = BOOL(WINAPI*)(HANDLE, Counters*, DWORD);
    static const Ask ask = [] {
        const HMODULE k = GetModuleHandleW(L"kernel32.dll");
        return k ? reinterpret_cast<Ask>(reinterpret_cast<void*>(GetProcAddress(k, "K32GetProcessMemoryInfo"))) : nullptr;
    }();
    c.cb = sizeof c;
    return ask && ask(GetCurrentProcess(), &c, sizeof c) ? c.private_usage : 0;
}
lx::ConsoleCount g_count;
std::atomic<uint64_t> g_code_held{0};      // (the game's code in memory, which the console counts and own_memory() has not)
std::atomic<uint64_t> g_count_failed{0};   // (how often the console did not say)
std::atomic<int32_t> g_count_error{0};
std::atomic<uint64_t> g_count_again{0};    // (when it is asked again after that: each try that fails takes long)

// (what the console counts of the app's memory: for the renderer, which keeps under the limit by it. No line in the log here: the
// last words ask it too, whatever the thread holds)
uint64_t console_memory() {
    const uint64_t now = GetTickCount64();
    uint64_t says = 0;
    if (now >= g_count_again) {
        try {
            says = winrt::Windows::System::MemoryManager::AppMemoryUsage();
        } catch (const winrt::hresult_error& e) {
            g_count_error = e.code();
        } catch (...) {
        }
        if (!says) ++g_count_failed, g_count_again = now + 1000;
    }
    const uint64_t own = own_memory();
    return g_count.count(says, own ? own + g_code_held : 0, now);
}

// The last line of an app that ends itself (d3d_ends.h), straight to launcher.log: the thread that ends may hold any lock, and there may
// be no memory left
void last_words(const char* text) {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char line[640];
    const int n = snprintf(line, sizeof line, "%02u:%02u:%02u  YeetShot ended itself. %s\r\n", t.wHour, t.wMinute, t.wSecond, text);
    const HANDLE f = CreateFile2(S.file_now, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_ALWAYS, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    if (n > 0) WriteFile(f, line, DWORD((std::min)(n, int(sizeof line) - 1)), &wrote, nullptr);
    FlushFileBuffers(f);
    CloseHandle(f);
}
void last_memory() {
    char text[80];
    snprintf(text, sizeof text, "%llu MB were in use.", static_cast<unsigned long long>(console_memory() >> 20));
    last_words(text);
}

// Last-resort Xbox UWP crash capture: SetUnhandledExceptionFilter is bypassed on consoles and pe_loader modules are invisible to
// GetModuleHandleExA. Logs fatal hardware exceptions directly to launcher.log with no locks or heap allocations, leaving SEH intact.
LONG CALLBACK launcher_crash_veh(EXCEPTION_POINTERS* info) {
    if (!info || !info->ExceptionRecord || !info->ContextRecord || !S.file_now[0]) return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD* rec = info->ExceptionRecord;
    const DWORD code = rec->ExceptionCode;
    if (code != 0xC0000005 && code != 0xC0000006 && code != 0xC000001D && code != 0xC0000094 && code != 0xC0000096 &&
        code != 0xC00000FD && code != 0xC0000374 && code != 0xC0000409 && code != 0xC0000602 && code != 0x80000003)
        return EXCEPTION_CONTINUE_SEARCH;
    static std::atomic<int> seen{0};
    if (seen.fetch_add(1, std::memory_order_relaxed) >= 16) return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t rip = info->ContextRecord->Rip;
    const uint64_t rsp = info->ContextRecord->Rsp;
    const char* op = "fault";
    uint64_t target = 0;
    if (code == 0xC0000005 && rec->NumberParameters >= 2) {
        op = rec->ExceptionInformation[0] == 1 ? "write" : rec->ExceptionInformation[0] == 8 ? "exec" : "read";
        target = rec->ExceptionInformation[1];
    }
    char mod[64] = "?";
    size_t off = static_cast<size_t>(rip);
    lx::modules::module_at(reinterpret_cast<const void*>(static_cast<uintptr_t>(rip)), mod, sizeof mod, &off);
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char line[320];
    const int n = snprintf(line, sizeof line,
                           "%02u:%02u:%02u  CRASH: exception 0x%08lx (%s 0x%llx) at %s+0x%zx (tid %lu, rip 0x%llx rsp 0x%llx)\r\n",
                           t.wHour, t.wMinute, t.wSecond, static_cast<unsigned long>(code), op,
                           static_cast<unsigned long long>(target), mod, off, static_cast<unsigned long>(GetCurrentThreadId()),
                           static_cast<unsigned long long>(rip), static_cast<unsigned long long>(rsp));
    const HANDLE f = CreateFile2(S.file_now, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_ALWAYS, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        if (n > 0) WriteFile(f, line, DWORD((std::min)(n, int(sizeof line) - 1)), &wrote, nullptr);
        FlushFileBuffers(f);
        CloseHandle(f);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// One look at the app's memory, for the report of a crash. The MB in use
uint64_t minute_sample() {
    const uint64_t used = console_memory() >> 20, round = g_window_round, at = GetTickCount64();
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char clock[16];
    snprintf(clock, sizeof clock, "%02u:%02u:%02u", t.wHour, t.wMinute, t.wSecond);
    unsigned error = 0;
    const unsigned refused = pel_demand_refused(&error);
    g_last_minute.add({clock, used, own_memory() >> 20, g_code_held >> 20, round && at > round ? at - round : 0, refused, error});
    return used;
}

// (while the game runs: its code that did not run lately goes back to the console near the limit, and launcher.log says every
// minute how much of it is in memory. A thread of its own: the page's stands still in a load)
void watch_code(pel_module* m, uint64_t limit_mb) {
    uint64_t given = 0, last_given = 0;
    bool told = false;
    for (int n = 1; g_playing; ++n) {
        Sleep(lx::kCodeTrimEveryMs);
        if (!told)   // (the game loads the renderer)
            // (loaded by YeetShot itself: Windows knows of no such module, and the renderer never heard the console's count, issue 37)
            if (void* r = lx::modules::loaded("longshot_d3d12.dll"))
                if (auto asks = (void (*)(uint64_t (*)()))lx::modules::proc_address(r, "longshot_d3d12_memory_asks")) {
                    asks(console_memory);
                    told = true;
                }
        if (!pel_demand_size(m)) {
            if (told) return;
            continue;
        }
        g_code_held = pel_demand_held(m);
        const uint64_t used = minute_sample();
        if (const size_t look = lx::code_to_look_at(used, limit_mb, g_code_held >> 20)) given += pel_demand_trim(m, look);
        if (n % (60000 / lx::kCodeTrimEveryMs)) continue;
        S.log("status: " + std::to_string(used) + " MB in use, " + std::to_string(own_memory() >> 20) + " MB by the app's own count" +
              (g_count_failed ? " (the console did not say " + std::to_string(g_count_failed) + " times, error " +
                                    std::to_string(g_count_error) + ")" : std::string()) + ".");
        S.log("status: the game's code: " + std::to_string(pel_demand_held(m) >> 20) + " MB in memory, " +
              std::to_string(pel_demand_read(m) >> 20) + " MB read, " + std::to_string((given - last_given) >> 20) +
              " MB given back in the last minute.");
        last_given = given;
    }
}

// Where the game is that the rows name, and what the console is
struct GamePlace {
    fs::path romfs_folder, drive, base, module;
    lx::Model model;
    uint64_t memory_limit, expected_memory_limit;
};
// The work begins (S.work: a Working ends it). false: something else runs, or no ROMFS is selected, which is said
bool game_place(Work work, GamePlace& at) {
    std::lock_guard lk(S.m);
    if (S.work != Work::none || g_playing) return false;
    if (S.romfs < 0 || S.romfs >= int(S.romfs_folders.size())) {
        S.notes.push_back("Select a ROMFS folder first.");
        return false;
    }
    at.romfs_folder = S.romfs_folders[S.romfs].folder;
    at.drive = S.romfs_folders[S.romfs].drive_root;
    if (at.drive.empty()) at.drive = at.romfs_folder.root_path();
    at.model = S.model, at.memory_limit = S.memory_limit, at.expected_memory_limit = S.expected_memory_limit;
    // (the module lives where Build put it: the chosen storage)
    at.base = S.tuning.build_storage == "internal" ? local_folder : at.drive;
    at.module = lx::module_path(at.base);
    S.work = work;
    return true;
}
bool module_there(const GamePlace& at) {
    std::error_code ec;
    if (fs::exists(at.module, ec)) return true;
    S.note("No game module yet at " + narrow(at.module.wstring()) +
           ": press Build on the Play tab to compile it on this console from the selected ROMFS and ExeFS folders.");
    return false;
}

struct Settings {
    const lx::Profile* profile;
    lx::modules::Renderer renderer;
    lx::AppSettings tuning;
    int limit_mb;
    std::wstring text;   // (each as it was put: the renderer reads them once, so another text needs YeetShot started again)
};
Settings renderer_settings(const GamePlace& at) {
    Settings out;
    const lx::Model model = at.model;
    const uint64_t memory_limit = at.memory_limit, expected_memory_limit = at.expected_memory_limit;
    std::error_code ec;
    const auto put = [&out](const wchar_t* name, const wchar_t* value) {
        lx::modules::set_env(name, value);
        if (!wcsncmp(name, L"RX_", 3)) out.text += std::wstring(name) + L"=" + (value ? value : L"") + L"\n";   // (the others are the game's)
    };
    // (the mode's renderer settings: in the environment the modules read (set_env), before they load and read it)
    lx::Mode mode;
    lx::modules::Renderer renderer;
    lx::AppSettings tuning;
    {
        std::lock_guard lk(S.m);
        mode = S.mode, renderer = S.renderer, tuning = S.tuning;
    }
    // (if this package does not carry the selected renderer, start with the one it does: the game has no second chance)
    const lx::modules::Renderer in_package = lx::modules::renderer_for_package(renderer, g_has_vulkan, g_has_d3d12);
    if (in_package != renderer) {
        renderer = in_package;
        S.note(std::string("The selected renderer is not in this package: starting with ") +
               lx::modules::renderer_display_name(renderer) + ".");
    }
    const lx::Profile& profile = active_profile(mode, model, memory_limit);
    for (const auto& [name, value] : profile.env)
        put(widen(name).c_str(), widen(value).c_str());
    try {
        S.log("Settings: " + std::string(profile.name) + " mode; the app has " +
              std::to_string(winrt::Windows::System::MemoryManager::AppMemoryUsage() >> 20) + " MB in use of " +
              std::to_string(winrt::Windows::System::MemoryManager::AppMemoryUsageLimit() >> 20) + " before the game loads.");
    } catch (...) {}
    const int limit_mb = lx::limit_to_keep(tuning.hard_limit_mb, (std::max)(memory_limit, expected_memory_limit) >> 20);
    const std::string renderer_cap = std::to_string(lx::renderer_memory_cap_mb(profile, expected_memory_limit));
    put(L"RX_VK_MEMORY_MB", widen(renderer_cap).c_str());
    // (the Renderer row: RX_D3D12 picks the host's Direct3D 12 back end (longshot_d3d12.dll) instead of Vulkan + Dozen)
    put(L"RX_D3D12", lx::modules::renderer_env_value(renderer));
    // (the console's memory: the D3D12 back end's budgets sized for a desktop card would take more than this app is given.
    // Apply the verified <5 GB Series S defaults first, then layer the player's Graphics & Advanced tab overrides on top.)
    if (lx::modules::renderer_lean_memory(renderer)) {
        for (const auto& [name, value] : lx::modules::renderer_memory_env(renderer))
            put(widen(name).c_str(), widen(value).c_str());
        put(L"RX_D3D12_MAX_RT_DIM", widen(std::to_string(tuning.max_rt_dim)).c_str());
        put(L"RX_D3D12_MAX_VOL_DIM", widen(std::to_string(tuning.max_vol_dim)).c_str());
        put(L"RX_D3D12_MAX_VOL_DEPTH", widen(std::to_string(tuning.max_vol_depth)).c_str());
        put(L"RX_D3D12_VRAM_BUDGET_MB", widen(std::to_string(tuning.vram_budget_mb)).c_str());
        put(L"RX_D3D12_TEXTURE_BUDGET_MB", widen(std::to_string(tuning.tex_budget_mb)).c_str());
        put(L"RX_D3D12_SPLIT_SPARSE_POOLS", tuning.split_sparse ? L"1" : L"0");
        put(L"RX_D3D12_RECLAIM_ZERO", tuning.reclaim_zero ? L"1" : L"0");
        put(L"RX_D3D12_OCC_QUERIES", tuning.occlusion_queries ? L"1" : L"0");
        put(L"RX_D3D12_DRAWN_WRITE_BACK", tuning.ground_tiles ? L"1" : L"0");
        put(L"RX_D3D12_VRAM_LOG", tuning.vram_log ? L"1" : L"0");
        // (HOS_RT_POOL_MB: Auto leaves it unset so the host scales the render-target pool with the output;
        //  a chosen value is passed as it is. RX_D3D12_HARD_LIMIT_MB: the governor's 5 GB ceiling)
        put(L"HOS_RT_POOL_MB", tuning.rt_pool_mb > 0 ? widen(std::to_string(tuning.rt_pool_mb)).c_str() : nullptr);
        put(L"RX_D3D12_HARD_LIMIT_MB", widen(std::to_string(limit_mb)).c_str());
        put(L"HOS_RESOURCE_ROOM_MB", widen(std::to_string(lx::room_for_game(limit_mb))).c_str());
        // (the shaders made are kept in the app's own folder: beside the renderer, in the package, most consoles let nothing
        // be written, and each start made every shader again)
        const fs::path cache = lx::shader_cache_folder(local_folder);
        fs::create_directories(cache, ec);
        put(L"RX_D3D12_CACHE_DIR", fs::is_directory(cache, ec) ? cache.c_str() : nullptr);
        const fs::path share_dir = !at.drive.empty() ? at.drive / "Longshot" : local_folder;
        fs::create_directories(share_dir, ec);
        put(L"RX_D3D12_SHARE_DIR", fs::is_directory(share_dir, ec) ? share_dir.c_str() : nullptr);
        S.note("D3D12 <5 GB profile: " + tuning.output_res + ", " +
               (tuning.vram_budget_mb > 0 ? std::to_string(tuning.vram_budget_mb) + " MB" : std::string("Auto")) +
               " VRAM / " + std::to_string(tuning.tex_budget_mb) + " MB tex, RT " + std::to_string(tuning.max_rt_dim) +
               ", vol " + std::to_string(tuning.max_vol_dim) + "x" + std::to_string(tuning.max_vol_depth) + ".");
    }
    out.profile = &profile, out.renderer = renderer, out.tuning = tuning, out.limit_mb = limit_mb;
    return out;
}

void configure_modules() {
    // (the package's modules: the renderer, Dozen and the TLS slot; DComp.DLL is the app's own, for Dozen's swap chain)
    static const bool modules_ready = [] {
        lx::modules::Config cfg;
        cfg.folder = package_folder.empty() ? std::wstring(winrt::Windows::ApplicationModel::Package::Current().InstalledLocation().Path())
                                            : package_folder.wstring();
        cfg.local_state = local_folder.wstring();
        cfg.log = [](const std::string& s) {
            OutputDebugStringA((s + "\n").c_str());
            S.note(s);
        };
        lx::modules::configure(cfg);
        lx::modules::add_virtual("dcomp.dll", lx::dcomp::lookup);
        lx::present::set_note([](const char* s) { S.note(s); });
        lx::dcomp::set_show(lx::present::set_game);
        lx::modules::set_motors(lx::platform_motors);
        return true;
    }();
    (void)modules_ready;
    lx::modules::Renderer renderer;
    {
        std::lock_guard lk(S.m);
        renderer = S.renderer;
    }
    lx::modules::set_renderer(renderer);
}

// The game's module, loaded once: Precompile needs it too (the desktop functions the renderer imports are its stand-ins), and Play
// goes on with the one that is there. null: it did not load, which is said
struct LoadedGame {
    pel_module* module = nullptr;
    fs::path path;
    std::string facts;
} g_loaded;   // (S.work's: one at a time)
pel_module* load_game(const fs::path& path) {
    if (g_loaded.module) return g_loaded.module;
    char err[512];
    pel_module* m = lx::modules::load(path.wstring(), err, sizeof err);
    if (!m) {
        S.note(std::string("The game module did not load: ") + err);
        return nullptr;
    }
    // (the desktop functions the renderer and Dozen import, answered by the game's stand-ins: host/uwp/win32_uwp.c)
    if (auto win32 = reinterpret_cast<lx::modules::Lookup>(pel_symbol(m, "longshot_uwp_win32"))) lx::modules::set_win32(win32);
    g_loaded = {m, path, file_facts(path)};
    return m;
}

std::wstring g_prepared_with;   // (S.work's: the settings the renderer read at Precompile; empty: it did not run)
void unload_game() {
    if (!g_prepared_with.empty()) return;   // (the renderer is loaded too, and calls into it)
    pel_unload(g_loaded.module);
    g_loaded = {};
}

// Precompile had the renderer read its settings and the game's file be loaded, once for this run of the app
bool g_prepare_lost = false;    // (as above: the driver stopped in it)

// Why what comes next needs YeetShot started again, "" when it does not. settings: as Play has just put them, null for a build
std::string needs_restart(const fs::path* module, const Settings* settings) {
    if (g_prepared_with.empty()) return {};
    if (g_prepare_lost) return "The console's graphics driver gave up during Precompile";
    if (!settings) return "Precompile has the game's file open";
    if (module && (*module != g_loaded.path || file_facts(*module) != g_loaded.facts)) return "The game's file is another one than at Precompile";
    if (settings->text != g_prepared_with) return "The settings changed after Precompile";
    return {};
}
void restart_for(const std::string& why, const char* then) {
    S.note(why + ": YeetShot starts again now. Then press " + then + ".");
    Sleep(4000);   // (to be read)
    lx::platform_restart();
    Sleep(2000);   // (the console ends the app: past here it did not)
    S.note(std::string("The console did not start YeetShot again. Close it (the Menu button on its tile, then Quit), open it, and press ") + then + ".");
}

std::atomic<bool> g_prepare_stop{false};
void stop_prepare() {
    bool again = false;
    {
        std::lock_guard lk(S.m);
        if (S.work != Work::prepare || S.stopping) return;
        again = S.stop_asked.press(GetTickCount64(), 8000);
        if (again) S.stopping = true, g_prepare_stop = true;
    }
    S.note(again ? "Stopping Precompile: what is being made is finished first..." : "Press A once more to stop Precompile. What is made is kept.");
}

// What play asked for on this console, as a file players attach to a comment (share_pipelines.h): written beside launcher.log at the app's
// start and by the Share pipelines row, which says where it is. pressed: by the row
void share_pipelines(bool pressed) {
    static std::mutex one;
    std::lock_guard lk(one);
    fs::path folder = local_folder;
    std::string from;
    {
        std::lock_guard l2(S.m);
        if (S.romfs >= 0 && S.romfs < int(S.romfs_folders.size()) && !S.romfs_folders[S.romfs].drive_root.empty()) folder = S.romfs_folders[S.romfs].drive_root / "Longshot";
        from = std::string("an ") + lx::model_name(S.model) + ", YeetShot " + S.version;
    }
    try {   // (whatever a drive does)
        const lx::PipelinesToShare list = lx::pipelines_to_share(lx::shader_cache_folder(local_folder) / "longshot_d3d12_draws.bin", package_folder / lx::kSharedPipelines, from);
        const fs::path file = folder / lx::kShareFile;
        const bool written = lx::share_file_write(file, list);
        if (pressed) return S.note(lx::share_said(list, written, narrow(file.wstring())));
        if (list.asked)
            S.log("Pipelines: the game asked for " + std::to_string(list.asked) + " on this console, " + std::to_string(list.fresh) + " of them not shared yet" +
                  (written ? "." : ": " + narrow(file.wstring()) + " could not be written."));
    } catch (const std::exception& e) {
        S.log(std::string("Pipelines: no list to share: ") + e.what() + ".");
        if (pressed) S.note("The list of pipelines could not be made: launcher.log says why.");
    }
}

// Precompile, which Build and Update end with: the renderer makes the game's shaders and slowest pipelines with no game running
// (gpu/d3d12/d3d_prepare_api.cpp), in this process, where Play then finds them. pressed: by a row of its own (Warm up, Recompile pipelines)
void prepare(bool pressed) {
    GamePlace at;
    if (!game_place(Work::prepare, at)) return;
    Working working;
    g_prepare_stop = false;
    if (!module_there(at)) return;
    lx::modules::Renderer renderer_row;
    {
        std::lock_guard lk(S.m);
        renderer_row = S.renderer;
    }
    if (lx::modules::renderer_for_package(renderer_row, g_has_vulkan, g_has_d3d12) != lx::modules::Renderer::d3d12)
        return pressed ? S.note("Precompile is for the D3D12 renderer: choose it in the Renderer row.") : S.log("Precompile: not for this renderer.");
    const fs::path game = lx::game_out(at.base), cache = lx::shader_cache_folder(local_folder);
    std::error_code ec;
    fs::path list = game / "longshot_shaders.bin";
    if (!fs::exists(list, ec) && fs::exists(game / "data" / "longshot_shaders.bin", ec)) list = game / "data" / "longshot_shaders.bin";
    LongshotPrepareGot got{};
    if (!fs::exists(list, ec)) {
        got.result = LONGSHOT_PREPARE_NO_LIST;
        return S.note(lx::prepare_said(got, false));
    }
    {
        const uint64_t there = fs::file_size(cache / "longshot_d3d12_programs.bin", ec);
        const uint64_t need = lx::prepare_room(ec ? 0 : there);
        const auto room = fs::space(local_folder, ec);
        if (!ec && room.available < need) {
            bool go;
            {
                std::lock_guard lk(S.m);
                go = S.room_asked.press(GetTickCount64(), 60000);
            }
            if (!go)
                return S.note("Precompile may need " + mb(need) + " of the console's own storage, and " + mb(room.available) +
                              " is free. Make room, or press Update again to make as many shaders as fit.");
        }
    }
    const Settings settings = renderer_settings(at);
    if (const std::string why = needs_restart(&at.module, &settings); !why.empty()) return restart_for(why, "Update");
    S.log("Precompile: " + narrow(list.wstring()) + " (" + file_facts(list) + "), " + free_space(local_folder) + " free in the app's own storage, " +
          std::to_string(console_memory() >> 20) + " MB in use.");
    S.note("Precompile starts. Keep YeetShot on the screen: the console pauses it when you leave the app.");
    configure_modules();
    if (!load_game(at.module)) return;
    g_prepared_with = settings.text;
    void* renderer = lx::modules::load_library("longshot_d3d12.dll");
    const auto symbol = [renderer](const char* name) { return renderer ? lx::modules::proc_address(renderer, name) : nullptr; };
    const auto make = reinterpret_cast<longshot_d3d12_prepare_fn>(symbol("longshot_d3d12_prepare"));
    if (!make) return S.note("The renderer in this package cannot precompile: install the newest YeetShot.");
    if (auto asks = reinterpret_cast<void (*)(uint64_t (*)())>(symbol("longshot_d3d12_memory_asks"))) asks(console_memory);
    struct Going {
        uint64_t looked = 0;
        bool no_room = false;
    } going;
    const std::string path = narrow(list.wstring());
    LongshotPrepareAsk ask{};
    ask.version = LONGSHOT_PREPARE_VERSION;
    ask.workers = 6;   // (of 8 logical processors: the page and the system have the rest)
    ask.list = path.c_str(), ask.ctx = &going;
    ask.log = [](const char* line) { S.log(line); };
    ask.at = [](void* ctx, const LongshotPrepareAt* now) {
        auto* g = static_cast<Going*>(ctx);
        const uint64_t t = GetTickCount64();
        {
            std::lock_guard lk(S.m);
            S.prepare.at(*now, t);
        }
        if (t - g->looked >= 5000) {
            g->looked = t;
            std::error_code se;
            const auto room = fs::space(local_folder, se);
            g->no_room = !se && room.available < lx::kPrepareLeastRoom;
        }
        return int(g_prepare_stop || g->no_room);
    };
    {
        const lx::LastWork::Going cut_short(g_last_work, lx::LastWork::What::prepare);
        make(&ask, &got);
    }
    g_prepare_lost = got.result == LONGSHOT_PREPARE_LOST;
    S.log("Precompile: result " + std::to_string(got.result) + ", " + std::to_string(got.shaders_left) + " shaders left to play, the pipelines " +
          (got.pipelines_saved ? "kept on the disk, " : "held in memory, ") + std::to_string(got.memory_mb) + " MB in use" +
          (got.memory_short ? ": as many pipelines as fit beside the game; the others are made in play." : "."));
    S.note(lx::prepare_said(got, going.no_room));
}

// The Recompile pipelines row: the disk's pipelines are thrown away and made again. Kept: the shaders, what play asked for, and what the
// driver stopped in
void recompile_pipelines() {
    {
        std::lock_guard lk(S.m);
        if (S.work != Work::none || g_playing) return;
    }
    if (!g_prepared_with.empty()) return restart_for("Precompile has the pipelines' file open", "Recompile pipelines");
    bool go;
    {
        std::lock_guard lk(S.m);
        go = S.recompile_asked.press(GetTickCount64(), 20000);
    }
    if (!go) return S.note("This throws the pipelines on the console away and makes them again, which can take hours. Press it again to do it.");
    S.log("Recompile pipelines: " + std::to_string(lx::forget_pipelines(lx::shader_cache_folder(local_folder)) >> 20) + " MB of pipelines are thrown away.");
    prepare(true);
}

void play() {
    GamePlace at;
    std::error_code ec;
    if (!game_place(Work::play, at)) return;
    Working working;
    if (!module_there(at)) return;
    // (one question at most: a game of another version's goes first, as Update comes before Precompile)
    std::string version;
    {
        std::lock_guard lk(S.m);
        version = S.version;
    }
    std::string ask = lx::play_old_module(lx::built_with(at.base), version);
    if (ask.empty() && g_prepared_with.empty() && !lx::pipelines_kept(lx::shader_cache_folder(local_folder))) {
        std::lock_guard lk(S.m);
        if (lx::modules::renderer_for_package(S.renderer, g_has_vulkan, g_has_d3d12) == lx::modules::Renderer::d3d12) ask = lx::kPlayUnprepared;
    }
    if (!ask.empty()) {
        bool go;
        {
            std::lock_guard lk(S.m);
            go = S.play_asked.press(GetTickCount64(), 60000);
        }
        if (!go) return S.note(ask);
    }
    const auto& [romfs_folder, drive, base, module, model, memory_limit, expected_memory_limit] = at;
    keep_saves(drive);
    S.note("Loading " + narrow(module.wstring()) + "...");
    S.log("Play: this game was built by " + lx::built_with_text(base) + " (its file: " + file_facts(module) + "); ROMFS " +
          narrow(romfs_folder.wstring()) + "; " + free_space(drive) + " free on its drive, " + free_space(local_folder) +
          " in the app's own storage.");
    if (const uint64_t left = own_free_mb(); left && left < lx::kSavesRoomMb)
        S.note("Only " + lx::gb_text(left) + " is free in the console's own storage, where your saves are, and a crash can take 5 GB of it. Make room soon.");
    const Settings settings = renderer_settings(at);
    const lx::Profile& profile = *settings.profile;
    const lx::AppSettings& tuning = settings.tuning;
    const int limit_mb = settings.limit_mb;
    if (const std::string why = needs_restart(&module, &settings); !why.empty()) return restart_for(why, "Play");
    fs::create_directories(game_settings_folder(), ec);
    write_file(game_settings_folder() / "launcher.ini", lx::game_settings(profile, tuning.output_res, tuning.game_language, tuning.overlay, tuning.upscaler,
                                                                              tuning.frame_generation));
    lx::modules::set_env(L"HOS_OUTPUT_RES", widen(tuning.output_res).c_str());
    // (docked, whatever the game's menu saved: its Handheld profile, which its Minimum preset sets too, draws at 1536x864 and
    // leaves the row's size unread, so a console set to 1280x720 drew 44% more pixels from its next start on. The menu shows
    // the Profile row as set for the run)
    lx::modules::set_env(L"HOS_HANDHELD", L"0");
    lx::modules::set_env(L"HOS_SHADOW_RES", widen(std::to_string(tuning.shadow_res)).c_str());
    lx::modules::set_env(L"HOS_START_SLOT", tuning.skip_title ? L"0" : nullptr);
    const std::wstring skipped = widen(lx::skipped_threads(tuning));
    lx::modules::set_env(L"HOS_SKIP_THREAD_NAMES", skipped.empty() ? nullptr : skipped.c_str());
    configure_modules();
    pel_module* m = load_game(module);
    if (!m) return;
    auto set_platform = reinterpret_cast<int (*)(const LongshotUwpPlatform*)>(pel_symbol(m, "longshot_uwp_set_platform"));
    auto game_main = reinterpret_cast<int (*)(int, char**)>(pel_symbol(m, "longshot_uwp_main"));
    if (!set_platform || !game_main) {
        S.note("That module is not a game built for the Xbox (no longshot_uwp_main): build it again.");
        unload_game();
        return;
    }
    const fs::path log_dir = lx::log_folder(drive, local_folder, tuning.log_storage);
    fs::create_directories(log_dir, ec);
    const fs::path work = log_dir.empty() ? lx::work_folder(base) : log_dir / "work";
    const fs::path game_folder = romfs_folder.parent_path();
    lx::platform_set_log([](const std::string& s) {
        if (s == "status: closed" || s == "status: restart") lx::recorder::finish(2500);
        if (s == "status: closed") return g_last_run.ended();
        if (s == "status: restart") return lx::platform_restart();
        if (s == "status: crashed") return game_crashed();
        g_last_run.status(s);
        S.log(s);
    });
    lx::recorder::setup({drive.empty() ? fs::path() : drive / "Longshot" / "videos", local_folder / "videos",
                         [](const std::string& s) { S.log(s); }, lx::modules::load_library, lx::modules::proc_address});
    lx::PlatformPaths paths{narrow(local_folder.wstring()), narrow(game_folder.wstring()), narrow(work.wstring())};
    const LongshotUwpPlatform* table =
        lx::platform_init(g_window, paths, uint32_t(model), memory_limit, [](const std::string& s) {
            if (lx::start_failed(s)) g_start_failed = true;
            S.note(s);
        });
    if (!set_platform(table)) {
        S.note("The game module was built for another version of this app: build it again.");
        unload_game();
        return;
    }
    if (const lx::PageMarks marks = lx::find_page_marks(static_cast<uint8_t*>(pel_base(m)), pel_size(m)); marks.dirty) {
        const size_t given = pel_zero_on_demand(m, marks.dirty, marks.dirty_bytes) + pel_zero_on_demand(m, marks.gpu_pages, marks.gpu_bytes);
        S.log("The game's page marks: " + std::to_string(given >> 20) + " MB given back, and taken again as they are used.");
    } else {
        S.log("The game's page marks were not found: their 144 MB stay in memory.");
    }
    char line[200];
    snprintf(line, sizeof line, "The game module loads: %s at %p, %s of it code read as it runs. Starting...",
             mb(pel_size(m)).c_str(), pel_base(m), mb(pel_demand_size(m)).c_str());
    S.note(line);
    S.note("This page stays until the game's first picture. The first start prepares its shaders, which can take several minutes "
           "with only sound.");
    {
        std::string version;
        {
            std::lock_guard lk(S.m);
            version = S.version;
        }
        // (last, so that it is what the page shows)
        if (const std::string old = lx::old_module_note(lx::built_with(base), version); !old.empty()) S.note(old);
    }
    // (the command line a PC's launcher gives: the built image, the player's romfs, the user folder)
    auto* start = new GameStart{game_main, {"longshot"}};
    const fs::path image = module.parent_path() / "image.bin";
    if (fs::exists(image, ec)) start->args.push_back(narrow(image.wstring()));
    start->args.insert(start->args.end(), {"--romfs", narrow(romfs_folder.wstring()), "--user", narrow(local_folder.wstring())});
    g_start_failed = false;
    g_play_since = GetTickCount64();
    {
        std::string version;
        {
            std::lock_guard lk(S.m);
            version = S.version;
        }
        g_last_run.started(version, own_free_mb());
        g_last_minute.begin();
    }
    g_playing = true;
    // (the game's main thread: a PC's has 8 MB reserved by the build's link; more here, as reserving costs nothing)
    HANDLE t = CreateThread(nullptr, 64u << 20, game_thread, start, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!t) {
        g_playing = false;
        g_last_run.ended();
        S.note("The game's thread did not start.");
        delete start;
    } else {
        CloseHandle(t);
        std::thread(watch_code, m, uint64_t(limit_mb)).detach();
    }
    // (the module stays loaded: the game runs in it until the app ends)
}

// ---- the window ----

enum Tab { kTabPlay, kTabGraphics, kTabAdvanced, kTabNew, kTabs };
enum PlayRow { kConsole, kMode, kRenderer, kRomfs, kExefs, kBuildStorage, kLanguage, kOverlay, kOptimise, kBuild, kUpdate, kPlay, kWarmUp, kPlayRows };   // (kWarmUp: only where g_warm_row, so the last)
enum GfxRow { kRecommended, kOutRes, kUpscaler, kFrameGen, kShadowRes, kRtPool, kMaxRtDim, kMaxVolDim, kMaxVolDepth, kVramBudget, kTexBudget, kHardLimit, kSkipTitle, kGfxRows };
enum AdvRow { kWords, kSplitSparse, kReclaimZero, kOcclusionQueries, kGroundTiles, kSkipMovies, kVramLog, kLogStorage, kRecompile, kSharePipelines, kResetDefaults, kAdvRows };

// Whether the Warm up row is there: a game for the D3D12 renderer, and no pipelines kept on the console, which some cannot (draw() looks)
std::atomic<bool> g_warm_row{false};

int tab_row_count(int tab) {
    return tab == kTabPlay ? (g_warm_row ? kPlayRows : kWarmUp) : tab == kTabGraphics ? kGfxRows : tab == kTabAdvanced ? kAdvRows : int(lx::whats_new().size());
}

template <typename T>
void cycle_choice(T& cur, const std::vector<T>& choices, int dir) {
    int idx = 0;
    for (size_t i = 0; i < choices.size(); ++i)
        if (choices[i] == cur) { idx = int(i); break; }
    idx = (idx + int(choices.size()) + dir) % int(choices.size());
    cur = choices[size_t(idx)];
}

struct RowItem {
    std::string label;
    std::string value;
    bool is_toggle = false;
    bool toggle_on = false;
    bool is_primary = false;   // (Play button)
    bool is_action = false;
};

struct App : implements<App, IFrameworkViewSource, IFrameworkView> {
    IFrameworkView CreateView() { return *this; }
    void Initialize(CoreApplicationView const&) {}
    void Load(hstring const&) {}
    void Uninitialize() {}

    void SetWindow(CoreWindow const& w) {
        window_ = w;
        try {
            winrt::Windows::UI::ViewManagement::ApplicationView::GetForCurrentView().SetDesiredBoundsMode(
                winrt::Windows::UI::ViewManagement::ApplicationViewBoundsMode::UseCoreWindow);
        } catch (...) {}
        g_window = w;
        lx::platform_window(w);
        w.KeyDown([this](auto&&, KeyEventArgs const& e) {
            lx::platform_on_key(unsigned(e.VirtualKey()), true);
            if (!g_playing && keys_.takes(unsigned(e.VirtualKey()), e.KeyStatus().WasKeyDown, GetTickCount64())) key(e.VirtualKey());
            if (!e.KeyStatus().WasKeyDown &&
                lx::closes_lost_game(unsigned(e.VirtualKey()), g_playing, g_start_failed, lx::present::game_shown()))
                close_lost_game();
        });
        w.KeyUp([this](auto&&, KeyEventArgs const& e) {
            lx::platform_on_key(unsigned(e.VirtualKey()), false);
            keys_.released(unsigned(e.VirtualKey()));
        });
        w.CharacterReceived([](auto&&, CharacterReceivedEventArgs const& e) { lx::platform_on_char(e.KeyCode()); });
        w.SizeChanged([](auto&&, WindowSizeChangedEventArgs const& e) {
            const float scale = float(winrt::Windows::Graphics::Display::DisplayInformation::GetForCurrentView().RawPixelsPerViewPixel());
            lx::platform_on_resize(int(e.Size().Width * scale), int(e.Size().Height * scale));
        });
        w.Activated([](auto&&, WindowActivatedEventArgs const& e) {
            lx::platform_on_focus(e.WindowActivationState() != CoreWindowActivationState::Deactivated);
        });
        w.Closed([](auto&&, auto&&) { lx::platform_on_close(); });
        CoreApplication::Suspending([this](auto&&, auto&&) {
            lx::platform_on_suspend();
            g_last_run.suspended(true);
            g_last_work.suspended(true);
            if (g_playing) minute_sample();   // (a console that closes the game itself stands it still first: the gap shows)
            suspended_at_ = GetTickCount64();
            if (g_playing || working()) S.log("The console suspends the app.");
        });
        CoreApplication::Resuming([this](auto&&, auto&&) {
            lx::platform_on_resume();
            g_last_run.suspended(false);
            g_last_work.suspended(false);
            if (g_playing) g_last_minute.begin();   // (the time away is none of the game's)
            if (g_playing || working()) S.log("The console resumes the app.");
            // (a build or the optimiser stands still while the app is suspended: said, and not counted as its time)
            const uint64_t away = suspended_at_ ? GetTickCount64() - suspended_at_ : 0;
            suspended_at_ = 0;
            if (working() && away >= 60000) {
                {
                    std::lock_guard lk(S.m);
                    S.build.paused(away);
                    S.prepare.paused(away);
                }
                S.note("The console paused the work for " + std::to_string(away / 60000) + " min while you were out of the app. It goes on now: "
                       "keep YeetShot on the screen until it is done.");
            }
        });
        SystemNavigationManager::GetForCurrentView().BackRequested([](auto&&, BackRequestedEventArgs const& e) { e.Handled(true); });   // (B would leave the app)
    }

    static bool working() {
        std::lock_guard lk(S.m);
        return S.work == Work::build || S.work == Work::optimise || S.work == Work::prepare;
    }

    // (a USB drive plugged in, or awake, only after the app looked: it looks again every 10 s while it has found nothing)
    void look_for_drive(const std::string& romfs, const std::string& exefs) {
        const uint64_t now = GetTickCount64();
        if (!looked_at_) looked_at_ = now;
        if (now - looked_at_ < 10000 || g_playing) return;
        looked_at_ = now;
        {
            std::lock_guard lk(S.m);
            if (S.scanning || S.work != Work::none || !S.romfs_folders.empty() || !S.exefs_folders.empty()) return;
        }
        start_background([romfs, exefs] { scan_drives(romfs, exefs, true); });
    }

    // (the console dims its screen, and may turn itself off, when nobody presses anything for a while: not while the optimiser or
    // the build works, or in the game. Windows lets go of it while the app is not in front. The window's thread)
    void keep_awake() {
        bool wanted = g_playing;
        if (!wanted) {
            std::lock_guard lk(S.m);
            wanted = S.work != Work::none;
        }
        if (wanted == awake_) return;
        awake_ = wanted;   // (asked for once a change, whether it was given or not)
        try {
            if (!display_) display_ = winrt::Windows::System::Display::DisplayRequest();
            if (wanted) display_.RequestActive(), display_held_ = true;
            else if (display_held_) display_.RequestRelease(), display_held_ = false;
        } catch (...) {}
    }

    void Run() {
        window_.Activate();
        local_folder = winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path().c_str();
        try {   // (the footer's version, the package's own)
            const auto v = winrt::Windows::ApplicationModel::Package::Current().Id().Version();
            char text[32];
            snprintf(text, sizeof text, "v%u.%u.%u.%u", unsigned(v.Major), unsigned(v.Minor), unsigned(v.Build),
                     unsigned(v.Revision));
            version_ = text;
            std::lock_guard lk(S.m);
            S.version = text;
        } catch (...) {}
        try {   // (the console's version, four numbers in one)
            const uint64_t v = std::stoull(winrt::to_string(winrt::Windows::System::Profile::AnalyticsInfo::VersionInfo().DeviceFamilyVersion()));
            char text[48];
            snprintf(text, sizeof text, "%u.%u.%u.%u", unsigned(v >> 48), unsigned(v >> 32 & 0xffff), unsigned(v >> 16 & 0xffff), unsigned(v & 0xffff));
            std::lock_guard lk(S.m);
            S.system = text;
        } catch (...) {}
        g_last_run.place(local_folder / "last_run.txt");
        g_last_work.place(local_folder / "last_work.txt");
        g_last_minute.place(local_folder / "last_minute.txt");
        std::string wanted_romfs, wanted_exefs;
        load_settings(wanted_romfs, wanted_exefs);
        choose_words();
        // (the renderer's default is the package's: a release built for the Direct3D 12 back end alone must not start on
        // Vulkan + Dozen, whose DLLs it does not carry)
        detect_package_renderers();
        {
            std::lock_guard lk(S.m);
            const lx::modules::Renderer saved = S.renderer;
            S.renderer = lx::modules::renderer_for_package(saved, g_has_vulkan, g_has_d3d12);
            if (S.renderer != saved)
                S.notes.push_back("This package carries the " +
                                  std::string(S.renderer == lx::modules::Renderer::d3d12 ? "Direct3D 12 back end only"
                                                                                        : "Vulkan back end") +
                                  ": the Renderer row is " + lx::modules::renderer_display_name(S.renderer) + ".");
        }
        S.model = read_model();
        try { S.memory_limit = winrt::Windows::System::MemoryManager::AppMemoryUsageLimit(); } catch (...) {}
        try { S.expected_memory_limit = winrt::Windows::System::MemoryManager::ExpectedAppMemoryUsageLimit(); } catch (...) {}
        const std::string app_type = lx::app_type_note(S.memory_limit, S.expected_memory_limit);
        if (!app_type.empty()) S.note(app_type);
        save_settings();
        start_background([wanted_romfs, wanted_exefs] { scan_drives(wanted_romfs, wanted_exefs); });
        start_background(look_for_launcher);
        start_background(ask_about_recording);
        init_graphics();
        while (true) {
            window_.Dispatcher().ProcessEvents(CoreProcessEventsOption::ProcessAllIfPresent);
            g_window_round = GetTickCount64();
            keep_awake();
            look_for_drive(wanted_romfs, wanted_exefs);
            // (the graphics driver stopped, issues 19 and 21: the message was on the page, under a picture that never moves again)
            if (lx::page_takes_over(g_playing, g_start_failed, lx::present::game_shown())) {
                S.log("The game's picture is taken away: no more will come.");
                lx::present::set_game(nullptr);
                lx::platform_on_picture_lost();   // (it played on behind the page, heard and steered: issue 31)
                S.note("The picture stopped: the console's graphics driver gave up. Press the Menu button to restart YeetShot. If it only closes, start it again yourself.");
                start_background([] {
                    Sleep(1500);   // (the game's log writes what the driver said)
                    std::string version;
                    {
                        std::lock_guard lk(S.m);
                        version = S.version;
                    }
                    crash_shown(version, "the picture stopped", true);
                    g_last_run.ended();   // (said and saved: not once more at the next start)
                });
            }
            draw();
        }
    }

private:
    // (as the menu's Quit: the game writes a save it is in first. A thread that hangs in the stopped driver may keep it from that)
    void close_lost_game() {
        if (closing_) return;
        closing_ = true;
        S.note("Restarting...");
        lx::platform_on_close(true);
        std::thread([] {
            Sleep(30000);
            TerminateProcess(GetCurrentProcess(), 0);
        }).detach();
    }
    bool closing_ = false;

    void key(VirtualKey k) {
        const bool up = k == VirtualKey::Up || k == VirtualKey::GamepadDPadUp || k == VirtualKey::GamepadLeftThumbstickUp;
        const bool down = k == VirtualKey::Down || k == VirtualKey::GamepadDPadDown || k == VirtualKey::GamepadLeftThumbstickDown;
        const bool left = k == VirtualKey::Left || k == VirtualKey::GamepadDPadLeft || k == VirtualKey::GamepadLeftThumbstickLeft;
        const bool right = k == VirtualKey::Right || k == VirtualKey::GamepadDPadRight || k == VirtualKey::GamepadLeftThumbstickRight;
        const bool lb = k == VirtualKey::GamepadLeftShoulder || k == VirtualKey::Q;
        const bool rb = k == VirtualKey::GamepadRightShoulder || k == VirtualKey::E || k == VirtualKey::Tab;
        const bool a = k == VirtualKey::Enter || k == VirtualKey::GamepadA;
        const bool y = k == VirtualKey::GamepadY || k == VirtualKey::R;
        {   // (how to install a launcher: over the whole page, until it is closed)
            std::lock_guard lk(S.m);
            if (S.crash.shown) {
                if (a || k == VirtualKey::GamepadB || k == VirtualKey::Escape) S.crash.shown = false;
                return;
            }
            if (S.install_page) {
                if (a || k == VirtualKey::GamepadB || k == VirtualKey::Escape) S.install_page = false;
                return;
            }
        }
        if (lb || rb) {
            tab_rows_[tab_] = row_;
            tab_ = (tab_ + kTabs + (rb ? 1 : -1)) % kTabs;
            row_ = (std::min)(tab_rows_[tab_], tab_row_count(tab_) - 1);
            return;
        }
        const int n = tab_row_count(tab_);
        if (up) row_ = (row_ + n - 1) % n;
        if (down) row_ = (row_ + 1) % n;
        if (left || right) change(right ? 1 : -1);
        if (a) activate();
        if (y && (tab_ == kTabGraphics || tab_ == kTabAdvanced)) reset_defaults();
    }

    void reset_defaults() {
        {
            std::lock_guard lk(S.m);
            lx::reset_tuning_defaults(S.tuning);
        }
        set_again();
        S.note("Settings reset to the <5 GB Series S defaults, and the game's graphics settings to the mode's at its next start.");
    }

    void recommend() {
        std::string size;
        {
            std::lock_guard lk(S.m);
            lx::recommend(S.tuning);
            size = lx::scene_size(active_profile(S.mode, S.model, S.memory_limit), S.tuning.output_res);
        }
        set_again();
        S.note("Recommended settings are on from the game's next start: the 3D at " + size + ", the picture at 1280x720.");
    }

    void set_again() {
        save_settings();
        // (the mode's settings over the game's own again at its next start; what the mode does not set, as the controls, stays)
        const fs::path game = game_settings_folder() / "settings.toml";
        const std::string text = read_file(game), less = lx::forget_game_settings(text);
        if (less.size() < text.size()) write_file(game, less);
    }

    void change(int dir) {
        if (tab_ == kTabNew) return;
        if (tab_ == kTabPlay) {
            if (row_ == kMode) {
                {
                    std::lock_guard lk(S.m);
                    S.mode = lx::Mode((int(S.mode) + 3 + dir) % 3);
                }
                save_settings();
            } else if (row_ == kRenderer) {
                {
                    std::lock_guard lk(S.m);
                    S.renderer = lx::modules::renderer_toggle(S.renderer, g_has_vulkan, g_has_d3d12);
                }
                save_settings();
            } else if (row_ == kRomfs || row_ == kExefs) {
                {
                    std::lock_guard lk(S.m);
                    if (row_ == kRomfs) {
                        if (S.romfs_folders.empty()) return;
                        S.romfs = (S.romfs + int(S.romfs_folders.size()) + dir) % int(S.romfs_folders.size());
                    } else {
                        if (S.exefs_folders.empty()) return;
                        S.exefs = (S.exefs + int(S.exefs_folders.size()) + dir) % int(S.exefs_folders.size());
                    }
                }
                save_settings();
            } else if (row_ == kBuildStorage) {
                {
                    std::lock_guard lk(S.m);
                    S.tuning.build_storage = S.tuning.build_storage == "internal" ? "external" : "internal";
                }
                save_settings();
            } else if (row_ == kLanguage || row_ == kOverlay) {
                {
                    std::lock_guard lk(S.m);
                    if (row_ == kLanguage) {
                        const auto& all = lx::game_languages();
                        int at = 0;
                        while (at < int(all.size()) && S.tuning.game_language != all[at].code) ++at;
                        S.tuning.game_language = all[(at + int(all.size()) + dir) % int(all.size())].code;
                    } else {
                        cycle_choice<std::string>(S.tuning.overlay, {"", "off", "fps", "full"}, dir);
                    }
                }
                save_settings();
            }
            return;
        }
        {
            std::lock_guard lk(S.m);
            if (tab_ == kTabGraphics) {
                switch (row_) {
                case kOutRes: cycle_choice<std::string>(S.tuning.output_res, {"1280x720", "1536x864", "1920x1080", "2048x1152"}, dir); break;
                case kUpscaler: cycle_choice<std::string>(S.tuning.upscaler, {"", "fsr1", "fsr31"}, dir); break;
                case kFrameGen: cycle_choice<std::string>(S.tuning.frame_generation, {"", "off", "on"}, dir); break;
                case kShadowRes: cycle_choice<int>(S.tuning.shadow_res, {512, 1024, 1536, 2048}, dir); break;
                case kRtPool: cycle_choice<int>(S.tuning.rt_pool_mb, {0, 305, 512, 768, 1024}, dir); break;
                case kMaxRtDim: cycle_choice<int>(S.tuning.max_rt_dim, {1024, 1280, 1600, 2048}, dir); break;
                case kMaxVolDim: cycle_choice<int>(S.tuning.max_vol_dim, {128, 256, 512}, dir); break;
                case kMaxVolDepth: cycle_choice<int>(S.tuning.max_vol_depth, {0, 48, 64, 96}, dir); break;
                case kVramBudget: cycle_choice<int>(S.tuning.vram_budget_mb, {0, 256, 384, 512, 768, 1024}, dir); break;
                case kTexBudget: cycle_choice<int>(S.tuning.tex_budget_mb, {64, 128, 256, 320, 512}, dir); break;
                case kHardLimit: cycle_choice<int>(S.tuning.hard_limit_mb, {4600, 4800, 5000, 5024, 5120}, dir); break;
                case kSkipTitle: S.tuning.skip_title = !S.tuning.skip_title; break;
                default: return;
                }
            } else if (tab_ == kTabAdvanced) {
                switch (row_) {
                case kWords: cycle_choice<std::string>(S.tuning.launcher_language, {"", "en", "de", "es", "fr", "it", "pl", "pt"}, dir); break;
                case kSplitSparse: S.tuning.split_sparse = !S.tuning.split_sparse; break;
                case kReclaimZero: S.tuning.reclaim_zero = !S.tuning.reclaim_zero; break;
                case kOcclusionQueries: S.tuning.occlusion_queries = !S.tuning.occlusion_queries; break;
                case kGroundTiles: S.tuning.ground_tiles = !S.tuning.ground_tiles; break;
                case kSkipMovies: S.tuning.skip_movies = !S.tuning.skip_movies; break;
                case kVramLog: S.tuning.vram_log = !S.tuning.vram_log; break;
                case kLogStorage: S.tuning.log_storage = S.tuning.log_storage == "internal" ? "external" : "internal"; break;
                default: return;
                }
            }
        }
        if (tab_ == kTabAdvanced && row_ == kWords) choose_words();
        save_settings();
    }

    void activate() {
        // (Precompile runs: a second A stops it on any row that starts it, and Play says what to do)
        if ((tab_ == kTabPlay && (row_ == kBuild || row_ == kUpdate || row_ == kWarmUp || row_ == kPlay)) || (tab_ == kTabAdvanced && row_ == kRecompile)) {
            bool preparing;
            {
                std::lock_guard lk(S.m);
                preparing = S.work == Work::prepare;
            }
            if (preparing && tab_ == kTabPlay && row_ == kPlay) return S.note("The shaders and pipelines are still being made. To play now, press A twice on Update: what is made is kept.");
            if (preparing) return stop_prepare();
        }
        if (tab_ == kTabPlay) {
            if (row_ == kMode || row_ == kRenderer || row_ == kBuildStorage || row_ == kLanguage || row_ == kOverlay) change(1);
            if (row_ == kRomfs || row_ == kExefs) {
                std::string wanted_romfs, wanted_exefs;
                {
                    std::lock_guard lk(S.m);
                    if (S.romfs >= 0 && S.romfs < int(S.romfs_folders.size()))
                        wanted_romfs = narrow(S.romfs_folders[S.romfs].folder.wstring());
                    if (S.exefs >= 0 && S.exefs < int(S.exefs_folders.size()))
                        wanted_exefs = narrow(S.exefs_folders[S.exefs].folder.wstring());
                }
                start_background([wanted_romfs, wanted_exefs] { scan_drives(wanted_romfs, wanted_exefs); });
            }
            if (row_ == kOptimise) start_background(run_romfs_optimise);
            if (row_ == kBuild) {
                bool building;
                {
                    std::lock_guard lk(S.m);
                    building = S.work == Work::build;
                }
                if (building) stop_build();
                else start_background(build_game);
            }
            if (row_ == kUpdate) start_background(run_update);
            if (row_ == kWarmUp) start_background([] { prepare(true); });
            if (row_ == kPlay) start_background(play);
            return;
        }
        if (tab_ == kTabGraphics && row_ == kRecommended) return recommend();
        if (tab_ == kTabAdvanced && row_ == kRecompile) return start_background(recompile_pipelines);
        if (tab_ == kTabAdvanced && row_ == kSharePipelines) return start_background([] { share_pipelines(true); });
        if (tab_ == kTabAdvanced && row_ == kResetDefaults) {
            reset_defaults();
            return;
        }
        change(1);
    }

    std::vector<RowItem> rows() {
        std::lock_guard lk(S.m);
        if (tab_ == kTabPlay) {
            const lx::Profile& p = active_profile(S.mode, S.model, S.memory_limit);
            std::string console = lx::model_name(S.model);
            if (S.memory_limit) console += "  |  " + mb(S.memory_limit);
            std::string mode = S.mode == lx::Mode::automatic ? std::string("Auto (") + p.name + ")" : p.name;
            auto folder_text = [&](const std::vector<lx::DataFolder>& folders, int selected) {
                if (S.scanning) return std::string("Scanning USB storage...");
                if (selected < 0 || selected >= int(folders.size())) return std::string("Not selected  -  A to rescan");
                std::string value = narrow(folders[selected].folder.wstring());
                if (!folders[selected].missing.empty()) value += ", incomplete";
                if (folders.size() > 1) value += "  |  " + std::to_string(selected + 1) + "/" + std::to_string(folders.size());
                return value;
            };
            const std::string left = S.build.left(GetTickCount64());
            const bool no_storage = S.tuning.build_storage != "internal" && S.romfs < 0;   // (the game is on the ROMFS's drive)
            std::string update = lx::update_row(S.version, S.newest, S.asked, S.game, S.built);
            if (S.asking) update = "Looking for a new launcher...";
            else if (S.work == Work::build) update = "Wait for the build to finish";
            else if (no_storage && lx::update_step(S.version, S.newest, S.game) != lx::UpdateStep::install)
                update = S.scanning ? "Scanning USB storage..." : "Select the ROMFS folder first";
            std::string precompile;
            if (S.work == Work::prepare) update = precompile = S.stopping ? "Stopping..." : S.prepare.fraction < 0 ? "Starting..." : S.prepare.step == LONGSHOT_PREPARE_SHADERS ? "Making shaders..." : "Making pipelines...";
            std::vector<RowItem> all = {
                {"Console", console},
                {"Mode", "<  " + mode + "  >"},
                {"Renderer", "<  " + std::string(lx::modules::renderer_display_name(S.renderer)) + "  >"},
                {"ROMFS folder", folder_text(S.romfs_folders, S.romfs)},
                {"ExeFS folder", folder_text(S.exefs_folders, S.exefs)},
                {"Build storage", std::string("<  ") + (S.tuning.build_storage == "internal" ? "Internal" : "External (USB)") + "  >"},
                {"Game language", std::string("<  ") + lx::language_name(S.tuning.game_language) + "  >"},
                {"Overlay", std::string("<  ") + lx::overlay_name(S.tuning.overlay) + "  >"},
                {"Optimise ROMFS", S.work == Work::optimise ? "Optimising textures, UI & models..." : "5 mip drops, UI, 1-LOD models", false, false, false, true},
                {"Build", S.stopping ? std::string("Stopping...") : S.work == Work::build ? "Building: " + (left.empty() ? std::string("starting...") : left) : "Compile on this console", false, false, false, true},
                {"Update", update, false, false, false, true},
                {"Play", g_playing && g_start_failed ? "Press the Menu button to restart" : g_playing ? "Game running" : S.work == Work::play ? "Loading the game..." : "Launch YeetShot", false, false, true, true},
                {"Warm up", precompile.empty() ? "Make the pipelines, then press Play" : precompile, false, false, false, true},
            };
            if (!g_warm_row) all.pop_back();
            return all;
        }
        const auto& t = S.tuning;
        if (tab_ == kTabGraphics) {
            return {
                {"Recommended", "Press A for the best settings", false, false, false, true},
                {"Output res", "<  " + t.output_res + "  >"},
                {"Upscaler", std::string("<  ") + lx::upscaler_name(t.upscaler) + "  >"},
                {"Frame generation", std::string("<  ") + lx::frame_generation_name(t.frame_generation) + "  >"},
                {"Shadow res", "<  " + std::to_string(t.shadow_res) + " px  >"},
                {"RT pool", t.rt_pool_mb > 0 ? "<  " + std::to_string(t.rt_pool_mb) + " MB  >" : "<  Auto  >"},
                {"Max RT size", "<  " + std::to_string(t.max_rt_dim) + " px  >"},
                {"3D vol size", "<  " + std::to_string(t.max_vol_dim) + " px  >"},
                {"3D fog depth", "<  " + std::to_string(t.max_vol_depth) + " slices  >"},
                {"VRAM budget", t.vram_budget_mb > 0 ? "<  " + std::to_string(t.vram_budget_mb) + " MB  >" : "<  Auto  >"},
                {"Tex budget", "<  " + std::to_string(t.tex_budget_mb) + " MB  >"},
                {"5 GB limit", "<  " + std::to_string(t.hard_limit_mb) + " MB  >"},
                {"Skip title", t.skip_title ? "ON" : "OFF", true, t.skip_title},
            };
        }
        if (tab_ == kTabNew) {
            std::vector<RowItem> all;
            for (const lx::Version& v : lx::whats_new()) all.push_back({v.number, lx::news_in_language(g_words, v.headline)});
            return all;
        }
        return {
            {"Launcher language", std::string("<  ") + lx::launcher_language_name(t.launcher_language) + "  >"},
            {"Split sparse", t.split_sparse ? "ON" : "OFF", true, t.split_sparse},
            {"Zero reclaim", t.reclaim_zero ? "ON" : "OFF", true, t.reclaim_zero},
            {"Occlusion culling", t.occlusion_queries ? "ON" : "OFF", true, t.occlusion_queries},
            {"Ground tiles", t.ground_tiles ? "ON" : "OFF", true, t.ground_tiles},
            {"Rumble", t.skip_movies ? "OFF" : "ON", true, !t.skip_movies},
            {"VRAM log", t.vram_log ? "ON" : "OFF", true, t.vram_log},
            {"Log storage", std::string("<  ") + (t.log_storage == "internal" ? "Internal" : "External (USB)") + "  >"},
            {"Recompile pipelines", S.work == Work::prepare ? "Making pipelines..." : "Make them all again", false, false, false, true},
            {"Share pipelines", "Make the file to send", false, false, false, true},
            {"Reset defaults", "Restore <5 GB Series S profile", false, false, false, true},
        };
    }

    // (the GUIDE panel's text for the focused row: its own figures, where the row itself is too narrow for them)
    std::pair<std::string, std::string> detail(int row) {
        std::lock_guard lk(S.m);
        if (tab_ == kTabPlay) {
            const lx::Profile& p = active_profile(S.mode, S.model, S.memory_limit);
            const std::string console =
                lx::model_name(S.model) + (S.memory_limit ? "  -  " + mb(S.memory_limit) + " for this app" : std::string());
            auto folder = [&](const std::vector<lx::DataFolder>& folders, int selected) {
                if (S.scanning) return std::string("Scanning USB storage...");
                if (selected < 0 || selected >= int(folders.size()))
                    return std::string("Not selected. Plug in the USB drive and press A to rescan.");
                std::string text = narrow(folders[selected].folder.wstring());
                if (!folders[selected].missing.empty())
                    text += "  It is not a complete ROMFS (no " + folders[selected].missing + "): choose another, or copy it again.";
                if (folders.size() > 1)
                    text += "  (" + std::to_string(selected + 1) + " of " + std::to_string(folders.size()) + ")";
                return text;
            };
            switch (row) {
            case kConsole:
                if (const std::string note = lx::app_type_note(S.memory_limit, S.expected_memory_limit); !note.empty()) return {"Console profile", note};
                return {"Console profile", console + ". Auto applies the safer of the two graphics profiles."};
            case kMode:
                return {"Graphics profile", std::string(p.name) + ": " + p.summary + "."};
            case kRenderer:
                return {"Renderer", std::string(lx::modules::renderer_display_name(S.renderer)) +
                                        " is the game module's graphics back end; D3D12 uses the verified <5 GB Series S profile. " +
                                        (g_has_vulkan && g_has_d3d12 ? "This package carries both."
                                         : g_has_d3d12           ? "This package carries the Direct3D 12 back end."
                                                                 : "This package carries Vulkan + Dozen.")};
            case kRomfs:
                return {"ROMFS folder", folder(S.romfs_folders, S.romfs) + "  Left/Right switch; A rescans."};
            case kExefs:
                return {"ExeFS folder", folder(S.exefs_folders, S.exefs) + "  Needs a main file; may be on another drive."};
            case kBuildStorage:
                return {"Build storage", "Where Build writes the game folder, work folder and build cache: Internal = the app's local storage on the console's internal drive, External = the ROMFS drive (USB). Play loads the module from the chosen storage."};
            case kLanguage:
                return {"Game language", "The language of the game's text, from the next Play on. \"As set in the game\" leaves the game's own "
                                         "Game language setting (its menu, Gameplay tab) as it is. The voices have a setting of their own there."};
            case kOverlay:
                return {"Performance overlay", "In a corner of the game: the frame rate, and with \"FPS, CPU, GPU, RAM, VRAM\" how busy the "
                                               "console is and the memory in use, once a second. It takes next to none of the shared "
                                               "memory. \"As set in the game\" leaves the game's FPS counter setting (Debug tab) as it is."};
            case kOptimise:
                return {"Optimise ROMFS", "Runs the console optimiser: 5 texture mip drops, single-mip UI downscale, "
                                          "1-LOD BFRES model reduction, and HeapDef trim (Actor 300 MB, "
                                          "ActorInstanceHeap 220 MB). RBake lightmaps "
                                          "stay full size because the current game stops loading saves when they are "
                                          "downscaled. Saved to Longshot\\game\\romfs-optimised."};
            case kBuild:
                return {"Build on console", "Compiles the game from the selected folders into Longshot\\game: 20 minutes to 2 hours the first time. Keep "
                                            "YeetShot on the screen: the console pauses the build when you leave the app, and may close it. While it builds, A twice stops it; what "
                                            "is compiled is kept. Then it makes the shaders and pipelines, which can take hours the first time; A twice stops that too."};
            case kUpdate:
                return {"Update", "Looks for a newer launcher on GitHub and shows how to install it. When you have the newest, it updates the game: "
                                  "a finished game is built again from the files compiled before, only what changed is compiled. The game "
                                  "you have stays until the new one is done. Then it makes the shaders and pipelines that are missing. Press it after you have "
                                  "played too: it learns from what you saw."};
            case kWarmUp:
                return {"Warm up the pipelines", "Your console has no pipelines saved. This makes them before you play, so that there are fewer stops and missing things in the "
                                                 "game. If your console cannot save them, press Play right after, without closing YeetShot. A twice stops it."};
            case kPlay:
                return {"Start the game", "Loads YeetShot's game module from Longshot\\game and launches with D3D12 <5 GB "
                                          "budgets plus your Graphics & Advanced tab settings."};
            }
        } else if (tab_ == kTabGraphics) {
            switch (row) {
            case kRecommended:
                return {"Recommended settings", "Sets everything that costs speed or memory to what runs best on this console: the 3D at " +
                                                    lx::scene_size(active_profile(S.mode, S.model, S.memory_limit), "1280x720") +
                                                    ", drawn up to 1280x720 by AMD FSR 1, and no frame generation. "
                                                    "YeetShot starts with these. Your saves, folders, language, overlay and controls stay. It counts from the game's next start."};
            case kOutRes:
                return {"Output resolution", "Sets HOS_OUTPUT_RES. 1280x720 is recommended for Xbox Series S (best FPS and "
                                             "lowest shared RAM + VRAM). Higher sizes use substantially more memory. The game always starts "
                                             "docked, at this size: its menu's Handheld profile would draw at 1536x864."};
            case kUpscaler:
                return {"Upscaler", "What draws the 3D up to the output size, on the D3D12 renderer. AMD FSR 1 is the lightest and looks at one "
                                    "frame. AMD FSR 3.1 also uses the frames before: finer detail and calmer edges, about 40 MB more memory and "
                                    "more GPU time, and moving characters can leave a faint trail. The game's Graphics menu has the row too."};
            case kFrameGen:
                return {"Frame generation", "On: AMD FSR 3.1 makes a frame between each two of the game's, on the D3D12 renderer, so motion looks "
                                            "smoother. The game itself runs no faster, and buttons answer a little later. About 65 MB more memory, and "
                                            "AMD FSR 3.1 is the upscaler with it. It rests while the game keeps up with the screen by itself."};
            case kShadowRes:
                return {"Shadow resolution", "Sets HOS_SHADOW_RES. 1024 px, the default, gives crisper shadows. 512 px takes "
                                             "less memory (about 9 MB) and GPU time."};
            case kRtPool:
                return {"RT pool", "Sets HOS_RT_POOL_MB (the game's render-target GPU pool). Auto leaves it to the host, "
                                   "which scales it with the output: 512 MB at 2560x1440 and more at 4K. 305 MB (the game's "
                                   "shipped size) crashes Castle Town's guard-house conversation/camera at 2560x1440; an "
                                   "explicit 512 MB would be too small on a 4K display."};
            case kMaxRtDim:
                return {"Max render target size", "Clamps square shadow maps (e.g. 4096x4096, 1920x1920) without touching "
                                                  "non-square color/depth targets. 1024 px, the default, gives the best <5 GB "
                                                  "margin. The sun's own maps keep up to 2048 px."};
            case kMaxVolDim:
                return {"3D volume RT size", "Clamps 512x512x64 3D volume targets (RX_D3D12_MAX_VOL_DIM). 128 px saves 60 MB "
                                             "with identical lighting; 256 px saves 48 MB; 512 px disables clamping."};
            case kMaxVolDepth:
                return {"3D fog froxel depth", "Optional slice cap (RX_D3D12_MAX_VOL_DEPTH). Keep 0 (off) — clamping "
                                               "64-slice compute volumes causes GPU device-removed hangs (0x887a0005)."};
            case kVramBudget:
                return {"VRAM eviction budget", "Soft cap for RX_D3D12_VRAM_BUDGET_MB. Auto (0) uses the DXGI budget and "
                                                "lets the 5 GB limit row trim only when the process nears 5 GB. "
                                                "A low cap below actual VRAM use evicts the whole texture set every frame."};
            case kTexBudget:
                return {"Texture cache budget", "Cap for RX_D3D12_TEXTURE_BUDGET_MB. 512 MB, the default, keeps Market's active textures "
                                                "resident (24 MB caused 2M+ evictions and 2-9 fps); the 5 GB hard limit "
                                                "trims this cache only when memory gets tight."};
            case kHardLimit:
                return {"5 GB shared limit", "Sets RX_D3D12_HARD_LIMIT_MB: the renderer trims its texture cache and idle "
                                             "render targets at limit-400, limit-150 and the limit itself (5,024 MB is "
                                             "the Xbox dev mode's shared RAM+VRAM ceiling)."};
            case kSkipTitle:
                return {"Skip title screen", "When ON, passes HOS_START_SLOT=0 to boot directly into your first save slot "
                                             "past the title screen."};
            }
        } else if (tab_ == kTabNew) {
            const auto& all = lx::whats_new();
            if (row >= 0 && row < int(all.size())) return {std::string(all[row].number) + "  -  " + lx::news_in_language(g_words, all[row].date), lx::brought_text(all[row], g_words)};
        } else {
            switch (row) {
            case kWords:
                return {"Launcher language", "The language of this launcher. \"As the console\" follows the console's own. Messages a report needs and the log "
                                             "files stay English. The game's texts have their own row, Game language, on the Play tab."};
            case kSplitSparse:
                return {"Split sparse NVN pools", "When ON (RX_D3D12_SPLIT_SPARSE_POOLS=1), opens only committed 64 KB runs "
                                                  "of sparse pools so untouched holes stay uncommitted (~186 MB saved)."};
            case kReclaimZero:
                return {"Zero-pool reclamation", "When ON (RX_D3D12_RECLAIM_ZERO=1), decommits all-zero large non-opened "
                                                 "GPU-only pools on scene loads (~320 MB saved per load)."};
            case kOcclusionQueries:
                return {"Occlusion culling (test)", "OFF unless you turn it ON (RX_D3D12_OCC_QUERIES=1): the game then leaves out what the GPU "
                                                    "says is hidden, which may be faster. Turn it OFF again if objects vanish."};
            case kGroundTiles:
                return {"Ground tiles (test)", "OFF unless you turn it ON (RX_D3D12_DRAWN_WRITE_BACK=1): the ground's drawn tiles also go into the "
                                               "game's memory. Try it if the ground looks garbled after you ride far and come back."};
            case kSkipMovies:
                return {"Rumble", "OFF does not start the game's vibration thread (HOS_SKIP_THREAD_NAMES), which saves a "
                                  "little memory and CPU time. The controller does not rumble then."};
            case kVramLog:
                return {"VRAM census log", "When ON (RX_D3D12_VRAM_LOG=1), writes detailed render-target, pool, and heap "
                                           "breakdowns to the log for debugging."};
            case kLogStorage:
                return {"Log storage", "Where launcher.log, longshot_log.txt, build.log and crash reports are saved: "
                                       "External (USB) = Longshot\\ on the ROMFS drive, Internal = Longshot\\ in the "
                                       "app's local storage on the console's internal drive."};
            case kRecompile:
                return {"Recompile pipelines", "Throws away the pipelines kept on the console and makes them all again, which can take hours. For a picture that stays wrong after an "
                                               "update. Update makes only what is missing. The shaders, your saves and your settings stay."};
            case kSharePipelines:
                return {"Share pipelines", std::string("Writes the pipelines your game asked for on this console into Longshot\\") + lx::kShareFile +
                                               " on your drive. Attach that file to a comment at " + lx::kSharePage + ". The next nightly's Precompile then makes them "
                                               "for every player before they play. It holds numbers only: nothing of the game, your saves or you."};
            case kResetDefaults:
                return {"Reset tuning defaults", "Restores every Graphics and Advanced option to the verified <5 GB Xbox "
                                                 "Series S profile without changing your folders, Mode, or Renderer."};
            }
        }
        return {"Ready", "Use LB / RB to switch tabs, D-PAD to move, L / R to change, and A to select."};
    }

    std::string console_badge() {
        std::lock_guard lk(S.m);
        std::string name = lx::model_name(S.model);
        return name == "unknown console" ? std::string("XBOX") : lx::upper_words(name);
    }

    void init_graphics() {
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        D3D11CreateDevice(nullptr, graphics_retry_.software() ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &fl, 1, D3D11_SDK_VERSION,
                          d3d_.put(), nullptr, nullptr);
        if (!d3d_) return;
        auto dxgi_dev = d3d_.as<IDXGIDevice>();
        com_ptr<IDXGIAdapter> ad;
        dxgi_dev->GetAdapter(ad.put());
        com_ptr<IDXGIFactory2> fac;
        ad->GetParent(__uuidof(IDXGIFactory2), fac.put_void());
        auto b = window_.Bounds();
        float scale = float(winrt::Windows::Graphics::Display::DisplayInformation::GetForCurrentView().RawPixelsPerViewPixel());
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = UINT(b.Width * scale);
        sd.Height = UINT(b.Height * scale);
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sd.Scaling = DXGI_SCALING_STRETCH;
        sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        // (for composition, not the CoreWindow: the game's picture goes on top of it in the same tree, present.h)
        lx::present::init(window_);
        fac->CreateSwapChainForComposition(d3d_.get(), &sd, nullptr, swap_.put());
        if (!swap_) return;
        lx::present::set_launcher(swap_.get());
        D2D1_FACTORY_OPTIONS fo{};
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo, d2f_.put_void());
        com_ptr<ID2D1Device> d2dev;
        if (!d2f_ || FAILED(d2f_->CreateDevice(dxgi_dev.get(), d2dev.put())) ||
            FAILED(d2dev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, ctx_.put())))
            return;
        com_ptr<IDXGISurface> surf;
        swap_->GetBuffer(0, __uuidof(IDXGISurface), surf.put_void());
        D2D1_BITMAP_PROPERTIES1 bp{{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE}, 96, 96,
                                   D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW};
        ctx_->CreateBitmapFromDxgiSurface(surf.get(), &bp, target_.put());
        ctx_->SetTarget(target_.get());
        load_logo();
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dw_.put_void()));
        // (the type scale: one title, one section label, a value and a label for each row, body/notes, and the hints)
        auto format = [&](DWRITE_FONT_WEIGHT weight, float size, com_ptr<IDWriteTextFormat>& out) {
            dw_->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size,
                                  L"en-us", out.put());
        };
        format(DWRITE_FONT_WEIGHT_BOLD, 44.0f, title_);
        format(DWRITE_FONT_WEIGHT_NORMAL, 15.0f, subtitle_);
        format(DWRITE_FONT_WEIGHT_SEMI_BOLD, 15.0f, section_);
        format(DWRITE_FONT_WEIGHT_SEMI_BOLD, 22.0f, text_);
        format(DWRITE_FONT_WEIGHT_SEMI_BOLD, 22.0f, value_);
        format(DWRITE_FONT_WEIGHT_NORMAL, 17.0f, label_);
        format(DWRITE_FONT_WEIGHT_NORMAL, 17.0f, small_);
        format(DWRITE_FONT_WEIGHT_NORMAL, 15.0f, hint_);
        if (value_) {   // (a row's value sits on the right of the row, its label on the left, both centred in the row)
            value_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
            value_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        if (label_) label_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        if (section_) section_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        if (hint_) {
            hint_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            hint_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        ctx_->CreateSolidColorBrush(kForeground, fg_.put());
        ctx_->CreateSolidColorBrush(kValue, value_brush_.put());
        ctx_->CreateSolidColorBrush(kDim, dim_.put());
        ctx_->CreateSolidColorBrush(kQuiet, quiet_.put());
        ctx_->CreateSolidColorBrush(kAccent, accent_.put());
        ctx_->CreateSolidColorBrush(kPanel, panel_.put());
        ctx_->CreateSolidColorBrush(kTile, tile_.put());
        ctx_->CreateSolidColorBrush(kTileFocused, selected_.put());
        ctx_->CreateSolidColorBrush(kEdge, edge_.put());
        ctx_->CreateSolidColorBrush(kEdgeFocused, edge_focused_.put());
        ctx_->CreateSolidColorBrush(D2D1::ColorF(0.118f, 0.250f, 0.140f, 1.0f), play_fill_.put());
        ctx_->CreateSolidColorBrush(D2D1::ColorF(0.160f, 0.340f, 0.180f, 1.0f), play_focused_.put());
        {
            const D2D1_GRADIENT_STOP stops[2] = {
                {0.0f, D2D1::ColorF(0.043f, 0.078f, 0.060f, 1.0f)},
                {1.0f, D2D1::ColorF(0.020f, 0.035f, 0.030f, 1.0f)},
            };
            com_ptr<ID2D1GradientStopCollection> coll;
            if (SUCCEEDED(ctx_->CreateGradientStopCollection(stops, 2, coll.put()))) {
                ctx_->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, float(sd.Height))),
                    coll.get(), bg_grad_.put());
            }
        }
        width_ = float(sd.Width);
        height_ = float(sd.Height);
    }

    /// All that draws the page let go of
    void graphics_gone() {
        for (auto* brush : {&fg_, &value_brush_, &dim_, &quiet_, &accent_, &panel_, &tile_, &selected_, &edge_, &edge_focused_, &play_fill_, &play_focused_})
            *brush = nullptr;
        for (auto* format : {&title_, &subtitle_, &section_, &text_, &value_, &label_, &small_, &hint_}) *format = nullptr;
        if (ctx_) ctx_->SetTarget(nullptr);
        bg_grad_ = nullptr, logo_ = nullptr, target_ = nullptr, ctx_ = nullptr, swap_ = nullptr, d2f_ = nullptr, dw_ = nullptr;
        if (d3d_) {   // (Direct3D 11 takes things away at the next flush, not as they are let go of)
            com_ptr<ID3D11DeviceContext> now;
            d3d_->GetImmediateContext(now.put());
            if (now) now->ClearState(), now->Flush();
        }
        d3d_ = nullptr;
    }
    /// Under the game's picture nothing of the page shows: its device, picture and fonts are the game's memory then (page_cover.h)
    void page_covered() {
        const bool failed = g_playing && g_start_failed;
        switch (cover_.step(GetTickCount64(), lx::present::game_shown(), !g_playing || failed)) {
        case lx::PageCover::Do::let_go: {
            const uint64_t before = console_memory() >> 20;
            lx::present::set_launcher(nullptr);
            graphics_gone();
            graphics_lost_ = false;   // (a device lost before goes with it: take_back makes the next)
            S.log("The menu's graphics are closed while the game runs: " + std::to_string(before) + " MB in use before, " +
                  std::to_string(console_memory() >> 20) + " MB after.");
            break;
        }
        case lx::PageCover::Do::take_back:
            try {
                init_graphics();
            } catch (...) {
                ctx_ = nullptr;
            }
            graphics_lost_ = !ctx_;
            break;
        case lx::PageCover::Do::nothing: break;
        }
    }

    /// The page as it was drawn, shown. A driver that stops for the game can take the launcher's device with it
    void show_page() {
        const HRESULT drawn = ctx_->EndDraw(), shown = swap_->Present(1, 0);
        if (drawn == D2DERR_RECREATE_TARGET || shown == DXGI_ERROR_DEVICE_REMOVED || shown == DXGI_ERROR_DEVICE_RESET) {
            graphics_lost_ = true;
            graphics_why_ = d3d_ ? d3d_->GetDeviceRemovedReason() : shown;
        }
    }
    /// Made anew after that, tried less and less often, and at last in software (graphics_retry.h)
    void graphics_again() {
        if (!graphics_retry_.due(GetTickCount64())) return;
        if (graphics_retry_.say()) {
            char line[200];
            snprintf(line, sizeof line, "The launcher's graphics device was lost (%#lx): making a new one%s (try %d).",
                     (unsigned long)graphics_why_, graphics_retry_.software() ? " that draws in software" : "", graphics_retry_.tries());
            S.log(line);
        }
        graphics_gone();
        try {
            init_graphics();
        } catch (...) {
            ctx_ = nullptr;
        }
        graphics_lost_ = !ctx_;
    }

    void load_logo() {
        wchar_t exe[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (!length || length >= MAX_PATH) return;
        const fs::path path = fs::path(exe).parent_path() / L"Assets" / L"Square150x150Logo.png";
        com_ptr<IWICImagingFactory> factory;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory),
                                    factory.put_void())))
            return;
        com_ptr<IWICBitmapDecoder> decoder;
        if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                      decoder.put())))
            return;
        com_ptr<IWICBitmapFrameDecode> frame;
        if (FAILED(decoder->GetFrame(0, frame.put()))) return;
        com_ptr<IWICFormatConverter> converter;
        if (FAILED(factory->CreateFormatConverter(converter.put())) ||
            FAILED(converter->Initialize(frame.get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                                         0.0, WICBitmapPaletteTypeCustom)))
            return;
        ctx_->CreateBitmapFromWicBitmap(converter.get(), nullptr, logo_.put());
    }

    void text(const std::string& s, IDWriteTextFormat* f, ID2D1Brush* b, float x, float y, float w, float h) {
        std::wstring ws = widen(s);
        ctx_->DrawText(ws.c_str(), UINT32(ws.size()), f, D2D1_RECT_F{x, y, x + w, y + h}, b, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    float measure(const std::string& s, IDWriteTextFormat* f) {
        std::wstring ws = widen(s);
        com_ptr<IDWriteTextLayout> layout;
        float width = 0;
        if (dw_ && SUCCEEDED(dw_->CreateTextLayout(ws.c_str(), UINT32(ws.size()), f, 4096.0f, 4096.0f, layout.put()))) {
            DWRITE_TEXT_METRICS m{};
            layout->GetMetrics(&m);
            width = m.widthIncludingTrailingWhitespace;
        }
        return width;
    }

    // (the height of text() in lines `w` wide)
    float wrapped_height(const std::string& s, IDWriteTextFormat* f, float w) {
        std::wstring ws = widen(s);
        com_ptr<IDWriteTextLayout> layout;
        DWRITE_TEXT_METRICS m{};
        if (dw_ && SUCCEEDED(dw_->CreateTextLayout(ws.c_str(), UINT32(ws.size()), f, w, 4096.0f, layout.put()))) layout->GetMetrics(&m);
        return std::max<float>(std::ceil(m.height), 20 * ui_);
    }

    // (a rounded panel: the one container shape the screen uses, filled and, optionally, edged)
    void panel(float x, float y, float w, float h, float radius, ID2D1Brush* fill, ID2D1Brush* edge, float edge_width) {
        const D2D1_ROUNDED_RECT rr{D2D1_RECT_F{x, y, x + w, y + h}, radius, radius};
        if (fill) ctx_->FillRoundedRectangle(rr, fill);
        if (edge && edge_width > 0) ctx_->DrawRoundedRectangle(rr, edge, edge_width);
    }

    // (a section's heading: a small accent bar, then its words in caps and letterspaced)
    void section_label(const std::string& s, float x, float y, float w) {
        ctx_->FillRectangle(D2D1_RECT_F{x, y + 9 * ui_, x + 14 * ui_, y + 11 * ui_}, accent_.get());
        text(lx::upper_words(s), section_.get(), accent_.get(), x + 22 * ui_, y, w - 22 * ui_, 22 * ui_);
    }

    // (a status line: the track, filled as far as the build is (fraction, 0 to 1); under 0 it is not known, and the accent's
    // segment travels along it while the console works)
    void progress(float x, float y, float w, float h, bool moving, double fraction) {
        panel(x, y, w, h, h / 2, edge_.get(), nullptr, 0);
        if (!moving) return;
        if (fraction >= 0) {
            const float done = (std::max)(h, w * float(fraction));
            panel(x, y, done, h, h / 2, accent_.get(), nullptr, 0);
            // (a light that runs along what is done: the console works, however long the step it is at takes)
            const float light = (std::min)(done, 90 * ui_);
            const float at = float(GetTickCount64() % 1800) / 1800.0f * (done + light) - light;
            const float from = (std::max)(0.0f, at), to = (std::min)(done, at + light);
            if (to - from > h) {
                fg_->SetOpacity(0.35f);
                panel(x + from, y, to - from, h, h / 2, fg_.get(), nullptr, 0);
                fg_->SetOpacity(1.0f);
            }
            return;
        }
        const float segment = w * 0.26f;
        const double t = double(GetTickCount64() % 2400) / 2400.0;
        const float phase = float(t < 0.5 ? t * 2 : (1.0 - t) * 2);
        panel(x + (w - segment) * phase, y, segment, h, h / 2, accent_.get(), nullptr, 0);
    }

    // (the header: the app's mark and name, its one-line promise, and the console it found, on the right)
    void header(float x, float y, float w) {
        if (logo_) {
            ctx_->DrawBitmap(logo_.get(), D2D1_RECT_F{x, y, x + 64 * ui_, y + 64 * ui_}, 1.0f,
                             D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        } else {
            panel(x, y, 64 * ui_, 64 * ui_, 12 * ui_, accent_.get(), nullptr, 0);
        }
        text("LONGSHOT", title_.get(), fg_.get(), x + 84 * ui_, y - 6 * ui_, 900 * ui_, 54 * ui_);
        text("LONGSHOT FOR XBOX  -  SERIES S <5 GB READY  -  FILES STAY ON YOUR STORAGE", subtitle_.get(), dim_.get(), x + 86 * ui_,
             y + 50 * ui_, 1000 * ui_, 20 * ui_);
        const std::string badge = console_badge();
        const float badge_w = measure(badge, section_.get()) + 44 * ui_;
        const float badge_x = x + w - badge_w;
        panel(badge_x, y + 15 * ui_, badge_w, 30 * ui_, 15 * ui_, panel_.get(), edge_.get(), 1.0f * ui_);
        ctx_->FillEllipse(D2D1_ELLIPSE{D2D1_POINT_2F{badge_x + 15 * ui_, y + 30 * ui_}, 3 * ui_, 3 * ui_}, accent_.get());
        text(badge, section_.get(), value_brush_.get(), badge_x + 26 * ui_, y + 15 * ui_, badge_w - 34 * ui_, 30 * ui_);
        std::string tier_badge;
        {
            std::lock_guard lk(S.m);
            tier_badge = S.renderer == lx::modules::Renderer::d3d12 ? "D3D12  |  <5 GB" : "VULKAN";
        }
        const float tier_w = measure(tier_badge, section_.get()) + 44 * ui_;
        const float tier_x = badge_x - tier_w - 12 * ui_;
        panel(tier_x, y + 15 * ui_, tier_w, 30 * ui_, 15 * ui_, tile_.get(), edge_focused_.get(), 1.0f * ui_);
        ctx_->FillEllipse(D2D1_ELLIPSE{D2D1_POINT_2F{tier_x + 15 * ui_, y + 30 * ui_}, 3 * ui_, 3 * ui_}, accent_.get());
        text(tier_badge, section_.get(), accent_.get(), tier_x + 26 * ui_, y + 15 * ui_, tier_w - 34 * ui_, 30 * ui_);
    }

    // (the footer: the controller's hints as quiet keys, and the package's version at the right end)
    void footer(float x, float y, float w, float h, bool install = false) {
        panel(x, y, w, h, 12 * ui_, panel_.get(), edge_.get(), 1.0f * ui_);
        const float center_y = y + h / 2;
        float cursor = x + 18 * ui_;
        auto hint = [&](const std::string& key, const std::string& english) {
            const std::string action = tr(english);
            const float key_w = measure(key, hint_.get()) + 20 * ui_;
            panel(cursor, center_y - 12 * ui_, key_w, 24 * ui_, 6 * ui_, tile_.get(), edge_.get(), 1.0f * ui_);
            text(key, hint_.get(), accent_.get(), cursor, center_y - 12 * ui_, key_w, 24 * ui_);
            cursor += key_w + 8 * ui_;
            const float action_w = measure(action, small_.get()) + 4 * ui_;
            text(action, small_.get(), quiet_.get(), cursor, center_y - 12 * ui_, action_w, 24 * ui_);
            cursor += action_w + 28 * ui_;
        };
        if (install) {
            hint("B", "Back");
        } else {
            hint("LB / RB", "Tabs");
            hint("D-PAD", "Navigate");
            if (tab_ != kTabNew) hint("L / R", "Change"), hint("A", "Select / toggle");
            if (tab_ == kTabGraphics || tab_ == kTabAdvanced) hint("Y", "Reset defaults");
        }
        if (!version_.empty()) {
            const float version_w = measure(version_, hint_.get()) + 8 * ui_;
            text(version_, hint_.get(), quiet_.get(), x + w - version_w - 18 * ui_, center_y - 12 * ui_, version_w,
                 24 * ui_);
        }
    }

    // (how to install the launcher that is out: the steps, and its package's link for a phone's camera)
    void draw_install(float x, float y, float w, float h) {
        std::string newest;
        {
            std::lock_guard lk(S.m);
            newest = S.newest.version;
        }
        const float pad = 40 * ui_;
        panel(x, y, w, h, 12 * ui_, panel_.get(), edge_.get(), 1.0f * ui_);
        section_label(tr("Launcher " + newest + " is out"), x + pad, y + 30 * ui_, w - 2 * pad);
        com_ptr<ID2D1SolidColorBrush> white, black;
        ctx_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), white.put());
        ctx_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), black.put());
        // (whole pixels, and the four empty squares around it a camera needs)
        const bool nightly = lx::is_nightly(version_);
        const int squares = lx::qr_size(nightly);
        const float square = (std::max)(2.0f, std::floor(492 * ui_ / float(squares + 8))), side = square * float(squares + 8);
        const float qx = std::floor(x + w - pad - side), qy = std::floor(y + 76 * ui_);
        ctx_->FillRectangle(D2D1_RECT_F{qx, qy, qx + side, qy + side}, white.get());
        for (int j = 0; j < squares; ++j)
            for (int i = 0; i < squares; ++i)
                if (lx::qr_dark(nightly, i, j)) {
                    const float px = qx + square * (i + 4), py = qy + square * (j + 4);
                    ctx_->FillRectangle(D2D1_RECT_F{px, py, px + square, py + square}, black.get());
                }
        text(tr("Scan to download Longshot.msix"), small_.get(), dim_.get(), qx, qy + side + 14 * ui_, side, 26 * ui_);
        const std::string steps[] = {
            "1.  On a phone or PC in the same network as the console, scan the code to download Longshot.msix. It is also at " +
                std::string(lx::kReleasePage) + ".",
            "2.  There, open the console's Device Portal in the browser: the address is in Dev Home, under Remote Access. The browser warns "
            "about its certificate, which is the console's own.",
            "3.  Close YeetShot on the console.",
            "4.  In Device Portal choose Add, then the downloaded Longshot.msix, and start the installation.",
            "5.  Open YeetShot again and choose Update once more: it brings your game to the new version.",
        };
        const float sw = qx - x - 2 * pad;
        float sy = y + 76 * ui_;
        for (const std::string& english : steps) {
            const std::string step = tr(english);
            const float sh = wrapped_height(step, text_.get(), sw);
            text(step, text_.get(), fg_.get(), x + pad, sy, sw, sh);
            sy += sh + 20 * ui_;
        }
        const std::string warning = tr("Do not uninstall YeetShot first: that deletes its settings and your game if the Build storage is Internal.");
        text(warning, text_.get(), accent_.get(), x + pad, sy + 6 * ui_, sw, wrapped_height(warning, text_.get(), sw));
        text(tr("The app cannot install it by itself: on an Xbox in Dev Mode that can leave an app that no longer opens."), small_.get(), dim_.get(),
             x + pad, y + h - 48 * ui_, sw, 26 * ui_);
    }

    void draw_tabs(float x, float y, float w) {
        static const char* const kNames[kTabs] = {"PLAY", "GRAPHICS", "ADVANCED", "WHAT'S NEW"};
        const float h = 36 * ui_;
        float cx = x;
        auto shoulder = [&](const char* lbl) {
            const float sw = measure(lbl, hint_.get()) + 18 * ui_;
            panel(cx, y + 6 * ui_, sw, 24 * ui_, 6 * ui_, tile_.get(), edge_.get(), 1.0f * ui_);
            text(lbl, hint_.get(), dim_.get(), cx, y + 6 * ui_, sw, 24 * ui_);
            cx += sw + 10 * ui_;
        };
        shoulder("LB");
        for (int i = 0; i < kTabs; ++i) {
            const bool active = i == tab_;
            const std::string name = tr(kNames[i]);
            const float tw = measure(name, section_.get()) + 40 * ui_;
            panel(cx, y, tw, h, 8 * ui_, active ? selected_.get() : panel_.get(),
                  active ? edge_focused_.get() : edge_.get(), (active ? 1.5f : 1.0f) * ui_);
            text(name, section_.get(), active ? accent_.get() : dim_.get(), cx + 20 * ui_, y + 7 * ui_, tw - 40 * ui_, 22 * ui_);
            if (active)
                ctx_->FillRectangle(D2D1_RECT_F{cx + 12 * ui_, y + h - 3 * ui_, cx + tw - 12 * ui_, y + h}, accent_.get());
            cx += tw + 10 * ui_;
        }
        shoulder("RB");
        // Compact right-aligned summary of active <5 GB budget
        std::string budget_pill;
        {
            std::lock_guard lk(S.m);
            budget_pill = S.tuning.output_res + "  |  " +
                          (S.tuning.vram_budget_mb > 0 ? std::to_string(S.tuning.vram_budget_mb) + " MB" : std::string("Auto")) +
                          " VRAM  |  " + std::to_string(S.tuning.tex_budget_mb) + " MB TEX";
        }
        const float pw = measure(budget_pill, hint_.get()) + 28 * ui_;
        if (cx + pw + 16 * ui_ < x + w) {
            const float px = x + w - pw;
            panel(px, y + 5 * ui_, pw, 26 * ui_, 13 * ui_, panel_.get(), edge_.get(), 1.0f * ui_);
            text(budget_pill, hint_.get(), dim_.get(), px, y + 5 * ui_, pw, 26 * ui_);
        }
    }

    // (over the whole page: the game crashed, why as far as the logs say, and where the report is)
    void draw_crash(const State::Crash& crash) {
        com_ptr<ID2D1SolidColorBrush> veil, red;
        ctx_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.72f), veil.put());
        ctx_->CreateSolidColorBrush(D2D1::ColorF(0.93f, 0.33f, 0.28f, 1), red.put());
        ctx_->FillRectangle(D2D1_RECT_F{0, 0, width_, height_}, veil.get());
        const float pad = 44 * ui_, w = 1120 * ui_, iw = w - 2 * pad, gap = 18 * ui_;
        struct Part {
            std::string words;
            IDWriteTextFormat* format;
            ID2D1Brush* brush;
            float h;
        };
        std::vector<Part> parts;
        const auto part = [&](const std::string& english, IDWriteTextFormat* format, ID2D1Brush* brush) {
            const std::string words = tr(english);
            if (!words.empty()) parts.push_back({words, format, brush, wrapped_height(words, format, iw)});
        };
        part(crash.said.what, text_.get(), fg_.get());
        part(crash.said.line.empty() ? "" : "The log says: " + crash.said.line, small_.get(), dim_.get());
        part(crash.status.empty() ? "" : "Last status: " + crash.status, small_.get(), dim_.get());
        part(crash.said.advice, small_.get(), value_brush_.get());
        part(crash.file.empty() ? "The crash report could not be saved." : "Crash report saved: " + crash.file, small_.get(), accent_.get());
        float h = pad + 74 * ui_ + 62 * ui_ + pad;
        for (const Part& p : parts) h += p.h + gap;
        h = (std::min)(h, height_ - 60 * ui_);
        const float x = (width_ - w) / 2, y = (height_ - h) / 2;
        panel(x, y, w, h, 14 * ui_, tile_.get(), red.get(), 2.0f * ui_);
        ctx_->FillEllipse(D2D1_ELLIPSE{D2D1_POINT_2F{x + pad + 22 * ui_, y + pad + 26 * ui_}, 22 * ui_, 22 * ui_}, red.get());
        ctx_->FillRectangle(D2D1_RECT_F{x + pad + 19 * ui_, y + pad + 12 * ui_, x + pad + 25 * ui_, y + pad + 30 * ui_}, fg_.get());
        ctx_->FillRectangle(D2D1_RECT_F{x + pad + 19 * ui_, y + pad + 34 * ui_, x + pad + 25 * ui_, y + pad + 40 * ui_}, fg_.get());
        text(tr("The game crashed"), title_.get(), fg_.get(), x + pad + 64 * ui_, y + pad - 4 * ui_, iw - 64 * ui_, 60 * ui_);
        const float button_y = y + h - pad - 44 * ui_;
        float py = y + pad + 74 * ui_;
        for (const Part& p : parts) {
            if (py >= button_y - gap) break;
            text(p.words, p.format, p.brush, x + pad, py, iw, (std::min)(p.h, button_y - gap - py));
            py += p.h + gap;
        }
        const std::string button = tr(crash.now ? "Menu button    Restart YeetShot" : "A    OK");
        const float bw = measure(button, hint_.get()) + 56 * ui_;
        panel(x + w - pad - bw, button_y, bw, 44 * ui_, 10 * ui_, play_focused_.get(), edge_focused_.get(), 1.6f * ui_);
        text(button, hint_.get(), fg_.get(), x + w - pad - bw, button_y, bw, 44 * ui_);
    }

    void draw() {
        page_covered();
        if (graphics_lost_ && !cover_.gone() && !lx::present::game_shown()) graphics_again();
        if (!ctx_ || lx::present::game_shown()) { Sleep(16); return; }   // (under the game's picture: nothing to draw)
        const float width_scale = width_ / 1920.0f, height_scale = height_ / 1080.0f;
        ui_ = width_scale < height_scale ? width_scale : height_scale;
        const float scale = ui_;
        const float margin = 56.0f * scale;
        const float left_x = margin, left_w = width_ * 0.58f;
        const float right_x = left_x + left_w + 24.0f * scale;
        const float right_w = width_ - margin - right_x;
        const float content_y = 198.0f * scale, row_h = (tab_row_count(tab_) > 12 ? 43.0f : 48.0f) * scale, row_gap = 4.0f * scale;
        const float radius = 12.0f * scale;
        const float footer_h = 52.0f * scale;
        const float footer_y = height_ - margin - footer_h;
        auto r = rows();
        row_ = (std::min)(row_, (std::max)(int(r.size()) - 1, 0));   // (Warm up has gone)
        std::vector<std::string> notes;
        bool has_romfs = false, has_exefs = false, working = false;
        fs::path module_check, base_check;
        std::string version;
        bool install = false;
        State::Crash crash;
        {
            std::lock_guard lk(S.m);
            for (const std::string& note : S.notes) notes.push_back(tr(note));
            has_romfs = S.romfs >= 0 && S.romfs < int(S.romfs_folders.size());
            has_exefs = S.exefs >= 0 && S.exefs < int(S.exefs_folders.size());
            if (has_romfs) {
                const fs::path drive = S.romfs_folders[S.romfs].drive_root.empty()
                                           ? S.romfs_folders[S.romfs].folder.root_path()
                                           : S.romfs_folders[S.romfs].drive_root;
                base_check = drive;
            }
            // (where play() takes it from: the Build storage row's)
            if (S.tuning.build_storage == "internal") base_check = local_folder;
            if (!base_check.empty()) module_check = lx::module_path(base_check);
            working = S.work != Work::none;
            version = S.version, install = S.install_page, crash = S.crash;
        }
        // (asked for when the rows name another, and every 2 s; not while the console works: a busy drive's answer would hold
        // up the page and its bar)
        if (module_check != module_asked_ || (!working && !g_playing && GetTickCount64() - module_asked_at_ >= 2000)) {
            const std::string built = base_check.empty() ? std::string() : lx::built_with(base_check);
            const lx::Game game = base_check.empty() ? lx::Game::none : lx::game_state(module_check, built, version);
            has_module_ = game != lx::Game::none;
            const bool kept = lx::pipelines_kept(lx::shader_cache_folder(local_folder));
            {
                std::lock_guard lk(S.m);
                S.game = game, S.built = built;
                g_warm_row = game != lx::Game::none && !kept && lx::modules::renderer_for_package(S.renderer, g_has_vulkan, g_has_d3d12) == lx::modules::Renderer::d3d12;
            }
            module_asked_ = module_check;
            module_asked_at_ = GetTickCount64();
        }
        const bool has_module = has_module_;
        ctx_->BeginDraw();
        if (bg_grad_) ctx_->FillRectangle(D2D1_RECT_F{0, 0, width_, height_}, bg_grad_.get());
        else ctx_->Clear(kBackground);
        header(margin, 24.0f * scale, width_ - 2 * margin);
        // (a hairline under the header, with the accent's segment at its left: the title area ends here)
        ctx_->FillRectangle(D2D1_RECT_F{margin, 114.0f * scale, width_ - margin, 115.0f * scale}, edge_.get());
        ctx_->FillRectangle(D2D1_RECT_F{margin, 113.0f * scale, margin + 120.0f * scale, 116.0f * scale}, accent_.get());
        if (install) {
            draw_install(margin, 136.0f * scale, width_ - 2 * margin, footer_y - 14 * scale - 136.0f * scale);
            footer(margin, footer_y, width_ - 2 * margin, footer_h, true);
            if (crash.shown) draw_crash(crash);
            show_page();
            return;
        }
        draw_tabs(margin, 128.0f * scale, width_ - 2 * margin);
        const char* left_heading = tab_ == kTabPlay ? "GAME SETUP" : tab_ == kTabGraphics ? "GRAPHICS & BUDGETS" : tab_ == kTabAdvanced ? "MEMORY & ADVANCED" : "EVERY VERSION";
        section_label(tr(left_heading), left_x, 174.0f * scale, left_w);
        const float label_w = 210.0f * scale;
        float y = content_y;
        for (int i = 0; i < int(r.size()); ++i, y += row_h + row_gap) {
            if (tab_ == kTabPlay && i == kOptimise) {
                y += 8.0f * scale;
                section_label(tr("ACTIONS"), left_x, y, left_w);
                y += 26.0f * scale;
            }
            const bool focused = i == row_;
            const bool primary = r[i].is_primary && has_module;
            ID2D1Brush* fill = primary ? (focused ? play_focused_.get() : play_fill_.get())
                                       : (focused ? selected_.get() : tile_.get());
            ID2D1Brush* border = (focused || primary) ? edge_focused_.get() : edge_.get();
            panel(left_x, y, left_w, row_h, radius, fill, border, (focused ? 1.8f : 1.0f) * scale);
            if (focused) panel(left_x, y + 11 * scale, 4 * scale, row_h - 22 * scale, 2 * scale, accent_.get(), nullptr, 0);
            text(lx::upper_words(tr(r[i].label)), label_.get(), (focused || primary) ? accent_.get() : dim_.get(),
                 left_x + 24 * scale, y, label_w, row_h);
            if (r[i].is_toggle) {
                const float pill_w = 88 * scale, pill_h = 30 * scale;
                const float px = left_x + left_w - 24 * scale - pill_w;
                const float py = y + (row_h - pill_h) * 0.5f;
                panel(px, py, pill_w, pill_h, pill_h * 0.5f,
                      r[i].toggle_on ? play_focused_.get() : panel_.get(),
                      r[i].toggle_on ? edge_focused_.get() : edge_.get(), 1.2f * scale);
                const float dot_x = r[i].toggle_on ? (px + pill_w - 15 * scale) : (px + 15 * scale);
                ctx_->FillEllipse(D2D1_ELLIPSE{D2D1_POINT_2F{dot_x, py + pill_h * 0.5f}, 6.5f * scale, 6.5f * scale},
                                  r[i].toggle_on ? accent_.get() : quiet_.get());
                text(tr(r[i].toggle_on ? "ON" : "OFF"), hint_.get(), r[i].toggle_on ? fg_.get() : quiet_.get(),
                     r[i].toggle_on ? px + 8 * scale : px + 24 * scale, py, pill_w - 32 * scale, pill_h);
            } else {
                text(tr(r[i].value), value_.get(), focused ? fg_.get() : value_brush_.get(),
                     left_x + 24 * scale + label_w, y, left_w - label_w - 48 * scale, row_h);
            }
        }
        const float rows_end = y - row_gap;
        // (under them, the status line: the newest activity message and, while the console works, its progress)
        const float status_y = (std::min)(rows_end + 14 * scale, footer_y - 108 * scale);
        const float status_h = footer_y - 14 * scale - status_y;
        if (status_h >= 70 * scale) {
            panel(left_x, status_y, left_w, status_h, radius, panel_.get(), edge_.get(), 1.0f * scale);
            section_label(tr("STATUS"), left_x + 22 * scale, status_y + 12 * scale, left_w - 44 * scale);
            // (the game's start too, until its first picture: minutes with only sound, the first time)
            const bool starting = g_playing && !g_start_failed;
            bool moving = starting;
            double fraction = -1;
            const uint64_t now = GetTickCount64();
            std::string words = starting ? lx::start_words((GetTickCount64() - g_play_since) / 1000) : std::string();
            {
                std::lock_guard lk(S.m);
                moving |= S.work != Work::none;
                if (S.work == Work::build) fraction = S.build.reached(now), words = S.build.words(now);
                if (S.work == Work::optimise) fraction = S.optimise.fraction, words = S.optimise.words();
                if (S.work == Work::prepare) {
                    fraction = S.prepare.fraction, words = S.prepare.words(now);
                    if (S.prepare.step != bar_step_) bar_.at(-1, now), bar_step_ = S.prepare.step;   // (a bar for each step)
                }
            }
            words = tr(words);
            if (!words.empty()) {
                const float words_w = measure(words, section_.get()) + 8 * scale;
                text(words, section_.get(), fg_.get(), left_x + left_w - 24 * scale - words_w, status_y + 12 * scale, words_w, 22 * scale);
            }
            text(notes.empty() ? tr("Ready.") : notes.back(), text_.get(), fg_.get(), left_x + 24 * scale, status_y + 38 * scale,
                 left_w - 48 * scale, status_h - 60 * scale);
            progress(left_x + 24 * scale, status_y + status_h - 20 * scale, left_w - 48 * scale, 8 * scale, moving,
                     bar_.at(moving ? fraction : -1, now));
        }
        // (the guide on the right: what the focused row is, and the figures its row has no room for)
        // (as high as its words need, which are longer in some languages; What's new has the whole side for them)
        const bool whole_side = tab_ == kTabNew;
        auto guide = detail(row_);
        guide = {tr(guide.first), tr(guide.second)};
        IDWriteTextFormat* const guide_format = small_.get();
        const float side_h = footer_y - 14 * scale - content_y;
        const float guide_h = whole_side ? side_h
                                         : (std::min)((std::max)(286 * scale, wrapped_height(guide.second, guide_format, right_w - 48 * scale) + 142 * scale), side_h - 160 * scale);
        panel(right_x, content_y, right_w, guide_h, radius, panel_.get(), edge_.get(), 1.0f * scale);
        ctx_->FillRectangle(
            D2D1_RECT_F{right_x + 24 * scale, content_y + 22 * scale, right_x + 52 * scale, content_y + 25 * scale},
            accent_.get());
        text(guide.first, text_.get(), fg_.get(), right_x + 24 * scale, content_y + 34 * scale, right_w - 48 * scale,
             32 * scale);
        text(guide.second, small_.get(), dim_.get(), right_x + 24 * scale, content_y + 78 * scale, right_w - 48 * scale,
             guide_h - (whole_side ? 94 : 138) * scale);
        if (whole_side) {
            footer(margin, footer_y, width_ - 2 * margin, footer_h);
            if (crash.shown) draw_crash(crash);
            show_page();
            return;
        }
        // (compact readiness strip inside the GUIDE panel: ROMFS, ExeFS, Module)
        {
            const float chip_y = content_y + guide_h - 46 * scale;
            float cx = right_x + 24 * scale;
            auto chip = [&](const char* name, bool ready) {
                const float cw = measure(name, hint_.get()) + 34 * scale;
                panel(cx, chip_y, cw, 26 * scale, 13 * scale, tile_.get(), ready ? edge_focused_.get() : edge_.get(), 1.0f * scale);
                ctx_->FillEllipse(D2D1_ELLIPSE{D2D1_POINT_2F{cx + 13 * scale, chip_y + 13 * scale}, 3.5f * scale, 3.5f * scale},
                                  ready ? accent_.get() : quiet_.get());
                text(name, hint_.get(), ready ? fg_.get() : quiet_.get(), cx + 22 * scale, chip_y, cw - 28 * scale, 26 * scale);
                cx += cw + 10 * scale;
            };
            chip("ROMFS", has_romfs);
            chip("ExeFS", has_exefs);
            chip("Module", has_module);
        }
        // (below it, the activity: the last messages, the newest brightest)
        const float activity_label_y = content_y + guide_h + 18 * scale;
        section_label(tr("ACTIVITY"), right_x, activity_label_y, right_w);
        const float activity_y = activity_label_y + 26 * scale;
        const float activity_h = footer_y - 14 * scale - activity_y;
        panel(right_x, activity_y, right_w, activity_h, radius, panel_.get(), edge_.get(), 1.0f * scale);
        if (notes.empty()) {
            text(tr("The optimiser's, the build's and the game's messages are listed here."), small_.get(), quiet_.get(),
                 right_x + 24 * scale, activity_y + 16 * scale, right_w - 48 * scale, 46 * scale);
        } else {
            std::vector<float> heights;
            for (const std::string& note : notes) heights.push_back(wrapped_height(note, small_.get(), right_w - 64 * scale));
            for (const auto& [i, y, h] : lx::place_notes(heights, activity_h - 30 * scale, 14 * scale)) {
                const float note_y = activity_y + 16 * scale + y;
                ctx_->FillEllipse(
                    D2D1_ELLIPSE{D2D1_POINT_2F{right_x + 26 * scale, note_y + 9 * scale}, 3 * scale, 3 * scale},
                    accent_.get());
                text(notes[i], small_.get(), i + 1 == notes.size() ? fg_.get() : dim_.get(), right_x + 40 * scale,
                     note_y - 2 * scale, right_w - 64 * scale, h);
            }
        }
        footer(margin, footer_y, width_ - 2 * margin, footer_h);
        if (crash.shown) draw_crash(crash);
        show_page();
    }

    CoreWindow window_{nullptr};
    com_ptr<ID3D11Device> d3d_;
    com_ptr<IDXGISwapChain1> swap_;
    com_ptr<ID2D1Factory1> d2f_;
    com_ptr<ID2D1DeviceContext> ctx_;
    com_ptr<ID2D1Bitmap1> target_;
    com_ptr<ID2D1Bitmap> logo_;
    com_ptr<IDWriteFactory> dw_;
    com_ptr<IDWriteTextFormat> title_, subtitle_, section_, text_, value_, label_, small_, hint_;
    com_ptr<ID2D1SolidColorBrush> fg_, value_brush_, dim_, quiet_, accent_, panel_, tile_, selected_, edge_, edge_focused_,
        play_fill_, play_focused_;
    com_ptr<ID2D1LinearGradientBrush> bg_grad_;
    std::string version_ = "LONGSHOT-XBOX";   // (the package's version once Run reads it)
    float width_ = 1920, height_ = 1080;
    float ui_ = 1.0f;   // (draw's scale: every size below is the 1080p figure times it)
    int tab_ = kTabPlay;
    int tab_rows_[kTabs] = {kRomfs, kOutRes, 0, 0};
    int row_ = kRomfs;
    winrt::Windows::System::Display::DisplayRequest display_{nullptr};   // (keep_awake)
    bool awake_ = false, display_held_ = false;
    fs::path module_asked_;         // (the game module draw() last looked for, when, and whether it was there)
    uint64_t module_asked_at_ = 0;
    uint64_t suspended_at_ = 0;
    lx::PageKeys keys_;
    bool graphics_lost_ = false;   // (show_page)
    HRESULT graphics_why_ = S_OK;
    lx::GraphicsRetry graphics_retry_;
    lx::PageCover cover_;
    uint64_t looked_at_ = 0;   // (look_for_drive)
    lx::MovingBar bar_;   // (the status line's)
    int bar_step_ = 0;    // (Precompile's step it is of)
    bool has_module_ = false;
};

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // (the console's AppContainer cannot create the named pipes Python's multiprocessing uses; the ROMFS model
    // optimiser runs in this process when LONGSHOT_CONSOLE is set)
    SetEnvironmentVariableW(L"LONGSHOT_CONSOLE", L"1");
    d3d::ends::hooks = {last_words, nullptr, last_memory, [] { if (g_playing) game_crashed(); }};
    std::set_terminate(d3d::ends::nothing_caught);
    std::signal(SIGABRT, d3d::ends::aborted);
    lx::modules::add_veh(0, reinterpret_cast<void*>(launcher_crash_veh));
    winrt::init_apartment();   // (CoreApplication refuses a main thread that is not in the multi-threaded apartment)
    CoreApplication::Run(make<App>());
    return 0;
}
