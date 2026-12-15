//! Intel High Definition Audio: starting the controller and talking to codecs.
//!
//! Step 3 of `docs/architecture/audio.md`. The controller is taken out of
//! reset, its two command rings are set up in one DMA page (CORB: commands
//! out, RIRB: answers back), every codec that answered is read, and the
//! controller is put back into reset. Only "get" commands are sent, so no
//! codec setting changes and no sound plays.
//!
//! Everything waits by polling with a fixed budget (no interrupts, no
//! timer), and every wait gives up quietly: a controller that misbehaves
//! means no sound, never a stuck boot.

use crate::drivers::hda_codec::{self, CodecBus, Endpoint, EndpointList, MAX_ENDPOINTS};

// Register offsets from the HD Audio specification.
pub const REG_GCAP: u16 = 0x00;
pub const REG_VMIN: u16 = 0x02;
pub const REG_VMAJ: u16 = 0x03;
pub const REG_GCTL: u16 = 0x08;
pub const REG_STATESTS: u16 = 0x0E;
pub const REG_CORBLBASE: u16 = 0x40;
pub const REG_CORBUBASE: u16 = 0x44;
pub const REG_CORBWP: u16 = 0x48;
pub const REG_CORBRP: u16 = 0x4A;
pub const REG_CORBCTL: u16 = 0x4C;
pub const REG_CORBSIZE: u16 = 0x4E;
pub const REG_RIRBLBASE: u16 = 0x50;
pub const REG_RIRBUBASE: u16 = 0x54;
pub const REG_RIRBWP: u16 = 0x58;
pub const REG_RINTCNT: u16 = 0x5A;
pub const REG_RIRBCTL: u16 = 0x5C;
pub const REG_RIRBSTS: u16 = 0x5D;
pub const REG_RIRBSIZE: u16 = 0x5E;

const GCTL_CRST: u32 = 1 << 0;
const STATESTS_MASK: u16 = 0x7FFF;
const RING_RUN: u8 = 1 << 1;
/// RIRBCTL: raise the "answer ready" flag. QEMU sets the flag only with this
/// on, and holds back further commands until the flag is cleared. No CPU
/// interrupt follows: the controller's global interrupt enable stays off and
/// the kernel masks the PCI interrupt line.
const RIRB_RESPONSE_FLAG: u8 = 1 << 0;
const CORBRP_RESET: u16 = 1 << 15;
const RIRBWP_RESET: u16 = 1 << 15;
/// Size register: capability bit for 256 entries, and the value selecting it.
const RING_SIZE_CAP_256: u8 = 1 << 6;
const RING_SIZE_256: u8 = 0x2;
/// RIRBSTS: response interrupt flag and overrun flag (write 1 to clear).
const RIRBSTS_CLEAR: u8 = 0x5;
/// RIRB extended answer: set for unsolicited answers (jack plugged and so on).
const RIRB_EX_UNSOLICITED: u32 = 1 << 4;

/// Where the rings sit in the one DMA page. CORB: 256 x 4 bytes. RIRB:
/// 256 x 8 bytes. Both must be 128-byte aligned; a page start is.
pub const CORB_OFFSET: u64 = 0;
pub const RIRB_OFFSET: u64 = 1024;
pub const DMA_BYTES: u64 = 4096;

/// Poll budgets, in register reads. Generous for real hardware (each read
/// takes about a microsecond), and they bound how long a broken controller
/// can hold up boot to well under a second.
pub const RESET_POLLS: u32 = 100_000;
pub const CODEC_WAKE_POLLS: u32 = 100_000;
pub const CODEC_SETTLE_POLLS: u32 = 2_000;
pub const ANSWER_POLLS: u32 = 50_000;

