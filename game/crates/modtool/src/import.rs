//! `import`: a mod in the emulators' layout (a folder with `romfs/`, `exefs/` or `cheats/`, or a patch set in
//! `exefs_patches/<name>/`, and no manifest) converted into a manifest mod, for who wants one (it plays without:
//! `code_mods::plain_code` is its code). A patch set does not play without: its files are in no `exefs/`, so the build
//! reads them only from the converted mod.
//!
//! The folder `<name>` becomes `<profile>/mods/local~<slug>/` with:
//!
//! - a `mod.toml` made for it: the id `local/<slug>` (the manifest's ids are `owner/name`, so the `local/` owner the
//!   emulator mods had, not `local.<slug>`, which the manifest reader refuses), its name the folder's, version
//!   `1.0.0`, and the permission `exefs` when it has ExeFS patches (their code is the unsafe tier's, so the player
//!   accepts it as for any mod's patches); its `romfs/` needs no permission (a manifest mod's `romfs/` is served as
//!   an emulator mod's was);
//! - its `romfs/` and `exefs/` as they were (the folder names in lower case, as a manifest mod has them). A patch
//!   set's `.ips` and `.pchtxt`, which sit in the folder itself, are copied into that `exefs/`;
//! - not its `cheats/`: a manifest mod's cheats are not run (manifest.md: "A folder with `mod.toml` brings no code by
//!   the emulator path"), so they are left out and the result says so, as for any other file beside the three.
//!
//! The slug is the folder's name in lower case, each run of other characters written as one `-` (a run that starts
//! with `.` or `_`, as that), none at either end.

use std::path::{Path, PathBuf};

use crate::ops::OpError;

/// A local mod folder's import is not read into memory: its files are copied as they are walked. Large optimiser
/// mods (the combined texture and model pass) are several GB; the old 512 MB total was for the in-memory conversion.
pub const IMPORT_MAX: u64 = 16 << 30;

/// An emulator mod converted.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Converted {
    /// Its id, `local/<slug>`.
    pub id: String,
    /// Its folder's name in the profile's `mods/`.
    pub folder: String,
    /// The files made in memory (its `mod.toml`).
    pub files: Vec<(String, Vec<u8>)>,
    /// The files copied from the source folder: target path and source path.
    pub copies: Vec<(String, PathBuf)>,
    /// Whether it has ExeFS patches (code: a build applies them).
    pub exefs: bool,
    /// What of the folder was left out (`cheats`, other files), by their path in it.
    pub left_out: Vec<String>,
}

fn fail(p: &Path, e: impl std::fmt::Display) -> OpError {
    OpError::new("failed", format!("{}: {e}", p.display()))
}

/// The emulator-layout folder's parts this converts: its top folder's name in lower case.
fn part(name: &str) -> Option<&'static str> {
    match name.to_ascii_lowercase().as_str() {
        "romfs" => Some("romfs"),
        "exefs" => Some("exefs"),
        "cheats" => Some("cheats"),
        _ => None,
    }
}

/// Whether `dir` is an emulator mod: no manifest (`mod.toml`), and a `romfs`, `exefs` or `cheats` folder (any case),
/// or a patch set (`exefs_patches/<name>/` holding `.ips` or `.pchtxt` in the folder itself).
#[must_use]
pub fn is_emulator_mod(dir: &Path) -> bool {
    if dir.join(api::manifest::file::NAME).exists() {
        return false;
    }
    code_mods::is_patch_set(&code_mods::Fs, dir)
        || std::fs::read_dir(dir).is_ok_and(|r| {
            r.flatten()
                .any(|e| e.file_type().is_ok_and(|t| t.is_dir()) && part(&e.file_name().to_string_lossy()).is_some())
        })
}

/// The emulator mods at `root`: itself when it is one, and each folder in it that is one (sorted). In a mod's folder
/// only a patch set is one more: a pack with `romfs/` at its root and `atmosphere/exefs_patches/<name>/` is both.
pub fn find(root: &Path) -> Result<Vec<PathBuf>, OpError> {
    let mut found = Vec::new();
    let is_mod = is_emulator_mod(root);
    if is_mod {
        found.push(root.to_path_buf());
    }
    // (a patch set's files are in the folder itself: nothing in it is looked for)
    if !code_mods::is_patch_set(&code_mods::Fs, root) {
        walk(root, 1, is_mod, &mut found);
    }
    found.sort();
    if found.is_empty() {
        return Err(OpError::new(
            "not_found",
            format!(
                "{}: no mod in the emulators' layout (romfs, exefs, cheats, or atmosphere/exefs_patches/<name>, and no \
                 mod.toml) within {DEPTH} folders",
                root.display()
            ),
        ));
    }
    Ok(found)
}

