//! The texts' codes, their rewrite and the font's cmap against the C they were ported from
//! (`tests/oracles/prompts_texts.c`, built when a C compiler is there), and the engine callbacks over the stand-in
//! host's guest memory.

use std::path::{Path, PathBuf};
use std::process::Command;

use host_sys::fake;

use super::*;

/// The default controls: each Switch button on its default pad input, the keyboard's defaults (a few keys), W S A D.
fn default_bind() -> [i32; BINDS] {
    let mut b = [0; BINDS];
    b[..SW_N].copy_from_slice(&SWITCH_PAD);
    for (i, k) in [0x45, 0x51, 0x52, 0, 0x31, 0x32, 0x46, 0x47, 0x5A, 0x43, 0x0D, 0x1B, 0, 0, 0, 0].iter().enumerate() {
        b[SW_N + i] = *k;
    }
    b[BUTTON_BINDS..].copy_from_slice(&MOVE_DEFAULT);
    b
}

/// Controls changed: face buttons swapped, a paddle, keys moved (one under 0x30: no icon), the movement keys moved.
fn other_bind() -> [i32; BINDS] {
    let mut b = default_bind();
    b.swap(0, 1);
    b.swap(2, 3);
    b[6] = 18; // (a paddle: the default's icon)
    b[7] = -1;
    b[SW_N] = 0x20;
    b[SW_N + 2] = 0x41;
    b[BUTTON_BINDS] = 0x49;
    b[BUTTON_BINDS + 2] = 0;
    b
}

struct Oracle(PathBuf);

impl Oracle {
    fn build() -> Option<Oracle> {
        let cc = std::env::var("CC").unwrap_or_else(|_| "cc".into());
        if Command::new(&cc).arg("--version").output().is_err() {
            eprintln!("no C compiler ({cc}): the comparison with the C oracle is left out");
            return None;
        }
        let repo = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..");
        // One folder per build: tests run in parallel, and one test's compiler writing the
        // file another test runs fails that run with "Text file busy".
        static N: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
        let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        let dir = std::env::temp_dir().join(format!("game-prompts-oracle-{}-{n}", std::process::id()));
        std::fs::create_dir_all(&dir).ok()?;
        let exe = dir.join("prompts_texts");
        let ok = Command::new(&cc)
            .args(["-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS"])
            .arg(repo.join("tests/oracles/prompts_texts.c"))
            .arg("-o")
            .arg(&exe)
            .status()
            .ok()?;
        assert!(ok.success(), "the oracle builds");
        Some(Oracle(exe))
    }

    fn dir(&self) -> &Path {
        self.0.parent().expect("a folder")
    }

    fn run(&self, args: &[String]) -> String {
        let out = Command::new(&self.0).args(args).output().expect("the oracle runs");
        assert!(out.status.success(), "the oracle: {:?}", out.status);
        String::from_utf8(out.stdout).expect("text")
    }
}

fn args(face: i32, built: Option<bool>, bind: &[i32; BINDS]) -> Vec<String> {
    let mut v = vec![face.to_string()];
    if let Some(b) = built {
        v.push(i32::from(b).to_string());
    }
    v.extend(bind.iter().map(ToString::to_string));
    v
}

/// The oracle's stand-in key_slot, as the Rust's closure: given out in order, a key below 0x30 has no icon.
fn key_slot_of(slots: &mut Vec<(u8, u8)>, b: usize, k: i32) -> Option<u32> {
    if let Some(s) = slots.iter().position(|&(sb, sk)| usize::from(sb) == b && i32::from(sk) == k) {
        return Some(SLOT_BASE + s as u32);
    }
    if slots.len() == SLOTS || k < 0x30 {
        return None;
    }
    slots.push((b as u8, k as u8));
    Some(SLOT_BASE + slots.len() as u32 - 1)
}

#[test]
fn each_code_shows_what_the_c_showed() {
    let Some(o) = Oracle::build() else { return };
    let given = [(3u8, 0x51u8), (SW_N as u8 + 2, 0x41), (0, 0x45)];
    for face in 0..FACES {
        for built in [false, true] {
            for bind in [default_bind(), other_bind()] {
                for slots0 in [&given[..0], &given[..]] {
                    let mut a = vec!["codes".to_string()];
                    a.extend(args(face, Some(built), &bind));
                    a.push(slots0.len().to_string());
                    for &(b, k) in slots0 {
                        a.extend([b.to_string(), k.to_string()]);
                    }
                    let c_out = o.run(&a);
                    let mut slots = slots0.to_vec();
                    for line in c_out.lines() {
                        let mut it = line.split(' ');
                        let c: u32 = it.next().unwrap().parse().unwrap();
                        let want: i64 = it.next().unwrap().parse().unwrap();
                        let snapshot = slots.clone();
                        let got = text_code(c, face, &bind, built, &snapshot, |b, k| key_slot_of(&mut slots, b, k));
                        assert_eq!(
                            got.map_or(-1, i64::from),
                            want,
                            "U+{c:04X}, face {face}, keyboard built {built}, {} slots",
                            slots0.len()
                        );
                    }
                }
            }
        }
    }
}

