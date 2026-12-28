//! Nintendo's GameCube controller adapter (WUP-028, the Wii U and Switch one) over USB, read by the builder (Windows),
//! as the game's other pads are ([`crate::pads`]).
//!
//! SDL has a driver for the adapter, but reaches it only through libusb, which the SDL Longshot ships is built
//! without: SDL's Windows HID path passes the adapter over (`SDL_libusb_required` in SDL's `src/hidapi/SDL_hidapi.c`).
//! So, as [`crate::switch2`] does for the Switch 2 Pro Controller, the builder talks to it itself, over WinUSB: the
//! driver Zadig puts on the adapter, which Dolphin and the other programs that read it ask for too (without it Windows
//! keeps its own driver on the adapter, and the builder says so in its log). It starts the adapter, reads its reports
//! and gives each controller plugged into its four ports to its own SDL3 as a virtual gamepad: the builder's pad list
//! then has it as any pad, its snapshot carries it to the game, and the game's rumble reaches a wired controller when
//! the adapter's second (grey) plug is in, as the adapter's motors take their power from it.
//!
//! The adapter's protocol, as SDL's driver (`src/joystick/hidapi/SDL_hidapi_gamecube.c`) and Dolphin's
//! (`Source/Core/InputCommon/GCAdapter.cpp`) speak it: a class request (SET_PROTOCOL 1) some adapters need, then
//! [`START`] on the interrupt OUT endpoint; from then on a [`REPORT_LEN`]-byte report on the IN endpoint, ID
//! [`REPORT_ID`] and nine bytes a port ([`slots`]); [`RUMBLE`] and a byte a port turns the motors on and off
//! ([`rumble_report`]).
//!
//! The buttons keep Nintendo's names ([`state`]): A is the game's A, B its B, X its X, Y its Y, Start its Plus;
//! Z its R, the L and R triggers its ZL and ZR (how far each is pulled), the control stick its left stick and the
//! C-stick its right. The controller has no L and no Minus: the Controls page binds those to another input.
//!
//! Windows only, and the adapter's Wii U/Switch protocol only (the official adapter has no other; a third-party one in
//! its PC mode is a plain HID controller SDL reads itself). `HOS_GAMECUBE=0` (the game's switches) turns it off, so
//! another program (Dolphin, Delfinovin) can have the adapter: only one program at a time can.
//!
//! This module's core is the protocol, tested on canned bytes: a report made each port's state, the rumble's report.
//! Its device is the Windows part ([`os`]), whose tracing lines (`gamecube: ...`) reach the game's `longshot_log.txt`.

/// Nintendo's USB vendor id.
pub const VID: u16 = 0x057e;
/// The GameCube controller adapter's product id.
pub const PID: u16 = 0x0337;
/// The adapter's ports.
pub const PORTS: usize = 4;
/// An input report's length: its ID, then nine bytes a port.
pub const REPORT_LEN: usize = 1 + 9 * PORTS;
/// An input report's ID.
pub const REPORT_ID: u8 = 0x21;
/// The command that starts the adapter's reports.
pub const START: u8 = 0x13;
/// The rumble command's first byte.
pub const RUMBLE: u8 = 0x11;
/// SDL's gamepad buttons the virtual pad has: [`crate::switch2::button`]'s up to the d-pad's right.
pub const BUTTONS: usize = crate::switch2::button::RIGHT + 1;

/// A controller in one port of a report: how it is plugged and its eight bytes of state (the buttons, the sticks, the
/// triggers).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Slot {
    /// A WaveBird (wireless): no rumble.
    pub wireless: bool,
    /// The adapter's second plug is in: a wired controller's motor has its power.
    pub powered: bool,
    /// The port's bytes after its status: two of buttons, the control stick (x, y), the C-stick, the triggers.
    pub data: [u8; 8],
}

impl Slot {
    /// Whether this controller can rumble: wired, with the adapter's second plug in.
    #[must_use]
    pub fn can_rumble(&self) -> bool {
        self.powered && !self.wireless
    }
}

