//! `longshot-builder`: a player's own dump to a game folder (docs/dev/reference/builder.md).
//!
//! ```text
//! longshot-builder [play] [--profile <id | dir>] [--set <mod id>:<key>=<value> ...] [--] [game arguments]   (ensure_built, then the game: play.rs)
//! longshot-builder build --profile <id | dir> [the profile's settings]   (the settings written, then ensure_built)
//! longshot-builder check --game <file.nup | dump folder>
//! longshot-builder verify (--profile <id | dir> | --out <folder>) [--repair]
//! longshot-builder steam-art --game <game folder>
//! longshot-builder doctor [--profile <id | dir>]           (doctor.rs)
//! longshot-builder extract-romfs --game <...> --out <folder>
//! longshot-builder extract-models --game <...> --out <folder>
//! longshot-builder perf-report <folder> [--send | --tick on|off [--keep-sent on|off]]
//! longshot-builder from-source (--archive <file> | --commit <40 hex>) --out <version folder>   (from_source/)
//! longshot-builder fetch <tag | stable | nightly> --out <version folder>   (fetch_cmd.rs)
//! longshot-builder info [--profile <id | dir>]             (info.rs: its protocol among it)
//! longshot-builder mod [--profile <id | dir>] <command> ...   (modhook.rs)
//! longshot-builder dev build|runtime|image|index|compile|prepare|share|sources|stamps|storage ...   (developers: here)
//! longshot-builder dev discover|sites|lift|profile|site-hooks|words|decode|facts|disasm|tools ...   (developers: dev/)
//! longshot-builder sandbox-revoke                    (Windows: the sandbox's recorded ACL grants taken back)
//! ```
//!
//! build and play share build_driver::play::ensure_built: the fast check, then a build, a rebuild, the shaders'
//! preparation alone, or nothing. The profile holds the settings (its profile.json); the places come from the
//! environment (LONGSHOT_CACHE, LONGSHOT_STORE, LONGSHOT_SHADER_STORE, LONGSHOT_ROOT), never a player command's
//! flags.
//!
//! In a version folder (a `builds/` or `profile/` beside it, build_driver::play) and given no arguments, or named
//! `Longshot.exe`
//! or `Longshot` (RecompLauncher's zip) and given no command, it plays (play.rs).
//!
//! A release's program carries the sources it builds the game from (build_driver::sources), unpacked into its cache at
//! the first use; `--root <checkout>` (or `LONGSHOT_ROOT`) builds from a checkout instead, as a developer's must.
//!
//! `--output json|text|user|recomplauncher` (output.rs): versioned JSON Lines events on stdout (build-core's report),
//! text for a person, text and a person's windows, or RecompLauncher's lines; without it, `user` or `text` as output.rs
//! decides. Exit
//! status: 0 done (`check`: the supported build), 1 stopped (the `error` event says why; `check`: another build), 2 a
//! command line it does not take.

use build_core::report::{Event, Format, Reporter, Stage};
use build_core::{Error, Result};
use build_driver::layout;
use build_driver::play::RebuildReason;
use build_driver::{BuildOptions, CompileShaders, GameSource, GuestProfile, Places, Stages, Upscaler, build, env};
use std::path::{Path, PathBuf};
use std::process::ExitCode;

mod after;
mod dev;
mod doctor;
mod fetch_cmd;
mod from_source;
mod info;
mod output;
mod play;
mod progress;
mod romfs;
mod single;

