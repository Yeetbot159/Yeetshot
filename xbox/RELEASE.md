# YeetShot Xbox Series S and X D3D12 (v4.2.0.0) - More made ready before you play

> **The only official website is [yeetshot.com](https://yeetshot.com), and the only official documentation is
> [docs.yeetshot.com](https://docs.yeetshot.com).** YeetShot's downloads are the releases of this GitHub repository. No other site is ours.

An experimental build. **One player has run the fix below on a Series S, in a test build:** 112 minutes, and the picture went on where it had stopped
for good before. Near the memory limit the game was still slow, 10 to 18 pictures a second for 12 minutes. The rest was tested on a PC only. If
something goes wrong, the last section says what to send.
Everything in [4.1.2](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.1.2) is in it. One of its fixes is confirmed on a Series S, with
a test build: the game's code stays in memory. Kokiri Forest ran for 14 minutes without a crash, at 60 pictures a second from minute 11 to 13, with the Insert menu open.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab. An update from 4.1.0 or later keeps the shaders your console has made.

## The picture stood still for a minute (issue 39)
In that same run the picture stopped after 13 minutes, and a minute later the console suspended YeetShot. The full log shows why. One new picture needed over
a hundred new shaders. One of them was stuck in the console's graphics driver, and near the memory limit only one is made at a time. So the renderer
waited for one after another that had not even begun:
- **Small shaders no longer queue behind a stuck one.** 43 of the 53 shaders that run waited for in vain were small ones, which take little memory and time.
  The one the picture waits for is now made beside the stuck one, and the others go on one at a time.
- **The picture no longer waits for shaders without end.** It waited up to 20 seconds for a picture's shader pipelines, and then one more second for each
  further one, however many there were. The next picture had 20 seconds again. Now all these waits together stop after about 30 seconds, or 60
  while shaders do get finished, and the game goes on. What is not ready is missing for a while, and shows once it is made.
- **When memory is full, the picture comes before shaders that nothing uses yet.** In that log parts of the picture were refused 109 times, while
  shaders made ahead of time still held memory. Now some of those go first.
- **The log says what a long stand-still waited for**: how many pipelines, for how long, and how much memory was in use.

## Precompile can make every pipeline, not only about 240
A pipeline is a shader that the console's graphics driver has made ready to use. Precompile made all the shaders, but only 237 of the pipelines for the
game's 4,063 compute shaders, because the driver keeps none between starts and the memory has room for no more.
- **Precompile now tests once whether your console can save them.** Early versions lost the picture when they tried, so it happens in Precompile, where
  no game is running. If it works, all of them are made once and stay on the console, also when YeetShot closes. The first time takes a while. You can stop and
  go on later.
- **Missing objects and textures should come back sooner in places you have been to.** Most of what is missing waits for a pipeline of something drawn. A Series S made
  2,463 of those in one run, 31 minutes of work for its driver, and forgot them all when YeetShot closed. If the console can save them, each is made
  only once.
- **Precompile now makes those too, before you play.** YeetShot notes which ones the game asked for, so that after an update Precompile makes them again and
  the game does not have to. It then goes on with the 78,000 that players' lists name, the likeliest first, for up to 30 minutes at a time. Those lists were made on PCs and
  leave a part out, which YeetShot guesses from what your console has shown. So it needs a first session: **play for a while, then press Precompile again.**
  A wrong guess does no harm, and if too many would be wrong it makes none. This works only if your console can save pipelines.
- **What you look at comes first.** Pipelines were made in the order they were first needed, so those of places you had left went before those of the
  room you stood in. Now the one the picture misses most goes first.
- **One damaged file no longer stops every build.** On a player's USB drive the console could not replace one file that Build keeps for the next
  time, and each build ended there. Build now makes that part again, goes on, and warns you that the drive has errors.
- **Old shadow maps and other finished pictures are freed sooner.** A Series S held up to 174 MB of maps that a newer one had replaced and up to
  165 MB of maps the game had finished with. That memory now goes to what is missing. Maps the game may still use stay.
- **If the console cannot save them**, Precompile says that the graphics driver gave up. Open YeetShot again and press Precompile once more: it then
  works as before.
- **One bad pipeline cannot stop it each time.** What was being made when YeetShot closed or the driver gave up is made last and alone the next
  time. After a second time it is left for play.
- **It also stopped too early.** The three or four slowest pipelines were still being made after two minutes, and their memory counted as
  if it were full. Precompile now waits for them.

No console has run this yet.

## Loading an area takes up to 320 MB less on a Series S (issue 41)
As an area loads, YeetShot looks whether two very large textures are still empty, so that it need not make them. That look used up their full size,
288 and 32 MB, although the game had stored nothing there. The memory came back with the next picture, but during a load there is none. A Series S
session ended at its memory limit seconds after another such look, at 64 MB.
- **Memory the game has never used is no longer read.** Whether this prevents crashes while loading is not known until players have tried it.

## The picture went black for a while (issue 41)
A player's picture on a Series S went black for a while as they walked, with the game going on. In their log, memory was full for some three minutes, and
YeetShot refused parts of the picture 160,000 times. 96 MB were being kept free for a shader in the making, and textures had filled the 32 MB meant for
the picture.
- **The picture may now use half of those 96 MB**, and textures stay out of its 32 MB.
- **When something finds no room, textures not used lately go first.** They stayed before, up to 384 MB of them. This may also bring missing textures back sooner.

No console has run this yet.

## A build waits less on a Series S (issues 38, 39 and 41)
At the end of a build YeetShot joins the game's 623 files. Since 4.1.2 it gave the linker a list of them first, up to three times. On a Series S
the system refused one file or another at every try, and the build waited over three minutes before it
went on with one large file, which worked at its first or second try.
- **The large file is used from the second try on.**
- **If the system refuses that one too, YeetShot tries again every 20 seconds**, not after one, two and four minutes. One build waited seven minutes there,
  and then joined the files in ten seconds.
- **The screen now says when it waits**, how long until the next try, and which try it is. Until now the percentage just stood there, and it looked as if
  the build had stopped.

## When the game crashes
- **YeetShot tells you.** A pop-up says that the game crashed, why as far as the logs show, and what you can try.
- **It opens again by itself where the console allows it.** Otherwise the pop-up waits for the next time you open YeetShot.
- **It now sees the crashes it missed.** In issue 40 the console closed the game twice and YeetShot said nothing, because it looked as if the player
  had closed it. Each time about 4.5 GB of the console's own storage was gone afterwards, as much as the game's memory: most likely a copy the
  console keeps of a game that crashes. YeetShot now looks for that. **Why the console closed those games is not known yet**; the new report shows more.
- **The report names what the graphics processor did last.** On a Series X and on a Series S the game ended the same way at the Lost Woods, seconds
  after the same large shader became ready. That is a suspicion, not proof, so the shader still runs. If the processor stood in one shader for a second
  as the game ended, the next start leaves that one out.
- **YeetShot warns you when the console's own storage gets short.** Your saves are there too, and each such crash can take about 5 GB.
- **A crash report is saved** in the drive's `Longshot\crash_reports` folder: one text file with the last lines of both logs. The newest ten are
  kept. YeetShot sends it nowhere.

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "no room for", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
