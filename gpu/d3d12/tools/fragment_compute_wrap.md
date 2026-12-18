# Fragment-to-compute wrapper prototype

`fragment_compute_wrap.py` turns a fragment SPIR-V module into a 32-thread compute module. It is
the compiler-side prototype for the compute rasteriser: the fragment body becomes a regular
SPIR-V function, and a new compute entry calls it. The compute workgroup owns the guest's 32
lanes.

It currently supports:

- one `vec4` output;
- `vec4` attributes at locations 0..15, `FragCoord`, and `SubgroupLocalInvocationId`;
- straight-line `OpGroupNonUniformAny`, `OpGroupNonUniformAll`, `OpGroupNonUniformBallot` and
  uint/float `OpGroupNonUniformShuffle` lowered to Workgroup shared arrays with
  `OpControlBarrier`, using the active-lane mask; an unsupported subgroup operation is refused;
- implicit image samples lowered to `OpImageSampleExplicitLod`, with each coordinate exchanged
  with its 2x2 quad neighbours (`lane ^ 1` is x, `lane ^ 2` is y);
- `OpDemoteToHelperInvocation`, which keeps the lane running (so shared-memory barriers stay
  legal) and writes a zero validity word in a third buffer.

The input record is a row of eighteen `vec4`s per invocation (attributes at locations 0..15,
`FragCoord` at slot 16, active at slot 17.x); the output and validity buffers have one entry per invocation. These
three buffers are in descriptor set 3, leaving the game's sets 0/1/2 free.

Still unsupported: group operations or image samples inside divergent control flow or loops,
other builtins, extra image operands, `OpKill`, multiple outputs, and fragment-only operations
other than the ones above.

## Run it

Compile a synthetic fragment, wrap it, validate, then run the D3D12 compute host:

```powershell
& $env:LONGSHOT_GLSLANG -V --target-env vulkan1.1 -S frag `
  -o simple.spv gpu\d3d12\tools\fragment_compute_wrap_test.frag
python -I gpu\d3d12\tools\fragment_compute_wrap.py simple.spv wrap.spv
spirv-val wrap.spv
& "$env:LONGSHOT_MINGW\bin\x86_64-w64-mingw32-clang++.exe" `
  --target=x86_64-w64-mingw32 -std=c++20 -O2 `
  -I "$env:LONGSHOT_DIRECTX_HEADERS\include" `
  -I "third_party\mesa-spirv-to-dxil\include" `
  gpu\d3d12\tools\fragment_compute_wrap_test.cpp -o host.exe `
  -ld3d12 -ldxgi -ldxguid -luser32 -lole32 -luuid -static -fuse-ld=lld
.\host.exe
.\host.exe --warp
```

The subgroup source uses ballot plus float and uint shuffles and runs with `--subgroup`:

```powershell
& $env:LONGSHOT_GLSLANG -V --target-env vulkan1.1 -S frag `
  -o subgroup.spv gpu\d3d12\tools\fragment_compute_wrap_subgroup_test.frag
python -I gpu\d3d12\tools\fragment_compute_wrap.py subgroup.spv wrap.spv
spirv-val wrap.spv
.\host.exe --subgroup
.\host.exe --subgroup --warp
```

The multi-input source uses two attributes and `FragCoord` and runs with `--multi`:

```powershell
& $env:LONGSHOT_GLSLANG -V --target-env vulkan1.1 -S frag `
  -o multi.spv gpu\d3d12\tools\fragment_compute_wrap_multi_test.frag
python -I gpu\d3d12\tools\fragment_compute_wrap.py multi.spv wrap.spv
spirv-val wrap.spv
.\host.exe --multi
.\host.exe --multi --warp
```

The host fills 32 records (8 `vec4`s each), runs one 32-thread workgroup and compares the
output. The synthetic texture source
`fragment_compute_wrap_texture_test.frag` exercises the implicit-image lowering and validates
and converts; it does not have a host check yet.

On 2026-12-16 the simple, subgroup and multi tests passed on AMD (wave 32..64) and WARP (wave
4..4), and their wrapped modules passed `spirv-val` from Vulkan SDK 1.4.363.

## C++ port

`gpu/d3d12/d3d_fragment_wrap.cpp` is the production port. It is compiled into the D3D12
renderer (205 files in the build) even though the draw path does not call it yet. The standalone
driver exercises the same transforms without D3D12:

```powershell
& "$env:LONGSHOT_MINGW\bin\x86_64-w64-mingw32-clang++.exe" `
  --target=x86_64-w64-mingw32 -std=c++20 -O2 -static -fuse-ld=lld `
  -I gpu\d3d12 gpu\d3d12\d3d_fragment_wrap.cpp `
  gpu\d3d12\tools\fragment_compute_wrap_cpp_test.cpp -o cppwrap.exe
