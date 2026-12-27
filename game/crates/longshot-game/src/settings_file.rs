//! The player's settings file, `settings.toml` in the profile's `settings/` folder (#2434): the lines the game keeps
//! ([`OptionsDoc`], which the renderer and the host still read as `key=text`) written as TOML, one table per mod.
//!
//! ```toml
//! ["system/graphics"]
//! vsync = "on"
//! sharpness = 40
//! output_res = "2560x1440"
//!
//! [lines]
//! pad_a = "1,2"
//! ```
//!
//! - **Grouped by mod id.** Each setting under the mod that declares it (the built-in mods' from their manifests, a
//!   script mod's from the settings service, [`api::settings::OptionsFile::owned_by`], or the table the file had it
//!   in); the lines no mod declares (the controls' `pad_` and `key_` lines, the renderer's own) under `[lines]`. A mod
//!   id always holds a `/`: no mod's table is `lines`.
//! - **Only what differs.** A setting at its declared default, or at what the Quality preset chosen sets
//!   ([`preset_fill`]), has no line: a default changed in a later Longshot reaches every player who never chose it.
//! - **Choices by name**: a choice's label as a name (`"Auto (this PC)"` is `auto-this-pc`, [`name_of`]), toggles as
//!   `true` and `false`, numbers as numbers. A choice whose list comes from the PC (the devices) stays a number.
//! - **Invalid is the default.** A value that is not one of its setting's (a choice's name no longer in its list, a
//!   number for a toggle) is left out, said in the log, and the setting reads its default; a mod or key the game does
//!   not know is kept as it is, for the mod's next start.
//!
//! The layers over it, highest first (the run's alone, never written): the game's `--set` and `--settings`, then
//! `LONGSHOT_SET` ([`overrides`], `<mod id>:<key>=<value>` as [`crate::run_set`] reads it); then this file; then the
//! Quality preset's rows; then the defaults.

use std::collections::BTreeMap;

use api::settings::{Codec, SettingDecl, SettingKind, Store};
use toml::{Table, Value};

use crate::engine_rules::{self, AutoChoice};
use crate::options_store::{self, OptionsDoc};

/// The file's name, in the profile's `settings/` folder (launcher_profile::SETTINGS; the builder chooses the file,
/// build_core::settings_folder, and says it in `hello`).
pub const FILE: &str = "settings.toml";
/// The files a Longshot before it kept the same lines in, beside it (the profile's `settings.ini`; without a profile
/// the game folder's `longshot_options.ini`): read once, when there is no `settings.toml` yet, and left as they are.
pub const OLD_FILES: [&str; 2] = ["settings.ini", "longshot_options.ini"];
/// A launcher's settings, beside the file (launcher_profile::SETTINGS_LAUNCHER): `key=value` lines in the old files'
/// form, which RecompLauncher writes before each start (recomplauncher.json `config`), since it cannot write this
/// file's quoted tables. Read at each start (`DocOptions::open`): a line whose value changed since the start that last
/// read it is set over the file's, so the launcher's rows work and a choice made in the game stays until the player
/// changes that row in the launcher. Never written by the game.
pub const LAUNCHER_FILE: &str = "launcher.ini";
/// The `[lines]` line that records the launcher file's lines as last read (`key=value` each, `;` between them).
pub const LAUNCHER_READ: &str = "launcher_read";
/// The table of the lines no mod declares.
pub const LINES: &str = "lines";
/// Lines never written: `options_version` (the old file's form; the game's lines always say the current one) and the
/// build's `compile_shaders` (the game folder's own file).
const NOT_KEPT: [&str; 2] = ["options_version", "compile_shaders"];

/// The file's first lines.
const HEADER: &str = "# Longshot's settings for this profile: only what differs from the defaults, each under the mod \
                      whose setting it is.\n# The game writes this file; edit it while the game is closed. \
                      `longshot --list-settings` lists every setting and its values.\n\n";

/// Whose line a key is: its mod, and its setting's declaration (`None` for a line that goes with one, a device's
/// id or name).
#[derive(Debug, Clone)]
pub struct Owner {
    /// The mod's id.
    pub mod_id: String,
    /// The setting, `None` for a line of one's.
    pub decl: Option<SettingDecl>,
}

/// The lines the game knows the owners of, by line key.
#[derive(Debug, Clone, Default)]
pub struct Schema {
    by_line: BTreeMap<String, Owner>,
    /// A setting's lines before (its declaration's `renamedFrom`), by (mod id, old line): its line now.
    renamed: BTreeMap<(String, String), String>,
}

