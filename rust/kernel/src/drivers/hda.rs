//! Intel High Definition Audio: controller discovery.
//!
//! This is step 2 of `docs/architecture/audio.md`: recognise an HD Audio
//! controller during the kernel's read-only PCI scan and find its register
//! window. Nothing here writes configuration space, sizes a BAR, maps memory
//! or touches the controller; starting it is the next step. A machine with no
//! HD Audio controller simply reports none, so sound never blocks boot.
//!
//! HD Audio controllers are PCI class 0x04 (multimedia), subclass 0x03
//! (HD Audio). Their registers live in a 16 KiB memory window named by BAR0,
//! which may be 32-bit or 64-bit.

use core::ffi::c_void;

use crate::virtio::ffi::PciConfigReadFn;
use crate::virtio::pci::{BarKind, decode_bar};

/// PCI class code for multimedia devices.
pub const PCI_CLASS_MULTIMEDIA: u8 = 0x04;
/// PCI subclass for High Definition Audio controllers.
pub const PCI_SUBCLASS_HDA: u8 = 0x03;
/// Size of the HD Audio register window, from the HD Audio specification.
pub const REGISTER_WINDOW_BYTES: u64 = 0x4000;
/// Longest controller name, including the terminating NUL.
pub const NAME_MAX: usize = 32;

/// Not an HD Audio controller; nothing written to the result.
pub const PROBE_NOT_HDA: u32 = 0;
/// HD Audio controller with a usable register window.
pub const PROBE_OK: u32 = 1;
/// HD Audio controller that firmware left without a usable memory window.
/// The result's `error` says why; the controller is left alone.
pub const PROBE_UNUSABLE: u32 = 2;
/// Null callback or result pointer.
pub const PROBE_BAD_ARGUMENT: u32 = 3;

/// Reasons a controller is unusable, stored in [`HdaProbeResult::error`].
pub const ERROR_NONE: u32 = 0;
pub const ERROR_CONFIG_READ: u32 = 1;
pub const ERROR_BAR_UNASSIGNED: u32 = 2;
pub const ERROR_BAR_NOT_MEMORY: u32 = 3;
pub const ERROR_BAR_MISALIGNED: u32 = 4;

const PCI_BAR0_OFFSET: u8 = 0x10;
const PCI_BAR1_OFFSET: u8 = 0x14;

/// Where one controller's registers are, and what to call it.
/// Shared with C as `struct starstruck_hda_probe_result` (`hda_probe.h`).
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct HdaProbeResult {
    /// Physical address of the 16 KiB register window (0 when unusable).
    pub register_base: u64,
    /// 1 when BAR0 is a 64-bit BAR (it then also uses BAR1).
    pub bar_is_64bit: u32,
    /// One of the `ERROR_*` values.
    pub error: u32,
    /// Plain uppercase ASCII, NUL-terminated, for logs and the Settings page.
    pub name: [u8; NAME_MAX],
}

const _: () = assert!(core::mem::size_of::<HdaProbeResult>() == 48);
const _: () = assert!(core::mem::align_of::<HdaProbeResult>() == 8);

impl Default for HdaProbeResult {
    fn default() -> Self {
        Self {
            register_base: 0,
            bar_is_64bit: 0,
            error: ERROR_NONE,
            name: [0; NAME_MAX],
        }
    }
}

/// Whether a PCI function is an HD Audio controller.
pub const fn is_hda(class_code: u8, subclass: u8) -> bool {
    class_code == PCI_CLASS_MULTIMEDIA && subclass == PCI_SUBCLASS_HDA
}

/// A short name for the controller. Exact matches for the controllers QEMU
/// emulates, then the maker, then a generic name. Built in, so nothing is
/// looked up anywhere.
pub fn controller_name(vendor_id: u16, device_id: u16) -> &'static str {
    match (vendor_id, device_id) {
        (0x8086, 0x2668) => "INTEL ICH6 HD AUDIO",
        (0x8086, 0x293E) => "INTEL ICH9 HD AUDIO",
        (0x8086, _) => "INTEL HD AUDIO",
        (0x1002, _) | (0x1022, _) => "AMD HD AUDIO",
        (0x10DE, _) => "NVIDIA HD AUDIO",
        (0x1106, _) => "VIA HD AUDIO",
        _ => "HD AUDIO CONTROLLER",
    }
}

/// Reads configuration dwords; implemented over the C callback and by tests.
pub trait ConfigRead {
    fn read_dword(&mut self, offset: u8) -> Option<u32>;
}

