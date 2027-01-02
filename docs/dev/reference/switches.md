# Switches

A switch is an environment variable the game reads: `RX_` names in the renderer, `HOS_` names in the host runtime, and a
few `LONGSHOT_` names. Every one has a row in [`gpu/vk/switches.def`](../../../gpu/vk/switches.def), which says what the game
does with it unset and what setting it does. That file is the full reference; this page explains how switches are read and
lists the ones developers use.

Build switches (read by `longshot-builder`, not the game) are in [the build](build.md#build-switches). Profiling
switches are in [profiling](profiling.md). When to add a switch and how to choose its default is in
[standards](../standards.md#switches).

## How the game gets them

The game reads its switches from its environment alone. The builder, which starts every run of it, finishes that
environment first (`build_core::game_env`), from, in order:

1. **The environment.** A name already set when the builder starts the game wins.
2. **One switches file.** An explicit `HOS_ENV_FILE` selects that file alone (a relative path is the game's working
   folder's). Otherwise the builder reads `<profile>/longshot_env.txt` when present, falling back to the game folder's
   `config/longshot_env.txt`, then `longshot_env.txt` at its root, when the profile has no file or the game starts
   without a profile. An empty profile file overrides the build file.

`HOS_START_SLOT` is the profile's `profile.json` `start_slot` alone: one the environment or the file brought is taken
away. The builder's log says each line it left out and why.

The file is the builder's as well as the game's. Its lines, taken by the same rules, answer the builder's own switches
(the build's, `LONGSHOT_JOBS` and the like, through `build_driver::env`, and `HOS_CONTROL`, the bridge the builder
serves) for a name the environment leaves unset: `HOS_ENV_FILE`'s, or the profile's `longshot_env.txt` (`play` reads
it once the profile is known, before it builds), or the game folder's (`longshot-builder game`).

Settings from the Insert menu live in a separate file, [`settings.toml`](#the-options-file). A setting is never a
switch: `LONGSHOT_SET=<mod id>:<key>=<value>` (or the game's `--set`) sets any of them for one run, and the settings file
keeps the player's own value. The switches that only stood in for a setting are gone (below).

### longshot_env.txt

- One `NAME=VALUE` a line. `#` starts a note, on a line of its own or after a value and a space. A UTF-8 BOM is fine.
- Players pass this file around, so it only takes the game's own names (`RX_`, `HOS_`, `LONGSHOT_`, `EDEN_`, `NVN_`,
  `SDL_`) and **no paths**. Left out:
  - any value with a `/`, `\`, drive letter or `~`;
  - switches ending in `_FILE` or `_DIR`, and those that write files or press buttons on a timer (`HOS_INPUT_SCRIPT`,
    `HOS_INPUT_LIVE`, `RX_VK_MENU_SCRIPT`, `RX_VK_SHOTS`, `RX_VK_DUMP`, `HOS_CRASH_TEST` and others:
    `build_core::env_line` and `build_core::env_own`'s lists);
  - `HOS_ENV_FILE`, `HOS_CONTROL_PEER_SID` and SDL's library overrides. (`HOS_CONTROL_PEER_SID` is the builder's own: it
    reads it from its real environment alone when it makes the control bridge's pipe, so no file, `HOS_ENV_FILE`'s
    either, lets another user in.)

  `HOS_CONTROL` is taken as a bare name (no `/` or `\`): the builder listens there ([control bridge](control-bridge.md)).
- The file `HOS_ENV_FILE` names has none of these limits: use it for a scripted or A/B run, so the player's file stays as
  it is. Its settings come from the run's own profile (`LONGSHOT_PROFILE`'s `settings/settings.toml`), the only place the
  game reads them from.
- The sandbox's own switches (`HOS_SANDBOX`, the builder's pipes and notes: `build_core::env_own`) come from neither
  file: from the real environment only.
- Neither file gives the dynamic loader's names (`LD_PRELOAD`, `LD_LIBRARY_PATH` and every `LD_*`) or
  `LONGSHOT_GAME_MODULE`: code loaded into the game comes from the real environment only. On Windows, whose names are
  case-blind, a file gives names in capitals only (`hos_sandbox=0` is left out, not taken for `HOS_SANDBOX`).
- A value that is not a number for a [row](#the-switch-table) that takes one is said and left out. Nothing in the file
  stops the game starting.
- The game's log (in play, the builder's lines copied into `longshot_log.txt`) says `env: longshot_env.txt: <name> left
  out (...)` (or `env: HOS_ENV_FILE: ...`) for each line left out.

### On and off

An on/off switch is **off** when it is unset, empty, `0`, `false`, `off` or `no` (any case), and on for anything else
(`env_on` in `gpu/vk/compat/longshot_env.h`; `build_compile::options::on` in the builder). A switch that is on by default (`HOS_AUDIO=0`,
`HOS_VCORES=0`) is turned off by the same words (`env_on_or`). Some older `gpu/vk` switches are still read as numbers, where
only `0` is off. A switch that takes a number or a list reads its value as its row says.

### What the log says

- `vk: switches set (n): NAME=value (kind), ...` lists every switch the run set.
- `env: NAME is set, and is not a switch of this build: ...` for a set `RX_` or `HOS_` name that is no switch (misspelt,
  from another build), and `env: NAME is set, and is no longer a switch (since ...): ...` for a removed one (any family):
  the builder says them, for every name the game is started with, the environment's and the file's
  (`build_core::game_env`).
- `vk: policy:` lines show the hardware rules and mark with `*` any value a switch set ([architecture](architecture.md)).

## The switch table

Each row of `gpu/vk/switches.def` is `SW(name, kind, type, "unset", "set")`, sorted by name; a removed switch is
`GONE(name, "YYYY-MM-DD", "what a run that still sets it gets")`, and a switch that sets a setting is
`SETTING(name, "mod id:key")` ([below](#switches-that-set-a-setting)). The kinds (`gpu/vk/switches.h`):

| Kind | Meaning |
|---|---|
| `diag` | Logging, statistics, dumps, self-checks, fault injection: nothing changes unless set |
| `tune` | A number with one built-in default for every PC |
| `kill` | Turns off (or back to an older way) something that is on for everyone |
| `attempt` | Turns on something off for everyone: an experiment nobody ships |
| `hw` | Unset, it follows the PC (GPU vendor or driver, VRAM, CPU count, OS) |
| `player` | A setting the player has (Insert menu, options file), or one the launcher or `longshot-builder` sets |

The comment where a switch is read says how it works in detail.

## Adding or removing a switch

The rules (when, which default, when to remove) are in [standards](../standards.md#switches). The mechanics:

1. **Add a row** to `switches.def` for every new `RX_`, `HOS_` or `LONGSHOT_` name the game reads, sorted by name, with
   its kind. A default that depends on the PC is read in [device policy](architecture.md#device-policy).
2. **To remove one**, delete its reads and turn its row into `GONE(...)`.
3. **A choice** (`tune`, `hw`, `player`) is a hidden setting, not a switch read where it is used: a `[[settings]]` block
   with `hidden = true` and `switch = "<name>"` in the area settings mod it belongs to, its reads the snapshot's field,
   and its row `SETTING(<name>, "<mod id>:<key>")`.

`tests/test_switch_table.py` fails on a name read without a row, a row nothing reads, and a removed name still read.

**Switches the shader translator reads** are part of the program cache's stamp (`translator_stamp` in
`gpu/vk/vk_shader.cpp`; `tests/test_program_stamp_knobs.py`), so changing one translates every program again. The stamp
also covers the translator's sources (`builder/crates/build-compile/src/generated/shader_stamp.rs`:
`gpu/vk/{eden,sirit,compat}/`, `vk_shader.cpp`, `vk_bank.cpp`, `vk_state.h`, C and C++ by their tokens). A code change there makes every player translate every program at their next start, so code
the translator doesn't read belongs elsewhere.

## The options file

`settings.toml` holds the Insert menu's settings, one table per mod, only what differs from the defaults
([the settings file](profiles.md#the-settings-file)). It lives in the profile the game plays, with its saves; the
builder chooses it (`build_core::settings_folder`) and tells the game in its channel's `hello` (`host/options_path.c`
takes it, [build](build.md#the-games-channel-to-its-builder)):

1. the profile's `settings/settings.toml` (`LONGSHOT_PROFILE`, [profiles](profiles.md));
2. without a profile (a developer's game folder), the game folder's `settings/settings.toml`: a folder of its own, as a
   profile's, so the file is written beside itself and moved over (a `settings.toml` beside the game from before is moved
   in once, by the builder).

An older Longshot's file (the profile's `settings.ini`, a game folder's `longshot_options.ini`, which the builder moves or
copies into the settings folder first) is read once into it. No
switch and no command line names another file: a scripted or test run plays a profile of its own, with the settings it
wants in its `settings/settings.toml` (`scripts/longshot_bridge.py` `start_session(options=...)`), or sets them for the
run (`LONGSHOT_SET`, the game's `--set` and `--settings <file.toml>`, which are never written).

The log's `options: the settings file is <path>` says which. Only `compile_shaders=`, the build's choice, stays in the game
folder's own file, where `longshot-builder --compile-shaders` writes it.

The game writes the whole file a moment after a change (longshot-game `settings_now.rs`; one table per mod,
`settings_file.rs`); nothing else writes it:

- Each setting under its key, its declaration's id (`frame_generation`, `invert_camera_x`; a choice by its name).
  Output resolution is `output_res = "<width>x<height>"`. `tests/test_menu_ini_keys.py` keeps the keys players' files
  hold.
- Also the graphics mod's hidden settings (`memory_budget`, Auto (this PC)'s `auto_for`, `auto_tuned`, `auto_steps`), the
  device choices by id and name (`gpu_device_id`, `audio_output_device_id`, `microphone_device`, `fullscreen_monitor_id`),
  and the controls (`pad_<button>`, `key_<button>`, under `[lines]`; `toggle_<button>`; the settings page's
  [Controls](../../user/graphics-and-controls.md#controls)).
- An older file's moves (its `options_version`, the controls' old defaults among them) are made once, as it is read:
  `options_store.rs` `migrate` and `migrate_controls`.

Keys whose numbers are not obvious from the row:

| Key | Values |
|---|---|
| `grass_distance` | The short decorative blades' reach: 0 Game's (default; radius 22 m, 30 m in Zora's Domain, blades thinned from 12 m to about 20 m), 1 2x, 2 3x, 3 4x. The radius (in both programs that read it: the patch picker and, where that doesn't run, the game's GPU culling) and both fades extend by that factor at once. The grass system mod's setting (`game/mods/grass`, through `gfx.programs.scaleConstant`); `LONGSHOT_SET=system/grass:grass_distance=<0 to 3>` sets it for one run. It does not change the large-scale simulated turf, whose **Simulated turf** page is the same mod's (each area's preset in `sim_turf_settings.ini`) |
| `hud_layout` | HUD layout. 0 Screen's edges (default), 1 Middle 16:9, 2 Custom. The widescreen system mod's setting (`game/mods/widescreen`) |
| `hud_health_x/y/scale`, `hud_buttons_x/y/scale`, `hud_minimap_x/y/scale` | Custom HUD placement, with horizontal and vertical offsets in percent of the picture and scale in percent of the usual size |
| `key_toggle_hud`, `pad_toggle_hud` | Session HUD shortcut, unbound by default. Uses the Controls page's normal binding format |
| `walk_mode` | 0 Hold, 1 Toggle |
| `keyboard` | The Controls page's Keyboard row (`host/nn_hid.c` `keyboard_counts`): 1 On (the default: the keyboard's controls and the menu's keys count beside a controller), 0 Auto (they count only while no controller is connected, so Steam Input's Desktop layout on a Steam Deck in Desktop Mode does not double them), 2 Off. With no controller connected the open menu keeps the keyboard whatever the row says, so Off can still be undone without a mouse. Mouse buttons stay independent |
| `dlss5_detail`, `dlss5_colour`, `dlss5_intensity`, `dlss5_local_structure`, `dlss5_local_tone`, `dlss5_skin` | The DLSS 5 rows that show 0 to 2, in hundredths (`154` is 1.54); `dlss5_skin=-100` follows the local structure. `dlss5_highlight` is in tenths (`20` is 2.0x), `dlss5_resolution` a percent of the picture, `dlss5_style` 0 Standard, 1 Natural, 2 Cinematic, `dlss5_strengths` 0 As in OptiScaler, 1 Model defaults, 2 Applied |
| `threaded_rendering` | The Debug tab's Threaded rendering row (`gpu/vk/threaded_rendering.h`): 0 Auto (default), 1 On (`RX_VK_ASYNC=1` and `RX_VK_RECORDER=thread`), 2 Off. Auto goes by the physical cores the process may run on (`usable_cores` in `gpu/vk/vk_progcache.cpp`): 4 or more cores, the render thread and the recorder thread, as On; fewer, the recorder thread alone. Where only buffer-pool mirrors are absent (integrated GPUs where `!f.discrete()`, or `RX_VK_MIRROR=0`), Auto keeps the render thread off and runs the recorder thread alone. Auto is also Off, whatever the cores, where the mode is not safe on the run (the capture off, `RX_VK_LOW_SPEC`, a frame dump, a benchmark replay). `threaded::kAutoEnabled` turned off makes Auto Off on every PC |

A new row on the Graphics, Audio, Gameplay, Controls or NFC tab needs its line in the settings table of
[docs/user/graphics-and-controls.md](../../user/graphics-and-controls.md#every-setting), in the menu's order
(`game/mods/menu/test/menu.test.ts`, run by `cargo test -p modtool`; the website builds its settings page from that table). Saved keys are names, independent of the option IDs in `gpu/vk/vk_api.h`, so
renumbering an option doesn't break a player's file.

## Switches developers use

The switches players are pointed to (`RX_VK_MESH_NOCULL` on the Steam Deck, `HOS_DAV1D_THREADS`,
`LONGSHOT_SET` for the Debug tools) are explained on the player pages that need them
([advanced setup](../../user/advanced.md#switches-longshot_envtxt), [common problems](../../user/common-issues.md)).
Scripted input, screenshots, frame dumps and crash switches are in [developing](../developing.md#run-the-game-for-a-test).
Upscaler switches are in [upscalers](upscalers.md#switches).

### Game-free checks

| Switch | What it does |
|---|---|
| `LONGSHOT_CHECK_CACHE=<folder>\|0` | Where `tests/run_all.py` keeps compiled checks, shared across worktrees. Unset: `%LOCALAPPDATA%\Longshot\check-cache` on Windows when available, else `$XDG_CACHE_HOME/longshot-checks` or `~/.cache/longshot-checks`. Set a folder to move it, or `0` to turn it off. |

### Switches for test runs

| Switch | What it does |
|---|---|
| `HOS_HEADLESS=1` | No window: the renderer draws offscreen |
| `HOS_WINDOW_SIZE=<w>x<h>` | Window size (1280x720) |
| `HOS_WINDOW_NOACTIVATE=1` | The window opens behind the others without taking focus (Windows) |
| `LONGSHOT_BUILD_NAME=<text>` | Shown under the version at the menu's top right (F1) and on the start-up screen, so a screenshot says which change it was. `dev.py queue run --desc` sets it for a game run (default: the job's name) |
| `HOS_AUDIO=0` | Open no sound device (the mixer still runs). `HOS_AUDIO_MUTE=1` opens it and feeds it silence, as every game-test run does: the device's volume is left alone (Windows keeps a program's waveOut volume for its next launches), and `HOS_AUDIO_DUMP` and the log's loudest sample still hold what the game sent |
| `HOS_CONTROL=<socket>` | Start the [control bridge](control-bridge.md) |
| `HOS_ENV_FILE=<path>` | A test's own switches file (its settings: its own profile's `settings/settings.ini`) |
| `LONGSHOT_SET=<mod id>:<key>=<value>[,...]` | Any mod's settings for this run, never written: `system/skip-title:skip_opening=1` skips the new-game opening, `system/cheats:debug_tools=1` turns Enable cheats on, `system/cheats:heart_protection=1` protects the hearts. `longshot-builder play --set` passes it ([system mods](../../modding/system-mods.md#a-setting-for-one-run-longshot_set)) |
| `LONGSHOT_BUILDER_CHANNEL=<fd>` (Windows: `<read>,<write>`) | Set by longshot-builder's play: the descriptor of the game's SOCK_SEQPACKET socket (Windows: the handle values of the two pipes) to the builder that started the game, which only that process has. The game opens it (host/builder_channel.c), makes its ends non-inheritable and takes the variable out of its environment ([the game's channel to its builder](build.md#the-games-channel-to-its-builder)). Environment only: `longshot_env.txt` cannot set it |
| `LONGSHOT_DEV_MODS=<folders>` | Set by `longshot-builder mod run`: mod folders linked in for this run beside the profile's mods, joined by the OS's path separator (`:` on Linux, `;` on Windows). The builder only passes it on; the Mod API's game side reads it ([the mod command](build.md#the-mod-command)). Environment only |
| `LONGSHOT_GAME_MODULE=<path>` | The game module (`game.so`, `game.dll`: the lifted game linked apart from the runtime) to load at the start; the builder's play sets it. Unset: the game linked into the executable, else `game.so` / `game.dll` beside it. Environment only |
| `LONGSHOT_PROFILE=<folder>` | Play that [profile](profiles.md) (longshot-builder's play sets it, and so does `longshot_bridge.start_session` for a developer's run): the run keeps its saves in its `saves/` and its settings in its `settings/settings.ini`, and, with Skip title screen on, starts on its `profile.json`'s `start_slot`. The one place of the three: no switch and no `--user` names another. A profile folder the game cannot write in is the builder's to say before the game starts ([an unusable profile folder](profiles.md#an-unusable-profile-folder)). Environment only (`longshot_env.txt` cannot name a folder). The game says it can (`longshot-builder info`'s `capabilities.game` lists `profile`) |
| `LONGSHOT_SAFE_START=1` | Set by `longshot-builder play --safe-start` for that play. The builder only passes it on; the Mod API's game side is to read it (no mod starts, and the Mods tab says why): this release's game does not read it yet. Environment only |
| `LONGSHOT_SHADER_CACHE=<folder>` | Keep the shader and pipeline caches (the prepared programs, the pipeline cache and its play files, the pipeline notes, the preparation's record, the driver's faults) in that folder instead of the game folder's `cache/`. longshot-builder sets it for the game it plays and for its shader preparation: `<the builder's cache>/shaders/<translator stamp>/<driver>/`, shared by every build of that translator on this driver ([where things are](build.md#where-things-are)). A whole path, made when missing. Environment only (`longshot_env.txt` cannot name a folder) |
| `HOS_START_SLOT` | Not a switch to set: the builder sets it in the game's environment at every start from the profile's `start_slot` (`build_core::game_env`), for the game's side (with Skip title screen on, the Skip title mod starts in it, past the title screen: the engine's title skip, `api::title_skip`), and takes away one the environment or a file brought. A run that starts on a slot plays a profile whose `profile.json` names it |
| `HOS_FIXED_TIME=<POSIX seconds>` | The game's clock starts there, so runs compare |
| `HOS_LANGUAGE=<code>` | The game's language for this run |
| `HOS_DISPLAY_MODES=<w>x<h>,...` | Pretend the screen has these modes, to check the size rows for a screen you lack |
| `HOS_NO_SDL=1` | No SDL controller thread: no SDL pads |
| `HOS_TRACE=1` | Log every Horizon call (as `--trace`) |
| `HOS_FS_TRACE=1` | File opens and writable changes in call order: create, write offset/size/result, resize, delete, rename and close; save Commit counts, open writers, result and milliseconds |
| `HOS_TEST_ALLOC_REFUSE=<label text>` | Refuse host allocations whose label contains the text, to see what a player sees at the commit limit |
| `RX_VK_UI_GAME_FONT=0` | The menu, counter and start-up screen in the included Libertinus, even where the game's files have its own fonts |
| `RX_VK_UI_PROMPTS=pad\|keys` | The menu's button prompts for a controller or the keyboard, whatever was used last (screenshots) |

### Switches that set a setting

A choice the renderer or the host makes (a `tune`, `hw` or `player` switch before) is a hidden setting of an area
settings mod (`system/renderer-settings`, `system/memory-settings`, `system/thread-settings`,
`system/upscaling-settings`, `system/host-settings`, or the player's own mod's), and its old switch still sets it for a
run: the game reads the switch from the game's environment (the builder resolves `longshot_env.txt` into it; the game reads no file of its own) as it opens its settings (`longshot-game`
`run_set.rs` `switches`) and sets the setting as `LONGSHOT_SET=<mod id>:<key>=<value>` would, `LONGSHOT_SET` and `--set`
over it. The renderer and the host read the setting, never the switch. The value goes over by the setting's type
(`api::settings::decl::switch_value`): a toggle takes `0`, `off`, `false`, `no` as off and any other value as on; a choice of
Auto, Off and On the same as Off and On; another choice its `switchValues` (the switch's value per option) or its
index; a slider the number, plus its `switchAdd` (1 where the setting's `0` is Auto and the switch's `0` a value). The
log says each (`RX_VK_MIRROR=0: system/memory-settings's buffer_mirrors is 1 for this run`), a value the setting does
not take too, and the renderer's `vk: switches set` line names the setting a switch set. The rows are the `SETTING` rows
of `gpu/vk/switches.def`; `longshot --list-settings` lists the settings.

Each, and the setting it sets:

| Switch | Setting |
|---|---|
| `HOS_AUDIO_CHANNELS` | `system/audio:audio_output` |
| `HOS_CORES` | `system/thread-settings:host_cores` |
| `HOS_FULLSCREEN` | `system/graphics:fullscreen` |
| `HOS_GUEST_MEMFD` | `system/memory-settings:guest_memfd` |
| `HOS_HANDHELD` | `system/graphics:handheld_profile` |
| `HOS_MEMORY_MB` | `system/memory-settings:memory_mb` |
| `HOS_MOUSE_DECAY` | `system/host-settings:mouse_decay_pct` |
| `HOS_MOUSE_INVERT_X` | `system/controls:invert_mouse_horizontal` |
| `HOS_MOUSE_INVERT_Y` | `system/controls:invert_mouse_vertical` |
| `HOS_MOUSE_MIN_DECAY` | `system/host-settings:mouse_min_decay_pct` |
| `HOS_MOUSE_NATIVE` | `system/controls:mouse_camera` |
| `HOS_NVN_REC_SHIFT` | `system/host-settings:nvn_rec_shift` |
| `HOS_OCB_PRELOAD` | `system/host-settings:ocb_preload` |
| `HOS_PAD_SPEAKER_BUFFER_MS` | `system/host-settings:pad_speaker_buffer_ms` |
| `HOS_PAD_SPEAKER_GAIN` | `system/host-settings:pad_speaker_gain` |
| `HOS_PAD_SPEAKER_HEADPHONE_MODE` | `system/audio:pad_speaker_headphones` |
| `HOS_PAD_SPEAKER_PATH` | `system/host-settings:pad_speaker_path` |
| `HOS_PAD_SPEAKER_VOLUME` | `system/audio:pad_speaker_volume` |
| `HOS_SHADOW_BUCKET` | `system/host-settings:shadow_bucket` |
| `HOS_WS_FLOOR_MB` | `system/memory-settings:ws_floor_mb` |
| `RX_VK_A2C_IN_PIPELINE` | `system/renderer-settings:a2c_in_pipeline` |
| `RX_VK_ACQUIRE_AHEAD` | `system/renderer-settings:acquire_ahead` |
| `RX_VK_ANISO` | `system/graphics:anisotropic_filtering` |
| `RX_VK_ASTC_BC_ALL` | `system/graphics:astc_bc_all` |
| `RX_VK_ASTC_BC_MB` | `system/memory-settings:astc_bc_min_mb` |
| `RX_VK_ASTC_CHUNK_MPX` | `system/memory-settings:astc_chunk_mpx` |
| `RX_VK_AVAIL_RESERVE_MB` | `system/memory-settings:avail_reserve_mb` |
| `RX_VK_BARE_READ_MB` | `system/renderer-settings:bare_read_mb` |
| `RX_VK_BATCH` | `system/renderer-settings:batch_submits` |
| `RX_VK_BATCH_MAX` | `system/renderer-settings:batch_max` |
| `RX_VK_BATCH_POLL_US` | `system/renderer-settings:batch_poll_us` |
| `RX_VK_BC_COPY_PER_LAYER` | `system/renderer-settings:bc_copy_per_layer` |
| `RX_VK_BC_IDLE_S` | `system/memory-settings:bc_idle_seconds` |
| `RX_VK_BC_LAYERS` | `system/memory-settings:bc_layers` |
| `RX_VK_BC_SMALL_LAYERS` | `system/memory-settings:bc_small_layers` |
| `RX_VK_CAPTURE_EAGER` | `system/memory-settings:capture_eager_captures` |
| `RX_VK_CAPTURE_POOL_MB` | `system/memory-settings:capture_pool_mb` |
| `RX_VK_CAPTURE_THREADS` | `system/thread-settings:capture_threads` |
| `RX_VK_CAP_MIN_MB` | `system/graphics:capture_min_mb` |
| `RX_VK_CAP_SPARE_MB` | `system/memory-settings:capture_spare_mb` |
| `RX_VK_CLEAR_CPU_MAX` | `system/renderer-settings:clear_cpu_max_bytes` |
| `RX_VK_COMMIT_RESERVE_MB` | `system/memory-settings:commit_reserve_mb` |
| `RX_VK_COMPACT_MB` | `system/memory-settings:compact_min_free_mb` |
| `RX_VK_COMPACT_PCT` | `system/graphics:compact_pct` |
| `RX_VK_COMPUTE_AT_ONCE` | `system/thread-settings:compute_compiles_at_once` |
| `RX_VK_COMPUTE_PHI_LIMIT` | `system/renderer-settings:compute_phi_limit` |
| `RX_VK_COMPUTE_PIN` | `system/renderer-settings:compute_pin` |
| `RX_VK_COMPUTE_SERIAL` | `system/renderer-settings:compute_builds_serial` |
| `RX_VK_COMPUTE_WARM_APART` | `system/renderer-settings:compute_warm_apart` |
| `RX_VK_DEAD_EVERY` | `system/graphics:dead_target_sweep_presents` |
| `RX_VK_DEAD_MIN_UNUSED` | `system/graphics:dead_target_unused_presents` |
| `RX_VK_DESC_POOL_DIV` | `system/memory-settings:descriptor_pool_div` |
| `RX_VK_DLSSG_HOLD` | `system/upscaling-settings:dlssg_hold_us` |
| `RX_VK_DLSSG_HOLD_GRID` | `system/upscaling-settings:dlssg_hold_grid_us` |
| `RX_VK_DLSSG_TOGGLE` | `system/upscaling-settings:dlssg_toggle_us` |
| `RX_VK_DLSS_ACTOR_REACH` | `system/upscaling-settings:dlss_actor_reach` |
| `RX_VK_DLSS_ACTOR_TOL` | `system/upscaling-settings:dlss_actor_tolerance` |
| `RX_VK_DLSS_LOD_OFFSET` | `system/upscaling-settings:dlss_lod_offset_centi` |
| `RX_VK_DMABUF_PIECE_MB` | `system/memory-settings:dmabuf_piece_mb` |
| `RX_VK_DROP_MODULES` | `system/memory-settings:drop_shader_modules` |
| `RX_VK_EQ_BIAS` | `system/renderer-settings:equal_depth_bias` |
| `RX_VK_EVICT_MIN_UNUSED` | `system/memory-settings:evict_min_unused` |
| `RX_VK_FALLBACK_CALL_LIMIT` | `system/renderer-settings:fallback_call_limit` |
| `RX_VK_FALLBACK_PHI_LIMIT` | `system/renderer-settings:fallback_phi_limit` |
| `RX_VK_FETCH_BOUNDS` | `system/renderer-settings:fetch_bounds` |
| `RX_VK_FRAG_SHUFFLE_FALLBACK` | `system/renderer-settings:frag_shuffle_fallback` |
| `RX_VK_FRAMEGEN_RADIUS` | `system/upscaling-settings:framegen_radius` |
| `RX_VK_FRAME_GATE_MS` | `system/renderer-settings:frame_gate_ms` |
| `RX_VK_FSR4_TUNE` | `system/upscaling-settings:fsr4_tune` |
| `RX_VK_FX_BUDGET_US` | `system/renderer-settings:fx_budget_us` |
| `RX_VK_GATHER_OFFSET` | `system/renderer-settings:gather_offset` |
| `RX_VK_GM_LOOP` | `system/renderer-settings:global_table_loop` |
| `RX_VK_GPU_CLOCK` | `system/renderer-settings:gpu_clock` |
| `RX_VK_GPU_HANG_SEC` | `system/renderer-settings:gpu_hang_seconds` |
| `RX_VK_HOLD_GPU_MS` | `system/renderer-settings:hold_gpu_ms` |
| `RX_VK_HOLD_MS` | `system/renderer-settings:queue_hold_ms` |
| `RX_VK_IMAGE_BLOCK_MB` | `system/memory-settings:image_block_mb` |
| `RX_VK_IMAGE_PREALLOC` | `system/memory-settings:image_prealloc_blocks` |
| `RX_VK_IMPORT_CAP_MB` | `system/memory-settings:import_cap_mb` |
| `RX_VK_IMPORT_CHUNK_MB` | `system/memory-settings:import_chunk_mb` |
| `RX_VK_IMPORT_HIGH` | `system/memory-settings:import_high_pct` |
| `RX_VK_IMPORT_LOW` | `system/memory-settings:import_low_pct` |
| `RX_VK_IMPORT_SPAN_MB` | `system/memory-settings:import_span_mb` |
| `RX_VK_KEEP_FINALIZED_MB` | `system/memory-settings:keep_finalized_mb` |
| `RX_VK_KEEP_MODULES` | `system/memory-settings:keep_shader_modules` |
| `RX_VK_KEEP_RETIRED` | `system/memory-settings:keep_retired_imports` |
| `RX_VK_LATE_DEFER` | `system/memory-settings:late_defer` |
| `RX_VK_LOAD` | `system/renderer-settings:program_load` |
| `RX_VK_LOAD_WORKERS` | `system/thread-settings:load_workers` |
| `RX_VK_LOAD_WORKERS_LOADING` | `system/thread-settings:load_workers_loading` |
| `RX_VK_LOW_VRAM_MIPS` | `system/memory-settings:low_vram_mips` |
| `RX_VK_MALLOC_TRIM_MB` | `system/memory-settings:malloc_trim_mb` |
| `RX_VK_MESH_COUNT_WORD` | `system/renderer-settings:mesh_count_word` |
| `RX_VK_MESH_FIRST_WORD` | `system/renderer-settings:mesh_first_word` |
| `RX_VK_MESH_GLOBAL_ATTRS` | `system/renderer-settings:mesh_global_attrs` |
| `RX_VK_MESH_IND_COUNT_WORD` | `system/renderer-settings:mesh_ind_count_word` |
| `RX_VK_MESH_LANES` | `system/renderer-settings:mesh_fallback_lanes` |
| `RX_VK_MESH_OPT` | `system/renderer-settings:mesh_optimizer` |
| `RX_VK_MESH_PAGES` | `system/renderer-settings:mesh_fallback_pages` |
| `RX_VK_MESH_SHADERS` | `system/renderer-settings:mesh_program_path` |
| `RX_VK_MESH_STRICT_FMUL` | `system/renderer-settings:mesh_strict_fmul` |
| `RX_VK_MIRROR` | `system/memory-settings:buffer_mirrors` |
| `RX_VK_MIRROR_HEAT` | `system/graphics:mirror_heat` |
| `RX_VK_MIRROR_HEAT_CAP_KB` | `system/memory-settings:mirror_heat_cap_kb` |
| `RX_VK_MIRROR_HOT_MB` | `system/memory-settings:mirror_hot_mb` |
| `RX_VK_MIRROR_MB` | `system/memory-settings:mirror_budget_mb` |
| `RX_VK_MIRROR_SMALL_PCT` | `system/memory-settings:mirror_small_pct` |
| `RX_VK_MMA_STAGE_B` | `system/renderer-settings:mma_stage_b` |
| `RX_VK_MMA_UNROLL` | `system/renderer-settings:mma_unroll` |
| `RX_VK_NAN_BITS` | `system/renderer-settings:nan_bits` |
| `RX_VK_NATIVE_FADD` | `system/renderer-settings:native_float_add` |
| `RX_VK_NO_INVARIANT` | `system/renderer-settings:position_invariant` |
| `RX_VK_OCC_COPY` | `system/renderer-settings:occlusion_copy` |
| `RX_VK_PART_FIRST` | `system/renderer-settings:part_first_draws` |
| `RX_VK_PART_MAX` | `system/renderer-settings:part_max_draws` |
| `RX_VK_PART_MIN` | `system/renderer-settings:part_min_draws` |
| `RX_VK_PCACHE_FETCH_LOCK` | `system/renderer-settings:pcache_fetch_lock` |
| `RX_VK_PERF_INTERVAL` | `system/renderer-settings:perf_summary_seconds` |
| `RX_VK_PLAY_SAVE_START_MB` | `system/renderer-settings:play_save_start_mb` |
| `RX_VK_POOL_IDLE` | `system/memory-settings:target_pool_idle_presents` |
| `RX_VK_REACTIVE_MAX` | `system/upscaling-settings:reactive_max_pct` |
| `RX_VK_REACTIVE_SCALE` | `system/upscaling-settings:reactive_scale_pct` |
| `RX_VK_READBACK_EARLY_GAP` | `system/renderer-settings:readback_early_gap` |
| `RX_VK_RETIRE_MIN_SECS` | `system/memory-settings:retire_min_seconds` |
| `RX_VK_RETIRE_SECS` | `system/memory-settings:retire_seconds` |
| `RX_VK_ROBUST` | `system/developer:robust_buffers` |
| `RX_VK_SPARSE_KEEP` | `system/memory-settings:sparse_keep` |
| `RX_VK_SPARSE_SPARE_MB` | `system/memory-settings:sparse_spare_mb` |
| `RX_VK_SPLIT_BEFORE_DRAW` | `system/renderer-settings:split_before_draw` |
| `RX_VK_SPLIT_UBFLUSH` | `system/renderer-settings:split_ub_flush` |
| `RX_VK_STAGING_IDLE_S` | `system/memory-settings:staging_idle_seconds` |
| `RX_VK_STAGING_KEEP_MB` | `system/memory-settings:staging_keep_mb` |
| `RX_VK_TARGET_POOL_HOLD` | `system/memory-settings:target_pool_hold` |
| `RX_VK_TARGET_POOL_MB` | `system/memory-settings:target_pool_mb` |
| `RX_VK_TARGET_REUSE_MEMORY` | `system/memory-settings:target_reuse_memory` |
| `RX_VK_TASK_CAP` | `system/renderer-settings:task_mesh_cap` |
| `RX_VK_TASK_MESH_FALLBACK` | `system/renderer-settings:task_mesh_fallback` |
| `RX_VK_TEX_AHEAD_MS` | `system/memory-settings:texture_ahead_us` |
| `RX_VK_TEX_CAPTURE_MAX_MB` | `system/memory-settings:texture_capture_max_mb` |
| `RX_VK_TS_SCALE` | `system/renderer-settings:timestamp_scale_milli` |
| `RX_VK_UB_SNAPSHOT` | `system/renderer-settings:ub_snapshot` |
| `RX_VK_UPLOAD_BUDGET_MS` | `system/memory-settings:upload_budget_us` |
| `RX_VK_VRAM_MB` | `system/memory-settings:texture_budget_mb` |
| `RX_VK_WAIT_HOLD_US` | `system/renderer-settings:wait_hold_us` |
| `RX_VK_WB_MAX_KB` | `system/memory-settings:writeback_max_kb` |
| `RX_VK_WB_PROBATION` | `system/memory-settings:writeback_probation` |
| `RX_VK_WB_SHADOW_MB` | `system/memory-settings:writeback_shadow_mb` |
| `RX_VK_WORKERS` | `system/thread-settings:background_workers` |

### Settings for one run

These override a menu row for the run only (kind `player`). Any other row's setting is set for a run by
`LONGSHOT_SET=<mod id>:<key>=<value>` (`longshot --list-settings` names them): the switches that only stood in for a
setting are gone, each with a `GONE` row in `gpu/vk/switches.def` ([the gone switches](#the-gone-switches) lists what
took each one's place).

| Switch | Menu row |
|---|---|
| `HOS_FULLSCREEN=0/1` | Fullscreen |
| `HOS_FULLSCREEN_FRAMED=0` | Windows: the plain borderless fullscreen window. On by default, the fullscreen window keeps its caption's style bits with no frame area: the same picture and the same flips; for AMD's Windows driver, which rested the GPU's clock under the plain fullscreen window ([`host/fullscreen_style.h`](../../../host/fullscreen_style.h)) |
| `HOS_ASPECT=<ratio>`, `HOS_HANDHELD=1` | Aspect ratio, handheld profile |
| `HOS_FPS_MAX=<30, 45 or 61..1000>` | Game frame rate cap |
| `RX_VK_DEVICE=<n>` | GPU device (the index of `vk: device <n>` in the log) |
| `RX_VK_DLSS=0/1/2`, `RX_VK_FSR4=0/1/2`, `RX_VK_XESS=0/1/2`, `RX_VK_FSR=0/1` | Upscaler: `0` never, `1` the upscaler, `2` its native AA |
| `RX_VK_FSR4_STANDIN=0` | No FSR 4 on a GPU AMD's library lists no FSR 4 model for (by default the INT8 Lite provider stands in there) |
| `RX_VK_FRAMEGEN=0`, `RX_VK_DLSS_FG=0/1`, `RX_VK_FSR_FG=0/1`, `RX_VK_DLSSG=0` | Frame generation (`RX_VK_FRAMEGEN=0` keeps it off whatever the menu says; `RX_VK_DLSSG=0` keeps DLSS FG on NGX in a build with NVIDIA Streamline: [upscalers](upscalers.md#dlss-fg-through-streamline)) |
| `RX_VK_ASYNC=0/1`, `RX_VK_RECORDER=sync\|defer\|thread` | Threaded rendering: the render thread, the recorder (the parallel replay is gone: [threads.md](threads.md)) |
| `RX_VK_COMPILE_SHADERS=most\|all` | Compile shaders |


### The gone switches

The switches #2434 took away, and what took each one's place: a setting (set for a run with `LONGSHOT_SET`), a system
mod, or nothing, the behaviour now fixed. A run that still sets one gets the `GONE` row's words in the log
(`gpu/vk/switches.def`); the three renamed `HOS_OOT_*`, `HOS_PRESENT_POLL`, `RX_VK_GRASS_DISTANCE` and the
controller speaker's kinds of sound have none.

The device policy's switches (the hw rules of `gpu/vk/device_policy.h`) are hidden settings of the area settings mods
since 2026-11-30 (their old switches still set them: [switches that set a setting](#switches-that-set-a-setting)), read once as the run starts (`device_policy_settings`): a yes/no rule is a choice, `Auto` (this PC's
default), `Off` or `On` (or its index, `0` to `2`), a number is `0` (Auto) or its value. The log's `vk: policy:` lines
mark with `*` a value one of them set and name it on the last line. `longshot --list-settings` lists them; an A/B sets one
for a run, `LONGSHOT_SET=system/renderer-settings:batch_submits=On`. `RX_VK_ASTC_CPU` (a kill switch), `RX_VK_QUEUE_PRIORITY`
(levels the Game queue priority row has not) stay switches; `RX_VK_EQ_BIAS` is `equal_depth_bias`, whole numbers. A few of the renderer's tuning numbers went the same way
(`batch_max`, `evict_min_unused`, `mirror_hot_mb`, `descriptor_pool_div`, `framegen_radius`): `0` is Auto, the built-in
value.

| Switch | Now |
|---|---|
| `HOS_DISCORD` | `HOS_SYSTEM_MODS_OFF=discord` leaves the Discord system mod out |
| `HOS_DISCORD_APP_ID` | `LONGSHOT_SET=system/discord:appId=<id>` |
| `HOS_DYNRES` | `LONGSHOT_SET=system/graphics:resolution=0` (Auto, dynamic) or a fixed Render resolution |
| `HOS_FPS_CLOTH` | nothing: below 60 fps the cloth always steps by the frame's own time |
| `HOS_FPS_MOVIE` | nothing: movie players' updates are always timed by the frames' own time |
| `HOS_FPS_TAKEOFF` | nothing: a backflip's takeoff always lifts Link as far as a 60 fps step would |
| `HOS_FRAME_CARRY` | nothing: a step that is not a whole frame always keeps its fractions |
| `HOS_HUD_FULL_RATIO`, `HOS_HUD_MAX_RATIO` | nothing: the widescreen system mod draws the 16:9 HUD smaller below 3:2 and stops its side moves past 12:5 |
| `HOS_MODS` | the profile's `mods/` (`LONGSHOT_PROFILE`), and a development run's `LONGSHOT_DEV_MODS` |
| `HOS_OCB_HOLD_MS` | nothing: the preload hold is 2 s |
| `HOS_OOT_BARRIER_WAIT`, `HOS_OOT_FIRST_NIGHT_FIX`, `HOS_OOT_TRACE_SAVES` | renamed `HOS_GAME_BARRIER_WAIT`, `HOS_GAME_FIRST_NIGHT_FIX`, `HOS_GAME_TRACE_SAVES` |
| `HOS_OOT_CHEATS` | `LONGSHOT_SET=system/cheats:debug_tools=1` |
| `HOS_OOT_PROTECT_HEARTS` | `LONGSHOT_SET=system/cheats:heart_protection=1` (with Enable cheats on) |
| `HOS_OOT_TELEPORT_EVENT`, `HOS_OOT_TELEPORT_STARTER` | nothing: the Debug tab's teleport runs `Dm_SY_BancChangeGo`, with its starter |
| `HOS_PAD_SPEAKER_AGONY`, `_BOTTLE`, `_FAIRY`, `_FISHING`, `_ITEM`, `_LOW_HEALTH`, `_NAVI_SOUND`, `_NAVI_VOICE`, `_OCARINA`, `_PICKUP`, `_TARGET`, `_UI` | the controller-speaker system mod's settings, `LONGSHOT_SET=system/controller-speaker:pad_speaker_<kind>=<0 to 2>` |
| `HOS_PAD_SPEAKER_OCARINA_RUMBLE` | the ocarina route's `rumble` (the controller-speaker mod's, 50) |
| `HOS_PRESENT_POLL` | nothing: the experiment is gone (the present poll sleeps its step, `present.pollSleep`) |
| `HOS_REALTIME_STEP` | `LONGSHOT_SET=system/gameplay:game_speed=<0 Per frame, 1 Real time>` |
| `HOS_REALTIME_WINDOW` | nothing: the real-time step averages 5 frames |
| `HOS_SHADOW_STABLE` | the Shadows system mod's Steady sun shadows, `LONGSHOT_SET=system/shadows:shadow_steady_fit=<choice>` |
| `HOS_SKIP_OPENING` | `LONGSHOT_SET=system/skip-title:skip_opening=1` |
| `HOS_TEXT_SIZE`, `HOS_TEXT_SPEED` | the Text speed and size system mod's Text size and Text speed settings |
| `HOS_VOICE_OPTION_FOLLOW` | the Voice language system mod (turning it off is what `=0` did) |
| `HOS_WIDE_UI` | the widescreen system mod's HUD layout setting |
| `HOS_WIDE_UI_LOG` | nothing: the widescreen system mod logs no plan changes |
| `RX_VK_ASTC_RGBA8` | `LONGSHOT_SET=system/developer:astc_as_rgba8=<true or false>` |
| `RX_VK_CASCADE_BIAS` | `LONGSHOT_SET=system/shadows:sun_shadow_bias=<units>,<slope>` |
| `RX_VK_COMPUTE_QUICK_FIRST` | `LONGSHOT_SET=system/developer:intel_quick_compute_builds=<0 or 1>` |
| `RX_VK_DLSS_NR` | `LONGSHOT_SET=system/graphics:dlss5=<true or false>` |
| `RX_VK_DLSS_NR_MODEL` | `LONGSHOT_SET=system/graphics:dlss5_model=<auto, nvidia or fp16>` |
| `RX_VK_DLSS_PRE_BLOOM` | `LONGSHOT_SET=system/graphics:dlss_pre_bloom=<true or false>` |
| `RX_VK_FIFO` | `LONGSHOT_SET=system/graphics:vsync=1 (On)` |
| `RX_VK_FRAMEGEN_MULT` | `LONGSHOT_SET=system/graphics:frame_generation=2,system/graphics:frame_generation_multiplier=<2 to 8>` |
| `RX_VK_FSR4_MODEL` | `LONGSHOT_SET=system/graphics:fsr4_model=<auto-amd-s or lite-int8>` |
| `RX_VK_GRASS_DISTANCE` | `LONGSHOT_SET=system/grass:grass_distance=<0 to 3>` |
| `RX_VK_IMMEDIATE` | `LONGSHOT_SET=system/graphics:vsync=2 (Off)` |
| `RX_VK_LOG_CASCADE_BIAS` | nothing: the sun's shadow bias is the Shadows system mod's |
| `RX_VK_MASK_BLEND` | `LONGSHOT_SET=system/shadows:tree_shadow_smoothing=<percent>` |
| `RX_VK_MASK_RADIUS` | `LONGSHOT_SET=system/shadows:tree_shadow_radius=<r>` |
| `RX_VK_NO_INTEL_SERIAL` | `LONGSHOT_SET=system/developer:intel_shader_compiles=side-by-side` (was `=1`) or `one-at-a-time` (was `=0`) |
| `RX_VK_PACE` | `LONGSHOT_SET=system/developer:frame_pacing=<0 or 1>` |
| `RX_VK_PRESENT_QUEUE` | `LONGSHOT_SET=system/developer:present_queue=<true or false>` |
| `RX_VK_PSYCHOV35_DLSS` | nothing: the tone mapper is the hdr system mod's, and the upscalers take the RGBA16F scene whenever the scene buffer is one |
| `RX_VK_SHADOW_BIAS` | `LONGSHOT_SET=system/shadows:character_shadow_bias=<units>,<slope>` |
| `RX_VK_UPSCALE` | `LONGSHOT_SET=system/graphics:upscaling=<0 to 2>` |

### The controller speaker

`host/pad_speaker.c`, `host/audio_source.c` (the Controller speaker page; its rows' own switches are under the next
heading).

| Switch | What it does |
|---|---|
| `HOS_PAD_SPEAKER=0` or `1` | `0` never opens a DualSense's audio endpoint (the pad keeps its sound); `1` opens it even with every route Off. `HOS_PAD_SPEAKER_TEST=1`: a tone on the pad when it opens |
| `HOS_AUDIO_SOURCE=0`, `HOS_AUDIO_SOURCE_TRACE=1` | No sound routed (nothing read from the game's sound archives: every sound stays on the TV), or each routed sound logged as it plays, `audio: voice N plays <checksum>: route <n>` |
| `HOS_PAD_SPEAKER_GAIN=<0-7>`, `HOS_PAD_SPEAKER_PATH=<0-3>`, `HOS_PAD_SPEAKER_BUFFER_MS=<5-100>` | The pad's preamp gain (4), its output path for the speaker (3, the speaker alone; 2 speaker and jack; 0 the jack), the buffer before the sync (20 ms). While RenHDrum plays the pad on its cable, the game's sounds are added to its stream's first two channels (HD Haptics' taps on the second kept) and the speaker is opened and given back by RenHDrum's speaker block alone (`rh_usb_speaker`, with HD Haptics off too), at this gain while they play there; the path is then RenHDrum's (3) |
| `HOS_PAD_SPEAKER_HPF=0`, `HOS_PAD_SPEAKER_LIMITER=0`, `HOS_PAD_SPEAKER_LOW_LATENCY=0` | Each of the speaker's sound fixes turned back for a run: the bass kept, the earlier sample-by-sample curve, the earlier 40 ms buffer |
| `HOS_PAD_SPEAKER_TV_DELAY=0` | A Controller sync below 0 never holds the TV back (`host/nn_audio.c`). The vibration's strength while an ocarina sound plays on the speaker is its route's `rumble` (the controller-speaker mod's, 50) |
| `HOS_PAD_SPEAKER_HEADPHONES=0` or `1` | Headphones out of or in the pad's jack for a run, over what its input report says (`hos_sdl_pad_headphones`): for a pad or bridge that does not say |

On a cabled DualSense whose vibration plays its voice coils (`host/rumble_renhdrum.c`), the speaker's two channels ride on
the vibration's stream (`hos_pad_speaker_fill`); otherwise the speaker opens its own, the voice coils' channels silent.

### GPU debugging

| Switch | What it does |
|---|---|
| `RX_VK_VALIDATION=1` | The Khronos validation layer |
| `RX_VK_CHECKPOINTS=1` | A marker before each draw and dispatch (NVIDIA's diagnostic checkpoints; AMD buffer markers where NV's are missing): after a lost device they name the draw. Off by default, since each costs recording time; `ext` enables the NVIDIA extension without the markers |
| `RX_VK_FAULT_INFO=1` | At a device loss, also query the driver's fault info |
| `RX_VK_GPU_HANG_SEC=<s>` | GPU work that finishes nothing for this long (30) is a hang that ends the game; `0` only logs |
| `RX_VK_HANG_DUMP=<file>` | Every thread's stack to the file once no frame was shown for `RX_VK_HANG_SEC` seconds |
| `RX_VK_NOOPT=1` | Build pipelines without the driver's optimizer |
| `RX_VK_SKIP_PROG=<prefix>,...` | Leave out draws of these programs (`-`: none) |
| `RX_VK_SKIP_CODE=<prefix>,...` | Leave out draws of programs with a stage whose native code key (the log's "its code:") starts with a prefix. For a task + mesh program, its models go with it: to get past a hang in a culling task shader, `RX_VK_MESH_NOCULL` ([below](#mesh-shaders)) keeps them |
| `RX_VK_NAN_GUARD=0` | No NaN guard on float colour outputs |

### Shaders and pipelines

| Switch | What it does |
|---|---|
| `RX_VK_PRECOMPILE=0/1` | The shader preparation before the title (on in release builds, off in development builds) |
| `RX_VK_NO_PROGRAM_CACHE=1` | Neither read nor write `longshot_programs.bin` and the pipeline notes |
| `RX_VK_PCACHE_LOAD=0/1` | Never read or save the pipeline cache file (nor AMD FSR 4's own, `cache/longshot_fsr4_pipelines.bin`), or always read it |
| `RX_VK_LOAD=create\|start` | Load programs when the game makes them, or every listed one before the title |
| `RX_VK_PIPE_SKIP=0/1/2` | `1` (default): a draw waits for its translation; a pending pipeline is skipped only for draws that write no memory. `0` always waits for the pipeline too; `2` brings back the old skip of untranslated draws on persistent targets |
| `RX_VK_QUICK_MS=<ms>\|required` | Temporary unoptimized pipelines while the full one builds: `<ms>` a frame per recording thread, or `required` (default) only for draws that must wait (`0`: none) |
| `RX_VK_TRANSLATE_WAIT_MS=<ms>` | Bound the wait for translating shaders, then leave their draws out (off by default) |
| `RX_VK_DRIVER_FAULTS=0/2` | Ask the driver again for programs it faulted on (`0`), or build one at a time on every driver (`2`) |
| `RX_VK_PROGRAM_CACHE_ZSTD=1` | Keep translated programs zstd-compressed in `longshot_programs.zst.bin`, a file of its own: `longshot_programs.bin` is left alone, and the first run translates every program again. Its records are only read whole, so programs load before the title (`RX_VK_LOAD=start`'s way, `load_default.h`) |
| `LONGSHOT_SHADER_STORE=<folder>\|0` | Where the shader store keeps the programs' SPIR-V once for every game folder (`spirv.zpack`, `spirv.zidx`, `spirv.lock`, each stage zstd-compressed; [architecture](architecture.md)). Unset: `%LOCALAPPDATA%\Longshot\shaders`, on Linux `$XDG_CACHE_HOME/longshot/shaders` (else `~/.cache/longshot/shaders`). `0`: none, each record keeps its SPIR-V as before. A cache written for another store starts over at the next start; one whose store did not open this run (a file held by another program) is kept for the next. With the variable unset, a direct start tries the store named in `longshot_shader_store_ref.txt` when the record matches the primary program cache. If the recorded custom store is unavailable within 750 ms, the game preserves the primary cache and uses a separate writable fallback with the standard store, or with inline SPIR-V if it cannot open the standard store. A missing standard store is recreated. Kept for the game `longshot-builder` and the launcher start (`build_driver::shaders::game_env`: the preparation at the build, the launcher's Play), so it is set where the build runs too. Not with `RX_VK_PROGRAM_CACHE_ZSTD` |
| `LONGSHOT_PREVIOUS_SHADER_STORE=<former path>` | Builder migration hint for a custom SPIR-V store moved before upgrading. Use the exact original path spelling alongside the current `LONGSHOT_SHADER_STORE`. The builder verifies the old cache's GPU/driver hash and the current store's pack and index. The old path is used only to reconstruct the key. After a successful preparation the hint can be removed. |

#### Intel's compiler on Windows

Intel's Windows compiler is entered by one thread at a time (`IntelDriverGate`, `vk_internal.h`): it faulted with two
in it. A draw that only asks whether its pipeline is ready never waits behind a worker's compile there: the answer is
"not yet", even for a pipeline already in a cache, and the draw is left out until a worker has made it. The log counts
these (`vk: asked cold: Intel's gate busy`, the first 8, then at each power of two).

The Debug tab's Intel shader compiles row lifts the gate after a restart: Auto (default) is side by side on the Arc
B-series (PCI device `0xE2xx`) with driver 101.9154 or newer, one at a time on every other Intel GPU
(`intel_compiles.h`). `LONGSHOT_SET=system/developer:intel_shader_compiles=side-by-side` is side by side for a run,
`=one-at-a-time` one at a time.

The shader preparation (the launcher's Prepare shaders, and the start-up screen) goes further on Auto: from driver
101.9175 its graphics pipelines and shader modules go side by side on every Intel GPU (`IntelPrepareLane`,
`intel_prepare_side_by_side_chosen`), while its compute pipelines and everything play builds keep the row's choice. One
at a time, the preparation took hours on an Arc A730M and a Core Ultra's Arc iGPU (#1706, #2011). The fault the gate was
put in for was the pipeline cache's data fetched beside builds (#252), which `pcache_fetch_lock` keeps apart by itself.
Side by side there, the threads that build pipelines are held to the free memory, 768 MB each past 4 GB
(`intel_prepare_workers`): 16 on a 16 GB A730M ran into the commit limit (#1717). The log says it once a step
(`vk: preparation (...): Intel's compiler takes the graphics pipelines side by side on N threads of M`). One at a time
on the row keeps the preparation one at a time too.

### Mesh shaders

| Switch | What it does |
|---|---|
| `RX_VK_MESH_SHADERS=native\|compute` | The GPU's own mesh shaders, or the compute fallback, for every draw (Automatic otherwise) |
| `RX_VK_FORCE_MESH_FALLBACK=1` | The compute fallback on a GPU that has mesh shaders |
| `RX_VK_TASK_MESH_FALLBACK=0/1` | Task + mesh draws through the fallback (on by default for AMD Navi 21-23 on Windows) |
| `RX_VK_MESH_NOCULL=<prefix>,...` | Turn off culling in these task shaders, so every meshlet is drawn |

Changing any `RX_VK_MESH*` switch translates every program again.

Whether the driver offers mesh shaders is a separate question from whether this run uses them (`RX_VK_MESH_SHADERS`
above): the device line (`vk: <GPU>, Vulkan ...; mesh shaders ...`) says `used`, `offered by the driver but not used`
(a Steam Deck by default, with the reason) or `not offered by the driver`.

### Ray tracing

`RX_VK_RT=<bits>` sets the seven Ray tracing rows' parts for one run, over the settings: 1 ambient occlusion, 2 sun shadows,
4 global illumination, 8 reflections, 16 lamp shadows, 32 lantern lights (which needs 4; `0`: all off). The other `RX_VK_RT_*` switches (the kill switches of the
scene's parts, the two memory budgets, the debug pictures and the log) are listed with what they do in [ray tracing](ray-tracing.md).

### Memory

| Switch | What it does |
|---|---|
| `RX_VK_VRAM_MB=<MB>` | The texture budget, in place of the hardware rule |
| `RX_VK_WS_TRIM_MB=<MB>` | Every `RX_VK_WS_TRIM_PRESENTS` presents (60), trim the process's working set with `K32EmptyWorkingSet` when it is over this ceiling. Shader preparation happens before the first present, so it can use more RAM; once frames present, the game settles under this in-play limit (the D3D12 back end's `RX_D3D12_WS_TRIM_MB`). |
| `RX_VK_WS_TRIM_PRESENTS=<n>` | Presents between the Vulkan working-set trims (60). |
| `RX_D3D12_COPY_PARTS_LAZY=1` | Copy large copied pools a part at a time at memory level 0 too. At memory level 1 and up, pools of at least `RX_D3D12_COPY_PARTS_MIN_MB` MB are copied in parts by default. |
| `RX_D3D12_COPY_PARTS_MIN_MB=<MB>` | The smallest copied pool copied in parts in lazy mode (32). `0` applies it to every size. |
| `RX_VK_WS_CAP_MB=<MB>` | At the first present after shader preparation, set the process's working-set quota to this hard maximum (the launcher uses 1024 for its Optimised memory mode). Shader preparation is not capped; the quota starts with the first presented frame. |
| `RX_VK_TEST_VRAM_MB=<MiB>` | Treat the card as having at most this much VRAM, the driver's allowance included, to play a smaller card's whole policy (4096 makes a small card: the textures' smaller top levels, half-float HDR nits) |
| `RX_VK_TEST_ALLOWED_MB=<MiB>` | Cap the VRAM allowance the renderer sees, to exercise eviction |
| `RX_VK_LOW_SPEC=1` | A first run (no settings file yet) starts on Minimum (4GB) with frame generation and the upscaling filter off, keeps no staging blocks and uses no capture copy helpers |
| `RX_VK_WB_MAX_KB=<KB>` | Size from which a GPU-written binding is written back only where the CPU reads or writes it (1024; `0`: every written binding written back whole) |
| `RX_VK_WB_PROBATION=<n>` | Submissions that write such a binding back whole before it may be left out (8) |
| `RX_VK_ASTC_BC7=1` | Re-encode big ASTC textures as BC7 instead of BC3: the same memory, better gradients and alpha. the ASTC as RGBA8 row wins over it |
| `RX_VK_ASTC_CHUNK_MPX=<n>`, `RX_VK_ASTC_CPU=1` | Decoded megatexels per GPU ASTC upload submission before flushing (16; `0`: one submission), or decode ASTC on the CPU to RGBA8 instead |
| `RX_VK_ASTC_SPEC=0` | A kill switch, on by default: the GPU ASTC decoder is made once per ASTC footprint (14 pipelines, before the game), the footprint its specialization constants, so the driver unrolls the texel loops. `=0` makes only the pipeline that reads the footprint from push constants, as before; a footprint whose pipeline is refused uses that one anyway |
| `RX_VK_ASTC_BC_TEXELS=0`, `RX_VK_ASTC_BC_GROUP=0` | Kill switches of the texel route, on by default: a big ASTC texture kept as BC3 is decoded into a 16 MB texel buffer (the decoder built with `ASTC_TO_TEXELS`) and encoded from it by Longshot's `bc3_from_texels.comp` (endpoints along the colours' principal axis: 0.4-2.2 dB more colour PSNR than Eden's encoder on the fixture's blocks) into a 16 MB output buffer, both made before the game; a recording's BC3 uploads in a row are one group, three full barriers a group where the RGBA8 scratch has three a run. `RX_VK_ASTC_BC_TEXELS=0`: the RGBA8 scratch and Eden's encoder; `RX_VK_ASTC_BC_GROUP=0`: each texture's encodes and copies recorded as it is uploaded. `RX_VK_ASTC_BC_ROWS=4` or `8`: the encoder's workgroup, 8 blocks a row, by default one wave (8 rows on a 64-wide GPU, 4 on a 32-wide one). BC7 and the AMD-resized textures take the scratch either way |
| `RX_VK_LOW_VRAM_MIPS=0` | No smaller texture limits on low-VRAM PCs and 6 GB cards (below) |
| `RX_VK_TEX_MAX_DIM=<px>` | Width above which a big decoded ASTC texture leaves out top mip levels (2048; 1024 under the low-VRAM rule, 6 GB cards included) |
| `RX_VK_TEX_SKIP_MB=<MB>` | Size as RGBA8 from which such a texture loses top levels (64; 8 under the low-VRAM rule, 6 GB cards included) |
| `RX_VK_TEX_MAX_MB=<MB>` | Size down to which any texture leaves out top levels, whatever its width (1536) |
| `RX_VK_TARGET_REUSE_MEMORY=0/1/2` | A render target whose create info is not in the render target pool (the game's shadow maps, their side new every frame) takes the memory of the smallest pooled image it fits in that has waited there a present: of a memory type it can use, aligned, up to 1.5 times its size (or its size class, which under 1 MB may be more), only a share of the targets' blocks (`RX_VK_TARGET_REUSE_MEMORY=1`, the default on a discrete GPU; `gpu/vk/target_pool.h` `verdict`, `takeable_by_size`; the log's `reused by size`, and `missed after their image was taken by size` for the shapes it took from). While it is on, on an integrated GPU, a pooled image may wait unused 64 presents, not 8, before the pool lets it go (`idle_presents`, `RX_VK_POOL_IDLE`): there each new allocation was a kernel call that compacts and swaps on a Steam Deck, and the waiting images are the next shapes' memory; the pool's byte cap and its pressure rules bound it. `=2`, the default on an integrated GPU (measured on a Steam Deck OLED, Minimum, Render 50%; `=1` with the longer wait there is less measured, not shown worse), also makes a target of the pooled kind, while the pool is not pressed, on an allocation of its size class (`class_bytes`: 64 KiB multiples in steps of a quarter, a block at most, no fewer to a block where fewer than 8 fit), so one a few percent larger takes it: at most a quarter over the requirement rounded to 64 KiB, 6-9% on average, counted in the budget and the pool's bound. A second status line every 600 presents says why the rest missed (`render targets not reused by size:`). `RX_VK_TARGET_REUSE_MEMORY=0` turns the take, the longer wait and the classes off: a new allocation of the image's size, as before; what stays on is the check that the targets' pool's memory type suits an image (VMA does not make it for a pool), which sends one that cannot use it to an allocation of its own |

**Written bindings** (`gpu/vk/wb_learn.h`): the game writes tens of MB of culling lists and per-frame buffers through
the GPU that the CPU never reads. A binding over `RX_VK_WB_MAX_KB` is written back whole for its first
`RX_VK_WB_PROBATION` submissions; after that, only the ranges the CPU read or wrote meanwhile (and its first and last
page when it shares them). A range the CPU first touches later gets the stale copy once, is written back from then on,
and is logged (`in a binding whose write-back was left out`). At start the log says
`vk: written bindings over <n> KB are written back only where the CPU reads or writes them`.

**The low-VRAM rule** (`low_vram_texture_mips` in `vk_texture.cpp`) lowers `RX_VK_TEX_MAX_DIM` and `RX_VK_TEX_SKIP_MB`
to 1024 and 8 on a 6 GB card (a discrete GPU with more than 4.5 and at most 6.5 GiB of its own memory) whose settings
are Low's or Minimum's (Low is what Auto (this PC) picks there; Balanced and up keep the full textures), and also when
both of these hold:

- the driver's budget, sampled once at the first texture, is nonzero and at most 4.5 GiB, or the GPU is integrated and
  the PC has 16 GB of RAM or less;
- the settings are Minimum's: the Minimum (4GB) preset, Auto (this PC) at Minimum, Custom after either, or Custom with
  no preset behind it where Auto would pick Minimum. The preset is checked for each new texture.

Each of the two switches overrides only its own limit; both apply to decoded ASTC textures only. The switches are read
once: change them before a start.

The memory budget and its `vk: budget:` lines are in [architecture](architecture.md).

### Sun shadows

The Shadows system mod's two settings, Shadow resolution and Steady sun shadows
(`shadow_resolution`, `shadow_steady_fit` in `settings.toml`), do what `HOS_SHADOW_STABLE` did; it is gone. The steady fit
(`game/mods/shadows`, its `src/hooks.rs`, at the hook sites `shadow.fitBasis` and `shadow.fitBox`) keeps
its basis independent of the camera, following the sun by the smallest turn from a point moving in whole texels, and
fits a steady square around the slice's bounding sphere on whole texels. The log says `shadow: the sun's nearest
cascade is <n> m a side` when the size changes.

The shadow maps' depth bias and the tree shadows' smoothing are the same mod's settings for the run, through
`gfx.programs` (the renderer adds no bias of its own and knows no program): `LONGSHOT_SET=system/shadows:<key>=<value>`.
They were the switches `RX_VK_SHADOW_BIAS`, `RX_VK_CASCADE_BIAS` (and its log, `RX_VK_LOG_CASCADE_BIAS`),
`RX_VK_MASK_BLEND` and `RX_VK_MASK_RADIUS`, which are gone.

| Setting | What it does |
|---|---|
| `character_shadow_bias=<units>,<slope>` | The bias added to the characters' own shadow maps (square, depth only, 768 and less): 250000,0 by default, or Link and the ferns shadow themselves black in the shade. Units 0 or less: the game's alone |
| `sun_shadow_bias=<units>,<slope>` | The bias added to every sun cascade (square, depth only, past 768). Unset: 3,4 on cascades past 4096 only (Highest on a picture wider than 16:9, issue 2274); `0,0`: the game's alone |
| `tree_shadow_smoothing=<percent>` | The tree-shadow mask's G and B blended with their last result at that share (0 to 95; 85 was the old default), smoothing the streaks over sunlit grass. Off by default: with it on, the GPU hung near Hyrule Castle (2026-11-11) |
| `tree_shadow_radius=<r>` | Bounds that history by the mask's (2r+1)^2 neighbourhood, 1 to 4; 0 (the default) unbounded. 1 kept nothing |

| Switch | What it does |
|---|---|
| `HOS_SHADOW_RES=0` | Keep the game's 3072 on Highest on a wide picture too (issue 2274). By default Highest (and Auto on 12 GB or more) is the game's 3072 at 16:9 and narrower, as on main, and past 16:9 grows with the picture's shape, 4096 x (shape / 16:9)^0.3219 rounded up to a multiple of 8, at most 5120: 4512 at 3440x1440, 5120 at 32:9 (`game/mods/shadows/src/wide.rs`, which the pool asks through `host/shadow_res.h`), since the game's view is wider at the sides and its nearest cascade covers more ground. Game's and High (8 GB cards) are unchanged. The render target pool gets room for it at boot (`host/nn_applet.c`), unless `HOS_RT_POOL_MB` is set or the pool would pass 900 MB (then 3072). `HOS_SHADOW_RES=<texels>` (64 to 8192, rounded up to a multiple of 8) sets that size at every Shadow resolution. Video memory: 3072 113 MB, 4096 201 MB, 4512 244 MB, 5120 315 MB. The log says `shadow: the sun's cascades are <n> texels a side ...` and `applet: render target pool ...`. Past 4096 the cascades take a depth bias of 3,4 (the mod's `sun_shadow_bias`, below). |
| `HOS_SHADOW_SPLITS=0` | Keep the game's sun cascade splits (issue 2274; Hyrule Field: cascade 0 ends at 10.8 m, cascade 1 at 33.3 m, the far plane 160). By default cascade 1 ends at 45 m, and cascade 0 at 15 m at 16:9 and narrower, 12 m at 32:9 and wider, linear in the picture's shape between (13.97 m at 3440x1440; `game/mods/shadows/src/wide.rs`). `HOS_SHADOW_SPLITS=<c0 far>,<c1 far>` in metres moves them elsewhere (empty for the default, 0 for the game's). The game copies its splits from the area's lighting into the sun's view every frame, and the cascade fit alone reads them there; they are written there at the fit's start (`game/mods/shadows/src/splits.rs`, the `shadow.fitSplits` hook site), the game's overlaps kept, so each cascade's slice, its box, projection, texture matrix and the constants the maps are sampled with all follow. Splits that would leave a slice empty or out of order (an area with a nearer far plane) keep the game's there, with a line in the log. The log says `shadow: the sun's cascade 0 ends at ...` once. |

### Threads and cores

| Switch | What it does |
|---|---|
| `HOS_VCORES=0` | No virtual cores |
| `HOS_CORES=<1..8>` | The cores the game sees. Defaults to 8 when Windows or Linux reports at least 8 logical processors, otherwise 6; when unset, a game can override that default with its own configured count. |
| `HOS_RESERVE_CORE=0/1` | Keep a core for the replay (one is kept with 8 or more logical processors, but none on Windows CPUs whose L3 caches differ, unless `=1`) |
| `RX_VK_RT_HOME=0/1/strict`, `RX_VK_RT_HOME_MS=<1..1000>` | Windows: the render thread kept to the reserved core, with a guard that lets it move for a while when another program holds that core off it (on by default: unset is `1`; `RX_VK_RT_HOME_MS`, 4, is the guard's threshold). `0` is the kill switch, the placement before (#838: the core its ideal processor, free to move to every core of the fastest kind); `strict` keeps it there with no guard, for measuring. Nothing elsewhere ([threads](threads.md#where-the-threads-run)) |
| `RX_VK_QUEUE_PRIORITY=low\|medium\|high\|realtime\|off` | Game queue priority (Debug tab): the replay's queue's global priority for the run, at any level its queue family lists and on any driver, frame generation's row then taking no restart; the row is locked while it is set |
| `HOS_AB=<switch>=<value>[,<s>[,<warm-up s>]]` | Alternate a switch within one run for an A/B ([developing](../developing.md#an-ab-within-one-run)) |

### Movies

| Switch | What it does |
|---|---|
| `HOS_MOVIE_PACE=0` | Leave the game's limiter at the Game frame rate cap during movies instead of setting it to 240 for movie pictures (issue #73). Set, movies are presented at 60 a second under any cap; with `=0`, at the cap |
| `RX_VK_MOVIE_UPSCALE=linear` | The movies' neural upscale always replaced by a linear one (by default only where the networks can't run or measure too slow). `RX_VK_NETWORK_KEEP=all` wins over it |
| `HOS_VIDEO_NO_CATCHUP=1` | Never skip pictures that are behind the movie's sound (by default they are, decoding ahead at most a picture's time in a frame, and not while the decoder is slower than the movie) |
| `HOS_VIDEO_NO_HOLD=1` | Hand a movie's next picture out whenever the game asks for it, even when it is ahead of the movie's clock (by default one more than 25 ms early waits, and the last picture is shown again: issue 1964) |
| `HOS_VIDEO_ACQUIRE_TRIES=1` | Wait for a picture by 50 sleeps of 2 ms (about 250 ms, as sleeps overrun) instead of about 100 ms by the clock. Either way there is no wait after a stop or flush with nothing submitted since |
| `HOS_DAV1D_THREADS=<n>` | The decoder's threads (one per logical core; 2 with 4 or fewer) |
| `HOS_VIDEO_LOG=1` | `video:` lines: how long each picture took to decode |

### Logging

| Switch | What it logs |
|---|---|
| `RX_VK_LOG_WB_SKIPS=1` | The written bindings left out of the write-back, by guest range, every 600 submits |
| `RX_VK_REFLEX_LOG=1`, `RX_VK_DLSS_LOG=1` | NVIDIA Reflex's latency timings, NGX's own lines ([upscalers](upscalers.md#dlsss-log-and-memory)) |
| `HOS_MIC_LOG=1` | Each microphone stream's frames read and its peak, once a second (`audio in:`) |
| `HOS_MOTION_DEBUG=1` | The motion sensors: what the game gets, twice a second |

## DLSS 5

| Switch | Use |
|---|---|
| `RX_VK_DLSS_NR_DEBUG=0..5` | A view of DLSS 5 for one run, never saved: 1 its input, 2 the model's raw output, 3 the difference x20, 4 depth, 5 motion vectors |
| `RX_VK_DLSS_NR_LINUX=1` | Linux: the DLSS 5 rows shown and the native NGX asked for neural rendering (an experiment; a Windows DLL cannot be used there) |
