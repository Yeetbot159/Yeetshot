<h1 align="center">
  <br>
  <a>
  <img src="website/public/branding/xbox-hookshot.png" alt="YeetShot" width="200">
</a>

  <br>
  <b>YeetShot</b>
  <br>
</h1>

<h4 align="center">Ocarina of Time on Xbox Series X|S (Developer Mode), and Direct3D 12 on Windows.
</h4>

<p align="center">
  <a href="https://github.com/Yeetbot159/Yeetshot/releases"><b>Releases</b></a> |
  <a href="xbox/README.md">Xbox guide</a> |
  <a href="docs/install-pc.md">PC guide</a> |
  <a href="#what-this-fork-adds">What this fork adds</a> |
  <a href="#install">Install</a> |
  <a href="#features">Features</a> |
  <a href="#status-and-known-limits">Status and known limits</a> |
  <a href="#license">License + Credits</a>
</p>

YeetShot is an **experimental fork of [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot)**, the static
recompiler that turns a supported console game's code into a native program on your own PC. YeetShot takes that game to
an **Xbox Series X|S in Developer Mode** as a UWP app, adds a **native Direct3D 12 back end** beside Vulkan, and ships
**PC builds** that start on Direct3D 12. It also adds two tools that make **your own** game data smaller: a ROMFS
texture-mip optimiser and a BFRES model optimiser.

Everything is built on your own copy of the game, on your PC or on the console. This repository contains **no game, no
keys and no executable made from one**. Never commit, upload or share anything made from your game, including builds,
ROMFS/ExeFS folders, `.nup` files and logs that contain game data.

