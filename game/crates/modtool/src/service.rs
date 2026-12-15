//! The source, browse and install operations ([`crate::ops`]): the one implementation the game's channel, `mod
//! serve` and the command line share. [`perform`] answers one, for its caller.
//!
//! The game is untrusted ([`Caller::Game`]): it may not add, remove or reorder sources, add a file, import, collect
//! the store, read another profile or remove from every profile; it installs and updates only by id, configured
//! source, version and content hash, all four given and all matching what the source lists. Every caller installs
//! from configured sources only: a URL is never fetched because a request named it.

use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::time::SystemTime;

use mod_store::ModFiles as _;
use serde_json::{Value, json};

use crate::cx::BuilderCx;
use crate::net::{Net, Watch};
use crate::ops::{
    Caller, DetailsArgs, Event, GcArgs, IdArgs, InstalledArgs, Op, OpError, OrderArgs, PathArgs, Pick, PinArgs,
    RefreshArgs, RemoveArgs, SearchArgs, Sort, SourceAdd, SourceOrder, SourceUrl, SourcesArgs, TagsArgs,
};
use crate::profile::{self, Pin, Profile};
use crate::repo::{self, Release, RepoMod};
use crate::sources::{self, Fetcher, Kind, ModBundle, Origin, Place, Source};

/// What an operation runs with: the builder's context, the network, its request's id, where its events go and
/// whether it was cancelled.
pub struct Env<'a, 'c> {
    /// The builder's context.
    pub cx: &'a BuilderCx<'c>,
    /// The network.
    pub net: Rc<dyn Net>,
    /// The request's id (its events carry it).
    pub id: u64,
    /// Where its events go.
    pub events: &'a dyn Fn(Event),
    /// Whether it was cancelled.
    pub cancelled: &'a dyn Fn() -> bool,
}

impl Env<'_, '_> {
    fn progress(&self, text: &str, done: u64, total: u64) {
        (self.events)(Event::Progress { id: self.id, text: text.to_owned(), done, total });
    }

    fn check(&self) -> Result<(), OpError> {
        if (self.cancelled)() { Err(OpError::new("cancelled", "cancelled")) } else { Ok(()) }
    }

    fn place(&self) -> Place {
        Place::new(&self.cx.cache_dir)
    }

    fn profile_dir(&self) -> Result<PathBuf, OpError> {
        Ok(profile::dir_of(self.cx)?)
    }

    /// The store of source mods, under the builder's cache.
    fn store(&self) -> mod_store::Store {
        mod_store::Store::in_cache(&self.cx.cache_dir)
    }

    /// A fetch's tools, its progress reported as `text`.
    fn with_fetcher<T>(&self, text: &str, f: impl FnOnce(&Fetcher<'_>) -> T) -> T {
        let progress = |done, total| self.progress(text, done, total);
        let watch = Watch { cancelled: self.cancelled, progress: &progress };
        let fetcher = Fetcher { net: &*self.net, scratch: self.place().scratch(), watch: &watch };
        f(&fetcher)
    }
}

/// The mods copied into the profile's `mods/` written into its list before the player's tools switch or move it
/// ([`crate::record_mods`]). What fails here is said by the op that follows, which reads the same file.
fn record_copied(env: &Env<'_, '_>) {
    if let Ok(dir) = env.profile_dir()
        && let Err(e) = crate::record_mods(&dir, &env.cx.cache_dir)
    {
        eprintln!("mods: the copied mods are not written into the list: {e}");
    }
}

/// The ops this module answers, for `caller`; `set_mods` and `request_trust` are the profile layer's.
pub fn perform(caller: Caller, op: Op, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let game = caller == Caller::Game;
    let not_game = |what: &str| -> Result<(), OpError> {
        if game { Err(OpError::refused(format!("the game may not {what}"))) } else { Ok(()) }
    };
    match op {
        Op::Sources(a) => sources_op(&a, env),
        Op::SourceAdd(a) => {
            not_game("add a source")?;
            source_add(&a, env)
        }
        Op::SourceRemove(a) => {
            not_game("remove a source")?;
            source_remove(&a, env)
        }
        Op::SourceOrder(a) => {
            not_game("reorder the sources")?;
            source_order(&a, env)
        }
        Op::Search(a) => search(&a, env),
        Op::Tags(a) => tags(&a, env),
        Op::SourceRefresh(a) => {
            not_game("refresh a source by itself")?;
            source_refresh(&a, env)
        }
        Op::Details(a) => details(&a, env),
        Op::Installed(a) => {
            if a.profile.is_some() {
                not_game("read another profile")?;
            }
            installed(&a, env)
        }
        Op::CheckUpdates(a) => check_updates(&a, env),
        Op::Install(p) => install_fresh(caller, &p, env, false),
        Op::Update(p) => {
            if let Some(v) = pinned_at(env, &p.id) {
                return Err(OpError::refused(format!(
                    "{} is pinned at {v} (mod unpin {} lets updates move it)",
                    p.id, p.id
                )));
            }
            install_fresh(caller, &p, env, true)
        }
        Op::Pin(a) => {
            not_game("pin a mod")?;
            pin(caller, &a, env)
        }
        Op::Enable(_) | Op::Disable(_) if caller == Caller::Game => {
            Err(OpError::refused("the game switches a mod on its Mods tab"))
        }
        Op::Order(a) => {
            not_game("move a mod")?;
            record_copied(env);
            order(&a, env)
        }
        Op::Enable(a) => {
            record_copied(env);
            switch(&a, true, env)
        }
        Op::Disable(a) => {
            record_copied(env);
            switch(&a, false, env)
        }
        Op::Unpin(a) => {
            not_game("unpin a mod")?;
            unpin(&a, env)
        }
        Op::Remove(a) => {
            if a.all_profiles {
                not_game("remove a mod from other profiles")?;
            }
            remove(&a, env)
        }
        Op::AddFile(a) => {
            not_game("add a file")?;
            add_file(&a, env)
        }
        Op::Import(a) => {
            not_game("import mods")?;
            import(&a, env)
        }
        Op::StoreGc(a) => {
            not_game("collect the store")?;
            store_gc(&a, env)
        }
        Op::SetMods(_) | Op::RequestTrust(_) | Op::Resolve(_) => {
            Err(OpError::new("mod_tooling_missing", "the profile layer's op"))
        }
    }
}

impl Source {
    /// The source's name in ops and lists: its URL, with `?path=` for a single mod's folder in a repository.
    #[must_use]
    pub fn spec(&self) -> String {
        match &self.path {
            Some(p) => format!("{}?path={p}", self.url),
            None => self.url.clone(),
        }
    }
}

/// The configured source a request names, or `refused`: a URL that is not one is never fetched.
fn configured<'s>(list: &'s [Source], spec: &str) -> Result<&'s Source, OpError> {
    list.iter()
        .find(|s| s.spec() == spec || (s.path.is_none() && s.url == spec.trim_end_matches('/')))
        .ok_or_else(|| OpError::refused(format!("{spec}: not a configured source (`mod source add` adds one)")))
}

fn source_json(s: &Source, mods: usize) -> Value {
    json!({
        "url": s.spec(), "kind": s.kind.name(), "name": s.name, "key": s.key, "mods": mods,
        "follow_branch": s.follow_branch, "fetched": s.fetched, "error": s.error,
    })
}

fn sources_list(env: &Env<'_, '_>) -> Result<Value, OpError> {
    let place = env.place();
    let list = place.read()?;
    Ok(Value::Array(list.sources.iter().map(|s| source_json(s, place.listing(s).mods.len())).collect()))
}

/// Fetches one source again: its listing replaced; a failure kept in its `error` (the listing before it stays).
/// A note when an `.lsmod`'s content changed.
fn refresh_one(s: &mut Source, env: &Env<'_, '_>) -> Result<Option<String>, OpError> {
    let place = env.place();
    let before = place.listing(s);
    let origin = sources::origin(&s.url, s.path.as_deref())?;
    // (a default repo's key is the built-in one, whatever the file says)
    let key = sources::built_in_key(&s.url, s.path.as_deref()).or_else(|| s.key.clone());
    let got = env.with_fetcher(&format!("fetching {}", s.spec()), |f| {
        f.fetch(&origin, key.as_deref(), s.follow_branch, Some(&before))
    });
    let found = match got {
        Ok(found) if found.kind != s.kind => Err(OpError::new(
            "failed",
            format!("it is a {} now, not a {}: remove it and add it again", found.kind.name(), s.kind.name()),
        )),
        other => other,
    };
    match found {
        Ok(found) => {
            let note = match (&before.content, &found.listing.content) {
                (Some(a), Some(b)) if a != b => Some(format!("{}: its content changed (a new release)", s.spec())),
                _ => None,
            };
            place.write_listing(s, &found.listing)?;
            s.name = found.name;
            s.fetched = Some(sources::now());
            s.error = None;
            Ok(note)
        }
        Err(e) if e.code == "cancelled" => Err(e),
        Err(e) => {
            s.error = Some(format!("{}: {}", e.code, e.text));
            Ok(None)
        }
    }
}

