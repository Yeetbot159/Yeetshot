// How far a build on the console is, from the lines longshot-builder writes with --output json (builder/crates/build-core/
// src/report.rs): the bar and the words over it. Portable C++ (no WinRT), so a PC test checks it (xbox/app/test).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace longshot_xbox {

/// The text of `key` in one of the builder's lines, its JSON escapes undone (a path's \\, a quoted name); empty when it is not there
inline std::string json_text(const std::string& line, const char* key) {
    const std::string want = std::string("\"") + key + "\":";
    size_t at = line.find(want);
    if (at == std::string::npos) return {};
    at += want.size();
    while (at < line.size() && line[at] == ' ') ++at;   // (GitHub's answer has one)
    if (at >= line.size() || line[at] != '"') return {};
    std::string out;
    for (++at; at < line.size() && line[at] != '"'; ++at) {
        if (line[at] != '\\' || at + 1 >= line.size()) {
            out += line[at];
            continue;
        }
        const char c = line[++at];
        if (c != 'u') {
            out += c == 'n' || c == 'r' || c == 't' ? ' ' : c;   // (shown on one line)
            continue;
        }
        out += ' ';   // (\u: serde writes one for a control character alone, all else as UTF-8)
        at += 4;
    }
    return out;
}

/// A press that takes a second one soon after to count: for what cannot be taken back
struct Twice {
    /// Whether this press, at now (ms), is the second within window
    bool press(uint64_t now, uint64_t window) {
        const bool again = asked_ && now >= at_ && now - at_ <= window;
        asked_ = !again, at_ = now;
        return again;
    }

private:
    bool asked_ = false;
    uint64_t at_ = 0;
};

/// A bar as it is drawn, each frame: it glides to where the work is instead of jumping there at each line, and never goes back
struct MovingBar {
    /// Where to draw it at now (ms); target: how far the work is, 0 to 1, or under 0 for not known (the next work's bar starts anew)
    double at(double target, uint64_t now) {
        if (target < 0) return last_ = 0, shown_ = -1;
        if (shown_ < 0) shown_ = 0;
        const double dt = last_ && now > last_ ? double(now - last_) / 1000 : 0;
        last_ = now;
        if (target > shown_) shown_ += (target - shown_) * (1 - std::exp(-dt / 0.4));
        if (target - shown_ < 0.0002 && target > shown_) shown_ = target;
        return shown_;
    }

private:
    double shown_ = -1;
    uint64_t last_ = 0;
};

/// "about 18 min left", of seconds
inline std::string time_left(unsigned s) {
    if (s >= 3600) return "about " + std::to_string(s / 3600) + " h " + std::to_string(s % 3600 / 60) + " min left";
    return s > 60 ? "about " + std::to_string((s + 59) / 60) + " min left" : "about a minute left";
}

struct BuildProgress {
    double fraction = -1;       // of the whole build as last said, 0 to 1; under 0: nothing said yet
    unsigned seconds_left = 0;  // the builder's estimate as last said; 0: none yet
    unsigned files_done = 0, files = 0;
    bool left_behind = false;   // a linker that could not be stopped is still there, with memory the game needs (issue 47)

    /// A line of the builder's, read at now (ms). The bar never goes back: the builder's estimate does when a step takes longer
    /// than it thought
    void line(const std::string& s, uint64_t now) {
        if (!began_) began_ = now;
        heard_ = now;
        const std::string type = json_text(s, "type");
        if (type == "build_progress" || type == "done") said_ = now;
        double v = 0;
        if (type == "build_progress") {
            forecast_ = true;
            if (number(s, "fraction", v)) reach(v);
            if (number(s, "seconds", v)) seconds_left = v > 0 && v < 1e6 ? unsigned(v) : 0;
        } else if (type == "progress") {
            if (!forecast_ && number(s, "overall", v)) reach(v);   // (the shares of an usual build: until the forecast)
        } else if (type == "unit") {
            if (json_text(s, "result") != "failed") files_done++;
        } else if (type == "stage") {
            try_ = 0, step_.clear();   // (the link is over)
        } else if (type == "log") {
            again(json_text(s, "text"), now), step(json_text(s, "text"));
        } else if (type == "compile_plan") {
            if (number(s, "total", v) && v > 0 && v < 1e6) files = unsigned(v);
        } else if (type == "done") {
            fraction = 1, seconds_left = 0;
        }
    }

    /// How far it is at now: between two lines (a file, or the link, can take minutes) it goes on, at the pace the time left
    /// says at first and ever slower: the time left is a guess, and one too short stood at 99% for the ten minutes it was wrong by
    double reached(uint64_t now) const {
        if (fraction < 0 || fraction >= 1 || !seconds_left) return fraction;
        return (std::max)(fraction, (std::min)(0.99, 1 - (1 - fraction) / (1 + since(said_, now) / seconds_left)));
    }

    /// "about 18 min left", counting down between the builder's lines, and "taking longer than expected" once it has run out; empty
    /// before the builder says anything, and once it is done
    std::string left(uint64_t now) const {
        if (fraction < 0 || fraction >= 1) return {};
        if (!seconds_left) return "working out the time left";
        if (since(said_, now) > seconds_left + 30.0) return "taking longer than expected";
        return time_left(unsigned((std::max)(0.0, double(seconds_left) - since(said_, now))));
    }

