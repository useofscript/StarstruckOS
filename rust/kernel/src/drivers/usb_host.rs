//! USB host: starts the first xHCI controller, finds the devices on its
//! ports, keeps the HID boot keyboards and mice, and turns what they send
//! into keyboard and pointer queue entries.
//!
//! Steps 2 to 4 of `docs/architecture/usb.md`. The kernel maps the
//! controller's registers, lends a few DMA pages ([`UsbMmio`]) and calls
//! [`starstruck_rust_usb_start`] once during boot. It gets back a report it
//! can log and put in the device list. When a keyboard or mouse was found
//! the controller keeps running, owned by this module, and the pages it
//! uses stay lent; otherwise the controller is stopped and every page can be
//! given back.
//!
//! While it runs, each keyboard and mouse endpoint always has one transfer
//! waiting. [`starstruck_rust_usb_poll`] (called from the kernel's idle loop
//! with interrupts off) reads the event ring, turns each finished transfer
//! into Set-1 scancodes or a mouse event, puts them in the same queues the
//! PS/2 drivers use, and queues the next transfer.

use core::cell::UnsafeCell;
use core::sync::atomic::{AtomicBool, Ordering};

use crate::drivers::boot_medium::{BOOT_MEDIUM, BootMedium, MEDIUM_USB_STICK};
use crate::drivers::device_list::{STATE_ERROR, STATE_NO_DRIVER, STATE_RUNNING};
use crate::drivers::pic_pit::{HardwarePorts, PitClock, pit_read_count};
use crate::drivers::pointer::{PointerQueue, starstruck_pointer_queue_push};
use crate::drivers::ps2_keyboard::{Keyboard, starstruck_keyboard_enqueue};
use crate::drivers::ps2_mouse::MouseEvent;
use crate::drivers::usb_device::{
    self, Found, HID_PROTOCOL_KEYBOARD, HidDevice, MAX_INTERFACES, NAME_MAX, StorageDevice,
    UsbDeviceInfo,
};
use crate::drivers::usb_hid::{KeyboardState, mouse_report};
use crate::drivers::usb_storage;
use crate::drivers::xhci_controller::{
    CC_SHORT_PACKET, CC_SUCCESS, Controller, FIRST_DEVICE_PAGE, PAGE_BYTES, PORT_CONNECTED,
    REPORT_BYTES, REPORT_OFFSETS, StartError, TRB_IOC, TRB_NORMAL, TRB_SHORT_OK,
    TRB_TRANSFER_EVENT, UsbError, XhciHardware, delay, read_bytes, register_window_bytes, typed,
    wait_for,
};

/// Most pages the kernel lends: the controller's two and one per kept device.
pub const MAX_PAGES: usize = FIRST_DEVICE_PAGE + MAX_HID_DEVICES;
/// Most keyboards and mice kept.
pub const MAX_HID_DEVICES: usize = 4;
/// Most devices described in the report.
pub const MAX_LISTED: usize = 8;
/// How long to wait for a first device to show up on a port.
pub const CONNECT_MICROS: u64 = 100_000;

// Report status, shared with C (`usb.h`). 2 to 8 are
// [`crate::drivers::xhci_controller::StartError`] codes.
pub const START_OK: u32 = 0;
pub const START_BAD_ARGUMENT: u32 = 1;
/// Already started once; nothing was touched.
pub const START_ALREADY_STARTED: u32 = 9;

/// What the kernel lends. Shared with C as `struct starstruck_usb_mmio`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct UsbMmio {
    /// Virtual address of the register window, mapped uncached.
    pub registers: u64,
    pub register_bytes: u32,
    /// How many of the pages below are lent (zeroed, page-aligned).
    pub page_count: u32,
    pub page_virtual: [u64; MAX_PAGES],
    pub page_physical: [u64; MAX_PAGES],
}

const _: () = assert!(core::mem::size_of::<UsbMmio>() == 16 + 16 * MAX_PAGES);

/// One device found on a port. Shared with C as
/// `struct starstruck_usb_report_device`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct ReportDevice {
    pub port: u8,
    pub speed: u8,
    /// `usb_device::KIND_*`.
    pub kind: u8,
    /// Device list state (`STATE_*`): ready or running for keyboards and
    /// mice, no driver for anything else.
    pub state: u8,
    pub vendor_id: u16,
    pub product_id: u16,
    pub class: u8,
    pub reserved: [u8; 3],
    /// Plain uppercase ASCII, NUL-terminated.
    pub name: [u8; NAME_MAX],
}

const _: () = assert!(core::mem::size_of::<ReportDevice>() == 44);

impl ReportDevice {
    const EMPTY: Self = Self {
        port: 0,
        speed: 0,
        kind: 0,
        state: 0,
        vendor_id: 0,
        product_id: 0,
        class: 0,
        reserved: [0; 3],
        name: [0; NAME_MAX],
    };

    fn from_info(info: &UsbDeviceInfo, state: u8) -> Self {
        Self {
            port: info.port,
            speed: info.speed,
            kind: info.kind,
            state,
            vendor_id: info.vendor_id,
            product_id: info.product_id,
            class: info.class,
            reserved: [0; 3],
            name: info.name,
        }
    }
}

/// What start-up found. Shared with C as `struct starstruck_usb_report`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct UsbReport {
    /// [`START_OK`], [`START_BAD_ARGUMENT`], or a start-up error code.
    pub status: u32,
    /// The last port error (see [`error_detail`]); 0 when none.
    pub detail: u32,
    /// xHCI version, BCD (0x0100 = 1.0).
    pub version: u16,
    pub max_ports: u8,
    pub max_slots: u8,
    /// Ports with something plugged in.
    pub connected: u8,
    /// Entries in `devices`.
    pub listed: u8,
    /// Keyboards and mice kept.
    pub hid_devices: u8,
    /// Pages still in use: the first `pages_used` lent pages must stay
    /// lent; the rest can be freed.
    pub pages_used: u8,
    /// Ports whose device could not be set up (or found no free page).
    pub failed_ports: u8,
    /// 1 when the firmware had owned the controller and handed it over.
    pub firmware_handoff: u8,
    /// 1 when the controller keeps running (a keyboard, a mouse or the
    /// live session's boot stick was kept).
    pub running: u8,
    /// Live mode: the root port of the USB stick holding the live image,
    /// which the poll watches; 0 when none.
    pub boot_stick_port: u8,
    pub devices: [ReportDevice; MAX_LISTED],
}

