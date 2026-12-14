//! Read-only FAT12, FAT16 and FAT32 reader.
//!
//! Mounts a FAT volume from any 512-byte-block [`BlockDevice`] (usually a
//! [`PartitionDevice`](super::PartitionDevice)) and implements
//! [`FileSystem`]. The FAT type comes from the cluster count, as the FAT
//! specification requires, never from the label in the boot sector.
//!
//! Everything read from the disk is treated as untrusted: the boot sector is
//! validated against the device size, every cluster number is range-checked,
//! and every chain walk is bounded by the number of clusters, so a looping
//! chain is reported as corruption instead of hanging. Long (VFAT) names are
//! used only when their checksum matches the short entry they belong to.
//! The reader allocates nothing and never writes to the device.

use super::block::BlockDevice;
use super::fs::{DirCursor, DirEntry, FileSystem, FsError, MAX_NAME_LEN, Node, NodeKind};

const SECTOR_SIZE: usize = 512;
const DIR_ENTRY_SIZE: usize = 32;
const ENTRIES_PER_SECTOR: u64 = (SECTOR_SIZE / DIR_ENTRY_SIZE) as u64;

const ATTR_READ_ONLY: u8 = 0x01;
const ATTR_HIDDEN: u8 = 0x02;
const ATTR_SYSTEM: u8 = 0x04;
const ATTR_VOLUME_ID: u8 = 0x08;
const ATTR_DIRECTORY: u8 = 0x10;
const ATTR_LONG_NAME: u8 = ATTR_READ_ONLY | ATTR_HIDDEN | ATTR_SYSTEM | ATTR_VOLUME_ID;

const ENTRY_END: u8 = 0x00;
const ENTRY_DELETED: u8 = 0xE5;
/// A short name whose first byte really is 0xE5 stores 0x05 instead.
const ENTRY_KANJI_E5: u8 = 0x05;

/// Case flags some writers keep in byte 12 of a short entry.
const CASE_LOWER_BASE: u8 = 0x08;
const CASE_LOWER_EXT: u8 = 0x10;

/// UTF-16 units in one long-name entry, and the most entries one name uses.
const LFN_UNITS_PER_ENTRY: usize = 13;
const LFN_MAX_ENTRIES: usize = 20;
const LFN_LAST: u8 = 0x40;

/// Largest FAT32 cluster count; higher values collide with reserved markers.
const FAT32_MAX_CLUSTERS: u64 = 0x0FFF_FFF5 - 2;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum FatType {
    Fat12,
    Fat16,
    Fat32,
}

/// A mounted FAT volume.
pub struct FatFileSystem<D: BlockDevice> {
    device: D,
    fat_type: FatType,
    sectors_per_cluster: u32,
    /// First sector of the FAT copy in use.
    fat_start: u64,
    /// Fixed root directory region (FAT12 and FAT16 only).
    root_dir_start: u64,
    root_entries: u32,
    data_start: u64,
    cluster_count: u32,
    /// First cluster of the root directory (FAT32 only).
    root_cluster: u32,
    /// The last FAT sector read, so chain walks do not re-read it.
    fat_cache: [u8; SECTOR_SIZE],
    fat_cache_lba: Option<u64>,
}

/// Where a directory's entries live.
#[derive(Clone, Copy)]
enum DirLocation {
    /// The fixed FAT12/FAT16 root region.
    FixedRoot,
    Chain(u32),
}

/// A long name being collected, entry by entry, before its short entry.
struct LongName {
    units: [u16; LFN_MAX_ENTRIES * LFN_UNITS_PER_ENTRY],
    /// Sequence number expected next (counting down to 1), or 0 when idle.
    expected: u8,
    entries: u8,
    checksum: u8,
}

impl LongName {
    const fn new() -> Self {
        Self {
            units: [0; LFN_MAX_ENTRIES * LFN_UNITS_PER_ENTRY],
            expected: 0,
            entries: 0,
            checksum: 0,
        }
    }

    fn reset(&mut self) {
        self.expected = 0;
        self.entries = 0;
    }

    fn add(&mut self, raw: &[u8]) {
        let order = raw[0];
        let sequence = order & 0x1F;
        if order & LFN_LAST != 0 {
            if sequence == 0 || sequence as usize > LFN_MAX_ENTRIES {
                self.reset();
                return;
            }
            self.entries = sequence;
            self.checksum = raw[13];
        } else if self.expected == 0 || sequence != self.expected || raw[13] != self.checksum {
            self.reset();
            return;
        }
        let base = (sequence as usize - 1) * LFN_UNITS_PER_ENTRY;
        let offsets = [1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30];
        for (slot, offset) in offsets.into_iter().enumerate() {
            self.units[base + slot] = u16::from_le_bytes([raw[offset], raw[offset + 1]]);
        }
        self.expected = sequence - 1;
    }

    /// The complete name as UTF-8, when the collected entries end at
    /// sequence 1, belong to `short` and fit in `out`.
    fn finish(&mut self, short: &[u8; 11], out: &mut [u8; MAX_NAME_LEN]) -> Option<usize> {
        let complete =
            self.entries != 0 && self.expected == 0 && self.checksum == short_checksum(short);
        let count = self.entries as usize * LFN_UNITS_PER_ENTRY;
        self.reset();
        if !complete {
            return None;
        }
        let units = &self.units[..count];
        let len = units.iter().position(|&unit| unit == 0).unwrap_or(count);
        let mut written = 0;
        for decoded in core::char::decode_utf16(units[..len].iter().copied()) {
            let ch = decoded.ok()?;
            let mut buf = [0u8; 4];
            let bytes = ch.encode_utf8(&mut buf).as_bytes();
            out.get_mut(written..written + bytes.len())?
                .copy_from_slice(bytes);
            written += bytes.len();
        }
        (written != 0).then_some(written)
    }
}

