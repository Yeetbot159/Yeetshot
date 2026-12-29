// (longshot) AMD FSR 3.1's frame interpolation on the Direct3D 12 back end (d3d_fsr3fi.cpp): the frame between two of the game's.
// d3d_framegen.cpp gives it the frames and shows what it makes. docs/d3d12.md section 9.
#pragma once

#include <cstdint>

#include "d3d_pass_image.h"
#include "../vk/fsr3_math.h"

namespace d3d {

/// As fsr3_start, fsr3_state and fsr3_try (d3d_fsr3.h): 0 not asked for, 1 its passes being made, 2 ready, 3 not here, 4 to be tried
void fsr3fi_start();
int fsr3fi_state();
void fsr3fi_try();

/// One of the game's frames. color is what is interpolated (R8G8B8A8_UNORM, as presented), the picture before the HUD when hudless; the
/// depth reversed and the motion to the frame before in render pixels, as Fsr3Frame's
struct Fsr3FiFrame {
    pass_image::Image *color = nullptr, *depth = nullptr, *motion = nullptr;
    float jitter[2]{};
    mkwvk::fsr3_math::Camera camera;
    bool hudless = false;
    bool reset = false;   // (the frame before is not this one's: a cut, a gap)
};
/// (replay_mu, once each of the game's frames) The passes on the open list. The frame half way between the one before and this one, or
/// null: a reset (*why empty), or it could not (*why). It is the caller's until the next call
pass_image::Image* fsr3fi_frame(const Fsr3FiFrame& f, const char** why);
/// (replay_mu) What the GPU is past of the images let go, released; all: the images let go
void fsr3fi_tidy(bool all);

}  // namespace d3d
