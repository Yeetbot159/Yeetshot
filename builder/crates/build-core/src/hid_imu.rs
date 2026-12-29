//! A controller's own gyroscope and accelerometer, read by the builder from its HID device (Linux and Windows), for the
//! game's pads, confined or not ([`crate::pads`]: the trailer of each snapshot; the game asks for it while its Motion
//! controls row is on, for the families whose switch is on).
//!
//! Why: started from Steam, SDL opens only Steam Input's stand-in pad, which has no sensors (host/steam_pads.h; the
//! builder's SDL keeps the Deck's own controls on Steam's ignore list, [`crate::pads::steam_pads_without_valve`]), so a
//! player under Steam Input would get no gyro. The controller's state report carries the sensors, and this reader takes
//! that report on the controller's own HID node beside Steam without touching anything else on the device: no lizard
//! mode change, no mappings cleared, no watchdog. Valve's protocol as SDL's drivers use it (zlib license, Copyright 2020
//! Valve Corporation: controller_structs.h, controller_constants.h, SDL_hidapi_steamdeck.c, SDL_hidapi_steam_triton.c),
//! the DualSense's as SDL_hidapi_ps5.c reads it.
//!
//! Each kind of controller is a [`Family`]: the USB ids it is known by ([`DEVICES`]), its report's parser ([`parse`]:
//! its motion, and its buttons and sticks, which tell the controller in use), and whether the reader may turn its
//! sensors on.
//!
//! - The Steam Deck's built-in controls: their sensors are off until asked for (`SETTING_IMU_MODE`): Steam turns them on
//!   when a layout uses the gyro and leaves them off otherwise, which is why the same node reads zeros under Steam
//!   Input. One feature report turns them on, and the value is put back when the reader stops, where this reader still
//!   owns it.
//! - The Steam Controller (2026), on a cable, over Bluetooth or through its receiver (reports 0x42, 0x45, 0x47): Steam
//!   has its sensors stream only while its layout (or its own menus) use the gyro, so the reader turns them on when its
//!   sensors' clock stands still (`SETTING_IMU_MODE` alone, as SDL's Triton driver sends it; never anything else). Its
//!   receiver answers no request for a setting's value, and Steam sets that setting itself each time it applies a
//!   layout, so the reader never turns them off: an "off" at the end would stop Steam's own stream where its layout
//!   has taken the gyro up since. [`OPTION_TRITON_ON`] off leaves them as Steam set them.
//! - The DualSense (and Edge), on a cable (0x01) or over Bluetooth (0x31, with its CRC-32): read only.
//!
//! Which controller: every known node that streams a state report is watched (up to four at once), and the one read is
//! the one whose own buttons or sticks moved last. Steam's stand-in pads can't say: their ids drift out of step with
//! the controllers after one reconnects, and one that reconnects mid-game can come unnamed (28de:11ff). Until a
//! controller's input has moved, the family the stand-in pad names ([`Want::prefer`]) is read, else the first found.
//!
//! The devices are behind [`Hid`] ([`Sys`]: Linux's `/sys/class/hidraw` and its `/dev/hidraw*` nodes; Windows' HID
//! class driver through cfgmgr32 and its ioctls), so the reader runs on canned report streams in its tests. The
//! [`Reader`] is synchronous; the builder runs it on a thread of its own ([`Background`]), so a device slow to answer
//! a feature report, or a slow look at the system's nodes, never holds the pads' snapshot back.

/// The kinds of controller whose report the reader knows (the wire's family: its number).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Family {
    /// The Steam Deck's built-in controls.
    Deck = 0,
    /// The Steam Controller (2026).
    Triton = 1,
    /// Sony's DualSense (and Edge).
    DualSense = 2,
}

impl Family {
    /// Every family, by number.
    pub const ALL: [Family; 3] = [Family::Deck, Family::Triton, Family::DualSense];

    /// Its bit in [`Want::families`].
    #[must_use]
    pub const fn bit(self) -> u32 {
        1 << self as u32
    }

    /// The name its controller goes by in the log (host/hid_imu.h `hid_imu_family_name`).
    #[must_use]
    pub const fn name(self) -> &'static str {
        match self {
            Family::Deck => "the Steam Deck's built-in controls",
            Family::Triton => "the Steam Controller",
            Family::DualSense => "the DualSense",
        }
    }
}

/// Every family's bit.
pub const FAMILIES_ALL: u32 = 7;

/// The controllers by their USB ids, as SDL's usb_ids.h has them (host/hid_imu.h keeps the same table). Only the
/// controller's own nodes: a Valve device's mouse and keyboard interfaces share its ids, so which node streams the
/// state report is told by reading it.
pub const DEVICES: [(u16, u16, Family); 7] = [
    (0x28de, 0x1205, Family::Deck),      // (the Deck's built-in controls, LCD and OLED alike)
    (0x28de, 0x1302, Family::Triton),    // (the Steam Controller (2026) on a cable)
    (0x28de, 0x1303, Family::Triton),    // (over Bluetooth)
    (0x28de, 0x1304, Family::Triton),    // (through its wireless receiver, Proteus)
    (0x28de, 0x1305, Family::Triton),    // (through its wireless receiver, Nereid)
    (0x054c, 0x0ce6, Family::DualSense), // (on a cable or over Bluetooth)
    (0x054c, 0x0df2, Family::DualSense), // (the DualSense Edge)
];

/// The family of a controller by its USB ids, `None` for one the reader does not know.
#[must_use]
pub fn family(vendor: u16, product: u16) -> Option<Family> {
    DEVICES.iter().find(|d| d.0 == vendor && d.1 == product).map(|d| d.2)
}

/// Valve's USB vendor, and Steam Input's stand-in pad's own product when SDL can't say whose it is.
const VALVE: u16 = 0x28de;
const VIRTUAL: u16 = 0x11ff;

/// The read buffer: longer than any family's state report (the DualSense's over Bluetooth is 78 bytes).
pub const REPORT_MAX: usize = 128;
/// The Deck's state report: 64 bytes, message type 9 (`ID_CONTROLLER_DECK_STATE`), version 1.
pub const DECK_REPORT_BYTES: usize = 64;
const MSG_DECK_STATE: u8 = 9;
const MSG_VERSION: u16 = 1;
/// The Steam Controller's state reports (controller_structs.h' `ID_TRITON_CONTROLLER_STATE`, `_BLE`, `_TIMESTAMP`): the
/// report number, then 45 bytes of state up to the end of the gyroscope.
const TRITON_STATE: u8 = 0x42;
const TRITON_STATE_BLE: u8 = 0x45;
const TRITON_STATE_TIMESTAMP: u8 = 0x47;
const TRITON_REPORT_MIN: usize = 46;
/// The DualSense's (SDL_hidapi_ps5.c's `PS5StatePacket_t`): 0x01 on a cable, its state from byte 1, 64 bytes; 0x31
/// over Bluetooth, its state from byte 2, 78 bytes ending in a CRC-32. (Over Bluetooth it sends a short 0x01 without
/// motion until a host asks for the long one, which Steam does for Steam Input.)
const DS_STATE: u8 = 0x01;
const DS_STATE_BT: u8 = 0x31;
const DS_REPORT_BYTES: usize = 64;
const DS_BT_REPORT_BYTES: usize = 78;

/// `SETTING_IMU_MODE` (Valve's settings list, append-only).
const SETTING_IMU: u8 = 48;
/// `SETTING_GYRO_MODE_SEND_RAW_ACCEL | _SEND_RAW_GYRO`.
const RAW_ACCEL_GYRO: u16 = 0x18;
const ID_SET_SETTINGS_VALUES: u8 = 0x87;
const ID_GET_SETTINGS_VALUES: u8 = 0x89;
/// The Deck's feature report's bytes: the report number (0), then the body.
pub const FEATURE_BYTES: usize = DECK_REPORT_BYTES + 1;
/// The Steam Controller's: report number 1 and the body, 64 in all.
pub const TRITON_FEATURE_BYTES: usize = 64;

/// [`Want::options`]: a Steam Controller whose reports carry no motion may have its sensors turned on
/// (`HOS_STEAM_CONTROLLER_IMU_ON`).
pub const OPTION_TRITON_ON: u32 = 1;

const G: f32 = 9.80665;

/// The signature's stick bits: from 56, two an axis (left x, left y, right x, right y; + then -).
const INPUT_STICKS: u32 = 56;
/// 40% of full scale.
const STICK_PUSHED: i32 = 13107;
/// The Deck's buttons (SDL_hidapi_steamdeck.c's `STEAMDECK_LBUTTON_*` in the payload's low word at 8, `_HBUTTON_*` in
/// the high one at 12): the face buttons, bumpers, the d-pad, View, Steam, Menu, the back grips, the trackpads' and
/// sticks' clicks and the quick access button. Not the triggers' bits (0x1, 0x2), nor the pads' and sticks' touch.
const DECK_BUTTONS_L: u32 = 0x0447_fffc;
const DECK_BUTTONS_H: u32 = 0x0004_0600;
/// The Steam Controller's (SDL_hidapi_steam_triton.c's `TRITON_*BUTTON_*` at 2): every button, the trackpads' and the
/// triggers' clicks; not the sticks', pads' or grips' touch bits.
const TRITON_BUTTONS: u32 = 0x0ccf_ffff;

