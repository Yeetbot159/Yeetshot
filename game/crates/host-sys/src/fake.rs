//! A stand-in host for game-free tests (the feature `fake`): what the host would give, kept in memory.
//!
//! Each test thread has its own stand-in, made empty when first used and emptied again by [`reset`]. A test sets up
//! what it needs (guest memory with [`map`] and [`write`], functions of the game with [`add_function`], RomFS files
//! with [`put_romfs`], switches, the clock) and reads back what the code under test did ([`log_lines`], [`taps`],
//! [`marks`], [`written`]).

use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap};
use std::path::{Path, PathBuf};
use std::ptr::NonNull;
use std::rc::Rc;
use std::sync::Mutex;

use crate::Ctx;
use crate::call::CallResult;
use crate::ffi::HosPad;
use crate::log::Level;

/// A function of the fake game: its arguments in, its x0 (and s0, s1) out.
pub type FakeFn = Rc<dyn Fn(&[u64]) -> CallResult>;

/// A mapped range of the stand-in's guest memory: its guest start and length, over 8-byte words placed so that a guest
/// address aligned to 8 is a host address aligned to 8 too (`GuestPtr`'s accesses assume the guest's alignment is the
/// host's, as on the real host's window).
struct Region {
    at: u64,
    len: usize,
    words: Box<[u64]>,
}

impl Region {
    fn new(at: u64, len: usize) -> Self {
        let skew = (at % 8) as usize;
        Region { at, len, words: vec![0u64; (skew + len).div_ceil(8)].into_boxed_slice() }
    }

    /// The host address of guest `at + off`.
    fn ptr(&mut self, off: usize) -> *mut u8 {
        self.words.as_mut_ptr().cast::<u8>().wrapping_add((self.at % 8) as usize + off)
    }
}

#[derive(Default)]
struct Host {
    /// Guest memory: each mapped range (never moved once made, so pointers into it stay valid until the next reset).
    regions: Vec<Region>,
    marks: Vec<(u64, u64)>,
    log: Vec<(Level, String)>,
    now: i64,
    cpu: i64,
    /// The kernel's part of `cpu`.
    sys: i64,
    present: i64,
    functions: HashMap<u64, FakeFn>,
    callee: u64,
    own_sp: Option<u64>,
    own_ctx: Option<Box<Ctx>>,
    wakes: Vec<(u64, bool)>,
    locations: Vec<(String, u64)>,
    sys_next: u64,
    sys_fail: bool,
    main_image: crate::info::MainImage,
    romfs_dir: Option<String>,
    resolved: HashMap<String, String>,
    input: InputState,
    input_events: Vec<InputEvent>,
    movie: MovieState,
    movie_menus: Vec<(u64, crate::movie::MenuChoice)>,
    mouse: MouseState,
    control_on: bool,
    ab: HashMap<String, i32>,
    dirs: HashMap<crate::paths::Dir, PathBuf>,
    switches: HashMap<String, String>,
    renderer_options: HashMap<i32, i32>,
    render: Render,
    taps: Vec<String>,
    buttons_given: u64,
    tls: [u64; 32],
    pad: PadHost,
    keys: HashMap<String, bool>,
    /// Keys pressed and let go between two reads (a tap): the host's press latch (`hos_key_take_presses`).
    key_taps: std::collections::HashSet<String>,
    input_taken: bool,
    ui_focus: bool,
    romfs: BTreeMap<String, Vec<u8>>,
    files: HashMap<PathBuf, Vec<u8>>,
    version: String,
    build_id: String,
    /// Each read of the clock moves it on by this (0: it stands until moved): code that waits on a clock it reads
    /// itself, a script's deadline, ends.
    tick: i64,
}

thread_local! {
    static HOST: RefCell<Host> = RefCell::new(Host::default());
}

fn with<R>(f: impl FnOnce(&mut Host) -> R) -> R {
    HOST.with(|h| f(&mut h.borrow_mut()))
}

pub mod net;
mod run;
pub use run::quit_code;
pub(crate) use run::{set_quit, switch_set};

/// Empties this thread's stand-in: no memory, no log, the clock at 0, no network engine, no quit asked.
pub fn reset() {
    with(|h| *h = Host::default());
    net::reset();
    run::reset();
    crate::movies::fake::reset();
    crate::bindings::fake::reset();
}

/// Maps `len` bytes of guest memory at `addr`, zeroed.
///
/// # Panics
///
/// When the range overlaps one mapped before: a test's mistake.
pub fn map(addr: u64, len: usize) {
    with(|h| {
        let end = addr + len as u64;
        assert!(
            h.regions.iter().all(|r| end <= r.at || addr >= r.at + r.len as u64),
            "fake guest memory: {addr:#x}+{len:#x} overlaps a mapped range"
        );
        h.regions.push(Region::new(addr, len));
    });
}

