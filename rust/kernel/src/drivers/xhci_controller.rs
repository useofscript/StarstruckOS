//! USB xHCI host controller: start-up, rings, commands, ports and control
//! transfers.
//!
//! Step 2 of `docs/architecture/usb.md`. The controller is taken from the
//! firmware, reset, given a command ring, one event ring and a device
//! context table, and started. Interrupts stay off: the interrupter's enable
//! bit and the controller's interrupt enable are never set, and every wait
//! polls the event ring with a time limit. A controller that misbehaves means
//! no USB input, never a stuck boot.
//!
//! Memory comes from a few 4 KiB pages the kernel lends ([`XhciHardware`]);
//! where each structure sits is fixed below. Nothing here uses the heap.

use core::sync::atomic::{Ordering, fence};

pub const PAGE_BYTES: usize = 4096;
pub const TRB_BYTES: usize = 16;

// Capability registers.
const CAP_LENGTH_VERSION: u32 = 0x00;
const CAP_HCSPARAMS1: u32 = 0x04;
const CAP_HCSPARAMS2: u32 = 0x08;
const CAP_HCCPARAMS1: u32 = 0x10;
const CAP_DBOFF: u32 = 0x14;
const CAP_RTSOFF: u32 = 0x18;

// Operational registers (offsets from CAPLENGTH).
const OP_USBCMD: u32 = 0x00;
const OP_USBSTS: u32 = 0x04;
const OP_PAGESIZE: u32 = 0x08;
const OP_CRCR: u32 = 0x18;
const OP_DCBAAP: u32 = 0x30;
const OP_CONFIG: u32 = 0x38;
const OP_PORTS: u32 = 0x400;
const PORT_STRIDE: u32 = 0x10;

// Interrupter 0 (offsets from RTSOFF).
const RT_IMAN: u32 = 0x20;
const RT_ERSTSZ: u32 = 0x28;
const RT_ERSTBA: u32 = 0x30;
const RT_ERDP: u32 = 0x38;

const USBCMD_RUN: u32 = 1 << 0;
const USBCMD_RESET: u32 = 1 << 1;
const USBCMD_INTERRUPTS: u32 = 1 << 2;
const USBSTS_HALTED: u32 = 1 << 0;
const USBSTS_NOT_READY: u32 = 1 << 11;
const IMAN_PENDING: u32 = 1 << 0;
const ERDP_BUSY: u32 = 1 << 3;
const CRCR_CYCLE: u32 = 1 << 0;

// PORTSC bits.
pub const PORT_CONNECTED: u32 = 1 << 0;
pub const PORT_ENABLED: u32 = 1 << 1;
pub const PORT_RESET: u32 = 1 << 4;
pub const PORT_POWER: u32 = 1 << 9;
pub const PORT_SPEED_SHIFT: u32 = 10;
pub const PORT_LINK_STROBE: u32 = 1 << 16;
pub const PORT_CONNECT_CHANGE: u32 = 1 << 17;
pub const PORT_RESET_CHANGE: u32 = 1 << 21;
/// Change bits 17 to 23 (write 1 to clear).
pub const PORT_CHANGES: u32 = 0x7F << 17;

// Extended capabilities.
const XCAP_LEGACY: u32 = 1;
const LEGACY_BIOS_OWNED: u32 = 1 << 16;
const LEGACY_OS_OWNED: u32 = 1 << 24;
/// USBLEGCTLSTS: keep only the reserved bits (all SMI enables off), and
/// write 1 to the three SMI status bits to clear them (as Linux does).
const LEGACY_CTL_KEEP: u32 = (0x7 << 1) | (0xFF << 5) | (0x7 << 17);
const LEGACY_CTL_CLEAR: u32 = 0x7 << 29;

// Port speeds (PORTSC and the slot context).
pub const SPEED_FULL: u8 = 1;
pub const SPEED_LOW: u8 = 2;
pub const SPEED_HIGH: u8 = 3;
pub const SPEED_SUPER: u8 = 4;

// TRB types.
pub const TRB_NORMAL: u32 = 1;
pub const TRB_SETUP: u32 = 2;
pub const TRB_DATA: u32 = 3;
pub const TRB_STATUS: u32 = 4;
pub const TRB_LINK: u32 = 6;
pub const TRB_ENABLE_SLOT: u32 = 9;
pub const TRB_DISABLE_SLOT: u32 = 10;
pub const TRB_ADDRESS_DEVICE: u32 = 11;
pub const TRB_CONFIGURE_ENDPOINT: u32 = 12;
pub const TRB_EVALUATE_CONTEXT: u32 = 13;
pub const TRB_RESET_ENDPOINT: u32 = 14;
pub const TRB_SET_DEQUEUE: u32 = 16;
pub const TRB_TRANSFER_EVENT: u32 = 32;
pub const TRB_COMMAND_COMPLETION: u32 = 33;
pub const TRB_PORT_STATUS_CHANGE: u32 = 34;

