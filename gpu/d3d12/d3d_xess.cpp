// (longshot) Intel XeSS Super Resolution on the Direct3D 12 back end (docs/d3d12.md section 9): Intel's library, the XeSS
// context and its execution. The frame chain it draws with, and where it draws, is d3d_temporal.cpp's. The Vulkan back end's
// gpu/vk/vk_xess.cpp is the reference: the same library, found the same way (xess_rules.h library_dirs: RX_VK_XESS_DIR, the
// executable's folder, the game folder), loaded with LoadLibraryExA with its own folder first in the search, for the libraries
// it loads beside it. Its functions are taken by name (GetProcAddress) with the types of Intel's MIT headers
// (third_party/xess); the import library is not linked, so a PC without the DLL runs as before. Windows only, as Intel's
// library is.
//
// At api_start, when XeSS is asked for (the Upscaler row's Intel XeSS or its Native AA, or RX_VK_XESS=1 / 2 over the row;
// d3d_menu_stubs.cpp options_xess), the probe (xess_probe): the library's version, a context on this device, what Intel's library
// says of the driver, and the smallest render size each preset takes for a 2560x1440 output. Then the first frame's context is
// made and its pipelines built by Intel's library in the background (xess_prebuild): its Init at the first frame then does not
// wait for their JIT.
//
// The inputs as XeSS takes them (d3d_temporal.cpp makes them; the Vulkan back end's file head says the same of its chain's):
//  - colour: RGBA16F, tonemapped and square-root encoded (LDR): XESS_INIT_FLAG_LDR_INPUT_COLOR, exposure 1 (the guide: "If the
//    application provides LDR input color ... set the exposure value to 1.0 and avoid using auto-exposure"). This back end
//    presents SDR: no HDR context
//  - depth: R32F, 0 near ... 1 far, not reversed: XeSS's default, no XESS_INIT_FLAG_INVERTED_DEPTH
//  - motion: RG16F at the render size (XeSS's default low-resolution motion vectors, so depth is required), in render pixels,
//    from this frame to the frame before, the jitter taken off: the velocity scale 1, 1, no XESS_INIT_FLAG_USE_NDC_VELOCITY
//    nor _JITTERED_MV
//  - jitter: in render pixels, x right and y down, each in [-0.5, 0.5): the projection's offset as XeSS's guide writes it,
//    the jitter scale 1, 1
// Inputs in NON_PIXEL_SHADER_RESOURCE, the output in UNORDERED_ACCESS (xess_d3d12.h); Intel's library uses descriptor heaps
// of its own, set on the command list by its execution
#include "d3d_xess.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "../vk/vk_paths.h"
#include "../vk/xess_rules.h"

// (XESS_SHARED_LIB not defined: XESS_API is empty, the prototypes only declared, for their types; nothing calls them by name)
#include "xess/xess.h"
#include "xess/xess_d3d12.h"