/// Writes bytes into mapped guest memory (a test's setup: no marks).
///
/// # Panics
///
/// When the range is not mapped.
pub fn write(addr: u64, bytes: &[u8]) {
    let p = range(addr, bytes.len() as u64).expect("fake guest memory: write outside the mapped ranges");
    // SAFETY: range checked that the bytes are inside one of this thread's regions, which nothing else borrows.
    unsafe { core::ptr::copy_nonoverlapping(bytes.as_ptr(), p.as_ptr(), bytes.len()) };
}

/// Reads bytes of mapped guest memory (a test's check).
///
/// # Panics
///
/// When the range is not mapped.
#[must_use]
pub fn read(addr: u64, len: usize) -> Vec<u8> {
    let p = range(addr, len as u64).expect("fake guest memory: read outside the mapped ranges");
    // SAFETY: as in write.
    unsafe { core::slice::from_raw_parts(p.as_ptr(), len) }.to_vec()
}

/// A u64 written into guest memory, little-endian.
pub fn write_u64(addr: u64, v: u64) {
    write(addr, &v.to_le_bytes());
}

/// A u32 written into guest memory, little-endian.
pub fn write_u32(addr: u64, v: u32) {
    write(addr, &v.to_le_bytes());
}

pub(crate) fn range(addr: u64, len: u64) -> Option<NonNull<u8>> {
    with(|h| {
        for r in &mut h.regions {
            if addr >= r.at && addr.checked_add(len)? <= r.at + r.len as u64 {
                let off = (addr - r.at) as usize;
                return NonNull::new(r.ptr(off));
            }
        }
        None
    })
}

pub(crate) fn mark(addr: u64, len: u64) {
    with(|h| h.marks.push((addr, len)));
}

/// The ranges the code under test marked as written, in order.
#[must_use]
pub fn marks() -> Vec<(u64, u64)> {
    with(|h| h.marks.clone())
}

/// A function of the game at `addr`, for `game_call`.
pub fn add_function(addr: u64, f: impl Fn(&[u64]) -> CallResult + 'static) {
    with(|h| {
        h.functions.insert(addr, Rc::new(f));
    });
}

pub(crate) fn has_function(addr: u64) -> bool {
    with(|h| h.functions.contains_key(&addr))
}

pub(crate) fn call(_ctx: *mut Ctx, addr: u64, args: &[u64]) -> Option<CallResult> {
    let f = with(|h| h.functions.get(&addr).cloned())?;
    Some(f(args))
}

/// A run of a function of the fake game on a context, as `call::run_on`: its arguments are the context's x0 to x7, and
/// its x0, s0 and s1 are written back into the context (the rest left as it was).
pub(crate) fn run(ctx: *mut Ctx, addr: u64) -> bool {
    let Some(f) = with(|h| h.functions.get(&addr).cloned()) else { return false };
    // SAFETY: run_on's contract: ctx is the caller's context, borrowed by nothing else for the call. The fake function
    // gets a copy of the arguments, so no borrow of the context is held while it runs.
    let Some(c) = (unsafe { ctx.as_mut() }) else { return false };
    let args: [u64; 8] = core::array::from_fn(|i| c.x[i]);
    let r = f(&args);
    c.x[0] = r.x0;
    c.vreg[0] = [u64::from(r.s0.to_bits()), 0];
    c.vreg[1] = [u64::from(r.s1.to_bits()), 0];
    true
}

/// Makes the test's thread a guest thread whose own context has this stack pointer (`None`: no guest thread), for
/// `call::own_thread_sp` and `call::current_ctx` (the context lives until the next `reset` or `set_own_sp`).
pub fn set_own_sp(sp: Option<u64>) {
    with(|h| {
        h.own_sp = sp;
        h.own_ctx = sp.map(|sp| {
            let mut c = Box::new(Ctx::zeroed());
            c.x[31] = sp;
            c
        });
    });
}

pub(crate) fn own_sp() -> Option<u64> {
    with(|h| h.own_sp)
}

/// The test thread's own context, as `hos_ctx` gives it: null unless [`set_own_sp`] made the thread a guest thread.
pub(crate) fn own_ctx() -> *mut Ctx {
    with(|h| h.own_ctx.as_mut().map_or(core::ptr::null_mut(), |c| core::ptr::from_mut(&mut **c)))
}

/// The stand-in's wait on a guest word: no other thread wakes it, so `true` (as a wake) when the word does not hold
/// `expected` already, else `false` (as a time run out). An unmapped word is no word: `false`.
pub(crate) fn wait32(addr: u64, expected: u32, ms: Option<u32>) -> bool {
    let _ = ms;
    if !addr.is_multiple_of(4) {
        return false;
    }
    let Some(p) = range(addr, 4) else { return false };
    // SAFETY: range checked 4 bytes of this thread's regions; read unaligned, as a test may map at any address.
    let now = unsafe { core::ptr::read_unaligned(p.as_ptr().cast::<u32>()) };
    now != expected
}

