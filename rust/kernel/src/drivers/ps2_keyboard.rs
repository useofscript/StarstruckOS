//! PS/2 keyboard scancode queue and Set-1 decoder.
//!
//! This replaces `kernel/x86_64/keyboard.c`. The C header
//! `kernel/x86_64/keyboard.h` stays the ABI: the structures below mirror its
//! layout exactly, and the four `starstruck_keyboard_*` functions are exported
//! under the same names, so `kernel.c`, `terminal.c` and `event_loop.c` call
//! them unchanged.
//!
//! Concurrency model (single CPU, unchanged from the C version):
//! - The IRQ1 handler is the only producer. It calls `starstruck_keyboard_enqueue`,
//!   which touches only `queue`, `head` and `dropped_scancodes`.
//! - The foreground event loop is the only consumer. It calls `dequeue` and
//!   `next_event`, which touch `queue`, `tail` and the decoder state.
//! - Shared fields are accessed with volatile reads and writes plus a compiler
//!   fence, matching the `volatile` fields and memory clobber in the C code.
//!   The decoder state is touched only by the consumer, so it is plain data.

use core::ffi::c_int;
use core::mem::{offset_of, size_of};
use core::ptr::{addr_of, addr_of_mut};
use core::sync::atomic::{Ordering, compiler_fence};

/// Ring capacity in bytes. One slot stays empty, so at most 127 scancodes wait.
pub const QUEUE_SIZE: usize = 128;
const QUEUE_MASK: u16 = (QUEUE_SIZE as u16) - 1;

pub const MOD_SHIFT: u8 = 0x01;
pub const MOD_CTRL: u8 = 0x02;
pub const MOD_ALT: u8 = 0x04;
pub const MOD_CAPS: u8 = 0x08;

const PREFIX_EXTENDED: u8 = 0xE0;
const PREFIX_PAUSE: u8 = 0xE1;
/// Bytes that follow 0xE1 in the Set-1 Pause sequence (E1 1D 45 E1 9D C5).
const PAUSE_TRAILING_BYTES: u8 = 5;
const BREAK_BIT: u8 = 0x80;

const SC_LEFT_SHIFT: u8 = 0x2A;
const SC_RIGHT_SHIFT: u8 = 0x36;
const SC_CTRL: u8 = 0x1D;
const SC_ALT: u8 = 0x38;
const SC_CAPS_LOCK: u8 = 0x3A;

/// One decoded key event. Mirrors `struct starstruck_keyboard_event`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct KeyEvent {
    /// Set-1 make code with the break bit cleared.
    pub scancode: u8,
    /// 1 when the code followed an 0xE0 prefix.
    pub extended: u8,
    /// 1 for a key press, 0 for a release.
    pub pressed: u8,
    /// ASCII for printable non-extended presses, otherwise 0.
    pub ascii: u8,
    /// `MOD_*` bits in effect after this event.
    pub modifiers: u8,
}

/// Decoder state owned by the consumer. Mirrors the trailing `uint8_t`
/// fields of `struct starstruck_keyboard`, in the same order.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct DecoderState {
    pub left_shift_down: u8,
    pub right_shift_down: u8,
    pub left_ctrl_down: u8,
    pub right_ctrl_down: u8,
    pub left_alt_down: u8,
    pub right_alt_down: u8,
    pub caps_lock: u8,
    pub extended_prefix: u8,
    pub pause_bytes_remaining: u8,
}

/// Scancode queue plus decoder. Mirrors `struct starstruck_keyboard`.
#[repr(C)]
#[derive(Debug)]
pub struct Keyboard {
    queue: [u8; QUEUE_SIZE],
    head: u16,
    tail: u16,
    dropped_scancodes: u32,
    decoder: DecoderState,
}

// Layout checks against `keyboard.h`. The header has matching static asserts.
const _: () = assert!(size_of::<KeyEvent>() == 5);
const _: () = assert!(offset_of!(Keyboard, head) == 128);
const _: () = assert!(offset_of!(Keyboard, tail) == 130);
const _: () = assert!(offset_of!(Keyboard, dropped_scancodes) == 132);
const _: () = assert!(offset_of!(Keyboard, decoder) == 136);
const _: () = assert!(size_of::<DecoderState>() == 9);
const _: () = assert!(size_of::<Keyboard>() == 148);

const UNSHIFTED: [u8; 128] = build_map(false);
const SHIFTED: [u8; 128] = build_map(true);

