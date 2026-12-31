//! The Rust the game links, as one staticlib (`liblongshot_rs.a`): it re-exports the game's crates so their
//! `extern "C"` functions are in the library. Each crate it names is linked in whole. Only the allocator is defined here
//! ([`Waiting`]): there is one for the program, and it needs the host's C, which only the game links.
//!
//! The rules for what it links:
//! - one staticlib for the whole program (this one): two would each carry their own `std`;
//! - built with the workspace's `game` profile (`panic = "abort"`): a panic stops the game, it never unwinds into C;
//! - no `extern "C"` function lets a panic out (with abort, none can).

/// The game's code (game/crates/game-core): its engine callbacks and the inline sites' functions.
pub use game_core;
/// The game side: `game/game.h`'s functions (game/crates/longshot-game), over every game crate.
pub use longshot_game;
/// RenHDrum (third_party/renhdrum): its `renhdrum_*` C ABI, which host/rumble_renhdrum.c calls.
pub use renhdrum;

use std::alloc::{GlobalAlloc, Layout, System};
use std::ffi::{CStr, c_char, c_int};

/// The system's allocator, which waits at the memory limit. A refused allocation of Rust's ends the program at once, with
/// nothing in the log, where every other one of the game's waits up to 5 s for the renderer to give memory back
/// (host/mkw_glue.c `hos_memory_wait`): a console near its limit refuses for some tenths of a second at a time.
struct Waiting;

#[global_allocator]
static ALLOCATOR: Waiting = Waiting;

#[allow(unsafe_code)]
unsafe extern "C" {
    /// host/mkw_glue.c: waits 50 ms after a refusal, `tries` before it; after 5 s of them it says so and ends the game.
    fn hos_memory_wait(tries: c_int, size: usize, what: *const c_char);
}

/// `allocate` tried until it is given; what the log and the last word call it is the same for all of Rust's.
fn waited_for(size: usize, allocate: impl Fn() -> *mut u8) -> *mut u8 {
    const WHAT: &CStr = c"the game side's own memory";
    let mut tries = 0;
    loop {
        let p = allocate();
        if !p.is_null() {
            return p;
        }
        // SAFETY: `WHAT` is a C string that lives as long as the program, and the host only reads it.
        #[allow(unsafe_code)]
        unsafe {
            hos_memory_wait(tries, size, WHAT.as_ptr());
        }
        tries += 1;
    }
}

// SAFETY: every call goes to `System` with the caller's own arguments, so its promises are System's; a refusal is only tried again.
#[allow(unsafe_code)]
unsafe impl GlobalAlloc for Waiting {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        // SAFETY: the caller's own promise about `layout`.
        waited_for(layout.size(), || unsafe { System.alloc(layout) })
    }
    unsafe fn alloc_zeroed(&self, layout: Layout) -> *mut u8 {
        // SAFETY: the caller's own promise about `layout`.
        waited_for(layout.size(), || unsafe { System.alloc_zeroed(layout) })
    }
    unsafe fn realloc(&self, old: *mut u8, layout: Layout, size: usize) -> *mut u8 {
        // SAFETY: the caller's own promise about `old`, `layout` and `size`; a refused realloc leaves `old` as it was.
        waited_for(size, || unsafe { System.realloc(old, layout, size) })
    }
    unsafe fn dealloc(&self, old: *mut u8, layout: Layout) {
        // SAFETY: `old` came from System with this `layout`, as the three above are its.
        unsafe { System.dealloc(old, layout) }
    }
}
