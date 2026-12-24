//! DVD (and CD) drives on SATA, read-only, for live mode: is this the disc
//! the live session started from, and is it still there?
//!
//! Stage L4 of `docs/architecture/live-image.md`. Only in live mode, the
//! kernel maps the AHCI controller's registers and lends one DMA page. This
//! driver looks at every SATA port for a packet (ATAPI) device, sets up that
//! one port, and sends it SCSI commands as ATAPI packets: TEST UNIT READY,
//! REQUEST SENSE and one READ (10) of sector 16 (the ISO volume descriptor).
//! There is no write command in this driver. Hard disk ports are never
//! touched (only their signature and link state registers are read), so a
//! PC's own disks stay exactly as the firmware left them.
//!
//! When the disc holds the live image it becomes the boot medium
//! (`boot_medium.rs`). Then [`starstruck_rust_dvd_poll`] (from the idle
//! loop) asks the drive about twice a second whether its disc is still
//! there: one TEST UNIT READY, plus a REQUEST SENSE only when that fails.
//! "Medium not present" or "medium may have changed", or the drive itself
//! going away, is reported to the kernel once.
//!
//! Interrupts stay off; commands are polled with time limits, so a broken
//! drive never blocks boot or the desktop.

use core::cell::UnsafeCell;
use core::sync::atomic::{AtomicBool, Ordering};

use crate::drivers::boot_medium::{
    BOOT_MEDIUM, BootMedium, MEDIUM_DVD, PVD_CHECK_BYTES, is_live_image,
};
use crate::drivers::pic_pit::{HardwarePorts, PitClock, pit_read_count};

pub const PAGE_BYTES: usize = 4096;

// HBA registers.
const CAP: u32 = 0x00;
const CAP_S64A: u32 = 1 << 31;
const GHC: u32 = 0x04;
const GHC_AE: u32 = 1 << 31;
const PI: u32 = 0x0C;
/// Port registers start here, 0x80 bytes each.
pub const PORT_BASE: u32 = 0x100;
pub const PORT_STRIDE: u32 = 0x80;
pub const MAX_PORTS: u32 = 32;

// Port registers (offsets inside a port's block).
const PX_CLB: u32 = 0x00;
const PX_CLBU: u32 = 0x04;
const PX_FB: u32 = 0x08;
const PX_FBU: u32 = 0x0C;
const PX_IS: u32 = 0x10;
const PX_IE: u32 = 0x14;
const PX_CMD: u32 = 0x18;
const PX_TFD: u32 = 0x20;
const PX_SIG: u32 = 0x24;
const PX_SSTS: u32 = 0x28;
const PX_SERR: u32 = 0x30;
const PX_CI: u32 = 0x38;
const CMD_ST: u32 = 1 << 0;
const CMD_FRE: u32 = 1 << 4;
const CMD_FR: u32 = 1 << 14;
const CMD_CR: u32 = 1 << 15;
const TFD_ERR: u32 = 1 << 0;
const TFD_DRQ: u32 = 1 << 3;
const TFD_BSY: u32 = 1 << 7;
const IS_TFES: u32 = 1 << 30;
/// The signature an ATAPI (packet) device reports.
pub const SIG_ATAPI: u32 = 0xEB14_0101;
/// SSTS.DET: device present and link up.
const DET_PRESENT: u32 = 3;

// Layout of the one lent page: the 2 KiB data buffer first (whole disc
// sector), then the command list (one slot used), the received FIS area and
// the command table with its one PRD entry.
pub const DATA_OFFSET: usize = 0x000;
pub const DATA_BYTES: usize = 0x800;
pub const COMMAND_LIST_OFFSET: usize = 0x800;
pub const FIS_OFFSET: usize = 0x900;
pub const TABLE_OFFSET: usize = 0xA00;

// SCSI commands, as ATAPI packets.
pub const SCSI_TEST_UNIT_READY: u8 = 0x00;
pub const SCSI_REQUEST_SENSE: u8 = 0x03;
pub const SCSI_READ_10: u8 = 0x28;
const SENSE_BYTES: u32 = 18;
/// Additional sense codes that mean the disc is gone or was swapped.
pub const ASC_MEDIUM_NOT_PRESENT: u8 = 0x3A;
pub const ASC_MEDIUM_CHANGED: u8 = 0x28;

pub const STOP_MICROS: u64 = 500_000;
pub const COMMAND_MICROS: u64 = 1_000_000;
pub const READY_TRIES: u32 = 6;
/// How often the poll asks the drive about its disc.
pub const CHECK_EVERY_MICROS: u64 = 500_000;
const MAX_POLLS: u32 = 4_000_000;

