<p align="center">
  <img src="../assets/branding/longshot-standalone.png" alt="YeetShot" width="220">
</p>

# Longshot on Xbox Series X|S (Developer Mode)

This page is for people who work on the Xbox side: how it is put together, what was measured, and what is open. To install and play,
read the [main README](../README.md) or the [install guide](../docs/user/xbox-install.md).

Players have built the game on a Series S and a Series X, and played Kokiri Forest and the Great Deku Tree on both; on a Series S some
reached Hyrule Field. [Where it stands](../README.md#where-it-stands) has the state of each area. Nobody has reported the game played
through. What is here:

- **The app** (`xbox/app`), YeetShot on the console: it finds the game files on a USB drive, has a **Series S** and a **Series X** mode,
  builds the game on the console, and starts it with its sound, keyboard, clipboard and links. The releases carry the Direct3D 12
  renderer. A package with Vulkan over Mesa's Dozen can still be built, and has never been shown to draw on a console.
- The **Xbox host layer** (`host/uwp`) and the **Xbox build** of the game (`LONGSHOT_XBOX=1`): the game as a module
  that names no desktop DLL.
- The **loader** (`xbox/loader`) the app runs the module with, and the **probe** (`xbox/probe`) that measures what the
  console gives a UWP game.

## The rule that shapes everything

The Xbox package never contains the game or anything made from it (CONTRIBUTING.md, "The rule with no exceptions").
An emulator's package ships without games; Longshot's game executable *is* made from the game, so it cannot ship at all.
The plan is the emulators' arrangement taken one step further:

- **The package** (`.msix`, downloadable, GPL) holds Longshot's host, its renderer (the Vulkan back end over Mesa's
  Dozen, or the native Direct3D 12 back end with Mesa's `spirv_to_dxil.dll` and Windows' `dxil.dll` signer beside it)
  and, always (unless `-NoTools`), the on-console build tools: no game.
- **The game module** is built from the player's own copy of the game, on the console itself (below) or on their PC
  with the Longshot Builder, and kept on their USB drive. The app loads it from there with its own loader.

## The app and its two modes

`Longshot.msix` (`xbox/app`, built by `xbox\app\build.ps1` and by CI, released on `xbox-v*` tags) opens on one screen, run
with the controller (D-pad, A):