pub(crate) fn wake32(addr: u64, all: bool) {
    with(|h| h.wakes.push((addr, all)));
}

/// The wakes on guest words the code under test asked for, (address, all), oldest first.
#[must_use]
pub fn wakes() -> Vec<(u64, bool)> {
    with(|h| h.wakes.clone())
}

/// Sets the build's named locations, as the lift's table would give them.
pub fn set_locations(pairs: &[(&str, u64)]) {
    with(|h| h.locations = pairs.iter().map(|&(n, a)| (n.to_owned(), a)).collect());
}

pub(crate) fn locations() -> Vec<(String, u64)> {
    with(|h| h.locations.clone())
}

/// Where the stand-in's system region starts (`HOS_SYSTEM_BASE`): each `mem::sys_alloc` maps its block here, upwards.
pub const SYS_BASE: u64 = 0x0100_0000;

/// Makes every `mem::sys_alloc` fail (`true`), as a full system region does.
pub fn set_sys_fail(fail: bool) {
    with(|h| h.sys_fail = fail);
}

pub(crate) fn sys_alloc(size: u64, align: u64) -> Option<u64> {
    let at = with(|h| {
        if h.sys_fail || size == 0 {
            return None;
        }
        let align = align.max(16).next_power_of_two();
        let at = h.sys_next.max(SYS_BASE).checked_add(align - 1)? & !(align - 1);
        h.sys_next = at.checked_add(size)?;
        Some(at)
    })?;
    map(at, usize::try_from(size).ok()?);
    Some(at)
}

/// Sets where main is (`info::main_image`).
pub fn set_main_image(image: crate::info::MainImage) {
    with(|h| h.main_image = image);
}

pub(crate) fn main_image() -> crate::info::MainImage {
    with(|h| h.main_image)
}

/// Sets the host folder the RomFS is served from, for `files::romfs_rel` (`None`: no folder, a .nup).
pub fn set_romfs_dir(dir: Option<&str>) {
    with(|h| h.romfs_dir = dir.map(str::to_owned));
}

pub(crate) fn romfs_rel(path: &str) -> Option<String> {
    let dir = with(|h| h.romfs_dir.clone())?;
    let rest = path.strip_prefix(dir.as_str())?;
    (rest.is_empty() || rest.starts_with(['/', '\\'])).then(|| rest.to_owned())
}

/// Sets the host path a game path is read from, for `files::resolve_read`.
pub fn set_resolved(guest: &str, host: &str) {
    with(|h| {
        h.resolved.insert(guest.to_owned(), host.to_owned());
    });
}

pub(crate) fn resolve_read(guest: &str) -> Option<String> {
    with(|h| h.resolved.get(guest).cloned())
}

/// The host's input words the game side reads, as a test sets them.
#[derive(Debug, Clone, Copy, Default)]
pub struct InputState {
    /// `input::flight_axes`.
    pub flight: u64,
    /// `input::free_camera_axes`' axes.
    pub free_camera: u64,
    /// `input::free_camera_axes`' height.
    pub free_camera_height: i32,
    /// `input::move_stick_held`.
    pub move_stick_held: bool,
}

/// What the code under test gave the host's input.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum InputEvent {
    /// `input::stick`: the four axes and the hold.
    Stick([i32; 4], i32),
    /// `input::drag`.
    Drag(i32, i32, bool),
    /// `input::clear_toggles`.
    ClearToggles,
}

/// Sets the host's input words.
pub fn set_input(state: InputState) {
    with(|h| h.input = state);
}

pub(crate) fn input_state() -> InputState {
    with(|h| h.input)
}

pub(crate) fn input_event(e: InputEvent) {
    with(|h| h.input_events.push(e));
}

/// What the code under test gave the host's input, oldest first.
#[must_use]
pub fn input_events() -> Vec<InputEvent> {
    with(|h| h.input_events.clone())
}

/// An input recording's state, as a test sets it (none by default).
#[derive(Debug, Clone, Default)]
pub struct MovieState {
    /// `movie::active`.
    pub active: bool,
    /// `movie::playing`.
    pub playing: bool,
    /// `movie::clock`.
    pub clock: Option<f64>,
    /// The menu choices a playing recording gives, by screen, in order.
    pub menus: Vec<(u64, crate::movie::MenuChoice)>,
}

/// Sets the input recording's state.
pub fn set_movie(state: MovieState) {
    with(|h| h.movie = state);
}

pub(crate) fn movie_state() -> MovieState {
    with(|h| h.movie.clone())
}

