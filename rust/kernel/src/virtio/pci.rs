//! Read-only virtio PCI discovery (virtio 1.x "modern" interface).
//!
//! The parser walks a function's PCI capability list through a caller-supplied
//! [`PciConfigSpace`] reader. Every walk is bounded, every capability is length-
//! and BAR-checked, and the result only describes where the device's register
//! windows live. Nothing here writes configuration space, sizes BARs, enables
//! bus mastering, or touches device memory.

/// PCI vendor ID used by all virtio devices.
pub const VIRTIO_PCI_VENDOR_ID: u16 = 0x1AF4;

const PCI_STATUS_CAPABILITIES_LIST: u32 = 1 << 4;
const PCI_COMMAND_STATUS_OFFSET: u8 = 0x04;
const PCI_CAPABILITY_POINTER_OFFSET: u8 = 0x34;
const PCI_CAPABILITY_ID_VENDOR_SPECIFIC: u8 = 0x09;
const PCI_FIRST_CAPABILITY_OFFSET: u8 = 0x40;
/// Standard configuration space holds at most (256 - 64) / 4 capabilities.
const MAX_CAPABILITIES: usize = 48;
const PCI_MAX_BAR_INDEX: u8 = 5;

const VIRTIO_PCI_CAP_MIN_LEN: u8 = 16;
const VIRTIO_PCI_NOTIFY_CAP_MIN_LEN: u8 = 20;

const VIRTIO_PCI_CAP_COMMON_CFG: u8 = 1;
const VIRTIO_PCI_CAP_NOTIFY_CFG: u8 = 2;
const VIRTIO_PCI_CAP_ISR_CFG: u8 = 3;
const VIRTIO_PCI_CAP_DEVICE_CFG: u8 = 4;

/// Read-only access to one PCI function's configuration space.
///
/// `offset` is always dword-aligned and no greater than `0xFC`. Implementations
/// must be bound to a single bus/device/function and must not have side
/// effects. Callers are responsible for serializing access with any other user
/// of the configuration mechanism.
pub trait PciConfigSpace {
    fn read_dword(&mut self, offset: u8) -> Result<u32, VirtioCapabilityError>;
}

/// Virtio device types this kernel currently recognizes.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum VirtioDeviceKind {
    Network,
    Block,
    Console,
    Entropy,
    Gpu,
    Input,
    /// A virtio device of a type this kernel does not handle yet.
    Other(u16),
}

impl VirtioDeviceKind {
    const fn from_virtio_id(id: u16) -> Self {
        match id {
            1 => Self::Network,
            2 => Self::Block,
            3 => Self::Console,
            4 => Self::Entropy,
            16 => Self::Gpu,
            18 => Self::Input,
            other => Self::Other(other),
        }
    }
}

/// Classify a PCI function as a virtio device from its vendor and device IDs.
///
/// Returns `None` for non-virtio functions and for IDs outside the ranges the
/// virtio specification reserves (0x1000-0x103F transitional, 0x1040-0x107F
/// modern).
pub const fn classify_device(vendor_id: u16, device_id: u16) -> Option<VirtioDeviceKind> {
    if vendor_id != VIRTIO_PCI_VENDOR_ID {
        return None;
    }
    match device_id {
        // Transitional IDs map to the legacy device list.
        0x1000 => Some(VirtioDeviceKind::Network),
        0x1001 => Some(VirtioDeviceKind::Block),
        0x1003 => Some(VirtioDeviceKind::Console),
        0x1005 => Some(VirtioDeviceKind::Entropy),
        0x1002 | 0x1004 | 0x1006..=0x103F => Some(VirtioDeviceKind::Other(device_id)),
        0x1040..=0x107F => Some(VirtioDeviceKind::from_virtio_id(device_id - 0x1040)),
        _ => None,
    }
}

/// Errors produced while discovering a virtio PCI function.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum VirtioCapabilityError {
    /// The configuration-space reader failed.
    ConfigRead,
    /// The function does not advertise a capability list.
    NoCapabilityList,
    /// A capability pointer was outside 0x40..=0xFC or not dword-aligned.
    InvalidCapabilityPointer,
    /// The list did not terminate within the maximum possible length.
    CapabilityListTooLong,
    /// A virtio capability was too short or named an invalid BAR.
    MalformedVirtioCapability,
    /// A capability's offset plus length overflowed 32 bits.
    RegionOverflow,
    /// A required capability was absent.
    MissingCommonConfig,
    MissingNotifyConfig,
    MissingIsrConfig,
    MissingDeviceConfig,
}