/// One state report, read: the motion in SDL's frame and units, the sensors' own sample clock where the report has one
/// (a report whose stamp has not moved carries the sample before it again, as SDL takes it), and the controller's
/// input signature: its digital buttons (bits 0-55, each family's own layout) and each stick axis pushed past 40%.
/// Touch sensors and analogue triggers are left out: a thumb resting on a pad or a trigger half-pulled is not a press.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Reading {
    /// The accelerometer (m/s²) then the gyroscope (rad/s), in SDL's frame (+X right, +Y out of the face buttons, +Z
    /// toward the player), which host/hos_motion.h takes.
    pub motion: [f32; 6],
    /// The sensors' own clock, where the report has one.
    pub stamp: Option<u32>,
    /// The input signature (0 is a controller at rest).
    pub input: u64,
}

fn s16(p: &[u8], i: usize) -> i16 {
    i16::from_le_bytes([p[i], p[i + 1]])
}

fn le32(p: &[u8], i: usize) -> u32 {
    u32::from_le_bytes([p[i], p[i + 1], p[i + 2], p[i + 3]])
}

/// An int16 stick axis (centre 0) as two bits: 1 pushed past [`STICK_PUSHED`] one way, 2 the other.
fn stick(v: i32, axis: u32) -> u64 {
    let b: u64 = if v > STICK_PUSHED {
        1
    } else if v < -STICK_PUSHED {
        2
    } else {
        0
    };
    b << (INPUT_STICKS + 2 * axis)
}

/// The four int16 stick axes at `at` as the signature's stick bits.
fn sticks16(p: &[u8], at: usize) -> u64 {
    (0..4).fold(0, |acc, i| acc | stick(i32::from(s16(p, at + 2 * i as usize)), i))
}

/// SDL's axes for both of Valve's families: x, z, -y of the controller's own, at ±2 g and ±2000 degrees a second over
/// the int16 range.
fn valve_axes(p: &[u8], accel: usize, gyro: usize) -> [f32; 6] {
    let s = |i: usize| f32::from(s16(p, i));
    let a = 2.0 * G / 32768.0;
    let r = 2000.0 * std::f32::consts::PI / 180.0 / 32768.0;
    [s(accel) * a, s(accel + 4) * a, -s(accel + 2) * a, s(gyro) * r, s(gyro + 4) * r, -s(gyro + 2) * r]
}

/// A DualSense Bluetooth report's CRC-32 (its last 4 bytes, little-endian), over the HID input header 0xA1 and the
/// report before them, as SDL's `VerifyCRC` checks it.
#[must_use]
pub fn ds_crc_ok(pkt: &[u8]) -> bool {
    let Some(body) = pkt.len().checked_sub(4) else { return false };
    let mut crc = 0xffff_ffffu32;
    for &b in std::iter::once(&0xa1u8).chain(&pkt[..body]) {
        crc ^= u32::from(b);
        for _ in 0..8 {
            crc = (crc >> 1) ^ (0xedb8_8320 & 0u32.wrapping_sub(crc & 1));
        }
    }
    !crc == le32(pkt, body)
}

/// One report of a family's controller as SDL would hand its sensors over: `None` for anything else (another report, a
/// short read, a version whose fields are not known, a Bluetooth report whose CRC fails).
#[must_use]
pub fn parse(family: Family, pkt: &[u8]) -> Option<Reading> {
    match family {
        Family::Deck => {
            if pkt.len() < DECK_REPORT_BYTES || u16::from_le_bytes([pkt[0], pkt[1]]) != MSG_VERSION {
                return None;
            }
            if pkt[2] != MSG_DECK_STATE || usize::from(pkt[3]) != DECK_REPORT_BYTES {
                return None;
            }
            // (SteamDeckStatePacket_t after the 4-byte header: the buttons at 8 (low word) and 12 (high), the motion
            // at 24 and 30, the sticks at 48)
            let input = u64::from(le32(pkt, 8) & DECK_BUTTONS_L)
                | u64::from(le32(pkt, 12) & DECK_BUTTONS_H) << 32
                | sticks16(pkt, 48);
            Some(Reading { motion: valve_axes(pkt, 24, 30), stamp: None, input })
        }
        Family::Triton => {
            // (the state from byte 1: a sequence number, the buttons at 2, the triggers, the sticks at 10, the
            // trackpads, then the motion: its clock (32-bit microseconds at 30, or for 0x47 16-bit at 32), the
            // accelerometer at 34, the gyroscope at 40)
            if !matches!(pkt.first(), Some(&(TRITON_STATE | TRITON_STATE_BLE | TRITON_STATE_TIMESTAMP)))
                || pkt.len() < TRITON_REPORT_MIN
            {
                return None;
            }
            let stamp = if pkt[0] == TRITON_STATE_TIMESTAMP {
                u32::from(u16::from_le_bytes([pkt[32], pkt[33]]))
            } else {
                le32(pkt, 30)
            };
            let input = u64::from(le32(pkt, 2) & TRITON_BUTTONS) | sticks16(pkt, 10);
            Some(Reading { motion: valve_axes(pkt, 34, 40), stamp: Some(stamp), input })
        }
        Family::DualSense => {
            // (the state from byte 1, or 2 over Bluetooth: the sticks and triggers, a counter, the buttons at 7, a
            // sequence number, then the gyroscope at 15, the accelerometer at 21 and the sensors' clock at 27. Already
            // SDL's axes; SDL's scale without the factory calibration: 1/16 degree a second, 1/8192 g a count)
            let p = match pkt.first() {
                Some(&DS_STATE) if pkt.len() >= DS_REPORT_BYTES => &pkt[1..],
                Some(&DS_STATE_BT) if pkt.len() >= DS_BT_REPORT_BYTES && ds_crc_ok(&pkt[..DS_BT_REPORT_BYTES]) => {
                    &pkt[2..]
                }
                _ => return None,
            };
            let rad = std::f32::consts::PI / 180.0 / 16.0;
            let g = G / 8192.0;
            let s = |i: usize| f32::from(s16(p, i));
            let motion = [s(21) * g, s(23) * g, s(25) * g, s(15) * rad, s(17) * rad, s(19) * rad];
            // (the face buttons in the high nibble at 7, the d-pad a hat in the low one (8 and up centred), as its four
            // directions; at 8 the bumpers, Create, Options and the sticks' clicks, not 0x04, 0x08: the triggers past a
            // light touch; at 9 PS, the touchpad's click, Mute and the Edge's own buttons; the sticks at 0-3, uint8
            // centred on 0x80, scaled as SDL does)
            const HAT: [u64; 8] = [0x1, 0x3, 0x2, 0x6, 0x4, 0xc, 0x8, 0x9];
            let hat = HAT.get(usize::from(p[7] & 0x0f)).copied().unwrap_or(0);
            let mut input =
                u64::from(p[7] >> 4) | hat << 4 | u64::from(p[8] & 0xf3) << 8 | u64::from(p[9] & 0xf7) << 16;
            for i in 0..4u32 {
                input |= stick(i32::from(p[i as usize]) * 257 - 32768, i);
            }
            Some(Reading { motion, stamp: Some(le32(p, 27)), input })
        }
    }
}

/// What the game asks of the reader this poll (the request's motion words, [`crate::pads::Request`]).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Want {
    /// The families wanted, a [`Family::bit`] each; 0 none, and the reader stops.
    pub families: u32,
    /// [`OPTION_TRITON_ON`].
    pub options: u32,
    /// The Steam Input stand-in pad used last, `vendor << 16 | product`, 0 for none: a hint only, read while no
    /// watched controller's buttons or sticks have moved. One that doesn't name its controller (28de:11ff) stands for one
    /// that isn't the Deck's built-in controls (those always come named).
    pub prefer: u32,
}

/// A reading handed to the game.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Motion {
    /// The controller read's family.
    pub family: Family,
    /// Which opening of a device is read: another value each time the one read changes, so the game's filter starts
    /// afresh for it.
    pub serial: u32,
    /// Which device is read: the same while it stays plugged in, across its openings ([`device_id`]), and another for
    /// the next device the system gives its node to. What the game keeps a device's learned gyroscope bias by. Never 0.
    pub device: u32,
    /// Its node ([`node_id`]): what [`crate::pads`] matches against the nodes of the pads SDL opened.
    pub node: u32,
    /// The wire id of the pad SDL opened on that node, the same controller, filled in by [`crate::pads`]; 0 none (the
    /// reader's [`Reader::poll`] leaves it 0).
    pub pad: u32,
    /// Since when its own buttons or sticks last changed, ms; `u32::MAX` when they haven't since it was found.
    pub input_age_ms: u32,
    /// The accelerometer then the gyroscope, SDL's frame and units.
    pub m: [f32; 6],
}

