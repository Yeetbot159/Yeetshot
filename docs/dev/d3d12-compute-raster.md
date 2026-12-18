# Compute rasteriser for the Direct3D 12 back end

Status: production wave-16 renderer (v25, 2026-12-18). The separate
`RX_D3D12_WAVE16=1` renderer now renders the Market correctly on a forced 16-lane wave
profile at 640x360 and 2560x1440; normal 32-64-lane adapters use the D3D12 graphics path.
The compute rasteriser is no longer a scaffold: the fragment wrapper, SO capture, tiled
rasteriser, compute fragment dispatch and 2D/3D/array resolve are in the game's draw path.

## Production status (v25, 2026-12-18)

- **Static 16-lane-safe bypass (`fragment_wave16_safe`)**: `fragment_wave16_safe` in
  `gpu/d3d12/d3d_fragment_wrap.cpp` walks the SPIR-V functions reachable from the
  fragment `OpEntryPoint` and proves invariance between 16- and 32-lane hardware pixel
  waves for quad-local shuffles (mask <= 3), uniform `Ballot(true)` -> `FindLSB`
  broadcasts, uniform `All`/`Any`, and safe `SubgroupLocalInvocationId` masks. The shader
  compiler stamps `Stage::wave16_safe` (`d3d_shader.cpp`); on a narrow-wave adapter those
  programs stay on hardware pixel shaders. **108 of 120** Market shaders take this
  hardware path; only **12** genuinely wave-width-dependent shaders use the compute
  rasteriser. Disable with `RX_D3D12_NO_WAVE16_SAFE=1` for diagnostics.
- **Do not relax `fragment_wave16_safe` for the remaining 12 shaders.** Eleven
  (`3e39ded48d3f5fff`, `50a8100d5b9cccc1`, `53a4a80eb54c3182`, `6934aa13fdde820a`,
  `813ef5d4ccf308ab`, `cc69e8cb3cc3c62f`, `d26b72f2e8823de5`, `d83a4b91d83902b5`,
  `e211daea6ace202a`, `fbf4ea1b3c2574da`, `febdbf2e5cc473ec`) run two non-uniform
  `OpGroupNonUniformAny` votes on per-pixel comparisons feeding `OpBranchConditional`;
  `e40dc98fca54ad01` (3D texture, kind 1) shuffles a non-uniform value.
- **Program cache**: `kFormat = 20` in `d3d_progcache.cpp`, with `Stage::wave16_safe`
  serialized (bit 8).
- **VRAM and CPU**: `kWrapChunkGroups = 16384` chunks the compute buffers (wrap VRAM
  cut from ~1,365 MB to ~218 MB, also avoiding D3D12's 65,535 `ThreadGroupCountX` limit
  at 2560x1440). `SOSetTargets` is packed asynchronously in `d3d_recorder.cpp`, removing
  ~44,900 synchronous settles per 5 s. Hot-path `getenv`/`env_on`/`env_int` lookups and
  `wave16_renderer_selected()` are cached, dropping CPU replay from ~56 ms/frame to
  ~11.4-11.8 ms/frame.
- **Verification**: On a forced 16-lane profile (`RX_D3D12_FAKE_WAVES=16` +
  `RX_D3D12_WAVE16=1`), the Market renders correctly at 640x360 and 2560x1440 with the
  optimised BFRES models enabled, `RX_D3D12_WS_CAP_MB=1024` and no
  `RX_D3D12_ALLOW_DIVERGENT_GROUP`: 0 `not wrapped:` messages, 0 `left out: program`
  messages, 0 D3D12 validation/device errors and 0 raster/bin translation errors.
  Screenshots: `ci-local/ctl-market-wave16-subset-v25-w16-640/v25-w16-640.png` and
  `ci-local/ctl-market-wave16-subset-v25-w16-1440/v25-w16-1440.png`; native reference
  `ci-local/ctl-market-v25-native-640/v25-native-640.png`.

### Benchmark (RX 9070 XT, `--profile test`, Market, optimised BFRES, 1 GB WS cap)

