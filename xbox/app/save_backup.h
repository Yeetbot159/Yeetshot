// Copies of the player's saves on the ROMFS's drive. The saves are in the app's own storage (LocalState\save), which the console
// deletes with the app: a copy is made when they have changed since the last one, and put back when the app has none at all.
// Portable (no WinRT): xbox/app/test/test_app.cpp.
#pragma once
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <cstdint>
#include <string>
#include <system_error>
#include <vector>

namespace longshot_xbox {

inline std::filesystem::path save_backups_folder(const std::filesystem::path& drive) { return drive / "Longshot" / "save-backups"; }

namespace save_detail {
namespace fs = std::filesystem;

// A name to compare or to log. (path::string() throws on Windows for a name its code page has not: a folder of the player's)
inline std::string name_of(const fs::path& p) {
    const auto u = p.filename().u8string();
    return std::string(u.begin(), u.end());
}

// The files under dir by their path in it, with their sizes. false: it could not be read whole
inline bool files_of(const fs::path& dir, std::map<std::filesystem::path, uint64_t>& out) {
    out.clear();
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return !ec || ec == std::errc::no_such_file_or_directory;
    fs::recursive_directory_iterator it(dir, ec);
    for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_regular_file(e2)) {
            if (e2) return false;
            continue;
        }
        const uint64_t size = it->file_size(e2);
        if (e2) return false;
        out[it->path().lexically_relative(dir)] = size;
    }
    return !ec;
}

inline bool same_file(const fs::path& a, const fs::path& b) {
    std::ifstream f(a, std::ios::binary), g(b, std::ios::binary);
    std::vector<char> x(64 << 10), y(64 << 10);
    while (f && g) {
        f.read(x.data(), std::streamsize(x.size())), g.read(y.data(), std::streamsize(y.size()));
        if (f.gcount() != g.gcount() || !std::equal(x.begin(), x.begin() + f.gcount(), y.begin())) return false;
    }
    return f.eof() && g.eof();
}

inline bool same_tree(const fs::path& a, const fs::path& b) {
    std::map<std::filesystem::path, uint64_t> x, y;
    if (!files_of(a, x) || !files_of(b, y) || x != y) return false;
    return std::all_of(x.begin(), x.end(), [&](const auto& f) { return same_file(a / f.first, b / f.first); });
}

// "2026-12-28 19-40-02": a copy this made, and no folder of the player's own
inline bool stamped(const std::string& s) {
    const std::string like = "0000-00-00 00-00-00";
    return s.size() == like.size() && std::equal(s.begin(), s.end(), like.begin(), [](char c, char l) { return l == '0' ? std::isdigit((unsigned char)c) != 0 : c == l; });
}

// The finished copies, oldest first
inline std::vector<fs::path> copies(const fs::path& backups) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::directory_iterator it(backups, ec), end; !ec && it != end; it.increment(ec))
        if (stamped(name_of(it->path()))) out.push_back(it->path());
    std::sort(out.begin(), out.end());
    return out;
}

// from as to, whole or not at all: under another name until every file is there and the same
inline std::string copy_whole(const fs::path& from, const fs::path& to) {
    const fs::path part = to.parent_path() / (name_of(to) + ".part");
    std::error_code ec;
    fs::remove_all(part, ec);
    fs::create_directories(to.parent_path(), ec);
    if (!ec) fs::copy(from, part, fs::copy_options::recursive, ec);
    std::string why = ec ? ec.message() : same_tree(from, part) ? std::string() : std::string("the copy is not the same");
    if (why.empty()) {
        fs::rename(part, to, ec);
        if (ec) why = ec.message();
    }
    if (!why.empty()) fs::remove_all(part, ec);
    return why;
}
}  // namespace save_detail

struct SaveCopy {
    bool made = false;
    std::string why;    // (why there is none, for the log; "": there was nothing to do)
};

/// A copy of local\save in backups, named by the time (stamp), when it differs from the newest one. The newest keep stay
inline SaveCopy back_up_saves(const std::filesystem::path& local, const std::filesystem::path& backups, const std::string& stamp, size_t keep = 15) {
    namespace fs = std::filesystem;
    std::map<std::filesystem::path, uint64_t> files;
    if (!save_detail::files_of(local / "save", files)) return {false, "the saves could not be read"};
    if (files.empty()) return {};
    // (a save the game was writing as it ended: whole again once the game has started, host/nn_fs.c)
    std::error_code ec;
    for (fs::directory_iterator it(local / "save-work", ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".journal") return {false, "the game has not finished writing one"};
    std::vector<fs::path> had = save_detail::copies(backups);
    if (!had.empty() && save_detail::same_tree(local / "save", had.back())) return {};
    if (!save_detail::stamped(stamp)) return {false, "no time to name it by"};
    ec.clear();
    if (fs::exists(backups / stamp, ec)) return {};
    if (std::string why = save_detail::copy_whole(local / "save", backups / stamp); !why.empty()) return {false, why};
    had = save_detail::copies(backups);
    // (never the one just made, though the console's clock may have gone back)
    size_t left = had.size();
    for (const fs::path& p : had) {
        if (left <= keep) break;
        if (p == backups / stamp) continue;
        fs::remove_all(p, ec);
        --left;
    }
    return {true, {}};
}

/// The newest copy put back as local\save when the app has no save of its own (it was uninstalled): its name, "" when none was
inline std::string restore_saves(const std::filesystem::path& local, const std::filesystem::path& backups) {
    namespace fs = std::filesystem;
    std::map<std::filesystem::path, uint64_t> files;
    if (!save_detail::files_of(local / "save", files) || !files.empty()) return {};
    std::vector<fs::path> had = save_detail::copies(backups);
    for (auto it = had.rbegin(); it != had.rend(); ++it) {
        if (!save_detail::files_of(*it, files) || files.empty()) continue;
        std::error_code ec;
        fs::remove_all(local / "save", ec);   // (folders with no file in them)
        if (save_detail::copy_whole(*it, local / "save").empty()) return save_detail::name_of(*it);
    }
    return {};
}

}  // namespace longshot_xbox
