# YeetShot Xbox Series S and X D3D12 (v4.1.0.0) - Precompile, a sharper picture, AMD FSR 3.1

An experimental build. **No player has confirmed on a console yet that Kokiri Forest shows and stays open with it.** Its test builds ran on a
Series S and a Series X, and what their logs and photos showed is fixed below, but the last of those fixes were only tested on a PC with the
console's limits. If something goes wrong, the last section says what to send. Everything in [4.0.46](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.0.46) is in it.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.

## New: Precompile
- **A Precompile button on the Play tab.** It makes the game's shaders and its slowest pipelines before you play, with a progress bar and
  the time left. That should mean fewer stops and fewer things missing while you play, at the Great Deku Tree too (issue 31), where four
  shaders that took the console long were being made as the picture froze. No console has confirmed it yet.
- **How to use it:** press **Update** first if the row asks for a Build, then **Precompile**, and press **Play** when it is done, without closing YeetShot.
- **Shaders are kept for good** (until an update changes them), so the long first step is done once. It can take an hour or more, and up to
  about 3 GB of the console's own storage; how long exactly is not known yet. Press A twice to stop: the next time it goes on from there.
- **Pipelines are kept only until YeetShot closes:** the console's graphics driver saves none. That step is short next to the first, and you can
  do it again before each session.

## A sharper picture
- **Series S: the 3D is drawn at 67 % of the output's size in place of 50 %,** which is 78 % more pixels, and AMD FSR 1 enlarges it, following
  the edges. Until now a plain stretch did, which blurred them. The logs show the graphics chip waiting much of the time.
- **AMD FSR 3.1 can be chosen,** in the launcher's Graphics tab (Upscaler) or in the game's own Graphics menu. It uses the frames before as well, for
  calmer edges and finer detail. It takes about 40 MB and more graphics time, and moving characters can leave a faint trail. FSR 1 stays the
  default. YeetShot tries FSR 3.1 on a small picture of its own first, and keeps FSR 1 if the console gets that wrong.
- **AMD FSR 3.1's frame generation can be turned on** (Frame generation, in the same two places; off unless you turn it on). It shows a made
  frame between each two of the game's, so 30 frames a second look nearer to 60. The game itself runs no faster and buttons answer a little
  later. It takes about 65 MB more, uses FSR 3.1 as the upscaler, and rests while the game keeps up with the screen by itself. No console has
  confirmed it yet.