pub(crate) fn movie_menu(screen: u64, choice: crate::movie::MenuChoice) {
    with(|h| h.movie_menus.push((screen, choice)));
}

/// The menu choices the code under test recorded, oldest first.
#[must_use]
pub fn movie_menus() -> Vec<(u64, crate::movie::MenuChoice)> {
    with(|h| h.movie_menus.clone())
}

pub(crate) fn movie_menu_take(screen: u64) -> Option<crate::movie::MenuChoice> {
    with(|h| {
        let i = h.movie.menus.iter().position(|(s, _)| *s == screen)?;
        Some(h.movie.menus.remove(i).1)
    })
}

/// The free mouse in the game's menus, as a test sets it.
#[derive(Debug, Clone, Copy, Default)]
pub struct MouseState {
    /// `mouse::game_pointer`.
    pub pointer: Option<crate::mouse::Pointer>,
    /// The notches `mouse::wheel_take` gives next (then 0).
    pub wheel: i32,
    /// `mouse::left_held`.
    pub left_held: bool,
}

/// Sets the free mouse.
pub fn set_mouse(state: MouseState) {
    with(|h| h.mouse = state);
}

pub(crate) fn mouse_state() -> MouseState {
    with(|h| h.mouse)
}

pub(crate) fn mouse_wheel_take() -> i32 {
    with(|h| core::mem::take(&mut h.mouse.wheel))
}

/// Sets whether the control bridge runs.
pub fn set_control_on(on: bool) {
    with(|h| h.control_on = on);
}

pub(crate) fn control_on() -> bool {
    with(|h| h.control_on)
}

/// Runs an A/B's side 1 for a switch: `paths::ab_value` of that name gives `value` (`None`: no A/B for it).
pub fn set_ab(name: &str, value: Option<i32>) {
    with(|h| match value {
        Some(v) => {
            h.ab.insert(name.to_owned(), v);
        }
        None => {
            h.ab.remove(name);
        }
    });
}

pub(crate) fn ab_value(name: &core::ffi::CStr, normal: i32) -> i32 {
    let name = name.to_string_lossy();
    with(|h| h.ab.get(name.as_ref()).copied().unwrap_or(normal))
}

pub(crate) fn site_callee() -> u64 {
    with(|h| h.callee)
}

pub(crate) fn set_site_callee(v: u64) {
    with(|h| h.callee = v);
}

pub(crate) fn log(level: Level, text: &str) {
    with(|h| h.log.push((level, text.to_owned())));
}

/// The lines logged so far, oldest first.
#[must_use]
pub fn log_lines() -> Vec<(Level, String)> {
    with(|h| h.log.clone())
}

/// Sets the host's clock (and the thread's CPU time with it).
pub fn set_now(ns: i64) {
    with(|h| {
        h.now = ns;
        h.cpu = ns;
    });
}

/// Moves the host's clock on.
pub fn advance(ns: i64) {
    with(|h| {
        h.now += ns;
        h.cpu += ns;
    });
}

/// Each read of the clock moves it (and the CPU time) on by `ns` from now: for a test of code that runs until its
/// own deadline passes.
pub fn set_tick(ns: i64) {
    with(|h| h.tick = ns);
}

pub(crate) fn now_ns() -> i64 {
    with(|h| {
        h.now += h.tick;
        h.now
    })
}

pub(crate) fn cpu_ns() -> i64 {
    with(|h| {
        h.cpu += h.tick;
        h.cpu
    })
}

/// User and CPU time as one read: one tick for both.
pub(crate) fn usage_ns() -> (i64, i64) {
    with(|h| {
        h.cpu += h.tick;
        (h.cpu - h.sys, h.cpu)
    })
}

pub(crate) fn user_ns() -> i64 {
    with(|h| {
        h.cpu += h.tick;
        h.cpu - h.sys
    })
}

/// Moves the thread's CPU time on by `ns` of user time (the wall clock with it): a script's own work.
pub fn spend_user(ns: i64) {
    with(|h| {
        h.now += ns;
        h.cpu += ns;
    });
}

/// Moves the thread's CPU time on by `ns` of the kernel's time (the wall clock with it): page faults, zram.
pub fn spend_sys(ns: i64) {
    with(|h| {
        h.now += ns;
        h.cpu += ns;
        h.sys += ns;
    });
}

/// Moves the wall clock alone on by `ns`: the thread waited off its core.
pub fn wait(ns: i64) {
    with(|h| h.now += ns);
}

/// Sets the present count.
pub fn set_present_count(n: i64) {
    with(|h| h.present = n);
}

pub(crate) fn present_count() -> i64 {
    with(|h| h.present)
}

/// Sets the version line and the build id.
pub fn set_build(version: &str, build_id: &str) {
    with(|h| {
        h.version = version.to_owned();
        h.build_id = build_id.to_owned();
    });
}

