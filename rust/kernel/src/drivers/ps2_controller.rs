//! i8042 PS/2 controller setup: bounded polling, keyboard and mouse probing,
//! and per-port IRQ enables.
//!
//! This replaces `kernel/x86_64/ps2.c` and `kernel/x86_64/ps2_mouse.c`. The
//! headers `ps2.h` and `ps2_mouse.h` stay the C ABI. Port I/O is reached
//! through the caller's `struct starstruck_ps2_io` callbacks, so this module
//! does no direct hardware access and the logic is host-testable.
//!
//! Every wait is bounded by [`POLL_LIMIT`] status reads, and every device
//! command allows at most three attempts (one try plus two RESENDs). A
//! missing or silent controller makes the call fail instead of hanging.

use core::ffi::{c_int, c_void};
use core::mem::size_of;

/// Maximum status reads in one wait. Mirrors `STARSTRUCK_PS2_POLL_LIMIT`.
pub const POLL_LIMIT: u32 = 100_000;
pub const ACK: u8 = 0xFA;
pub const RESEND: u8 = 0xFE;

const STATUS_OUTPUT_FULL: u8 = 0x01;
const STATUS_INPUT_FULL: u8 = 0x02;

const CMD_READ_CONFIG: u8 = 0x20;
const CMD_WRITE_CONFIG: u8 = 0x60;
const CMD_DISABLE_AUX: u8 = 0xA7;
const CMD_ENABLE_AUX: u8 = 0xA8;
const CMD_TEST_AUX: u8 = 0xA9;
const CMD_SELF_TEST: u8 = 0xAA;
const CMD_TEST_KEYBOARD_PORT: u8 = 0xAB;
const CMD_DISABLE_KEYBOARD_PORT: u8 = 0xAD;
const CMD_ENABLE_KEYBOARD_PORT: u8 = 0xAE;
const CMD_WRITE_AUX: u8 = 0xD4;

const SELF_TEST_OK: u8 = 0x55;
const PORT_TEST_OK: u8 = 0x00;

const DEV_SET_SCANCODE_SET: u8 = 0xF0;
const DEV_IDENTIFY: u8 = 0xF2;
const DEV_ENABLE_SCANNING: u8 = 0xF4;
const DEV_DISABLE_SCANNING: u8 = 0xF5;
const DEV_SET_DEFAULTS: u8 = 0xF6;

const CONFIG_KEYBOARD_IRQ: u8 = 0x01;
const CONFIG_MOUSE_IRQ: u8 = 0x02;
const CONFIG_KEYBOARD_CLOCK_OFF: u8 = 0x10;
const CONFIG_MOUSE_CLOCK_OFF: u8 = 0x20;
const CONFIG_TRANSLATION: u8 = 0x40;

/// Most stale bytes drained before the controller self-test.
const DRAIN_LIMIT: u32 = 16;
const COMMAND_ATTEMPTS: u32 = 3;
/// Device ID of a standard three-button, three-byte-packet mouse.
const STANDARD_MOUSE_ID: u8 = 0x00;

/// Raw controller access. Each method returns `None`/`false` on I/O failure.
pub trait Ps2Io {
    fn read_status(&mut self) -> Option<u8>;
    fn read_data(&mut self) -> Option<u8>;
    fn write_command(&mut self, value: u8) -> bool;
    fn write_data(&mut self, value: u8) -> bool;
}

/// Mirrors `struct starstruck_ps2_controller`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct Ps2Controller {
    pub configuration: u8,
    pub initialized: u8,
}

/// Mirrors `struct starstruck_ps2_mouse_controller`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct Ps2MouseController {
    pub configuration: u8,
    pub device_id: u8,
    pub initialized: u8,
}

type ReadFn = unsafe extern "C" fn(*mut c_void, *mut u8) -> c_int;
type WriteFn = unsafe extern "C" fn(*mut c_void, u8) -> c_int;

/// Mirrors `struct starstruck_ps2_io`: a context pointer and four callbacks.
#[repr(C)]
pub struct Ps2IoCallbacks {
    pub context: *mut c_void,
    pub read_status: Option<ReadFn>,
    pub read_data: Option<ReadFn>,
    pub write_command: Option<WriteFn>,
    pub write_data: Option<WriteFn>,
}

const _: () = assert!(size_of::<Ps2Controller>() == 2);
const _: () = assert!(size_of::<Ps2MouseController>() == 3);
const _: () = assert!(size_of::<Ps2IoCallbacks>() == 5 * size_of::<usize>());