fn refresh_all(env: &Env<'_, '_>) -> Result<Vec<String>, OpError> {
    let place = env.place();
    let mut list = place.read()?;
    let mut notes = Vec::new();
    for s in &mut list.sources {
        env.check()?;
        notes.extend(refresh_one(s, env)?);
    }
    place.write(&list)?;
    Ok(notes)
}

/// Fetches the sources never fetched (a default repo, added without a fetch), once: a failure is kept in its
/// `error`, as a refresh's.
fn fetch_new(env: &Env<'_, '_>) -> Result<(), OpError> {
    let place = env.place();
    let mut list = place.read()?;
    if !list.sources.iter().any(|s| s.fetched.is_none() && s.error.is_none()) {
        return Ok(());
    }
    for s in list.sources.iter_mut().filter(|s| s.fetched.is_none() && s.error.is_none()) {
        env.check()?;
        refresh_one(s, env)?;
    }
    place.write(&list)
}

fn sources_op(a: &SourcesArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    if a.refresh {
        refresh_all(env)?;
    } else {
        fetch_new(env)?;
    }
    sources_list(env)
}

fn source_add(a: &SourceAdd, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let origin = sources::origin(&a.url, a.path.as_deref())?;
    let (url, path) = match &origin {
        Origin::Git { url, path } => (url.clone(), path.clone()),
        Origin::RepoFile(u) | Origin::Package(u) => (u.clone(), None),
    };
    if let Some(k) = &a.accept_key
        && !repo::key_ok(k)
    {
        return Err(OpError::new("bad_args", "accept_key is not an Ed25519 public key in base64"));
    }
    let place = env.place();
    let mut list = place.read()?;
    let at = list.sources.iter().position(|s| s.url == url && s.path == path);
    if at.is_none() && list.sources.len() >= sources::SOURCES_MAX {
        return Err(OpError::new("failed", format!("{} sources at most", sources::SOURCES_MAX)));
    }
    // (the key it is checked with: a default repo's, built in; the one the player accepts now; or, adding, the
    // index's own, shown for the player to accept)
    let built_in = sources::built_in_key(&url, path.as_deref());
    if let (Some(our), Some(k)) = (&built_in, &a.accept_key)
        && our != k
    {
        return Err(OpError::refused(format!("{url}: its key is built in")));
    }
    let key = built_in.or_else(|| a.accept_key.clone());
    let follow = a.follow_branch;
    let found = env.with_fetcher(&format!("fetching {}", a.url), |f| f.fetch(&origin, key.as_deref(), follow, None))?;
    let mods: Vec<&str> = found.listing.mods.iter().map(|m| m.id.as_str()).collect();
    let mut source = Source {
        url,
        path,
        kind: found.kind,
        name: found.name.clone(),
        key: found.key.clone(),
        follow_branch: follow && found.kind == Kind::Mod,
        fetched: Some(sources::now()),
        error: None,
    };
    let mut out = json!({
        "url": source.spec(), "kind": found.kind.name(), "name": found.name, "key": found.key, "mods": mods,
        "from_repo": found.kind == Kind::Repo, "added": false,
    });
    if !a.yes {
        return Ok(out);
    }
    if let Some(i) = at {
        let old = &list.sources[i];
        if old.kind == Kind::Repo && old.key == found.key && a.follow_branch == old.follow_branch {
            return Err(OpError::new("failed", format!("{} is a source already", source.spec())));
        }
        // (the same source again: a new key accepted, or follow the branch switched)
        source.name.clone_from(&found.name);
        list.sources[i] = source.clone();
    } else {
        list.sources.push(source.clone());
    }
    place.write_listing(&source, &found.listing)?;
    place.write(&list)?;
    out["added"] = Value::Bool(true);
    Ok(out)
}

fn source_remove(a: &SourceUrl, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let place = env.place();
    let mut list = place.read()?;
    let s = configured(&list.sources, &a.url)
        .map_err(|_| OpError::new("not_found", format!("{}: no such source", a.url)))?;
    let (spec, dir) = (s.spec(), place.dir_of(s));
    list.sources.retain(|s| s.spec() != spec);
    place.write(&list)?;
    let _ = std::fs::remove_dir_all(dir);
    Ok(json!({}))
}

fn source_order(a: &SourceOrder, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let place = env.place();
    let mut list = place.read()?;
    let mut ordered = Vec::with_capacity(list.sources.len());
    for u in &a.urls {
        let s = configured(&list.sources, u).map_err(|_| OpError::new("bad_args", format!("{u}: no such source")))?;
        if ordered.iter().any(|o: &Source| o.spec() == s.spec()) {
            return Err(OpError::new("bad_args", format!("{u} twice")));
        }
        ordered.push(s.clone());
    }
    if ordered.len() != list.sources.len() {
        return Err(OpError::new("bad_args", "name every source once"));
    }
    list.sources = ordered;
    place.write(&list)?;
    sources_list(env)
}

/// The profile's mods, or none when there is no profile (browsing still works without one).
fn entries_or_none(env: &Env<'_, '_>) -> Vec<profile::Entry> {
    env.profile_dir().and_then(|d| Ok(Profile::read(&d)?.mods().to_vec())).unwrap_or_default()
}

/// The version a profile pins of `id`, when it is a source mod's.
fn pinned(entries: &[profile::Entry], id: &str) -> Option<(String, String)> {
    entries.iter().find(|e| e.id() == id).and_then(|e| match e.pin() {
        Some(Pin::Source { version, hash }) => Some((version, hash)),
        _ => None,
    })
}

fn media(env: &Env<'_, '_>, url: Option<&str>) -> Value {
    let Some(url) = url else { return Value::Null };
    let watch = Watch { cancelled: env.cancelled, progress: &|_, _| {} };
    crate::media::local(&*env.net, &env.cx.cache_dir, url, &watch)
        .map_or(Value::Null, |p| Value::String(p.to_string_lossy().into_owned()))
}

/// How well a mod matches the words (0: not at all): each word must be in its id, name, tags or summary.
fn relevance(m: &RepoMod, text: &str) -> u32 {
    let name = m.name.as_deref().unwrap_or(&m.id).to_lowercase();
    let id = m.id.to_lowercase();
    let summary = m.summary.as_deref().unwrap_or("").to_lowercase();
    let mut score = 0;
    for w in text.split_whitespace().map(str::to_lowercase) {
        score += if name == w || id == w || id.rsplit('/').next() == Some(w.as_str()) {
            8
        } else if name.starts_with(&w) || id.contains(&w) {
            4
        } else if name.contains(&w) {
            3
        } else if m.tags.iter().any(|t| t.to_lowercase() == w) {
            2
        } else if summary.contains(&w) {
            1
        } else {
            return 0;
        };
    }
    score.max(1)
}

fn tags(a: &TagsArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    use std::collections::BTreeMap;
    let place = env.place();
    let list = place.read()?;
    let only = a.source.as_deref().map(|s| configured(&list.sources, s).map(Source::spec)).transpose()?;
    let (mut tags, mut categories) = (BTreeMap::<String, u64>::new(), BTreeMap::<String, u64>::new());
    for o in sources::offered(&place, &list.sources) {
        if only.as_deref().is_some_and(|u| o.source.spec() != u) {
            continue;
        }
        for t in &o.m.tags {
            *tags.entry(t.to_lowercase()).or_default() += 1;
        }
        for c in &o.m.categories {
            *categories.entry(c.to_lowercase()).or_default() += 1;
        }
    }
    let list = |m: BTreeMap<String, u64>| {
        m.into_iter().map(|(name, mods)| json!({"name": name, "mods": mods})).collect::<Vec<_>>()
    };
    Ok(json!({"tags": list(tags), "categories": list(categories)}))
}

fn source_refresh(a: &RefreshArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let place = env.place();
    let mut list = place.read()?;
    let spec = a.url.as_deref().map(|u| configured(&list.sources, u).map(Source::spec)).transpose()?;
    let mut notes = Vec::new();
    for s in &mut list.sources {
        if spec.as_deref().is_some_and(|u| s.spec() != u) {
            continue;
        }
        env.check()?;
        notes.extend(refresh_one(s, env)?);
    }
    place.write(&list)?;
    let mut out = sources_list(env)?;
    if let (Some(u), Value::Array(all)) = (&spec, &mut out) {
        all.retain(|s| s["url"].as_str() == Some(u.as_str()));
    }
    Ok(out)
}