> [!IMPORTANT]
> **Xbox gameplay is unverified.** The app, the loader, the UWP host layer and the on-console builder are written and
> tested on a PC where they can be; no Series S or Series X run has shown a verified frame yet. Read
> **[Status and known limits](#status-and-known-limits)** before installing anything on a console.

YeetShot is an unofficial fan project, not affiliated with or endorsed by Nintendo. The Legend of Zelda and Ocarina of
Time are trademarks of Nintendo.

## What this fork adds

| Area | What YeetShot adds | Where |
|---|---|---|
| **Xbox app** | **YeetShot**, a UWP app for Developer Mode: console model and memory, **Series S**/**Series X** modes, a **Renderer** row (Vulkan + Dozen or Direct3D 12), independent **ROMFS** and **ExeFS** folder selection, **Build**, **Play**, and an on-console ROMFS texture-mip optimiser | [`xbox/app`](xbox/app), [`xbox/README.md`](xbox/README.md) |
| **Xbox host layer** | The Microsoft Store/UWP side of the host: window, keyboard, clipboard, links, messages, sound over XAudio2, with no desktop DLL for the game module to import | [`host/uwp`](host/uwp) |
| **Loader** | Maps a game module built on the PC or the console into the app's process, resolves its imports, its exception table and emulated thread-locals | [`xbox/loader`](xbox/loader) |
| **On-console build** | The package carries CPython, llvm-mingw, the sources and `longshot-builder.exe`; the **Build** row runs the Rust builder on the console, one compile job at a time and inside a measured memory budget | [`xbox/app/launcher.cpp`](xbox/app/launcher.cpp), [`xbox/RELEASE.md`](xbox/RELEASE.md) |
| **Probe** | Measures what a UWP app gets on a console: memory and commit limits, storage, audio, input, threads, code generation, Direct3D 12 feature level and shader model, heap import, and a CPU benchmark | [`xbox/probe`](xbox/probe) |
| **Direct3D 12 back end** | `longshot_d3d12.dll`: the game replayed on a D3D12 command stream, shaders translated by Eden and Mesa's `spirv_to_dxil`, with Intel XeSS, XeSS Frame Generation and XeLL on the D3D12 path | [`gpu/d3d12`](gpu/d3d12) |
| **PC release path** | A self-contained `longshot-builder.exe`, `Play.bat` (Direct3D 12 with the small-memory budgets and a 5,000 MB working-set cap) and a PC install guide | [`scripts/pc/Play.bat`](scripts/pc/Play.bat), [`docs/install-pc.md`](docs/install-pc.md) |
| **ROMFS optimiser** | Drops the largest mip of every texture in your own extracted ROMFS: about 70 % of a texture's bytes a pass, re-compressed with the ROMFS's own dictionary | [`scripts/romfs-optimise`](scripts/romfs-optimise) |
| **BFRES model optimiser** | Drops the levels of detail the game only uses far away, and optionally welds close vertices, in your own models; every output is re-parsed and validated before it is written | [`scripts/model-optimise`](scripts/model-optimise) |
| **Memory controls** | `HOS_WS_CAP_MB` (working-set cap), `RX_D3D12_LEAN_MEMORY` (one switch for the small-machine budgets), `RX_D3D12_WS_TRIM_MB` (the renderer trims its own working set), lazy guest-page mapping, ROMFS file views | [`host/ws_floor.h`](host/ws_floor.h), [`gpu/d3d12/d3d_device.cpp`](gpu/d3d12/d3d_device.cpp), [`docs/d3d12-memory-and-visibility.md`](docs/d3d12-memory-and-visibility.md) |
| **Branding** | YeetShot's name and Xbox hookshot art through the launcher, the package and the game's start-up screen | [`website/public/branding`](website/public/branding), [`xbox/app/AppxManifest.xml`](xbox/app/AppxManifest.xml) |

The game itself is Longshot's and Hookshot's: the static recompilation, the Vulkan back end, DLSS, FSR and XeSS on
Vulkan, ray tracing, mods and the in-game menu all come from there. YeetShot changes the host, adds the console paths
and the Direct3D 12 back end, and shrinks the data the game reads.

## Downloads

Everything is on the repository's **[Releases](https://github.com/Yeetbot159/Yeetshot/releases)** page. Releases are
signed: each carries `SHA256SUMS` and `SHA256SUMS.sig`, and the packages never contain game files.

| Release | Tag | Files |
|---|---|---|
| **Xbox Series X\|S** | `xbox-v*` | `Longshot.msix` (the YeetShot app), `LongshotXbox.cer` (the public certificate it is signed with), `SHA256SUMS`, `SHA256SUMS.sig` |
| **Windows PC** | `pc-v*` | `longshot-builder.exe` (with `libc++.dll` and `libunwind.dll`), `Play.bat`, `install-pc.md`, `SHA256SUMS`, `SHA256SUMS.sig` |

The game and its Direct3D 12 back end are **built from your own copy of the game**; a release ships the programs that
make them, never the result.

## Install

### Xbox Series X|S (Developer Mode)

You need an Xbox Series X|S in **Developer Mode** with Device Portal on (Xbox Dev Home → Remote Access), a USB drive
holding your own game files, and a PC or phone on the same network.

1. **Install the package.** Open Device Portal (`https://<console ip>:11443`), **Add**, choose `Longshot.msix`, install.
   There are no dependency packages to add; Developer Mode installs this self-signed package. If you also install it on
   a Windows PC, trust `LongshotXbox.cer` first (elevated PowerShell:
   `Import-Certificate -FilePath .\LongshotXbox.cer -CertStoreLocation Cert:\LocalMachine\TrustedPeople`), and only for a
   release you intend to install.
2. **Give it Game memory.** In Dev Home select **YeetShot**, press the View button, **View details**, and set **App
   type** to **Game**. As an App the console gives it about 1 GB; as a Game about 5 GB, which is what the port needs.
3. **Plug in the game.** Put your own extracted `romfs` and `exefs` on the USB drive; the app finds
   `<drive>\Longshot\game\romfs` and `<drive>\Longshot\game\ExeFS`, and scans the drive's removable storage for other
   layouts.
4. **Pick, build, play.** The app's rows are **Console**, **Mode** (Auto / Series S / Series X), **Renderer** (Vulkan +
   Dozen or Direct3D 12, when the package carries both), **ROMFS**, **ExeFS**, **Build** and **Play**. **Build** runs the
   packaged Rust builder on the console; **Play** loads the module it left under `<ROMFS drive>\Longshot\game`.

The package carries what the console's Direct3D 12 path needs beside the renderer: Mesa's `spirv_to_dxil.dll` and
Windows' `dxil.dll` signer. It also carries the ROMFS mip-drop tool, so a console can shrink its own textures before a
build. The full guide is [`xbox/README.md`](xbox/README.md); what each release changed is in
[`xbox/RELEASE.md`](xbox/RELEASE.md).

The two **Mode** presets are starting points, not promises about what a UWP app can use:

| | Series S | Series X |
| --- | --- | --- |
| Output | 1920x1080 | 2560x1440 (the game's own) |
| Quality preset | Minimum | Low |
| Frame rate | 60 | 60 |
| Texture budget | 768 MB | 1.5 GB |
| Imported-pool mirror cap | 256 MB | 512 MB |
| VMA renderer allocation cap | up to 2 GB | up to 4 GB |
| Files compiled at once | 1 | 2 |

### Windows PC

You need your own dumped copy of the game as a `.nup` file, Windows 10/11 x64, and either a Direct3D 12 GPU with shader
model 6.6 and current drivers (the back end this fork ships) or a Vulkan 1.3 GPU. The build needs about 10 GB free, 12 GB
of RAM (16 GB recommended), and the game's files stay where they are: keep the `.nup` where it is.

1. **Download the PC release** into one folder: `longshot-builder.exe`, `libc++.dll`, `libunwind.dll` and `Play.bat`.
2. **Build a game folder from your own `.nup`**:
   `longshot-builder build --profile <profile-dir> --game "D:\path\to\your.nup"`. The game folder is made from your
   game; keep it on your PC.
3. **Put the Direct3D 12 back end beside the game.** The back end is a separate DLL built from this tree
   (`gpu/d3d12/build.py`, see [Building from source](#building-from-source)); `longshot_d3d12.dll`, Mesa's
   `spirv_to_dxil.dll` and Windows' `dxil.dll` go beside `longshot-game.exe`. A folder built for Vulkan instead carries
   `longshot_vk.dll` and runs with `RX_D3D12=0` (Linux builds, and Windows folders built from a Vulkan checkout).
4. **Run `Play.bat`.** It starts the game folder with the Direct3D 12 back end and this measured memory profile:
   `RX_D3D12_TEXTURE_BUDGET_MB=128`, `RX_D3D12_MIRROR_MB=32`, `HOS_MEMORY_MB=9472`, `HOS_RES_SCALE=1.0` and
   `HOS_WS_CAP_MB=5000`. Edit the file to change them; [`docs/install-pc.md`](docs/install-pc.md) explains what each
   one did on this PC.

The whole flow, with the switches and the reasons behind them, is in [`docs/install-pc.md`](docs/install-pc.md). Linux
builds from source with Vulkan (the Longshot developer docs below); the Direct3D 12 back end is Windows-only.

## Features

### Renderers

- **Direct3D 12** (`longshot_d3d12.dll`): the native path this fork adds. The game's command stream is replayed on a
  D3D12 command list, its shaders translated by Eden's recompiler and Mesa's `spirv_to_dxil` (no DXC at run time), and
  its pipelines and program cache are kept between runs. Intel XeSS, XeSS Frame Generation (up to 3 frames between two)
  and XeLL are available here, loaded from the player's own `libxess.dll`/`libxess_fg.dll`/`libxell.dll`; nothing of
  Intel's is bundled.
- **Vulkan** (`longshot_vk.dll`): Longshot's back end, with DLSS, FSR and XeSS, ray tracing and the rest. On the
  console the package can carry it over **Mesa's Dozen** (Vulkan on Direct3D 12); see the status below for what that
  path can and cannot do on the current UWP D3D12 device.
- The Xbox app's **Renderer** row picks between them when the package carries both; a package with one renderer starts
  on it.

### Smaller game data

- **ROMFS optimiser** ([`scripts/romfs-optimise`](scripts/romfs-optimise)): drops the largest mip of every texture.
  Measured on this PC, three passes took the market's textures from **1,610 MB to 191 MB of VRAM**; each pass is about
  70 % of a texture's bytes, and two passes are a good balance between size and softness. It needs your own extracted
  ROMFS and the `ZsDic.pack.zs` that ships with it.
- **BFRES model optimiser** ([`scripts/model-optimise`](scripts/model-optimise)): drops LODs (`--keep-lods N`) and
  optionally welds vertices (`--cell UNITS`) in BFRES v10 models. On `Land_HrlCity_Gate`, keeping 5 of 10 LODs took the
  model from **28.2 MB to 19.7 MB (−30 %)**. Every output is re-parsed and validated (relocation pointers, buffer
  sizes, index ranges, dictionaries) before it is written, and an unchanged re-pack is byte-identical.

### Memory

- On **PC**, `Play.bat` is the measured low-memory profile: Direct3D 12, 128 MB of sampled textures, 32 MB of VRAM
  mirrors, a 9,472 MB guest memory request and a 5,000 MB working-set cap. `RX_D3D12_LEAN_MEMORY=1` gives the
  small-machine texture/mirror/target/pipeline budgets in one switch, and `RX_D3D12_WS_TRIM_MB` makes the renderer trim
  its own working set instead of relying on Windows' quota, which only bites under memory pressure.
- On **Xbox**, the console package starts Direct3D 12 with `RX_D3D12_LEAN_MEMORY=1`: the budgets sized for a desktop
  card are cut to 3 GB of sampled textures, 128 MB of mirrors, 64 MB of render targets and a 512 MB pipeline store, and
  the working set is kept under 4,000 MB, to fit the roughly 5 GB a console UWP app gets.
- [`docs/d3d12-memory-and-visibility.md`](docs/d3d12-memory-and-visibility.md) records every number, how it was
  measured, and the levers that exist. Read its honesty notes before expecting a particular memory figure.

### Everything else

Mods, the in-game menu (settings, controls, bug reports), controllers and keyboard/mouse, upscalers and frame
generation, ray tracing and the save/profile handling are Longshot's and carry over; their guides live under
[`docs/user`](docs/user).

## Status and known limits

YeetShot is a work in progress. The Xbox side is the part that is not done.

- **Xbox gameplay is unverified.** The probe, the app and the loader have PC tests; no Series S or Series X run has
  produced a verified frame. The tested Series S (package 0.2.9.0) reports **shader model 6.4** and **mesh shader tier
  0** on its UWP Direct3D 12 device, and both host-memory-import calls returned `E_INVALIDARG`. Mesa Dozen only exposes
  Vulkan buffer device addresses from shader model 6.6, so the Vulkan path falls into a limited bound-buffer mode
  (a bounded guest-address table over up to eight imported pools); the mesh-to-compute fallback has an experimental
  descriptor-backed path. None of that has been validated on a console. Series X has not been probed.
- **The on-console builder is experimental.** The package carries CPython, llvm-mingw, the sources and the Rust
  builder, and the **Build** row runs them, but no console run has completed a build yet; the probe's CPU benchmark
  gives the estimate. A module built on a PC and copied to the USB drive is the path that has been exercised.
- **Direct3D 12 on PC has known gaps.** It does not implement the game's occlusion queries, so its culling cannot cull
  and more geometry is drawn than on Vulkan; two texture-copy kinds (texture-to-buffer and scaled/converting copies) are
  counted and left out; and it holds more VRAM than Vulkan. Frame rate is lower than Vulkan in the heaviest areas.
  These are renderer work, not switches, and are tracked in
  [`docs/d3d12-memory-and-visibility.md`](docs/d3d12-memory-and-visibility.md).
- **Renderer-side Insert menu rows are stubbed** on the Direct3D 12 back end in this tree: they read as unset/default.
  The game's own rows still work. Set renderer options with the switches in [`docs/install-pc.md`](docs/install-pc.md).
- **The Direct3D 12 back end needs a shader-model 6.6 GPU on Windows**, a Mesa `spirv_to_dxil.dll` and a `dxil.dll`
  signer beside it; without them the host logs why and falls back to Vulkan.
- **PC releases are Windows x64.** Linux builds from source and runs Vulkan; the D3D12 back end is Windows-only.
- **The Xbox packages are signed with a self-signed certificate** for sideloading in Developer Mode; they are not
  Microsoft Store packages.

## Building from source

### The PC game

The build system is Longshot's: `mise run setup`, then `python -I scripts/dev.py`. The developer docs cover it:

- [Setup](docs/dev/setup.md) and the [daily loop](docs/dev/developing.md)
- [How Longshot works](docs/dev/reference/architecture.md)
- [CONTRIBUTING.md](CONTRIBUTING.md) for the rules (including: no game files leave your PC)

### The Direct3D 12 back end

Windows, llvm-mingw, and the tree's shaders generated first (they are not checked in):

```
mise run shaders
$env:LONGSHOT_DIRECTX_HEADERS = "<Microsoft DirectX-Headers folder>"
python -I gpu/d3d12/build.py --out <out> --mingw <llvm-mingw> --cpm <CPM packages>
```

It writes `longshot_d3d12.dll` (and `longshot_d3d12.map`). The back end includes Intel's `<xess/xess_d3d12.h>` and
`<xell/*.h>` MIT headers, which are not in the repository: the release workflow fetches them into `third_party/xess/inc/`
(commit and SHA-256s in [`third_party/xess/PROVENANCE.md`](third_party/xess/PROVENANCE.md)); without them the build stops
at `d3d_xess.cpp`/`d3d_xell.cpp`. Put the DLL beside `longshot-game.exe` with Mesa's
`spirv_to_dxil.dll` (its provenance, SHA-256 and licence are in
[`third_party/mesa-spirv-to-dxil`](third_party/mesa-spirv-to-dxil)) and Windows' `dxil.dll`, then start with
`RX_D3D12=1` (now the default).

### The Xbox app

Visual Studio 2022 or later with the x64 C++ tools and the Windows 10/11 SDK (10.0.26100), and Python 3:

```
powershell -ExecutionPolicy Bypass -File xbox\app\build.ps1 -RendererD3D12 xbox\out\renderer-d3d12\longshot_d3d12.dll
powershell -ExecutionPolicy Bypass -File xbox\probe\build.ps1
```

`-Renderer <longshot_vk.dll> -Mesa <mesa-dist-win x64 folder>` builds a Vulkan + Dozen package instead, and `-NoTools`
leaves the on-console build tools out. `xbox\app\test\run.ps1`, `xbox\probe`, `xbox\loader\test\run.ps1` and
`host\uwp\test\run.ps1` are the PC checks that cover the portable parts. See [`xbox/README.md`](xbox/README.md) for the
package layout, the loader, the platform table and the on-console build.

### Releases

Pushing a tag builds and publishes a release on GitHub:

- `pc-v*` — the PC builder and `Play.bat` ([`.github/workflows/pc-release.yml`](.github/workflows/pc-release.yml))
- `xbox-v*` — `Longshot.msix` and the certificate ([`.github/workflows/release.yml`](.github/workflows/release.yml))

## Help

- **Xbox:** [`xbox/README.md`](xbox/README.md) and [`xbox/RELEASE.md`](xbox/RELEASE.md) — install, modes, the probe and
  what is still unverified.
- **PC:** [`docs/install-pc.md`](docs/install-pc.md) — the `.nup`, building, the switches and the memory profile.
- **Models:** [`docs/model-repack.md`](docs/model-repack.md) — what a BFRES v10 model looks like and why the re-packer
  is written the way it is.
- **Direct3D 12:** [`docs/d3d12-memory-and-visibility.md`](docs/d3d12-memory-and-visibility.md) — measurements and the
  remaining gaps.
- **The game:** [`docs/user`](docs/user) — settings, controllers, mods, saves and common problems.

## Contributing

Bug reports and code for this fork belong in [this repository's Issues and Pull Requests](https://github.com/Yeetbot159/Yeetshot/issues).
Say which part it is (Xbox app, Direct3D 12, optimisers, PC release) and give the PC or console, the GPU and driver, and
the release or commit; never attach game files, builds or logs made from the game. Changes to the recompiler, the
Vulkan back end or the game itself belong upstream in [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot).

The rule with no exceptions: **no game files, keys, ROMFS/ExeFS folders, `.nup` files or anything made from them** leave
your PC — not in a commit, a release, an issue or a chat. [CONTRIBUTING.md](CONTRIBUTING.md) and the
[developer docs](docs/dev/README.md) cover building and checking a change.

## License

YeetShot is free software under the [GNU General Public License, version 3 or later](LICENSE) (GPL-3.0-or-later), like
Longshot and Hookshot. It is a modified version of Longshot, which is a modified version of Hookshot; the changes made
since the Longshot fork are YeetShot's.

    Hookshot: Copyright (C) 2026 NotRexed and the Hookshot contributors
    Longshot: Copyright (C) 2026 the Longshot contributors
    YeetShot: Copyright (C) 2026 the YeetShot contributors

It includes code from Eden and suyu, which are under the GPL too. Third-party parts under other licenses that work with
the GPL (Sirit, the Vulkan Memory Allocator, SDL, Opus, stb_truetype, zstd, shaderc with glslang and SPIRV-Tools, the
Atkinson Hyperlegible Next and Libertinus fonts, zbic, Mesa's `spirv_to_dxil` interface, and Intel's MIT XeSS/XeLL
headers) keep their own notices in their folders; TOTKPort's notice for the parts after a64-kit (host/, builder/rt) is
`host/NOTICE.TOTKPort.md`.

**One part is not GPL:** the vendored **HookyMod** files under
[`scripts/romfs-optimise/hookymod/`](scripts/romfs-optimise/hookymod) are under the **HookyMod Noncommercial License
1.0** ([`LICENSE-HookyMod.txt`](scripts/romfs-optimise/LICENSE-HookyMod.txt)), included with the author's permission;
that licence's terms apply to those files alone. The texture mip-drop and the BFRES re-packer themselves are this
project's own GPL code.

## Credits

YeetShot is a fork of Longshot, which is a fork of NotRexed's [Hookshot](https://github.com/NotRexed/Hookshot), and
exists thanks to the work of many people:

- **NotRexed**: [Hookshot](https://github.com/NotRexed/Hookshot), which Longshot is a fork of, BlueShell (Mario Kart World),
  Skybound (Tears of the Kingdom) and the a64-kit tools (host/ and the lifter's runtime are after them).
- **[Eden](https://git.eden-emu.dev/eden-emu/eden)** and **Eglantine**: the shader recompiler and Switch 2 shader work.
- **suyu**: the graphics decoders and the AArch64 translator.
- **[seedds/nxnative](https://github.com/seedds/nxnative)**: reference for how task and mesh shaders work.
- **[EvilBoyce / evilmfkr](https://github.com/evilmfkr/Hookshot)** (EvilOOT): the GPU culling that brings back Kokiri's foliage
  (trees, ferns, grass, falling leaves, fireflies), the ambient light probes, the pond's water, the game's own fog, the freeze
  after Load (Horizon's mutex handoff) and the exposure flicker fix.
- **[zortos293/Lichii](https://github.com/zortos293/Lichii)**: reference for Ampere shader lowering, and its compare-exchange retry fix.
- **[mstorsjo/llvm-mingw](https://github.com/mstorsjo/llvm-mingw)**: the bundled Windows compiler (no Visual Studio needed).
- **NVIDIA DLSS**: builds made with NVIDIA's DLSS SDK (optional, downloaded by each build, never bundled) use NVIDIA DLSS
  Super Resolution, NVIDIA's technology. NVIDIA and DLSS are trademarks of NVIDIA Corporation.
- **AMD FSR 3.1 and FSR 4**: every build has AMD FidelityFX Super Resolution 3.1, built from AMD's MIT-licensed FidelityFX
  SDK shaders, and uses FSR 1's upscaling pass where one of the game's own upscale networks cannot run; builds made with
  FSR 4 (optional; AMD's DLLs are never bundled) use AMD FidelityFX Super Resolution 4 through AMD's MIT-licensed FSR API
  headers. Both are AMD's technology. AMD, Radeon and FidelityFX are trademarks of Advanced Micro Devices, Inc.
- **Snapdragon Game Super Resolution 2**: Qualcomm's upscaler, built into every build from its shaders in
  [SnapdragonStudios/snapdragon-gsr](https://github.com/SnapdragonStudios/snapdragon-gsr) (BSD-3-Clause,
  [license](gpu/vk/shaders/sgsr2.LICENSE); Copyright (c) Qualcomm Innovation Center, Inc.). Snapdragon is a trademark of
  Qualcomm Incorporated.
- **MAKO Scaler**: the Upscaler's MAKO Scaler is adapted from the open spatial upscaler of
  [eugeniosegala/MAKO](https://github.com/eugeniosegala/MAKO) (GPL-3.0-or-later, Copyright (C) 2025-2026 Eugenio Segala
  and contributors; [the pinned original](third_party/mako/PROVENANCE.md)).
- **nyannoying**: the Direct3D 12 back end, first written in Longshot's
  [#2040](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/2040) (`feat/d3d12-renderer`); this fork
  ported it onto `main` and onto the console.
- **Mesa**: **Dozen** (Vulkan on Direct3D 12), which a Vulkan console package carries, and
  **`spirv_to_dxil`**, the SPIR-V to DXIL compiler the Direct3D 12 back end loads at run time (MIT; its DLL and interface
  headers in [`third_party/mesa-spirv-to-dxil`](third_party/mesa-spirv-to-dxil)).
- **Intel**: XeSS Super Resolution, XeSS Frame Generation and XeLL, through Intel's MIT-licensed API headers
  ([`third_party/xess`](third_party/xess)); the player's own `libxess.dll`, `libxess_fg.dll` and `libxell.dll` are
  loaded at run time and never bundled. Intel, XeSS and Xe are trademarks of Intel Corporation.
- **Microsoft**: the DirectX-Headers (MIT) the Direct3D 12 back end builds against, and the Direct3D 12 and UWP APIs
  the console path uses.
- **The Xbox Emulation Hub**: the Developer Mode package and install arrangement this port follows.
- **The EPD Wiki** ([Bfres](https://epd.zeldamods.org/wiki/Bfres),
  [Common nn::util](https://epd.zeldamods.org/wiki/Common_nn::util),
  [Common nn::gfx](https://epd.zeldamods.org/wiki/Common_nn::gfx)): the published BFRES v10 format reference the model
  optimiser is written from.
- **[kinnay/zbic](https://github.com/kinnay/zbic)**, **Opus** and **SDL**: decompression, audio and controllers.
- **[NuxsGit/HookyMod](https://github.com/NuxsGit/HookyMod)** (**NuxsGit**): the `.zs` (zstd) stack with its
  dictionary handling and the SARC/BFRES archive code it reads through (vendored in
  `scripts/romfs-optimise/hookymod/`), used by the texture ROMFS optimiser and by the **BFRES model optimiser**
  (`scripts/model-optimise/`), which unpacks and re-packs each model's `.bfres.zs` with it. Under the **HookyMod
  Noncommercial License 1.0** (`scripts/romfs-optimise/LICENSE-HookyMod.txt`); vendored with NuxsGit's **express
  permission** after the project stopped being maintained. That licence is not an open-source one: its terms still
  apply to those files, and the permission covers this use only. The texture mip-drop (`bntx_mipdrop*.py`) and the
  BFRES re-packer (`bfres_model.py`) are this project's own code.
- **[sostenesfreitas/ocarina-recomp](https://github.com/sostenesfreitas/ocarina-recomp)**: this README's layout, and its notes
  confirmed the mesh stage's control section.
- **[MythosOfs/Orchid](https://github.com/MythosOfs/Orchid)**: the fog and exposure workaround the game used before
  its fog and lighting were fixed.
- **Mesa (NAK)**: the reference for Ampere's instruction encoding.
- Everyone who sent fixes: SkippySteve (Linux and the AppImage, and many more), monsterlag, klimovich008, hckrman101 (NVIDIA
  DLSS, DLAA and Reflex, the exposure flicker and fog fixes, build speed, CI), madebyjordan (AMD FSR 4.1), N3oTraX (FSR 4 on
  Linux), shayderrr, gab9281, Wpaif, nicholasgower, ZurielAtr, Joey-Magnus, Zorkats,
  d3zessete, chrispository, vzeol, leonidasmark, Segmentree, ShyVortex, hiKareeem and i900gaming, among others.