/// Wait until the controller input buffer is empty (safe to write).
pub fn wait_input_empty(io: &mut impl Ps2Io) -> bool {
    for _ in 0..POLL_LIMIT {
        match io.read_status() {
            None => return false,
            Some(status) if status & STATUS_INPUT_FULL == 0 => return true,
            Some(_) => {}
        }
    }
    false
}

/// Wait until the controller output buffer holds a byte (safe to read).
pub fn wait_output_full(io: &mut impl Ps2Io) -> bool {
    for _ in 0..POLL_LIMIT {
        match io.read_status() {
            None => return false,
            Some(status) if status & STATUS_OUTPUT_FULL != 0 => return true,
            Some(_) => {}
        }
    }
    false
}

fn command(io: &mut impl Ps2Io, value: u8) -> bool {
    wait_input_empty(io) && io.write_command(value)
}

fn write_data(io: &mut impl Ps2Io, value: u8) -> bool {
    wait_input_empty(io) && io.write_data(value)
}

fn read_data(io: &mut impl Ps2Io) -> Option<u8> {
    if wait_output_full(io) {
        io.read_data()
    } else {
        None
    }
}

/// Send one byte to a device and wait for ACK, retrying on RESEND.
fn device_command(io: &mut impl Ps2Io, value: u8, aux: bool) -> bool {
    for _ in 0..COMMAND_ATTEMPTS {
        if aux && !command(io, CMD_WRITE_AUX) {
            return false;
        }
        if !write_data(io, value) {
            return false;
        }
        match read_data(io) {
            Some(ACK) => return true,
            Some(RESEND) => {}
            _ => return false,
        }
    }
    false
}

/// Send one byte to the keyboard (first port) and wait for ACK.
pub fn keyboard_command(io: &mut impl Ps2Io, value: u8) -> bool {
    device_command(io, value, false)
}

fn mouse_command(io: &mut impl Ps2Io, value: u8) -> bool {
    device_command(io, value, true)
}

/// Probe the controller and configure the keyboard port.
///
/// On success the controller has passed its self-test and first-port test,
/// controller IRQs are off, Set-1 translation and port one are on, and the
/// keyboard is in Set 2 with scanning disabled.
pub fn initialize_keyboard(io: &mut impl Ps2Io, controller: &mut Ps2Controller) -> bool {
    controller.initialized = 0;
    if !command(io, CMD_DISABLE_KEYBOARD_PORT) || !command(io, CMD_DISABLE_AUX) {
        return false;
    }

    // Drain stale output without waiting, but never more than DRAIN_LIMIT bytes.
    let mut drained = 0;
    while drained < DRAIN_LIMIT {
        let Some(status) = io.read_status() else {
            return false;
        };
        if status & STATUS_OUTPUT_FULL == 0 {
            break;
        }
        if io.read_data().is_none() {
            return false;
        }
        drained += 1;
    }
    if drained == DRAIN_LIMIT {
        return false;
    }

    if !command(io, CMD_SELF_TEST) || read_data(io) != Some(SELF_TEST_OK) {
        return false;
    }
    if !command(io, CMD_TEST_KEYBOARD_PORT) || read_data(io) != Some(PORT_TEST_OK) {
        return false;
    }
    if !command(io, CMD_READ_CONFIG) {
        return false;
    }
    let Some(value) = read_data(io) else {
        return false;
    };
    // Keep controller IRQs off, enable Set-1 translation, and enable port one.
    let value = (value & !(CONFIG_KEYBOARD_IRQ | CONFIG_MOUSE_IRQ | CONFIG_KEYBOARD_CLOCK_OFF))
        | CONFIG_TRANSLATION
        | CONFIG_MOUSE_CLOCK_OFF;
    if !command(io, CMD_WRITE_CONFIG)
        || !write_data(io, value)
        || !command(io, CMD_ENABLE_KEYBOARD_PORT)
    {
        return false;
    }
    // Select Set 2 but leave scanning off until an event loop consumes input.
    if !keyboard_command(io, DEV_DISABLE_SCANNING)
        || !keyboard_command(io, DEV_SET_SCANCODE_SET)
        || !keyboard_command(io, 0x02)
    {
        return false;
    }
    controller.configuration = value;
    controller.initialized = 1;
    true
}

