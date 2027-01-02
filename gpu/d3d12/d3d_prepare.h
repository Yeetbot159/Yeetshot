// (longshot) The one-time preparation on the Direct3D 12 back end (d3d_prepare.cpp; docs/d3d12.md section 3.5): every program
// of the game's shader list translated into the program cache ahead of play
#pragma once

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

#include "d3d_prepare_journal.h"

namespace d3d {

/// A stage of the shader list: its key as the list has it, its NVN stage, and where its control section and code area lie in
/// the file (the code area follows the control section)
struct SeedStage {
    uint64_t key = 0;
    uint32_t stage = 0, control_bytes = 0, code_bytes = 0;
    int64_t at = 0;
};
/// The shader list as read: each stage once, and each program's stages (indices into stages)
struct SeedList {
    std::vector<SeedStage> stages;
    std::vector<std::vector<uint32_t>> programs;
    std::string why;   // (what is wrong with a file that does not read)
};

/// The shader list's file (nx2/shader_census.py's <out>), from its start: each stage's place and each program's stages.
/// false: not one, or cut short (why says which)
bool seed_list_read(FILE* f, SeedList* out);

/// How far a preparation asked for by the launcher is (d3d_prepare_api.cpp, docs/d3d12.md section 3.9): its step (0 the shaders, 1 the
/// pipelines, 2 the draws' ones, 3 the pipelines of programs never met), what is done of it, and the same by the size of its code
struct PrepareStep {
    int step = 0;
    uint32_t done = 0, total = 0;
    uint64_t work_done = 0, work_total = 0;
};
/// Who follows it, and what came of it
struct PrepareFollow {
    std::function<bool(const PrepareStep&)> at;   // (the preparing thread, often; true: stop)
    size_t made = 0, kept = 0, left = 0;          // the shaders translated now, kept from before, left to play
    size_t pipelines = 0, pipelines_kept = 0;     // (made now, on the disk from before)
    int workers = 0;                              // (the threads for pipelines that are not the driver's slowest; 0: as many as in the game)
    bool saved = false;                           // (the pipelines stay on the disk: d3d_pipestore.cpp)
    uint64_t from_mb = 0;                         // (in use before the first pipeline: what both calls count from)
    bool memory_short = false;                    // (more pipelines would have taken the game's memory)
};
enum class PrepareEnd { kDone, kStopped, kNoList, kNoCache, kLost };
/// A compute or mesh program of the list, kept in the program cache: its key, and its stages' bytes
struct PreparedProgram {
    uint64_t key = 0, code = 0;
    bool compute = false;
};
/// Every program of the shader list at path translated into the program cache unless it is kept; made: those with compute pipelines.
/// Then their pipelines made, the slowest first, and kept on the disk where the driver takes that; else as many as fit held for the game
/// that starts in this process
PrepareEnd prepare_list(const std::string& path, PrepareFollow& follow, std::vector<PreparedProgram>& made);
/// unseen: where the pipelines are held in memory and play has noted enough of what it dispatches (d3d_seen_programs.h), the programs never
/// met, which are not made yet. They are made by a second call, with null, after the draws' ones
PrepareEnd prepare_pipelines(const std::vector<PreparedProgram>& programs, PrepareFollow& follow, std::vector<PreparedProgram>* unseen);
/// (d3d_drawlist.cpp) After those, the draws' pipelines play asked for, held for the game as the others where the disk keeps none; where
/// it does, those that the players' lists beside the shader list name as well
PrepareEnd prepare_draws(const std::string& list, PrepareFollow& follow);
/// (d3d_drawlist.cpp) The programs of the draws noted in play here and shared by players; none where no draws are made ahead
std::unordered_set<uint64_t> draws_wanted();
constexpr size_t kDrawsFlight = 12;          // (the draws' step: some 40 take the driver one to four minutes each, several of them at once)
constexpr size_t kPipesFlight = 6;           // (more than the workers: one the driver sticks in does not hold the rest)
// (one not made by then is waited for no more. The largest take a Series S 107 to 163 s: at 120 the three or four of them still being
// made held hundreds of MB, which counted as the pipelines', and it stopped after 237 of 4,063)
constexpr double kPipeMostS = 240;
constexpr uint64_t kPipesMostMb = 500;       // (what they may add to the memory in use: the game needs the rest)
constexpr uint64_t kDrawsHeldMb = 250;       // (the draws' ones, where they are held in memory: beside some 250 of the compute programs')

/// (api_start, the swapchain made) RX_D3D12_PREPARE=1: the preparation started on a thread of its own, the game going on
void prepare_start();

}  // namespace d3d
