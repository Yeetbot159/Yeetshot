# D3D12 on 16-lane GPUs

This branch exists to investigate making the Direct3D 12 back end work on adapters whose D3D12 wave is
16 lanes (the Intel UHD/Iris Xe adapters in the wave-16 reports). The guest NVN2 programs assume
**32-lane warps**.

## What the backend needs

The backend originally refused an adapter with `wave_min < 32`. That was not a conservative
warning: the guest is translated to subgroup operations whose results depend on the wave width.
The shader profile in `gpu/d3d12/d3d_shader.cpp` has a path for host waves **wider** than 32
(partitioned guest warps), but no path for a guest warp that spans two narrower host waves.

The stock Direct3D 12 back end still refuses an adapter whose wave is below 32 lanes; the host
then falls back to Vulkan, as it always has. A **separate experimental Direct3D 12 renderer** for
16-lane adapters is turned on by `RX_D3D12_WAVE16=1` (or `HOS_RENDERER=d3d12-wave16`). It is
ignored on wider adapters. The PC launcher scripts expose it as `Play.bat wave16` and
`Play-Wave16.bat`; `Play.bat vulkan` selects Vulkan, and the default (`Play.bat` or
`Play.bat d3d12`) is the stock Direct3D 12 back end. The separate mode therefore does not change
the normal wave-32/64 path. It is a mode inside `longshot_d3d12.dll`, not a second binary, so both
paths share the backend and the normal path's behaviour is unchanged.

In that mode a draw or dispatch whose stages use guest warp operations (`uses_subgroup_*`) is
logged and left out unless it reaches the compute path. The other draws use the normal host
rasteriser. `RX_D3D12_FAKE_WAVES=16` exercises the mode on a wider PC. The mode automatically
wraps guest-warp fragment stages as compute, captures the stream-out vertices of a supported
draw, fills the full tile grid and resolves the e40 3D target (see
[the compute rasteriser](d3d12-compute-raster.md)). In a Market run with the optimised model and
texture mods, the e40 slice draws were replaced at 8,192 groups per slice and the frame stayed at
60 fps. The frame is still washed out because the other guest-warp graphics stages (the 2D dc5
scene material and the remaining stages) are not covered yet; the default wave16 path is still
Vulkan. `RX_D3D12_STRICT_WAVES=1` still refuses anything but exactly 32.

## What the game actually uses

`RX_D3D12_LOG_WAVE_USE=1` (in `d3d_shader.cpp`) logs one line per shader stage and subgroup-operation
combination it sees. A Direct3D 12 run on the AMD development PC reached the market and logged:

```text
d3d12: wave use: stage 0 vote 0 lane-id 0 shuffle 0 mask 0   (vertex)
d3d12: wave use: stage 4 vote 0 lane-id 0 shuffle 0 mask 0   (fragment, simple)
d3d12: wave use: stage 4 vote 1 lane-id 0 shuffle 1 mask 0   (fragment, needs a 32-lane ballot/shuffle)
d3d12: wave use: stage 5 vote 1 lane-id 1 shuffle 1 mask 1   (compute)
```

(Stage numbers are the `dxil_spirv_shader_stage` values: 0 vertex, 4 fragment, 5 compute.)

The fragment stages use vote and shuffle. Vertex stages used none in that run. Compute uses vote,
lane id, shuffle and mask.

`RX_D3D12_DUMP_SPV=<folder>` with `RX_D3D12_DUMP_KEY=<key>` (and optionally `RX_D3D12_DUMP_STAGE=4`)
writes the SPIR-V of that program. The fragment program with key `dc5db6b9f2ab0da3` has:

- 22 `OpGroupNonUniformBallot` and 8 `OpGroupNonUniformShuffle` instructions;
- 4 sampled-image descriptors and 5 interpolated inputs, with a `FragCoord` input;
- a vertex stage that consumes vertex attributes and writes those 5 interpolated outputs.

It is therefore a scene material, not a full-screen post-process that could be swapped for a
workgroup pass. The `SubgroupLocalInvocationId` in that SPIR-V is the AMD host's warped-guest
partition path; the guest's `uses_subgroup_invocation_id` flag is false, but its ballot and shuffle
uses are guest instructions.

## Why the check cannot simply be removed

- The DXIL has no requirement that forces a 32-lane wave. On a 16-lane adapter the driver would
  compile the shaders for 16 lanes and their subgroup operations would produce wrong results.
- A guest 32-lane warp on the Intel D3D12 adapter spans two 16-lane host waves. There is no wave
  operation across two waves.
- Workgroup memory and barriers are available only to compute-like stages (compute, mesh,
  amplification, and work graphs), not to vertex or fragment stages. The existing shared-warp
  emulation (the mesh fallback's `PlanSharedWarp` in the Eden SPIR-V back end) therefore cannot be
  used for the fragment stages that need the ballot and shuffle.
- The existing shared-warp emulation also requires a 32-thread workgroup, one warp per workgroup,
  no warp operation in a loop, and no early return inside an `if`.

Projects that emulate wider guest waves on smaller host subgroups hit the same wall on Intel's
16-lane Windows driver; the AnyPS5 spanned-wave note records that any-size spanned programs give
wrong 16-lane runs there and pins the driver to 32-lane subgroups.

## What a full D3D12 implementation would require

Not a shader-profile flag. It would require running the graphics stages as compute work with an
explicit software rasterisation path (or another renderer) so that a guest warp's 32 lanes can be
owned and synchronised by one workgroup. That is a renderer rewrite, not a translation change.

The complete renderer available today is Vulkan: Intel's Vulkan driver exposes the 32-lane subgroup
needed by the guest shaders, and the game falls back to it on these adapters. `pc-v4.0.0-44` and
later carry that fallback.