const _: () = assert!(core::mem::size_of::<UsbReport>() == 20 + 44 * MAX_LISTED);

impl Default for UsbReport {
    fn default() -> Self {
        Self {
            status: START_OK,
            detail: 0,
            version: 0,
            max_ports: 0,
            max_slots: 0,
            connected: 0,
            listed: 0,
            hid_devices: 0,
            pages_used: 0,
            failed_ports: 0,
            firmware_handoff: 0,
            running: 0,
            boot_stick_port: 0,
            devices: [ReportDevice::EMPTY; MAX_LISTED],
        }
    }
}

impl UsbReport {
    fn list(&mut self, device: ReportDevice) {
        if let Some(slot) = self.devices.get_mut(usize::from(self.listed)) {
            *slot = device;
            self.listed += 1;
        }
    }
}

/// A port error as one number: 1 timeout, 2 port not enabled, 3 stalled,
/// 4 bad answer, 0x100 + code for a controller completion code.
pub const fn error_detail(error: UsbError) -> u32 {
    match error {
        UsbError::Timeout => 1,
        UsbError::PortNotEnabled => 2,
        UsbError::Stalled => 3,
        UsbError::BadAnswer => 4,
        UsbError::Code(code) => 0x100 | code as u32,
    }
}

/// What one keyboard or mouse interface has sent so far.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct InputState {
    pub keyboard: KeyboardState,
    pub buttons: u8,
    /// A transfer failed; the endpoint is halted and no longer read.
    pub stopped: bool,
}

/// The running host: the controller and the devices it keeps.
#[derive(Clone, Copy, Debug)]
pub struct UsbHost {
    pub controller: Controller,
    pub devices: [Option<HidDevice>; MAX_HID_DEVICES],
    pub inputs: [[InputState; MAX_INTERFACES]; MAX_HID_DEVICES],
    /// Live mode: the stick the session started from, watched for removal.
    pub boot_stick: Option<StorageDevice>,
    /// The boot stick was unplugged (reported once).
    pub boot_stick_gone: bool,
}

/// Where input goes: the keyboard queue and the pointer queue.
pub trait InputSink {
    /// One Set-1 scancode byte. False when the queue is full.
    fn key_byte(&mut self, byte: u8) -> bool;
    /// One mouse event. False when the queue is full.
    fn mouse(&mut self, event: MouseEvent) -> bool;
}

/// What one poll did. Shared with C as `struct starstruck_usb_poll_result`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct PollResult {
    /// Key presses and releases queued.
    pub key_events: u32,
    /// Mouse events queued.
    pub mouse_events: u32,
    /// Scancode bytes or mouse events lost because a queue was full.
    pub dropped: u32,
    /// Endpoints that stopped after a failed transfer.
    pub stopped: u32,
    /// The last key press's Set-1 code (without 0xE0), for the QEMU boot
    /// test's log only.
    pub last_key: u8,
    pub last_buttons: u8,
    /// 1 when this poll saw the live session's boot stick unplugged.
    pub boot_stick_removed: u8,
    pub reserved: u8,
    pub last_dx: i16,
    pub last_dy: i16,
}

const _: () = assert!(core::mem::size_of::<PollResult>() == 24);

/// Most events handled in one poll, so one poll stays short.
pub const MAX_EVENTS_PER_POLL: u32 = 32;

/// Queues the next report transfer on interface `index` of `device`.
fn queue_transfer(
    controller: &mut Controller,
    hw: &mut impl XhciHardware,
    device: &mut HidDevice,
    index: usize,
) {
    let interface = device.config.boot[index];
    let Some(ring) = device.interrupt_rings[index].as_mut() else {
        return;
    };
    let buffer = hw.page_physical(device.page) + REPORT_OFFSETS[index] as u64;
    ring.push(
        hw,
        [
            buffer as u32,
            (buffer >> 32) as u32,
            interface.transfer_bytes(),
            typed(TRB_NORMAL) | TRB_IOC | TRB_SHORT_OK,
        ],
    );
    controller.ring_doorbell(hw, device.slot, interface.context_index());
}