| Run | Mode | Resolution | FPS | Compute shaders | Wrap VRAM | Notes |
|---|---|---|---:|---:|---:|---|
| `v18-native-640` | Native | 640x360 | 17.6 | 0 | 0 MB | pre-`getenv` caching |
| `v25-native-640` | Native | 640x360 | **60.0** | 0 | 0 MB | CPU replay 11.4 ms/f |
| `v24-w16-640` | Wave 16 | 640x360 | 7.5 | 120 | ~218 MB | all subgroup shaders on compute |
| `v25-w16-640` | Wave 16 | 640x360 | **36.7** | **12** | ~218 MB | ~4.9x faster; CPU replay 11.8 ms/f; clean |
| `v24-w16-1440` | Wave 16 | 2560x1440 | 1.4 | 120 | ~218 MB | clean |
| `v25-w16-1440` | Wave 16 | 2560x1440 | **7.0-7.3** | **12** | ~218 MB | ~5x faster; clean |

The wave-16 FPS is still below a 60 FPS target at 1440p on this GPU; Intel iGPU
performance is unmeasured (no Intel adapter on this host; 16 lanes were forced). Per-frame
GPU time is dominated by two compute-rasterised shaders: `e211daea6ace202a` (7.318 ms/f,
x3.0) and `d83a4b91d83902b5` (3.996 ms/f, x5.8). Further speedup targets the compute
rasteriser kernel for those two programs. The earlier prototype/milestone notes below are
kept for provenance.

## Why

The Direct3D 12 back end draws with D3D12's graphics rasteriser and pixel shader. On an adapter
whose D3D12 wave range is 16 lanes, a guest NVN2 fragment shader that uses 32-lane warp operations
cannot run correctly: there are 16 lanes, two such waves cannot exchange a ballot or shuffle, and a
fragment shader has no workgroup memory or workgroup barrier. The check in `d3d_draw.cpp` is a
correctness guard.

The Vulkan back end avoids the problem on the same PCs because Vulkan exposes subgroup size control:
`vk_main.cpp` pins graphics stages to 32 lanes when `VK_EXT_subgroup_size_control` allows it. D3D12
has no equivalent API. This is not a shader compiler difference and cannot be ported from the
Vulkan back end.

## Aim

Replace the D3D12 rasteriser path for affected draws with a compute rasteriser. A workgroup owns all
32 lanes of each guest warp, so the renderer is correct at host wave 16, 32, 64 or any other wave
size the adapter uses. The guest shaders must keep their 32-lane warp semantics.

The first target is correctness on the wave-16 Intel adapters. Performance comes after the path
renders the game correctly.

## What is already here

- `gpu/vk/eden/shader_recompiler/backend/spirv/emit_spirv_warp.cpp`: a **shared-warp** emulation in
  which a 32-lane guest warp lives in a 32-thread workgroup's shared memory. It is currently limited
  to mesh-fallback Task/Mesh stages and to kernels with no warp operation in a loop, no early return
  inside an `if`, no quad/matrix/subgroup-barrier operation, and no stage-buffer output read.
  `PlanSharedWarp` in `spirv_emit_context.cpp` enforces those conditions.
- `gpu/d3d12`: the existing mesh fallback uses compute for task/mesh stages, then D3D12 graphics for
  the mesh's records. That is not a compute rasteriser: the pixel stage is still the hardware
  rasteriser's wave-size pixel shader.
- `game/crates/occ-raster`: a CPU AVX2 occlusion heightfield rasteriser for one game function. It
  is not a general colour rasteriser and is not a base for this work.

## Architecture

The working proposal is three passes per draw (or per draw batch), with the rasteriser generic and
the guest shaders compiled separately:

1. **Rasterise.** A compute shader reads the draw's transformed vertices and the draw state
   (viewport, scissor, cull, depth bias, topology, index/instance ranges, MSAA sample positions),
   bins triangles, and writes fragment invocation records: pixel coordinates, sample mask, primitive
   and instance ids, and interpolated guest attributes. It does not run the guest fragment shader.
