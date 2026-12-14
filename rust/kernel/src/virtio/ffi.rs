//! C ABI for read-only virtio PCI discovery.
//!
//! The C kernel walks the PCI bus and, for each function, asks Rust whether
//! it is a virtio device and whether its capability list describes a usable
//! modern register layout. Rust reads configuration space only through the
//! callback the caller supplies, and never writes it.

use core::ffi::c_void;

use super::pci::{
    PciConfigSpace, VirtioCapabilityError, VirtioDeviceKind, VirtioRegion, classify_device,
    parse_virtio_capabilities,
};

/// Reads one dword of the probed function's configuration space.
///
/// Must return non-zero and store the value on success, or return zero.
pub type PciConfigReadFn =
    unsafe extern "C" fn(context: *mut c_void, offset: u8, value: *mut u32) -> i32;

pub const PROBE_NOT_VIRTIO: u32 = 0;
pub const PROBE_OK: u32 = 1;
pub const PROBE_INVALID_LAYOUT: u32 = 2;
pub const PROBE_BAD_ARGUMENT: u32 = 3;

pub const KIND_OTHER: u32 = 0xFFFF;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct VirtioRegionFfi {
    pub bar: u32,
    pub offset: u32,
    pub length: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct VirtioPciProbeResult {
    /// Virtio device type (2 = block), or [`KIND_OTHER`].
    pub kind: u32,
    /// 1-based [`VirtioCapabilityError`] code when the layout is invalid.
    pub error: u32,
    pub has_device_config: u32,
    pub notify_offset_multiplier: u32,
    pub common: VirtioRegionFfi,
    pub notify: VirtioRegionFfi,
    pub isr: VirtioRegionFfi,
    pub device: VirtioRegionFfi,
}

const fn kind_code(kind: VirtioDeviceKind) -> u32 {
    match kind {
        VirtioDeviceKind::Network => 1,
        VirtioDeviceKind::Block => 2,
        VirtioDeviceKind::Console => 3,
        VirtioDeviceKind::Entropy => 4,
        VirtioDeviceKind::Gpu => 16,
        VirtioDeviceKind::Input => 18,
        VirtioDeviceKind::Other(_) => KIND_OTHER,
    }
}

const fn error_code(error: VirtioCapabilityError) -> u32 {
    match error {
        VirtioCapabilityError::ConfigRead => 1,
        VirtioCapabilityError::NoCapabilityList => 2,
        VirtioCapabilityError::InvalidCapabilityPointer => 3,
        VirtioCapabilityError::CapabilityListTooLong => 4,
        VirtioCapabilityError::MalformedVirtioCapability => 5,
        VirtioCapabilityError::RegionOverflow => 6,
        VirtioCapabilityError::MissingCommonConfig => 7,
        VirtioCapabilityError::MissingNotifyConfig => 8,
        VirtioCapabilityError::MissingIsrConfig => 9,
        VirtioCapabilityError::MissingDeviceConfig => 10,
    }
}

const fn region(r: VirtioRegion) -> VirtioRegionFfi {
    VirtioRegionFfi {
        bar: r.bar as u32,
        offset: r.offset,
        length: r.length,
    }
}

struct CallbackConfig {
    read: PciConfigReadFn,
    context: *mut c_void,
}

impl PciConfigSpace for CallbackConfig {
    fn read_dword(&mut self, offset: u8) -> Result<u32, VirtioCapabilityError> {
        let mut value = 0u32;
        // SAFETY: the caller of `starstruck_rust_virtio_pci_probe` guarantees
        // that `read` is valid to call with `context`, and `value` is a live
        // local the callback may write.
        let ok = unsafe { (self.read)(self.context, offset, &mut value) };
        if ok != 0 {
            Ok(value)
        } else {
            Err(VirtioCapabilityError::ConfigRead)
        }
    }
}

/// Classify one PCI function and, if it is virtio, parse its capabilities.
///
/// Returns [`PROBE_NOT_VIRTIO`], [`PROBE_OK`] (layout written to `output`),
/// [`PROBE_INVALID_LAYOUT`] (`output.kind` and `output.error` set), or
/// [`PROBE_BAD_ARGUMENT`] when `read` or `output` is null.
///
/// # Safety
///
/// `output` must be null or valid for a write of `VirtioPciProbeResult`.
/// `read` must be safe to call with `context` for any dword-aligned offset
/// in 0..=0xFC for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_pci_probe(
    vendor_id: u16,
    device_id: u16,
    read: Option<PciConfigReadFn>,
    context: *mut c_void,
    output: *mut VirtioPciProbeResult,
) -> u32 {
    let Some(read) = read else {
        return PROBE_BAD_ARGUMENT;
    };
    if output.is_null() {
        return PROBE_BAD_ARGUMENT;
    }
    let Some(kind) = classify_device(vendor_id, device_id) else {
        return PROBE_NOT_VIRTIO;
    };
    let mut result = VirtioPciProbeResult {
        kind: kind_code(kind),
        ..VirtioPciProbeResult::default()
    };
    let mut config = CallbackConfig { read, context };
    let status = match parse_virtio_capabilities(&mut config) {
        Ok(layout) => {
            result.common = region(layout.common);
            result.notify = region(layout.notify);
            result.isr = region(layout.isr);
            result.notify_offset_multiplier = layout.notify_offset_multiplier;
            if let Some(device) = layout.device {
                result.has_device_config = 1;
                result.device = region(device);
            }
            PROBE_OK
        }
        Err(error) => {
            result.error = error_code(error);
            PROBE_INVALID_LAYOUT
        }
    };
    // SAFETY: checked non-null above; the caller guarantees it is writable.
    unsafe { output.write(result) };
    status
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Space {
        bytes: [u8; 256],
        fail: bool,
    }

    impl Space {
        fn put8(&mut self, at: usize, v: u8) {
            self.bytes[at] = v;
        }
        fn put32(&mut self, at: usize, v: u32) {
            self.bytes[at..at + 4].copy_from_slice(&v.to_le_bytes());
        }
        fn cap(&mut self, at: usize, next: u8, cfg_type: u8, bar: u8, offset: u32, len: u32) {
            self.put8(at, 0x09);
            self.put8(at + 1, next);
            self.put8(at + 2, if cfg_type == 2 { 20 } else { 16 });
            self.put8(at + 3, cfg_type);
            self.put8(at + 4, bar);
            self.put32(at + 8, offset);
            self.put32(at + 12, len);
        }
        fn modern_block() -> Self {
            let mut s = Self {
                bytes: [0; 256],
                fail: false,
            };
            s.put32(0x04, 1 << 20); // status: capability list present
            s.put8(0x34, 0x40);
            s.cap(0x40, 0x50, 1, 4, 0x0000, 0x38);
            s.cap(0x50, 0x60, 3, 4, 0x1000, 0x4);
            s.cap(0x60, 0x70, 4, 4, 0x2000, 0x60);
            s.cap(0x70, 0x00, 2, 4, 0x3000, 0x1000);
            s.put32(0x70 + 16, 4);
            s
        }
    }

    unsafe extern "C" fn read_space(context: *mut c_void, offset: u8, value: *mut u32) -> i32 {
        // SAFETY: tests pass a valid `Space` and a valid out pointer.
        let space = unsafe { &*(context as *const Space) };
        if space.fail || !offset.is_multiple_of(4) {
            return 0;
        }
        let at = usize::from(offset);
        let mut word = [0u8; 4];
        word.copy_from_slice(&space.bytes[at..at + 4]);
        // SAFETY: as above.
        unsafe { value.write(u32::from_le_bytes(word)) };
        1
    }

    fn probe(vendor: u16, device: u16, space: &mut Space) -> (u32, VirtioPciProbeResult) {
        let mut out = VirtioPciProbeResult::default();
        // SAFETY: `space` and `out` outlive the call; `read_space` matches.
        let status = unsafe {
            starstruck_rust_virtio_pci_probe(
                vendor,
                device,
                Some(read_space),
                space as *mut Space as *mut c_void,
                &mut out,
            )
        };
        (status, out)
    }

    #[test]
    fn reports_modern_block_layout() {
        let (status, out) = probe(0x1AF4, 0x1042, &mut Space::modern_block());
        assert_eq!(status, PROBE_OK);
        assert_eq!(out.kind, 2);
        assert_eq!(
            out.common,
            VirtioRegionFfi {
                bar: 4,
                offset: 0,
                length: 0x38
            }
        );
        assert_eq!(out.notify.offset, 0x3000);
        assert_eq!(out.notify_offset_multiplier, 4);
        assert_eq!(out.isr.offset, 0x1000);
        assert_eq!(out.has_device_config, 1);
        assert_eq!(out.device.length, 0x60);
    }

    #[test]
    fn ignores_non_virtio_functions_without_reading() {
        let mut space = Space::modern_block();
        space.fail = true;
        assert_eq!(probe(0x8086, 0x29C0, &mut space).0, PROBE_NOT_VIRTIO);
    }

    #[test]
    fn reports_invalid_layouts_with_a_code() {
        let mut space = Space::modern_block();
        space.put8(0x34, 0x20); // points into the standard header
        let (status, out) = probe(0x1AF4, 0x1042, &mut space);
        assert_eq!(status, PROBE_INVALID_LAYOUT);
        assert_eq!(out.kind, 2);
        assert_eq!(
            out.error,
            error_code(VirtioCapabilityError::InvalidCapabilityPointer)
        );

        let mut space = Space::modern_block();
        space.fail = true;
        assert_eq!(probe(0x1AF4, 0x1042, &mut space).1.error, 1);
    }

    #[test]
    fn rejects_null_arguments() {
        let mut space = Space::modern_block();
        // SAFETY: null output is the case under test and is never written.
        let status = unsafe {
            starstruck_rust_virtio_pci_probe(
                0x1AF4,
                0x1042,
                Some(read_space),
                &mut space as *mut Space as *mut c_void,
                core::ptr::null_mut(),
            )
        };
        assert_eq!(status, PROBE_BAD_ARGUMENT);
        let mut out = VirtioPciProbeResult::default();
        // SAFETY: a missing callback is rejected before any use.
        let status = unsafe {
            starstruck_rust_virtio_pci_probe(0x1AF4, 0x1042, None, core::ptr::null_mut(), &mut out)
        };
        assert_eq!(status, PROBE_BAD_ARGUMENT);
    }

    #[test]
    fn c_layout_is_stable() {
        assert_eq!(core::mem::size_of::<VirtioRegionFfi>(), 12);
        assert_eq!(core::mem::size_of::<VirtioPciProbeResult>(), 16 + 4 * 12);
    }
}
