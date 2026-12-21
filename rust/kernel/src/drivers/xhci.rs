//! USB xHCI host controllers: discovery.
//!
//! Step 1 of `docs/architecture/usb.md`: recognise an xHCI controller during
//! the kernel's read-only PCI scan and find its register window. Nothing here
//! writes configuration space, sizes a BAR, maps memory or touches the
//! controller. A machine without one simply reports none.
//!
//! xHCI controllers are PCI class 0x0C (serial bus), subclass 0x03 (USB),
//! programming interface 0x30. Their registers live in a memory window named
//! by BAR0, usually 64-bit; QEMU's is 16 KiB, real ones are up to 64 KiB.

use core::ffi::c_void;

use crate::drivers::hda::ConfigRead;
use crate::virtio::ffi::PciConfigReadFn;
use crate::virtio::pci::{BarKind, decode_bar};

/// PCI class code for serial bus controllers.
pub const PCI_CLASS_SERIAL_BUS: u8 = 0x0C;
/// PCI subclass for USB controllers.
pub const PCI_SUBCLASS_USB: u8 = 0x03;
/// Programming interface of xHCI (USB 3) controllers.
pub const PCI_PROG_IF_XHCI: u8 = 0x30;
/// The register window must start on a page; a BAR is aligned to its size,
/// which is at least this.
pub const REGISTER_WINDOW_ALIGN: u64 = 0x1000;
/// Longest controller name, including the terminating NUL.
pub const NAME_MAX: usize = 32;

/// Not an xHCI controller; nothing written to the result.
pub const PROBE_NOT_XHCI: u32 = 0;
/// xHCI controller with a usable register window.
pub const PROBE_OK: u32 = 1;
/// xHCI controller that firmware left without a usable memory window. The
/// result's `error` says why; the controller is left alone.
pub const PROBE_UNUSABLE: u32 = 2;
/// Null callback or result pointer.
pub const PROBE_BAD_ARGUMENT: u32 = 3;

/// Reasons a controller is unusable, stored in [`XhciProbeResult::error`].
pub const ERROR_NONE: u32 = 0;
pub const ERROR_CONFIG_READ: u32 = 1;
pub const ERROR_BAR_UNASSIGNED: u32 = 2;
pub const ERROR_BAR_NOT_MEMORY: u32 = 3;
pub const ERROR_BAR_MISALIGNED: u32 = 4;

const PCI_BAR0_OFFSET: u8 = 0x10;
const PCI_BAR1_OFFSET: u8 = 0x14;

/// Where one controller's registers are, and what to call it.
/// Shared with C as `struct starstruck_xhci_probe_result` (`usb.h`).
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct XhciProbeResult {
    /// Physical address of the register window (0 when unusable).
    pub register_base: u64,
    /// 1 when BAR0 is a 64-bit BAR (it then also uses BAR1).
    pub bar_is_64bit: u32,
    /// One of the `ERROR_*` values.
    pub error: u32,
    /// Plain uppercase ASCII, NUL-terminated, for logs and the Settings page.
    pub name: [u8; NAME_MAX],
}

const _: () = assert!(core::mem::size_of::<XhciProbeResult>() == 48);
const _: () = assert!(core::mem::align_of::<XhciProbeResult>() == 8);

impl Default for XhciProbeResult {
    fn default() -> Self {
        Self {
            register_base: 0,
            bar_is_64bit: 0,
            error: ERROR_NONE,
            name: [0; NAME_MAX],
        }
    }
}

/// Whether a PCI function is an xHCI controller.
pub const fn is_xhci(class_code: u8, subclass: u8, prog_if: u8) -> bool {
    class_code == PCI_CLASS_SERIAL_BUS
        && subclass == PCI_SUBCLASS_USB
        && prog_if == PCI_PROG_IF_XHCI
}

/// A short name for the controller: exact matches for the ones QEMU
/// emulates, then the maker, then a generic name. Built in, so nothing is
/// looked up anywhere.
pub fn controller_name(vendor_id: u16, device_id: u16) -> &'static str {
    match (vendor_id, device_id) {
        (0x1B36, 0x000D) => "QEMU XHCI USB CONTROLLER",
        (0x1033, 0x0194) => "NEC XHCI USB CONTROLLER",
        (0x8086, _) => "INTEL XHCI USB CONTROLLER",
        (0x1022, _) | (0x1002, _) => "AMD XHCI USB CONTROLLER",
        (0x1B21, _) => "ASMEDIA XHCI USB CONTROLLER",
        (0x1912, _) => "RENESAS XHCI USB CONTROLLER",
        (0x1106, _) => "VIA XHCI USB CONTROLLER",
        _ => "XHCI USB CONTROLLER",
    }
}

