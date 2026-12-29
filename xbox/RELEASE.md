# YeetShot Xbox Series S and X D3D12 (v4.1.0.0) - the picture stays

An experimental test build. **Not run on a console yet.** Everything in [4.0.46](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.0.46) is in it, so its notes say what else is new.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, and your game if the Build storage is Internal.

## The black or frozen picture (issues 27 and 29)
- **No shader that large gets to the driver any more.** In the logs every compute shader up to 100 KB was done within 6 seconds, and those of
  180 KB and more took up to five minutes or stopped the driver, which is the black or frozen picture. One over 160 KB is now left out from
  the first start, and the log names it. None should be that large any more: 4.0.46 made the ones that failed about ten times smaller, so the
  picture should keep its details.
- **A shader that stops the graphics driver is left out at the next start.** Two logs of a Series S on 4.0.45.93 show it: the picture stood
  still for six minutes, and then the driver stopped as it made the same shader, at each start. 4.0.46 makes that shader much smaller, so it
  should not happen any more. If another one does it, the log names it and the next start goes past it; something may be missing from the picture.

## Other fixes
- **No more advice for a PC on the console** (issue 24): every start told you to close other programs and to add swap, which nobody can do on
  an Xbox. This one is in the game, not in the launcher: press **Update** on the Play tab to get it. The game plays the same without it.
- **Near the memory limit the renderer does less for nothing.** A copy of the game's memory that there was no room for was tried again at
  every draw, 210,000 times in one log. Now it waits a tenth of a second between two tries.
- **The Xbox's button icons after Optimise ROMFS.** It made the pictures of the controller smaller, and the build then kept the game's own
  icons for every button. They keep their size now, about 7 MB. To get the icons, run **Optimise ROMFS** again and then **Update**; the game
  plays the same without it.
- **The name is YeetShot** in the launcher, the game's menu and its overlay, in all languages. The `Longshot` folder on your drive and
  `Longshot.msix` keep their names, so that your game, your saves and the updater still work.
- **The renderer:** the small culling shaders of 4.0.46 are no longer told about a search they do not have. It made no difference on the
  consoles seen so far.
- **Memory:** near the console's limit, a shader the console cannot finish no longer gets a new worker beside it, unless every worker is stuck.
- **Optimise ROMFS:** a stray file with a name in, say, Japanese in the ROMFS's `System\Resource` folder no longer stops it with an error.

## If the picture still freezes
Send `longshot_log.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with "standing still", "a worker has made
one thing for", "is not made after" and "device lost", and the last 30 lines with "d3d12".
