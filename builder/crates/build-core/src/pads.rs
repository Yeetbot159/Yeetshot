//! The game's controllers, read by the builder for every start it makes, confined or not (docs/dev/reference/sandbox.md,
//! "Windows"): a confined game cannot open a pad's device itself, and no pad is read twice, so the builder holds SDL3 and serves the game one session of up to eight gamepads on
//! the pads connection (type 12; the game's client is game/crates/longshot-game/src/builder_link/pads.rs): a bounded snapshot each poll, and the ordinary
//! motor and motion-sensor commands. A pad's other outputs go as [`Out`] messages (type 16), each checked against what
//! that kind of pad takes: a Switch pad's HD rumble packet and a DualSense's effects block (SDL's effect call), an
//! Xbox pad's trigger motors, a DualSense's Bluetooth haptics reports and a Steam Controller (2026)'s grip reports
//! (written by the builder on its own handle to the pad, off the connection's thread), a DualSense's headphone jack
//! (one bit) and, on Windows, its device container (to find its sound card). No path, device handle, report read,
//! feature report, keyboard or mouse crosses it. The game keeps host/pad_sdl.c's mapping, dead zones, motion
//! filtering, input merge and vibration choice.
//!
//! The Windows pads' service: [`Request`] and [`State`] are its wire
//! structures (fixed width, little-endian), [`Session`] its one session (the devices it opened, closed when the
//! session ends), over [`Devices`]: [`Sdl`], SDL3 loaded at run time (`SDL3.dll` beside the builder, else beside the
//! game's program; no SDL video, only gamepads, joysticks and their events), or a test's fakes.

/// The tracing target of the `pads:` lines, this module's and those said elsewhere about the pads (the sandboxes'
/// connections, the Steam Deck's sensors): written into the game's log ([`crate::report::console::PLAY`]).
pub const TARGET: &str = "build_core::pads";

/// The game's pads connection greeted (each game run's, and a reconnect's): without SDL3 its log says the builder
/// serves no pads. With SDL3 the run's [`Session`] says whether its gamepads started. Said for every run, not once a
/// builder's life: a game the builder starts again gets a new `longshot_log.txt`.
pub fn greeted(available: bool) {
    if !available {
        tracing::warn!(
            target: TARGET,
            "pads: no SDL3 beside the builder or the game: the builder serves no pads (the game reads its own)"
        );
    }
}
/// The most pads a snapshot holds.
pub const PADS_MAX: usize = 8;
/// A pad's state on the wire (the game's `builder_link::pads` state, 232 bytes).
pub const STATE_BYTES: usize = 232;
/// A request on the wire: the version (4), eight commands, then the motion read from a controller's HID device
/// ([`crate::hid_imu`]): `u32` the families wanted (bit 0 the Deck, 1 the Steam Controller, 2 the DualSense; 0 none,
/// the reader stopped), `u32` options (bit 0: a Steam Controller's sensors may be turned on), `u32` the Steam Input
/// stand-in pad used last (`vendor << 16 | product`, 0 none).
pub const REQUEST_BYTES: usize = 208;
/// The request's version.
pub const VERSION: u32 = 4;
/// The snapshot's trailer: `u32` 1 when a controller's own sensors were read this poll ([`crate::hid_imu`]), its
/// family, the reader's serial, the ms since its own buttons or sticks last changed (`u32::MAX` never), the device's id
/// (the same while it stays plugged in, never 0: [`crate::hid_imu::device_id`]), the wire id of the pad SDL opened on
/// the same node (the same controller, SDL reading it too; 0 none), then six `f32` (accelerometer, gyroscope); all 0
/// when none was read.
pub const MOTION_BYTES: usize = 48;
/// A pad's buttons (SDL's gamepad buttons, 26) and axes (6).
const BUTTONS: u32 = 26;
const AXES: usize = 6;

/// One pad's command on the wire: flags 1 the ordinary motors, 4 the accelerometer, 8 the gyroscope;
/// `enabled` bit 0 the accelerometer, bit 1 the gyroscope, changed only when its flag is set.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Command {
    /// The pad's wire id (0: an empty slot).
    pub id: u32,
    /// What it asks.
    pub flags: u32,
    /// The motors' strengths, 0 to 65535.
    pub low: u32,
    /// As `low`.
    pub high: u32,
    /// For how long, at most 1000 ms.
    pub ms: u32,
    /// The sensors wanted on.
    pub enabled: u32,
}

/// A poll's request.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Request {
    /// The commands, one a pad.
    pub pads: [Command; PADS_MAX],
    /// The motion read from a controller's HID device: the families wanted, the options, the stand-in pad's ids.
    pub motion: crate::hid_imu::Want,
}

impl Request {
    /// A request's bytes read and checked whole before anything is done (`broker_pad_request_valid`): `None` when
    /// they are not one.
    #[must_use]
    pub fn parse(b: &[u8]) -> Option<Self> {
        if b.len() != REQUEST_BYTES {
            return None;
        }
        let u = |i: usize| u32::from_le_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]]);
        if u(0) != VERSION
            || u(196) & !crate::hid_imu::FAMILIES_ALL != 0
            || u(200) & !crate::hid_imu::OPTION_TRITON_ON != 0
        {
            return None;
        }
        let mut r = Request::default();
        for (i, c) in r.pads.iter_mut().enumerate() {
            let at = 4 + i * 24;
            *c = Command {
                id: u(at),
                flags: u(at + 4),
                low: u(at + 8),
                high: u(at + 12),
                ms: u(at + 16),
                enabled: u(at + 20),
            };
            if c.flags & !13 != 0
                || c.enabled > 3
                || (c.flags != 0 && c.id == 0)
                || c.low > 65535
                || c.high > 65535
                || c.ms > 1000
            {
                return None;
            }
        }
        r.motion = crate::hid_imu::Want { families: u(196), options: u(200), prefer: u(204) };
        Some(r)
    }

    /// Its bytes (the game's side's form; for tests).
    #[must_use]
    pub fn put(&self) -> Vec<u8> {
        let mut out = VERSION.to_le_bytes().to_vec();
        for c in &self.pads {
            for v in [c.id, c.flags, c.low, c.high, c.ms, c.enabled] {
                out.extend_from_slice(&v.to_le_bytes());
            }
        }
        for v in [self.motion.families, self.motion.options, self.motion.prefer] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out
    }
}

/// One pad's state.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct State {
    /// Its wire id: SDL's instance id + 1 (0 is an empty slot).
    pub id: u32,
    /// A bit a button.
    pub buttons: u32,
    /// The axes.
    pub axes: [i32; AXES],
    /// SDL's gamepad type.
    pub ty: u32,
    /// The USB vendor and product.
    pub vendor: u32,
    /// As `vendor`.
    pub product: u32,
    /// 1 wireless, 0 wired, -1 unknown.
    pub wireless: i32,
    /// Its Steam Input handle (not 0: Steam's stand-in pad).
    pub steam: u64,
    /// The sensors it has (bit 0 accelerometer, bit 1 gyroscope).
    pub sensors: u32,
    /// The sensors whose `motion` is this poll's.
    pub valid: u32,
    /// The sensors on.
    pub enabled: u32,
    /// Whether it is a virtual pad.
    pub virtual_pad: bool,
    /// The accelerometer's three values, then the gyroscope's.
    pub motion: [f32; 6],
    /// Its name, at most 127 bytes of UTF-8 cut at a character's start.
    pub name: String,
    /// Its battery while it runs on it: the percent plus 1; 0 on a cable, charging or not known.
    pub battery: u32,
    /// The first finger on its first touchpad: how far across (0 the left edge to 1000) plus 1; 0 none.
    pub touch: u32,
}

impl State {
    fn put(&self, out: &mut Vec<u8>) {
        let start = out.len();
        for v in [self.id, self.buttons] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        for a in self.axes {
            out.extend_from_slice(&a.to_le_bytes());
        }
        for v in [self.ty, self.vendor, self.product] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out.extend_from_slice(&self.wireless.to_le_bytes());
        for v in [
            self.steam as u32,
            (self.steam >> 32) as u32,
            self.sensors,
            self.valid,
            self.enabled,
            u32::from(self.virtual_pad),
        ] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        for m in self.motion {
            out.extend_from_slice(&m.to_le_bytes());
        }
        let mut name = [0u8; 128];
        let n = cut(&self.name, 127);
        name[..n.len()].copy_from_slice(n.as_bytes());
        out.extend_from_slice(&name);
        for v in [self.battery, self.touch] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        debug_assert_eq!(out.len() - start, STATE_BYTES);
    }
}

/// `s` cut to at most `max` bytes at a character's start.
fn cut(s: &str, max: usize) -> &str {
    let s = s.split('\0').next().unwrap_or("");
    if s.len() <= max {
        return s;
    }
    let mut n = max;
    while !s.is_char_boundary(n) {
        n -= 1;
    }
    &s[..n]
}

/// A snapshot's bytes, the reply's data: the count, then the pads (its populated slots alone), then the motion read
/// from a controller's HID device ([`MOTION_BYTES`]).
#[must_use]
pub fn snapshot(pads: &[State], motion: Option<crate::hid_imu::Motion>) -> Vec<u8> {
    let n = pads.len().min(PADS_MAX);
    let mut out = (n as u32).to_le_bytes().to_vec();
    for p in pads.iter().take(PADS_MAX) {
        p.put(&mut out);
    }
    let head = motion.map_or([0; 6], |m| [1, m.family as u32, m.serial, m.input_age_ms, m.device, m.pad]);
    for v in head {
        out.extend_from_slice(&v.to_le_bytes());
    }
    for v in motion.map_or([0.0; 6], |m| m.m) {
        out.extend_from_slice(&v.to_le_bytes());
    }
    out
}

/// A pad output's header: `u32` [`OUT_VERSION`], the pad's wire id, the op ([`op`]), three arguments; its data
/// follows, at most [`OUT_DATA_MAX`] bytes.
pub const OUT_HEADER: usize = 24;
/// The pad output's version.
pub const OUT_VERSION: u32 = 1;
/// The most bytes of an output's data: a DualSense's HD Haptics report over Bluetooth (0x36).
pub const OUT_DATA_MAX: usize = 398;

/// A pad output's ops.
pub mod op {
    /// SDL's effect call (`SDL_SendGamepadEffect`): a Switch pad's rumble packet (10 bytes, report 0x10) or a
    /// DualSense's effects block (47 bytes), or a Switch 2 Pro's HD Rumble 2 report (0x02, 64 bytes; the builder's own
    /// pad, crate::switch2). The result `OK` when SDL took it, `FAILED` when its driver refused.
    pub const EFFECT: u32 = 1;
    /// An Xbox One or Series pad's trigger motors: the left's and right's strengths (0 to 65535) and for how long (at
    /// most 1000 ms). `OK` or `FAILED`.
    pub const TRIGGERS: u32 = 2;
    /// One output report written to the pad's HID device on the builder's own handle, off the connection's thread: a
    /// DualSense's Bluetooth haptics (0x32, 142 bytes; 0x36, 398) or a Steam Controller (2026)'s grips (0x88, 64
    /// bytes; its mode, 0x86, 4); a Switch Pro Controller's rumble (0x10, 49 or 64 bytes), `BUSY` too while its last
    /// write is under way, so none waits behind another. `OK` with `u32`: how many of the pad's writes in a row have
    /// failed so far; `BUSY`
    /// when the builder's queue is full.
    pub const HID_WRITE: u32 = 3;
    /// The pad's HID handle closed (the next write opens it again). `OK`.
    pub const HID_CLOSE: u32 = 4;
    /// A DualSense's headphone jack, from its newest input report: `OK` with `i32` 1 in, 0 out, -1 not known.
    pub const HEADPHONES: u32 = 5;
    /// A DualSense's device container (Windows): `OK` with its 16 bytes, `FAILED` when there is none.
    pub const CONTAINER: u32 = 6;
}

/// SDL3's gamepad types the outputs are for.
const XBOX_ONE: u32 = 3;
const PS5: u32 = 6;
const SWITCH_PRO: u32 = 7;
const JOYCON_PAIR: u32 = 10;
/// Sony's USB vendor.
const SONY: u16 = 0x054c;
/// A Switch pad's rumble packet (SDL's `SwitchCommonOutputPacket_t`: 0x10, a number, two sides of four bytes).
const SWITCH_PACKET: usize = 10;
/// A Switch pad's rumble output report.
const SWITCH_RUMBLE: u8 = 0x10;
const NINTENDO: u16 = 0x057e;
const PRO_CONTROLLER: u16 = 0x2009;
/// A DualSense's effects block (SDL's `DS5EffectsState_t`).
const DS5_EFFECTS: usize = 47;
/// A Switch 2 Pro's HD Rumble 2 report.
const SWITCH2_REPORT: usize = 64;

/// One pad output (type 16): what the game asks of a pad beyond the poll's motors and sensors.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Out {
    /// The pad's wire id.
    pub id: u32,
    /// What it asks ([`op`]).
    pub op: u32,
    /// Its arguments ([`op::TRIGGERS`]' alone; 0 for the others).
    pub a: u32,
    /// As `a`.
    pub b: u32,
    /// As `a`.
    pub c: u32,
    /// Its bytes ([`op::EFFECT`]'s and [`op::HID_WRITE`]'s alone).
    pub data: Vec<u8>,
}