impl<D: BlockDevice> FatFileSystem<D> {
    /// Validate the boot sector of `device` and mount it read-only.
    pub fn mount(mut device: D) -> Result<Self, FsError> {
        if device.block_size_bytes() as usize != SECTOR_SIZE {
            return Err(FsError::Unsupported);
        }
        let mut boot = [0u8; SECTOR_SIZE];
        device.read_blocks(0, 1, &mut boot)?;
        if boot[510..512] != [0x55, 0xAA] || !matches!(boot[0], 0xEB | 0xE9) {
            return Err(FsError::NotThisFormat);
        }
        if le_u16(&boot, 11) as usize != SECTOR_SIZE {
            return Err(FsError::Unsupported);
        }
        let sectors_per_cluster = u32::from(boot[13]);
        if !sectors_per_cluster.is_power_of_two() || sectors_per_cluster > 128 {
            return Err(FsError::Corrupt);
        }
        let reserved = u64::from(le_u16(&boot, 14));
        let fat_count = u64::from(boot[16]);
        let root_entries = u32::from(le_u16(&boot, 17));
        let total_sectors = match le_u16(&boot, 19) {
            0 => u64::from(le_u32(&boot, 32)),
            small => u64::from(small),
        };
        let fat16_size = le_u16(&boot, 22);
        let fat_size = match fat16_size {
            0 => u64::from(le_u32(&boot, 36)),
            small => u64::from(small),
        };
        if reserved == 0 || fat_count == 0 || fat_size == 0 || total_sectors == 0 {
            return Err(FsError::Corrupt);
        }
        if fat_count > 2 {
            return Err(FsError::Unsupported);
        }
        if total_sectors > device.block_count() {
            return Err(FsError::Corrupt);
        }

        let root_dir_sectors =
            (u64::from(root_entries) * DIR_ENTRY_SIZE as u64).div_ceil(SECTOR_SIZE as u64);
        // Every term is at most 2^32, so the sum cannot overflow a u64.
        let root_dir_start = reserved + fat_count * fat_size;
        let data_start = root_dir_start + root_dir_sectors;
        if data_start >= total_sectors {
            return Err(FsError::Corrupt);
        }
        let clusters = (total_sectors - data_start) / u64::from(sectors_per_cluster);
        let fat_type = if clusters < 4085 {
            FatType::Fat12
        } else if clusters < 65525 {
            FatType::Fat16
        } else {
            FatType::Fat32
        };
        if clusters == 0 || clusters > FAT32_MAX_CLUSTERS {
            return Err(FsError::Corrupt);
        }
        let cluster_count = clusters as u32;

        // The FAT must have an entry for every cluster, plus the two reserved
        // entries at the start.
        let entries = clusters + 2;
        let fat_bytes_needed = match fat_type {
            FatType::Fat12 => (entries * 3).div_ceil(2),
            FatType::Fat16 => entries * 2,
            FatType::Fat32 => entries * 4,
        };
        if fat_size * (SECTOR_SIZE as u64) < fat_bytes_needed {
            return Err(FsError::Corrupt);
        }

        let mut fat_index = 0;
        let mut root_cluster = 0;
        if fat_type == FatType::Fat32 {
            if root_entries != 0 || fat16_size != 0 {
                return Err(FsError::Corrupt);
            }
            if le_u16(&boot, 42) != 0 {
                return Err(FsError::Unsupported);
            }
            // With mirroring off, only the active FAT is current.
            let flags = le_u16(&boot, 40);
            if flags & 0x80 != 0 {
                fat_index = u64::from(flags & 0x0F);
                if fat_index >= fat_count {
                    return Err(FsError::Corrupt);
                }
            }
            root_cluster = le_u32(&boot, 44);
            if !valid_cluster(root_cluster, cluster_count) {
                return Err(FsError::Corrupt);
            }
        } else if root_entries == 0 {
            return Err(FsError::Corrupt);
        }

        Ok(Self {
            device,
            fat_type,
            sectors_per_cluster,
            fat_start: reserved + fat_index * fat_size,
            root_dir_start,
            root_entries,
            data_start,
            cluster_count,
            root_cluster,
            fat_cache: [0; SECTOR_SIZE],
            fat_cache_lba: None,
        })
    }

    pub const fn fat_type(&self) -> FatType {
        self.fat_type
    }

    /// Number of data clusters on the volume.
    pub const fn cluster_count(&self) -> u32 {
        self.cluster_count
    }

    /// Give the device back.
    pub fn into_device(self) -> D {
        self.device
    }

    fn cluster_bytes(&self) -> u64 {
        u64::from(self.sectors_per_cluster) * SECTOR_SIZE as u64
    }

    fn cluster_lba(&self, cluster: u32) -> u64 {
        self.data_start + u64::from(cluster - 2) * u64::from(self.sectors_per_cluster)
    }

    fn fat_byte(&mut self, offset: u64) -> Result<u8, FsError> {
        let lba = self.fat_start + offset / SECTOR_SIZE as u64;
        if self.fat_cache_lba != Some(lba) {
            self.fat_cache_lba = None;
            self.device.read_blocks(lba, 1, &mut self.fat_cache)?;
            self.fat_cache_lba = Some(lba);
        }
        Ok(self.fat_cache[(offset % SECTOR_SIZE as u64) as usize])
    }