fn fnv(h: u32, bytes: impl IntoIterator<Item = u8>) -> u32 {
    bytes.into_iter().fold(h, |h, b| (h ^ u32::from(b)).wrapping_mul(0x0100_0193))
}

/// A node's id: FNV-1a (32-bit) of its path, 1 where that comes out 0 (the wire's 0 is none). Windows' paths are case
/// blind (cfgmgr32 gives them in capitals, SDL's hidapi in small letters), so they are hashed in small letters there:
/// a path SDL gives for a pad and the reader's for the same node have one id.
#[must_use]
pub fn node_id(path: &str) -> u32 {
    let fold = cfg!(windows);
    fnv(0x811c_9dc5, path.bytes().map(|b| if fold { b.to_ascii_lowercase() } else { b })).max(1)
}

/// A device's id: its node's ([`node_id`]), the device's own identity where the system gives one (`uniq`, [`Node::uniq`])
/// and the count of devices that node has had (`plugged`, from 1), hashed, 1 where that comes out 0. Linux gives a node's
/// number (`/dev/hidrawN`) to the next device plugged in, so the path alone would hand one controller's learned bias to
/// the next. The count catches that while the reader looks; `uniq` catches it while it doesn't (Motion controls off, a
/// swap between two looks), for every controller that reports one. An empty `uniq` adds nothing: the id is the path's
/// and the count's alone.
#[must_use]
pub fn device_id(path: &str, uniq: &str, plugged: u32) -> u32 {
    fnv(fnv(node_id(path), uniq.bytes()), plugged.to_le_bytes()).max(1)
}

/// A read's outcome.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Read {
    /// This many bytes.
    Got(usize),
    /// Nothing waiting now.
    Empty,
    /// The node is gone or failed.
    Gone,
}

/// A HID node of a known controller.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Node {
    /// What [`Hid::open`] takes.
    pub path: String,
    /// Its USB vendor.
    pub vendor: u16,
    /// Its USB product.
    pub product: u16,
    /// The device's own identity where the system gives one, empty where not: Linux's `HID_UNIQ` (a Bluetooth
    /// controller's address, a USB device's serial where it has one). Empty on Windows, whose node path already holds the
    /// device's instance id.
    pub uniq: String,
}

/// The system's HID nodes, as the reader uses them. Reports come as Linux's hidraw hands them on every system: a
/// numbered report with its number first, an unnumbered one (the Deck's) without a 0. Feature reports are given as
/// hidraw's ioctls take them: the report number first, 0 for an unnumbered one. Nothing here may wait long: the reader
/// runs on a thread of its own ([`Background`]), and a slow call there holds every controller's next reading back.
pub trait Hid {
    /// An open node.
    type Dev;
    /// The nodes of the controllers in [`DEVICES`] there now (a controller's several interfaces and a receiver's
    /// slots each a node of their own).
    fn nodes(&self) -> Vec<Node>;
    /// `path` opened without waiting, beside whoever else has it (Steam), for writing feature reports too when
    /// `writable`.
    fn open(&self, path: &str, writable: bool) -> Option<Self::Dev>;
    /// One report into `buf`, without waiting.
    fn read(&self, dev: &mut Self::Dev, buf: &mut [u8]) -> Read;
    /// A feature report sent (`buf[0]` its number): whether the device took it.
    fn set_feature(&self, dev: &mut Self::Dev, buf: &[u8]) -> bool;
    /// A feature report asked for (`buf[0]` its number on the way in) into `buf`: its bytes, the report number first.
    fn get_feature(&self, dev: &mut Self::Dev, buf: &mut [u8]) -> Option<usize>;
    /// Closed.
    fn close(&self, dev: Self::Dev);
}

/// A report counts as a reading for this long after its last nonzero sample.
const LIVE_MS: u64 = 3000;
/// The devices read at once (a Deck's own controls and three beside it), and the known nodes a look keeps (a
/// controller's interfaces, a receiver's slots).
const WATCHED: usize = 4;
const CANDIDATES: usize = 16;

/// The family preferred before any input moved.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Pref {
    Family(Family),
    /// Any family but the Deck's built-in controls (an unnamed stand-in).
    External,
}

fn preferred(f: Family, pref: Option<Pref>) -> bool {
    match pref {
        Some(Pref::Family(p)) => f == p,
        Some(Pref::External) => f != Family::Deck,
        None => false,
    }
}

#[derive(Clone, Debug)]
struct Cand {
    path: String,
    uniq: String,
    family: Family,
}

/// The preferred family's nodes first, the others after them, each in the order found.
fn order(c: &mut [Cand], pref: Option<Pref>) {
    c.sort_by_key(|c| !preferred(c.family, pref));
}

/// A candidate held open while its first report arrives.
struct Probe<D> {
    dev: D,
    cand: Cand,
    writable: bool,
    until: u64,
}

/// A watched device: a known node that streams its state report, drained every poll whether it is read or not.
struct Watch<D> {
    dev: D,
    family: Family,
    path: String,
    /// (which opening: the one read is told by it)
    id: u32,
    /// Its device's id ([`device_id`]).
    device: u32,
    /// Opened for the feature reports too (the Deck's, a Steam Controller's).
    writable: bool,
    /// (the system said the device is gone: nothing is sent to it at the close)
    gone: bool,
    /// What this reader set the Deck's `SETTING_IMU_MODE` to, and its value as found.
    set: Option<u16>,
    saved: Option<u16>,
    /// (the one line about the sensors turned on, or a setting that could not be; the one about a stream without
    /// motion)
    said: bool,
    told_empty: bool,
    open_ms: u64,
    last_ms: u64,
    live_ms: Option<u64>,
    set_ms: Option<u64>,
    stamp: Option<u32>,
    /// Its input signature in the last report (the first one's is its rest, not a press), and when it last changed:
    /// the poll's clock, and the reader's count of changes (the latest is the controller in use).
    input: u64,
    moved_ms: Option<u64>,
    moved: u64,
    /// The newest reading, handed out again between reports, as SDL's sensor reads give it.
    held: [f32; 6],
}

impl<D> Watch<D> {
    /// Whether its last nonzero sample is recent: a pad lying still sends the same gravity again and again, and six
    /// zero fields are the sensors off.
    fn live(&self, now_ms: u64) -> bool {
        self.live_ms.is_some_and(|l| now_ms.saturating_sub(l) < LIVE_MS)
    }
}

/// `{0, type, 3, SETTING_IMU, value}` to the Deck: whether it took it.
fn send_setting<H: Hid>(hid: &H, dev: &mut H::Dev, ty: u8, value: u16) -> bool {
    let mut b = [0u8; FEATURE_BYTES];
    b[1] = ty;
    b[2] = 3; // (one ControllerSetting: a setting number and its 16-bit value)
    b[3] = SETTING_IMU;
    b[4..6].copy_from_slice(&value.to_le_bytes());
    hid.set_feature(dev, &b)
}

/// A Steam Controller's `SETTING_IMU_MODE` set: `{1, ID_SET_SETTINGS_VALUES, 3, SETTING_IMU, value}`, the 64-byte
/// feature report SDL's Triton driver sends.
fn send_triton<H: Hid>(hid: &H, dev: &mut H::Dev, value: u16) -> bool {
    let mut b = [0u8; TRITON_FEATURE_BYTES];
    b[0] = 1; // (the report number: the Steam Controller's are numbered)
    b[1] = ID_SET_SETTINGS_VALUES;
    b[2] = 3;
    b[3] = SETTING_IMU;
    b[4..6].copy_from_slice(&value.to_le_bytes());
    hid.set_feature(dev, &b)
}

/// What the Deck's `SETTING_IMU_MODE` is now: `None` when the device would not say (a value is taken only when it is
/// the setting asked for).
fn read_setting<H: Hid>(hid: &H, dev: &mut H::Dev) -> Option<u16> {
    if !send_setting(hid, dev, ID_GET_SETTINGS_VALUES, 0) {
        return None;
    }
    let mut b = [0u8; FEATURE_BYTES];
    let n = hid.get_feature(dev, &mut b)?;
    let h = usize::from(b[0] == 0); // (hidraw may give the unnumbered report's zero first)
    if n < h + 2 || n > FEATURE_BYTES || b[h] != ID_GET_SETTINGS_VALUES {
        return None;
    }
    let bytes = usize::from(b[h + 1]);
    if bytes % 3 != 0 || bytes + h + 2 > n {
        return None;
    }
    b[h + 2..h + 2 + bytes]
        .as_chunks::<3>()
        .0
        .iter()
        .find(|s| s[0] == SETTING_IMU)
        .map(|s| u16::from_le_bytes([s[1], s[2]]))
}

