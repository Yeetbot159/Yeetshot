// (longshot) longshot_d3d12.dll's one export, mkwvk_init, and the renderer table it returns: the seam the Vulkan back end fills
// (gpu/vk/vk_api.h, its version included). host/rx_backend.c loads this DLL in place of longshot_vk.dll when RX_D3D12=1, and
// Vulkan when it does not start. docs/d3d12.md has the plan; M1 is a device, the swapchain, the op stream's CPU-visible
// operations, clears and presents.
//
// The host's option() and option_set() are the player's settings: the Insert menu's rows (gpu/vk/vk_menu.cpp, built into this
// DLL: d3d_menu_stubs.cpp), longshot_options.ini read at mkwvk_init, before the host can ask, and answered as the Vulkan back end
// answers them (d3d_menu_stubs.cpp); the control bridge's setting and setting_set are the menu's too. The members left null are
// the ones the host checks for null (host/rx_backend.c). Intel XeSS's (d3d_temporal.cpp) answers the host's camera jitter, and
// with its Native AA the 3D's scale.
#include "d3d_draw.h"
#include "d3d_effects.h"
#include "d3d_ends.h"
#include "d3d_options.h"
#include "d3d_prepare.h"
#include "d3d_settings.h"
#include "../vk/vk_lang.h"
#include "d3d_stats.h"
#include "d3d_framegen.h"
#include "d3d_fsr3.h"
#include "d3d_fsr3fi.h"
#include "d3d_temporal.h"
#include "d3d_ui.h"

#include "../vk/switches.h"
#include "../vk/vk_fps.h"

#include <cstdlib>
#include <cstring>
#include <vector>

namespace d3d {
namespace {

std::string description;

/// This DLL's folder (as the translator's own_folder, d3d_shader.cpp)
std::wstring own_folder() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&own_folder), &self);
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring p(path, n);
    const size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : p.substr(0, slash);
}

}  // namespace

/// Whether Mesa's spirv_to_dxil.dll is where the translator looks for it (d3d_shader.cpp mesa(): RX_D3D12_MESA, a folder or
/// the DLL, else beside this DLL, else the game's folder), with the two calls it takes. Without it this back end draws
/// nothing, so mkwvk_init does not start it and the host starts Vulkan (host/rx_backend.c rx_start). The one found stays
/// loaded: the translator's LoadLibraryExW takes the same
bool translator_found() {
    std::vector<std::wstring> tries;
    if (const char* e = getenv("RX_D3D12_MESA"); e && *e) {
        std::wstring w = widen(e);
        if (w.size() < 4 || _wcsicmp(w.c_str() + w.size() - 4, L".dll")) w += L"\\spirv_to_dxil.dll";
        tries.push_back(w);
    }
    tries.push_back(own_folder() + L"\\spirv_to_dxil.dll");
    tries.push_back(L"spirv_to_dxil.dll");
    for (const std::wstring& t : tries) {
        HMODULE h = LoadLibraryExW(t.c_str(), nullptr, t.find(L'\\') != std::wstring::npos ? LOAD_WITH_ALTERED_SEARCH_PATH : 0);
        if (!h) continue;
        if (GetProcAddress(h, "spirv_to_dxil") && GetProcAddress(h, "spirv_to_dxil_free")) return true;
        FreeLibrary(h);
    }
    return false;
}

namespace {

/// Whether the host loaded this DLL as longshot_vk.dll, Vulkan's: a game whose host knows no Direct3D 12 back end, this one
/// put in Vulkan's place (the swap zip's use-d3d12.bat). Such a host has logged "report: renderer Vulkan" before start()
bool loaded_as_vulkan() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&loaded_as_vulkan), &self);
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    const std::wstring p(path, n);
    const size_t slash = p.find_last_of(L"\\/");
    return !_wcsicmp(p.c_str() + (slash == std::wstring::npos ? 0 : slash + 1), L"longshot_vk.dll");
}

