// Authored SDL and thread stubs. Production startup code is extracted by the
// driver; no SDL library, OS window, renderer, game, or real thread is started.
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <stdexcept>
#include <string>
#include <vector>
#include "../host/launcher_startup.h"

#define HOS_APP_ID "authored.app"
#define HOS_GAME_TITLE "authored window"
static const char* hos_game_title(const char* fallback) { return fallback; } // (host/hos_paths.h: no game folder here)
using HANDLE = void*;
using DWORD = unsigned;
#define WINAPI
#define STACK_SIZE_PARAM_IS_A_RESERVATION 0x00010000
constexpr int TRUE = 1, FALSE = 0;
constexpr unsigned INFINITE = ~0u, WAIT_OBJECT_0 = 0;
constexpr unsigned HOS_SDL_VIDEO = 1, HOS_SDL_EVENTS = 2;
struct HosSdlEvent {};
struct ProcessExit { int code; };
static int sdl_ready, start_asked, visible_window_started;
static int game_argc, game_token, event_token, start_token, current_token;
static char** game_argv;
static int hos_posix_window[4];
[[maybe_unused]] static HANDLE renderer_up;
static void* window;
float hos_aspect_ratio = 16.0f / 9;
static std::string mode;
static unsigned loads, inits, windows, threads, offscreen, signals, sleeps, flushes, waited, prepares;
// (the headless start's own thread, host/posix/display_sdl.c headless_renderer_start: made, named by itself, waited for, closed)
static unsigned start_threads, start_named, start_waited, start_closed;
// (and the all-thread sampler asked to list it at once, host/posix/prof.c hos_prof_relist: named first, before the start)
static unsigned start_relisted;
static bool in_start;
static std::vector<std::string> logs;