impl UsbHost {
    /// Handles the transfers that finished since the last poll.
    pub fn poll(
        &mut self,
        hw: &mut impl XhciHardware,
        sink: &mut impl InputSink,
        result: &mut PollResult,
        medium: &BootMedium,
    ) {
        let Self {
            controller,
            devices,
            inputs,
            boot_stick,
            boot_stick_gone,
        } = self;
        // One register read: is the boot stick still plugged in?
        if let Some(stick) = boot_stick
            && !*boot_stick_gone
            && controller.port_status(hw, stick.info.port) & PORT_CONNECTED == 0
        {
            *boot_stick_gone = true;
            if medium.gone(MEDIUM_USB_STICK, stick.info.port) {
                result.boot_stick_removed = 1;
            }
        }
        let mut seen = false;
        for _ in 0..MAX_EVENTS_PER_POLL {
            let Some(event) = controller.next_event(hw) else {
                break;
            };
            seen = true;
            if event.kind != TRB_TRANSFER_EVENT {
                continue;
            }
            let found = devices
                .iter()
                .position(|device| device.is_some_and(|device| device.slot == event.slot));
            let Some(number) = found else {
                continue;
            };
            let Some(device) = devices[number].as_mut() else {
                continue;
            };
            let count = usize::from(device.config.boot_count);
            let Some(index) = device.config.boot[..count]
                .iter()
                .position(|interface| interface.context_index() == event.endpoint)
            else {
                continue;
            };
            let state = &mut inputs[number][index];
            if state.stopped {
                continue;
            }
            if event.code != CC_SUCCESS && event.code != CC_SHORT_PACKET {
                state.stopped = true;
                result.stopped += 1;
                continue;
            }
            let interface = device.config.boot[index];
            let length = (interface.transfer_bytes().saturating_sub(event.residual) as usize)
                .min(REPORT_BYTES);
            let mut report = [0u8; REPORT_BYTES];
            read_bytes(
                hw,
                device.page,
                REPORT_OFFSETS[index],
                &mut report[..length],
            );
            if interface.protocol == HID_PROTOCOL_KEYBOARD {
                let mut extended = false;
                let changes = state.keyboard.report(&report[..length], |byte| {
                    if !sink.key_byte(byte) {
                        result.dropped += 1;
                    }
                    if byte < 0x80 && !extended {
                        result.last_key = byte;
                    }
                    extended = byte == 0xE0;
                });
                result.key_events += changes;
            } else if let Some(event) = mouse_report(&mut state.buttons, &report[..length]) {
                if sink.mouse(event) {
                    result.mouse_events += 1;
                    result.last_dx = event.delta_x;
                    result.last_dy = event.delta_y;
                    result.last_buttons = event.buttons;
                } else {
                    result.dropped += 1;
                }
            }
            queue_transfer(controller, hw, device, index);
        }
        if seen {
            controller.acknowledge_events(hw);
        }
    }
}

/// Starts the controller and looks at every port. Returns the host when it
/// keeps running (some keyboard or mouse was found, or in live mode the USB
/// stick holding the live image, which then becomes the boot medium).
pub fn start(
    hw: &mut impl XhciHardware,
    report: &mut UsbReport,
    medium: &BootMedium,
) -> Option<UsbHost> {
    *report = UsbReport::default();
    let mut controller = match Controller::start(hw) {
        Ok(controller) => controller,
        Err(error) => {
            report.status = error as u32;
            // The controller only knows the pages once it was told to run;
            // if it then did not start, it may still use them.
            report.pages_used = if error == StartError::RunStuck {
                hw.page_count() as u8
            } else {
                0
            };
            return None;
        }
    };
    let info = controller.info;
    report.version = info.version;
    report.max_ports = info.max_ports;
    report.max_slots = info.max_slots;
    report.firmware_handoff = info.firmware_handoff as u8;

    if controller.power_ports(hw) {
        // Ports that were just switched on need time before they connect.
        delay(hw, 20_000);
    }
    // Devices connect within a moment of the reset; QEMU's at once.
    let ports = info.max_ports;
    let probe = controller;
    wait_for(hw, CONNECT_MICROS, |hw| {
        (1..=ports).any(|port| probe.port_status(hw, port) & PORT_CONNECTED != 0)
    });

    let mut devices = [None; MAX_HID_DEVICES];
    let mut kept = 0usize;
    let mut boot_stick = None;
    let mut page = FIRST_DEVICE_PAGE;
    for port in 1..=ports {
        if controller.port_status(hw, port) & PORT_CONNECTED == 0 {
            continue;
        }
        report.connected = report.connected.saturating_add(1);
        if page >= hw.page_count() || kept == MAX_HID_DEVICES {
            report.failed_ports = report.failed_ports.saturating_add(1);
            continue;
        }
        let keep_storage = medium.live() && boot_stick.is_none();
        match usb_device::enumerate(&mut controller, hw, port, page, keep_storage) {
            Ok(Found::Storage(mut stick)) => {
                let ours = usb_storage::holds_live_image(&mut controller, hw, &mut stick)
                    .unwrap_or(false)
                    && medium.claim(MEDIUM_USB_STICK, port);
                if ours {
                    report.list(ReportDevice::from_info(&stick.info, STATE_RUNNING));
                    report.boot_stick_port = port;
                    boot_stick = Some(stick);
                    page += 1;
                } else {
                    // Not the live image: left alone, slot given back.
                    let _ = controller.disable_slot(hw, stick.slot);
                    report.list(ReportDevice::from_info(&stick.info, STATE_NO_DRIVER));
                }
            }
            Ok(Found::Hid(device)) => {
                report.list(ReportDevice::from_info(&device.info, STATE_RUNNING));
                devices[kept] = Some(device);
                kept += 1;
                page += 1;
            }
            Ok(Found::Other(info)) => report.list(ReportDevice::from_info(&info, STATE_NO_DRIVER)),
            Err(error) => {
                report.failed_ports = report.failed_ports.saturating_add(1);
                report.detail = error_detail(error);
            }
        }
    }
    report.hid_devices = kept as u8;

    if kept == 0 && boot_stick.is_none() {
        // Nothing to drive: stop the controller so every page can go back.
        if controller.stop(hw) {
            report.pages_used = 0;
        } else {
            // It may still read or write the pages; keep them all.
            report.pages_used = hw.page_count() as u8;
            for device in report.devices[..usize::from(report.listed)].iter_mut() {
                device.state = STATE_ERROR;
            }
        }
        return None;
    }
    report.pages_used = page as u8;
    report.running = 1;
    // From now on every keyboard and mouse endpoint has a transfer waiting.
    for device in devices.iter_mut().flatten() {
        for index in 0..usize::from(device.config.boot_count) {
            queue_transfer(&mut controller, hw, device, index);
        }
    }
    Some(UsbHost {
        controller,
        devices,
        inputs: [[InputState::default(); MAX_INTERFACES]; MAX_HID_DEVICES],
        boot_stick,
        boot_stick_gone: false,
    })
}

/// Registers and lent pages, as the kernel mapped them.
pub struct KernelMmio {
    registers: *mut u8,
    register_bytes: u32,
    page_count: usize,
    page_virtual: [u64; MAX_PAGES],
    page_physical: [u64; MAX_PAGES],
    clock: Option<PitClock>,
}