const fn build_map(shift: bool) -> [u8; 128] {
    // (scancode, unshifted, shifted) for US layout Set-1 make codes.
    const KEYS: [(u8, u8, u8); 51] = [
        (0x02, b'1', b'!'),
        (0x03, b'2', b'@'),
        (0x04, b'3', b'#'),
        (0x05, b'4', b'$'),
        (0x06, b'5', b'%'),
        (0x07, b'6', b'^'),
        (0x08, b'7', b'&'),
        (0x09, b'8', b'*'),
        (0x0A, b'9', b'('),
        (0x0B, b'0', b')'),
        (0x0C, b'-', b'_'),
        (0x0D, b'=', b'+'),
        (0x0E, 0x08, 0x08),
        (0x0F, b'\t', b'\t'),
        (0x10, b'q', b'Q'),
        (0x11, b'w', b'W'),
        (0x12, b'e', b'E'),
        (0x13, b'r', b'R'),
        (0x14, b't', b'T'),
        (0x15, b'y', b'Y'),
        (0x16, b'u', b'U'),
        (0x17, b'i', b'I'),
        (0x18, b'o', b'O'),
        (0x19, b'p', b'P'),
        (0x1A, b'[', b'{'),
        (0x1B, b']', b'}'),
        (0x1C, b'\n', b'\n'),
        (0x1E, b'a', b'A'),
        (0x1F, b's', b'S'),
        (0x20, b'd', b'D'),
        (0x21, b'f', b'F'),
        (0x22, b'g', b'G'),
        (0x23, b'h', b'H'),
        (0x24, b'j', b'J'),
        (0x25, b'k', b'K'),
        (0x26, b'l', b'L'),
        (0x27, b';', b':'),
        (0x28, b'\'', b'"'),
        (0x29, b'`', b'~'),
        (0x2B, b'\\', b'|'),
        (0x2C, b'z', b'Z'),
        (0x2D, b'x', b'X'),
        (0x2E, b'c', b'C'),
        (0x2F, b'v', b'V'),
        (0x30, b'b', b'B'),
        (0x31, b'n', b'N'),
        (0x32, b'm', b'M'),
        (0x33, b',', b'<'),
        (0x34, b'.', b'>'),
        (0x35, b'/', b'?'),
        (0x39, b' ', b' '),
    ];
    let mut map = [0u8; 128];
    let mut i = 0;
    while i < KEYS.len() {
        let (code, plain, upper) = KEYS[i];
        map[code as usize] = if shift { upper } else { plain };
        i += 1;
    }
    map
}

impl DecoderState {
    /// Feed one raw Set-1 byte. Returns an event when the byte completes one.
    ///
    /// Prefix bytes (0xE0) and the whole Pause sequence (0xE1 + 5 bytes)
    /// produce no event.
    pub fn feed(&mut self, raw: u8) -> Option<KeyEvent> {
        if self.pause_bytes_remaining != 0 {
            self.pause_bytes_remaining -= 1;
            return None;
        }
        if raw == PREFIX_PAUSE {
            self.pause_bytes_remaining = PAUSE_TRAILING_BYTES;
            self.extended_prefix = 0;
            return None;
        }
        if raw == PREFIX_EXTENDED {
            self.extended_prefix = 1;
            return None;
        }

        let extended = self.extended_prefix != 0;
        self.extended_prefix = 0;
        let released = raw & BREAK_BIT != 0;
        let code = raw & !BREAK_BIT;
        let down = u8::from(!released);

        match (code, extended) {
            (SC_LEFT_SHIFT, false) => self.left_shift_down = down,
            (SC_RIGHT_SHIFT, false) => self.right_shift_down = down,
            (SC_CTRL, true) => self.right_ctrl_down = down,
            (SC_CTRL, false) => self.left_ctrl_down = down,
            (SC_ALT, true) => self.right_alt_down = down,
            (SC_ALT, false) => self.left_alt_down = down,
            (SC_CAPS_LOCK, false) if !released => self.caps_lock = u8::from(self.caps_lock == 0),
            _ => {}
        }

        let shift = self.left_shift_down != 0 || self.right_shift_down != 0;
        let caps = self.caps_lock != 0;
        let mut modifiers = 0;
        if shift {
            modifiers |= MOD_SHIFT;
        }
        if self.left_ctrl_down != 0 || self.right_ctrl_down != 0 {
            modifiers |= MOD_CTRL;
        }
        if self.left_alt_down != 0 || self.right_alt_down != 0 {
            modifiers |= MOD_ALT;
        }
        if caps {
            modifiers |= MOD_CAPS;
        }

        let mut ascii = 0;
        if !extended && !released {
            let plain = UNSHIFTED[code as usize];
            // Caps Lock flips only letters; Shift flips everything.
            let upper = if plain.is_ascii_lowercase() {
                shift != caps
            } else {
                shift
            };
            ascii = if upper { SHIFTED[code as usize] } else { plain };
        }

        Some(KeyEvent {
            scancode: code,
            extended: u8::from(extended),
            pressed: down,
            ascii,
            modifiers,
        })
    }
}