int api_start(void* hwnd) {
    static bool started;
    if (started) return 1;
    // (the crash report's renderer is the log's last "report: renderer " line, builder/crates/crash/src/facts.rs. Under its
    // own name host/rx_backend.c has said Direct3D 12 before this start(); under Vulkan's the host said Vulkan, so this
    // start says it, before the swapchain, Intel XeSS and the shader preparation)
    if (loaded_as_vulkan()) logf("report: renderer Direct3D 12");
    mkwvk::switches::report(_environ, [](const char* line) {
        log_long(std::string("d3d12: ") + (strncmp(line, "vk: ", 4) ? line : line + 4));   // (a console sets some forty)
    });
    if (!present_start(hwnd)) {
        // (host/rx_backend.c starts Vulkan on the same window next: nothing of this back end's holds the window or runs
        // beside it. The device stays, unused, with the DLL)
        present_stop();
        logf("d3d12: the window's swapchain was not made: this back end does not start");
        return 0;
    }
    if (!draw_path_ready()) {
        // (an adapter that passed device creation but cannot draw, or its resources: the host starts Vulkan on the same
        // window next, as for a swapchain that failed)
        present_stop();
        logf("d3d12: the draws' checks did not pass (resource binding tier 3, shader model 6.4, its resources): this back "
             "end does not start");
        return 0;
    }
    replay_start();
    menu_window_known();   // (Auto (this PC)'s hardware, the window's screen among it: as the Vulkan back end, at its start)
    temporal_start();   // (Intel XeSS, when asked for: its library, a context and its pipelines built meanwhile)
    prepare_start();    // (RX_D3D12_PREPARE=1: the shader list translated into the program cache, the game going on)
    started = true;
    logf("d3d12: started on %s (M2: draws with the programs translated to DXIL, sampled textures)", dev.name.c_str());
    return 1;
}
void api_resize(int width, int height) { present_resize(width, height); }
const char* api_describe() { return description.c_str(); }
void api_stats(int64_t* draws, int64_t* skipped, int64_t* pipelines) {
    draw_stats(draws, nullptr, nullptr, nullptr);
    if (skipped) *skipped = draws_skipped();
    if (pipelines) *pipelines = 0;
}
// (the FPS counter's Breakdown, vk_fps.h FpsRender: the entries that replay or wait on the game's thread are the renderer's time
// there, the waits in them taken out; a present ends the game's frame first, as the Vulkan back end's)
void api_submit(const uint64_t* handles, int n) {
    mkwvk::FpsRender fr;
    submit(handles, n, 0);
}
uint64_t api_fence() { return fence_now(); }
uint64_t api_pushed() { return pushed_now(); }
uint64_t api_replayed() { return replayed_now(); }
int api_wait(uint64_t fence, uint64_t timeout_ns) {
    mkwvk::FpsRender fr;
    return wait_for(fence, timeout_ns);
}
void api_wait_writebacks_reading(const void*, uint64_t) {}   // (nothing the GPU drew is written back yet)
void api_finish() {
    mkwvk::FpsRender fr;
    finish();
}
void api_present(const nvn_tex* t, const int crop[4]) {
    mkwvk::fps_presented();   // (the FPS counter: the game's frame ends here, on its presenting thread)
    stats_present();          // (and its numbers, for what is asked)
    mkwvk::FpsRender fr;
    fog_present();
    present(t, crop);
}
void api_register_texture(int id, const nvn_tex* t, const nvn_view* v) { texture_registration(id, t, v); }
void api_register_sampler(int id, const nvn_samp_par* p) { sampler_registration(id, p); }
void api_set_texture_pool_size(int) {}
void api_texture_released(const nvn_tex* t) { target_released_note(t); }
void api_program_released(const nvn_prog* p) { program_released(p); }
// (ReadTexels, WriteTexels: the CPU's copies, after what the GPU's timeline writes before them, as the Vulkan back end)
void api_read_texels(const nvn_tex* t, unsigned level, unsigned layer0, const NVNcopyRegion* r, uint8_t* dst, uint64_t row,
                     uint64_t img) {
    mkwvk::FpsRender fr;
    finish();
    texels(t, level, layer0, r, dst, row, img, false);
}
void api_write_texels(const nvn_tex* t, unsigned level, unsigned layer0, const NVNcopyRegion* r, const uint8_t* src,
                      uint64_t row, uint64_t img) {
    mkwvk::FpsRender fr;
    finish();
    texels(t, level, layer0, r, const_cast<uint8_t*>(src), row, img, true);
}
// (what a shader stores into a pool opened in place is in guest memory once the GPU passed it, which the game's wait before this
// saw; the rest of what the GPU writes the retire thread writes, in order)
void api_invalidate(uint64_t, uint64_t) {}
// (version 31: what the host asks before it gives up the game thread's virtual core for nvn_invalidate. Nothing here waits:
// done, the core kept)
int api_invalidate_quick(uint64_t, uint64_t) { return 1; }
int api_guest_imported(uint64_t lo, uint64_t hi) { return !inplace_covers(lo, hi) ? 0 : copy_pools_on() ? 2 : 1; }
void api_event_signal(uint64_t gpu, uint32_t value) {
    mkwvk::FpsRender fr;
    event_signal(gpu, value);
}
void api_submit_q(const uint64_t* handles, int n, uint64_t queue) {
    mkwvk::FpsRender fr;
    submit(handles, n, queue);
}
uint64_t api_fence_q(uint64_t queue) { return fence_of(queue); }
int api_option(int id) {
    // (the camera jitter's scene size and sequence while XeSS draws, as the Vulkan back end's jitter_option; none otherwise)
    if (id == HOS_OPT_DLSS_JITTER_W || id == HOS_OPT_DLSS_JITTER_H || id == HOS_OPT_DLSS_JITTER_PHASES) {
        const MkwVkJitter j = temporal_jitter_sample();
        return (int)(id == HOS_OPT_DLSS_JITTER_W ? j.width : id == HOS_OPT_DLSS_JITTER_H ? j.height : j.phases);
    }
    // (XeSS's Native AA: the 3D at the output's size, not the game's dynamic resolution; the Vulkan back end's
    // temporal_full_scale)
    if ((id == 2 || id == 3) && temporal_full_scale()) return id == 2 ? 0 : 10000;
    return options_answer(id);
}
void api_jitter_sample(MkwVkJitter* out) { *out = temporal_jitter_sample(); }
void api_option_set(int id, int value) {
    if (id == HOS_OPT_BACKGROUND_PAUSED) mkwvk::fps_hold_gap();   // (the game goes on after a hold: no long frame for the FPS counter)
    options_set(id, value);
}
int api_setting(int index, MkwVkSetting* out) { return options_setting(index, out); }
int api_setting_set(const char* key, int value, MkwVkSetting* out) { return options_setting_set(key, value, out); }
void api_frame_info(int64_t* presents, int64_t* draws, int* width, int* height) { frame_info(presents, draws, width, height); }
int api_shot(const char* path, int64_t after, void (*done)(void* ctx, int64_t present, int ok), void* ctx) {
    return shot(path, after, done, ctx);
}