/// Register access and the DMA page, provided by the kernel (or by tests).
pub trait HdaHardware {
    fn read8(&mut self, offset: u16) -> u8;
    fn read16(&mut self, offset: u16) -> u16;
    fn read32(&mut self, offset: u16) -> u32;
    fn write8(&mut self, offset: u16, value: u8);
    fn write16(&mut self, offset: u16, value: u16);
    fn write32(&mut self, offset: u16, value: u32);
    /// Writes CORB entry `index` in the DMA page.
    fn corb_write(&mut self, index: u8, command: u32);
    /// Reads RIRB entry `index` (answer, extended answer) from the DMA page.
    fn rirb_read(&mut self, index: u8) -> (u32, u32);
    /// Physical address of the DMA page.
    fn dma_physical(&self) -> u64;
    fn pause(&mut self) {
        core::hint::spin_loop();
    }
}

/// Why starting stopped. Codes shared with C (`hda_probe.h`).
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum StartError {
    /// The controller did not enter or leave reset.
    ResetStuck = 2,
    /// The controller cannot hold 256-entry rings.
    RingsUnsupported = 3,
    /// A ring did not stop or reset when asked.
    RingsStuck = 4,
    /// The rings did not stop at the end: DMA may still be live.
    StopFailed = 5,
}

fn wait_gctl(hw: &mut impl HdaHardware, want_running: bool) -> bool {
    for _ in 0..RESET_POLLS {
        if (hw.read32(REG_GCTL) & GCTL_CRST != 0) == want_running {
            return true;
        }
        hw.pause();
    }
    false
}

fn wait_ring_stopped(hw: &mut impl HdaHardware, register: u16) -> bool {
    for _ in 0..RESET_POLLS {
        if hw.read8(register) & RING_RUN == 0 {
            return true;
        }
        hw.pause();
    }
    false
}

/// Takes the controller out of reset and returns the mask of codecs that
/// answered (bit n = codec address n). 0 means no codecs.
pub fn leave_reset(hw: &mut impl HdaHardware) -> Result<u16, StartError> {
    let gctl = hw.read32(REG_GCTL);
    hw.write32(REG_GCTL, gctl & !GCTL_CRST);
    if !wait_gctl(hw, false) {
        return Err(StartError::ResetStuck);
    }
    let gctl = hw.read32(REG_GCTL);
    hw.write32(REG_GCTL, gctl | GCTL_CRST);
    if !wait_gctl(hw, true) {
        return Err(StartError::ResetStuck);
    }
    let mut mask = 0u16;
    for _ in 0..CODEC_WAKE_POLLS {
        mask = hw.read16(REG_STATESTS) & STATESTS_MASK;
        if mask != 0 {
            break;
        }
        hw.pause();
    }
    if mask != 0 {
        // Codecs may report one after another: give the rest a moment.
        for _ in 0..CODEC_SETTLE_POLLS {
            mask |= hw.read16(REG_STATESTS) & STATESTS_MASK;
            hw.pause();
        }
        // Write-1-to-clear, so the next reader sees only new arrivals.
        hw.write16(REG_STATESTS, mask);
    }
    Ok(mask)
}

/// The command rings, while they run.
#[derive(Debug)]
pub struct Rings {
    corb_wp: u8,
    rirb_rp: u8,
}

fn stop_rings(hw: &mut impl HdaHardware) -> bool {
    hw.write8(REG_CORBCTL, 0);
    hw.write8(REG_RIRBCTL, 0);
    wait_ring_stopped(hw, REG_CORBCTL) && wait_ring_stopped(hw, REG_RIRBCTL)
}

