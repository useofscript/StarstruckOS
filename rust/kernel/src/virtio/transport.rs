//! Virtio 1.x PCI common-configuration access and device initialization.
//!
//! This module drives the status/feature handshake described in the virtio
//! specification ("Device Initialization", steps 1-6): reset, ACKNOWLEDGE,
//! DRIVER, feature negotiation and FEATURES_OK. It stops before queue setup
//! and DRIVER_OK, so a device initialized here cannot yet perform DMA.
//!
//! Register access goes through [`CommonConfig`], which the kernel implements
//! over the mapped common-configuration window and tests implement in memory.
//! Every wait on the device is bounded by a caller-supplied poll limit.

/// Offsets inside `struct virtio_pci_common_cfg`.
pub mod offset {
    pub const DEVICE_FEATURE_SELECT: u16 = 0x00;
    pub const DEVICE_FEATURE: u16 = 0x04;
    pub const DRIVER_FEATURE_SELECT: u16 = 0x08;
    pub const DRIVER_FEATURE: u16 = 0x0C;
    pub const CONFIG_MSIX_VECTOR: u16 = 0x10;
    pub const NUM_QUEUES: u16 = 0x12;
    pub const DEVICE_STATUS: u16 = 0x14;
    pub const CONFIG_GENERATION: u16 = 0x15;
    pub const QUEUE_SELECT: u16 = 0x16;
    pub const QUEUE_SIZE: u16 = 0x18;
    pub const QUEUE_MSIX_VECTOR: u16 = 0x1A;
    pub const QUEUE_ENABLE: u16 = 0x1C;
    pub const QUEUE_NOTIFY_OFF: u16 = 0x1E;
    pub const QUEUE_DESC: u16 = 0x20;
    pub const QUEUE_DRIVER: u16 = 0x28;
    pub const QUEUE_DEVICE: u16 = 0x30;
}

/// Minimum size of the common-configuration window, in bytes.
pub const COMMON_CONFIG_MIN_LEN: u32 = 0x38;

/// Device status bits.
pub mod status {
    pub const ACKNOWLEDGE: u8 = 1;
    pub const DRIVER: u8 = 2;
    pub const DRIVER_OK: u8 = 4;
    pub const FEATURES_OK: u8 = 8;
    pub const DEVICE_NEEDS_RESET: u8 = 64;
    pub const FAILED: u8 = 128;
}

/// The device complies with virtio 1.x. Required by this driver.
pub const VIRTIO_F_VERSION_1: u64 = 1 << 32;