/// Registers, the lent page and a clock.
pub trait AhciHardware {
    fn read32(&mut self, offset: u32) -> u32;
    fn write32(&mut self, offset: u32, value: u32);
    fn page_physical(&self) -> u64;
    fn mem_read32(&mut self, offset: usize) -> u32;
    fn mem_write32(&mut self, offset: usize, value: u32);
    fn now_micros(&mut self) -> u64;
    fn pause(&mut self) {
        core::hint::spin_loop();
    }
}

fn wait_for<H: AhciHardware>(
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
            return done(hw);
        }
        hw.pause();
    }
    done(hw)
}

/// Why a packet command failed.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum CommandError {
    /// No answer in time.
    Timeout,
    /// The drive answered "check condition" with this sense key.
    Check(u8),
}

/// One SATA port with a packet device, set up and running.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Drive {
    pub port: u8,
    /// The disc in it holds the live image (it is the boot medium).
    pub boot_disc: bool,
    /// The disc was seen gone (reported once).
    pub gone: bool,
    pub last_check: u64,
}

fn port_register(port: u8, register: u32) -> u32 {
    PORT_BASE + PORT_STRIDE * u32::from(port) + register
}

fn link_up(hw: &mut impl AhciHardware, port: u8) -> bool {
    hw.read32(port_register(port, PX_SSTS)) & 0xF == DET_PRESENT
}

/// Stops a port's command engine and FIS receive. True once both stopped.
fn stop_port(hw: &mut impl AhciHardware, port: u8) -> bool {
    let cmd = port_register(port, PX_CMD);
    let value = hw.read32(cmd);
    hw.write32(cmd, value & !CMD_ST);
    if !wait_for(hw, STOP_MICROS, |hw| hw.read32(cmd) & CMD_CR == 0) {
        return false;
    }
    let value = hw.read32(cmd);
    hw.write32(cmd, value & !CMD_FRE);
    wait_for(hw, STOP_MICROS, |hw| hw.read32(cmd) & CMD_FR == 0)
}

/// Points the port at the lent page and starts it (interrupts off).
fn start_port(hw: &mut impl AhciHardware, port: u8) -> bool {
    if !stop_port(hw, port) {
        return false;
    }
    let base = hw.page_physical();
    for offset in (COMMAND_LIST_OFFSET..PAGE_BYTES).step_by(4) {
        hw.mem_write32(offset, 0);
    }
    let list = base + COMMAND_LIST_OFFSET as u64;
    let fis = base + FIS_OFFSET as u64;
    hw.write32(port_register(port, PX_CLB), list as u32);
    hw.write32(port_register(port, PX_CLBU), (list >> 32) as u32);
    hw.write32(port_register(port, PX_FB), fis as u32);
    hw.write32(port_register(port, PX_FBU), (fis >> 32) as u32);
    hw.write32(port_register(port, PX_IE), 0);
    hw.write32(port_register(port, PX_SERR), u32::MAX);
    hw.write32(port_register(port, PX_IS), u32::MAX);
    let cmd = port_register(port, PX_CMD);
    let value = hw.read32(cmd);
    hw.write32(cmd, value | CMD_FRE);
    let tfd = port_register(port, PX_TFD);
    if !wait_for(hw, COMMAND_MICROS, |hw| {
        hw.read32(tfd) & (TFD_BSY | TFD_DRQ) == 0
    }) {
        let _ = stop_port(hw, port);
        return false;
    }
    let value = hw.read32(cmd);
    hw.write32(cmd, value | CMD_ST);
    true
}

