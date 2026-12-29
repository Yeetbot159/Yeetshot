// (longshot) What ends the app with no word of it: a C++ exception that meets a noexcept function (a destructor among them), and
// abort(), which the C++ runtime's std::terminate and a library's own check end in. Neither reaches an exception handler
// (Windows ends the process inside abort), so the log just stopped, as a player's did (issue 33). Here both say what it was first,
// with the memory in use and the calls that led there, and the log is written out. A plain exception nothing catches does reach
// the host's crash report (host/mkw_glue.c report_crash).
// For the renderer (d3d_api.cpp) and the launcher (xbox/app/launcher.cpp), each of which has a C++ runtime of its own.
// No Direct3D here: tests/test_d3d12_ends.py runs it.
#pragma once
#include "../vk/cxx_escape.h"   // (classify)

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <thread>

namespace d3d::ends {

struct Hooks {
    void (*say)(const char* line) = nullptr;            // (a line, on disk when it returns)
    void (*out_of_memory)(const char* what) = nullptr;  // (the player's notice, waited for; null: none)
    void (*more)() = nullptr;                           // (what else is known: the memory, the calls)
    void (*last)() = nullptr;                           // (all is said: the console's app starts itself again here)
};
inline Hooks hooks;

/// Whether this thread is the one that says it. Another that ends meanwhile waits for it, else it would end the app before the line
/// is written; the one that says it goes on when it comes by again (std::terminate's own abort)
inline bool first_to_say() {
    static std::atomic<bool> taken{false};
    static thread_local bool mine = false;
    if (mine) return false;
    if (!taken.exchange(true)) return mine = true;
    std::this_thread::sleep_for(std::chrono::seconds(5));
    return false;
}

/// The line and what else is known; none: what is said when no exception is under way
inline void say_all(const char* none) noexcept {
    char line[512];
    bool memory = false;
    try {
        if (const std::exception_ptr e = std::current_exception()) std::rethrow_exception(e);
        std::snprintf(line, sizeof line, "FATAL: %s", none);
    } catch (const std::exception& e) {
        const auto s = mkwvk::cxx_escape::classify(e);
        memory = s.kind == mkwvk::cxx_escape::Kind::memory;
        std::snprintf(line, sizeof line, "FATAL: a C++ exception nothing could catch: %s: %s", s.type, e.what() ? e.what() : "");
    } catch (...) {
        std::snprintf(line, sizeof line, "FATAL: a C++ exception nothing could catch, not one of the standard's");
    }
    if (hooks.say) hooks.say(line);
    if (hooks.more) hooks.more();
    if (memory && hooks.out_of_memory) hooks.out_of_memory("the renderer's C++ allocations");
    if (hooks.last) hooks.last();
}

/// std::terminate's (Microsoft's runtime keeps one a thread; the threads without it come to aborted all the same)
[[noreturn]] inline void nothing_caught() noexcept {
    if (first_to_say()) say_all("std::terminate, with no C++ exception");
    std::abort();
}
/// SIGABRT's: the app ends as it returns
inline void aborted(int) {
    if (first_to_say()) say_all("abort(): a check of a library's or of the C runtime's own failed");
}

}  // namespace d3d::ends
