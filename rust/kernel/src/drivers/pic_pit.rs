//! Legacy 8259 PIC and 8253/8254 PIT setup.
//!
//! This replaces `kernel/x86_64/interrupts.c` and the PIC/PIT helpers that
//! lived as static functions in `kernel/x86_64/kernel.c`. The C header
//! `kernel/x86_64/interrupts.h` declares the exported functions, so the C
//! kernel calls them by the names below. The IRQ dispatch itself (which
//! device to service for which vector) stays in `kernel.c`.
//!
//! The port sequences are written against the small [`PortOut`] trait so host
//! tests can record them; [`HardwarePorts`] does real `out` instructions and
//! is only used by the exported functions, which only the kernel calls.

use core::ffi::c_int;

/// Master PIC command and data ports.
pub const PIC1_COMMAND: u16 = 0x20;
pub const PIC1_DATA: u16 = 0x21;
/// Slave PIC command and data ports.
pub const PIC2_COMMAND: u16 = 0xA0;
pub const PIC2_DATA: u16 = 0xA1;
/// An unused port; writing to it gives the PIC a moment between commands.
pub const IO_WAIT_PORT: u16 = 0x80;

/// ICW1: start initialization, ICW4 follows.
const ICW1_INIT_WITH_ICW4: u8 = 0x11;
/// ICW2: vector offsets. IRQ0-7 become 0x20-0x27, IRQ8-15 become 0x28-0x2F.
pub const MASTER_VECTOR_BASE: u8 = 0x20;
pub const SLAVE_VECTOR_BASE: u8 = 0x28;
/// ICW3: the slave hangs off the master's IRQ2 line.
const ICW3_MASTER_HAS_SLAVE_ON_IRQ2: u8 = 0x04;
const ICW3_SLAVE_CASCADE_IDENTITY: u8 = 0x02;
/// ICW4: 8086 mode.
const ICW4_8086: u8 = 0x01;
/// OCW2: non-specific end of interrupt.
const PIC_END_OF_INTERRUPT: u8 = 0x20;
const ALL_MASKED: u8 = 0xFF;

pub const PIT_CHANNEL0: u16 = 0x40;
pub const PIT_COMMAND: u16 = 0x43;
/// Channel 0, low byte then high byte, square-wave mode, binary divisor.
const PIT_CHANNEL0_SQUARE_WAVE: u8 = 0x36;

/// PIT input clock, in Hz. Matches `STARSTRUCK_PIT_INPUT_HZ`.
pub const PIT_INPUT_HZ: u32 = 1_193_182;
/// Slowest rate whose divisor still fits in 16 bits. Matches `STARSTRUCK_PIT_MIN_HZ`.
pub const PIT_MIN_HZ: u32 = 19;
/// Fastest rate (divisor 1). Matches `STARSTRUCK_PIT_MAX_HZ`.
pub const PIT_MAX_HZ: u32 = PIT_INPUT_HZ;

/// Something that can write a byte to an I/O port.
pub trait PortOut {
    fn out8(&mut self, port: u16, value: u8);
}

/// Something that can read a byte from an I/O port.
pub trait PortIn {
    fn in8(&mut self, port: u16) -> u8;
}

/// Real port I/O with the x86 `out` and `in` instructions.
pub struct HardwarePorts;

impl PortIn for HardwarePorts {
    fn in8(&mut self, port: u16) -> u8 {
        let value: u8;
        // SAFETY: as for `out8`: kernel only, ring 0, legacy PIT ports.
        unsafe {
            core::arch::asm!(
                "in al, dx",
                in("dx") port,
                out("al") value,
                options(nomem, nostack, preserves_flags)
            );
        }
        value
    }
}

impl PortOut for HardwarePorts {
    fn out8(&mut self, port: u16, value: u8) {
        // SAFETY: only the kernel calls the exported functions that use this,
        // at ring 0, on the legacy PIC and PIT ports.
        unsafe {
            core::arch::asm!(
                "out dx, al",
                in("dx") port,
                in("al") value,
                options(nomem, nostack, preserves_flags)
            );
        }
    }
}

fn io_wait(io: &mut impl PortOut) {
    io.out8(IO_WAIT_PORT, 0);
}

