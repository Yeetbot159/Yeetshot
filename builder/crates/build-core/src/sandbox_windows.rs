//! The game's sandbox on Windows (docs/dev/reference/sandbox.md#windows): the builder starts the game in the
//! `Longshot.Game` AppContainer itself and serves it what the container keeps it from. There is no broker process.
//! host/sandbox_windows.c is the game's side.
//!
//! - **The plan first**: worked out by the builder from the game's command, its environment and its file of
//!   switches ([`plan`]: the rules; `gather`: what they are made from, found as the game would find it, the files the
//!   game writes at the top of folders made first). No run of the game's program comes before the game's own.
//! - **The roots**: the player's folders and files the plan names (`@@plan root`) opened by the builder
//!   ([`crate::files_windows::Service`]), no ACL changed on them.
//! - **The grants**: the ACLs the plan keeps (the program's `bin\`, the drivers' caches, DLSS's) granted to the container's SID ([`grant`]); each one added is written to the record,
//!   `%LOCALAPPDATA%\Longshot\sandbox\sandbox_grants.txt` ([`Record`]), and an older start's grant the plan no longer
//!   keeps as an ACL (the builder serves it now) taken back. `longshot-builder sandbox-revoke` takes every recorded one
//!   back ([`revoke_all`]).
//! - **The game**: `CreateProcessW` with `STARTUPINFOEX`: `PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES` (the
//!   container's SID, no capability: no network) and a handle list of exactly its standard handles (`NUL` and two
//!   pipes the builder relays to its own stdout and stderr, never a console's: a caller's console handles are what
//!   made Windows end a confined game with 0xc0000142), the builder's channel, the game ends of two message-mode
//!   pipe pairs (builder_link's slots.rs `PADS_SLOT`, `FILES_SLOT`: the pads', the files'; `LONGSHOT_BUILDER_PIPES`)
//!   and the `.nup` the builder opened. Suspended, put in the builder's kill-on-close job, the pipes served (`serve`:
//!   the files by [`crate::files_windows`], the pads by [`crate::pads`], SDL3 in the builder), then let go. A pads or
//!   files connection that dropped is made again by the channel's `reconnect` ([`reconnect`]). One that Windows could
//!   not load (a loader status) is started once more with the legacy extension points off.
//!
//! HOS_SANDBOX=0 (the builder's environment or the command's) and `--prepare-shaders` start the game as before,
//! unconfined. The plan's rules, the record's and the path form are host/sandbox_win_plan.h's, ported one for one
//! (the C keeps the path form alone, for the game's file layer).

#[cfg(windows)]
mod gather;
pub mod plan;

use crate::files_rules::Access;

/// The AppContainer's name (its profile is made once, its SID derived from the name after).
pub const CONTAINER: &str = "Longshot.Game";

/// The ProgramData folder as the builder's Windows gives it, for the confined game (host/sandbox_win_plan.h
/// `SBXW_PROGRAMDATA_ENV`): the file layer answers `SHGetKnownFolderPath(FOLDERID_ProgramData)` with it where Windows
/// refuses that to the container. NVIDIA's NGX asks it before anything else, and gives up when refused (#3085).
pub const PROGRAM_DATA_ENV: &str = "LONGSHOT_SANDBOX_PROGRAMDATA";

/// Where the confined game is told the player's own `%LOCALAPPDATA%\\Longshot\\ngx` (their DLSS files, which the plan
/// grants): Windows gives a process in an AppContainer the container's own `LOCALAPPDATA` (gpu/vk/vk_dlss.cpp
/// `runtime_dirs`).
pub const NGX_ENV: &str = "LONGSHOT_SANDBOX_NGX";

/// The value of [`NGX_ENV`] for the player's `LOCALAPPDATA`, in the plan's form; none for a folder the plan would not take.
pub fn ngx_value(local_appdata: Option<&str>) -> Option<String> {
    path_norm(&format!("{}\\Longshot\\ngx", local_appdata.filter(|l| !l.is_empty())?))
}

/// The value of [`PROGRAM_DATA_ENV`] for a folder Windows named: a drive's whole path in the plan's form ([`path_norm`]),
/// else none, and the game keeps Windows' answer.
pub fn program_data_value(folder: Option<&str>) -> Option<String> {
    path_norm(folder?)
}

/// The most bytes of lines the game logs of the builder's note, each with its newline (host/sandbox_win_plan.h
/// `SBXW_NOTE_MAX`).
const NOTE_MAX: usize = 6144;

/// The builder's lines as the game's hello carries them: as said when they all fit in [`NOTE_MAX`]. When they do not, the
/// warnings and what was not granted or served go first, the others after them, each that fits, with a last line saying
/// how many were left out (a grant missing from a cut log is not one the builder did not make).
#[cfg_attr(not(windows), allow(dead_code))]
fn note_lines(said: &[String]) -> Vec<String> {
    if said.iter().map(|l| l.len() + 1).sum::<usize>() <= NOTE_MAX {
        return said.to_vec();
    }
    let cut = |left: usize| {
        format!("sandbox: {left} more lines not logged (the builder's lines are cut at {NOTE_MAX} bytes)")
    };
    // (room kept for the last line, as long as it is at most)
    let room = NOTE_MAX - (cut(said.len()).len() + 1);
    let first = |l: &str| ["sandbox: WARNING", "sandbox: not "].iter().any(|s| l.starts_with(s));
    let (kept, rest): (Vec<&String>, Vec<&String>) = said.iter().partition(|l| first(l));
    let (mut note, mut n) = (Vec::new(), 0);
    for line in kept.into_iter().chain(rest) {
        if n + line.len() + 1 > room {
            continue; // (too long for what is left: a shorter one after it may fit)
        }
        n += line.len() + 1;
        note.push(line.clone());
    }
    note.push(cut(said.len() - note.len()));
    note
}

/// The record's first line (host/sandbox_win_plan.h `SBXW_RECORD_HEAD`).
const RECORD_HEAD: &str = "# longshot sandbox grants 2\n";
/// The most grants a record holds (`SBXW_RECORD_MAX`).
const RECORD_MAX: usize = 48 * 4;
/// A path's longest (`SBXW_PATH_MAX`, with its NUL).
const PATH_MAX: usize = 1024;

/// A grant's ACE (a root's kind, [`crate::files_rules::Access`], as an ACL).
impl Access {
    /// The ACE's access mask.
    pub fn mask(self) -> u32 {
        match self {
            Self::Read => 0x1200a9,
            Self::Write => 0x1301bf,
            Self::FileWrite => 0x12019f,
            // (read and run: a file root's ACE is a program file's, the exe or a DLL the loader maps)
            Self::FileRead => 0x1200a9,
        }
    }
    /// The ACE's inheritance: a folder's to all below it, a file's none.
    pub fn inherit(self) -> u32 {
        if self.is_file() { 0 } else { 0x3 }
    }
}

/// `p` in the plan's form: a drive's whole path, `\` separators, one each, no trailing one but a
/// root's, the drive letter upper case, no `.` or `..` part, no part ending in a dot or a space. `None` otherwise.
pub fn path_norm(p: &str) -> Option<String> {
    let p = p.strip_prefix(r"\\?\").or_else(|| p.strip_prefix("//?/")).unwrap_or(p);
    let b = p.as_bytes();
    if b.len() < 3
        || b.len() >= PATH_MAX
        || !b[0].is_ascii_alphabetic()
        || b[1] != b':'
        || !matches!(b[2], b'\\' | b'/')
    {
        return None;
    }
    let mut out = String::with_capacity(p.len());
    for (i, c) in p.chars().enumerate() {
        let c = if c == '/' { '\\' } else { c };
        if (c as u32) < 0x20 || matches!(c, '"' | '<' | '>' | '|' | '*' | '?') || (c == ':' && i != 1) {
            return None;
        }
        if c == '\\' && out.ends_with('\\') {
            continue;
        }
        out.push(c);
    }
    out.replace_range(0..1, &out[0..1].to_ascii_uppercase());
    while out.len() > 3 && out.ends_with('\\') {
        out.pop();
    }
    for part in out[3..].split('\\') {
        if part == "." || part == ".." || part.ends_with('.') || part.ends_with(' ') {
            return None;
        }
    }
    Some(out)
}

/// Whether (normalised) `a` is `b` or lies under it, ASCII letters alone folded. NTFS folds other letters too, so a
/// name differing from `b` in a non-ASCII letter's case is not under it: that fails closed, a refusal and never a wider
/// grant ([`crate::files_rules::windows::under`], docs/dev/reference/sandbox.md, "Windows").
pub fn under(a: &str, b: &str) -> bool {
    let (a, b) = (a.as_bytes(), b.as_bytes());
    if a.len() < b.len() || !a[..b.len()].eq_ignore_ascii_case(b) {
        return false;
    }
    a.len() == b.len() || a[b.len()] == b'\\' || (b.len() == 3 && b[2] == b'\\')
}

/// Whether two normalised paths are one.
pub fn same(a: &str, b: &str) -> bool {
    under(a, b) && under(b, a)
}

/// The record of the grants the builder added (host/sandbox_win_plan.h "the record of the grants").
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Record {
    /// Each grant, in order.
    pub grants: Vec<(Access, String)>,
}

impl Record {
    /// `text` as a record: `None` when any line is not one, a path is not in the plan's form,
    /// or there are more than the record holds.
    pub fn read(text: &str) -> Option<Self> {
        let body = text.strip_prefix(RECORD_HEAD)?;
        if body.contains('\0') || (!body.is_empty() && !body.ends_with('\n')) {
            return None;
        }
        let mut grants = Vec::new();
        for line in body.split_terminator('\n') {
            let rest = line.strip_prefix("grant\t")?;
            let (name, path) = rest.split_once('\t')?;
            if line.ends_with('\r') || path.contains('\t') || grants.len() >= RECORD_MAX {
                return None;
            }
            let access = Access::of(name)?;
            if path_norm(path).as_deref() != Some(path) || path.len() <= 3 {
                return None;
            }
            grants.push((access, path.to_owned()));
        }
        Some(Self { grants })
    }
    /// The record's text.
    pub fn write(&self) -> String {
        let mut out = RECORD_HEAD.to_owned();
        for (a, p) in &self.grants {
            out.push_str(&format!("grant\t{}\t{p}\n", a.name()));
        }
        out
    }
    /// The grants at or above a folder of `never` dropped: how many were.
    pub fn keep(&mut self, never: &[String]) -> usize {
        let before = self.grants.len();
        self.grants.retain(|(_, p)| !above_any(p, never));
        before - self.grants.len()
    }
}

/// Whether `path` is at or above a folder of `never`.
fn above_any(path: &str, never: &[String]) -> bool {
    never.iter().filter_map(|n| path_norm(n)).any(|n| under(&n, path))
}

/// The plan the builder acts on (once host/sandbox_windows.c's `@@plan` lines): made by `gather` from [`plan::plan`].
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Plan {
    /// Lines for the game's log (`say`).
    pub said: Vec<String>,
    /// The ACLs to grant: access, whether the folder is made first, the path (`grant`).
    pub grants: Vec<(Access, bool, String)>,
    /// The player's folders and files the builder serves, no ACL changed: access, path, why (`root`).
    pub roots: Vec<(Access, String, String)>,
    /// The player's `.nup` (`nup`).
    pub nup: Option<String>,
    /// What the confined game must read (`needs`, paths joined by `|`; said in `hello`, crate::channel::Start).
    pub needs: Option<String>,
    /// TMP and TEMP (`temp`).
    pub temp: Option<String>,
    /// The record's file (`record`).
    pub record: Option<String>,
    /// Why the game cannot be confined (`fail`).
    pub fail: Option<String>,
    /// The ACL grants a refusal of which is said, never the start's end: an implicit Vulkan layer's library
    /// (crate::addons), which the game runs without.
    pub optional: Vec<String>,
}

/// The record's file and its folder, `%LOCALAPPDATA%\Longshot\sandbox`, for `local_appdata`.
pub fn record_path_in(local_appdata: Option<&str>) -> Option<(String, String)> {
    record_under(local_appdata?, "Longshot\\sandbox")
}

/// The record's file and its folder for this start: a portable launcher's `sandbox\` in its data folder `portable`
/// (crate::portable), else [`record_path_in`] (a portable folder with no drive's whole path, on a share say, too).
pub fn record_path_for(portable: Option<&str>, local_appdata: Option<&str>) -> Option<(String, String)> {
    portable.and_then(|data| record_under(data, "sandbox")).or_else(|| record_path_in(local_appdata))
}

fn record_under(base: &str, tail: &str) -> Option<(String, String)> {
    let base = path_norm(Some(base).filter(|b| !b.is_empty())?)?;
    let dir = path_norm(&format!("{}{}{tail}", base, if base.ends_with('\\') { "" } else { "\\" }))?;
    Some((format!("{dir}\\sandbox_grants.txt"), dir))
}

/// The child-process policy the confined game is started with (`PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY`):
/// `PROCESS_CREATION_CHILD_PROCESS_RESTRICTED`, it starts no process (a restart, a browser's open, a performance
/// summary's send are the builder's, over the channel); none for an unconfined start.
pub fn child_policy(confined: bool) -> Option<u32> {
    confined.then_some(0x1)
}

/// The most bytes a crash dump of the builder's writes (the game chooses what is dumped): dbghelp's writes come through
/// the builder ([`dump_write_fits`]), and the first that would pass this stops the dump, which is then deleted.
pub const DUMP_MAX: u64 = 64 << 20;

/// Whether a dump's write of `bytes` at `offset` stays within [`DUMP_MAX`].
#[must_use]
pub fn dump_write_fits(offset: u64, bytes: u32) -> bool {
    offset.checked_add(u64::from(bytes)).is_some_and(|end| end <= DUMP_MAX)
}

/// Whether an exception code is a crash's (its severity bits an error's, `0xC...`): the builder dumps the game only
/// for one, never for a breakpoint, a debug print or a code the game made up below them.
pub fn dump_is_crash(code: u32) -> bool {
    code >> 30 == 3
}

/// The builder's own folder for a run's crash dump (the record's `dumps\`: never granted, nor anything at, above or
/// under it, [`plan::Grants::add`]), whence it is copied into `bug-reports\local-only\` after the run.
pub fn dump_dir_in(portable: Option<&str>, local_appdata: Option<&str>) -> Option<String> {
    record_path_for(portable, local_appdata).map(|(_, d)| format!("{d}\\dumps"))
}

/// What a grant that failed does to the start.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GrantFailed {
    /// Said and left: a file written in place (that setting is not kept), or a file or folder that is not there.
    Say,
    /// A drive with no ACLs (FAT32, exFAT: ERROR_NOT_SUPPORTED): skipped, the drive noted as not protected from mods,
    /// and the confined game probes that it can read what it needs.
    NoAcls,
    /// Any other's (a folder's, a program file's): the confined start ends (the game would not run, or not save).
    Fail,
}

/// What a grant of `access` that failed with `err` does, its path `there` or not.
pub fn grant_failed(access: Access, there: bool, err: u32) -> GrantFailed {
    if err == 50 {
        GrantFailed::NoAcls
    } else if access == Access::FileWrite || !there {
        GrantFailed::Say
    } else {
        GrantFailed::Fail
    }
}

