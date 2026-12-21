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
//! The reader allocates nothing.
//!
//! Mounting never writes. Changes are possible only between
//! [`FatFileSystem::begin_writes`] and [`FatFileSystem::end_writes`], which
//! follow `docs/architecture/storage-write-safety.md`: the volume is marked
//! dirty (and flushed) before the first change and clean only after every
//! change is flushed, every FAT copy gets the same update, and FAT32 FSInfo
//! hints are set to "unknown" because nothing here keeps them current.
//! [`FatFileSystem::replace_file`] writes new contents to a new chain and
//! makes them visible by rewriting one directory-entry sector, so a crash
//! leaves either the old or the new file, never a mix.
//! [`FatFileSystem::create_file`] commits a new file with the one sector
//! that holds its short entry, so a crash leaves it absent or complete.
//! [`FatFileSystem::delete_file`] commits by marking that entry deleted
//! before it frees anything, so a crash leaves the file intact or gone.

use core::num::NonZeroU32;

use super::block::BlockDevice;
use super::fs::{
    DirCursor, DirEntry, FileSystem, FsError, MAX_NAME_LEN, Node, NodeKind, split_path,
};

const SECTOR_SIZE: usize = 512;
const DIR_ENTRY_SIZE: usize = 32;
const ENTRIES_PER_SECTOR: u64 = (SECTOR_SIZE / DIR_ENTRY_SIZE) as u64;

const ATTR_READ_ONLY: u8 = 0x01;
const ATTR_HIDDEN: u8 = 0x02;
const ATTR_SYSTEM: u8 = 0x04;
const ATTR_VOLUME_ID: u8 = 0x08;
const ATTR_DIRECTORY: u8 = 0x10;
const ATTR_ARCHIVE: u8 = 0x20;
const ATTR_LONG_NAME: u8 = ATTR_READ_ONLY | ATTR_HIDDEN | ATTR_SYSTEM | ATTR_VOLUME_ID;

const ENTRY_END: u8 = 0x00;
/// The most slots a FAT directory may have.
const MAX_DIR_SLOTS: u64 = 65536;
/// 1980-01-01, the earliest date FAT can store.
const FIRST_DATE: u16 = 0x0021;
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

/// Volume-state bits in FAT entry 1: set when the volume was unmounted
/// cleanly, and set when no disk I/O error was seen.
const FAT16_CLEAN: u32 = 0x8000;
const FAT16_NO_IO_ERROR: u32 = 0x4000;
const FAT32_CLEAN: u32 = 0x0800_0000;
const FAT32_NO_IO_ERROR: u32 = 0x0400_0000;

/// FAT32 FSInfo signatures and hint offsets.
const FSINFO_LEAD: u32 = 0x4161_5252;
const FSINFO_STRUCT: u32 = 0x6141_7272;
const FSINFO_TRAIL: u32 = 0xAA55_0000;
const FSINFO_FREE_COUNT: usize = 488;
const FSINFO_NEXT_FREE: usize = 492;
const FSINFO_UNKNOWN: u32 = u32::MAX;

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
    /// First sector of the first FAT copy, the size of one copy in sectors,
    /// and the number of copies.
    fats_start: u64,
    fat_size: u64,
    fat_count: u64,
    /// False when FAT32 mirroring is off; writes are refused then.
    mirrored: bool,
    /// FAT32 FSInfo sector, when the boot sector names one inside the
    /// reserved region.
    fsinfo: Option<u64>,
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
    /// The cached FAT sector has changes that are not yet on the device.
    fat_cache_dirty: bool,
    /// Set by `begin_writes`; cleared by `end_writes` and by any failure
    /// after a change was issued.
    writable: bool,
}

/// Where a directory's entries live.
#[derive(Clone, Copy)]
enum DirLocation {
    /// The fixed FAT12/FAT16 root region.
    FixedRoot,
    Chain(u32),
}

/// Where a short directory entry is stored: its sector and byte offset.
/// Where the long-name entries before a short entry are stored, oldest
/// first. Only the last [`LFN_MAX_ENTRIES`] of a longer run are kept.
#[derive(Default)]
struct LongRun {
    places: [EntryPlace; LFN_MAX_ENTRIES],
    len: usize,
}

impl LongRun {
    fn push(&mut self, place: EntryPlace) {
        if self.len == LFN_MAX_ENTRIES {
            self.places.rotate_left(1);
            self.len -= 1;
        }
        self.places[self.len] = place;
        self.len += 1;
    }

    fn places(&self) -> &[EntryPlace] {
        &self.places[..self.len]
    }
}

struct SlotScan {
    /// The first slot of a run of reusable slots long enough for the new
    /// entries, if the directory has one.
    free: Option<u64>,
    /// Reusable slots at the very end of the directory, when `free` is
    /// `None`; new clusters continue this run.
    tail: u64,
    /// The last cluster of a chained directory.
    last_cluster: u32,
    /// Slots in the directory.
    slots: u64,
}

/// The directory entries a new file needs: its long-name entries (none
/// for a plain 8.3 name) in on-disk order, then its short entry.
struct NewEntries {
    raw: [[u8; DIR_ENTRY_SIZE]; LFN_MAX_ENTRIES + 1],
    len: usize,
}

impl NewEntries {
    fn as_slice(&self) -> &[[u8; DIR_ENTRY_SIZE]] {
        &self.raw[..self.len]
    }
}

/// A name that needs long-name entries, as UTF-16, and the 8.3 basis its
/// short alias is made from.
struct LongNewName {
    units: [u16; LFN_MAX_ENTRIES * LFN_UNITS_PER_ENTRY],
    len: usize,
    base: [u8; 8],
    base_len: usize,
    ext: [u8; 3],
}

/// What a new entry holds.
#[derive(Clone, Copy)]
enum NewContent<'a> {
    File(&'a [u8]),
    /// An empty directory whose `..` names `parent` (0 for the root).
    Directory {
        parent: u32,
    },
}

/// The highest numeric tail (`~999`) tried for a short alias.
const MAX_ALIAS_TAIL: u32 = 999;

/// Folders nested deeper than this are not walked by
/// [`FatFileSystem::recover`], which then refuses the volume.
const RECOVER_MAX_DEPTH: usize = 16;