/// Remaps both PICs to vectors 0x20-0x2F and masks every IRQ line.
///
/// Every line stays masked until its handler is installed and the kernel
/// unmasks it with [`set_masks`].
pub fn remap_and_mask(io: &mut impl PortOut) {
    let steps = [
        (PIC1_COMMAND, ICW1_INIT_WITH_ICW4),
        (PIC2_COMMAND, ICW1_INIT_WITH_ICW4),
        (PIC1_DATA, MASTER_VECTOR_BASE),
        (PIC2_DATA, SLAVE_VECTOR_BASE),
        (PIC1_DATA, ICW3_MASTER_HAS_SLAVE_ON_IRQ2),
        (PIC2_DATA, ICW3_SLAVE_CASCADE_IDENTITY),
        (PIC1_DATA, ICW4_8086),
        (PIC2_DATA, ICW4_8086),
    ];
    for (port, value) in steps {
        io.out8(port, value);
        io_wait(io);
    }
    set_masks(io, ALL_MASKED, ALL_MASKED);
}

/// Writes the interrupt masks. A set bit masks (disables) that IRQ line.
pub fn set_masks(io: &mut impl PortOut, master_mask: u8, slave_mask: u8) {
    io.out8(PIC1_DATA, master_mask);
    io.out8(PIC2_DATA, slave_mask);
}

/// Acknowledges a PIC interrupt. Slave vectors (0x28-0x2F) acknowledge the
/// slave first and then the master; other vectors outside 0x20-0x2F write
/// nothing.
pub fn end_of_interrupt(io: &mut impl PortOut, vector: u64) {
    let master_base = u64::from(MASTER_VECTOR_BASE);
    let slave_base = u64::from(SLAVE_VECTOR_BASE);
    if (slave_base..slave_base + 8).contains(&vector) {
        io.out8(PIC2_COMMAND, PIC_END_OF_INTERRUPT);
    }
    if (master_base..slave_base + 8).contains(&vector) {
        io.out8(PIC1_COMMAND, PIC_END_OF_INTERRUPT);
    }
}

/// Rounded PIT channel-0 divisor for `frequency_hz`, in 1..=65535, or `None`
/// when the rate is outside [`PIT_MIN_HZ`]..=[`PIT_MAX_HZ`].
pub fn pit_divisor(frequency_hz: u32) -> Option<u16> {
    if !(PIT_MIN_HZ..=PIT_MAX_HZ).contains(&frequency_hz) {
        return None;
    }
    let hz = u64::from(frequency_hz);
    let divisor = (u64::from(PIT_INPUT_HZ) + hz / 2) / hz;
    match u16::try_from(divisor) {
        Ok(value) if value != 0 => Some(value),
        _ => None,
    }
}

/// Starts PIT channel 0 as a periodic timer at `frequency_hz`. Returns false
/// and writes nothing when the rate is out of range.
pub fn pit_start(io: &mut impl PortOut, frequency_hz: u32) -> bool {
    let Some(divisor) = pit_divisor(frequency_hz) else {
        return false;
    };
    let [low, high] = divisor.to_le_bytes();
    io.out8(PIT_COMMAND, PIT_CHANNEL0_SQUARE_WAVE);
    io.out8(PIT_CHANNEL0, low);
    io.out8(PIT_CHANNEL0, high);
    true
}

/// PIT command: latch channel 0's count so both bytes come from one moment.
const PIT_LATCH_CHANNEL0: u8 = 0x00;

/// Reads PIT channel 0's current count. Changes nothing about the timer.
pub fn pit_read_count(io: &mut (impl PortOut + PortIn)) -> u16 {
    io.out8(PIT_COMMAND, PIT_LATCH_CHANNEL0);
    let low = io.in8(PIT_CHANNEL0);
    let high = io.in8(PIT_CHANNEL0);
    u16::from_le_bytes([low, high])
}

/// Measures time from PIT channel 0 counts, with interrupts on or off.
///
/// Channel 0 runs in square-wave mode ([`pit_start`]): the count falls by 2
/// per input clock from the divisor to 0, reloads, and does that twice per
/// period. Read it more often than every half period (5 ms at 100 Hz) for
/// exact results; reading less often only makes the clock run slow, never
/// fast, so a timeout measured with it can come late but never early.
#[derive(Clone, Copy, Debug)]
pub struct PitClock {
    last: u16,
    /// Highest count seen: the divisor, once a full half period has passed.
    reload: u16,
    /// Count steps seen so far (two per input clock).
    steps: u64,
}

