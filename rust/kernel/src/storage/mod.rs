//! Storage primitives that are independent of any physical device or filesystem.

pub mod block;
pub mod partition;

pub use block::{BlockDevice, BlockError, BlockRange, validate_transfer};
pub use partition::{
    Partition, PartitionDevice, PartitionError, PartitionTable, PartitionType, TableKind,
    read_partition_table,
};