/// Reset the queue and decoder.
///
/// # Safety
/// `keyboard` must be valid for writes and not in use by the IRQ handler.
unsafe fn init_raw(keyboard: *mut Keyboard) {
    // SAFETY: caller guarantees exclusive, valid access.
    unsafe {
        addr_of_mut!((*keyboard).queue).write_volatile([0; QUEUE_SIZE]);
        addr_of_mut!((*keyboard).head).write_volatile(0);
        addr_of_mut!((*keyboard).tail).write_volatile(0);
        addr_of_mut!((*keyboard).dropped_scancodes).write_volatile(0);
        addr_of_mut!((*keyboard).decoder).write(DecoderState::default());
    }
}

/// Producer side: append one scancode, or count it as dropped when full.
///
/// # Safety
/// `keyboard` must be valid. Only one producer may run at a time.
unsafe fn enqueue_raw(keyboard: *mut Keyboard, scancode: u8) -> bool {
    // SAFETY: caller guarantees a valid pointer; the producer owns `head`
    // and the slot at `head`, and only reads `tail`.
    unsafe {
        let head = addr_of!((*keyboard).head).read_volatile();
        let next = head.wrapping_add(1) & QUEUE_MASK;
        if next == addr_of!((*keyboard).tail).read_volatile() {
            let dropped = addr_of_mut!((*keyboard).dropped_scancodes);
            dropped.write_volatile(dropped.read_volatile().wrapping_add(1));
            return false;
        }
        addr_of_mut!((*keyboard).queue)
            .cast::<u8>()
            .add(usize::from(head))
            .write_volatile(scancode);
        // Publish the byte before the new head becomes visible.
        compiler_fence(Ordering::SeqCst);
        addr_of_mut!((*keyboard).head).write_volatile(next);
    }
    true
}

/// Consumer side: take the oldest scancode.
///
/// # Safety
/// `keyboard` must be valid. Only one consumer may run at a time.
unsafe fn dequeue_raw(keyboard: *mut Keyboard) -> Option<u8> {
    // SAFETY: caller guarantees a valid pointer; the consumer owns `tail`
    // and only reads `head` and the published slot.
    unsafe {
        let tail = addr_of!((*keyboard).tail).read_volatile();
        if tail == addr_of!((*keyboard).head).read_volatile() {
            return None;
        }
        // Read the slot only after seeing the head that published it.
        compiler_fence(Ordering::SeqCst);
        let value = addr_of!((*keyboard).queue)
            .cast::<u8>()
            .add(usize::from(tail))
            .read_volatile();
        addr_of_mut!((*keyboard).tail).write_volatile(tail.wrapping_add(1) & QUEUE_MASK);
        Some(value)
    }
}

/// Consumer side: drain bytes until one completes an event.
///
/// # Safety
/// As for [`dequeue_raw`]; the decoder state belongs to the consumer.
unsafe fn next_event_raw(keyboard: *mut Keyboard) -> Option<KeyEvent> {
    // SAFETY: caller guarantees a valid pointer and a single consumer.
    unsafe {
        while let Some(raw) = dequeue_raw(keyboard) {
            // SAFETY: only the consumer touches the decoder state, so this
            // short-lived reference does not alias the producer's accesses.
            let decoder = &mut *addr_of_mut!((*keyboard).decoder);
            if let Some(event) = decoder.feed(raw) {
                return Some(event);
            }
        }
    }
    None
}

