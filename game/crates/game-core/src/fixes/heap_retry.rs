//! The heap retry: allocations of the game's "OptimizeChangeBank" thread tried again when their heap has no room,
//! instead of the game going on with a null pointer and crashing a few frames later.
//!
//! The OptimizeChangeBank thread rebuilds a model's material block (f_804566e0, "gsys::ModelResource(MatBlock)") and
//! takes memory for it from heaps its caller names (its second argument's +8 for the CPU's parts, +16 for the GPU's):
//! small heaps of their own per model resource ("Model/....bfres", tens of KB), children of a large one. When such a
//! heap is full none of these allocations is checked:
//!
//! - two CPU buffers from the heap's tryAlloc (vtable +0x30), at 0x8045690c (stored at the MatBlock's +200, its bump
//!   allocator's memory) and 0x80456da0 (stored at +168), each sized for the model. A null one makes its bump allocator
//!   hand out guest address 0: the next store, in f_8044cb30, writes guest 0x8 (issue 1697: "CRASH: exception
//!   0xc0000005 (write ..., guest 0x8)", thread OptimizeChangeBanc, every time a few frames after loading that
//!   player's save, since 2.0.12);
//! - the GPU memory, f_80522050 called at 0x80456f18 and 0x80457094, leaves the material block with no memory pool
//!   (0x80457248), and the block is written to guest address 0 two calls later (TomShafford/Hookshot's crash at
//!   backflip + attack);
//! - a 0x238-byte object from the same heap's tryAlloc, at 0x8044f66c in f_8044f420, one for each entry it adds to its
//!   list (the array at its first argument's +40, their number at +32). f_804566e0 reaches it from its call of
//!   f_8044cb30 (0x80456d44) through f_8044db80, each handing the heaps down as its last argument. The object's 0x228
//!   bytes after a 16-byte head are cleared at once, so a null one is written from guest 0x10 (issue 2437: "CRASH:
//!   exception 0xc0000005 (write ..., guest 0x20)", thread OptimizeChangeBanc, lr 0x8044f684 with x0 0x10 and x2
//!   0x228, crossing Gerudo Valley's bridge as adult Link, in a log with none of the retries below);
//! - what that build takes next from the same heap: two buffers for each of those objects (f_8044ed60, 0x8044efc4 and
//!   0x8044f070, handed on to f_8044eb10 and f_8044f300), then in f_80443000 a buffer (0x804431fc, written from its
//!   +384 on) and a 0x310-byte object (0x80443e2c, written at once). The crash reports of v3.0.0 have each: write
//!   guest 0 with lr 0x814f2438 under 0x8044f3c0 and 0x8044f088 (the second buffer), write guest 0x190 with lr
//!   0x80443240, write guest 0 with lr 0x80443e30.
//!
//! Each is tried again in the heap's parents up to the root ([`walk_parents`]: the first with room; the GPU memory then
//! in the game's default heap). Only these call sites are changed (the hook sites heap.*: game/sites/sites.toml):
//! f_80522050's other callers (some 30) are as shipped, and so is the other way f_8044f420 gets that object
//! (f_8005eca0 at 0x8044f798, taken when the pointer it tests first is null).
//!
//! The rest of a build. A heap with no room for one of these has none for the next, and a build takes memory in places
//! that are not in the list (f_8044e020's 0x268-byte object at 0x8044e1ec; the 0x90-byte object f_80522050 takes from
//! its request's heap before the GPU memory itself, written through before the call can fail: write guest 0x10, lr
//! 0x80056c28 under 0x805220d0, from 0x80456f1c). Crash reports of v3.0.0 end with the +200 buffer made in the parent
//! and, on the next line, the crash at another of the build's allocations. All of them read the heap at the +8 of the
//! heaps' holder: four words of f_804558a0's on its stack (a vtable, the CPU heap, the GPU heap, one more), made for
//! its one call of f_804566e0 and handed down as each function's last argument. So when one of the CPU allocations
//! above had to come from a parent, that parent is written to the holder's +8 and the rest of the build takes its
//! memory there, without asking the full heap again (only a parent with room for a heap of the model's size;
//! `HOS_GPU_ALLOC_REST=0`: that allocation alone), and to its +16 as well where the GPU heap is that same heap.
//! f_804566e0 reads the holder's heap twice for its count of the memory the build took (the heap's free size at
//! 0x80456928, just after the +200 buffer, and at 0x80457188, the difference added to the MatBlock's +680): both reads
//! get the build's own heap (the sites heap.restOwn and heap.restEnd: [`rest_own`], [`rest_end`]), and the second puts
//! it back in the holder (the function returns in one place, right after). The build is not the OptimizeChangeBank
//! thread's alone: sead::MainThread, SceneLowPriority, BaseProcCreateAndDeleteThread and BootupBackgroundWorkThread
//! make these objects too (a run with each one refused).
//!
//! Freeing: the MatBlock's destructor (f_8093f940) frees +168 and +200 through f_8021dea0, the game's free by address,
//! which walks the heap tree for the heap whose range holds the block (read from the lifted code, not traced in a run),
//! so a block from a parent goes back to that parent. The model's own heap does not count it (MatBlock +680's
//! accounting neither). The 0x238-byte objects go back through f_8021dea0 as well: f_8044f420 frees the ones it
//! replaces (0x80450264) and their list's destructor, f_8021d4b0, the rest (0x8021d500); the object's destructor
//! (f_8021d560) frees its two buffers (its +136 and +184) through f_8021dea0 too, and f_8021d2e0 f_80443000's buffer
//! and 0x310-byte object (0x8021d3b8, 0x8021d41c). The other blocks of a build handed to a parent were not followed to
//! their frees. With bit 1 of its flags f_8044f420 hands the objects it replaces to a release list instead
//! (f_835b3190, 0x80450240), whose own release was not read. Every block moved to a parent is counted per call site,
//! and the cumulative totals are logged every 16 moves after the first 60 log lines; these counts do not track frees.
//! A build handed to a parent is logged with that parent's free size, every 16th after those lines; other users of
//! that heap affect that free size too.
//!
//! The GPU part is ported from TomShafford/Hookshot 55d68e8cd6 and 65c1998222 (GPL-3.0, a Hookshot fork), by
//! TomShafford; its waits before the parents are left out (its own log showed they did not help).
//!
//! `HOS_GPU_ALLOC_RETRY=0`: none is tried again (as shipped). `HOS_GPU_ALLOC_REST=0`: the rest of a build stays with
//! its full heap after one of its allocations came from a parent. `HOS_GPU_ALLOC_TEST_FAIL=<n>`, `<gpu>,<cpu>` or
//! `<gpu>,<cpu>,<objects>` (a test): the first n allocations of each kind at these sites (or that many of the GPU
//! memory, of the two CPU buffers and of the other CPU allocations, the objects' and f_80443000's; two numbers: none of
//! those) are refused by the heap they name, as a full heap would, so the retry runs (with `HOS_GPU_ALLOC_RETRY=0`: the
//! game's crash, as shipped). `HOS_GPU_ALLOC_TEST_FILL=<n>[,<place>]` (a test): the first n model heaps that reach a
//! place (the call's address, hex; left out: the 0x238-byte object's, 0x8044f66c) are filled first, every free block
//! of theirs taken and kept, so the heap itself refuses that allocation and whatever the build asks of it afterwards:
//! the state issue 2437's heap was in.
//!
//! The sites are outcome sites on the loading thread: nothing is allocated or locked on their way through when the
//! game's own allocation succeeds; a failure (rare) builds its log lines.

