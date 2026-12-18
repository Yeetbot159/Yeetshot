//! Every limit of a script mod's sandbox, by the values of the C runtime (`host/modapi/modrt_internal.h`'s top comment,
//! the Modding API spec's 7.5 and 12.6). A mod sees these: none changes without the spec.
//!
//! - **heap** 64 MB a mod, counted by our allocator over every allocation of its runtime and of its workers'. Past it
//!   the allocation fails and the script gets an out-of-memory error it cannot catch: the callback faults.
//! - **time** Every budget is of the user-mode CPU time of the mod's thread (`host_sys::time::thread_user_ns`: Linux
//!   `RUSAGE_THREAD`'s `ru_utime`), never of the wall clock nor of the kernel's
//!   time for the thread: a PC that is loaded, paging or waiting on its disk takes the thread off its core or into the
//!   kernel (page faults, zram's decompression), and that time is not the mod's. The kernel's time is shown in the cost
//!   line and `lastSlow` (`kernelMs`), never counted. On Windows, which tells user time apart only in 15.6 ms ticks, it
//!   is the thread's whole CPU time (its cycle count, `host/hos_thread.c`): time off its core is still not counted, the
//!   kernel's work on the thread is, and `kernelMs` is about 0. The API's synchronous work in a call the script made is the budget's: it runs on the mod's thread, in
//!   the frame, so a costly service is no way round the budget. What a service does off that thread (`romfs.load`'s
//!   read, a worker's handling) is no budget's: it does not hold the frame. The API's own CPU is counted apart, by
//!   function, in the cost line and `inspect()`'s `lastSlow` (`apiCpuMs`, each call's `cpuMs`). The wall clock is only a guard against a real
//!   hang: [`WALL_FACTOR`] times the budget, at least [`WALL_MIN_NS`] (5 s). Major page faults are logged as
//!   information, at most every 10 s a mod, and never fault a mod.
//! - **callback** 5 ms. The interpreter polls the interrupt every 10,000 steps; the watchdog (crate::watchdog) has it
//!   poll at its next step once a call's budget has passed on the wall clock. Time in one builtin is not interrupted:
//!   a callback that ran past its budget there is a fault when it returns.
//! - **mod a frame** 2 ms of one mod's script in a game frame is warned about (at most every 10 s), 8 ms faults.
//! - **all a frame** 4 ms of every mod's script together in a frame is warned about.
//! - **faults** 3 in a minute stop the mod for the session. One call that ran more than [`OVERRUN_STOP_NS`] of CPU past
//!   its budget stops it at once.
//! - **entry** the entry module, its imports included, may run for 1 s.
//! - **log** 100 lines a second a mod; more are dropped and counted, never thrown.
//! - **stack** 1 MB of the main thread's stack, re-anchored at every entry.
//! - **gc** the collector runs at the frame's end when the heap grew by half since the last run (at least 256 KB).

