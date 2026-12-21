//! HID boot protocol: USB keyboard and mouse reports turned into what the
//! PS/2 drivers produce.
//!
//! Step 3 of `docs/architecture/usb.md`. A boot keyboard sends 8 bytes
//! (modifier bits, a reserved byte, up to six keys held down); comparing each
//! report with the last gives key presses and releases, which become Set-1
//! scancodes for the same queue the PS/2 keyboard fills. A boot mouse sends
//! buttons and two movement bytes, which become the same `MouseEvent` the
//! PS/2 mouse produces. The desktop cannot tell them apart.
//!
//! Pure functions and small state only: no hardware, no heap.

use crate::drivers::ps2_mouse::MouseEvent;

/// Bytes in a boot keyboard report.
pub const KEYBOARD_REPORT_BYTES: usize = 8;
const ERROR_ROLL_OVER: u8 = 0x01;
const PREFIX_EXTENDED: u8 = 0xE0;
const RELEASED: u8 = 0x80;
/// Set-1 Pause: sent whole on press, nothing on release.
const PAUSE_SEQUENCE: [u8; 6] = [0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5];
const USAGE_PAUSE: u8 = 0x48;

/// Set-1 make codes for HID keyboard usages 0x04 to 0x67. 0 means no key;
/// a value with bit 8 set needs the 0xE0 prefix.
const USAGE_TO_SET1: [u16; 0x64] = [
    // 0x04: a to z
    0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19,
    0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C, // 0x1E: 1 to 0
    0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
    // 0x28: Enter, Escape, Backspace, Tab, Space, - = [ ] \ (non-US #) ; ' ` , . /
    0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B, 0x27, 0x28, 0x29, 0x33, 0x34,
    0x35, // 0x39: Caps Lock
    0x3A, // 0x3A: F1 to F12
    0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58,
    // 0x46: Print Screen, Scroll Lock, Pause (special), Insert, Home, Page Up
    0x137, 0x46, 0x000, 0x152, 0x147, 0x149,
    // 0x4C: Delete, End, Page Down, Right, Left, Down, Up
    0x153, 0x14F, 0x151, 0x14D, 0x14B, 0x150, 0x148,
    // 0x53: Num Lock, keypad / * - + Enter
    0x45, 0x135, 0x37, 0x4A, 0x4E, 0x11C, // 0x59: keypad 1 to 9, 0, .
    0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53,
    // 0x64: non-US \, Application (menu), Power, keypad =
    0x56, 0x15D, 0x15E, 0x59,
];

/// Set-1 codes for the eight modifier bits: left Ctrl, Shift, Alt, GUI,
/// then right Ctrl, Shift, Alt, GUI.
const MODIFIER_TO_SET1: [u16; 8] = [0x1D, 0x2A, 0x38, 0x15B, 0x11D, 0x36, 0x138, 0x15C];

/// The Set-1 code for a keyboard usage (bit 8: needs 0xE0), or None.
pub fn set1_code(usage: u8) -> Option<u16> {
    let index = usize::from(usage.checked_sub(0x04)?);
    USAGE_TO_SET1.get(index).copied().filter(|&code| code != 0)
}

fn emit_code(code: u16, pressed: bool, out: &mut impl FnMut(u8)) {
    if code & 0x100 != 0 {
        out(PREFIX_EXTENDED);
    }
    let byte = code as u8;
    out(if pressed { byte } else { byte | RELEASED });
}

/// The last report from one keyboard.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct KeyboardState {
    previous: [u8; KEYBOARD_REPORT_BYTES],
}

