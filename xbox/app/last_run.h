// How the game's last run ended, for the launcher's log. A game that the console ends for its memory, or that crashes in a driver,
// writes nothing more: what is left is this small file with its last status line, and the next start says so.
// Portable (no WinRT): xbox/app/test/test_app.cpp.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace longshot_xbox {

class LastRun {
public:
    explicit LastRun(std::filesystem::path file = {}) : file_(std::move(file)) {}
    void place(const std::filesystem::path& file) {
        std::lock_guard lk(m_);
        file_ = file;
    }
    // (free_mb: what is free in the app's own storage)
    void started(const std::string& version, uint64_t free_mb = 0) {
        std::lock_guard lk(m_);
        running_ = true, version_ = version, status_ = "none yet", free_mb_ = free_mb;
        write("running");
    }
    // (a status line of the game's, uwp_status.h)
    void status(const std::string& line) {
        std::lock_guard lk(m_);
        if (!running_) return;
        status_ = line;
        write("running");
    }
    // It crashed, and the app goes on for a moment: the console freezes it as it starts it again, which is no usual end then.
    // false: it was ending as it should already
    bool crashed() {
        std::lock_guard lk(m_);
        if (!running_) return false;
        write("crashed");
        running_ = false;
        return true;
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
    // The run before, once: `crashed` is false after one that ended as it should. paused: the console froze it first, which is how
    // the player's own closing looks, and also how the console closes a game after it saved a copy of it (crash_report.h console_copy_mb)
    struct Before {
        bool crashed = false;
        std::string version, status;
        bool paused = false;
        uint64_t free_mb = 0;   // (as it started; 0: not known)
    };
    Before before() {
        std::lock_guard lk(m_);
        if (running_ || file_.empty()) return {};
        std::string state, version, status, free;
        {
            std::ifstream f(file_, std::ios::binary);
            std::getline(f, state), std::getline(f, version), std::getline(f, status), std::getline(f, free);
        }
        std::error_code ec;
        std::filesystem::remove(file_, ec);
        const bool crashed = state == "running" || state == "crashed";
        if (!crashed && state != "suspended") return {};
        return {crashed, version, status, !crashed, std::strtoull(free.c_str(), nullptr, 10)};
    }

private:
    void write(const char* state) {
        if (file_.empty()) return;
        std::ofstream f(file_, std::ios::binary | std::ios::trunc);
        f << state << "\n" << version_ << "\n" << status_ << "\n" << free_mb_ << "\n";
    }
    std::mutex m_;
    std::filesystem::path file_;
    std::string version_, status_;
    uint64_t free_mb_ = 0;
    bool running_ = false;
};

// The app's memory through the game's last minute, twice a second, in a small file written over and over: the status line is up to a minute
// old, and a game the console closed for its memory in between says nothing of it (issues 37 and 38). What is written is kept when the
// app is ended, as the system holds it
class LastMinute {
public:
    struct Sample {
        std::string time;   // ("21:16:29")
        uint64_t used_mb = 0, own_mb = 0, code_mb = 0;
        uint64_t window_ms = 0;   // (since the window's thread last went round: the console may close an app whose window does not answer)
        uint64_t refused = 0, error = 0;   // (reads of the game's code, or memory for it, that failed since the start, and the last one's error)
    };
    static constexpr uint64_t kSlots = 120, kSlot = 64;
    explicit LastMinute(std::filesystem::path file = {}) : path_(std::move(file)) {}
    void place(const std::filesystem::path& file) {
        std::lock_guard lk(m_);
        path_ = file;
    }
    // A game starts: nothing of the one before is left
    void begin() {
        std::lock_guard lk(m_);
        n_ = 0;
        if (f_.is_open()) f_.close();
        f_.clear();
        if (!path_.empty()) f_.open(path_, std::ios::binary | std::ios::out | std::ios::trunc);
    }
    void add(const Sample& s) {
        std::lock_guard lk(m_);
        if (!f_.is_open()) return;
        char line[kSlot + 1];
        const int n = snprintf(line, sizeof line, "%llu %.8s %llu %llu %llu %llu %llu %llu", static_cast<unsigned long long>(n_ + 1), s.time.c_str(),
                               static_cast<unsigned long long>(s.used_mb), static_cast<unsigned long long>(s.own_mb),
                               static_cast<unsigned long long>(s.code_mb), static_cast<unsigned long long>(s.window_ms),
                               static_cast<unsigned long long>(s.refused), static_cast<unsigned long long>(s.error));
        if (n <= 0 || n >= int(kSlot)) return;
        std::fill(line + n, line + kSlot - 1, ' ');
        line[kSlot - 1] = '\n';
        f_.seekp(std::streamoff(n_ % kSlots * kSlot));
        f_.write(line, std::streamsize(kSlot));
        f_.flush();
        f_.clear();   // (a storage that is full: the next is tried all the same)
        ++n_;
    }
    // What the file holds, the oldest first
    std::vector<Sample> read() {
        std::lock_guard lk(m_);
        std::vector<std::pair<unsigned long long, Sample>> all;
        std::ifstream f(path_, std::ios::binary);
        for (std::string l; std::getline(f, l) && all.size() < kSlots;) {
            unsigned long long n = 0, used = 0, own = 0, code = 0, window = 0, refused = 0, error = 0;
            char time[9] = "";
            if (sscanf(l.c_str(), "%llu %8s %llu %llu %llu %llu %llu %llu", &n, time, &used, &own, &code, &window, &refused, &error) >= 5)
                all.push_back({n, {time, used, own, code, window, refused, error}});
        }
        std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<Sample> out;
        for (auto& [n, s] : all) out.push_back(std::move(s));
        return out;
    }

private:
    std::mutex m_;
    std::filesystem::path path_;
    std::ofstream f_;
    uint64_t n_ = 0;
};

// The launcher's own long work (Build, Optimise ROMFS, Precompile) that the app's end cut short. The console suspends a game the player leaves and
// may close it then (Microsoft's "System resources for UWP apps and games on Xbox"): the page came back empty, as if nothing had run
class LastWork {
public:
    enum class What { build, optimise, prepare };
    explicit LastWork(std::filesystem::path file = {}) : file_(std::move(file)) {}
    void place(const std::filesystem::path& file) {
        std::lock_guard lk(m_);
        file_ = file;
    }
    // While one of these is there, the work goes on
    class Going {
    public:
        Going(LastWork& w, What what) : w_(w) { w_.begin(what); }
        ~Going() { w_.end(); }
        Going(const Going&) = delete;