/// Sets up and starts both rings in the DMA page.
pub fn start_rings(hw: &mut impl HdaHardware) -> Result<Rings, StartError> {
    if !stop_rings(hw) {
        return Err(StartError::RingsStuck);
    }
    if hw.read8(REG_CORBSIZE) & RING_SIZE_CAP_256 == 0
        || hw.read8(REG_RIRBSIZE) & RING_SIZE_CAP_256 == 0
    {
        return Err(StartError::RingsUnsupported);
    }
    hw.write8(REG_CORBSIZE, RING_SIZE_256);
    hw.write8(REG_RIRBSIZE, RING_SIZE_256);

    let corb = hw.dma_physical() + CORB_OFFSET;
    let rirb = hw.dma_physical() + RIRB_OFFSET;
    hw.write32(REG_CORBLBASE, corb as u32);
    hw.write32(REG_CORBUBASE, (corb >> 32) as u32);
    hw.write32(REG_RIRBLBASE, rirb as u32);
    hw.write32(REG_RIRBUBASE, (rirb >> 32) as u32);

    hw.write16(REG_CORBWP, 0);
    // Reset the read pointer. The specification has the controller show the
    // reset bit as set before software clears it, but some controllers clear
    // it at once, so only its clearing is required.
    hw.write16(REG_CORBRP, CORBRP_RESET);
    for _ in 0..1_000 {
        if hw.read16(REG_CORBRP) & CORBRP_RESET != 0 {
            break;
        }
        hw.pause();
    }
    hw.write16(REG_CORBRP, 0);
    let mut cleared = false;
    for _ in 0..RESET_POLLS {
        if hw.read16(REG_CORBRP) & CORBRP_RESET == 0 {
            cleared = true;
            break;
        }
        hw.pause();
    }
    if !cleared {
        return Err(StartError::RingsStuck);
    }

    hw.write16(REG_RIRBWP, RIRBWP_RESET);
    // One answer per "answer ready" flag; the flag is cleared after each
    // answer. QEMU sends nothing more until it is.
    hw.write16(REG_RINTCNT, 1);
    hw.write8(REG_RIRBSTS, RIRBSTS_CLEAR);
    hw.write8(REG_RIRBCTL, RING_RUN | RIRB_RESPONSE_FLAG);
    hw.write8(REG_CORBCTL, RING_RUN);
    Ok(Rings {
        corb_wp: (hw.read16(REG_CORBWP) & 0xFF) as u8,
        rirb_rp: (hw.read16(REG_RIRBWP) & 0xFF) as u8,
    })
}

impl Rings {
    /// Sends one command and waits for its answer.
    pub fn send(&mut self, hw: &mut impl HdaHardware, command: u32) -> Option<u32> {
        let next = self.corb_wp.wrapping_add(1);
        hw.corb_write(next, command);
        hw.write16(REG_CORBWP, next as u16);
        self.corb_wp = next;
        for _ in 0..ANSWER_POLLS {
            let wp = (hw.read16(REG_RIRBWP) & 0xFF) as u8;
            if wp == self.rirb_rp {
                hw.pause();
                continue;
            }
            self.rirb_rp = self.rirb_rp.wrapping_add(1);
            let (answer, extended) = hw.rirb_read(self.rirb_rp);
            hw.write8(REG_RIRBSTS, RIRBSTS_CLEAR);
            if extended & RIRB_EX_UNSOLICITED != 0 {
                // A jack event, not our answer; keep waiting.
                continue;
            }
            return Some(answer);
        }
        None
    }
}

struct Bus<'a, H: HdaHardware> {
    hw: &'a mut H,
    rings: &'a mut Rings,
}

impl<H: HdaHardware> CodecBus for Bus<'_, H> {
    fn command(&mut self, command: u32) -> Option<u32> {
        self.rings.send(self.hw, command)
    }
}

/// Everything the start-up learned. Shared with C as
/// `struct starstruck_hda_report` (`hda_probe.h`).
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct HdaReport {
    /// `REPORT_OK` or a [`StartError`] code.
    pub status: u32,
    /// Codecs that stopped answering while being read.
    pub codecs_failed: u32,
    pub version_major: u8,
    pub version_minor: u8,
    /// Bit n: codec at address n answered after reset.
    pub codec_mask: u16,
    pub output_streams: u8,
    pub input_streams: u8,
    pub bidirectional_streams: u8,
    pub codecs_read: u8,
    /// Vendor and device id of the first four codecs read.
    pub codec_vendor: [u32; 4],
    pub endpoint_count: u32,
    /// Jacks seen after the list was full.
    pub endpoints_dropped: u32,
    pub endpoints: [Endpoint; MAX_ENDPOINTS],
}

const _: () = assert!(core::mem::size_of::<HdaReport>() == 264);

