//! Save my pipeline list (the Insert menu's Developer page): the pipelines this play built (shader hashes and draw
//! state, no game data: `longshot_pipeline_states.bin`) with the "Submit your pipelines" issue's template filled in
//! from this run, zipped into the Downloads folder; then the report on the clipboard, the folder shown and the issue
//! opened in the browser, on a worker so that no frame waits. Nothing is uploaded: the player attaches the zip.
//!
//! The renderer writes the list out and says what it alone knows ([`LsPipelineList`]). In a run the sandbox confines,
//! the builder saves the zip and opens the folder and the issue (the game can write neither Downloads nor start a
//! browser). The builders make the same zip with `longshot-builder share` (`build-assets`' `share.rs`): the same two
//! files, the same checks of the list, the same template lines (`tests/test_pipeline_share.py` holds the two).

use std::io::Write as _;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU8, Ordering};

use host_sys::settings_link::{LsPipelineList, c_text};

mod platform;

#[cfg(test)]
mod tests;

/// The issue the zip goes to.
pub const ISSUE_URL: &str = "https://git.magicbean.dev/MagicBeanDev/Longshot/issues/14";
const LIST_NAME: &str = "longshot_pipeline_states.bin";
const REPORT_NAME: &str = "longshot_pipeline_report.txt";
/// The issue's template, its lines in its order.
const FIELDS: [&str; 8] = [
    "Longshot version",
    "OS, GPU and driver",
    "Output resolution",
    "Upscaler + render resolution",
    "Frame generation / HDR",
    "Mods or texture packs",
    "Where you played (areas, dungeons, age, night/rain, ...)",
    "Pipelines",
];
/// By the engine an Upscaler value runs (`gpu/vk/upscaler_rows.h`'s numbers).
const UPSCALERS: [&str; 11] = [
    "Game's own",
    "NVIDIA DLSS",
    "NVIDIA DLAA",
    "AMD FSR 3.1",
    "AMD FSR 4",
    "AMD FSR 4 Native AA",
    "Off (no upscaling)",
    "Intel XeSS",
    "Intel XeSS Native AA",
    "Snapdragon GSR 2",
    "MAKO Scaler",
];
/// The Render resolution value's share of the output, in percent (`gpu/vk/upscaler_rows.h` `kPercent`).
const PERCENT: [u32; 10] = [0, 100, 75, 67, 50, 58, 33, 42, 83, 92];

/// The row's state (`LsRendererStatus.pipeline_list`): none this run, saving, saved, not saved.
const NONE: u8 = 0;
const SAVING: u8 = 1;
const SAVED: u8 = 2;
const NOT_SAVED: u8 = 3;
static STATE: AtomicU8 = AtomicU8::new(NONE);

/// The row's state now.
pub fn state() -> u8 {
    STATE.load(Ordering::Acquire)
}

/// The row's press: the list saved on a worker. A press while one works is ignored.
pub fn press() {
    if STATE.swap(SAVING, Ordering::AcqRel) == SAVING {
        return;
    }
    let spawned = std::thread::Builder::new().name("ls-pipelines".into()).spawn(|| {
        let saved = save();
        STATE.store(if saved { SAVED } else { NOT_SAVED }, Ordering::Release);
    });
    if let Err(e) = spawned {
        // (no thread to be had: the next press works)
        host_sys::log::warn(&format!("menu: Save my pipeline list: {e}"));
        STATE.store(NOT_SAVED, Ordering::Release);
    }
}