- **The Sharpness row works on the console now** (AMD's RCAS). A Series S starts at 30.
- **The sun's shadows are drawn with twice the detail,** for about 9 MB.
- These apply if you have not changed the settings yourself. No console has confirmed it yet; if play gets slower, set Render resolution back to 50 %.

- **The game draws at the size you chose in the launcher.** A Series S set to 1280x720 drew at 1536x864 from its second start on (issue 31).
  The game's own menu has a Profile row, and its Handheld choice, which the Minimum quality preset picks too, has a size of its own. That is
  44 % more pixels, and more memory. The console now always starts the game as docked, at the launcher's size.

## Wrong colours and light in play
- **The picture's colours in play were worked out wrongly on every console, and are not any more.** Before the game enlarges its picture it
  stores the colours in a packed form. The console's driver refused that store, so YeetShot enlarged the unpacked picture as if it were
  packed: dark parts came out too dark and bright parts far too bright. The store now goes another way that the console allows. Made-up
  pictures come out exactly right through it on a PC with the console's limits. No console has confirmed it yet.
- **A second image next to it, and a pair the game reads and writes in some areas,** were refused as well and are taken now.

## The black or frozen picture (issues 27, 29 and 30)
- **The largest shaders are smaller, not left out.** 4.0.46 made most of them small, but a Series S log of it still went black at Kokiri
  Forest: four shaders that decide what is drawn were still over 200 KB, and the graphics driver stopped as it made one of them, the same one
  in both runs with a full log. The part that was left, the same search written out at every write, is now a loop. In a test shader like them
  that is 78 KB in place of 204 KB, and both versions wrote the same results in 3,000 random runs on a PC. How the console's driver takes it
  is not known yet.
- **Four shaders that draw parts of the forest are no longer left out.** They were 223 to 233 KB, over the 216 KB the console's driver gets
  through, so every Series S and X log since then skipped them, and what they draw was missing. They, and all the other shaders of their
  kind, carried a search at every read that the players' logs show is almost never needed. Without it a test shader like them is 18 KB in
  place of 79 KB. Smaller shaders should also be made faster and with less memory. No console has confirmed it yet.
- **Any other shader is left out only when it is over 216 KB**, and the log names it: something may then be missing from the picture, in place of no picture.
- **The black picture on the first visit after each update.** One shader stops the console's graphics driver every time, on a Series S and on
  a Series X, large or small. YeetShot learned to leave it out, but each new version forgot that and went black once more. It is now left out
  from the first start on, in every version. It helps decide what is drawn, so something may be missing from the picture: if you see a gap in
  the forest, please send a photo of it.
- **An update no longer forgets the other shaders that stopped the driver.** YeetShot now remembers the shader itself, for as long as the
  driver is the same, beginning with this version. A shader that a new version makes in another way is tried again, and so is one that
  failed as the memory ran out.
- **Shorter stops as an area loads.** A Series S log shows the picture standing still for 160 seconds in Kokiri Forest: the game waited for
  one slow shader after another, up to 20 seconds for each. All the waits of one picture now share those 20 seconds. What is not made by
  then is missing at first and appears when it is done.
- **Still open:** a Series X player's test build 4.0.46.119 closes as their save loads (issue 32). The cause is not known yet.
- **The crash and the broken textures after loading a save (issue 32).** A Series X log shows YeetShot running out of memory: one shader was
  never finished, in any of five logged runs, and took some 600 MB while the console tried. Then there was no room for textures or for the
  other shaders, so things looked wrong, and then the game closed. That shader is left out now, in every version. It was never made before
  either, so nothing you saw is lost. If the memory runs out over another one twice, that one is left out too. No console has confirmed it yet.
- **The first start after this update is slower:** the shaders are made again.
- **Less waiting at the forest from the second visit on.** A few shaders took the console 16 to 23 seconds each, at every start, and the
  picture stood still for them. The next start makes those again in the background, one at a time, while you are in the menus. The first
  visit after this update still waits.
- **Fewer white shapes in the forest.** The first photo of Kokiri Forest from a console showed plants and ground as flat white shapes. The game
  draws such a thing twice, first its shape and then its colour, and the sky fills a shape that gets no colour. When the console could never
  make the shader for the colour, YeetShot drew the shape all the same. It no longer does. Whether these are the shapes in the photo is not
  known: others are white until their shaders are made. The log now names each one and why.
- **A small shader no longer waits behind the large ones.** Three large ones took up all the room to make shaders, and in a Series X log the
  picture stood still 8 seconds for a tiny one behind them, whose part was then missing for a while. It is now made beside them when there
  is memory for it. No console has confirmed it yet.
- **A shader that stops the graphics driver is left out at the next start.** Two logs of a Series S on 4.0.45.93 show it: the picture stood
  still for six minutes, and then the driver stopped as it made the same shader, at each start. If one still does it, the log names it and the
  next start goes past it; something may be missing from the picture. Only that one: others that were being made as the driver stopped, or that
  a stopped driver never finished, were left out too, for nothing. One that did it within 20 seconds was not named the first time, so that
  it took two black pictures; now one is enough. A shader that is only slow, over a minute, is left out no more because you closed YeetShot
  before it was made: it is tried again at the next start, and left out only if that run does not get it made either.

## Other fixes
- **The page after the graphics driver stopped answers.** The game played on behind it, heard and steered, and no button did anything (issue
  31). Now the game goes quiet, and the **Menu** button restarts YeetShot.
- **Restart now restarts.** The menu's **Restart now** only closed YeetShot on the console. The app now asks the console to start it again; if
  the console refuses, it closes as before and the launcher's log says so. No console has confirmed it yet.
- **5.1 on a console with fewer speakers.** With **Speaker layout** set to 5.1 by hand, one player heard the music and nobody speak (issue 31):
  the game puts what people say in the centre alone. The app now puts every channel the console has no speaker for on the front pair, and the
  log says which speakers the console has. No console has confirmed it yet; if voices are still missing, set the layout to **Stereo**.
- **No more advice for a PC on the console** (issue 24): every start told you to close other programs and to add swap, which nobody can do on
  an Xbox. This one is in the game, not in the launcher: press **Update** on the Play tab to get it. The game plays the same without it.
- **Images some effects write are no longer refused.** A Series S log had them "not bound", though Direct3D promises that the console can
  read them. What it changes in the picture is not known yet; for a kind it does not promise, the log now says what the driver answered.
- **Near the memory limit the renderer does less for nothing.** A copy of the game's memory that there was no room for was tried again at
  every draw, 210,000 times in one log. Now it waits a tenth of a second between two tries.
- **YeetShot closing by itself as Kokiri Forest loads.** Two logs of a Series S player on 4.0.46.107 point to memory: both end with memory
  running out while three to five large shaders were being made at once, and then the console stopped the app. Three things change:
  - An empty shadow map took 288 MB for nothing but zeros. It now takes less than 1 MB until something is written into it. The shadows you
    see are drawn into another one, which is as before.
  - Fewer shaders are made at once as memory runs short, down to one, and the game's memory and textures leave 96 MB more free meanwhile. The
    forest may take longer to fill in the first time.
  - The log says how much memory was in use as it rose.

  No console has confirmed it yet.
- **The Xbox's button icons after Optimise ROMFS.** It made the pictures of the controller smaller, and the build then kept the game's own
  icons for every button. They keep their size now, about 7 MB. To get the icons, run **Optimise ROMFS** again and then **Update**; the game
  plays the same without it.
- **The name is YeetShot** in the launcher, the game's menu and its overlay, in all languages. The `Longshot` folder on your drive and
  `Longshot.msix` keep their names, so that your game, your saves and the updater still work.
- **The renderer:** the small culling shaders of 4.0.46 are no longer told about a search they do not have. It made no difference on the
  consoles seen so far.
- **YeetShot no longer closes when the console has no room for one more thread** while it makes shaders. The others go on.
- **Memory:** near the console's limit, a shader the console cannot finish no longer gets a new worker beside it, unless every worker is stuck.
- **Optimise ROMFS:** a stray file with a name in, say, Japanese in the ROMFS's `System\Resource` folder no longer stops it with an error.

## If the picture still freezes, or YeetShot closes
Send `longshot_log.txt`, `longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with "standing still", "a worker has made
one thing for", "is not made after" and "device lost", and the last 30 lines with "d3d12".
