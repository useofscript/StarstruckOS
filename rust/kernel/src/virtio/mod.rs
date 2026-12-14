//! Virtio device support.
//!
//! `ffi` exposes read-only discovery to the C kernel's PCI scan.
//! `pci` identifies virtio PCI functions and parses their vendor capabilities
//! into a validated register layout without writing configuration space.
//! `transport` runs the status and feature handshake up to FEATURES_OK through
//! an abstract register interface. `queue` manages a bounded split virtqueue
//! and validates device completions. Nothing here programs a queue into a
//! device, sets DRIVER_OK, or enables DMA yet.

pub mod ffi;
pub mod pci;
pub mod queue;
pub mod transport;

pub use pci::{
    BarKind, PciConfigSpace, VirtioCapabilityError, VirtioDeviceKind, VirtioPciLayout,
    VirtioRegion, classify_device, decode_bar, parse_virtio_capabilities,
};
pub use queue::{Buffer, Completion, MAX_CHAIN_LEN, MAX_QUEUE_SIZE, QueueError, SplitQueue};
pub use transport::{
    COMMON_CONFIG_MIN_LEN, CommonConfig, TransportError, VIRTIO_F_VERSION_1, negotiate,
    read_consistent, read_device_features, reset_device, select_features,
};