.\cppwrap.exe simple.spv simple.cpp.spv
spirv-val simple.cpp.spv
```

The C++ port wraps the local blocking fragment into the same feature set; its module passes
`spirv-val` and converts to compute DXIL. Its ID assignment differs from the Python tool, but the
tested modules have the same word counts and produce the same host results.

The C++ port also lowers `OpGroupNonUniformAny` and `OpGroupNonUniformAll` to the same Workgroup
shared memory ballots. The blocking fragment on the game's D3D12 path has 8 ballots, 8 shuffles
and 7 any operations; after wrapping, its in-game module had no `OpGroupNonUniform` instructions.
The active/helper mask is slot 17.x of the record. The synthetic host's new `--active` mode marks
only odd lanes active and checks that a ballot of an all-true predicate becomes `0xAAAAAAAA`;
it passes on AMD (wave 32..64) and WARP (wave 4..4).

The D3D12 shader compiler calls the C++ port behind `RX_D3D12_WRAP_FRAGMENT=1` (and optionally
`RX_D3D12_WRAP_KEY=<program key>`), after the fragment stage's descriptors have been rebound.
The wrapper's record, output and validity buffers are moved from set 3 to the UAV class space at
the first free UAV register. The conversion is diagnostic: the normal graphics fragment stage is
still compiled and the draw path does not use the compute module yet. `RX_D3D12_DUMP_WRAP_SPV`
dumps the wrapped module. On a p46 run, the blocking fragment wrapped after rebinding with three
buffers at UAV 1..3 and produced compute DXIL; the wrapped module passed `spirv-val`.

The resulting compute `Stage` is kept in `Program::compute_fragment` (the program cache format is
now 8) and `pipelines_early` makes its compute pipeline with the compute root signature. A p46 run
logged both the wrapper result and `compute pipeline made (23884 DXIL bytes)`. The draw path
still renders with the normal graphics fragment stage; the compute module is only diagnostic.

`RX_D3D12_WRAP_DISPATCH=<count>` now dispatches that pipeline after a matching draw over one
32-lane workgroup. Before the fragment it dispatches the diagnostic compute rasteriser pass
(`gpu/d3d12/shaders/fragment_raster_test.comp`), which writes one 8x4 tile of records for a fixed
triangle in 2x2 quad order. The host's `--raster` mode reads the tile back and checks the 2x2 lane
mapping, `FragCoord`, attributes, helper attributes and active mask; it passes on AMD (wave
32..64) and WARP (wave 4..4). The D3D12 dispatch builds the fragment stage's descriptor tables
from the draw's own state, puts the wrapper's raw record/output/validity UAVs at the first free
UAV registers, and runs on the compute root signature. A p46 run with the blocking fragment
logged the rasteriser, the fragment dispatch and 60 fps rendering without a device loss. The
triangle is hard-coded, there is one tile, the output is not read, and nothing is resolved to a
render target yet. In mode 0 the triangle is hard-coded; mode 1 reads the captured stream-output
vertices as described below.

The rasteriser's mode 0 is the fixed triangle the host's `--raster` mode checks. Mode 1 reads the
stream-output capture of the same draw: the game copies the captured vertices into the records
buffer and passes the vertex offset, stride, attribute count, viewport and vertex count in the
rasteriser's push block. It currently picks the largest-area triangle, uses the 8x4 tile around
that triangle's centroid, and writes the wrapper's eighteen-vec4 records. A normal wave-64 Market run
with `RX_D3D12_SO_CAPTURE=dc5db6b9f2ab0da3`, `RX_D3D12_WRAP_FRAGMENT=1`,
`RX_D3D12_WRAP_KEY=dc5db6b9f2ab0da3` and `RX_D3D12_WRAP_DISPATCH` copied 30 vertices, ran the
rasteriser and the wrapped fragment, and logged all 32 lanes active in the chosen tile. The normal
draw still renders; this is a diagnostic path, not the replacement renderer yet.

With `RX_D3D12_SO_FULL=1` the record buffer holds the whole 2560x1440 tile grid and the rasteriser
uses the dispatch's tile index instead of the centroid tile. In a normal wave-64 Market run the
single full-screen e40 triangle (512x512, one attribute) filled 8192 tiles and the wrapper
dispatched 8192 groups; the first tile read back with all 32 lanes active and the frame stayed at
60 fps. The e40 target is one slice of a 512x512x64 R10G10B10A2 3D texture (63 draws a frame),
with blending off. With `RX_D3D12_COMPUTE_ONLY` the normal e40 draw is skipped and a compute
resolve stores the wrapped output into that target slice; normal wave 64 then reaches the screen
through the compute path at about 55 fps.

The record, output and validity indices are `gl_WorkGroupID.x * 32 + gl_LocalInvocationIndex`, so
one dispatch can cover a grid of 32-lane record groups. The subgroup operations still run in the
workgroup of 32 lanes; only the buffer index is global. The synthetic host's `--groups=<n>` fills
`n * 32` records and checks every output; `--groups=1`, `2` and `4` pass, as do `--subgroup`,
`--active` and `--multi` with two groups, on AMD (wave 32..64) and WARP (wave 4..4). The game's
full-grid *e40* dispatch uses 8192 groups; other guest-warp draws still need the multi-triangle
and resolve work before they can be replaced.

The Python reference wrapper mirrors the same workgroup index; its simple module validates and
passes the host at one and two groups.