/// The reader: the devices it watches, the one it reads, the settings it wrote.
pub struct Reader<H: Hid> {
    hid: H,
    watched: Vec<Watch<H::Dev>>,
    /// (counts the devices opened, the sources taken, the input signatures that changed)
    ids: u32,
    src_id: u32,
    serial: u32,
    moves: u64,
    scan_ms: Option<u64>,
    probe_ms: u64,
    probe: Option<Probe<H::Dev>>,
    /// The known nodes the last look found, the preferred family's first.
    candidates: Vec<Cand>,
    /// The nodes a device was read on and that device's count ([`device_id`]): kept while the node is there (Motion
    /// controls off and on again keeps a controller's id), gone when its device is (a read that says so, or a look that
    /// no longer finds the node), so the next device on that node is counted anew.
    plugged: Vec<(String, u32)>,
    plugs: u32,
    next: usize,
    pref: Option<Pref>,
    families: u32,
    options: u32,
    /// The newest poll's clock: one before it is a new clock (another run's), every timer then started again.
    seen_ms: u64,
}

impl<H: Hid> Reader<H> {
    /// A reader over `hid`, holding nothing.
    pub fn new(hid: H) -> Self {
        Self {
            hid,
            watched: Vec::new(),
            ids: 0,
            src_id: 0,
            serial: 0,
            moves: 0,
            scan_ms: None,
            probe_ms: 0,
            probe: None,
            candidates: Vec::new(),
            plugged: Vec::new(),
            plugs: 0,
            next: 0,
            pref: None,
            families: 0,
            options: 0,
            seen_ms: 0,
        }
    }

    /// Every device let go (a Deck's setting put back) and every timer as a new reader's, no probe before `probe_ms`.
    fn restart(&mut self, probe_ms: u64) {
        self.close_all();
        (self.scan_ms, self.probe_ms, self.next) = (None, probe_ms, 0);
        self.candidates.clear();
    }

    fn wanted(&self, f: Family) -> bool {
        self.families & f.bit() != 0
    }

    /// The families wanted and the options: a family no longer wanted let go of, and the next look at once.
    fn want(&mut self, want: Want) {
        self.options = want.options;
        if want.families == self.families {
            return;
        }
        self.families = want.families;
        for i in (0..self.watched.len()).rev() {
            if !self.wanted(self.watched[i].family) {
                self.drop_watch(i);
            }
        }
        let families = self.families;
        if let Some(p) = self.probe.take_if(|p| families & p.cand.family.bit() == 0) {
            self.hid.close(p.dev);
        }
        (self.scan_ms, self.next) = (None, 0);
        self.candidates.clear();
    }

    /// The stand-in pad's hint ([`Want::prefer`]), taken at the next pick while no controller's input has moved, and
    /// the next look's order.
    fn prefer(&mut self, id: u32) {
        let (vendor, product) = ((id >> 16) as u16, id as u16);
        let pref = if vendor == VALVE && product == VIRTUAL {
            Some(Pref::External)
        } else {
            family(vendor, product).map(Pref::Family)
        };
        if pref == self.pref {
            return;
        }
        if id != 0 {
            let what = match pref {
                Some(Pref::External) => "a controller other than the Deck's built-in controls",
                Some(Pref::Family(f)) => f.name(),
                None => "no controller in particular",
            };
            tracing::info!(target: crate::pads::TARGET, "pads: motion: the pad in use stands for {vendor:04x}:{product:04x}: {what} first");
        }
        self.pref = pref;
    }

    /// The known nodes there are now, of the families wanted, the preferred family's first: at most every 2 s.
    fn scan(&mut self, now_ms: u64) {
        if self.scan_ms.is_some_and(|s| now_ms.saturating_sub(s) < 2000) {
            return;
        }
        self.scan_ms = Some(now_ms);
        self.next = 0;
        let nodes = self.hid.nodes();
        // (a node no longer there: its device gone, the next on it another)
        self.plugged.retain(|(path, _)| nodes.iter().any(|n| n.path == *path));
        self.candidates = nodes
            .into_iter()
            .filter_map(|n| family(n.vendor, n.product).map(|family| Cand { path: n.path, uniq: n.uniq, family }))
            .filter(|c| self.wanted(c.family))
            .take(CANDIDATES)
            .collect();
        order(&mut self.candidates, self.pref);
    }

    /// A candidate held for up to 100 ms, read once a poll without waiting, beside the watched devices (never one of
    /// them, never two at once): a new queue may be empty until the next report, and the other interfaces send other
    /// reports or none. Each node a look found is tried once, and the next look (at most every 2 s) finds those that
    /// came since; one that streams joins the watched devices while there is room.
    fn probe(&mut self, now_ms: u64) {
        if self.probe.is_none() {
            if self.watched.len() >= WATCHED || now_ms < self.probe_ms {
                return;
            }
            if self.next >= self.candidates.len() {
                self.scan(now_ms);
            }
            while self.candidates.get(self.next).is_some_and(|c| self.watched.iter().any(|w| w.path == c.path)) {
                self.next += 1;
            }
            let Some(cand) = self.candidates.get(self.next).cloned() else { return };
            self.next += 1;
            self.probe_ms = now_ms + 100;
            // (tried for writing first where its sensors may be turned on: the Deck's, and a Steam Controller's unless
            // the game's switch keeps the reader to reading)
            let mut writable =
                cand.family == Family::Deck || (cand.family == Family::Triton && self.options & OPTION_TRITON_ON != 0);
            let mut dev = if writable { self.hid.open(&cand.path, true) } else { None };
            if dev.is_none() {
                dev = self.hid.open(&cand.path, false);
                writable = false;
            }
            let Some(dev) = dev else { return };
            self.probe = Some(Probe { dev, cand, writable, until: self.probe_ms });
        }
        let Some(p) = self.probe.as_mut() else { return };
        let mut pkt = [0u8; REPORT_MAX];
        let r = self.hid.read(&mut p.dev, &mut pkt);
        let reading = match r {
            Read::Got(n) if n > 0 => parse(p.cand.family, &pkt[..n.min(REPORT_MAX)]),
            _ => None,
        };
        let Some(reading) = reading else {
            if (now_ms >= p.until || matches!(r, Read::Gone | Read::Got(0)))
                && let Some(p) = self.probe.take()
            {
                self.hid.close(p.dev);
            }
            return;
        };
        let Some(p) = self.probe.take() else { return };
        self.ids = self.ids.wrapping_add(1).max(1);
        let plugged = if let Some(&(_, n)) = self.plugged.iter().find(|(path, _)| *path == p.cand.path) {
            n
        } else {
            self.plugs = self.plugs.wrapping_add(1).max(1);
            self.plugged.push((p.cand.path.clone(), self.plugs));
            self.plugs
        };
        let device = device_id(&p.cand.path, &p.cand.uniq, plugged);
        // (the device's id, not its identity: a Bluetooth address stays out of the log)
        tracing::info!(target: crate::pads::TARGET,
            "pads: motion: {} found on {} (device {device:08x}), read from the controller beside Steam Input",
            p.cand.family.name(),
            p.cand.path
        );
        self.watched.push(Watch {
            dev: p.dev,
            family: p.cand.family,
            device,
            path: p.cand.path,
            id: self.ids,
            writable: p.writable,
            gone: false,
            set: None,
            saved: None,
            said: false,
            told_empty: false,
            open_ms: now_ms,
            last_ms: now_ms,
            live_ms: None,
            set_ms: None,
            stamp: reading.stamp,
            input: reading.input, // (its rest: a button held or a stick pushed as it is found is no press)
            moved_ms: None,
            moved: 0,
            held: reading.motion,
        });
    }

    /// A watched device closed and out of the set. A Steam Controller's sensors stay as they are: Steam's to set.
    fn drop_watch(&mut self, i: usize) {
        let mut w = self.watched.remove(i);
        // (the Deck's put back only where this reader still owns the setting: Steam changes it when its layout turns
        // the gyro on or off, and a later owner's value is left; nothing written when the value found could not be read)
        if w.family == Family::Deck
            && w.writable
            && !w.gone
            && let (Some(set), Some(saved)) = (w.set, w.saved)
            && read_setting(&self.hid, &mut w.dev) == Some(set)
        {
            send_setting(&self.hid, &mut w.dev, ID_SET_SETTINGS_VALUES, saved);
        }
        if w.gone {
            // (its device unplugged: the next one on its node is another)
            self.plugged.retain(|(path, _)| *path != w.path);
        }
        self.hid.close(w.dev);
        // (the look's nodes walked again: the one dropped is among them)
        self.next = 0;
    }

    /// Every device closed, the candidate waiting for its first report too.
    fn close_all(&mut self) {
        if let Some(p) = self.probe.take() {
            self.hid.close(p.dev);
        }
        while !self.watched.is_empty() {
            self.drop_watch(self.watched.len() - 1);
        }
        self.src_id = 0;
    }

