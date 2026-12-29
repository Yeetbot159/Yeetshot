// What the CoreWindow shows: a Windows.UI.Composition tree with the launcher's picture at the bottom and the game's on top.
// Both are swap chains made for composition: the launcher's (Direct2D on Direct3D 11) and the game's, which Dozen makes
// on Direct3D 12 and hands over through DComp.DLL (dcomp_shim.h).
#pragma once
#include <unknwn.h>
#include <winrt/Windows.UI.Core.h>

namespace longshot_xbox::present {

// On the window's thread, before the others; once is enough
void init(winrt::Windows::UI::Core::CoreWindow const& window);

// Where a picture that could not be shown is said (the Activity log), before the first set_game. Any thread calls it
void set_note(void (*note)(const char* line));

// The launcher's swap chain (IDXGISwapChain1, CreateSwapChainForComposition), or nullptr to let go of it; on the window's thread
void set_launcher(IUnknown* swapchain);

// The game's, or nullptr to take it away. Any thread: done on the window's, waited for (dcomp::Show)
void set_game(IUnknown* swapchain);

// Whether the game's picture is up: its swap chain in the window and something presented on it (the launcher draws until then,
// as its page is what shows, and stops under it). On the window's thread
bool game_shown();

}  // namespace longshot_xbox::present
