//! The game as the owner of `longshot_options.ini` and of the settings the native sides read .
//!
//! The settings service's options lines are [`DocOptions`]: the whole file as one [`OptionsDoc`], read at `game_init`
//! (its old versions moved, [`options_store::migrate`]) and written again a moment after a change, by the game alone.
//! Each change rebuilds the snapshot ([`LsSettings`]) from the area mods' values in the document and hands it on:
//!
//! - to the renderer, `settings_link::apply(now, at_start)`, the start's snapshot kept for what applies at the next
//!   start (the host hands the renderer the first one when it loads it, `host/rx_backend.c`);
//! - to the host, [`game_settings`]: the latest snapshot behind an atomic pointer. A snapshot once published is never
//!   freed in the run, so a C reader on another thread that read the pointer before any number of changes still reads a
//!   whole snapshot. The run holds one per distinct set of values (a change back to values held before publishes that
//!   one again): a few hundred bytes each, bounded by the player's changes.
//!
//! Every change is the game's (a mod, the control bridge, the menu through the settings service:
//! [`OptionsFile::set_line`]): what the engine's settings do to each other is made here ([`crate::engine_rules`]: the
//! Quality preset's rows, Custom once a row a preset sets is changed, Auto (this PC)), then the
//! snapshot goes to the renderer and the host. The renderer writes nothing back: it reports facts (its capabilities and
//! status: this PC's hardware, what it measured in play), and the game's rules take them at its frame ([`frame`]).
//! The controls' bindings are the game's too ([`binds::Table`], read from the `pad_` and `key_` lines): every change to
//! them is written back where it is made, Sprint's layout and a Layout preset among the rules.
//!
//! The file is `settings.toml` (one table per mod, only what differs from the defaults: [`crate::settings_file`]); a
//! profile's `settings.ini` from before is read once, its old versions moved, and written as `settings.toml`.
//!
//! The run's settings over the file (`--set`, `--settings`, `LONGSHOT_SET`: [`crate::settings_file::overrides`]) are a
//! layer over the document that is never written: the snapshot and the service's reads see the run's value, the file
//! keeps the player's, and the rows are locked ([`api::settings::SET_BY_RUN`]). A change to another value (the player's, a
//! preset's) takes the layer off that setting for the rest of the run, as the renderer's `env_release` did.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicPtr, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, OnceLock, PoisonError};
use std::time::Duration;

use api::settings::{OptionsFile, SettingDecl, Store, dlss5, ray_tracing, sim_turf};
use host_sys::settings_abi::LsSettings;

use crate::engine_rules::{self, AutoChoice};
use crate::options_store::{self, OPTIONS_VERSION, OptionsDoc, Saved};
use crate::{fog_profiles, settings_file};

/// How long after a change the file is written: a slider dragged writes once.
const WRITE_AFTER: Duration = Duration::from_millis(500);

/// The options file as the game owns it.
pub struct DocOptions {
    doc: Mutex<OptionsDoc>,
    /// The map whose Custom fog profile the menu can edit.
    fog_area: Mutex<String>,
    /// Where it is written; `None` (no file for this run) keeps it in memory.
    path: Option<PathBuf>,
    /// The settings the game owns for the native sides ([`options_store::area_decls`]), read once.
    decls: Vec<SettingDecl>,
    /// The optional mods' among them, each key's owner ([`options_store::optional_owners`]): its declared default in
    /// the snapshot while that mod is switched off.
    optional: BTreeMap<String, String>,
    /// The run's environment switches over saved values, by key: each line's text as the file would hold it.
    overrides: Mutex<BTreeMap<String, String>>,
    /// A write is owed.
    dirty: AtomicBool,
    /// Held by a flush from taking the text to the file moved over: one write at a time, in the order of the changes
    /// (the ls-options writer thread, `game_shutdown`'s flush, the menu's save now).
    writing: Mutex<()>,
    /// The last write failed, and said so in the log (once, until a write succeeds again).
    unwritten: AtomicBool,
    generation: AtomicU64,
    /// The controls' bindings, as the `pad_` and `key_` lines hold them.
    binds: Mutex<binds::Table>,
    /// Dynamic resolution's last fixed Render resolution, for its Off (the renderer's row kept it: #2434).
    last_fixed: std::sync::atomic::AtomicI64,
    /// The owners of the lines the built-in mods do not declare (a script mod's), by key: their tables in the file.
    owners: Mutex<BTreeMap<String, String>>,
    /// The lines the built-in mods declare, and their mods.
    schema: settings_file::Schema,
    /// There was no settings file at the start (a new install): Auto (this PC) chooses once the card is known.
    first_start: bool,
    /// The file had an Output resolution at the start (else a new install's is the size the run started at).
    output_chosen: bool,
    /// The renderer's facts as the game's rules last took them ([`DocOptions::take_facts`]).
    facts: Facts,
}

/// What the game's rules took of the renderer's facts so far this run (atomics: read from the menu's rows while the
/// game's frame takes them).
#[derive(Debug, Default)]
struct Facts {
    /// The capabilities were taken once (Auto (this PC) at the start, a new install's Output resolution).
    started: AtomicBool,
    /// A new install's Output resolution was taken ([`DocOptions::output_fact`]).
    output_taken: AtomicBool,
    /// The vendor's upscaler that ran when last seen (`LsRendererStatus.upscaler`).
    running_family: std::sync::atomic::AtomicU8,
    /// The last measurement in play taken (`LsRendererStatus.auto_load_serial`).
    load_serial: std::sync::atomic::AtomicU32,
    /// Auto (this PC)'s tuning is done for this run (settled, or the CPU holds the frame rate).
    tuned: AtomicBool,
}

fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(PoisonError::into_inner)
}

impl DocOptions {
    /// The file's `text` (none: empty), its old versions moved as the renderer moved them (`aspect`: the shape the host
    /// started the picture at), its values held to their declarations, and `overrides` (key, text) over it for the run.
    #[must_use]
    pub fn from_text(
        text: &str,
        path: Option<PathBuf>,
        decls: Vec<SettingDecl>,
        aspect: Option<f32>,
        overrides: &[(String, String)],
    ) -> Self {
        let mut doc = OptionsDoc::parse(text);
        let fog_replaced = fog_profiles::discard_replaced(&mut doc);
        let mut values = options_store::read_values(&doc, &decls);
        let had = doc.has_options();
        let version = doc.value_text("options_version").map_or(0, options_store::atoi);
        options_store::migrate(&doc, &mut values, aspect);
        options_store::write_values(&mut doc, &decls, &values);
        options_store::migrate_controls(&mut doc);
        let moved = had && version != OPTIONS_VERSION;
        if moved {
            doc.set("options_version", &OPTIONS_VERSION.to_string());
        }
        Self::with_doc(doc, path, decls, overrides, moved || fog_replaced, BTreeMap::new())
    }

    /// `settings.toml`'s text read (not TOML: every setting at its default, the file copied beside itself as
    /// `settings.toml.unreadable` before it is written over), `overrides` (line, text) over it for the run.
    #[must_use]
    pub fn from_file(
        text: &str,
        path: Option<PathBuf>,
        decls: Vec<SettingDecl>,
        overrides: &[(String, String)],
    ) -> Self {
        let schema = settings_file::Schema::native();
        let (mut doc, owners) = match settings_file::read(text, &schema) {
            Ok(r) => {
                for d in &r.dropped {
                    host_sys::log::warn(&format!("game: the settings file: {d} (its default this run)"));
                }
                (r.doc, r.owners)
            }
            Err(e) => {
                keep_unreadable(path.as_deref(), text.as_bytes(), &format!("not TOML ({})", e.trim()));
                (OptionsDoc::default(), BTreeMap::new())
            }
        };
        // (the lines as the renderer and the host read them: always of the current version, and a file there is no
        // first start)
        doc.set("options_version", &OPTIONS_VERSION.to_string());
        let fog_replaced = fog_profiles::discard_replaced(&mut doc);
        Self::with_doc(doc, path, decls, overrides, fog_replaced, owners)
    }

    fn with_doc(
        doc: OptionsDoc,
        path: Option<PathBuf>,
        decls: Vec<SettingDecl>,
        overrides: &[(String, String)],
        dirty: bool,
        owners: BTreeMap<String, String>,
    ) -> Self {
        let held = overrides
            .iter()
            .map(|(k, t)| {
                let text =
                    decls.iter().find(|d| d.key == *k).and_then(|d| held_text(d, t)).unwrap_or_else(|| t.clone());
                (k.clone(), text)
            })
            .collect();
        let doc_has_settings = doc.has_options();
        let output_chosen = doc.value_text("output_res").is_some();
        let this = Self {
            doc: Mutex::new(doc),
            fog_area: Mutex::new(String::new()),
            path,
            decls,
            optional: options_store::optional_owners(),
            overrides: Mutex::new(held),
            dirty: AtomicBool::new(dirty),
            writing: Mutex::new(()),
            unwritten: AtomicBool::new(false),
            generation: AtomicU64::new(0),
            binds: Mutex::new(binds::Table::default()),
            last_fixed: std::sync::atomic::AtomicI64::new(engine_rules::QUALITY),
            owners: Mutex::new(owners),
            schema: settings_file::Schema::native(),
            first_start: !doc_has_settings,
            output_chosen,
            facts: Facts::default(),
        };
        this.load_binds();
        this
    }

    /// `settings.toml` at `path` read ([`Self::from_file`]); when there is none, an older Longshot's file beside it
    /// ([`settings_file::OLD_FILES`]) read as before ([`Self::from_text`]) and written as `settings.toml` at once, the
    /// old one left as it is; neither: every setting at its default (a first start). Only a file that is not there is
    /// none: one not UTF-8 is kept beside itself as an unreadable one is ([`Self::from_file`]), and one that cannot be
    /// read at all (refused, a folder, an I/O error) starts every setting at its default and is never written this run.
    /// Then a launcher's file beside it read over it ([`Self::read_launcher`]).
    #[must_use]
    pub fn open(
        path: Option<PathBuf>,
        decls: Vec<SettingDecl>,
        aspect: Option<f32>,
        overrides: &[(String, String)],
    ) -> Self {
        let doc = Self::open_file(path, decls, aspect, overrides);
        doc.read_launcher();
        doc.load_binds();
        doc
    }

    /// A launcher's settings ([`settings_file::LAUNCHER_FILE`], beside the file) set over the file's: each line of a
    /// setting whose value differs from the one recorded when the launcher's file was last read
    /// ([`settings_file::LAUNCHER_READ`]), so a launcher that writes every row before each start changes only what the
    /// player changed there, and a choice made in the game since stays. Values held to their settings; a line that is
    /// no setting's is left out.
    fn read_launcher(&self) {
        let Some(file) = self.path.as_ref().and_then(|p| Some(p.parent()?.join(settings_file::LAUNCHER_FILE))) else {
            return;
        };
        let Ok(text) = std::fs::read_to_string(&file) else { return };
        let launcher = OptionsDoc::parse(&text);
        let mut doc = self.doc();
        let before: BTreeMap<String, String> = doc
            .value_text(settings_file::LAUNCHER_READ)
            .unwrap_or_default()
            .split(';')
            .filter_map(|kv| kv.split_once('=').map(|(k, v)| (k.to_owned(), v.to_owned())))
            .collect();
        let (mut read, mut set) = (Vec::new(), Vec::new());
        for key in launcher.keys() {
            let Some(t) = launcher.value_text(key) else { continue };
            let script = launcher_script_decls();
            let of_script = || script.1.iter().find(|d| d.key == key);
            let Some(d) = self.decl(key).or_else(of_script) else { continue };
            let Some(text) = held_text(d, t.trim()) else { continue };
            if self.schema.owner(key).is_none() {
                lock(&self.owners).insert(key.to_owned(), script.0.clone());
            }
            // (the record read as the line is: one an older Longshot wrote, a preset by its number, is the same choice)
            if before.get(key).and_then(|was| held_text(d, was)).as_ref() != Some(&text) {
                doc.set(key, &text);
                set.push(key.to_owned());
            }
            read.push(format!("{key}={text}"));
        }
        let record = read.join(";");
        if doc.value_text(settings_file::LAUNCHER_READ).unwrap_or_default() != record {
            doc.set(settings_file::LAUNCHER_READ, &record);
            self.dirty.store(true, Ordering::Release);
        }
        if !set.is_empty() {
            host_sys::log::info(&format!(
                "game: the launcher's settings ({}) set this start: {}",
                file.display(),
                set.join(", ")
            ));
        }
    }