/// How deep below the folder given mods are looked for: an emulator's `contents/<title id>/<name>/romfs` is at 3.
pub const DEPTH: usize = 4;

/// The emulator mods in `dir`'s folders, `depth` deep (links, dot folders and a manifest mod's folder never looked
/// in). In a mod's folder (`in_mod`) only patch sets are found, and its own `romfs/`, `exefs/` and `cheats/` are not
/// looked in.
fn walk(dir: &Path, depth: usize, in_mod: bool, out: &mut Vec<PathBuf>) {
    let Ok(read) = std::fs::read_dir(dir) else { return };
    for e in read.flatten() {
        let name = e.file_name().to_string_lossy().into_owned();
        if name.starts_with('.') || !e.file_type().is_ok_and(|t| t.is_dir()) || (in_mod && part(&name).is_some()) {
            continue;
        }
        let p = e.path();
        let set = code_mods::is_patch_set(&code_mods::Fs, &p);
        let is_mod = is_emulator_mod(&p);
        if is_mod && (set || !in_mod) {
            out.push(p.clone());
        }
        if !set && depth < DEPTH && !p.join(api::manifest::file::NAME).exists() {
            walk(&p, depth + 1, in_mod || is_mod, out);
        }
    }
}

/// The slug of a folder's name, as an id's part takes it: lower case, `a`-`z`, `0`-`9`, `.`, `_`, `-`, at most 64 bytes,
/// starting and ending with a letter or a digit, no two of `.` `_` `-` together.
#[must_use]
pub fn slug(name: &str) -> String {
    let mut s = String::new();
    for c in name.chars().map(|c| c.to_ascii_lowercase()) {
        if c.is_ascii_alphanumeric() {
            s.push(c);
        } else if s.ends_with(|last: char| last.is_ascii_alphanumeric()) {
            // (only the first of a run of other characters is written)
            s.push(if matches!(c, '.' | '_') { c } else { '-' });
        }
        if s.len() == 64 {
            break;
        }
    }
    let s = s.trim_end_matches(['.', '_', '-']);
    if s.is_empty() { "mod".into() } else { s.into() }
}

/// The mod's name: `name`, or (none) its folder's.
fn name_or_folder(dir: &Path, name: Option<&str>) -> String {
    name.map_or_else(|| dir.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default(), str::to_owned)
}

/// The id [`convert`] gives the emulator mod at `dir` named `name` (none: its folder's name), reading nothing:
/// `local/<slug>`.
#[must_use]
pub fn id_of(dir: &Path, name: Option<&str>) -> String {
    format!("local/{}", slug(&name_or_folder(dir, name)))
}

