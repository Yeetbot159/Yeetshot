//! A play session's plumbing: the save trace and the Transition autosave, whether a map loads, and when Link's update
//! last ran; and the opening sites, where the mods' skipped events answer.
//!
//! # The new-game opening (build e0f3ccfa)
//!
//! `Sequence/Opening.module.ainb` asks for the events `Opening_Introduction` and `Opening_LoadingKokiriForest`
//! (`SeqOneShotRequestEvent`, `f_80d9a820`: the event's name is the pointer at the request's arg + 6800, the site
//! opening.request). `Opening_Introduction`'s flowchart writes the state on both of its paths: the clock at 6:00,
//! Meet_DekuTree's challenge Step01, the forest terrain pin, then an EventTransition to the timeline `Dm_Kokiri_0030`.
//! Its own skip query (`IsEventSkipedMostRecent`, `f_80de6cb0`, the site opening.skipQuery) then takes the short
//! edge: Navi warped to the position that edge names, the in-game music, Navi's talked flag, the camera handed back,
//! and an autosave. `Opening_LoadingKokiriForest`'s flowchart plays the timeline `Dm_Kokiri_0000` and then waits until
//! the forest's map has loaded. Neither timeline writes save data. Meet_DekuTree is a later flow, not one of these.
//!
//! Skip opening (the Skip title screen mod's row) is two of the mods' skipped events ([`crate::skips`]): the request
//! is still sent, so the flowchart applies that short edge; the timelines are not started (`f_83b5bfb0` is their only
//! starter, the EventTransition at `0x80eaba00`, the site opening.timeline): leaving bit 0 of the timeline player's
//! `+0xf25` clear makes that caller take its own exit, which finishes the action node. The skip query is answered yes
//! only while one of the skipped requests is the latest. The arm drops at the request of any other event, and once
//! Link updates with no event playing.

use std::sync::atomic::{AtomicI64, Ordering};
use std::sync::{Mutex, OnceLock};

use game_sites::SiteCx;
use guest::GuestCtx;
use host_sys::log;

use crate::flags::GameData;
use crate::layout::session as layout;
use crate::mem;

// ---- the game's settings read here ----

/// Whether Transition autosave is on: the Debug tab's Autosave (`autosave:`, its old option number 59), read from the
/// game's settings snapshot at each save request, so no knob can be left unset; on with no snapshot yet (the game's
/// own autosave as Link crosses between maps, as shipped). Off, the save manager's requests of it are dropped, as they are
/// while the benchmark's tour holds it.
#[must_use]
pub fn transition_autosave() -> bool {
    !host_sys::files::autosave_held() && host_sys::settings_link::now().is_none_or(|s| s.autosave != 0)
}

// ---- the opening sites ----

/// opening.request (entry): the mods' skips observe the request; the function goes on.
pub(crate) fn on_opening_request(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let _ = crate::skips::site(g, crate::skips::SiteMode::Request);
    0
}

/// opening.timeline (entry, can return): non-zero leaves the timeline unstarted (a mod's skip).
pub(crate) fn on_opening_timeline(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    i32::from(crate::skips::site(g, crate::skips::SiteMode::Timeline) == Some(true))
}

/// opening.skipQuery (entry, can return): non-zero answers the query (x0 set by the mods' skips).
pub(crate) fn on_opening_skip_query(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    i32::from(crate::skips::site(g, crate::skips::SiteMode::SkipQuery) == Some(true))
}

// ---- Debug > Skip cinematics (event.skip) ----

const EVENT_SKIP_GRACE_NS: i64 = 750_000_000;

#[derive(Default)]
struct EventSkipState {
    seen_player: u64,
    seen_start_ns: i64,
    seen_name: String,
    logged_name: String,
}

impl EventSkipState {
    fn reset(&mut self) {
        self.seen_player = 0;
        self.seen_start_ns = 0;
        self.seen_name.clear();
    }
}

static EVENT_SKIP: Mutex<EventSkipState> = Mutex::new(EventSkipState {
    seen_player: 0,
    seen_start_ns: 0,
    seen_name: String::new(),
    logged_name: String::new(),
});