    /// "42.3%  |  312 of 623 files  |  12 min so far  |  about 18 min left"; empty while nothing is known
    std::string words(uint64_t now) const {
        if (fraction < 0) return {};
        char share[16];
        std::snprintf(share, sizeof share, "%.1f%%", std::floor(reached(now) * 1000) / 10);
        std::string s = share;
        if (files) s += "  |  " + std::to_string((std::min)(files_done, files)) + " of " + std::to_string(files) + " files";
        if (const unsigned minutes = unsigned(since(began_, now) / 60)) s += "  |  " + std::to_string(minutes) + " min so far";
        const std::string l = left(now);
        if (!l.empty()) s += "  |  " + l;
        if (const unsigned quiet = unsigned(since(heard_, now) / 60); quiet >= kQuietMinutes && fraction < 1)
            s += "  |  no news for " + std::to_string(quiet) + " min";
        // (the bar hardly moves meanwhile: a player took one of these waits for a hang and restarted the console, issue 41)
        if (try_ && fraction < 1) {
            const uint64_t to_go = next_at_ > now ? (next_at_ - now + 999) / 1000 : 0;
            s += to_go ? "  |  the console refused a file: try " + std::to_string(try_) + " in " + std::to_string(to_go) + " s"
                       : "  |  " + (step_.empty() ? "try " + std::to_string(try_) + " is running" : step_ + " (try " + std::to_string(try_) + ")");
        } else if (!step_.empty() && fraction < 1) {
            s += "  |  " + step_;
        }
        return s;
    }

    /// The console suspended the app for `ms` (the player left it) and the build stood still: none of it is the build's time
    void paused(uint64_t ms) {
        for (uint64_t* t : {&began_, &said_, &heard_, &next_at_})
            if (*t) *t += ms;
    }

    /// Minutes with no line of the builder's before the words say so: a file of a Series S's build takes up to 36 s, the link 5 min
    static constexpr unsigned kQuietMinutes = 7;

private:
    bool forecast_ = false;
    uint64_t began_ = 0, said_ = 0, heard_ = 0;   // (ms: the first line read, the last that said how far, the last of any kind)

    unsigned try_ = 0;        // (the link's next try, or the one that runs; 0: the first)
    uint64_t next_at_ = 0;    // (when it begins)

    /// A line of the builder's log: the link's wait for its next try (builder/crates/build-compile/src/link.rs, "linking again in 20 s, try 3")
    void again(const std::string& text, uint64_t now) {
        const size_t at = text.find("linking again in ");
        unsigned s = 0, n = 0;
        if (at != std::string::npos && std::sscanf(text.c_str() + at, "linking again in %u s, try %u", &s, &n) == 2 && s <= 3600)
            try_ = n, next_at_ = now + s * 1000ull, step_.clear();
    }

    std::string step_;   // (what the link does now, in words: minutes each on a USB drive, and the bar hardly moves)

    /// A line of the builder's log: the link's own steps (link.rs, "the game's files into one for the linker: 340 of 1240 MB")
    void step(const std::string& text) {
        const char* const copying = "the game's files into one for the linker: ";
        if (const size_t at = text.find(copying); at != std::string::npos) {
            const size_t from = at + std::char_traits<char>::length(copying);
            step_ = "joining the files: " + text.substr(from, text.find(')', from) - from);
        } else if (text.find("the drive writes the last of it") != std::string::npos) {
            step_ = "joining the files: the drive writes the last of it";
        } else if (text.find("(the linker runs)") != std::string::npos) {
            step_ = "the linker is running";
        } else if (const size_t at = text.find("(the linker runs: "); at != std::string::npos) {
            // (each minute, "(the linker runs: 12 min, it works)": a player could not tell a slow drive's from one that hangs, issue 43)
            const size_t from = at + 18;
            step_ = "the linker is running: " + text.substr(from, text.find(')', from) - from);
        } else if (const size_t at = text.find("(reading your game files takes longer than usual: "); at != std::string::npos) {
            step_ = text.substr(at + 1, text.find(')', at) - at - 1);   // (a Series S stood here for 20 minutes, issue 43)
        } else if (text.find("(a stopped linker is still there") != std::string::npos) {
            left_behind = true;
        }
    }

    static double since(uint64_t then, uint64_t now) { return then && now > then ? double(now - then) / 1000 : 0; }

    void reach(double v) {
        if (v >= 0 && v <= 1) fraction = (std::max)(fraction, (std::min)(v, 0.99));   // (all of it: the builder's "done" alone)
    }
    static bool number(const std::string& s, const char* key, double& out) {
        const std::string want = std::string("\"") + key + "\":";
        const size_t at = s.find(want);
        if (at == std::string::npos) return false;
        const char* from = s.c_str() + at + want.size();
        char* end = nullptr;
        out = std::strtod(from, &end);
        return end != from;
    }
};

}  // namespace longshot_xbox
