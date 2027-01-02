//! The links: the game's executable and the renderer's module, each skipped when what it reads and writes is as the
//! last link left it; and the checks after them (the image's reach, the module's unresolved symbols).
//!
//! A link's record, `<output>.linkkey` beside it after a link that succeeded: the key (the command, the compiler's
//! identity, each object's key from its stamp, the contents of the other files it names), every file the linker itself
//! read as it says (the libraries found by search path, the C runtime's archives) by size and time, the linker program,
//! and the outputs (the binary and its map) by size, time and id. Any of them changed, or no record (a failed link, a
//! linker that does not list what it reads), links again. Delete the record to link again by hand.

use crate::state::Stat;
use build_core::{Error, Result};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Child, ExitStatus, Stdio};
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::mpsc::{Receiver, channel};
use std::time::{Duration, Instant};

/// The record's format.
const RECORD: u32 = 2;

#[derive(Serialize, Deserialize, PartialEq)]
struct Record {
    record: u32,
    key: String,
    linker: Vec<(PathBuf, Stat)>,
    outputs: Vec<(PathBuf, Stat)>,
    inputs: Vec<(PathBuf, Stat)>,
}

/// What a failed link's text ends with when [`Linked::input_left_out`]: the driver keeps the objects then.
pub const INPUT_LEFT_OUT: &str = "the linker left out a file it was given: the objects are not at fault";

/// How long a linker may do nothing on an Xbox before it is stopped as one that hangs, the time the console suspends the app not
/// counted. It was all it might run, as it took 104 to 384 s on players' Series S; but one that reads 1 GB from a slow USB drive and
/// writes 800 MB back is not one that hangs, and was at it for over a quarter of an hour on a Series X (issue 43).
const CONSOLE_LINK_LIMIT: Duration = Duration::from_secs(20 * 60);
/// How long one that works may run there.
const CONSOLE_LINK_MOST: Duration = Duration::from_secs(2 * 60 * 60);
/// How long a linker may do nothing there, and give none of the game, before the next is started ([`Limits`]). On a Series X it worked for
/// a minute, the time a whole link takes on a Series S, and then stood still for good, on its own drive as well (issue 43). One thread
/// was no cure: it stood still seven times in a row with one, and the eighth linked in 15 s. As one with one thread had 20 minutes, the
/// player closed the app each time, after three to six. So the next writes the game another way as well ([`pour`]).
const CONSOLE_LINK_STUCK: Duration = Duration::from_secs(2 * 60);
/// The same once it has begun to write the game: it uses no processor time while the drive takes 800 MB from it, and that may be
/// all it waits for. At 2 MB a second that is 7 minutes.
const CONSOLE_LINK_WRITES: Duration = Duration::from_secs(9 * 60);
/// How long one that was stopped may take to be gone there. What waits for the drive in the system itself ends once the drive is
/// done, and not before: a Series X's build ended 20 s after such a stop, telling the player to restart the console, and the next
/// build went through (issue 47).
const CONSOLE_LINK_GONE: Duration = Duration::from_secs(10 * 60);
/// The same for the first linker of a build, when there is memory for another beside it ([`BESIDE_MB`]). Issue 47's game was on the
/// console's own drive, too quick to be all that its linker waited for, so more time alone may not be enough.
const CONSOLE_LINK_BESIDE: Duration = Duration::from_secs(2 * 60);
const BESIDE_MB: u64 = 2048;

/// How long the linkers of a build may run.
#[derive(Clone, Copy)]
struct Limits {
    console: bool,
    /// The linker is run itself, not by the compiler: its objects can go to it as one file ([`bundled`]).
    direct: bool,
    /// Doing nothing, all but the last one: the next then works another way. `None`: there is no next.
    stuck: Option<Duration>,
    /// The same for one that has begun to write its output.
    writes: Duration,
    /// Being gone, once stopped.
    gone: Duration,
    /// The same when the next may run beside it.
    beside: Duration,
    stop: fn(&mut Child),
    /// Doing nothing, the last one, or the only one.
    idle: Duration,
    /// In all.
    most: Duration,
}

impl Limits {
    fn here() -> Limits {
        if crate::pace::Pace::from_env().console() {
            let (idle, most) = (CONSOLE_LINK_LIMIT, CONSOLE_LINK_MOST);
            let (writes, gone, beside) = (CONSOLE_LINK_WRITES, CONSOLE_LINK_GONE, CONSOLE_LINK_BESIDE);
            let (direct, stuck) = (cfg!(windows), Some(CONSOLE_LINK_STUCK));
            return Limits { console: true, direct, stuck, writes, gone, beside, stop, idle, most };
        }
        let limit = crate::compile::UNIT_LIMIT;
        let gone = Duration::from_secs(20);
        let direct = cfg!(windows);
        Limits {
            console: false,
            direct,
            stuck: None,
            writes: limit,
            gone,
            beside: gone,
            stop,
            idle: limit,
            most: limit,
        }
    }
}

/// How far a linker that was stopped had come with `output`. lld writes it under another name beside it (`.tmp1a2b3c4`), and
/// gives it its own once all of it is there.
#[derive(Debug, PartialEq)]
enum Came {
    Nothing,
    Writing(u64),
    Written,
}

fn came(output: &Path, began: std::time::SystemTime) -> Came {
    let begun = output.file_name().map(|n| format!("{}.tmp", n.to_string_lossy()));
    let beside = output.parent().and_then(|d| std::fs::read_dir(d).ok()).into_iter().flatten().flatten();
    let part = beside
        .filter(|e| begun.as_ref().is_some_and(|b| e.file_name().to_string_lossy().starts_with(b.as_str())))
        .filter_map(|e| e.metadata().ok())
        .map(|m| m.len())
        .max();
    match part {
        Some(n) => Came::Writing(n >> 20),
        None if std::fs::metadata(output).and_then(|m| m.modified()).is_ok_and(|t| t >= began) => Came::Written,
        None => Came::Nothing,
    }
}

/// What a linker gives on its standard output (`-o -`), written to a file by a thread of the builder's.
///
/// lld writes its output through a mapping of the whole file, and at the end unmaps 800 MB and flushes them, in the system itself: a
/// linker that waits there uses no processor time and can't be stopped (issue 47), which is how those that stood still looked. To
/// its standard output it writes what it holds in memory instead. It then never waits for the drive, only for this pipe, which a
/// stopped one lets go of; and what has come is a sign of life.
struct Poured {
    got: Arc<AtomicU64>,
    over: Receiver<std::io::Result<()>>,
}

/// How much goes to the drive before it is asked to have it: what it lacks is memory the console is short of.
const POUR_SYNC: u64 = 64 << 20;

fn pour(mut from: impl std::io::Read + Send + 'static, mut to: std::fs::File) -> Poured {
    use std::io::Write;
    let got = Arc::new(AtomicU64::new(0));
    let (say, over) = channel();
    let (count, failed) = (got.clone(), say.clone());
    let run = move || {
        let mut buf = vec![0; 1 << 20];
        let mut late = 0;
        let mut copy = || -> std::io::Result<()> {
            loop {
                let n = match from.read(&mut buf) {
                    Ok(0) => break,
                    Ok(n) => n,
                    Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                    Err(e) => return Err(e),
                };
                to.write_all(&buf[..n])?;
                count.fetch_add(n as u64, Ordering::Relaxed);
                late += n as u64;
                if late >= POUR_SYNC {
                    (late, _) = (0, to.sync_data());
                }
            }
            let _ = to.sync_data();
            Ok(())
        };
        let end = copy();
        drop(to); // (it gets its name next)
        let _ = say.send(end);
    };
    if let Err(e) = std::thread::Builder::new().name("link output".into()).spawn(run) {
        let _ = failed.send(Err(e));
    }
    Poured { got, over }
}

impl Poured {
    fn so_far(&self) -> u64 {
        self.got.load(Ordering::Relaxed)
    }

    /// Waits for all of it to be in the file, for as long as more comes within `idle`.
    fn finish(&self, idle: Duration) -> std::io::Result<()> {
        loop {
            let before = self.so_far();
            match self.over.recv_timeout(idle) {
                Ok(end) => return end,
                Err(_) if self.so_far() > before => {}
                Err(_) => return Err(std::io::Error::other("the drive did not take it")),
            }
        }
    }
}

/// Whether `path` is a PE image with all its sections in the file.
fn whole_image(path: &Path) -> bool {
    use std::io::Read;
    let read = || -> Option<bool> {
        let mut head = Vec::new();
        let f = std::fs::File::open(path).ok()?;
        let len = f.metadata().ok()?.len();
        f.take(64 << 10).read_to_end(&mut head).ok()?;
        let u16le = |i: usize| head.get(i..i + 2).map(|b| usize::from(u16::from_le_bytes([b[0], b[1]])));
        let u32le = |i: usize| head.get(i..i + 4).and_then(|b| Some(u32::from_le_bytes(b.try_into().ok()?)));
        let pe = u32le(0x3C)? as usize;
        if !head.starts_with(b"MZ") || head.get(pe..pe + 4)? != b"PE\0\0" {
            return Some(false);
        }
        let (sections, table) = (u16le(pe + 6)?, pe + 24 + u16le(pe + 20)?);
        let mut end = 0;
        for at in (0..sections).map(|i| table + i * 40) {
            end = end.max(u64::from(u32le(at + 16)?) + u64::from(u32le(at + 20)?));
        }
        Some(sections > 0 && end <= len)
    };
    read().unwrap_or(false)
}

/// Takes away what linkers that were stopped left of `output` beside it (800 MB each).
fn clear_parts(output: &Path) {
    let begun = output.file_name().map(|n| format!("{}.tmp", n.to_string_lossy()));
    let beside = output.parent().and_then(|d| std::fs::read_dir(d).ok()).into_iter().flatten().flatten();
    for e in beside.filter(|e| begun.as_ref().is_some_and(|b| e.file_name().to_string_lossy().starts_with(b.as_str())))
    {
        let _ = std::fs::remove_file(e.path());
    }
}

/// The file that is there while a console's linker runs. Still there at the next build: the app was closed, or the console restarted,
/// before that linker ended, as a player did with each of three that stood still. The next has one thread from the start.
fn began_path(output: &Path) -> PathBuf {
    PathBuf::from(format!("{}.linking", output.display()))
}

/// How a linker ended.
#[derive(Debug, PartialEq)]
enum End {
    Itself(ExitStatus),
    /// Stopped, and gone.
    Stopped,
    /// Stopped, and still there: it waits in the system itself.
    Stays,
}

/// What [`ended`] goes by: doing nothing for `idle` (`writes` once its output is begun), `most` in all, and `gone` to be gone.
struct Watch<'a> {
    idle: Duration,
    writes: Duration,
    most: Duration,
    gone: Duration,
    /// Whether it has begun to write its output, and how much is there: more is a sign of life.
    writing: &'a dyn Fn() -> Option<u64>,
    /// Told the process that is about to be stopped.
    stopping: &'a dyn Fn(u32),
    stop: fn(&mut Child),
}

/// Waits for `child` to end; one that did nothing for too long is stopped, and any after `most`. `said`: each minute, how long it
/// has run and how long it did nothing. `None`: the system does not tell (wine says 0 for every other process), and it may be twice as long.
fn ended(child: &mut Child, w: &Watch, said: &mut dyn FnMut(Duration, Option<Duration>)) -> std::io::Result<End> {
    let mut ran = crate::compile::Ran::new(Instant::now());
    let (mut used, mut worked_at, mut looked_at) = (Duration::ZERO, Duration::ZERO, Duration::ZERO);
    let mut told = 0;
    let mut writes = None;
    let mut stopped_at: Option<Duration> = None;
    loop {
        if let Some(s) = child.try_wait()? {
            return Ok(if stopped_at.is_some() { End::Stopped } else { End::Itself(s) });
        }
        let now = ran.read(Instant::now());
        if now >= looked_at + Duration::from_secs(1).min(w.idle / 4) {
            looked_at = now;
            // (a clock tick or two: less may be the asking itself)
            if let Some(t) = build_core::processor_time(child.id()).filter(|t| *t >= used + Duration::from_millis(30)) {
                (used, worked_at) = (t, now);
            }
            if now - worked_at > w.idle / 2 {
                let there = (w.writing)();
                if there > writes {
                    worked_at = now;
                }
                writes = there;
            }
        }
        if now.as_secs() / 60 > told {
            told = now.as_secs() / 60;
            said(now, (!used.is_zero()).then(|| now - worked_at));
        }
        let idle = if writes.is_some() { w.idle.max(w.writes) } else { w.idle };
        match stopped_at {
            Some(at) if now - at > w.gone => return Ok(End::Stays),
            Some(_) => {}
            // (every linker has worked at first: no time at all is one not told)
            None if now - worked_at > if used.is_zero() { idle * 2 } else { idle } || now > w.most => {
                (w.stopping)(child.id());
                (w.stop)(child);
                stopped_at = Some(now);
            }
            None => {}
        }
        std::thread::sleep(Duration::from_millis(50));
    }
}

fn stop(child: &mut Child) {
    let _ = child.kill();
}

