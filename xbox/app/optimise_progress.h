// How far Optimise ROMFS is, over all its steps, and how long the game's start has taken: the bar and the words over it.
// Portable C++ (no WinRT), so a PC test checks it (xbox/app/test).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace longshot_xbox {

struct OptimiseProgress {
    enum Step { copy, downscale, mips, heaps, models, sizes, kSteps };
    double fraction = -1;   // of all the steps, 0 to 1; under 0: not started

    void begin(Step s) {
        step_ = s, done_ = total_ = 0;
        reach(0);
    }
    /// The copy's bytes
    void bytes(uint64_t done, uint64_t total) {
        done_ = (std::min)(done, total), total_ = total;
        if (total) reach(double(done_) / double(total));
    }
    /// A line of an optimiser's (scripts/romfs-optimise/console_progress.py): true for one that says how far it is, for the bar and
    /// not for the messages
    bool line(const std::string& s) {
        static const std::string head = "progress: ";
        if (s.compare(0, head.size(), head) != 0) return false;
        const char* at = s.c_str() + head.size();
        char* end = nullptr;
        const unsigned long long done = std::strtoull(at, &end, 10);
        if (end == at || *end != '/') return false;
        at = end + 1;
        const unsigned long long total = std::strtoull(at, &end, 10);
        if (end == at) return false;
        bytes(done, total);
        return true;
    }

    /// "31%  |  step 1 of 6  |  4.1 of 15.8 GB", "62%  |  step 3 of 6  |  1200 of 20227 files"; empty before it starts
    std::string words() const {
        if (fraction < 0) return {};
        char at[96] = "";
        if (total_ && step_ == copy)
            std::snprintf(at, sizeof at, "  |  %.1f of %.1f GB", double(done_) / (1ull << 30), double(total_) / (1ull << 30));
        else if (total_)
            std::snprintf(at, sizeof at, "  |  %llu of %llu files", (unsigned long long)done_, (unsigned long long)total_);
        return std::to_string(int(fraction * 100)) + "%  |  step " + std::to_string(int(step_) + 1) + " of " + std::to_string(int(kSteps)) + at;
    }

private:
    Step step_ = copy;
    uint64_t done_ = 0, total_ = 0;

    // (each step's end in the bar. Not measured on a console: the copy reads and writes the drive, the mips and the models are
    // unpacked and packed again on one thread. No time left is said, as it would rest on these)
    void reach(double part) {
        static const double end[kSteps] = {0.20, 0.30, 0.65, 0.66, 0.98, 1.0};
        const double from = step_ == copy ? 0 : end[step_ - 1];
        fraction = (std::max)(fraction, from + (end[step_] - from) * part);
    }
};

/// A line of the packaged Python's own that is no optimiser's message: in an app's container it cannot follow its own path to the drive
/// ("Failed to find real location of S:\...\python.exe"), says so at each start, and works
inline bool python_noise(const std::string& line) { return line.find("Failed to find real location of") != std::string::npos; }

/// The game's start as the status line says it, until its first picture: "Starting the game  |  2 min 05 s". Nothing knows how long a
/// start takes, so no share of it
inline std::string start_words(uint64_t seconds) {
    char s[64];
    if (seconds < 60)
        std::snprintf(s, sizeof s, "Starting the game  |  %u s", unsigned(seconds));
    else
        std::snprintf(s, sizeof s, "Starting the game  |  %llu min %02u s", (unsigned long long)(seconds / 60), unsigned(seconds % 60));
    return s;
}

/// Whether a line of the game's says that no picture will come (host/uwp/display_uwp.c): the bar stops then
inline bool start_failed(const std::string& line) {
    return line.find("renderer did not start") != std::string::npos || line.find("device lost") != std::string::npos;
}

/// Whether the launcher's page takes the window back from the game (it runs, failed: start_failed said so, its picture is up): the
/// picture stands still for good then, and what the player can do is said on the page under it
inline bool page_takes_over(bool playing, bool failed, bool picture_up) { return playing && failed && picture_up; }

/// Whether a press of the Menu button (Escape on a keyboard) closes the app: the game runs with no picture to come, and the page that says so is
/// shown. Every button did nothing there, and the page looked frozen (issue 31). Not A: it is pressed through what people say
inline bool closes_lost_game(unsigned vk, bool playing, bool failed, bool picture_up) {
    return (vk == 0xCF || vk == 0x1B) && playing && failed && !picture_up;
}

}  // namespace longshot_xbox