/// Sends one 12-byte ATAPI packet; `data_in` bytes (even, at most
/// [`DATA_BYTES`]) come back into the data buffer by DMA.
pub fn packet(
    hw: &mut impl AhciHardware,
    port: u8,
    cdb: &[u8; 12],
    data_in: u32,
) -> Result<(), CommandError> {
    let data_in = data_in.min(DATA_BYTES as u32) & !1;
    let base = hw.page_physical();
    let table = base + TABLE_OFFSET as u64;
    // Command header: 5-dword FIS, ATAPI, read, one PRD entry if data.
    let entries = u32::from(data_in != 0);
    hw.mem_write32(COMMAND_LIST_OFFSET, 5 | 1 << 5 | entries << 16);
    hw.mem_write32(COMMAND_LIST_OFFSET + 4, 0);
    hw.mem_write32(COMMAND_LIST_OFFSET + 8, table as u32);
    hw.mem_write32(COMMAND_LIST_OFFSET + 12, (table >> 32) as u32);
    // Host-to-device register FIS: PACKET, DMA when there is data.
    let features = u32::from(data_in != 0);
    hw.mem_write32(TABLE_OFFSET, 0x27 | 0x80 << 8 | 0xA0 << 16 | features << 24);
    // Byte count limit (LBA mid/high) for PIO; harmless with DMA.
    hw.mem_write32(TABLE_OFFSET + 4, (DATA_BYTES as u32) << 8);
    for offset in (8..0x40).step_by(4) {
        hw.mem_write32(TABLE_OFFSET + offset, 0);
    }
    for (index, chunk) in cdb.chunks(4).enumerate() {
        let word = u32::from_le_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]);
        hw.mem_write32(TABLE_OFFSET + 0x40 + index * 4, word);
    }
    hw.mem_write32(TABLE_OFFSET + 0x4C, 0);
    let buffer = base + DATA_OFFSET as u64;
    hw.mem_write32(TABLE_OFFSET + 0x80, buffer as u32);
    hw.mem_write32(TABLE_OFFSET + 0x84, (buffer >> 32) as u32);
    hw.mem_write32(TABLE_OFFSET + 0x88, 0);
    hw.mem_write32(TABLE_OFFSET + 0x8C, data_in.saturating_sub(1));

    let is = port_register(port, PX_IS);
    hw.write32(is, u32::MAX);
    core::sync::atomic::fence(Ordering::SeqCst);
    let ci = port_register(port, PX_CI);
    hw.write32(ci, 1);
    let mut failed = false;
    let finished = wait_for(hw, COMMAND_MICROS, |hw| {
        if hw.read32(is) & IS_TFES != 0 {
            failed = true;
            return true;
        }
        hw.read32(ci) & 1 == 0
    });
    let tfd = hw.read32(port_register(port, PX_TFD));
    if !finished {
        // Restart the port so the next command finds it idle.
        let _ = start_port(hw, port);
        return Err(CommandError::Timeout);
    }
    if failed || tfd & TFD_ERR != 0 {
        // ATAPI: the error register's high nibble is the sense key.
        let sense_key = ((tfd >> 12) & 0xF) as u8;
        // A task file error stops the command engine; start it again.
        let _ = start_port(hw, port);
        return Err(CommandError::Check(sense_key));
    }
    Ok(())
}

fn read_data(hw: &mut impl AhciHardware, offset: usize, out: &mut [u8]) {
    for (index, byte) in out.iter_mut().enumerate() {
        let at = DATA_OFFSET + offset + index;
        *byte = (hw.mem_read32(at & !3) >> ((at & 3) * 8)) as u8;
    }
}

/// Additional sense code of the last failure, from REQUEST SENSE.
fn sense_code(hw: &mut impl AhciHardware, port: u8) -> Option<u8> {
    let mut cdb = [0u8; 12];
    cdb[0] = SCSI_REQUEST_SENSE;
    cdb[4] = SENSE_BYTES as u8;
    packet(hw, port, &cdb, SENSE_BYTES).ok()?;
    let mut sense = [0u8; SENSE_BYTES as usize];
    read_data(hw, 0, &mut sense);
    Some(sense[12])
}

/// True when the disc is ready; false when it is gone or was swapped. Other
/// answers (a reset, a passing error) count as "still there".
pub fn disc_present(hw: &mut impl AhciHardware, port: u8) -> bool {
    if !link_up(hw, port) {
        return false;
    }
    match packet(hw, port, &[SCSI_TEST_UNIT_READY; 12], 0) {
        Ok(()) => true,
        Err(CommandError::Timeout) => true,
        Err(CommandError::Check(_)) => !matches!(
            sense_code(hw, port),
            Some(ASC_MEDIUM_NOT_PRESENT | ASC_MEDIUM_CHANGED)
        ),
    }
}