pub const REPORT_OK: u32 = 0;
pub const REPORT_BAD_ARGUMENT: u32 = 1;

impl Default for HdaReport {
    fn default() -> Self {
        Self {
            status: REPORT_OK,
            codecs_failed: 0,
            version_major: 0,
            version_minor: 0,
            codec_mask: 0,
            output_streams: 0,
            input_streams: 0,
            bidirectional_streams: 0,
            codecs_read: 0,
            codec_vendor: [0; 4],
            endpoint_count: 0,
            endpoints_dropped: 0,
            endpoints: [Endpoint::EMPTY; MAX_ENDPOINTS],
        }
    }
}

/// Starts the controller, reads every codec, and puts the controller back
/// into reset. `StopFailed` means DMA may still be live: the caller must
/// keep the DMA page out of use.
pub fn start_and_list(hw: &mut impl HdaHardware) -> HdaReport {
    let mut report = HdaReport::default();
    let gcap = hw.read16(REG_GCAP);
    report.output_streams = ((gcap >> 12) & 0xF) as u8;
    report.input_streams = ((gcap >> 8) & 0xF) as u8;
    report.bidirectional_streams = ((gcap >> 3) & 0x1F) as u8;
    report.version_minor = hw.read8(REG_VMIN);
    report.version_major = hw.read8(REG_VMAJ);

    let mask = match leave_reset(hw) {
        Ok(mask) => mask,
        Err(error) => {
            report.status = error as u32;
            return report;
        }
    };
    report.codec_mask = mask;

    let mut endpoints = EndpointList::default();
    if mask != 0 {
        match start_rings(hw) {
            Ok(mut rings) => {
                for codec in 0..15u8 {
                    if mask & (1 << codec) == 0 {
                        continue;
                    }
                    let mut bus = Bus {
                        hw: &mut *hw,
                        rings: &mut rings,
                    };
                    match hda_codec::read_codec(&mut bus, codec, &mut endpoints) {
                        Ok(summary) => {
                            if (report.codecs_read as usize) < report.codec_vendor.len() {
                                report.codec_vendor[report.codecs_read as usize] =
                                    summary.vendor_id;
                            }
                            report.codecs_read += 1;
                        }
                        Err(_) => report.codecs_failed += 1,
                    }
                }
            }
            Err(error) => report.status = error as u32,
        }
    }

    if !stop_rings(hw) {
        report.status = StartError::StopFailed as u32;
        return report;
    }
    let gctl = hw.read32(REG_GCTL);
    hw.write32(REG_GCTL, gctl & !GCTL_CRST);
    // Entering reset is best effort: the rings are already stopped.
    let _ = wait_gctl(hw, false);

    report.endpoints = endpoints.items;
    report.endpoint_count = endpoints.count as u32;
    report.endpoints_dropped = endpoints.dropped;
    report
}

/// The register window and DMA page as the kernel maps them.
/// Shared with C as `struct starstruck_hda_mmio` (`hda_probe.h`).
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct HdaMmio {
    /// Virtual address of the 16 KiB register window, mapped uncached.
    pub registers: u64,
    /// Virtual and physical address of one zeroed, uncached-or-coherent page.
    pub dma_virtual: u64,
    pub dma_physical: u64,
}

const _: () = assert!(core::mem::size_of::<HdaMmio>() == 24);

struct Mmio {
    registers: *mut u8,
    dma: *mut u8,
    dma_physical: u64,
}

