# Longshot Xbox Series S and X D3D12 (v4.0.46.0) - an Update row, and builds that say when the console pauses them

An experimental test build. **Not run on a console yet.** Everything in 4.0.45 is in it. Each fix has a test on a PC, with made-up files.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.

## Update, a new row on the Play tab
- **The launcher:** it looks for a newer one on GitHub when the app starts, and when you press A on Update. When one is out, it shows a code
  to scan with your phone and the steps to install it. It asks GitHub for the newest release and sends nothing about you or your game.
- **The app does not install it by itself.** Another app's author tried that on a Series console: it left two versions on the console, and
  the app no longer opened. Adding the file in Device Portal is the safe way.
- **The game:** when your game is a finished one from an older version, Update builds it again from the files compiled before. Only what
  changed is compiled; joining it into the game still takes a while. The game you have stays until the new one is done.
- It first checks that the game is all there. If no Build has finished, or the game's file is damaged, it says so and asks you to press Build.
- **Do not uninstall YeetShot to update it:** that deletes its settings, and your game if the Build storage is Internal.

## Your saves are copied to the USB drive
- They were in the app's own storage alone, and gone with it if you uninstalled it. The launcher now copies them to `Longshot\save-backups`
  when it starts and when you press Play, if they changed. The newest 15 copies stay.
- If the app has no saves, as after an uninstall, it puts the newest copy back by itself. It never writes over a save you have.

## A build that stands at 99.0% (issue 23)
- **The bar was wrong, not always the build.** In 4.0.45 a second build, with most files compiled already, thought about a minute was left
  when joining them into the game and making its texts and shader list were still to come: ten minutes or more. The bar ran to 99.0%
  and stood there. It now counts that work, slows down instead of running to the end, and says "taking longer than expected".
- **If your build stood at 99.0%, press Build again and leave it.** What it compiled is kept. The page says which step it is at.
- **A step that really hangs no longer holds the build for ever:** joining the files is stopped after 20 minutes and tried once more.
- The end of a reporter's `build.log` fits: it was joining the files. It is not confirmed on a console yet. If it still stands, attach
  `Longshot\build.log`: it now names the last steps and how long each took.

## "undefined symbol: DllMainCRTStartup, longshot_uwp_..." (issues 15, 21 and 23)
- **The cause is found.** When the console is out of resources for a moment, the linker cannot open the file with all the compiled code,
  and leaves it out without a word. The linker's makers describe this fault in their own newer source. Our earlier fixes were for
  another cause.
- **The build now waits before it tries again,** 15 seconds the first time and up to 4 minutes, six tries in all. It tried three times
  with no wait at all, so all three could fail for the same reason. A new try no longer writes the file to the USB drive again.
- What you compiled is kept: install this version and press Build again.

## Memory near the console's limit
In 4.0.43 the first load of Kokiri Forest went past 5 GB and the graphics driver stopped. New here, when little is left:
- **Game code that did not run lately is given back** and read from the drive again when it is needed. The console counts it against
  the app. This can cost a short stutter; with enough memory free nothing is given back.
- **A read of that code the console refuses is made again,** for up to five seconds. One refused read (error 1450) stopped the game.
- **One shader is made at a time,** not three at once, and memory that was freed goes back to the console right away.
- **The renderer makes nothing that would pass the limit.** It now goes by the memory the console itself counts, asked ten times a
  second and again before anything large is made, and adds what it made since. Without room for a texture, a render target or a copy
  of the game's memory, it first lets go of what it keeps in reserve, then leaves that one out until there is room. Something can be
  missing from the picture for a moment there, where the app was closed before. The game's own memory is not refused: the 96 MB
  kept free are for that.
- **The limit the game aims for is always under the console's,** whatever "5 GB limit" on the Graphics tab says. A lower one there makes the
  game let go of areas you left sooner.
- **About 140 MB less memory in use, with the same picture.** The game has a table with a mark for every piece of memory it could ever
  use. It is 144 MB, and the game uses a small part of it. The app gave all of it memory at the start. Now a part gets memory when the
  game first uses it. This works with the game you have already built: no Update needed for it. `launcher.log` says at each start how
  much was given back. The figure comes from the code; it has not been measured on a console yet.
- `launcher.log` says every minute how much of the game's code is in memory.
- `longshot_log.txt` says why the renderer left out drawing work, and how often, so a missing effect can be found from a log.
- How much this saves on a console is not measured yet. If the game still stops, please send `longshot_log.txt` and `launcher.log`.

## A black screen after the opening movie, with sound (issues 27 to 29)
- The console's graphics driver stops at the first picture of Kokiri Forest ("device lost", "the device hung"), and the game goes on
  without a picture. All the logs we have stop at that same place, on Series S and X.
- **The cause is found, and changed.** A player's log from a nightly named the shader the graphics chip stopped in: the one that adds
  up the light of the sky, first used outdoors. Its threads took turns to change the same few numbers, in a loop that did not end
  on the console. The new one adds up a whole group of 64 threads first, changes each number once, and always ends.
- **It is not confirmed:** nobody has run the new shader on a console yet. On a PC, 4,096 threads at once gave every sum right.
- **A second stop is not explained yet.** With that shader left out, the same player's next run stood still, black, without a lost
  device, and the log could not say what it waited for. From this version on the log names it. A shader the driver does not finish in
  20 seconds no longer holds up the picture, and a graphics chip that does nothing for 20 seconds is given up, so that
  what it stopped in is left out at the next start.