use std::cell::Cell;
use std::sync::atomic::{AtomicI64, AtomicU64, Ordering};
use std::sync::{Mutex, OnceLock};

use game_sites::{SiteCx, SiteFn};
use guest::{GameFn, GuestCtx};

use crate::call::fixes as call;
use crate::fixes::high_fps::{hex, switch_on_or};
use crate::layout::fixes::heap as layout;
use crate::mem;

/// Which allocation a refusal or a move is of: which of `HOS_GPU_ALLOC_TEST_FAIL`'s numbers refuses it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    /// The GPU memory (f_80522050 at heap.gpuAlloc*).
    Gpu = 0,
    /// One of the two CPU buffers (the heap's tryAlloc at heap.cpuAlloc*).
    Cpu = 1,
    /// One of the other CPU allocations (heap.objectAlloc, heap.objectBuffer*, heap.blockBuffer, heap.blockObject).
    Other = 2,
}

/// A CPU allocation tried again: the call's return address, what the log calls it, its name in the counts, and which
/// of `HOS_GPU_ALLOC_TEST_FAIL`'s numbers refuses it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct CpuSite {
    /// The return address of the tryAlloc call.
    pub lr: u64,
    /// What the log calls it.
    pub what: &'static str,
    /// Its name in the counts.
    pub name: &'static str,
    /// Which test count refuses it.
    pub kind: Kind,
}

/// The CPU allocations tried again, each a hook site of game/sites/sites.toml, in this order: heap.cpuAlloc,
/// heap.cpuAllocOther, heap.objectAlloc, heap.objectBuffer, heap.objectBufferOther, heap.blockBuffer, heap.blockObject.
pub const CPU_SITES: [CpuSite; 7] = [
    // (f_804566e0: its MatBlock's +200, and +168)
    CpuSite { lr: 0x8045_6910, what: "model buffer", name: "model buffer (0x8045690c)", kind: Kind::Cpu },
    CpuSite { lr: layout::CPU_SECOND_LR, what: "model buffer", name: "model buffer (0x80456da0)", kind: Kind::Cpu },
    // (f_8044f420: the 0x238-byte object)
    CpuSite { lr: 0x8044_f670, what: "model object", name: "model object (0x8044f66c)", kind: Kind::Other },
    // (f_8044ed60: its two buffers)
    CpuSite { lr: 0x8044_efc8, what: "object buffer", name: "object buffer (0x8044efc4)", kind: Kind::Other },
    CpuSite { lr: 0x8044_f074, what: "object buffer", name: "object buffer (0x8044f070)", kind: Kind::Other },
    // (f_80443000: its buffer, and its 0x310-byte object)
    CpuSite { lr: 0x8044_3200, what: "model block", name: "model block (0x804431fc)", kind: Kind::Other },
    CpuSite { lr: 0x8044_3e30, what: "model block", name: "model block (0x80443e2c)", kind: Kind::Other },
];

/// The CPU site whose tryAlloc returns to `lr`, by its index in [`CPU_SITES`].
#[must_use]
pub fn cpu_site(lr: u64) -> Option<usize> {
    CPU_SITES.iter().position(|s| s.lr == lr)
}

/// `HOS_GPU_ALLOC_RETRY`: on unless set off.
fn retry_on() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| switch_on_or("HOS_GPU_ALLOC_RETRY", true))
}

/// `HOS_GPU_ALLOC_REST`: on unless set off.
fn rest_on() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| switch_on_or("HOS_GPU_ALLOC_REST", true))
}

/// Whether a test switch (`HOS_GPU_ALLOC_TEST_FAIL`, `HOS_GPU_ALLOC_TEST_FILL`) asks anything of the CPU sites: they
/// ask [`heap_refuse`] only then.
fn test_enabled() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| {
        let fail = test_fail_counts(host_sys::paths::switch("HOS_GPU_ALLOC_TEST_FAIL").as_deref());
        let fill = host_sys::paths::switch("HOS_GPU_ALLOC_TEST_FILL").map_or(0, |v| atol(&v));
        fill > 0 || fail.iter().any(|&n| n > 0)
    })
}

