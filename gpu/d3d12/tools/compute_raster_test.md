# Compute rasteriser prototype

This is the first milestone of `docs/dev/d3d12-compute-raster.md`: a standalone D3D12
compute test that rasterises a triangle and runs a 32-lane guest warp's ballot and shuffle
through the workgroup's shared memory, not through hardware subgroup operations. It is
not part of the game's renderer.

## What it checks

`compute_raster_test.comp` is a 32-thread compute shader. Each workgroup is an 8x4 tile of
pixels and is one guest warp. Each lane tests its pixel against a triangle, writes its
coverage bit to shared memory, forms the 32-bit ballot, reads another lane's value from
shared memory (the shuffle), and writes the result to a UAV. There are no subgroup or wave
intrinsics in the shader.

`compute_raster_test.cpp` converts that SPIR-V with Mesa's `spirv_to_dxil`, creates a D3D12
compute pipeline, dispatches the tiles, reads the UAV back and compares every pixel with
a CPU reference. It sets the DXIL bypass hash to the value the D3D12 runtime takes and
binds the storage buffer as a raw UAV (the same conventions the game's D3D12 back end uses).

## Run it

The test needs:

- a C++ compiler for `x86_64-w64-mingw32` (llvm-mingw),
- Microsoft's DirectX-Headers,
- `glslang`, `spirv_to_dxil.dll` and the Windows SDK's `dxil.dll`.

Set `LONGSHOT_MINGW`, `LONGSHOT_DIRECTX_HEADERS`, `LONGSHOT_GLSLANG`,
`LONGSHOT_SPIRV_TO_DXIL` and `LONGSHOT_DXIL`. From a work folder:

```powershell
& $env:LONGSHOT_GLSLANG -V --target-env vulkan1.1 -S comp `
  -o shader.spv gpu\d3d12\tools\compute_raster_test.comp
& "$env:LONGSHOT_MINGW\bin\x86_64-w64-mingw32-clang++.exe" `
  --target=x86_64-w64-mingw32 -std=c++20 -O2 `
  -I "$env:LONGSHOT_DIRECTX_HEADERS\include" `
  -I "third_party\mesa-spirv-to-dxil\include" `
  gpu\d3d12\tools\compute_raster_test.cpp -o host.exe `
  -ld3d12 -ldxgi -ldxguid -luser32 -lole32 -luuid -static -fuse-ld=lld
Copy-Item $env:LONGSHOT_SPIRV_TO_DXIL . -Force
Copy-Item $env:LONGSHOT_DXIL . -Force
.\host.exe
.\host.exe --warp
```

The device's wave range is printed. On 2026-12-16 this passed:

```text
device: wave 32..64, shader model 6.6, warp 0
OK: 0 of 4096 pixels differ
device: wave 4..4, shader model 6.6, warp 1
OK: 0 of 4096 pixels differ
```

The WARP run is a 32-thread workgroup on 4-lane host waves, so the ballot and shuffle path
does not depend on the host wave being at least 32. An Intel 16-lane run is still needed;
the shader has no subgroup operations, so there is no wave-size-specific path in it.

The host's extra output (the converted resource description and the `after ...` checks)
are diagnostic and can be removed once this is folded into the game's test tooling.