/// Find the controller's register window from BAR0 (and BAR1 for 64-bit).
pub fn find_register_window(config: &mut impl ConfigRead) -> Result<(u64, bool), u32> {
    let low = config
        .read_dword(PCI_BAR0_OFFSET)
        .ok_or(ERROR_CONFIG_READ)?;
    // Only read BAR1 when BAR0 says it is the upper half of a 64-bit BAR.
    let is_64bit = low & 0x1 == 0 && (low >> 1) & 0x3 == 0b10;
    let high = if is_64bit {
        config
            .read_dword(PCI_BAR1_OFFSET)
            .ok_or(ERROR_CONFIG_READ)?
    } else {
        0
    };
    let address = match decode_bar(low, high) {
        BarKind::Memory32 { address, .. } => address as u64,
        BarKind::Memory64 { address, .. } => address,
        BarKind::Unassigned => return Err(ERROR_BAR_UNASSIGNED),
        BarKind::Io { .. } | BarKind::Reserved => return Err(ERROR_BAR_NOT_MEMORY),
    };
    // A BAR is aligned to its own size; anything else means firmware did
    // not give it a real 16 KiB window.
    if address % REGISTER_WINDOW_BYTES != 0 {
        return Err(ERROR_BAR_MISALIGNED);
    }
    Ok((address, is_64bit))
}

/// Classify one PCI function and, for an HD Audio controller, find its
/// register window. Returns one of the `PROBE_*` values.
pub fn probe(
    class_code: u8,
    subclass: u8,
    vendor_id: u16,
    device_id: u16,
    config: &mut impl ConfigRead,
    output: &mut HdaProbeResult,
) -> u32 {
    if !is_hda(class_code, subclass) {
        return PROBE_NOT_HDA;
    }
    let mut result = HdaProbeResult::default();
    let name = controller_name(vendor_id, device_id).as_bytes();
    let length = name.len().min(NAME_MAX - 1);
    result.name[..length].copy_from_slice(&name[..length]);
    let status = match find_register_window(config) {
        Ok((address, is_64bit)) => {
            result.register_base = address;
            result.bar_is_64bit = is_64bit as u32;
            PROBE_OK
        }
        Err(error) => {
            result.error = error;
            PROBE_UNUSABLE
        }
    };
    *output = result;
    status
}

struct CallbackConfig {
    read: PciConfigReadFn,
    context: *mut c_void,
}

impl ConfigRead for CallbackConfig {
    fn read_dword(&mut self, offset: u8) -> Option<u32> {
        let mut value = 0u32;
        // SAFETY: the caller of `starstruck_rust_hda_pci_probe` guarantees
        // that `read` is valid to call with `context`; `value` is a live local.
        let ok = unsafe { (self.read)(self.context, offset, &mut value) };
        (ok != 0).then_some(value)
    }
}