impl KernelMmio {
    fn new(mmio: &UsbMmio) -> Self {
        Self {
            registers: mmio.registers as *mut u8,
            register_bytes: mmio.register_bytes,
            page_count: (mmio.page_count as usize).min(MAX_PAGES),
            page_virtual: mmio.page_virtual,
            page_physical: mmio.page_physical,
            clock: None,
        }
    }

    fn word(&self, page: usize, offset: usize) -> Option<*mut u32> {
        (page < self.page_count && offset.is_multiple_of(4) && offset + 4 <= PAGE_BYTES)
            .then(|| (self.page_virtual[page] as usize + offset) as *mut u32)
    }
}

impl XhciHardware for KernelMmio {
    fn read32(&mut self, offset: u32) -> u32 {
        if !offset.is_multiple_of(4) || offset.saturating_add(4) > self.register_bytes {
            return u32::MAX;
        }
        // SAFETY: inside the mapped, uncached register window (checked).
        unsafe { core::ptr::read_volatile(self.registers.add(offset as usize) as *const u32) }
    }
    fn write32(&mut self, offset: u32, value: u32) {
        if !offset.is_multiple_of(4) || offset.saturating_add(4) > self.register_bytes {
            return;
        }
        // SAFETY: as above.
        unsafe { core::ptr::write_volatile(self.registers.add(offset as usize) as *mut u32, value) }
    }
    fn window_bytes(&self) -> u32 {
        self.register_bytes
    }
    fn page_count(&self) -> usize {
        self.page_count
    }
    fn page_physical(&self, page: usize) -> u64 {
        self.page_physical[page.min(MAX_PAGES - 1)]
    }
    fn mem_read32(&mut self, page: usize, offset: usize) -> u32 {
        match self.word(page, offset) {
            // SAFETY: a word inside a lent, mapped page (checked).
            Some(word) => unsafe { core::ptr::read_volatile(word) },
            None => 0,
        }
    }
    fn mem_write32(&mut self, page: usize, offset: usize, value: u32) {
        if let Some(word) = self.word(page, offset) {
            // SAFETY: as above.
            unsafe { core::ptr::write_volatile(word, value) }
        }
    }
    fn now_micros(&mut self) -> u64 {
        let count = pit_read_count(&mut HardwarePorts);
        match &mut self.clock {
            Some(clock) => clock.update(count),
            None => {
                self.clock = Some(PitClock::new(count));
                0
            }
        }
    }
}

/// The kernel's keyboard and pointer queues.
struct KernelSink {
    keyboard: *mut Keyboard,
    pointer: *mut PointerQueue,
}

impl InputSink for KernelSink {
    fn key_byte(&mut self, byte: u8) -> bool {
        // SAFETY: the caller of `starstruck_rust_usb_poll` passes null or the
        // kernel's keyboard, with interrupts off so this is its only producer.
        unsafe { starstruck_keyboard_enqueue(self.keyboard, byte) != 0 }
    }
    fn mouse(&mut self, event: MouseEvent) -> bool {
        // SAFETY: as above, for the pointer queue; `event` is a live local.
        unsafe { starstruck_pointer_queue_push(self.pointer, &event) != 0 }
    }
}

/// The one host, for the poll that feeds the input queues.
struct HostSlot {
    host: UnsafeCell<Option<(KernelMmio, UsbHost)>>,
    busy: AtomicBool,
}

// SAFETY: every access goes through `HostSlot::enter`, which lets only one
// caller in at a time.
unsafe impl Sync for HostSlot {}

static HOST: HostSlot = HostSlot {
    host: UnsafeCell::new(None),
    busy: AtomicBool::new(false),
};

impl HostSlot {
    fn enter<R>(
        &'static self,
        f: impl FnOnce(&mut Option<(KernelMmio, UsbHost)>) -> R,
    ) -> Option<R> {
        if self
            .busy
            .compare_exchange(false, true, Ordering::Acquire, Ordering::Relaxed)
            .is_err()
        {
            return None;
        }
        // SAFETY: `busy` gives this call sole access until it is cleared.
        let result = f(unsafe { &mut *self.host.get() });
        self.busy.store(false, Ordering::Release);
        Some(result)
    }
}

fn mmio_is_sane(mmio: &UsbMmio) -> bool {
    let pages = (mmio.page_count as usize).min(MAX_PAGES);
    mmio.registers != 0
        && mmio.register_bytes >= 0x1000
        && mmio.page_count as usize <= MAX_PAGES
        && pages >= FIRST_DEVICE_PAGE
        && (0..pages).all(|page| {
            mmio.page_virtual[page] != 0
                && mmio.page_virtual[page].is_multiple_of(PAGE_BYTES as u64)
                && mmio.page_physical[page].is_multiple_of(PAGE_BYTES as u64)
        })
}

/// C entry point: handle what the USB keyboards and mice sent since the last
/// call, into `keyboard` and `pointer`. Returns 1 when anything was queued.
/// Does nothing (returns 0) when USB is not running.
///
/// # Safety
///
/// Call with interrupts off: the PS/2 interrupt handlers are the queues'
/// other producers. `keyboard` and `pointer` must each be null or the
/// kernel's initialised queue; `result` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_usb_poll(
    keyboard: *mut Keyboard,
    pointer: *mut PointerQueue,
    result: *mut PollResult,
) -> u32 {
    let mut outcome = PollResult::default();
    let mut sink = KernelSink { keyboard, pointer };
    let _ = HOST.enter(|slot| {
        if let Some((hw, host)) = slot.as_mut() {
            host.poll(hw, &mut sink, &mut outcome, &BOOT_MEDIUM);
        }
    });
    if !result.is_null() {
        // SAFETY: the caller passes null or a writable result.
        unsafe { result.write(outcome) };
    }
    u32::from(outcome.key_events != 0 || outcome.mouse_events != 0)
}