impl Schema {
    /// The built-in mods' settings kept in the file.
    #[must_use]
    pub fn native() -> Self {
        Self::of(
            crate::registry::NATIVE_MODS
                .iter()
                .flat_map(|m| m.manifest().settings.iter().map(move |d| (m.manifest().id.to_string(), d.clone()))),
        )
    }

    /// These mods' settings (mod id, declaration), the ones kept in the file.
    pub fn of(decls: impl IntoIterator<Item = (String, SettingDecl)>) -> Self {
        let mut by_line = BTreeMap::new();
        let mut renamed = BTreeMap::new();
        for (mod_id, d) in decls {
            if d.store != Store::Options || matches!(d.native.codec, Codec::View | Codec::OutputText) {
                continue;
            }
            if let Some((id_key, name_key)) = options_store::device_lines(d.native.codec) {
                for k in std::iter::once(id_key).chain(name_key) {
                    by_line.insert(k.to_owned(), Owner { mod_id: mod_id.clone(), decl: None });
                }
            }
            if d.native.codec == Codec::Language {
                // (the game's language, `game_language=<code>` (#2794): a line of its mod's, the code as it is)
                by_line
                    .insert(options_store::GAME_LANGUAGE_LINE.to_owned(), Owner { mod_id: mod_id.clone(), decl: None });
            }
            let line = d.native.codec.binding_line(&d.key).unwrap_or_else(|| d.key.to_string());
            if d.native.codec.has_line() || d.native.codec == Codec::Binding {
                for old in &d.renamed_from {
                    let old_line = d.native.codec.binding_line(old).unwrap_or_else(|| old.clone());
                    renamed.entry((mod_id.clone(), old_line)).or_insert_with(|| line.clone());
                }
                by_line.insert(line, Owner { mod_id, decl: Some(d) });
            }
        }
        Self { by_line, renamed }
    }

    /// The owner of `line`, `None` for a line no mod declares.
    #[must_use]
    pub fn owner(&self, line: &str) -> Option<&Owner> {
        self.by_line.get(line)
    }

    /// The line now of mod `mod_id`'s line `old` from before a rename (`renamedFrom`), `None` when it is no old one.
    #[must_use]
    pub fn renamed(&self, mod_id: &str, old: &str) -> Option<&str> {
        self.renamed.get(&(mod_id.to_owned(), old.to_owned())).map(String::as_str)
    }

    /// Mod `mod_id`'s setting `key`: its line and declaration.
    #[must_use]
    pub fn find(&self, mod_id: &str, key: &str) -> Option<(&str, &Owner)> {
        self.by_line
            .iter()
            .find(|(line, o)| {
                o.decl.is_some()
                    && mod_id == o.mod_id
                    && (line.as_str() == key || o.decl.as_ref().is_some_and(|d| d.key == key))
            })
            .map(|(l, o)| (l.as_str(), o))
    }

    /// Every setting, in the mods' order of ids.
    pub fn settings(&self) -> impl Iterator<Item = (&str, &str, &SettingDecl)> {
        let mut all: Vec<_> =
            self.by_line.iter().filter_map(|(l, o)| Some((o.mod_id.as_str(), l.as_str(), o.decl.as_ref()?))).collect();
        all.sort_by(|a, b| (a.0, a.1).cmp(&(b.0, b.1)));
        all.into_iter()
    }
}

/// A choice's label as the file names it (`api::settings::choice_name`).
#[must_use]
pub fn name_of(label: &str) -> String {
    api::settings::choice_name(label)
}

/// A choice setting's names, `None` when it keeps a number (`SettingDecl::choice_names`).
#[must_use]
pub fn choice_names(d: &SettingDecl) -> Option<Vec<String>> {
    d.choice_names()
}

/// Whether a setting's line is left out at its default (a value the game reads by its declaration alone).
fn defaults_known(d: &SettingDecl) -> bool {
    matches!(d.kind, SettingKind::Toggle | SettingKind::Choice { .. } | SettingKind::Slider { .. })
        || matches!(d.native.codec, Codec::Size | Codec::Preset)
}

/// Whether `text` is the setting's default as the game reads it.
pub(crate) fn is_default(line: &str, d: &SettingDecl, text: &str) -> bool {
    // (a mod's theme that is not there reads as the default, but its line is kept)
    if d.native.codec == Codec::Theme {
        return text.trim() == "0";
    }
    let one = OptionsDoc::parse(&format!("{line}={text}\n"));
    let read = |doc: &OptionsDoc| options_store::read_values(doc, std::slice::from_ref(d)).remove(d.key.as_ref());
    defaults_known(d) && read(&one).is_some() && read(&one) == read(&OptionsDoc::default())
}