2. **Shade.** The guest fragment program is compiled as a compute shader (see below). One dispatch
   runs it over the fragment invocation records and writes the guest outputs (colour attachments and
   the depth the guest writes, if any) to per-record buffers.
3. **Resolve.** A compute pass applies depth/stencil test, depth write, alpha-to-coverage, blending,
   logic ops, colour write masks and multiple render targets in the draw's primitive order, then
   writes the actual render-target resources.

Separating rasterisation and shading avoids generating a different combined shader for every
fragment program and render state. The cost is extra invocation buffers and passes; that is
acceptable for the correctness phase.

Some consequences to settle before coding:

- Shading every covered fragment (rather than only the winner of the depth test) preserves the
  fragment shader's discard, depth output and alpha test. It means overdraw is shaded; early-z is a
  later optimisation, not a correctness requirement.
- The resolve pass must preserve primitive and draw order for blending. A tile-local record list
  ordered by primitive is enough; records of different draws are not mixed.
- Render-target formats must have a compute-writable representation. Where the game's render-target
  format cannot be a UAV, the path needs a compatible UAV format plus a conversion at resolve.
- `SV_Position`, derivatives, helper invocations, `SampleMask`, sample positions, depth output and
  multiple colour outputs belong to the fragment compute wrapper. Implicit texture LODs need explicit
  gradients, or neighbouring pixels in the workgroup, in the compute translation.
- The vertex stage can stay a D3D12 vertex shader only while its guest program has no 32-lane warp
  operation. The general path needs a compute vertex stage too, with the same shared-warp substrate.
- Compute programs themselves need the same 32-lane substrate when their workgroup is not one guest
  warp or when they use warp operations. The existing D3D12 compute path still assumes a host wave of
  at least 32.

## Shared-warp substrate

The current shared-warp planner is not enough for arbitrary game shaders. It rejects warp
operations inside loops and early returns inside `if`s. The rasteriser needs a general lowering:

- a 32-thread workgroup is one guest warp;
- guest `Vote`, `Ballot`, `Shuffle`, `ShuffleUp`, `ShuffleDown`, `ShuffleXor`, quad operations and
  lane ids are lowered through workgroup memory and barriers;
- loops, divergent branches, helper invocations and early exits are represented so every lane
  reaches the barrier;
- quads are the guest's 2x2 groups, and the fragment wrapper must provide their pixel grouping;
- derivatives and implicit texture LODs use the guest's fragment quad layout.

This is the first substantive compiler milestone. It must be tested independently of the D3D12
backend with a shader that uses all of those operations, at guest warp 32 on a host wave of 16.

## Integration points

- `d3d_draw.cpp`: the draw path, state, target and pipeline selection.
- `d3d_shader.cpp`: the profile and stage lowering. The D3D12 profile currently sets
  `max_subgroup_size` to the host wave maximum. The stock back end refuses wave ranges narrower
  than 32 through `d3d_draw.cpp::setup`; the separate wave16 renderer mode overrides that refusal.
- `d3d_pipeline.cpp` / `d3d_pipeline.h`: the fixed-function state that the compute rasteriser must
  read instead of D3D12's graphics pipeline.
- The mesh fallback and compute dispatches: their own wave-32 requirements must be covered by the
  same substrate or by a workgroup of 32.
- `d3d_replay.cpp`: the draw and state commands remain the source of truth; no game-side shader
  changes.

## Milestones

1. A standalone D3D12 compute test that rasterises a triangle into a UAV and runs a fragment program
   containing ballot/shuffle lane operations from a 32-thread workgroup. Test at a forced 16-lane
   profile and at 32/64-lane profiles. This proves the wave-size independence before game state is
   involved.
2. A general shared-warp shader lowering, with tests for loops, early exits, quads, lane ids and
   shuffles, and a fragment compute wrapper for derivatives, `FragCoord`, discard and depth output.
3. The game's draw path behind a switch: use the compute rasteriser for simple draws with one colour
   target, no depth or with depth, no blending, no MSAA. Compare frames against the D3D12 path.