/// C entry point: how many bytes of the register window to map, read from
/// its first page (already mapped at `registers`). At most `limit`.
///
/// # Safety
///
/// `registers` must be 0 or the virtual address of the window's first page,
/// mapped uncached.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_xhci_register_bytes(registers: u64, limit: u32) -> u32 {
    if registers == 0 {
        return 0;
    }
    let base = registers as *const u32;
    register_window_bytes(
        |offset| {
            // SAFETY: capability registers are in the first page, which the
            // caller mapped; offsets here are below 0x20.
            unsafe { core::ptr::read_volatile(base.add(offset as usize / 4)) }
        },
        limit,
    )
}

/// C entry point: start the controller described by `mmio` and fill
/// `report`. Returns the report's status. Only the first call does
/// anything.
///
/// # Safety
///
/// `mmio` must be null or describe an uncached mapping of the controller's
/// register window and `page_count` zeroed, page-aligned pages that stay
/// mapped while the report says they are used. Bus mastering must be on
/// and the PCI interrupt line masked. `report` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_usb_start(
    mmio: *const UsbMmio,
    report: *mut UsbReport,
) -> u32 {
    if mmio.is_null() || report.is_null() {
        return START_BAD_ARGUMENT;
    }
    // SAFETY: checked non-null; the caller guarantees both are valid.
    let (mmio, report) = unsafe { (mmio.read(), &mut *report) };
    if !mmio_is_sane(&mmio) {
        *report = UsbReport::default();
        report.status = START_BAD_ARGUMENT;
        return START_BAD_ARGUMENT;
    }
    let outcome = HOST.enter(|slot| {
        if slot.is_some() {
            return START_ALREADY_STARTED;
        }
        let mut hw = KernelMmio::new(&mmio);
        if let Some(host) = start(&mut hw, report, &BOOT_MEDIUM) {
            *slot = Some((hw, host));
        }
        report.status
    });
    match outcome {
        Some(status) => status,
        None => START_ALREADY_STARTED,
    }
}

#[cfg(test)]
mod tests {
    extern crate std;

    use std::vec;
    use std::vec::Vec;

    use super::*;
    use crate::drivers::boot_medium::MEDIUM_NONE;
    use crate::drivers::usb_device::{
        BootInterface, HID_PROTOCOL_KEYBOARD, HID_PROTOCOL_MOUSE, KIND_KEYBOARD,
        KIND_KEYBOARD_AND_MOUSE, KIND_MOUSE, KIND_OTHER, KIND_STORAGE, interrupt_interval,
        parse_configuration, string_to_name,
    };
    use crate::drivers::xhci_controller::{
        SPEED_FULL, SPEED_HIGH, SPEED_LOW, SPEED_SUPER, StartError, TRB_DISABLE_SLOT,
        TRB_ENABLE_SLOT, typed,
    };
    use crate::drivers::xhci_fake::{
        FakeXhci, iso_image, qemu_keyboard, qemu_mouse, usb_stick, usb_stick_with,
    };

    struct NoSink;

    impl InputSink for NoSink {
        fn key_byte(&mut self, _byte: u8) -> bool {
            true
        }
        fn mouse(&mut self, _event: MouseEvent) -> bool {
            true
        }
    }

    fn live() -> BootMedium {
        let medium = BootMedium::new();
        medium.set_live(true);
        medium
    }

    #[test]
    fn live_mode_keeps_the_stick_with_the_live_image_and_sees_it_pulled() {
        let medium = live();
        let mut fake = FakeXhci::new(vec![usb_stick_with(5, iso_image(b"STARSTRUCKOS"))]);
        fake.devices[0].not_ready = 1;
        let (host, report) = run_with(&mut fake, &medium);
        let mut host = host.expect("the boot stick keeps the controller running");
        assert_eq!(report.running, 1);
        assert_eq!(report.boot_stick_port, 5);
        assert_eq!(report.pages_used, 3);
        assert_eq!(report.devices[0].state, STATE_RUNNING);
        assert_eq!(medium.claimed(), (MEDIUM_USB_STICK, 5));
        // Only reads: TEST UNIT READY (twice, the first is "not ready"),
        // READ CAPACITY, READ of sector 64 (byte 32,768).
        assert_eq!(fake.device(5).scsi, vec![0x00, 0x00, 0x25, 0x28]);
        assert_eq!(fake.device(5).configured, 1);

        let mut result = PollResult::default();
        host.poll(&mut fake, &mut NoSink, &mut result, &medium);
        assert_eq!(result.boot_stick_removed, 0);
        assert!(!medium.removed());

        fake.unplug(5);
        host.poll(&mut fake, &mut NoSink, &mut result, &medium);
        assert_eq!(result.boot_stick_removed, 1);
        assert!(medium.removed());
        // Reported once.
        let mut again = PollResult::default();
        host.poll(&mut fake, &mut NoSink, &mut again, &medium);
        assert_eq!(again.boot_stick_removed, 0);
        assert_eq!(fake.errors, Vec::<&str>::new());
    }

    #[test]
    fn another_stick_in_live_mode_is_read_then_left_alone() {
        let medium = live();
        let mut fake = FakeXhci::new(vec![usb_stick_with(3, iso_image(b"HOLIDAY PICS"))]);
        let (host, report) = run_with(&mut fake, &medium);
        assert!(host.is_none());
        assert_eq!(report.boot_stick_port, 0);
        assert_eq!(report.devices[0].state, STATE_NO_DRIVER);
        assert_eq!(report.pages_used, 0);
        assert_eq!(fake.enabled_slots(), 0);
        assert_eq!(medium.claimed(), (MEDIUM_NONE, 0));
        assert!(!fake.running());
    }

    #[test]
    fn an_empty_card_reader_is_left_alone() {
        let medium = live();
        let mut fake = FakeXhci::new(vec![usb_stick(3)]);
        let (host, report) = run_with(&mut fake, &medium);
        assert!(host.is_none());
        assert_eq!(report.devices[0].state, STATE_NO_DRIVER);
        assert_eq!(medium.claimed(), (MEDIUM_NONE, 0));
        assert_eq!(fake.errors, Vec::<&str>::new());
    }