/// UTF-8 of a code point from U+E000 up.
fn utf8(c: u32) -> [u8; 3] {
    [(0xE0 | c >> 12) as u8, (0x80 | (c >> 6 & 0x3F)) as u8, (0x80 | (c & 0x3F)) as u8]
}

#[test]
fn texts_are_rewritten_as_the_c_rewrote_them() {
    let Some(o) = Oracle::build() else { return };
    // (text, the prompts' codes, codes of others, broken sequences, one cut at the end)
    let mut text = b"Press ".to_vec();
    for c in SWITCH_CODE.iter().chain(&STATIC_CODE).chain(&STICK_CODE) {
        text.extend(utf8(*c));
        text.push(b' ');
    }
    for c in [0xE000, 0xEEC0, 0xF000 + 17 * 3 + 4, 0xF700 + 32 + 25, 0xF8C3, 0xF8D2, 0xFFFF] {
        text.extend(utf8(c));
    }
    text.extend([0xEE, 0x41, 0x80, 0xEF, 0x80, 0x41, 0xE3, 0x81, 0x82, 0xEF, 0x81]);
    for face in [0, 2, KEYBOARD] {
        for bind in [default_bind(), other_bind()] {
            let (src, dst) = (o.dir().join("text.in"), o.dir().join("text.out"));
            std::fs::write(&src, &text).unwrap();
            let mut a = vec!["text".to_string()];
            a.extend(args(face, Some(true), &bind));
            a.extend([src.display().to_string(), dst.display().to_string()]);
            let changed = o.run(&a).trim() == "1";
            let mut ours = text.clone();
            let mut slots = Vec::new();
            let got = rewrite(&mut ours, |c| {
                let snapshot = slots.clone();
                text_code(c, face, &bind, true, &snapshot, |b, k| key_slot_of(&mut slots, b, k))
            });
            assert_eq!(got, changed, "face {face}");
            assert_eq!(ours, std::fs::read(&dst).unwrap(), "face {face}");
        }
    }
}

/// A font (behind its header, decrypted) whose cmap's format 4 subtable, shared by two platforms, has a segment of its
/// own for each Switch button, d-pad and stick code and a few slots, the icons' codes by idDelta, and a range by the
/// glyph array.
fn font() -> Vec<u8> {
    let mut singles: Vec<u32> = SWITCH_CODE.iter().chain(&STATIC_CODE).chain(&STICK_CODE).copied().collect();
    singles.extend((0..6).map(|s| SLOT_BASE + s));
    singles.sort_unstable();
    // (start, end, delta, by the glyph array)
    let mut segs: Vec<(u32, u32, u32, bool)> = singles.iter().map(|&c| (c, c, 1, false)).collect();
    segs.push((0xF000, 0xF00F, 0, true));
    segs.push((PAD_BASE, STICK_GAME + 15, 0x10000 - PAD_BASE + 100, false));
    segs.push((0xFFFF, 0xFFFF, 1, false));
    segs.sort_by_key(|s| s.1);
    let n = segs.len();
    let mut st = Vec::new();
    let w16 = |v: &mut Vec<u8>, x: u32| v.extend((x as u16).to_be_bytes());
    w16(&mut st, 4);
    w16(&mut st, 0); // (length, below)
    w16(&mut st, 0);
    w16(&mut st, 2 * n as u32);
    for _ in 0..3 {
        w16(&mut st, 0);
    }
    for s in &segs {
        w16(&mut st, s.1);
    }
    w16(&mut st, 0);
    for s in &segs {
        w16(&mut st, s.0);
    }
    for s in &segs {
        w16(&mut st, s.2 & 0xFFFF);
    }
    let ranges_at = st.len();
    let glyphs_at = ranges_at + 2 * n;
    for (i, s) in segs.iter().enumerate() {
        w16(&mut st, if s.3 { (glyphs_at - (ranges_at + 2 * i)) as u32 } else { 0 });
    }
    for g in 0..16u32 {
        w16(&mut st, if g == 5 { 0 } else { 3000 + g });
    }
    let len = st.len() as u16;
    st[2..4].copy_from_slice(&len.to_be_bytes());
    let mut cmap = Vec::new();
    w16(&mut cmap, 0);
    w16(&mut cmap, 2);
    for (p, e) in [(0u32, 3u32), (3, 1)] {
        w16(&mut cmap, p);
        w16(&mut cmap, e);
        cmap.extend(20u32.to_be_bytes());
    }
    cmap.extend(&st);
    let mut otf = vec![0, 1, 0, 0];
    w16(&mut otf, 2);
    otf.extend([0; 6]);
    // (a table before the cmap, the cmap after it)
    let head_at = 12 + 32;
    otf.extend(b"head");
    otf.extend([0; 4]);
    otf.extend((head_at as u32).to_be_bytes());
    otf.extend(64u32.to_be_bytes());
    otf.extend(b"cmap");
    otf.extend([0; 4]);
    otf.extend((head_at as u32 + 64).to_be_bytes());
    otf.extend((cmap.len() as u32).to_be_bytes());
    otf.extend([0x55; 64]);
    otf.extend(&cmap);
    otf
}

