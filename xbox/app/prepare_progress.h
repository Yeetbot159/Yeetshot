// How far Precompile is: the bar and the words over it, from what the renderer says some times a second (gpu/d3d12/d3d_prepare_api.h).
// Portable C++ (no WinRT), so a PC test checks it (xbox/app/test).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>

#include "../../gpu/d3d12/d3d_prepare_api.h"
#include "../../gpu/d3d12/d3d_storetrial.h"
#include "build_progress.h"

namespace longshot_xbox {

struct PrepareProgress {
    /// Of the step that runs, 0 to 1; under 0: not started. Each step has a bar of its own: nothing knows how long the second takes
    /// while the first runs
    double fraction = -1;
    int step = 0;

    /// What the renderer says at now (ms)
    void at(const LongshotPrepareAt& a, uint64_t now) {
        if (!began_) began_ = now;
        if (fraction < 0 || a.step != step) step = a.step, fraction = 0, past_.clear(), done_ = total_ = 0;
        done_ = a.done, total_ = a.total, all_ = a.work_total;
        if (a.work_total) fraction = (std::min)(1.0, (std::max)(fraction, double(a.work_done) / double(a.work_total)));
        // (a sample a second; of those older than the last two minutes one is kept, to measure from)
        if (past_.empty() || now >= past_.back().at + 1000) past_.push_back({now, a.work_done});
        while (past_.size() > 2 && now - past_[1].at >= kWindowMs) past_.pop_front();
    }

    /// "about 18 min left" of this step, at the pace of its last two minutes: what is kept from before goes by in a moment, and says
    /// nothing of the rest
    std::string left() const {
        if (fraction < 0 || fraction >= 1) return {};
        if (past_.size() < 2 || past_.back().at - past_.front().at < kLeastMs) return "working out the time left";
        const double done = double(past_.back().work - past_.front().work), ms = double(past_.back().at - past_.front().at);
        if (done <= 0) return "taking longer than expected";
        const double s = double(all_ - (std::min)(all_, past_.back().work)) / done * ms / 1000;
        return s < 360000 ? time_left(unsigned(s)) : "working out the time left";
    }

    /// "Step 1 of 3: shaders  |  31.2%  |  12108 of 38809  |  12 min so far  |  about 25 min left"; empty before it starts
    std::string words(uint64_t now) const {
        if (fraction < 0) return {};
        char s[128];
        if (step == LONGSHOT_PREPARE_UNSEEN)
            std::snprintf(s, sizeof s, "What you have met is made, now the rest  |  %.1f%%  |  %u of %u", std::floor(fraction * 1000) / 10, done_, total_);
        else
            std::snprintf(s, sizeof s, "Step %d of 3: %s  |  %.1f%%  |  %u of %u", step + 1,
                      step == LONGSHOT_PREPARE_SHADERS ? "shaders" : step == LONGSHOT_PREPARE_PIPELINES ? "pipelines" : "pipelines of draws",
                      std::floor(fraction * 1000) / 10, done_, total_);
        std::string out = s;
        if (const uint64_t minutes = began_ && now > began_ ? (now - began_) / 60000 : 0) out += "  |  " + std::to_string(minutes) + " min so far";
        if (const std::string l = left(); !l.empty()) out += "  |  " + l;
        return out;
    }