impl Out {
    /// An output's bytes read and checked whole (its form, sizes and ranges; what kind of pad may take it is
    /// [`Out::fits`]): `None` when they are not one.
    #[must_use]
    pub fn parse(b: &[u8]) -> Option<Self> {
        if b.len() < OUT_HEADER || b.len() > OUT_HEADER + OUT_DATA_MAX {
            return None;
        }
        let u = |i: usize| u32::from_le_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]]);
        if u(0) != OUT_VERSION || u(4) == 0 {
            return None;
        }
        let o = Out { id: u(4), op: u(8), a: u(12), b: u(16), c: u(20), data: b[OUT_HEADER..].to_vec() };
        let plain = o.a == 0 && o.b == 0 && o.c == 0;
        let ok = match o.op {
            op::EFFECT => plain && matches!(o.data.len(), SWITCH_PACKET | DS5_EFFECTS | SWITCH2_REPORT),
            op::TRIGGERS => o.data.is_empty() && o.a <= 65535 && o.b <= 65535 && o.c <= 1000,
            op::HID_WRITE => plain && !o.data.is_empty(),
            op::HID_CLOSE | op::HEADPHONES | op::CONTAINER => plain && o.data.is_empty(),
            _ => false,
        };
        ok.then_some(o)
    }

    /// Its bytes (the game's side's form; for tests).
    #[must_use]
    pub fn put(&self) -> Vec<u8> {
        let mut out = Vec::with_capacity(OUT_HEADER + self.data.len());
        for v in [OUT_VERSION, self.id, self.op, self.a, self.b, self.c] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out.extend_from_slice(&self.data);
        out
    }

    /// Whether a pad of this kind (SDL's type, its USB ids) takes it: a Switch 2 Pro's HD Rumble 2 report (0x02) to
    /// those ids; a Switch pad's rumble packet (report 0x10) and a
    /// DualSense's effects to pads of those types; trigger motors to an Xbox One or Series pad; output reports 0x32 and
    /// 0x36 of their sizes to a Sony DualSense, 0x88 and 0x86 to a Steam Controller (2026), 0x10 of its report sizes to
    /// a Switch Pro Controller (057E:2009); a jack and a container
    /// only of a Sony DualSense. Nothing else, whatever its bytes.
    #[must_use]
    pub fn fits(&self, kind: &Kind) -> bool {
        let dualsense = kind.ty == PS5;
        let sony = dualsense && kind.vendor == SONY;
        let switch = (SWITCH_PRO..=JOYCON_PAIR).contains(&kind.ty);
        let steam = u64::from(kind.vendor) == VALVE && (0x1302..=0x1304).contains(&kind.product);
        let switch2 = kind.vendor == crate::switch2::VID && kind.product == crate::switch2::PID_PRO;
        let switch_pro = kind.ty == SWITCH_PRO && kind.vendor == NINTENDO && kind.product == PRO_CONTROLLER;
        let first = self.data.first().copied().unwrap_or(0);
        match self.op {
            op::EFFECT => {
                (switch && self.data.len() == SWITCH_PACKET && first == 0x10)
                    || (dualsense && self.data.len() == DS5_EFFECTS)
                    || (switch2 && self.data.len() == SWITCH2_REPORT && first == 0x02)
            }
            op::TRIGGERS => kind.ty == XBOX_ONE,
            op::HID_WRITE => {
                (sony && matches!((first, self.data.len()), (0x32, 142) | (0x36, 398)))
                    || (steam && matches!((first, self.data.len()), (0x88, 64) | (0x86, 4)))
                    || (switch_pro && matches!((first, self.data.len()), (SWITCH_RUMBLE, 49 | 64)))
            }
            op::HID_CLOSE => true,
            op::HEADPHONES | op::CONTAINER => sony,
            _ => false,
        }
    }
}

/// What kind of pad one is, kept from when it was opened: SDL's type and its USB ids.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Kind {
    /// SDL's gamepad type.
    pub ty: u32,
    /// The USB vendor.
    pub vendor: u16,
    /// The USB product.
    pub product: u16,
}

/// A DualSense's headphone jack from one of its input reports (USB report 0x01: byte 54, Bluetooth report 0x31:
/// byte 55; bit 0, bit 1 being a microphone): `None` when the report does not say.
#[must_use]
pub fn jack_of(report: &[u8]) -> Option<i32> {
    let at = match report.first()? {
        0x01 => 54,
        0x31 => 55,
        _ => return None,
    };
    report.get(at).map(|b| i32::from(b & 1))
}

/// What a pad says of itself each poll.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Info {
    /// A bit a button pressed.
    pub buttons: u32,
    /// The axes.
    pub axes: [i16; AXES],
    /// SDL's gamepad type.
    pub ty: u32,
    /// The USB vendor.
    pub vendor: u16,
    /// The USB product.
    pub product: u16,
    /// 1 wireless, 0 wired, -1 unknown.
    pub wireless: i32,
    /// Its Steam Input handle.
    pub steam: u64,
    /// Its name.
    pub name: String,
    /// As [`State::battery`].
    pub battery: u32,
    /// As [`State::touch`].
    pub touch: u32,
}

/// The pads' devices: SDL3 ([`Sdl`]) or a test's.
pub trait Devices {
    /// Whether their library is there at all (SDL3 found): without it the pads' greeting says the builder serves no
    /// pads, and the game reads its own.
    fn available(&self) -> bool {
        true
    }
    /// Their library started (once; later calls say whether it was).
    fn start(&self) -> bool;
    /// Their states read again.
    fn update(&self);
    /// The pads there now, by SDL's instance id.
    fn list(&self) -> Vec<u32>;
    /// One opened (an opaque handle, never 0).
    fn open(&self, id: u32) -> Option<usize>;
    /// One closed.
    fn close(&self, pad: usize);
    /// Whether it is still there.
    fn connected(&self, pad: usize) -> bool;
    /// Its instance id.
    fn id(&self, pad: usize) -> u32;
    /// Whether the pad of instance `id` is a virtual one.
    fn is_virtual(&self, id: u32) -> bool;
    /// Its motors run.
    fn rumble(&self, pad: usize, low: u16, high: u16, ms: u32);
    /// Whether it has sensor `t` (1 accelerometer, 2 gyroscope).
    fn has_sensor(&self, pad: usize, t: i32) -> bool;
    /// Sensor `t` turned on or off: whether it was.
    fn sensor_enable(&self, pad: usize, t: i32, on: bool) -> bool;
    /// Sensor `t`'s three values.
    fn sensor(&self, pad: usize, t: i32) -> Option<[f32; 3]>;
    /// What it says of itself.
    fn info(&self, pad: usize) -> Info;
    /// A controller's own sensors read from its HID device (Linux and Windows, [`crate::hid_imu`]): the reading of
    /// the one in use at `now_ms`, of the families `want` asks for, `None` without one; no family wanted, the reader
    /// stops (a Deck's setting put back, a Steam Controller's sensors left as they are). None by default.
    fn motion(&self, want: crate::hid_imu::Want, now_ms: u64) -> Option<crate::hid_imu::Motion> {
        let _ = (want, now_ms);
        None
    }
    /// Its HID node's id ([`crate::hid_imu::node_id`] of its path), to tell the controller the reader reads among the
    /// pads: `None` where SDL gives no path. None by default.
    fn node(&self, pad: usize) -> Option<u32> {
        let _ = pad;
        None
    }
    /// The session's end: [`Devices::motion`] with nothing wanted, the reader stopped before it returns where it can
    /// be (a moment at most).
    fn motion_end(&self) {
        self.motion(crate::hid_imu::Want::default(), 0);
    }
    /// SDL's effect call: whether its driver took it. None by default.
    fn effect(&self, pad: usize, data: &[u8]) -> bool {
        let _ = (pad, data);
        false
    }
    /// Its trigger motors run: whether SDL took it. None by default.
    fn rumble_triggers(&self, pad: usize, left: u16, right: u16, ms: u32) -> bool {
        let _ = (pad, left, right, ms);
        false
    }
    /// An output report queued for its HID device (written off this thread, in order): how many of its writes in a
    /// row have failed so far, or `None` when the queue is full. None by default.
    fn hid_write(&self, pad: usize, data: &[u8]) -> Option<u32> {
        let _ = (pad, data);
        None
    }
    /// Its HID handle for writes closed (after the writes queued before).
    fn hid_close(&self, pad: usize) {
        let _ = pad;
    }
    /// A DualSense's headphone jack: 1 in, 0 out, -1 not known.
    fn headphones(&self, pad: usize) -> i32 {
        let _ = pad;
        -1
    }
    /// Its jack's reader let go (the pad closed).
    fn jack_close(&self, pad: usize) {
        let _ = pad;
    }
    /// Its device container (Windows).
    fn container(&self, pad: usize) -> Option<[u8; 16]> {
        let _ = pad;
        None
    }
}

/// The one session at a time (`occupied`).
static OCCUPIED: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

/// One connection's session: the pads it opened, closed when it ends (`PadSession`).
pub struct Session<'a, D: Devices> {
    dev: &'a D,
    pads: [Option<usize>; PADS_MAX],
    kinds: [Kind; PADS_MAX],
    enabled: [u32; PADS_MAX],
    virtual_pad: [bool; PADS_MAX],
    scan: Option<u64>,
    holds: bool,
    /// Whether this session said if the gamepads started (once: each run's log, [`greeted`]).
    said: bool,
    /// (the log: the reader's node and the pad found on it, when that changes)
    said_node: Option<(u32, u32)>,
}

/// The replies' results this serves (builder_link's slots.rs `result`).
pub use crate::files_rules::result::{BUSY, FAILED, FRAME, OK};

impl<'a, D: Devices> Session<'a, D> {
    /// A session over `dev`, holding nothing until its first request.
    pub fn new(dev: &'a D) -> Self {
        Self {
            dev,
            pads: [None; PADS_MAX],
            kinds: [Kind::default(); PADS_MAX],
            enabled: [0; PADS_MAX],
            virtual_pad: [false; PADS_MAX],
            scan: None,
            holds: false,
            said: false,
            said_node: None,
        }
    }

    /// One request at `now_ms`: the result and the snapshot's bytes (empty but on [`OK`]).
    pub fn serve(&mut self, bytes: &[u8], now_ms: u64) -> (i32, Vec<u8>) {
        let Some(req) = Request::parse(bytes) else { return (FRAME, Vec::new()) };
        if !self.holds {
            if OCCUPIED.swap(true, std::sync::atomic::Ordering::SeqCst) {
                return (BUSY, Vec::new());
            }
            let started = self.dev.start();
            if !std::mem::replace(&mut self.said, true) {
                if started {
                    tracing::info!(
                        target: TARGET,
                        "pads: SDL3's gamepads started: the builder reads the game's controllers"
                    );
                } else {
                    tracing::warn!(
                        target: TARGET,
                        "pads: SDL3's gamepads could not be started: the game sees no controllers"
                    );
                }
            }
            if !started {
                OCCUPIED.store(false, std::sync::atomic::Ordering::SeqCst);
                return (FAILED, Vec::new());
            }
            self.holds = true;
        }
        let dev = self.dev;
        dev.update();
        for i in 0..PADS_MAX {
            if let Some(p) = self.pads[i]
                && !dev.connected(p)
            {
                Self::let_go(dev, p);
                self.pads[i] = None;
                self.enabled[i] = 0;
            }
        }
        if self.scan.is_none_or(|s| now_ms.saturating_sub(s) >= 1000) {
            self.scan = Some(now_ms);
            for id in dev.list().into_iter().take(32) {
                let exists = self.pads.iter().flatten().any(|&p| dev.id(p) == id);
                let Some(slot) = self.pads.iter().position(Option::is_none) else { break };
                if exists {
                    continue;
                }
                if let Some(p) = dev.open(id) {
                    self.pads[slot] = Some(p);
                    self.virtual_pad[slot] = dev.is_virtual(id);
                    let info = dev.info(p);
                    self.kinds[slot] = Kind { ty: info.ty, vendor: info.vendor, product: info.product };
                }
            }
        }
        let mut out = Vec::new();
        for i in 0..PADS_MAX {
            let Some(p) = self.pads[i] else { continue };
            let id = dev.id(p).wrapping_add(1);
            for c in req.pads.iter().filter(|c| c.id == id) {
                // (the game caps them too; the builder holds to them whatever it sent)
                if c.flags & 1 != 0 {
                    dev.rumble(p, c.low as u16, c.high as u16, c.ms.min(1000));
                }
                for t in 1..=2 {
                    let bit = 1u32 << (t - 1);
                    if c.flags & (bit << 2) != 0 && dev.sensor_enable(p, t, c.enabled & bit != 0) {
                        if c.enabled & bit != 0 {
                            self.enabled[i] |= bit;
                        } else {
                            self.enabled[i] &= !bit;
                        }
                    }
                }
            }
            let info = dev.info(p);
            let mut s = State {
                id,
                buttons: info.buttons & ((1 << BUTTONS) - 1),
                ty: info.ty,
                vendor: u32::from(info.vendor),
                product: u32::from(info.product),
                wireless: info.wireless,
                steam: info.steam,
                virtual_pad: self.virtual_pad[i],
                name: cut(&info.name, 127).to_owned(),
                battery: info.battery.min(101),
                touch: info.touch.min(1001),
                ..State::default()
            };
            for (a, v) in s.axes.iter_mut().zip(info.axes) {
                *a = i32::from(v);
            }
            for t in 1..=2 {
                let bit = 1u32 << (t - 1);
                if dev.has_sensor(p, t) {
                    s.sensors |= bit;
                }
            }
            // (only what it has can be on)
            s.enabled = self.enabled[i] & s.sensors;
            for t in 1..=2usize {
                let bit = 1u32 << (t - 1);
                if s.enabled & bit != 0
                    && let Some(v) = dev.sensor(p, t as i32)
                    && v.iter().all(|x| x.is_finite())
                {
                    s.motion[(t - 1) * 3..t * 3].copy_from_slice(&v);
                    s.valid |= bit;
                }
            }
            out.push(s);
        }
        let mut motion = dev.motion(req.motion, now_ms).filter(|m| m.m.iter().all(|x| x.is_finite()));
        // (the controller the reader reads, when SDL opened it too: the pad on its node. Two controllers of one kind are
        // told apart by their nodes, never by their kind: host/hid_imu.h hid_imu_over_pad)
        if let Some(m) = motion.as_mut() {
            m.pad = self
                .pads
                .iter()
                .flatten()
                .find(|&&p| dev.node(p) == Some(m.node))
                .map_or(0, |&p| dev.id(p).wrapping_add(1));
            if self.said_node != Some((m.node, m.pad)) {
                self.said_node = Some((m.node, m.pad));
                if m.pad != 0 {
                    tracing::info!("pads: motion: {} is a pad SDL reads too (wire id {})", m.family.name(), m.pad);
                } else {
                    tracing::info!("pads: motion: {} is no pad SDL opened", m.family.name());
                }
            }
        }
        (OK, snapshot(&out, motion))
    }