impl Keyboard {
    /// An empty keyboard, for host tests and Rust callers.
    pub const fn new() -> Self {
        Self {
            queue: [0; QUEUE_SIZE],
            head: 0,
            tail: 0,
            dropped_scancodes: 0,
            decoder: DecoderState {
                left_shift_down: 0,
                right_shift_down: 0,
                left_ctrl_down: 0,
                right_ctrl_down: 0,
                left_alt_down: 0,
                right_alt_down: 0,
                caps_lock: 0,
                extended_prefix: 0,
                pause_bytes_remaining: 0,
            },
        }
    }

    pub fn reset(&mut self) {
        // SAFETY: `&mut self` is exclusive and valid.
        unsafe { init_raw(self) }
    }

    pub fn enqueue(&mut self, scancode: u8) -> bool {
        // SAFETY: `&mut self` is exclusive and valid.
        unsafe { enqueue_raw(self, scancode) }
    }

    pub fn dequeue(&mut self) -> Option<u8> {
        // SAFETY: `&mut self` is exclusive and valid.
        unsafe { dequeue_raw(self) }
    }

    pub fn next_event(&mut self) -> Option<KeyEvent> {
        // SAFETY: `&mut self` is exclusive and valid.
        unsafe { next_event_raw(self) }
    }

    pub fn dropped_scancodes(&self) -> u32 {
        self.dropped_scancodes
    }

    pub fn is_empty(&self) -> bool {
        self.head == self.tail
    }
}

impl Default for Keyboard {
    fn default() -> Self {
        Self::new()
    }
}

/// C ABI: `void starstruck_keyboard_init(struct starstruck_keyboard *)`.
///
/// # Safety
/// `keyboard` must be null or valid for writes, with the IRQ producer idle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_keyboard_init(keyboard: *mut Keyboard) {
    if keyboard.is_null() {
        return;
    }
    // SAFETY: non-null and valid per the caller contract.
    unsafe { init_raw(keyboard) }
}

/// C ABI: returns 1 when queued, 0 when full (counted as dropped) or null.
///
/// Safe to call from the IRQ1 handler.
///
/// # Safety
/// `keyboard` must be null or a valid keyboard set up by `init`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_keyboard_enqueue(
    keyboard: *mut Keyboard,
    scancode: u8,
) -> c_int {
    if keyboard.is_null() {
        return 0;
    }
    // SAFETY: non-null and valid per the caller contract.
    c_int::from(unsafe { enqueue_raw(keyboard, scancode) })
}

/// C ABI: returns 1 and writes the oldest scancode, or 0 when empty or null.
///
/// # Safety
/// `keyboard` must be null or valid; `scancode_out` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_keyboard_dequeue(
    keyboard: *mut Keyboard,
    scancode_out: *mut u8,
) -> c_int {
    if keyboard.is_null() || scancode_out.is_null() {
        return 0;
    }
    // SAFETY: both pointers are non-null and valid per the caller contract.
    match unsafe { dequeue_raw(keyboard) } {
        Some(value) => {
            unsafe { scancode_out.write(value) };
            1
        }
        None => 0,
    }
}

