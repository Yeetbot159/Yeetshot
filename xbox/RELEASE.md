# YeetShot Xbox Series S and X D3D12 (v4.1.2.0) - The picture that went black

> **The only official website is [yeetshot.com](https://yeetshot.com), and the only official documentation is
> [docs.yeetshot.com](https://docs.yeetshot.com).** YeetShot's downloads are the releases of this GitHub repository. No other site is ours.

An experimental build. **No player has confirmed on a console yet that the picture stays with the fix below.** It comes from a player's report,
and was tested on a PC. If something goes wrong, the last section says what to send.
Everything in [4.1.1](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.1.1) is in it: YeetShot waits for memory instead of closing,
the menu gives its memory back while you play, and a crash shows a pop-up and leaves a report.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab. An update from 4.1.0 or 4.1.1 keeps the shaders your console has made.

## The game slowed down to a picture in 10 seconds (issue 36)
On a Series S the game ran Kokiri Forest at about 30 pictures a second, then fell to almost none and never came back. Near the memory limit
YeetShot put away the parts of the game's code that had not run for some seconds. But the slower the game ran, the more of its code
looked unused, until it read 700 MB a minute back from the USB drive and did little else.
- **The code the game needs stays in memory now**, 128 to 256 MB of it. Only what is over that is put away.
- Near the limit, textures no longer in the picture make a little more room for it.
- **The renderer hears the console's own memory count** when you press Play without Precompile before it too.

## Two crashes near the memory limit (issue 38)
A Series S played Kokiri Forest for 24 minutes, but two earlier runs ended: one with no word, and one in the graphics driver, at 5,067 of
5,120 MB.
- **At the limit YeetShot now also gives back the slow shader pipelines made ahead that the game has not used**, so there is room again
  before something fails. If the game wants one later, it is made then.
- **A crash report now shows the memory in use through the last minute**, twice a second, and says it when the memory was full at the end. A game
  that stopped without a word left nothing of that before.
- When Precompile stops early, the log now says why: as many pipelines as fit beside the game are made, and the others during play.
- When the game's build has to try its last step again, the build log says what the linker reported.

## The long freeze as Kokiri Forest loads, and the missing parts after it (issue 36)
On a Series S the picture stood still for 84 to 94 seconds as the forest loaded, and then parts of Link, the houses and the leaves were missing
or plain for minutes. YeetShot asked the graphics driver for one shader pipeline, waited for it, and only then found out about the next one, 338
times, while two of its three workers had nothing to do.
- **While it waits for one, YeetShot now reads on through the picture and starts the others too**, so that they are made side by side. How
  much shorter the freeze gets on a console is not measured yet.
- **The slowest ones are made ahead too, after all the others.** Two of the forest's take a Series S up to two minutes each. The slowest was
  never made ahead, so what it draws was missing for the first minutes of every visit.
- **Two are made at a time** instead of one while the menus and the opening play.

## Textures that were read wrong
A shader can read one slice of a 3D texture, one layer of a texture array or one cube of several as if it were a plain texture. The console's
renderer had no way to do that: the slice was read as black, and any later layer or cube as the first one. A tester's log shows the
game doing it with a 3D texture. All three are read correctly now. What it changes in the picture is not seen on a console yet.

When the game cleared one slice or layer of a texture, all of them were cleared, and a clear of a depth texture did nothing. Only what the
game names is cleared now.

## The Great Deku Tree
No log so far shows the Great Deku Tree itself failing: the Series S runs ended before it, in the forest, by the slowdown, the memory or this
freeze. If you still cannot get to it, please send the logs.

## Kokiri Forest loads, but at a picture in some seconds (issue 36)
On a tester's Series S the forest was drawn without a crash, but the picture stood still for 90 seconds and hardly moved after it: the console's
graphics driver still had to make what the picture is drawn with, and it was 141 behind.
- **Precompile stopped far too early.** It made 7 of 4,063 and left the rest to the game, because it counted memory the driver
  only borrows while it works. It goes on now until they really hold 500 MB. It takes longer, at each start of YeetShot.
- **YeetShot remembers more of what was slow**: what took a quarter of a second, not only a whole one. So play a new area once, close
  YeetShot, press Precompile and play again: the second visit should be much smoother.
- **Small ones no longer wait behind large ones** when memory gets short.

## YeetShot stuck while it scans the drive or updates the game (issue 35)
A Series S player's 4.1.1 seemed frozen while it scanned the drive, and closed. The next time, the update stood still as it joined the game's 623
files into one, and the whole console stopped answering.
- **The scan is quick now.** At every start YeetShot looked at every file of every ROMFS folder, only to show its size: about 560,000
  files with three folders. It does not any more, so the ROMFS row shows no size.
- **Joining the game writes over 1 GB less.** YeetShot first copied all 623 files into one on your drive, right before the step that needs the
  most memory. It now gives the linker a short list of them, and frees memory of its own first.
- **If memory still runs short**, the build waits and tries again as before, and the log says how much was free.

## Missing textures, then a black picture (issue 34)
A Series X player left Link's house after 17 minutes: the game slowed down, textures went missing, and then only the minimap and the hearts were
left. YeetShot keeps count of its memory, so that the console does not close it. In that log the count stood at 5,021 MB for minutes, while
about 4,160 MB was in use. YeetShot took its memory for full and made no textures and no pictures any more.
- **The count cannot stand still any more.** When the console's own count fails or stops changing, YeetShot goes on with a count of its own.
- **The picture comes before the textures.** When memory really is short, some is kept for what the whole picture is drawn into. A texture may be
  missing then, but the screen should not go black for it.
- **The logs say which count was used**, so the next report shows at once whether memory was full.

## When the game crashes
- **YeetShot tells you.** A pop-up says that the game crashed, why as far as the logs show, and what you can try.
- **It opens again by itself where the console allows it.** Otherwise the pop-up waits for the next time you open YeetShot.
- **A crash report is saved** in the drive's `Longshot\crash_reports` folder: one text file with the last lines of both logs. The newest ten are
  kept. YeetShot sends it nowhere.

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "no room for", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