const USAGE: &str =
    "usage: longshot-builder [play] [--profile <id | dir>] [--builds-dir <dir>] [--output ..] [--safe-start]
                            [--set <mod id>:<key>=<value> ...] [--] [game arguments]
                            (the profile's game folder built when it must be (build's routine, its events the
                            same), then the game started; by the name Longshot.exe or Longshot, or with no
                            arguments in a version folder, it plays)
       longshot-builder build --profile <id | dir> [--builds-dir <dir>] [--game <file.nup | dump folder>] [--upscaler dlss,fsr4,xess|none]
                            [--language <code>] [--accept-licenses nvidia,amd,intel] [--prepare-shaders on|off]
                            [--streamline on|off] [--compile-shaders most|all] [--jobs N]
                            (the settings given written into the profile's profile.json, then its game folder made
                            current: built, built again, its shaders prepared, or nothing when it is)
       longshot-builder check --game <file.nup | dump folder>
       longshot-builder verify (--profile <id | dir> | --out <folder>) [--repair] [--jobs N]
                            (the game folder's files checked against what the build put there; --repair, with
                            --profile: put back)
       longshot-builder steam-art --game <game folder>
                            (make the Steam banner from the game folder's romfs, unless it already exists)
       longshot-builder doctor [--profile <id | dir>]
                            (what on this PC could stop Longshot building or running, each with its fix)
longshot-builder extract-romfs --game <file.nup | dump folder> --out <folder>
longshot-builder extract-models --game <file.nup | dump folder> --out <folder>
       longshot-builder perf-report <game folder> [--send | --tick on|off [--keep-sent on|off]]
       longshot-builder sandbox-revoke
                            (Windows: the grants the game's sandbox recorded taken back from its AppContainer, and the
                            container's profile deleted: at uninstall, or when the player turns the sandbox off)
       longshot-builder from-source (--archive <file> | --commit <40 hex> [--url <base>]) --out <version folder>
                            [--name <version>] [--jobs N] [--self]
                            (a version folder made from a commit's source: the source's tools and crates downloaded
                            and checked, its builder compiled with what a release's carries; --self: this program is
                            that builder, compiled already)
       longshot-builder fetch <tag | stable | nightly> --out <version folder> [--from <version folder> ...]
                            [--platform linux-x64|windows-x64]
                            (a release's builder installed into a version folder, its signature checked)
       longshot-builder info [--profile <id | dir>]
                            (this builder's version, protocol and capabilities, the profile and its game folder)
       longshot-builder mod [--profile <id | dir>] [--output ..] <command> [its arguments]
                            (the mod tools, the Mod API's modtool crate: `mod help` lists them)
       longshot-builder dev <command> ...   (developers: longshot-builder dev help)
       longshot-builder --version
Locations come from the environment (docs/dev/reference/build.md, \"Build switches\"): LONGSHOT_CACHE, LONGSHOT_STORE,
LONGSHOT_SHADER_STORE, LONGSHOT_ROOT, LONGSHOT_NGX_SDK, LONGSHOT_BUILDER_EXE. Every command that builds or plays takes
--output json|text|user|recomplauncher (json: the events alone on stdout, no window of the builder's, the start-up
events a launcher shows; text; the builder's windows for a person; RecompLauncher's lines. Default: user when started
from a desktop with no terminal, else text). play and build take --send-build-statistics (the player's yes, which a
launcher passes: each build's end sent, with no log)";

/// `dev`'s usage of the build's stages (the rest of `dev`'s is dev/mod.rs's).
const DEV_USAGE: &str =
    "usage: longshot-builder dev build --game <file.nup | dump folder> --out <folder> [--work <dir>]
                            [--store <dir>] [--root <tools>] [--jobs N] [--language <code>] [--upscaler ..]
                            [--compile-shaders most|all] [--no-prepare-shaders] [--log <file>]
                            [--accept-licenses ..] [--guest-profile <file> | generate]
                            (a game folder for no profile, as a developer's tools make one)
       longshot-builder dev runtime <dir> --game <file.nup | dump folder> [--base <game folder>] [dev build's flags]
                            (dev build --out <dir>, its files that are the base's hard links of them, its shader
                            caches seeded from the base and the PC's shared shader cache, prepared only when they
                            hold no preparation (or the shader list is not the base's), and published after one)
       longshot-builder dev runtime <dir> --base <game folder> [--no-prepare-shaders] [--compile-shaders most|all]
                            [--jobs N]
                            (no build: <dir> made or refreshed as a copy of the base, the builder's files linked,
                            the rest cloned, none of its play state; its caches seeded and prepared as above)
       longshot-builder dev runtime <dir> --prepare-only [--compile-shaders most|all] [--jobs N]
                            (nothing built or copied: <dir>'s shaders prepared unless its caches are known to be
                            its translator's and prepared for its shader list, then published)
       longshot-builder dev runtime <dir> --base <game folder> --give-back
                            (the caches a run of <dir> made or grew, copied into the base's (of the same
                            translator and program cache format alone) and published)
       longshot-builder dev image --game <...> --work <dir> [--out <folder>] [--root <tools>]
       longshot-builder dev index --game <file.nup | dump folder> --out <folder>
       longshot-builder dev compile --work <dir> [--root <tools>] [--store <dir>] [--jobs N] [--upscaler ..]
                              [--only renderer|game | --dry-run | --third-party-objects <dir>]
       longshot-builder dev prepare <folder> [--compile-shaders most|all] [--jobs N]
       longshot-builder dev share <folder> [--out <dir>]
       longshot-builder dev sources
       longshot-builder dev stamps [--root <tools>]
       longshot-builder dev storage [--prune] [--store <dir>]
The developer's commands also take --ngx-sdk <folder> and --builder-exe <file> (LONGSHOT_NGX_SDK, LONGSHOT_BUILDER_EXE)
and --cache <folder> (LONGSHOT_CACHE), and --output as the others do.";

/// The build's stages and tools under `dev` (main.rs parses them; dev/mod.rs has the lifter's).
const DEV_COMMANDS: [&str; 10] =
    ["build", "runtime", "image", "index", "compile", "prepare", "share", "sources", "stamps", "storage"];

/// The command line, read.
#[derive(Debug, Default)]
struct Args {
    command: String,
    /// Under `dev` (DEV_COMMANDS): a developer's command, its places on its command line.
    dev: bool,
    folder: Option<PathBuf>,
    game: Option<PathBuf>,
    /// `--romfs` and `--exefs` (dev build): a dump's two folders given apart, instead of `--game`'s one folder that
    /// holds both (the Xbox launcher's: ROMFS and ExeFS chosen independently, possibly on different drives).
    romfs: Option<PathBuf>,
    exefs: Option<PathBuf>,
    out: Option<PathBuf>,
    work: Option<PathBuf>,
    store: Option<PathBuf>,
    root: Option<PathBuf>,
    log: Option<PathBuf>,
    jobs: Option<usize>,
    /// `--output`: how it speaks (output.rs).
    output: Option<output::Output>,
    language: Option<String>,
    upscalers: Option<Vec<Upscaler>>,
    compile_shaders: Option<CompileShaders>,
    /// `dev build --no-prepare-shaders`.
    no_prepare: bool,
    /// `dev runtime --base <game folder>`: the game folder it shares files and caches with.
    base: Option<PathBuf>,
    /// `dev runtime --give-back`: its caches copied into the base's.
    give_back: bool,
    /// `dev runtime --prepare-only`: its shaders prepared when its caches don't stand for it, nothing built or copied.
    prepare_only: bool,
    /// `build --prepare-shaders on|off`: the profile's setting, written.
    prepare_shaders: Option<bool>,
    /// `build --streamline on|off`: the profile's choice of NVIDIA Streamline, written.
    streamline: Option<bool>,
    /// `--accept-licenses`: the vendors whose licenses the player accepted (build_driver::runtimes).
    licenses: Option<Vec<build_driver::runtimes::Vendor>>,
    /// `compile --only renderer|game`: the renderer alone (no lift needed), or the game without the renderer.
    only: Option<build_driver::CompileMode>,
    /// `compile --dry-run`: what it would compile and which of its files are missing, nothing compiled.
    dry_run: bool,
    /// `compile --third-party-objects <dir>`: the release's third-party set, written there.
    third_party_objects: Option<PathBuf>,
    guest_profile: Option<GuestProfile>,
    /// `--profile <id | dir>`: a launcher's profile id or a profile folder (play::resolve_profile).
    profile: Option<String>,
    /// `perf-report --send`: the waiting summaries sent.
    send: bool,
    /// `perf-report --tick on|off`.
    tick: Option<bool>,
    /// `perf-report --tick on --keep-sent on|off`.
    keep_sent: Option<bool>,
    /// `verify --repair`: the damaged files put back.
    repair: bool,
    /// `storage --prune`: the cache pruned to its budget.
    prune: bool,
    /// `from-source --name <version>`.
    name: Option<String>,
    /// `doctor --vulkan-probe`: the process doctor asks Vulkan in (doctor.rs).
    vulkan_probe: bool,
    /// `from-source --self`: this program is the commit's builder.
    this: bool,
    /// `from-source --archive <file>`: the commit's archive, given.
    archive: Option<PathBuf>,
    /// `from-source --commit <40 hex>`: the commit.
    commit: Option<String>,
    /// `from-source --url <base>`: the repository its archive comes from.
    url: Option<String>,
    /// A developer's settings that are variables (docs/dev/reference/build.md, "Build switches"), by variable:
    /// `--cache` (LONGSHOT_CACHE), `--ngx-sdk` (LONGSHOT_NGX_SDK), `--builder-exe` (LONGSHOT_BUILDER_EXE).
    flags: Vec<(&'static str, String)>,
}

/// The `dev` commands' settings that are variables, each by the variable it sets: a player's command reads them from
/// the environment alone.
const FLAG_VARS: [(&str, &str); 3] =
    [("--cache", "LONGSHOT_CACHE"), ("--ngx-sdk", "LONGSHOT_NGX_SDK"), ("--builder-exe", "LONGSHOT_BUILDER_EXE")];

/// A command line it does not take: said on stderr with the usage, exit status 2.
struct Usage(String);

/// `args` read: a player's command, or with `dev` one of DEV_COMMANDS (`args` then what follows `dev`).
fn parse(args: &[String], dev: bool) -> std::result::Result<Args, Usage> {
    let mut a = Args { command: args.first().cloned().unwrap_or_default(), dev, ..Args::default() };
    let mut it = args.iter().skip(1);
    let player = |e: Error| Usage(e.to_string());
    let c = a.command.clone();
    // (`dev runtime` takes `dev build`'s flags: a runtime with `--game` is that build)
    let (cmd, building) = (c.as_str(), c == "build" || (dev && c == "runtime"));
    // (a developer's command without `dev`: said as such before its flags, which a player's command line never takes)
    if !dev && cmd != "build" && DEV_COMMANDS.contains(&cmd) {
        return Err(Usage(format!("{cmd} is a developer's command: longshot-builder dev {cmd}")));
    }
    while let Some(arg) = it.next() {
        let mut value = || it.next().cloned().ok_or_else(|| Usage(format!("{arg} needs a value")));
        let on_off = |v: String| match v.as_str() {
            "on" => Ok(true),
            "off" => Ok(false),
            other => Err(Usage(format!("{arg}: {other:?} is not on or off"))),
        };
        match arg.as_str() {
            "--game"
                if building
                    || matches!(
                        cmd,
                        "check" | "image" | "index" | "extract-romfs" | "extract-models" | "steam-art" | "panic-test"
                    ) =>
            {
                a.game = Some(value()?.into())
            }
            "--romfs" if dev && (building || matches!(cmd, "image" | "index")) => a.romfs = Some(value()?.into()),
            "--exefs" if dev && (building || matches!(cmd, "image" | "index")) => a.exefs = Some(value()?.into()),
            "--out"
                if (dev && matches!(cmd, "build" | "image" | "index" | "share"))
                    || matches!(cmd, "extract-romfs" | "extract-models" | "verify" | "from-source") =>
            {
                a.out = Some(value()?.into())
            }
            "--work" if dev && (building || matches!(cmd, "image" | "compile")) => a.work = Some(value()?.into()),
            "--store" if dev && (building || matches!(cmd, "compile" | "storage")) => a.store = Some(value()?.into()),
            "--root" if dev && (building || matches!(cmd, "image" | "compile" | "stamps")) => {
                a.root = Some(value()?.into())
            }
            "--log" if (dev && building) || cmd == "panic-test" => a.log = Some(value()?.into()),
            "--jobs" => {
                a.jobs = build_core::jobs::requested(Some(&value()?))
                    .map_err(|_| Usage("--jobs: 1 or more, or 0 for automatic".into()))?
            }
            "--output" => a.output = Some(output::Output::parse(&value()?).map_err(Usage)?),
            flag if flag.starts_with("--output=") => {
                a.output = Some(output::Output::parse(&flag["--output=".len()..]).map_err(Usage)?);
            }
            flag if dev && FLAG_VARS.iter().any(|(f, _)| *f == flag) => {
                let var = FLAG_VARS.iter().find(|(f, _)| *f == flag).map(|(_, v)| *v).unwrap_or_default();
                a.flags.push((var, value()?));
            }
            "--language" if building => a.language = Some(value()?),
            // (given more than once, as RecompLauncher's ticks each add theirs: all of them)
            "--upscaler" if building || cmd == "compile" => {
                let more = Upscaler::parse_list(&value()?).map_err(player)?;
                let all = a.upscalers.get_or_insert_with(Vec::new);
                for u in more {
                    if !all.contains(&u) {
                        all.push(u);
                    }
                }
            }
            "--compile-shaders" if building || cmd == "prepare" => {
                a.compile_shaders = Some(CompileShaders::parse(&value()?).map_err(player)?)
            }
            "--no-prepare-shaders" if dev && building => a.no_prepare = true,
            "--base" if dev && cmd == "runtime" => a.base = Some(value()?.into()),
            "--give-back" if dev && cmd == "runtime" => a.give_back = true,
            "--prepare-only" if dev && cmd == "runtime" => a.prepare_only = true,
            "--prepare-shaders" if !dev && building => a.prepare_shaders = Some(on_off(value()?)?),
            "--streamline" if !dev && building => a.streamline = Some(on_off(value()?)?),
            "--accept-licenses" if building => {
                let more = build_driver::runtimes::Vendor::parse_list(&value()?).map_err(player)?;
                let all = a.licenses.get_or_insert_with(Vec::new);
                for v in more {
                    if !all.contains(&v) {
                        all.push(v);
                    }
                }
            }
            "--dry-run" if cmd == "compile" => a.dry_run = true,
            "--only" if matches!(cmd, "compile" | "build") => {
                a.only = Some(match value()?.as_str() {
                    "renderer" => build_driver::CompileMode::RendererOnly,
                    "game" => build_driver::CompileMode::GameOnly,
                    other => return Err(Usage(format!("--only: {other:?} is not renderer or game"))),
                })
            }
            "--third-party-objects" if cmd == "compile" => a.third_party_objects = Some(value()?.into()),
            "--vulkan-probe" if cmd == "doctor" => a.vulkan_probe = true,
            flag if !dev
                && matches!(cmd, "build" | "doctor" | "verify")
                && (flag == "--builds-dir" || flag.starts_with("--builds-dir=")) =>
            {
                let dir = match flag.strip_prefix("--builds-dir=") {
                    Some(dir) => dir.to_owned(),
                    None => value()?,
                };
                if dir.is_empty() {
                    return Err(Usage("--builds-dir needs a directory".into()));
                }
                a.flags.push((build_driver::play::BUILDS_DIR_VAR, dir));
            }
            "--profile" if !dev && matches!(cmd, "build" | "doctor" | "verify") => a.profile = Some(value()?),
            flag if !dev && matches!(cmd, "build" | "doctor" | "verify") && flag.starts_with("--profile=") => {
                a.profile = Some(flag["--profile=".len()..].to_string())
            }
            "--name" if cmd == "from-source" => {
                let n = value()?;
                if !from_source::name_ok(&n) {
                    return Err(Usage(format!("--name {n:?}: 1 to 64 letters, digits, '.', '_' or '-'")));
                }
                a.name = Some(n)
            }
            "--self" if cmd == "from-source" => a.this = true,
            "--archive" if cmd == "from-source" => a.archive = Some(value()?.into()),
            "--commit" if cmd == "from-source" => {
                let c = value()?;
                if !build_tools::source::is_commit(&c) {
                    return Err(Usage(format!("--commit {c:?}: a commit's full hash, 40 hex digits")));
                }
                a.commit = Some(c.to_ascii_lowercase())
            }
            "--url" if cmd == "from-source" => {
                let u = value()?;
                build_tools::source::archive_url(&u, &"0".repeat(40)).map_err(|e| Usage(format!("--url {e}")))?;
                a.url = Some(u)
            }
            "--guest-profile" if dev && building => a.guest_profile = Some(GuestProfile::parse(&value()?)),
            "--send" if cmd == "perf-report" => a.send = true,
            "--repair" if cmd == "verify" => a.repair = true,
            "--prune" if cmd == "storage" => a.prune = true,
            "--tick" | "--keep-sent" if cmd == "perf-report" => {
                let on = on_off(value()?)?;
                if arg == "--tick" { a.tick = Some(on) } else { a.keep_sent = Some(on) }
            }
            other
                if !other.starts_with("--")
                    && matches!(cmd, "share" | "perf-report" | "prepare" | "runtime")
                    && a.folder.is_none() =>
            {
                a.folder = Some(other.into())
            }
            other => return Err(Usage(format!("unknown argument {other:?}"))),
        }
    }
    let need =
        |what: &Option<PathBuf>, name: &str| what.is_none().then(|| Usage(format!("{} needs {name}", a.command)));
    let missing = if dev {
        match cmd {
            "build" => {
                let game = if a.romfs.is_none() && a.exefs.is_none() {
                    need(&a.game, "--game")
                } else if a.romfs.is_some() && a.exefs.is_some() {
                    None // (both given: no --game)
                } else {
                    Some(Usage("dev build: --romfs and --exefs go together".into()))
                };
                game.or_else(|| need(&a.out, "--out"))
            }
            "share" | "prepare" => need(&a.folder, "a game folder"),
            "runtime" => need(&a.folder, "a folder (<dir>)").or_else(|| runtime_missing(&a)),
            "image" => need(&a.game, "--game").or_else(|| need(&a.work, "--work")),
            "index" => need(&a.game, "--game").or_else(|| need(&a.out, "--out")),
            "compile" => need(&a.work, "--work"),
            "sources" | "stamps" | "storage" => None,
            other => Some(Usage(format!("unknown command dev {other:?}"))),
        }
    } else {
        match cmd {
            "build" if a.profile.is_none() => Some(Usage(
                "build needs --profile <id | dir> (a game folder for no profile: longshot-builder dev build)".into(),
            )),
            "build" => None,
            "perf-report" if a.send && a.tick.is_some() => {
                Some(Usage("perf-report: --send or --tick, not both".into()))
            }
            "perf-report" if a.keep_sent.is_some() && a.tick.is_none() => {
                Some(Usage("perf-report: --keep-sent goes with --tick".into()))
            }
            "perf-report" => need(&a.folder, "a game folder"),
            "check" | "steam-art" => need(&a.game, "--game"),
            "extract-romfs" | "extract-models" => need(&a.game, "--game").or_else(|| need(&a.out, "--out")),
            "verify" if a.profile.is_some() == a.out.is_some() => {
                Some(Usage("verify needs --profile <id | dir> or --out <folder>".into()))
            }
            "verify" if a.repair && a.profile.is_none() => {
                Some(Usage("verify --repair needs --profile <id | dir>: the build that puts files back".into()))
            }
            "verify" => None,
            "doctor" => None,
            "sandbox-revoke" => None,
            "from-source" if a.archive.is_none() && a.commit.is_none() => {
                Some(Usage("from-source needs --archive <file> or --commit <40 hex>".into()))
            }
            "from-source" if a.url.is_some() && a.archive.is_some() => {
                Some(Usage("from-source: --url goes with --commit alone, not --archive".into()))
            }
            "from-source" => need(&a.out, "--out"),
            #[cfg(debug_assertions)]
            "panic-test" => None,
            "" => Some(Usage("a command is needed".into())),
            other if DEV_COMMANDS.contains(&other) => {
                Some(Usage(format!("{other} is a developer's command: longshot-builder dev {other}")))
            }
            other => Some(Usage(format!("unknown command {other:?}"))),
        }
    };
    match missing {
        Some(u) => Err(u),
        None => Ok(a),
    }
}

/// What `dev runtime`'s command line lacks or has too many of: a build (`--game`), a copy (`--base`, no `--game`),
/// `--give-back` (with `--base`) or `--prepare-only`; the last three take none of a build's own flags, `--give-back`
/// none of a preparation's either.
fn runtime_missing(a: &Args) -> Option<Usage> {
    let built = a.work.is_some()
        || a.store.is_some()
        || a.root.is_some()
        || a.log.is_some()
        || a.language.is_some()
        || a.upscalers.is_some()
        || a.licenses.is_some()
        || a.guest_profile.is_some();
    let preparing = a.compile_shaders.is_some() || a.no_prepare || a.jobs.is_some();
    let no = |text: &str| Some(Usage(text.into()));
    match (a.give_back, a.prepare_only) {
        (true, true) => no("runtime: --give-back or --prepare-only, not both"),
        (true, _) if a.game.is_some() || built || preparing => {
            no("runtime --give-back builds and prepares nothing: no --game, no build's flags, no --compile-shaders, \
             --no-prepare-shaders or --jobs")
        }
        (true, _) if a.base.is_none() => no("runtime --give-back needs --base <game folder>"),
        (_, true) if a.game.is_some() || built || a.no_prepare => {
            no("runtime --prepare-only builds nothing: no --game, no build's flags, no --no-prepare-shaders")
        }
        (false, false) if a.game.is_none() && a.base.is_none() => {
            no("runtime needs --game (a build), --base (a copy, or --give-back) or --prepare-only")
        }
        (false, false) if a.game.is_none() && built => {
            no("runtime without --game copies the base: --work, --store, --root, --log, --language, --upscaler, \
             --accept-licenses and --guest-profile are a build's")
        }
        _ => None,
    }
}

/// A full drive said as `disk_full` (from any file's error; the game folder's own copy says it there), and a drive
/// that could not read its own files said as that with what to do (nothing in the builder or the game files is wrong
/// there, and a build meets it again until the drive is repaired); else the error as it is.
fn drive_error(e: Error) -> Error {
    let Error::Io { path, source } = &e else { return e };
    if build_core::is_disk_full(source) {
        return build_core::disk_full(path);
    }
    let Some(reason) = build_core::drive_fault(source) else { return e };
    let drive: String = path.to_string_lossy().chars().take(2).collect();
    let fix = drive_repair(&drive, std::env::var_os("LONGSHOT_CONSOLE").is_some_and(|v| !v.is_empty() && v != "0"));
    Error::player(
        "drive_error",
        format!(
            "Your drive could not read {}: {reason}. This is a fault of the drive or its file system, not of Longshot or \
             your game files. To repair it, {fix}, then build again. If it keeps happening the drive may be failing: \
             build on another drive.",
            path.display()
        ),
    )
}

/// How the player repairs `drive` ("E:"). An Xbox has no terminal: the drive goes to a PC, where its letter may be another.
fn drive_repair(drive: &str, console: bool) -> String {
    if console {
        "close YeetShot, connect the drive to a Windows PC, open a terminal there as administrator and run \"chkdsk X: /f\" \
         with the letter the drive has on that PC"
            .to_string()
    } else if cfg!(windows) && drive.ends_with(':') {
        format!("open a terminal as administrator and run \"chkdsk {drive} /f\"")
    } else {
        "check the drive for errors".to_string()
    }
}

/// The error said: a player's as it is, the builder's own with where the log is. Its text.
fn say_error(r: &Reporter, e: Error, log: Option<&Path>) -> String {
    let e = drive_error(e);
    let text = match (&e, log) {
        (Error::Player { .. }, _) => e.to_string(),
        (_, Some(log)) => format!(
            "The builder stopped on an error: {e}. Please send the build log ({}) to the Longshot issues page.",
            log.display()
        ),
        (_, None) => format!("The builder stopped on an error: {e}."),
    };
    r.send(Event::Error { code: e.code(), text: text.clone() });
    text
}

/// The events' format of `a`'s `--output` (text without one: `user` and `text` speak alike on stdout).
fn format(a: &Args) -> Format {
    a.output.map_or(Format::Text, |o| o.format())
}

/// `dev build`'s options (and `dev runtime --game`'s: into its `<dir>`, with its base): a game folder for no profile,
/// everything on its command line.
fn dev_build_options(a: &Args) -> Result<BuildOptions> {
    // (the Xbox launcher's dump: ROMFS and ExeFS folders given apart, possibly on different drives)
    let game = match (&a.romfs, &a.exefs) {
        (Some(romfs), Some(exefs)) => GameSource::Folder { romfs: romfs.clone(), exefs: exefs.clone() },
        _ => GameSource::from_path(a.game.as_deref().unwrap_or(Path::new("")))?,
    };
    let mut o = BuildOptions::new(game, a.out.clone().or_else(|| a.folder.clone()).unwrap_or_default());
    if a.command == "runtime" {
        o.runtime = Some(build_driver::dev_runtime::Runtime { base: a.base.as_deref().map(layout::game_folder) });
    }
    o.language = a.language.clone();
    o.upscalers = a.upscalers.clone().unwrap_or_default();
    o.licenses = a.licenses.clone().unwrap_or_default();
    (o.work, o.store, o.root, o.jobs, o.log) = (a.work.clone(), a.store.clone(), a.root.clone(), a.jobs, a.log.clone());
    o.compile_shaders = a.compile_shaders;
    o.prepare_shaders = !a.no_prepare;
    o.guest_profile = a.guest_profile.clone().unwrap_or_default();
    Ok(o)
}

/// The settings `build --profile` writes into the profile before it builds it.
fn settings(a: &Args) -> play::Settings {
    play::Settings {
        game: a.game.clone(),
        upscalers: a.upscalers.clone(),
        language: a.language.clone(),
        licenses: a.licenses.clone(),
        prepare_shaders: a.prepare_shaders,
        streamline: a.streamline,
    }
}

/// The program's version folder, profile and its settings for `build --profile` (`exe`: this program): the profile
/// resolved (a managed one's cache and upscalers set from its installation), the settings given written into it.
fn profile_of(a: &Args, exe: &Path) -> std::result::Result<(PathBuf, PathBuf, build_driver::play::Profile), String> {
    let r = play::resolve_profile(exe, a.profile.as_deref())?;
    let version = exe.parent().unwrap_or(Path::new(".")).to_path_buf();
    let mut settings = settings(a);
    let installed = build_driver::play::installed_upscalers(&version);
    let effective = if let Some(modules) = installed {
        Some(settings.upscalers.take().unwrap_or(modules))
    } else if settings.upscalers.is_none() {
        r.managed.as_ref().map(|(_, modules)| modules.clone())
    } else {
        None
    };
    let mut p = play::profile_for(&r.dir, &settings, &|| None).map_err(|(_, text)| text)?;
    if let Some((cache, _)) = r.managed {
        build_driver::set_flag("LONGSHOT_CACHE", &cache.to_string_lossy());
    }
    if let Some(modules) = effective {
        p.upscalers = modules;
    }
    Ok((version, r.dir, p))
}

/// `build --profile` (`ensure_built`, play's routine) or `dev build` (and `dev runtime --game`), by the builder of stamp `builder` (play's fast
/// check's) run as `exe`.
fn build_cmd(a: &Args, exe: &Path, release: Option<&str>, builder: &str) -> ExitCode {
    let fail = |text: String| {
        if output::chosen().windows() {
            progress::open().error(&text);
        }
        ExitCode::FAILURE
    };
    if a.dev {
        let done = match dev_build_options(a) {
            Ok(o) => {
                after::build_began(&o, crash::build_report::FIRST_BUILD);
                let done = play::shown_build(&o, run_build, format(a), Some("Longshot is building the game"), false);
                after::build_ended(&done, release, builder);
                after::wait_sent();
                done
            }
            Err(e) => Err(say_error(&Reporter::stdout(format(a)), e, None)),
        };
        return done.map_or_else(fail, |()| ExitCode::SUCCESS);
    }
    let r = Reporter::stdout(format(a));
    let (version, dir, p) = match profile_of(a, exe) {
        Ok(v) => v,
        Err(text) => return fail(say_error(&r, Error::player("profile_unreadable", text), None)),
    };
    // (one at a time per profile: a play of it (building, or its game running) or another build of it stops this one
    // here, said (single.rs); the work folder's lock stops a build of another profile sharing it)
    let _held = match single::hold(&dir) {
        Ok(held) => held,
        Err(status) => return ExitCode::from(u8::try_from(status).unwrap_or(1)),
    };
    let mut checked = |stale: Option<RebuildReason>, took: std::time::Duration| {
        let said = stale.map_or("current", |s| s.why());
        r.log(format!("fast check: {said} ({:.1} ms)", took.as_secs_f64() * 1000.0));
    };
    let mut build = |o: &BuildOptions, why: RebuildReason| {
        let mut o = o.clone();
        (o.jobs, o.compile_shaders) = (a.jobs, a.compile_shaders);
        let kind =
            if why == RebuildReason::NotBuilt { crash::build_report::FIRST_BUILD } else { crash::build_report::UPDATE };
        after::build_began(&o, kind);
        let done = play::shown_build(&o, run_build, format(a), Some("Longshot is building the game"), false);
        after::build_ended(&done, release, builder);
        done
    };
    let done = build_driver::play::ensure_built(&version, &dir, &p, builder, None, &env, &mut checked, &mut build);
    after::wait_sent();
    match done {
        Ok(Some(_)) => ExitCode::SUCCESS,
        Ok(None) => {
            // (current: nothing built, nothing prepared; its `done` as a build's, so a caller reads one end)
            let folder = build_driver::play::game_folder(&version, build_driver::play::mods_stamp(&dir).as_deref());
            r.send(Event::Done {
                folder: layout::game_folder(&folder).display().to_string(),
                seconds: 0.0,
                compile_seconds: 0.0,
                previous_seconds: None,
            });
            ExitCode::SUCCESS
        }
        Err(text) => fail(text),
    }
}

/// Whether command `a` unpacks the sources the program carries (`layout::tree_root`, when no `--root` or
/// `LONGSHOT_ROOT` names a tree): a build, an update, the stages that build from the tree, `stamps`, `perf-report`.
/// Not `check`, `index`, `share`, `prepare` (which read no tree), nor `sources` (which says what it unpacked itself):
/// a first `check` said "Unpacking the builder's tools" and unpacked nothing, and said it again at each run.
fn unpacks_carried(a: &Args, get: impl Fn(&str) -> Option<String>) -> bool {
    let named = a.root.is_some() || get("LONGSHOT_ROOT").is_some_and(|v| !v.trim().is_empty());
    !named && matches!(a.command.as_str(), "build" | "image" | "compile" | "stamps" | "perf-report")
}

/// A build or an update with options `o`, said in `format` on stdout and in the logs (the work folder's, `o.log`):
/// the error's text when it stopped.
fn run_build(
    o: &BuildOptions,
    format: Format,
    observer: Option<build_core::report::Observer>,
    launching: bool,
) -> std::result::Result<(), String> {
    let mut r = Reporter::stdout(format).observed(observer);
    let p = Places::resolve(o, |work, jobs| {
        if build::report_plan(o, work, jobs, launching, &r) {
            r.stage(Stage::Tools, "Unpacking the builder's tools (once for this release)");
        }
    })
    .map_err(|e| say_error(&r, e, None))?;
    let log = p.work.log();
    on_panic(format, [Some(log.clone()), o.log.clone()].into_iter().flatten().collect());
    let mut files: Vec<&Path> = vec![&log];
    if let Some(l) = &o.log {
        files.push(l);
    }
    let tee = build_driver::log::Tee::new(Box::new(std::io::stdout()), &files, |error| {
        if format == Format::Json {
            r.warn("log_unavailable", error);
        } else {
            eprintln!("{error}");
        }
    });
    r.set_output(Box::new(tee));
    build::build(o, &p, &Stages::real(), &r).map(|_| ()).map_err(|e| say_error(&r, e, Some(&log)))
}

/// `verify`: the game folder's files (`--out`'s, or `--profile`'s game folder) checked against what the builder put
/// there. With `--repair` (and `--profile`), the damaged ones put back from the work folder where it still has them,
/// and the profile built again for the rest (ensure_built for RebuildReason::Repair: its events before the `verify`
/// event). Exit status 0: every file as the builder put it (after the repair); 1: not, or stopped.
fn verify_cmd(a: &Args, exe: &Path, builder: &str) -> ExitCode {
    use build_driver::verify;
    let r = Reporter::stdout(format(a));
    let fail = |e: Error| say_error(&r, e, None);
    let checked = (|| -> std::result::Result<bool, String> {
        let profile = match a.profile.is_some() {
            true => Some(profile_of(a, exe).map_err(|t| fail(Error::player("profile_unreadable", t)))?),
            false => None,
        };
        let out = match (&profile, &a.out) {
            (Some((version, dir, _)), _) => layout::game_folder(&build_driver::play::game_folder(
                version,
                build_driver::play::mods_stamp(dir).as_deref(),
            )),
            (None, out) => layout::game_folder(out.as_deref().unwrap_or(Path::new("."))),
        };
        let jobs = build_core::jobs::chosen(a.jobs, env("LONGSHOT_JOBS").as_deref()).map_err(fail)?;
        let mut v = verify::verify(&out, jobs).map_err(fail)?;
        let mut repaired = Vec::new();
        if a.repair
            && !v.intact()
            && let Some((version, dir, p)) = &profile
        {
            let _held =
                single::hold(dir).map_err(|_| fail(Error::player("profile_in_use", single::in_use_text(dir))))?;
            let cache = layout::cache_root(build_driver::env_os);
            repaired = verify::repair(&out, &layout::default_work(&cache, &out), &v, &r).map_err(fail)?;
            let left = verify::verify(&out, jobs).map_err(fail)?;
            if !left.intact() {
                r.log(format!(
                    "{} files the work folder has no copy of: a build puts them back",
                    left.damaged().len() + left.unchecked.len()
                ));
                let force = Some(RebuildReason::Repair);
                let mut build = |o: &BuildOptions, _: RebuildReason| run_build(o, format(a), None, false);
                build_driver::play::ensure_built(version, dir, p, builder, force, &env, &mut |_, _| {}, &mut build)?;
                let after = verify::verify(&out, jobs).map_err(fail)?;
                let damaged = |rel: &String| after.missing.contains(rel) || after.changed.contains(rel);
                repaired.extend(left.damaged().into_iter().filter(|rel| !damaged(rel)));
                v = after;
            } else {
                v = left;
            }
        }
        verify::say(&v, &repaired, &r);
        Ok(v.intact())
    })();
    if checked == Ok(true) { ExitCode::SUCCESS } else { ExitCode::FAILURE }
}

/// `mod`'s command line: the builder's own flags (`--profile`, `--output`) taken from the front, before the
/// subcommand; everything from the subcommand on is the hook's, untouched. Its cache is LONGSHOT_CACHE's.
#[derive(Debug, Default, PartialEq, Eq)]
struct ModArgs {
    profile: Option<String>,
    output: Option<output::Output>,
    rest: Vec<std::ffi::OsString>,
}

fn split_mod_args(args: &[String]) -> std::result::Result<ModArgs, String> {
    let mut m = ModArgs::default();
    let mut i = 0;
    while let Some(arg) = args.get(i) {
        let (name, inline) = match arg.split_once('=') {
            Some((n, v)) if n.starts_with("--") => (n, Some(v.to_string())),
            _ => (arg.as_str(), None),
        };
        if !matches!(name, "--profile" | "--output") {
            break;
        }
        i += 1;
        let value = match inline {
            Some(v) => v,
            None => {
                i += 1;
                args.get(i - 1).cloned().ok_or_else(|| format!("{name} needs a value"))?
            }
        };
        match name {
            "--profile" => m.profile = Some(value),
            _ => m.output = Some(output::Output::parse(&value)?),
        }
    }
    m.rest = args[i..].iter().map(Into::into).collect();
    Ok(m)
}

/// `args` as [`mod_cmd`]'s line when they are `mod` after nothing but the builder's own flags (`--profile`, `--output`,
/// each with its value, before or after `mod`): those flags, then what follows `mod`. `None` for any other
/// line (`--profile` first and no `mod` is a play).
fn mod_line(args: &[String]) -> Option<Vec<String>> {
    let mut i = 0;
    while let Some(arg) = args.get(i) {
        if arg == "mod" {
            let mut line = args[..i].to_vec();
            line.extend_from_slice(&args[i + 1..]);
            return Some(line);
        }
        let (name, inline) = arg.split_once('=').map_or((arg.as_str(), false), |(n, _)| (n, true));
        if !matches!(name, "--profile" | "--output") {
            return None;
        }
        i += if inline { 1 } else { 2 };
    }
    None
}

/// `mod` (`args`: what follows it) for the program at `exe`: the builder's flags read, a [`BuilderCx`] made, and `hook`
/// (`build_driver::modhook::run`) called with the rest. Its exit status.
fn mod_cmd(
    exe: &Path,
    args: &[String],
    hook: &dyn Fn(&[std::ffi::OsString], &build_driver::modhook::BuilderCx) -> ExitCode,
) -> ExitCode {
    let m = match split_mod_args(args) {
        Ok(m) => m,
        Err(why) => return usage_error(why, output::json_requested(args)),
    };
    let out = output::set(m.output);
    let profile = match m.profile.as_deref().map(|v| play::resolve_profile(exe, Some(v))).transpose() {
        Ok(r) => r.map(|r| {
            if let Some((cache, _)) = &r.managed {
                build_driver::set_flag("LONGSHOT_CACHE", &cache.to_string_lossy());
            }
            r.dir
        }),
        Err(why) => return usage_error(why, out == output::Output::Json),
    };
    // (play with extras: the normal play path, main's update and the stamps of this program)
    let play = |req: build_driver::modhook::PlayRequest| {
        let failed = ExitCode::from(play::FAILED as u8);
        let (play_args, extra) = match play::request(req) {
            Ok(r) => r,
            Err(why) => {
                play::say(&why, true, true);
                return failed;
            }
        };
        let carried = build_driver::sources::embedded();
        let release = build_driver::sources::carried_release(carried).map(|(release, _)| release);
        let builder = builder_stamp(exe, carried);
        let status = play::run_with(exe, &play_args, run_build, release.as_deref(), &builder, &extra);
        u8::try_from(status).map_or(failed, ExitCode::from)
    };
    let version = exe.parent().unwrap_or(Path::new("."));
    let cache = layout::cache_root(build_driver::env_os);
    let cx = build_driver::modhook::BuilderCx::resolve(version, profile.as_deref(), cache, out, &play, &play::confirm);
    hook(&m.rest, &cx)
}

/// `doctor` (doctor.rs) for the program at `exe`: its checks as one event (text with `--output text` or `user`). Exit
/// status 0 when none failed, 1 when one did.
fn doctor_cmd(a: &Args, exe: &Path) -> ExitCode {
    if a.vulkan_probe {
        return doctor::vulkan_probe_main();
    }
    let version = exe.parent().unwrap_or(Path::new(".")).to_path_buf();
    let profile = match play::resolve_profile(exe, a.profile.as_deref()) {
        Ok(r) => r.dir,
        Err(why) => {
            say_error(&Reporter::stdout(format(a)), Error::player("profile_unreadable", why), None);
            return ExitCode::FAILURE;
        }
    };
    let cache = layout::cache_root(build_driver::env_os);
    let carried = build_driver::sources::embedded();
    let unpack = !carried.is_empty() && build_driver::sources::unpacks_now(carried, &cache);
    let places = doctor::Places { version, cache, profile };
    if doctor::run(&places, exe, unpack, &Reporter::stdout(format(a))) { ExitCode::SUCCESS } else { ExitCode::FAILURE }
}

/// `from-source` (from_source/): a version folder made from a commit's source, said as events. Exit status 0 done, 1
/// not.
fn from_source_cmd(a: &Args) -> ExitCode {
    let r = Reporter::stdout(format(a));
    let asked = from_source::Asked {
        archive: a.archive.clone(),
        commit: a.commit.clone(),
        url: a.url.clone(),
        out: a.out.clone().unwrap_or_default(),
        this: a.this,
        name: a.name.clone(),
        jobs: a.jobs,
        json: format(a) == Format::Json,
    };
    match from_source::run(&asked, &r) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            say_error(&r, e, None);
            ExitCode::FAILURE
        }
    }
}

/// The places of a developer's one-stage command in `--work`.
fn dev_places(a: &Args) -> Result<Places> {
    build::stage_places(a.root.as_deref(), a.work.as_deref(), a.out.as_deref(), a.store.as_deref(), a.jobs)
}

/// A command other than a build: whether its answer is yes (`check`).
fn run(a: &Args, r: &Reporter) -> Result<bool> {
    let st = Stages::real();
    let t = std::time::Instant::now();
    let game = || GameSource::from_path(a.game.as_deref().unwrap_or(Path::new("")));
    match a.command.as_str() {
        "check" => return build::check(&game()?, &st, r),
        "steam-art" => build_driver::assets::hero_in_game(a.game.as_deref().unwrap_or(Path::new("")), r)?,
        "index" => build::index_only(&game()?, a.out.as_deref().unwrap_or(Path::new(".")), &st, r)?,
        "extract-romfs" => romfs::run(&game()?, a.out.as_deref().unwrap_or(Path::new(".")), r)?,
        "extract-models" => romfs::run_models(&game()?, a.out.as_deref().unwrap_or(Path::new(".")), r)?,
        "image" => {
            let p = dev_places(a)?;
            build::read_only(&game()?, &p.root, &p.work, &p.out, None, &st, r)?;
        }
        "compile" => {
            let p = dev_places(a)?;
            let mode = match (&a.third_party_objects, a.dry_run) {
                (Some(dir), _) => {
                    Some(build_driver::CompileMode::ThirdPartySet(std::path::absolute(dir).unwrap_or(dir.clone())))
                }
                (None, true) => Some(build_driver::CompileMode::DryRun),
                (None, false) => a.only.clone(),
            };
            let b = build::compile_only(&p, a.upscalers.as_deref().unwrap_or_default(), mode, &st, r)?;
            r.log(format!("compile: {} of {} units compiled now", b.compiled, b.units));
        }
        "sources" => {
            // (the sources this program carries, unpacked now if they are not yet: a launcher can do it ahead of the
            // first build, and a release's check reads the folder)
            let carried = build_driver::sources::embedded();
            if carried.is_empty() {
                return Err(Error::player(
                    "tools_incomplete",
                    "This longshot-builder carries no sources (a developer's build): it builds from --root <checkout>.",
                ));
            }
            let u = build_driver::sources::unpack_embedded(&layout::cache_root(build_driver::env_os))?;
            r.log(format!(
                "sources: {} ({} files, {} MB carried, tree {}, {} folders unpacked now)",
                u.dir.display(),
                u.files,
                carried.len() >> 20,
                &u.hash[..16],
                u.fresh
            ));
            for (name, dir) in &u.tools {
                r.log(format!("tool {name}: {}", dir.display()));
            }
            // (the game's Rust it links a build of that tree with: a release's check looks for the line)
            r.log(match build_driver::sources::carried_rust(&u.dir) {
                None => "the game's Rust: none carried".to_string(),
                Some(c) => format!(
                    "the game's Rust: carried for {} ({} KB)",
                    c.target.platform(),
                    std::fs::metadata(&c.library).map_or(0, |m| m.len() >> 10)
                ),
            });
        }
        "prepare" => {
            // (a built game folder's shaders prepared again, as a build's last step does, supervised: a development
            // runtime's, `dev.py packs rt`. Exit status 1 when they were not: the warning says why)
            let folder = std::path::absolute(a.folder.as_deref().unwrap_or(Path::new(".")))
                .map_err(|e| Error::io(a.folder.as_deref().unwrap_or(Path::new(".")), e))?;
            let exe = build_driver::play::game_program(&folder);
            if !exe.is_file() {
                return Err(Error::player(
                    "game_folder_incomplete",
                    format!("{} has no {}.", folder.display(), build_core::game_layout::program_name_here()),
                ));
            }
            let level = a
                .compile_shaders
                .or_else(|| build_driver::folder::folder_compile_shaders(&folder))
                .unwrap_or(CompileShaders::Most);
            let jobs = build_core::jobs::chosen(a.jobs, env("LONGSHOT_JOBS").as_deref())?;
            let dir = exe.parent().unwrap_or(&folder);
            return Ok(build_driver::shaders::prepare(&exe, dir, level, jobs, r));
        }
        "runtime" => {
            // (no build: a copy of the base, or its caches given back; with --game it is build_cmd's)
            use build_driver::dev_runtime;
            let (dir, base) =
                (a.folder.as_deref().unwrap_or(Path::new(".")), a.base.as_deref().unwrap_or(Path::new(".")));
            if a.give_back {
                let shared = dev_runtime::CacheStamp::of_folder(dir).and_then(|s| s.shared());
                dev_runtime::give_back(dir, base, shared.as_deref(), r)?;
            } else {
                let jobs = build_core::jobs::chosen(a.jobs, env("LONGSHOT_JOBS").as_deref())?;
                if a.prepare_only {
                    dev_runtime::prepare_only(dir, a.compile_shaders, jobs, r)?;
                } else {
                    dev_runtime::copy_runtime(base, dir, !a.no_prepare, a.compile_shaders, jobs, r)?;
                }
                return Ok(true);
            }
        }
        "share" => {
            // (the zip a player attaches to the "Submit your pipelines" issue; its path, then the lines to paste)
            let folder = a.folder.as_deref().unwrap_or(Path::new("."));
            let cache = build_driver::shaders::shared_dir(folder, env);
            let s = build_assets::share::make_zip_in(folder, cache.as_deref(), a.out.as_deref())?;
            r.send(Event::Shared {
                zip: s.zip.display().to_string(),
                pipelines: s.pipelines,
                issue: build_assets::share::ISSUE_URL.into(),
                template: s.template,
            });
            return Ok(true);
        }
        "perf-report" => {
            use build_driver::perf;
            let folder = a.folder.as_deref().unwrap_or(Path::new("."));
            let get = |k: &str| std::env::var(k).ok();
            if let Some(on) = a.tick {
                perf::set_tick(folder, on, a.keep_sent.unwrap_or_else(|| perf::keep_sent_choice(folder)))
                    .map_err(|e| Error::io(folder, e))?;
            }
            let s = if a.send { perf::send(folder, &get) } else { perf::status(folder, &get) };
            r.send(Event::PerfReport {
                tick: s.tick,
                keep_sent: s.keep_sent,
                waiting: s.waiting,
                kept: s.kept,
                sent: s.sent,
                refused: s.refused,
                version: s.version,
                release: s.release,
                relay: s.relay,
                busy_until: s.busy_until,
            });
            return Ok(true);
        }
        "stamps" => {
            let (compiler, translator) = build_driver::tools::stamps(&layout::tree_root(a.root.as_deref(), env)?)?;
            r.send(Event::Stamps { stamps: build_core::report::Stamps { compiler, translator } });
            return Ok(true);
        }
        "storage" => {
            // (the cache by kind against its one budget; --prune: the least recently used let go while it is over)
            use build_driver::storage;
            let cache = layout::cache_root(build_driver::env_os);
            let store = layout::store_root(a.store.as_deref(), &cache, env);
            let at = storage::Places { cache: cache.clone(), store };
            let budget = storage::budget(env);
            let rep = if a.prune { storage::prune(&at, budget) } else { storage::survey(&at, budget) };
            let kinds = rep
                .kinds
                .iter()
                .map(|k| build_core::report::StorageKind { kind: k.kind.clone(), bytes: k.bytes, entries: k.entries })
                .collect();
            r.send(Event::Storage {
                cache: cache.display().to_string(),
                budget,
                total: rep.total(),
                kinds,
                removed: rep.removed.len(),
                freed: rep.freed(),
            });
            return Ok(true);
        }
        "sandbox-revoke" => {
            // (its lines `@@sandbox ...` on stdout; 0 done, 1 some could not be taken back, 2 no record)
            #[cfg(windows)]
            std::process::exit(build_core::sandbox_windows::revoke_all());
            #[cfg(not(windows))]
            {
                println!("@@sandbox no record of grants: the sandbox changes no permissions here");
                std::process::exit(2);
            }
        }
        #[cfg(debug_assertions)]
        "panic-test" => {
            // (a test's: a panic on a worker, as a bug in a stage would be, naming the home folder; with --game, after
            // the run's `done`)
            let home = std::env::var("HOME").or_else(|_| std::env::var("USERPROFILE")).unwrap_or_default();
            if a.game.is_some() {
                r.send(Event::Done { folder: ".".into(), seconds: 0.0, compile_seconds: 0.0, previous_seconds: None });
            }
            let _ = std::thread::spawn(move || panic!("a test's panic in {home}/x")).join();
            unreachable!("the hook ends the process")
        }
        _ => unreachable!("parse() takes only these"),
    }
    r.log(format!("{} took {:.1} s", a.command, t.elapsed().as_secs_f64()));
    Ok(true)
}

/// How a panic is said: the output's format and the run's log files, once a build knows them.
static SAID: std::sync::Mutex<Option<(Format, Vec<PathBuf>)>> = std::sync::Mutex::new(None);

/// A bug's panic, anywhere in the program, said as an `error` event (`internal_error`, with where the log is) on
/// stdout and in every log file (the work folder's, `--log`'s), redacted as the logs are, and the process ended with
/// status 1: a launcher reading the events sees the build stop with a reason, not a stream that ends. After the run's
/// last event (`done` or `error`) the panic goes to the logs alone, and the status stays the one that event said.
fn on_panic(format: Format, logs: Vec<PathBuf>) {
    *SAID.lock().unwrap_or_else(|p| p.into_inner()) = Some((format, logs));
    static HOOK: std::sync::Once = std::sync::Once::new();
    HOOK.call_once(|| {
        std::panic::set_hook(Box::new(|info| {
            let (format, logs) =
                SAID.lock().unwrap_or_else(|p| p.into_inner()).clone().unwrap_or((Format::Text, vec![]));
            let what = info
                .payload()
                .downcast_ref::<&str>()
                .map(|s| s.to_string())
                .or_else(|| info.payload().downcast_ref::<String>().cloned())
                .unwrap_or_default();
            let place = info.location().map(|l| format!(" at {}:{}", l.file(), l.line())).unwrap_or_default();
            let text = format!(
                "The builder stopped on an internal error ({what}{place}). Please send the build log{} to the \
                 Longshot issues page.",
                logs.first().map(|l| format!(" ({})", l.display())).unwrap_or_default()
            );
            let who = crash::redact::Who::here();
            let ended = build_core::report::ended();
            let event = Event::Error { code: "internal_error", text: build_driver::log::for_log(&who, &text) };
            if ended.is_none() {
                Reporter::stdout(format).send(event.clone());
            }
            for l in &logs {
                if let Ok(f) = std::fs::OpenOptions::new().append(true).create(true).open(l) {
                    // (a reporter of its own: its lines redacted again on the way, as the Tee's are)
                    let tee = build_driver::log::Tee::append(Box::new(std::io::sink()), f);
                    Reporter::to(format, Box::new(tee)).send(event.clone());
                }
            }
            std::process::exit(if ended == Some(true) { 0 } else { 1 });
        }));
    });
}

/// The command line as text, or why not: an argument that is not Unicode (a path of another encoding on Linux, which
/// the builder can't name in its events) is a command line it does not take.
fn unicode_args(args: impl Iterator<Item = std::ffi::OsString>) -> std::result::Result<Vec<String>, String> {
    args.map(|a| a.into_string().map_err(|a| format!("an argument is not valid Unicode: {}", a.to_string_lossy())))
        .collect()
}

/// A command line it does not take: said on stderr with the usage, and as an `error` event (`usage`) with `--output json`,
/// so a launcher reading the events sees why; exit status 2.
fn usage_error(why: String, json: bool) -> ExitCode {
    usage_error_in(why, json, false)
}

/// [`usage_error`], with `dev`'s usage when `dev`.
fn usage_error_in(why: String, json: bool, dev: bool) -> ExitCode {
    if json {
        Reporter::stdout(Format::Json).send(Event::Error { code: "usage", text: format!("longshot-builder: {why}") });
    } else {
        eprintln!("longshot-builder: {why}\n{}", if dev { DEV_USAGE } else { USAGE });
    }
    ExitCode::from(2)
}

/// The stamp of this builder that play's fast check compares (build_driver::play): the release it carries
/// and its sources' hash; a developer's build's crate version and the program's size and time (each build its own).
fn builder_stamp(exe: &Path, pack: &[u8]) -> String {
    match build_driver::sources::carried_release(pack) {
        Some((release, hash)) => format!("{release} {hash}"),
        None => {
            let m = std::fs::metadata(exe).ok();
            let time =
                m.as_ref().and_then(|m| m.modified().ok()).and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok());
            format!(
                "dev {} {} {}",
                env!("CARGO_PKG_VERSION"),
                m.map_or(0, |m| m.len()),
                time.map_or(0, |t| t.as_nanos())
            )
        }
    }
}

/// Share the launcher's cache for its versions. Standalone releases keep older populated
/// sibling caches; fresh Windows and Linux releases use the per-user cache.
fn installation_cache(
    exe: &Path,
    args: &[String],
    carries: bool,
    get: impl Fn(&str) -> Option<std::ffi::OsString>,
) -> Option<PathBuf> {
    let named = get("LONGSHOT_CACHE").is_some_and(|v| !v.is_empty());
    let own = matches!(args.first().map(String::as_str), Some("dev" | "--version" | "--help" | "-h" | "help"));
    if named || own {
        return None;
    }
    let version = exe.parent()?;
    if let Some(cache) = build_driver::play::launcher_cache(version, get) {
        return Some(cache);
    }
    if !carries {
        return None;
    }
    let dir = version.join("cache");
    if cfg!(any(target_os = "linux", windows)) {
        return build_driver::layout::populated(&dir).then_some(dir);
    }
    (dir.is_dir() || std::fs::create_dir(&dir).is_ok()).then_some(dir)
}

/// `--version`'s line: the release the program carries and its tree's hash, or a developer's build's crate version.
fn version_line(pack: &[u8]) -> String {
    match build_driver::sources::carried_release(pack) {
        Some((release, hash)) => format!("longshot-builder {release} (source {hash})"),
        None => format!("longshot-builder {} (a developer's build: no sources carried)", env!("CARGO_PKG_VERSION")),
    }
}

/// `game [--wait-for-debugger] <game process> [<its arguments>...]`: a built game process started as the builder starts
/// it, for tools and tests that run a game folder's program with arguments of their own (dev.py, the checks): the game
/// refuses any other start. Its channel is a play's, every op served ([`game_channel`]) for the profile
/// `LONGSHOT_PROFILE` names, which it needs; any builder's game is taken. Ended with the builder; its status is this
/// one's. The game's `restart` (the menu's Restart now, the control bridge's relaunch) starts it again with the same
/// arguments once it has exited normally; it builds nothing, so a restart asking for a build starts it again as it is
/// (start it with `play` to apply a change that needs a build). `--wait-for-debugger`: the game waits at its first line
/// for a debugger (LONGSHOT_WAIT_FOR_DEBUGGER), its process id said on stderr, at each start.
///
/// A crash is recorded as a play's is (the crash block, build_core::crash_block; the record in the game folder's
/// `bug-reports/pending/`, [`game_record`]), with no window: a line on stderr says where the record is. A crash ends the
/// restart loop, its record written first. Under `--wait-for-debugger` the game gets no block: the debugger owns its
/// stops (a crash stops it in the debugger, which a builder's SIGSTOP and SIGCONT would only get in the way of).
fn game_cmd(args: &[String]) -> ExitCode {
    let wait = args.first().is_some_and(|a| a == "--wait-for-debugger");
    let args = &args[usize::from(wait)..];
    let Some((program, rest)) = args.split_first() else {
        eprintln!("usage: longshot-builder game [--wait-for-debugger] <game process> [<its arguments>...]");
        return ExitCode::from(2);
    };
    // (the file of switches is the builder's too: its own switches answer from it as the game's, build_driver::env)
    let cwd = std::env::current_dir().unwrap_or_default();
    build_driver::use_switches_file(&|k| std::env::var_os(k), &cwd, Path::new(program).parent());
    loop {
        let mut cmd = std::process::Command::new(program);
        cmd.args(rest);
        if wait {
            cmd.env(build_driver::play::WAIT_FOR_DEBUGGER_VAR, "1");
        }
        // (its stderr redacted as every start's, from before the channel: the environment's notes, game_env::apply_said,
        // can name paths, and the game logs raw; no log file, a developer's terminal has it)
        let _stderr_tee = crate::play::redacting_tee(None, Path::new(""), build_core::game_log::nowhere());
        let mut channel = match game_channel(&mut cmd) {
            Ok(c) => c,
            Err(why) => {
                eprintln!("longshot-builder: {why}");
                return ExitCode::from(2);
            }
        };
        let start = channel.passed.start.clone();
        let paths = game_profile(&cmd).map(|profile| game_paths(&resolved(program), &profile));
        let (status, _) = game_start(
            &mut cmd,
            wait,
            paths.as_ref(),
            &mut |pid| {
                channel.child = None;
                channel.passed.pid.store(pid, std::sync::atomic::Ordering::SeqCst);
                if wait {
                    eprintln!("longshot-builder: the game is process {pid}, waiting for a debugger to attach");
                }
            },
            Some(&start),
        );
        let restart = channel.end();
        if let Some(code) = game_ended(&status, restart, program) {
            return code;
        }
    }
}

/// One start of `game`'s loop: `cmd` started with a crash block (none when `wait`: a debugger owns the game's stops, or
/// when it cannot be made, which is said), waited for, and its run's record written to `paths` and said
/// ([`game_record`]) before the loop decides whether it starts again (a crash ends it). Its status, and what was said.
fn game_start(
    cmd: &mut std::process::Command,
    wait: bool,
    paths: Option<&crash::Paths>,
    on_start: &mut dyn FnMut(u32),
    start: Option<&build_core::channel::SharedStart>,
) -> (std::io::Result<std::process::ExitStatus>, Option<String>) {
    let block = if wait {
        None
    } else {
        build_core::crash_block::Block::new()
            .map_err(|e| {
                eprintln!("longshot-builder: the crash block could not be made ({e}): a crash is not recorded")
            })
            .ok()
    };
    let started = crash::store::now();
    let mut game_pid = 0;
    let status = build_core::run_game_with(
        cmd,
        &mut |pid| {
            game_pid = pid;
            on_start(pid);
        },
        block.as_ref(),
        start,
    );
    let said = match (&block, &status, paths) {
        (Some(b), Ok(s), Some(p)) => game_record(p, game_pid, started, *s, b.end()),
        _ => None,
    };
    (status, said)
}

/// The game's program as a path: a bare name (no folder in it) found as the system would start it, through `PATH`,
/// so its game folder is the one the record goes in; the path made whole when it can be.
fn resolved(program: &str) -> PathBuf {
    let p = Path::new(program);
    let found = if p.components().count() == 1 && !program.contains(['/', '\\']) {
        std::env::var_os("PATH")
            .and_then(|path| std::env::split_paths(&path).map(|d| d.join(program)).find(|c| c.is_file()))
    } else {
        None
    };
    let p = found.unwrap_or_else(|| p.to_path_buf());
    std::fs::canonicalize(&p).unwrap_or(p)
}

/// What `game` does once the game it started ended: start it again (`None`) after it asked for a restart and exited
/// normally (a game that asked and then crashed is not started again), else end with its status.
fn game_ended(
    status: &std::io::Result<std::process::ExitStatus>,
    restart: build_driver::channel::Restart,
    program: &str,
) -> Option<ExitCode> {
    match status {
        Ok(s) if s.success() && restart != build_driver::channel::Restart::No => None,
        Ok(s) => Some(ExitCode::from(s.code().map_or(1, |c| c as u8))),
        Err(e) => {
            eprintln!("longshot-builder: {program} could not be started: {e}");
            Some(ExitCode::FAILURE)
        }
    }
}

/// The profile the game `cmd` starts plays: its `LONGSHOT_PROFILE` (its environment's, else this process's).
fn game_profile(cmd: &std::process::Command) -> Option<PathBuf> {
    match cmd.get_envs().find(|(k, _)| *k == "LONGSHOT_PROFILE") {
        Some((_, v)) => v.map(std::ffi::OsStr::to_os_string),
        None => std::env::var_os("LONGSHOT_PROFILE"),
    }
    .filter(|v| !v.is_empty())
    .map(PathBuf::from)
}

/// Where a `game` run's crash files are: play's for that game folder and profile ([`after::paths`]: the game folder's
/// `bug-reports/`), with no log (a `game` run's stderr is the developer's, never a log file).
fn game_paths(program: &Path, profile: &Path) -> crash::Paths {
    let mut p = after::paths(&after::folder_of(program), profile);
    p.log = None;
    p
}

/// A `game` run (process `pid`, started at `started`, seconds since 1970) has ended: its record written as a play's is
/// (crash::after_run: the crash the builder read from its block, or an unclean end), and said in a line on stderr with
/// no window, as `play --output text` says it; nothing for a clean exit. Never sent: a developer's run. What was said.
fn game_record(
    paths: &crash::Paths,
    pid: u32,
    started: i64,
    status: std::process::ExitStatus,
    end: build_core::crash_block::End,
) -> Option<String> {
    let run = crash::Run { pid, started, exit: crash::Exit { code: status.code().map(|c| c as u32) }, oom: false, end };
    let shown = crash::after_run(paths, &run)?;
    let mut said = format!("longshot-builder: {}", shown.text());
    if shown.record_name.is_none() {
        said.push_str(&format!("\nlongshot-builder: no record could be written to {}", paths.pending().display()));
    }
    eprintln!("{said}");
    crash::mark_shown(&shown);
    Some(said)
}

/// `game`'s channel for the game `cmd` starts: a play's ([`play::open_channel`], every op), for the profile its
/// `LONGSHOT_PROFILE` names (its environment's, else this process's), this program's folder its version folder, any
/// builder's game taken. Why not, when there is no profile or no channel.
fn game_channel(cmd: &mut std::process::Command) -> Result<play::GameChannel, String> {
    let profile = game_profile(cmd)
        .ok_or("game: LONGSHOT_PROFILE must name the profile the game plays (its channel serves that profile)")?;
    let exe = std::env::current_exe().unwrap_or_default();
    let version = exe.parent().map(Path::to_path_buf).unwrap_or_default();
    let builder = builder_stamp(&exe, build_driver::sources::embedded());
    play::open_channel(cmd, &profile, &version, &builder, true).ok_or_else(|| "no channel for the game".to_owned())
}

fn main() -> ExitCode {
    build_core::report::console::init("longshot", "longshot_builder");
    // (Windows: the version folder's Longshot.exe is a windowed program, release::swap::windowed: what it starts opens
    // no window; started from a terminal, it says what it does there)
    build_core::hidden_console();
    // (Windows: the builder in its own job, so all it starts is from its creation and ends with it; the game breaks
    // away, play.rs)
    build_core::join_job();
    // (the pack this program carries, at the end of its own file: build_driver::sources)
    let damaged = build_driver::sources::load_carried().err();
    let args: Vec<String> = match unicode_args(std::env::args_os().skip(1)) {
        Ok(a) => a,
        Err(why) => {
            let args = std::env::args_os().skip(1).map(|arg| arg.to_string_lossy().into_owned()).collect::<Vec<_>>();
            return usage_error(why, output::json_requested(&args));
        }
    };
    let json = output::json_requested(&args);
    if json {
        on_panic(Format::Json, Vec::new());
    }
    // (a program cut short or damaged does nothing but say so, as an `error` event with `--output json`, so a launcher
    // downloads it again; `dev` and the usage still run)
    if let Some(e) = damaged
        && !matches!(args.first().map(String::as_str), Some("dev" | "--help" | "-h" | "help"))
    {
        say_error(&Reporter::stdout(if json { Format::Json } else { Format::Text }), e, None);
        return ExitCode::FAILURE;
    }
    let carried = build_driver::sources::embedded();
    let exe = std::env::current_exe().unwrap_or_default();
    if let Some(cache) = installation_cache(&exe, &args, !carried.is_empty(), |k| std::env::var_os(k)) {
        // (a folder whose name is not Unicode: said, not changed into another folder's name)
        match cache.to_str() {
            Some(c) => build_driver::set_flag("LONGSHOT_CACHE", c),
            None => {
                return usage_error(
                    format!(
                        "the folder {} is not named in Unicode: move Longshot to a folder that is",
                        cache.display()
                    ),
                    json,
                );
            }
        }
    }
    // (the builder's flags before `mod` too, as docs/modding/tools.md writes the line: the mod tools, never a play)
    if let Some(line) = mod_line(&args) {
        return mod_cmd(&exe, &line, &build_driver::modhook::run);
    }
    if let Some(game_args) = play::wanted(&exe, &args) {
        let release = build_driver::sources::carried_release(carried).map(|(release, _)| release);
        let builder = builder_stamp(&exe, carried);
        // (the game's status as it is: on Windows a 32-bit one)
        std::process::exit(play::run(&exe, &game_args, run_build, release.as_deref(), &builder));
    }
    match args.first().map(String::as_str) {
        Some("dev") if !args.get(1).is_some_and(|c| DEV_COMMANDS.contains(&c.as_str())) => {
            if matches!(args.get(1).map(String::as_str), Some("--help" | "-h" | "help")) {
                eprintln!("{DEV_USAGE}");
            }
            return dev::run(&args[1..]);
        }
        Some("game") => return game_cmd(&args[1..]),
        Some("diagnostics") => return ExitCode::from(after::diagnostics(&exe, &args[1..]) as u8),
        Some("fetch") => return fetch_cmd::run(&args[1..]),
        Some("info") => {
            let carries = build_driver::sources::carried_release(carried);
            let stamp = builder_stamp(&exe, carried);
            let me = info::Me {
                exe: &exe,
                release: carries.as_ref().map(|(r, _)| r.as_str()),
                source: carries.as_ref().map(|(_, h)| h.as_str()),
                stamp: &stamp,
            };
            return info::run(&args[1..], &me);
        }
        Some("--version") => {
            Reporter::stdout(if json { Format::Json } else { Format::Text }).log(version_line(carried));
            return ExitCode::SUCCESS;
        }
        Some("--help" | "-h" | "help") => {
            Reporter::stdout(if json { Format::Json } else { Format::Text }).log(USAGE);
            return ExitCode::SUCCESS;
        }
        _ => {}
    }
    // (the player's yes to build statistics, which a launcher passes to build as to play: after.rs)
    let mut args = args;
    if matches!(args.first().map(String::as_str), Some("build")) {
        after::take_statistics(&mut args);
    }
    let dev = args.first().is_some_and(|a| a == "dev");
    let a = match parse(if dev { &args[1..] } else { &args }, dev) {
        Ok(a) => a,
        Err(Usage(why)) => return usage_error_in(why, json, dev),
    };
    output::set(a.output);
    for (var, value) in &a.flags {
        build_driver::set_flag(var, value);
    }
    // (the first run of a release unpacks what it carries before anything: said, so a launcher shows it)
    if a.command != "build"
        && unpacks_carried(&a, env)
        && build_driver::sources::unpacks_now(carried, &layout::cache_root(build_driver::env_os))
        && !carried.is_empty()
    {
        Reporter::stdout(format(&a)).stage(Stage::Tools, "Unpacking the builder's tools (once for this release)");
    }
    if a.command == "build" || (a.command == "runtime" && a.game.is_some()) {
        let release = build_driver::sources::carried_release(carried).map(|(release, _)| release);
        let builder = builder_stamp(&exe, carried);
        return build_cmd(&a, &exe, release.as_deref(), &builder);
    }
    if a.command == "verify" {
        on_panic(format(&a), vec![]);
        return verify_cmd(&a, &exe, &builder_stamp(&exe, carried));
    }
    if a.command == "doctor" {
        return doctor_cmd(&a, &exe);
    }
    if a.command == "from-source" {
        on_panic(format(&a), vec![]);
        return from_source_cmd(&a);
    }
    on_panic(format(&a), a.log.iter().cloned().collect());
    let r = Reporter::stdout(format(&a));
    match run(&a, &r) {
        Ok(true) => ExitCode::SUCCESS,
        Ok(false) => ExitCode::FAILURE,
        Err(e) => {
            say_error(&r, e, None);
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod drive_error_tests;

#[cfg(test)]
mod tests {
    /// `game` starts the game again only after a restart it asked for and a normal exit.
    #[cfg(unix)]
    #[test]
    fn game_starts_the_game_again_only_after_a_restart_and_a_normal_exit() {
        use build_driver::channel::Restart;
        use std::os::unix::process::ExitStatusExt;
        use std::process::{ExitCode, ExitStatus};
        let raw = |w: i32| -> std::io::Result<ExitStatus> { Ok(ExitStatus::from_raw(w)) };
        let code = |c: Option<ExitCode>| format!("{c:?}");
        assert!(game_ended(&raw(0), Restart::Start, "g").is_none(), "asked and exited: again");
        assert!(game_ended(&raw(0), Restart::Build, "g").is_none(), "a build asked: again, as it is");
        assert_eq!(code(game_ended(&raw(0), Restart::No, "g")), code(Some(ExitCode::from(0))), "no restart: the end");
        assert_eq!(code(game_ended(&raw(3 << 8), Restart::Start, "g")), code(Some(ExitCode::from(3))), "asked, then 3");
        assert_eq!(code(game_ended(&raw(11), Restart::Start, "g")), code(Some(ExitCode::from(1))), "asked, crashed");
        let failed: std::io::Result<ExitStatus> = Err(std::io::Error::other("no"));
        assert_eq!(code(game_ended(&failed, Restart::Start, "g")), code(Some(ExitCode::FAILURE)));
    }

    /// A `game` run keeps a crash record as a play's does: a child that fills its crash block as the game does
    /// (host/hos_crash_record.c: the numbers, then SIGSTOP) is read by the builder's wait and gets a crash record, a
    /// killed one an unclean record, a clean exit none; each said in a line, none sent.
    #[cfg(target_os = "linux")]
    #[test]
    fn a_game_run_keeps_a_crash_record_and_a_clean_exit_none() {
        let game = std::env::temp_dir().join(format!("longshot-builder-game-record-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&game);
        std::fs::create_dir_all(&game).unwrap();
        let profile = game.join("profile");
        let paths = super::game_paths(&game.join("longshot"), &profile);
        assert!(paths.log.is_none() && paths.pending().starts_with(&game), "the game folder's, no log");
        // (the game's half, as host/hos_crash_record.c writes it: the magic, the version, a fatal error, whole; then stop)
        const CRASHES: &str = "import mmap, os, signal, struct\n\
            m = mmap.mmap(int(os.environ['LONGSHOT_CRASH_BLOCK']), 28672)\n\
            m[0:8] = b'LSCRASH1'; m[392:398] = b'v9.9.9'; m[24:28] = struct.pack('<I', 3)\n\
            m[16:20] = struct.pack('<I', 2)\n\
            os.kill(os.getpid(), signal.SIGSTOP)\n\
            os._exit(3)\n";
        build_core::sandbox_linux::serve_no_pads(); // (no SDL3 started for a test's run)
        // (game_cmd's own start: super::game_start, the block made there)
        let run_as = |wait: bool, program: &str, args: &[&str]| {
            let mut cmd = std::process::Command::new(program);
            cmd.args(args).env("HOS_SANDBOX", "0");
            let mut pid = 0;
            let (status, said) = super::game_start(&mut cmd, wait, Some(&paths), &mut |p| pid = p, None);
            (status.unwrap(), said, pid)
        };
        let run = |program: &str, args: &[&str]| run_as(false, program, args);
        let (status, said, pid) = run("python3", &["-I", "-c", CRASHES]);
        assert_eq!(status.code(), Some(3), "the game went on after the builder's read");
        let said = said.expect("a crash said");
        let (name, text) = crash::store::run_record(&paths, pid, crash::store::now() - 60).expect("its record");
        assert!(name.starts_with("crash-") && text.contains("reason: hos_fatal") && text.contains("version: v9.9.9"));
        assert!(said.contains(&name), "the line names the record: {said}");
        let (_, said, pid) = run("sh", &["-c", "kill -KILL $$"]);
        assert!(said.is_some(), "killed: said");
        assert!(
            crash::store::run_record(&paths, pid, crash::store::now() - 60)
                .is_some_and(|(n, _)| n.starts_with("unclean-"))
        );
        let (status, said, pid) = run("sh", &["-c", "exit 0"]);
        assert!(status.success() && said.is_none(), "a clean exit says nothing");
        assert!(crash::store::run_record(&paths, pid, crash::store::now() - 60).is_none(), "and has no record");
        // (--wait-for-debugger: no block, so the game has none to fill, and no record)
        let (status, said, pid) = run_as(true, "python3", &["-I", "-c", CRASHES]);
        assert!(!status.success() && said.is_none(), "no block given: nothing recorded");
        assert!(crash::store::run_record(&paths, pid, crash::store::now() - 60).is_none());
        // (a bare program name found as the system starts it, so its game folder is the record's)
        let sh = super::resolved("sh");
        assert!(sh.is_absolute() && sh.is_file(), "{}", sh.display());
        let _ = std::fs::remove_dir_all(&game);
    }

    use super::*;

    /// The ops a served channel's `hello` (with `stamp`) names, sorted; `Err` its refusal.
    #[cfg(unix)]
    fn hello_ops(ch: &mut play::GameChannel, stamp: &str) -> std::result::Result<Vec<String>, String> {
        use build_core::frame;
        let (r, mut w) = ch.child.take().unwrap().into_files().unwrap();
        let hello = serde_json::json!({"id": 1, "op": "hello", "v": build_core::channel::VERSION, "stamp": stamp});
        frame::write_message(&mut w, frame::BUILDER_JSON, hello.to_string().as_bytes()).unwrap();
        let mut from = frame::MessageReader::new(r, true);
        let v: serde_json::Value = serde_json::from_slice(&from.next_message().unwrap().unwrap()).unwrap();
        if v["ok"] != true {
            return Err(v.to_string());
        }
        let mut ops: Vec<String> =
            v["result"]["ops"].as_array().unwrap().iter().map(|o| o.as_str().unwrap().to_owned()).collect();
        ops.sort();
        Ok(ops)
    }

    #[cfg(unix)]
    #[test]
    fn game_serves_every_op_a_play_does() {
        // (dev.py's runs start the game through `game`: it once served hello alone, so a developer's run was not
        // the game a player gets, the builder's ops never asked)
        let dir = std::env::temp_dir().join(format!("longshot-builder-game-ops-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let mut game = std::process::Command::new("true");
        game.env("LONGSHOT_PROFILE", &dir).env_remove("HOS_CONTROL");
        let mut g = game_channel(&mut game).unwrap();
        let game_ops = hello_ops(&mut g, "another builder's game").unwrap();
        let mut player = std::process::Command::new("true");
        player.env_remove("HOS_CONTROL");
        let mut p = play::open_channel(&mut player, &dir, &dir, "this-builder", false).unwrap();
        let play_ops = hello_ops(&mut p, "this-builder").unwrap();
        assert_eq!(game_ops, play_ops);
        for op in ["settings_write", "open", "trust", "set_mods", "mods_watch", "net_channel", "message_box"] {
            assert!(game_ops.iter().any(|o| o == op), "{op} not in {game_ops:?}");
        }
        // (a play still takes only its own builder's game)
        let mut other = std::process::Command::new("true");
        let mut q = play::open_channel(&mut other, &dir, &dir, "this-builder", false).unwrap();
        assert!(hello_ops(&mut q, "another").is_err());
        // (and `game` needs the profile it serves)
        let mut none = std::process::Command::new("true");
        none.env("LONGSHOT_PROFILE", "");
        assert!(game_channel(&mut none).is_err());
        for ch in [g, p, q] {
            let _ = ch.end();
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// `s` parsed as main does: a player's command, or `dev <command>`.
    fn args(s: &str) -> std::result::Result<Args, Usage> {
        let w: Vec<String> = s.split_whitespace().map(String::from).collect();
        let dev = w.first().is_some_and(|a| a == "dev");
        parse(if dev { &w[1..] } else { &w }, dev)
    }

    #[test]
    #[cfg(unix)]
    fn an_argument_that_is_not_unicode_is_a_usage_error() {
        use std::os::unix::ffi::OsStringExt;
        let bad = vec!["build".into(), "--out".into(), std::ffi::OsString::from_vec(b"/g/\xff".to_vec())];
        assert!(unicode_args(bad.into_iter()).unwrap_err().contains("not valid Unicode"));
        assert_eq!(unicode_args(["build".into()].into_iter()).unwrap(), ["build"]);
    }

    #[test]
    fn dev_runtime_takes_dev_builds_flags_with_a_game_and_a_base_without() {
        // (a file for the game: the options read it as a .nup)
        let nup = std::env::current_exe().unwrap().display().to_string();
        let line = format!("dev runtime /rt --game {nup} --work w --base /b --root /src --jobs 2 --no-prepare-shaders");
        let a = args(&line).ok().unwrap();
        assert_eq!((a.folder.as_deref(), a.base.as_deref()), (Some(Path::new("/rt")), Some(Path::new("/b"))));
        let o = dev_build_options(&a).unwrap();
        assert_eq!(o.out, Path::new("/rt"));
        assert!(!o.prepare_shaders);
        assert_eq!(
            o.runtime,
            Some(build_driver::dev_runtime::Runtime { base: Some(layout::game_folder(Path::new("/b"))) })
        );
        let built = dev_build_options(&args(&format!("dev build --game {nup} --out o")).ok().unwrap()).unwrap();
        assert_eq!(built.runtime, None);
        assert!(args("dev runtime /rt --game g.nup").is_ok(), "a build needs no base");
        assert!(args("dev runtime /rt --base /b --compile-shaders all").is_ok(), "a copy");
        assert!(args("dev runtime /rt --base /b --give-back").is_ok());
        assert!(args("dev runtime /rt --prepare-only --compile-shaders all --jobs 2").is_ok());
        assert!(args("dev runtime /rt --prepare-only --base /b").is_ok(), "the copy's line, its base not needed");
        for bad in [
            "dev runtime --game g.nup",
            "dev runtime /rt",
            "dev runtime /rt --give-back",
            "dev runtime /rt --base /b --give-back --game g.nup",
            "dev runtime /rt --base /b --give-back --jobs 2",
            "dev runtime /rt --base /b --give-back --compile-shaders all",
            "dev runtime /rt --base /b --give-back --no-prepare-shaders",
            "dev runtime /rt --prepare-only --give-back --base /b",
            "dev runtime /rt --prepare-only --work w",
            "dev runtime /rt --prepare-only --no-prepare-shaders",
            "dev runtime /rt --base /b --work w",
            "dev build --game g.nup --out o --base /b",
            "runtime /rt --base /b",
        ] {
            assert!(args(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn only_a_command_that_reads_the_tree_says_it_unpacks_it() {
        let none = |_: &str| None;
        for line in ["dev build --game g.nup --out o", "build --profile p", "dev compile --work w", "dev stamps"] {
            assert!(unpacks_carried(&args(line).ok().unwrap(), none), "{line}");
        }
        for line in ["check --game g.nup", "dev index --game g.nup --out o", "dev sources", "dev prepare /g/L"] {
            assert!(!unpacks_carried(&args(line).ok().unwrap(), none), "{line}");
        }
        assert!(!unpacks_carried(&args("dev build --game g.nup --out o --root /src").ok().unwrap(), none), "--root");
        let root = |k: &str| (k == "LONGSHOT_ROOT").then(|| "/src".to_string());
        assert!(!unpacks_carried(&args("build --profile p").ok().unwrap(), root), "LONGSHOT_ROOT");
    }

    #[test]
    fn steam_art_is_a_player_command_not_a_game_argument() {
        let a = args("steam-art --game /games/Longshot --output json").ok().expect("steam-art is parsed");
        assert_eq!(a.game.as_deref(), Some(Path::new("/games/Longshot")));
        assert!(!a.dev);
        assert!(!unpacks_carried(&a, |_| None));
        assert!(args("steam-art").err().unwrap().0.contains("--game"));
        assert!(args("dev steam-art --game g").is_err());
        for exe in ["/v/Longshot.exe", "/v/Longshot.x86_64", "/v/longshot-builder"] {
            assert!(play::wanted(Path::new(exe), &["steam-art".into(), "--game".into(), "/g".into()]).is_none());
        }
    }

    #[test]
    fn a_full_drive_is_disk_full_from_any_file_s_error() {
        let full = if cfg!(windows) { [112, 39] } else { [28, if cfg!(target_os = "linux") { 122 } else { 69 }] };
        for code in full {
            let e = drive_error(Error::io("/g/longshot", std::io::Error::from_raw_os_error(code)));
            assert_eq!(e.code(), "disk_full", "{code}");
        }
        assert_eq!(drive_error(Error::io("/g/x", std::io::Error::from_raw_os_error(2))).code(), "io");
    }

    #[test]
    fn the_command_lines_it_takes() {
        let a = args("dev build --game g.nup --out o --jobs 4 --output json --upscaler fsr4 --compile-shaders all")
            .ok()
            .unwrap();
        assert_eq!(
            (a.dev, a.jobs, a.output, a.compile_shaders),
            (true, Some(4), Some(output::Output::Json), Some(CompileShaders::All))
        );
        assert_eq!(format(&a), Format::Json);
        assert!(args("dev build --game g --out o --json").is_err());
        assert!(args("dev build --game g --out o --output lines").is_err());
        assert_eq!(a.upscalers, Some(vec![Upscaler::Fsr4]));
        assert!(args("dev build --game g.nup").is_err(), "--out is needed");
        assert!(args("dev build --game g.nup --out o --frobnicate").is_err());
        assert!(args("dance").is_err() && args("dev dance --x").is_err());
        assert!(args("dev compile --work w --dry-run").ok().unwrap().dry_run);
        assert_eq!(
            args("dev compile --work w --only renderer").ok().unwrap().only,
            Some(build_driver::CompileMode::RendererOnly)
        );
        assert!(args("dev compile --work w --only lift").is_err());
        assert!(args("dev build --game g --out o --dry-run").is_err(), "a compile's option only");
        assert_eq!(
            args("dev compile --work w --third-party-objects t").ok().unwrap().third_party_objects,
            Some(PathBuf::from("t"))
        );
        assert!(args("dev build --game g --out o --jobs -1").is_err());
        let f = args("dev build --game g --out o --cache c --ngx-sdk n --builder-exe b").ok().unwrap().flags;
        assert_eq!(
            f,
            [
                ("LONGSHOT_CACHE", "c".to_string()),
                ("LONGSHOT_NGX_SDK", "n".into()),
                ("LONGSHOT_BUILDER_EXE", "b".into())
            ]
        );
        assert!(args("dev build --game g --out o --cache").is_err(), "a value");
        let g = |s: &str| args(s).ok().unwrap().guest_profile;
        assert_eq!(g("dev build --game g --out o --guest-profile generate"), Some(GuestProfile::Generate));
        assert_eq!(g("dev build --game g --out o --guest-profile p.txt"), Some(GuestProfile::File("p.txt".into())));
        let a = args(
            "dev build --game g --out o --upscaler dlss --accept-licenses nvidia --upscaler xess --accept-licenses intel",
        )
        .ok()
        .unwrap();
        assert_eq!(a.upscalers, Some(vec![Upscaler::Dlss, Upscaler::Xess]), "each --upscaler adds its own");
        assert_eq!(a.licenses.map(|l| l.len()), Some(2));
        // (verify: a folder or a profile; its repair the profile's)
        assert!(args("verify --out /games/L --output json").is_ok());
        assert!(args("verify --profile p-0123abcd --repair").ok().unwrap().repair);
        assert!(args("verify --out /games/L --repair").is_err(), "a repair builds: the profile's");
        assert!(args("verify --repair").is_err() && args("verify --out o --profile p").is_err());
        assert!(args("dev build --game g --out o --repair").is_err(), "verify's alone");
        assert!(args("dev build --game g --out o --name x").is_err(), "from-source's alone");
        for gone in ["steam-shortcut", "update /g", "self-update", "lift --work w", "build --profile p --profile-id x"]
        {
            assert!(args(gone).is_err(), "{gone}");
        }
        let d = args("doctor --profile /p --output json").ok().unwrap();
        assert_eq!((d.profile.as_deref(), d.output), (Some("/p"), Some(output::Output::Json)));
        assert!(args("doctor --vulkan-probe").ok().unwrap().vulkan_probe);
        assert!(args("dev build --game g --out o --vulkan-probe").is_err());
        let c = "72beb786419f0123456789abcdef0123456789ab";
        let f = args(&format!(
            "from-source --commit {} --out v --name pr-2286-72beb786 --jobs 3 --output json",
            c.to_uppercase()
        ))
        .ok()
        .unwrap();
        assert_eq!((f.commit.as_deref(), f.name.as_deref(), f.jobs), (Some(c), Some("pr-2286-72beb786"), Some(3)));
        assert_eq!(f.out.as_deref(), Some(Path::new("v")));
        let a = args("from-source --archive a.tar.gz --out v").ok().unwrap();
        assert_eq!(a.archive.as_deref(), Some(Path::new("a.tar.gz")));
        assert!(args(&format!("from-source --commit {c} --out v --url https://example.org/o/r")).is_ok());
        for bad in [
            "from-source --out v".to_string(),
            format!("from-source --commit {c}"),
            "from-source --commit 72beb786 --out v".into(),
            format!("from-source --commit {c} --out v --url http://example.org/o/r"),
            "from-source --archive a --url https://example.org/o/r --out v".into(),
            format!("from-source --commit {c} --out v --name ../x"),
            format!("from-source --commit {c} --out v --cache /c"),
        ] {
            assert!(args(&bad).is_err(), "{bad}");
        }
    }

    /// The player's commands take no places (the environment's) and only the profile's settings, which build alone
    /// writes; a developer's are under `dev`.
    #[test]
    fn a_player_s_commands_take_the_profile_and_the_environment_s_places() {
        let a = args("build --profile p-0123abcd --game g --upscaler fsr4 --language fr --accept-licenses amd")
            .ok()
            .unwrap();
        assert_eq!((a.profile.as_deref(), a.language.as_deref(), a.dev), (Some("p-0123abcd"), Some("fr"), false));
        assert_eq!(args("build --profile=/p --prepare-shaders off").ok().unwrap().prepare_shaders, Some(false));
        assert!(args("build --profile /p --prepare-shaders maybe").is_err());
        for setting in ["--builds-dir output", "--builds-dir=output"] {
            let a = args(&format!("build --profile /p {setting}")).ok().unwrap();
            assert_eq!(a.flags, [(build_driver::play::BUILDS_DIR_VAR, String::from("output"))]);
        }
        assert!(args("build --profile /p --builds-dir=").is_err());
        assert_eq!(args("build --profile /p --streamline on").ok().unwrap().streamline, Some(true));
        assert_eq!(args("build --profile /p --streamline off").ok().unwrap().streamline, Some(false));
        assert!(args("build --profile /p --streamline maybe").is_err());
        assert!(
            args("dev build --game g --out o --streamline on").is_err(),
            "the profile's setting: not a developer's"
        );
        for flag in ["--out o", "--work w", "--store s", "--root r", "--cache c", "--ngx-sdk n", "--no-prepare-shaders"]
        {
            assert!(args(&format!("build --profile /p {flag}")).is_err(), "{flag}: not a player's");
        }
        assert!(args("build --game g").err().unwrap().0.contains("dev build"), "no profile: a developer's build");
        for dev in ["image --game g --work w", "index --game g --out o", "compile --work w", "prepare /g", "stamps"] {
            assert!(args(dev).err().unwrap().0.contains("developer"), "{dev}");
            assert!(args(&format!("dev {dev}")).is_ok(), "dev {dev}");
        }
    }

    /// Every command `parse` takes and `main` answers itself is in play.rs's `COMMANDS`, so under a play name
    /// (`Longshot.exe verify`) it runs the command and doesn't start the game with it.
    #[test]
    fn every_command_it_takes_is_one_play_leaves_alone() {
        let mut taken: Vec<&str> = vec![
            "build",
            "check",
            "verify",
            "steam-art",
            "doctor",
            "extract-romfs",
            "extract-models",
            "perf-report",
            "from-source",
            "sandbox-revoke",
        ];
        if cfg!(debug_assertions) {
            taken.push("panic-test");
        }
        for c in &taken {
            let said = args(c).err().map(|u| u.0).unwrap_or_default();
            assert!(!said.contains("unknown command") && !said.contains("developer"), "{c}: {said}");
        }
        taken.extend(["dev", "game", "diagnostics", "mod", "fetch", "info", "--version", "--help", "-h", "help"]);
        for c in &taken {
            assert!(play::COMMANDS.contains(c), "{c} is a command, missing from play.rs's COMMANDS");
            let exe = Path::new("/v/Longshot.exe");
            assert_eq!(play::wanted(exe, &[c.to_string()]), None, "{c}: run, not played");
        }
        // (panic-test is a debug build's alone; COMMANDS keeps it in every build so a play name never plays it)
        for c in play::COMMANDS.iter().filter(|c| {
            !c.starts_with('-') && **c != "help" && **c != "play" && (cfg!(debug_assertions) || **c != "panic-test")
        }) {
            assert!(taken.contains(c), "{c} in COMMANDS is no command parse takes");
        }
    }

    /// `from-source` compiles the third-party objects with this program again, which a launcher installs as
    /// `Longshot.exe`: that command line is one main runs as the third-party compile (not a game it plays, not a
    /// usage error) under a play name and under its own.
    #[test]
    fn from_source_s_third_party_compile_is_a_command_this_builder_runs() {
        let (src, fs, cache, set) =
            (Path::new("/c/src"), Path::new("/c/fs"), Path::new("/c/cache"), Path::new("/c/set"));
        let line: Vec<String> = from_source::third_party_args(src, fs, cache, 4, set)
            .into_iter()
            .map(|a| a.into_string().unwrap())
            .collect();
        for exe in ["/v/Longshot.exe", "/v/Longshot.x86_64", "/w/longshot-builder.exe"] {
            assert_eq!(play::wanted(Path::new(exe), &line), None, "{exe} {line:?}: run, not played");
        }
        let dev = line.first().is_some_and(|a| a == "dev");
        let a = match parse(if dev { &line[1..] } else { &line }, dev) {
            Ok(a) => a,
            Err(Usage(why)) => panic!("{line:?}: {why}"),
        };
        assert_eq!(a.command, "compile");
        assert_eq!(a.third_party_objects.as_deref(), Some(set));
        assert_eq!((a.root.as_deref(), a.work.as_deref()), (Some(src), Some(fs.join("third-party-work").as_path())));
        assert_eq!(a.flags, [("LONGSHOT_CACHE", "/c/cache".to_string())]);
        assert_eq!(a.output, Some(output::Output::Json));
    }

    #[test]
    fn mod_takes_the_builders_flags_before_the_subcommand_and_passes_the_rest_untouched() {
        let m = |s: &str| split_mod_args(&s.split_whitespace().map(String::from).collect::<Vec<_>>()).unwrap();
        let rest = |s: &str| s.split_whitespace().map(std::ffi::OsString::from).collect::<Vec<_>>();
        assert_eq!(m(""), ModArgs::default());
        let all = m("--profile /p --output=json check ./x --types");
        assert_eq!((all.profile.as_deref(), all.output), (Some("/p"), Some(output::Output::Json)));
        assert_eq!(all.rest, rest("check ./x --types"));
        assert_eq!(m("--cache /c check").rest, rest("--cache /c check"), "no --cache: the hook's argument");
        // (after the subcommand they are the subcommand's own, whatever they look like)
        let late = m("run --profile /q --output text -- --cache");
        assert_eq!((late.profile, late.output), (None, None));
        assert_eq!(late.rest, rest("run --profile /q --output text -- --cache"));
        assert_eq!(m("--output text").rest, rest(""));
        assert!(split_mod_args(&["--profile".into()]).is_err(), "a value is needed");
        assert!(split_mod_args(&["--output".into(), "xml".into()]).is_err());
    }

    #[test]
    fn mod_takes_the_builders_flags_before_mod_too() {
        let line = |s: &str| mod_line(&s.split_whitespace().map(String::from).collect::<Vec<_>>());
        let v = |s: &str| Some(s.split_whitespace().map(String::from).collect::<Vec<_>>());
        assert_eq!(line("mod installed"), v("installed"));
        assert_eq!(line("--profile /p --output json mod tags"), v("--profile /p --output json tags"));
        assert_eq!(line("--output=json --profile mod mod source list"), v("--output=json --profile mod source list"));
        assert_eq!(line("--profile /p"), None, "a play");
        assert_eq!(line("--profile /p --game g.nup mod"), None, "a play's own flag: not the mod tools");
        assert_eq!(line("--cache /c mod tags"), None, "no --cache: the cache is LONGSHOT_CACHE's");
        assert_eq!(line("build --profile /p"), None);
        assert_eq!(line(""), None);
    }

    #[test]
    fn mod_calls_the_hook_with_a_context_and_its_status() {
        use std::cell::RefCell;
        let seen = RefCell::new(None);
        let hook = |args: &[std::ffi::OsString], cx: &build_driver::modhook::BuilderCx| {
            *seen.borrow_mut() = Some((args.to_vec(), cx.profile_dir.clone(), cx.version_dir.clone(), cx.output));
            ExitCode::from(77)
        };
        let exe = Path::new("/v/longshot-builder");
        // (--output text: this run's output is decided once for the whole test process, so it is named, never taken from
        // a desktop's environment)
        let line: Vec<String> = "--output text --profile /p/ann init --x".split(' ').map(String::from).collect();
        let status = mod_cmd(exe, &line, &hook);
        assert_eq!(format!("{status:?}"), format!("{:?}", ExitCode::from(77)));
        let (args, profile, version, _) = seen.take().expect("the hook was called");
        assert_eq!(args, ["init", "--x"].map(std::ffi::OsString::from));
        // (the profile made whole: on Windows `/p/ann` is on the current drive)
        let whole = std::path::absolute("/p/ann").unwrap();
        assert_eq!((profile.as_path(), version.as_path()), (whole.as_path(), Path::new("/v")));
        // (a bad flag is a usage error: the hook is not called)
        assert_eq!(format!("{:?}", mod_cmd(exe, &["--profile".into()], &hook)), format!("{:?}", ExitCode::from(2)));
        assert!(seen.take().is_none());
    }

    #[test]
    fn a_release_s_cache_is_beside_it_unless_one_is_named() {
        let d = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../../target/test-scratch")
            .join(format!("main-portable-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        let exe = d.join("Longshot");
        let none = |_: &str| None;
        let w = |s: &str| s.split_whitespace().map(String::from).collect::<Vec<_>>();
        if cfg!(any(target_os = "linux", windows)) {
            assert!(
                installation_cache(&exe, &[], true, none).is_none(),
                "a first release uses the shared launcher cache"
            );
            std::fs::create_dir(d.join("cache")).unwrap();
            assert!(installation_cache(&exe, &[], true, none).is_none(), "an empty folder carries no cache");
            std::fs::write(d.join("cache/existing"), b"keep").unwrap();
        }
        assert_eq!(installation_cache(&exe, &[], true, none), Some(d.join("cache")), "existing portable cache");
        assert!(d.join("cache").is_dir());
        assert_eq!(installation_cache(&exe, &w("build --profile p"), true, none), Some(d.join("cache")));
        assert_eq!(
            installation_cache(&exe, &w("-- --cache x"), true, none),
            Some(d.join("cache")),
            "the game's argument"
        );
        assert_eq!(installation_cache(&exe, &[], false, none), None, "a developer's build: the per-user cache");
        assert_eq!(
            installation_cache(&exe, &w("build --profile p --cache /c"), true, none),
            Some(d.join("cache")),
            "no flag"
        );
        let set = |k: &str| (k == "LONGSHOT_CACHE").then(|| "/dev-cache".into());
        assert_eq!(installation_cache(&exe, &[], true, set), None, "dev.py's LONGSHOT_CACHE");
        let portable = d.join("Longshot");
        let version = portable.join("data/versions/nightly");
        std::fs::create_dir_all(&version).unwrap();
        std::fs::write(portable.join(".portable"), "").unwrap();
        let carried = version.join("Longshot");
        assert_eq!(installation_cache(&carried, &[], true, none), Some(portable.join("cache/longshot-builder")));
        let named = |k: &str| (k == "LONGSHOT_CACHE").then(|| "/explicit".into());
        assert_eq!(installation_cache(&carried, &[], true, named), None, "the environment's");
        for own in ["dev tools check", "--version", "help"] {
            assert_eq!(installation_cache(&exe, &w(own), true, none), None, "{own}");
        }
        assert_eq!(installation_cache(&d.join("missing/Longshot"), &[], true, none), None, "can't be made there");
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn installed_versions_use_the_launcher_work_folder_on_direct_start() {
        let home = std::env::temp_dir().join(format!("longshot-launcher-cache-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&home);
        let control = home.join("control");
        let data = home.join("data");
        let version = data.join("versions/nightly/Longshot");
        let work = home.join("chosen cache");
        std::fs::create_dir_all(version.parent().unwrap()).unwrap();
        std::fs::create_dir_all(&control).unwrap();
        let prefs = serde_json::json!({ "dataFolder": &data, "work": &work });
        std::fs::write(control.join("launcher-settings.json"), prefs.to_string()).unwrap();

        let get = |key: &str| (key == "LONGSHOT_LAUNCHER_HOME").then(|| control.clone().into_os_string());
        let expected = Some(work.join("longshot-builder"));
        assert_eq!(installation_cache(&version, &[], true, get), expected);
        assert_eq!(installation_cache(&version, &[], false, get), expected);
        assert_eq!(installation_cache(&home.join("standalone/Longshot"), &[], false, get), None);

        let explicit = |key: &str| {
            if key == "LONGSHOT_CACHE" { Some(home.join("explicit").into_os_string()) } else { get(key) }
        };
        assert_eq!(installation_cache(&version, &[], true, explicit), None);

        let portable = home.join("Longshot");
        let data = portable.join("data");
        let version = data.join("versions/nightly/Longshot");
        std::fs::create_dir_all(version.parent().unwrap()).unwrap();
        std::fs::write(portable.join(".portable"), "").unwrap();
        std::fs::write(data.join("launcher-settings.json"), prefs.to_string()).unwrap();
        assert_eq!(installation_cache(&version, &[], true, |_| None), expected);
        std::fs::remove_dir_all(home).unwrap();
    }

    #[test]
    fn a_build_for_a_profile_writes_profile_json_and_its_settings() {
        use build_driver::play::Profile;
        // (whole, as profile_of makes the profile's path: Windows' resolves the `..`, Unix's keeps it)
        let d = std::path::absolute(
            Path::new(env!("CARGO_MANIFEST_DIR"))
                .join("../../../target/test-scratch")
                .join(format!("main-profile-{}", std::process::id())),
        )
        .unwrap();
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        std::fs::write(d.join("g.nup"), b"nup").unwrap();
        let (exe, prof) = (d.join("version/longshot-builder"), d.join("profile-ann"));
        let line = |s: String| args(&s).ok().unwrap();
        // (no profile.json and no --game: said)
        let a = line(format!("build --profile {}", prof.display()));
        assert!(profile_of(&a, &exe).unwrap_err().contains("--game"));
        let a = line(format!("build --profile {} --game {}", prof.display(), d.join("missing.nup").display()));
        assert!(profile_of(&a, &exe).is_err(), "a copy that is not one");
        let a = line(format!(
            "build --profile {} --game {} --upscaler fsr4 --language fr --prepare-shaders off",
            prof.display(),
            d.join("g.nup").display()
        ));
        let (version, dir, p) = profile_of(&a, &exe).unwrap();
        assert_eq!((version, dir), (d.join("version"), prof.clone()));
        let read = Profile::read(&prof).unwrap().unwrap();
        assert_eq!(read, p);
        assert_eq!(
            (read.game.as_deref(), read.upscalers.as_slice(), read.language.as_deref(), read.prepare_shaders),
            (Some(d.join("g.nup").as_path()), &[Upscaler::Fsr4][..], Some("fr"), false)
        );
        // (again with nothing given: the profile's, nothing written)
        let a = line(format!("build --profile {}", prof.display()));
        assert_eq!(profile_of(&a, &exe).unwrap().2, read);
        std::fs::remove_dir_all(&d).unwrap();
    }

    /// The profile's choice of NVIDIA Streamline: written by `build --streamline on|off` (a launcher's), read from the
    /// profile by a build and a repair, by its folder as by a launcher's id; an installation's launcher-instance.json
    /// says none (an earlier one's `streamline`, whatever it is, not read).
    #[test]
    fn the_profile_s_streamline_choice_is_written_by_build_and_read_by_a_build_or_a_repair_by_folder_or_id() {
        let d = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../../target/test-scratch")
            .join(format!("main-profile-sl-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        let (exe, profiles) = (d.join("version/Longshot.exe"), d.join("profiles"));
        let prof = profiles.join("default");
        std::fs::create_dir_all(&prof).unwrap();
        std::fs::create_dir_all(d.join("version")).unwrap();
        std::fs::write(d.join("g.nup"), b"nup").unwrap();
        let file = serde_json::json!({"v": 1, "game": d.join("g.nup"), "upscalers": ["dlss"]});
        std::fs::write(prof.join("profile.json"), file.to_string()).unwrap();
        let line = |s: &str| args(s).ok().unwrap();
        let on_disk = || -> serde_json::Value {
            serde_json::from_slice(&std::fs::read(prof.join("profile.json")).unwrap()).unwrap()
        };
        let folder = prof.display().to_string();
        assert!(!profile_of(&line(&format!("build --profile {folder}")), &exe).unwrap().2.streamline, "none said");
        assert!(profile_of(&line(&format!("build --profile {folder} --streamline on")), &exe).unwrap().2.streamline);
        assert_eq!(on_disk()["streamline"], true, "written in profile.json");
        let s = serde_json::json!({"format": 1, "profiles": profiles, "cache": d.join("cache"), "upscalers": ["dlss"],
                                   "streamline": "yes"});
        std::fs::write(d.join("version/launcher-instance.json"), s.to_string()).unwrap();
        // (a launcher's Rebuild is a build --profile, its repair a verify --repair --profile: the profile's choice, as
        // its play takes it, so a Rebuild keeps the runtime its play put there)
        for command in [
            format!("build --profile {folder}"),
            format!("verify --repair --profile {folder}"),
            "build --profile default".to_string(),
            "verify --repair --profile default".to_string(),
        ] {
            assert!(profile_of(&line(&command), &exe).unwrap().2.streamline, "{command}");
        }
        assert!(!profile_of(&line("build --profile default --streamline off"), &exe).unwrap().2.streamline);
        assert!(on_disk().get("streamline").is_none(), "off: the key taken out");
        std::fs::remove_dir_all(&d).unwrap();
    }

    /// An installed version's version.json selects the upscalers (#2791), the profile keeps the Streamline choice and
    /// its receipt: Streamline's runtime is wanted when the version has DLSS, whatever upscalers the shared profile
    /// last held, and never for a version without DLSS.
    #[test]
    fn an_installed_version_s_dlss_and_the_profile_s_streamline_choice_decide_streamline_together() {
        let d = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../../target/test-scratch")
            .join(format!("main-installed-sl-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        let (version, prof) = (d.join("version"), d.join("profile"));
        let exe = version.join("Longshot.exe");
        std::fs::create_dir_all(&prof).unwrap();
        std::fs::create_dir_all(&version).unwrap();
        std::fs::write(d.join("g.nup"), b"nup").unwrap();
        let folder = prof.display().to_string();
        let line = |s: &str| args(s).ok().unwrap();
        for (dlss, held) in [(true, serde_json::json!([])), (false, serde_json::json!(["dlss"]))] {
            let record = serde_json::json!({"format": 1, "id": "v", "version": "nightly-1-aabbccdd", "dlss": dlss,
                                            "fsr": false, "xess": false});
            std::fs::write(version.join("version.json"), record.to_string()).unwrap();
            let file = serde_json::json!({"v": 1, "game": d.join("g.nup"), "upscalers": held, "streamline": true,
                                          "licenses": {"streamline": build_driver::runtimes::SL_PIN}});
            std::fs::write(prof.join("profile.json"), file.to_string()).unwrap();
            for command in [format!("build --profile {folder}"), format!("verify --repair --profile {folder}")] {
                let p = profile_of(&line(&command), &exe).unwrap().2;
                let want = if dlss { vec![build_driver::Upscaler::Dlss] } else { vec![] };
                assert_eq!(p.upscalers, want, "{command}: the version's upscalers");
                assert!(p.streamline, "{command}: the profile's choice");
                assert_eq!(p.streamline_wanted(), dlss && cfg!(windows), "{command}, the version's dlss {dlss}");
            }
        }
        std::fs::remove_dir_all(&d).unwrap();
    }

    /// recomplauncher.json's prepare (RecompLauncher's build step) is a command line this program takes, with every
    /// tick of its options at once, and says RecompLauncher's progress lines.
    #[test]
    fn recomplauncher_s_build_step_is_a_command_line_it_takes() {
        let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../recomplauncher.json");
        let m: serde_json::Value = serde_json::from_str(&std::fs::read_to_string(path).unwrap()).unwrap();
        let fill = |v: &serde_json::Value| -> Vec<String> {
            v.as_array()
                .unwrap()
                .iter()
                .map(|a| {
                    let a = a.as_str().unwrap().replace("{input:game}", "/g/Game.nup");
                    a.replace("{install}", "/i").replace("{config}", "/c")
                })
                .collect()
        };
        let mut line = fill(&m["prepare"]["args"]);
        for o in m["prepare"]["options"].as_array().unwrap() {
            line.extend(fill(&o["args"]));
        }
        let a = parse(&line, false).ok().unwrap_or_else(|| panic!("{line:?} is not taken"));
        assert_eq!((a.command.as_str(), a.profile.as_deref()), ("build", Some("/c/Longshot")));
        assert_eq!(format(&a), Format::Lines);
        let options = m["prepare"]["options"].as_array().unwrap();
        let upscalers = options.iter().filter(|o| o["args"][0] == "--upscaler").count();
        assert_eq!(a.upscalers.map(|u| u.len()), Some(upscalers));
        // (Compile shaders: Most in prepare's own line, All when its option, after it, is ticked: the last one taken)
        assert_eq!(a.compile_shaders, Some(CompileShaders::All));
        let own = parse(&fill(&m["prepare"]["args"]), false).ok().expect("prepare's own line is taken");
        assert_eq!(own.compile_shaders, Some(CompileShaders::Most));
        let programs: Vec<&str> =
            m["prepare"]["program"].as_array().unwrap().iter().map(|p| p.as_str().unwrap()).collect();
        assert_eq!(programs, play::NAMES, "the names the release's zip holds it by");
        let name = Path::new(programs[0]);
        assert!(play::wanted(name, &line).is_none(), "by that name, prepare's line is still a build");
        // (start: the same program, which plays by its name with no command; Easy Setup or not, it is what runs)
        let start: Vec<&str> = m["start"]["program"].as_array().unwrap().iter().map(|p| p.as_str().unwrap()).collect();
        assert_eq!(start, programs, "the one program players start, and the one that builds");
        // (its arguments: the same profile as prepare's)
        let start_args = fill(&m["start"]["args"]);
        assert_eq!(start_args, ["--profile", "/c/Longshot"]);
        assert_eq!(play::wanted(name, &start_args), Some(start_args.clone()));
        assert!(play::wanted(name, &[]).is_some());
        assert_eq!(m["exit_codes"][play::NOT_BUILT.to_string()].as_str().map(|t| t.contains("Easy Setup")), Some(true));
        assert!(m["exit_codes"][play::FAILED.to_string()].as_str().unwrap().contains(play::LOG));
        assert!(m["exit_codes"][single::IN_USE.to_string()].as_str().unwrap().contains("already running"));
        // (the version folder's default game folder, the profile's saves)
        // (the manifest's paths with `/` on every system, which Windows takes too)
        let slashed = |p: &Path| p.to_string_lossy().replace('\\', "/");
        let game = build_driver::play::game_folder(Path::new("{install}"), None);
        assert_eq!(m["folders"]["game"][0]["path"], slashed(&game));
        assert_eq!(m["prepare"]["done"][0], slashed(&game.join(build_driver::folder::RECORD_FILE)));
        let saves = build_driver::play::saves(Path::new("{config}/Longshot"));
        assert_eq!(m["saves"][0], slashed(&saves.join("save")));
    }
}