    #[test]
    fn outside_live_mode_the_live_stick_is_not_even_read() {
        let medium = BootMedium::new();
        let mut fake = FakeXhci::new(vec![usb_stick_with(5, iso_image(b"STARSTRUCKOS"))]);
        let (host, report) = run_with(&mut fake, &medium);
        assert!(host.is_none());
        assert!(fake.device(5).scsi.is_empty());
        assert_eq!(fake.device(5).configured, 0);
        assert_eq!(report.boot_stick_port, 0);
    }

    #[test]
    fn keyboard_and_boot_stick_together_and_a_second_live_stick_is_ignored() {
        let medium = live();
        let mut fake = FakeXhci::new(vec![
            qemu_keyboard(1),
            usb_stick_with(2, iso_image(b"STARSTRUCKOS")),
            usb_stick_with(3, iso_image(b"STARSTRUCKOS")),
        ]);
        let (host, report) = run_with(&mut fake, &medium);
        let mut host = host.unwrap();
        assert_eq!(report.hid_devices, 1);
        assert_eq!(report.boot_stick_port, 2);
        assert_eq!(report.pages_used, 4);
        // The second stick was not even read: only the first counts.
        assert!(fake.device(3).scsi.is_empty());
        // Pulling the other stick changes nothing.
        fake.unplug(3);
        let mut result = PollResult::default();
        host.poll(&mut fake, &mut NoSink, &mut result, &medium);
        assert_eq!(result.boot_stick_removed, 0);
        assert!(!medium.removed());
        fake.unplug(2);
        host.poll(&mut fake, &mut NoSink, &mut result, &medium);
        assert_eq!(result.boot_stick_removed, 1);
    }

    fn name(device: &ReportDevice) -> &str {
        let end = device.name.iter().position(|&b| b == 0).unwrap_or(NAME_MAX);
        core::str::from_utf8(&device.name[..end]).unwrap()
    }

    fn run(fake: &mut FakeXhci) -> (Option<UsbHost>, UsbReport) {
        run_with(fake, &BootMedium::new())
    }

    fn run_with(fake: &mut FakeXhci, medium: &BootMedium) -> (Option<UsbHost>, UsbReport) {
        let mut report = UsbReport::default();
        let host = start(fake, &mut report, medium);
        assert_eq!(
            fake.errors,
            Vec::<&str>::new(),
            "the controller saw a mistake"
        );
        (host, report)
    }

    #[test]
    fn finds_qemu_keyboard_and_mouse_and_lists_a_stick() {
        let mut fake = FakeXhci::new(vec![qemu_keyboard(1), qemu_mouse(2), usb_stick(5)]);
        let (host, report) = run(&mut fake);
        assert_eq!(report.status, START_OK);
        assert_eq!(report.version, 0x0100);
        assert_eq!(report.max_ports, 8);
        assert_eq!(report.max_slots, 8);
        assert_eq!(report.connected, 3);
        assert_eq!(report.listed, 3);
        assert_eq!(report.hid_devices, 2);
        assert_eq!(report.failed_ports, 0);
        assert_eq!(report.pages_used, 4);
        assert_eq!(report.running, 1);

        let keyboard = report.devices[0];
        assert_eq!((keyboard.port, keyboard.speed), (1, SPEED_FULL));
        assert_eq!(
            (keyboard.kind, keyboard.state),
            (KIND_KEYBOARD, STATE_RUNNING)
        );
        assert_eq!((keyboard.vendor_id, keyboard.product_id), (0x0627, 0x0001));
        assert_eq!(name(&keyboard), "QEMU USB KEYBOARD");
        let mouse = report.devices[1];
        assert_eq!(
            (mouse.port, mouse.kind, mouse.state),
            (2, KIND_MOUSE, STATE_RUNNING)
        );
        assert_eq!(name(&mouse), "QEMU USB MOUSE");
        let stick = report.devices[2];
        assert_eq!((stick.port, stick.speed), (5, SPEED_HIGH));
        assert_eq!((stick.kind, stick.state), (KIND_STORAGE, STATE_NO_DRIVER));
        assert_eq!(name(&stick), "ULTRA USB 3.0");

        // The stick's slot went back; the keyboard and mouse are configured.
        assert_eq!(fake.enabled_slots(), 2);
        assert_eq!(fake.device(1).configured, 1);
        assert_eq!(fake.device(2).configured, 1);
        assert_eq!(fake.device(5).configured, 0);
        assert!(fake.running());

        let host = host.unwrap();
        let kept: Vec<_> = host
            .devices
            .iter()
            .flatten()
            .map(|d| (d.info.port, d.page))
            .collect();
        assert_eq!(kept, vec![(1, 2), (2, 3)]);
    }

    #[test]
    fn no_devices_stops_the_controller_and_frees_every_page() {
        let mut fake = FakeXhci::new(Vec::new());
        let (host, report) = run(&mut fake);
        assert!(host.is_none());
        assert_eq!(report.status, START_OK);
        assert_eq!(
            (report.connected, report.listed, report.pages_used),
            (0, 0, 0)
        );
        assert_eq!(report.running, 0);
        assert!(!fake.running());
    }

    #[test]
    fn only_a_stick_is_listed_and_the_controller_stops() {
        let mut fake = FakeXhci::new(vec![usb_stick(3)]);
        let (host, report) = run(&mut fake);
        assert!(host.is_none());
        assert_eq!(
            (report.connected, report.listed, report.hid_devices),
            (1, 1, 0)
        );
        assert_eq!(report.devices[0].state, STATE_NO_DRIVER);
        assert_eq!(report.pages_used, 0);
        assert_eq!(fake.enabled_slots(), 0);
        assert!(!fake.running());
    }

