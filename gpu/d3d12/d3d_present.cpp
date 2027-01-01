// (longshot) The Direct3D 12 back end's window: a flip-model swapchain, the presented texture copied into it, and the control
// bridge's frame counts and shots (host/control.c). M1 (docs/d3d12.md, section 10): the swapchain's buffers take the presented
// picture's size and format and DXGI stretches them to the window; the scaling pass (black bars, the aspect ratio) comes
// with the first shaders (M2).
#include "d3d_draw.h"
#include "d3d_framegen.h"
#include "d3d_hdr.h"
#include "d3d_options.h"
#include "d3d_recorder.h"
#include "d3d_ui.h"
#include "d3d_xefg.h"
#include "d3d_stall.h"
#include "d3d_xell.h"

#include "../vk/vk_fps.h"     // (the FPS counter's Breakdown: the present's waits)
#include "../vk/vk_paths.h"   // (log_path: the game folder's logs/)
#include "../vk/vk_present_rect.h"
#include <dcomp.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <thread>

namespace d3d {
namespace {

constexpr UINT kMaxBuffers = 8;
HWND window;
// (the Xbox: the renderer's window is the host's MkwVkWindow, not an HWND (a CoreWindow has none); the swapchain is a
// composition swapchain and DirectComposition (dcomp.dll, which the app answers - the path Dozen takes) shows it)
bool uwp;
constexpr uintptr_t kUwpWindowToken = 0x4C53;   // (the token the app's shim accepts in CreateTargetForHwnd)
// (the host's window object on the Xbox, gpu/vk/vk_api.h's MkwVkWindow: not defined for a Windows build of the back end,
// so the same layout is declared here; version 3)
struct UwpWindow {
    uint32_t version;
    int (*create_surface)(void* window, void* instance, void* surface_out);
    void (*drawable_size)(void* window, int* width, int* height);
    void* window;
    int (*refresh_mhz)(void* window);
    void (*desktop_size)(void* window, int* width, int* height);
};
constexpr uint32_t kUwpWindowVersion = 3;
std::atomic<const UwpWindow*> uwp_window{nullptr};   // (the host's, kept for the run: its refresh is asked again)
Ref<IDCompositionDevice> uwp_dcomp;
Ref<IDCompositionTarget> uwp_target;
Ref<IDCompositionVisual> uwp_visual;
// (never released: released by the static destructors at the process's exit, it raised an exception in DXGI, and the crash
// handler logged a crash at each quit; the process's end frees it)
Ref<IDXGISwapChain3>& swap = *new Ref<IDXGISwapChain3>;
HANDLE waitable;
UINT sw_w, sw_h;
DXGI_FORMAT sw_format = DXGI_FORMAT_R8G8B8A8_UNORM;
bool sw_hdr;   // (its colours are HDR10's: d3d_hdr.cpp)
Ref<ID3D12Resource> buffers[kMaxBuffers];
D3D12_CPU_DESCRIPTOR_HANDLE buffer_views[kMaxBuffers];
UINT latency_set;   // (the frame latency the swapchain was given)

// RX_D3D12_SWAP_BUFFERS: the swapchain's buffers, 3 by default, 2 to 8; read once
UINT swap_buffers() {
    static const UINT n = (UINT)std::clamp(env_int("RX_D3D12_SWAP_BUFFERS", 3), 2, (int)kMaxBuffers);
    return n;
}

// RX_D3D12_FRAME_LATENCY: the frames the swapchain lets wait on the GPU and the screen before the present waits (its frame
// latency waitable object), 2 by default, 1 to 16; 0: the present does not wait for it (the rings' own waits hold the CPU
// back). HOS_AB may flip it (host->ab_value), the swapchain given it again at the present that sees it change
UINT frame_latency() {
    static const int env = std::clamp(env_int("RX_D3D12_FRAME_LATENCY", 2), 0, 16);
    const bool ab = host && host->ab_value;
    return (UINT)(ab ? std::clamp(host->ab_value("RX_D3D12_FRAME_LATENCY", env), 0, 16) : env);
}
std::atomic<int64_t> presents{0};
std::atomic<int> shown_w{0}, shown_h{0};

struct Shot {
    std::string path;
    int64_t after;
    void (*done)(void* ctx, int64_t present, int ok);
    void* ctx;
};
std::deque<Shot> shots;   // (replay_mu)

/// RX_VK_FRAME_TRACE=1 (the Vulkan back end's switch, which dev.py ab sets and reads, as perf.py ab does): a line a present in
/// logs/longshot_frames.csv (frames.csv in HOS_PROFILE_DIR's folder when that is set), the frame present to present and what
/// the replay did in it. The Vulkan trace's names where the meaning is the same: pipe_waits and pipe_wait_ms the replay's
/// waits for translations and pipelines (kWorkWaitProgram, kWorkWaitPipeline), left_out the draws, dispatches and mesh draws
/// left out while theirs were made, translate_ms and pipelines_ms the time translating programs and making pipelines, on the
/// workers too (dev.py ab's cold frames), uploads, upload_mb and uploads_ms the texture uploads and their time, at_ns the
/// present on the host's clock,
/// ab_side the frame's side in an A/B within the run (HOS_AB, host/hos_ab.c: -1 none, 0 or 1, 2 or 3 in a transition). Then
/// the back end's own: replay_ms its runs' time (run), draws the draws seen in the op stream (drawn or not: draws_recorded),
/// dispatches those recorded (dispatches_recorded), ring_wait_ms its waits for ring space, lists the command lists sent and
/// send_ms their sending (cmd_flush: each closed, the bounce's copies back recorded, sent); slot_wait_ms (the Vulkan trace's
/// name) the replay's waits for a list's slot, all of them in flight; present_lock_ms the present's wait for the replay's lock,
/// present_ms the present under it up to its line (its hold, the menu, its list sent, the swapchain's Present), menu_ms the
/// menu's frame (menu_frame), frame_end_ms the last present's end, after its line (draws_frame_end, textures_frame,
/// diag_present), collect_ms the CPU's writes collected at the submits (memory_collect_written). Then the Vulkan trace's again, so
/// that a slow frame's time is found: the game's frame as the FPS counter's Breakdown split it (vk_fps.cpp fps_last_frame, the
/// frame api_present ended: game_ms the game's code, render_ms the renderer's entries less their waits, gpu_wait_ms the
/// swapchain's latency wait (the frames before on the GPU), pace_ms the swapchain's Present and XeLL's sleep,
/// wait_render_ms and wait_gpu_ms the game's fence waits for work not replayed yet or not run yet, wait_main_ms a present's
/// wait for a queue stopped at a wait), and the game's main thread over the frame (MkwVkHost main_thread_times, from a host
/// that has it; else 0): main_cpu_ms on the CPU, main_blocked_ms blocked in waits and sleeps, main_vcore_ms waiting for a
/// virtual core. Then the replay's runs (d3d_replay.cpp work_ran's RunDetail, on with the trace: run_detail_on): replay_runs
/// how many, replay_cpu_ms the time the replaying thread ran on a CPU in them (its cycles over the time stamp counter's, times
/// each run's time; the rest of replay_ms is the waits named above and time off the CPU), replay_slow_ms their time begun on
/// a core of a kind slower than the CPU's fastest (a hybrid CPU's efficiency cores), replay_watcher_ms their time on the watcher;
/// pools_opened and pool_open_ms the game's memory pools opened in place and their time (kWorkPoolOpen, within the replay's)
struct FrameTrace {
    FILE* f = nullptr;
    int64_t last_ns = 0, last_at = 0;
    WorkTotals last{};
    int64_t last_mt[3] = {0, 0, 0};   // (the main thread's sums at the last present)
    int64_t last_draws = 0, last_dispatches = 0;