/// A register window inside one of the function's BARs.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct VirtioRegion {
    pub bar: u8,
    pub offset: u32,
    pub length: u32,
}

/// Validated locations of a modern virtio function's register windows.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct VirtioPciLayout {
    pub common: VirtioRegion,
    pub notify: VirtioRegion,
    pub notify_offset_multiplier: u32,
    pub isr: VirtioRegion,
    /// Device-specific configuration. Some device types legitimately omit it.
    pub device: Option<VirtioRegion>,
}

impl VirtioPciLayout {
    /// Require device-specific configuration, as virtio-blk does for capacity.
    pub fn require_device_config(&self) -> Result<VirtioRegion, VirtioCapabilityError> {
        self.device
            .ok_or(VirtioCapabilityError::MissingDeviceConfig)
    }
}

fn read_byte(config: &mut impl PciConfigSpace, offset: u8) -> Result<u8, VirtioCapabilityError> {
    let dword = config.read_dword(offset & !0x3)?;
    Ok((dword >> ((offset & 0x3) * 8)) as u8)
}

fn validate_capability_pointer(pointer: u8) -> Result<u8, VirtioCapabilityError> {
    if pointer < PCI_FIRST_CAPABILITY_OFFSET || pointer & 0x3 != 0 {
        return Err(VirtioCapabilityError::InvalidCapabilityPointer);
    }
    Ok(pointer)
}

/// Walk the capability list of a virtio PCI function and return its layout.
///
/// Only the first capability of each virtio configuration type is used, as
/// the virtio specification recommends. Unknown capability types (including
/// PCI-configuration access and shared-memory windows) are skipped.
pub fn parse_virtio_capabilities(
    config: &mut impl PciConfigSpace,
) -> Result<VirtioPciLayout, VirtioCapabilityError> {
    let command_status = config.read_dword(PCI_COMMAND_STATUS_OFFSET)?;
    if (command_status >> 16) & PCI_STATUS_CAPABILITIES_LIST == 0 {
        return Err(VirtioCapabilityError::NoCapabilityList);
    }

    let mut common = None;
    let mut notify = None;
    let mut isr = None;
    let mut device = None;

    let mut pointer = read_byte(config, PCI_CAPABILITY_POINTER_OFFSET)? & !0x3;
    let mut visited = 0usize;
    while pointer != 0 {
        if visited == MAX_CAPABILITIES {
            return Err(VirtioCapabilityError::CapabilityListTooLong);
        }
        visited += 1;
        let offset = validate_capability_pointer(pointer)?;

        let header = config.read_dword(offset)?;
        let capability_id = header as u8;
        let next = (header >> 8) as u8;

        if capability_id == PCI_CAPABILITY_ID_VENDOR_SPECIFIC {
            let cap_len = (header >> 16) as u8;
            let cfg_type = (header >> 24) as u8;
            let relevant = matches!(
                cfg_type,
                VIRTIO_PCI_CAP_COMMON_CFG
                    | VIRTIO_PCI_CAP_NOTIFY_CFG
                    | VIRTIO_PCI_CAP_ISR_CFG
                    | VIRTIO_PCI_CAP_DEVICE_CFG
            );
            if relevant {
                let region = read_region(config, offset, cap_len)?;
                match cfg_type {
                    VIRTIO_PCI_CAP_COMMON_CFG if common.is_none() => common = Some(region),
                    VIRTIO_PCI_CAP_NOTIFY_CFG if notify.is_none() => {
                        if cap_len < VIRTIO_PCI_NOTIFY_CAP_MIN_LEN || offset > 0xFC - 16 {
                            return Err(VirtioCapabilityError::MalformedVirtioCapability);
                        }
                        let multiplier = config.read_dword(offset + 16)?;
                        notify = Some((region, multiplier));
                    }
                    VIRTIO_PCI_CAP_ISR_CFG if isr.is_none() => isr = Some(region),
                    VIRTIO_PCI_CAP_DEVICE_CFG if device.is_none() => device = Some(region),
                    _ => {}
                }
            }
        }

        pointer = next & !0x3;
    }

    let common = common.ok_or(VirtioCapabilityError::MissingCommonConfig)?;
    let (notify, notify_offset_multiplier) =
        notify.ok_or(VirtioCapabilityError::MissingNotifyConfig)?;
    let isr = isr.ok_or(VirtioCapabilityError::MissingIsrConfig)?;
    Ok(VirtioPciLayout {
        common,
        notify,
        notify_offset_multiplier,
        isr,
        device,
    })
}

