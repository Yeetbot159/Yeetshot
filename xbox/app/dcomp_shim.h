// DComp.DLL as the app answers it (xbox/app/modules.h add_virtual). Mesa's Dozen presents through DirectComposition
// (src/vulkan/wsi/wsi_common_win32.cpp): it makes a swap chain with CreateSwapChainForComposition, then
// DCompositionCreateDevice, CreateTargetForHwnd, CreateVisual, SetRoot, SetContent(swap chain) and Commit. DirectComposition
// is the desktop's (dcomp.h is WINAPI_PARTITION_DESKTOP); a UWP app has Windows.UI.Composition instead. These objects
// answer those calls and nothing else, and at each Commit hand the target's swap chain to the app (present.h), which
// shows it on the CoreWindow.
//
// Portable: no WinRT, so the PC test (xbox/app/test/test_dozen.cpp) and the PC runner (xbox/app/test/pc_run.cpp) present
// through it on a desktop GPU.
#pragma once
#include <windows.h>
#include <unknwn.h>

#include "../../gpu/d3d12/d3d_record_abi.h"

namespace longshot_xbox::dcomp {

// The window handle Dozen's surface is made with: no window, a value Dozen only keeps, to give back to GetClientRect (the
// game module's, host/uwp/win32_uwp.c: the platform's window size) and to CreateTargetForHwnd here
inline const HWND kWindowToken = reinterpret_cast<HWND>(uintptr_t(0x4C53));

// The renderer's surface (LongshotUwpPlatform create_vk_surface): vkCreateWin32SurfaceKHR of the vulkan-1.dll the
// module set gives out (Dozen) on kWindowToken. 1 if made
int create_vk_surface(void* instance, void* surface_out);

// What a Commit shows: the swap chain Dozen set on its visual (an IDXGISwapChain1), or nullptr once it took it away. Called
// on the committing thread (the game's render thread), only when it changed.
using Show = void (*)(IUnknown* swapchain);
void set_show(Show show);

// Whether something was presented on a swap chain that was shown: until then the window shows nothing of it
bool presented(IUnknown* swapchain);

// HDR10 on the TV, as the Direct3D 12 renderer asks for it (gpu/d3d12/d3d_hdr.cpp): an export of ours, LongshotDisplayHdr. The
// renderer and the app come in one package, so this is no change to the game module's table (uwp_platform.h), which the
// player would have to build again for. Called at each present, on the render thread: it never waits. want: 1 the TV's HDR10
// mode, 0 its own again, -1 only asked. What the TV shows, now: the renderer presents HDR10 while that is `on`
enum class HdrScreen : int { none /* the TV has no such mode */, offered, asked, on, refused };
using DisplayHdr = HdrScreen (*)(int want);
void set_display_hdr(DisplayHdr ask);

// The video of the game's picture (recorder.h), as the renderer asks for it at each present while it is on (gpu/d3d12/d3d_record.cpp):
// another export of ours, LongshotRecord. None set: it answers that this app has no recorder
using Record = int (*)(int what, const longshot_record::Picture* picture);
void set_recorder(Record record);

// The DLL's exports by name (DCompositionCreateDevice, LongshotDisplayHdr, LongshotRecord), for modules::add_virtual("dcomp.dll", lookup)
void* lookup(const char* name);

}  // namespace longshot_xbox::dcomp