// (version-gap stubs: the members main added after this back end forked that it does not do yet. The host checks each for
// null before it calls, except the ones the struct's own comment names; a null there is the renderer's own. Kept non-null so
// a game build against main's seam never calls through a null table entry.)
void api_nvn_pool_created(uint64_t, uint64_t) {}
void api_nvn_vmap_changing(uint64_t, uint64_t size) {
    // (the game is about to give the pages up or move them: the GPU's stores into them, and its texture writes, must be in
    // guest memory first, as the Vulkan back end's vmap_changing settles them. A full finish: the remap is rare, and a later
    // read of the old pages through the CPU must see the GPU's writes)
    if (!size) return;
    mkwvk::FpsRender fr;
    finish();
}
void api_nvn_texture_created(const nvn_tex*) {}
void api_nvn_program_created(const nvn_prog*) {}
int api_output_preview_stage(const nvn_tex*) { return 0; }
int api_output_preview_retired(uint64_t) { return 0; }
int api_output_trial_phase(uint64_t, int) { return 0; }
int api_output_trial_publish(uint64_t, void (*)(void*, uint64_t), void*) { return 0; }
void api_nvn_present_trial(const nvn_tex*, const int[4], uint64_t) {}
int api_settings_apply(const LsSettings* now, const LsSettings* at_start) { return settings_taken(now, at_start); }   // (1: the snapshot taken)
int api_capabilities(LsCapabilities* out) {
    // (what the menu offers: AMD FSR 3.1 unless its passes were refused, Intel XeSS where its library is. The rest stays 0: no first
    // start's choices, no sizes and no Auto (this PC) from here)
    if (!out || !dev.dev) return 0;
    *out = LsCapabilities{};
    out->size = sizeof(LsCapabilities);
    out->layout = LS_CAPS_LAYOUT;
    temporal_probe();   // (XeSS: looked for the first time the menu asks; offered from the answer on, the generation then another)
    const bool fsr3 = fsr3_state() != 3, xess = temporal_xess_runs(), made = fsr3 && fsr3fi_state() != 3;
    // (the display's refresh: the Frame generation rows' hints and Visual FPS target's choices go by it. In the generation too: a
    // display that changes its mode has the rows read again)
    out->refresh_mhz = (uint32_t)std::max(0, present_refresh_mhz());
    out->generation = 1 + fsr3 + 2 * xess + 4 * made + ((uint64_t)out->refresh_mhz << 8);
    out->has = (fsr3 ? (uint32_t)LS_CAP_FSR3 : 0u) | (xess ? (uint32_t)LS_CAP_XESS | (uint32_t)LS_CAP_XESS_AA : 0u) |
               (made ? (uint32_t)LS_CAP_FSR3_FG | (uint32_t)LS_CAP_FRAMEGEN : 0u);
    out->framegen_most = made ? 1 : 0;
    out->vendor = dev.vendor;
    out->auto_preset_off = 1;
    languages_caps(out);
    return 1;
}
int api_renderer_status(LsRendererStatus* out) {
    if (!out) return 0;
    *out = LsRendererStatus{};
    out->size = sizeof(LsRendererStatus);
    out->layout = LS_CAPS_LAYOUT;
    // The Insert menu and the mods' UI are the game side's, drawn by the D3D12 UI painter. The game reads whether
    // the UI holds the input from this status (settings_link::menu_open, the settings host's changed events and the
    // Insert menu's keys): before these were filled, the menu drew its frame and empty page, and the game still
    // received its keys.
    out->input_held = (mkwvk::ui_modal() || mkwvk::ui_captures_input()) ? 1 : 0;
    out->menu_open = mkwvk::ui_modal() ? 1 : 0;
    out->render_state = mkwvk::ui_modal() ? HOS_RENDER_MENU_OPEN : 0;
    if (const LsSettings* s = settings_now()) out->fg_running = (uint8_t)std::clamp((int)s->frame_generation, 0, 2);
    out->fg_maker = framegen_making() ? 3 : 0;   // (vk_framegen.h FgMaker: FSR 3.1)
    language_status(out);
    static_assert((int)mkwvk::upscaler_rows::FAMILY_FSR == LS_RUNNING_FSR && (int)mkwvk::upscaler_rows::FAMILY_XESS == LS_RUNNING_XESS);
    out->upscaler = (uint8_t)mkwvk::upscaler_rows::family(temporal_drawing());   // (LS_RUNNING_*: the About page's line)
    settings_status(out);   // (the 3D's scale: the Render resolution and Upscaler rows)
    return 1;
}
// (of the game's actions, the player's switch of a mod's effect in the Mods tab: key the mod's id, value the effect's place)
int api_renderer_action(const LsRendererAction* a) {
    if (!a || a->size != sizeof(LsRendererAction) || a->layout != LS_CAPS_LAYOUT) return -2;
    if (a->kind != LS_ACTION_EFFECT || !a->key || !*a->key) return 0;
    return effects_player(a->key, a->value, a->on != 0) ? 1 : -2;
}
int api_renderer_effects(const char* mod, LsEffectStatus* out, int cap) { return effects_of(mod, out, cap); }
int api_output_preview(int, uint32_t, uint32_t) { return 0; }
int api_startup_view(LsStartupView*) { return 0; }
int api_frame_stats(LsFrameStats* out, int detail) { return frame_stats(out, detail); }
int api_turf_stats(MkwVkTurfStats*) { return 0; }
/// (a mod's gfx.screenshot) The control bridge's are already the picture at its own size, without Longshot's overlays
int api_shot_full(const char* path, void (*done)(void* ctx, int64_t present, int ok), void* ctx) { return shot(path, -1, done, ctx); }
int api_frame_samples(LsStatsColumn* out, int cap, int64_t since_ns) { return frame_samples(out, cap, since_ns); }
int api_nvn_skip_tail_wait(uint64_t, uint64_t) { return -1; }   // (-1: the caller waits as before)
int api_pipeline_list(LsPipelineList* out) {
    if (!out || out->size < sizeof(LsPipelineList)) return 0;
    std::string path;
    size_t fresh = 0;
    if (!draw_share_export(description.c_str(), &path, &fresh)) return 0;
    std::memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    out->layout = LS_CAPS_LAYOUT;
    std::snprintf(out->path, sizeof out->path, "%s", path.c_str());
    std::snprintf(out->device, sizeof out->device, "%s", description.c_str());
    return 1;
}
int api_display_refresh_mhz() { return present_refresh_mhz(); }

