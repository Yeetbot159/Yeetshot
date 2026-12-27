// How far a build on the console is, from the lines longshot-builder writes with --output json (builder/crates/build-core/
// src/report.rs): the bar and the words over it. Portable C++ (no WinRT), so a PC test checks it (xbox/app/test).
#pragma once
#include <algorithm>
#include <cstdlib>
#include <string>

namespace longshot_xbox {

/// The text of `key` in one of the builder's lines, its JSON escapes undone (a path's \\, a quoted name); empty when it is not there
inline std::string json_text(const std::string& line, const char* key) {
    const std::string want = std::string("\"") + key + "\":\"";
    size_t at = line.find(want);
    if (at == std::string::npos) return {};
    std::string out;
    for (at += want.size(); at < line.size() && line[at] != '"'; ++at) {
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

struct BuildProgress {
    double fraction = -1;       // of the whole build, 0 to 1; under 0: nothing said yet
    unsigned seconds_left = 0;  // the builder's estimate; 0: none yet
    unsigned files_done = 0, files = 0;

    /// A line of the builder's. The bar never goes back: the builder's estimate does when a step takes longer than it thought
    void line(const std::string& s) {
        const std::string type = json_text(s, "type");
        double v = 0;
        if (type == "build_progress") {
            forecast_ = true;
            if (number(s, "fraction", v)) reach(v);
            if (number(s, "seconds", v)) seconds_left = v > 0 && v < 1e6 ? unsigned(v) : 0;
        } else if (type == "progress") {
            if (!forecast_ && number(s, "overall", v)) reach(v);   // (the shares of an usual build: until the forecast)
        } else if (type == "unit") {
            if (json_text(s, "result") != "failed") files_done++;
        } else if (type == "compile_plan") {
            if (number(s, "total", v) && v > 0 && v < 1e6) files = unsigned(v);
        } else if (type == "done") {
            fraction = 1, seconds_left = 0;
        }
    }

    /// "42%  |  312 of 623 files  |  about 18 min left"; empty while nothing is known
    std::string words() const {
        if (fraction < 0) return {};
        std::string s = std::to_string(int(fraction * 100)) + "%";
        if (files) s += "  |  " + std::to_string((std::min)(files_done, files)) + " of " + std::to_string(files) + " files";
        if (seconds_left >= 3600) {
            s += "  |  about " + std::to_string(seconds_left / 3600) + " h " + std::to_string(seconds_left % 3600 / 60) + " min left";
        } else if (seconds_left) {
            s += "  |  about " + std::to_string((seconds_left + 59) / 60) + " min left";
        }
        return s;
    }

private:
    bool forecast_ = false;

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