    /// The one read: the watched device whose own buttons or sticks moved last; before any has moved, the family the
    /// stand-in pad names, else the first found. Another source is another serial.
    fn pick(&mut self) {
        let by_input =
            (0..self.watched.len()).filter(|&i| self.watched[i].moved > 0).max_by_key(|&i| self.watched[i].moved);
        let pick = by_input
            .or_else(|| self.watched.iter().position(|w| preferred(w.family, self.pref)))
            .or(if self.watched.is_empty() { None } else { Some(0) });
        let id = pick.map_or(0, |i| self.watched[i].id);
        if id == self.src_id {
            return;
        }
        self.src_id = id;
        let Some(i) = pick else { return };
        self.serial = self.serial.wrapping_add(1);
        if by_input.is_some() {
            tracing::info!(target: crate::pads::TARGET,
                "pads: motion: {} in use (its own buttons or sticks moved): its motion is read",
                self.watched[i].family.name()
            );
        }
    }

    /// The Deck's sensors on: only where the setting could be read first, so what the reader writes can be put back. A
    /// live stream needs no write; on a dead one the current owner is asked again every 3 s, other bits kept.
    fn deck_enable(hid: &H, w: &mut Watch<H::Dev>, now_ms: u64) {
        if !w.writable || w.live(now_ms) || w.set_ms.is_some_and(|t| now_ms.saturating_sub(t) < 3000) {
            return;
        }
        w.set_ms = Some(now_ms);
        match read_setting(hid, &mut w.dev) {
            Some(current) => {
                if Some(current) != w.set {
                    (w.set, w.saved) = (None, None);
                }
                let on = current | RAW_ACCEL_GYRO;
                if on != current && send_setting(hid, &mut w.dev, ID_SET_SETTINGS_VALUES, on) {
                    (w.saved, w.set) = (Some(current), Some(on));
                }
            }
            None if !w.said => {
                w.said = true;
                tracing::info!(target: crate::pads::TARGET, "pads: the Steam Deck's IMU mode cannot be read; left as it is, asked again later");
            }
            None => {}
        }
    }

    /// A Steam Controller's sensors on when its reports carry no motion (Steam's layout uses no gyro) and it has been
    /// open 150 ms: `SETTING_IMU_MODE` alone, at most every 3 s while they stay off, never while motion arrives; never
    /// turned off again (Steam sets it with each layout it applies).
    fn triton_enable(hid: &H, w: &mut Watch<H::Dev>, now_ms: u64) {
        if !w.writable
            || w.live(now_ms)
            || now_ms.saturating_sub(w.open_ms) < 150
            || w.set_ms.is_some_and(|t| now_ms.saturating_sub(t) < 3000)
        {
            return;
        }
        w.set_ms = Some(now_ms);
        let ok = send_triton(hid, &mut w.dev, RAW_ACCEL_GYRO);
        if !w.said {
            w.said = true;
            if ok {
                tracing::info!(target: crate::pads::TARGET,
                    "pads: motion: {} sends no motion (Steam's layout uses no gyro): its sensors turned on \
                     (HOS_STEAM_CONTROLLER_IMU_ON=0 leaves them as Steam set them)",
                    w.family.name()
                );
            } else {
                tracing::info!(target: crate::pads::TARGET,
                    "pads: motion: {} sends no motion, and its sensors could not be turned on; trying again",
                    w.family.name()
                );
            }
        }
    }

    /// Every report a watched device has queued, never waiting: its newest reading, its input signature, whether it is
    /// there.
    fn drain(hid: &H, w: &mut Watch<H::Dev>, moves: &mut u64, now_ms: u64) {
        let mut pkt = [0u8; REPORT_MAX];
        let mut got = false;
        for _ in 0..64 {
            let n = match hid.read(&mut w.dev, &mut pkt) {
                Read::Got(0) | Read::Empty => break,
                Read::Gone => {
                    w.gone = true;
                    break;
                }
                Read::Got(n) => n.min(REPORT_MAX),
            };
            w.last_ms = now_ms; // (any report: the device is there)
            let Some(r) = parse(w.family, &pkt[..n]) else { continue };
            // (its buttons or sticks moved: a hand on it. Ahead of the stamp, which stalls while its sensors are off)
            if r.input != w.input {
                *moves += 1;
                (w.input, w.moved, w.moved_ms) = (r.input, *moves, Some(now_ms));
            }
            // (a stamped sample whose stamp has not moved is the one before it again: the sensors off, as SDL takes it)
            if r.stamp.is_some() && r.stamp == w.stamp {
                continue;
            }
            (w.stamp, w.held, got) = (r.stamp, r.motion, true);
        }
        if got && w.held.iter().any(|v| *v != 0.0) {
            w.live_ms = Some(now_ms);
            if w.told_empty {
                w.told_empty = false;
                tracing::info!(target: crate::pads::TARGET, "pads: motion: {}: its motion is arriving now", w.family.name());
            }
        }
    }

    /// The reading at `now_ms` (the pads' poll clock) of the controller in use, of the families `want` asks for: `None`
    /// when there is none (no device, no report yet, the sensors off). Between reports the newest again, as SDL's
    /// sensor reads give it (the game's filter takes a repeat for no reading). No family wanted: [`Reader::stop`].
    /// Never waits on a device: every watched one is drained, and a candidate is tried with one read a poll.
    pub fn poll(&mut self, now_ms: u64, want: Want) -> Option<Motion> {
        // (a clock behind the last poll's: another run's, which starts again from its own start)
        if now_ms < self.seen_ms {
            self.restart(0);
        }
        self.seen_ms = now_ms;
        if want.families & FAMILIES_ALL == 0 {
            self.stop();
            return None;
        }
        self.want(Want { families: want.families & FAMILIES_ALL, ..want });
        self.prefer(want.prefer);
        self.probe(now_ms);
        for w in &mut self.watched {
            Self::drain(&self.hid, w, &mut self.moves, now_ms);
        }
        // (gone, or no report for a while (the node or Steam's hold on the device changed): out of the set, a quiet one
        // opened again a second later at the earliest)
        for i in (0..self.watched.len()).rev() {
            let w = &self.watched[i];
            if !w.gone && now_ms.saturating_sub(w.last_ms) <= 3000 {
                continue;
            }
            if !w.gone {
                self.probe_ms = now_ms + 1000;
            }
            self.drop_watch(i);
        }
        self.pick();
        let i = self.watched.iter().position(|w| w.id == self.src_id)?;
        // (the one read only: a watched controller nobody uses is left as Steam set it)
        match self.watched[i].family {
            Family::Deck => Self::deck_enable(&self.hid, &mut self.watched[i], now_ms),
            Family::Triton => Self::triton_enable(&self.hid, &mut self.watched[i], now_ms),
            Family::DualSense => {}
        }
        let w = &mut self.watched[i];
        // (reports arriving for seconds with no motion in them, and nothing here to turn the sensors on: said once)
        if !w.told_empty
            && !w.writable
            && !w.live(now_ms)
            && now_ms.saturating_sub(w.open_ms) > 4000
            && w.live_ms.is_none_or(|l| now_ms.saturating_sub(l) > 4000)
        {
            w.told_empty = true;
            tracing::info!(target: crate::pads::TARGET,
                "pads: motion: {} sends no motion: its sensors are off, or its reports carry none (Steam's controller \
                 settings for this game)",
                w.family.name()
            );
        }
        if !w.live(now_ms) {
            return None;
        }
        let input_age_ms = w
            .moved_ms
            .map_or(u32::MAX, |t| u32::try_from(now_ms.saturating_sub(t)).unwrap_or(u32::MAX - 1).min(u32::MAX - 1));
        Some(Motion {
            family: w.family,
            serial: self.serial,
            device: w.device,
            node: node_id(&w.path),
            pad: 0,
            input_age_ms,
            m: w.held,
        })
    }

    /// Every device let go, a Deck's sensors' setting as it was found where this reader still owns it (a Steam
    /// Controller's left as it is): the game no longer asks (its Motion controls off), or the session ends. No probe for a
    /// second after it (a game that asks and stops every other poll makes the builder write the setting once a second
    /// at most).
    pub fn stop(&mut self) {
        if self.watched.is_empty() && self.probe.is_none() {
            return;
        }
        self.restart(self.seen_ms + 1000);
    }
}

impl<H: Hid> Drop for Reader<H> {
    fn drop(&mut self) {
        self.restart(0);
    }
}

/// What [`Background`] polls on its thread: a [`Reader`], or a test's.
pub trait Poller: Send + 'static {
    /// [`Reader::poll`].
    fn poll(&mut self, now_ms: u64, want: Want) -> Option<Motion>;
    /// [`Reader::stop`].
    fn stop(&mut self);
}