/// Reads sector 16 of the disc and says whether it is the live image.
fn holds_live_image(hw: &mut impl AhciHardware, port: u8) -> bool {
    let mut ready = false;
    for _ in 0..READY_TRIES {
        match packet(hw, port, &[SCSI_TEST_UNIT_READY; 12], 0) {
            Ok(()) => {
                ready = true;
                break;
            }
            Err(CommandError::Timeout) => return false,
            // A fresh drive first reports "reset" or "becoming ready".
            Err(CommandError::Check(_)) => {
                if sense_code(hw, port) == Some(ASC_MEDIUM_NOT_PRESENT) {
                    return false;
                }
            }
        }
    }
    if !ready {
        return false;
    }
    let mut cdb = [0u8; 12];
    cdb[0] = SCSI_READ_10;
    cdb[2..6].copy_from_slice(&16u32.to_be_bytes());
    cdb[7..9].copy_from_slice(&1u16.to_be_bytes());
    if packet(hw, port, &cdb, DATA_BYTES as u32).is_err() {
        return false;
    }
    let mut descriptor = [0u8; PVD_CHECK_BYTES];
    read_data(hw, 0, &mut descriptor);
    is_live_image(&descriptor)
}

/// What start-up found. Shared with C as `struct starstruck_dvd_report`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct DvdReport {
    /// SATA ports the controller has.
    pub ports: u32,
    /// Packet (DVD/CD) drives seen.
    pub drives: u32,
    /// 1 when a drive's disc holds the live image; the drive keeps
    /// running and the page stays lent.
    pub running: u32,
    /// That drive's SATA port.
    pub port: u32,
}

const _: () = assert!(core::mem::size_of::<DvdReport>() == 16);

/// Looks for a DVD drive whose disc holds the live image. Returns it when
/// found (and claimed); every other port is left as it was.
pub fn start(
    hw: &mut impl AhciHardware,
    report: &mut DvdReport,
    medium: &BootMedium,
) -> Option<Drive> {
    *report = DvdReport::default();
    if !medium.live() {
        return None;
    }
    let cap = hw.read32(CAP);
    if hw.page_physical() >> 32 != 0 && cap & CAP_S64A == 0 {
        return None;
    }
    let ghc = hw.read32(GHC);
    if ghc & GHC_AE == 0 {
        hw.write32(GHC, ghc | GHC_AE);
    }
    let implemented = hw.read32(PI);
    report.ports = implemented.count_ones();
    for port in 0..MAX_PORTS as u8 {
        if implemented & (1 << port) == 0
            || !link_up(hw, port)
            || hw.read32(port_register(port, PX_SIG)) != SIG_ATAPI
        {
            continue;
        }
        report.drives += 1;
        if !start_port(hw, port) {
            continue;
        }
        if holds_live_image(hw, port) && medium.claim(MEDIUM_DVD, port) {
            report.running = 1;
            report.port = u32::from(port);
            let now = hw.now_micros();
            return Some(Drive {
                port,
                boot_disc: true,
                gone: false,
                last_check: now,
            });
        }
        // Not ours: stop the port again; its old pointers are gone, which
        // is fine for a drive nothing else uses.
        let _ = stop_port(hw, port);
    }
    None
}

impl Drive {
    /// About twice a second: is the boot disc still there? Returns true the
    /// one time it is seen gone.
    pub fn poll(&mut self, hw: &mut impl AhciHardware, medium: &BootMedium) -> bool {
        if self.gone || !self.boot_disc {
            return false;
        }
        let now = hw.now_micros();
        if now.wrapping_sub(self.last_check) < CHECK_EVERY_MICROS {
            return false;
        }
        self.last_check = now;
        if disc_present(hw, self.port) {
            return false;
        }
        self.gone = true;
        let _ = stop_port(hw, self.port);
        medium.gone(MEDIUM_DVD, self.port)
    }
}

/// What the kernel lends. Shared with C as `struct starstruck_dvd_mmio`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct DvdMmio {
    /// Virtual address of the AHCI registers (BAR5), mapped uncached.
    pub registers: u64,
    pub register_bytes: u32,
    pub reserved: u32,
    /// One zeroed, page-aligned page the controller can reach.
    pub page_virtual: u64,
    pub page_physical: u64,
}

const _: () = assert!(core::mem::size_of::<DvdMmio>() == 32);

struct KernelAhci {
    mmio: DvdMmio,
    clock: Option<PitClock>,
}

