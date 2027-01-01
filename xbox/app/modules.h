// The modules the app loads by hand (xbox/loader): the game module from the player's drive, the renderer and Mesa's Dozen
// (Vulkan on Direct3D 12) from the package. A UWP app may not LoadLibrary them, and they import desktop functions the
// app container lacks; one resolver answers every import of theirs:
//
//   LoadLibrary*, GetProcAddress, FreeLibrary, GetModuleHandle*, GetModuleFileName*: these modules' own, so the game's
//     LoadLibrary("longshot_vk.dll") and the renderer's LoadLibrary("vulkan-1.dll") load by hand too; vulkan-1.dll is
//     Dozen (vulkan_dzn.dll), its vk_icdGetInstanceProcAddr given out as vkGetInstanceProcAddr, no Vulkan loader between
//   a DLL the app answers itself (add_virtual: DirectComposition, xbox/app/dcomp_shim.cpp; Shell32 and Version are
//     handled here for Dozen's LocalState cache and optional file-version queries)
//   the desktop's window, sound and shell functions: the game module's stand-ins (host/uwp/win32_uwp.c,
//     longshot_uwp_win32), once it is loaded
//   the rest: the system's, or the package's (libc++.dll, dxil.dll); a desktop function that is in none of these
//     returns 0, and is named in the log when bound
//
// Portable: no WinRT, every system function past GetModuleHandleW / GetProcAddress looked up at run time, so the PC test
// (xbox/app/test) drives it with Dozen on a desktop GPU.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "../loader/pe_loader.h"

