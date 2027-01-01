# YeetShot Xbox Series S and X D3D12 (v4.4.0.0) - Faster Hyrule Field, shared pipelines, water and texture fixes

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

## Missing things and 5 second stops when the memory is full (issue 59)
A Series S player's logs from Hyrule Field showed two mistakes of ours. They are changed; no console has confirmed it yet.
- **Large shaders waited for ever.** Each was given 200 MB, whatever its size. With 13 MB too little for that, about 500 of them never had their turn in 40 minutes,
  and what they draw was missing. Now each is given room by its size, and the next one follows after 2 seconds, not 20.
- **Every new shader cost 5 seconds** once less than 64 MB was left, even the smallest. The picture stood still for up to 21 seconds. Small ones now
  wait only for the little memory they need.
- **What found no room was tried again and again**, about 1,600 times in every picture, and the memory was counted anew four times a second, some 50 ms each,
  while the game waited. YeetShot now tries again after a tenth of a second and leaves the counting to another thread. How many more pictures a second
  that gives is not known yet.
- The memory still gets full in Hyrule Field on a Series S, and the console can still close the game then. That is not solved.

## Share your pipelines, and Precompile makes them for everybody
The first time something new appears, the console has to make a pipeline for it. Until that is done the game stands still, or the thing is missing. Precompile
could only make those your own game had asked for before.
- **YeetShot now writes them into a file:** `pipelines_to_share.txt`, beside `launcher.log` in the `Longshot` folder of your drive. It is new each time you open
  YeetShot after playing, or when you press **Share pipelines** in the Advanced tab.
- **Attach that file to a comment in [issue 60](https://github.com/Yeetbot159/Yeetshot/issues/60).** The next nightly has it in it, and Precompile then
  makes those pipelines on every console, after your own. How many fit depends on the memory: up to about 250 MB of them.
- It holds only numbers: hashes of the game's shaders and the drawing settings around them. No game code, no saves, nothing about you.

## Warping water (issue 45)
Objects lit by lamps and fires look their textures up in a table of 64 places, of which the game fills 3 to 40. YeetShot read all of them, and the leftovers could
name the very picture that was being drawn, or its depth. The water is drawn that way too. It now reads only the places the game filled, as the PC version does.
**Whether that was the cause of the warping water is not known**: if you saw it, please say whether it is still there.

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
- **And for three things done in every picture:** the list of memory the game wrote, the entry for each list of draws, and a new texture, such as a sign's
  text. One refusal there closed the game too.
- If a sign still closes the game, please send the newest file in `Longshot\crash_reports` and `longshot_log_previous.txt`, and say which language you play
  in and whether you used Optimise ROMFS.

## Used Optimise ROMFS? Please make the copy again
- **The copy could have wrong textures.** Some of the game's files hold several textures. When one of them was made smaller, those behind it were left pointing at
  the wrong place in the file. This is fixed for new copies. Whether it is behind the wrong pictures players have reported is not known.
- **A copy made before this version stays as it is.** Choose the original folder in the ROMFS row, press **Optimise ROMFS**, then **Build**. YeetShot tells you
  when the copy you chose is an old one. If you never used Optimise ROMFS, there is nothing to do.

## Smaller fixes
- **Rumble OFF works with the Vulkan renderer too.** It only did with D3D12.
- Changing the renderer after a Play that did not start now takes effect at the next Play.
- YeetShot keeps no more than 15 copies of your saves, also after the console's clock was set back.
- One damaged lightmap no longer stops Optimise ROMFS, and a write that fails leaves the file as it was.
- A damaged `longshot_game.dll` or renderer file is refused with a message in one more case.

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "no room for", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
