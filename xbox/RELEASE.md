# YeetShot Xbox preview

This prerelease contains two game-free packages signed with the included public certificate:

- `Longshot.msix` includes the launcher, Xbox host, UWP Vulkan renderer, Mesa Dozen (`vulkan_dzn.dll`) and its DXIL
  runtime, plus the Python and llvm-mingw tools used by the experimental on-console builder.
- `LongshotXboxProbe.msix` measures UWP, memory, storage, audio, input, and D3D12 capabilities. It also checks
  shader-model 6.4 descriptor-array support and host-memory import behavior.
- `LongshotXbox.cer` is the public certificate required to install the sideloaded packages.

## Install on a Windows PC

These packages use a self-signed test certificate. Before installing an MSIX on Windows, download `LongshotXbox.cer`
from this release, open an elevated PowerShell window in the download folder, and run:

```powershell
Import-Certificate -FilePath .\LongshotXbox.cer -CertStoreLocation Cert:\LocalMachine\TrustedPeople
```

This adds the publisher certificate to the computer's Trusted People store; only do this for a certificate from the
release you intend to install. Then install `Longshot.msix`. Remove the certificate from **Local Computer > Trusted
People** in `certlm.msc` after testing if you no longer want to trust packages signed by it.

## What changed

- The console builder now uses temporary directories on the selected work drive with inherited permissions to address
  an Xbox access-denied error. This workaround still needs verification on the console.
- The probe keeps its XAudio mastering voice alive while testing source playback, correcting the earlier audio check.
- USB discovery now recognizes the supplied `<drive>\Longshot\game\romfs` and
  `<drive>\Longshot\game\ExeFS\main` layout without scanning the build-work directory.
- XAudio initialization and reset handling now report failures and wait for queued buffers to drain before freeing a
  stream. The probe also creates a stereo source voice, plays a brief tone, and records its completion callback.
- When Vulkan BDA is unavailable, the renderer can translate global-memory loads through a bounded table of up to
  eight imported pools exposed to the current recording. Each pool is limited to 64 MiB of guest address space;
  opt-in global stores are limited to 1 MiB per pool and remain disabled by default.
- Mesh/task draws also have a descriptor-backed compute fallback when BDA is unavailable, including indirect task
  input. It requires host-memory import, shader int64, and sufficient descriptor limits; this implementation has not
  yet been validated on Xbox.
- ROMFS and ExeFS are discovered, selected, and persisted independently. The selected ROMFS and ExeFS folders can
  reside on different removable drives. Build work stays under `<ROMFS drive>\Longshot\work`, and the game module is
  installed under `<ROMFS drive>\Longshot\game`.
- The launcher has a redesigned two-column setup screen with independent folder selectors, a contextual quick guide,
  and a concise activity panel.
