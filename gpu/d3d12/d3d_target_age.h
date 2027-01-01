// (longshot) How long the renderer keeps a render target nothing may need any more, by how near the console's memory limit is
// (d3d_pressure.h's levels). A Series S held up to 174 MB of targets another had replaced at their address, shadow maps whose size
// changes with the light most of all, and up to 165 MB of those the game had finalized, while its pipelines were made one at a time for want
// of room. No Direct3D here: tests/test_d3d12_target_age.py runs it.
#pragma once

#include <cstdint>

namespace d3d {

/// The presents a target goes unused before it is let go, once another was drawn over it from the same start. On a PC the game often
/// takes it again a few presents later (60; 8 with a budget of video memory). With a memory limit few are worth their room: a new one takes a
/// pooled resource
inline uint64_t replaced_unused(bool budget, uint64_t limit_mb, int level) {
    if (!limit_mb) return budget ? 8 : 60;
    return level >= 1 ? 4 : 8;
}

/// The presents a target of a texture the game finalized goes unused before it is let go at the soft level (1), whatever the video memory
/// says; 0: not for that. A game may make a new texture there and sample what was drawn before, so not at once. From level 2 on
/// targets_pressure lets all idle ones go, those not finalized too, which at this level stay: a shadow map drawn once is still sampled
constexpr uint64_t kReleasedSoft = 180;
inline uint64_t released_soft(int level) { return level == 1 ? kReleasedSoft : 0; }

/// Presents a finalized target goes unused before it is let go even at level 0 on a memory-limited console (limit_mb > 0);
/// 0 without a hard limit. On Series S (v4.4.0.197), 21 targets (72 MB) sat untouched for 600+ presents below level 1
constexpr uint64_t kReleasedConsole = 600;
inline uint64_t released_console(uint64_t limit_mb, int level) { return limit_mb && level == 0 ? kReleasedConsole : 0; }

}  // namespace d3d
