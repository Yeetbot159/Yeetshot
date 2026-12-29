// (longshot) The Insert menu's overlays on Direct3D 12 (d3d_ui_game.cpp: gpu/vk/vk_imgui.h's mkwvk::ui, drawn here): what the
// present tells them. vk_menu.cpp's menu_record draws the start-up screen, the menu and the FPS counter with Dear ImGui, and
// its ui::record lands here, over the buffer ui_target named.
#pragma once

#include "d3d_internal.h"

namespace mkwvk {
/// (d3d_ui_game.cpp) The Insert menu is open (the game side's UI frame is modal), or a UI window holds the input:
/// MkwVkRenderer.renderer_status's input_held, which the host's game settings and the menu's store read
bool ui_modal();
bool ui_captures_input();
} // namespace mkwvk

namespace d3d {

/// (replay_mu, present) The buffer menu_record's drawing goes over next: the swapchain's (in PRESENT before and after), its
/// render target view and format. Null: nothing is drawn (the frame's ImGui frame is ended all the same)
void ui_target(ID3D12Resource* buffer, D3D12_CPU_DESCRIPTOR_HANDLE view, DXGI_FORMAT format);
/// (replay_mu, present) What was recorded so far ends at timeline value gpu (cmd_flush's): the textures the overlays let go
/// before it are released once the GPU passed it
void ui_sent(uint64_t gpu);

// ---- d3d_menu_stubs.cpp: the Insert menu (gpu/vk/vk_menu.cpp, built into this DLL) and what it asks this back end ----
/// (mkwvk_init, the device made) The menu's device filled from this one's, and its rows read from longshot_options.ini
/// (menu_init): before the host asks any option
void menu_start();
/// (start, the window known) Auto (this PC)'s hardware, as the Vulkan back end gives it (vk_main.cpp auto_profile): the
/// screen the window is on among it
void menu_window_known();
/// (replay_mu, each present, the picture copied into the swapchain's buffer, in PRESENT, w x h) The menu's frame: its keys,
/// gamepad and mouse (menu_tick), then the start-up screen, the menu and the FPS counter drawn over the buffer (menu_record,
/// d3d_ui_game.cpp), and the Vibration strength row's buzz. picture_w x picture_h: the game's picture shown (0 x 0: none, the
/// buffer cleared), its frame counted for the FPS counter. again: the second buffer of a frame shown twice (frame generation): what
/// the first had, its keys not read again
void menu_frame(ID3D12Resource* buffer, D3D12_CPU_DESCRIPTOR_HANDLE view, DXGI_FORMAT format, uint32_t w, uint32_t h,
                uint32_t picture_w, uint32_t picture_h, bool again = false);
/// (d3d_present.cpp, the swapchain made or its buffers resized) counted, as the Vulkan back end counts its swapchains made: the
/// performance summary's swapchain_recreated
void menu_swapchain_made();
/// (d3d_present.cpp) The game's window (null: none)
HWND present_window();
/// (d3d_present.cpp) The refresh of the display the game is on in mHz, 0 when not known: the console's as the app says it, a PC's
/// monitor asked once a second at most. Any thread
int present_refresh_mhz();
/// (d3d_prepare.cpp, its thread) The preparation's progress for the note over the game (vk_menu.cpp menu_shader_progress):
/// done of total programs, finished once the last are made
void menu_prepare_progress(int64_t done, int64_t total, bool finished);

}  // namespace d3d