const MkwVkRenderer table = {
    .version = MKWVK_API_VERSION,
    .start = api_start,
    .resize = api_resize,
    .describe = api_describe,
    .stats = api_stats,
    .nvn_submit = api_submit,
    .nvn_fence = api_fence,
    .nvn_pushed = api_pushed,
    .nvn_replayed = api_replayed,
    .nvn_wait = api_wait,
    .wait_writebacks_reading = api_wait_writebacks_reading,
    .nvn_finish = api_finish,
    .nvn_present = api_present,
    .nvn_register_texture = api_register_texture,
    .nvn_register_sampler = api_register_sampler,
    .nvn_set_texture_pool_size = api_set_texture_pool_size,
    .nvn_texture_released = api_texture_released,
    .nvn_program_released = api_program_released,
    .nvn_read_texels = api_read_texels,
    .nvn_write_texels = api_write_texels,
    .nvn_invalidate = api_invalidate,
    .nvn_pool_created = api_nvn_pool_created,
    .guest_imported = api_guest_imported,
    .nvn_vmap_changing = api_nvn_vmap_changing,
    .nvn_texture_created = api_nvn_texture_created,
    .nvn_event_signal = api_event_signal,
    .nvn_submit_q = api_submit_q,
    .nvn_fence_q = api_fence_q,
    .option_set = api_option_set,
    .jitter_sample = api_jitter_sample,
    .frame_info = api_frame_info,
    .shot = api_shot,
    .nvn_program_created = api_nvn_program_created,
    .nvn_invalidate_quick = api_invalidate_quick,
    .output_preview_stage = api_output_preview_stage,
    .output_preview_retired = api_output_preview_retired,
    .output_trial_phase = api_output_trial_phase,
    .output_trial_publish = api_output_trial_publish,
    .nvn_present_trial = api_nvn_present_trial,
    .settings_apply = api_settings_apply,
    .capabilities = api_capabilities,
    .renderer_status = api_renderer_status,
    .renderer_action = api_renderer_action,
    .renderer_effects = api_renderer_effects,
    .output_preview = api_output_preview,
    .startup_view = api_startup_view,
    .frame_stats = api_frame_stats,
    .turf_stats = api_turf_stats,
    .shot_full = api_shot_full,
    .frame_samples = api_frame_samples,
    .nvn_skip_tail_wait = api_nvn_skip_tail_wait,
    .pipeline_list = api_pipeline_list,
    .display_refresh_mhz = api_display_refresh_mhz,
};

