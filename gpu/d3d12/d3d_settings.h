// (longshot) The game's settings on this back end (d3d_settings.cpp): the snapshot, and the rules the rows follow here. No
// Direct3D in it: tests/test_d3d12_render_resolution.py compiles it.
#pragma once

#include <functional>
#include <vector>

#include "../../game/game.h"   // (LsSettings and the settings' capabilities)
#include "../vk/upscaler_rows.h"

// (gpu/vk/settings/settings.h's, for the files of gpu/vk built in here: the same snapshots; zeros before the first)
namespace mkwvk {
const LsSettings& settings_now();
const LsSettings& settings_start();
bool settings_start_ready();
}

namespace d3d {

/// The Upscaler value whose Render resolution steps are drawn: Off's, MAKO Scaler's and FSR 3.1's their own; every other one's network does
/// not run from the row here, so the game's own draws and its steps hold (a saved DLAA does not ask for the full size).
/// xess: Intel XeSS runs here (temporal_xess_runs), and its two are theirs
inline int upscaler_here(int upscaler, bool xess) {
    namespace ur = mkwvk::upscaler_rows;
    if (ur::is_xess(upscaler)) return xess ? upscaler : ur::GAME;
    return upscaler == ur::OFF || upscaler == ur::MAKO || upscaler == ur::FSR3 ? upscaler : ur::GAME;
}

/// The 3D's share of the output the rows ask for, in 1/10000: its twelfth, as the Vulkan back end gives it (vk_drs.cpp
/// effective_resolution_scale). Auto: the full size (nothing here steps the size as the GPU's time asks, gpu/vk/drs.h)
inline int settings_scale(const LsSettings& s, bool xess) {
    namespace ur = mkwvk::upscaler_rows;
    const int upscaler = upscaler_here(s.dlss, xess), percent = ur::percent(ur::snap_render(upscaler, s.resolution));
    if (!percent || ur::full_scale(upscaler)) return 10000;
    return (int)((float)ur::twelfths((float)percent / 100.0f) * 10000.0f / 12.0f + 0.5f);
}

/// What the upscaler that draws adds to the mip bias of the game's world materials, by the Vulkan back end's rule
/// (upscaler_rows.h upscale_lod_bias_for). drawing: its value of the Upscaler row (temporal_drawing; GAME: none, 0). Auto is the full size
/// here (settings_scale), not the three quarters the rule takes it for
inline float settings_lod_bias(const LsSettings& s, int drawing) {
    const int set = s.dlss_lod_offset_centi;   // (0 Auto, -1; else n - 1 hundredths of a step below 0: vk_draw.cpp upscale_lod_bias)
    const float offset = set > 0 ? std::clamp(-(float)(set - 1) / 100.0f, -3.0f, 0.0f) : -1.0f;
    namespace ur = mkwvk::upscaler_rows;
    return ur::upscale_lod_bias_for(drawing, settings_scale(s, ur::is_xess(drawing)), offset);   // (XeSS that draws runs here)
}

/// The Anisotropic filtering row's value as so many times (0: the game's own), as the Vulkan back end's anisotropy_row
inline uint32_t anisotropy_times(int row) {
    constexpr uint32_t times[] = {0, 2, 4, 8, 16};
    return row >= 0 && row < 5 ? times[row] : 16u;
}

/// The game's settings snapshot taken (0: another layout's, refused; the one before stays), and the one now (null: none yet)
/// at_start: the run's as it started, for what takes a restart (null: the first taken)
int settings_taken(const LsSettings* now, const LsSettings* at_start = nullptr);
const LsSettings* settings_now();
/// The Anti-aliasing row's Off: the game's own anti-aliasing left out (d3d_draw.cpp game_aa_left_out)
bool game_aa_off();
/// The Upscaler row's Off: no upscaler at all, a plain linear stretch (d3d_temporal.cpp temporal_stretch)
bool options_upscaler_off();
/// The Anisotropic filtering row's now (anisotropy_times; no snapshot yet: the game's own)
uint32_t settings_anisotropy();
/// (replay_mu) settings_lod_bias of the settings now (RX_VK_UPSCALE_LOD_BIAS=0: 0)
float upscale_lod_bias(int drawing);
/// The status's part the rows decide: the 3D's scale, which the host gives the game (host/nn_vi.c realtime_step), and the 3D's
/// size at each Render resolution value
void settings_status(LsRendererStatus* out);
/// The status's language, the menu's now, and the capabilities' lists for the two Language rows (d3d_lang.cpp)
void language_status(LsRendererStatus* out);
void languages_caps(LsCapabilities* out);
/// (the UI's thread, each frame) The letters of the menu's language looked for, once a language: until they are found the status says
/// English. game_font: a font of the game's by name, empty without it; give: a font handed to the game side, which copies it
using GameFont = std::function<std::vector<unsigned char>(const char* name)>;
using GiveFont = std::function<void(const unsigned char* bytes, size_t size)>;
void language_letters(const GameFont& game_font, const GiveFont& give);

}  // namespace d3d