impl AhciHardware for KernelAhci {
    fn read32(&mut self, offset: u32) -> u32 {
        if !offset.is_multiple_of(4) || offset.saturating_add(4) > self.mmio.register_bytes {
            return u32::MAX;
        }
        // SAFETY: inside the mapped, uncached register window (checked).
        unsafe {
            core::ptr::read_volatile((self.mmio.registers as usize + offset as usize) as *const u32)
        }
    }
    fn write32(&mut self, offset: u32, value: u32) {
        if !offset.is_multiple_of(4) || offset.saturating_add(4) > self.mmio.register_bytes {
            return;
        }
        // SAFETY: as above.
        unsafe {
            core::ptr::write_volatile(
                (self.mmio.registers as usize + offset as usize) as *mut u32,
                value,
            )
        }
    }
    fn page_physical(&self) -> u64 {
        self.mmio.page_physical
    }
    fn mem_read32(&mut self, offset: usize) -> u32 {
        if !offset.is_multiple_of(4) || offset + 4 > PAGE_BYTES {
            return 0;
        }
        // SAFETY: a word inside the lent, mapped page (checked).
        unsafe {
            core::ptr::read_volatile((self.mmio.page_virtual as usize + offset) as *const u32)
        }
    }
    fn mem_write32(&mut self, offset: usize, value: u32) {
        if !offset.is_multiple_of(4) || offset + 4 > PAGE_BYTES {
            return;
        }
        // SAFETY: as above.
        unsafe {
            core::ptr::write_volatile(
                (self.mmio.page_virtual as usize + offset) as *mut u32,
                value,
            )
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

struct DriveSlot {
    drive: UnsafeCell<Option<(KernelAhci, Drive)>>,
    busy: AtomicBool,
}

// SAFETY: every access goes through `enter`, which lets one caller in.
unsafe impl Sync for DriveSlot {}

static DRIVE: DriveSlot = DriveSlot {
    drive: UnsafeCell::new(None),
    busy: AtomicBool::new(false),
};

impl DriveSlot {
    fn enter<R>(&'static self, f: impl FnOnce(&mut Option<(KernelAhci, Drive)>) -> R) -> Option<R> {
        if self
            .busy
            .compare_exchange(false, true, Ordering::Acquire, Ordering::Relaxed)
            .is_err()
        {
            return None;
        }
        // SAFETY: `busy` gives this call sole access until it is cleared.
        let result = f(unsafe { &mut *self.drive.get() });
        self.busy.store(false, Ordering::Release);
        Some(result)
    }
}

/// C entry point: in live mode, look for the DVD drive holding the live
/// image. Returns 1 when one was found: it keeps running and the page
/// stays lent. 0 otherwise: nothing runs, the page can be freed.
///
/// # Safety
///
/// `mmio` must be null or describe an uncached mapping of the AHCI
/// registers and a lent page that stays mapped while the drive runs, with
/// bus mastering on and the PCI interrupt line masked. `report` must be
/// null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_dvd_start(
    mmio: *const DvdMmio,
    report: *mut DvdReport,
) -> u32 {
    if mmio.is_null() || report.is_null() {
        return 0;
    }
    // SAFETY: checked non-null; the caller guarantees both are valid.
    let (mmio, report) = unsafe { (mmio.read(), &mut *report) };
    *report = DvdReport::default();
    if mmio.registers == 0
        || mmio.register_bytes < PORT_BASE + PORT_STRIDE
        || mmio.page_virtual == 0
        || !mmio.page_virtual.is_multiple_of(PAGE_BYTES as u64)
        || !mmio.page_physical.is_multiple_of(PAGE_BYTES as u64)
    {
        return 0;
    }
    DRIVE
        .enter(|slot| {
            if slot.is_some() {
                return 0;
            }
            let mut hw = KernelAhci { mmio, clock: None };
            match start(&mut hw, report, &BOOT_MEDIUM) {
                Some(drive) => {
                    *slot = Some((hw, drive));
                    1
                }
                None => 0,
            }
        })
        .unwrap_or(0)
}

/// C entry point, from the idle loop with interrupts off: checks the boot
/// disc about twice a second. Returns 1 the one time it is seen gone.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_dvd_poll() -> u32 {
    DRIVE
        .enter(|slot| match slot.as_mut() {
            Some((hw, drive)) => u32::from(drive.poll(hw, &BOOT_MEDIUM)),
            None => 0,
        })
        .unwrap_or(0)
}

#[cfg(test)]
mod tests {
    extern crate std;

    use std::vec;
    use std::vec::Vec;

    use super::*;
    use crate::drivers::boot_medium::MEDIUM_NONE;

    const SIG_DISK: u32 = 0x0000_0101;

