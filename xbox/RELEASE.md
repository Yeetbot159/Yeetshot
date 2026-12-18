# YeetShot Xbox preview 0.2.47

This preview contains one game-free package, signed with the public certificate beside it:

- `Longshot.msix` carries the YeetShot launcher, the Xbox host layer, the **native Direct3D 12 back end**
  (`longshot_d3d12.dll`, including its Mesa `spirv_to_dxil.dll` and Windows `dxil.dll` signer), and the on-console
  build tools (CPython with zstandard, llvm-mingw, the `host/` and `third_party/` sources, the ROMFS texture-mip
  optimiser, the BFRES model optimiser, and `longshot-builder.exe`). This package does **not** carry Vulkan or Mesa
  Dozen.
- `LongshotXbox.cer` is the public certificate used to sign the package.

The package contains no game files or data derived from a game; the game module still comes from the player's own
dump. Remove the certificate from **Local Computer > Trusted People** in `certlm.msc` after testing if you no longer
want to trust packages signed by it.

## What changed

- **Optimise ROMFS is much more aggressive for the shared-memory target.** It now copies the selected ROMFS once and
  drops the top **three** texture mips (was one) and keeps the **3** highest-detail BFRES model LODs (was 5), still
  without vertex welding. On this PC, at 1080p with the Minimum preset and the same ROMFS, that took the 3-minute
  measurement from roughly **12.4–14.0 GB committed private / 3.6 GB GPU dedicated / 4.3–4.8 GB working set + VRAM**
  to roughly **10.7 GB / 2.6 GB / 3.2 GB**. The three mip drops make textures visibly softer; the lower LODs leave
  close-up models unchanged but add far-away triangles.
- **Tighter Direct3D 12 console low-memory profile.** The D3D12 play now also gets a 64 MB pipeline store, a 16 MB
  target pool, no bounce homes, a 2 MB bounce cap and no live bounces, alongside the existing 128 MB textures, 32 MB
  mirrors, 1 GB working-set cap / 900 MB trim, and the PC launcher's 9,472 MB guest-memory setting.
- **Direct3D 12 wave-16 compute renderer from PC v25.** The package carries the v25 renderer: the static 16-lane-safe
  bypass for 108 of 120 Market shaders, the compute rasteriser for the other 12, the Vulkan 1.1 SPIR-V shaders and the
  corrected depth/compute-resolve paths.
- The Xbox app's Optimise ROMFS row has a new full copy of the optimised result, so the ROMFS row can select it
  directly.

## Honest status and limits

**No Xbox Series S or Series X run has produced a verified frame yet.** Everything below is measured on the PC; the
Xbox path still needs a console run.

- **Series S shader model:** the Series S UWP Direct3D 12 probe reports **shader model 6.4** and mesh-shader tier 0.
  This Direct3D 12 back end currently **requires shader model 6.6** (64-bit atomics on storage buffers) and resource
  binding tier 3, so it is expected to refuse to draw on a Series S as it stands. Series X has not been probed.
- **Host memory import:** the same Series S probe returned `E_INVALIDARG` from both
  `OpenExistingHeapFromAddress` and `OpenExistingHeapFromAddress1`. Guest pools therefore cannot be opened in place
  on that device; this package has not been tested for what the D3D12 back end does there.
- **5 GB shared limit:** on the PC, the game's own guest heap needs about **6.5 GB** (`HOS_MEMORY_MB=9472`; setting
  9,216, 8,704 or 8,192 crashes during load), and at Market the game allocates about **5.4–5.6 GB of guest pools**
  even with the aggressive models and textures. The **working set + dedicated VRAM** figure is under 5 GB with the new
  profile, but **committed/private + GPU shared** is not 5 GB and cannot be brought there by renderer budgets alone;
  the game's own memory requirement is the floor. The 5 GB total (RAM+VRAM) target remains unmet.
- **No on-console build verified.** The package carries the builder and tools; a console build/run and a Series X
  probe still need to be done. The Vulkan/Dozen path (and the bounded no-BDA work from the `xbox-series-s` line) is not
  in this Direct3D 12-only package.

## Install

1. Open Device Portal (`https://<console ip>:11443`) > **Add** > `Longshot.msix`.
2. In Dev Home select **YeetShot**, press View, **View details**, and set **App type** to **Game** (an App gets about
   1 GB; a Game about 5 GB).
3. Put your own extracted `romfs` and `exefs` on a USB drive; the app finds `<drive>\Longshot\game\romfs` and
   `<drive>\Longshot\game\ExeFS`, or other layouts on removable storage.
4. **Optimise ROMFS** (optional but recommended for memory), select the resulting `romfs-optimised` folder and build
   or play a module built for the Xbox.