/// Turn the keyboard (IRQ1) and mouse (IRQ12) interrupt bits on or off.
/// The mouse port clock follows the mouse setting.
pub fn set_device_irqs(
    io: &mut impl Ps2Io,
    controller: &mut Ps2Controller,
    keyboard_enabled: bool,
    mouse_enabled: bool,
) -> bool {
    if !command(io, CMD_READ_CONFIG) {
        return false;
    }
    let Some(mut configuration) = read_data(io) else {
        return false;
    };
    configuration &= !(CONFIG_KEYBOARD_IRQ | CONFIG_MOUSE_IRQ | CONFIG_MOUSE_CLOCK_OFF);
    if keyboard_enabled {
        configuration |= CONFIG_KEYBOARD_IRQ;
    }
    if mouse_enabled {
        configuration |= CONFIG_MOUSE_IRQ;
    } else {
        configuration |= CONFIG_MOUSE_CLOCK_OFF;
    }
    if !command(io, CMD_WRITE_CONFIG) || !write_data(io, configuration) {
        return false;
    }
    controller.configuration = configuration;
    true
}

/// Probe and configure the auxiliary port for a standard three-byte mouse.
/// Mouse scanning and IRQ12 stay disabled. On failure the aux port is
/// disabled again.
pub fn initialize_mouse(io: &mut impl Ps2Io, mouse: &mut Ps2MouseController) -> bool {
    mouse.initialized = 0;
    mouse.device_id = 0xFF;
    match probe_mouse(io) {
        Some((configuration, device_id)) => {
            mouse.configuration = configuration;
            mouse.device_id = device_id;
            mouse.initialized = 1;
            true
        }
        None => {
            let _ = command(io, CMD_DISABLE_AUX);
            false
        }
    }
}

fn probe_mouse(io: &mut impl Ps2Io) -> Option<(u8, u8)> {
    // Start from a quiescent aux port and enable it without IRQ delivery.
    if !command(io, CMD_DISABLE_AUX)
        || !command(io, CMD_ENABLE_AUX)
        || !command(io, CMD_READ_CONFIG)
    {
        return None;
    }
    // IRQ12 off, second-port clock on; keep unrelated bits.
    let configuration = read_data(io)? & !(CONFIG_MOUSE_IRQ | CONFIG_MOUSE_CLOCK_OFF);
    if !command(io, CMD_WRITE_CONFIG)
        || !write_data(io, configuration)
        || !command(io, CMD_TEST_AUX)
    {
        return None;
    }
    if read_data(io)? != PORT_TEST_OK {
        return None;
    }
    // Defaults and identify; scanning stays off.
    if !mouse_command(io, DEV_DISABLE_SCANNING)
        || !mouse_command(io, DEV_SET_DEFAULTS)
        || !mouse_command(io, DEV_IDENTIFY)
    {
        return None;
    }
    let device_id = read_data(io)?;
    // Only the standard three-byte packet format is decoded today.
    if device_id != STANDARD_MOUSE_ID {
        return None;
    }
    Some((configuration, device_id))
}

/// Tell an initialized mouse to start sending packets.
pub fn mouse_enable_scanning(io: &mut impl Ps2Io, mouse: &Ps2MouseController) -> bool {
    mouse.initialized != 0 && mouse_command(io, DEV_ENABLE_SCANNING)
}

/// Adapter from the C callback table to [`Ps2Io`]. Only built after every
/// callback has been checked to be present.
struct CallbackIo<'a> {
    io: &'a Ps2IoCallbacks,
    read_status: ReadFn,
    read_data: ReadFn,
    write_command: WriteFn,
    write_data: WriteFn,
}

impl<'a> CallbackIo<'a> {
    /// # Safety
    /// `io` must be null or point to a valid `Ps2IoCallbacks` whose callbacks
    /// are safe to call with its `context` for the lifetime `'a`.
    unsafe fn from_ptr(io: *const Ps2IoCallbacks) -> Option<Self> {
        // SAFETY: caller guarantees `io` is null or valid.
        let io = unsafe { io.as_ref()? };
        Some(Self {
            io,
            read_status: io.read_status?,
            read_data: io.read_data?,
            write_command: io.write_command?,
            write_data: io.write_data?,
        })
    }
}

