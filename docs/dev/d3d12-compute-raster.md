# Compute rasteriser for the Direct3D 12 back end

Status: design and branch scaffold; the standalone milestone-1 prototype and its later
prototypes (compute vertex stage with UVs, separate rasterise, shade and depth/blend resolve
passes, six-plane clip, texture sampling at interpolated UVs with analytic record derivatives)
pass on AMD (32-64 lane waves) and WARP (4-lane waves). A separate SPIR-V prototype now turns a
small fragment shader into a 32-thread compute shader, reads/writes its input/output through
storage buffers, lowers straight-line subgroup any/all, ballot and uint/float shuffle to Workgroup shared
memory with barriers, lowers implicit image samples to explicit quad gradients, and carries a
demote-to-helper lane's output validity separately. The synthetic tests pass on AMD and WARP, and
the locally dumped p46 blocking fragment module wraps, validates and converts to compute DXIL.
The game's D3D12 compiler now uses the C++ port and can dispatch the wrapped fragment with its own
resources. The e40 fragment pass can be rendered through it with `RX_D3D12_COMPUTE_ONLY` (normal
wave 64), and the separate wave16 renderer does so automatically (see
[D3D12 on 16-lane GPUs](d3d12-wave16.md)); other guest-warp stages are still left out. The stock
D3D12 back end still refuses an adapter narrower than 32 and the host falls back to Vulkan; the
separate mode starts only when selected.

The separate wave16 renderer still leaves guest-warp compute dispatches out. Gating only those
dispatches on normal wave 64 (`RX_D3D12_GATE_COMPUTE=1`) reproduces the Market's overexposed look,
while skipping the subgroup graphics draw `dc5db6b9f2ab0da3` alone leaves the 3D scene normal; see
[D3D12 on 16-lane GPUs](d3d12-wave16.md) for the eight compute programs and the active-mask problem
that the next compute wrapper has to solve. The remaining subgroup graphics draws also expose
limits of the record layout: `21ace03b63c75a40` and `87a85431f8283435` read attribute locations
8 and above, while the ten-vec4 record holds locations 0..7, FragCoord at slot 8 and the active
mask at slot 9. (The record grew from eight to ten vec4s; older caches are invalidated by the new
program-cache format.)

The 2D `dc5db6b9f2ab0da3` draw has a compute resolve (`fragment_resolve_2d_test.comp`): an
R11G11B10F target in the draw's source-alpha / one-minus-source-alpha additive blend, all ten
triangles rasterised in order by the rasteriser's triangle mode. The normal-wave-64 diagnostic
(`RX_D3D12_COMPUTE_ONLY=dc5db6b9f2ab0da3`, with the stream-output capture, wrapper and full-grid
switches) replaced all ten triangles at 115,200 groups each, stayed in the Market at about 22 fps
with no device loss, and its screenshot looked like the normal draw. The auto wave16 path keeps
captured geometry per program now, so it schedules both e40 and dc5 without env switches.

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
legal. It handles one output, attrs at locations 0..7, `FragCoord` at slot 8, the active mask at slot 9 and
`SubgroupLocalInvocationId`, and still no loops, other builtins, `OpKill`, or subgroup/image
operations inside divergent control flow. Unsupported subgroup operations are refused.
`gpu/d3d12/d3d_fragment_wrap.cpp` is the C++ port of the same transform; the D3D12 shader
compiler calls it after descriptor rebinding behind `RX_D3D12_WRAP_FRAGMENT` for diagnostics.
On a p46 D3D12 run the blocking fragment wrapped with three buffers at UAV 1..3 and converted to
compute DXIL; the wrapped module validated. The resulting compute stage is stored in
`Program::compute_fragment` (program cache format 8) and `pipelines_early` creates its compute
pipeline, which a p46 run logged. The normal graphics fragment stage is still compiled and no
draw is rendered from the compute module yet.

The lowering now covers the blocking fragment's seven `OpGroupNonUniformAny` sites as well. In a
p46 run the wrapped module had no `OpGroupNonUniform` instructions at all; the blocking fragment's
8 ballots, 8 shuffles and 7 any operations were all in Workgroup memory. Record slot 9.x is the
per-lane active/helper mask used by any/all/ballot; the synthetic `--active` test (only odd lanes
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