fn search(a: &SearchArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    fetch_new(env)?;
    let place = env.place();
    let list = place.read()?;
    let only = a.source.as_deref().map(|s| configured(&list.sources, s).map(Source::spec)).transpose()?;
    let mut hits: Vec<(u32, sources::Offered)> = sources::offered(&place, &list.sources)
        .into_iter()
        .filter(|o| only.as_deref().is_none_or(|u| o.source.spec() == u))
        .filter(|o| a.tags.iter().all(|t| o.m.tags.iter().any(|x| x.eq_ignore_ascii_case(t))))
        .filter(|o| a.include_unsafe || !sources::newest(&o.m, &o.source).is_some_and(crate::tier::is_unsafe))
        .filter(|o| !a.fits || sources::newest(&o.m, &o.source).and_then(repo::fits) == Some(true))
        .filter_map(|o| {
            let r = if a.text.trim().is_empty() { 1 } else { relevance(&o.m, &a.text) };
            (r > 0).then_some((r, o))
        })
        .collect();
    let name = |o: &sources::Offered| o.m.name.clone().unwrap_or_else(|| o.m.id.clone()).to_lowercase();
    match a.sort {
        Sort::Relevance => hits.sort_by(|x, y| y.0.cmp(&x.0).then_with(|| name(&x.1).cmp(&name(&y.1)))),
        Sort::Name => hits.sort_by_key(|(_, o)| name(o)),
        Sort::Updated => {
            hits.sort_by(|x, y| y.1.m.updated.cmp(&x.1.m.updated).then_with(|| name(&x.1).cmp(&name(&y.1))));
        }
    }
    let per = match a.per_page {
        0 => 50,
        n => n.min(100),
    } as usize;
    let total = hits.len();
    let entries = entries_or_none(env);
    let page: Vec<Value> = hits
        .iter()
        .skip((a.page as usize).saturating_mul(per))
        .take(per)
        .map(|(_, o)| {
            let latest = sources::newest(&o.m, &o.source);
            let have = entries.iter().find(|e| e.id() == o.m.id).map(|e| match e.pin() {
                Some(Pin::Source { version, .. }) => Value::String(version),
                _ => Value::String("manual".into()),
            });
            json!({
                "id": o.m.id, "name": o.m.name.as_deref().unwrap_or(&o.m.id), "summary": o.m.summary,
                "description": o.m.description, "source_code": o.m.source_code, "tags": o.m.tags, "icon": media(env, o.m.icon.as_deref()), "source": o.source.spec(),
                "from_repo": o.source.kind == Kind::Repo,
                "latest": latest.map(|r| json!({"version": r.version, "api": r.api, "sha256": r.sha256})),
                "risk": latest.map(|r| crate::tier::of(r).0), "unsafe": latest.is_some_and(crate::tier::is_unsafe),
                "replaces_game_files": latest.is_some_and(|r| r.replaces_game_files),
                "fits": latest.and_then(repo::fits),
                "licence": latest.and_then(|r| r.licence.clone()), "categories": o.m.categories,
                "installed": have, "clash": o.clash,
            })
        })
        .collect();
    Ok(json!({"total": total, "page": a.page, "mods": page}))
}

/// The mod `id` from the source named (configured) or the first by the player's order, with the other sources
/// that list it.
fn find(env: &Env<'_, '_>, id: &str, source: Option<&str>) -> Result<sources::Offered, OpError> {
    let place = env.place();
    let list = place.read()?;
    let spec = source.map(|s| configured(&list.sources, s).map(Source::spec)).transpose()?;
    let mut found: Option<sources::Offered> = None;
    let mut others = Vec::new();
    for s in &list.sources {
        let Some(m) = place.listing(s).mods.into_iter().find(|m| m.id == id) else { continue };
        if found.is_none() && spec.as_deref().is_none_or(|u| s.spec() == u) {
            found = Some(sources::Offered { source: s.clone(), m, clash: Vec::new() });
        } else {
            others.push(s.spec());
        }
    }
    let mut o = found.ok_or_else(|| OpError::new("not_found", format!("{id}: no configured source offers it")))?;
    o.clash = others;
    Ok(o)
}

/// The packages a mod vendored, as `mod vendor` records them (`vendor/longshot-vendor.json`: `{"packages": [...]}` or a
/// list), each `{name, version, licence, sha256}`.
fn vendored(bytes: Option<Vec<u8>>) -> Vec<Value> {
    let Some(v) = bytes.and_then(|b| serde_json::from_slice::<Value>(&b).ok()) else { return Vec::new() };
    let list = v.get("packages").cloned().unwrap_or(v);
    list.as_array()
        .map(|a| {
            a.iter()
                .map(|p| {
                    json!({"name": p.get("name"), "version": p.get("version"),
                           "licence": p.get("licence").or_else(|| p.get("license")), "sha256": p.get("sha256")})
                })
                .collect()
        })
        .unwrap_or_default()
}

/// A file of a stored version, at most `max` bytes.
fn stored_file(store: &mod_store::Store, id: &str, version: &str, rel: &str, max: u64) -> Option<Vec<u8>> {
    let files = store.open(id, version).ok()?;
    if !files.has(rel) {
        return None;
    }
    files.read(rel, max).ok()
}

fn details(a: &DetailsArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let o = find(env, &a.id, a.source.as_deref())?;
    let store = env.store();
    // (what is known of its files: the version the profile pins, else the newest one the store holds)
    let have = pinned(&entries_or_none(env), &a.id)
        .map(|(v, _)| v)
        .into_iter()
        .chain(o.m.releases.iter().map(|r| r.version.clone()))
        .find(|v| store.record(&a.id, v).ok().flatten().is_some());
    let file = |rel: &str| have.as_deref().and_then(|v| stored_file(&store, &a.id, v, rel, 1 << 20));
    let manifest: Value =
        file(api::manifest::file::NAME).and_then(|b| api::manifest::file::to_value(&b).ok()).unwrap_or(Value::Null);
    let readme = file("README.md").map(|b| String::from_utf8_lossy(&b).into_owned());
    let vendored = vendored(file("vendor/longshot-vendor.json"));
    let mut licences: Vec<Value> = manifest.get("license").cloned().into_iter().collect();
    if let Some(l) = sources::newest(&o.m, &o.source).and_then(|r| r.licence.clone()).map(Value::String)
        && !licences.contains(&l)
    {
        licences.push(l);
    }
    for v in &vendored {
        if let Some(l) = v.get("licence").filter(|l| !l.is_null() && !licences.contains(l)) {
            licences.push(l.clone());
        }
    }
    let versions: Vec<Value> =
        o.m.releases
            .iter()
            .map(|r| {
                json!({"version": r.version, "api": r.api, "sha256": r.sha256, "size": r.size,
                   "permissions": r.permissions, "git": r.git, "files": r.files, "prerelease": r.prerelease,
                   "dependencies": r.dependencies, "api_minor": r.api_minor, "fits": repo::fits(r),
                   "licence": r.licence, "withdrawn": r.withdrawn,
                   "risk": crate::tier::of(r).0, "unsafe": crate::tier::is_unsafe(r),
                   "replaces_game_files": r.replaces_game_files})
            })
            .collect();
    let screenshots: Vec<Value> =
        o.m.screenshots.iter().map(|u| media(env, Some(u))).filter(|v| !v.is_null()).collect();
    let newest = sources::newest(&o.m, &o.source);
    Ok(json!({
        "id": o.m.id, "name": o.m.name.as_deref().unwrap_or(&o.m.id), "summary": o.m.summary,
        "description": o.m.description, "source_code": o.m.source_code, "manifest": manifest, "readme": readme, "icon": media(env, o.m.icon.as_deref()), "screenshots": screenshots,
        "source": o.source.spec(), "from_repo": o.source.kind == Kind::Repo, "licences": licences,
        "vendored": vendored, "versions": versions, "clash": o.clash,
        "risk": newest.map(|r| crate::tier::of(r).0), "unsafe": newest.is_some_and(crate::tier::is_unsafe),
        "replaces_game_files": newest.is_some_and(|r| r.replaces_game_files),
        "fits": newest.and_then(repo::fits),
        "game_api": api::bindings::API_VERSION,
        "categories": o.m.categories,
    }))
}

/// Whether `to` is another release than the installed `version` (`hash`) worth offering: a newer version, the same
/// version with other content (a single `.lsmod` whose content changed), or a followed branch's other commit.
fn is_update(version: &str, hash: &str, to: &Release) -> bool {
    let v = |s: &str| api::manifest::Version::parse(s.split('-').next().unwrap_or(s), false);
    to.sha256 != hash && (to.prerelease || to.version == version || v(&to.version) > v(version))
}

/// The version a mod is pinned at in the profile, when the player pinned it.
fn pinned_at(env: &Env<'_, '_>, id: &str) -> Option<String> {
    entries_or_none(env).into_iter().find(|e| e.id() == id && e.pinned()).and_then(|e| match e.pin() {
        Some(Pin::Source { version, .. }) => Some(version),
        _ => None,
    })
}

fn pin(caller: Caller, a: &PinArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let dir = env.profile_dir()?;
    let at = Profile::read(&dir)?.entry(&a.id).and_then(profile::Entry::pin);
    let moved = match at {
        Some(Pin::Source { version, .. }) if version == a.version => None,
        Some(Pin::Source { .. }) => {
            let p =
                Pick { id: a.id.clone(), source: None, version: Some(a.version.clone()), sha256: None, plan: false };
            Some(install(caller, &p, env, true)?)
        }
        Some(Pin::Manual { .. }) => {
            return Err(OpError::new("failed", format!("{}: a mod of the profile's own folder has no versions", a.id)));
        }
        None => return Err(OpError::new("not_found", format!("{}: not installed", a.id))),
    };
    profile::edit(&dir, |p| {
        if let Some(e) = p.entry_mut(&a.id) {
            e.set_pinned(true);
        }
        Ok(())
    })?;
    Ok(json!({"id": a.id, "pinned": a.version, "moved": moved}))
}

