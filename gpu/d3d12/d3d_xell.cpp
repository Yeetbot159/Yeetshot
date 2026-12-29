// (longshot) Intel Xe Low Latency (XeLL) on the Direct3D 12 back end (docs/d3d12.md section 9): each frame begun as late as the
// GPU allows, for less delay from input to the screen; and what XeSS Frame Generation (d3d_xefg.cpp) needs to pace the frames
// it makes, which it does not run without. The Vulkan back end's NVIDIA Reflex (gpu/vk/vk_reflex.cpp) is the model: the same
// places in the frame for the same markers.
//
// Intel's library is loaded as XeSS's is (d3d_xess.cpp: xess_rules.h library_dirs, LoadLibraryExA, its functions by name with
// the types of Intel's MIT headers, third_party/xess/inc/xell), so a PC without libxell.dll runs as before; scripts/fetch.py
// xefg fetches it. RX_D3D12_XELL=1: latency reduction on; =2: its markers and reports alone (the frames as without it, for a
// comparison); XeSS Frame Generation turns it on. Off: nothing of XeLL's is loaded or called.
//
// What the markers stand for is approximate, as the Vulkan back end's file head says of Reflex's: the game simulates on its main
// thread and renders on its presentation thread, and the replay records the GPU work as the game submits it. The sleep holds
// the presentation thread after a present (which the main thread waits for), then the next frame's simulation starts (and its
// input is read); at the game's present its simulation ends and its submission starts; its last list sent ends the
// submission, and the present's start and end are around the swapchain's Present. Ids go up one a frame, from XeLL's first
// sleep: a frame's markers only after its sleep returned (Intel: the sleep is the first call with a new id).
#include "d3d_xell.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "d3d_internal.h"
#include "../vk/vk_paths.h"
#include "../vk/xess_rules.h"

// (XELL_EXPORT_API not defined: the prototypes declared dllimport, for their types; nothing calls them by name)
#include "xell/xell.h"
#include "xell/xell_d3d12.h"