| Row | What it does |
| --- | --- |
| Console | The model, from `GetGamingDeviceModelInformation`, and the memory the console gives the app |
| Mode | **Auto** (the console's own), **Series S** or **Series X**; written at each start of the game to `settings\launcher.ini` in the app's LocalState, which the game reads over its own `settings\settings.toml` when it changed. So what you change in the game's menu is kept until you change the mode; **Reset defaults** makes the game take the mode's settings again |
| Renderer | **Vulkan + Dozen** or **D3D12**; a package carrying only one renderer starts on it, and the row stays on what the package has |
| ROMFS folder | Cycle through detected `romfs\` folders on removable storage, including `Longshot\game\romfs`; press A to rescan |
| ExeFS folder | Independently cycle through detected `exefs\` folders containing `main`, including `Longshot\game\ExeFS` |
| Build storage | **External (USB)** = the ROMFS drive's `Longshot\game` / `Longshot\work` / `Longshot\cache`; **Internal** = the app's local storage (`LocalState\Longshot\...`) on the console's internal drive. Build writes the game folder, work folder and the builder's cache to the chosen storage |
| Game language | **As set in the game** (nothing is written), or one of the game's 16 languages: `game_language=` in `launcher.ini`, from the next Play on |
| Overlay | **As set in the game**, **Off**, **FPS**, or **FPS, CPU, GPU, RAM, VRAM**: `fps_counter=` and `fps_counter_load=` in `launcher.ini` (the mod `system/fps-counter`) |
| Recommended (GRAPHICS) | Press A: every row that costs speed or memory goes to what runs best (the table below, AMD FSR 1, no frame generation), and the game takes the mode's settings again. A new install starts with them. Folders, mode, language, overlay, Rumble and Skip title stay |
| Upscaler (GRAPHICS) | **As set in the game**, **AMD FSR 1** (`dlss=0`: the game's own row, which FSR 1 draws) or **AMD FSR 3.1** (`dlss=3`), which also uses the frames before: calmer edges and finer detail for about 40 MB and more GPU time. D3D12 only |
| Frame generation (GRAPHICS) | **As set in the game**, **Off** (`frame_generation=0`) or **On** (`frame_generation=2`): AMD FSR 3.1 makes a frame between each two of the game's. Motion looks smoother; the game runs no faster and answers buttons a little later. About 65 MB more, and AMD FSR 3.1 is the upscaler with it. D3D12 only |
| Optimise ROMFS | Makes a smaller copy of the selected ROMFS (`Longshot\game\romfs-optimised`) for the console's 5 GB, then selects it. A copy that was not finished is not offered, and the next run removes it. A copy made before 4.3.1 can hold wrong textures: make it again from the original folder, then Build |
| Build | Compiles from the selected folders on-console into the chosen Build storage, then makes the shaders and pipelines; estimates the build when its tools are unavailable |
| Update | Shows how to install a newer launcher. With the newest, it builds what changed in the game, then makes the shaders and pipelines that are missing |
| Precompile (no row of its own: **Build** and **Update** end with it) | Makes the game's shaders and pipelines before you play, with a bar and the time left ([how](../docs/d3d12.md#39-the-preparation)). The shaders stay in the app's `LocalState\cache` (up to about 3 GB) until an update changes them. The first time it tests whether your console can keep pipelines too (up to 1 GB more). If it can, it makes all it knows of once, and the ones made while you play are kept too. Press Update again after you have played: it then also makes those of things like the ones you saw, for up to 30 minutes at a time. If not, it makes as many as fit in memory, those of the things you have seen in earlier sessions among them, and they last only until YeetShot closes, so press Play right after: the page says which. A twice stops it. D3D12 only |
| Warm up | There only while the console has no pipelines saved: makes them, with no look for updates. On a console that cannot keep them, press it each time before Play |
| Recompile pipelines (Advanced tab) | Throws the saved pipelines away and makes all of them again. The shaders, and the notes of what you saw, stay. A twice |
| Launcher language (Advanced tab) | The launcher's own language (`launcher_language=` in `launcher.ini`); **As the console** follows the console's. Its words are in `xbox/app/launcher_words_table.h`; what has no line there is shown in English |
| What's new (a tab) | What each version brought: `xbox/app/whats_new.h`, a line for each release beside `xbox/RELEASE.md` |
| Share pipelines (Advanced tab) | Writes the pipelines your game asked for into `Longshot\pipelines_to_share.txt`, to attach to a comment of [issue 60](https://github.com/Yeetbot159/Yeetshot/issues/60): the next nightly's Precompile makes them for everybody |
| Play | Loads `longshot_game.dll` from the chosen Build storage and starts the game with the selected ROMFS. Pressed before the pipelines are made, on a console that keeps no pipelines, it asks once whether to go on without it; so it does when another version of the app built the game |

The bar at the bottom of the screen shows how far the long waits are: the optimiser's steps, with the files or GB done, the
build's files, and after Play the time until the game's first picture.

The modes use the consoles' published hardware specifications as starting points, not as promises about what a UWP
app can use. Series S has an 8-core Zen 2 CPU, a 20-CU RDNA 2 GPU rated at 4 TFLOPS, and 10 GB GDDR6 (8 GB at
224 GB/s and 2 GB at 56 GB/s). Series X has an 8-core Zen 2 CPU, a 52-CU RDNA 2 GPU rated at 12 TFLOPS, and 16 GB
GDDR6 (10 GB at 560 GB/s and 6 GB at 336 GB/s). These are whole-console figures; the OS and app model affect what
Longshot can allocate. ([Series S specs](https://news.xbox.com/en-us/2020/09/09/xbox-series-s/), [Series X specs](https://news.xbox.com/en-us/2020/03/16/xbox-series-x-tech/))

Microsoft documents `expandedResources` as granting access to Game Mode CPU resources and at least a 4 GB memory
partition on Xbox. That is not a build-process working-set guarantee: `AppMemoryUsageLimit` can begin lower and grow,
and graphics allocations count against the same practical budget. We measure the limit at runtime and must profile the
compiler and linker on each console before setting job counts or claiming the build fits. ([Xbox UWP resources](https://learn.microsoft.com/en-us/previous-versions/windows/uwp/xbox-apps/system-resource-allocation), [expandedResources](https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/app-capability-declarations), [expected app limit](https://learn.microsoft.com/en-us/uwp/api/windows.system.memorymanager.expectedappmemoryusagelimit))

The package carries CPython, llvm-mingw, the sources and `longshot-builder.exe`, and the **Build** row runs them on the console. Two reports
give its time: 37 minutes on a Series S and 48 on a Series X. ROMFS and ExeFS are chosen independently; the build's work and the
module go to the chosen storage, under `Longshot\work` and `Longshot\game`. The probe measured a 5,120 MB app memory limit and a 4,864 MB
commit ceiling on a Series S.

The Series S mode gives the Vulkan renderer's shader and load workers one thread each, the Series X mode two. The Direct3D 12 renderer's
budgets are the same in both: `renderer_memory_env` in `xbox/app/modules.h`, then the rows of the Graphics and Advanced tabs.

The package declares `removableStorage` for the player's USB drive, and `internetClient` for the Update row, which asks GitHub for
the newest release (`xbox/app/update.h`). The app does not install a package itself: Device Portal registers YeetShot for the
console's default account while the app runs as another, and
[an install from inside an app](https://github.com/JulianDr14/jadyx/pull/14) was seen to leave one that no longer opens. It does not declare `broadFileSystemAccess`, which
Microsoft documents as unsupported on Xbox. ([Xbox UWP limitations](https://learn.microsoft.com/en-us/uwp/extension-sdks/uwp-limitations-on-xbox))

| | Series S | Series X |
| --- | --- | --- |
| Quality preset | Minimum (`quality_preset=1`) | Low (`quality_preset=2`) |
| Render resolution | 50 % (`resolution=4`): 640x360 of 1280x720, drawn up by AMD FSR 1 | 75 % (`resolution=2`) |
| Sharpness | 30 (`sharpness=30`, AMD RCAS) | the row's own |
| Frame rate | 60 (`frame_rate_cap=0`) | 60 |
| Anisotropic filtering | the game's own (`anisotropic_filtering=0`) | the game's own |
| Vulkan: texture budget | 768 MB (`RX_VK_VRAM_MB`) | 1.5 GB |
| Vulkan: imported-pool mirror cap | 256 MB (`RX_VK_MIRROR_MB`) | 512 MB |
| Vulkan: VMA allocation cap | up to 2 GB | up to 4 GB |
| Files compiled at once by the builder | 1 | 2 |

The output is the launcher's **Output res** row in both, 1280x720 unless changed. **Auto** takes the Series S mode wherever the console gives the app
5.5 GB or less, so on a Series X in Developer Mode too (`active_profile` in `launcher.cpp`).

At launch, the Vulkan renderer's cap is at most half of `ExpectedAppMemoryUsageLimit`, further limited to 2 GB on Series S or 4 GB on Series X. If the expected limit is unavailable, the launcher uses a conservative 2 GB cap. VMA's per-heap limits enforce it even when `VK_EXT_memory_budget` is unavailable. This is not a total app-memory boundary: game/host allocations and non-VMA imports are not included; imported mirrors have their separate cap. Microsoft documents that the current `AppMemoryUsageLimit` can grow and that `ExpectedAppMemoryUsageLimit` reports the expected upper cap. The Series S probe measured 5,120 MB; the Series X profile's 8,192 MB still needs an on-console probe.

`xbox\app\test\run.ps1` checks the portable parts on a PC: the modes, the settings files, the drive search, the build's time left,
the update row, the save backups and the logs.

## The game on the console: the app, the module and the platform table

A UWP app may not call the desktop's window, sound and shell functions. Of the 304 Windows functions a built
Longshot imports, 227 are in the app container's import library and 77 are not (`python -I xbox\tools\uwp_gap.py`):
59 window, cursor, clipboard and raw-input calls of user32, winmm's `waveOut` sound, `ShellExecute`, `MessageBox`,
a crash dump, two processor-group calls. Nearly all are in `host/display.c` and `host/nn_audio.c`.

- **`host/uwp/uwp_platform.h`**: the table the app gives the module. The window's size and events, the keyboard,
  the clipboard, links, messages, sound (one 16-bit PCM stream), the folders, the console's model and memory limit.
- **`host/uwp/display_uwp.c`**: the window, in place of `host/display.c` (as `host/posix/display_sdl.c` is on Linux).
  It starts the renderer with the window bridge (`MkwVkWindow`, now for UWP builds too: `MKWVK_API_VERSION` 24) and
  passes on size, focus, typed text and the app's closing. No mouse: the controller plays.
- **`host/uwp/win32_uwp.c`**: the 77 functions, defined in the module so its link names no desktop DLL. `waveOut`
  plays through the app's XAudio2, keeping `waveOut`'s rules (`WHDR_DONE` polled, as `nn_audio.c` uses it); message
  boxes are drawn over the game by the app; links open in the console's browser; the desktop's windows don't exist.
- **`host/uwp/uwp_entry.c`**: the module's exports, `longshot_uwp_set_platform` and `longshot_uwp_main` (the game's
  `main`, compiled under another name).
- **`xbox/app/platform.cpp`**: the app's side: CoreWindow events into the table, XAudio2, the WinRT clipboard and
  launcher.

`host\uwp\test\run.ps1` checks `win32_uwp.c` against a stand-in app (34 checks) and links it against the UWP import
library alone, so a desktop function that isn't replaced fails the link.

### Building the module

`LONGSHOT_XBOX=1` makes `nx2/build.py` build `longshot_game.dll` for the app instead of `longshot.exe`, with llvm-mingw:
for the CPU of the console it is made on, and for x86-64-v3 on a PC, which the consoles' Zen 2 runs too (`RX_MARCH`
chooses another), emulated thread-locals, `LONGSHOT_UWP`, `host/uwp` in place of
`host/display.c`, and a link against `libwindowsapp.a` alone (plus the C and C++ runtimes, whose DLLs the app
carries). No renderer is built: the app package has it. The launcher passes the selected ROMFS and ExeFS paths to
`make_game.py`; output is installed at `<ROMFS drive>\Longshot\game` and intermediate files stay in
`<ROMFS drive>\Longshot\work`. The Xbox builder uses `<work>\temp` for temporary files and gives its temporary
directories inherited permissions, rather than Python's Windows 3.13+ mode-0700 ACL, which can exclude the app
container. Those files can contain game-derived data and inherit the work drive's access permissions; use a trusted
drive. The reported console access-denied error requires a fresh on-console build to verify this change.

    set LONGSHOT_XBOX=1
    set LONGSHOT_MINGW=<llvm-mingw folder>
    python -I nx2\make_game.py --romfs <dump>\romfs --exefs <dump>\exefs --out <folder> --work <drive>\Longshot\work --no-prepare-shaders

## Graphics: Direct3D 12

What the package draws with (`gpu/d3d12`). On a Series S 4.0.39 played its music and showed no picture (issue 15). None of the
launcher's settings reached the game or the renderer there: they read `ucrtbase.dll`'s copy of the environment, which `play()`
did not change, so the game ran with a desktop's sizes and budgets in the console's 5 GB. `modules::set_env` puts them in both.
Whether that was all that kept the picture away, only a console can tell. The probe's reports are old, and more may work than they say:
the renderer asks the console for each of these as it starts, uses what it is given, and falls back only where it is refused. The
game's log says which: `longshot_log.txt` beside `launcher.log`, which gets the lines about a missing picture too (`host/uwp/uwp_log.h`).

| Where the console gives only | The renderer |
|---|---|
| Feature level 11.0, shader model 6.4 | Takes both. Guest pointers go through a table of raw views (`d3d_pointer_table.h`) where shader model 6.6 would index the heap |
| No GPU upload heap | Custom heaps in the one system memory, which the CPU and the GPU both write |
| `OpenExistingHeapFromAddress1` returns `0x80070057` | The game's pools get copies for the GPU, kept in step both ways (`d3d_copy_pools.h`). A page the game never touched, or freed, has no memory on its side. Tried once at the start; `RX_D3D12_COPY_POOLS=1` always, `0` never. Whether a file mapping opens instead, Precompile tries once and logs (`d3d_share_trial.cpp`) |
| Signed shaders | The real hash, not the BYPASS value (`d3d_dxil_hash.h`) |

`tests/test_d3d12_warp.py` runs that path on Windows' software device in the release workflow. `tests/test_xbox_renderer_start.py`
starts the built DLL there as the app does, by its loader, with Play's settings and its swapchain hand-over, and reads back each
picture presented. The same limits on a PC: `RX_D3D12_FAKE_SHADER_MODEL=4`, `RX_D3D12_NO_GPU_UPLOAD=1` and `RX_D3D12_COPY_POOLS=1`. The tests with
no GPU or game: `tests/test_d3d12_xbox.py`, `test_d3d12_pointer_table.py`, `test_d3d12_copy_pools.py`, `test_d3d12_dxil_hash.py`.

The release workflow (`.github/workflows/release.yml`) builds the renderer, the builder, the packager and the game's Rust side
by side, then packs. Run by hand it makes the nightly; with its box `stable` ticked,
the release of the version that `xbox/RELEASE.md` names, tag included. On another branch the package is only the run's artifact, `Longshot-xbox-test`.

## Graphics, the older way: Vulkan on Direct3D 12

The renderer (`gpu/vk`) calls 165 Vulkan functions, 72 of them commands, and leans on buffer device addresses
(`PhysicalStorageBuffer` in its shaders), push descriptors, dynamic rendering, extended dynamic state 3, mesh
shaders, conditional rendering and timeline semaphores. A UWP app on the console has Direct3D 12 and no Vulkan.

Two ways to give it Vulkan there:

- **Mesa's Dozen** (`src/microsoft/vulkan`, MIT): a Vulkan driver on Direct3D 12, with Mesa's own SPIR-V to DXIL
  compiler (no DXC needed at run time). It already does most of the 165 functions. The Series S's shader model 6.4
  is below Dozen's shader model 6.6 requirement for buffer device addresses; its D3D12 mesh shader tier is 0. The
  renderer already has static-pipeline fallbacks for the extended dynamic state 3 features it uses. The package
  carries Mesa's desktop Windows binaries and the app supplies UWP shims for its cache path, version checks and
  composition presentation; that loader path still needs a Series S run.
- **A layer of our own** (`gpu/vkd3d12`): the 165 functions written for this renderer alone. Smaller, but all of it
  new.

The CI workflow now builds `longshot_vk.dll` as a standalone UWP renderer and packages it with the Mesa Dozen runtime.
The Series S probe reports feature level 11.0, shader model 6.4, wave operations, and 64-bit shader operations, but its
UWP D3D12 device reports mesh shader tier 0. Microsoft's public GDK sample documents a native mesh-shader pipeline on
Series X|S devkits; this probe therefore describes the current UWP/Dozen API path, not the console silicon or GDK path
([Microsoft's Simple Mesh Shader sample](https://learn.microsoft.com/en-us/samples/microsoft/xbox-gdk-samples/simplemeshshader/)).
Dozen exposes Vulkan buffer device addresses only when the D3D12 shader model is at least 6.6
([upstream Dozen capability checks](https://chromium.googlesource.com/external/gitlab.freedesktop.org/mesa/mesa/+/dbbd251b6f00db68c1e9f0b7e8504b3b4278eaac/src/microsoft/vulkan/dzn_device.c));
this console reports 6.4, so Dozen will not expose the address feature these guest shaders require. When BDA is missing,
the renderer now enters a limited bound-buffer compatibility mode instead of stopping at startup. Global memory loads
can also search a fixed table of up to eight imported pools already used by the current recording; the table uses
statically indexed storage-buffer descriptors and caps each pool range to 64 MiB (1 MiB for opt-in global stores).
Pointers outside those ranges remain untranslated and overflow is logged. A descriptor-backed mesh-to-compute fallback
is also implemented for adapters with host-memory import, shader int64, and sufficient descriptor limits, but it has
not been validated on Xbox. These experimental paths do not establish complete rendering. The Series S probe package
0.2.2 successfully created a shader-model 6.4 pipeline with a bounded,
non-uniform SRV descriptor array, a promising prerequisite for a UWP-safe address-table path. It does not establish
that Dozen's Vulkan storage-buffer array binding, guest-memory import, or mesh fallback works.

The previous probe's D3D12 compute-pipeline failure requested shader model 6.6 on an adapter limited to 6.4; the
probe source now uses 6.4 for that check. The earlier `ID3D12Device3::OpenExistingHeapFromAddress` test returned
`E_INVALIDARG`. The current probe separately records the one-byte result and still attempts
`ID3D12Device13::OpenExistingHeapFromAddress1` with the full aligned 16 MB allocation, on ordinary and reserved-window
memory, before checking GPU reads and writes. A Series S report from probe 0.2.9.0 returned `0x80070057` for both
sizes and both memory locations; no imported-memory GPU read/write was reached. This leaves the current
host-import-dependent guest pool and mesh fallbacks unverified, not proof that all possible memory-import techniques fail. The
renderer logs Vulkan's bounded storage-buffer array features and descriptor limits when BDA is missing. No Series S
pipeline or frame has been verified.

For each imported pool, the renderer checks the pointer's Vulkan memory types against the buffer's requirements and
selects only host-visible, coherent memory. It reports the failing import step rather than reusing a type chosen for a
different pointer. This avoids invalid imports but does not replace host import with a copy-backed memory path.

The same probe reports `0x88960001` when creating a stereo source voice, but its test destroyed the mastering voice
first. The corrected probe keeps the mastering voice alive; this result does not establish that the launcher audio path
fails or succeeds, and playback needs a new console test.

How far Dozen is from a UWP app, by its imports (`uwp_gap.py --pe` on mesa-dist-win 26.2.6's `vulkan_dzn.dll`,
`spirv_to_dxil.dll` and `dxil.dll`): 151 of its 162 Windows functions are in the app container's library. The 11
that are not are its desktop presentation (GDI's `CreateDIBSection`, `StretchBlt` and five more, `GetDC`,
`GetClientRect`), `SHGetFolderPathA` for its cache folder and `GetFileVersionInfoSizeW`. The presentation is the part
to replace anyway (a swap chain on the CoreWindow, `CreateSwapChainForCoreWindow`); the other two are a folder and a
version check.

## Building the game on the console

The goal: a player plugs in a USB drive holding their own dump, starts **Longshot** in Dev Home, picks the dump, and the
app builds the game there and then plays it. Nothing leaves the console.

What the Longshot Builder does on a PC, and what each step needs on the console:

| Step on a PC | Size on a PC | On the console |
| --- | --- | --- |
| Read the dump, unpack the code and the `romfs` (`nx2/nup.py`, `nso.py`): Python with lz4 and zstandard | minutes | CPython embedded in the app, lz4 and zstandard built as part of it |
| Lift the ARM64 code to C (`nx2/lift.py`, `a64-kit/lift`): Python with capstone and numpy | ~1.4 GB of C | The same, capstone and numpy built for the app |
| Compile 473 objects with clang, -O1 | 25-43 min on 16-24 threads, ~10 GB at peak, ~60 GB of disk | clang as a library in the app (no program may be started: the probe says whether that holds), one or two files at a time (0.8-1.7 GB each) to fit the ~5 GB a Game gets; the work folder on the USB drive. Hours, not minutes: the probe's CPU benchmark gives the estimate |
| Link `longshot_game.dll` with lld | ~1-2 GB | lld as a library, the same flags plus `-femulated-tls` |
| Windows loads the DLL | | `xbox/loader`: the app maps the DLL into its own memory and makes it executable (`codeGeneration`). Its code is read as it runs, and its 144 MB of page marks (`xbox/app/page_marks.h`) get memory as they are used, as Windows does for a DLL of its own |

Constraints already settled:

- **Thread-locals.** A module the app loads by hand gets no slot in Windows' per-thread TLS array, so the game module
  is compiled with `-femulated-tls` and links the toolchain's C++ runtime as DLLs (libc++abi keeps real thread-locals);
  those DLLs are toolchain files and ship in the package, where Windows loads them. The loader refuses a module with
  thread-local data and says so.
- **Exceptions.** The loader registers the module's exception table (`RtlAddFunctionTable`), without which an
  exception or a `longjmp` through game code ends the app.
- **The rule.** The build reads the player's files from their drive and writes only to it and to the app's own folder.
  Nothing of the game is in the package, in CI, or uploaded.

### The loader (`xbox/loader`)

`pe_loader.c` loads a 64-bit DLL from a file or from memory: headers and sections, base relocations, imports (the
host's functions through a resolver the host passes, then loaded DLLs, the package's and the system's), section
protections, the exception table, TLS callbacks and `DllMain`, exports with forwarders, and unloading. It looks every
system function up at run time, so the same file builds into a desktop program and the UWP host.

Its test builds a module with llvm-mingw the way the game module will be built and drives it from a program built with
MSVC, as the UWP host is: loaded away from its image base, two copies at once, from a file and from memory, an import
resolved to the host, a static constructor, a C++ exception thrown and caught in the module, emulated thread-locals on
two threads, and a module with thread-local data refused:

    powershell -ExecutionPolicy Bypass -File xbox\loader\test\run.ps1 [-Mingw <llvm-mingw folder>]

## For the console owner: run the probe

You need an Xbox Series X|S in Developer Mode with Device Portal on (Dev Home, Remote Access), and a PC or phone on
the same network.

1. Download `LongshotXboxProbe.msix` (from this repository's releases, or built as below).
2. Open Device Portal in a browser (the address Dev Home shows, `https://<console ip>:11443`), **Add**, choose the
   `.msix`, and install. There are no dependency packages: the app carries its own runtime.
3. In Dev Home, select **Longshot Xbox Probe**, press the View (two squares) button, **View details**, and set
   **App type** to **Game**. As an App it gets about 1 GB of memory; as a Game about 5 GB, which is what the port needs
   measured.
4. Plug in a USB drive with at least 1 GB free (the probe times it with a 512 MB file in `E:\LongshotProbe`, then
   deletes it), and start the probe. It writes its findings on the screen as it goes (D-pad or left stick scrolls, A follows the end again).
   It takes about a minute; the last section fills memory on purpose until the console refuses, and may end the app.
   That is expected; everything before it is saved.
5. In Device Portal, **File explorer**, `LocalAppData` > `LongshotXbox.Probe_...` > `LocalState`, download
   `probe.txt` (and `probe.json`) and send them back. They hold no personal data: the console's
   system version, CPU and GPU details, memory figures and which Windows functions exist.

## What the probe measures

| Section | Question for the port |
| --- | --- |
| system | CPU (AVX2), cores and affinity the app gets, system version |
| imports | Which of the 304 Windows functions a built Longshot imports exist in the app container: what the UWP layer must replace |
| storage | LocalState, the USB drive (`E:\`) by Win32 and by WinRT, free space |
| audio, input | XAudio2 output, Windows.Gaming.Input pads |
| threads | 64 MB thread stacks, affinity, priority, fibers, high-resolution timers |
| memory | The 512 GB reservation at the fixed address the game's code is built for, commit-on-touch by an exception handler, write traps, write watch, the app's memory limit |
| code from outside the package | Whether memory can be made executable (`codeGeneration`), 640 MB of it, whether a DLL loads from LocalState, `RtlAddFunctionTable`, file mapping from apps |
| building on the console | A CPU benchmark set against a PC's (`bench_pc.exe`, built beside the probe), whether the app may start a program, the USB drive's write and read speed |
| Direct3D 12 | Feature level, shader model, mesh shaders, wave ops, 64-bit atomics, enhanced barriers, bindless; importing CPU memory into the GPU with no copy (`OpenExistingHeapFromAddress`), a compute shader writing it; shaders compiled on the console by the packaged DXC; how much GPU memory can be allocated |
| CPU commit limit | How much memory the app can commit and touch before the console refuses |

## What the logs say

Both are in the drive's `Longshot` folder; a report needs both, and `longshot_log_previous.txt` once Play was pressed again.

| Line | Says |
| --- | --- |
| `launcher.log`: `Play: this game was built by ...` | the app that built the game that starts, its file's date, the ROMFS, the free space |
| `launcher.log`: `Build: ...` | the folders and free space before, the exit code and minutes after |
| `status: 21:14:03, 12:00 in: ...` (both, once a minute) | frames shown and asked for, memory in use and at most, the controller's presses read and those given to the game |
| `status: ... THE PICTURE STANDS STILL` (both) | 45 s with no new picture: whether the game or the renderer stopped; `longshot_log.txt` then has a line for each game thread |
| `longshot_log.txt`: `mem: the game is told of ... MB free` | when the game starts or stops letting go of the areas it left, and why |
| `launcher.log`: `The game crashed (...)` | at the next start: a crash, or the console ended it, and where its report is |
| `crash_reports\crash_<date>_<time>.txt` | why, as far as the logs show, the last status, the memory in use through the last minute with how long the window had not answered, the longest time nothing ran, and the last lines of both logs (`xbox/app/crash_report.h`) |
| `launcher.log`: `The app's own storage has ... MB less than as the game started` | the console closed the game itself. It saves a copy of the game's memory first, then pauses the app and ends it, which looked like the player's own closing until 4.1.2 (issue 40) |
| `launcher.log`: `The menu's graphics are closed while the game runs` | the app's memory before and after (`xbox/app/page_cover.h`) |

Presses read but none given: something in the game's side holds them back (the 4.0.39 bug of issue 15). None read: the console's side.
The status is `host/uwp/uwp_status.h`, the last run `xbox/app/last_run.h`.

## What the Switch 1 port shows

[Oot-GonDog](https://github.com/sthifen/Oot-GonDog) (MIT, but its `gondog/app` GPL-3.0; on Ounce2NX) runs the same build of the game
(`e0f3ccfa`) in about 3.2 GB, so its engine addresses are ours as `main+`. The Switch 1 is ARM and runs the
game's own code, where we translate it to x86: its runtime and its patches (ARM words written over the game's) are of no use as they are, what it
found out about the game is, and a change of ours goes in at the translation, as a site ([hook sites](../docs/dev/reference/hooks.md)). Read on 2026-12-28 for what helps in 5 GB:

| Theirs | Here |
| --- | --- |
| The game drops the areas it left only while it is told of less than 128 MB free (`memory_game_budget_mib`) | **Taken.** Ours was 128, which told the game that nothing is free from its 256th MB on: it let go of everything at once and loaded it again. Now 1856, theirs, and nothing free once the app has committed 4,096 MB (`host/resource_budget.h`) |
| Shadow maps 12288 and 4096 made 3072 and 2048 | Done: 2048 (`RX_D3D12_MAX_MAP_DIM`), others 1024 (`RX_D3D12_MAX_RT_DIM`), `HOS_SHADOW_RES` |
| The 512x512x64 volume made 256x256 | Done, smaller: `RX_D3D12_MAX_VOL_DIM`, 128x128 |
| Texture levels never drawn taken out, models' detail levels dropped, HeapDef sizes | Done: Optimise ROMFS |
| The game's size table lowered to the smaller files: it sets memory aside by that table, not by the file (their least free memory while loading: 0, then 476 MB) | **Taken:** `scripts/romfs-optimise/size_table.py`, the last step of Optimise ROMFS |
| Unused textures dropped while less than 120 MB of the texture heap is free | **Open.** Ours is 112 MB: if that limit does not follow the heap's size, no unused texture is ever kept. The log's `unused textures kept, let go under ... MB free` line tells |
| A yield costs a 20 us sleep, left out at eleven places | Not needed: ours gives up the virtual core and does not sleep |
| Two 4096x4096 R32F textures (128 MB) made 2048: the side is loaded at `main+0x9acd5c` | **Open.** We hold colour targets whole. Look for `4096x4096` in the log's `render targets: ... the most:` in play first |
| Vertex shaders read one light probe of eight: 7 times less a vertex | **Open**, for speed: only if the console's GPU is what is slow |
| The fog left out: 2 to 4 fps more in open areas there | **Taken** as the menu's Fog page (Disable volumetric fog), which the Direct3D 12 renderer ignored: `gpu/d3d12/d3d_fog.cpp`. It empties the fog; its 15 programs still run, and leaving them out is **open**. Leave out a program's reader with it: theirs once drew a white veil from a texture nobody wrote |
| Unused memory packed with LZ4, or put on the card | Not taken: it cost them stalls of up to seconds, and we have more room |

A change to the game's own code needs a run in the game before it ships: a site that does not resolve stops every player's Build.

## Building (on Windows)

Visual Studio 2022 or later with the x64 C++ tools (the Build Tools are enough) and the Windows 10/11 SDK
(10.0.26100: makeappx, signtool, C++/WinRT, `dxcompiler.dll` and `dxil.dll` come from it), and Python 3.

    powershell -ExecutionPolicy Bypass -File xbox\probe\build.ps1

It writes `xbox\out\LongshotXboxProbe.msix`, signed with a self-signed certificate made once in your user store
(`CN=LongshotXbox`, exported as `xbox\out\LongshotXbox.cer`). `xbox\out\` is never committed.

`xbox\probe\imports.inc` is the list of Windows functions a built Longshot imports (names only). Regenerate it from
a built game with `python -I xbox\probe\gen_imports.py <game>\bin\longshot.exe <game>\bin\longshot_vk.dll`.

## Measuring memory on a PC

`xbox\tools\memfit.ps1` runs a built game without a window on a copy of its folder and records committed memory plus
GPU memory every two seconds, the sum the console counts against its limit. Results are in "Status" below.

## Status

| Step | State |
| --- | --- |
| The app (`xbox/app`) | Runs on Series S and Series X |
| Building on the console | Works on both |
| Host layer, module and loader | Run on both: the built game loads and starts |
| Direct3D 12 | Draws the title, the menus, the movies and the start of Kokiri Forest. Running out of memory and a stopped graphics driver there: changed in 4.0.44, 4.0.45 and 4.0.46 (a subgroup's float adds to a word are one add, `CombinedF32Add`; no wait for a pipeline or the GPU without end, `d3d_stall.h`; nothing made past the limit, `memory_room`), not confirmed on a console |
| Vulkan over Dozen | Not in the releases. Never shown to draw on a console: shader model 6.4 is below what Dozen needs for buffer device addresses |
| Probe | Reports from a Series S only |

The CPU benchmark on the PC this was written on (24 threads): one thread 259 ms, 24 threads at once 587 ms.

### Memory on a PC (memfit.ps1, Minimum preset, 1280x720, title and attract mode, no window)

| Settings | Exit | Committed | Working set | GPU dedicated | GPU shared |
| --- | --- | --- | --- | --- | --- |
| Defaults | ran | 12 439 MB | 6 593 MB | 5 537 MB | 1 517 MB |
| Texture budget 1 GB (`RX_VK_VRAM_MB=1024`) | ran | 9 043 MB | 5 283 MB | 3 512 MB | 521 MB |
| Game memory 6 GB (`HOS_MEMORY_MB=6144`), textures 1 GB | crashed at start (access violation) | | | | |
| Game memory 8 GB (`HOS_MEMORY_MB=8192`), textures 1 GB | crashed at start (access violation) | | | | |

A Game on the console gets about 5 GB for CPU and GPU together. With a 1 GB texture budget the game still touches
about 5.3 GB of CPU memory and 3.5 GB of GPU memory, close to 9 GB, so it needs to come down by about half. The game
crashes at start when its memory is set below the default, so the cuts have to come from what the host and renderer
allocate rather than from the game's own heap. The probe's commit test gives the console's real limit.