/// Find the controller's register window from BAR0 (and BAR1 for 64-bit).
pub fn find_register_window(config: &mut impl ConfigRead) -> Result<(u64, bool), u32> {
    let low = config
        .read_dword(PCI_BAR0_OFFSET)
        .ok_or(ERROR_CONFIG_READ)?;
    // Only read BAR1 when BAR0 says it is the lower half of a 64-bit BAR.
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
    if address % REGISTER_WINDOW_ALIGN != 0 {
        return Err(ERROR_BAR_MISALIGNED);
    }
    Ok((address, is_64bit))
}

/// Classify one PCI function and, for an xHCI controller, find its register
/// window. Returns one of the `PROBE_*` values.
pub fn probe(
    class_code: u8,
    subclass: u8,
    prog_if: u8,
    vendor_id: u16,
    device_id: u16,
    config: &mut impl ConfigRead,
    output: &mut XhciProbeResult,
) -> u32 {
    if !is_xhci(class_code, subclass, prog_if) {
        return PROBE_NOT_XHCI;
    }
    let mut result = XhciProbeResult::default();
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
        // SAFETY: the caller of `starstruck_rust_xhci_pci_probe` guarantees
        // that `read` is valid to call with `context`; `value` is a live local.
        let ok = unsafe { (self.read)(self.context, offset, &mut value) };
        (ok != 0).then_some(value)
    }
}

/// C entry point for the kernel's PCI scan. Read-only: config space is only
/// read, through `read`, and only for xHCI controllers.
///
/// # Safety
///
/// `output` must be null or valid for a write of `XhciProbeResult`. `read`
/// must be safe to call with `context` for offsets 0x10 and 0x14 for the
/// duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_xhci_pci_probe(
    class_code: u8,
    subclass: u8,
    prog_if: u8,
    vendor_id: u16,
    device_id: u16,
    read: Option<PciConfigReadFn>,
    context: *mut c_void,
    output: *mut XhciProbeResult,
) -> u32 {
    let Some(read) = read else {
        return PROBE_BAD_ARGUMENT;
    };
    if output.is_null() {
        return PROBE_BAD_ARGUMENT;
    }
    let mut config = CallbackConfig { read, context };
    let mut result = XhciProbeResult::default();
    let status = probe(
        class_code,
        subclass,
        prog_if,
        vendor_id,
        device_id,
        &mut config,
        &mut result,
    );
    if status != PROBE_NOT_XHCI {
        // SAFETY: checked non-null above; the caller guarantees it is writable.
        unsafe { output.write(result) };
    }
    status
}

#[cfg(test)]
mod tests {
    use super::*;

    struct FakeConfig {
        bar0: u32,
        bar1: u32,
        fail: bool,
        reads: u32,
    }

    impl FakeConfig {
        fn new(bar0: u32, bar1: u32) -> Self {
            Self {
                bar0,
                bar1,
                fail: false,
                reads: 0,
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
                PCI_BAR1_OFFSET => Some(self.bar1),
                _ => None,
            }
        }
    }

    fn name_of(result: &XhciProbeResult) -> &str {
        let end = result.name.iter().position(|&b| b == 0).unwrap();
        core::str::from_utf8(&result.name[..end]).unwrap()
    }

    #[test]
    fn recognises_only_xhci() {
        assert!(is_xhci(0x0C, 0x03, 0x30));
        assert!(!is_xhci(0x0C, 0x03, 0x20)); // EHCI
        assert!(!is_xhci(0x0C, 0x03, 0x10)); // OHCI
        assert!(!is_xhci(0x0C, 0x03, 0x00)); // UHCI
        assert!(!is_xhci(0x0C, 0x05, 0x30));
        assert!(!is_xhci(0x04, 0x03, 0x30));
    }

    #[test]
    fn other_devices_read_nothing_and_write_nothing() {
        let mut config = FakeConfig::new(0xFEB0_0004, 0);
        let mut result = XhciProbeResult::default();
        result.register_base = 7;
        let status = probe(0x0C, 0x03, 0x20, 0x8086, 0x1234, &mut config, &mut result);
        assert_eq!(status, PROBE_NOT_XHCI);
        assert_eq!(config.reads, 0);
        assert_eq!(result.register_base, 7);
    }

