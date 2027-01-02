// (longshot) The temporal upscaler's frame chain on the Direct3D 12 back end (d3d_temporal.cpp; docs/d3d12.md section 9): the
// scene's camera and depth taken at its draws, its colour, depth and motion made at the gameplay upscale, and Intel XeSS
// (d3d_xess.cpp) drawing the game's gameplay upscale with them
#pragma once

#include "d3d_actor_motion.h"
#include "d3d_pass_image.h"
#include "../vk/fsr3_math.h"

#include <atomic>

#include "d3d_internal.h"

namespace d3d {

/// (api_start, the swapchain made) XeSS asked for (d3d_menu_stubs.cpp options_xess) and found here: the chain is on, and XeSS's
/// pipelines are built in the background meanwhile. Logged either way. Not asked for: nothing (no library loaded at a start
/// that does not use it); the Upscaler row can ask later (temporal_follow)
void temporal_start();

/// Whether the chain is on: XeSS draws the gameplay upscale (temporal_start, then temporal_follow as the Upscaler row
/// changes). Read by every draw before it calls temporal_note_scene, and by the host's thread (the jitter) and the menu's
extern std::atomic<bool> temporal_on;

/// (any thread) Intel's library loaded and an XeSS context made on a thread of its own (xess_probe), and, where XeSS is chosen, a
/// context made ahead for the first frame (xess_prebuild), once a run: asked for what the menu offers (d3d_api.cpp
/// api_capabilities), and by the chain when the row chooses XeSS. Nothing when asked before, or with RX_VK_XESS=0
void temporal_probe();

/// (any thread) XeSS here, as far as is known: -1 not asked yet, 0 being asked (temporal_probe), 1 here, 2 not here
int temporal_xess_here();

/// (any thread) XeSS runs when asked for: here, and not failed for good this run (a failure the row's change takes back:
/// temporal_retry)
bool temporal_xess_runs();

/// (any thread: the menu's, as the Upscaler row or the Render resolution changes) A failed XeSS tried again at the next
/// gameplay upscale, as the Vulkan back end's temporal_reset_failure
void temporal_retry();

/// (replay_mu, each of the game's upscale passes that does not run here: d3d_draw.cpp upscale_stub) The chain follows the
/// Upscaler row: on when XeSS is chosen and here (asked for first when it was not: temporal_probe), its history new; off when
/// it is not, its context and images let go (their video memory given back once the GPU is past them); XeSS's Native AA
/// as the row says. Logged as it changes
void temporal_follow();

/// The Upscaler row's Off with XeSS not drawing: no upscaler, the gameplay upscale a plain linear stretch of the 3D
/// (d3d_draw.cpp upscale_stub; the Vulkan back end's temporal_off)
bool temporal_stretch();

/// XeSS's Native AA is on: the game draws its 3D at the output's size (the host's options 2 and 3, as the Vulkan back end's
/// temporal_full_scale), XeSS anti-aliasing it alone
bool temporal_full_scale();

/// The Upscaler row's value of the engine that draws the gameplay upscale (FSR3, XESS, XESS_AA); GAME: none does
int temporal_drawing();

/// (replay_mu) A draw into colour target color0 (its view's format and the area drawn, width x height) with depth target depth
/// (at level depth_level), its vertex stage's uniform buffer 0 at camera (camera_size bytes): the scene's camera and depth when
/// it is the scene's draw (the largest of the frame, its target the scene's format, the block a perspective camera's)
void temporal_note_scene(const Target* color0, DXGI_FORMAT format, uint32_t width, uint32_t height, Target* depth,
                         uint32_t depth_level, uint64_t camera, uint64_t camera_size);

/// (replay_mu, d3d_draw.cpp draw_one) An indexed triangle list drawn into a colour target of `format`, width x height, and a depth target:
/// kept with its pose when it is a skinned model's in the scene, whose own motion temporal_upscale then draws (d3d_actor_motion.h)
struct DrawArgs;
void temporal_note_actor(const State& s, const DrawArgs& a, DXGI_FORMAT format, uint32_t width, uint32_t height, const Target* depth);

/// A skinned draw drawn again into the motion image, w x h of it, where depth shows it: its model, what actor_motion::constants made of its
/// cameras and poses, and the shaders' push constants
struct ActorDraw {
    const actor_motion::Model* model;
    std::vector<float> constants;
    actor_motion::Push push;
};
/// (replay_mu, d3d_actor_motion_gpu.inc) Those draws recorded, motion in RENDER_TARGET. Returns how many were
int actor_motion_draw(ID3D12Resource* motion, Target* depth, uint32_t w, uint32_t h, const std::vector<ActorDraw>& draws);

/// (replay_mu, d3d_draw.cpp upscale_stub) The game's gameplay upscale, a network that does not run here, drawn by XeSS instead:
/// from in (the network's input, the scene as it samples it) into out (its picture). false: not this time (the reason is
/// logged), the stand-in draws it
bool temporal_upscale(uint64_t program, const nvn_tex& in, const nvn_view* in_view, const nvn_tex& out, const nvn_view* out_view);
/// (replay_mu, after it) Whether that pass left the picture as an earlier one of the frame drew it: what goes over it is on it already
bool temporal_kept();

/// The scene of the frame being upscaled, as the mods' world layer draws with it (d3d_world.cpp): its camera, and the depth its draws
/// left. depth null: this frame had none
struct WorldScene {
    float view_projection[16]{}, projection[16]{}, jitter[2]{};   // (row major, the jitter in them; the jitter in clip space)
    uint32_t width = 0, height = 0;
    Target* depth = nullptr;
};
/// (replay_mu, before the gameplay upscale of in into out is drawn) That scene, with the chain off too: its draws are noted for the layer
/// alone then (world_on)
WorldScene temporal_world_scene(const nvn_tex& in, const nvn_tex& out);

/// What frame generation takes of a frame AMD FSR 3.1 drew (d3d_framegen.cpp): its depth, reversed, and its motion to the frame before
struct TemporalScene {
    pass_image::Image *depth = nullptr, *motion = nullptr;
    float jitter[2]{};
    mkwvk::fsr3_math::Camera camera;
    bool reset = false;
};
/// (replay_mu) That of the game's frame `now` (the presents before it), or null: FSR 3.1 did not draw it
const TemporalScene* temporal_scene(int64_t now);

/// (any thread: the host's, once a frame) The camera jitter the host gives the game's projection (host/rx_backend.c
/// hos_dlss_jitter_clip): the scene's size and the sequence's length while XeSS draws the upscale; none otherwise
MkwVkJitter temporal_jitter_sample();

}  // namespace d3d
