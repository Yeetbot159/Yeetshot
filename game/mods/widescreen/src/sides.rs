//! Ultrawide's menu sides: when the renderer shows the sides of the middle 16:9 out of focus or black. Whether the
//! frame drew the game's world is the scene mod's (`system/scene`, which the present passes in); this mod watches the
//! item wheel's program (`gfx.programs`, [`WHEEL`]) on the main thread ([`note_wheel`]) and decides at each present
//! ([`decide`]); the renderer knows no program and no menu, only the [`Sides`] the present gives it.
//!
//! A frame that draws no world is a menu: the pause and system menus, the map, a loading screen or a movie. A menu's
//! layout is set up once, when it is first opened, so the sides show whenever no world is drawn. The item wheel draws
//! no world either, but its background is the last frame of play over the whole picture, as on the console: its sides
//! are left as the game draws them.

use std::sync::atomic::{AtomicBool, Ordering};

use crate::picture::{KEEP_ALL, KEEP_COMMON, KEEP_LOADING_FADE};

/// The item wheel's background (the last frame of play, blurred, over the whole picture): drawn behind the wheel only,
/// not the pause menu or the map.
pub const WHEEL: &str = "02ff9920c2571cc2";
/// The wheel [`note_wheel`] asks about: seen in the last 4 presents, 3 presents' grace for a frame the world skips.
pub const GRACE: i64 = 4;
/// The screens the middle 16:9 menus (Ultrawide menus: Blurred or Black) no longer keep whole: the pause and system
/// menus, and the loading fade, which the HUD's layout then places. The item wheel's background and the event fade keep
/// covering the whole picture.
pub const MENUS: u32 = KEEP_COMMON | KEEP_LOADING_FADE;

/// What the renderer's present takes (`game.h`'s `GameWideSides`).
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Sides {
    /// The middle 16:9's left edge, a share of the width (its right edge is `1 - x0`); 0 with no sides.
    pub x0: f32,
    /// 0 no sides, 1 out of focus, 2 black (the Ultrawide menus row's value).
    pub side: i32,
    /// The sides may show (a margin and Blurred or Black): the renderer keeps its scale pass ready for them.
    pub possible: bool,
}

impl Sides {
    /// No sides: what the renderer takes while the mod is off.
    pub const NONE: Sides = Sides { x0: 0.0, side: 0, possible: false };
}

/// What the watches saw: the world (the scene mod's) and the wheel (this mod's).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Seen {
    /// The world drawn (the scene mod's `world_drawn`).
    pub world: bool,
    /// [`WHEEL`] seen in the last [`GRACE`] presents.
    pub wheel: bool,
}

/// The screens the renderer keeps whole by the Ultrawide menus row (`wide_menus`: 0 Off, 1 Blurred, 2 Black,
/// 3 Extended).
#[must_use]
pub fn keep_mask(wide_menus: i64) -> u32 {
    if wide_menus != 0 { KEEP_ALL & !MENUS } else { KEEP_ALL }
}

/// The sides at a present, by the Ultrawide menus row, the picture's `margin` and what the watches saw. Without
/// either watch (`None`) there are no sides.
#[must_use]
pub fn decide(wide_menus: i64, margin: f32, seen: Option<Seen>) -> Sides {
    // (3, Extended: the menus at their own size with their side panes at the screen's edges: no sides of their own)
    let centred = wide_menus == 1 || wide_menus == 2;
    let Some(seen) = seen else { return Sides::NONE };
    let possible = centred && margin > 0.0;
    let menu = !seen.world && !seen.wheel;
    let (x0, side) = if possible && menu { (margin, i32::try_from(wide_menus).unwrap_or(0)) } else { (0.0, 0) };
    Sides { x0, side, possible }
}

static WATCHING: AtomicBool = AtomicBool::new(false);
static WHEEL_SEEN: AtomicBool = AtomicBool::new(false);