    /// A pad closed, its HID handle and jack reader first (SDL may give its address to the next pad).
    fn let_go(dev: &D, p: usize) {
        dev.hid_close(p);
        dev.jack_close(p);
        dev.close(p);
    }

    /// One pad output ([`Out`]): the result and the reply's data. Refused whole before any device is touched: `FRAME`
    /// when it breaks the form, `POLICY` when the pad is not of a kind that takes it; `FAILED` before the session's
    /// first poll or for a pad it does not hold.
    pub fn out(&mut self, bytes: &[u8]) -> (i32, Vec<u8>) {
        let Some(o) = Out::parse(bytes) else { return (FRAME, Vec::new()) };
        if !self.holds {
            return (FAILED, Vec::new());
        }
        let dev = self.dev;
        let Some(i) = (0..PADS_MAX).find(|&i| self.pads[i].is_some_and(|p| dev.id(p).wrapping_add(1) == o.id)) else {
            return (FAILED, Vec::new());
        };
        let Some(p) = self.pads[i] else { return (FAILED, Vec::new()) };
        if !o.fits(&self.kinds[i]) {
            return (crate::files_rules::result::POLICY, Vec::new());
        }
        let done = |ok: bool| (if ok { OK } else { FAILED }, Vec::new());
        match o.op {
            op::EFFECT => done(dev.effect(p, &o.data)),
            op::TRIGGERS => done(dev.rumble_triggers(p, o.a as u16, o.b as u16, o.c)),
            op::HID_WRITE => match dev.hid_write(p, &o.data) {
                Some(failed) => (OK, failed.to_le_bytes().to_vec()),
                None => (BUSY, Vec::new()),
            },
            op::HID_CLOSE => {
                dev.hid_close(p);
                (OK, Vec::new())
            }
            op::HEADPHONES => (OK, dev.headphones(p).to_le_bytes().to_vec()),
            op::CONTAINER => dev.container(p).map_or((FAILED, Vec::new()), |g| (OK, g.to_vec())),
            _ => (FRAME, Vec::new()),
        }
    }
}

impl<D: Devices> Drop for Session<'_, D> {
    fn drop(&mut self) {
        for p in self.pads.iter().flatten() {
            Self::let_go(self.dev, *p);
        }
        if self.holds {
            self.dev.motion_end();
            OCCUPIED.store(false, std::sync::atomic::Ordering::SeqCst);
        }
    }
}

/// SDL3 for the game's pads, loaded once a builder's life (the first run's game program folder its fallback,
/// its `SDL_*` switches set when it starts).
pub fn shared(fallback: Option<&std::path::Path>, switches: impl FnOnce() -> Vec<(String, String)>) -> &'static Sdl {
    static SDL: std::sync::OnceLock<Sdl> = std::sync::OnceLock::new();
    let mut game = None;
    let sdl = SDL.get_or_init(|| {
        let s = switches();
        game = Some(s.clone());
        Sdl::load(fallback, s)
    });
    // (the Switch 2 Pro Controller and the GameCube controller adapter over USB, the builder's own drivers:
    // crate::switch2 and crate::gamecube, which give their controllers to this SDL3 as virtual pads, so only with one
    // that has the gamepads' and the virtual joysticks' calls)
    #[cfg(windows)]
    if let Some(g) = game
        && sdl.available()
        && sdl.has_virtual_pads()
    {
        crate::switch2::start_driver(sdl, &g);
        crate::gamecube::start_driver(sdl, &g);
    }
    #[cfg(not(windows))]
    let _ = game;
    sdl
}

/// A pad output's message type ([`Out`]).
pub const T_PAD_OUT: u16 = crate::frame::PAD_OUT;

/// One pads connection served until its peer goes (Linux's, a `SOCK_SEQPACKET` socket: one message a read and a
/// write): its first message the pads' greeting (`HELLO` with `PADS`), every one after a `PADS` request, a pad
/// output ([`T_PAD_OUT`]) or the Switch 2 reader's; anything else ends it. `began` the clock of the device scans.
pub fn serve_connection<C: std::io::Read + std::io::Write, D: Devices>(conn: C, dev: &D, began: std::time::Instant) {
    serve_connection_with(conn, dev, began, &mut crate::switch2::asker());
}

/// [`serve_connection`] with the Switch 2 reader's commands answered by `asker` (off this thread).
pub fn serve_connection_with<C: std::io::Read + std::io::Write, D: Devices>(
    mut conn: C,
    dev: &D,
    began: std::time::Instant,
    asker: &mut crate::switch2::Asker,
) {
    use crate::files_rules::result;
    use crate::frame;
    const HELLO: u16 = 1;
    const T_PADS: u16 = 12;
    let mut buf = vec![0u8; frame::RECV_CAP];
    let mut session: Option<Session<'_, D>> = None;
    let (mut greeted, mut served) = (false, false);
    loop {
        let n = match conn.read(&mut buf) {
            Ok(0) | Err(_) => break,
            Ok(n) => n,
        };
        let Ok(f) = frame::parse(&buf[..n], n >= buf.len(), false) else { break };
        let (r, data, last) = match (f.ty, greeted) {
            (HELLO, false) => {
                let p = f.payload;
                let le = |i: usize| u32::from_le_bytes([p[i], p[i + 1], p[i + 2], p[i + 3]]);
                if p.len() != 8 || le(0) != 1 || le(4) != u32::from(T_PADS) {
                    (result::FRAME, Vec::new(), true)
                } else {
                    // (the pads served only with the builder's SDL there: else the game reads its own, as Windows'
                    // greeting says too)
                    greeted = true;
                    served = dev.available();
                    self::greeted(served);
                    let mut back = 1u32.to_le_bytes().to_vec();
                    let pads = if served { 1u32 << T_PADS } else { 0 };
                    back.extend_from_slice(&(1u32 << HELLO | pads).to_le_bytes());
                    (result::OK, back, false)
                }
            }
            (T_PADS, true) if served => {
                let ms = began.elapsed().as_millis() as u64;
                let (r, d) = session.get_or_insert_with(|| Session::new(dev)).serve(f.payload, ms);
                (r, d, false)
            }
            (T_PAD_OUT, true) if served => {
                let (r, d) = session.get_or_insert_with(|| Session::new(dev)).out(f.payload);
                (r, d, false)
            }
            // (the Switch 2 Pro Controller's NFC reader, its read-only commands, answered at once and worked out off
            // this thread: crate::switch2::Asker)
            (crate::switch2::T_SWITCH2, true) if served => {
                let (r, d) = asker.serve(f.payload);
                (r, d, false)
            }
            _ => (result::POLICY, Vec::new(), true),
        };
        let mut payload = r.to_le_bytes().to_vec();
        payload.extend_from_slice(&data);
        let Some(bytes) = frame::put(f.ty | frame::REPLY, 0, &payload) else { break };
        if !conn.write(&bytes).is_ok_and(|w| w == bytes.len()) || last {
            break;
        }
    }
}

/// Valve's USB vendor id and the Steam Deck's built-in controls' product (host/steam_pads.h).
const VALVE: u64 = 0x28de;
const DECK: u64 = 0x1205;

/// SDL's ignore list (`0xVVVV/0xPPPP` entries split by commas) without Valve's entries but the Steam Deck's
/// (`steam_pads_without_valve`): the list and how many came out; `None` when it should stay as it is (a list SDL
/// reads from a file, `@path`).
#[must_use]
pub fn steam_pads_without_valve(list: &str) -> Option<(String, usize)> {
    let t = list.trim_start_matches([' ', '\t']);
    if t.starts_with('@') {
        return None;
    }
    fn hex(s: &str) -> Option<(u64, &str)> {
        let s = s.trim_start();
        let (neg, s) = match s.strip_prefix('-') {
            Some(r) => (true, r),
            None => (false, s.strip_prefix('+').unwrap_or(s)),
        };
        let s2 = s
            .strip_prefix("0x")
            .or_else(|| s.strip_prefix("0X"))
            .filter(|r| r.starts_with(|c: char| c.is_ascii_hexdigit()))
            .unwrap_or(s);
        let n = s2.find(|c: char| !c.is_ascii_hexdigit()).unwrap_or(s2.len());
        if n == 0 {
            return None;
        }
        let v = u64::from_str_radix(&s2[..n], 16).unwrap_or(u64::MAX);
        Some((if neg { v.wrapping_neg() } else { v }, &s2[n..]))
    }
    let mut kept: Vec<&str> = Vec::new();
    let mut dropped = 0;
    for entry in t.split(',') {
        let valve = hex(entry).is_some_and(|(vendor, rest)| {
            let product = rest.strip_prefix('/').and_then(hex).map_or(0, |(p, _)| p);
            vendor == VALVE && product != DECK
        });
        if valve {
            dropped += 1;
        } else if !entry.is_empty() {
            kept.push(entry);
        }
    }
    Some((kept.join(","), dropped))
}

pub use sdl::{Sdl, VirtualPad};

/// SDL3's simple message box, loaded as [`Sdl::load`] finds it ([`crate::message_box::show`]'s).
pub(crate) fn sdl_message_box(title: &str, text: &str) -> bool {
    sdl::message_box(title, text)
}

#[allow(unsafe_code)]
mod sdl {
    use super::{AXES, BUTTONS, Devices, Info};
    use std::ffi::{CStr, CString, c_char, c_int, c_void};

    /// The library's file name.
    #[cfg(windows)]
    const FILE: &str = "SDL3.dll";
    #[cfg(unix)]
    const FILE: &str = "libSDL3.so.0";

    /// A library loaded by its whole path (never by a search of the current folder or PATH; Linux: the system's
    /// own search when `path` is a bare name): its handle.
    #[cfg(windows)]
    fn open(path: &std::path::Path) -> Option<*mut c_void> {
        use std::os::windows::ffi::OsStrExt;
        use windows_sys::Win32::System::LibraryLoader::{LOAD_WITH_ALTERED_SEARCH_PATH, LoadLibraryExW};
        let w: Vec<u16> = path.as_os_str().encode_wide().chain([0]).collect();
        // SAFETY: a NUL-ended whole path; the library stays loaded for the builder's life.
        let m = unsafe { LoadLibraryExW(w.as_ptr(), std::ptr::null_mut(), LOAD_WITH_ALTERED_SEARCH_PATH) };
        (!m.is_null()).then_some(m)
    }
    #[cfg(unix)]
    fn open(path: &std::path::Path) -> Option<*mut c_void> {
        use std::os::unix::ffi::OsStrExt;
        let c = CString::new(path.as_os_str().as_bytes()).ok()?;
        // SAFETY: a NUL-ended path; the library stays loaded for the builder's life.
        let m = unsafe { libc::dlopen(c.as_ptr(), libc::RTLD_NOW | libc::RTLD_LOCAL) };
        (!m.is_null()).then_some(m)
    }
    /// An export's address.
    fn symbol(m: *mut c_void, name: &CStr) -> Option<*const c_void> {
        #[cfg(windows)]
        // SAFETY: a module this loaded and a NUL-ended name.
        let p = unsafe { windows_sys::Win32::System::LibraryLoader::GetProcAddress(m, name.as_ptr().cast()) }
            .map(|f| f as *const c_void);
        #[cfg(unix)]
        // SAFETY: as above.
        let p = Some(unsafe { libc::dlsym(m, name.as_ptr()) }.cast_const()).filter(|p| !p.is_null());
        p
    }

    /// `title` and `text` in SDL3's simple message box (SDL_MESSAGEBOX_WARNING), loaded as [`Sdl::load`] finds it.
    pub fn message_box(title: &str, text: &str) -> bool {
        let (Ok(t), Ok(x)) = (CString::new(title), CString::new(text)) else { return false };
        let beside = std::env::current_exe().ok().and_then(|e| e.parent().map(|d| d.join(FILE)));
        let mut at: Vec<std::path::PathBuf> = beside.into_iter().collect();
        if cfg!(unix) {
            at.push(FILE.into());
        }
        let Some(show) = at.iter().find_map(|p| open(p).and_then(|m| symbol(m, c"SDL_ShowSimpleMessageBox"))) else {
            return false;
        };
        // SAFETY: SDL3's export of this signature; NUL-ended strings living across the call; no parent window.
        unsafe {
            let show = std::mem::transmute::<
                *const c_void,
                unsafe extern "C" fn(u32, *const c_char, *const c_char, *mut c_void) -> bool,
            >(show);
            show(0x20, t.as_ptr(), x.as_ptr(), std::ptr::null_mut())
        }
    }

    /// SDL3's `SDL_INIT_GAMEPAD` (with the joysticks and the events it brings).
    const INIT_GAMEPAD: u32 = 0x2000;
    /// `SDL_HINT_OVERRIDE`.
    const HINT_OVERRIDE: c_int = 2;

