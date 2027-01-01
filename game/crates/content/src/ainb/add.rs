//! New nodes in a behaviour tree (content.tree's "add"), checked against the schema of the player's own game: what each
//! node class of the game's trees takes, made on the player's PC from the game's files and never shipped. Ported from
//! `host/mod_ainb_add.c` (Phase 5's behaviour-tree calls: ported from C that never ran in the game); the file is
//! read and written back through [`super::model`].
//!
//! **The schema.** Made at the content stage, the first time a mod's tree adds nodes (nothing is read while no mod
//! does), into the game folder's `modcache/ainb-schema.txt` ([`SCHEMA_FILE`]), by a [`SchemaBuilder`] fed:
//!
//! - each category's NodeDefinition file (`AI/`, `Logic/`, `Sequence/NodeDefinition/Node.Product.*.aidefn.byml.zs`): a
//!   class's inputs (name, type, default) and its tags;
//! - every tree of the RomFS (loose, and in every pack): each class's immediate parameters, inputs and outputs by name
//!   and type (one shape a class), its flags, its child slots, and the values its uses have (a parameter's default is
//!   the value its uses have most: the trees' own, not a guess).
//!
//! Text, a line a fact, sorted (so two builds of the same files are the same bytes):
//!
//! ```text
//! longshot ainb schema 1
//! key <what it was made of>
//! class <category> <name> <uses> <flags> <tags,...|->   a class a new node may be (a built-in: "#<type>", "#2" a sequence)
//! deny <category> <name> <uses> <tags|-> <why>         a class of the trees that may not (why, in words)
//! param <type> <name> <default>                         (under its class) an immediate parameter
//! input <type> <name> <default|->                       an input: "-" none (a new node must give it)
//! output <type> <name> <class|->                        an output (a pointer's class)
//! slot <name>                                           a named child slot
//! tree <member> <category> <0|1>                        a pack's tree: 1 when it has a child-replacement table
//! ```
//!
//! Types: int, bool, float, string, vec3, ptr. Values: an int in decimal, true or false, a float as its IEEE bits
//! (0x3f800000), a string as JSON, a vec3 as three floats' bits joined by commas. the old `longshot-mod types --game` wrote the
//! same file from the same files, which the fake game checks a mod's tree against.
//!
//! **Which classes a new node may be** (the rest are "deny" lines, with why): the built-ins sequence (2), simultaneous
//! (3), a bool selector (7), an int selector (1), a random selector (6); and a class of the game's code that the
//! category's trees use (so the game registers it there), with one shape in all of them, no attachments, flags 0, no
//! pointer parameter or input (those need a source), its NodeDefinition the trees' inputs, tagged OneShot, or Execute
//! with Generic or Blackboard, and none of the Event tags, Flowchart, Debug or Query (a query is a selector's condition,
//! which needs data links).

use std::collections::HashMap;
use std::fmt::Write as _;

use super::model::{self, BODY, COMMAND, IMM_SIZE, IN_SIZE, Model, ModelError, NODE, NODES_MAX, OUT_SIZE};
use crate::bin::{put_u16, put_u32, u16_at, u32_at};
use crate::byml::{self, Node};
use crate::json::Json;

/// The schema's file name, in the game folder's `modcache/`.
pub const SCHEMA_FILE: &str = "ainb-schema.txt";
/// Nodes one tree adds, at most.
pub const ADD_MAX: usize = 256;
/// The schema's first line, with its end.
const SCHEMA_HEAD: &str = "longshot ainb schema 1\n";

/// The parameter types, by their place in a node's tables.
const T_INT: usize = 0;
const T_BOOL: usize = 1;
const T_FLOAT: usize = 2;
const T_STRING: usize = 3;
const T_VEC3: usize = 4;
const T_PTR: usize = 5;
const TYPES: usize = 6;
const TNAME: [&str; TYPES] = ["int", "bool", "float", "string", "vec3", "ptr"];
/// A type's value when its uses give none.
const ZERO_TOK: [&str; TYPES] = ["0", "false", "0x00000000", "\"\"", "0x00000000,0x00000000,0x00000000", "-"];
/// An unconnected input's flags at its default, and with a value given.
const F_DEFAULT: u32 = 0x0180_0000;
const F_GIVEN: u32 = 0x0080_0000;
/// Classes the builder keeps, at most (the C's table of 32,768 slots, half full; the game's trees use about 6,100).
const CLASSES_MAX: usize = 1 << 14;
/// Pack trees the builder keeps, at most (the C's table of 16,384 slots, half full).
const TREES_MAX: usize = 1 << 13;
/// NodeDefinition files the builder keeps, at most, and a category name's bytes, fewer than.
const DEFS_MAX: usize = 8;
const CATEGORY_MAX: usize = 32;

/// Why new nodes could not be added, or a tree that gained them is refused. Each message is the C's.
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum AddError {
    /// "add" is not a list of 1 to [`ADD_MAX`] nodes.
    #[error("\"add\" is a list of 1 to {ADD_MAX} new nodes")]
    List,
    /// No schema was given, or it is not one.
    #[error("the game's tree schema (modcache/{SCHEMA_FILE}) is not there: the tree's new nodes cannot be checked")]
    NoSchema,
    /// The tree is not one the model reads.
    #[error("the tree is not one nodes can be added to: {0}")]
    NotAddable(ModelError),
    /// The tree has a child-replacement table.
    #[error("the tree has a child-replacement table: nodes cannot be added to it yet")]
    ChildReplacement,
    /// The tree would have more than the format's nodes.
    #[error("the tree would have too many nodes")]
    TooManyNodes,
    /// A new node's id is missing, too long or there twice.
    #[error("{0}")]
    Id(String),
    /// A new node's kind or class is not one it may be.
    #[error("{0}")]
    Class(String),
    /// A new node names a parameter or input its class lacks, or one it cannot have.
    #[error("{0}")]
    Param(String),
    /// A value is not of its parameter's type, or a default is missing.
    #[error("{0}")]
    Value(String),
    /// A new node's children are not what its kind takes.
    #[error("{0}")]
    Children(String),
    /// A node named is not one of the tree.
    #[error("{0}")]
    Reference(String),
    /// The tree with its new nodes would be over the format's size.
    #[error("the tree would be too large")]
    TooLarge,
    /// The check: the tree made is not one the strict reader takes back.
    #[error("the tree made is not one the strict reader takes back: {0}")]
    NotStrict(ModelError),
    /// The check: the tree made changed what nothing named, or links where it may not.
    #[error("{0}")]
    Check(String),
}

impl AddError {
    /// A stable code for the kind of error, which never changes meaning.
    #[must_use]
    pub fn code(&self) -> &'static str {
        match self {
            AddError::List => "ainb_add.list",
            AddError::NoSchema => "ainb_add.no_schema",
            AddError::NotAddable(_) => "ainb_add.not_addable",
            AddError::ChildReplacement => "ainb_add.child_replacement",
            AddError::TooManyNodes => "ainb_add.too_many_nodes",
            AddError::Id(_) => "ainb_add.id",
            AddError::Class(_) => "ainb_add.class",
            AddError::Param(_) => "ainb_add.param",
            AddError::Value(_) => "ainb_add.value",
            AddError::Children(_) => "ainb_add.children",
            AddError::Reference(_) => "ainb_add.reference",
            AddError::TooLarge => "ainb_add.too_large",
            AddError::NotStrict(_) => "ainb_add.not_strict",
            AddError::Check(_) => "ainb_add.check",
        }
    }
}

/// MurmurHash3 x86 32, seed 0: what a node's +0x0C holds of its name.
fn murmur3(s: &[u8]) -> u32 {
    let mix = |k: u32| k.wrapping_mul(0xcc9e_2d51).rotate_left(15).wrapping_mul(0x1b87_3593);
    let mut h = 0u32;
    let (chunks, tail) = s.as_chunks::<4>();
    for &c in chunks {
        h ^= mix(u32::from_le_bytes(c));
        h = h.rotate_left(13).wrapping_mul(5).wrapping_add(0xe654_6b64);
    }
    if !tail.is_empty() {
        let k = tail.iter().enumerate().fold(0u32, |k, (i, &b)| k ^ u32::from(b) << (8 * i));
        h ^= mix(k);
    }
    h ^= s.len() as u32;
    h ^= h >> 16;
    h = h.wrapping_mul(0x85eb_ca6b);
    h ^= h >> 13;
    h = h.wrapping_mul(0xc2b2_ae35);
    h ^ (h >> 16)
}

/// Text as JSON, as `JSON.stringify` writes it (bytes that are not UTF-8 made U+FFFD first).
fn json_str(s: &[u8]) -> String {
    let mut out = String::new();
    let _ = crate::json::write_string(&mut out, &String::from_utf8_lossy(s));
    out
}

/// The first `max` bytes of `s`, cut back to a character's start (the C's `%.Ns`).
fn cut(s: &str, max: usize) -> &str {
    let mut end = s.len().min(max);
    while !s.is_char_boundary(end) {
        end -= 1;
    }
    &s[..end]
}

/// A body's (first, count) pair of immediate (w < 6: of type w) or io (6 + j: array j) entries, with the entries'
/// size, its array and whether they are outputs.
fn table_of(m: &Model, w: usize) -> (usize, usize, &[u8], bool) {
    if w < 6 {
        (8 * w, IMM_SIZE[w], &m.imm[w], false)
    } else {
        let j = w - 6;
        let out = j & 1 == 1;
        (0x30 + 8 * j, if out { OUT_SIZE[j / 2] } else { IN_SIZE[j / 2] }, &m.io[j], out)
    }
}