/// An input report's four ports (`None`: nothing plugged in there); `None` when it is not an input report.
#[must_use]
pub fn slots(d: &[u8]) -> Option<[Option<Slot>; PORTS]> {
    if d.len() < REPORT_LEN || d[0] != REPORT_ID {
        return None;
    }
    let mut out = [None; PORTS];
    for (i, slot) in out.iter_mut().enumerate() {
        let p = &d[1 + 9 * i..1 + 9 * (i + 1)];
        // (the status: 0x10 a wired controller, 0x20 a WaveBird, 0x04 the second plug in)
        if p[0] & 0x30 == 0 {
            continue;
        }
        let mut data = [0u8; 8];
        data.copy_from_slice(&p[1..9]);
        *slot = Some(Slot { wireless: p[0] & 0x20 != 0, powered: p[0] & 0x04 != 0, data });
    }
    Some(out)
}

/// The reach seen of a controller's six axes (the sticks' x and y, then the triggers), widened as it moves: SDL's
/// driver's (`ResetAxisRange`), 40 to 216 at first, the sticks' rest at 128.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Ranges {
    min: [u8; 6],
    max: [u8; 6],
}

impl Default for Ranges {
    fn default() -> Self {
        Self { min: [128 - 88; 6], max: [128 + 88; 6] }
    }
}

/// `v` from `min`..`max` to SDL's axis range, as SDL's `HIDAPI_RemapVal`.
fn remap(v: u8, min: u8, max: u8) -> i16 {
    if max <= min {
        return 0;
    }
    let f = (f32::from(v) - f32::from(min)) * 65535.0 / (f32::from(max) - f32::from(min)) - 32768.0;
    f.clamp(-32768.0, 32767.0) as i16
}

/// A controller's state ([`crate::switch2::State`], no motion) from its slot, its axes' reach widened by what it
/// reports (`r`, kept from one report to the next while it stays plugged in).
#[must_use]
pub fn state(r: &mut Ranges, s: &Slot) -> crate::switch2::State {
    use crate::switch2::button as b;
    let mut st = crate::switch2::State::default();
    let d = &s.data;
    // (Nintendo's names: A the game's A, which is SDL's east, as the game reads a pad by place)
    let bits = [
        (0, 0x01, b::EAST),
        (0, 0x02, b::SOUTH),
        (0, 0x04, b::NORTH),
        (0, 0x08, b::WEST),
        (0, 0x10, b::LEFT),
        (0, 0x20, b::RIGHT),
        (0, 0x40, b::DOWN),
        (0, 0x80, b::UP),
        (1, 0x01, b::START),
        (1, 0x02, b::RSHOULDER),
    ];
    for (byte, mask, button) in bits {
        st.buttons[button] = d[byte] & mask != 0;
    }
    for k in 0..6 {
        let v = d[2 + k];
        r.min[k] = r.min[k].min(v);
        r.max[k] = r.max[k].max(v);
        let a = remap(v, r.min[k], r.max[k]);
        // (the sticks' y: up is a higher value from the controller, a lower one in SDL)
        st.axes[k] = if k == 1 || k == 3 { !a } else { a };
    }
    st
}

/// The rumble command turning each port's motor on or off.
#[must_use]
pub fn rumble_report(on: [bool; PORTS]) -> [u8; 1 + PORTS] {
    let mut r = [RUMBLE, 0, 0, 0, 0];
    for (i, o) in on.iter().enumerate() {
        r[1 + i] = u8::from(*o);
    }
    r
}

/// Whether the game's switches turn the driver on (`HOS_GAMECUBE`, on when unset), read as every switch is
/// ([`crate::switch`]: set empty is off; a value it does not know, the default).
#[must_use]
pub fn switched_on(game: &[(String, String)]) -> bool {
    game.iter().find(|(n, _)| n == "HOS_GAMECUBE").is_none_or(|(_, v)| crate::switch(v).unwrap_or(true))
}