/// The C's `atol`: leading spaces, a sign and the digits after it; 0 when there are none.
fn atol(s: &str) -> i64 {
    let t = s.trim_start_matches([' ', '\t', '\n', '\r', '\x0b', '\x0c']);
    let (neg, digits) = match t.as_bytes().first() {
        Some(b'-') => (true, &t[1..]),
        Some(b'+') => (false, &t[1..]),
        _ => (false, t),
    };
    let mut v: i64 = 0;
    for b in digits.bytes().take_while(u8::is_ascii_digit) {
        v = v.saturating_mul(10).saturating_add(i64::from(b - b'0'));
    }
    if neg { -v } else { v }
}

/// `HOS_GPU_ALLOC_TEST_FAIL`'s counts by [`Kind`]: `<n>` every kind, `<gpu>,<cpu>` those two (none of the others),
/// `<gpu>,<cpu>,<others>` each its own; unset, none.
#[must_use]
pub fn test_fail_counts(value: Option<&str>) -> [i64; 3] {
    let Some(e) = value else { return [0; 3] };
    let n = atol(e);
    let Some(first) = e.find(',') else { return [n; 3] };
    let rest = &e[first + 1..];
    let others = rest.find(',').map_or(0, |at| atol(&rest[at + 1..]));
    [n, atol(rest), others]
}

/// `HOS_GPU_ALLOC_TEST_FILL`'s count and place (the call's return address): `<n>[,<place>]`, the place in hex, left
/// out the 0x238-byte object's (0x8044f66c).
#[must_use]
pub fn test_fill_spec(value: Option<&str>) -> (i64, u64) {
    let Some(e) = value else { return (0, 0) };
    let place = e.find(',').map_or(layout::FILL_DEFAULT_PLACE, |at| {
        let t = e[at + 1..].trim_start();
        let t = t.strip_prefix("0x").or_else(|| t.strip_prefix("0X")).unwrap_or(t);
        let end = t.find(|ch: char| !ch.is_ascii_hexdigit()).unwrap_or(t.len());
        u64::from_str_radix(&t[..end], 16).unwrap_or(0)
    });
    (atol(e).max(0), place.wrapping_add(4))
}

/// Whether this kind's allocation is refused by `HOS_GPU_ALLOC_TEST_FAIL` (its first n of each kind).
fn test_fail(kind: Kind) -> bool {
    static LEFT: OnceLock<[AtomicI64; 3]> = OnceLock::new();
    let left = LEFT.get_or_init(|| {
        test_fail_counts(host_sys::paths::switch("HOS_GPU_ALLOC_TEST_FAIL").as_deref()).map(AtomicI64::new)
    });
    left[kind as usize].fetch_sub(1, Ordering::Relaxed) > 0
}

/// Whether the retry reads at `a` (the game's memory, below the guest space's end).
#[must_use]
pub fn readable(a: u64) -> bool {
    (layout::READABLE_FROM..layout::READABLE_TO).contains(&a)
}

/// A guest word at `a`: 0 when it cannot be read.
fn load(a: u64) -> u64 {
    if readable(a) { mem::read::<u64>(a, 0).unwrap_or(0) } else { 0 }
}

/// A word of the heaps' holder at `off`: 0 when it cannot be read. The holder is on the building thread's stack, which
/// for sead::MainThread is below the image (guest 0x10ff130 in a run), so [`readable`] is not asked of it: the game
/// has just read the heap through it.
fn holder_word(holder: u64, off: u64) -> u64 {
    if holder == 0 { 0 } else { mem::read::<u64>(holder, off).unwrap_or(0) }
}

/// Writes a word of the heaps' holder.
fn set_holder_word(holder: u64, off: u64, v: u64) {
    let _ = mem::write::<u64>(holder, off, v);
}

/// A guest C string of printable characters, at most `max` of them, as it names a heap: `None` when it does not read
/// as one (a character outside 32 to 126, or fewer than 2).
fn guest_string(at: u64, max: usize) -> Option<String> {
    if !readable(at) {
        return None;
    }
    let mut out = String::new();
    for i in 0..max as u64 {
        let ch = mem::read::<u8>(at, i)?;
        if ch == 0 {
            break;
        }
        if !(32..127).contains(&ch) {
            return None;
        }
        out.push(char::from(ch));
    }
    (out.len() >= 2).then_some(out)
}

/// The heap tree as [`walk_parents`] walks it: each heap's parent and the free it says it has.
pub trait HeapTree {
    /// The heap's parent (0 or itself at the root).
    fn parent(&mut self, heap: u64) -> u64;
    /// The heap's own free size, `None` when unknown.
    fn free_size(&mut self, heap: u64) -> Option<u64>;
}

/// What an attempt in a parent did.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Attempt {
    /// It was not tried there (no allocation method).
    Skipped,
    /// It was tried and refused.
    Failed,
    /// It was made: the value to hand back.
    Made(u64),
}

/// The heap retry's rule: the parents of `heap` up to the root, at most [`layout::MAX_UP`] of them, each one tried
/// (`attempt`) unless it says it has less free than `need` and some room ([`layout::HEADROOM`]); the walk stops at
/// an unreadable heap, or a parent that is unreadable or the heap itself. The first made is the answer.
pub fn walk_parents<T: HeapTree>(
    tree: &mut T,
    heap: u64,
    need: u64,
    attempt: impl FnMut(&mut T, u64) -> Attempt,
) -> Option<u64> {
    walk_parents_in(tree, heap, need, None, attempt).map(|(v, _)| v)
}

/// [`walk_parents`], with the heap it was made in; `reserve` (a build handed over: its own heap's size) makes a parent
/// tried only when it says it has the block, the room and `reserve` more free (a parent whose free is unknown is then
/// passed).
pub fn walk_parents_in<T: HeapTree>(
    tree: &mut T,
    heap: u64,
    need: u64,
    reserve: Option<u64>,
    mut attempt: impl FnMut(&mut T, u64) -> Attempt,
) -> Option<(u64, u64)> {
    let mut h = heap;
    for _ in 0..layout::MAX_UP {
        if !readable(h) {
            break;
        }
        let parent = tree.parent(h);
        if !readable(parent) || parent == h {
            break;
        }
        h = parent;
        let room = need.saturating_add(layout::HEADROOM);
        let free = tree.free_size(h);
        let short = match reserve {
            None => free.is_some_and(|f| f < room),
            Some(whole) => free.is_none_or(|f| f < room.saturating_add(whole)),
        };
        if short {
            continue;
        }
        if let Attempt::Made(v) = attempt(tree, h) {
            return Some((v, h));
        }
    }
    None
}

