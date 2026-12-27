# Profiles

A profile is one folder holding what a player plays with: which game copy and which Longshot version, the upscalers
its build includes, its settings and its saves. A launcher (or the builder's first run) makes the folder; the builder
builds the game the profile needs and starts it with the folder (`LONGSHOT_PROFILE=<folder>`,
[play](build.md#play-the-version-folder-and-the-profile)); the game plays it. This page is the contract all three
follow: the C# launcher (LongshotLauncher's `Core/ProfileStore.cs`) writes what is here, Longshot's own reader and
writer of `profile.json` is [`builder/crates/launcher-profile`](../../../builder/crates/launcher-profile), and the
game's paths are [`host/longshot_profile.h`](../../../host/longshot_profile.h). The Mod API's part of a profile (its
mods, their trust and their build) is [`game/crates/profile-mods`](../../../game/crates/profile-mods), over that crate:
[below](#mods).

In these docs "profile" means this alone. A mod that keeps saves of its own plays in **a mod's own save folder**
([saves](saves.md); the mod API keeps its older names, `storage.saves.profile` and `SaveProfile`).

## The folder

```text
<profile>/
  profile.json          which profile it is (below), and its mods
  trust.json            the code the player accepted and the unsafe permissions granted (the trust file)
  mods/                 its manual mods, a folder or package each (source mods are in the builder's mod store)
  settings/             the game's settings, a folder of their own: settings.toml (below); a launcher's launcher.ini
  longshot_env.txt      optional game switches shared across builds
  saves/                the saves alone: save/<uid>/slot_NN/, save-work/; a mod's own save folders,
                        save/.profiles/<name>/; and what mods keep for each save, modstore/save/<uid>/slot_NN/
                        (a mod's own save folder's in slot_NN/.profiles/<name>/)
```

When the profile has no `longshot_env.txt`, the builder takes the build's `config/longshot_env.txt`
(or `longshot_env.txt` at the build root in older layouts) for the game's environment. See
[switch precedence](switches.md#how-the-game-gets-them).

The launcher keeps the start-up and current profile IDs in its settings. When a version in its library
starts without an explicit profile, the builder tries the start-up profile, the last selected profile, then
Default. A standalone copy uses `profile/` beside `builds/`. Set `LONGSHOT_PROFILE_DIR` for a different default
standalone profile, or give `--profile <dir>` for that invocation. Relative paths in the environment override
start at the version folder. The profile holds the settings and saves above. Other storage stays here:

| What | Where |
|---|---|
| The logs (`longshot_log.txt` and the runs before, the update's log) | The game folder's `diagnostics/logs/` (`builds/<build>/diagnostics/logs/`; `logs/` in a folder without `data/image.bin`, `game/crates/longshot-game/src/layout.rs`); the update's log in its `logs/` (`longshot_update.log`, `builder/crates/longshot-builder/src/play.rs`) |
| The shader and pipeline caches | The builder's cache, `<cache>/shaders/<translator stamp>/<driver>/`: made for that shader translator and this PC's drivers, shared by every build and version of that translator, made again by any build ([where things are](build.md#where-things-are)) |
| The recordings, the mouse's sensitivity, the game's cache storage | The user folder, as for a start without a profile (the per-user place: `%APPDATA%\Longshot`, `~/.local/share/longshot`) |
| The mods' `global` and per-list data (`modstore/`) | The user folder |

So `saves/` holds saves alone, and copying it is copying the profile's saves. The logs and caches belong to a build
(a new build or another GPU makes them again), and a profile can be copied or moved without them.

## `profile.json` v1

One JSON object, UTF-8 (a byte order mark before it is read and not written):

```json
{
  "v": 1,
  "name": "Ana",
  "color": "#7CC242",
  "version": "v4.0.0",
  "start_slot": "slot_02",
  "last_played": "2026-11-24T21:04:00.0000000Z",
  "copy_of": "default",
  "game": "/games/game.nup",
  "upscalers": ["dlss", "xess"]
}
```

| Key | What it is |
|---|---|
| `v` | The format: 1. A file with a higher one is not read and never written over; one without `v` is read as 1 |
| `name` | The profile's name, as the launcher shows it |
| `color` | Its colour, `"#rrggbb"` |
| `version` | The Longshot version it plays (the launcher's name for it); none, the launcher's default |
| `start_slot` | The save it starts on when Skip title screen is on (off, the default: the title screen, and this picks nothing): a slot folder's name, `"slot_00"` to `"slot_99"` (its number alone, `"2"` or `2`, is read too). The builder hands it to the game as `HOS_START_SLOT` ([below](#playing-a-profile-longshot_profile)) |
| `last_played` | When it last played, ISO 8601 |
| `copy_of` | The profile it was copied from |
| `game` | The game copy its builds are made from: a `.nup`, or a dump folder (its `romfs` and `exefs`). A relative path is the profile folder's |
| `mods` | Its mods in their order: a manual mod `{ "id", "path", "on" }` or a source mod `{ "id", "version", "hash", "on" }`, and the loader's own keys (`"granted"`): [below](#mods) |
| `upscalers` | The upscalers its build includes: `"dlss"`, `"fsr4"`, `"xess"` (the builder's `--upscaler` names, [the build](build.md)) |
| `language` | The game's language its builds are made in (the builder's `--language` codes); none, the system's. A build puts it in the profile's `settings.ini` as `game_language=` when that has none ([below](#playing-a-profile-longshot_profile)): the game reads only that. Not part of the build's key |
| `prepare_shaders` | `false`: its build leaves the shader preparation to the game's first start. Default `true`; the builder writes it only when `false` |
| `streamline` | `true`: the player chose NVIDIA Streamline, whose runtime its Windows builds with DLSS take with `licenses.streamline` ([the build](build.md#the-upscalers-runtimes)). Default `false`; the builder writes it (`build --streamline on\|off`) only when `true` |
| `licenses` | The vendors' licences the player accepted, by the builder's `--accept-licenses` names, each for the pin of the files it covers: `{"nvidia": "9981c63..."}`. The builder writes it (`--accept-licenses` with `--profile`) and downloads a vendor's files only when it holds that vendor at the builder's pin ([the build](build.md#the-upscalers-runtimes)). `streamline` is written by the launcher, never the builder: NVIDIA's licenses for Streamline's runtime, at the Streamline release's commit, which a profile that takes Streamline needs |

Every key is optional. **What a reader does not know it keeps**: every key it does not know (the Mod API's `mods`
among them), with its value as written, in its place; a key it changes stays where it was, and a key it adds goes after
the others. The launcher, the builder and the game each write the file, and none drops another's keys. A writer writes
the whole file at once: `profile.json.new`, flushed, moved over. A file that is not of the format (not one object, a
key twice, `v` not 1) is not read: the builder says so (`profile_unreadable`) and the game takes no start slot from it.

## Playing a profile: `LONGSHOT_PROFILE`

`LONGSHOT_PROFILE=<folder>` (absolute; `launcher_profile::SWITCH`) is the one thing the builder gives the game about
the profile. The game takes from it, and from nowhere else:

| What | From the profile |
|---|---|
| The saves | `<folder>/saves/`, made with its `save/` and `save-work/` (`host/save_dir.h`, `host/nn_fs.c`) |
| The settings | `<folder>/settings/settings.toml` (chosen by the builder, `build_core::settings_folder`, and said in the game's `hello`: `host/options_path.c`, [The settings file](#the-settings-file)), in a folder of its own, which the confined game only reads: the builder writes the file whole for it (`settings_write`, beside itself, then moved over) and makes the moves and the copy below before the start (`build_core::settings_folder`); an older Longshot's `settings.ini` (in `settings/`, or at the profile's top, which is moved in first) is read once into it, and a game folder's `longshot_options.ini` from before is copied in as `settings/settings.ini` once when the profile has no settings (a file with only `game_language=` is none: that line is kept in the copy) |
| The game's language | the settings' `game_language=<code>` (the builder's `--language` codes, any case; in `settings.toml` under `["system/interface"]`, `game/crates/longshot-game/src/options_store.rs` `Codec::Language`): the player's choice, which the Insert menu's Game language row and the launcher's both write; a build puts the profile's `language` there only when it has none (`settings.toml`, else the older file the game reads into it: build-driver `folder::settings_path`), so an update or a rebuild never writes over a choice. `host/nn_applet.c` reads it; `HOS_LANGUAGE` over it. No `language.txt`: one a build from before left in the game folder is removed by the next build once its language is in the settings, and read (by the host and the menu) only while the settings hold none. The log says which: `oe: language zh-Hans (game_language in the settings)` |
| The start slot | `profile.json`'s `start_slot`, which the builder hands to the game as `HOS_START_SLOT=<0-99>` in the environment it starts it with (`build_core::game_env`, by `launcher_profile`'s `Profile::start_slot`). A `HOS_START_SLOT` the environment or `longshot_env.txt` brought is taken away. A value that is no slot, or a file it can't read, is a log line and no slot. The game uses the slot only with Skip title screen on |

No switch and no command line names another place for these three: a run is started with a profile, the way it
plays. A developer's or a test's run plays a throwaway profile of its own, made per run (`scripts/longshot_bridge.py`
`start_session`: `settings/settings.toml` from the run's options (a `longshot_options.ini`'s lines as `settings/settings.ini`, which the game reads into it), `saves/` from the save given, a `profile.json`; [developing](../developing.md)).
`--user <folder>` moves only the user folder (the recordings, the mouse's sensitivity, the game's cache storage),
never the profile's saves or settings. A game started with no profile at all (a developer's game folder) keeps its
saves in the user folder and its settings in the game folder's `settings/` (a folder of its own, as a profile's). The start's log says what it took: `fs: the
saves are kept in <folder> (LONGSHOT_PROFILE)` and a `profile:` line for the start slot. With Skip title screen on, the Mod
API's Skip title mod starts in the slot, past the title screen.

The switch comes from the real environment: `longshot_env.txt` cannot set it (it names a folder). (Not
`HOS_PROFILE`: `HOS_PROFILE=1` is the [profiling mode](profiling.md).) The game says it plays profiles and keeps
saves where it is told: `longshot-builder info`'s `capabilities.game` lists `profile` (the tree's `game/features.txt`,
kept in the build record; [the game folder](builder.md#the-game-folder)). `save_dir`, which said the game took `HOS_SAVE_DIR`, is gone with that switch.

## An unusable profile folder

The builder makes the profile's folders before it starts the game (`build_driver::play::prepare_profile`: the profile
itself, `mods/`, `saves/save`, `saves/save-work`) and tries each for writing. One it can't use is the builder's to say:
the `profile_unwritable` error (an event with `--output json`, a message box with `--output user`, exit status 121) names
the folder and why, and the game is not started. A saves folder the game still can't use is a plain fatal error of the
game's, never a fall back to another profile's saves.

## Mods

A profile's mods are the Mod API's (`game/crates/profile-mods`): `launcher-profile` keeps `"mods"` as a key it does not
read, and the game and the builder read and write it through this layer.

`"mods"` is the profile's list of mods, in their order, and the game's only list: no `mods.json` is read. A mod lower
in the list wins a file two mods have. Each entry is one of two kinds (`api::loader::source`):

| Entry | What it is |
|---|---|
| `{ "id", "path": "mods/<name>", "on" }` | A **manual mod**: the folder or package `<folder>/mods/<name>` the player put there. A manual mod new to the list is written with its `"path"`, after the named ones |
| `{ "id", "version", "hash", "on" }` | A **source mod**: a version the builder installed in its mod store (the builder cache's `mods/`), read in place through the store's record when the builder names its store (`LONGSHOT_MOD_STORE`). Without it there are no source mods: the log says so in one line and they are left out, their entries kept |

An entry without `"on"` is on. Keys the game does not know (`"granted"` is the loader's own) and entries of mods that
are not there are kept as written, in their places. A `"mods"` that is not an array of objects with one string `"id"`
and at most one `true`/`false` `"on"` is not read: the game reads no switch from it (mods in the emulators' layout on,
manifest mods off), says so in its log, and leaves the file as it is (it never puts the file aside). The confined game cannot make a file in the folder, so its Mods tab writes
`profile.json` in place. No new profile has a `"cheats"`: the cheats' switches are the cheats mod's own storage (a
list's older `"cheats"` is taken from there once, and left in the file).

**A mod copied into `mods/` starts off.** The builder writes the mods of `mods/` the list does not name into it
(`modtool::record_mods`): before each build or play, before `mod enable`, `disable` and `order` (never `installed`, which writes nothing), and
before it takes the game's `set_mods`, which changes only entries the list has. The first time, it adds the key
`"mods_recorded": 1`, and each mod keeps what it did until then (the emulators' layout on, a manifest mod off): nothing
in a profile says for sure whether it was played. From then on a mod it finds is written off, and the game treats one
not yet written the same. Each
entry written down off has `"copied": true`, which a change of its switch takes out. To the tools a `"copied"` mod is
not installed: `mod install`, `add` and `import` of its id switch it on, and `add` needs no `--replace`; an import of a
folder of `mods/` the player switched off stays off. An entry stays when its folder goes, so a mod later put there under
the same id has the old switch. Every writer of `profile.json` keeps both keys. A safe start
and the game's test mode write nothing here, nor does `longshot-builder game`.

`trust.json` beside `profile.json` is the profile's trust file, and the only one: the code the player accepted and the
unsafe permissions granted, each entry bound to the copy of the mod it was given to by its `"from"` (a store mod's source
and id, a hand-added mod's content). The confined game reads it and never writes it ([the sandbox](sandbox.md#the-trust-file)).

The game reads the profile `LONGSHOT_PROFILE` names directly (`api::loader`); no other switch stands for its list, its
trust file or its mods folder. A game started without a profile has no player's mods: the system mods alone, and it
writes no list. `LONGSHOT_DEV_MODS` (mod folders joined by the OS's path separator; `longshot-builder mod run`, and the
game's test mode) adds development mods: loaded beside the profile's, on, and never written into its list. A test run
(`--mod-tests`) loads the mods it tests that way alone: the profile's own mods are not loaded and its `profile.json` is
neither read nor written; its `trust.json` is read for the unsafe tier and never written.

### The sandbox

The profile needs no rule of its own ([the sandbox](sandbox.md)): `mods/` is read, `saves/`'s `save/`, `save-work/` and
`modstore/` are written (the folder listed), `settings/` is written (its file replaced whole, never left cut short), `profile.json` is written in place, and `trust.json`
is read (the builder takes a grant back in it). The settings file is written by the builder for a confined game (`settings_write`). Each `LONGSHOT_DEV_MODS` folder is read (on Windows, up to 4). Nothing
else of the folder is granted, on Linux and on Windows (`tests/test_sandbox_profile.py`). Without a profile there is no
list, trust file or mods folder to grant. The builder cache's `mods/` (the source mods' store) has no switch naming it
yet, so the sandbox grants it nothing. The sandbox grants the settings file the builder chose (and tells the game in
`hello`, `host/options_path.c`) and the save folder the host chooses from `LONGSHOT_PROFILE` (`host/nn_fs.c`), which the
builder's plan takes alike.

### The build: the mods stamp

The builder keeps a build of the game for each set of code mods, `builds/<stamp>/`
([play](build.md#play-the-version-folder-and-the-profile)), shared by every profile that needs the same: the
profile's **mods stamp** (`build_driver::play::mods_stamp`) is its mods with code, in its order, with its trust file's
acceptances (`profile_mods::stamp`, over [`mods-stamp`](../../../game/crates/mods-stamp): the stamp the game checks
too, [mods](mods.md)). Only the mods and the
trust: a mod switched that a build takes either way, or mods whose order does not matter moved, changes nothing; no
mod with code is `builds/default`. A mod's ExeFS patches count in the name whether it is on or off, so switching one
keeps the folder: a switch's patches are in the build either way (the game sets them at its start), and patches the
last build fixed in (no switch) are built again in the folder, as the fast check finds from its record
([the mods' stamp](builder.md#the-game-folder)). A mod of the emulators' layout whose patches an accepted copy brings
is left out of the name whether the copy is on or off: the build takes the original only while the copy is off, so
turning the copy off or on is built again in the same folder. When the Mods tab changes a mod whose code waits for a build, the menu's restart
asks the builder over the game's channel to build first (`restart` with `build`, [build](build.md#building-again-for-the-game))
and exits 0, and the builder builds and starts it again ([using mods](../../user/using-mods.md)).

## The settings file

`settings/settings.toml` holds the player's settings, written by the game alone
(`game/crates/longshot-game/src/settings_file.rs`), one table per mod and only what differs from the defaults
(and from what the chosen Quality preset sets):

```toml
["system/graphics"]
vsync = "on"
sharpness = 40
output_res = "2560x1440"

["system/gameplay"]
game_speed = "per-frame"

[lines]
pad_a = "1,2"
memory_budget = 3
```

- **By mod id.** Each setting under the mod that declares it, by its id (its key never changes:
  `tests/test_menu_ini_keys.py`). A script mod's under its id too; the lines no mod declares (the controls' `pad_` and
  `key_` lines, the renderer's own: the devices' ids, Auto (this PC)'s record) under `[lines]`.
- **Only what differs.** A setting at its default has no line, nor one at the value the Quality preset chosen sets it
  to: a default changed in a later Longshot reaches every player who never chose it.
- **Choices by name.** A choice is its label's name (lower case, a `-` for each run of other characters: `"Auto (this
  PC)"` is `auto-this-pc`), a toggle `true` or `false`, a number a number. A choice whose list is the PC's (a device)
  stays a number.
- **Invalid is the default.** A value that is none of its setting's is left out, said in the log, and reads its
  default; a mod or key the game does not know is kept as it is. A file that is not TOML at all is kept beside as
  `settings.toml.unreadable` and every setting starts at its default.
- **Written whole.** Beside itself, then moved over: a write cut short never leaves half a file, and one that fails
  keeps the old file as it was.
- **A launcher's lines.** `settings/launcher.ini` (`launcher_profile::SETTINGS_LAUNCHER`), `key=value` lines in the
  older files' form that RecompLauncher writes before each start, since it cannot write this file's quoted tables, is
  read at each start: each line of a setting whose value differs from the one read there last time (kept as `[lines]`'
  `launcher_read`) is set over this file, and saved into it. The game never writes it
  ([RecompLauncher](releases.md#recomplauncher-settings)).

`longshot --list-settings` lists every setting, its values and its default. The layers, highest first: the game's
`--set <mod id>:<key>=<value>` and `--settings <file.toml>` (a file of this form), then `LONGSHOT_SET` (the same
entries, `,` between them; `longshot-builder play --set` sets it), then this file, then the Quality preset's rows, then
the defaults. The run's layers are never written, and their rows show locked, "Set by the command line"; the host and
the renderer read the settings from the game (`game_settings`, `game_setting_line`), never from the file.

## Launcher-managed installations

Steam starts the builder in the chosen installation with `play --profile <id>`: a launcher's profile id, `default` or
`p-` and 8 lowercase hex digits. The launcher writes `launcher-instance.json` beside that executable. Format 1 records
the absolute `profiles` and `cache` directories and the installation’s `upscalers` array. `--profile <id>` (on `play`,
`build`, `verify`, `doctor`, `info` and `mod`) reads these on every start and resolves the id to `<profiles>/<id>`,
which must hold a `profile.json`. The profile directory supplies the game source, saves and player settings.
`--profile` also takes a profile directory, which reads no `launcher-instance.json`: its `cache` and `upscalers` are a
launcher id's alone. Either way, an installed version's `version.json` selects its upscalers ([play](build.md#play)).