/// Whether `output` was linked, and none of its later links was stopped or failed (a link takes its record away as it begins).
pub fn linked_before(output: &Path) -> bool {
    record_path(output).is_file() && output.is_file()
}

fn record_path(output: &Path) -> PathBuf {
    PathBuf::from(format!("{}.linkkey", output.display()))
}

/// What a link's text ends with when its linker was stopped: the driver keeps the objects then too.
pub const HUNG: &str = "the linker did not end and was stopped as one that hangs";

/// What a link said, and whether it ran.
#[derive(Debug)]
pub struct Linked {
    /// It succeeded (or was not needed).
    pub ok: bool,
    /// It was not run: everything was as the last link left it.
    pub skipped: bool,
    /// Its output, both streams, without the linker's list of what it read.
    pub said: String,
    /// The library it passed over, though what it then lacked is in there ([`library_left_out`]).
    library: Option<PathBuf>,
}

impl Linked {
    /// The linker passed over one of the files it was given, taking it for one it had read ([`bundled`]):
    /// the C runtime's own start-up object lacks its symbols (issue 13: a library of the toolchain), nothing is named
    /// but the exports themselves (issue 15: all the game's objects; with one of them read, what it calls would be
    /// named), or nothing but imports (an import library).
    pub fn input_left_out(&self) -> bool {
        let undefined = self.undefined();
        let all = |has: &str| !undefined.is_empty() && undefined.iter().all(|l| l.contains(has));
        !undefined.is_empty() && (self.said.contains("dllcrt2.o:(") || self.said.contains("dllcrt2.o):("))
            || self.objects_left_out()
            || self.library.is_some()
            || all("undefined symbol: __declspec(dllimport)")
            || all("undefined symbol: __imp_")
    }

    /// The file left out is the one with all the objects: nothing is named but the exports.
    fn objects_left_out(&self) -> bool {
        let undefined = self.undefined();
        !undefined.is_empty() && undefined.iter().all(|l| l.contains("<root>: undefined symbol"))
    }

    /// The undefined symbols it named, each once, sorted.
    pub fn undefined(&self) -> Vec<String> {
        let mut v: Vec<String> =
            self.said.lines().filter(|l| l.contains("undefined symbol")).map(|l| l.trim().to_string()).collect();
        v.sort();
        v.dedup();
        v
    }
}

/// The names in an archive's symbol table (GNU's, or its 64-bit form), its first member.
fn archive_names(path: &Path) -> Option<Vec<u8>> {
    use std::io::Read;
    let mut f = std::fs::File::open(path).ok()?;
    let mut head = [0; 68];
    f.read_exact(&mut head).ok()?;
    let name = std::str::from_utf8(&head[8..24]).ok()?.trim_end();
    let wide = match name {
        "/" => 4,
        "/SYM64/" => 8,
        _ => return None,
    };
    let size: u64 = std::str::from_utf8(&head[56..66]).ok()?.trim().parse().ok()?;
    let mut table = Vec::new();
    (head.starts_with(b"!<arch>\n") && size < 256 << 20).then(|| f.take(size).read_to_end(&mut table))?.ok()?;
    let count = table.get(..wide)?.iter().fold(0usize, |n, &b| n << 8 | usize::from(b));
    table.get(wide.checked_add(count.checked_mul(wide)?)?..).map(<[u8]>::to_vec)
}

/// The library of the linker command `args` that has a symbol the linker called undefined: it left that file out, as it does with one it
/// could not open ([`bundled`]). A Series X's update ended so: the names were all in the game's Rust, the builder took the objects for the
/// fault, and compiled all 623 again for over an hour.
fn library_left_out(linked: &Linked, args: &[String]) -> Option<PathBuf> {
    let undefined = linked.undefined();
    let missing: std::collections::HashSet<&[u8]> = undefined
        .iter()
        .filter_map(|l| l.split("undefined symbol: ").nth(1))
        .map(|n| {
            n.trim_start_matches("__declspec(dllimport) ").split_whitespace().next().unwrap_or_default().as_bytes()
        })
        .filter(|n| !n.is_empty())
        .collect();
    if missing.is_empty() {
        return None;
    }
    let folders: Vec<&str> = args.iter().filter_map(|a| a.strip_prefix("-L")).filter(|d| !d.is_empty()).collect();
    let file = |a: &String| match a.strip_prefix("-l") {
        Some(n) => folders
            .iter()
            .flat_map(|d| [format!("lib{n}.dll.a"), format!("lib{n}.a")].map(|f| Path::new(d).join(f)))
            .find(|p| p.is_file()),
        None => (!a.starts_with('-') && (a.ends_with(".a") || a.ends_with(".lib"))).then(|| PathBuf::from(a)),
    };
    args.iter()
        .skip(1)
        .filter_map(file)
        .find(|p| archive_names(p).is_some_and(|names| names.split(|&b| b == 0).any(|n| missing.contains(n))))
}

fn stats(paths: &[PathBuf]) -> Option<Vec<(PathBuf, Stat)>> {
    paths.iter().map(|p| Stat::of(p).map(|s| (p.clone(), s))).collect()
}

/// What follows an option's name: after its first `=`, or its first `:` that is not a Windows drive's (`/map:C:/x`
/// gives `C:/x`; `C:/w/x.exe` and `-Wl,--out-implib,C:/w/x.lib` give nothing, a drive's letter being alone before it
/// and a separator after it).
fn option_value(arg: &str) -> Option<&str> {
    let b = arg.as_bytes();
    let drive = |i: usize| {
        i >= 1
            && b[i - 1].is_ascii_alphabetic()
            && (i == 1 || !b[i - 2].is_ascii_alphanumeric())
            && matches!(b.get(i + 1), Some(b'/' | b'\\'))
    };
    let at = (0..b.len()).find(|&i| b[i] == b'=' || (b[i] == b':' && !drive(i)))?;
    Some(&arg[at + 1..])
}

/// The objects of the command's response files, and the other existing files it names (not its outputs).
fn link_inputs(cmd: &[String], output: &Path) -> (Vec<PathBuf>, Vec<PathBuf>) {
    let (mut objs, mut others) = (Vec::new(), Vec::new());
    for arg in cmd {
        // Skip the output before a Windows drive colon can be parsed as an option delimiter.
        if Path::new(arg) == output {
            continue;
        }
        if let Some(rsp) = arg.strip_prefix('@').filter(|r| Path::new(r).is_file()) {
            if let Ok(text) = std::fs::read_to_string(rsp) {
                objs.extend(
                    text.lines().map(|l| l.trim().trim_matches('"')).filter(|l| !l.is_empty()).map(PathBuf::from),
                );
            }
            others.push(PathBuf::from(rsp));
            continue;
        }
        // (a file inside an option: -Xlink=/order:@<file>, --symbol-ordering-file=<file>; a whole argument too)
        let inner =
            option_value(arg.strip_prefix("-Xlink=").unwrap_or(arg)).map(|v| v.trim_start_matches('@').to_string());
        for p in [Some(arg.clone()), inner].into_iter().flatten() {
            let path = Path::new(&p);
            if path.is_file() && path != output && !p.ends_with(".map") {
                others.push(path.to_path_buf());
                break;
            }
        }
    }
    (objs, others)
}

/// The maps the command asks for: `-Map=<file>` (lld), `/map:<file>` (lld-link, and lld's MinGW driver).
fn link_maps(cmd: &[String]) -> Vec<PathBuf> {
    cmd.iter()
        .filter_map(|a| {
            let a = a.strip_prefix("-Xlink=").unwrap_or(a);
            let lower = a.to_lowercase();
            ["--map=", "-map=", "/map:"].iter().find_map(|p| lower.starts_with(p).then(|| PathBuf::from(&a[p.len()..])))
        })
        .collect()
}

fn link_key(cmd: &[String], output: &Path, compiler_id: &str) -> Option<String> {
    let mut k = build_core::key::Key::new();
    k.text("command", &cmd.join("\0")).text("compiler", compiler_id);
    let (objs, others) = link_inputs(cmd, output);
    for obj in objs {
        let stamp = crate::compile::stamp_of(&obj);
        match std::fs::read_to_string(&stamp) {
            Ok(key) => k.text(&obj.to_string_lossy(), &key),
            Err(_) => {
                let s = Stat::of(&obj)?;
                k.text(&obj.to_string_lossy(), &format!("{} {}", s.0, s.1))
            }
        };
    }
    for p in others {
        k.part(&p.to_string_lossy(), std::fs::read(&p).ok()?.as_slice());
    }
    Some(k.hex())
}

/// What makes the linker list every file it reads, for the compiler's target (`-dumpmachine`); `None` for a target
/// this does not know (that link keeps no record and always runs).
fn link_trace(cmd: &[String]) -> Option<Vec<String>> {
    let mut probe = crate::toolchain::clang(&cmd[0]);
    probe.args(cmd.iter().filter(|a| a.starts_with("--target="))).arg("-dumpmachine");
    let out = build_core::child::output(&mut probe).ok().filter(|o| o.status.success())?;
    let t = String::from_utf8_lossy(&out.stdout).trim().to_lowercase();
    if t.contains("msvc") {
        Some(vec!["-Xlinker".into(), "/verbose".into()])
    } else if t.contains("mingw") || t.contains("windows") {
        // (no link trace on Windows/MinGW, so no input list for the key: the link always runs, never skipped as
        // unchanged)
        None
    } else if t.contains("linux") {
        Some(vec!["-Wl,--trace".into()])
    } else {
        None
    }
}

/// lld's verbose lines that are its list (files read, members taken, directives, the command its MinGW driver made).
fn is_verbose(line: &str) -> bool {
    let l = line.trim();
    let after = ["ld.lld: ", "ld.lld.exe: ", "lld-link: ", "lld-link.exe: ", "lld: ", "lld.exe: "]
        .iter()
        .find_map(|p| l.strip_prefix(p));
    after.is_some_and(|r| r.starts_with("Reading ") || r.starts_with("Loaded ") || r.starts_with("Directives: "))
        || l.starts_with("lld-link -lldmingw ")
        || l.starts_with("lld-link.exe -lldmingw ")
}

/// The files a link's own list names, and the rest of its output. An archive's member counts as its archive; a line
/// that names no file that exists is output, not the list.
fn traced_files(text: &str) -> (Vec<PathBuf>, String) {
    let (mut files, mut rest) = (Vec::new(), Vec::new());
    for line in text.lines() {
        let s = line.trim();
        let mut name = [
            "ld.lld: Reading ",
            "ld.lld.exe: Reading ",
            "lld-link: Reading ",
            "lld-link.exe: Reading ",
            "lld: Reading ",
        ]
        .iter()
        .find_map(|p| s.strip_prefix(p))
        .unwrap_or(s);
        // (GNU ld's -t: a library by its -l name, then the file it found)
        if name.starts_with("-l")
            && let Some((_, f)) = name.split_once(" (")
        {
            name = f.strip_suffix(')').unwrap_or(f);
        }
        let mut path = name.to_string();
        if let Some(open) = name.rfind('(').filter(|_| name.ends_with(')'))
            && Path::new(&name[..open]).is_file()
        {
            path = name[..open].to_string();
        }
        if !path.is_empty() && Path::new(&path).is_file() {
            files.push(std::path::absolute(&path).unwrap_or_else(|_| PathBuf::from(&path)));
        } else if !is_verbose(s) {
            rest.push(line);
        }
    }
    let mut r = rest.join("\n");
    if !rest.is_empty() {
        r.push('\n');
    }
    (files, r)
}

/// The linker the compiler runs for this command (`-###`'s last command's first word).
fn link_program(cmd: &[String]) -> Option<PathBuf> {
    let out = build_core::child::output(crate::toolchain::clang(&cmd[0]).args(&cmd[1..]).arg("-###")).ok()?;
    let err = String::from_utf8_lossy(&out.stderr);
    let line = err.lines().rev().find(|l| l.trim_start().starts_with('"'))?;
    let prog = line.trim_start()[1..].split('"').next()?.to_string();
    // (Windows: clang names ld.lld without its .exe)
    [PathBuf::from(&prog), PathBuf::from(format!("{prog}.exe"))]
        .into_iter()
        .chain(crate::toolchain::which(&prog))
        .find(|p| p.is_file())
}

/// The words of one of `-###`'s lines, each in double quotes with `\` before a `\`, a `"` or a `$` of its own.
fn quoted_words(line: &str) -> Vec<String> {
    let (mut words, mut word, mut chars) = (Vec::new(), None::<String>, line.chars());
    while let Some(c) = chars.next() {
        match (&mut word, c) {
            (None, '"') => word = Some(String::new()),
            (None, _) => {}
            (Some(_), '"') => words.extend(word.take()),
            (Some(w), '\\') => w.extend(chars.next()),
            (Some(w), c) => w.push(c),
        }
    }
    words
}

/// The linker command the compiler would run, from `-###`'s last quoted line.
fn direct_link_command(cmd: &[String]) -> Option<Vec<String>> {
    let out = build_core::child::output(crate::toolchain::clang(&cmd[0]).args(&cmd[1..]).arg("-###")).ok()?;
    let err = String::from_utf8_lossy(&out.stderr);
    let args = quoted_words(err.lines().rev().find(|l| l.trim_start().starts_with('"'))?);
    (args.len() >= 2).then_some(args)
}

