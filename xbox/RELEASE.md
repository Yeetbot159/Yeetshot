# Longshot Xbox Series S D3D12 (v4.0.38.0) — console link runs the linker directly

## Console linker `0x20474343` (the 4.0.37 log stack)
- 4.0.37 redirected the link's stdout/stderr to a file, but the log stack was
  unchanged: `ld.lld.exe` -> `libc++.dll!__write_to_windows_console` ->
  `__throw_system_error`. The clang driver's spawned `ld.lld` was still writing
  its diagnostics to the console path.
- The Windows link now runs the exact `ld.lld` command from `clang -###`
  directly (as a response file, since the full command exceeds the Windows
  command-line limit), with its stdout/stderr on `<output>.link.out`. The
  full 623-unit link succeeds on this PC with the packaged app tools, the
  Series S caps (`3.0 GB` limit, `1.5 GB` reserve), and the 4.0.35 temp path.

## Kept from 4.0.34 / 4.0.35 / 4.0.36
- Packaged encoded `libc%2B%2B.dll.a` link fix.
- `TMP`/`TEMP` set to the build work folder for the link.
- numpy `.libs` DLLs beside `python.exe`, no delvewheel directory call.
- BFRES optimiser runs in-process on the console (`LONGSHOT_CONSOLE`).
- Old non-selected `romfs-optimised*` copies are removed when space is short.
- Windows link no longer passes `/threads`; Linux keeps its `--threads` count.

## 4.0.33 trigger fix kept
- Actor 300 / ActorInstanceHeap 220. Market trigger and Kokiri house-exit cutscene
  verified; the Kokiri forest-exit cutscene remains unverified.

## 5 GB status (not met)
- Full-function 300/220 with full RBake remains **5,520 MB** steady Market in the lean
  test profile. The 5 GB / 5,024 MB target remains open.
- The experimental `actor-stream` user mod is not included (it despawned the Market
  gate guard/door trigger; disabled).

# Longshot Xbox Series S D3D12 (v4.0.37.0) — console linker output fix

## Console linker `0x20474343` root cause and fix
- 4.0.36's removal of `/threads:1` did not stop the crash. The new stack shows
  `ld.lld.exe` -> `libc++.dll!std::__1::__write_to_windows_console` ->
  `std::__1::__throw_system_error`, with `Exception Code: 0x20474343`.
- The linker throws while writing its diagnostics to the console under the Xbox
  app. The link runner now sends the linker's stdout/stderr to
  `<output>.link.out` in the build folder, reads it back for the link log, and
  removes the file. This keeps the linker off the console/pipe path.
- With that change the full 623-unit object set links successfully on this PC
  with the packaged app tools, the Series S caps (`3.0 GB` limit, `1.5 GB`
  reserve), and the 4.0.35 temp path.

## Kept from 4.0.34 / 4.0.35 / 4.0.36
- Packaged encoded `libc%2B%2B.dll.a` link fix.
- `TMP`/`TEMP` set to the build work folder for the link.
- numpy `.libs` DLLs beside `python.exe`, no delvewheel directory call.
- BFRES optimiser runs in-process on the console (`LONGSHOT_CONSOLE`).
- Old non-selected `romfs-optimised*` copies are removed when space is short.
- Windows link no longer passes `/threads`; Linux keeps its `--threads` count.

## 4.0.33 trigger fix kept
- Actor 300 / ActorInstanceHeap 220. Market trigger and Kokiri house-exit cutscene
  verified; the Kokiri forest-exit cutscene remains unverified.

## 5 GB status (not met)
- Full-function 300/220 with full RBake remains **5,520 MB** steady Market in the lean
  test profile. The 5 GB / 5,024 MB target remains open.
- The experimental `actor-stream` user mod is not included (it despawned the Market
  gate guard/door trigger; disabled).

# Longshot Xbox Series S D3D12 (v4.0.36.0) — console linker crash fix

## Console linker `0x20474343` fixed
- After 4.0.35 removed the `-lc++` and temp-file failures, the console link reached the
  linker and crashed with `clang-23: error: linker command failed with exit code
  541541187` / `Exception Code: 0x20474343`. That is llvm-mingw's code for an uncaught
  C++ exception out of the linker.
- The console command carried `-Xlink=/threads:1` (the Series S one-job link). The same
  full link on the PC succeeded, and with the explicit `/threads` flag removed the
  pc-hosted console link succeeds with the Series S caps and the 4.0.35 temp path. The
  Windows link no longer passes `/threads`; Linux keeps its `--threads` count.
- 4.0.36's builder carries that change and its launcher carries the 4.0.35 `TMP`/`TEMP`
  work-folder fix.

