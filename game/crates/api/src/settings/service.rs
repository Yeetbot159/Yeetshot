//! The settings service (`longshot/settings`, spec 11.5): every mod's declared settings, their values, and
//! `settings.changed`; and the menu's rows of them. A native mod's settings are declared at its registration
//! ([`Settings::declare_native`]), a script mod's at its start ([`Settings::attach`]) from the same manifest fields (`mod.toml`):
//! a setting is kept and shown the same whichever kind of mod declares it.
//!
//! Where a value is kept (its [`Store`]):
//!
//! - with a scope ([`Store::Global`], [`Store::Profile`], [`Store::Save`]): in the mod's settings store beside its data
//!   ([`Storage::setting_get`]), each in its scope's file, so it persists across restarts and the launcher reads it
//!   with the game closed;
//! - with `"store": "options"` ([`Store::Options`]): in `longshot_options.ini` under its key ([`OptionsFile`]), so a
//!   player's file reads as before; a key one mod holds no other may take, nor a mod not Longshot's a key of the
//!   renderer's own ([`Settings::refused`]);
//! - with `"store": "run"` ([`Store::Run`]): in memory for the run alone.
//!
//! A setting with a `"place"` is a row of the menu ([`Settings::publish_menu`]), a native mod's every setting.
//!
//! A value read back is checked against its setting again: one that is not one of its values any more reads as the
//! default. Three places change a value: the mod (`settings.set`, main thread), the player in the Mods tab or the
//! game's menu (queued from the menu's thread, made at the phase), and a save (a setting of scope `save` follows the
//! slot). Each change is queued, and `settings.changed` fires for it after `update` (order 12), once a setting a frame,
//! to the mod alone; a native mod hears it through [`Mod::setting_changed`](crate::mods::Mod::setting_changed).
//!
//! A mod that asks for `audio` has one row more on its page: the host's Sound volume (`$soundVolume`, 0 to 100 in
//! steps of 5); one that asks for `ui.settings` has "Open debug page" (`$debugKey`, a keybind). Neither is declared by
//! the mod, read by a script or told by `settings.changed`.
//!
//! Site handlers on game threads read a setting through a [`Published`] value the service stores on each change.

use std::borrow::Cow;
use std::collections::{BTreeMap, BTreeSet};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex};

use game_sites::MainThread;
use serde_json::Value as J;

use super::decl::{self, Codec, Format, Section, SettingDecl, SettingKind, SettingValue, Store};
use super::options::OptionsFile;
use crate::bindings::Permission;
use crate::error::{ApiError, ApiResult, ErrorClass};
use crate::json;
use crate::manifest::setting::{self, LockedBy, SettingScope, SettingSpec, SettingType};
use crate::manifest::{ModManifest, Version};
use crate::storage::{Refused, Storage};
use crate::value::{Json, Value};

/// The options file's lines that are Longshot's own (its bookkeeping: the devices' ids and names, Auto (this PC)'s
/// hardware and tuning and the memory budget, the graphics mod's hidden settings; the file's version, the controls'
/// lines): a player's mod's setting can't be kept under one.
pub const OWN_LINES: [&str; 16] = [
    "options_version",
    "memory_budget",
    "auto_for",
    "auto_tuned",
    "auto_steps",
    "auto_output",
    "gpu_device_id",
    "audio_output_device_id",
    "audio_output_device_name",
    "microphone_device",
    "fullscreen_monitor_id",
    "fullscreen_monitor_name",
    "sprint_auto_bind",
    "mesh_shaders",
    "vram_budget",
    "toggle_set",
];
/// The options file the latest [`Settings`] was made over: [`options_line`]'s.
static OPTIONS_NOW: std::sync::RwLock<Option<Arc<dyn OptionsFile>>> = std::sync::RwLock::new(None);

/// The options file's line of `key` as the run has it (its value over the file's), `None` for none or before the
/// settings service starts: what a row's text reads of a line no setting's value holds (a missing device's name).
#[must_use]
pub fn options_line(key: &str) -> Option<String> {
    OPTIONS_NOW.read().unwrap_or_else(std::sync::PoisonError::into_inner).as_ref()?.line(key)
}

/// Changes waiting at once; more are dropped (logged): a mod hears of them as its next change.
pub const CHANGES: usize = 256;
/// The Sound volume row's key.
pub const SOUND_VOLUME: &str = "$soundVolume";
/// The Open debug page row's key.
pub const DEBUG_KEY: &str = "$debugKey";

/// The player's places for a mod's HUD roots (the Mods tab's HUD page; `services::shared`), kept in its store as a
/// setting of the host's, never on its page.
pub const HUD_KEY: &str = "$hudLayout";

/// Who changed a setting (`SettingSource`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Source {
    /// The player.
    Player,
    /// The mod itself.
    Mod,
    /// A save of the setting's scope.
    Save,
}

impl Source {
    /// Its name in the schema.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Source::Player => "player",
            Source::Mod => "mod",
            Source::Save => "save",
        }
    }
}

fn sound_volume() -> SettingSpec {
    SettingSpec {
        id: SOUND_VOLUME.into(),
        label: "Sound volume".into(),
        help: Some("How loud this mod's own sounds are, over the game's (after the Audio tab's Volume).".into()),
        kind: SettingType::Slider { min: 0.0, max: 100.0, step: 5.0, unit: Some("%".into()) },
        scope: SettingScope::Global,
        restart: false,
        default: J::from(100),
        ..host_row()
    }
}

fn debug_key() -> SettingSpec {
    SettingSpec {
        id: DEBUG_KEY.into(),
        label: "Open debug page".into(),
        help: Some(
            "A key that opens this mod's debug page over the game, and closes it again. None until you set one.".into(),
        ),
        kind: SettingType::Keybind,
        scope: SettingScope::Global,
        restart: false,
        default: setting::keybind(None, None),
        ..host_row()
    }
}

fn hud_layout() -> SettingSpec {
    SettingSpec {
        id: HUD_KEY.into(),
        label: "HUD layout".into(),
        help: None,
        kind: SettingType::Text { max_length: crate::services::shared::HUD_LAYOUT_BYTES, secret: false },
        scope: SettingScope::Global,
        restart: false,
        default: J::String("{}".into()),
        ..host_row()
    }
}

/// A row of the host's own: kept in the mod's global store, on its page alone.
fn host_row() -> SettingSpec {
    SettingSpec {
        id: String::new(),
        label: String::new(),
        help: None,
        kind: SettingType::Toggle,
        scope: SettingScope::Global,
        restart: false,
        default: J::Null,
        store: Store::Global,
        place: None,
        preset_exempt: false,
        shown_if: None,
        locked_by: None,
        hints: Vec::new(),
        default_text: None,
        display_scale: None,
        legacy_id: None,
        renamed_from: Vec::new(),
        native: crate::settings::NativeUse::default(),
    }
}

/// A native setting's unit as its spec holds it (`None`: none).
fn unit_of(d: &SettingDecl) -> Option<String> {
    (!d.format.unit.is_empty()).then(|| d.format.unit.to_string())
}

/// A native setting's value as its row shows it: [`value_text`], or its format's default text at the default.
fn row_text(d: &SettingDecl, s: &SettingSpec, v: &J) -> String {
    let text = value_text(s, v);
    match (&d.kind, &d.format.default_text) {
        (SettingKind::Slider { .. } | SettingKind::Number { .. }, Some(t)) if from_json(s, v) == d.default => {
            t.to_string()
        }
        _ => text,
    }
}

/// A native setting as the checks and the JSON forms see it.
#[must_use]
pub fn spec_of(d: &SettingDecl) -> SettingSpec {
    let kind = match &d.kind {
        SettingKind::Toggle => SettingType::Toggle,
        SettingKind::Choice { choices, .. } => {
            SettingType::Choice { options: choices.iter().map(|c| (*c).to_owned()).collect() }
        }
        SettingKind::Slider { lo, hi, step } => {
            SettingType::Slider { min: *lo as f64, max: *hi as f64, step: (*step).max(1) as f64, unit: unit_of(d) }
        }
        SettingKind::Number { lo, hi, step } => {
            SettingType::Number { min: Some(*lo), max: Some(*hi), step: *step, unit: unit_of(d) }
        }
        SettingKind::Text { max } => SettingType::Text { max_length: *max, secret: false },
        SettingKind::Color => SettingType::Color,
        SettingKind::Keybind => SettingType::Keybind,
        SettingKind::Button => SettingType::Button,
        SettingKind::Binding { pad, toggle } => SettingType::Binding { pad: *pad, toggle: *toggle },
    };
    let scope = match d.store {
        Store::Global | Store::Options | Store::Run => SettingScope::Global,
        Store::Profile => SettingScope::Profile,
        Store::Save => SettingScope::Save,
    };
    let hints = match &d.kind {
        SettingKind::Choice { hints, .. } => hints.iter().map(|h| (*h).to_owned()).collect(),
        _ => Vec::new(),
    };
    SettingSpec {
        id: d.key.to_string(),
        label: d.label.to_string(),
        help: (!d.help.is_empty()).then(|| d.help.to_string()),
        kind,
        scope,
        restart: d.restart,
        default: to_json(&d.default),
        store: d.store,
        place: (d.section.tab != "mods").then(|| d.section.clone()),
        preset_exempt: d.preset_exempt,
        shown_if: d.shown_if.as_ref().map(ToString::to_string),
        locked_by: d.locked_by.clone(),
        hints,
        default_text: d.format.default_text.as_ref().map(ToString::to_string),
        display_scale: d.format.scale,
        legacy_id: d.legacy_id,
        renamed_from: d.renamed_from.clone(),
        native: d.native.clone(),
    }
}

/// A setting's value as JSON.
#[must_use]
pub fn to_json(v: &SettingValue) -> J {
    match v {
        SettingValue::Bool(b) => J::Bool(*b),
        SettingValue::Int(i) => J::from(*i),
        SettingValue::Number(n) => J::from(*n),
        SettingValue::Text(t) => J::String(t.clone()),
        SettingValue::Keybind { key, pad } => setting::keybind(key.as_deref(), pad.as_deref()),
        SettingValue::None => J::Null,
    }
}

/// A JSON value as a setting's (of `s`'s type).
#[must_use]
pub fn from_json(s: &SettingSpec, v: &J) -> SettingValue {
    match &s.kind {
        SettingType::Toggle | SettingType::Binding { .. } => SettingValue::Bool(v.as_bool().unwrap_or(false)),
        SettingType::Choice { .. } | SettingType::Slider { .. } => SettingValue::Int(v.as_f64().unwrap_or(0.0) as i64),
        SettingType::Number { .. } => SettingValue::Number(v.as_f64().unwrap_or(0.0)),
        SettingType::Text { .. } | SettingType::Color => SettingValue::Text(v.as_str().unwrap_or("").to_owned()),
        SettingType::Keybind => SettingValue::Keybind {
            key: v.get("key").and_then(J::as_str).map(str::to_owned),
            pad: v.get("pad").and_then(J::as_str).map(str::to_owned),
        },
        SettingType::Button => SettingValue::None,
    }
}

/// A value as the options file's text (the forms of [`super::options`]).
#[must_use]
pub fn options_text(s: &SettingSpec, v: &J) -> String {
    match &s.kind {
        SettingType::Toggle | SettingType::Binding { .. } => if v.as_bool() == Some(true) { "1" } else { "0" }.into(),
        SettingType::Choice { .. } | SettingType::Slider { .. } | SettingType::Number { .. } => {
            json::number(v.as_f64().unwrap_or(0.0))
        }
        SettingType::Text { .. } | SettingType::Color => v.as_str().unwrap_or("").to_owned(),
        SettingType::Keybind => {
            let k = v.get("key").and_then(J::as_str).unwrap_or("");
            match v.get("pad").and_then(J::as_str) {
                Some(p) => format!("{k}+{p}"),
                None => k.to_owned(),
            }
        }
        SettingType::Button => String::new(),
    }
}

