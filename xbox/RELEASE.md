# YeetShot Xbox Series S and X D3D12 (v4.2.1.0) - Bright spots and a lighter processor load

> **The only official website is [yeetshot.com](https://yeetshot.com), and the only official documentation is
> [docs.yeetshot.com](https://docs.yeetshot.com).** YeetShot's downloads are the releases of this GitHub repository. No other site is ours.

An experimental build. **No console has run what is new here yet.** It was tested on a PC only. If something goes wrong, the last section says what to send.
Everything in [4.2.0](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.2.0) is in it.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab. An update from 4.1.0 or later keeps the shaders your console has made.

## Very bright spots in the picture (issue 41)
A player on a Series S saw very bright spots. Some things are drawn while they read the very picture they are drawn into. On a console such a read can
return garbage. That player's log has about four of these in every picture, and far more while walking.
- **They now read a copy of the picture instead.** This is the likely cause, not a proven one. If you still see bright spots, please say where.

## Less work for the processor in every picture
YeetShot copies what the game writes to memory over to the graphics processor. On a Series S that took about 10 ms in every picture, and a picture has 16 ms
at 60 a second. Most of it looks like one question to the system, asked again for every small piece.
- **It is now asked once for all the pieces.** How much time this saves on a console is not known yet. The log now shows it.

## Saving pipelines did not work on one Series X (issue 42)
Since 4.2.0 Precompile tests whether your console can save its pipelines. A first Series X has tried, with a test build: its graphics driver gave up, and
YeetShot turned saving off by itself. **On such a console press Precompile each time you open YeetShot**, before you play. It then holds about 240 of the slowest
in memory, as before 4.2.0. Whether other consoles can save them is not known yet.

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "no room for", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
