# Longshot Xbox Series S D3D12 (v4.0.33.0) — Market trigger fix

## Market → Hyrule Field trigger regression fixed
- 4.0.32's Actor 256 / ActorInstanceHeap 96 stopped the Market → Hyrule Field
  transition. 4.0.33 restores **Actor 300 / ActorInstanceHeap 220**.
- 300/96 does not fire the Market trigger and 256/220 crashes at startup;
  300/220 is the minimum verified full-function pair.
- Verified with 300/220: the Market → Hyrule Field transition fires with the full
  actor set, and the Kokiri house-exit cutscene `Dm_Kokiri_0050` triggers and
  completes.
- The Kokiri forest-exit / Hyrule Field leaving cutscene was **not verified** in
  the local harness; the new bridge run could not get past the Save/Continue
  list. It is covered by the same actor-heap fix but has not been confirmed.

## 5 GB status (not met)
- The 4.0.32 figure of 5,149 MB on the standard p46-market save was measured
  with the trigger-broken 256/96 values. It was not a full-function measurement.
- Full-function 300/220 with full RBake measures **5,520 MB** steady Market in
  the lean test profile (4% above 5,149). The app's default profile is heavier
  than that lean profile.
- This release does **not** claim below 5 GB or the 5,024 MB dev-mode ceiling.
  The 5 GB target remains open.
- RBake lightmaps remain full in this release. A tested base RBake downscale
  (Market 5,506 MB steady, 5,491 MB transition) is not enabled because the
  reported save-load regression with downscaled RBake is not resolved.

## Builder
- The packaged no-UI builder is unchanged from 4.0.32: the headless
  `longshot-builder.exe` with the 4.0.31 missing-DLL Build-row fix.
- Packaged builder SHA-256: `de79c6ba77415554d91b0779bd0dea1901ea144d51afafdaec7211b51c5aaa3f`.

## Package
- `Longshot.msix` v4.0.33.0 + `LongshotXbox.cer`.
- Branch `xbox-series-5gb`; tag `v4.0.33.0-xbox-5gb`.
- Previous release: `v4.0.32.0-xbox-5gb` (still available, but it has the
  256/96 Market trigger regression).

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