    /// An AHCI controller in memory with ports like QEMU's ICH9: a hard disk
    /// or a DVD drive, and the drive's disc (2048-byte sectors).
    struct FakeAhci {
        ports: Vec<(u32, Option<Vec<u8>>)>,
        regs: [u32; 0x1100 / 4],
        page: Vec<u8>,
        now: u64,
        /// Pending sense data: (key, asc), reported once per failure.
        sense: Vec<(u8, u8)>,
        /// Unit attentions the drive reports before it is ready.
        attentions: u32,
        /// Packets seen per port: (port, opcode).
        packets: Vec<(u8, u8)>,
        /// Ports whose registers were written (hard disks must stay untouched).
        written_ports: Vec<u8>,
        errors: Vec<&'static str>,
    }

    impl FakeAhci {
        fn new(ports: Vec<(u32, Option<Vec<u8>>)>) -> Self {
            let mut fake = Self {
                regs: [0; 0x1100 / 4],
                ports,
                page: vec![0; PAGE_BYTES],
                now: 0,
                sense: Vec::new(),
                attentions: 1,
                packets: Vec::new(),
                written_ports: Vec::new(),
                errors: Vec::new(),
            };
            fake.regs[(CAP / 4) as usize] = CAP_S64A | 5;
            fake.regs[(PI / 4) as usize] = (1 << fake.ports.len()) - 1;
            for port in 0..fake.ports.len() {
                let sig = fake.ports[port].0;
                fake.set(port as u8, PX_SIG, sig);
                fake.set(port as u8, PX_SSTS, if sig == 0 { 0 } else { 0x113 });
                // Firmware left the port running.
                fake.set(port as u8, PX_CMD, CMD_ST | CMD_FRE | CMD_CR | CMD_FR);
                fake.set(port as u8, PX_TFD, 0x50);
            }
            fake
        }

        fn get(&self, port: u8, register: u32) -> u32 {
            self.regs[(port_register(port, register) / 4) as usize]
        }

        fn set(&mut self, port: u8, register: u32, value: u32) {
            self.regs[(port_register(port, register) / 4) as usize] = value;
        }

        fn eject(&mut self, port: u8) {
            self.ports[usize::from(port)].1 = None;
        }

        fn unplug(&mut self, port: u8) {
            self.set(port, PX_SSTS, 0);
        }

        fn word(&self, offset: usize) -> u32 {
            u32::from_le_bytes(self.page[offset..offset + 4].try_into().unwrap())
        }

        fn run_command(&mut self, port: u8) {
            if self.get(port, PX_CMD) & (CMD_ST | CMD_FRE) != CMD_ST | CMD_FRE {
                self.errors.push("command issued on a stopped port");
                return;
            }
            let base = self.page_physical();
            let list = u64::from(self.get(port, PX_CLB)) | u64::from(self.get(port, PX_CLBU)) << 32;
            if list != base + COMMAND_LIST_OFFSET as u64 {
                self.errors.push("command list not in the lent page");
                return;
            }
            let header = self.word(COMMAND_LIST_OFFSET);
            let table = u64::from(self.word(COMMAND_LIST_OFFSET + 8))
                | u64::from(self.word(COMMAND_LIST_OFFSET + 12)) << 32;
            if header & 0x1F != 5 || header & (1 << 5) == 0 || header & (1 << 6) != 0 {
                self.errors.push("not a 5-dword ATAPI read command");
            }
            let fis = self.word(TABLE_OFFSET);
            if table != base + TABLE_OFFSET as u64 || fis & 0xFFFFFF != 0xA08027 {
                self.errors.push("not a PACKET register FIS");
            }
            let cdb: Vec<u8> = self.page[TABLE_OFFSET + 0x40..TABLE_OFFSET + 0x4C].to_vec();
            self.packets.push((port, cdb[0]));
            let disc = self.ports[usize::from(port)].1.clone();
            let entries = header >> 16;
            let fail = |fake: &mut Self, key: u8, asc: u8| {
                fake.sense.push((key, asc));
                fake.set(port, PX_TFD, u32::from(key) << 12 | 0x51);
                fake.set(port, PX_IS, IS_TFES);
                // A task file error stops the command engine.
                let cmd = fake.get(port, PX_CMD);
                fake.set(port, PX_CMD, cmd & !(CMD_ST | CMD_CR));
            };
            let data: Option<Vec<u8>> = match cdb[0] {
                SCSI_TEST_UNIT_READY => match disc {
                    None => {
                        fail(self, 2, ASC_MEDIUM_NOT_PRESENT);
                        return;
                    }
                    Some(_) if self.attentions > 0 => {
                        self.attentions -= 1;
                        fail(self, 6, 0x29);
                        return;
                    }
                    Some(_) => None,
                },
                SCSI_REQUEST_SENSE => {
                    let (key, asc) = self.sense.pop().unwrap_or((0, 0));
                    let mut sense = vec![0u8; 18];
                    sense[0] = 0x70;
                    sense[2] = key;
                    sense[12] = asc;
                    Some(sense)
                }
                SCSI_READ_10 => {
                    let lba = u32::from_be_bytes([cdb[2], cdb[3], cdb[4], cdb[5]]) as usize;
                    match disc {
                        Some(d) if (lba + 1) * 2048 <= d.len() => {
                            Some(d[lba * 2048..(lba + 1) * 2048].to_vec())
                        }
                        _ => {
                            fail(self, 2, ASC_MEDIUM_NOT_PRESENT);
                            return;
                        }
                    }
                }
                _ => {
                    self.errors
                        .push("a command the read-only driver must not send");
                    fail(self, 5, 0x20);
                    return;
                }
            };
            if let Some(data) = data {
                if entries != 1 || fis >> 24 & 1 != 1 {
                    self.errors.push("data command without DMA or PRD entry");
                }
                let buffer = u64::from(self.word(TABLE_OFFSET + 0x80))
                    | u64::from(self.word(TABLE_OFFSET + 0x84)) << 32;
                let count = (self.word(TABLE_OFFSET + 0x8C) & 0x3F_FFFF) as usize + 1;
                if buffer != base + DATA_OFFSET as u64 || count < data.len() {
                    self.errors.push("PRD does not cover the answer");
                    return;
                }
                self.page[DATA_OFFSET..DATA_OFFSET + data.len()].copy_from_slice(&data);
            }
            self.set(port, PX_TFD, 0x50);
        }
    }