    /// The console suspended the app for `ms`, and all of this with it
    void paused(uint64_t ms) {
        if (began_) began_ += ms;
        for (Sample& s : past_) s.at += ms;
    }

private:
    static constexpr uint64_t kWindowMs = 120000, kLeastMs = 10000;
    struct Sample {
        uint64_t at, work;
    };
    std::deque<Sample> past_;
    uint64_t began_ = 0, all_ = 0;
    uint32_t done_ = 0, total_ = 0;
};

/// Storage the app's own drive should have free before Precompile (bytes): the whole list's shaders are about 3 GB (38 KB each in the
/// players' logs, 38,809 programs, some in more than one variant) and the pipelines at most 1 GB, less what is there already, and 1 GB stays for the saves
inline uint64_t prepare_room(uint64_t kept) {
    constexpr uint64_t kAll = 4ull << 30;
    return (kAll > kept ? kAll - kept : 0) + (1ull << 30);
}
/// Free storage under which it stops: a full drive would take the saves' room
constexpr uint64_t kPrepareLeastRoom = 768ull << 20;

/// Whether the pipelines of an earlier Precompile are on the disk for the next Play: the renderer's store is on, by its trial's file in
/// `cache` (d3d_storetrial.h), and has some (a file with none is its head alone)
inline bool pipelines_kept(const std::filesystem::path& cache) {
    char said[16]{};
    std::ifstream trial(cache / "longshot_d3d12_store_trial.bin", std::ios::binary);
    trial.read(said, sizeof said);
    std::error_code ec;
    const uint64_t store = std::filesystem::file_size(cache / "longshot_d3d12_pipelines.bin", ec);
    return !ec && store > 4096 && d3d::StoreTrial::says_on(said, size_t(trial.gcount()));
}
/// (the Recompile pipelines row) The pipelines on the disk are forgotten, and which of the lists' are made. Bytes given back. Kept: the store's trial,
/// and what the app or the driver ended in (the journals)
inline uint64_t forget_pipelines(const std::filesystem::path& cache) {
    uint64_t gone = 0;
    for (const char* name : {"longshot_d3d12_pipelines.bin", "longshot_d3d12_draws_made.bin"}) {
        std::error_code ec;
        const uint64_t size = std::filesystem::file_size(cache / name, ec);
        if (!ec && std::filesystem::remove(cache / name, ec)) gone += size;
    }
    return gone;
}

/// What Play says the first time it is pressed with nothing precompiled: after each start of the app, a crash's too, on a console that
/// cannot save pipelines (issue 43: a player forgot it, and an area was dark until its pipelines were made)
constexpr char kPlayUnprepared[] =
    "The pipelines were not made since YeetShot opened, and your console has none saved. The picture can be dark or have parts missing until "
    "they are made. Press Warm up first, or press Play again to play without it.";

/// What came of it, for the page. gb: free storage it stopped at, for no_room
inline std::string prepare_said(const LongshotPrepareGot& g, bool no_room) {
    const auto n = [](uint32_t v, const char* one, const char* more) { return std::to_string(v) + " " + (v == 1 ? one : more); };
    const std::string made = n(g.shaders, "shader", "shaders") + " and " + n(g.pipelines, "pipeline", "pipelines") + " made" +
                             (g.shaders_kept && g.pipelines_kept ? ", " + n(g.shaders_kept, "shader", "shaders") + " and " + n(g.pipelines_kept, "pipeline", "pipelines") + " were there from before"
                              : g.shaders_kept ? ", " + n(g.shaders_kept, "shader was", "shaders were") + " there from before" : std::string());
    if (no_room) return "Precompile stopped: the console's storage is nearly full. " + made + ", and they are kept.";
    switch (g.result) {
    case LONGSHOT_PREPARE_DONE:
        if (g.pipelines_saved && g.memory_short) return "Precompile made what fits in memory at once: " + made + ". All of it is kept. For the rest, close YeetShot, open it and press Update again.";
        if (g.pipelines_saved) return "Precompile is done: " + made + ". All of it is kept, also when YeetShot closes. Press Play whenever you like.";
        return "Precompile is done: " + made + ". Press Play now, without closing YeetShot: the pipelines are kept only until it closes, the shaders for good.";
    case LONGSHOT_PREPARE_STOPPED:
        return "Precompile stopped: " + made + (g.pipelines_saved ? ". They are kept: Update goes on from there." : ". Press Play now to use them: the pipelines are kept only until YeetShot closes. The shaders are kept for good: Update goes on from there.");
    case LONGSHOT_PREPARE_NO_LIST:
        return "The game has no list of its shaders yet: press Build, which writes it.";
    case LONGSHOT_PREPARE_LOST:
        return "The console's graphics driver gave up during Precompile. The shaders made so far are kept. YeetShot has to start again: then press Update, which goes without what stopped it.";
    default:
        return "Precompile could not run: the renderer did not start, or the shaders could not be saved (is the console's storage full?). launcher.log says why.";
    }
}

}  // namespace longshot_xbox
