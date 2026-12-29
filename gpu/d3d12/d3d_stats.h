// (longshot) The FPS counter's numbers (d3d_stats.cpp)
#pragma once

#include <cstdint>

#include "../../game/game.h"   // (the settings' capabilities)

namespace d3d {

/// (MkwVkRenderer.frame_stats, any thread) The numbers at the detail asked (LS_STATS_*), measured while a reader asks; 0: no
/// picture was shown yet
int frame_stats(LsFrameStats* out, int detail);
/// (MkwVkRenderer.frame_samples, any thread) The frames presented after since_ns, oldest first: their count
int frame_samples(LsStatsColumn* out, int cap, int64_t since_ns);
/// (at each present of the game's, on its thread, after vk_fps.cpp's fps_presented) What was asked, measured
void stats_present();

}  // namespace d3d