// TRB control bits.
pub const TRB_CYCLE: u32 = 1 << 0;
pub const TRB_TOGGLE_CYCLE: u32 = 1 << 1;
pub const TRB_SHORT_OK: u32 = 1 << 2;
pub const TRB_IOC: u32 = 1 << 5;
pub const TRB_IMMEDIATE: u32 = 1 << 6;
pub const TRB_DIR_IN: u32 = 1 << 16;
const TRB_TYPE_SHIFT: u32 = 10;

// Completion codes.
pub const CC_SUCCESS: u8 = 1;
pub const CC_STALL: u8 = 6;
pub const CC_SHORT_PACKET: u8 = 13;

/// Where everything sits in the lent pages. Page 0: controller structures.
pub const PAGE_CONTROLLER: usize = 0;
pub const DCBAA_OFFSET: usize = 0x000;
pub const ERST_OFFSET: usize = 0x100;
pub const COMMAND_RING_OFFSET: usize = 0x200;
pub const COMMAND_RING_TRBS: u16 = 32;
pub const EVENT_RING_OFFSET: usize = 0x400;
pub const EVENT_RING_TRBS: u16 = 64;
/// Page 1: the input context used for each command, and the buffer every
/// control transfer reads into.
pub const PAGE_SHARED: usize = 1;
pub const INPUT_CONTEXT_OFFSET: usize = 0x000;
pub const BUFFER_OFFSET: usize = 0xA00;
pub const BUFFER_BYTES: usize = 0x400;
/// Pages 2 and up: one per device in use. Device context, control ring,
/// two interrupt rings and their report buffers.
pub const FIRST_DEVICE_PAGE: usize = 2;
pub const DEVICE_CONTEXT_OFFSET: usize = 0x000;
pub const EP0_RING_OFFSET: usize = 0x800;
pub const DEVICE_RING_TRBS: u16 = 16;
pub const INTERRUPT_RING_OFFSETS: [usize; 2] = [0x900, 0xA00];
pub const REPORT_OFFSETS: [usize; 2] = [0xB00, 0xB40];
pub const REPORT_BYTES: usize = 64;
// A kept USB stick's device page instead (live mode, `usb_storage.rs`): the
// two bulk rings where the interrupt rings would be, then the command
// block, its status and a one-sector data buffer.
pub const STORAGE_IN_RING_OFFSET: usize = 0x900;
pub const STORAGE_OUT_RING_OFFSET: usize = 0xA00;
pub const STORAGE_CBW_OFFSET: usize = 0xB00;
pub const STORAGE_CSW_OFFSET: usize = 0xB40;
pub const STORAGE_DATA_OFFSET: usize = 0xC00;
pub const STORAGE_DATA_BYTES: usize = 0x400;

/// Most device slots enabled. The table needs 8 bytes per slot plus one.
pub const MAX_SLOTS: u8 = 8;

/// Time limits, in microseconds. Generous for real hardware and they bound
/// how long a broken controller can hold up boot.
pub const HANDOFF_MICROS: u64 = 1_000_000;
pub const HALT_MICROS: u64 = 50_000;
pub const RESET_MICROS: u64 = 500_000;
pub const COMMAND_MICROS: u64 = 100_000;
pub const TRANSFER_MICROS: u64 = 500_000;
pub const PORT_RESET_MICROS: u64 = 200_000;
/// Waits that also stop after this many polls, in case the clock stalls.
pub const MAX_POLLS: u32 = 2_000_000;

/// Register access, the lent DMA pages and a clock; provided by the kernel
/// (or by tests).
pub trait XhciHardware {
    /// 32-bit register at `offset` bytes into the register window.
    fn read32(&mut self, offset: u32) -> u32;
    fn write32(&mut self, offset: u32, value: u32);
    /// Bytes of the register window that are mapped.
    fn window_bytes(&self) -> u32;
    /// How many 4 KiB DMA pages were lent, and where each is.
    fn page_count(&self) -> usize;
    fn page_physical(&self, page: usize) -> u64;
    /// 32-bit word at `offset` (a multiple of 4) in lent page `page`.
    fn mem_read32(&mut self, page: usize, offset: usize) -> u32;
    fn mem_write32(&mut self, page: usize, offset: usize, value: u32);
    /// Microseconds since some fixed moment, from a clock that keeps
    /// running with interrupts off.
    fn now_micros(&mut self) -> u64;
    fn pause(&mut self) {
        core::hint::spin_loop();
    }
    /// Make every earlier write to the pages visible before a doorbell.
    fn barrier(&mut self) {
        fence(Ordering::SeqCst);
    }
}