    macro_rules! calls {
        ($($field:ident : $name:literal : fn($($a:ty),*) $(-> $r:ty)?;)*) => {
            /// SDL3's calls the builder makes.
            #[allow(non_snake_case)]
            struct Calls { $($field: unsafe extern "C" fn($($a),*) $(-> $r)?,)* }
            impl Calls {
                fn load(m: *mut c_void) -> Option<Self> {
                    // SAFETY: NUL-ended names of SDL3's exports, each of the signature SDL3's headers give it.
                    unsafe {
                        Some(Self { $($field: std::mem::transmute::<*const c_void, unsafe extern "C" fn($($a),*) $(-> $r)?>(
                            symbol(m, CStr::from_bytes_with_nul(concat!($name, "\0").as_bytes()).ok()?)?),)* })
                    }
                }
            }
        };
    }
    calls! {
        set_hint: "SDL_SetHint": fn(*const c_char, *const c_char) -> bool;
        set_hint_priority: "SDL_SetHintWithPriority": fn(*const c_char, *const c_char, c_int) -> bool;
        init: "SDL_InitSubSystem": fn(u32) -> bool;
        update: "SDL_UpdateGamepads": fn();
        pump: "SDL_PumpEvents": fn();
        flush: "SDL_FlushEvents": fn(u32, u32);
        get_gamepads: "SDL_GetGamepads": fn(*mut c_int) -> *mut u32;
        free: "SDL_free": fn(*mut c_void);
        open: "SDL_OpenGamepad": fn(u32) -> *mut c_void;
        close: "SDL_CloseGamepad": fn(*mut c_void);
        connected: "SDL_GamepadConnected": fn(*mut c_void) -> bool;
        id: "SDL_GetGamepadID": fn(*mut c_void) -> u32;
        is_virtual: "SDL_IsJoystickVirtual": fn(u32) -> bool;
        button: "SDL_GetGamepadButton": fn(*mut c_void, c_int) -> bool;
        axis: "SDL_GetGamepadAxis": fn(*mut c_void, c_int) -> i16;
        name: "SDL_GetGamepadName": fn(*mut c_void) -> *const c_char;
        ty: "SDL_GetGamepadType": fn(*mut c_void) -> c_int;
        vendor: "SDL_GetGamepadVendor": fn(*mut c_void) -> u16;
        product: "SDL_GetGamepadProduct": fn(*mut c_void) -> u16;
        steam: "SDL_GetGamepadSteamHandle": fn(*mut c_void) -> u64;
        joystick: "SDL_GetGamepadJoystick": fn(*mut c_void) -> *mut c_void;
        connection: "SDL_GetJoystickConnectionState": fn(*mut c_void) -> c_int;
        power: "SDL_GetGamepadPowerInfo": fn(*mut c_void, *mut c_int) -> c_int;
        finger: "SDL_GetGamepadTouchpadFinger": fn(*mut c_void, c_int, c_int, *mut bool, *mut f32, *mut f32, *mut f32) -> bool;
        rumble: "SDL_RumbleGamepad": fn(*mut c_void, u16, u16, u32) -> bool;
        has_sensor: "SDL_GamepadHasSensor": fn(*mut c_void, c_int) -> bool;
        sensor_enable: "SDL_SetGamepadSensorEnabled": fn(*mut c_void, c_int, bool) -> bool;
        sensor: "SDL_GetGamepadSensorData": fn(*mut c_void, c_int, *mut f32, c_int) -> bool;
        effect: "SDL_SendGamepadEffect": fn(*mut c_void, *const c_void, c_int) -> bool;
        rumble_triggers: "SDL_RumbleGamepadTriggers": fn(*mut c_void, u16, u16, u32) -> bool;
        path: "SDL_GetGamepadPath": fn(*mut c_void) -> *const c_char;
        hid_open: "SDL_hid_open_path": fn(*const c_char) -> *mut c_void;
        hid_write: "SDL_hid_write": fn(*mut c_void, *const u8, usize) -> c_int;
        hid_read: "SDL_hid_read_timeout": fn(*mut c_void, *mut u8, usize, c_int) -> c_int;
        hid_close: "SDL_hid_close": fn(*mut c_void) -> c_int;
    }

    /// A pad's HID output reports, written on the builder's own handle to its device by a thread of that pad's own, in
    /// order (a Bluetooth write can take milliseconds: the game's connection, and the pads' polls on it, do not wait
    /// for one, and one pad's stalled write holds no other pad's). Each queue holds 32; the game hears of failures as a
    /// count, in the next write's reply.
    struct Writer {
        open: unsafe extern "C" fn(*const c_char) -> *mut c_void,
        write: unsafe extern "C" fn(*mut c_void, *const u8, usize) -> c_int,
        close: unsafe extern "C" fn(*mut c_void) -> c_int,
        pads: std::collections::HashMap<usize, Queue>,
    }
    /// One pad's queue: its reports (the thread ends, closing its handle, once this is dropped and the queue written)
    /// and how many of its writes in a row have failed.
    struct Queue {
        tx: std::sync::mpsc::SyncSender<Vec<u8>>,
        failed: std::sync::Arc<std::sync::atomic::AtomicU32>,
        /// The reports queued or being written.
        pending: std::sync::Arc<std::sync::atomic::AtomicU32>,
    }

    impl Writer {
        fn new(c: &Calls) -> Writer {
            Writer { open: c.hid_open, write: c.hid_write, close: c.hid_close, pads: std::collections::HashMap::new() }
        }

        /// `pad`'s queue, its thread started at its first report (its device opened there, by `path`).
        fn queue(&mut self, pad: usize, path: CString) -> Option<&Queue> {
            if let std::collections::hash_map::Entry::Vacant(slot) = self.pads.entry(pad) {
                let (open, write, close) = (self.open, self.write, self.close);
                let failed = std::sync::Arc::new(std::sync::atomic::AtomicU32::new(0));
                let count = failed.clone();
                let pending = std::sync::Arc::new(std::sync::atomic::AtomicU32::new(0));
                let waiting = pending.clone();
                let (tx, rx) = std::sync::mpsc::sync_channel::<Vec<u8>>(32);
                std::thread::Builder::new()
                    .name("pads-hid-writer".into())
                    .spawn(move || {
                        // SAFETY: a NUL-ended path SDL gave for the pad; the handle is this thread's alone. One that
                        // would not open is not tried again until the pad is closed.
                        let h = unsafe { open(path.as_ptr()) };
                        for data in rx {
                            // SAFETY: an open handle, and the report's bytes.
                            let ok = !h.is_null() && unsafe { write(h, data.as_ptr(), data.len()) } >= 0;
                            if ok {
                                count.store(0, std::sync::atomic::Ordering::Relaxed);
                            } else {
                                count.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                            }
                            waiting.fetch_sub(1, std::sync::atomic::Ordering::Release);
                        }
                        if !h.is_null() {
                            // SAFETY: a handle this opened, closed once.
                            unsafe { close(h) };
                        }
                    })
                    .ok()?;
                slot.insert(Queue { tx, failed, pending });
            }
            self.pads.get(&pad)
        }
    }

    /// A DualSense's jack reader: its own handle to the pad (Windows hands every handle every input report), the
    /// last status it saw, and whether it would not open (not tried again until the pad closes).
    #[derive(Default)]
    struct Jack {
        dev: usize,
        failed: bool,
        last: Option<i32>,
    }

    /// SDL3's virtual joysticks (the builder's own pads: crate::switch2's and crate::gamecube's controllers), when
    /// this SDL3 has them.
    macro_rules! virtual_calls {
        ($($field:ident : $name:literal : fn($($a:ty),*) $(-> $r:ty)?;)*) => {
            /// SDL3's virtual joysticks (the builder's own pads: crate::switch2's and crate::gamecube's controllers),
            /// when this SDL3 has them.
            struct Virtual { $($field: unsafe extern "C" fn($($a),*) $(-> $r)?,)* }
            impl Virtual {
                fn load(m: *mut c_void) -> Option<Self> {
                    // SAFETY: NUL-ended names of SDL3's exports, each of the signature SDL3's headers give it.
                    unsafe {
                        Some(Self { $($field: std::mem::transmute::<*const c_void, unsafe extern "C" fn($($a),*) $(-> $r)?>(
                            symbol(m, CStr::from_bytes_with_nul(concat!($name, "\0").as_bytes()).ok()?)?),)* })
                    }
                }
            }
        };
    }
    virtual_calls! {
        attach: "SDL_AttachVirtualJoystick": fn(*const VirtualDesc) -> u32;
        detach: "SDL_DetachVirtualJoystick": fn(u32) -> bool;
        open: "SDL_OpenJoystick": fn(u32) -> *mut c_void;
        close: "SDL_CloseJoystick": fn(*mut c_void);
        axis: "SDL_SetJoystickVirtualAxis": fn(*mut c_void, c_int, i16) -> bool;
        button: "SDL_SetJoystickVirtualButton": fn(*mut c_void, c_int, bool) -> bool;
        sensor: "SDL_SendJoystickVirtualSensorData": fn(*mut c_void, c_int, u64, *const f32, c_int) -> bool;
        ticks: "SDL_GetTicksNS": fn() -> u64;
    }

    /// `SDL_VirtualJoystickSensorDesc`.
    #[repr(C)]
    struct SensorDesc {
        ty: c_int,
        rate: f32,
    }
    /// `SDL_VirtualJoystickDesc` (SDL 3.2, 136 bytes on 64 bits).
    #[repr(C)]
    #[allow(clippy::struct_field_names)]
    struct VirtualDesc {
        version: u32,
        ty: u16,
        padding: u16,
        vendor_id: u16,
        product_id: u16,
        naxes: u16,
        nbuttons: u16,
        nballs: u16,
        nhats: u16,
        ntouchpads: u16,
        nsensors: u16,
        padding2: [u16; 2],
        button_mask: u32,
        axis_mask: u32,
        name: *const c_char,
        touchpads: *const c_void,
        sensors: *const SensorDesc,
        userdata: *mut c_void,
        update: Option<extern "C" fn(*mut c_void)>,
        set_player_index: Option<extern "C" fn(*mut c_void, c_int)>,
        rumble: Option<extern "C" fn(*mut c_void, u16, u16) -> bool>,
        rumble_triggers: Option<extern "C" fn(*mut c_void, u16, u16) -> bool>,
        set_led: Option<extern "C" fn(*mut c_void, u8, u8, u8) -> bool>,
        send_effect: Option<extern "C" fn(*mut c_void, *const c_void, c_int) -> bool>,
        set_sensors_enabled: Option<extern "C" fn(*mut c_void, bool) -> bool>,
        cleanup: Option<extern "C" fn(*mut c_void)>,
    }
    #[cfg(target_pointer_width = "64")]
    const _: () = assert!(std::mem::size_of::<VirtualDesc>() == 136, "SDL_VirtualJoystickDesc is 136 bytes");

    /// A virtual gamepad of the builder's in its SDL3 ([`Sdl::virtual_pad`]): set from its device's reports, detached
    /// when dropped.
    pub struct VirtualPad {
        sdl: &'static Sdl,
        id: u32,
        joy: *mut c_void,
        buttons: usize,
    }
    // SAFETY: SDL3's virtual joystick calls take its joystick lock.
    unsafe impl Send for VirtualPad {}

    impl VirtualPad {
        /// The pad's state from its device (crate::switch2::State); its motion sent while the game has its sensors on.
        pub fn set(&self, s: &crate::switch2::State, sensors: bool) {
            let Some(v) = &self.sdl.virt else { return };
            // SAFETY: an open virtual joystick; the values live across the calls.
            unsafe {
                for (k, on) in s.buttons.iter().enumerate().take(self.buttons) {
                    (v.button)(self.joy, k as c_int, *on);
                }
                for (k, a) in s.axes.iter().enumerate() {
                    (v.axis)(self.joy, k as c_int, *a);
                }
                if let (true, Some((accel, gyro))) = (sensors, &s.motion) {
                    let t = (v.ticks)();
                    (v.sensor)(self.joy, 1, t, accel.as_ptr(), 3);
                    (v.sensor)(self.joy, 2, t, gyro.as_ptr(), 3);
                }
            }
        }
    }

    impl Drop for VirtualPad {
        fn drop(&mut self) {
            if let Some(v) = &self.sdl.virt {
                // SAFETY: the joystick opened and attached by virtual_pad, closed and detached once.
                unsafe {
                    (v.close)(self.joy);
                    (v.detach)(self.id);
                }
            }
        }
    }

    impl Sdl {
        /// A virtual gamepad attached to this SDL3 (vendor and product ids, its name, `buttons` of SDL's gamepad
        /// buttons and `axes` axes, with `motion` an accelerometer and a gyroscope at 250 Hz; `rumble` and `sensors`
        /// its callbacks), its triggers let go. `None` until SDL3's gamepads are started (the pads' first session), or
        /// without the calls.
        #[allow(clippy::too_many_arguments)]
        pub fn virtual_pad(
            &'static self,
            vendor: u16,
            product: u16,
            name: &'static CStr,
            buttons: usize,
            axes: usize,
            motion: bool,
            rumble: extern "C" fn(*mut c_void, u16, u16) -> bool,
            effect: extern "C" fn(*mut c_void, *const c_void, c_int) -> bool,
            sensors: extern "C" fn(*mut c_void, bool) -> bool,
        ) -> Option<VirtualPad> {
            let v = self.virt.as_ref()?;
            if !self.started_ok() {
                return None;
            }
            static SENSORS: [SensorDesc; 2] = [SensorDesc { ty: 1, rate: 250.0 }, SensorDesc { ty: 2, rate: 250.0 }];
            let desc = VirtualDesc {
                version: std::mem::size_of::<VirtualDesc>() as u32,
                ty: 1, // (SDL_JOYSTICK_TYPE_GAMEPAD)
                padding: 0,
                vendor_id: vendor,
                product_id: product,
                naxes: axes as u16,
                nbuttons: buttons as u16,
                nballs: 0,
                nhats: 0,
                ntouchpads: 0,
                nsensors: if motion { 2 } else { 0 },
                padding2: [0; 2],
                button_mask: ((1u64 << buttons) - 1) as u32,
                axis_mask: ((1u64 << axes) - 1) as u32,
                name: name.as_ptr(),
                touchpads: std::ptr::null(),
                sensors: if motion { SENSORS.as_ptr() } else { std::ptr::null() },
                userdata: std::ptr::null_mut(),
                update: None,
                set_player_index: None,
                rumble: Some(rumble),
                rumble_triggers: None,
                set_led: None,
                send_effect: Some(effect),
                set_sensors_enabled: Some(sensors),
                cleanup: None,
            };
            // SAFETY: a description of SDL3's layout whose pointers ('static) outlive the joystick.
            let id = unsafe { (v.attach)(&raw const desc) };
            if id == 0 {
                return None;
            }
            // SAFETY: the id just attached.
            let joy = unsafe { (v.open)(id) };
            if joy.is_null() {
                // SAFETY: as above.
                unsafe { (v.detach)(id) };
                return None;
            }
            for a in 4..axes.min(6) {
                // SAFETY: the joystick opened above: a trigger let go is the axis's low end.
                unsafe { (v.axis)(joy, a as c_int, -32768) };
            }
            Some(VirtualPad { sdl: self, id, joy, buttons })
        }
    }

