// (longshot) The Direct3D 12 back end's draws and dispatches (d3d_draw.cpp, docs/d3d12.md section 4): what the replay asks of
// them. Everything here runs under replay_mu, on the open command list.
#pragma once

#include "d3d_internal.h"

namespace d3d {

/// The draws' checks (setup) before the host is told this back end starts: false when it cannot draw, and the host starts
/// Vulkan instead (F1 of the port's review)
bool draw_path_ready();

/// A draw as the op stream gives it (NOP_DRAW, NOP_DRAW_IDX). indirect: NOP_DRAW_INDIRECT's, whose counts and bases the GPU reads there, from
/// max records stride apart, as many as the word at count_addr says when there is one (count and instances are then 1 here)
struct DrawArgs {
    int prim = 0;          // NVNdrawPrimitive
    bool indexed = false;
    int itype = 0;         // NVNindexType: 0 u8, 1 u16, 2 u32
    int first = 0, count = 0;
    int base_vertex = 0, base_instance = 0, instances = 1;
    uint64_t ibuf = 0;     // the index buffer's GPU address
    uint64_t indirect = 0, count_addr = 0;
    int max = 0, stride = 0;
};

/// A mesh draw as the op stream gives it (NOP_DRAW_MESH, nvn_p_draw_mesh). kind 0: direct, x the first task workgroup and y the
/// count; 1: indirect, {count, first} at `indirect`, which a GPU pass may write; 2: the same with a draw count at count_addr
struct MeshArgs {
    int kind = 0;
    int x = 0, y = 0, z = 0, max = 0, stride = 0;
    uint64_t indirect = 0, count_addr = 0;
};

/// The draw for the bound state into the bound targets; false when it is left out (the caller counts it)
bool draw(const State& s, const Attachment color[8], const Attachment& depth, const DrawArgs& a);
/// A mesh draw of the bound mesh program (Eden's compute fallback: its task and mesh stages as compute dispatches, their records
/// drawn by a vertex stage made for them); false when it is left out
bool draw_mesh(const State& s, const Attachment color[8], const Attachment& depth, const MeshArgs& m);
/// A dispatch of the bound compute program (s.grid holds its group counts); false when left out
bool dispatch(const State& s);
/// A dispatch whose group counts the GPU reads at addr (NOP_DISPATCH_INDIRECT): from the pool opened in place there, so what an
/// earlier pass wrote is what it takes. false: left out (the arguments are not in a pool opened in place)
bool dispatch_indirect(const State& s, uint64_t addr);
/// What a draw's targets give its program (types: what the fragment stage's outputs are written as, which the program's key holds) and
/// its pipeline
struct TargetFormats {
    uint8_t types[8]{};
    DXGI_FORMAT rtv[8]{};
    UINT nrt = 0;
    DXGI_FORMAT dsv = DXGI_FORMAT_UNKNOWN;
    int samples = 1;
};
/// A draw's into these targets
void target_formats(const Attachment color[8], const Attachment& depth, TargetFormats* out);
/// Those of the draws after a NOP_SET_RT the replay has not reached (target_formats', no target or view made)
void target_formats_ahead(const nvn_p_set_rt& rt, TargetFormats* out);
/// (replay_mu; d3d_replay.cpp translate_ahead) What a draw, a mesh draw or a dispatch further on asks for, with the state s the replay
/// will have there, started now as the replay's would: its program's translation when it is not made (its front end here, its back
/// half on a worker), else, unless pipes is null, its pipelines, those not asked for before counted in it. Not null: the program, which is
/// being translated
struct AheadOp {
    enum Kind { kDraw, kMesh, kDispatch } kind = kDraw;
    DrawArgs draw;   // (kDraw's: its primitive, count and index type)
};
const void* op_ahead(const State& s, const AheadOp& op, const TargetFormats& targets, int64_t* pipes);
/// NOP_BARRIER: the GPU's work before it done with its writes before the work after it starts
void barrier();
bool draw_log_on();   // (RX_D3D12_LOG_DRAWS: the frame being logged is recorded now)
/// (d3d_present.cpp, each present) RX_D3D12_LOG_DRAWS_BUSY=<draws>: the draw log takes the frame five presents after the first one
/// that recorded that many draws
void draw_log_present(int64_t number, int64_t frame_draws);
void draws_frame_end();   // (at each present: the bounce's homes age)
/// (replay_mu, at each present, no list open) The pipeline store's graphics pipelines made again from their shaders, in place
/// of the ones its blobs made; those are let go once the GPU is past the work that drew with them (docs/d3d12.md section 3.7)
void pipes_remade(int64_t present);
/// (replay_mu) the op stream writes [dst, dst + n) from the CPU (a clear, a copy, a uniform update): the open list's uniform
/// copies over it are not given again
void homes_stream_write(uint64_t dst, uint64_t n, const char* what);
/// (any thread: the retirer, once it wrote) a buffer copy, a clear or an event word written to guest memory [dst, dst + n) once
/// the GPU passed the work before it: the open list's uniform copies over it are not given again
void cbuf_retired_write(uint64_t dst, uint64_t n);
/// The present the draw log's frame follows; -1 while there is none
int64_t draw_log_frame();
/// (d3d_present.cpp, the logged frame's present) what to log once the GPU ran the frame: its indirect mesh draws' arguments as
/// the GPU left them in guest memory (null: none)
std::function<void()> draw_log_after();
/// (frame_info, the log) draws made, and those left out by why
void draw_stats(int64_t* drawn, int64_t* no_program, int64_t* no_pipeline, int64_t* other);
/// (the presents' line) those left out since the last call, by reason; empty: none
std::string left_out_why();
/// The same since its own last call: what a look at the picture was made without (d3d_picture_watch.cpp)
std::string left_out_lately();
void left_lately_note(const char* why);   // (any thread; a literal) something more that line is to say
/// (replay_mu) How many pipelines the draws took so far, of how many programs, and why more than one each (d3d_pipe_variety.h); empty: no
/// more than at the last call
std::string pipelines_variety();
/// (replay_mu: the FPS counter's Dev lines, d3d_menu_stubs.cpp, in the present) the passes so far (draws into other targets than the
/// draw before's) and the mesh draws drawn, both routes
void draw_counts(int64_t* passes, int64_t* mesh);

}  // namespace d3d