/// The heap tree in guest memory, its methods called on the site's thread.
struct GuestHeaps<'a, 'g> {
    g: &'a mut GuestCtx<'g>,
}

impl GuestHeaps<'_, '_> {
    /// The heap's method at a vtable slot, 0 for none.
    fn method(heap: u64, slot: crate::mem::Field<u64>) -> u64 {
        if !readable(heap) {
            return 0;
        }
        let vt = load(heap);
        if readable(vt) { slot.read(vt).unwrap_or(0) } else { 0 }
    }

    /// `heap 0x... "name" (N KB, M KB free)`, for the log.
    fn describe(&mut self, heap: u64) -> String {
        if !readable(heap) {
            return format!("heap {}", hex(heap));
        }
        let name = guest_string(load(heap + layout::NAME.offset()), 47)
            .or_else(|| guest_string(load(heap + layout::START.offset()), 47))
            .unwrap_or_else(|| "?".to_owned());
        let free = self.free_size(heap).map_or_else(|| "?".to_owned(), |f| (f >> 10).to_string());
        let size = load(heap + layout::SIZE.offset()) >> 10;
        format!("heap {} \"{name}\" ({size} KB, {free} KB free)", hex(heap))
    }
}

impl HeapTree for GuestHeaps<'_, '_> {
    fn parent(&mut self, heap: u64) -> u64 {
        load(heap + layout::PARENT.offset())
    }

    fn free_size(&mut self, heap: u64) -> Option<u64> {
        let f = Self::method(heap, layout::VT_FREE_SIZE);
        if f == 0 || !GameFn(f).exists() {
            return None;
        }
        let lr = self.g.lr();
        // (the C's guest call: 0 when it could not be called)
        Some(call::heap_free_size(&mut *self.g, f, heap, lr).unwrap_or(0))
    }
}

/// The first 60 failures are logged.
fn tell() -> bool {
    static TOLD: AtomicI64 = AtomicI64::new(0);
    TOLD.fetch_add(1, Ordering::Relaxed) < 60
}

/// Blocks moved to a parent heap, per call site, and their bytes: the totals logged every 16th move after the log
/// budget, and with each move while it lasts (`site`: an index of [`CPU_SITES`], `None` the GPU memory). What a build
/// handed to a parent takes there afterwards is not in them.
fn count_moved(site: Option<usize>, bytes: u64, say: bool) {
    const SLOTS: usize = 1 + CPU_SITES.len();
    static MOVED: [AtomicU64; SLOTS] = [const { AtomicU64::new(0) }; SLOTS];
    static BYTES: [AtomicU64; SLOTS] = [const { AtomicU64::new(0) }; SLOTS];
    let (i, name) = site.map_or((0, "GPU memory"), |k| (1 + k, CPU_SITES[k].name));
    let n = MOVED[i].fetch_add(1, Ordering::Relaxed) + 1;
    let b = BYTES[i].fetch_add(bytes, Ordering::Relaxed).wrapping_add(bytes);
    if say || n.is_multiple_of(16) {
        host_sys::log::info(&format!(
            "game: heap-full retries so far: {name} {n} blocks, {} KB in parent heaps",
            b >> 10
        ));
    }
}

/// Runs the game's function on the site's context as the lifted call would (its registers as it leaves them).
/// Runs the game's function at `f` on the site's registers: whether it ran (a function this build lacks runs
/// nothing, and x0 stays as the caller left it; the C's lookup would have stopped the thread).
fn run(g: &mut GuestCtx<'_>, f: u64) -> bool {
    g.run(GameFn(f)).is_ok()
}

/// The GPU memory in heap `inn` (0: the game's default) for the request at `a1`: the request's heap swapped for the
/// call and put back, the registers as the site gave them. Whether the game made it (x0's bit 0).
fn gpu_alloc_in(g: &mut GuestCtx<'_>, game: u64, regs: [u64; 3], lr: u64, heap: u64, inn: u64) -> bool {
    let a1 = regs[1];
    let _ = layout::REQUEST_HEAP.write(a1, inn);
    g.set_x(layout::GPU_BLOCK_REG, regs[0]);
    g.set_x(layout::GPU_REQUEST_REG, regs[1]);
    g.set_x(layout::GPU_SIZE_REG, regs[2]);
    g.set_x(layout::LR_REG, lr);
    run(g, game);
    let _ = layout::REQUEST_HEAP.write(a1, heap);
    g.x(layout::RESULT_REG) & 1 != 0
}