/// Pure decision helper for `on_event_skip`: enforces gameplay state, `Dm_*` filtering
/// (excluding `Dm_SY_BancChange*`), and a frame-rate-independent 750 ms fade-in grace period.
fn event_skip_step(
    state: &mut EventSkipState,
    enabled: bool,
    in_game: bool,
    player: u64,
    name: &str,
    now_ns: i64,
) -> (bool, bool) {
    if !enabled || !in_game {
        state.reset();
        return (false, false);
    }
    if name.is_empty() || !name.starts_with("Dm_") || name.starts_with("Dm_SY_BancChange") {
        return (false, false);
    }
    if state.seen_player != player || state.seen_name != name {
        state.seen_player = player;
        state.seen_name.clear();
        state.seen_name.push_str(name);
        state.seen_start_ns = now_ns;
    }
    if now_ns - state.seen_start_ns < EVENT_SKIP_GRACE_NS {
        return (false, false);
    }
    let newly_logged = if state.logged_name != name {
        state.logged_name.clear();
        state.logged_name.push_str(name);
        true
    } else {
        false
    };
    (true, newly_logged)
}

/// event.skip (`f_83b6b870+0x6f0`): when Debug > Skip cinematics is enabled during gameplay,
/// sets bit 2 of `w8` after a 750 ms fade-in grace period so EventManager skips `Dm_*` cutscenes.
pub(crate) fn on_event_skip(cx: &mut SiteCx<'_, '_>) -> i32 {
    let enabled = host_sys::settings_link::now().is_some_and(|s| s.skip_cinematics != 0);
    let in_game = crate::state::read().is_some_and(|s| s.mode != crate::state::Mode::Title);
    let player = cx.guest().x(23);
    let mut name = String::new();
    if enabled
        && in_game
        && player != 0
        && let Some(name_ptr) = mem::read::<u64>(player, 8)
        && name_ptr != 0
    {
        let mut buf = [0u8; 80];
        let mut len = 0;
        for (i, at) in buf.iter_mut().enumerate().take(79) {
            let Some(b) = mem::read::<u8>(name_ptr, i as u64) else { break };
            if b == 0 {
                break;
            }
            *at = b;
            len = i + 1;
        }
        if let Ok(s) = std::str::from_utf8(&buf[..len]) {
            name.push_str(s);
        }
    }
    let now_ns = host_sys::time::now_ns();
    let (skip, newly_logged) = {
        let mut st = EVENT_SKIP.lock().unwrap_or_else(|e| e.into_inner());
        event_skip_step(&mut st, enabled, in_game, player, &name, now_ns)
    };
    if skip {
        let x8 = cx.guest().x(8);
        cx.guest().set_x(8, x8 | 4);
        if newly_logged {
            log::info(&format!("cinematic skip: {name} triggered EventManager skip"));
        }
    }
    0
}

// ---- the save requests ----

/// Whether `HOS_GAME_TRACE_SAVES` is on: each save request logged, read once.
fn trace_saves() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| host_sys::paths::switch("HOS_GAME_TRACE_SAVES").is_some_and(|v| switch_on(&v)))
}

/// A switch's value read as the switches' one rule (`env_on`): "", "0", "false", "off" or "no" (any case, spaces
/// around it not counted) is off; anything else on.
#[must_use]
pub fn switch_on(value: &str) -> bool {
    let v = value.trim_matches([' ', '\t']).to_ascii_lowercase();
    !matches!(v.as_str(), "" | "0" | "false" | "off" | "no")
}

/// Whether a save request is the Transition autosave's, which the setting may drop: asked through the save manager's
/// queueing call (`caller`, the site's LR) from one of the transition's sites (`parent`, kept on the stack) with its
/// reason (w1), and mode 0 (w2).
#[must_use]
pub fn is_transition_autosave(caller: u64, parent: u64, reason: u32, mode: u32) -> bool {
    caller == layout::SAVE_QUEUE_CALLER && mode == 0 && layout::TRANSITION_SITES.contains(&(parent, reason))
}

/// Who is told of a save request that goes on, beside the item service and the game watch: the script mods'
/// storage, from [`crate::engine::Wiring`] at the start. Any thread; it must be cheap.
static SAVE_LISTENER: OnceLock<fn()> = OnceLock::new();