    #[test]
    fn firmware_hands_the_controller_over() {
        let mut fake = FakeXhci::new(vec![qemu_keyboard(1)]);
        fake.bios_owned = true;
        let (_, report) = run(&mut fake);
        assert_eq!(report.firmware_handoff, 1);
        assert!(!fake.bios_owned);
        // SMI enables off, status bits written back as 1 (cleared).
        assert_eq!(fake.legacy_control & 0x1, 0);
        assert_eq!(fake.legacy_control & (1 << 4), 0);
        assert_eq!(report.hid_devices, 1);
    }

    #[test]
    fn firmware_that_never_lets_go_is_overruled() {
        let mut fake = FakeXhci::new(vec![qemu_keyboard(1)]);
        fake.bios_owned = true;
        fake.bios_lets_go = false;
        let (_, report) = run(&mut fake);
        assert_eq!(report.status, START_OK);
        assert_eq!(report.firmware_handoff, 1);
        assert!(!fake.bios_owned);
        assert_eq!(report.hid_devices, 1);
    }

    #[test]
    fn controllers_that_need_scratchpads_are_refused_untouched() {
        let mut fake = FakeXhci::new(vec![qemu_keyboard(1)]);
        fake.scratchpads = 4;
        let (host, report) = run(&mut fake);
        assert!(host.is_none());
        assert_eq!(report.status, StartError::ScratchpadUnsupported as u32);
        assert_eq!(report.pages_used, 0);
        assert_eq!(fake.doorbells, 0);
    }

    #[test]
    fn pages_out_of_reach_of_a_32bit_controller_are_refused() {
        let mut fake = FakeXhci::new(vec![qemu_keyboard(1)]);
        fake.ac64 = false;
        let (_, report) = run(&mut fake);
        assert_eq!(report.status, StartError::DmaOutOfReach as u32);
    }

    #[test]
    fn too_few_pages_are_refused() {
        let mut fake = FakeXhci::new(vec![qemu_keyboard(1)]).with_pages(1);
        let (_, report) = run(&mut fake);
        assert_eq!(report.status, StartError::NotEnoughPages as u32);
    }

    #[test]
    fn devices_past_the_lent_pages_are_counted_not_used() {
        let mut fake = FakeXhci::new(vec![qemu_keyboard(1), qemu_mouse(2)]).with_pages(3);
        let (_, report) = run(&mut fake);
        assert_eq!(report.hid_devices, 1);
        assert_eq!(report.failed_ports, 1);
        assert_eq!(report.pages_used, 3);
        assert_eq!(fake.enabled_slots(), 1);
    }

    #[test]
    fn wide_contexts_work() {
        let mut fake = FakeXhci::new(vec![qemu_keyboard(1), qemu_mouse(4)]);
        fake.context_bytes = 64;
        let (_, report) = run(&mut fake);
        assert_eq!(report.hid_devices, 2);
    }

    #[test]
    fn a_device_that_stalls_everything_gives_its_slot_back() {
        let mut stalling = qemu_mouse(2);
        stalling.stall_everything = true;
        let mut fake = FakeXhci::new(vec![qemu_keyboard(1), stalling]);
        let (_, report) = run(&mut fake);
        assert_eq!(report.hid_devices, 1);
        assert_eq!(report.failed_ports, 1);
        assert_eq!(report.detail, 3); // stalled
        assert_eq!(fake.enabled_slots(), 1);
        assert_eq!(report.pages_used, 3);
    }

    #[test]
    fn full_speed_endpoint_zero_size_is_corrected() {
        let mut keyboard = qemu_keyboard(1);
        keyboard.device[7] = 64;
        let mut fake = FakeXhci::new(vec![keyboard]);
        let (_, report) = run(&mut fake);
        assert_eq!(report.hid_devices, 1);
        assert_eq!(name(&report.devices[0]), "QEMU USB KEYBOARD");
    }

    #[test]
    fn devices_without_a_name_get_a_built_in_one() {
        let mut keyboard = qemu_keyboard(1);
        keyboard.product = None;
        let mut fake = FakeXhci::new(vec![keyboard]);
        let (_, report) = run(&mut fake);
        assert_eq!(name(&report.devices[0]), "USB KEYBOARD");
    }

    #[test]
    fn commands_and_events_wrap_around_their_rings() {
        let mut fake = FakeXhci::new(Vec::new());
        let mut controller = Controller::start(&mut fake).unwrap();
        for _ in 0..150 {
            let slot = controller.enable_slot(&mut fake).unwrap();
            controller
                .command(
                    &mut fake,
                    [0, 0, 0, typed(TRB_DISABLE_SLOT) | u32::from(slot) << 24],
                )
                .unwrap();
        }
        assert!(fake.events_written > 2 * 64);
        assert_eq!(fake.enabled_slots(), 0);
        assert_eq!(fake.errors, Vec::<&str>::new());
        let _ = TRB_ENABLE_SLOT;
    }

    #[test]
    fn a_stopped_clock_cannot_hang_start_up() {
        let mut fake = FakeXhci::new(vec![qemu_keyboard(1)]);
        fake.clock_stopped = true;
        fake.stuck_halt = true;
        let (_, report) = run(&mut fake);
        // The controller starts halted here, so start-up still works; what
        // matters is that every wait ends.
        assert_eq!(report.status, START_OK);
    }

    #[test]
    fn register_window_size_comes_from_the_capabilities() {
        let mut fake = FakeXhci::new(Vec::new());
        // The fake: doorbells at 0x2000 (+36 bytes), legacy capability at 0x80.
        assert_eq!(register_window_bytes(|o| fake.read32(o), 0x10000), 0x3000);
        assert_eq!(register_window_bytes(|o| fake.read32(o), 0x2000), 0x2000);
        // An Intel-like layout: extended capabilities at 0x8000.
        let intel = |offset: u32| match offset {
            0x00 => 0x0110_0080,
            0x04 => 0x1000_0840,
            0x10 => 0x2000_7FFF,
            0x14 => 0x3000,
            0x18 => 0x2000,
            _ => 0,
        };
        assert_eq!(register_window_bytes(intel, 0x10000), 0x9000);
        // Nothing there (all ones) or nonsense: one page.
        assert_eq!(register_window_bytes(|_| u32::MAX, 0x10000), 0x1000);
        assert_eq!(register_window_bytes(|_| 0, 0x10000), 0x1000);
    }

