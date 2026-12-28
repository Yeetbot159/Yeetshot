//! The driver end to end on synthetic inputs: a stand-in read stage writes a small image (instructions assembled here,
//! none from the game), the real lift lifts it, a stand-in compile links nothing but files, and the game folder is
//! put together. Then an update (everything reused), and a failed link (what the next build is left). And a mod's
//! patch behind a switch whose version calls where no code is, built with the mod on and with it off.

use build_compile::{Built as Compiled, Failure, Outcome, Stopped};
use build_core::report::{Format, Reporter};
use build_core::{Error, Result};
use build_driver::stages::{Check, Compile, Disk, GameFiles, GameRead, Patches, PendingAssets, RomfsPlaced};
use build_driver::{BuildOptions, GameSource, Places, Stages, build, layout};
use game_files::patches::{Kind, PatchFile};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

const BASE: u64 = 0x8000_0000;

fn scratch(name: &str) -> PathBuf {
    let d = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("driver-{name}"));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

/// The image's memory: one module, `main`, f0 calling f1 calling a hooked address (builder/crates/lift's own test
/// image), `writes` (offset from main's start, byte: a mod's patch) over it.
fn memory(writes: &[(u64, u8)]) -> Vec<u8> {
    let mut mem = vec![0u8; 0x1000];
    let mut put = |at: u64, b: &[u8]| mem[(at - BASE) as usize..][..b.len()].copy_from_slice(b);
    put(BASE + 4, &0x200u32.to_le_bytes());
    for (pc, w) in [
        (0x10, 0x9400_0004u32), // bl f1
        (0x14, 0x9100_0400),    // add x0, x0, #1
        (0x18, 0xd65f_03c0),    // ret
        (0x20, 0x9100_0400),    // add x0, x0, #1
        (0x24, 0x9400_0003),    // bl the hooked address
        (0x28, 0xd65f_03c0),    // ret
        (0x30, 0xd65f_03c0),
    ] {
        put(BASE + pc, &w.to_le_bytes());
    }
    put(BASE + 0x200, b"MOD0");
    put(BASE + 0x204, &0x20i32.to_le_bytes());
    for &(off, b) in writes {
        mem[off as usize] = b;
    }
    mem
}

/// The image: [`memory`] with `writes`, and its image.json.
fn write_image(image: &Path, writes: &[(u64, u8)]) {
    std::fs::create_dir_all(image).unwrap();
    std::fs::write(image.join("image.bin"), memory(writes)).unwrap();
    let json = format!(
        r#"{{"base": {BASE}, "end": {}, "modules": [{{"name": "main", "base": {BASE}, "size": 4096,
            "build_id": "00ff", "init": {}, "segments": [{{"name": ".text", "addr": {}, "size": 256}},
            {{"name": ".rodata", "addr": {}, "size": 256}}]}}],
            "hooks": [{{"addr": {}, "c": "imp_hosted", "sym": "hosted"}}], "exports": {{"nnMain": {}}}}}"#,
        BASE + 0x1000,
        BASE + 0x10,
        BASE + 0x10,
        BASE + 0x200,
        BASE + 0x30,
        BASE + 0x10,
    );
    std::fs::write(image.join("image.json"), json).unwrap();
}

/// At +14: BL +80. The hook calls f1 and branches back to the caller's RET at +18.
const BL_RETURN_PATCH: &str = "@nsobid-00ff\n@enabled\n114 1B000094\n180 E8FFFF97\n184 E5FFFF17\n";

/// main as the patches meet it: the image above, its code from +10.
fn bl_return_main(d: &Path) -> game_files::nso::Nso {
    use game_files::nso::{Nso, Segment};
    let segment = |name, offset, size| Segment { name, offset, size };
    Nso {
        name: "main".into(),
        build_id: "00ff".into(),
        bss_size: 0,
        segments: [segment(".text", 0x10, 0x100), segment(".rodata", 0x200, 0x100), segment(".data", 0x300, 0x100)],
        image: std::fs::read(d.join("image.bin")).unwrap(),
        mod0: 0x200,
        bss: (0, 0),
        dynamic: Default::default(),
        symbols: vec![],
        relocs: vec![],
        eh_funcs: vec![],
    }
}