    /// The cluster after `cluster` in its chain, or `None` at the end.
    fn next_cluster(&mut self, cluster: u32) -> Result<Option<u32>, FsError> {
        let cluster64 = u64::from(cluster);
        let (value, end_marker) = match self.fat_type {
            FatType::Fat12 => {
                let offset = cluster64 + cluster64 / 2;
                let pair = u16::from_le_bytes([self.fat_byte(offset)?, self.fat_byte(offset + 1)?]);
                let value = if cluster & 1 == 1 {
                    pair >> 4
                } else {
                    pair & 0x0FFF
                };
                (u32::from(value), 0x0FF8)
            }
            FatType::Fat16 => {
                let offset = cluster64 * 2;
                let value =
                    u16::from_le_bytes([self.fat_byte(offset)?, self.fat_byte(offset + 1)?]);
                (u32::from(value), 0xFFF8)
            }
            FatType::Fat32 => {
                let offset = cluster64 * 4;
                let mut bytes = [0u8; 4];
                for (index, byte) in bytes.iter_mut().enumerate() {
                    *byte = self.fat_byte(offset + index as u64)?;
                }
                (u32::from_le_bytes(bytes) & 0x0FFF_FFFF, 0x0FFF_FFF8)
            }
        };
        if value >= end_marker {
            return Ok(None);
        }
        // Free (0), reserved (1), bad-cluster markers and anything past the
        // last cluster cannot appear inside a chain.
        if !valid_cluster(value, self.cluster_count) {
            return Err(FsError::Corrupt);
        }
        Ok(Some(value))
    }

    /// Follow `steps` links from `cluster`. Fails if the chain ends first.
    fn skip_clusters(&mut self, mut cluster: u32, steps: u64) -> Result<u32, FsError> {
        if steps >= u64::from(self.cluster_count) {
            return Err(FsError::Corrupt);
        }
        for _ in 0..steps {
            cluster = self.next_cluster(cluster)?.ok_or(FsError::Corrupt)?;
        }
        Ok(cluster)
    }

    fn dir_location(&self, dir: &Node) -> Result<DirLocation, FsError> {
        if dir.kind != NodeKind::Directory {
            return Err(FsError::NotADirectory);
        }
        match u32::try_from(dir.id) {
            Ok(0) if self.fat_type != FatType::Fat32 => Ok(DirLocation::FixedRoot),
            Ok(cluster) if valid_cluster(cluster, self.cluster_count) => {
                Ok(DirLocation::Chain(cluster))
            }
            _ => Err(FsError::Corrupt),
        }
    }

    /// Read the sector holding directory slot `slot`, or `None` past the end
    /// of the directory. `cursor.hint` caches the cluster of the slot.
    fn dir_sector(
        &mut self,
        location: DirLocation,
        cursor: &mut DirCursor,
        sector: &mut [u8; SECTOR_SIZE],
    ) -> Result<bool, FsError> {
        let slot = cursor.position;
        let lba = match location {
            DirLocation::FixedRoot => {
                if slot >= u64::from(self.root_entries) {
                    return Ok(false);
                }
                self.root_dir_start + slot / ENTRIES_PER_SECTOR
            }
            DirLocation::Chain(first) => {
                let per_cluster = self.cluster_bytes() / DIR_ENTRY_SIZE as u64;
                let index = slot / per_cluster;
                // A directory can never span more clusters than exist.
                if index >= u64::from(self.cluster_count) {
                    return Err(FsError::Corrupt);
                }
                let cluster = if slot == 0 {
                    first
                } else if slot.is_multiple_of(per_cluster) && cursor.hint != 0 {
                    match self.next_cluster(cursor.hint as u32)? {
                        Some(next) => next,
                        None => return Ok(false),
                    }
                } else if cursor.hint != 0 {
                    cursor.hint as u32
                } else {
                    match self.skip_to(first, index)? {
                        Some(cluster) => cluster,
                        None => return Ok(false),
                    }
                };
                cursor.hint = u64::from(cluster);
                let within = (slot % per_cluster) / ENTRIES_PER_SECTOR;
                self.cluster_lba(cluster) + within
            }
        };
        self.device.read_blocks(lba, 1, sector)?;
        Ok(true)
    }

    /// Like `skip_clusters`, but a chain that ends early is `None`.
    fn skip_to(&mut self, mut cluster: u32, steps: u64) -> Result<Option<u32>, FsError> {
        for _ in 0..steps {
            match self.next_cluster(cluster)? {
                Some(next) => cluster = next,
                None => return Ok(None),
            }
        }
        Ok(Some(cluster))
    }

    fn entry_node(&self, raw: &[u8]) -> Result<Node, FsError> {
        let mut cluster = u32::from(le_u16(raw, 26));
        if self.fat_type == FatType::Fat32 {
            cluster |= u32::from(le_u16(raw, 20)) << 16;
        }
        let size = le_u32(raw, 28);
        if raw[11] & ATTR_DIRECTORY != 0 {
            if !valid_cluster(cluster, self.cluster_count) {
                return Err(FsError::Corrupt);
            }
            return Ok(Node {
                kind: NodeKind::Directory,
                size: 0,
                id: u64::from(cluster),
            });
        }
        // An empty file may have no cluster; any other file must have one.
        if (size != 0 || cluster != 0) && !valid_cluster(cluster, self.cluster_count) {
            return Err(FsError::Corrupt);
        }
        Ok(Node {
            kind: NodeKind::File,
            size: u64::from(size),
            id: u64::from(cluster),
        })
    }
}

impl<D: BlockDevice> FileSystem for FatFileSystem<D> {
    fn root(&self) -> Node {
        Node {
            kind: NodeKind::Directory,
            size: 0,
            id: u64::from(self.root_cluster),
        }
    }

