//! What the builder itself is at, said while a step that is usually short goes on. A Series S's build stood 20 minutes in its
//! first step, which copies a few files, and neither the screen nor the log could say at which of them.

use crate::report::Reporter;
use std::path::Path;
use std::sync::mpsc::{RecvTimeoutError, Sender, channel};
use std::sync::{Mutex, PoisonError};
use std::time::Duration;

/// What was begun last, and how many were
static AT: Mutex<(u64, String)> = Mutex::new((0, String::new()));

/// `verb` begins with `path` ("copying", a file).
pub fn at(verb: &str, path: &Path) {
    let mut at = AT.lock().unwrap_or_else(PoisonError::into_inner);
    at.0 += 1;
    at.1 = format!("{verb} {}", path.display());
}

/// The signs of life: how many things were begun, the last of them, and the processor time used
type Signs = (u64, String, Option<Duration>);

fn signs() -> Signs {
    let (n, what) = AT.lock().unwrap_or_else(PoisonError::into_inner).clone();
    (n, what, crate::processor_time(std::process::id()))
}

/// Minutes of nothing before the line says what to do about it
const GIVE_UP: u32 = 5;

/// A line each minute until it is dropped ([`watch`]).
pub struct Watch {
    over: Option<Sender<()>>,
    thread: Option<std::thread::JoinHandle<()>>,
}

impl Drop for Watch {
    fn drop(&mut self) {
        self.over.take();
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

/// Says each minute from now on how long `step` ("reading your game files") takes, whether it still works, and at what it is.
/// `restart`: what a player restarts when it stands still ("the console").
pub fn watch(r: &Reporter, step: &'static str, restart: &'static str) -> Watch {
    watch_every(r, step, restart, Duration::from_secs(60), signs)
}

fn watch_every(
    r: &Reporter,
    step: &'static str,
    restart: &'static str,
    minute: Duration,
    signs: impl Fn() -> Signs + Send + 'static,
) -> Watch {
    let r = r.shared();
    let (over, ended) = channel::<()>();
    let run = move || {
        let (mut begun, _, mut used) = signs();
        let (mut minutes, mut still) = (0, 0);
        while ended.recv_timeout(minute) == Err(RecvTimeoutError::Timeout) {
            minutes += 1;
            let (n, what, took) = signs();
            // (its own minute costs less than 30 ms)
            let worked = n != begun
                || matches!((used, took), (Some(a), Some(b)) if b.saturating_sub(a) >= Duration::from_millis(30));
            still = if worked { 0 } else { still + 1 };
            (begun, used) = (n, took);
            let how = match still {
                0 => "it works".to_string(),
                n if n < GIVE_UP => format!("it did nothing for {n} min"),
                n => format!("it did nothing for {n} min: restart {restart}, then build again"),
            };
            let what = if what.is_empty() { String::new() } else { format!(" at {what}") };
            r.log(format!("  ({step} takes longer than usual: {minutes} min, {how}){what}"));
        }
    };
    // (no thread to be had: the build goes on without)
    let thread = std::thread::Builder::new().name("doing".into()).spawn(run).ok();
    Watch { over: Some(over), thread }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::report::Format;
    use std::io::Write;
    use std::sync::Arc;
    use std::sync::atomic::{AtomicU64, Ordering};

    #[derive(Clone, Default)]
    struct Buf(Arc<Mutex<Vec<u8>>>);
    impl Write for Buf {
        fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
            self.0.lock().unwrap().write(b)
        }
        fn flush(&mut self) -> std::io::Result<()> {
            Ok(())
        }
    }
    impl Buf {
        fn text(&self) -> String {
            String::from_utf8(self.0.lock().unwrap().clone()).unwrap()
        }
    }

    #[test]
    fn a_step_that_stands_still_says_at_which_file_and_what_to_do() {
        let out = Buf::default();
        let r = Reporter::to(Format::Json, Box::new(out.clone()));
        // (over within its first minute, as it usually is: nothing said)
        drop(watch(&r, "reading your game files", "the console"));
        assert_eq!(out.text(), "");
        // (the first two minutes a file is begun, in the third only the processor works, then nothing does)
        let asked = AtomicU64::new(0);
        let signs = move || {
            let n = asked.fetch_add(1, Ordering::Relaxed);
            (n.min(2), "copying exefs/main".to_string(), Some(Duration::from_millis(100 * n.min(3))))
        };
        let w = watch_every(&r, "reading your game files", "the console", Duration::from_millis(20), signs);
        std::thread::sleep(Duration::from_millis(900));
        drop(w);
        let said = out.text();
        let line = |n: u32, how: &str| {
            format!("(reading your game files takes longer than usual: {n} min, {how}) at copying exefs/main")
        };
        for (n, how) in [
            (1, "it works"),
            (2, "it works"),
            (3, "it works"),
            (4, "it did nothing for 1 min"),
            (7, "it did nothing for 4 min"),
            (8, "it did nothing for 5 min: restart the console, then build again"),
        ] {
            assert!(said.contains(&line(n, how)), "minute {n}: {said}");
        }
        std::thread::sleep(Duration::from_millis(300));
        assert_eq!(out.text(), said, "nothing more once the step is over");
        at("copying", Path::new("exefs/sdk"));
        assert!(super::signs().0 > 0 && super::signs().2.is_some());
    }
}