/// The GPU memory (`hos_game_gpu_alloc`): f_80522050(x0 the memory block, x1 the request: +0 the count, +8 the heap,
/// +0x20 what it is for; x2 the size of one), `game` the game's function. Called in place of f_804566e0's two calls of
/// it; tried again in the heap's parents when it fails.
pub fn gpu_alloc(g: &mut GuestCtx<'_>, game: u64) {
    let regs = [g.x(layout::GPU_BLOCK_REG), g.x(layout::GPU_REQUEST_REG), g.x(layout::GPU_SIZE_REG)];
    let (a1, a2, lr) = (regs[1], regs[2], g.lr());
    // (longshot measure) the GPU memory (meshes/terrain/lighting) the game asks for: totals per load.
    if readable(a1) {
        let count = load(a1 + layout::REQUEST_COUNT.offset());
        let need = count.wrapping_mul(a2);
        let what = load(a1 + layout::REQUEST_WHAT.offset());
        let name = guest_string(what, 63).unwrap_or_else(|| "?".to_owned());
        static TOTAL: AtomicU64 = AtomicU64::new(0);
        static N: AtomicU64 = AtomicU64::new(0);
        let n = N.fetch_add(1, Ordering::Relaxed) + 1;
        let t = TOTAL.fetch_add(need, Ordering::Relaxed).wrapping_add(need);
        if need >= (4 << 20) || n.is_multiple_of(512) {
            host_sys::log::info(&format!(
                "game: GPU mem {n} allocs = {} MB; {name}: {} bytes (lr {})",
                t >> 20,
                need,
                hex(lr)
            ));
        }
    }
    let on = retry_on() && readable(a1);
    let refused = readable(a1) && load(a1 + layout::REQUEST_HEAP.offset()) != 0 && test_fail(Kind::Gpu);
    if refused && !on {
        // (the failure alone, as a full heap gives it)
        host_sys::log::info(&format!(
            "game: GPU memory refused by HOS_GPU_ALLOC_TEST_FAIL, not tried again (HOS_GPU_ALLOC_RETRY=0) (lr {})",
            hex(lr)
        ));
        g.set_x(layout::RESULT_REG, 0);
        return;
    }
    if !refused {
        run(g, game);
        if !on || g.x(layout::RESULT_REG) & 1 != 0 {
            return;
        }
    }
    let count = load(a1 + layout::REQUEST_COUNT.offset());
    let heap = load(a1 + layout::REQUEST_HEAP.offset());
    let what = load(a1 + layout::REQUEST_WHAT.offset());
    let need = count.wrapping_mul(a2);
    let name = guest_string(what, 63).unwrap_or_else(|| "?".to_owned());
    let where_ = GuestHeaps { g: &mut *g }.describe(heap);
    let say = tell();
    if say {
        let how = if refused { "refused by HOS_GPU_ALLOC_TEST_FAIL" } else { "failed" };
        host_sys::log::info(&format!(
            "game: GPU memory for {name}, {} bytes from {where_}, {how} (lr {})",
            hex(need),
            hex(lr)
        ));
    }
    // (the heaps it was made in: their parents up to the root, the free left in them after their children)
    let mut tree = GuestHeaps { g: &mut *g };
    let made = walk_parents(&mut tree, heap, need, |t, h| {
        let ok = gpu_alloc_in(&mut *t.g, game, regs, lr, heap, h);
        if say {
            let where_ = t.describe(h);
            let what = if ok { "made" } else { "not made either" };
            host_sys::log::info(&format!("game: GPU memory: {what} in its parent {where_}"));
        }
        if ok { Attempt::Made(1) } else { Attempt::Failed }
    });
    let mut ok = made.is_some();
    if !ok && heap != 0 {
        // (the game's own default when no heap is named: the thread's heap, or the root)
        ok = gpu_alloc_in(g, game, regs, lr, heap, 0);
        if say {
            let what = if ok { "made" } else { "not made either" };
            host_sys::log::info(&format!("game: GPU memory: {what} in the game's default heap"));
        }
    }
    if ok {
        count_moved(None, need, say);
    }
    if !ok && say {
        host_sys::log::info(
            "game: GPU memory: no heap had room: the game goes on without it (and crashes writing to it)",
        );
    }
}

/// This thread's build, while handed to a parent: its holder, its own heap, the parent it takes its memory from, and
/// whether the GPU heap went too.
#[derive(Debug, Clone, Copy, Default)]
struct Rest {
    holder: u64,
    own: u64,
    inn: u64,
    gpu: bool,
}

thread_local! {
    static REST: Cell<Rest> = const { Cell::new(Rest { holder: 0, own: 0, inn: 0, gpu: false }) };
}

/// Builds handed to a parent so far.
static REST_N: AtomicU64 = AtomicU64::new(0);

/// `HOS_GPU_ALLOC_TEST_FILL`: at its place, a model's own heap (4 MB at most, not a parent a build was handed), once:
/// all it has is taken.
fn test_fill(g: &mut GuestCtx<'_>, heap: u64, holder: u64, lr: u64) {
    struct Fill {
        left: i64,
        at: u64,
        filled: Vec<u64>,
    }
    static FILL: OnceLock<Mutex<Fill>> = OnceLock::new();
    let fill = FILL.get_or_init(|| {
        let (left, at) = test_fill_spec(host_sys::paths::switch("HOS_GPU_ALLOC_TEST_FILL").as_deref());
        Mutex::new(Fill { left, at, filled: Vec::new() })
    });
    if holder == 0 || !readable(heap) || REST.get().holder == holder {
        return;
    }
    {
        let f = fill.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        if f.left <= 0 || lr != f.at {
            return;
        }
    }
    if holder_word(holder, layout::HOLDER_CPU_HEAP) != heap
        || load(heap + layout::SIZE.offset()) > layout::FILL_MAX_HEAP
    {
        return;
    }
    let f = GuestHeaps::method(heap, layout::VT_TRY_ALLOC);
    if f == 0 || !GameFn(f).exists() {
        return;
    }
    {
        let mut st = fill.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        if st.left <= 0 || st.filled.contains(&heap) {
            return;
        }
        st.left -= 1;
        st.filled.push(heap);
    }
    let (mut blocks, mut bytes) = (0u64, 0u64);
    let mut size: u64 = 1 << 16;
    while size >= 16 {
        for _ in 0..4096 {
            if call::heap_try_alloc(&mut *g, f, heap, size, 8, lr).unwrap_or(0) == 0 {
                break;
            }
            blocks += 1;
            bytes = bytes.wrapping_add(size);
        }
        size >>= 1;
    }
    let where_ = GuestHeaps { g }.describe(heap);
    host_sys::log::info(&format!(
        "game: HOS_GPU_ALLOC_TEST_FILL: {blocks} blocks, {} KB, taken and kept: {where_} is full",
        bytes >> 10
    ));
}

