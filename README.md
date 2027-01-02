<h1 align="center">
  <img src="assets/branding/longshot-standalone.png" alt="YeetShot" width="200">
  <br>
  <b>YeetShot</b>
</h1>

<h4 align="center">Ocarina of Time on Xbox Series X|S (Developer Mode), and Direct3D 12 on Windows.
</h4>

<p align="center">
  <a href="https://ko-fi.com/yeetbot159"><img src="https://storage.ko-fi.com/cdn/brandasset/v2/support_me_on_kofi_blue.png" alt="Support me on Ko-fi" height="44"></a>
</p>

<p align="center">
  <a href="https://github.com/Yeetbot159/Yeetshot/releases"><b>Releases</b></a> |
  <a href="#where-it-stands">Where it stands</a> |
  <a href="#install-on-an-xbox">Install on an Xbox</a> |
  <a href="#the-launcher-row-by-row">The launcher</a> |
  <a href="#when-something-goes-wrong">Problems</a> |
  <a href="#windows-pc">Windows PC</a> |
  <a href="#building-from-source">Building</a> |
  <a href="#discord">Discord</a> |
  <a href="https://ko-fi.com/yeetbot159"><b>Support</b></a> |
  <a href="#license">License + Credits</a>
</p>

YeetShot is an **experimental fork of [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot)**, the static
recompiler that turns a supported console game's code into a native program. YeetShot takes that game to an
**Xbox Series X|S in Developer Mode**: an app that finds your own game files on a USB drive, compiles the game **on the
console**, and draws it with a **native Direct3D 12 renderer**. The same renderer runs on Windows.

You need your own copy of the game. This repository and its releases hold **no game, no keys and nothing made from
one**. Never commit, upload or share anything made from your game: builds, `romfs` and `exefs` folders, `.nup` files.

