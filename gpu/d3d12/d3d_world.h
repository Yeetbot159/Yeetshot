// (longshot) The mods' world layer on this back end (d3d_world.cpp; docs/modding/world.md, docs/d3d12.md section 9): the lines, boxes,
// circles, billboards, texts and models script mods draw in the game's 3D scene, drawn into the gameplay upscale's picture, before the
// Sharpness row and the HUD.
#pragma once
#include <atomic>

#include "d3d_internal.h"

namespace d3d {

/// Whether a mod's list has something to draw: the scene's camera and depth are noted at its draws for it (d3d_temporal.h
/// temporal_note_scene), with XeSS and FSR off too. Any thread
extern std::atomic<bool> world_on;

/// (replay_mu, once a present) The game side's list taken when it changed, and what it no longer names let go
void world_present();

/// (replay_mu) The layer drawn into the gameplay upscale's picture, out through view: nothing when no mod draws in the world. scene: the
/// upscale's camera and depth. kept: the game's pass may come again in a frame and leave the picture as it was (d3d_temporal.cpp's;
/// the scene is taken then): the layer is on it already, and it is not said that it had no scene
struct WorldScene;
void world_draw(const nvn_tex& out, const nvn_view* view, const WorldScene& scene, bool kept);

}  // namespace d3d
