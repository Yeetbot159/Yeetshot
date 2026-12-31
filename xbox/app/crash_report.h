// What is said of a game that crashed, and the file kept of it: <drive>\Longshot\crash_reports\crash_<date>_<time>.txt, one file to
// send with the last lines of both logs in it, as longshot_log.txt itself is gone two starts later.
// Portable (no WinRT): xbox/app/test/test_app.cpp.
#pragma once
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "last_run.h"

namespace longshot_xbox {

struct CrashSaid {
    enum class Why { memory, driver, error, unknown } why = Why::unknown;
    std::string what, advice;   // (for the player)
    std::string line;           // (the log's own that says it, or "")
};

// The file's last `most` bytes, from a line's start on; "" of a file that is not there
inline std::string last_lines(const std::filesystem::path& file, std::uintmax_t most) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec) return {};
    std::ifstream f(file, std::ios::binary);
    if (size > most) f.seekg(std::streamoff(size - most));
    std::string text(size_t((std::min)(size, most)), '\0');
    f.read(text.data(), std::streamsize(text.size()));
    text.resize(size_t(std::max<std::streamsize>(f.gcount(), 0)));
    if (size > most)
        if (const size_t cut = text.find('\n'); cut != std::string::npos) text.erase(0, cut + 1);
    return text;
}

// The launcher's log of the last game alone: earlier crashes are in the same file
inline std::string last_game_of(const std::string& launcher_log) {
    const size_t at = launcher_log.rfind("The game module loads:");
    return at == std::string::npos ? std::string() : launcher_log.substr(at);
}

inline CrashSaid what_crashed(const std::string& game_log, const std::string& launcher_log) {
    std::vector<std::string> lines;
    const std::string all = game_log + "\n" + last_game_of(launcher_log);
    for (size_t at = 0; at < all.size();) {
        const size_t end = (std::min)(all.find('\n', at), all.size());
        std::string l = all.substr(at, end - at);
        if (l.rfind("[hos ", 0) == 0)
            if (const size_t tag = l.find("] "); tag != std::string::npos) l.erase(0, tag + 2);
        for (char& c : l)
            if (static_cast<unsigned char>(c) < 32) c = ' ';
        while (!l.empty() && l.back() == ' ') l.pop_back();
        if (l.size() > 220) l = l.substr(0, 217) + "...";
        if (!l.empty()) lines.push_back(std::move(l));
        at = end + 1;
    }
    const auto has = [](const std::string& l, const char* s) { return l.find(s) != std::string::npos; };
    // (the last three: host/mkw_glue.c's of an allocation or a page refused for good, the second also the renderer's)
    const auto memory = [&](const std::string& l) {
        return has(l, "bad_alloc") || has(l, "out of memory") || has(l, "Out of memory") || has(l, "no memory for the renderer") ||
               has(l, "still refused after 5 s") || has(l, "refused for 5 s") || has(l, "failed (error 1455)");
    };
    CrashSaid said;
    using Why = CrashSaid::Why;
    // (a driver that stopped is why what comes after it fails)
    for (const std::string& l : lines)
        if (has(l, "device lost:")) {
            said.why = Why::driver, said.line = l;
            break;
        }
    for (size_t i = lines.size(); said.why == Why::unknown && i-- > 0;)
        if (has(lines[i], "CRASH: exception") || has(lines[i], "FATAL:")) said.why = memory(lines[i]) ? Why::memory : Why::error, said.line = lines[i];
    // (host/mkw_glue.c: a thread whose stack ran out has no room for a report of its own. Of late alone: one may have been handled)
    for (size_t i = lines.size(), n = 0; said.why == Why::unknown && i-- > 0 && n < 200; n++)
        if (has(lines[i], "a thread's stack ran out")) said.why = Why::error, said.line = lines[i];
    // (memory refused just before it is the likelier reason, and says more than the address it crashed at)
    if (said.why == Why::unknown || said.why == Why::error)
        for (size_t i = lines.size(), n = 0; i-- > 0 && n < 60; n++)
            if (memory(lines[i])) {
                said.why = Why::memory, said.line = lines[i];
                break;
            }
    switch (said.why) {
    case Why::memory:
        said.what = "YeetShot ran out of memory.";
        said.advice = "Choose Precompile before you play: shaders that are made already take no memory while the game loads. A lower output "
                      "resolution on the Graphics tab helps too.";
        break;
    case Why::driver:
        said.what = "The console's graphics driver stopped.";
        said.advice = "Start the game again. Where the log names what the driver stopped in, the next start leaves that out.";
        break;
    case Why::error:
        said.what = "An error in the program ended the game.";
        said.advice = "Start the game again. If it happens at the same place, send the report.";
        break;
    case Why::unknown:
        said.what = "The game stopped without a word. Most often the console closed it, for its memory or from the console's own menu.";
        said.advice = "Start the game again. If it happens at the same place, send the report.";
        break;
    }
    return said;
}

