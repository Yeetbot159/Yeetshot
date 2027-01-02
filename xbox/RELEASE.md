# YeetShot Xbox Series S and X D3D12 (v4.5.3.0) - Talking no longer closes the game

> **The only official website is [yeetshot.com](https://yeetshot.com), and the only official documentation is
> [docs.yeetshot.com](https://docs.yeetshot.com).** YeetShot's downloads are the releases of this GitHub repository. No other site is ours.

An experimental build. **No console has confirmed what is new here yet**: it was tested on a PC only, without the game. If something goes wrong, the last section says what to
send. Everything in [4.5.2](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.5.2) is in it.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab: **the fix for the conversations is in the game itself, and only Update (or Build) puts it there.** It then makes the shaders and pipelines too: let it finish.

## Fixes
- **The game should no longer close while you talk,** above all to the princess in the castle ([issue 90](https://github.com/Yeetbot159/Yeetshot/issues/90)). Optimise ROMFS had made the
  memory for the textures the game makes while it runs too small (112 MB in place of 305). In the crash reports it is full to the last byte when such a scene asks for one more texture. The game gives it its
  whole size again, also with a ROMFS you optimised before: you need not make the copy again.

- **A step of the picture that YeetShot left out on the Xbox is drawn now.** In five of every six pictures the game draws something that only writes into memory, and not to the screen. The PC version
  does it, this one dropped it. What you will see of it is not known yet: before and after pictures of the same place help.
- **28 more shared pipelines** from a Series S.
- **Characters leave less of a trail with AMD FSR 3.1** and with frame generation: they have their own motion now, as on a PC. If the frame rate falls in a town, take AMD FSR 1 and tell us.
- **HDR, off until you turn it on** (Insert menu, HDR: Expanded), for an HDR TV. Nobody has seen it on one yet.
- **More of what mods draw shows on the Xbox:** things in the 3D world, and screen effects such as sepia. A mod's screenshot has the effects in it. Thanks to brushesm for these four.

## New: record your game
**Record gameplay** (Insert menu, Gameplay tab) makes a video with sound, 1280x720 at 30 pictures a second, until you switch it off. REC in the corner shows that it runs and is not in the video.
The videos are in `Longshot\videos` on your drive, about 1 GB for 16 minutes. The row comes with **Update**. It costs some memory, so it does not begin while the game has nearly none left.
No console has tried it yet: if there is no video, send `launcher.log`.

## The launcher
- **Play asks first when another version built your game:** press Update. Such an old game in a new YeetShot could close as a save loaded, as if the save were broken
  ([issue 89](https://github.com/Yeetbot159/Yeetshot/issues/89)). Press Play twice to start it all the same.
- **Build and Update now end with Precompile,** so that nobody plays without it, and its own row is gone. Press Update again after you have played: it learns from what you saw. A twice stops it, and
  what is made is kept.
- **Recompile pipelines** (Advanced tab) throws the saved pipelines away and makes them again, for a picture that stays wrong after an update.
- **Warm up** is there, under Play, only while your console has no pipelines saved. An Xbox Series cannot keep them, its driver fails at it: press Warm up before Play there. It makes what you have
  met in play first and the rest last, and the page says when only the rest is missing: then A twice, and Play.
- **What's new is in the launcher's language too.**
- **Update on a nightly now looks for the newest nightly,** and its code to scan downloads that one. It always told of the newest stable version. A stable version looks for the newest stable, as before.
  To change from one to the other, install that one's `Longshot.msix` over yours.

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "no room for", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