/// Node `i`'s entries of table `w`: `None` past 4096 of them or outside their array.
fn entries_of(m: &Model, i: usize, w: usize) -> Option<Vec<&[u8]>> {
    let (at, sz, arr, _) = table_of(m, w);
    let body = &m.nodes[i].body;
    let (first, count) = (u32_at(body, at)? as usize, u32_at(body, at + 4)? as usize);
    if count > 4096 || (first + count) * sz > arr.len() {
        return None;
    }
    Some((first..first + count).map(|k| &arr[k * sz..(k + 1) * sz]).collect())
}

/// A type's place for table `w`.
fn type_of_table(w: usize) -> usize {
    if w < 6 { w } else { (w - 6) / 2 }
}

// ================================================================ the schema made

/// One parameter of a class: its type, name and (an output's pointer) class.
#[derive(Debug, Clone)]
struct Param {
    t: usize,
    name: String,
    cls: Option<String>,
}

/// How often each value is used, in the order first met.
#[derive(Debug, Clone, Default)]
struct Hist {
    v: Vec<(String, u32)>,
}

impl Hist {
    fn add(&mut self, tok: &str) {
        match self.v.iter_mut().find(|(t, _)| t == tok) {
            Some((_, n)) => *n += 1,
            None => self.v.push((tok.to_owned(), 1)),
        }
    }
    /// The value its uses have most (ties: the first by its text).
    fn mode(&self) -> Option<&str> {
        let mut best: Option<&(String, u32)> = None;
        for x in &self.v {
            if best.is_none_or(|b| x.1 > b.1 || (x.1 == b.1 && x.0 < b.0)) {
                best = Some(x);
            }
        }
        best.map(|b| b.0.as_str())
    }
}

/// One class of one category, as the trees use it.
#[derive(Debug, Clone)]
struct Cls {
    cat: String,
    /// Its name ("#<type>" for a built-in).
    name: String,
    ty: u16,
    uses: u32,
    flags: [u32; 256],
    multi: bool,
    attach: bool,
    odd_child: bool,
    /// Its shape, the first use's (`None` while no use could be read).
    sig: Option<String>,
    /// Its immediates, inputs and outputs (the first use's shape).
    p: [Vec<Param>; 3],
    /// Per immediate: the values of its unbound uses.
    hp: Vec<Hist>,
    /// Per input: the values of its unconnected uses at their default ...
    hin: Vec<Hist>,
    /// ... and of all its unconnected uses.
    hall: Vec<Hist>,
    slots: Vec<String>,
}

/// One tree of a pack.
#[derive(Debug, Clone)]
struct TreeFact {
    cat: String,
    repl: bool,
}

/// The schema being made: fed the game's NodeDefinition files and every tree of the RomFS, then written as text by
/// [`SchemaBuilder::finish`].
#[derive(Debug, Default)]
pub struct SchemaBuilder {
    cls: HashMap<(String, String), Cls>,
    trees: HashMap<String, TreeFact>,
    defs: Vec<(String, byml::Dict)>,
    read: usize,
    unread: usize,
    full: bool,
}

impl SchemaBuilder {
    /// An empty schema.
    #[must_use]
    pub fn new() -> SchemaBuilder {
        SchemaBuilder::default()
    }

    /// A category's NodeDefinition file (its BYML, decompressed): `false` when it is not one (no dictionary at its
    /// root), when the builder has 8 already, or when the category's name is 32 bytes or more.
    pub fn definitions(&mut self, category: &str, byml: &[u8]) -> bool {
        if self.defs.len() >= DEFS_MAX || category.len() >= CATEGORY_MAX {
            return false;
        }
        match byml::Document::read(byml) {
            Ok(byml::Document { root: Some(Node::Dict(d)), .. }) => {
                self.defs.push((category.to_owned(), d));
                true
            }
            _ => false,
        }
    }

    /// One tree of the RomFS: `member` its path in its pack ("AI/<name>.ainb"; `None` a loose file, which is not
    /// listed as a tree). A file the model does not read is counted as unread.
    pub fn tree(&mut self, member: Option<&str>, data: &[u8]) {
        let Ok(m) = Model::read(data) else {
            self.unread += 1;
            return;
        };
        self.read += 1;
        let cat = String::from_utf8_lossy(m.str_bytes(m.h[model::h::CAT]).unwrap_or(b"")).into_owned();
        if let Some(member) = member {
            let repl = m.repl.len() >= 4 && u16_at(&m.repl, 2).unwrap_or(0) > 0;
            if let Some(t) = self.trees.get_mut(member) {
                t.repl |= repl;
            } else if self.trees.len() < TREES_MAX {
                self.trees.insert(member.to_owned(), TreeFact { cat: cat.clone(), repl });
            }
        }
        for i in 0..m.nodes.len() {
            if !self.node(&m, &cat, i) {
                self.full = true;
                break;
            }
        }
    }

    /// One node of a tree read into its class: `false` when the class table is full.
    fn node(&mut self, m: &Model, cat: &str, i: usize) -> bool {
        let rec = &m.nodes[i].rec;
        let ty = u16::from_le_bytes([rec[0], rec[1]]);
        let Some(name) = class_name(m, rec, ty) else { return true };
        let key = (cat.to_owned(), name);
        if !self.cls.contains_key(&key) && self.cls.len() >= CLASSES_MAX {
            return false;
        }
        let c = self.cls.entry(key.clone()).or_insert_with(|| Cls {
            cat: key.0.clone(),
            name: key.1.clone(),
            ty,
            uses: 0,
            flags: [0; 256],
            multi: false,
            attach: false,
            odd_child: false,
            sig: None,
            p: Default::default(),
            hp: Vec::new(),
            hin: Vec::new(),
            hall: Vec::new(),
            slots: Vec::new(),
        });
        c.uses += 1;
        c.flags[usize::from(rec[6])] += 1;
        if u16_at(rec, 4).unwrap_or(0) != 0 {
            c.attach = true;
        }
        // Its shape: each parameter, input and output by type and name (a pointer's class).
        let mut tables = Vec::with_capacity(18);
        for w in 0..18 {
            match entries_of(m, i, w) {
                Some(e) => tables.push(e),
                None => return true,
            }
        }
        let (sig, shape) = shape_of(m, &tables);
        match &c.sig {
            None => {
                c.sig = Some(sig);
                c.hp = vec![Hist::default(); shape[0].len()];
                c.hin = vec![Hist::default(); shape[1].len()];
                c.hall = vec![Hist::default(); shape[1].len()];
                c.p = shape;
            }
            Some(first) if *first != sig => {
                c.multi = true;
                return true;
            }
            Some(_) => {}
        }
        count_values(c, m, &tables);
        if ty == 0 {
            add_slots(c, m, i);
        }
        true
    }

    /// The trees read, and those not (not a tree the model reads).
    #[must_use]
    pub fn counts(&self) -> (usize, usize) {
        (self.read, self.unread)
    }

    /// Whether the class table filled up (more than 16,384 classes): the C then made no schema at all, so a caller
    /// should not write [`SchemaBuilder::finish`]'s text when this is true.
    #[must_use]
    pub fn is_full(&self) -> bool {
        self.full
    }

    /// The schema's text, `key` (what it was made of) on its second line.
    #[must_use]
    pub fn finish(self, key: &str) -> String {
        let mut o = format!("{SCHEMA_HEAD}key {key}\n");
        let mut all: Vec<&Cls> = self.cls.values().collect();
        all.sort_by(|a, b| a.cat.cmp(&b.cat).then_with(|| a.name.cmp(&b.name)));
        for c in all {
            let def = if c.ty == 0 { self.def_of(c) } else { None };
            let (tags, deny) = deny_why(c, def);
            if let Some(why) = deny {
                let _ = writeln!(o, "deny {} {} {} {tags} {why}", c.cat, c.name, c.uses);
                continue;
            }
            let _ = writeln!(o, "class {} {} {} 0 {tags}", c.cat, c.name, c.uses);
            for (k, p) in c.p[0].iter().enumerate() {
                let v = c.hp[k].mode().unwrap_or(ZERO_TOK[p.t]);
                let _ = writeln!(o, "param {} {} {v}", TNAME[p.t], p.name);
            }
            for (k, p) in c.p[1].iter().enumerate() {
                let from_def = def.and_then(|d| def_input(d, &p.name)).and_then(|(ty, e)| {
                    let dv = child(e, "default")?;
                    (def_type(ty) == Some(p.t)).then(|| def_token(dv, p.t)).flatten()
                });
                let v = from_def
                    .or_else(|| c.hin[k].mode().map(str::to_owned))
                    .or_else(|| c.hall[k].mode().map(str::to_owned));
                let _ = writeln!(o, "input {} {} {}", TNAME[p.t], p.name, v.as_deref().unwrap_or("-"));
            }
            for p in &c.p[2] {
                let _ = writeln!(o, "output {} {} {}", TNAME[p.t], p.name, p.cls.as_deref().unwrap_or("-"));
            }
            let mut slots: Vec<&String> = c.slots.iter().collect();
            slots.sort();
            for s in slots {
                let _ = writeln!(o, "slot {s}");
            }
        }
        let mut trees: Vec<(&String, &TreeFact)> = self.trees.iter().collect();
        trees.sort_by(|a, b| a.0.cmp(b.0));
        for (member, t) in trees {
            let _ = writeln!(o, "tree {member} {} {}", t.cat, u8::from(t.repl));
        }
        o
    }

    /// A class's NodeDefinition entry in its category (the first file of that category), `None` none.
    fn def_of(&self, c: &Cls) -> Option<&Node> {
        let (_, d) = self.defs.iter().find(|(cat, _)| *cat == c.cat)?;
        d.get(&c.name)
    }
}