static void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
static void hos_log(const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    logs.emplace_back(text);
}
[[maybe_unused]] static void hos_log_flush() { ++flushes; }
void hos_crash_clean_end(void) { require(flushes != 0, "clean-end mark before log flush"); }
static const char* hos_sdl_error() { return "authored missing Vulkan loader"; }
static int hos_sdl_load() { ++loads; return mode == "load_failure" || mode.starts_with("prepare_") ? 0 : 3; }
static void hos_sdl_identity(const char*, const char*) {}
static void hos_sdl_hint(const char*, const char*) {}
static int hos_sdl_init(unsigned flags) {
    require(flags == (HOS_SDL_VIDEO | HOS_SDL_EVENTS), "changed SDL startup flags");
    ++inits;
    return mode != "init_failure";
}
static int hos_sdl_desktop_size(int* w, int* h) { *w = 2560; *h = 1440; return 1; }
// Display metadata is inert here; the complete production init must reach it only after SDL init.
[[maybe_unused]] static void hos_monitor_load() { require(inits == 1, "monitor settings read before SDL startup"); }
[[maybe_unused]] static void refresh_monitors() { require(inits == 1, "monitor enumeration before SDL startup"); }
[[maybe_unused]] static int hos_monitor_main_size(int* w, int* h) {
    require(inits == 1, "monitor dimensions read before SDL startup");
    *w = 2560; *h = 1440; return 1;
}
float hos_screen_ratio;   // (the screen's shape the init sets before the settings are read)
[[maybe_unused]] static int hos_monitor_screen_size(int* w, int* h) {
    require(inits == 1, "monitor dimensions read before SDL startup");
    *w = 2560; *h = 1440; return 1;
}
static void* hos_sdl_window(const char*, int w, int h, int hidden) {
    require(w == 1280 && h == 720, "changed default window size");
    require(hidden == (mode == "launcher_startup"), "wrong initial window visibility");
    ++windows;
    return mode == "window_failure" ? nullptr : &event_token;
}
static void hos_sdl_wait_event(HosSdlEvent*, int) {
    throw std::runtime_error("unexpected startup event wait");
}
static HANDLE CreateEventA(void*, int, int, void*) { return &event_token; }
[[maybe_unused]] static void SetEvent(HANDLE h) {
    require(h == &event_token, "wrong readiness event");
    ++signals;
}
[[noreturn]] static void Sleep(unsigned) {
    ++sleeps;
    throw std::runtime_error("startup entered the hidden-window sleep loop");
}
[[maybe_unused, noreturn]] static void ExitProcess(unsigned code) { throw ProcessExit{static_cast<int>(code)}; }
[[maybe_unused]] static void hos_prof_relist() {   // (a source from before the sampler's ask calls none)
    require(in_start && start_named == 1 && !offscreen,
            "the sampler asked to list the start's thread off it, before it was named or after the start");
    ++start_relisted;
}
static int rx_start(void* hwnd) {
    require(!hwnd, "unexpected renderer start in authored fixture");
    require(in_start, "the headless renderer started on the game's thread, not on a thread of its own");
    ++offscreen;
    return 1;
}
void hos_display_start(void);
static unsigned game_thread(void*) {
    if (mode.starts_with("prepare_")) {
        // Authored builder worker: verify actual POSIX main forwards the flag,
        // and let its ordinary completion or no-Vulkan exit reach the caller.
        require(game_argc == 3 && !std::strcmp(game_argv[1], "--prepare-shaders"), "lost preparation flag");
        ++prepares;
        if (mode == "prepare_no_vulkan") throw ProcessExit{3};
        return 0;
    }
    hos_display_start();
    return 0;
}
static HANDLE CreateThread(void*, unsigned, unsigned (*entry)(void*), void* arg, unsigned, void*) {
    if (mode == "thread_failure") return nullptr;
    if (entry != game_thread) {   // (the headless renderer start's thread)
        ++start_threads;
        in_start = true;
        entry(arg);
        in_start = false;
        return &start_token;
    }
    ++threads;
    entry(arg); // Deterministic startup handshake only; not a concurrency test.
    return &game_token;
}
[[maybe_unused]] static HANDLE GetCurrentThread() { return &current_token; }   // (a source from before the headless start's own thread calls none)
static void SetThreadDescription(HANDLE h, const wchar_t* name) {
    if (h == &current_token) {   // (the start's thread names itself)
        require(in_start && !std::wcscmp(name, L"mkw_vk_start"), "the start's thread not named by itself");
        ++start_named;
        return;
    }
    require(h == &game_token, "wrong game thread");
}
// (headless_renderer_start's: the start's own thread waited for until it ends; hos_display_wait_windowless's: the game's
// thread waited for, 50 ms at a time; it has ended here)
static unsigned WaitForSingleObject(HANDLE h, unsigned timeout) {
    if (h == &start_token) {
        require(timeout == INFINITE, "changed the start's wait");
        ++start_waited;
        return WAIT_OBJECT_0;
    }
    require(h == &game_token && timeout == 50, "changed game-thread wait");
    ++waited;
    return WAIT_OBJECT_0;
}
[[maybe_unused]] static void CloseHandle(HANDLE h) { require(h == &start_token, "closed another handle"); ++start_closed; }
static volatile int restart_asked, close_asked;   // (display_sdl.c's: the menu's Restart now and Quit, not asked here)
static void hos_restart_ask() {}
static void rx_close_asked() {}
static void hos_window_closed_exit() {}
static int game_module_first(int, char**) { return 1; }   // (host/hos_main.c: the game module's table, loaded)
static int started_by_builder() { return 1; }   // (host/hos_main.c: the builder's channel, here as though it started the game)
static void wait_for_debugger() {}   // (host/hos_main.c: LONGSHOT_WAIT_FOR_DEBUGGER, not set here)
static void hos_start_mark(const char*) {}   // (host/start_timeline.h: the start's marks, none kept here)
static void hos_game_layout() {}   // (longshot-game's layout.rs: the game folder's cache/ and logs/)
static void hos_options_choose() {}   // (host/options_path.c: the settings file, the profile's)
static void driver_cache_room() {}   // (host/hos_main.c: the drivers' shader caches' size, #2033)
static void driver_cache_folder() {}   // (host/hos_main.c: the folder __GL_SHADER_DISK_CACHE_PATH names, made)
static void driver_env_choose() {}   // (host/hos_main.c: RADV_FORCE_VRS_CONFIG_FILE dropped)
static void hos_profiling_env() {}   // (host/profiling.c: HOS_PROFILE=1's switches)
static int game_mod_tool(int, char**) { return -1; }   // (game/game.h: not the mod tools' command line, the game starts)
static int game_start_args(int, char**) { return -1; }   // (game/game.h: no test mode's switches here, the game starts)
static void user_dir_early() {}   // (host/hos_main.c: the user folder the builder said, taken before the sandbox)
static int hos_save_dir_choose() { return 1; }   // (host/nn_fs.c: the profile's saves folder chosen, before the sandbox)
static int hos_sandbox_start(int, char**) {   // (host/sandbox_linux.c: confined, before SDL starts a thread)
    require(inits == 0, "sandbox started after SDL");
    return 0;
}