/// C entry point for the kernel's PCI scan. Read-only: config space is only
/// read, through `read`, and only for HD Audio controllers.
///
/// # Safety
///
/// `output` must be null or valid for a write of `HdaProbeResult`. `read`
/// must be safe to call with `context` for offsets 0x10 and 0x14 for the
/// duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_hda_pci_probe(
    class_code: u8,
    subclass: u8,
    vendor_id: u16,
    device_id: u16,
    read: Option<PciConfigReadFn>,
    context: *mut c_void,
    output: *mut HdaProbeResult,
) -> u32 {
    let Some(read) = read else {
        return PROBE_BAD_ARGUMENT;
    };
    if output.is_null() {
        return PROBE_BAD_ARGUMENT;
    }
    let mut config = CallbackConfig { read, context };
    let mut result = HdaProbeResult::default();
    let status = probe(
        class_code,
        subclass,
        vendor_id,
        device_id,
        &mut config,
        &mut result,
    );
    if status != PROBE_NOT_HDA {
        // SAFETY: checked non-null above; the caller guarantees it is writable.
        unsafe { output.write(result) };
    }
    status
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Fake config space: BAR0 and BAR1, counting every read.
    struct FakeConfig {
        bar0: u32,
        bar1: u32,
        fail: bool,
        reads: u32,
        bar1_reads: u32,
    }

    impl FakeConfig {
        fn new(bar0: u32, bar1: u32) -> Self {
            Self {
                bar0,
                bar1,
                fail: false,
                reads: 0,
                bar1_reads: 0,
            }
        }
    }

    impl ConfigRead for FakeConfig {
        fn read_dword(&mut self, offset: u8) -> Option<u32> {
            self.reads += 1;
            if self.fail {
                return None;
            }
            match offset {
                PCI_BAR0_OFFSET => Some(self.bar0),
                PCI_BAR1_OFFSET => {
                    self.bar1_reads += 1;
                    Some(self.bar1)
                }
                _ => Some(0),
            }
        }
    }

    fn name_of(result: &HdaProbeResult) -> &str {
        let end = result.name.iter().position(|&b| b == 0).unwrap();
        core::str::from_utf8(&result.name[..end]).unwrap()
    }

    #[test]
    fn ignores_everything_that_is_not_hd_audio() {
        let mut config = FakeConfig::new(0xFEBF_0000, 0);
        let mut out = HdaProbeResult::default();
        // Network card, legacy audio (0x04/0x01), and a display controller.
        for (class, subclass) in [(0x02, 0x00), (0x04, 0x01), (0x03, 0x00)] {
            assert_eq!(
                probe(class, subclass, 0x8086, 0x293E, &mut config, &mut out),
                PROBE_NOT_HDA
            );
        }
        assert_eq!(config.reads, 0, "non-audio devices are not read at all");
        assert_eq!(out, HdaProbeResult::default());
    }

    #[test]
    fn finds_32bit_window_of_qemu_ich9() {
        let mut config = FakeConfig::new(0xFEBF_0000, 0xDEAD_BEEF);
        let mut out = HdaProbeResult::default();
        assert_eq!(
            probe(0x04, 0x03, 0x8086, 0x293E, &mut config, &mut out),
            PROBE_OK
        );
        assert_eq!(out.register_base, 0xFEBF_0000);
        assert_eq!(out.bar_is_64bit, 0);
        assert_eq!(out.error, ERROR_NONE);
        assert_eq!(name_of(&out), "INTEL ICH9 HD AUDIO");
        assert_eq!(config.bar1_reads, 0, "BAR1 is untouched for a 32-bit BAR");
    }

    #[test]
    fn finds_64bit_window() {
        // Memory, 64-bit type (0b10 << 1), prefetchable off.
        let mut config = FakeConfig::new(0x8000_4004, 0x0000_0001);
        let mut out = HdaProbeResult::default();
        assert_eq!(
            probe(0x04, 0x03, 0x10DE, 0x10F1, &mut config, &mut out),
            PROBE_OK
        );
        assert_eq!(out.register_base, 0x1_8000_4000);
        assert_eq!(out.bar_is_64bit, 1);
        assert_eq!(name_of(&out), "NVIDIA HD AUDIO");
    }

    #[test]
    fn reports_unusable_windows_without_failing() {
        let cases = [
            (0x0000_0000, ERROR_BAR_UNASSIGNED),
            (0x0000_C001, ERROR_BAR_NOT_MEMORY),
            (0xFEBF_1000, ERROR_BAR_MISALIGNED),
        ];
        for (bar0, error) in cases {
            let mut config = FakeConfig::new(bar0, 0);
            let mut out = HdaProbeResult::default();
            assert_eq!(
                probe(0x04, 0x03, 0x8086, 0x2668, &mut config, &mut out),
                PROBE_UNUSABLE
            );
            assert_eq!(out.error, error);
            assert_eq!(out.register_base, 0);
            assert_eq!(name_of(&out), "INTEL ICH6 HD AUDIO");
        }
        let mut config = FakeConfig::new(0xFEBF_0000, 0);
        config.fail = true;
        let mut out = HdaProbeResult::default();
        assert_eq!(
            probe(0x04, 0x03, 0x1234, 0x0001, &mut config, &mut out),
            PROBE_UNUSABLE
        );
        assert_eq!(out.error, ERROR_CONFIG_READ);
        assert_eq!(name_of(&out), "HD AUDIO CONTROLLER");
    }

    #[test]
    fn names_fit_and_are_plain_uppercase() {
        for vendor in [0x8086, 0x1002, 0x1022, 0x10DE, 0x1106, 0x0000] {
            let name = controller_name(vendor, 0);
            assert!(name.len() < NAME_MAX);
            assert!(
                name.bytes()
                    .all(|b| b == b' ' || b.is_ascii_uppercase() || b.is_ascii_digit())
            );
        }
    }

    unsafe extern "C" fn fake_read(context: *mut c_void, offset: u8, value: *mut u32) -> i32 {
        // SAFETY: tests pass a pointer to a live u32 holding BAR0.
        let bar0 = unsafe { *(context as *const u32) };
        let reading = if offset == PCI_BAR0_OFFSET { bar0 } else { 0 };
        // SAFETY: `value` points at the probe's local.
        unsafe { value.write(reading) };
        1
    }

    #[test]
    fn c_entry_point_checks_arguments_and_writes_only_for_hd_audio() {
        let mut bar0: u32 = 0xFEBF_0000;
        let context = &mut bar0 as *mut u32 as *mut c_void;
        let mut out = HdaProbeResult::default();
        out.error = 99;
        // SAFETY: valid pointers throughout.
        unsafe {
            assert_eq!(
                starstruck_rust_hda_pci_probe(4, 3, 0x8086, 0x293E, None, context, &mut out),
                PROBE_BAD_ARGUMENT
            );
            assert_eq!(
                starstruck_rust_hda_pci_probe(
                    4,
                    3,
                    0x8086,
                    0x293E,
                    Some(fake_read),
                    context,
                    core::ptr::null_mut()
                ),
                PROBE_BAD_ARGUMENT
            );
            assert_eq!(
                starstruck_rust_hda_pci_probe(
                    2,
                    0,
                    0x8086,
                    0x10D3,
                    Some(fake_read),
                    context,
                    &mut out
                ),
                PROBE_NOT_HDA
            );
            assert_eq!(out.error, 99, "untouched for other devices");
            assert_eq!(
                starstruck_rust_hda_pci_probe(
                    4,
                    3,
                    0x8086,
                    0x293E,
                    Some(fake_read),
                    context,
                    &mut out
                ),
                PROBE_OK
            );
        }
        assert_eq!(out.register_base, 0xFEBF_0000);
        assert_eq!(out.error, ERROR_NONE);
    }
}