namespace d3d {
namespace {

constexpr const char* kLibrary = "libxell.dll";
constexpr int kReportEvery = 600;   // (frames between the log's averages of XeLL's own reports)

struct Xell {
    std::mutex mu;
    bool started = false;
    XellMode mode = XellMode::kOff;
    HMODULE lib = nullptr;
    xell_context_handle_t ctx = nullptr;
    decltype(&xellD3D12CreateContext) create = nullptr;
    decltype(&xellDestroyContext) destroy = nullptr;
    decltype(&xellSetSleepMode) set_mode = nullptr;
    decltype(&xellSleep) sleep = nullptr;
    decltype(&xellAddMarkerData) marker = nullptr;
    decltype(&xellGetVersion) version = nullptr;
    decltype(&xellSetLoggingCallback) logging = nullptr;    // (optional, as the reports)
    decltype(&xellGetFramesReports) reports = nullptr;
    uint32_t id = 0;              // (the frame being made: its sleep returned)
    bool marked = false;          // (its simulation start given: its other markers count)
    uint32_t submitted_id = 0;    // (the frame whose submission end was given: once a frame)
};
// (never destroyed: Longshot leaves through ExitProcess with the device alive, as d3d_xess.cpp's)
Xell& xl() {
    static Xell& x = *new Xell;
    return x;
}

const char* result_name(xell_result_t r) {
    switch (r) {
    case XELL_RESULT_SUCCESS: return "success";
    case XELL_RESULT_ERROR_UNSUPPORTED_DEVICE: return "an unsupported device";
    case XELL_RESULT_ERROR_UNSUPPORTED_DRIVER: return "an unsupported driver";
    case XELL_RESULT_ERROR_UNINITIALIZED: return "not initialised";
    case XELL_RESULT_ERROR_INVALID_ARGUMENT: return "an invalid argument";
    case XELL_RESULT_ERROR_DEVICE: return "a device error";
    case XELL_RESULT_ERROR_NOT_IMPLEMENTED: return "not implemented";
    case XELL_RESULT_ERROR_INVALID_CONTEXT: return "an invalid context";
    case XELL_RESULT_ERROR_UNSUPPORTED: return "unsupported";
    default: return "an unknown error";
    }
}

void on_message(const char* message, xell_logging_level_t level) {   // (any thread: logf is)
    logf("d3d12: Intel XeLL: Intel's %s: %s", level >= XELL_LOGGING_LEVEL_ERROR ? "error" : "warning", message ? message : "");
}

/// With x.mu held: the frame's marker, once its sleep returned
void mark(Xell& x, xell_latency_marker_type_t m) {
    if (x.ctx && x.marked) x.marker(x.ctx, x.id, m);
}

/// With x.mu held, every kReportEvery frames: XeLL's reports of its last 64 frames, averaged
void log_reports(Xell& x) {
    if (!x.reports || x.id % kReportEvery) return;
    xell_frame_report_t r[64]{};
    if (x.reports(x.ctx, r) != XELL_RESULT_SUCCESS) return;
    double total = 0, sim = 0, submit = 0, present = 0;
    int n = 0;
    for (const xell_frame_report_t& f : r) {
        if (!f.m_sim_start_ts || f.m_present_end_ts < f.m_sim_start_ts || f.m_sim_end_ts < f.m_sim_start_ts ||
            f.m_render_submit_end_ts < f.m_render_submit_start_ts || f.m_present_end_ts < f.m_present_start_ts)
            continue;
        total += (double)(f.m_present_end_ts - f.m_sim_start_ts);
        sim += (double)(f.m_sim_end_ts - f.m_sim_start_ts);
        submit += (double)(f.m_render_submit_end_ts - f.m_render_submit_start_ts);
        present += (double)(f.m_present_end_ts - f.m_present_start_ts);
        n++;
    }
    if (n)
        logf("d3d12: Intel XeLL (%s): over its last %d frames, simulation start to present end %.1f ms: the simulation %.1f ms, "
             "the submission %.1f ms, the present %.2f ms",
             x.mode == XellMode::kReduce ? "latency reduction" : "markers alone", n, total / n / 1e6, sim / n / 1e6,
             submit / n / 1e6, present / n / 1e6);
}

}  // namespace

namespace {
/// Where Intel's libraries are looked for, in order (xess_rules.h library_dirs: RX_VK_XESS_DIR, the executable's folder, the
/// game folder)
std::vector<std::string> intel_dirs() {
    std::string exe_dir, game_dir;
    char exe[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, exe, MAX_PATH);
    if (n && n < MAX_PATH) exe_dir = std::string(exe, n).substr(0, std::string(exe, n).find_last_of("\\/"));
    n = mkwvk::game_module_path(exe, MAX_PATH);
    if (n && n < MAX_PATH) game_dir = std::string(exe, n).substr(0, std::string(exe, n).find_last_of("\\/"));
    return mkwvk::xess_rules::library_dirs(getenv("RX_VK_XESS_DIR"), exe_dir, game_dir);
}
}  // namespace

bool intel_library_found(const char* file) {
    for (const std::string& dir : intel_dirs())
        if (GetFileAttributesA((dir + "\\" + file).c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    return false;
}

void* intel_library(const char* file, const char* who) {
    std::string where;
    for (const std::string& dir : intel_dirs()) {
        where += (where.empty() ? "" : ", ") + dir;
        const std::string path = dir + "\\" + file;
        if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        // (the libraries it loads lie beside it: its folder first in the search, as XeSS's)
        HMODULE lib = LoadLibraryExA(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!lib) {
            logf("d3d12: %s: %s not loaded (Windows error %lu)", who, path.c_str(), (unsigned long)GetLastError());
            continue;
        }
        logf("d3d12: %s: %s", who, path.c_str());
        return lib;
    }
    logf("d3d12: %s: no %s in %s (scripts/fetch.py xefg fetches Intel's file)", who, file, where.c_str());
    return nullptr;
}

void xell_start(XellMode mode) {
    Xell& x = xl();
    std::lock_guard<std::mutex> lk(x.mu);
    if (x.started || mode == XellMode::kOff) return;
    x.started = true;
    x.lib = (HMODULE)intel_library(kLibrary, "Intel XeLL");
    if (!x.lib) return;
    const auto get = [&](const char* name) { return (void*)GetProcAddress(x.lib, name); };
    x.create = (decltype(x.create))get("xellD3D12CreateContext");
    x.destroy = (decltype(x.destroy))get("xellDestroyContext");
    x.set_mode = (decltype(x.set_mode))get("xellSetSleepMode");
    x.sleep = (decltype(x.sleep))get("xellSleep");
    x.marker = (decltype(x.marker))get("xellAddMarkerData");
    x.version = (decltype(x.version))get("xellGetVersion");
    x.logging = (decltype(x.logging))get("xellSetLoggingCallback");
    x.reports = (decltype(x.reports))get("xellGetFramesReports");
    if (!x.create || !x.destroy || !x.set_mode || !x.sleep || !x.marker || !x.version) {
        logf("d3d12: Intel XeLL: %s lacks XeLL's entry points: off", kLibrary);
        return;
    }
    xell_version_t v{};
    if (x.version(&v) == XELL_RESULT_SUCCESS) logf("d3d12: Intel XeLL: XeLL %u.%u.%u", v.major, v.minor, v.patch);
    xell_context_handle_t c = nullptr;
    const xell_result_t r = x.create(dev.dev.get(), &c);
    if (r != XELL_RESULT_SUCCESS || !c) {
        logf("d3d12: Intel XeLL: no XeLL context on this GPU (%d, %s): off", (int)r, result_name(r));
        return;
    }
    if (x.logging) x.logging(c, XELL_LOGGING_LEVEL_WARNING, &on_message);
    // (no frame cap: the game keeps its own rate, and a cap here would be a second one. Intel: set with the GPU idle, as here
    // before the first frame)
    xell_sleep_params_t p{};
    p.minimumIntervalUs = 0;
    p.bLowLatencyMode = mode == XellMode::kReduce ? 1 : 0;
    const xell_result_t m = x.set_mode(c, &p);
    if (m != XELL_RESULT_SUCCESS) {
        logf("d3d12: Intel XeLL: its sleep mode was refused (%d, %s): off", (int)m, result_name(m));
        x.destroy(c);
        return;
    }
    x.ctx = c, x.mode = mode;
    logf("d3d12: Intel XeLL: %s", mode == XellMode::kReduce ? "latency reduction on: each frame begun as late as the GPU allows"
                                                             : "its markers alone (RX_D3D12_XELL=2): the frames as without it");
}

void xell_stop() {
    Xell& x = xl();
    std::lock_guard<std::mutex> lk(x.mu);
    if (x.ctx && x.destroy) x.destroy(std::exchange(x.ctx, nullptr));
    x.marked = false;
}

void* xell_context() {
    Xell& x = xl();
    std::lock_guard<std::mutex> lk(x.mu);
    return x.ctx;
}

bool xell_paces() {
    Xell& x = xl();
    std::lock_guard<std::mutex> lk(x.mu);
    return x.ctx && x.mode == XellMode::kReduce;
}

uint32_t xell_frame() {
    Xell& x = xl();
    std::lock_guard<std::mutex> lk(x.mu);
    return x.ctx && x.marked ? x.id : 0;
}

void xell_present_begins() {
    Xell& x = xl();
    std::lock_guard<std::mutex> lk(x.mu);
    mark(x, XELL_SIMULATION_END);
    mark(x, XELL_RENDERSUBMIT_START);
}

void xell_submitted() {
    Xell& x = xl();
    std::lock_guard<std::mutex> lk(x.mu);
    if (x.submitted_id == x.id) return;
    mark(x, XELL_RENDERSUBMIT_END);
    x.submitted_id = x.id;
}

void xell_present_starts() {
    Xell& x = xl();
    std::lock_guard<std::mutex> lk(x.mu);
    mark(x, XELL_PRESENT_START);
}

void xell_present_ends() {
    Xell& x = xl();
    std::lock_guard<std::mutex> lk(x.mu);
    mark(x, XELL_PRESENT_END);
}

void xell_sleep() {
    Xell& x = xl();
    xell_context_handle_t c;
    uint32_t id;
    {
        std::lock_guard<std::mutex> lk(x.mu);
        if (!x.ctx) return;
        if (x.marked) log_reports(x);
        c = x.ctx, id = ++x.id, x.marked = false;
    }
    // (out of the lock: the sleep is the wait. Its id is new: the first call made with it, as Intel's guide asks)
    const xell_result_t r = x.sleep(c, id);
    std::lock_guard<std::mutex> lk(x.mu);
    if (r != XELL_RESULT_SUCCESS) {
        static bool told;
        if (!told) told = true, logf("d3d12: Intel XeLL: its sleep failed (%d, %s): this frame unmarked", (int)r, result_name(r));
        return;
    }
    x.marked = true;
    mark(x, XELL_SIMULATION_START);
    mark(x, XELL_INPUT_SAMPLE);
}

}  // namespace d3d