/// An argument as a line of a response file the linker reads by Windows' rules: a `\` is itself, but before a `"`.
fn response_line(arg: &str) -> String {
    if !arg.is_empty() && !arg.contains([' ', '\t', '"']) {
        return arg.to_string();
    }
    let mut out = String::from("\"");
    let mut slashes = 0;
    for c in arg.chars() {
        if c == '"' {
            out.extend(std::iter::repeat_n('\\', slashes + 1));
        }
        slashes = if c == '\\' { slashes + 1 } else { 0 };
        out.push(c);
    }
    out.extend(std::iter::repeat_n('\\', slashes));
    out.push('"');
    out
}

/// Whether `program` is lld's MinGW driver, which [`bundled`]'s options are for (not lld-link).
fn is_ld_lld(program: &str) -> bool {
    let name = program.rsplit(['/', '\\']).next().unwrap_or(program).to_ascii_lowercase();
    name == "ld.lld" || name == "ld.lld.exe"
}

/// The objects of a direct linker command: `objects` (the response file's), and those the compiler adds of its own (the C
/// runtime's start-up, dllcrt2.o), in the command's order.
fn direct_objects(args: &[String], objects: &[PathBuf]) -> Vec<PathBuf> {
    let set: std::collections::HashSet<&Path> = objects.iter().map(PathBuf::as_path).collect();
    let runtime = |a: &str| a.ends_with(".o") && !a.starts_with('-') && Path::new(a).is_file();
    // (after -o: the output, whatever its name)
    (1..args.len())
        .filter(|&i| args[i - 1] != "-o" && (set.contains(Path::new(&args[i])) || runtime(&args[i])))
        .map(|i| PathBuf::from(&args[i]))
        .collect()
}

/// `args` with its objects ([`direct_objects`]) given as one archive taken whole, `archive`, ahead of every other file.
///
/// lld's COFF linker starts a thread for every file on its command line (`std::async` in `createFutureForFile`), each
/// with a 16 MB stack and its file open. The game is over 600 objects, and an Xbox app has not the room: a thread that
/// can't start ends the linker (`thread constructor failed`, exception 0x20474343; its stack names libc++'s console
/// writer only because that is the nearest exported name). One archive is one file and one thread.
///
/// And lld 23 leaves out a file it could not open or map, without a word: its COFF driver asks whether it knows the path
/// before it says the error, and it does, from the first look (LLVM's later `enqueuePath` names the fault and mends it). A
/// Series S has no resources left for a moment while it links (ERROR_NO_SYSTEM_RESOURCES, issue 24), and one file for all
/// the objects is then all of them: the link names the module's exports as undefined and nothing else (issues 15, 21, 23).
/// [`run`] waits ([`left_out_wait`]) and links again. A library left out so is seen by what is then undefined.
///
/// On a PC the archive only names the objects at first ([`write_list`]), and holds them from the second try on
/// ([`write_archive`]). On a console it holds them from the start ([`list_tries`]).
///
/// The archive comes first, so that no file read before it can be taken for it (a file known by an index another drive's file
/// may share), and has a symbol table with a symbol of each object's own, which `own` ([`write_archive`]) asks for: every
/// object is in the link even when lld does not take the archive whole.
fn bundled(args: &[String], objects: &[PathBuf], archive: &Path, own: &[String]) -> Vec<String> {
    let set: std::collections::HashSet<&Path> = objects.iter().map(PathBuf::as_path).collect();
    let mut out: Vec<String> = args.iter().take(1).cloned().collect();
    out.extend(["--whole-archive".into(), archive.display().to_string(), "--no-whole-archive".into()]);
    out.extend(own.iter().map(|s| format!("--undefined={s}")));
    out.extend(args.iter().skip(1).filter(|a| !set.contains(Path::new(a))).cloned());
    out
}

/// How long to wait before a link whose linker left out a file ([`Linked::input_left_out`]) runs for the next time, after
/// `waited` in all; `None`: it has had its last. The console is short of resources then, for as long as the game's files are
/// checked beside the link (639 s on a player's Series S), and three links in a row with no wait all failed (issue 23).
/// `ready`: the objects are in one file already, which the next try takes as it is. Such a try is over in 3 s when it is refused,
/// so it comes every 20 s: one Series S was refused three times 60, 120 and 240 s apart, and then linked in 10 s (issue 41).
fn left_out_wait(waited: Duration, ready: bool, console: bool) -> Option<Duration> {
    let waits: &[u64] = if console { &[15, 60, 120, 240, 240] } else { &[1, 3] };
    let mut all = 0;
    let next = waits.iter().find(|&&s| {
        all += s;
        waited.as_secs() < all
    })?;
    Some(Duration::from_secs(if ready { (*next).min(20) } else { *next }))
}

/// A symbol that only this COFF object defines (`Ok(Some(name))`), or that it has nothing a link could miss (`Some("")`:
/// the runtime's empty crtend.o); `None`: neither, or not a COFF object. A symbol another object may define as well (a
/// template's, an inline function's) is not its own: the linker keeps the first and never comes for the second.
fn own_symbol(object: &Path) -> std::io::Result<Option<String>> {
    use std::io::{Read, Seek, SeekFrom};
    let mut f = std::fs::File::open(object)?;
    let len = f.metadata()?.len();
    let mut read = |at: u64, n: u64| -> std::io::Result<Vec<u8>> {
        let mut b = Vec::new();
        if at.checked_add(n).is_some_and(|end| end <= len) {
            f.seek(SeekFrom::Start(at))?;
            Read::by_ref(&mut f).take(n).read_to_end(&mut b)?;
        }
        Ok(b)
    };
    let u16_at = |b: &[u8], i: usize| u16::from_le_bytes([b[i], b[i + 1]]);
    let u32_at = |b: &[u8], i: usize| u32::from_le_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]]);
    let head = read(0, 56.min(len))?;
    // (the plain header, or the one for more than 65279 sections: `/bigobj`)
    let big = head.len() == 56 && head[..4] == [0, 0, 0xff, 0xff];
    if head.len() < 20 || !big && u16_at(&head, 0) != 0x8664 {
        return Ok(None);
    }
    let (sections, first, table, symbols, entry) = if big {
        (u32_at(&head, 44), 56, u32_at(&head, 48), u32_at(&head, 52), 20)
    } else {
        let first = 20 + u64::from(u16_at(&head, 16));
        (u32::from(u16_at(&head, 2)), first, u32_at(&head, 8), u32_at(&head, 12), 18)
    };
    let headers = read(first, u64::from(sections) * 40)?;
    let table_len = u64::from(symbols) * entry as u64;
    let names_at = u64::from(table) + table_len;
    let table = read(u64::from(table), table_len)?;
    // (each section's: whether what it defines is this object's alone)
    let mut alone: Vec<bool> = headers.as_chunks::<40>().0.iter().map(|h| u32_at(h, 36) & 0x1000 == 0).collect();
    let mut names = read(names_at, 4)?;
    if names.len() == 4 {
        names = read(names_at, u64::from(u32_at(&names, 0)))?;
    }
    let mut rows = table.chunks_exact(entry);
    while let Some(s) = rows.next() {
        let section = if big { u32_at(s, 12) as i32 } else { i32::from(u16_at(s, 12) as i16) };
        let (class, aux) = (s[entry - 2], s[entry - 1]);
        let more = (0..aux).filter_map(|_| rows.next()).next();
        let Some(place) = usize::try_from(section).ok().and_then(|i| alone.get_mut(i.checked_sub(1)?)) else {
            continue;
        };
        if class == 3
            && let Some(definition) = more
            && s[8..12] == [0; 4]
        {
            // (a section's own symbol: IMAGE_COMDAT_SELECT_NODUPLICATES is -ffunction-sections', one definition or an error)
            *place |= definition[14] == 1;
        } else if class == 2 && *place {
            let name = if s[..4] == [0; 4] {
                names.get(u32_at(s, 4) as usize..).unwrap_or_default().split(|&b| b == 0).next().unwrap_or_default()
            } else {
                s[..8].split(|&b| b == 0).next().unwrap_or_default()
            };
            if let Ok(name) = std::str::from_utf8(name)
                && !name.is_empty()
            {
                return Ok(Some(name.to_string()));
            }
        }
    }
    let nothing = |h: &[u8]| {
        u32_at(h, 16) == 0 || h.starts_with(b".debug") || {
            // (a name past eight characters: `/` and its place in the string table)
            let at = std::str::from_utf8(&h[1..8]).ok().and_then(|n| n.trim_end_matches('\0').parse::<usize>().ok());
            h[0] == b'/' && at.and_then(|at| names.get(at..)).is_some_and(|n| n.starts_with(b".llvm_addrsig"))
        }
    };
    let whole = headers.len() as u64 == u64::from(sections) * 40;
    Ok((whole && headers.as_chunks::<40>().0.iter().all(|h| nothing(h))).then(String::new))
}

/// Tries of a link whose objects go to it by a list ([`write_list`]) before they go in one file ([`write_archive`]). One: where the
/// system refuses the linker one of the 623 objects it refuses it another at the next try. All nine such tries in the Series S logs
/// that have them failed, over three minutes a build with their waits (issues 38 and 39). None on a console: the one try has
/// failed in every log since, on a Series X too, and the player took what it said for the end of the build (issues 41 and 43).
fn list_tries(console: bool) -> usize {
    usize::from(!console)
}

/// Writes `objects` as an archive that only names them (`ar`'s thin format), relative to its own folder where they are under
/// it: some KB, where [`write_archive`]'s copy is over 1 GB that a console writes to its USB drive just before the step that needs
/// the most memory. A Series S whose drive was still taking that had no resources left for the linker, twice in a row, and
/// then stopped answering (issue 35). The linker opens the objects one after another then, on one thread, and names one it
/// cannot open ([`object_refused`]).
fn write_list(archive: &Path, objects: &[PathBuf]) -> std::io::Result<()> {
    let folder = archive.parent().unwrap_or(Path::new(""));
    let (mut names, mut members) = (String::new(), String::new());
    for o in objects {
        let size = std::fs::metadata(o)?.len();
        members += &format!("{:<16}{:<12}{:<6}{:<6}{:<8}{size:<10}`\n", format!("/{}", names.len()), 0, 0, 0, 644);
        names += &o.strip_prefix(folder).unwrap_or(o).to_string_lossy().replace('\\', "/");
        names += "/\n";
    }
    if names.len() % 2 == 1 {
        names.push('\n');
    }
    let head = format!("{:<16}{:<12}{:<6}{:<6}{:<8}{:<10}`\n", "//", 0, 0, 0, 644, names.len());
    std::fs::write(archive, format!("!<thin>\n{head}{names}{members}"))
}

/// The first two lines the linker said, cut to a log line's length.
fn first_lines(said: &str) -> impl Iterator<Item = String> + '_ {
    said.lines().map(str::trim).filter(|l| !l.is_empty()).take(2).map(|l| l.chars().take(300).collect())
}

/// Whether the linker could not read an object a list names ([`write_list`]): it says which and why, and ends.
fn object_refused(said: &str) -> bool {
    said.contains("of the archive")
}

/// Writes `objects` as an archive (`ar`'s format, GNU's long names), its symbol table naming one symbol of each object's
/// own ([`own_symbol`]), and gives those; when an object has none, no table and none of them. The objects are copied
/// through a small buffer, never held in memory: a console's build has 5 GB for everything. `said`: how many bytes of how many
/// are copied, after each object; the two alike, before the wait for the drive to have them all.
fn write_archive(archive: &Path, objects: &[PathBuf], said: &mut dyn FnMut(u64, u64)) -> std::io::Result<Vec<String>> {
    use std::io::Write;
    let header = |name: &str, size: u64| format!("{name:<16}{:<12}{:<6}{:<6}{:<8}{size:<10}`\n", 0, 0, 0, 644);
    let mut names = String::new();
    let mut at = Vec::new();
    for o in objects {
        at.push(names.len());
        names.push_str(&o.file_name().unwrap_or_default().to_string_lossy());
        names.push_str("/\n");
    }
    if names.len() % 2 == 1 {
        names.push('\n');
    }
    let even = |n: u64| n + n % 2;
    let mut own: Vec<(usize, String)> = Vec::new();
    for (i, o) in objects.iter().enumerate() {
        match own_symbol(o)? {
            Some(s) if s.is_empty() => {}
            Some(s) => own.push((i, s)),
            None => {
                own.clear();
                break;
            }
        }
    }
    // (the table: how many, the place of each symbol's member, their names)
    let mut table = Vec::new();
    if !own.is_empty() {
        let size = 4 + own.iter().map(|(_, s)| 4 + s.len() as u64 + 1).sum::<u64>();
        let mut place = 8 + 60 + even(size) + 60 + names.len() as u64;
        let mut places = Vec::with_capacity(objects.len());
        for o in objects {
            places.push(place);
            place += 60 + even(std::fs::metadata(o)?.len());
        }
        if u32::try_from(place).is_ok() {
            table.extend((own.len() as u32).to_be_bytes());
            own.iter().for_each(|(i, _)| table.extend((places[*i] as u32).to_be_bytes()));
            own.iter().for_each(|(_, s)| table.extend(s.bytes().chain([0])));
            table.resize(even(size) as usize, 0);
        } else {
            own.clear(); // (past what the table's places can say)
        }
    }
    let mut w = std::io::BufWriter::with_capacity(1 << 20, std::fs::File::create(archive)?);
    w.write_all(b"!<arch>\n")?;
    if !table.is_empty() {
        w.write_all(header("/", table.len() as u64).as_bytes())?;
        w.write_all(&table)?;
    }
    w.write_all(header("//", names.len() as u64).as_bytes())?;
    w.write_all(names.as_bytes())?;
    let all = objects.iter().map(|o| std::fs::metadata(o).map(|m| m.len())).sum::<std::io::Result<u64>>()?;
    let mut done = 0;
    for (o, at) in objects.iter().zip(at) {
        let mut f = std::fs::File::open(o)?;
        let size = f.metadata()?.len();
        w.write_all(header(&format!("/{at}"), size).as_bytes())?;
        let copied = std::io::copy(&mut f, &mut w)?;
        if copied != size {
            return Err(std::io::Error::other(format!("{}: {copied} of {size} bytes read", o.display())));
        }
        if size % 2 == 1 {
            w.write_all(b"\n")?;
        }
        done += size;
        said(done, all);
    }
    w.flush()?;
    // (over 1 GB not on the drive yet is memory the console lacks when the linker starts; a drive that can't say so is no fault)
    let _ = w.get_ref().sync_data();
    Ok(own.into_iter().map(|(_, s)| s).collect())
}