/// Whether an id is a system mod's (they stay first, in their place, as the Mods tab keeps them).
fn is_system(id: &str) -> bool {
    id.starts_with("system/")
}

/// Whether the profile's entry is of a mod that asks to load last (`"order": "last"`).
fn loads_last(env: &Env<'_, '_>, dir: &Path, e: &profile::Entry) -> bool {
    profile::files_of(env.cx, dir, e).ok().and_then(|f| profile::manifest_of(&f).ok()).is_some_and(|m| m.loads_last)
}

/// A mod moved in the load order, in place under the profile's edit lock: `{id, from, to, order}` (places from 1,
/// `order` the ids as they now are). A system mod is not moved, and nothing goes before one. The mods that ask to load
/// last are put below the others first, and a move stays on its side of that line.
fn order(a: &OrderArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    if usize::from(a.up) + usize::from(a.down) + usize::from(a.to.is_some()) != 1 {
        return Err(OpError::new("bad_args", "order takes one of up, down, to"));
    }
    if is_system(&a.id) {
        return Err(OpError::new("system_mod", format!("{}: a system mod stays in its place", a.id)));
    }
    let dir = env.profile_dir()?;
    let last: Vec<String> = profile::Profile::read(&dir)
        .map(|p| p.mods().iter().filter(|e| loads_last(env, &dir, e)).map(profile::Entry::id).collect())
        .unwrap_or_default();
    let (from, to, ids) = profile::edit(&dir, |p| {
        let mut list: Vec<(String, bool)> = p.mods().iter().map(|e| (e.id(), e.on())).collect();
        list.sort_by_key(|(id, _)| last.contains(id));
        let from = list
            .iter()
            .position(|(id, _)| *id == a.id)
            .ok_or_else(|| profile::ProfileError::NotFound(format!("{}: not installed", a.id)))?;
        let first = list.iter().take_while(|(id, _)| is_system(id)).count();
        let behind = list.iter().filter(|(id, _)| last.contains(id)).count();
        // (the places on the mod's side of the line)
        let (first, end) = if last.contains(&a.id) {
            (list.len() - behind, list.len() - 1)
        } else {
            (first, (list.len() - behind).saturating_sub(1))
        };
        let to = match (a.up, a.down, a.to) {
            (true, _, _) => from.saturating_sub(1),
            (_, true, _) => from + 1,
            (_, _, Some(n)) => n.saturating_sub(1),
            _ => from,
        }
        .clamp(first, end.max(first));
        let m = list.remove(from);
        list.insert(to, m);
        p.reorder(&list)?;
        Ok((from, to, list.into_iter().map(|(id, _)| id).collect::<Vec<_>>()))
    })?;
    if from != to {
        (env.events)(Event::ProfileChanged { code_changed: true });
    }
    Ok(json!({"id": a.id, "from": from + 1, "to": to + 1, "order": ids}))
}

/// Whether a mod may be switched `on` (or off), by the Mods tab's rules; each refusal has its own code:
///
/// - `system_required`: a system mod the player cannot switch off (its `"enabled": "always"` required);
/// - `system_not_loaded`: a system mod this build does not have (it cannot load, so it cannot be switched);
/// - `not_found`: no such mod in the profile;
/// - `needs_trust`: switched on, a mod whose code (its hook sites, ExeFS patches) waits for the player's acceptance
///   of its warning, or whose required unsafe permissions are not granted (`mod allow`, the game's prompt).
///
/// Switching to what it is already is always allowed (no change). `set_mods` and `enable`/`disable` ask here.
pub(crate) fn switch_allowed(
    cx: &BuilderCx<'_>,
    dir: &Path,
    id: &str,
    entry: Option<&profile::Entry>,
    on: bool,
) -> Result<(), OpError> {
    if entry.is_some_and(|e| e.on() == on) {
        return Ok(());
    }
    if let Some(name) = id.strip_prefix("system/") {
        let Some(m) = api::system::built::SYSTEM_MODS.iter().find(|m| m.name == name) else {
            return Err(OpError::new(
                "system_not_loaded",
                format!("{id}: this build has no such system mod: it cannot be switched"),
            ));
        };
        if !on && m.flags & api::system::built::SYSTEM_REQUIRED != 0 {
            return Err(OpError::new("system_required", format!("{id} is required: it stays on")));
        }
    }
    let Some(e) = entry else {
        return Err(OpError::new("not_found", format!("{id}: not installed")));
    };
    if on && !id.starts_with("system/") && !emulator_folder(dir, e) {
        let info = profile::files_of(cx, dir, e)
            .and_then(|f| profile::inspect(&f))
            .and_then(|i| Ok((i, profile::trust_from(cx, dir, e)?)));
        let trust = profile::Trust::read(dir)?;
        let waits = match &info {
            // (what the player said yes to counts for the copy it was given to alone)
            Ok((i, from)) => {
                let code = i.code_hash().is_some_and(|h| trust.accepted(id, from).as_ref() != Some(&h));
                let had = trust.granted(id, from);
                let grants = i
                    .manifest
                    .permissions
                    .iter()
                    .map(ToString::to_string)
                    .any(|p| api::loader::trust::is_unsafe(&p) && !had.contains(&p));
                code || grants
            }
            // (files that cannot be read: what they hold cannot have been accepted)
            Err(_) => true,
        };
        if waits {
            return Err(OpError::new(
                "needs_trust",
                format!("{id}: its code or unsafe permissions wait for the player's acceptance (mod allow {id})"),
            ));
        }
    }
    Ok(())
}

/// Whether `e` is a mod of the profile's own `mods/` in an emulator's layout (no `mod.toml`): the game builds none of
/// its code in, so its switch waits for no acceptance.
fn emulator_folder(dir: &Path, e: &profile::Entry) -> bool {
    let rel = match e.pin() {
        Some(Pin::Manual { path }) if profile::check_manual_path(&path).is_ok() => path,
        None => match e.id().strip_prefix("local/") {
            Some(rel) if api::disk::rel_ok(rel).is_ok() => format!("mods/{rel}"),
            _ => return false,
        },
        _ => return false,
    };
    let at = dir.join(rel);
    !at.join(api::manifest::file::NAME).exists() && ["romfs", "exefs", "cheats"].iter().any(|p| at.join(p).is_dir())
}

/// A mod's switch set in profile.json, in place under its edit lock. Whether it changes code: a code mod's
/// switch does.
fn switch(a: &IdArgs, on: bool, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let dir = env.profile_dir()?;
    {
        let p = Profile::read(&dir)?;
        switch_allowed(env.cx, &dir, &a.id, p.entry(&a.id), on)?;
    }
    let was = profile::edit(&dir, |p| {
        let e =
            p.entry_mut(&a.id).ok_or_else(|| profile::ProfileError::NotFound(format!("{}: not installed", a.id)))?;
        let was = e.on();
        e.set_on(on);
        Ok(was)
    })?;
    let code = was != on
        && Profile::read(&dir)?
            .entry(&a.id)
            .and_then(|e| profile::files_of(env.cx, &dir, e).ok())
            .and_then(|f| profile::inspect(&f).ok())
            .is_some_and(|i| !i.code.is_empty());
    if was != on {
        (env.events)(Event::ProfileChanged { code_changed: code });
    }
    Ok(json!({"id": a.id, "on": on, "changed": was != on, "code": code, "restart": code}))
}

fn unpin(a: &IdArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let dir = env.profile_dir()?;
    let was = profile::edit(&dir, |p| {
        let e =
            p.entry_mut(&a.id).ok_or_else(|| profile::ProfileError::NotFound(format!("{}: not installed", a.id)))?;
        let was = e.pinned();
        e.set_pinned(false);
        Ok(was)
    })?;
    Ok(json!({"id": a.id, "was_pinned": was}))
}

fn installed_list(env: &Env<'_, '_>, dir: &Path) -> Result<Vec<Value>, OpError> {
    let p = Profile::read(dir)?;
    let place = env.place();
    let list = place.read()?;
    let store = env.store();
    let mut out = Vec::new();
    for e in p.mods() {
        let (id, on) = (e.id(), e.on());
        match e.pin() {
            Some(Pin::Source { version, hash }) => {
                let source = store.record(&id, &version).ok().flatten().map(|r| r.source.url);
                let src = source.as_deref().and_then(|s| configured(&list.sources, s).ok());
                let listed = src.and_then(|s| place.listing(s).mods.into_iter().find(|m| m.id == id).map(|m| (s, m)));
                let update =
                    listed.as_ref().and_then(|(s, m)| sources::newest(m, s)).filter(|r| is_update(&version, &hash, r));
                let name = listed.as_ref().and_then(|(_, m)| m.name.clone()).unwrap_or_else(|| id.clone());
                let pinned = e.pinned().then(|| version.clone());
                let update = update.filter(|_| pinned.is_none());
                out.push(json!({
                    "id": id, "name": name, "version": version, "sha256": hash, "on": on, "source": source,
                    "pinned": pinned,
                    "update": update.map(|r| json!({"version": r.version, "sha256": r.sha256})),
                }));
            }
            Some(Pin::Manual { path }) => out.push(json!({
                "id": id, "name": id, "version": null, "sha256": null, "on": on, "source": null, "path": path,
                "update": null,
            })),
            None => out.push(json!({
                "id": id, "name": id, "version": null, "sha256": null, "on": on, "source": null, "update": null,
            })),
        }
    }
    Ok(out)
}

