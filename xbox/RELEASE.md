# YeetShot Xbox Series S and X D3D12 (v4.1.1.0) - When the memory runs out

An experimental build. **No player has confirmed on a console yet that Kokiri Forest shows and stays open, or that the fix below is enough.**
It comes from a player's report, and was tested on a PC. If something goes wrong, the last section says what to send.
Everything in [4.1.0](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.1.0) is in it: Precompile, the sharper picture, and AMD FSR 3.1.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab.

## YeetShot closing as a save loads (issue 33)
A Series X player's log of a test build ends with "out of memory" three times, and then YeetShot closed. In an earlier log of the same player
the game took about 2.6 GB for itself in Kokiri Forest, and the renderer with the shaders being made up to 2.7 GB more. The console allows 5.1 GB.
- **YeetShot waits for memory now.** The first time the console refused some, it closed at once, without a word in the log. It now gives back
  what it can and asks again, for up to 5 seconds. Shaders that are being made give theirs back in that time.
- **A shader is started only when there is room for it.** The parts that make shaders cannot go on when the console refuses them memory. YeetShot
  now asks for that room first. With none it waits, and tries that shader again later: what it draws is missing until then.
- **Waiting shaders take much less memory.** Each part of a shader that waited for its turn held 1.25 MB, however small it was. It now starts
  at 0.1 MB. With the 63 shaders that waited in that player's log, this is worth about 250 MB, by our count. Fewer are queued near the limit.
- **An update from 4.1.0 keeps your shaders.** Most updates make the console throw away the shaders it has made, so the first load after one
  takes the most memory. This one does not, from 4.1.0. From an older version, or from nightly 4.1.0.129, they are made once more.
- **The log says more when YeetShot closes by itself.** Some crashes ended it before a word was written. More of them now leave a last line in
  `longshot_log.txt` or `launcher.log`: what went wrong, and how much memory was in use. If the console itself ends YeetShot, there is
  still no such line.

- **The menu gives its memory back while you play.** YeetShot's menu and the game are one app, so the menu cannot close altogether. Its
  picture, fonts and graphics device now go a few seconds after the game's first picture, and come back when the menu is needed.
  `launcher.log` says how much memory was in use before and after.

**Precompile** helps here too: a shader that is made before you play takes no memory while your save loads.

## When the game crashes
- **YeetShot tells you.** A pop-up says that the game crashed, why as far as the logs show, and what you can try.
- **It opens again by itself where the console allows it.** Otherwise the pop-up waits for the next time you open YeetShot.
- **A crash report is saved** in the drive's `Longshot\crash_reports` folder: one text file with the last lines of both logs. The newest ten are
  kept. YeetShot sends it nowhere.

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