    /// `open`'s file alone.
    fn open_file(
        path: Option<PathBuf>,
        decls: Vec<SettingDecl>,
        aspect: Option<f32>,
        overrides: &[(String, String)],
    ) -> Self {
        // (an empty one, which the sandbox makes before the game starts, is none: the old file beside it is still read)
        match path.as_ref().map(std::fs::read) {
            None => {}
            Some(Err(e)) if e.kind() == std::io::ErrorKind::NotFound => {}
            Some(Err(e)) => {
                host_sys::log::warn(&format!(
                    "game: the settings file {} could not be read ({e}): every setting at its default, and nothing saved \
                     this run (the file kept as it is)",
                    path.as_deref().map_or_else(String::new, |p| p.display().to_string())
                ));
                return Self::from_text("", None, decls, aspect, overrides);
            }
            Some(Ok(bytes)) => match String::from_utf8(bytes) {
                Ok(text) if !text.trim().is_empty() => return Self::from_file(&text, path, decls, overrides),
                Ok(_) => {}
                Err(e) => {
                    keep_unreadable(path.as_deref(), e.as_bytes(), "not UTF-8");
                    return Self::from_file("", path, decls, overrides);
                }
            },
        }
        let old = path.as_ref().and_then(|p| {
            let dir = p.parent()?;
            settings_file::OLD_FILES.iter().find_map(|n| {
                let o = dir.join(n);
                Some((std::fs::read_to_string(&o).ok()?, o))
            })
        });
        let Some((text, old)) = old else { return Self::from_text("", path, decls, aspect, overrides) };
        let doc = Self::from_text(&text, path, decls, aspect, overrides);
        if doc.doc().has_options() {
            host_sys::log::info(&format!(
                "game: the settings in {} read once into the settings file (settings.toml), which is read from now on",
                old.display()
            ));
            doc.dirty.store(true, Ordering::Release);
        }
        doc
    }