impl Ps2Io for CallbackIo<'_> {
    fn read_status(&mut self) -> Option<u8> {
        let mut value = 0;
        // SAFETY: the callback and context come from a validated table.
        (unsafe { (self.read_status)(self.io.context, &mut value) } != 0).then_some(value)
    }

    fn read_data(&mut self) -> Option<u8> {
        let mut value = 0;
        // SAFETY: the callback and context come from a validated table.
        (unsafe { (self.read_data)(self.io.context, &mut value) } != 0).then_some(value)
    }

    fn write_command(&mut self, value: u8) -> bool {
        // SAFETY: the callback and context come from a validated table.
        unsafe { (self.write_command)(self.io.context, value) != 0 }
    }

    fn write_data(&mut self, value: u8) -> bool {
        // SAFETY: the callback and context come from a validated table.
        unsafe { (self.write_data)(self.io.context, value) != 0 }
    }
}

/// C ABI for `starstruck_ps2_wait_input_empty`. Returns 0 for a null or
/// incomplete callback table.
///
/// # Safety
/// `io` must be null or a valid callback table.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_ps2_wait_input_empty(io: *const Ps2IoCallbacks) -> c_int {
    // SAFETY: forwarded caller contract.
    let Some(mut io) = (unsafe { CallbackIo::from_ptr(io) }) else {
        return 0;
    };
    c_int::from(wait_input_empty(&mut io))
}

/// C ABI for `starstruck_ps2_wait_output_full`.
///
/// # Safety
/// `io` must be null or a valid callback table.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_ps2_wait_output_full(io: *const Ps2IoCallbacks) -> c_int {
    // SAFETY: forwarded caller contract.
    let Some(mut io) = (unsafe { CallbackIo::from_ptr(io) }) else {
        return 0;
    };
    c_int::from(wait_output_full(&mut io))
}

/// C ABI for `starstruck_ps2_keyboard_command`.
///
/// # Safety
/// `io` must be null or a valid callback table.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_ps2_keyboard_command(
    io: *const Ps2IoCallbacks,
    value: u8,
) -> c_int {
    // SAFETY: forwarded caller contract.
    let Some(mut io) = (unsafe { CallbackIo::from_ptr(io) }) else {
        return 0;
    };
    c_int::from(keyboard_command(&mut io, value))
}

/// C ABI for `starstruck_ps2_initialize_keyboard`.
///
/// # Safety
/// `io` must be null or a valid callback table; `controller` must be null or
/// valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_ps2_initialize_keyboard(
    io: *const Ps2IoCallbacks,
    controller: *mut Ps2Controller,
) -> c_int {
    // SAFETY: forwarded caller contract.
    let (Some(mut io), Some(controller)) = (unsafe { CallbackIo::from_ptr(io) }, unsafe {
        controller.as_mut()
    }) else {
        return 0;
    };
    c_int::from(initialize_keyboard(&mut io, controller))
}

/// C ABI for `starstruck_ps2_set_device_irqs`.
///
/// # Safety
/// `io` must be null or a valid callback table; `controller` must be null or
/// valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_ps2_set_device_irqs(
    io: *const Ps2IoCallbacks,
    controller: *mut Ps2Controller,
    keyboard_enabled: c_int,
    mouse_enabled: c_int,
) -> c_int {
    // SAFETY: forwarded caller contract.
    let (Some(mut io), Some(controller)) = (unsafe { CallbackIo::from_ptr(io) }, unsafe {
        controller.as_mut()
    }) else {
        return 0;
    };
    c_int::from(set_device_irqs(
        &mut io,
        controller,
        keyboard_enabled != 0,
        mouse_enabled != 0,
    ))
}

/// C ABI for `starstruck_ps2_initialize_mouse`.
///
/// # Safety
/// `io` must be null or a valid callback table; `mouse` must be null or
/// valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_ps2_initialize_mouse(
    io: *const Ps2IoCallbacks,
    mouse: *mut Ps2MouseController,
) -> c_int {
    // SAFETY: forwarded caller contract.
    let (Some(mut io), Some(mouse)) = (unsafe { CallbackIo::from_ptr(io) }, unsafe {
        mouse.as_mut()
    }) else {
        return 0;
    };
    c_int::from(initialize_mouse(&mut io, mouse))
}