#[test]
fn the_lifted_hook_leaves_the_callers_epilogue_in_the_caller() {
    use game_files::{patches, switches};
    use lift::whole::{LiftOptions, discover};

    let d = scratch("bl-return");
    write_image(&d, &[]);
    let mut image = image::Image::load(&d).unwrap();
    let n = bl_return_main(&d);
    let patch = BL_RETURN_PATCH;
    std::fs::create_dir(d.join("exefs")).unwrap();
    std::fs::write(d.join("exefs/hook.pchtxt"), patch).unwrap();
    // The earlier switch writes the hook's call to f1 as the later switch does, so they dispute no byte and both keep
    // their switches. This gives the hook a translated version with just its own switch on, as well as the all-on one.
    let earlier = d.join("earlier");
    std::fs::create_dir_all(earlier.join("exefs")).unwrap();
    std::fs::write(earlier.join("exefs/earlier.pchtxt"), "@nsobid-00ff\n@enabled\n180 E8FFFF97\n").unwrap();
    let mods = [("earlier".into(), earlier, false), ("hook".into(), d.clone(), false)];
    let files = patches::collect(&n, &mods, |_| Ok(()), &mut |_| {}).unwrap();
    let options = LiftOptions::new(&d, &d);
    let (_, original) = patches::parse_pchtxt(patch, n.image.len() as u64).unwrap();
    for (off, byte) in original {
        assert!(image.set_byte(BASE + off as u64, byte));
    }
    let caller = BASE + 0x10;
    let back = BASE + 0x18;
    let hook = BASE + 0x80;
    let before = discover(&options, &image).unwrap();
    let edits = Default::default();
    let lifted = lift::Program::new(&image, &before, &edits).lift(hook).unwrap();
    assert!(lifted.body.blocks().any(|(_, block)| block.pc == back), "the original B runs the caller's RET");

    for &(off, byte) in files.iter().flat_map(|f| &f.writes) {
        assert!(image.set_byte(BASE + off, byte));
    }
    let after = discover(&options, &image).unwrap();
    assert!(after.functions[&caller].pcs().any(|pc| pc == back));
    assert_eq!(after.functions[&hook].pcs().collect::<Vec<_>>(), [hook, hook + 4]);
    let lifted = lift::Program::new(&image, &after, &edits).lift(hook).unwrap();
    assert!(lifted.body.blocks().all(|(_, block)| block.pc != back));
    let table = lift::whole::switches::Switches::parse(&switches::table_text(&n, &files).unwrap()).unwrap();
    let states = lift::whole::switches::plan(&image, &after, &[], &table).unwrap();
    let off = &states.functions[&caller].versions[0];
    assert_eq!(off.words[&(BASE + 0x14)], 0x9100_0400, "switch off restores the caller's ADD");
    let switched = &states.functions[&hook];
    assert_eq!(switched.switches, [0, 1]);
    let hook_only = switched.versions.iter().find(|v| v.state == 2).unwrap();
    assert_eq!(hook_only.function.pcs().collect::<Vec<_>>(), [hook, hook + 4]);
    let exit = hook + 4;
    assert_eq!(hook_only.words.get(&exit).copied().or_else(|| image.word(exit)), Some(0xd65f_03c0));
    std::fs::remove_dir_all(d).unwrap();
}

#[test]
fn two_mods_with_the_same_hook_return_in_every_switch_state() {
    use game_files::{patches, switches};
    use lift::whole::{LiftOptions, discover};

    // Identical copies of the hook dispute no byte, so each mod keeps its own switch, and the earlier one on alone
    // supplies the whole hook: every state's version of it returns.
    let d = scratch("bl-return-twice");
    write_image(&d, &[]);
    let mut image = image::Image::load(&d).unwrap();
    let n = bl_return_main(&d);
    let mut mods = Vec::new();
    for m in ["first", "second"] {
        let dir = d.join(m);
        std::fs::create_dir_all(dir.join("exefs")).unwrap();
        std::fs::write(dir.join("exefs/hook.pchtxt"), BL_RETURN_PATCH).unwrap();
        mods.push((m.to_string(), dir, false));
    }
    let files = patches::collect(&n, &mods, |_| Ok(()), &mut |_| {}).unwrap();
    for &(off, byte) in files.iter().flat_map(|f| &f.writes) {
        assert!(image.set_byte(BASE + off, byte));
    }
    let after = discover(&LiftOptions::new(&d, &d), &image).unwrap();
    let (hook, exit) = (BASE + 0x80, BASE + 0x84);
    assert_eq!(after.functions[&hook].pcs().collect::<Vec<_>>(), [hook, exit], "both on");
    assert_eq!(image.word(exit), Some(0xd65f_03c0), "both on");
    let table = lift::whole::switches::Switches::parse(&switches::table_text(&n, &files).unwrap()).unwrap();
    let states = lift::whole::switches::plan(&image, &after, &[], &table).unwrap();
    let switched = &states.functions[&hook];
    assert_eq!(switched.switches, [0, 1]);
    for (state, on) in [(1, "first"), (2, "second")] {
        let version = switched.versions.iter().find(|v| v.state == state).unwrap();
        assert_eq!(version.function.pcs().collect::<Vec<_>>(), [hook, exit], "{on} on alone");
        assert_eq!(version.words.get(&exit).copied().or_else(|| image.word(exit)), Some(0xd65f_03c0), "{on} on alone");
    }
    std::fs::remove_dir_all(d).unwrap();
}

/// The read stage, standing in: the exefs is main.npdm alone, the image the one above, the romfs nothing.
struct FakeGame {
    romfs_done: AtomicBool,
}

impl GameFiles for FakeGame {
    fn check(&self, _: &GameSource) -> Result<Check> {
        Ok(Check { ok: true, build: "00ff0000".into(), text: "supported".into() })
    }
    fn disk(&self, _: &Path) -> Disk {
        Disk { free: Some(1 << 20), spinning: Some(false) }
    }
    fn check_writable(&self, out: &Path) -> Result<()> {
        std::fs::create_dir_all(out).map_err(|e| Error::io(out, e))
    }
    fn read_exefs(&self, _: &GameSource, exefs: &Path, _: &Path, _: &Reporter) -> Result<GameRead> {
        let mut npdm = vec![0u8; 0x80];
        npdm[..4].copy_from_slice(b"META");
        npdm[0xE] = 44;
        npdm[0x1C..0x20].copy_from_slice(&0x10_0000u32.to_le_bytes());
        std::fs::create_dir_all(exefs).unwrap();
        build_core::fsx::write_if_changed(&exefs.join("main.npdm"), &npdm)?;
        Ok(GameRead { build_id: "00ff".into(), title: None })
    }
    fn patches(&self, _: &Path, _: Option<&Path>, _: &Path, _: &Reporter) -> Result<Patches> {
        Ok(Patches::default())
    }
    fn image(&self, _: &Path, _: &mut Patches, _: &BTreeSet<String>, image: &Path, _: &Reporter) -> Result<()> {
        if !image.join("image.bin").is_file() {
            write_image(image, &[]);
        }
        Ok(())
    }
    fn romfs(&self, _: &GameSource, out: &Path, staging: &Path, _: &Reporter) -> Result<RomfsPlaced> {
        // (staged: nothing of the game folder changes before the swap)
        assert!(!out.join("longshot_romfs.idx").exists() || out.join("longshot_build.json").is_file());
        std::fs::create_dir_all(staging).unwrap();
        std::fs::write(staging.join("longshot_romfs.idx"), b"LSRI").unwrap();
        self.romfs_done.store(true, Ordering::SeqCst);
        Ok(RomfsPlaced { files: 1, bytes: 4, ..RomfsPlaced::default() })
    }
}