/// The list's records as `scripts/pipeline_states.py --check` counts them: "HKSTATE2" with 552-byte records or
/// "HKSTATE1" with 528, whole records, at least one. `Err` says why it is not one to share, in the player's words.
fn check_list(bytes: Option<&[u8]>) -> Result<u64, String> {
    let Some(bytes) = bytes else {
        return Err(format!(
            "No pipeline list yet: {LIST_NAME} is not in the game folder's cache folder. The game writes it as you \
             play: play a while, then save it again."
        ));
    };
    let size = bytes.get(8..12).map_or(0, |s| u32::from_le_bytes([s[0], s[1], s[2], s[3]]));
    let head = bytes.get(..8);
    let v2 = head == Some(b"HKSTATE2") && size == 552;
    let v1 = head == Some(b"HKSTATE1") && size == 528;
    if !v1 && !v2 {
        return Err(format!("{LIST_NAME} cannot be shared: it is not a pipeline state list this build reads."));
    }
    let size = size as usize;
    let over = (bytes.len() - 12) % size;
    if over != 0 {
        return Err(format!(
            "{LIST_NAME} cannot be shared: cut short ({over} bytes over the last whole record). Delete it, play \
             again, then save it again."
        ));
    }
    match (bytes.len() - 12) / size {
        0 => Err(format!("{LIST_NAME} holds no pipelines yet. Play a while, then save it again.")),
        n => Ok(n as u64),
    }
}

/// How many of a checked list's records name a compute program: a version 2 record whose kind, its second last word,
/// is 1 (`gpu/vk/vk_draw.cpp` `StateRec2::kCompute`).
fn compute_count(bytes: &[u8]) -> usize {
    if !bytes.starts_with(b"HKSTATE2") {
        return 0;
    }
    bytes
        .get(12..)
        .unwrap_or_default()
        .as_chunks::<552>()
        .0
        .iter()
        .filter(|r| r[544..548] == 1u32.to_le_bytes())
        .count()
}

/// The Pipelines line: the count and the list's version, and how many of them are compute programs when it names any.
fn pipelines_text(n: u64, v2: bool, computes: usize) -> String {
    let version = if v2 { 2 } else { 1 };
    match computes {
        0 => format!("{n} (version {version})"),
        c => format!("{n} (version {version}, {c} of them compute programs)"),
    }
}

/// The issue's template, filled in: `- <field>: <value>` a line (an empty value: `- <field>:`, for the player).
fn template_lines(values: &[String; 8]) -> String {
    let line = |(field, v): (&&str, &String)| {
        if v.is_empty() { format!("- {field}:\n") } else { format!("- {field}: {v}\n") }
    };
    FIELDS.iter().zip(values).map(line).collect()
}

fn report_text(lines: &str) -> String {
    format!(
        "Attach this zip to a comment on {ISSUE_URL} and paste the lines below into it, with where you played filled \
         in.\nThe zip holds only {LIST_NAME} (shader hashes, formats and draw state, and the hashes of the compute \
         programs your play ran: no game code, game data or personal info) and this text.\n\n{lines}"
    )
}

/// The Output resolution line: the size, then in brackets the Handheld profile or the game's own size, and Ultrawide
/// (docked only).
fn output_text(w: u32, h: u32, handheld: bool, game_own: bool, ultrawide: bool) -> String {
    let mut extra = if handheld {
        "Handheld profile".to_owned()
    } else if game_own {
        "the game's own".to_owned()
    } else {
        String::new()
    };
    if ultrawide && !handheld {
        if !extra.is_empty() {
            extra.push_str(", ");
        }
        extra.push_str("Ultrawide on");
    }
    if extra.is_empty() { format!("{w}x{h}") } else { format!("{w}x{h} ({extra})") }
}

