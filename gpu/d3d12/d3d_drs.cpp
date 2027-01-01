// (longshot) Dynamic resolution (d3d_drs.h): the controller fed at the game's presents
#include <cstdlib>

#include "d3d_drs.h"
#include "d3d_framegen.h"
#include "d3d_internal.h"
#include "d3d_settings.h"
#include "d3d_temporal.h"
#include "d3d_ui.h"
#include "../vk/fps_stats.h"
#include "../vk/vk_fps.h"

namespace mkwvk {
void draw_stats(int64_t* draws, int64_t* skipped, int64_t* dispatches, int64_t* pipelines);   // (d3d_perf_stubs.cpp)
}

namespace d3d {
namespace {
namespace drs = mkwvk::drs;
DrsStop stop;
}  // namespace

bool drs_allowed() {
    static const bool on = [] {
        const char* const held = getenv("HOS_RES_SCALE");
        return env_int("RX_D3D12_DRS", 1) != 0 && !(held && *held);
    }();
    return on;
}

bool drs_wanted() {
    const LsSettings* const s = settings_now();
    return s && s->resolution == 0 && drs_allowed() && !temporal_full_scale();
}

int drs_resolution(int upscaler) { return stop.now(upscaler); }

void drs_present() {
    static drs::State state;
    static DrsWindow window;
    const LsSettings* const s = settings_now();
    if (!s || !drs_wanted()) {
        state.reset(), window.forget(), stop.set(0, 0);
        return;
    }
    int64_t draws = 0, skipped = 0, dispatches = 0, pipelines = 0;
    mkwvk::draw_stats(&draws, &skipped, &dispatches, &pipelines);
    DrsWindow::Means m;
    if (!window.present(mkwvk::fps_clock(), gpu_time_total(), draws, &m)) return;
    static const int env_max = getenv("HOS_FPS_MAX") ? std::max(1, atoi(getenv("HOS_FPS_MAX"))) : 0;
    const bool making = framegen_making();   // (one frame between each two, both on the screen's refreshes)
    drs::Sample a;
    a.gpu_ms = (float)m.gpu_ms, a.draws = (float)m.draws, a.native_fps = (float)m.fps;
    a.cap_fps = mkwvk::fps_stats::cap_rate(s->frame_rate_cap, env_max, s->frame_rate_cap_custom);
    a.display_hz = (present_refresh_mhz() + 500) / 1000;
    a.framegen_active = making, a.fg_fixed_mult = making ? 2 : 0;
    a.fifo_vsync = making || s->vsync == 1;
    a.upscaler = upscaler_here(s->dlss, temporal_xess_runs()), a.saved_resolution = s->resolution;
    a.min_percent = drs::min_percent_for_option(s->drs_min_scale);
    const drs::Result r = drs::update(state, a);
    stop.set(a.upscaler, state.resolution_id);
    if (r.action == drs::Action::StepDown || r.action == drs::Action::StepUp)
        logf("d3d12: dynamic resolution: %d%% -> %d%% (the GPU's %.1f ms a frame of %.1f, %.1f fps)", r.old_percent, r.new_percent, m.gpu_ms,
             (double)r.budget_ms, m.fps);
}

}  // namespace d3d
