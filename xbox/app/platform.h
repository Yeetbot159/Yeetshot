// The app's side of host/uwp/uwp_platform.h: the table the game module is given, made from the CoreWindow, XAudio2 and
// WinRT. The window's events come in on the app's thread (platform_on_*); the game takes them on its own (poll_event).
#pragma once
#include <winrt/Windows.UI.Core.h>

#include <cstdint>
#include <functional>
#include <string>

#include "../../host/uwp/uwp_platform.h"

namespace longshot_xbox {

struct PlatformPaths {
    std::string local_folder, game_folder, work_folder;
};

// The table, valid for the app's life. `note` shows the game's messages over the screen.
const LongshotUwpPlatform* platform_init(winrt::Windows::UI::Core::CoreWindow const& window, const PlatformPaths& paths, uint32_t model,
                                         uint64_t memory_limit, std::function<void(const std::string&)> note);

// Where the game's `log` lines go beside the debugger: its status, once a minute (host/uwp/display_uwp.c). Before platform_init
void platform_set_log(std::function<void(const std::string&)> log);

// The last memory snapshot, kept in atomics for the launcher's and the host's crash handlers.
using CrashMemorySnapshot = LongshotUwpMemorySnapshot;
void platform_crash_memory_update(uint64_t used_mb, uint64_t limit_mb, uint64_t own_mb, int32_t level, int32_t making,
                                  int32_t waiting);
CrashMemorySnapshot platform_crash_memory();

/// (any thread) All four motors of a controller, 0 to 65535: the grips' and the triggers' (modules.h set_motors)
void platform_motors(uint32_t user_index, uint16_t left, uint16_t right, uint16_t left_trigger, uint16_t right_trigger);

// The window's thread: what the game must hear.
void platform_on_key(unsigned vk, bool down);
void platform_on_char(uint32_t code_point);
void platform_on_resize(int width, int height);
void platform_on_focus(bool focused);
void platform_on_suspend();
void platform_on_resume();
/// again: closed to be started again (platform_restart)
void platform_on_close(bool again = false);
/// (any thread but the window's; all is saved) The console is asked to start the app again, which ends this one. Back only when it did not
void platform_restart();
/// The app's window, for platform_restart before any game (platform_init gives it too)
void platform_window(winrt::Windows::UI::Core::CoreWindow const& window);
/// The game's picture is gone for good (the graphics driver stopped): the game runs on, with no sound and no buttons
void platform_on_picture_lost();

}  // namespace longshot_xbox