#[test]
fn fonts_are_bound_and_pointed_as_the_c_bound_them() {
    let Some(o) = Oracle::build() else { return };
    let (src, dst) = (o.dir().join("font.in"), o.dir().join("font.out"));
    let f = font();
    std::fs::write(&src, &f).unwrap();
    for face in 0..FACES {
        for bind in [default_bind(), other_bind()] {
            let mut a = vec!["bind".to_string()];
            a.extend(args(face, None, &bind));
            a.extend([src.display().to_string(), dst.display().to_string()]);
            let bound: i32 = o.run(&a).trim().parse().unwrap();
            let mut ours = f.clone();
            assert_eq!(bind_font(&mut ours, face, &bind), bound, "face {face}");
            assert_eq!(ours, std::fs::read(&dst).unwrap(), "face {face}: the same font");
        }
    }
    for (code, to) in
        [(SLOT_BASE + 2, KEY_BASE + 0x41), (SLOT_BASE + 9, KEY_BASE + 0x41), (0xE040, 0xF005), (0xE040, 0xF00A)]
    {
        let a: Vec<String> =
            ["point".into(), code.to_string(), to.to_string(), src.display().to_string(), dst.display().to_string()]
                .into();
        let done = o.run(&a).trim() == "1";
        let mut ours = f.clone();
        assert_eq!(font_point(&mut ours, code, to), done, "U+{code:04X} to U+{to:04X}");
        assert_eq!(ours, std::fs::read(&dst).unwrap());
    }
    // (broken fonts: nothing, as the C)
    for cut in [0, 11, 40, 60] {
        let mut short = f[..cut].to_vec();
        assert_eq!(bind_font(&mut short, 0, &default_bind()), 0);
        assert!(!font_point(&mut short, 0xE040, 0xF701));
    }
}

#[test]
fn stick_icons_follow_the_movement_keys() {
    assert_eq!(stick_shows(0, &MOVE_DEFAULT), STICK_KEYS);
    assert_eq!(stick_shows(0, &[0x57, 0x49, 0x41, 0x44]), KEY_BASE + 0x49, "down alone, on another key");
    assert_eq!(stick_shows(2, &[0x57, 0x53, 0x49, 0x44]), STICK_GAME + 2, "left-right, one moved: the game's");
    assert_eq!(stick_shows(1, &[0, 0x53, 0x41, 0x44]), STICK_GAME + 1, "a way on no key");
    assert_eq!(stick_shows(9, &[0; 4]), STICK_KEYS + 9, "R's: the mouse's");
}

