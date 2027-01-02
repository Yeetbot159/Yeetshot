#include "game_files.h"

#include <fstream>
#include <mutex>
#include <thread>
#include <chrono>
#include <algorithm>
#include <system_error>

namespace fs = std::filesystem;

namespace longshot_xbox {

namespace {

enum class Kind { romfs, exefs };

bool named(const fs::path& p, const wchar_t* expected) {
    std::wstring name = p.filename().wstring();
    size_t i = 0;
    for (; i < name.size() && expected[i]; ++i) {
        wchar_t c = name[i];
        if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        if (c != expected[i]) return false;
    }
    return i == name.size() && expected[i] == L'\0';
}

bool prefixed(const fs::path& p, const wchar_t* prefix) {
    std::wstring name = p.filename().wstring();
    size_t i = 0;
    for (; i < name.size() && prefix[i]; ++i) {
        wchar_t c = name[i];
        if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        if (c != prefix[i]) return false;
    }
    return prefix[i] == L'\0';
}

bool is_data_folder(const fs::path& p, Kind kind) {
    std::error_code ec;
    // (romfs-optimised, romfs-optimised-2, ... are complete copies the Optimise ROMFS row made)
    if (kind == Kind::romfs) return (named(p, L"romfs") || prefixed(p, L"romfs-")) && fs::is_directory(p, ec) && !unfinished_copy(p);
    return named(p, L"exefs") && fs::is_directory(p, ec) && fs::is_regular_file(p / "main", ec);
}

// (the same as the builder asks of a ROMFS: NEEDED, builder/crates/game-files/src/checks.rs)
std::string romfs_missing(const fs::path& p) {
    std::error_code ec;
    if (!fs::is_regular_file(p / "Pack" / "ZsDic.pack.zs", ec)) return "Pack/ZsDic.pack.zs";
    if (!fs::is_directory(p / "System" / "Resource", ec)) return "System/Resource";
    for (const char* heap : {"Product.Nin_Ounce_NVN2.HeapDef.byml.zs", "Default.Nin_Ounce_NVN2.HeapDef.byml.zs"})
        if (fs::is_regular_file(p / "System" / "HeapSize" / heap, ec)) return {};
    return "System/HeapSize/Product.Nin_Ounce_NVN2.HeapDef.byml.zs";
}

void scan(const fs::path& root, const fs::path& dir, int depth, Kind kind, std::vector<DataFolder>& out) {
    if (is_data_folder(dir, kind)) {
        out.push_back({dir, root, kind == Kind::romfs ? romfs_missing(dir) : std::string()});
        return;
    }
    if (depth <= 0) return;
    std::error_code ec;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        const fs::path name = it->path().filename();
        if (!it->is_directory(e2)) continue;
        if (name == "Longshot") {
            const fs::path game = it->path() / "game";
            std::error_code game_ec;
            if (fs::is_directory(game, game_ec)) scan(root, game, 1, kind, out);
            continue;
        }
        if (name == "System Volume Information" || name == "$RECYCLE.BIN") continue;
        scan(root, it->path(), depth - 1, kind, out);
    }
}

std::vector<DataFolder> find_folders(const std::vector<fs::path>& roots, int depth, Kind kind) {
    std::vector<DataFolder> out;
    for (const fs::path& root : roots) scan(root, root, depth + 1, kind, out);
    std::sort(out.begin(), out.end(), [](const DataFolder& a, const DataFolder& b) { return a.folder.wstring() < b.folder.wstring(); });
    return out;
}

}  // namespace

std::vector<DataFolder> find_romfs_folders(const std::vector<fs::path>& roots, int depth) { return find_folders(roots, depth, Kind::romfs); }

std::vector<DataFolder> find_exefs_folders(const std::vector<fs::path>& roots, int depth) { return find_folders(roots, depth, Kind::exefs); }

std::uintmax_t folder_bytes(const fs::path& p) {
    std::error_code ec;
    std::uintmax_t n = 0;
    for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code e2;
        if (it->is_regular_file(e2)) {
            const std::uintmax_t size = it->file_size(e2);
            if (!e2) n += size;
        }
    }
    return n;
}

FolderChoice choose_folders(const std::vector<DataFolder>& romfs, const std::vector<DataFolder>& exefs, const fs::path& wanted_romfs,
                            const fs::path& wanted_exefs) {
    FolderChoice c{-1, -1};
    for (size_t i = 0; i < exefs.size(); ++i)
        if (!wanted_exefs.empty() && exefs[i].folder == wanted_exefs) c.exefs = int(i);
    // (an ExeFS beside this ROMFS: the player's last one if there is one, else the first)
    const auto beside = [&](const DataFolder& r) {
        for (size_t j = 0; j < exefs.size(); ++j)
            if ((c.exefs < 0 || c.exefs == int(j)) && exefs[j].folder.parent_path() == r.folder.parent_path()) return int(j);
        return -1;
    };
    int best = -1;
    for (size_t i = 0; i < romfs.size(); ++i) {
        const bool wanted = !wanted_romfs.empty() && romfs[i].folder == wanted_romfs;
        const int score = (romfs[i].missing.empty() ? 4 : 0) + (wanted ? 2 : 0) + (beside(romfs[i]) >= 0 ? 1 : 0);
        if (score > best) best = score, c.romfs = int(i);
    }
    if (c.exefs < 0 && c.romfs >= 0) c.exefs = beside(romfs[c.romfs]);
    if (c.exefs < 0 && !exefs.empty()) c.exefs = 0;
    return c;
}