#[cfg(all(windows, not(feature = "xbox-console")))]
pub use os::start as start_driver;

/// (the console: the app reads the controllers, and the builder drives none)
#[cfg(all(windows, feature = "xbox-console"))]
pub fn start_driver(_sdl: &crate::pads::Sdl, _game: &[(String, String)]) {}

/// The Windows device: the adapter found on WinUSB, its reports read and its rumble written on one thread, a virtual
/// pad in the builder's SDL3 for each controller plugged in.
#[cfg(all(windows, not(feature = "xbox-console")))]
#[allow(unsafe_code)]
mod os {
    use super::{PORTS, Ranges};
    use crate::winusb::{find_path, interface_class, open_file};
    use std::sync::atomic::{AtomicBool, Ordering};
    use windows_sys::Win32::Devices::HumanInterfaceDevice::HidD_GetHidGuid;
    use windows_sys::Win32::Devices::Usb::{
        PIPE_TRANSFER_TIMEOUT, USB_INTERFACE_DESCRIPTOR, UsbdPipeTypeInterrupt, WINUSB_INTERFACE_HANDLE,
        WINUSB_PIPE_INFORMATION, WINUSB_SETUP_PACKET, WinUsb_ControlTransfer, WinUsb_FlushPipe, WinUsb_Free,
        WinUsb_Initialize, WinUsb_QueryInterfaceSettings, WinUsb_QueryPipe, WinUsb_ReadPipe, WinUsb_SetPipePolicy,
        WinUsb_WritePipe,
    };
    use windows_sys::Win32::Foundation::{CloseHandle, ERROR_SEM_TIMEOUT, GetLastError, HANDLE};
    use windows_sys::core::GUID;

    /// The adapter's interface over WinUSB.
    struct Usb {
        file: HANDLE,
        usb: WINUSB_INTERFACE_HANDLE,
        ep_in: u8,
        ep_out: u8,
    }

    impl Drop for Usb {
        fn drop(&mut self) {
            // SAFETY: handles this owns, freed once.
            unsafe {
                WinUsb_Free(self.usb);
                CloseHandle(self.file);
            }
        }
    }

    impl Usb {
        fn write(&self, out: &[u8]) -> bool {
            let mut done = 0u32;
            // SAFETY: an open interface; the buffer lives across the (synchronous) call.
            let ok = unsafe {
                WinUsb_WritePipe(self.usb, self.ep_out, out.as_ptr(), out.len() as u32, &mut done, std::ptr::null())
            };
            ok != 0 && done as usize == out.len()
        }
        /// A report read: Ok(bytes), or Err(true: none came in the pipe's time, false: the adapter is gone).
        fn read(&self, buf: &mut [u8]) -> Result<usize, bool> {
            let mut done = 0u32;
            // SAFETY: as above.
            let ok = unsafe {
                WinUsb_ReadPipe(self.usb, self.ep_in, buf.as_mut_ptr(), buf.len() as u32, &mut done, std::ptr::null())
            };
            if ok != 0 {
                return Ok(done as usize);
            }
            // SAFETY: plain call.
            Err(unsafe { GetLastError() } == ERROR_SEM_TIMEOUT)
        }
    }

    /// What was told once, not again until it changes.
    #[derive(Default)]
    struct Told {
        busy: bool,
        not_winusb: bool,
    }

    /// Whether an adapter is plugged in with Windows' own HID driver on it, not WinUSB: then nothing can read it.
    fn on_hid_driver() -> bool {
        let mut hid_class = GUID { data1: 0, data2: 0, data3: 0, data4: [0; 8] };
        // SAFETY: writes the GUID.
        unsafe { HidD_GetHidGuid(&mut hid_class) };
        find_path(&hid_class, super::VID, super::PID, None).is_some()
    }

