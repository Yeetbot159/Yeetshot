# Fragment-to-compute wrapper prototype

`fragment_compute_wrap.py` turns a fragment SPIR-V module into a 32-thread compute module. It is
the compiler-side prototype for the compute rasteriser: the fragment body becomes a regular
SPIR-V function, and a new compute entry calls it. The compute workgroup owns the guest's 32
lanes.

It currently supports:

- one `vec4` output;
- `vec4` attributes at locations 0..7, `FragCoord`, and `SubgroupLocalInvocationId`;
- straight-line `OpGroupNonUniformBallot` and uint/float `OpGroupNonUniformShuffle` lowered to
  Workgroup shared arrays with `OpControlBarrier`;
- implicit image samples lowered to `OpImageSampleExplicitLod`, with each coordinate exchanged
  with its 2x2 quad neighbours (`lane ^ 1` is x, `lane ^ 2` is y);
- `OpDemoteToHelperInvocation`, which keeps the lane running (so shared-memory barriers stay
  legal) and writes a zero validity word in a third buffer.

The input record is a row of eight `vec4`s per invocation (attributes at their locations,
`FragCoord` at slot 6); the output and validity buffers have one entry per invocation. These
three buffers are in descriptor set 3, leaving the game's sets 0/1/2 free.

Still unsupported: group operations or image samples inside divergent control flow or loops,
other builtins, extra image operands, `OpKill`, multiple outputs, and fragment-only operations
other than the ones above. The wrapper is not integrated into the D3D12 shader compiler or the
rasteriser yet.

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