/// A line's text (the options file's, a switch's) as the setting's value, or `None` when it is not one of its values:
/// a toggle's `0`/`1`/`false`/`true`, a number, a text (and, for the game's own settings, a choice's or slider's
/// whole number, a colour, a keybind).
#[must_use]
pub fn line_value(s: &SettingSpec, text: &str) -> Option<J> {
    let v = match &s.kind {
        SettingType::Toggle | SettingType::Binding { .. } => match text {
            "0" | "false" => J::Bool(false),
            "1" | "true" => J::Bool(true),
            _ => return None,
        },
        SettingType::Number { .. } | SettingType::Choice { .. } | SettingType::Slider { .. } => {
            J::from(text.trim().parse::<f64>().ok()?)
        }
        SettingType::Text { .. } | SettingType::Color => J::String(text.to_owned()),
        SettingType::Keybind => {
            let (k, p) = text.split_once('+').map_or((text, None), |(k, p)| (k, Some(p)));
            setting::keybind((!k.is_empty()).then_some(k), p.filter(|p| !p.is_empty()))
        }
        SettingType::Button => return None,
    };
    setting::value_ok(s, &v).ok().map(|()| v)
}

/// A run's switch for a slider at a value in its range but not on a step (`RX_VK_VRAM_MB=768` on steps of 105): the steps are
/// the menu's arrows', and the renderer and the host take the switch's number as it is.
fn between_steps(s: &SettingSpec, text: &str) -> Option<J> {
    let SettingType::Slider { min, max, .. } = &s.kind else { return None };
    text.trim().parse::<f64>().ok().filter(|n| n >= min && n <= max).map(J::from)
}

/// The whole number at the start of a line, as C's `atoi` reads it (leading blanks, a sign, digits), `None` with none.
fn leading_int(text: &str) -> Option<i64> {
    let t = text.trim_start();
    let (neg, digits) = match t.as_bytes().first() {
        Some(b'-') => (true, &t[1..]),
        Some(b'+') => (false, &t[1..]),
        _ => (false, t),
    };
    let end = digits.bytes().take_while(u8::is_ascii_digit).count();
    let n: i64 = digits[..end].parse().ok()?;
    Some(if neg { -n } else { n })
}

/// `WxH` as two numbers, `(0, 0)` for anything else.
fn size_of_text(text: &str) -> (u32, u32) {
    let Some((w, h)) = text.trim().split_once(['x', 'X']) else { return (0, 0) };
    match (w.trim().parse::<u32>(), h.trim().parse::<u32>()) {
        (Ok(w), Ok(h)) if w > 0 && h > 0 => (w, h),
        _ => (0, 0),
    }
}

/// The lines a device's codec keeps its id and name in.
fn device_keys(codec: Codec) -> Option<(&'static str, Option<&'static str>)> {
    match codec {
        Codec::Device => Some(("audio_output_device_id", Some("audio_output_device_name"))),
        Codec::Monitor => Some(("fullscreen_monitor_id", Some("fullscreen_monitor_name"))),
        Codec::Mic => Some(("microphone_device", None)),
        Codec::Gpu => Some(("gpu_device_id", None)),
        _ => None,
    }
}

/// A setting's value as the options file holds it, `None` for no line or not one of its values. The engine's settings
/// (the area mods', [`super::AREA_MODS`]) keep the lines the renderer wrote, by their declaration's codec
/// ([`decl::NativeUse`]): a choice's `first` added to its index, `output_res`'s `WxH` (its place among this PC's output
/// sizes, `host_sys::settings_link::capabilities`), a monitor by its name, a device's choice of none by an empty id.
/// Every other setting reads as [`line_value`] reads its line.
fn options_value(options: &dyn OptionsFile, s: &SettingSpec) -> Option<J> {
    let n = &s.native;
    let choice = matches!(s.kind, SettingType::Choice { .. });
    let v = match n.codec {
        Codec::Size => {
            let (w, h) = size_of_text(&options.line(&s.id)?);
            if (w, h) == (0, 0) {
                J::from(0)
            } else {
                let caps = host_sys::settings_link::capabilities()?;
                let at = caps.sizes().iter().position(|z| u32::from(z.w) == w && u32::from(z.h) == h)?;
                J::from(at + 1)
            }
        }
        Codec::Monitor | Codec::Device => {
            let (id_key, _) = device_keys(n.codec)?;
            let id = options.line(id_key).unwrap_or_default();
            if id.trim().is_empty() {
                J::from(0)
            } else {
                // (the device by its id, where this PC's list has it now: the renderer's capabilities)
                let caps = host_sys::settings_link::capabilities()?;
                let ids = if n.codec == Codec::Monitor { caps.monitor_ids() } else { caps.output_ids() };
                J::from(ids.iter().position(|m| *m == id.trim_end())? + 1)
            }
        }
        // (a preset not installed now reads the default; its line stays until the player picks another)
        #[cfg(feature = "runtime")]
        Codec::Preset => {
            let text = crate::reshade::canonical(&options.line(&s.id)?);
            J::from(crate::reshade::installed().value_of(&text)?)
        }
        Codec::Int | Codec::Aspect | Codec::Mic | Codec::Gpu if choice => {
            J::from(leading_int(&options.line(&s.id)?)?.checked_sub(n.first)?)
        }
        // (the game's language by its code, its place in the row's list: 0, Auto, none chosen or one no mod on adds)
        Codec::Language => J::from(crate::game_languages::row_value(options.line(&s.id)?.trim_end())),
        // (the Menu theme: a built-in one's number, a mod's by its key; one not there: Modern dark)
        Codec::Theme => J::from(crate::themes::value_of(&options.line(&s.id)?)),
        // (Custom output size: output_res's line as the size typed, "" the game's own)
        Codec::OutputText => {
            let (w, h) = size_of_text(&options.line("output_res")?);
            J::String(if (w, h) == (0, 0) { String::new() } else { format!("{w}x{h}") })
        }
        // (a binding's Toggle: its toggle_<name> line, 1 on and anything else off, as the renderer read it)
        Codec::Binding => J::Bool(leading_int(&options.line(&n.codec.binding_line(&s.id)?)?)? == 1),
        // (a script mod's line under its id, else under an id it had before, `renamedFrom`: the engine's own are
        // read so by the settings file, game/crates/longshot-game/src/settings_file.rs)
        _ => {
            let line = options.line(&s.id).or_else(|| s.renamed_from.iter().find_map(|old| options.line(old)))?;
            return line_value(s, &line);
        }
    };
    setting::value_ok(s, &v).ok().map(|()| v)
}

/// Custom output size's text as `output_res`'s line, as its field took it: empty the game's own (`0x0`); else the
/// width, an x and the height, each rounded down to a multiple of 8, a size the game can draw (at least 640x360, at
/// most 7680x2160's pixels, from 5:4 to 48:9 in shape: `host/hos_wide_size.h` `hos_output_size_valid`).
pub fn output_text_line(text: &str) -> Result<String, String> {
    let t = text.trim();
    if t.is_empty() {
        return Ok("0x0".to_owned());
    }
    let parsed = t
        .split_once(['x', 'X'])
        .and_then(|(w, h)| Some((w.trim().parse::<u32>().ok()?, h.trim().parse::<u32>().ok()?)));
    let Some((w, h)) = parsed else { return Err("Type the width, an x, then the height: 3440x1440.".into()) };
    let (w, h) = (w & !7, h & !7);
    let pixels = u64::from(w) * u64::from(h);
    // (5:4 <= w/h <= 48:9, in whole numbers: 4w >= 5h... w*4 >= h*5 and w*9 <= h*48)
    let shaped = u64::from(w) * 4 >= u64::from(h) * 5 && u64::from(w) * 9 <= u64::from(h) * 48;
    if w < 640 || h < 360 || pixels > 7680 * 2160 || !shaped {
        return Err(
            "Not a size the game can draw: at least 640x360, at most 7680x2160's pixels, from 5:4 to 48:9 in shape."
                .into(),
        );
    }
    Ok(format!("{w}x{h}"))
}

/// The lines a value is written as (key, text), by its declaration's codec as [`options_value`] reads them; `Err` for a
/// value the file cannot hold here (an output size or a device not in the lists the game knows).
fn options_lines(
    s: &SettingSpec,
    v: &J,
    sampled: Option<&host_sys::settings_link::LsCapabilities>,
) -> Result<Vec<(String, String)>, String> {
    let n = &s.native;
    let choice = matches!(s.kind, SettingType::Choice { .. });
    let index = || v.as_i64().unwrap_or(0);
    Ok(match n.codec {
        Codec::Size => {
            let i = index();
            let text = if i <= 0 {
                "0x0".to_owned()
            } else {
                let caps = host_sys::settings_link::capabilities().ok_or("no output sizes known yet")?;
                let z = usize::try_from(i - 1)
                    .ok()
                    .and_then(|i| caps.sizes().get(i).copied())
                    .ok_or("not one of this PC's output sizes")?;
                format!("{}x{}", z.w, z.h)
            };
            vec![(s.id.clone(), text)]
        }
        Codec::Monitor | Codec::Device => {
            // (the device kept by its id and its name (for while it is unplugged), from this PC's lists: the capabilities)
            let (id_key, name_key) = device_keys(n.codec).ok_or("no device lines")?;
            let (id, name) = match usize::try_from(index() - 1) {
                Err(_) => (String::new(), String::new()),
                Ok(i) => {
                    let live;
                    let caps = if let Some(caps) = sampled {
                        caps
                    } else {
                        live = host_sys::settings_link::capabilities().ok_or("no devices known yet")?;
                        &live
                    };
                    let (ids, names) = if n.codec == Codec::Monitor {
                        (caps.monitor_ids(), caps.monitors())
                    } else {
                        (caps.output_ids(), caps.outputs())
                    };
                    (
                        ids.get(i).cloned().ok_or("not one of this PC's devices")?,
                        names.get(i).cloned().unwrap_or_default(),
                    )
                }
            };
            let mut out = vec![(id_key.to_owned(), id)];
            out.extend(name_key.map(|k| (k.to_owned(), name)));
            out
        }
        #[cfg(feature = "runtime")]
        Codec::Preset => {
            let text = crate::reshade::installed().text_of(index()).ok_or("not one of the presets installed")?;
            vec![(s.id.clone(), text)]
        }
        Codec::Int | Codec::Aspect | Codec::Mic | Codec::Gpu if choice => {
            let mut out = vec![(s.id.clone(), index().saturating_add(n.first).to_string())];
            // (a card or a microphone kept by its id too, so it is found again wherever this PC lists it: gpu_choice.h)
            let caps = || sampled.cloned().or_else(host_sys::settings_link::capabilities);
            if n.codec == Codec::Gpu {
                let card = usize::try_from(index() - 1).ok().and_then(|i| caps()?.gpu_ids().get(i).cloned());
                out.push(("gpu_device_id".to_owned(), card.unwrap_or_default()));
            }
            if n.codec == Codec::Mic {
                // (Off and Default first, then the microphones)
                let mic = usize::try_from(index() - 2).ok().and_then(|i| caps()?.mics().get(i).cloned());
                out.push(("microphone_device".to_owned(), mic.unwrap_or_default()));
            }
            out
        }
        // (the game's language by its code, never its place in the list, which the host and the launcher don't read;
        // Auto: an empty line, none chosen)
        Codec::Language => {
            let code = match index() {
                0 => String::new(),
                i => crate::game_languages::row_code(i).ok_or("not one of the game's languages")?,
            };
            vec![(s.id.clone(), code)]
        }
        Codec::Theme => {
            vec![(s.id.clone(), crate::themes::line_of(index()).ok_or("not one of the themes there are")?)]
        }
        Codec::OutputText => vec![("output_res".to_owned(), output_text_line(v.as_str().unwrap_or(""))?)],
        Codec::Binding => {
            let line = n.codec.binding_line(&s.id).ok_or("no toggle line")?;
            vec![(line, options_text(s, v))]
        }
        _ => vec![(s.id.clone(), options_text(s, v))],
    })
}