    static const char* header() {
        return "frame,ms,pipe_waits,pipe_wait_ms,left_out,translate_ms,pipelines_ms,uploads,upload_mb,uploads_ms,replay_ms,"
               "draws,dispatches,ring_wait_ms,lists,send_ms,slot_wait_ms,present_lock_ms,present_ms,menu_ms,frame_end_ms,"
               "collect_ms,game_ms,render_ms,"
               "gpu_wait_ms,pace_ms,wait_render_ms,wait_gpu_ms,wait_main_ms,main_cpu_ms,main_blocked_ms,main_vcore_ms,at_ns,"
               "ab_side,replay_runs,replay_cpu_ms,replay_slow_ms,replay_watcher_ms,pools_opened,pool_open_ms\n";
    }
    /// (replay_mu) The present's line, number the present's and now_ns on work_clock: none at the first present, then the frame
    /// since the last present
    void present(int64_t number, int64_t now_ns) {
        if (!f) return;
        const int64_t at = host->now_ns ? host->now_ns() : 0;
        const WorkTotals t = work_totals();
        namespace fs = mkwvk::fps_stats;
        const fs::Frame ff = mkwvk::fps_last_frame();
        int64_t mt[3] = {0, 0, 0};
        if (host->main_thread_times) host->main_thread_times(mt);
        const int64_t draws = draws_recorded(), dispatches = dispatches_recorded();
        if (last_ns) {
            const auto n = [&](Work k) { return (long long)(t.n[k] - last.n[k]); };
            const auto ms = [&](Work k) { return (double)(t.ns[k] - last.ns[k]) / 1e6; };
            // (the frame from the last present to this one, by its end)
            const int side = host->ab_frame ? host->ab_frame(last_at, at) : -1;
            fprintf(f, "%lld,%.2f,%lld,%.2f,%lld,%.2f,%.2f,%lld,%.2f,%.2f,%.2f,%lld,%lld,%.2f,%lld,%.2f,%.2f,%.2f,%.2f,%.2f,"
                       "%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%lld,%d,%lld,%.2f,%.2f,%.2f,%lld,%.2f\n", (long long)number,
                    (double)(now_ns - last_ns) / 1e6, n(kWorkWaitProgram) + n(kWorkWaitPipeline),
                    ms(kWorkWaitProgram) + ms(kWorkWaitPipeline), n(kWorkLeftPending) + n(kWorkLeftDispatch) + n(kWorkLeftMesh),
                    ms(kWorkTranslate), ms(kWorkPipeline) + ms(kWorkCompute), n(kWorkUpload),
                    (double)(t.amount[kWorkUpload] - last.amount[kWorkUpload]) / 1048576.0, ms(kWorkUpload),
                    (double)(t.replay - last.replay) / 1e6, (long long)(draws - last_draws),
                    (long long)(dispatches - last_dispatches), ms(kWorkRingWait), n(kWorkSend), ms(kWorkSend), ms(kWorkSlotWait), ms(kWorkPresentLock), ms(kWorkPresent),
                    ms(kWorkMenu), ms(kWorkFrameEnd), ms(kWorkCollect), ff.part[fs::kGame], ff.part[fs::kRender],
                    ff.part[fs::kGpuWait], ff.part[fs::kPace], ff.part[fs::kWaitRender], ff.part[fs::kWaitGpu],
                    ff.part[fs::kWaitMain], (double)(mt[2] - last_mt[2]) / 1e6, (double)(mt[1] - last_mt[1]) / 1e6,
                    (double)(mt[0] - last_mt[0]) / 1e6, (long long)at, side, (long long)(t.runs - last.runs),
                    (double)(t.replay_cpu - last.replay_cpu) / 1e6, (double)(t.replay_slow - last.replay_slow) / 1e6,
                    (double)(t.replay_watcher - last.replay_watcher) / 1e6, n(kWorkPoolOpen), ms(kWorkPoolOpen));
            if (number % 60 == 0) fflush(f);   // (dev.py ab reads it while the game runs)
        }
        last_ns = now_ns, last_at = at, last = t;
        std::memcpy(last_mt, mt, sizeof mt);
        last_draws = draws, last_dispatches = dispatches;
    }
};

/// RX_VK_FRAME_LOG=<file> (the Vulkan back end's switch: the Test Farm's frame-time probe sets it and reads the file): one
/// CSV line a present, the frame, the seconds since the first and the frame time in ms, as gpu/vk/vk_replay.cpp
/// frame_log_present writes it; taken once the present is on the swapchain
void frame_log_present() {
    static FILE* fl = getenv("RX_VK_FRAME_LOG") ? std::fopen(getenv("RX_VK_FRAME_LOG"), "w") : nullptr;
    static std::chrono::steady_clock::time_point first, prev;
    static uint64_t frames;
    if (!fl) return;
    const auto t = std::chrono::steady_clock::now();
    if (!frames) first = prev = t, std::fputs("frame,time_s,frametime_ms\n", fl);
    std::fprintf(fl, "%llu,%.4f,%.3f\n", (unsigned long long)frames, std::chrono::duration<double>(t - first).count(),
                 std::chrono::duration<double, std::milli>(t - prev).count());
    prev = t;
    if (++frames % 60 == 0) std::fflush(fl);
}

FrameTrace frame_trace_open() {
    FrameTrace t;
    if (!env_on("RX_VK_FRAME_TRACE")) return t;
    const char* dir = getenv("HOS_PROFILE_DIR");   // (host/profiling.c: HOS_PROFILE=1's folder for the run)
    const std::string path = dir && *dir ? std::string(dir) + "/frames.csv" : mkwvk::log_path("longshot_frames.csv");
    t.f = fopen(path.c_str(), "w");
    if (t.f) fputs(FrameTrace::header(), t.f);
    if (t.f) run_detail_on();
    logf(t.f ? "d3d12: the frame trace is on (RX_VK_FRAME_TRACE=1): a line a present in %s"
             : "d3d12: the frame trace's file could not be made: %s",
         dir && *dir ? "the profile folder's frames.csv" : "logs/longshot_frames.csv");
    return t;
}

// (XeSS Frame Generation's proxy swapchain without the frame latency waitable object: it paces the frames itself, through XeLL)
// (the Xbox's composition swapchain: neither. ResizeBuffers takes only the flags the swapchain was made with: with others
// it fails, the buffers let go for it stay gone, and the game plays to a black screen)
UINT swap_flags(bool proxy) {
    if (uwp) return 0;
    return (proxy ? 0 : DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) |
           (dev.tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
}

bool buffers_get() {
    for (UINT i = 0; i < swap_buffers(); i++) {
        if (!device_ok(swap->GetBuffer(i, IID_PPV_ARGS(buffers[i].put())), "IDXGISwapChain::GetBuffer")) return false;
        if (!buffer_views[i].ptr && !rtv_heap.alloc(&buffer_views[i])) return false;
        view_rtv(buffers[i].get(), nullptr, buffer_views[i]);
    }
    return true;
}

// (the Xbox: hand the composition swapchain to the app through dcomp.dll; the app's dcomp shim answers
// DCompositionCreateDevice and its Commit shows the swapchain on the CoreWindow's composition tree)
bool uwp_show(IDXGISwapChain1* sc) {
    using CreateFn = HRESULT(WINAPI*)(IUnknown*, REFIID, void**);
    static CreateFn create = [] {
        HMODULE m = LoadLibraryA("dcomp.dll");
        return m ? (CreateFn)(void*)GetProcAddress(m, "DCompositionCreateDevice") : nullptr;
    }();
    if (!create) {
        logf("d3d12: dcomp.dll (DirectComposition, the app's) is not here: the Xbox swapchain cannot be shown");
        return false;
    }
    if (!device_ok(create(nullptr, __uuidof(IDCompositionDevice), (void**)uwp_dcomp.put()), "DCompositionCreateDevice") ||
        !device_ok(uwp_dcomp->CreateTargetForHwnd((HWND)(uintptr_t)kUwpWindowToken, TRUE, uwp_target.put()),
                   "IDCompositionDevice::CreateTargetForHwnd") ||
        !device_ok(uwp_dcomp->CreateVisual(uwp_visual.put()), "IDCompositionDevice::CreateVisual") ||
        !device_ok(uwp_target->SetRoot(uwp_visual.get()), "IDCompositionTarget::SetRoot") ||
        !device_ok(uwp_visual->SetContent(sc), "IDCompositionVisual::SetContent") ||
        !device_ok(uwp_dcomp->Commit(), "IDCompositionDevice::Commit"))
        return false;
    return true;
}

bool swap_make(UINT w, UINT h) {
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = w;
    d.Height = h;
    d.Format = sw_format;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = swap_buffers();
    d.Scaling = DXGI_SCALING_STRETCH;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    d.Flags = swap_flags(true);
    if (uwp) {
        // (the Xbox: a composition swapchain; DirectComposition shows it on the CoreWindow)
        // (opaque: the copied picture's alpha is whatever the game left there, and the launcher's page is under it)
        Ref<IDXGISwapChain1> s1;
        if (!device_ok(dev.factory->CreateSwapChainForComposition(dev.queue.get(), &d, nullptr, s1.put()),
                       "CreateSwapChainForComposition") ||
            !device_ok(s1->QueryInterface(IID_PPV_ARGS(swap.put())), "IDXGISwapChain3"))
            return false;
        if (!uwp_show(s1.get())) return false;
        waitable = nullptr;
        sw_w = w, sw_h = h;
        menu_swapchain_made();
        return buffers_get();
    }
    if (xefg_swap_make(window, d, swap.put())) {   // (RX_D3D12_XEFG: XeSS-FG's swapchain in its place, d3d_xefg.cpp)
        dev.factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
        waitable = nullptr;
        sw_w = w, sw_h = h;
        menu_swapchain_made();
        return buffers_get();
    }
    d.Flags = swap_flags(false);
    Ref<IDXGISwapChain1> s1;
    if (!device_ok(dev.factory->CreateSwapChainForHwnd(dev.queue.get(), window, &d, nullptr, nullptr, s1.put()),
                   "CreateSwapChainForHwnd") ||
        !device_ok(s1->QueryInterface(IID_PPV_ARGS(swap.put())), "IDXGISwapChain3"))
        return false;
    dev.factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);   // (the host's fullscreen)
    latency_set = std::max(1u, frame_latency());
    swap->SetMaximumFrameLatency(latency_set);
    waitable = swap->GetFrameLatencyWaitableObject();
    sw_w = w, sw_h = h;
    menu_swapchain_made();
    return buffers_get();
}

// (replay_mu) the buffers in another size, format or colours: with the GPU done with them
bool swap_resize(UINT w, UINT h, DXGI_FORMAT f, bool hdr) {
    gpu_wait(cmd_flush());
    rec::settle();   // (the recorder holds a buffer until it made its view: a second resize in one present failed on it)
    for (auto& b : buffers) b.reset();
    if (!device_ok(swap->ResizeBuffers(swap_buffers(), w, h, f, swap_flags(xefg_proxy())), "IDXGISwapChain::ResizeBuffers")) {
        buffers_get();   // (as they were: the overlays, and the next picture's try, have buffers)
        return false;
    }
    sw_w = w, sw_h = h, sw_format = f;
    logf("d3d12: the swapchain's buffers are %ux%u now (DXGI format %d)", w, h, (int)f);
    sw_hdr = hdr_colours(swap.get(), hdr) && hdr;   // (after each ResizeBuffers)
    menu_swapchain_made();
    return buffers_get();
}

// The swapchain format a texture of format f copies into as it is (the same bytes); UNKNOWN when none
DXGI_FORMAT swap_format_for(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_UNORM: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

void barrier(ID3D12GraphicsCommandList* c, ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    c->ResourceBarrier(1, &b);
}

float half_to_float(uint16_t h) {
    const uint32_t sign = (h >> 15) & 1, exp = (h >> 10) & 31, man = h & 1023;
    float v;
    if (exp == 0) v = std::ldexp((float)man, -24);
    else if (exp == 31) v = man ? 0.0f : INFINITY;
    else v = std::ldexp((float)(man | 1024), (int)exp - 25);
    return sign ? -v : v;
}

// The shot's pixels as 8-bit RGB, from a copy of the picture in format f, pitch bytes a row
std::vector<uint8_t> to_rgb(const uint8_t* src, uint32_t w, uint32_t h, uint32_t pitch, DXGI_FORMAT f) {
    std::vector<uint8_t> rgb((size_t)w * h * 3);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t* row = src + (size_t)y * pitch;
        uint8_t* out = rgb.data() + (size_t)y * w * 3;
        for (uint32_t x = 0; x < w; x++, out += 3) {
            switch (f) {
            case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                out[0] = row[x * 4 + 2], out[1] = row[x * 4 + 1], out[2] = row[x * 4];
                break;
            case DXGI_FORMAT_R10G10B10A2_UNORM: {
                uint32_t v;
                memcpy(&v, row + x * 4, 4);
                out[0] = (uint8_t)((v & 1023) >> 2), out[1] = (uint8_t)(((v >> 10) & 1023) >> 2),
                out[2] = (uint8_t)(((v >> 20) & 1023) >> 2);
                break;
            }
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
                for (int c = 0; c < 3; c++) {
                    uint16_t v;
                    memcpy(&v, row + x * 8 + c * 2, 2);
                    out[c] = (uint8_t)(std::clamp(half_to_float(v), 0.0f, 1.0f) * 255.0f + 0.5f);
                }
                break;
            default:
                out[0] = row[x * 4], out[1] = row[x * 4 + 1], out[2] = row[x * 4 + 2];
                break;
            }
        }
    }
    return rgb;
}

// A PNG of 8-bit RGB pixels, its image data in stored (uncompressed) deflate blocks, as the Vulkan back end's shots
bool write_png(const std::wstring& path, const uint8_t* rgb, uint32_t w, uint32_t h) {
    static uint32_t crc_table[256];
    static std::once_flag once;
    std::call_once(once, [] {
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t c = n;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[n] = c;
        }
    });
    std::vector<uint8_t> raw;   // (each row: filter 0, then its pixels)
    raw.reserve((size_t)h * (w * 3 + 1));
    for (uint32_t y = 0; y < h; y++) {
        raw.push_back(0);
        raw.insert(raw.end(), rgb + (size_t)y * w * 3, rgb + (size_t)(y + 1) * w * 3);
    }
    std::vector<uint8_t> z{0x78, 0x01};
    uint32_t a = 1, b = 0;
    for (uint8_t v : raw) a = (a + v) % 65521, b = (b + a) % 65521;
    for (size_t at = 0; at < raw.size() || at == 0;) {
        const size_t n = std::min<size_t>(raw.size() - at, 65535);
        const bool last = at + n >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back((uint8_t)(n & 255)), z.push_back((uint8_t)(n >> 8));
        z.push_back((uint8_t)(~n & 255)), z.push_back((uint8_t)((~n >> 8) & 255));
        z.insert(z.end(), raw.begin() + (ptrdiff_t)at, raw.begin() + (ptrdiff_t)(at + n));
        at += n;
        if (last) break;
    }
    const uint32_t adler = b << 16 | a;
    for (int s = 24; s >= 0; s -= 8) z.push_back((uint8_t)(adler >> s));
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    auto chunk = [&](const char* type, const uint8_t* data, size_t n) {
        const uint8_t len[4] = {(uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
        fwrite(len, 1, 4, f);
        fwrite(type, 1, 4, f);
        if (n) fwrite(data, 1, n, f);
        uint32_t c = 0xFFFFFFFFu;
        for (int i = 0; i < 4; i++) c = crc_table[(c ^ (uint8_t)type[i]) & 255] ^ (c >> 8);
        for (size_t i = 0; i < n; i++) c = crc_table[(c ^ data[i]) & 255] ^ (c >> 8);
        c ^= 0xFFFFFFFFu;
        const uint8_t crc[4] = {(uint8_t)(c >> 24), (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c};
        fwrite(crc, 1, 4, f);
    };
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    fwrite(signature, 1, 8, f);
    const uint8_t ihdr[13] = {(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w,
                              (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h, 8, 2, 0, 0, 0};
    chunk("IHDR", ihdr, sizeof ihdr);
    chunk("IDAT", z.data(), z.size());
    chunk("IEND", nullptr, 0);
    const bool ok = !ferror(f);
    return fclose(f) == 0 && ok;
}

// (replay_mu) the picture's region copied into a readback buffer for the shots waiting; their files are written once the GPU
// is done (retire_add's after), on a thread of their own. buffer (RX_D3D12_SHOT_MENU): the swapchain's, in PRESENT, the
// picture with the Insert menu's overlays drawn over it (r.w x r.h, its size), copied instead
std::function<void()> shots_take(Target* src, const mkwvk::PresentSourceRect& r, int64_t number, ID3D12Resource* buffer) {
    std::vector<Shot> taking;
    while (!shots.empty() && shots.front().after < number) taking.push_back(shots.front()), shots.pop_front();
    if (taking.empty()) return nullptr;
    const DXGI_FORMAT format = buffer ? sw_format : src->format;
    const uint32_t bpp = format_bytes(format);
    const UINT pitch = (r.w * bpp + 255u) & ~255u;
    auto rb = std::make_shared<Ref<ID3D12Resource>>();
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = (UINT64)pitch * r.h;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    ID3D12GraphicsCommandList* c = cmd();
    if (!bpp || !c ||
        !device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                    IID_PPV_ARGS(rb->put())),
                   "CreateCommittedResource (a shot's readback)")) {
        for (const Shot& s : taking) s.done(s.ctx, number, 0);
        return nullptr;
    }
    if (buffer)
        barrier(c, buffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    else
        target_state(src, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
    to.pResource = rb->get();
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint.Footprint = {format, r.w, r.h, 1, pitch};
    from.pResource = buffer ? buffer : src->res.get();
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const D3D12_BOX box = buffer ? D3D12_BOX{0, 0, 0, r.w, r.h, 1} : D3D12_BOX{r.x, r.y, 0, r.x + r.w, r.y + r.h, 1};
    c->CopyTextureRegion(&to, 0, 0, 0, &from, &box), list_copied();
    if (buffer) barrier(c, buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    const uint32_t w = r.w, h = r.h;
    return [rb, taking, w, h, pitch, format, number] {
        void* p = nullptr;
        const D3D12_RANGE whole{0, (SIZE_T)pitch * h};
        if (FAILED((*rb)->Map(0, &whole, &p)) || !p) {
            for (const Shot& s : taking) s.done(s.ctx, number, 0);
            return;
        }
        std::vector<uint8_t> rgb = to_rgb(static_cast<const uint8_t*>(p), w, h, pitch, format);
        const D3D12_RANGE none{0, 0};
        (*rb)->Unmap(0, &none);
        std::thread([taking, rgb = std::move(rgb), w, h, number] {
            for (const Shot& s : taking) {
                const std::wstring path = widen(s.path.c_str()), tmp = path + L".tmp";
                const bool ok = write_png(tmp, rgb.data(), w, h) && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
                if (!ok) DeleteFileW(tmp.c_str());
                s.done(s.ctx, number, ok ? 1 : 0);
            }
        }).detach();
    };
}

// (replay_mu) a present of a texture with no picture to copy (depth, multisampled, or of a format no swapchain takes as it is:
// the window shows black): the shots due answered now, as not written, so none waits for a picture that may not come and
// shot() goes on taking new ones (the Vulkan back end blits any format into its shots). A present of no texture leaves them
// for the next picture, as the Vulkan back end's present with no image does. Returns nothing to run after the GPU
std::function<void()> shots_unwritten(const nvn_tex* t, const Target* src, int64_t number) {
    if (!t) return nullptr;
    int n = 0;
    while (!shots.empty() && shots.front().after < number) {
        const Shot s = shots.front();
        shots.pop_front();
        s.done(s.ctx, number, 0);
        n++;
    }
    static int logged;
    if (n && logged++ < 8)
        logf("d3d12: present %lld has no picture to copy (%s): %d shot%s not written", (long long)number,
             !src ? "no render target of its format" : src->depth ? "a depth texture"
             : src->d.samples > 1 ? "multisampled" : "a format no swapchain takes as it is, or no region", n, n == 1 ? "" : "s");
    return nullptr;
}

}  // namespace

bool present_start(void* hwnd) {
    // (the Xbox: the host passes its MkwVkWindow*, not an HWND - a CoreWindow has none; a composition swapchain is made
    // and shown through DirectComposition)
    if (hwnd && !IsWindow(static_cast<HWND>(hwnd)) && *static_cast<const uint32_t*>(hwnd) == kUwpWindowVersion) {
        auto* win = static_cast<UwpWindow*>(hwnd);
        int ww = 0, hh = 0;
        if (win->drawable_size) win->drawable_size(win->window, &ww, &hh);
        uwp = true;
        uwp_window = win;
        window = nullptr;
        std::lock_guard<std::mutex> lk(replay_mu);
        return swap_make((UINT)std::max(1, ww), (UINT)std::max(1, hh));
    }
    uwp = false;
    window = static_cast<HWND>(hwnd);
    if (!window) {
        logf("d3d12: no window: the presents are made, and only shots show them");
        return true;
    }
    // (XeSS Frame Generation, which starts XeLL for itself, then XeLL as RX_D3D12_XELL asks: before the swapchain, which
    // XeSS-FG makes)
    xefg_start();
    // (RX_D3D12_XELL over the Intel XeLL row: 1 latency reduction, 2 its markers alone, 0 none; XeSS-FG started it already)
    const int xell = env_int("RX_D3D12_XELL", options_xell() ? 1 : 0);
    xell_start(xell == 1 ? XellMode::kReduce : xell == 2 ? XellMode::kMarkers : XellMode::kOff);
    RECT rc{};
    GetClientRect(window, &rc);
    std::lock_guard<std::mutex> lk(replay_mu);
    return swap_make((UINT)std::max<LONG>(1, rc.right - rc.left), (UINT)std::max<LONG>(1, rc.bottom - rc.top));
}

// (a start that failed: host/rx_backend.c makes Vulkan's swapchain on the same window next, which a flip-model swapchain of
// this back end's still holding it refuses. The buffers and our reference first, then XeSS-FG's context, whose swapchain is
// let go with it (Intel: no reference to it left), then XeLL's. RTV slots stay with the device)
void present_stop() {
    std::lock_guard<std::mutex> lk(replay_mu);
    for (auto& b : buffers) b.reset();
    if (waitable) CloseHandle(waitable), waitable = nullptr;
    swap.reset();
    uwp_visual.reset();
    uwp_target.reset();
    uwp_dcomp.reset();
    uwp = false;
    xefg_stop();
    xell_stop();
    window = nullptr;
}

void present_resize(int, int) {}   // (DXGI stretches the buffers to the window: M1)

HWND present_window() { return window; }

int present_refresh_mhz() {
    if (const UwpWindow* w = uwp_window.load()) return w->refresh_mhz ? w->refresh_mhz(w->window) : 0;
    static std::atomic<int> cached{0};
    static std::atomic<int64_t> asked_at{0};
    const int64_t now =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const int64_t last = asked_at.load(std::memory_order_relaxed);
    if (!window || (last && now - last < 1000)) return cached.load(std::memory_order_relaxed);
    asked_at.store(now, std::memory_order_relaxed);
    int mhz = 0;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &mi) &&
        EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)   // (59, 119...: 59.94, 119.88)
        mhz = (dm.dmDisplayFrequency + 1) % 6 == 0 ? (int)((dm.dmDisplayFrequency + 1) * 1000000ull / 1001)
                                                    : (int)dm.dmDisplayFrequency * 1000;
    cached.store(mhz, std::memory_order_relaxed);
    return mhz;
}

static bool memory_use(DXGI_MEMORY_SEGMENT_GROUP group, uint64_t* used, uint64_t* budget) {
    Ref<IDXGIAdapter3> a3;
    DXGI_QUERY_VIDEO_MEMORY_INFO m{};
    if (!dev.adapter || FAILED(dev.adapter->QueryInterface(IID_PPV_ARGS(a3.put()))) ||
        FAILED(a3->QueryVideoMemoryInfo(0, group, &m)) || !m.Budget)
        return false;
    *used = m.CurrentUsage, *budget = m.Budget;
    return true;
}
bool system_memory_use(uint64_t* used, uint64_t* budget) { return memory_use(DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, used, budget); }
bool video_memory_use(uint64_t* used, uint64_t* budget) { return memory_use(DXGI_MEMORY_SEGMENT_GROUP_LOCAL, used, budget); }

/// The made frame on the screen for `refreshes` of it, the menu's overlays over it as over the game's own. false: not shown
static bool present_between(pass_image::Image& im, const mkwvk::PresentSourceRect& r, unsigned refreshes, int64_t* blocked) {
    const UINT i = swap->GetCurrentBackBufferIndex();
    ID3D12GraphicsCommandList* c = cmd();
    if (!c || !buffers[i]) return false;
    const auto state = [&](D3D12_RESOURCE_STATES to) {
        std::vector<D3D12_RESOURCE_BARRIER> b;
        if (ID3D12GraphicsCommandList* l = cmd()) pass_image::to(im, to, b), pass_image::flush_barriers(l, b);
    };
    if (sw_hdr) {
        if (!hdr_draw({im.res.get(), im.format, 0, 0, im.width, im.height, state}, buffers[i].get())) return false;
    } else {
        state(D3D12_RESOURCE_STATE_COPY_SOURCE);
        barrier(c, buffers[i].get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
        c->CopyResource(buffers[i].get(), im.res.get()), list_copied();
        barrier(c, buffers[i].get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
    }
    menu_frame(buffers[i].get(), buffer_views[i], sw_format, sw_w, sw_h, r.w, r.h);
    const uint64_t gpu = cmd_flush();
    rec::settle();
    ui_sent(gpu);
    if (dev.lost) return false;
    const int64_t at = work_clock();
    HRESULT hr;
    {
        mkwvk::FpsWait fw(mkwvk::fps_stats::kPace);
        const Waiting why("the console's present of a made frame");
        hr = swap->Present(refreshes, 0);
    }
    *blocked = work_clock() - at;
    if (hr != DXGI_STATUS_OCCLUDED) device_ok(hr, "IDXGISwapChain::Present (a made frame)");
    return true;
}

void present(const nvn_tex* t, const int crop[4]) {
    static FrameTrace trace = frame_trace_open();   // (RX_VK_FRAME_TRACE: replay_mu)
    xell_present_begins();   // (XeLL: the frame's simulation ends, its submission starts)
    // (at most RX_D3D12_FRAME_LATENCY frames queued, 2 by default: the swapchain's latency. Not with XeLL's latency reduction
    // on, which paces the frames: Intel asks for no other pacing beside it)
    // (frame generation presents twice a frame: two waits, a made frame's too, or the object counts up and holds nothing back any more;
    // and one more may be queued, so that a whole frame of the game's still can)
    static bool made_wait = false;   // (a made frame was presented and not waited for)
    int64_t waited = 0;
    if (const UINT n = waitable && !xell_paces() && frame_latency() ? frame_latency() + (framegen_wanted() ? 1 : 0) : 0) {
        if (n != latency_set && SUCCEEDED(swap->SetMaximumFrameLatency(n))) latency_set = n;
        // (the FPS counter's Breakdown: the frames before on the GPU, as the Vulkan back end's frame fence; the present itself
        // waits for no vsync unless the V-Sync row says On, options_vsync_now)
        mkwvk::FpsWait fw(mkwvk::fps_stats::kGpuWait);
        const int64_t wait_at = work_clock();
        if (std::exchange(made_wait, false)) WaitForSingleObjectEx(waitable, 1000, TRUE);
        WaitForSingleObjectEx(waitable, 1000, TRUE);
        waited = work_clock() - wait_at;
    }
    {
        const int64_t lock_at = work_clock();   // (the frame trace's present_lock_ms and present_ms)
        std::unique_lock<std::mutex> lk(replay_mu);
        const int64_t locked_at = work_clock();
        work_add(kWorkPresentLock, locked_at - lock_at);
        ReplayPin pin;      // (RX_D3D12_REPLAY_PIN=1: the frame's last replays and the present on the replay's core)
        present_hold(lk);   // (as the Vulkan back end: a queue stopped at a wait is waited for, then goes on at a present)
        const uint64_t value = push_value();
        present_anchor();
        const int64_t number = presents.load() + 1;
        // (made cleared to 0 when the game never drew it: a black frame, as the Vulkan back end's)
        Target* src = target_for(t);
        if (draw_log_on() && t)
            logf("d3d12: present %lld: %#llx %ux%u fmt %#x%s", (long long)presents.load(), (unsigned long long)t->gpu, t->d.width,
                 t->d.height, (unsigned)t->d.format, src && src->drawn ? "" : " (never drawn)");
        mkwvk::PresentSourceRect r{0, 0, 0, 0};
        if (src && !src->depth && std::max(src->d.samples, 1) == 1) {
            r = mkwvk::present_source_rect(src->d.width, src->d.height, crop);
            if (src->phys_w && src->phys_h && (src->phys_w != src->d.width || src->phys_h != src->d.height)) {
                r.x = std::min<uint32_t>(src->phys_w, (uint32_t)(r.x * src->scale_x + 0.5f));
                r.y = std::min<uint32_t>(src->phys_h, (uint32_t)(r.y * src->scale_y + 0.5f));
                r.w = std::min<uint32_t>(src->phys_w - r.x, std::max<uint32_t>(1, (uint32_t)(r.w * src->scale_x + 0.5f)));
                r.h = std::min<uint32_t>(src->phys_h - r.y, std::max<uint32_t>(1, (uint32_t)(r.h * src->scale_y + 0.5f)));
            }
        }
        const DXGI_FORMAT family = src ? swap_format_for(src->format) : DXGI_FORMAT_UNKNOWN;
        const bool picture = src && r.w && r.h && family != DXGI_FORMAT_UNKNOWN;
        diag_pass(Pass::present);
        FramegenPace pace;
        bool between = false;   // (a made frame was presented before the game's)
        int64_t blocked = 0;    // (the time the frame's presents waited)
        ID3D12Resource* drawn_over = nullptr;   // (RX_D3D12_SHOT_MENU: the buffer the picture and the overlays went to)
        if (swap && !dev.lost) {
            // (the HDR row: the picture drawn into an HDR10 swapchain, d3d_hdr.cpp; else copied into one of its own format. Without a
            // picture the swapchain stays as it is)
            bool hdr = hdr_present(swap.get(), uwp, xefg_proxy(), picture ? r.w : 0, picture ? r.h : 0);
            const auto fits = [&] {
                return r.w == sw_w && r.h == sw_h && hdr == sw_hdr && (hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : family) == sw_format;
            };
            if (picture && !fits() && swap_resize(r.w, r.h, hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : family, hdr) && hdr && !sw_hdr)
                hdr = false, swap_resize(r.w, r.h, family, false);   // (HDR10's colours were refused: SDR from this picture on)
            const bool shown = picture && fits();
            // (frame generation: the frame half way between the one before and this one is presented first, d3d_framegen.cpp)
            if (pass_image::Image* const half = framegen_frame(shown ? src : nullptr, r, number - 1, &pace)) {
                between = present_between(*half, r, pace.made, &blocked);
                diag_pass(Pass::present);
            }
            const UINT i = swap->GetCurrentBackBufferIndex();
            ID3D12GraphicsCommandList* c = cmd();
            const bool drawn = shown && sw_hdr && c && buffers[i] &&
                               hdr_draw({src->res.get(), family, r.x, r.y, r.w, r.h, [src](D3D12_RESOURCE_STATES to) { target_state(src, to); }},
                                        buffers[i].get());
            if (drawn) c = cmd();   // (its views may have sent the list on)
            if (c && buffers[i] && !drawn) {
                if (shown && !sw_hdr) {
                    target_state(src, D3D12_RESOURCE_STATE_COPY_SOURCE);
                    barrier(c, buffers[i].get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
                    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
                    to.pResource = buffers[i].get();
                    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    from.pResource = src->res.get();
                    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    const D3D12_BOX box{r.x, r.y, 0, r.x + r.w, r.y + r.h, 1};
                    c->CopyTextureRegion(&to, 0, 0, 0, &from, &box), list_copied();
                    barrier(c, buffers[i].get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
                } else {
                    barrier(c, buffers[i].get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
                    const float black[4] = {0, 0, 0, 1};
                    c->ClearRenderTargetView(buffer_views[i], black, 0, nullptr);
                    barrier(c, buffers[i].get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
                }
            }
            // (the Insert menu: its keys, then the start-up screen, the menu and the FPS counter over the buffer, d3d_menu_stubs.cpp)
            const int64_t menu_at = work_clock();   // (the frame trace's menu_ms)
            menu_frame(c && buffers[i] ? buffers[i].get() : nullptr, buffer_views[i], sw_format, sw_w, sw_h, shown ? r.w : 0,
                       shown ? r.h : 0, between);
            work_add(kWorkMenu, work_clock() - menu_at);
            static const bool shot_menu = env_on("RX_D3D12_SHOT_MENU");
            if (shot_menu && shown && c) drawn_over = buffers[i].get();
        }
        // (the shots take the game's picture alone, copied from the game's texture; RX_D3D12_SHOT_MENU=1 (a test of the menu):
        // the buffer the menu drew over. A texture with no picture: not written, shots_unwritten)
        std::function<void()> after = picture ? shots_take(src, r, number, drawn_over) : shots_unwritten(t, src, number);
        if (number - 1 == draw_log_frame()) {   // (RX_D3D12_DUMP_TARGETS: the logged frame's targets, as it left them)
            if (std::function<void()> dumped = targets_dump(number - 1))
                after = [shots = std::move(after), dumped = std::move(dumped)] {
                    if (shots) shots();
                    dumped();
                };
            if (std::function<void()> logged = draw_log_after())   // (its indirect mesh draws' arguments)
                after = [before = std::move(after), logged = std::move(logged)] {
                    if (before) before();
                    logged();
                };
        }
        if (picture) picture_watch_shown(src, r.x, r.y, r.w, r.h);
        const uint64_t gpu = cmd_flush();
        picture_watch_present(number, gpu);
        // (RX_D3D12_RECORDER: the frame's lists executed before what follows marks them sent and the present goes on the queue)
        rec::settle();
        pipes_remade(number);   // (here, with no list open: what drew with the pipelines put out of use ends at or before gpu)
        ui_sent(gpu);   // (what the overlays let go before: released once the GPU passed it)
        xell_submitted();   // (XeLL: the frame's last list sent)
        if (swap && !dev.lost) {
            // (XeSS-FG: on for a frame whose gameplay upscale gave its depth and motion, its present id XeLL's frame. It
            // takes no half-float picture)
            xefg_present(xell_frame(), picture && sw_format != DXGI_FORMAT_R16G16B16A16_FLOAT);
            xell_present_starts();
            // (the V-Sync row, read at each present: Auto as before, On a refresh's wait, Off tearing where it can)
            unsigned sync = 0;
            bool tear = false;
            options_vsync_now(dev.tearing && !uwp && !xefg_proxy(), &sync, &tear);
            if (between) sync = pace.game, tear = false;   // (the screen's refreshes keep the two apart evenly)
            HRESULT hr;
            const int64_t present_at = work_clock();
            {
                mkwvk::FpsWait fw(mkwvk::fps_stats::kPace);   // (the FPS counter's Breakdown: the present itself)
                const Waiting why("the console's present");
                hr = swap->Present(sync, tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
            }
            made_wait = between;
            framegen_presented(waited + blocked + work_clock() - present_at);
            xell_present_ends();
            xefg_presented();
            if (hr != DXGI_STATUS_OCCLUDED) device_ok(hr, "IDXGISwapChain::Present");
            frame_log_present();   // (RX_VK_FRAME_LOG)
        }
        debug_messages();
        presents.store(number);
        work_add(kWorkPresent, work_clock() - locked_at);
        trace.present(number, work_clock());
        const int64_t end_at = work_clock();   // (the frame trace's frame_end_ms: in the next present's line)
        {   // (RX_D3D12_LOG_DRAWS_BUSY: the frame's draws)
            static int64_t last;
            const int64_t d = draws_recorded();
            draw_log_present(number, d - last);
            last = d;
        }
        draws_frame_end();
        pools_present(number);   // (the pools opened in place the game freed retired, those retired long enough closed)
        textures_frame(number);
        ws_trim_present((uint64_t)number);   // (RX_D3D12_WS_TRIM_MB)
        targets_pressure(number);   // (the finalized textures' render targets, while VRAM is short)
        diag_present(number, draw_log_frame());   // (the GPU times; RX_D3D12_PIX and RX_D3D12_RENDERDOC's captures)
        work_add(kWorkFrameEnd, work_clock() - end_at);
        if ((number == 600 || number == 1800) && env_on("RX_D3D12_VRAM_LOG")) {
            logf("d3d12: vram census at present %lld:", (long long)number);
            const uint64_t df = draw_vram_census();
            const uint64_t tf = targets_vram_census();
            Ref<IDXGIAdapter3> a3;
            DXGI_QUERY_VIDEO_MEMORY_INFO local{}, system{};
            if (dev.adapter && SUCCEEDED(dev.adapter->QueryInterface(IID_PPV_ARGS(a3.put()))) &&
                SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)) &&
                SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &system))) {
                const uint64_t acct = df + tf;
                logf("d3d12: vram census: accounted=%.1f MB, DXGI local=%.1f MB, DXGI non-local=%.1f MB, delta(local-acct)=%.1f MB, pool_eager_commit=%.1f MB",
                     acct / 1048576.0, local.CurrentUsage / 1048576.0, system.CurrentUsage / 1048576.0,
                     ((int64_t)local.CurrentUsage - (int64_t)acct) / 1048576.0,
                     pool_eager_commit_bytes() / 1048576.0);
            }
        }
        if (number % 600 == 0) {   // (what the frames took: the draws and the textures)
            int64_t made = 0, uploads = 0, mb = 0, not_sampled = 0, copies = 0, copies_left = 0;
            texture_stats(&made, &uploads, &mb, &not_sampled, &copies, &copies_left);
            logf("d3d12: %lld presents: %lld draws seen, %lld left out; textures: %lld made, %lld uploads (%lld MB), %lld views "
                 "not made; copies: %lld made, %lld left out", (long long)number, (long long)draws_recorded(),
                 (long long)draws_skipped(), (long long)made, (long long)uploads, (long long)mb, (long long)not_sampled,
                 (long long)copies, (long long)copies_left);
        }
        // (every 600 presents, and after 10 s: a console's first pictures of a scene came a few a second, and its log ended before 600)
        static int64_t why_present = 0, why_at = work_clock();
        if (const int64_t at = work_clock(); number % 600 == 0 || at - why_at >= 10'000'000'000) {
            if (const std::string why = left_out_why(); !why.empty())
                logf("d3d12: left out in the last %lld presents: %s", (long long)(number - why_present), why.c_str());
            static int64_t variety_at = 0;   // (once a minute)
            if (at - variety_at >= 60'000'000'000)
                if (const std::string v = pipelines_variety(); !v.empty()) variety_at = at, logf("d3d12: the draws so far: %s", v.c_str());
            why_present = number, why_at = at;
        }
        if (number % 150 == 0) {   // (the video memory the process holds, against what the OS budgets it: over it, the OS pages)
            Ref<IDXGIAdapter3> a3;
            DXGI_QUERY_VIDEO_MEMORY_INFO local{}, system{};
            if (dev.adapter && SUCCEEDED(dev.adapter->QueryInterface(IID_PPV_ARGS(a3.put()))) &&
                SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)) &&
                SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &system)))
                logf("d3d12: video memory at present %lld: %llu MB of a budget of %llu MB in VRAM, %llu MB of %llu MB in system memory; %s; %s",
                     (long long)number, (unsigned long long)(local.CurrentUsage >> 20), (unsigned long long)(local.Budget >> 20),
                     (unsigned long long)(system.CurrentUsage >> 20), (unsigned long long)(system.Budget >> 20),
                     textures_line().c_str(), targets_line().c_str());
            // (the same in the Vulkan back end's words, which the Test Farm's VRAM probe reads: gpu/vk/vk_texture.cpp)
            if (local.Budget)
                logf("vk: VRAM: %llu MB used of %llu MB allowed (Direct3D 12: the process's, as DXGI says)",
                     (unsigned long long)(local.CurrentUsage >> 20), (unsigned long long)(local.Budget >> 20));
        }
        shown_w = (int)(picture ? r.w : sw_w), shown_h = (int)(picture ? r.h : sw_h);
        retire_add(value, gpu, std::move(after));
        static bool said;
        if (!said && picture && !dev.lost) {   // (a lost device's presents show nothing)
            said = true;
            logf("d3d12: the first picture: %ux%u, DXGI format %d", r.w, r.h, (int)src->format);
        }
    }
    {
        mkwvk::FpsWait fw(mkwvk::fps_stats::kPace);   // (the FPS counter's Breakdown: the pacing, as Reflex's sleep)
        xell_sleep();   // (XeLL: until it wants the next frame begun; then that frame's simulation starts)
    }
    // (main renamed wide_menus to wide_sides (v73): the host fills the ultrawide sides; this back end's own HUD does not
    // read them yet, so the call only keeps the host's layout fresh)
    MkwVkWideSides sides{};
    if (host->wide_sides) host->wide_sides(&sides);
}

void frame_info(int64_t* p, int64_t* draws, int* width, int* height) {
    if (p) *p = presents.load();
    if (draws) *draws = draws_recorded();   // (recorded, drawn or not: the bridge guesses the state from them)
    if (width) *width = shown_w.load();
    if (height) *height = shown_h.load();
}

int shot(const char* path, int64_t after, void (*done)(void* ctx, int64_t present, int ok), void* ctx) {
    if (!path || !*path || !done) return 0;
    std::lock_guard<std::mutex> lk(replay_mu);
    if (shots.size() >= 16) return 0;
    shots.push_back({path, after < 0 ? presents.load() : after, done, ctx});
    return 1;
}

}  // namespace d3d