/// Register access to one device's common-configuration window.
///
/// Offsets are relative to the start of the window and are always naturally
/// aligned for the access width. Implementations over MMIO must use volatile
/// accesses and must reject offsets outside the validated window.
pub trait CommonConfig {
    fn read8(&mut self, offset: u16) -> u8;
    fn write8(&mut self, offset: u16, value: u8);
    fn read16(&mut self, offset: u16) -> u16;
    fn write16(&mut self, offset: u16, value: u16);
    fn read32(&mut self, offset: u16) -> u32;
    fn write32(&mut self, offset: u16, value: u32);
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum TransportError {
    /// The device did not report status 0 within the poll limit after reset.
    ResetTimeout,
    /// The device does not offer VIRTIO_F_VERSION_1 (legacy-only device).
    LegacyOnlyDevice,
    /// A feature the driver requires was not offered.
    MissingRequiredFeature,
    /// The device cleared FEATURES_OK, rejecting the driver's feature set.
    FeaturesRejected,
    /// The device asked to be reset during initialization.
    DeviceNeedsReset,
    /// Device configuration kept changing for the whole poll limit.
    UnstableConfiguration,
}

/// Write status 0 and wait, bounded, until the device reports it.
pub fn reset_device(regs: &mut impl CommonConfig, max_polls: u32) -> Result<(), TransportError> {
    regs.write8(offset::DEVICE_STATUS, 0);
    for _ in 0..=max_polls {
        if regs.read8(offset::DEVICE_STATUS) == 0 {
            return Ok(());
        }
        core::hint::spin_loop();
    }
    Err(TransportError::ResetTimeout)
}

/// Read the full 64-bit device feature set.
pub fn read_device_features(regs: &mut impl CommonConfig) -> u64 {
    regs.write32(offset::DEVICE_FEATURE_SELECT, 0);
    let low = regs.read32(offset::DEVICE_FEATURE);
    regs.write32(offset::DEVICE_FEATURE_SELECT, 1);
    let high = regs.read32(offset::DEVICE_FEATURE);
    (u64::from(high) << 32) | u64::from(low)
}

fn write_driver_features(regs: &mut impl CommonConfig, features: u64) {
    regs.write32(offset::DRIVER_FEATURE_SELECT, 0);
    regs.write32(offset::DRIVER_FEATURE, features as u32);
    regs.write32(offset::DRIVER_FEATURE_SELECT, 1);
    regs.write32(offset::DRIVER_FEATURE, (features >> 32) as u32);
}

fn add_status(regs: &mut impl CommonConfig, bits: u8) {
    let current = regs.read8(offset::DEVICE_STATUS);
    regs.write8(offset::DEVICE_STATUS, current | bits);
}

/// Tell the device the driver has given up on it.
pub fn mark_failed(regs: &mut impl CommonConfig) {
    add_status(regs, status::FAILED);
}

/// Choose the feature set to accept.
///
/// Accepts the intersection of what the device offers and what the driver
/// `supported`, always including VIRTIO_F_VERSION_1. `required` bits must all
/// be offered or negotiation fails.
pub fn select_features(
    device_features: u64,
    supported: u64,
    required: u64,
) -> Result<u64, TransportError> {
    if device_features & VIRTIO_F_VERSION_1 == 0 {
        return Err(TransportError::LegacyOnlyDevice);
    }
    if device_features & required != required {
        return Err(TransportError::MissingRequiredFeature);
    }
    Ok(device_features & (supported | required | VIRTIO_F_VERSION_1))
}

/// Run virtio initialization up to and including FEATURES_OK.
///
/// On any failure after reset the device is marked FAILED and left alone.
/// On success the device holds ACKNOWLEDGE | DRIVER | FEATURES_OK and the
/// accepted feature set is returned; queue setup and DRIVER_OK come next.
pub fn negotiate(
    regs: &mut impl CommonConfig,
    supported: u64,
    required: u64,
    max_polls: u32,
) -> Result<u64, TransportError> {
    reset_device(regs, max_polls)?;
    add_status(regs, status::ACKNOWLEDGE);
    add_status(regs, status::DRIVER);

    let result = (|| {
        let accepted = select_features(read_device_features(regs), supported, required)?;
        write_driver_features(regs, accepted);
        add_status(regs, status::FEATURES_OK);
        let device_status = regs.read8(offset::DEVICE_STATUS);
        if device_status & status::DEVICE_NEEDS_RESET != 0 {
            return Err(TransportError::DeviceNeedsReset);
        }
        if device_status & status::FEATURES_OK == 0 {
            return Err(TransportError::FeaturesRejected);
        }
        Ok(accepted)
    })();

    if result.is_err() {
        mark_failed(regs);
    }
    result
}

/// Read device-specific configuration consistently.
///
/// Calls `read` (which receives the registers, so it can also read the
/// device-specific window through the same handle) until `config_generation` is unchanged across the call, so a
/// multi-field value (such as a 64-bit capacity) is never torn by a device
/// update. Gives up after `max_polls` retries.
pub fn read_consistent<R: CommonConfig, T>(
    regs: &mut R,
    max_polls: u32,
    mut read: impl FnMut(&mut R) -> T,
) -> Result<T, TransportError> {
    for _ in 0..=max_polls {
        let before = regs.read8(offset::CONFIG_GENERATION);
        let value = read(regs);
        if regs.read8(offset::CONFIG_GENERATION) == before {
            return Ok(value);
        }
    }
    Err(TransportError::UnstableConfiguration)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// In-memory model of a virtio device's common configuration.
    struct FakeDevice {
        status: u8,
        device_features: u64,
        device_feature_select: u32,
        driver_feature_select: u32,
        driver_features: u64,
        /// Reads of status that still return non-zero after a reset.
        reset_delay: u32,
        pending_reset_polls: u32,
        /// Feature bits the device refuses to run with.
        rejected_features: u64,
        needs_reset: bool,
        generation: u8,
        status_writes: [u8; 16],
        status_write_count: usize,
    }

    impl FakeDevice {
        fn new(device_features: u64) -> Self {
            Self {
                status: 0x0F,
                device_features,
                device_feature_select: 0,
                driver_feature_select: 0,
                driver_features: 0,
                reset_delay: 0,
                pending_reset_polls: 0,
                rejected_features: 0,
                needs_reset: false,
                generation: 0,
                status_writes: [0; 16],
                status_write_count: 0,
            }
        }

        fn status_history(&self) -> &[u8] {
            &self.status_writes[..self.status_write_count]
        }
    }

    impl CommonConfig for FakeDevice {
        fn read8(&mut self, at: u16) -> u8 {
            match at {
                offset::DEVICE_STATUS => {
                    if self.pending_reset_polls > 0 {
                        self.pending_reset_polls -= 1;
                        return 0x0F;
                    }
                    self.status
                }
                offset::CONFIG_GENERATION => self.generation,
                _ => panic!("unexpected read8 at {at:#x}"),
            }
        }

        fn write8(&mut self, at: u16, value: u8) {
            assert_eq!(at, offset::DEVICE_STATUS);
            self.status_writes[self.status_write_count] = value;
            self.status_write_count += 1;
            if value == 0 {
                self.status = 0;
                self.driver_features = 0;
                self.pending_reset_polls = self.reset_delay;
                return;
            }
            let mut value = value;
            if value & status::FEATURES_OK != 0
                && self.driver_features & self.rejected_features != 0
            {
                value &= !status::FEATURES_OK;
            }
            if self.needs_reset {
                value |= status::DEVICE_NEEDS_RESET;
            }
            self.status = value;
        }

        fn read16(&mut self, at: u16) -> u16 {
            panic!("unexpected read16 at {at:#x}")
        }

        fn write16(&mut self, at: u16, _value: u16) {
            panic!("unexpected write16 at {at:#x}")
        }

        fn read32(&mut self, at: u16) -> u32 {
            assert_eq!(at, offset::DEVICE_FEATURE);
            match self.device_feature_select {
                0 => self.device_features as u32,
                1 => (self.device_features >> 32) as u32,
                _ => 0,
            }
        }

        fn write32(&mut self, at: u16, value: u32) {
            match at {
                offset::DEVICE_FEATURE_SELECT => self.device_feature_select = value,
                offset::DRIVER_FEATURE_SELECT => self.driver_feature_select = value,
                offset::DRIVER_FEATURE => {
                    assert_eq!(
                        self.status & status::FEATURES_OK,
                        0,
                        "features written after FEATURES_OK"
                    );
                    let shift = 32 * self.driver_feature_select;
                    let mask = 0xFFFF_FFFFu64 << shift;
                    self.driver_features =
                        (self.driver_features & !mask) | (u64::from(value) << shift);
                }
                _ => panic!("unexpected write32 at {at:#x}"),
            }
        }
    }

    const BLK_F_FLUSH: u64 = 1 << 9;
    const BLK_F_RO: u64 = 1 << 5;
    const RING_EVENT_IDX: u64 = 1 << 29;

    #[test]
    fn negotiates_supported_subset_in_spec_order() {
        let mut device = FakeDevice::new(VIRTIO_F_VERSION_1 | BLK_F_FLUSH | RING_EVENT_IDX);
        let accepted = negotiate(&mut device, BLK_F_FLUSH, 0, 8).unwrap();
        assert_eq!(accepted, VIRTIO_F_VERSION_1 | BLK_F_FLUSH);
        assert_eq!(device.driver_features, accepted);
        assert_eq!(
            device.status_history(),
            &[
                0,
                status::ACKNOWLEDGE,
                status::ACKNOWLEDGE | status::DRIVER,
                status::ACKNOWLEDGE | status::DRIVER | status::FEATURES_OK,
            ]
        );
        assert_eq!(device.status & status::DRIVER_OK, 0, "must not go live yet");
    }

    #[test]
    fn waits_for_reset_within_poll_limit() {
        let mut device = FakeDevice::new(VIRTIO_F_VERSION_1);
        device.reset_delay = 3;
        assert!(negotiate(&mut device, 0, 0, 3).is_ok());

        let mut device = FakeDevice::new(VIRTIO_F_VERSION_1);
        device.reset_delay = 10;
        assert_eq!(
            negotiate(&mut device, 0, 0, 3),
            Err(TransportError::ResetTimeout)
        );
        assert_eq!(device.status_history(), &[0], "no handshake after timeout");
    }

    #[test]
    fn rejects_legacy_only_devices_and_marks_failed() {
        let mut device = FakeDevice::new(BLK_F_FLUSH);
        assert_eq!(
            negotiate(&mut device, BLK_F_FLUSH, 0, 4),
            Err(TransportError::LegacyOnlyDevice)
        );
        assert_ne!(device.status & status::FAILED, 0);
        assert_eq!(device.status & status::FEATURES_OK, 0);
    }

    #[test]
    fn fails_when_required_feature_is_missing() {
        let mut device = FakeDevice::new(VIRTIO_F_VERSION_1);
        assert_eq!(
            negotiate(&mut device, 0, BLK_F_FLUSH, 4),
            Err(TransportError::MissingRequiredFeature)
        );
        assert_ne!(device.status & status::FAILED, 0);
    }

    #[test]
    fn detects_device_rejecting_features() {
        let mut device = FakeDevice::new(VIRTIO_F_VERSION_1 | BLK_F_RO);
        device.rejected_features = BLK_F_RO;
        assert_eq!(
            negotiate(&mut device, BLK_F_RO, 0, 4),
            Err(TransportError::FeaturesRejected)
        );
        assert_ne!(device.status & status::FAILED, 0);
    }

    #[test]
    fn detects_device_needing_reset() {
        let mut device = FakeDevice::new(VIRTIO_F_VERSION_1);
        device.needs_reset = true;
        assert_eq!(
            negotiate(&mut device, 0, 0, 4),
            Err(TransportError::DeviceNeedsReset)
        );
    }

    #[test]
    fn never_accepts_unrequested_features() {
        assert_eq!(select_features(u64::MAX, 0, 0), Ok(VIRTIO_F_VERSION_1));
        assert_eq!(
            select_features(VIRTIO_F_VERSION_1 | BLK_F_FLUSH, BLK_F_FLUSH | BLK_F_RO, 0),
            Ok(VIRTIO_F_VERSION_1 | BLK_F_FLUSH)
        );
    }

    #[test]
    fn reads_features_across_both_selector_words() {
        let mut device = FakeDevice::new(0xDEAD_BEEF_0000_1234 | VIRTIO_F_VERSION_1);
        assert_eq!(
            read_device_features(&mut device),
            0xDEAD_BEEF_0000_1234 | VIRTIO_F_VERSION_1
        );
    }

    #[test]
    fn consistent_read_retries_until_generation_is_stable() {
        let mut device = FakeDevice::new(VIRTIO_F_VERSION_1);
        let mut calls = 0;
        let value = read_consistent(&mut device, 4, |device| {
            calls += 1;
            if calls < 3 {
                // Simulate the device updating its configuration mid-read.
                device.generation += 1;
            }
            calls
        });
        assert_eq!(value, Ok(3));
    }

    #[test]
    fn consistent_read_gives_up_when_config_never_settles() {
        let mut device = FakeDevice::new(VIRTIO_F_VERSION_1);
        let value = read_consistent(&mut device, 2, |device| {
            device.generation += 1;
        });
        assert_eq!(value, Err(TransportError::UnstableConfiguration));
    }

    #[test]
    fn common_config_layout_matches_spec() {
        assert_eq!(offset::QUEUE_DEVICE + 8, COMMON_CONFIG_MIN_LEN as u16);
        assert_eq!(offset::CONFIG_MSIX_VECTOR, 16);
        assert_eq!(offset::NUM_QUEUES, 18);
        assert_eq!(offset::QUEUE_SELECT, 22);
        assert_eq!(offset::QUEUE_ENABLE, 28);
        assert_eq!(offset::QUEUE_NOTIFY_OFF, 30);
    }
}