pub(crate) fn version() -> String {
    with(|h| h.version.clone())
}

pub(crate) fn build_id() -> String {
    with(|h| h.build_id.clone())
}

/// What the next ask about the player's saves is answered.
pub fn saves_answer(a: crate::files::Saves) {
    if let Ok(mut s) = SAVES.lock() {
        s.0 = Some(a);
    }
}

/// What was asked of the player's saves (`"keep"`, `"put back"`), oldest first; the list starts again.
#[must_use]
pub fn saves_asked() -> Vec<&'static str> {
    SAVES.lock().map(|mut s| std::mem::take(&mut s.1)).unwrap_or_default()
}

/// The next answer about the saves ([`saves_answer`]; done, with none given), and what was asked.
static SAVES: Mutex<(Option<crate::files::Saves>, Vec<&'static str>)> = Mutex::new((None, Vec::new()));

pub(crate) fn saves(what: &'static str) -> crate::files::Saves {
    let Ok(mut s) = SAVES.lock() else { return crate::files::Saves::Failed };
    s.1.push(what);
    s.0.take().unwrap_or(crate::files::Saves::Done(0))
}

/// Gives a folder of the game's.
pub fn set_dir(which: crate::paths::Dir, path: &Path) {
    with(|h| {
        h.dirs.insert(which, path.to_owned());
    });
}

pub(crate) fn dir(which: crate::paths::Dir) -> Option<PathBuf> {
    // (the saves' folder is the user folder's unless a test gives it one, as the host's with no profile)
    with(|h| {
        h.dirs.get(&which).cloned().or_else(|| {
            (which == crate::paths::Dir::Saves).then(|| h.dirs.get(&crate::paths::Dir::User).cloned()).flatten()
        })
    })
}

/// Sets an environment switch.
pub fn set_switch(name: &str, value: &str) {
    with(|h| {
        h.switches.insert(name.to_owned(), value.to_owned());
    });
}

pub(crate) fn switch(name: &str) -> Option<String> {
    with(|h| h.switches.get(name).cloned())
}

/// The renderer's state on the rendering sites, as `host/nn_vi.c` would hold it (`crate::render`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Render {
    /// `hos_scene_rgba16f`.
    pub scene_rgba16f: bool,
    /// `hos_scene_rgba16f_wanted`.
    pub scene_rgba16f_wanted: bool,
    /// `hos_fixed_resolution`.
    pub fixed_resolution: bool,
    /// `hos_fixed_scale_bits` (1.0 at start, as the host's).
    pub fixed_scale_bits: u32,
    /// `hos_dynres_runs`.
    pub dynamic_frames: i32,
    /// `hos_res_module`.
    pub res_module: u64,
    /// Screenshots asked for (`hos_mod_screenshot`): the last ticket given.
    pub shots: i64,
    /// What every screenshot's state is (`hos_mod_screenshot_state`): 1 written (no file is made), 2 not, 0 waiting.
    pub shot_state: i32,
}

impl Default for Render {
    fn default() -> Self {
        Render {
            scene_rgba16f: false,
            scene_rgba16f_wanted: false,
            fixed_resolution: false,
            fixed_scale_bits: 0x3f80_0000,
            dynamic_frames: 0,
            res_module: 0,
            shots: 0,
            shot_state: 1,
        }
    }
}

/// The renderer's state on the rendering sites now.
#[must_use]
pub fn render() -> Render {
    with(|h| h.render)
}

/// Changes the renderer's state on the rendering sites (a test sets the host's switches, or reads what the sites did
/// with [`render`]).
pub fn with_render(f: impl FnOnce(&mut Render)) {
    with(|h| f(&mut h.render));
}

/// Sets a renderer's option.
pub fn set_renderer_option(id: i32, value: i32) {
    with(|h| {
        h.renderer_options.insert(id, value);
    });
}

pub(crate) fn renderer_option(id: i32) -> Option<i32> {
    with(|h| h.renderer_options.get(&id).copied())
}

/// A TLS slot of the test's one guest thread (32 slots, as the host's).
pub(crate) fn tls_get(slot: u32) -> u64 {
    with(|h| h.tls.get(slot as usize).copied().unwrap_or(0))
}

/// Sets a TLS slot of the test's one guest thread.
pub fn tls_set(slot: u32, value: u64) {
    with(|h| {
        if let Some(s) = h.tls.get_mut(slot as usize) {
            *s = value;
        }
    });
}

/// The buttons the game was last given, as a test sets them ([`set_buttons_given`]).
pub(crate) fn buttons_given() -> u64 {
    with(|h| h.buttons_given)
}

/// Sets the buttons the game was last given (`hos_hid_given`, HidNpadButton bits).
pub fn set_buttons_given(bits: u64) {
    with(|h| h.buttons_given = bits);
}

