//! The crash block: the small shared memory the builder hands the game at its start (`LONGSHOT_CRASH_BLOCK`), which a
//! crashing game fills with numbers only (host/hos_crash_record.h; docs/dev/reference/crash-window.md). The builder
//! reads it, and the game's memory and modules, from outside: the record is written by the `crash` crate
//! (crash::record) from what [`Seen`] holds.
//!
//! - **Linux**: a memory file. The crashing game stops itself (`SIGSTOP`); the builder's wait for it
//!   ([`Block::stopped`], from crate::run_game_with's wait) sees the stop, reads `/proc/<pid>/maps` and the two stacks
//!   with `process_vm_readv`, and lets it go on (`SIGCONT`) to its CRASH lines and its end. Where Yama refuses the read
//!   (`ptrace_scope` 3; at 2, a game in the private folders' user namespace is still the builder's to read, since the
//!   builder owns that namespace), the record uses the bounded copies of the stacks the game wrote into the block, and
//!   says so ([`Source`]). The game's seccomp filter refuses `process_vm_readv` to the game.
//! - **Windows**: a mapping and two events. The crashing game sets the request and waits; the builder's thread
//!   ([`Block::watch`]) reads the copied exception and context, lists the modules, walks the stack with dbghelp through
//!   the process handle it holds, takes the minidump when `HOS_CRASH_MINIDUMP` asks, and sets done.
//!
//! Its two words `ended` and `quit` tell a clean end and a quit from a kill ([`End`]).
#![allow(unsafe_code)]

use std::sync::{Arc, Mutex, PoisonError};

/// The variable the game is told the block in (Linux `<fd>`, Windows `<mapping>,<request>,<done>`).
pub const ENV: &str = "LONGSHOT_CRASH_BLOCK";
/// The block's size (host/hos_crash_record.h `HOS_CRASH_BLOCK_SIZE`).
pub const SIZE: usize = 28672;
/// Where the copy of the host stack is, and its most.
pub const STACK_AT: usize = 4096;
/// See [`STACK_AT`].
pub const STACK_CAP: usize = 16384;
/// Where the copy of the guest stack is, and its most.
pub const GUEST_AT: usize = 20480;
/// See [`GUEST_AT`].
pub const GUEST_CAP: usize = 8192;
/// Where Windows' `EXCEPTION_RECORD` is copied.
pub const EXCEPTION_AT: usize = 1024;
/// Where Windows' `CONTEXT` is copied.
pub const CONTEXT_AT: usize = 1280;
/// How much of a stack the builder reads from outside, at most.
pub const READ_CAP: usize = 256 << 10;

/// `guest` holds the thread's guest registers.
pub const F_GUEST: u32 = 1;
/// Windows: the exception and its context are in the block.
pub const F_CONTEXT: u32 = 2;
/// The unhandled-exception filter's (only it asks for the minidump).
pub const F_FILTER: u32 = 4;

/// The block's head as the game wrote it (host/hos_crash_record.h `HosCrashBlock`).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Head {
    /// The game mapped it ("LSCRASH1").
    pub mapped: bool,
    /// A clean end.
    pub ended: bool,
    /// The player asked to quit.
    pub quit: bool,
    /// A crash's numbers are whole.
    pub crashed: bool,
    /// The reason's index (host/hos_crash_record.h `HOS_CRASH_REASON_*`).
    pub reason: u32,
    /// The exception code.
    pub code: u32,
    /// The signal and its code (Linux).
    pub signal: i32,
    /// See [`Head::signal`].
    pub signal_code: i32,
    /// The crashing thread.
    pub tid: u32,
    /// `F_*`.
    pub flags: u32,
    /// The registers.
    pub pc: u64,
    /// See [`Head::pc`].
    pub sp: u64,
    /// See [`Head::pc`].
    pub fp: u64,
    /// The address the fault was at.
    pub fault_address: u64,
    /// The guest window.
    pub guest_base: u64,
    /// See [`Head::guest_base`].
    pub guest_size: u64,
    /// x0..x31.
    pub guest: [u64; 32],
    /// The run id, the version and the thread's name, as the game wrote them.
    pub run_id: String,
    /// See [`Head::run_id`].
    pub version: String,
    /// See [`Head::run_id`].
    pub thread: String,
    /// How much of each stack the game copied.
    pub stack_bytes: usize,
    /// See [`Head::stack_bytes`].
    pub guest_stack_bytes: usize,
}

fn u32_at(b: &[u8], at: usize) -> u32 {
    b.get(at..at + 4).map_or(0, |s| u32::from_le_bytes(s.try_into().unwrap_or_default()))
}

