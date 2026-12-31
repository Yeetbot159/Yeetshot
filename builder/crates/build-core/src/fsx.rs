//! File operations a build must make safe against a stopped run, a full disk, a second program in the folder.
//!
//! A file the build writes is whole or not there: it is written beside its place and renamed over it
//! ([`write_atomic`]), so a run stopped half way never leaves half a file that the next one takes for done (the lift's
//! "cut short" checks exist because of that). A file that is the same as before is not touched ([`write_if_changed`]),
//! so its date stays and nothing that depends on it is rebuilt.

use crate::Result;
use crate::error::IoContext;
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};

/// `path`'s parent, made if it is missing.
fn parent_made(path: &Path) -> Result<()> {
    match path.parent().filter(|p| !p.as_os_str().is_empty()) {
        Some(dir) => fs::create_dir_all(dir).at(dir),
        None => Ok(()),
    }
}

/// The temporary name `path` is written to before it takes its place: beside it, so the rename stays on one drive;
/// this process's and this call's own, so two writers (two builds, two threads) never share one.
pub fn temporary(path: &Path) -> PathBuf {
    static NEXT: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let n = NEXT.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    let mut name = path.file_name().map(|n| n.to_os_string()).unwrap_or_default();
    name.push(format!(".{}-{n}.tmp", std::process::id()));
    path.with_file_name(name)
}

/// (Windows) A file's identity as one number, never 0: its volume's serial and its 128-bit file id ([`same_file`]'s)
/// hashed (FNV-1a), following links; `None` where the file system gives none.
#[cfg(windows)]
#[must_use]
pub fn file_key(path: &Path) -> Option<u64> {
    let (volume, id) = crate::sys::file_id(path)?;
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for b in volume.to_le_bytes().iter().chain(&id) {
        h = (h ^ u64::from(*b)).wrapping_mul(0x0100_0000_01b3);
    }
    Some(h.max(1))
}

/// Whether `a` and `b` are one file (the same file id: a hard link of it, or the same path by another spelling).
pub fn same_file(a: &Path, b: &Path) -> bool {
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        match (fs::metadata(a), fs::metadata(b)) {
            (Ok(x), Ok(y)) => x.dev() == y.dev() && x.ino() == y.ino(),
            _ => false,
        }
    }
    #[cfg(windows)]
    {
        // (std tells no file id on Windows: the volume's serial and the file's 128-bit id, which ReFS needs whole. A
        // file system that gives none: the same path, however spelled)
        match (crate::sys::file_id(a), crate::sys::file_id(b)) {
            (Some(x), Some(y)) => x == y,
            _ => matches!((fs::canonicalize(a), fs::canonicalize(b)), (Ok(x), Ok(y)) if x == y),
        }
    }
    #[cfg(not(any(unix, windows)))]
    {
        // (no file id: the same path, however spelled)
        matches!((fs::canonicalize(a), fs::canonicalize(b)), (Ok(x), Ok(y)) if x == y)
    }
}

/// `read` done, and again while Windows says it is out of memory or resources for it: a Series S that links the game has none
/// left for a moment (ERROR_NO_SYSTEM_RESOURCES, os error 1450), and a build an hour long ended on the one file read then
/// (issue 24). The link takes 2 to 8 minutes there, so this waits for longer than one; all of a run's waits together have an end.
pub fn patient<T>(read: impl FnMut() -> std::io::Result<T>) -> std::io::Result<T> {
    static WAITED: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    patient_with(
        read,
        |e| cfg!(any(windows, test)) && e.raw_os_error().is_some_and(out_of_resources),
        &WAITED,
        15 * 60 * 1000,
    )
}

/// The temporary file `tmp` made by `make`, as [`patient`] tries it: what a refused try left of it goes before the next, and
/// after the last.
fn made<T>(tmp: &Path, mut make: impl FnMut() -> std::io::Result<T>) -> std::io::Result<T> {
    patient(|| {
        make().inspect_err(|_| {
            let _ = fs::remove_file(tmp);
        })
    })
}