/// Runs a link, or nothing when everything it reads and writes is as the last successful one left it.
pub fn run(cmd: &[String], output: &Path, compiler_id: &str, log: &dyn Fn(&str)) -> Result<Linked> {
    run_within(cmd, output, compiler_id, log, Limits::here())
}

fn run_within(cmd: &[String], output: &Path, compiler_id: &str, log: &dyn Fn(&str), limits: Limits) -> Result<Linked> {
    let record_path = record_path(output);
    let mut outputs = vec![output.to_path_buf()];
    outputs.extend(link_maps(cmd));
    let key = link_key(cmd, output, compiler_id);
    let program = link_program(cmd);
    let old: Option<Record> = std::fs::read(&record_path).ok().and_then(|b| serde_json::from_slice(&b).ok());
    if let (Some(key), Some(program), Some(old)) = (&key, &program, &old) {
        let same = old.record == RECORD
            && &old.key == key
            && Some(&old.linker) == stats(std::slice::from_ref(program)).as_ref()
            && Some(&old.outputs) == stats(&outputs).as_ref()
            && !old.inputs.is_empty()
            && stats(&old.inputs.iter().map(|i| i.0.clone()).collect::<Vec<_>>()).as_ref() == Some(&old.inputs);
        if same {
            log(&format!(
                "  ({}: what it reads and writes is as the last link left it, not linked again)",
                output.file_name().unwrap_or_default().to_string_lossy()
            ));
            return Ok(Linked { ok: true, skipped: true, said: String::new(), library: None });
        }
    }
    build_core::fsx::remove_file(&record_path)?;
    let trace = link_trace(cmd);
    let mut full = cmd.to_vec();
    full.extend(trace.iter().flatten().cloned());
    // (on Windows the linker is run itself, so its objects can go to it as one file: `bundled`)
    let direct = if limits.direct { direct_link_command(cmd) } else { None };
    let mut held: Option<PathBuf> = None; // (the last try's archive: there while the next is made, so theirs differ)
    let mut kept: Option<(PathBuf, Vec<String>)> = None; // (the last try's archive with its symbols, for the next to use)
    let mut tries = 0;
    let (mut waited, mut told) = (Duration::ZERO, String::new()); // (between the tries, and what the linker said of the last)
    let console = limits.console;
    let began = began_path(output);
    let mut alone = console && began.is_file();
    let room = || build_core::memory::free_mb().is_none_or(|mb| mb >= BESIDE_MB);
    // (what it gives on its standard output it holds in memory first)
    let mut pours = console && direct.as_ref().is_some_and(|a| is_ld_lld(&a[0])) && room();
    let mut stood = 0; // (linkers that stood still)
    if console {
        clear_parts(output);
    }
    if alone {
        log("  (the last linker did not end: this one works with one thread, which takes longer)");
    }
    // (over 1 GB from a USB drive to itself takes minutes, and a player restarted the console in it three times: issue 43. The
    // app shows these lines: xbox/app/build_progress.h)
    let mut told_at = std::time::Instant::now();
    let mut copied = |done: u64, all: u64| {
        if done == all {
            log("  (the game's files are in one: the drive writes the last of it)");
        } else if told_at.elapsed() >= Duration::from_secs(5) {
            told_at = std::time::Instant::now();
            log(&format!("  (the game's files into one for the linker: {} of {} MB)", done >> 20, all >> 20));
        }
    };
    let mut left = false; // (a stopped linker is still there)
    let mut left_out = None;
    let out = loop {
        tries += 1;
        // (each try's own: one that was stopped and stays holds its)
        // (the linker's output goes to a file in the build folder, read back for the caller's log)
        let link_log = PathBuf::from(format!("{}.link{tries}.out", output.display()));
        let direct_rsp = PathBuf::from(format!("{}.link{tries}.rsp", output.display()));
        let last = kept.take();
        let archive =
            last.as_ref().map_or_else(|| PathBuf::from(format!("{}.link{tries}.a", output.display())), |k| k.0.clone());
        let part = PathBuf::from(format!("{}.tmp-link{tries}", output.display()));
        let mut one_file = false;
        let list = tries <= list_tries(console);
        let mut symbols = Vec::new();
        let mut command = match &direct {
            Some(args) => {
                let mut args = args.clone();
                let objects = direct_objects(&args, &link_inputs(cmd, output).0);
                if is_ld_lld(&args[0]) && objects.len() > 1 {
                    let mut made = match last {
                        Some(k) => Ok(k.1),
                        None if list => write_list(&archive, &objects).map(|()| Vec::new()),
                        None => write_archive(&archive, &objects, &mut copied),
                    };
                    if made.is_err()
                        && let Some(last) = held.take()
                    {
                        // (no room for two)
                        let _ = std::fs::remove_file(&archive);
                        let _ = std::fs::remove_file(&last);
                        made = write_archive(&archive, &objects, &mut copied);
                    }
                    let own = match made {
                        Ok(own) => own,
                        Err(e) => {
                            let _ = std::fs::remove_file(&archive);
                            return Err(Error::tool(&args[0], format!("{}: {e}", archive.display())));
                        }
                    };
                    args = bundled(&args, &objects, &archive, &own);
                    args.extend(alone.then(|| "--threads=1".to_string()));
                    if pours && let Some(at) = args.iter().position(|a| a == "-o").filter(|at| at + 1 < args.len()) {
                        args[at + 1] = "-".into();
                    } else {
                        pours = false;
                    }
                    (one_file, symbols) = (true, own);
                    // (lld would not say that it can't)
                    let _ = build_core::fsx::patient(|| std::fs::File::open(&archive));
                }
                let body = args[1..].iter().map(|a| response_line(a)).collect::<Vec<_>>().join("\n");
                std::fs::write(&direct_rsp, body).map_err(|e| Error::tool(&cmd[0], e.to_string()))?;
                let mut c = crate::toolchain::clang(&args[0]);
                c.arg(format!("@{}", direct_rsp.display()));
                c
            }
            None => {
                let mut c = crate::toolchain::clang(&full[0]);
                c.args(&full[1..]).args(alone.then_some("-Wl,--threads=1"));
                c
            }
        };
        if let Some(last) = held.take() {
            let _ = std::fs::remove_file(last);
        }
        if console && one_file {
            log("  (the linker runs)");
        }
        let pouring = pours && one_file;
        let file = std::fs::File::create(&link_log).map_err(|e| Error::tool(&cmd[0], e.to_string()))?;
        command
            .stdin(Stdio::null())
            .stdout(file.try_clone().map_err(|e| Error::tool(&cmd[0], e.to_string()))?)
            .stderr(file);
        if pouring {
            command.stdout(Stdio::piped());
        }
        // (the last way there is: it gets all the time a link may take)
        let final_one = limits.stuck.is_none() || alone && !pouring && (stood > 0 || !one_file);
        let poured = std::cell::OnceCell::<Poured>::new();
        let given = || poured.get().map_or(0, Poured::so_far);
        let mut last = String::new();
        let mut minute = |all: Duration, nothing: Option<Duration>| {
            last = format!("{} min", all.as_secs() / 60);
            match nothing.map(|t| t.as_secs() / 60) {
                None => {}
                Some(0 | 1) => last += ", it works",
                Some(n) => last += &format!(", it did nothing for {n} min"),
            }
            if given() > 0 {
                last += &format!(", {} MB of the game written", given() >> 20);
            }
            if !final_one && nothing.is_some_and(|t| t.as_secs() >= 60) {
                last += ", if it stays so the next one starts by itself";
            }
            if console {
                log(&format!("  (the linker runs: {last})"));
            }
        };
        if console {
            let _ = std::fs::write(&began, "");
        }
        let idle = limits.stuck.filter(|_| !final_one).unwrap_or(limits.idle);
        // (a drive's clock is coarser than the system's: 2 s on a FAT one)
        let at = std::time::SystemTime::now() - Duration::from_secs(2);
        let held_mb = std::cell::Cell::new(None);
        let watch = Watch {
            idle,
            writes: if final_one || pouring { idle } else { limits.writes },
            most: limits.most,
            gone: if !final_one && room() { limits.beside } else { limits.gone },
            writing: &|| match came(output, at) {
                _ if pouring => Some(given()).filter(|n| *n > 0),
                Came::Writing(mb) => Some(mb),
                _ => None,
            },
            stopping: &|pid| held_mb.set(build_core::memory::tree_mb(pid)),
            stop: limits.stop,
        };
        let end = build_core::child::spawn(&mut command).and_then(|mut child| {
            if pouring && let Some(out) = child.stdout.take() {
                let _ = poured.set(pour(out, std::fs::File::create(&part)?));
            }
            ended(&mut child, &watch, &mut minute)
        });
        let stays = matches!(end, Ok(End::Stays));
        let mut status = end.map(|e| if let End::Itself(s) = e { Some(s) } else { None });
        left |= stays;
        if !left {
            let _ = std::fs::remove_file(&began); // (else the next build has one thread)
        }
        let mut said = std::fs::read_to_string(&link_log).unwrap_or_default();
        let _ = std::fs::remove_file(&link_log);
        let _ = std::fs::remove_file(&direct_rsp);
        let mut other_way = false; // (this one could not give the game on its standard output)
        if let Some(p) = poured.get() {
            // (one that was stopped may have given all of it, and only not ended)
            let all = p.finish(if matches!(status, Ok(None)) { Duration::from_secs(5) } else { limits.writes });
            let linked = !matches!(&status, Ok(Some(s)) if !s.success()) && status.is_ok();
            let put = match all {
                Ok(()) if linked && whole_image(&part) => build_core::fsx::patient(|| std::fs::rename(&part, output)),
                Ok(()) => Err(std::io::Error::other("not all of it came")),
                Err(e) => Err(e),
            };
            let _ = std::fs::remove_file(&part);
            if let (Ok(Some(_)), true, Err(e)) = (&status, linked, &put) {
                said = format!("{said}\nthe linker's output could not be written: {e}").trim_start().to_string();
            }
            other_way = put.is_err() && matches!(status, Ok(Some(_)));
        }
        if let (Ok(None), true) = (&status, console) {
            let far = match (came(output, at), given()) {
                (Came::Nothing, mb) if mb > 0 => Came::Writing(mb >> 20),
                (far, _) => far,
            };
            log(&format!(
                "  (the linker stood still and was stopped{}: {}{}{})",
                if stays { ", and is not gone yet" } else { "" },
                match far {
                    Came::Nothing => "it had not begun to write the game".to_string(),
                    Came::Writing(mb) => format!("it was writing the game, {mb} MB"),
                    Came::Written => "it had written the game, and only did not end".to_string(),
                },
                held_mb.get().map_or(String::new(), |mb| format!("; it held {mb} MB")),
                build_core::memory::free_mb().map_or(String::new(), |mb| format!("; {mb} MB free")),
            ));
            for line in first_lines(&said) {
                log(&format!("    {line}"));
            }
            if far == Came::Written {
                status = Ok(Some(ExitStatus::default()));
            } else if !final_one && (!stays || room()) {
                stood += 1;
                let how = if alone { "writes the game another way" } else { "has one thread, which takes longer" };
                // (first its threads, then its output)
                (alone, pours) = (true, pours && !alone);
                log(&format!("  (the next one {how}: linking again in 0 s, try {})", tries + 1));
                if one_file && !list {
                    kept = Some((archive, symbols));
                } else {
                    let _ = std::fs::remove_file(&archive);
                }
                continue;
            }
        }
        if stays && matches!(status, Ok(None)) {
            // (no room beside it, or a second one that stays too)
            let why = "the linker stands still and can't be stopped: restart the console, then build again";
            return Err(Error::tool(&cmd[0], why.to_string()));
        }
        if let Ok(None) = status {
            let _ = std::fs::remove_file(&archive);
            let said = format!("{said}\n{HUNG} (after {last})");
            return Ok(Linked { ok: false, skipped: false, said: said.trim_start().to_string(), library: None });
        }
        let status = status.map(|s| s.expect("not stopped"));
        let failed = !status.as_ref().is_ok_and(|s| s.success());
        let failed = failed || other_way;
        let mut this = Linked { ok: !failed, skipped: false, said: said.clone(), library: None };
        if one_file && failed {
            this.library = direct.as_ref().and_then(|args| library_left_out(&this, args));
        }
        left_out.clone_from(&this.library);
        // (the archive was read, or not looked at: the next takes it as it is, minutes to a USB drive)
        let ready = this.objects_left_out() || this.library.is_some();
        if one_file
            && failed
            && (this.input_left_out() || list && object_refused(&this.said))
            && let Some(wait) = left_out_wait(waited, !list && ready, console)
        {
            log(&format!(
                "  (the linker could not open a file, the system is short of memory or resources{}: linking again in {} s, try {})",
                build_core::memory::free_mb().map_or(String::new(), |mb| format!(", {mb} MB free")),
                wait.as_secs(),
                tries + 1
            ));
            // (which file, and what the system said of it: none of the players' logs had it)
            if this.said != told {
                if let Some(l) = &this.library {
                    log(&format!("    (what it lacks is in {}: it left that file out)", l.display()));
                }
                for line in first_lines(&this.said) {
                    log(&format!("    {line}"));
                }
                told.clone_from(&this.said);
            }
            std::thread::sleep(wait);
            waited += wait;
            if list {
                let _ = std::fs::remove_file(&archive);
            } else if ready {
                kept = Some((archive, symbols));
            } else {
                held = Some(archive);
            }
            continue;
        }
        if other_way && !this.said.contains("undefined symbol") && !this.said.contains("duplicate symbol") {
            log(&format!("  (the linker ended without the game: linking again in 0 s, try {})", tries + 1));
            for line in first_lines(&this.said) {
                log(&format!("    {line}"));
            }
            pours = false;
            kept = Some((archive, symbols));
            continue;
        }
        let _ = std::fs::remove_file(&archive);
        let status = status.map_err(|e| Error::tool(&cmd[0], e.to_string()))?;
        break std::process::Output { status, stdout: said.into_bytes(), stderr: Vec::new() };
    };
    if left && out.status.success() {
        // (the app says it with the finished build: xbox/app/build_progress.h)
        log("  (a stopped linker is still there and holds memory: restart the console before you play)");
    }
    let (so, se) = (String::from_utf8_lossy(&out.stdout), String::from_utf8_lossy(&out.stderr));
    let (mut read, said) = if trace.is_some() {
        let (f1, r1) = traced_files(&so);
        let (f2, r2) = traced_files(&se);
        ([f1, f2].concat(), format!("{r1}{r2}"))
    } else {
        (Vec::new(), format!("{so}{se}"))
    };
    let skip: Vec<PathBuf> = link_inputs(cmd, output)
        .0
        .iter()
        .chain(&outputs)
        .map(|p| std::path::absolute(p).unwrap_or_else(|_| p.clone()))
        .collect();
    read.retain(|f| !skip.contains(f));
    read.sort();
    read.dedup();
    if out.status.success()
        && let (Some(key), Some(program), Some(outs), Some(ins)) =
            (key, program, stats(&outputs), stats(&read).filter(|i| !i.is_empty()))
        && let Some(linker) = stats(&[program])
    {
        let rec = Record { record: RECORD, key, linker, outputs: outs, inputs: ins };
        if let Ok(bytes) = serde_json::to_vec(&rec) {
            build_core::fsx::write_atomic(&record_path, &bytes)?;
        }
    }
    Ok(Linked { ok: out.status.success(), skipped: false, said, library: left_out })
}