fn u64_at(b: &[u8], at: usize) -> u64 {
    b.get(at..at + 8).map_or(0, |s| u64::from_le_bytes(s.try_into().unwrap_or_default()))
}

fn text_at(b: &[u8], at: usize, cap: usize) -> String {
    let s = b.get(at..at + cap).unwrap_or_default();
    let n = s.iter().position(|&c| c == 0).unwrap_or(s.len());
    String::from_utf8_lossy(&s[..n]).into_owned()
}

impl Head {
    /// The head of a block's bytes (a block too short reads as one never mapped).
    #[must_use]
    pub fn parse(b: &[u8]) -> Head {
        if b.len() < SIZE || &b[..8] != b"LSCRASH1" {
            return Head::default();
        }
        let mut guest = [0u64; 32];
        for (k, g) in guest.iter_mut().enumerate() {
            *g = u64_at(b, 96 + k * 8);
        }
        Head {
            mapped: true,
            ended: u32_at(b, 8) != 0,
            quit: u32_at(b, 12) != 0,
            crashed: u32_at(b, 16) == 2,
            reason: u32_at(b, 24),
            code: u32_at(b, 28),
            signal: u32_at(b, 32) as i32,
            signal_code: u32_at(b, 36) as i32,
            tid: u32_at(b, 40),
            flags: u32_at(b, 44),
            pc: u64_at(b, 48),
            sp: u64_at(b, 56),
            fp: u64_at(b, 64),
            fault_address: u64_at(b, 72),
            guest_base: u64_at(b, 80),
            guest_size: u64_at(b, 88),
            guest,
            run_id: text_at(b, 352, 40),
            version: text_at(b, 392, 128),
            thread: text_at(b, 520, 48),
            stack_bytes: (u32_at(b, 568) as usize).min(STACK_CAP),
            guest_stack_bytes: (u32_at(b, 572) as usize).min(GUEST_CAP),
        }
    }
}

/// A mapping of the game's (Linux `/proc/<pid>/maps`' line; Windows a module, its offset 0).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Map {
    /// Its first address and the one past its end.
    pub lo: u64,
    /// See [`Map::lo`].
    pub hi: u64,
    /// Its file offset.
    pub offset: u64,
    /// Whether it is code.
    pub exec: bool,
    /// Its file's path (Windows: the module's name).
    pub path: String,
}

/// `/proc/<pid>/maps`' lines parsed (a line that is not one left out).
#[must_use]
pub fn parse_maps(text: &str) -> Vec<Map> {
    text.lines()
        .filter_map(|l| {
            let mut f = l.splitn(6, ' ');
            let (range, perms, offset) = (f.next()?, f.next()?, f.next()?);
            let (_dev, _inode) = (f.next()?, f.next()?);
            let path = f.next().unwrap_or("").trim_start().to_string();
            let (lo, hi) = range.split_once('-')?;
            let (lo, hi) = (u64::from_str_radix(lo, 16).ok()?, u64::from_str_radix(hi, 16).ok()?);
            (hi > lo && perms.len() >= 3).then(|| Map {
                lo,
                hi,
                offset: u64::from_str_radix(offset, 16).unwrap_or(0),
                exec: perms.as_bytes()[2] == b'x',
                path,
            })
        })
        .collect()
}

/// Where a record's stacks came from.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Source {
    /// Read from the game by the builder.
    Process,
    /// The game's own bounded copy in the block (the builder may not read the game: Yama).
    Copy,
    /// None could be had.
    #[default]
    None,
}

impl Source {
    /// The record's word.
    #[must_use]
    pub fn word(self) -> &'static str {
        match self {
            Source::Process => "read by the builder",
            Source::Copy => "the game's own copy (the builder may not read the game: ptrace_scope)",
            Source::None => "none",
        }
    }
}

/// What the builder saw of a crash while the game waited for it.
#[derive(Clone, Debug, Default)]
pub struct Seen {
    /// The block's bytes.
    pub block: Vec<u8>,
    /// The game's mappings (Windows: its modules).
    pub maps: Vec<Map>,
    /// What was read of the game's memory: each a start and its bytes.
    pub memory: Vec<(u64, Vec<u8>)>,
    /// Windows: the host stack's frames, walked by dbghelp (Linux: walked by the record from [`Seen::memory`]).
    pub frames: Option<Vec<u64>>,
    /// Where the stacks came from.
    pub source: Source,
    /// When, seconds since 1970.
    pub when: i64,
    /// Windows: what became of the minidump (None: none asked).
    pub dump: Option<String>,
}

