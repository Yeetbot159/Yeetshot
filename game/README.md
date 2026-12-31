# game/: the game

Everything of Longshot's that is about the game, rather than the Switch it ran on. The host (`host/`) is the generic
Horizon OS layer: memory, threads, files, input, audio, video. The renderer (`gpu/`) is the generic NVN-to-Vulkan
replay. Neither names the game's code: they reach it through `game/game.h`. This folder is the one that knows which
game runs. (Some of the game's settings are still carried out host-side, by generic hooks the game sets: Camera speed in
`host/nn_vi.c`, the ocarina's note controls in `host/nn_hid.c`, the wide screen's
sizes in `host/hos_main.c`.)

The line is two headers, one each way. `tests/test_game_boundary.py` checks it.

| Header | What it is | Who includes it |
|---|---|---|
| [`host/game_host.h`](../host/game_host.h) | What the host gives the game: guest memory and `Ctx`, calling guest code (`game_call`), the RomFS and the file readers, logging, the settings (`game_settings()`, `rx_status`), input, the frame's clock, the input recordings, the button prompts, the mods' network engine (`hos_net_*`), the run's switches and quit | `game/` only (with the lift's runtime, `a64.h`) |
| [`game/game.h`](game.h) | What the game gives the host and the renderer: its start (`game_init`), the frame's hooks, input hooks, the control bridge's game commands, the Mods and Cheats pages, the performance summary, the files mods replace, the game's rows of the Insert menu, the system mods' IPC endpoints the network engine opens (`game_system_ipc`) | `host/` and `gpu/` (with [`game/settings_abi.h`](settings_abi.h) and [`game/settings_caps.h`](settings_caps.h): the settings' snapshot, the renderer's capabilities and status) |

A file of `host/` or `gpu/` names no `game_` or `hos_game_` symbol: the game's hooks go by `game.h`'s generic names.

## What is here

- **The hook sites** ([docs/dev/reference/hooks.md](../docs/dev/reference/hooks.md)): `sites/sites.toml` and the built-in
  mods' `mods/<name>/sites.toml` (what each
  site is, and where it is in each supported build: its `builds.<id>` entries; every site but a rule gets its flag and
  slot from its row, and the core's file ends with the values and tables the rules read). The
  lift reads the tables; `crates/game-sites` makes the slots the lifted code names and runs what is on them.
- **The game side, in Rust** (`crates/`, `mods/`): the game's services, the core fixes, the system mods, the mod API and
  the game's settings; the table below says where each is.
