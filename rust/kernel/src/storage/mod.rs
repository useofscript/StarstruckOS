//! Storage primitives that are independent of any physical device or filesystem.

pub mod block;
#[cfg(test)]
pub(crate) mod crash;
pub mod exfat;
pub mod ext2;
pub mod ext4;
pub mod fat;
pub mod fs;
pub mod live;
pub mod ntfs;
pub mod partition;
pub mod user_data;

pub use block::{BlockDevice, BlockError, BlockRange, validate_transfer};
pub use exfat::ExfatFileSystem;
pub use ext2::Ext2FileSystem;
pub use ext4::Ext4FileSystem;
pub use fat::{FatFileSystem, FatType, Recovery};
pub use fs::{DirCursor, DirEntry, FileSystem, FsError, Node, NodeKind};
pub use ntfs::NtfsFileSystem;
pub use partition::{
    Partition, PartitionDevice, PartitionError, PartitionTable, PartitionType, TableKind,
    check_gpt_backup, read_partition_table,
};
pub use user_data::{
    USER_DATA_MAX, UserDataError, UserDataRead, UserDataRecovery, UserDataVolume, UserDataWrite,
    read_user_data, recover_user_data, write_user_data,
};