impl<H: Hid + Send + 'static> Poller for Reader<H>
where
    H::Dev: Send,
{
    fn poll(&mut self, now_ms: u64, want: Want) -> Option<Motion> {
        Reader::poll(self, now_ms, want)
    }
    fn stop(&mut self) {
        Reader::stop(self);
    }
}

/// How often [`Background`]'s thread polls while something is wanted.
const POLL_MS: u64 = 4;

/// What [`Background`]'s thread and the pads' requests share.
struct Shared {
    /// The newest want a request stored.
    want: Want,
    /// The newest reading, and when its controller's own input last moved on [`Background`]'s clock (`None`: not since
    /// it was found).
    out: Option<(Motion, Option<u64>)>,
    /// (the poller holds nothing: never started, or stopped since the want went to 0)
    stopped: bool,
    quit: bool,
}

type Pair = (std::sync::Mutex<Shared>, std::sync::Condvar);

fn guard<T>(m: &std::sync::Mutex<T>) -> std::sync::MutexGuard<'_, T> {
    m.lock().unwrap_or_else(std::sync::PoisonError::into_inner)
}

/// A [`Poller`] on a thread of its own, so a slow device (a feature report waited for, a look at the system's nodes)
/// never holds the pads' snapshot back: started at the first request that wants motion and kept for the builder's
/// life, it polls every [`POLL_MS`] with the newest want while there is one, stops the poller once when the want goes
/// to 0, then sleeps until another comes. A request only stores its want and copies the newest reading, its input
/// age worked out then.
pub struct Background<P: Poller> {
    shared: std::sync::Arc<Pair>,
    /// (the poller until the thread starts, then the thread)
    poller: std::sync::Mutex<Option<P>>,
    thread: std::sync::Mutex<Option<std::thread::JoinHandle<()>>>,
    began: std::time::Instant,
}

impl<P: Poller> Background<P> {
    /// `poller`, its thread not started yet.
    pub fn new(poller: P) -> Self {
        let shared = Shared { want: Want::default(), out: None, stopped: true, quit: false };
        Self {
            shared: std::sync::Arc::new((std::sync::Mutex::new(shared), std::sync::Condvar::new())),
            poller: std::sync::Mutex::new(Some(poller)),
            thread: std::sync::Mutex::new(None),
            began: std::time::Instant::now(),
        }
    }

    /// The poller's clock, and the input ages': ms since [`Background::new`].
    fn now_ms(began: std::time::Instant) -> u64 {
        u64::try_from(began.elapsed().as_millis()).unwrap_or(u64::MAX)
    }

    /// `want` stored for the thread (started now, the first time something is wanted), and the newest reading of a
    /// family it asks for, its input age as of now: `None` without one. Never touches a device nor waits on a poll.
    pub fn motion(&self, want: Want) -> Option<Motion> {
        let want = Want { families: want.families & FAMILIES_ALL, ..want };
        let out = {
            let mut s = guard(&self.shared.0);
            if s.want != want {
                s.want = want;
                self.shared.1.notify_all();
            }
            s.out
        };
        if want.families == 0 {
            return None;
        }
        self.start();
        let (m, input_at) = out.filter(|(m, _)| want.families & m.family.bit() != 0)?;
        let now = Self::now_ms(self.began);
        let input_age_ms = input_at
            .map_or(u32::MAX, |t| u32::try_from(now.saturating_sub(t)).unwrap_or(u32::MAX - 1).min(u32::MAX - 1));
        Some(Motion { input_age_ms, ..m })
    }

    /// Nothing wanted any more, and the devices let go (a Deck's setting put back) before it returns, or `wait` gone
    /// by: the session's end, which the builder may not outlive by much.
    pub fn end(&self, wait: std::time::Duration) {
        let deadline = std::time::Instant::now() + wait;
        let mut s = guard(&self.shared.0);
        s.want = Want::default();
        self.shared.1.notify_all();
        while !s.stopped {
            let left = deadline.saturating_duration_since(std::time::Instant::now());
            if left.is_zero() {
                break;
            }
            s = self.shared.1.wait_timeout(s, left).unwrap_or_else(std::sync::PoisonError::into_inner).0;
        }
    }

    /// The thread, the first time something is wanted.
    fn start(&self) {
        let Some(poller) = guard(&self.poller).take() else { return };
        let shared = std::sync::Arc::clone(&self.shared);
        let began = self.began;
        match std::thread::Builder::new().name("pads-motion".into()).spawn(move || Self::run(poller, &shared, began)) {
            Ok(t) => *guard(&self.thread) = Some(t),
            Err(e) => {
                tracing::warn!(target: crate::pads::TARGET, "pads: motion: no thread for the controllers' own sensors ({e}): none read")
            }
        }
    }

    /// The thread: a poll every [`POLL_MS`] with the newest want, its reading published with when its input moved;
    /// the want 0, one stop, then asleep until it changes. The poller is called outside the lock.
    fn run(mut poller: P, shared: &Pair, began: std::time::Instant) {
        let (lock, cv) = shared;
        let mut s = guard(lock);
        loop {
            if s.quit || s.want.families == 0 {
                if !s.stopped {
                    drop(s);
                    poller.stop();
                    s = guard(lock);
                    (s.stopped, s.out) = (true, None);
                    cv.notify_all();
                } else if s.quit {
                    return;
                } else {
                    s = cv.wait(s).unwrap_or_else(std::sync::PoisonError::into_inner);
                }
                continue;
            }
            let want = s.want;
            s.stopped = false;
            drop(s);
            let now = Self::now_ms(began);
            let m = poller.poll(now, want);
            let input_at = |m: &Motion| (m.input_age_ms != u32::MAX).then(|| now.saturating_sub(m.input_age_ms.into()));
            s = guard(lock);
            s.out = m.map(|m| (m, input_at(&m)));
            // (the rest of the period, or a new want)
            let rest = POLL_MS.saturating_sub(Self::now_ms(began).saturating_sub(now));
            if rest > 0 {
                s = cv
                    .wait_timeout(s, std::time::Duration::from_millis(rest))
                    .unwrap_or_else(std::sync::PoisonError::into_inner)
                    .0;
            }
        }
    }
}

impl<P: Poller> Drop for Background<P> {
    /// The devices let go and the thread ended (the builder's lives as long as the builder; a test's ends).
    fn drop(&mut self) {
        guard(&self.shared.0).quit = true;
        self.shared.1.notify_all();
        if let Some(t) = guard(&self.thread).take() {
            let _ = t.join();
        }
    }
}

/// A HID device's USB ids from its uevent text (`HID_ID=<bus>:<vendor>:<product>`, hex).
#[must_use]
pub fn hid_id(uevent: &str) -> Option<(u16, u16)> {
    let id = uevent.lines().find_map(|l| l.strip_prefix("HID_ID="))?;
    let mut f =
        id.split(':').skip(1).map(|v| u32::from_str_radix(v.trim(), 16).ok().and_then(|v| u16::try_from(v).ok()));
    Some((f.next()??, f.next()??))
}

/// A HID device's own identity from its uevent text (`HID_UNIQ=`, a Bluetooth address or a serial), empty where it has
/// none.
#[must_use]
pub fn hid_uniq(uevent: &str) -> &str {
    uevent.lines().find_map(|l| l.strip_prefix("HID_UNIQ=")).unwrap_or("").trim()
}

/// The system's hidraw nodes (`/sys/class/hidraw`, `/dev/hidraw*`).
#[cfg(target_os = "linux")]
#[derive(Clone, Copy, Debug, Default)]
pub struct Sys;

#[cfg(target_os = "linux")]
#[allow(unsafe_code)]
impl Hid for Sys {
    type Dev = i32;

    fn nodes(&self) -> Vec<Node> {
        let Ok(rd) = std::fs::read_dir("/sys/class/hidraw") else { return Vec::new() };
        let mut v: Vec<Node> = rd
            .flatten()
            .map(|e| e.file_name().to_string_lossy().into_owned())
            .filter(|n| n.starts_with("hidraw"))
            .filter_map(|n| {
                let t = std::fs::read_to_string(format!("/sys/class/hidraw/{n}/device/uevent")).ok()?;
                let (vendor, product) = hid_id(&t)?;
                family(vendor, product)?;
                Some(Node { path: format!("/dev/{n}"), vendor, product, uniq: hid_uniq(&t).to_owned() })
            })
            .collect();
        v.sort_by(|a, b| a.path.cmp(&b.path));
        v
    }

    fn open(&self, path: &str, writable: bool) -> Option<i32> {
        let c = std::ffi::CString::new(path).ok()?;
        let flags = if writable { libc::O_RDWR } else { libc::O_RDONLY };
        // SAFETY: a NUL-ended path; the descriptor is this reader's, closed by close().
        let fd = unsafe { libc::open(c.as_ptr(), flags | libc::O_NONBLOCK | libc::O_CLOEXEC) };
        (fd >= 0).then_some(fd)
    }

