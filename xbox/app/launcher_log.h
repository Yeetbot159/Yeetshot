// launcher.log: what the app said, for a report. Each file it goes to gets a line that says which app, console and time it is
// when the app first writes there, each line its time of day, and a file past kMost is kept once as launcher_previous.log.
// Portable (no WinRT): xbox/app/test/test_app.cpp.
#pragma once
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>

namespace longshot_xbox {

inline std::string clock_text(const std::tm& t, bool date) {
    char b[40];
    std::strftime(b, sizeof b, date ? "%Y-%m-%d %H:%M:%S" : "%H:%M:%S", &t);
    return b;
}

class LauncherLog {
public:
    static constexpr std::uintmax_t kMost = 2u << 20;

    // (a lock of its own: a slow USB drive holds up the threads that write, not the window that draws)
    void add(const std::filesystem::path& file, const std::string& text, const std::string& about, const std::tm& now) {
        namespace fs = std::filesystem;
        std::lock_guard lk(m_);
        std::error_code ec;
        const bool first = started_.insert(file).second;
        if (first) {
            fs::create_directories(file.parent_path(), ec);
            const auto size = fs::file_size(file, ec);
            if (!ec && size > kMost) fs::rename(file, file.parent_path() / "launcher_previous.log", ec);   // (over the one before)
        }
        std::ofstream out(file, std::ios::app);
        if (!out) {
            if (first) started_.erase(file);
            return;
        }
        if (first) out << "\n==== " << about << ", " << clock_text(now, true) << " ====\n";
        out << clock_text(now, false) << "  " << text << "\n";
    }

private:
    std::mutex m_;
    std::set<std::filesystem::path> started_;
};

}  // namespace longshot_xbox
