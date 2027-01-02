// (longshot) Recording the game's picture for the app, which makes the video (d3d_record.cpp; xbox/app/recorder.h). docs/d3d12.md section 10
#pragma once

#include "d3d_internal.h"

namespace mkwvk::paint {
class List;
}

namespace d3d {

/// (replay_mu, at each present) The menu's row and the pictures that came back. Whether this present's picture is to be taken
bool record_present();
/// (replay_mu) The picture shown, before the menu: w x h at x, y of res, read in `format`. state brings res into a state; null: res
/// is at rest in PRESENT, and left so (a buffer of the swapchain, or the picture under HDR10)
void record_take(ID3D12Resource* res, DXGI_FORMAT format, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                 const std::function<void(D3D12_RESOURCE_STATES)>& state);
/// (replay_mu) Whether there is something to say of the recording in the picture's corner (never in the recording itself), and that
bool record_mark();
void record_mark_draw(mkwvk::paint::List* dl, uint32_t w, uint32_t h);

}  // namespace d3d
