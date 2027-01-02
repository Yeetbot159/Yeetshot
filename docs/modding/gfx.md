# Screen effects

> **Preview.** The renderer draws them, and it is tested without the game (the template's check, the game side's list,
> the renderer's taking of it, the fake game); not yet seen in a game run. What a run must confirm is at the end of this
> page.

A mod can run **its own GLSL fragment shader over the picture**: a colour grade, a sepia print for photos, a vignette, a
CRT look, an underwater tint. The renderer draws it as one full-screen pass at the point the mod names, before or after
the upscaler, and always before the game's HUD. The shader sees the picture and its own params, nothing else, and
nothing reads its output back into a script. This is `longshot/gfx` (the Modding API spec's 10.3), with the permission
`gfx.shader`. Shapes and the mod's own glTF models drawn inside the scene (lines, boxes, billboards, `model`) are its
world layer: [World drawing](world.md).

```js
import gfx from "longshot/gfx";

using tone = gfx.effect({
  shader: "effects/tone.glsl",          // in the mod's folder: the game compiles it
  at: "afterUpscale",                   // or "beforeUpscale", "beforeHud"
  params: { amount: 0.6, tint: [1.07, 0.74, 0.43] },
});
tone.set({ amount: 0.8 });              // some params, by name, from the next frame
tone.setEnabled(false);                 // off: it costs nothing then
tone.info();                            // { at, enabled, state, reason, gpuMs }
```

The example mod [sepia-photo](examples/sepia-photo) is all of this in thirty lines, with its tests.

## The template

A shader is an ordinary GLSL 4.50 fragment shader with this interface, and only this:

```glsl
#version 450
layout(set = 0, binding = 0) uniform sampler2D scene;   // the picture: linear colour, 0 to 1 (past 1 with native HDR)
layout(location = 0) in vec2 uv;                        // 0 to 1 across the picture, 0 at its top left
layout(location = 0) out vec4 color;                    // what the pixel becomes (its alpha is not kept)
layout(push_constant) uniform Params {                  // the params, by name: float, vec2, vec3, vec4; 128 bytes in all
    float amount;
    vec3 tint;
} params;

void main() {
    vec3 c = texture(scene, uv).rgb;
    float y = dot(c, vec3(0.2126, 0.7152, 0.0722));
    color = vec4(mix(c, y * params.tint, params.amount), 1.0);
}
```

- **`scene`** is the picture at the effect's point, in **linear colour** at both points: the renderer squares the upscale's
  input (which the game keeps square-root encoded) before your shader and encodes it again after. Sample it with
  `texture` (a linear filter, edges clamped) or `texelFetch`; `textureSize(scene, 0)` is the picture's size in pixels.
  `gl_FragCoord` is there too.
- **`params`** is optional: a `push_constant` block of `float`, `vec2`, `vec3` and `vec4` members, at most 16 of them and
  128 bytes laid out as GLSL lays them (a `vec3` starts on 16 bytes). A mod sets them by the members' names: a number for
  a `float`, a list of 2 to 4 numbers for a vector. Those never set are 0.
- **Nothing else**: no other sampler (the [scene's depth](#the-scenes-depth) at binding 1 for an effect that asks for it;
  an [output effect](#output-effects)'s pass may have up to four), no uniform or storage buffer, no storage image, no specialization constant, no
  `discard`, no atomics, no barriers, no second output. Whatever you write to `color` is the pixel (the picture keeps no
  alpha: B10G11R11, or RGBA16F with native HDR).
- **Loops are counted**: each is a `for` loop over a whole-number counter with constant bounds, as
  `for (int i = 0; i < 16; i++)` (`<`, `<=`, `>`, `>=` or `!=`; `++`, `--`, `+=` or `-=` a constant), whose counter the
  body leaves alone (`break` and `continue` are fine). At most 1,024 turns a loop, and 1,024 in all through loops inside
  each other, a function's loops counted where it is called. `while`, `do`, a float counter or a bound read from a param
  is refused. No recursion (the compiler refuses it already).
- One `main`, as many functions of your own as you like, and every built-in function of GLSL.std.450 but `modf` and
  `frexp` with an `out` parameter (their struct-returning forms are fine).

The check is on the compiled SPIR-V (`gpu/vk/fx_spirv.h`), in the host when you call `gfx.effect()` (an `ArgumentError`
says what broke the template, in words) and again in the renderer before any driver sees it.

## Compiling

**The game compiles your shaders.** Ship the `.glsl` alone: when the mod makes the effect, the game compiles the file
with the shader compiler it has inside (shaderc, glslang inside: nothing to install, on any PC), as a fragment shader
for Vulkan 1.0, and keeps the result in its shader cache folder (`mod-effects/`), by the source and the compiler. Only
the first start after a `.glsl` changes, or after an update brings another compiler, pays for the compile. The template
check runs on what it compiled, every time. A shader that doesn't compile is the mod's error, with its file and line
(`effects/tone.glsl:3: error: ...`), in the log and the Mods tab: that effect is off, and the game and the mod go on.
A mod's package carries no `.spv` (`mod pack` leaves them out), and one beside the `.glsl` is not read.

`Longshot.exe mod shaders [folder]` ([shaders](tools.md#shaders)) compiles every `.glsl` in the folder with the same
compiler, so you see an error, or the template's reason for refusing a shader, before you start the game. It writes
the `.glsl.spv` beside each, for a look at the SPIR-V; `--check` compiles without writing.

Longshot's own mods (the CRT filter, Colour vision) are the exception: their effects are compiled when Longshot is
built (the `gen-shaders` crate), and the system mods' trust hash covers them ([system mods](system-mods.md)).

## Where it runs

| `at` | The picture | Size | Notes |
|---|---|---|---|
| `afterUpscale` (default) | The upscaled scene | Output | After DLSS, FSR, XeSS, the game's own network or Off, before the HUD. Frame generation's made frames carry it |
| `beforeHud` | The same | Output | The last moment before the game's HUD. In this game the HUD is drawn right after the upscale, so this is `afterUpscale`'s moment, after the `afterUpscale` effects |
| `beforeUpscale` | The 3D scene, before any upscaler takes it | Render size | What the upscaler then sharpens and keeps from frame to frame: a grade here is upscaled, a grain or a scanline is smeared by a temporal upscaler, so those go after |

- **On the Xbox** (the Direct3D 12 renderer) all three are drawn, `beforeUpscale` at every Render resolution. An effect that asks for the scene's depth is
  not yet: its `info().state` is `unsupported`, with the reason.
- Effects of one point run in the mods' load order, then the order they were made in; `beforeUpscale` ones first.
- They run only where the game draws its 3D scene through the gameplay upscale: not over menus, movies or loading
  screens (`info().state` is `waiting` there).
- **`beforeUpscale` is not reached everywhere on a PC**: where the scene is kept in a format the renderer cannot write back (the
  Render resolution row's 67%, 58%, 50% and 33% networks read it as RGB9E5 bits), and on a GPU whose upscale network
  does not translate (the renderer's own stand-in then draws it). `info()` says `unsupported` with the reason, and the
  effect runs when the path changes. `afterUpscale` has no such limit.

## The scene's depth

> **Preview.** Tested without the game (the game side's checks, the list the renderer takes, the depth's math); not yet
> seen in a game run.

An effect at `beforeUpscale` can also read the **depth of the 3D scene**: fog, a depth of field, an outline, a tilt-shift
for photos. It asks with `inputs: ["depth"]`:

```js
using fog = gfx.effect({ shader: "effects/fog.glsl", at: "beforeUpscale", inputs: ["depth"],
                         params: { start: 20, density: 0.02 } });
```

Its shader then has the depth at binding 1, and a param the renderer fills each frame, `depthModel`, to turn it into a
distance. This is the template with them, and the helper to copy:

```glsl
#version 450
layout(set = 0, binding = 0) uniform sampler2D scene;
layout(set = 0, binding = 1) uniform sampler2D depth;   // the scene's depth, 0 to 1 as the GPU stores it (nearest)
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(push_constant) uniform Params {
    vec4 depthModel;   // filled by the renderer: never set it
    float start;
    float density;
} params;

// The distance from the camera along its view, in metres (the game's units); 1e30 for the sky and the far plane
float linearDepth(vec2 uv) {
    float d = texture(depth, uv * params.depthModel.zw).r;
    float den = d - params.depthModel.x;
    float v = params.depthModel.y / den;
    return (abs(den) < 1e-7 || !(v > 0.0)) ? 1e30 : v;
}

void main() {
    vec3 c = texture(scene, uv).rgb;
    float f = 1.0 - exp(-max(linearDepth(uv) - params.start, 0.0) * params.density);
    color = vec4(mix(c, vec3(0.6, 0.65, 0.7), f), 1.0);
}
```

- **`depth`** is the depth the upscalers take, at the **render size**, as the picture at `beforeUpscale` is: the two
  match pixel for pixel, and both move by the same sub-pixel offset each frame (the upscaler's jitter), so an edge found
  in the depth is the picture's edge. Its values are the GPU's own (near 0 or near 1 for the near plane, as the game
  draws), not a distance: use `linearDepth`.
- **`depthModel`** (`vec4`, optional) is how that depth goes back to a distance `v` along the view: the depth is
  `x + y / v`, so `v = y / (d - x)`; `z` and `w` are the share of the depth image the scene fills, across and down (the
  depth image may be larger than the picture: sample it at `uv * depthModel.zw`). It does not change with the jitter. A
  mod cannot set it (`set` refuses it), and an effect that did not ask for the depth cannot have it.
- **Before the upscale only.** `inputs: ["depth"]` at `afterUpscale` or `beforeHud` is an `ArgumentError`: after the
  upscale the picture is the output's size and still, the depth the render size's and jittered, and they would not
  match at the edges. A look that needs the depth goes before the upscale, where the upscaler then smooths it as it
  smooths the scene.
- **Frame generation's made frames** (DLSS Frame Generation, FSR 3.1 frame interpolation) are made from the real frames
  after the upscale: they carry what the effect drew on those, and the effect does not run on them.
- **When there is no depth to give**: a frame whose scene the renderer does not recognise (not the gameplay camera's,
  or a camera that is not a plain perspective one), or a path where the depth cannot be sampled, the effect is not drawn
  that frame and `info()` says `unsupported` with the reason; it runs again when the depth is back. The depth is the
  one the upscalers take: the scene camera found this frame, or the frame before when the game's present came between
  its batches, of the picture's size; a frame whose camera was not found but whose picture has that size may so get
  the frame before's depth. Where `beforeUpscale`
  itself is not reached ([where it runs](#where-it-runs)), neither is the depth.
- It costs little more than the effect: the renderer samples the depth it already keeps for the upscalers (no copy),
  made readable first as the upscalers make it (a layout change of the depth, which they then need no more), and keeps
  the frame's camera for it only while such an effect is on. Nothing is done while none is.

A game without this (an older Longshot) refuses the `inputs` option with an `ArgumentError`, which a mod can catch to
make its effect without the depth.

## Output effects

`gfx.outputEffect` runs a **chain of passes over the finished picture at present**: after the game's HUD, frame
generation's made frames and the window's scaling, before Longshot's own overlays (the Insert menu, the mods' windows).
It is the place for a look of the whole screen: a CRT, a colour correction, a frame around the picture.

```js
import gfx from "longshot/gfx";

using crt = gfx.outputEffect({
  passes: [
    // (an image of the mod's size: 240 lines, at most half the output's height, as wide as its aspect makes them)
    { shader: "effects/raster.glsl", size: { lines: 240, maxScale: 0.5 }, format: "rgba8" },
    // (the last pass draws the output: binding 0 the raster, nearest with black outside; binding 1 the picture)
    { shader: "effects/tube.glsl", inputs: [{ filter: "nearest", edge: "black" }, { from: "picture" }],
      params: { mask: 0.5 } },
  ],
  hdr: false,      // the default: the SDR picture only (see below)
  order: 0,        // -100 to 100: lower first among the output effects, then the mods' load order
  when: "always",  // or "world", "noWorld": only in frames that drew the game's 3D world, or did not
});
crt.set({ mask: 0.3 });    // by name, in every pass that has it
crt.info();                // { at: "output", ... }
```

- **Each pass is a shader of the template**, with up to **four inputs** at bindings 0 to 3 (`sampler2D`, set 0, one
  each): `inputs[i]` says what binding `i` samples, `{ from, filter, edge }`: `from` is `"previous"` (the pass
  before's image, the picture for the first: the default), `"picture"` (the picture the effect is given) or the index
  of an earlier pass; `filter` `"linear"` (the default) or `"nearest"`; `edge` `"clamp"` (the edge's pixel, the default)
  or `"black"` (opaque black outside). A shader that samples a binding its pass's `inputs` do not give is refused.
- **A pass draws its own image**, `size` `{ scale }` (a share of the output's on each side, at most 4) or `{ lines,
  maxScale? }` (that many lines, at most `maxScale` of the output's height, rounded down; as wide as the output's aspect
  makes them, rounded), `format` `"rgba16f"` (the default), `"rgba8"` or `"rgba32f"` (full floats, twice the memory:
  for a chain that hands small differences of large nits from one pass to the next). Left out, the output's size. The **last pass
  draws the output itself**: it takes neither.
- **The renderer fills some params itself**, each frame, when the shader's block has them by these names:
  `SourceSize`, `OutputSize` and `FinalViewportSize` (`vec4`: width, height, 1/width, 1/height of the pass's first
  input, of its own image and of the output: the names libretro's shaders use), `hdr` (`float`: 1 while the pass sees
  nits), `paperWhite` and `peakNits` (`float`: the Insert menu's HDR paper white and peak, 80 in SDR), and
  `worldDrawn` (`float`: 1 when the frame drew the game's 3D world, 0 in a pause, the map, a loading screen or a movie;
  the last 3 presents count, so a frame the world skips is not a menu). A mod does not set them (`set` refuses them);
  one of the wrong size is refused.
- **`when`** draws the effect only in some frames, by that same fact: `"always"` (the default), `"world"` or
  `"noWorld"` (a frame around the pause menu, sides for the map). In the others it costs nothing and `info().state` is
  `waiting`.
- **What the picture is.** On the SDR picture each pass sees it **as the display shows it**: sRGB-encoded, 0 to 1 (the
  values a CRT or a libretro shader expects; decode to light yourself where you mix light). With `hdr: true`, **while
  the game presents HDR** (the Insert menu's HDR on), the passes see **linear light in nits, Rec. 2020 primaries**
  (SDR white at `paperWhite`), after Longshot's SDR-to-HDR expansion or the game's own HDR decoded, and their output is
  encoded to HDR10 after them. Those nits are half floats; `nitsFormat: "rgba32f"` asks for full floats (the picture it
  is given and its last pass's image), allocated only while it runs, where an effect computes small differences of
  large values (Colour vision's dark channels of saturated colours lost up to 190 PQ codes in half floats). A small or
  integrated GPU (the renderer's low-VRAM rule) keeps them in half floats, and the log says so once. The log's line for each output effect made names the nits it got: `HDR nits in rgba32f`, `HDR nits in rgba16f (rgba32f asked: a small or integrated GPU)`, `HDR nits in rgba16f`, or `SDR only`. Without `hdr`, the effect runs on the SDR picture before the expansion when the game's
  SDR picture is expanded, and **not at all while the game presents its own HDR** (Native HDR): `info().state` is
  `unsupported` and `reason` says so.
- **A live before/after**: `effect.setSplit(0.5)` shows the picture as it was given to the effect left of half the
  width and with the effect right of it, on the frame itself; `setSplit(null)` (the default) shows the effect over
  all of it. It costs nothing more than the effect. `longshot/ui`'s `Compare` is the divider for it: give it no
  pictures, only its value, and move the split as it moves:
  `<Compare value={split} onChange={(v) => crt.setSplit(v)} />` over the game ([ui.md](ui.md#a-live-before-and-after)).
- An output effect counts as one of the mod's 8 effects; its passes (1 to 8) are measured and capped together, and its
  page in the Mods tab lists it with its switch, as `effect`'s.

The example mod [scanlines](examples/scanlines) is two passes, an image of the mod's size, both kinds of input and
`hdr`, with its tests. Longshot's own CRT filter and Colour vision are output effects of their system mods, through this same
API: `game/mods/crt` (a raster of the mod's size, then one of four libretro filters, the SDR picture only) and
`game/mods/colour-vision` (one pass, in nits in HDR).

### A colour filter

The example mod [colour-filter](examples/colour-filter) is a colour filter of the whole screen with no new API: one
output pass, `effects/grade.glsl`, with a grade (exposure in stops, contrast around mid grey, saturation, a tint from a
`color` setting), a look (sepia or black and white) and a vignette. It works in light, so the same shader runs on the
SDR picture and in HDR (`hdr: true`). Each knob is a setting of its `mod.toml`, sent to the pass with `set()` as it
changes, and a before/after setting moves `setSplit`. Copy it for a look of your own: change the shader's last lines,
keep the decode to light and the encode back.

## Screenshots

`gfx.screenshot({ name? })` (permission `gfx.capture`, low) saves the next frame shown as a PNG at the picture's own
size: the game's output after the output effects (the player's ReShade preset and every mod's effects included),
without Longshot's overlays (the Insert menu, the mods' UI, the FPS counter). It goes to the player's
`screenshots/<mod>/` folder beside the mods' storage (the id's two parts as two folders: `some/photo/`), as `<name>.png`; a name is 1
to 64 of `A-Z a-z 0-9 _ -`, and left out it is the time asked, UTC (`20261130-142501-123`). A name already there is
written over. The Promise settles with the file's path once it is written whole (through a file of its own and a
rename, so no one reads half a picture), or null when it is not: no renderer draws, the disk refused it, or no frame
was shown for 600 frames. A mod that stops lets its Promises go (the renderer may still write the file). A mod has at most 4 waiting (LimitError). An HDR picture is written as the screen gets it, not
tone-mapped. Nothing of the picture is handed to the script: only the path. A photo larger than the screen is taken in
tiles ([camera](camera.md#tiled-photos)). In the fake game no file is written: the Promise settles with the path the
game would have written.

## The renderer's state

`gfx.renderer()` (no permission) answers what the renderer does now: `{ tier, hdr, nativeHdr, menuOpen }`. `tier` is
the memory and quality tier the Quality preset or Auto picked (1 Minimum to 5 Ultra, null before it is known): a mod
that draws something costly can choose its size by it. `hdr` says the picture goes out as HDR10, `nativeHdr` that it is
the game's own HDR picture (an output effect without `hdr` is bypassed then, so a mod can say so beside its setting), and
`menuOpen` that the Insert menu is open. It is read when called; a mod that follows it reads it in its `frame` listener.
In the fake game, `game.gfx.setRenderer({ tier, hdr, nativeHdr, menuOpen })` sets what it answers.

## Cost, and the budget

Each effect is one full-screen triangle at its point's size, plus, once a point has any effect on, two copies of the
picture (into the effects' own image and back). Its GPU time is measured each frame with timestamps and shown by
`info().gpuMs`; **an effect over 2 ms a frame (averaged over 8 frames, or 16 ms in one frame) is stopped for the
session** (`state: "stopped"`, `reason` saying so, and the log). Making a new effect starts it again. With no effect on,
the renderer does nothing extra. A GPU without timestamps runs effects unmeasured (`gpuMs` null).

Limits: 8 effects a mod at once (`LimitError`), 64 of all mods, 256 KB of SPIR-V a shader.

**The compile is not your script's time.** A shader's first compile (tens of ms: 50 to 75 on a fast PC) happens inside
`gfx.effect()` (and `gfx.outputEffect()`, `gfx.programs.afterDraw()`), which returns the effect ready to draw from the
next frame, or throws its `ArgumentError`, as always. That compile counts in none of your budgets (5 ms a callback,
8 ms a frame), as a TypeScript compile counts in none: the call is not interrupted, and it is never a
fault. What your script does around it still counts. The game's frame waits for it all the same, once, so make your
effects at your start or behind a setting, not in the middle of play; a compiled shader is cached, and making the
effect again later costs next to nothing.

## The player's switch

A mod's page in the Mods tab lists its effects under **Screen effects**, each with its state (running, waiting, stopped,
not drawn here) and a switch of the player's. Its help gives the effect's GPU time a frame, and the mod's line gives its
effects' GPU time beside its script's. Switched off there, the effect is not drawn until the player switches it on again
or the game closes (the switch is not saved), and `info().state` says `waiting`: a mod should not make its effect again
to get round it.

## The permission

`gfx.shader` is **medium**: *Can run its own graphics effects on your GPU*. It is not higher because a shader can only
change the picture: it reads the picture and its own params, writes the picture, and no script ever sees its output, so
it cannot copy your screen anywhere. What it adds is exposure to the GPU driver's shader compiler, checked first against
the template (as a browser checks WebGL's shaders), and GPU time, which the renderer measures and caps.

## Program hooks

`gfx.programs` (permission per call, below) reaches the game's own graphics programs, each named by its **program key**: the 16 hex digits the
renderer's log and dumps give a program (`"1a7482c0ec9991ea"`). The renderer knows a program by that key alone, and
nothing of what it draws; knowing which key is the grass, a shadow map or a tone map is the mod's. Each kind of hook is
its own permission, lives until it is released (`ProgramHook.release()`) or the mod stops, and applies from the next
frame. A mod has at most 64 hooks.

| Call | Permission | What it does |
|---|---|---|
| `watch(program)`, `seen(program, presents)` | `gfx.seen` (low) | whether a watched program was drawn or dispatched in the last `presents` presents (1 to 600) |
| `afterDraw(program, { shader, params? })` | `gfx.afterdraw` (medium), and `gfx.shader` | an effect (as `gfx.effect`'s, the same template) run on the program's first colour target after each of its draws; an `Effect`, at `afterDraw` |
| `blendHistory(program, { weight, radius?, channels? })` | `gfx.afterdraw` (medium) | the program's first colour target, when RGBA8, blended with its own last result after each of its draws: `weight` of the last (above 0, at most 0.95), bounded by the pixel's (2r+1)² neighbourhood with `radius` (1 to 4), in `channels` (some of `"rgba"`; the others kept as drawn) |
| `overridePipeline({ program \| target, depthBias, replace? })` | `gfx.pipeline` (low) | a depth bias on a program's draws, or on every draw into targets of a shape (`{ colors, depth, square, minSide, maxSide }`), added to the game's or in its place |
| `scaleConstant(program, { buffer, word, factor, reciprocal? })` | `gfx.constants` (low) | one float word of the program's uniform buffer `c<buffer>` (3 to 18) multiplied by `factor` (divided with `reciprocal`) where it is positive, in the copy the GPU reads; `ProgramHook.setFactor` changes it |
| `patchCurve({ find, weights, curve })` | `gfx.curve` (low) | a curve of the mod's in place of a tone map fit, in every fragment program of the fit's shape whose code holds each of `find` (matched by content, not by key; below) |

```ts
import gfx from "longshot/gfx";
// (the program and the word are the mod's to know: here, a compute program's radius, 4 times as far)
const radius = gfx.programs.scaleConstant("383a566958350efe", { buffer: 3, word: 75, factor: 4 });
radius.setFactor(2);
```

A **curve patch** finds the programs that tone map with a fit: each channel of the scene times an exposure (a uniform
buffer word) through a fit whose first multiply-add is `x * find[0] + find[1]`, the channels told apart by the
luminance weight each meets first (`weights`, red, green, blue), and the colour written to the first target under a
peak of the same buffer. The renderer replaces that colour with the curve's: a list of operations (`["fma", a, b, c]`,
`["imm", 0.5]` ..., at most 4096), each operand a value: 0 to 4 the scene's red, green and blue before the exposure, the
exposure and the peak (at least 1), operation `i` value `5 + i`, its last three the colour. A program not of the shape
is left as it is, and the log says why. The hdr system mod's PsychoV35 is one (`game/mods/hdr`, its Rust builds the
list with `api::services::curve::CurveBuilder`). Choose `find` constants that occur as aligned 32-bit immediate
words in the fragment shader. The log reports when a curve reaches 100,000 shader checks without a candidate
within the current generation of the hook list.

An `afterDraw` effect is drawn only on a target that is one plain 2D image in B10G11R11 or RGBA16F the renderer can
store into; on another, `info()` says why it is not drawn. A system mod (Rust) has the same calls on `ModApi::gfx()`.

## Testing in the fake game

`gfx.effect()` in the fake game checks what the host checks at the call (the options, the path, the `.glsl` compiled
as the game compiles it, the params by name and size); the template's other rules are the game's alone. A test reads
`game.gfx.effects` (each effect's `shader`, `at`, `params` by name as lists, `enabled`, in the order the renderer runs
them) and plays the renderer with `game.gfx.report(effect, { state, reason, gpuMs })`, which `info()` then returns
(`game.gfx.info(effect.id)` reads it as the mod's handle would). An output effect's (`at: "output"`) also has `passes` (each `{ shader, size,
format, inputs, params, fills }`, `fills` the params the renderer would fill), `hdr`, `nitsFormat`, `order`, `when` and
`split`.

`game.gfx.constants` lists the constant hooks (`scaleConstant`) as the renderer was last given them, each `{ owner,
program, buffer, word, factor, reciprocal }`: a test sets a setting, waits a frame and reads the factors there.

`gfx.setReShadeSplit(split)` draws the same before/after line over the player's ReShade preset (the Insert menu's
ReShade row): without the preset left of the line, with it right of it; `null` removes it, as the mod's stop does. It
costs nothing more than the preset (only the right part is copied back) and shows nothing while no preset is on.

## For contributors

The game side's half is `api::services::gfx` (`game/crates/api/src/services/gfx.rs`: the list, its checks), published
to the renderer by `longshot-game::post` (`game_post_passes`, `game_post_report`) and checked against the template by
`longshot-game::spirv`; the renderer takes the shader passes with `gpu/vk/fx_list.h`, checks them again with the template
`gpu/vk/fx_spirv.h` and draws them in `gpu/vk/vk_effects.cpp`; the renderer's rules are
[architecture: screen effects](../dev/reference/architecture.md#screen-effects). Checked by
`api::services::gfx`'s tests and `tests/test_gfx_effects.py`. `RX_VK_FX=0` draws no mod's effect, for an A/B.

The program hooks: `api::services::gfx_programs` (their checks), published by `longshot-game::programs`
(`game_program_hooks`, `game_programs_seen`; the history blend MkwVkHost version 73), taken by `gpu/vk/program_hooks.h` (game-free; `tests/program_hooks_test.cpp`
through `tests/test_program_hooks.py`) and applied by `gpu/vk/vk_program_hooks.cpp` and `vk_draw.cpp`; the renderer's
rules are [architecture: program hooks](../dev/reference/architecture.md#program-hooks).

### What a game run must confirm

None of this has been seen in a game run yet. One run on each upscaler path (the game's own network, Off, DLSS, FSR 3.1, FSR 4, XeSS;
a 75% and a 50% Render resolution), with [sepia-photo](examples/sepia-photo) and a second effect at
`beforeUpscale`:

1. **The pass order**: `beforeUpscale`'s grade is upscaled (sharp, no shimmer), `afterUpscale`'s sits on the upscaled
   picture, and both stay under the HUD (hearts and buttons in their own colours).
2. **The HUD's place**: nothing drawn after the upscale and before the HUD is lost or doubled; with FSR 3.1 frame
   interpolation, made frames carry the effect and the HUD stays still.
3. **The cost on each upscaler**: `info().gpuMs` and the frame time with and without the effect, at 1080p and 4K output,
   and that the copies add well under a millisecond; with no effect, a frame time inside the 2% band against `main`.
4. **`beforeUpscale` where it is refused** (50%) says `unsupported` and draws nothing wrong; with the RGBA16F scene (Native HDR with PsychoV35),
   both points on the RGBA16F picture.
5. **The scene's depth**: an effect with `inputs: ["depth"]` that shows `linearDepth` as grey bands every 10 m. The bands
   sit on the scene's surfaces (walls, the ground) on every upscaler, a band 10 m from Link where an object 10 m away is
   (move the camera), the sky white, no doubled edge; the log has no `is not drawn now` line for it in play, and has one
   on a loading screen or a movie. With DLSS Frame Generation on, the made frames show the bands too.
6. **The Mods tab**: the mod's page lists the effect with its state and GPU time; its switch turns it off and on at once,
   and `info().state` follows.