/// A node's class name: its class's (type 0) or `#<type>` for a built-in kind; `None` for a node of no class.
fn class_name(m: &Model, rec: &[u8], ty: u16) -> Option<String> {
    let name = match ty {
        0 => String::from_utf8_lossy(m.str_bytes(u32_at(rec, 8).unwrap_or(0))?).into_owned(),
        1 | 2 | 3 | 6 | 7 => format!("#{ty}"),
        _ => return None,
    };
    (!name.is_empty()).then_some(name)
}

/// A node's shape: each parameter, input and output by type and name (a pointer's class), as a signature's lines and
/// by kind.
fn shape_of(m: &Model, tables: &[Vec<&[u8]>]) -> (String, [Vec<Param>; 3]) {
    let mut sig = String::new();
    let mut shape: [Vec<Param>; 3] = Default::default();
    for (w, entries) in tables.iter().enumerate() {
        let (t, out) = (type_of_table(w), table_of(m, w).3);
        let (kind, letter) = if w < 6 {
            (0, 'p')
        } else if out {
            (2, 'o')
        } else {
            (1, 'i')
        };
        for e in entries {
            let mask = if out { 0x7FFF_FFFF } else { 0xFFFF_FFFF };
            let pn = m.str_bytes(u32_at(e, 0).unwrap_or(0) & mask).map(|s| String::from_utf8_lossy(s).into_owned());
            let pc = if t == T_PTR && (w < 6 || out) {
                m.str_bytes(u32_at(e, 4).unwrap_or(0)).map(|s| String::from_utf8_lossy(s).into_owned())
            } else {
                None
            };
            let _ = writeln!(sig, "{letter}{t} {} {}", pn.as_deref().unwrap_or("?"), pc.as_deref().unwrap_or("-"));
            shape[kind].push(Param { t, name: pn.unwrap_or_else(|| "?".to_owned()), cls: pc });
        }
    }
    (sig, shape)
}

/// Counts a node's values in its class's histograms: an immediate not bound (to the blackboard or an expression); an
/// input neither connected nor bound.
fn count_values(c: &mut Cls, m: &Model, tables: &[Vec<&[u8]>]) {
    let (mut ki, mut kin) = (0, 0);
    for (w, entries) in tables.iter().enumerate() {
        let (t, out) = (type_of_table(w), table_of(m, w).3);
        if out {
            continue;
        }
        for e in entries {
            if w < 6 {
                if t != T_PTR && u32_at(e, 4).unwrap_or(0) & 0x8000_0000 == 0 {
                    c.hp[ki].add(&token(m, t, &e[8..]));
                }
                ki += 1;
            } else {
                let src = if t == T_PTR { 8 } else { 4 };
                let fl = u32_at(e, src + 4).unwrap_or(0);
                if t != T_PTR && u16_at(e, src) == Some(0xFFFF) && fl & 0x8000_0000 == 0 {
                    let tok = token(m, t, &e[12..]);
                    if fl & 0x0100_0000 != 0 {
                        c.hin[kin].add(&tok);
                    }
                    c.hall[kin].add(&tok);
                }
                kin += 1;
            }
        }
    }
}

/// Adds node `i`'s children's slot names to its class (a class of the game's code).
fn add_slots(c: &mut Cls, m: &Model, i: usize) {
    for k in 0..m.link_count(i, 2) {
        let Some(e) = m.link(i, 2, k) else { break };
        if e.len() != 8 {
            c.odd_child = true;
        }
        let Some(sn) = m.str_bytes(u32_at(e, 4).unwrap_or(u32::MAX)) else { continue };
        let sn = String::from_utf8_lossy(sn);
        if !c.slots.iter().any(|s| *s == sn) {
            c.slots.push(sn.into_owned());
        }
    }
}

/// A dictionary's child of `key`.
fn child<'a>(d: &'a Node, key: &str) -> Option<&'a Node> {
    d.as_dict()?.get(key)
}

/// The definition's input `name`: its type's name and its entry.
fn def_input<'a>(def: &'a Node, name: &str) -> Option<(&'a [u8], &'a Node)> {
    let ins = child(def, "Inputs")?.as_dict()?;
    ins.iter().find_map(|(ty, of)| child(of, name).map(|e| (ty, e)))
}

/// A NodeDefinition type's place (Int, Bool, Float, String, Vector3), `None` another (an enum's or a pointer's).
fn def_type(t: &[u8]) -> Option<usize> {
    [&b"Int"[..], b"Bool", b"Float", b"String", b"Vector3"].iter().position(|n| *n == t)
}

/// Whether `s` is a number as JSON writes one (with an optional + sign): what a default's text is taken as.
fn numeric(s: &[u8], whole: bool) -> bool {
    let mut p = 0;
    if matches!(s.first(), Some(b'-' | b'+')) {
        p += 1;
    }
    let mut digits = 0;
    while s.get(p).is_some_and(u8::is_ascii_digit) {
        p += 1;
        digits += 1;
    }
    if !whole && s.get(p) == Some(&b'.') {
        p += 1;
        while s.get(p).is_some_and(u8::is_ascii_digit) {
            p += 1;
            digits += 1;
        }
    }
    if digits == 0 {
        return false;
    }
    if !whole && matches!(s.get(p), Some(b'e' | b'E')) {
        p += 1;
        if matches!(s.get(p), Some(b'-' | b'+')) {
            p += 1;
        }
        if !s.get(p).is_some_and(u8::is_ascii_digit) {
            return false;
        }
        while s.get(p).is_some_and(u8::is_ascii_digit) {
            p += 1;
        }
    }
    p == s.len()
}

/// A number of a NodeDefinition default (a float, double, int, uint, or a string that is one).
fn num_of(v: &Node) -> Option<f64> {
    match v {
        Node::Float(f) => Some(f64::from(*f)),
        Node::Double(d) => Some(*d),
        Node::Int(i) => Some(f64::from(*i)),
        Node::UInt(u) => Some(f64::from(*u)),
        Node::String(s) if numeric(s, false) => std::str::from_utf8(s).ok()?.parse().ok(),
        _ => None,
    }
}

/// A NodeDefinition default of type `t` as a token, `None` when it is not one of that type.
fn def_token(v: &Node, t: usize) -> Option<String> {
    match t {
        T_BOOL => match v {
            Node::Bool(b) => Some(if *b { "true" } else { "false" }.to_owned()),
            _ => None,
        },
        T_INT => match v {
            Node::Int(i) => Some(i.to_string()),
            Node::String(s) if numeric(s, true) => {
                let x: i64 = std::str::from_utf8(s).ok()?.parse().ok()?;
                i32::try_from(x).ok().map(|x| x.to_string())
            }
            _ => None,
        },
        T_FLOAT => Some(format!("0x{:08x}", (num_of(v)? as f32).to_bits())),
        T_STRING => match v {
            Node::String(s) => Some(json_str(s)),
            _ => None,
        },
        T_VEC3 => {
            let a = v.as_array().filter(|a| a.len() == 3)?;
            let w: Vec<u32> = a.iter().map(|x| num_of(x).map(|d| (d as f32).to_bits())).collect::<Option<_>>()?;
            Some(format!("0x{:08x},0x{:08x},0x{:08x}", w[0], w[1], w[2]))
        }
        _ => None,
    }
}

/// A value of type `t` at `p` (its entry's value field) as the schema writes it.
fn token(m: &Model, t: usize, p: &[u8]) -> String {
    let w = |k: usize| u32_at(p, 4 * k).unwrap_or(0);
    match t {
        T_INT => (w(0) as i32).to_string(),
        T_BOOL => if w(0) != 0 { "true" } else { "false" }.to_owned(),
        T_FLOAT => format!("0x{:08x}", w(0)),
        T_STRING => json_str(m.str_bytes(w(0)).unwrap_or(b"")),
        T_VEC3 => format!("0x{:08x},0x{:08x},0x{:08x}", w(0), w(1), w(2)),
        _ => "-".to_owned(),
    }
}

/// Why the class may not be a new node's (`None` when it may), with its tags as the schema writes them.
fn deny_why(c: &Cls, def: Option<&Node>) -> (String, Option<String>) {
    let mut tags = String::new();
    let (mut one_shot, mut execute, mut generic) = (false, false, false);
    let mut bad_tag: Option<String> = None;
    if let Some(tg) = def.and_then(|d| child(d, "Tags")).and_then(Node::as_array) {
        for (i, t) in tg.iter().enumerate() {
            let Some(s) = t.as_bytes() else { continue };
            let s = String::from_utf8_lossy(s);
            // (a comma before each tag but the list's first entry, whatever that entry is: the C's rule)
            if i > 0 {
                tags.push(',');
            }
            tags.push_str(&s);
            match &*s {
                "OneShot" => one_shot = true,
                "Execute" => execute = true,
                "Generic" | "Blackboard" => generic = true,
                _ => {}
            }
            if bad_tag.is_none() && (s.starts_with("Event") || matches!(&*s, "Flowchart" | "Debug" | "Query")) {
                bad_tag = Some(s.into_owned());
            }
        }
    }
    if tags.is_empty() {
        tags.push('-');
    }
    let why = (|| {
        if c.multi {
            return Some("its parameters differ between the game's trees".to_owned());
        }
        if c.sig.is_none() {
            return Some("no use of it could be read".to_owned());
        }
        if c.ty != 0 {
            return None;
        }
        let Some(def) = def else { return Some("its category's NodeDefinition has no such class".to_owned()) };
        if let Some(t) = &bad_tag {
            let query = if t == "Query" { " (a condition: it needs data links)" } else { "" };
            return Some(format!("tagged {t}{query}"));
        }
        if !one_shot && !(execute && generic) {
            return Some("not tagged OneShot, nor Execute with Generic or Blackboard".to_owned());
        }
        let mut mode = 0;
        for f in 0..256 {
            if c.flags[f] > c.flags[mode] {
                mode = f;
            }
        }
        if mode != 0 {
            return Some(format!("its nodes' flags are 0x{mode:x}"));
        }
        if c.attach {
            return Some("its nodes have attachments".to_owned());
        }
        if c.odd_child {
            return Some("its children are of a kind this does not write".to_owned());
        }
        if c.p[0].iter().any(|p| p.t == T_PTR) {
            return Some("a parameter of it is a pointer".to_owned());
        }
        for p in &c.p[1] {
            if p.t == T_PTR {
                return Some("an input of it is a pointer (it needs a node or the blackboard to give it)".to_owned());
            }
            let Some((ty, _)) = def_input(def, &p.name) else {
                return Some("its NodeDefinition and its trees' inputs differ".to_owned());
            };
            if def_type(ty).is_some_and(|ft| ft != p.t) {
                return Some("its NodeDefinition and its trees' inputs differ".to_owned());
            }
        }
        None
    })();
    (tags, why)
}