    fn doc(&self) -> MutexGuard<'_, OptionsDoc> {
        lock(&self.doc)
    }

    fn decl(&self, key: &str) -> Option<&SettingDecl> {
        self.decls.iter().find(|d| d.key == key)
    }

    /// The snapshot of the values now, the environment's over the file's, its generation moved on.
    #[must_use]
    pub fn snapshot(&self) -> LsSettings {
        let mut doc = self.doc().clone();
        let overrides = lock(&self.overrides);
        if Self::fog_local(&doc, &overrides) {
            let prefix = fog_profiles::area_prefix(&lock(&self.fog_area));
            for field in fog_profiles::fields() {
                let value = fog_profiles::area_value(&doc, &prefix, field);
                doc.set(field.key, &value);
            }
        }
        for (k, t) in overrides.iter() {
            fog_profiles::discard_previous(&mut doc, "", k);
            doc.set(k, t);
        }
        let mut values = options_store::read_values(&doc, &self.decls);
        // (an optional mod switched off: its settings at their declared defaults, its feature off)
        let off: Vec<&SettingDecl> = self
            .decls
            .iter()
            .filter(|d| self.optional.get(d.key.as_ref()).is_some_and(|id| api::settings::native_off(id)))
            .collect();
        for d in off {
            if let Some(v) =
                options_store::read_values(&OptionsDoc::default(), std::slice::from_ref(d)).remove(d.key.as_ref())
            {
                values.insert(d.key.to_string(), v);
            }
        }
        options_store::snapshot(&values, self.generation.fetch_add(1, Ordering::Relaxed).wrapping_add(1))
    }

    /// The lines as the renderer and the host read them (never the run's values over them).
    #[must_use]
    pub fn text(&self) -> String {
        self.doc().render()
    }

    /// `settings.toml`'s text as it would be written now (never the run's values).
    #[must_use]
    pub fn file_text(&self) -> String {
        settings_file::write(&self.doc(), &self.schema, &lock(&self.owners))
    }

    /// `key`'s line as the file holds it (the environment's layer left out).
    #[must_use]
    pub fn file_line(&self, key: &str) -> Option<String> {
        self.doc().value_text(key).map(str::to_owned)
    }

    /// Every key with a line, in the file's order.
    #[must_use]
    pub fn keys(&self) -> Vec<String> {
        self.doc().keys().into_iter().map(str::to_owned).collect()
    }

    /// Writes the file when a write is owed. False: not written. One at a time: a flush that finds another writing
    /// waits for it, then writes the text of the changes since.
    pub fn flush(&self) -> bool {
        let _writing = lock(&self.writing);
        if !self.dirty.swap(false, Ordering::AcqRel) {
            return false;
        }
        let Some(path) = &self.path else { return false };
        let text = self.file_text();
        #[cfg(test)]
        if let Some(f) = lock(&BEFORE_WRITE).as_ref() {
            f(path);
        }
        // (the profile's file the builder's to write, whole and durably: its settings_write; else the game's own write)
        #[cfg(not(test))]
        let written = crate::builder_link::settings_write(path, &text).unwrap_or_else(|| write_whole(path, &text));
        #[cfg(test)]
        let written = write_whole(path, &text);
        match written {
            Ok(()) => {
                self.unwritten.store(false, Ordering::Release);
                true
            }
            Err(e) => {
                if !self.unwritten.swap(true, Ordering::AcqRel) {
                    host_sys::log::warn(&format!(
                        "game: the options file {} not written (kept as it was; tried again at each change): {e}",
                        path.display()
                    ));
                }
                if e.kind() != std::io::ErrorKind::PermissionDenied {
                    self.dirty.store(true, Ordering::Release); // (tried again at the next change, or at the end)
                }
                false
            }
        }
    }

    fn fog_local(doc: &OptionsDoc, overrides: &BTreeMap<String, String>) -> bool {
        overrides.get(fog_profiles::GLOBAL).map(String::as_str).or_else(|| doc.value_text(fog_profiles::GLOBAL))
            == Some("0")
    }

    fn set_fog_area(&self, map: &str) -> bool {
        {
            let mut active = lock(&self.fog_area);
            if *active == map {
                return false;
            }
            map.clone_into(&mut active);
        }
        if Self::fog_local(&self.doc(), &lock(&self.overrides)) {
            self.republish();
            return true;
        }
        false
    }

    fn reset_fog_layer(&self, key: &str) -> bool {
        let fields = match key {
            "fog_reset_ground" => fog_profiles::GROUND,
            "fog_reset_sky" => fog_profiles::SKY,
            _ => return false,
        };
        if self.line(fog_profiles::PRESET).as_deref() == Some(fog_profiles::CUSTOM) {
            let mut changed = false;
            for field in fields {
                if !self.set_by_run(field.key) {
                    changed |= self.put(field.key, field.default);
                }
            }
            if changed {
                self.changed();
            }
        }
        true
    }

    /// A line set: `true` when the document or the environment's layer changed. A line the environment holds at the
    /// same value is left as it is; at another, the layer comes off it and the line is set.
    fn put(&self, key: &str, text: &str) -> bool {
        let fog_field = fog_profiles::get(key);
        let normalized = fog_field.and_then(|field| text.trim().parse().ok().map(|value| field.normalized(value)));
        let text = normalized.as_deref().unwrap_or(text);
        let mut changed = false;
        {
            let mut o = lock(&self.overrides);
            if let Some(forced) = o.get(key) {
                if same_text(key, forced, text) {
                    return false;
                }
                o.remove(key);
                changed = true;
            }
            if let Some(previous) = fog_profiles::previous_key(key) {
                changed |= o.remove(previous).is_some();
            }
        }
        let mut doc = self.doc();
        if let Some(field) = fog_field {
            if Self::fog_local(&doc, &lock(&self.overrides)) {
                let prefix = fog_profiles::area_prefix(&lock(&self.fog_area));
                if prefix.is_empty() {
                    return changed;
                }
                changed |= fog_profiles::discard_previous(&mut doc, &prefix, key);
                if fog_profiles::area_value(&doc, &prefix, field) != text {
                    doc.set(&format!("{prefix}{key}"), text);
                    changed = true;
                }
                return changed;
            }
            changed |= fog_profiles::discard_previous(&mut doc, "", key);
            if doc.value_text(key).is_none() && field.default == text {
                return changed;
            }
        }
        if doc.value_text(key) != Some(text) {
            doc.set(key, text);
            changed = true;
        }
        changed
    }

    /// The renderer's facts taken by the game's rules, at the game's frame ([`frame`]): once the card is known (its
    /// capabilities), Auto (this PC) at the start (a first start, or the hardware it chose for changed), a low-spec
    /// first start's rows and a new install's Output resolution; then each measurement in play (its status), Auto (this
    /// PC)'s Render resolution for the upscaler that runs and its tuning. Nothing comes back from the renderer but
    /// these facts: what follows is set here, as the player's change would be, and the snapshot goes out again.
    pub fn take_facts(&self) {
        let facts = &self.facts;
        let status = host_sys::settings_link::status();
        let serial = status.as_ref().map_or(0, |s| s.auto_load_serial);
        // (the vendor's upscaler that runs: a change can move Auto's Render resolution, whatever the tuning does)
        let running_family = status.as_ref().map_or(0, |s| s.upscaler);
        let started = facts.started.load(Ordering::Acquire);
        let output_taken = facts.output_taken.load(Ordering::Acquire);
        if started
            && output_taken
            && serial == facts.load_serial.load(Ordering::Acquire)
            && running_family == facts.running_family.load(Ordering::Acquire)
        {
            return;
        }
        let Some(caps) = host_sys::settings_link::capabilities() else { return };
        let int = |k: &str| self.line(k).map_or(0, |t| options_store::atoi(&t));
        let has = |n: &str| caps.has(n);
        let auto = AutoChoice {
            tier: i64::from(caps.auto_tier),
            upscaler: i64::from(caps.auto_upscaler),
            resolution: i64::from(caps.auto_resolution),
        };
        let mut changed = false;
        // (a new install's Output resolution, as soon as the capabilities are there)
        if !output_taken {
            facts.output_taken.store(true, Ordering::Release);
            changed |= self.output_fact(&caps);
        }
        // (the card's facts once Auto (this PC)'s profile is made: the window known, auto_settings.h's hardware read)
        if !started && caps.auto_fingerprint == 0 {
            if changed {
                self.changed();
            }
            return;
        }
        if !started {
            facts.started.store(true, Ordering::Release);
            changed |= self.start_facts(&caps, auto);
        }
        let measured = facts.load_serial.swap(serial, Ordering::AcqRel) != serial;
        let ran_other = facts.running_family.swap(running_family, Ordering::AcqRel) != running_family;
        if measured || ran_other || !started {
            let on_auto = int("quality_preset") == engine_rules::AUTO_PRESET
                && self.line("auto_for").is_some_and(|t| !t.trim().is_empty());
            let running = engine_rules::running_upscaler(int("dlss"), has);
            let res = int("resolution");
            // (Auto's Render resolution for the upscaler that runs, when it is not the one Auto chose)
            if let Some(to) = engine_rules::auto_resolution_for(auto, running, res).filter(|_| on_auto) {
                changed |= self.put("resolution", &to.to_string());
                host_sys::log::info(&format!(
                    "game: Auto (this PC): upscaler {running} runs, not the {} chosen: Render resolution {res} -> {to}",
                    auto.upscaler
                ));
            } else if measured
                && on_auto
                && !facts.tuned.load(Ordering::Acquire)
                && self.line("auto_tuned") != self.line("auto_for")
                && status.as_ref().is_some_and(|s| s.fg_running == 0)
                && let Some(load) = status.as_ref().and_then(|s| engine_rules::Load::of(s.auto_load))
            {
                changed |= self.tune(load, running, res);
            }
        }
        if changed {
            self.changed();
        }
    }

    /// The facts of the card once it is known ([`Self::take_facts`]): true when a line changed.
    fn start_facts(&self, caps: &host_sys::settings_link::LsCapabilities, auto: AutoChoice) -> bool {
        let int = |k: &str| self.line(k).map_or(0, |t| options_store::atoi(&t));
        let mut changed = false;
        // (an older file's GPU device by its place alone: its card kept from now on, as this run found it, gpu_choice.h)
        if int("gpu_device") > 0
            && self.line("gpu_device_id").is_none_or(|t| t.trim().is_empty())
            && let Some(card) = usize::try_from(int("gpu_device") - 1).ok().and_then(|i| caps.gpu_ids().get(i).cloned())
        {
            changed |= self.put("gpu_device_id", &card);
        }
        // (a low-spec first start: Minimum's rows at once, the plain scale; the preset left as it is)
        if self.first_start && caps.low_spec != 0 {
            for (k, v) in engine_rules::low_spec_lines(int("dlss"), |n| caps.has(n)) {
                changed |= self.put(k, &v.to_string());
            }
            let (k, v) = engine_rules::SHADOW_RESOLUTION;
            crate::menu::set(k, v);
        }
        let fingerprint = caps.auto_fingerprint;
        let auto_for = self.line("auto_for").and_then(|t| u64::from_str_radix(t.trim(), 16).ok()).unwrap_or(0);
        let off = caps.auto_preset_off != 0 || caps.low_spec != 0;
        let preset = int("quality_preset");
        if engine_rules::auto_chooses(self.first_start, preset, fingerprint, auto_for, off) {
            // (its restart rows count as the player's Later: the first close of the menu asks nothing)
            AUTO_COUNT.fetch_add(1, Ordering::AcqRel);
            self.put("quality_preset", &engine_rules::AUTO_PRESET.to_string());
            self.rules_after("quality_preset");
            changed = true;
            host_sys::log::info(&format!(
                "game: Auto (this PC): {}: tier {}, upscaler {}, Render resolution {}",
                if self.first_start { "first start" } else { "the hardware changed" },
                auto.tier,
                auto.upscaler,
                auto.resolution
            ));
        } else if preset == engine_rules::AUTO_PRESET && int("memory_budget") == 0 && (1..=5).contains(&auto.tier) {
            // (a file from the VRAM budget row, set under Auto: its tier's mip trimming again)
            changed |= self.put("memory_budget", &auto.tier.to_string());
        }
        changed
    }

    /// A new install's Output resolution, once the capabilities are there ([`Self::take_facts`]): true when set.
    fn output_fact(&self, caps: &host_sys::settings_link::LsCapabilities) -> bool {
        let mut changed = false;
        // (a new install's Output resolution: the size the host started at, the game's 2560x1440 or the screen's where
        // smaller, kept from now on so the two never part; the start's, not a change for the restart question. Not
        // handheld, nor with a size the run sets; HOS_HANDHELD sets the Handheld profile for a run)
        let handheld = started_handheld();
        let chosen = self.output_chosen || self.set_by_run("output_res");
        if !chosen && !handheld && caps.boot_output_w > 0 && caps.boot_output_h > 0 {
            let (w, h) = (caps.boot_output_w, caps.boot_output_h);
            let _ = OUTPUT_HANDED.set((i32::try_from(w).unwrap_or(0), i32::try_from(h).unwrap_or(0)));
            changed |= self.put("output_res", &format!("{w}x{h}"));
            host_sys::log::info(&format!(
                "game: the Output resolution: none chosen, {w}x{h} (the game's 2560x1440, or the screen's where smaller)"
            ));
        }
        changed
    }

    /// Auto (this PC)'s tuning takes a measurement ([`engine_rules::auto_tune`]): true when a line changed.
    fn tune(&self, load: engine_rules::Load, running: i64, res: i64) -> bool {
        let mut t = engine_rules::Tuning::parse(&self.line("auto_steps").unwrap_or_default());
        match engine_rules::auto_tune(load, running, res, &mut t) {
            None => false,
            Some(engine_rules::Tuned::Step(to)) => {
                host_sys::log::info(&format!(
                    "game: Auto (this PC), measured in play ({load:?}): Render resolution {res} -> {to}"
                ));
                // (its steps kept, so a restart before the next verdict keeps the no-seesaw rule)
                self.put("resolution", &to.to_string()) | self.put("auto_steps", &t.text())
            }
            Some(engine_rules::Tuned::CpuBound) => {
                // (this run only: early in play pipelines may still be compiling and textures streaming in)
                self.facts.tuned.store(true, Ordering::Release);
                host_sys::log::info(&format!(
                    "game: Auto (this PC), measured in play: the CPU holds the frame rate: Render resolution {res} kept \
                     for this run"
                ));
                false
            }
            Some(engine_rules::Tuned::Settled) => {
                self.facts.tuned.store(true, Ordering::Release);
                host_sys::log::info(&format!(
                    "game: Auto (this PC), measured in play: settled, Render resolution {res} kept"
                ));
                let auto_for = self.line("auto_for").unwrap_or_default();
                self.put("auto_tuned", &auto_for)
            }
        }
    }

    /// The bindings read from the lines. Nothing is laid out here: a file's inputs are the player's, none among them
    /// (nightlies from #2822 saved Sprint's row without its buttons, and such a file reads the same as one whose player
    /// cleared them; turning the row off and on gives them back).
    fn load_binds(&self) {
        let (table, walk_taken) = binds::Table::from_lines(|k| self.file_line(k));
        if walk_taken {
            host_sys::log::info("game: no Walk key: the settings give its default key to another control");
        }
        *lock(&self.binds) = table;
    }

    /// The bindings now.
    pub(crate) fn with_binds<R>(&self, f: impl FnOnce(&binds::Table) -> R) -> R {
        f(&lock(&self.binds))
    }

    /// Whether Sprint is on now (the run's value over the file's).
    pub(crate) fn sprint_on(&self) -> bool {
        self.line("sprint").is_some_and(|t| options_store::atoi(&t) != 0)
    }

    /// The bindings' lines and the Layout preset put as `table` makes them: true when one changed. The caller holds the
    /// table's lock, so that two changes are written in the order they were made.
    fn write_binds(&self, table: &binds::Table) -> bool {
        let mut changed = false;
        for (k, v) in table.lines() {
            // (no line for an empty value there was none for)
            if !v.is_empty() || self.file_line(&k).is_some() {
                changed |= self.put(&k, &v);
            }
        }
        let int = |k: &str| self.line(k).map_or(0, |t| options_store::atoi(&t));
        let layout = table.detect_preset(int("button_prompts"), int("layout_preset"));
        changed |= self.put("layout_preset", &layout.to_string());
        changed
    }

    /// The bindings changed by `f` and its lines written, as one step: what `f` gave, and whether a line changed.
    fn edit_binds<R>(&self, f: impl FnOnce(&mut binds::Table) -> R) -> (R, bool) {
        let mut held = lock(&self.binds);
        let r = f(&mut held);
        let changed = self.write_binds(&held);
        (r, changed)
    }

    /// The bindings changed by `f` and written: a change the menu or the control bridge makes.
    pub(crate) fn change_binds<R>(&self, f: impl FnOnce(&mut binds::Table) -> R) -> R {
        let (r, changed) = self.edit_binds(f);
        if changed {
            self.dirty.store(true, Ordering::Release);
            writer_wake();
        }
        // (the host's snapshot, and with it its copy of the bindings: nothing here is the renderer's, and a control
        // bridge's bind comes on the thread that reads the controllers)
        self.publish_host();
        r
    }

    /// A change of the bindings that follows a setting's, made before its snapshot goes out.
    fn bind_rule(&self, f: impl FnOnce(&mut binds::Table)) {
        self.edit_binds(f);
    }

    /// The Controls page's Reset to defaults: every control's inputs and Toggle (Sprint's on, the buttons' off) back,
    /// Sprint laid out again while it is on.
    pub fn reset_controls(&self) {
        for name in binds::NAMES {
            let key = format!("bind_{name}");
            if self.decl(&key).is_some() {
                self.put(&key, if name == "sprint" { "1" } else { "0" });
            }
        }
        self.put("layout_preset", "0");
        let sprint = self.sprint_on();
        self.change_binds(|t| t.reset_all(sprint));
        self.changed();
    }

    /// Dynamic resolution as its row shows it: on while the Render resolution is Auto and the upscaler runs below
    /// full scale.
    #[must_use]
    pub fn dynamic_resolution(&self) -> bool {
        let int = |k: &str| self.line(k).map_or(0, |t| options_store::atoi(&t));
        engine_rules::dynamic_resolution_on(int("dlss"), int("resolution"))
    }

    /// Dynamic resolution turned on or off, as the renderer's row did it (#2434, the game's now): the Render
    /// resolution's and the Upscaler's lines set ([`engine_rules::toggle_dynamic_resolution`]), the last fixed stop kept.
    pub fn set_dynamic_resolution(&self, on: bool) {
        let int = |k: &str| self.line(k).map_or(0, |t| options_store::atoi(&t));
        let mut last = self.last_fixed.load(Ordering::Relaxed);
        let (res, upscaler) = engine_rules::toggle_dynamic_resolution(int("dlss"), int("resolution"), on, &mut last);
        self.last_fixed.store(last, Ordering::Relaxed);
        if upscaler != int("dlss") {
            self.set_line("dlss", &upscaler.to_string());
        }
        self.set_line("resolution", &res.to_string());
    }

    /// What follows from the game's change of `key` (the Quality preset's rules), made in the document.
    fn rules_after(&self, key: &str) {
        let int = |k: &str| self.line(k).map_or(0, |t| options_store::atoi(&t));
        if key == "resolution" && engine_rules::fixed_stop(int("resolution")) {
            self.last_fixed.store(int("resolution"), Ordering::Relaxed);
        }
        // (Sprint turned on or off: it gets Shift and the left stick's press, or gives them back)
        if key == "sprint" {
            let on = int("sprint") != 0;
            self.bind_rule(|t| t.sprint_layout(on));
        }
        // (a Layout preset chosen: its inputs bound; Switch 2 Pro with the Switch's button icons)
        if key == "layout_preset" {
            let preset = int("layout_preset");
            if preset == 3 {
                self.put("button_prompts", "1");
            }
            self.bind_rule(|t| t.apply_preset(preset));
            return;
        }
        if key == "quality_preset" {
            let caps = host_sys::settings_link::capabilities();
            let has = |n: &str| caps.as_ref().is_some_and(|c| c.has(n));
            let auto = caps.as_ref().map_or_else(AutoChoice::default, |c| AutoChoice {
                tier: i64::from(c.auto_tier),
                upscaler: i64::from(c.auto_upscaler),
                resolution: i64::from(c.auto_resolution),
            });
            let preset = int("quality_preset");
            let lines = engine_rules::preset_lines(preset, int("dlss"), has, auto);
            let tier = lines.iter().any(|(k, _)| *k == "resolution");
            // (Auto (this PC) chosen, on its row or by the game at a start: for this PC's hardware, its tuning begun again)
            if preset == engine_rules::AUTO_PRESET
                && let Some(fp) = caps.as_ref().map(|c| c.auto_fingerprint).filter(|f| *f != 0)
            {
                self.put("auto_for", &format!("{fp:016x}"));
                for k in ["auto_tuned", "auto_steps"] {
                    if self.line(k).is_some() {
                        self.put(k, "");
                    }
                }
                self.facts.tuned.store(false, Ordering::Release);
            }
            for (k, v) in lines {
                let text = v.to_string();
                let held = self.decl(k).and_then(|d| held_text(d, &text)).unwrap_or(text);
                self.put(k, &held);
            }
            if tier {
                let (k, v) = engine_rules::SHADOW_RESOLUTION;
                crate::menu::set(k, v);
            }
            return;
        }
        // (DLSS 5's preset and the player's Custom set: api::settings::dlss5)
        if key == dlss5::PRESET || dlss5::is_preset_row(key) {
            let custom = self.line(dlss5::CUSTOM).unwrap_or_default();
            let lines = dlss5::after(key, |k| self.line(k).map(|t| options_store::atoi(&t)), &custom);
            for (k, v) in lines {
                self.put(k, &v);
            }
            return;
        }
        // (the simulated turf's preset and the rows it sets, #2772: api::settings::sim_turf)
        if key == sim_turf::PRESET || sim_turf::ROWS.contains(&key) {
            for (k, v) in sim_turf::after(key, |k| self.line(k).map(|t| options_store::atoi(&t))) {
                self.put(k, &v);
            }
            return;
        }
        // (the Ray tracing preset and the rows it sets: api::settings::ray_tracing)
        if key == ray_tracing::PRESET || ray_tracing::ROWS.contains(&key) {
            for (k, v) in ray_tracing::after(key, |k| self.line(k).map(|t| options_store::atoi(&t))) {
                self.put(k, &v);
            }
            return;
        }
        // (a row a preset sets, changed: Custom, the preset it came from kept in memory_budget)
        if self.decl(key).is_some_and(|d| d.store == Store::Options && !d.preset_exempt) && int("quality_preset") != 0 {
            self.put("quality_preset", "0");
        }
    }

    /// The ReShade presets installed changed: the snapshot made again, so the preset chosen has its place in the new
    /// list (0, Off, while it is not in it: its line is kept). Nothing owed to the file.
    pub fn presets_changed(&self) {
        let _ = self.republish();
    }

    /// The lists some settings' numbers are places in (the ReShade presets, the Menu themes, the game languages mods
    /// add) are made: the host read the file before them (`game_settings_at_start`), so those three are worked out
    /// again, in the snapshot and in the start's, which a restart is asked against. Once, at `game_init`.
    pub fn lists_made(&self) {
        if let Some(start) = AT_START.get() {
            let _ = AT_START_LISTED.set(listed(start, &self.snapshot()));
        }
        let _ = self.republish();
    }

    fn changed(&self) {
        self.dirty.store(true, Ordering::Release);
        if !self.republish() {
            host_sys::log::info("game: the renderer did not take the settings snapshot (none yet)");
        }
        writer_wake();
    }

    /// The snapshot made again and published: the host's ([`game_settings`]), then handed to the renderer, which reads
    /// it per use (both kept for the run). Nothing owed to the file. False: the renderer did not take it.
    fn republish(&self) -> bool {
        let now = self.publish_host();
        let first = AT_START.get_or_init(|| now.clone());
        let at_start = AT_START_LISTED.get().unwrap_or(first);
        host_sys::settings_link::apply(now, at_start)
    }

    /// The latest snapshot made the host's ([`game_settings`]): one held before with the same values (but for its
    /// generation) published again, else a new one held for the rest of the run. Never freed: a C reader (the host, the
    /// renderer) may hold any pointer handed out, which is why it is `'static`.
    fn publish_host(&self) -> &'static LsSettings {
        let mut held = lock(&RING);
        let now = self.snapshot();
        let same = |b: &LsSettings| LsSettings { generation: now.generation, ..b.clone() } == now;
        let at = if let Some(b) = held.iter().find(|b| same(b)) {
            core::ptr::from_ref::<LsSettings>(b)
        } else {
            let b = Box::new(now);
            let at = core::ptr::from_ref::<LsSettings>(&b);
            held.push(b);
            at
        };
        NOW.store(at.cast_mut(), Ordering::Release);
        // SAFETY: `at` points into a box RING holds for the rest of the run, never freed nor moved.
        let s = unsafe { &*at };
        // (and the host's copy of the bindings, Sprint's row and Toggle in it: still under the ring's lock, so that
        // copies go out in their snapshots' order)
        crate::binds::publish(self.with_binds(|t| *t.slots()), s.sprint != 0, s.bind_sprint != 0);
        // (after the snapshot is the host's: a reader that sees this revision sees the settings it stands for)
        REVISION.fetch_add(1, Ordering::Release);
        s
    }
}