impl Seen {
    /// `n` bytes at `at`, when what was read holds them whole.
    #[must_use]
    pub fn read(&self, at: u64, n: usize) -> Option<&[u8]> {
        self.memory.iter().find_map(|(start, b)| {
            let off = usize::try_from(at.checked_sub(*start)?).ok()?;
            b.get(off..off.checked_add(n)?)
        })
    }

    /// A little-endian word at `at`.
    #[must_use]
    pub fn word(&self, at: u64) -> Option<u64> {
        self.read(at, 8).map(|b| u64::from_le_bytes(b.try_into().unwrap_or_default()))
    }

    /// What the game copied into its block, as read memory: the host stack from `sp`, the guest's from x31 (Linux).
    #[must_use]
    pub fn copies(block: &[u8]) -> Vec<(u64, Vec<u8>)> {
        let h = Head::parse(block);
        let mut out = Vec::new();
        if h.stack_bytes > 0 {
            out.push((h.sp, block[STACK_AT..STACK_AT + h.stack_bytes].to_vec()));
        }
        if h.guest_stack_bytes > 0 {
            out.push((
                h.guest_base.wrapping_add(h.guest[31]),
                block[GUEST_AT..GUEST_AT + h.guest_stack_bytes].to_vec(),
            ));
        }
        out
    }
}

/// How a run's block ended: read once the game has ended.
#[derive(Clone, Debug, Default)]
pub struct End {
    /// The head as the game left it.
    pub head: Head,
    /// The crash the builder read while the game waited (None: no crash handler ran).
    pub seen: Option<Seen>,
}

fn now() -> i64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs() as i64)
}

/// A run's block.
pub struct Block {
    view: *mut u8,
    #[cfg(unix)]
    fd: std::os::fd::OwnedFd,
    #[cfg(windows)]
    map: std::os::windows::io::OwnedHandle,
    #[cfg(windows)]
    go: std::os::windows::io::OwnedHandle,
    #[cfg(windows)]
    done: std::os::windows::io::OwnedHandle,
    seen: Arc<Mutex<Option<Seen>>>,
    #[cfg(windows)]
    watching: Mutex<Option<std::thread::JoinHandle<()>>>,
}

// SAFETY: the view is a shared mapping of SIZE bytes this value owns until it is dropped; it is only read and written
// with volatile accesses of whole bytes or words, as the other process does.
unsafe impl Send for Block {}
// SAFETY: as above.
unsafe impl Sync for Block {}

impl Block {
    /// The bytes as they are now.
    #[must_use]
    pub fn bytes(&self) -> Vec<u8> {
        // SAFETY: SIZE bytes mapped (see the Send impl); read byte by byte, the game may write meanwhile.
        (0..SIZE).map(|k| unsafe { std::ptr::read_volatile(self.view.add(k)) }).collect()
    }

    #[cfg(target_os = "linux")]
    fn mark_seen(&self) {
        // SAFETY: the `seen` word at offset 20, aligned, inside the mapping.
        unsafe { std::ptr::write_volatile(self.view.add(20).cast::<u32>(), 1) };
    }

    /// Once the game has ended: its head, and the crash read while it waited.
    #[must_use]
    pub fn end(&self) -> End {
        #[cfg(windows)]
        if let Some(t) = self.watching.lock().unwrap_or_else(PoisonError::into_inner).take() {
            let _ = t.join();
        }
        End { head: Head::parse(&self.bytes()), seen: self.seen.lock().unwrap_or_else(PoisonError::into_inner).take() }
    }
}

impl std::fmt::Debug for Block {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Block").finish_non_exhaustive()
    }
}

#[cfg(unix)]
#[allow(unsafe_code)]
impl Block {
    /// A new block: a memory file of [`SIZE`] bytes, mapped here.
    pub fn new() -> std::io::Result<Block> {
        use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
        // SAFETY: plain calls; the descriptor is owned below, the mapping unmapped in Drop.
        unsafe {
            let fd = libc::memfd_create(c"longshot-crash".as_ptr(), libc::MFD_CLOEXEC);
            if fd < 0 {
                return Err(std::io::Error::last_os_error());
            }
            let fd = OwnedFd::from_raw_fd(fd);
            if libc::ftruncate(fd.as_raw_fd(), SIZE as libc::off_t) != 0 {
                return Err(std::io::Error::last_os_error());
            }
            let view = libc::mmap(
                std::ptr::null_mut(),
                SIZE,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                fd.as_raw_fd(),
                0,
            );
            if view == libc::MAP_FAILED {
                return Err(std::io::Error::last_os_error());
            }
            Ok(Block { view: view.cast(), fd, seen: Arc::default() })
        }
    }