/// Bytes of one mod's heap, its workers' included.
pub const HEAP_LIMIT: usize = 64 << 20;
/// CPU time of one callback.
pub const CALLBACK_NS: i64 = 5_000_000;
/// CPU time of one callback of a built-in system mod (kept above the player-mod sandbox cap so slow laptop CPUs do not stop the menu or inspector).
pub const SYSTEM_CALLBACK_NS: i64 = 20_000_000;
/// CPU time of one mod's script in a frame that is warned about.
pub const MOD_FRAME_WARN_NS: i64 = 2_000_000;
/// CPU time of one mod's script in a frame that is a fault.
pub const MOD_FRAME_FAULT_NS: i64 = 8_000_000;
/// CPU time of one built-in system mod's script in a frame that is a fault.
pub const SYSTEM_FRAME_FAULT_NS: i64 = 32_000_000;
/// CPU time of every mod's script together in a frame that is warned about.
pub const ALL_FRAME_WARN_NS: i64 = 4_000_000;
/// The shortest time between two warnings of one kind.
pub const WARN_EVERY_NS: i64 = 10_000_000_000;
/// Faults in [`FAULT_WINDOW_NS`] that stop a mod.
pub const FAULTS: usize = 3;
/// The wall clock's hard cap, as a multiple of the CPU budget.
pub const WALL_FACTOR: i64 = 10;
/// The wall clock's hard cap, at least: seconds, a guard against a hang, far past any stall of the PC's.
pub const WALL_MIN_NS: i64 = 5_000_000_000;
/// The heap's growth since the last collection that runs the collector at the frame's end, at least.
pub const GC_STEP: usize = 256 << 10;
/// The API's calls a frame's cost tells apart by name; the rest are counted as one.
pub const COST_NAMES: usize = 12;
/// The window [`FAULTS`] faults are counted in (real time).
pub const FAULT_WINDOW_NS: i64 = 60_000_000_000;
/// CPU time past one call's budget that stops its mod at once.
pub const OVERRUN_STOP_NS: i64 = 500_000_000;
/// CPU time of the entry module, its imports included.
pub const ENTRY_NS: i64 = 1_000_000_000;
/// Polls of the interrupt (each about 10^4 steps) a mod's code may run with no deadline set before it is interrupted:
/// a backstop for a path that runs it without one.
pub const STRAY_POLLS: u32 = 100;
/// Log lines a second a mod.
pub const LOG_LINES: u32 = 100;
/// Bytes of the interpreter's stack check.
pub const STACK: usize = 1 << 20;
/// A mod's subscriptions (their slots), all events and callbacks together.
pub const SUBSCRIPTIONS: usize = 1024;
/// Bytes of one module's source.
pub const MODULE_MAX: usize = 8 << 20;
/// Bytes of one module's source map.
pub const SRCMAP_MAX: usize = 8 << 20;
/// Unhandled rejections a call keeps to describe; more are counted.
pub const REJECTIONS_KEPT: usize = 32;
/// Arguments of one API call.
pub const ARGS: usize = 64;
/// Frames of a mod's script time kept for `longshot/mods` `inspect()`: about 2 s at 60 fps.
pub const HISTORY: usize = 120;
/// Results numbered by their service a mod keeps a frame (`actors.list`'s answers).
pub const KEYED: usize = 8;
/// The API's promises a mod has waiting at once.
pub const PROMISES: usize = 256;
/// The API's calls by name a slow frame's numbers keep, the costliest first.
pub const SLOW_CALLS: usize = 8;
/// Fields of one record argument.
pub const RECORD_FIELDS: usize = 16;
/// Records inside records of one argument.
pub const RECORD_DEPTH: usize = 4;
/// Settlements of the API's promises handed to the mods in one frame, all mods together.
pub const SETTLE_A_FRAME: usize = 64;
/// Wall time the settlements of one frame may take, all mods together.
pub const SETTLE_NS: i64 = 2_000_000;
/// The CPU budget of what reads an exception or a draft back (the mod's getters may run).
pub const DESCRIBE_NS: i64 = 1_000_000;
/// How often the watchdog asks a call past its deadline again, until it ends (it sleeps until a deadline otherwise).
pub const WATCH_TICK_MS: u64 = 2;
/// Bytes of a filter draft's string a filter may leave.
pub const DRAFT_STRING_MAX: usize = 16384;
/// A draft's strings kept a filter round.
pub const DRAFT_STRINGS: usize = 64;

/// Workers a mod runs at once.
pub const WORKERS: usize = 2;
/// Bytes of one worker message, as JSON.
pub const WORKER_MESSAGE_BYTES: usize = 1 << 20;
/// Worker messages waiting each way.
pub const WORKER_QUEUE: usize = 64;
/// Bytes of JSON waiting each way, a worker.
pub const WORKER_QUEUE_BYTES: usize = 8 << 20;
/// CPU time of one message's handling in a worker (and of its entry module).
pub const WORKER_CALL_NS: i64 = 10_000_000_000;
/// The pool's threads, whatever the mods ask.
pub const WORKER_THREADS: usize = 2;
/// Bytes of a pool thread's stack ([`STACK`] of it the interpreter's, with room under it).
pub const WORKER_STACK: usize = 4 << 20;

/// The wall clock's hard cap of a call with `budget_ns` of CPU: [`WALL_FACTOR`] times it, at least [`WALL_MIN_NS`].
#[must_use]
pub fn wall_cap(budget_ns: i64) -> i64 {
    let wall = if budget_ns > i64::MAX / WALL_FACTOR { i64::MAX / 2 } else { budget_ns * WALL_FACTOR };
    wall.max(WALL_MIN_NS)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_wall_cap_is_a_hang_guard_of_seconds() {
        assert_eq!(WALL_MIN_NS, 5_000_000_000);
        assert_eq!(wall_cap(CALLBACK_NS), WALL_MIN_NS);
        assert_eq!(wall_cap(MOD_FRAME_FAULT_NS), WALL_MIN_NS);
        assert_eq!(wall_cap(ENTRY_NS), 10_000_000_000);
        assert_eq!(wall_cap(i64::MAX), i64::MAX / 2);
    }
}