// ================================================================ the schema read

/// One parameter line of a class in the schema.
#[derive(Debug, Clone, Default)]
struct SParam<'s> {
    t: usize,
    name: String,
    /// Its default's token (to the line's end), `None` none ("-").
    val: Option<&'s [u8]>,
    /// An output's pointer class.
    cls: String,
}

/// A class's lines, found in the schema's text.
#[derive(Debug, Default)]
struct SClass<'s> {
    found: bool,
    denied: bool,
    why: String,
    p: [Vec<SParam<'s>>; 3],
    slots: Vec<String>,
}

/// The next word of a line from `*s`, at most `cap - 1` bytes of it kept (the C's buffers: longer words are cut).
fn word(line: &[u8], s: &mut usize, cap: usize) -> String {
    while line.get(*s) == Some(&b' ') {
        *s += 1;
    }
    let start = *s;
    while line.get(*s).is_some_and(|&c| c != b' ' && c != b'\n') {
        *s += 1;
    }
    let w = &line[start..*s];
    String::from_utf8_lossy(&w[..w.len().min(cap - 1)]).into_owned()
}

fn lines(s: &[u8]) -> impl Iterator<Item = &[u8]> {
    s.split(|&c| c == b'\n')
}

/// The class (`cat`, `name`) of the schema.
fn schema_class<'s>(s: &'s [u8], cat: &str, name: &str) -> SClass<'s> {
    let mut c = SClass::default();
    for l in lines(s) {
        let is_class = l.len() > 6 && l.starts_with(b"class ");
        let is_deny = l.len() > 5 && l.starts_with(b"deny ");
        let mut p = 0;
        if c.found {
            if is_class || is_deny || (l.len() > 5 && l.starts_with(b"tree ")) {
                break;
            }
            let kind = match word(l, &mut p, 256).as_str() {
                "param" => 0,
                "input" => 1,
                "output" => 2,
                "slot" => 3,
                _ => continue,
            };
            if kind == 3 {
                if c.slots.len() < 16 {
                    let w = word(l, &mut p, 64);
                    if !w.is_empty() {
                        c.slots.push(w);
                    }
                }
                continue;
            }
            if c.p[kind].len() >= 64 {
                continue;
            }
            let ty = word(l, &mut p, 256);
            let mut q = SParam { name: word(l, &mut p, 128), ..SParam::default() };
            while l.get(p) == Some(&b' ') {
                p += 1;
            }
            if kind == 2 {
                q.cls = word(l, &mut p, 128);
            } else if &l[p..] != b"-" {
                q.val = Some(&l[p..]);
            }
            if let Some(t) = TNAME.iter().position(|n| *n == ty) {
                q.t = t;
                c.p[kind].push(q);
            }
        } else if is_class || is_deny {
            p = if is_class { 6 } else { 5 };
            let (lc, ln) = (word(l, &mut p, 64), word(l, &mut p, 256));
            if lc.is_empty() || ln.is_empty() || lc != cat || ln != name {
                continue;
            }
            c.found = true;
            c.denied = is_deny;
            word(l, &mut p, 32); // (its uses)
            if is_class {
                word(l, &mut p, 256); // (its flags: 0)
            }
            word(l, &mut p, 512); // (its tags)
            while l.get(p) == Some(&b' ') {
                p += 1;
            }
            if is_deny {
                let rest = String::from_utf8_lossy(&l[p..]).into_owned();
                c.why = cut(&rest, 199).to_owned();
            }
        }
    }
    c
}

/// Up to three classes of the category a new node may be, closest to `name` (the longest start in common), joined.
fn schema_near(s: &[u8], cat: &str, name: &str) -> String {
    let mut best: [(i64, String); 3] = [(-1, String::new()), (-1, String::new()), (-1, String::new())];
    for l in lines(s) {
        if !(l.len() > 6 && l.starts_with(b"class ")) {
            continue;
        }
        let mut p = 6;
        let (lc, ln) = (word(l, &mut p, 64), word(l, &mut p, 128));
        if lc.is_empty() || ln.is_empty() || lc != cat || ln.starts_with('#') {
            continue;
        }
        let k = ln.bytes().zip(name.bytes()).take_while(|(a, b)| a == b).count() as i64;
        if let Some(q) = (0..3).find(|&q| k > best[q].0) {
            best[q..].rotate_right(1);
            best[q] = (k, ln);
        }
    }
    best.iter().filter(|b| !b.1.is_empty()).map(|b| b.1.as_str()).collect::<Vec<_>>().join(", ")
}

// ================================================================ nodes added

/// The built-ins a new node may be, by "kind".
const KINDS: [(&str, u16); 5] =
    [("sequence", 2), ("simultaneous", 3), ("selector.bool", 7), ("selector.int", 1), ("selector.random", 6)];

/// The tree being added to.
struct Adding<'a> {
    m: Model,
    /// The tree's own nodes.
    nold: usize,
    /// Every new node's id, in "add"'s order.
    ids: Vec<&'a str>,
}

/// A whole number that fits `T`, `None` for another number.
fn whole_u32(n: f64) -> Option<u32> {
    (n >= 0.0 && n <= f64::from(u32::MAX) && n.fract() == 0.0).then_some(n as u32)
}
fn whole_i32(n: f64) -> Option<i32> {
    (n >= f64::from(i32::MIN) && n <= f64::from(i32::MAX) && n.fract() == 0.0).then_some(n as i32)
}

/// `strtol`/`strtoul` as the schema's tokens are read: optional spaces, an optional sign, then digits of `radix`
/// (base 16 takes a "0x" first); the value (saturated as a 64-bit long is) and the bytes read, 0 when none.
fn c_strtol(s: &[u8], radix: u32) -> (i128, usize) {
    let mut p = 0;
    while s.get(p).is_some_and(u8::is_ascii_whitespace) {
        p += 1;
    }
    let neg = s.get(p) == Some(&b'-');
    if matches!(s.get(p), Some(b'-' | b'+')) {
        p += 1;
    }
    let prefixed = s.get(p) == Some(&b'0') && matches!(s.get(p + 1), Some(b'x' | b'X'));
    if radix == 16 && prefixed && s.get(p + 2).is_some_and(u8::is_ascii_hexdigit) {
        p += 2;
    }
    let start = p;
    let mut v: i128 = 0;
    while let Some(d) = s.get(p).and_then(|&c| char::from(c).to_digit(radix)) {
        v = (v * i128::from(radix) + i128::from(d)).min(i128::from(u64::MAX) + 1);
        p += 1;
    }
    if p == start {
        return (0, 0);
    }
    (if neg { -v } else { v }, p)
}