    /// `cmd` given [`ENV`], and the block's file open in the process it starts, and no other (as the channel's end:
    /// crate::channel::ChildEnd::prepare).
    pub fn prepare(&self, cmd: &mut std::process::Command) {
        use std::os::fd::AsRawFd;
        use std::os::unix::process::CommandExt;
        let fd = self.fd.as_raw_fd();
        cmd.env(ENV, fd.to_string());
        // SAFETY: only fcntl runs in the child between fork and exec, which is async-signal-safe.
        unsafe {
            cmd.pre_exec(move || {
                let flags = libc::fcntl(fd, libc::F_GETFD);
                if flags < 0 || libc::fcntl(fd, libc::F_SETFD, flags & !libc::FD_CLOEXEC) < 0 {
                    return Err(std::io::Error::last_os_error());
                }
                Ok(())
            });
        }
    }

    /// The game `pid` stopped (the builder's wait saw it): when its block holds a crash not read yet, the crash read
    /// ([`Seen`]) and kept for [`Block::end`]. Whether it was a crash's stop (the caller then lets the game go on);
    /// a stop of another kind (a terminal's job control) is left as it is.
    #[cfg(target_os = "linux")]
    pub fn stopped(&self, pid: u32) -> bool {
        let block = self.bytes();
        let h = Head::parse(&block);
        if !h.crashed || u32_at(&block, 20) != 0 {
            return false;
        }
        let seen = look(pid, block, &h);
        *self.seen.lock().unwrap_or_else(PoisonError::into_inner) = Some(seen);
        self.mark_seen();
        true
    }
}

#[cfg(unix)]
#[allow(unsafe_code)]
impl Drop for Block {
    fn drop(&mut self) {
        // SAFETY: the mapping made in new, unmapped once.
        unsafe { libc::munmap(self.view.cast(), SIZE) };
    }
}

/// `n` bytes of process `pid` at `at` read from outside, as many as could be (stopping at the first page that can't);
/// the error when none could.
#[cfg(target_os = "linux")]
#[allow(unsafe_code)]
pub fn read_process(pid: u32, at: u64, n: usize) -> std::io::Result<Vec<u8>> {
    let mut out = vec![0u8; n];
    let local = libc::iovec { iov_base: out.as_mut_ptr().cast(), iov_len: n };
    let remote = libc::iovec { iov_base: at as usize as *mut libc::c_void, iov_len: n };
    // SAFETY: one local buffer of n bytes owned here; the remote side is the other process's, checked by the kernel.
    let got = unsafe { libc::process_vm_readv(pid as libc::pid_t, &local, 1, &remote, 1, 0) };
    if got < 0 {
        return Err(std::io::Error::last_os_error());
    }
    out.truncate(got as usize);
    Ok(out)
}

/// The part of `[at, at + cap)` inside the mapping that holds `at` (none when no mapping does).
#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
fn within(maps: &[Map], at: u64, cap: usize) -> usize {
    maps.iter().find(|m| m.lo <= at && at < m.hi).map_or(0, |m| ((m.hi - at) as usize).min(cap))
}

#[cfg(target_os = "linux")]
fn look(pid: u32, block: Vec<u8>, h: &Head) -> Seen {
    let maps = std::fs::read_to_string(format!("/proc/{pid}/maps")).map(|t| parse_maps(&t)).unwrap_or_default();
    let mut memory = Vec::new();
    let mut refused = false;
    let guest_sp = h.guest_base.wrapping_add(h.guest[31]);
    let wanted = [(h.sp, READ_CAP), (guest_sp, if h.flags & F_GUEST != 0 { READ_CAP } else { 0 })];
    for (at, cap) in wanted {
        let n = within(&maps, at, cap);
        if n == 0 {
            continue;
        }
        match read_process(pid, at, n) {
            Ok(b) if !b.is_empty() => memory.push((at, b)),
            Ok(_) => {}
            Err(_) => refused = true,
        }
    }
    let source = if !memory.is_empty() {
        Source::Process
    } else if refused || maps.is_empty() {
        memory = Seen::copies(&block);
        if memory.is_empty() { Source::None } else { Source::Copy }
    } else {
        Source::None
    };
    Seen { block, maps, memory, frames: None, source, when: now(), dump: None }
}

