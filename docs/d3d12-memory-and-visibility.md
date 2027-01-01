# The Direct3D 12 back end: memory, and the game's visibility work

The PC and the Xbox package now run the Direct3D 12 back end (`gpu/d3d12/`, built by `gpu/d3d12/build.py`;
`RX_D3D12=1` selects it, and the PC build makes it the default). This page records two things measured
on this PC: how much memory the back end's path actually uses against the two limits a player asked for
(working set ≤ 5,000 MB; RAM + VRAM ≤ 12 GB, then a tighter 9 GB ask), and where the game's visibility
work already happens — plus the two back-end gaps that are visible in a run.

Every number below is a measurement, not an estimate, and section 4 says exactly how they were taken.

## 1. The limits, and what was measured

The game was run through the control bridge (`scripts/longshot_ctl.py launch ... --repo-save
market-entrance`) with `RX_D3D12=1 HOS_WS_CAP_MB=5000 HOS_MEMORY_MB=9472`, teleported across maps
(`teleport 3/1/0`), and sampled every 3 s from outside: the process's working set and private committed
bytes (`Get-Process`), and the process's GPU memory counters (`\GPU Process Memory(*)\Dedicated Usage`
and `\Shared Usage`).

| map | working set max | committed (private) max | VRAM dedicated max | GPU system memory max |
|---|---|---|---|---|
| **desktop budgets** (`RX_D3D12_TEXTURE_BUDGET_MB` unset: the card-sized rule, 10,925 MB) | | | | |
| Market | 5,000 MB | 20,448 MB | 10,220 MB | 6,815 MB |
| **budgets for a small machine** (texture 3,072 MB, mirror 256 MB, target pool 128 MB) | | | | |
| Market | 4,620 MB | 16,066 MB | 6,862 MB | 7,154 MB |
| Hyrule Field | 4,258 MB | 15,364 MB | 6,567 MB | 5,681 MB |
| Kokiri Forest | 4,975 MB | 17,731 MB | 8,499 MB | 6,100 MB |
| Market (again) | 4,817 MB | 16,510 MB | 6,996 MB | 6,100 MB |

* **The 5,000 MB working-set figure is not a limit that holds by itself.** `HOS_WS_CAP_MB` sets the
  process's working-set *quota maximum*, and Windows only enforces that maximum when the system is short
  of memory; with RAM free the game grows past it. Measured: with a 4,000 MB quota and 18 GB of RAM free
  the game reached **8,800 MB** resident; with the same quota while another process held ~4.8 GB, the
  working set sat exactly at the cap (4,500 MB). So a player's limit needs an active trim: section 1b.
* **RAM + VRAM as Task Manager shows it** (working set + dedicated VRAM): 15.2 GB at desktop budgets in
  Market; 11.4–13.5 GB at the small-machine budgets (Market 11.5, Hyrule Field 10.8, Kokiri 13.5).
* **"Shared" as committed + VRAM** (committed private + dedicated + GPU system memory): 33–37 GB at
  desktop budgets in Market; 27.5–29.7 GB at the small-machine budgets.

So **12 GB of working set + VRAM is nearly reachable** (10.8–13.5 GB measured, Kokiri Forest the worst),
and **9 GB is not reachable with switches alone**. The blockers are concrete:

1. **Committed alone is 15.4–17.7 GB**, which is above 12 GB before VRAM is counted. With
   `HOS_MEMORY_MB=9472` the game's guest heap is 6,556 MB (the host asks for 9,472 MB of guest memory);
   the rest is the renderer's committed resources — its GPU system-memory allocations alone are
   5.7–7.2 GB — plus the caches. Committed cannot go below the guest's touched pages, so a 9 GB
   RAM+VRAM target needs a *much* smaller guest memory setting, and that is a host decision, not a
   renderer one: `HOS_MEMORY_MB=7168` was tried and the game died at boot (guest fault 3 s in, before
   the first present), so the game does not fit in that little guest memory as it stands.
2. **Dedicated VRAM is 6.5–8.5 GB at a 3 GB sampled-texture budget.** The rest is render targets
   (~900 MB), the texture heaps' slack, VRAM mirrors, the pipeline store and the upload rings. Lowering
   the texture budget further costs texture quality (thrashing), and the targets and heaps need a
   renderer change, not a switch.

## 2. The levers that exist

