//! Intel High Definition Audio: starting the controller and talking to codecs.
//!
//! Steps 3 and 4 of `docs/architecture/audio.md`. The controller is taken
//! out of reset, its two command rings are set up in one DMA page (CORB:
//! commands out, RIRB: answers back), every codec that answered is read, and
//! the controller is put back into reset.
//!
//! When asked ([`OPTION_TEST_TONE`]), a quarter-second test tone is played
//! in between, but only through QEMU's virtual codec: a real sound card stays
//! silent, so no computer beeps at start-up. On real hardware only "get"
//! commands are sent and no codec setting changes.
//!
//! Everything waits by polling with a fixed budget (no interrupts, no
//! timer), and every wait gives up quietly: a controller that misbehaves
//! means no sound, never a stuck boot.

use crate::audio::engine::{AudioEngine, DRIVER_WORKING, NewDevice, OUTPUT};
use crate::drivers::hda_codec::{self, CodecBus, Endpoint, EndpointList, MAX_ENDPOINTS};
use crate::drivers::hda_stream::{self, StreamError};
use crate::drivers::pic_pit::{HardwarePorts, PitClock, pit_read_count};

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
    /// Writes BDL entry `entry` at [`hda_stream::BDL_OFFSET`] in the DMA page.
    fn bdl_write(&mut self, entry: u8, address: u64, length: u32, flags: u32);
    /// Physical address of the sample page, if the kernel lent one.
    fn sample_physical(&self) -> Option<u64>;
    /// Writes 16-bit sample `index` in the sample page.
    fn sample_write(&mut self, index: usize, value: i16);
    /// Microseconds since some fixed moment, from a clock that keeps running
    /// with interrupts off.
    fn now_micros(&mut self) -> u64;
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

/// [`start_and_list`] option: play the test tone (QEMU's virtual codec only).
pub const OPTION_TEST_TONE: u32 = 1 << 0;

/// Vendor id (upper 16 bits of a codec's id) of QEMU's virtual codecs.
pub const QEMU_CODEC_VENDOR: u32 = 0x1AF4;
/// Stream tag the test tone uses (1 to 15; 0 means "no stream").
pub const TONE_STREAM_TAG: u8 = 1;
/// A quarter of a second of 48 kHz 16-bit stereo.
pub const TONE_TARGET_BYTES: u32 = hda_stream::BYTES_PER_SECOND_48K_16BIT_STEREO / 4;
pub const TONE_TIMEOUT_MICROS: u64 = 1_000_000;

// What happened to the test tone. Shared with C (`hda_probe.h`).
pub const TONE_NOT_ASKED: u32 = 0;
pub const TONE_PLAYED: u32 = 1;
/// No virtual codec: a real sound card stays silent.
pub const TONE_SKIPPED_REAL_HARDWARE: u32 = 2;
/// No output jack with a converter that can reach it.
pub const TONE_NO_OUTPUT: u32 = 3;
pub const TONE_NO_STREAM: u32 = 4;
pub const TONE_CODEC_FAILED: u32 = 5;
pub const TONE_STREAM_STUCK: u32 = 6;
/// The stream started but sent less than the whole tone in time.
pub const TONE_TOO_SLOW: u32 = 7;
pub const TONE_NO_SAMPLE_PAGE: u32 = 8;
/// The clock stopped, so the stream was stopped early to be safe.
pub const TONE_NO_CLOCK: u32 = 9;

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
    /// One of the `TONE_*` values.
    pub tone_status: u32,
    /// Bytes the stream sent, and how long it took.
    pub tone_bytes: u32,
    pub tone_ms: u32,
    /// The jack and the converter the tone went through.
    pub tone_pin: u8,
    pub tone_converter: u8,
    pub tone_reserved: [u8; 2],
}

const _: () = assert!(core::mem::size_of::<HdaReport>() == 280);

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
            tone_status: TONE_NOT_ASKED,
            tone_bytes: 0,
            tone_ms: 0,
            tone_pin: 0,
            tone_converter: 0,
            tone_reserved: [0; 2],
        }
    }
}