// Why a game that said nothing ended, when its memory says it: in its last three seconds it was within 64 MB of what the console
// allows (allowed_mb, 0: not known)
inline void judge_memory(CrashSaid& said, const std::vector<LastMinute::Sample>& last, uint64_t allowed_mb) {
    if (said.why != CrashSaid::Why::unknown || !allowed_mb) return;
    uint64_t most = 0;
    for (size_t i = last.size(), n = 0; i-- > 0 && n < 6; n++) most = (std::max)(most, last[i].used_mb);
    if (most + 64 < allowed_mb) return;
    said.why = CrashSaid::Why::memory;
    said.what = "The game's memory was full, and it stopped without a word: most likely the console closed it for that.";
    said.advice = "Start the game again and load your last save. A lower output resolution on the Graphics tab leaves more memory free.";
    said.line = std::to_string(most) + " of " + std::to_string(allowed_mb) + " MB were in use in its last seconds";
}

// Less than this free in the app's own storage, where the saves are, is said at Play: two such copies' room
inline constexpr uint64_t kSavesRoomMb = 10u << 10;

// How much of the app's own storage went while the game ran, when that is a copy of its memory; else 0. The console saves such a copy of
// a game that crashed or that it closes for a reason of its own, then freezes it and ends it: three such ends in issues 39 and 40 took
// 4.4, 4.7 and 5.1 GB for games of 4,351, 4,680 and 5,091 MB, and looked like the player's own closing. (used_mb: the game's at its end)
inline uint64_t console_copy_mb(uint64_t free_before, uint64_t free_now, uint64_t used_mb) {
    if (!free_before || free_now >= free_before || used_mb < 1024) return 0;
    const uint64_t lost = free_before - free_now;
    return lost >= used_mb * 3 / 4 && lost <= used_mb * 5 / 4 + 256 ? lost : 0;
}

// "4680" of a status line's "4680 MB in use"
inline uint64_t status_mb(const std::string& status) {
    size_t at = status.find(" MB in use");
    if (at == std::string::npos) return 0;
    const size_t end = at;
    while (at && status[at - 1] >= '0' && status[at - 1] <= '9') --at;
    return at < end ? std::strtoull(status.c_str() + at, nullptr, 10) : 0;
}

inline std::string gb_text(uint64_t mb) {
    char b[32];
    snprintf(b, sizeof b, "%.1f GB", double(mb) / 1024);
    return b;
}

struct RunEnd {
    bool crashed = false;
    uint64_t copy_mb = 0;   // (what the console's copy of it took of the app's own storage, or 0)
};
// How the run before ended. Where the player closed it, gpu_diary goes (gpu/d3d12/d3d_crumbs.h's GpuDiary): a game in the background may
// get no graphics processor for a while, and the next start took the program that stood still then for one that hangs, and left it out
inline RunEnd run_end(const LastRun::Before& run, uint64_t free_now_mb, const std::vector<LastMinute::Sample>& memory, const std::filesystem::path& gpu_diary) {
    RunEnd end;
    if (!run.crashed && !run.paused) return end;
    end.copy_mb = console_copy_mb(run.free_mb, free_now_mb, memory.empty() ? status_mb(run.status) : memory.back().used_mb);
    end.crashed = run.crashed || end.copy_mb;
    std::error_code ec;
    if (!end.crashed) std::filesystem::remove(gpu_diary, ec);
    return end;
}

// A game that said nothing, whose memory was not full, and that stood still for its last seconds: the console holds a program that crashed
// still while it saves the dump. Three ends of a Series X did so, 5 s each at some 4,550 of 5,120 MB (issue 42); a memory that is full
// ends in the same way, and is judged before
inline void judge_frozen(CrashSaid& said, const std::vector<LastMinute::Sample>& last) {
    if (said.why != CrashSaid::Why::unknown || last.size() < 2 || last.back().window_ms < 3000) return;
    said.what = "The game stood still for its last seconds and then stopped without a word, its memory not full. A console does that to a program that "
                "crashed, while it saves a crash dump.";
    said.advice = "Start the game again. If it happens at the same place, send the report. The console's Dev Portal may list the dump under Crash data: "
                  "never post it, YeetShot's crash_dump.py reads the reason out of it.";
}

// A game that said nothing, and that the console kept a copy of
inline void judge_copy(CrashSaid& said, uint64_t copy_mb) {
    if (said.why != CrashSaid::Why::unknown || !copy_mb) return;
    said.what = "The console closed the game, and " + gb_text(copy_mb) + " of its own storage went with it: most likely a crash dump, a copy of the game's memory.";
    said.advice = "Start the game again and load your last save. If it happens at the same place, send the report.";
}