| switch | default | what it holds |
|---|---|---|
| `HOS_MEMORY_MB` | the build's | the guest memory the game is given (heap ≈ 69 % of it) and so most of committed |
| `HOS_WS_CAP_MB` | off | a working-set quota maximum (`host/ws_floor.h`) — enforced by Windows only under memory pressure, so it is not a guarantee on its own |
| **`RX_D3D12_WS_TRIM_MB`** | off | **new**: the working set the renderer itself keeps under a ceiling: every `RX_D3D12_WS_TRIM_PRESENTS` presents (120) a working set over it is trimmed with `EmptyWorkingSet` (pages not in use dropped, quota untouched, they fault back in). `d3d_texture.cpp` `ws_trim_present`, called from `d3d_present.cpp`'s present path |
| **`RX_D3D12_WS_CAP_MB`** | off | **new**: at the first present after shader preparation, make the process's working-set quota this hard maximum (`SetProcessWorkingSetSizeEx`). Shader preparation is not capped; the quota starts with the first presented frame. `d3d_texture.cpp` `ws_trim_present` |
| `RX_D3D12_TEXTURE_BUDGET_MB` | the card's rule (10,925 MB here) | the sampled textures held in VRAM before the longest-unused go |
| `RX_D3D12_MIRROR_MB` | 1,536 | GPU-visible copies of guest pools (VRAM), held until the pool is freed |
| `RX_D3D12_TARGET_POOL_MB` | 256 | render targets kept for reuse |
| `RX_D3D12_PIPELINE_STORE_MB` | 4,096 | the pipeline store's capacity |
| `RX_D3D12_WARM_COMPUTE` | 0 (Xbox: 1) | the pipelines that took a quarter of a second or more are made ahead at the next start: 512 at most, 48 MB of shaders |
| `RX_D3D12_DRAWS_AHEAD` | 0 (Xbox: 30) | Precompile makes the pipelines of the draws play asked for, and for that many minutes those of the players' lists; on the disk only |
| `RX_D3D12_BOUNCE_CAP_MB` | 16 | the per-frame bounce allocations |
| **`RX_D3D12_LEAN_MEMORY`** | off | **new**: gives the budget switches above their small-machine values (texture 3,072, mirror 128, target pool 64, pipeline store 512) and turns on `RX_D3D12_WS_TRIM_MB=4000`, *when a switch of its own is not set*. Nothing changes unless it is asked for; a switch set by hand still wins. `d3d_device.cpp` `env_int`, the texture budget's own read in `d3d_texture.cpp` |

The measured "small machine" row above is what `RX_D3D12_LEAN_MEMORY=1` now does in one switch (it was
measured by setting the four budgets by hand, which is exactly what the switch expands to).

## 1b. The 10 GB RAM+VRAM target