pub(crate) fn tap(presses: &str) {
    with(|h| h.taps.push(presses.to_owned()));
}

/// The presses tapped so far, oldest first.
#[must_use]
pub fn taps() -> Vec<String> {
    with(|h| h.taps.clone())
}

/// The mods' controller as `host/pad_mods.c` and `host/pad_sdl.c` keep it: the host's records (the HID's bits,
/// sticks of +-32767), so the tests see what the wrappers hand the host.
#[derive(Default)]
struct PadHost {
    watching: bool,
    last: Option<HosPad>,
    torn: bool,
    set: Option<(Option<HosPad>, u32)>,
    presses: [i64; 16],
    item_use: u8,
    menu_button: i32,
    menu_presses: [u32; 4],
    pointer_held: bool,
    pointer: Option<(f64, f64)>,
    rumbles: Vec<(f64, i32)>,
    motion: Option<crate::input::Motion>,
    device: i32,
}

/// Sets the player's controller as the game last read it (`hos_pad_last`'s record: the HID's bits, sticks of
/// +-32767); `None`: none read since watching began.
pub fn set_pad(pad: Option<HosPad>) {
    with(|h| h.pad.last = pad);
}

/// Sets the motion the game is handed (`hos_pad_motion`); `None`: a controller lying still.
pub fn set_pad_motion(motion: Option<crate::input::Motion>) {
    with(|h| h.pad.motion = motion);
}

pub(crate) fn pad_motion(accel: &mut [f32; 3], gyro: &mut [f32; 3]) -> i32 {
    with(|h| match h.pad.motion {
        Some(m) => {
            (*accel, *gyro) = (m.accel, m.gyro);
            1
        }
        None => 0,
    })
}

/// Sets the kind of controller the player plays with (`hos_pad_device`'s number, `HOS_PROMPT_*`; 0, the Switch's,
/// until set).
pub fn set_pad_device(device: i32) {
    with(|h| h.pad.device = device);
}

pub(crate) fn pad_device() -> i32 {
    with(|h| h.pad.device)
}

/// Makes every read of the last record torn (`hos_pad_last`'s -1), or not.
pub fn set_pad_torn(torn: bool) {
    with(|h| h.pad.torn = torn);
}

/// Whether the player's reads are recorded (`hos_pad_watch`).
#[must_use]
pub fn pad_watching() -> bool {
    with(|h| h.pad.watching)
}

pub(crate) fn pad_watch(on: bool) {
    with(|h| {
        h.pad.watching = on;
        if !on {
            h.pad.last = None;
        }
    });
}

pub(crate) fn pad_last(out: &mut HosPad) -> i32 {
    with(|h| match (h.pad.torn, h.pad.last) {
        (true, _) => -1,
        (false, Some(p)) => {
            *out = p;
            1
        }
        (false, None) => 0,
    })
}

pub(crate) fn pad_set(pad: Option<HosPad>, consume: u32) {
    with(|h| h.pad.set = Some((pad, consume)));
}

/// What the code under test last set for the game to read (`hos_pad_set`): the replacement, if any, and the buttons
/// kept from the game, both by the HID's bits.
#[must_use]
pub fn published_pad() -> Option<(Option<HosPad>, u32)> {
    with(|h| h.pad.set)
}

pub(crate) fn pad_press(bit: u32, until_ns: i64, exact: bool) {
    with(|h| {
        let at = &mut h.pad.presses[bit as usize];
        *at = if exact { until_ns.max(0) } else { (*at).max(until_ns) };
    });
}

pub(crate) fn set_menu_button(slot: i32) {
    with(|h| h.pad.menu_button = slot);
}

pub(crate) fn menu_presses(slot: i32) -> u32 {
    with(|h| usize::try_from(slot - 1).ok().and_then(|i| h.pad.menu_presses.get(i).copied()).unwrap_or(0))
}

/// A press of A as the host takes one on a mod's pause menu button: counted for the button the cursor is on, true when
/// it is on one.
pub fn press_menu_button() -> bool {
    with(|h| {
        let slot = usize::try_from(h.pad.menu_button - 1).ok();
        slot.and_then(|i| h.pad.menu_presses.get_mut(i)).map(|n| *n += 1).is_some()
    })
}

pub(crate) fn set_item_use(selected: bool) {
    with(|h| h.pad.item_use = if selected { 1 } else { 2 });
}

/// Apply the native item-trigger reservation, including waiting for both buttons to be released.
pub fn filter_item_use(raw: u32, buttons: u32) -> u32 {
    with(|h| {
        if h.pad.item_use == 0 {
            return buttons;
        }
        let triggers = (1 << 8) | (1 << 9);
        if h.pad.item_use == 2 && (raw | buttons) & triggers == 0 {
            h.pad.item_use = 0;
        }
        buttons & !triggers
    })
}