/// A setting's value published for site handlers on game threads: an atomic copy the service stores on each change.
#[derive(Debug)]
pub struct Published<T> {
    bits: AtomicU64,
    _t: std::marker::PhantomData<fn() -> T>,
}

impl<T> Default for Published<T> {
    fn default() -> Self {
        Self { bits: AtomicU64::new(0), _t: std::marker::PhantomData }
    }
}

/// A type a [`Published`] holds: whatever fits 64 bits.
pub trait Publish: Copy {
    /// It as bits.
    fn to_bits(self) -> u64;
    /// It of bits.
    fn of_bits(b: u64) -> Self;
    /// It of a setting's value.
    fn of_value(v: &SettingValue) -> Self;
}

impl Publish for bool {
    fn to_bits(self) -> u64 {
        u64::from(self)
    }
    fn of_bits(b: u64) -> Self {
        b != 0
    }
    fn of_value(v: &SettingValue) -> Self {
        match v {
            SettingValue::Bool(b) => *b,
            SettingValue::Int(i) => *i != 0,
            SettingValue::Number(n) => *n != 0.0,
            _ => false,
        }
    }
}

impl Publish for i64 {
    fn to_bits(self) -> u64 {
        self as u64
    }
    fn of_bits(b: u64) -> Self {
        b as i64
    }
    fn of_value(v: &SettingValue) -> Self {
        match v {
            SettingValue::Bool(b) => i64::from(*b),
            SettingValue::Int(i) => *i,
            SettingValue::Number(n) => *n as i64,
            _ => 0,
        }
    }
}

impl Publish for f64 {
    fn to_bits(self) -> u64 {
        f64::to_bits(self)
    }
    fn of_bits(b: u64) -> Self {
        f64::from_bits(b)
    }
    fn of_value(v: &SettingValue) -> Self {
        match v {
            SettingValue::Bool(b) => f64::from(u8::from(*b)),
            SettingValue::Int(i) => *i as f64,
            SettingValue::Number(n) => *n,
            _ => 0.0,
        }
    }
}

impl<T: Publish> Published<T> {
    /// The value now. Any thread: one relaxed load.
    #[must_use]
    pub fn get(&self) -> T {
        T::of_bits(self.bits.load(Ordering::Relaxed))
    }

    fn store(&self, v: T) {
        self.bits.store(v.to_bits(), Ordering::Relaxed);
    }
}

type Publisher = Box<dyn Fn(&SettingValue) + Send + Sync>;

/// One row of a mod's page in the Mods tab.
#[derive(Debug, Clone, PartialEq)]
pub struct SettingRow {
    /// The setting.
    pub spec: SettingSpec,
    /// Its value's JSON text now.
    pub value: String,
    /// Nothing valid is stored: its default.
    pub is_default: bool,
    /// The player may change it now (a save's only while a playthrough is open and its mod runs).
    pub editable: bool,
}

/// One row of the game's own settings, as the menu draws it (`game.h`'s menu rows).
#[derive(Debug, Clone, PartialEq)]
pub struct MenuRow {
    /// Its mod.
    pub mod_id: String,
    /// Its key (the options file's line).
    pub key: String,
    /// Its label.
    pub label: String,
    /// Its help.
    pub help: String,
    /// What it holds.
    pub kind: SettingKind,
    /// Where its row goes.
    pub section: Section,
    /// A change takes effect at the next start.
    pub restart: bool,
    /// Quality presets leave it alone.
    pub preset_exempt: bool,
    /// Its value now.
    pub value: SettingValue,
    /// Its value's text, as the row shows it.
    pub text: String,
    /// How a slider's or a number's value reads.
    pub format: Format,
    /// Its default (the format's default text is for it).
    pub default: SettingValue,
    /// Shown now (its `shown_if` setting is on).
    pub shown: bool,
    /// Why its mod locked it now (shown, the player's changes refused), empty when it is not.
    pub locked: String,
    /// What Longshot's own area mods say of it (empty for another mod's): its prompt's verb and question, a choice's
    /// first value and list, how its arrows move.
    pub native: super::NativeUse,
}

/// A menu edit: the mod, the key, the value, and the capabilities that supplied its displayed device choices.
type MenuEdit = (String, String, SettingValue, Option<Arc<host_sys::settings_link::LsCapabilities>>);

#[derive(Default)]
struct MenuShared {
    rows: Mutex<Arc<Vec<MenuRow>>>,
    edits: Mutex<Vec<MenuEdit>>,
}

/// The game's settings as the menu's thread reaches them: the rows' snapshot, and a setter.
#[derive(Clone, Default)]
pub struct MenuHandle {
    shared: Arc<MenuShared>,
}

impl MenuHandle {
    /// Every row of the game's settings now. Any thread.
    #[must_use]
    pub fn rows(&self) -> Arc<Vec<MenuRow>> {
        Arc::clone(&self.shared.rows.lock().unwrap_or_else(std::sync::PoisonError::into_inner))
    }

    /// A row's value set by the player; made at the next acquire phase (and told to its mod then). Any thread.
    pub fn set(&self, mod_id: &str, key: &str, value: SettingValue) {
        self.set_sampled(mod_id, key, value, None);
    }

    /// Queue a menu edit with the capabilities that supplied its displayed device choices.
    pub(crate) fn set_sampled(
        &self,
        mod_id: &str,
        key: &str,
        value: SettingValue,
        caps: Option<Arc<host_sys::settings_link::LsCapabilities>>,
    ) {
        self.shared.edits.lock().unwrap_or_else(std::sync::PoisonError::into_inner).push((
            mod_id.to_owned(),
            key.to_owned(),
            value,
            caps,
        ));
    }
}

/// Where a setting's value is kept.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Kept {
    /// The mod's settings store.
    Mod,
    /// The options file.
    Options,
    /// Memory, for the run.
    Run,
}

impl Kept {
    fn of(store: Store) -> Self {
        match store {
            Store::Options => Kept::Options,
            Store::Run => Kept::Run,
            Store::Global | Store::Profile | Store::Save => Kept::Mod,
        }
    }
}

/// A mod's declared settings, as the menu's rows and the menu's edits reach them.
struct Native {
    decls: Vec<SettingDecl>,
    specs: Vec<SettingSpec>,
    ver: Version,
    /// A script mod's (declared at its start, gone at its stop; told by `settings.changed`), else a native mod's.
    script: bool,
}

/// A mod's setting set for this run (a mod test's, `LONGSHOT_SET`'s): (mod, setting) to its
/// value, `None` when no switch sets it.
pub type SettingSwitch = Box<dyn Fn(&str, &str) -> Option<String> + Send>;

/// A keybind setting's key and pad button (`None`: none set).
pub type Keybind = (Option<String>, Option<String>);

/// A setting asked for as a keybind whose type is another.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct NotKeybind;

/// The settings service.
pub struct Settings {
    options: Arc<dyn OptionsFile>,
    /// A mod's setting set for this run (a mod test's, `LONGSHOT_SET`'s): (mod, setting) to its value.
    setting_switch: SettingSwitch,
    native: BTreeMap<String, Native>,
    changes: Vec<(String, String, Source)>,
    dropped: usize,
    native_changes: BTreeMap<String, Vec<String>>,
    save_seen: u32,
    published: BTreeMap<(String, String), Vec<Publisher>>,
    menu: MenuHandle,
    menu_dirty: bool,
    /// The values of the settings kept for the run alone ([`Store::Run`]), by mod and key.
    run: BTreeMap<(String, String), J>,
    /// A choice row's hints as its mod set them now, in place of its declaration's, by mod and key.
    hints_now: BTreeMap<(String, String), Cow<'static, [&'static str]>>,
    /// A row its mod locked now, by mod and key: why, as the player reads it.
    locked_now: BTreeMap<(String, String), String>,
    /// The native mods switched off: their settings stay declared (their values kept, other mods' `shownIf` read
    /// them) but are no rows of the menu.
    hidden: BTreeSet<String>,
}

fn row_spec(m: &ModManifest, key: &str) -> Option<SettingSpec> {
    match key {
        SOUND_VOLUME if m.asks(Permission::Audio) => Some(sound_volume()),
        DEBUG_KEY if m.asks(Permission::UiSettings) => Some(debug_key()),
        _ => m.setting(key).map(|(_, s)| s.clone()),
    }
}

impl Settings {
    /// Hidden native settings may be facts for visible rows, although they have no menu row themselves.
    pub(crate) fn hidden_facts(&self, storage: &Storage) -> Vec<(String, SettingValue)> {
        self.native
            .iter()
            .filter(|(id, _)| !self.hidden.contains(*id))
            .flat_map(|(id, n)| {
                n.decls
                    .iter()
                    .filter(|d| d.native.hidden)
                    .filter_map(move |d| self.native_get_any(storage, id, &d.key).ok().map(|v| (d.key.to_string(), v)))
            })
            .collect()
    }

    /// A service over the options file. `setting_switch`: the build's table's switches of system mods' settings.
    #[must_use]
    pub fn new(options: Arc<dyn OptionsFile>, setting_switch: SettingSwitch) -> Self {
        *OPTIONS_NOW.write().unwrap_or_else(std::sync::PoisonError::into_inner) = Some(Arc::clone(&options));
        Settings {
            options,
            setting_switch,
            native: BTreeMap::new(),
            changes: Vec::new(),
            dropped: 0,
            native_changes: BTreeMap::new(),
            save_seen: 0,
            published: BTreeMap::new(),
            menu: MenuHandle::default(),
            menu_dirty: true,
            run: BTreeMap::new(),
            hints_now: BTreeMap::new(),
            locked_now: BTreeMap::new(),
            hidden: BTreeSet::new(),
        }
    }

    /// The menu's handle (its thread's).
    #[must_use]
    pub fn menu(&self) -> MenuHandle {
        self.menu.clone()
    }

    /// A native mod's settings declared (at its registration): their rows join the menu's.
    pub fn declare_native(&mut self, id: &str, ver: Version, decls: &[SettingDecl]) {
        let specs = decls.iter().map(spec_of).collect();
        self.native.insert(id.to_owned(), Native { decls: decls.to_vec(), specs, ver, script: false });
        self.menu_dirty = true;
        // (a setting the run sets over the file: shown locked, the player's value kept for the next start)
        for d in decls {
            let line = d.native.codec.binding_line(&d.key).unwrap_or_else(|| d.key.to_string());
            if d.store == Store::Options && self.options.set_by_run(&line) {
                let _ = self.set_locked(id, &d.key, Some(super::options::SET_BY_RUN));
            }
        }
    }

    /// The themes changed ([`crate::themes`]): the menu's rows published again, the Menu theme's value by its line.
    pub fn themes_changed(&mut self) {
        self.menu_dirty = true;
    }

    /// A native mod's rows shown in the menu (`shown`, while it is on) or left out (switched off). Its settings stay
    /// declared either way.
    pub fn set_shown(&mut self, id: &str, shown: bool) {
        let changed = if shown { self.hidden.remove(id) } else { self.hidden.insert(id.to_owned()) };
        self.menu_dirty |= changed;
        // (and its "abi" settings at their defaults in the game's snapshot while it is off)
        super::set_native_off(id, !shown);
    }