/// The engine callbacks and the host's font write over guest memory: one test, as they share the game's state.
#[test]
fn the_engine_callbacks_find_the_font_and_rewrite_the_texts() {
    fake::reset();
    let f = font();
    let n = f.len() as u32 + 8;
    let mut head = [0u8; 64];
    head.copy_from_slice(&f[..64]);
    // (nothing served yet: the glyphs are not looked at, the texts not rewritten)
    let (slot, face, stream, font_at) = (0x10_0000u64, 0x10_1000u64, 0x10_2000u64, 0x20_0000u64);
    fake::map(0x10_0000, 0x4000);
    fake::map(font_at - 8, 0x2000);
    fake::write_u64(slot + 8, face);
    fake::write_u64(face + 192, stream);
    fake::write_u64(stream, font_at - 8);
    fake::write_u64(stream + 8, u64::from(n));
    fake::write(font_at, &f);
    glyph(slot);
    assert_eq!(super::font_at(), 0);
    set_font_served(n, &head);
    set_keyboard_built(true);
    // (another font of another size: not looked at again)
    fake::write_u64(stream + 8, 99);
    glyph(slot);
    assert_eq!(super::font_at(), 0);
    OTHER_FACE.store(0, Ordering::Relaxed);
    fake::write_u64(stream + 8, u64::from(n));
    glyph(slot);
    assert_eq!(super::font_at(), font_at, "the font behind its header");

    // (a text box: its text at +0xf0, its length at +0x124, its status words at +8)
    let (box_, text, status) = (0x10_3000u64, 0x10_3800u64, 0x10_3400u64);
    let mut t = b"A: ".to_vec();
    t.extend(utf8(SWITCH_CODE[0]));
    t.extend(b" Up: ");
    t.extend(utf8(STATIC_CODE[1]));
    fake::write(text, &t);
    fake::write_u64(box_ + 0xf0, text);
    fake::write_u32(box_ + 0x124, t.len() as u32);
    fake::write_u64(box_ + 8, status);
    fake::write_u32(status, 1);
    fake::write_u32(status + 4, 0x20000);
    let controller = other_bind();
    text_draw(box_);
    assert_eq!(fake::read(text, t.len()), t, "before the font changed: the texts as the game has them");

    // (the font written anew: the texts follow, the box laid out again as its status allows)
    let mut moved = f.clone();
    moved[0] ^= 1;
    assert_eq!(font_write(&mut moved, 2, &controller), FontWrite::Moved, "the font's head not what the game holds");
    let mut short = f[..f.len() - 4].to_vec();
    assert_eq!(font_write(&mut short, 2, &controller), FontWrite::None, "another length");
    let mut new = f.clone();
    assert!(bind_font(&mut new, 2, &other_bind()) > 0);
    assert_eq!(font_write(&mut new, 2, &controller), FontWrite::Written);
    assert_eq!(fake::read(font_at, new.len()), new);
    text_draw(box_);
    let now = fake::read(text, t.len());
    let a = text_code(SWITCH_CODE[0], 2, &other_bind(), true, &[], |_, _| None).unwrap();
    let up = text_code(STATIC_CODE[1], 2, &other_bind(), true, &[], |_, _| None).unwrap();
    assert_eq!(&now[3..6], &utf8(a));
    assert_eq!(&now[11..14], &utf8(up));
    assert_eq!(
        u32::from_le_bytes(fake::read(status, 4).try_into().unwrap()),
        1 | 0x20000,
        "laid out again (drawn: not allowed)"
    );

    // (the keyboard face: a button on a key takes a slot, pointed at the key's icon where the game keeps the font)
    let keys = default_bind();
    let mut keyboard = f.clone();
    assert!(bind_font(&mut keyboard, KEYBOARD, &keys) > 0);
    let controller_text = now;
    fake::write(text, &t);
    text_layout(box_);
    assert_eq!(fake::read(text, t.len()), controller_text, "the replacement font is pending");

    let mut moved = keyboard.clone();
    moved[0] ^= 1;
    let mut short = keyboard[..keyboard.len() - 4].to_vec();
    for (candidate, expected) in [(&mut moved, FontWrite::Moved), (&mut short, FontWrite::None)] {
        assert_eq!(font_write(candidate, KEYBOARD, &keys), expected);
        assert_eq!(fake::read(font_at, new.len()), new);
        fake::write(text, &t);
        text_layout(box_);
        assert_eq!(fake::read(text, t.len()), controller_text, "the replacement font was rejected");
    }

    assert_eq!(font_write(&mut keyboard, KEYBOARD, &keys), FontWrite::Written);
    fake::write(text, &t);
    assert!(text_needs_refresh(box_), "the new installed mapping invalidates the old text");
    assert_eq!(fake::read(text, t.len()), t, "the refresh probe leaves the original text alone");
    assert_eq!(fake::read(font_at, keyboard.len()), keyboard, "the probe does not allocate a keyboard slot");

    // (the already requested layout runs after another face and bindings have been installed)
    let mut newest = f.clone();
    let newest_face = 3;
    assert!(bind_font(&mut newest, newest_face, &keys) > 0);
    assert_eq!(font_write(&mut newest, newest_face, &keys), FontWrite::Written);
    text_layout(box_);
    let now = fake::read(text, t.len());
    let newest_a = text_code(SWITCH_CODE[0], newest_face, &keys, true, &[], |_, _| None).unwrap();
    assert_ne!(newest_a, a, "the latest controller mapping differs from the earlier one");
    assert_ne!(newest_a, SLOT_BASE, "the probe's anticipated keyboard code was superseded");
    assert_eq!(&now[3..6], &utf8(newest_a), "native layout uses the most recently installed font");
    assert!(lock(&LIVE_FONT).slots.is_empty(), "the superseded keyboard slot remains unused");
    assert!(!text_needs_refresh(box_), "native layout clears the pending refresh");
    assert_eq!(fake::read(font_at, newest.len()), newest);

    // (a later keyboard install can still use the first slot)
    assert_eq!(font_write(&mut keyboard, KEYBOARD, &keys), FontWrite::Written);
    text_layout(box_);
    let now = fake::read(text, t.len());
    assert_eq!(&now[3..6], &utf8(SLOT_BASE), "A on E: the first slot");
    assert!(!text_needs_refresh(box_), "the native layout has refreshed the text");
    let q = fake::read(font_at, f.len());
    let mut want = keyboard.clone();
    assert!(font_point(&mut want, SLOT_BASE, KEY_BASE + 0x45));
    assert_eq!(q, want, "the slot pointed at E's icon");
    // (the next font written keeps the slot on its key)
    let mut again = f.clone();
    assert_eq!(font_write(&mut again, KEYBOARD, &keys), FontWrite::Written);
    let mut want = f.clone();
    assert!(font_point(&mut want, SLOT_BASE, KEY_BASE + 0x45));
    assert_eq!(fake::read(font_at, f.len()), want);
}