/// The upscaler and the 3D's size, in the report's English.
fn upscaler_text(upscaler: i32, resolution: i32, render: (u32, u32)) -> String {
    // (gpu/vk/upscaler_rows.h: DLSS 1, DLAA 2, FSR 3 3, FSR 4 4 and 5, XeSS 7 and 8, SGSR 2 9, MAKO 10)
    let (up, (w, h)) = (upscaler, render);
    let engine = match up {
        2 => 1,
        5 => 4,
        8 => 7,
        u => u,
    };
    let name = UPSCALERS[usize::try_from(engine).unwrap_or(0).min(UPSCALERS.len() - 1)];
    if let Some(native) = match up {
        2 => Some("DLAA"),
        5 => Some("FSR 4"),
        8 => Some("XeSS"),
        _ => None,
    } {
        return format!("{name}, Native ({native}, {w}x{h})");
    }
    let v = crate::engine_rules::snap_render(i64::from(up), i64::from(resolution));
    if w == 0 || h == 0 {
        return format!("{name}, Auto (dynamic)");
    }
    let percent = usize::try_from(v).ok().and_then(|v| PERCENT.get(v)).copied().unwrap_or(0);
    // (the vendors' mode names: Intel XeSS's, and DLSS's for the upscalers that scale by mode)
    let mode = match (up, percent) {
        (7, 92 | 83) => Some("Ultra Quality Plus"),
        (7, 75 | 67) => Some("Ultra Quality"),
        (7, 58 | 50) => Some("Balanced"),
        (7, 42 | 33) => Some("Ultra Performance"),
        (1 | 3 | 4 | 9, 67) => Some("Quality"),
        (1 | 3 | 4 | 9, 58) => Some("Balanced"),
        (1 | 3 | 4 | 9, 50) => Some("Performance"),
        (1 | 3 | 4 | 9, 33) => Some("Ultra Performance"),
        _ => None,
    };
    match mode {
        Some(mode) => format!("{name}, {mode} {percent}% ({w}x{h})"),
        None => format!("{name}, {percent}% ({w}x{h})"),
    }
}

fn framegen_hdr_text(framegen: i32, hdr: i32) -> String {
    let framegen = match framegen {
        ..=0 => "Off",
        1 => "Auto",
        _ => "Fixed",
    };
    let hdr = match hdr {
        1 => "Expanded",
        2 => "Native (the game's)",
        _ => "Off",
    };
    format!("{framegen} / {hdr}")
}

/// The mods the game loaded, by the emulators' layout: under the profile's mods, a folder holding `romfs` or `exefs`,
/// up to four folders deep; names starting with `.`, `-` or `_` are off.
fn find_mods(dir: &Path, name: &str, depth: u32, out: &mut Vec<String>) {
    if depth > 0 && (dir.join("romfs").is_dir() || dir.join("exefs").is_dir()) {
        out.push(name.to_owned());
        return;
    }
    if depth >= 4 {
        return;
    }
    let Ok(entries) = std::fs::read_dir(dir) else { return };
    for e in entries.flatten() {
        let file = e.file_name().to_string_lossy().into_owned();
        if !e.path().is_dir() || file.starts_with(['.', '-', '_']) {
            continue;
        }
        let under = if name.is_empty() { file.clone() } else { format!("{name}/{file}") };
        find_mods(&e.path(), &under, depth + 1, out);
    }
}

fn mods_text(mut names: Vec<String>) -> String {
    // (case-insensitive, as the builders sort)
    names.sort_by_key(|n| n.to_ascii_lowercase());
    if names.is_empty() { "none".to_owned() } else { names.join(", ") }
}