    /// Why a mod may not start with its settings, `None` when it may: a key of the options file (`"store":
    /// "options"`) that another mod's setting holds, or, for a mod not Longshot's own (`system`), one of the
    /// renderer's own rows' keys.
    #[must_use]
    pub fn refused(&self, id: &str, m: &ModManifest, system: bool) -> Option<String> {
        let lines: Vec<&str> = m.settings.iter().filter(|s| s.store == Store::Options).map(|s| s.id.as_str()).collect();
        if lines.is_empty() {
            return None;
        }
        for (other, n) in self.native.iter().filter(|(o, _)| o.as_str() != id) {
            if let Some(d) = n.decls.iter().find(|d| d.store == Store::Options && lines.contains(&d.key.as_ref())) {
                return Some(format!(
                    "its setting {} is kept in the options file under a key {other}'s setting holds",
                    d.key
                ));
            }
        }
        if !system {
            // (the options file's lines no setting declares: Longshot's own bookkeeping)
            if let Some(key) = lines.iter().find(|k| OWN_LINES.contains(k)) {
                return Some(format!("its setting {key} is kept in the options file under a key of Longshot's own"));
            }
        }
        None
    }

    fn queue(&mut self, id: &str, key: &str, by: Source) {
        if let Some(c) = self.changes.iter_mut().find(|c| c.0 == id && c.1 == key) {
            c.2 = by; // (once a frame: the last who changed it)
        } else if self.changes.len() < CHANGES {
            self.changes.push((id.to_owned(), key.to_owned(), by));
        } else {
            self.dropped += 1;
        }
    }

    /// A setting's value now as JSON, and whether something valid is stored: what is kept when it is still one of its
    /// values, else its default.
    fn value_of(&self, storage: &Storage, id: &str, ver: Version, s: &SettingSpec, kept: Kept) -> (J, bool) {
        let stored = match kept {
            Kept::Options => options_value(&*self.options, s),
            Kept::Run => self.run.get(&(id.to_owned(), s.id.clone())).cloned(),
            Kept::Mod => match storage.setting_get(id, ver, s.scope, &s.id) {
                Ok(Some(text)) => serde_json::from_str::<J>(&text).ok().filter(|v| setting::value_ok(s, v).is_ok()),
                _ => None,
            },
        };
        match stored {
            Some(v) => (v, true),
            None => (s.default.clone(), false),
        }
    }

    /// The value this run: a system mod's setting switch when it is set to one of its values, else [`Self::value_of`].
    fn run_value(&self, storage: &Storage, id: &str, ver: Version, s: &SettingSpec, kept: Kept) -> J {
        if let Some(sw) = (self.setting_switch)(id, &s.id) {
            if let Some(v) = line_value(s, &sw).or_else(|| between_steps(s, &sw)) {
                return v;
            }
            host_sys::log::warn(&format!(
                "mods: {id}: the switch for its setting {} is not one of its values: the setting's own",
                s.id
            ));
        }
        self.value_of(storage, id, ver, s, kept).0
    }

