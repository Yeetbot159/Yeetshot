# YeetShot Xbox Series S and X D3D12 (v4.3.1.0) - Less work for the processor in Hyrule Field

> **The only official website is [yeetshot.com](https://yeetshot.com), and the only official documentation is
> [docs.yeetshot.com](https://docs.yeetshot.com).** YeetShot's downloads are the releases of this GitHub repository. No other site is ours.

An experimental build. **No console has confirmed what is new here yet**: it was tested on a PC only. If something goes wrong, the last section says what to
send. Everything in [4.3.0](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.3.0) is in it.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab. An update from 4.1.0 or later keeps the shaders your console has made.

## Hyrule Field at 5 to 12 pictures a second (issue 48)
On a Series S the game ran at about 30 pictures a second in Kokiri Forest, and at 5 to 12 in Hyrule Field. The log says the graphics processor had little to do
there. The main processor needed about 112 ms for each picture.
- **One block of the game's memory did not fit.** The console refuses to share the game's memory with the graphics processor, so YeetShot copies it. One block
  in Hyrule Field is 214 MB, and there was no room for a copy. YeetShot tried again several times a second, and meanwhile copied everything each object needs
  from that block over and over: 117 MB in every picture. **It now copies the parts that are really used, once**, and the rest when there is room.
- **Pipelines made ahead are kept.** To make room, YeetShot let go of pipelines it had made in advance, eight at a time, 32 times in that session. The memory in
  use hardly changed, and each had to be made again when it was needed. It now stops when that frees nothing.
- In that log these copies and tries took about 22 of the 112 ms. So expect some more pictures a second, not a smooth game: the rest of the work is still there,
  and the memory is still full.

## The question about shared memory is answered for the Series S (issues 44 and 48)
4.3.0's Precompile tried whether the game's memory can be shared in another way. On a Series S it can't: both ways end with `0x80070057`. So about 550 MB stay
there twice on it. A Series X has not answered yet: please send its log's lines with `shared memory:`.

## A button for the best settings
- **Graphics tab, first row: Recommended.** Press A and everything that costs speed or memory goes to what runs best: the 3D at 640x360, drawn up to a 1280x720
  picture, AMD FSR 1, no frame generation. Saves, folders, language, overlay and controls stay.
- **YeetShot now starts with these settings.** The 3D was at 854x480 before, so it is a little softer now. If you update, your Render resolution goes to
  50 % once. Change it in the game's menu if you like: that stays.
- It takes work off the graphics processor. Where the main processor is the limit, as in Hyrule Field, expect little from it.

## A white screen, and a sign in Lon Lon Ranch
- **One player's screen was all white in the game, on a Series S.** The title was fine and the logs show no error, so the cause is not known. **It is not fixed.**
  This build looks at a few points of the picture every other second. If they stay white, black or invalid, `longshot_log.txt` gets a line with
  `the picture is`, which says where it went wrong. If you see a white screen, wait about 10 seconds, then send that file.
- Until then, try this in the game's menu: Upscaler **Off**, Sharpness **0** and Anti-aliasing **Off**. Please say which of the three changes something.
- **Reading a sign in Lon Lon Ranch closes the game** for one player. No log of it has reached us, so the cause is not proven. **We found and fixed one that
  fits:** drawing text needs a little memory of its own. If the console refused it at that moment, because the memory was full, the game went on without it
  and closed at the next step. The console refuses for some tenths of a second at a time; the game now waits up to 5 seconds, as it already did elsewhere.
- **The same goes for** starting a thread, opening a file and the memory of YeetShot's own part of the game: one refusal could close the game.
- If a sign still closes the game, please send the newest file in `Longshot\crash_reports` and `longshot_log_previous.txt`, and say which language you play
  in and whether you used Optimise ROMFS.

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "no room for", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