impl PitClock {
    pub fn new(count: u16) -> Self {
        Self {
            last: count,
            reload: count,
            steps: 0,
        }
    }

    /// Takes a new count and returns microseconds since [`PitClock::new`].
    pub fn update(&mut self, count: u16) -> u64 {
        if count > self.reload {
            self.reload = count;
        }
        let fallen = if count <= self.last {
            self.last - count
        } else {
            // Reloaded: down to 0 from `last`, then from `reload` to `count`.
            self.last + (self.reload - count)
        };
        self.steps += u64::from(fallen);
        self.last = count;
        self.micros()
    }

    pub fn micros(&self) -> u64 {
        self.steps * 1_000_000 / (2 * u64::from(PIT_INPUT_HZ))
    }
}

/// C ABI: returns 1 and writes the divisor, or 0 for a bad rate or null.
///
/// # Safety
/// `divisor_out` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_pit_compute_divisor(
    frequency_hz: u32,
    divisor_out: *mut u16,
) -> c_int {
    if divisor_out.is_null() {
        return 0;
    }
    match pit_divisor(frequency_hz) {
        Some(divisor) => {
            // SAFETY: non-null and writable per the caller contract.
            unsafe { divisor_out.write(divisor) };
            1
        }
        None => 0,
    }
}

/// C ABI: disables interrupts, remaps the PICs and masks every line.
///
/// # Safety
/// Kernel only, at ring 0. Leaves interrupts disabled.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_pic_remap_and_mask() {
    // SAFETY: ring 0 per the caller contract.
    unsafe { core::arch::asm!("cli", options(nostack)) };
    remap_and_mask(&mut HardwarePorts);
}

/// C ABI: writes the master and slave interrupt masks.
///
/// # Safety
/// Kernel only, at ring 0.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_pic_set_masks(master_mask: u8, slave_mask: u8) {
    set_masks(&mut HardwarePorts, master_mask, slave_mask);
}

/// C ABI: acknowledges the interrupt for `vector` at the PIC(s).
///
/// # Safety
/// Kernel only, at ring 0, from the IRQ path.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_pic_end_of_interrupt(vector: u64) {
    end_of_interrupt(&mut HardwarePorts, vector);
}

/// C ABI: starts the PIT at `frequency_hz`; returns 0, writing nothing, for a
/// rate out of range.
///
/// # Safety
/// Kernel only, at ring 0.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_pit_start(frequency_hz: u32) -> c_int {
    c_int::from(pit_start(&mut HardwarePorts, frequency_hz))
}

#[cfg(test)]
mod tests {
    extern crate std;
    use super::*;
    use std::vec::Vec;

    #[derive(Default)]
    struct Recorder(Vec<(u16, u8)>);

    impl PortOut for Recorder {
        fn out8(&mut self, port: u16, value: u8) {
            self.0.push((port, value));
        }
    }

    #[test]
    fn remap_sequence_matches_the_old_c_code() {
        let mut io = Recorder::default();
        remap_and_mask(&mut io);
        let expected = [
            (0x20, 0x11),
            (0x80, 0),
            (0xA0, 0x11),
            (0x80, 0),
            (0x21, 0x20),
            (0x80, 0),
            (0xA1, 0x28),
            (0x80, 0),
            (0x21, 0x04),
            (0x80, 0),
            (0xA1, 0x02),
            (0x80, 0),
            (0x21, 0x01),
            (0x80, 0),
            (0xA1, 0x01),
            (0x80, 0),
            (0x21, 0xFF),
            (0xA1, 0xFF),
        ];
        assert_eq!(io.0, expected);
    }

    #[test]
    fn masks_are_written_master_then_slave() {
        let mut io = Recorder::default();
        set_masks(&mut io, 0xFE, 0xEF);
        assert_eq!(io.0, [(0x21, 0xFE), (0xA1, 0xEF)]);
    }

