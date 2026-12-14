//! Virtio device support.
//!
//! This module currently covers discovery only: identifying virtio PCI
//! functions and parsing their vendor capabilities into a validated register
//! layout. It performs no configuration-space writes, enables no device, and
//! sets up no DMA. Device initialization is deliberately a separate step.

pub mod pci;

pub use pci::{
    BarKind, PciConfigSpace, VirtioCapabilityError, VirtioDeviceKind, VirtioPciLayout,
    VirtioRegion, classify_device, decode_bar, parse_virtio_capabilities,
};