/// `installed`: the document of every mod the profile's next start sees ([`crate::cmd::state::installed_document`]),
/// each with its entry's source, pin and update; the same for the game's Mods tab, `mod serve` and the command line.
fn installed(a: &InstalledArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let dir = a.profile.as_ref().map(PathBuf::from).or_else(|| env.cx.profile_dir.clone());
    let entries = match &dir {
        Some(d) => installed_list(env, d)?,
        None => Vec::new(),
    };
    Ok(crate::cmd::state::installed_document(env.cx, dir, &entries))
}

fn check_updates(a: &SourcesArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    if a.refresh {
        refresh_all(env)?;
    }
    let list = installed_list(env, &env.profile_dir()?)?;
    Ok(Value::Array(
        list.into_iter()
            .filter(|m| !m["update"].is_null())
            .map(|m| json!({"id": m["id"], "from": m["version"], "to": m["update"], "source": m["source"]}))
            .collect(),
    ))
}

/// A release's files fetched from wherever it has them (git first, then each package URL in turn), their content
/// hash checked against the release's before anything is kept. `hash_mismatch` when files were found but none had
/// the release's hash.
fn fetch_release(env: &Env<'_, '_>, id: &str, r: &Release) -> Result<ModBundle, OpError> {
    let mut last: Option<OpError> = None;
    let mut mismatch = None;
    let text = format!("downloading {id} {}", r.version);
    if let Some(g) = &r.git {
        let got = env.with_fetcher(&text, |f| -> Result<ModBundle, OpError> {
            let dir = f.scratch.join("git");
            let res =
                f.net.git_fetch(&g.url, &g.commit, &dir, f.watch).map_err(sources::net_error).and_then(|_| {
                    sources::read_folder(&g.path.as_deref().map_or_else(|| dir.clone(), |p| dir.join(p)))
                });
            let _ = std::fs::remove_dir_all(&f.scratch);
            res
        });
        match got {
            Ok(m) if m.sha256 == r.sha256 => return Ok(m),
            Ok(m) => mismatch = Some(format!("{} at {} has the content hash {}", g.url, g.commit, m.sha256)),
            Err(e) if e.code == "cancelled" => return Err(e),
            Err(e) => last = Some(e),
        }
    }
    for file in &r.files {
        env.check()?;
        let got = env.with_fetcher(&text, |f| f.net.get(&file.url, sources::MOD_MAX, f.watch));
        match got.map_err(sources::net_error).and_then(|b| sources::read_package(&b)) {
            Ok(m) if m.sha256 == r.sha256 => return Ok(m),
            Ok(m) => mismatch = Some(format!("{} has the content hash {}", file.url, m.sha256)),
            Err(e) if e.code == "cancelled" => return Err(e),
            Err(e) => last = Some(e),
        }
    }
    match (mismatch, last) {
        (Some(m), _) => Err(OpError::new(
            "hash_mismatch",
            format!("{id} {}: {m}, not the {} its source lists: nothing was installed", r.version, r.sha256),
        )),
        (None, Some(e)) => Err(e),
        (None, None) => Err(OpError::new("not_found", format!("{id} {}: the release names no files", r.version))),
    }
}

/// A store error as an op's.
fn store_error(e: &mod_store::Error) -> OpError {
    OpError::new(e.code(), e.to_string())
}

/// The release's files in the store: nothing fetched when the store has them whole with its hash; else fetched,
/// checked and put. Whether the mod changes code.
fn into_store(env: &Env<'_, '_>, id: &str, source: &Source, r: &Release) -> Result<bool, OpError> {
    let store = env.store();
    if let Ok(mod_store::PinState::Ready(_)) = store.check_pin(id, &r.version, &r.sha256) {
        let manifest = stored_file(&store, id, &r.version, api::manifest::file::NAME, 1 << 20)
            .and_then(|b| api::manifest::parse_toml(&b, api::manifest::Reader::Player).ok());
        let exefs = store.open(id, &r.version).is_ok_and(|f| {
            f.files().iter().any(|x| x.path.split('/').next().is_some_and(|t| t.eq_ignore_ascii_case("exefs")))
        });
        let _ = store.touch(id, &r.version, SystemTime::now());
        return Ok(manifest.is_some_and(|m| m.sites > 0) || exefs);
    }
    let m = fetch_release(env, id, r)?;
    if m.id != id {
        return Err(OpError::new("failed", format!("{id}: its files are the mod {}", m.id)));
    }
    if !r.prerelease && m.version != r.version {
        return Err(OpError::new("failed", format!("{id} {}: its mod.toml says {}", r.version, m.version)));
    }
    env.check()?;
    env.progress(&format!("storing {id} {}", r.version), 0, 0);
    let meta = mod_store::Meta {
        id: id.to_owned(),
        version: r.version.clone(),
        source: mod_store::Source {
            url: source.spec(),
            kind: Some(source.kind.name().to_owned()),
            git: r.git.as_ref().map(|g| mod_store::GitRef {
                url: g.url.clone(),
                commit: g.commit.clone(),
                path: g.path.clone().unwrap_or_default(),
            }),
            file: r.files.first().map(|f| f.url.clone()),
            extra: serde_json::Map::new(),
        },
        expected: Some(r.sha256.clone()),
    };
    let inputs = m.files.into_iter().map(|(path, b)| mod_store::Input { path, data: mod_store::Data::Bytes(b) });
    store.put(&meta, inputs.collect(), SystemTime::now()).map_err(|e| store_error(&e))?;
    Ok(m.code)
}

/// One mod an install fetches: the release, its source, and the mod that needs it (`None`: the one asked for).
#[derive(Debug, Clone)]
struct Step {
    id: String,
    source: Source,
    release: Release,
    needed_by: Option<String>,
}

/// The mods an install of `first` fetches: it, then every required dependency (and theirs) that the profile does
/// not have at a version it takes, each the newest release its source lists that the dependency takes, in the order
/// they are installed (each after what it needs). What cannot be had is in the second list:
/// `{id, needs, range}`, the mod that needs it and the dependency as written.
fn plan(env: &Env<'_, '_>, first: Step) -> (Vec<Step>, Vec<Value>) {
    use api::manifest::{Dep, Version};
    // (a mod of mods/ only written down, off, meets no need)
    let entries: Vec<_> = entries_or_none(env).into_iter().filter(|e| !e.copied()).collect();
    let has = |id: &str, d: &Dep| {
        entries.iter().find(|e| e.id() == id).is_some_and(|e| match e.pin() {
            Some(Pin::Source { version, .. }) => Version::parse(&version, false).is_some_and(|v| d.takes(v)),
            // (a mod of the profile's own folder: its version is the player's business)
            _ => true,
        })
    };
    let mut order: Vec<Step> = Vec::new();
    let mut missing = Vec::new();
    let mut todo = vec![first];
    while let Some(step) = todo.pop() {
        if order.iter().any(|s| s.id == step.id) || order.len() > 256 {
            continue;
        }
        for text in &step.release.dependencies {
            let Ok(d) = Dep::parse(text) else { continue };
            if d.is_longshot() || !d.kind.needs() || has(&d.id, &d) {
                continue;
            }
            if let Some(s) = order.iter().chain(&todo).find(|s| s.id == d.id) {
                if !Version::parse(&s.release.version, false).is_some_and(|v| d.takes(v)) {
                    missing.push(json!({"id": d.id, "needs": step.id, "range": text,
                                        "why": format!("{} {} is planned already", s.id, s.release.version)}));
                }
                continue;
            }
            let found = find(env, &d.id, None).ok().and_then(|o| {
                let release =
                    o.m.releases
                        .iter()
                        .filter(|r| !r.prerelease && !r.withdrawn)
                        .filter(|r| Version::parse(&r.version, false).is_some_and(|v| d.takes(v)))
                        .max_by_key(|r| Version::parse(&r.version, false))
                        .cloned()?;
                Some(Step { id: d.id.clone(), source: o.source, release, needed_by: Some(step.id.clone()) })
            });
            match found {
                Some(s) => todo.push(s),
                None => missing.push(json!({"id": d.id, "needs": step.id, "range": text,
                                            "why": "no configured source has a release it takes"})),
            }
        }
        order.push(step);
    }
    // (what is needed goes in before what needs it)
    order.reverse();
    (order, missing)
}

fn step_json(s: &Step) -> Value {
    json!({"id": s.id, "version": s.release.version, "sha256": s.release.sha256, "source": s.source.spec(),
           "needed_by": s.needed_by})
}

/// A release installed into a profile that does not have it: the store, then the profile's pin. Whether it changes
/// code.
fn install_step(env: &Env<'_, '_>, dir: &Path, s: &Step) -> Result<bool, OpError> {
    env.check()?;
    let code = into_store(env, &s.id, &s.source, &s.release)?;
    let pin = Pin::Source { version: s.release.version.clone(), hash: s.release.sha256.clone() };
    // (new to the profile: no grant left by an earlier mod of that id)
    forget_trust(dir, &s.id)?;
    profile::edit(dir, |prof| {
        prof.drop_copied(&s.id);
        prof.add(&s.id, &pin, true)
    })?;
    Ok(code)
}