/// [`patient`] for the errors `passes` says will pass, `waited` (ms so far) held under `most`.
fn patient_with<T>(
    mut read: impl FnMut() -> std::io::Result<T>,
    passes: impl Fn(&std::io::Error) -> bool,
    waited: &std::sync::atomic::AtomicU64,
    most: u64,
) -> std::io::Result<T> {
    use std::sync::atomic::Ordering::Relaxed;
    let mut wait = 100;
    loop {
        match read() {
            Err(e) if passes(&e) && waited.load(Relaxed) < most => {
                std::thread::sleep(std::time::Duration::from_millis(wait));
                waited.fetch_add(wait, Relaxed);
                wait = (wait * 2).min(5000);
            }
            done => return done,
        }
    }
}

/// The Windows errors of a system out of memory or resources for now: ERROR_NOT_ENOUGH_MEMORY (8), ERROR_NO_SYSTEM_RESOURCES
/// (1450), ERROR_NONPAGED_SYSTEM_RESOURCES (1451), ERROR_PAGED_SYSTEM_RESOURCES (1452), ERROR_WORKING_SET_QUOTA (1453),
/// ERROR_COMMITMENT_LIMIT (1455), ERROR_NOT_ENOUGH_QUOTA (1816).
fn out_of_resources(code: i32) -> bool {
    matches!(code, 8 | 1450..=1453 | 1455 | 1816)
}

/// The entries of the folder `dir`, read whole ([`patient`]).
pub fn listing(dir: &Path) -> std::io::Result<Vec<fs::DirEntry>> {
    patient(|| fs::read_dir(dir)?.collect())
}

/// `from` renamed to `to` (over it, if it is there). On Windows an antivirus or the search indexer opening a file
/// just written refuses its rename for a moment (access denied, a sharing violation): tried again for about two
/// seconds, backing off, before the error is said. Out of resources: [`patient`].
pub fn rename(from: &Path, to: &Path) -> std::io::Result<()> {
    let mut wait = std::time::Duration::from_millis(10);
    let mut tries = 0;
    loop {
        match patient(|| fs::rename(from, to)) {
            Err(e) if cfg!(windows) && tries < 8 && transient(&e) => {
                std::thread::sleep(wait);
                wait *= 2;
                tries += 1;
            }
            done => return done,
        }
    }
}

/// An error a Windows rename gives while another program has the file open for a moment: ERROR_ACCESS_DENIED (5),
/// ERROR_SHARING_VIOLATION (32), ERROR_LOCK_VIOLATION (33).
fn transient(e: &std::io::Error) -> bool {
    matches!(e.raw_os_error(), Some(5 | 32 | 33))
}

/// `bytes` written to `path` whole: to a temporary file beside it, flushed to the disk, then renamed over it.
pub fn write_atomic(path: &Path, bytes: &[u8]) -> Result<()> {
    parent_made(path)?;
    let tmp = temporary(path);
    made(&tmp, || {
        // (create_new: a name of this call's own, never a link someone left at it followed)
        let mut f = fs::OpenOptions::new().write(true).create_new(true).open(&tmp)?;
        f.write_all(bytes)?;
        f.sync_all()
    })
    .at(path)?;
    rename(&tmp, path).map_err(|e| {
        let _ = fs::remove_file(&tmp);
        crate::Error::io(path, e)
    })
}

/// `bytes` written to `path` whole, as [`write_atomic`] but not flushed to the disk first: for many small files a
/// cache can lose (the object store's manifests), where a flush each would cost seconds.
pub fn write_replace(path: &Path, bytes: &[u8]) -> Result<()> {
    parent_made(path)?;
    let tmp = temporary(path);
    made(&tmp, || fs::OpenOptions::new().write(true).create_new(true).open(&tmp)?.write_all(bytes)).at(path)?;
    rename(&tmp, path).map_err(|e| {
        let _ = fs::remove_file(&tmp);
        crate::Error::io(path, e)
    })
}

