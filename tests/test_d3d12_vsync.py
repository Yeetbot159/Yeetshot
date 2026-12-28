"""Direct3D 12: the menu's V-Sync row (game/mods/graphics, vsync) reaches the present, and the host is told the display's refresh.

- Auto presents without a wait and without tearing, On waits for a refresh, Off tears where the swapchain can. A stand-in left from
  the old menu waited for a refresh at every value, holding the replay's lock meanwhile.
- The refresh (host/nn_vi.c: menus run at it) is the console's through the window bridge, the monitor's on a PC; it was always 0.
- Pause in background's notice reaches the FPS counter, so that a hold is no long frame.

Compiles the back end's own rules with stand-ins; no GPU, driver or game file:

python -I -B tests/test_d3d12_vsync.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
D3D = ROOT / "gpu" / "d3d12"

FIXTURE = r'''
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include "d3d_settings.h"
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
using HWND = void*; using HMONITOR = void*; using DWORD = unsigned long; using WCHAR = wchar_t;
struct MONITORINFOEXW { unsigned long cbSize; WCHAR szDevice[32]; };
struct DEVMODEW { unsigned short dmSize; DWORD dmDisplayFrequency; };
enum { MONITOR_DEFAULTTONEAREST = 2, ENUM_CURRENT_SETTINGS = -1 };
DWORD monitor_hz = 60;
int monitor_asks = 0;
HMONITOR MonitorFromWindow(HWND w, int) { return w; }
int GetMonitorInfoW(HMONITOR m, MONITORINFOEXW*) { return m != nullptr; }
int EnumDisplaySettingsW(const WCHAR*, int, DEVMODEW* d) { return monitor_asks++, d->dmDisplayFrequency = monitor_hz, 1; }
struct UwpWindow { void* window; int (*refresh_mhz)(void*); };
bool uwp = false;
HWND window = nullptr;
std::atomic<const UwpWindow*> uwp_window{nullptr};
LsSettings now{};
const LsSettings* at = nullptr;
namespace d3d { const LsSettings* settings_now() { return at; } }
using d3d::settings_now;
/* PRODUCTION */
int tv(void*) { return 119880; }
int main() {
    unsigned sync = 9; bool tear = true;
    const auto is = [&](unsigned s, bool t) { return sync == s && tear == t; };
    options_vsync_now(true, &sync, &tear); NEED(is(0, false));   // (no snapshot yet: Auto)
    at = &now;
    now.vsync = 0, options_vsync_now(true, &sync, &tear); NEED(is(0, false));
    now.vsync = 1, options_vsync_now(true, &sync, &tear); NEED(is(1, false));
    now.vsync = 2, options_vsync_now(true, &sync, &tear); NEED(is(0, true));
    now.vsync = 2, options_vsync_now(false, &sync, &tear); NEED(is(0, false));   // (the console: no tearing there)
    if (MODE == 0) {   // (the console: the app's word, each time)
        const UwpWindow w{nullptr, tv}, none{nullptr, nullptr};
        uwp = true, uwp_window = &w; NEED(present_refresh_mhz() == 119880);
        uwp_window = &none; NEED(present_refresh_mhz() == 0 && !monitor_asks);
    } else if (MODE == 1) {   // (a PC: 59 is 59.94 Hz, and Windows is asked once a second at most)
        window = &now, monitor_hz = 59;
        NEED(present_refresh_mhz() == 59940);
        monitor_hz = 144; NEED(present_refresh_mhz() == 59940 && monitor_asks == 1);
    } else {   // (no window)
        NEED(present_refresh_mhz() == 0);
    }
    return 0;
}
'''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default="g++")
    a = ap.parse_args()
    api = (D3D / "d3d_api.cpp").read_text(encoding="utf-8")
    stubs = (D3D / "d3d_menu_stubs.cpp").read_text(encoding="utf-8")
    present = (D3D / "d3d_present.cpp").read_text(encoding="utf-8")
    assert "options_vsync" not in stubs, "the V-Sync row is a stand-in: every present waits for a refresh"
    assert "options_vsync_now(dev.tearing && !uwp && !xefg_proxy(), &sync, &tear);" in present
    assert "int api_display_refresh_mhz() { return present_refresh_mhz(); }" in api, "the host is never told the refresh"
    assert "HOS_OPT_BACKGROUND_PAUSED" in block(api, "void api_option_set(int id, int value) {"), "a hold counts as a long frame"
    app = (ROOT / "xbox" / "app" / "platform.cpp").read_text(encoding="utf-8")
    assert "g_refresh_mhz = " in app, "the console's refresh is never read"
    asked = block(app[app.index("const LongshotUwpPlatform* platform_init("):], "on_window_thread<bool>([window] {")
    assert "read_refresh();" in asked and "GetForCurrentView()" in asked, \
        "Play runs on a thread of its own, where the view's refresh and size cannot be asked"
    code = (block((D3D / "d3d_settings.cpp").read_text(encoding="utf-8"), "void options_vsync_now(") + "\n" +
            block(present, "int present_refresh_mhz() {"))
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "t.cpp"
        src.write_text(FIXTURE.replace("/* PRODUCTION */", code), encoding="utf-8")
        for mode in range(3):
            exe = Path(tmp) / f"t{mode}.exe"
            subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Werror", "-Wno-unused-function", f"-DMODE={mode}", f"-I{D3D}",
                            str(src), "-o", str(exe)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            assert r.returncode == 0, f"mode {mode}: {r.stdout}{r.stderr}"
    print("d3d12 vsync: ok")


if __name__ == "__main__":
    main()