    fn read(&self, fd: &mut i32, buf: &mut [u8]) -> Read {
        // SAFETY: buf is writable for its length.
        let n = unsafe { libc::read(*fd, buf.as_mut_ptr().cast(), buf.len()) };
        if n >= 0 {
            return Read::Got(n as usize);
        }
        match std::io::Error::last_os_error().raw_os_error() {
            Some(libc::EAGAIN | libc::EINTR) => Read::Empty,
            _ => Read::Gone,
        }
    }

    fn set_feature(&self, fd: &mut i32, buf: &[u8]) -> bool {
        let mut b = buf.to_vec();
        // SAFETY: HIDIOCSFEATURE(len) on a hidraw descriptor, the buffer of that length.
        unsafe { libc::ioctl(*fd, ioc(0x06, b.len()), b.as_mut_ptr()) >= 0 }
    }

    fn get_feature(&self, fd: &mut i32, buf: &mut [u8]) -> Option<usize> {
        // SAFETY: HIDIOCGFEATURE(len) on a hidraw descriptor, the buffer of that length.
        let n = unsafe { libc::ioctl(*fd, ioc(0x07, buf.len()), buf.as_mut_ptr()) };
        usize::try_from(n).ok()
    }

    fn close(&self, fd: i32) {
        // SAFETY: a descriptor this reader opened, closed once.
        unsafe { libc::close(fd) };
    }
}

/// `_IOWR('H', nr, len)`: hidraw's feature report ioctls (linux/hidraw.h's, which SteamOS keeps out of /usr/include).
#[cfg(target_os = "linux")]
fn ioc(nr: u64, len: usize) -> libc::Ioctl {
    ((3u64 << 30) | ((len as u64 & 0x3fff) << 16) | (u64::from(b'H') << 8) | nr) as libc::Ioctl
}

/// The id after `<key>_` or `<key>&` in a Windows interface path. USB's paths say `VID_28DE&PID_1304`; Bluetooth's put
/// the id's source before the vendor (`_VID&0002054c_PID&0ce6`), so the vendor is the last four digits of the run
/// (`last`) and the product the first four.
#[must_use]
pub fn win_id(path: &str, key: &str, last: bool) -> Option<u16> {
    let b = path.as_bytes();
    let k = key.as_bytes();
    (0..b.len()).find_map(|i| {
        let at = b.get(i..i + 4)?;
        if !at[..3].eq_ignore_ascii_case(k) || !matches!(at[3], b'_' | b'&') {
            return None;
        }
        let digits = &b[i + 4..];
        let n = digits.iter().take(8).take_while(|c| c.is_ascii_hexdigit()).count();
        if n < 4 {
            return None;
        }
        let d = if last { &digits[n - 4..n] } else { &digits[..4] };
        u16::from_str_radix(std::str::from_utf8(d).ok()?, 16).ok()
    })
}

#[cfg(all(windows, not(feature = "xbox-console")))]
pub use win::{Dev, Sys};

/// (the console has no HID devices to open: none is ever made)
#[cfg(all(windows, feature = "xbox-console"))]
pub struct Dev;
/// (the console's HID devices: none)
#[cfg(all(windows, feature = "xbox-console"))]
pub struct Sys;
#[cfg(all(windows, feature = "xbox-console"))]
impl Hid for Sys {
    type Dev = Dev;
    fn nodes(&self) -> Vec<Node> {
        Vec::new()
    }
    fn open(&self, _: &str, _: bool) -> Option<Dev> {
        None
    }
    fn read(&self, _: &mut Dev, _: &mut [u8]) -> Read {
        Read::Gone
    }
    fn set_feature(&self, _: &mut Dev, _: &[u8]) -> bool {
        false
    }
    fn get_feature(&self, _: &mut Dev, _: &mut [u8]) -> Option<usize> {
        None
    }
    fn close(&self, _: Dev) {}
}

/// The HID class driver's device interfaces, found with cfgmgr32 (`CM_Get_Device_Interface_ListW` over
/// `GUID_DEVINTERFACE_HID`) and read with plain file I/O and the driver's own ioctls. Not SetupDi* and HidD_*: started
/// from Steam with Steam Input on, Steam's overlay hooks those to hide the controllers Steam Input drives (PrimeRecomp's
/// approach, github.com/gminustwo/primerecomp, runtime/platform/windows.c, MIT, written here from its facts). Reports
/// as hidraw gives them: Windows puts a 0 in front of an unnumbered input report, and that 0 is taken off.
#[cfg(all(windows, not(feature = "xbox-console")))]
#[allow(unsafe_code)]
mod win {
    use super::{Hid, Node, Read, family, win_id};
    use core::ffi::c_void;
    use windows_sys::Win32::Devices::DeviceAndDriverInstallation::{
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT, CM_Get_Device_Interface_List_SizeW, CM_Get_Device_Interface_ListW,
        CR_BUFFER_SMALL, CR_SUCCESS,
    };
    use windows_sys::Win32::Devices::HumanInterfaceDevice::{
        GUID_DEVINTERFACE_HID, HID_COLLECTION_INFORMATION, HIDP_CAPS, HIDP_STATUS_SUCCESS, HidP_GetCaps,
    };
    use windows_sys::Win32::Foundation::{
        CloseHandle, ERROR_IO_INCOMPLETE, ERROR_IO_PENDING, GENERIC_READ, GENERIC_WRITE, GetLastError, HANDLE,
        INVALID_HANDLE_VALUE, WAIT_OBJECT_0,
    };
    use windows_sys::Win32::Storage::FileSystem::{
        CreateFileW, FILE_FLAG_OVERLAPPED, FILE_SHARE_READ, FILE_SHARE_WRITE, OPEN_EXISTING, ReadFile,
    };
    use windows_sys::Win32::System::IO::{CancelIoEx, DeviceIoControl, GetOverlappedResult, OVERLAPPED};
    use windows_sys::Win32::System::Threading::{CreateEventW, WaitForSingleObject};

    /// `CTL_CODE(FILE_DEVICE_KEYBOARD, function, method, FILE_ANY_ACCESS)`: hidclass.h's ioctls.
    const fn ctl(function: u32, method: u32) -> u32 {
        (0x0b << 16) | (function << 2) | method
    }
    const IOCTL_COLLECTION_INFO: u32 = ctl(106, 0); // (IOCTL_HID_GET_COLLECTION_INFORMATION, 0xB01A8)
    const IOCTL_COLLECTION_DESC: u32 = ctl(100, 3); // (IOCTL_HID_GET_COLLECTION_DESCRIPTOR, 0xB0193)
    const IOCTL_SET_FEATURE: u32 = ctl(100, 1); // (IOCTL_HID_SET_FEATURE, 0xB0191)
    const IOCTL_GET_FEATURE: u32 = ctl(100, 2); // (IOCTL_HID_GET_FEATURE, 0xB0192)
    /// The longest a feature report is waited for.
    const FEATURE_MS: u32 = 50;

    /// The HID class driver's nodes.
    #[derive(Clone, Copy, Debug, Default)]
    pub struct Sys;

    /// An open node: one read kept pending, and a feature report's own event beside it.
    pub struct Dev {
        h: HANDLE,
        ov: Box<OVERLAPPED>,
        pending: bool,
        input: Vec<u8>,
        feature_len: usize,
        feature_ev: HANDLE,
    }

    // SAFETY: the handles and the pending read's buffer and OVERLAPPED are this Dev's alone, used by one thread at a
    // time (the reader's own, super::Background), and kept where they are until the read is cancelled at the close.
    unsafe impl Send for Dev {}

    /// The collection's input and feature report lengths, from its preparsed data as the class driver gives it (what
    /// HidD_GetPreparsedData returns, without hid.dll's hooked call).
    fn caps(h: HANDLE) -> Option<(usize, usize)> {
        // SAFETY: plain data, all zeros valid.
        let mut info: HID_COLLECTION_INFORMATION = unsafe { core::mem::zeroed() };
        let mut got = 0u32;
        let size = core::mem::size_of::<HID_COLLECTION_INFORMATION>() as u32;
        // SAFETY: an open handle; the output is `info`, of its size.
        let ok = unsafe {
            DeviceIoControl(
                h,
                IOCTL_COLLECTION_INFO,
                core::ptr::null(),
                0,
                (&raw mut info).cast(),
                size,
                &mut got,
                core::ptr::null_mut(),
            )
        };
        if ok == 0 || got < size || info.DescriptorSize == 0 {
            return None;
        }
        // (8-byte aligned, as malloc's would be: the driver's structure)
        let mut pre = vec![0u64; (info.DescriptorSize as usize).div_ceil(8)];
        // SAFETY: as above, the output `pre`, at least DescriptorSize bytes.
        let ok = unsafe {
            DeviceIoControl(
                h,
                IOCTL_COLLECTION_DESC,
                core::ptr::null(),
                0,
                pre.as_mut_ptr().cast(),
                info.DescriptorSize,
                &mut got,
                core::ptr::null_mut(),
            )
        };
        if ok == 0 {
            return None;
        }
        // SAFETY: plain data, all zeros valid.
        let mut caps: HIDP_CAPS = unsafe { core::mem::zeroed() };
        // SAFETY: the preparsed data the driver just gave, alive for the call.
        if unsafe { HidP_GetCaps(pre.as_ptr() as isize, &mut caps) } != HIDP_STATUS_SUCCESS {
            return None;
        }
        Some((usize::from(caps.InputReportByteLength), usize::from(caps.FeatureReportByteLength)))
    }