    /// The adapter found on WinUSB, opened and started.
    fn open(told: &mut Told) -> Option<Usb> {
        let Some(class) = interface_class(super::VID, super::PID, None) else {
            let hid = on_hid_driver();
            if hid && !told.not_winusb {
                tracing::info!(
                    "gamecube: a GameCube controller adapter is plugged in with Windows' own driver on it: Longshot \
                     reads it through WinUSB (Zadig: choose the WUP-028, then WinUSB, then Replace Driver)"
                );
            }
            told.not_winusb = hid;
            return None;
        };
        let path = find_path(&class, super::VID, super::PID, None)?;
        let file = open_file(&path);
        let mut usb: WINUSB_INTERFACE_HANDLE = std::ptr::null_mut();
        // SAFETY: an open device handle; usb written.
        if file.is_none_or(|f| unsafe { WinUsb_Initialize(f, &mut usb) } == 0) {
            if !told.busy {
                tracing::info!(
                    "gamecube: a GameCube controller adapter is plugged in, but another program has it (error {}): \
                     close it and the builder takes the adapter (Dolphin, Delfinovin, Steam)",
                    // SAFETY: plain call.
                    unsafe { GetLastError() }
                );
            }
            told.busy = true;
            if let Some(f) = file {
                // SAFETY: the handle opened above.
                unsafe { CloseHandle(f) };
            }
            return None;
        }
        told.busy = false;
        let file = file?;
        let (mut ep_in, mut ep_out, mut in_packet) = (0u8, 0u8, 0u16);
        // SAFETY: a zeroed descriptor is the call's output.
        let mut ifd: USB_INTERFACE_DESCRIPTOR = unsafe { std::mem::zeroed() };
        // SAFETY: the interface is open.
        if unsafe { WinUsb_QueryInterfaceSettings(usb, 0, &mut ifd) } != 0 {
            for i in 0..ifd.bNumEndpoints {
                // SAFETY: as above.
                let mut pi: WINUSB_PIPE_INFORMATION = unsafe { std::mem::zeroed() };
                // SAFETY: the interface is open; pi written.
                if unsafe { WinUsb_QueryPipe(usb, 0, i, &mut pi) } == 0 || pi.PipeType != UsbdPipeTypeInterrupt {
                    continue;
                }
                if pi.PipeId & 0x80 != 0 {
                    (ep_in, in_packet) = (pi.PipeId, pi.MaximumPacketSize);
                } else {
                    ep_out = pi.PipeId;
                }
            }
        }
        let dev = Usb { file, usb, ep_in, ep_out };
        if ep_in == 0 || ep_out == 0 {
            tracing::warn!("gamecube: the adapter has no interrupt endpoints both ways");
            return None;
        }
        let (read_ms, write_ms): (u32, u32) = (1000, 100);
        // SAFETY: the interface is open; the policies' values live across the calls.
        unsafe {
            WinUsb_FlushPipe(usb, ep_in); // (reports nobody read, from whoever had the adapter before)
            WinUsb_SetPipePolicy(usb, ep_in, PIPE_TRANSFER_TIMEOUT, 4, (&raw const read_ms).cast());
            WinUsb_SetPipePolicy(usb, ep_out, PIPE_TRANSFER_TIMEOUT, 4, (&raw const write_ms).cast());
        }
        // (SET_PROTOCOL 1 to the interface, as Dolphin and SDL send it first: some adapters report only after it; the
        // official one takes it or not, either way)
        let setup = WINUSB_SETUP_PACKET { RequestType: 0x21, Request: 11, Value: 1, Index: 0, Length: 0 };
        let mut done = 0u32;
        // SAFETY: the interface is open; no data stage.
        unsafe { WinUsb_ControlTransfer(usb, setup, std::ptr::null_mut(), 0, &mut done, std::ptr::null()) };
        if !dev.write(&[super::START]) {
            // SAFETY: plain call.
            tracing::warn!("gamecube: the adapter did not take its start command (error {})", unsafe {
                GetLastError()
            });
            return None;
        }
        tracing::info!(
            "gamecube: GameCube controller adapter over WinUSB: started (its reports in packets of {in_packet} bytes)"
        );
        Some(dev)
    }

