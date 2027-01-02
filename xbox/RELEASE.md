# YeetShot Xbox Series S and X D3D12 (v4.5.2.0) - The launcher in your language, and a What's new tab

> **The only official website is [yeetshot.com](https://yeetshot.com), and the only official documentation is
> [docs.yeetshot.com](https://docs.yeetshot.com).** YeetShot's downloads are the releases of this GitHub repository. No other site is ours.

An experimental build. **No console has confirmed what is new here yet**: it was tested on a PC only, without the game. If something goes wrong, the last section says what to
send. Everything in [4.5.1](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.5.1) is in it.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab. Coming from 4.4.0 or older, **run Precompile once more** after it.

## The launcher
- **In your language:** German, Spanish, French, Italian, Polish and Brazilian Portuguese, beside English. At first it follows the console; **Launcher language** on the Advanced tab changes it.
  Most messages of a build, and the log files, stay English, so that a report can be read. An AI translated it: tell us what sounds wrong.
- **What's new,** a fourth tab: what each version brought and fixed.

## Precompile
- **More made before you play:** about one in ten of the pipelines players shared was skipped, because its shader was never made ready. That is fixed. So **run Precompile once** after this update: what your console has made stays.
- **Less for nothing:** it no longer makes shaders the game never uses. The first long run should get shorter, by about a quarter of its shader part as we reckon; nobody has measured it on a console.

## While you play
- **Less work for each picture:** the renderer asks Windows what memory is in use far less often, and finds the game's data without waiting for a lock each time. The log of a Series X showed both costing time all along.
- **Shadow maps:** one that keeps changing its size no longer needs new memory each time. Some found no room when the memory was nearly full.

## For the next versions
- **Recording in the game:** nobody knows yet whether the Xbox lets an app record video. YeetShot now asks the console and writes the answer into `launcher.log`, in the line that begins with
  `recording:`. Paste it in a comment if you like: it says whether we can build it.
- **The slow shaders:** the log now names the shaders that take your console longest, and their size.

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "no room for", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