impl OptionsFile for DocOptions {
    fn line(&self, key: &str) -> Option<String> {
        {
            let overrides = lock(&self.overrides);
            if fog_profiles::percent_key(key).is_some_and(|percent| overrides.contains_key(percent)) {
                return Some("-1".to_owned());
            }
            if let Some(t) = overrides.get(key) {
                return Some(t.clone());
            }
        }
        let doc = self.doc();
        if let Some(field) = fog_profiles::get(key)
            && Self::fog_local(&doc, &lock(&self.overrides))
        {
            let prefix = fog_profiles::area_prefix(&lock(&self.fog_area));
            return Some(fog_profiles::area_value(&doc, &prefix, field));
        }
        doc.value_text(key).map(str::to_owned)
    }

    fn owned_by(&self, key: &str, mod_id: &str) {
        if self.schema.owner(key).is_none() {
            lock(&self.owners).insert(key.to_owned(), mod_id.to_owned());
        }
    }

    fn set_by_run(&self, key: &str) -> bool {
        lock(&self.overrides).contains_key(key)
    }

    fn set_line(&self, key: &str, text: &str) {
        if self.put(key, text) {
            self.rules_after(key);
            self.changed();
        }
    }
}

/// A settings file the game cannot read (`why`) copied beside itself as `settings.toml.unreadable` (its `bytes`), and the
/// log told: every setting starts at its default, and the next write replaces the file.
fn keep_unreadable(path: Option<&Path>, bytes: &[u8], why: &str) {
    let kept = path.map(|p| p.with_extension("toml.unreadable"));
    // (the profile's file: kept by the builder, whose settings folder the confined game reads alone)
    let copied =
        kept_by_builder(path).unwrap_or_else(|| kept.as_ref().is_some_and(|k| std::fs::write(k, bytes).is_ok()));
    host_sys::log::warn(&format!(
        "game: the settings file is {why}: every setting at its default{}",
        kept.filter(|_| copied).map(|k| format!(", the file kept as {}", k.display())).unwrap_or_default()
    ));
}

/// The builder's keeping of an unreadable profile's file ([`crate::builder_link::settings_keep_unreadable`]): `None`
/// when the game keeps it itself (and in tests).
#[cfg(not(test))]
fn kept_by_builder(path: Option<&Path>) -> Option<bool> {
    path.and_then(crate::builder_link::settings_keep_unreadable)
}
#[cfg(test)]
fn kept_by_builder(_: Option<&Path>) -> Option<bool> {
    None
}

/// A switch's text as the file would hold the setting's value (held to its range as a line read is), `None` for one
/// the declaration does not keep.
fn held_text(d: &SettingDecl, text: &str) -> Option<String> {
    if let Some(field) = fog_profiles::get(&d.key) {
        return text.trim().parse().ok().map(|value| field.normalized(value));
    }
    let one = OptionsDoc::parse(&format!("{}={text}\n", d.key));
    match options_store::read_values(&one, std::slice::from_ref(d)).remove(d.key.as_ref())? {
        // (the game's language by its code)
        Saved::Int(n) if d.native.codec == api::settings::Codec::Language => api::game_languages::row_code(n),
        Saved::Int(n) if d.native.codec == api::settings::Codec::Theme => api::themes::line_of(n),
        Saved::Int(n) | Saved::Device(n, _) => Some(n.to_string()),
        Saved::Size(w, h) => Some(format!("{w}x{h}")),
        Saved::Preset(_, id) => Some(id),
        Saved::Key(vk) => Some(key_names::name(vk).unwrap_or_default()),
    }
}

/// The FPS counter's settings, a script mod's (`game/mods/fps-counter`), with its id: a launcher's file may set them too
/// (the Xbox app's Performance overlay row), read before the script mods start, whose settings no built-in mod declares.
fn launcher_script_decls() -> &'static (String, Vec<SettingDecl>) {
    static DECLS: std::sync::LazyLock<(String, Vec<SettingDecl>)> = std::sync::LazyLock::new(|| {
        let text = include_str!("../../../mods/fps-counter/mod.toml");
        match api::manifest::parse_toml(text.as_bytes(), api::manifest::Reader::System) {
            Ok(m) => {
                let kept = m.settings.iter().filter(|s| s.store == api::settings::Store::Options);
                (m.id.clone(), kept.map(api::settings::decl::decl_of).collect())
            }
            Err(e) => {
                host_sys::log::warn(&format!("game: the FPS counter's settings could not be read for a launcher: {e}"));
                (String::new(), Vec::new())
            }
        }
    });
    &DECLS
}

/// Whether two texts of `key`'s line hold the same value (`output_res`'s sizes by their numbers).
fn same_text(key: &str, a: &str, b: &str) -> bool {
    a == b || (key == "output_res" && options_store::parse_size(a) == options_store::parse_size(b))
}

/// `text` written over the file at `path` whole: through a link to the file it names, beside it as `<name>.part` with
/// the file's permissions, flushed to the disk, then moved over it and the move flushed (the folder on Unix, a
/// write-through move on Windows), so a crash or a power cut leaves the old file or the new one. Never in place: where
/// nothing can be written beside it (a full disk, a folder that takes no new file) the old file is kept whole and the
/// error returned, so a write cut short never leaves the file cut short. A read-only file is kept. One writer at a time
/// ([`DocOptions::flush`]): the `.part` is its own.
fn write_whole(path: &Path, text: &str) -> std::io::Result<()> {
    let real = std::fs::canonicalize(path).unwrap_or_else(|_| path.to_owned());
    let perms = std::fs::metadata(&real).ok().map(|m| m.permissions());
    if perms.as_ref().is_some_and(std::fs::Permissions::readonly) {
        return Err(std::io::Error::new(std::io::ErrorKind::PermissionDenied, "the file is read-only: kept"));
    }
    let mut part = real.clone().into_os_string();
    part.push(".part");
    let part = PathBuf::from(part);
    let beside = (|| {
        let mut f = std::fs::File::create(&part)?;
        std::io::Write::write_all(&mut f, text.as_bytes())?;
        if let Some(p) = perms {
            f.set_permissions(p)?;
        }
        f.sync_all()?;
        drop(f);
        move_durably(&part, &real)
    })();
    if beside.is_err() {
        let _ = std::fs::remove_file(&part);
    }
    beside
}

/// `from` moved over `to` (in one folder), the move itself on the disk when this returns.
#[cfg(unix)]
fn move_durably(from: &Path, to: &Path) -> std::io::Result<()> {
    std::fs::rename(from, to)?;
    // (the folder's entry: without this a power cut can bring back the old name's file, or none)
    let dir = to.parent().filter(|d| !d.as_os_str().is_empty()).unwrap_or_else(|| Path::new("."));
    std::fs::File::open(dir)?.sync_all()
}

/// `from` moved over `to` (in one folder), the move itself on the disk when this returns: `MoveFileExW` with
/// `MOVEFILE_WRITE_THROUGH`.
#[cfg(windows)]
fn move_durably(from: &Path, to: &Path) -> std::io::Result<()> {
    use std::os::windows::ffi::OsStrExt;
    const MOVEFILE_REPLACE_EXISTING: u32 = 0x1;
    const MOVEFILE_WRITE_THROUGH: u32 = 0x8;
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn MoveFileExW(existing: *const u16, new: *const u16, flags: u32) -> i32;
    }
    let wide = |p: &Path| p.as_os_str().encode_wide().chain(std::iter::once(0)).collect::<Vec<u16>>();
    let (f, t) = (wide(from), wide(to));
    // SAFETY: two NUL-terminated UTF-16 paths that live across the call.
    if unsafe { MoveFileExW(f.as_ptr(), t.as_ptr(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) } == 0 {
        return Err(std::io::Error::last_os_error());
    }
    Ok(())
}

#[cfg(not(any(unix, windows)))]
fn move_durably(from: &Path, to: &Path) -> std::io::Result<()> {
    std::fs::rename(from, to)
}

/// A test's pause between a flush's text and its write.
#[cfg(test)]
type BeforeWrite = Box<dyn Fn(&Path) + Send>;
#[cfg(test)]
static BEFORE_WRITE: Mutex<Option<BeforeWrite>> = Mutex::new(None);

/// The game's options file for the run, once [`open`] made it.
static DOC: OnceLock<Arc<DocOptions>> = OnceLock::new();

/// Opens the options file as the game's own and makes its first snapshot, the start's. Once, at `game_init`, before
/// the settings service starts and before the renderer loads (the host hands it the snapshot then); later calls give
/// the same.
pub fn open() -> Arc<DocOptions> {
    Arc::clone(DOC.get_or_init(|| {
        let schema = settings_file::Schema::native();
        let mut bad = Vec::new();
        let (files, cli, env) = (crate::modtool::run_settings().1, crate::run_set::cli(), crate::run_set::env());
        let overrides = settings_file::overrides(&schema, &cli, &files, &env, &mut bad);
        for b in &bad {
            host_sys::log::warn(&format!("game: a setting for this run left out: {b}"));
        }
        let doc = DocOptions::open(
            host_sys::paths::options_file(),
            options_store::area_decls(),
            host_sys::paths::screen_aspect(),
            &overrides,
        );
        let _ = AT_START.set(doc.snapshot());
        let _ =
            LINES_AT_START.set(doc.keys().into_iter().filter_map(|k| Some((k.clone(), doc.file_line(&k)?))).collect());
        doc.publish_host();
        // (the devices the settings name, and their buttons, are the game's: before the renderer is asked anything)
        api::services::devices::install();
        api::services::devices::set_share(crate::pipeline_share::press, crate::pipeline_share::state);
        api::settings::on_native_switched(switched);
        if doc.dirty.load(Ordering::Acquire) {
            doc.flush();
        }
        if !overrides.is_empty() {
            let keys: Vec<&str> = overrides.iter().map(|(k, _)| k.as_str()).collect();
            host_sys::log::info(&format!(
                "game: settings this run from --set, --settings or LONGSHOT_SET, not saved: {}",
                keys.join(", ")
            ));
        }
        Arc::new(doc)
    }))
}

/// A native mod switched on or off: the snapshot made again for the renderer and the host (an optional mod's settings
/// at their defaults while it is off). Nothing is written: the file's lines are as they were.
fn switched() {
    if let Some(doc) = DOC.get() {
        let _ = doc.republish();
    }
}

/// The game's options file, `None` before [`open`].
#[must_use]
pub fn opened() -> Option<Arc<DocOptions>> {
    DOC.get().cloned()
}

/// Writes the options file now if a write is owed (`game_shutdown`).
pub fn flush() {
    if let Some(doc) = DOC.get() {
        doc.flush();
    }
}

static WAKE: (Mutex<bool>, std::sync::Condvar) = (Mutex::new(false), std::sync::Condvar::new());

/// The game's frame (the acquire phase): the devices the settings name told and followed, and the renderer's facts
/// taken by the game's rules ([`DocOptions::take_facts`]). True if an area change also changed the menu's fog values.
pub fn frame() -> bool {
    opened().is_some_and(|doc| {
        // SAFETY: a published snapshot is never freed in the run ([`DocOptions::publish_host`]); null before the first.
        if let Some(s) = unsafe { game_settings().as_ref() } {
            api::services::devices::frame(s);
        }
        doc.take_facts();
        // (a mod's theme's place in the list moved: the Menu theme's number made again for the renderer)
        static THEMES: AtomicU64 = AtomicU64::new(0);
        let themes = api::themes::generation();
        if THEMES.swap(themes, Ordering::Relaxed) != themes {
            let _ = doc.republish();
        }
        doc.set_fog_area(&game_core::travel::perf_place().map)
    })
}