    /// Each port's rumble as the game asks it (SDL's callbacks), and whether that port's controller can rumble.
    static WANT: [AtomicBool; PORTS] = [const { AtomicBool::new(false) }; PORTS];
    static CAN: [AtomicBool; PORTS] = [const { AtomicBool::new(false) }; PORTS];

    extern "C" fn v_rumble<const P: usize>(_: *mut std::ffi::c_void, low: u16, high: u16) -> bool {
        WANT[P].store(low > 0 || high > 0, Ordering::Relaxed);
        CAN[P].load(Ordering::Relaxed)
    }
    extern "C" fn v_effect(_: *mut std::ffi::c_void, _: *const std::ffi::c_void, _: i32) -> bool {
        false
    }
    extern "C" fn v_sensors(_: *mut std::ffi::c_void, _: bool) -> bool {
        false
    }
    const RUMBLES: [extern "C" fn(*mut std::ffi::c_void, u16, u16) -> bool; PORTS] =
        [v_rumble::<0>, v_rumble::<1>, v_rumble::<2>, v_rumble::<3>];

    /// The driver started once, when the builder's SDL3 is loaded (crate::pads::shared): its thread, unless
    /// `HOS_GAMECUBE=0`, or the SDL3 found lacks the virtual joysticks' calls (the adapter would be taken from another
    /// program and given to no one).
    pub fn start(sdl: &'static crate::pads::Sdl, game_switches: &[(String, String)]) {
        static STARTED: AtomicBool = AtomicBool::new(false);
        if !super::switched_on(game_switches) || !sdl.has_virtual_pads() {
            return;
        }
        if STARTED.swap(true, Ordering::SeqCst) {
            return;
        }
        tracing::info!(
            "gamecube: looking for a GameCube controller adapter on WinUSB (HOS_GAMECUBE=0 leaves it alone)"
        );
        let _ = std::thread::Builder::new().name("gamecube".into()).spawn(move || main(sdl));
    }

    fn main(sdl: &'static crate::pads::Sdl) {
        let mut told = Told::default();
        loop {
            // (the adapter taken only once its pads can be given: the builder's SDL started, by the pads' first
            // session)
            while !sdl.started_ok() {
                std::thread::sleep(std::time::Duration::from_millis(500));
            }
            let Some(usb) = open(&mut told) else {
                std::thread::sleep(std::time::Duration::from_secs(2));
                continue;
            };
            let why = serve(sdl, &usb);
            tracing::info!("gamecube: the adapter: {why}");
            for (w, c) in WANT.iter().zip(&CAN) {
                w.store(false, Ordering::Relaxed);
                c.store(false, Ordering::Relaxed);
            }
            drop(usb);
            std::thread::sleep(std::time::Duration::from_millis(500));
        }
    }

