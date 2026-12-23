# Longshot Xbox Series S <5 GB D3D12 (v4.0.32.0)

## RBake lightmaps stay full so saves load
- The ROMFS optimiser no longer downscales `Tex/RBake_*` lightmaps. The current game
  stops loading a save when they are downscaled. Full RBake lightmaps are kept; the
  BNTX/UI and five-mip texture passes remain.
- The app launcher and the ROMFS optimiser both leave RBake full.

## Gate-verified low-memory heap profile
- The Optimise ROMFS heap trim now uses (MB): TextureHeap 112,
  DynamicTextureAllocatorMem 112, AdditionalTexHeapForDevelop 16,
  ModelResourceMgrGpuHeap 12, Actor 256, ActorInstanceHeap 96, Graphics 680,
  GameTerrain 144, Physics 80, PhiveBackEnd 36, Sound 192, Program 124.
- Hyrule Field gate: teleport accepted, `play` in `HyruleField_Child` at 60.3 fps,
  with no ModelResource/Actor heap failures.
- Kokiri Forest: 4,694-4,845 MB. Kakariko Village: enters play. Pause/items menu:
  4,586 MB private. Market: 5,099 MB clean save, 5,104 MB vanilla save,
  5,149 MB standard p46-market save, 5,151 MB menu, 5,161 MB old 5gb save.

## 5 GB status
- The clean and vanilla Market saves are below 5.0 GiB (5,120 MB). The standard
  p46-market test save is 5,149 MB, 29 MB above that ceiling.
- Every further heap trim that would reach 5,120 MB either crashes at boot or
  stalls the Hyrule Field gate. Reducing the D3D12 renderer budgets increased
  memory (5,565 MB). The full-function floor is 5,149 MB on the standard save.
- This release ships the full-RBake, gate-verified configuration; it does not
  claim the standard test save is below the 5,120 MB ceiling.

## Builder
- Includes the no-UI on-console builder fix from 4.0.31: the packaged
  `longshot-builder.exe` is the headless build and imports no desktop-only DLLs.
- Fixes the `0xC0000135` "missing DLL" Build-row failure seen with 4.0.28's
  desktop-UI builder.
- Packaged builder SHA-256: `de79c6ba77415554d91b0779bd0dea1901ea144d51afafdaec7211b51c5aaa3f`.

## Package
- `Longshot.msix` v4.0.32.0 + `LongshotXbox.cer`.
- Branch `xbox-series-5gb`; tag `v4.0.32.0-xbox-5gb`.

## Install
1. Put the console in Developer Mode (the **Dev Mode Activation** app).
2. Install `LongshotXbox.cer` (double-tap -> **Local Machine**), then install
   `Longshot.msix`.
3. Put your own game `.nup` or extracted `romfs`/`exefs` on a USB drive, plug it
   in, and grant the app access when asked.
4. Launch **Longshot**, point it at the game, and start the build.
5. Optimise ROMFS (recommended for memory), select the resulting game folder, and
   build. The first build recompiles the game's code on the console and takes a
   while.

This release contains no game files, keys or executables, and never share the
files the build creates.