    /// SDL3, loaded at run time: `SDL3.dll` (Linux `libSDL3.so.0`) beside the builder, else in `fallback` (the game's
    /// program folder); Windows never from the current folder or PATH, Linux then the system's.
    pub struct Sdl {
        calls: Option<Calls>,
        virt: Option<Virtual>,
        started: std::sync::OnceLock<bool>,
        switches: Vec<(String, String)>,
        /// A controller's own sensors, read beside SDL from its HID device (SDL opens only Steam Input's stand-in pad
        /// under Steam, and keeps the Deck's controls ignored), on a thread of the reader's own: a request never waits
        /// on a device.
        #[cfg(any(target_os = "linux", windows))]
        hid_imu: crate::hid_imu::Background<crate::hid_imu::Reader<crate::hid_imu::Sys>>,
        /// The HID writers, made at the first report.
        writer: std::sync::Mutex<Option<Writer>>,
        /// The jacks' readers, by pad.
        jacks: std::sync::Mutex<std::collections::HashMap<usize, Jack>>,
    }

    impl Sdl {
        /// SDL3 found and its calls looked up (`None` inside when it is not there or lacks one); `switches` the
        /// game's `SDL_*` ones (crate::control::pad_switches), set as hints when it starts, over the builder's own.
        pub fn load(fallback: Option<&std::path::Path>, switches: Vec<(String, String)>) -> Self {
            let beside = std::env::current_exe().ok().and_then(|e| e.parent().map(std::path::Path::to_owned));
            let mut at: Vec<std::path::PathBuf> =
                [beside.as_deref(), fallback].into_iter().flatten().map(|d| d.join(FILE)).collect();
            if cfg!(unix) {
                at.push(FILE.into());
            }
            let module = at.iter().find_map(|p| open(p).filter(|m| Calls::load(*m).is_some()));
            let calls = module.and_then(Calls::load);
            let virt = module.and_then(Virtual::load);
            // (no SDL3 is said in each run's log by the pads' greeting: crate::pads::greeted)
            Self {
                calls,
                virt,
                started: std::sync::OnceLock::new(),
                switches,
                #[cfg(any(target_os = "linux", windows))]
                hid_imu: crate::hid_imu::Background::new(crate::hid_imu::Reader::new(crate::hid_imu::Sys)),
                writer: std::sync::Mutex::new(None),
                jacks: std::sync::Mutex::new(std::collections::HashMap::new()),
            }
        }

        /// Whether SDL3 was found, with every call the builder makes.
        #[must_use]
        pub fn available(&self) -> bool {
            self.calls.is_some()
        }

        /// Whether this SDL3 has the gamepads' calls and the virtual joysticks' ([`Sdl::virtual_pad`]).
        #[must_use]
        pub fn has_virtual_pads(&self) -> bool {
            self.calls.is_some() && self.virt.is_some()
        }

        /// Whether SDL3's gamepads were started, and started well (the pads' first session starts them).
        #[must_use]
        pub fn started_ok(&self) -> bool {
            self.started.get() == Some(&true)
        }

        fn hint(&self, name: &str, value: &str, over: bool) {
            let (Some(c), Ok(n), Ok(v)) = (&self.calls, CString::new(name), CString::new(value)) else { return };
            // SAFETY: NUL-ended strings; SDL copies them.
            unsafe {
                if over {
                    (c.set_hint_priority)(n.as_ptr(), v.as_ptr(), HINT_OVERRIDE);
                } else {
                    (c.set_hint)(n.as_ptr(), v.as_ptr());
                }
            }
        }
    }

    // SAFETY: SDL3's gamepad calls take its own locks; the pads are a session's, served on one thread at a time.
    unsafe impl Send for Sdl {}
    // SAFETY: as above.
    unsafe impl Sync for Sdl {}

    fn p(pad: usize) -> *mut c_void {
        pad as *mut c_void
    }

    impl Sdl {
        /// A pad's device path, copied (never handed to the game).
        fn path_of(&self, pad: usize) -> Option<CString> {
            let c = self.calls.as_ref()?;
            // SAFETY: a pad this opened; SDL's string, copied before the next call.
            let s = unsafe { (c.path)(p(pad)) };
            if s.is_null() {
                return None;
            }
            // SAFETY: as above.
            let s = unsafe { CStr::from_ptr(s) };
            (!s.is_empty()).then(|| s.to_owned())
        }
    }

    /// A device container's id from a HID device's path (Windows' SetupAPI): `None` without one.
    #[cfg(all(windows, feature = "xbox-console"))]
    fn container_of(_path: &CStr) -> Option<[u8; 16]> {
        None
    }

    #[cfg(all(windows, not(feature = "xbox-console")))]
    fn container_of(path: &CStr) -> Option<[u8; 16]> {
        use windows_sys::Win32::Devices::DeviceAndDriverInstallation::{
            HDEVINFO, SP_DEVICE_INTERFACE_DATA, SP_DEVICE_INTERFACE_DETAIL_DATA_W, SP_DEVINFO_DATA,
            SetupDiCreateDeviceInfoList, SetupDiDestroyDeviceInfoList, SetupDiGetDeviceInterfaceDetailW,
            SetupDiGetDevicePropertyW, SetupDiOpenDeviceInterfaceW,
        };
        use windows_sys::Win32::Devices::Properties::{DEVPROP_TYPE_GUID, DEVPROPKEY};
        use windows_sys::Win32::Foundation::INVALID_HANDLE_VALUE;
        // (DEVPKEY_Device_ContainerId)
        let key =
            DEVPROPKEY { fmtid: windows_sys::core::GUID::from_u128(0x8c7ed206_3f8a_4827_b3ab_ae9e1faefc6c), pid: 2 };
        let wide: Vec<u16> = path.to_str().ok()?.encode_utf16().chain([0]).collect();
        // SAFETY: a device list of the one interface, destroyed below; zeroed structures with their sizes set, and a
        // detail buffer large and aligned enough, its size passed.
        unsafe {
            let set: HDEVINFO = SetupDiCreateDeviceInfoList(std::ptr::null(), std::ptr::null_mut());
            if set == INVALID_HANDLE_VALUE as HDEVINFO {
                return None;
            }
            let mut iface: SP_DEVICE_INTERFACE_DATA = std::mem::zeroed();
            iface.cbSize = std::mem::size_of::<SP_DEVICE_INTERFACE_DATA>() as u32;
            let mut dev: SP_DEVINFO_DATA = std::mem::zeroed();
            dev.cbSize = std::mem::size_of::<SP_DEVINFO_DATA>() as u32;
            let mut room = vec![0u64; 520];
            let detail = room.as_mut_ptr().cast::<SP_DEVICE_INTERFACE_DETAIL_DATA_W>();
            (*detail).cbSize = std::mem::size_of::<SP_DEVICE_INTERFACE_DETAIL_DATA_W>() as u32;
            let (mut ty, mut guid) = (0u32, [0u8; 16]);
            let ok = SetupDiOpenDeviceInterfaceW(set, wide.as_ptr(), 0, &mut iface) != 0
                && SetupDiGetDeviceInterfaceDetailW(
                    set,
                    &iface,
                    detail,
                    (room.len() * 8) as u32,
                    std::ptr::null_mut(),
                    &mut dev,
                ) != 0
                && SetupDiGetDevicePropertyW(set, &dev, &key, &mut ty, guid.as_mut_ptr(), 16, std::ptr::null_mut(), 0)
                    != 0
                && ty == DEVPROP_TYPE_GUID
                && guid != [0; 16];
            SetupDiDestroyDeviceInfoList(set);
            ok.then_some(guid)
        }
    }

