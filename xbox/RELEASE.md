# YeetShot Xbox preview 0.2.48

This preview contains one game-free package, signed with the public certificate beside it:

- `Longshot.msix` carries the YeetShot launcher, the Xbox host layer, the **native Direct3D 12 back end**
  (`longshot_d3d12.dll`, including its Mesa `spirv_to_dxil.dll` and Windows `dxil.dll` signer), and the on-console
  build tools (CPython with zstandard, llvm-mingw, the `host/` and `third_party/` sources, the ROMFS texture-mip
  optimiser, the BFRES model optimiser, the heap-definition trimmer, and `longshot-builder.exe`). This package does
  **not** carry Vulkan or Mesa Dozen.
- `LongshotXbox.cer` is the public certificate used to sign the package.

The package contains no game files or data derived from a game; the game module still comes from the player's own
dump. Remove the certificate from **Local Computer > Trusted People** in `certlm.msc` after testing if you no longer
want to trust packages signed by it.

## What changed since 0.2.47

- **Optimise ROMFS now trims the game's own heap definitions as well as textures and models.** After the three texture
  mip drops and the BFRES keep-3-LOD pass, the optimiser lowers the large pools defined in the game's heap config
  (texture heap and several other large heaps). On the PC this takes the game's own pool allocation from about
  **5.4 GB to about 2.7 GB** and lets the guest heap run at **`HOS_MEMORY_MB=9216`** instead of 9,472.
  Measured at 9216 and 720p, with the Minimum preset and the optimised ROMFS: private commit **~7.75 GB**, GPU
  dedicated ~2.57 GB, GPU shared ~3.02 GB, **working set + VRAM ~3.04 GB**. The working set + VRAM target is met; the
  5 GB total (RAM+VRAM) target is still not met.
- **Direct3D 12 now accepts shader model 6.4.** The previous 6.6-only gate (for 64-bit storage-buffer atomics) is
  lowered to 6.4; the Market shaders were verified to translate and render at 6.4 on the PC. `RX_D3D12_REQUIRE_SM66=1`
  restores the stricter gate.
- **Experimental copy-backed guest pools and host copy hooks** are in this tree (`RX_D3D12_COPY_POOLS=1`, default off)
  for the Series S work; they are not enabled by the console profile. The copy-backed route still renders hazy and
  costs far more memory (~11 GB private at 720p with the heap trims), and GPU-to-CPU writeback is not solved.
- Optimise ROMFS still makes a full copy of the selected ROMFS, drops the top three texture mips, keeps the three
  highest-detail BFRES LODs (no vertex welding), and writes `Longshot\game\romfs-optimised` (or the next free `-N`).

## Honest status and limits

**No Xbox Series S or Series X run has produced a verified frame yet.** Everything below is measured on the PC; the
Xbox path still needs a console run.

- **Series S shader model:** the Series S UWP Direct3D 12 probe reports **shader model 6.4** and mesh-shader tier 0.
  The 6.4 gate is now removed, but the probe also reports **`E_INVALIDARG`** from `OpenExistingHeapFromAddress` and
  `OpenExistingHeapFromAddress1`, so the D3D12 back end's in-place guest pools cannot be opened on that device. The
  copy-backed path is the only one that could run without those imports; it is experimental, not enabled by default,
  renders incorrectly in its current state and uses far more memory than 5 GB. Series X has not been probed.
- **5 GB shared limit:** with the heap-definition trim in Optimise ROMFS the minimum working `HOS_MEMORY_MB` is
  **9,216**; 8,192 still crashes during load. **Working set + dedicated VRAM fits 5 GB (~3.0 GB)**, but committed
  private (~7.75 GB) and total RAM+VRAM do not. The game's own heap requirement is the floor; renderer budgets cannot
  close the remaining gap. The 5 GB total target remains unmet.
- **No on-console build or play verified.** The package carries the builder and tools; a console build/run and a
  Series X probe still need to be done. The Vulkan/Dozen path (and the bounded no-BDA work from the `xbox-series-s`
  line) is not in this Direct3D 12-only package.

## Install

1. Open Device Portal (`https://<console ip>:11443`) > **Add** > `Longshot.msix`.
2. In Dev Home select **YeetShot**, press View, **View details**, and set **App type** to **Game** (an App gets about
   1 GB; a Game about 5 GB).
3. Put your own extracted `romfs` and `exefs` on a USB drive; the app finds `<drive>\Longshot\game\romfs` and
   `<drive>\Longshot\game\ExeFS`, or other layouts on removable storage.
4. **Optimise ROMFS** (recommended for memory), select the resulting `romfs-optimised` folder and build or play a
   module built for the Xbox. The optimiser trims textures, BFRES LODs and the game's heap definitions; keep the
   original ROMFS if you want to compare.