/// [`install`], once more after the sources are fetched again when what was downloaded doesn't have the hash the kept
/// listing names: a repository republished since it was last fetched. The game names the hash it wants, so it isn't
/// retried for the game.
fn install_fresh(caller: Caller, p: &Pick, env: &Env<'_, '_>, update: bool) -> Result<Value, OpError> {
    match install(caller, p, env, update) {
        Err(e) if e.code == "hash_mismatch" && caller != Caller::Game && p.sha256.is_none() => {
            refresh_all(env)?;
            install(caller, p, env, update)
        }
        other => other,
    }
}

fn install(caller: Caller, p: &Pick, env: &Env<'_, '_>, update: bool) -> Result<Value, OpError> {
    if caller == Caller::Game && (p.source.is_none() || p.version.is_none() || p.sha256.is_none()) {
        return Err(OpError::refused("the game names the mod's source, version and sha256, as the source lists them"));
    }
    let dir = env.profile_dir()?;
    // (a mod of mods/ only written down is not one installed: an install takes its place)
    let before = Profile::read(&dir)?.entry(&p.id).filter(|e| !e.copied()).map(profile::Entry::pin);
    let from = match (before, update) {
        (Some(Some(Pin::Source { version, hash })), true) => Some((version, hash)),
        (Some(Some(Pin::Manual { .. })), true) => {
            return Err(OpError::new("failed", format!("{}: a mod of the profile's own folder has no source", p.id)));
        }
        (None | Some(None), true) => return Err(OpError::new("not_found", format!("{}: not installed", p.id))),
        (Some(_), false) => {
            return Err(OpError::new("failed", format!("{} is installed already (mod update moves it)", p.id)));
        }
        (None, false) => None,
    };
    // (an update keeps to the source it came from, unless one is named)
    let stored_source =
        from.as_ref().and_then(|(v, _)| env.store().record(&p.id, v).ok().flatten()).map(|r| r.source.url);
    let o = find(env, &p.id, p.source.as_deref().or(stored_source.as_deref()))?;
    let release = match &p.version {
        Some(v) => o.m.releases.iter().find(|r| &r.version == v),
        None => sources::newest(&o.m, &o.source),
    }
    .ok_or_else(|| {
        let v = p.version.as_deref().unwrap_or("at all");
        OpError::new("not_found", format!("{}: {} has no release {v}", p.id, o.source.spec()))
    })?;
    if let Some(h) = &p.sha256
        && *h != release.sha256
    {
        return Err(OpError::refused(format!(
            "{} {}: {} lists another sha256",
            p.id,
            release.version,
            o.source.spec()
        )));
    }
    if let Some((v, h)) = &from
        && *h == release.sha256
    {
        return Ok(json!({"id": p.id, "from": v, "to": release.version, "code": false}));
    }
    // (an install brings what it needs: the plan, the dependencies first; an update moves one pin)
    if !update {
        let first = Step { id: p.id.clone(), source: o.source.clone(), release: release.clone(), needed_by: None };
        let (steps, missing) = plan(env, first);
        if p.plan {
            return Ok(json!({"plan": steps.iter().map(step_json).collect::<Vec<_>>(), "missing": missing}));
        }
        if let Some(m) = missing.first() {
            return Err(OpError::new(
                "not_found",
                format!(
                    "{} needs {} ({}): {}",
                    m["needs"].as_str().unwrap_or(""),
                    m["range"].as_str().unwrap_or(""),
                    m["id"].as_str().unwrap_or(""),
                    m["why"].as_str().unwrap_or("")
                ),
            ));
        }
        let mut code = false;
        let mut with = Vec::new();
        for s in &steps {
            code |= install_step(env, &dir, s)?;
            if s.needed_by.is_some() {
                with.push(step_json(s));
            }
        }
        (env.events)(Event::ProfileChanged { code_changed: code });
        return Ok(json!({"id": p.id, "version": release.version, "sha256": release.sha256, "code": code,
                         "dependencies": with}));
    }
    env.check()?;
    let code = into_store(env, &p.id, &o.source, release)?;
    let pin = Pin::Source { version: release.version.clone(), hash: release.sha256.clone() };
    if !update {
        // (new to the profile: no grant left by an earlier mod of that id)
        forget_trust(&dir, &p.id)?;
    }
    profile::edit(&dir, |prof| {
        if update {
            return prof.move_pin(&p.id, &pin).map(|_| ());
        }
        prof.drop_copied(&p.id);
        prof.add(&p.id, &pin, true)
    })?;
    (env.events)(Event::ProfileChanged { code_changed: code });
    match from {
        Some((v, _)) => {
            // (the store collected after an update: the version before stays for the store's grace period)
            let _ = store_gc(&GcArgs::default(), env);
            Ok(json!({"id": p.id, "from": v, "to": release.version, "code": code}))
        }
        None => Ok(json!({"id": p.id, "version": release.version, "sha256": release.sha256, "code": code})),
    }
}

/// A profile's source mod made whole in the store again (after the cache was cleared, or a blob went missing):
/// fetched by its hash from the source it came from. When the source no longer has that release, nothing in the
/// profile changes and the error says the newest one it has.
pub fn ensure(env: &Env<'_, '_>, id: &str, version: &str, hash: &str) -> Result<(), OpError> {
    let store = env.store();
    let state = store.check_pin(id, version, hash).map_err(|e| store_error(&e))?;
    if matches!(state, mod_store::PinState::Ready(_)) {
        return Ok(());
    }
    let source = match &state {
        mod_store::PinState::OtherHash(r) | mod_store::PinState::MissingBlobs { record: r, .. } => {
            Some(r.source.url.clone())
        }
        _ => None,
    };
    let o = find(env, id, source.as_deref())?;
    let Some(r) = o.m.releases.iter().find(|r| r.version == version && r.sha256 == hash) else {
        let newest = sources::newest(&o.m, &o.source).map_or_else(|| "none".to_owned(), |r| r.version.clone());
        return Err(OpError::new(
            "not_found",
            format!("{id} {version}: {} no longer has it (its newest is {newest}: mod update {id})", o.source.spec()),
        ));
    };
    into_store(env, id, &o.source, r).map(|_| ())
}

/// A mod a build needs that could not be had: its id and version, the source it is from (`None`: no configured
/// source offers it), and why.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Unavailable {
    /// The mod's id.
    pub id: String,
    /// The version the profile pins.
    pub version: String,
    /// Its source, as the sources list names it.
    pub source: Option<String>,
    /// Why it could not be fetched.
    pub why: OpError,
}

/// Before a build: every source mod the profile has on that the store does not hold whole (a cleared cache, a blob
/// gone) fetched again by its hash from its source ([`ensure`]). The mods fetched, or the first that could not be
/// (offline, its source gone or no longer listing that release): the build stops on it, and nothing in the profile
/// changes.
pub fn ensure_on_mods(env: &Env<'_, '_>) -> Result<Vec<String>, Unavailable> {
    let Ok(dir) = env.profile_dir() else { return Ok(Vec::new()) };
    let mut fetched = Vec::new();
    for (id, version, hash) in profile::missing_source_mods(&env.cx.cache_dir, &dir) {
        if let Err(why) = ensure(env, &id, &version, &hash) {
            let record = env.store().record(&id, &version).ok().flatten().map(|r| r.source.url);
            let source = record.or_else(|| find(env, &id, None).ok().map(|o| o.source.spec()));
            return Err(Unavailable { id, version, source, why });
        }
        fetched.push(id);
    }
    Ok(fetched)
}

fn remove(a: &RemoveArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let dirs = if a.all_profiles { profile::known_profiles(env.cx) } else { vec![env.profile_dir()?] };
    let (mut removed, mut deleted) = (Vec::new(), Vec::new());
    for d in dirs {
        if Profile::read(&d)?.entry(&a.id).is_none() {
            continue;
        }
        let manual = match Profile::read(&d)?.entry(&a.id).and_then(profile::Entry::pin) {
            Some(Pin::Manual { path }) => Some(path),
            _ => None,
        };
        profile::edit(&d, |p| p.remove(&a.id).map(|_| ()))?;
        // (what the player granted it goes with it: a mod installed later under the same id asks again)
        forget_trust(&d, &a.id)?;
        if let Some(rel) = manual.filter(|rel| !a.keep_files && !another_mod(&d, &a.id, rel)) {
            delete_own(&d, &rel)?;
            deleted.push(d.join(&rel).to_string_lossy().into_owned());
        }
        removed.push(d.to_string_lossy().into_owned());
    }
    if removed.is_empty() {
        if !a.all_profiles && !a.keep_files {
            return remove_unlisted(a, env);
        }
        return Err(OpError::new("not_found", format!("{}: not installed", a.id)));
    }
    (env.events)(Event::ProfileChanged { code_changed: true });
    Ok(json!({"id": a.id, "profiles": removed, "deleted": deleted}))
}