/// `bytes` written to `path` only if it holds something else (or nothing): whether it was written.
pub fn write_if_changed(path: &Path, bytes: &[u8]) -> Result<bool> {
    match fs::read(path) {
        Ok(old) if old == bytes => Ok(false),
        _ => write_atomic(path, bytes).map(|()| true),
    }
}

/// A folder and everything under it removed; nothing to do if it is not there.
pub fn remove_tree(path: &Path) -> Result<()> {
    crate::doing::at("removing", path);
    match fs::remove_dir_all(path) {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(crate::Error::io(path, e)),
        _ => Ok(()),
    }
}

/// A file removed; nothing to do if it is not there.
pub fn remove_file(path: &Path) -> Result<()> {
    match fs::remove_file(path) {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(crate::Error::io(path, e)),
        _ => Ok(()),
    }
}

/// `path` removed now, or later: whether it is gone now (nothing there: gone). A file a running program holds
/// (Windows: an old exe) stays; Windows is asked to remove it when the PC restarts, which it does only for an
/// administrator, so for a player it is the next build that removes it (the game folder's sweep of `.old` files).
pub fn remove_or_later(path: &Path) -> bool {
    match fs::remove_file(path) {
        Ok(()) => true,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => true,
        Err(_) => {
            let _ = crate::sys::delete_at_restart(path);
            false
        }
    }
}

/// How a file got to its place.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Placed {
    /// A hard link to the source (the same data, no copy).
    Linked,
    /// A copy.
    Copied,
}

/// `from` hard-linked at `to`, or copied where a link is refused (another drive, a file system without links, a
/// sandbox): the romfs in a game folder is linked to the unpacked one, not copied (26 GB). Made beside `to` and
/// renamed over it, so `to` is never removed first: when it is `from` itself (or a link of it) nothing is done, and
/// the source's data is never lost however the two paths are spelled.
pub fn link_or_copy(from: &Path, to: &Path) -> Result<Placed> {
    parent_made(to)?;
    if same_file(from, to) {
        return Ok(Placed::Linked);
    }
    let tmp = temporary(to);
    let how = match patient(|| fs::hard_link(from, &tmp)) {
        Ok(()) => Placed::Linked,
        Err(_) => {
            made(&tmp, || fs::copy(from, &tmp)).at(to)?;
            Placed::Copied
        }
    };
    rename(&tmp, to).map_err(|e| {
        let _ = fs::remove_file(&tmp);
        crate::Error::io(to, e)
    })?;
    Ok(how)
}

/// The one rule for a name a list, an archive or a note gives: the carried sources' members, the tools' archives,
/// tools.lock's folders and the game folder's installed note.
pub use build_tools::paths::{link_inside, relative_ok, through_link};

/// Each file under `dir` (not a folder), as its path relative to `dir`, its entry in its folder's listing and its path.
fn walk_files(
    base: &Path,
    dir: &Path,
    each: &mut dyn FnMut(PathBuf, &fs::DirEntry, &Path) -> Result<()>,
) -> Result<()> {
    for entry in listing(dir).at(dir)? {
        let path = entry.path();
        let kind = entry.file_type().at(&path)?;
        if kind.is_dir() {
            walk_files(base, &path, each)?;
        } else {
            each(path.strip_prefix(base).unwrap_or(&path).to_path_buf(), &entry, &path)?;
        }
    }
    Ok(())
}

/// Every file under `dir`, relative to it, sorted (a stable order: what the caches and the lists are made from).
pub fn files_under(dir: &Path) -> Result<Vec<PathBuf>> {
    let mut out = Vec::new();
    walk_files(dir, dir, &mut |rel, _, _| {
        out.push(rel);
        Ok(())
    })?;
    out.sort();
    Ok(out)
}