    /// A new value (`None` or `null`: the default again), checked and kept: whether it changed.
    #[allow(
        clippy::too_many_arguments,
        reason = "the setting's place as value_of takes it (storage, mod, version, spec, kept), then the value and when"
    )]
    fn put(
        &mut self,
        storage: &mut Storage,
        id: &str,
        ver: Version,
        s: &SettingSpec,
        kept: Kept,
        json: Option<&J>,
        now: bool,
    ) -> ApiResult<bool> {
        self.put_sampled(storage, id, ver, s, kept, json, now, None)
    }

    #[allow(clippy::too_many_arguments)]
    fn put_sampled(
        &mut self,
        storage: &mut Storage,
        id: &str,
        ver: Version,
        s: &SettingSpec,
        kept: Kept,
        json: Option<&J>,
        now: bool,
        sampled: Option<&host_sys::settings_link::LsCapabilities>,
    ) -> ApiResult<bool> {
        let before = setting::json_of(s, &self.value_of(storage, id, ver, s, kept).0);
        let v = match json.filter(|v| !v.is_null()) {
            None => None,
            Some(v) => {
                setting::value_ok(s, v)
                    .map_err(|why| ApiError::argument(format!("setting \"{}\" (a {}): {why}", s.id, s.kind.name())))?;
                Some(v.clone())
            }
        };
        if kept == Kept::Options {
            let v = v.unwrap_or_else(|| s.default.clone());
            let lines = options_lines(s, &v, sampled)
                .map_err(|why| ApiError::argument(format!("setting \"{}\" (a {}): {why}", s.id, s.kind.name())))?;
            // A live index can still be the same after a device list changes while its saved id is different.
            let changed = if sampled.is_some() {
                lines
                    .iter()
                    .any(|(key, text)| self.options.line(key).as_deref().map(str::trim_end) != Some(text.as_str()))
            } else {
                setting::json_of(s, &v) != before
            };
            for (key, text) in lines {
                self.options.owned_by(&key, id);
                self.options.set_line(&key, &text);
            }
            return Ok(changed);
        }
        if kept == Kept::Run {
            let v = v.unwrap_or_else(|| s.default.clone());
            let changed = setting::json_of(s, &v) != before;
            self.run.insert((id.to_owned(), s.id.clone()), v);
            return Ok(changed);
        }
        let text = v.as_ref().map(|v| setting::json_of(s, v));
        match storage.setting_put(id, ver, s.scope, &s.id, text.as_deref(), now) {
            Err(Refused) => Err(ApiError::new(
                ErrorClass::NewerData,
                format!(
                    "setting \"{}\" (a {}): the {} settings of this mod were written by a newer version (of the mod or of Longshot): they are kept as they are and not changed",
                    s.id,
                    s.kind.name(),
                    s.scope.name()
                ),
            )
            .with_field(0, s.scope.name())
            .with_field(1, "unknown")),
            Ok(false) => Err(ApiError::new(
                ErrorClass::Quota,
                format!("setting \"{}\" (a {}): it could not be kept (the scope holds too many keys)", s.id, s.kind.name()),
            )
            .with_field(0, s.scope.name())),
            Ok(true) => Ok(text.unwrap_or_else(|| s.default_json()) != before),
        }
    }

    // ---- script mods ----

    /// A mod that starts with declared settings (or the host's rows): their store opened, and a script mod's settings
    /// declared, for the menu's rows (those with a `"place"`), its edits and the other mods' `shownIf`. A native mod's
    /// were declared at its registration.
    pub fn attach(&mut self, main: &MainThread, storage: &mut Storage, id: &str, m: &ModManifest) {
        if !m.settings.is_empty() || m.asks(Permission::Audio) || m.asks(Permission::UiSettings) {
            storage.settings_attach(main, id, m.version);
        }
        if !m.settings.is_empty() && self.native.get(id).is_none_or(|n| n.script) {
            let decls = m.settings.iter().map(decl::decl_of).collect();
            let n = Native { decls, specs: m.settings.clone(), ver: m.version, script: true };
            self.native.insert(id.to_owned(), n);
            self.menu_dirty = true;
        }
    }

    /// A script mod that stopped: its settings are no rows of the menu any more (their values stay where they are kept).
    pub fn detach(&mut self, id: &str) {
        if self.native.get(id).is_some_and(|n| n.script) {
            self.native.remove(id);
            self.hints_now.retain(|(m, _), _| m != id);
            self.locked_now.retain(|(m, _), _| m != id);
            self.menu_dirty = true;
        }
    }

    /// `settings.get`: a declared setting's value now, as JSON text.
    pub fn get(
        &self,
        _main: &MainThread,
        storage: &Storage,
        id: &str,
        m: &ModManifest,
        key: &str,
    ) -> ApiResult<String> {
        self.value(storage, id, m, key)
    }

    /// A declared setting's value as JSON text, read off the main thread: the content stage's `settings.get` (its
    /// module runs before the game; a setting of scope `save` reads its default there, no save being loaded).
    pub fn value(&self, storage: &Storage, id: &str, m: &ModManifest, key: &str) -> ApiResult<String> {
        let (_, s) = m.setting(key).ok_or_else(|| unknown(key))?;
        Ok(setting::json_of(s, &self.run_value(storage, id, m.version, s, Kept::of(s.store))))
    }

    /// Another mod's setting as JSON text, for a mod whose `reads` lists it (`settings.get("<mod>:<id>")`): `m` that
    /// mod's manifest while it runs. `None` while it does not run, or declares no such setting: a native mod's from
    /// its registration, a script mod's from its manifest.
    #[must_use]
    pub fn other_value(&self, storage: &Storage, id: &str, m: Option<&ModManifest>, key: &str) -> Option<String> {
        let m = m?;
        if let Some((i, n)) = self.native_spec(id, key).filter(|(_, n)| !n.script) {
            let s = &n.specs[i];
            return Some(setting::json_of(s, &self.run_value(storage, id, n.ver, s, Kept::of(n.decls[i].store))));
        }
        self.value(storage, id, m, key).ok()
    }

    /// `settings.set`: a declared setting changed by the mod (`null`: its default); `settings.changed` at the next
    /// settings point.
    pub fn set(
        &mut self,
        _main: &MainThread,
        storage: &mut Storage,
        id: &str,
        m: &ModManifest,
        key: &str,
        value: &J,
    ) -> ApiResult<()> {
        let (_, s) = m.setting(key).ok_or_else(|| unknown(key))?;
        let s = s.clone();
        let kept = Kept::of(s.store);
        if self.put(storage, id, m.version, &s, kept, Some(value), false)? {
            self.queue(id, key, Source::Mod);
            self.menu_dirty |= s.place.is_some();
        }
        Ok(())
    }

    /// The player's value for a row of a mod's page (the Mods tab's edit, made on the main thread): `false` when it
    /// is not one of its values, or not editable now.
    pub fn player_set(
        &mut self,
        storage: &mut Storage,
        id: &str,
        m: &ModManifest,
        key: &str,
        json: Option<&str>,
        editable: bool,
    ) -> bool {
        let Some(s) = row_spec(m, key) else { return false };
        if !editable {
            return false;
        }
        let v = match json.map(serde_json::from_str::<J>) {
            None => None,
            Some(Ok(v)) => Some(v),
            Some(Err(_)) => return false,
        };
        match self.put(storage, id, m.version, &s, Kept::of(s.store), v.as_ref(), true) {
            Err(e) => {
                host_sys::log::warn(&format!("mods: {id}: the setting {key} was not changed: {}", e.message));
                false
            }
            Ok(was_new) => {
                if key == SOUND_VOLUME || key == DEBUG_KEY {
                    // (the host's rows: no settings.changed)
                    if was_new {
                        host_sys::log::info(&format!(
                            "mods: {id}: the player set its {} to {}",
                            s.label,
                            json.unwrap_or("its default")
                        ));
                    }
                } else if was_new {
                    // (a secret's value never reaches the log)
                    if s.secret() {
                        host_sys::log::info(&format!("mods: {id}: the player set {key}"));
                    } else {
                        host_sys::log::info(&format!(
                            "mods: {id}: the player set {key} to {}",
                            json.unwrap_or("its default")
                        ));
                    }
                    self.queue(id, key, Source::Player);
                    self.menu_dirty |= s.place.is_some();
                }
                true
            }
        }
    }

    /// A mod's page's rows: its declared settings, then the host's Sound volume (a mod that asks for `audio`).
    #[must_use]
    pub fn rows(
        &self,
        id: &str,
        m: &ModManifest,
        running: bool,
        save_open: bool,
        storage: &Storage,
    ) -> Vec<SettingRow> {
        let mut specs: Vec<SettingSpec> = m.settings.iter().filter(|s| !s.native.hidden).cloned().collect();
        if m.asks(Permission::Audio) {
            specs.push(sound_volume());
        }
        specs.into_iter().map(|s| self.row(storage, id, m.version, s, running, save_open)).collect()
    }

    /// A mod's "Open debug page" row (a mod that asks for `ui.settings`).
    #[must_use]
    pub fn debug_key_row(&self, id: &str, m: &ModManifest, storage: &Storage) -> Option<SettingRow> {
        m.asks(Permission::UiSettings).then(|| self.row(storage, id, m.version, debug_key(), true, true))
    }

    fn row(
        &self,
        storage: &Storage,
        id: &str,
        ver: Version,
        s: SettingSpec,
        running: bool,
        save_open: bool,
    ) -> SettingRow {
        let (v, stored) = self.value_of(storage, id, ver, &s, Kept::of(s.store));
        SettingRow {
            value: setting::json_of(&s, &v),
            is_default: !stored,
            editable: s.scope != SettingScope::Save || (running && save_open),
            spec: s,
        }
    }

    /// A mod's HUD layout as its store keeps it (JSON text: `services::shared::hud_layout_of` reads it).
    #[must_use]
    pub fn hud_layout(&self, storage: &Storage, id: &str, ver: Version) -> String {
        self.value_of(storage, id, ver, &hud_layout(), Kept::Mod).0.as_str().unwrap_or("{}").to_owned()
    }

    /// A mod's HUD layout kept (the player's, from the Mods tab): `false` when its store refused it.
    pub fn hud_layout_set(&mut self, storage: &mut Storage, id: &str, ver: Version, text: &str) -> bool {
        let v = J::String(text.to_owned());
        match self.put(storage, id, ver, &hud_layout(), Kept::Mod, Some(&v), true) {
            Ok(_) => true,
            Err(e) => {
                host_sys::log::warn(&format!("mods: {id}: its HUD layout was not kept: {}", e.message));
                false
            }
        }
    }

    /// The host's Sound volume of a mod's sounds, as a gain (the Audio tab's curve: 50% is a quarter).
    #[must_use]
    pub fn sound_volume(&self, storage: &Storage, id: &str, ver: Version) -> f64 {
        let percent =
            self.value_of(storage, id, ver, &sound_volume(), Kept::Mod).0.as_f64().unwrap_or(100.0).clamp(0.0, 100.0);
        (percent / 100.0) * (percent / 100.0)
    }

    /// A keybind setting's key and button now: `None` when the mod declares no such setting; `Err(NotKeybind)` when it
    /// is not a keybind.
    pub fn keybind(
        &self,
        storage: &Storage,
        id: &str,
        m: &ModManifest,
        key: &str,
    ) -> Result<Option<Keybind>, NotKeybind> {
        let Some(s) = row_spec(m, key) else { return Ok(None) };
        if s.kind != SettingType::Keybind {
            return Err(NotKeybind);
        }
        let v = self.value_of(storage, id, m.version, &s, Kept::of(s.store)).0;
        let part = |k: &str| v.get(k).and_then(J::as_str).map(str::to_owned);
        Ok(Some((part("key"), part("pad"))))
    }

    // ---- native mods ----

    /// A native mod's keybind settings, in its declaration's order: each one's key, its label and its value now (the
    /// Keybinds page's; none for a mod that is not native or has none).
    #[must_use]
    pub fn native_keybinds(&self, storage: &Storage, id: &str) -> Vec<(String, String, Keybind)> {
        let Some(n) = self.native.get(id).filter(|n| !n.script) else { return Vec::new() };
        n.decls
            .iter()
            .zip(&n.specs)
            .filter(|(_, s)| s.kind == SettingType::Keybind)
            .map(|(d, s)| {
                let v = self.run_value(storage, id, n.ver, s, Kept::of(d.store));
                let part = |k: &str| v.get(k).and_then(J::as_str).map(str::to_owned);
                (s.id.clone(), s.label.clone(), (part("key"), part("pad")))
            })
            .collect()
    }

    fn native_spec(&self, id: &str, key: &str) -> Option<(usize, &Native)> {
        let n = self.native.get(id)?;
        n.decls.iter().position(|d| d.key == key).map(|i| (i, n))
    }

    /// A native mod's setting's value now.
    pub fn native_get(&self, _main: &MainThread, storage: &Storage, id: &str, key: &str) -> ApiResult<SettingValue> {
        let (i, n) = self.native_spec(id, key).ok_or_else(|| unknown(key))?;
        let s = &n.specs[i];
        Ok(from_json(s, &self.run_value(storage, id, n.ver, s, Kept::of(n.decls[i].store))))
    }

    /// A native mod's setting set by the mod itself.
    pub fn native_set(
        &mut self,
        _main: &MainThread,
        storage: &mut Storage,
        id: &str,
        key: &str,
        value: &SettingValue,
    ) -> ApiResult<()> {
        let (i, n) = self.native_spec(id, key).ok_or_else(|| unknown(key))?;
        let (s, ver, kept) = (n.specs[i].clone(), n.ver, Kept::of(n.decls[i].store));
        if self.put(storage, id, ver, &s, kept, Some(&to_json(value)), false)? {
            self.queue(id, key, Source::Mod);
            self.menu_dirty = true;
        }
        Ok(())
    }

    /// A native mod's choice row's hints (a line a choice, as its declaration's `hints`) set in place of its
    /// declaration's until set again; `None` puts the declaration's back. A row that is not a choice, or a list not
    /// one a choice, is an ArgumentError.
    pub fn native_set_hints(&mut self, id: &str, key: &str, hints: Option<&'static [&'static str]>) -> ApiResult<()> {
        self.set_hints(id, key, hints.map(Cow::Borrowed))
    }

    /// `settings.setHints`: a choice's hints (a line an option, shown under its row in the menu) in place of its
    /// declaration's until set again; `None` puts the declaration's back. As [`Self::native_set_hints`].
    pub fn script_set_hints(
        &mut self,
        id: &str,
        m: &ModManifest,
        key: &str,
        hints: Option<&[String]>,
    ) -> ApiResult<()> {
        if m.setting(key).is_none() {
            return Err(unknown(key));
        }
        self.set_hints(id, key, hints.map(|h| Cow::Owned(h.iter().map(|t| decl::interned(t)).collect())))
    }

    fn set_hints(&mut self, id: &str, key: &str, hints: Option<Cow<'static, [&'static str]>>) -> ApiResult<()> {
        let (i, n) = self.native_spec(id, key).ok_or_else(|| unknown(key))?;
        let SettingKind::Choice { choices, .. } = &n.decls[i].kind else {
            return Err(ApiError::argument(format!("{key}: not a choice, which alone has a hint a choice")));
        };
        let k = (id.to_owned(), key.to_owned());
        match hints {
            Some(h) if h.len() != choices.len() => {
                return Err(ApiError::argument(format!("{key}: {} hints for {} choices", h.len(), choices.len())));
            }
            Some(h) => {
                if self.hints_now.get(&k) != Some(&h) {
                    self.hints_now.insert(k, h);
                    self.menu_dirty = true;
                }
            }
            None => {
                if self.hints_now.remove(&k).is_some() {
                    self.menu_dirty = true;
                }
            }
        }
        Ok(())
    }

    /// A native mod's row locked: shown, but the player cannot change it, `why` saying so under its help (`"Visit an
    /// area to tune its simulated turf."`); `None` unlocks it. The mod itself still sets it. Not kept: a start shows
    /// it unlocked. An unknown key, or a reason that is empty, too long or holds a control character, is an
    /// ArgumentError.
    pub fn native_set_locked(&mut self, id: &str, key: &str, why: Option<&str>) -> ApiResult<()> {
        self.set_locked(id, key, why)
    }

    /// `settings.setLocked`: as [`Self::native_set_locked`], for a script mod's setting with a place.
    pub fn script_set_locked(&mut self, id: &str, m: &ModManifest, key: &str, why: Option<&str>) -> ApiResult<()> {
        if m.setting(key).is_none() {
            return Err(unknown(key));
        }
        self.set_locked(id, key, why)
    }

    fn set_locked(&mut self, id: &str, key: &str, why: Option<&str>) -> ApiResult<()> {
        self.native_spec(id, key).ok_or_else(|| unknown(key))?;
        let k = (id.to_owned(), key.to_owned());
        match why {
            Some(w)
                if !crate::manifest::setting::setting_text_ok(w, crate::manifest::setting::HELP_MAX)
                    || w.is_empty() =>
            {
                return Err(ApiError::argument(format!(
                    "{key}: a lock's reason is text of 1 to {} bytes, with no control character",
                    crate::manifest::setting::HELP_MAX
                )));
            }
            Some(w) => {
                if self.locked_now.get(&k).map(String::as_str) != Some(w) {
                    self.locked_now.insert(k, w.to_owned());
                    self.menu_dirty = true;
                }
            }
            None => {
                if self.locked_now.remove(&k).is_some() {
                    self.menu_dirty = true;
                }
            }
        }
        Ok(())
    }

    /// Why a row is locked now (`None`: it is not).
    #[must_use]
    pub fn locked(&self, id: &str, key: &str) -> Option<&str> {
        self.locked_now.get(&(id.to_owned(), key.to_owned())).map(String::as_str)
    }

    /// A setting published: an atomic copy kept current from now on (`T` of its value).
    pub fn published<T: Publish + Send + Sync + 'static>(
        &mut self,
        storage: &Storage,
        id: &str,
        key: &str,
    ) -> ApiResult<Arc<Published<T>>> {
        let now = self.native_get_any(storage, id, key)?;
        let p = Arc::new(Published::<T>::default());
        p.store(T::of_value(&now));
        let q = Arc::clone(&p);
        self.published
            .entry((id.to_owned(), key.to_owned()))
            .or_default()
            .push(Box::new(move |v| q.store(T::of_value(v))));
        Ok(p)
    }

    /// The `"lockedBy"` of mod `id`'s setting `d` when it locks the row now: its other setting is on (a setting not
    /// known locks nothing).
    fn declared_lock<'d>(&self, storage: &Storage, id: &str, d: &'d SettingDecl) -> Option<&'d LockedBy> {
        let l = d.locked_by.as_ref()?;
        let (owner, key) = l.setting.split_once(':').unwrap_or((id, l.setting.as_str()));
        self.native_get_any(storage, owner, key).is_ok_and(|v| bool::of_value(&v)).then_some(l)
    }

    fn native_get_any(&self, storage: &Storage, id: &str, key: &str) -> ApiResult<SettingValue> {
        let (i, n) = self.native_spec(id, key).ok_or_else(|| unknown(key))?;
        let s = &n.specs[i];
        Ok(from_json(s, &self.run_value(storage, id, n.ver, s, Kept::of(n.decls[i].store))))
    }

    /// The native mod's settings that changed since its last frame (its `setting_changed` calls).
    pub fn take_native_changes(&mut self, id: &crate::call::ModId) -> Vec<String> {
        if self.native_changes.is_empty() {
            return Vec::new(); // (the frame's usual case: no lookup)
        }
        self.native_changes.remove(id.as_str()).unwrap_or_default()
    }

    /// The setting an old input movie names by its `HOS_OPT_*` number.
    #[must_use]
    pub fn by_legacy_id(&self, n: u16) -> Option<(&str, &str)> {
        self.native.iter().find_map(|(id, nat)| {
            nat.decls.iter().find(|d| d.legacy_id == Some(n)).map(|d| (id.as_str(), d.key.as_ref()))
        })
    }

    // ---- the phase ----

    /// At the settings point (after `update`, order 12): the menu's sets made, a save's values (each setting of scope
    /// `save` of a mod that runs took the slot's), the published values stored, and the events' payloads, each
    /// `(mod, event, payload)`: `settings.changed` of a mod's own setting, to it (natives' kept for their next frame),
    /// and `settings.readChanged` to each other mod whose `reads` lists it. `running`: the mods that run, with their
    /// manifests.
    pub fn fire(
        &mut self,
        main: &MainThread,
        storage: &mut Storage,
        running: &[(String, Arc<ModManifest>)],
    ) -> Vec<(String, &'static str, Value)> {
        self.fire_with(main, storage, || running.to_vec())
    }

    /// [`Settings::fire`], `running` asked for only when there is something to tell (a save's change, a change
    /// queued): a frame with nothing to tell makes no list.
    pub fn fire_with(
        &mut self,
        _main: &MainThread,
        storage: &mut Storage,
        running: impl FnOnce() -> Vec<(String, Arc<ModManifest>)>,
    ) -> Vec<(String, &'static str, Value)> {
        let edits =
            std::mem::take(&mut *self.menu.shared.edits.lock().unwrap_or_else(std::sync::PoisonError::into_inner));
        for (id, key, v, sampled) in edits {
            let Some((i, n)) = self.native_spec(&id, &key) else { continue };
            // (a locked row shows but takes no change: an edit made before it locked comes to nothing; its mod's lock
            // or its "lockedBy")
            if self.locked_now.contains_key(&(id.clone(), key.clone()))
                || self.declared_lock(storage, &id, &n.decls[i]).is_some()
            {
                continue;
            }
            let (s, ver, kept) = (n.specs[i].clone(), n.ver, Kept::of(n.decls[i].store));
            match self.put_sampled(storage, &id, ver, &s, kept, Some(&to_json(&v)), true, sampled.as_deref()) {
                // (a button has no value to change: each press is told to its mod)
                Ok(changed) if changed || matches!(s.kind, SettingType::Button) => {
                    self.queue(&id, &key, Source::Player);
                    self.menu_dirty = true;
                }
                Ok(_) => {}
                Err(e) => {
                    host_sys::log::warn(&format!("mods: {id}: the menu's value of {key} was not kept: {}", e.message))
                }
            }
        }
        let serial = storage.save_serial();
        // (the running mods' list made only when there is something to tell: a frame with no change makes nothing)
        let running = if serial != self.save_seen || !self.changes.is_empty() { running() } else { Vec::new() };
        let running = running.as_slice();
        if serial != self.save_seen {
            self.save_seen = serial;
            for (id, m) in running {
                for s in m.settings.iter().filter(|s| s.scope == SettingScope::Save) {
                    self.queue(id, &s.id, Source::Save);
                }
            }
            let natives: Vec<(String, String)> = self
                .native
                .iter()
                .filter(|(_, n)| !n.script)
                .flat_map(|(id, n)| {
                    n.decls.iter().filter(|d| d.store == Store::Save).map(move |d| (id.clone(), d.key.to_string()))
                })
                .collect();
            for (id, key) in natives {
                self.queue(&id, &key, Source::Save);
            }
        }
        if self.dropped > 0 {
            host_sys::log::warn(&format!(
                "script runtime: {} settings changes were not told (more than {CHANGES} in a frame)",
                self.dropped
            ));
            self.dropped = 0;
        }
        let mut out = Vec::new();
        for (id, key, by) in std::mem::take(&mut self.changes) {
            // (the mods whose "reads" list it are told by settings.readChanged, with its value now: null while its mod
            // does not run, as settings.get("<mod>:<id>") reads it)
            let read = format!("{id}:{key}");
            let mut readers = running.iter().filter(|(r, m)| *r != id && m.reads.contains(&read)).peekable();
            if readers.peek().is_some() {
                let owner = running.iter().find(|(r, _)| *r == id).map(|(_, m)| m.as_ref());
                // (a native mod's, from its registration, running or not listed)
                let native = || {
                    self.native.get(&id).filter(|n| !n.script)?;
                    self.native_get_any(storage, &id, &key).ok().map(|v| to_json(&v).to_string())
                };
                let value = self
                    .other_value(storage, &id, owner, &key)
                    .or_else(native)
                    .and_then(|text| Json::parse(&text).ok())
                    .map_or(Value::Null, Value::Json);
                for (r, _) in readers {
                    out.push((
                        r.clone(),
                        "settings.readChanged",
                        Value::Record(vec![
                            ("mod".into(), Value::String(id.clone())),
                            ("id".into(), Value::String(key.clone())),
                            ("value".into(), value.clone()),
                        ]),
                    ));
                }
            }
            if self.native.get(&id).is_some_and(|n| n.script) {
                // (a script mod's row: the menu shows its new value; the mod hears it by settings.changed, below)
                self.menu_dirty = true;
            } else if let Ok(v) = self.native_get_any(storage, &id, &key) {
                if let Some(ps) = self.published.get(&(id.clone(), key.clone())) {
                    for p in ps {
                        p(&v);
                    }
                }
                self.native_changes.entry(id).or_default().push(key);
                self.menu_dirty = true;
                continue;
            }
            if running.iter().any(|(r, m)| *r == id && m.setting(&key).is_some()) {
                out.push((
                    id,
                    "settings.changed",
                    Value::Record(vec![
                        ("id".into(), Value::String(key)),
                        ("by".into(), Value::String(by.name().into())),
                    ]),
                ));
            }
        }
        if std::mem::take(&mut self.menu_dirty) {
            self.publish_menu(storage);
        }
        out
    }

    /// The game's settings' rows published for the menu.
    pub fn publish_menu(&self, storage: &Storage) {
        let mut rows = Vec::new();
        for (id, n) in self.native.iter().filter(|(id, _)| !self.hidden.contains(*id)) {
            // (a script mod's settings with a place: a native mod's every one)
            // (a hidden setting has no row: kept and set for a run alone)
            for (d, s) in
                n.decls.iter().zip(&n.specs).filter(|(d, s)| !d.native.hidden && (!n.script || s.place.is_some()))
            {
                let mut v = self.run_value(storage, id, n.ver, s, Kept::of(d.store));
                // (locked by another setting: the reason, and the value it shows meanwhile; its own is kept)
                let declared = self.declared_lock(storage, id, d);
                if let Some(shown) = declared.and_then(|l| l.value.clone()) {
                    v = shown;
                }
                // (`key`: the mod's own setting; `system/<mod>:key`: another system mod's; shown while it is on, or
                // while its value is one of `shownIn`'s)
                let shown = d.shown_if.as_deref().is_none_or(|other| {
                    let (owner, key) = other.split_once(':').unwrap_or((id.as_str(), other));
                    self.native_get_any(storage, owner, key)
                        .map(|v| match d.native.shown_in.as_slice() {
                            [] => bool::of_value(&v),
                            values => values.contains(&i64::of_value(&v)),
                        })
                        .unwrap_or(true)
                });
                // (hints its mod set now, in place of the declaration's)
                let kind = match (&d.kind, self.hints_now.get(&(id.clone(), d.key.to_string()))) {
                    (SettingKind::Choice { choices, .. }, Some(h)) => {
                        SettingKind::Choice { choices: choices.clone(), hints: h.clone() }
                    }
                    (k, _) => k.clone(),
                };
                rows.push(MenuRow {
                    mod_id: id.clone(),
                    key: d.key.to_string(),
                    label: d.label.to_string(),
                    help: d.help.to_string(),
                    kind,
                    section: d.section.clone(),
                    restart: d.restart,
                    preset_exempt: d.preset_exempt,
                    value: from_json(s, &v),
                    text: row_text(d, s, &v),
                    format: d.format.clone(),
                    default: d.default.clone(),
                    shown,
                    locked: self
                        .locked_now
                        .get(&(id.clone(), d.key.to_string()))
                        .cloned()
                        .or_else(|| declared.map(|l| l.why.clone()))
                        .unwrap_or_default(),
                    native: d.native.clone(),
                });
            }
        }
        *self.menu.shared.rows.lock().unwrap_or_else(std::sync::PoisonError::into_inner) = Arc::new(rows);
    }
}