fn read_region(
    config: &mut impl PciConfigSpace,
    offset: u8,
    cap_len: u8,
) -> Result<VirtioRegion, VirtioCapabilityError> {
    // The 16-byte virtio_pci_cap must fit inside standard configuration space.
    if cap_len < VIRTIO_PCI_CAP_MIN_LEN || offset > 0xFC - 12 {
        return Err(VirtioCapabilityError::MalformedVirtioCapability);
    }
    let bar = read_byte(config, offset + 4)?;
    if bar > PCI_MAX_BAR_INDEX {
        return Err(VirtioCapabilityError::MalformedVirtioCapability);
    }
    let region_offset = config.read_dword(offset + 8)?;
    let length = config.read_dword(offset + 12)?;
    region_offset
        .checked_add(length)
        .ok_or(VirtioCapabilityError::RegionOverflow)?;
    Ok(VirtioRegion {
        bar,
        offset: region_offset,
        length,
    })
}

/// What a BAR register describes, decoded without sizing it.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum BarKind {
    /// Not implemented or not yet assigned by firmware.
    Unassigned,
    Io {
        port: u32,
    },
    Memory32 {
        address: u32,
        prefetchable: bool,
    },
    Memory64 {
        address: u64,
        prefetchable: bool,
    },
    /// Reserved memory type encoding; must not be used.
    Reserved,
}