> [!IMPORTANT]
> **This is a test build, not a finished port.** Players have explored Kokiri Forest, been inside the
> Great Deku Tree, reached Hyrule Field and met Zelda at Hyrule Castle on real consoles, and the game can still slow down, stand still or stop there. Read [Where it stands](#where-it-stands) before you spend an evening on it.

**The only official website is [yeetshot.com](https://yeetshot.com), and the only official documentation is
[docs.yeetshot.com](https://docs.yeetshot.com).** The downloads are this repository's
[Releases](https://github.com/Yeetbot159/Yeetshot/releases). No other site is ours.

YeetShot is an unofficial fan project, not affiliated with or endorsed by Nintendo or Microsoft. The Legend of Zelda and
Ocarina of Time are trademarks of Nintendo.

## Contents

- [Where it stands](#where-it-stands)
- [Downloads](#downloads)
- [Install on an Xbox](#install-on-an-xbox): [what you need](#what-you-need), [the app](#1-install-the-app),
  [your game files](#2-put-your-game-files-on-the-drive), [optimise](#3-optimise-romfs), [build](#4-build), [play](#5-play)
- [The launcher, row by row](#the-launcher-row-by-row)
- [Updating](#updating) and [your saves](#your-saves)
- [When something goes wrong](#when-something-goes-wrong)
- [Windows PC](#windows-pc)
- [How it works](#how-it-works) and [what is in this repository](#what-is-in-this-repository)
- [Building from source](#building-from-source)
- [Support YeetShot](#support-yeetshot)
- [Discord](#discord)
- [Contributing](#contributing), [License](#license), [Credits](#credits)

## Where it stands

What players have reported from real consoles, and what is still open. "Not confirmed" means that the change is tested on a PC
and no console report has come back yet.

| On the console | State |
|---|---|
| Installing, finding the files, Optimise ROMFS | Works |
| Building the game on the console | Works on Series S and Series X. Reported times: 37 and 48 minutes for a first build, 11 minutes for a later one that keeps what was compiled. Slower drives can take up to 2 hours |
| Picture and sound | Works since 4.0.41 on a Series X and 4.0.43 on a Series S ([19](https://github.com/Yeetbot159/Yeetshot/issues/19), [21](https://github.com/Yeetbot159/Yeetshot/issues/21)) |
| Controller | Works in a game built with 4.0.40 or newer |
| Title screen, menus, opening movies | Works. Series S reports give 44 to 120 frames a second there |
| Kokiri Forest | **Works, roughly.** Players walk around in it on both consoles. On a Series S one run lasted 112 minutes without a crash, mostly at about 37 pictures a second, and at 10 to 18 once the memory was nearly full. **Full memory is the main problem now**: textures stay away, the game gets slow, and it can close ([41](https://github.com/Yeetbot159/Yeetshot/issues/41), [44](https://github.com/Yeetbot159/Yeetshot/issues/44), [45](https://github.com/Yeetbot159/Yeetshot/issues/45)) |
| Great Deku Tree | **Works, roughly.** Players have been inside on both consoles, and on a Series S one finished it. It can be very dark until its textures arrive, and on a Series X a later build crashed while loading it ([41](https://github.com/Yeetbot159/Yeetshot/issues/41), [42](https://github.com/Yeetbot159/Yeetshot/issues/42), [43](https://github.com/Yeetbot159/Yeetshot/issues/43)) |
| Hyrule Field | **Reached, and very slow.** Series S reports give 5 to 12 frames a second there, and one run closed with the memory full after 78 minutes ([48](https://github.com/Yeetbot159/Yeetshot/issues/48), [59](https://github.com/Yeetbot159/Yeetshot/issues/59)). Changes for both are in 4.3.0 and the nightlies after it, not confirmed on a console |
| Hyrule Castle | **Reached, and it can close.** On a Series X a player met Zelda there, 103 minutes into a run, and the game closed during the talk with the memory full ([90](https://github.com/Yeetbot159/Yeetshot/issues/90)). A Series S report has it closing while the castle loads ([89](https://github.com/Yeetbot159/Yeetshot/issues/89)) |
| Lost Woods | **Open.** The game crashes when you go in, on a Series X and on a Series S. Both times it ended seconds after the same large shader was due to be ready. That is a suspicion, not proof ([37](https://github.com/Yeetbot159/Yeetshot/issues/37), [40](https://github.com/Yeetbot159/Yeetshot/issues/40)) |
| The whole game, start to finish | Nobody has reported it |

**Known limits**

- **Memory is the hard part.** The console gives an app in Developer Mode about 5 GB for the CPU and the GPU together. The game
  was made for a machine with more.
- **The first start is slow.** The console makes the game's shaders as they are needed, so new areas can stutter or show pieces
  late the first time. They are kept for the next start. **Precompile** makes them before you play. The console's graphics driver has to
  get them ready again after each start, and on the consoles tried so far that cannot be saved: press Precompile each time you open YeetShot.
- **Direct3D 12 does not answer the game's occlusion queries unless you turn it on.** The game asks the GPU what is hidden and is told that
  everything is in view, so it draws more than it has to. **Occlusion culling (test)** on the launcher's Advanced tab gives it the real answers; things may
  vanish with it. A few kinds of texture copies (some that scale or change the format) are left out and counted in the log.
- **AMD FSR 1 and FSR 3.1 with Direct3D 12; on a console no DLSS, XeSS or FSR 4.** From 4.1.0 on, FSR 1 draws the picture up to its full size, and
  FSR 3.1 and its frame generation can be turned on. AMD gives FSR 4 for the Xbox only as part of Microsoft's kit for registered
  developers. DLSS and ray tracing belong to the Vulkan renderer, on a PC. XeSS can be chosen on a PC with Direct3D 12 too; nobody has tried it there yet.
- **The Xbox app is for Developer Mode only.** It is self-signed, and it is not in the Microsoft Store.

What each version changed is in the [release notes](xbox/RELEASE.md).

## Downloads

Everything is on the **[Releases](https://github.com/Yeetbot159/Yeetshot/releases)** page.

| For | Tag | Files |
|---|---|---|
| **Xbox Series X\|S** | `xbox-v*` | **`Longshot.msix`**, the YeetShot app: this is all a console needs. `LongshotXbox.cer`, its certificate, is for a Windows PC |
| **Xbox, the nightly** | [`xbox-nightly`](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-nightly) | The newest test build, made by itself at night when something changed. It passed the same checks as a release, and nobody has run it on a console yet. The next release installs over it |
| **Windows PC** | `pc-v*` | `longshot-builder.exe` (with `libc++.dll` and `libunwind.dll` when the release has them), `Play.bat`, `install-pc.md` |

Each of these releases also has `SHA256SUMS` and its signature `SHA256SUMS.sig`. To check a file on Windows, compare its line in
`SHA256SUMS` with what this prints:

```powershell
Get-FileHash .\Longshot.msix -Algorithm SHA256
```

Download YeetShot from this page only. **Never run a command that somebody posts in an issue as a "fix"**: one such command, posted
here, was malware.

## Install on an Xbox

### What you need

- An **Xbox Series X or Series S in Developer Mode** (Microsoft's "Dev Mode Activation" app). An Xbox One is not supported.
- A PC or phone on the same network as the console.
- The `romfs` and `exefs` folders extracted from **your own copy of the game**: program `0400486024DEC000`, update `v131072`,
  build `e0f3ccfa`. Another version will not build.
- A **USB drive formatted as NTFS** that holds those folders. A first build needs about **4.6 GB free**, a later one about 3.6 GB.
  Optimise ROMFS makes a second copy of `romfs`, so it needs that folder's size as well. The app checks both before it starts.

### 1. Install the app

1. In **Dev Home**, turn on **Remote Access**. It shows the address of the console's Device Portal, `https://<console ip>:11443`.
2. Open that address in the browser of your PC or phone. The browser warns about the certificate: it is the console's own.
3. Choose **Add**, pick `Longshot.msix`, and install it. There is nothing else to add.
4. Back in Dev Home, select **YeetShot**, press **View**, choose **View details**, and set **App type** to **Game**.

> [!WARNING]
> **Do not skip step 4.** As an "App" YeetShot gets about 1 GB of memory, and the build and the game stop without a clear reason.
> As a "Game" it gets about 5 GB. From 4.0.46 on, the launcher tells you when it is set wrong.

### 2. Put your game files on the drive

```
<USB drive>\
  Longshot\
    game\
      romfs\      Pack\ZsDic.pack.zs, System\Resource\, ... : the whole folder
      exefs\      must hold the file "main"
```

The app also finds `romfs` and `exefs` folders elsewhere near the top of a drive. Plug the drive in and start YeetShot: the **ROMFS
folder** and **ExeFS folder** rows show what it found. A `romfs` that lacks something says "incomplete", and which file.

### 3. Optimise ROMFS

Recommended on both consoles, because of the 5 GB. Press **A** on **Optimise ROMFS**. It makes a smaller copy of your `romfs` in
`Longshot\game\romfs-optimised` and selects it. **Your original folder is not changed.** The copy has:

- textures up to five steps smaller, each step half as wide and half as high, and smaller pictures for the menus,
- models with one level of detail,
- smaller memory areas for the game, and a size table that matches the smaller files.

The picture is softer, and that is the price of fitting. Always start from your original folder, not from an optimised copy. If your
copy comes from a version before 4.0.43, make it again: those had a blocky title logo.

### 4. Build

Press **A** on **Build**. The console compiles the game from your files. The first time takes 20 minutes to 2 hours, and the row shows
about how long is left.

- **Keep YeetShot on the screen.** The console pauses the build when you leave the app, and may close it.
- **To stop it, press A on Build twice** (4.0.46). What is compiled is kept, and the next Build goes on from there.
- A later build compiles only what changed.

### 5. Play

Press **A** on **Play**. The first start can take several minutes with sound and no picture while the shaders are made.

In the game, press **View and Menu together** (Select and Start) for the game's own menu: graphics, controls, language, mods and the FPS
counter. Not every graphics row does something with Direct3D 12.

The short version of this guide is [`docs/user/xbox-install.md`](docs/user/xbox-install.md).

## The launcher, row by row

**LB / RB** switch tabs, the **D-pad** moves, **left / right** change a value, **A** selects. The panel beside the rows explains the
one you are on.

### Play tab

| Row | What it does |
|---|---|
| **Console** | The console it runs on and the memory it gives the app |
| **Mode** | **Auto**, **Series S** or **Series X**: which graphics settings the game starts with. [See below](#the-two-modes) |
| **Renderer** | Direct3D 12. The releases carry only this one; a package you build yourself can also carry Vulkan |
| **ROMFS folder**, **ExeFS folder** | The game files to use. Left and right switch between those found, A looks again |
| **Build storage** | **External (USB)**: the built game goes on the ROMFS drive. **Internal**: on the console's own drive, inside the app's storage. That is deleted when you uninstall the app |
| **Game language** | The language of the game's text, one of 16, or "As set in the game". The voices have their own setting in the game's menu |
| **Overlay** | Off, the FPS, or FPS with CPU, GPU, RAM and VRAM: a few short lines in a corner of the game |
| **Optimise ROMFS** | Makes the smaller copy of your game files, [step 3](#3-optimise-romfs) |
| **Build** | Compiles the game, [step 4](#4-build) |
| **Update** | New in 4.0.46: looks for a newer launcher, and brings your game up to date. [See below](#updating) |
| **Precompile** | New in 4.1.0: makes the game's shaders before you play, with a progress bar and the time left. It can take an hour or more, and up to about 3 GB of the console's own storage. Press A twice to stop; the next time it goes on from there |
| **Play** | Starts the game |

### Graphics tab

The defaults are chosen for 5 GB. Change one thing at a time. **Y** puts them all back.

| Row | Default | What it does |
|---|---|---|
| **Output res** | 1280x720 | The size of the picture, up to 2048x1152. The biggest cost of all the rows here |
| **Upscaler** | As set in the game | New in 4.1.0. **AMD FSR 1** is the lightest. **AMD FSR 3.1** also uses the frames before, for finer detail and calmer edges: about 40 MB more, and moving characters can leave a faint trail |
| **Frame generation** | As set in the game (off) | New in 4.1.0. AMD FSR 3.1 shows a made frame between each two of the game's, so motion looks smoother. The game runs no faster and buttons answer a little later. About 65 MB more |
| **Shadow res** | 1024 px | Up to 2048. Higher is crisper |
| **RT pool** | Auto | The game's memory for render targets. 305 MB is known to crash in Castle Town |
| **Max RT size** | 1024 px | The largest square shadow map |
| **3D vol size** | 128 px | The size of the 3D volume textures used for light and fog |
| **3D fog depth** | 0 (off) | Leave it at 0: other values can stop the graphics driver |
| **VRAM budget** | Auto | A lower limit for graphics memory. Too low, and textures are loaded again every frame |
| **Tex budget** | 512 MB | How much memory textures may hold |
| **5 GB limit** | 5024 MB | Where the renderer starts to let go of textures and unused targets |
| **Skip title** | Off | Starts straight in your first save slot |

### Advanced tab

| Row | Default | What it does |
|---|---|---|
| **Launcher language** | As the console | The language of the launcher itself: English, German, Spanish, French, Italian, Polish or Brazilian Portuguese. The log files and most messages of a build stay English, so that a report can be read |
| **Split sparse** | On | Takes memory only for the parts of the game's large pools that are used |
| **Zero reclaim** | On | Gives empty memory back when an area loads |
| **Rumble** | On | The controller's vibration. Off saves a little memory and CPU time |
| **VRAM log** | Off | Writes what the graphics memory is used for into the log |
| **Reset defaults** | | Puts the Graphics and Advanced tabs back. Your folders and Mode stay |

### What's new tab

What each version brought and fixed, the newest first. It needs no network.

### The two modes

| | Series S | Series X |
|---|---|---|
| The game's quality preset | Minimum | Low |
| Size the 3D is drawn at | 67 % of Output res | 75 % of Output res |
| Frame rate cap | 60 | 60 |
| Files compiled at once | 1 | 2 |

**Auto uses the Series S mode on a Series X too** when the console gives the app 5 GB, as Developer Mode does. You can change the
first three in the game's own menu: your changes stay until you choose another mode.

## Updating

**The launcher.** Install the newer `Longshot.msix` over the old one, the same way as the first time. From 4.0.46 on, the **Update** row looks
for a newer version on GitHub, and shows a code to scan with your phone. The app cannot install it by itself: on a console in
Developer Mode that can leave an app that no longer opens. Looking for an update sends nothing about you or your game.

**The game.** A new launcher does not change the game you built before. Press **Build** again, or, from 4.0.46 on, **Update**: when you have the
newest launcher and a finished game from an older one, it compiles only what changed. Your old game stays until the new one is done.
Update does nothing to a game that was never built to the end: press Build for that.

> [!WARNING]
> **Do not uninstall YeetShot to update it.** That deletes its settings, your saves, and your game if Build storage is Internal.

## Your saves

Saves are in the app's own storage. From 4.0.46 on, the launcher copies them to `Longshot\save-backups` on your USB drive when it starts
and when you press Play, if they have changed. The newest 15 copies stay. If the app has no saves, as after an uninstall, it puts the newest
copy back. It never writes over a save you have.

## When something goes wrong

| What you see | What to do |
|---|---|
| The build or the game stops for no reason, and the launcher shows about 1 GB | Set **App type** to **Game** in Dev Home, [step 1](#1-install-the-app) |
| The folder rows say "Not selected" | Check the [layout](#2-put-your-game-files-on-the-drive), then press A on **ROMFS folder** to look again |
| "incomplete" beside a ROMFS folder | The copy of your files is missing something, and the row says what. Copy the folder again |
| The build has not moved for hours | You probably left the app, and the console paused it. Keep YeetShot on the screen. If it was closed, press Build: it goes on from there |
| The build failed | Press Build again: what is compiled is kept. If it fails at the same place, report it with `build.log` |
| The build stands at 99.0% (4.0.45) | It is most likely still joining the files and making the shader list, which can take more than 10 minutes. Leave it on the screen. 4.0.46 shows the real progress of these steps |
| Sound but no picture | On the first start, wait a few minutes. If it stays, leave the game running for another minute, so that the log can say how far it got |
| The controller does nothing in the game | The game was built by a version before 4.0.40. Press Build again |
| A black screen after the opening movie, with sound, and the controls work | The same as "Graphics device lost" below: the graphics driver stopped, and the game goes on without a picture. 4.0.46 has changes for the two causes players' logs showed; the second is not confirmed on a console yet. If it still happens, wait about 90 seconds before you close the app, so that the log can say what it waited for. Then: each start leaves out what the driver stopped in, so close the app and load the same place again, up to four times. Then send `longshot_log.txt`, `longshot_log_previous.txt` and `launcher.log` |
| "Graphics device lost" | The console's graphics driver stopped. Close the app and start it again: where the log says what it stopped in, the next start leaves that out, and something may be missing from the picture. It is the open problem of this port, and a report helps |
| "undefined symbol: DllMainCRTStartup" or "longshot_uwp_..." while building | The console was short of resources, and the linker left out a file it could not open. Nothing is wrong with your files. Press Build again: what is compiled is kept. From 4.0.46 on the build waits and tries again by itself |
| The game closes in Kokiri Forest | Known, see [Where it stands](#where-it-stands). Use the optimised ROMFS and the default Graphics tab, and send the logs |

### Reporting a problem

[Open an issue](https://github.com/Yeetbot159/Yeetshot/issues) with your console, the YeetShot version, what you did, and these files from
the `Longshot` folder of your USB drive:

| File | What is in it |
|---|---|
| `launcher.log` | The launcher: version, console, builds, and why there was no picture |
| `longshot_log.txt` | The game's last start. `longshot_log_previous.txt` is the one before |
| `build.log` | The last build |

They hold no game files. They do name the folders on your drive, so look through them if those names are private. **Never attach game files,
`romfs` or `exefs` folders, or the built game.**

## Windows PC

The PC side is for people who want to try the Direct3D 12 renderer on Windows. It gets less attention than the Xbox side: the newest PC release
is older than the Xbox ones.

**You need** Windows 10 or 11 x64, your own dump of the game as a `.nup` file, about 10 GB free, 12 GB of RAM (16 GB is better), and a
graphics card with current drivers. Direct3D 12 needs waves of at least 32 lanes, and the PC guide asks for shader model 6.6.

1. Put the files of the newest `pc-v*` release in one folder.
2. Build a game folder from your `.nup`, in a terminal in that folder:

   ```powershell
   .\longshot-builder.exe build --profile profile --game "D:\path\to\your.nup"
   ```

3. Start `Play.bat`. It starts with Direct3D 12 and falls back to Vulkan when that cannot start. `Play.bat vulkan` or `Play.bat d3d12`
   chooses one.

Leave the `.nup` where it is: the game keeps reading its data from it. `Play.bat` also sets a low-memory profile (128 MB of textures, a
5,000 MB cap on the memory held in RAM); open the file to change it. Everything else is in the [PC guide](docs/install-pc.md).

On Linux, build from source and use Vulkan. Direct3D 12 is for Windows and Xbox.

## How it works

```
your romfs + exefs ──> longshot-builder ──> longshot_game.dll ──> the YeetShot app loads it
                       (ARM code to C,       (stays on your        │
                        C to x86-64)          drive)               ├─ host: files, sound, controller, memory
                                                                   └─ longshot_d3d12.dll: draws the picture
```

1. **The package holds no game.** It carries the launcher, the renderer, and the tools that build the game: `longshot-builder`, a C
   compiler (llvm-mingw) and Python.
2. **The builder** translates the game's ARM code to C, compiles it for the console's processor, and links it into `longshot_game.dll`, which
   stays on your drive.
3. **The loader** maps that file into the app, since Windows does not load a DLL from a USB drive into a store-style app.
4. **The host** stands in for the original console's system: files, saves, sound, controllers, threads and memory.
5. **The renderer** replays the game's graphics commands on Direct3D 12. It translates the game's shaders on the console, through Eden's
   recompiler and Mesa's `spirv_to_dxil`.

The console's Direct3D 12 is narrower than a PC's: shader model 6.4, no 16-bit arithmetic in shaders, and no way for the GPU to use the
game's memory in place. Much of this fork is about living within that and within 5 GB. The details are in the
[Xbox developer page](xbox/README.md) and in [Direct3D 12: memory and visibility](docs/d3d12-memory-and-visibility.md).

### What YeetShot adds to Longshot

- the Xbox app, its loader, and the host layer for it,
- building the game on the console,
- the console's side of the Direct3D 12 renderer, which was [first written by nyannoying](#credits) for Longshot,
- the ROMFS and model optimisers,
- the memory controls for small machines.

The recompiler, the Vulkan renderer, the mods and the in-game menu are Longshot's and Hookshot's.

## What is in this repository

| Folder | What it is |
|---|---|
| [`xbox/app`](xbox/app) | The launcher: its page, the build and update rows, saves, settings |
| [`xbox/loader`](xbox/loader) | Loads the built game into the app |
| [`xbox/probe`](xbox/probe) | A separate small app that measures what a console gives an app |
| [`host`](host), [`host/uwp`](host/uwp) | The original console's system calls, and their Xbox side |
| [`gpu/d3d12`](gpu/d3d12), [`gpu/vk`](gpu/vk) | The Direct3D 12 and Vulkan renderers |
| [`builder`](builder) | `longshot-builder`, in Rust |
| [`game`](game) | The game's Rust side, and the system mods with its menu ([`game/mods`](game/mods)) |
| [`scripts/romfs-optimise`](scripts/romfs-optimise), [`scripts/model-optimise`](scripts/model-optimise) | What Optimise ROMFS runs. Both also work on a PC |
| [`tests`](tests) | The checks. They need no game files |
| [`docs`](docs) | [For players](docs/user), [for mod makers](docs/modding), [for developers](docs/dev/README.md) |
| [`.github/workflows`](.github/workflows) | The builds of the releases |

## Building from source

**The Xbox package.** The simplest way is GitHub: the [Xbox release workflow](.github/workflows/release.yml), run by hand, builds and tests
everything and leaves `Longshot-xbox-test` with the package in it. It takes about 20 minutes and releases nothing.

On a PC you need Visual Studio 2022 with the x64 C++ tools, the Windows SDK 10.0.26100, Python 3.14 and llvm-mingw. Build the renderer
first:

```powershell
$env:LONGSHOT_DIRECTX_HEADERS = "<Microsoft DirectX-Headers folder>"
python -I gpu/d3d12/build.py --out xbox/out/renderer-d3d12 --mingw <llvm-mingw> --cpm <CPM packages>
```

Then pack the app:

```powershell
powershell -ExecutionPolicy Bypass -File xbox\app\build.ps1 -RendererD3D12 xbox\out\renderer-d3d12\longshot_d3d12.dll
```

The workflow file shows how each of those folders is fetched. `-NoTools` makes a small package that cannot build the game on the console.

**The launcher's tests** need only a C++ compiler:

```powershell
powershell -ExecutionPolicy Bypass -File xbox\app\test\run.ps1
```

**The PC game** is built Longshot's way: [set up](docs/dev/setup.md), then [the daily loop](docs/dev/developing.md).

**Releases** are made by pushing a tag: `xbox-v*` for the Xbox, with the version in the first line of [`xbox/RELEASE.md`](xbox/RELEASE.md), and
`pc-v*` for the PC.

## Support YeetShot

YeetShot is free. If you like the work, you can leave a tip: **[Support YeetShot on Ko-fi](https://ko-fi.com/yeetbot159)**. It buys no
extra downloads or features.

## Discord

The project is talked about in the channel **#dev-dx12** of the [Magic Bean Discord](https://discord.gg/magicbean): join the server, then
open that channel. It is the server of the team behind Longshot, so follow its rules, and share no game files there. A problem you want
fixed still needs [an issue](#reporting-a-problem), where it does not get lost.

## Contributing

Reports from real consoles are what this port needs most, also when something works. Say which console, which version, how far you
got, and add the [logs](#reporting-a-problem).

Code for the Xbox app, the Direct3D 12 renderer, the optimisers and the PC release belongs in
[this repository](https://github.com/Yeetbot159/Yeetshot/pulls). Changes to the recompiler, the Vulkan renderer or the game itself belong
in [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot).

The one rule without exceptions: **no game files, keys, `romfs` or `exefs` folders, `.nup` files or anything made from them** leave your
PC or console. [CONTRIBUTING.md](CONTRIBUTING.md) and the [developer docs](docs/dev/README.md) say how a change is built and checked.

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
- **[brushesm](https://github.com/brushesm)**: some 25 pull requests for the console's Direct3D 12 renderer and its checks: occlusion
  culling, the game's indirect draws, clears and copies as the game asks for them, ground tiles kept in the game's memory, texture
  packs, the mods' output effects, the trigger motors' rumble, sharper textures with the upscalers, and the checks on GitHub.
- **[disgustingusting-web](https://github.com/disgustingusting-web/BloodShot)** (BloodShot, a fork of YeetShot): tests and logs from a
  Series S, and the release workflows' guard for forks.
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