- **No C of the game's own:** the Insert menu's Mods tab is the mods-tab system mod's, over the loader's rows
  (`crates/api`'s `loader`: the profile's `mods/` and `profile.json`, the ExeFS patches' state) through
  `longshot/mods-host`. The Insert menu's setting rows are the game's and the system mods' settings, which the menu
  system mod draws through `longshot/settings-host`; its own links and lines come from its layout, and the Play
  recording page's rows from the recordings service. What the mods serve is the Rust's (`content::layers`, published by
  the loader at `game_init`).
- **The headers:** `game.h` (what the game gives the host and the renderer), `phases.h` (the frame phases' C names),
  `settings_abi.h` (the settings' snapshot, made by `schema-gen`) and `settings_caps.h` (the renderer's capabilities
  and status).

## What does not belong here

- Anything a second game would need the same: the Horizon layer, the file system, the threads, the renderer's
  passes. Those stay in `host/` and `gpu/`, and the game reaches them through `game_host.h`.
- What a setting that changes the picture, not the game, does (upscalers, HDR, the frame rate cap): the renderer's, in
  `gpu/vk/settings/`. The setting itself is declared here, in an area mod (`mods/graphics`).
- Anything made from the game's files: no game files, keys or anything built from them go in this repository
  ([CONTRIBUTING.md](../CONTRIBUTING.md#the-rule-with-no-exceptions)). The tables hold names, offsets and a few masked
  words per site, nothing else of the game.

## The Rust

The C is gone where the Rust replaced it, and the host and the renderer call the Rust through `game.h` by the names the
C had (the hook sites' slots and tables, `game_*`, the `hos_*` the host already called). A feature on a hook site is
written as the camera's lens is:

- the site's slot is `game-sites`', made from its row (`sites/sites.toml`, or a built-in mod's own site's
  `sites.toml`: Text speed and size's, in `mods/text`; an engine feature's row names its callback, `engine`); the core
  installs its engine callbacks at start (`crates/game-core/src/engine.rs`: the camera API's lens on `camera.lens`, `game_core::camera::lens`, which the Field of view
  mod's `setFovScale` scales), and a Rust system mod puts its handler on the sites its manifest names;
- the handler takes the site's registers as a `GuestCtx` and calls safe code: no `extern "C"` of its own;
- the guest's addresses and the fields' offsets are named constants (`game_core::layout`), never numbers in feature code;
- every access is checked (`GuestPtr::read` and `write`: not in the null page, aligned, inside the guest window) and
  copies the bytes in place through the host's range of the window; a write marks its pages, so the renderer's
  captures and the watches see it;
- its tests run on the stand-in host (`host-sys`'s `fake`), with made-up guest memory.

A player's build compiles no Rust: a release's `longshot-builder` carries `liblongshot_rs.a` for its platform, built
from the tree it carries, and links a build of that tree with it (`builder/crates/build-compile/src/rust.rs`). A
developer's build, of a checkout, runs cargo every time (quick once built): mise.toml's Rust, with its Windows target
(`x86_64-pc-windows-gnullvm`).

A build the builder carries no library for (a checkout's, or another platform's) compiles it with cargo (`--locked`,
the `game` profile): 189 crates, 115 of them oxc's, which its first build fetches from the network
(crates.io, and github.com for oxc's crates at the compiler's release tag, `[patch.crates-io]` in `Cargo.toml`); later
builds use cargo's copies. From an empty target folder with the crates fetched it took 23 s on a 12-thread share of a
Ryzen 9 7900X (2026-11-24); a PC with no network and no fetched crates cannot make it.

## The game side in Rust

Everything about the game rather than about the Switch lives here: the hook sites and what runs at them, the
player features, the game's settings, mods and the whole mod API. The host (`host/`) emulates the Switch, the
renderer (`gpu/`) draws; neither knows the game. The rules and the reasons are in [DESIGN.md](DESIGN.md); this page is
where things are.

| Path | What |
|---|---|
| `DESIGN.md` | The contract the code follows: crates, threads, the journal, settings, site chains, what moved where |
| `game.h` | What the game side gives the host and the renderer (exported by `crates/longshot-game`) |
| `sites/` | The core's site table (`sites.toml`: each site with its entry for each supported build, the named locations, and the values and tables the rules read; each built-in mod's own is its `mods/<name>/sites.toml`), the one source of every site's flag and slot,, read by `crates/site-table` for the builder and `game-sites` |
| `modapi/` | The mod API's schema (`schema/*.toml`, the source of `longshot.d.ts` and the reference) and the JavaScript Longshot ships to mods |
| `crates/guest` | Guest memory and registers: the only `unsafe` for them |
| `crates/host-sys` | The host's side of the boundary (`host/game_host.h`), as Rust |
| `crates/game-sites` | The hook-site runtime and the frame phases |
| `crates/game-core` | The game, typed: addresses, structs, game calls, game services, the core fixes |
| `crates/cloth` | The Havok cloth on host kernels (`HOS_NATIVE_CLOTH`): the kernels' C++ (`kernels/`, written from [specs](../docs/dev/reference/native-cloth/README.md)) and the hooks on the `cloth.*` sites |
| `crates/occ-raster` | The software occlusion rasterizer and Hi-Z pyramid (f_808226e0) on host code (`HOS_NATIVE_OCC_RASTER`): an AVX2 / scalar kernel that gives the game's bits, and the hook on the `occ.raster` site |
| `crates/content` | What mods add to the game's files: RomFS layers, texts, packs, patches |
| `crates/api` | The mod API: services, permissions, the undo journal, storage, settings, the loader |
| `crates/script` | Script mods: QuickJS-ng, budgets, TypeScript |
| `crates/profile-mods` | A launcher profile's mods over the builder's `launcher-profile`: `profile.json`'s `"mods"`, its trust file and `mods/`, `LONGSHOT_PROFILE`'s mods' switches, its mods' stamp |
| `crates/schema`, `tools/schema-gen` | The schema read, and everything made from it |
| `tools/ffi-gen` | `game.h` from `crates/longshot-game`'s exports, `crates/host-sys/src/ffi.rs` from `host/game_host.h` |
| `crates/longshot-game` | `game.h`'s functions; wires the crates and lists the native system mods |
| `mods/<name>` | The system mods, one folder each laid out as a mod (`mod.toml`; a Rust one's `sites.toml` and `src/hooks.rs`): a Rust crate each, or TypeScript (`discord`, `mod-inspector`) |

## What belongs here, and what doesn't

- **Here:** code that knows the game: an address, a struct of the game's, a site, a flag's name, what a feature does
  to the game. A player feature is a system mod when turning it off leaves the game as shipped, else core.
- **Not here:** emulation of the console (threads, file system, input devices, audio output, the GPU replay). A
  feature that needs something of the host goes through `host/game_host.h` (`crates/host-sys`), never past it.

## Building it

One Cargo workspace at the repository's root; `liblongshot_rs.a` (the crate `longshot-rs/`) is the one static library
the game links. Players link a prebuilt one; developers build it with `cargo build -p longshot-rs`. The schema's
outputs are written with `cargo run -p schema-gen`, `game.h` and host-sys's `ffi.rs` with `cargo run -p ffi-gen`
([the C–Rust line](../docs/dev/reference/ffi.md)); `--check` compares, as CI does.

## Stand-ins

What stands in for something not in this tree yet, or binds what will move:

- `crates/host-sys/src/ffi.rs` binds `host/game_host.h` by its own names (no stand-in names), generated from the header
  (`ffi-gen`), and every wrapper is over a function the header declares.
- `sandbox_linux.c` and `sandbox_windows.c` still test for `net_engine.h` (`HOS_HAS_NET_ENGINE`, from
  when the sandbox and the network engine were ported apart): it is always there now, and the guard can go.
- `hos_site_callee` is a C thread-local the lifted code writes, the game module's (`builder/rt/a64_rt.c`: Windows
  cannot import thread-local data); the chains read and set it through `hos_site_callee_get` and `_set`.
- `host_sys::sites` binds the host's C callbacks the core installs on sites: the zstd decodes (`host/hos_zstd.c`),
  declared in `game_host.h`. The renderer's sites (the scene format, dynamic resolution, the fixed scale) are Rust,
  `game_core::render`, reading and writing the host's state through `host_sys::render` (`host/nn_vi.c`'s variables).
- `game.h` is one header for both host and renderer, generated from `longshot-game`'s exports (`ffi-gen`, cbindgen);
  every function in it is that crate's.
- Host functions the Rust needs that the host's C did not have, in `host/game_host.h` (or the host headers it
  re-exports): `game_run` (`host/game_call.c`, a call on a hook's context with no registers put back); `hos_locations_resolved`, the build's named
  locations, which the lift writes into `gen/locations.c` from `sites/sites.toml`'s `[[location]]` entries for the build; `hos_input_movie_clock`
  (`host/input_movie.c`), `hos_mouse_left_held` (`host/display.c`, Windows only), `hos_note_slept`, `hos_wait_bound`,
  `hos_wait_on`, `hos_wake_all` (`host/hos_thread.c`, a wait on a word of host memory: the job barriers'), declared in
  `host/hos.h`; `hos_guest_bytes`, `hos_free`, `hos_mem_copy_out` (`host/game_guest.c`), `hos_site_callee_get`/`_set` (the lift
  runtime's, `builder/rt/a64_rt.c`),
  `hos_thread_cpu_ns`, `hos_thread_major_faults` (`host/hos_thread.c`), and `hos_game_folder`, `hos_switch`,
  `hos_write_whole`, `hos_input_taken`, `hos_key_down`, `hos_switch_set`, `hos_report_path` (`host/game_host.c`),
  `hos_saves_keep`, `hos_saves_put_back` (`host/nn_fs.c`),
  `hos_quit` (`host/hos_close.c`), `hos_thread_background` (`host/hos_thread.c`), and the mods' network link
  `hos_net_*` (`host/net_link.c`, over `host/net_engine.c`).
- `longshot-game/src/host.rs` declares the host calls `host-sys` does not mirror yet (`hos_zs_read`,
  `hos_fs_save_root`, `hos_fs_save_end`, `hos_mem_region`, `hos_game_language`); `hos_game_language` is a new export of
  `host/nn_applet.c` (the language it already worked out). They move into `host-sys` with the boundary.
- The content stage runs at `game_init` (`Loader::content_stage`, `script::ContentModules`) and the merged-file step
  at the layers' publish (`content::merge`): several mods' whole copies of one archive made one, typed patches, member
  files and the stage's new packs (their models and animations checked, their skins made) are made into
  `modcache/files/`, which is swept to about 1 GiB at each start; a tree that adds nodes is checked against the game's
  tree schema, made into `modcache/ainb-schema.txt` the first time a mod needs it. The output recipes are made
  (`bntx:` a texture, `bwav:` a `content.sound` made the game's stream, `zs:`). Changed from the C: the cache's keys
  take the game's files by their size alone (the `Rom` gives no time of writing), and a new pack's checks are said
  again from a record beside it rather than `modcache/hashes.txt`. Not ported: two mods' `content.changeActor` of one
  actor are not said as a conflict (`content::pack::clashes` has no caller), and a new pack that copies another new
  pack made later is refused (the C made them in rounds). None of it has run in the game yet.
- The rule sites (`rules.lifeHit`, `rules.lifeInit*`, `rules.heal`/`fall`/`rupees`, `rewards.*`, `rules.price*`,
  `rules.bottle`, `actors.write`, `actors.bind`, `actors.answers.*`, `actors.lights`) are placed for the supported
  build, with the C era's rules over a table in the lifter (`builder/crates/edits`' rules), but no game run of this
  tree has shown them at work yet. In a build whose table does not place them their features are absent (`has()`
  false: `game_sites::placed`).
- A mod's own save folder (`api::profiles`, spec 9.6's save profiles) is chosen at `game_init` from the mods that
  load and moved into by the host's `hos_saves_profile` (`host/nn_fs.c`); the content stage takes a `save.flags` mod's
  saved flags only while the run plays in its own save folder that is not vanilla-compatible
  (`Services::plays_in_flags_profile`). They do not record the mod-owned ids' table the spec names (mod-owned ids are
  derived the same on every PC, `content.md`), and the items' grant queue is still one a mod, not one a slot.
  `storage.profile` is the launcher profile's (its list, the `profile.json` of `LONGSHOT_PROFILE`), not the mod's
  own save folder's.
- Camera rigs (`game_core::camera::View`): a view on Link is his feet plus an offset turned by his facing, and
  `camera.follow` puts it on any actor the same way (its address published, checked each update with
  `actors::is_game_actor`; gone once the actors' list drops it). Later: a true bone site. A rig on a bone goes through
  a hidden actor bound to the bone (`actors.attach`) and followed, a frame behind the bone; reading the model's bone
  matrices at a site after the skeleton's update needs their layout and that site, neither known yet. Left over: hiding
  a part of Link's model (his head, for first person) needs the model's parts (only the whole model's shown byte is
  known); a rig's `near` past the head stands in. `collide` cannot cast at the view site (the query takes the physics
  world's lock, which the step holds while it waits on job batches, `game_core::rays`): the main thread asks a ray from the
  pivot to the eye each frame through `game_core::rays` and the view site keeps the eye within the last answer's reach, a
  frame or two late; absent while `world.ray` is (Preview). `drivePlayerFacing` writes the player camera's yaw
  (+0x1a4, the field `game_core::camera::mouse` turns) at `camera.update`, in place of the mouse look that frame; the
  view's yaw less the camera's is taken from the game's own views (a multiple of 90 degrees), not assumed. A rig's
  `near` is written into the gameplay projection at `camera.lens` (x20 there, sead's `PerspectiveProjection`:
  `game_core::layout::camera`), read from the code and not seen in a run.
- The unsafe tier is built and checked without the game, not yet played: a mod's `sites.toml` placed by the lift
  (`sites::modsites`, `gen/mod_sites.txt` into the game folder, read at the start), a manifest mod's `exefs/` under
  `exefs`, `vslot` sites (`game_sites::vslot`, a host call's thunk in the slot; no site of the supported build's table
  is one), and switching without a build for mods of ExeFS patches (`exefs_switch.txt`, `longshot-game`'s `switches.rs` over
  `loader::switch`; a function a mod's code changes translated for each state of its switches, `hos_patch_on`). Code modules (`exefs/subsdk*`) are placed after the
  game's last module and translated (`game_files::modules`, `exefs_modules.txt`); one the build cannot place, one that
  uses a system call the host does not have, or one that imports a symbol nothing placed before it exports is left out
  (a start-up that makes code memory among them). Not built:
  running an exlaunch-style start-up at build time in a confined emulator, reading a package's `sites.toml`
  before the game has unpacked it, and a table checker without a build (`Longshot.exe mod check` reads a table, and `mod sites port`
  finds its sites in a lift's image of another build, with the lift's own search).
- The game's memory for the mod API (`longshot-game::hosts::Memory`) is `hos_mem_region` and the guest window: the
  image is its code and, after it, data (the host's map does not tell read-only data apart); the heap's and regions'
  extents are not listed. Its reads go through `hos_mem_copy_out` (`host/game_guest.c`), which refuses a page with
  nothing behind it on Windows instead of faulting it in.
- The game's sub mixes are not known as groups (`has("audio.setGroupVolume")` and `has("audio.duck")` are false).
- A mod's screen effects, output effects (the CRT filter's among them) and world layer are drawn by the renderer
  (`gpu/vk/vk_effects.cpp` over `game_post_passes`' shader and output passes, reported back through `game_post_report`; `gpu/vk/vk_world_layer.cpp` over `game_world_draws`, with
  the World roots' depth test and `occlude="depth"` labels, and the mods' glTF models over `game_world_models`), but
  have not been seen in a game run yet. A model is drawn in its rest pose in its base colours: skins, animations, the
  other PBR inputs and JPEG textures are not read. It is lit by one fixed light from above (`shaders/model.frag`
  `kLight`), where the spec's 10.1 says the scene's sun: use the game's sun direction once the renderer exposes it. The player's
  switch of an effect (the Mods tab, a mod's page) lasts for the session: it is the renderer's, not saved. The marker
  layer (the registry `markers`, `api::services::shared`) is published as world-layer shapes with the mods' own (a
  ring, a line up and a label, faded behind the scene), so the world layer draws it too.
- Longshot's own registries as the engine resolves them (`api::services::shared`, the Mods tab's Keybinds, Commands and
  HUD layout pages): the Keybinds page lists script mods' keybind settings and `keybinds` entries, not a native system
  mod's keybind settings (the game's own settings rows have them), and not Longshot's own bindings (the Controls tab's);
  a palette's `text` argument is always its default (the Mods tab types none). The pages are the mods-tab system mod's
  (`game/mods/mods-tab/src/view.ts`). None of it has run in the game.
- `<Icon item>` reads an item's icon as `UI/Tex/Icon/<item>.bntx.zs` (`longshot-game`'s `textures.rs`, the path the
  content stage writes a new item's icon to), its first plain 2D texture's level 0 through the renderer's decoder; not
  seen in a game run, so an item whose icon the game keeps elsewhere shows an empty place.
- The mods are found in `game_init` (the loader's scan, which needs no main thread), but the mod runtime is made at the
  first acquire phase (it belongs to the main thread), which starts them; `game_shutdown`
  writes the mods' stores but does not tell the mods (no main thread there). Workers get services of their own over
  the same folders (their `longshot/files` sees no mod roots); the script host has no `HostHooks` yet (claims a filter
  takes are refused, watched events are not checked by the service). The workers' messages are delivered at the
  services' together step.
- `game_control_mods`'s list is made every 15 frames.
- Hot reload (`api::watch`) reloads folder script mods, and rebuilds the layers when a folder mod's served files
  change (`Loader::hot_layers`: its content stage run again, the merged files made again where they changed, a path
  needing a larger size-table entry held to the next start), noting that a restart may be needed when the game had
  opened a changed path (`api::services::restart_note`; the Mods tab says it). A changed `profile.json` is read
  again and the switches it changed are applied (`Loader::files_changed`); a change of a mod's `mod.toml`, `exefs/`,
  `sites.toml`, `native/` or `cheats/` checks the mods' code against the build again (`code_status`), and the Mods tab
  offers Restart to apply. Not ported: a mod added or removed (on disk or in `profile.json`) and a package replaced
  are logged and apply at the next start, and the Mods tab's "Changed while the game runs" note. A rebuild
  needs the start's order and switches; one changed in the Mods tab waits for the next start (the C still rebuilt
  when only a live script mod was switched).
- `NATIVE_MODS` (`longshot-game/src/registry.rs`, made by its `build.rs`) lists every native system mod, from each
  `game/mods/<name>/` with a `Cargo.toml`: its `mod.toml`, checked at the build and parsed once, and its `new`.
  The Insert menu's fallback (`longshot-game/src/menu_fallback.rs`) is engine code, no mod (its tree's id
  `engine:menu-fallback`), shown only while the menu's system mods do not run. The menu and the Mods tab on the mods' UI are TypeScript system mods (`game/mods/menu`,
  `game/mods/mods-tab`) over the system-only modules `longshot/settings-host` and `longshot/mods-host`
  (`api::services::settings_host`, `mods_host`; the tab's host part is `longshot-game/src/mods_host.rs`), the
  menu's only drawing (`docs/dev/reference/settings-declarations.md`).
- The mod tools are the builder's `mod` command (the crate `modtool`, `Longshot.exe mod ...`); the game binary's
  `longshot mod` only says so (`longshot-game::modtool`, which keeps `--version [--json]` and `--help`).
