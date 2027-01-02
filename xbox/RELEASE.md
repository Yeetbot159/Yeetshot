# YeetShot Xbox Series S and X D3D12 (v4.5.1.0) - The build's last step no longer stands still, and a quicker Precompile

> **The only official website is [yeetshot.com](https://yeetshot.com), and the only official documentation is
> [docs.yeetshot.com](https://docs.yeetshot.com).** YeetShot's downloads are the releases of this GitHub repository. No other site is ours.

An experimental build. **No console has confirmed what is new here yet**: it was tested on a PC only, without the game. If something goes wrong, the last section says what to
send. Everything in [4.5.0](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.5.0) is in it: the fixes for white ground, black flashes and things that do not load.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab. Coming from 4.4.0 or older, **run Precompile once more** after it (Advanced tab).

## Build and Update: the linker
The linker is the program that joins the compiled game into one file, the last long step of Build and Update.
- **It should no longer stand still for good.** On a Series X it did so seven times in a row, and each time the player had to close YeetShot and build again. We think it waited
  inside the system for the drive to take the finished game. Now YeetShot writes that file itself, piece by piece, and the linker never waits for the drive.
- **If it does stand still, you need not do anything:** after about two minutes it is stopped and the next one starts by itself, in another way. Before, this could take 20 minutes.
  The screen says so, and how much of the game is written.
- **A file it could not open no longer costs you the whole build:** once it left out a part of the game without saying so, and YeetShot then compiled all 623 files again, for over an hour.
  Now it sees that, waits a moment and only joins them again.

## Precompile
- **It should be much quicker:** about 40 shaders take the console one to four minutes each, and everything else waited for them. In two players' logs that was three quarters of the
  longest step. Now the others go on meanwhile. We expect some 15 to 20 minutes where it took 45, but have not measured it on a console: tell us how long yours took.

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "no room for", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