#include "../host/prepare_args.h"   // (hos_settings_arg: the game's --set and --settings, skipped)

#include "display_startup_actual.inc"

static void headless_setting(const char* value) {
#ifdef _WIN32
    require(_putenv_s("HOS_HEADLESS", value ? value : "") == 0, "authored child environment failed");
    _putenv_s("HOS_WINDOW_SIZE", "");
#else
    require((value ? setenv("HOS_HEADLESS", value, 1) : unsetenv("HOS_HEADLESS")) == 0,
            "authored child environment failed");
    unsetenv("HOS_WINDOW_SIZE");
#endif
}

int main(int argc, char** argv) {
    mode = argc == 2 ? argv[1] : "";
    try {
        headless_setting(mode == "headless" ? "1" : mode == "headless_zero" ? "0" : nullptr);
#ifdef _WIN32
        require(_putenv_s("LONGSHOT_LAUNCHER_STARTUP", mode == "launcher_startup" ? "1" : "") == 0,
                "authored launcher environment failed");
#else
        require((mode == "launcher_startup" ? setenv("LONGSHOT_LAUNCHER_STARTUP", "1", 1)
                                            : unsetenv("LONGSHOT_LAUNCHER_STARTUP")) == 0,
                "authored launcher environment failed");
#endif
        char prepare_flag[] = "--prepare-shaders";
        // (the builder's preparation passes --prepare-shaders first: the game takes it as argv[1] alone, so a
        // flag later on the command line never starts an unconfined run, host/hos_main.c)
        char* prepare_argv[] = {argv[0], prepare_flag, argv[1], nullptr};
        char romfs_flag[] = "--romfs", user_flag[] = "--user";
        char* path_argv[] = {argv[0], mode == "flag_as_romfs" ? romfs_flag : user_flag, prepare_flag, nullptr};
        const bool preparing = mode.starts_with("prepare_");
        const bool path_value = mode == "flag_as_romfs" || mode == "flag_as_user";
        const int app_argc = preparing || path_value ? 3 : argc;
        char** app_argv = preparing ? prepare_argv : path_value ? path_argv : argv;
        int status;
        try { status = app_main(app_argc, app_argv); }
        catch (const ProcessExit& exit) { status = exit.code; }
        require(game_argc == app_argc && game_argv == app_argv, "changed argument handoff");
        if (mode == "load_failure" || mode == "init_failure" || mode == "window_failure") {
            require(status == 1, "unexpected display failure did not exit nonzero");
            require(flushes == 1 && logs.size() == 1, "startup error not logged and flushed once");
            require(logs[0].find(mode == "load_failure" ? "no SDL" : hos_sdl_error()) != std::string::npos,
                    "missing actual startup error detail");
            require(!offscreen && !signals && !sleeps && !visible_window_started,
                    "unexpected startup failure continued offscreen or signaled success");
            require(threads == (mode == "window_failure" ? 1u : 0u),
                    "SDL initialization failure started game work");
        } else if (mode == "headless") {
            require(status == 0 && threads == 1 && offscreen == 1 && waited == 1,
                    "changed explicit headless/offscreen behavior");
            require(start_threads == 1 && start_named == 1 && start_waited == 1 && start_closed == 1,
                    "the headless renderer did not start on a thread of its own, named, waited for and closed");
            require(start_relisted == 1, "the all-thread sampler was not asked to list the start's thread");
            require(!loads && !inits && !windows && !visible_window_started && !flushes,
                    "explicit headless used the display");
        } else if (mode == "visible_success" || mode == "launcher_startup" || mode == "headless_zero" || path_value) {
            require(status == 0 && threads == 1 && waited == 1 && loads && inits == 1 && windows == 1 &&
                    visible_window_started == 1 && !offscreen && !flushes && !sleeps,
                    "changed successful visible startup handshake");
        } else if (mode == "thread_failure") {
            require(status == 1 && !threads && !windows && !offscreen && !waited,
                    "changed game-thread creation failure behavior");
        } else if (preparing) {
            require(status == (mode == "prepare_no_vulkan" ? 3 : 0) && threads == 1 && prepares == 1,
                    "display startup intercepted the preparation worker's exit");
            require(!loads && !inits && !windows && !visible_window_started && !offscreen && !flushes,
                    "shader preparation tried to use the display");
        } else throw std::runtime_error("unknown fixture case");
        std::printf("PASS %s\n", mode.c_str());
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL %s: %s\n", mode.c_str(), e.what());
        return 1;
    }
}
