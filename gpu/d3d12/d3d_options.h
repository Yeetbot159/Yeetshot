// (longshot) The player's settings on Direct3D 12 (d3d_menu_stubs.cpp): the host's option() answered from the Insert menu's rows
// as the Vulkan back end answers it. The menu itself (vk_menu.cpp, built into this DLL: d3d_menu_stubs.cpp) reads and saves
// longshot_options.ini. No Direct3D and no menu types here: d3d_api.cpp, built with the back end's own flags, includes it.
#pragma once

#include <cstdint>
#include <string>

struct MkwVkSetting;

namespace d3d {

/// The host's option(id) (MkwVkRenderer.option, gpu/vk/vk_api.h): any thread
int options_answer(int id);
/// This GPU, for the answers the Vulkan back end takes from its device policy (device_policy.h): HOS_OPT_NATIVE_ZSTD,
/// 2 (the zstd decode keeps its virtual core) on an Intel integrated GPU, else 1; 0 until it is told
void options_gpu(bool intel_integrated);
/// The host's option_set(id, value): the menu's (vk_menu.cpp menu_option_set: the mouse's sensitivity, Link's age, what plays
/// the controller used last)
void options_set(int id, int value);
/// The control bridge's setting and setting_set (host/control.c): the menu's rows (vk_menu.cpp menu_setting, menu_setting_set)
int options_setting(int index, MkwVkSetting* out);
int options_setting_set(const char* key, int value, MkwVkSetting* out);
/// One line of what the host gets for the rows that cost the GPU or that a player sees at once, for the log
std::string options_summary();
/// Intel XeSS asked for: the Upscaler row's Intel XeSS or its Native AA, or RX_VK_XESS=1 / 2 over the row (0: never), as the
/// Vulkan back end reads them (xess_rules.h env_mode)
bool options_xess();
/// Its Native AA asked for: the row's Intel XeSS Native AA, or RX_VK_XESS=2 (and up) over the row (the render size then the
/// output's: the anti-aliasing alone)
bool options_xess_native();
/// RX_VK_XESS=0: no XeSS in this run, Intel's library not loaded
bool options_xess_never();
/// AMD FSR 3.1 asked for: the Upscaler row, or RX_VK_FSR over it (0 never, 1 always), as on Vulkan (d3d_settings.cpp)
bool options_fsr3();
/// AMD FSR 3.1's frame generation asked for: the Frame generation row, or RX_VK_FSR_FG over it (d3d_settings.cpp)
bool options_fsr3_framegen();
/// The Upscaler row's Off: no upscaler at all (d3d_temporal.cpp temporal_stretch, when XeSS does not draw over it)
bool options_upscaler_off();
/// The frames XeSS-FG makes between two of the game's (d3d_xefg.cpp): RX_D3D12_XEFG over the Frame generation row (0 to 3:
/// an RX_D3D12_XEFG of 0 never); the row's Off none, Auto and 2x one, 3x two, 4x and up three. Read at each present
int options_framegen();
/// (pure: tests/test_d3d12_frame_rows.py) The V-Sync row's present on this back end, for its value (0 Auto, 1 On, 2 Off) or
/// the environment's switch over it (env: RX_VK_FIFO, RX_VK_IMMEDIATE, or nullptr): the sync interval, and whether the
/// present tears (DXGI_PRESENT_ALLOW_TEARING). Auto: no wait and no tearing (the flip model drops a frame the display did not take), as before the row was read;
/// On: each present waits for a refresh; Off: at once, tearing where the swapchain allows it (tearing) and no proxy of the
/// frame generation's is in between
void options_vsync_present(int row, const char* env, bool tearing, unsigned* sync, bool* tear);
/// The V-Sync row's present now, by the game's settings snapshot (d3d_settings.cpp): the sync interval, and whether it tears
/// (tearing: the swapchain can), as options_vsync_present
void options_vsync_now(bool tearing, unsigned* sync, bool* tear);
/// Intel XeLL's row at the start: whether latency reduction is asked for (opts.xell); RX_D3D12_XELL over it (d3d_present.cpp)
bool options_xell();
/// RX_D3D12_XEFG is set for this run: it chooses over the Frame generation row (its 0: no XeSS-FG at all)
bool options_framegen_env();
/// The Insert menu is open (the host's option 1): any thread
bool options_menu_open();
/// (the present's thread) n frames XeSS-FG made and showed at the last present, beside the game's: the FPS counter's
void options_note_made_frames(int n);

}  // namespace d3d