    impl AhciHardware for FakeAhci {
        fn read32(&mut self, offset: u32) -> u32 {
            self.regs[(offset / 4) as usize]
        }
        fn write32(&mut self, offset: u32, value: u32) {
            if offset < PORT_BASE {
                if offset == GHC {
                    self.regs[(GHC / 4) as usize] = value;
                }
                return;
            }
            let port = ((offset - PORT_BASE) / PORT_STRIDE) as u8;
            let register = (offset - PORT_BASE) % PORT_STRIDE;
            if !self.written_ports.contains(&port) {
                self.written_ports.push(port);
            }
            match register {
                PX_CMD => {
                    let mut value = value & !(CMD_CR | CMD_FR);
                    if value & CMD_ST != 0 {
                        value |= CMD_CR;
                    }
                    if value & CMD_FRE != 0 {
                        value |= CMD_FR;
                    }
                    self.set(port, PX_CMD, value);
                }
                PX_IS | PX_SERR => {
                    let old = self.get(port, register);
                    self.set(port, register, old & !value);
                }
                PX_CI => {
                    if value & 1 != 0 {
                        self.run_command(port);
                    }
                }
                _ => self.set(port, register, value),
            }
        }
        fn page_physical(&self) -> u64 {
            0x8000_0000
        }
        fn mem_read32(&mut self, offset: usize) -> u32 {
            self.word(offset)
        }
        fn mem_write32(&mut self, offset: usize, value: u32) {
            self.page[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
        }
        fn now_micros(&mut self) -> u64 {
            self.now += 10;
            self.now
        }
    }

    fn disc(name: &[u8]) -> Vec<u8> {
        let mut image = vec![0u8; 20 * 2048];
        let d = &mut image[16 * 2048..17 * 2048];
        d[0] = 1;
        d[1..6].copy_from_slice(b"CD001");
        d[6] = 1;
        d[40..72].fill(b' ');
        d[40..40 + name.len()].copy_from_slice(name);
        image
    }

    fn live() -> BootMedium {
        let medium = BootMedium::new();
        medium.set_live(true);
        medium
    }

