# Rasterise/shade split prototype

This is the newest compute-rasteriser prototype, after `compute_raster_test.md`. It tests the
split the design needs: a generic compute pass writes **fragment invocation records**, a
separate compute pass runs the fragment program over them, and a third pass resolves depth
and alpha blending.

`record_raster_test_vertex.comp` is a 32-thread compute vertex stage. It reads the nine
pre-transform vertices from a UAV, scales their clip-space x/y by 0.75 and writes them to
another UAV. Each vertex also carries a UV coordinate.

`record_raster_test_raster.comp` is a 32-thread workgroup (one 8x4 pixel tile, one guest warp).
It reads those three clip-space triangles and for each tile clips them against the six frustum
planes (Sutherland-Hodgman, one of the triangles crosses the near plane), triangles the clipped
polygon, does the perspective divide, computes the barycentrics, coverage, interpolated depth,
**perspective-correct** colour and UV and writes a 48-byte record per pixel (`colour`, `uv`,
`depth`, `valid`, `triangle`).

`record_raster_test_shade.comp` is a second 32-thread compute shader. It reads those records
and emulates a guest warp's 32-lane ballot and shuffle in workgroup shared memory, then writes
the shaded colour (and the ballot/shuffle values packed into it) to a second UAV. It also
samples a 2x2 texture through an SRV and a static point sampler at the interpolated UV, and
derives screen-space UV gradients from the right and up neighbour records for `textureGrad`.
The texture has one mip and a point sampler, so those gradients do not yet change the sampled
value. It has no subgroup or wave intrinsics.

`record_raster_test_resolve.comp` is a per-pixel pass over the three triangle layers in draw
order. It tests the interpolated depth, blends with source alpha / one-minus-source alpha and
writes the final image.

`record_raster_test.cpp` runs all four pipelines in one command list (with UAV barriers
between them), reads the final image back and compares every pixel with a CPU reference.

## Run it

Use the same environment and `host.exe` compile command as `compute_raster_test.md`, replacing
the shader and host file names:

```powershell
& $env:LONGSHOT_GLSLANG -V --target-env vulkan1.1 -S comp `
  -o vertex.spv gpu\d3d12\tools\record_raster_test_vertex.comp
& $env:LONGSHOT_GLSLANG -V --target-env vulkan1.1 -S comp `
  -o raster.spv gpu\d3d12\tools\record_raster_test_raster.comp
& $env:LONGSHOT_GLSLANG -V --target-env vulkan1.1 -S comp `
  -o shade.spv gpu\d3d12\tools\record_raster_test_shade.comp
& $env:LONGSHOT_GLSLANG -V --target-env vulkan1.1 -S comp `
  -o resolve.spv gpu\d3d12\tools\record_raster_test_resolve.comp
& "$env:LONGSHOT_MINGW\bin\x86_64-w64-mingw32-clang++.exe" `
  --target=x86_64-w64-mingw32 -std=c++20 -O2 `
  -I "$env:LONGSHOT_DIRECTX_HEADERS\include" `
  -I "third_party\mesa-spirv-to-dxil\include" `
  gpu\d3d12\tools\record_raster_test.cpp -o host.exe `
  -ld3d12 -ldxgi -ldxguid -luser32 -lole32 -luuid -static -fuse-ld=lld
.\host.exe
.\host.exe --warp
```

On 2026-12-16 this passed:

```text
device: wave 32..64, shader model 6.6, warp 0
OK: 0 differences
device: wave 4..4, shader model 6.6, warp 1
OK: 0 differences
```

This is still a prototype. Its vertex stage is a synthetic transform, it has no stencil,
multisampling or render-target formats, and the fragment program is synthetic. The record
gradients are not independently verified (one mip), and implicit texture LOD is still missing.
The next compiler milestone is still the fragment compute wrapper for the game's fragment
programs.