/// The objects, a quoted line each, in a response file (the command line would be too long on Windows).
pub fn response_file(path: &Path, objects: &[PathBuf]) -> Result<()> {
    let text: Vec<String> =
        objects.iter().map(|o| format!("\"{}\"", o.display().to_string().replace('\\', "/"))).collect();
    build_core::fsx::write_if_changed(path, text.join("\n").as_bytes()).map(|_| ())
}

/// The game's code reaches its data RIP-relative, a signed 32-bit offset.
pub const IMAGE_LIMIT: u64 = 1 << 31;

/// Bytes from an image's start to the end of its last section as the loader maps it: a PE's SizeOfImage, or an ELF's
/// PT_LOAD segments from the lowest address to the highest end; `None` when it is neither.
///
/// lld does not range-check x86-64 COFF's RIP-relative fixups: an -O0 build linked a 2,262 MB exe with no error, whose
/// first read of a64_dirty read 4 GB below it. So the build checks the size itself (on ELF a second check: lld does).
pub fn image_span(path: &Path) -> Option<u64> {
    let data = std::fs::read(path).ok()?;
    let u16le = |i: usize| data.get(i..i + 2).map(|b| u16::from_le_bytes([b[0], b[1]]));
    let u32le = |i: usize| data.get(i..i + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap_or_default()));
    let u64le = |i: usize| data.get(i..i + 8).map(|b| u64::from_le_bytes(b.try_into().unwrap_or_default()));
    if data.starts_with(b"MZ") {
        let pe = u32le(0x3C)? as usize;
        if data.get(pe..pe + 4)? != b"PE\0\0" {
            return None;
        }
        return u32le(pe + 24 + 56).map(u64::from); // (OptionalHeader.SizeOfImage, PE32 and PE32+ alike)
    }
    if data.starts_with(b"\x7fELF") && data.get(4) == Some(&2) && data.get(5) == Some(&1) {
        let (phoff, phentsize, phnum) = (u64le(0x20)? as usize, u16le(0x36)? as usize, u16le(0x38)? as usize);
        let (mut lo, mut hi) = (u64::MAX, 0u64);
        for i in 0..phnum {
            let e = phoff.checked_add(i.checked_mul(phentsize)?)?;
            if u32le(e)? == 1 {
                let (vaddr, memsz) = (u64le(e + 0x10)?, u64le(e + 0x28)?);
                lo = lo.min(vaddr);
                hi = hi.max(vaddr.saturating_add(memsz)); // (a header's sum past 2^64: no wrap, the most)
            }
        }
        return (hi > 0).then(|| hi - lo);
    }
    None
}

/// The link's failure when the image is past what its code can address (the image is deleted then, so nothing
/// starts it).
pub fn image_too_big(exe: &Path) -> Option<String> {
    let span = image_span(exe).filter(|&s| s >= IMAGE_LIMIT)?;
    let _ = std::fs::remove_file(exe);
    Some(format!(
        "link FAILED: the game's image is {} MB, past the {} MB its code can address (x86-64 RIP-relative); the linker \
         does not check this and the game would read the wrong memory. The lifted code is too big for one image: build \
         it at -O1 (not -O0), or split the lifted code into more than one module",
        span >> 20,
        IMAGE_LIMIT >> 20
    ))
}

/// (Linux) The renderer's module is opened with RTLD_NOW, so one unresolved symbol stops it loading with no symbol
/// named; the link itself does not fail (a shared object may leave symbols to its loader). So anything still undefined
/// that is not weak, not the C or C++ runtime's (and not Tracy's C API, in a Tracy build) is a mistake: named here.
/// It has caught a host function referenced without `__attribute__((weak))`, and an `extern` of our own global inside
/// an anonymous namespace. `Ok(None)`: none, or no `nm` to ask (a guard, not a dependency).
pub fn vk_unresolved(nm: Option<&Path>, module: &Path, tracy: bool) -> Result<Option<Vec<String>>> {
    // (GNU nm on some distributions drops the symbol versions, making libc's imports look unresolved: llvm-nm first)
    let Some(nm) = nm else { return Ok(None) };
    let mut list = build_core::child::command(nm);
    list.args(["-D", "--undefined-only"]).arg(module);
    let Ok(out) = build_core::child::output(&mut list) else { return Ok(None) };
    if !out.status.success() {
        return Ok(None);
    }
    let bad: Vec<String> = String::from_utf8_lossy(&out.stdout)
        .lines()
        .filter_map(|l| {
            let mut w = l.split_whitespace();
            (w.next()? == "U").then(|| w.next().map(String::from)).flatten()
        })
        .filter(|n| !["@GLIBC", "@CXXABI", "@GLIBCXX", "@GCC"].iter().any(|v| n.contains(v)))
        .filter(|n| !(tracy && n.starts_with("___tracy_")))
        .collect();
    Ok((!bad.is_empty()).then_some(bad))
}

/// A symbol of an ELF's dynamic table (`.dynsym`).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DynSym {
    /// Its name.
    pub name: String,
    /// It is defined here (not undefined: `st_shndx` is not `SHN_UNDEF`).
    pub defined: bool,
    /// It is weak.
    pub weak: bool,
    /// It names a version (`.gnu.version`'s index past 1): bound to a shared library's, as libc's are.
    pub versioned: bool,
}

/// The global and weak symbols of a 64-bit little-endian ELF's dynamic table; `None` when the file is not one, or
/// its tables run past its end. A small reader: the section headers, `.dynsym`, its strings and `.gnu.version`.
pub fn dynamic_symbols(data: &[u8]) -> Option<Vec<DynSym>> {
    if !data.starts_with(b"\x7fELF") || data.get(4) != Some(&2) || data.get(5) != Some(&1) {
        return None;
    }
    let u16le = |i: usize| data.get(i..i.checked_add(2)?).map(|b| u16::from_le_bytes([b[0], b[1]]));
    let u32le = |i: usize| data.get(i..i.checked_add(4)?).and_then(|b| b.try_into().ok()).map(u32::from_le_bytes);
    let u64le = |i: usize| data.get(i..i.checked_add(8)?).and_then(|b| b.try_into().ok()).map(u64::from_le_bytes);
    let at = |v: u64| usize::try_from(v).ok();
    let (shoff, shentsize, shnum) = (at(u64le(0x28)?)?, usize::from(u16le(0x3A)?), usize::from(u16le(0x3C)?));
    // (a section: its type, its offset and size, its link)
    let section = |i: usize| -> Option<(u32, usize, usize, usize)> {
        let h = shoff.checked_add(i.checked_mul(shentsize)?)?;
        Some((u32le(h + 4)?, at(u64le(h + 0x18)?)?, at(u64le(h + 0x20)?)?, usize::try_from(u32le(h + 0x28)?).ok()?))
    };
    const SHT_DYNSYM: u32 = 11;
    const SHT_GNU_VERSYM: u32 = 0x6fff_ffff;
    let mut dynsym = None;
    let mut versym = None;
    for i in 0..shnum {
        let sec = section(i)?;
        match sec.0 {
            SHT_DYNSYM => dynsym = Some(sec),
            SHT_GNU_VERSYM => versym = Some(sec),
            _ => {}
        }
    }
    let Some((_, off, size, link)) = dynsym else { return Some(Vec::new()) };
    let (_, str_off, str_size, _) = section(link)?;
    let strings = data.get(str_off..str_off.checked_add(str_size)?)?;
    let mut out = Vec::new();
    for i in 1..size / 24 {
        let e = off.checked_add(i * 24)?;
        let (name, info, shndx) = (usize::try_from(u32le(e)?).ok()?, *data.get(e + 4)?, u16le(e + 6)?);
        let bind = info >> 4;
        if !matches!(bind, 1 | 2 | 10) {
            continue; // (local: nothing another image binds)
        }
        let text = strings.get(name..)?;
        let name = String::from_utf8_lossy(&text[..text.iter().position(|&b| b == 0)?]).into_owned();
        let version = match versym {
            Some((_, v, _, _)) => u16le(v.checked_add(i * 2)?)? & 0x7fff,
            None => 1,
        };
        out.push(DynSym { name, defined: shndx != 0, weak: bind == 2, versioned: version > 1 });
    }
    Some(out)
}

/// What a game module needs of the runtime's executable: its undefined symbols that name no version (those that do
/// are the C runtime's, from its shared libraries), strong and weak apart, each sorted. The C runtime's own weak hooks,
/// which its start files name in every shared object ([`CRT_WEAK`]), are no import of ours.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Imports {
    /// The module does not load without them (it is opened with RTLD_NOW).
    pub strong: Vec<String>,
    /// Those it does without (a weak reference: NULL when nothing defines it).
    pub weak: Vec<String>,
}

impl Imports {
    /// All of them, strong then weak.
    pub fn all(&self) -> impl Iterator<Item = &String> {
        self.strong.iter().chain(&self.weak)
    }
}

/// The weak references crtbegin and its kin leave in a shared object (transactional memory's and gprof's hooks): bound
/// to nothing, as in any library.
pub const CRT_WEAK: [&str; 3] = ["_ITM_deregisterTMCloneTable", "_ITM_registerTMCloneTable", "__gmon_start__"];

