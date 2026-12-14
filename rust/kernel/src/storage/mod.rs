//! Storage primitives that are independent of any physical device or filesystem.

pub mod block;
pub mod fat;
pub mod fs;
pub mod partition;

pub use block::{BlockDevice, BlockError, BlockRange, validate_transfer};
pub use fat::{FatFileSystem, FatType};
pub use fs::{DirCursor, DirEntry, FileSystem, FsError, Node, NodeKind};
pub use partition::{
    Partition, PartitionDevice, PartitionError, PartitionTable, PartitionType, TableKind,
    check_gpt_backup, read_partition_table,
};