    impl Devices for Sdl {
        fn available(&self) -> bool {
            Sdl::available(self)
        }
        fn start(&self) -> bool {
            *self.started.get_or_init(|| {
                let Some(c) = &self.calls else { return false };
                self.hint("SDL_NO_SIGNAL_HANDLERS", "1", false);
                self.hint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1", false);
                self.hint("SDL_JOYSTICK_HIDAPI_PS4_RUMBLE", "1", false);
                self.hint("SDL_JOYSTICK_HIDAPI_PS5_RUMBLE", "1", false);
                self.hint("SDL_GAMECONTROLLER_USE_BUTTON_LABELS", "0", false);
                // (Valve's real pads opened beside Steam Input's stand-ins, for their motion: host/steam_pads.h)
                if let Ok(list) = std::env::var("SDL_GAMECONTROLLER_IGNORE_DEVICES")
                    && let Some((kept, dropped)) = super::steam_pads_without_valve(&list)
                    && dropped > 0
                {
                    self.hint("SDL_GAMECONTROLLER_IGNORE_DEVICES", &kept, true);
                }
                for (k, v) in self.switches.iter().filter(|(k, _)| k.starts_with("SDL_")) {
                    self.hint(k, v, false);
                }
                // (whether they started is said in each run's log by its session: crate::pads::Session::serve)
                // SAFETY: plain call.
                unsafe { (c.init)(INIT_GAMEPAD) }
            })
        }
        fn update(&self) {
            let Some(c) = &self.calls else { return };
            // SAFETY: plain calls; the events are dropped (the builder reads the states, not the queue).
            unsafe {
                (c.pump)();
                (c.flush)(0, u32::MAX);
                (c.update)();
            }
        }
        fn list(&self) -> Vec<u32> {
            let Some(c) = &self.calls else { return Vec::new() };
            let mut n: c_int = 0;
            // SAFETY: SDL gives an array of n ids, freed with SDL_free.
            unsafe {
                let got = (c.get_gamepads)(&raw mut n);
                if got.is_null() {
                    return Vec::new();
                }
                let ids = std::slice::from_raw_parts(got, usize::try_from(n).unwrap_or(0)).to_vec();
                (c.free)(got.cast());
                ids
            }
        }
        fn open(&self, id: u32) -> Option<usize> {
            let c = self.calls.as_ref()?;
            // SAFETY: plain call.
            let g = unsafe { (c.open)(id) };
            (!g.is_null()).then_some(g as usize)
        }
        fn close(&self, pad: usize) {
            if let Some(c) = &self.calls {
                // SAFETY: a pad this opened, closed once.
                unsafe { (c.close)(p(pad)) };
            }
        }
        fn connected(&self, pad: usize) -> bool {
            // SAFETY: a pad this opened.
            self.calls.as_ref().is_some_and(|c| unsafe { (c.connected)(p(pad)) })
        }
        fn id(&self, pad: usize) -> u32 {
            // SAFETY: as above.
            self.calls.as_ref().map_or(0, |c| unsafe { (c.id)(p(pad)) })
        }
        fn is_virtual(&self, id: u32) -> bool {
            // SAFETY: plain call.
            self.calls.as_ref().is_some_and(|c| unsafe { (c.is_virtual)(id) })
        }
        fn rumble(&self, pad: usize, low: u16, high: u16, ms: u32) {
            if let Some(c) = &self.calls {
                // SAFETY: a pad this opened.
                unsafe { (c.rumble)(p(pad), low, high, ms) };
            }
        }
        fn has_sensor(&self, pad: usize, t: i32) -> bool {
            // SAFETY: as above.
            self.calls.as_ref().is_some_and(|c| unsafe { (c.has_sensor)(p(pad), t) })
        }
        fn sensor_enable(&self, pad: usize, t: i32, on: bool) -> bool {
            // SAFETY: as above.
            self.calls.as_ref().is_some_and(|c| unsafe { (c.sensor_enable)(p(pad), t, on) })
        }
        fn sensor(&self, pad: usize, t: i32) -> Option<[f32; 3]> {
            let c = self.calls.as_ref()?;
            let mut v = [0f32; 3];
            // SAFETY: a buffer of the three floats asked.
            unsafe { (c.sensor)(p(pad), t, v.as_mut_ptr(), 3) }.then_some(v)
        }
        fn info(&self, pad: usize) -> Info {
            let Some(c) = &self.calls else { return Info::default() };
            let g = p(pad);
            // SAFETY: a pad this opened; the name is SDL's, copied before the next call.
            unsafe {
                let mut buttons = 0;
                for b in 0..BUTTONS {
                    if (c.button)(g, b as c_int) {
                        buttons |= 1 << b;
                    }
                }
                let mut axes = [0i16; AXES];
                for (i, a) in axes.iter_mut().enumerate() {
                    *a = (c.axis)(g, i as c_int);
                }
                let name = (c.name)(g);
                let j = (c.joystick)(g);
                let state = if j.is_null() { -1 } else { (c.connection)(j) };
                // (SDL_POWERSTATE_ON_BATTERY is 1; the percent -1 when not known)
                let mut percent: c_int = -1;
                let battery = if (c.power)(g, &raw mut percent) == 1 && (0..=100).contains(&percent) {
                    percent.unsigned_abs() + 1
                } else {
                    0
                };
                let (mut down, mut x, mut y, mut pressure) = (false, 0f32, 0f32, 0f32);
                let touched = (c.finger)(g, 0, 0, &raw mut down, &raw mut x, &raw mut y, &raw mut pressure);
                // (`as`: a NaN is 0, anything past the ends is held to them by the clamp)
                let touch = if touched && down { (x.clamp(0.0, 1.0) * 1000.0) as u32 + 1 } else { 0 };
                Info {
                    battery,
                    touch,
                    buttons,
                    axes,
                    ty: u32::try_from((c.ty)(g)).unwrap_or(0),
                    vendor: (c.vendor)(g),
                    product: (c.product)(g),
                    wireless: if state < 1 { -1 } else { i32::from(state == 2) },
                    steam: (c.steam)(g),
                    name: if name.is_null() {
                        String::new()
                    } else {
                        CStr::from_ptr(name).to_string_lossy().into_owned()
                    },
                }
            }
        }
        fn effect(&self, pad: usize, data: &[u8]) -> bool {
            let Ok(n) = c_int::try_from(data.len()) else { return false };
            // SAFETY: a pad this opened, and the effect's bytes (SDL copies them).
            self.calls.as_ref().is_some_and(|c| unsafe { (c.effect)(p(pad), data.as_ptr().cast(), n) })
        }
        fn rumble_triggers(&self, pad: usize, left: u16, right: u16, ms: u32) -> bool {
            // SAFETY: a pad this opened.
            self.calls.as_ref().is_some_and(|c| unsafe { (c.rumble_triggers)(p(pad), left, right, ms) })
        }
        fn hid_write(&self, pad: usize, data: &[u8]) -> Option<u32> {
            let c = self.calls.as_ref()?;
            let path = self.path_of(pad)?;
            let mut w = self.writer.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
            let queue = w.get_or_insert_with(|| Writer::new(c)).queue(pad, path)?;
            // (a Switch pad's rumble never waits behind another write: the game merges what comes meanwhile)
            if data.first() == Some(&super::SWITCH_RUMBLE)
                && queue.pending.load(std::sync::atomic::Ordering::Acquire) != 0
            {
                return None;
            }
            queue.pending.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
            if queue.tx.try_send(data.to_vec()).is_err() {
                queue.pending.fetch_sub(1, std::sync::atomic::Ordering::Relaxed);
                return None;
            }
            Some(queue.failed.load(std::sync::atomic::Ordering::Relaxed))
        }
        fn hid_close(&self, pad: usize) {
            let mut w = self.writer.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
            if let Some(w) = w.as_mut() {
                // (its thread writes what was queued, closes its handle and ends: not waited for here)
                w.pads.remove(&pad);
            }
        }
        fn headphones(&self, pad: usize) -> i32 {
            let Some(c) = &self.calls else { return -1 };
            let mut jacks = self.jacks.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
            let j = jacks.entry(pad).or_default();
            if j.dev == 0 {
                if j.failed {
                    return -1;
                }
                let Some(path) = self.path_of(pad) else { return -1 };
                // SAFETY: a NUL-ended path SDL gave for the pad.
                j.dev = unsafe { (c.hid_open)(path.as_ptr()) } as usize;
                if j.dev == 0 {
                    j.failed = true;
                    tracing::info!(
                        "pads: the DualSense's input report could not be read beside SDL's: its jack unknown"
                    );
                    return -1;
                }
            }
            // (up to a second of reports queued since the last ask: the newest that says counts)
            let (mut report, mut seen) = ([0u8; 80], None);
            for _ in 0..256 {
                // SAFETY: an open handle and a buffer of its size; no wait.
                let n = unsafe { (c.hid_read)(j.dev as *mut c_void, report.as_mut_ptr(), report.len(), 0) };
                if n < 0 {
                    // SAFETY: the handle this opened, closed once.
                    unsafe { (c.hid_close)(j.dev as *mut c_void) };
                    j.dev = 0;
                    return -1;
                }
                if n == 0 {
                    break;
                }
                seen = super::jack_of(&report[..n as usize]).or(seen);
            }
            if seen.is_some() {
                j.last = seen;
            }
            j.last.unwrap_or(-1)
        }
        fn jack_close(&self, pad: usize) {
            let j = self.jacks.lock().unwrap_or_else(std::sync::PoisonError::into_inner).remove(&pad);
            if let (Some(c), Some(j)) = (&self.calls, j)
                && j.dev != 0
            {
                // SAFETY: the handle this opened, closed once.
                unsafe { (c.hid_close)(j.dev as *mut c_void) };
            }
        }
        #[cfg(windows)]
        fn container(&self, pad: usize) -> Option<[u8; 16]> {
            container_of(&self.path_of(pad)?)
        }
        fn node(&self, pad: usize) -> Option<u32> {
            Some(crate::hid_imu::node_id(self.path_of(pad)?.to_str().ok()?))
        }
        #[cfg(any(target_os = "linux", windows))]
        fn motion(&self, want: crate::hid_imu::Want, _now_ms: u64) -> Option<crate::hid_imu::Motion> {
            // (the reader's clock the builder's life's, as the reader is: a run's own clock starts at its start)
            self.hid_imu.motion(want)
        }
        #[cfg(any(target_os = "linux", windows))]
        fn motion_end(&self) {
            // (a Deck's setting put back before the session's end returns: the builder may exit soon after)
            self.hid_imu.end(std::time::Duration::from_millis(500));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::RefCell;

    /// The tests that hold the one session, one at a time.
    fn serial() -> std::sync::MutexGuard<'static, ()> {
        static ONE: std::sync::Mutex<()> = std::sync::Mutex::new(());
        ONE.lock().unwrap_or_else(std::sync::PoisonError::into_inner)
    }

    #[derive(Default)]
    struct Fake {
        present: RefCell<Vec<u32>>,
        opened: RefCell<Vec<u32>>,
        closes: RefCell<usize>,
        rumbles: RefCell<Vec<(u16, u16, u32)>>,
        sensors_on: RefCell<u32>,
        enable_ok: RefCell<bool>,
        motion_asks: RefCell<Vec<crate::hid_imu::Want>>,
        no_sdl: bool,
        /// Each pad's kind, by SDL's id.
        kinds: RefCell<std::collections::HashMap<u32, Kind>>,
        /// What reached the devices beyond the motors: (pad, what, bytes).
        outs: RefCell<Vec<(usize, &'static str, Vec<u8>)>>,
        refuse: bool,
        queue_full: bool,
        /// SDL3 there, but its gamepads do not start.
        no_start: bool,
    }
    impl Devices for Fake {
        fn effect(&self, pad: usize, data: &[u8]) -> bool {
            self.outs.borrow_mut().push((pad, "effect", data.to_vec()));
            !self.refuse
        }
        fn node(&self, pad: usize) -> Option<u32> {
            // (SDL's pad 3 is on the reader's node, 0x0e; pad 4 on another)
            match pad {
                103 => Some(0x0e),
                104 => Some(0x0f),
                _ => None,
            }
        }
        fn rumble_triggers(&self, pad: usize, l: u16, r: u16, ms: u32) -> bool {
            let mut b = l.to_le_bytes().to_vec();
            b.extend_from_slice(&r.to_le_bytes());
            b.extend_from_slice(&ms.to_le_bytes());
            self.outs.borrow_mut().push((pad, "triggers", b));
            !self.refuse
        }
        fn hid_write(&self, pad: usize, data: &[u8]) -> Option<u32> {
            if self.queue_full {
                return None;
            }
            self.outs.borrow_mut().push((pad, "write", data.to_vec()));
            Some(u32::from(self.refuse) * 3)
        }
        fn hid_close(&self, pad: usize) {
            self.outs.borrow_mut().push((pad, "hid close", Vec::new()));
        }
        fn headphones(&self, pad: usize) -> i32 {
            self.outs.borrow_mut().push((pad, "jack", Vec::new()));
            1
        }
        fn jack_close(&self, pad: usize) {
            self.outs.borrow_mut().push((pad, "jack close", Vec::new()));
        }
        fn container(&self, pad: usize) -> Option<[u8; 16]> {
            self.outs.borrow_mut().push((pad, "container", Vec::new()));
            (!self.refuse).then_some([7; 16])
        }
        fn available(&self) -> bool {
            !self.no_sdl
        }
        fn motion(&self, want: crate::hid_imu::Want, _: u64) -> Option<crate::hid_imu::Motion> {
            self.motion_asks.borrow_mut().push(want);
            (want.families != 0).then_some(crate::hid_imu::Motion {
                family: crate::hid_imu::Family::DualSense,
                serial: 7,
                device: 0xd5,
                node: 0x0e,
                pad: 0,
                input_age_ms: u32::MAX,
                m: [1.0, 2.0, 3.0, 4.0, 5.0, 6.0],
            })
        }
        fn start(&self) -> bool {
            !self.no_start
        }
        fn update(&self) {}
        fn list(&self) -> Vec<u32> {
            self.present.borrow().clone()
        }
        fn open(&self, id: u32) -> Option<usize> {
            self.opened.borrow_mut().push(id);
            Some(id as usize + 100)
        }
        fn close(&self, _: usize) {
            *self.closes.borrow_mut() += 1;
        }
        fn connected(&self, pad: usize) -> bool {
            self.present.borrow().contains(&((pad - 100) as u32))
        }
        fn id(&self, pad: usize) -> u32 {
            (pad - 100) as u32
        }
        fn is_virtual(&self, id: u32) -> bool {
            id == 1
        }
        fn rumble(&self, _: usize, low: u16, high: u16, ms: u32) {
            self.rumbles.borrow_mut().push((low, high, ms));
        }
        fn has_sensor(&self, pad: usize, _: i32) -> bool {
            pad == 100
        }
        fn sensor_enable(&self, _: usize, t: i32, on: bool) -> bool {
            if !*self.enable_ok.borrow() {
                return false;
            }
            let bit = 1 << (t - 1);
            let mut s = self.sensors_on.borrow_mut();
            if on {
                *s |= bit
            } else {
                *s &= !bit
            }
            true
        }
        fn sensor(&self, _: usize, t: i32) -> Option<[f32; 3]> {
            Some([t as f32, 2.0, 3.0])
        }
        fn info(&self, pad: usize) -> Info {
            let k = self.kinds.borrow().get(&((pad - 100) as u32)).copied().unwrap_or_default();
            Info {
                buttons: if pad == 100 { 1 | 1 << 31 } else { 0 },
                axes: [if pad == 100 { 24000 } else { -16000 }, 0, 0, 0, 0, 0],
                name: "é".repeat(80),
                ty: k.ty,
                vendor: k.vendor,
                product: k.product,
                ..Info::default()
            }
        }
    }

    fn count(b: &[u8]) -> u32 {
        u32::from_le_bytes(b[..4].try_into().unwrap())
    }
    fn pad_at(b: &[u8], i: usize) -> &[u8] {
        &b[4 + i * STATE_BYTES..4 + (i + 1) * STATE_BYTES]
    }
    fn u(b: &[u8], at: usize) -> u32 {
        u32::from_le_bytes(b[at..at + 4].try_into().unwrap())
    }

    #[test]
    fn the_wire_sizes_are_the_c_structures() {
        assert_eq!(Request::default().put().len(), REQUEST_BYTES);
        assert_eq!(snapshot(&[State::default()], None).len(), 4 + STATE_BYTES + MOTION_BYTES);
        assert_eq!(snapshot(&[], None).len(), 4 + MOTION_BYTES);
    }

    #[test]
    fn a_request_is_refused_whole_before_any_device_is_touched() {
        let ok = Request::default().put();
        assert!(Request::parse(&ok).is_some());
        assert!(Request::parse(&ok[..REQUEST_BYTES - 1]).is_none());
        let mut v2 = ok.clone();
        v2[0] = 1;
        assert!(Request::parse(&v2).is_none(), "version 1");
        v2[0] = 3;
        assert!(Request::parse(&v2).is_none(), "version 3: its snapshot's trailer has no device");
        for (at, v, what) in [(196, 8, "a family past the DualSense"), (200, 2, "an option past the first")] {
            let mut bad = ok.clone();
            bad[at] = v;
            assert!(Request::parse(&bad).is_none(), "{what}");
        }
        let r = Request {
            motion: crate::hid_imu::Want { families: 7, options: 1, prefer: 0xffff_ffff },
            ..Request::default()
        };
        assert_eq!(Request::parse(&r.put()), Some(r), "every family, the option, any stand-in");
        assert_eq!(&r.put()[196..], &[7, 0, 0, 0, 1, 0, 0, 0, 0xff, 0xff, 0xff, 0xff]);
        for bad in [
            Command { id: 1, flags: 2, ..Command::default() },
            Command { id: 0, flags: 1, ..Command::default() },
            Command { id: 1, enabled: 4, ..Command::default() },
            Command { id: 1, flags: 1, low: 65536, ..Command::default() },
            Command { id: 1, flags: 1, ms: 1001, ..Command::default() },
        ] {
            let mut r = Request::default();
            r.pads[7] = bad;
            assert!(Request::parse(&r.put()).is_none(), "{bad:?}");
        }
        let fake = Fake::default();
        fake.present.borrow_mut().push(0);
        let mut s = Session::new(&fake);
        assert_eq!(s.serve(&v2, 1).0, FRAME);
        assert!(fake.opened.borrow().is_empty());
    }