/// Whether `code` is the loader's: Windows ended the process before it ran (a DLL it starts with did not load).
pub fn loader_status(code: u32) -> Option<&'static str> {
    Some(match code {
        0xC000_0142 => "a DLL's initialisation failed",
        0xC000_0135 => "a DLL was not found",
        0xC000_0139 => "a DLL lacks a function the game needs",
        0xC000_0022 => "access was denied",
        0xC000_007B => "a DLL is not of this PC's kind",
        0xC000_0428 => "Windows refused a DLL's signature",
        _ => return None,
    })
}

/// A command-line argument quoted as the C runtime reads it back (std's rule).
pub fn quote_arg(arg: &str, out: &mut String) {
    if !out.is_empty() {
        out.push(' ');
    }
    if !arg.is_empty() && !arg.contains([' ', '\t', '\n', '\x0b', '"']) {
        out.push_str(arg);
        return;
    }
    out.push('"');
    let mut backslashes = 0;
    for c in arg.chars() {
        if c == '\\' {
            backslashes += 1;
            continue;
        }
        if c == '"' {
            out.extend(std::iter::repeat_n('\\', backslashes * 2 + 1));
        } else {
            out.extend(std::iter::repeat_n('\\', backslashes));
        }
        backslashes = 0;
        out.push(c);
    }
    out.extend(std::iter::repeat_n('\\', backslashes * 2));
    out.push('"');
}

/// Whether the command starts the game confined: HOS_SANDBOX on or strict (the command's, else the builder's; off by
/// default) and not the builder's preparation (`--prepare-shaders`, which runs no game).
pub fn wanted(cmd: &std::process::Command) -> bool {
    let given =
        cmd.get_envs().find(|(k, _)| k.eq_ignore_ascii_case("HOS_SANDBOX")).map(|(_, v)| v.map(|v| v.to_owned()));
    let value = match given {
        Some(v) => v,
        None => std::env::var_os("HOS_SANDBOX"),
    };
    let on = value.is_some_and(|v| {
        let v = v.to_string_lossy().to_ascii_lowercase();
        matches!(v.as_str(), "1" | "on" | "true" | "yes" | "strict")
    });
    // (the preparation only as the first argument, as build_driver::shaders starts it and host/hos_main.c takes it)
    on && cmd.get_args().next().is_none_or(|a| a != "--prepare-shaders")
}

#[cfg(windows)]
pub(crate) use os::dump;
#[cfg(windows)]
pub use os::{MessageEnd, UnconfinedPipes, message_pair, pipe_pair, pipes_unconfined, revoke_all, run};

/// The game's `reconnect` of a pads or files connection that dropped (the channel's op, build_driver::channel): the new
/// end's handle value in the game.
#[cfg(windows)]
pub fn reconnect(slot: &str) -> Result<u64, String> {
    os::serve::reconnect(slot)
}