    #[test]
    fn qemu_controller_with_64bit_bar() {
        // QEMU's qemu-xhci: 64-bit, non-prefetchable memory BAR.
        let mut config = FakeConfig::new(0xFEB4_0004, 0x0000_0001);
        let mut result = XhciProbeResult::default();
        let status = probe(0x0C, 0x03, 0x30, 0x1B36, 0x000D, &mut config, &mut result);
        assert_eq!(status, PROBE_OK);
        assert_eq!(result.register_base, 0x1_FEB4_0000);
        assert_eq!(result.bar_is_64bit, 1);
        assert_eq!(result.error, ERROR_NONE);
        assert_eq!(name_of(&result), "QEMU XHCI USB CONTROLLER");
    }

    #[test]
    fn controller_with_32bit_bar_reads_only_bar0() {
        let mut config = FakeConfig::new(0xFEB4_0000, 0xDEAD_BEEF);
        let mut result = XhciProbeResult::default();
        let status = probe(0x0C, 0x03, 0x30, 0x1912, 0x0015, &mut config, &mut result);
        assert_eq!(status, PROBE_OK);
        assert_eq!(result.register_base, 0xFEB4_0000);
        assert_eq!(result.bar_is_64bit, 0);
        assert_eq!(config.reads, 1);
        assert_eq!(name_of(&result), "RENESAS XHCI USB CONTROLLER");
    }

    #[test]
    fn unusable_windows_are_reported() {
        let cases = [
            (0x0000_0000, ERROR_BAR_UNASSIGNED),
            (0x0000_C001, ERROR_BAR_NOT_MEMORY),
            (0xFEB4_0800, ERROR_BAR_MISALIGNED),
        ];
        for (bar0, error) in cases {
            let mut config = FakeConfig::new(bar0, 0);
            let mut result = XhciProbeResult::default();
            let status = probe(0x0C, 0x03, 0x30, 0x8086, 0xA36D, &mut config, &mut result);
            assert_eq!(status, PROBE_UNUSABLE, "bar0 {bar0:#x}");
            assert_eq!(result.error, error, "bar0 {bar0:#x}");
            assert_eq!(result.register_base, 0);
            assert_eq!(name_of(&result), "INTEL XHCI USB CONTROLLER");
        }
        let mut config = FakeConfig::new(0, 0);
        config.fail = true;
        let mut result = XhciProbeResult::default();
        assert_eq!(
            probe(0x0C, 0x03, 0x30, 0, 0, &mut config, &mut result),
            PROBE_UNUSABLE
        );
        assert_eq!(result.error, ERROR_CONFIG_READ);
        assert_eq!(name_of(&result), "XHCI USB CONTROLLER");
    }

    #[test]
    fn names_fit_with_a_nul() {
        for vendor in [
            0x1B36, 0x1033, 0x8086, 0x1022, 0x1002, 0x1B21, 0x1912, 0x1106, 0,
        ] {
            let name = controller_name(vendor, if vendor == 0x1B36 { 0x000D } else { 0x0194 });
            assert!(name.len() < NAME_MAX, "{name}");
            assert!(name.bytes().all(|b| b.is_ascii_uppercase() || b == b' '));
        }
    }

    unsafe extern "C" fn read_qemu_bar(_context: *mut c_void, offset: u8, value: *mut u32) -> i32 {
        let data = match offset {
            PCI_BAR0_OFFSET => 0xFEB4_0004,
            PCI_BAR1_OFFSET => 0,
            _ => return 0,
        };
        // SAFETY: the probe passes a live local.
        unsafe { value.write(data) };
        1
    }

    #[test]
    fn c_entry_point_checks_its_arguments() {
        let mut result = XhciProbeResult::default();
        // SAFETY: the callback and output are valid for the call.
        let status = unsafe {
            starstruck_rust_xhci_pci_probe(
                0x0C,
                0x03,
                0x30,
                0x1B36,
                0x000D,
                Some(read_qemu_bar),
                core::ptr::null_mut(),
                &mut result,
            )
        };
        assert_eq!(status, PROBE_OK);
        assert_eq!(result.register_base, 0xFEB4_0000);
        // SAFETY: null output is refused before any use.
        let status = unsafe {
            starstruck_rust_xhci_pci_probe(
                0x0C,
                0x03,
                0x30,
                0,
                0,
                Some(read_qemu_bar),
                core::ptr::null_mut(),
                core::ptr::null_mut(),
            )
        };
        assert_eq!(status, PROBE_BAD_ARGUMENT);
        // SAFETY: a missing callback is refused before any use.
        let status = unsafe {
            starstruck_rust_xhci_pci_probe(
                0x0C,
                0x03,
                0x30,
                0,
                0,
                None,
                core::ptr::null_mut(),
                &mut result,
            )
        };
        assert_eq!(status, PROBE_BAD_ARGUMENT);
    }
}