/// Starts the writer (once) and tells it a write is owed: it waits [`WRITE_AFTER`] from the last change, then writes.
fn writer_wake() {
    static STARTED: OnceLock<()> = OnceLock::new();
    STARTED.get_or_init(|| {
        let spawned = std::thread::Builder::new().name("ls-options".into()).spawn(|| {
            let (lock, cv) = &WAKE;
            loop {
                let mut owed = lock.lock().unwrap_or_else(PoisonError::into_inner);
                while !*owed {
                    owed = cv.wait(owed).unwrap_or_else(PoisonError::into_inner);
                }
                // (a later change in the wait moves the write on)
                loop {
                    *owed = false;
                    let (g, t) = cv.wait_timeout(owed, WRITE_AFTER).unwrap_or_else(PoisonError::into_inner);
                    owed = g;
                    if t.timed_out() && !*owed {
                        break;
                    }
                }
                drop(owed);
                flush();
            }
        });
        if let Err(e) = spawned {
            host_sys::log::warn(&format!("game: the options file's writer did not start ({e}): written at the end"));
        }
    });
    let (lock, cv) = &WAKE;
    *lock.lock().unwrap_or_else(PoisonError::into_inner) = true;
    cv.notify_one();
}

static NOW: AtomicPtr<LsSettings> = AtomicPtr::new(core::ptr::null_mut());
/// Moved on after each snapshot is published ([`NOW`]): `SettingsAtStart::revision`.
static REVISION: AtomicU64 = AtomicU64::new(0);
/// Every snapshot published this run ([`DocOptions::publish_host`]), never freed: boxed, so each stays where
/// [`game_settings`] handed it out.
#[allow(clippy::vec_box, reason = "each snapshot boxed: its address handed out stays put as the list grows")]
static RING: Mutex<Vec<Box<LsSettings>>> = Mutex::new(Vec::new());
static AT_START: OnceLock<LsSettings> = OnceLock::new();
/// The start's again once the lists were made ([`DocOptions::lists_made`]); [`AT_START`] stays where it was handed out.
static AT_START_LISTED: OnceLock<LsSettings> = OnceLock::new();

/// The settings as this run started with them, `None` before the file was read.
pub(crate) fn at_start() -> Option<&'static LsSettings> {
    AT_START_LISTED.get().or_else(|| AT_START.get())
}

/// `start` with the values that are places in lists made after it taken from `now`.
fn listed(start: &LsSettings, now: &LsSettings) -> LsSettings {
    LsSettings {
        reshade_preset: now.reshade_preset,
        menu_theme: now.menu_theme,
        game_language: now.game_language,
        ..start.clone()
    }
}

/// Whether the run started with the Handheld profile.
fn started_handheld() -> bool {
    // (one start for the whole process: a test that hangs on it has its own)
    #[cfg(test)]
    if let Some(handheld) = TEST_HANDHELD.get() {
        return handheld;
    }
    AT_START.get().is_some_and(|s| s.handheld_profile != 0)
}

#[cfg(test)]
thread_local! {
    /// The start [`started_handheld`] says on this thread, a test's own: the process's is the first test's that
    /// changed a setting.
    static TEST_HANDHELD: core::cell::Cell<Option<bool>> = const { core::cell::Cell::new(None) };
}

/// Auto (this PC)'s sets this run ([`api::services::host::SettingsAtStart::auto_count`]).
static AUTO_COUNT: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
/// The options file's lines as the run started with them (a mod's setting that is no field of the snapshot: Skip title
/// screen's), for the restart question.
static LINES_AT_START: OnceLock<BTreeMap<String, String>> = OnceLock::new();
/// The Output resolution the renderer handed back first when the file chose none (a new install: settings_init's size, the
/// one the host started the game at), the start's ([`started_size`]).
static OUTPUT_HANDED: OnceLock<(i32, i32)> = OnceLock::new();

/// A setting's value as a restart compares it: two that run the same are one (the renderer's speaker_restart_value:
/// Speaker layout's Mono, 3, changes live from Stereo, 1, so it is Stereo's).
#[must_use]
pub fn restart_value(key: &str, v: i32) -> i32 {
    if key == "audio_output" && v == 3 { 1 } else { v }
}

/// Whether `key` holds another value than at the start, as a restart sees it: a field of the snapshot by its value
/// ([`restart_value`]), else its options-file line.
fn changed_from_start(key: &str, ints: (Option<i32>, Option<i32>), lines: (Option<&str>, Option<&str>)) -> bool {
    match ints {
        (Some(now), start) => start.map(|s| restart_value(key, s)) != Some(restart_value(key, now)),
        (None, _) => lines.0 != lines.1,
    }
}

/// The Output resolution the run started with, as a restart and the preview compare it: the start snapshot's size
/// (`start`). `handed`: the size the renderer handed back at its start when the file chose none.
fn started_size(start: (i32, i32), handed: Option<(i32, i32)>) -> (i32, i32) {
    match handed {
        Some(size) if start == (0, 0) => size,
        _ => start,
    }
}

/// The start's Output resolution as [`started_size`] takes it, from [`AT_START`] and [`OUTPUT_HANDED`].
fn started_output(start: &LsSettings) -> (i32, i32) {
    started_size((start.output_res_w, start.output_res_h), OUTPUT_HANDED.get().copied())
}

/// The start's snapshot beside today's, for the settings service (`api::services::host::SettingsAtStart`).
pub struct AtStart;

impl api::services::host::SettingsAtStart for AtStart {
    fn revision(&self) -> Option<u64> {
        // (each change publishes the snapshot again (DocOptions::changed, republish), which moves it on after)
        opened().map(|_| REVISION.load(Ordering::Acquire))
    }

    fn auto_count(&self) -> u32 {
        AUTO_COUNT.load(Ordering::Acquire)
    }

    fn int_at_start(&self, key: &str) -> Option<i64> {
        at_start()?.int(key).map(i64::from)
    }

    fn changed_since_start(&self, keys: &[&str]) -> Vec<String> {
        let Some(start) = at_start() else { return Vec::new() };
        // SAFETY: game_settings's snapshot is never freed in the run.
        let Some(now) = (unsafe { game_settings().as_ref() }) else { return Vec::new() };
        let doc = opened();
        let lines = LINES_AT_START.get();
        keys.iter()
            .filter(|k| match **k {
                "output_res" => (now.output_res_w, now.output_res_h) != started_output(start),
                k => {
                    let line_now = doc.as_ref().and_then(|d| d.file_line(k));
                    let line_then = lines.and_then(|l| l.get(k)).map(String::as_str);
                    changed_from_start(k, (now.int(k), start.int(k)), (line_now.as_deref(), line_then))
                }
            })
            .map(|k| (*k).to_owned())
            .collect()
    }

    fn mods_changed(&self) -> bool {
        crate::mods_host::latest(false).changed != 0
    }

    fn output_sizes(&self) -> Option<((u32, u32), (u32, u32))> {
        let start = at_start()?;
        // SAFETY: as changed_since_start: read at once.
        let now = unsafe { game_settings().as_ref() }?;
        let size = |(w, h): (i32, i32)| (u32::try_from(w).unwrap_or(0), u32::try_from(h).unwrap_or(0));
        Some((size(started_output(start)), size((now.output_res_w, now.output_res_h))))
    }

    fn reset_controls(&self) -> bool {
        opened().map(|d| d.reset_controls()).is_some()
    }

    fn dynamic_resolution(&self) -> Option<bool> {
        opened().map(|d| d.dynamic_resolution())
    }

    fn set_dynamic_resolution(&self, on: bool) -> bool {
        opened().map(|d| d.set_dynamic_resolution(on)).is_some()
    }

    fn save_now(&self) {
        flush();
    }

    fn fog_area_loaded(&self) -> bool {
        opened().is_some_and(|doc| !lock(&doc.fog_area).is_empty())
    }

    fn reset_fog_layer(&self, key: &str) -> bool {
        opened().is_some_and(|doc| doc.reset_fog_layer(key))
    }

    fn preview_held(&self) -> bool {
        let handheld = started_handheld();
        let env = opened().is_some_and(|d| lock(&d.overrides).contains_key("output_res"));
        handheld || env
    }
}

/// The game's settings as the host reads them: the latest snapshot, NULL before `game_init`. A snapshot handed out stays
/// valid for the run (never freed); read the pointer again for the values now. Any thread.
#[unsafe(no_mangle)]
pub extern "C" fn game_settings() -> *const LsSettings {
    NOW.load(Ordering::Acquire).cast_const()
}

/// The settings as this run started with them (a setting that applies at the next start is read from it): the host's
/// start-time reads, and the renderer's with [`game_settings`] when the host loads it. The settings file is read now
/// when nothing read it yet (a host read before `game_init`: the Aspect ratio at boot), so it is never NULL in a run.
/// Valid for the run. Any thread.
#[unsafe(no_mangle)]
pub extern "C" fn game_settings_at_start() -> *const LsSettings {
    let _ = open();
    at_start().map_or(core::ptr::null(), core::ptr::from_ref)
}

/// Held by a test that sets the fake renderer's capabilities or status (`fake_set`): one such test at a time.
#[cfg(test)]
pub(crate) static FAKE_LINK: Mutex<()> = Mutex::new(());

#[cfg(test)]
mod tests {
    #[test]
    fn a_restart_is_asked_for_what_the_renderer_asked_it_for() {
        // (Speaker layout: Mono and Stereo change live, 5.1 takes a restart)
        assert!(!changed_from_start("audio_output", (Some(3), Some(1)), (None, None)), "Mono from Stereo");
        assert!(!changed_from_start("audio_output", (Some(1), Some(3)), (None, None)), "Stereo from Mono");
        assert!(changed_from_start("audio_output", (Some(2), Some(1)), (None, None)), "5.1 from Stereo");
        assert!(!changed_from_start("gpu_device", (Some(1), Some(1)), (None, None)));
        // (a mod's setting the snapshot has no field of, Skip title screen: by its line)
        assert!(changed_from_start("skip_title_screen", (None, None), (Some("true"), None)));
        assert!(changed_from_start("skip_title_screen", (None, None), (Some("false"), Some("true"))));
        assert!(!changed_from_start("skip_title_screen", (None, None), (Some("true"), Some("true"))));
    }

    #[test]
    fn a_new_installs_output_resolution_is_the_size_the_renderer_started_at() {
        // (no output_res line at the start: the start snapshot's 0x0; the renderer's settings_init hands back the size the
        // host started at, 2560x1440. That is the start's, not a change a restart applies: else every close of the
        // menu holds it for a restart question, and a key that closes the menu (Insert) only asks it)
        assert_eq!(started_size((0, 0), Some((2560, 1440))), (2560, 1440), "none chosen: the size handed back");
        assert_eq!(started_size((0, 0), None), (0, 0), "none handed back yet");
        assert_eq!(started_size((1280, 720), Some((1920, 1080))), (1280, 720), "a size chosen: the start's own");
    }

    use super::*;

    fn doc(text: &str, overrides: &[(String, String)]) -> DocOptions {
        DocOptions::from_text(text, None, options_store::area_decls(), None, overrides)
    }

    /// `settings.toml` as `d` would write it, read back as the next start reads it.
    fn next_start(d: &DocOptions) -> DocOptions {
        DocOptions::from_file(&d.file_text(), None, options_store::area_decls(), &[])
    }

    /// Sprint's gamepad input, its key, the left stick press's input and B's key.
    fn sprint_buttons(d: &DocOptions) -> [i32; 4] {
        use binds::{Set, control};
        d.with_binds(|t| {
            [
                t.binding(Set::Pad, control::SPRINT, 0),
                t.binding(Set::Key, control::SPRINT, 0),
                t.binding(Set::Pad, control::LS, 0),
                t.binding(Set::Key, control::B, 0),
            ]
        })
    }

    const SPRINT_LAID_OUT: [i32; 4] = [7, 0x10, -1, 0x56];
    const SPRINT_UNBOUND: [i32; 4] = [-1, 0, 7, 0x10];

    #[test]
    fn sprint_turned_on_is_saved_with_its_buttons() {
        let _one = lock(&FAKE_LINK);
        let d = doc("", &[]);
        assert_eq!(sprint_buttons(&d), SPRINT_UNBOUND);
        d.set_line("sprint", "1");
        assert_eq!(sprint_buttons(&d), SPRINT_LAID_OUT);
        assert_eq!(sprint_buttons(&next_start(&d)), SPRINT_LAID_OUT, "after a restart");
        let again = next_start(&d);
        again.set_line("sprint", "0");
        assert_eq!(sprint_buttons(&next_start(&again)), SPRINT_UNBOUND, "off after a restart puts them back");
    }

    #[test]
    fn a_files_inputs_are_kept_and_off_and_on_gives_sprint_its_buttons() {
        let _one = lock(&FAKE_LINK);
        // (Sprint on with no input, as nightlies from #2822 wrote it and as a player who cleared it has it: kept)
        let d = doc("sprint=1\npad_sprint=-1\nkey_sprint=0,0\n", &[]);
        assert_eq!(sprint_buttons(&d), SPRINT_UNBOUND);
        d.set_line("sprint", "0");
        d.set_line("sprint", "1");
        assert_eq!(sprint_buttons(&next_start(&d)), SPRINT_LAID_OUT);
    }

