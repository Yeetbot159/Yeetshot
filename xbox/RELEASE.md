# YeetShot Xbox Series S and X D3D12 (v4.4.1.0) - Memory-limit, pipeline store and ROMFS tool fixes

> **The only official website is [yeetshot.com](https://yeetshot.com), and the only official documentation is
> [docs.yeetshot.com](https://docs.yeetshot.com).** YeetShot's downloads are the releases of this GitHub repository. No other site is ours.

An experimental build. **No console has confirmed what is new here yet**: it was tested on a PC only. If something goes wrong, the last section says what to
send. Everything in [4.4.0](https://github.com/Yeetbot159/Yeetshot/releases/tag/xbox-v4.4.0) is in it.

On an Xbox in Dev Mode `Longshot.msix` is all you need: players installed it without the certificate. `LongshotXbox.cer` is for a Windows PC.
Install it over the version you have. Do not uninstall YeetShot first: that deletes its settings, your saves, and your game if the Build storage is Internal.
Then press **Update** on the Play tab. An update from 4.1.0 or later keeps the shaders your console has made.

## Fixes in this nightly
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

## If the picture freezes, or YeetShot closes
Send the newest file in `Longshot\crash_reports`. If there is none, or the picture only froze, send `longshot_log.txt`,
`longshot_log_previous.txt` and `launcher.log` from the drive's `Longshot` folder, or paste the lines with
"MB in use", "no room for", "refused the renderer memory", "has no", "FATAL" and "device lost", those with "standing still" and "is not made after", and the last 40
lines.