/// A line's text as the file writes it, by its setting's declaration.
#[must_use]
pub fn encode(d: &SettingDecl, text: &str) -> Value {
    if d.native.codec == Codec::Theme {
        return Value::String(api::themes::file_value(text));
    }
    if d.native.codec == Codec::Size {
        let (w, h) = options_store::parse_size(text);
        return Value::String(format!("{w}x{h}"));
    }
    if d.native.codec == Codec::Preset {
        return Value::String(api::reshade::canonical(text));
    }
    if matches!(d.kind, SettingKind::Toggle) || d.native.codec == Codec::Binding {
        return Value::Boolean(options_store::atoi(text) != 0);
    }
    if let Some(names) = choice_names(d) {
        let i = options_store::atoi(text) - d.native.first;
        if let Some(n) = usize::try_from(i).ok().and_then(|i| names.get(i)) {
            return Value::String(n.clone());
        }
    }
    match d.kind {
        SettingKind::Choice { .. } | SettingKind::Slider { .. } => Value::Integer(options_store::atoi(text)),
        _ => raw(text),
    }
}

/// A value in the file as its setting's line, `Err` with why when it is none of the setting's.
pub fn decode(d: &SettingDecl, v: &Value) -> Result<String, String> {
    if d.native.codec == Codec::Theme {
        return match v {
            Value::String(s) => api::themes::line_from_file(s),
            _ => Err("not a theme's name, nor a mod's \"<mod>:<theme>\"".to_owned()),
        };
    }
    let toggle = matches!(d.kind, SettingKind::Toggle) || d.native.codec == Codec::Binding;
    if d.native.codec == Codec::Preset {
        // (an id or a name; a number or a name from before presets were files)
        return match v {
            Value::String(s) => Ok(api::reshade::canonical(s)),
            Value::Integer(n) => Ok(api::reshade::canonical(&n.to_string())),
            _ => Err("not a preset's id".to_owned()),
        };
    }
    match v {
        Value::Boolean(b) if toggle => Ok(if *b { "1" } else { "0" }.to_owned()),
        Value::Boolean(_) => Err("on or off for a setting that is not a toggle".to_owned()),
        Value::Integer(_) if toggle => Err("a number for a toggle (true or false)".to_owned()),
        Value::Integer(n) => match d.kind {
            SettingKind::Choice { .. } if choice_names(d).is_some() => {
                Err("a number for a choice (its name)".to_owned())
            }
            _ => in_range(d, *n),
        },
        Value::Float(f) if matches!(d.kind, SettingKind::Number { .. }) => Ok(f.to_string()),
        Value::String(s) if d.native.codec == Codec::Size => {
            let (w, h) = options_store::parse_size(s);
            if (w, h) == (0, 0) && s.trim() != "0x0" {
                return Err(format!("\"{s}\" is not a size (<width>x<height>)"));
            }
            Ok(format!("{w}x{h}"))
        }
        Value::String(s) => match choice_names(d) {
            Some(names) => names
                .iter()
                .position(|n| *n == name_of(s))
                .map(|i| (d.native.first + i64::try_from(i).unwrap_or(0)).to_string())
                .ok_or_else(|| format!("\"{s}\" is not one of its choices ({})", names.join(", "))),
            None if toggle => match s.to_ascii_lowercase().as_str() {
                "on" | "yes" | "1" => Ok("1".to_owned()),
                "off" | "no" | "0" => Ok("0".to_owned()),
                _ => Err(format!("\"{s}\" for a toggle (true or false)")),
            },
            None if matches!(d.kind, SettingKind::Choice { .. } | SettingKind::Slider { .. }) => {
                s.trim().parse::<i64>().map_err(|_| format!("\"{s}\" for a number")).and_then(|n| in_range(d, n))
            }
            None => Ok(s.clone()),
        },
        _ => Err("not a value of a setting".to_owned()),
    }
}