// The longest time in the game's last minute with nothing of the app running, from 5 s on: "Nothing ran for 21 s, from 10:28:47 to
// 10:29:08"; "" when there was none
inline std::string stood_still(const std::vector<LastMinute::Sample>& last) {
    const auto seconds = [](const std::string& t) {
        int h = 0, m = 0, s = 0;
        return sscanf(t.c_str(), "%d:%d:%d", &h, &m, &s) == 3 ? h * 3600 + m * 60 + s : -1;
    };
    int most = 4;
    std::string text;
    for (size_t i = 1; i < last.size(); ++i) {
        const int a = seconds(last[i - 1].time), b = seconds(last[i].time);
        if (a < 0 || b < 0) continue;
        const int gap = (b - a + 86400) % 86400;   // (over midnight too)
        if (gap <= most || gap > 43200) continue;
        most = gap;
        text = "Nothing ran for " + std::to_string(gap) + " s, from " + last[i - 1].time + " to " + last[i].time;
    }
    return text;
}

// "4640, 4655, 5071 MB": every other of the last ten seconds' samples, for the launcher's log
inline std::string last_seconds(const std::vector<LastMinute::Sample>& last) {
    std::string text;
    const size_t from = last.size() > 20 ? last.size() - 20 : 0;
    for (size_t i = from; i < last.size(); ++i)
        if ((last.size() - 1 - i) % 2 == 0) text += (text.empty() ? "" : ", ") + std::to_string(last[i].used_mb);
    return text.empty() ? text : text + " MB";
}

// The report, and the oldest of more than ten taken away. "" when it could not be written
inline std::filesystem::path save_crash_report(const std::filesystem::path& folder, const std::tm& now, const CrashSaid& said, const std::string& about,
                                               const std::string& version, const std::string& status, const std::string& game_log,
                                               const std::string& launcher_log, const std::vector<LastMinute::Sample>& memory = {},
                                               const std::string& gpu = {}) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(folder, ec);
    // (not strftime: Microsoft's ends the program at a date that is none)
    char name[96], when[96];
    snprintf(name, sizeof name, "crash_%04d-%02d-%02d_%02d-%02d-%02d.txt", now.tm_year + 1900, now.tm_mon + 1, now.tm_mday, now.tm_hour, now.tm_min, now.tm_sec);
    snprintf(when, sizeof when, "%04d-%02d-%02d %02d:%02d:%02d", now.tm_year + 1900, now.tm_mon + 1, now.tm_mday, now.tm_hour, now.tm_min, now.tm_sec);
    const fs::path file = folder / name;
    {
        std::ofstream f(file, std::ios::binary | std::ios::trunc);
        f << "YeetShot crash report, written " << when << "\n\nWhat happened: " << said.what << "\n";
        if (!said.line.empty()) f << "The log says: " << said.line << "\n";
        f << "The game ran with: " << version << "\nIts last status: " << status << "\nThis app: " << about << "\n";
        if (!memory.empty()) {
            if (const std::string still = stood_still(memory); !still.empty()) f << still << "\n";
            if (const LastMinute::Sample& s = memory.back(); s.refused)
                f << "The game's code could not be read, or had no memory, " << s.refused << " times, the last with error " << s.error << "\n";
            f << "\n==== Its memory to the end, twice a second (MB in use, by the app's own count, the game's code in it; ms since the window answered) ====\n";
            for (const LastMinute::Sample& s : memory) f << s.time << "  " << s.used_mb << "  " << s.own_mb << "  " << s.code_mb << "  " << s.window_ms << "\n";
        }
        // (gpu/d3d12/d3d_crumbs.h's GpuDiary)
        if (!gpu.empty()) f << "\n==== What the graphics processor did last ====\n" << gpu.substr(0, gpu.find("\n\n")) << "\n";
        f << "\n==== The game's log, its last lines (longshot_log.txt) ====\n" << (game_log.empty() ? "(there is none)\n" : game_log)
          << "\n==== The launcher's log, its last lines (launcher.log) ====\n" << (launcher_log.empty() ? "(there is none)\n" : launcher_log);
        f.flush();
        if (!f) return {};
    }
    std::vector<fs::path> kept;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string n = it->path().filename().string();
        if (n.rfind("crash_", 0) == 0 && it->path().extension() == ".txt" && it->path().filename() != file.filename()) kept.push_back(it->path());
    }
    std::sort(kept.begin(), kept.end());   // (their names are their times; the one just written stays, whatever the console's clock says)
    for (size_t i = 0; i + 9 < kept.size(); ++i) fs::remove(kept[i], ec);
    return file;
}

}  // namespace longshot_xbox