    fn read_dir(
        &mut self,
        dir: &Node,
        cursor: &mut DirCursor,
    ) -> Result<Option<DirEntry>, FsError> {
        let location = self.dir_location(dir)?;
        let mut sector = [0u8; SECTOR_SIZE];
        let mut long_name = LongName::new();
        loop {
            if !self.dir_sector(location, cursor, &mut sector)? {
                return Ok(None);
            }
            let start = (cursor.position % ENTRIES_PER_SECTOR) as usize * DIR_ENTRY_SIZE;
            let raw = &sector[start..start + DIR_ENTRY_SIZE];
            if raw[0] == ENTRY_END {
                return Ok(None);
            }
            cursor.position += 1;
            let attributes = raw[11];
            if raw[0] == ENTRY_DELETED {
                long_name.reset();
                continue;
            }
            if attributes & 0x3F == ATTR_LONG_NAME {
                long_name.add(raw);
                continue;
            }
            if attributes & ATTR_VOLUME_ID != 0 {
                long_name.reset();
                continue;
            }
            let mut short = [0u8; 11];
            short.copy_from_slice(&raw[..11]);
            if short[0] == b'.' {
                // "." and "..".
                long_name.reset();
                continue;
            }
            let node = self.entry_node(raw)?;
            let mut name = [0u8; MAX_NAME_LEN];
            let len = match long_name.finish(&short, &mut name) {
                Some(len) => len,
                None => short_name(&short, raw[12], &mut name),
            };
            // An all-blank short name has no name at all.
            return DirEntry::new(node, &name[..len])
                .map(Some)
                .ok_or(FsError::Corrupt);
        }
    }

    fn read(&mut self, file: &Node, offset: u64, buffer: &mut [u8]) -> Result<usize, FsError> {
        if file.kind != NodeKind::File {
            return Err(FsError::NotAFile);
        }
        if offset >= file.size || buffer.is_empty() {
            return Ok(0);
        }
        let first = u32::try_from(file.id).map_err(|_| FsError::Corrupt)?;
        if !valid_cluster(first, self.cluster_count) {
            return Err(FsError::Corrupt);
        }
        let wanted = buffer
            .len()
            .min((file.size - offset).min(usize::MAX as u64) as usize);
        let cluster_bytes = self.cluster_bytes();
        let mut cluster = self.skip_clusters(first, offset / cluster_bytes)?;
        let mut position = offset;
        let mut copied = 0;
        let mut sector = [0u8; SECTOR_SIZE];
        while copied < wanted {
            let within_cluster = position % cluster_bytes;
            if within_cluster == 0 && position != offset {
                cluster = self.next_cluster(cluster)?.ok_or(FsError::Corrupt)?;
            }
            let lba = self.cluster_lba(cluster) + within_cluster / SECTOR_SIZE as u64;
            self.device.read_blocks(lba, 1, &mut sector)?;
            let within_sector = (position % SECTOR_SIZE as u64) as usize;
            let take = (SECTOR_SIZE - within_sector).min(wanted - copied);
            buffer[copied..copied + take]
                .copy_from_slice(&sector[within_sector..within_sector + take]);
            copied += take;
            position += take as u64;
        }
        Ok(copied)
    }

    /// FAT names are case-insensitive (ASCII letters only, as here).
    fn name_matches(&self, stored: &[u8], wanted: &[u8]) -> bool {
        stored.eq_ignore_ascii_case(wanted)
    }
}

const fn valid_cluster(cluster: u32, cluster_count: u32) -> bool {
    // Clusters 0 and 1 are reserved; data clusters are 2..cluster_count+2.
    cluster >= 2 && (cluster as u64) < cluster_count as u64 + 2
}

/// Checksum of an 8.3 name, stored in each of its long-name entries.
fn short_checksum(short: &[u8; 11]) -> u8 {
    short
        .iter()
        .fold(0u8, |sum, &byte| sum.rotate_right(1).wrapping_add(byte))
}

/// Render an 8.3 entry as `NAME.EXT`, honouring the lowercase flags. Bytes
/// outside ASCII (an OEM code page) become `?`.
fn short_name(short: &[u8; 11], case: u8, out: &mut [u8; MAX_NAME_LEN]) -> usize {
    let mut base = [0u8; 8];
    base.copy_from_slice(&short[..8]);
    if base[0] == ENTRY_KANJI_E5 {
        base[0] = 0xE5;
    }
    let mut len = 0;
    let mut push = |byte: u8, lower: bool| {
        out[len] = match byte {
            0x80.. => b'?',
            _ if lower => byte.to_ascii_lowercase(),
            _ => byte,
        };
        len += 1;
    };
    let base_len = base
        .iter()
        .rposition(|&byte| byte != b' ')
        .map_or(0, |i| i + 1);
    for &byte in &base[..base_len] {
        push(byte, case & CASE_LOWER_BASE != 0);
    }
    let ext = &short[8..11];
    let ext_len = ext
        .iter()
        .rposition(|&byte| byte != b' ')
        .map_or(0, |i| i + 1);
    if ext_len != 0 {
        push(b'.', false);
        for &byte in &ext[..ext_len] {
            push(byte, case & CASE_LOWER_EXT != 0);
        }
    }
    len
}

fn le_u16(bytes: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes([bytes[offset], bytes[offset + 1]])
}

fn le_u32(bytes: &[u8], offset: usize) -> u32 {
    let mut value = [0u8; 4];
    value.copy_from_slice(&bytes[offset..offset + 4]);
    u32::from_le_bytes(value)
}

#[cfg(test)]
pub(crate) mod tests {
    extern crate std;

    use super::*;
    use crate::storage::block::{BlockError, BlockRange};
    use std::collections::BTreeMap;
    use std::string::String;
    use std::vec;
    use std::vec::Vec;

    /// Memory-backed device that refuses all writes.
    struct Disk {
        bytes: Vec<u8>,
        block_size: u32,
    }

    impl BlockDevice for Disk {
        fn block_size_bytes(&self) -> u32 {
            self.block_size
        }

        fn block_count(&self) -> u64 {
            (self.bytes.len() / SECTOR_SIZE) as u64
        }

