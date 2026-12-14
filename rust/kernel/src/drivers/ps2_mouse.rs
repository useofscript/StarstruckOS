//! PS/2 mouse packet decoder.
//!
//! This replaces `kernel/x86_64/mouse.c`. The C header `kernel/x86_64/mouse.h`
//! stays the ABI: the structures below mirror its layout exactly, and
//! `starstruck_mouse_init` and `starstruck_mouse_feed` are exported under the
//! same names, so `kernel.c` calls them unchanged from its IRQ12 handler.
//!
//! The decoder understands the standard three-byte packet:
//! - byte 0: flags (bit 3 always set, bits 0-2 buttons, bits 6-7 overflow)
//! - byte 1: X movement, a signed byte
//! - byte 2: Y movement, a signed byte where up is positive
//!
//! Y is negated so that the event uses screen coordinates (down is positive).

use core::ffi::c_int;
use core::mem::{offset_of, size_of};

pub const PACKET_SIZE: usize = 3;
pub const BUTTON_LEFT: u8 = 0x01;
pub const BUTTON_RIGHT: u8 = 0x02;
pub const BUTTON_MIDDLE: u8 = 0x04;

/// Bit 3 of the first byte is always set; it is how a lost byte is detected.
const FLAG_ALWAYS_ONE: u8 = 0x08;
/// X or Y overflow: the movement in the packet cannot be trusted.
const FLAG_OVERFLOW: u8 = 0xC0;
const FLAG_BUTTONS: u8 = 0x07;

/// One decoded movement or button change. Mirrors `struct starstruck_mouse_event`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct MouseEvent {
    pub delta_x: i16,
    pub delta_y: i16,
    pub buttons: u8,
    pub changed_buttons: u8,
}

/// Decoder state. Mirrors `struct starstruck_ps2_mouse`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Ps2Mouse {
    pub packet: [u8; PACKET_SIZE],
    pub packet_length: u8,
    pub buttons: u8,
    pub dropped_packets: u32,
}

const _: () = {
    assert!(size_of::<MouseEvent>() == 6);
    assert!(offset_of!(MouseEvent, buttons) == 4);
    assert!(size_of::<Ps2Mouse>() == 12);
    assert!(offset_of!(Ps2Mouse, packet_length) == 3);
    assert!(offset_of!(Ps2Mouse, buttons) == 4);
    assert!(offset_of!(Ps2Mouse, dropped_packets) == 8);
};

impl Ps2Mouse {
    pub const fn new() -> Self {
        Self {
            packet: [0; PACKET_SIZE],
            packet_length: 0,
            buttons: 0,
            dropped_packets: 0,
        }
    }

    /// Feeds one byte. Returns an event when a whole packet changed something.
    pub fn feed(&mut self, value: u8) -> Option<MouseEvent> {
        if self.packet_length == 0 {
            // Drop bytes until one looks like a packet start, to regain alignment.
            if value & FLAG_ALWAYS_ONE == 0 {
                return None;
            }
            self.packet[0] = value;
            self.packet_length = 1;
            return None;
        }

        // `packet_length` is 1 or 2 here for any state this decoder produced.
        // Index modulo the packet size so a corrupted state cannot write out
        // of bounds; it behaves the same as C for every valid state.
        self.packet[usize::from(self.packet_length) % PACKET_SIZE] = value;
        self.packet_length = self.packet_length.wrapping_add(1);
        if usize::from(self.packet_length) < PACKET_SIZE {
            return None;
        }

        self.packet_length = 0;
        let flags = self.packet[0];
        if flags & FLAG_OVERFLOW != 0 {
            self.dropped_packets = self.dropped_packets.wrapping_add(1);
            return None;
        }

        let delta_x = i16::from(self.packet[1] as i8);
        let delta_y = -i16::from(self.packet[2] as i8);
        let buttons = flags & FLAG_BUTTONS;
        let changed = buttons ^ self.buttons;
        if delta_x == 0 && delta_y == 0 && changed == 0 {
            return None;
        }

        self.buttons = buttons;
        Some(MouseEvent {
            delta_x,
            delta_y,
            buttons,
            changed_buttons: changed,
        })
    }
}