    #[test]
    fn end_of_interrupt_by_vector() {
        for vector in 0u64..0x40 {
            let mut io = Recorder::default();
            end_of_interrupt(&mut io, vector);
            let expected: &[(u16, u8)] = match vector {
                0x20..=0x27 => &[(0x20, 0x20)],
                0x28..=0x2F => &[(0xA0, 0x20), (0x20, 0x20)],
                _ => &[],
            };
            assert_eq!(io.0, expected, "vector {vector:#x}");
        }
        let mut io = Recorder::default();
        end_of_interrupt(&mut io, u64::MAX);
        assert!(io.0.is_empty());
    }

    #[test]
    fn divisor_matches_the_c_tests_and_bounds() {
        assert_eq!(pit_divisor(100), Some(11932));
        assert_eq!(pit_divisor(1000), Some(1193));
        assert_eq!(pit_divisor(PIT_MAX_HZ), Some(1));
        assert!(pit_divisor(PIT_MIN_HZ).is_some());
        assert_eq!(pit_divisor(0), None);
        assert_eq!(pit_divisor(PIT_MIN_HZ - 1), None);
        assert_eq!(pit_divisor(PIT_MAX_HZ + 1), None);
        assert_eq!(pit_divisor(u32::MAX), None);
        for hz in PIT_MIN_HZ..=PIT_MAX_HZ {
            let divisor = pit_divisor(hz).unwrap();
            assert!(divisor >= 1);
        }
    }

    #[test]
    fn pit_start_writes_mode_then_divisor() {
        let mut io = Recorder::default();
        assert!(pit_start(&mut io, 100));
        assert_eq!(io.0, [(0x43, 0x36), (0x40, 0x9C), (0x40, 0x2E)]);

        let mut io = Recorder::default();
        assert!(!pit_start(&mut io, 0));
        assert!(io.0.is_empty(), "a bad rate writes nothing");
    }

    #[test]
    fn c_abi_divisor_rejects_null_and_bad_rates() {
        let mut divisor = 7u16;
        unsafe {
            assert_eq!(
                starstruck_pit_compute_divisor(100, core::ptr::null_mut()),
                0
            );
            assert_eq!(starstruck_pit_compute_divisor(1, &mut divisor), 0);
            assert_eq!(divisor, 7, "a failed call leaves the output alone");
            assert_eq!(starstruck_pit_compute_divisor(100, &mut divisor), 1);
        }
        assert_eq!(divisor, 11932);
    }

    #[test]
    fn latches_then_reads_low_then_high() {
        struct Pit {
            outs: Vec<(u16, u8)>,
            bytes: Vec<u8>,
        }
        impl PortOut for Pit {
            fn out8(&mut self, port: u16, value: u8) {
                self.outs.push((port, value));
            }
        }
        impl PortIn for Pit {
            fn in8(&mut self, port: u16) -> u8 {
                assert_eq!(port, PIT_CHANNEL0);
                self.bytes.remove(0)
            }
        }
        let mut pit = Pit {
            outs: Vec::new(),
            bytes: std::vec![0x34, 0x12],
        };
        assert_eq!(pit_read_count(&mut pit), 0x1234);
        assert_eq!(pit.outs, std::vec![(PIT_COMMAND, 0x00)]);
    }

    #[test]
    fn clock_counts_square_wave_steps_across_reloads() {
        let divisor = pit_divisor(100).unwrap();
        let mut clock = PitClock::new(divisor);
        // A full period is two half periods of `divisor` steps each: 10 ms.
        let mut micros = 0;
        let mut count = divisor;
        for _ in 0..40 {
            // Quarter-half-period jumps, reloading at the bottom.
            count = if count >= divisor / 4 {
                count - divisor / 4
            } else {
                divisor - (divisor / 4 - count)
            };
            micros = clock.update(count);
        }
        // 40 jumps of a quarter half period = 10 half periods = 50 ms.
        assert!((49_900..=50_100).contains(&micros), "{micros}");
    }

    #[test]
    fn clock_never_runs_backwards() {
        let mut clock = PitClock::new(500);
        let mut last = 0;
        for count in [400, 400, 100, 11000, 9000, 3, 11931, 50] {
            let now = clock.update(count);
            assert!(now >= last);
            last = now;
        }
    }
}