#[cfg(windows)]
#[allow(unsafe_code)]
mod os {
    #[cfg(not(feature = "xbox-console"))]
    use super::CONTAINER;
    use super::{
        Access, GrantFailed, Record, above_any, grant_failed, loader_status, note_lines, path_norm, quote_arg, same,
    };
    use std::ffi::OsString;
    use std::io::{Read, Write};
    use std::os::windows::ffi::OsStrExt;
    use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle, RawHandle};
    #[cfg(not(feature = "xbox-console"))]
    use windows_sys::Win32::Foundation::ERROR_ALREADY_EXISTS;
    use windows_sys::Win32::Foundation::{
        ERROR_BROKEN_PIPE, ERROR_FILE_NOT_FOUND, ERROR_IO_PENDING, ERROR_NOT_SUPPORTED, ERROR_PATH_NOT_FOUND,
        ERROR_SUCCESS, HANDLE, HANDLE_FLAG_INHERIT, HLOCAL, INVALID_HANDLE_VALUE, LocalFree, SetHandleInformation,
    };
    use windows_sys::Win32::Security::Authorization::{
        ConvertStringSecurityDescriptorToSecurityDescriptorW, EXPLICIT_ACCESS_W, GRANT_ACCESS, GetSecurityInfo,
        REVOKE_ACCESS, SDDL_REVISION_1, SE_FILE_OBJECT, SetEntriesInAclW, SetNamedSecurityInfoW, TRUSTEE_IS_SID,
        TRUSTEE_IS_WELL_KNOWN_GROUP,
    };
    #[cfg(not(feature = "xbox-console"))]
    use windows_sys::Win32::Security::Isolation::{
        CreateAppContainerProfile, DeleteAppContainerProfile, DeriveAppContainerSidFromAppContainerName,
    };
    use windows_sys::Win32::Security::{
        ACCESS_ALLOWED_ACE, ACL, DACL_SECURITY_INFORMATION, EqualSid, FreeSid, GetAce, INHERITED_ACE,
        PSECURITY_DESCRIPTOR, PSID, SECURITY_ATTRIBUTES, SECURITY_CAPABILITIES,
    };
    use windows_sys::Win32::Storage::FileSystem::{
        CreateFileW, FILE_FLAG_FIRST_PIPE_INSTANCE, FILE_FLAG_OVERLAPPED, FILE_SHARE_READ, FILE_SHARE_WRITE,
        GetVolumeInformationW, GetVolumePathNameW, OPEN_EXISTING, PIPE_ACCESS_DUPLEX, ReadFile,
        SECURITY_IDENTIFICATION, SECURITY_SQOS_PRESENT, WriteFile,
    };
    use windows_sys::Win32::System::IO::{GetOverlappedResult, OVERLAPPED};
    use windows_sys::Win32::System::Pipes::{
        ConnectNamedPipe, CreateNamedPipeW, GetNamedPipeClientProcessId, PIPE_READMODE_MESSAGE,
        PIPE_REJECT_REMOTE_CLIENTS, PIPE_TYPE_MESSAGE, PIPE_WAIT, SetNamedPipeHandleState,
    };
    use windows_sys::Win32::System::Threading::{
        CREATE_NO_WINDOW, CREATE_SUSPENDED, CREATE_UNICODE_ENVIRONMENT, CreateEventW, CreateProcessW,
        DeleteProcThreadAttributeList, EXTENDED_STARTUPINFO_PRESENT, GetCurrentProcessId, GetExitCodeProcess, INFINITE,
        InitializeProcThreadAttributeList, LPPROC_THREAD_ATTRIBUTE_LIST, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, PROCESS_INFORMATION,
        ResumeThread, STARTF_USESTDHANDLES, STARTUPINFOEXW, WaitForSingleObject,
    };

    /// winnt.h's ACCESS_ALLOWED_ACE_TYPE and FILE_PERSISTENT_ACLS (windows-sys keeps them in SystemServices).
    const ACCESS_ALLOWED_ACE_TYPE: u32 = 0;
    const FILE_PERSISTENT_ACLS: u32 = 8;
    /// PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON.
    const EXTENSION_POINT_DISABLE: u64 = 1 << 32;
    /// A builder's pipe's buffers.
    const PIPE_BYTES: u32 = 64 << 10;
    /// The builder's pipes to the game (builder_link's slots.rs `SLOTS`).
    const SLOTS: usize = 2;

    fn wide(s: impl AsRef<std::ffi::OsStr>) -> Vec<u16> {
        s.as_ref().encode_wide().chain([0]).collect()
    }

    /// The ProgramData folder, as Windows names it to the builder (outside the container): `None` when it does not.
    fn program_data() -> Option<String> {
        use windows_sys::Win32::System::Com::CoTaskMemFree;
        use windows_sys::Win32::UI::Shell::{FOLDERID_ProgramData, KF_FLAG_DEFAULT, SHGetKnownFolderPath};
        let mut p: windows_sys::core::PWSTR = std::ptr::null_mut();
        // SAFETY: FOLDERID_ProgramData is a static GUID; p is Windows' string, read up to its NUL and freed once.
        unsafe {
            let hr = SHGetKnownFolderPath(&FOLDERID_ProgramData, KF_FLAG_DEFAULT as u32, std::ptr::null_mut(), &mut p);
            let out = (hr >= 0 && !p.is_null()).then(|| {
                let n = (0..).take_while(|&i| *p.add(i) != 0).count();
                String::from_utf16(std::slice::from_raw_parts(p, n)).ok()
            });
            CoTaskMemFree(p.cast());
            out.flatten()
        }
    }

    /// The container's SID, its profile made the first time.
    struct Sid(PSID);
    impl Drop for Sid {
        fn drop(&mut self) {
            // SAFETY: a SID userenv gave, freed once.
            unsafe { FreeSid(self.0) };
        }
    }

    #[cfg(feature = "xbox-console")]
    fn container_sid(_make: bool) -> Result<Sid, String> {
        Err("AppContainer sandbox profiles are unavailable on Xbox Dev Mode".into())
    }

    #[cfg(not(feature = "xbox-console"))]
    fn container_sid(make: bool) -> Result<Sid, String> {
        let name = wide(CONTAINER);
        let mut sid: PSID = std::ptr::null_mut();
        if make {
            let (display, about) = (wide("Longshot"), wide("Longshot's game, confined"));
            // SAFETY: NUL-ended names living across the call; no capability; the SID is owned below.
            let hr = unsafe {
                CreateAppContainerProfile(
                    name.as_ptr(),
                    display.as_ptr(),
                    about.as_ptr(),
                    std::ptr::null(),
                    0,
                    &mut sid,
                )
            };
            if hr >= 0 {
                return Ok(Sid(sid));
            }
            if hr != (0x8007_0000u32 | ERROR_ALREADY_EXISTS) as i32 {
                return Err(format!("the AppContainer's profile could not be made (0x{:08x})", hr as u32));
            }
        }
        // SAFETY: as above.
        let hr = unsafe { DeriveAppContainerSidFromAppContainerName(name.as_ptr(), &mut sid) };
        if hr < 0 {
            return Err("the AppContainer's SID could not be had".into());
        }
        Ok(Sid(sid))
    }

    fn on_acl_drive(w: &[u16]) -> bool {
        let mut root = [0u16; 261];
        let mut flags = 0u32;
        // SAFETY: NUL-ended path; buffers of the sizes given.
        unsafe {
            GetVolumePathNameW(w.as_ptr(), root.as_mut_ptr(), 260) != 0
                && GetVolumeInformationW(
                    root.as_ptr(),
                    std::ptr::null_mut(),
                    0,
                    std::ptr::null_mut(),
                    std::ptr::null_mut(),
                    &mut flags,
                    std::ptr::null_mut(),
                    0,
                ) != 0
                && flags & FILE_PERSISTENT_ACLS != 0
        }
    }

    /// The container's own ACEs on `path` (not inherited): whether one gives at least `want` (mask, inheritance),
    /// and whether there is any. `Err` the system's error.
    fn aces(
        h: &OwnedHandle,
        sid: &Sid,
        want: Option<Access>,
        inherited_too: bool,
        edit: impl FnOnce(*mut ACL) -> u32,
    ) -> Result<(bool, bool), u32> {
        let mut dacl: *mut ACL = std::ptr::null_mut();
        let mut sd: PSECURITY_DESCRIPTOR = std::ptr::null_mut();
        // SAFETY: NUL-ended path; the descriptor is freed below, the DACL lives in it.
        let r = unsafe {
            GetSecurityInfo(
                h.as_raw_handle() as HANDLE,
                SE_FILE_OBJECT,
                DACL_SECURITY_INFORMATION,
                std::ptr::null_mut(),
                std::ptr::null_mut(),
                &mut dacl,
                std::ptr::null_mut(),
                &mut sd,
            )
        };
        if r != ERROR_SUCCESS {
            return Err(r);
        }
        let (mut enough, mut any) = (false, false);
        // SAFETY: the DACL Windows gave, read within its count.
        let count = if dacl.is_null() { 0 } else { u32::from(unsafe { (*dacl).AceCount }) };
        for i in 0..count {
            let mut ace: *mut core::ffi::c_void = std::ptr::null_mut();
            // SAFETY: an index within the count; the ACE is read only while the descriptor lives.
            unsafe {
                if GetAce(dacl, i, &mut ace) == 0 {
                    continue;
                }
                let a = &*(ace as *const ACCESS_ALLOWED_ACE);
                if u32::from(a.Header.AceType) != ACCESS_ALLOWED_ACE_TYPE
                    || (!inherited_too && u32::from(a.Header.AceFlags) & INHERITED_ACE != 0)
                    || EqualSid(std::ptr::addr_of!(a.SidStart) as PSID, sid.0) == 0
                {
                    continue;
                }
                any = true;
                if let Some(w) = want {
                    enough |=
                        a.Mask & w.mask() == w.mask() && u32::from(a.Header.AceFlags) & w.inherit() == w.inherit();
                }
            }
        }
        let r = edit(dacl);
        // SAFETY: the descriptor GetSecurityInfo made.
        unsafe { LocalFree(sd as HLOCAL) };
        if r != ERROR_SUCCESS { Err(r) } else { Ok((enough, any)) }
    }

    /// One ACE of the container's set on `w` (`mode` GRANT_ACCESS or REVOKE_ACCESS) over `old`.
    fn set_ace(h: &OwnedHandle, path: &str, sid: &Sid, mode: i32, access: Option<Access>, old: *mut ACL) -> u32 {
        let mut ea: EXPLICIT_ACCESS_W = unsafe { std::mem::zeroed() };
        ea.grfAccessPermissions = access.map_or(0, Access::mask);
        ea.grfAccessMode = mode;
        ea.grfInheritance = access.map_or(0, Access::inherit);
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea.Trustee.ptstrName = sid.0.cast();
        let mut next: *mut ACL = std::ptr::null_mut();
        // SAFETY: one entry living across the call; the new ACL is freed below.
        let mut r = unsafe { SetEntriesInAclW(1, &ea, old, &mut next) };
        if r == ERROR_SUCCESS {
            // (by name, so Windows pushes the inherited ACE down to what the folder holds already, which SetSecurityInfo
            // on a handle does not; the folder is held open meanwhile, with no FILE_SHARE_DELETE, so it is neither
            // renamed, deleted nor replaced by a link, and its real path is checked again after)
            let w = wide(path);
            // SAFETY: NUL-ended path, the ACL just made.
            r = unsafe {
                SetNamedSecurityInfoW(
                    w.as_ptr(),
                    SE_FILE_OBJECT,
                    DACL_SECURITY_INFORMATION,
                    std::ptr::null_mut(),
                    std::ptr::null_mut(),
                    next,
                    std::ptr::null(),
                )
            };
        }
        if !next.is_null() {
            // SAFETY: the ACL SetEntriesInAclW made.
            unsafe { LocalFree(next as HLOCAL) };
        }
        if r == ERROR_SUCCESS && !final_path(h).is_ok_and(|f| same(&f, path)) {
            return windows_sys::Win32::Foundation::ERROR_CANT_ACCESS_FILE;
        }
        r
    }

    /// `path` opened for its ACL (`READ_CONTROL | WRITE_DAC`, the link itself, never its target, and no
    /// FILE_SHARE_DELETE: held, it is neither renamed, deleted nor replaced): refused when it is a reparse point or its
    /// real path is not `path` (a link above it, a short name) (`Err` ERROR_CANT_ACCESS_FILE). The ACL is read on this
    /// handle and set by name while it is held ([`set_ace`]).
    fn open_acl(path: &str) -> Result<OwnedHandle, u32> {
        use windows_sys::Win32::Storage::FileSystem::{READ_CONTROL, WRITE_DAC};
        open_acl_as(path, READ_CONTROL | WRITE_DAC)
    }

    /// Whether `path` is one every AppContainer may read and run already (an entry of ALL APPLICATION PACKAGES', its own or
    /// inherited): looked at alone, so an account that may not change it can tell.
    fn every_container_reads(path: &str) -> bool {
        use windows_sys::Win32::Security::{AllocateAndInitializeSid, SID_IDENTIFIER_AUTHORITY};
        use windows_sys::Win32::Storage::FileSystem::READ_CONTROL;
        let app = SID_IDENTIFIER_AUTHORITY { Value: [0, 0, 0, 0, 0, 15] };
        let mut sid: PSID = std::ptr::null_mut();
        // SAFETY: S-1-15-2-1's two parts; the SID is owned below.
        if unsafe { AllocateAndInitializeSid(&app, 2, 2, 1, 0, 0, 0, 0, 0, 0, &mut sid) } == 0 {
            return false;
        }
        let all = Sid(sid);
        open_acl_as(path, READ_CONTROL).is_ok_and(|h| {
            aces(&h, &all, Some(Access::FileRead), true, |_| ERROR_SUCCESS).is_ok_and(|(enough, _)| enough)
        })
    }
    #[cfg(test)]
    pub(super) fn every_container_reads_for_test(path: &str) -> bool {
        every_container_reads(path)
    }

    /// [`open_acl`] with `rights`.
    fn open_acl_as(path: &str, rights: u32) -> Result<OwnedHandle, u32> {
        use windows_sys::Win32::Foundation::{ERROR_CANT_ACCESS_FILE, GetLastError};
        use windows_sys::Win32::Storage::FileSystem::{
            BY_HANDLE_FILE_INFORMATION, CreateFileW, FILE_ATTRIBUTE_REPARSE_POINT, FILE_FLAG_BACKUP_SEMANTICS,
            FILE_FLAG_OPEN_REPARSE_POINT, FILE_SHARE_READ, FILE_SHARE_WRITE, GetFileInformationByHandle, OPEN_EXISTING,
        };
        let w = wide(path);
        // SAFETY: a NUL-ended path; the handle is owned below.
        let h = unsafe {
            CreateFileW(
                w.as_ptr(),
                rights,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                std::ptr::null(),
                OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                std::ptr::null_mut(),
            )
        };
        if h == INVALID_HANDLE_VALUE {
            // SAFETY: plain call.
            return Err(unsafe { GetLastError() });
        }
        // SAFETY: a new handle, owned here.
        let h = unsafe { OwnedHandle::from_raw_handle(h as RawHandle) };
        let mut info: BY_HANDLE_FILE_INFORMATION = unsafe { std::mem::zeroed() };
        // SAFETY: an open handle, a structure of the builder's.
        if unsafe { GetFileInformationByHandle(h.as_raw_handle() as HANDLE, &mut info) } == 0
            || info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT != 0
            || !final_path(&h).is_ok_and(|r| same(&r, path))
        {
            return Err(ERROR_CANT_ACCESS_FILE);
        }
        Ok(h)
    }

    /// `path` granted to the container: `Ok(true)` added, `Ok(false)` there already; `Err` the system's error
    /// (ERROR_NOT_SUPPORTED: a drive with no ACLs; ERROR_CANT_ACCESS_FILE: a link, [`open_acl`]).
    fn grant(path: &str, access: Access, sid: &Sid) -> Result<bool, u32> {
        let w = wide(path);
        if !on_acl_drive(&w) {
            return Err(ERROR_NOT_SUPPORTED);
        }
        let h = open_acl(path)?;
        // (granted before: left as it is)
        let (enough, _) = aces(&h, sid, Some(access), false, |_| ERROR_SUCCESS)?;
        if !enough {
            aces(&h, sid, None, false, |old| set_ace(&h, path, sid, GRANT_ACCESS, Some(access), old))?;
        }
        Ok(!enough)
    }

    /// The container's own ACEs on `path` taken back: whether it was (a path gone has nothing to take back). Its DACL
    /// is rewritten only when it holds one, on the handle [`open_acl`] checked (a link there now is left alone, and
    /// said not taken back).
    fn revoke(path: &str, sid: &Sid) -> bool {
        let h = match open_acl(path) {
            Ok(h) => h,
            Err(e) => return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND,
        };
        match aces(&h, sid, None, false, |_| ERROR_SUCCESS) {
            Ok((_, false)) => true,
            Ok((_, true)) => aces(&h, sid, None, false, |old| set_ace(&h, path, sid, REVOKE_ACCESS, None, old)).is_ok(),
            Err(_) => false,
        }
    }

    /// The folders never granted nor taken back at or above (`never_of`), the record's own folder with them.
    fn never(record_dir: Option<&str>) -> Vec<String> {
        let names = [
            "USERPROFILE",
            "APPDATA",
            "LOCALAPPDATA",
            "SystemRoot",
            "ProgramFiles",
            "ProgramFiles(x86)",
            "ProgramData",
            "PUBLIC",
        ];
        let mut out: Vec<String> = names.iter().filter_map(|n| std::env::var(n).ok()).collect();
        out.extend(record_dir.map(str::to_owned));
        out
    }

    /// A portable launcher's data folder, for this builder.
    fn portable_data() -> Option<String> {
        crate::portable::own_data().and_then(|d| d.to_str().map(str::to_owned))
    }

    /// The record's file and its folder ([`super::record_path_for`]).
    fn record_path() -> Option<(String, String)> {
        super::record_path_for(portable_data().as_deref(), std::env::var("LOCALAPPDATA").ok().as_deref())
    }

    fn read_record(path: &str) -> Option<Record> {
        Record::read(&std::fs::read_to_string(path).ok()?)
    }

    fn write_record(path: &str, dir: &str, r: &Record) -> bool {
        std::fs::create_dir_all(dir).is_ok()
            && crate::fsx::write_atomic(std::path::Path::new(path), r.write().as_bytes()).is_ok()
    }

    /// `longshot-builder sandbox-revoke`: the record's grants taken back from the container (its SID derived from
    /// its name, never the record's) but those at or above the never list; the record and the profile deleted. A
    /// portable launcher's record and the per-user one (an installed launcher's, or an earlier start's) both. Its
    /// lines on stdout; 0 done, 1 some could not be, 2 no record.
    pub fn revoke_all() -> i32 {
        let mut records: Vec<(String, String)> = record_path().into_iter().collect();
        if let Some(old) = super::record_path_in(std::env::var("LOCALAPPDATA").ok().as_deref())
            && !records.contains(&old)
        {
            records.push(old);
        }
        let read: Vec<(String, String, Record)> =
            records.iter().filter_map(|(p, d)| read_record(p).map(|r| (p.clone(), d.clone(), r))).collect();
        if read.is_empty() {
            let looked: Vec<&str> = records.iter().map(|(p, _)| p.as_str()).collect();
            println!("@@sandbox no record of grants in {}", looked.join(" or "));
            return 2;
        }
        let sid = match container_sid(false) {
            Ok(s) => s,
            Err(e) => {
                println!("@@sandbox {e}");
                return 1;
            }
        };
        let (mut taken, mut failed, mut skipped) = (0, 0, 0);
        for (path, dir, mut r) in read {
            skipped += r.keep(&never(Some(&dir)));
            let mut kept = 0;
            for (_, p) in &r.grants {
                if !revoke(p, &sid) {
                    kept += 1;
                    println!("@@sandbox could not take back {p}");
                }
            }
            taken += r.grants.len() - kept;
            failed += kept;
            if kept == 0 {
                let _ = std::fs::remove_file(&path);
            }
        }
        if failed == 0 {
            #[cfg(not(feature = "xbox-console"))]
            {
                let name = wide(CONTAINER);
                // SAFETY: a NUL-ended name living across the call.
                unsafe { DeleteAppContainerProfile(name.as_ptr()) };
            }
        }
        println!(
            "@@sandbox {taken} grants taken back, {failed} not, {skipped} left (at or above the player's own folders)"
        );
        i32::from(failed > 0)
    }

    /// `p`'s real path (in the plan's form), for [`super::plan::Grants::recheck`]: each part that is there opened in turn, a reparse
    /// point among them (a junction, a symbolic link, a mount point) refused; the deepest one there resolved by
    /// `GetFinalPathNameByHandleW` (short names made long, a subst drive the real one), the parts not made yet after it.
    pub(crate) fn real_path(p: &str, follow: bool) -> Result<String, &'static str> {
        use std::os::windows::ffi::OsStrExt;
        use windows_sys::Win32::Foundation::INVALID_HANDLE_VALUE;
        use windows_sys::Win32::Storage::FileSystem::{
            CreateFileW, FILE_ATTRIBUTE_REPARSE_POINT, FILE_FLAG_BACKUP_SEMANTICS, FILE_FLAG_OPEN_REPARSE_POINT,
            FILE_SHARE_DELETE, FILE_SHARE_READ, FILE_SHARE_WRITE, GetFileAttributesW, INVALID_FILE_ATTRIBUTES,
            OPEN_EXISTING,
        };
        let wide = |s: &str| std::ffi::OsStr::new(s).encode_wide().chain([0]).collect::<Vec<u16>>();
        let norm = super::path_norm(p).ok_or("not a drive's whole path")?;
        let parts: Vec<&str> = norm[3..].split('\\').filter(|s| !s.is_empty()).collect();
        let mut there = norm[..3].to_owned();
        let mut n = 0;
        for part in &parts {
            let next = if there.len() == 3 { format!("{there}{part}") } else { format!("{there}\\{part}") };
            // SAFETY: a NUL-ended path.
            let attrs = unsafe { GetFileAttributesW(wide(&next).as_ptr()) };
            if attrs == INVALID_FILE_ATTRIBUTES {
                break; // (not made yet: the rest after it)
            }
            if !follow && attrs & FILE_ATTRIBUTE_REPARSE_POINT != 0 {
                return Err("a link (a junction, a symbolic link or a mount point) in its path");
            }
            there = next;
            n += 1;
        }
        // SAFETY: a NUL-ended path; no access asked, the link itself opened (none is there: refused above).
        let h = unsafe {
            CreateFileW(
                wide(&there).as_ptr(),
                0,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                std::ptr::null(),
                OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | if follow { 0 } else { FILE_FLAG_OPEN_REPARSE_POINT },
                std::ptr::null_mut(),
            )
        };
        if h == INVALID_HANDLE_VALUE {
            return Err("its folder could not be opened to find its real path");
        }
        // SAFETY: a new handle, owned here.
        let h = unsafe { OwnedHandle::from_raw_handle(h as RawHandle) };
        let mut real = final_path(&h)?;
        for part in &parts[n..] {
            if real.len() > 3 {
                real.push('\\');
            }
            real.push_str(part);
        }
        Ok(real)
    }

    /// An open file's or folder's real path (`GetFinalPathNameByHandleW`, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS), in
    /// the plan's form.
    fn final_path(h: &OwnedHandle) -> Result<String, &'static str> {
        use windows_sys::Win32::Storage::FileSystem::GetFinalPathNameByHandleW;
        let mut buf = vec![0u16; super::PATH_MAX];
        // SAFETY: an open handle, a buffer of the length given.
        let len =
            unsafe { GetFinalPathNameByHandleW(h.as_raw_handle() as HANDLE, buf.as_mut_ptr(), buf.len() as u32, 0) }
                as usize;
        if len == 0 || len >= buf.len() {
            return Err("its real path could not be had, or is too long");
        }
        let real = String::from_utf16(&buf[..len]).map_err(|_| "its real path is not text")?;
        super::path_norm(&real).ok_or("its real path is not a drive's (a share, or a volume with no letter)")
    }

    /// A handle made inheritable, for the game's handle list alone: [`start`] makes them not inheritable again right
    /// after the game's start (the builder's own threads may start a process meanwhile, which would take them).
    fn inheritable(h: RawHandle) -> RawHandle {
        // SAFETY: a handle of the builder's, open.
        unsafe { SetHandleInformation(h as HANDLE, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) };
        h
    }

    #[cfg(test)]
    pub(super) fn inheritable_for_test(h: RawHandle) {
        inheritable(h);
    }
    /// `dir` granted Write to the container, then whether a file already in it holds the container's ACE (inherited).
    #[cfg(test)]
    pub(super) fn child_inherits_for_test(dir: &str, child: &str) -> bool {
        let Ok(sid) = container_sid(true) else { return true }; // (no AppContainer profile here: nothing to show)
        let ok = grant(dir, Access::Write, &sid).is_ok();
        let h = open_acl(child);
        let inherited = h.is_ok_and(|h| aces(&h, &sid, None, true, |_| ERROR_SUCCESS).is_ok_and(|(_, any)| any));
        revoke(dir, &sid);
        ok && inherited
    }
    #[cfg(test)]
    pub(super) fn open_acl_for_test(path: &str) -> bool {
        open_acl(path).is_ok()
    }
    #[cfg(test)]
    pub(super) fn inherit_flag_for_test(h: RawHandle) -> u32 {
        let mut f = 0u32;
        // SAFETY: an open handle.
        unsafe { windows_sys::Win32::Foundation::GetHandleInformation(h as HANDLE, &mut f) };
        f & HANDLE_FLAG_INHERIT
    }
    #[cfg(test)]
    pub(super) fn uninherit_for_test(hs: &[RawHandle]) {
        uninherit(hs);
    }

    /// Each handle made not inheritable (after the game's start: it has its copies).
    fn uninherit(hs: &[RawHandle]) {
        for &h in hs {
            // SAFETY: a handle of the builder's, open.
            unsafe { SetHandleInformation(h as HANDLE, HANDLE_FLAG_INHERIT, 0) };
        }
    }

    /// A handle's value in the form host/sandbox_win_plan.h `sbxw_handle_parse` reads.
    fn handle_text(h: RawHandle) -> String {
        format!("{:#x}", h as usize)
    }

    /// The builder's pipe for a game it does not confine (`HOS_SANDBOX=0`): its pads served as a confined game's, the
    /// Steam Deck's own sensors with them. The pads' alone: an unconfined game opens its own files, its file layer never
    /// installed. Made before the start, the game's end named in `LONGSHOT_BUILDER_PIPES` and inheritable (std's spawn
    /// takes no handle list, so a process another thread of the builder's starts in that moment could inherit it; it is
    /// made not inheritable again right after the start); served once the game runs ([`UnconfinedPipes::started`]).
    /// `None` for the shader preparation, or when none could be made (said).
    pub fn pipes_unconfined(cmd: &mut std::process::Command) -> Option<UnconfinedPipes> {
        if cmd.get_args().next().is_some_and(|a| a == "--prepare-shaders") {
            return None;
        }
        let pads = match pipe_pair() {
            Ok(p) => p,
            Err(e) => {
                tracing::warn!(
                    target: crate::pads::TARGET,
                    "pads: the game's pads' pipe could not be made ({e}): it sees no controllers"
                );
                return None;
            }
        };
        // (the pads' slot first, serve::PADS: the list's one entry)
        cmd.env("LONGSHOT_BUILDER_PIPES", handle_text(inheritable(pads.1.as_raw_handle())));
        Some(UnconfinedPipes { pairs: vec![pads] })
    }

    /// [`pipes_unconfined`]'s pipes, until the game runs.
    pub struct UnconfinedPipes {
        pairs: Vec<(OwnedHandle, OwnedHandle)>,
    }

    impl UnconfinedPipes {
        /// The game `game` (its process) started from `cmd`: each pipe served on a thread of its own, the builder's
        /// copies of the game's ends closed. The run's service, ended when the guard goes.
        pub fn started(self, game: OwnedHandle, cmd: &std::process::Command) -> ServedRun {
            let serving = serve::Serving::new(
                crate::files_windows::Service::new(),
                game,
                cmd.get_program(),
                crate::control::pad_switches(cmd),
            );
            for (slot, (server, client)) in self.pairs.into_iter().enumerate() {
                uninherit(&[client.as_raw_handle()]);
                serving.serve(slot, server);
                drop(client);
            }
            ServedRun
        }
    }

    /// A run's pipes served: no `reconnect` once it goes (the game ended).
    pub struct ServedRun;
    impl Drop for ServedRun {
        fn drop(&mut self) {
            serve::Serving::end();
        }
    }

    /// A message-mode pipe pair, the first end the server's, both read a message at a time: a name no one knows, one
    /// instance, a DACL of its owner's alone, connected here at once (and checked to be: the client is this process).
    pub fn pipe_pair() -> std::io::Result<(OwnedHandle, OwnedHandle)> {
        pair(0)
    }

    /// A [`pipe_pair`] whose first end is read and written at once, from two threads.
    pub fn message_pair() -> std::io::Result<(MessageEnd, OwnedHandle)> {
        pair(FILE_FLAG_OVERLAPPED).map(|(server, client)| (MessageEnd(server), client))
    }

    /// [`pipe_pair`], the server's end opened with `flags` too.
    fn pair(flags: u32) -> std::io::Result<(OwnedHandle, OwnedHandle)> {
        use std::hash::{BuildHasher, Hasher};
        static SEQ: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
        let mut h = std::collections::hash_map::RandomState::new().build_hasher();
        h.write_u128(std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default().as_nanos());
        // SAFETY: plain query.
        let pid = unsafe { GetCurrentProcessId() };
        let seq = SEQ.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
        let name = wide(format!(r"\\.\pipe\longshot-builder-{pid}-{seq}-{:016x}", h.finish()));
        let sddl = wide("D:P(A;;GA;;;OW)");
        let mut sd: PSECURITY_DESCRIPTOR = std::ptr::null_mut();
        // SAFETY: a NUL-ended descriptor; the one made is freed below.
        if unsafe {
            ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl.as_ptr(),
                SDDL_REVISION_1,
                &mut sd,
                std::ptr::null_mut(),
            )
        } == 0
        {
            return Err(std::io::Error::last_os_error());
        }
        let sa = SECURITY_ATTRIBUTES {
            nLength: size_of::<SECURITY_ATTRIBUTES>() as u32,
            lpSecurityDescriptor: sd,
            bInheritHandle: 0,
        };
        // SAFETY: a NUL-ended name; the attributes live across the call.
        let server = unsafe {
            CreateNamedPipeW(
                name.as_ptr(),
                PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | flags,
                PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                1,
                PIPE_BYTES,
                PIPE_BYTES,
                0,
                &sa,
            )
        };
        // SAFETY: the descriptor made above, no longer needed.
        unsafe { LocalFree(sd as HLOCAL) };
        if server == INVALID_HANDLE_VALUE {
            return Err(std::io::Error::last_os_error());
        }
        // SAFETY: a new handle, owned here.
        let server = unsafe { OwnedHandle::from_raw_handle(server as RawHandle) };
        // SAFETY: as above; identification only: the server end never acts as its opener.
        let client = unsafe {
            CreateFileW(
                name.as_ptr(),
                0xC000_0000,
                0,
                std::ptr::null(),
                OPEN_EXISTING,
                SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                std::ptr::null_mut(),
            )
        };
        if client == INVALID_HANDLE_VALUE {
            return Err(std::io::Error::last_os_error());
        }
        // SAFETY: a new handle, owned here.
        let client = unsafe { OwnedHandle::from_raw_handle(client as RawHandle) };
        let mut by = 0u32;
        // SAFETY: the server end, connected or not; a plain query after.
        unsafe { ConnectNamedPipe(server.as_raw_handle() as HANDLE, std::ptr::null_mut()) };
        // SAFETY: as above.
        if unsafe { GetNamedPipeClientProcessId(server.as_raw_handle() as HANDLE, &mut by) } == 0 || by != pid {
            return Err(std::io::Error::other("the builder's pipe was taken by another process"));
        }
        // (an opened end reads bytes until told: two messages that wait would come as one)
        let mode = PIPE_READMODE_MESSAGE;
        // SAFETY: the client end, open; the mode lives across the call.
        let set = unsafe {
            SetNamedPipeHandleState(client.as_raw_handle() as HANDLE, &mode, std::ptr::null(), std::ptr::null())
        };
        if set == 0 {
            return Err(std::io::Error::last_os_error());
        }
        Ok((server, client))
    }

    /// The builder's end of a [`message_pair`]: a message at a time, each way on its own. (Windows runs the reads and
    /// writes of a plain handle one after the other, so a read that waits for the game held back what other threads
    /// wrote to it.)
    pub struct MessageEnd(OwnedHandle);

    impl MessageEnd {
        /// The same end, for another thread.
        pub fn try_clone(&self) -> std::io::Result<MessageEnd> {
            self.0.try_clone().map(MessageEnd)
        }

        /// The next message, waited for, into `buf`: its bytes; 0 at the end, and for a message of no bytes (the game's
        /// frames have a header each, but what it writes is not trusted).
        pub fn read(&self, buf: &mut [u8]) -> std::io::Result<usize> {
            let len = u32::try_from(buf.len()).unwrap_or(u32::MAX);
            // SAFETY: the buffer is written by this read alone, which has ended when `io` returns.
            let r = self.io(|h, ov| unsafe { ReadFile(h, buf.as_mut_ptr(), len, std::ptr::null_mut(), ov) });
            match r {
                Err(e) if e.raw_os_error() == Some(ERROR_BROKEN_PIPE as i32) => Ok(0),
                r => r,
            }
        }

        /// `message`, whole.
        pub fn write(&self, message: &[u8]) -> std::io::Result<()> {
            let len = u32::try_from(message.len()).map_err(std::io::Error::other)?;
            // SAFETY: the bytes are read by this write alone, which has ended when `io` returns.
            let n = self.io(|h, ov| unsafe { WriteFile(h, message.as_ptr(), len, std::ptr::null_mut(), ov) })?;
            if n == message.len() { Ok(()) } else { Err(std::io::ErrorKind::WriteZero.into()) }
        }

        /// What `start` starts, waited for to its end: the bytes it moved.
        fn io(&self, start: impl FnOnce(HANDLE, *mut OVERLAPPED) -> i32) -> std::io::Result<usize> {
            let h = self.0.as_raw_handle() as HANDLE;
            // SAFETY: a manual-reset event of our own.
            let ev = unsafe { CreateEventW(std::ptr::null(), 1, 0, std::ptr::null()) };
            if ev.is_null() {
                return Err(std::io::Error::last_os_error());
            }
            // SAFETY: a new handle, owned here to the I/O's end.
            let _ev = unsafe { OwnedHandle::from_raw_handle(ev as RawHandle) };
            // SAFETY: OVERLAPPED is plain data, all zeros its start state.
            let mut ov: OVERLAPPED = unsafe { std::mem::zeroed() };
            ov.hEvent = ev;
            if start(h, &mut ov) == 0 {
                let e = std::io::Error::last_os_error();
                if e.raw_os_error() != Some(ERROR_IO_PENDING as i32) {
                    return Err(e);
                }
            }
            let mut n = 0u32;
            // SAFETY: the handle and the block are this I/O's; wait = TRUE: it has ended when this returns.
            if unsafe { GetOverlappedResult(h, &ov, &mut n, 1) } == 0 {
                return Err(std::io::Error::last_os_error());
            }
            Ok(n as usize)
        }
    }

    #[cfg(test)]
    mod pipe_tests {
        use std::io::{Read, Write};
        use std::time::Duration;

        fn pair() -> (super::MessageEnd, std::fs::File) {
            let (server, client) = super::message_pair().unwrap();
            (server, std::fs::File::from(client))
        }

        #[test]
        fn the_game_s_end_is_read_a_message_at_a_time() {
            // (a frame is a message: two that wait together are still two, or the game takes the link for broken)
            let (server, mut client) = pair();
            server.write(b"first").unwrap();
            server.write(b"2nd").unwrap();
            let mut buf = [0u8; 64];
            let n = client.read(&mut buf).unwrap();
            assert_eq!(&buf[..n], b"first");
            let n = client.read(&mut buf).unwrap();
            assert_eq!(&buf[..n], b"2nd");
        }

        #[test]
        fn a_message_goes_out_while_the_next_is_waited_for() {
            // (one end is one file object: Windows runs its reads and writes one after the other, so a read that
            // waits for the game holds back every answer to it)
            let (server, mut client) = pair();
            let (reader, writer) = (server.try_clone().unwrap(), server);
            let reading = std::thread::spawn(move || {
                let mut buf = [0u8; 64];
                let n = reader.read(&mut buf).unwrap();
                buf[..n].to_vec()
            });
            std::thread::sleep(Duration::from_millis(200));
            let (done, wait) = std::sync::mpsc::channel();
            std::thread::spawn(move || {
                writer.write(b"answer").unwrap();
                done.send(()).unwrap();
            });
            let sent = wait.recv_timeout(Duration::from_secs(5));
            client.write_all(b"ask").unwrap();
            assert_eq!(reading.join().unwrap(), b"ask");
            assert!(sent.is_ok(), "the answer waited for the game's next message");
            let mut buf = [0u8; 64];
            let n = client.read(&mut buf).unwrap();
            assert_eq!(&buf[..n], b"answer");
        }

        #[test]
        fn a_message_read_ends_with_the_game_s_end() {
            let (server, client) = pair();
            let reading = std::thread::spawn(move || server.read(&mut [0u8; 64]).ok());
            std::thread::sleep(Duration::from_millis(100));
            drop(client);
            assert_eq!(reading.join().unwrap().unwrap_or(0), 0);
        }

        #[test]
        fn an_empty_message_ends_the_read() {
            // (the game's frames have a header each, but what it writes is not trusted: a message of no bytes must
            // not hold the thread here, nor one that stays behind when the game is gone)
            for gone in [false, true] {
                let (server, mut client) = pair();
                let (done, wait) = std::sync::mpsc::channel();
                std::thread::spawn(move || done.send(server.read(&mut [0u8; 64]).unwrap_or(0)));
                assert_eq!(client.write(b"").unwrap(), 0);
                let _kept = (!gone).then_some(client);
                assert_eq!(wait.recv_timeout(Duration::from_secs(5)), Ok(0), "held (the game gone: {gone})");
            }
        }
    }

    /// The environment block: the builder's, the command's changes, then `set` (a value `None` removes).
    fn env_block(cmd: &std::process::Command, set: &[(&str, Option<String>)]) -> Vec<u16> {
        let mut vars: Vec<(OsString, OsString)> = std::env::vars_os().collect();
        let mut put = |k: OsString, v: Option<OsString>| {
            vars.retain(|(have, _)| !have.eq_ignore_ascii_case(&k));
            if let Some(v) = v {
                vars.push((k, v));
            }
        };
        for (k, v) in cmd.get_envs() {
            put(k.to_owned(), v.map(|v| v.to_owned()));
        }
        for (k, v) in set {
            put((*k).into(), v.clone().map(Into::into));
        }
        vars.sort_by_key(|(k, _)| k.to_ascii_uppercase());
        let mut block = Vec::new();
        for (k, v) in vars {
            block.extend(k.encode_wide());
            block.push(u16::from(b'='));
            block.extend(v.encode_wide());
            block.push(0);
        }
        block.push(0);
        block
    }

    /// The command's environment value of `name`, else the builder's.
    fn var(cmd: &std::process::Command, name: &str) -> Option<OsString> {
        match cmd.get_envs().find(|(k, _)| k.eq_ignore_ascii_case(name)) {
            Some((_, v)) => v.map(|v| v.to_owned()),
            None => std::env::var_os(name),
        }
    }

    /// A process started: suspended, its standard handles `std`, inheriting `pass` alone, in the container when
    /// `sid` is given.
    struct Start<'a> {
        program: &'a std::ffi::OsStr,
        line: String,
        cwd: Option<&'a std::path::Path>,
        env: Vec<u16>,
        std: [RawHandle; 3],
        pass: Vec<RawHandle>,
        sid: Option<&'a Sid>,
        no_extensions: bool,
    }

    fn start(s: Start<'_>) -> std::io::Result<(OwnedHandle, OwnedHandle, u32)> {
        let child = super::child_policy(s.sid.is_some());
        let attrs = 1 + usize::from(s.sid.is_some()) + usize::from(s.no_extensions) + usize::from(child.is_some());
        let mut bytes = 0usize;
        // SAFETY: the size query (fails by design, sets bytes).
        unsafe { InitializeProcThreadAttributeList(std::ptr::null_mut(), attrs as u32, 0, &mut bytes) };
        let mut list_buf = vec![0u8; bytes];
        let list = list_buf.as_mut_ptr() as LPPROC_THREAD_ATTRIBUTE_LIST;
        // SAFETY: a buffer of the size asked.
        if unsafe { InitializeProcThreadAttributeList(list, attrs as u32, 0, &mut bytes) } == 0 {
            return Err(std::io::Error::last_os_error());
        }
        let mut pass = s.pass.clone();
        for h in s.std {
            if !pass.contains(&h) {
                pass.push(h);
            }
        }
        for &h in &pass {
            inheritable(h); // (the channel's too, again at a second start)
        }
        let mut caps: SECURITY_CAPABILITIES = unsafe { std::mem::zeroed() };
        let mitigations = EXTENSION_POINT_DISABLE;
        // SAFETY: each value lives until DeleteProcThreadAttributeList below, after CreateProcessW.
        let mut ok = unsafe {
            UpdateProcThreadAttribute(
                list,
                0,
                PROC_THREAD_ATTRIBUTE_HANDLE_LIST as usize,
                pass.as_ptr().cast(),
                pass.len() * size_of::<HANDLE>(),
                std::ptr::null_mut(),
                std::ptr::null(),
            )
        } != 0;
        if let Some(sid) = s.sid {
            caps.AppContainerSid = sid.0; // (no capability: no internetClient, no network)
            // SAFETY: as above.
            ok &= unsafe {
                UpdateProcThreadAttribute(
                    list,
                    0,
                    PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES as usize,
                    std::ptr::addr_of!(caps).cast(),
                    size_of::<SECURITY_CAPABILITIES>(),
                    std::ptr::null_mut(),
                    std::ptr::null(),
                )
            } != 0;
        }
        if let Some(policy) = &child {
            // SAFETY: as above (the u32 lives across CreateProcessW).
            ok &= unsafe {
                UpdateProcThreadAttribute(
                    list,
                    0,
                    windows_sys::Win32::System::Threading::PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY as usize,
                    std::ptr::from_ref(policy).cast(),
                    size_of::<u32>(),
                    std::ptr::null_mut(),
                    std::ptr::null(),
                )
            } != 0;
        }
        if s.no_extensions {
            // SAFETY: as above.
            ok &= unsafe {
                UpdateProcThreadAttribute(
                    list,
                    0,
                    PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY as usize,
                    std::ptr::addr_of!(mitigations).cast(),
                    size_of::<u64>(),
                    std::ptr::null_mut(),
                    std::ptr::null(),
                )
            } != 0;
        }
        let mut si: STARTUPINFOEXW = unsafe { std::mem::zeroed() };
        si.StartupInfo.cb = size_of::<STARTUPINFOEXW>() as u32;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = s.std[0] as HANDLE;
        si.StartupInfo.hStdOutput = s.std[1] as HANDLE;
        si.StartupInfo.hStdError = s.std[2] as HANDLE;
        si.lpAttributeList = list;
        let program = wide(s.program);
        let mut line = wide(&s.line);
        let cwd = s.cwd.map(wide);
        let mut pi: PROCESS_INFORMATION = unsafe { std::mem::zeroed() };
        // SAFETY: every pointer is to a NUL-ended string or a structure living across the call; the command line is
        // writable as CreateProcessW wants it.
        let started = ok
            && unsafe {
                CreateProcessW(
                    program.as_ptr(),
                    line.as_mut_ptr(),
                    std::ptr::null(),
                    std::ptr::null(),
                    1,
                    EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
                    s.env.as_ptr().cast(),
                    cwd.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
                    &si.StartupInfo,
                    &mut pi,
                )
            } != 0;
        let err = std::io::Error::last_os_error();
        uninherit(&pass);
        // SAFETY: the list initialised above, no longer used.
        unsafe { DeleteProcThreadAttributeList(list) };
        if !started {
            return Err(err);
        }
        // SAFETY: new handles, owned here.
        Ok(unsafe {
            (
                OwnedHandle::from_raw_handle(pi.hProcess as RawHandle),
                OwnedHandle::from_raw_handle(pi.hThread as RawHandle),
                pi.dwProcessId,
            )
        })
    }

    use windows_sys::Win32::System::Threading::UpdateProcThreadAttribute;

    /// A relay of `from` to the builder's stdout or stderr, until its writers have all closed.
    fn relay(from: std::io::PipeReader, to_err: bool) -> std::thread::JoinHandle<()> {
        std::thread::spawn(move || {
            let mut from = from;
            let mut buf = [0u8; 8192];
            while let Ok(n) = from.read(&mut buf) {
                if n == 0 {
                    break;
                }
                let _ = if to_err {
                    std::io::stderr().write_all(&buf[..n])
                } else {
                    std::io::stdout().write_all(&buf[..n])
                };
            }
        })
    }

    fn nul() -> std::io::Result<std::fs::File> {
        std::fs::OpenOptions::new().read(true).write(true).open("NUL")
    }

    /// The game started in its AppContainer, served by the builder, waited for: `None` when the command does not
    /// want it ([`super::wanted`]), else the game's status (an error: it could not be confined, and it never
    /// starts unconfined: HOS_SANDBOX=0 does that). What the builder decided is said in `start` (the game's `hello`):
    /// the user folder, the notes, what the game must read.
    pub fn run(
        cmd: &mut std::process::Command,
        started: &mut dyn FnMut(u32),
        adopt: &dyn Fn(RawHandle),
        block: Option<&crate::crash_block::Block>,
        start: &crate::channel::SharedStart,
    ) -> Option<std::io::Result<std::process::ExitStatus>> {
        if !super::wanted(cmd) {
            return None;
        }
        let first = confined(cmd, started, adopt, false, block, start);
        let outcome = match first {
            // (Windows could not load the confined game: once more with the legacy extension points off, other
            // programs' DLLs kept out)
            Ok(Err((code, what))) => {
                tracing::warn!(
                    "sandbox: Windows ended the confined game with 0x{code:08x} ({what}) before it ran: starting it \
                     again, still confined, with Windows' legacy extension points off"
                );
                let second = confined(cmd, started, adopt, true, block, start);
                report(cmd, code, what, &second);
                match second {
                    Ok(Err((code, what))) => {
                        Err(format!("Windows ended the confined game with 0x{code:08x} ({what}) before it ran, twice"))
                    }
                    other => other.map(|r| r.unwrap_or(1)),
                }
            }
            other => other.map(|r| r.unwrap_or(1)),
        };
        use std::os::windows::process::ExitStatusExt;
        Some(outcome.map(std::process::ExitStatus::from_raw).map_err(|e| {
            std::io::Error::other(format!(
                "sandbox: the game could not be confined, and it never starts unconfined: {e} (HOS_SANDBOX=0 runs it \
                 unconfined, for debugging)"
            ))
        }))
    }

    /// `logs\longshot_sandbox.txt` in the game folder (the program's, or the one above its `bin\`): what Windows
    /// ended the first start with and what the start without extension points did, for a player to send in.
    fn report(
        cmd: &std::process::Command,
        code: u32,
        what: &str,
        second: &Result<Result<u32, (u32, &'static str)>, String>,
    ) {
        let program = std::path::Path::new(cmd.get_program());
        let Some(mut dir) = program.parent() else { return };
        if dir.file_name().is_some_and(|n| n.eq_ignore_ascii_case("bin")) {
            dir = dir.parent().unwrap_or(dir);
        }
        let then = match second {
            Ok(Ok(c)) => format!(
                "Started again with Windows' legacy extension points off (AppInit_DLLs, window hooks, Winsock \
                 providers, old input methods), still confined: it loaded (exit code {c}). A DLL another program puts \
                 into every process is the likely cause."
            ),
            Ok(Err((c, w))) => format!(
                "Started again with Windows' legacy extension points off, still confined: ended with 0x{c:08x} ({w}) \
                 too. The game is not started unconfined; HOS_SANDBOX=0 runs it so, for debugging."
            ),
            Err(e) => format!("Started again with Windows' legacy extension points off: {e}."),
        };
        let text = format!(
            "longshot sandbox report (longshot-builder {})\r\n\r\nWindows ended the confined game with 0x{code:08x} \
             ({what}) before it ran: a DLL it starts with did not load.\r\n{then}\r\nProgram: {}\r\n",
            env!("CARGO_PKG_VERSION"),
            program.display()
        );
        let logs = dir.join("logs");
        let _ = std::fs::create_dir_all(&logs);
        let file = logs.join("longshot_sandbox.txt");
        match std::fs::write(&file, text) {
            Ok(()) => eprintln!("sandbox: the report is in {}", file.display()),
            Err(e) => eprintln!("sandbox: the report could not be written to {} ({e})", file.display()),
        }
    }

    /// One confined start: the game's exit code, or (`Err` inside) the loader's status Windows ended it with before
    /// it ran.
    fn confined(
        cmd: &mut std::process::Command,
        started: &mut dyn FnMut(u32),
        adopt: &dyn Fn(RawHandle),
        no_extensions: bool,
        block: Option<&crate::crash_block::Block>,
        start_said: &crate::channel::SharedStart,
    ) -> Result<Result<u32, (u32, &'static str)>, String> {
        let program = cmd.get_program().to_owned();
        let mut line = String::new();
        quote_arg(&program.to_string_lossy(), &mut line);
        for a in cmd.get_args() {
            quote_arg(&a.to_string_lossy(), &mut line);
        }
        let cwd = cmd.get_current_dir().map(std::path::Path::to_owned);
        let sid = container_sid(true)?;

        // the plan (the builder's own: no run of the game's program before the game's)
        let began = std::time::Instant::now();
        // (its settings file the channel's choice, made ready once: crate::settings_folder)
        let settings = start_said.lock().unwrap_or_else(std::sync::PoisonError::into_inner).settings.clone();
        let plan = super::gather::plan_for(cmd, settings.as_deref())?;
        if let Some(why) = &plan.fail {
            return Err(why.clone());
        }
        tracing::info!("sandbox: the plan took {} ms", began.elapsed().as_millis());
        let mut said = plan.said.clone();

        // the roots the builder serves (the player's folders: no ACL changed)
        let mut files = crate::files_windows::Service::new();
        let mut unprotected: Vec<char> = Vec::new();
        for (a, p, why) in &plan.roots {
            if !files.root(p, *a) {
                said.push(format!("sandbox: not served: {p} (it could not be opened here)"));
                continue;
            }
            if !on_acl_drive(&wide(p)) {
                let d = p.chars().next().unwrap_or('?').to_ascii_uppercase();
                if !unprotected.contains(&d) {
                    unprotected.push(d);
                }
            }
            said.push(format!("sandbox: allowed {} {p} ({why}), served by the builder", a.name()));
        }
        if files.roots() == 0 {
            return Err("the builder could not open the game folder to serve it".into());
        }
        let (record, record_dir) = record_path().unzip();
        let never_list = never(record_dir.as_deref());

        // an older start's grants the plan no longer keeps as ACLs (the builder serves those folders now) taken back
        if let (Some(path), Some(dir)) = (&record, &record_dir)
            && let Some(mut r) = read_record(path)
        {
            let before = r.grants.len();
            let mut kept_back = 0;
            r.grants.retain(|(a, p)| {
                let acl = plan.grants.iter().any(|(ga, _, gp)| ga == a && path_norm(gp).is_some_and(|g| same(&g, p)));
                if acl || above_any(p, &never_list) {
                    return true;
                }
                let taken = revoke(p, &sid);
                kept_back += usize::from(!taken);
                !taken
            });
            let taken = before - r.grants.len();
            if taken > 0 {
                write_record(path, dir, &r);
                said.push(format!(
                    "sandbox: {taken} grants of an older start taken back (the builder serves those folders now){}",
                    if kept_back > 0 { "; some could not be, and stay in the record for sandbox-revoke" } else { "" }
                ));
            }
        }

        // the grants that stay ACLs
        let mut added = Vec::new();
        for (a, make, p) in &plan.grants {
            let there = std::path::Path::new(p).exists();
            if *make {
                let _ = std::fs::create_dir_all(p);
            } else if !there {
                continue; // (a cache not made: nothing to grant)
            }
            if plan.optional.contains(p) && every_container_reads(p) {
                said.push(format!("sandbox: allowed {} {p}: every AppContainer reads it already", a.name()));
                continue;
            }
            match grant(p, *a, &sid) {
                Ok(fresh) => {
                    if fresh {
                        added.push((*a, path_norm(p).unwrap_or_else(|| p.clone())));
                    }
                    said.push(format!(
                        "sandbox: allowed {} {p}{}",
                        a.name(),
                        if fresh { "" } else { ", granted before" }
                    ));
                }
                Err(e) if grant_failed(*a, true, e) == GrantFailed::NoAcls => {
                    let d = p.chars().next().unwrap_or('?').to_ascii_uppercase();
                    if !unprotected.contains(&d) {
                        unprotected.push(d);
                    }
                    said.push(format!(
                        "sandbox: not granted: {p} is on a drive with no permissions (FAT32 or exFAT): skipped; the confined \
                         game reads it as any program may, and files on that drive are NOT protected from mods"
                    ));
                }
                Err(e) if grant_failed(*a, std::path::Path::new(p).exists(), e) == GrantFailed::Say => {
                    said.push(format!("sandbox: not granted: {p} (error {e})"));
                }
                Err(e) if plan.optional.contains(p) => {
                    said.push(format!(
                        "sandbox: not granted: {p} (error {e}): a Vulkan layer's library, which then may not load in \
                         the container"
                    ));
                }
                Err(e) => {
                    record_added(record.as_deref(), record_dir.as_deref(), &added, &mut said);
                    return Err(format!(
                        "{p} could not be granted to the AppContainer (error {e}{})",
                        if e == 5 {
                            ": this account may not change a program's own file's permissions, which Windows needs to \
                             load the game in the container"
                        } else {
                            ""
                        }
                    ));
                }
            }
        }
        record_added(record.as_deref(), record_dir.as_deref(), &added, &mut said);
        if !unprotected.is_empty() {
            let drives: Vec<String> = unprotected.iter().map(|d| format!("{d}:")).collect();
            said.push(format!(
                "sandbox: WARNING: files on {} are not protected from mods (a drive with no permissions: FAT32 or exFAT); \
                 the game runs confined, a player's script mods with it. NTFS keeps them out",
                drives.join(" ")
            ));
        }

        // the .nup, opened here and passed: the game reads through it whatever its grant does
        let mut needs = plan.needs.clone().unwrap_or_default();
        let nup = plan.nup.as_ref().and_then(|p| {
            let w = wide(p);
            // SAFETY: a NUL-ended path; the handle is owned below.
            let h = unsafe {
                CreateFileW(
                    w.as_ptr(),
                    0x8000_0000,
                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                    std::ptr::null(),
                    OPEN_EXISTING,
                    FILE_FLAG_OVERLAPPED,
                    std::ptr::null_mut(),
                )
            };
            if h == INVALID_HANDLE_VALUE {
                said.push(format!(
                    "sandbox: the .nup {p} could not be opened here ({}): the confined game opens it itself",
                    std::io::Error::last_os_error()
                ));
                super::plan::needs_add(&mut needs, p);
                return None;
            }
            // SAFETY: a new handle, owned here.
            Some(unsafe { OwnedHandle::from_raw_handle(h as RawHandle) })
        });
        said.push(
            "sandbox: confined by the builder (an AppContainer with no capabilities: no network; the player's folders \
             opened by the builder for it, no permission changed on them: the game folder read, its own folders written; \
             its controllers read by the builder; HOS_SANDBOX=0 turns it off, for debugging; \
             docs/dev/reference/sandbox.md)"
                .into(),
        );

        // the builder's pipes: the pads', the files' (builder_link's slots.rs; what the builder serves is said in the
        // channel's hello and each connection's greeting)
        let mut pairs = Vec::new();
        for _ in 0..SLOTS {
            pairs.push(pipe_pair().map_err(|e| format!("the builder's pipes could not be made ({e})"))?);
        }

        // the game
        let (gout_read, gout_write) = std::io::pipe().map_err(|e| e.to_string())?;
        let (gerr_read, gerr_write) = std::io::pipe().map_err(|e| e.to_string())?;
        let nul = nul().map_err(|e| e.to_string())?;
        let game_std = [
            inheritable(nul.as_raw_handle()),
            inheritable(gout_write.as_raw_handle()),
            inheritable(gerr_write.as_raw_handle()),
        ];
        let mut pass: Vec<RawHandle> = pairs.iter().map(|(_, c)| inheritable(c.as_raw_handle())).collect();
        pass.extend(nup.as_ref().map(|n| inheritable(n.as_raw_handle())));
        // (the crash block: its mapping and events, crate::crash_block)
        pass.extend(block.iter().flat_map(|b| b.handles()).map(inheritable));
        // (the builder's channel: its ends inheritable already, crate::channel::ChildEnd::prepare)
        if let Some(v) = var(cmd, crate::channel::ENV) {
            pass.extend(v.to_string_lossy().split(',').filter_map(|h| h.parse::<usize>().ok()).map(|h| h as RawHandle));
        }
        // (what the builder decided, said in the game's hello: before the start, as the game asks at once)
        {
            let mut s = start_said.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
            // (at most host/sandbox_win_plan.h's SBXW_NOTE_MAX bytes of lines, as the game reads them)
            s.note = note_lines(&said);
            s.needs = needs.split('|').filter(|n| !n.is_empty()).map(str::to_owned).collect();
        }
        let handles = pairs.iter().map(|(_, c)| handle_text(c.as_raw_handle())).collect::<Vec<_>>().join(",");
        let set = [
            ("LONGSHOT_BUILDER_PIPES", Some(handles)),
            ("LONGSHOT_NUP_HANDLE", nup.as_ref().map(|n| handle_text(n.as_raw_handle()))),
            ("TMP", plan.temp.clone().filter(|t| std::path::Path::new(t).is_dir())),
            ("TEMP", plan.temp.clone().filter(|t| std::path::Path::new(t).is_dir())),
            (crate::crash_block::ENV, block.map(crate::crash_block::Block::env_value)),
            (super::PROGRAM_DATA_ENV, super::program_data_value(program_data().as_deref())),
            (super::NGX_ENV, super::ngx_value(std::env::var("LOCALAPPDATA").ok().as_deref())),
        ];
        let env = env_block(cmd, &set);
        let relays = [relay(gout_read, false), relay(gerr_read, true)];
        let (game, thread, pid) = start(Start {
            program: &program,
            line,
            cwd: cwd.as_deref(),
            env,
            std: game_std,
            pass,
            sid: Some(&sid),
            no_extensions,
        })
        .map_err(|e| format!("the game could not be started in the AppContainer ({e})"))?;
        adopt(game.as_raw_handle());
        // (served from now on, the game still suspended; the builder's copies of the game's ends closed, so the game's
        // end is the pipes' end)
        let serving = serve::Serving::new(
            files,
            game.try_clone().map_err(|e| e.to_string())?,
            &program,
            crate::control::pad_switches(cmd),
        );
        for (slot, (server, client)) in pairs.into_iter().enumerate() {
            serving.serve(slot, server);
            drop(client);
        }
        // (the crash block watched until the game ends: crate::crash_block; the minidump when HOS_CRASH_MINIDUMP asks, the
        // game's environment's, crate::game_env)
        if let Some(b) = block {
            b.uninherit(); // (the game has them now: no later child of the builder's inherits them)
            let switch = var(cmd, "HOS_CRASH_MINIDUMP").map(|v| v.to_string_lossy().into_owned());
            let minidump = switch.is_some_and(|v| !matches!(v.as_str(), "" | "0"));
            b.watch(game.try_clone().map_err(|e| e.to_string())?, pid, minidump, dump::game_dir(&program));
        }
        started(pid);
        // SAFETY: the game's thread, made suspended.
        unsafe { ResumeThread(thread.as_raw_handle() as HANDLE) };
        let began = std::time::Instant::now();
        // SAFETY: the game's handle, open.
        unsafe { WaitForSingleObject(game.as_raw_handle() as HANDLE, INFINITE) };
        let mut code = 1u32;
        // SAFETY: as above.
        unsafe { GetExitCodeProcess(game.as_raw_handle() as HANDLE, &mut code) };
        serve::Serving::end();
        // (only right after the start: a loader status later is a mod's or a driver's)
        let not_loaded = loader_status(code).filter(|_| began.elapsed() < std::time::Duration::from_secs(10));
        drop((nul, gout_write, gerr_write));
        for r in relays {
            let _ = r.join();
        }
        if let Some(what) = not_loaded {
            return Ok(Err((code, what)));
        }
        if code == 72 {
            // (host/sandbox_win_plan.h SBXW_NEED_EXIT: the confined game could not read what it needs)
            eprintln!(
                "sandbox: the confined game could not read a folder or file it needs (named above; a drive with no \
                 permissions to grant, FAT32 or exFAT, may refuse an AppContainer): it does not start. Move the game to \
                 an NTFS drive, or HOS_SANDBOX=0 runs it unconfined, for debugging"
            );
        }
        Ok(Ok(code))
    }

    /// The connections the builder serves the game (builder_link's slots.rs): the pads' ([`crate::pads`], every start's)
    /// and the files' ([`crate::files_windows`]), each on a thread of its
    /// own until the game's end of its pipe closes; and the game's `reconnect` of a pads or files connection that
    /// dropped.
    pub(crate) mod serve {
        use super::{SLOTS, pipe_pair};
        use crate::files_rules::result;
        use crate::frame;
        use std::io::{Read, Write};
        use std::os::windows::io::{AsRawHandle, OwnedHandle};
        use std::sync::atomic::{AtomicU32, Ordering};
        use std::sync::{Arc, Mutex, PoisonError};
        use windows_sys::Win32::Foundation::{DUPLICATE_CLOSE_SOURCE, DUPLICATE_SAME_ACCESS, DuplicateHandle, HANDLE};
        use windows_sys::Win32::System::Threading::GetCurrentProcess;

        /// The slots (builder_link's slots.rs `PADS_SLOT`, `FILES_SLOT`): the pads'.
        pub const PADS: usize = 0;
        /// The files'.
        pub const FILES: usize = 1;
        /// How many times a run's game may have a slot's connection made again.
        const RECONNECTS_MAX: u32 = 64;

        // builder_link's slots.rs types and its version.
        const VERSION: u32 = 1;
        const HELLO: u16 = 1;
        const T_PADS: u16 = 12;
        const T_FILE: u16 = 13;

        /// What a run serves.
        pub struct Serving {
            files: crate::files_windows::Service,
            game: OwnedHandle,
            program_dir: Option<std::path::PathBuf>,
            pad_switches: Vec<(String, String)>,
            made: [AtomicU32; SLOTS],
            began: std::time::Instant,
        }

        /// The run served now, for `reconnect`.
        static NOW: Mutex<Option<Arc<Serving>>> = Mutex::new(None);

        impl Serving {
            /// The run's service: its file roots, the game's process (`PROCESS_DUP_HANDLE`) and its program.
            pub fn new(
                files: crate::files_windows::Service,
                game: OwnedHandle,
                program: &std::ffi::OsStr,
                pad_switches: Vec<(String, String)>,
            ) -> Arc<Self> {
                let program_dir = std::path::Path::new(program).parent().map(std::path::Path::to_owned);
                let s = Arc::new(Self {
                    files,
                    game,
                    program_dir,
                    pad_switches,
                    made: std::array::from_fn(|_| AtomicU32::new(0)),
                    began: std::time::Instant::now(),
                });
                *NOW.lock().unwrap_or_else(PoisonError::into_inner) = Some(s.clone());
                s
            }

            /// The run's end: no `reconnect` after it (the threads end as the game's ends of their pipes close).
            pub fn end() {
                *NOW.lock().unwrap_or_else(PoisonError::into_inner) = None;
            }

            fn sdl(&self) -> &'static crate::pads::Sdl {
                crate::pads::shared(self.program_dir.as_deref(), || self.pad_switches.clone())
            }

            /// `slot`'s server end served on a thread of its own.
            pub fn serve(self: &Arc<Self>, slot: usize, server: OwnedHandle) {
                let s = self.clone();
                let spawned = std::thread::Builder::new()
                    .name(format!("game-pipe-{slot}"))
                    .spawn(move || s.run(slot, std::fs::File::from(server)));
                if let Err(e) = spawned {
                    tracing::warn!("sandbox: the game's connection {slot} could not be served ({e})");
                }
            }

            fn run(&self, slot: usize, mut pipe: std::fs::File) {
                let mut buf = vec![0u8; frame::RECV_CAP];
                let (mut first, mut dedicated) = (true, false);
                let mut session: Option<crate::pads::Session<'static, crate::pads::Sdl>> = None;
                let mut asker = crate::switch2::asker();
                let reply = |pipe: &mut std::fs::File, ty: u16, r: i32, data: &[u8]| -> bool {
                    let mut payload = r.to_le_bytes().to_vec();
                    payload.extend_from_slice(&data[..data.len().min(frame::PAYLOAD_MAX - 4)]);
                    let Some(bytes) = frame::put(ty | frame::REPLY, 0, &payload) else { return false };
                    pipe.write(&bytes).is_ok_and(|n| n == bytes.len())
                };
                loop {
                    // (one message a read: one longer than the buffer fails, ERROR_MORE_DATA, and ends the connection)
                    let n = match pipe.read(&mut buf) {
                        Ok(0) | Err(_) => break,
                        Ok(n) => n,
                    };
                    let Ok(f) = frame::parse(&buf[..n], n >= buf.len(), false) else { break };
                    let (ty, p) = (f.ty, f.payload.to_vec());
                    // (the pads' connection: its requests, its pads' outputs and the Switch 2 reader's alone)
                    if dedicated != matches!(ty, T_PADS | crate::pads::T_PAD_OUT | crate::switch2::T_SWITCH2) {
                        reply(&mut pipe, ty, result::POLICY, &[]);
                        break;
                    }
                    let opening = first;
                    first = false;
                    let sent = match ty {
                        HELLO => {
                            let caps = Caps { pads: self.sdl().available(), files: self.files.roots() > 0 };
                            let (r, back, wants_pads) = hello(&p, opening, slot, caps);
                            dedicated = wants_pads;
                            if r == result::OK && wants_pads {
                                crate::pads::greeted(caps.pads);
                            }
                            reply(&mut pipe, ty, r, &back)
                        }
                        T_PADS => {
                            let ms = self.began.elapsed().as_millis() as u64;
                            let (r, data) =
                                session.get_or_insert_with(|| crate::pads::Session::new(self.sdl())).serve(&p, ms);
                            reply(&mut pipe, ty, r, &data)
                        }
                        // (a pad's output beyond the poll's motors, checked against the pad's kind: crate::pads::Out)
                        crate::pads::T_PAD_OUT => {
                            let (r, data) =
                                session.get_or_insert_with(|| crate::pads::Session::new(self.sdl())).out(&p);
                            reply(&mut pipe, ty, r, &data)
                        }
                        // (the Switch 2 Pro Controller's NFC reader, its read-only commands, answered at once and
                        // worked out off this thread: crate::switch2::Asker)
                        crate::switch2::T_SWITCH2 if dedicated => {
                            let (r, data) = asker.serve(&p);
                            reply(&mut pipe, ty, r, &data)
                        }
                        T_FILE if slot == FILES => {
                            let (r, data) = self.files.serve(self.game.as_raw_handle() as HANDLE, &p);
                            let sent = reply(&mut pipe, ty, r, &data);
                            if r == result::FRAME {
                                break; // (a request no Windows call makes: the connection is done)
                            }
                            sent
                        }
                        // (any other type is unknown: the builder's other ops go over the game's channel)
                        _ => reply(&mut pipe, ty, if p.is_empty() { result::POLICY } else { result::FRAME }, &[]),
                    };
                    if !sent {
                        break;
                    }
                }
                drop(session); // (its pads closed, on this thread, and the session let go for another)
            }
        }

        /// What a connection's greeting is answered with.
        #[derive(Clone, Copy)]
        pub struct Caps {
            /// Whether the builder has SDL3 for the game's pads.
            pub pads: bool,
            /// Whether it serves any root of the game's files.
            pub files: bool,
        }

        /// A greeting (`HELLO`'s payload: the version, then `PADS` for the pads' connection) on `slot`,
        /// `opening` when it is the connection's first message (`controller_greeting`): the result, the reply's data
        /// (the version and what the builder serves) and whether the connection is the pads' from now on. Only the
        /// pads' slot, and only by its first message, takes the pads.
        pub fn hello(p: &[u8], opening: bool, slot: usize, caps: Caps) -> (i32, Vec<u8>, bool) {
            let le = |i: usize| u32::from_le_bytes([p[i], p[i + 1], p[i + 2], p[i + 3]]);
            let wants_pads = p.len() == 8 && le(4) == u32::from(T_PADS);
            if (!wants_pads && p.len() != 4) || le(0) != VERSION {
                return (result::FRAME, Vec::new(), false);
            }
            if wants_pads && (!opening || slot != PADS) {
                return (result::POLICY, Vec::new(), false);
            }
            let mut what = 1u32 << HELLO;
            if caps.pads {
                what |= 1 << T_PADS;
            }
            if caps.files {
                what |= 1 << T_FILE;
            }
            let mut back = VERSION.to_le_bytes().to_vec();
            back.extend_from_slice(&what.to_le_bytes());
            (result::OK, back, wants_pads)
        }

        /// The game's `reconnect` of `slot` (`pads` or `files`): a new pipe pair, its server end served, its game end
        /// duplicated into the game: the handle's value there.
        pub fn reconnect(slot: &str) -> Result<u64, String> {
            let idx = match slot {
                "pads" => PADS,
                "files" => FILES,
                _ => return Err("reconnect takes pads or files".into()),
            };
            let s = NOW.lock().unwrap_or_else(PoisonError::into_inner).clone().ok_or("no confined game is served")?;
            if s.made[idx].fetch_add(1, Ordering::SeqCst) >= RECONNECTS_MAX {
                return Err("the game's connection was made again too many times".into());
            }
            let (server, client) = pipe_pair().map_err(|e| e.to_string())?;
            let mut there: HANDLE = std::ptr::null_mut();
            let src = client.as_raw_handle() as HANDLE;
            std::mem::forget(client); // (DUPLICATE_CLOSE_SOURCE closes it, whatever the outcome)
            // SAFETY: our handle, closed by the call; the game's process handle has PROCESS_DUP_HANDLE.
            let ok = unsafe {
                DuplicateHandle(
                    GetCurrentProcess(),
                    src,
                    s.game.as_raw_handle() as HANDLE,
                    &raw mut there,
                    0,
                    0,
                    DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE,
                )
            };
            if ok == 0 || there.is_null() {
                return Err(format!(
                    "the connection could not be given to the game ({})",
                    std::io::Error::last_os_error()
                ));
            }
            s.serve(idx, server);
            Ok(there as usize as u64)
        }
    }

    /// The builder's minidump of the game as it crashes (`HOS_CRASH_MINIDUMP`; crate::crash_block's watch, which read
    /// the exception and its context out of the crash block): `bug-reports/local-only/<pid>.dmp` and its
    /// `.outcome.txt` (no extra memory, no module's data, code, CodeView or misc records; paths filtered), written in
    /// the builder's own folder first and copied there. crash::store names them after the record. Local only, never
    /// sent.
    pub(crate) mod dump {
        #[cfg(not(feature = "xbox-console"))]
        use std::os::windows::io::AsRawHandle;
        use std::os::windows::io::OwnedHandle;
        use std::path::{Path, PathBuf};
        #[cfg(not(feature = "xbox-console"))]
        use windows_sys::Win32::Foundation::HANDLE;
        #[cfg(not(feature = "xbox-console"))]
        use windows_sys::Win32::System::Diagnostics::Debug::{
            CONTEXT, EXCEPTION_POINTERS, EXCEPTION_RECORD, IncludeThreadCallback, IoFinishCallback, IoStartCallback,
            IoWriteAllCallback, MINIDUMP_CALLBACK_INFORMATION, MINIDUMP_CALLBACK_INPUT, MINIDUMP_CALLBACK_OUTPUT,
            MINIDUMP_EXCEPTION_INFORMATION, MemoryCallback, MiniDumpFilterMemory, MiniDumpFilterModulePaths,
            MiniDumpNormal, MiniDumpWithoutAuxiliaryState, MiniDumpWithoutOptionalData, MiniDumpWriteDump,
            ModuleCallback, ModuleWriteCodeSegs, ModuleWriteCvRecord, ModuleWriteDataSeg, ModuleWriteMiscRecord,
        };

        /// The game folder of the game's program (its folder, or the one above its `bin\`).
        pub fn game_dir(program: &std::ffi::OsStr) -> PathBuf {
            let dir = Path::new(program).parent().unwrap_or(Path::new("."));
            if dir.file_name().is_some_and(|n| n.eq_ignore_ascii_case("bin")) {
                dir.parent().unwrap_or(dir).to_path_buf()
            } else {
                dir.to_path_buf()
            }
        }

        /// The dump of `game` (process `pid`, crashing thread `tid`, its exception in `block`) taken and copied into
        /// `game_dir`'s `bug-reports\local-only\`: what became of it, for the record.
        #[cfg(feature = "xbox-console")]
        pub fn take(_game: &OwnedHandle, _pid: u32, _tid: u32, _block: &[u8], _game_dir: &Path) -> String {
            "unavailable on Xbox Dev Mode".into()
        }

        #[cfg(not(feature = "xbox-console"))]
        pub fn take(game: &OwnedHandle, pid: u32, tid: u32, block: &[u8], game_dir: &Path) -> String {
            let portable = crate::portable::own_data().and_then(|d| d.to_str().map(str::to_owned));
            let local = std::env::var("LOCALAPPDATA").ok();
            let Some(work) = super::super::dump_dir_in(portable.as_deref(), local.as_deref()) else {
                return "failed; no %LOCALAPPDATA% for the builder's dump".into();
            };
            let (dump, outcome) = write(game, pid, tid, block, Path::new(&work));
            let dir = crate::game_layout::diagnostics(game_dir).join("bug-reports").join("local-only");
            let mut kept = false;
            if std::fs::create_dir_all(&dir).is_ok() {
                let real = dir.to_str().and_then(|d| super::real_path(d, false).ok());
                if real.is_some_and(|r| dir.to_str().is_some_and(|d| crate::sandbox_windows::same(&r, d))) {
                    if let Some(d) = &dump {
                        kept = std::fs::read(d).is_ok_and(|b| new_file(&dir.join(format!("{pid}.dmp")), &b));
                    }
                    let _ = new_file(&dir.join(format!("{pid}.outcome.txt")), outcome.as_bytes());
                }
            }
            if let Some(d) = dump {
                let _ = std::fs::remove_file(d);
            }
            if kept { "written locally, not for sharing".into() } else { outcome.trim_end().to_string() }
        }

        #[cfg(not(feature = "xbox-console"))]
        fn write(game: &OwnedHandle, pid: u32, tid: u32, block: &[u8], work: &Path) -> (Option<PathBuf>, String) {
            use crate::crash_block::{CONTEXT_AT, EXCEPTION_AT};
            let fail = |why: &str| (None, format!("failed; {why}; not for sharing\n"));
            // (the exception copied out of the block into the builder's own structures: dbghelp follows no pointer of
            // the game's, and a request that is no crash's is refused)
            // SAFETY: both are plain data; CONTEXT must be 16-aligned: a boxed one is (its type is align(16)).
            let mut record: EXCEPTION_RECORD = unsafe { std::mem::zeroed() };
            let mut context: Box<CONTEXT> = Box::new(unsafe { std::mem::zeroed() });
            if tid == 0 || block.len() < CONTEXT_AT + size_of::<CONTEXT>() {
                return fail("the game's exception could not be read");
            }
            // SAFETY: the sizes of both, within the block (checked above; EXCEPTION_RECORD's 152 bytes fit before CONTEXT_AT).
            unsafe {
                std::ptr::copy_nonoverlapping(
                    block[EXCEPTION_AT..].as_ptr(),
                    std::ptr::addr_of_mut!(record).cast::<u8>(),
                    size_of::<EXCEPTION_RECORD>(),
                );
                std::ptr::copy_nonoverlapping(
                    block[CONTEXT_AT..].as_ptr(),
                    std::ptr::addr_of_mut!(*context).cast::<u8>(),
                    size_of::<CONTEXT>(),
                );
            }
            if !crate::sandbox_windows::dump_is_crash(record.ExceptionCode as u32) {
                return fail("the game's request names no crash");
            }
            record.ExceptionRecord = std::ptr::null_mut();
            record.NumberParameters = record.NumberParameters.min(15); // (EXCEPTION_MAXIMUM_PARAMETERS)
            let mut local = EXCEPTION_POINTERS { ExceptionRecord: &mut record, ContextRecord: &mut *context };
            if std::fs::create_dir_all(work).is_err()
                || !work
                    .to_str()
                    .is_some_and(|w| super::real_path(w, false).is_ok_and(|r| crate::sandbox_windows::same(&r, w)))
            {
                return fail("no folder of the builder's for it");
            }
            let path = work.join(format!("{pid}.dmp"));
            let _ = std::fs::remove_file(&path); // (an older run's, the builder's own)
            let Some(file) = create_new(&path) else {
                return fail("the dump's file could not be made");
            };
            let exception = MINIDUMP_EXCEPTION_INFORMATION {
                ThreadId: tid,
                ExceptionPointers: &mut local,
                ClientPointers: 0, // (the builder's own copies)
            };
            let mut filt = Filter { only: tid, file: &file, past: false };
            let callback = MINIDUMP_CALLBACK_INFORMATION {
                CallbackRoutine: Some(filter),
                CallbackParam: std::ptr::addr_of_mut!(filt).cast(),
            };
            let ty = MiniDumpNormal
                | MiniDumpFilterMemory
                | MiniDumpFilterModulePaths
                | MiniDumpWithoutOptionalData
                | MiniDumpWithoutAuxiliaryState;
            // SAFETY: the game's process handle (all access, the builder made it), its id, an open file; the
            // structures live across the call.
            let ok = unsafe {
                MiniDumpWriteDump(
                    game.as_raw_handle() as HANDLE,
                    pid,
                    file.as_raw_handle() as HANDLE,
                    ty,
                    &exception,
                    std::ptr::null(),
                    &callback,
                )
            } != 0;
            let error = if ok { 0 } else { std::io::Error::last_os_error().raw_os_error().unwrap_or(0) };
            let big = filt.past;
            let bytes = file.metadata().map_or(0, |m| m.len());
            drop(file);
            if !ok || big {
                let _ = std::fs::remove_file(&path);
            }
            let what = if big {
                "failed (past the builder's cap)"
            } else if ok {
                "written locally"
            } else {
                "failed"
            };
            (
                (ok && !big).then_some(path),
                format!("{what} by the builder; bytes={bytes}; error={error}; not for sharing\n"),
            )
        }

        /// `path` made new (`CREATE_NEW`: never one already there, a link's or a hard link's) and not through a link
        /// at its end (`FILE_FLAG_OPEN_REPARSE_POINT`).
        #[cfg(not(feature = "xbox-console"))]
        fn create_new(path: &Path) -> Option<std::fs::File> {
            use std::os::windows::fs::OpenOptionsExt;
            use windows_sys::Win32::Storage::FileSystem::FILE_FLAG_OPEN_REPARSE_POINT;
            std::fs::OpenOptions::new()
                .read(true)
                .write(true)
                .create_new(true)
                .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT)
                .open(path)
                .ok()
        }

        /// `b` written whole at `offset` of `file`.
        #[cfg(not(feature = "xbox-console"))]
        fn write_at(file: &std::fs::File, mut b: &[u8], mut offset: u64) -> bool {
            use std::os::windows::fs::FileExt;
            while !b.is_empty() {
                match file.seek_write(b, offset) {
                    Ok(0) | Err(_) => return false,
                    Ok(n) => {
                        b = &b[n..];
                        offset += n as u64;
                    }
                }
            }
            true
        }

        #[cfg(not(feature = "xbox-console"))]
        fn new_file(path: &Path, bytes: &[u8]) -> bool {
            use std::io::Write;
            create_new(path).is_some_and(|mut f| f.write_all(bytes).is_ok())
        }

        /// What the dump's callback reads: the crashing thread, the dump's file, and whether a write would have passed
        /// the cap.
        #[cfg(not(feature = "xbox-console"))]
        struct Filter<'a> {
            only: u32,
            file: &'a std::fs::File,
            past: bool,
        }

        /// The dump's filter: no extra memory; a module's data and code
        /// segments, CodeView and misc records left out. And the dump's writes, made here (`IoStartCallback` answered
        /// `S_FALSE`), each within [`crate::sandbox_windows::DUMP_MAX`]: the first that would pass it fails the dump.
        #[cfg(not(feature = "xbox-console"))]
        unsafe extern "system" fn filter(
            param: *mut core::ffi::c_void,
            input: *const MINIDUMP_CALLBACK_INPUT,
            output: *mut MINIDUMP_CALLBACK_OUTPUT,
        ) -> i32 {
            // SAFETY: dbghelp's structures for this call; `param` the dump's Filter, living across the dump.
            unsafe {
                let f = &mut *param.cast::<Filter<'_>>();
                let ty = std::ptr::addr_of!((*input).CallbackType).read_unaligned() as i32;
                let status = std::ptr::addr_of_mut!((*output).Anonymous.Status);
                if ty == IoStartCallback {
                    status.write_unaligned(1); // (S_FALSE: the writes come here)
                    return 1;
                }
                if ty == IoWriteAllCallback {
                    let io = std::ptr::addr_of!((*input).Anonymous.Io).read_unaligned();
                    let ok = if crate::sandbox_windows::dump_write_fits(io.Offset, io.BufferBytes) {
                        let b = std::slice::from_raw_parts(io.Buffer.cast::<u8>(), io.BufferBytes as usize);
                        write_at(f.file, b, io.Offset)
                    } else {
                        f.past = true;
                        false
                    };
                    status.write_unaligned(if ok { 0 } else { 0x8000_4005_u32 as i32 }); // (E_FAIL)
                    return 1;
                }
                if ty == IoFinishCallback {
                    status.write_unaligned(0);
                    return 1;
                }
                if ty == IncludeThreadCallback {
                    // (the crashing thread's stack alone: the game's thousand others would make the dump gigabytes)
                    let id = std::ptr::addr_of!((*input).Anonymous.IncludeThread.ThreadId).read_unaligned();
                    return i32::from(id == f.only);
                }
                if ty == ModuleCallback {
                    let flags = std::ptr::addr_of_mut!((*output).Anonymous.ModuleWriteFlags);
                    let keep =
                        !((ModuleWriteDataSeg | ModuleWriteCodeSegs | ModuleWriteCvRecord | ModuleWriteMiscRecord)
                            as u32);
                    flags.write_unaligned(flags.read_unaligned() & keep);
                }
                if ty == MemoryCallback { 0 } else { 1 }
            }
        }
    }

    /// The grants added this start written to the record (a start that failed half way too).
    fn record_added(path: Option<&str>, dir: Option<&str>, added: &[(Access, String)], said: &mut Vec<String>) {
        if added.is_empty() {
            return;
        }
        let (Some(path), Some(dir)) = (path, dir) else {
            said.push("sandbox: no %LOCALAPPDATA% to record the grants in: sandbox-revoke will not know them".into());
            return;
        };
        let mut r = read_record(path).unwrap_or_default();
        for (a, p) in added {
            if r.grants.iter().any(|(ra, rp)| ra == a && same(rp, p)) {
                continue;
            }
            if r.grants.len() >= super::RECORD_MAX {
                said.push(format!(
                    "sandbox: the grants' record is full: {p} is not in it, and sandbox-revoke will not take it back"
                ));
                continue;
            }
            r.grants.push((*a, p.clone()));
        }
        if write_record(path, dir, &r) {
            said.push(format!(
                "sandbox: {} grants added this start, recorded in {path} (longshot-builder sandbox-revoke takes them back)",
                added.len()
            ));
        } else {
            said.push(format!(
                "sandbox: the grants could not be recorded in {path}: sandbox-revoke will not know them"
            ));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The builder's lines as the game logs them: all when they fit; when they do not, a last line says how many were
    /// left out, so a grant missing from a player's log is not taken for one the builder did not make.
    #[test]
    fn a_cut_note_says_it_was_cut() {
        let few: Vec<String> = (0..3).map(|i| format!("sandbox: line {i}")).collect();
        assert_eq!(note_lines(&few), few, "all of a note that fits");
        let many: Vec<String> = (0..400).map(|i| format!("sandbox: allowed file-read C:\\folder {i:03}")).collect();
        let note = note_lines(&many);
        assert!(note.iter().map(|l| l.len() + 1).sum::<usize>() <= NOTE_MAX, "the note fits in NOTE_MAX");
        let last = note.last().expect("lines");
        let kept = note.len() - 1;
        assert_eq!(note[..kept], many[..kept], "the first lines, in order");
        assert!(
            last.starts_with("sandbox: ") && last.contains(&format!("{} more lines", many.len() - kept)),
            "the last line says how many were left out: {last:?}"
        );
    }

    /// A cut note keeps its warnings and what was not granted, wherever they were said and past a line too long for it.
    #[test]
    fn a_cut_note_keeps_its_warnings() {
        let mut said: Vec<String> =
            (0..60).map(|k| format!("sandbox: Vulkan layer VK_LAYER_{k} is on {}", "x".repeat(200))).collect();
        said.push("sandbox: not granted: C:\\x\\l.dll (error 5)".into());
        said.push("sandbox: WARNING: files on E: are not protected from mods".into());
        for long in [false, true] {
            if long {
                said.insert(0, format!("sandbox: not granted: {}", "y".repeat(7000)));
            }
            let note = note_lines(&said);
            assert!(note.iter().any(|l| l.starts_with("sandbox: WARNING: files on E:")), "the warning is kept");
            assert!(note.iter().any(|l| l.contains("l.dll (error 5)")), "what was not granted is kept");
            assert!(note.last().unwrap().contains(&format!("{} more lines", said.len() - (note.len() - 1))));
            assert!(note.iter().map(|l| l.len() + 1).sum::<usize>() <= NOTE_MAX);
        }
    }

    /// The ProgramData folder handed to the game: a drive's whole path alone, in the plan's form (#3085).
    #[test]
    fn program_data_is_a_drive_s_whole_path_alone() {
        assert_eq!(program_data_value(Some(r"C:\ProgramData")).as_deref(), Some(r"C:\ProgramData"));
        assert_eq!(program_data_value(Some(r"d:\Datos de programa\")).as_deref(), Some(r"D:\Datos de programa"));
        for bad in [r"\\server\share\ProgramData", "ProgramData", r"C:\a\..\b", "", "C:\\Pro\tgramData"] {
            assert_eq!(program_data_value(Some(bad)), None, "{bad:?}");
        }
        assert_eq!(program_data_value(None), None);
    }

    /// The player's DLSS folder handed to the game: under their own LOCALAPPDATA, a drive's whole path alone.
    #[test]
    fn the_dlss_folder_is_under_the_players_own() {
        let got = ngx_value(Some(r"C:\Users\p\AppData\Local"));
        assert_eq!(got.as_deref(), Some(r"C:\Users\p\AppData\Local\Longshot\ngx"));
        for bad in [Some(r"\\server\share"), Some(""), None] {
            assert_eq!(ngx_value(bad), None, "{bad:?}");
        }
    }

    /// A portable launcher's record is in its data folder; one on a share has the per-user one.
    #[test]
    fn a_portable_record_is_in_the_portable_folder() {
        let local = Some(r"C:\Users\p\AppData\Local");
        let dir = |p: Option<&str>| record_path_for(p, local).map(|(_, d)| d).unwrap();
        assert_eq!(dir(Some(r"E:\Longshot\data")), r"E:\Longshot\data\sandbox");
        assert_eq!(dir(Some(r"\\nas\Longshot\data")), r"C:\Users\p\AppData\Local\Longshot\sandbox");
        assert_eq!(dir(None), r"C:\Users\p\AppData\Local\Longshot\sandbox");
        assert_eq!(dump_dir_in(Some(r"E:\Longshot\data"), local).unwrap(), r"E:\Longshot\data\sandbox\dumps");
    }

    /// A dump's writes stop at the cap, checked as they are made (never a file past it written first).
    #[test]
    fn a_dump_s_writes_stop_at_the_cap() {
        assert!(dump_write_fits(0, 4096) && dump_write_fits(DUMP_MAX - 10, 10));
        assert!(!dump_write_fits(DUMP_MAX - 10, 11) && !dump_write_fits(DUMP_MAX, 1));
        assert!(!dump_write_fits(u64::MAX, 2), "no overflow");
    }

    /// A file every AppContainer may read and run (OBS's hook, by its own installer) is known as one, also when this
    /// account may not change its permissions; one they may only write, or not reach at all, is not.
    #[cfg(windows)]
    #[test]
    fn a_file_every_container_reads_is_known() {
        let f = std::env::temp_dir().join(format!("l-sbx-packages-{}.dll", std::process::id()));
        std::fs::write(&f, "x").unwrap();
        let real = std::fs::canonicalize(&f).unwrap(); // (TEMP may be a short name)
        let p = real.to_str().unwrap().trim_start_matches(r"\\?\");
        let give = |what: &str| {
            let r = std::process::Command::new("icacls").arg(p).args(["/grant:r", what]).output().unwrap();
            assert!(r.status.success(), "{what}");
        };
        assert!(!os::every_container_reads_for_test(p), "no entry for them");
        give("*S-1-15-2-1:(W)");
        assert!(!os::every_container_reads_for_test(p), "written alone");
        give("*S-1-15-2-1:(RX)");
        assert!(os::every_container_reads_for_test(p), "read and run");
        std::fs::remove_file(&f).unwrap();
        assert!(!os::every_container_reads_for_test(p), "not there");
    }

    /// The confined game starts no process: its start asks Windows to refuse any (the restart, the browser's open and
    /// the performance summaries are the builder's); an unconfined one is as before.
    #[test]
    fn the_confined_game_starts_no_process() {
        assert_eq!(child_policy(true), Some(0x1), "PROCESS_CREATION_CHILD_PROCESS_RESTRICTED");
        assert_eq!(child_policy(false), None);
        let host = std::fs::read_to_string(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../host/hos_close.c")).unwrap();
        assert!(!host.contains("CreateProcessW("), "the game never starts itself again: the builder does");
    }

    /// The builder dumps the game for a crash's code alone, in a folder of its own under the record's, never granted.
    #[test]
    fn the_builder_s_crash_dump() {
        assert!(dump_is_crash(0xC000_0005) && dump_is_crash(0xC000_0409) && dump_is_crash(0xE06D_7363));
        assert!(!dump_is_crash(0x8000_0003) && !dump_is_crash(0x4001_0006) && !dump_is_crash(0) && !dump_is_crash(1));
        let dir = dump_dir_in(None, Some(r"C:\Users\p\AppData\Local")).unwrap();
        assert_eq!(dir, r"C:\Users\p\AppData\Local\Longshot\sandbox\dumps");
        let mut i = plan::Input {
            game_dir: Some(r"C:\Games\Longshot".into()),
            record_dir: record_path_in(Some(r"C:\Users\p\AppData\Local")).map(|(_, d)| d),
            ..plan::Input::default()
        };
        i.nfc_dir = Some(dir.clone());
        i.shader_store = Some(format!(r"{dir}\x"));
        let (_, p) = plan::plan(&i);
        assert!(!p.live().any(|g| under(&g.path, &dir)), "the dumps' folder never granted");
    }

    #[test]
    fn paths_take_the_plans_form() {
        assert_eq!(path_norm("c:/Games//Longshot/").as_deref(), Some(r"C:\Games\Longshot"));
        assert_eq!(path_norm(r"\\?\D:\x").as_deref(), Some(r"D:\x"));
        assert_eq!(path_norm(r"C:\").as_deref(), Some(r"C:\"));
        assert_eq!(path_norm(r"C:\Games\Longshot").as_deref(), Some(r"C:\Games\Longshot"));
        assert_eq!(path_norm("C:\\Users\\J\u{f6}rg\\x").as_deref(), Some("C:\\Users\\J\u{f6}rg\\x"), "UTF-8 kept");
        for bad in [
            r"\\nas\share",
            "relative",
            "C:Games",
            r"C:\a\..\b",
            r"C:\a\.\b",
            r"C:\a.\b",
            r"C:\a \b",
            r"C:\a:b",
            "C:\\a\"b",
            r"C:\Games\*",
            r"C:\Games\x.",
            r"C:\Games\x ",
            "C:\\Games\\a\nb",
        ] {
            assert_eq!(path_norm(bad), None, "{bad}");
        }
        assert!(under(r"C:\Games\Longshot\bin", r"c:\games"));
        assert!(under(r"C:\x", r"C:\"));
        assert!(!under(r"C:\Gamesx", r"C:\Games"));
        assert!(same(r"C:\A", r"c:\a"));
    }

    #[test]
    fn the_record_reads_back_what_it_writes_and_refuses_anything_else() {
        let r = Record { grants: vec![(Access::Read, r"C:\G\bin".into()), (Access::FileWrite, r"C:\U\x.txt".into())] };
        assert_eq!(Record::read(&r.write()), Some(r.clone()));
        assert_eq!(Record::read("# longshot sandbox grants 2\n").map(|r| r.grants.len()), Some(0));
        for bad in [
            "# longshot sandbox grants 1\n",
            "# longshot sandbox grants 2\ngrant\tread\tC:\\G",
            "# longshot sandbox grants 2\ngrant\tall\tC:\\G\n",
            "# longshot sandbox grants 2\ngrant\tread\tc:\\G\n",
            "# longshot sandbox grants 2\ngrant\tread\tC:\\\n",
            "# longshot sandbox grants 2\nsid\tS-1-15-2-1\n",
        ] {
            assert_eq!(Record::read(bad), None, "{bad:?}");
        }
        let mut r = r;
        assert_eq!(r.keep(&[r"C:\U".into()]), 0, "a grant below a never folder stays");
        assert_eq!(r.keep(&[r"C:\U\x.txt".into()]), 1, "a grant at one goes");
        assert_eq!(r.grants.len(), 1);
        assert_eq!(r.keep(&[r"C:\G\bin\deeper".into()]), 1, "a grant above a never folder goes too");

        // (tests/test_sandbox_windows.py's hostile records, each refused whole)
        let head = RECORD_HEAD;
        for body in [
            "sid\tS-1-15-2-1\ngrant\tread\tC:\\G\n",
            "grant\tread\tC:\\G\r\n",
            "grant\tall\tC:\\G\n",
            "grant\tread\tGames\n",
            "grant\twrite\tC:\\G\\..\\Windows\n",
            "grant\twrite\tC:\\\n",
            "grant\tread\tc:/G\n",
            "grant\tread\tC:\\G\tx\n",
            "grant\tread\t\\\\nas\\G\n",
            "revoke\tC:\\G\n",
            "grant\tread\tC:\\G",
            "gra\0nt\tread\tC:\\G\n",
        ] {
            assert_eq!(Record::read(&format!("{head}{body}")), None, "{body:?}");
        }
        assert!(Record::read(&format!("{head}grant\tread\tC:\\G\n")).is_some(), "a small good one");
        assert_eq!(Record::read("# longshot sandbox grants 3\ngrant\tread\tC:\\G\n"), None, "another head");
        let many: String = (0..=RECORD_MAX).map(|i| format!("grant\tread\tC:\\G{i}\n")).collect();
        assert_eq!(Record::read(&format!("{head}{many}")), None, "too many grants");
        // (the never list holds for what a record names: nothing at or above the player's own folders is taken back)
        let text = format!(
            "{head}grant\tread\tC:\\Users\ngrant\twrite\tC:\\Users\\p\n\
             grant\tread\tC:\\Users\\p\\AppData\\Local\\Packages\\other.app\ngrant\tread\tC:\\Games\\Longshot\n\
             grant\twrite\tC:\\Users\\p\\AppData\\Local\\Longshot\n"
        );
        let never = [r"C:\Users\p", r"C:\Users\p\AppData\Local", r"C:\Users\p\AppData\Local\Longshot\sandbox"]
            .map(String::from);
        let mut back = Record::read(&text).expect("read");
        assert_eq!((back.grants.len(), back.keep(&never)), (5, 3));
        let kept: Vec<&str> = back.grants.iter().map(|(_, p)| p.as_str()).collect();
        assert_eq!(kept, [r"C:\Users\p\AppData\Local\Packages\other.app", r"C:\Games\Longshot"]);
        let mut all = Record::read(&text).expect("read");
        assert_eq!(all.keep(&[]), 0, "no never list: all kept");
    }

    #[test]
    fn the_record_s_folder_and_a_failed_grant() {
        let r = |l: Option<&str>| record_path_in(l).map(|(_, d)| d);
        assert_eq!(r(Some(r"C:\Users\p\AppData\Local")).as_deref(), Some(r"C:\Users\p\AppData\Local\Longshot\sandbox"));
        assert_eq!(r(Some("c:/Users/p/AppData/Local/")).as_deref(), Some(r"C:\Users\p\AppData\Local\Longshot\sandbox"));
        assert!(r(None).is_none() && r(Some("")).is_none() && r(Some(r"\\nas\p")).is_none());
        assert_eq!(
            grant_failed(Access::FileRead, true, 5),
            GrantFailed::Fail,
            "a program file refused: the start ends"
        );
        assert_eq!(grant_failed(Access::FileRead, false, 5), GrantFailed::Say, "a program file not there: said");
        for a in [Access::Read, Access::Write, Access::FileRead] {
            assert_eq!(grant_failed(a, true, 50), GrantFailed::NoAcls, "FAT32/exFAT: skipped, confined anyway");
        }
        assert_eq!(grant_failed(Access::Write, true, 5), GrantFailed::Fail, "a folder there refused: the start ends");
        assert_eq!(grant_failed(Access::Write, false, 5), GrantFailed::Say, "a folder not there: said");
    }

    #[test]
    fn arguments_are_quoted_as_the_c_runtime_reads_them() {
        let mut s = String::new();
        for a in [r"C:\Program Files\Longshot\bin\longshot-game.exe", "--user", "", r#"a"b"#, r"tail\"] {
            quote_arg(a, &mut s);
        }
        assert_eq!(s, r#""C:\Program Files\Longshot\bin\longshot-game.exe" --user "" "a\"b" tail\"#);
        let mut s = String::new();
        quote_arg(r"with space\", &mut s);
        assert_eq!(s, r#""with space\\""#);
    }

    #[test]
    fn the_loader_statuses_are_the_diags() {
        assert!(loader_status(0xC000_0142).is_some());
        assert!(loader_status(0).is_none() && loader_status(72).is_none());
    }

    /// A grant's ACL is opened once, on the path itself: a real folder opens; a short name (its real path another) or a
    /// link does not.
    #[cfg(windows)]
    #[test]
    fn a_grant_s_acl_is_opened_on_its_real_path_alone() {
        let dir = std::env::temp_dir().join(format!("l83-acl-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let real = std::fs::canonicalize(&dir).unwrap();
        let real = path_norm(real.to_str().unwrap()).unwrap();
        assert!(os::open_acl_for_test(&real), "{real}");
        let link = format!("{real}-link");
        if std::os::windows::fs::symlink_dir(&real, &link).is_ok() {
            assert!(!os::open_acl_for_test(&link), "a symbolic link refused");
            let _ = std::fs::remove_dir(&link);
        }
        if let Some(short) = std::env::var("ProgramFiles").ok().filter(|p| p.contains(' ')) {
            let short = short.replace("Program Files", "PROGRA~1");
            assert!(!os::open_acl_for_test(&short), "a short name refused");
        }
        let _ = std::fs::remove_dir(&dir);
    }

    /// A folder granted with files in it already: each holds the container's ACE, inherited (Windows pushes it down).
    #[cfg(windows)]
    #[test]
    fn a_grant_reaches_what_its_folder_holds_already() {
        let dir = std::env::temp_dir().join(format!("l83-inherit-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join("old.txt"), "x").unwrap();
        let real = path_norm(std::fs::canonicalize(&dir).unwrap().to_str().unwrap()).unwrap();
        assert!(os::child_inherits_for_test(&real, &format!(r"{real}\old.txt")), "the file already there inherits it");
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// The game's handles are not left inheritable: a process the builder starts later takes none of them.
    #[cfg(windows)]
    #[test]
    fn the_game_s_handles_are_not_left_inheritable() {
        #[cfg(not(feature = "xbox-console"))]
        use std::os::windows::io::AsRawHandle;
        let (r, w) = std::io::pipe().unwrap();
        let hs = [r.as_raw_handle(), w.as_raw_handle()];
        let flags = os::inherit_flag_for_test;
        for h in hs {
            os::inheritable_for_test(h);
            assert_ne!(flags(h), 0);
        }
        os::uninherit_for_test(&hs);
        assert!(hs.iter().all(|&h| flags(h) == 0), "not inheritable after the start");
    }

    #[cfg(windows)]
    #[test]
    fn only_the_pads_slot_s_first_greeting_takes_the_pads() {
        use super::os::serve::{Caps, PADS, hello};
        let caps = Caps { pads: true, files: true };
        let mut pads = 1u32.to_le_bytes().to_vec();
        pads.extend_from_slice(&12u32.to_le_bytes());
        let (r, back, dedicated) = hello(&pads, true, PADS, caps);
        assert_eq!((r, dedicated), (0, true));
        assert_eq!(u32::from_le_bytes(back[4..8].try_into().unwrap()), 1 << 1 | 1 << 12 | 1 << 13);
        assert_eq!(hello(&pads, false, PADS, caps).0, 2, "not after the first message");
        assert_eq!(hello(&pads, true, 1, caps).0, 2, "not on the files' slot");
        let (r, _, dedicated) = hello(&1u32.to_le_bytes(), true, 1, Caps { pads: false, files: false });
        assert_eq!((r, dedicated), (0, false));
        assert_eq!(hello(&2u32.to_le_bytes(), true, 1, caps).0, 1, "another version breaks the form");
        assert_eq!(hello(&[1, 0, 0, 0, 0], true, 1, caps).0, 1);
    }
}