/// The emulator mod at `dir` converted into a manifest mod's files, named `name` (none: its folder's name).
pub fn convert(dir: &Path, name: Option<&str>) -> Result<Converted, OpError> {
    let name = name_or_folder(dir, name);
    let slug = slug(&name);
    let id = format!("local/{slug}");
    let all = build_core::fsx::files_under(dir).map_err(|e| fail(dir, e))?;
    let set = code_mods::is_patch_set(&code_mods::Fs, dir);
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let mut copies: Vec<(String, PathBuf)> = Vec::new();
    let mut left_out = Vec::new();
    let mut total = 0u64;
    for rel in all {
        let rel_s = rel.to_string_lossy().replace('\\', "/");
        let path = dir.join(&rel);
        let (top, rest) = rel_s.split_once('/').unwrap_or((rel_s.as_str(), ""));
        let meta = std::fs::symlink_metadata(&path).map_err(|e| fail(&path, e))?;
        // (a patch set's files sit in the folder, not in exefs/: they become the manifest mod's exefs/)
        let target = if set && rest.is_empty() && meta.is_file() && code_mods::patch_name(top) {
            format!("exefs/{top}")
        } else {
            match part(top) {
                Some(p @ ("romfs" | "exefs")) if !rest.is_empty() && meta.is_file() => format!("{p}/{rest}"),
                Some("cheats") => {
                    if !left_out.iter().any(|l| l == "cheats") {
                        left_out.push("cheats".into());
                    }
                    continue;
                }
                _ => {
                    left_out.push(rel_s);
                    continue;
                }
            }
        };
        if !build_core::fsx::relative_ok(&target) || target.split('/').any(|p| p.starts_with('.')) {
            left_out.push(rel_s);
            continue;
        }
        total = total.saturating_add(meta.len());
        if total > IMPORT_MAX {
            return Err(fail(dir, format!("more than {IMPORT_MAX} bytes")));
        }
        copies.push((target, path));
    }
    let exefs = copies.iter().any(|(p, _)| p.starts_with("exefs/"));
    if copies.is_empty() {
        return Err(fail(dir, "no romfs or exefs files to convert (a manifest mod does not run cheats)"));
    }
    // (a mod.toml, as mod init writes: the schema's line first, then the fields in the order a person reads them)
    let quoted = |s: &str| toml::Value::String(s.to_owned()).to_string();
    let mut text = format!(
        "{}\nid = {}\nname = {}\nversion = \"1.0.0\"\n",
        api::manifest::file::SCHEMA_LINE,
        quoted(&id),
        quoted(&name)
    );
    if exefs {
        text.push_str("permissions = [\"exefs\"]\n");
    }
    let text = text.into_bytes();
    api::manifest::parse_toml(&text, api::manifest::Reader::Player)
        .map_err(|e| fail(dir, format!("its mod.toml: {e}")))?;
    files.push((api::manifest::file::NAME.into(), text));
    files.sort_by(|a, b| a.0.as_bytes().cmp(b.0.as_bytes()));
    copies.sort_by(|a, b| a.0.as_bytes().cmp(b.0.as_bytes()));
    Ok(Converted { id, folder: format!("local~{slug}"), files, copies, exefs, left_out })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testing::Scratch;

    fn converted(s: &Scratch, name: &str) -> (Converted, api::manifest::ModManifest) {
        let c = convert(&s.path().join(name), None).unwrap();
        let m = c.files.iter().find(|(p, _)| p == "mod.toml").unwrap();
        assert!(m.1.starts_with(api::manifest::file::SCHEMA_LINE.as_bytes()), "the schema's line first");
        let manifest = api::manifest::parse_toml(&m.1, api::manifest::Reader::Player).unwrap();
        (c, manifest)
    }

    /// Every file the conversion produces, the in-memory manifest and the copies read back.
    fn all_files(c: &Converted) -> Vec<(String, Vec<u8>)> {
        let mut out = c.files.clone();
        for (p, src) in &c.copies {
            out.push((p.clone(), std::fs::read(src).unwrap()));
        }
        out.sort_by(|a, b| a.0.as_bytes().cmp(b.0.as_bytes()));
        out
    }

    #[test]
    fn a_romfs_mod() {
        let s = Scratch::new("import-romfs");
        s.write("Green Grass/RomFS/Model/grass.bfres", "g");
        assert!(is_emulator_mod(&s.path().join("Green Grass")));
        let (c, m) = converted(&s, "Green Grass");
        assert_eq!(c.id, "local/green-grass");
        assert_eq!(m.id, "local/green-grass");
        assert!(m.permissions.is_empty() && !c.exefs);
        let all = all_files(&c);
        let paths: Vec<&str> = all.iter().map(|(p, _)| p.as_str()).collect();
        assert_eq!(paths, ["mod.toml", "romfs/Model/grass.bfres"]);
        assert!(paths.iter().all(|p| crate::files::ships(p)), "every file ships");
    }

    #[test]
    fn a_name_with_punctuation_gets_an_id_a_manifest_takes() {
        let long = format!("{} b", "a".repeat(63));
        let cut = "a".repeat(63);
        for (name, want) in [
            ("Fierce Deity Armor + Reskins", "fierce-deity-armor-reskins"),
            ("Armor (Red) - HD", "armor-red-hd"),
            ("_Grass_", "grass"),
            ("Grass_v1.2", "grass_v1.2"),
            (long.as_str(), cut.as_str()),
            ("+++", "mod"),
        ] {
            let s = Scratch::new("import-punctuation");
            s.write(&format!("{name}/romfs/a.bin"), "a");
            let (c, m) = converted(&s, name);
            assert_eq!(c.id, format!("local/{want}"), "{name}");
            assert_eq!(m.name, name);
        }
    }

    #[test]
    fn an_exefs_patch_mod() {
        let s = Scratch::new("import-exefs");
        s.write("60fps/exefs/0123456789abcdef.ips", "PATCHEOF");
        let (c, m) = converted(&s, "60fps");
        assert!(c.exefs);
        assert_eq!(m.permissions, [api::manifest::ManifestPermission::Plain(api::bindings::Permission::Exefs)]);
        assert!(api::manifest::permission::info("exefs").is_some_and(|i| i.is_unsafe()), "the unsafe tier's");
    }

    #[test]
    fn a_mixed_mod_leaves_its_cheats_out() {
        let s = Scratch::new("import-mixed");
        s.write("all/romfs/a.bin", "a");
        s.write("all/exefs/b.pchtxt", "@nsobid-00");
        s.write("all/cheats/0123.txt", "[inf]");
        s.write("all/readme.txt", "hi");
        let found = find(s.path()).unwrap();
        assert_eq!(found, [s.path().join("all")]);
        let (c, m) = converted(&s, "all");
        assert_eq!(m.permissions, [api::manifest::ManifestPermission::Plain(api::bindings::Permission::Exefs)]);
        assert_eq!(c.left_out, ["cheats", "readme.txt"]);
        let all = all_files(&c);
        assert_eq!(all.len(), 3);
        // (the converted folder hashes as its files do: what the profile's entry and trust name)
        let out = Scratch::new("import-mixed-out");
        for (p, b) in &all {
            out.write(p, b);
        }
        let want = crate::hash::of_files(all.iter().map(|(p, b)| (p.as_str(), b.as_slice())));
        assert_eq!(crate::hash::of_dir(out.path()).unwrap(), want);
    }

    #[test]
    fn mods_are_found_four_folders_deep_and_not_deeper() {
        let s = Scratch::new("import-deep");
        s.write("contents/0100F2C0115B6000/Faster Text/romfs/a.bin", "a");
        s.write("a/b/c/d/too-deep/romfs/x", "x");
        let found = find(s.path()).unwrap();
        assert_eq!(found, [s.path().join("contents/0100F2C0115B6000/Faster Text")]);
    }

    #[test]
    fn a_manifest_mod_and_an_empty_folder_are_not_imported() {
        let s = Scratch::new("import-none");
        s.write("m/mod.toml", "");
        s.write("m/romfs/a", "a");
        assert!(find(s.path()).is_err());
        assert_eq!(slug("..Ünïcode Mod!"), "n-code-mod");
    }

    /// Atmosphere's `exefs_patches/<name>/`: the patch files are in the folder, with no `exefs/`. Import copies them
    /// into the manifest mod's `exefs/` and asks for `exefs`. A readme, a folder of notes, and patch files that are
    /// not in an `exefs_patches` folder are not that mod.
    #[test]
    fn a_patch_set_is_converted_into_exefs() {
        let s = Scratch::new("import-patch-set");
        let ips = b"PATCH\x00\x01\x40\x00\x01\x11EOF";
        s.write("pack/atmosphere/exefs_patches/fps/e0.ips", ips);
        s.write("pack/atmosphere/exefs_patches/fps/more.pchtxt", "@nsobid-e0\n@enabled\n00000050 22\n");
        s.write("pack/atmosphere/exefs_patches/fps/readme.txt", "x");
        s.write("pack/atmosphere/exefs_patches/notes/readme.txt", "no patch files");
        s.write("other/patches/x/e0.ips", ips);
        let set = s.path().join("pack/atmosphere/exefs_patches/fps");
        assert!(is_emulator_mod(&set));
        assert!(!is_emulator_mod(&s.path().join("pack/atmosphere/exefs_patches/notes")));
        assert!(!is_emulator_mod(&s.path().join("other/patches/x")));
        let (c, m) = converted(&s, "pack/atmosphere/exefs_patches/fps");
        assert_eq!(c.id, "local/fps");
        assert_eq!(m.name, "fps");
        assert_eq!(m.permissions, [api::manifest::ManifestPermission::Plain(api::bindings::Permission::Exefs)]);
        assert!(c.exefs);
        let all = all_files(&c);
        let got: Vec<(&str, &[u8])> = all.iter().map(|(p, b)| (p.as_str(), b.as_slice())).collect();
        assert!(got.iter().any(|(p, b)| *p == "exefs/e0.ips" && *b == ips));
        assert!(got.iter().any(|(p, b)| *p == "exefs/more.pchtxt" && b.starts_with(b"@nsobid-e0")));
        assert!(got.iter().any(|(p, _)| *p == "mod.toml"));
        assert_eq!(all.len(), 3);
        assert_eq!(c.left_out, ["readme.txt"]);
        assert!(game_files::patches::patch_files(&set).is_empty(), "the build reads exefs/, not the set itself");
    }

    /// One pack: each set is its own mod, and a `contents/<title id>/<name>/` mod beside them is too. The name's case
    /// does not matter. A set whose name starts with `_` is still found, as any other emulator folder is.
    #[test]
    fn several_sets_in_one_pack_and_a_contents_mod_beside_them() {
        let s = Scratch::new("import-pack");
        s.write("pack/atmosphere/exefs_patches/fps/e0.ips", "PATCHEOF");
        s.write("pack/atmosphere/exefs_patches/hud/a.pchtxt", "@nsobid-e0\n");
        s.write("pack/atmosphere/exefs_patches/_off/e0.ips", "PATCHEOF");
        s.write("Upper/ATMOSPHERE/EXEFS_PATCHES/Cap/E0.IPS", "PATCHEOF");
        s.write("contents/0100F2C0115B6000/Faster Text/romfs/a.bin", "a");
        s.write("other/patches/x/e0.ips", "PATCHEOF");
        s.write("pack/atmosphere/exefs_patches/notes/readme.txt", "no");
        let found = find(s.path()).unwrap();
        let rels: Vec<String> =
            found.iter().map(|p| p.strip_prefix(s.path()).unwrap().to_string_lossy().replace('\\', "/")).collect();
        assert_eq!(
            rels,
            [
                "Upper/ATMOSPHERE/EXEFS_PATCHES/Cap",
                "contents/0100F2C0115B6000/Faster Text",
                "pack/atmosphere/exefs_patches/_off",
                "pack/atmosphere/exefs_patches/fps",
                "pack/atmosphere/exefs_patches/hud",
            ]
        );
        let grass = convert(&s.path().join("contents/0100F2C0115B6000/Faster Text"), None).unwrap();
        assert!(!grass.exefs && all_files(&grass).iter().any(|(p, _)| p == "romfs/a.bin"));
        let cap = convert(&s.path().join("Upper/ATMOSPHERE/EXEFS_PATCHES/Cap"), None).unwrap();
        assert_eq!(cap.id, "local/cap");
        assert!(all_files(&cap).iter().any(|(p, b)| p == "exefs/E0.IPS" && b == b"PATCHEOF"));
    }

    /// The files import wrote are what `patches::collect` reads: named under `exefs/`, classified against main.
    #[test]
    fn a_converted_set_is_found_by_patches_collect() {
        let s = Scratch::new("import-collect");
        let ips = b"PATCH\x00\x01\x40\x00\x01\x11EOF";
        // (a pchtxt offset counts the NSO header, as an IPS offset does, unless @flag offset_shift adds it back)
        let pchtxt = b"@nsobid-e0\n@flag offset_shift 0x100\n@enabled\n00000050 22\n";
        s.write("exefs_patches/fps/e0.ips", ips);
        s.write("exefs_patches/fps/more.pchtxt", pchtxt);
        s.write("exefs_patches/fps/readme.txt", "x");
        let c = convert(&s.path().join("exefs_patches/fps"), None).unwrap();
        let out = Scratch::new("import-collect-out");
        let all = all_files(&c);
        for (p, b) in &all {
            out.write(p, b);
        }
        let nso = bare_main();
        let mut said = Vec::new();
        let files = game_files::patches::collect(
            &nso,
            &[("local/fps".into(), out.path().to_path_buf(), true)],
            |_| Ok(()),
            &mut |l| said.push(l),
        )
        .unwrap();
        assert_eq!(files.len(), 2);
        assert_eq!(files[0].file, "e0.ips");
        assert_eq!(files[0].kind, game_files::patches::Kind::Code);
        assert_eq!(files[0].writes, [(0x40, 0x11)]);
        assert_eq!(files[1].file, "more.pchtxt");
        assert_eq!(files[1].kind, game_files::patches::Kind::Code);
        assert_eq!(files[1].writes, [(0x50, 0x22)]);
        assert_eq!(files[0].hash, format!("{:08x}", game_files::patches::fnv32(ips)));
        assert_eq!(files[0].mod_name, "local/fps");
        assert!(said.iter().any(|l| l.contains("local/fps/exefs/e0.ips")), "{said:?}");
        let list = game_files::patches::list_text(&files);
        assert!(
            list.contains(&format!("local/fps\te0.ips\t{:08x}\tcode\t", game_files::patches::fnv32(ips))),
            "{list}"
        );
    }

    /// A main large enough for the two writes above, and empty everywhere else (a write of a new byte is code).
    fn bare_main() -> game_files::nso::Nso {
        use game_files::nso::{Nso, Segment};
        Nso {
            name: "main".into(),
            build_id: "e0".into(),
            bss_size: 0,
            segments: [
                Segment { name: ".text", offset: 0, size: 0x80 },
                Segment { name: ".rodata", offset: 0x80, size: 0x80 },
                Segment { name: ".data", offset: 0x100, size: 0 },
            ],
            image: vec![0u8; 0x100],
            mod0: 0,
            bss: (0x100, 0x100),
            dynamic: std::collections::BTreeMap::new(),
            symbols: Vec::new(),
            relocs: Vec::new(),
            eh_funcs: Vec::new(),
        }
    }
}
