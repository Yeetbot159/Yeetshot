// (longshot) The gameplay upscale's passes beside the stand-in's: AMD's FSR 1 EASU for the fixed Render resolutions, and the
// Sharpness row's RCAS (d3d_upscale.cpp). What needs no Direct3D is here: tests/test_d3d12_upscale.py runs it.
#pragma once
#include <cstdint>

#include "../render/rx_nvn.h"   // (nvn_tex, nvn_view)

namespace d3d {

/// Whether EASU draws iw x ih into ow x oh: a fixed Render resolution's 50, 58 or 67 % (gpu/vk/vk_draw.cpp fixed_share_network, by
/// the sizes, a texel's rounding let be). 33 % is past EASU's 2x a side; from 75 % on the game's own network smooths the edges, and
/// the stand-in's FXAA does in its place
inline bool easu_takes(uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh) {
    const auto side = [](uint64_t i, uint64_t o) { return i && o * 100 <= i * 201 && (i - 1) * 100 < o * 68; };
    return side(iw, ow) && side(ih, oh);
}

/// fixed_share_upscale.comp's push constants. con: ffxFsrPopulateEasuConstants (third_party/fidelityfx-sdk gpu/fsr1/ffx_fsr1.h), the
/// input its whole image
struct EasuPush {
    int32_t size[2];
    uint32_t pad[2];
    float con[16];
};
inline EasuPush easu_push(uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh) {
    const float sx = (float)iw / (float)ow, sy = (float)ih / (float)oh, rx = 1.0f / (float)iw, ry = 1.0f / (float)ih;
    return {{(int32_t)ow, (int32_t)oh}, {0, 0},
            {sx, sy, 0.5f * sx - 0.5f, 0.5f * sy - 0.5f, rx, ry, rx, -ry, -rx, 2.0f * ry, rx, 2.0f * ry, 0.0f, 4.0f * ry, 0.0f, 0.0f}};
}

/// (replay_mu) The upscale network's output drawn by EASU from its input. false: not a size or a format it takes, or not made
bool easu_upscale(const nvn_tex& in, const nvn_view* in_view, const nvn_tex& out, const nvn_view* out_view);
/// (replay_mu) The Sharpness row over the upscaled scene (at 0 nothing, and its copy goes)
void sharpen_upscale(const nvn_tex& out, const nvn_view* view);

}  // namespace d3d