/// Whether a test switch refuses this CPU allocation (`hos_game_heap_refuse`): the site then makes no call.
/// `HOS_GPU_ALLOC_TEST_FILL` fills the heap first when this is its place.
pub fn heap_refuse(g: &mut GuestCtx<'_>, heap: u64, holder: u64, lr: u64) -> bool {
    let Some(site) = cpu_site(lr) else { return false };
    test_fill(g, heap, holder, lr);
    test_fail(CPU_SITES[site].kind)
}

/// A CPU allocation of [`CPU_SITES`] its heap's tryAlloc did not give (x0 = 0, or [`heap_refuse`] refused it), tried
/// in each parent with room (`hos_game_heap_retry`): x0 the block, or 0 still; and the rest of the build handed to that
/// parent. `holder` is the heaps' holder as the place reads it: its +8 is the heap the build's allocations name, its
/// +16 the GPU heap.
pub fn heap_retry(g: &mut GuestCtx<'_>, heap: u64, size: u64, align: u64, lr: u64, holder: u64) {
    let site = cpu_site(lr);
    let what = site.map_or("allocation", |k| CPU_SITES[k].what);
    if !retry_on() {
        host_sys::log::info(&format!(
            "game: {what}, {} bytes from heap {}, failed: not tried again (HOS_GPU_ALLOC_RETRY=0) (lr {})",
            hex(size),
            hex(heap),
            hex(lr)
        ));
        return;
    }
    let say = tell();
    let mut tree = GuestHeaps { g: &mut *g };
    if say {
        let where_ = tree.describe(heap);
        host_sys::log::info(&format!("game: {what}, {} bytes from {where_}, failed (lr {})", hex(size), hex(lr)));
    }
    let rest = REST.get();
    let handover = rest_on() && holder != 0 && readable(heap) && holder_word(holder, layout::HOLDER_CPU_HEAP) == heap;
    let own = if handover && rest.holder == holder && rest.inn == heap { rest.own } else { heap };
    // (a handed-over build: only a parent with room for a heap of the model's size as well)
    let reserve = handover.then(|| load(own + layout::SIZE.offset()));
    let made = walk_parents_in(&mut tree, heap, size, reserve, |t, h| {
        let f = GuestHeaps::method(h, layout::VT_TRY_ALLOC);
        if f == 0 || !GameFn(f).exists() {
            return Attempt::Skipped;
        }
        let got = call::heap_try_alloc(&mut *t.g, f, h, size, align, lr).unwrap_or(0);
        if say {
            let where_ = t.describe(h);
            let made = if got != 0 { "made" } else { "not made either" };
            host_sys::log::info(&format!("game: {what}: {made} in its parent {where_}"));
        }
        if got != 0 { Attempt::Made(got) } else { Attempt::Failed }
    });
    if made.is_none() && say {
        host_sys::log::info(&format!(
            "game: {what}: no heap had room: the game goes on without it (and crashes writing to it)"
        ));
    }
    let got = made.map_or(0, |(v, _)| v);
    if let (Some(_), Some(k)) = (made, site) {
        count_moved(Some(k), size, say);
    }
    if let (Some((_, inn)), true) = (made, handover) {
        // (a parent that ran out in its turn hands the build on: the build's own heap stays the one to put back)
        let mut r =
            if rest.holder != holder || rest.inn != heap { Rest { own: heap, gpu: false, ..rest } } else { rest };
        set_holder_word(holder, layout::HOLDER_CPU_HEAP, inn);
        if holder_word(holder, layout::HOLDER_GPU_HEAP) == heap {
            set_holder_word(holder, layout::HOLDER_GPU_HEAP, inn);
            r.gpu = true;
        }
        r.holder = holder;
        r.inn = inn;
        REST.set(r);
        let n = REST_N.fetch_add(1, Ordering::Relaxed) + 1;
        if say || n.is_multiple_of(16) {
            let where_ = GuestHeaps { g: &mut *g }.describe(inn);
            let gpu = if r.gpu { ", the GPU's too," } else { "" };
            host_sys::log::info(&format!(
                "game: {what}: the rest of the build takes its memory{gpu} from {where_} ({n} builds so far)"
            ));
        }
    }
    g.set_x(layout::RESULT_REG, got);
}

/// f_804566e0's first read of its heap's free size (0x80456928, heap.restOwn; x0 the heap, x8 its getFreeSize, both
/// just loaded through the holder): a build of this thread handed to a parent has its own heap read, the holder left
/// as it is (the hand-over can only be the +200 buffer's).
pub fn rest_own(g: &mut GuestCtx<'_>, holder: u64) {
    let rest = REST.get();
    if rest.holder == 0 || rest.holder != holder {
        return; // (no build of this thread was handed over, or not this one)
    }
    g.set_x(layout::RESULT_REG, rest.own);
    g.set_x(layout::CPU_FN_REG, GuestHeaps::method(rest.own, layout::VT_FREE_SIZE));
}

/// Its last read (0x80457188, heap.restEnd): the build's own heap read, and put back in the holder (the function
/// returns in one place, right after).
pub fn rest_end(g: &mut GuestCtx<'_>, holder: u64) {
    let rest = REST.get();
    if rest.holder == 0 || rest.holder != holder {
        return;
    }
    REST.set(Rest { holder: 0, ..rest });
    if rest.gpu && holder_word(holder, layout::HOLDER_GPU_HEAP) == rest.inn {
        set_holder_word(holder, layout::HOLDER_GPU_HEAP, rest.own);
    }
    if holder_word(holder, layout::HOLDER_CPU_HEAP) != rest.inn {
        return;
    }
    set_holder_word(holder, layout::HOLDER_CPU_HEAP, rest.own);
    g.set_x(layout::RESULT_REG, rest.own);
    g.set_x(layout::CPU_FN_REG, GuestHeaps::method(rest.own, layout::VT_FREE_SIZE));
}

