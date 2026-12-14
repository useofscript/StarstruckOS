//! Virtio device support.
//!
//! `pci` identifies virtio PCI functions and parses their vendor capabilities
//! into a validated register layout without writing configuration space.
//! `transport` runs the status and feature handshake up to FEATURES_OK through
//! an abstract register interface. Nothing here sets up queues, sets
//! DRIVER_OK, or enables DMA yet.

pub mod pci;
pub mod transport;

pub use pci::{
    BarKind, PciConfigSpace, VirtioCapabilityError, VirtioDeviceKind, VirtioPciLayout,
    VirtioRegion, classify_device, decode_bar, parse_virtio_capabilities,
};
pub use transport::{
    COMMON_CONFIG_MIN_LEN, CommonConfig, TransportError, VIRTIO_F_VERSION_1, negotiate,
    read_consistent, read_device_features, reset_device, select_features,
};