/// A choice's or a slider's line value `n` as its text, `Err` when it is past the choices (the setting's first and
/// one a choice; a choice whose options the PC fills in has no end known here) or the slider's ends.
fn in_range(d: &SettingDecl, n: i64) -> Result<String, String> {
    if matches!(d.kind, SettingKind::Slider { .. })
        && let Some(field) = crate::fog_profiles::get(&d.key)
    {
        return Ok(field.normalized(n));
    }
    match &d.kind {
        SettingKind::Slider { lo, hi, .. } if !(*lo..=*hi).contains(&n) => Err(format!("{n} is not from {lo} to {hi}")),
        SettingKind::Choice { choices, .. } => {
            let count = i64::try_from(choices.len()).unwrap_or(i64::MAX);
            let first = d.native.first;
            // (its own options are the list's start alone when it goes on with the PC's: the Menu language's is "Auto")
            let ends = count > 0 && d.native.choices_from.is_none();
            if n < first || (ends && n - first >= count) {
                Err(format!("choice {} is not one of its {count}", n - first))
            } else {
                Ok(n.to_string())
            }
        }
        _ => Ok(n.to_string()),
    }
}

/// A line no mod declares, as the file writes it: a whole number as one, any other text as text.
fn raw(text: &str) -> Value {
    match text.parse::<i64>() {
        Ok(n) if n.to_string() == text => Value::Integer(n),
        _ => Value::String(text.to_owned()),
    }
}

/// A line no mod declares, from the file.
fn unraw(v: &Value) -> Option<String> {
    match v {
        Value::String(s) => Some(s.clone()),
        Value::Integer(n) => Some(n.to_string()),
        Value::Boolean(b) => Some(if *b { "1" } else { "0" }.to_owned()),
        Value::Float(f) => Some(f.to_string()),
        _ => None,
    }
}

/// The game language's text in the file as its code. Nightlies 1007 to 1022 wrote the Game language row's number
/// (`game_language = 6` for `it`): one of the game's languages by it, `None` for Auto (0) or past them (a mod's, whose
/// place depended on the mods on then). Any other text as it is.
fn language_code(text: String) -> Option<String> {
    match text.trim().parse::<i64>() {
        Err(_) => Some(text),
        Ok(n) => {
            let i = usize::try_from(n.checked_sub(1)?).ok()?;
            options_store::GAME_LANGUAGES.get(i).map(|c| (*c).to_owned())
        }
    }
}

/// The lines the Quality preset in `doc` sets, which the file leaves out when they are at them: a tier's rows as any
/// PC reads them (no upscaler known, no Auto (this PC) choice), so the same lines come back at every start.
#[must_use]
pub fn preset_fill(doc: &OptionsDoc) -> BTreeMap<String, String> {
    let int = |k: &str| doc.value_text(k).map_or(-1, options_store::atoi);
    let p = int("quality_preset");
    if !(1..=5).contains(&p) {
        return BTreeMap::new();
    }
    engine_rules::preset_lines(p, int("dlss").max(0), |_| false, AutoChoice::default())
        .into_iter()
        .map(|(k, v)| (k.to_owned(), v.to_string()))
        .collect()
}

/// The document as the file's text. `owners`: the mods of the lines the schema does not know (a script mod's, the
/// file's own tables), by line key.
#[must_use]
pub fn write(doc: &OptionsDoc, schema: &Schema, owners: &BTreeMap<String, String>) -> String {
    let fill = preset_fill(doc);
    let mut tables: BTreeMap<String, Table> = BTreeMap::new();
    for key in doc.keys() {
        let Some(text) = doc.value_text(key) else { continue };
        // (a line at what the preset sets, a setting's or an undeclared one's like `memory_budget`: the preset's)
        if NOT_KEPT.contains(&key) || text.contains(['\n', '\r']) || fill.get(key).is_some_and(|f| f == text) {
            continue;
        }
        let (table, value) = match schema.owner(key) {
            Some(Owner { mod_id, decl: Some(d) }) => {
                // (not one the preset sets to another value: with no line it would be the preset's at the next start)
                if is_default(key, d, text) && !fill.contains_key(key) {
                    continue;
                }
                (mod_id.clone(), encode(d, text))
            }
            // (Auto chosen: no line, as none chosen, so the next build puts its own language there)
            Some(_) if key == options_store::GAME_LANGUAGE_LINE && text.trim().is_empty() => continue,
            Some(Owner { mod_id, decl: None }) => (mod_id.clone(), raw(text)),
            None => (owners.get(key).cloned().unwrap_or_else(|| LINES.to_owned()), raw(text)),
        };
        tables.entry(table).or_default().insert(key.to_owned(), value);
    }
    // (the mods' tables by id, the undeclared lines last)
    let lines = tables.remove(LINES);
    let mut all = Table::new();
    for (id, t) in tables {
        all.insert(id, Value::Table(t));
    }
    if let Some(t) = lines {
        all.insert(LINES.to_owned(), Value::Table(t));
    }
    let body = toml::to_string(&all).unwrap_or_default();
    format!("{HEADER}{body}")
}