/// The zip's entries stored (no compression), each with the DOS date and time given: what any unzip and Forgejo take.
fn zip(entries: &[(&str, &[u8])], date: u16, time: u16) -> Vec<u8> {
    fn crc32(data: &[u8]) -> u32 {
        !data.iter().fold(!0u32, |crc, &b| {
            (0..8).fold(crc ^ u32::from(b), |c, _| if c & 1 != 0 { 0xEDB8_8320 ^ (c >> 1) } else { c >> 1 })
        })
    }
    fn u16le(out: &mut Vec<u8>, v: u16) {
        out.extend_from_slice(&v.to_le_bytes());
    }
    fn u32le(out: &mut Vec<u8>, v: u32) {
        out.extend_from_slice(&v.to_le_bytes());
    }
    // (a list is far under a zip's 4 GB: the renderer writes some hundreds of bytes a pipeline)
    let len32 = |n: usize| u32::try_from(n).unwrap_or(u32::MAX);
    let len16 = |n: usize| u16::try_from(n).unwrap_or(u16::MAX);
    let (mut out, mut dir) = (Vec::new(), Vec::new());
    for &(name, data) in entries {
        let (crc, size, at) = (crc32(data), len32(data.len()), len32(out.len()));
        for (to, central) in [(&mut out, false), (&mut dir, true)] {
            u32le(to, if central { 0x0201_4B50 } else { 0x0403_4B50 });
            if central {
                u16le(to, 20); // (made by: 2.0)
            }
            for v in [20, 0x0800, 0, time, date] {
                u16le(to, v); // (needs 2.0; names in UTF-8; stored)
            }
            for v in [crc, size, size] {
                u32le(to, v);
            }
            u16le(to, len16(name.len()));
            u16le(to, 0);
            if central {
                for v in [0u16, 0, 0] {
                    u16le(to, v); // (comment, disk, internal attributes)
                }
                u32le(to, 0);
                u32le(to, at);
            }
            to.extend_from_slice(name.as_bytes());
        }
        out.extend_from_slice(data);
    }
    let dir_at = len32(out.len());
    out.extend_from_slice(&dir);
    u32le(&mut out, 0x0605_4B50);
    for v in [0, 0, len16(entries.len()), len16(entries.len())] {
        u16le(&mut out, v);
    }
    u32le(&mut out, len32(dir.len()));
    u32le(&mut out, dir_at);
    u16le(&mut out, 0);
    out
}

/// The zip at `path`, through `<path>.new` made fresh (never one that was there, nor a link's target) and moved over
/// what was there.
fn write_zip(path: &Path, data: &[u8]) -> std::io::Result<()> {
    let mut part = path.as_os_str().to_owned();
    part.push(".new");
    let part = PathBuf::from(part);
    // (a run that stopped halfway; a link is removed, not followed)
    let _ = std::fs::remove_file(&part);
    let written = std::fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&part)
        .and_then(|mut f| f.write_all(data).and_then(|()| f.sync_all()))
        .and_then(|()| std::fs::rename(&part, path));
    if written.is_err() {
        let _ = std::fs::remove_file(&part);
    }
    written
}

/// What this run's template says, in its lines' order.
fn values(facts: &LsPipelineList, list: &[u8], pipelines: u64) -> [String; 8] {
    let start = crate::settings_now::at_start();
    let (chosen_w, chosen_h, handheld, saved_ultrawide) = start
        .map_or((0, 0, false, false), |s| (s.output_res_w, s.output_res_h, s.handheld_profile != 0, s.ultrawide > 0));
    // (Ultrawide on: the Aspect ratio is the screen's shape, as the Insert menu shows it)
    let side = |v: i32| u32::try_from(v).unwrap_or(0);
    let ultrawide = api::services::devices::follows_screen((side(chosen_w), side(chosen_h)), saved_ultrawide);
    // (the size chosen, 0 the game's own)
    let game_own = chosen_w <= 0 || (chosen_w, chosen_h) == (2048, 1152);
    let mut mods = Vec::new();
    if let Some(dir) = host_sys::paths::dir(host_sys::paths::Dir::Mods) {
        find_mods(&dir, "", 0, &mut mods);
    }
    [
        c_text(&facts.version),
        format!("{}; {}", platform::os_text(), c_text(&facts.device)),
        output_text(facts.output[0], facts.output[1], handheld, game_own, ultrawide),
        upscaler_text(facts.upscaler, facts.resolution, (facts.render[0], facts.render[1])),
        framegen_hdr_text(facts.framegen, facts.hdr),
        mods_text(mods),
        String::new(), // (where you played: the player's to fill in)
        pipelines_text(pipelines, list.starts_with(b"HKSTATE2"), compute_count(list)),
    ]
}