/// How many bytes of the register window the driver uses, from the
/// capability registers (all in the window's first page): operational
/// registers and ports, interrupter 0, the doorbells and the start of the
/// extended capabilities. Page-rounded, at least one page, at most `limit`.
/// The kernel maps this much; the BAR itself is never sized.
pub fn register_window_bytes(mut read: impl FnMut(u32) -> u32, limit: u32) -> u32 {
    let page = PAGE_BYTES as u32;
    let cap_length = read(CAP_LENGTH_VERSION) & 0xFF;
    let params1 = read(CAP_HCSPARAMS1);
    if cap_length < 0x20 || params1 == u32::MAX {
        return page.min(limit.max(page));
    }
    let ports = params1 >> 24;
    let extended = ((read(CAP_HCCPARAMS1) >> 16) & 0xFFFF) * 4;
    let doorbells = read(CAP_DBOFF) & !0x3;
    let runtime = read(CAP_RTSOFF) & !0x1F;
    let mut needed = (cap_length + OP_PORTS + PORT_STRIDE * ports)
        .max(runtime.saturating_add(0x40))
        .max(doorbells.saturating_add(4 * (u32::from(MAX_SLOTS) + 1)));
    if extended != 0 {
        needed = needed.max(extended.saturating_add(page));
    }
    needed
        .div_ceil(page)
        .saturating_mul(page)
        .clamp(page, limit.max(page))
}

/// Polls `done` until it is true or `micros` have passed. False on timeout.
pub fn wait_for<H: XhciHardware>(
    hw: &mut H,
    micros: u64,
    mut done: impl FnMut(&mut H) -> bool,
) -> bool {
    let start = hw.now_micros();
    for _ in 0..MAX_POLLS {
        if done(hw) {
            return true;
        }
        if hw.now_micros().wrapping_sub(start) >= micros {
            return false;
        }
        hw.pause();
    }
    false
}

/// Waits `micros` (or [`MAX_POLLS`] polls, whichever comes first).
pub fn delay(hw: &mut impl XhciHardware, micros: u64) {
    let start = hw.now_micros();
    for _ in 0..MAX_POLLS {
        if hw.now_micros().wrapping_sub(start) >= micros {
            return;
        }
        hw.pause();
    }
}

pub fn zero(hw: &mut impl XhciHardware, page: usize, offset: usize, bytes: usize) {
    for word in (offset..offset + bytes).step_by(4) {
        hw.mem_write32(page, word, 0);
    }
}

pub fn read_bytes(hw: &mut impl XhciHardware, page: usize, offset: usize, out: &mut [u8]) {
    for (index, byte) in out.iter_mut().enumerate() {
        let at = offset + index;
        let word = hw.mem_read32(page, at & !3);
        *byte = (word >> ((at & 3) * 8)) as u8;
    }
}

fn write_trb(hw: &mut impl XhciHardware, page: usize, offset: usize, trb: [u32; 4]) {
    hw.mem_write32(page, offset, trb[0]);
    hw.mem_write32(page, offset + 4, trb[1]);
    hw.mem_write32(page, offset + 8, trb[2]);
    // The control word last: its cycle bit hands the TRB to the controller.
    fence(Ordering::SeqCst);
    hw.mem_write32(page, offset + 12, trb[3]);
}

pub const fn trb_type(control: u32) -> u32 {
    (control >> TRB_TYPE_SHIFT) & 0x3F
}

pub const fn typed(kind: u32) -> u32 {
    kind << TRB_TYPE_SHIFT
}

/// A ring the driver fills and the controller reads: the command ring or a
/// transfer ring. Its last TRB links back to the first.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Ring {
    page: u8,
    offset: u16,
    trbs: u16,
    enqueue: u16,
    cycle: bool,
}

impl Ring {
    /// Zeroes the ring and writes its link TRB.
    pub fn new(hw: &mut impl XhciHardware, page: usize, offset: usize, trbs: u16) -> Self {
        let ring = Self {
            page: page as u8,
            offset: offset as u16,
            trbs,
            enqueue: 0,
            cycle: true,
        };
        zero(hw, page, offset, usize::from(trbs) * TRB_BYTES);
        let start = ring.physical(hw);
        let link = ring.slot_offset(trbs - 1);
        hw.mem_write32(page, link, start as u32);
        hw.mem_write32(page, link + 4, (start >> 32) as u32);
        hw.mem_write32(page, link + 8, 0);
        // Cycle bit 0: not the controller's until the ring wraps.
        hw.mem_write32(page, link + 12, typed(TRB_LINK) | TRB_TOGGLE_CYCLE);
        ring
    }

    fn slot_offset(&self, index: u16) -> usize {
        usize::from(self.offset) + usize::from(index) * TRB_BYTES
    }