- The Xbox app is **YeetShot** now: the package's display name, the launcher's title and subtitle, and these notes say
  YeetShot. The folders on your USB drive keep the `Longshot\` layout your game files are already in.
- The launcher's screen has a new look: a title area with the console, framed rows whose value sits right and whose
  focused one is lifted in the accent colour, a guide, a status line and an activity list, and a footer with the
  controller's keys and the package's version.
- The Direct3D 12 package carries what the back end loads beside itself (`third_party/mesa-spirv-to-dxil`'s
  `spirv_to_dxil.dll` and Windows' `dxil.dll` signer), and the launcher's Renderer row starts on **D3D12** when that is
  the only back end the package has, so the console package draws without a renderer to select first.
- Every package now carries the on-console build tools (a standalone CPython, llvm-mingw, and the `host/` and
  `third_party/` sources), with the `xbox-lift-fix` lift patch applied, so a player needs no second copy on the USB
  drive. The Rust builder's Xbox module build is still to be wired into the launcher: until it is, the Build row
  measures this console and the game module comes from a PC build.
- A console starts the Direct3D 12 back end with the measured low-memory profile: 128 MB of sampled textures, 32 MB of
  mirrors, a 1,024 MB working-set cap trimmed to 900 MB while playing, and the small-machine target and pipeline
  budgets. The Vulkan back end keeps its profile's `RX_VK_*` budgets. The working-set trim's page-fault cost has not
  been measured on a console yet.
- The **Optimise ROMFS** row now also optimises BFRES models, keeping the 5 highest-detail LODs and not welding
  vertices, after dropping each texture's top mip. The package bundles `scripts/model-optimise` and the runtime's
  existing HookyMod stack. It first copies the selected ROMFS, so its output is a full playable
  `Longshot\game\romfs-optimised` (or the next free `-N`) folder that the ROMFS row lists.
- The normal builder now routes shader-census and prompt-asset subprocess output to stdout. `--prepare` retains its
  stderr protocol, avoiding the reported PowerShell native-command error during the normal build.
- The probe records whether the one-byte Device13 heap-import query succeeds, then still tests a full aligned 16 MB
  allocation. A rejected one-byte query no longer prevents the meaningful full-size test.
- Series S caps renderer shader/pipeline and asynchronous shader-load workers at one; Series X caps each at two to
  reduce transient pressure on shared CPU/GPU memory. This is a concurrency safeguard, not a guarantee that the
  complete renderer fits the app's memory limit.
- The launcher now caps VMA-managed renderer allocations at half of the expected app-memory limit, up to 2 GB on
  Series S or 4 GB on Series X; it falls back to 2 GB when the expected limit is unavailable. This is not a total
  app-memory cap, and imported-pool mirrors have separate limits.
- The supplied Xbox hookshot artwork now brands the launcher, package assets, website, and compiled game's
  start-up screen. The previous image is preserved as an unused original asset.
- The website settings guide now builds from the restored menu reference, the site consistently uses the Xbox hookshot
  logo, and public progress titles neutralize remaining case variants of game-specific names.

## Experimental status and limitations

The Series S probe report from package 0.2.9.0 measured shader model 6.4, D3D12 mesh shader tier 0, and successful
creation of a bounded non-uniform SRV-array pipeline. Both `ID3D12Device3::OpenExistingHeapFromAddress` and
`ID3D12Device13::OpenExistingHeapFromAddress1` returned `E_INVALIDARG` for the tested ordinary and guest-window
allocations. The probe's source-voice failure is inconclusive because that version destroys its mastering voice before
creating the source voice; the corrected probe needs to be run on the console.

When Vulkan buffer device addresses (BDA) are unavailable, the renderer enters a limited bound-buffer compatibility
mode. A bounded guest-address table is implemented: it searches up to eight imported pools with statically indexed
storage-buffer descriptors, and only translates accesses within the configured ranges. Pointers outside those ranges
remain unsupported. The mesh-to-compute fallback has an experimental descriptor-backed no-BDA path, gated on
host-memory import, shader int64, and descriptor capacity. Neither it nor imported-pool access has been validated on
console; rendering and full gameplay remain unverified on Series S or Series X. The UWP/Dozen mesh-tier result
describes this app path, not the console silicon's separate GDK capabilities. The Series S probe also measured a
5,120 MB app memory limit and a 4,864 MB CPU commit ceiling. Current upstream Dozen gates BDA and descriptor indexing
at D3D12 shader model 6.6; the reported 6.4 path supports fixed-size dynamically indexed storage-buffer arrays but not
nonuniform indexing or runtime descriptor arrays. Dozen storage-buffer array binding and imported-pool access remain
unverified on console. The failed host-import attempts leave the current guest-pool and mesh fallback paths unverified
on the tested Series S; a successful D3D12 SRV-array pipeline alone does not establish Vulkan or gameplay support. On-console
Python/clang building and a Series X probe also remain unverified.

The packages contain no game files or data derived from a game. The certificate is public and contains no private
signing key. After installing, set the app type to **Game** in Dev Home for useful memory measurements.
