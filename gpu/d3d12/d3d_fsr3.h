// (longshot) AMD FSR 3.1's upscaler on the Direct3D 12 back end (d3d_fsr3.cpp): its passes, dispatched from what the temporal
// chain (d3d_temporal.cpp) makes for an upscaler. docs/d3d12.md section 9.
#pragma once

#include <cstdint>

#include "d3d_pass_image.h"
#include "../vk/fsr3_math.h"

namespace d3d {

/// (any thread) Its passes made, on a thread of their own, the first time
void fsr3_start();
/// (any thread) 0 not asked for, 1 being made, 2 ready, 3 not here (why logged), 4 made and not tried yet (fsr3_try)
int fsr3_state();
/// (replay_mu, once a frame while the state is 4) The passes tried on a small picture of their own before they draw the game's: some
/// frames recorded, then the GPU's answer read once it is there, without a wait for it. A console whose driver does not read the
/// images the passes write gets no broken picture: state 3, and the upscale stand-in stays
void fsr3_try();

/// One frame: the inputs at the render size (color as the game's network samples it, depth reversed, motion to the frame before in
/// render pixels), the picture at the output's
struct Fsr3Frame {
    pass_image::Image *color = nullptr, *depth = nullptr, *motion = nullptr, *output = nullptr;
    float jitter[2]{};           // (render pixels, x right and y down)
    uint32_t jitter_phases = 8;
    mkwvk::fsr3_math::Camera camera;
    bool reset = false;
};
/// (replay_mu) Its images for a render size and an output: 1 there, 2 made now (a new history), 0 not this frame (*why)
int fsr3_prepare(uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh, const char** why);
/// (replay_mu) The passes on the open list, after fsr3_prepare for the same sizes. false: not drawn, the history is lost
bool fsr3_execute(const Fsr3Frame& f);
/// (replay_mu) What the GPU is past of the images let go, released; all: the images let go
void fsr3_tidy(bool all);

}  // namespace d3d