    pub fn physical(&self, hw: &impl XhciHardware) -> u64 {
        hw.page_physical(usize::from(self.page)) + u64::from(self.offset)
    }

    /// Where the next TRB will go, with the cycle bit the controller expects
    /// there (for a Set TR Dequeue Pointer command).
    pub fn dequeue_pointer(&self, hw: &impl XhciHardware) -> u64 {
        (self.physical(hw) + u64::from(self.enqueue) * TRB_BYTES as u64) | u64::from(self.cycle)
    }

    /// Writes one TRB with the producer's cycle bit and returns its physical
    /// address. Wraps through the link TRB when the ring is full.
    pub fn push(&mut self, hw: &mut impl XhciHardware, trb: [u32; 4]) -> u64 {
        let index = self.enqueue;
        let address = self.physical(hw) + u64::from(index) * TRB_BYTES as u64;
        let control = (trb[3] & !TRB_CYCLE) | u32::from(self.cycle);
        write_trb(
            hw,
            usize::from(self.page),
            self.slot_offset(index),
            [trb[0], trb[1], trb[2], control],
        );
        self.enqueue += 1;
        if self.enqueue == self.trbs - 1 {
            let link = self.slot_offset(self.trbs - 1);
            let control = typed(TRB_LINK) | TRB_TOGGLE_CYCLE | u32::from(self.cycle);
            hw.mem_write32(usize::from(self.page), link + 12, control);
            self.cycle = !self.cycle;
            self.enqueue = 0;
        }
        address
    }
}

/// The event ring the controller fills and the driver reads (one segment).
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct EventRing {
    dequeue: u16,
    cycle: bool,
}

/// One event, as read from the event ring.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Event {
    pub kind: u32,
    pub pointer: u64,
    pub code: u8,
    /// Transfer events: bytes not transferred. Others: the parameter field.
    pub residual: u32,
    pub slot: u8,
    /// Transfer events: the endpoint's context index.
    pub endpoint: u8,
}

impl Event {
    fn from_trb(trb: [u32; 4]) -> Self {
        Self {
            kind: trb_type(trb[3]),
            pointer: u64::from(trb[0]) | u64::from(trb[1]) << 32,
            code: (trb[2] >> 24) as u8,
            residual: trb[2] & 0x00FF_FFFF,
            slot: (trb[3] >> 24) as u8,
            endpoint: ((trb[3] >> 16) & 0x1F) as u8,
        }
    }
}

/// Why start-up stopped. Codes shared with C (`usb.h`).
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum StartError {
    /// Capability values point outside the mapped register window.
    BadRegisters = 2,
    /// The controller did not halt, or did not finish its reset.
    ResetStuck = 3,
    /// The controller cannot use 4 KiB pages.
    PageSizeUnsupported = 4,
    /// The controller wants scratchpad memory, which is not supported yet.
    ScratchpadUnsupported = 5,
    /// A lent page is above 4 GiB and the controller only reaches 32 bits.
    DmaOutOfReach = 6,
    /// Fewer than two pages were lent.
    NotEnoughPages = 7,
    /// The controller did not start running.
    RunStuck = 8,
}

/// Why a command, a port reset or a transfer failed.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum UsbError {
    /// No answer in time.
    Timeout,
    /// The controller answered with this completion code.
    Code(u8),
    /// The port has no device, or it did not come out of reset enabled.
    PortNotEnabled,
    /// The device stalled the request (it does not support it).
    Stalled,
    /// An answer that does not make sense (too short, wrong slot).
    BadAnswer,
}

/// What the controller reports about itself.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct ControllerInfo {
    pub version: u16,
    pub max_slots: u8,
    pub max_ports: u8,
    pub context_bytes: u16,
    pub firmware_handoff: bool,
}

/// One USB setup packet.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Setup {
    pub request_type: u8,
    pub request: u8,
    pub value: u16,
    pub index: u16,
    pub length: u16,
}

/// A running controller.
#[derive(Clone, Copy, Debug)]
pub struct Controller {
    op: u32,
    runtime: u32,
    doorbells: u32,
    pub info: ControllerInfo,
    command: Ring,
    events: EventRing,
    /// Events seen while waiting for something else (port changes).
    pub ignored_events: u32,
}

fn in_window(hw: &impl XhciHardware, offset: u32, bytes: u32) -> bool {
    offset
        .checked_add(bytes)
        .is_some_and(|end| end <= hw.window_bytes())
}

fn write64(hw: &mut impl XhciHardware, offset: u32, value: u64) {
    // Low half first, as the xHCI specification asks for 32-bit writes.
    hw.write32(offset, value as u32);
    hw.write32(offset + 4, (value >> 32) as u32);
}