/// The codes here are the font's as the builder makes it (build-assets' prompts): the faces (the Switch, build-assets'
/// FACES, then the keyboard), the code points, the bases, the sticks' icons and ways, the default controls and movement
/// keys.
#[test]
fn the_codes_are_the_fonts_as_built() {
    use build_assets::prompts::{faces, glyphs, keys};

    assert_eq!(
        usize::try_from(FACES).unwrap(),
        faces::FACES.len() + 2,
        "the Switch, build-assets' FACES, then the keyboard"
    );
    assert_eq!(KEYBOARD, FACES - 1);
    assert_eq!(usize::try_from(PAD_ART_N).unwrap(), faces::PADS.len());
    assert_eq!(SW_N, faces::SW.len());
    assert_eq!(
        (PAD_BASE, FACE_CODES, STATIC_AT, BIND_BASE),
        (glyphs::PAD_BASE, glyphs::FACE_CODES, glyphs::STATIC_AT, glyphs::BIND_BASE)
    );
    assert_eq!(
        (KEY_BASE, SLOT_BASE, SLOTS, STICK_KEYS, STICK_GAME),
        (keys::KEY_BASE, keys::SLOT_BASE, keys::SLOTS as usize, keys::STICK_KEYS, keys::STICK_GAME)
    );
    assert_eq!(SWITCH_CODE, faces::SWITCH);
    assert_eq!(STATIC_CODE, faces::STATIC.map(|(c, _)| c));
    assert_eq!(STICK_CODE, keys::STICKS.map(|(c, _, _)| c));
    let pad_names = SWITCH_PAD.map(|p| faces::PADS[usize::try_from(p).unwrap()]);
    assert_eq!(pad_names, faces::DEFAULT, "an unbound Switch button's pad input is build-assets' DEFAULT");

    // (L's icons first, then R's; a bit a way: up, down, left, right)
    let ways: Vec<u32> = keys::STICKS
        .iter()
        .take_while(|(_, s, _)| *s == keys::Stick::Move)
        .map(|(_, _, w)| w.chars().map(|c| 1u32 << "udlr".find(c).unwrap()).sum())
        .collect();
    assert_eq!(ways, STICK_WAYS);
    assert!(keys::STICKS[ways.len()..].iter().all(|(_, s, _)| *s == keys::Stick::Cam));
    assert_eq!(MOVE_DEFAULT, ['u', 'd', 'l', 'r'].map(|w| i32::try_from(keys::move_key(w)).unwrap()));

    // (the code points don't overlap)
    assert!(faces::PADS.len() <= STATIC_AT as usize && STATIC_AT as usize + STATIC_CODE.len() <= FACE_CODES as usize);
    const {
        assert!(KEY_BASE + 256 <= STICK_KEYS && STICK_KEYS + 16 <= STICK_GAME);
    }
    const {
        assert!(SLOT_BASE as usize + SLOTS <= BIND_BASE as usize);
    }
}