/// [`files_under`], each with the metadata `fs::metadata` gives it (a link's target's). The size and time come from the
/// folder's own listing, which Windows gives with the names: a file is not opened for them, as it was by a `metadata` of
/// each path (a tree of tens of thousands of files took seconds on a PC that had not read it lately, and an antivirus
/// program saw each open).
pub fn files_under_with_metadata(dir: &Path) -> Result<Vec<(PathBuf, fs::Metadata)>> {
    let mut out = Vec::new();
    walk_files(dir, dir, &mut |rel, entry, path| {
        let meta = if entry.file_type().at(path)?.is_symlink() {
            fs::metadata(path).at(path)?
        } else {
            entry.metadata().at(path)?
        };
        out.push((rel, meta));
        Ok(())
    })?;
    out.sort_by(|a, b| a.0.cmp(&b.0));
    Ok(out)
}

/// A tree of files placed under `to` as it is under `from`, each linked where it can be, else copied.
pub fn link_tree(from: &Path, to: &Path) -> Result<Placed> {
    let mut how = Placed::Linked;
    for rel in files_under(from)? {
        if link_or_copy(&from.join(&rel), &to.join(&rel))? == Placed::Copied {
            how = Placed::Copied;
        }
    }
    Ok(how)
}

/// A tree of files copied under `to` as it is under `from`.
pub fn copy_tree(from: &Path, to: &Path) -> Result<()> {
    for rel in files_under(from)? {
        let (src, dst) = (from.join(&rel), to.join(&rel));
        crate::doing::at("copying", &src);
        parent_made(&dst)?;
        patient(|| fs::copy(&src, &dst)).at(&dst)?;
    }
    Ok(())
}

/// How many names (hard links) the file `p` has, at least 1; links are not followed. 1 when it can't be read.
pub fn link_count(p: &Path, m: &fs::Metadata) -> u64 {
    #[cfg(unix)]
    {
        let _ = p;
        std::os::unix::fs::MetadataExt::nlink(m).max(1)
    }
    #[cfg(windows)]
    #[allow(unsafe_code)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        use std::os::windows::io::AsRawHandle;
        use windows_sys::Win32::Storage::FileSystem::{
            BY_HANDLE_FILE_INFORMATION, FILE_FLAG_BACKUP_SEMANTICS, FILE_FLAG_OPEN_REPARSE_POINT,
            GetFileInformationByHandle,
        };
        let _ = m;
        // (no access asked: reading the information needs none, and a file another program has open still opens)
        let Ok(f) = fs::OpenOptions::new()
            .access_mode(0)
            .custom_flags(FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT)
            .open(p)
        else {
            return 1;
        };
        // SAFETY: BY_HANDLE_FILE_INFORMATION is plain data, valid all zero.
        let mut info: BY_HANDLE_FILE_INFORMATION = unsafe { std::mem::zeroed() };
        // SAFETY: the handle is the open file's, and info is a BY_HANDLE_FILE_INFORMATION to fill.
        if unsafe { GetFileInformationByHandle(f.as_raw_handle() as _, &mut info) } == 0 {
            return 1;
        }
        u64::from(info.nNumberOfLinks).max(1)
    }
    #[cfg(not(any(unix, windows)))]
    {
        let _ = (p, m);
        1
    }
}