/// Takes the controller from the firmware: sets "OS owned" in the USB legacy
/// support capability and turns off the firmware's SMIs. Returns whether
/// firmware had owned it. Gives up on a firmware that never lets go, after
/// [`HANDOFF_MICROS`], and carries on (as Linux does).
fn take_from_firmware(hw: &mut impl XhciHardware, extended: u32) -> bool {
    let mut offset = extended;
    let mut had_firmware = false;
    for _ in 0..64 {
        if offset == 0 || !in_window(hw, offset, 8) {
            break;
        }
        let header = hw.read32(offset);
        if header & 0xFF == XCAP_LEGACY {
            if header & LEGACY_BIOS_OWNED != 0 {
                had_firmware = true;
                hw.write32(offset, header | LEGACY_OS_OWNED);
                let released = wait_for(hw, HANDOFF_MICROS, |hw| {
                    hw.read32(offset) & LEGACY_BIOS_OWNED == 0
                });
                if !released {
                    let header = hw.read32(offset);
                    hw.write32(offset, (header & !LEGACY_BIOS_OWNED) | LEGACY_OS_OWNED);
                }
            }
            let control = hw.read32(offset + 4);
            hw.write32(offset + 4, (control & LEGACY_CTL_KEEP) | LEGACY_CTL_CLEAR);
            break;
        }
        let next = (header >> 8) & 0xFF;
        if next == 0 {
            break;
        }
        offset += next * 4;
    }
    had_firmware
}

impl Controller {
    /// Resets and starts the controller. On success it runs, with no device
    /// slots enabled and interrupts off.
    pub fn start(hw: &mut impl XhciHardware) -> Result<Self, StartError> {
        if hw.page_count() < FIRST_DEVICE_PAGE || !in_window(hw, 0, 0x20) {
            return Err(if hw.page_count() < FIRST_DEVICE_PAGE {
                StartError::NotEnoughPages
            } else {
                StartError::BadRegisters
            });
        }
        let length_version = hw.read32(CAP_LENGTH_VERSION);
        let cap_length = length_version & 0xFF;
        let params1 = hw.read32(CAP_HCSPARAMS1);
        let params2 = hw.read32(CAP_HCSPARAMS2);
        let cparams1 = hw.read32(CAP_HCCPARAMS1);
        let doorbells = hw.read32(CAP_DBOFF) & !0x3;
        let runtime = hw.read32(CAP_RTSOFF) & !0x1F;
        let max_slots = (params1 & 0xFF) as u8;
        let max_ports = (params1 >> 24) as u8;
        let op = cap_length;
        if cap_length < 0x20
            || max_slots == 0
            || max_ports == 0
            || !in_window(hw, op, OP_PORTS + PORT_STRIDE * u32::from(max_ports))
            || !in_window(hw, runtime, 0x40)
            || !in_window(hw, doorbells, 4 * (u32::from(MAX_SLOTS) + 1))
        {
            return Err(StartError::BadRegisters);
        }
        let info = ControllerInfo {
            version: (length_version >> 16) as u16,
            max_slots: max_slots.min(MAX_SLOTS),
            max_ports,
            context_bytes: if cparams1 & (1 << 2) != 0 { 64 } else { 32 },
            firmware_handoff: take_from_firmware(hw, ((cparams1 >> 16) & 0xFFFF) * 4),
        };
        let scratchpads = ((params2 >> 21) & 0x1F) << 5 | (params2 >> 27) & 0x1F;
        if scratchpads != 0 {
            return Err(StartError::ScratchpadUnsupported);
        }
        let reaches_64bit = cparams1 & 1 != 0;
        if !reaches_64bit
            && (0..hw.page_count()).any(|page| hw.page_physical(page) + PAGE_BYTES as u64 > 1 << 32)
        {
            return Err(StartError::DmaOutOfReach);
        }

        // Stop whatever the firmware left running, then reset.
        let command = hw.read32(op + OP_USBCMD);
        hw.write32(op + OP_USBCMD, command & !(USBCMD_RUN | USBCMD_INTERRUPTS));
        if !wait_for(hw, HALT_MICROS, |hw| {
            hw.read32(op + OP_USBSTS) & USBSTS_HALTED != 0
        }) {
            return Err(StartError::ResetStuck);
        }
        hw.write32(op + OP_USBCMD, USBCMD_RESET);
        if !wait_for(hw, RESET_MICROS, |hw| {
            hw.read32(op + OP_USBCMD) & USBCMD_RESET == 0
                && hw.read32(op + OP_USBSTS) & USBSTS_NOT_READY == 0
        }) {
            return Err(StartError::ResetStuck);
        }
        if hw.read32(op + OP_PAGESIZE) & 1 == 0 {
            return Err(StartError::PageSizeUnsupported);
        }

        let config = hw.read32(op + OP_CONFIG);
        hw.write32(op + OP_CONFIG, (config & !0xFF) | u32::from(info.max_slots));
        zero(
            hw,
            PAGE_CONTROLLER,
            DCBAA_OFFSET,
            ERST_OFFSET - DCBAA_OFFSET,
        );
        let base = hw.page_physical(PAGE_CONTROLLER);
        write64(hw, op + OP_DCBAAP, base + DCBAA_OFFSET as u64);

        let ring = Ring::new(hw, PAGE_CONTROLLER, COMMAND_RING_OFFSET, COMMAND_RING_TRBS);
        write64(hw, op + OP_CRCR, ring.physical(hw) | u64::from(CRCR_CYCLE));

        // One event ring segment, described by a one-entry table.
        zero(
            hw,
            PAGE_CONTROLLER,
            EVENT_RING_OFFSET,
            usize::from(EVENT_RING_TRBS) * TRB_BYTES,
        );
        let events = base + EVENT_RING_OFFSET as u64;
        hw.mem_write32(PAGE_CONTROLLER, ERST_OFFSET, events as u32);
        hw.mem_write32(PAGE_CONTROLLER, ERST_OFFSET + 4, (events >> 32) as u32);
        hw.mem_write32(PAGE_CONTROLLER, ERST_OFFSET + 8, u32::from(EVENT_RING_TRBS));
        hw.mem_write32(PAGE_CONTROLLER, ERST_OFFSET + 12, 0);
        hw.barrier();
        // Interrupter 0 with its interrupt enable off: events are polled.
        hw.write32(runtime + RT_IMAN, IMAN_PENDING);
        hw.write32(runtime + RT_ERSTSZ, 1);
        write64(hw, runtime + RT_ERDP, events);
        write64(hw, runtime + RT_ERSTBA, base + ERST_OFFSET as u64);

        hw.write32(op + OP_USBCMD, USBCMD_RUN);
        if !wait_for(hw, HALT_MICROS, |hw| {
            hw.read32(op + OP_USBSTS) & USBSTS_HALTED == 0
        }) {
            return Err(StartError::RunStuck);
        }
        Ok(Self {
            op,
            runtime,
            doorbells,
            info,
            command: ring,
            events: EventRing {
                dequeue: 0,
                cycle: true,
            },
            ignored_events: 0,
        })
    }

