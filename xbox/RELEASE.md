# YeetShot Xbox Series S and X D3D12 (v4.1.1.0) - The picture's size, and fewer stops

An experimental build. **No player has confirmed on a console yet that Kokiri Forest shows and stays open.** What is below comes from
players' logs, and was tested on a PC with the console's limits. If something goes wrong, the last section says what to send.
Everything in [4.1.0](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.1.0) is in it: Precompile, the sharper picture, and AMD FSR 3.1.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab.

## The picture
- **The game draws at the size you chose in the launcher.** A Series S set to 1280x720 drew at 1536x864 from its second start on (issue 31).
  The game's own menu has a Profile row, and its Handheld choice, which the Minimum quality preset picks too, has a size of its own. That is
  44 % more pixels, and more memory. The console now always starts the game as docked, at the launcher's size.

## The black or frozen picture (issues 29 to 32)
- **An update no longer brings back a black picture you had already got past.** YeetShot leaves a shader out once the console's graphics
  driver stopped in it, but each new version forgot that and stopped there once more. It now remembers the shader itself, for as long as the
  driver is the same. A shader that a new version makes in another way is tried again, and so is one that failed as the memory ran out.
- **Shorter stops as an area loads.** A Series S log shows the picture standing still for 160 seconds in Kokiri Forest: the game waited for
  one slow shader after another, up to 20 seconds for each. All the waits of one picture now share those 20 seconds. What is not made by
  then is missing at first and appears when it is done.
- **YeetShot no longer closes when the console has no room for one more thread** while it makes shaders. The others go on.

## The log
- It says how large a slow shader is, and names a step of the renderer's own that the console takes long over.

## If the picture still freezes, or YeetShot closes
Send `longshot_log.txt`, `longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"standing still", "is not made after", "is left out" and "device lost", and the last 30 lines with "d3d12".