4. Add depth/stencil, blending, alpha test/discard, sample masks, MSAA, multiple render targets,
   format conversions, scissor and viewport.
5. Route every draw through it when the host's D3D12 wave range is narrower than 32; keep the
   D3D12 graphics path where it is correct.
6. Profile and add tile-local scheduling, early depth and draw batching.

## Non-goals for the first milestone

- Not a Vulkan port. Vulkan's 32-lane pinning is a driver capability; it is not reproduced in
  D3D12.
- Not a shader flag or a wave-size clamp. Removing the check without this path is known to render
  wrong.
- Not a claim that the game runs on the Intel PCs until frames from the new path have been compared
  with the D3D12 path on a wave-32 PC and with the known shader output.

## References

- `docs/dev/d3d12-wave16.md`: the blocker and the instrumentation used to identify the blocking program.
- `gpu/vk/eden/shader_recompiler/backend/spirv/emit_spirv_warp.cpp`: the shared-warp lowering and
  its current restrictions.
- `gpu/vk/vk_main.cpp`, `gpu/vk/vk_draw.cpp`: Vulkan's 32-lane pinning (the capability D3D12 lacks).
- `docs/d3d12.md`: the D3D12 back end's draw, pipeline and state model.

## Milestone 1 result

`gpu/d3d12/tools/compute_raster_test.comp` and `compute_raster_test.cpp` now run that test. On
2026-12-16 it passed on the AMD adapter's 32-64 lane wave range and on WARP's 4-lane wave range,
with no subgroup or wave operation in the shader. The Intel 16-lane run remains to be done.

## Rasterise/shade split prototype

`gpu/d3d12/tools/record_raster_test.cpp` runs the next split: a compute vertex stage reads nine
pre-transform vertices and writes scaled clip-space vertices; a generic 32-thread rasteriser
pass clips the three triangles against the six frustum planes (one crosses the near plane),
writes per-pixel fragment records (perspective divide and perspective-correct colour),
then a second 32-thread compute shader reads those records and runs a synthetic fragment
program whose 32-lane ballot and shuffle are in workgroup memory and which samples a 2x2
texture at the interpolated UV with `textureGrad` gradients from the rasteriser's analytic
record derivatives. A third per-pixel pass resolves depth and alpha blending for the layers in
draw order. It also passes on AMD's 32-64 lane range and WARP's 4-lane range (0 differences on
the final 64x64 image). It is still a prototype: synthetic vertex stage, no stencil, MSAA or
game shaders, and implicit LOD is missing.

## What the blocking fragment shader looks like

The wave-16 blocker was dumped from a p46 game build with the D3D12 renderer's program-key
filter. Its SPIR-V has **no loop merge at all** (442 blocks, 219 selection merges, zero loop
merges). All 30 subgroup sites — 22 ballots and 8 shuffles — are in three straight-line blocks
(labels 82, 84 and 86) outside every selection. The two returns (labels 520 and 523) and the
six unreachable blocks are later; one return and all the unreachable blocks are inside
selections, and all come after the last subgroup site.

So this first blocker does not need loop support in the shared-warp planner. It needs:

- the planner to allow an early return when no warp site follows it (done: `PlanSharedWarp` now records the
  exits and rejects only an exit before a later site; the shared-warp static test passes);
- the fragment program to be compiled in a 32-thread compute workgroup, with its fragment
  inputs, derivatives and implicit texture LODs supplied by the rasteriser's records.

The compiler wrapper is now in place.