    /// Stops the controller (no more DMA). True once it has halted.
    pub fn stop(&mut self, hw: &mut impl XhciHardware) -> bool {
        let op = self.op;
        let command = hw.read32(op + OP_USBCMD);
        hw.write32(op + OP_USBCMD, command & !USBCMD_RUN);
        wait_for(hw, HALT_MICROS, |hw| {
            hw.read32(op + OP_USBSTS) & USBSTS_HALTED != 0
        })
    }

    pub fn ring_doorbell(&mut self, hw: &mut impl XhciHardware, slot: u8, target: u8) {
        hw.barrier();
        hw.write32(self.doorbells + 4 * u32::from(slot), u32::from(target));
    }

    /// Takes the next event, if the controller has written one.
    pub fn next_event(&mut self, hw: &mut impl XhciHardware) -> Option<Event> {
        let offset = EVENT_RING_OFFSET + usize::from(self.events.dequeue) * TRB_BYTES;
        let control = hw.mem_read32(PAGE_CONTROLLER, offset + 12);
        if (control & TRB_CYCLE != 0) != self.events.cycle {
            return None;
        }
        fence(Ordering::SeqCst);
        let trb = [
            hw.mem_read32(PAGE_CONTROLLER, offset),
            hw.mem_read32(PAGE_CONTROLLER, offset + 4),
            hw.mem_read32(PAGE_CONTROLLER, offset + 8),
            control,
        ];
        self.events.dequeue += 1;
        if self.events.dequeue == EVENT_RING_TRBS {
            self.events.dequeue = 0;
            self.events.cycle = !self.events.cycle;
        }
        Some(Event::from_trb(trb))
    }

    /// Tells the controller how far the event ring has been read.
    pub fn acknowledge_events(&mut self, hw: &mut impl XhciHardware) {
        let pointer = hw.page_physical(PAGE_CONTROLLER)
            + EVENT_RING_OFFSET as u64
            + u64::from(self.events.dequeue) * TRB_BYTES as u64;
        let erdp = self.runtime + RT_ERDP;
        hw.write32(erdp, pointer as u32 | ERDP_BUSY);
        hw.write32(erdp + 4, (pointer >> 32) as u32);
    }