    private:
        LastWork& w_;
    };
    void suspended(bool on) {
        std::lock_guard lk(m_);
        if (running_) write(on ? "suspended" : "running");
    }
    // What to say of work cut short, once
    std::string before() {
        std::lock_guard lk(m_);
        if (running_ || file_.empty()) return {};
        std::string state, what;
        {
            std::ifstream f(file_, std::ios::binary);
            std::getline(f, state), std::getline(f, what);
        }
        std::error_code ec;
        std::filesystem::remove(file_, ec);
        const bool build = what == "build", prepare = what == "prepare";
        if ((!build && !prepare && what != "optimise") || (state != "running" && state != "suspended")) return {};
        std::string text = build ? "The last build was cut short: " : prepare ? "The last Precompile was cut short: " : "The last Optimise ROMFS was cut short: ";
        text += state == "suspended" ? "the console closed YeetShot while you were out of it. " : "YeetShot was closed or stopped while it worked. ";
        text += build ? "What it compiled is kept: press Build, and it goes on from there."
                : prepare ? "The shaders it made are kept: press Precompile, and it goes on from there."
                          : "Its copy is not whole: choose Optimise ROMFS again, which removes it first.";
        return text + " Keep YeetShot on the screen until it is done.";
    }

private:
    void begin(What what) {
        std::lock_guard lk(m_);
        running_ = true, what_ = what == What::build ? "build" : what == What::prepare ? "prepare" : "optimise";
        write("running");
    }
    void end() {
        std::lock_guard lk(m_);
        running_ = false;
        std::error_code ec;
        std::filesystem::remove(file_, ec);
    }
    void write(const char* state) {
        if (file_.empty()) return;
        std::ofstream f(file_, std::ios::binary | std::ios::trunc);
        f << state << "\n" << what_ << "\n";
    }
    std::mutex m_;
    std::filesystem::path file_;
    std::string what_;
    bool running_ = false;
};

}  // namespace longshot_xbox