impl HdaHardware for Mmio {
    fn read8(&mut self, offset: u16) -> u8 {
        // SAFETY: `offset` is a register inside the mapped 16 KiB window.
        unsafe { core::ptr::read_volatile(self.registers.add(offset as usize)) }
    }
    fn read16(&mut self, offset: u16) -> u16 {
        // SAFETY: as above; HD Audio registers are naturally aligned.
        unsafe { core::ptr::read_volatile(self.registers.add(offset as usize) as *const u16) }
    }
    fn read32(&mut self, offset: u16) -> u32 {
        // SAFETY: as above.
        unsafe { core::ptr::read_volatile(self.registers.add(offset as usize) as *const u32) }
    }
    fn write8(&mut self, offset: u16, value: u8) {
        // SAFETY: as above.
        unsafe { core::ptr::write_volatile(self.registers.add(offset as usize), value) }
    }
    fn write16(&mut self, offset: u16, value: u16) {
        // SAFETY: as above.
        unsafe { core::ptr::write_volatile(self.registers.add(offset as usize) as *mut u16, value) }
    }
    fn write32(&mut self, offset: u16, value: u32) {
        // SAFETY: as above.
        unsafe { core::ptr::write_volatile(self.registers.add(offset as usize) as *mut u32, value) }
    }
    fn corb_write(&mut self, index: u8, command: u32) {
        let at = CORB_OFFSET as usize + index as usize * 4;
        // SAFETY: the CORB is the first 1 KiB of the mapped DMA page.
        unsafe { core::ptr::write_volatile(self.dma.add(at) as *mut u32, command.to_le()) }
    }
    fn rirb_read(&mut self, index: u8) -> (u32, u32) {
        let at = RIRB_OFFSET as usize + index as usize * 8;
        // SAFETY: the RIRB is 2 KiB at offset 1 KiB of the mapped DMA page.
        unsafe {
            (
                u32::from_le(core::ptr::read_volatile(self.dma.add(at) as *const u32)),
                u32::from_le(core::ptr::read_volatile(self.dma.add(at + 4) as *const u32)),
            )
        }
    }
    fn dma_physical(&self) -> u64 {
        self.dma_physical
    }
}