/// Plays the test tone through the first output jack of a QEMU codec.
fn play_test_tone(
    hw: &mut impl HdaHardware,
    rings: &mut Rings,
    endpoints: &EndpointList,
    virtual_codecs: u16,
    report: &mut HdaReport,
) {
    if virtual_codecs == 0 {
        report.tone_status = TONE_SKIPPED_REAL_HARDWARE;
        return;
    }
    let Some(sample_physical) = hw.sample_physical() else {
        report.tone_status = TONE_NO_SAMPLE_PAGE;
        return;
    };
    if report.output_streams == 0 {
        report.tone_status = TONE_NO_STREAM;
        return;
    }
    let Some(jack) = endpoints
        .as_slice()
        .iter()
        .find(|e| e.direction == OUTPUT as u8 && virtual_codecs & (1 << e.codec) != 0)
    else {
        report.tone_status = TONE_NO_OUTPUT;
        return;
    };
    let path = {
        let mut bus = Bus {
            hw: &mut *hw,
            rings: &mut *rings,
        };
        match hda_codec::find_output_path(&mut bus, jack.codec, jack.node) {
            Ok(Some(path)) => path,
            Ok(None) => {
                report.tone_status = TONE_NO_OUTPUT;
                return;
            }
            Err(_) => {
                report.tone_status = TONE_CODEC_FAILED;
                return;
            }
        }
    };
    report.tone_pin = path.pin;
    report.tone_converter = path.converter;

    hda_stream::prepare_tone(hw, sample_physical);
    let opened = {
        let mut bus = Bus {
            hw: &mut *hw,
            rings: &mut *rings,
        };
        let opened = hda_codec::open_output(
            &mut bus,
            &path,
            TONE_STREAM_TAG,
            hda_stream::FORMAT_48K_16BIT_STEREO,
        );
        if opened.is_err() {
            let _ = hda_codec::close_output(&mut bus, &path);
        }
        opened
    };
    if opened.is_err() {
        report.tone_status = TONE_CODEC_FAILED;
        return;
    }

    let stream = hda_stream::output_stream(report.input_streams, 0);
    let played = hda_stream::play(
        hw,
        stream,
        TONE_STREAM_TAG,
        hda_stream::FORMAT_48K_16BIT_STEREO,
        TONE_TARGET_BYTES,
        TONE_TIMEOUT_MICROS,
    );
    {
        let mut bus = Bus {
            hw: &mut *hw,
            rings: &mut *rings,
        };
        let _ = hda_codec::close_output(&mut bus, &path);
    }
    match played {
        Ok(playback) => {
            report.tone_bytes = playback.bytes;
            report.tone_ms = (playback.micros / 1000).min(u32::MAX as u64) as u32;
            report.tone_status = if playback.finished {
                TONE_PLAYED
            } else if playback.clock_stalled {
                TONE_NO_CLOCK
            } else {
                TONE_TOO_SLOW
            };
        }
        Err(StreamError::ResetStuck) => report.tone_status = TONE_STREAM_STUCK,
        Err(StreamError::StopFailed) => {
            report.tone_status = TONE_STREAM_STUCK;
            report.status = StartError::StopFailed as u32;
        }
    }
}

