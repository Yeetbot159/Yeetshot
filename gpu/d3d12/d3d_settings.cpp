// (longshot) The game's settings on this back end: the snapshot the game side hands over (game/settings_abi.h), and what the
// Upscaler, Render resolution and Anti-aliasing rows ask of the renderer and, through its status, of the host. The Fog page
// reads the same snapshot (d3d_fog.cpp). The values' meaning is the Vulkan back end's (gpu/vk/upscaler_rows.h).
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

#include "d3d_internal.h"
#include "d3d_options.h"
#include "d3d_settings.h"
#include "d3d_temporal.h"
#include "../vk/xess_rules.h"

namespace mkwvk {
extern const MkwVkHost* host;   // (d3d_perf_stubs.cpp)
}

namespace d3d {
namespace {
namespace ur = mkwvk::upscaler_rows;
std::atomic<const LsSettings*> settings_at{nullptr}, start_at{nullptr};
bool ours(const LsSettings* s) { return s && s->size == sizeof(LsSettings) && s->layout == LS_SETTINGS_LAYOUT; }
}  // namespace

int settings_taken(const LsSettings* now, const LsSettings* at_start) {
    if (!ours(now)) return 0;
    const LsSettings* none = nullptr;
    start_at.compare_exchange_strong(none, ours(at_start) ? at_start : now, std::memory_order_acq_rel);
    const LsSettings* before = settings_at.exchange(now, std::memory_order_acq_rel);   // (valid for the run: vk_api.h settings_apply)
    if (before && (before->dlss != now->dlss || before->resolution != now->resolution)) temporal_retry();   // (as on Vulkan)
    if (!before || before->dlss != now->dlss || before->resolution != now->resolution || before->game_aa != now->game_aa) {
        const int share = settings_scale(*now, temporal_xess_runs());
        logf("d3d12: settings: the 3D at %d.%02d %% of the output (Render resolution %d, Upscaler %d)%s; the game's own "
             "anti-aliasing %s",
             share / 100, share % 100, (int)now->resolution, (int)now->dlss,
             ur::percent(now->resolution) ? "" : ", Auto: no dynamic resolution here", now->game_aa ? "off" : "on");
    }
    return 1;
}

const LsSettings* settings_now() { return settings_at.load(std::memory_order_acquire); }
}  // namespace d3d

namespace mkwvk {
static const LsSettings no_settings{};
static const LsSettings& or_none(const LsSettings* s) { return s ? *s : no_settings; }
const LsSettings& settings_now() { return or_none(d3d::settings_now()); }
const LsSettings& settings_start() { return or_none(d3d::start_at.load(std::memory_order_acquire)); }
bool settings_start_ready() { return d3d::start_at.load(std::memory_order_acquire) != nullptr; }
}  // namespace mkwvk

namespace d3d {

bool game_aa_off() {
    const LsSettings* s = settings_now();
    return s && s->game_aa != 0;
}

uint32_t settings_anisotropy() {
    const LsSettings* s = settings_now();
    return s ? anisotropy_times(s->anisotropic_filtering) : 0;
}

/// RX_VK_XESS, as the Vulkan back end reads it (vk/xess_rules.h env_mode): -1 the row chooses, 0 no XeSS, 1 XeSS, 2 and up its Native AA
static int xess_env() {
    static const int env = mkwvk::xess_rules::env_mode(getenv("RX_VK_XESS"));
    return env;
}
bool options_xess_never() { return xess_env() == 0; }
bool options_xess() {
    const LsSettings* s = settings_now();
    return xess_env() >= 0 ? xess_env() > 0 : s && ur::is_xess(s->dlss);
}
bool options_xess_native() {
    const LsSettings* s = settings_now();
    return xess_env() >= 0 ? xess_env() > 1 : s && s->dlss == ur::XESS_AA;
}

float upscale_lod_bias(int drawing) {
    static const bool off = getenv("RX_VK_UPSCALE_LOD_BIAS") && atoi(getenv("RX_VK_UPSCALE_LOD_BIAS")) == 0;
    const LsSettings* s = settings_now();
    if (off || !s || drawing == ur::GAME) return 0.0f;
    struct Asked { int drawing, dlss, resolution, offset; };
    static Asked last{-1, 0, 0, 0};   // (asked for every stage of every draw)
    static float bias = 0.0f;
    const Asked now{drawing, s->dlss, s->resolution, s->dlss_lod_offset_centi};
    if (std::memcmp(&now, &last, sizeof now)) {
        last = now, bias = settings_lod_bias(*s, drawing);
        logf("d3d12: textures: the upscaler adds %.2f to the mip bias of the game's world materials", (double)bias);
    }
    return bias;
}

bool options_fsr3() {
    static const int env = [] {
        const char* e = getenv("RX_VK_FSR");
        return e && *e ? atoi(e) : -1;
    }();
    const LsSettings* s = settings_now();
    if (env >= 0) return env > 0;
    // (frame generation takes its depth and motion from FSR 3.1's upscale: with it the game's own row is FSR 3.1 too)
    return s && (s->dlss == ur::FSR3 || (s->dlss == ur::GAME && options_fsr3_framegen()));
}

bool options_fsr3_framegen() {
    static const int env = [] {
        const char* e = getenv("RX_VK_FSR_FG");
        return e && *e ? atoi(e) : -1;
    }();
    const LsSettings* s = settings_now();
    return env >= 0 ? env > 0 : s && s->frame_generation > 0;
}

bool options_upscaler_off() {
    const LsSettings* s = settings_now();
    return s && s->dlss == ur::OFF;
}

// (0 Auto: at once and without tearing, the flip model showing the newest frame at the refresh; 1 On: each present waits for a
// refresh; 2 Off: at once, tearing where the swapchain can)
void options_vsync_now(bool tearing, unsigned* sync, bool* tear) {
    const LsSettings* s = settings_now();
    const int row = s ? s->vsync : 0;
    *sync = row == 1 ? 1u : 0u;
    *tear = row == 2 && tearing;
}

void settings_status(LsRendererStatus* out) {
    const LsSettings* s = settings_now();
    if (!s) {   // (none yet: the host's own answer to no status, the game's dynamic resolution)
        out->dynres = 1;
        return;
    }
    out->dynres = 0;
    out->dynres_scale = temporal_full_scale() ? 10000 : settings_scale(*s, temporal_xess_runs());
    static_assert(LS_RES_VALUES == ur::kValues, "LsRendererStatus.render_size: one per Render resolution value");
    uint32_t ow = 0, oh = 0;
    if (mkwvk::host && mkwvk::host->output_picture) mkwvk::host->output_picture(&ow, &oh);
    for (int v = 0; v < LS_RES_VALUES; v++) {   // (the row's notes: the 3D's size at each value)
        uint32_t w = 0, h = 0;
        ur::render_size(upscaler_here(s->dlss, temporal_xess_runs()), v, ow, oh, w, h);
        out->render_size[v][0] = (uint16_t)std::min(w, 65535u), out->render_size[v][1] = (uint16_t)std::min(h, 65535u);
    }
}

}  // namespace d3d