#[cfg(windows)]
#[allow(unsafe_code)]
mod win {
    use super::*;
    use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle, RawHandle};
    use windows_sys::Win32::Foundation::{HANDLE, HANDLE_FLAG_INHERIT, INVALID_HANDLE_VALUE, SetHandleInformation};
    use windows_sys::Win32::System::Memory::{
        CreateFileMappingW, FILE_MAP_ALL_ACCESS, MEMORY_MAPPED_VIEW_ADDRESS, MapViewOfFile, PAGE_READWRITE,
        UnmapViewOfFile,
    };
    use windows_sys::Win32::System::Threading::{CreateEventW, SetEvent, WaitForMultipleObjects};

    fn owned(h: HANDLE) -> std::io::Result<OwnedHandle> {
        if h.is_null() || h == INVALID_HANDLE_VALUE {
            return Err(std::io::Error::last_os_error());
        }
        // SAFETY: a new handle, owned here.
        Ok(unsafe { OwnedHandle::from_raw_handle(h as RawHandle) })
    }

    impl Block {
        /// A new block: a mapping of [`SIZE`] bytes, mapped here, and the request and done events.
        pub fn new() -> std::io::Result<Block> {
            // SAFETY: plain calls; the handles are owned, the view unmapped in Drop.
            unsafe {
                let map = owned(CreateFileMappingW(
                    INVALID_HANDLE_VALUE,
                    std::ptr::null(),
                    PAGE_READWRITE,
                    0,
                    SIZE as u32,
                    std::ptr::null(),
                ))?;
                let go = owned(CreateEventW(std::ptr::null(), 0, 0, std::ptr::null()))?;
                let done = owned(CreateEventW(std::ptr::null(), 1, 0, std::ptr::null()))?;
                let view = MapViewOfFile(map.as_raw_handle() as HANDLE, FILE_MAP_ALL_ACCESS, 0, 0, SIZE);
                if view.Value.is_null() {
                    return Err(std::io::Error::last_os_error());
                }
                Ok(Block { view: view.Value.cast(), map, go, done, seen: Arc::default(), watching: Mutex::new(None) })
            }
        }

        /// The three handles made not inheritable again, once the game has started: no later child of the builder's
        /// gets them.
        pub fn uninherit(&self) {
            for h in self.handles() {
                // SAFETY: a handle this value owns.
                unsafe { SetHandleInformation(h as HANDLE, HANDLE_FLAG_INHERIT, 0) };
            }
        }

        /// The three handles the game is passed (the mapping, the request, done), in its handle list.
        #[must_use]
        pub fn handles(&self) -> [RawHandle; 3] {
            [self.map.as_raw_handle(), self.go.as_raw_handle(), self.done.as_raw_handle()]
        }

        /// [`ENV`]'s value.
        #[must_use]
        pub fn env_value(&self) -> String {
            self.handles().map(|h| format!("{:#x}", h as usize)).join(",")
        }

        /// `cmd` given [`ENV`], and the three handles inheritable until `self` is dropped (an unconfined start; the
        /// confined one passes them in its handle list).
        pub fn prepare(&self, cmd: &mut std::process::Command) {
            cmd.env(ENV, self.env_value());
            for h in self.handles() {
                // SAFETY: a handle this value owns, open for as long as it lives.
                unsafe { SetHandleInformation(h as HANDLE, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) };
            }
        }

        /// Waited for on a thread of its own until the game (`game`, its process `pid`; `game_dir` its game folder)
        /// ends: a request read ([`Seen`], kept for [`Block::end`]), the minidump taken when `minidump` and the crash
        /// is the exception filter's, then done set.
        pub fn watch(&self, game: OwnedHandle, pid: u32, minidump: bool, game_dir: std::path::PathBuf) {
            let go = self.go.try_clone();
            let done = self.done.try_clone();
            let (Ok(go), Ok(done)) = (go, done) else { return };
            let seen = self.seen.clone();
            let view = self.view as usize;
            let t = std::thread::Builder::new().name("game-crash".into()).spawn(move || {
                let waits = [go.as_raw_handle() as HANDLE, game.as_raw_handle() as HANDLE];
                // SAFETY: two open handles.
                if unsafe { WaitForMultipleObjects(2, waits.as_ptr(), 0, u32::MAX) } != 0 {
                    return; // (the game ended, or the wait failed: no crash)
                }
                // SAFETY: the block's view lives as long as the Block, which joins this thread in end() or Drop.
                let block: Vec<u8> =
                    (0..SIZE).map(|k| unsafe { std::ptr::read_volatile((view as *const u8).add(k)) }).collect();
                let mut s = look(&game, pid, block);
                let h = Head::parse(&s.block);
                if minidump && h.flags & F_FILTER != 0 && h.flags & F_CONTEXT != 0 {
                    s.dump = Some(crate::sandbox_windows::dump::take(&game, pid, h.tid, &s.block, &game_dir));
                }
                *seen.lock().unwrap_or_else(PoisonError::into_inner) = Some(s);
                // SAFETY: the `seen` word, inside the view; then an open event.
                unsafe {
                    std::ptr::write_volatile((view as *mut u8).add(20).cast::<u32>(), 1);
                    SetEvent(done.as_raw_handle() as HANDLE);
                }
            });
            *self.watching.lock().unwrap_or_else(PoisonError::into_inner) = t.ok();
        }
    }

    impl Drop for Block {
        fn drop(&mut self) {
            if let Some(t) = self.watching.lock().unwrap_or_else(PoisonError::into_inner).take() {
                let _ = t.join();
            }
            // SAFETY: the view made in new, unmapped once.
            unsafe { UnmapViewOfFile(MEMORY_MAPPED_VIEW_ADDRESS { Value: self.view.cast() }) };
        }
    }

    /// `n` bytes of `game` at `at`, a page at a time up to the first that can't be read.
    pub(super) fn read(game: &OwnedHandle, at: u64, n: usize) -> Vec<u8> {
        use windows_sys::Win32::System::Diagnostics::Debug::ReadProcessMemory;
        let mut out = vec![0u8; n];
        let mut got = 0usize;
        while got < n {
            // (an address the game wrote: wrapping past the top ends the read, never an overflow)
            let Some(from) = (at as usize).checked_add(got) else { break };
            let page = (4096 - (from & 4095)).min(n - got);
            let mut k = 0usize;
            // SAFETY: the game's process (all access), a buffer of the builder's with `page` bytes left at `got`.
            let ok = unsafe {
                ReadProcessMemory(
                    game.as_raw_handle() as HANDLE,
                    from as *const _,
                    out.as_mut_ptr().add(got).cast(),
                    page,
                    &mut k,
                )
            } != 0;
            if !ok || k != page {
                break;
            }
            got += page;
        }
        out.truncate(got);
        out
    }

    /// The game's modules: each a [`Map`] of its base, its end and its name.
    fn modules(game: &OwnedHandle) -> Vec<Map> {
        use windows_sys::Win32::Foundation::HMODULE;
        use windows_sys::Win32::System::ProcessStatus::{
            K32EnumProcessModulesEx, K32GetModuleBaseNameW, K32GetModuleInformation, LIST_MODULES_ALL, MODULEINFO,
        };
        let h = game.as_raw_handle() as HANDLE;
        let mut mods: Vec<HMODULE> = vec![std::ptr::null_mut(); 1024];
        let mut needed = 0u32;
        // SAFETY: a buffer of 1024 module handles, its size in bytes.
        let ok = unsafe {
            K32EnumProcessModulesEx(
                h,
                mods.as_mut_ptr(),
                (mods.len() * size_of::<HMODULE>()) as u32,
                &mut needed,
                LIST_MODULES_ALL,
            )
        } != 0;
        if !ok {
            return Vec::new();
        }
        mods.truncate((needed as usize / size_of::<HMODULE>()).min(1024));
        mods.into_iter()
            .filter_map(|m| {
                let mut info =
                    MODULEINFO { lpBaseOfDll: std::ptr::null_mut(), SizeOfImage: 0, EntryPoint: std::ptr::null_mut() };
                let mut name = [0u16; 260];
                // SAFETY: the module's handle as listed; buffers of the sizes given.
                let (ok, n) = unsafe {
                    (
                        K32GetModuleInformation(h, m, &mut info, size_of::<MODULEINFO>() as u32) != 0,
                        K32GetModuleBaseNameW(h, m, name.as_mut_ptr(), name.len() as u32) as usize,
                    )
                };
                let lo = info.lpBaseOfDll as u64;
                (ok && n > 0).then(|| Map {
                    lo,
                    hi: lo + u64::from(info.SizeOfImage),
                    offset: 0,
                    exec: true,
                    path: String::from_utf16_lossy(&name[..n]),
                })
            })
            .collect()
    }

    /// The host stack's frames, from the context the game copied, walked by dbghelp through the game's handle.
    #[cfg(feature = "xbox-console")]
    fn frames(_game: &OwnedHandle, _block: &[u8]) -> Vec<u64> {
        Vec::new()
    }

    #[cfg(not(feature = "xbox-console"))]
    fn frames(game: &OwnedHandle, block: &[u8]) -> Vec<u64> {
        use windows_sys::Win32::System::Diagnostics::Debug::{
            ADDRESS64, AddrModeFlat, CONTEXT, STACKFRAME64, SYMOPT_DEFERRED_LOADS, SYMOPT_NO_PROMPTS, StackWalk64,
            SymCleanup, SymFunctionTableAccess64, SymGetModuleBase64, SymInitialize, SymSetOptions,
        };
        // SAFETY: CONTEXT is plain data, align(16): a boxed zeroed one filled from the block's copy.
        let mut ctx: Box<CONTEXT> = Box::new(unsafe { std::mem::zeroed() });
        let n = size_of::<CONTEXT>().min(block.len().saturating_sub(CONTEXT_AT));
        // SAFETY: n bytes, within both.
        unsafe {
            std::ptr::copy_nonoverlapping(block[CONTEXT_AT..].as_ptr(), std::ptr::addr_of_mut!(*ctx).cast::<u8>(), n)
        };
        let h = game.as_raw_handle() as HANDLE;
        let mut out = Vec::new();
        // SAFETY: plain calls on the game's handle; the structures live across them.
        unsafe {
            SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_NO_PROMPTS);
            if SymInitialize(h, c"".as_ptr().cast(), 1) == 0 {
                return vec![ctx.Rip];
            }
            // (no handle of the crashing thread: the walk starts from the context the game copied, so x64's StackWalk64
            // needs none, and the builder opens nothing by an id the game wrote)
            let thread: HANDLE = std::ptr::null_mut();
            let flat = |a: u64| ADDRESS64 { Offset: a, Segment: 0, Mode: AddrModeFlat };
            let mut frame: STACKFRAME64 = std::mem::zeroed();
            frame.AddrPC = flat(ctx.Rip);
            frame.AddrFrame = flat(ctx.Rbp);
            frame.AddrStack = flat(ctx.Rsp);
            for _ in 0..32 {
                let ok = StackWalk64(
                    0x8664, // (IMAGE_FILE_MACHINE_AMD64)
                    h,
                    thread,
                    &mut frame,
                    std::ptr::addr_of_mut!(*ctx).cast(),
                    None,
                    Some(SymFunctionTableAccess64),
                    Some(SymGetModuleBase64),
                    None,
                ) != 0;
                if !ok || frame.AddrPC.Offset == 0 {
                    break;
                }
                out.push(frame.AddrPC.Offset);
            }
            SymCleanup(h);
        }
        if out.is_empty() {
            out.push(ctx.Rip);
        }
        out
    }

    pub(super) fn look(game: &OwnedHandle, pid: u32, block: Vec<u8>) -> Seen {
        let _ = pid;
        let h = Head::parse(&block);
        let maps = modules(game);
        let frames = (h.flags & F_CONTEXT != 0).then(|| frames(game, &block));
        let mut memory = Vec::new();
        if h.flags & F_GUEST != 0 {
            let at = h.guest_base.wrapping_add(h.guest[31]);
            let b = read(game, at, READ_CAP);
            if !b.is_empty() {
                memory.push((at, b));
            }
        }
        let source = if frames.is_some() || !memory.is_empty() { Source::Process } else { Source::None };
        Seen { block, maps, memory, frames, source, when: now(), dump: None }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn block_of(f: impl FnOnce(&mut Vec<u8>)) -> Vec<u8> {
        let mut b = vec![0u8; SIZE];
        b[..8].copy_from_slice(b"LSCRASH1");
        f(&mut b);
        b
    }

    #[test]
    fn a_block_never_mapped_reads_as_none() {
        assert!(!Head::parse(&[0u8; SIZE]).mapped);
        assert!(!Head::parse(b"LSCRASH1").mapped, "too short");
    }

    #[test]
    fn the_head_is_read_at_the_c_offsets() {
        let b = block_of(|b| {
            b[8] = 1;
            b[16] = 2;
            b[24] = 3;
            b[40..44].copy_from_slice(&77u32.to_le_bytes());
            b[48..56].copy_from_slice(&0x1234u64.to_le_bytes());
            b[96 + 31 * 8..96 + 32 * 8].copy_from_slice(&0x40u64.to_le_bytes());
            b[392..398].copy_from_slice(b"v1.2.3");
            b[520..524].copy_from_slice(b"Main");
            b[568..572].copy_from_slice(&99_999u32.to_le_bytes());
        });
        let h = Head::parse(&b);
        assert!(h.mapped && h.ended && h.crashed && !h.quit);
        assert_eq!((h.reason, h.tid, h.pc, h.guest[31]), (3, 77, 0x1234, 0x40));
        assert_eq!((h.version.as_str(), h.thread.as_str()), ("v1.2.3", "Main"));
        assert_eq!(h.stack_bytes, STACK_CAP, "a count past the copy's room is cut to it");
    }

    #[test]
    fn maps_lines_parse_and_what_was_read_is_found() {
        let m = parse_maps(
            "55d0a000-55d0b000 r--p 00000000 08:01 42 /usr/bin/game\n\
             55d0b000-55d0f000 r-xp 00001000 08:01 42 /usr/bin/game\n\
             7ffd0000-7ffd2000 rw-p 00000000 00:00 0 [stack]\nnonsense\n",
        );
        assert_eq!(m.len(), 3);
        assert!(m[1].exec && m[1].offset == 0x1000 && m[1].path == "/usr/bin/game");
        assert_eq!(within(&m, 0x7ffd1000, READ_CAP), 0x1000);
        let s = Seen { memory: vec![(0x100, (0u8..32).collect())], ..Seen::default() };
        assert_eq!(s.read(0x108, 2), Some(&[8u8, 9][..]));
        assert_eq!(s.read(0x11f, 2), None, "not whole");
        assert_eq!(s.word(0x100), Some(u64::from_le_bytes([0, 1, 2, 3, 4, 5, 6, 7])));
    }

    #[test]
    fn the_games_copies_read_as_memory_at_their_stacks() {
        let b = block_of(|b| {
            b[56..64].copy_from_slice(&0x7000u64.to_le_bytes());
            b[80..88].copy_from_slice(&0x1_0000_0000u64.to_le_bytes());
            b[96 + 31 * 8..96 + 32 * 8].copy_from_slice(&0x800u64.to_le_bytes());
            b[568..572].copy_from_slice(&16u32.to_le_bytes());
            b[572..576].copy_from_slice(&8u32.to_le_bytes());
            b[STACK_AT] = 0xaa;
            b[GUEST_AT] = 0xbb;
        });
        let c = Seen::copies(&b);
        assert_eq!(c[0].0, 0x7000);
        assert_eq!((c[0].1.len(), c[0].1[0]), (16, 0xaa));
        assert_eq!((c[1].0, c[1].1.len(), c[1].1[0]), (0x1_0000_0800, 8, 0xbb));
    }

    /// The game's stop seen by the builder's wait: a child that fills its block as the game does and stops itself is
    /// read from outside, and goes on once let (host/hos_crash_record.c's own code: tests/test_crash_record.py builds
    /// the real one).
    #[cfg(target_os = "linux")]
    #[test]
    #[allow(unsafe_code)]
    fn a_stopped_child_is_read_from_outside() {
        let block = Block::new().unwrap();
        let secret = 0x5eed_u64;
        // SAFETY: fork in a test: the child only writes into the shared mapping and stops, then exits.
        let pid = unsafe { libc::fork() };
        assert!(pid >= 0);
        if pid == 0 {
            // SAFETY: the child's own copy of the mapping (MAP_SHARED: the parent sees it); then it stops and exits.
            unsafe {
                let words = [secret, 0, 0, 0];
                let v = block.view;
                let sp = words.as_ptr() as u64;
                std::ptr::copy_nonoverlapping(b"LSCRASH1".as_ptr(), v, 8);
                std::ptr::write_volatile(v.add(56).cast::<u64>(), sp);
                std::ptr::write_volatile(v.add(16).cast::<u32>(), 2);
                libc::raise(libc::SIGSTOP);
                libc::_exit(if std::ptr::read_volatile(v.add(20).cast::<u32>()) == 1 { 0 } else { 9 });
            }
        }
        let mut status = 0;
        // SAFETY: our child.
        unsafe { libc::waitpid(pid, &mut status, libc::WUNTRACED) };
        assert!(libc::WIFSTOPPED(status));
        assert!(block.stopped(pid as u32));
        assert!(!block.stopped(pid as u32), "read once");
        // SAFETY: our child, let go, then reaped.
        unsafe {
            libc::kill(pid, libc::SIGCONT);
            libc::waitpid(pid, &mut status, 0);
        }
        assert!(libc::WIFEXITED(status) && libc::WEXITSTATUS(status) == 0, "the child saw the block read");
        let end = block.end();
        let seen = end.seen.expect("read");
        assert!(end.head.crashed);
        assert_eq!(
            seen.source,
            Source::Process,
            "ptrace_scope here: {:?}",
            std::fs::read_to_string("/proc/sys/kernel/yama/ptrace_scope")
        );
        assert_eq!(seen.word(Head::parse(&seen.block).sp), Some(secret));
        assert!(!seen.maps.is_empty());
    }
}