/// `to` (an empty file) made a copy-on-write clone of `from` where the file system has them (Linux's FICLONE: Btrfs,
/// XFS, bcachefs): whether it was. Elsewhere false, and the caller copies the bytes.
pub fn reflink(from: &std::fs::File, to: &std::fs::File) -> bool {
    crate::sys::reflink(from, to)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("build-core-fsx-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn a_read_the_system_has_no_resources_for_is_tried_again() {
        use std::io::Error;
        use std::sync::atomic::AtomicU64;
        let passes = |e: &Error| e.raw_os_error().is_some_and(out_of_resources);
        let (mut asked, waited) = (0, AtomicU64::new(0));
        let mut busy = |times: i32, code: i32| {
            asked = 0;
            patient_with(
                || {
                    asked += 1;
                    if asked <= times { Err(Error::from_raw_os_error(code)) } else { Ok(asked) }
                },
                passes,
                &waited,
                400,
            )
        };
        assert_eq!(busy(2, 1450).unwrap(), 3, "issue 24: it passes once the linker is done");
        assert_eq!(busy(1, 5).unwrap_err().raw_os_error(), Some(5), "another error is said at once");
        assert_eq!(
            busy(i32::MAX, 1450).unwrap_err().raw_os_error(),
            Some(1450),
            "one that never passes is said in the end"
        );
        assert_eq!(busy(1, 1450).unwrap_err().raw_os_error(), Some(1450), "the waits of all the reads have one end");
    }

    #[test]
    fn files_with_their_metadata_are_the_files_and_what_metadata_says_of_each() {
        let d = scratch("with-metadata");
        fs::create_dir_all(d.join("a/b")).unwrap();
        fs::write(d.join("a/b/one"), b"1").unwrap();
        fs::write(d.join("two"), b"22").unwrap();
        #[cfg(unix)]
        std::os::unix::fs::symlink(d.join("two"), d.join("link")).unwrap();
        let found = files_under_with_metadata(&d).unwrap();
        assert_eq!(found.iter().map(|(p, _)| p.clone()).collect::<Vec<_>>(), files_under(&d).unwrap());
        for (rel, meta) in &found {
            let own = fs::metadata(d.join(rel)).unwrap();
            assert_eq!((meta.len(), meta.modified().unwrap()), (own.len(), own.modified().unwrap()), "{rel:?}");
        }
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn an_atomic_write_leaves_no_temporary_and_an_unchanged_file_is_not_written() {
        let d = scratch("atomic");
        let p = d.join("a/b.txt");
        write_atomic(&p, b"one").unwrap();
        assert_eq!(fs::read(&p).unwrap(), b"one");
        assert!(!write_if_changed(&p, b"one").unwrap());
        assert!(write_if_changed(&p, b"two").unwrap());
        assert_eq!(files_under(&d).unwrap(), [PathBuf::from("a/b.txt")]);
        fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    #[cfg(unix)]
    fn a_link_at_the_temporary_s_name_is_not_written_through() {
        let d = std::env::temp_dir().join(format!("build-core-fsx-tmp-link-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        let victim = d.join("victim");
        fs::write(&victim, b"theirs").unwrap();
        // (the next temporary's name, guessed and made a link to another file)
        let at = d.join("f");
        let next = temporary(&at);
        let name = next.file_name().unwrap().to_string_lossy().into_owned();
        let n: u64 = name.trim_end_matches(".tmp").rsplit('-').next().unwrap().parse().unwrap();
        // (the next few names: other tests take some of the count meanwhile)
        for k in n + 1..n + 64 {
            std::os::unix::fs::symlink(&victim, d.join(format!("f.{}-{k}.tmp", std::process::id()))).unwrap();
        }
        let _ = write_atomic(&at, b"ours");
        let _ = write_replace(&at, b"ours");
        assert_eq!(fs::read(&victim).unwrap(), b"theirs", "written through a link");
        fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn two_writers_never_share_a_temporary() {
        let p = Path::new("/x/runtime.dll");
        assert_ne!(temporary(p), temporary(p));
        assert_eq!(temporary(p).parent(), p.parent(), "beside its place: one drive");
    }

    #[test]
    fn a_link_over_its_own_source_keeps_the_data() {
        let d = scratch("self");
        let a = d.join("a");
        write_atomic(&a, b"data").unwrap();
        assert_eq!(link_or_copy(&a, &a).unwrap(), Placed::Linked);
        assert_eq!(fs::read(&a).unwrap(), b"data", "linking a file over itself lost it");
        let spelled = d.join("x/../a");
        fs::create_dir_all(d.join("x")).unwrap();
        link_or_copy(&a, &spelled).unwrap();
        assert_eq!(fs::read(&a).unwrap(), b"data");
        let b = d.join("b");
        link_or_copy(&a, &b).unwrap();
        link_or_copy(&a, &b).unwrap(); // (already a link of it)
        assert_eq!(fs::read(&b).unwrap(), b"data");
        write_atomic(&d.join("c"), b"other").unwrap();
        link_or_copy(&d.join("c"), &b).unwrap(); // (replaced whole)
        assert_eq!((fs::read(&b).unwrap(), fs::read(&a).unwrap()), (b"other".to_vec(), b"data".to_vec()));
        assert_eq!(files_under(&d).unwrap().len(), 3, "no temporary left");
        fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_tree_is_linked_or_copied_whole() {
        let d = scratch("tree");
        write_atomic(&d.join("src/x/1"), b"1").unwrap();
        write_atomic(&d.join("src/2"), b"2").unwrap();
        link_tree(&d.join("src"), &d.join("dst")).unwrap();
        copy_tree(&d.join("src"), &d.join("cp")).unwrap();
        for t in ["dst", "cp"] {
            assert_eq!(files_under(&d.join(t)).unwrap(), files_under(&d.join("src")).unwrap());
            assert_eq!(fs::read(d.join(t).join("x/1")).unwrap(), b"1");
        }
        fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_hard_link_is_the_same_file_and_a_copy_is_not() {
        let d = scratch("same");
        let (a, b, c) = (d.join("a"), d.join("b"), d.join("c"));
        fs::write(&a, b"x").unwrap();
        fs::hard_link(&a, &b).unwrap();
        fs::copy(&a, &c).unwrap();
        fs::create_dir_all(d.join("x")).unwrap();
        assert!(same_file(&a, &b) && same_file(&b, &a), "a hard link of it");
        assert!(same_file(&a, &a) && same_file(&a, &d.join("x/../a")), "the same path, however spelled");
        assert!(!same_file(&a, &c), "a copy");
        assert!(!same_file(&a, &d.join("missing")) && !same_file(&d.join("missing"), &d.join("missing")));
        fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_hard_linked_file_has_two_names() {
        let d = std::env::temp_dir().join(format!("fsx-links-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        let (a, b) = (d.join("a"), d.join("b"));
        fs::write(&a, b"x").unwrap();
        assert_eq!(link_count(&a, &fs::symlink_metadata(&a).unwrap()), 1);
        fs::hard_link(&a, &b).unwrap();
        assert_eq!(link_count(&a, &fs::symlink_metadata(&a).unwrap()), 2);
        assert_eq!(
            link_count(&d.join("missing"), &fs::symlink_metadata(&b).unwrap()).max(1),
            link_count(&d.join("missing"), &fs::symlink_metadata(&b).unwrap())
        );
        fs::remove_dir_all(&d).unwrap();
    }

    /// A write the system has no resources for (os error 1450) is made again, from nothing: what the refused try left of the
    /// temporary file would stop the next, which makes it new.
    #[test]
    fn a_refused_write_is_made_again_from_nothing() {
        let d = std::env::temp_dir().join(format!("fsx-refused-{}", std::process::id()));
        fs::create_dir_all(&d).unwrap();
        let tmp = d.join("f.tmp");
        let mut tries = 0;
        made(&tmp, || {
            let mut f = fs::OpenOptions::new().write(true).create_new(true).open(&tmp)?;
            tries += 1;
            f.write_all(b"half")?;
            if tries < 3 {
                return Err(std::io::Error::from_raw_os_error(1450));
            }
            f.write_all(b" and half")
        })
        .unwrap();
        assert_eq!((tries, fs::read(&tmp).unwrap()), (3, b"half and half".to_vec()));
        // (another error is the caller's at once, and leaves no file)
        fs::remove_file(&tmp).unwrap();
        let e = made(&tmp, || {
            fs::write(&tmp, b"half")?;
            Err::<(), _>(std::io::Error::from_raw_os_error(5))
        });
        assert!(e.is_err() && !tmp.exists());
        fs::remove_dir_all(&d).unwrap();
    }
}
