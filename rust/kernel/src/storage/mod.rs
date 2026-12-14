//! Storage primitives that are independent of any physical device or filesystem.

pub mod block;

pub use block::{BlockDevice, BlockError, BlockRange, validate_transfer};