namespace d3d {
namespace {

constexpr const char* kLibrary = "libxess.dll";
namespace xr = mkwvk::xess_rules;

/// Intel's library, loaded once, and its functions
struct Library {
    bool tried = false, ok = false;
    HMODULE lib = nullptr;
    decltype(&xessGetVersion) get_version = nullptr;
    decltype(&xessD3D12CreateContext) create = nullptr;
    decltype(&xessD3D12BuildPipelines) build = nullptr;
    decltype(&xessD3D12Init) init = nullptr;
    decltype(&xessD3D12Execute) execute = nullptr;
    decltype(&xessDestroyContext) destroy = nullptr;
    decltype(&xessGetOptimalInputResolution) optimal_input = nullptr;
    decltype(&xessGetProperties) properties = nullptr;
    decltype(&xessSetVelocityScale) velocity_scale = nullptr;
    decltype(&xessSetJitterScale) jitter_scale = nullptr;
    decltype(&xessSetLoggingCallback) logging = nullptr;   // (optional, as the two below)
    decltype(&xessIsOptimalDriver) optimal_driver = nullptr;
    decltype(&xessGetIntelXeFXVersion) xefx_version = nullptr;
    bool probed = false;
    xess_context_handle_t query = nullptr;   // (a context never initialised: the presets' input ranges are asked of it)
};
// (never destroyed: Longshot leaves through ExitProcess with the device alive, and a destructor then would call into Intel's
// library after its DLL_PROCESS_DETACH)
Library& lib() {
    static Library& l = *new Library;
    return l;
}

/// An XeSS context initialised for an output, and what for
struct Context {
    xess_context_handle_t c = nullptr;
    uint32_t width = 0, height = 0;   // (its output)
    int preset = -1;                  // (xess_rules::Preset)
    uint32_t min_w = 0, min_h = 0;    // (the smallest render size the preset takes for this output)
};

/// (replay_mu) The context in use, the one made ahead for the first frame, and those let go, destroyed once the GPU is past the
/// last list that may have used them
struct Engine {
    Context ctx;
    xess_context_handle_t ahead = nullptr;   // (xess_prebuild's: its pipelines built in the background, not initialised)
    std::vector<std::pair<uint64_t, xess_context_handle_t>> retired;   // (the timeline value past their last use)
    uint32_t in_w = 0, in_h = 0;   // (the inputs' size under this context: the largest render size it has had)
    xr::Range ranges[xr::kPresets]{};
    uint32_t ranges_w = 0, ranges_h = 0;   // (the output the ranges are for)
    uint64_t evals = 0;
    int told_resets = 0;
};
Engine& engine() {
    static Engine& e = *new Engine;   // (never destroyed: lib()'s note)
    return e;
}

const char* result_name(xess_result_t r) {
    switch (r) {
    case XESS_RESULT_WARNING_NONEXISTING_FOLDER: return "a folder that does not exist";
    case XESS_RESULT_WARNING_OLD_DRIVER: return "an old driver";
    case XESS_RESULT_SUCCESS: return "success";
    case XESS_RESULT_ERROR_UNSUPPORTED_DEVICE: return "an unsupported device";
    case XESS_RESULT_ERROR_UNSUPPORTED_DRIVER: return "an unsupported driver";
    case XESS_RESULT_ERROR_UNINITIALIZED: return "not initialised";
    case XESS_RESULT_ERROR_INVALID_ARGUMENT: return "an invalid argument";
    case XESS_RESULT_ERROR_DEVICE_OUT_OF_MEMORY: return "out of video memory";
    case XESS_RESULT_ERROR_DEVICE: return "a device error";
    case XESS_RESULT_ERROR_NOT_IMPLEMENTED: return "not implemented";
    case XESS_RESULT_ERROR_INVALID_CONTEXT: return "an invalid context";
    case XESS_RESULT_ERROR_OPERATION_IN_PROGRESS: return "an operation in progress";
    case XESS_RESULT_ERROR_UNSUPPORTED: return "unsupported";
    case XESS_RESULT_ERROR_CANT_LOAD_LIBRARY: return "a library it cannot load";
    case XESS_RESULT_ERROR_WRONG_CALL_ORDER: return "the wrong call order";
    default: return "an unknown error";
    }
}

void on_message(const char* message, xess_logging_level_t level) {   // (any thread: logf is)
    logf("d3d12: Intel XeSS: Intel's %s: %s", level >= XESS_LOGGING_LEVEL_ERROR ? "error" : "warning", message ? message : "");
}

void* symbol(const char* name) { return (void*)GetProcAddress(lib().lib, name); }

/// Intel's library, once: false when it is not there or lacks XeSS's Direct3D 12 entry points (the log says which)
bool load() {
    Library& l = lib();
    if (l.tried) return l.ok;
    l.tried = true;
    std::string exe_dir, game_dir;
    char exe[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, exe, MAX_PATH);
    if (n && n < MAX_PATH) exe_dir = std::string(exe, n).substr(0, std::string(exe, n).find_last_of("\\/"));
    n = mkwvk::game_module_path(exe, MAX_PATH);
    if (n && n < MAX_PATH) game_dir = std::string(exe, n).substr(0, std::string(exe, n).find_last_of("\\/"));
    std::string where;
    for (const std::string& dir : xr::library_dirs(getenv("RX_VK_XESS_DIR"), exe_dir, game_dir)) {
        where += (where.empty() ? "" : ", ") + dir;
        const std::string path = dir + "\\" + kLibrary;
        if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        // (the libraries it loads lie beside it: its folder first in the search. A relative RX_VK_XESS_DIR the flags refuse)
        l.lib = LoadLibraryExA(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!l.lib) {
            logf("d3d12: Intel XeSS: %s not loaded (Windows error %lu)", path.c_str(), (unsigned long)GetLastError());
            continue;
        }
        logf("d3d12: Intel XeSS: %s", path.c_str());
        break;
    }
    if (!l.lib) {
        logf("d3d12: Intel XeSS: no %s in %s (the readme says where Intel's file comes from)", kLibrary, where.c_str());
        return false;
    }
    l.get_version = (decltype(l.get_version))symbol("xessGetVersion");
    l.create = (decltype(l.create))symbol("xessD3D12CreateContext");
    l.build = (decltype(l.build))symbol("xessD3D12BuildPipelines");
    l.init = (decltype(l.init))symbol("xessD3D12Init");
    l.execute = (decltype(l.execute))symbol("xessD3D12Execute");
    l.destroy = (decltype(l.destroy))symbol("xessDestroyContext");
    l.optimal_input = (decltype(l.optimal_input))symbol("xessGetOptimalInputResolution");
    l.properties = (decltype(l.properties))symbol("xessGetProperties");
    l.velocity_scale = (decltype(l.velocity_scale))symbol("xessSetVelocityScale");
    l.jitter_scale = (decltype(l.jitter_scale))symbol("xessSetJitterScale");
    l.logging = (decltype(l.logging))symbol("xessSetLoggingCallback");
    l.optimal_driver = (decltype(l.optimal_driver))symbol("xessIsOptimalDriver");
    l.xefx_version = (decltype(l.xefx_version))symbol("xessGetIntelXeFXVersion");
    if (!l.get_version || !l.create || !l.build || !l.init || !l.execute || !l.destroy || !l.optimal_input || !l.properties ||
        !l.velocity_scale || !l.jitter_scale) {
        logf("d3d12: Intel XeSS: %s lacks XeSS's Direct3D 12 entry points", kLibrary);
        return false;
    }
    xess_version_t v{};
    if (l.get_version(&v) == XESS_RESULT_SUCCESS) logf("d3d12: Intel XeSS: XeSS %u.%u.%u", v.major, v.minor, v.patch);
    l.ok = true;
    return true;
}

/// A new context, its messages logged: null when Intel's library makes none (logged)
xess_context_handle_t create() {
    Library& l = lib();
    xess_context_handle_t c = nullptr;
    const xess_result_t r = l.create(dev.dev.get(), &c);
    if (r != XESS_RESULT_SUCCESS || !c) {
        logf("d3d12: Intel XeSS: no XeSS context on this GPU (%d, %s)", (int)r, result_name(r));
        return nullptr;
    }
    if (l.logging) l.logging(c, XESS_LOGGING_LEVEL_WARNING, &on_message);
    return c;
}

// (LDR: the chain's colour is tonemapped and square-root encoded, exposure 1. Depth not inverted, motion at the render size in
// pixels, the jitter taken off it: the defaults. The file's head says why. Init takes the flags its pipelines were built for)
constexpr uint32_t kInitFlags = XESS_INIT_FLAG_LDR_INPUT_COLOR;

/// The input ranges of each preset for an output of ow x oh: the library's smallest (the query context's), else min_input's
void ranges_for(uint32_t ow, uint32_t oh, xr::Range out[xr::kPresets]) {
    Library& l = lib();
    for (int p = 0; p < xr::kPresets; p++) {
        out[p] = {xr::min_input(ow, p), xr::min_input(oh, p)};
        if (p == xr::NATIVE_AA || !l.query) continue;
        const xess_2d_t o{ow, oh};
        xess_2d_t opt{}, mn{}, mx{};
        if (l.optimal_input(l.query, &o, (xess_quality_settings_t)xr::kQuality[p], &opt, &mn, &mx) == XESS_RESULT_SUCCESS && mn.x &&
            mn.y)
            out[p] = {mn.x, mn.y};
    }
}

/// (replay_mu) The contexts let go that the GPU is past: destroyed
void destroy_retired() {
    Engine& e = engine();
    if (e.retired.empty()) return;
    const uint64_t done = dev.fence ? dev.fence->GetCompletedValue() : 0;
    auto keep = e.retired.begin();
    for (auto& r : e.retired)
        if (r.first <= done) lib().destroy(r.second);
        else *keep++ = r;
    e.retired.erase(keep, e.retired.end());
}

/// (replay_mu) The context in use let go: destroyed once the GPU is past the open list (its executions may be on it)
void retire() {
    Engine& e = engine();
    if (e.ctx.c) e.retired.push_back({dev.signaled + 1, e.ctx.c});
    e.ctx = Context{};
}

}  // namespace

bool xess_probe() {
    Library& l = lib();
    if (l.probed) return l.query != nullptr;
    l.probed = true;
    if (!dev.dev || !load()) return false;
    xess_context_handle_t c = create();
    if (!c) return false;
    if (l.optimal_driver && l.optimal_driver(c) == XESS_RESULT_WARNING_OLD_DRIVER)
        logf("d3d12: Intel XeSS: Intel's library says this driver may give a slower or worse picture (a newer one is better)");
    xess_version_t fx{};
    if (l.xefx_version && l.xefx_version(c, &fx) == XESS_RESULT_SUCCESS && (fx.major || fx.minor || fx.patch))
        logf("d3d12: Intel XeSS: Intel's XeFX library %u.%u.%u (Intel's GPU path)", fx.major, fx.minor, fx.patch);
    l.query = c;
    // (the presets' smallest inputs for a 2560x1440 output, as Intel's library gives them: where each preset's range starts)
    const xess_2d_t o{2560, 1440};
    std::string ranges;
    for (int p = 0; p < xr::kPresets; p++) {
        if (p == xr::NATIVE_AA) continue;
        xess_2d_t opt{}, mn{}, mx{};
        const xess_result_t q = l.optimal_input(c, &o, (xess_quality_settings_t)xr::kQuality[p], &opt, &mn, &mx);
        char x[96];
        if (q == XESS_RESULT_SUCCESS)
            snprintf(x, sizeof x, "%s%s %ux%u", ranges.empty() ? "" : ", ", xr::kName[p], mn.x, mn.y);
        else
            snprintf(x, sizeof x, "%s%s (%d)", ranges.empty() ? "" : ", ", xr::kName[p], (int)q);
        ranges += x;
    }
    logf("d3d12: Intel XeSS: a context on %s; for a 2560x1440 output the presets take from %s", dev.name.c_str(),
         ranges.c_str());
    return true;
}

void xess_prebuild() {
    Library& l = lib();
    Engine& e = engine();
    if (!l.query || e.ahead) return;
    xess_context_handle_t c = create();
    if (!c) return;
    // (not blocking: Intel's library builds them on threads of its own; the Init that comes first waits for what is left)
    const xess_result_t r = l.build(c, nullptr, false, kInitFlags);
    if (r != XESS_RESULT_SUCCESS) {
        logf("d3d12: Intel XeSS: its pipelines were not built ahead (%d, %s): the first frame builds them", (int)r, result_name(r));
        l.destroy(c);
        return;
    }
    e.ahead = c;
}

int xess_prepare(uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh, bool native, uint32_t* in_w, uint32_t* in_h,
                 const char** why) {
    Library& l = lib();
    Engine& e = engine();
    if (!l.query) return *why = "Intel's library or its context is not there", -1;
    destroy_retired();
    const Context& c = e.ctx;
    const bool fits = c.c && c.width == ow && c.height == oh && (c.preset == xr::NATIVE_AA) == native && rw <= ow && rh <= oh &&
                      rw >= c.min_w && rh >= c.min_h;
    int made = 1;
    if (!fits) {
        if (e.ranges_w != ow || e.ranges_h != oh) ranges_for(ow, oh, e.ranges), e.ranges_w = ow, e.ranges_h = oh;
        const int preset = xr::preset_for(rw, rh, ow, oh, native, e.ranges);
        if (preset < 0)
            return *why = native ? "XeSS's Native AA takes only the output's own size"
                                 : "no XeSS preset takes this render size (3x smaller at the most)",
                   0;
        if (c.c) {
            if (c.width != ow || c.height != oh) logf("d3d12: Intel XeSS: made again: the output is %ux%u", ow, oh);
            else logf("d3d12: Intel XeSS: made again: the render size %ux%u needs %s", rw, rh, xr::kName[preset]);
        }
        retire();
        const auto t0 = std::chrono::steady_clock::now();
        xess_context_handle_t h = e.ahead ? std::exchange(e.ahead, nullptr) : create();
        if (!h) return *why = "its context was not made", -1;
        xess_d3d12_init_params_t ip{};
        ip.outputResolution = {ow, oh};
        ip.qualitySetting = (xess_quality_settings_t)xr::kQuality[preset];
        ip.initFlags = kInitFlags;
        // (its temporary storage and pipelines its own: no heaps, no pipeline library)
        const xess_result_t r = l.init(h, &ip);
        if (r != XESS_RESULT_SUCCESS) {
            logf("d3d12: Intel XeSS: not initialised for %ux%u, %s (%d, %s)", ow, oh, xr::kName[preset], (int)r, result_name(r));
            l.destroy(h);   // (never used on the GPU)
            return *why = "its context was not initialised", -1;
        }
        l.velocity_scale(h, 1.0f, 1.0f);   // (render pixels, towards the frame before: XeSS's own units and direction)
        l.jitter_scale(h, 1.0f, 1.0f);     // (render pixels, the projection's offset as XeSS's guide writes it)
        const double made_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        Context& n = e.ctx;
        n.c = h, n.width = ow, n.height = oh, n.preset = preset;
        n.min_w = preset == xr::NATIVE_AA ? ow : e.ranges[preset].min_w;
        n.min_h = preset == xr::NATIVE_AA ? oh : e.ranges[preset].min_h;
        xess_properties_t props{};
        const xess_2d_t o{ow, oh};
        const uint64_t memory = l.properties(h, &o, &props) == XESS_RESULT_SUCCESS
                                    ? props.tempBufferHeapSize + props.tempTextureHeapSize
                                    : 0;
        logf("d3d12: Intel XeSS: %s made for outputs of %ux%u, render sizes from %ux%u (%.1f ms of CPU; its temporary storage "
             "%llu MB)",
             xr::kName[preset], ow, oh, n.min_w, n.min_h, made_ms, (unsigned long long)(memory >> 20));
        e.in_w = e.in_h = 0;
        made = 2;
    }
    // (the inputs as large as the largest render size this context has had, never past the output: the game's dynamic
    // resolution makes them again only when it goes past them; XeSS reads the frame's part at the top left, inputWidth x
    // inputHeight)
    e.in_w = std::min(std::max(e.in_w, rw), ow), e.in_h = std::min(std::max(e.in_h, rh), oh);
    *in_w = e.in_w, *in_h = e.in_h;
    return made;
}

bool xess_execute(ID3D12GraphicsCommandList* l, const XessFrame& f) {
    Library& lb = lib();
    Engine& e = engine();
    if (!e.ctx.c) return false;
    xess_d3d12_execute_params_t p{};
    p.pColorTexture = f.color;
    p.pVelocityTexture = f.motion;
    p.pDepthTexture = f.depth;
    p.pOutputTexture = f.output;   // (exposure and responsive mask: none)
    p.jitterOffsetX = f.jitter[0], p.jitterOffsetY = f.jitter[1];   // (render pixels, x right and y down: the file's head)
    p.exposureScale = 1.0f;
    p.resetHistory = f.reset ? 1u : 0u;
    p.inputWidth = f.render_w, p.inputHeight = f.render_h;
    const xess_result_t r = lb.execute(e.ctx.c, l, &p);
    if (r != XESS_RESULT_SUCCESS) {
        logf("d3d12: Intel XeSS: its execution failed (%d, %s)", (int)r, result_name(r));
        return false;
    }
    // (the first evaluation, and the first resets: a camera cut each)
    if (e.evals++ == 0 || (f.reset && e.told_resets < 40))
        e.told_resets++, logf("d3d12: Intel XeSS: %ux%u -> %ux%u (%s), jitter %+.3f %+.3f px%s", f.render_w, f.render_h,
                              e.ctx.width, e.ctx.height, xr::kName[e.ctx.preset], f.jitter[0], f.jitter[1],
                              f.reset ? " (history reset)" : "");
    return true;
}

const char* xess_preset_name() {
    const Context& c = engine().ctx;
    return c.c && c.preset >= 0 && c.preset < xr::kPresets ? xr::kName[c.preset] : "none";
}

void xess_tidy(bool stop) {
    Engine& e = engine();
    if (stop) {
        retire();
        if (e.ahead) lib().destroy(std::exchange(e.ahead, nullptr));   // (never used on the GPU)
    }
    destroy_retired();
}

}  // namespace d3d
