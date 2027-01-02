// (longshot) The mods' effects on this back end: output effects (longshot/gfx's gfx.outputEffect: the CRT filter and Colour vision
// among them), drawn over the finished picture at present, and screen effects (gfx.effect), drawn over the 3D scene before the gameplay
// upscale or over the upscale's picture before the HUD: d3d_effects.cpp.
#pragma once
#include <cstdint>
#include <functional>

#include "d3d_internal.h"

struct LsEffectStatus;

namespace d3d {

/// (replay_mu, once a present) The game side's list taken again when it changed (new effects translated and their pipelines made),
/// the effects' GPU times read and judged, and what became of each told to the game side. With no mod's effect ever listed: one call,
/// and its generation compared. world: whether the frame drew the game's 3D world
void effects_present(bool world);
/// (replay_mu) Whether an output effect runs: false at once with none
bool effects_on();
/// (replay_mu) The picture the effects start from
struct EffectsPicture {
    ID3D12Resource* res = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;                       // its view's: the presented one, not sRGB
    uint32_t x = 0, y = 0, w = 0, h = 0;                            // the part shown
    bool whole = false;                                             // all of res is shown
    std::function<void(D3D12_RESOURCE_STATES)> state;               // its transition, by its owner
};
/// (replay_mu) The output effects recorded on the open list over the picture, in their order, the last one's last pass into `to` (of
/// w x h, `format`, in PRESENT before and after). false: none drawn, `to` left alone (the caller copies the picture itself)
bool effects_draw(const EffectsPicture& p, ID3D12Resource* to, D3D12_CPU_DESCRIPTOR_HANDLE view, DXGI_FORMAT format);

/// (replay_mu) beforeUpscale's screen effects, drawn into the gameplay upscale's input in through view: whichever upscaler reads it next
/// finds them in it. Nothing with none on, and once over a picture, however often it is upscaled
void effects_scene(const nvn_tex& in, const nvn_view* view);
/// (replay_mu) The screen effects over the gameplay upscale's picture, out through view: afterUpscale's, then beforeHud's. Nothing with
/// none on. kept: the game's pass may come again in a frame and leave the picture as it was (d3d_temporal.cpp's): they are on it already
void effects_screen(const nvn_tex& out, const nvn_view* view, bool kept);

/// (any thread) A mod's effects as they run, for its page in the Mods tab: how many it has, at most `cap` written
int effects_of(const char* mod, LsEffectStatus* out, int cap);
/// (any thread) The player's switch of a mod's effect, by its place in that list. false: no such effect
bool effects_player(const char* mod, int index, bool on);

}  // namespace d3d