/// The game module `module`'s [`Imports`].
pub fn module_imports(module: &Path) -> Result<Imports> {
    let data = std::fs::read(module).map_err(|e| Error::io(module, e))?;
    let syms = dynamic_symbols(&data)
        .ok_or_else(|| Error::format(module.display().to_string(), "not a 64-bit ELF with readable dynamic tables"))?;
    let mut i = Imports::default();
    for s in syms.into_iter().filter(|s| !s.defined && !s.versioned && !CRT_WEAK.contains(&s.name.as_str())) {
        if s.weak { i.weak.push(s.name) } else { i.strong.push(s.name) }
    }
    i.strong.sort();
    i.weak.sort();
    Ok(i)
}

/// The files that make the runtime's executable keep and export each of `imports`: a linker script of `EXTERN`s for
/// the strong ones (`--undefined` for each: the game's Rust is an archive, whose members nothing else in the
/// executable may name; a weak one is not asked for, or the executable would have to define it) and a dynamic list of
/// all of them for `--export-dynamic-symbol-list`. Written only when changed, so an unchanged module leaves the
/// executable's link as it was.
pub fn write_import_lists(script: &Path, list: &Path, imports: &Imports) -> Result<()> {
    let names: Vec<&String> = imports.all().collect();
    let mut ld = String::from("/* (the builder) the game module's strong imports, kept */\n");
    let mut dl = String::from("{\n");
    for n in &imports.strong {
        ld.push_str(&format!("EXTERN({n})\n"));
    }
    for n in &names {
        dl.push_str(&format!("  {n};\n"));
    }
    dl.push_str("};\n");
    build_core::fsx::write_if_changed(script, ld.as_bytes())?;
    build_core::fsx::write_if_changed(list, dl.as_bytes()).map(|_| ())
}

/// The export-list check: the strong imports of the game module that the runtime's executable `exe` does not
/// export (its dynamic table defines no such symbol), sorted. Empty: the module loads against it.
pub fn missing_exports(exe: &Path, imports: &Imports) -> Result<Vec<String>> {
    let data = std::fs::read(exe).map_err(|e| Error::io(exe, e))?;
    let syms = dynamic_symbols(&data)
        .ok_or_else(|| Error::format(exe.display().to_string(), "not a 64-bit ELF with readable dynamic tables"))?;
    let defined: std::collections::HashSet<&str> = syms.iter().filter(|s| s.defined).map(|s| s.name.as_str()).collect();
    Ok(imports.strong.iter().filter(|n| !defined.contains(n.as_str())).cloned().collect())
}

/// The game module's version script: `ls_game_module` its one export, everything else bound inside it.
pub const MODULE_VERSION_SCRIPT: &str = "{\n  global: ls_game_module;\n  local: *;\n};\n";