    /// The adapter's reports read until it goes: each port's pad made, set and dropped as controllers come and go, the
    /// rumble written when the game changes it. Why it ended.
    fn serve(sdl: &'static crate::pads::Sdl, usb: &Usb) -> String {
        let mut pads: [Option<(crate::pads::VirtualPad, Ranges)>; PORTS] = Default::default();
        // (one report a read, as Dolphin reads them: WinUSB keeps what a longer read would take of the next report for
        // the read after, so a bigger buffer would leave every report after the first out of line, most of them dropped)
        let mut buf = [0u8; super::REPORT_LEN];
        let (mut silent, mut told) = (0, false);
        // (the first 1000 reads: how many were no report, told once, so a player's log shows whether the reports
        // arrive whole)
        let (mut reads, mut odd) = (0u32, 0u32);
        let (mut sent, mut tries) = ([false; PORTS], 0u8);
        loop {
            let n = match usb.read(&mut buf) {
                Ok(n) => n,
                Err(true) => {
                    // (the adapter reports all the time once started; three seconds of none, it is started again)
                    silent += 1;
                    if silent >= 3 {
                        return "it sent no reports for 3 s: started again".to_owned();
                    }
                    continue;
                }
                // SAFETY: plain call.
                Err(false) => return format!("it was unplugged (error {})", unsafe { GetLastError() }),
            };
            silent = 0;
            let slots = super::slots(&buf[..n]);
            reads += 1;
            if slots.is_none() {
                odd += 1;
                if odd == 1 {
                    tracing::info!("gamecube: a read of {n} bytes was no report (it starts {:#04x})", buf[0]);
                }
            }
            if reads == 1000 {
                tracing::info!("gamecube: of its first 1000 reads, {odd} were no report");
            }
            let Some(slots) = slots else { continue };
            if !told {
                told = true;
                tracing::info!("gamecube: its reports arrive ({n} bytes)");
            }
            for (port, (slot, pad)) in slots.iter().zip(pads.iter_mut()).enumerate() {
                CAN[port].store(slot.is_some_and(|s| s.can_rumble()), Ordering::Relaxed);
                let Some(slot) = slot else {
                    if pad.take().is_some() {
                        WANT[port].store(false, Ordering::Relaxed);
                        tracing::info!("gamecube: port {}: its controller was unplugged", port + 1);
                    }
                    continue;
                };
                if pad.is_none() {
                    let Some(v) = sdl.virtual_pad(
                        super::VID,
                        super::PID,
                        c"Nintendo GameCube Controller",
                        super::BUTTONS,
                        crate::switch2::AXES,
                        false,
                        RUMBLES[port],
                        v_effect,
                        v_sensors,
                    ) else {
                        continue;
                    };
                    tracing::info!(
                        "gamecube: port {}: a {} controller{}",
                        port + 1,
                        if slot.wireless { "WaveBird" } else { "wired" },
                        if slot.wireless || slot.powered { "" } else { " (no rumble: the adapter's grey plug is out)" }
                    );
                    *pad = Some((v, Ranges::default()));
                }
                if let Some((v, r)) = pad.as_mut() {
                    v.set(&super::state(r, slot), false);
                }
            }
            let want: [bool; PORTS] =
                std::array::from_fn(|p| WANT[p].load(Ordering::Relaxed) && CAN[p].load(Ordering::Relaxed));
            // (a change written once; one the adapter would not take tried again with the next reports, three times
            // at most, as each try may hold the reports up for the write's 100 ms)
            if want != sent {
                tries += 1;
                if usb.write(&super::rumble_report(want)) || tries >= 3 {
                    (sent, tries) = (want, 0);
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::switch2::button as b;

    /// A report with `ports` (status, then eight bytes) in its four ports.
    fn report(ports: [[u8; 9]; PORTS]) -> Vec<u8> {
        let mut r = vec![REPORT_ID];
        for p in ports {
            r.extend_from_slice(&p);
        }
        r
    }
    /// A controller at rest: no button, the sticks at 128, the triggers at 30.
    const REST: [u8; 8] = [0, 0, 128, 128, 128, 128, 30, 30];
    fn port(status: u8, data: [u8; 8]) -> [u8; 9] {
        let mut p = [status; 9];
        p[1..].copy_from_slice(&data);
        p
    }

    #[test]
    fn a_report_is_four_ports_of_controllers_plugged_in_or_not() {
        let r = report([port(0x14, REST), [0; 9], port(0x20, REST), port(0x10, REST)]);
        assert_eq!(r.len(), REPORT_LEN);
        let s = slots(&r).unwrap();
        assert_eq!(s[0], Some(Slot { wireless: false, powered: true, data: REST }));
        assert!(s[0].unwrap().can_rumble());
        assert_eq!(s[1], None, "an empty port");
        assert!(s[2].unwrap().wireless && !s[2].unwrap().can_rumble(), "a WaveBird has no motor");
        assert!(!s[3].unwrap().can_rumble(), "a wired controller without the adapter's second plug");
        // (a port with only the power bit: nothing plugged in)
        assert_eq!(slots(&report([[0x04; 9], [0; 9], [0; 9], [0; 9]])).unwrap()[0], None);
        assert!(slots(&r[..REPORT_LEN - 1]).is_none(), "short");
        let mut other = r.clone();
        other[0] = 0x22;
        assert!(slots(&other).is_none(), "another report");
        assert!(slots(&[r.clone(), vec![0; 27]].concat()).is_some(), "a longer read");
    }

    #[test]
    fn the_buttons_keep_nintendos_names() {
        let mut r = Ranges::default();
        let press = |b0: u8, b1: u8, r: &mut Ranges| {
            let mut d = REST;
            (d[0], d[1]) = (b0, b1);
            state(r, &Slot { wireless: false, powered: true, data: d }).buttons
        };
        assert_eq!(press(0, 0, &mut r), [false; b::COUNT], "none at rest");
        for (b0, b1, want) in [
            (0x01, 0, b::EAST), // A: the game's A
            (0x02, 0, b::SOUTH),
            (0x04, 0, b::NORTH),
            (0x08, 0, b::WEST),
            (0x10, 0, b::LEFT),
            (0x20, 0, b::RIGHT),
            (0x40, 0, b::DOWN),
            (0x80, 0, b::UP),
            (0, 0x01, b::START),
            (0, 0x02, b::RSHOULDER), // Z: the game's R
        ] {
            let got = press(b0, b1, &mut r);
            assert!(got[want], "{b0:#x} {b1:#x}");
            assert_eq!(got.iter().filter(|&&on| on).count(), 1, "{b0:#x} {b1:#x}: only it");
        }
        // (the triggers' clicks at the end of their pull are no button: the pull is the axis)
        assert_eq!(press(0, 0x0c, &mut r), [false; b::COUNT]);
    }
    // (the virtual pad has every button a controller sets)
    const _: () = assert!(BUTTONS > b::RSHOULDER && BUTTONS > b::UP && BUTTONS > b::START && BUTTONS <= b::COUNT);

    #[test]
    fn the_sticks_and_triggers_are_sdls_axes() {
        let mut r = Ranges::default();
        let axes = |d: [u8; 8], r: &mut Ranges| state(r, &Slot { wireless: false, powered: true, data: d }).axes;
        let rest = axes(REST, &mut r);
        assert!(rest[..4].iter().all(|a| a.abs() <= 1), "the sticks at rest: {rest:?}");
        assert!(rest[4] < -32000 && rest[5] < -32000, "the triggers let go: {rest:?}");
        // (the stick up and right; the C-stick down and left; the triggers pulled all the way)
        let a = axes([0, 0, 216, 216, 40, 40, 216, 216], &mut r);
        assert_eq!(a, [32767, -32768, -32768, 32767, 32767, 32767], "full reach, y turned as SDL's up is negative");
        // (past the first reach: the range widens, as SDL's driver's)
        let a = axes([0, 0, 230, 128, 128, 128, 30, 30], &mut r);
        assert_eq!(a[0], 32767);
        let a = axes([0, 0, 216, 128, 128, 128, 30, 30], &mut r);
        assert!(a[0] < 32767 && a[0] > 27000, "216 no longer the end: {}", a[0]);
        assert_eq!(remap(9, 9, 9), 0, "no range");
    }

    #[test]
    fn the_rumble_report_turns_each_port_on_or_off() {
        assert_eq!(rumble_report([false; PORTS]), [0x11, 0, 0, 0, 0]);
        assert_eq!(rumble_report([true, false, false, true]), [0x11, 1, 0, 0, 1]);
    }

    #[test]
    fn the_driver_is_on_unless_the_switch_turns_it_off() {
        let sw = |v: &str| vec![("HOS_GAMECUBE".to_owned(), v.to_owned())];
        assert!(switched_on(&[]));
        assert!(switched_on(&sw("1")) && switched_on(&sw("what")));
        assert!(!switched_on(&sw("0")) && !switched_on(&sw("")) && !switched_on(&sw("off")));
        assert!(switched_on(&[("HOS_SWITCH2".to_owned(), "0".to_owned())]), "another driver's switch");
    }
}