/// A value as a row shows it: a toggle On or Off, a choice its label, a number with its unit.
#[must_use]
pub fn value_text(s: &SettingSpec, v: &J) -> String {
    match &s.kind {
        SettingType::Toggle | SettingType::Binding { .. } => {
            if v.as_bool() == Some(true) { "On" } else { "Off" }.into()
        }
        SettingType::Choice { options } => options.get(v.as_f64().unwrap_or(0.0) as usize).cloned().unwrap_or_default(),
        SettingType::Slider { unit, .. } | SettingType::Number { unit, .. } => {
            let n = v.as_f64().unwrap_or(0.0);
            let number =
                s.display_scale.and_then(|k| setting::scaled_text(n, k)).unwrap_or_else(|| json::printf_g(n, 6));
            format!("{number}{}", unit.as_deref().unwrap_or(""))
        }
        SettingType::Text { secret: true, .. } => "•".repeat(v.as_str().map_or(0, |t| t.chars().count())),
        SettingType::Text { .. } | SettingType::Color => v.as_str().unwrap_or("").to_owned(),
        SettingType::Keybind => {
            let k = v.get("key").and_then(J::as_str);
            let p = v.get("pad").and_then(J::as_str);
            match (k, p) {
                (None, None) => "None".into(),
                (Some(k), None) => k.into(),
                (None, Some(p)) => p.into(),
                (Some(k), Some(p)) => format!("{k} / {p}"),
            }
        }
        SettingType::Button => String::new(),
    }
}