    #[test]
    fn configuration_parsing() {
        // A wireless receiver: keyboard, then mouse, then a vendor interface.
        let combo = [
            9, 2, 59, 0, 3, 1, 0, 0xA0, 50, //
            9, 4, 0, 0, 1, 3, 1, 1, 0, //
            9, 0x21, 0x11, 0x01, 0, 1, 0x22, 63, 0, //
            7, 5, 0x81, 3, 8, 0, 8, //
            9, 4, 1, 0, 1, 3, 1, 2, 0, //
            7, 5, 0x82, 3, 8, 0, 1, //
            9, 4, 2, 0, 1, 0xFF, 0, 0, 0,
        ];
        let summary = parse_configuration(&combo);
        assert_eq!(summary.value, 1);
        assert_eq!(summary.boot_count, 2);
        assert_eq!(
            summary.boot[0],
            BootInterface {
                number: 0,
                protocol: HID_PROTOCOL_KEYBOARD,
                endpoint: 0x81,
                max_packet: 8,
                interval: 8
            }
        );
        assert_eq!(summary.boot[1].protocol, HID_PROTOCOL_MOUSE);
        assert_eq!(summary.boot[1].context_index(), 5);
        assert_eq!(
            crate::drivers::usb_device::device_kind(0, &summary),
            KIND_KEYBOARD_AND_MOUSE
        );

        // Alternate settings, OUT endpoints and non-boot HID are ignored.
        let other = [
            9, 2, 41, 0, 1, 1, 0, 0xA0, 50, //
            9, 4, 0, 1, 1, 3, 1, 1, 0, // alternate setting 1
            7, 5, 0x81, 3, 8, 0, 8, //
            9, 4, 1, 0, 1, 3, 0, 0, 0, // HID, not boot
            7, 5, 0x82, 3, 8, 0, 8, //
            7, 5, 0x03, 3, 8, 0, 8,
        ];
        let summary = parse_configuration(&other);
        assert_eq!(summary.boot_count, 0);
        assert_eq!(summary.first_class, 3);
        assert_eq!(
            crate::drivers::usb_device::device_kind(0, &summary),
            crate::drivers::usb_device::KIND_INPUT_OTHER
        );

        // A zero length or a length past the end stops the walk.
        assert_eq!(
            parse_configuration(&[9, 2, 9, 0, 1, 1, 0, 0, 0, 0, 4]).boot_count,
            0
        );
        assert_eq!(parse_configuration(&[0, 0, 0]).value, 0);
        assert_eq!(parse_configuration(&[200, 2, 1]).value, 0);
        assert_eq!(parse_configuration(&[]).value, 0);
        assert_eq!(
            crate::drivers::usb_device::device_kind(0, &parse_configuration(&[])),
            KIND_OTHER
        );
    }

    #[test]
    fn product_names() {
        let mut name = [0u8; NAME_MAX];
        let text = [
            20, 3, b' ', 0, b'Q', 0, b'e', 0, b'm', 0, b'u', 0, 0xE9, 0, b' ', 0, b'k', 0, b' ', 0,
        ];
        assert_eq!(string_to_name(&text, &mut name), 7);
        assert_eq!(&name[..8], b"QEMU? K\0");
        // Too long: cut, NUL kept.
        let mut long = vec![255, 3];
        for _ in 0..100 {
            long.extend_from_slice(&[b'a', 0]);
        }
        long[0] = 202;
        assert_eq!(string_to_name(&long, &mut name), NAME_MAX - 1);
        assert_eq!(name[NAME_MAX - 1], 0);
        // Not a string descriptor.
        assert_eq!(string_to_name(&[4, 2, b'a', 0], &mut name), 0);
        assert_eq!(name, [0; NAME_MAX]);
    }

    #[test]
    fn interrupt_intervals() {
        assert_eq!(interrupt_interval(SPEED_FULL, 10), 6); // 80 x 125 us -> 2^6
        assert_eq!(interrupt_interval(SPEED_FULL, 1), 3);
        assert_eq!(interrupt_interval(SPEED_LOW, 255), 10);
        assert_eq!(interrupt_interval(SPEED_FULL, 0), 3);
        assert_eq!(interrupt_interval(SPEED_HIGH, 4), 3);
        assert_eq!(interrupt_interval(SPEED_SUPER, 0), 0);
        assert_eq!(interrupt_interval(SPEED_HIGH, 40), 15);
    }

    #[test]
    fn c_entry_point_checks_its_arguments() {
        let mut report = UsbReport::default();
        // SAFETY: null pointers are refused before any use.
        unsafe {
            assert_eq!(
                starstruck_rust_usb_start(core::ptr::null(), &mut report),
                START_BAD_ARGUMENT
            );
            let mmio = UsbMmio::default();
            assert_eq!(
                starstruck_rust_usb_start(&mmio, core::ptr::null_mut()),
                START_BAD_ARGUMENT
            );
            // Nothing mapped, no pages: refused without touching anything.
            assert_eq!(
                starstruck_rust_usb_start(&mmio, &mut report),
                START_BAD_ARGUMENT
            );
            assert_eq!(report.status, START_BAD_ARGUMENT);
            let mut unaligned = UsbMmio {
                registers: 0x1000,
                register_bytes: 0x4000,
                page_count: 2,
                ..UsbMmio::default()
            };
            unaligned.page_virtual = [0x1000, 0x2001, 0, 0, 0, 0];
            unaligned.page_physical = [0x1000, 0x2000, 0, 0, 0, 0];
            assert_eq!(
                starstruck_rust_usb_start(&unaligned, &mut report),
                START_BAD_ARGUMENT
            );
            unaligned.page_count = 7;
            assert_eq!(
                starstruck_rust_usb_start(&unaligned, &mut report),
                START_BAD_ARGUMENT
            );
        }
    }
}