/// What [`FatFileSystem::recover`] did.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct Recovery {
    /// False when the volume was already clean with matching FAT copies;
    /// nothing was written then.
    pub repaired: bool,
    /// Clusters that were marked in use but that no directory entry
    /// reaches (left by a change cut off part way), now free.
    pub freed_clusters: u32,
    /// FAT sectors where a mirror differed from the copy in use and was
    /// made to match it.
    pub fat_sectors_fixed: u32,
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
struct EntryPlace {
    lba: u64,
    offset: usize,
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
        let mut mirrored = true;
        let mut fsinfo = None;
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
                mirrored = false;
                fat_index = u64::from(flags & 0x0F);
                if fat_index >= fat_count {
                    return Err(FsError::Corrupt);
                }
            }
            root_cluster = le_u32(&boot, 44);
            if !valid_cluster(root_cluster, cluster_count) {
                return Err(FsError::Corrupt);
            }
            // 0 and 0xFFFF mean "no FSInfo". Anything outside the reserved
            // region is ignored so a bad value can never aim a write at the
            // FAT or the data.
            let sector = u64::from(le_u16(&boot, 48));
            if sector != 0 && sector < reserved {
                fsinfo = Some(sector);
            }
        } else if root_entries == 0 {
            return Err(FsError::Corrupt);
        }

        Ok(Self {
            device,
            fat_type,
            sectors_per_cluster,
            fat_start: reserved + fat_index * fat_size,
            fats_start: reserved,
            fat_size,
            fat_count,
            mirrored,
            fsinfo,
            root_dir_start,
            root_entries,
            data_start,
            cluster_count,
            root_cluster,
            fat_cache: [0; SECTOR_SIZE],
            fat_cache_lba: None,
            fat_cache_dirty: false,
            writable: false,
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

    /// Make `lba` (a sector of the FAT in use) the cached FAT sector,
    /// writing back any change to the sector cached before it.
    fn load_fat_sector(&mut self, lba: u64) -> Result<(), FsError> {
        if self.fat_cache_lba != Some(lba) {
            self.write_back_fat()?;
            self.fat_cache_lba = None;
            self.device.read_blocks(lba, 1, &mut self.fat_cache)?;
            self.fat_cache_lba = Some(lba);
        }
        Ok(())
    }

    fn fat_byte(&mut self, offset: u64) -> Result<u8, FsError> {
        self.load_fat_sector(self.fat_start + offset / SECTOR_SIZE as u64)?;
        Ok(self.fat_cache[(offset % SECTOR_SIZE as u64) as usize])
    }

    /// The FAT entry of `cluster`, without the four reserved FAT32 bits.
    fn fat_entry(&mut self, cluster: u32) -> Result<u32, FsError> {
        let cluster64 = u64::from(cluster);
        Ok(match self.fat_type {
            FatType::Fat12 => {
                let offset = cluster64 + cluster64 / 2;
                let pair = u16::from_le_bytes([self.fat_byte(offset)?, self.fat_byte(offset + 1)?]);
                u32::from(if cluster & 1 == 1 {
                    pair >> 4
                } else {
                    pair & 0x0FFF
                })
            }
            FatType::Fat16 => {
                let offset = cluster64 * 2;
                u32::from(u16::from_le_bytes([
                    self.fat_byte(offset)?,
                    self.fat_byte(offset + 1)?,
                ]))
            }
            FatType::Fat32 => {
                let offset = cluster64 * 4;
                let mut bytes = [0u8; 4];
                for (index, byte) in bytes.iter_mut().enumerate() {
                    *byte = self.fat_byte(offset + index as u64)?;
                }
                u32::from_le_bytes(bytes) & 0x0FFF_FFFF
            }
        })
    }

    /// The cluster after `cluster` in its chain, or `None` at the end.
    fn next_cluster(&mut self, cluster: u32) -> Result<Option<u32>, FsError> {
        let end_marker = match self.fat_type {
            FatType::Fat12 => 0x0FF8,
            FatType::Fat16 => 0xFFF8,
            FatType::Fat32 => 0x0FFF_FFF8,
        };
        let value = self.fat_entry(cluster)?;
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

    /// Whether changes are allowed (between `begin_writes` and
    /// `end_writes`).
    pub const fn is_writable(&self) -> bool {
        self.writable
    }

    /// Prepare the volume for changes.
    ///
    /// Refuses, without writing anything, a FAT12 volume (it has no
    /// clean-shutdown bit), a FAT32 volume with mirroring off, a device that
    /// cannot flush, a volume not marked clean or marked with an I/O error,
    /// and a volume whose FAT copies differ. Otherwise sets the FAT32 FSInfo
    /// hints to "unknown", marks the volume dirty in every FAT copy and
    /// flushes, so a crash from here on leaves a volume that is mounted
    /// read-only until it is checked.
    ///
    /// Comparing the FAT copies reads each copy once, which is bounded by the
    /// FAT size the boot sector gives (already checked against the device).
    pub fn begin_writes(&mut self) -> Result<(), FsError> {
        if self.writable {
            return Ok(());
        }
        let Some((clean, no_io_error)) = self.state_bits() else {
            return Err(FsError::Unsupported);
        };
        if !self.mirrored {
            return Err(FsError::Unsupported);
        }
        // A flush with nothing pending changes nothing; it proves the device
        // can order writes before any is issued.
        self.device.flush()?;
        let state = self.fat_entry(1)?;
        if state & clean == 0 || state & no_io_error == 0 {
            return Err(FsError::NeedsCheck);
        }
        self.check_fat_copies_agree()?;

        self.writable = true;
        let result = self.mark_dirty(clean);
        if result.is_err() {
            self.poison();
        }
        result
    }

    /// Write back every change, flush, mark the volume clean in every FAT
    /// copy and flush again. Further changes need another `begin_writes`.
    pub fn end_writes(&mut self) -> Result<(), FsError> {
        if !self.writable {
            return Ok(());
        }
        let result = self.mark_clean();
        if result.is_err() {
            self.poison();
        }
        self.writable = false;
        result
    }

    /// Bring a FAT16 or FAT32 volume that a change left dirty (cut off by a
    /// crash or power cut) back to a clean state, without changing anything
    /// a reader can see.
    ///
    /// Under the write ordering in `docs/architecture/storage-write-safety.md`
    /// such a volume can only have leaked clusters (in use, but reached by
    /// no directory entry) and FAT mirrors that lag behind the copy in use.
    /// This walks every folder from the root with the copy in use, marking
    /// each cluster a file or folder reaches in `reachable` (a bitmap the
    /// caller lends, one bit per cluster); a cross-link, a broken or short
    /// chain, or folders nested deeper than 16 refuses the volume with
    /// nothing written. Then, one FAT sector at a time, it frees every
    /// cluster that is in use but not reached (bad-cluster marks stay),
    /// writes the result to every copy that differs, flushes, and only then
    /// marks the volume clean. A crash during recovery leaves the volume
    /// dirty, so it simply runs again; it never changes a reachable entry.
    ///
    /// A clean volume whose copies agree is left alone. A volume that
    /// recorded an I/O error stays `NeedsCheck`: that is not a cut-off
    /// change. FAT12 and FAT32 with mirroring off are `Unsupported`, as for
    /// writes, and so is a `reachable` buffer shorter than one bit per
    /// cluster.
    pub fn recover(&mut self, reachable: &mut [u8]) -> Result<Recovery, FsError> {
        if self.writable {
            return Err(FsError::Unsupported);
        }
        let Some((clean, no_io_error)) = self.state_bits() else {
            return Err(FsError::Unsupported);
        };
        if !self.mirrored {
            return Err(FsError::Unsupported);
        }
        self.device.flush()?;
        let state = self.fat_entry(1)?;
        if state & no_io_error == 0 {
            return Err(FsError::NeedsCheck);
        }
        if state & clean != 0 && self.fat_copies_agree()? {
            return Ok(Recovery::default());
        }
        let bytes = (self.cluster_count as usize + 2).div_ceil(8);
        let Some(reachable) = reachable.get_mut(..bytes) else {
            return Err(FsError::Unsupported);
        };
        reachable.fill(0);
        self.mark_reachable(reachable)?;

        self.writable = true;
        let result = self
            .rewrite_fats(reachable)
            .and_then(|recovery| self.mark_clean().map(|()| recovery));
        if result.is_err() {
            self.poison();
        }
        self.writable = false;
        result
    }

    /// Mark every cluster a file or folder reaches, walking folders from
    /// the root with an explicit stack.
    fn mark_reachable(&mut self, reachable: &mut [u8]) -> Result<(), FsError> {
        if self.fat_type == FatType::Fat32 {
            self.mark_chain(self.root_cluster, 1, reachable)?;
        }
        let mut stack = [(self.root(), DirCursor::default()); RECOVER_MAX_DEPTH];
        let mut depth = 1;
        while depth > 0 {
            let (dir, mut cursor) = stack[depth - 1];
            let Some((entry, _)) = self.next_entry(&dir, &mut cursor)? else {
                depth -= 1;
                continue;
            };
            stack[depth - 1].1 = cursor;
            let node = entry.node();
            let first = u32::try_from(node.id).map_err(|_| FsError::Corrupt)?;
            if node.kind == NodeKind::Directory {
                self.mark_chain(first, 1, reachable)?;
                if depth == RECOVER_MAX_DEPTH {
                    return Err(FsError::Unsupported);
                }
                stack[depth] = (node, DirCursor::default());
                depth += 1;
            } else if first != 0 {
                let needed = node.size.div_ceil(self.cluster_bytes());
                self.mark_chain(first, needed, reachable)?;
            } else if node.size != 0 {
                return Err(FsError::Corrupt);
            }
        }
        Ok(())
    }

    /// Mark the chain starting at `first`, which must have at least
    /// `needed` clusters and share none with a chain marked before.
    fn mark_chain(&mut self, first: u32, needed: u64, reachable: &mut [u8]) -> Result<(), FsError> {
        if !valid_cluster(first, self.cluster_count) {
            return Err(FsError::Corrupt);
        }
        let mut cluster = first;
        let mut length = 0u64;
        loop {
            let (byte, bit) = (cluster as usize / 8, 1u8 << (cluster % 8));
            if reachable[byte] & bit != 0 {
                return Err(FsError::Corrupt);
            }
            reachable[byte] |= bit;
            length += 1;
            if length > u64::from(self.cluster_count) {
                return Err(FsError::Corrupt);
            }
            match self.next_cluster(cluster)? {
                Some(next) => cluster = next,
                None => break,
            }
        }
        if length < needed {
            return Err(FsError::Corrupt);
        }
        Ok(())
    }

    /// Free unreached clusters in the copy in use and make every copy match
    /// it, a sector at a time, then flush. Entry 1 (the volume state) is
    /// copied as it is, still dirty.
    fn rewrite_fats(&mut self, reachable: &[u8]) -> Result<Recovery, FsError> {
        let (width, bad) = match self.fat_type {
            FatType::Fat12 => return Err(FsError::Unsupported),
            FatType::Fat16 => (2usize, 0xFFF7u32),
            FatType::Fat32 => (4, 0x0FFF_FFF7),
        };
        self.invalidate_fsinfo()?;
        self.write_back_fat()?;
        self.fat_cache_lba = None;
        let mut recovery = Recovery {
            repaired: true,
            ..Recovery::default()
        };
        let mut original = [0u8; SECTOR_SIZE];
        let mut other = [0u8; SECTOR_SIZE];
        let per_sector = (SECTOR_SIZE / width) as u64;
        for sector in 0..self.fat_size {
            let lba = self.fats_start + sector;
            self.device.read_blocks(lba, 1, &mut original)?;
            let mut desired = original;
            for slot in 0..per_sector {
                let cluster = sector * per_sector + slot;
                if cluster < 2 || cluster >= u64::from(self.cluster_count) + 2 {
                    continue;
                }
                let at = slot as usize * width;
                let value = if width == 2 {
                    u32::from(u16::from_le_bytes([desired[at], desired[at + 1]]))
                } else {
                    le_u32(&desired, at) & 0x0FFF_FFFF
                };
                let (byte, bit) = (cluster as usize / 8, 1u8 << (cluster % 8));
                if value == 0 || value == bad || reachable[byte] & bit != 0 {
                    continue;
                }
                if width == 2 {
                    desired[at..at + 2].fill(0);
                } else {
                    // The top four bits are reserved and keep their value.
                    let kept = le_u32(&desired, at) & 0xF000_0000;
                    desired[at..at + 4].copy_from_slice(&kept.to_le_bytes());
                }
                recovery.freed_clusters += 1;
            }
            let mut mirror_differed = false;
            for copy in 0..self.fat_count {
                let at = lba + copy * self.fat_size;
                if copy == 0 {
                    other = original;
                } else {
                    self.device.read_blocks(at, 1, &mut other)?;
                    mirror_differed |= other != original;
                }
                if other != desired {
                    self.device.write_blocks(at, 1, &desired)?;
                }
            }
            recovery.fat_sectors_fixed += u32::from(mirror_differed);
        }
        self.device.flush()?;
        Ok(recovery)
    }

    /// Allocate `count` free clusters, link them into one chain in every FAT
    /// copy and flush. Returns the first cluster.
    ///
    /// Nothing reaches the new chain until the caller commits it with a
    /// directory-entry write, so a crash in here only leaks clusters. The
    /// search is bounded by the cluster count and takes the lowest free
    /// clusters. When fewer than `count` are free, nothing is written.
    pub fn allocate_chain(&mut self, count: NonZeroU32) -> Result<u32, FsError> {
        self.require_writable()?;
        let count = count.get();
        let first = self.find_free(count)?.ok_or(FsError::NoSpace)?;
        let result = self.link_free_clusters(first, count);
        if result.is_err() {
            self.poison();
        }
        result.map(|()| first)
    }

    /// The lowest free cluster, if at least `count` clusters are free. The
    /// search is bounded by the cluster count.
    fn find_free(&mut self, count: u32) -> Result<Option<u32>, FsError> {
        let mut first = 0;
        let mut found = 0;
        for cluster in 2..self.cluster_count + 2 {
            if self.fat_entry(cluster)? == 0 {
                if found == 0 {
                    first = cluster;
                }
                found += 1;
                if found == count {
                    return Ok(Some(first));
                }
            }
        }
        Ok(None)
    }

    /// Free every cluster of the chain starting at `first` in every FAT copy
    /// and flush.
    ///
    /// The caller must already have made the chain unreachable (and flushed
    /// that), as the write-ordering rules require. The whole chain is walked
    /// first, bounded by the cluster count, so a broken or looping chain is
    /// refused before anything changes.
    pub fn free_chain(&mut self, first: u32) -> Result<(), FsError> {
        self.require_writable()?;
        self.chain_length(first)?;
        let result = self.unlink_chain(first);
        if result.is_err() {
            self.poison();
        }
        result
    }

    /// Replace the contents of the existing file at `path` with `data`.
    ///
    /// Follows the replace ordering in the write-safety design: the new
    /// contents go into newly allocated clusters (linked, written and
    /// flushed), the file's 32-byte directory entry is rewritten in a single
    /// sector write as the commit point (flushed), and only then is the old
    /// chain freed. A crash at any point leaves the file with its complete
    /// old or complete new contents; the only other damage is leaked
    /// clusters. The old chain is walked before anything is written, so a
    /// damaged file is refused unchanged. The modification time is left as
    /// it was, because the kernel has no wall clock yet.
    pub fn replace_file(&mut self, path: &[u8], data: &[u8]) -> Result<(), FsError> {
        self.require_writable()?;
        // FAT stores sizes in 32 bits.
        let size = u32::try_from(data.len()).map_err(|_| FsError::Unsupported)?;
        let (node, place) = self.find_entry_place(path)?;
        if node.kind != NodeKind::File {
            return Err(FsError::NotAFile);
        }
        // `entry_node` checked that a non-zero first cluster is in range.
        let old = node.id as u32;
        if old != 0 {
            self.chain_length(old)?;
        }

        let clusters = u64::from(size).div_ceil(self.cluster_bytes()) as u32;
        let new = match NonZeroU32::new(clusters) {
            Some(count) => self.allocate_chain(count)?,
            None => 0,
        };
        let result = self.commit_replacement(place, old, new, size, data);
        if result.is_err() {
            self.poison();
        }
        result
    }

    fn commit_replacement(
        &mut self,
        place: EntryPlace,
        old: u32,
        new: u32,
        size: u32,
        data: &[u8],
    ) -> Result<(), FsError> {
        if new != 0 {
            self.write_chain_data(new, data)?;
            self.device.flush()?;
        }
        self.rewrite_entry(place, old, new, size)?;
        self.device.flush()?;
        if old != 0 {
            self.unlink_chain(old)?;
        }
        Ok(())
    }

    /// Number of clusters in the chain starting at `first`, walking it to
    /// its end. A loop, a free or reserved link, or a cluster outside the
    /// volume is `Corrupt`.
    fn chain_length(&mut self, first: u32) -> Result<u32, FsError> {
        if !valid_cluster(first, self.cluster_count) {
            return Err(FsError::Corrupt);
        }
        let mut cluster = first;
        let mut length = 1u32;
        while let Some(next) = self.next_cluster(cluster)? {
            length += 1;
            if length > self.cluster_count {
                return Err(FsError::Corrupt);
            }
            cluster = next;
        }
        Ok(length)
    }

    /// Write `data` into the chain starting at `first`, which is long
    /// enough for it. The last sector is padded with zeros.
    fn write_chain_data(&mut self, first: u32, data: &[u8]) -> Result<(), FsError> {
        let per_cluster = self.sectors_per_cluster as usize;
        let mut cluster = first;
        let mut sector = [0u8; SECTOR_SIZE];
        for (index, chunk) in data.chunks(SECTOR_SIZE).enumerate() {
            if index > 0 && index.is_multiple_of(per_cluster) {
                cluster = self.next_cluster(cluster)?.ok_or(FsError::Corrupt)?;
            }
            sector.fill(0);
            sector[..chunk.len()].copy_from_slice(chunk);
            let lba = self.cluster_lba(cluster) + (index % per_cluster) as u64;
            self.device.write_blocks(lba, 1, &sector)?;
        }
        Ok(())
    }

    /// Point the short entry at `place` to a new chain and size, in one
    /// sector write. The entry must still name `expected` as its first
    /// cluster, so a directory that changed since the lookup is never
    /// overwritten.
    fn rewrite_entry(
        &mut self,
        place: EntryPlace,
        expected: u32,
        first: u32,
        size: u32,
    ) -> Result<(), FsError> {
        let mut sector = [0u8; SECTOR_SIZE];
        self.device.read_blocks(place.lba, 1, &mut sector)?;
        let raw = &mut sector[place.offset..place.offset + DIR_ENTRY_SIZE];
        if self.entry_cluster(raw) != expected {
            return Err(FsError::Corrupt);
        }
        if self.fat_type == FatType::Fat32 {
            raw[20..22].copy_from_slice(&((first >> 16) as u16).to_le_bytes());
        }
        raw[26..28].copy_from_slice(&(first as u16).to_le_bytes());
        raw[28..32].copy_from_slice(&size.to_le_bytes());
        raw[11] |= ATTR_ARCHIVE;
        self.device.write_blocks(place.lba, 1, &sector)?;
        Ok(())
    }

    /// The node at `path` and where its short entry is stored.
    fn find_entry_place(&mut self, path: &[u8]) -> Result<(Node, EntryPlace), FsError> {
        let (parent, name) = split_path(path)?;
        let dir = self.lookup(parent)?;
        if dir.kind != NodeKind::Directory {
            return Err(FsError::NotADirectory);
        }
        let mut cursor = DirCursor::default();
        while let Some((entry, place)) = self.next_entry(&dir, &mut cursor)? {
            if self.name_matches(entry.name(), name) {
                return Ok((entry.node(), place));
            }
        }
        Err(FsError::NotFound)
    }

    /// Create a new file at `path` holding `data`.
    ///
    /// A name that fits the 8.3 form (`NAME.EXT`, letters of one case per
    /// part) gets one short entry. Any other valid name gets long-name
    /// (VFAT) entries holding it as UTF-16, followed by a short alias made
    /// the usual way: uppercase, invalid characters as `_`, spaces and
    /// extra dots dropped, and a numeric tail (`MYNOTE~1.TXT`) that no
    /// other entry in the directory uses. Names with a trailing dot or a
    /// leading or trailing space are `InvalidPath`, because other systems
    /// strip them; so is a name that is not UTF-8. When `~1` to `~999`
    /// are all taken, the creation is refused with `NoSpace`.
    ///
    /// Follows the create ordering in the write-safety design: a directory
    /// without enough free slots in a row first gets zeroed clusters linked
    /// to its end, the data goes into newly allocated clusters (flushed),
    /// the long-name entries are written (flushed), and the one sector
    /// holding the short entry is the commit point (flushed). A crash
    /// leaves the file either absent or complete; the only other damage is
    /// leaked clusters, empty extra directory clusters, or long-name
    /// entries with no short entry, which no reader shows and the next
    /// creation reuses. Every check, including free space, happens before
    /// the first write.
    pub fn create_file(&mut self, path: &[u8], data: &[u8]) -> Result<(), FsError> {
        self.create_entry(path, Some(data))
    }

    /// Create a new, empty directory at `path`.
    ///
    /// Names follow the same rules as [`Self::create_file`], and so does
    /// the ordering: the directory's one cluster is written with its `.`
    /// and `..` entries and zeroed (flushed) before the sector holding its
    /// short entry commits it. A crash leaves the directory absent or
    /// complete and empty; the only other damage is a leaked cluster or
    /// the invisible leftovers `create_file` can leave.
    pub fn create_dir(&mut self, path: &[u8]) -> Result<(), FsError> {
        self.create_entry(path, None)
    }

    /// Create a file holding `data`, or a directory when `data` is `None`.
    fn create_entry(&mut self, path: &[u8], data: Option<&[u8]>) -> Result<(), FsError> {
        self.require_writable()?;
        let size = u32::try_from(data.map_or(0, <[u8]>::len)).map_err(|_| FsError::Unsupported)?;
        let (parent, name) = split_path(path)?;
        let dir = self.lookup(parent)?;
        let location = self.dir_location(&dir)?;
        let long = match encode_short_name(name) {
            Ok(_) => None,
            Err(FsError::Unsupported) => Some(encode_long_name(name)?),
            Err(error) => return Err(error),
        };
        let mut cursor = DirCursor::default();
        while let Some(entry) = self.read_dir(&dir, &mut cursor)? {
            if self.name_matches(entry.name(), name) {
                return Err(FsError::AlreadyExists);
            }
        }
        let (short, case) = match &long {
            None => encode_short_name(name)?,
            Some(long) => (self.short_alias(location, long)?, 0),
        };
        let need = long.as_ref().map_or(0, |long| long.entries()) as u64 + 1;
        let scan = self.scan_dir_slots(location, &short, need)?;

        let clusters = match data {
            Some(_) => u64::from(size).div_ceil(self.cluster_bytes()) as u32,
            None => 1,
        };
        // A new directory's `..` names its parent's first cluster, or 0 for
        // the root (FAT32 included).
        let parent_cluster = match location {
            DirLocation::Chain(cluster) if cluster != self.root_cluster => cluster,
            _ => 0,
        };
        let (start, extend) = match (scan.free, location) {
            (Some(start), _) => (start, None),
            (None, DirLocation::FixedRoot) => return Err(FsError::NoSpace),
            (None, DirLocation::Chain(_)) => {
                let per_cluster = self.cluster_bytes() / DIR_ENTRY_SIZE as u64;
                let count = (need - scan.tail).div_ceil(per_cluster);
                if scan.slots + count * per_cluster > MAX_DIR_SLOTS {
                    return Err(FsError::NoSpace);
                }
                let count = NonZeroU32::new(count as u32).ok_or(FsError::Corrupt)?;
                (scan.slots - scan.tail, Some((scan.last_cluster, count)))
            }
        };
        let needed = clusters + extend.map_or(0, |(_, count)| count.get());
        if needed != 0 && self.find_free(needed)?.is_none() {
            return Err(FsError::NoSpace);
        }

        let content = match data {
            Some(data) => NewContent::File(data),
            None => NewContent::Directory {
                parent: parent_cluster,
            },
        };
        let result = self.commit_creation(
            location,
            start,
            extend,
            long.as_ref(),
            &short,
            case,
            clusters,
            content,
        );
        if result.is_err() {
            self.poison();
        }
        result
    }

    #[allow(clippy::too_many_arguments)]
    fn commit_creation(
        &mut self,
        location: DirLocation,
        start: u64,
        extend: Option<(u32, NonZeroU32)>,
        long: Option<&LongNewName>,
        short: &[u8; 11],
        case: u8,
        clusters: u32,
        content: NewContent<'_>,
    ) -> Result<(), FsError> {
        if let Some((last, count)) = extend {
            self.extend_dir(last, count)?;
        }
        let first = match NonZeroU32::new(clusters) {
            Some(count) => {
                let first = self.allocate_chain(count)?;
                match content {
                    NewContent::File(data) => self.write_chain_data(first, data)?,
                    NewContent::Directory { parent } => self.write_new_dir(first, parent)?,
                }
                self.device.flush()?;
                first
            }
            None => 0,
        };
        let (attributes, size) = match content {
            NewContent::File(data) => (ATTR_ARCHIVE, data.len() as u32),
            NewContent::Directory { .. } => (ATTR_DIRECTORY, 0),
        };
        let entries = new_entries(long, short, case, attributes, first, size);
        self.write_dir_run(location, start, entries.as_slice())
    }

    /// Fill the one cluster of a new directory: `.` and `..` in its first
    /// sector, zeros everywhere else.
    fn write_new_dir(&mut self, cluster: u32, parent: u32) -> Result<(), FsError> {
        let lba = self.cluster_lba(cluster);
        let mut sector = [0u8; SECTOR_SIZE];
        for (index, (name, target)) in [(b".          ", cluster), (b"..         ", parent)]
            .into_iter()
            .enumerate()
        {
            let raw = &mut sector[index * DIR_ENTRY_SIZE..(index + 1) * DIR_ENTRY_SIZE];
            fill_short_entry(raw, name, 0, ATTR_DIRECTORY, target, 0);
        }
        self.device.write_blocks(lba, 1, &sector)?;
        sector.fill(0);
        for index in 1..u64::from(self.sectors_per_cluster) {
            self.device.write_blocks(lba + index, 1, &sector)?;
        }
        Ok(())
    }

    /// Write `entries` into consecutive slots of a directory from `start`.
    /// Every sector before the last is written and flushed first; the last
    /// sector, which holds the final (short) entry, is the commit point and
    /// is flushed too. Every slot must still be reusable.
    fn write_dir_run(
        &mut self,
        location: DirLocation,
        start: u64,
        entries: &[[u8; DIR_ENTRY_SIZE]],
    ) -> Result<(), FsError> {
        let mut cursor = DirCursor {
            position: start,
            hint: 0,
        };
        let mut sector = [0u8; SECTOR_SIZE];
        let mut done = 0;
        let mut past_end = false;
        while done < entries.len() {
            let lba = self
                .dir_sector(location, &mut cursor, &mut sector)?
                .ok_or(FsError::Corrupt)?;
            let first_slot = (cursor.position % ENTRIES_PER_SECTOR) as usize;
            let take = (ENTRIES_PER_SECTOR as usize - first_slot).min(entries.len() - done);
            for (index, entry) in entries[done..done + take].iter().enumerate() {
                let offset = (first_slot + index) * DIR_ENTRY_SIZE;
                let raw = &mut sector[offset..offset + DIR_ENTRY_SIZE];
                past_end |= raw[0] == ENTRY_END;
                let reusable =
                    past_end || raw[0] == ENTRY_DELETED || raw[11] & 0x3F == ATTR_LONG_NAME;
                if !reusable {
                    return Err(FsError::Corrupt);
                }
                raw.copy_from_slice(entry);
            }
            done += take;
            if done == entries.len() && done != take {
                // The long-name entries in earlier sectors reach the disk
                // before the commit sector.
                self.device.flush()?;
            }
            self.device.write_blocks(lba, 1, &sector)?;
            cursor.position += take as u64;
        }
        self.device.flush()?;
        Ok(())
    }

    /// Pick the short alias for a long name: its basis with the lowest
    /// numeric tail that no short entry in the directory uses.
    fn short_alias(
        &mut self,
        location: DirLocation,
        long: &LongNewName,
    ) -> Result<[u8; 11], FsError> {
        let mut used = [0u64; (MAX_ALIAS_TAIL as usize + 1).div_ceil(64)];
        let mut cursor = DirCursor::default();
        let mut sector = [0u8; SECTOR_SIZE];
        while cursor.position < MAX_DIR_SLOTS {
            let Some(_) = self.dir_sector(location, &mut cursor, &mut sector)? else {
                break;
            };
            let offset = (cursor.position % ENTRIES_PER_SECTOR) as usize * DIR_ENTRY_SIZE;
            let raw = &sector[offset..offset + DIR_ENTRY_SIZE];
            if raw[0] == ENTRY_END {
                break;
            }
            cursor.position += 1;
            let live_short = raw[0] != ENTRY_DELETED
                && raw[11] & 0x3F != ATTR_LONG_NAME
                && raw[11] & ATTR_VOLUME_ID == 0;
            if !live_short {
                continue;
            }
            let mut short = [0u8; 11];
            short.copy_from_slice(&raw[..11]);
            if let Some(tail) = alias_tail(long, &short) {
                used[tail as usize / 64] |= 1 << (tail % 64);
            }
        }
        (1..=MAX_ALIAS_TAIL)
            .find(|&tail| used[tail as usize / 64] & (1 << (tail % 64)) == 0)
            .map(|tail| alias(long, tail))
            .ok_or(FsError::NoSpace)
    }

    /// Delete the file at `path`.
    ///
    /// Follows the delete ordering in the write-safety design: the short
    /// entry is marked deleted first (the commit point, together with any
    /// of its long-name entries in the same sector), then its other
    /// long-name entries, with a flush; only then is the chain freed. A
    /// crash leaves the file intact or gone; the only other damage is
    /// leaked clusters or leftover long-name entries, which are invisible
    /// before a deleted entry. The chain is walked before anything is
    /// written, so a damaged file is refused unchanged. Directories are
    /// refused with `NotAFile`.
    pub fn delete_file(&mut self, path: &[u8]) -> Result<(), FsError> {
        self.delete_entry(path, NodeKind::File)
    }

    /// Delete the empty directory at `path`.
    ///
    /// Uses the same ordering as [`Self::delete_file`]: the short entry is
    /// marked deleted first (the commit point), then its other long-name
    /// entries, and only then is the directory's chain freed. A directory
    /// that still shows any entry other than `.` and `..` is refused with
    /// `NotEmpty`, files are refused with `NotADirectory`, and the root
    /// cannot be named. Its whole chain is walked before anything is
    /// written, so a damaged directory is refused unchanged.
    pub fn delete_dir(&mut self, path: &[u8]) -> Result<(), FsError> {
        self.delete_entry(path, NodeKind::Directory)
    }

    fn delete_entry(&mut self, path: &[u8], kind: NodeKind) -> Result<(), FsError> {
        self.require_writable()?;
        let (node, place) = self.find_entry_place(path)?;
        if node.kind != kind {
            return Err(match kind {
                NodeKind::Directory => FsError::NotADirectory,
                // FAT has no symbolic links; only files reach here.
                NodeKind::File | NodeKind::Symlink => FsError::NotAFile,
            });
        }
        // `entry_node` checked that a non-zero first cluster is in range,
        // and that a directory has one.
        let first = node.id as u32;
        if kind == NodeKind::Directory {
            let mut cursor = DirCursor::default();
            if self.next_entry(&node, &mut cursor)?.is_some() {
                return Err(FsError::NotEmpty);
            }
        }
        if first != 0 {
            self.chain_length(first)?;
        }
        let (parent, _) = split_path(path)?;
        let dir = self.lookup(parent)?;
        let location = self.dir_location(&dir)?;
        let long_run = self.long_name_run(location, place)?;

        let result = self.commit_deletion(place, &long_run, first);
        if result.is_err() {
            self.poison();
        }
        result
    }

    fn commit_deletion(
        &mut self,
        place: EntryPlace,
        long_run: &LongRun,
        first: u32,
    ) -> Result<(), FsError> {
        let mut sector = [0u8; SECTOR_SIZE];
        self.device.read_blocks(place.lba, 1, &mut sector)?;
        let raw = &sector[place.offset..place.offset + DIR_ENTRY_SIZE];
        if raw[0] == ENTRY_DELETED || raw[0] == ENTRY_END || self.entry_cluster(raw) != first {
            return Err(FsError::Corrupt);
        }
        sector[place.offset] = ENTRY_DELETED;
        for entry in long_run.places() {
            if entry.lba == place.lba {
                sector[entry.offset] = ENTRY_DELETED;
            }
        }
        self.device.write_blocks(place.lba, 1, &sector)?;
        self.device.flush()?;

        // Long-name entries in earlier sectors: a run is at most 20 slots,
        // so it touches at most two other sectors.
        let mut done = place.lba;
        for entry in long_run.places() {
            if entry.lba == done || entry.lba == place.lba {
                continue;
            }
            self.device.read_blocks(entry.lba, 1, &mut sector)?;
            for other in long_run.places() {
                if other.lba == entry.lba {
                    sector[other.offset] = ENTRY_DELETED;
                }
            }
            self.device.write_blocks(entry.lba, 1, &sector)?;
            done = entry.lba;
        }
        if done != place.lba {
            self.device.flush()?;
        }
        if first != 0 {
            self.unlink_chain(first)?;
        }
        Ok(())
    }

    /// The live long-name entries directly before the short entry at
    /// `target`, at most [`LFN_MAX_ENTRIES`] of them.
    fn long_name_run(
        &mut self,
        location: DirLocation,
        target: EntryPlace,
    ) -> Result<LongRun, FsError> {
        let mut cursor = DirCursor::default();
        let mut sector = [0u8; SECTOR_SIZE];
        let mut run = LongRun::default();
        while cursor.position < MAX_DIR_SLOTS {
            let Some(lba) = self.dir_sector(location, &mut cursor, &mut sector)? else {
                break;
            };
            let offset = (cursor.position % ENTRIES_PER_SECTOR) as usize * DIR_ENTRY_SIZE;
            let raw = &sector[offset..offset + DIR_ENTRY_SIZE];
            let place = EntryPlace { lba, offset };
            if place == target {
                return Ok(run);
            }
            if raw[0] == ENTRY_END {
                break;
            }
            cursor.position += 1;
            if raw[0] != ENTRY_DELETED && raw[11] & 0x3F == ATTR_LONG_NAME {
                run.push(place);
            } else {
                run.len = 0;
            }
        }
        Err(FsError::Corrupt)
    }

    /// Add `count` zeroed clusters to the end of the directory chain whose
    /// last cluster is `last`. The clusters are zeroed and flushed before
    /// they are linked, so the directory never shows stale data.
    fn extend_dir(&mut self, last: u32, count: NonZeroU32) -> Result<(), FsError> {
        let first = self.allocate_chain(count)?;
        let zero = [0u8; SECTOR_SIZE];
        let mut cluster = first;
        for index in 0..count.get() {
            if index != 0 {
                cluster = self.next_cluster(cluster)?.ok_or(FsError::Corrupt)?;
            }
            let lba = self.cluster_lba(cluster);
            for sector in 0..u64::from(self.sectors_per_cluster) {
                self.device.write_blocks(lba + sector, 1, &zero)?;
            }
        }
        self.device.flush()?;
        self.set_fat_entry(last, first)?;
        self.write_back_fat()?;
        self.device.flush()?;
        Ok(())
    }

    /// Walk the slots of a directory: refuse `short` if a live entry
    /// already uses it, and find the first run of `need` slots in a row
    /// that new entries can take. Deleted slots and everything from the
    /// end marker on are reusable. A deleted slot right after a live
    /// long-name entry is not, so an orphan long name can never attach to
    /// a new entry; an orphan run just before the end marker is reused
    /// from its first slot. When no run is long enough, the reusable slots
    /// at the end of the directory are counted so new clusters can extend
    /// them.
    fn scan_dir_slots(
        &mut self,
        location: DirLocation,
        short: &[u8; 11],
        need: u64,
    ) -> Result<SlotScan, FsError> {
        let mut cursor = DirCursor::default();
        let mut sector = [0u8; SECTOR_SIZE];
        let mut free = None;
        // The current run of reusable slots, and of live long-name entries.
        let mut run: Option<(u64, u64)> = None;
        let mut long_run: Option<(u64, u64)> = None;
        let mut past_end = false;
        while cursor.position < MAX_DIR_SLOTS {
            if past_end && free.is_some() {
                break;
            }
            let position = cursor.position;
            let Some(_) = self.dir_sector(location, &mut cursor, &mut sector)? else {
                break;
            };
            let offset = (position % ENTRIES_PER_SECTOR) as usize * DIR_ENTRY_SIZE;
            let raw = &sector[offset..offset + DIR_ENTRY_SIZE];
            cursor.position += 1;
            let reusable = if past_end {
                true
            } else if raw[0] == ENTRY_END {
                past_end = true;
                if long_run.is_some() {
                    run = long_run.take();
                }
                true
            } else if raw[0] == ENTRY_DELETED {
                long_run.take().is_none()
            } else if raw[11] & 0x3F == ATTR_LONG_NAME {
                long_run = Some(long_run.map_or((position, 1), |(at, len)| (at, len + 1)));
                false
            } else {
                if raw[11] & ATTR_VOLUME_ID == 0 && raw[..11] == short[..] {
                    return Err(FsError::AlreadyExists);
                }
                long_run = None;
                false
            };
            if !reusable {
                run = None;
                continue;
            }
            let (at, len) = run.map_or((position, 1), |(at, len)| (at, len + 1));
            run = Some((at, len));
            if len >= need {
                free = free.or(Some(at));
            }
        }
        Ok(SlotScan {
            free,
            tail: if free.is_none() {
                run.map_or(0, |(_, len)| len)
            } else {
                0
            },
            last_cluster: cursor.hint as u32,
            slots: cursor.position,
        })
    }

    /// The clean and no-I/O-error bits of FAT entry 1, for the FAT types
    /// that have them.
    const fn state_bits(&self) -> Option<(u32, u32)> {
        match self.fat_type {
            FatType::Fat12 => None,
            FatType::Fat16 => Some((FAT16_CLEAN, FAT16_NO_IO_ERROR)),
            FatType::Fat32 => Some((FAT32_CLEAN, FAT32_NO_IO_ERROR)),
        }
    }

    const fn end_of_chain(&self) -> u32 {
        match self.fat_type {
            FatType::Fat12 => 0x0FFF,
            FatType::Fat16 => 0xFFFF,
            FatType::Fat32 => 0x0FFF_FFFF,
        }
    }

    fn require_writable(&self) -> Result<(), FsError> {
        if self.writable {
            Ok(())
        } else {
            Err(FsError::ReadOnly)
        }
    }

    /// Stop all further changes after a failed write and drop the cached FAT
    /// sector, which may hold changes that never reached the device.
    fn poison(&mut self) {
        self.writable = false;
        self.fat_cache_dirty = false;
        self.fat_cache_lba = None;
    }

    fn check_fat_copies_agree(&mut self) -> Result<(), FsError> {
        if self.fat_copies_agree()? {
            Ok(())
        } else {
            Err(FsError::NeedsCheck)
        }
    }

    fn fat_copies_agree(&mut self) -> Result<bool, FsError> {
        let mut other = [0u8; SECTOR_SIZE];
        for sector in 0..self.fat_size {
            let lba = self.fats_start + sector;
            self.load_fat_sector(lba)?;
            for copy in 1..self.fat_count {
                self.device
                    .read_blocks(lba + copy * self.fat_size, 1, &mut other)?;
                if other != self.fat_cache {
                    return Ok(false);
                }
            }
        }
        Ok(true)
    }

    fn mark_dirty(&mut self, clean: u32) -> Result<(), FsError> {
        self.invalidate_fsinfo()?;
        let state = self.fat_entry(1)?;
        self.set_fat_entry(1, state & !clean)?;
        self.write_back_fat()?;
        self.device.flush()?;
        Ok(())
    }

    fn mark_clean(&mut self) -> Result<(), FsError> {
        let Some((clean, _)) = self.state_bits() else {
            return Err(FsError::Unsupported);
        };
        self.write_back_fat()?;
        self.device.flush()?;
        let state = self.fat_entry(1)?;
        self.set_fat_entry(1, state | clean)?;
        self.write_back_fat()?;
        self.device.flush()?;
        Ok(())
    }

    /// Set the FSInfo free count and next-free hint to "unknown". A sector
    /// without all three FSInfo signatures is not FSInfo and is left alone.
    fn invalidate_fsinfo(&mut self) -> Result<(), FsError> {
        let Some(lba) = self.fsinfo else {
            return Ok(());
        };
        let mut sector = [0u8; SECTOR_SIZE];
        self.device.read_blocks(lba, 1, &mut sector)?;
        if le_u32(&sector, 0) != FSINFO_LEAD
            || le_u32(&sector, 484) != FSINFO_STRUCT
            || le_u32(&sector, 508) != FSINFO_TRAIL
        {
            return Ok(());
        }
        if le_u32(&sector, FSINFO_FREE_COUNT) == FSINFO_UNKNOWN
            && le_u32(&sector, FSINFO_NEXT_FREE) == FSINFO_UNKNOWN
        {
            return Ok(());
        }
        sector[FSINFO_FREE_COUNT..FSINFO_NEXT_FREE + 4].fill(0xFF);
        self.device.write_blocks(lba, 1, &sector)?;
        Ok(())
    }

    /// Link the `count` lowest free clusters from `first` on into a chain.
    /// `allocate_chain` has already checked that enough are free.
    fn link_free_clusters(&mut self, first: u32, count: u32) -> Result<(), FsError> {
        let mut previous = first;
        let mut linked = 1;
        let mut cluster = first;
        while linked < count {
            cluster += 1;
            if self.fat_entry(cluster)? == 0 {
                self.set_fat_entry(previous, cluster)?;
                previous = cluster;
                linked += 1;
            }
        }
        self.set_fat_entry(previous, self.end_of_chain())?;
        self.write_back_fat()?;
        self.device.flush()?;
        Ok(())
    }

    /// Free a chain `free_chain` has already walked to its end.
    fn unlink_chain(&mut self, first: u32) -> Result<(), FsError> {
        let mut cluster = first;
        loop {
            let next = self.next_cluster(cluster)?;
            self.set_fat_entry(cluster, 0)?;
            match next {
                Some(next) => cluster = next,
                None => break,
            }
        }
        self.write_back_fat()?;
        self.device.flush()?;
        Ok(())
    }

    /// Change the FAT entry of `cluster` in the cached sector. FAT16 and
    /// FAT32 entries never straddle a sector; FAT12 is never written.
    fn set_fat_entry(&mut self, cluster: u32, value: u32) -> Result<(), FsError> {
        self.require_writable()?;
        let width = match self.fat_type {
            FatType::Fat12 => return Err(FsError::Unsupported),
            FatType::Fat16 => 2,
            FatType::Fat32 => 4,
        };
        // Entry 1 holds the volume state; every other entry must be a
        // cluster of this volume.
        if cluster != 1 && !valid_cluster(cluster, self.cluster_count) {
            return Err(FsError::Corrupt);
        }
        let offset = u64::from(cluster) * width;
        self.load_fat_sector(self.fat_start + offset / SECTOR_SIZE as u64)?;
        let at = (offset % SECTOR_SIZE as u64) as usize;
        if self.fat_type == FatType::Fat16 {
            self.fat_cache[at..at + 2].copy_from_slice(&(value as u16).to_le_bytes());
        } else {
            // The top four bits are reserved and keep their value.
            let kept = le_u32(&self.fat_cache, at) & 0xF000_0000;
            let entry = kept | (value & 0x0FFF_FFFF);
            self.fat_cache[at..at + 4].copy_from_slice(&entry.to_le_bytes());
        }
        self.fat_cache_dirty = true;
        Ok(())
    }

    /// Write the cached FAT sector, if it changed, to the same place in
    /// every FAT copy: the copy in use first, then the mirrors. Writes need
    /// mirroring on, so the copy in use is the first one and all copies hold
    /// the same bytes (checked by `begin_writes`).
    fn write_back_fat(&mut self) -> Result<(), FsError> {
        let Some(lba) = self.fat_cache_lba else {
            return Ok(());
        };
        if !self.fat_cache_dirty {
            return Ok(());
        }
        let sector = lba - self.fats_start;
        for copy in 0..self.fat_count {
            self.device.write_blocks(
                self.fats_start + copy * self.fat_size + sector,
                1,
                &self.fat_cache,
            )?;
        }
        self.fat_cache_dirty = false;
        Ok(())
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

    /// Read the sector holding directory slot `cursor.position` and return
    /// its address, or `None` past the end of the directory. `cursor.hint`
    /// caches the cluster of the slot.
    fn dir_sector(
        &mut self,
        location: DirLocation,
        cursor: &mut DirCursor,
        sector: &mut [u8; SECTOR_SIZE],
    ) -> Result<Option<u64>, FsError> {
        let slot = cursor.position;
        let lba = match location {
            DirLocation::FixedRoot => {
                if slot >= u64::from(self.root_entries) {
                    return Ok(None);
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
                        None => return Ok(None),
                    }
                } else if cursor.hint != 0 {
                    cursor.hint as u32
                } else {
                    match self.skip_to(first, index)? {
                        Some(cluster) => cluster,
                        None => return Ok(None),
                    }
                };
                cursor.hint = u64::from(cluster);
                let within = (slot % per_cluster) / ENTRIES_PER_SECTOR;
                self.cluster_lba(cluster) + within
            }
        };
        self.device.read_blocks(lba, 1, sector)?;
        Ok(Some(lba))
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

    fn entry_cluster(&self, raw: &[u8]) -> u32 {
        let mut cluster = u32::from(le_u16(raw, 26));
        if self.fat_type == FatType::Fat32 {
            cluster |= u32::from(le_u16(raw, 20)) << 16;
        }
        cluster
    }

    fn entry_node(&self, raw: &[u8]) -> Result<Node, FsError> {
        let cluster = self.entry_cluster(raw);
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
        Ok(self.next_entry(dir, cursor)?.map(|(entry, _)| entry))
    }

    fn read(&mut self, file: &Node, offset: u64, buffer: &mut [u8]) -> Result<usize, FsError> {
        self.read_file(file, offset, buffer)
    }

    /// FAT names are case-insensitive (ASCII letters only, as here).
    fn name_matches(&self, stored: &[u8], wanted: &[u8]) -> bool {
        stored.eq_ignore_ascii_case(wanted)
    }
}

impl<D: BlockDevice> FatFileSystem<D> {
    /// The next visible entry of `dir` and where its short entry is stored.
    fn next_entry(
        &mut self,
        dir: &Node,
        cursor: &mut DirCursor,
    ) -> Result<Option<(DirEntry, EntryPlace)>, FsError> {
        let location = self.dir_location(dir)?;
        let mut sector = [0u8; SECTOR_SIZE];
        let mut long_name = LongName::new();
        loop {
            let Some(lba) = self.dir_sector(location, cursor, &mut sector)? else {
                return Ok(None);
            };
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
            let entry = DirEntry::new(node, &name[..len]).ok_or(FsError::Corrupt)?;
            return Ok(Some((entry, EntryPlace { lba, offset: start })));
        }
    }

    fn read_file(&mut self, file: &Node, offset: u64, buffer: &mut [u8]) -> Result<usize, FsError> {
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
}

const fn valid_cluster(cluster: u32, cluster_count: u32) -> bool {
    // Clusters 0 and 1 are reserved; data clusters are 2..cluster_count+2.
    cluster >= 2 && (cluster as u64) < cluster_count as u64 + 2
}
/// Encode `name` as an 8.3 short name and its lowercase flags. Characters
/// that no FAT name may hold are `InvalidPath`; a valid name that needs
/// long-name entries (too long, several dots, a leading dot, spaces, mixed
/// case, non-ASCII) is `Unsupported`.
fn encode_short_name(name: &[u8]) -> Result<([u8; 11], u8), FsError> {
    if name
        .iter()
        .any(|&byte| byte < 0x20 || b"\"*/:<>?\\|\x7f".contains(&byte))
    {
        return Err(FsError::InvalidPath);
    }
    let (base, ext) = match name.iter().position(|&byte| byte == b'.') {
        Some(dot) => (&name[..dot], &name[dot + 1..]),
        None => (name, &name[name.len()..]),
    };
    let has_dot = base.len() != name.len();
    if has_dot && ext.is_empty() {
        return Err(FsError::InvalidPath);
    }
    if base.is_empty() || base.len() > 8 || ext.len() > 3 || ext.contains(&b'.') {
        return Err(FsError::Unsupported);
    }
    let allowed = |byte: u8| byte.is_ascii_alphanumeric() || b"!#$%&'()-@^_`{}~".contains(&byte);
    let mut short = [b' '; 11];
    let mut case = 0;
    let (base_field, ext_field) = short.split_at_mut(8);
    for (part, field, flag) in [
        (base, base_field, CASE_LOWER_BASE),
        (ext, ext_field, CASE_LOWER_EXT),
    ] {
        if !part.iter().all(|&byte| allowed(byte)) {
            return Err(FsError::Unsupported);
        }
        let lower = part.iter().any(u8::is_ascii_lowercase);
        if lower && part.iter().any(u8::is_ascii_uppercase) {
            return Err(FsError::Unsupported);
        }
        if lower {
            case |= flag;
        }
        for (slot, &byte) in field.iter_mut().zip(part) {
            *slot = byte.to_ascii_uppercase();
        }
    }
    Ok((short, case))
}

/// Checksum of an 8.3 name, stored in each of its long-name entries.
fn short_checksum(short: &[u8; 11]) -> u8 {
    short
        .iter()
        .fold(0u8, |sum, &byte| sum.rotate_right(1).wrapping_add(byte))
}

/// Check a name that needs long-name entries and encode it as UTF-16, with
/// the 8.3 basis of its short alias. Names that are not UTF-8, or that
/// start or end with a space or end with a dot, are `InvalidPath`.
fn encode_long_name(name: &[u8]) -> Result<LongNewName, FsError> {
    let text = core::str::from_utf8(name).map_err(|_| FsError::InvalidPath)?;
    if text.starts_with(' ') || text.ends_with(' ') || text.ends_with('.') {
        return Err(FsError::InvalidPath);
    }
    if text
        .chars()
        .any(|ch| (ch as u32) < 0x20 || "\"*/:<>?\\|\x7f".contains(ch))
    {
        return Err(FsError::InvalidPath);
    }
    let mut long = LongNewName {
        units: [0; LFN_MAX_ENTRIES * LFN_UNITS_PER_ENTRY],
        len: 0,
        base: [b' '; 8],
        base_len: 0,
        ext: [b' '; 3],
    };
    for unit in text.encode_utf16() {
        if long.len == MAX_NAME_LEN {
            return Err(FsError::InvalidPath);
        }
        long.units[long.len] = unit;
        long.len += 1;
    }

    // The basis: spaces and leading dots dropped, the base taken up to the
    // last dot, other dots dropped, and characters a short name cannot
    // hold replaced with `_`.
    let text = text.trim_start_matches(['.', ' ']);
    let (base, ext) = match text.rfind('.') {
        Some(dot) => (&text[..dot], &text[dot + 1..]),
        None => (text, ""),
    };
    let short_char = |ch: char| match ch {
        'a'..='z' | 'A'..='Z' | '0'..='9' => ch.to_ascii_uppercase() as u8,
        '!' | '#' | '$' | '%' | '&' | '\'' | '(' | ')' | '-' | '@' | '^' | '_' | '`' | '{'
        | '}' | '~' => ch as u8,
        _ => b'_',
    };
    for ch in base.chars().filter(|&ch| ch != ' ' && ch != '.').take(8) {
        long.base[long.base_len] = short_char(ch);
        long.base_len += 1;
    }
    for (slot, ch) in long.ext.iter_mut().zip(ext.chars().filter(|&ch| ch != ' ')) {
        *slot = short_char(ch);
    }
    if long.base_len == 0 {
        return Err(FsError::InvalidPath);
    }
    Ok(long)
}

impl LongNewName {
    /// Long-name entries the name needs.
    fn entries(&self) -> usize {
        self.len.div_ceil(LFN_UNITS_PER_ENTRY)
    }
}

/// The short alias `BASIS~N.EXT` for a long name: as much of the basis as
/// fits in front of the tail.
fn alias(long: &LongNewName, tail: u32) -> [u8; 11] {
    let mut digits = [0u8; 4];
    let mut count = 0;
    let mut value = tail;
    loop {
        digits[count] = b'0' + (value % 10) as u8;
        count += 1;
        value /= 10;
        if value == 0 {
            break;
        }
    }
    let keep = long.base_len.min(8 - 1 - count);
    let mut short = [b' '; 11];
    short[..keep].copy_from_slice(&long.base[..keep]);
    short[keep] = b'~';
    for index in 0..count {
        short[keep + 1 + index] = digits[count - 1 - index];
    }
    short[8..].copy_from_slice(&long.ext);
    short
}

/// The numeric tail of `short` when it is an alias of `long`'s basis.
fn alias_tail(long: &LongNewName, short: &[u8; 11]) -> Option<u32> {
    if short[8..] != long.ext {
        return None;
    }
    let base_end = short[..8].iter().rposition(|&byte| byte != b' ')? + 1;
    let tilde = short[..base_end].iter().rposition(|&byte| byte == b'~')?;
    let digits = &short[tilde + 1..base_end];
    if digits.is_empty() || digits[0] == b'0' || !digits.iter().all(u8::is_ascii_digit) {
        return None;
    }
    let tail = digits
        .iter()
        .fold(0u32, |value, &digit| value * 10 + u32::from(digit - b'0'));
    (tail <= MAX_ALIAS_TAIL && alias(long, tail) == *short).then_some(tail)
}

/// Build the entries for a new file: long-name entries (last part first)
/// when `long` is given, then the short entry.
fn new_entries(
    long: Option<&LongNewName>,
    short: &[u8; 11],
    case: u8,
    attributes: u8,
    first: u32,
    size: u32,
) -> NewEntries {
    let mut entries = NewEntries {
        raw: [[0; DIR_ENTRY_SIZE]; LFN_MAX_ENTRIES + 1],
        len: 0,
    };
    if let Some(long) = long {
        let parts = long.entries();
        let checksum = short_checksum(short);
        let offsets = [1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30];
        for part in (0..parts).rev() {
            let raw = &mut entries.raw[entries.len];
            raw[0] = (part + 1) as u8 | if part + 1 == parts { LFN_LAST } else { 0 };
            raw[11] = ATTR_LONG_NAME;
            raw[13] = checksum;
            for (slot, offset) in offsets.into_iter().enumerate() {
                let index = part * LFN_UNITS_PER_ENTRY + slot;
                // A 0 ends a name that does not fill its last entry; the
                // rest is padded with 0xFFFF.
                let unit = match index.cmp(&long.len) {
                    core::cmp::Ordering::Less => long.units[index],
                    core::cmp::Ordering::Equal => 0,
                    core::cmp::Ordering::Greater => 0xFFFF,
                };
                raw[offset..offset + 2].copy_from_slice(&unit.to_le_bytes());
            }
            entries.len += 1;
        }
    }
    fill_short_entry(
        &mut entries.raw[entries.len],
        short,
        case,
        attributes,
        first,
        size,
    );
    entries.len += 1;
    entries
}

/// Fill a zeroed 32-byte short entry.
fn fill_short_entry(
    raw: &mut [u8],
    short: &[u8; 11],
    case: u8,
    attributes: u8,
    first: u32,
    size: u32,
) {
    raw[..11].copy_from_slice(short);
    raw[11] = attributes;
    raw[12] = case;
    // No wall clock yet: 1980-01-01, the earliest FAT date.
    for date in [16, 18, 24] {
        raw[date..date + 2].copy_from_slice(&FIRST_DATE.to_le_bytes());
    }
    raw[20..22].copy_from_slice(&((first >> 16) as u16).to_le_bytes());
    raw[26..28].copy_from_slice(&(first as u16).to_le_bytes());
    raw[28..32].copy_from_slice(&size.to_le_bytes());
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

        fn layout(&self) -> Layout {
            Layout {
                kind: self.kind,
                reserved: self.reserved,
                fat_size: self.fat_size,
            }
        }

        /// Put a valid FSInfo sector at sector 1 with real-looking hints.
        fn add_fsinfo(&mut self) {
            put_u16(self.boot(), 48, 1);
            let sector = &mut self.disk.bytes[SECTOR_SIZE..2 * SECTOR_SIZE];
            put_u32(sector, 0, FSINFO_LEAD);
            put_u32(sector, 484, FSINFO_STRUCT);
            put_u32(sector, FSINFO_FREE_COUNT, 1234);
            put_u32(sector, FSINFO_NEXT_FREE, 5);
            put_u32(sector, 508, FSINFO_TRAIL);
        }

        /// Fill the first `count` clusters that no chain uses with bytes
        /// that read as broken directory entries, so a directory that ever
        /// shows an unzeroed cluster fails to list.
        fn fill_free_clusters(&mut self, count: u32) {
            for cluster in 2..2 + count {
                if self.get_fat(cluster) == 0 {
                    self.cluster_bytes(cluster).fill(0x41);
                }
            }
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

    // ---- Writes ----

    use crate::storage::crash::{Op, RecordingDevice, for_each_crash_state};

    const WRITABLE: [FatType; 2] = [FatType::Fat16, FatType::Fat32];

    /// Where an image's FAT copies are, kept after `into_bytes`.
    #[derive(Clone, Copy)]
    struct Layout {
        kind: FatType,
        reserved: u64,
        fat_size: u64,
    }

    impl Layout {
        fn copy<'a>(&self, bytes: &'a [u8], copy: u64) -> &'a [u8] {
            let start = ((self.reserved + copy * self.fat_size) as usize) * SECTOR_SIZE;
            &bytes[start..start + self.fat_size as usize * SECTOR_SIZE]
        }

        fn width(&self) -> usize {
            if self.kind == FatType::Fat16 { 2 } else { 4 }
        }

        /// Raw FAT entry, reserved FAT32 bits included.
        fn raw(&self, bytes: &[u8], copy: u64, cluster: u32) -> u32 {
            let fat = self.copy(bytes, copy);
            let at = cluster as usize * self.width();
            match self.kind {
                FatType::Fat16 => u32::from(le_u16(fat, at)),
                _ => le_u32(fat, at),
            }
        }

        fn entry(&self, bytes: &[u8], copy: u64, cluster: u32) -> u32 {
            self.raw(bytes, copy, cluster) & 0x0FFF_FFFF
        }

        fn clean_bit(&self) -> u32 {
            if self.kind == FatType::Fat16 {
                FAT16_CLEAN
            } else {
                FAT32_CLEAN
            }
        }

        fn end_of_chain(&self) -> u32 {
            if self.kind == FatType::Fat16 {
                0xFFFF
            } else {
                0x0FFF_FFFF
            }
        }

        /// Whether the copies agree everywhere but entry 1 (volume state).
        fn copies_agree_apart_from_state(&self, bytes: &[u8]) -> bool {
            let state = self.width()..2 * self.width();
            let mut first = self.copy(bytes, 0).to_vec();
            let mut second = self.copy(bytes, 1).to_vec();
            first[state.clone()].fill(0);
            second[state].fill(0);
            first == second
        }
    }

    fn nz(count: u32) -> NonZeroU32 {
        NonZeroU32::new(count).unwrap()
    }

    fn writes(ops: &[Op]) -> usize {
        ops.iter()
            .filter(|op| matches!(op, Op::Write { .. }))
            .count()
    }

    fn recording(bytes: Vec<u8>) -> FatFileSystem<RecordingDevice> {
        FatFileSystem::mount(RecordingDevice::new(bytes)).unwrap()
    }

    fn writable(bytes: Vec<u8>) -> FatFileSystem<RecordingDevice> {
        let mut fs = recording(bytes);
        fs.begin_writes().unwrap();
        fs
    }

    fn reader(bytes: &[u8]) -> FatFileSystem<Disk> {
        FatFileSystem::mount(Disk {
            bytes: bytes.to_vec(),
            block_size: SECTOR_SIZE as u32,
        })
        .unwrap()
    }

    #[test]
    fn begin_and_end_writes_flip_the_clean_bit_in_every_copy() {
        for kind in WRITABLE {
            let image = Image::new(kind);
            let layout = image.layout();
            let original = image.into_bytes();
            let mut fs = recording(original.clone());
            assert!(!fs.is_writable());
            fs.begin_writes().unwrap();
            assert!(fs.is_writable());
            {
                let device = &fs.device;
                for copy in 0..2 {
                    assert_eq!(
                        layout.entry(device.image(), copy, 1) & layout.clean_bit(),
                        0
                    );
                }
                // A probing flush first, one write per FAT copy, then a flush.
                assert_eq!(device.ops().first(), Some(&Op::Flush));
                assert_eq!(device.ops().last(), Some(&Op::Flush));
                assert_eq!(writes(device.ops()), 2);
            }
            fs.begin_writes().unwrap();
            assert_eq!(writes(fs.device.ops()), 2);

            fs.end_writes().unwrap();
            assert!(!fs.is_writable());
            assert_eq!(fs.allocate_chain(nz(1)), Err(FsError::ReadOnly));
            let device = fs.into_device();
            assert_eq!(device.ops().last(), Some(&Op::Flush));
            assert_eq!(device.image(), &original[..]);
        }
    }

    #[test]
    fn changes_need_begin_writes() {
        for kind in WRITABLE {
            let mut fs = recording(Image::new(kind).into_bytes());
            assert_eq!(fs.allocate_chain(nz(1)), Err(FsError::ReadOnly));
            assert_eq!(fs.free_chain(3), Err(FsError::ReadOnly));
            assert_eq!(fs.end_writes(), Ok(()));
            assert!(fs.device.ops().is_empty());
        }
    }

    #[test]
    fn refuses_volumes_it_cannot_write_safely() {
        // FAT12 has no clean-shutdown bit.
        let mut fs = recording(Image::new(FatType::Fat12).into_bytes());
        assert_eq!(fs.begin_writes(), Err(FsError::Unsupported));
        assert!(fs.device.ops().is_empty());

        // FAT32 with mirroring off: only one copy is current.
        let mut image = Image::new(FatType::Fat32);
        put_u16(image.boot(), 40, 0x80);
        let mut fs = recording(image.into_bytes());
        assert_eq!(fs.begin_writes(), Err(FsError::Unsupported));
        assert!(fs.device.ops().is_empty());

        // A device that cannot flush could reorder anything.
        let mut fs = FatFileSystem::mount(Image::new(FatType::Fat16).disk).unwrap();
        assert_eq!(
            fs.begin_writes(),
            Err(FsError::Io(BlockError::FlushUnsupported))
        );
        assert!(!fs.is_writable());
    }

    #[test]
    fn refuses_volumes_that_need_a_check() {
        for kind in WRITABLE {
            let (clean, no_io_error) = if kind == FatType::Fat16 {
                (FAT16_CLEAN, FAT16_NO_IO_ERROR)
            } else {
                (FAT32_CLEAN, FAT32_NO_IO_ERROR)
            };
            for case in 0..3 {
                let mut image = Image::new(kind);
                let layout = image.layout();
                match case {
                    0 => image.set_fat(1, image.end_marker() & !clean),
                    1 => image.set_fat(1, image.end_marker() & !no_io_error),
                    _ => {
                        // The second FAT copy says cluster 100 is in use.
                        let at = ((layout.reserved + layout.fat_size) as usize) * SECTOR_SIZE
                            + 100 * layout.width();
                        image.disk.bytes[at] = 0x07;
                    }
                }
                let mut fs = recording(image.into_bytes());
                assert_eq!(fs.begin_writes(), Err(FsError::NeedsCheck), "case {case}");
                assert!(!fs.is_writable());
                assert_eq!(writes(fs.device.ops()), 0);
                // It still reads.
                let root = fs.root();
                assert!(list(&mut fs, &root).is_empty());
            }
        }
    }

    #[test]
    fn allocates_the_lowest_free_clusters_in_every_copy() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            let free = if kind == FatType::Fat16 { 2 } else { 3 };
            // A file on `free` and `free + 2` leaves a hole at `free + 1`.
            image.add_file(root, b"DATA    BIN", None, &[free, free + 2], &pattern(700));
            // The reserved top bits of a FAT32 entry are kept.
            let reserved_bits = if kind == FatType::Fat32 {
                0xF000_0000
            } else {
                0
            };
            image.set_fat(free + 1, reserved_bits);
            let layout = image.layout();
            let mut fs = writable(image.into_bytes());
            assert_eq!(fs.allocate_chain(nz(3)), Ok(free + 1));
            fs.end_writes().unwrap();
            let device = fs.into_device();
            let bytes = device.image();
            for copy in 0..2 {
                assert_eq!(
                    layout.raw(bytes, copy, free + 1),
                    reserved_bits | (free + 3)
                );
                assert_eq!(layout.entry(bytes, copy, free + 3), free + 4);
                assert_eq!(layout.entry(bytes, copy, free + 4), layout.end_of_chain());
            }
            assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
            let mut fs = reader(bytes);
            assert_eq!(read_all(&mut fs, "/data.bin"), pattern(700));
            assert_eq!(fs.next_cluster(free + 1), Ok(Some(free + 3)));
        }
    }

    #[test]
    fn a_full_volume_changes_nothing() {
        for kind in WRITABLE {
            let mut fs = writable(Image::new(kind).into_bytes());
            // The FAT32 root directory uses one cluster.
            let free = fs.cluster_count() - u32::from(kind == FatType::Fat32);
            let before = fs.device.ops().len();
            assert_eq!(fs.allocate_chain(nz(free + 1)), Err(FsError::NoSpace));
            assert_eq!(fs.device.ops().len(), before);
            assert!(fs.is_writable());

            let first = fs.allocate_chain(nz(free)).unwrap();
            assert_eq!(fs.allocate_chain(nz(1)), Err(FsError::NoSpace));
            fs.free_chain(first).unwrap();
            assert_eq!(fs.allocate_chain(nz(1)), Ok(first));
        }
    }

    #[test]
    fn frees_chains_and_refuses_broken_ones() {
        for kind in WRITABLE {
            let original = Image::new(kind).into_bytes();
            let mut fs = writable(original.clone());
            let first = fs.allocate_chain(nz(5)).unwrap();
            fs.free_chain(first).unwrap();
            fs.end_writes().unwrap();
            assert_eq!(fs.into_device().image(), &original[..]);

            let mut image = Image::new(kind);
            image.set_fat(10, 11);
            image.set_fat(11, 10);
            image.set_fat(20, 21);
            image.set_fat(30, 0xFFF7 & image.end_marker());
            let mut fs = writable(image.into_bytes());
            let before = writes(fs.device.ops());
            let past_end = fs.cluster_count() + 2;
            // A loop, a link to a free cluster, a bad-cluster mark, and
            // clusters that are not on the volume.
            for first in [10, 20, 30, 0, 1, past_end] {
                assert_eq!(fs.free_chain(first), Err(FsError::Corrupt), "{first}");
            }
            assert_eq!(writes(fs.device.ops()), before);
            assert!(fs.is_writable());
        }
    }

    #[test]
    fn sets_fsinfo_hints_to_unknown_only_in_real_fsinfo_sectors() {
        let fsinfo = SECTOR_SIZE..2 * SECTOR_SIZE;
        let mut image = Image::new(FatType::Fat32);
        image.add_fsinfo();
        let fs = writable(image.into_bytes());
        let sector = &fs.device.image()[fsinfo.clone()];
        assert_eq!(le_u32(sector, FSINFO_FREE_COUNT), FSINFO_UNKNOWN);
        assert_eq!(le_u32(sector, FSINFO_NEXT_FREE), FSINFO_UNKNOWN);
        assert_eq!(writes(fs.device.ops()), 3);

        // Hints already unknown are not rewritten.
        let mut fs = fs;
        fs.end_writes().unwrap();
        let mut fs = writable(fs.into_device().image().to_vec());
        fs.end_writes().unwrap();
        assert_eq!(writes(fs.device.ops()), 4);

        // A sector without the signatures, or one outside the reserved
        // region, is never written.
        for broken in 0..2 {
            let mut image = Image::new(FatType::Fat32);
            image.add_fsinfo();
            if broken == 0 {
                image.disk.bytes[SECTOR_SIZE] = 0;
            } else {
                let reserved = image.reserved as u16;
                put_u16(image.boot(), 48, reserved);
            }
            let original = image.into_bytes();
            let fs = writable(original.clone());
            assert_eq!(writes(fs.device.ops()), 2);
            assert_eq!(fs.device.image()[fsinfo.clone()], original[fsinfo.clone()]);
        }
    }

    /// Crash at every point of a begin, an allocation that crosses a FAT
    /// sector, a free and an end, with every reordering between flushes.
    #[test]
    fn a_crash_while_allocating_or_freeing_only_leaks_clusters() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            let layout = image.layout();
            let per_sector = (SECTOR_SIZE / layout.width()) as u32;
            let free = if kind == FatType::Fat16 { 2 } else { 3 };
            // A visible file fills the FAT nearly to the end of its first
            // sector, so the new chain crosses into the second.
            let used: Vec<u32> = (free..per_sector - 2).collect();
            let data = pattern(used.len() * SECTOR_SIZE - 100);
            image.add_file(root, b"DATA    BIN", None, &used, &data);
            if kind == FatType::Fat32 {
                image.add_fsinfo();
            }
            let base = image.into_bytes();

            let mut fs = writable(base.clone());
            let first = fs.allocate_chain(nz(6)).unwrap();
            assert_eq!(first, per_sector - 2);
            fs.free_chain(first).unwrap();
            fs.end_writes().unwrap();
            let device = fs.into_device();

            let states = for_each_crash_state(&base, device.ops(), 256, |point, bytes| {
                // The volume mounts and the visible file is intact.
                let mut fs = reader(bytes);
                assert_eq!(read_all(&mut fs, "/data.bin"), data, "crash point {point}");
                // Its chain is unchanged in every copy.
                for copy in 0..2 {
                    for &cluster in &used {
                        assert_eq!(
                            layout.raw(bytes, copy, cluster),
                            layout.raw(&base, 0, cluster),
                            "crash point {point}"
                        );
                    }
                }
                // A volume that reads as clean has matching FAT copies, so
                // the next writer cannot start from a half-written FAT.
                if layout.entry(bytes, 0, 1) & layout.clean_bit() != 0 {
                    assert!(
                        layout.copies_agree_apart_from_state(bytes),
                        "crash point {point}"
                    );
                }
            });
            assert!(states > device.ops().len());

            // With no crash, the volume is clean and can be written again.
            let mut fs = writable(device.image().to_vec());
            assert_eq!(fs.allocate_chain(nz(1)), Ok(first));
        }
    }

    fn used_clusters(bytes: &[u8], layout: Layout, cluster_count: u32) -> usize {
        (2..cluster_count + 2)
            .filter(|&cluster| layout.entry(bytes, 0, cluster) != 0)
            .count()
    }

    #[test]
    fn replaces_file_contents_and_frees_the_old_clusters() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(
                root,
                b"OLDNOT~1TXT",
                Some("old notes.txt"),
                &[10, 11, 12],
                &pattern(1200),
            );
            image.add_dir(root, b"DOCS       ", None, &[20]);
            image.add_file(20, b"INNER   BIN", None, &[21], b"inner");
            image.add_file(root, b"EMPTY      ", None, &[], b"");
            image.add_file(root, b"GONE    TXT", None, &[30, 31], &pattern(600));
            let layout = image.layout();
            let mut fs = writable(image.into_bytes());
            let cluster_count = fs.cluster_count();
            let notes = b"brand new contents ".repeat(40);
            fs.replace_file(b"/Old Notes.TXT", &notes).unwrap();
            fs.replace_file(b"docs/inner.bin/", &pattern(3000)).unwrap();
            fs.replace_file(b"/empty", b"now has data").unwrap();
            fs.replace_file(b"/gone.txt", b"").unwrap();
            fs.end_writes().unwrap();
            let device = fs.into_device();
            let bytes = device.image();

            let mut fs = reader(bytes);
            assert_eq!(read_all(&mut fs, "/old notes.txt"), notes);
            assert_eq!(read_all(&mut fs, "/docs/inner.bin"), pattern(3000));
            assert_eq!(read_all(&mut fs, "/empty"), b"now has data");
            let gone = fs.lookup(b"/gone.txt").unwrap();
            assert_eq!((gone.size, gone.id), (0, 0));
            let root = fs.root();
            assert_eq!(list(&mut fs, &root).len(), 4);

            // Only the new chains, the DOCS directory and (on FAT32) the
            // root directory are in use: every old chain was freed.
            let root_dir = usize::from(kind == FatType::Fat32);
            assert_eq!(
                used_clusters(bytes, layout, cluster_count),
                root_dir + 1 + 2 + 6 + 1
            );
            assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
        }
    }

    #[test]
    fn refuses_bad_replacements_without_writing() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(root, b"OK      TXT", None, &[10], b"ok");
            image.add_dir(root, b"DOCS       ", None, &[20]);
            image.add_file(root, b"BROKEN  BIN", None, &[30, 31], &pattern(1000));
            image.set_fat(31, 0);
            let mut fs = recording(image.into_bytes());
            assert_eq!(fs.replace_file(b"/ok.txt", b"x"), Err(FsError::ReadOnly));
            fs.begin_writes().unwrap();
            let before = writes(fs.device.ops());
            let refused: [(&[u8], FsError); 7] = [
                (b"/docs", FsError::NotAFile),
                (b"/missing", FsError::NotFound),
                (b"/ok.txt/x", FsError::NotADirectory),
                (b"/", FsError::InvalidPath),
                (b"", FsError::InvalidPath),
                (b"/docs/..", FsError::InvalidPath),
                (b"/broken.bin", FsError::Corrupt),
            ];
            for (path, error) in refused {
                assert_eq!(fs.replace_file(path, b"x"), Err(error), "{path:?}");
            }
            let too_big = vec![1u8; fs.cluster_count() as usize * SECTOR_SIZE];
            assert_eq!(fs.replace_file(b"/ok.txt", &too_big), Err(FsError::NoSpace));
            assert_eq!(writes(fs.device.ops()), before);
            assert!(fs.is_writable());
            assert_eq!(read_all(&mut fs, "/ok.txt"), b"ok");
        }
    }

    /// Crash at every point of a replacement, with every reordering between
    /// flushes: the file always reads as its old or its new contents.
    #[test]
    fn a_crash_while_replacing_leaves_the_old_or_the_new_file() {
        for kind in WRITABLE {
            for (old_len, new_len) in [(1200, 2500), (2500, 300), (0, 700), (900, 0)] {
                let mut image = Image::new(kind);
                let root = image.root();
                let layout = image.layout();
                let old = pattern(old_len);
                let clusters: Vec<u32> = (10..10 + old_len.div_ceil(SECTOR_SIZE) as u32).collect();
                image.add_file(root, b"DATA    BIN", None, &clusters, &old);
                image.add_file(root, b"OTHER   TXT", None, &[40], b"other file");
                if kind == FatType::Fat32 {
                    image.add_fsinfo();
                }
                let base = image.into_bytes();
                let new: Vec<u8> = (0..new_len).map(|i| (i * 13 + 5) as u8).collect();

                let mut fs = writable(base.clone());
                fs.replace_file(b"/data.bin", &new).unwrap();
                fs.end_writes().unwrap();
                let device = fs.into_device();

                let (mut saw_old, mut saw_new) = (false, false);
                for_each_crash_state(&base, device.ops(), 256, |point, bytes| {
                    let mut fs = reader(bytes);
                    let now = read_all(&mut fs, "/data.bin");
                    if now == old {
                        saw_old = true;
                    } else if now == new {
                        saw_new = true;
                    } else {
                        panic!("crash point {point}: the file is neither old nor new");
                    }
                    assert_eq!(read_all(&mut fs, "/other.txt"), b"other file");
                    if layout.entry(bytes, 0, 1) & layout.clean_bit() != 0 {
                        assert!(
                            layout.copies_agree_apart_from_state(bytes),
                            "crash point {point}"
                        );
                    }
                });
                assert!(saw_old && saw_new);

                let bytes = device.image();
                assert_eq!(read_all(&mut reader(bytes), "/data.bin"), new);
                assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
                writable(bytes.to_vec());
            }
        }
    }

    #[test]
    fn creates_files_in_the_root_and_in_subdirectories() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(root, b"OLD     TXT", None, &[10], b"old");
            image.add_dir(root, b"DOCS       ", None, &[20]);
            let layout = image.layout();
            let mut fs = writable(image.into_bytes());
            fs.create_file(b"/new.txt", b"hello there").unwrap();
            fs.create_file(b"EMPTY", b"").unwrap();
            fs.create_file(b"/docs/DATA.BIN", &pattern(1500)).unwrap();
            fs.create_file(b"/docs/notes.MD/", b"notes").unwrap();
            fs.end_writes().unwrap();
            let device = fs.into_device();
            let bytes = device.image();

            let mut fs = reader(bytes);
            let root = fs.root();
            assert_eq!(
                list(&mut fs, &root),
                ["OLD.TXT", "DOCS", "new.txt", "EMPTY"]
            );
            let docs = fs.lookup(b"/docs").unwrap();
            assert_eq!(list(&mut fs, &docs), ["DATA.BIN", "notes.MD"]);
            assert_eq!(read_all(&mut fs, "/NEW.TXT"), b"hello there");
            assert_eq!(read_all(&mut fs, "/docs/data.bin"), pattern(1500));
            assert_eq!(read_all(&mut fs, "/docs/notes.md"), b"notes");
            assert_eq!(read_all(&mut fs, "/old.txt"), b"old");
            let empty = fs.lookup(b"/empty").unwrap();
            assert_eq!((empty.size, empty.id), (0, 0));
            assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
        }
    }

    #[test]
    fn refuses_bad_creations_without_writing() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(root, b"OK      TXT", None, &[10], b"ok");
            image.add_file(root, b"LONGNA~1TXT", Some("Long name.txt"), &[11], b"long");
            image.add_dir(root, b"DOCS       ", None, &[20]);
            let mut fs = recording(image.into_bytes());
            assert_eq!(fs.create_file(b"/new.txt", b"x"), Err(FsError::ReadOnly));
            fs.begin_writes().unwrap();
            let before = writes(fs.device.ops());
            let refused: [(&[u8], FsError); 19] = [
                (b"/ok.txt", FsError::AlreadyExists),
                (b"/OK.TXT", FsError::AlreadyExists),
                (b"/long name.txt", FsError::AlreadyExists),
                (b"/LONG NAME.TXT", FsError::AlreadyExists),
                (b"/longna~1.txt", FsError::AlreadyExists),
                (b"/docs", FsError::AlreadyExists),
                (b"/missing/a.txt", FsError::NotFound),
                (b"/missing/A long name", FsError::NotFound),
                (b"/ok.txt/a.txt", FsError::NotADirectory),
                (b"/", FsError::InvalidPath),
                (b"/a*b", FsError::InvalidPath),
                (b"/a long*name", FsError::InvalidPath),
                (b"/abc.", FsError::InvalidPath),
                (b"/a long name.", FsError::InvalidPath),
                (b"/trailing space ", FsError::InvalidPath),
                (b"/ leading space", FsError::InvalidPath),
                (b"/not utf8 \xff", FsError::InvalidPath),
                (b"/...", FsError::InvalidPath),
                (b"/docs/..", FsError::InvalidPath),
            ];
            for (path, error) in refused {
                assert_eq!(fs.create_file(path, b"x"), Err(error), "{path:?}");
            }
            let too_big = vec![1u8; fs.cluster_count() as usize * SECTOR_SIZE];
            assert_eq!(fs.create_file(b"/big.bin", &too_big), Err(FsError::NoSpace));
            assert_eq!(writes(fs.device.ops()), before);
            assert!(fs.is_writable());
        }
    }

    /// The short entries of a directory, in order, as stored.
    fn aliases<D: BlockDevice>(fs: &mut FatFileSystem<D>, dir: &str) -> Vec<String> {
        let node = fs.lookup(dir.as_bytes()).unwrap();
        let mut cursor = DirCursor::default();
        let mut out = Vec::new();
        while let Some((_, place)) = fs.next_entry(&node, &mut cursor).unwrap() {
            let mut sector = [0u8; SECTOR_SIZE];
            fs.device.read_blocks(place.lba, 1, &mut sector).unwrap();
            let short = &sector[place.offset..place.offset + 11];
            out.push(String::from_utf8(short.to_vec()).unwrap());
        }
        out
    }

    #[test]
    fn creates_files_with_long_names() {
        let longest: String = (0..255).map(|i| (b'a' + (i % 26) as u8) as char).collect();
        let thirteen = "Thirteen char";
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(root, b"MYNOTE~1TXT", None, &[10], b"taken");
            image.add_dir(root, b"DOCS       ", None, &[20]);
            let layout = image.layout();
            let mut fs = writable(image.into_bytes());
            let names = [
                "My Notes.txt",
                "My notes 2.txt",
                "averylongname.txt",
                "name.text",
                "Mixed.txt",
                "a.b.c",
                ".hidden",
                "Caf\u{e9} men\u{fc} [1]+2.txt",
                thirteen,
            ];
            for name in names {
                let path = std::format!("/{name}");
                fs.create_file(path.as_bytes(), name.as_bytes()).unwrap();
            }
            let path = std::format!("/docs/{longest}");
            fs.create_file(path.as_bytes(), b"longest").unwrap();
            assert_eq!(
                fs.create_file(b"/MY NOTES.TXT", b"x"),
                Err(FsError::AlreadyExists)
            );
            fs.end_writes().unwrap();
            let device = fs.into_device();
            let bytes = device.image();

            let mut fs = reader(bytes);
            let root_node = fs.root();
            let mut expected = std::vec!["MYNOTE~1.TXT", "DOCS"];
            expected.extend(names);
            assert_eq!(list(&mut fs, &root_node), expected);
            assert_eq!(
                aliases(&mut fs, "/"),
                [
                    "MYNOTE~1TXT",
                    "DOCS       ",
                    "MYNOTE~2TXT",
                    "MYNOTE~3TXT",
                    "AVERYL~1TXT",
                    "NAME~1  TEX",
                    "MIXED~1 TXT",
                    "AB~1    C  ",
                    "HIDDEN~1   ",
                    "CAF_ME~1TXT",
                    "THIRTE~1   ",
                ]
            );
            for name in names {
                let path = std::format!("/{}", name.to_ascii_uppercase());
                assert_eq!(read_all(&mut fs, &path), name.as_bytes(), "{name}");
            }
            let docs = fs.lookup(b"/docs").unwrap();
            assert_eq!(list(&mut fs, &docs), [longest.as_str()]);
            assert_eq!(
                read_all(&mut fs, &std::format!("/DOCS/{longest}")),
                b"longest"
            );
            // 20 long-name entries and the short entry fill slots 2 to 22.
            assert_eq!(fs.chain_length(20).unwrap(), 2);
            assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
        }
    }

    #[test]
    fn a_long_name_extends_a_full_directory_by_several_clusters() {
        let long: String = (0..200).map(|i| (b'A' + (i % 26) as u8) as char).collect();
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_dir(root, b"DOCS       ", None, &[20]);
            image.fill_free_clusters(200);
            let mut fs = writable(image.into_bytes());
            for index in 0..14 {
                let name = std::format!("/docs/f{index}");
                fs.create_file(name.as_bytes(), b"").unwrap();
            }
            // 16 long-name entries and a short entry: two new clusters.
            let path = std::format!("/docs/{long}");
            fs.create_file(path.as_bytes(), b"far").unwrap();
            fs.create_file(b"/docs/after.txt", b"after").unwrap();
            fs.end_writes().unwrap();
            let device = fs.into_device();
            let mut fs = reader(device.image());
            assert_eq!(fs.chain_length(20).unwrap(), 3);
            let docs = fs.lookup(b"/docs").unwrap();
            let names = list(&mut fs, &docs);
            assert_eq!(names.len(), 16);
            assert_eq!(names[14], long);
            assert_eq!(names[15], "after.txt");
            assert_eq!(read_all(&mut fs, &path), b"far");
        }
    }

    #[test]
    fn a_long_name_reuses_deleted_runs_and_orphans_at_the_end() {
        for kind in WRITABLE {
            let mut deleted = short_entry(b"GONE    TXT", 0x20, 0, 0);
            deleted[0] = ENTRY_DELETED;
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(root, b"A          ", None, &[10], b"a");
            // One deleted slot is too short for "Two slots"; three are not.
            image.append(root, deleted);
            image.add_file(root, b"B          ", None, &[11], b"b");
            for _ in 0..3 {
                image.append(root, deleted);
            }
            image.add_file(root, b"C          ", None, &[12], b"c");
            for entry in long_entries("Ghost file", b"GHOST   TXT") {
                image.append(root, entry);
            }
            let mut fs = writable(image.into_bytes());
            fs.create_file(b"/Two slots", b"2").unwrap();
            fs.create_file(b"/Also two", b"3").unwrap();
            fs.end_writes().unwrap();
            let device = fs.into_device();
            let mut fs = reader(device.image());
            let root_node = fs.root();
            assert_eq!(
                list(&mut fs, &root_node),
                ["A", "B", "Two slots", "C", "Also two"]
            );
        }
    }

    #[test]
    fn short_aliases_count_up_and_shorten_the_basis() {
        let long = encode_long_name("My Notes.txt".as_bytes()).unwrap();
        assert_eq!(&alias(&long, 1), b"MYNOTE~1TXT");
        assert_eq!(&alias(&long, 10), b"MYNOT~10TXT");
        assert_eq!(&alias(&long, 999), b"MYNO~999TXT");
        assert_eq!(alias_tail(&long, b"MYNOT~10TXT"), Some(10));
        for other in [
            b"MYNOTE~1TX ",
            b"MYNOT~01TXT",
            b"MYNOTE~ TXT",
            b"MYNOTES TXT",
            b"MYNOTX~1TXT",
        ] {
            assert_eq!(alias_tail(&long, other), None);
        }
        let short = encode_long_name("ab c".as_bytes()).unwrap();
        assert_eq!(&alias(&short, 7), b"ABC~7      ");
        assert_eq!(alias_tail(&short, b"ABC~7      "), Some(7));
        assert_eq!(long.entries(), 1);
        let name: String = (0..27).map(|_| 'x').collect();
        assert_eq!(encode_long_name(name.as_bytes()).unwrap().entries(), 3);
    }

    #[test]
    fn a_full_fixed_root_refuses_new_files() {
        let image = Image::new(FatType::Fat16);
        let mut fs = writable(image.into_bytes());
        for index in 0..64 {
            let name = std::format!("/F{index}");
            fs.create_file(name.as_bytes(), b"").unwrap();
        }
        let before = writes(fs.device.ops());
        assert_eq!(fs.create_file(b"/one.txt", b""), Err(FsError::NoSpace));
        assert_eq!(writes(fs.device.ops()), before);
        fs.end_writes().unwrap();
        let device = fs.into_device();
        let mut fs = reader(device.image());
        let root = fs.root();
        assert_eq!(list(&mut fs, &root).len(), 64);
    }

    #[test]
    fn a_full_directory_grows_by_zeroed_clusters() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_dir(root, b"DOCS       ", None, &[20]);
            image.fill_free_clusters(200);
            let layout = image.layout();
            let mut fs = writable(image.into_bytes());
            // 14 slots are free after "." and "..", then two more clusters.
            for index in 0..31 {
                let name = std::format!("/docs/f{index}.txt");
                fs.create_file(name.as_bytes(), name.as_bytes()).unwrap();
            }
            if kind == FatType::Fat32 {
                // The FAT32 root is a chain too; it holds DOCS already.
                for index in 0..20 {
                    let name = std::format!("/r{index}");
                    fs.create_file(name.as_bytes(), b"").unwrap();
                }
            }
            fs.end_writes().unwrap();
            let device = fs.into_device();
            let bytes = device.image();

            let mut fs = reader(bytes);
            let docs = fs.lookup(b"/docs").unwrap();
            assert_eq!(list(&mut fs, &docs).len(), 31);
            assert_eq!(fs.chain_length(20).unwrap(), 3);
            for index in 0..31 {
                let name = std::format!("/docs/f{index}.txt");
                assert_eq!(read_all(&mut fs, &name), name.as_bytes());
            }
            if kind == FatType::Fat32 {
                let root = fs.root();
                assert_eq!(list(&mut fs, &root).len(), 21);
                assert_eq!(fs.chain_length(2).unwrap(), 2);
            }
            assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
        }
    }

    #[test]
    fn reuses_deleted_slots_but_never_after_an_orphan_long_name() {
        for kind in WRITABLE {
            let mut deleted = short_entry(b"GONE    TXT", 0x20, 0, 0);
            deleted[0] = ENTRY_DELETED;
            let orphan = long_entries("Ghost file", b"GHOST   TXT");

            // A deleted slot between two files is reused.
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(root, b"A          ", None, &[10], b"a");
            image.append(root, deleted);
            image.add_file(root, b"B          ", None, &[11], b"b");
            // An orphan long name before a deleted slot: that slot is skipped.
            image.append_named(root, b"GHOST   TXT", Some("Ghost file"), deleted);
            image.add_file(root, b"C          ", None, &[12], b"c");
            let mut fs = writable(image.into_bytes());
            fs.create_file(b"/one", b"1").unwrap();
            fs.create_file(b"/two", b"2").unwrap();
            fs.end_writes().unwrap();
            let device = fs.into_device();
            let mut fs = reader(device.image());
            let root_node = fs.root();
            assert_eq!(list(&mut fs, &root_node), ["A", "one", "B", "C", "two"]);

            // An orphan long name at the end is overwritten from its start.
            let mut image = Image::new(kind);
            image.add_file(root, b"A          ", None, &[10], b"a");
            for entry in &orphan {
                image.append(root, *entry);
            }
            let mut fs = writable(image.into_bytes());
            fs.create_file(b"/one", b"1").unwrap();
            fs.end_writes().unwrap();
            let device = fs.into_device();
            let mut fs = reader(device.image());
            assert_eq!(list(&mut fs, &root_node), ["A", "one"]);
            assert_eq!(read_all(&mut fs, "/one"), b"1");
        }
    }

    /// Crash at every point of a creation, with every reordering between
    /// flushes: the file is absent or complete, and other files are intact.
    #[test]
    fn a_crash_while_creating_leaves_no_file_or_the_whole_file() {
        for kind in WRITABLE {
            // (directory, files already in it, size of the new file, name)
            let long = "Long name that needs a second cluster when the directory is full.txt";
            for (in_docs, existing, len, name) in [
                (false, 1, 2500, "new.bin"),
                (true, 14, 1100, "new.bin"),
                (true, 3, 0, "new.bin"),
                (false, 13, 700, "A new file with a long name.bin"),
                (true, 12, 300, long),
            ] {
                let mut image = Image::new(kind);
                let root = image.root();
                let layout = image.layout();
                image.add_dir(root, b"DOCS       ", None, &[20]);
                image.add_file(root, b"OTHER   TXT", None, &[40], b"other file");
                let dir = if in_docs { 20 } else { root };
                for index in 0..existing {
                    let short = std::format!("E{index:<7}TXT");
                    let short: [u8; 11] = short.as_bytes().try_into().unwrap();
                    image.add_file(dir, &short, None, &[60 + index], b"e");
                }
                if kind == FatType::Fat32 {
                    image.add_fsinfo();
                }
                image.fill_free_clusters(200);
                let base = image.into_bytes();
                let path = if in_docs {
                    std::format!("/docs/{name}")
                } else {
                    std::format!("/{name}")
                };
                let path = path.as_str();
                let data: Vec<u8> = (0..len).map(|i| (i * 13 + 5) as u8).collect();

                let mut fs = writable(base.clone());
                fs.create_file(path.as_bytes(), &data).unwrap();
                fs.end_writes().unwrap();
                let device = fs.into_device();

                let (mut saw_absent, mut saw_present) = (false, false);
                for_each_crash_state(&base, device.ops(), 256, |point, bytes| {
                    let mut fs = reader(bytes);
                    let parent = fs.lookup(if in_docs { b"/docs" } else { b"/" }).unwrap();
                    let names = list(&mut fs, &parent);
                    match fs.lookup(path.as_bytes()) {
                        Err(FsError::NotFound) => saw_absent = true,
                        Ok(_) => {
                            assert_eq!(read_all(&mut fs, path), data, "crash point {point}");
                            saw_present = true;
                        }
                        Err(error) => panic!("crash point {point}: {error:?}"),
                    }
                    let others = names.iter().filter(|name| name.starts_with('E')).count();
                    assert_eq!(others, existing as usize, "crash point {point}");
                    assert_eq!(read_all(&mut fs, "/other.txt"), b"other file");
                    if layout.entry(bytes, 0, 1) & layout.clean_bit() != 0 {
                        assert!(
                            layout.copies_agree_apart_from_state(bytes),
                            "crash point {point}"
                        );
                    }
                });
                assert!(saw_absent && saw_present);

                let bytes = device.image();
                assert_eq!(read_all(&mut reader(bytes), path), data);
                assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
                writable(bytes.to_vec());
            }
        }
    }

    #[test]
    fn deletes_files_and_their_long_names() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(root, b"KEEP    TXT", None, &[10], b"keep");
            image.add_file(
                root,
                b"MYHOLI~1JPG",
                Some("My Holiday Photo.jpg"),
                &[11, 12, 13],
                &pattern(1400),
            );
            image.add_file(root, b"EMPTY      ", None, &[], b"");
            image.add_dir(root, b"DOCS       ", None, &[20]);
            image.add_file(20, b"INNER   BIN", None, &[21, 22], &pattern(700));
            let layout = image.layout();
            let mut fs = writable(image.into_bytes());
            let cluster_count = fs.cluster_count();
            fs.delete_file(b"/my holiday photo.JPG").unwrap();
            fs.delete_file(b"/empty").unwrap();
            fs.delete_file(b"/docs/inner.bin").unwrap();
            // The freed slot and name can be used again.
            fs.create_file(b"/new.txt", b"new").unwrap();
            fs.end_writes().unwrap();
            let device = fs.into_device();
            let bytes = device.image();

            let mut fs = reader(bytes);
            let root_node = fs.root();
            assert_eq!(list(&mut fs, &root_node), ["KEEP.TXT", "new.txt", "DOCS"]);
            let docs = fs.lookup(b"/docs").unwrap();
            assert!(list(&mut fs, &docs).is_empty());
            assert_eq!(read_all(&mut fs, "/keep.txt"), b"keep");
            assert_eq!(read_all(&mut fs, "/new.txt"), b"new");
            for cluster in [11, 12, 13, 21, 22] {
                assert_eq!(layout.entry(bytes, 0, cluster), 0, "cluster {cluster}");
            }
            // KEEP, DOCS, new.txt and (on FAT32) the root itself.
            let root_dir = usize::from(kind == FatType::Fat32);
            assert_eq!(used_clusters(bytes, layout, cluster_count), root_dir + 3);
            assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
        }
    }

    #[test]
    fn refuses_bad_deletions_without_writing() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(root, b"OK      TXT", None, &[10], b"ok");
            image.add_dir(root, b"DOCS       ", None, &[20]);
            image.add_file(root, b"BROKEN  BIN", None, &[30, 31], &pattern(1000));
            image.set_fat(31, 0);
            let mut fs = recording(image.into_bytes());
            assert_eq!(fs.delete_file(b"/ok.txt"), Err(FsError::ReadOnly));
            fs.begin_writes().unwrap();
            let before = writes(fs.device.ops());
            let refused: [(&[u8], FsError); 6] = [
                (b"/docs", FsError::NotAFile),
                (b"/missing", FsError::NotFound),
                (b"/ok.txt/x", FsError::NotADirectory),
                (b"/", FsError::InvalidPath),
                (b"/docs/..", FsError::InvalidPath),
                (b"/broken.bin", FsError::Corrupt),
            ];
            for (path, error) in refused {
                assert_eq!(fs.delete_file(path), Err(error), "{path:?}");
            }
            assert_eq!(writes(fs.device.ops()), before);
            assert!(fs.is_writable());
            assert_eq!(read_all(&mut fs, "/ok.txt"), b"ok");
        }
    }

    /// Crash at every point of a deletion, with every reordering between
    /// flushes: the file is intact or gone, and nothing else changes. The
    /// long name of the deleted file spans two directory sectors.
    #[test]
    fn a_crash_while_deleting_leaves_the_file_intact_or_gone() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            let layout = image.layout();
            if kind == FatType::Fat32 {
                // The FAT32 root needs a second cluster for 17 entries.
                image.chain(&[2, 3]);
            }
            let mut expected = Vec::new();
            // 14 files fill slots 0..14; the long name takes slots 14 and 15
            // and its short entry is the first slot of the next sector.
            for index in 0..14u32 {
                let short = std::format!("E{index:<7}TXT");
                let short: [u8; 11] = short.as_bytes().try_into().unwrap();
                image.add_file(root, &short, None, &[60 + index], b"e");
                expected.push(std::format!("E{index}.TXT"));
            }
            let long = "A long file name.txt";
            image.add_file(
                root,
                b"ALONGF~1TXT",
                Some(long),
                &[10, 11, 12],
                &pattern(1300),
            );
            image.add_file(root, b"AFTER   TXT", None, &[40], b"after");
            expected.push(String::from("AFTER.TXT"));
            if kind == FatType::Fat32 {
                image.add_fsinfo();
            }
            let base = image.into_bytes();
            let mut with = expected.clone();
            with.insert(14, String::from(long));

            let mut fs = writable(base.clone());
            fs.delete_file(long.as_bytes()).unwrap();
            fs.end_writes().unwrap();
            let device = fs.into_device();

            let (mut saw_present, mut saw_gone) = (false, false);
            for_each_crash_state(&base, device.ops(), 256, |point, bytes| {
                let mut fs = reader(bytes);
                let root_node = fs.root();
                let names = list(&mut fs, &root_node);
                if names == with {
                    let path = std::format!("/{long}");
                    assert_eq!(
                        read_all(&mut fs, &path),
                        pattern(1300),
                        "crash point {point}"
                    );
                    saw_present = true;
                } else {
                    assert_eq!(names, expected, "crash point {point}");
                    saw_gone = true;
                }
                assert_eq!(read_all(&mut fs, "/after.txt"), b"after");
                if layout.entry(bytes, 0, 1) & layout.clean_bit() != 0 {
                    assert!(
                        layout.copies_agree_apart_from_state(bytes),
                        "crash point {point}"
                    );
                }
            });
            assert!(saw_present && saw_gone);

            let bytes = device.image();
            let mut fs = reader(bytes);
            let root_node = fs.root();
            assert_eq!(list(&mut fs, &root_node), expected);
            for cluster in [10, 11, 12] {
                assert_eq!(layout.entry(bytes, 0, cluster), 0);
            }
            assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
            writable(bytes.to_vec());
        }
    }
    #[test]
    fn deletes_empty_directories_and_frees_their_chains() {
        for kind in WRITABLE {
            let mut deleted = short_entry(b"GONE    TXT", 0x20, 0, 0);
            deleted[0] = ENTRY_DELETED;
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(root, b"KEEP    TXT", None, &[10], b"keep");
            image.add_dir(root, b"EMPTY      ", None, &[20]);
            // Two clusters holding only deleted entries and an orphan long
            // name still count as empty.
            image.add_dir(root, b"MYFOLD~1   ", Some("My Folder"), &[21, 22]);
            for _ in 0..20 {
                image.append(21, deleted);
            }
            for entry in long_entries("Ghost file", b"GHOST   TXT") {
                image.append(21, entry);
            }
            image.add_dir(root, b"OUTER      ", None, &[23]);
            image.add_dir(23, b"INNER      ", None, &[24]);
            let layout = image.layout();
            let mut fs = writable(image.into_bytes());
            fs.delete_dir(b"/empty").unwrap();
            fs.delete_dir(b"/MY FOLDER/").unwrap();
            assert_eq!(fs.delete_dir(b"/outer"), Err(FsError::NotEmpty));
            fs.delete_dir(b"/outer/inner").unwrap();
            fs.delete_dir(b"/outer").unwrap();
            // The freed slot and name can be used again.
            fs.create_file(b"/empty", b"now a file").unwrap();
            fs.end_writes().unwrap();
            let device = fs.into_device();
            let bytes = device.image();

            let mut fs = reader(bytes);
            let root_node = fs.root();
            assert_eq!(list(&mut fs, &root_node), ["KEEP.TXT", "empty"]);
            assert_eq!(read_all(&mut fs, "/empty"), b"now a file");
            assert_eq!(read_all(&mut fs, "/keep.txt"), b"keep");
            for cluster in [21, 22, 23, 24] {
                assert_eq!(layout.entry(bytes, 0, cluster), 0, "cluster {cluster}");
            }
            assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
        }
    }

    #[test]
    fn refuses_bad_directory_deletions_without_writing() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(root, b"OK      TXT", None, &[10], b"ok");
            image.add_dir(root, b"FULL       ", None, &[20]);
            image.add_file(20, b"INNER   TXT", None, &[21], b"inner");
            image.add_dir(root, b"NESTED     ", None, &[22]);
            image.add_dir(22, b"CHILD      ", None, &[23]);
            image.add_dir(root, b"LOOP       ", None, &[24, 25]);
            image.set_fat(25, 24);
            let mut fs = recording(image.into_bytes());
            assert_eq!(fs.delete_dir(b"/nested/child"), Err(FsError::ReadOnly));
            fs.begin_writes().unwrap();
            let before = writes(fs.device.ops());
            let refused: [(&[u8], FsError); 8] = [
                (b"/full", FsError::NotEmpty),
                (b"/nested", FsError::NotEmpty),
                (b"/ok.txt", FsError::NotADirectory),
                (b"/full/inner.txt", FsError::NotADirectory),
                (b"/missing", FsError::NotFound),
                (b"/", FsError::InvalidPath),
                (b"/nested/..", FsError::InvalidPath),
                (b"/loop", FsError::Corrupt),
            ];
            for (path, error) in refused {
                assert_eq!(fs.delete_dir(path), Err(error), "{path:?}");
            }
            assert_eq!(fs.delete_file(b"/nested/child"), Err(FsError::NotAFile));
            assert_eq!(writes(fs.device.ops()), before);
            assert!(fs.is_writable());
            assert_eq!(read_all(&mut fs, "/full/inner.txt"), b"inner");
        }
    }

    /// Crash at every point of deleting a two-cluster directory with a long
    /// name: it is still there (and empty) or gone, and nothing else
    /// changes.
    #[test]
    fn a_crash_while_deleting_a_directory_leaves_it_intact_or_gone() {
        for kind in WRITABLE {
            let mut deleted = short_entry(b"GONE    TXT", 0x20, 0, 0);
            deleted[0] = ENTRY_DELETED;
            let mut image = Image::new(kind);
            let root = image.root();
            let layout = image.layout();
            image.add_file(root, b"BEFORE  TXT", None, &[10], b"before");
            let long = "An old folder with a long name";
            image.add_dir(root, b"ANOLDF~1   ", Some(long), &[20, 21]);
            for _ in 0..18 {
                image.append(20, deleted);
            }
            image.add_file(root, b"AFTER   TXT", None, &[40], b"after");
            if kind == FatType::Fat32 {
                image.add_fsinfo();
            }
            let base = image.into_bytes();
            let path = std::format!("/{long}");

            let mut fs = writable(base.clone());
            fs.delete_dir(path.as_bytes()).unwrap();
            fs.end_writes().unwrap();
            let device = fs.into_device();

            let (mut saw_present, mut saw_gone) = (false, false);
            for_each_crash_state(&base, device.ops(), 256, |point, bytes| {
                let mut fs = reader(bytes);
                let root_node = fs.root();
                let names = list(&mut fs, &root_node);
                if names.len() == 3 {
                    assert_eq!(
                        names,
                        ["BEFORE.TXT", long, "AFTER.TXT"],
                        "crash point {point}"
                    );
                    let dir = fs.lookup(path.as_bytes()).unwrap();
                    assert!(list(&mut fs, &dir).is_empty(), "crash point {point}");
                    saw_present = true;
                } else {
                    assert_eq!(names, ["BEFORE.TXT", "AFTER.TXT"], "crash point {point}");
                    saw_gone = true;
                }
                assert_eq!(read_all(&mut fs, "/before.txt"), b"before");
                assert_eq!(read_all(&mut fs, "/after.txt"), b"after");
                if layout.entry(bytes, 0, 1) & layout.clean_bit() != 0 {
                    assert!(
                        layout.copies_agree_apart_from_state(bytes),
                        "crash point {point}"
                    );
                }
            });
            assert!(saw_present && saw_gone);

            let bytes = device.image();
            for cluster in [20, 21] {
                assert_eq!(layout.entry(bytes, 0, cluster), 0);
            }
            assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
            writable(bytes.to_vec());
        }
    }
    /// The first cluster that the `.` and `..` entries of `dir` name.
    fn dot_entries<D: BlockDevice>(fs: &mut FatFileSystem<D>, dir: &str) -> (u32, u32) {
        let node = fs.lookup(dir.as_bytes()).unwrap();
        let mut sector = [0u8; SECTOR_SIZE];
        let lba = fs.cluster_lba(node.id as u32);
        fs.device.read_blocks(lba, 1, &mut sector).unwrap();
        assert_eq!(&sector[..11], b".          ");
        assert_eq!(&sector[32..43], b"..         ");
        assert_eq!(sector[11] & ATTR_DIRECTORY, ATTR_DIRECTORY);
        (
            fs.entry_cluster(&sector[..32]),
            fs.entry_cluster(&sector[32..64]),
        )
    }

    #[test]
    fn creates_directories_with_dot_entries() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_file(root, b"OK      TXT", None, &[10], b"ok");
            image.fill_free_clusters(200);
            let layout = image.layout();
            let mut fs = writable(image.into_bytes());
            fs.create_dir(b"/docs").unwrap();
            fs.create_dir(b"/My Projects/").unwrap();
            fs.create_dir(b"/my projects/Star OS").unwrap();
            fs.create_file(b"/My Projects/Star OS/plan.txt", b"plan")
                .unwrap();
            fs.create_dir(b"/temp").unwrap();
            fs.delete_dir(b"/temp").unwrap();
            for (path, error) in [
                (&b"/docs"[..], FsError::AlreadyExists),
                (b"/OK.TXT", FsError::AlreadyExists),
                (b"/ok.txt/inside", FsError::NotADirectory),
                (b"/missing/inside", FsError::NotFound),
                (b"/", FsError::InvalidPath),
                (b"/bad*name", FsError::InvalidPath),
            ] {
                assert_eq!(fs.create_dir(path), Err(error), "{path:?}");
            }
            assert_eq!(fs.delete_dir(b"/my projects"), Err(FsError::NotEmpty));
            fs.end_writes().unwrap();
            let device = fs.into_device();
            let bytes = device.image();

            let mut fs = reader(bytes);
            let root_node = fs.root();
            assert_eq!(list(&mut fs, &root_node), ["OK.TXT", "docs", "My Projects"]);
            let docs = fs.lookup(b"/docs").unwrap();
            assert!(list(&mut fs, &docs).is_empty());
            let projects = fs.lookup(b"/my projects").unwrap();
            assert_eq!(list(&mut fs, &projects), ["Star OS"]);
            let star = fs.lookup(b"/my projects/star os").unwrap();
            assert_eq!(read_all(&mut fs, "/My Projects/Star OS/plan.txt"), b"plan");
            // `..` of a directory in the root is 0, on FAT32 too.
            assert_eq!(dot_entries(&mut fs, "/docs"), (docs.id as u32, 0));
            assert_eq!(
                dot_entries(&mut fs, "/my projects"),
                (projects.id as u32, 0)
            );
            assert_eq!(
                dot_entries(&mut fs, "/my projects/star os"),
                (star.id as u32, projects.id as u32)
            );
            assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
        }
    }

    #[test]
    fn a_new_directory_needs_a_free_cluster() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            image.add_dir(root, b"DOCS       ", None, &[20]);
            let mut fs = recording(image.into_bytes());
            fs.begin_writes().unwrap();
            let free = (2..fs.cluster_count() + 2)
                .filter(|&cluster| fs.fat_entry(cluster).unwrap() == 0)
                .count() as u32;
            // Fill every free cluster with one file.
            let filler = vec![7u8; free as usize * SECTOR_SIZE];
            fs.create_file(b"/docs/filler", &filler).unwrap();
            let before = writes(fs.device.ops());
            assert_eq!(fs.create_dir(b"/docs/more"), Err(FsError::NoSpace));
            assert_eq!(writes(fs.device.ops()), before);
            assert!(fs.is_writable());
        }
    }

    /// Crash at every point of creating a long-named directory in a full
    /// directory: it is absent, or present and empty, and nothing else
    /// changes.
    #[test]
    fn a_crash_while_creating_a_directory_leaves_none_or_an_empty_one() {
        for kind in WRITABLE {
            let mut image = Image::new(kind);
            let root = image.root();
            let layout = image.layout();
            image.add_dir(root, b"DOCS       ", None, &[20]);
            image.add_file(root, b"OTHER   TXT", None, &[40], b"other file");
            // 14 files fill DOCS, so the new entries need a new cluster.
            for index in 0..14u32 {
                let short = std::format!("E{index:<7}TXT");
                let short: [u8; 11] = short.as_bytes().try_into().unwrap();
                image.add_file(20, &short, None, &[60 + index], b"e");
            }
            if kind == FatType::Fat32 {
                image.add_fsinfo();
            }
            image.fill_free_clusters(200);
            let base = image.into_bytes();
            let path = "/docs/A brand new folder";

            let mut fs = writable(base.clone());
            fs.create_dir(path.as_bytes()).unwrap();
            fs.end_writes().unwrap();
            let device = fs.into_device();

            let (mut saw_absent, mut saw_present) = (false, false);
            for_each_crash_state(&base, device.ops(), 256, |point, bytes| {
                let mut fs = reader(bytes);
                let docs = fs.lookup(b"/docs").unwrap();
                let names = list(&mut fs, &docs);
                match fs.lookup(path.as_bytes()) {
                    Err(FsError::NotFound) => saw_absent = true,
                    Ok(node) => {
                        assert_eq!(node.kind, NodeKind::Directory);
                        assert!(list(&mut fs, &node).is_empty(), "crash point {point}");
                        assert_eq!(
                            dot_entries(&mut fs, path),
                            (node.id as u32, docs.id as u32),
                            "crash point {point}"
                        );
                        saw_present = true;
                    }
                    Err(error) => panic!("crash point {point}: {error:?}"),
                }
                let others = names.iter().filter(|name| name.starts_with('E')).count();
                assert_eq!(others, 14, "crash point {point}");
                assert_eq!(read_all(&mut fs, "/other.txt"), b"other file");
                if layout.entry(bytes, 0, 1) & layout.clean_bit() != 0 {
                    assert!(
                        layout.copies_agree_apart_from_state(bytes),
                        "crash point {point}"
                    );
                }
            });
            assert!(saw_absent && saw_present);

            let bytes = device.image();
            assert_eq!(layout.copy(bytes, 0), layout.copy(bytes, 1));
            writable(bytes.to_vec());
        }
    }

    // ---- Recovery after a cut-off change ----

    /// A volume with a two-cluster file and a folder holding a one-cluster
    /// file, as the tests below damage it.
    fn recovery_image(kind: FatType) -> (Vec<u8>, Layout) {
        let mut image = Image::new(kind);
        let root = image.root();
        let first = if kind == FatType::Fat32 { 3 } else { 2 };
        image.add_file(root, b"KEEP    TXT", None, &[first, first + 1], &[7u8; 700]);
        image.add_dir(root, b"DOCS       ", None, &[first + 2]);
        image.add_file(first + 2, b"NOTE    TXT", None, &[first + 3], b"note");
        let layout = image.layout();
        (image.into_bytes(), layout)
    }

    fn set_raw(layout: &Layout, bytes: &mut [u8], copy: u64, cluster: u32, value: u32) {
        let start = ((layout.reserved + copy * layout.fat_size) as usize) * SECTOR_SIZE
            + cluster as usize * layout.width();
        if layout.width() == 2 {
            bytes[start..start + 2].copy_from_slice(&(value as u16).to_le_bytes());
        } else {
            bytes[start..start + 4].copy_from_slice(&value.to_le_bytes());
        }
    }

    fn make_dirty(layout: &Layout, bytes: &mut [u8]) {
        for copy in 0..2 {
            let state = layout.raw(bytes, copy, 1) & !layout.clean_bit();
            set_raw(layout, bytes, copy, 1, state);
        }
    }

    #[test]
    fn recover_leaves_a_clean_volume_alone() {
        for kind in WRITABLE {
            let (bytes, _) = recovery_image(kind);
            let mut fs = recording(bytes.clone());
            let mut bitmap = [0u8; 16384];
            assert_eq!(fs.recover(&mut bitmap), Ok(Recovery::default()));
            assert_eq!(writes(fs.device.ops()), 0);
        }
    }

    #[test]
    fn recover_frees_leaked_clusters_and_fixes_mirrors() {
        for kind in WRITABLE {
            let (bytes, layout) = recovery_image(kind);
            // A change cut off after allocating: a leaked three-cluster chain.
            let mut fs = writable(bytes);
            let leaked = fs.allocate_chain(nz(3)).unwrap();
            let mut bytes = fs.into_device().image().to_vec();
            // And a mirror that missed the last FAT write (a freed cluster).
            set_raw(&layout, &mut bytes, 1, leaked + 10, layout.end_of_chain());
            assert!(!layout.copies_agree_apart_from_state(&bytes));

            let mut fs = recording(bytes);
            let mut bitmap = [0u8; 16384];
            let recovery = fs.recover(&mut bitmap).unwrap();
            assert_eq!(
                recovery,
                Recovery {
                    repaired: true,
                    freed_clusters: 3,
                    fat_sectors_fixed: 1,
                }
            );
            let bytes = fs.into_device().image().to_vec();
            assert_eq!(layout.copy(&bytes, 0), layout.copy(&bytes, 1));
            assert_ne!(layout.entry(&bytes, 0, 1) & layout.clean_bit(), 0);
            for cluster in [leaked, leaked + 1, leaked + 2, leaked + 10] {
                assert_eq!(layout.entry(&bytes, 0, cluster), 0, "cluster {cluster}");
            }
            let mut fs = reader(&bytes);
            assert_eq!(read_all(&mut fs, "/KEEP.TXT"), [7u8; 700]);
            assert_eq!(read_all(&mut fs, "/DOCS/NOTE.TXT"), b"note");
            // Writes work again, and a second recovery has nothing to do.
            let mut fs = writable(bytes);
            fs.create_file(b"/NEW.TXT", b"after").unwrap();
            fs.end_writes().unwrap();
            let mut bitmap = [0u8; 16384];
            assert_eq!(fs.recover(&mut bitmap), Ok(Recovery::default()));
        }
    }

    #[test]
    fn recover_refuses_what_a_cut_off_change_cannot_leave() {
        for kind in WRITABLE {
            let (clean, layout) = recovery_image(kind);
            let first = if kind == FatType::Fat32 { 3 } else { 2 };
            let mut dirty = clean.clone();
            make_dirty(&layout, &mut dirty);

            // Two files sharing a cluster.
            let mut crossed = dirty.clone();
            for copy in 0..2 {
                set_raw(&layout, &mut crossed, copy, first + 3, first + 1);
            }
            // A file whose chain is shorter than its size.
            let mut short = dirty.clone();
            for copy in 0..2 {
                set_raw(&layout, &mut short, copy, first, layout.end_of_chain());
            }
            // A recorded I/O error is not a cut-off change.
            let mut io_error = dirty.clone();
            let io_bit = if kind == FatType::Fat16 {
                FAT16_NO_IO_ERROR
            } else {
                FAT32_NO_IO_ERROR
            };
            for copy in 0..2 {
                let state = layout.raw(&io_error, copy, 1) & !io_bit;
                set_raw(&layout, &mut io_error, copy, 1, state);
            }
            let cases: [(&Vec<u8>, FsError); 3] = [
                (&crossed, FsError::Corrupt),
                (&short, FsError::Corrupt),
                (&io_error, FsError::NeedsCheck),
            ];
            for (bytes, expected) in cases {
                let mut fs = recording(bytes.clone());
                let mut bitmap = [0u8; 16384];
                assert_eq!(fs.recover(&mut bitmap), Err(expected), "{kind:?}");
                assert_eq!(writes(fs.device.ops()), 0);
            }
            // Too small a bitmap.
            let mut fs = recording(dirty.clone());
            let mut bitmap = [0u8; 4];
            assert_eq!(fs.recover(&mut bitmap), Err(FsError::Unsupported));
            assert_eq!(writes(fs.device.ops()), 0);
        }
        // FAT12 has no clean bit to recover.
        let mut fs = recording(Image::new(FatType::Fat12).into_bytes());
        let mut bitmap = [0u8; 1024];
        assert_eq!(fs.recover(&mut bitmap), Err(FsError::Unsupported));
    }

    #[test]
    fn a_crash_during_recovery_leaves_a_volume_that_recovers() {
        for kind in WRITABLE {
            let (bytes, layout) = recovery_image(kind);
            let mut fs = writable(bytes);
            let leaked = fs.allocate_chain(nz(2)).unwrap();
            let mut base = fs.into_device().image().to_vec();
            set_raw(&layout, &mut base, 1, leaked + 5, 0x1234);

            let mut fs = recording(base.clone());
            let mut bitmap = [0u8; 16384];
            fs.recover(&mut bitmap).unwrap();
            let ops = fs.into_device().ops().to_vec();
            let states = for_each_crash_state(&base, &ops, 1 << 12, |point, image| {
                let mut fs = reader(image);
                assert_eq!(read_all(&mut fs, "/KEEP.TXT"), [7u8; 700], "point {point}");
                assert_eq!(read_all(&mut fs, "/DOCS/NOTE.TXT"), b"note");
                let mut fs = recording(image.to_vec());
                let mut bitmap = [0u8; 16384];
                fs.recover(&mut bitmap).unwrap();
                let after = fs.into_device().image().to_vec();
                assert_eq!(layout.copy(&after, 0), layout.copy(&after, 1));
                assert_ne!(layout.entry(&after, 0, 1) & layout.clean_bit(), 0);
                for cluster in [leaked, leaked + 1, leaked + 5] {
                    assert_eq!(layout.entry(&after, 0, cluster), 0);
                }
            });
            assert!(states > 1);
        }
    }
}
