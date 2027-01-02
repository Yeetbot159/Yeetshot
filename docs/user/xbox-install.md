# Installing the game on Xbox Series X|S

The **YeetShot** app (`Longshot.msix`) builds the game **on the console, from your own copy of the game**. The app holds no game files.

You need:

- an Xbox Series X|S in **Developer Mode** (Microsoft's "Dev Mode Activation" app),
- the release's `Longshot.msix`, and a PC or phone in the same network as the console,
- the `romfs` and `exefs` folders of your own copy of the game: program `0400486024DEC000`, update `v131072`, build `e0f3ccfa`,
- a USB drive (NTFS) with these folders and about 5 GB free. With **Build storage** on internal, the console needs that room.

## 1. Install the app

1. In **Dev Home**, turn on **Remote Access**. It shows the address of the console's Device Portal (`https://<console ip>:11443`).
2. Open that address in the browser of your PC or phone. The browser warns about its certificate, which is the console's own.
3. Choose **Add**, then `Longshot.msix`, and start the installation. `LongshotXbox.cer` is for a Windows PC: players installed the app
   on the console without it.
4. In Dev Home select **YeetShot**, press View, choose **View details** and set **App type** to **Game**. As an App it gets about 1 GB of
   memory, too little for the game. The launcher says so when it is not set.

## 2. Put the game files on the drive

Put them in `Longshot\game\romfs` and `Longshot\game\exefs` on the USB drive. The app also finds other `romfs` and `exefs` folders near
the top of a drive. `exefs` must hold the file `main`.

## 3. Build and play

1. Start **YeetShot**. The ROMFS and ExeFS rows show the folders it found; left and right choose another.
2. Press A on **Build**. The first build takes 20 minutes to 2 hours. Keep YeetShot on the screen: the console pauses the build when you
   leave the app. A twice on Build stops it, and what is compiled is kept.
3. Press A on **Play**. The first start prepares the game's shaders and can take several minutes with only sound.

## 4. Update

The app looks for a newer launcher on GitHub when it starts, and when you press A on **Update** (Play tab). A stable version looks for the
newest stable, and a nightly for the newest nightly. To change from one to the other, install that one's `Longshot.msix` over yours.

1. When one is out, **Update** shows a code to scan with a phone and the steps: download `Longshot.msix` on a phone or PC, then add it
   in the console's Device Portal. The app cannot install it by itself. Do not uninstall the old one first: that deletes its settings,
   and your game when **Build storage** is internal.
2. Open the app and press A on **Update** again. When your game is a finished one from an older version, it is built again from the
   files compiled before: only what changed is compiled. The game you have stays until the new one is done.

**Update** does not start a first build, or go on with one that did not finish: press **Build** for that.

## Your saves

They are in the app's own storage. Each time the app starts, and when you press **Play**, it copies them to `Longshot\save-backups` on the
drive of your ROMFS folder when they have changed; the newest 15 copies stay. If the app has no saves, as after an uninstall, it puts the
newest copy back by itself.

### If something goes wrong

The app keeps its logs in the `Longshot` folder of the drive the game is on:

- `launcher.log`: the app's own, with its version, the console, the time, and the lines that say why there is no picture
  (`launcher_previous.log`: an older, long one);
- `longshot_log.txt`: the game's, from its last start (`longshot_log_previous.txt`: the start before);
- `build.log`: the build's; `build.previous.log`: that of the build before.

With **Build storage** on internal, the game's log is in the `Longshot` folder of the app's own storage instead. When the game has
sound and no picture, leave it running for a minute before you close it: `launcher.log` then says how far it got. None of the three
holds game files.

You must use your own copy of the game; the app and this release contain no game files, keys or
executables. Never share the generated files the build creates.