    impl Dev {
        /// A feature report's ioctl on `report` (the collection's feature length), waited for at most
        /// [`FEATURE_MS`]: the bytes the driver returned, `None` when it failed or did not answer in time (then it is
        /// cancelled, and that waited for, before the buffer goes). The report is both of the ioctl's buffers: the
        /// class driver takes it from its direct one for both codes, and some filters look at the other.
        fn feature(&mut self, code: u32, report: &mut [u8]) -> Option<usize> {
            // SAFETY: plain data, all zeros valid.
            let mut ov: OVERLAPPED = unsafe { core::mem::zeroed() };
            ov.hEvent = self.feature_ev;
            let len = report.len() as u32;
            let p: *mut c_void = report.as_mut_ptr().cast();
            let mut got = 0u32;
            // SAFETY: `report` and `ov` outlive the request: it finishes, or is cancelled and waited for, before the
            // return.
            unsafe {
                if DeviceIoControl(self.h, code, p, len, p, len, core::ptr::null_mut(), &mut ov) == 0 {
                    if GetLastError() != ERROR_IO_PENDING {
                        return None;
                    }
                    if WaitForSingleObject(ov.hEvent, FEATURE_MS) != WAIT_OBJECT_0 {
                        CancelIoEx(self.h, &ov);
                        GetOverlappedResult(self.h, &ov, &mut got, 1);
                        return None;
                    }
                }
                (GetOverlappedResult(self.h, &ov, &mut got, 0) != 0).then_some(got as usize)
            }
        }
    }

    impl Hid for Sys {
        type Dev = Dev;

        fn nodes(&self) -> Vec<Node> {
            let mut list = None;
            // (a device arriving between the two calls lengthens the list)
            for _ in 0..4 {
                let mut len = 0u32;
                // SAFETY: the class GUID and an out length.
                let cr = unsafe {
                    CM_Get_Device_Interface_List_SizeW(
                        &mut len,
                        &GUID_DEVINTERFACE_HID,
                        core::ptr::null(),
                        CM_GET_DEVICE_INTERFACE_LIST_PRESENT,
                    )
                };
                if cr != CR_SUCCESS || len < 2 {
                    return Vec::new();
                }
                let mut buf = vec![0u16; len as usize];
                // SAFETY: `buf` holds `len` UTF-16 units.
                let cr = unsafe {
                    CM_Get_Device_Interface_ListW(
                        &GUID_DEVINTERFACE_HID,
                        core::ptr::null(),
                        buf.as_mut_ptr(),
                        len,
                        CM_GET_DEVICE_INTERFACE_LIST_PRESENT,
                    )
                };
                if cr == CR_SUCCESS {
                    list = Some(buf);
                    break;
                }
                if cr != CR_BUFFER_SMALL {
                    return Vec::new();
                }
            }
            let Some(list) = list else { return Vec::new() };
            list.split(|&c| c == 0)
                .filter(|w| !w.is_empty())
                .filter_map(|w| {
                    let path = String::from_utf16(w).ok()?;
                    let (vendor, product) = (win_id(&path, "vid", true)?, win_id(&path, "pid", false)?);
                    family(vendor, product)?;
                    Some(Node { path, vendor, product, uniq: String::new() })
                })
                .collect()
        }

        fn open(&self, path: &str, writable: bool) -> Option<Dev> {
            let wide: Vec<u16> = path.encode_utf16().chain(std::iter::once(0)).collect();
            let access = if writable { GENERIC_READ | GENERIC_WRITE } else { GENERIC_READ };
            // SAFETY: a NUL-ended path; the handle is this Dev's, closed by close().
            let h = unsafe {
                CreateFileW(
                    wide.as_ptr(),
                    access,
                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                    core::ptr::null(),
                    OPEN_EXISTING,
                    FILE_FLAG_OVERLAPPED,
                    core::ptr::null_mut(),
                )
            };
            if h == INVALID_HANDLE_VALUE {
                return None;
            }
            // SAFETY: no name, no security attributes: two manual-reset events, closed by close().
            let (ev, feature_ev) = unsafe {
                (
                    CreateEventW(core::ptr::null(), 1, 0, core::ptr::null()),
                    CreateEventW(core::ptr::null(), 1, 0, core::ptr::null()),
                )
            };
            let lens = caps(h).filter(|l| l.0 > 0);
            let Some((input, feature_len)) = lens.filter(|_| !ev.is_null() && !feature_ev.is_null()) else {
                // SAFETY: the handles opened above, closed once.
                unsafe {
                    for e in [ev, feature_ev] {
                        if !e.is_null() {
                            CloseHandle(e);
                        }
                    }
                    CloseHandle(h);
                }
                return None;
            };
            // SAFETY: plain data, all zeros valid.
            let mut ov: Box<OVERLAPPED> = Box::new(unsafe { core::mem::zeroed() });
            ov.hEvent = ev;
            Some(Dev { h, ov, pending: false, input: vec![0; input], feature_len, feature_ev })
        }

        /// One read is kept pending; a call takes its report when it has finished and starts the next one at the next
        /// call. The class driver keeps the reports that arrive meanwhile (32 by default), so a call that finds one
        /// finished and asks again is given the next at once.
        fn read(&self, d: &mut Dev, buf: &mut [u8]) -> Read {
            // SAFETY: the read's buffer and OVERLAPPED are the Dev's, boxed or heap, kept until it finishes or is
            // cancelled at the close.
            unsafe {
                if !d.pending {
                    let ok =
                        ReadFile(d.h, d.input.as_mut_ptr(), d.input.len() as u32, core::ptr::null_mut(), &mut *d.ov);
                    if ok == 0 && GetLastError() != ERROR_IO_PENDING {
                        return Read::Gone; // (ERROR_DEVICE_NOT_CONNECTED, a handle gone bad)
                    }
                    d.pending = true;
                }
                let mut got = 0u32;
                if GetOverlappedResult(d.h, &*d.ov, &mut got, 0) == 0 {
                    if GetLastError() == ERROR_IO_INCOMPLETE {
                        return Read::Empty;
                    }
                    d.pending = false;
                    return Read::Gone;
                }
                d.pending = false;
                let mut p = &d.input[..(got as usize).min(d.input.len())];
                if p.first() == Some(&0) {
                    p = &p[1..]; // (an unnumbered report: Windows' 0 in front, which hidraw does not give)
                }
                if p.is_empty() {
                    return Read::Empty;
                }
                let n = p.len().min(buf.len());
                buf[..n].copy_from_slice(&p[..n]);
                Read::Got(n)
            }
        }

        fn set_feature(&self, d: &mut Dev, buf: &[u8]) -> bool {
            if buf.is_empty() || buf.len() > d.feature_len {
                return false;
            }
            // (the driver takes the feature length exactly, 0-padded)
            let mut report = vec![0u8; d.feature_len];
            report[..buf.len()].copy_from_slice(buf);
            d.feature(IOCTL_SET_FEATURE, &mut report).is_some()
        }

        fn get_feature(&self, d: &mut Dev, buf: &mut [u8]) -> Option<usize> {
            if buf.is_empty() || d.feature_len == 0 {
                return None;
            }
            let mut report = vec![0u8; d.feature_len];
            report[0] = buf[0];
            let mut got = d.feature(IOCTL_GET_FEATURE, &mut report)?;
            if report[0] == 0 {
                got += 1; // (an unnumbered report: the count leaves out the 0 in front, as hidapi found; hidraw's has it)
            }
            let got = got.min(d.feature_len).min(buf.len());
            buf[..got].copy_from_slice(&report[..got]);
            (got > 0).then_some(got)
        }

        fn close(&self, d: Dev) {
            // SAFETY: the Dev's own handles, closed once; a pending read cancelled and waited for first (its buffer is
            // the driver's until then).
            unsafe {
                if d.pending {
                    let mut got = 0u32;
                    CancelIoEx(d.h, &*d.ov);
                    GetOverlappedResult(d.h, &*d.ov, &mut got, 1);
                }
                CloseHandle(d.h);
                CloseHandle(d.ov.hEvent);
                CloseHandle(d.feature_ev);
            }
        }
    }
}

#[cfg(test)]
mod tests;