/// Counts pipelines in a D3D12 `YSP1 <count> <crc>` share file (`pipelines_to_share.txt`).
fn ysp1_count(bytes: &[u8]) -> Option<u64> {
    let text = std::str::from_utf8(bytes).ok()?;
    let mut count: Option<u64> = None;
    let mut ended = false;
    for line in text.lines() {
        let line = line.trim();
        if line == "YSP1 end" {
            ended = true;
        } else if let Some(rest) = line.strip_prefix("YSP1 ") {
            let n: u64 = rest.split_whitespace().next()?.parse().ok()?;
            if n > 0 {
                count = Some(count.unwrap_or(0).saturating_add(n));
            }
        }
    }
    if ended { count } else { None }
}

/// The whole of a press, on its worker: the zip written, then the clipboard, the folder and the issue. `false`: not
/// saved (the log says why).
fn save() -> bool {
    let Some(facts) = host_sys::settings_link::pipeline_list() else {
        host_sys::log::info("menu: Save my pipeline list: the renderer has no list");
        return false;
    };
    let path_str = c_text(&facts.path);
    let list = std::fs::read(&path_str).ok();
    if let Some(bytes) = list.as_deref()
        && let Some(pipelines) = ysp1_count(bytes)
    {
        let headless = host_sys::paths::switch("HOS_HEADLESS").is_some_and(|v| v != "0");
        let name = "pipelines_to_share.txt";
        let served = crate::builder_link::save_download(name, bytes, !headless);
        let folder = match &served {
            Some(Some(saved)) => saved.words(),
            Some(None) => {
                host_sys::log::info(&format!("menu: Save my pipeline list: {name} could not be written"));
                return false;
            }
            None => Path::new(&path_str).parent().map_or_else(String::new, |p| p.to_string_lossy().into_owned()),
        };
        host_sys::log::info(&format!("menu: Save my pipeline list: {name}, {pipelines} pipelines, in {folder}"));
        return true;
    }
    let pipelines = match check_list(list.as_deref()) {
        Ok(n) => n,
        Err(why) => {
            host_sys::log::info(&format!("menu: Save my pipeline list: {why}"));
            return false;
        }
    };
    let list = list.unwrap_or_default();
    let lines = template_lines(&values(&facts, &list, pipelines));
    let now = platform::local_time();
    let date = (now.year.saturating_sub(1980) << 9) | (now.month << 5) | now.day;
    let time = (now.hour << 11) | (now.minute << 5) | (now.second / 2);
    let report = report_text(&lines);
    let zip = zip(&[(LIST_NAME, &list), (REPORT_NAME, report.as_bytes())], date, time);
    let name = format!("longshot-pipelines-{:04}-{:02}-{:02}.zip", now.year, now.month, now.day);
    let headless = host_sys::paths::switch("HOS_HEADLESS").is_some_and(|v| v != "0");

    // (a run the sandbox confines: the builder saves it in Downloads and opens the folder; None: no builder serves)
    let served = crate::builder_link::save_download(&name, &zip, !headless);
    let (folder, written) = match &served {
        Some(Some(saved)) => (saved.words(), true),
        Some(None) => ("the Downloads folder".to_owned(), false),
        None => {
            let (dir, words) = platform::downloads();
            let written = write_zip(&dir.join(&name), &zip).is_ok();
            // (the log names no user: Downloads by its own name, the others in words)
            let words = words.map_or_else(
                || dir.file_name().map_or_else(String::new, |n| n.to_string_lossy().into_owned()),
                str::to_owned,
            );
            (words, written)
        }
    };
    if !written {
        host_sys::log::info(&format!("menu: Save my pipeline list: {name} could not be written"));
        return false;
    }
    host_sys::log::info(&format!("menu: Save my pipeline list: {name}, {pipelines} pipelines, in {folder}"));
    if headless {
        return true; // (a run without a window: nothing to show the browser or the folder on)
    }
    host_sys::settings_link::clipboard_put(&lines);
    if served.is_some() {
        // (the builder opened the folder it saved in)
        crate::builder_link::open(ISSUE_URL);
    } else {
        let (dir, _) = platform::downloads();
        platform::show_file(&dir.join(&name));
        platform::open(ISSUE_URL);
    }
    true
}