/// The start's wiring taken ([`crate::engine::install`]).
pub(crate) fn wire(w: crate::engine::Wiring) {
    let _ = SAVE_LISTENER.set(w.save_request);
}

/// save.request (`hos_game_trace_save`): a save request before the save manager queues it, traced, and dropped when it
/// is the Transition autosave and that is off (`true`: dropped, x0 = 0). One that goes on is told to the item service,
/// the game watch and the API's storage.
pub fn trace_save(g: &mut GuestCtx<'_>) -> bool {
    let caller = g.lr();
    let parent = if caller == layout::SAVE_QUEUE_CALLER { layout::SAVE_PARENT.read(g.sp()).unwrap_or(0) } else { 0 };
    let trace = trace_saves();
    if trace {
        log::info(&format!(
            "save trace: reason={} mode={} caller={caller:#x} request_site={:#x}",
            g.w(1),
            g.w(2),
            if parent != 0 { parent } else { caller }
        ));
    }
    if is_transition_autosave(caller, parent, g.w(1), g.w(2)) && !transition_autosave() {
        if trace {
            log::info("save trace: transition autosave suppressed");
        }
        g.set_x(0, 0);
        return true;
    }
    // (the game's save moment: the script mods' storage, the item service's grants given before it are in this save,
    // and longshot/game's saveWriting at the next frame)
    if let Some(f) = SAVE_LISTENER.get() {
        f();
    }
    crate::items::note_save();
    crate::watch::note_save();
    false
}

/// save.request (entry, can return): non-zero drops the request (x0 = 0 set by [`trace_save`]).
pub(crate) fn on_save_request(cx: &mut SiteCx<'_, '_>) -> i32 {
    i32::from(trace_save(cx.guest()))
}

// ---- loading, and Link seen ----

/// Whether the game is loading a map (`hos_game_loading`): GameDataMgr's `Sequence_IsLoadingBanc`; `false` before
/// GameDataMgr is made or without the flag. Any thread: one byte of the game's, read.
#[must_use]
pub fn loading() -> bool {
    GameData::current().and_then(|m| m.bool(layout::SEQ_IS_LOADING_BANC)) == Some(true)
}

/// Link's update counts as now for this long after it ran.
pub const PLAYER_SEEN_NS: i64 = 250_000_000;

/// When Link's update last ran (the host's clock), 0 never.
static PLAYER_SEEN: AtomicI64 = AtomicI64::new(0);

/// Link's update ran now (from the player's update: [`crate::debug::player_update`]).
pub fn note_player_seen() {
    PLAYER_SEEN.store(host_sys::time::now_ns(), Ordering::Release);
}

/// When Link's update last ran (`hos_game_player_seen_ns`, the Discord status's), `None` never.
#[must_use]
pub fn player_seen_ns() -> Option<i64> {
    let t = PLAYER_SEEN.load(Ordering::Acquire);
    (t != 0).then_some(t)
}

/// Whether Link's update ran within [`PLAYER_SEEN_NS`] (`hos_game_player_seen`: Skip title's wait for play, the
/// flight's double jump).
#[must_use]
pub fn player_seen() -> bool {
    player_seen_ns().is_some_and(|t| host_sys::time::now_ns() - t < PLAYER_SEEN_NS)
}