/// C ABI: resets the decoder. A null pointer is ignored.
///
/// # Safety
/// `mouse` must be null or point to writable memory for a `Ps2Mouse`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_mouse_init(mouse: *mut Ps2Mouse) {
    if mouse.is_null() {
        return;
    }
    // SAFETY: non-null and writable per the caller contract.
    unsafe { mouse.write(Ps2Mouse::new()) };
}

/// C ABI: feeds one byte; returns 1 and writes `event_out` when a packet
/// produced an event, otherwise 0 (also for null pointers).
///
/// # Safety
/// `mouse` must be null or a valid decoder; `event_out` must be null or
/// writable. Called from the IRQ12 handler, which is the only user.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_mouse_feed(
    mouse: *mut Ps2Mouse,
    value: u8,
    event_out: *mut MouseEvent,
) -> c_int {
    if mouse.is_null() || event_out.is_null() {
        return 0;
    }
    // SAFETY: both pointers are non-null and valid per the caller contract.
    match unsafe { (*mouse).feed(value) } {
        Some(event) => {
            unsafe { event_out.write(event) };
            1
        }
        None => 0,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn packet(mouse: &mut Ps2Mouse, flags: u8, x: u8, y: u8) -> Option<MouseEvent> {
        assert_eq!(mouse.feed(flags), None);
        assert_eq!(mouse.feed(x), None);
        mouse.feed(y)
    }

    #[test]
    fn decodes_movement_and_buttons() {
        let mut mouse = Ps2Mouse::new();
        assert_eq!(mouse.feed(0x01), None, "unsynchronized byte is ignored");

        let event = packet(&mut mouse, 0x09, 12, 7).unwrap();
        assert_eq!((event.delta_x, event.delta_y), (12, -7));
        assert_eq!(event.buttons, BUTTON_LEFT);
        assert_eq!(event.changed_buttons, BUTTON_LEFT);

        let event = packet(&mut mouse, 0x39, 0xFB, 0xFE).unwrap();
        assert_eq!((event.delta_x, event.delta_y), (-5, 2));
        assert_eq!(event.changed_buttons, 0);

        let event = packet(&mut mouse, 0x0A, 0, 0).unwrap();
        assert_eq!((event.delta_x, event.delta_y), (0, 0));
        assert_eq!(event.buttons, BUTTON_RIGHT);
        assert_eq!(event.changed_buttons, BUTTON_LEFT | BUTTON_RIGHT);
    }

    #[test]
    fn extremes_of_signed_bytes() {
        let mut mouse = Ps2Mouse::new();
        let event = packet(&mut mouse, 0x08, 0x80, 0x80).unwrap();
        assert_eq!((event.delta_x, event.delta_y), (-128, 128));
        let event = packet(&mut mouse, 0x08, 0x7F, 0x7F).unwrap();
        assert_eq!((event.delta_x, event.delta_y), (127, -127));
    }

    #[test]
    fn overflow_and_no_change_produce_nothing() {
        let mut mouse = Ps2Mouse::new();
        packet(&mut mouse, 0x0A, 0, 0).unwrap();
        assert_eq!(packet(&mut mouse, 0xC9, 100, 100), None);
        assert_eq!(packet(&mut mouse, 0x49, 1, 1), None);
        assert_eq!(packet(&mut mouse, 0x89, 1, 1), None);
        assert_eq!(mouse.dropped_packets, 3);
        assert_eq!(mouse.buttons, BUTTON_RIGHT);
        assert_eq!(packet(&mut mouse, 0x0A, 0, 0), None);
    }

    #[test]
    fn c_abi_rejects_null() {
        let mut mouse = Ps2Mouse::new();
        let mut event = MouseEvent::default();
        unsafe {
            starstruck_mouse_init(core::ptr::null_mut());
            assert_eq!(
                starstruck_mouse_feed(core::ptr::null_mut(), 0x08, &mut event),
                0
            );
            assert_eq!(
                starstruck_mouse_feed(&mut mouse, 0x08, core::ptr::null_mut()),
                0
            );
        }
        assert_eq!(
            mouse.packet_length, 0,
            "a null output pointer consumes nothing"
        );
    }
}