impl Adding<'_> {
    /// A child: an existing node (its index, or its one node's name), a new one (its id), or `{"command": n}`.
    fn ref_of(&self, v: Option<&Json>, what: &str) -> Result<u32, AddError> {
        let m = &self.m;
        let nold = self.nold;
        match v {
            Some(Json::Number(n)) => match whole_u32(*n).filter(|&i| (i as usize) < nold) {
                Some(i) => Ok(i),
                None => Err(AddError::Reference(format!(
                    "{what}: the tree has no node {n:.0} (it has {nold}; a new node is named by its id)"
                ))),
            },
            Some(Json::Object(o)) => {
                let ncmd = m.h[model::h::NCMD] as usize;
                let c = v.and_then(|v| v.get("command"));
                let at = match c {
                    Some(Json::Number(n)) => whole_u32(*n).map(|i| i as usize).filter(|&i| i < ncmd),
                    Some(Json::String(s)) => (0..ncmd)
                        .find(|&k| m.str_bytes(u32_at(&m.cmds, COMMAND * k).unwrap_or(u32::MAX)) == Some(s.as_bytes())),
                    _ => None,
                };
                let Some(at) = at.filter(|_| o.len() == 1) else {
                    return Err(AddError::Reference(format!(
                        "{what}: {{\"command\": ...}} names one of the tree's {ncmd} commands, by its index or name"
                    )));
                };
                let root = u16_at(&m.cmds, COMMAND * at + 0x14).unwrap_or(u16::MAX);
                if usize::from(root) >= nold {
                    return Err(AddError::Reference(format!("{what}: command {at} starts at no node")));
                }
                Ok(u32::from(root))
            }
            Some(Json::String(s)) if !s.is_empty() => {
                if let Some(k) = self.ids.iter().position(|id| id == s) {
                    return Ok((nold + k) as u32);
                }
                let mut at = None;
                for i in 0..nold {
                    if m.str_bytes(u32_at(&m.nodes[i].rec, 8).unwrap_or(u32::MAX)) != Some(s.as_bytes()) {
                        continue;
                    }
                    if at.is_some() {
                        return Err(AddError::Reference(format!(
                            "{what}: the tree has several nodes {s}: name one by its index"
                        )));
                    }
                    at = Some(i as u32);
                }
                at.ok_or_else(|| {
                    AddError::Reference(format!(
                        "{what}: no new node has the id {}, and the tree has no node of that name",
                        cut(s, 80)
                    ))
                })
            }
            _ => Err(AddError::Reference(format!(
                "{what}: a node is its index, its name, a new node's id or {{\"command\": n}}"
            ))),
        }
    }

    /// A schema token's bytes (type `t`'s value field) into `out`: `false` when it is not a token of `t`.
    fn tok_bytes(&mut self, t: usize, tok: &[u8], out: &mut [u8]) -> bool {
        if tok.len() >= 1100 {
            return false;
        }
        match t {
            // (strtol, then the C's conversion to 32 bits: the low 32 bits)
            T_INT => put_u32(out, 0, c_strtol(tok, 10).0.clamp(i128::from(i64::MIN), i128::from(i64::MAX)) as u32),
            T_BOOL => put_u32(out, 0, u32::from(tok == b"true")),
            T_FLOAT => put_u32(out, 0, c_strtoul(tok).0),
            T_STRING => match crate::json::parse(tok) {
                Ok(Json::String(s)) => {
                    let at = self.m.string(&s);
                    put_u32(out, 0, at);
                }
                _ => return false,
            },
            T_VEC3 => {
                let mut p = 0;
                for i in 0..3 {
                    let (v, used) = c_strtoul(&tok[p..]);
                    put_u32(out, 4 * i, v);
                    p += used;
                    if i < 2 {
                        if tok.get(p) != Some(&b',') {
                            return false;
                        }
                        p += 1;
                    }
                }
            }
            _ => return false,
        }
        true
    }

    /// A mod's value `v` of type `t` into `out`.
    fn val_bytes(&mut self, t: usize, v: &Json, out: &mut [u8], what: &str) -> Result<(), AddError> {
        let bad = |s: &str| Err(AddError::Value(format!("{what} {s}")));
        match t {
            T_INT => match v.as_f64().and_then(whole_i32) {
                Some(i) => put_u32(out, 0, i as u32),
                None => return bad("is an int: a whole number of 32 bits"),
            },
            T_BOOL => match v.as_bool() {
                Some(b) => put_u32(out, 0, u32::from(b)),
                None => return bad("is a bool: true or false"),
            },
            T_FLOAT => match v.as_f64().filter(|n| (-3.4e38..=3.4e38).contains(n)) {
                Some(n) => put_u32(out, 0, (n as f32).to_bits()),
                None => return bad("is a float: a number"),
            },
            T_STRING => match v.as_str().filter(|s| s.len() <= 1023) {
                Some(s) => {
                    let at = self.m.string(s);
                    put_u32(out, 0, at);
                }
                None => return bad("is a string (at most 1023 bytes)"),
            },
            T_VEC3 => {
                let Some(a) = v.as_array().filter(|a| a.len() == 3) else { return bad("is a vec3: [x, y, z]") };
                for (i, e) in a.iter().enumerate() {
                    let Some(n) = e.as_f64() else { return bad("is a vec3: [x, y, z] of numbers") };
                    put_u32(out, 4 * i, (n as f32).to_bits());
                }
            }
            _ => return bad("is a pointer: it has no value"),
        }
        Ok(())
    }

    /// One new node, add[k] (its index nold + k).
    fn add_one(&mut self, k: usize, d: &Json, schema: &[u8], cat: &str) -> Result<(), AddError> {
        let what = format!("add[{k}] ({})", self.ids[k]);
        let kind = d.get("kind").and_then(Json::as_str);
        let (ty, name) = node_type(&what, kind, d.get("class").and_then(Json::as_str))?;
        let shown = kind.unwrap_or(&name).to_owned();
        let c = schema_class(schema, cat, &name);
        if !c.found {
            let near = schema_near(schema, cat, &name);
            let near = if near.is_empty() { String::new() } else { format!("; near it: {near}") };
            return Err(AddError::Class(format!(
                "{what}: {name} is no class the game's {cat} trees use (the game may not have it there){near}"
            )));
        }
        if c.denied {
            return Err(AddError::Class(format!("{what}: {shown} may not be a new node: {}", c.why)));
        }
        let params = d.get("params");
        let inputs = d.get("inputs");
        check_members(&c, params, inputs, &what, &shown)?;
        let mut body = vec![0u8; BODY];
        self.put_members(&mut body, &c, params, inputs, &what, &shown)?;
        let (ents, esz) = self.child_entries(ty, d, &c, &what, &name, kind.unwrap_or(""))?;
        if ty != 0 && ty != 1 && ty != 6 && d.get("cases").is_some() {
            return Err(AddError::Children(format!("{what}: \"cases\" is a selector.int's")));
        }
        self.append_node(k, ty, &name, body, &ents, esz)
    }

    /// The node's body: its parameters (each of its class's, in its order), inputs and outputs, each type's put in the
    /// model's arrays and counted in `body`.
    fn put_members(
        &mut self,
        body: &mut [u8],
        c: &SClass<'_>,
        params: Option<&Json>,
        inputs: Option<&Json>,
        what: &str,
        shown: &str,
    ) -> Result<(), AddError> {
        for (pk, members) in c.p.iter().enumerate() {
            let given = match pk {
                0 => params,
                1 => inputs,
                _ => None,
            };
            for t in 0..TYPES {
                let (arr_index, sz) = match pk {
                    0 => (t, IMM_SIZE[t]),
                    1 => (2 * t, IN_SIZE[t]),
                    _ => (2 * t + 1, OUT_SIZE[t]),
                };
                let arr_len = if pk == 0 { self.m.imm[arr_index].len() } else { self.m.io[arr_index].len() };
                let first = (arr_len / sz) as u32;
                let mut count = 0u32;
                for p in members.iter().filter(|p| p.t == t) {
                    let e = self.member_entry(pk, t, p, given, what, shown)?;
                    let arr = if pk == 0 { &mut self.m.imm[arr_index] } else { &mut self.m.io[arr_index] };
                    arr.extend_from_slice(&e[..sz]);
                    count += 1;
                }
                let at = if pk == 0 { 8 * t } else { 0x30 + 8 * arr_index };
                put_u32(body, at, first);
                put_u32(body, at + 4, count);
            }
        }
        Ok(())
    }

    /// One parameter (`pk` 0), input (1) or output (2) `p` of type `t`: its entry, of the value given or its default.
    fn member_entry(
        &mut self,
        pk: usize,
        t: usize,
        p: &SParam<'_>,
        given: Option<&Json>,
        what: &str,
        shown: &str,
    ) -> Result<[u8; 24], AddError> {
        let mut e = [0u8; 24];
        let role = ["parameter", "input", "output"][pk];
        let w = format!("{what}: {shown}'s {role} {}", p.name);
        let s = self.m.string(&p.name);
        put_u32(&mut e, 0, s);
        if pk == 2 {
            if t == T_PTR {
                let pc = self.m.string(&p.cls);
                put_u32(&mut e, 4, pc);
            }
            return Ok(e);
        }
        if t == T_PTR {
            return Err(AddError::Param(format!("{w} is a pointer: a new node cannot have one yet")));
        }
        let v = given.and_then(|g| g.get(&p.name));
        let val = if pk == 0 { 8 } else { 12 };
        if pk == 1 {
            put_u16(&mut e, 4, 0xFFFF);
            put_u16(&mut e, 6, 0);
            put_u32(&mut e, 8, if v.is_some() { F_GIVEN } else { F_DEFAULT });
        }
        if let Some(v) = v {
            self.val_bytes(t, v, &mut e[val..], &w)?;
        } else if let Some(tok) = p.val {
            if !self.tok_bytes(t, tok, &mut e[val..]) {
                return Err(AddError::Value(format!("{w}: the schema's default is not one")));
            }
        } else {
            return Err(AddError::Value(format!("{w} has no default: give it a value")));
        }
        Ok(e)
    }

    /// Its children, by its kind's rules: each entry (node, name, extra words), and the bytes of each kept.
    fn child_entries(
        &mut self,
        ty: u16,
        d: &Json,
        c: &SClass<'_>,
        what: &str,
        name: &str,
        kind_name: &str,
    ) -> Result<(Vec<[u8; 16]>, usize), AddError> {
        let mut ents: Vec<[u8; 16]> = Vec::new();
        let children = d.get("children");
        let esz = match ty {
            2 | 3 => {
                self.list_children(children, what, kind_name, &mut ents)?;
                8
            }
            7 => {
                self.bool_children(children, what, &mut ents)?;
                8
            }
            1 => {
                self.int_children(d, what, &mut ents)?;
                16
            }
            6 => {
                self.random_children(d, children, what, &mut ents)?;
                16
            }
            _ => {
                self.slot_children(children, c, what, name, &mut ents)?;
                8
            }
        };
        Ok((ents, esz))
    }

    /// A sequence's or simultaneous's children: a list of 1 to 255 nodes.
    fn list_children(
        &mut self,
        children: Option<&Json>,
        what: &str,
        kind_name: &str,
        ents: &mut Vec<[u8; 16]>,
    ) -> Result<(), AddError> {
        let Some(list) = children.and_then(Json::as_array).filter(|a| (1..=255).contains(&a.len())) else {
            return Err(AddError::Children(format!(
                "{what}: a {kind_name}'s \"children\" is a list of 1 to 255 nodes"
            )));
        };
        for (q, ch) in list.iter().enumerate() {
            let to = self.ref_of(Some(ch), &format!("{what}: children[{q}]"))?;
            let empty = self.m.string("");
            ents.push(entry(to, empty, 0));
        }
        Ok(())
    }

    /// A selector.bool's children: { true: <node>, false: <node> }.
    fn bool_children(&mut self, children: Option<&Json>, what: &str, ents: &mut Vec<[u8; 16]>) -> Result<(), AddError> {
        let side = |key: &str| children.and_then(|ch| ch.get(key));
        let ok = children.and_then(Json::as_object).is_some_and(|o| o.len() == 2)
            && side("true").is_some()
            && side("false").is_some();
        if !ok {
            return Err(AddError::Children(format!(
                "{what}: a selector.bool's \"children\" is {{ true: <node>, false: <node> }}"
            )));
        }
        for (side, label) in [("true", "True"), ("false", "False")] {
            let to = self.ref_of(children.and_then(|ch| ch.get(side)), &format!("{what}: children.{side}"))?;
            let lab = self.m.string(label);
            ents.push(entry(to, lab, 0));
        }
        Ok(())
    }

    /// A selector.int's children: its "cases" (each a whole number and a node), then its "default".
    fn int_children(&mut self, d: &Json, what: &str, ents: &mut Vec<[u8; 16]>) -> Result<(), AddError> {
        let cases = d.get("cases").and_then(Json::as_array).filter(|a| (1..=254).contains(&a.len()));
        let def = d.get("default");
        let (Some(cases), Some(def)) = (cases, def) else {
            return Err(AddError::Children(format!(
                "{what}: a selector.int has \"cases\" (1 to 254 of {{ is: <int>, child: <node> }}) and \"default\": <node>"
            )));
        };
        for (q, cs) in cases.iter().enumerate() {
            let w = format!("{what}: cases[{q}]");
            let is = cs.as_object().and_then(|_| cs.get("is")).and_then(Json::as_f64).and_then(whole_i32);
            // (a case is an object of exactly "is" and "child")
            let count = cs.as_object().map_or(0, <[(String, Json)]>::len);
            let Some(is) = is.filter(|_| count == 2) else {
                return Err(AddError::Children(format!("{w} is {{ is: <a whole number>, child: <node> }}")));
            };
            if ents.iter().any(|e| u32_at(e, 12).unwrap_or(0) as i32 == is) {
                return Err(AddError::Children(format!("{w}: case {is} is there twice")));
            }
            let to = self.ref_of(cs.get("child"), &w)?;
            let empty = self.m.string("");
            ents.push(entry(to, empty, is as u32));
        }
        let to = self.ref_of(Some(def), &format!("{what}: default"))?;
        let empty = self.m.string("");
        ents.push(entry(to, empty, 0));
        Ok(())
    }

    /// A selector.random's children: a list of 1 to 255 nodes, with "weights" (each 1 when left out).
    fn random_children(
        &mut self,
        d: &Json,
        children: Option<&Json>,
        what: &str,
        ents: &mut Vec<[u8; 16]>,
    ) -> Result<(), AddError> {
        let weights = d.get("weights");
        let list = children.and_then(Json::as_array).filter(|a| (1..=255).contains(&a.len()));
        let wl = weights.map(|w| w.as_array().filter(|a| Some(a.len()) == list.map(<[Json]>::len)));
        let (Some(list), None | Some(Some(_))) = (list, wl) else {
            return Err(AddError::Children(format!(
                "{what}: a selector.random's \"children\" is a list of 1 to 255 nodes, \"weights\" (each 1 when left out) one number a child"
            )));
        };
        let wl = wl.flatten();
        for (q, ch) in list.iter().enumerate() {
            let weight = match wl.map(|a| &a[q]) {
                None => 1.0,
                Some(Json::Number(n)) if *n > 0.0 && *n <= 3.4e38 => *n,
                Some(_) => {
                    return Err(AddError::Children(format!("{what}: weights[{q}] is a number above 0")));
                }
            };
            let to = self.ref_of(Some(ch), &format!("{what}: children[{q}]"))?;
            let empty = self.m.string("");
            ents.push(entry(to, empty, (weight as f32).to_bits()));
        }
        Ok(())
    }

    /// A class's children (when given): an object by its child slots.
    fn slot_children(
        &mut self,
        children: Option<&Json>,
        c: &SClass<'_>,
        what: &str,
        name: &str,
        ents: &mut Vec<[u8; 16]>,
    ) -> Result<(), AddError> {
        let Some(ch) = children else { return Ok(()) };
        let fits = ch.as_object().is_some_and(|o| o.len() <= c.slots.len());
        if !fits {
            let list = if c.slots.is_empty() { "it has none".to_owned() } else { c.slots.join(", ") };
            return Err(AddError::Children(format!(
                "{what}: {name}'s \"children\" is an object by its slots ({list})"
            )));
        }
        for (key, v) in ch.as_object().unwrap_or(&[]) {
            let w = format!("{what}: children.{key}");
            if !c.slots.iter().any(|s| s == key) {
                return Err(AddError::Children(format!("{w}: {name} has no child slot {}", cut(key, 60))));
            }
            let to = self.ref_of(Some(v), &w)?;
            let lab = self.m.string(key);
            ents.push(entry(to, lab, 0));
        }
        Ok(())
    }

    /// The record and body of add[k], its children's entries `ents` (`esz` bytes of each) after the offset table, and
    /// a GUID of its own; appended to the model.
    fn append_node(
        &mut self,
        k: usize,
        ty: u16,
        name: &str,
        mut body: Vec<u8>,
        ents: &[[u8; 16]],
        esz: usize,
    ) -> Result<(), AddError> {
        // The record and body: the links of type 2 its children, their entries after the offset table.
        let nk = ents.len();
        body[0x94] = nk as u8;
        for t in 3..10 {
            body[0x91 + 2 * t] = nk as u8;
        }
        let mut bn = BODY + 4 * nk;
        body.resize(bn, 0);
        for (q, e) in ents.iter().enumerate() {
            put_u32(&mut body, BODY + 4 * q, bn as u32);
            body.extend_from_slice(&e[..esz]);
            bn += esz;
        }
        let mut rec = [0u8; NODE];
        let nm = self.m.string(if ty != 0 { "" } else { name });
        put_u16(&mut rec, 0, ty);
        put_u32(&mut rec, 8, nm);
        put_u32(&mut rec, 0xC, if ty != 0 { 0 } else { murmur3(name.as_bytes()) });
        put_u32(&mut rec, 0x20, (self.m.attidx.len() / 4) as u32);
        // A GUID of its own: of the tree's name, its id and its place, none of the file's.
        let file = self.m.str_bytes(self.m.h[model::h::FILE]).unwrap_or(b"").to_vec();
        for salt in 0u32.. {
            for q in 0..4 {
                let mut seed = file.clone();
                seed.extend_from_slice(format!("/{}/{k}/{salt}/{q}", self.ids[k]).as_bytes());
                // (the C wrote the seed in 300 bytes)
                seed.truncate(299);
                put_u32(&mut rec, 0x2C + 4 * q, murmur3(&seed));
            }
            if !self.m.nodes.iter().any(|nd| nd.rec[0x2C..0x3C] == rec[0x2C..0x3C]) {
                break;
            }
        }
        if self.m.append(&rec, &body, nk).is_none() {
            return Err(AddError::TooManyNodes);
        }
        Ok(())
    }
}