    #[test]
    fn reset_to_defaults_and_a_layout_preset_are_saved() {
        use binds::{Set, control};
        let _one = lock(&FAKE_LINK);
        let d = doc("sprint=1\n", &[]);
        d.set_line("layout_preset", "1");
        assert_eq!(next_start(&d).with_binds(|t| t.binding(Set::Pad, control::A, 0)), 0, "Xbox: A on the bottom");
        d.change_binds(|t| t.set(Set::Key, control::A, 0, 71));
        d.reset_controls();
        let after = next_start(&d);
        assert_eq!(after.with_binds(|t| t.binding(Set::Key, control::A, 0)), 69);
        assert_eq!(after.with_binds(|t| t.binding(Set::Pad, control::A, 0)), 1);
        assert_eq!(sprint_buttons(&after), SPRINT_LAID_OUT, "Sprint on: laid out again");
    }

    #[test]
    fn auto_chooses_on_a_first_start_once_the_card_is_known_and_keeps_its_fingerprint() {
        let _one = lock(&FAKE_LINK);
        use host_sys::settings_link::{LsCapabilities, fake_applied, fake_set};
        let caps = LsCapabilities {
            vendor: 0x10de,
            auto_tier: 3,
            auto_upscaler: 0,
            auto_fingerprint: 0x10de_2204_0000_00a1,
            ..Default::default()
        };
        fake_set(Some(caps.clone()), None);
        let d = doc("", &[]);
        assert!(d.first_start, "no file: a first start");
        d.take_facts();
        assert!(has_line(&d, "quality_preset=6"), "Auto (this PC): {}", d.text());
        assert!(has_line(&d, "auto_for=10de2204000000a1"), "chosen for this PC: {}", d.text());
        assert!(has_line(&d, "memory_budget=3"), "its tier's mip trimming: {}", d.text());
        use api::services::host::SettingsAtStart as _;
        assert!(AtStart.auto_count() >= 1, "counted: its restart rows are the player's Later");
        assert!(fake_applied().is_some(), "a snapshot handed to the renderer");
        assert_eq!(d.snapshot().quality_preset, 6, "the renderer given Auto's rows");
        // (a later start on the same PC: nothing chosen again; on another card: chosen again)
        let same = doc(&d.text(), &[]);
        assert!(!same.first_start);
        same.set_line("resolution", "2");
        same.put("quality_preset", "6");
        same.take_facts();
        assert!(has_line(&same, "resolution=2"), "the same PC: its rows left: {}", same.text());
        fake_set(Some(LsCapabilities { auto_fingerprint: 0x1002_73bf_0000_0001, ..caps.clone() }), None);
        let other = doc(&same.text(), &[]);
        other.take_facts();
        assert!(has_line(&other, "auto_for=100273bf00000001"), "another card: chosen again: {}", other.text());
        // (RX_VK_AUTO_PRESET=0, the renderer says: a first start keeps the defaults)
        fake_set(Some(LsCapabilities { auto_preset_off: 1, ..caps }), None);
        let off = doc("", &[]);
        off.take_facts();
        assert!(!has_line(&off, "quality_preset=6"), "{}", off.text());
        fake_set(None, None);
    }

    #[test]
    fn a_new_installs_output_resolution_is_the_size_the_run_started_at() {
        let _one = lock(&FAKE_LINK);
        TEST_HANDHELD.set(Some(false));
        use host_sys::settings_link::{LsCapabilities, fake_set};
        let caps = LsCapabilities {
            vendor: 0x10de,
            auto_fingerprint: 1,
            auto_preset_off: 1,
            boot_output_w: 2560,
            boot_output_h: 1440,
            ..Default::default()
        };
        fake_set(Some(caps), None);
        let d = doc("", &[]);
        d.take_facts();
        assert!(has_line(&d, "output_res=2560x1440"), "{}", d.text());
        let chosen = doc("output_res=1920x1080\n", &[]);
        chosen.take_facts();
        assert!(has_line(&chosen, "output_res=1920x1080"), "a size chosen is kept: {}", chosen.text());
        TEST_HANDHELD.set(Some(true));
        let handheld = doc("", &[]);
        handheld.take_facts();
        assert!(!has_line(&handheld, "output_res=2560x1440"), "a handheld start's is left: {}", handheld.text());
        TEST_HANDHELD.set(None);
        fake_set(None, None);
    }

    #[test]
    fn auto_tunes_in_play_from_the_renderers_measurements() {
        let _one = lock(&FAKE_LINK);
        use host_sys::settings_link::{LsCapabilities, LsRendererStatus, fake_set};
        let caps = LsCapabilities { vendor: 0x10de, auto_tier: 3, auto_fingerprint: 0xab, ..Default::default() };
        let status =
            |load, serial| LsRendererStatus { auto_load: load, auto_load_serial: serial, ..Default::default() };
        fake_set(Some(caps.clone()), Some(status(1, 1)));
        // (on Auto, chosen for this PC, the game's own network at 100%: frames missed, the GPU the cause)
        let d = doc("quality_preset=6\nauto_for=00000000000000ab\ndlss=0\nresolution=1\n", &[]);
        d.take_facts();
        assert!(has_line(&d, "resolution=2") && has_line(&d, "auto_steps=1,1"), "one step lighter: {}", d.text());
        d.take_facts();
        assert!(has_line(&d, "resolution=2"), "the same measurement is taken once: {}", d.text());
        // (room to spare now: never up after a step down; settled)
        fake_set(Some(caps), Some(status(3, 2)));
        d.take_facts();
        assert!(has_line(&d, "resolution=2"), "no seesaw: {}", d.text());
        assert!(has_line(&d, "auto_tuned=00000000000000ab"), "settled on this PC: {}", d.text());
        fake_set(None, None);
    }

    #[test]
    fn fog_profiles_follow_the_area_and_retain_the_global_values() {
        let d = doc("fog_preset=5\nfog_ground_near_density=250\n", &[]);
        let key = "fog_ground_near_density";
        assert_eq!(d.snapshot().fog_ground_near_density, 250);
        // Use put here: the live acquire phase publishes these changes to its renderer.
        assert!(d.put(fog_profiles::GLOBAL, "0"));
        assert!(!d.put(key, "900"), "no area to edit at the title screen");
        *lock(&d.fog_area) = "Forest".into();
        assert_eq!(d.snapshot().fog_ground_near_density, -10);
        assert!(d.put(key, "375"));
        assert_eq!(d.line(key).as_deref(), Some("380"));
        assert_eq!(d.snapshot().fog_ground_near_density, 380);

        *lock(&d.fog_area) = "Field".into();
        assert_eq!(d.snapshot().fog_ground_near_density, -10);
        assert!(d.put(key, "500"));
        assert!(d.put(fog_profiles::GLOBAL, "1"));
        assert_eq!(d.snapshot().fog_ground_near_density, 250);
        assert!(d.put(fog_profiles::GLOBAL, "0"));

        let reloaded = DocOptions::from_file(&d.file_text(), None, options_store::area_decls(), &[]);
        *lock(&reloaded.fog_area) = "Forest".into();
        assert_eq!(reloaded.snapshot().fog_ground_near_density, 380);
        assert!(reloaded.reset_fog_layer("fog_reset_ground"));
        assert_eq!(reloaded.snapshot().fog_ground_near_density, -10);
        *lock(&reloaded.fog_area) = "Field".into();
        assert_eq!(reloaded.snapshot().fog_ground_near_density, 500);
        assert_eq!(reloaded.file_line(key).as_deref(), Some("250"));
    }

    #[test]
    fn previous_fog_values_survive_until_their_profile_and_slider_are_edited() {
        let forest = fog_profiles::area_prefix("Forest");
        let field = fog_profiles::area_prefix("Field");
        let d = DocOptions::from_file(
            &format!(
                r#"
["system/fog"]
fog_preset = "custom"
fog_ground_scattering = 29
fog_ground_emission = 17
fog_sky_scattering = 44
fog_sky_scattering_percent = 150

[lines]
{forest}fog_ground_scattering = 12
{forest}fog_ground_emission = 28
{field}fog_ground_scattering = 38
{field}fog_ground_scattering_percent = -10
"#
            ),
            None,
            options_store::area_decls(),
            &[],
        );
        let global = d.snapshot();
        assert_eq!((global.fog_ground_scattering, global.fog_ground_scattering_percent), (29, -10));
        assert_eq!((global.fog_sky_scattering, global.fog_sky_scattering_percent), (-1, 150));

        let scatter = "fog_ground_scattering_percent";
        assert!(d.put(fog_profiles::GLOBAL, "0"));
        *lock(&d.fog_area) = "Forest".into();
        assert_eq!(d.line("fog_ground_scattering").as_deref(), Some("12"));
        assert_eq!(d.snapshot().fog_ground_scattering, 12);
        assert!(d.put(scatter, "80"));
        assert_eq!(d.snapshot().fog_ground_scattering, -1);
        assert_eq!(d.snapshot().fog_ground_scattering_percent, 80);
        assert_eq!(d.snapshot().fog_ground_emission, 28);
        assert_eq!(d.file_line("fog_ground_scattering").as_deref(), Some("29"));

        *lock(&d.fog_area) = "Field".into();
        assert_eq!(d.snapshot().fog_ground_scattering, -1, "an explicit Game's stop wins");
        assert!(d.put(fog_profiles::GLOBAL, "1"));
        assert!(d.put(scatter, "-10"), "an explicit Game's selection discards the old value");

        let restarted = DocOptions::from_file(&d.file_text(), None, options_store::area_decls(), &[]);
        assert_eq!(restarted.snapshot().fog_ground_scattering, -1);
        assert_eq!(restarted.snapshot().fog_ground_emission, 17);
        assert!(restarted.put(fog_profiles::GLOBAL, "0"));
        *lock(&restarted.fog_area) = "Forest".into();
        assert_eq!(restarted.snapshot().fog_ground_scattering_percent, 80);
        assert_eq!(restarted.snapshot().fog_ground_emission, 28);
        assert!(restarted.reset_fog_layer("fog_reset_ground"));
        assert_eq!(restarted.snapshot().fog_ground_scattering_percent, -10);
        assert_eq!(restarted.snapshot().fog_ground_emission, -1);
    }

    fn has_line(d: &DocOptions, line: &str) -> bool {
        d.text().lines().any(|l| l == line)
    }

    #[test]
    fn dynamic_resolution_sets_the_render_resolution_and_keeps_the_last_fixed_one() {
        host_sys::fake::reset();
        let d = doc("dlss=1\nresolution=5\n", &[]);
        assert!(!d.dynamic_resolution());
        d.set_dynamic_resolution(true);
        assert!(has_line(&d, "resolution=0") && d.dynamic_resolution(), "{}", d.text());
        d.set_dynamic_resolution(false);
        assert!(has_line(&d, "resolution=5"), "the fixed stop it had: {}", d.text());
        d.set_line("resolution", "4");
        d.set_dynamic_resolution(true);
        d.set_dynamic_resolution(false);
        assert!(has_line(&d, "resolution=4"), "the last one set: {}", d.text());
    }

    #[test]
    fn an_optional_mods_abi_settings_read_their_defaults_while_it_is_off() {
        // (system/hdr is optional: its HDR values are snapshot fields, and with it off HDR is off)
        assert_eq!(options_store::optional_owners().get("hdr").map(String::as_str), Some("system/hdr"));
        let d = doc("hdr=2\nhdr_paper_white=300\n", &[]);
        let s = d.snapshot();
        assert_eq!((s.hdr, s.hdr_paper_white), (2, 300), "on: the file's values");
        api::settings::set_native_off("system/hdr", true);
        let s = d.snapshot();
        api::settings::set_native_off("system/hdr", false);
        assert_eq!((s.hdr, s.hdr_paper_white), (0, 200), "off: the declared defaults");
        assert!(has_line(&d, "hdr=2"), "the file keeps the player's value for when it is on again");
        assert_eq!(d.snapshot().hdr, 2, "on again: the file's value");
    }

    #[test]
    fn a_file_with_no_change_is_not_written_and_keeps_its_bytes() {
        let d = doc("", &[]);
        assert!(!d.flush());
        assert_eq!(d.text(), "");
    }

    #[test]
    fn a_line_set_is_read_back_and_owes_a_write() {
        let d = doc("", &[]);
        d.set_line("walk_speed", "50");
        assert_eq!(d.line("walk_speed").as_deref(), Some("50"));
        assert!(d.dirty.load(Ordering::Acquire));
        assert!(!game_settings().is_null(), "a change publishes a snapshot");
    }

