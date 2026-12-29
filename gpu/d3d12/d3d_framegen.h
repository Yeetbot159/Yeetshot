// (longshot) Frame generation on the Direct3D 12 back end (d3d_framegen.cpp): AMD FSR 3.1's frame between each two of the game's
// (d3d_fsr3fi.cpp), the HUD laid over it as it is, and when each is shown. docs/d3d12.md section 9.
#pragma once

#include <algorithm>
#include <cstdint>

#ifndef FRAMEGEN_PACE_ONLY
#include "d3d_pass_image.h"
#include "../vk/vk_present_rect.h"
#endif

namespace d3d {

/// When the made frame and the game's are shown, in refreshes of the screen after the one before
struct FramegenPace {
    bool on = false;
    unsigned made = 0, game = 0;
};
/// The pace for a game that needs work_ns a frame on a screen of period_ns: every refresh the game leaves is shared by the two, the made
/// frame half way. Off while the game keeps up with the screen, or so nearly that showing two a frame would hold it back: on from 1.75
/// refreshes a frame (34 a second at 60 Hz), and kept (was_on) down to 1.45, so it does not come and go
inline FramegenPace framegen_pace(int64_t work_ns, int64_t period_ns, bool was_on) {
    FramegenPace p;
    if (work_ns <= 0 || period_ns <= 0) return p;
    const double refreshes = (double)work_ns / (double)period_ns;
    if (refreshes < (was_on ? 1.45 : 1.75)) return p;
    const unsigned all = (unsigned)std::clamp(refreshes + 0.15, 2.0, 8.0);   // (a present waits for 4 refreshes at the most)
    p.on = true, p.game = all / 2, p.made = all - p.game;
    return p;
}

/// The time a frame needs: the game's own on the CPU, without what it waited, or the GPU's, the longer. (With a GPU that needs 30 ms the
/// presents wait for the GPU as they do for the screen: with that wait taken off alone, such a game looked fast, and it came and went)
inline int64_t framegen_work(int64_t cpu_ns, int64_t gpu_ns) { return std::max(cpu_ns, gpu_ns); }

#ifndef FRAMEGEN_PACE_ONLY
/// (any thread) Frame generation asked for and not refused here
bool framegen_wanted();
/// RX_D3D12_FRAMEGEN_STILL=1 (a test of the whole path with no game): frames are made over a still scene of its own where no gameplay
/// upscale gave one, and whatever the screen's refresh
bool framegen_still();
/// (any thread) It makes frames now
bool framegen_making();

/// (replay_mu, the gameplay upscale drawn and sharpened) The picture before the HUD, kept for the present
void framegen_scene(const nvn_tex& out);

/// (replay_mu, the present of the game's frame `now`, its picture src at r) The frame half way between the one before and this one, in
/// R8G8B8A8_UNORM at r's size, and when both are shown. null: none this time, and the game's frame is shown alone as ever
pass_image::Image* framegen_frame(Target* src, const mkwvk::PresentSourceRect& r, int64_t now, FramegenPace* pace);
/// (replay_mu, after the frame's last present) blocked_ns: how long it waited for the screen and in its presents
void framegen_presented(int64_t blocked_ns);
#endif

}  // namespace d3d