/// The watches are on (`true`) or gone.
pub(crate) fn set_watching(on: bool) {
    WATCHING.store(on, Ordering::Relaxed);
}

/// The watches are on.
pub(crate) fn watching() -> bool {
    WATCHING.load(Ordering::Relaxed)
}

/// What the wheel's watch saw, from the main thread's frame.
pub(crate) fn note_wheel(seen: bool) {
    WHEEL_SEEN.store(seen, Ordering::Relaxed);
}

/// What the watches saw last, for the present, with the scene mod's `world`; `None` without either.
#[must_use]
pub fn seen_now(world: Option<bool>) -> Option<Seen> {
    let world = world?;
    watching().then(|| Seen { world, wheel: WHEEL_SEEN.load(Ordering::Relaxed) })
}

#[cfg(test)]
mod tests {
    use super::*;

    const PLAY: Option<Seen> = Some(Seen { world: true, wheel: false });
    const MENU: Option<Seen> = Some(Seen { world: false, wheel: false });
    const WHEEL_UP: Option<Seen> = Some(Seen { world: false, wheel: true });

    #[test]
    fn a_menu_shows_the_sides_blurred_or_black() {
        assert_eq!(decide(1, 0.1, MENU), Sides { x0: 0.1, side: 1, possible: true });
        assert_eq!(decide(2, 0.1, MENU), Sides { x0: 0.1, side: 2, possible: true });
    }

    #[test]
    fn play_and_the_item_wheel_show_none() {
        assert_eq!(decide(1, 0.1, PLAY), Sides { x0: 0.0, side: 0, possible: true });
        assert_eq!(decide(1, 0.1, WHEEL_UP), Sides { x0: 0.0, side: 0, possible: true });
    }

    #[test]
    fn off_extended_or_16_9_show_none() {
        for (menus, margin) in [(0, 0.1), (3, 0.1), (1, 0.0)] {
            let s = decide(menus, margin, MENU);
            assert_eq!((s.x0, s.side, s.possible), (0.0, 0, false), "menus {menus}, margin {margin}");
        }
    }

    #[test]
    fn without_watches_there_are_no_sides() {
        assert_eq!(decide(1, 0.1, None), Sides::NONE);
        assert_eq!(seen_now(None), None, "no world known: no sides");
    }

    #[test]
    fn the_centred_menus_free_the_pause_menu_and_the_loading_fade() {
        assert_eq!(keep_mask(0), 0x1f);
        for menus in [1, 2, 3] {
            assert_eq!(keep_mask(menus), 0x15, "menus {menus}");
        }
    }

    /// The sources that may name the fog's composite, and nothing else of the list: ray tracing takes the lit scene at that
    /// draw (docs/dev/reference/ray-tracing.md), which has nothing to do with this mod's menus.
    const FOG_IN: [&str; 4] = ["vk_rt_gi.cpp", "vk_rt_lamps.cpp", "vk_rt_refl.cpp", "vk_rt_scene.cpp"];

    /// The renderer names none of the game's programs or menus: they are this mod's (`gpu/vk` checked here, game-free).
    #[test]
    fn the_renderer_names_no_program_of_ours() {
        let gpu = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../gpu/vk");
        for f in std::fs::read_dir(&gpu).expect("gpu/vk") {
            let path = f.expect("an entry").path();
            if !path.extension().is_some_and(|e| e == "cpp" || e == "h") {
                continue;
            }
            let text = std::fs::read_to_string(&path).expect("a source").to_lowercase();
            let fog_allowed = FOG_IN.iter().any(|f| path.ends_with(f));
            assert!(fog_allowed || !text.contains("1a7482c0"), "{} names the fog's composite", path.display());
            for needle in [WHEEL, "02ff9920", "kmenus", "world_drawn_at", "wheel_drawn_at", "\"ultrawide_menus\""] {
                assert!(!text.contains(needle), "{} names {needle}", path.display());
            }
        }
    }
}