/// C entry point: start the controller, list its jacks, put it back in reset.
/// Returns the report's status.
///
/// # Safety
///
/// `mmio` must describe a mapped HD Audio register window and a mapped DMA
/// page that the controller may read and write, with bus mastering enabled.
/// `report` must be valid for a write. Both may be null (then
/// `REPORT_BAD_ARGUMENT` is returned and nothing is touched).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_hda_start_and_list(
    mmio: *const HdaMmio,
    report: *mut HdaReport,
) -> u32 {
    if mmio.is_null() || report.is_null() {
        return REPORT_BAD_ARGUMENT;
    }
    // SAFETY: checked non-null; the caller guarantees it is readable.
    let mmio = unsafe { mmio.read() };
    if mmio.registers == 0 || mmio.dma_virtual == 0 || mmio.dma_physical % DMA_BYTES != 0 {
        return REPORT_BAD_ARGUMENT;
    }
    let mut hw = Mmio {
        registers: mmio.registers as *mut u8,
        dma: mmio.dma_virtual as *mut u8,
        dma_physical: mmio.dma_physical,
    };
    let result = start_and_list(&mut hw);
    // SAFETY: checked non-null; the caller guarantees it is writable.
    unsafe { report.write(result) };
    result.status
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::audio::engine::{INPUT, OUTPUT};
    use crate::drivers::hda_codec::fake::{DUPLEX, FakeCodec};

    /// A pretend controller that follows the specification, with QEMU's
    /// habits: no command is handled while the "answer ready" flag is up,
    /// and that flag is only raised when RIRBCTL's response flag bit is on
    /// (without it, QEMU answers once and then goes quiet).
    struct FakeHda {
        gctl: u32,
        statests: u16,
        corbctl: u8,
        rirbctl: u8,
        corbsize: u8,
        rirbsize: u8,
        corbwp: u16,
        corbrp: u16,
        rirbwp: u16,
        rintcnt: u16,
        rirbsts: u8,
        rirb_count: u16,
        corb_base: u64,
        rirb_base: u64,
        corb: [u32; 256],
        rirb: [(u32, u32); 256],
        codec: FakeCodec,
        codec_mask: u16,
        reset_stuck: bool,
        dma_stuck: bool,
        unsolicited_first: bool,
        writes_after_stop: u32,
    }

    const DMA_PHYS: u64 = 0x1_2345_6000;

    impl FakeHda {
        fn new() -> Self {
            Self {
                gctl: 0,
                statests: 0,
                corbctl: 0,
                rirbctl: 0,
                corbsize: 0x42,
                rirbsize: 0x42,
                corbwp: 0,
                corbrp: 0,
                rirbwp: 0,
                rintcnt: 0,
                rirbsts: 0,
                rirb_count: 0,
                corb_base: 0,
                rirb_base: 0,
                corb: [0; 256],
                rirb: [(0, 0); 256],
                codec: FakeCodec::new(&DUPLEX),
                codec_mask: 0x1,
                reset_stuck: false,
                dma_stuck: false,
                unsolicited_first: false,
                writes_after_stop: 0,
            }
        }

        fn respond(&mut self, answer: u32, extended: u32) {
            self.rirbwp = (self.rirbwp + 1) & 0xFF;
            self.rirb[self.rirbwp as usize] = (answer, extended);
            self.rirb_count += 1;
            let flag_wanted =
                self.rirb_count == self.rintcnt || (self.corbrp & 0xFF) == self.corbwp;
            if flag_wanted && self.rirbctl & RIRB_RESPONSE_FLAG != 0 {
                self.rirbsts |= 1;
            }
        }

        fn corb_run(&mut self) {
            while self.corbctl & RING_RUN != 0
                && self.rirbctl & RING_RUN != 0
                && (self.corbrp & 0xFF) != self.corbwp
                && self.rirb_count != self.rintcnt
            {
                self.corbrp = (self.corbrp + 1) & 0xFF;
                let command = self.corb[self.corbrp as usize];
                if self.unsolicited_first {
                    self.unsolicited_first = false;
                    self.respond(0xDEAD, RIRB_EX_UNSOLICITED);
                    // The real answer follows once the flag is cleared.
                    self.corbrp = (self.corbrp + 0xFF) & 0xFF;
                    continue;
                }
                let codec = command >> 28;
                if codec == 0 {
                    if let Some(answer) = self.codec.answer(command) {
                        self.respond(answer, 0);
                    }
                }
            }
        }
    }

    impl HdaHardware for FakeHda {
        fn read8(&mut self, offset: u16) -> u8 {
            match offset {
                REG_VMIN => 0,
                REG_VMAJ => 1,
                REG_CORBCTL => self.corbctl,
                REG_RIRBCTL => self.rirbctl,
                REG_RIRBSTS => self.rirbsts,
                REG_CORBSIZE => self.corbsize,
                REG_RIRBSIZE => self.rirbsize,
                _ => 0,
            }
        }
        fn read16(&mut self, offset: u16) -> u16 {
            match offset {
                REG_GCAP => 0x4401,
                REG_STATESTS => self.statests,
                REG_CORBWP => self.corbwp,
                REG_CORBRP => self.corbrp,
                REG_RIRBWP => self.rirbwp,
                _ => 0,
            }
        }
        fn read32(&mut self, offset: u16) -> u32 {
            match offset {
                REG_GCTL => self.gctl,
                _ => 0,
            }
        }
        fn write8(&mut self, offset: u16, value: u8) {
            match offset {
                REG_CORBCTL => {
                    if !(self.dma_stuck && value & RING_RUN == 0) {
                        self.corbctl = value;
                    }
                    self.corb_run();
                }
                REG_RIRBCTL => {
                    if !(self.dma_stuck && value & RING_RUN == 0) {
                        self.rirbctl = value;
                    }
                }
                REG_RIRBSTS => {
                    let old = self.rirbsts;
                    self.rirbsts &= !value;
                    if old & 1 != 0 && self.rirbsts & 1 == 0 {
                        self.rirb_count = 0;
                        self.corb_run();
                    }
                }
                REG_CORBSIZE => self.corbsize = (self.corbsize & 0xF0) | (value & 0x3),
                REG_RIRBSIZE => self.rirbsize = (self.rirbsize & 0xF0) | (value & 0x3),
                _ => {}
            }
        }
        fn write16(&mut self, offset: u16, value: u16) {
            match offset {
                REG_STATESTS => self.statests &= !value,
                REG_CORBWP => {
                    self.corbwp = value & 0xFF;
                    self.corb_run();
                }
                REG_CORBRP => {
                    // As QEMU: the reset bit is stored and reads back set.
                    self.corbrp = if value & CORBRP_RESET != 0 {
                        CORBRP_RESET
                    } else {
                        self.corbrp & 0xFF
                    };
                }
                REG_RIRBWP => {
                    if value & RIRBWP_RESET != 0 {
                        self.rirbwp = 0;
                    }
                }
                REG_RINTCNT => self.rintcnt = value & 0xFF,
                _ => {}
            }
        }
        fn write32(&mut self, offset: u16, value: u32) {
            match offset {
                REG_GCTL => {
                    if self.reset_stuck {
                        return;
                    }
                    if value & GCTL_CRST == 0 {
                        // Cold reset, as QEMU does it.
                        *self = Self {
                            codec: core::mem::replace(&mut self.codec, FakeCodec::new(&DUPLEX)),
                            codec_mask: self.codec_mask,
                            corb_base: self.corb_base,
                            rirb_base: self.rirb_base,
                            unsolicited_first: self.unsolicited_first,
                            dma_stuck: self.dma_stuck,
                            writes_after_stop: self.writes_after_stop,
                            ..Self::new()
                        };
                        self.statests = self.codec_mask;
                    } else {
                        self.gctl = value & 0x103;
                    }
                }
                REG_CORBLBASE => self.corb_base = (self.corb_base & !0xFFFF_FFFF) | value as u64,
                REG_CORBUBASE => {
                    self.corb_base = (self.corb_base & 0xFFFF_FFFF) | ((value as u64) << 32)
                }
                REG_RIRBLBASE => self.rirb_base = (self.rirb_base & !0xFFFF_FFFF) | value as u64,
                REG_RIRBUBASE => {
                    self.rirb_base = (self.rirb_base & 0xFFFF_FFFF) | ((value as u64) << 32)
                }
                _ => {}
            }
        }
        fn corb_write(&mut self, index: u8, command: u32) {
            if self.corbctl & RING_RUN == 0 {
                self.writes_after_stop += 1;
            }
            self.corb[index as usize] = command;
        }
        fn rirb_read(&mut self, index: u8) -> (u32, u32) {
            self.rirb[index as usize]
        }
        fn dma_physical(&self) -> u64 {
            DMA_PHYS
        }
        fn pause(&mut self) {}
    }

    #[test]
    fn starts_reads_the_codec_and_goes_back_to_reset() {
        let mut hw = FakeHda::new();
        let report = start_and_list(&mut hw);
        assert_eq!(report.status, REPORT_OK);
        assert_eq!((report.version_major, report.version_minor), (1, 0));
        assert_eq!((report.output_streams, report.input_streams), (4, 4));
        assert_eq!(report.codec_mask, 0x1);
        assert_eq!(report.codecs_read, 1);
        assert_eq!(report.codecs_failed, 0);
        assert_eq!(report.codec_vendor[0], 0x1AF4_0022);
        assert_eq!(report.endpoint_count, 2);
        assert_eq!(report.endpoints[0].name_str(), "LINE OUT");
        assert_eq!(report.endpoints[0].direction, OUTPUT as u8);
        assert_eq!(report.endpoints[1].name_str(), "LINE IN");
        assert_eq!(report.endpoints[1].direction, INPUT as u8);
        // Rings pointed at the DMA page, then stopped, controller in reset.
        assert_eq!(hw.corb_base, DMA_PHYS);
        assert_eq!(hw.rirb_base, DMA_PHYS + RIRB_OFFSET);
        assert_eq!(hw.corbctl & RING_RUN, 0);
        assert_eq!(hw.rirbctl & RING_RUN, 0);
        assert_eq!(hw.gctl & GCTL_CRST, 0);
        assert_eq!(hw.writes_after_stop, 0);
    }

    #[test]
    fn asks_for_the_answer_flag() {
        let mut hw = FakeHda::new();
        leave_reset(&mut hw).unwrap();
        let mut rings = start_rings(&mut hw).unwrap();
        assert_ne!(hw.rirbctl & RIRB_RESPONSE_FLAG, 0);
        // Without the flag QEMU answers the first command only.
        hw.rirbctl &= !RIRB_RESPONSE_FLAG;
        assert_eq!(rings.send(&mut hw, 0x000F_0000), Some(0x1AF4_0022));
        assert_eq!(rings.send(&mut hw, 0x000F_0000), None);
    }

    #[test]
    fn no_codecs_is_not_an_error() {
        let mut hw = FakeHda::new();
        hw.codec_mask = 0;
        let report = start_and_list(&mut hw);
        assert_eq!(report.status, REPORT_OK);
        assert_eq!(report.codec_mask, 0);
        assert_eq!(report.endpoint_count, 0);
    }

    #[test]
    fn gives_up_on_a_controller_stuck_in_reset() {
        let mut hw = FakeHda::new();
        hw.reset_stuck = true;
        hw.gctl = 0;
        let report = start_and_list(&mut hw);
        assert_eq!(report.status, StartError::ResetStuck as u32);
        assert_eq!(report.endpoint_count, 0);
    }

    #[test]
    fn refuses_small_rings() {
        let mut hw = FakeHda::new();
        let mask = leave_reset(&mut hw).unwrap();
        assert_eq!(mask, 1);
        hw.corbsize = 0x12; // only 16 entries
        assert!(matches!(
            start_rings(&mut hw),
            Err(StartError::RingsUnsupported)
        ));
    }

    #[test]
    fn reports_dma_that_will_not_stop() {
        let mut hw = FakeHda::new();
        hw.dma_stuck = true;
        let report = start_and_list(&mut hw);
        assert_eq!(report.status, StartError::StopFailed as u32);
    }

    #[test]
    fn skips_unsolicited_answers() {
        let mut hw = FakeHda::new();
        hw.unsolicited_first = true;
        let report = start_and_list(&mut hw);
        assert_eq!(report.status, REPORT_OK);
        assert_eq!(report.codec_vendor[0], 0x1AF4_0022);
        assert_eq!(report.endpoint_count, 2);
    }

    #[test]
    fn counts_a_codec_that_goes_quiet() {
        let mut hw = FakeHda::new();
        hw.codec.answer_limit = 3;
        let report = start_and_list(&mut hw);
        assert_eq!(report.status, REPORT_OK);
        assert_eq!(report.codecs_read, 0);
        assert_eq!(report.codecs_failed, 1);
        assert_eq!(hw.corbctl & RING_RUN, 0, "rings still stopped afterwards");
    }

    #[test]
    fn ring_pointers_wrap() {
        let mut hw = FakeHda::new();
        leave_reset(&mut hw).unwrap();
        let mut rings = start_rings(&mut hw).unwrap();
        for _ in 0..600 {
            assert_eq!(rings.send(&mut hw, 0x000F_0000), Some(0x1AF4_0022));
        }
    }

    #[test]
    fn c_entry_point_checks_arguments() {
        let mut report = HdaReport::default();
        let bad = HdaMmio {
            registers: 0,
            dma_virtual: 0x1000,
            dma_physical: 0x2000,
        };
        // SAFETY: only the argument checks run; nothing is dereferenced.
        unsafe {
            assert_eq!(
                starstruck_rust_hda_start_and_list(core::ptr::null(), &mut report),
                REPORT_BAD_ARGUMENT
            );
            assert_eq!(
                starstruck_rust_hda_start_and_list(&bad, core::ptr::null_mut()),
                REPORT_BAD_ARGUMENT
            );
            assert_eq!(
                starstruck_rust_hda_start_and_list(&bad, &mut report),
                REPORT_BAD_ARGUMENT
            );
            let misaligned = HdaMmio {
                registers: 0x1000,
                dma_virtual: 0x1000,
                dma_physical: 0x2400,
            };
            assert_eq!(
                starstruck_rust_hda_start_and_list(&misaligned, &mut report),
                REPORT_BAD_ARGUMENT
            );
        }
    }
}