## Kept from 4.0.34 / 4.0.35
- The packaged encoded `libc%2B%2B.dll.a` link fix.
- numpy `.libs` DLLs beside `python.exe`, no delvewheel directory call.
- BFRES optimiser runs in-process on the console (`LONGSHOT_CONSOLE`).
- Old non-selected `romfs-optimised*` copies are removed when space is short.

## 4.0.33 trigger fix kept
- Actor 300 / ActorInstanceHeap 220. Market trigger and Kokiri house-exit cutscene
  verified; the Kokiri forest-exit cutscene remains unverified.

## 5 GB status (not met)
- Full-function 300/220 with full RBake remains **5,520 MB** steady Market in the lean
  test profile. The 5 GB / 5,024 MB target remains open.
- The experimental `actor-stream` user mod is not included (it despawned the Market
  gate guard/door trigger; disabled).

# Longshot Xbox Series S D3D12 (v4.0.35.0) — link temporary-file fix

## Console link temp fix (the next tester failure after 4.0.34)
- 4.0.34 removed the `-lc++` failure; a full 623-unit console/clone build then reached
  the link and failed with `clang-23: error: unable to make temporary file: Permission
  denied`. The compile had succeeded; only the link driver could not make its temp file
  in the app's temp path.
- Re-linking the same objects with `TMP`/`TEMP` pointed at the build's own work folder
  succeeds, with the Series S memory caps restored (`3.0 GB` limit, `1.5 GB` reserve).
  It is the temp path, not the memory limit.
- The launcher now sets `TMP`/`TEMP` for the builder to `<work>\tmp` and creates it.
  The 4.0.35 package contains that launcher change.

## Kept from 4.0.34
- The packaged encoded `libc%2B%2B.dll.a` link fix.
- numpy `.libs` DLLs beside `python.exe`, no delvewheel directory call.
- BFRES optimiser runs in-process on the console (`LONGSHOT_CONSOLE`).
- Old non-selected `romfs-optimised*` copies are removed when space is short.

## 4.0.33 trigger fix kept
- Actor 300 / ActorInstanceHeap 220. Market trigger and Kokiri house-exit cutscene
  verified; the Kokiri forest-exit cutscene remains unverified.

## 5 GB status (not met)
- Full-function 300/220 with full RBake remains **5,520 MB** steady Market in the lean
  test profile. The 5 GB / 5,024 MB target remains open.
- The experimental `actor-stream` user mod is not included (it despawned the Market
  gate guard/door trigger; disabled).

# Longshot Xbox Series S D3D12 (v4.0.34.0) — console Build and ROMFS optimiser fixes

## Console Build fixed (the 4.0.32 tester logs)
- The game compiled but the link failed with `lld: error: unable to find library -lc++`.
  The app package's llvm-mingw carries `libc%2B%2B.dll.a` / `libc%2B%2B.a` because
  makeappx encodes `+` in MSIX file names, while the builder linked `-lc++`.
  4.0.34's builder links the packaged import library by its actual file name.
- This is the only change to the console builder; its game source is the 4.0.33
  source (4.0.33.0, source c3f70236749f694c), packed with the 4.0.33 pack.

## ROMFS optimisers fixed
- numpy's delvewheel patch called `os.add_dll_directory` on the packaged
  `numpy.libs` path, which the console rejects with `WinError 87`. 4.0.34 puts
  the `numpy.libs` DLLs beside `python.exe` and removes that call, so the BNTX
  downscaler runs.
- The BFRES model optimiser's `multiprocessing.Pool` failed with
  `PermissionError (WinError 5)` in the console's AppContainer. 4.0.34 runs it
  in-process via `LONGSHOT_CONSOLE`; no named pipes are used.
- When the drive is short, the launcher now removes old `romfs-optimised*`
  copies that are not the selected source before copying the new one (the
  testers' 26,045 MB needed / 13,822 MB free error). The selected source is
  never removed.

## 4.0.33 trigger fix kept
- Actor 300 / ActorInstanceHeap 220. The Market -> Hyrule Field transition
  fires and the Kokiri house-exit cutscene `Dm_Kokiri_0050` triggers and
  completes. The Kokiri forest-exit cutscene is still not verified.

## 5 GB status (not met)
- The testers' builds could not be tested at all while the link and the ROMFS
  optimisers were failing; those are fixed in 4.0.34.
- Full-function 300/220 with full RBake remains **5,520 MB** steady Market in
  the lean test profile. The 5 GB / 5,024 MB target remains open.
- The experimental `actor-stream` user mod is not part of this release. It ran
  at Market but despawned the Market gate guard/door trigger; it is disabled.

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