impl KeyboardState {
    /// Compares `report` with the last one and sends the scancode bytes for
    /// every change to `out`: modifiers first, then releases, then presses.
    /// Returns how many keys changed. Reports too short to hold a key, and
    /// "too many keys held" reports, change nothing.
    pub fn report(&mut self, report: &[u8], mut out: impl FnMut(u8)) -> u32 {
        if report.len() < 3 {
            return 0;
        }
        let mut current = [0u8; KEYBOARD_REPORT_BYTES];
        let length = report.len().min(KEYBOARD_REPORT_BYTES);
        current[..length].copy_from_slice(&report[..length]);
        if current[2..].contains(&ERROR_ROLL_OVER) {
            return 0;
        }
        let mut changes = 0;
        let changed_modifiers = current[0] ^ self.previous[0];
        for (bit, &code) in MODIFIER_TO_SET1.iter().enumerate() {
            if changed_modifiers & (1 << bit) != 0 {
                emit_code(code, current[0] & (1 << bit) != 0, &mut out);
                changes += 1;
            }
        }
        for &usage in &self.previous[2..] {
            if usage != 0
                && !current[2..].contains(&usage)
                && let Some(code) = set1_code(usage)
            {
                emit_code(code, false, &mut out);
                changes += 1;
            }
        }
        for &usage in &current[2..] {
            if usage != 0 && !self.previous[2..].contains(&usage) {
                if usage == USAGE_PAUSE {
                    PAUSE_SEQUENCE.iter().for_each(|&byte| out(byte));
                    changes += 1;
                } else if let Some(code) = set1_code(usage) {
                    emit_code(code, true, &mut out);
                    changes += 1;
                }
            }
        }
        self.previous = current;
        changes
    }
}

/// Turns a boot mouse report into a mouse event. `buttons` holds the last
/// report's buttons. None when nothing moved and no button changed.
pub fn mouse_report(buttons: &mut u8, report: &[u8]) -> Option<MouseEvent> {
    if report.len() < 3 {
        return None;
    }
    let now = report[0] & 0x07;
    let changed = now ^ *buttons;
    // USB and the pointer queue both count y downwards.
    let delta_x = i16::from(report[1] as i8);
    let delta_y = i16::from(report[2] as i8);
    *buttons = now;
    if delta_x == 0 && delta_y == 0 && changed == 0 {
        return None;
    }
    Some(MouseEvent {
        delta_x,
        delta_y,
        buttons: now,
        changed_buttons: changed,
    })
}

#[cfg(test)]
mod tests {
    extern crate std;

    use std::vec::Vec;

    use super::*;
    use crate::drivers::ps2_keyboard::Keyboard;

    fn feed(state: &mut KeyboardState, report: [u8; 8]) -> Vec<u8> {
        let mut bytes = Vec::new();
        state.report(&report, |b| bytes.push(b));
        bytes
    }

    #[test]
    fn letters_press_and_release() {
        let mut state = KeyboardState::default();
        assert_eq!(feed(&mut state, [0, 0, 0x04, 0, 0, 0, 0, 0]), [0x1E]);
        // Held: the same report again changes nothing.
        assert_eq!(feed(&mut state, [0, 0, 0x04, 0, 0, 0, 0, 0]), []);
        // Second key while the first is held, in another slot.
        assert_eq!(feed(&mut state, [0, 0, 0x04, 0x05, 0, 0, 0, 0]), [0x30]);
        // First released, second still held (it moved to slot 0).
        assert_eq!(feed(&mut state, [0, 0, 0x05, 0, 0, 0, 0, 0]), [0x9E]);
        assert_eq!(feed(&mut state, [0; 8]), [0xB0]);
    }

    #[test]
    fn modifiers_and_extended_keys() {
        let mut state = KeyboardState::default();
        // Left Shift + a.
        assert_eq!(
            feed(&mut state, [0x02, 0, 0x04, 0, 0, 0, 0, 0]),
            [0x2A, 0x1E]
        );
        assert_eq!(feed(&mut state, [0, 0, 0, 0, 0, 0, 0, 0]), [0xAA, 0x9E]);
        // Right Ctrl and right Alt need 0xE0.
        assert_eq!(
            feed(&mut state, [0x50, 0, 0, 0, 0, 0, 0, 0]),
            [0xE0, 0x1D, 0xE0, 0x38]
        );
        assert_eq!(feed(&mut state, [0; 8]), [0xE0, 0x9D, 0xE0, 0xB8]);
        // Arrow keys, Delete and keypad Enter.
        assert_eq!(
            feed(&mut state, [0, 0, 0x52, 0x4C, 0x58, 0, 0, 0]),
            [0xE0, 0x48, 0xE0, 0x53, 0xE0, 0x1C]
        );
        assert_eq!(
            feed(&mut state, [0; 8]),
            [0xE0, 0xC8, 0xE0, 0xD3, 0xE0, 0x9C]
        );
    }

