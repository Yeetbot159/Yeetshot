# Installing the game on Xbox Series S

This release is the **Longshot for Xbox** app (`Longshot.msix`). It builds the game **on the console,
from your own copy of the game** — the app ships no game files.

You need:

- an Xbox Series S in **Developer Mode** (the Microsoft Partner Center "Dev Mode Activation" app),
- the release's `Longshot.msix` and `LongshotXbox.cer`,
- your own copy of the game: the `.nup` for program `0400486024DEC000`, update `v131072`, build
  `e0f3ccfa` (the same files the PC build reads),
- a USB drive (formatted NTFS) for the game files.

## 1. Install the app

1. Put the Xbox in Developer Mode (open the **Dev Mode Activation** app and follow it).
2. Copy `Longshot.msix` and `LongshotXbox.cer` to the console (USB drive or the Device Portal).
3. Install the certificate `LongshotXbox.cer` (double-tap it → install to **Local Machine**).
4. Install `Longshot.msix` (open it, or `Add-AppxPackage Longshot.msix` in a shell).

## 2. Put the game files where the app reads them

1. On the USB drive, put the game `.nup` (the app reads the game from your own copy — keep it
   where you got it if you use the same drive).
2. Plug the USB drive into the console and grant the app access when it asks.

## 3. Build and play

1. Launch **Longshot** from the console's apps.
2. Point it at the game `.nup` and start the build. The first build takes a while; it recompiles the
   game's code on the console (this is what needs the memory fix in `xbox-lift-fix/`).
3. When the build finishes the game launches. Your saves stay on the console.

## 4. Update

The app looks for a newer launcher on GitHub when it starts, and when you press A on **Update** (Play tab).

1. When one is out, **Update** shows a code to scan with a phone and the steps: download `Longshot.msix` on a phone or PC, then add it
   in the console's Device Portal. The app cannot install it by itself. Do not uninstall the old one first: that deletes its settings
   and saves, and your game when **Build storage** is internal.
2. Open the app and press A on **Update** again. When your game is a finished one from an older version, it is built again from the
   files compiled before: only what changed is compiled. The game you have stays until the new one is done.

**Update** does not start a first build, or go on with one that did not finish: press **Build** for that.

### If something goes wrong

The app keeps its logs in the `Longshot` folder of the drive the game is on:

- `launcher.log`: the app's own, with its version, the console, the time, and the lines that say why there is no picture
  (`launcher_previous.log`: an older, long one);
- `longshot_log.txt`: the game's, from its last start (`longshot_log_previous.txt`: the start before);
- `build.log`: the build's.

With **Build storage** on internal, the game's log is in the `Longshot` folder of the app's own storage instead. When the game has
sound and no picture, leave it running for a minute before you close it: `launcher.log` then says how far it got. None of the three
holds game files.

> If the build stops with `MemoryError` in `lift.py`, the app package is missing the
> `xbox-lift-fix/a64_lift.py` patch — see that folder's README.

You must use your own copy of the game; the app and this release contain no game files, keys or
executables. Never share the generated files the build creates.
