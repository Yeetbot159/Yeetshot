# FPS counter (`system/fps-counter`)

A system mod, optional (`required = false`: the player may turn it off in the Mods tab, which takes the counter and its
rows away).

The frame rate in a corner of the screen, and as much more as the player chooses, as the renderer's own counter drew it
until #2434: the frame time with its 1% low, a graph of the last 4 seconds, where each frame's time goes (the game, the
renderer, its waits, pacing; the render thread's lane; the GPU's time; shaders built and draws left out), and at Dev the
renderer's own counters, with DLSS 5's GPU time (NR time, under GPU time) and memory (NR VRAM, under the VRAM line)
while it runs (`DevStats` `nrTime`, `nrVram`). At the foot, at Dev or at every level when asked: the version, the CPU, the GPU and its driver,
and the render lines (the size the 3D is drawn at, and what upscales it).

One HUD root: a column of up to three Canvases with no plate, drawn as the renderer's own counter drew them, every text
outlined by the game (`d.text`'s `shadow`): the head (the number, in even digit cells so it never shifts, held on the
edge between two rates so it does not flicker), the graph (its line over an area fading to the floor, or the
Breakdown's parts as bars) and the body (the legend, Dev's
numbers, the footer). Nothing runs while the counter is Off, and the renderer then measures nothing. While it shows, a
timer reads the texts four times a second. From the graph on, its columns are read by their time as a new one comes
(`stats.history`, and again as the newest fills) and drawn into one Canvas (`graph.ts`: a few bulk commands from typed
arrays, `createCanvas`'s `redraw`, no render), a column wider than the graph at the left and two at the right; the game slides it by one
`drift` on the present clock, re-anchored with each drawing, and the graph's box clips both ends, so a column scrolls
in at the right once complete (about two slots behind the present) and out at the left.
Its test holds every frame, at Dev at the Large size, under 2 ms of script.

## Settings and keys

The renderer's old rows, with their keys, all kept in `longshot_options.ini`:

- `fps_counter` (choice: Off, FPS, Frame time, Graph, Breakdown, Dev; Off; Debug tab, after Cheats): the level.
- `fps_counter_position` (choice: the four corners; Top right) and `fps_counter_size` (Auto, Small, Medium, Large).
- `fps_counter_load` (toggle; off; Debug tab, after the size): three lines under the counter at every level but Off, `CPU 45%  GPU 88%`,
  `RAM 4.6 / 5.0 GB`, `VRAM 2.1 / 4.4 GB`, for a console, where the CPU and the GPU share one memory. Built to cost next to nothing: three
  short texts, read with the counter's and drawn only when one changed, no history, no graph; what the system does not tell is left out.
- `benchmark` (choice: Off, 30 seconds, 1 minute, 3 minutes, 5 areas; never kept; Debug tab, after the load's): a run. It starts 3 seconds after the
  menu is shut (`src/benchmark.tsx`), counts every frame the renderer presents (`stats.history(since, true)`, `src/tally.ts`), and shows the
  average frame rate, the 1% low over the whole run, the longest frame and the frames of 100 ms or more, beside the last result. The log
  has them in three lines that begin with `benchmark:`, with a frame's time by its parts. Opening the menu stops it.
  `5 areas` plays by itself (`src/tour.ts`), in this order: the player's saves are copied to `<saves>/save/.benchmark` and the game's autosave
  between maps is held; Link is put down in Hyrule Field and turned back through its gate to Kokiri Forest on foot (15 s at most, else he
  is taken there); Kokiri Forest, Hyrule Field, the Market, Goron City and Zora's Domain are each let settle for 5 s and measured for 20 s,
  the sticks moved the same way in each; what changed in the saves is put back, the copy removed, and
  `benchmark_reports/benchmark_<date>_<time>.txt` written beside the log: each area's numbers, what happened and when, and a line for each
  second. The log has the same as it goes, every fifth second of the last. Opening the menu ends it the same way. The autosave stays held
  until a save is loaded. A tour the console or a crash ended puts nothing back: the next start says so in the log, and the copy stays
  until the next tour.
- On the FPS counter details page: `version_and_hardware_at_every_level` (off), the Dev lines `vram_line` ...
  `write-backs_line`, `cpu_and_gpu_lines` and `render_lines` (all on).

No keys.

## API and permissions

- `longshot/stats`' `frame(detail, render)` and `history(since, raw)`, under **`stats.read`**: the renderer's frame statistics at
  the level's detail.
- `longshot/stats`' `load()`, under **`stats.read`** too: how busy the CPU and the GPU are and the memory in use, for the three lines.
- `longshot/stats`' `system()`, under **`stats.system`** (medium: the hardware's names identify the PC, so the mod holds
  no way off it): the footer's version, CPU, GPU and driver.
- `longshot/ui`, a HUD root, under **`ui.hud`**: the counter.
- `longshot/storage`, under **`storage`**: the benchmark's last results, and that a tour is going on.
- `longshot/settings-host`, under **`settings.host`**: whether the menu is open, and the tour's saves, held autosave and report (`benchmark`).
- `longshot/world`'s `travel`, under **`state.write`**, `longshot/input`'s pad filter, under **`input.write`**, and where Link stands, the
  camera looks and which map is loaded, under **`state.read`**: the tour's alone.
- `longshot/settings`, `longshot/time`, `longshot/log`.

## Sites and hooks

None.

## Testing

```sh
Longshot.exe mod test game/mods/fps-counter
```
