# Fragment-to-compute wrapper prototype

`fragment_compute_wrap.py` takes the SPIR-V of a small fragment shader and emits a 32-thread
compute shader. It is the first compiler-side prototype for the compute rasteriser: the guest
fragment body runs as a regular SPIR-V function, called from a new compute entry point. The
compute entry loads its input record at `LocalInvocationIndex` from a `vec4` storage buffer and
stores the fragment output to a second one. Straight-line `OpGroupNonUniformBallot` and
`OpGroupNonUniformShuffle` (float) operations are lowered to Workgroup shared arrays with
`OpControlBarrier`, so the workgroup owns the 32 guest lanes.

It is deliberately limited to the smallest useful shape:

- exactly one `vec4` fragment input and one `vec4` fragment output, at any locations;
- no builtins (`FragCoord`, `FrontFacing`, ...), images, derivatives or implicit LODs;
- subgroup operations only outside divergent control flow (a straight-line block), with all 32
  lanes active; ballot and float shuffle only;
- no other entry points.

It is a standalone prototype. It is not wired into the D3D12 shader compiler or the rasteriser
yet; the guest fragment shader and its 32-lane warp operations still need the real wrapper.

## Run it

Compile the synthetic fragment shader, run the wrapper, validate the result, then run the
D3D12 compute host:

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

The subgroup test uses the second fragment source and `--subgroup`; it compares the ballot
(odd lanes set) and a shuffle of lane 1:

```powershell
& $env:LONGSHOT_GLSLANG -V --target-env vulkan1.1 -S frag `
  -o subgroup.spv gpu\d3d12\tools\fragment_compute_wrap_subgroup_test.frag
python -I gpu\d3d12\tools\fragment_compute_wrap.py subgroup.spv wrap.spv
spirv-val wrap.spv
.\host.exe --subgroup
.\host.exe --subgroup --warp
```

The host fills 32 `vec4` records with `(i, i+0.5, -i, 1)`, runs one 32-thread workgroup and
compares the output buffer with the input.

On 2026-12-16 this passed:

```text
device: wave 32..64, warp 0
OK: 0 differences
device: wave 4..4, warp 1
OK: 0 differences

device: wave 32..64, warp 0
OK: 0 differences
device: wave 4..4, warp 1
OK: 0 differences
```

Both transformed modules pass `spirv-val` from Vulkan SDK 1.4.363.