fs::path unfinished_mark(const fs::path& copy) { return copy / "Longshot-optimising.txt"; }
bool unfinished_copy(const fs::path& copy) {
    std::error_code ec;
    return fs::exists(unfinished_mark(copy), ec);
}
bool write_file(const fs::path& p, const std::string& data) {
    static std::mutex one;
    std::lock_guard lk(one);
    fs::path part = p;
    part += L".part";
    std::ofstream f(part, std::ios::binary | std::ios::trunc);
    f << data;
    f.close();
    std::error_code ec;
    if (!f.fail()) {
        // (Windows puts no file in the place of one somebody has open: they are done in a moment)
        for (int tries = 0; tries < 200; ++tries) {
            fs::rename(part, p, ec);
            if (!ec) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    fs::remove(part, ec);
    return false;
}
std::vector<fs::path> copies_in_the_way(const fs::path& game, const fs::path& keep, std::uintmax_t available, std::uintmax_t wanted) {
    if (available >= wanted) return {};
    std::vector<std::pair<fs::file_time_type, fs::path>> found;
    std::error_code ec;
    for (fs::directory_iterator it(game, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code same;
        if (prefixed(it->path(), L"romfs-optimised") && !fs::equivalent(it->path(), keep, same) && !same)
            found.emplace_back(fs::last_write_time(it->path(), same), it->path());
    }
    std::sort(found.begin(), found.end());
    std::vector<fs::path> out;
    for (const auto& f : found) {
        out.push_back(f.second);
        std::error_code e2;
        for (fs::recursive_directory_iterator it(f.second, fs::directory_options::skip_permission_denied, e2), end; !e2 && it != end; it.increment(e2)) {
            std::error_code e3;
            if (!it->is_regular_file(e3)) continue;
            const std::uintmax_t size = it->file_size(e3);
            if (!e3) available += size;
        }
        if (available >= wanted) return out;
    }
    return {};
}
bool optimised_copy(const fs::path& romfs) {
    std::error_code ec;
    return prefixed(romfs, L"romfs-optimised") || fs::exists(romfs / "YeetShot-romfs-optimised.txt", ec);
}
bool optimised_by_old_tool(const fs::path& romfs) {
    std::error_code ec;
    return optimised_copy(romfs) && !fs::exists(romfs / "YeetShot-mips.txt", ec) && !ec;
}
static std::string size_table(const fs::path& romfs) {
    std::error_code ec;
    for (fs::directory_iterator it(romfs / "System" / "Resource", fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        // (not string(): it throws on Windows for a name the system's code page cannot write)
        if (!prefixed(it->path(), L"resourcesizetable.") || it->path().extension() != ".zs") continue;
        std::ifstream f(it->path(), std::ios::binary);
        return {std::istreambuf_iterator<char>(f), {}};
    }
    return {};
}
fs::path original_of(const fs::path& copy, const std::vector<fs::path>& found) {
    const std::string table = size_table(copy);
    if (table.empty()) return {};
    for (const fs::path& p : found)
        if (!optimised_copy(p) && !unfinished_copy(p) && size_table(p) == table) return p;
    return {};
}

fs::path work_folder(const fs::path& drive) { return drive / "Longshot" / "work"; }
fs::path game_out(const fs::path& drive) { return drive / "Longshot" / "game"; }
fs::path module_path(const fs::path& drive) { return game_out(drive) / "longshot_game.dll"; }
fs::path log_folder(const fs::path& drive, const fs::path& local_state, const std::string& log_storage) {
    if (log_storage == "internal" || drive.empty()) return local_state.empty() ? fs::path{} : local_state / "Longshot";
    return drive / "Longshot";
}

fs::path built_with_path(const fs::path& drive) { return game_out(drive) / "built_with.txt"; }

std::string built_with(const fs::path& drive) {
    std::ifstream f(built_with_path(drive), std::ios::binary);
    std::string line;
    std::getline(f, line);
    while (!line.empty() && (unsigned char)line.back() <= ' ') line.pop_back();
    return line.size() <= 32 ? line : std::string();
}

std::string built_with_text(const fs::path& drive) {
    const std::string v = built_with(drive);
    return v.empty() ? "a version before 4.0.43, or on a PC" : v;
}

std::string old_module_note(const std::string& built, const std::string& version) {
    if (version.empty() || built == version) return {};
    return (built.empty() ? "This game was built by an older version of the app" : "This game was built by " + built) +
           ", and the app is " + version + ": choose Update to give it this version's fixes. It starts as it is. " +
           "A game built before 4.0.40 does not take the controller.";
}

std::string play_old_module(const std::string& built, const std::string& version) {
    if (version.empty() || built == version) return {};
    return "Your game was built by " + (built.empty() ? std::string("an older version") : built) + ", and this is " + version +
           ": press Update first, then Precompile. Without that it lacks the newest fixes and can close as your save loads or later. " +
           "Your saves stay as they are. Or press Play again to play without it.";
}

fs::path shader_cache_folder(const fs::path& local_state) { return local_state / "cache"; }

}  // namespace longshot_xbox