/// What a file read gives: its lines, the owners of those the schema does not know, and what was left out, for the
/// log.
#[derive(Debug, Default)]
pub struct Read {
    /// The lines.
    pub doc: OptionsDoc,
    /// The tables of the lines the schema does not know, by line key.
    pub owners: BTreeMap<String, String>,
    /// Each value left out, and why.
    pub dropped: Vec<String>,
    /// The lines filled in from the file's Quality preset, not the file's own.
    pub from_preset: Vec<String>,
}

/// The file's text read. `Err`: not TOML (the reason), every setting at its default.
pub fn read(text: &str, schema: &Schema) -> Result<Read, String> {
    let all: Table = text.parse().map_err(|e: toml::de::Error| e.to_string())?;
    let mut out = Read::default();
    let mut lines = String::new();
    for (table, v) in &all {
        let Value::Table(t) = v else {
            out.dropped.push(format!("{table}: a value outside a mod's table"));
            continue;
        };
        for (key, v) in t {
            // (a setting's value under its id before a rename, and none under its id now: read as its own once, and
            // written back under its id)
            let renamed = schema.owner(key).is_none().then(|| schema.renamed(table, key)).flatten();
            if let Some(now) = renamed {
                let Some(Owner { decl: Some(d), .. }) = schema.owner(now) else { continue };
                if t.contains_key(now) || lines.lines().any(|l| l.split_once('=').is_some_and(|(k, _)| k == now)) {
                    continue;
                }
                match decode(d, v) {
                    Ok(text) if !text.contains(['\n', '\r']) => lines.push_str(&format!("{now}={text}\n")),
                    Ok(_) => out.dropped.push(format!("{table}.{key}: not a line the game keeps")),
                    Err(why) => out.dropped.push(format!("{table}.{key} (now {now}): {why}")),
                }
                continue;
            }
            let text = match schema.owner(key) {
                Some(Owner { decl: Some(d), .. }) => match decode(d, v) {
                    Ok(t) => t,
                    Err(why) => {
                        out.dropped.push(format!("{table}.{key}: {why}"));
                        continue;
                    }
                },
                owner => {
                    let Some(t) = unraw(v) else {
                        out.dropped.push(format!("{table}.{key}: not a value of a setting"));
                        continue;
                    };
                    if owner.is_none() && table != LINES {
                        out.owners.insert(key.clone(), table.clone());
                    }
                    if key == options_store::GAME_LANGUAGE_LINE {
                        let Some(code) = language_code(t) else { continue };
                        code
                    } else {
                        t
                    }
                }
            };
            if key.is_empty() || key.contains(['=', '\n', '\r']) || text.contains(['\n', '\r']) {
                out.dropped.push(format!("{table}.{key}: not a line the game keeps"));
                continue;
            }
            lines.push_str(&format!("{key}={text}\n"));
        }
    }
    out.doc = OptionsDoc::parse(&lines);
    for (k, v) in preset_fill(&out.doc) {
        if out.doc.value_text(&k).is_none() {
            out.doc.set(&k, &v);
            out.from_preset.push(k);
        }
    }
    Ok(out)
}

/// The run's settings over the file, highest first: the game's command line's `--set` entries (`cli`), its
/// `--settings` files, then `LONGSHOT_SET`'s (`env`; both by (mod id, key), [`crate::run_set`]), as the lines of the
/// settings the file keeps: `(line, text)`, one per line, the highest's. A value is read as the file's are (a choice
/// by its name or its index, a toggle `1`, `0`, `on`, `off`, `true` or `false`); one that is none of its setting's is
/// left out and said in `bad`. The entries of other settings (a script mod's) are the settings service's alone.
#[must_use]
pub fn overrides(
    schema: &Schema,
    cli: &BTreeMap<(String, String), String>,
    files: &[String],
    env: &BTreeMap<(String, String), String>,
    bad: &mut Vec<String>,
) -> Vec<(String, String)> {
    let mut out: Vec<(String, String)> = Vec::new();
    let put = |out: &mut Vec<(String, String)>, line: &str, text: String| {
        if !out.iter().any(|(l, _)| l == line) {
            out.push((line.to_owned(), text));
        }
    };
    for ((id, key), value) in cli {
        if let Some((l, t)) = one_value(schema, id, key, value, bad) {
            put(&mut out, &l, t);
        }
    }
    for f in files {
        match std::fs::read_to_string(f).map_err(|e| e.to_string()).and_then(|t| read(&t, schema)) {
            Ok(r) => {
                bad.extend(r.dropped.into_iter().map(|d| format!("{f}: {d}")));
                for k in r.doc.keys() {
                    // (the file's own lines: a preset it names sets its own line, never the player's tuned ones)
                    if let Some(t) = r.doc.value_text(k)
                        && !r.from_preset.iter().any(|p| p == k)
                        && schema.owner(k).is_some_and(|o| o.decl.is_some())
                    {
                        put(&mut out, k, t.to_owned());
                    }
                }
            }
            Err(e) => bad.push(format!("{f}: {e}")),
        }
    }
    for ((id, key), value) in env {
        if let Some((l, t)) = one_value(schema, id, key, value, bad) {
            put(&mut out, &l, t);
        }
    }
    out
}