    #[test]
    fn a_session_opens_the_pads_and_closes_them_at_its_end_and_only_one_holds_them() {
        let _one = serial();
        let fake = Fake::default();
        *fake.enable_ok.borrow_mut() = true;
        fake.present.borrow_mut().extend([0, 1]);
        let req = Request::default().put();
        {
            let mut s = Session::new(&fake);
            let (r, b) = s.serve(&req, 1);
            assert_eq!(r, OK);
            assert_eq!(count(&b), 2);
            let a = pad_at(&b, 0);
            assert_eq!(u(a, 0), 1, "SDL's id 0 is wire id 1");
            assert_eq!(u(a, 4), 1, "buttons past the 26th dropped");
            assert_eq!(u(a, 8) as i32, 24000);
            assert_eq!(u(pad_at(&b, 1), 68), 1, "the second is virtual");
            let name = &a[96..224];
            assert_eq!((u(a, 224), u(a, 228)), (0, 0), "no battery or finger said");
            let n = name.iter().position(|&c| c == 0).unwrap();
            assert_eq!(n, 126, "cut at a character's start");
            assert!(std::str::from_utf8(&name[..n]).is_ok());
            let mut other = Session::new(&fake);
            assert_eq!(other.serve(&req, 1).0, BUSY);
            // motors, held to their limits; sensors only on a pad that has them
            let mut r = Request::default();
            r.pads[0] = Command { id: 1, flags: 1 | 4, low: 123, high: 456, ms: 1000, enabled: 1 };
            r.pads[1] = Command { id: 2, flags: 8, enabled: 2, ..Command::default() };
            let (_, b) = s.serve(&r.put(), 2);
            assert_eq!(*fake.rumbles.borrow(), [(123, 456, 1000)]);
            let a = pad_at(&b, 0);
            assert_eq!((u(a, 56), u(a, 60), u(a, 64)), (3, 1, 1), "sensors, valid, enabled");
            assert_eq!(f32::from_le_bytes(a[72..76].try_into().unwrap()), 1.0);
            assert_eq!(u(pad_at(&b, 1), 64), 0, "a pad with no sensors has none on");
            // a pad gone is closed, and found again at the next scan
            fake.present.borrow_mut().retain(|&i| i != 0);
            let (_, b) = s.serve(&req, 3);
            assert_eq!(count(&b), 1);
            assert_eq!(*fake.closes.borrow(), 1);
            fake.present.borrow_mut().push(0);
            assert_eq!(count(&s.serve(&req, 500).1), 1, "not scanned again within a second");
            assert_eq!(count(&s.serve(&req, 1003).1), 2);
        }
        assert_eq!(*fake.closes.borrow(), 3, "the session's end closes what it held");
        assert_eq!(Session::new(&fake).serve(&req, 5000).0, OK, "and lets another hold them");
    }

    /// A controller's own sensors: read while the game asks, in the snapshot's trailer with its family, serial and
    /// input age; not asked, stopped; the session's end stops them too.
    #[test]
    fn the_hid_motion_rides_the_snapshot_s_trailer() {
        let _one = serial();
        let fake = Fake::default();
        let want = crate::hid_imu::Want { families: 5, options: 1, prefer: 0x054c_0ce6 };
        {
            let mut s = Session::new(&fake);
            let r = Request { motion: want, ..Request::default() };
            let (code, b) = s.serve(&r.put(), 1);
            assert_eq!((code, count(&b), b.len()), (OK, 0, 4 + MOTION_BYTES));
            assert_eq!(
                (u(&b, 4), u(&b, 8), u(&b, 12), u(&b, 16), u(&b, 20), u(&b, 24)),
                (1, 2, 7, u32::MAX, 0xd5, 0),
                "read, the DualSense, its serial, its input's age, its device, no pad SDL opened on its node"
            );
            assert_eq!(f32::from_le_bytes(b[28..32].try_into().unwrap()), 1.0);
            assert_eq!(f32::from_le_bytes(b[48..52].try_into().unwrap()), 6.0);
            let (_, b) = s.serve(&Request::default().put(), 2);
            assert_eq!(&b[4..], &[0u8; MOTION_BYTES][..], "not asked: none, all 0");
        }
        let none = crate::hid_imu::Want::default();
        assert_eq!(*fake.motion_asks.borrow(), [want, none, none], "and stopped at the session's end");
    }

    /// The controller the reader reads, when SDL opened it too: the wire id of the pad on its node, never another pad of
    /// its kind (one on another node is another controller), 0 when none is.
    #[test]
    fn the_hid_motion_names_the_pad_sdl_opened_on_its_node() {
        let _one = serial();
        let fake = Fake::default();
        let want = crate::hid_imu::Want { families: 7, options: 1, prefer: 0 };
        let mut s = Session::new(&fake);
        let r = Request { motion: want, ..Request::default() };
        *fake.present.borrow_mut() = vec![4];
        let (_, b) = s.serve(&r.put(), 1);
        let at = 4 + count(&b) as usize * STATE_BYTES;
        assert_eq!((count(&b), u(&b, at), u(&b, at + 20)), (1, 1, 0), "a pad on another node: none");
        *fake.present.borrow_mut() = vec![4, 3];
        let (_, b) = s.serve(&r.put(), 2000);
        let at = 4 + count(&b) as usize * STATE_BYTES;
        assert_eq!((count(&b), u(&b, at + 20)), (2, 4), "the pad on its node: SDL's 3, wire id 4");
    }

    fn out(id: u32, op: u32, data: &[u8]) -> Out {
        Out { id, op, data: data.to_vec(), ..Out::default() }
    }
    fn report(first: u8, n: usize) -> Vec<u8> {
        let mut v = vec![0u8; n];
        v[0] = first;
        v
    }

    /// A pad output's form: its version, a pad, a known op, its data's sizes and its arguments' ranges, or nothing.
    #[test]
    fn a_pad_output_is_refused_whole_when_it_breaks_the_form() {
        let ok = |o: &Out| Out::parse(&o.put()).as_ref() == Some(o);
        assert!(ok(&out(1, op::EFFECT, &report(0x10, 10))));
        assert!(ok(&out(1, op::EFFECT, &[0; 47])));
        assert!(ok(&out(1, op::EFFECT, &report(0x02, 64))), "a Switch 2 Pro's HD Rumble 2 report");
        assert!(ok(&Out { id: 1, op: op::TRIGGERS, a: 65535, b: 0, c: 1000, data: vec![] }));
        assert!(ok(&out(1, op::HID_WRITE, &report(0x36, 398))));
        for o in [op::HID_CLOSE, op::HEADPHONES, op::CONTAINER] {
            assert!(ok(&out(1, o, &[])));
        }
        let bad = [
            out(0, op::EFFECT, &[0; 47]),
            out(1, 0, &[]),
            out(1, 7, &[]),
            out(1, op::EFFECT, &[0; 46]),
            out(1, op::EFFECT, &[]),
            Out { id: 1, op: op::EFFECT, a: 1, data: vec![0; 47], ..Out::default() },
            Out { id: 1, op: op::TRIGGERS, a: 65536, ..Out::default() },
            Out { id: 1, op: op::TRIGGERS, c: 1001, ..Out::default() },
            Out { id: 1, op: op::TRIGGERS, data: vec![1], ..Out::default() },
            out(1, op::HID_WRITE, &[]),
            out(1, op::HEADPHONES, &[1]),
            Out { id: 1, op: op::CONTAINER, c: 1, ..Out::default() },
        ];
        for o in bad {
            assert!(Out::parse(&o.put()).is_none(), "{o:?}");
        }
        let mut v2 = out(1, op::HEADPHONES, &[]).put();
        v2[0] = 2;
        assert!(Out::parse(&v2).is_none(), "version 2");
        assert!(Out::parse(&v2[..OUT_HEADER - 1]).is_none(), "short");
        let mut long = out(1, op::HID_WRITE, &report(0x36, 398)).put();
        long.push(0);
        assert!(Out::parse(&long).is_none(), "past the most data");
    }

    /// Each output to the kind of pad that takes it, and nothing else to any pad.
    #[test]
    fn a_pad_output_goes_only_to_a_pad_of_its_kind() {
        let pro = Kind { ty: 7, vendor: 0x057e, product: 0x2009 };
        let joycon = Kind { ty: 9, vendor: 0x057e, product: 0x2007 };
        let dualsense = Kind { ty: 6, vendor: 0x054c, product: 0x0ce6 };
        let other_ps5 = Kind { ty: 6, vendor: 0x0f0d, product: 1 };
        let xbox = Kind { ty: 3, vendor: 0x045e, product: 0x0b13 };
        let steam = Kind { ty: 1, vendor: 0x28de, product: 0x1303 };
        let deck = Kind { ty: 1, vendor: 0x28de, product: 0x1205 };
        let all = [pro, joycon, dualsense, other_ps5, xbox, steam, deck, Kind::default()];
        let takers = |o: &Out| all.iter().filter(|k| o.fits(k)).copied().collect::<Vec<_>>();
        assert_eq!(takers(&out(1, op::EFFECT, &report(0x10, 10))), [pro, joycon]);
        assert!(takers(&out(1, op::EFFECT, &report(0x01, 10))).is_empty(), "a Switch report not rumble's");
        assert_eq!(takers(&out(1, op::EFFECT, &[0; 47])), [dualsense, other_ps5]);
        let switch2 = Kind { ty: 7, vendor: 0x057e, product: 0x2069 };
        assert!(out(1, op::EFFECT, &report(0x02, 64)).fits(&switch2), "a Switch 2 Pro takes its report");
        assert!(takers(&out(1, op::EFFECT, &report(0x02, 64))).is_empty(), "no other pad does");
        assert!(!out(1, op::EFFECT, &report(0x01, 64)).fits(&switch2), "nor it another report");
        assert_eq!(takers(&Out { id: 1, op: op::TRIGGERS, ..Out::default() }), [xbox]);
        assert_eq!(takers(&out(1, op::HID_WRITE, &report(0x32, 142))), [dualsense]);
        assert_eq!(takers(&out(1, op::HID_WRITE, &report(0x36, 398))), [dualsense]);
        assert_eq!(takers(&out(1, op::HID_WRITE, &report(0x88, 64))), [steam]);
        assert_eq!(takers(&out(1, op::HID_WRITE, &report(0x86, 4))), [steam]);
        let procon = Kind { ty: 7, vendor: 0x057e, product: 0x2009 };
        assert!(
            out(1, op::HID_WRITE, &report(0x10, 64)).fits(&procon)
                && out(1, op::HID_WRITE, &report(0x10, 49)).fits(&procon)
        );
        assert!(!out(1, op::HID_WRITE, &report(0x01, 64)).fits(&procon), "no subcommand");
        assert!(!out(1, op::HID_WRITE, &report(0x10, 64)).fits(&Kind { ty: 7, vendor: 0x057e, product: 0x2069 }));
        for (first, n) in [(0x31, 78), (0x32, 141), (0x36, 142), (0x88, 4), (0x80, 64), (0x02, 48), (0x86, 64)] {
            assert!(takers(&out(1, op::HID_WRITE, &report(first, n))).is_empty(), "report {first:#x} of {n}");
        }
        assert_eq!(takers(&out(1, op::HEADPHONES, &[])), [dualsense]);
        assert_eq!(takers(&out(1, op::CONTAINER, &[])), [dualsense]);
        assert_eq!(takers(&out(1, op::HID_CLOSE, &[])).len(), all.len());
    }

    #[test]
    fn a_dualsense_s_jack_is_its_input_report_s_bit() {
        let mut r = [0u8; 64];
        r[0] = 0x01;
        r[54] = 0x03;
        assert_eq!(jack_of(&r), Some(1));
        r[54] = 0x02;
        assert_eq!(jack_of(&r), Some(0), "a microphone alone");
        assert_eq!(jack_of(&r[..54]), None, "short");
        r[0] = 0x31;
        r[55] = 0x01;
        assert_eq!(jack_of(&r), Some(1), "over Bluetooth, one byte further on");
        assert_eq!(jack_of(&r[..55]), None, "short");
        r[0] = 0x05;
        assert_eq!(jack_of(&r), None, "another report");
    }

    /// The session's outputs: none before its first poll or to a pad it does not hold, a pad's own kind's alone, each
    /// to its device; a pad's HID handle and jack reader let go with it.
    #[test]
    fn a_session_serves_each_pad_its_outputs() {
        let _one = serial();
        let fake = Fake::default();
        fake.present.borrow_mut().extend([0, 1, 2, 3]);
        fake.kinds.borrow_mut().extend([
            (0, Kind { ty: 7, vendor: 0x057e, product: 0x2009 }),
            (1, Kind { ty: 6, vendor: 0x054c, product: 0x0ce6 }),
            (2, Kind { ty: 3, vendor: 0x045e, product: 0x0b13 }),
            (3, Kind { ty: 1, vendor: 0x28de, product: 0x1302 }),
        ]);
        let (pro, ds, xbox, steam) = (1, 2, 3, 4);
        let ask = |s: &mut Session<'_, Fake>, o: Out| s.out(&o.put());
        {
            let mut s = Session::new(&fake);
            assert_eq!(ask(&mut s, out(pro, op::EFFECT, &report(0x10, 10))).0, FAILED, "before the first poll");
            s.serve(&Request::default().put(), 1);
            assert_eq!(ask(&mut s, out(9, op::HEADPHONES, &[])).0, FAILED, "a pad it does not hold");
            assert_eq!(s.out(&[1, 0, 0]).0, FRAME);
            // (refused before any device is touched)
            for (id, o) in [
                (pro, out(pro, op::EFFECT, &[0; 47])),
                (ds, out(ds, op::EFFECT, &report(0x10, 10))),
                (pro, Out { id: pro, op: op::TRIGGERS, ..Out::default() }),
                (xbox, out(xbox, op::HID_WRITE, &report(0x32, 142))),
                (steam, out(steam, op::HEADPHONES, &[])),
            ] {
                assert_eq!(ask(&mut s, o).0, crate::files_rules::result::POLICY, "pad {id}");
            }
            assert!(fake.outs.borrow().is_empty());
            assert_eq!(ask(&mut s, out(pro, op::EFFECT, &report(0x10, 10))).0, OK);
            assert_eq!(ask(&mut s, out(ds, op::EFFECT, &[5; 47])).0, OK);
            let t = Out { id: xbox, op: op::TRIGGERS, a: 1000, b: 2000, c: 200, data: vec![] };
            assert_eq!(ask(&mut s, t).0, OK);
            let (r, d) = ask(&mut s, out(ds, op::HID_WRITE, &report(0x36, 398)));
            assert_eq!((r, d), (OK, 0u32.to_le_bytes().to_vec()), "queued, no failures");
            assert_eq!(ask(&mut s, out(steam, op::HID_WRITE, &report(0x86, 4))).0, OK);
            assert_eq!(ask(&mut s, out(ds, op::HEADPHONES, &[])), (OK, 1i32.to_le_bytes().to_vec()));
            assert_eq!(ask(&mut s, out(ds, op::CONTAINER, &[])), (OK, vec![7; 16]));
            assert_eq!(ask(&mut s, out(ds, op::HID_CLOSE, &[])).0, OK);
            let seen: Vec<(usize, &str)> = fake.outs.borrow().iter().map(|(p, w, _)| (*p, *w)).collect();
            assert_eq!(
                seen,
                [
                    (100, "effect"),
                    (101, "effect"),
                    (102, "triggers"),
                    (101, "write"),
                    (103, "write"),
                    (101, "jack"),
                    (101, "container"),
                    (101, "hid close")
                ]
            );
            assert_eq!(fake.outs.borrow()[2].2, [232, 3, 208, 7, 200, 0, 0, 0], "the triggers' values as sent");
            fake.outs.borrow_mut().clear();
            // a pad unplugged: its handle and its jack's reader let go before the pad
            fake.present.borrow_mut().retain(|&i| i != 1);
            s.serve(&Request::default().put(), 2);
            assert_eq!(
                fake.outs.borrow().iter().map(|(p, w, _)| (*p, *w)).collect::<Vec<_>>(),
                [(101, "hid close"), (101, "jack close")]
            );
            assert_eq!(ask(&mut s, out(ds, op::HEADPHONES, &[])).0, FAILED, "a pad gone");
            fake.outs.borrow_mut().clear();
        }
        let closed: Vec<(usize, &str)> = fake.outs.borrow().iter().map(|(p, w, _)| (*p, *w)).collect();
        assert_eq!(closed.len(), 6, "the session's end lets go of every pad's handle and reader: {closed:?}");
    }