`gpu/d3d12/tools/fragment_compute_wrap.py` is the first piece of that wrapper. It renames the
fragment entry into an ordinary function, makes its input/output globals Private, adds a compute
entry point that reads a row of `vec4` records, writes the `vec4` output plus a validity word,
and validates/converts/runs the result. It lowers straight-line subgroup any/all, ballots and
uint/float shuffles to Workgroup shared memory, implicit image samples to explicit gradients from the 2x2
quad neighbours, and `OpDemoteToHelperInvocation` to a per-lane discard flag so barriers stay
legal. It handles one output, attrs at locations 0..17, `FragCoord` at slot 18, the active/helper mask at slot 19 and
`SubgroupLocalInvocationId`, and still no loops, other builtins, `OpKill`, or subgroup/image
operations inside divergent control flow. Unsupported subgroup operations are refused.
`gpu/d3d12/d3d_fragment_wrap.cpp` is the C++ port of the same transform; the D3D12 shader
compiler calls it after descriptor rebinding behind `RX_D3D12_WRAP_FRAGMENT` for diagnostics.
On a p46 D3D12 run the blocking fragment wrapped with three buffers at UAV 1..3 and converted to
compute DXIL; the wrapped module validated. The resulting compute stage is stored in
`Program::compute_fragment` (program cache format 20) and `pipelines_early` creates its compute
pipeline. The normal graphics fragment stage remains compiled; the compute module is used for the
remaining wave-width-dependent draws (the 12 programs listed above).

The lowering now covers the blocking fragment's seven `OpGroupNonUniformAny` sites as well. In a
p46 run the wrapped module had no `OpGroupNonUniform` instructions at all; the blocking fragment's
8 ballots, 8 shuffles and 7 any operations were all in Workgroup memory. Record slot 17.x is the
per-lane active/helper mask (record slot 19.x) used by any/all/ballot; the synthetic `--active` test (only odd lanes
active) passes on AMD and WARP.

`RX_D3D12_WRAP_DISPATCH` adds a diagnostic dispatch after a matching draw. It builds the
fragment stage's descriptor tables, binds the wrapper's record/output/validity buffers at the
first free UAV registers and runs one 32-lane workgroup on the compute root signature. Before
that it dispatches `fragment_raster_test.comp`, a diagnostic rasteriser pass that writes one 8x4
tile of wrapper-layout records for a fixed triangle in 2x2 quad order. Its `--raster` host test
reads the records back and checks the lane mapping, `FragCoord`, attributes, extrapolated helper
attributes and active mask on AMD (wave 32..64) and WARP (wave 4..4). A p46 run logged the
rasteriser, the fragment dispatch and 60 fps rendering with no device loss. The geometry is
hard-coded, only one tile is produced, the output is not read, and no resolve pass exists yet.

The blocking fragment's draw in `Market_Child` is 10 triangles (30 indices) into one 2560x1440
colour target, with no depth target and blending enabled. On `RX_D3D12_FAKE_WAVES=16` the back end
reaches Market and renders the unaffected draws; the program whose fragment uses the 32-lane
warp operations is gated out. Its fragment program key changes with the wave range, so the old
dump key is not the key on the 16-lane run.

`RX_D3D12_SO_CAPTURE=<program key, hex | any>` is a one-shot diagnostic of the geometry capture
the compute rasteriser needs next. It records a matching draw a second time with a graphics PSO
that keeps the vertex stage and the input layout, has no pixel stage, and uses stream output with
`D3D12_SO_NO_RASTERIZED_STREAM`; the game's graphics root signature now allows stream output.
The vertex outputs are copied to a readback buffer and printed when the frame runs. In the normal
wave-64 Market this captured `dc5db6b9f2ab0da3`'s 30 vertices as position + TEXCOORD0..4, 96 bytes
each. The capture is separate from rendering; the narrow-wave gate still leaves the affected draw
out, so that path needs the capture/draw bypass before the captured vertices can drive the compute
rasteriser.

The diagnostic rasteriser now has a second mode: with `RX_D3D12_SO_CAPTURE` and
`RX_D3D12_WRAP_FRAGMENT` (the wrapper key and dispatch switch) on the same draw, its one workgroup
reads the captured vertex records from the records buffer and writes the wrapper's tile. It picks
the triangle with the largest screen area, chooses the 8x4 tile around that triangle's centroid,
and writes `FragCoord` and the active bit. The first captured triangle of
`dc5db6b9f2ab0da3` was degenerate (vertex 2 repeated vertex 0), so the largest-area choice was
needed for the test. A normal wave-64 Market run wrote all 32 lanes of the tile as active (FragCoord
about 1856, 456) from the real captured vertices; the wrapper dispatch followed and the frame
logged no device loss. The readback prints the tile's lane records. This is still one triangle
and one tile, and the normal graphics draw still renders; all triangles, the full screen grid,
and the resolve are still to come.