/// C ABI for `starstruck_ps2_mouse_enable_scanning`.
///
/// # Safety
/// `io` must be null or a valid callback table; `mouse` must be null or valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_ps2_mouse_enable_scanning(
    io: *const Ps2IoCallbacks,
    mouse: *const Ps2MouseController,
) -> c_int {
    // SAFETY: forwarded caller contract.
    let (Some(mut io), Some(mouse)) = (unsafe { CallbackIo::from_ptr(io) }, unsafe {
        mouse.as_ref()
    }) else {
        return 0;
    };
    c_int::from(mouse_enable_scanning(&mut io, mouse))
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Simple controller model: config byte, an output FIFO, and a record
    /// of every command and aux byte written.
    #[derive(Default)]
    struct Fake {
        config: u8,
        output: [u8; 32],
        head: usize,
        tail: usize,
        stuck_input_full: bool,
        status_reads: u32,
        awaiting_config: bool,
        awaiting_aux: bool,
        aux_bytes: [u8; 16],
        aux_count: usize,
        commands: [u8; 32],
        command_count: usize,
        fail_aux_test: bool,
        mouse_id: u8,
        keyboard_replies: [u8; 8],
        keyboard_reply_count: usize,
        keyboard_reply_next: usize,
        self_test_reply: u8,
    }

    impl Fake {
        fn new(config: u8) -> Self {
            Self {
                config,
                self_test_reply: SELF_TEST_OK,
                ..Self::default()
            }
        }
        fn push(&mut self, value: u8) {
            self.output[self.tail] = value;
            self.tail += 1;
        }
        fn last_command(&self) -> u8 {
            self.commands[self.command_count - 1]
        }
    }

    impl Ps2Io for Fake {
        fn read_status(&mut self) -> Option<u8> {
            self.status_reads += 1;
            let mut status = 0;
            if self.head < self.tail {
                status |= STATUS_OUTPUT_FULL;
            }
            if self.stuck_input_full {
                status |= STATUS_INPUT_FULL;
            }
            Some(status)
        }
        fn read_data(&mut self) -> Option<u8> {
            if self.head >= self.tail {
                return None;
            }
            self.head += 1;
            Some(self.output[self.head - 1])
        }
        fn write_command(&mut self, value: u8) -> bool {
            self.commands[self.command_count] = value;
            self.command_count += 1;
            match value {
                CMD_READ_CONFIG => self.push(self.config),
                CMD_WRITE_CONFIG => self.awaiting_config = true,
                CMD_WRITE_AUX => self.awaiting_aux = true,
                CMD_TEST_AUX => self.push(u8::from(self.fail_aux_test)),
                CMD_SELF_TEST => self.push(self.self_test_reply),
                CMD_TEST_KEYBOARD_PORT => self.push(PORT_TEST_OK),
                _ => {}
            }
            true
        }
        fn write_data(&mut self, value: u8) -> bool {
            if self.awaiting_config {
                self.awaiting_config = false;
                self.config = value;
            } else if self.awaiting_aux {
                self.awaiting_aux = false;
                self.aux_bytes[self.aux_count] = value;
                self.aux_count += 1;
                self.push(ACK);
                if value == DEV_IDENTIFY {
                    self.push(self.mouse_id);
                }
            } else {
                let reply = if self.keyboard_reply_next < self.keyboard_reply_count {
                    self.keyboard_reply_next += 1;
                    self.keyboard_replies[self.keyboard_reply_next - 1]
                } else {
                    ACK
                };
                self.push(reply);
            }
            true
        }
    }

    #[test]
    fn waits_are_bounded() {
        let mut f = Fake::new(0x60);
        assert!(wait_input_empty(&mut f));
        assert!(!wait_output_full(&mut f));
        f.stuck_input_full = true;
        f.status_reads = 0;
        assert!(!wait_input_empty(&mut f));
        assert_eq!(f.status_reads, POLL_LIMIT);
        f.push(0x00);
        assert!(wait_output_full(&mut f));
    }

    #[test]
    fn device_irq_bits() {
        let mut f = Fake::new(0x60);
        let mut c = Ps2Controller::default();
        assert!(set_device_irqs(&mut f, &mut c, true, true));
        assert_eq!((f.config, c.configuration), (0x43, 0x43));
        assert!(set_device_irqs(&mut f, &mut c, true, false));
        assert_eq!((f.config, c.configuration), (0x61, 0x61));
        assert!(set_device_irqs(&mut f, &mut c, false, false));
        assert_eq!(f.config, 0x60);
    }

    #[test]
    fn keyboard_command_retries_on_resend() {
        let mut f = Fake::new(0);
        f.keyboard_replies[..2].copy_from_slice(&[RESEND, ACK]);
        f.keyboard_reply_count = 2;
        assert!(keyboard_command(&mut f, DEV_ENABLE_SCANNING));

        let mut f = Fake::new(0);
        f.keyboard_replies[..3].copy_from_slice(&[RESEND, RESEND, RESEND]);
        f.keyboard_reply_count = 3;
        assert!(!keyboard_command(&mut f, DEV_ENABLE_SCANNING));

        let mut f = Fake::new(0);
        f.keyboard_replies[0] = 0x00;
        f.keyboard_reply_count = 1;
        assert!(!keyboard_command(&mut f, DEV_ENABLE_SCANNING));
    }

    #[test]
    fn keyboard_initialization() {
        let mut f = Fake::new(0x03 | 0x10);
        f.push(0xAA); // one stale byte to drain
        let mut c = Ps2Controller::default();
        assert!(initialize_keyboard(&mut f, &mut c));
        assert_eq!(c.initialized, 1);
        // IRQs and port-one clock-off cleared, translation and aux-clock-off set.
        assert_eq!(c.configuration, 0x60);
        assert_eq!(f.config, 0x60);
        assert_eq!(f.last_command(), CMD_ENABLE_KEYBOARD_PORT);

        let mut f = Fake::new(0);
        f.self_test_reply = 0xFC;
        let mut c = Ps2Controller {
            configuration: 0x11,
            initialized: 1,
        };
        assert!(!initialize_keyboard(&mut f, &mut c));
        assert_eq!(
            c,
            Ps2Controller {
                configuration: 0x11,
                initialized: 0
            }
        );

        let mut f = Fake::new(0);
        for _ in 0..DRAIN_LIMIT {
            f.push(0x00);
        }
        assert!(!initialize_keyboard(&mut f, &mut Ps2Controller::default()));
    }

    #[test]
    fn mouse_initialization() {
        let mut f = Fake::new(0x61);
        let mut m = Ps2MouseController::default();
        assert!(initialize_mouse(&mut f, &mut m));
        assert_eq!((m.initialized, m.device_id), (1, 0));
        assert_eq!(m.configuration & 0x22, 0);
        assert_eq!(f.config & 0x22, 0);
        assert_eq!(&f.aux_bytes[..f.aux_count], &[0xF5, 0xF6, 0xF2]);
        assert!(mouse_enable_scanning(&mut f, &m));
        assert_eq!(f.aux_bytes[f.aux_count - 1], DEV_ENABLE_SCANNING);

        let mut f = Fake::new(0x61);
        f.fail_aux_test = true;
        assert!(!initialize_mouse(&mut f, &mut m));
        assert_eq!((m.initialized, m.device_id), (0, 0xFF));
        assert_eq!(f.last_command(), CMD_DISABLE_AUX);
        assert!(!mouse_enable_scanning(&mut f, &m));

        let mut f = Fake::new(0x61);
        f.mouse_id = 0x03; // wheel mouse: not supported yet
        assert!(!initialize_mouse(&mut f, &mut m));
        assert_eq!(m.initialized, 0);
        assert_eq!(f.last_command(), CMD_DISABLE_AUX);
    }

    unsafe extern "C" fn status_ok(_: *mut c_void, v: *mut u8) -> c_int {
        unsafe { v.write(0) };
        1
    }
    unsafe extern "C" fn write_ok(_: *mut c_void, _: u8) -> c_int {
        1
    }

    #[test]
    fn c_abi_rejects_null_and_missing_callbacks() {
        let full = Ps2IoCallbacks {
            context: core::ptr::null_mut(),
            read_status: Some(status_ok),
            read_data: Some(status_ok),
            write_command: Some(write_ok),
            write_data: Some(write_ok),
        };
        let partial = Ps2IoCallbacks {
            write_data: None,
            ..full
        };
        let mut c = Ps2Controller::default();
        let mut m = Ps2MouseController::default();
        unsafe {
            assert_eq!(starstruck_ps2_wait_input_empty(&full), 1);
            assert_eq!(starstruck_ps2_wait_input_empty(&partial), 0);
            assert_eq!(starstruck_ps2_wait_input_empty(core::ptr::null()), 0);
            assert_eq!(starstruck_ps2_keyboard_command(&partial, 0xF4), 0);
            assert_eq!(
                starstruck_ps2_initialize_keyboard(&full, core::ptr::null_mut()),
                0
            );
            assert_eq!(
                starstruck_ps2_set_device_irqs(core::ptr::null(), &mut c, 1, 1),
                0
            );
            assert_eq!(
                starstruck_ps2_initialize_mouse(&full, core::ptr::null_mut()),
                0
            );
            assert_eq!(
                starstruck_ps2_initialize_mouse(core::ptr::null(), &mut m),
                0
            );
            assert_eq!(
                starstruck_ps2_mouse_enable_scanning(&full, core::ptr::null()),
                0
            );
        }
    }
}