        fn read_blocks_impl(
            &mut self,
            range: BlockRange,
            buffer: &mut [u8],
        ) -> Result<(), BlockError> {
            let start = range.byte_offset();
            buffer.copy_from_slice(&self.bytes[start..start + range.byte_len()]);
            Ok(())
        }

        fn write_blocks_impl(&mut self, _: BlockRange, _: &[u8]) -> Result<(), BlockError> {
            panic!("the FAT reader must never write");
        }
    }

    fn put_u16(bytes: &mut [u8], offset: usize, value: u16) {
        bytes[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
    }

    fn put_u32(bytes: &mut [u8], offset: usize, value: u32) {
        bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
    }

    /// A small FAT volume laid out the way `mkfs.fat` does, with one sector
    /// per cluster so chains are easy to reason about.
    pub(crate) struct Image {
        disk: Disk,
        kind: FatType,
        fats: u64,
        reserved: u64,
        fat_size: u64,
        root_start: u64,
        data_start: u64,
        /// Next free entry slot of each directory, by first cluster (0 is
        /// the fixed FAT12/FAT16 root).
        slots: BTreeMap<u32, usize>,
    }

    impl Image {
        pub(crate) fn new(kind: FatType) -> Self {
            let (total, reserved, fat_size, root_entries) = match kind {
                FatType::Fat12 => (2048u64, 1u64, 6u64, 64u16),
                FatType::Fat16 => (8192, 1, 32, 64),
                FatType::Fat32 => (66600, 32, 521, 0),
            };
            let mut disk = Disk {
                bytes: vec![0; total as usize * SECTOR_SIZE],
                block_size: SECTOR_SIZE as u32,
            };
            let boot = &mut disk.bytes[..SECTOR_SIZE];
            boot[0] = 0xEB;
            boot[1] = 0x3C;
            boot[2] = 0x90;
            boot[3..11].copy_from_slice(b"MSWIN4.1");
            put_u16(boot, 11, SECTOR_SIZE as u16);
            boot[13] = 1;
            put_u16(boot, 14, reserved as u16);
            boot[16] = 2;
            put_u16(boot, 17, root_entries);
            if total < 65536 {
                put_u16(boot, 19, total as u16);
            } else {
                put_u32(boot, 32, total as u32);
            }
            boot[21] = 0xF8;
            if kind == FatType::Fat32 {
                put_u32(boot, 36, fat_size as u32);
                put_u32(boot, 44, 2);
            } else {
                put_u16(boot, 22, fat_size as u16);
            }
            boot[510] = 0x55;
            boot[511] = 0xAA;

            let root_start = reserved + 2 * fat_size;
            let root_sectors = (u64::from(root_entries) * 32).div_ceil(SECTOR_SIZE as u64);
            let mut image = Self {
                disk,
                kind,
                fats: 2,
                reserved,
                fat_size,
                root_start,
                data_start: root_start + root_sectors,
                slots: BTreeMap::new(),
            };
            image.set_fat(0, 0x0FFF_FFF8);
            image.set_fat(1, image.end_marker());
            if kind == FatType::Fat32 {
                image.set_fat(2, image.end_marker());
            }
            image
        }

        pub(crate) fn root(&self) -> u32 {
            if self.kind == FatType::Fat32 { 2 } else { 0 }
        }

        fn end_marker(&self) -> u32 {
            match self.kind {
                FatType::Fat12 => 0xFFF,
                FatType::Fat16 => 0xFFFF,
                FatType::Fat32 => 0x0FFF_FFFF,
            }
        }

        fn boot(&mut self) -> &mut [u8] {
            &mut self.disk.bytes[..SECTOR_SIZE]
        }

        fn set_fat(&mut self, cluster: u32, value: u32) {
            for copy in 0..self.fats {
                let base = ((self.reserved + copy * self.fat_size) as usize) * SECTOR_SIZE;
                let fat = &mut self.disk.bytes[base..];
                let c = cluster as usize;
                match self.kind {
                    FatType::Fat12 => {
                        let offset = c + c / 2;
                        if c % 2 == 1 {
                            fat[offset] = (fat[offset] & 0x0F) | ((value << 4) as u8 & 0xF0);
                            fat[offset + 1] = (value >> 4) as u8;
                        } else {
                            fat[offset] = value as u8;
                            fat[offset + 1] =
                                (fat[offset + 1] & 0xF0) | ((value >> 8) as u8 & 0x0F);
                        }
                    }
                    FatType::Fat16 => put_u16(fat, c * 2, value as u16),
                    FatType::Fat32 => put_u32(fat, c * 4, value),
                }
            }
        }

        fn get_fat(&self, cluster: u32) -> u32 {
            let base = (self.reserved as usize) * SECTOR_SIZE;
            let fat = &self.disk.bytes[base..];
            let c = cluster as usize;
            match self.kind {
                FatType::Fat12 => {
                    let offset = c + c / 2;
                    let pair = u16::from_le_bytes([fat[offset], fat[offset + 1]]);
                    u32::from(if c % 2 == 1 { pair >> 4 } else { pair & 0xFFF })
                }
                FatType::Fat16 => u32::from(le_u16(fat, c * 2)),
                FatType::Fat32 => le_u32(fat, c * 4),
            }
        }

        fn chain(&mut self, clusters: &[u32]) {
            for pair in clusters.windows(2) {
                self.set_fat(pair[0], pair[1]);
            }
            if let Some(&last) = clusters.last() {
                self.set_fat(last, self.end_marker());
            }
        }

        fn cluster_bytes(&mut self, cluster: u32) -> &mut [u8] {
            let start = (self.data_start as usize + cluster as usize - 2) * SECTOR_SIZE;
            &mut self.disk.bytes[start..start + SECTOR_SIZE]
        }

        fn write_data(&mut self, clusters: &[u32], data: &[u8]) {
            for (cluster, chunk) in clusters.iter().zip(data.chunks(SECTOR_SIZE)) {
                self.cluster_bytes(*cluster)[..chunk.len()].copy_from_slice(chunk);
            }
        }

        /// Write a raw entry into the next free slot of `dir`.
        fn append(&mut self, dir: u32, raw: [u8; 32]) {
            let slot = *self.slots.entry(dir).or_insert(0);
            self.slots.insert(dir, slot + 1);
            let offset = if dir == 0 {
                self.root_start as usize * SECTOR_SIZE + slot * 32
            } else {
                let mut cluster = dir;
                for _ in 0..slot / 16 {
                    cluster = self.get_fat(cluster);
                }
                (self.data_start as usize + cluster as usize - 2) * SECTOR_SIZE + (slot % 16) * 32
            };
            self.disk.bytes[offset..offset + 32].copy_from_slice(&raw);
        }

        fn append_named(&mut self, dir: u32, short: &[u8; 11], long: Option<&str>, raw: [u8; 32]) {
            if let Some(long) = long {
                for entry in long_entries(long, short) {
                    self.append(dir, entry);
                }
            }
            self.append(dir, raw);
        }

        pub(crate) fn add_file(
            &mut self,
            dir: u32,
            short: &[u8; 11],
            long: Option<&str>,
            clusters: &[u32],
            data: &[u8],
        ) {
            self.chain(clusters);
            self.write_data(clusters, data);
            let first = clusters.first().copied().unwrap_or(0);
            let raw = short_entry(short, 0x20, first, data.len() as u32);
            self.append_named(dir, short, long, raw);
        }

        pub(crate) fn add_dir(
            &mut self,
            parent: u32,
            short: &[u8; 11],
            long: Option<&str>,
            clusters: &[u32],
        ) {
            self.chain(clusters);
            let first = clusters[0];
            self.append(first, short_entry(b".          ", ATTR_DIRECTORY, first, 0));
            self.append(
                first,
                short_entry(b"..         ", ATTR_DIRECTORY, parent, 0),
            );
            let raw = short_entry(short, ATTR_DIRECTORY, first, 0);
            self.append_named(parent, short, long, raw);
        }

        pub(crate) fn into_bytes(self) -> Vec<u8> {
            self.disk.bytes
        }

        fn mount(self) -> FatFileSystem<Disk> {
            FatFileSystem::mount(self.disk).unwrap()
        }
    }

    fn short_entry(name: &[u8; 11], attributes: u8, cluster: u32, size: u32) -> [u8; 32] {
        let mut raw = [0u8; 32];
        raw[..11].copy_from_slice(name);
        raw[11] = attributes;
        put_u16(&mut raw, 20, (cluster >> 16) as u16);
        put_u16(&mut raw, 26, cluster as u16);
        put_u32(&mut raw, 28, size);
        raw
    }

    /// Long-name entries for `long`, in on-disk order (last part first).
    fn long_entries(long: &str, short: &[u8; 11]) -> Vec<[u8; 32]> {
        let mut units: Vec<u16> = long.encode_utf16().collect();
        if !units.len().is_multiple_of(13) {
            units.push(0);
        }
        while !units.len().is_multiple_of(13) {
            units.push(0xFFFF);
        }
        let parts = units.len() / 13;
        let checksum = short_checksum(short);
        let offsets = [1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30];
        (0..parts)
            .rev()
            .map(|part| {
                let mut raw = [0u8; 32];
                raw[0] = (part + 1) as u8 | if part + 1 == parts { LFN_LAST } else { 0 };
                raw[11] = ATTR_LONG_NAME;
                raw[13] = checksum;
                for (slot, offset) in offsets.iter().enumerate() {
                    put_u16(&mut raw, *offset, units[part * 13 + slot]);
                }
                raw
            })
            .collect()
    }

    fn list<F: FileSystem>(fs: &mut F, dir: &Node) -> Vec<String> {
        let mut cursor = DirCursor::default();
        let mut names = Vec::new();
        while let Some(entry) = fs.read_dir(dir, &mut cursor).unwrap() {
            names.push(String::from_utf8(entry.name().to_vec()).unwrap());
        }
        names
    }

    fn read_all<F: FileSystem>(fs: &mut F, path: &str) -> Vec<u8> {
        let node = fs.lookup(path.as_bytes()).unwrap();
        let mut data = vec![0u8; node.size as usize + 10];
        let len = fs.read(&node, 0, &mut data).unwrap();
        data.truncate(len);
        data
    }

    fn pattern(len: usize) -> Vec<u8> {
        (0..len).map(|i| (i * 7 + i / 251) as u8).collect()
    }

    const ALL: [FatType; 3] = [FatType::Fat12, FatType::Fat16, FatType::Fat32];

    #[test]
    fn picks_the_fat_type_from_the_cluster_count() {
        let expected = [
            (FatType::Fat12, 2031),
            (FatType::Fat16, 8123),
            (FatType::Fat32, 65526),
        ];
        for (kind, clusters) in expected {
            let fs = Image::new(kind).mount();
            assert_eq!((fs.fat_type(), fs.cluster_count()), (kind, clusters));
        }
    }

    #[test]
    fn reads_files_and_directories_in_every_fat_type() {
        for kind in ALL {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(root, b"HELLO   TXT", None, &[10], b"hello, world");
            // A fragmented three-cluster file; FAT32 also uses a cluster above
            // 65535 so the high half of the cluster number matters.
            let far = if kind == FatType::Fat32 { 65527 } else { 31 };
            let big = pattern(1300);
            image.add_file(root, b"BIG     BIN", Some("big.bin"), &[20, 9, far], &big);
            image.add_dir(root, b"DOCS       ", None, &[40]);
            image.add_file(40, b"README~1MD ", Some("Read Me.md"), &[41], b"docs");
            image.add_file(root, b"EMPTY      ", None, &[], b"");

            let mut fs = image.mount();
            let root = fs.root();
            assert_eq!(
                list(&mut fs, &root),
                ["HELLO.TXT", "big.bin", "DOCS", "EMPTY"]
            );
            let docs = fs.lookup(b"/docs").unwrap();
            assert_eq!(docs.kind, NodeKind::Directory);
            assert_eq!(list(&mut fs, &docs), ["Read Me.md"]);

            assert_eq!(read_all(&mut fs, "/hello.txt"), b"hello, world");
            assert_eq!(read_all(&mut fs, "DOCS/read me.MD"), b"docs");
            assert_eq!(read_all(&mut fs, "/big.bin"), big);
            assert_eq!(read_all(&mut fs, "/empty"), b"");

            // Reads that start mid-file and cross cluster boundaries.
            let node = fs.lookup(b"/big.bin").unwrap();
            let mut buffer = [0u8; 600];
            assert_eq!(fs.read(&node, 500, &mut buffer), Ok(600));
            assert_eq!(buffer[..], big[500..1100]);
            assert_eq!(fs.read(&node, 1000, &mut buffer), Ok(300));
            assert_eq!(buffer[..300], big[1000..]);
            assert_eq!(fs.read(&node, 1300, &mut buffer), Ok(0));
            assert_eq!(fs.read(&node, u64::MAX, &mut buffer), Ok(0));
        }
    }

    #[test]
    fn decodes_long_and_short_names() {
        let mut image = Image::new(FatType::Fat16);
        image.add_file(
            0,
            b"AFAIRL~1TXT",
            Some("A fairly long file name.txt"),
            &[],
            b"",
        );
        image.add_file(0, b"CAFE    TXT", Some("caf\u{e9} \u{1F600}.txt"), &[], b"");
        // A long name whose checksum belongs to another short name.
        let mut wrong = long_entries("ignored name", b"OTHER      ");
        for entry in wrong.drain(..) {
            image.append(0, entry);
        }
        image.append(0, short_entry(b"KEPT    BIN", 0x20, 0, 0));
        // Lowercase flags, as Windows writes them for all-lowercase 8.3 names.
        let mut lower = short_entry(b"README  TXT", 0x20, 0, 0);
        lower[12] = CASE_LOWER_BASE | CASE_LOWER_EXT;
        image.append(0, lower);
        image.append(0, short_entry(b"\x05BC     DAT", 0x20, 0, 0));
        image.append(0, short_entry(b"NOEXT      ", 0x20, 0, 0));

        let mut fs = image.mount();
        let root = fs.root();
        assert_eq!(
            list(&mut fs, &root),
            [
                "A fairly long file name.txt",
                "caf\u{e9} \u{1F600}.txt",
                "KEPT.BIN",
                "readme.txt",
                "?BC.DAT",
                "NOEXT",
            ]
        );
    }

    #[test]
    fn skips_deleted_labels_and_stops_at_the_end_marker() {
        let mut image = Image::new(FatType::Fat12);
        image.append(0, short_entry(b"STARVOL    ", ATTR_VOLUME_ID, 0, 0));
        let mut deleted = short_entry(b"GONE    TXT", 0x20, 0, 0);
        deleted[0] = ENTRY_DELETED;
        // A deleted file's long name is ignored too.
        for mut entry in long_entries("gone forever.txt", b"GONE    TXT") {
            entry[0] = ENTRY_DELETED;
            image.append(0, entry);
        }
        image.append(0, deleted);
        image.add_file(0, b"LIVE    TXT", None, &[], b"");
        image.append(0, [0u8; 32]);
        image.append(0, short_entry(b"HIDDEN  TXT", 0x20, 0, 0));

        let mut fs = image.mount();
        let root = fs.root();
        assert_eq!(list(&mut fs, &root), ["LIVE.TXT"]);
    }

    #[test]
    fn lists_directories_across_clusters_and_full_fixed_roots() {
        let mut image = Image::new(FatType::Fat16);
        // Sixteen entries fit in one sector-sized cluster; use two, apart.
        image.add_dir(0, b"MANY       ", None, &[50, 12]);
        for i in 0..20u8 {
            let mut name = *b"FILE00     ";
            name[4] = b'0' + i / 10;
            name[5] = b'0' + i % 10;
            image.add_file(50, &name, None, &[], b"");
        }
        // Fill the fixed root completely: no end marker to stop at.
        for i in 0..63u8 {
            let mut name = *b"R00        ";
            name[1] = b'0' + i / 10;
            name[2] = b'0' + i % 10;
            image.add_file(0, &name, None, &[], b"");
        }

        let mut fs = image.mount();
        let many = fs.lookup(b"many").unwrap();
        let names = list(&mut fs, &many);
        assert_eq!(names.len(), 20);
        assert_eq!(names[19], "FILE19");
        let root = fs.root();
        assert_eq!(list(&mut fs, &root).len(), 64);
    }

    #[test]
    fn rejects_bad_boot_sectors() {
        type Edit = fn(&mut [u8]);
        let cases: [(FatType, Edit, FsError); 16] = [
            (FatType::Fat16, |b| b[510] = 0, FsError::NotThisFormat),
            (FatType::Fat16, |b| b[0] = 0, FsError::NotThisFormat),
            (
                FatType::Fat16,
                |b| put_u16(b, 11, 1024),
                FsError::Unsupported,
            ),
            (FatType::Fat16, |b| b[13] = 3, FsError::Corrupt),
            (FatType::Fat16, |b| b[13] = 0, FsError::Corrupt),
            (FatType::Fat16, |b| put_u16(b, 14, 0), FsError::Corrupt),
            (FatType::Fat16, |b| b[16] = 0, FsError::Corrupt),
            (FatType::Fat16, |b| b[16] = 3, FsError::Unsupported),
            // Bigger than the device.
            (FatType::Fat16, |b| put_u16(b, 19, 9000), FsError::Corrupt),
            // A FAT too small for the clusters it must describe.
            (FatType::Fat16, |b| put_u16(b, 22, 1), FsError::Corrupt),
            (FatType::Fat16, |b| put_u16(b, 17, 0), FsError::Corrupt),
            (FatType::Fat32, |b| put_u32(b, 44, 1), FsError::Corrupt),
            (FatType::Fat32, |b| put_u32(b, 44, 65528), FsError::Corrupt),
            (FatType::Fat32, |b| put_u16(b, 42, 1), FsError::Unsupported),
            (FatType::Fat32, |b| put_u16(b, 17, 16), FsError::Corrupt),
            // Mirroring off with an active FAT that does not exist.
            (FatType::Fat32, |b| put_u16(b, 40, 0x83), FsError::Corrupt),
        ];
        for (index, (kind, edit, error)) in cases.into_iter().enumerate() {
            let mut image = Image::new(kind);
            edit(image.boot());
            assert_eq!(
                FatFileSystem::mount(image.disk).err(),
                Some(error),
                "case {index}"
            );
        }

        let mut image = Image::new(FatType::Fat16);
        image.disk.block_size = 4096;
        assert_eq!(
            FatFileSystem::mount(image.disk).err(),
            Some(FsError::Unsupported)
        );
    }

    #[test]
    fn uses_the_active_fat_when_mirroring_is_off() {
        let mut image = Image::new(FatType::Fat32);
        image.add_file(2, b"DATA    BIN", None, &[10, 11], &pattern(700));
        // Break the first FAT, then make the second one the active copy.
        let first_fat = image.reserved as usize * SECTOR_SIZE;
        put_u32(&mut image.disk.bytes[first_fat..], 40, 0);
        put_u16(image.boot(), 40, 0x81);
        let mut fs = image.mount();
        assert_eq!(read_all(&mut fs, "data.bin"), pattern(700));
    }

    #[test]
    fn rejects_broken_cluster_chains() {
        // (value written over the link from cluster 11, expected error)
        let cases = [0, 1, 0xFFF7, 8200, 0xFFFF];
        for value in cases {
            let mut image = Image::new(FatType::Fat16);
            image.add_file(0, b"DATA    BIN", None, &[10, 11, 12], &pattern(1300));
            image.set_fat(11, value);
            let mut fs = image.mount();
            let node = fs.lookup(b"data.bin").unwrap();
            let mut buffer = [0u8; 1300];
            assert_eq!(
                fs.read(&node, 0, &mut buffer),
                Err(FsError::Corrupt),
                "{value:#x}"
            );
            assert_eq!(
                fs.read(&node, 1100, &mut buffer),
                Err(FsError::Corrupt),
                "{value:#x}"
            );
            // The first two clusters are still readable.
            assert_eq!(fs.read(&node, 0, &mut buffer[..1024]), Ok(1024));
        }
    }

    #[test]
    fn a_looping_directory_chain_is_bounded() {
        let mut image = Image::new(FatType::Fat12);
        image.add_dir(0, b"LOOP       ", None, &[30]);
        for _ in 0..14 {
            image.add_file(30, b"SAME    TXT", None, &[], b"");
        }
        image.set_fat(30, 30);
        let mut fs = image.mount();
        let dir = fs.lookup(b"loop").unwrap();
        let mut cursor = DirCursor::default();
        let mut entries = 0u32;
        let result = loop {
            match fs.read_dir(&dir, &mut cursor) {
                Ok(Some(_)) => entries += 1,
                other => break other,
            }
        };
        assert_eq!(result, Err(FsError::Corrupt));
        assert!(entries < 2031 * 16);
        // Looking up a missing name ends the same way.
        assert_eq!(fs.lookup(b"loop/missing"), Err(FsError::Corrupt));
    }

    #[test]
    fn rejects_entries_that_point_outside_the_volume() {
        let cases: [[u8; 32]; 4] = [
            short_entry(b"FAR     TXT", 0x20, 9000, 10),
            short_entry(b"NOCLUST TXT", 0x20, 0, 10),
            short_entry(b"ROOTISH    ", ATTR_DIRECTORY, 0, 0),
            short_entry(b"           ", 0x20, 0, 0),
        ];
        for raw in cases {
            let mut image = Image::new(FatType::Fat16);
            image.append(0, raw);
            let mut fs = image.mount();
            let root = fs.root();
            assert_eq!(
                fs.read_dir(&root, &mut DirCursor::default()),
                Err(FsError::Corrupt)
            );
        }
    }

    #[test]
    fn reports_wrong_node_kinds_and_missing_paths() {
        let mut image = Image::new(FatType::Fat12);
        image.add_file(0, b"FILE    TXT", None, &[5], b"x");
        let mut fs = image.mount();
        let file = fs.lookup(b"file.txt").unwrap();
        let root = fs.root();
        assert_eq!(fs.lookup(b"missing"), Err(FsError::NotFound));
        assert_eq!(fs.lookup(b"file.txt/inner"), Err(FsError::NotADirectory));
        assert_eq!(fs.read(&root, 0, &mut [0u8; 4]), Err(FsError::NotAFile));
        assert_eq!(
            fs.read_dir(&file, &mut DirCursor::default()),
            Err(FsError::NotADirectory)
        );
        let forged = Node {
            kind: NodeKind::Directory,
            size: 0,
            id: 1 << 40,
        };
        assert_eq!(
            fs.read_dir(&forged, &mut DirCursor::default()),
            Err(FsError::Corrupt)
        );
    }
}