/// `<build>/compile_commands.json` for clangd and clang-tidy: every compile this build runs, the lifted code left out
/// (1.4 GB clangd's index would read). A failure to write it is no failed build.
pub fn write_compdb(out: &Path, entries: &[(Vec<String>, PathBuf, PathBuf)]) {
    let dir = std::env::current_dir().unwrap_or_default().display().to_string();
    let list: Vec<serde_json::Value> = entries
        .iter()
        .map(|(cmd, src, obj)| {
            serde_json::json!({"directory": dir, "file": src.display().to_string(), "output": obj.display().to_string(), "arguments": cmd})
        })
        .collect();
    if let Ok(bytes) = serde_json::to_vec_pretty(&list) {
        let _ = build_core::fsx::write_if_changed(&out.join("compile_commands.json"), &bytes);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_linker_s_list_is_parted_from_its_output() {
        let d = crate::testdir("trace");
        let lib = d.join("libx.a");
        std::fs::write(&lib, b"!<arch>").unwrap();
        let text = format!(
            "{}\nld.lld: Reading {}\n{}(member.o)\nld.lld: error: undefined symbol: f\nld.lld: Reading /no/such\n",
            lib.display(),
            lib.display(),
            lib.display()
        );
        let (files, rest) = traced_files(&text);
        assert_eq!(files, [lib.clone(), lib.clone(), lib]);
        assert_eq!(rest, "ld.lld: error: undefined symbol: f\n");
        let l = Linked {
            ok: false,
            skipped: false,
            said: "ld.lld: error: undefined symbol: f\n  x undefined symbol: g\n".into(),
            library: None,
        };
        assert_eq!(l.undefined().len(), 2);
        assert!(!l.input_left_out());
        let said = "ld.lld: error: undefined symbol: _initterm\n>>>    S:/lib/dllcrt2.o:(_CRT_INIT)\n".into();
        assert!(Linked { said, ..l }.input_left_out());
    }

    /// Issue 15: with every object passed over, the linker names the module's exports and nothing else. With an object
    /// read, what the object lacks is named too, and then the objects may be at fault.
    #[test]
    fn a_link_without_its_objects_is_not_the_objects_fault() {
        let linked = |said: &str| Linked { ok: false, skipped: false, said: said.into(), library: None };
        assert_eq!(first_lines("\n  a\nb\nc\n").collect::<Vec<_>>(), ["a", "b"]);
        assert_eq!(first_lines(&"é".repeat(900)).next().map(|l| l.chars().count()), Some(300));
        let exports = "ld.lld: error: <root>: undefined symbol: longshot_uwp_set_platform\r\n\
                       ld.lld: error: <root>: undefined symbol: longshot_uwp_main\r\n";
        assert!(linked(exports).input_left_out() && linked(exports).objects_left_out());
        assert!(!linked(&format!("{exports}ld.lld: error: undefined symbol: f_80000020\r\n")).input_left_out());
        assert!(
            linked("ld.lld: error: undefined symbol: _initterm\n>>> x.link1.a(dllcrt2.o):(_CRT_INIT)").input_left_out()
        );
        assert!(linked("ld.lld: error: undefined symbol: __declspec(dllimport) CreateFile2\n>>> a.o").input_left_out());
        assert!(!linked("ld.lld: error: failed to write output: No space left on device").input_left_out());
        assert!(!linked("").input_left_out());
    }

    /// Issue 43: on a console every try with the objects by a list failed, and what it said looked like the end of the build.
    #[test]
    fn a_console_links_from_one_file_at_once() {
        assert_eq!((list_tries(true), list_tries(false)), (0, 1));
    }

    /// Issue 23: three links in a row failed on a console short of resources for the 10 minutes the game's files are checked.
    #[test]
    fn a_link_that_left_a_file_out_waits_for_the_console() {
        // (the first try has the objects by a list; from the second on they are in one file, or in none a try could use again)
        let waits = |ready: bool, console| {
            let mut all = Duration::ZERO;
            std::iter::from_fn(|| {
                let wait = left_out_wait(all, ready && !all.is_zero(), console)?;
                all += wait;
                Some(wait)
            })
            .collect::<Vec<_>>()
        };
        for ready in [false, true] {
            let console = waits(ready, true);
            let all: Duration = console.iter().sum();
            assert!(console.len() >= 4 && all >= Duration::from_secs(639) && all < Duration::from_secs(900), "{all:?}");
            assert!(console.is_sorted() && console[0] <= Duration::from_secs(30), "the first soon");
            assert!(waits(ready, false).iter().sum::<Duration>() < Duration::from_secs(10), "a PC has room");
        }
        assert_eq!(waits(false, true), [15, 60, 120, 240, 240].map(Duration::from_secs));
        assert!(
            waits(true, true).iter().all(|w| *w <= Duration::from_secs(20)),
            "issue 41: the file is there, a try costs little"
        );
    }

    #[test]
    fn a_command_s_words_go_to_the_linker_as_they_were() {
        let said = r#" "S:/Program Files/bin/ld.lld" "-o" "E:\\Longshot\\a.dll" "" "a\"b""#;
        assert_eq!(quoted_words(said), ["S:/Program Files/bin/ld.lld", "-o", r"E:\Longshot\a.dll", "", "a\"b"]);
        assert_eq!(response_line(r"E:\Longshot\a.dll"), r"E:\Longshot\a.dll");
        assert_eq!(response_line(r"S:\Program Files\lib\"), r#""S:\Program Files\lib\\""#);
        assert_eq!(response_line(r#"a\"b"#), r#""a\\\"b""#);
        assert_eq!(response_line(""), r#""""#);
        assert!(is_ld_lld("S:/x/bin/ld.lld") && is_ld_lld(r"S:\x\LD.LLD.EXE") && !is_ld_lld("C:/x/lld-link.exe"));
    }

    #[test]
    fn the_objects_go_to_the_linker_as_one_archive_taken_whole() {
        let d = crate::testdir("bundle");
        // (two of one name, an odd size, a name past ar's 16 characters)
        std::fs::create_dir_all(d.join("b")).unwrap();
        let objects = [d.join("a.o"), d.join("b/a.o"), d.join("lifted_0123456789abcdef.o")];
        for (o, bytes) in objects.iter().zip([&b"one"[..], b"four", b"sixsix"]) {
            std::fs::write(o, bytes).unwrap();
        }
        let archive = d.join("x.a");
        write_archive(&archive, &objects, &mut |_, _| {}).unwrap();
        let bytes = std::fs::read(&archive).unwrap();
        let mut members = Vec::new();
        let mut i = 8;
        while i < bytes.len() {
            let h = std::str::from_utf8(&bytes[i..i + 60]).unwrap();
            assert!(h.ends_with("`\n") && i % 2 == 0, "{h:?}");
            let size: usize = h[48..58].trim().parse().unwrap();
            members.push((h[..16].trim().to_string(), bytes[i + 60..i + 60 + size].to_vec()));
            i += 60 + size + size % 2;
        }
        assert_eq!(members[0], ("//".into(), b"a.o/\na.o/\nlifted_0123456789abcdef.o/\n\n".to_vec()));
        assert_eq!(members[1..], [("/0", "one"), ("/5", "four"), ("/10", "sixsix")].map(|(n, b)| (n.into(), b.into())));

        let word = |p: &Path| p.display().to_string();
        // (the runtime's own object goes in too, and no file comes before the archive: issue 15)
        let crt = d.join("dllcrt2.o");
        std::fs::write(&crt, b"crt").unwrap();
        let out = d.join("b/a.o"); // (an output named as an object is none)
        let args = [
            "ld.lld",
            "-o",
            &word(&out),
            &word(&crt),
            "-Ldir",
            &word(&objects[0]),
            &word(&objects[2]),
            "gone.o",
            "-lucrt",
        ]
        .map(String::from);
        let all = direct_objects(&args, &[objects[0].clone(), objects[2].clone()]);
        assert_eq!(all, [crt, objects[0].clone(), objects[2].clone()]);
        let archive = word(&archive);
        assert_eq!(
            bundled(&args[..], &all, Path::new(&archive), &["own".into()]),
            [
                "ld.lld",
                "--whole-archive",
                &archive,
                "--no-whole-archive",
                "--undefined=own",
                "-o",
                &word(&out),
                "-Ldir",
                "gone.o",
                "-lucrt"
            ]
        );
    }

    /// A COFF object: `sections` (name, size, COMDAT selection or 0), `symbols` (name, section from 1, storage class),
    /// with a section symbol and its definition for each section, as clang writes them.
    fn coff(sections: &[(&str, u32, u8)], symbols: &[(&str, i16, u8)]) -> Vec<u8> {
        let (mut strings, mut table) = (Vec::new(), Vec::new());
        let mut symbol = |name: &str, section: i16, class: u8, aux: Option<(u32, u8)>| {
            if name.len() <= 8 {
                table.extend(format!("{name:\0<8}").bytes());
            } else {
                table.extend([0; 4]);
                table.extend((4 + strings.len() as u32).to_le_bytes());
                strings.extend(name.bytes().chain([0]));
            }
            table.extend([0; 4]);
            table.extend(section.to_le_bytes());
            table.extend([0, 0, class, aux.is_some() as u8]);
            if let Some((size, selection)) = aux {
                table.extend(size.to_le_bytes());
                table.extend([0; 10]);
                table.extend([selection, 0, 0, 0]);
            }
        };
        for (i, &(name, size, selection)) in sections.iter().enumerate() {
            symbol(name, i as i16 + 1, 3, Some((size, selection)));
        }
        symbols.iter().for_each(|&(name, section, class)| symbol(name, section, class, None));
        let mut o = Vec::new();
        o.extend(0x8664u16.to_le_bytes());
        o.extend((sections.len() as u16).to_le_bytes());
        o.extend([0; 4]);
        o.extend((20 + 40 * sections.len() as u32).to_le_bytes());
        o.extend((table.len() as u32 / 18).to_le_bytes());
        o.extend([0; 4]);
        for &(name, size, selection) in sections {
            o.extend(format!("{name:\0<8}").bytes());
            o.extend([0; 8]);
            o.extend(size.to_le_bytes());
            o.extend([0; 16]);
            o.extend(if selection == 0 { 0x20u32 } else { 0x1020 }.to_le_bytes());
        }
        o.extend(table);
        o.extend((4 + strings.len() as u32).to_le_bytes());
        o.extend(strings);
        o
    }

    /// The archive's own symbol table: each symbol, and the name field of the member its offset is of.
    fn archive_symbols(bytes: &[u8]) -> Vec<(String, String)> {
        if &bytes[8..24] != b"/               " {
            return Vec::new();
        }
        let be = |i: usize| u32::from_be_bytes(bytes[i..i + 4].try_into().unwrap()) as usize;
        let n = be(68);
        let mut names = bytes[72 + 4 * n..].split(|&b| b == 0);
        (0..n)
            .map(|i| {
                let at = be(72 + 4 * i);
                let member = String::from_utf8(bytes[at..at + 16].to_vec()).unwrap().trim().to_string();
                (String::from_utf8(names.next().unwrap().to_vec()).unwrap(), member)
            })
            .collect()
    }

    /// The console's failed links (issue 15, and a player's log of 4.0.43): the linker named every export as undefined and
    /// nothing else, three links in a row. It says just that of an archive it read but did not take whole, which it asks
    /// the drive about a second time: with no symbol table there is then nothing in it to find.
    #[test]
    fn an_archive_not_taken_whole_still_gives_every_object() {
        let d = crate::testdir("symtab");
        let objects = [d.join("one.o"), d.join("two.o"), d.join("crtend.o")];
        // (a name two objects may each define, a template's, finds only one of them: it is not the object's own)
        let one = coff(
            &[(".text", 0, 0), (".text$a", 9, 2), (".text$b", 9, 1)],
            &[("shared", 2, 2), ("own_name_of_one", 3, 2)],
        );
        let two = coff(&[(".text", 5, 0)], &[("gone", 0, 2), ("local", 1, 3), ("two", 1, 2)]);
        // (the runtime's empty one: nothing in it to miss)
        let empty = coff(&[(".text", 0, 0), (".debug$S", 156, 0)], &[]);
        for (o, bytes) in objects.iter().zip([&one, &two, &empty]) {
            std::fs::write(o, bytes).unwrap();
        }
        let archive = d.join("x.a");
        let mut said = Vec::new();
        assert_eq!(
            write_archive(&archive, &objects, &mut |done, all| said.push((done, all))).unwrap(),
            ["own_name_of_one", "two"]
        );
        let all = objects.iter().map(|o| std::fs::metadata(o).unwrap().len()).sum::<u64>();
        assert!(said.len() == objects.len() && said.is_sorted() && said.last() == Some(&(all, all)), "{said:?}");
        let found = archive_symbols(&std::fs::read(&archive).unwrap());
        assert_eq!(found, [("own_name_of_one", "/0"), ("two", "/7")].map(|(s, m)| (s.to_string(), m.to_string())));
        // (an object with something in it and no name of its own: no table at all, so the link says so as before,
        // rather than a game without it)
        std::fs::write(&objects[1], coff(&[(".ctors", 8, 0)], &[("local", 1, 3)])).unwrap();
        assert!(write_archive(&archive, &objects, &mut |_, _| {}).unwrap().is_empty());
        assert_eq!(archive_symbols(&std::fs::read(&archive).unwrap()), []);
    }

    /// The same with the linker itself, where `LONGSHOT_MINGW` names llvm-mingw: linked whole and not whole, the module
    /// holds an object nothing refers to (a constructor's), and without the table the linker says what the console's said.
    #[test]
    fn the_linker_finds_every_object_whole_or_not() {
        let Some(bin) = std::env::var_os("LONGSHOT_MINGW").map(|m| PathBuf::from(m).join("bin")) else { return };
        let d = crate::testdir("symtab-lld");
        let mut objects = Vec::new();
        for (name, code) in [
            ("start", "int __stdcall DllMainCRTStartup(void *a, unsigned b, void *c) { return 1; }"),
            ("main", "int helper(void); __declspec(dllexport) int longshot_uwp_main(void) { return helper(); }"),
            ("helper", "int helper(void) { return 3; }"),
            ("alone", "int seen; __attribute__((constructor)) static void s(void) { seen = 7; }"),
        ] {
            let (c, o) = (d.join(format!("{name}.c")), d.join(format!("{name}.o")));
            std::fs::write(&c, code).unwrap();
            let clang = bin.join("x86_64-w64-mingw32-clang");
            let mut made = std::process::Command::new(clang);
            made.args(["-O1", "-ffunction-sections", "-c", "-o"]).args([&o, &c]);
            assert!(made.status().unwrap().success());
            objects.push(o);
        }
        let archive = d.join("x.a");
        let own = write_archive(&archive, &objects, &mut |_, _| {}).unwrap();
        let word = |p: &Path| p.display().to_string();
        let (dll, map) = (d.join("x.dll"), d.join("x.map"));
        let args =
            ["ld.lld", "-m", "i386pep", "--shared", "-e", "DllMainCRTStartup", "--gc-sections"].map(String::from);
        let args = [&args[..], &["-Map".into(), word(&map), "-o".into(), word(&dll)]].concat();
        let link = |args: &[String]| {
            let out = std::process::Command::new(bin.join("ld.lld")).args(&args[1..]).output().unwrap();
            (out.status.success(), String::from_utf8_lossy(&out.stderr).to_string())
        };
        let whole = bundled(&args, &objects, &archive, &own);
        let not_whole: Vec<String> = whole.iter().filter(|a| !a.contains("whole-archive")).cloned().collect();
        // (and by a list of them, one outside its folder and one with a space in its name)
        let far = crate::testdir("symtab-lld far").join("a far one.o");
        std::fs::rename(objects.pop().unwrap(), &far).unwrap();
        let list = d.join("list.a");
        let named = [&objects[..], std::slice::from_ref(&far)].concat();
        write_list(&list, &named).unwrap();
        assert!(std::fs::metadata(&list).unwrap().len() < 1000);
        let listed = bundled(&args, &named, &list, &[]);
        for (args, last) in [(&whole, "alone.o"), (&not_whole, "alone.o"), (&listed, "a far one.o")] {
            let (ok, said) = link(args);
            assert!(ok, "{said}");
            let map = std::fs::read_to_string(&map).unwrap();
            let there = |o: &PathBuf| map.contains(&*o.file_name().unwrap().to_string_lossy());
            assert!(objects.iter().all(there) && map.contains(last), "{map}");
        }
        // (one it cannot open: said by name, and the link is run again)
        std::fs::remove_file(&far).unwrap();
        let (ok, said) = link(&listed);
        assert!(!ok && object_refused(&said) && said.contains("a far one.o"), "{said}");
    }

    #[cfg(windows)]
    #[test]
    fn drive_letter_in_the_output_is_not_a_linker_option() {
        // Cargo runs the package tests in the package directory. These existing files stand in for
        // the output and a named input, so the drive-relative spelling resolves on the same drive.
        let output = std::path::absolute("Cargo.toml").unwrap();
        let input = std::path::absolute("src/link.rs").unwrap();
        assert!(output.is_file() && input.is_file());
        let cmd = vec![
            "clang".into(),
            "-o".into(),
            output.display().to_string(),
            format!("-Xlink=/order:@{}", input.display()),
        ];
        assert_eq!(link_inputs(&cmd, &output), (Vec::new(), vec![input]));
    }

    /// The link's own output is never one of its inputs, though its whole path holds a `:` (Windows' drive: `C:/w/x.exe`,
    /// whose `/w/x.exe` after it is the same file): in the key it would change it at each link, and nothing would be
    /// found unchanged. A file named inside an option is still an input.
    #[test]
    fn the_output_is_not_an_input_whatever_its_path_holds() {
        let d = crate::testdir("inputs");
        let (out, order) =
            (std::path::absolute(d.join("x.exe")).unwrap(), std::path::absolute(d.join("order.txt")).unwrap());
        std::fs::write(&out, b"the last link's").unwrap();
        std::fs::write(&order, b"f\n").unwrap();
        let cmd = vec![
            "clang".to_string(),
            "-o".into(),
            out.display().to_string(),
            format!("-Wl,--symbol-ordering-file={}", order.display()),
        ];
        let (objs, others) = link_inputs(&cmd, &out);
        assert!(objs.is_empty());
        assert_eq!(others, [PathBuf::from(order.display().to_string())], "the ordering file, and not the output");
    }

    #[test]
    fn an_options_value_is_after_its_separator_never_a_drives_colon() {
        assert_eq!(option_value("/map:C:/o/y.map"), Some("C:/o/y.map"));
        assert_eq!(option_value("/order:@C:\\o\\order.txt"), Some("@C:\\o\\order.txt"));
        assert_eq!(option_value("--symbol-ordering-file=C:/o/order.txt"), Some("C:/o/order.txt"));
        assert_eq!(option_value("-Map=/o/x.map"), Some("/o/x.map"));
        assert_eq!(option_value("C:/w/x.exe"), None, "a whole path");
        assert_eq!(option_value("c:\\w\\x.exe"), None);
        assert_eq!(option_value("-Wl,--out-implib,C:/w/x.lib"), None, "a path after a comma");
        assert_eq!(option_value("/w/x.exe"), None);
    }

    #[cfg(unix)]
    #[test]
    fn a_linker_that_hangs_is_stopped() {
        let start = |script: &str| std::process::Command::new("sh").args(["-c", script]).spawn().unwrap();
        let t = Instant::now();
        let mut hangs = start("exec sleep 60");
        let (short, long) = (Duration::from_millis(300), Duration::from_secs(60));
        let watch =
            |idle, most| Watch { idle, writes: idle, most, gone: long, writing: &|| None, stopping: &|_| {}, stop };
        let ended = |child: &mut Child, idle, most| match ended(child, &watch(idle, most), &mut |_, _| {})? {
            End::Itself(s) => Ok(Some(s)),
            End::Stopped => std::io::Result::Ok(None),
            End::Stays => panic!("not gone"),
        };
        assert_eq!(ended(&mut hangs, short, long).unwrap(), None);
        assert!(t.elapsed() < Duration::from_secs(20) && hangs.try_wait().unwrap().is_some(), "stopped, and gone");
        assert_eq!(ended(&mut start("exit 3"), long, long).unwrap().and_then(|s| s.code()), Some(3));
        // (issue 43: one that is slow but works goes on past what one that does nothing gets, though not for ever)
        if cfg!(target_os = "linux") {
            let works = "i=0; while [ $i -lt 1500000 ]; do i=$((i+1)); done; exit 4";
            let t = Instant::now();
            assert_eq!(ended(&mut start(works), short, long).unwrap().and_then(|s| s.code()), Some(4));
            assert!(t.elapsed() > short, "too quick to say anything: {:?}", t.elapsed());
            let mut spins = start("while :; do :; done");
            assert_eq!(ended(&mut spins, short, Duration::from_secs(1)).unwrap(), None);
            assert!(spins.try_wait().unwrap().is_some(), "stopped in the end");
        }
    }

    /// (issue 47: it waited for the drive, and the build gave up 20 s after it stopped it)
    #[cfg(unix)]
    #[test]
    fn a_linker_that_waits_for_the_drive_gets_its_time() {
        let start = |script: &str| std::process::Command::new("sh").args(["-c", script]).spawn().unwrap();
        let ms = Duration::from_millis;
        // (a stop that takes hold only when the drive is done, as the system's does)
        let stays = |_: &mut Child| {};
        let watch = Watch {
            idle: ms(100),
            writes: ms(100),
            most: ms(60_000),
            gone: ms(20_000),
            writing: &|| None,
            stopping: &|_| {},
            stop: stays,
        };
        assert_eq!(ended(&mut start("exec sleep 1"), &watch, &mut |_, _| {}).unwrap(), End::Stopped);
        let mut still = start("exec sleep 60");
        assert_eq!(ended(&mut still, &Watch { gone: ms(200), ..watch }, &mut |_, _| {}).unwrap(), End::Stays);
        stop(&mut still);
        let _ = still.wait();
        // (one that writes its output may do nothing for longer, though not for ever)
        let writes = Watch { writes: ms(5_000), writing: &|| Some(1), stop, ..watch };
        let itself = ended(&mut start("sleep 1; exit 5"), &writes, &mut |_, _| {}).unwrap();
        assert!(matches!(itself, End::Itself(s) if s.code() == Some(5)), "{itself:?}");
        let writes = Watch { writes: ms(400), ..writes };
        assert_eq!(ended(&mut start("exec sleep 60"), &writes, &mut |_, _| {}).unwrap(), End::Stopped);
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn a_console_s_linker_that_stands_still_is_followed_by_one_with_one_thread() {
        use std::os::unix::fs::PermissionsExt;
        let d = std::env::temp_dir().join(format!("build-compile-stuck-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        // (a compiler that stands still with more than one thread, as `how` says, and links with one)
        let cc = d.join("clang");
        let dll = d.join("game.dll");
        let compiler = |how: &str| {
            let text = format!(
                "#!/bin/sh\ncase \"$*\" in\n*-dumpmachine*) echo x86_64-w64-windows-gnu; exit 0;;\n*-###*) exit 1;;\nesac\n\
                 echo \"$*\" >> {0}/ran\ncase \"$*\" in\n*--threads=1*) echo one > {0}/game.dll; exit 0;;\nesac\n{how}\n",
                d.display()
            );
            std::fs::write(&cc, text).unwrap();
            std::fs::set_permissions(&cc, std::fs::Permissions::from_mode(0o755)).unwrap();
            let _ = std::fs::remove_file(d.join("ran"));
            let _ = std::fs::remove_file(&dll);
        };
        let ran = || std::fs::read_to_string(d.join("ran")).unwrap_or_default().lines().count();
        let cmd = [cc.display().to_string(), "-shared".into(), "-o".into(), dll.display().to_string()];
        let link = |limits: Limits| {
            let lines = std::cell::RefCell::new(Vec::new());
            let l = run_within(&cmd, &dll, "id", &|t| lines.borrow_mut().push(t.to_string()), limits).unwrap();
            (l, lines.into_inner().join("\n"))
        };
        let ms = Duration::from_millis;
        let console = Limits {
            console: true,
            direct: false,
            stuck: Some(ms(150)),
            writes: ms(150),
            gone: ms(20_000),
            beside: ms(20_000),
            stop,
            idle: ms(20_000),
            most: ms(60_000),
        };

        compiler("exec sleep 60");
        let (l, said) = link(console);
        assert!(l.ok && ran() == 2 && std::fs::read_to_string(&dll).unwrap() == "one\n", "{said}");
        assert!(
            said.contains("it had not begun to write the game") && said.contains("linking again in 0 s, try 2"),
            "{said}"
        );
        assert!(!began_path(&dll).exists());

        // (the app was closed as one stood still: the next build does not go through that again)
        compiler("exec sleep 60");
        std::fs::write(began_path(&dll), "").unwrap();
        let (l, said) = link(console);
        assert!(l.ok && ran() == 1 && said.contains("one thread") && !began_path(&dll).exists(), "{said}");

        // (one that had written all of it and only did not end has done its work)
        compiler(&format!("echo many > {0}/game.dll; exec sleep 60", d.display()));
        let (l, said) = link(console);
        assert!(l.ok && ran() == 1 && said.contains("only did not end"), "{said}");
        assert_eq!(std::fs::read_to_string(&dll).unwrap(), "many\n");

        // (a part of it is not the game, nor is the one of the build before)
        compiler(&format!("echo old > {0}/game.dll; echo part > {0}/game.dll.tmp1a2b3c4; exec sleep 60", d.display()));
        let (l, said) = link(Limits { stuck: None, idle: ms(150), ..console });
        assert!(!l.ok && ran() == 1 && l.said.contains(HUNG) && said.contains("it was writing the game"), "{said}");
        std::fs::remove_file(d.join("game.dll.tmp1a2b3c4")).unwrap();
        assert_eq!(came(&dll, std::time::SystemTime::now() + ms(60_000)), Came::Nothing);

        // (issue 47: one that can't be stopped. The next runs beside it, and the build says what is left; the build after it, with
        // the console not restarted, has one thread)
        compiler("exec sleep 5");
        let (l, said) = link(Limits { beside: ms(200), gone: ms(200), stop: |_| {}, ..console });
        assert!(l.ok && ran() == 2 && std::fs::read_to_string(&dll).unwrap() == "one\n", "{said}");
        assert!(said.contains("is not gone yet") && said.contains("restart the console before you play"), "{said}");
        assert!(began_path(&dll).exists());
        std::fs::remove_file(began_path(&dll)).unwrap();

        // (a PC's is stopped once, as before)
        compiler("exec sleep 60");
        let (l, said) = link(Limits { console: false, stuck: None, idle: ms(150), ..console });
        assert!(!l.ok && ran() == 1 && said.is_empty(), "{said}");
        std::fs::remove_dir_all(&d).unwrap();
    }

    /// A PE image of one section, `body` its contents
    fn image(body: &[u8]) -> Vec<u8> {
        let mut b = vec![0; 0x200];
        b[..2].copy_from_slice(b"MZ");
        b[0x3C] = 0x40;
        b[0x40..0x44].copy_from_slice(b"PE\0\0");
        b[0x46] = 1; // (sections; no optional header)
        b[0x58 + 16..0x58 + 20].copy_from_slice(&(body.len() as u32).to_le_bytes());
        b[0x58 + 20..0x58 + 24].copy_from_slice(&0x200u32.to_le_bytes());
        b.extend(body);
        b
    }

    /// (a Series X's linker stood still seven times in a row, with one thread too, and the player closed the app each time)
    #[test]
    #[cfg(target_os = "linux")]
    fn a_console_s_linker_gives_the_game_to_the_builder() {
        use std::os::unix::fs::PermissionsExt;
        let d = std::env::temp_dir().join(format!("build-compile-pours-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        let at = |n: &str| d.join(n);
        let script = |n: &str, text: String| {
            std::fs::write(at(n), format!("#!/bin/sh\ncd {}\n{text}\n", d.display())).unwrap();
            std::fs::set_permissions(at(n), std::fs::Permissions::from_mode(0o755)).unwrap();
        };
        let dll = at("game.dll");
        let whole = image(&[b'x'; 5000]);
        std::fs::write(at("whole"), &whole).unwrap();
        for o in ["a.o", "b.o"] {
            std::fs::write(at(o), o).unwrap();
        }
        let p = d.display();
        script(
            "clang",
            format!(
                "case \"$*\" in\n*-dumpmachine*) echo x86_64-w64-windows-gnu;;\n\
                 *-###*) echo ' \"{p}/ld.lld\" \"-o\" \"{p}/game.dll\" \"{p}/a.o\" \"{p}/b.o\"' >&2;;\nesac"
            ),
        );
        // (each try's line: one thread or more, and where its output goes; `mapped`, `first`, ...: what the script does then)
        let linker = |how: &str| {
            let _ = std::fs::remove_file(at("ran"));
            let _ = std::fs::remove_file(&dll);
            script(
                "ld.lld",
                format!(
                    "a=$(cat ${{1#@}}); t=many; o=mapped\ncase \"$a\" in *--threads=1*) t=one;; esac\n\
                     [ \"$(echo \"$a\" | grep -A1 '^-o$' | tail -1)\" = - ] && o=given\n\
                     echo $t $o >> ran\nn=$(grep -c . ran)\n{how}"
                ),
            );
        };
        let ran = || std::fs::read_to_string(at("ran")).unwrap_or_default().replace('\n', ";");
        let cmd = [at("clang"), "-shared".into(), "-o".into(), dll.clone(), at("a.o"), at("b.o")]
            .map(|a: PathBuf| a.display().to_string());
        let ms = Duration::from_millis;
        let console = Limits {
            console: true,
            direct: true,
            stuck: Some(ms(300)),
            writes: ms(2_000),
            gone: ms(20_000),
            beside: ms(20_000),
            stop,
            idle: ms(30_000),
            most: ms(60_000),
        };
        let link = || {
            let lines = std::cell::RefCell::new(Vec::new());
            let l = run_within(&cmd, &dll, "id", &|t| lines.borrow_mut().push(t.to_string()), console).unwrap();
            (l, lines.into_inner().join("\n"))
        };
        let clean = || {
            !std::fs::read_dir(&d).unwrap().flatten().any(|e| {
                let n = e.file_name().to_string_lossy().into_owned();
                n.contains(".tmp") || n.ends_with(".a") || n.ends_with(".linking")
            })
        };
        let is_whole = || std::fs::read(&dll).is_ok_and(|b| b == whole);

        // (nothing wrong: the builder writes what it gives, and what an earlier one left is gone)
        linker("cat whole");
        std::fs::write(at("game.dll.tmp1a2b3c4"), "800 MB").unwrap();
        let (l, said) = link();
        assert!(l.ok && is_whole() && ran() == "many given;" && clean(), "{said} {}", ran());

        // (it stands still whatever its threads: the third writes the file itself, and nobody had to close the app)
        linker("[ $o = given ] && exec sleep 60; cat whole > game.dll");
        let t = Instant::now();
        let (l, said) = link();
        assert!(l.ok && is_whole() && ran() == "many given;one given;one mapped;" && clean(), "{said} {}", ran());
        assert!(said.contains("writes the game another way: linking again in 0 s, try 3"), "{said}");
        assert!(t.elapsed() < ms(20_000), "{:?}", t.elapsed());

        // (the app was closed in the last one: one thread from the start, and still not its last chance)
        linker("[ $n = 1 ] && exec sleep 60; cat whole > game.dll");
        std::fs::write(began_path(&dll), "").unwrap();
        let (l, said) = link();
        assert!(l.ok && is_whole() && ran() == "one given;one mapped;" && clean(), "{said} {}", ran());

        // (slow, and no processor time to speak of, but more of it comes: not one that stands still)
        linker("for i in 0 1 2 3 4 5 6 7; do dd if=whole bs=700 skip=$i count=1 2>/dev/null; sleep 0.13; done");
        let (l, said) = link();
        assert!(l.ok && is_whole() && ran() == "many given;", "{said} {}", ran());

        // (it gave all of it and only did not end)
        linker("cat whole; exec sleep 60");
        let (l, said) = link();
        assert!(l.ok && is_whole() && ran() == "many given;" && said.contains("only did not end"), "{said}");

        // (a part is not the game, though the linker says it went well; nor is a memory it did not get the end of the build)
        for how in ["head -c 3000 whole", "echo 'ld.lld: error: failed to open -: not enough memory' >&2; exit 1"] {
            linker(&format!("[ $o = given ] && {{ {how}; exit; }}; cat whole > game.dll"));
            let (l, said) = link();
            assert!(l.ok && is_whole() && ran() == "many given;many mapped;" && clean(), "{said} {}", ran());
        }

        // (a fault of the objects' is one, at once)
        linker("echo 'ld.lld: error: undefined symbol: gone' >&2; exit 1");
        let (l, said) = link();
        assert!(!l.ok && !l.input_left_out() && ran() == "many given;" && clean(), "{said} {}", ran());
        assert!(!dll.exists());
        std::fs::remove_dir_all(&d).unwrap();
    }

    /// (a Series X's update compiled the whole game again for over an hour: the linker had left out the game's Rust)
    #[test]
    fn a_library_left_out_is_not_the_objects_fault() {
        let d = std::env::temp_dir().join(format!("build-compile-library-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        let library = |name: &str, wide: bool, names: &[&str]| {
            let n = names.len() as u64;
            let mut table = if wide { n.to_be_bytes().to_vec() } else { (n as u32).to_be_bytes().to_vec() };
            table.resize(table.len() * (1 + names.len()), 0);
            names.iter().for_each(|s| table.extend(s.bytes().chain([0])));
            let kind = if wide { "/SYM64/" } else { "/" };
            let mut b =
                format!("!<arch>\n{kind:<16}{:<12}{:<6}{:<6}{:<8}{:<10}`\n", 0, 0, 0, 0, table.len()).into_bytes();
            b.extend(table);
            std::fs::write(d.join(name), b).unwrap();
            d.join(name)
        };
        let rust = library("game_rust.a", false, &["hos_site_on_wide_bubble", "hos_anim_advance"]);
        let wide = library("libwide.a", true, &["wide_one"]);
        std::fs::write(d.join("not.a"), "no archive").unwrap();
        let args = ["ld.lld", "-o", "game.dll", "game.link1.a", "not.a", &rust.display().to_string()]
            .map(String::from)
            .into_iter()
            .chain([format!("-L{}", d.display()), "-lwide".into(), "-lnone".into()])
            .collect::<Vec<_>>();
        let find = |said: &str| {
            let mut l = Linked { ok: false, skipped: false, said: said.into(), library: None };
            l.library = library_left_out(&l, &args);
            (l.input_left_out(), l.library)
        };
        let player = "ld.lld: error: undefined symbol: hos_site_fn_gone\n>>> referenced by game.link1.a(lifted_80228f10.o)\n\
                      ld.lld: error: undefined symbol: hos_anim_advance\n>>> referenced by game.link1.a(lifted_80289590.o)";
        assert_eq!(find(player), (true, Some(rust)));
        assert_eq!(find("ld.lld: error: undefined symbol: wide_one"), (true, Some(wide)));
        // (in no library, or only a part of a name that is)
        for said in ["ld.lld: error: undefined symbol: hos_anim", "ld.lld: error: duplicate symbol: wide_one", ""] {
            assert_eq!(find(said), (false, None), "{said}");
        }
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_game_whose_link_was_stopped_is_not_linked() {
        let d = std::env::temp_dir().join(format!("build-compile-linked-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        let dll = d.join("game.dll");
        assert!(!linked_before(&dll));
        std::fs::write(&dll, b"MZ").unwrap();
        assert!(!linked_before(&dll), "the link took its record away and never ended");
        std::fs::write(d.join("game.dll.linkkey"), b"{}").unwrap();
        assert!(linked_before(&dll));
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn maps_and_named_files() {
        let cmd: Vec<String> =
            ["clang", "-Xlinker", "-Map=/o/x.map", "-Xlinker", "-Xlink=/map:/o/y.map"].map(String::from).to_vec();
        assert_eq!(link_maps(&cmd), [PathBuf::from("/o/x.map"), PathBuf::from("/o/y.map")]);
    }
}