- You do not have to build the game again for this fix. It is in the app.
- **The launcher's page stood still after such a stop,** because the driver refused it a new device each second. After two refusals it
  now draws without the graphics chip, so that you can read what to do. Not seen on a console yet.
- **The log now says what the graphics chip was doing.** The console's driver cannot tell, so the renderer keeps its own notes.
- **The next start leaves out what it stopped in,** so that the game may get past it. It can take a few starts, and something may be
  missing from the picture. This has not run on a console yet.
- **A second freeze at the same place, found in a Series X player's log:** the driver no longer stopped, but the picture stayed black
  while the sound went on. The console's shader compiler never finished four of the game's culling shaders, and each one held
  one of the three threads that make shaders, so nothing else was made either.
- **Those shaders are much smaller now.** Each time they read memory, they first looked through every buffer, which the console does not
  need (12 of 711,690 draws in the players' logs did). A made-up shader like them went from 239 KB to 21 KB on a PC.
- **A shader that still never finishes holds nothing up:** another thread takes over after 15 seconds, and after a minute that shader is
  left out from the next start on. What it draws, such as some plants, may then be missing. This has not run on a console yet.
- **If the picture still goes black,** please close the app, start it again and load the same place, up to four times. Then send
  `longshot_log.txt`, `longshot_log_previous.txt` and `launcher.log`.
- The log now names the stop where it is first met. Before, lines about "no typed UAV of that format" came first and led the search the
  wrong way.

## A build that stops with "Insufficient system resources" (issue 24)
- **While it joins the game's files the console has almost no memory left,** and Windows then refused to open one of your ROMFS files
  (os error 1450). The build ended there, though nothing was wrong with the file. It now waits and tries again.
- **It also opens far fewer files.** A check that opened all 186,583 of them one by one now reads the folder lists alone.
- What you compiled is kept: install this version and press Build again.
- **Writes and copies wait the same way,** also when the finished game is put in its place after the link.

## The overlay showed only the FPS (issue 28)
- **"FPS, CPU, GPU, RAM, VRAM" on the launcher never reached the game,** which did not know the two settings when it read them. It does now.
  This fix is part of the game: press **Update** on the Play tab once after you install this version.

## Pictures the game copies to another size
- **The renderer left these copies out:** hundreds in the prologue alone. Direct3D's own copy cannot change a picture's size or format, so
  a small shader does it now. What was missing from the picture there is not known: it has only been tested on a PC so far.

## Build (issue 22)
- **Leaving the app pauses the build**, and nothing said so. It does now when you come back, and in `launcher.log`. Keep YeetShot on the screen.
- **The console may also close the app while you are out of it.** The next start says that the build was cut short, and that Build goes on
  from there. The same for Optimise ROMFS.
- **A build left alone for an hour could fail when you came back:** the file it was at was taken for a hung one. The time away is not
  counted now.
- **A compiler that really hangs is stopped after 15 minutes**, not an hour, and the page says when nothing has been heard for some minutes.
- **Stop a build:** press A on Build twice while it builds. What is compiled is kept: press Build again and it goes on from there.
- **Too little room is said before the build starts**, not an hour in. A first build needs about 4.6 GB free, a later one about 3.6 GB.

## Setup
- **"App type" is checked:** when the console runs YeetShot as an App it gives it about 1 GB, and the game and the build stop without a
  reason. The launcher says so now, and where to set it to Game.
- **A USB drive plugged in after the app started is found by itself.** Until now you had to press A on ROMFS folder.
- **Your launcher settings are safe when the app closes:** two parts of the app could save them at once, and closing it at that moment
  could leave the file empty.
- The install guide (`docs/user/xbox-install.md`) is written again for the app as it is.
- **Optimise ROMFS on a full drive:** it deleted your earlier optimised copies even when that did not make room for the new one. It now
  deletes only as many as it needs, the oldest first, and none when the new one would not fit anyway.

## When the graphics driver stops (issues 19 and 21)
- **It no longer looks like a freeze.** The launcher did say "Graphics device lost: close the app and start it again", but on its own page,
  under the game's last picture. The page now comes to the front and shows it. This does not stop the driver from failing.

## The game's menu
- "GPU and memory" (Graphics tab) no longer ends in a title with nothing under it, and its text is translated again.
- "Texture budget" there says where the Xbox's is set: Tex budget, on the launcher's Graphics tab.
- "FPS counter details" comes after "CPU, GPU, RAM and VRAM", with the rest of the counter's rows before it.

# Longshot Xbox Series S and X D3D12 (v4.0.45.0) - an overlay, a language row, the build's time left

An experimental test build. **Not run on a console yet.** Everything in 4.0.44 is in it. Each fix has a test on a PC, with made-up files.

**Press Build again after installing it.** An update does not change the game you built before: only Build does. Your compiled files are
kept, so it should be much shorter than the first time.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.

## New on the Play tab
- **Overlay:** FPS, or FPS with how busy the CPU and the GPU are and how much RAM and VRAM is in use. It is three short lines of text in a
  corner of the game, drawn again only when a number changes, and off until you choose it. The same switch is in the game's menu:
  Debug tab, "CPU, GPU, RAM and VRAM". On the Xbox the CPU and the GPU share one memory, so the VRAM is a part of the RAM's number.
- **Game language:** the language of the game's text, one of its 16. It is used from the next Play on.
- Both start on "As set in the game", which leaves the game's own settings as they are.

## Build
- **The time left is shown as text**, in the Build row and over the bar: "about 25 min left".
- **The bar keeps moving** between the builder's messages, where it stood still for minutes, and has a light that runs along it.
- **The time left goes by your console's own pace.** The first guess came from a fast PC, far too short for a console. It is still an
  estimate, and the first minutes of a first build are the least sure.

## Kokiri Forest (issues 21 and 22)
- **One more way to the freeze, then "device removed", is closed.** 4.0.44 leaves out the steps that take their sizes from a step whose
  program was still being made. The same went wrong when a step was left out for another reason, such as no memory. That is covered now
  too. That this is what stopped the graphics driver is likely, not proven: if it still stops, please send `longshot_log.txt`.

## Small things
- Optimise ROMFS no longer shows Python's "Failed to find real location of ... python.exe". It was harmless.
- The game's menu shows the texture budget the app sets. It showed Auto, and the log warned about it 13 times at each start.

# Longshot Xbox Series S and X D3D12 (v4.0.44.0) - Kokiri Forest, less memory, V-Sync, Quit and Restart

An experimental test build. **Not run on a console yet.** Everything in 4.0.43 is in it. Each fix has a test on a PC, with made-up files.

**Press Build again after installing it.** An update does not change the game you built before: only Build does. Your compiled files are
kept, so it should be much shorter than the first time.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.

## Kokiri Forest (issue 21) and memory
From the logs a player sent: thank you.
- **Surfaces that were missing:** the console refused the programs that light much of the 3D world, because they asked for 16-bit
  arithmetic it does not have. They do the same work in 32 bits now, with the same results.
- **The freeze, then "device removed":** steps of the first 3D scene were left out while their programs were made, and later steps took
  their sizes from what those had not written. Such steps are left out too now, and the console waits for these programs. That this is
  what stopped the graphics driver is likely, not proven.
- **Surfaces that stayed missing in every later start:** a program that could not be made because memory had run out was remembered as one
  that never works. It is made again now once there is memory. Clearing anything by hand is not needed.
- **Less memory:** the console's GPU works on copies of the game's memory, and each copy also took up the game's side of it, used or
  not. Only what the game uses counts now, and what it frees goes back to the console. How much that saves in the forest is not measured.
- **A shorter first load:** three threads make the shaders of a new area where one did. The first visit still takes a while.
- The renderer read up to 500 MB of memory every 120 frames to look for some to give back. It stops now as soon as it knows there is none.
- The game's log says every minute what its memory is used for. If it still stops, please send `longshot_log.txt`.

## Build
- **"The game folder already has a romfs folder ... that the builder did not make":** Build refused whenever `Longshot\game\romfs` was
  not complete, even with another ROMFS folder chosen. It reads the folder chosen in the ROMFS row now and leaves every other one alone.
  It also makes no copy of a ROMFS that is on another drive.
- **"undefined symbol: longshot_uwp_..." (issue 15), again:** 4.0.43 could still fail three links in a row with it. The bundle of compiled
  files can be used in either of the linker's two ways now, and no file is left out in either. Checked with the same linker on a PC.
- **A ROMFS folder that is not complete says so** in its row, with the file it lacks, and the app starts on a complete one when there is one.
- **The Activity box shows a whole message.** An error was cut after its second line, often before the words that say what to do.

## The picture
- **The V-Sync row works.** It did nothing: every frame waited for the TV, as with On, and held up the renderer meanwhile. On Auto, the
  default, a frame no longer waits, and the picture still does not tear. That should lower the delay of the controls when the game
  runs near 60 fps. It does not make a scene that runs below 60 fps faster.
- **The game knows the TV's refresh rate.** Menus are meant to run at it whatever the Game frame rate cap is, and the game was never
  told it: with a cap of 30, the menus ran at 30 too. On a TV at 120 Hz the menus can now go up to 120.
- **The Anisotropic filtering row works.** It did nothing. It keeps the ground and the walls sharp in the distance, for some of the
  frame rate. Both Xbox modes start on "Game's", the picture as it was: choose 2x to 16x in the game's menu to turn it up.
- **A movie keeps its place when you leave the game**, with the Xbox button to Home or to another app, and come back. Its pictures
  skipped ahead by the time you were away, and no longer matched its sound.
- **The FPS counter** no longer counts the time you were away as one very long frame.

## The game's menu
- **Quit and Restart did nothing on the console**, even once confirmed. Both close the game now, after a save being written is finished.
  The console does not start it again by itself: after Restart, open Longshot and press Play.

# Longshot Xbox Series S and X D3D12 (v4.0.43.0) - missing text, the lost graphics device, a failed Build

An experimental test build. **Not run on a console yet.** Everything in 4.0.42 is in it. It comes from the logs and the video that
players sent in issues 15, 16, 19 and 20: thank you. Each fix has a test on a PC, with made-up files. Whether it cures what you
saw is for your console to say.

**Press Build again after installing it.** An update does not change the game you built before: only Build does. Your compiled files are
kept, so it should be much shorter than the first time.

**To get a clean title logo, run Optimise ROMFS again**, from your original folder, not from the optimised copy.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.

## The picture
- **Missing text (issue 19):** the console refused the program that draws the title screen's text, and at least seven others, because they
  asked for 16-bit arithmetic it does not have. They do the same work in 32 bits there now.
- **The freeze after the opening (issue 19)** may come from the same programs: seven steps of the first 3D scene were left out. That is
  likely, not proven. If it still freezes, the new log says more.
- **Sound but no picture (issue 16):** the graphics driver stopped right after the first pipeline was made, in every run where the
  renderer could keep its pipeline store, and in none where it could not. The store is off on the console now.
- Shadow maps held smaller to save memory: a copy into one could name pixels past its edge, and the whole batch of work was refused.

## The controller
- **It did nothing on 4.0.41 (issue 15):** that Build had failed, and Play started the game built before 4.0.40, which drops every
  press. The controller works in a game built since: press Build. The launcher says so now when a game is that old.
- **Vibration never worked on the console.** The game sent it only to a library the console does not have. It goes to the controller now,
  by the menu's Vibration and Vibration strength rows, and stops when the console suspends the app.
- If the console's controller reader shows no press, the game takes the button events that work the launcher. The sticks are then all
  the way or at rest.
- `launcher.log` and `longshot_log.txt` say which reader the game uses and when the first press comes.

## The game's menu
- **The Fog page did nothing on the console:** Disable volumetric fog, the presets and the two layers work now. Without the fog the
  Switch 1 port ran 2 to 4 fps faster in open areas; on a console it is not measured.
- **Render resolution did nothing on the console:** the 3D was always drawn at 100 %, also in the launcher's modes, which ask for 50 %
  on Series S and 75 % on Series X. The row and the modes work now: less work for the GPU, and a softer picture. For a sharper one,
  raise Render resolution. Auto still draws at 100 %: the console does not change the size as it runs. Not yet measured on a console.
- **Anti-aliasing did nothing on the console:** Off leaves the game's own anti-aliasing out now, at once.
- **Upscaler acted as Off whatever it said:** Game's own smooths the edges of the enlarged picture again; Off is the plain stretch.
- **The FPS counter showed nothing on the console.** It shows the frame rate, the graph and the times now; with its hardware lines on,
  also the size the 3D is drawn at.
- **The Mods tab could stop working:** opening it takes the console a little over the 5 ms a mod may use at once, and three times in a
  minute stops the mod. The game's own menu mods have 8 ms now. Mods you add keep 5 ms.

## Start and memory
- The shader cache is kept in the app's own folder. On most consoles it could not be written at all, so every start made every shader
  again, a second or more for the large ones. The first start is still slow, the next ones should not be.

## Build
- **"undefined symbol: longshot_uwp_..." (issue 15):** the linker mistook the bundle of compiled files for one it had read, and left it
  out. The bundle goes first now, and if a file is still left out, the link is tried again.
- That error also threw away everything compiled so far. It is kept.
- **Your own `romfs` folder beside `romfs-optimised` (issue 19):** the Build compiled everything and only then refused it, until you
  renamed the folder. It uses the optimised copy now and leaves your folder as it is. A folder it can't use is refused at the start.

## The launcher
- It says when the game was built by an older version, and after a failed Build that Play still starts the old one.
- When the graphics device is lost it says so, and what to send. It used to say "the first picture" with nothing on the screen.
- `longshot_log.txt` names what a refused program needs that the console does not have.

## Memory
- **Areas are no longer thrown out while there is room:** the game was told that no memory is free nearly all the time, so it dropped
  what it had just loaded and loaded it again. It now keeps an area until about 1.8 GB of its own is in use, or until the app as a whole
  nears 4 GB; from there it lets go as before. Not yet measured on a console. The idea is from
  [Oot-GonDog](https://github.com/sthifen/Oot-GonDog), the Switch 1 port.

- **Loading an area sets less aside:** the game reserves memory by a table of sizes, which still had the sizes from before Optimise ROMFS.
  The optimiser lowers it now, by what each file lost. This idea is from Oot-GonDog too. See Optimise ROMFS below.

## The logs say more
- Once a minute, in both logs: the time, frames shown, memory in use and the most it was, and how many presses came from the controller
  and how many the game got.
- When the picture stands still for 45 seconds: whether the game or the renderer stopped, and where each of the game's threads is.
- At Play: which version built the game that starts, and when. At Build: the folders, the free space and how long it took.
- After a game that crashed or that the console ended, the next start says so, with its last status.

For a report, send `launcher.log` and `longshot_log.txt`, and `longshot_log_previous.txt` if you pressed Play again since.

## Optimise ROMFS
- **New last step, the size table.** For this step alone, select your optimised copy and press Optimise ROMFS, with your original folder
  still on the drive: it takes a moment. A run from the original folder does it too, and gives the clean logo.
- **The blocky title logo:** interface pictures are made smaller by averaging their pixels. Before, 3 of 4 squares of the picture, or 15
  of 16, were dropped. The memory they take is the same.
- Message windows keep their size, as in the PC version, for about 8 MB more: smaller ones draw their borders wrong.

# Longshot Xbox Series S D3D12 (v4.0.42.0) - the game's settings, Optimise ROMFS, the progress bar

An experimental test build. **Not run on a console yet.** Everything in 4.0.41 is in it. The optimiser's fixes have tests that failed
before them and pass now, on a PC, with made-up files. The bar's have tests too.

**New certificate:** install this release's `LongshotXbox.cer` before `Longshot.msix`, even if you installed an older one. If the
update is refused, do not uninstall the old version before backing up: that can delete your saves and the built game.

**Press Build again after installing it:** the settings' fix is in the built game. **Optimise ROMFS** is worth pressing
again if some textures look wrong or are another texture's: choose your original folder in the **ROMFS folder** row first, not the
optimised copy.

## The game's settings
- The game had no settings file on the console. The mode's graphics settings never reached it, and nothing you changed in its menu
  was kept after you closed it: controls, sound, language, graphics. All of it is saved now.
- The mode's settings are set at the first start, and again when you change the mode or press **Reset defaults**. What you choose
  in the game's menu stays in between. The **Output resolution** row still decides over the game's own.
- A setting put back to its default could change to the Quality preset's at the next start. This one was on a PC too.

## The progress bar
- It covers every long wait now: the optimiser's five steps, with the files or GB done, the build, and the game's start until its
  first picture, with the time it has taken. The optimiser showed nothing for minutes at a time.
- The start's bar shows time passing, not how much is left: nobody knows that yet. It stops if the renderer did not start.

## Optimise ROMFS
- In a file with several textures, making one smaller left the far-away versions of the ones after it pointing at the wrong place.
- Files with both kinds of texture got back what the step before had removed, and used more memory than they should.
- It should be quicker: the five texture steps read, unpack and pack each file once, not five times, for the same result.
- A copy that was interrupted is no longer offered as a game folder, and the next run removes it. A finished one is selected for
  you. Copies interrupted with an older version can't be told apart: delete those yourself.

- Dropping five mips in one go leaves the same files as five runs, byte for byte: the game uses the same memory.

## Memory

- Small textures share memory now. Each used to take 64 KB, however small it was, and after Optimise ROMFS many are far smaller. In a
  test of the bookkeeping, 2,000 textures of up to 20 KB took 28 MB, not 125 MB. What it saves in the game has not been measured.
- The renderer keeps each compiled shader once, not a copy for every place that uses it.
- After a first start that prepares shaders, up to 80 MB less stays in use for the rest of the run.

## Building on a PC

- A build folder on a network share works: its path lost the two backslashes at its start.

## The launcher
- `launcher.log` says the app's version, the console, its memory and the time. A long one is begun again, the old one kept.
- Writing it to a slow USB drive no longer holds up the screen and the bar.
- A on the **Build storage** row changes it.
- After an error in the optimiser, the build or Play, the rows no longer stay busy until you start the app again.
- The builder's messages are shown whole, not cut at the first quotation mark, and its warnings are shown too.
- **Skip movies** never skipped a movie: it turned the controller's rumble off. The row is called **Rumble** now.
- A late clipboard or browser call could crash the app.
- With **Build storage** on Internal, the **Module** light and the Play row looked for the game on the USB drive. They look where
  Play does now. The drive is not asked 60 times a second any more either.
- The app asks the console to keep its screen on while it optimises or builds, and in the game. For a long build, still set
  the console not to turn itself off when it is idle, and stay in the app: whether the request is enough is not known.

# Longshot Xbox Series S D3D12 (v4.0.41.0) - a game built on a PC

An experimental test build. **Not run on a console yet.** Everything in 4.0.40 is in it.

**New certificate:** install this release's `LongshotXbox.cer` before `Longshot.msix`, even if you installed an older one. If the
update is refused, do not uninstall the old version before backing up: that can delete your saves and the built game.

- The app built the game for the CPU it ran on. Built on a PC with a newer processor and then played on the console from the same
  drive, it could end as soon as it started. A game built on a PC is now made for both. The first build on such a PC compiles
  everything once more.
- If the game on your drive was last built on a PC with an older version, press **Build** again, on either.
- Nothing changes for a game built on the console.

# Longshot Xbox Series S D3D12 (v4.0.40.0) - the console's settings, the controller, a log

An experimental test build, for issue 15: on a Series S 4.0.39 played its music, showed no picture and did not answer the
controller. **Not run on a console yet.** The main fixes have tests that failed before them and pass now, on a PC, without
the game and with Windows' software graphics.

**New certificate:** this package is signed with a different certificate from 4.0.39 and earlier. Install this release's
`LongshotXbox.cer` before `Longshot.msix`, even if you installed an older one. Updating over an older version has not been tried on a
console. If it is refused, do not uninstall the old version before backing up: that can delete your saves and the built game.

**Press Build again after installing it.** A part of the controller's fix and the game's log are in the built game. Your game files
and the optimised copy stay as they are.

## The picture
- None of the launcher's settings reached the game or its renderer: they were put where neither reads them. A Series S ran with a
  PC's output size, memory rings, copies and texture budget in its 5 GB, not at 1280x720 with the low-memory profile. They arrive
  now. This is very likely why there was no picture; only a console can show whether it was all of it.
- The Graphics and Advanced tabs' rows now do something for the same reason. If you changed one before, it takes effect with this
  version; **Reset defaults** puts them back.
- Two settings that keep a PC's memory in its page file are off: a console has none, and the game would have stuttered.
- The launcher's page stays alive until the first picture, and says that the first start can take several minutes with only sound.

## The controller
- The game thought another window was in front and dropped every button. It takes the controller now.
- It asked for a Windows controller file a console may not have. It is given the app's own controller reader now.

## If something still goes wrong
- The game keeps a log on the console: `longshot_log.txt`, in the `Longshot` folder of the storage you build to (on the USB drive,
  beside `launcher.log`, unless you chose Internal). The run before is `longshot_log_previous.txt`.
- With no picture after 1, 3 and 10 minutes, `launcher.log` says how far the renderer got and how much memory is in use. Leave the
  game running for at least 3 minutes, then add both files to issue 15.

## What is still open
- Memory. Where the console does not let the GPU use the game's memory in place, the used parts of it are held twice, and a large
  area may still go over 5 GB. **App type** must be **Game** in Dev Home: an App gets 1 GB.
- With the Grass distance at 4x some grass is drawn white.

## How the package is made
- The release workflow now starts the built renderer as the app does, by its loader, with the launcher's settings, and reads back
  each picture it presents. It also tests that a setting and a controller reach the game.

# Longshot Xbox Series S D3D12 (v4.0.39.0) - the link, the picture, the package

An experimental test build. **Not run on a console yet, and not in the game since these changes.** The renderer's memory
copies, the shader hash and pointer table, the module loader and the launcher's portable parts have tests that pass; the package
is built and checked by the release workflow on Windows.

In short: the on-console build should link, the game should show a picture on a Series S, shaders' results are no longer lost, and
the package is about half its size.

**New certificate:** this package is signed with a different certificate from 4.0.38 and earlier. Install this release's
`LongshotXbox.cer` before `Longshot.msix`, even if you installed an older one. Updating over an older version has not been tried on a
console. If it is refused, do not uninstall the old version before backing up: that can delete your saves and the built game.

## The build: missing symbols and linker `0x20474343`
- `0x20474343` is a C++ exception nobody caught: lld could not start a thread. It starts one for each object it opens, some
  640. The console's own failure was not reproduced on a PC. The objects now go to lld in one archive: 30 thread starts, not
  1,368, in a link of the same size.
- 4.0.36 to 4.0.38 blamed `/threads`, the console's output and the clang driver: none of them was the cause.
- The package's toolchain had 1,698 files under doubly encoded names (`c%2B%2B`): no C++ headers and no `libc++.dll.a` on the
  console. `build.ps1` puts the names right.
- A link that left the C runtime's library out no longer throws the compiled objects away: it links again.

## Everything the build needs is in the package
- `build.ps1` stops when FFmpeg, the headers, numpy or the builder is missing (it warned), and `test/package.ps1` looks for each
  tool the builder and the optimisers use. It refuses 4.0.38's package.
- The builder carried the build machine's own Rust compiler and crates, 262 MB nothing on the console reads: they are out, so
  the package is about half its size and the first build no longer unpacks them on the USB drive.
- The release workflow packs the console's builder. It packed the PC's without windows, which needs controller and USB DLLs a
  console lacks.

## Sound and no picture
- The swapchain was resized with flags it was not made with. That fails, and nothing was ever presented.
- What the console gives an app is asked for as the renderer starts, and used where it is there. The probe's report, an old one,
  is only why each of these has a way round:
- The renderer needed feature level 12_0 and heap indexing (shader model 6.6). It now takes 11_0 and 6.4 too, and then reaches
  guest pointers through a descriptor table.
- Storage buffers and the page table needed a GPU upload heap. Without one, system memory takes its place.
- Where the GPU may not use the game's memory in place (the probe's `0x80070057`), everything a shader wrote was lost, and every
  indirect dispatch and mesh draw left out. The pools then have copies for the GPU, kept in step both ways, word by word where
  both sides write a page. The log says `it gets copies of the pools`.
- Two pools that share a 64 KB block each keep their copy in step, and what a shader writes every frame still reaches the game
  after its pool was copied again.
- A large buffer a shader writes once is no longer lost to the game.
- Keeping the copies in step holds the drawing up less. Measured on a PC's processor, not a console: the longest wait of the
  drawing thread 4.6 ms -> 0.36 ms, 120 overlapping writes sent back 0.72 ms -> 0.21 ms.
- With ray tracing on, grass, foliage and the cascades' meshes were read at the wrong places since the mesh records' memory was
  cut to 32 MB: the shaders now know its size.
- A pool the GPU looked at before the game had filled it stayed empty for it. It is now opened further as the game uses more.
- A mesh draw whose count the GPU writes is no longer left out when that count lies at the end of an opened part of a pool.
- Shaders carry their real hash there, not the BYPASS value an older runtime may refuse.
- Seven debug switches set to `0` were on (`RX_D3D12_WARP32=0` and others): they are off now.
- A renderer that does not start says so on the screen, not only in the log.

## What is still open
- With the Grass distance at 4x some grass is drawn white: the mesh records' memory is 32 MB, for the console.
- The game under the console's 5 GB for CPU and GPU together is not proven, and the pools' copies take memory of their own
  (only for the parts the game uses). The game's code is now read as it runs, not
  committed whole. **App type** must be **Game** in Dev Home: an App gets 1 GB.

## The builder's progress
- The Build screen's bar shows the share done, the files compiled and the time left.

## How the package is made
- The release workflow builds its four parts side by side: 14 to 18 minutes, not 57. It tests the module loader on Windows first.

# Longshot Xbox Series S D3D12 (v4.0.38.0) — console link runs the linker directly

## Console linker `0x20474343` (the 4.0.37 log stack)
- 4.0.37 redirected the link's stdout/stderr to a file, but the log stack was
  unchanged: `ld.lld.exe` -> `libc++.dll!__write_to_windows_console` ->
  `__throw_system_error`. The clang driver's spawned `ld.lld` was still writing
  its diagnostics to the console path.
- The Windows link now runs the exact `ld.lld` command from `clang -###`
  directly (as a response file, since the full command exceeds the Windows
  command-line limit), with its stdout/stderr on `<output>.link.out`. The
  full 623-unit link succeeds on this PC with the packaged app tools, the
  Series S caps (`3.0 GB` limit, `1.5 GB` reserve), and the 4.0.35 temp path.

## Kept from 4.0.34 / 4.0.35 / 4.0.36
- Packaged encoded `libc%2B%2B.dll.a` link fix.
- `TMP`/`TEMP` set to the build work folder for the link.
- numpy `.libs` DLLs beside `python.exe`, no delvewheel directory call.
- BFRES optimiser runs in-process on the console (`LONGSHOT_CONSOLE`).
- Old non-selected `romfs-optimised*` copies are removed when space is short.
- Windows link no longer passes `/threads`; Linux keeps its `--threads` count.

## 4.0.33 trigger fix kept
- Actor 300 / ActorInstanceHeap 220. Market trigger and Kokiri house-exit cutscene
  verified; the Kokiri forest-exit cutscene remains unverified.

## 5 GB status (not met)
- Full-function 300/220 with full RBake remains **5,520 MB** steady Market in the lean
  test profile. The 5 GB / 5,024 MB target remains open.
- The experimental `actor-stream` user mod is not included (it despawned the Market
  gate guard/door trigger; disabled).

# Longshot Xbox Series S D3D12 (v4.0.37.0) — console linker output fix

## Console linker `0x20474343` root cause and fix
- 4.0.36's removal of `/threads:1` did not stop the crash. The new stack shows
  `ld.lld.exe` -> `libc++.dll!std::__1::__write_to_windows_console` ->
  `std::__1::__throw_system_error`, with `Exception Code: 0x20474343`.
- The linker throws while writing its diagnostics to the console under the Xbox
  app. The link runner now sends the linker's stdout/stderr to
  `<output>.link.out` in the build folder, reads it back for the link log, and
  removes the file. This keeps the linker off the console/pipe path.
- With that change the full 623-unit object set links successfully on this PC
  with the packaged app tools, the Series S caps (`3.0 GB` limit, `1.5 GB`
  reserve), and the 4.0.35 temp path.

## Kept from 4.0.34 / 4.0.35 / 4.0.36
- Packaged encoded `libc%2B%2B.dll.a` link fix.
- `TMP`/`TEMP` set to the build work folder for the link.
- numpy `.libs` DLLs beside `python.exe`, no delvewheel directory call.
- BFRES optimiser runs in-process on the console (`LONGSHOT_CONSOLE`).
- Old non-selected `romfs-optimised*` copies are removed when space is short.
- Windows link no longer passes `/threads`; Linux keeps its `--threads` count.

## 4.0.33 trigger fix kept
- Actor 300 / ActorInstanceHeap 220. Market trigger and Kokiri house-exit cutscene
  verified; the Kokiri forest-exit cutscene remains unverified.

## 5 GB status (not met)
- Full-function 300/220 with full RBake remains **5,520 MB** steady Market in the lean
  test profile. The 5 GB / 5,024 MB target remains open.
- The experimental `actor-stream` user mod is not included (it despawned the Market
  gate guard/door trigger; disabled).

# Longshot Xbox Series S D3D12 (v4.0.36.0) — console linker crash fix

## Console linker `0x20474343` fixed
- After 4.0.35 removed the `-lc++` and temp-file failures, the console link reached the
  linker and crashed with `clang-23: error: linker command failed with exit code
  541541187` / `Exception Code: 0x20474343`. That is llvm-mingw's code for an uncaught
  C++ exception out of the linker.
- The console command carried `-Xlink=/threads:1` (the Series S one-job link). The same
  full link on the PC succeeded, and with the explicit `/threads` flag removed the
  pc-hosted console link succeeds with the Series S caps and the 4.0.35 temp path. The
  Windows link no longer passes `/threads`; Linux keeps its `--threads` count.
- 4.0.36's builder carries that change and its launcher carries the 4.0.35 `TMP`/`TEMP`
  work-folder fix.

## Kept from 4.0.34 / 4.0.35
- The packaged encoded `libc%2B%2B.dll.a` link fix.
- numpy `.libs` DLLs beside `python.exe`, no delvewheel directory call.
- BFRES optimiser runs in-process on the console (`LONGSHOT_CONSOLE`).
- Old non-selected `romfs-optimised*` copies are removed when space is short.

## 4.0.33 trigger fix kept
- Actor 300 / ActorInstanceHeap 220. Market trigger and Kokiri house-exit cutscene
  verified; the Kokiri forest-exit cutscene remains unverified.

## 5 GB status (not met)
- Full-function 300/220 with full RBake remains **5,520 MB** steady Market in the lean
  test profile. The 5 GB / 5,024 MB target remains open.
- The experimental `actor-stream` user mod is not included (it despawned the Market
  gate guard/door trigger; disabled).

# Longshot Xbox Series S D3D12 (v4.0.35.0) — link temporary-file fix

## Console link temp fix (the next tester failure after 4.0.34)
- 4.0.34 removed the `-lc++` failure; a full 623-unit console/clone build then reached
  the link and failed with `clang-23: error: unable to make temporary file: Permission
  denied`. The compile had succeeded; only the link driver could not make its temp file
  in the app's temp path.
- Re-linking the same objects with `TMP`/`TEMP` pointed at the build's own work folder
  succeeds, with the Series S memory caps restored (`3.0 GB` limit, `1.5 GB` reserve).
  It is the temp path, not the memory limit.
- The launcher now sets `TMP`/`TEMP` for the builder to `<work>\tmp` and creates it.
  The 4.0.35 package contains that launcher change.

## Kept from 4.0.34
- The packaged encoded `libc%2B%2B.dll.a` link fix.
- numpy `.libs` DLLs beside `python.exe`, no delvewheel directory call.
- BFRES optimiser runs in-process on the console (`LONGSHOT_CONSOLE`).
- Old non-selected `romfs-optimised*` copies are removed when space is short.

## 4.0.33 trigger fix kept
- Actor 300 / ActorInstanceHeap 220. Market trigger and Kokiri house-exit cutscene
  verified; the Kokiri forest-exit cutscene remains unverified.

## 5 GB status (not met)
- Full-function 300/220 with full RBake remains **5,520 MB** steady Market in the lean
  test profile. The 5 GB / 5,024 MB target remains open.
- The experimental `actor-stream` user mod is not included (it despawned the Market
  gate guard/door trigger; disabled).

# Longshot Xbox Series S D3D12 (v4.0.34.0) — console Build and ROMFS optimiser fixes

## Console Build fixed (the 4.0.32 tester logs)
- The game compiled but the link failed with `lld: error: unable to find library -lc++`.
  The app package's llvm-mingw carries `libc%2B%2B.dll.a` / `libc%2B%2B.a` because
  makeappx encodes `+` in MSIX file names, while the builder linked `-lc++`.
  4.0.34's builder links the packaged import library by its actual file name.
- This is the only change to the console builder; its game source is the 4.0.33
  source (4.0.33.0, source c3f70236749f694c), packed with the 4.0.33 pack.

## ROMFS optimisers fixed
- numpy's delvewheel patch called `os.add_dll_directory` on the packaged
  `numpy.libs` path, which the console rejects with `WinError 87`. 4.0.34 puts
  the `numpy.libs` DLLs beside `python.exe` and removes that call, so the BNTX
  downscaler runs.
- The BFRES model optimiser's `multiprocessing.Pool` failed with
  `PermissionError (WinError 5)` in the console's AppContainer. 4.0.34 runs it
  in-process via `LONGSHOT_CONSOLE`; no named pipes are used.
- When the drive is short, the launcher now removes old `romfs-optimised*`
  copies that are not the selected source before copying the new one (the
  testers' 26,045 MB needed / 13,822 MB free error). The selected source is
  never removed.

## 4.0.33 trigger fix kept
- Actor 300 / ActorInstanceHeap 220. The Market -> Hyrule Field transition
  fires and the Kokiri house-exit cutscene `Dm_Kokiri_0050` triggers and
  completes. The Kokiri forest-exit cutscene is still not verified.

## 5 GB status (not met)
- The testers' builds could not be tested at all while the link and the ROMFS
  optimisers were failing; those are fixed in 4.0.34.
- Full-function 300/220 with full RBake remains **5,520 MB** steady Market in
  the lean test profile. The 5 GB / 5,024 MB target remains open.
- The experimental `actor-stream` user mod is not part of this release. It ran
  at Market but despawned the Market gate guard/door trigger; it is disabled.

# Longshot Xbox Series S D3D12 (v4.0.33.0) — Market trigger fix

## Market → Hyrule Field trigger regression fixed
- 4.0.32's Actor 256 / ActorInstanceHeap 96 stopped the Market → Hyrule Field
  transition. 4.0.33 restores **Actor 300 / ActorInstanceHeap 220**.
- 300/96 does not fire the Market trigger and 256/220 crashes at startup;
  300/220 is the minimum verified full-function pair.
- Verified with 300/220: the Market → Hyrule Field transition fires with the full
  actor set, and the Kokiri house-exit cutscene `Dm_Kokiri_0050` triggers and
  completes.
- The Kokiri forest-exit / Hyrule Field leaving cutscene was **not verified** in
  the local harness; the new bridge run could not get past the Save/Continue
  list. It is covered by the same actor-heap fix but has not been confirmed.

## 5 GB status (not met)
- The 4.0.32 figure of 5,149 MB on the standard p46-market save was measured
  with the trigger-broken 256/96 values. It was not a full-function measurement.
- Full-function 300/220 with full RBake measures **5,520 MB** steady Market in
  the lean test profile (4% above 5,149). The app's default profile is heavier
  than that lean profile.
- This release does **not** claim below 5 GB or the 5,024 MB dev-mode ceiling.
  The 5 GB target remains open.
- RBake lightmaps remain full in this release. A tested base RBake downscale
  (Market 5,506 MB steady, 5,491 MB transition) is not enabled because the
  reported save-load regression with downscaled RBake is not resolved.

## Builder
- The packaged no-UI builder is unchanged from 4.0.32: the headless
  `longshot-builder.exe` with the 4.0.31 missing-DLL Build-row fix.
- Packaged builder SHA-256: `de79c6ba77415554d91b0779bd0dea1901ea144d51afafdaec7211b51c5aaa3f`.

## Package
- `Longshot.msix` v4.0.33.0 + `LongshotXbox.cer`.
- Branch `xbox-series-5gb`; tag `v4.0.33.0-xbox-5gb`.
- Previous release: `v4.0.32.0-xbox-5gb` (still available, but it has the
  256/96 Market trigger regression).

## Install
1. Put the console in Developer Mode (the **Dev Mode Activation** app).
2. Install `LongshotXbox.cer` (double-tap -> **Local Machine**), then install
   `Longshot.msix`.
3. Put your own game `.nup` or extracted `romfs`/`exefs` on a USB drive, plug it
   in, and grant the app access when asked.
4. Launch **Longshot**, point it at the game, and start the build.
5. Optimise ROMFS (recommended for memory), select the resulting game folder, and
   build. The first build recompiles the game's code on the console and takes a
   while.

This release contains no game files, keys or executables, and never share the
files the build creates.
