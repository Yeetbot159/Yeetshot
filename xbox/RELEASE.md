# YeetShot Xbox Series S and X D3D12 (v4.3.0.0) - A benchmark, fewer crashes and a build that finishes

> **The only official website is [yeetshot.com](https://yeetshot.com), and the only official documentation is
> [docs.yeetshot.com](https://docs.yeetshot.com).** YeetShot's downloads are the releases of this GitHub repository. No other site is ours.

An experimental build. **No console has confirmed what is new here yet.** Players have run some of its test builds, but the newest parts were tested on a PC
only: the benchmark of 5 areas, the owl's fix in Hyrule Field and the linker that can't be stopped. If something goes wrong, the last section says what to send.
Everything in [4.2.0](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.2.0) is in it.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab. An update from 4.1.0 or later keeps the shaders your console has made.

## Very bright spots in the picture (issue 41)
A player on a Series S saw very bright spots. Some things are drawn while they read the very picture they are drawn into. On a console such a read can
return garbage. That player's log has about four of these in every picture, and far more while walking.
- **They now read a copy of the picture instead.** This is a possible cause, not a proven one.

## Water, characters or Link far too bright (issue 44)
The game first draws where a thing is, then its colours. While the console still made the shader for the colours, YeetShot drew the first part alone, and the
bright sky was painted into the shape. On a Series S dozens of things were left out of every picture for that reason.
- **A thing now appears once its colours can be drawn.** Until then it is missing, not white. This fits what a player saw, but no console has confirmed it. If
  something is still too bright, please say what.

## Black flashes (issue 45)
A shadow map tells the light what stands in its way. When one was missing, as happens while the memory is full or shaders are still being made, everything
that light reaches counted as in the shade. A Series S's log had 10 to 35 such reads in every picture in its last minutes, the sun's own maps among them.
- **A missing shadow map now means no shadow, not darkness.** This fits the black flashes a player saw, but no console has confirmed it.

## Trees without leaves
The game draws two small blocks of noise while an area loads, and uses them to blend trees in the distance. The D3D12 renderer left that out, on every console:
all ten logs looked at, from a Series S and a Series X, say so.
- **They are now drawn.** On a PC the same gap left trees bare at some distance. What else it changes on a console is not known yet.

## Less work for the processor in every picture
YeetShot copies what the game writes to memory over to the graphics processor. On a Series S that took about 10 ms in every picture, and a picture has 16 ms
at 60 a second. Most of it looks like one question to the system, asked again for every small piece.
- **It is now asked once for all the pieces.** How much time this saves on a console is not known yet. The log now shows it.

## A crash when the memory is full (issue 46)
A Series X ran for 54 minutes, then closed in the pause menu, with 5,114 of its 5,120 MB in use. The console's own shader compiler can hold hundreds of MB
for one large shader. When one took over a minute, YeetShot stopped counting it and started the next beside it, with 190 MB left. Both together used that up in
eight seconds.
- **No large shader is started any more when the memory is nearly full.** It is made once there is room again. Until then what needs it is missing from the
  picture, and the log says how many wait. Small ones go on.
- **They no longer wait without end.** On a player's first visit to Hyrule Field the memory was at 4.8 of 5.0 GB all the way, and the owl had eyes but no body
  for its whole scene. When large shaders wait, YeetShot now lets go of what is out of sight to make room for them, and after 20 seconds starts one if it still
  fits. We think this is why the owl was missing; a log from that place will tell.
- This closes one way to run out of memory, not all of them. No console has run it yet.

## Crashes without a word (issue 42)
On a Series X the game stood still for five seconds while a new area loaded, and was gone. Its memory was not full, and the log said nothing.
- **Shaders now have as much stack memory to be made in as on a PC: 8 MB.** On the console it was 1 MB, which a large shader can use up, and then the game
  ends just like this. Whether that was the reason is not proven.
- **If it does run out, the log and the crash report now say so.** Until now nothing could.
- **The report no longer blames the console for such an end.** Three of that Series X's crashes stood still for the same five seconds, which is how a console
  ends a program that crashed: it saves a crash dump first.
- **The reason can now be read out of that dump.** The Dev Portal lists it under Crash data. Download it to your PC and run
  [`crash_dump.py`](https://github.com/Yeetbot159/Yeetshot/blob/xbox-series-5gb/xbox/tools/crash_dump.py) on it. **Never post the dump itself**: it is a copy of
  the game's memory. What the script prints is only the error and where it happened.

## The end of a build no longer looks like a failure (issue 43)
At the end YeetShot joins the game's 623 files. Its first try never worked on a console and said so on the screen. The second try worked, but first copied over
1 GB, for minutes on a USB drive, without a word. A player restarted the console there, three times.
- **The first try is gone on the console**, and with it its message.
- **The screen says how far the copy is**, when the drive writes the last of it, and when the linker runs. Please let it finish.
- **A slow drive now gets its time.** YeetShot stopped every linker after 20 minutes. A USB drive that copies 5 MB a second can need longer. It now stops one that
  did nothing for 20 minutes, and one that works after two hours at most. The screen says each minute whether it works.
- **A linker that stands still is noticed after 3 minutes.** On a Series X it worked for one minute and then did nothing at all, on the internal drive as well.
  YeetShot now stops it and links again with one thread. If the app was closed in the middle of a link, the next build does so from the start. Why it stands
  still is not known yet. One Series X that failed three times linked with this version. The log says how far it had come.
- **A linker that can't be stopped no longer ends the build** (issue 47). On a Series X it worked for about a minute, stood still, and did not go away when it
  was stopped; YeetShot told the player to restart the console, and the next build went through. The next linker, with one thread, now starts beside it after 2
  minutes if there is memory for both. The game is then finished, and the screen asks you to restart the console before you play. One that is writing the game
  gets 9 minutes, as it may only wait for the drive. Why it stands still is still not known: the log now says how far it had come and how much memory it held.
- **A first step that stands still says so.** On a Series S "Reading your game files" stood 20 minutes at 0.0%. It is usually short, so each minute past the first
  is now told, with whether it still works, and after 5 minutes of nothing what to do: restart the console and build again. Why it stood still is not known.
- **The log of the build before is kept**, as `build.previous.log` beside `build.log`. Building again wrote over the log that said where it had stopped.
- If your USB drive is slow, **Build storage: Internal** is much faster at this step. The first build there compiles everything again.

## Saving pipelines did not work on one Series X (issue 42)
Since 4.2.0 Precompile tests whether your console can save its pipelines. A first Series X has tried, with a test build: its graphics driver gave up, and
YeetShot turned saving off by itself. **On such a console press Precompile each time you open YeetShot**, before you play. It then holds them in memory
until YeetShot closes. On that Series X all 4,076 for the game's compute shaders took 14 minutes. Whether other consoles can save them is not known yet.

## Freezes while something new comes into view (issues 41 and 42)
In two long sessions the picture stood still 539 and 689 times, up to 8 s each, until the console's driver had made a pipeline. Often that was for
one object. YeetShot can leave an object out until its pipeline is there, but not in a picture part that looked new, and near the memory limit the console's
are made again some 250 times a second, so many looked new.
- **An object in a part the game redraws in every picture no longer stops the picture.** It is missing for a moment instead. This also goes for things drawn
  against their own depth, which always waited.
- **The log says what the picture stood still for**: look for `the picture stood still`.
- How much smoother this is on a console is not known yet. In busy places the game is also slow without any freeze, as the processor is fully used: that is
  another cause, and not solved.

## Precompile left out most of what the game draws with (issues 41, 42 and 45)
On a console that cannot save pipelines, Precompile made only those of the compute shaders. Everything the game draws with was made while you played, again
after every start: one Series X made 3,527 in one session. Things are missing from the picture until theirs is made, and the game can stutter meanwhile.
- **Precompile now makes those too**, as many as fit in memory. It makes the ones your console asked for in earlier sessions. So play once, and the places
  you have been to are ready after the next Precompile. A place you have not seen is still made as you get there.
- **Fewer are needed.** About half of those 3,527 differed only in a tiny depth offset. Offsets within 3 % of each other now share one.
- **The compute shaders use six threads instead of three**, once the largest are through. That should shorten the 14 minutes.
- None of this has been timed on a console yet. The log's lines with `the preparation:` say how many were made and how long it took.

## Memory: a question to your console (issue 44)
On a Series S the game fills all the memory it may have. Textures then stay away and shaders are made one at a time. About 550 MB of the game's memory is there
twice, as the console refuses the way YeetShot asks to share it with the graphics processor.
- **Precompile now tries once whether another way works.** It changes nothing in the game yet. Please send the log's lines with `shared memory:`.

## A benchmark in the menu
**Debug tab, Benchmark:** choose 30 seconds, 1 minute or 3 minutes, close the menu and play. It shows the average frame rate, the 1% low, the longest frame and
how often the picture froze, next to your last result. The same is in the log as lines that begin with `benchmark:`, so you can copy them into a report. Walk the
same way each time when you compare two settings. Opening the menu stops it.

**Or choose 5 areas, and it plays by itself** for about five minutes:
1. It copies your saves.
2. It takes Link to Kokiri Forest, Hyrule Field, the Market, Goron City and Zora's Domain and runs around in each. The first one he enters on foot, through
   the gate, so that a normal loading screen is timed too.
3. It writes everything down: each area's frame rate, its longest freeze, the loading times, and where Link was and how it ran every second. You find the
   report in `Longshot\benchmark_reports` on your drive. It holds no game or save data, so you can attach it to an issue.
4. It puts your saves back as they were. **Load your save afterwards** to go on from where you were.

You can stop it at any time by opening the menu; your saves are put back then too. If the game closes during it, nothing is put back by itself: the copy is in
`save\.benchmark`, and YeetShot's own backups from each start are in `Longshot\save-backups`. It has been tested on a computer without the game, not on a
console yet.

## Play reminds you of Precompile (issue 43)
After a crash a player pressed Play without Precompile. The Deku Tree was very dark, and some of its textures came in minutes later.
- **Play now says once that nothing is precompiled since YeetShot opened.** Press Precompile first, or Play again to play without it. A console that has saved
  its pipelines is not asked.

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "no room for", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