/// Whether the record at `actor` is Link's (`hos_game_is_player`): the player's vtable, which other actors share, and
/// a resource named "Player".
#[must_use]
pub fn is_player(actor: u64) -> bool {
    if mem::read::<u64>(actor, 0) != Some(layout::PLAYER_VTABLE) {
        return false;
    }
    let Some(resource) = layout::PLAYER_RESOURCE.read_ptr(actor) else { return false };
    layout::RESOURCE_NAME_HEAD.read(resource) == Some(layout::RESOURCE_NAME_HEAD_IS)
        && layout::RESOURCE_NAME_TAIL.read(resource) == Some(layout::RESOURCE_NAME_TAIL_IS)
        && layout::RESOURCE_NAME_END.read(resource) == Some(0)
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    const MEM: u64 = 0x8000_0000;

    #[test]
    fn a_tour_holds_the_autosave_whatever_the_setting() {
        assert!(transition_autosave());
        host_sys::files::hold_autosave(true);
        assert!(!transition_autosave());
        host_sys::files::hold_autosave(false);
        assert!(transition_autosave());
    }

    #[test]
    fn only_the_transition_autosave_is_dropped() {
        assert!(is_transition_autosave(0x80bc_7764, 0x80bc_7710, 6, 0));
        assert!(is_transition_autosave(0x80bc_7764, 0x80bc_7864, 2, 0));
        assert!(is_transition_autosave(0x80bc_7764, 0x832a_9764, 1, 0));
        assert!(!is_transition_autosave(0x80bc_7764, 0x80bc_7710, 2, 0), "another reason from that site");
        assert!(!is_transition_autosave(0x80bc_7764, 0x80bc_7710, 6, 1), "a mode other than 0");
        assert!(!is_transition_autosave(0x8000_0000, 0x80bc_7710, 6, 0), "through another caller");
    }

    #[test]
    fn autosave_off_in_the_settings_drops_the_transition_autosave() {
        use host_sys::settings_abi::LsSettings;
        use host_sys::settings_link::apply;
        let with = |autosave: i32| -> &'static LsSettings {
            Box::leak(Box::new(LsSettings { autosave, ..LsSettings::new(1) }))
        };
        apply(with(0), with(0));
        assert!(!transition_autosave(), "Autosave: Off");
        apply(with(1), with(1));
        assert!(transition_autosave());
    }

    #[test]
    fn switches_read_as_env_on() {
        for off in ["", "0", " off ", "FALSE", "No"] {
            assert!(!switch_on(off), "{off:?}");
        }
        for on in ["1", "yes", "anything"] {
            assert!(switch_on(on), "{on:?}");
        }
    }

    #[test]
    fn link_is_the_player_record_named_player() {
        fake::reset();
        fake::map(MEM, 0x1000);
        let actor = MEM;
        let resource = MEM + 0x100;
        fake::write_u64(actor, layout::PLAYER_VTABLE);
        fake::write_u64(actor + layout::PLAYER_RESOURCE.offset(), resource);
        fake::write(resource + layout::RESOURCE_NAME_HEAD.offset(), b"Player\0");
        assert!(is_player(actor));
        fake::write(resource + layout::RESOURCE_NAME_HEAD.offset(), b"Players");
        assert!(!is_player(actor), "a longer name");
        fake::write_u64(actor, 0x1234);
        assert!(!is_player(actor));
    }

    #[test]
    fn event_skip_respects_grace_period_and_filters() {
        let mut st = EventSkipState::default();
        // Disabled or title screen never skips.
        assert_eq!(event_skip_step(&mut st, false, true, 0x500, "Dm_HrlCastle_0000", 1_000_000_000), (false, false));
        assert_eq!(event_skip_step(&mut st, true, false, 0x500, "Dm_HrlCastle_0000", 2_000_000_000), (false, false));
        // Non-cinematic events (Dm_SY_BancChange*, Npc_*) are ignored even after >750 ms.
        assert_eq!(
            event_skip_step(&mut st, true, true, 0x500, "Dm_SY_BancChangeArrive_01", 3_000_000_000),
            (false, false)
        );
        assert_eq!(event_skip_step(&mut st, true, true, 0x500, "Npc_Hylia_001", 4_000_000_000), (false, false));
        // 60 FPS simulation: waits 750 ms before skipping.
        let mut t = 5_000_000_000i64;
        for _ in 0..45 {
            assert_eq!(event_skip_step(&mut st, true, true, 0x500, "Dm_HrlCastle_0000", t), (false, false));
            t += 16_666_667;
        }
        assert_eq!(event_skip_step(&mut st, true, true, 0x500, "Dm_HrlCastle_0000", t), (true, true));
        // 120 FPS simulation reusing the same EventPlayer* for a new cutscene resets grace period.
        for _ in 0..90 {
            assert_eq!(event_skip_step(&mut st, true, true, 0x500, "Dm_Kokiri_0000", t), (false, false));
            t += 8_333_333;
        }
        t += 8_333_333;
        assert_eq!(event_skip_step(&mut st, true, true, 0x500, "Dm_Kokiri_0000", t), (true, true));
    }
}