/// The compile, standing in: the gen/ files are there, and the "executable" lists the units.
struct FakeCompile {
    fail: AtomicBool,
}

impl Compile for FakeCompile {
    fn compile(&self, o: &build_compile::Options, _: &Reporter) -> Result<Outcome> {
        let units = build_compile::plan::lifted_units(&o.gen_dir)?;
        for f in build_compile::plan::LIFT_C {
            assert!(o.gen_dir.join(f).is_file(), "{f}");
        }
        assert!(o.settings.release);
        if self.fail.load(Ordering::SeqCst) {
            return Ok(Outcome::Failed(Failure {
                stopped: Stopped::GameLink,
                units: vec![],
                text: "undefined symbol: f_80000020".into(),
                objects: vec![],
            }));
        }
        std::fs::create_dir_all(&o.build_dir).unwrap();
        let exe = o.build_dir.join(build_core::game_layout::program_name(o.settings.windows));
        let names: Vec<String> = units.iter().map(|u| u.0.clone()).collect();
        std::fs::write(&exe, names.join("\n")).unwrap();
        let vk = o.build_dir.join("longshot_vk.so");
        std::fs::write(&vk, b"vk").unwrap();
        Ok(Outcome::Built(Compiled { units: units.len(), game: Some(exe), renderer: Some(vk), ..Compiled::default() }))
    }
}

#[derive(Clone, Default)]
struct Buf(Arc<Mutex<Vec<u8>>>);