The player then asked for **RAM + VRAM ≤ 10 GB** (read as working set + dedicated VRAM). The best
configuration measured, and what it gave on the maps (all on the user's D3D12 build, `HOS_MEMORY_MB=9472`):

    HOS_WS_CAP_MB=4500 RX_D3D12_LEAN_MEMORY=1        (texture 3072, mirror 128, target 64, pipeline 512)
    RX_D3D12_WS_TRIM_MB=4500 RX_D3D12_WS_TRIM_PRESENTS=60

| map | working set max | dedicated VRAM max | WS + VRAM max | WS + VRAM average |
|---|---|---|---|---|
| Market | 4,500 MB | 9,394 MB (map load) | 13.6 GB | 11.7 GB |
| Hyrule Field | 4,500 MB | 7,547 MB | 12.0 GB | 11.3 GB |
| Kokiri Forest | 4,482 MB | 7,486 MB | 12.0 GB | 11.2 GB |
| Market (again) | 4,479 MB | 6,472 MB | 11.0 GB | 11.0 GB |

**10 GB is not reached with switches alone: the best is 11.0–13.6 GB** (average ~11.2–11.7 GB; the
peaks are the map-load texture uploads). Pushing the budgets lower did not help — texture 2,048 / mirror
64 / target 32 measured *worse* VRAM (7.3–8.7 GB) because the churn of evicting and re-uploading
textures costs more than it saves. What stands between the measured 11–13.6 GB and 10 GB:

1. **Dedicated VRAM 6.5–9.4 GB** with a 3 GB sampled-texture budget: the rest is render targets
   (~0.9 GB live), the 32 MB placed-texture heaps the driver counts (~2.7 GB of which ~0.3 GB free),
   mirrors, rings and the pipeline store. Reaching ~5 GB VRAM needs renderer changes — a smaller
   texture-heap block, tighter render-target lifetime, and no VRAM mirrors — not a switch.
2. **The 4.5 GB working set** is the floor once the game's touched pages are counted; the rest of the
   total has to come out of VRAM.
3. The game's **committed** is 15–18 GB and cannot go under 10 GB with `HOS_MEMORY_MB=9472`;
   `HOS_MEMORY_MB=7168` died at boot. So under the *committed + VRAM* reading, 10 GB is not reachable at
   all without a much smaller guest memory setting and a game that fits it.

`RX_D3D12_WS_TRIM_MB` is the lever that makes the working-set half of the target a guarantee rather than
a hope (it trims whatever the system's memory pressure); the VRAM half is the renderer work above.

## 3. The game's visibility work, and the two D3D12 gaps

**The game does its own culling on the GPU.** Its compute culling passes (program key `53caac5f` among
them) write the indirect draw arguments and counts, and it asks for occlusion query results to decide
what stays: the renderer's job is to give those asks the GPU's real samples-passed counts.

* **Vulkan** does exactly that (`gpu/vk/vk_replay.cpp`'s "Real occlusion counts", on unless
  `RX_VK_OCC_QUERIES=0`: each report's run of draws gets a real occlusion query, its count is copied
  into host memory or read from the pool), so the game's occlusion culling works there. It also
  implements the copies the game makes of its own textures.
* **Direct3D 12 has it behind a switch, off by default** ([its page](d3d12.md#44-the-games-occlusion-queries)):
  `RX_D3D12_OCC_QUERIES=1`, the launcher's **Occlusion culling (test)** on the Advanced tab, gives the game the GPU's counts. It was tried with a made-up game's boxes only
  (`xbox/app/test/test_renderer.cpp`), and on a Series S by the owner, whose pictures had faults that are not explained yet. A wrong 0 is an object that
  vanishes. Without the switch every report says "in view", so the game's occlusion culling cannot cull, and more
  geometry is drawn than the Vulkan path draws. What it saves was not measured.
* **Texture-to-buffer copies are made since this page was first written** ([its page](d3d12.md#817-a-texture-copied-into-a-buffer)), not
  tried in the game yet. What is still left out is named there and in the log (`skipped(6, ...)`).
* **Scaled texture copies are made since this page was first written**, by a compute pass (`scaled_copy`, `shaders/scaled_copy.comp`),
  but only from one 2D colour image into another. Those of a volume, of several layers, of multisampled, depth, integer or compressed
  formats, and copies between formats of other families, are still left out (`skipped(7, ...)`, the reason in the log).

The Market run of section 1, with neither kind made, counted 5,512 copies made and 265 left out. It was not counted again.

## 3b. What the GPU drew, in the game's memory

On the console a texture the GPU drew is in memory once the drawing is done. The game draws each chunk of terrain's tile on the GPU and later
moves it with a CPU copy of its memory. Here the texels are in the render target alone, and the copy of a tile was all zero.

A small target with levels (1 MB at most, `gpu/vk/drawn_writeback.h`, the Vulkan back end's rule) that was drawn in one go is copied into a
buffer two presents later, and into its memory once the GPU is past that (`d3d_texture.cpp`, `drawn_back_frame`; `d3d_drawn_back.h`).
Nothing waits for the GPU. It goes only into memory still all zero or as its last write-back left it, whole or not at all, and never over what
the CPU wrote since the drawing. The log: `small textures the GPU drew written into their memory`.

What the game moves into the memory of such a target afterwards is the texture from then on (`moved_in`, looked at when it is sampled or copied): a
drawn target was the texture for good before, so a tile moved into the slot of an older one showed the older one. The log: `the game moved ... textures
into memory the GPU had drawn`.

Both are off: `RX_D3D12_DRAWN_WRITE_BACK=1`, the launcher's **Ground tiles (test)** on the Advanced tab, turns them on. No console has run them.

## 4. How the numbers were taken, and honesty notes

* Run: `python -I scripts/longshot_ctl.py launch "C:\Users\barto\Games\Longshot\default"
  --repo-save market-entrance --run <dir> --ready bridge` with the environment above; then
  `status`, `press A` if the title screen is up, `teleport N`, `quit`. The sampling loop read outside
  the game every 3 s: working set and `PrivateMemorySize64` per process, and the `GPU Process Memory`
  performance counters for the game's pid, summing dedicated and shared usage over its instances.
* The D3D12 numbers are the **user's built game** (`v4.0.0-40-g30e05e9f`, source `aa7a3a58` in
  `C:\Users\barto\Games\Longshot\default`), not a build from this checkout, because the PC build path
  is owned elsewhere. `RX_D3D12_LEAN_MEMORY` is in this checkout's `gpu/d3d12/`; it compiles
  (`build.py`, 192 files) and is the one-switch equivalent of the measured row, but the switch itself
  was not run in game — the row above was measured with its four expanded switches, which the switch
  only copies.
* "Shared" figures are reported in both readings because they are not the same quantity: working set +
  dedicated VRAM (Task Manager's memory + GPU) and committed + VRAM (which double counts GPU
  allocations backed by system memory that also appear in committed). The limit the user named (working
  set ≤ 5 GB) is the first column and it holds; the 12/9 GB figures were understood as the first
  reading under section 1's bullets, with the second reading given so there is no ambiguity.
* The runs were taken while another game process was preparing shaders on the same PC (3.5–4.8 GB of
  working set and its own CPU load); that does not change the game's own working-set cap, but it is a
  reason frame rates in the logs are not quoted here as measurements.