/// The player's settings, once, before the host can ask for one: the Insert menu's rows, read from longshot_options.ini
/// (d3d_menu_stubs.cpp menu_start)
void settings_load() {
    menu_start();
    D3D12_FEATURE_DATA_ARCHITECTURE arch{};
    const bool integrated = SUCCEEDED(dev.dev->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &arch, sizeof arch)) && arch.UMA;
    options_gpu(dev.vendor == 0x8086 && integrated);   // (device_policy.h native_zstd_keep_core: an Intel integrated GPU)
    logf("d3d12: settings: %s", options_summary().c_str());
}

/// The calls that led to the app's end, each as its module's address and the place in it (the link map names it)
void calls_say() {
    using Capture = WORD(WINAPI*)(DWORD, DWORD, void**, DWORD*);
    const HMODULE k = GetModuleHandleW(L"kernel32.dll");
    const auto capture = k ? reinterpret_cast<Capture>(reinterpret_cast<void*>(GetProcAddress(k, "RtlCaptureStackBackTrace"))) : nullptr;
    void* at[24];
    const int n = capture ? capture(0, 24, at, nullptr) : 0;
    char line[1000];
    int len = snprintf(line, sizeof line, "d3d12: %llu MB in use as it ended; the calls:", (unsigned long long)process_memory_mb());
    for (int i = 0; i < n && len < (int)sizeof line - 48; i++) {
        MEMORY_BASIC_INFORMATION m{};
        if (!VirtualQuery(at[i], &m, sizeof m)) break;
        len += snprintf(line + len, sizeof line - (size_t)len, " %llx+%llx", (unsigned long long)(uintptr_t)m.AllocationBase,
                        (unsigned long long)((uintptr_t)at[i] - (uintptr_t)m.AllocationBase));
    }
    logf("%s", line);
    if (host && host->log_flush) host->log_flush();
}
}  // namespace