/// A new node's type and name: of its "kind" (a built-in's number, named #<n>) or its "class" (type 0).
fn node_type(what: &str, kind: Option<&str>, cls: Option<&str>) -> Result<(u16, String), AddError> {
    match (kind, cls) {
        (Some(_), Some(_)) => {
            Err(AddError::Class(format!("{what}: a new node has a \"kind\" or a \"class\", not both")))
        }
        (Some(kind), None) => match KINDS.iter().find(|(n, _)| *n == kind) {
            Some(&(_, t)) => Ok((t, format!("#{t}"))),
            None => Err(AddError::Class(format!(
                "{what}: \"kind\" is sequence, simultaneous, selector.bool, selector.int or selector.random"
            ))),
        },
        // (the C kept a class's name in 160 bytes)
        (None, Some(cls)) => Ok((0, cut(cls, 159).to_owned())),
        (None, None) => Err(AddError::Class(format!(
            "{what}: a new node has a \"kind\" (a built-in) or a \"class\" (one of the game's)"
        ))),
    }
}

/// Each parameter and input named in `params` and `inputs` is its class's, of the right one of the two.
fn check_members(
    c: &SClass<'_>,
    params: Option<&Json>,
    inputs: Option<&Json>,
    what: &str,
    shown: &str,
) -> Result<(), AddError> {
    for pk in 0..2 {
        let Some(given) = (if pk == 1 { inputs } else { params }) else { continue };
        let Some(members) = given.as_object() else {
            let which = if pk == 1 { "inputs" } else { "params" };
            return Err(AddError::Param(format!("{what}: \"{which}\" is an object of names and values")));
        };
        for (key, _) in members {
            if c.p[pk].iter().any(|p| p.name == *key) {
                continue;
            }
            let other = c.p[1 - pk].iter().any(|p| p.name == *key);
            let hint = match (other, pk) {
                (false, _) => "",
                (true, 1) => ": it is a parameter, in \"params\"",
                (true, _) => ": it is an input, in \"inputs\"",
            };
            let list = if c.p[pk].is_empty() {
                "none".to_owned()
            } else {
                c.p[pk].iter().map(|p| format!("{} {}", TNAME[p.t], p.name)).collect::<Vec<_>>().join(", ")
            };
            let (one, many) = if pk == 1 { ("input", "inputs") } else { ("parameter", "parameters") };
            return Err(AddError::Param(format!(
                "{what}: {shown} has no {one} \"{}\"{hint} (its {many}: {list})",
                cut(key, 80)
            )));
        }
    }
    Ok(())
}