/// Decode a BAR from its raw register value(s).
///
/// `high` is the following BAR register and is only consulted for 64-bit
/// memory BARs. Decoding is read-only: sizing a BAR requires writing all-ones
/// to it and belongs to a reviewed device-resource manager, not discovery.
pub const fn decode_bar(low: u32, high: u32) -> BarKind {
    if low & 0x1 != 0 {
        let port = low & !0x3;
        if port == 0 {
            return BarKind::Unassigned;
        }
        return BarKind::Io { port };
    }
    let prefetchable = low & 0x8 != 0;
    match (low >> 1) & 0x3 {
        0b00 => {
            let address = low & !0xF;
            if address == 0 {
                BarKind::Unassigned
            } else {
                BarKind::Memory32 {
                    address,
                    prefetchable,
                }
            }
        }
        0b10 => {
            let address = ((high as u64) << 32) | (low & !0xF) as u64;
            if address == 0 {
                BarKind::Unassigned
            } else {
                BarKind::Memory64 {
                    address,
                    prefetchable,
                }
            }
        }
        _ => BarKind::Reserved,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// In-memory configuration space with an optional injected read failure.
    struct FakeConfig {
        bytes: [u8; 256],
        fail_at: Option<u8>,
        reads: usize,
    }

    impl FakeConfig {
        fn new() -> Self {
            let mut config = Self {
                bytes: [0; 256],
                fail_at: None,
                reads: 0,
            };
            config.put_u16(0x00, VIRTIO_PCI_VENDOR_ID);
            config.put_u16(0x02, 0x1042);
            config.put_u16(0x06, PCI_STATUS_CAPABILITIES_LIST as u16);
            config
        }

        fn put_u16(&mut self, offset: usize, value: u16) {
            self.bytes[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
        }

        fn put_u32(&mut self, offset: usize, value: u32) {
            self.bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
        }

        #[allow(clippy::too_many_arguments)]
        fn put_virtio_cap(
            &mut self,
            at: u8,
            next: u8,
            cap_len: u8,
            cfg_type: u8,
            bar: u8,
            offset: u32,
            length: u32,
        ) {
            let at = at as usize;
            self.bytes[at] = PCI_CAPABILITY_ID_VENDOR_SPECIFIC;
            self.bytes[at + 1] = next;
            self.bytes[at + 2] = cap_len;
            self.bytes[at + 3] = cfg_type;
            self.bytes[at + 4] = bar;
            self.put_u32(at + 8, offset);
            self.put_u32(at + 12, length);
        }

        /// Layout QEMU presents for a modern virtio-blk-pci function.
        fn qemu_like_block() -> Self {
            let mut config = Self::new();
            config.bytes[PCI_CAPABILITY_POINTER_OFFSET as usize] = 0x98;
            // MSI-X capability first, as QEMU does.
            config.bytes[0x98] = 0x11;
            config.bytes[0x99] = 0x84;
            config.put_virtio_cap(0x84, 0x70, 20, VIRTIO_PCI_CAP_NOTIFY_CFG, 4, 0x3000, 0x1000);
            config.put_u32(0x84 + 16, 4);
            config.put_virtio_cap(0x70, 0x60, 16, VIRTIO_PCI_CAP_DEVICE_CFG, 4, 0x2000, 0x1000);
            config.put_virtio_cap(0x60, 0x50, 16, VIRTIO_PCI_CAP_ISR_CFG, 4, 0x1000, 0x1000);
            config.put_virtio_cap(0x50, 0x40, 16, VIRTIO_PCI_CAP_COMMON_CFG, 4, 0x0000, 0x1000);
            // PCI configuration access capability: must be skipped.
            config.put_virtio_cap(0x40, 0x00, 20, 5, 0, 0, 0);
            config
        }
    }

    impl PciConfigSpace for FakeConfig {
        fn read_dword(&mut self, offset: u8) -> Result<u32, VirtioCapabilityError> {
            assert_eq!(offset & 0x3, 0, "unaligned configuration read");
            self.reads += 1;
            if self.fail_at == Some(offset) {
                return Err(VirtioCapabilityError::ConfigRead);
            }
            let at = offset as usize;
            Ok(u32::from_le_bytes([
                self.bytes[at],
                self.bytes[at + 1],
                self.bytes[at + 2],
                self.bytes[at + 3],
            ]))
        }
    }

    #[test]
    fn classifies_modern_and_transitional_ids() {
        assert_eq!(
            classify_device(0x1AF4, 0x1042),
            Some(VirtioDeviceKind::Block)
        );
        assert_eq!(
            classify_device(0x1AF4, 0x1001),
            Some(VirtioDeviceKind::Block)
        );
        assert_eq!(
            classify_device(0x1AF4, 0x1041),
            Some(VirtioDeviceKind::Network)
        );
        assert_eq!(
            classify_device(0x1AF4, 0x1052),
            Some(VirtioDeviceKind::Input)
        );
        // QEMU's virtio-gpu-pci is modern-only.
        assert_eq!(classify_device(0x1AF4, 0x1050), Some(VirtioDeviceKind::Gpu));
        assert_eq!(
            classify_device(0x1AF4, 0x107F),
            Some(VirtioDeviceKind::Other(0x3F))
        );
    }

    #[test]
    fn rejects_non_virtio_ids() {
        assert_eq!(classify_device(0x8086, 0x1042), None);
        assert_eq!(classify_device(0x1AF4, 0x0FFF), None);
        assert_eq!(classify_device(0x1AF4, 0x1080), None);
    }

    #[test]
    fn parses_qemu_like_block_layout() {
        let mut config = FakeConfig::qemu_like_block();
        let layout = parse_virtio_capabilities(&mut config).unwrap();
        assert_eq!(
            layout.common,
            VirtioRegion {
                bar: 4,
                offset: 0,
                length: 0x1000
            }
        );
        assert_eq!(layout.isr.offset, 0x1000);
        assert_eq!(layout.notify.offset, 0x3000);
        assert_eq!(layout.notify_offset_multiplier, 4);
        assert_eq!(layout.require_device_config().unwrap().offset, 0x2000);
    }

    #[test]
    fn first_capability_of_each_type_wins() {
        let mut config = FakeConfig::new();
        config.bytes[0x34] = 0x40;
        config.put_virtio_cap(0x40, 0x50, 16, VIRTIO_PCI_CAP_COMMON_CFG, 1, 0x100, 0x40);
        config.put_virtio_cap(0x50, 0x60, 16, VIRTIO_PCI_CAP_COMMON_CFG, 2, 0x900, 0x40);
        config.put_virtio_cap(0x60, 0x74, 20, VIRTIO_PCI_CAP_NOTIFY_CFG, 1, 0x200, 0x40);
        config.put_virtio_cap(0x74, 0x00, 16, VIRTIO_PCI_CAP_ISR_CFG, 1, 0x300, 0x4);
        let layout = parse_virtio_capabilities(&mut config).unwrap();
        assert_eq!(layout.common.bar, 1);
        assert_eq!(layout.common.offset, 0x100);
        assert_eq!(layout.device, None);
        assert_eq!(
            layout.require_device_config(),
            Err(VirtioCapabilityError::MissingDeviceConfig)
        );
    }

    #[test]
    fn requires_capability_list_bit() {
        let mut config = FakeConfig::qemu_like_block();
        config.put_u16(0x06, 0);
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::NoCapabilityList)
        );
    }

    #[test]
    fn rejects_pointers_into_the_header_or_unaligned() {
        let mut config = FakeConfig::new();
        config.bytes[0x34] = 0x10;
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::InvalidCapabilityPointer)
        );
        // The low two bits of a pointer are reserved and masked, as PCI requires.
        let mut config = FakeConfig::new();
        config.bytes[0x34] = 0x41;
        config.put_virtio_cap(0x40, 0x00, 16, VIRTIO_PCI_CAP_COMMON_CFG, 0, 0, 0x40);
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::MissingNotifyConfig)
        );
    }

    #[test]
    fn terminates_on_capability_loops() {
        let mut config = FakeConfig::new();
        config.bytes[0x34] = 0x40;
        config.bytes[0x40] = 0x05;
        config.bytes[0x41] = 0x48;
        config.bytes[0x48] = 0x05;
        config.bytes[0x49] = 0x40;
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::CapabilityListTooLong)
        );
        assert!(config.reads < 64, "walk must stay bounded");
    }

    #[test]
    fn rejects_short_capabilities_and_invalid_bars() {
        let mut config = FakeConfig::qemu_like_block();
        config.bytes[0x52] = 12;
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::MalformedVirtioCapability)
        );

        let mut config = FakeConfig::qemu_like_block();
        config.bytes[0x54] = 6;
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::MalformedVirtioCapability)
        );

        let mut config = FakeConfig::qemu_like_block();
        config.bytes[0x86] = 16;
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::MalformedVirtioCapability)
        );
    }

    #[test]
    fn rejects_capabilities_running_off_config_space() {
        let mut config = FakeConfig::new();
        config.bytes[0x34] = 0xF8;
        config.bytes[0xF8] = PCI_CAPABILITY_ID_VENDOR_SPECIFIC;
        config.bytes[0xFA] = 16;
        config.bytes[0xFB] = VIRTIO_PCI_CAP_COMMON_CFG;
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::MalformedVirtioCapability)
        );
    }

    #[test]
    fn rejects_overflowing_regions() {
        let mut config = FakeConfig::qemu_like_block();
        config.put_u32(0x50 + 8, u32::MAX);
        config.put_u32(0x50 + 12, 2);
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::RegionOverflow)
        );
    }

    #[test]
    fn reports_each_missing_required_capability() {
        let mut config = FakeConfig::qemu_like_block();
        config.bytes[0x53] = 0x7F;
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::MissingCommonConfig)
        );
        let mut config = FakeConfig::qemu_like_block();
        config.bytes[0x87] = 0x7F;
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::MissingNotifyConfig)
        );
        let mut config = FakeConfig::qemu_like_block();
        config.bytes[0x63] = 0x7F;
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::MissingIsrConfig)
        );
    }

    #[test]
    fn propagates_config_read_failures() {
        let mut config = FakeConfig::qemu_like_block();
        config.fail_at = Some(0x84);
        assert_eq!(
            parse_virtio_capabilities(&mut config),
            Err(VirtioCapabilityError::ConfigRead)
        );
    }

    #[test]
    fn decodes_bars_without_sizing() {
        assert_eq!(decode_bar(0, 0), BarKind::Unassigned);
        assert_eq!(decode_bar(0xC041, 0), BarKind::Io { port: 0xC040 });
        assert_eq!(decode_bar(0x1, 0), BarKind::Unassigned);
        assert_eq!(
            decode_bar(0xFEB0_0000, 0),
            BarKind::Memory32 {
                address: 0xFEB0_0000,
                prefetchable: false
            }
        );
        assert_eq!(
            decode_bar(0xFE00_000C, 0x0000_0080),
            BarKind::Memory64 {
                address: 0x80_FE00_0000,
                prefetchable: true
            }
        );
        assert_eq!(decode_bar(0x4, 0), BarKind::Unassigned);
        assert_eq!(decode_bar(0xFE00_0006, 0), BarKind::Reserved);
    }
}