/// Mod `id`'s setting `key` at `value` as its line, `None` when it is none the file keeps (a script mod's: the
/// service's) or `value` is none of its values (said in `bad`).
fn one_value(schema: &Schema, id: &str, key: &str, value: &str, bad: &mut Vec<String>) -> Option<(String, String)> {
    let (line, Owner { decl: Some(d), .. }) = schema.find(id, key)? else { return None };
    let value = value.trim();
    let v = value.parse::<i64>().map_or_else(
        |_| match value {
            "true" => Value::Boolean(true),
            "false" => Value::Boolean(false),
            _ => Value::String(value.trim_matches('"').to_owned()),
        },
        Value::Integer,
    );
    let v = match (&v, &d.kind) {
        // (a number for a toggle: 1 on, 0 off)
        (Value::Integer(n), SettingKind::Toggle) => Value::Boolean(*n != 0),
        // (a choice's index, as LONGSHOT_SET has always taken it: its line is the setting's first plus it)
        (Value::Integer(n), SettingKind::Choice { .. }) => {
            return match in_range(d, d.native.first.saturating_add(*n)) {
                Ok(t) => Some((line.to_owned(), t)),
                Err(why) => {
                    bad.push(format!("{id}:{key}={value}: {why}"));
                    None
                }
            };
        }
        _ => v,
    };
    match decode(d, &v) {
        Ok(t) => Some((line.to_owned(), t)),
        Err(why) => {
            bad.push(format!("{id}:{key}={value}: {why}"));
            None
        }
    }
}

/// `longshot --list-settings`: every setting the file keeps, its name to `--set` it by, its values and its default.
#[must_use]
pub fn list(schema: &Schema) -> String {
    let mut out = String::from("Settings (settings.toml; for one run: --set <mod id>:<key>=<value>, LONGSHOT_SET):\n");
    for (mod_id, _, d) in schema.settings() {
        let default = OptionsDoc::default();
        let values = options_store::read_values(&default, std::slice::from_ref(d));
        let default_text = match values.get(d.key.as_ref()) {
            Some(options_store::Saved::Int(n)) => encode(d, &n.to_string()).to_string(),
            Some(options_store::Saved::Size(w, h)) => format!("\"{w}x{h}\""),
            Some(options_store::Saved::Key(vk)) => format!("\"{}\"", key_names::name(*vk).unwrap_or_default()),
            _ => String::from("-"),
        };
        let kinds = match (&d.kind, choice_names(d)) {
            _ if d.native.codec == Codec::Preset => "off, user or <mod id>:<preset>".to_owned(),
            _ if d.native.codec == Codec::Theme => "modern-dark | classic | modern-blue | <mod>:<theme>".to_owned(),
            (_, Some(names)) => names.join(" | "),
            (SettingKind::Toggle, _) => "true | false".to_owned(),
            (SettingKind::Slider { lo, hi, .. }, _) => format!("{lo} to {hi}"),
            (SettingKind::Choice { choices, .. }, None) => {
                format!("a number from {}", d.native.first)
                    + &if d.native.choices_from.is_some() {
                        String::new()
                    } else {
                        format!(" ({} choices)", choices.len())
                    }
            }
            _ if d.native.codec == Codec::Size => "<width>x<height>".to_owned(),
            _ if d.native.codec == Codec::Preset => "off, user or <mod id>:<preset>".to_owned(),
            _ => "text".to_owned(),
        };
        out.push_str(&format!("{mod_id}:{} = {default_text}    ({kinds}) {}\n", d.key, d.label));
    }
    out
}

#[cfg(test)]
mod tests;