namespace longshot_xbox::modules {

// The renderer the game module was built for, and the package modules it needs loaded by hand:
//   vulkan_dozen: the Vulkan back end (longshot_vk.dll) over Mesa's Dozen (vulkan_dzn.dll as vulkan-1.dll)
//   d3d12:        the native Direct3D 12 back end (longshot_d3d12.dll), no Vulkan ICD
enum class Renderer { vulkan_dozen, d3d12 };

// The Renderer row's choices, portable so the PC test checks what the launcher saves, reads back and starts the game
// with: launcher.ini's renderer= value, the name the row shows, and the value of RX_D3D12 (the switch the game module and
// gpu/d3d12's back end read: 1 the native Direct3D 12 back end, 0 the Vulkan back end over Mesa's Dozen).
inline const char* renderer_settings_key(Renderer r) { return r == Renderer::d3d12 ? "d3d12" : "vulkan"; }
inline Renderer renderer_from_settings_key(const std::string& key) { return key == "d3d12" ? Renderer::d3d12 : Renderer::vulkan_dozen; }
inline const wchar_t* renderer_env_value(Renderer r) { return r == Renderer::d3d12 ? L"1" : L"0"; }
inline const char* renderer_display_name(Renderer r) { return r == Renderer::d3d12 ? "D3D12" : "Vulkan + Dozen"; }

// What a package carries: has_vulkan is longshot_vk.dll with vulkan_dzn.dll beside it, has_d3d12 is longshot_d3d12.dll.
inline bool renderer_in_package(Renderer r, bool has_vulkan, bool has_d3d12) {
    return r == Renderer::d3d12 ? has_d3d12 : has_vulkan;
}

// The renderer a package starts with, and what the Renderer row may move to. A package built for the Direct3D 12 back
// end alone (the release workflow's: the native back end needs no Vulkan ICD) starts on D3D12 even though the launcher's
// old default was Vulkan + Dozen, and the row does not offer a renderer whose DLLs are not there. A package with both
// keeps the player's saved choice; one with neither keeps the old default and says so when the game starts.
inline Renderer renderer_for_package(Renderer saved, bool has_vulkan, bool has_d3d12) {
    if (renderer_in_package(saved, has_vulkan, has_d3d12)) return saved;
    return has_d3d12 && !has_vulkan ? Renderer::d3d12 : Renderer::vulkan_dozen;
}
inline Renderer renderer_toggle(Renderer chosen, bool has_vulkan, bool has_d3d12) {
    const Renderer other = chosen == Renderer::d3d12 ? Renderer::vulkan_dozen : Renderer::d3d12;
    return renderer_in_package(other, has_vulkan, has_d3d12) ? other : chosen;
}

// The D3D12 back end's budgets are sized for a desktop card with RAM to spare; a console gives the app a shared pool
// (about 5 GB on a Series S). play() gives it the <5 GB profile (4.0.10 measurements on PC: Market ~4.8-5.0 GB,
// Hyrule Field ~5.2 GB steady, scene-transition peaks 5.5-6.4 GB including the PC's AMD driver allocations):
// sparse-pool splitting, instant reclamation of 100%-zero large non-opened pools, clamped 3D volume RTs, tight
// rings/views/budgets, and live atomic bounces (RX_D3D12_LIVE_BOUNCE=0 hangs on entering Hyrule Field).
// The game's render-target pool (HOS_RT_POOL_MB) is left to the host's scaling - 512 MB at 2560x1440 and more at 4K.
// Portable so the PC test covers what play() sets.
inline bool renderer_lean_memory(Renderer r) { return r == Renderer::d3d12; }
inline std::vector<std::pair<std::string, std::string>> renderer_memory_env(Renderer r) {
    if (r != Renderer::d3d12) return {};
    return {
        // (no HOS_WS_CAP_MB, and the renderer's trim off, which RX_D3D12_LEAN_MEMORY turns on: a small working set frees memory
        //  on a PC, whose pages go to its page file. The console has none and counts what is committed, so each trim would only
        //  have the game fault all its memory in again)
        {"RX_D3D12_WS_TRIM_MB", "0"},
        {"HOS_WS_FLOOR_MB", "0"},
        {"HOS_MEMORY_MB", "9809"},
        // (what the game may map for its resources, and what the whole app may have committed, before it is told that nothing is
        //  free and lets go of the areas it left: host/resource_budget.h. A budget of 128 told it so from its 256th MB on,
        //  however much was free, so it loaded again whatever it had just let go. 4,096 leaves some 900 MB to the limit below
        //  for the load that goes past it and for what the figure does not count)
        {"HOS_RESOURCE_BUDGET_MB", "1856"},
        {"HOS_RESOURCE_ROOM_MB", "4096"},
        // (HOS_RT_POOL_MB is left unset on purpose: the host scales the game's render-target pool with the
        //  output - 512 MB at 2560x1440, more at 4K; an explicit 305 MB crashes Castle Town's guard-house
        //  conversation/camera at 2560x1440, and an explicit 512 MB would be too small at 4K)
        // (three layers of 4-byte depth: 12 MB, and 9 more than at 512, whose shadows were blocks)
        {"HOS_SHADOW_RES", "1024"},
        {"HOS_DAV1D_THREADS", "2"},
        {"RX_D3D12_LEAN_MEMORY", "1"},
        {"RX_D3D12_KEEP_RETIRED", "0"},
        {"RX_D3D12_LAZY_POOLS", "3"},
        // (2: the textures of 64 KB or less share heaps of 4 MB, 4 KB aligned; each took 64 KB of its own with 0, and the
        //  optimised game's are mostly smaller. The larger ones stay as they were)
        {"RX_D3D12_TEX_HEAPS", "2"},
        {"RX_D3D12_MAX_RT_DIM", "1024"},
        // (the still world's two shadow maps, 12288 and 4096 a side: at 1024 a texel of theirs was four to twelve of the game's)
        {"RX_D3D12_MAX_MAP_DIM", "2048"},
        {"RX_D3D12_MAX_RT_DIM_ALL", "0"},
        {"RX_D3D12_MAX_VOL_DIM", "128"},
        {"RX_D3D12_MAX_VOL_DEPTH", "0"},
        {"RX_D3D12_SPLIT_SPARSE_POOLS", "1"},
        {"RX_D3D12_SPLIT_MIN_MB", "1"},
        {"RX_D3D12_SPLIT_MAX_MB", "0"},
        {"RX_D3D12_RECLAIM_ZERO", "1"},
        {"RX_D3D12_VIEWS", "131072"},
        {"RX_D3D12_FB_PAYLOAD_MB", "4"},
        {"RX_D3D12_MESH_BATCH", "0"},
        {"RX_D3D12_MIRRORS", "0"},
        {"RX_D3D12_MIRROR_PAGES", "0"},
        {"RX_D3D12_UPLOAD_MB", "32"},
        {"RX_D3D12_STORAGE_MB", "8"},
        {"RX_D3D12_BOUNCE_MB", "16"},
        {"RX_D3D12_VRAM_BUDGET_MB", "0"},
        {"RX_D3D12_HARD_LIMIT_MB", "5024"},
        {"RX_D3D12_TEXTURE_BUDGET_MB", "512"},
        {"RX_D3D12_MIRROR_MB", "0"},
        // (the driver's made pipelines on the disk: it lost the device with them in every early run, so Precompile tries it once and the
        //  renderer goes without from the first loss on. 4,063 compute programs and the mesh draws' are too many to hold in memory)
        {"RX_D3D12_PIPELINE_STORE", "2"},
        {"RX_D3D12_PIPELINE_STORE_MB", "1024"},
        {"RX_D3D12_TARGET_POOL_MB", "64"},
        {"RX_D3D12_BOUNCE_HOMES", "0"},
        {"RX_D3D12_BOUNCE_CAP_MB", "2"},
        // (a first visit's shaders: 46 s of Mesa's and 30 s of the driver's for the first area, two at a time with the thread that
        //  waits. Four, on 8 logical processors, with the game's own threads waiting for them; each holds its own shader's memory
        //  only while it makes it, and they run below the game's threads)
        {"RX_D3D12_WORKERS", "3"},
        // (a dispatch waits for its pipeline: left out meanwhile, it leaves the group counts it was to write as they were, and the
        //  GPU hung on what the memory held. A first visit takes some seconds longer, a later one has them made)
        {"RX_D3D12_COMPUTE_WAIT", "1"},
        // (the console's driver has no breadcrumbs of its own: the renderer's say which dispatch, and after a lost device which draw,
        //  the GPU stopped in; and the program it stopped in is left out from the next start on)
        {"RX_D3D12_CRUMBS", "1"},
        {"RX_D3D12_SKIP_HUNG", "1"},
        // (that list is each build's own, so every new build lost the device once more, on the first visit to Kokiri Forest. This culling
        //  program took the driver with it in all four logged runs that tried it, on a Series S and an X, at 225 KB of DXIL and at 131; a
        //  larger one, 7650519f, is made. The second was not made in any of the five logged runs that came to it either, on both: it
        //  was at it for over three minutes in one, with some 600 MB, until the memory ran out and textures and shaders went with
        //  it (issue 32). A PC's driver was not done with it after 15 minutes (gpu/vk/compute_gate.h). So nothing seen is lost)
        {"RX_D3D12_LEAVE_OUT", "78ccf14779ec3efb,abccf81b45c5eb50"},
        // (a pipeline the driver does not finish in 20 s takes its draws, not the picture; a GPU that does nothing for 20 s is
        //  given up, so that what it stopped in is known and left out from the next start on)
        {"RX_D3D12_PIPE_WAIT_S", "20"},
        {"RX_D3D12_STALL_S", "20"},
        // (and what a frame asks for after the one it waits for is made beside it: each in its turn, Kokiri Forest's first frame waited
        //  84 s for the driver, with two of the three workers idle, issue 36)
        {"RX_D3D12_PIPES_AHEAD", "1"},
        // (compute programs read memory through the page table alone, without the search of every buffer written out before each
        //  read: with it the driver never finished four of the culling's pipelines, and each kept a worker for good. A worker that
        //  makes one thing for 15 s is replaced. The mesh draws' stages, compute here, too: four were left out as too large with it)
        {"RX_D3D12_COMPUTE_TABLE_ALONE", "1"},
        // (and their writes search the buffers in a loop: written out at each write the search left two of the culling programs over
        //  200 KB of DXIL, and the driver stopped in the one of 220, issue 30)
        {"RX_D3D12_SSBO_LOOP", "1"},
        {"RX_D3D12_STUCK_S", "15"},
        // (the few that take the driver long all the same, 16 to 23 s each at every start: made ahead while the menus play)
        {"RX_D3D12_WARM_COMPUTE", "1"},
        // (the draws' pipelines made before play as well, where the driver takes the store for them: 2,184 were made in one session, 26
        //  minutes of its work, with what they draw missing until then, issue 41. The minutes a Precompile gives those play has not asked for)
        {"RX_D3D12_DRAWS_AHEAD", "30"},
        // (half of the 3,527 pipelines a Series X made in one session differed from another in the depth bias alone, issue 42: one within 3 %
        //  of another shares its pipeline)
        {"RX_D3D12_BIAS_BITS", "5"},
        // (a draw that reads the scene as it writes it, four a picture at rest, reads a copy: Direct3D leaves what it reads undefined, and a
        //  player saw very bright spots, issue 41)
        {"RX_D3D12_FEEDBACK_COPY", "32"},
        // (some 550 MB of the game's memory are there twice, as the driver refuses the CPU's memory by its address, issue 44. Whether it takes a
        //  file mapping is tried once, in Precompile, and only the log says so)
        {"RX_D3D12_SHARE_TRIAL", "1"},
        // (and one that is large all the same never gets to the driver, which stopped in one of 300 KB and took the picture with it.
        //  On 4.0.46 one of 211 KB was made in 16 s, and the driver stopped in one of 220. With their writes' search in a loop the
        //  culling's should be under 100, so that none should be left out)
        {"RX_D3D12_COMPUTE_MOST_KB", "216"},
    };
}

struct Config {
    std::wstring folder;                              // the package's folder: longshot_vk.dll, longshot_d3d12.dll, vulkan_dzn.dll, longshot_tls.dll
    std::wstring local_state;                         // Mesa's cache path for SHGetFolderPathA(CSIDL_LOCAL_APPDATA)
    std::function<void(const std::string&)> log;      // (may be empty)
    Renderer renderer = Renderer::vulkan_dozen;       // which renderer the module set uses
};
void configure(const Config& c);
// The Renderer row as it is now: it can change after a Play that did not start
void set_renderer(Renderer r);

// A DLL the app answers itself: GetProcAddress on it, and imports from it, ask lookup
using Lookup = void* (*)(const char* name);
void add_virtual(const char* dll, Lookup lookup);

// The game module's stand-ins for the desktop's functions (its longshot_uwp_win32 export)
void set_win32(Lookup lookup);

// What turns all four motors of the controller in a slot (left grip, right grip, left trigger, right trigger; 0 to 65535): the
// game finds it as LongshotSetMotors in xinput1_4.dll. None set: not there, and the game uses XInputSetState
using Motors = void (*)(uint32_t user, uint16_t left, uint16_t right, uint16_t left_trigger, uint16_t right_trigger);
void set_motors(Motors motors);

// A setting for the game and its renderer, which read the environment (value nullptr: taken out). Before load(): both read some
// of them once
void set_env(const wchar_t* name, const wchar_t* value);

// Loads a module by hand with this resolver; NULL and the reason in err
pel_module* load(const std::wstring& path, char* err, size_t errlen);

// What a module's LoadLibraryA and GetProcAddress do; the app's own calls into these modules go through them too
void* load_library(const char* name);
/// One of these modules that is loaded, for proc_address; null: it is not. Windows' own GetModuleHandle knows none of them
void* loaded(const char* name);
void* proc_address(void* module, const char* name);

// Lock-free, allocation-free lookup of a faulting address's module name and offset (for the launcher's crash VEH)
bool module_at(const void* addr, char* name_out, size_t name_len, size_t* offset_out);
// Runtime-resolved AddVectoredExceptionHandler (WindowsApp.lib does not export it for /APPCONTAINER links)
void* add_veh(unsigned long first, void* handler);

// What a name given to LoadLibrary opens here, for the log and the test: "pel <path>", "virtual", "system", "package"
std::string where(const char* name);

}  // namespace longshot_xbox::modules