    /// Waits for the first event `wanted` accepts; other events are counted
    /// in `ignored_events` and dropped.
    pub fn wait_event(
        &mut self,
        hw: &mut impl XhciHardware,
        micros: u64,
        mut wanted: impl FnMut(&Event) -> bool,
    ) -> Option<Event> {
        let start = hw.now_micros();
        for _ in 0..MAX_POLLS {
            while let Some(event) = self.next_event(hw) {
                self.acknowledge_events(hw);
                if wanted(&event) {
                    return Some(event);
                }
                self.ignored_events = self.ignored_events.saturating_add(1);
            }
            if hw.now_micros().wrapping_sub(start) >= micros {
                return None;
            }
            hw.pause();
        }
        None
    }

    /// Runs one command and returns its completion event.
    pub fn command(
        &mut self,
        hw: &mut impl XhciHardware,
        trb: [u32; 4],
    ) -> Result<Event, UsbError> {
        let address = self.command.push(hw, trb);
        self.ring_doorbell(hw, 0, 0);
        let event = self
            .wait_event(hw, COMMAND_MICROS, |event| {
                event.kind == TRB_COMMAND_COMPLETION && event.pointer == address
            })
            .ok_or(UsbError::Timeout)?;
        if event.code != CC_SUCCESS {
            return Err(UsbError::Code(event.code));
        }
        Ok(event)
    }

    pub fn enable_slot(&mut self, hw: &mut impl XhciHardware) -> Result<u8, UsbError> {
        let event = self.command(hw, [0, 0, 0, typed(TRB_ENABLE_SLOT)])?;
        if event.slot == 0 || event.slot > self.info.max_slots {
            return Err(UsbError::BadAnswer);
        }
        Ok(event.slot)
    }

    pub fn disable_slot(&mut self, hw: &mut impl XhciHardware, slot: u8) -> Result<(), UsbError> {
        self.command(
            hw,
            [0, 0, 0, typed(TRB_DISABLE_SLOT) | u32::from(slot) << 24],
        )?;
        self.set_device_context(hw, slot, 0);
        Ok(())
    }

    /// Points the device context table at a slot's device context (0: none).
    pub fn set_device_context(&mut self, hw: &mut impl XhciHardware, slot: u8, physical: u64) {
        let entry = DCBAA_OFFSET + usize::from(slot) * 8;
        hw.mem_write32(PAGE_CONTROLLER, entry, physical as u32);
        hw.mem_write32(PAGE_CONTROLLER, entry + 4, (physical >> 32) as u32);
    }

    /// Runs a command that takes the input context (Address Device,
    /// Configure Endpoint, Evaluate Context).
    pub fn context_command(
        &mut self,
        hw: &mut impl XhciHardware,
        kind: u32,
        slot: u8,
    ) -> Result<(), UsbError> {
        let input = hw.page_physical(PAGE_SHARED) + INPUT_CONTEXT_OFFSET as u64;
        self.command(
            hw,
            [
                input as u32,
                (input >> 32) as u32,
                0,
                typed(kind) | u32::from(slot) << 24,
            ],
        )?;
        Ok(())
    }

    /// Clears the input context and returns the byte offset of context
    /// `index` in it (0: input control, 1: slot, 2: endpoint 0, ...).
    pub fn clear_input_context(&self, hw: &mut impl XhciHardware) {
        zero(
            hw,
            PAGE_SHARED,
            INPUT_CONTEXT_OFFSET,
            33 * usize::from(self.info.context_bytes),
        );
    }

    pub fn input_context_offset(&self, index: usize) -> usize {
        INPUT_CONTEXT_OFFSET + index * usize::from(self.info.context_bytes)
    }

    fn port_register(&self, port: u8) -> u32 {
        self.op + OP_PORTS + PORT_STRIDE * u32::from(port - 1)
    }

    pub fn port_status(&self, hw: &mut impl XhciHardware, port: u8) -> u32 {
        hw.read32(self.port_register(port))
    }

    /// PORTSC with every bit that a write would act on cleared: enable
    /// (writing 1 disables), reset, link strobe and the change bits.
    pub const fn port_neutral(status: u32) -> u32 {
        status & !(PORT_ENABLED | PORT_RESET | PORT_LINK_STROBE | PORT_CHANGES)
    }

    /// Powers every port that is off (when the controller lets software
    /// switch port power). Returns whether any port had to be switched on.
    pub fn power_ports(&mut self, hw: &mut impl XhciHardware) -> bool {
        let mut switched = false;
        for port in 1..=self.info.max_ports {
            let status = self.port_status(hw, port);
            if status & PORT_POWER == 0 {
                hw.write32(
                    self.port_register(port),
                    Self::port_neutral(status) | PORT_POWER,
                );
                switched = true;
            }
        }
        switched
    }

