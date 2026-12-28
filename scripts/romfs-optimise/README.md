# ROMFS optimiser — drop the top mip of every texture

Makes a Longshot game's textures much smaller, which reduces both VRAM and RAM. It works on
**your own** extracted romfs; nothing here contains or downloads game data.

Measured on this PC: three successive drops took the market's textures from **1,610 MB to 191 MB of
VRAM** and dropped working-set RAM to under 5 GB with the `HOS_WS_CAP_MB` switch. Each drop removes
the largest mip of every texture, which is about **70 % of that texture's bytes**.

## You need

- Your **own** extracted romfs, e.g. `longshot-builder extract-romfs --game <your.nup> --out <dir>`
- That romfs's own dictionary: `<romfs>\Pack\ZsDic.pack.zs` (it ships with your dump)
- Python 3.14, or an older Python 3 with `zstandard`: `pip install zstandard`

## Run it

The Xbox app's **Optimise ROMFS** row and the PC program (`scripts/pc/romfs_optimise_gui.py`, or `romfs_optimise.py` without a
window) do every step, in this order, on a copy: the textures of one mip made smaller, the mip drops, the heap sizes, the
models, and the game's size table lowered by what each file lost (`size_table.py`). The mip drops alone:

```
set ROMFS_ROOT=D:\path\to\your\romfs
python scripts\romfs-optimise\bntx_mipdrop_batch.py "D:\path\to\your\romfs" "<out dir>" --jobs 8 --passes 2
```

Re-compresses with the same dictionary id as the original, so the game reads it exactly as before.

`--passes N` drops N mips in one run, and leaves the same files as N runs do. Two is a good balance (one is subtle, three is
visibly softer; the Xbox app drops five). Point the launcher/game at the output folder. With `LONGSHOT_PROGRESS=1` each
optimiser prints how far it is (`progress: 120/5600`), which the programs' bars read.

`bntx_downscale.py` makes the interface's pictures smaller by averaging their pixels (`ui_shrink.py`, which needs
`texture2ddecoder`; the Xbox package carries it). Without that module it leaves blocks of 4x4 pixels out, as it does for every
other texture, and says so: pictures come out torn into squares.

`bntx_downscale.py` goes before the mip drops, not after: it takes its files from the romfs it is given, and would bring the
mips of a file with both kinds of texture back. `tests/test_romfs_optimise.py` checks these on made-up files.

## Provenance and licence

- `bntx_mipdrop2.py` — the BNTX mip-drop transform. This project's own code (`struct`, `sys` only).
- `bntx_mipdrop_batch.py` — the batch driver over a romfs tree. This project's own code.
- `size_table.py` — the size table step. This project's own code; the idea is [Oot-GonDog](https://github.com/sthifen/Oot-GonDog)'s (MIT).
- `hookymod/` (`zs.py`, `native.py`, `sarc.py`, `util.py`) — **[HookyMod](https://github.com/NuxsGit/HookyMod)** by
  **NuxsGit**, under the **HookyMod Noncommercial License 1.0** (`LICENSE-HookyMod.txt`, included here). Vendored into
  this tool with NuxsGit's **express permission**, who has stopped maintaining the project. That permission covers this
  use only; the license's terms still apply to the vendored files.

The dictionary (`ZsDic.pack.zs`) is extracted from the player's own game dump. It is **not** part of
this repository and must never be committed — the repo gitignores `*.nup`, `romfs/` and `exefs/` for
that reason.
