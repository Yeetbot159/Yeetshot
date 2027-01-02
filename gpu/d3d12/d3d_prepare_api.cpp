// (longshot) The preparation with no game running, for the launcher (d3d_prepare_api.h; docs/d3d12.md section 3.9): the device made as
// the game makes it, in the game's own process, so that the game finds the shaders on the disk and the pipelines in memory. A driver
// that keeps no pipeline between runs, as the console's, makes the same ones again at every start, unless it takes the pipeline store
// (d3d_storetrial.h); without it those held here are taken by the
// game that starts next (d3d_warm.h). mkwvk_init then finds the device there and takes it (d3d_api.cpp).
#include "d3d_prepare_api.h"

#include <chrono>
#include <string>
#include <vector>

#include "d3d_internal.h"
#include "d3d_prepare.h"
#include "d3d_shader.h"
#include "d3d_stall.h"

namespace d3d {
namespace {

/// What a host answers while there is no game: its log, and what the game's own answers from its start (host/nvn_native.c)
const MkwVkHost* no_game(void (*log)(const char*)) {
    static MkwVkHost h{};
    h.version = MKWVK_API_VERSION;
    h.log = log;
    h.depth_minus_w = [] { return 1; };
    return &h;
}

void quiet(const char*) {}

int prepare(const LongshotPrepareAsk& ask, PrepareFollow& follow) {
    if (dev.dev && !device_there()) return LONGSHOT_PREPARE_LOST;
    if (!host) host = no_game(ask.log ? ask.log : quiet);
    ends_said();
    if (!translator_found()) {
        logf("d3d12: the preparation: no spirv_to_dxil.dll beside longshot_d3d12.dll");
        return LONGSHOT_PREPARE_NO_RENDERER;
    }
    if (!dev.dev && !device_create()) return LONGSHOT_PREPARE_NO_RENDERER;
    stall_start();   // (jobs_tick: a compiler that sticks gives its worker up)
    if (!roots_ready()) return device_there() ? LONGSHOT_PREPARE_NO_RENDERER : LONGSHOT_PREPARE_LOST;
    if (!share_trial()) return LONGSHOT_PREPARE_LOST;
    std::vector<PreparedProgram> programs;
    if (ask.workers > 0) job_workers_set(ask.workers);
    PrepareEnd end = prepare_list(ask.list ? ask.list : "", follow, programs);
    job_workers_set(0);   // (the driver's compiler takes hundreds of MB for a large one: as many at once as in the game, and more after those)
    follow.workers = ask.workers;
    std::vector<PreparedProgram> unseen;
    if (end == PrepareEnd::kDone) end = prepare_pipelines(programs, follow, &unseen);
    if (end == PrepareEnd::kDone && device_there()) end = prepare_draws(ask.list ? ask.list : "", follow);
    if (end == PrepareEnd::kDone && device_there() && !unseen.empty() && !follow.memory_short) end = prepare_pipelines(unseen, follow, nullptr);
    job_workers_set(0);
    if (!device_there() || end == PrepareEnd::kLost) return LONGSHOT_PREPARE_LOST;
    return end == PrepareEnd::kDone      ? LONGSHOT_PREPARE_DONE
           : end == PrepareEnd::kStopped ? LONGSHOT_PREPARE_STOPPED
           : end == PrepareEnd::kNoList  ? LONGSHOT_PREPARE_NO_LIST
                                         : LONGSHOT_PREPARE_NO_RENDERER;
}

}  // namespace
}  // namespace d3d

extern "C" __declspec(dllexport) void longshot_d3d12_prepare(const LongshotPrepareAsk* ask, LongshotPrepareGot* got) {
    if (!got) return;
    *got = {};
    got->result = LONGSHOT_PREPARE_NO_RENDERER;
    if (!ask || ask->version != LONGSHOT_PREPARE_VERSION) return;
    d3d::PrepareFollow follow;
    auto told = std::chrono::steady_clock::time_point{};
    bool stop = false, held = false;   // (held: `last` is not passed on yet)
    d3d::PrepareStep last{-1, 0, 0, 0, 0};
    const auto tell = [&] {
        const LongshotPrepareAt at{last.step, last.done, last.total, last.work_done, last.work_total};
        held = false;
        if (ask->at && ask->at(ask->ctx, &at)) stop = true;
    };
    follow.at = [&](const d3d::PrepareStep& s) {   // (asked for each program: passed on five times a second, and each step's last)
        const auto now = std::chrono::steady_clock::now();
        const bool next = last.step != s.step;
        if (next && held && !stop) tell();
        last = s, held = true;
        if (!stop && (next || now - told >= std::chrono::milliseconds(200))) told = now, tell();
        return stop;
    };
    got->result = d3d::prepare(*ask, follow);
    if (held && !stop) tell();
    got->shaders = (uint32_t)follow.made, got->shaders_kept = (uint32_t)follow.kept, got->shaders_left = (uint32_t)follow.left;
    got->pipelines = (uint32_t)follow.pipelines, got->pipelines_kept = (uint32_t)follow.pipelines_kept, got->pipelines_saved = follow.saved;
    got->memory_short = follow.memory_short;
    got->memory_mb = d3d::dev.dev ? (uint32_t)d3d::process_memory_mb() : 0;
}
