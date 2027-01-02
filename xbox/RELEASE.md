# YeetShot Xbox Series S and X D3D12 (v4.5.0.0) - Fixes for white ground, black flashes and things that do not load

> **The only official website is [yeetshot.com](https://yeetshot.com), and the only official documentation is
> [docs.yeetshot.com](https://docs.yeetshot.com).** YeetShot's downloads are the releases of this GitHub repository. No other site is ours.

An experimental build. **No console has confirmed what is new here yet**: it was tested on a PC only, without the game. If something goes wrong, the last section says what to
send. Everything in [4.4.0](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.4.0) is in it.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab. **After this update run Precompile once more** (Advanced tab): the shaders your console
has made are most likely made again this one time. Every update did that, which was our mistake; from this version on an update should keep them.

## White ground, black shadows, black flashes and things that do not load (issues 83 and 90)
Two players' logs, a Series S and a Series X, showed the same thing: the memory was full for most of the session, and YeetShot then left things out. Three changes:
- **Too bright ground and pitch black shadows:** the images that hold the game's soft shadows and sunlight found no room. They then counted as "no light at all", and the
  game brightened the dark picture until the ground was white. These images now find room first, and one that is still missing counts as "all of the light".
  The same missing images are behind black flashes in those logs.
- **Invisible blocks, missing ground and objects:** to save memory YeetShot threw away what Precompile had made, thousands at a time. That freed almost nothing, and the large ones
  could not be made again in so little memory. The large ones now stay.
- **Textures that never loaded:** some, up to 64 MB each, no longer fit once the memory was full, and were left out for the whole session. Now they are shown blurred until there is room,
  then sharp.
- **Shared pipelines from three more players** are in this version, and none are left out past 8,000 any more. Run Precompile to get them.

Not solved: the memory still gets full, the frame rate in Hyrule Field is still low, and the cause of the crash in issue 90 is not known.

## New, and off until you turn it on
- **Occlusion culling (test)** on the launcher's Advanced tab: the game leaves out what the graphics processor says is hidden, which may be faster. It is not finished:
  things may vanish. If they do, turn it OFF, look at the same place again, and tell us both.
- **Ground tiles (test)** on the same tab: for ground that looks garbled or wrong after you ride far and come back. Look at the same place with it OFF and ON, and tell us both.

## Also new
None of these was seen on a console yet.
- **A white haze over the whole picture** (fog, sky and ground far too bright) should be gone: the fog read nothing where it looks for its light, when the console held the game's
  memory in pieces. If you still see it, send `longshot_log.txt`: it says whether there was room for the fix.
- **A white screen is explained in the log**: `longshot_log.txt` now says how bright the game made the picture, before and after it went white. This does not fix it yet; it finds the cause.
- **Pictures the game copies into its own memory** at some changes of scene are really copied now. They were left out before.
- **Clears stay inside the part of the picture the game names**, and clears of single colours are made. Both were wrong or left out before.
- **Texture packs work here**: a mod that brings textures of its own is shown with them, held to a small part of the console's memory.
- **A mod's picture effects work here**: the CRT filter and Colour vision in the Insert menu. Without one on, nothing changes.
- **A mod's screenshots are written**, one at a time, so they don't fill the memory.
- **The Insert menu knows your screen's refresh rate and which upscaler runs**; on a PC with an Intel card XeSS can be chosen again.
- **Draws whose size the GPU works out itself** are drawn. No log has shown the game using one yet.

## Memory
- **Updates should keep your shaders from now on:** YeetShot took each update for a new shader compiler and threw away everything Precompile had made, so the game made its
  shaders again while you played, just when memory is shortest. A player's game closed near Hyrule Castle two minutes in, right after an update.
- **Shaders that wait to be made hold less memory:** hundreds could wait at once, each with its data. Now only so many wait. We have not seen on a console how much it saves.
- **Fewer short freezes when memory is nearly full** (we think): the count of the memory in use held up everything else for a tenth of a second at a time.
- **About 36 MB less in use on a console:** the texture decoder kept 32 MB for good and now begins with 4, and a table of addresses lost 8 MB that were never used.
- `longshot_log.txt` says every minute how much memory is held in small, middle and large pieces, to find what else can go.

## More fixes
- **Black flashes with the map and hearts still there:** close to the memory limit YeetShot threw the picture's working images away and made them again for
  every picture, and counted each new one as more memory without taking the old ones off. So it refused new ones though there was room, and the picture stayed
  black until the next count, up to half a second later. Freed memory now counts as free at once, and the last pictures' images are used again.
  Not seen on a console yet: tell us if the flashes are gone.
- **A black scene after such a refusal:** a depth image made late started as "everything is hidden". It now starts as "nothing is in the way".
- **The log catches a black flash:** if the scene still goes black for a moment, `longshot_log.txt` gets a line `the 3D scene was black for ... ms` that names what
  was missing in that picture. Please send it.
- **Things that stayed missing after the memory was full:** a draw whose pipeline there was no memory to make was left out until you started YeetShot again.
  Now it is made as soon as there is memory. The same goes for data the game wrote into a part of its memory that had no copy yet: it is copied once there is room.
- **Keeping track of memory the graphics processor wrote when the copy cache is full:** if a new copy replaced an older one while that safety cache was full,
  it stopped tracking writes for that range even after the older copy finished. It now tries again once finished or dropped copies free space.
- **Textures that run out of memory:** when creating a texture failed with out-of-memory, YeetShot could leave an empty entry behind and keep missing that
  texture until it was evicted. It now waits briefly before trying again and clears the empty entry.
- **Pipeline store lock on a second check:** if the pipeline store retried opening its file in the same run, it tried to take a second lock and refused its own
  file. It now keeps the lock it already holds.
- **Opening a folder when memory is tight:** reading a folder's extra entries now waits at the memory limit instead of crashing if the allocation is refused.
- **ROMFS tools reading `.nup` files:** four tools (`compress_all_models.py`, `compress_extra_assets.py`, `bntx_downscale.py`, `bntx_ui_hq.py`) now handle
  entries that the index reader already decompressed, and `bntx_ui_hq.py` loads the bundled `zstandard` helper properly in isolated Python mode (`-I`).
- **Model optimiser memory-pool header:** `bfres_model.py` now checks that the full 16-byte memory-pool info fits in the file and updates it at its own offset
  when rebuilding a model instead of writing to a fixed offset.
- **Movie decoder shutdown and tight memory:** movie decoders now wait for memory if needed when starting instead of stopping right away, remove themselves and
  their image pools from the lookup table before freeing them, only mark guest memory written when rows were actually copied, and guard a debug log array index.
- **Graphics driver handle locking and range checks:** `nvdrv.c` now locks handle lookups and frees across concurrent calls, skips empty sorting/copying when no
  GPU ranges exist, and checks for integer overflow/underflow in GPU remap and buffer-mapping requests.
- **Split memory pool locking and folder size check:** `pool_grow()` now updates a split pool's part list while holding `opened_mu`, and `folder_bytes()` ignores
  files whose size cannot be read instead of adding an error value.
- **Large copied memory pools skip all-zero blocks:** on consoles where the GPU uses copies of game memory, large pools (16 MB or more) leave pure-zero 64 KB
  blocks out of the copy until the game writes to them (`RX_D3D12_COPY_SKIP_ZERO=0` turns this off). A logged Series S pool held 70.8 MB of zeros out of 149.6 MB.
- **Large compute pipelines stop piling up under memory pressure:** when compiling or stuck large pipelines leave too little room below the console limit,
  another large pipeline waits instead of pushing memory past the limit, while small pipelines and translations keep running. Front-end shader translation
  also defers cleanly at memory level 3.
- **Xbox UWP crash logging:** the launcher now registers a last-chance exception handler writing faulting module and offset directly to `launcher.log`
  (including `pe_loader`-loaded `longshot_game.dll` and `longshot_d3d12.dll`), and the host logs hardware exceptions on UWP without forcing a restart on
  caught exceptions. `pe_loader` also pins the chunk before a vectored exception handler so crash logging stays in memory on stack overflow.
- **Shared pipelines:** packed 3,769 pipelines from the owner's Series S run (`assets/pipeline_states/d3d12/Yeetbot159.txt`) alongside community pipelines gathered from issue 60.
- **Sync object table and multi-wait checks:** `insert_locked()`, `LinkMultiWaitHolder`, and `MoveAllMultiWaitHolder` now stop cleanly with an out-of-memory
  error instead of writing through NULL when table/link growth fails (without waiting while holding sync locks), and `UnlinkMultiWaitHolder` reads `h->mw`
  under `mw_lock`.

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "no room for", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