impl std::io::Write for Buf {
    fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
        self.0.lock().unwrap().extend_from_slice(b);
        Ok(b.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

fn events(buf: &Buf) -> Vec<serde_json::Value> {
    let text = String::from_utf8(std::mem::take(&mut *buf.0.lock().unwrap())).unwrap();
    text.lines().map(|l| serde_json::from_str(l).unwrap()).collect()
}

/// A tree with what the driver reads of one: host/ (a host function), the site tables' folder (game/), the others empty.
fn tree(d: &Path) -> PathBuf {
    let root = d.join("tree");
    for sub in ["host", "game/sites", "gpu/vk", "third_party/stb_image", "assets"] {
        std::fs::create_dir_all(root.join(sub)).unwrap();
    }
    std::fs::write(root.join("host/a.c"), "void imp_hosted(Ctx *c) { }\n").unwrap();
    std::fs::write(root.join("third_party/stb_image/LICENSE"), "MIT\n").unwrap();
    std::fs::write(root.join("VERSION"), "v9.9-test\n").unwrap();
    root
}

/// A player's report: their game, set to Chinese in its menu, came back in English after a launcher update, which named
/// English. A game from before game_language= kept the menu's choice in language.txt alone, which the build writes again.
/// Its language.txt is the menu's only when it was written after the folder's last build (the build writes its record after
/// language.txt): one the build wrote is the build's own language, which the player never chose.
#[test]
fn an_update_from_an_older_game_keeps_the_language_its_menu_chose() {
    for chose in [true, false] {
        let d = scratch(if chose { "menu-language" } else { "build-language" });
        let root = tree(&d);
        std::fs::write(root.join("game/features.txt"), "game_language\n").unwrap();
        let nup = d.join("game.nup");
        std::fs::write(&nup, b"stand-in").unwrap();
        // (an older game's flat folder: language.txt at its root, zh-Hans, and a record without the feature; the menu's choice
        // written after the build, or the build's own language written before its record)
        let out = d.join("Longshot");
        std::fs::create_dir_all(&out).unwrap();
        let (txt, record) = (out.join("language.txt"), out.join(build_driver::folder::RECORD_FILE));
        std::fs::write(&txt, build_driver::folder::language_text("zh-Hans")).unwrap();
        build_driver::folder::Record::new("v0", &GameSource::Nup(nup.clone()), &[]).write(&out).unwrap();
        if chose {
            written_after(&txt, &record);
        } else {
            written_after(&record, &txt);
        }
        // (a profile the game never ran with yet: no settings.ini)
        let profile = d.join("profile");
        std::fs::create_dir_all(&profile).unwrap();
        let settings = profile.join("settings/settings.ini");
        let mut o = BuildOptions::new(GameSource::Nup(nup), &out);
        (o.root, o.work, o.store, o.jobs) = (Some(root), Some(d.join("work")), Some(d.join("store")), Some(2));
        (o.language, o.profile, o.prepare_shaders, o.update) =
            (Some("en-US".into()), Some(profile.clone()), false, true);
        let game = FakeGame { romfs_done: AtomicBool::new(false) };
        let compile = FakeCompile { fail: AtomicBool::new(false) };
        let lift = build_driver::stages::LiftStage;
        let st = Stages { game: &game, lift: &lift, compile: &compile, assets: &PendingAssets };
        let p = Places::of(&o).unwrap();
        let r = Reporter::to(Format::Json, Box::new(Buf::default()));

        build::build(&o, &p, &st, &r).unwrap();
        assert_eq!(build_driver::folder::folder_language(&out), None, "no language.txt after the build");
        assert!(!txt.exists() && !out.join("config/language.txt").exists(), "the leftover language.txt removed");
        if !chose {
            assert_eq!(
                std::fs::read_to_string(&settings).ok().as_deref(),
                Some("game_language=en-US\n"),
                "the older build's own language is not taken for a choice: the update's seeds the profile"
            );
            std::fs::remove_dir_all(&d).unwrap();
            continue;
        }
        assert_eq!(
            std::fs::read_to_string(&settings).ok().as_deref(),
            Some("game_language=zh-Hans\n"),
            "the menu's choice kept in the profile's settings"
        );

        // ---- the next update, of a profile with no choice: the update's language seeds it, no language.txt is written
        std::fs::remove_file(&settings).unwrap();
        o.language = Some("fr".into());
        build::build(&o, &p, &st, &r).unwrap();
        assert_eq!(build_driver::folder::folder_language(&out), None);
        assert_eq!(std::fs::read_to_string(&settings).ok().as_deref(), Some("game_language=fr\n"));
        std::fs::remove_dir_all(&d).unwrap();
    }
}

/// The first update to a game with game_language= asks for the language the older game's menu chose: the choice is still
/// kept in the profile, since that update's folder has the feature, and the next update, asking for another language,
/// would otherwise write over the only place the choice was.
#[test]
fn a_menu_choice_is_kept_when_the_first_update_asks_for_the_same_language() {
    let d = scratch("same-language");
    let root = tree(&d);
    std::fs::write(root.join("game/features.txt"), "game_language\n").unwrap();
    let nup = d.join("game.nup");
    std::fs::write(&nup, b"stand-in").unwrap();
    let out = d.join("Longshot");
    std::fs::create_dir_all(&out).unwrap();
    let (txt, record) = (out.join("language.txt"), out.join(build_driver::folder::RECORD_FILE));
    std::fs::write(&txt, build_driver::folder::language_text("zh-Hans")).unwrap();
    build_driver::folder::Record::new("v0", &GameSource::Nup(nup.clone()), &[]).write(&out).unwrap();
    written_after(&txt, &record);
    let profile = d.join("profile");
    std::fs::create_dir_all(&profile).unwrap();
    let settings = profile.join("settings/settings.ini");
    let mut o = BuildOptions::new(GameSource::Nup(nup), &out);
    (o.root, o.work, o.store, o.jobs) = (Some(root), Some(d.join("work")), Some(d.join("store")), Some(2));
    (o.language, o.profile, o.prepare_shaders, o.update) = (Some("zh-Hans".into()), Some(profile.clone()), false, true);
    let game = FakeGame { romfs_done: AtomicBool::new(false) };
    let compile = FakeCompile { fail: AtomicBool::new(false) };
    let lift = build_driver::stages::LiftStage;
    let st = Stages { game: &game, lift: &lift, compile: &compile, assets: &PendingAssets };
    let p = Places::of(&o).unwrap();
    let r = Reporter::to(Format::Json, Box::new(Buf::default()));

    build::build(&o, &p, &st, &r).unwrap();
    assert_eq!(
        std::fs::read_to_string(&settings).ok().as_deref(),
        Some("game_language=zh-Hans\n"),
        "the menu's choice kept in the profile though the update asked for it too"
    );
    // ---- the second update asks for English (the launcher's): the build's language.txt says so, the profile keeps zh-Hans
    o.language = Some("en-US".into());
    build::build(&o, &p, &st, &r).unwrap();
    assert_eq!(build_driver::folder::folder_language(&out), None, "no language.txt");
    assert_eq!(std::fs::read_to_string(&settings).ok().as_deref(), Some("game_language=zh-Hans\n"));
    std::fs::remove_dir_all(&d).unwrap();
}

/// `path`'s modified time set two seconds after `other`'s (a file system's clock is coarse: FAT's is two seconds)
fn written_after(path: &Path, other: &Path) {
    let t = std::fs::metadata(other).unwrap().modified().unwrap() + std::time::Duration::from_secs(2);
    std::fs::File::options().write(true).open(path).unwrap().set_modified(t).unwrap();
}

/// The build's language goes into the profile's settings when the profile has no choice of its own, and never into a
/// language.txt (the maintainer's call: the launcher plays only builds of a builder that has game_language=).
#[test]
fn a_build_seeds_the_profile_s_language_when_it_has_none() {
    let d = scratch("seed-language");
    let root = tree(&d);
    let nup = d.join("game.nup");
    std::fs::write(&nup, b"stand-in").unwrap();
    let out = d.join("Longshot");
    let profile = d.join("profile");
    std::fs::create_dir_all(&profile).unwrap();
    let settings = profile.join("settings/settings.ini");
    let mut o = BuildOptions::new(GameSource::Nup(nup), &out);
    (o.root, o.work, o.store, o.jobs) = (Some(root), Some(d.join("work")), Some(d.join("store")), Some(2));
    (o.language, o.profile, o.prepare_shaders) = (Some("fr".into()), Some(profile.clone()), false);
    let game = FakeGame { romfs_done: AtomicBool::new(false) };
    let compile = FakeCompile { fail: AtomicBool::new(false) };
    let lift = build_driver::stages::LiftStage;
    let st = Stages { game: &game, lift: &lift, compile: &compile, assets: &PendingAssets };
    let p = Places::of(&o).unwrap();
    let r = Reporter::to(Format::Json, Box::new(Buf::default()));

    build::build(&o, &p, &st, &r).unwrap();
    assert_eq!(std::fs::read_to_string(&settings).ok().as_deref(), Some("game_language=fr\n"), "seeded");
    assert!(!out.join("config/language.txt").exists() && !out.join("language.txt").exists(), "no language.txt");
    // ---- the player's choice since (the menu's or the launcher's): an update in another language leaves it
    std::fs::write(&settings, "game_language=ja\nfps=60\n").unwrap();
    (o.language, o.update) = (Some("de".into()), true);
    build::build(&o, &p, &st, &r).unwrap();
    assert_eq!(std::fs::read_to_string(&settings).unwrap(), "game_language=ja\nfps=60\n", "the choice kept");
    assert!(!out.join("config/language.txt").exists(), "no language.txt");
    std::fs::remove_dir_all(&d).unwrap();
}

#[test]
fn a_build_an_update_and_a_failed_link() {
    let d = scratch("build");
    let root = tree(&d);
    let nup = d.join("game.nup");
    std::fs::write(&nup, b"stand-in").unwrap();
    let out = d.join("Longshot");
    let mut o = BuildOptions::new(GameSource::Nup(nup.clone()), &out);
    (o.root, o.work, o.store, o.jobs) = (Some(root), Some(d.join("work")), Some(d.join("store")), Some(2));
    o.language = Some("de".into());
    o.prepare_shaders = false;
    let game = FakeGame { romfs_done: AtomicBool::new(false) };
    let compile = FakeCompile { fail: AtomicBool::new(false) };
    let lift = build_driver::stages::LiftStage;
    let st = Stages { game: &game, lift: &lift, compile: &compile, assets: &PendingAssets };
    let p = Places::of(&o).unwrap();
    let buf = Buf::default();
    let r = Reporter::to(Format::Json, Box::new(buf.clone()));

    let built = build::build(&o, &p, &st, &r).unwrap();
    let ev = events(&buf);
    let stages: Vec<&str> = ev.iter().filter(|e| e["type"] == "stage").map(|e| e["stage"].as_str().unwrap()).collect();
    assert_eq!(stages, ["read", "lift", "compile", "finish"]);
    assert!(ev.iter().all(|e| e["v"] == 1));
    let done = ev.last().unwrap();
    assert_eq!(done["type"], "done", "{done}");
    assert_eq!(done["previous_seconds"], serde_json::Value::Null);
    assert!(ev.iter().any(|e| e["type"] == "warning" && e["code"] == "asset_not_made"));
    assert!(ev.iter().any(|e| e["type"] == "warning" && e["code"] == "shaders_not_prepared"));
    assert!(ev.iter().any(|e| e["type"] == "warning" && e["code"] == "low_disk_space"));
    assert!(game.romfs_done.load(Ordering::SeqCst));
    for f in ["data/image.bin", "longshot_vk.so", "longshot_build.json", "data/longshot_romfs.idx"] {
        assert!(out.join(f).is_file(), "{f} in the game folder");
    }
    assert!(built.exe.is_file());
    assert!(out.join("data/licenses/stb_image/LICENSE").is_file());
    assert_eq!(build_driver::folder::folder_language(&out), None, "no language.txt");
    assert!(
        std::fs::read_to_string(out.join("config/longshot_options.ini"))
            .unwrap()
            .lines()
            .any(|l| l == "game_language=de"),
        "a build without a profile: the older settings file the game reads into config/settings.toml holds its language"
    );
    let version = std::fs::read_to_string(out.join("longshot_version.txt")).unwrap();
    assert!(version.starts_with("version=v9.9-test\nsource=v9.9-test (source "), "{version}");
    let units = std::fs::read_to_string(&built.exe).unwrap();
    assert!(units.contains("lifted_80000010.ll"), "{units}");

    // ---- a rebuild: the same game, the folder's language (none named), the lift skipped
    let mut u = BuildOptions::new(GameSource::Nup(nup), &out);
    (u.root, u.work, u.store, u.jobs, u.prepare_shaders, u.update) =
        (o.root.clone(), o.work.clone(), o.store.clone(), o.jobs, false, true);
    build::build(&u, &p, &st, &r).unwrap();
    let ev = events(&buf);
    assert!(ev.iter().any(|e| e["type"] == "log" && e["text"].as_str().unwrap().contains("lift: unchanged")));
    assert!(ev.iter().any(|e| e["type"] == "log" && e["text"].as_str().unwrap().contains("0 files copied in")));
    assert!(ev.last().unwrap()["previous_seconds"].is_number());
    assert_eq!(build_driver::folder::folder_language(&out), None, "no language.txt");
    assert!(
        std::fs::read_to_string(out.join("config/longshot_options.ini"))
            .unwrap()
            .lines()
            .any(|l| l == "game_language=de"),
        "a build without a profile: the older settings file the game reads into config/settings.toml holds its language"
    );

    // ---- verify: every file the finish put there checked; damaged, put back from the work folder or by an update
    use build_driver::verify;
    let v = verify::verify(&out, 2).unwrap();
    assert!(v.intact() && v.extra.is_empty(), "{v:?}");
    assert!(v.checked >= 5 && v.excluded.contains(&"config/".to_string()), "{v:?}");
    std::fs::create_dir_all(out.join("user")).unwrap();
    std::fs::write(out.join("user/save.bin"), b"the player's").unwrap();
    std::fs::write(out.join("data/image.bin"), b"damaged").unwrap();
    std::fs::write(out.join("data/licenses/stb_image/LICENSE"), b"MIT, changed\n").unwrap();
    std::fs::remove_file(out.join("longshot_version.txt")).unwrap();
    let v = verify::verify(&out, 2).unwrap();
    assert_eq!(v.missing, ["longshot_version.txt"]);
    assert_eq!(v.changed, ["data/image.bin", "data/licenses/stb_image/LICENSE"]);
    assert_eq!(verify::repair(&out, &p.work.dir, &v, &r).unwrap(), ["data/image.bin"], "the work folder's image");
    build::build(&u, &p, &st, &r).unwrap();
    let ev = events(&buf);
    assert!(ev.iter().any(|e| e["type"] == "log" && e["text"].as_str().unwrap().contains("1 files copied in")));
    assert!(verify::verify(&out, 2).unwrap().intact(), "the update put back the rest");
    assert_eq!(std::fs::read(out.join("user/save.bin")).unwrap(), b"the player's");

    // ---- a failed link: said with its code, and the lift's key let go for the next build
    compile.fail.store(true, Ordering::SeqCst);
    let e = build::build(&o, &p, &st, &r).unwrap_err();
    assert!(matches!(e, Error::Player { code: "link_failed", .. }), "{e}");
    assert!(!p.work.gen_dir.join(lift::whole::KEY_FILE).exists());
    compile.fail.store(false, Ordering::SeqCst);
    build::build(&o, &p, &st, &r).unwrap();
    assert!(p.work.gen_dir.join(lift::whole::KEY_FILE).exists());
}

#[test]
fn the_default_places() {
    let d = scratch("places");
    let root = tree(&d);
    let mut o = BuildOptions::new(GameSource::Nup(d.join("g.nup")), d.join("Game"));
    o.root = Some(root.clone());
    let p = Places::of(&o).unwrap();
    assert_eq!(p.root, root);
    assert!(p.work.dir.starts_with(layout::cache_root(build_driver::env).join("work")));
    assert!(matches!(GameSource::from_path(&d.join("none")), Err(Error::Player { code: "game_not_found", .. })));
    std::fs::create_dir_all(d.join("dump/exefs")).unwrap();
    assert!(matches!(
        GameSource::from_path(&d.join("dump")),
        Err(Error::Player { code: "game_folder_incomplete", .. })
    ));
}

#[test]
fn a_build_inside_the_dump_or_with_its_work_folder_in_it_is_refused_before_anything_is_touched() {
    let d = scratch("dump-overlap");
    let root = tree(&d);
    let dump = d.join("dump");
    for f in ["romfs/System/Resource/a", "exefs/main"] {
        std::fs::create_dir_all(dump.join(f).parent().unwrap()).unwrap();
        std::fs::write(dump.join(f), b"the player's").unwrap();
    }
    let game = FakeGame { romfs_done: AtomicBool::new(false) };
    let compile = FakeCompile { fail: AtomicBool::new(false) };
    let lift = build_driver::stages::LiftStage;
    let st = Stages { game: &game, lift: &lift, compile: &compile, assets: &PendingAssets };
    let r = Reporter::to(Format::Json, Box::new(Buf::default()));
    let source = GameSource::from_path(&dump).unwrap();
    // (the dump's own folder is the console's game folder, Longshot/game: only one inside its romfs or exefs is refused)
    for (out, work) in [(dump.join("romfs/game"), d.join("work")), (d.join("Longshot"), dump.clone())] {
        let mut o = BuildOptions::new(source.clone(), &out);
        (o.root, o.work, o.store, o.prepare_shaders) = (Some(root.clone()), Some(work), Some(d.join("store")), false);
        let p = Places::of(&o).unwrap();
        let e = build::build(&o, &p, &st, &r).unwrap_err();
        assert!(matches!(e, Error::Player { code: "game_files_overlap", .. }), "{e}");
    }
    for f in ["romfs/System/Resource/a", "exefs/main"] {
        assert_eq!(std::fs::read(dump.join(f)).unwrap(), b"the player's", "{f}");
    }
    assert!(!game.romfs_done.load(Ordering::SeqCst));
    assert_eq!(build_core::fsx::files_under(&dump).unwrap().len(), 2, "nothing written into the dump");
}

#[test]
fn a_second_build_into_the_same_game_folder_from_another_work_folder_is_refused() {
    let d = scratch("game-lock");
    let root = tree(&d);
    let game = FakeGame { romfs_done: AtomicBool::new(false) };
    let compile = FakeCompile { fail: AtomicBool::new(false) };
    let lift = build_driver::stages::LiftStage;
    let st = Stages { game: &game, lift: &lift, compile: &compile, assets: &PendingAssets };
    let out = d.join("Longshot");
    let held = build_core::lock::GameLock::take(&out).unwrap(); // (the other build, in its own work folder)
    let mut o = BuildOptions::new(GameSource::Nup(d.join("game.nup")), &out);
    (o.root, o.work, o.store, o.prepare_shaders) = (Some(root), Some(d.join("work2")), Some(d.join("store")), false);
    let p = Places::of(&o).unwrap();
    let e = build::build(&o, &p, &st, &Reporter::to(Format::Json, Box::new(Buf::default()))).unwrap_err();
    assert!(matches!(e, Error::Player { code: "game_folder_busy", .. }), "{e}");
    let e = build::index_only(&o.game, &out, &st, &Reporter::to(Format::Json, Box::new(Buf::default()))).unwrap_err();
    assert!(matches!(e, Error::Player { code: "game_folder_busy", .. }), "{e}");
    drop(held);
}

/// `index` points a game folder at its .nup moved elsewhere: the same .nup (its size and its TOC's SHA-256, as the
/// folder's index names them) is indexed and the record names it after, so `update` builds from it; another .nup is
/// refused (`not_the_same_nup`), nothing indexed and the record left naming the old place.
#[test]
fn index_takes_the_same_nup_moved_and_names_it_in_the_record() {
    let d = scratch("index-moved");
    let nup = |romfs: &[u8]| game_files::testkit::NupBuilder {
        titles: vec![(
            0x0400486024dec000,
            0,
            vec![("main".into(), b"NSO0".to_vec(), 0)],
            vec![("a".into(), romfs.to_vec(), 0)],
        )],
    };
    let (old, moved, other) = (d.join("old.nup"), d.join("moved").join("game.nup"), d.join("other.nup"));
    std::fs::write(&old, nup(b"one").build()).unwrap();
    std::fs::create_dir_all(d.join("moved")).unwrap();
    std::fs::copy(&old, &moved).unwrap();
    std::fs::write(&other, nup(b"another").build()).unwrap();
    let out = d.join("Longshot");
    std::fs::create_dir_all(&out).unwrap();
    {
        let n = game_files::nup::Nup::open(&old).unwrap();
        let t = n.pick_title(None).unwrap().clone();
        game_files::romfs::index(&n, &t, &out, &mut |_| {}).unwrap();
    }
    build_driver::folder::Record::new("test", &GameSource::Nup(old.clone()), &[]).write(&out).unwrap();
    let game = FakeGame { romfs_done: AtomicBool::new(false) };
    let compile = FakeCompile { fail: AtomicBool::new(false) };
    let lift = build_driver::stages::LiftStage;
    let st = Stages { game: &game, lift: &lift, compile: &compile, assets: &PendingAssets };
    let r = || Reporter::to(Format::Json, Box::new(Buf::default()));
    let named = || build_driver::folder::Record::read(&out).unwrap().game;

    let e = build::index_only(&GameSource::from_path(&other).unwrap(), &out, &st, &r()).unwrap_err();
    assert!(matches!(e, Error::Player { code: "not_the_same_nup", .. }), "{e}");
    assert!(!game.romfs_done.load(Ordering::SeqCst), "nothing indexed from another .nup");
    assert_eq!(named(), GameSource::Nup(old.clone()));

    // (make_game's game in bin/, an old builder's exefs copy: the one game there is to play until a build installs
    // one, so the index leaves them)
    std::fs::create_dir_all(out.join("bin")).unwrap();
    std::fs::create_dir_all(out.join(".longshot_exefs")).unwrap();
    for f in ["bin/longshot", "bin/longshot_vk.so", ".longshot_exefs/main"] {
        std::fs::write(out.join(f), b"old game").unwrap();
    }
    build::index_only(&GameSource::from_path(&moved).unwrap(), &out, &st, &r()).unwrap();
    assert!(game.romfs_done.load(Ordering::SeqCst));
    assert_eq!(named(), GameSource::Nup(std::path::absolute(&moved).unwrap()));
    for f in ["bin/longshot", "bin/longshot_vk.so", ".longshot_exefs/main"] {
        assert!(out.join(f).is_file(), "the index removed {f}, with no game installed in its place");
    }
}

/// Assets standing in: the texts as `TEXT` says, written where the finish's assets go.
struct TextAssets(Mutex<&'static str>);

impl build_driver::stages::Assets for TextAssets {
    fn texts(&self, at: &build_driver::stages::AssetPlaces<'_>, _: &Reporter) -> Result<()> {
        let f = at.into.join("texts/msg.sarc");
        std::fs::create_dir_all(f.parent().unwrap()).unwrap();
        std::fs::write(&f, *self.0.lock().unwrap()).unwrap();
        Ok(())
    }
    fn prompts(&self, at: &build_driver::stages::AssetPlaces<'_>, r: &Reporter) -> Result<()> {
        PendingAssets.prompts(at, r)
    }
    fn shader_list(&self, at: &build_driver::stages::AssetPlaces<'_>, r: &Reporter) -> Result<()> {
        PendingAssets.shader_list(at, r)
    }
    fn pipelines(&self, at: &build_driver::stages::AssetPlaces<'_>, r: &Reporter) -> Result<()> {
        PendingAssets.pipelines(at, r)
    }
    fn window_icon(&self, at: &build_driver::stages::AssetPlaces<'_>, r: &Reporter) -> Result<()> {
        PendingAssets.window_icon(at, r)
    }
    fn game_banner(&self, at: &build_driver::stages::AssetPlaces<'_>, r: &Reporter) -> Result<()> {
        PendingAssets.game_banner(at, r)
    }
}

#[test]
fn a_build_whose_compile_fails_leaves_the_old_build_s_assets_in_the_game_folder() {
    let d = scratch("assets-staged");
    let root = tree(&d);
    let game = FakeGame { romfs_done: AtomicBool::new(false) };
    let compile = FakeCompile { fail: AtomicBool::new(false) };
    let assets = TextAssets(Mutex::new("the first build's"));
    let lift = build_driver::stages::LiftStage;
    let st = Stages { game: &game, lift: &lift, compile: &compile, assets: &assets };
    let out = d.join("Longshot");
    let mut o = BuildOptions::new(GameSource::Nup(d.join("game.nup")), &out);
    (o.root, o.work, o.store, o.prepare_shaders) = (Some(root), Some(d.join("work")), Some(d.join("store")), false);
    let p = Places::of(&o).unwrap();
    let quiet = || Reporter::to(Format::Json, Box::new(Buf::default()));
    build::build(&o, &p, &st, &quiet()).unwrap();
    let text = out.join("data/texts/msg.sarc");
    assert_eq!(std::fs::read_to_string(&text).unwrap(), "the first build's");
    // (the next build's texts are made beside its compile, which fails: the game folder keeps the first build's)
    *assets.0.lock().unwrap() = "the second build's";
    compile.fail.store(true, Ordering::SeqCst);
    assert!(build::build(&o, &p, &st, &quiet()).is_err());
    assert_eq!(std::fs::read_to_string(&text).unwrap(), "the first build's");
    // (the build after, whose compile works, puts them in)
    compile.fail.store(false, Ordering::SeqCst);
    build::build(&o, &p, &st, &quiet()).unwrap();
    assert_eq!(std::fs::read_to_string(&text).unwrap(), "the second build's");
}

/// A mod's patch that makes f0's `add` (main + 0x14) a `bl` into .rodata (main + 0x200), where no code is.
const STRAY: u32 = 0x9400_007b;

/// `mem` as an NSO: one segment of it all, stored plainly, no hash (what the build reads of main again: its bytes).
fn nso(mem: &[u8]) -> Vec<u8> {
    let mut raw = vec![0u8; 0x100];
    raw[..4].copy_from_slice(b"NSO0");
    let size = mem.len() as u32;
    for (i, (at, len)) in [(0, size), (size, 0), (size, 0)].into_iter().enumerate() {
        let file = 0x100 + at;
        raw[0x10 + 0x10 * i..0x14 + 0x10 * i].copy_from_slice(&file.to_le_bytes());
        raw[0x14 + 0x10 * i..0x18 + 0x10 * i].copy_from_slice(&at.to_le_bytes());
        raw[0x18 + 0x10 * i..0x1c + 0x10 * i].copy_from_slice(&len.to_le_bytes());
        raw[0x60 + 4 * i..0x64 + 4 * i].copy_from_slice(&len.to_le_bytes());
    }
    raw.extend_from_slice(mem);
    raw
}

/// [`FakeGame`]'s read stage with one mod, `local/stray`, whose patch ([`STRAY`]) the build takes behind a switch, the
/// mod on or off in the profile: main is in the exefs (the game's own bytes), and the image takes the patch while the
/// build does (the mod on, or its switch).
struct SwitchedGame {
    game: FakeGame,
    on: bool,
}

impl SwitchedGame {
    fn files(&self) -> Vec<PatchFile> {
        let writes = STRAY.to_le_bytes().into_iter().enumerate().map(|(i, b)| (0x14 + i as u64, b)).collect();
        vec![PatchFile {
            mod_name: "local/stray".into(),
            file: "stray.ips".into(),
            hash: "00000000".into(),
            kind: Kind::Code,
            note: String::new(),
            on: self.on,
            writes,
            switch: Some(0),
        }]
    }
}

impl GameFiles for SwitchedGame {
    fn check(&self, game: &GameSource) -> Result<Check> {
        self.game.check(game)
    }
    fn disk(&self, folder: &Path) -> Disk {
        self.game.disk(folder)
    }
    fn check_writable(&self, out: &Path) -> Result<()> {
        self.game.check_writable(out)
    }
    fn read_exefs(&self, game: &GameSource, exefs: &Path, staging: &Path, r: &Reporter) -> Result<GameRead> {
        let read = self.game.read_exefs(game, exefs, staging, r)?;
        build_core::fsx::write_if_changed(&exefs.join("main"), &nso(&memory(&[])))?;
        Ok(read)
    }
    fn patches(&self, exefs: &Path, _: Option<&Path>, _: &Path, _: &Reporter) -> Result<Patches> {
        let main = game_files::nso::Nso::load(&exefs.join("main"))?;
        let files = self.files();
        Ok(Patches {
            list: game_files::patches::list_text(&files),
            applied: files.len(),
            switches: game_files::switches::table_text(&main, &files).unwrap_or_default(),
            files,
            modules: Vec::new(),
        })
    }
    fn image(&self, _: &Path, p: &mut Patches, _: &BTreeSet<String>, image: &Path, _: &Reporter) -> Result<()> {
        let writes: Vec<(u64, u8)> = p.files.iter().filter(|f| f.takes()).flat_map(|f| f.writes.clone()).collect();
        write_image(image, &writes);
        Ok(())
    }
    fn romfs(&self, game: &GameSource, out: &Path, staging: &Path, r: &Reporter) -> Result<RomfsPlaced> {
        self.game.romfs(game, out, staging, r)
    }
}

/// A whole build of [`SwitchedGame`] (`on`: the mod in the profile) into the game folder it names, with its events.
fn switched_build(name: &str, on: bool) -> (Result<()>, PathBuf, Vec<serde_json::Value>) {
    let d = scratch(name);
    let root = tree(&d);
    let out = d.join("Longshot");
    let mut o = BuildOptions::new(GameSource::Nup(d.join("game.nup")), &out);
    (o.root, o.work, o.store, o.prepare_shaders) = (Some(root), Some(d.join("work")), Some(d.join("store")), false);
    let game = SwitchedGame { game: FakeGame { romfs_done: AtomicBool::new(false) }, on };
    let compile = FakeCompile { fail: AtomicBool::new(false) };
    let lift = build_driver::stages::LiftStage;
    let st = Stages { game: &game, lift: &lift, compile: &compile, assets: &PendingAssets };
    let p = Places::of(&o).unwrap();
    let buf = Buf::default();
    let built = build::build(&o, &p, &st, &Reporter::to(Format::Json, Box::new(buf.clone()))).map(|_| ());
    (built, out, events(&buf))
}

/// The mod on: built in as the profile has it, its patch still calls where no code is (the version the switch made
/// unsafe is the one the player chose). The build stops, in the player's words, naming the mod and the place.
#[test]
fn a_switched_mod_on_whose_patch_calls_where_no_code_is_stops_the_build() {
    let (built, out, _) = switched_build("switched-stray-on", true);
    let Err(e) = built else {
        panic!("the build accepted local/stray, on, calling into .rodata at 0x80000200");
    };
    assert!(matches!(e, Error::Player { code: "unsafe_patch_switch", .. }), "{e:?}");
    let text = e.to_string();
    assert!(text.contains("local/stray") && text.contains("80000200"), "{text}");
    assert!(!out.join("data/image.bin").exists(), "no game folder put together");
}

/// The mod off: its patch's version (the mod on) calls where no code is, so the mod is no switch but built in as the
/// profile has it, off: the image made again without its patch and lifted again, and the game folder has no switch
/// table (turned on at a start, the version would call into .rodata) and the game's own word in its image.
#[test]
fn a_switched_mod_off_whose_patch_calls_where_no_code_is_built_in_off() {
    let (built, out, ev) = switched_build("switched-stray-off", false);
    built.unwrap();
    assert!(
        !out.join(game_files::switches::FILE).exists(),
        "local/stray still a switch: on at a start, f0 would call into .rodata"
    );
    let image = std::fs::read(out.join("data/image.bin")).unwrap();
    assert_eq!(image[0x14..0x18], 0x9100_0400u32.to_le_bytes(), "f0's own add: the mod off, as the profile has it");
    let logs: Vec<&str> = ev.iter().filter(|e| e["type"] == "log").filter_map(|e| e["text"].as_str()).collect();
    assert!(logs.iter().any(|l| l.contains("local/stray") && l.contains("80000200")), "{logs:#?}");
}