    #[test]
    fn a_refused_effect_and_a_full_queue_say_so() {
        let _one = serial();
        let fake = Fake { refuse: true, ..Fake::default() };
        fake.present.borrow_mut().extend([0, 1]);
        fake.kinds.borrow_mut().extend([
            (0, Kind { ty: 7, vendor: 0x057e, product: 0x2009 }),
            (1, Kind { ty: 6, vendor: 0x054c, product: 0x0ce6 }),
        ]);
        let mut s = Session::new(&fake);
        s.serve(&Request::default().put(), 1);
        assert_eq!(s.out(&out(1, op::EFFECT, &report(0x10, 10)).put()).0, FAILED, "the driver refused HD rumble");
        assert_eq!(s.out(&out(2, op::CONTAINER, &[]).put()).0, FAILED);
        let (r, d) = s.out(&out(2, op::HID_WRITE, &report(0x32, 142)).put());
        assert_eq!((r, d), (OK, 3u32.to_le_bytes().to_vec()), "writes failing: the count");
        drop(s);
        let full = Fake { queue_full: true, ..Fake::default() };
        full.present.borrow_mut().push(0);
        full.kinds.borrow_mut().insert(0, Kind { ty: 6, vendor: 0x054c, product: 0x0ce6 });
        let mut s = Session::new(&full);
        s.serve(&Request::default().put(), 1);
        assert_eq!(s.out(&out(1, op::HID_WRITE, &report(0x32, 142)).put()).0, BUSY);
    }

    #[test]
    fn valve_s_pads_come_out_of_steam_s_ignore_list_but_the_deck_s() {
        assert_eq!(
            steam_pads_without_valve("0x28de/0x1102,0x045e/0x028e,0x28de/0x1205"),
            Some(("0x045e/0x028e,0x28de/0x1205".into(), 1))
        );
        assert_eq!(steam_pads_without_valve("  @C:\\list.txt"), None);
        assert_eq!(steam_pads_without_valve(""), Some((String::new(), 0)));
        assert_eq!(steam_pads_without_valve("0x28de/0x11ff,,0x28DE"), Some((String::new(), 2)));
    }

    /// A connection of messages kept in order, for [`serve_connection`].
    struct Messages {
        to_read: std::collections::VecDeque<Vec<u8>>,
        written: Vec<Vec<u8>>,
    }
    impl std::io::Read for Messages {
        fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
            let Some(m) = self.to_read.pop_front() else { return Ok(0) };
            buf[..m.len()].copy_from_slice(&m);
            Ok(m.len())
        }
    }
    impl std::io::Write for Messages {
        fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
            self.written.push(buf.to_vec());
            Ok(buf.len())
        }
        fn flush(&mut self) -> std::io::Result<()> {
            Ok(())
        }
    }

    #[test]
    fn a_connection_is_the_pads_greeting_then_pads_requests_alone() {
        let _one = serial();
        let fake = Fake::default();
        fake.present.borrow_mut().push(0);
        let msg = |ty: u16, p: &[u8]| crate::frame::put(ty, 0, p).unwrap();
        let mut hello = 1u32.to_le_bytes().to_vec();
        hello.extend_from_slice(&12u32.to_le_bytes());
        let result = |m: &Vec<u8>| i32::from_le_bytes(m[8..12].try_into().unwrap());
        let mut c = Messages {
            to_read: [msg(1, &hello), msg(12, &Request::default().put()), msg(13, &[0; 4]), msg(12, &[])].into(),
            written: Vec::new(),
        };
        serve_connection(&mut c, &fake, std::time::Instant::now());
        assert_eq!(c.written.len(), 3, "the third message (not the pads') ends it");
        // (a pad's output on the connection: served, and a refused one does not end it)
        let ds = Fake::default();
        ds.present.borrow_mut().push(0);
        ds.kinds.borrow_mut().insert(0, Kind { ty: 6, vendor: 0x054c, product: 0x0ce6 });
        let mut o = Messages {
            to_read: [
                msg(1, &hello),
                msg(12, &Request::default().put()),
                msg(T_PAD_OUT, &out(1, op::TRIGGERS, &[]).put()),
                msg(T_PAD_OUT, &out(1, op::HEADPHONES, &[]).put()),
            ]
            .into(),
            written: Vec::new(),
        };
        serve_connection(&mut o, &ds, std::time::Instant::now());
        assert_eq!(o.written.len(), 4);
        assert_eq!(result(&o.written[2]), crate::files_rules::result::POLICY, "no trigger motors on a DualSense");
        assert_eq!(result(&o.written[3]), OK);
        assert_eq!(i32::from_le_bytes(o.written[3][12..16].try_into().unwrap()), 1, "its jack");
        assert_eq!(result(&c.written[0]), OK);
        assert_eq!(result(&c.written[1]), OK);
        assert_eq!(result(&c.written[2]), crate::files_rules::result::POLICY);
        assert_eq!(*fake.closes.borrow(), 1, "the session's pads closed at its end");
        // (a request before the greeting)
        let mut c = Messages { to_read: [msg(12, &Request::default().put())].into(), written: Vec::new() };
        serve_connection(&mut c, &fake, std::time::Instant::now());
        assert_eq!(result(&c.written[0]), crate::files_rules::result::POLICY);
        // (no SDL3 in the builder: greeted, no pads said served (the game reads its own), a pads request refused)
        let none = Fake { no_sdl: true, ..Fake::default() };
        let mut c =
            Messages { to_read: [msg(1, &hello), msg(12, &Request::default().put())].into(), written: Vec::new() };
        serve_connection(&mut c, &none, std::time::Instant::now());
        assert_eq!(result(&c.written[0]), OK);
        let caps = u32::from_le_bytes(c.written[0][16..20].try_into().unwrap());
        assert_eq!(caps, 1 << 1, "the greeting alone, no pads");
        assert_eq!(result(&c.written[1]), crate::files_rules::result::POLICY);
        assert!(none.opened.borrow().is_empty(), "no pad opened");
    }

    #[test]
    fn a_slow_switch_2_answer_does_not_hold_the_pads_back() {
        let _one = serial();
        let fake = Fake::default();
        fake.present.borrow_mut().push(0);
        let msg = |ty: u16, p: &[u8]| crate::frame::put(ty, 0, p).unwrap();
        let mut hello = 1u32.to_le_bytes().to_vec();
        hello.extend_from_slice(&12u32.to_le_bytes());
        let result = |m: &Vec<u8>| i32::from_le_bytes(m[8..12].try_into().unwrap());
        let state = [0x01, 0x91, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00];
        let t2 = crate::switch2::T_SWITCH2;
        // (a controller that takes two seconds to answer)
        let mut asker = crate::switch2::Asker::new(|_| {
            std::thread::sleep(std::time::Duration::from_secs(2));
            (OK, vec![9])
        });
        let mut c = Messages {
            to_read: [msg(1, &hello), msg(t2, &state), msg(12, &Request::default().put()), msg(t2, &[])].into(),
            written: Vec::new(),
        };
        let t = std::time::Instant::now();
        serve_connection_with(&mut c, &fake, std::time::Instant::now(), &mut asker);
        assert!(t.elapsed() < std::time::Duration::from_millis(1500), "served in {:?}", t.elapsed());
        assert_eq!(c.written.len(), 4);
        assert_eq!(result(&c.written[1]), OK, "the command taken");
        assert_eq!(result(&c.written[2]), OK, "the pads' snapshot, not behind the controller's answer");
        assert_eq!(result(&c.written[3]), crate::files_rules::result::BUSY, "its answer still worked out");
    }

    #[test]
    fn the_switch_2_reader_s_commands_are_answered_on_the_pads_connection_and_nothing_else() {
        let _one = serial();
        let fake = Fake::default();
        let msg = |ty: u16, p: &[u8]| crate::frame::put(ty, 0, p).unwrap();
        let mut hello = 1u32.to_le_bytes().to_vec();
        hello.extend_from_slice(&12u32.to_le_bytes());
        let result = |m: &Vec<u8>| i32::from_le_bytes(m[8..12].try_into().unwrap());
        let state = [0x01, 0x91, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00];
        let flash = [0x02, 0x91, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00];
        let mut c = Messages {
            to_read: [msg(1, &hello), msg(crate::switch2::T_SWITCH2, &state), msg(crate::switch2::T_SWITCH2, &flash)]
                .into(),
            written: Vec::new(),
        };
        serve_connection(&mut c, &fake, std::time::Instant::now());
        assert_eq!(c.written.len(), 3);
        let ty = u16::from_le_bytes(c.written[1][..2].try_into().unwrap());
        assert_eq!(ty & !crate::frame::REPLY, crate::switch2::T_SWITCH2, "answered as the reader's");
        // (taken at once, to be worked out off this thread; a command not the reader's refused)
        assert_eq!((result(&c.written[1]), c.written[1].len()), (OK, 12));
        assert_eq!(result(&c.written[2]), crate::files_rules::result::POLICY);
        // (before the greeting, or without the builder's pads: refused)
        let none = Fake { no_sdl: true, ..Fake::default() };
        let mut c =
            Messages { to_read: [msg(1, &hello), msg(crate::switch2::T_SWITCH2, &state)].into(), written: Vec::new() };
        serve_connection(&mut c, &none, std::time::Instant::now());
        assert_eq!(result(&c.written[1]), crate::files_rules::result::POLICY);
    }

    /// The `pads:` lines said while `run` runs (on this thread), as the builder's sink gets them.
    fn pads_lines(run: impl FnOnce()) -> Vec<String> {
        use tracing_subscriber::prelude::*;
        let lines = std::sync::Arc::new(std::sync::Mutex::new(Vec::new()));
        let l = lines.clone();
        let sink = crate::report::Diagnostics(move |e| {
            if let crate::report::Event::Log { text, target, .. } = e
                && target.starts_with(TARGET)
            {
                l.lock().unwrap().push(text);
            }
        });
        tracing::subscriber::with_default(tracing_subscriber::registry().with(sink), run);
        lines.lock().unwrap().clone()
    }

    /// Every game run's log says whether the builder serves its pads, not only the first run of a builder's life: a
    /// game restarted by the builder (play's restarts) gets a new `longshot_log.txt`, and the SDL3 the builder holds
    /// started in the run before. Each run here is one pads connection over the same devices, as the builder's are.
    #[test]
    fn every_run_s_log_says_whether_the_builder_serves_its_pads() {
        let _one = serial();
        let msg = |ty: u16, p: &[u8]| crate::frame::put(ty, 0, p).unwrap();
        let mut hello = 1u32.to_le_bytes().to_vec();
        hello.extend_from_slice(&12u32.to_le_bytes());
        let run = |dev: &Fake| {
            let req = Request::default().put();
            let mut c =
                Messages { to_read: [msg(1, &hello), msg(12, &req), msg(12, &req)].into(), written: Vec::new() };
            pads_lines(|| serve_connection(&mut c, dev, std::time::Instant::now()))
        };
        let sdl = Fake::default();
        for k in 1..=2 {
            let said = run(&sdl);
            assert_eq!(
                said.iter().filter(|l| l.starts_with("pads: SDL3's gamepads started")).count(),
                1,
                "run {k}: {said:?}"
            );
        }
        let none = Fake { no_sdl: true, ..Fake::default() };
        for k in 1..=2 {
            let said = run(&none);
            assert_eq!(said.iter().filter(|l| l.starts_with("pads: no SDL3")).count(), 1, "run {k}: {said:?}");
        }
        let stuck = Fake { no_start: true, ..Fake::default() };
        for k in 1..=2 {
            let said = run(&stuck);
            assert_eq!(
                said.iter().filter(|l| l.starts_with("pads: SDL3's gamepads could not be started")).count(),
                1,
                "run {k}, once however often the game asks: {said:?}"
            );
        }
    }
}