    #[test]
    fn pause_and_unknown_keys() {
        let mut state = KeyboardState::default();
        assert_eq!(
            feed(&mut state, [0, 0, 0x48, 0, 0, 0, 0, 0]),
            PAUSE_SEQUENCE
        );
        assert_eq!(feed(&mut state, [0; 8]), []);
        // Usages with no Set-1 key (F13, media keys) are skipped.
        assert_eq!(feed(&mut state, [0, 0, 0x68, 0x80, 0x03, 0, 0, 0]), []);
        assert_eq!(set1_code(0x00), None);
        assert_eq!(set1_code(0x67), Some(0x59));
        assert_eq!(set1_code(0x68), None);
    }

    #[test]
    fn too_many_keys_and_short_reports_change_nothing() {
        let mut state = KeyboardState::default();
        feed(&mut state, [0, 0, 0x04, 0, 0, 0, 0, 0]);
        assert_eq!(feed(&mut state, [0x02, 0, 1, 1, 1, 1, 1, 1]), []);
        let mut bytes = Vec::new();
        assert_eq!(state.report(&[0, 0], |b| bytes.push(b)), 0);
        // Still held from before: releasing it is reported.
        assert_eq!(feed(&mut state, [0; 8]), [0x9E]);
        // A short but valid report (3 bytes: one key).
        assert_eq!(state.report(&[0, 0, 0x2C], |b| bytes.push(b)), 1);
        assert_eq!(bytes, [0x39]);
    }

    #[test]
    fn every_mapped_usage_decodes_back_through_the_ps2_decoder() {
        // Each code sent through the real Set-1 decoder comes out as one
        // press and one release of the same key.
        for usage in 0x04..=0x67u8 {
            if usage == USAGE_PAUSE {
                continue;
            }
            let Some(code) = set1_code(usage) else {
                continue;
            };
            let mut keyboard = Keyboard::new();
            let mut state = KeyboardState::default();
            feed(&mut state, [0, 0, usage, 0, 0, 0, 0, 0])
                .into_iter()
                .for_each(|b| assert!(keyboard.enqueue(b)));
            feed(&mut state, [0; 8])
                .into_iter()
                .for_each(|b| assert!(keyboard.enqueue(b)));
            let press = keyboard.next_event().expect("press");
            let release = keyboard.next_event().expect("release");
            assert_eq!(press.scancode, code as u8, "usage {usage:#x}");
            assert_eq!(press.extended, u8::from(code & 0x100 != 0));
            assert_eq!((press.pressed, release.pressed), (1, 0));
            assert!(keyboard.next_event().is_none());
        }
    }

    #[test]
    fn mouse_moves_and_buttons() {
        let mut buttons = 0;
        let event = mouse_report(&mut buttons, &[0x01, 10, 0xFB, 0]).unwrap();
        assert_eq!((event.delta_x, event.delta_y), (10, -5));
        assert_eq!((event.buttons, event.changed_buttons), (1, 1));
        let event = mouse_report(&mut buttons, &[0x01, 0x80, 127]).unwrap();
        assert_eq!((event.delta_x, event.delta_y), (-128, 127));
        assert_eq!(event.changed_buttons, 0);
        assert_eq!(mouse_report(&mut buttons, &[0x01, 0, 0, 0]), None);
        let event = mouse_report(&mut buttons, &[0x06, 0, 0, 0]).unwrap();
        assert_eq!((event.buttons, event.changed_buttons), (6, 7));
        // Extra buttons (4 and 5) are not boot buttons.
        assert_eq!(mouse_report(&mut buttons, &[0x1E, 0, 0, 0]), None);
        assert_eq!(mouse_report(&mut buttons, &[0, 1]), None);
    }
}