/// Until when each button is held for the game (`hos_pad_press`), by its HID bit; 0 not held.
#[must_use]
pub fn pad_presses() -> [i64; 16] {
    with(|h| h.pad.presses)
}

pub(crate) fn pointer_hold(on: bool) {
    with(|h| h.pad.pointer_held = on);
}

/// Whether a mod's pointer capture holds the mouse (`hos_pointer_hold`).
#[must_use]
pub fn pointer_held() -> bool {
    with(|h| h.pad.pointer_held)
}

/// The window captures the mouse (`Some`, with the movement the next take gives, the sensitivity applied) or not.
pub fn set_pointer(motion: Option<(f64, f64)>) {
    with(|h| h.pad.pointer = motion);
}

pub(crate) fn pointer_take(dx: &mut f64, dy: &mut f64) -> bool {
    with(|h| match &mut h.pad.pointer {
        Some(m) => {
            (*dx, *dy) = *m;
            *m = (0.0, 0.0);
            true
        }
        None => {
            (*dx, *dy) = (0.0, 0.0);
            false
        }
    })
}

pub(crate) fn rumble(strength: f64, ms: i32) {
    with(|h| h.pad.rumbles.push((strength, ms)));
}

/// The mods' rumbles handed to the host (`hos_rumble_mod`), oldest first: strength and ms (0 ends one).
#[must_use]
pub fn rumbles() -> Vec<(f64, i32)> {
    with(|h| h.pad.rumbles.clone())
}

/// Sets a key down or up.
pub fn set_key(name: &str, down: bool) {
    with(|h| {
        h.keys.insert(name.to_owned(), down);
    });
}

/// A key pressed and let go before the game's next read of it (the control bridge's key presses, a quick tap).
pub fn tap_key(name: &str) {
    with(|h| {
        h.key_taps.insert(name.to_owned());
    });
}

/// As the host's `hos_key_down`: every key reads up while the player's input is taken.
pub(crate) fn key_down(name: &str) -> Option<bool> {
    with(|h| h.keys.get(name).map(|d| *d && !(h.input_taken || h.ui_focus)))
}

/// As the host's `hos_key_held`: the key's own state, taken input or not.
pub(crate) fn key_held(name: &str) -> Option<bool> {
    with(|h| h.keys.get(name).copied())
}

/// As the host's `hos_key_take_presses`: every key's press since the last take, all taken (taken input or not).
pub(crate) fn key_take_presses() -> Vec<String> {
    with(|h| h.key_taps.drain().collect())
}

/// Sets whether the player's input is taken from the game.
pub fn set_input_taken(taken: bool) {
    with(|h| h.input_taken = taken);
}

/// Sets whether a UI window has the focus (and the player's input with it), as the renderer's UI tells the host.
pub fn set_ui_focus(focus: bool) {
    with(|h| h.ui_focus = focus);
}

pub(crate) fn input_taken() -> bool {
    with(|h| h.input_taken || h.ui_focus)
}

/// A file of the game's RomFS.
pub fn put_romfs(rel: &str, bytes: &[u8]) {
    with(|h| {
        h.romfs.insert(rel.to_owned(), bytes.to_vec());
    });
}

/// A file of the game's RomFS taken away.
pub fn remove_romfs(rel: &str) {
    with(|h| {
        h.romfs.remove(rel);
    });
}

pub(crate) fn romfs_get(rel: &str) -> Option<Vec<u8>> {
    with(|h| h.romfs.get(rel).cloned())
}

pub(crate) fn romfs_list(rel: &str) -> Option<Vec<crate::romfs::Entry>> {
    let prefix = if rel.is_empty() { String::new() } else { format!("{}/", rel.trim_end_matches('/')) };
    with(|h| {
        let mut out: Vec<crate::romfs::Entry> = Vec::new();
        for (k, v) in &h.romfs {
            let Some(rest) = k.strip_prefix(&prefix) else { continue };
            let (name, is_dir) = match rest.split_once('/') {
                Some((d, _)) => (d, true),
                None => (rest, false),
            };
            if !out.iter().any(|e| e.name == name) {
                out.push(crate::romfs::Entry {
                    name: name.to_owned(),
                    is_dir,
                    size: if is_dir { 0 } else { v.len() as u64 },
                });
            }
        }
        (!out.is_empty()).then_some(out)
    })
}

pub(crate) fn write_file(path: &Path, data: &[u8]) {
    with(|h| {
        h.files.insert(path.to_owned(), data.to_vec());
    });
}