fn unknown(key: &str) -> ApiError {
    let k: String = key.chars().take(64).collect();
    ApiError::new(ErrorClass::UnknownName, format!("its manifest (mod.toml) declares no setting \"{k}\""))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::disk::{Disk, MemDisk};
    use crate::manifest::{Reader, parse};
    use crate::settings::options::MemOptions;
    use crate::storage::StorageConfig;

    fn storage() -> Storage {
        Storage::new(StorageConfig {
            disk: Arc::new(MemDisk::new()) as Arc<dyn Disk>,
            root: "/u/modstore".into(),
            save_root: None,
            save_profile: None,
            mods_list: None,
            save_user: Box::new(|| None),
        })
    }

    fn man() -> Arc<ModManifest> {
        Arc::new(
            parse(
                b"{\"id\":\"system/x\",\"name\":\"X\",\"version\":\"1.0.0\",\"permissions\":[\"audio\"],\"settings\":[\
                  {\"id\":\"speed\",\"type\":\"slider\",\"label\":\"Speed\",\"min\":0,\"max\":10,\"default\":5},\
                  {\"id\":\"on\",\"type\":\"toggle\",\"label\":\"On\"}]}",
                Reader::System,
            )
            .unwrap(),
        )
    }

    #[test]
    fn a_switch_between_a_sliders_steps_is_its_value() {
        host_sys::fake::reset();
        let main = MainThread::for_tests();
        let mut st = storage();
        let m = Arc::new(
            parse(
                br#"{"id":"system/x","name":"X","version":"1.0.0","settings":[
                  {"id":"budget","type":"slider","label":"Budget","min":0,"max":1050,"step":105,"default":0}]}"#,
                Reader::System,
            )
            .unwrap(),
        );
        // (the Xbox app's RX_VK_VRAM_MB=768 on the Texture budget's steps of 105: the renderer took it, the menu showed Auto)
        for (switch, value) in [("768", "768"), ("2000", "0"), ("lots", "0")] {
            let mut s = Settings::new(Arc::new(MemOptions::with(&[])), Box::new(move |_, _| Some(switch.to_owned())));
            s.attach(&main, &mut st, "system/x", &m);
            assert_eq!(s.get(&main, &st, "system/x", &m, "budget").unwrap(), value, "{switch}");
        }
        let mut s = Settings::new(Arc::new(MemOptions::with(&[])), Box::new(|_, _| None));
        s.attach(&main, &mut st, "system/x", &m);
        assert!(
            s.set(&main, &mut st, "system/x", &m, "budget", &J::from(768)).is_err(),
            "a mod's own set keeps to the steps"
        );
    }

    #[test]
    fn a_read_setting_is_told_by_read_changed_not_changed() {
        host_sys::fake::reset();
        let main = MainThread::for_tests();
        let mut st = storage();
        let mut s = Settings::new(Arc::new(MemOptions::with(&[])), Box::new(|_, _| None));
        let owner = Arc::new(
            parse(
                br#"{"id":"mooki/a","name":"A","version":"1.0.0","api":"0.3","runtime":"js","entry":"main.js","settings":[
                  {"id":"speed","type":"slider","label":"Speed","min":0,"max":10,"default":5}]}"#,
                Reader::Player,
            )
            .unwrap(),
        );
        let reader = Arc::new(
            parse(
                br#"{"id":"mooki/b","name":"B","version":"1.0.0","api":"0.3","runtime":"js","entry":"main.js",
                  "permissions":["settings.read"],"reads":["mooki/a:speed"]}"#,
                Reader::Player,
            )
            .unwrap(),
        );
        s.attach(&main, &mut st, "mooki/a", &owner);
        s.set(&main, &mut st, "mooki/a", &owner, "speed", &J::from(7)).unwrap();
        let running = [("mooki/a".to_owned(), Arc::clone(&owner)), ("mooki/b".to_owned(), Arc::clone(&reader))];
        let told = s.fire(&main, &mut st, &running);
        assert_eq!(told.len(), 2, "{told:?}");
        let to = |m: &str| told.iter().filter(|(r, _, _)| r == m).collect::<Vec<_>>();
        let (_, ev, p) = to("mooki/a")[0];
        assert_eq!((*ev, p.field("id")), ("settings.changed", Some(&Value::String("speed".into()))));
        let b = to("mooki/b");
        assert_eq!(b.len(), 1, "the reader's changed is not told: {told:?}");
        let (_, ev, p) = b[0];
        assert_eq!(*ev, "settings.readChanged");
        assert_eq!(p.field("mod"), Some(&Value::String("mooki/a".into())));
        assert_eq!(p.field("id"), Some(&Value::String("speed".into())));
        assert_eq!(p.field("value"), Some(&Value::Json(Json::parse("7").unwrap())));
    }

    #[test]
    fn a_frame_with_nothing_to_tell_asks_for_no_list_of_the_running_mods() {
        host_sys::fake::reset();
        let main = MainThread::for_tests();
        let mut st = storage();
        let mut s = Settings::new(Arc::new(MemOptions::with(&[])), Box::new(|_, _| None));
        let m = man();
        s.attach(&main, &mut st, "system/x", &m);
        let _ = s.fire(&main, &mut st, &[("system/x".into(), Arc::clone(&m))]);
        let asked = std::cell::Cell::new(false);
        let told = s.fire_with(&main, &mut st, || {
            asked.set(true);
            Vec::new()
        });
        assert!(told.is_empty());
        assert!(!asked.get(), "nothing changed: the list is not made");
        s.set(&main, &mut st, "system/x", &m, "speed", &J::from(7)).unwrap();
        let told = s.fire_with(&main, &mut st, || {
            asked.set(true);
            vec![("system/x".into(), Arc::clone(&m))]
        });
        assert!(asked.get(), "a change: the list is made");
        assert_eq!(told.len(), 1);
    }

    #[test]
    fn script_settings_are_checked_kept_and_told_once() {
        host_sys::fake::reset();
        let main = MainThread::for_tests();
        let mut st = storage();
        let mut s = Settings::new(Arc::new(MemOptions::with(&[("x_on", "1")])), Box::new(|_, _| None));
        let m = man();
        s.attach(&main, &mut st, "system/x", &m);
        assert_eq!(s.get(&main, &st, "system/x", &m, "on").unwrap(), "false", "an old options line is not read");
        assert_eq!(s.get(&main, &st, "system/x", &m, "speed").unwrap(), "5");
        assert_eq!(
            s.set(&main, &mut st, "system/x", &m, "speed", &J::from(11)).unwrap_err().class,
            ErrorClass::Argument
        );
        s.set(&main, &mut st, "system/x", &m, "speed", &J::from(7)).unwrap();
        s.set(&main, &mut st, "system/x", &m, "speed", &J::from(8)).unwrap();
        assert_eq!(s.get(&main, &st, "system/x", &m, "nope").unwrap_err().class, ErrorClass::UnknownName);
        let fired = s.fire(&main, &mut st, &[("system/x".into(), Arc::clone(&m))]);
        assert_eq!(fired.len(), 1, "once a frame");
        let rows = s.rows("system/x", &m, true, false, &st);
        assert_eq!(rows.len(), 3, "and the Sound volume row");
        assert_eq!(rows[0].value, "8");
        assert!(s.player_set(&mut st, "system/x", &m, SOUND_VOLUME, Some("50"), true));
        assert!((s.sound_volume(&st, "system/x", m.version) - 0.25).abs() < 1e-9);
        assert!(s.fire(&main, &mut st, &[("system/x".into(), m)]).is_empty(), "the host's rows tell nothing");
    }

    #[test]
    fn a_script_mods_setting_kept_in_the_options_file_is_a_row_of_the_menu() {
        host_sys::fake::reset();
        let main = MainThread::for_tests();
        let mut st = storage();
        let opts = Arc::new(MemOptions::with(&[("hearts_on", "1")]));
        let mut s = Settings::new(Arc::clone(&opts) as Arc<dyn OptionsFile>, Box::new(|_, _| None));
        let m = Arc::new(
            parse(
                br#"{"id":"mooki/hearts","name":"H","version":"1.0.0","settings":[
                  {"id":"hearts_on","type":"toggle","label":"Hearts","store":"options","presetExempt":true,
                   "place":{"tab":"gameplay","order":5}},
                  {"id":"hearts-style","type":"choice","label":"Style","options":["A","B"],"store":"options",
                   "hints":["a","b"],"shownIf":"hearts_on","place":{"tab":"gameplay","order":6}},
                  {"id":"note","type":"text","label":"Note"}]}"#,
                Reader::Player,
            )
            .unwrap(),
        );
        assert_eq!(s.refused("mooki/hearts", &m, false), None);
        s.attach(&main, &mut st, "mooki/hearts", &m);
        assert_eq!(s.get(&main, &st, "mooki/hearts", &m, "hearts_on").unwrap(), "true", "the file's line is its value");
        s.set(&main, &mut st, "mooki/hearts", &m, "hearts-style", &J::from(1)).unwrap();
        assert_eq!(opts.line("hearts-style").as_deref(), Some("1"), "kept in the file under its id");
        let running = [("mooki/hearts".to_owned(), Arc::clone(&m))];
        assert_eq!(s.fire(&main, &mut st, &running).len(), 1, "settings.changed, by the mod");
        let rows = s.menu().rows();
        let keys: Vec<&str> = rows.iter().map(|r| r.key.as_str()).collect();
        assert_eq!(keys, ["hearts_on", "hearts-style"], "the rows with a place alone");
        assert!(rows[0].preset_exempt && rows[1].shown);
        s.script_set_hints("mooki/hearts", &m, "hearts-style", Some(&["x".to_owned(), "y".to_owned()])).unwrap();
        assert!(s.script_set_hints("mooki/hearts", &m, "hearts-style", Some(&["x".to_owned()])).is_err());
        assert!(s.script_set_hints("mooki/hearts", &m, "hearts_on", None).is_err(), "not a choice");
        // (the player's change in the menu: kept in the file, told to the mod by "player", the row's new value shown)
        s.menu().set("mooki/hearts", "hearts_on", SettingValue::Bool(false));
        let told = s.fire(&main, &mut st, &running);
        assert_eq!(opts.line("hearts_on").as_deref(), Some("0"));
        assert_eq!(told.len(), 1);
        let rows = s.menu().rows();
        assert!(!rows[1].shown, "shown only while hearts_on is on");
        assert!(matches!(&rows[1].kind, SettingKind::Choice { hints, .. } if hints.as_ref() == ["x", "y"]));
        // (another mod may not take its lines; its own start again may)
        let other = Arc::new(
            parse(
                br#"{"id":"other/x","name":"X","version":"1.0.0","settings":[
                  {"id":"hearts_on","type":"toggle","label":"Mine","store":"options"}]}"#,
                Reader::Player,
            )
            .unwrap(),
        );
        assert!(s.refused("other/x", &other, false).is_some_and(|w| w.contains("mooki/hearts")));
        assert_eq!(s.refused("mooki/hearts", &m, false), None);
        s.detach("mooki/hearts");
        s.fire(&main, &mut st, &[]);
        assert!(s.menu().rows().is_empty(), "its rows go with it");
        assert_eq!(s.refused("other/x", &other, false), None);
    }

    #[test]
    fn a_mods_setting_may_not_take_one_of_the_options_files_own_lines() {
        host_sys::fake::reset();
        let s = Settings::new(Arc::new(MemOptions::with(&[])) as Arc<dyn OptionsFile>, Box::new(|_, _| None));
        let with = |key: &str, kept: &str| {
            let text = format!(
                r#"{{"id":"other/x","name":"X","version":"1.0.0","settings":[
                  {{"id":"{key}","type":"toggle","label":"Mine"{kept}}}]}}"#
            );
            Arc::new(parse(text.as_bytes(), Reader::Player).unwrap())
        };
        let options = r#","store":"options""#;
        for key in OWN_LINES {
            let why = s.refused("other/x", &with(key, options), false);
            assert!(why.is_some_and(|w| w.contains("Longshot's own")), "{key}");
            assert_eq!(s.refused("system/x", &with(key, options), true), None, "a system mod's own: {key}");
        }
        assert_eq!(s.refused("other/x", &with("memory_budget", ""), false), None, "not kept in the options file");
        assert_eq!(s.refused("other/x", &with("budget_of_mine", options), false), None);
    }

    #[test]
    fn a_row_locked_by_another_setting_shows_its_value_and_why_while_that_one_is_on() {
        host_sys::fake::reset();
        let main = MainThread::for_tests();
        let mut st = storage();
        let opts = Arc::new(MemOptions::with(&[]));
        let mut s = Settings::new(Arc::clone(&opts) as Arc<dyn OptionsFile>, Box::new(|_, _| None));
        let m = Arc::new(
            parse(
                br#"{"id":"mooki/pause","name":"P","version":"1.0.0","settings":[
                  {"id":"pause","type":"toggle","label":"Pause","store":"options","place":{"tab":"gameplay","order":1}},
                  {"id":"mute","type":"toggle","label":"Mute","store":"options","place":{"tab":"audio","order":1},
                   "lockedBy":{"setting":"pause","why":"On while Pause is on.","value":true}}]}"#,
                Reader::Player,
            )
            .unwrap(),
        );
        s.attach(&main, &mut st, "mooki/pause", &m);
        let running = [("mooki/pause".to_owned(), Arc::clone(&m))];
        s.fire(&main, &mut st, &running);
        let mute = |s: &Settings| s.menu().rows().iter().find(|r| r.key == "mute").cloned().unwrap();
        assert_eq!((mute(&s).locked.as_str(), &mute(&s).value), ("", &SettingValue::Bool(false)), "unlocked");
        s.menu().set("mooki/pause", "pause", SettingValue::Bool(true));
        s.fire(&main, &mut st, &running);
        assert_eq!(mute(&s).locked, "On while Pause is on.");
        assert_eq!(mute(&s).value, SettingValue::Bool(true), "it shows the locked value");
        assert_eq!(opts.line("mute"), None, "its own value is kept as it was");
        s.menu().set("mooki/pause", "mute", SettingValue::Bool(true));
        s.fire(&main, &mut st, &running);
        assert_eq!(opts.line("mute"), None, "the player's change of a locked row comes to nothing");
        s.menu().set("mooki/pause", "pause", SettingValue::Bool(false));
        s.fire(&main, &mut st, &running);
        assert_eq!((mute(&s).locked.as_str(), &mute(&s).value), ("", &SettingValue::Bool(false)), "unlocked again");
        // (checked when read: a reason, a value the setting takes, a setting of the mod's own)
        for bad in [
            r#"{"setting":"pause"}"#,
            r#"{"setting":"pause","why":"x","value":3}"#,
            r#"{"setting":"nope","why":"x"}"#,
            r#"{"setting":"pause","why":"x","more":1}"#,
        ] {
            let text = format!(
                r#"{{"id":"mooki/p","name":"P","version":"1.0.0","settings":[
                  {{"id":"pause","type":"toggle","label":"Pause"}},
                  {{"id":"mute","type":"toggle","label":"Mute","lockedBy":{bad}}}]}}"#
            );
            assert!(parse(text.as_bytes(), Reader::Player).is_err(), "{bad}");
        }
    }

    #[test]
    fn a_locked_row_shows_why_and_takes_no_change_of_the_players() {
        host_sys::fake::reset();
        let main = MainThread::for_tests();
        let mut st = storage();
        let opts = Arc::new(MemOptions::with(&[]));
        let mut s = Settings::new(Arc::clone(&opts) as Arc<dyn OptionsFile>, Box::new(|_, _| None));
        let m = Arc::new(
            parse(
                br#"{"id":"mooki/turf","name":"T","version":"1.0.0","settings":[
                  {"id":"turf_mult","type":"slider","min":0,"max":100,"default":10,"displayScale":0.1,"unit":"x",
                   "label":"Multiplier","store":"options","place":{"tab":"graphics","order":5}}]}"#,
                Reader::Player,
            )
            .unwrap(),
        );
        s.attach(&main, &mut st, "mooki/turf", &m);
        let running = [("mooki/turf".to_owned(), Arc::clone(&m))];
        s.fire(&main, &mut st, &running);
        let rows = s.menu().rows();
        assert_eq!(rows[0].text, "1.0x", "shown scaled, with the scale's decimals");
        assert_eq!(rows[0].format.value_text(45.0, false), "4.5x", "any value, as the row moves");
        assert_eq!(rows[0].locked, "", "unlocked until its mod locks it");
        s.script_set_locked("mooki/turf", &m, "turf_mult", Some("Visit an area.")).unwrap();
        assert!(s.script_set_locked("mooki/turf", &m, "turf_mult", Some("")).is_err(), "a reason says why");
        assert!(s.script_set_locked("mooki/turf", &m, "turf_mult", Some("a\u{7}b")).is_err());
        assert_eq!(s.script_set_locked("mooki/turf", &m, "nope", None).unwrap_err().class, ErrorClass::UnknownName);
        s.fire(&main, &mut st, &running);
        assert_eq!(s.menu().rows()[0].locked, "Visit an area.");
        assert_eq!(s.locked("mooki/turf", "turf_mult"), Some("Visit an area."));
        // (the player's change of a locked row comes to nothing; the mod's own still sets it)
        s.menu().set("mooki/turf", "turf_mult", SettingValue::Int(30));
        assert!(s.fire(&main, &mut st, &running).is_empty(), "nothing told");
        assert_eq!(opts.line("turf_mult"), None, "nothing kept");
        s.set(&main, &mut st, "mooki/turf", &m, "turf_mult", &J::from(20)).unwrap();
        assert_eq!(opts.line("turf_mult").as_deref(), Some("20"));
        s.script_set_locked("mooki/turf", &m, "turf_mult", None).unwrap();
        s.menu().set("mooki/turf", "turf_mult", SettingValue::Int(30));
        s.fire(&main, &mut st, &running);
        assert_eq!(opts.line("turf_mult").as_deref(), Some("30"), "unlocked: the player's again");
        assert_eq!(s.menu().rows()[0].locked, "");
        // (a stop unlocks it)
        s.script_set_locked("mooki/turf", &m, "turf_mult", Some("x")).unwrap();
        s.detach("mooki/turf");
        assert_eq!(s.locked("mooki/turf", "turf_mult"), None);
    }

    fn decls() -> Vec<SettingDecl> {
        let section = Section { tab: "gameplay".into(), heading: "".into(), order: 0, after: None, before: None };
        vec![
            SettingDecl {
                key: "sprint".into(),
                kind: SettingKind::Toggle,
                default: SettingValue::Bool(false),
                label: "Sprint".into(),
                help: "".into(),
                section: section.clone(),
                restart: false,
                preset_exempt: false,
                store: Store::Options,
                legacy_id: Some(41),
                renamed_from: Vec::new(),
                shown_if: None,
                locked_by: None,
                format: Format::PLAIN,
                native: crate::settings::NativeUse::default(),
            },
            SettingDecl {
                key: "sprint_speed".into(),
                kind: SettingKind::Slider { lo: 1, hi: 3, step: 1 },
                default: SettingValue::Int(2),
                label: "Sprint speed".into(),
                help: "".into(),
                section,
                restart: false,
                preset_exempt: false,
                store: Store::Options,
                legacy_id: None,
                renamed_from: Vec::new(),
                shown_if: Some("sprint".into()),
                locked_by: None,
                format: Format::PLAIN,
                native: crate::settings::NativeUse::default(),
            },
        ]
    }

    #[test]
    fn the_games_settings_live_in_the_options_file_and_reach_the_menu_and_handlers() {
        host_sys::fake::reset();
        let main = MainThread::for_tests();
        let mut st = storage();
        let opts = Arc::new(MemOptions::default());
        let mut s = Settings::new(Arc::clone(&opts) as Arc<dyn OptionsFile>, Box::new(|_, _| None));
        s.declare_native("system/sprint", Version::new(1, 0, 0), &decls());
        let on = s.published::<bool>(&st, "system/sprint", "sprint").unwrap();
        assert!(!on.get());
        s.fire(&main, &mut st, &[]);
        let rows = s.menu().rows();
        assert_eq!(rows.len(), 2);
        assert!(!rows[1].shown, "shown only while sprint is on");
        s.menu().set("system/sprint", "sprint", SettingValue::Bool(true));
        s.fire(&main, &mut st, &[]);
        assert_eq!(opts.line("sprint").as_deref(), Some("1"));
        assert!(on.get(), "published at the change");
        assert!(s.menu().rows()[1].shown);
        assert_eq!(s.take_native_changes(&crate::call::ModId::new("system/sprint")), ["sprint"]);
        assert_eq!(s.by_legacy_id(41), Some(("system/sprint", "sprint")));
        assert_eq!(s.native_get(&main, &st, "system/sprint", "sprint_speed").unwrap(), SettingValue::Int(2));
    }

    #[test]
    fn a_switched_off_native_mods_rows_leave_the_menu_and_its_values_stay() {
        host_sys::fake::reset();
        let main = MainThread::for_tests();
        let mut st = storage();
        let opts = Arc::new(MemOptions::default());
        let mut s = Settings::new(Arc::clone(&opts) as Arc<dyn OptionsFile>, Box::new(|_, _| None));
        s.declare_native("system/sprint", Version::new(1, 0, 0), &decls());
        s.fire(&main, &mut st, &[]);
        assert_eq!(s.menu().rows().len(), 2);
        s.set_shown("system/sprint", false);
        s.fire(&main, &mut st, &[]);
        assert!(s.menu().rows().is_empty(), "no row of an off mod");
        assert_eq!(s.native_get(&main, &st, "system/sprint", "sprint_speed").unwrap(), SettingValue::Int(2));
        s.set_shown("system/sprint", true);
        s.fire(&main, &mut st, &[]);
        assert_eq!(s.menu().rows().len(), 2);
    }

    #[test]
    fn each_press_of_a_button_is_told_to_its_mod() {
        host_sys::fake::reset();
        let main = MainThread::for_tests();
        let mut st = storage();
        let opts = Arc::new(MemOptions::default());
        let mut s = Settings::new(Arc::clone(&opts) as Arc<dyn OptionsFile>, Box::new(|_, _| None));
        let section = Section { tab: "debug".into(), heading: "".into(), order: 0, after: None, before: None };
        let mark = SettingDecl {
            key: "mark_position".into(),
            kind: SettingKind::Button,
            default: SettingValue::None,
            label: "Mark position".into(),
            help: "".into(),
            section,
            restart: false,
            preset_exempt: true,
            store: Store::Run,
            legacy_id: None,
            renamed_from: Vec::new(),
            shown_if: None,
            locked_by: None,
            format: Format::PLAIN,
            native: crate::settings::NativeUse::default(),
        };
        s.declare_native("system/cheats", Version::new(1, 0, 0), &[mark]);
        let id = crate::call::ModId::new("system/cheats");
        for _ in 0..2 {
            s.menu().set("system/cheats", "mark_position", SettingValue::None);
            s.fire(&main, &mut st, &[]);
            assert_eq!(s.take_native_changes(&id), ["mark_position"], "a press, though no value changed");
        }
    }

    #[test]
    fn the_game_language_rows_choice_is_kept_by_its_code() {
        // (the row kept its place in the list, `game_language=6` for Italian, which the host reads as no language: the
        // game played in English; and a code showed as Auto)
        host_sys::fake::reset();
        let main = MainThread::for_tests();
        let mut st = storage();
        let toml = std::fs::read_to_string(concat!(env!("CARGO_MANIFEST_DIR"), "/../../mods/interface/mod.toml"))
            .expect("the interface mod");
        let m = crate::manifest::native::parse(&toml).expect("its manifest").manifest;
        let opts = Arc::new(MemOptions::with(&[("game_language", "it")]));
        let mut s = Settings::new(Arc::clone(&opts) as Arc<dyn OptionsFile>, Box::new(|_, _| None));
        s.declare_native("system/interface", Version::new(1, 0, 0), &m.settings);
        let get = |s: &Settings, st: &Storage| s.native_get(&main, st, "system/interface", "game_language").unwrap();
        assert_eq!(get(&s, &st), SettingValue::Int(6), "Italian, by its code");
        let rows = crate::game_languages::STOCK.iter().zip(1..).map(|(code, row)| (row, *code));
        for (row, code) in rows.chain([(6, "it")]) {
            s.menu().set("system/interface", "game_language", SettingValue::Int(row));
            s.fire(&main, &mut st, &[]);
            assert_eq!(opts.line("game_language").as_deref(), Some(code));
            assert_eq!(get(&s, &st), SettingValue::Int(row));
        }
        // (Auto: none chosen; a row past the languages changes nothing)
        s.menu().set("system/interface", "game_language", SettingValue::Int(99));
        s.fire(&main, &mut st, &[]);
        assert_eq!(opts.line("game_language").as_deref(), Some("it"));
        s.menu().set("system/interface", "game_language", SettingValue::Int(0));
        s.fire(&main, &mut st, &[]);
        assert_eq!(opts.line("game_language").as_deref(), Some(""));
        assert_eq!(get(&s, &st), SettingValue::Int(0));
    }
}
