# Installing Longshot on a PC (game files, ROMFS, ExeFS, .nup)

How to get a working PC run of Longshot from **your own** copy of the game. This page is the
release's install guide: a Longshot release carries the **builder only** (a self-contained program).
**No release ever carries game files, keys, ROMFS, ExeFS, `.nup` or a built game** — you supply
those from your own dump, and they must never be committed or uploaded anywhere.

## What you need

- A PC running Windows x64 with a compatible Direct3D 12 or Vulkan GPU, or Linux x64 with a Vulkan GPU.
  Windows starts Direct3D 12 first and falls back to Vulkan if it cannot start. Direct3D 12 needs shader model 6.6
  and waves of at least 32 lanes; Vulkan also requires a compatible driver and GPU.
- **Your own dumped copy of the game** as a `.nup` file. The file is the player's own dump; Longshot
  does not download, decrypt or provide it.
- The Longshot release program for your platform (`longshot-builder-<tag>-<platform>.exe`, a single
  self-contained program) or a build of this checkout.

## Step 1 — the .nup

The `.nup` is the input. Keep it where it is: the game folders read their ROMFS from it, so do not
move or delete it after building. `*.nup` is gitignored here for that reason.

## Step 2 — build the game folder from the .nup

```
longshot-builder build --profile <profile-dir> --game <your-file.nup>
```

`--profile` names the profile whose `profile.json` holds the game folder the build writes. Add
`--prepare-shaders on` to precompile Vulkan shaders (slower first run, fewer hitches later) and
`--compile-shaders most` for the default coverage. The Direct3D 12 backend does not support this headless preparation;
it compiles shaders during play.

The build writes a **game folder** containing the recompiled game program, the game's data, and the
profile's settings. That folder is **derived from your game** and is gitignored (`*.exe`, `romfs/`,
`exefs/`): never commit or upload it.

To check a game folder is intact: `longshot-builder verify --profile <profile-dir>` (add `--repair`
to put back files the build wrote).

## Step 3 — ROMFS and ExeFS

Longshot reads the game two ways:

- **From the `.nup`** — the build's game folder holds the decoded ROMFS, so a normal build needs no
  separate folders.
- **From extracted folders** — when the game's `ROMFS` and `ExeFS` are extracted to disk, the
  launcher finds them by scanning drives for:
  - `<drive>\Longshot\game\romfs`
  - `<drive>\Longshot\game\ExeFS`

  On a console the player's USB drive is scanned; on a PC the fixed drives are scanned too. Point the
  launcher at the folder that holds these two directories. Keep your extracted `romfs/` and `exefs/`
  to yourself for the same reason as the `.nup`.

To extract ROMFS yourself for inspection: `longshot-builder extract-romfs --game <nup> --out <dir>`.
That produces game data — do not share the result.

## Step 4 — play

`longshot-builder play --profile <profile-dir>` builds the profile's game folder when it must, then
starts the game. On Windows the program is `Longshot.exe` in a version folder, or `Longshot`.

### Renderer choice

Windows starts the stock Direct3D 12 back end and falls back to Vulkan when it cannot start; a
Direct3D 12 adapter narrower than 32 lanes is such a case. The PC launcher scripts in
`scripts/pc` expose the choices as an optional first argument:

- `Play.bat` or `Play.bat d3d12`: the stock Direct3D 12 back end (the default);
- `Play.bat vulkan`: Vulkan (`RX_D3D12=0`);
- `Play.bat wave16`, or `Play-Wave16.bat`: the **separate experimental Direct3D 12 renderer for
  16-lane adapters**, selected with `RX_D3D12_WAVE16=1` (also
  `HOS_RENDERER=d3d12-wave16`). It is ignored on wider adapters, so normal wave-64 rendering is
  unchanged. It is still incomplete: see `docs/dev/d3d12-wave16.md`.

## Memory settings that matter

Pass switches with `--env NAME=VALUE` in this project's launcher tooling, or as environment
variables. Measured in-game on the market and Hyrule Field:

| switch | effect |
|---|---|
| `RX_D3D12=0` | Vulkan instead of the default Direct3D 12 back end (Windows; requires `longshot_vk.dll`) |
| `RX_D3D12_NO_INPLACE=1` | stops opening the game's GPU pools as D3D12 heaps: committed 14,279 → ~8,700 MB, at a large frame-rate cost (about 60 → 10 fps at the market) |
| `RX_D3D12_TEXTURE_BUDGET_MB=128` | holds sampled textures to 128 MB, evicting the unused longest (textures 1,610 → ~190 MB) |
| `RX_D3D12_MIRROR_MB=32` | caps the VRAM mirrors |
| `HOS_MEMORY_MB=9472` | the game's heap size; below this the game faults. 6,556 MB heap |
| `HOS_RES_SCALE=1.0` | render scale; lower shrinks the game's own render targets |
| `HOS_WS_CAP_MB=<MB>` | **hard working-set maximum** (Windows; this checkout's `host/ws_floor.h`): keeps at most that much resident and pages the rest. Room for best frame rate: 5,000 MB. Requires a build that includes it |

For the lowest resident RAM with a good frame rate, the measured combination was: no
`RX_D3D12_NO_INPLACE` (it costs ~50 fps), `RX_D3D12_TEXTURE_BUDGET_MB=128`,
`RX_D3D12_MIRROR_MB=32`, and a **5,000 MB working-set cap** — that measured **60 fps and 4,986 MB
resident** at the market.

## A launcher that does not update

Longshot's release channel is selected in the launcher's settings and updates are how a player moves
between versions. To run a fixed build and never update it, use the build directly:

```
longshot-builder play --profile <profile-dir>
```

Keep the program you installed and pass it as the game's executable (or set `LONGSHOT_BUILD` to it).
No release file changes in place — a fix is always the next version — so a build you keep starts the
same game every time.

## Rules that are not negotiable

- Game files, keys, ROMFS, ExeFS, `.nup`, builds and anything made from them stay on your PC. Do not
  commit, upload, post or attach them.
- A release carries the builder, its manifest and checksums only.
- A change that the game runs must have run in the game before its pull request opens.
