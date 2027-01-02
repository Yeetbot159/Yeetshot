# Developing

The daily loop: build a change quickly, run it against `main`, check it, measure it, profile it, and take it from a
claim to a merged pull request. Each section says what to run; the reference pages say how the parts work. The rules a
change must meet are in [standards](standards.md).

Everything you build or record from the game stays on your PC: bases, packs, runtimes, run folders, profiles, frame
dumps ([the rule with no exceptions](../../CONTRIBUTING.md#the-rule-with-no-exceptions)). Log lines and screenshots are
fine.

## Build quickly

| Build | How | Use it for |
|---|---|---|
| Against a base | `dev.py rt` ([below](#test-a-change-against-a-base)) | Any change you want to run in the game |
| Renderer only | `dev.py vk` | A change under `gpu/vk/` that the game isn't built from |
| Again, in place | `longshot-builder dev build --game <file.nup> --out <game folder>` again | Your own game folder after a change: only the units and files the change touched compile |
| Fast | `dev.py game --quick`, or `RX_HOT_OPT=O1` | Checking that something works: a start, a menu, a log, a screenshot |
| Default | `mise run build -- <longshot-builder args>`, `dev.py game`, `longshot-builder build` | Anything you measure, and every release |

`dev.py vk` is `longshot-builder dev compile --only renderer`; `mise run build-dev` is `longshot-builder dev compile` alone, over a
work folder already lifted.

**Never measure a fast build.** It compiles the hot code at `-O1`: no fps, frame times, build times or profiles from it.
`dev.py` is `scripts/dev.py`: run it with `python -I scripts/dev.py ...` (`mise run dev -- ...` is the same).
`dev.py --help` lists its commands. `longshot-builder` is `target/release/longshot-builder` once built (`cargo build
--release -p longshot-builder`); its commands and options are in [the build](reference/build.md).

### What is kept between builds

- **The work folder**, one per game folder (the cache's `work/`, or `dev build --work`): the read stage's files, the lift's
  gen/ and the compile's objects, so the next build of that folder lifts and compiles only what changed. It stays until
  you delete it.
- **The stores**, shared by every work folder: the object store (objects by key) and the lifts' store (whole lifts
  by key), kept by their last use within the cache's budget ([the build](reference/build.md#the-caches-budget)). Under `dev.py` they are your development folder's `store/` ([where dev data
  lives](reference/build.md#where-dev-data-lives)); otherwise `dev build --store`, `LONGSHOT_STORE`, or the cache's `store/`. A
  work folder's objects are hard links to the store's, so keep the store on the drive your builds are on.

### What builds again

Each stage is cached by exactly what makes it, and no key holds a path, the builder's version or a build-wide option
([what builds again](reference/build.md#what-builds-again), [the caches](reference/builder.md#the-lifts-cache)):

- **An object** is keyed by its compiler, flags, source and the headers it read, so a header edit compiles only the
  files that include it. `host/version.c` and `gpu/vk/vk_version.cpp` carry the version and a fingerprint of `host/`,
  `gpu/` and `builder/crates/`, so they compile again whenever any of those changes.
- **The lift** keeps every unit whose functions' keys are unchanged. A hook site, a patch or an ExeFS patch lifts the
  units of the functions it changes; a change to the lifter lifts every unit, and only the units whose text changed
  are written, so only those compile.
- **A link** is skipped when nothing it reads changed.
- **The assets** are kept while their inputs match.
- **The shader preparation** has real work again when the shader translator's stamp changes: any code change (not
  comments or whitespace) to `gpu/vk/eden`, `gpu/vk/sirit`, `gpu/vk/compat`, `vk_shader.cpp`, `vk_bank.cpp` or
  `vk_state.h` makes every player translate every program at their next start
  ([switches](reference/switches.md#adding-or-removing-a-switch)).

Build switches, the compile levels and the compiler memory gate: [the build](reference/build.md).

## Test a change against a base

A full build of a new game folder takes a while, much of it the shader preparation
([build times](reference/build.md#build-times)). A **base** is `main` built once; a **runtime** is a game folder to run,
this checkout built over the base by `longshot-builder dev runtime` ([a runtime for
development](reference/build.md#a-runtime-for-development-dev-runtime)): the builder is incremental by content (its
object, Rust and lift stores, shared by every checkout and agent on the PC), so only what the change reaches compiles;
every file the runtime has with the base's bytes is a hard link of the base's, so a runtime costs the disk only what
the change made; its shader caches are copy-on-write clones of the base's and of the builder's shared shader cache, so it
prepares only when neither has caches for its shader translator. `dev.py` keeps one shared base per commit of `main` and
puts each step through the [job queue](#share-a-pc-the-job-queue):

```sh
python -I scripts/dev.py base             # the shared base where this checkout left main (built once per commit)
python -I scripts/dev.py rt               # build-linux/rt-<checkout>/: this checkout over the nearest base (build-windows\ on Windows)
python -I scripts/dev.py rt --empty       # build-linux/rt-base/: the base alone, the other half of an A/B
python -I scripts/dev.py smoke            # does it start and play? one headless run of rt-<checkout> ([below](#a-smoke-run))
python -I scripts/dev.py bases            # the bases and when each was last used
```

| `dev.py` | What it does |
|---|---|
| `base [REV]` | Build `REV`'s base (default: where this checkout left `main`) unless someone has: one per commit, in the development folder's `bases/`. Agree with the PC's other users before anyone builds a newer one |
| `rt [--empty \| --re]` | This checkout's runtime: `dev runtime build-linux/rt-<checkout> --base <base>/game`, built in this checkout's own work folder (`work/<checkout>` in the development folder, seeded once from the base's as copy-on-write clones), refreshed in place every time: its caches, logs, saves and settings stay. Two jobs under the base's lock: the build (`build` mode, `--no-prepare-shaders`), then `dev runtime --prepare-only` (`shared` mode: the GPU), which prepares only when the caches it took are not this translator's. `--empty`: a copy of the base, every build file hard-linked, one `shared` job. `--re`: `build-linux/rt-<checkout>-re`, the [reverse-engineering](reference/reverse-engineering.md) build (the trace's counters, `--guest-profile generate`, and the write-watch, `LONGSHOT_WATCH_STORES=1`) in a work folder of its own (`work/<checkout>-re`), never measured |
| `builder [--tree T] -- ARGS` | This checkout's `longshot-builder` (or T's) with `ARGS`, the tree as its `--root`, the PC's stores as its `--store` and the tree's own work folder, a build as a job of the queue (`mise run build` and `build-dev` are this) |
| `bases` | The shared bases and when each was last used |
| `game [--quick \| --timing] [--fsr]` | A whole game folder, `build-linux/game/` (`--quick`: `-O1` hot code; `--timing`: a measured build) |
| `vk` | The renderer alone (`longshot-builder dev compile --only renderer`), its exports checked |
| `env` | The build environment as shell lines, for a build of your own |
| `disk [--prune]` | What the development data uses on the disk, and what is safe to remove ([below](#disk-what-uses-it-and-what-goes)) |
| `update ...` | A game folder of yours kept on main ([below](#keep-a-game-on-main)) |

- **Working on a system mod** (`game/mods/`: the Insert menu is one), start the game with
  `HOS_SYSTEM_MODS_DIR=<checkout>/game/mods`: it runs those mods from your sources and reloads one when you save it, with
  no rebuild or restart ([working on a system mod](../modding/system-mods.md#working-on-a-system-mod-hos_system_mods_dir)).
- A checkout far past its base builds much of what lies between: `dev.py rt` says when.
- A base built from a .nup has no `romfs` folder: it and its runtimes read the romfs from the .nup through
  `longshot_romfs.idx`, so keep the .nup where it is while you use them (`nup_moved` otherwise).
- Upscalers: the base's (DLSS when an NGX SDK is found, FSR 4 with `"fsr"` in `dev_build.json`); a runtime is built with
  its base's, so build a new base to change them.
- **For numbers**, compare the change's runtime with `rt --empty`'s: same base, same caches, one difference. `dev.py ab`
  does it all ([measure a change](#measure-a-change)).

`dev.py packs` is the same on a base folder you name, without the queue: what `dev.py base` runs inside its job, and
what the Test Farm runs. Its JSON (`base.json`, `pack.json`, a runtime's `dev_packs.json`) is for the Test Farm:

```sh
python -I scripts/dev.py packs base ../base-main --game <file.nup> [--tree <checkout>] [--seed <older game folder>] [--upscaler dlss,fsr4]
python -I scripts/dev.py packs pack ../base-main my-fix [--tree <the change's checkout>] [--own-work]
python -I scripts/dev.py packs rt   ../base-main ../rt-main                   # no pack: main, the other side of an A/B
python -I scripts/dev.py packs rt   ../base-main ../rt-my-fix my-fix
python -I scripts/dev.py packs warm ../base-main --run "<command that plays {runtime}>"
```

- A pack is a game folder of its own, `<base>/packs/<name>/game`, built in the base's `pack-work` (`--own-work`: its own
  `pack-work.d/<name>/work`), its files the base has hard-linked; `rt` copies it (or the base) into a runtime.
- `--seed` copies an older game folder's shader caches into a new base first, so the preparation redoes only what changed
  (it always runs over seeded caches: their translator is not known until it has).
- `warm` plays a runtime of the base and gives the caches it grew back to the base and to the PC's shared shader cache
  (`dev runtime --give-back`), so no later runtime compiles pipelines for those scenes again.
- `dev.py packs --json <subcommand> ...` (or `LONGSHOT_BUILD_JSON=1`) runs longshot-builder with `--output json`: its
  [events](reference/build-events.md) are stdout as it wrote them; everything else goes to stderr. Without it, dev.py
  runs longshot-builder with `--output text`: never a window or a message box ([output](reference/build.md#output)).
- Upscalers with no `--upscaler`: the ones the environment names (as the Test Farm sets them): `LONGSHOT_NGX_SDK` (DLSS),
  `LONGSHOT_FSR=1` (FSR 4, with `LONGSHOT_FFX_SDK`: AMD's license accepted), `LONGSHOT_XESS_SDK` (XeSS, Intel's license
  accepted) ([upscalers](reference/upscalers.md)).
- One job at a time per base: `base`, `pack`, `rt` and `warm` hold `<dir>/dev_packs.busy` (`dev.py base` and `rt` wait
  for the base's lock instead).

### A smoke run

`dev.py smoke [--runtime DIR] [--save NAME] [--frames N] [--window]` is the check every change the game runs gets before
its pull request: one game run as a `shared` job of the queue, headless, from a repository save (`kokiri-start`) with
the title skipped. It waits until the game is in play, lets it present `--frames` frames (900), opens the Insert menu,
takes a screenshot and quits, then says PASS, or FAIL with why: no play, not playing or stalled after the frames, no menu
or a menu without its page, a `FATAL:` line, an unhandled exception or a system mod that did not start in the log. The
replies, `menu.png` and the log are in the development folder's `runs/smoke/<time>-<runtime>/`. Exit status 0 PASS, 1
FAIL, 2 the game did not start.

### Disk: what uses it and what goes

One set of stores per PC serves every checkout and agent: the object store, the game's Rust by key, the lifts (`store/`),
the builder's cache with its shared shader cache (`builder-cache/`), the compiler cache (`sccache/`). Runtimes
hard-link what they share with their base and clone their caches, so they cost only their change. What still grows is
one folder per checkout: its cargo target folders, its work folder, its runtimes.

`dev.py disk` lists each of them with its size and last use, the total and the free space (`--btrfs`: also each
folder's exclusive bytes, `btrfs filesystem du`, slow on a big store; without it a hard-linked file counts once).
`dev.py disk --prune [--older-than DAYS]` says what is safe to remove and why, and `--yes` removes it (refused while the
job queue has a job); nothing else is ever touched, and nothing outside the development folder and the checkouts'
`build-linux/` (`build-windows\`):

- what older tools left (`builder/`, `stores/`, the old `~/.cache` places: those it names for you to delete);
- the target and work folders of a checkout that is gone (idle a day: a checkout is looked for beside this one);
- a base not used for `--older-than` days (14) that is not the newest, that no runtime names and that no job holds;
- a checkout's runtime, work or target folder not used for `--older-than` days and that no process has open, runs
  from or works in: never a warm runtime someone is using (where it can't see other processes, as in a sandbox, it
  lists none of these);
- never a store: `--yes` runs the builder's own `dev storage --prune`, which keeps them within the cache's budget.

## Keep a game on main

To play or test what `main` has right now, without waiting for Nightly, keep a game folder of your own on its newest
commit:

```
python -I scripts/dev.py update --game <folder>     # once: names the folder (remembered), and builds it
python -I scripts/dev.py update                     # later: builds again only when main moved
python -I scripts/dev.py update --pick 1874,1880    # your folder's commit plus only those merged pull requests
python -I scripts/dev.py update --with 1913,1925    # open pull requests merged on top, to try them before they land
python -I scripts/dev.py update --logs              # its logs, crash records and settings in one zip, for a report
python -I scripts/dev.py update --gui               # all of it in a window: merged and open PRs to tick, searchable
```

- **What it builds:** main's newest commit, from a worktree of its own (`update/tree` in your development folder): your
  checkouts and branches are not touched. The build runs with that commit's own `dev.py`, in the player's build
  environment, through the [job queue](#share-a-pc-the-job-queue), sharing the stores
  ([what is kept between builds](#what-is-kept-between-builds)): only the units and files the new commits changed
  compile.
- **The game files:** a folder with a `longshot_build.json` is built again from the .nup it names
  (`longshot-builder dev build`, with the record's game and upscalers); any other folder is built from the game `dev.py` finds (`LONGSHOT_DEV_GAME`, else
  `"game"` in `dev_build.json`, below).
- **What it keeps:** saves, mods, `longshot_options.ini` and `longshot_env.txt`, as a launcher update does. Before each
  build it backs up the folder's build files into `update/backups/` (the last three); a failed or stopped build is put
  back. `--rollback` puts the last backup back.
- **Picking:** `--pick` (or unticking pull requests in the window) builds the folder's commit with only the picked
  pull requests merged since, cherry-picked in their order. One that needs a pull request you left out is refused and
  named; pick that too, or update to everything.
- **Open pull requests:** `--with` (or ticking them in the window) merges each one's head onto the build, after the
  main commit or your picks; one that conflicts is refused and named before your folder is touched. The list comes from
  the forge without signing in. An update without `--with` leaves out the open ones your build had, and says so.
- **Logs:** `--logs` zips `logs/`, `bug-reports/` (never `bug-reports/local-only/`: its minidumps hold game and private
  data), the settings files and the last build's log into `update/logs/`. Logs can name your user folder: read them
  before you share them.
- **Other options:** `--check` says what's new since the folder's build and builds nothing; `--force` builds even when
  the folder is on the newest commit; `--remote` and `--branch` follow another remote or branch (remembered). Each
  update's new commits go into `update/history.md`. It refuses while the game in that folder is running.

## Share a PC: the job queue

On a PC that several people or agents share, every build and game run goes through `scripts/dev.py queue`. It runs each
job when it fits and keeps measurements apart from everything else. `dev.py base`, `rt`, `builder`, `game` and `vk` put
their own steps through it:

```sh
python -I scripts/dev.py queue run shots --mode shared --desc "menu font at 4K" -- <your run>
python -I scripts/dev.py queue run fps --mode timing --desc "RX_VK_ASYNC=0, Hyrule Field" -- <your measurement>
python -I scripts/dev.py queue status           # who plays, what runs, what waits and why
python -I scripts/dev.py queue history          # the last jobs, and how busy the PC was while a timed one measured
python -I scripts/dev.py queue cancel <name>   # the job and every process it started: a game it started too
```

`--desc` says in a few words what a game run tests: it shows under the version in the menu (F1) and on the start-up
screen, so a screenshot or a stream says which change it is (default: the job's name). `--set <mod id>:<key>=<value>`
(repeatable) and `--settings <file.toml>` (a file of `settings.toml`'s form) set the game's settings for the job's runs
alone: they join `LONGSHOT_SET`, after the environment's entries, so they win (`longshot --list-settings` names every
setting).

| Mode | For | Runs beside |
|---|---|---|
| `build` | `longshot-builder`, `dev.py rt`'s build, `dev.py packs base` / `pack`, the test suites (`mise run test`, `tests/run_all.py`) and any compile-and-run check | 2 at once; never a timed run |
| `light` | Small game-free work: a copy, one quick check, `dev.py vk` | 4 at once; never a timed run |
| `shared` | A game run that is not a number: screenshots, logs, checks; `dev.py rt`'s shader preparation | 3 at once, each with its own game and data folder (1 with `LONGSHOT_QUEUE_ONE_GAME`) |
| `gpu` | The game alone on the GPU, not a measurement | Builds |
| `timing` | fps, frame times, hitches | Nothing heavy; own CPUs; memory not swapped; not while you play |
| `timing-cpu` | A measured build | GPU runs on the other CPUs |
| `profile` | A profile recorded in the game | As `timing` |

Every job gets the queue's own NVIDIA shader cache, `queue/nvcache/` in the development folder (`LONGSHOT_QUEUE_NV_CACHE`;
a `__GL_SHADER_DISK_CACHE_PATH` you set is kept). NVIDIA files its cache by the program's name alone, so without it a
build's shader preparation and the queue's runs would fill and evict the cache of the game you play on this PC.
The queue-managed cache allows NVIDIA's cleanup and defaults to a 10 GiB limit (`__GL_SHADER_DISK_CACHE_SIZE` can
override it). If its folder cannot be created, the job stops instead of using the player's cache. On Windows a game run
the sandbox confines (a mode with a GPU share, `HOS_SANDBOX` on or `strict`) gets none: NVIDIA's Windows driver keeps its cache
in that folder too, and none at all in one it cannot open, which the game's AppContainer cannot. It keeps its cache in
the container's own folder instead (`%LOCALAPPDATA%\Packages\longshot.game\AC\NVIDIA\GLCache`), which is also the one
your sandboxed game uses.

- **A PC that can run one game at a time** sets `"LONGSHOT_QUEUE_ONE_GAME": "1"` in `config/job_queue.json` in the
  development folder. Then one job with the game (`shared`, `gpu`, `timing`, `profile`) runs at a time, and it also waits
  for a game no job started: the one you play, or one an ended job left. Builds still run beside it. Off by default.
- **Measure with `timing`, run everything else with `shared`.** Keep each GPU job short: a long batch holds the queue.
- **A timed run says when the PC was busy.** While it measures, the queue samples every 2 s what the run's own processes
  stalled on (CPU, memory and disk: its job's systemd scope, the whole PC's without one), the other CPUs' use, builds
  outside the queue and jobs beside it.
  The PC swapping is recorded but no noise by itself: a game holding 18 GB swaps the rest of a 32 GB PC out. A run past any
  limit (`NOISY` in `scripts/devtools/jobqueue.py`) is marked NOISY in `dev.py queue history`, and `dev.py ab` adds a
  **Noisy:** line naming it, judged on its measured stretch only (`--noise FILE` gives a caller the samples). Run a noisy
  run again; its numbers are not the change's.
- **Nothing on a RAM file system.** Builds, game folders, work folders and test output go on a disk, never in `/tmp` or
  another tmpfs. The queue moves a job's `TMPDIR` off tmpfs, and `dev.py`'s builds refuse such a folder.
- **One base per commit of main**, shared in your development folder's `bases/` ([where dev data
  lives](reference/build.md#where-dev-data-lives)). Agents sharing a PC agree before moving it.
- `dev.py`'s builds take the game from `LONGSHOT_DEV_GAME`, else `"game"` in `config/dev_build.json` in the
  development folder, else the newest .nup up to two folders under `~/Games`; a dump folder with `romfs/` and
  `exefs/` works too. They build with the checkout's own `longshot-builder` (compiled into the development folder's
  `cargo/`; `LONGSHOT_CARGO` names the cargo, `LONGSHOT_BUILD` a ready-made `longshot-builder`), pass it `--root <tree>
  --store <dev folder>/store` (`LONGSHOT_STORE` moves it), and take `tools.lock`'s build tools; a variable you set
  yourself, such as `LONGSHOT_HEADERS`, wins. DLSS goes in when an NGX SDK is found, FSR 4 with `--fsr`. The queue's settings
  are `config/job_queue.json`.

### Spend less of the queue

| What | How | Saves |
|---|---|---|
| One set of stores | Every checkout's builds share the development folder's `store/` (objects, the game's Rust by key, the lifts) and the builder's shared shader cache (`builder-cache/shaders/<translator stamp>/<drivers>/`): a runtime seeds its caches from its base and from it, and a preparation writes back into it | A runtime builds and prepares only what no one on the PC did yet |
| One compiler cache | With `sccache` installed, `dev.py`'s cargo (`longshot-builder`'s compile, the game's Rust in a build) uses it (`sccache/`). Each checkout keeps its own target folder under `cargo/`. `LONGSHOT_SCCACHE=0` turns it off | Another checkout compiles only its own crates |
| Warm cargo in build jobs | A `dev.py queue run --mode build` job's cargo gets its checkout's own target folder, `target-shared/<checkout>-<hash>/` in the development folder (`LONGSHOT_CARGO_TARGET_ROOT` moves the root), every profile side by side, and the PC's `sccache`, unless the job's environment sets `CARGO_TARGET_DIR` or `RUSTC_WRAPPER` (`scripts/devtools/cargoenv.py`). cargo's lock on the folder makes two jobs of one checkout at once safe; they wait for each other | Each job of a checkout starts from its last build |
| Several scenarios a start | `python -I scripts/scenarios.py <game folder> a.json b.json ...` ([below](#several-scenarios-in-one-start)) | One start per save, not per check |
| Runs side by side | Only the real game goes under gamescope: a windowed run of a built game folder's `longshot-game` executable, inside a `--mode shared` job, plays under `gamescope --backend headless`, on no desktop, so the queue's shared slots run 2 or 3 at once. A fake game, a test harness's process or a headless run never does, whatever its environment, and neither does a run in `timing`, `timing-cpu` or `profile`. Without gamescope, or when gamescope exits or shows no present within `LONGSHOT_GAMESCOPE_TIMEOUT` seconds (60), the run starts again windowed, with one `longshot_bridge:` line in its log saying why. Only the run under gamescope gets SDL on X11 and no desktop Wayland socket (the bridge sets both; a caller sets neither): the windowed restart starts in the caller's environment as it came. gamescope headless does not present with NVIDIA's Linux driver (seen on an RTX 3090: the game's `vkCreateComputePipelines` returns -13 under it), so runs on such a PC always fall back to windowed after the wait. `LONGSHOT_GAMESCOPE=0` turns it off (your job's runs then play windowed as before), `=1` asks for it outside a job; `LONGSHOT_GAMESCOPE_SIZE=1280x720` | No waiting on the GPU for runs that are not numbers |
| Fail fast | A launch's wait ends at a `FATAL:` line or an unhandled exception in the log. `dev.py game-tests` stops at a mod under test that did not start, and 20 s after its tests decide. `scenarios.py` stops a session at a fault | Minutes for each broken run |
| Checks off the game | A check of a mod's logic, rows, settings or UI goes in its `test/` folder for the builder's `mod test` (the fake game, no queue). Game runs are for pictures, timing and the real game's state | A queue job per check |

A wrong shader cache costs time, never correctness: the game checks each file's stamp (the program cache's format and
translator, the pipeline cache's `pcache_stamp.h` and the driver's header) and prepares again. Never share one cargo
target folder across checkouts. Cargo keys a path crate by its place in its workspace, so one checkout's build is
called fresh while another's edits go unseen.

## Run the checks

The game-free checks need no dump:

```sh
mise run test                                   # every check, --strict (a missing tool fails instead of skipping)
python -I -B tests/run_all.py ub_               # only the checks whose path contains "ub_"
mise run test-changed                           # only the crates and checks your change reaches, one queue job (dev.py test-changed)
mise run lint                                   # pre-commit and ruff on what the branch changed, and actionlint
mise run test --container                       # Linux: the same in a container with CI's tools (Podman or Docker)
mise run ci                                     # what CI checks: the pinned test tools, every check and the website
```

A check whose tool this PC lacks (clang, spirv-val, glslang, a sanitizer) fails in `mise run test`. Install the tool,
or use `--container`: `scripts/linux/checks.sh` builds an image with the tools and versions of CI's job (Ubuntu 24.04,
~3 GB, once) and runs the checks in it as your user, with no network and only the checkout to write.
With `--container`, a `--junit` report must be inside the checkout; relative paths are resolved from the directory
where you invoked the command. Other destinations are rejected before the image is built.

`tests/run_all.py` runs every `tests/test_*.py` in its own process, the C++ unit tests under
`gpu/vk/tests` and a byte-compile of every tracked Python file. It keeps going after a failure and ends with a table and
every failure's output. `mise run test-changed` (`dev.py test-changed [--base REV] [--dry-run]`) runs, as one build job
of the queue, `cargo test -p` of every crate a file changed since `REV` (default: where the checkout left `main`, the
working copy included) lies in and of every workspace crate that depends on one of those, and the Python checks
`run_all.py --changed` picks for those files. A change to the workspace's `Cargo.toml` or `Cargo.lock` tests every
crate. It is a quick check while you work, never the whole suite's stand-in. Ruff (`ruff.toml`: pyflakes and a few error rules, 120 columns, no formatting) runs from
`mise run lint` on the Python files a branch changes. Its docstring has every option: `--exact`, `--changed [BASE]` (default: the Longshot remote's
`main`, else `origin/main`), `--strict`, `--no-skip` (also the checks a test skips on this OS), `--list`. **A skip is not a pass**: read the table. C++ checks
compile with `-Werror`; when you change C++ that a check compiles, run them with both compilers (`CXX=g++ ...`, then
`CXX=clang++ ...`). Before a pull request, run the whole suite.

The checks' compiles are cached by what they compile (the preprocessed source, the flags, the compiler), in one folder
every clone and worktree on the PC shares, so a second run, or a run in another worktree, compiles only what changed;
the run's last lines count the hits. `LONGSHOT_CHECK_CACHE=<dir>` moves the cache, and `LONGSHOT_CHECK_CACHE=0` turns
it off (`tests/check_cache.py` says what it keys on and what it leaves alone).

`tests/run_vulkan_fixtures.py` runs write-back, copy and aspect/crop cases on Mesa's software Vulkan driver (lavapipe)
with validation. It needs the loader, headers, `vulkaninfo`, lavapipe and the validation layer, and is CPU Vulkan, not
a GPU or a game run:

```sh
VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json \
  python3 -I -B tests/run_vulkan_fixtures.py --cxx g++ --headers /usr/include --device llvmpipe
```

The lifter's semantics are checked without the game, every instruction form against Unicorn
(`tests/test_lifter_semantics.py`, [the builder](reference/builder.md#building-and-checking-the-builder)). Checks that
need your dump read your work folder, on your PC only:

| Command | What it checks |
|---|---|
| `longshot-builder dev lift --work <dir> --repo <checkout> --exefs <dir>/exefs` | The whole lift: it stops on any hook site that does not resolve or edit it cannot write; an instruction the semantics do not cover becomes a trap where it is, and the log counts them ("instructions lowering does not do") |
| `longshot-builder dev discover --image <dir>/image` | Discovery alone: the functions, tables and stubs it finds, and its time |
| `longshot-builder dev sites --image <dir>/image --tables game` | The hook sites placed over the image's discovery, without a lift |
| `python -I scripts/lower_test.py <folder>` | Shader programs that failed to translate (from `RX_VK_DUMP_FAILED`): a renderer tool, not the build's |

The parity gates 3 to 5 (behaviour, saves, nothing started), which a refactor of how Longshot changes the game's code
must pass, need two games: `python -I scripts/parity_gates.py ab --a main=<game> --b branch=<game>`
([parity gates](reference/parity-gates.md)). Linux; every run through the job queue.

### Write a check

A fix comes with a game-free test that fails on `main` for the bug's reason ([standards](standards.md#fixes-and-checks);
the order of the work is the [fix-with-test skill](../../.claude/skills/fix-with-test/SKILL.md)).

- Name it `tests/test_<topic>.py` (a check of the builder's own code is a Rust test in its crate), standard library only where it can be (declare any package in
  `RUN_ALL_MODULES`), with a docstring that says what it
  checks and how to run it. `tests/run_all.py` picks it up.
- Declare what it needs as plain literals at the top level, after the docstring and imports; the runner reads them
  without importing the test:

  ```python
  RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]   # {cc}, {cxx}, {clang}, {vulkan_headers},
                                                                        # {spirv_headers}, {spirv_val}, {glslang},
                                                                        # {dav1d}, {cargo}, {llvm_mc}
  RUN_ALL_MODULES = ["zstandard"]                                       # packages it imports
  RUN_ALL_SKIP = {"windows": "POSIX signals: the Linux guard"}          # OS -> why it can't run there
  RUN_ALL_ALONE = True                                                  # it measures time or CPU: run alone after the others
  RUN_ALL_TIMEOUT = 1800                                                # seconds it may take (default 600; --timeout wins)
  ```

- **Cut from the real source** with `tests/srccut.py`, and compile or run the cut with stand-ins. Never paste a copy of
  the source into the test: it has to fail when the source goes back. Start from a check that already reads the same
  file (`git grep -l <file> tests`).

  ```python
  sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the test's folder off the path)
  from srccut import block, between
  body = block(text, "static int started_by_builder(")        # the marker to the brace that closes it
  part = between(text, "// begin", "// end")                  # start up to, not including, end
  ```

- **A hook site's callback** is run behind the hook as the lift lowers it: `tests/sitehooks.py`'s `line(x)` in the
  fixture, its `objects()` linked, `RUN_ALL_ARGS = ["--cc", "{clang}", "--cargo", "{cargo}"]`; the site itself from
  `tests/sitecheck.py` (`site()`, `slot()`). `tests/test_mouse_native.py` is one to start from.
  Host code that must know which guest call reached it is a site with a C callback, not an HLE that compares `x30`
  ([the present's sites](reference/hooks.md#the-present-and-the-output-preview)); `tests/test_present_sites.py` cuts
  such callbacks out of the host's C and runs them.
- **Check the behaviour**, not the text of the new line: what the function returns, writes or calls. A fix behind a
  switch is tested both ways. Keep it to seconds, on Linux and Windows where it can run.

## Run the game for a test

Build the change [against a base](#test-a-change-against-a-base) and run its runtime folder; on a shared PC through
the queue (`--mode shared`, or `--mode timing` for numbers). Ways to drive a run:

- **The control bridge** (`HOS_CONTROL`, `scripts/longshot_ctl.py`): timed inputs, waits, screenshots, menu settings,
  status and quit, from a script or an agent. Prefer it for anything automated: [control bridge](reference/control-bridge.md).
  `longshot_ctl.py launch <game folder> --profile test --repo-save <name>` starts a headless run from one of the
  repository's scrubbed saves ([saves](reference/saves.md#saves-in-the-repository)).
- **A mod's own tests** (its `test/` folder, or every mod of a folder of mods): `dev.py game-tests <mod folder>` runs
  them in the game's test mode, headless from a repository save (`--save`, default `kokiri-start`) in the runtime
  (`--runtime`, default `rt-<checkout>` else `rt-base`), as one job of the queue in shared mode, and prints the results
  (`--json` for the results' JSON; `--dry-run` for the plan). The builder's `mod test` runs the same files over a fake
  game, with no game run.
  Each run's reports, the game's log and its user folder are in the development folder's `runs/game-tests/`. The
  builder's sandbox reads the folder `HOS_MOD_TESTS` names (the mod, or the folder of mods), so pass the target alone:
  no `LONGSHOT_DEV_MODS` ([sandbox](reference/sandbox.md)).
- **Switches** in the environment, or in a test's own file named by `HOS_ENV_FILE` (read by the builder for its own
  switches too, [switches](reference/switches.md#how-the-game-gets-them)), with its settings in its own
  profile's `settings/settings.ini` (the control bridge makes one per run: `longshot_ctl.py launch --options FILE`), so the
  player's files stay as they are. The game takes its settings, saves and start slot from a profile alone
  ([profiles](reference/profiles.md#playing-a-profile-longshot_profile)): a run of your own plays one of its own. The switches for test runs (headless, window size, build
  name, fixed time, no sound) are in [switches](reference/switches.md#switches-for-test-runs).

Screenshots and dumps reach gigabytes: look at them on your PC, then delete them.

### Run your own in-game checks

`dev.py check --checks <folder>` runs check groups you keep outside the repository (what to play and what to look for
in your change) on this checkout's newest build, building no more than the change needs and launching the game as few
times as it can. Run it in the background: every build and launch is a job of the [queue](#share-a-pc-the-job-queue).

```sh
python -I scripts/dev.py check --checks ~/my-checks                 # the changed groups (a normal run)
python -I scripts/dev.py check --checks ~/my-checks --milestone     # every group: before a push or a pull request
python -I scripts/dev.py check --checks ~/my-checks --only-failed   # the groups that did not pass last time
python -I scripts/dev.py check --checks ~/my-checks boot settings   # those two
python -I scripts/dev.py check --checks ~/my-checks --jobs 1       # one game launch at a time
python -I scripts/dev.py check --checks ~/my-checks --dry-run       # what it would build and launch
python -I scripts/dev.py check --checks ~/my-checks --status        # the last build and each group's last result
```

A normal run runs the changed groups: each that failed or never ran, and each that passed whose inputs changed since
the revision it passed at. A group's inputs are its `"paths"` (regexes of repository paths, such as
`"^game/mods/menu/"`), else any file a build reads. `--milestone` runs every group, whatever changed: the run that
counts before a push. Named groups run as named.

What changed since the last build that passed (`jj diff --name-only` from it, the working copy included) decides the
build (`--build` overrides it):

| Change | Build |
|---|---|
| Nothing a build reads (docs, checks, developer tools) | none: the last build |
| Only TypeScript system mods: `game/mods/<m>/src/**` and `mod.toml` of a mod with no `Cargo.toml`, with no `abi`, `api`, `hooks`, `sites`, `permissions`, `id`, `runtime` or `system` change in its `mod.json` (compared parsed) | none: the last build, with `HOS_SYSTEM_MODS_DIR` set to a copy of the checkout's `game/mods` |
| The lifter's or the builder's crates, the hook sites (`game/sites/`, `site-table`, `game-sites`, any `sites.toml`), `gen/`, a `Cargo.lock` | a whole build into the check's own game folder, its shaders prepared from the PC's shared cache |
| Anything else | `dev.py rt`: this checkout's runtime over the PC's shared base, in its own warm work folder |

The first launch starts alone until its game has written its caches (the driver's pipelines a first boot makes
again: minutes), which go into the build for the other launches (`"warm_up": false` turns it off). At most `--jobs`
launches (3; 4 is fine when the PC has the memory: `--jobs 4`) run at once, and each is queued only once the checks file's `gate` passes and the PC
has its memory free: the launch's `"mem_gb"` in `checks.json` (2 GB when it names none) and 2 GB more, said while it
waits. A game of check runs takes 2 to 4 GB; three beside a build can leave the PC short.

It never moves the shared base (agree with the PC's other users before anyone builds a newer one). The groups that
name the same launch share one game launch and one job in shared mode; the launches run side by side as the queue's
shared slots allow. A crash in a group fails that group; the launch starts again with the groups after it. Each
launch plays its own copy of the build, and the caches it grew go back into the check's build for the next run. The
state (the last build and each group's last result, with the revision it ran at) and each run's folders are in the
development folder's `checks/<name>--<checkout>/`, never in the checkout.

The checks folder holds `checks.json` (or name a file of your own); the full format is in
`scripts/devtools/checks.py`:

```json
{
  "name": "mine",
  "driver": ["python3", "-I", "{checks}/drv.py", "{batch}"],
  "launches": {"menu": {"setup": ["sh", "{checks}/mic.sh", "start", "{out}/mic"], "teardown": ["sh", "{checks}/mic.sh", "stop", "{out}/mic"]}},
  "groups": {
    "boot": {"launch": "menu", "steps": ["python3", "-I", "{checks}/gen.py", "boot", "{batch}", "{tree}"],
             "judge": ["python3", "-I", "{checks}/chk.py", "boot", "{group_out}", "{batch}"]},
    "keys": {"run": ["sh", "{checks}/keys.sh", "{game}", "{tree}", "{group_out}"]}
  }
}
```

- A group gives `steps` (a command that writes its control-bridge steps, one JSON object a line, to `{steps}`) or
  `run` (a command that plays the game itself, in a launch of its own), and a `judge` that prints `PASS`, `FAIL` and
  `INFO` lines. It passes with a `PASS` and no `FAIL`.
- The `driver` plays a launch's steps, `{batch}/cmd.txt`: each group's steps behind an `{"op": "check", "name": ...}`
  line, an `{"op": "exit"}` at the end. It appends `{"check": <group>, "state": "start" | "done" | "crashed"}` lines to
  `$CHECK_PROGRESS` as it goes, which is how a crash is pinned on a group.
- A launch's `setup` prints `NAME=VALUE` lines that join its environment; its `teardown` runs whatever happened.
  `"gate"` is a command run before each job is queued until it exits 0, a memory check for instance.
- Placeholders: `{checks}`, `{tree}`, `{game}` (the launch's copy), `{builder}`, `{out}` (the launch's folder),
  `{batch}`, `{group}`, `{group_out}`, `{steps}`, `{run}`.
- `"settings"`: a settings file of `settings.toml`'s form (`["<mod id>"]` tables of settings), in the whole checks
  file, a launch or a group, for the games it starts: passed as `LONGSHOT_SET` entries, a launch's over the file's, a
  group's (for a `run` group's game: groups that share a launch share its game) over its launch's, and
  `dev.py check --set <mod id>:<key>=<value>` (repeatable) over them all. A check that needs a setting says so here,
  never in the player's profile.
- `"known_noise"`: regexes, in a group, a launch or the whole checks file. A judge's `FAIL` line one matches is said as
  `KNOWN` and fails nothing; a crash line too, so a launch-level failure of the environment (gamescope falling back to a
  window, a missing PipeWire) goes in its launch's list. Keep each to the exact text of a failure you have understood
  and recorded: a broad pattern hides real ones. `--status` and the summary count the known lines per group.

Launches are cheap when:
- **Groups share a game.** A driver that keeps a running game for a group whose start matches the last one (same
  switches, options and mods), the settings put back between groups, saves a start per group.
- **The shaders are prepared once.** Each launch plays a copy-on-write clone of the build with its prepared caches,
  and what it grew goes back for the next launch, so no launch prepares what another already did.
- **A launch's switches fit it.** A launch's `"env"` can make its games smaller where its shots need no full size
  (`HOS_WINDOW_SIZE=640x360`, the shots' `RX_VK_SHOT_W`/`RX_VK_SHOT_H`); keep the sizes a check judges.

### Several scenarios in one start

`scripts/scenarios.py <game folder> <scenario.json>... [--out DIR] [--window] [--wrapper JSON]` starts the game once
per save and runs, in that one session, every scenario that names the save, in the order given. A scenario is a JSON file
with these keys:

- `save`: a repository save;
- `teleport` and `age`: optional;
- `steps`: bridge requests, as sent;
- `expect_log`: regexes;
- `shot`: a screenshot.

The script's docstring has the format. A teleport moves Link but plays nothing on the way (a cutscene's flags, an
actor's memory), so a check that reads such state starts from a save made at that spot. A scenario must not rely on an
earlier one's changes. A failed step or expect fails its scenario. A fault, a mod that did not start or the game's end
stops the session, and the rest are reported as not run (`results.json`, exit 1). Put it through the queue as any game
run: `dev.py queue run scen --mode shared -- python -I scripts/scenarios.py ...`.

### Stopping a run

**Quitting is not saving.** No stop route asks the game to save. The close only lets a file being written and a save
being committed finish (up to 3 s each). Save in the game and wait first.

| Route | What happens |
|---|---|
| Control bridge `quit` | The renderer's close hooks run, the log is flushed, the process exits 0. The reply acknowledges the request: wait for the process to end |
| Closing the window | The same close hooks |
| Windows, windowless game: Ctrl+C / Ctrl+Break, `taskkill /PID` without `/F` | Close requested, no deadline |
| Windows: console close, logoff or shutdown | Close requested with a 4-second deadline; past it the process ends with code 124 |
| Linux, windowless game: SIGTERM / SIGINT | **No** close hooks. Use the bridge's `quit` |
| `taskkill /F`, SIGKILL | No close work at all |

Only `stop: close work done ...` in the log **and** an observed exit code 0 mean the close hooks finished.

### Read the log

The log is always `logs/longshot_log.txt` in the game folder (`diagnostics/logs/` in an installed build), whatever the
game was started from. When it was started with a stderr (a terminal, longshot-builder's `--output json` relay, the
launcher's shortcut), each log line goes there as well; a `--prepare-shaders` step writes no log of its own and keeps its
pipe.

- The first line is the version; the next names the run's random `run_id`, which its crash records repeat.
- `vk: switches set (n): ...` lists every switch the run set; the builder's `env: NAME is set, and is ...` lines name
  any `RX_` or `HOS_` name that is no switch (misspelt, removed, or from another build). `env: ... left out` says a
  line of `longshot_env.txt` was not applied.
- `vk: policy:` lines say what the renderer learned of the PC and which hardware rules apply
  ([device policy](reference/architecture.md#device-policy)).
- `vk: driver shader cache:` lines (Linux, `gpu/vk/driver_cache_env.h`) give the size of the driver's own shader cache,
  which folder this start uses and whether RADV forces VRS (which gives every pipeline another key). Each build of the
  noted or predicted pipelines records its environment in `cache/longshot_driver_env.txt` (the last 8); a start whose
  keys match none of them warns that every pipeline is compiled again. Read these first when a start from Steam
  compiles what the preparation built.
- A line is info unless tagged: `hos_log_at(HOS_LOG_TRACE, ...)` (`host/hos.h`) and `logf_at(log_trace, ...)`
  (`gpu/vk/vk_internal.h`) write `[trace]`, `[debug]`, `[warn]` or `[error]` after the thread's tag. Per-item lines a
  player can't act on are debug or trace. The file keeps every line.

What the renderer's frame and timing lines mean: [profiling](reference/profiling.md#reading-the-renderers-log-lines).

### Crash records

After a crash the builder that started the game (`longshot-builder play`) writes `bug-reports/pending/crash-<UTC
time>.txt` beside the log: version, time, exception or signal, thread, module offsets (the same numbers as the log's
`CRASH:` lines) and bounded host and guest backtraces, which it read from the crashing game while the game waited for
it. A run that ended neither cleanly nor through its crash handler (killed, out of memory) gets an
`unclean-<UTC time>.txt`. The newest 15 are kept. The builder then shows the
[crash window](reference/crash-window.md).

| Switch | What it does |
|---|---|
| `HOS_CRASH_TEST=start` or `<seconds>` | Crash on purpose at the start or after that many seconds (environment only) |
| `HOS_CRASH_MINIDUMP=1` | Windows: the builder also takes a minidump, in `bug-reports/local-only/`. It holds game and private data: **never share it** |

### Scripted input

| Switch | What it does |
|---|---|
| `HOS_INPUT_SCRIPT=<presses>` | Presses timed from the game's first controller read |
| `HOS_INPUT_LIVE=<file>` | A file the test appends lines of presses to, read every 30 ms. `!cheat <n>` sends a Cheats page action; `!synclog` logs the NVN syncs |
| `HOS_INPUT_FRAME_CLOCK=1` | The script's time runs at 60 game frames a second instead of the wall clock |
| `HOS_INPUT_EXCLUSIVE=1` | The script alone drives the game until 5 s after its last press |
| `HOS_INPUT_RECORD=<file>` | Records the input where it reaches the game, frame by frame: an [input recording](reference/input.md#input-recordings) (also the Insert menu's Debug tab, Record input) |
| `HOS_INPUT_PLAY=<file>` | Plays a recording back in place of the player's devices, the script and the bridge, and logs where the run first leaves it |
| `HOS_INPUT_SYNC=<n>` | With `HOS_INPUT_PLAY`: Link and the camera put back on the recording at every n-th update (1 by default; 0 never, the exact test) |
| `HOS_INPUT_SYNC_MAX=<m>` | Past this many metres (1) from the recording the replay has diverged: said once, nothing put back after it |
| `HOS_INPUT_ROUTE=1` | With `HOS_INPUT_RECORD`: a [route](reference/input.md#routes), no guest words or addresses; `HOS_INPUT_SAVE` names its save |
| `HOS_INPUT_FROM=boot` | A recording starts at the game's first controller read, not the frame after Link's first update |
| `RX_VK_MENU_SCRIPT=<s>:<key>,...` | Timed Insert-menu keys: `INS UP DOWN LEFT RIGHT ESC ENTER TABL TABR PADS PADE PADW PADN`, `TYPE:<text>`, and in a text field `HOME END BACK DEL`; the run counts as focused for the microphone test |
| `RX_VK_UI_PROMPTS=pad` or `keys` | The menu's button prompts for a pad or keys (screenshots) |

Presses are `<seconds>:<button>[+<button>...][/<ms>]`, comma-separated: `2:A,5.5:LUP/1500,9:ZL+R`. Buttons:
`A B X Y L R ZL ZR PLUS MINUS LS RS LEFT UP RIGHT DOWN`, and sticks at their edge `LUP LDOWN LLEFT LRIGHT RUP RDOWN
RLEFT RRIGHT`. `SPRINT` holds the Sprint control's key (it runs only with the Controls tab's Sprint row on); the game
never sees it as a button. `MX=<counts>` and `MY=<counts>` move the mouse that many counts a frame while held, for the
native mouse camera (`60:MX=40/1000` turns it for a second). A press is held 200 ms unless `/<ms>` says otherwise; names are case-sensitive. Scripted and bridge
presses count while the window is in the background; the game still has to be in a state that reads the controller.
Switches that name a file or press buttons are taken only from the environment or `HOS_ENV_FILE`, never from
`longshot_env.txt` ([switches](reference/switches.md#longshot_envtxt)).

### Replay a recording

The same input on every run, for a bug to show again, a fix to be checked against it, or a moving route to measure on:
an [input recording](reference/input.md#input-recordings). Every replay says how close it stayed in its log, so a run
that went another way is seen, not taken for a result.

1. **Record it once.** In the game: the Insert menu's Debug tab, Input recording, Record input; press it again to stop.
   The file is `recordings/<date>-<time>-<map>.jsonl` in the run's user folder. Over the bridge: `record` and `record
   action=stop` (its `path`). From the start: `HOS_INPUT_RECORD=<file>`. A recording to commit is a
   [route](reference/input.md#routes): `dev.py route record --save <name> --name <route>`. Record at the 60 cap with the
   Per frame step and `HOS_FIXED_TIME`, as a replay runs.
2. **Play it on the change**, through the queue (`--mode shared`), with
   `LONGSHOT_SET=system/gameplay:game_speed=0 HOS_FIXED_TIME=1767225600 HOS_FPS_MAX=60` as it was recorded:
   - **a recording made in the game** (the menu or the bridge's `record`): in a running game, the bridge's `play
     path=<file>` or the Debug tab's Play recording page. Link is taken to the recording's age and map and put at its
     start first, so it plays from wherever the game is. Wait on `status`'s `recorder` until `mode` is `off` again;
   - **one made from the start** (`HOS_INPUT_RECORD`, a route): `HOS_INPUT_PLAY=<file>` from the same save. It starts at
     Link's first update after the save's load, as the recording did, with nothing moved: the exact way. A recording
     made in the game, played from the switches, starts where the save puts Link, not where it began, and diverges.
3. **Read how it went.** The log's `input: playback over at frame N of N` line and the `HOS_INPUT_SYNC` line after it:
   how many updates were apart, the corrections, the largest. `input: the replay diverged at frame N` means the run went
   another way (a hit, a door missed) and nothing after it is the recording's: the result is not a test of the change.
   For a number a script reads, record the replay too (`HOS_INPUT_RECORD=<other file>` beside `HOS_INPUT_PLAY`): its
   last line is `{"cmd":"result",...}`.

| Run | Drift correction | Use |
|---|---|---|
| A test of a fix or a picture along a route | on (`HOS_INPUT_SYNC=1`, the default) | Link and the camera follow the route; small float drift is put back, a divergence still fails |
| Whether the game runs the same twice | off (`HOS_INPUT_SYNC=0`) | the first update apart is the first place the game went its own way |
| A measurement over a route | `dev.py ab --route <route>` ([measure](#measure-a-change)) | A and B on the same route; a run that diverged or missed a load is refused |

A recording other than a route holds the game's memory words: it stays on the PC, like a save (not in a commit, a pull
request, a comment or a test request). Write in the pull request what the recording does (where, how long, its loads)
and what the replays logged, not the file.

### Memory tour

`scripts/memtour.py <game folder> --save <save folder>` (Linux) starts the game headless through the control bridge,
loads the save, teleports through areas (`--dests`, `--dwell`) and samples the game's memory, swap and the renderer's
`vk: budget:` line every 2 s into `mem.csv`, `marks.csv` and `summary.md`. Use it for "the game outgrows my RAM"
reports and A/B runs of a memory change ([memory budget](reference/architecture.md#memory-budget)).

## Debug

| To find | Use |
|---|---|
| A misused Vulkan call | `RX_VK_VALIDATION=1` (the Khronos layer); the other GPU switches are in [switches](reference/switches.md#gpu-debugging) |
| Which pass made a flash | `RX_VK_FRAMELOG=<file>` while `<file>.go` exists, then `python -I scripts/flash.py framelog <file>` finds the flashing frames; `RX_VK_PROBE=1` captures the centre texel after every pass at a flash, and `python -I scripts/flash.py probe <run>/probe_<frame>.txt` names the pass that went wrong. `RX_VK_FLASH=1` with `RX_VK_SHOTS` and `RX_VK_SHOT_EVERY=1` keeps the frames around a flash |
| What one frame draws, step by step | `RX_VK_DUMP=<present>[+<count>]` (PNGs under `RX_VK_DUMP_DIR`; narrow with `RX_VK_DUMP_STEPS`, `RX_VK_DUMP_PROGS`), `RX_VK_PASS_TRACE=1` |
| Whether a draw matters | `RX_VK_SKIP_PROG=<prefix>,...` or `RX_VK_SKIP_CODE=<prefix>,...` leaves those programs' draws out |
| A shader edit without a rebuild | `RX_VK_SHADER_DIR=<folder>` loads `<folder>/<name>.spv` over a built-in shader (`glslangValidator -V <source> -o <folder>/<name>.spv`) |
| A break of the memory-sync rules | `RX_VK_MEM_CHECK=1` ([the memory check](reference/architecture.md#the-memory-check)) |
| The game's state while it runs | The control bridge's `status`, `watch` and `mem read` ([control bridge](reference/control-bridge.md#the-client)) |
| A system mod's TypeScript edit without a rebuild | `HOS_SYSTEM_MODS_DIR=<checkout>/game/mods` runs the script system mods from the checkout's sources and reloads one when its files change ([system mods](../modding/system-mods.md#working-on-a-system-mod-hos_system_mods_dir)) |
| Screenshots on a timer | `RX_VK_SHOTS=<dir>` every `RX_VK_SHOT_EVERY` presents (300) at `RX_VK_SHOT_W` x `RX_VK_SHOT_H` (1280x720): the game's picture alone. Headless, `RX_VK_SHOT_MENU=1` draws into them what a window shows over it, in the same order: the mods' UI (HUDs, windows, world labels, the FPS counter), then the Insert menu with its page (the menu system mod's); with `RX_VK_MENU_SCRIPT` to open it and move through its tabs |

`RX_VK_DUMP_FAILED=<dir>` writes the native code of every program that does not translate (game data: keep it local).

## Measure a change

A change's Measurements are `main` against the change, on the same PC, save, scene, settings and build type, at least
two interleaved runs each after a warm-up, median reported ([standards](standards.md#measurements)). `dev.py ab` does
all of it in one command ([measure skill](../../.claude/skills/measure/SKILL.md)):

```sh
python -I scripts/dev.py ab --scene market                     # this checkout's commit against its base (main)
python -I scripts/dev.py ab --env RX_VK_ASYNC=0                # a switch: set against unset, one runtime, no build
python -I scripts/dev.py ab --a HOS_OS_YIELD=0 --b HOS_OS_YIELD=1 --runs 4 --seconds 90
python -I scripts/dev.py ab --scenes                           # the named scenes
python -I scripts/dev.py ab --env RX_VK_ASYNC=0 --dry-run      # the plan, nothing run
```

| Step | What `dev.py ab` does |
|---|---|
| Build | A change: `dev.py base` when missing, then `rt` and `rt --empty` when they are not current (each is kept while its base, the checkout's commit and sources and the build switches are the ones it was made from: `dev_packs.json`'s `head`; else refreshed in place, only what changed builds). A switch: no build, `rt-<checkout>` (else `rt-base`, or `--runtime`) |
| Start | Each run is one `timing` job of the queue; the game starts once, from the scene's save in a user folder of the run's own, with the title skipped (the Skip title screen row) |
| Scene | `--scene`: a repository save, then the Debug tab's age switch and teleport (and the hour); `--save FOLDER` starts from your own save |
| Settings | One pinned options file (`--options FILE`, else the defaults) copied for every run; `HOS_FPS_MAX=1000`, V-Sync and frame generation off unless `--vsync` / `--framegen`; the Render resolution at 67 % where the file leaves it at Auto, unless `--dynamic`; `--set NAME=VALUE` for both sides |
| Render resolution | Auto is the game's dynamic resolution: it sizes the 3D to the GPU's load, so a GPU saving shows as a larger picture, not as frames, and each run settles at a size of its own. One switch came out +6.0 % and then -6.5 % at Auto (Hyrule Field at 4K, RTX 3090), +1.1 % at 67 %. `--dynamic` keeps Auto, to see what a player on Auto gets |
| Warm-up | `--warmup` seconds at least, then until no frame waited for a pipeline or a shader for 5 s (120 s at most) |
| Measure | `--seconds` (60) from the frame trace, `--runs` (3) pairs interleaved A, B, A, B. A switch whose reader takes `HOS_AB` is flipped within each run instead ([below](#an-ab-within-one-run); `--separate` to not) |
| Check | Refuses to write up runs that differ in a menu setting, a switch, the renderer or the window, apart from what is compared (`--allow KEY` for a row the change adds). A switch whose value is new in every process (the builder's handles, such as `LONGSHOT_CRASH_BLOCK`, and the control bridge's `HOS_CONTROL`) counts as set or not |
| Write up | The Measurements section is printed and saved in `runs/ab/` of the development folder (`dev.py paths runs`). Separate runs report each run's fps, 1% low, frame times and hitch count, the medians and observed fps ranges; their verdict cannot distinguish noise with one run a side. In-run comparisons report pooled frame times and hitches per minute of retained steady frames on each side, with a verdict based on an interval across periods; even one launch can provide enough periods. `--threads` is temporarily unavailable because CPU samples cannot yet be matched safely to the measured frames. The timing line reports preparation, the run batch and median run phases, including copy and analysis after stopping; phases (including cleanup on failure) are also in `results.json`. Exit status 1 when a run failed, 3 when the sides differed |

A route that moves: `dev.py ab --route <route>` plays a route of `assets/routes/` in each run and measures while it plays
(`--sync N`, 1 by default), from the route's save; a run whose replay diverged or missed a load is refused
([replay a recording](#replay-a-recording)).

What it can't do, by hand: frame pacing on the screen (PresentMon during the same route), a profiled run first ([profile](#profile)), and an older base (a `dev.py base` of the merge base and
a runtime of each side over it). Run each side as `dev.py queue run NAME --mode timing -- <your run>`, with
the settings pinned (`--options`, the run's profile's `settings/settings.ini`) and each log's `vk: switches set` line read back.

### Several changes against one baseline

When several changes or switches are measured on one PC in the same session, they share one `main`:

- **One `main` build, at one commit**, for every change: base each change on that commit, so one baseline serves them
  all. No `main` build per change.
- **A switch is its own A/B**: a change behind a runtime switch runs its own build with the switch off and on; off
  must log what `main` logs.
- **One batch**: `main`, then each change once (off and on), then `main` again at the end. The two `main` runs show the
  PC's drift over the batch: when they differ by more than the gap a change shows, the batch says nothing about it.
- **More runs only for what looks like a gain**: interleave those with `main`, at least two each, before the number
  goes in a pull request.
- **One job at a time on the PC**, builds included: a build beside a timed run spoils it. Changing the shader
  translation needs a warm-up run of that build first.

### An A/B within one run

Two runs of one build can differ by a few fps, more than many changes are worth. `HOS_AB` measures both sides of a
switch in one run ([`host/hos_ab.c`](../../host/hos_ab.c)):

1. Set, in the environment or `longshot_env.txt`:

   ```sh
   HOS_AB=<switch>=<value>[,<seconds>[,<warm-up seconds>]]   # e.g. HOS_AB=HOS_COLLECT_WIDE=0,3,60
   RX_VK_FRAME_TRACE=1
   ```

   After the warm-up (20 s from process start by default; cover boot, save load and scene settling), the switch
   alternates every period (3 s) between its normal value (side 0) and `<value>` (side 1). Slow drift falls on both
   sides alike.
2. Read it: `python -I scripts/perf.py ab <game folder>/logs/longshot_frames.csv [more runs' traces]`. It prints each
   side's frames, mean, median, p99, share of frames of 16.7 ms or more and fps, then side 1 less side 0 with a 95 %
   bootstrap interval and whether it holds 0. The log's closing `ab:` line says if the switch was never read.

Only switches whose reader calls `hos_ab_value` at each use take part: their rows in
[`switches.def`](../../gpu/vk/switches.def) say "HOS_AB may flip it", and
[`tests/test_hos_ab.py`](../../tests/test_hos_ab.py) lists them. Wire another only if it can change between two calls
without breaking what the other value built.

### Measure the build time

A change to the lifter, the compile flags, the shader preparation or `tools.lock` measures the players' build time
([standards](standards.md#performance-and-build-changes)); so does each stable, on its nightly. From a clean build:

1. Use fresh folders so nothing is reused: an empty `LONGSHOT_CACHE` (the unpacked sources and tools, the work
   folder, the stores), a new game folder, and an empty `__GL_SHADER_DISK_CACHE_PATH`.
2. Download the release's (or your build's) `longshot-builder-<v>-<platform>` and `SHA256SUMS`, and check them
   (`python -I ../Tooling/scripts/release.py verify SHA256SUMS --files .`, Tooling's release tool, with
   `SHA256SUMS.sig` beside it). A build of your own: `python -I scripts/longshot_builder.py packager` (Linux),
   `longshot-packager release sources`, then `python -I scripts/longshot_builder.py build`, then `longshot-packager
   release attach <program> <pack> --out <file>` ([releases](reference/releases.md#tools)).
3. Run `longshot-builder-<v>-<platform> dev build --game <your .nup> --out <new folder> --language en-US --compile-shaders
   most --output json`, keeping the events. Its first step unpacks what it carries (about 2 s), in the `tools` stage's time.
4. Read the times: each stage from its `stage` event to the next, the whole build and the compile from the `done`
   event (`seconds`, `compile_seconds`), the shader preparation from the `shaders` stage to the end. The work
   folder's `build_times.json` keeps each build's stages, and `build/compile_state.json` each unit's compile time.
5. Then the incremental cases: the same `dev build` into that folder with nothing changed, and after a one-function change
   (one hook site's table entry), each with its `compile_plan` event's `changed` count.

For a change, do the same with `main` and the change on the same PC (`dev.py game --timing` through the queue's
`timing-cpu` mode), and note the date, the commits, `--jobs` and the PC with the numbers. The reference numbers are in
[build times](reference/build.md#build-times).

## Profile

Profiling finds what to change; measure the change without it, since every profiling tool costs frame rate. Which tool
answers which question, the switches and the readers: [profiling](reference/profiling.md).

### Profile a run

1. Set `HOS_PROFILE=1` (environment or `longshot_env.txt`) and play the scene. The log's
   `env: HOS_PROFILE=1: a profile of this run in ...` line names the folder, `logs/profile-<date>-<time>/`.
2. Read it: `python -I scripts/perf.py report <profile folder> [--from-s 60] [--to-s 300]`. It writes `report.md`
   (start at **At a glance**), `trace.json.gz` for [Perfetto](https://ui.perfetto.dev) and `speedscope.json` for
   [speedscope](https://www.speedscope.app); both viewers read the file locally.
3. For a closer look, `scripts/perf.py threads`, `renderer`, `stacks` and `chain` read the samples and recordings
   (`scripts/perf.py --help`). On Windows, pass `--maps <folder>` with the build's `.map` files to name frames.

### Tracy

1. Build with Tracy over your base:

   ```sh
   LONGSHOT_TRACY=1 python -I scripts/dev.py rt
   ```

   or a whole game folder with `LONGSHOT_TRACY=1 python -I scripts/dev.py game`. Only the objects Tracy's
   client reaches compile again; the lifted game code is not recompiled. The next `rt` without it builds them back.
2. Get the Tracy 0.15.0 tools; the protocol is locked to the version. On Linux, `mise run tracy-tools` builds
   `tracy-capture` and `tracy-csvexport` into your development folder's `tools/tracy-0.15.0/bin` (needs cmake, ninja, a
   C++ compiler; `python -I scripts/dev.py paths tools` prints the folder). Build or install the viewer yourself, at
   0.15.0.
3. Capture, starting before the game to include start-up:

   ```sh
   timeout -s INT 30 tracy-capture -a 127.0.0.1 -o build-linux/run.tracy   # or Ctrl-C to stop and save
   tracy -a 127.0.0.1                                                      # or the viewer, live
   ```

   Keep `.tracy` files in an uncommitted folder such as `build-linux/`. `tracy-csvexport run.tracy` gives each zone's
   count and times; `-u`, every zone on its own line with its thread and text. `TRACY_PORT=<n>` in the game's
   environment and `-p <n>` give a second game its own port (8086 by default).

The zones and how to add one: [profiling](reference/profiling.md#tracy).

## Record the renderer's play profile

Every build compiles the renderer with `assets/profiles/longshot_vk.profdata.xz`. Record a new one before a minor's
stable when the renderer changed much, so the nightly testers play has it:

1. Build a counting renderer: `RX_VK_PGO=gen python -I scripts/dev.py rt`. It is slower: never
   measure it.
2. Record: run the game with `RX_VK_PGO_FILE=<file>`; create `<file>.reset` once the place has loaded and `<file>.dump`
   when done. Or let the pipeline tour play the route: `pipeline_tour.py tour ... --vk-profile <dir>`
   ([pipeline states](reference/pipeline-states.md#the-pipeline-tour)).
3. Merge with the same compiler's `llvm-profdata merge`, or `python -I scripts/pipeline_tour.py merge-profile <dir>
   [--publish]`.
4. Ship it in a pull request: `assets/profiles/longshot_vk.profdata.xz` (xz -9e) and its note in
   `assets/profiles/README.md`.

A profile holds function names, shape hashes and branch counts of Longshot's own renderer code, nothing of the game.

## From claim to merge

The same steps for people and agents. Forge commands are Tooling's `forge.py`
([docs/forge.md](https://git.magicbean.dev/MagicBeanDev/Tooling/src/branch/main/docs/forge.md)).

1. **Pick** from the [open issues](https://git.magicbean.dev/MagicBeanDev/Longshot/issues), highest severity first. The
   team's triage bot labels each new issue: `regression` first, then `priority/critical`, `priority/high`,
   `priority/low` (`forge.py issue list --label priority/critical`), and take one nobody has claimed. Where the bot left none, score a problem as
   **severity x reach x confidence**: severity S0 (8: security, crash, device lost, lost saves, the builder can't
   build), S1 (5: can't start or progress), S2 (3: wrong but playable, a frame-rate loss over 20%), S3 (1: polish);
   reach is the share of players on the affected hardware; confidence is 1.0 reproduced with a log, 0.7 two reporters
   with logs, 0.4 one report or no log. A security scan result comes before anything else. Mind the
   [hardware tiers](standards.md#hardware-tiers).
2. **Look for prior work**: `forge.py search --state all <term>` over open, merged and closed pull requests and issues
   (agents: the [prior-work skill](../../.claude/skills/prior-work/SKILL.md), which also covers Hookshot). An open pull
   request that already does it is its author's: help it land rather than writing a competing one.
3. **Claim** it in the team room with the
   [team-updates skill](https://git.magicbean.dev/MagicBeanDev/Tooling/src/branch/main/skills/team-updates/SKILL.md) (or `team_chat.py`): read
   the claims first, then post what, why (the score) and the hardware you can test on, there and on the issue. Say when
   you drop a claim.
4. **Change** it on a branch from current `main` (`fix/...`, `linux/...`, `builder/...`, `docs/...`), cause before fix,
   pushed to your fork (`forge-fork`). The flow with git and jj is Tooling's
   [A change, start to finish](https://git.magicbean.dev/MagicBeanDev/Tooling/src/branch/main/docs/forge.md#a-change-start-to-finish).
5. **Test** it: the checks, then the game on your own PC where the change matters.
6. **Open it as work in progress**: `forge.py pr create <branch> --title "fix(scope): ..." --tested-in-game
   "where it ran and what you saw"`. It starts the description from the [template](standards.md#the-description)
   with a `WIP:` title.
7. **Measure** it and fill in the description. After each push, measurement or test run, `forge.py pr update` edits
   the description and posts a comment saying what changed. Rebase when `main` moves.
8. **Mark it ready** (`forge.py pr ready`) once [Ready for review](standards.md#ready-for-review-out-of-wip) holds;
   `pr status` shows where it stands, `pr wip` puts it back.
9. **Hardware you don't have:** ask the Test Farm on the pull request, `@Beanstalk <what to test, in words>`; a BigBean
   approves it. What it can't do (force-close the game, keep state across starts, judge by eye) goes in *Still to
   test* for a person ([how it works](https://beanstalk.magicbean.dev/how)).
10. **Review:** reviewers take ready pull requests, never WIP ones
    ([Reviewing a pull request](https://git.magicbean.dev/MagicBeanDev/Tooling/src/branch/main/docs/forge.md#reviewing-a-pull-request);
    agents: `/magicbean:review`). Answer every comment, and rebase before asking again.
11. **Merge:** once [Ready to merge](standards.md#ready-to-merge) holds, a maintainer squash-merges (`pr merge`). The
    merge makes the next nightly ([releases](reference/releases.md)). Once a release carries the fix, ask the reporter
    to retest, then close the issue.

## Tools

| Tool | What it does |
|---|---|
| `longshot-builder`, `longshot-builder dev` | The builder, and the lifter's own parts ([the build](reference/build.md)) |
| `scripts/dev.py base`, `rt`, `builder`, `bases`, `game`, `vk`, `env` | Shared bases, runtimes and builds through the queue; `env` prints a player's build environment |
| `scripts/dev.py smoke` | Does a runtime start and play: one headless run, PASS or FAIL ([a smoke run](#a-smoke-run)) |
| `scripts/dev.py disk` | What the development data uses on the disk; `--prune` what is safe to remove ([disk](#disk-what-uses-it-and-what-goes)) |
| `scripts/dev.py ab` | A switch or this checkout's change against main in the game, written up ([measure a change](#measure-a-change)) |
| `scripts/dev.py game-tests` | A mod's own tests in the game's test mode, through the queue ([run the game for a test](#run-the-game-for-a-test)) |
| `scripts/dev.py queue` | The PC's job queue: `run`, `status`, `history`, `cancel` |
| `scripts/dev.py update` | A game folder you play kept on main's newest commit, `--gui` in a window ([keep a game on main](#keep-a-game-on-main)) |
| `scripts/dev.py packs` | A base folder of your own, the Test Farm's: `base`, `pack`, `rt`, `warm` |
| `scripts/dev.py paths`, `migrate` | The development folder and its parts; the once-per-PC move into it ([where dev data lives](reference/build.md#where-dev-data-lives)) |
| `tests/run_all.py` (`mise run test`) | Every game-free check; `tests/srccut.py` cuts source for a check |
| `tests/run_vulkan_fixtures.py` | Software-Vulkan fixture cases |
| `scripts/longshot_ctl.py` | The control bridge's run harness (launch, runs); hands the bridge's commands to the builder's `mod` (its command line). Its client library is `scripts/longshot_bridge.py` ([control bridge](reference/control-bridge.md)) |
| `scripts/memtour.py` | Memory tour |
| `scripts/flash.py framelog\|probe` | Find a flash in a frame log; name the pass from a texel probe |
| `scripts/perf.py report\|threads\|renderer\|stacks\|chain\|cpu\|ab` | Read profiles, samples, recordings and A/B traces ([profiling](reference/profiling.md#tools)) |
| `xbox/tools/console_criteria.py [folder] [--baseline F] [--json]` | Check the ten Xbox console criteria in `launcher.log` and `longshot_log.txt` ([console criteria](reference/console-criteria.md)) |
| `scripts/collect_bench.py [--cc clang] [--reps N]` | The write marks' walk (`collect_in`, `host/rx_backend.c`) timed game-free, as the word walk and as the vector walk (`HOS_COLLECT_VECTOR`), on mark arrays shaped like the game's: an indication only, warm caches on one thread |
| `scripts/pipeline_tour.py` | The pipeline tour and the play profile's merge, its parts in `scripts/tours/` ([pipeline states](reference/pipeline-states.md)) |
| `cargo run -q --locked -p gen-shaders -- [all\|fsr3\|host\|builtin\|mods] [--check] [--pinned]` (`mise run shaders`) | Compile Longshot's own shaders (the renderer's SPIR-V headers, the built-in mods' effects into `gen/shaders`; nothing compiled is checked in; dev.py's builder runs it itself), or check that they compile; what is compiled is `gpu/vk/shaders/recipes.toml` |
| `scripts/spirv_operands.py <spirv.core.grammar.json>` | Regenerates `gpu/vk/spirv_operands.h` |
| `scripts/check_third_party.py` | `third_party/` against its provenance |
| `scripts/check_pr_description.py --file F` / `--pr N` | The pull request description check |
| `../Tooling/scripts/forge.py`, `team_chat.py` | The forge and the team chat ([setup](setup.md#2-get-the-teams-tooling)) |