/// Starts the controller, reads every codec, plays the test tone if
/// `options` asks for it, and puts the controller back into reset.
/// `StopFailed` means DMA may still be live: the caller must keep the DMA
/// page and the sample page out of use.
pub fn start_and_list(hw: &mut impl HdaHardware, options: u32) -> HdaReport {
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
    let mut virtual_codecs = 0u16;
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
                            if summary.vendor_id >> 16 == QEMU_CODEC_VENDOR {
                                virtual_codecs |= 1 << codec;
                            }
                        }
                        Err(_) => report.codecs_failed += 1,
                    }
                }
                if options & OPTION_TEST_TONE != 0 {
                    play_test_tone(hw, &mut rings, &endpoints, virtual_codecs, &mut report);
                }
            }
            Err(error) => report.status = error as u32,
        }
    }

    if !stop_rings(hw) || report.status == StartError::StopFailed as u32 {
        report.status = StartError::StopFailed as u32;
        report.endpoints = endpoints.items;
        report.endpoint_count = endpoints.count as u32;
        report.endpoints_dropped = endpoints.dropped;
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

/// The register window and DMA pages as the kernel maps them.
/// Shared with C as `struct starstruck_hda_mmio` (`hda_probe.h`).
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct HdaMmio {
    /// Virtual address of the 16 KiB register window, mapped uncached.
    pub registers: u64,
    /// Virtual and physical address of one zeroed, uncached-or-coherent page
    /// for the command rings and the BDL.
    pub dma_virtual: u64,
    pub dma_physical: u64,
    /// The same for the sample page (both 0: none lent, so no test tone).
    pub sample_virtual: u64,
    pub sample_physical: u64,
    /// `OPTION_*` bits.
    pub options: u32,
    pub reserved: u32,
}

const _: () = assert!(core::mem::size_of::<HdaMmio>() == 48);

struct Mmio {
    registers: *mut u8,
    dma: *mut u8,
    dma_physical: u64,
    /// Null when no sample page was lent.
    sample: *mut u8,
    sample_physical: u64,
    clock: Option<PitClock>,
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
    fn bdl_write(&mut self, entry: u8, address: u64, length: u32, flags: u32) {
        let at = hda_stream::BDL_OFFSET as usize + entry as usize * 16;
        // SAFETY: the BDL is 16-byte entries at offset 3 KiB of the DMA page;
        // `entry` is below `BDL_ENTRIES`, so it stays inside the page.
        unsafe {
            let base = self.dma.add(at);
            core::ptr::write_volatile(base as *mut u64, address.to_le());
            core::ptr::write_volatile(base.add(8) as *mut u32, length.to_le());
            core::ptr::write_volatile(base.add(12) as *mut u32, flags.to_le());
        }
    }
    fn sample_physical(&self) -> Option<u64> {
        (!self.sample.is_null()).then_some(self.sample_physical)
    }
    fn sample_write(&mut self, index: usize, value: i16) {
        if self.sample.is_null() || index >= hda_stream::SAMPLE_BYTES as usize / 2 {
            return;
        }
        // SAFETY: inside the mapped sample page, checked just above.
        unsafe { core::ptr::write_volatile(self.sample.add(index * 2) as *mut i16, value.to_le()) }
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

/// C entry point: start the controller, list its jacks, play the test tone
/// if asked (QEMU only), put it back in reset. Returns the report's status.
///
/// # Safety
///
/// `mmio` must describe a mapped HD Audio register window and mapped DMA and
/// sample pages (the sample page may be absent) that the controller may read
/// and write, with bus mastering enabled.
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
    if mmio.sample_virtual != 0
        && (mmio.sample_physical == 0 || mmio.sample_physical % DMA_BYTES != 0)
    {
        return REPORT_BAD_ARGUMENT;
    }
    let mut hw = Mmio {
        registers: mmio.registers as *mut u8,
        dma: mmio.dma_virtual as *mut u8,
        dma_physical: mmio.dma_physical,
        sample: mmio.sample_virtual as *mut u8,
        sample_physical: mmio.sample_physical,
        clock: None,
    };
    let result = start_and_list(&mut hw, mmio.options);
    // SAFETY: checked non-null; the caller guarantees it is writable.
    unsafe { report.write(result) };
    result.status
}

/// What the sound menu shows for every HD Audio jack.
pub const DRIVER_NAME: &[u8] = b"Intel HD Audio";
pub const DRIVER_VERSION: &[u8] = b"0.1";
pub const DRIVER_BUS: &[u8] = b"PCI";
/// The format the driver plays: 48 kHz, 16-bit.
pub const DRIVER_SAMPLE_RATE: u32 = 48_000;
pub const DRIVER_BITS: u8 = 16;

/// Puts the jacks a successful start-up found into the audio engine, so the
/// sound menu lists them. `vendor_id` and `device_id` are the controller's
/// PCI ids, shown in the menu's driver details. Returns how many jacks were
/// added; jacks that do not fit (the engine keeps 4 per direction) are left
/// out, and a failed start-up adds nothing.
pub fn add_to_engine(
    engine: &mut AudioEngine,
    report: &HdaReport,
    vendor_id: u16,
    device_id: u16,
) -> u32 {
    if report.status != REPORT_OK {
        return 0;
    }
    let count = (report.endpoint_count as usize).min(MAX_ENDPOINTS);
    let mut added = 0;
    for jack in &report.endpoints[..count] {
        let device = NewDevice {
            direction: usize::from(jack.direction),
            kind: jack.kind,
            channels: jack.channels,
            name: &jack.name,
            driver: DRIVER_NAME,
            version: DRIVER_VERSION,
            bus: DRIVER_BUS,
            vendor_id,
            device_id,
            sample_rate: DRIVER_SAMPLE_RATE,
            bits: DRIVER_BITS,
            status: DRIVER_WORKING,
        };
        if engine.add_device(&device).is_ok() {
            added += 1;
        }
    }
    added
}

/// C entry point for [`add_to_engine`]. Returns how many jacks were added
/// (0 when either pointer is null).
///
/// # Safety
///
/// `engine` must be null or an engine set up with
/// `starstruck_audio_engine_init`, not otherwise in use during the call.
/// `report` must be null or a report filled by
/// `starstruck_rust_hda_start_and_list`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_hda_add_to_engine(
    engine: *mut AudioEngine,
    report: *const HdaReport,
    vendor_id: u16,
    device_id: u16,
) -> u32 {
    // SAFETY: forwarded caller contract.
    match unsafe { (engine.as_mut(), report.as_ref()) } {
        (Some(engine), Some(report)) => add_to_engine(engine, report, vendor_id, device_id),
        _ => 0,
    }
}

#[cfg(test)]
mod tests {
    extern crate std;
    use super::*;
    use crate::audio::engine::INPUT;
    use crate::drivers::hda_codec::PIN_CONTROL_OUT;
    use crate::drivers::hda_codec::fake::{DUPLEX, FakeCodec};
    use crate::drivers::hda_stream::{CTL_RESET, CTL_RUN, SAMPLE_BYTES};
    use std::vec::Vec;

    /// The first output stream, as QEMU lays them out (4 input streams).
    const SD: u16 = 0x100;
    const SAMPLE_PHYS: u64 = 0x7_6543_2000;
    /// Bytes the fake stream sends per position read: 1 ms of audio.
    const BYTES_PER_READ: u32 = 192;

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
        // One output stream, with QEMU's habits: the reset bit reads back
        // set, RUN starts the BDL from the top, and the position only moves
        // while a converter listens for the stream's tag.
        sd_ctl: u32,
        sd_lpib: u32,
        sd_cbl: u32,
        sd_lvi: u16,
        sd_fmt: u16,
        sd_bdl: u64,
        running: bool,
        stream_stuck: bool,
        lpib_stalled: bool,
        bdl: [(u64, u32, u32); 4],
        samples: [i16; 2048],
        sample_page: bool,
        /// Samples the fake "sent to the speakers".
        recorded: Vec<i16>,
        now: u64,
        clock_stopped: bool,
        /// BDL address, buffer length and format when RUN was last set.
        started: Option<(u64, u32, u16)>,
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
                sd_ctl: 0,
                sd_lpib: 0,
                sd_cbl: 0,
                sd_lvi: 0,
                sd_fmt: 0,
                sd_bdl: 0,
                running: false,
                stream_stuck: false,
                lpib_stalled: false,
                bdl: [(0, 0, 0); 4],
                samples: [0; 2048],
                sample_page: true,
                recorded: Vec::new(),
                now: 0,
                clock_stopped: false,
                started: None,
            }
        }

        fn stream_tag(&self) -> u32 {
            (self.sd_ctl >> 20) & 0xF
        }

        /// True if some converter plays this stream's tag, as QEMU checks.
        fn converter_listens(&self) -> bool {
            let tag = self.stream_tag();
            tag != 0 && self.codec.settings.iter().any(|n| n.stream_id >> 4 == tag)
        }

        /// Sends the next millisecond of samples, walking the BDL.
        fn advance_stream(&mut self) {
            if !self.running || self.lpib_stalled || !self.converter_listens() {
                return;
            }
            let entries = self.sd_lvi as usize + 1;
            for _ in 0..BYTES_PER_READ / 2 {
                let mut offset = self.sd_lpib;
                let mut sample_at = None;
                for &(address, length, _) in &self.bdl[..entries] {
                    if offset < length {
                        sample_at = Some(((address - SAMPLE_PHYS) as u32 + offset) / 2);
                        break;
                    }
                    offset -= length;
                }
                let sample = sample_at.map_or(0, |i| self.samples[i as usize]);
                self.recorded.push(sample);
                self.sd_lpib = (self.sd_lpib + 2) % self.sd_cbl.max(2);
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
                o if o == SD => self.sd_ctl,
                o if o == SD + 0x04 => {
                    let position = self.sd_lpib;
                    self.advance_stream();
                    position
                }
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
                o if o == SD + 0x03 => {}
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
                o if o == SD + 0x0C => self.sd_lvi = value & 0xFF,
                o if o == SD + 0x12 => self.sd_fmt = value & 0x7F7F,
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
                            stream_stuck: self.stream_stuck,
                            lpib_stalled: self.lpib_stalled,
                            sample_page: self.sample_page,
                            recorded: core::mem::take(&mut self.recorded),
                            clock_stopped: self.clock_stopped,
                            now: self.now,
                            started: self.started,
                            // A stuck stream keeps running through a reset.
                            running: self.running && self.stream_stuck,
                            sd_ctl: if self.stream_stuck { self.sd_ctl } else { 0 },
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
                o if o == SD => {
                    let was_running = self.running;
                    if self.stream_stuck && was_running {
                        return;
                    }
                    if value & CTL_RESET != 0 {
                        self.sd_ctl = (0x20 << 24) | CTL_RESET;
                        self.running = false;
                        self.sd_lpib = 0;
                        return;
                    }
                    self.sd_ctl = (value & 0x1CFF_001F) | (self.sd_ctl & (0x20 << 24));
                    self.running = value & CTL_RUN != 0;
                    if self.running && !was_running {
                        self.sd_lpib = 0;
                        self.started = Some((self.sd_bdl, self.sd_cbl, self.sd_fmt));
                    }
                }
                o if o == SD + 0x08 => self.sd_cbl = value,
                o if o == SD + 0x18 => {
                    self.sd_bdl = (self.sd_bdl & !0xFFFF_FFFF) | (value & 0xFFFF_FF80) as u64
                }
                o if o == SD + 0x1C => {
                    self.sd_bdl = (self.sd_bdl & 0xFFFF_FFFF) | ((value as u64) << 32)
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
        fn bdl_write(&mut self, entry: u8, address: u64, length: u32, flags: u32) {
            self.bdl[entry as usize] = (address, length, flags);
        }
        fn sample_physical(&self) -> Option<u64> {
            self.sample_page.then_some(SAMPLE_PHYS)
        }
        fn sample_write(&mut self, index: usize, value: i16) {
            self.samples[index] = value;
        }
        fn now_micros(&mut self) -> u64 {
            if !self.clock_stopped {
                self.now += 10;
            }
            self.now
        }
        fn pause(&mut self) {}
    }

    #[test]
    fn starts_reads_the_codec_and_goes_back_to_reset() {
        let mut hw = FakeHda::new();
        let report = start_and_list(&mut hw, 0);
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
    fn lists_the_jacks_in_the_sound_menu() {
        let mut hw = FakeHda::new();
        let report = start_and_list(&mut hw, 0);
        let mut engine = AudioEngine::new();
        assert_eq!(add_to_engine(&mut engine, &report, 0x8086, 0x293E), 2);
        let state = engine.snapshot();
        assert_eq!(state.count, [1, 1]);
        assert_eq!(state.sample_data, 0);
        let out = engine.default_device(OUTPUT).unwrap();
        assert_eq!(&out.name[..9], b"LINE OUT\0");
        assert_eq!(out.kind, report.endpoints[0].kind);
        let input = engine.default_device(INPUT).unwrap();
        assert_eq!(&input.name[..8], b"LINE IN\0");
        let info = engine.driver_info(out.id).unwrap();
        assert_eq!(&info.driver[..15], b"Intel HD Audio\0");
        assert_eq!((info.vendor_id, info.device_id), (0x8086, 0x293E));
        assert_eq!((info.sample_rate, info.bits), (48_000, 16));
        assert_eq!(info.status, DRIVER_WORKING);
    }

    #[test]
    fn a_failed_start_adds_nothing_to_the_sound_menu() {
        let mut report = HdaReport::default();
        report.status = REPORT_BAD_ARGUMENT;
        report.endpoint_count = 1;
        let mut engine = AudioEngine::new();
        assert_eq!(add_to_engine(&mut engine, &report, 0, 0), 0);
        assert_eq!(engine.snapshot().count, [0, 0]);
        // SAFETY: null pointers are refused before any use.
        unsafe {
            assert_eq!(
                starstruck_rust_hda_add_to_engine(core::ptr::null_mut(), &report, 0, 0),
                0
            );
            assert_eq!(
                starstruck_rust_hda_add_to_engine(&mut engine, core::ptr::null(), 0, 0),
                0
            );
        }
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
        let report = start_and_list(&mut hw, 0);
        assert_eq!(report.status, REPORT_OK);
        assert_eq!(report.codec_mask, 0);
        assert_eq!(report.endpoint_count, 0);
    }

    #[test]
    fn gives_up_on_a_controller_stuck_in_reset() {
        let mut hw = FakeHda::new();
        hw.reset_stuck = true;
        hw.gctl = 0;
        let report = start_and_list(&mut hw, 0);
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
        let report = start_and_list(&mut hw, 0);
        assert_eq!(report.status, StartError::StopFailed as u32);
    }

    #[test]
    fn skips_unsolicited_answers() {
        let mut hw = FakeHda::new();
        hw.unsolicited_first = true;
        let report = start_and_list(&mut hw, 0);
        assert_eq!(report.status, REPORT_OK);
        assert_eq!(report.codec_vendor[0], 0x1AF4_0022);
        assert_eq!(report.endpoint_count, 2);
    }

    #[test]
    fn counts_a_codec_that_goes_quiet() {
        let mut hw = FakeHda::new();
        hw.codec.answer_limit = 3;
        let report = start_and_list(&mut hw, 0);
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
            sample_virtual: 0,
            sample_physical: 0,
            options: 0,
            reserved: 0,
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
                ..bad
            };
            assert_eq!(
                starstruck_rust_hda_start_and_list(&misaligned, &mut report),
                REPORT_BAD_ARGUMENT
            );
            let misaligned_samples = HdaMmio {
                registers: 0x1000,
                sample_virtual: 0x3000,
                sample_physical: 0x4200,
                ..bad
            };
            assert_eq!(
                starstruck_rust_hda_start_and_list(&misaligned_samples, &mut report),
                REPORT_BAD_ARGUMENT
            );
        }
    }

    fn tone_hw() -> FakeHda {
        FakeHda::new()
    }

    #[test]
    fn plays_the_test_tone_on_a_virtual_codec() {
        let mut hw = tone_hw();
        let report = start_and_list(&mut hw, OPTION_TEST_TONE);
        assert_eq!(report.status, REPORT_OK);
        assert_eq!(report.tone_status, TONE_PLAYED);
        assert!(report.tone_bytes >= TONE_TARGET_BYTES);
        assert!(report.tone_bytes < TONE_TARGET_BYTES + BYTES_PER_READ);
        assert_eq!((report.tone_pin, report.tone_converter), (3, 2));
        // The stream was pointed at the BDL in the DMA page.
        assert_eq!(
            hw.started,
            Some((
                DMA_PHYS + hda_stream::BDL_OFFSET,
                SAMPLE_BYTES,
                hda_stream::FORMAT_48K_16BIT_STEREO
            ))
        );
        // What came out is the tone: stereo pairs, quiet peak, not silence.
        assert!(hw.recorded.len() as u32 >= TONE_TARGET_BYTES / 2);
        for pair in hw.recorded.chunks(2) {
            assert_eq!(pair[0], pair[1]);
        }
        let peak = hw.recorded.iter().map(|s| s.unsigned_abs()).max().unwrap();
        assert_eq!(peak, 4096);
        for (frame, pair) in hw.recorded.chunks(2).enumerate().take(2048) {
            assert_eq!(pair[0], hda_stream::tone_sample(frame));
        }
        // Everything put back: stream stopped and untagged, jack off,
        // converter detached and muted, controller in reset.
        assert!(!hw.running);
        assert_eq!(hw.sd_ctl & (CTL_RUN | CTL_RESET | (0xF << 20)), 0);
        assert_eq!(hw.codec.settings[2].stream_id, 0);
        assert_ne!(hw.codec.settings[2].out_amp & 0x80, 0);
        assert_eq!(hw.codec.settings[3].pin_control, 0);
        assert_eq!(hw.gctl & GCTL_CRST, 0);
    }

    #[test]
    fn real_sound_cards_stay_silent() {
        let mut hw = tone_hw();
        hw.codec.vendor_id = 0x10EC_0269;
        let report = start_and_list(&mut hw, OPTION_TEST_TONE);
        assert_eq!(report.status, REPORT_OK);
        assert_eq!(report.tone_status, TONE_SKIPPED_REAL_HARDWARE);
        assert_eq!(hw.codec.set_commands, 0, "no codec setting changed");
        assert!(hw.recorded.is_empty());
    }

    #[test]
    fn no_tone_unless_asked() {
        let mut hw = tone_hw();
        let report = start_and_list(&mut hw, 0);
        assert_eq!(report.tone_status, TONE_NOT_ASKED);
        assert_eq!(hw.codec.set_commands, 0);
        assert!(hw.recorded.is_empty());
    }

    #[test]
    fn no_tone_without_a_sample_page() {
        let mut hw = tone_hw();
        hw.sample_page = false;
        let report = start_and_list(&mut hw, OPTION_TEST_TONE);
        assert_eq!(report.status, REPORT_OK);
        assert_eq!(report.tone_status, TONE_NO_SAMPLE_PAGE);
        assert_eq!(hw.codec.set_commands, 0);
    }

    #[test]
    fn gives_up_on_a_stream_that_does_not_move() {
        let mut hw = tone_hw();
        hw.lpib_stalled = true;
        let report = start_and_list(&mut hw, OPTION_TEST_TONE);
        assert_eq!(report.status, REPORT_OK);
        assert_eq!(report.tone_status, TONE_TOO_SLOW);
        assert_eq!(report.tone_bytes, 0);
        assert!(report.tone_ms >= 1000);
        assert!(!hw.running);
        assert_eq!(hw.codec.settings[2].stream_id, 0, "converter detached");
    }

    #[test]
    fn stops_early_when_the_clock_stops() {
        let mut hw = tone_hw();
        hw.lpib_stalled = true;
        hw.clock_stopped = true;
        let report = start_and_list(&mut hw, OPTION_TEST_TONE);
        assert_eq!(report.status, REPORT_OK);
        assert_eq!(report.tone_status, TONE_NO_CLOCK);
        assert!(!hw.running);
    }

    #[test]
    fn reports_a_stream_that_will_not_stop() {
        let mut hw = tone_hw();
        hw.stream_stuck = true;
        let report = start_and_list(&mut hw, OPTION_TEST_TONE);
        assert_eq!(report.tone_status, TONE_STREAM_STUCK);
        assert_eq!(report.status, StartError::StopFailed as u32);
        assert_eq!(report.endpoint_count, 2, "jacks still listed");
    }

    #[test]
    fn needs_a_converter_on_the_stream() {
        // Without the converter set to the stream tag, QEMU sends nothing.
        let mut hw = tone_hw();
        leave_reset(&mut hw).unwrap();
        hda_stream::prepare_tone(&mut hw, SAMPLE_PHYS);
        let played = hda_stream::play(&mut hw, SD, 1, 0x0011, 1000, 5_000).unwrap();
        assert!(!played.finished);
        assert_eq!(played.bytes, 0);
        assert_eq!(hw.codec.settings[2].pin_control & PIN_CONTROL_OUT, 0);
    }
}
