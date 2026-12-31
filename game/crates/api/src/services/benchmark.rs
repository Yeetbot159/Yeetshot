//! `settingsHost.benchmark`: what the benchmark's tour (the system mod `system/fps-counter`) needs beside the numbers. The
//! player's saves copied aside before Link is taken round the map and put back after it, the game's autosave held from
//! before the first until a save is loaded, and the report written where a player finds the log. The saves are the host's
//! (`host/nn_fs.c` `hos_saves_keep`, `hos_saves_put_back`: put back through the journal a Commit goes through).
//!
//! Each file job runs on a thread of its own and settles its Promise there: the game goes on meanwhile.

use std::path::{Path, PathBuf};
use std::time::Duration;

use host_sys::files::{self, Saves};
use host_sys::log;

use crate::call::Promise;
use crate::error::{ApiError, ApiResult};
use crate::value::Value;

/// A report's text, at most.
const REPORT_MAX: usize = 1 << 20;
/// How often and how many times the saves are asked for again while the game is in the middle of one of its own.
const AGAIN: Duration = Duration::from_millis(250);
const TRIES: u32 = 40;

/// The ask made again while the game saves; how many files had changed, or why it was not done.
fn saves(what: &str, ask: fn() -> Saves) -> Result<u32, String> {
    for _ in 0..TRIES {
        match ask() {
            Saves::Done(n) => return Ok(n),
            Saves::Failed => return Err(format!("the saves could not be {what}")),
            Saves::Busy => std::thread::sleep(AGAIN),
        }
    }
    Err(format!("the saves could not be {what}: the game was saving all the while"))
}

/// The report whole, in a folder made for it.
fn write(path: &Path, text: &str) -> std::io::Result<()> {
    if let Some(folder) = path.parent() {
        std::fs::create_dir_all(folder)?;
    }
    std::fs::write(path, text)
}

/// `benchmark_reports/benchmark_<date>_<time>.txt` (UTC).
fn report_name() -> String {
    let t = super::gfx::shot_time_name(); // (YYYYMMDD-HHMMSS-mmm)
    format!(
        "benchmark_reports/benchmark_{}-{}-{}_{}-{}-{}.txt",
        &t[..4],
        &t[4..6],
        &t[6..8],
        &t[9..11],
        &t[11..13],
        &t[13..15]
    )
}

fn report(path: Option<PathBuf>, text: &str) -> Result<String, String> {
    let path = path.ok_or("there is no folder for the report")?;
    write(&path, text).map_err(|e| format!("the report could not be written to {}: {e}", path.display()))?;
    Ok(path.display().to_string())
}

/// One of the benchmark's asks, `op` as the schema lists them.
pub(super) fn ask(op: &str, text: &str, promise: Promise) -> ApiResult<()> {
    type Job = Box<dyn FnOnce() -> Result<String, String> + Send>;
    let job: Job = match op {
        "release" => {
            files::hold_autosave(false);
            promise.resolve(Value::String(String::new()));
            return Ok(());
        }
        "begin" => {
            files::hold_autosave(true); // (first: no autosave of the game's between the copy and the tour)
            Box::new(|| {
                saves("copied", files::saves_keep).map(|_| String::new()).inspect_err(|_| files::hold_autosave(false))
            })
        }
        "restore" => Box::new(|| saves("put back", files::saves_put_back).map(|n| n.to_string())),
        "report" => {
            if text.len() > REPORT_MAX {
                return Err(ApiError::argument(format!("text: {} bytes, at most {REPORT_MAX}", text.len())));
            }
            let (path, text) = (files::report_path(&report_name()), text.to_owned());
            Box::new(move || report(path, &text))
        }
        other => {
            let shown: String = other.chars().take(40).collect();
            return Err(ApiError::argument(format!(
                "op: \"begin\", \"restore\", \"report\" or \"release\", not {shown:?}"
            )));
        }
    };
    let what = op.to_owned();
    let begun = std::thread::Builder::new().name("lsmod-benchmark".into()).spawn(move || match job() {
        Ok(v) => {
            log::info(&format!("benchmark: {what}: done{}{v}", if v.is_empty() { "" } else { ", " }));
            promise.resolve(Value::String(v));
        }
        Err(why) => {
            log::warn(&format!("benchmark: {what}: {why}"));
            promise.reject(ApiError::settings_host("off_step", why));
        }
    });
    if let Err(e) = begun {
        files::hold_autosave(false);
        return Err(ApiError::host(format!("the benchmark's thread could not be made: {e}")));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_saves_are_asked_for_until_they_are_free() {
        static LEFT: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(3);
        let ask = || match LEFT.fetch_sub(1, std::sync::atomic::Ordering::Relaxed) {
            1 => Saves::Done(4),
            _ => Saves::Busy,
        };
        assert_eq!(saves("put back", ask), Ok(4));
        assert_eq!(saves("copied", || Saves::Failed), Err("the saves could not be copied".into()));
    }

    #[test]
    fn a_report_is_written_in_a_folder_of_its_own() {
        let name = report_name();
        assert!(name.starts_with("benchmark_reports/benchmark_20") && name.len() == 51, "{name}");
        let at = std::env::temp_dir().join(format!("longshot-benchmark-{}", std::process::id())).join(name);
        assert_eq!(report(Some(at.clone()), "benchmark: 30 fps\n"), Ok(at.display().to_string()));
        assert_eq!(std::fs::read_to_string(&at).unwrap(), "benchmark: 30 fps\n");
        std::fs::remove_dir_all(at.parent().unwrap().parent().unwrap()).unwrap();
        assert!(report(None, "").is_err());
    }
}