/// The CPU allocations (replace `blr x8`, x30 set; x0 the heap, x1 the size, x2 the alignment): the heap's tryAlloc
/// (not called while a test switch refuses it: x0 = 0), and a null tried in the heap's parents, which hands the rest of
/// the build to the parent that had room through the heaps' holder, read as the place reads it, before the call.
fn heap_alloc_site(g: &mut GuestCtx<'_>, holder: u64) {
    let heap = g.x(layout::CPU_HEAP_REG);
    let size = g.x(layout::CPU_SIZE_REG);
    let align = g.x(layout::CPU_ALIGN_REG);
    let lr = g.lr();
    // (longshot measure) the CPU heap allocations (model buffers/objects/blocks): totals + large ones.
    {
        static TOTAL: AtomicU64 = AtomicU64::new(0);
        static N: AtomicU64 = AtomicU64::new(0);
        let n = N.fetch_add(1, Ordering::Relaxed) + 1;
        let t = TOTAL.fetch_add(size, Ordering::Relaxed).wrapping_add(size);
        if size >= (1 << 20) || n.is_multiple_of(1024) {
            host_sys::log::info(&format!("game: CPU alloc {n} = {} MB; {size} bytes (lr {})", t >> 20, hex(lr)));
        }
    }
    // (refused, or a tryAlloc that did not run: no allocation, not the heap pointer x0 still holds)
    let f = g.x(layout::CPU_FN_REG);
    if (test_enabled() && heap_refuse(g, heap, holder, lr)) || !run(g, f) {
        g.set_x(layout::RESULT_REG, 0);
    }
    if g.x(layout::RESULT_REG) == 0 {
        heap_retry(g, heap, size, align, lr, holder);
    }
}

/// The heaps' holder where f_804566e0 keeps it (its second argument, at sp+56).
fn holder_at_sp56(g: &GuestCtx<'_>) -> u64 {
    holder_word(g.sp(), layout::HOLDER_SP_OFFSET)
}

/// heap.gpuAlloc and heap.gpuAllocOther (replace `bl f_80522050`, x30 set): [`gpu_alloc`], given the game's function.
pub(crate) fn on_heap_gpu_alloc(cx: &mut SiteCx<'_, '_>) -> i32 {
    let game = cx.callee();
    gpu_alloc(cx.guest(), game);
    0
}

/// heap.cpuAlloc and heap.cpuAllocOther, in f_804566e0: the holder is its second argument, kept at sp+56.
pub(crate) fn on_heap_cpu_alloc(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let holder = holder_at_sp56(g);
    heap_alloc_site(g, holder);
    0
}

/// heap.objectAlloc, f_8044f420's 0x238-byte object: the holder is x21.
pub(crate) fn on_heap_object_alloc(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let holder = g.x(layout::OBJECT_HOLDER_REG);
    heap_alloc_site(g, holder);
    0
}

/// heap.objectBuffer and heap.objectBufferOther, f_8044ed60's two buffers: the holder is x22 (its heap just loaded
/// from x22+8).
pub(crate) fn on_heap_object_buffer(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let holder = g.x(layout::BUFFER_HOLDER_REG);
    heap_alloc_site(g, holder);
    0
}

/// heap.blockBuffer and heap.blockObject, f_80443000's buffer and 0x310-byte object: the holder is its fourth
/// argument, kept at sp+0 (its heap just loaded from there).
pub(crate) fn on_heap_block_alloc(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let holder = holder_word(g.sp(), 0);
    heap_alloc_site(g, holder);
    0
}

/// heap.restOwn (before `blr x8`, f_804566e0's first getFreeSize call of its heap): [`rest_own`].
pub(crate) fn on_heap_rest_own(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let holder = holder_at_sp56(g);
    rest_own(g, holder);
    0
}

/// heap.restEnd (before `blr x8`, its last): [`rest_end`].
pub(crate) fn on_heap_rest_end(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let holder = holder_at_sp56(g);
    rest_end(g, holder);
    0
}