    /// Resets a connected port (USB 2 ports start disabled; USB 3 ports
    /// that already trained are left alone) and returns the device's speed.
    pub fn reset_port(&mut self, hw: &mut impl XhciHardware, port: u8) -> Result<u8, UsbError> {
        let register = self.port_register(port);
        let status = hw.read32(register);
        if status & PORT_CONNECTED == 0 {
            return Err(UsbError::PortNotEnabled);
        }
        // Clear the "connect changed" flag so later changes are new ones.
        hw.write32(register, Self::port_neutral(status) | PORT_CONNECT_CHANGE);
        if status & PORT_ENABLED == 0 {
            let status = hw.read32(register);
            hw.write32(register, Self::port_neutral(status) | PORT_RESET);
            let done = wait_for(hw, PORT_RESET_MICROS, |hw| {
                let now = hw.read32(register);
                now & PORT_RESET == 0 && now & PORT_RESET_CHANGE != 0
            });
            let status = hw.read32(register);
            hw.write32(register, Self::port_neutral(status) | PORT_RESET_CHANGE);
            if !done {
                return Err(UsbError::Timeout);
            }
            // USB reset recovery time before the first request.
            delay(hw, 10_000);
        }
        let status = hw.read32(register);
        if status & PORT_CONNECTED == 0 || status & PORT_ENABLED == 0 {
            return Err(UsbError::PortNotEnabled);
        }
        Ok(((status >> PORT_SPEED_SHIFT) & 0xF) as u8)
    }

    /// After a stall on endpoint `dci` of `slot`: reset the endpoint and
    /// move its dequeue pointer past everything queued so far.
    pub fn recover_endpoint(
        &mut self,
        hw: &mut impl XhciHardware,
        slot: u8,
        dci: u8,
        ring: &Ring,
    ) -> Result<(), UsbError> {
        let target = u32::from(slot) << 24 | u32::from(dci) << 16;
        self.command(hw, [0, 0, 0, typed(TRB_RESET_ENDPOINT) | target])?;
        let pointer = ring.dequeue_pointer(hw);
        self.command(
            hw,
            [
                pointer as u32,
                (pointer >> 32) as u32,
                0,
                typed(TRB_SET_DEQUEUE) | target,
            ],
        )?;
        Ok(())
    }

    /// One control transfer on endpoint 0. Data (if any) goes to or comes
    /// from the shared buffer ([`BUFFER_OFFSET`]). Returns the bytes moved.
    pub fn control(
        &mut self,
        hw: &mut impl XhciHardware,
        slot: u8,
        ring: &mut Ring,
        setup: Setup,
    ) -> Result<u16, UsbError> {
        let length = setup.length.min(BUFFER_BYTES as u16);
        let data_in = setup.request_type & 0x80 != 0;
        let transfer_type = match (length, data_in) {
            (0, _) => 0,
            (_, false) => 2,
            (_, true) => 3,
        };
        let setup_trb = [
            u32::from(setup.request_type)
                | u32::from(setup.request) << 8
                | u32::from(setup.value) << 16,
            u32::from(setup.index) | u32::from(length) << 16,
            8,
            typed(TRB_SETUP) | TRB_IMMEDIATE | transfer_type << 16,
        ];
        ring.push(hw, setup_trb);
        let mut data_address = None;
        if length > 0 {
            let buffer = hw.page_physical(PAGE_SHARED) + BUFFER_OFFSET as u64;
            let direction = if data_in { TRB_DIR_IN } else { 0 };
            data_address = Some(ring.push(
                hw,
                [
                    buffer as u32,
                    (buffer >> 32) as u32,
                    u32::from(length),
                    typed(TRB_DATA) | TRB_SHORT_OK | direction,
                ],
            ));
        }
        // The status stage goes the other way from the data (IN if none).
        let status_direction = if length > 0 && data_in { 0 } else { TRB_DIR_IN };
        let status_address = ring.push(
            hw,
            [0, 0, 0, typed(TRB_STATUS) | TRB_IOC | status_direction],
        );
        self.ring_doorbell(hw, slot, 1);

        let mut moved = length;
        loop {
            let event = self
                .wait_event(hw, TRANSFER_MICROS, |event| {
                    event.kind == TRB_TRANSFER_EVENT && event.slot == slot && event.endpoint == 1
                })
                .ok_or(UsbError::Timeout)?;
            match event.code {
                CC_SHORT_PACKET if Some(event.pointer) == data_address => {
                    moved = length.saturating_sub(event.residual.min(u32::from(length)) as u16);
                }
                CC_SUCCESS | CC_SHORT_PACKET if event.pointer == status_address => {
                    return Ok(moved);
                }
                CC_SUCCESS | CC_SHORT_PACKET => {}
                CC_STALL => {
                    self.recover_endpoint(hw, slot, 1, ring)?;
                    return Err(UsbError::Stalled);
                }
                code => {
                    // Endpoint 0 halts on errors too; try to make it usable.
                    let _ = self.recover_endpoint(hw, slot, 1, ring);
                    return Err(UsbError::Code(code));
                }
            }
        }
    }
}