/// Whether the folder `rel` (`mods/<name>`) of the entry `id` is, or holds, another mod to the game, found as the game
/// finds them (`code_mods::walk`): one with a `mod.toml` that reads is the id it says, any other is `local/<its folder>`,
/// whatever the entry calls it (a launcher's entry for its older `mod.json`). It is that mod's only copy, so removing the
/// entry keeps the folder. A path that is none of a manual mod's is never looked at (it may name another computer):
/// [`delete_own`] refuses it.
fn another_mod(dir: &Path, id: &str, rel: &str) -> bool {
    if profile::check_manual_path(rel).is_err() {
        return false;
    }
    let Some(name) = rel.strip_prefix("mods/") else { return false };
    let at = dir.join("mods").join(name);
    std::fs::symlink_metadata(&at).is_ok_and(|m| m.is_dir())
        && code_mods::walk(&code_mods::Fs, &at, name, 1).iter().any(|s| {
            let manifest = match s.what {
                // (read as the game's loader reads it, at its limit)
                code_mods::What::Folder { manifest: true, .. } => {
                    let disk: &dyn api::disk::Disk = &api::disk::OsDisk;
                    disk.read_inside(&s.path, api::manifest::file::NAME, api::loader::MANIFEST_MAX).ok()
                }
                .and_then(|t| api::manifest::parse_toml(&t, api::manifest::Reader::Player).ok())
                .filter(|m| code_mods::folder_matches(&s.rel, &m.id)),
                _ => None,
            };
            manifest.map_or_else(|| format!("local/{}", s.rel), |m| m.id.clone()) != id
        })
}

/// A folder or file of the profile's mods/ that no entry of profile.json names, deleted under the rules of a mod of
/// one's own (only a name directly in mods/, no link followed, read-only bits cleared). `id` names it as a path
/// (`mods/<name>`, a full path in mods/, or `<name>`). Not there: `not_found`; named by an entry: `refused` (remove
/// it by its id).
fn remove_unlisted(a: &RemoveArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let dir = env.profile_dir()?;
    let mods = dir.join("mods");
    let given = Path::new(&a.id);
    let name = if given.is_absolute() {
        // (by its text first: a network or device path the game names is never resolved, which would reach another
        // computer from the unconfined builder)
        if !local_path(given) {
            return Err(OpError::refused(format!("{}: not a path of the profile's mods/", a.id)));
        }
        let canon = |p: &Path| std::fs::canonicalize(p).ok();
        let parent = given.parent().and_then(canon);
        (parent.is_some() && parent == canon(&mods)).then(|| given.file_name()).flatten()
    } else {
        let rel = a.id.strip_prefix("mods/").unwrap_or(&a.id);
        (!rel.contains(['/', '\\'])).then(|| std::ffi::OsStr::new(rel))
    }
    .map(|n| n.to_string_lossy().into_owned())
    .filter(|n| !n.is_empty() && n != "." && n != "..");
    let not_found =
        || OpError::new("not_found", format!("{}: not installed, and no folder of the profile's mods/", a.id));
    let name = name.ok_or_else(not_found)?;
    if std::fs::symlink_metadata(mods.join(&name)).is_err() {
        return Err(not_found());
    }
    let rel = format!("mods/{name}");
    let p = Profile::read(&dir)?;
    if let Some(e) =
        p.mods().iter().find(|e| matches!(e.pin(), Some(Pin::Manual { path }) if path.trim_end_matches('/') == rel))
    {
        return Err(OpError::refused(format!("{rel} is {}'s: remove it by its id", e.id())));
    }
    delete_own(&dir, &rel)?;
    Ok(json!({"id": Value::Null, "path": rel, "profiles": [], "deleted": [dir.join(&rel).to_string_lossy()]}))
}

/// Whether an absolute path is a plain local one by its text: no `\\server\share`, `\\?\` or `\\.\` form (a `..` is
/// let be: the path is then resolved on this computer, and its folder compared with the profile's mods/).
pub(crate) fn local_path(p: &Path) -> bool {
    use std::path::{Component, Prefix};
    let text = p.to_string_lossy();
    !text.starts_with("\\\\")
        && !text.starts_with("//")
        && p.components().all(|c| match c {
            Component::Prefix(x) => matches!(x.kind(), Prefix::Disk(_)),
            _ => true,
        })
}

/// A mod of the profile's own folder deleted: `rel` (`mods/<name>`, a folder or a file), never anything outside the
/// profile's mods/ and never through a link; read-only bits cleared first (a mod copied from a read-only place).
fn delete_own(dir: &Path, rel: &str) -> Result<(), OpError> {
    let fail = |e: std::io::Error| OpError::new("failed", format!("{rel}: {e}"));
    let name = rel.strip_prefix("mods/").filter(|n| !n.is_empty() && !n.contains(['/', '\\']) && *n != "..");
    let Some(name) = name else {
        return Err(OpError::refused(format!("{rel}: not a mod of the profile's mods/ (its files are kept)")));
    };
    let at = dir.join("mods").join(name);
    let Ok(meta) = std::fs::symlink_metadata(&at) else { return Ok(()) };
    if meta.is_symlink() || !meta.is_dir() {
        return std::fs::remove_file(&at).map_err(fail);
    }
    fn writable(p: &Path) {
        let Ok(m) = std::fs::symlink_metadata(p) else { return };
        if m.is_symlink() {
            return;
        }
        let mut perm = m.permissions();
        if perm.readonly() {
            #[allow(clippy::permissions_set_readonly_false)]
            perm.set_readonly(false);
            let _ = std::fs::set_permissions(p, perm);
        }
        if m.is_dir() {
            for e in std::fs::read_dir(p).into_iter().flatten().flatten() {
                writable(&e.path());
            }
        }
    }
    writable(&at);
    std::fs::remove_dir_all(&at).map_err(fail)
}

/// The name a mod's id has as a folder or file of the profile's `mods/`: `owner~name`.
fn folder_name(id: &str) -> String {
    id.replace('/', "~")
}

fn write_files(
    files: &[(String, Vec<u8>)],
    copies: &[(String, PathBuf)],
    to: &Path,
) -> Result<(), OpError> {
    let fail = |p: &Path, e: &dyn std::fmt::Display| OpError::new("failed", format!("{}: {e}", p.display()));
    if to.exists() {
        build_core::fsx::remove_tree(to).map_err(|e| fail(to, &e))?;
    }
    for (rel, bytes) in files {
        let p = to.join(rel);
        if let Some(parent) = p.parent() {
            std::fs::create_dir_all(parent).map_err(|e| fail(parent, &e))?;
        }
        std::fs::write(&p, bytes).map_err(|e| fail(&p, &e))?;
    }
    for (rel, from) in copies {
        let p = to.join(rel);
        if let Some(parent) = p.parent() {
            std::fs::create_dir_all(parent).map_err(|e| fail(parent, &e))?;
        }
        std::fs::copy(from, &p).map_err(|e| fail(from, &e))?;
    }
    Ok(())
}

/// A manual mod into the profile: added, or its path changed when the profile has it. Added (no entry of that id),
/// the trust file's grants left of an earlier mod of that id go first: the new one asks again.
fn add_manual(dir: &Path, id: &str, rel: &str) -> Result<(), OpError> {
    if Profile::read(dir)?.entry(id).is_none_or(profile::Entry::copied) {
        forget_trust(dir, id)?;
    }
    let pin = Pin::Manual { path: rel.to_owned() };
    Ok(profile::edit(dir, |p| {
        let Some(e) = p.entry(id) else { return p.add(id, &pin, true) };
        // (one only written down as copied in: installing it is asking for it)
        let copied = e.copied();
        p.move_pin(id, &pin)?;
        if let Some(e) = p.entry_mut(id).filter(|_| copied) {
            e.set_on(true);
        }
        Ok(())
    })?)
}

/// What a mod of the profile's own is now, by its id: its content hash (a source mod's pin, a manual mod's files as
/// they are), `None` when the profile has no such mod.
fn present_hash(env: &Env<'_, '_>, dir: &Path, id: &str) -> Option<Option<String>> {
    let p = Profile::read(dir).ok()?;
    let e = p.entry(id)?;
    Some(match e.pin() {
        Some(Pin::Source { hash, .. }) => Some(hash),
        Some(Pin::Manual { .. }) => profile::files_of(env.cx, dir, e).ok().map(|f| f.files().hash().to_owned()),
        None => None,
    })
}

