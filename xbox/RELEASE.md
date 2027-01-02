# YeetShot Xbox Series S and X D3D12 (v4.5.3.0) - Nightlies update to nightlies

> **The only official website is [yeetshot.com](https://yeetshot.com), and the only official documentation is
> [docs.yeetshot.com](https://docs.yeetshot.com).** YeetShot's downloads are the releases of this GitHub repository. No other site is ours.

An experimental build. **No console has confirmed what is new here yet**: it was tested on a PC only, without the game. If something goes wrong, the last section says what to
send. Everything in [4.5.2](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.5.2) is in it.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab. Coming from 4.5.1 or older, **run Precompile once more** after it.

## The launcher
- **Update on a nightly now looks for the newest nightly,** and its code to scan downloads that one. It always told of the newest stable version. A stable version looks for the newest stable, as before.
  To change from one to the other, install that one's `Longshot.msix` over yours.

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "no room for", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