void ends_said() {
    ends::hooks = {[](const char* line) {
                       logf("d3d12: %s", line);
                       if (host && host->log_flush) host->log_flush();
                   },
                   [](const char* what) { if (host && host->out_of_memory) host->out_of_memory(what); }, calls_say,
                   [] { logf("d3d12: the app ends here"); }};   // (host/uwp/display_uwp.c: the console app starts again on it)
    std::set_terminate(ends::nothing_caught);
    // (looked up: one import more that the console's loader did not find would keep the renderer from loading. The runtime's own,
    // which the game's module shares; Mesa's DLL has one inside)
    if (const HMODULE crt = GetModuleHandleW(L"ucrtbase.dll")) {
        using Signal = void (*(__cdecl*)(int, void(__cdecl*)(int)))(int);
        if (const auto set = reinterpret_cast<Signal>(reinterpret_cast<void*>(GetProcAddress(crt, "signal")))) set(SIGABRT, ends::aborted);
    }
}
}  // namespace d3d

namespace mkwvk {
extern const MkwVkHost* host;   // (d3d_perf_stubs.cpp: the host vk_fps.cpp reads)
}

const MkwVkRenderer* mkwvk_init(const MkwVkHost* host) {
    if (!host || host->version != MKWVK_API_VERSION) return nullptr;
    if (d3d::dev.dev && !d3d::device_there()) {   // (longshot_d3d12_prepare had it, and the driver stopped)
        host->log("d3d12: the device was lost before the game started: the app has to be started again");
        return nullptr;
    }
    d3d::host = host;
    mkwvk::host = host;   // (vk_fps.cpp reads it: the FPS counter's host timing)
    d3d::ends_said();
    if (!d3d::translator_found()) {   // (nothing would be drawn: nothing made here, the host starts Vulkan instead)
        d3d::logf("d3d12: no spirv_to_dxil.dll (beside longshot_d3d12.dll, or RX_D3D12_MESA): this back end does not "
                  "start");
        return nullptr;
    }
    if (!d3d::dev.dev && !d3d::device_create()) return nullptr;   // (there already: longshot_d3d12_prepare made it)
    d3d::host = d3d::copy_pools_decide(host);
    d3d::description = d3d::dev.name + " (Direct3D 12)";
    mkwvk::i18n::played_language = host->game_language;   // (the language the game plays in, as the host chose it)
    d3d::settings_load();   // (Intel XeSS and the preparation start with the back end: api_start, the swapchain made)
    return &d3d::table;
}

// The window is being closed or the game quit (host/rx_backend.c rx_close_asked, before the process ends): the performance
// summary's last (perf_report.cpp), as the Vulkan back end's mkwvk_close_asked writes it. Looked up by name
extern "C" __declspec(dllexport) void mkwvk_close_asked(void) { mkwvk::perf_report_final(-1); }