fn add_file(a: &PathArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let path = Path::new(&a.path);
    let dir = env.profile_dir()?;
    let mods = dir.join("mods");
    let package = if path.is_dir() {
        None
    } else {
        let len =
            std::fs::metadata(path).map_err(|e| OpError::new("failed", format!("{}: {e}", path.display())))?.len();
        if len > sources::MOD_MAX {
            return Err(OpError::new("failed", format!("{}: larger than {} bytes", path.display(), sources::MOD_MAX)));
        }
        Some(std::fs::read(path).map_err(|e| OpError::new("failed", format!("{}: {e}", path.display())))?)
    };
    let m = match &package {
        None => sources::read_folder(path)?,
        Some(bytes) => sources::read_package(bytes)?,
    };
    // (one only written down is not in the profile to the player: added with no --replace)
    let copied = Profile::read(&dir)?.entry(&m.id).is_some_and(profile::Entry::copied);
    let present = present_hash(env, &dir, &m.id).filter(|_| !copied);
    let replaces = present.is_some();
    let same = present.as_ref().is_some_and(|h| h.as_deref() == Some(m.sha256.as_str()));
    if a.plan {
        return Ok(json!({"id": m.id, "version": m.version, "sha256": m.sha256, "replaces": replaces,
                         "same_content": same, "code": m.code, "permissions": m.permissions}));
    }
    if replaces && !a.replace {
        return Err(OpError::refused(format!(
            "{} is in the profile already: add it with --replace (its grants go unless its files are the same)",
            m.id
        )));
    }
    // (a .zip is unpacked into a folder of the profile's: its files may sit in a top folder, which a package may not)
    let zip = path.extension().is_some_and(|e| e.eq_ignore_ascii_case("zip"));
    let rel = match &package {
        _ if zip => {
            let name = folder_name(&m.id);
            write_files(&m.files, &[], &mods.join(&name))?;
            format!("mods/{name}")
        }
        None => {
            let name = folder_name(&m.id);
            write_files(&m.files, &[], &mods.join(&name))?;
            format!("mods/{name}")
        }
        Some(bytes) => {
            let name = format!("{}.lsmod", folder_name(&m.id));
            build_core::fsx::write_atomic(&mods.join(&name), bytes)
                .map_err(|e| OpError::new("failed", e.to_string()))?;
            format!("mods/{name}")
        }
    };
    add_manual(&dir, &m.id, &rel)?;
    // (a replace with other files: what the player granted the old mod is not the new one's)
    let forgot = replaces && !same;
    if forgot {
        forget_grants(&dir, &m.id)?;
    }
    (env.events)(Event::ProfileChanged { code_changed: m.code });
    Ok(json!({"id": m.id, "version": m.version, "sha256": m.sha256, "replaced": replaces, "grants_dropped": forgot,
              "code": m.code, "restart": m.code}))
}

/// The trust file's acceptance, unsafe grants and confirmed origins of `id` dropped (its profile entry is gone or new).
fn forget_trust(dir: &Path, id: &str) -> Result<(), OpError> {
    let _lock = profile::edit_lock(dir)?;
    let mut t = profile::Trust::read(dir)?;
    t.forget(id);
    t.write()?;
    Ok(())
}

/// A mod's grants dropped: its entry's `granted`, and its trust file's acceptance and unsafe grants.
fn forget_grants(dir: &Path, id: &str) -> Result<(), OpError> {
    let _lock = profile::edit_lock(dir)?;
    let mut p = Profile::read(dir)?;
    if let Some(e) = p.entry_mut(id) {
        e.set_granted(&[]);
    }
    p.write()?;
    let mut t = profile::Trust::read(dir)?;
    t.forget(id);
    t.write()?;
    Ok(())
}

/// A `.zip` unpacked with the game's archive reader and its rules (no path out of its folder, no link, the size
/// caps) into a scratch folder of the cache: the folder.
fn unpack_zip(env: &Env<'_, '_>, path: &Path) -> Result<PathBuf, OpError> {
    let bad = |e: &dyn std::fmt::Display| OpError::new("failed", format!("{}: {e}", path.display()));
    let archive = content::archive::Archive::open(path, None).map_err(|e| bad(&e))?;
    let scratch = env.place().scratch();
    std::fs::create_dir_all(&scratch).map_err(|e| bad(&e))?;
    archive.unpack(&scratch).map_err(|e| bad(&e))
}

fn import(a: &PathArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let given = Path::new(&a.path);
    let unpacked = if given.is_file() { Some(unpack_zip(env, given)?) } else { None };
    let root = unpacked.as_deref().unwrap_or(given);
    // (a zip's own folder has no name of the player's: the zip's)
    let stem = given.file_stem().map(|s| s.to_string_lossy().into_owned());
    let found = crate::import::find(root);
    let result = found.and_then(|found| {
        if a.name.is_some() && found.len() != 1 {
            return Err(OpError::new("bad_args", format!("--name names one mod: {} holds {}", a.path, found.len())));
        }
        if let Some(n) =
            a.name.as_deref().filter(|n| n.trim().is_empty() || n.len() > 128 || n.chars().any(char::is_control))
        {
            return Err(OpError::new("bad_args", format!("{n:?} is not a mod's name")));
        }
        let zip_name = |d: &Path| (unpacked.is_some() && d == root).then(|| stem.clone()).flatten();
        import_found(env, &found, |d| a.name.clone().or_else(|| zip_name(d)))
    });
    if let Some(u) = &unpacked {
        let _ = std::fs::remove_dir_all(u.parent().unwrap_or(u));
    }
    result
}

/// Whether `src` is a mod of the profile's own `mods/` that the player switched off (not one only written down as
/// copied in): what it is imported into stays off.
fn switched_off(dir: &Path, src: &Path) -> Result<bool, OpError> {
    let canon = |p: &Path| std::fs::canonicalize(p).ok();
    let (Some(mods), Some(src)) = (canon(&dir.join("mods")), canon(src)) else { return Ok(false) };
    let Ok(rel) = src.strip_prefix(&mods) else { return Ok(false) };
    let Some(rel) = rel.to_str() else { return Ok(false) };
    let id = format!("local/{}", rel.replace('\\', "/"));
    Ok(Profile::read(dir)?.entry(&id).is_some_and(|e| !e.on() && !e.copied()))
}

fn import_found(
    env: &Env<'_, '_>,
    found: &[PathBuf],
    name_of: impl Fn(&Path) -> Option<String>,
) -> Result<Value, OpError> {
    let dir = env.profile_dir()?;
    let mods = dir.join("mods");
    // (every id before anything is written: two mods of one id would leave the last alone, both reported imported)
    let ids: Vec<String> = found.iter().map(|src| crate::import::id_of(src, name_of(src).as_deref())).collect();
    for (k, id) in ids.iter().enumerate() {
        if let Some(j) = ids[..k].iter().position(|o| o == id) {
            return Err(OpError::refused(format!(
                "{} and {} would both be the mod {id}: nothing was imported. Import each folder alone, with --name to \
                 give one another name",
                found[j].display(),
                found[k].display()
            )));
        }
    }
    let mut out = Vec::new();
    let mut code = false;
    for src in found {
        env.check()?;
        let mut made = crate::import::convert(src, name_of(src).as_deref())?;
        // (a patch set found in this mod's folder is a mod of its own: its files are not this one's left out)
        made.left_out.retain(|l| !found.iter().any(|f| f != src && f.starts_with(src) && src.join(l).starts_with(f)));
        let to = mods.join(&made.folder);
        let before = present_hash(env, &dir, &made.id);
        let replaced = before.is_some();
        let off = switched_off(&dir, src)?;
        write_files(&made.files, &made.copies, &to)?;
        let sha256 = crate::hash::of_dir(&to).map_err(|e| OpError::new("failed", e.to_string()))?;
        add_manual(&dir, &made.id, &format!("mods/{}", made.folder))?;
        if off {
            profile::edit(&dir, |p| {
                if let Some(e) = p.entry_mut(&made.id) {
                    e.set_on(false);
                }
                Ok(())
            })?;
        }
        // (imported over a mod of that id with other files: what was granted it is not the new one's)
        if before.is_some_and(|h| h.as_deref() != Some(sha256.as_str())) {
            forget_grants(&dir, &made.id)?;
        }
        code |= made.exefs;
        // (code: ExeFS patches, which the next start builds in; restart: the game running must restart for it;
        // replaced: it took the place of the profile's mod of its id, an earlier import or the folder itself)
        out.push(json!({"id": made.id, "sha256": sha256, "left_out": made.left_out, "code": made.exefs,
                        "restart": made.exefs, "replaced": replaced}));
    }
    (env.events)(Event::ProfileChanged { code_changed: code });
    Ok(Value::Array(out))
}

/// What every known profile pins of the store: the `<cache>/mods` kind's "in use" (its collect step keeps these,
/// and mod-store's grace period, `mod_store::GRACE`, keeps a version's predecessor).
pub fn store_pins(cx: &BuilderCx<'_>) -> Result<Vec<mod_store::Ref>, OpError> {
    let pins = profile::source_pins(&profile::known_profiles(cx))?;
    Ok(pins.into_iter().map(|p| mod_store::Ref { id: p.id, version: Some(p.version), hash: Some(p.hash) }).collect())
}

/// The store collected: pins in, mod-store's report out (nothing removed when `dry_run`). The step a storage kind
/// for `<cache>/mods` wraps.
pub fn collect(cx: &BuilderCx<'_>, pins: &[mod_store::Ref], dry_run: bool) -> Result<mod_store::GcReport, OpError> {
    mod_store::Store::in_cache(&cx.cache_dir).gc(pins, SystemTime::now(), dry_run).map_err(|e| store_error(&e))
}

fn store_gc(a: &GcArgs, env: &Env<'_, '_>) -> Result<Value, OpError> {
    let report = collect(env.cx, &store_pins(env.cx)?, a.dry_run)?;
    let removed: Vec<&str> = report.removed.iter().map(|r| r.hash.as_str()).collect();
    Ok(json!({"removed": removed, "freed": report.freed, "dry_run": a.dry_run}))
}

#[cfg(test)]
mod tests;