`RX_D3D12_SO_FULL=1` fills the whole screen grid instead of the centroid tile. It allocates the
2560x1440 record grid (115200 8x4 tiles) up front, copies the captured vertices past the record
region, and dispatches the rasteriser and wrapper over the viewport's tile count. The e40 program
(`e40dc98fca54ad01`, the wave-16 blocker) is a better first full-grid target: it is a single
full-screen triangle with one attribute into one slice of a 512x512x64 R10G10B10A2 3D colour
target, no depth, blending off (its target-0 blend enable bit is clear). The normal wave-64 Market
run captured its 3 vertices (`pos (-1,1), (-1,-3), (3,1)`, UV 0/2), wrote 8192 tiles and
dispatched 8192 wrapper groups. The first tile's readback had all 32 lanes active at FragCoord
(0.5,0.5). The 63 e40 draws of a frame each name one W slice; a `Target` view's array/W slice is
now carried through `Attachment` and `DrawTargets` (the 3D target is viewed with
`FirstWSlice`/`WSize`).

`RX_D3D12_COMPUTE_ONLY=<program key>` (with the SO-capture, full-grid and wrapper switches) skips
the matching normal graphics draw and runs the wrapped fragment plus a compute resolve. The
resolve reads the wrapper's records and output and stores the active lanes into the current 3D
target slice with an `image3D` UAV view. The e40 target is a typed UAV (`Target::uav`), and its
63 slice draws overwrite each slice (blend off, full colour mask, logic op COPY). On normal wave 64
this replaced the e40 draw: the Market frame stayed at about 55 fps without device loss and its
screenshot was visually close to the normal render. Across the full image, 8.4% of pixels differed
by more than 8 levels from a normal screenshot, against 6.6% between two normal screenshots taken
seconds apart (the flowers and characters animate). On `RX_D3D12_FAKE_WAVES=16` the same compute path ran
at 60 fps, but the Market frame is still washed out — the same washed-out image as the
wave-16 run where e40 and the other guest-warp stages are merely gated out. That washout is caused
by the remaining gated subgroup compute stages, not by the e40 resolve; those compute stages are
the next requirement for a correct 16-lane render.

On a host wave narrower than 32, a program named by `RX_D3D12_COMPUTE_ONLY` is allowed past the
narrow-wave gate; if the compute path's checks fail it is left out rather than drawn with the
wrong wave width. In the separate wave16 renderer (`RX_D3D12_WAVE16=1`) the same gate, wrapper,
stream-out capture, full-grid buffer and compute resolve are enabled automatically for a
supported target; the PC launcher's `wave16` option sets that mode.

The compute-rasteriser shaders are compiled as Vulkan 1.1 (`SPIR-V 1.3`) via
`gpu/d3d12/tools/compile_compute_raster_shaders.ps1`. Multi-triangle blend-off draws bin
and rasterise in `kWrapMaxTriangles` (`8192`) chunks with fast-path 6-plane clipping. Demoting
fragment shaders (`OpDemoteToHelperInvocation`) clear `records[record][19].x` for discarded or
inactive lanes and commit depth after fragment execution in mode 5. A coupled greatest-fixed-point
convergence gate admits uniform-branch and uniform-trip loop control flow (`OpPhi` and
constant-initialized `StoragePrivate` counters) without `RX_D3D12_ALLOW_DIVERGENT_GROUP`.
`PrivateDepth` targets sync from graphics depth writes (mode 4), recycle on `target_free`, and
overwrite resolves also target single mip/slice views of `2D_ARRAY`/`CUBEMAP` targets via
`fragment_resolve_2d_array_overwrite_test.comp`. Empty 8x4 tiles write only the 16-byte active/tile
header (`slot 19.z`), allowing even barrier-using wrapped fragments to take a workgroup-uniform early-out.