    #[test]
    fn finds_the_live_disc_and_reports_the_eject_once() {
        let medium = live();
        let mut fake = FakeAhci::new(vec![
            (SIG_DISK, None),
            (SIG_ATAPI, Some(disc(b"STARSTRUCKOS"))),
        ]);
        let mut report = DvdReport::default();
        let mut drive = start(&mut fake, &mut report, &medium).expect("the boot disc");
        assert_eq!(
            report,
            DvdReport {
                ports: 2,
                drives: 1,
                running: 1,
                port: 1
            }
        );
        assert_eq!(medium.claimed(), (MEDIUM_DVD, 1));
        assert_eq!(fake.errors, Vec::<&str>::new());
        // The hard disk on port 0 was never written to, not even its registers.
        assert_eq!(fake.written_ports, vec![1]);
        // Reset reported first, then ready, then the one read.
        assert_eq!(
            fake.packets,
            vec![(1, 0x00), (1, 0x03), (1, 0x00), (1, 0x28)]
        );

        // Too soon: nothing is asked.
        fake.packets.clear();
        assert!(!drive.poll(&mut fake, &medium));
        assert!(fake.packets.is_empty());
        fake.now += CHECK_EVERY_MICROS;
        assert!(!drive.poll(&mut fake, &medium));
        assert_eq!(fake.packets, vec![(1, 0x00)]);

        fake.eject(1);
        fake.now += CHECK_EVERY_MICROS;
        assert!(drive.poll(&mut fake, &medium));
        assert!(medium.removed());
        fake.now += CHECK_EVERY_MICROS;
        assert!(!drive.poll(&mut fake, &medium));
        assert_eq!(fake.errors, Vec::<&str>::new());
    }

    #[test]
    fn a_passing_unit_attention_is_not_an_eject() {
        let medium = live();
        let mut fake = FakeAhci::new(vec![(SIG_ATAPI, Some(disc(b"STARSTRUCKOS")))]);
        let mut report = DvdReport::default();
        let mut drive = start(&mut fake, &mut report, &medium).unwrap();
        fake.attentions = 1; // a bus reset, say
        fake.now += CHECK_EVERY_MICROS;
        assert!(!drive.poll(&mut fake, &medium));
        assert!(!medium.removed());
        fake.now += CHECK_EVERY_MICROS;
        assert!(!drive.poll(&mut fake, &medium));
        assert!(!medium.removed());
    }

    #[test]
    fn a_drive_that_disappears_counts_as_removed() {
        let medium = live();
        let mut fake = FakeAhci::new(vec![(SIG_ATAPI, Some(disc(b"STARSTRUCKOS")))]);
        let mut report = DvdReport::default();
        let mut drive = start(&mut fake, &mut report, &medium).unwrap();
        fake.unplug(0);
        fake.now += CHECK_EVERY_MICROS;
        assert!(drive.poll(&mut fake, &medium));
    }

    #[test]
    fn other_discs_empty_drives_and_normal_boots_are_left_alone() {
        for (medium, ports) in [
            (live(), vec![(SIG_ATAPI, Some(disc(b"FAMILY PHOTOS")))]),
            (live(), vec![(SIG_ATAPI, None)]),
            (live(), vec![(SIG_DISK, None), (0, None)]),
            (
                BootMedium::new(),
                vec![(SIG_ATAPI, Some(disc(b"STARSTRUCKOS")))],
            ),
        ] {
            let mut fake = FakeAhci::new(ports);
            let mut report = DvdReport::default();
            assert!(start(&mut fake, &mut report, &medium).is_none());
            assert_eq!(report.running, 0);
            assert_eq!(medium.claimed(), (MEDIUM_NONE, 0));
            assert_eq!(fake.errors, Vec::<&str>::new());
            if !medium.live() {
                assert!(fake.packets.is_empty());
                assert!(fake.written_ports.is_empty());
            }
            // Ports that were set up and are not ours are stopped again.
            for (port, _) in fake.packets.iter() {
                assert_eq!(fake.get(*port, PX_CMD) & (CMD_ST | CMD_FRE), 0);
            }
        }
    }

    #[test]
    fn a_second_live_medium_does_not_take_over() {
        let medium = live();
        assert!(medium.claim(crate::drivers::boot_medium::MEDIUM_USB_STICK, 5));
        let mut fake = FakeAhci::new(vec![(SIG_ATAPI, Some(disc(b"STARSTRUCKOS")))]);
        let mut report = DvdReport::default();
        assert!(start(&mut fake, &mut report, &medium).is_none());
        assert_eq!(fake.get(0, PX_CMD) & CMD_ST, 0);
    }

    #[test]
    fn c_entry_points_refuse_bad_arguments() {
        let mut report = DvdReport::default();
        // SAFETY: null and empty descriptions are refused before any use.
        unsafe {
            assert_eq!(starstruck_rust_dvd_start(core::ptr::null(), &mut report), 0);
            let mmio = DvdMmio::default();
            assert_eq!(starstruck_rust_dvd_start(&mmio, core::ptr::null_mut()), 0);
            assert_eq!(starstruck_rust_dvd_start(&mmio, &mut report), 0);
        }
        assert_eq!(starstruck_rust_dvd_poll(), 0);
    }
}