/// A child entry: its node, its name and its extra word.
fn entry(to: u32, name: u32, extra: u32) -> [u8; 16] {
    let mut e = [0u8; 16];
    put_u32(&mut e, 0, to);
    put_u32(&mut e, 4, name);
    put_u32(&mut e, 12, extra);
    e
}

/// `strtoul` in base 16 cut to 32 bits, as the schema's float and vec3 tokens are read: the value and the bytes read.
fn c_strtoul(s: &[u8]) -> (u32, usize) {
    let (v, used) = c_strtol(s, 16);
    // (strtoul saturates at the largest unsigned long; a '-' negates in its unsigned arithmetic)
    let v = v.clamp(-i128::from(u64::MAX), i128::from(u64::MAX));
    let v = if v < 0 { (v.unsigned_abs() as u64).wrapping_neg() } else { v as u64 };
    (v as u32, used)
}

/// The nodes of `add` (content.tree's "add": an array of {id, kind | class, params, inputs, children, cases, default,
/// weights}) appended to the tree `src` (after its own: no node of it moves), each checked against the schema (its
/// text): its class one a new node may be in the tree's category, every parameter and input it names its class's and
/// of its type, every parameter of its class written (its default where the mod gives none), its children the nodes
/// its kind takes. A child is an existing node (its index, or its name when one node has it), another new node (its
/// id), or `{ "command": n }` (the node command n, its index or name, starts at in `src`). The tree with them, or why
/// not ("add[1] (wait): ...", naming the valid alternatives).
pub fn add(src: &[u8], add: &Json, schema: &[u8]) -> Result<Vec<u8>, AddError> {
    let list = add.as_array().filter(|a| (1..=ADD_MAX).contains(&a.len())).ok_or(AddError::List)?;
    if !schema.starts_with(SCHEMA_HEAD.as_bytes()) {
        return Err(AddError::NoSchema);
    }
    let m = Model::read(src).map_err(AddError::NotAddable)?;
    if m.repl.len() >= 4 && u16_at(&m.repl, 2).unwrap_or(0) != 0 {
        return Err(AddError::ChildReplacement);
    }
    // (the C kept the category's name in 64 bytes)
    let cat = String::from_utf8_lossy(m.str_bytes(m.h[model::h::CAT]).unwrap_or(b"")).into_owned();
    let cat = cut(&cat, 63).to_owned();
    if m.nodes.len() + list.len() > NODES_MAX {
        return Err(AddError::TooManyNodes);
    }
    let mut ids: Vec<&str> = Vec::with_capacity(list.len());
    for (k, d) in list.iter().enumerate() {
        let id =
            d.as_object().and_then(|_| d.get("id")).and_then(Json::as_str).filter(|id| !id.is_empty() && id.len() < 32);
        let Some(id) = id else {
            return Err(AddError::Id(format!("add[{k}]: a new node has an \"id\" (1 to 31 bytes)")));
        };
        if ids.contains(&id) {
            return Err(AddError::Id(format!("add[{k}]: the id {id} is there twice")));
        }
        ids.push(id);
    }
    let mut g = Adding { nold: m.nodes.len(), m, ids };
    for (k, d) in list.iter().enumerate() {
        g.add_one(k, d, schema, &cat)?;
    }
    g.m.write().map_err(|_| AddError::TooLarge)
}

/// The check of a tree that gained nodes: `made` (the file as it goes into the pack) read again with the model's strict
/// reader, its counts exact, every child link, data link, input source and command root a node of it, its child links
/// with no cycle, every one of its `nadd` new nodes reached from a command; and every node of `src` the mod did not
/// name (`touched[i]` false) the same as in `src`, byte for byte, with every section that holds no node the same (the
/// blackboard's defaults aside when `bb_changed`).
pub fn check(src: &[u8], made: &[u8], nadd: usize, touched: &[bool], bb_changed: bool) -> Result<(), AddError> {
    let a = Model::read(src).map_err(AddError::NotStrict)?;
    let b = Model::read(made).map_err(AddError::NotStrict)?;
    let (na, nb) = (a.nodes.len(), b.nodes.len());
    if nb != na + nadd {
        return fail(format!("the tree made has {nb} nodes, not {}", na + nadd));
    }
    check_kept(&a, &b, touched, bb_changed)?;
    check_links(&b)?;
    let roots: Vec<usize> =
        b.cmds.as_chunks::<COMMAND>().0.iter().map(|c| usize::from(u16::from_le_bytes([c[0x14], c[0x15]]))).collect();
    if let Some(c) = roots.iter().position(|&r| r >= nb) {
        return fail(format!("command {c} starts at no node"));
    }
    check_no_cycle(&b)?;
    check_reached(&b, &roots, na)
}

/// [`check`]'s failure.
fn fail(s: String) -> Result<(), AddError> {
    Err(AddError::Check(s))
}

/// The nodes nothing named and the sections that hold no node: the same in `b` as in `a`.
fn check_kept(a: &Model, b: &Model, touched: &[bool], bb_changed: bool) -> Result<(), AddError> {
    for i in 0..a.nodes.len() {
        if !touched.get(i).copied().unwrap_or(false) && !Model::same_node(a, i, b, i) {
            return fail(format!("node {i} changed, which nothing named"));
        }
    }
    // The sections that hold no node: the same.
    let exb = |m: &Model| m.exb.clone().unwrap_or_default();
    let same = a.attidx == b.attidx
        && a.multi == b.multi
        && a.resident == b.resident
        && a.query == b.query
        && exb(a) == exb(b)
        && a.module == b.module
        && a.action == b.action
        && a.hash == b.hash
        && a.repl == b.repl
        && a.x6c == b.x6c
        && a.enumr == b.enumr;
    if !same {
        return fail("a section of the tree changed that nothing named".to_owned());
    }
    // (an attachment entry's +4, its body's offset, moves with the file)
    if a.atts.len() != b.atts.len() || a.atts.iter().zip(&b.atts).any(|(x, y)| x[..4] != y[..4] || x[8..] != y[8..]) {
        return fail("the tree's attachments changed".to_owned());
    }
    if a.bb.len() != b.bb.len() || (!bb_changed && a.bb != b.bb) {
        return fail("the tree's blackboard changed".to_owned());
    }
    if !b.pool.starts_with(&a.pool) {
        return fail("the tree's strings moved".to_owned());
    }
    if a.cmds.len() != b.cmds.len() {
        return fail("the tree's commands changed".to_owned());
    }
    for (c, (p, q)) in a.cmds.as_chunks::<COMMAND>().0.iter().zip(b.cmds.as_chunks::<COMMAND>().0).enumerate() {
        if p[..0x14] != q[..0x14] || p[0x16..0x18] != q[0x16..0x18] {
            return fail(format!("command {c} changed"));
        }
    }
    let keep = [model::h::NCMD, model::h::NOUT, model::h::CAT, model::h::CATNUM, model::h::X54, model::h::X58];
    if keep.iter().any(|&k| a.h[k] != b.h[k]) {
        return fail("the tree's header changed".to_owned());
    }
    Ok(())
}

/// Every link of `b` a node of it, and every input from one.
fn check_links(b: &Model) -> Result<(), AddError> {
    let nb = b.nodes.len();
    for i in 0..nb {
        for lt in (0..10).filter(|&lt| lt != 3) {
            // (a link of type 3, a resident update's, holds an index of its section)
            for k in 0..b.link_count(i, lt) {
                let Some(to) = b.link(i, lt, k).and_then(|e| u32_at(e, 0)) else {
                    return fail(format!("node {i}'s links are out of place"));
                };
                if to as usize >= nb && !(lt == 2 && to == 0x7FFF) {
                    return fail(format!("node {i} links to no node ({to})"));
                }
            }
        }
        for (t, &in_size) in IN_SIZE.iter().enumerate() {
            let pp = 0x30 + 16 * t;
            let body = &b.nodes[i].body;
            let (first, count) = (u32_at(body, pp).unwrap_or(0) as usize, u32_at(body, pp + 4).unwrap_or(0) as usize);
            let arr = &b.io[2 * t];
            if (first + count) * in_size > arr.len() {
                return fail(format!("node {i}'s inputs are outside their array"));
            }
            for k in 0..count {
                let e = (first + k) * in_size + if t == T_PTR { 8 } else { 4 };
                let src_node = u16_at(arr, e).unwrap_or(0) as i16;
                if src_node >= 0 && src_node as usize >= nb {
                    return fail(format!("node {i}'s input comes from no node"));
                }
            }
        }
    }
    Ok(())
}

/// No node of `b` leads back to itself through its children. A walk of the child links from each node: 1 on the path,
/// 2 done; a node met again on the path is a cycle.
fn check_no_cycle(b: &Model) -> Result<(), AddError> {
    let nb = b.nodes.len();
    let mut state = vec![0u8; nb];
    for r in 0..nb {
        if state[r] != 0 {
            continue;
        }
        let mut stack: Vec<(usize, usize)> = vec![(r, 0)];
        state[r] = 1;
        while let Some(top) = stack.last_mut() {
            let (i, at) = *top;
            if at >= b.link_count(i, 2) {
                state[i] = 2;
                stack.pop();
                continue;
            }
            top.1 += 1;
            let Some(to) = b.link(i, 2, at).and_then(|e| u32_at(e, 0)) else { continue };
            if to == 0x7FFF {
                continue;
            }
            let to = to as usize;
            match state.get(to) {
                Some(1) => return fail(format!("node {to} leads back to itself through its children")),
                Some(0) => {
                    state[to] = 1;
                    stack.push((to, 0));
                }
                _ => {}
            }
        }
    }
    Ok(())
}