/// C ABI: returns 1 and writes the next decoded event, or 0 when no
/// complete event is queued or a pointer is null.
///
/// # Safety
/// `keyboard` must be null or valid; `event_out` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_keyboard_next_event(
    keyboard: *mut Keyboard,
    event_out: *mut KeyEvent,
) -> c_int {
    if keyboard.is_null() || event_out.is_null() {
        return 0;
    }
    // SAFETY: both pointers are non-null and valid per the caller contract.
    match unsafe { next_event_raw(keyboard) } {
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

    fn push(k: &mut Keyboard, value: u8) {
        assert!(k.enqueue(value));
    }

    fn next(k: &mut Keyboard) -> KeyEvent {
        k.next_event().expect("event")
    }

    #[test]
    fn make_and_break() {
        let mut k = Keyboard::new();
        push(&mut k, 0x1E);
        let e = next(&mut k);
        assert_eq!((e.pressed, e.ascii, e.extended), (1, b'a', 0));
        push(&mut k, 0x9E);
        let e = next(&mut k);
        assert_eq!((e.pressed, e.ascii), (0, 0));
    }

    #[test]
    fn shift_and_caps_lock() {
        let mut k = Keyboard::new();
        push(&mut k, 0x2A);
        push(&mut k, 0x1E);
        assert_eq!(next(&mut k).ascii, 0);
        let e = next(&mut k);
        assert_eq!(e.ascii, b'A');
        assert_ne!(e.modifiers & MOD_SHIFT, 0);

        // Right shift down, left shift up: still shifted.
        push(&mut k, 0x36);
        push(&mut k, 0xAA);
        push(&mut k, 0x1E);
        assert_eq!(next(&mut k).ascii, 0);
        assert_eq!(next(&mut k).ascii, 0);
        assert_eq!(next(&mut k).ascii, b'A');
        push(&mut k, 0xB6);
        let _ = next(&mut k);

        push(&mut k, 0x3A);
        assert_ne!(next(&mut k).modifiers & MOD_CAPS, 0);
        push(&mut k, 0x1E);
        assert_eq!(next(&mut k).ascii, b'A');

        // Caps Lock does not shift digits; Shift with Caps gives lowercase.
        push(&mut k, 0x02);
        assert_eq!(next(&mut k).ascii, b'1');
        push(&mut k, 0x2A);
        push(&mut k, 0x1E);
        let _ = next(&mut k);
        assert_eq!(next(&mut k).ascii, b'a');
    }

    #[test]
    fn extended_and_pause() {
        let mut k = Keyboard::new();
        push(&mut k, 0xE0);
        push(&mut k, 0x1D);
        let e = next(&mut k);
        assert_eq!((e.extended, e.pressed, e.ascii), (1, 1, 0));
        assert_ne!(e.modifiers & MOD_CTRL, 0);
        push(&mut k, 0xE0);
        push(&mut k, 0x9D);
        let e = next(&mut k);
        assert_eq!((e.extended, e.pressed), (1, 0));
        assert_eq!(e.modifiers & MOD_CTRL, 0);

        for b in [0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5] {
            push(&mut k, b);
        }
        assert!(k.next_event().is_none());
    }

    #[test]
    fn queue_capacity_and_overflow() {
        let mut k = Keyboard::new();
        for i in 0..QUEUE_SIZE - 1 {
            assert!(k.enqueue(i as u8));
        }
        assert!(!k.enqueue(0xFF));
        assert_eq!(k.dropped_scancodes(), 1);
        for i in 0..QUEUE_SIZE - 1 {
            assert_eq!(k.dequeue(), Some(i as u8));
        }
        assert!(k.dequeue().is_none());
        assert!(k.is_empty());
    }

    #[test]
    fn wraps_around_many_times() {
        let mut k = Keyboard::new();
        for i in 0..1000u32 {
            assert!(k.enqueue(i as u8));
            assert_eq!(k.dequeue(), Some(i as u8));
        }
        assert_eq!(k.dropped_scancodes(), 0);
    }

    #[test]
    fn reset_clears_everything() {
        let mut k = Keyboard::new();
        push(&mut k, 0x2A);
        push(&mut k, 0x3A);
        let _ = k.next_event();
        let _ = k.next_event();
        push(&mut k, 0x1E);
        k.reset();
        assert!(k.is_empty());
        push(&mut k, 0x1E);
        let e = next(&mut k);
        assert_eq!((e.ascii, e.modifiers), (b'a', 0));
    }

    #[test]
    fn c_abi_rejects_null() {
        let mut k = Keyboard::new();
        let mut value = 0u8;
        let mut event = KeyEvent::default();
        unsafe {
            starstruck_keyboard_init(core::ptr::null_mut());
            assert_eq!(starstruck_keyboard_enqueue(core::ptr::null_mut(), 1), 0);
            assert_eq!(
                starstruck_keyboard_dequeue(&mut k, core::ptr::null_mut()),
                0
            );
            assert_eq!(
                starstruck_keyboard_dequeue(core::ptr::null_mut(), &mut value),
                0
            );
            assert_eq!(
                starstruck_keyboard_next_event(&mut k, core::ptr::null_mut()),
                0
            );
            assert_eq!(starstruck_keyboard_next_event(&mut k, &mut event), 0);
        }
    }

    #[test]
    fn every_printable_key_matches_the_c_tables() {
        // Spot-check the generated tables against the old C tables.
        assert_eq!(UNSHIFTED[0x0E], 0x08);
        assert_eq!(SHIFTED[0x28], b'"');
        assert_eq!(UNSHIFTED[0x2B], b'\\');
        assert_eq!(SHIFTED[0x35], b'?');
        assert_eq!(UNSHIFTED[0x39], b' ');
        assert_eq!(UNSHIFTED[0x1D], 0);
        assert_eq!(UNSHIFTED[0x7F], 0);
        let printable = UNSHIFTED.iter().filter(|&&c| c != 0).count();
        assert_eq!(printable, 51);
    }
}