/// A file the code under test wrote with `files::atomic_write`.
#[must_use]
pub fn written(path: &Path) -> Option<Vec<u8>> {
    with(|h| h.files.get(path).cloned())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn memory_maps_and_refuses_outside() {
        reset();
        map(0x1000_0000, 64);
        write_u64(0x1000_0008, 0x1122_3344_5566_7788);
        assert_eq!(read(0x1000_0008, 8), 0x1122_3344_5566_7788u64.to_le_bytes());
        assert!(range(0x1000_0000, 64).is_some());
        assert!(range(0x1000_0000, 65).is_none(), "one byte past the end");
        assert!(range(0x0fff_ffff, 2).is_none(), "one byte before the start");
        assert!(range(u64::MAX, 2).is_none(), "a range that wraps");
    }

    #[test]
    fn system_allocations_are_mapped_aligned_and_apart() {
        reset();
        let a = crate::mem::sys_alloc(0x18, 16).unwrap();
        let b = crate::mem::sys_alloc(8, 0x100).unwrap();
        assert_eq!(a, SYS_BASE);
        assert!(b >= a + 0x18 && b.is_multiple_of(0x100));
        assert!(range(b, 8).is_some());
        set_sys_fail(true);
        assert_eq!(crate::mem::sys_alloc(8, 8), None);
    }

    #[test]
    fn a_path_under_the_romfs_folder_is_relative() {
        reset();
        assert_eq!(romfs_rel("/g/romfs/Tex/a.zs"), None);
        set_romfs_dir(Some("/g/romfs"));
        assert_eq!(romfs_rel("/g/romfs/Tex/a.zs").as_deref(), Some("/Tex/a.zs"));
        assert_eq!(romfs_rel("/g/romfsx/Tex/a.zs"), None);
    }

    #[test]
    fn a_playing_recordings_menu_choices_are_taken_once_by_screen() {
        use crate::movie::MenuChoice;
        reset();
        set_movie(MovieState {
            playing: true,
            menus: vec![(1, MenuChoice::Focus(0x10)), (2, MenuChoice::ItemKey("Bow".into()))],
            ..MovieState::default()
        });
        assert_eq!(crate::movie::menu_take(2), Some(MenuChoice::ItemKey("Bow".into())));
        assert_eq!(crate::movie::menu_take(2), None);
        assert_eq!(crate::movie::menu_take(1), Some(MenuChoice::Focus(0x10)));
        crate::movie::menu(3, &MenuChoice::Focus(4));
        assert_eq!(movie_menus(), [(3, MenuChoice::Focus(4))]);
    }

    #[test]
    fn the_wheel_is_taken_once() {
        reset();
        set_mouse(MouseState { wheel: 2, ..MouseState::default() });
        assert_eq!(crate::mouse::wheel_take(), 2);
        assert_eq!(crate::mouse::wheel_take(), 0);
        crate::input::drag(1, -2, true);
        assert_eq!(input_events(), [InputEvent::Drag(1, -2, true)]);
    }

    #[test]
    fn a_guest_thread_has_its_own_context() {
        reset();
        assert!(crate::call::current_ctx().is_null(), "no guest thread");
        set_own_sp(Some(0x7000));
        let c = crate::call::current_ctx();
        assert!(!c.is_null());
        // SAFETY: the stand-in's own context, alive until the next reset; nothing else borrows it.
        assert_eq!(unsafe { (*c).x[31] }, 0x7000);
        assert_eq!(crate::call::own_thread_sp(), Some(0x7000));
    }

    #[test]
    fn a_wait_on_a_guest_word_ends_when_it_moved_and_wakes_are_noted() {
        reset();
        map(0x1000_0000, 16);
        write_u32(0x1000_0004, 3);
        assert!(crate::mem::wait32(0x1000_0004, 2, Some(1)), "the word holds 3, not 2: at once");
        assert!(!crate::mem::wait32(0x1000_0004, 3, Some(1)), "still 3: the time runs out");
        assert!(!crate::mem::wait32(0x1000_0006, 0, None), "not aligned: no word");
        crate::mem::wake32(0x1000_0004, true);
        assert_eq!(wakes(), [(0x1000_0004, true)]);
    }

    #[test]
    fn key_names_are_the_keybind_rows() {
        use crate::input::key_vk;
        assert_eq!(key_vk("PageUp"), Some(0x21));
        assert_eq!(key_vk("Page Up"), None, "no such name");
        assert_eq!(key_vk("\\"), Some(0xDC));
        assert_eq!(key_vk("Num0"), Some(0x60));
    }

    #[test]
    fn romfs_lists_a_folder() {
        reset();
        put_romfs("Message/a.msbt", b"aa");
        put_romfs("Message/Sub/b.msbt", b"b");
        let mut names: Vec<_> = romfs_list("Message").unwrap().into_iter().map(|e| (e.name, e.is_dir)).collect();
        names.sort();
        assert_eq!(names, [("Sub".to_owned(), true), ("a.msbt".to_owned(), false)]);
        assert!(romfs_list("Nothing").is_none());
    }
}