/// Every new node of `b` (from `na` on) reached from a command's root.
fn check_reached(b: &Model, roots: &[usize], na: usize) -> Result<(), AddError> {
    let nb = b.nodes.len();
    let mut seen = vec![false; nb];
    let mut stack: Vec<usize> = Vec::new();
    for &r in roots {
        if !seen[r] {
            seen[r] = true;
            stack.push(r);
        }
    }
    while let Some(i) = stack.pop() {
        for k in 0..b.link_count(i, 2) {
            let Some(to) = b.link(i, 2, k).and_then(|e| u32_at(e, 0)) else { continue };
            let to = to as usize;
            if to < nb && !seen[to] {
                seen[to] = true;
                stack.push(to);
            }
        }
    }
    if let Some(i) = (na..nb).find(|&i| !seen[i]) {
        return fail(format!(
            "add[{}]: no command reaches it (link it from a node of the tree, or make it a command's root)",
            i - na
        ));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::model::tests::sample;
    use super::*;

    const SCHEMA: &str = "longshot ainb schema 1\nkey test\n\
        class AI #2 3 0 -\n\
        class AI #7 1 0 -\n\
        class AI Wait 5 0 OneShot\n\
        param float Time 0x3f800000\n\
        input int Count 2\n\
        output bool Done -\n\
        deny AI Watch 2 Query tagged Query (a condition: it needs data links)\n\
        class AI WaitLong 1 0 OneShot\n\
        input int Steps -\n\
        tree AI/x.ainb AI 0\n";

    fn json(s: &str) -> Json {
        crate::json::parse(s.as_bytes()).unwrap()
    }

    #[test]
    fn murmur3_is_the_games() {
        assert_eq!(murmur3(b"PlayerStatus.Life"), 0x31ab_5580);
        assert_eq!(murmur3(b""), 0);
    }

    /// A sequence and a Wait added after the tree's two nodes, then the command made to start at the sequence: the
    /// check takes it, and refuses it while no command reaches the new nodes.
    #[test]
    fn adds_nodes_and_checks_them() {
        let src = sample(&["Root", "Leaf"]).write().unwrap();
        let spec = json(
            r#"[{"id": "seq", "kind": "sequence", "children": [{"command": 0}, "w"]},
                {"id": "w", "class": "Wait", "params": {"Time": 2.5}, "inputs": {"Count": 7}}]"#,
        );
        let made = add(&src, &spec, SCHEMA.as_bytes()).unwrap();
        let m = Model::read(&made).unwrap();
        assert_eq!(m.nodes.len(), 4);
        assert_eq!(u16_at(&m.nodes[2].rec, 0), Some(2), "a sequence");
        assert_eq!(m.link_count(2, 2), 2);
        assert_eq!(u32_at(m.link(2, 2, 0).unwrap(), 0), Some(0), "the node command 0 starts at");
        assert_eq!(u32_at(m.link(2, 2, 1).unwrap(), 0), Some(3), "the new Wait, by its id");
        assert_eq!(m.str(u32_at(&m.nodes[3].rec, 8).unwrap()), Some("Wait"));
        assert_eq!(u32_at(&m.nodes[3].rec, 0xC), Some(murmur3(b"Wait")));
        // (the Wait's float parameter is the mod's 2.5, its input the mod's 7, given)
        let imm = &m.imm[2][12..24];
        assert_eq!(u32_at(imm, 8), Some(2.5f32.to_bits()));
        let input = &m.io[0];
        assert_eq!(u32_at(input, 8), Some(F_GIVEN));
        assert_eq!(u32_at(input, 12), Some(7));
        assert!(m.io[3].len() == 4, "its bool output");

        let touched = [false, false];
        let e = check(&src, &made, 2, &touched, false).unwrap_err();
        assert_eq!(
            e,
            AddError::Check(
                "add[0]: no command reaches it (link it from a node of the tree, or make it a command's root)"
                    .to_owned()
            )
        );
        let mut rooted = m.clone();
        rooted.cmds[0x14..0x16].copy_from_slice(&2u16.to_le_bytes());
        let rooted = rooted.write().unwrap();
        assert_eq!(check(&src, &rooted, 2, &touched, false), Ok(()));
        assert!(matches!(check(&src, &rooted, 1, &touched, false), Err(AddError::Check(_))), "the count is exact");
    }

    #[test]
    fn defaults_come_from_the_schema() {
        let src = sample(&["Root"]).write().unwrap();
        let made = add(&src, &json(r#"[{"id": "w", "class": "Wait"}]"#), SCHEMA.as_bytes()).unwrap();
        let m = Model::read(&made).unwrap();
        assert_eq!(u32_at(&m.imm[2][12..], 8), Some(0x3f80_0000));
        assert_eq!(u32_at(&m.io[0], 8), Some(F_DEFAULT));
        assert_eq!(u32_at(&m.io[0], 12), Some(2));
        let e = add(&src, &json(r#"[{"id": "w", "class": "WaitLong"}]"#), SCHEMA.as_bytes()).unwrap_err();
        assert_eq!(e, AddError::Value("add[0] (w): WaitLong's input Steps has no default: give it a value".to_owned()));
    }

    #[test]
    fn refusals_name_what_is_wrong() {
        let src = sample(&["Root", "Root"]).write().unwrap();
        let s = SCHEMA.as_bytes();
        let err = |a: &str| add(&src, &json(a), s).unwrap_err().to_string();
        assert_eq!(err("[]"), "\"add\" is a list of 1 to 256 new nodes");
        assert_eq!(add(&src, &json(r#"[{"id":"a","kind":"sequence"}]"#), b"x").unwrap_err(), AddError::NoSchema);
        assert_eq!(err(r#"[{"kind":"sequence"}]"#), "add[0]: a new node has an \"id\" (1 to 31 bytes)");
        assert_eq!(err(r#"[{"id":"a","class":"Wait"},{"id":"a","class":"Wait"}]"#), "add[1]: the id a is there twice");
        assert_eq!(
            err(r#"[{"id":"a","class":"Wiat"}]"#),
            "add[0] (a): Wiat is no class the game's AI trees use (the game may not have it there); near it: Wait, WaitLong"
        );
        assert_eq!(
            err(r#"[{"id":"a","class":"Watch"}]"#),
            "add[0] (a): Watch may not be a new node: tagged Query (a condition: it needs data links)"
        );
        assert_eq!(
            err(r#"[{"id":"a","class":"Wait","params":{"Count":1}}]"#),
            "add[0] (a): Wait has no parameter \"Count\": it is an input, in \"inputs\" (its parameters: float Time)"
        );
        assert_eq!(
            err(r#"[{"id":"a","class":"Wait","params":{"Time":"x"}}]"#),
            "add[0] (a): Wait's parameter Time is a float: a number"
        );
        assert_eq!(
            err(r#"[{"id":"a","kind":"sequence","children":["Root"]}]"#),
            "add[0] (a): children[0]: the tree has several nodes Root: name one by its index"
        );
        assert_eq!(
            err(r#"[{"id":"a","kind":"sequence","children":[9]}]"#),
            "add[0] (a): children[0]: the tree has no node 9 (it has 2; a new node is named by its id)"
        );
        assert_eq!(
            err(r#"[{"id":"a","kind":"selector.bool","children":{"true":0}}]"#),
            "add[0] (a): a selector.bool's \"children\" is { true: <node>, false: <node> }"
        );
    }

    #[test]
    fn a_cycle_is_refused() {
        let src = sample(&["Root"]).write().unwrap();
        let made = add(
            &src,
            &json(r#"[{"id":"a","kind":"sequence","children":["b"]},{"id":"b","kind":"sequence","children":["a"]}]"#),
            SCHEMA.as_bytes(),
        )
        .unwrap();
        let e = check(&src, &made, 2, &[false], false).unwrap_err();
        assert!(e.to_string().contains("leads back to itself through its children"), "{e}");
    }

    #[test]
    fn the_schema_is_made_of_the_trees_and_definitions() {
        let mut defs = byml::Dict::new();
        let mut wait = byml::Dict::new();
        wait.insert("Tags", Node::Array(vec![Node::string("OneShot")]));
        defs.insert("Root", Node::Dict(wait));
        let doc = byml::Document { big_endian: false, version: 7, root: Some(Node::Dict(defs)) };
        let mut b = SchemaBuilder::new();
        assert!(b.definitions("AI", &doc.write().unwrap()));
        assert!(!b.definitions("AI", b"not byml"));
        b.tree(Some("AI/x.ainb"), &sample(&["Root", "Leaf"]).write().unwrap());
        b.tree(None, b"not a tree");
        assert_eq!(b.counts(), (1, 1));
        assert!(!b.is_full());
        let text = b.finish("k");
        assert!(text.starts_with("longshot ainb schema 1\nkey k\n"), "{text}");
        assert!(text.contains("deny AI Leaf 1 - its category's NodeDefinition has no such class\n"), "{text}");
        assert!(text.contains("class AI Root 1 0 OneShot\nparam float Time 0x3f800000\nslot Next\n"), "{text}");
        assert!(text.ends_with("tree AI/x.ainb AI 0\n"), "{text}");
    }

    #[test]
    fn tokens_read_as_the_c_read_them() {
        assert_eq!(c_strtoul(b"0x3f800000"), (0x3f80_0000, 10));
        assert_eq!(c_strtoul(b"zz"), (0, 0));
        assert_eq!(c_strtol(b"-12", 10).0, -12);
        assert!(numeric(b"+1.5e3", false));
        assert!(!numeric(b"1.5", true));
        assert!(!numeric(b"e3", false));
    }
}