/// This module's engine callbacks, by site (for `engine::install`).
pub(crate) const ENGINE_CALLBACKS: &[(&str, SiteFn)] = &[
    ("heap.gpuAlloc", on_heap_gpu_alloc),
    ("heap.gpuAllocOther", on_heap_gpu_alloc),
    ("heap.cpuAlloc", on_heap_cpu_alloc),
    ("heap.cpuAllocOther", on_heap_cpu_alloc),
    ("heap.objectAlloc", on_heap_object_alloc),
    ("heap.objectBuffer", on_heap_object_buffer),
    ("heap.objectBufferOther", on_heap_object_buffer),
    ("heap.blockBuffer", on_heap_block_alloc),
    ("heap.blockObject", on_heap_block_alloc),
    ("heap.restOwn", on_heap_rest_own),
    ("heap.restEnd", on_heap_rest_end),
];

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashMap;

    /// A heap tree of the test's: parents and free sizes; each attempt logged.
    struct Tree {
        parent: HashMap<u64, u64>,
        free: HashMap<u64, u64>,
        tried: Vec<u64>,
    }

    impl HeapTree for Tree {
        fn parent(&mut self, heap: u64) -> u64 {
            self.parent.get(&heap).copied().unwrap_or(0)
        }
        fn free_size(&mut self, heap: u64) -> Option<u64> {
            self.free.get(&heap).copied()
        }
    }

    const A: u64 = 0x8100_0000;
    const B: u64 = 0x8200_0000;
    const C: u64 = 0x8300_0000;
    const D: u64 = 0x8400_0000;

    fn tree(free: &[(u64, u64)]) -> Tree {
        Tree {
            parent: [(A, B), (B, C), (C, D), (D, D)].into_iter().collect(),
            free: free.iter().copied().collect(),
            tried: Vec::new(),
        }
    }

    #[test]
    fn the_retry_tries_each_parent_with_room_up_to_the_root() {
        let mut t = tree(&[(B, 0x1000), (C, 0x10_0000)]);
        let got = walk_parents(&mut t, A, 0x8000, |t, h| {
            t.tried.push(h);
            if h == D { Attempt::Made(0x9000_0000) } else { Attempt::Failed }
        });
        assert_eq!(got, Some(0x9000_0000));
        assert_eq!(t.tried, [C, D], "B says it has too little; D, the root, its own parent, is the last");
    }

    #[test]
    fn a_parent_with_too_little_beyond_the_headroom_is_passed() {
        let mut t = tree(&[(B, 0x8000 + layout::HEADROOM - 1)]);
        let _ = walk_parents(&mut t, A, 0x8000, |t, h| {
            t.tried.push(h);
            Attempt::Failed
        });
        assert_eq!(t.tried, [C, D]);
        let mut t = tree(&[(B, 0x8000 + layout::HEADROOM)]);
        let got = walk_parents(&mut t, A, 0x8000, |t, h| {
            t.tried.push(h);
            Attempt::Made(h)
        });
        assert_eq!(got, Some(B), "exactly the block and the headroom: tried");
    }

    #[test]
    fn the_walk_stops_at_an_unreadable_parent_and_after_eight() {
        let mut t = tree(&[]);
        t.parent.insert(B, 0x10);
        let got = walk_parents(&mut t, A, 1, |t, h| {
            t.tried.push(h);
            Attempt::Failed
        });
        assert_eq!(got, None);
        assert_eq!(t.tried, [B]);
        // (a chain longer than eight)
        let mut long = Tree { parent: HashMap::new(), free: HashMap::new(), tried: Vec::new() };
        for i in 0..20u64 {
            long.parent.insert(0x8000_0000 + i * 0x1000, 0x8000_0000 + (i + 1) * 0x1000);
        }
        let _ = walk_parents(&mut long, 0x8000_0000, 1, |t, h| {
            t.tried.push(h);
            Attempt::Skipped
        });
        assert_eq!(long.tried.len(), layout::MAX_UP);
    }

    #[test]
    fn the_test_switch_counts_every_kind_or_each() {
        assert_eq!(test_fail_counts(None), [0, 0, 0]);
        assert_eq!(test_fail_counts(Some("3")), [3, 3, 3]);
        assert_eq!(test_fail_counts(Some("2,5")), [2, 5, 0], "two numbers: none of the other allocations");
        assert_eq!(test_fail_counts(Some("2,5,7")), [2, 5, 7]);
        assert_eq!(test_fail_counts(Some("0,0,1")), [0, 0, 1]);
        assert_eq!(test_fail_counts(Some(" 4x")), [4, 4, 4]);
        assert_eq!(test_fail_counts(Some("x")), [0, 0, 0]);
    }

    #[test]
    fn the_fill_switch_names_a_count_and_a_place() {
        assert_eq!(test_fill_spec(None), (0, 0));
        assert_eq!(test_fill_spec(Some("2")), (2, 0x8044_f670), "the 0x238-byte object's call, its return address");
        assert_eq!(test_fill_spec(Some("1,804431fc")), (1, 0x8044_3200));
        assert_eq!(test_fill_spec(Some("1,0x80443e2c")), (1, 0x8044_3e30));
        assert_eq!(test_fill_spec(Some("-3")), (0, 0x8044_f670));
    }

    #[test]
    fn every_cpu_site_is_known_by_its_return_address() {
        assert_eq!(cpu_site(0x8045_6910), Some(0));
        assert_eq!(cpu_site(layout::CPU_SECOND_LR), Some(1));
        assert_eq!(cpu_site(0x8044_f670).map(|k| CPU_SITES[k].kind), Some(Kind::Other));
        assert_eq!(cpu_site(0x8044_3e30), Some(6));
        assert_eq!(cpu_site(0x1234), None);
        let kinds: Vec<Kind> = CPU_SITES.iter().map(|s| s.kind).collect();
        assert_eq!(kinds[..2], [Kind::Cpu, Kind::Cpu], "the two buffers; the rest are the other allocations");
        assert!(kinds[2..].iter().all(|&k| k == Kind::Other));
    }

    #[test]
    fn a_handed_over_build_asks_its_parent_for_room_for_the_whole_heap() {
        let whole = 0x4_0000;
        // (B has the block and the room but not the model's heap as well; C has all of it; D's free is unknown)
        let mut t = tree(&[(B, 0x8000 + layout::HEADROOM + whole - 1), (C, 0x8000 + layout::HEADROOM + whole)]);
        let got = walk_parents_in(&mut t, A, 0x8000, Some(whole), |t, h| {
            t.tried.push(h);
            Attempt::Made(0x9000_0000)
        });
        assert_eq!(got, Some((0x9000_0000, C)), "made in C, the parent the rest of the build goes to");
        assert_eq!(t.tried, [C]);
        let mut t = tree(&[]);
        let got = walk_parents_in(&mut t, A, 0x8000, Some(whole), |t, h| {
            t.tried.push(h);
            Attempt::Made(h)
        });
        assert_eq!(got, None, "a parent whose free is unknown is passed when the build would follow");
        assert!(t.tried.is_empty());
    }

    #[test]
    fn only_the_games_memory_is_read() {
        assert!(!readable(0x7fff_ffff));
        assert!(readable(0x8000_0000));
        assert!(!readable(layout::READABLE_TO));
    }

    #[test]
    fn a_heaps_name_reads_only_as_printable_text() {
        host_sys::fake::reset();
        host_sys::fake::map(0x8000_0000, 0x100);
        host_sys::fake::write(0x8000_0000, b"Model/Link.bfres\0");
        assert_eq!(guest_string(0x8000_0000, 47).as_deref(), Some("Model/Link.bfres"));
        host_sys::fake::write(0x8000_0040, b"a\0");
        assert_eq!(guest_string(0x8000_0040, 47), None, "under 2 characters");
        host_sys::fake::write(0x8000_0080, b"ab\x01cd\0");
        assert_eq!(guest_string(0x8000_0080, 47), None);
    }

    #[test]
    fn every_callback_names_a_site_of_the_def() {
        for (site, _) in ENGINE_CALLBACKS {
            assert!(game_sites::SiteId::by_name(site).is_some(), "{site}");
        }
    }
}
