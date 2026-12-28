// How the game's last run ended, for the launcher's log. A game that the console ends for its memory, or that crashes in a driver,
// writes nothing more: what is left is this small file with its last status line, and the next start says so.
// Portable (no WinRT): xbox/app/test/test_app.cpp.
#pragma once
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>

namespace longshot_xbox {

class LastRun {
public:
    explicit LastRun(std::filesystem::path file = {}) : file_(std::move(file)) {}
    void place(const std::filesystem::path& file) {
        std::lock_guard lk(m_);
        file_ = file;
    }
    void started(const std::string& version) {
        std::lock_guard lk(m_);
        running_ = true, version_ = version, status_ = "none yet";
        write("running");
    }
    // (a status line of the game's, uwp_status.h)
    void status(const std::string& line) {
        std::lock_guard lk(m_);
        if (!running_) return;
        status_ = line;
        write("running");
    }
    // The console freezes the app before it closes it, for the player too: an end from there on is a usual one
    void suspended(bool on) {
        std::lock_guard lk(m_);
        if (running_) write(on ? "suspended" : "running");
    }
    void ended() {
        std::lock_guard lk(m_);
        running_ = false;
        std::error_code ec;
        std::filesystem::remove(file_, ec);
    }
    // What to say of the run before, once: nothing after one that ended as it should
    std::string before() {
        std::lock_guard lk(m_);
        if (running_ || file_.empty()) return {};
        std::string state, version, status;
        {
            std::ifstream f(file_, std::ios::binary);
            std::getline(f, state), std::getline(f, version), std::getline(f, status);
        }
        std::error_code ec;
        std::filesystem::remove(file_, ec);
        if (state != "running") return {};
        return "The last game (app " + version + ") stopped without being closed: a crash, or the console ended it. Its last status: " +
               status + ". Send longshot_log.txt (longshot_log_previous.txt once you have pressed Play again) with this file.";
    }

private:
    void write(const char* state) {
        if (file_.empty()) return;
        std::ofstream f(file_, std::ios::binary | std::ios::trunc);
        f << state << "\n" << version_ << "\n" << status_ << "\n";
    }
    std::mutex m_;
    std::filesystem::path file_;
    std::string version_, status_;
    bool running_ = false;
};

}  // namespace longshot_xbox
