# Texture packs

A texture pack replaces the game's textures with your own images, at any resolution. Longshot swaps them in the renderer
when the game uploads the texture: the game's files, memory and resource size table are not touched, so a pack cannot cause
the endless loading screens that oversized RomFS textures do, and your images are decoded by Longshot, never by the game.

> **Where this stands.** Built: the game side reads packs and recipes at the start, and the renderer swaps the images
> in at upload ([How it works](#how-it-works)). Not yet confirmed in a game run: that every texture is recognised (spike
> S5: [below](#if-a-texture-is-not-replaced)). Packs of authored PNG or uncompressed KTX2 images; a pack may also carry a
> [recipe](#recipes): render targets sized, and an [upscale recipe](#upscale-recipes), a model the launcher applies to
> the player's own textures. The game's half of upscale recipes is built (the recipe checked, the runner's job written,
> its results used); the launcher's runner is not yet.

- [What a pack is](#what-a-pack-is)
- [Changes while the game runs](#changes-while-the-game-runs)
- [Naming the game's textures](#naming-the-games-textures)
- [The images](#the-images)
- [What can and cannot be replaced](#what-can-and-cannot-be-replaced)
- [Two packs, one texture](#two-packs-one-texture)
- [If a texture is not replaced](#if-a-texture-is-not-replaced)
- [Recipes](#recipes)
- [Upscale recipes](#upscale-recipes)
- [How it works](#how-it-works)

## What a pack is

A mod folder (or `.lsmod` package) with a `mod.toml` that asks for `gfx.textures`, and a `textures/` folder of PNG images:

```
mods/
  mooki-hd-grass/
    mod.toml
    textures/
      Grass_A_Alb.png
      Tex/Rock_B_Nrm/Rock_B_Nrm.png
      UI/Layout2Archive/Common.Product.100.Nin_Ounce_NVN2/Btn_A.png
```

```json
{
  "id": "mooki/hd-grass",
  "name": "HD Grass",
  "version": "1.0.0",
  "license": "CC-BY-4.0",
  "permissions": ["gfx.textures"]
}
```

`gfx.textures` is a low permission: a pack can change how the game looks, and nothing else. A pack has no script (`runtime`
and `entry` are left out); a script mod cannot ask for `gfx.textures` yet. Turn the pack on in the Insert menu's Mods tab, or
in the launcher; in a running game it
takes effect [at once](#changes-while-the-game-runs).

**A pack holds your own images only.** Never put the game's textures in it, nor images made from them (an upscale or a
repaint of the game's texture is made from the game's file). The mod portal refuses those (the Modding API spec's 15.4),
and Longshot's rule is that nothing from the game leaves the player's PC. An upscale pack is a recipe the launcher runs on each
player's own game ([upscale recipes](#upscale-recipes)).

## Changes while the game runs

With no restart:

- a pack **switched** in the Mods tab or `profile.json`;
- a pack **added to or removed from** `mods/` (an added one is off until you switch it on);
- an **edit** under a folder mod's `textures/` (an image changed, added or removed), once the folder has been still for
  0.3 s. A development mod (`mod run`) is walked every 2 s.

The packs are read again off the game's threads (the first one of a run makes the texture index, which takes a while),
then the textures already loaded are looked up again, a few each frame, so a change appears over a moment rather than at
once.

These wait for the next start: a pack with a [`recipe.json`](#recipes), a mod that also brings code or other things a
start makes, a new version of a pack (from the store, or a `.lsmod` changed in place), and anything with
`HOS_MODS_WATCH=0`.

## Naming the game's textures

Each image is named for one of the game's textures, in one of two forms:

| File in `textures/` | Replaces |
|---|---|
| `<name>.png` | The texture called `<name>`, when only one of the game's files has a texture of that name (most do: the game keeps one texture a file under `Tex/`) |
| `<file>/<name>.png` | Texture `<name>` of the game's `<file>.bntx.zs`, `<file>` being its path in the RomFS without `.bntx.zs`. Always exactly one texture |

Names are matched without regard to case. Folders may be nested as deep as the file's path needs.

Every texture file of your game is also in its `textures` list ([`Longshot.exe mod data`](tools.md#data), the launcher's
Game data page). The names come from **your own copy of the game**: the texture index, `modcache/texture_index.txt` in the game folder, a
list of every texture of every `.bntx.zs` file, made from your RomFS (it stays on your PC; never share it). The game makes
it at the first start with a texture pack on (the log says how long it took: each texture file's header is read, once),
and again when the game's texture files change. It is plain text, a line a texture, tab-separated: its file, its name,
its format (hex), width, height, levels, kind (`2d`, `array`, `3d`, `cube`), and where its data is in the file:

```
Tex/Grass_A_Alb/Grass_A_Alb.bntx.zs   Grass_A_Alb   2d06   1024   1024   11   2d   4096   1398128
```

The name tells you what a texture is for, as the game's own tools named them: `_Alb` is the colour (albedo), `_Nrm` a
normal map, `_Rgh` roughness, `_AO` ambient occlusion.

## The images

- **PNG**, any resolution up to 8192 on a side, not interlaced. Every PNG colour type and bit depth is read (greyscale,
  palette, RGB, with or without alpha, 1 to 16 bits; 16-bit channels keep their high byte, and a 16-bit image is at most
  4096 on a side). At most 64 MB a file.
- **KTX2** (`textures/<name>.ktx2`, named as a PNG is), uncompressed 8-bit only: `R8`, `R8G8`, `R8G8B8`, `B8G8R8`,
  `R8G8B8A8` or `B8G8R8A8`, `UNORM` or `SRGB` (either is read as the game's texture's colour space, below), one 2D image,
  no supercompression. Its first level is read and the renderer makes the rest, as for a PNG. Basis Universal, BC and
  ASTC blocks, Zstandard or ZLIB supercompression, 16-bit and float formats are refused, the log saying which. (BC kept
  as BC, with the file's own levels, needs an upload path of its own in the renderer: later.)
- **Any size.** The image does not need the game texture's size or shape: the renderer samples it in its place, with its
  own full chain of mip levels made from your image. Keep the aspect ratio of the texture you replace, or it is stretched.
- **On an Xbox, smaller.** The game and your images share 5 GB there: an image over 4096 on a side is not read, one over 1024
  is drawn at the first halving of it that fits (1024 at most), and all the images in use together take at most 96 MB, about
  65 to 135 of 1024 x 1024; past that the other textures stay the game's own. Make the sides multiples of 4: the image is then held
  compressed, in a quarter to an eighth of the memory.
- **The channels are the texture's channels.** Red, green, blue and alpha go where the game's texture has them, and the
  game reads them as it reads its own: a normal map's X and Y in red and green as the game's normal map has them, a
  single-channel texture (roughness, a mask) in red. Look at the game's own texture (on your own PC) to see which channels
  it uses.
- **Colour space follows the game's texture.** An image replacing an sRGB texture (most `_Alb`) is read as sRGB, one
  replacing linear data (normal maps, roughness) as linear: save the image as you would see it, with no colour profile
  conversion.

## What can and cannot be replaced

- **Can:** any plain 2D texture of a `.bntx.zs` file the game loads, sampled as normalized colour data of up to 10 bits a channel (colour, normals,
  masks, UI images).
- **Cannot:** texture arrays, cube maps and 3D textures (the lighting bakes under `RBake_`, the sky); HDR (float)
  textures; textures the game makes while it runs (render targets, text, the map's fog): they have no file and no name.
  The list's long form says `(array: not replaceable)` for the first kind.
- **The game's own texture stays.** The renderer keeps the game's texture for everything but drawing with it (copies,
  render passes, what the game reads back), and stops using your image as soon as the game draws into the texture or
  writes it again.

## Two packs, one texture

The pack lower in the mod list wins, as for files two mods both replace. The log says which: `texture packs: b/pack's
Tex/Rock_B_Nrm.bntx.zs:Rock_B_Nrm takes the place of a/pack's`. A mod that replaces the game's `.bntx.zs` file itself (a
RomFS mod) changes what the texture is: a pack's image then replaces that mod's texture, if its name is still there.

## If a texture is not replaced

`logs/longshot_log.txt` says, at the start:

- `texture packs: <mod>: <n> images, <m> name a texture of the game` and, for each image not used, why: a name the game
  has not, a name two files have (use the long form), an array or cube texture;
- `making the texture index from your game, once` and then `the texture index made from your game: ...`: the first
  start with a pack, or the first after the game's files changed;
- `texture packs: <mod>: <image>: <why> (the game's own texture is drawn)`: the PNG could not be read;

and while the game runs, `vk: texture packs: texture #... : <file>:<name> from <mod>` for the first textures replaced
(`d3d12: texture packs: texture ...` with Direct3D 12, as on an Xbox, where `their images take all of the 96 MB they may` says that there is no
room for more).
A change of the packs logs `vk: texture packs: <n> textures are replaced when the game uploads them` again.

The texture is recognised by its bytes, which is checked against the game's file when it is uploaded. That the two are the
same, byte for byte, for every texture is the part not yet confirmed in a game run (spike S5); a texture whose upload
differs from its file stays the game's own. For Longshot's developers, the run that settles it: start the game twice in one area with `RX_VK_LOG_TEX_HASH=1`,
keeping each run's `logs/longshot_texture_hashes.txt` (the hashes go there, never to the log, which crash reports
carry), and compare each upload's size and hash there with the index's textures' (`modcache/texture_hashes.txt` holds
the numbers of the textures a pack replaces).

`RX_VK_TEX_PACKS=0` draws the game's own textures with packs on, to compare.

## Recipes

A mod that asks for `gfx.textures` may also carry a **recipe**: `recipe.json` beside its `mod.toml`, saying how large the
renderer draws some of the game's own pictures, and, in its `upscale` part, how the launcher makes the player's own textures
bigger ([below](#upscale-recipes)). It is data, and it may be all the mod has (no `textures/` folder).

```json
{ "renderTargets": { "sunShadow": 2 } }
```

| Target | What it is | Sizes | Its setting |
|---|---|---|---|
| `sunShadow` | The sun's shadow maps (its cascades) | 1 (1600 a side, the console's), 1.375 (2200), 1.92 (3072) | Graphics, Shadow resolution |

- **Only targets the renderer already sizes** for a setting of its own are on the list, and a recipe only picks one of the
  sizes that setting has: the scale asked is taken as the largest size not more than it (5% over is taken: `2` gives
  3072). A scale below 1 or past 4, or a target not on the list, is left out, the log saying why.
- **The player's setting wins.** The recipe stands in for the setting's Auto: a player who chose a size gets that size.
- **Two mods, one target**: the later in the mod list wins, and the log names both.
- More video memory: 3072 is about 113 MB against 1600's 31 MB.

The log's line: `recipes: <mod>: sunShadow at 3072 (scale 2 asked) where its setting is Auto`.

## Upscale recipes

An upscale pack cannot ship the game's textures made bigger: they are made from the game's files. It ships a **recipe**
instead, the same `recipe.json`, with an `upscale` part: which model, at what scale, on which textures. Each player's
launcher downloads the model, checks it, and runs it on that player's own textures; what it makes stays on their PC.

```json
{
  "upscale": {
    "model": { "url": "https://models.example.org/4x-foliage.onnx", "sha256": "<the file's SHA-256, 64 hex digits>",
               "format": "onnx" },
    "scale": 4,
    "textures": ["*_Alb", "Tex/Grass*"],
    "settings": { "tile": 256, "overlap": 16, "alpha": "separate" }
  }
}
```

| Field | What |
|---|---|
| `model.url` | Where the model file is: a `https` address (no user or password in it) |
| `model.sha256` | Its SHA-256, lowercase hex: the launcher refuses a file that does not match |
| `model.format` | `"onnx"` or `"safetensors"`: a model's weights, never a format that can carry code (a pickle, `.pt`, `.pth`, `.ckpt`) |
| `scale` | 2, 3 or 4 |
| `textures` | 1 to 256 patterns of the textures to upscale: a glob (`*`, `?`, any case) of a texture's name (`*_Alb`), or with a `/` of `<file>/<name>` (`Tex/Grass*`, `UI/*`), as the [texture names](#naming-the-games-textures) are |
| `settings.tile` | The runner's tiles, px a side (64 to 2048; 256 when left out) |
| `settings.overlap` | Their overlap, px (0 to 128, under half a tile; 16) |
| `settings.alpha` | The alpha channel: `"separate"` (upscaled apart, the default), `"model"` (through the model with the colour), `"keep"` (stretched) |

What happens on the player's PC:

1. At the start the game checks the recipe (each refusal in the log, `recipes: <mod>: ...`) and, with the player's texture
   index, writes the runner's **job**: `modcache/upscale/<owner>__<name>/<job>/job.json`, `<job>` a number made from the
   whole recipe (a changed recipe is a new job). It names the model, the scale and settings, and each texture the patterns
   match (plain 2D ones only) with its file, name, format, size, the image to write for it, `textures/<file>/<name>.png`,
   and the game's own picture of it to read, `in/<file>/<name>.png`, and what it all comes to (`pixels_in`, `pixels_out`),
   for the launcher to show the size and time before the player starts it. The pictures are written first, off the game's
   start, then `job.json` last: level 0 of each texture, from the file the game is served (another mod's file in the game's
   place is what is upscaled), decoded to 8-bit RGBA with its values as stored (an sRGB texture's bytes, unconverted; a
   one-channel texture as grey, a two-channel one in red and green). A picture made at an earlier start from the same file
   is kept. The log says `texture packs: <mod>'s upscale is not made on this PC yet`, then
   `<mod>'s upscale: its job is written for the launcher's runner`; the game's own textures are drawn until it is made.
   What a job leaves out, the log saying how many: a texture that would be made over 8192 a side (the game would not use
   the image), what is past 268 million input pixels a job (`2^28`: the textures in the index's order, by name), and a
   format the game cannot decode for the runner (float, signed or 16-bit: a pack's image cannot replace those either).
2. The launcher's runner (not built yet) reads the job, downloads the model, checks its hash, and runs it confined: it
   reads the job's pictures (`in/`) and the model, writes the images into the job's `textures/`, and has no network. It writes
   `done.json`, `{ "key": "<job>" }`, last.
3. At the next start the game finds `done.json` with its job's key and uses the job's `textures/` as the mod's pack: the
   log says `texture packs: <mod>'s upscale (job <job>): N images, M name a texture of the game`. The mod's own
   `textures/` (authored images) win over the upscaled ones, texture by texture.

The game never runs a model and never fetches anything for a recipe. A recipe is data, and may be all a mod has (no
`textures/` folder). A mod has one upscale recipe; 64 mods at most have one.

## How it works

For Longshot's developers: [the architecture's Texture packs replace at upload](../dev/reference/architecture.md#texture-packs-replace-at-upload)
has the renderer's rules and [architecture: render-target recipes](../dev/reference/architecture.md#render-target-recipes)
the recipes'. The game side's code is `game/crates/content`'s `textures` (the index, the numbers, `recipe.json`, an upscale
job) and `assets::ktx2`, `game/crates/api`'s `textures` (the start) and `game/crates/longshot-game`'s `textures` (what the
renderer is given, and the upscale job's thread).