    /// A folder of its own for a test of the file's writes, emptied first.
    fn scratch(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("longshot-settings-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("a scratch folder");
        dir
    }

    fn names(dir: &Path) -> Vec<String> {
        let mut v: Vec<String> = std::fs::read_dir(dir)
            .expect("listed")
            .map(|e| e.expect("an entry").file_name().to_string_lossy().into())
            .collect();
        v.sort();
        v
    }

    #[test]
    fn the_file_is_replaced_whole_and_nothing_is_left_beside_it() {
        let dir = scratch("whole");
        let file = dir.join("longshot_options.ini");
        std::fs::write(&file, "vsync=0\n").expect("written");
        write_whole(&file, "vsync=1\nfps_counter=2\n").expect("saved");
        assert_eq!(std::fs::read_to_string(&file).expect("read"), "vsync=1\nfps_counter=2\n");
        assert_eq!(names(&dir), ["longshot_options.ini"], "no .part left");
        write_whole(&dir.join("new.ini"), "a=1\n").expect("a file that was not there");
        assert_eq!(names(&dir), ["longshot_options.ini", "new.ini"]);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[cfg(unix)]
    #[test]
    fn a_linked_file_stays_a_link_and_keeps_its_mode_and_a_read_only_one_is_kept() {
        use std::os::unix::fs::PermissionsExt;
        let dir = scratch("link");
        let target = dir.join("synced.ini");
        let link = dir.join("longshot_options.ini");
        std::fs::write(&target, "vsync=0\n").expect("written");
        std::fs::set_permissions(&target, std::fs::Permissions::from_mode(0o600)).expect("its mode");
        std::os::unix::fs::symlink(&target, &link).expect("a link");
        write_whole(&link, "vsync=2\n").expect("saved");
        assert!(std::fs::symlink_metadata(&link).expect("there").file_type().is_symlink(), "still a link");
        assert_eq!(std::fs::read_to_string(&target).expect("read"), "vsync=2\n", "its target saved");
        let mode = std::fs::metadata(&target).expect("there").permissions().mode() & 0o777;
        assert_eq!(mode, 0o600, "the file's mode kept");
        assert_eq!(names(&dir), ["longshot_options.ini", "synced.ini"], "no .part left");
        std::fs::set_permissions(&target, std::fs::Permissions::from_mode(0o400)).expect("read-only");
        assert!(write_whole(&link, "vsync=1\n").is_err(), "a read-only file is refused");
        assert_eq!(std::fs::read_to_string(&target).expect("read"), "vsync=2\n", "and kept as it was");
        std::fs::set_permissions(&target, std::fs::Permissions::from_mode(0o600)).expect("writable again");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[cfg(unix)]
    #[test]
    fn a_folder_that_takes_no_new_file_keeps_the_old_file_whole() {
        // (never the sandbox's case: it grants the settings' own folder, a profile's settings/ or the game folder's
        // without one, host/options_path.c; a folder the player made read-only, or a full disk)
        use std::os::unix::fs::PermissionsExt;
        let dir = scratch("folder");
        let file = dir.join("settings.toml");
        std::fs::write(&file, "vsync=0\nfps_counter=2\n").expect("written");
        std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(0o555)).expect("a read-only folder");
        // (as root a read-only folder still takes a file: nothing to check then)
        let held = std::fs::write(dir.join("probe"), "").is_err();
        if held {
            assert!(write_whole(&file, "vsync=1\n").is_err(), "nowhere beside it: not written");
            assert_eq!(std::fs::read_to_string(&file).expect("read"), "vsync=0\nfps_counter=2\n", "kept whole");
            let d = DocOptions::from_text("vsync=0\n", Some(file.clone()), options_store::area_decls(), None, &[]);
            d.set_line("vsync", "1");
            assert!(!d.flush(), "not written");
            assert!(d.unwritten.load(Ordering::Acquire), "said in the log");
            d.set_line("vsync", "0");
            assert!(!d.flush() && d.unwritten.load(Ordering::Acquire), "again not written, and not said again");
            assert_eq!(std::fs::read_to_string(&file).expect("read"), "vsync=0\nfps_counter=2\n", "still whole");
        }
        std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(0o755)).expect("writable again");
        if held {
            assert_eq!(names(&dir), ["settings.toml"], "nothing beside it");
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn no_place_for_the_file_writes_nothing_and_says_so_once() {
        let dir = scratch("nowhere");
        let file = dir.join("gone").join("longshot_options.ini");
        assert!(write_whole(&file, "vsync=1\n").is_err(), "no folder for it");
        assert!(!file.exists() && !dir.join("gone").exists(), "nothing written");
        let d = DocOptions::from_text("vsync=0\n", Some(file.clone()), options_store::area_decls(), None, &[]);
        d.set_line("vsync", "1");
        assert!(!d.flush());
        assert!(d.unwritten.load(Ordering::Acquire), "said in the log");
        d.set_line("vsync", "0");
        assert!(!d.flush(), "again not written (the log said it once)");
        assert_eq!(names(&dir), Vec::<String>::new(), "nothing beside it either");
        std::fs::create_dir_all(dir.join("gone")).expect("a place now");
        d.set_line("vsync", "1");
        assert!(d.flush(), "written once it can be");
        assert!(!d.unwritten.load(Ordering::Acquire), "a later failure is said again");
        let text = std::fs::read_to_string(&file).expect("read");
        let back = settings_file::read(&text, &settings_file::Schema::native()).expect("settings.toml's form");
        assert_eq!(back.doc.value_text("vsync"), Some("1"), "{text}");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_settings_file_not_utf8_is_kept_beside_itself_before_it_is_written_over() {
        let dir = scratch("not-utf8");
        let file = dir.join("settings.toml");
        let bytes = b"[graphics]\nvsync = 1\n# \xff\xfe not UTF-8\n".to_vec();
        std::fs::write(&file, &bytes).expect("written");
        std::fs::write(dir.join("settings.ini"), "vsync=2\n").expect("an old file beside it");
        let d = DocOptions::open(Some(file.clone()), options_store::area_decls(), None, &[]);
        let kept = std::fs::read(dir.join("settings.toml.unreadable")).expect("the unreadable file kept beside itself");
        assert_eq!(kept, bytes, "kept byte for byte");
        assert_ne!(d.file_line("vsync").as_deref(), Some("2"), "the old file is not read over a file that is there");
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// RecompLauncher's `launcher.ini` (recomplauncher.json): a row changed there is set over the file at the next start;
    /// one it writes again unchanged leaves a choice made in the game since as it is; lines of no setting are left out.
    #[test]
    fn a_launcher_s_settings_are_read_over_the_file_when_they_change() {
        let dir = scratch("launcher");
        let file = dir.join("settings.toml");
        let launcher = dir.join(settings_file::LAUNCHER_FILE);
        std::fs::write(&launcher, "fullscreen=1\nvsync=1\nno_such_setting=3\n").expect("written");
        let d = DocOptions::open(Some(file.clone()), options_store::area_decls(), None, &[]);
        assert_eq!(d.file_line("fullscreen").as_deref(), Some("1"));
        assert_eq!(d.file_line("no_such_setting"), None, "no setting's line: left out");
        assert!(d.flush());
        // (the game changes one; the launcher writes the same lines again: the game's choice stays)
        d.set_line("fullscreen", "0");
        assert!(d.flush());
        drop(d);
        let d = DocOptions::open(Some(file.clone()), options_store::area_decls(), None, &[]);
        assert_ne!(d.file_line("fullscreen").as_deref(), Some("1"), "unchanged in the launcher: the game's choice");
        drop(d);
        // (the player changes the row in the launcher: it is set)
        std::fs::write(&launcher, "fullscreen=1\nvsync=0\n").expect("written");
        let d = DocOptions::open(Some(file.clone()), options_store::area_decls(), None, &[]);
        assert_eq!(d.file_line("vsync").as_deref(), Some("0"), "changed in the launcher: set");
        assert_ne!(d.file_line("fullscreen").as_deref(), Some("1"), "still the game's");
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// The Xbox app's file (xbox/app/profiles.cpp, each mode's lines): every line is a setting's and is taken as it is, in a
    /// start with no settings yet; with the preset's own rows, as nothing works them out from the preset's line alone.
    #[test]
    fn the_xbox_apps_lines_are_the_games_settings() {
        let source = concat!(env!("CARGO_MANIFEST_DIR"), "/../../../xbox/app/profiles.cpp");
        let source = std::fs::read_to_string(source).expect("xbox/app/profiles.cpp");
        let mut modes = 0;
        for part in source.split("{{\"quality_preset\", ").skip(1) {
            modes += 1;
            let part = format!("{{{{\"quality_preset\", {}", part.split("}},").next().unwrap_or_default());
            let words: Vec<&str> = part.split('"').skip(1).step_by(2).collect();
            let lines: Vec<(&str, &str)> = words.chunks(2).map(|w| (w[0], w[1])).collect();
            let dir = scratch(&format!("xbox-{modes}"));
            let text: String = lines.iter().map(|(k, v)| format!("{k}={v}\n")).collect();
            std::fs::write(dir.join(settings_file::LAUNCHER_FILE), text).expect("written");
            let file = dir.join("settings.toml");
            for start in ["the first start", "the next"] {
                let d = DocOptions::open(Some(file.clone()), options_store::area_decls(), None, &[]);
                for (k, v) in &lines {
                    let decl = d.decl(k).unwrap_or_else(|| panic!("{k} is no setting"));
                    match d.line(k) {
                        Some(line) => assert_eq!(line, *v, "{k} at {start}"),
                        None => assert!(settings_file::is_default(k, decl, v), "{k} at {start}: its default, not {v}"),
                    }
                }
                assert_eq!(d.flush(), start == "the first start", "{start}: written once");
            }
            assert!(
                std::fs::read_to_string(&file).expect("the file").contains("launcher_read = "),
                "Reset defaults' line"
            );
            let keys = crate::engine_rules::PRESET_KEYS;
            assert!(
                keys.iter().chain(&["memory_budget"]).all(|k| lines.iter().any(|l| l.0 == *k)),
                "a preset's row missing"
            );
            let _ = std::fs::remove_dir_all(&dir);
        }
        assert_eq!(modes, 2);
    }

    /// A record an older Longshot made of the launcher's file holds the preset by its number: the same choice, so the
    /// one made in the game since stays.
    #[test]
    fn a_launcher_s_preset_recorded_by_its_number_does_not_overwrite_the_games_choice() {
        let _ = api::reshade::publish(api::reshade::list(crate::reshade_presets::packs(Vec::new())));
        let dir = scratch("launcher-preset");
        let file = dir.join("settings.toml");
        std::fs::write(dir.join(settings_file::LAUNCHER_FILE), "reshade_preset=7\n").expect("written");
        let d = DocOptions::open(Some(file.clone()), options_store::area_decls(), None, &[]);
        // (as an older Longshot left it: the number recorded, another preset chosen in the game since)
        d.set_line(settings_file::LAUNCHER_READ, "reshade_preset=7");
        d.set_line("reshade_preset", "system/reshade-presets:cool");
        assert!(d.flush());
        drop(d);
        let d = DocOptions::open(Some(file), options_store::area_decls(), None, &[]);
        assert_eq!(d.file_line("reshade_preset").as_deref(), Some("system/reshade-presets:cool"));
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_settings_file_that_cannot_be_read_is_never_written_this_run() {
        let dir = scratch("unread");
        let file = dir.join("settings.toml");
        // (a folder where the file is: read fails with another error than "not there", even as root)
        std::fs::create_dir(&file).expect("a folder in its place");
        std::fs::write(dir.join("settings.ini"), "vsync=2\n").expect("an old file beside it");
        let d = DocOptions::open(Some(file.clone()), options_store::area_decls(), None, &[]);
        assert_ne!(d.file_line("vsync").as_deref(), Some("2"), "nothing read: the old file is not taken over it");
        assert!(d.path.is_none(), "never written this run");
        d.set_line("vsync", "1");
        assert!(!d.flush(), "a change is not written");
        assert!(file.is_dir(), "left as it was");
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// The published snapshots the run holds with `volume` at `v`.
    fn held_at(v: i32) -> usize {
        lock(&RING).iter().filter(|b| b.volume == v).count()
    }

    #[test]
    fn a_snapshot_a_reader_took_stays_valid_whatever_changes_follow() {
        let d = doc("", &[]);
        let values = (1..20).map(|i| i * 5); // (Volume's stops but its default, 100, which other tests' snapshots hold)
        for v in values.clone() {
            d.set_line("volume", &v.to_string());
        }
        // (a C reader may still hold any pointer game_settings handed out: none is freed in the run; the allocator
        // reuses a freed one's address, so the held boxes are counted, not the pointers compared)
        for v in values {
            assert!(held_at(v) >= 1, "the snapshot of volume={v} freed while a reader may hold it");
        }
        // (the same values again publish no new one: a run holds one snapshot per distinct set of values)
        d.set_line("volume", "45");
        assert_eq!(held_at(45), 1, "an unchanged snapshot is held once");
        assert_eq!(d.snapshot().volume, 45);
        // (game_settings is the run's last publish, which a test beside this one may have made: held, not compared)
        // SAFETY: the published snapshot is never freed in the run.
        let last = unsafe { game_settings().as_ref() }.map(|s| s.volume);
        assert!(last.is_some_and(|v| held_at(v) >= 1), "game_settings hands out a held snapshot");
    }

    #[test]
    fn a_write_racing_another_never_moves_an_older_text_over_a_newer() {
        // (the ls-options writer thread and game_shutdown's flush, or the menu's save now: the first has taken the
        // file's text and is paused before its write; the second writes a newer one meanwhile)
        let dir = scratch("race");
        let file = dir.join("settings.toml");
        let d = Arc::new(DocOptions::from_text("", Some(file.clone()), options_store::area_decls(), None, &[]));
        let (go, wait) = std::sync::mpsc::channel::<()>();
        let wait = Mutex::new(Some(wait));
        let at = file.clone();
        *lock(&BEFORE_WRITE) = Some(Box::new(move |p: &Path| {
            if p == at
                && let Some(w) = lock(&wait).take()
            {
                let _ = w.recv_timeout(Duration::from_millis(300)); // (paused until the newer write is done, or a while)
            }
        }));
        d.set_line("volume", "5");
        let first = {
            let d = Arc::clone(&d);
            std::thread::spawn(move || d.flush())
        };
        std::thread::sleep(Duration::from_millis(50)); // (the first has its text and waits)
        d.set_line("volume", "10");
        let second = {
            let d = Arc::clone(&d);
            std::thread::spawn(move || d.flush())
        };
        std::thread::sleep(Duration::from_millis(50));
        let _ = go.send(());
        first.join().expect("the first writer");
        second.join().expect("the second writer");
        *lock(&BEFORE_WRITE) = None;
        let text = std::fs::read_to_string(&file).expect("read");
        assert_eq!(text, d.file_text(), "the file is the last change's, never an older text moved over it");
        assert_eq!(names(&dir), ["settings.toml"], "no .part left");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn the_snapshots_generation_moves_on() {
        let d = doc("", &[]);
        let a = d.snapshot().generation;
        assert!(d.snapshot().generation > a);
    }

    /// The FROZEN keys of `tests/test_menu_ini_keys.py` (each `"key": ...` line of its FROZEN table).
    fn frozen() -> Vec<String> {
        ini_keys("FROZEN")
    }

    /// The keys of a table of `tests/test_menu_ini_keys.py` (each `"key": ...` line of it): FROZEN, RETIRED.
    fn ini_keys(table: &str) -> Vec<String> {
        let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../tests/test_menu_ini_keys.py");
        let src = std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("{}: {e}", path.display()));
        let at = src.find(&format!("\n{table} = {{")).unwrap_or_else(|| panic!("{table}"));
        let body = &src[at..at + src[at..].find("\n}").unwrap_or_else(|| panic!("{table}'s end"))];
        body.lines().filter_map(|l| l.trim().strip_prefix('"')?.split_once("\":").map(|(k, _)| k.to_owned())).collect()
    }

    #[test]
    fn a_file_of_every_frozen_key_is_read_and_written_back_byte_identical() {
        let decls = options_store::area_decls();
        let frozen = frozen();
        let mut text = String::new();
        let mut held = 0;
        for d in &decls {
            // (a view's and the language's lines are not values read_values keeps: their own code writes them)
            let kept = !matches!(
                d.native.codec,
                api::settings::Codec::View | api::settings::Codec::Language | api::settings::Codec::OutputText
            );
            // (a text's line, Auto (this PC)'s fingerprints and steps, is kept as it is: written below)
            let text_kind = matches!(d.kind, api::settings::SettingKind::Text { .. });
            if d.store != Store::Options || !kept || text_kind || !frozen.iter().any(|k| *k == d.key) {
                continue;
            }
            // (an old absolute fog value beside its percentage, which this file holds too: let go as the file is read,
            // #3241's fog_profiles::discard_replaced, so never written back)
            if fog_profiles::percent_key(&d.key).is_some() {
                continue;
            }
            let saved = &options_store::read_values(&OptionsDoc::default(), std::slice::from_ref(d))[d.key.as_ref()];
            match saved {
                Saved::Size(..) => text.push_str(&format!("{}=3840x2160\n", d.key)),
                Saved::Int(n) => text.push_str(&format!("{}={n}\n", d.key)),
                Saved::Device(n, _) if d.native.codec.has_line() => text.push_str(&format!("{}={n}\n", d.key)),
                Saved::Device(..) => continue,
                Saved::Preset(_, id) => text.push_str(&format!("{}={id}\n", d.key)),
                Saved::Key(vk) => text.push_str(&format!("{}={}\n", d.key, key_names::name(*vk).unwrap_or_default())),
            }
            held += 1;
        }
        // (the rest of FROZEN is the optional system mods' own settings, a mod's line like any, and a few that are not
        // the options file's values: each is still some built-in mod's declaration)
        assert!(held > 70, "the area mods hold FROZEN's engine keys ({held})");
        let mods = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../mods");
        let manifests: Vec<String> = std::fs::read_dir(&mods)
            .expect("game/mods")
            .filter_map(|e| {
                let f = api::manifest::file::read(&e.ok()?.path(), 1 << 20).ok()??;
                String::from_utf8(f.text).ok()
            })
            .collect();
        let declared = |k: &str| manifests.iter().any(|m| api::manifest::native::declares(m, k));
        // (a retired key, discord_status and the old Rayleigh fog keys (#3241): no mod declares it any more)
        let retired = ini_keys("RETIRED");
        assert!(retired.iter().any(|k| k == "discord_status"), "RETIRED's keys are read: {retired:?}");
        let unknown: Vec<&String> = frozen.iter().filter(|k| !declared(k) && !retired.contains(k)).collect();
        assert!(unknown.is_empty(), "FROZEN keys no built-in mod declares: {unknown:?}");
        text.push_str(
            "audio_output_device_id={0.0.1.00000000}.{abc}\naudio_output_device_name=Speakers\nfullscreen_monitor_id=DISPLAY2\n\
             fullscreen_monitor_name=LG\nmicrophone_device=USB Mic\ngpu_device_id=10de:2204\n\
             auto_for=00ab00cd00ef0012\nauto_tuned=00ab00cd00ef0012\nauto_steps=2,1\noptions_version=9\n\
             pad_a=1,2\ntoggle_a=0\nkey_a=65,0\ntoggle_sprint=1\nsprint_auto_bind=3\nfrom_a_mod=hello\n",
        );
        for key in ["autosave:", "amd_anti-lag_2", "output_res", "menu_size", "frame_rate_cap"] {
            assert!(text.lines().any(|l| l.starts_with(&format!("{key}="))), "{key}");
        }
        let d = doc(&text, &[]);
        assert!(!d.dirty.load(Ordering::Acquire), "nothing to move");
        assert_eq!(d.text(), text);
    }

    #[test]
    fn an_old_version_file_is_moved_and_owes_a_write() {
        let d = DocOptions::from_text(
            "options_version=3\nmenu_shortcut=0\nultrawide=0\ndescriptor_reuse=0\ntoggle_sprint=0\nmenu_size=0\n",
            None,
            options_store::area_decls(),
            Some(1.5),
            &[],
        );
        for line in [
            "options_version=9",
            "menu_shortcut=2",
            "ultrawide=1",
            "descriptor_reuse=1",
            "toggle_sprint=1",
            "menu_size=2",
        ] {
            assert!(has_line(&d, line), "{line} in {}", d.text());
        }
        assert!(d.dirty.load(Ordering::Acquire));
        let new = doc("", &[]);
        assert!(!new.text().contains("options_version"), "a first start's file is written by the first change");
    }

    #[test]
    fn the_runs_values_reach_the_snapshot_and_are_never_saved() {
        let mut bad = Vec::new();
        let (cli, _) = crate::run_set::parse("system/graphics:output_res=1920x1080");
        let (set, _) = crate::run_set::parse(
            "system/gameplay:game_speed=0,system/graphics:output_res=640x480,system/graphics:upscaling=9",
        );
        let env = settings_file::overrides(&settings_file::Schema::native(), &cli, &[], &set, &mut bad);
        assert!(bad.len() == 1 && bad[0].contains("upscaling=9"), "a choice past its end is left out: {bad:?}");
        assert!(env.contains(&("output_res".to_owned(), "1920x1080".to_owned())), "--set over LONGSHOT_SET");
        // (a current file: one from before OPTIONS_VERSION is migrated, its version and new defaults written)
        let file = format!("game_speed=1\noutput_res=3840x2160\noptions_version={OPTIONS_VERSION}\n");
        let d = doc(&file, &env);
        let s = d.snapshot();
        assert_eq!(
            (s.game_speed, s.output_res_w, s.output_res_h, s.upscaling),
            (0, 1920, 1080, 0),
            "upscaling=9 left out: the file's"
        );
        assert_eq!(d.line("game_speed").as_deref(), Some("0"), "the service reads the run's value");
        // (the run's own value set again: nothing changes, nothing is written)
        d.set_line("game_speed", "0");
        d.set_line("output_res", "1920x1080");
        assert_eq!(d.text(), file.as_str());
        assert!(!d.dirty.load(Ordering::Acquire));
        // (another value, the player's: the switch's layer comes off it, and the player's is saved)
        d.set_line("game_speed", "1");
        assert_eq!(d.snapshot().game_speed, 1);
        d.set_line("game_speed", "0");
        assert!(has_line(&d, "game_speed=0"), "now the player's");
        assert_eq!(d.snapshot().output_res_w, 1920, "the other switches still hold");
        assert!(has_line(&d, "output_res=3840x2160"));
    }

    #[test]
    fn the_dlss5_preset_keeps_the_custom_set_and_leaves_the_quality_preset_alone() {
        let d = doc("quality_preset=3\n", &[]);
        d.set_line("dlss5_detail", "100");
        assert!(has_line(&d, "dlss5_preset=1"), "Custom: {}", d.text());
        assert!(d.line("dlss5_custom").is_some_and(|t| t.contains("detail:100")), "{}", d.text());
        assert!(has_line(&d, "quality_preset=3"), "a DLSS 5 row is no Quality preset's");
        d.set_line("dlss5_preset", "0");
        assert_eq!(d.line("dlss5_detail").as_deref().map(options_store::atoi), Some(164), "Default's value");
        assert_eq!(d.snapshot().dlss5_detail, 164, "the renderer given it");
        d.set_line("dlss5_preset", "1");
        assert_eq!(d.snapshot().dlss5_detail, 100, "Custom gives the set back");
    }

    #[test]
    fn a_preset_chosen_in_the_game_sets_its_rows_and_a_row_changed_makes_it_custom() {
        let d = doc("quality_preset=0\nresolution=3\nupscaling=0\nsharpness=0\n", &[]);
        d.set_line("quality_preset", "2");
        for line in
            ["resolution=2", "upscaling=2", "sharpness=30", "frame_pacing=1", "handheld_profile=0", "memory_budget=2"]
        {
            assert!(has_line(&d, line), "{line} in {}", d.text());
        }
        d.set_line("sharpness", "50");
        assert!(has_line(&d, "quality_preset=0"), "Custom");
        assert!(has_line(&d, "memory_budget=2"), "the preset it came from kept");
        d.set_line("quality_preset", "4");
        d.set_line("vsync", "1");
        assert!(has_line(&d, "quality_preset=4"), "V-Sync is no preset's row");
    }

    #[test]
    fn a_launchers_game_language_is_set_by_its_code() {
        let dir = std::env::temp_dir().join(format!("longshot-launcher-language-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("dir");
        let file = dir.join("settings.toml");
        std::fs::write(&file, "[\"system/interface\"]\ngame_language = \"ja\"\n").expect("file");
        std::fs::write(dir.join(settings_file::LAUNCHER_FILE), "game_language=IT\n").expect("launcher's");
        let d = DocOptions::open(Some(file), options_store::area_decls(), None, &[]);
        assert_eq!(d.line("game_language").as_deref(), Some("it"));
        assert_eq!(d.snapshot().game_language, 6);
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// The Xbox app's Performance overlay row (xbox/app/profiles.cpp game_settings): the FPS counter and its load lines.
    #[test]
    fn the_xbox_apps_overlay_turns_on_the_counter_and_its_load_lines() {
        let dir = scratch("launcher-overlay");
        let file = dir.join("settings.toml");
        std::fs::write(dir.join(settings_file::LAUNCHER_FILE), "fps_counter=1\nfps_counter_load=1\n").expect("written");
        for start in ["the first start", "the next"] {
            let d = DocOptions::open(Some(file.clone()), options_store::area_decls(), None, &[]);
            assert_eq!(d.line("fps_counter").as_deref(), Some("1"), "{start}");
            assert_eq!(d.line("fps_counter_load").as_deref(), Some("1"), "{start}");
            let _ = d.flush();
        }
        // (in the counter's own table, where it looks for them)
        let written = std::fs::read_to_string(&file).expect("the file");
        let own = written.split("[\"system/fps-counter\"]").nth(1).expect("the counter's table");
        let own = own.split("\n[").next().unwrap_or_default();
        assert!(own.contains("fps_counter = ") && own.contains("fps_counter_load = "), "{written}");
        // (turned off in the game: the launcher's unchanged file does not turn it on again)
        let d = DocOptions::open(Some(file.clone()), options_store::area_decls(), None, &[]);
        d.set_line("fps_counter_load", "0");
        assert!(d.flush());
        drop(d);
        let d = DocOptions::open(Some(file), options_store::area_decls(), None, &[]);
        assert_eq!(d.line("fps_counter_load").as_deref(), Some("0"), "the game's choice stays");
        let _ = std::fs::remove_dir_all(&dir);
    }
}
