//! Read-only exFAT reader.
//!
//! Mounts an exFAT volume from any 512-byte-block [`BlockDevice`] (usually a
//! [`PartitionDevice`](super::PartitionDevice)) and implements
//! [`FileSystem`]. It follows Microsoft's exFAT specification (revision 1.00
//! of the file system): volumes with 512 to 4096-byte sectors and clusters of
//! up to 32 MiB are read; other revisions are refused as unsupported.
//!
//! Everything read from the disk is treated as untrusted. The main boot
//! region's checksum must match, the boot sector's geometry is checked
//! against the device size, and every cluster number is range-checked. No
//! chain walk can hang: the root directory's chain is bounded by the cluster
//! count and 256 MiB (a loop is reported as corruption), and every other
//! chain is followed only as far as its stored length. Directories are at
//! most 256 MiB, as the specification requires. A file's directory entry set must carry a
//! matching set checksum. Files marked `NoFatChain` are read as one
//! contiguous run of clusters without touching the FAT. Bytes past a file's
//! valid data length read as zeros.
//!
//! At mount the root directory must hold an allocation bitmap and an up-case
//! table. The up-case table's checksum is verified, and its mapping for the
//! first [`UPCASE_CACHED`] code points is kept, so name lookup ignores case
//! for Latin, Greek and Cyrillic letters; other characters must match
//! exactly. The bitmap's size and chain are checked, but its contents are not
//! read: comparing it with what files use is a repair-tool check.
//!
//! A [`Node`]'s `id` is the location of the node's stream extension entry
//! (the root directory is `0`), so a read always uses the size, flags and
//! first cluster stored on the disk. The reader allocates nothing and never
//! writes to the device.

use super::block::BlockDevice;
use super::fs::{DirCursor, DirEntry, FileSystem, FsError, MAX_NAME_LEN, Node, NodeKind};

const SECTOR_SIZE: usize = 512;
const SECTOR_SHIFT: u32 = 9;
const ENTRY_SIZE: usize = 32;
const ENTRIES_PER_SECTOR: u64 = (SECTOR_SIZE / ENTRY_SIZE) as u64;

/// Sectors in the main boot region that the boot checksum covers.
const BOOT_CHECKSUM_SECTORS: u64 = 11;
/// Largest cluster: 32 MiB.
const MAX_CLUSTER_SHIFT: u32 = 25;
/// Largest cluster count; higher values collide with the FAT's markers.
const MAX_CLUSTER_COUNT: u32 = 0xFFFF_FFF5;
/// No directory may be larger than 256 MiB.
const MAX_DIR_BYTES: u64 = 256 << 20;

const FAT_END: u32 = 0xFFFF_FFFF;

const ENTRY_END: u8 = 0x00;
const ENTRY_IN_USE: u8 = 0x80;
const ENTRY_SECONDARY: u8 = 0x40;
const ENTRY_BENIGN: u8 = 0x20;
const ENTRY_BITMAP: u8 = 0x81;
const ENTRY_UPCASE: u8 = 0x82;
const ENTRY_LABEL: u8 = 0x83;
const ENTRY_FILE: u8 = 0x85;
const ENTRY_STREAM: u8 = 0xC0;
const ENTRY_NAME: u8 = 0xC1;

const ATTR_DIRECTORY: u16 = 0x10;
const FLAG_ALLOCATION_POSSIBLE: u8 = 0x01;
const FLAG_NO_FAT_CHAIN: u8 = 0x02;

/// A file's entry set has a stream extension and 1 to 17 name entries, plus
/// any benign secondaries, 18 secondaries at most.
const MIN_SECONDARIES: u8 = 2;
const MAX_SECONDARIES: u8 = 18;
const NAME_UNITS_PER_ENTRY: usize = 15;
const MAX_NAME_UNITS: usize = 255;

/// Code points whose up-case mapping is kept after mount.
pub const UPCASE_CACHED: usize = 0x500;
/// The largest up-case table: one entry per UTF-16 code unit.
const MAX_UPCASE_BYTES: u64 = 0x1_0000 * 2;

/// `Node::id` of the root directory. Any other directory or file is
/// identified by its stream extension entry, which can never be in sector 0.
const ROOT_ID: u64 = 0;

/// A mounted exFAT volume.
pub struct ExfatFileSystem<D: BlockDevice> {
    device: D,
    /// log2 of the cluster size in bytes.
    cluster_shift: u32,
    /// First device block of the FAT in use.
    fat_start: u64,
    /// First device block of the cluster heap.
    heap_start: u64,
    /// One past the last device block of the volume.
    volume_end: u64,
    cluster_count: u32,
    root: Stream,
    dirty: bool,
    upcase: [u16; UPCASE_CACHED],
    /// The last FAT sector read, so chain walks do not re-read it.
    fat_cache: [u8; SECTOR_SIZE],
    fat_cache_lba: Option<u64>,
}

/// A run of data: a file, a directory or a metadata table.
#[derive(Clone, Copy, Debug)]
struct Stream {
    first: u32,
    /// `NoFatChain`: the clusters are consecutive and the FAT is not used.
    contiguous: bool,
    /// Allocated length in bytes.
    length: u64,
    /// Bytes past this read as zeros.
    valid: u64,
}

/// The last sector read while listing a directory.
struct SectorCache {
    lba: Option<u64>,
    data: [u8; SECTOR_SIZE],
}

impl SectorCache {
    const fn new() -> Self {
        Self {
            lba: None,
            data: [0; SECTOR_SIZE],
        }
    }
}

/// A directory entry and where it is on the device.
struct RawEntry {
    bytes: [u8; ENTRY_SIZE],
    lba: u64,
    index: u64,
}

impl<D: BlockDevice> ExfatFileSystem<D> {
    /// Validate the main boot region of `device` and mount it read-only.
    pub fn mount(mut device: D) -> Result<Self, FsError> {
        if device.block_size_bytes() as usize != SECTOR_SIZE {
            return Err(FsError::Unsupported);
        }
        let mut boot = [0u8; SECTOR_SIZE];
        device.read_blocks(0, 1, &mut boot)?;
        if boot[0..3] != [0xEB, 0x76, 0x90] || &boot[3..11] != b"EXFAT   " {
            return Err(FsError::NotThisFormat);
        }
        if boot[510..512] != [0x55, 0xAA] || boot[11..64].iter().any(|&byte| byte != 0) {
            return Err(FsError::Corrupt);
        }
        // Only the major revision changes the on-disk layout.
        if boot[105] != 1 {
            return Err(FsError::Unsupported);
        }
        let sector_shift = u32::from(boot[108]);
        if !(9..=12).contains(&sector_shift) {
            return Err(FsError::Corrupt);
        }
        let cluster_shift = sector_shift + u32::from(boot[109]);
        if cluster_shift > MAX_CLUSTER_SHIFT {
            return Err(FsError::Corrupt);
        }
        // Device blocks per exFAT sector, as a shift.
        let blocks_shift = sector_shift - SECTOR_SHIFT;
        let fat_count = boot[110];
        let volume_flags = le_u16(&boot, 106);
        let active_fat = u64::from(volume_flags & 1);
        if !(1..=2).contains(&fat_count) || active_fat >= u64::from(fat_count) {
            return Err(FsError::Corrupt);
        }

        let volume_length = le_u64(&boot, 72);
        let fat_offset = u64::from(le_u32(&boot, 80));
        let fat_length = u64::from(le_u32(&boot, 84));
        let heap_offset = u64::from(le_u32(&boot, 88));
        let cluster_count = le_u32(&boot, 92);
        let root_cluster = le_u32(&boot, 96);

        // A volume is at least 1 MiB and must fit on the device.
        if volume_length < (1 << 20) >> sector_shift {
            return Err(FsError::Corrupt);
        }
        let volume_end = volume_length
            .checked_mul(1 << blocks_shift)
            .ok_or(FsError::Corrupt)?;
        if volume_end > device.block_count() {
            return Err(FsError::Corrupt);
        }
        // Every term below is at most 2^32, so the sums cannot overflow.
        let fat_end = fat_offset + fat_length * u64::from(fat_count);
        if fat_offset < 24 || fat_length == 0 || fat_end > heap_offset {
            return Err(FsError::Corrupt);
        }
        if cluster_count == 0 || cluster_count > MAX_CLUSTER_COUNT {
            return Err(FsError::Corrupt);
        }
        let heap_sectors = u64::from(cluster_count) << (cluster_shift - sector_shift);
        if heap_offset + heap_sectors > volume_length {
            return Err(FsError::Corrupt);
        }
        // The FAT needs an entry for every cluster plus the two reserved ones.
        if fat_length << sector_shift < (u64::from(cluster_count) + 2) * 4 {
            return Err(FsError::Corrupt);
        }
        if !valid_cluster(root_cluster, cluster_count) {
            return Err(FsError::Corrupt);
        }

        // Sectors 0-10 are summed, and sector 11 repeats the sum.
        let mut checksum = 0u32;
        let mut sector = [0u8; SECTOR_SIZE];
        for block in 0..BOOT_CHECKSUM_SECTORS << blocks_shift {
            device.read_blocks(block, 1, &mut sector)?;
            for (index, &byte) in sector.iter().enumerate() {
                // VolumeFlags and PercentInUse change without the checksum.
                if block == 0 && matches!(index, 106 | 107 | 112) {
                    continue;
                }
                checksum = checksum.rotate_right(1).wrapping_add(u32::from(byte));
            }
        }
        let checksum_start = BOOT_CHECKSUM_SECTORS << blocks_shift;
        for block in checksum_start..checksum_start + (1 << blocks_shift) {
            device.read_blocks(block, 1, &mut sector)?;
            if sector
                .as_chunks::<4>()
                .0
                .iter()
                .any(|word| u32::from_le_bytes(*word) != checksum)
            {
                return Err(FsError::Corrupt);
            }
        }

        let mut upcase = [0u16; UPCASE_CACHED];
        for (code, slot) in upcase.iter_mut().enumerate() {
            *slot = code as u16;
        }
        let mut fs = Self {
            device,
            cluster_shift,
            fat_start: (fat_offset + active_fat * fat_length) << blocks_shift,
            heap_start: heap_offset << blocks_shift,
            volume_end,
            cluster_count,
            root: Stream {
                first: root_cluster,
                contiguous: false,
                length: 0,
                valid: 0,
            },
            dirty: volume_flags & 2 != 0,
            upcase,
            fat_cache: [0; SECTOR_SIZE],
            fat_cache_lba: None,
        };
        fs.root.length = fs.root_length()?;
        fs.root.valid = fs.root.length;
        fs.check_root_metadata(fat_count)?;
        Ok(fs)
    }

    /// Number of clusters in the cluster heap.
    pub const fn cluster_count(&self) -> u32 {
        self.cluster_count
    }

    /// Whether the volume was not cleanly unmounted. Its metadata may be
    /// inconsistent; the reader still checks everything it reads.
    pub const fn is_dirty(&self) -> bool {
        self.dirty
    }

    /// Give the device back.
    pub fn into_device(self) -> D {
        self.device
    }

    fn cluster_bytes(&self) -> u64 {
        1 << self.cluster_shift
    }

    fn cluster_lba(&self, cluster: u32) -> u64 {
        self.heap_start + (u64::from(cluster - 2) << (self.cluster_shift - SECTOR_SHIFT))
    }

    /// The cluster after `cluster` in its chain, or `None` at the end.
    fn next_cluster(&mut self, cluster: u32) -> Result<Option<u32>, FsError> {
        let offset = u64::from(cluster) * 4;
        let lba = self.fat_start + offset / SECTOR_SIZE as u64;
        if self.fat_cache_lba != Some(lba) {
            self.fat_cache_lba = None;
            self.device.read_blocks(lba, 1, &mut self.fat_cache)?;
            self.fat_cache_lba = Some(lba);
        }
        let value = le_u32(&self.fat_cache, (offset % SECTOR_SIZE as u64) as usize);
        if value == FAT_END {
            return Ok(None);
        }
        // Free, reserved and bad-cluster (0xFFFFFFF7) markers, and anything
        // past the last cluster, cannot appear inside a chain.
        if !valid_cluster(value, self.cluster_count) {
            return Err(FsError::Corrupt);
        }
        Ok(Some(value))
    }

    /// The root directory's length, found by walking its chain.
    fn root_length(&mut self) -> Result<u64, FsError> {
        let max_clusters = u64::from(self.cluster_count).min(MAX_DIR_BYTES >> self.cluster_shift);
        let mut clusters = 1;
        let mut cluster = self.root.first;
        while let Some(next) = self.next_cluster(cluster)? {
            clusters += 1;
            if clusters > max_clusters.max(1) {
                return Err(FsError::Corrupt);
            }
            cluster = next;
        }
        Ok(clusters << self.cluster_shift)
    }

    /// Whether `stream` lies inside the cluster heap. Its chain is checked
    /// only as far as it is read.
    fn stream_fits(&self, stream: &Stream) -> bool {
        if stream.valid > stream.length {
            return false;
        }
        if stream.length == 0 {
            return true;
        }
        let clusters = stream.length.div_ceil(self.cluster_bytes());
        if !valid_cluster(stream.first, self.cluster_count)
            || clusters > u64::from(self.cluster_count)
        {
            return false;
        }
        // The last cluster of a contiguous run must be in the heap too.
        !stream.contiguous
            || u64::from(stream.first) + clusters <= u64::from(self.cluster_count) + 2
    }

    /// The cluster holding byte `index << cluster_shift` of `stream`.
    ///
    /// `hint` caches the last cluster found as `(index + 1) << 32 | cluster`
    /// (0 when empty), so reading forward follows one link per cluster.
    fn stream_cluster(
        &mut self,
        stream: &Stream,
        index: u64,
        hint: &mut u64,
    ) -> Result<u32, FsError> {
        if index >= stream.length.div_ceil(self.cluster_bytes()) {
            return Err(FsError::Corrupt);
        }
        let cluster = if stream.contiguous {
            // `stream_fits` checked the whole run against the heap.
            stream.first + index as u32
        } else {
            let hint_index = (*hint >> 32).wrapping_sub(1);
            let hint_cluster = *hint as u32;
            let known = *hint != 0 && valid_cluster(hint_cluster, self.cluster_count);
            if known && hint_index == index {
                hint_cluster
            } else if known && hint_index.wrapping_add(1) == index {
                self.next_cluster(hint_cluster)?.ok_or(FsError::Corrupt)?
            } else {
                // `index` is below the stream's cluster count, which is at
                // most the heap's, so this walk is bounded.
                let mut cluster = stream.first;
                for _ in 0..index {
                    cluster = self.next_cluster(cluster)?.ok_or(FsError::Corrupt)?;
                }
                cluster
            }
        };
        *hint = ((index + 1) << 32) | u64::from(cluster);
        Ok(cluster)
    }

    /// Copy bytes of `stream` from `offset` into `buffer`, which must lie
    /// inside the stream's length.
    fn read_stream(
        &mut self,
        stream: &Stream,
        offset: u64,
        buffer: &mut [u8],
        hint: &mut u64,
    ) -> Result<(), FsError> {
        let mut position = offset;
        let mut copied = 0;
        let mut sector = [0u8; SECTOR_SIZE];
        while copied < buffer.len() {
            let cluster = self.stream_cluster(stream, position >> self.cluster_shift, hint)?;
            let within_cluster = position & (self.cluster_bytes() - 1);
            let lba = self.cluster_lba(cluster) + within_cluster / SECTOR_SIZE as u64;
            self.device.read_blocks(lba, 1, &mut sector)?;
            let within_sector = (position % SECTOR_SIZE as u64) as usize;
            let take = (SECTOR_SIZE - within_sector).min(buffer.len() - copied);
            buffer[copied..copied + take]
                .copy_from_slice(&sector[within_sector..within_sector + take]);
            copied += take;
            position += take as u64;
        }
        Ok(())
    }

    /// Directory entry `slot` of `dir`, or `None` past its end.
    fn dir_entry(
        &mut self,
        dir: &Stream,
        slot: u64,
        hint: &mut u64,
        cache: &mut SectorCache,
    ) -> Result<Option<RawEntry>, FsError> {
        let offset = slot
            .checked_mul(ENTRY_SIZE as u64)
            .ok_or(FsError::Corrupt)?;
        if offset >= dir.length {
            return Ok(None);
        }
        let cluster = self.stream_cluster(dir, offset >> self.cluster_shift, hint)?;
        let within_cluster = offset & (self.cluster_bytes() - 1);
        let lba = self.cluster_lba(cluster) + within_cluster / SECTOR_SIZE as u64;
        if cache.lba != Some(lba) {
            cache.lba = None;
            self.device.read_blocks(lba, 1, &mut cache.data)?;
            cache.lba = Some(lba);
        }
        let index = slot % ENTRIES_PER_SECTOR;
        let start = index as usize * ENTRY_SIZE;
        let mut bytes = [0u8; ENTRY_SIZE];
        bytes.copy_from_slice(&cache.data[start..start + ENTRY_SIZE]);
        Ok(Some(RawEntry { bytes, lba, index }))
    }

    /// Find and check the allocation bitmap and up-case table in the root
    /// directory, and keep the start of the up-case mapping.
    fn check_root_metadata(&mut self, fat_count: u8) -> Result<(), FsError> {
        let root = self.root;
        let mut cache = SectorCache::new();
        let mut hint = 0;
        let mut bitmaps = 0u8;
        let mut upcase = None;
        let mut slot = 0;
        while let Some(entry) = self.dir_entry(&root, slot, &mut hint, &mut cache)? {
            slot += 1;
            let raw = &entry.bytes;
            match raw[0] {
                ENTRY_END => break,
                ENTRY_BITMAP => {
                    // With two FATs (TexFAT), each has its own bitmap.
                    let which = raw[1] & 1;
                    if which >= fat_count || bitmaps & (1 << which) != 0 {
                        return Err(FsError::Corrupt);
                    }
                    bitmaps |= 1 << which;
                    let bitmap = Stream {
                        first: le_u32(raw, 20),
                        contiguous: false,
                        length: le_u64(raw, 24),
                        valid: 0,
                    };
                    if bitmap.length < u64::from(self.cluster_count).div_ceil(8)
                        || !self.stream_fits(&bitmap)
                    {
                        return Err(FsError::Corrupt);
                    }
                    // Its chain must be as long as its data.
                    let last = (bitmap.length - 1) >> self.cluster_shift;
                    let mut bitmap_hint = 0;
                    for index in 0..=last {
                        self.stream_cluster(&bitmap, index, &mut bitmap_hint)?;
                    }
                }
                ENTRY_UPCASE => {
                    if upcase.is_some() {
                        return Err(FsError::Corrupt);
                    }
                    upcase = Some((
                        Stream {
                            first: le_u32(raw, 20),
                            contiguous: false,
                            length: le_u64(raw, 24),
                            valid: 0,
                        },
                        le_u32(raw, 4),
                    ));
                }
                _ => {}
            }
        }
        if bitmaps != (1 << fat_count) - 1 {
            return Err(FsError::Corrupt);
        }
        let (table, checksum) = upcase.ok_or(FsError::Corrupt)?;
        self.load_upcase(&table, checksum)
    }

    /// Verify the up-case table's checksum and keep the mapping of the first
    /// [`UPCASE_CACHED`] code points.
    fn load_upcase(&mut self, table: &Stream, expected: u32) -> Result<(), FsError> {
        if table.length == 0
            || table.length > MAX_UPCASE_BYTES
            || !table.length.is_multiple_of(2)
            || !self.stream_fits(table)
        {
            return Err(FsError::Corrupt);
        }
        let mut checksum = 0u32;
        // The table is compressed: 0xFFFF followed by a count skips that many
        // code points, which map to themselves.
        let mut code = 0usize;
        let mut skip_next = false;
        let mut hint = 0;
        let mut chunk = [0u8; SECTOR_SIZE];
        let mut offset = 0;
        while offset < table.length {
            let take = (table.length - offset).min(SECTOR_SIZE as u64) as usize;
            self.read_stream(table, offset, &mut chunk[..take], &mut hint)?;
            for &byte in &chunk[..take] {
                checksum = checksum.rotate_right(1).wrapping_add(u32::from(byte));
            }
            for pair in chunk[..take].as_chunks::<2>().0 {
                let value = u16::from_le_bytes(*pair);
                if skip_next {
                    code = code.saturating_add(usize::from(value));
                    skip_next = false;
                } else if value == 0xFFFF {
                    skip_next = true;
                } else {
                    if let Some(slot) = self.upcase.get_mut(code) {
                        *slot = value;
                    }
                    code = code.saturating_add(1);
                }
            }
            offset += take as u64;
        }
        if checksum != expected {
            return Err(FsError::Corrupt);
        }
        Ok(())
    }

    /// The stream extension entry that `id` points at.
    fn stream_at(&mut self, id: u64) -> Result<Stream, FsError> {
        if id == ROOT_ID {
            return Ok(self.root);
        }
        let lba = id / ENTRIES_PER_SECTOR;
        let index = (id % ENTRIES_PER_SECTOR) as usize;
        if lba < self.heap_start || lba >= self.volume_end {
            return Err(FsError::Corrupt);
        }
        let mut sector = [0u8; SECTOR_SIZE];
        self.device.read_blocks(lba, 1, &mut sector)?;
        let raw = &sector[index * ENTRY_SIZE..(index + 1) * ENTRY_SIZE];
        if raw[0] != ENTRY_STREAM {
            return Err(FsError::Corrupt);
        }
        self.parse_stream(raw)
    }

    /// Read and check the fields of a stream extension entry.
    fn parse_stream(&self, raw: &[u8]) -> Result<Stream, FsError> {
        let flags = raw[1];
        let stream = Stream {
            first: le_u32(raw, 20),
            contiguous: flags & FLAG_NO_FAT_CHAIN != 0,
            length: le_u64(raw, 24),
            valid: le_u64(raw, 8),
        };
        if flags & FLAG_ALLOCATION_POSSIBLE == 0 && stream.length != 0 {
            return Err(FsError::Corrupt);
        }
        if !self.stream_fits(&stream) {
            return Err(FsError::Corrupt);
        }
        Ok(stream)
    }

    fn dir_stream(&mut self, dir: &Node) -> Result<Stream, FsError> {
        if dir.kind != NodeKind::Directory {
            return Err(FsError::NotADirectory);
        }
        let stream = self.stream_at(dir.id)?;
        check_dir_stream(&stream, self.cluster_bytes())?;
        Ok(stream)
    }

    /// Read the file entry set whose primary entry is at `slot`. Returns the
    /// entry, or `None` for one whose name cannot be shown, and the number of
    /// slots the set uses.
    fn read_file_set(
        &mut self,
        dir: &Stream,
        slot: u64,
        primary: &[u8; ENTRY_SIZE],
        hint: &mut u64,
        cache: &mut SectorCache,
    ) -> Result<(Option<DirEntry>, u64), FsError> {
        let secondaries = primary[1];
        if !(MIN_SECONDARIES..=MAX_SECONDARIES).contains(&secondaries) {
            return Err(FsError::Corrupt);
        }
        let mut checksum = 0u16;
        for (index, &byte) in primary.iter().enumerate() {
            // The set checksum field itself is not summed.
            if index != 2 && index != 3 {
                checksum = checksum.rotate_right(1).wrapping_add(u16::from(byte));
            }
        }
        let mut stream = None;
        let mut stream_id = 0;
        let mut name_len = 0usize;
        let mut name_entries = 0u8;
        let mut units = [0u16; MAX_NAME_UNITS + NAME_UNITS_PER_ENTRY];
        for number in 1..=secondaries {
            // A set that runs past the end of its directory is truncated.
            let entry = self
                .dir_entry(dir, slot + u64::from(number), hint, cache)?
                .ok_or(FsError::Corrupt)?;
            let raw = &entry.bytes;
            for &byte in raw {
                checksum = checksum.rotate_right(1).wrapping_add(u16::from(byte));
            }
            let kind = raw[0];
            if kind & ENTRY_IN_USE == 0 || kind & ENTRY_SECONDARY == 0 {
                return Err(FsError::Corrupt);
            }
            if number == 1 {
                if kind != ENTRY_STREAM {
                    return Err(FsError::Corrupt);
                }
                name_len = usize::from(raw[3]);
                name_entries = name_len.div_ceil(NAME_UNITS_PER_ENTRY) as u8;
                if name_len == 0 || secondaries < 1 + name_entries {
                    return Err(FsError::Corrupt);
                }
                stream = Some(self.parse_stream(raw)?);
                stream_id = entry
                    .lba
                    .checked_mul(ENTRIES_PER_SECTOR)
                    .ok_or(FsError::Corrupt)?
                    + entry.index;
            } else if number <= 1 + name_entries {
                if kind != ENTRY_NAME {
                    return Err(FsError::Corrupt);
                }
                let base = usize::from(number - 2) * NAME_UNITS_PER_ENTRY;
                for (unit, pair) in units[base..base + NAME_UNITS_PER_ENTRY]
                    .iter_mut()
                    .zip(raw[2..].as_chunks::<2>().0)
                {
                    *unit = u16::from_le_bytes(*pair);
                }
            } else if kind & ENTRY_BENIGN == 0 {
                // A critical secondary this reader does not know.
                return Err(FsError::Unsupported);
            }
        }
        if checksum != le_u16(primary, 2) {
            return Err(FsError::Corrupt);
        }
        let stream = stream.ok_or(FsError::Corrupt)?;
        let used = 1 + u64::from(secondaries);

        let node = if le_u16(primary, 4) & ATTR_DIRECTORY != 0 {
            check_dir_stream(&stream, self.cluster_bytes())?;
            Node {
                kind: NodeKind::Directory,
                size: 0,
                id: stream_id,
            }
        } else {
            Node {
                kind: NodeKind::File,
                size: stream.length,
                id: stream_id,
            }
        };
        let mut name = [0u8; MAX_NAME_LEN];
        let Some(len) = utf16_to_utf8(&units[..name_len], &mut name)? else {
            // Longer than a `DirEntry` can hold in UTF-8.
            return Ok((None, used));
        };
        Ok((DirEntry::new(node, &name[..len]), used))
    }

    fn upcase(&self, ch: char) -> u32 {
        let code = ch as u32;
        match self.upcase.get(code as usize) {
            Some(&mapped) => u32::from(mapped),
            None => code,
        }
    }
}

impl<D: BlockDevice> FileSystem for ExfatFileSystem<D> {
    fn root(&self) -> Node {
        Node {
            kind: NodeKind::Directory,
            size: 0,
            id: ROOT_ID,
        }
    }

    fn read_dir(
        &mut self,
        dir: &Node,
        cursor: &mut DirCursor,
    ) -> Result<Option<DirEntry>, FsError> {
        let stream = self.dir_stream(dir)?;
        let in_root = dir.id == ROOT_ID;
        let mut cache = SectorCache::new();
        let mut hint = cursor.hint;
        let result = loop {
            let Some(entry) = self.dir_entry(&stream, cursor.position, &mut hint, &mut cache)?
            else {
                break None;
            };
            let raw = entry.bytes;
            let kind = raw[0];
            if kind == ENTRY_END {
                break None;
            }
            if kind & ENTRY_IN_USE == 0 {
                // Deleted or unused.
                cursor.position += 1;
                continue;
            }
            match kind {
                ENTRY_FILE => {
                    let (entry, used) =
                        self.read_file_set(&stream, cursor.position, &raw, &mut hint, &mut cache)?;
                    cursor.position += used;
                    match entry {
                        Some(entry) => break Some(entry),
                        None => continue,
                    }
                }
                ENTRY_BITMAP | ENTRY_UPCASE | ENTRY_LABEL if in_root => {}
                _ if kind & ENTRY_SECONDARY != 0 => return Err(FsError::Corrupt),
                ENTRY_BITMAP | ENTRY_UPCASE | ENTRY_LABEL => return Err(FsError::Corrupt),
                _ if kind & ENTRY_BENIGN == 0 => return Err(FsError::Unsupported),
                // A benign primary (volume GUID, padding) and its secondaries.
                _ => cursor.position += u64::from(raw[1]),
            }
            cursor.position += 1;
        };
        cursor.hint = hint;
        Ok(result)
    }

    fn read(&mut self, file: &Node, offset: u64, buffer: &mut [u8]) -> Result<usize, FsError> {
        if file.kind != NodeKind::File {
            return Err(FsError::NotAFile);
        }
        if offset >= file.size || buffer.is_empty() {
            return Ok(0);
        }
        let stream = self.stream_at(file.id)?;
        if stream.length != file.size {
            return Err(FsError::Corrupt);
        }
        let wanted = buffer
            .len()
            .min((file.size - offset).min(usize::MAX as u64) as usize);
        let from_disk = if offset < stream.valid {
            (stream.valid - offset).min(wanted as u64) as usize
        } else {
            0
        };
        let mut hint = 0;
        self.read_stream(&stream, offset, &mut buffer[..from_disk], &mut hint)?;
        buffer[from_disk..wanted].fill(0);
        Ok(wanted)
    }

    /// exFAT names are case-insensitive through the volume's up-case table.
    /// Code points past [`UPCASE_CACHED`] must match exactly.
    fn name_matches(&self, stored: &[u8], wanted: &[u8]) -> bool {
        let (Ok(stored), Ok(wanted)) = (core::str::from_utf8(stored), core::str::from_utf8(wanted))
        else {
            return stored == wanted;
        };
        let mut left = stored.chars();
        let mut right = wanted.chars();
        loop {
            match (left.next(), right.next()) {
                (None, None) => return true,
                (Some(a), Some(b)) if self.upcase(a) == self.upcase(b) => {}
                _ => return false,
            }
        }
    }
}

/// A directory's length must be a whole number of clusters, at most 256 MiB,
/// and all of it valid.
fn check_dir_stream(stream: &Stream, cluster_bytes: u64) -> Result<(), FsError> {
    if stream.length == 0
        || stream.length > MAX_DIR_BYTES
        || !stream.length.is_multiple_of(cluster_bytes)
        || stream.valid != stream.length
    {
        return Err(FsError::Corrupt);
    }
    Ok(())
}

/// Encode UTF-16 `units` as UTF-8. Unpaired surrogates become `?`. Returns
/// `None` when the result does not fit in `out`, and an error for names the
/// interface cannot carry (`/`, NUL, `.` and `..`).
fn utf16_to_utf8(units: &[u16], out: &mut [u8; MAX_NAME_LEN]) -> Result<Option<usize>, FsError> {
    let mut written = 0;
    for decoded in core::char::decode_utf16(units.iter().copied()) {
        let ch = decoded.unwrap_or('?');
        if ch == '/' || ch == '\0' {
            return Err(FsError::Corrupt);
        }
        let mut buf = [0u8; 4];
        let bytes = ch.encode_utf8(&mut buf).as_bytes();
        let Some(slot) = out.get_mut(written..written + bytes.len()) else {
            return Ok(None);
        };
        slot.copy_from_slice(bytes);
        written += bytes.len();
    }
    if matches!(&out[..written], b"." | b"..") {
        return Err(FsError::Corrupt);
    }
    Ok(Some(written))
}

const fn valid_cluster(cluster: u32, cluster_count: u32) -> bool {
    // Clusters 0 and 1 are reserved; data clusters are 2..cluster_count+2.
    cluster >= 2 && (cluster as u64) < cluster_count as u64 + 2
}

fn le_u16(bytes: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes([bytes[offset], bytes[offset + 1]])
}

fn le_u32(bytes: &[u8], offset: usize) -> u32 {
    let mut value = [0u8; 4];
    value.copy_from_slice(&bytes[offset..offset + 4]);
    u32::from_le_bytes(value)
}

fn le_u64(bytes: &[u8], offset: usize) -> u64 {
    let mut value = [0u8; 8];
    value.copy_from_slice(&bytes[offset..offset + 8]);
    u64::from_le_bytes(value)
}

#[cfg(test)]
pub(crate) mod tests {
    extern crate std;

    use super::*;
    use crate::storage::block::{BlockError, BlockRange};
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
            panic!("the exFAT reader must never write");
        }
    }

    fn put_u16(bytes: &mut [u8], offset: usize, value: u16) {
        bytes[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
    }

    fn put_u32(bytes: &mut [u8], offset: usize, value: u32) {
        bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
    }

    fn put_u64(bytes: &mut [u8], offset: usize, value: u64) {
        bytes[offset..offset + 8].copy_from_slice(&value.to_le_bytes());
    }

    /// The up-case mapping the test images use: ASCII, Latin-1 and Cyrillic
    /// lowercase letters map to uppercase.
    fn upcase_of(code: u16) -> u16 {
        match code {
            0x61..=0x7A | 0xE0..=0xF6 | 0xF8..=0xFE | 0x430..=0x44F => code - 0x20,
            _ => code,
        }
    }

    /// The up-case table, compressed the way `mkfs.exfat` does it: runs of
    /// code points that map to themselves become 0xFFFF and a count.
    fn upcase_table() -> Vec<u8> {
        let mut units = Vec::new();
        let mut code = 0u32;
        while code < 0x1_0000 {
            let mut run = 0;
            while code + run < 0x1_0000 && upcase_of((code + run) as u16) == (code + run) as u16 {
                run += 1;
            }
            if run > 2 {
                units.push(0xFFFF);
                units.push(run.min(0xFFFE) as u16);
                code += run.min(0xFFFE);
            } else {
                units.push(upcase_of(code as u16));
                code += 1;
            }
        }
        units.iter().flat_map(|unit| unit.to_le_bytes()).collect()
    }

    fn sum32(bytes: &[u8]) -> u32 {
        bytes.iter().fold(0u32, |sum, &byte| {
            sum.rotate_right(1).wrapping_add(u32::from(byte))
        })
    }

    #[derive(Clone)]
    struct TestDir {
        clusters: Vec<u32>,
        next_slot: usize,
    }

    /// A small exFAT volume laid out the way `mkfs.exfat` does: boot region,
    /// one FAT, then the allocation bitmap, the up-case table and the root
    /// directory at the start of the cluster heap.
    pub(crate) struct Image {
        bytes: Vec<u8>,
        sector_shift: u32,
        cluster_shift: u32,
        fat_offset: usize,
        heap_offset: usize,
        cluster_count: u32,
        next_cluster: u32,
        bitmap: Vec<u32>,
        dirs: Vec<TestDir>,
    }

    pub(crate) const ROOT: usize = 0;

    impl Image {
        pub(crate) fn new() -> Self {
            Self::with(9, 9, 1 << 20)
        }

        fn with(sector_shift: u32, cluster_shift: u32, volume_bytes: usize) -> Self {
            let sector = 1usize << sector_shift;
            let max_clusters = volume_bytes >> cluster_shift;
            let fat_offset = 24 * sector;
            let fat_bytes = ((max_clusters + 2) * 4).div_ceil(sector) * sector;
            let heap_offset = (fat_offset + fat_bytes).next_multiple_of(1 << cluster_shift);
            let cluster_count = ((volume_bytes - heap_offset) >> cluster_shift) as u32;
            let mut image = Self {
                bytes: vec![0; volume_bytes],
                sector_shift,
                cluster_shift,
                fat_offset,
                heap_offset,
                cluster_count,
                next_cluster: 2,
                bitmap: Vec::new(),
                dirs: Vec::new(),
            };
            image.set_fat(0, 0xFFFF_FFF8);
            image.set_fat(1, FAT_END);

            let bitmap_len = (cluster_count as usize).div_ceil(8);
            image.bitmap = image.alloc_chain(bitmap_len.div_ceil(1 << cluster_shift).max(1));
            let table = upcase_table();
            let upcase = image.alloc_chain(table.len().div_ceil(1 << cluster_shift));
            image.write_data(&upcase, &table);
            let root = image.alloc_chain(4);
            image.dirs.push(TestDir {
                clusters: root.clone(),
                next_slot: 0,
            });

            let mut entry = [0u8; 32];
            entry[0] = ENTRY_BITMAP;
            put_u32(&mut entry, 20, image.bitmap[0]);
            put_u64(&mut entry, 24, bitmap_len as u64);
            image.append(ROOT, entry);
            let mut entry = [0u8; 32];
            entry[0] = ENTRY_UPCASE;
            put_u32(&mut entry, 4, sum32(&table));
            put_u32(&mut entry, 20, upcase[0]);
            put_u64(&mut entry, 24, table.len() as u64);
            image.append(ROOT, entry);

            let boot = &mut image.bytes[..512];
            boot[0..3].copy_from_slice(&[0xEB, 0x76, 0x90]);
            boot[3..11].copy_from_slice(b"EXFAT   ");
            put_u64(boot, 72, (volume_bytes >> sector_shift) as u64);
            put_u32(boot, 80, (fat_offset >> sector_shift) as u32);
            put_u32(boot, 84, (fat_bytes >> sector_shift) as u32);
            put_u32(boot, 88, (heap_offset >> sector_shift) as u32);
            put_u32(boot, 92, cluster_count);
            put_u32(boot, 96, root[0]);
            put_u32(boot, 100, 0x1234_5678);
            put_u16(boot, 104, 0x0100);
            boot[108] = sector_shift as u8;
            boot[109] = (cluster_shift - sector_shift) as u8;
            boot[110] = 1;
            boot[111] = 0x80;
            boot[510] = 0x55;
            boot[511] = 0xAA;
            for number in 1..=8 {
                let end = (number + 1) * sector;
                image.bytes[end - 4..end].copy_from_slice(&[0, 0, 0x55, 0xAA]);
            }
            image.seal();
            image
        }

        fn sector(&self) -> usize {
            1 << self.sector_shift
        }

        fn cluster_bytes(&self) -> usize {
            1 << self.cluster_shift
        }

        fn boot(&mut self) -> &mut [u8] {
            &mut self.bytes[..512]
        }

        /// Recompute the boot checksum after editing the boot region.
        fn seal(&mut self) {
            let sector = self.sector();
            let mut sum = 0u32;
            for (index, &byte) in self.bytes[..11 * sector].iter().enumerate() {
                if !matches!(index, 106 | 107 | 112) {
                    sum = sum.rotate_right(1).wrapping_add(u32::from(byte));
                }
            }
            for word in self.bytes[11 * sector..12 * sector].chunks_mut(4) {
                word.copy_from_slice(&sum.to_le_bytes());
            }
        }

        fn set_fat(&mut self, cluster: u32, value: u32) {
            let offset = self.fat_offset + cluster as usize * 4;
            put_u32(&mut self.bytes, offset, value);
        }

        fn mark_used(&mut self, cluster: u32) {
            let bit = (cluster - 2) as usize;
            let offset = self.cluster_offset(self.bitmap[0]) + bit / 8;
            self.bytes[offset] |= 1 << (bit % 8);
        }

        /// Take `count` free clusters in a row, without linking them.
        fn take(&mut self, count: usize) -> Vec<u32> {
            let first = self.next_cluster;
            self.next_cluster += count as u32;
            assert!(self.next_cluster <= self.cluster_count + 2, "image is full");
            let clusters: Vec<u32> = (first..self.next_cluster).collect();
            if !self.bitmap.is_empty() {
                for &cluster in &clusters {
                    self.mark_used(cluster);
                }
            }
            clusters
        }

        fn chain(&mut self, clusters: &[u32]) {
            for pair in clusters.windows(2) {
                self.set_fat(pair[0], pair[1]);
            }
            if let Some(&last) = clusters.last() {
                self.set_fat(last, FAT_END);
            }
        }

        fn alloc_chain(&mut self, count: usize) -> Vec<u32> {
            let clusters = self.take(count);
            self.chain(&clusters);
            clusters
        }

        fn cluster_offset(&self, cluster: u32) -> usize {
            self.heap_offset + ((cluster - 2) as usize) * self.cluster_bytes()
        }

        fn write_data(&mut self, clusters: &[u32], data: &[u8]) {
            let size = self.cluster_bytes();
            for (&cluster, chunk) in clusters.iter().zip(data.chunks(size)) {
                let start = self.cluster_offset(cluster);
                self.bytes[start..start + chunk.len()].copy_from_slice(chunk);
            }
        }

        /// Byte offset of directory slot `slot` of `dir`.
        fn slot_offset(&self, dir: usize, slot: usize) -> usize {
            let per_cluster = self.cluster_bytes() / 32;
            let cluster = self.dirs[dir].clusters[slot / per_cluster];
            self.cluster_offset(cluster) + (slot % per_cluster) * 32
        }

        fn entry(&mut self, dir: usize, slot: usize) -> &mut [u8] {
            let offset = self.slot_offset(dir, slot);
            &mut self.bytes[offset..offset + 32]
        }

        /// Write a raw entry into the next free slot of `dir`, and return the
        /// slot.
        fn append(&mut self, dir: usize, raw: [u8; 32]) -> usize {
            let slot = self.dirs[dir].next_slot;
            self.dirs[dir].next_slot += 1;
            self.entry(dir, slot).copy_from_slice(&raw);
            slot
        }

        /// Write a file entry set and return its first slot.
        fn add_set(
            &mut self,
            dir: usize,
            name: &[u16],
            attributes: u16,
            stream: Stream,
            extra: &[[u8; 32]],
        ) -> usize {
            let mut set = Vec::new();
            let name_entries = name.len().div_ceil(15);
            let mut file = [0u8; 32];
            file[0] = ENTRY_FILE;
            file[1] = (1 + name_entries + extra.len()) as u8;
            put_u16(&mut file, 4, attributes);
            set.push(file);
            let mut stream_entry = [0u8; 32];
            stream_entry[0] = ENTRY_STREAM;
            stream_entry[1] = FLAG_ALLOCATION_POSSIBLE
                | if stream.contiguous {
                    FLAG_NO_FAT_CHAIN
                } else {
                    0
                };
            stream_entry[3] = name.len() as u8;
            let hash = name.iter().fold(0u16, |hash, &unit| {
                let unit = upcase_of(unit);
                let hash = hash.rotate_right(1).wrapping_add(unit & 0xFF);
                hash.rotate_right(1).wrapping_add(unit >> 8)
            });
            put_u16(&mut stream_entry, 4, hash);
            put_u64(&mut stream_entry, 8, stream.valid);
            put_u32(&mut stream_entry, 20, stream.first);
            put_u64(&mut stream_entry, 24, stream.length);
            set.push(stream_entry);
            for part in name.chunks(15) {
                let mut entry = [0u8; 32];
                entry[0] = ENTRY_NAME;
                for (index, &unit) in part.iter().enumerate() {
                    put_u16(&mut entry, 2 + index * 2, unit);
                }
                set.push(entry);
            }
            set.extend_from_slice(extra);
            let checksum = set.iter().flatten().enumerate().fold(0u16, |sum, (i, &b)| {
                if i == 2 || i == 3 {
                    sum
                } else {
                    sum.rotate_right(1).wrapping_add(u16::from(b))
                }
            });
            put_u16(&mut set[0], 2, checksum);
            let first = self.dirs[dir].next_slot;
            for entry in set {
                self.append(dir, entry);
            }
            first
        }

        /// Store `data` in new clusters: one run with `NoFatChain` when
        /// `contiguous`, otherwise a FAT chain that visits them in `order`.
        fn store(&mut self, data: &[u8], contiguous: bool, reversed: bool) -> Stream {
            let count = data.len().div_ceil(self.cluster_bytes());
            let mut clusters = self.take(count);
            if reversed {
                clusters.reverse();
            }
            if !contiguous {
                self.chain(&clusters);
            }
            self.write_data(&clusters, data);
            Stream {
                first: clusters.first().copied().unwrap_or(0),
                contiguous,
                length: data.len() as u64,
                valid: data.len() as u64,
            }
        }

        pub(crate) fn add_file(&mut self, dir: usize, name: &str, data: &[u8]) -> usize {
            self.add_file_with(dir, name, data, false, false)
        }

        fn add_file_with(
            &mut self,
            dir: usize,
            name: &str,
            data: &[u8],
            contiguous: bool,
            reversed: bool,
        ) -> usize {
            let stream = self.store(data, contiguous, reversed);
            let name: Vec<u16> = name.encode_utf16().collect();
            self.add_set(dir, &name, 0x20, stream, &[])
        }

        /// Add a directory of `clusters` clusters and return its index.
        pub(crate) fn add_dir(
            &mut self,
            parent: usize,
            name: &str,
            clusters: usize,
            contiguous: bool,
        ) -> usize {
            let taken = self.take(clusters);
            if !contiguous {
                self.chain(&taken);
            }
            let length = (clusters * self.cluster_bytes()) as u64;
            let stream = Stream {
                first: taken[0],
                contiguous,
                length,
                valid: length,
            };
            let name: Vec<u16> = name.encode_utf16().collect();
            self.add_set(parent, &name, ATTR_DIRECTORY, stream, &[]);
            self.dirs.push(TestDir {
                clusters: taken,
                next_slot: 0,
            });
            self.dirs.len() - 1
        }

        /// Recompute the set checksum of the set starting at `slot`.
        fn reseal_set(&mut self, dir: usize, slot: usize) {
            let count = self.entry(dir, slot)[1] as usize;
            let mut sum = 0u16;
            for number in 0..=count {
                for (index, &byte) in self.entry(dir, slot + number).iter().enumerate() {
                    if number == 0 && (index == 2 || index == 3) {
                        continue;
                    }
                    sum = sum.rotate_right(1).wrapping_add(u16::from(byte));
                }
            }
            put_u16(self.entry(dir, slot), 2, sum);
        }

        /// The finished volume, one 512-byte block after another.
        pub(crate) fn into_bytes(self) -> Vec<u8> {
            self.bytes
        }

        fn disk(self) -> Disk {
            Disk {
                bytes: self.bytes,
                block_size: SECTOR_SIZE as u32,
            }
        }

        fn mount(self) -> ExfatFileSystem<Disk> {
            ExfatFileSystem::mount(self.disk()).unwrap()
        }

        fn mount_err(self) -> FsError {
            match ExfatFileSystem::mount(self.disk()) {
                Ok(_) => panic!("mount should fail"),
                Err(error) => error,
            }
        }
    }

    fn pattern(len: usize, seed: u8) -> Vec<u8> {
        (0..len)
            .map(|i| (i as u8).wrapping_mul(31).wrapping_add(seed))
            .collect()
    }

    fn list<D: BlockDevice>(fs: &mut ExfatFileSystem<D>, path: &[u8]) -> Vec<(String, Node)> {
        try_list(fs, path).unwrap()
    }

    fn try_list<D: BlockDevice>(
        fs: &mut ExfatFileSystem<D>,
        path: &[u8],
    ) -> Result<Vec<(String, Node)>, FsError> {
        let dir = fs.lookup(path)?;
        let mut cursor = DirCursor::default();
        let mut out = Vec::new();
        while let Some(entry) = fs.read_dir(&dir, &mut cursor)? {
            out.push((
                String::from_utf8(entry.name().to_vec()).unwrap(),
                entry.node(),
            ));
        }
        Ok(out)
    }

    fn names<D: BlockDevice>(fs: &mut ExfatFileSystem<D>, path: &[u8]) -> Vec<String> {
        list(fs, path).into_iter().map(|(name, _)| name).collect()
    }

    fn read_all<D: BlockDevice>(fs: &mut ExfatFileSystem<D>, path: &[u8]) -> Vec<u8> {
        try_read_all(fs, path).unwrap()
    }

    fn try_read_all<D: BlockDevice>(
        fs: &mut ExfatFileSystem<D>,
        path: &[u8],
    ) -> Result<Vec<u8>, FsError> {
        let node = fs.lookup(path)?;
        let mut out = vec![0u8; node.size as usize];
        let mut done = 0;
        // Odd-sized reads cross sector and cluster boundaries.
        while done < out.len() {
            let end = (done + 1000).min(out.len());
            let read = fs.read(&node, done as u64, &mut out[done..end])?;
            assert!(read > 0);
            done += read;
        }
        Ok(out)
    }

    /// The image most tests start from: files of each layout, a
    /// subdirectory, a long name and names with non-ASCII letters.
    fn sample() -> Image {
        let mut image = Image::new();
        image.add_file(ROOT, "hello.txt", b"Hello from exFAT\n");
        image.add_file_with(ROOT, "fragmented.bin", &pattern(3000, 1), false, true);
        image.add_file_with(ROOT, "contiguous.bin", &pattern(2000, 2), true, false);
        image.add_file(ROOT, "empty", b"");
        let docs = image.add_dir(ROOT, "Docs", 1, false);
        image.add_file(
            docs,
            "A rather long file name that needs three entries.txt",
            b"long",
        );
        image.add_file(docs, "café", b"cafe");
        image.add_file(docs, "дом", b"house");
        image
    }

    #[test]
    fn mounts_lists_and_reads_files() {
        let mut fs = sample().mount();
        assert!(!fs.is_dirty());
        assert_eq!(
            names(&mut fs, b"/"),
            [
                "hello.txt",
                "fragmented.bin",
                "contiguous.bin",
                "empty",
                "Docs"
            ]
        );
        assert_eq!(read_all(&mut fs, b"/hello.txt"), b"Hello from exFAT\n");
        assert_eq!(read_all(&mut fs, b"/fragmented.bin"), pattern(3000, 1));
        assert_eq!(read_all(&mut fs, b"/contiguous.bin"), pattern(2000, 2));
        assert_eq!(read_all(&mut fs, b"/empty"), b"");
        let docs = list(&mut fs, b"/Docs");
        assert_eq!(docs.len(), 3);
        assert_eq!(
            docs[0].0,
            "A rather long file name that needs three entries.txt"
        );
        assert_eq!(docs[0].1.kind, NodeKind::File);
        assert_eq!(docs[0].1.size, 4);
        assert_eq!(read_all(&mut fs, "/Docs/дом".as_bytes()), b"house");

        let docs = fs.lookup(b"/Docs").unwrap();
        assert_eq!(docs.kind, NodeKind::Directory);
        assert_eq!(docs.size, 0);
        let file = fs.lookup(b"/fragmented.bin").unwrap();
        let mut buf = [0u8; 10];
        assert_eq!(fs.read(&file, 2995, &mut buf), Ok(5));
        assert_eq!(buf[..5], pattern(3000, 1)[2995..]);
        assert_eq!(fs.read(&file, 3000, &mut buf), Ok(0));
        assert_eq!(fs.read(&file, u64::MAX, &mut buf), Ok(0));
        assert_eq!(fs.read(&docs, 0, &mut buf), Err(FsError::NotAFile));
        let mut cursor = DirCursor::default();
        assert_eq!(fs.read_dir(&file, &mut cursor), Err(FsError::NotADirectory));
        assert_eq!(fs.lookup(b"/hello.txt/x"), Err(FsError::NotADirectory));
        assert_eq!(fs.lookup(b"/missing"), Err(FsError::NotFound));
    }

    #[test]
    fn lookup_ignores_case_through_the_upcase_table() {
        let mut fs = sample().mount();
        assert_eq!(read_all(&mut fs, b"/HELLO.TXT"), b"Hello from exFAT\n");
        assert_eq!(read_all(&mut fs, "/docs/CAFÉ".as_bytes()), b"cafe");
        assert_eq!(read_all(&mut fs, "/DOCS/ДОМ".as_bytes()), b"house");
        assert_eq!(fs.lookup(b"/docs/cafe"), Err(FsError::NotFound));
        assert!(fs.name_matches(b"abc", b"ABC"));
        assert!(!fs.name_matches(b"abc", b"ABCD"));
        // Invalid UTF-8 is compared exactly.
        assert!(fs.name_matches(b"\xFFa", b"\xFFa"));
        assert!(!fs.name_matches(b"\xFFa", b"\xFFA"));
    }

    #[test]
    fn reads_other_sector_and_cluster_sizes() {
        for (sector_shift, cluster_shift) in [(9, 12), (12, 12), (10, 13), (12, 15)] {
            let mut image = Image::with(sector_shift, cluster_shift, 4 << 20);
            let data = pattern(50_000, 7);
            image.add_file(ROOT, "big.bin", &data);
            image.add_file_with(ROOT, "run.bin", &data, true, false);
            let dir = image.add_dir(ROOT, "d", 2, true);
            image.add_file(dir, "x", b"x");
            let mut fs = image.mount();
            assert_eq!(read_all(&mut fs, b"/big.bin"), data);
            assert_eq!(read_all(&mut fs, b"/run.bin"), data);
            assert_eq!(read_all(&mut fs, b"/d/x"), b"x");
        }
    }

    #[test]
    fn lists_directories_that_span_clusters() {
        for contiguous in [false, true] {
            let mut image = Image::new();
            let dir = image.add_dir(ROOT, "many", 8, contiguous);
            // Three slots per file, sixteen slots per cluster: sets straddle
            // cluster boundaries.
            for number in 0..40 {
                image.add_file(dir, &std::format!("f{number}"), &[number as u8]);
            }
            let mut fs = image.mount();
            let listed = list(&mut fs, b"/many");
            assert_eq!(listed.len(), 40);
            for (number, (name, node)) in listed.iter().enumerate() {
                assert_eq!(name, &std::format!("f{number}"));
                let mut byte = [0u8];
                assert_eq!(fs.read(node, 0, &mut byte), Ok(1));
                assert_eq!(byte[0], number as u8);
            }
        }
    }

    #[test]
    fn listing_resumes_from_a_cursor() {
        let mut fs = sample().mount();
        let root = fs.root();
        let mut cursor = DirCursor::default();
        let first = fs.read_dir(&root, &mut cursor).unwrap().unwrap();
        assert_eq!(first.name(), b"hello.txt");
        let saved = cursor;
        let second = fs.read_dir(&root, &mut cursor).unwrap().unwrap();
        let mut again = saved;
        assert_eq!(fs.read_dir(&root, &mut again).unwrap(), Some(second));
        // The end stays the end.
        while fs.read_dir(&root, &mut cursor).unwrap().is_some() {}
        assert_eq!(fs.read_dir(&root, &mut cursor), Ok(None));
    }

    #[test]
    fn bytes_past_the_valid_length_read_as_zeros() {
        let mut image = Image::new();
        let mut stream = image.store(&pattern(1500, 3), false, false);
        stream.valid = 700;
        let name: Vec<u16> = "pre".encode_utf16().collect();
        image.add_set(ROOT, &name, 0x20, stream, &[]);
        let mut fs = image.mount();
        let data = read_all(&mut fs, b"/pre");
        assert_eq!(data[..700], pattern(1500, 3)[..700]);
        assert!(data[700..].iter().all(|&byte| byte == 0));
    }

    #[test]
    fn skips_entries_it_does_not_need() {
        let mut image = Image::new();
        let mut label = [0u8; 32];
        label[0] = ENTRY_LABEL;
        label[1] = 3;
        put_u16(&mut label, 2, u16::from(b'V'));
        image.append(ROOT, label);
        let mut guid = [0u8; 32];
        guid[0] = 0xA0;
        image.append(ROOT, guid);
        // A deleted file set.
        let slot = image.add_file(ROOT, "gone", b"old");
        for number in 0..3 {
            image.entry(ROOT, slot + number)[0] &= !ENTRY_IN_USE;
        }
        // A set with a benign vendor extension.
        let stream = image.store(b"vendor", false, false);
        let name: Vec<u16> = "v".encode_utf16().collect();
        let mut vendor = [0u8; 32];
        vendor[0] = 0xE0;
        image.add_set(ROOT, &name, 0x20, stream, &[vendor]);
        image.add_file(ROOT, "last", b"end");
        let mut fs = image.mount();
        assert_eq!(names(&mut fs, b"/"), ["v", "last"]);
        assert_eq!(read_all(&mut fs, b"/v"), b"vendor");
    }

    #[test]
    fn handles_names_it_cannot_show() {
        let mut image = Image::new();
        // 100 CJK characters are 300 bytes of UTF-8: too long to list.
        let wide: String = core::iter::repeat_n('漢', 100).collect();
        image.add_file(ROOT, &wide, b"wide");
        let stream = image.store(b"s", false, false);
        image.add_set(
            ROOT,
            &[u16::from(b'a'), 0xD800, u16::from(b'b')],
            0x20,
            stream,
            &[],
        );
        let mut fs = image.mount();
        assert_eq!(names(&mut fs, b"/"), ["a?b"]);

        for bad in ["a/b", ".", ".."] {
            let mut image = Image::new();
            image.add_file(ROOT, bad, b"x");
            let mut fs = image.mount();
            assert_eq!(try_list(&mut fs, b"/").unwrap_err(), FsError::Corrupt);
        }
        let mut image = Image::new();
        let stream = image.store(b"x", false, false);
        image.add_set(ROOT, &[u16::from(b'a'), 0], 0x20, stream, &[]);
        let mut fs = image.mount();
        assert_eq!(try_list(&mut fs, b"/").unwrap_err(), FsError::Corrupt);
    }

    #[test]
    fn reports_a_dirty_volume_without_breaking_the_checksum() {
        let mut image = sample();
        image.boot()[106] = 0x02;
        image.boot()[112] = 42;
        let mut fs = image.mount();
        assert!(fs.is_dirty());
        assert_eq!(read_all(&mut fs, b"/hello.txt"), b"Hello from exFAT\n");
    }

    type BootDamage = fn(&mut Image);
    type SetDamage = fn(&mut Image, usize);

    #[test]
    fn refuses_bad_boot_sectors() {
        let cases: [(BootDamage, FsError); 16] = [
            (
                |i| i.boot()[3..11].copy_from_slice(b"NTFS    "),
                FsError::NotThisFormat,
            ),
            (|i| i.boot()[0] = 0xE9, FsError::NotThisFormat),
            (|i| i.boot()[511] = 0, FsError::Corrupt),
            // A FAT BIOS parameter block where exFAT has zeros.
            (|i| i.boot()[11] = 2, FsError::Corrupt),
            (|i| i.boot()[105] = 2, FsError::Unsupported),
            (|i| i.boot()[108] = 13, FsError::Corrupt),
            (|i| i.boot()[109] = 17, FsError::Corrupt),
            (|i| i.boot()[110] = 3, FsError::Corrupt),
            (|i| put_u64(i.boot(), 72, 1 << 40), FsError::Corrupt),
            (|i| put_u64(i.boot(), 72, 1000), FsError::Corrupt),
            (|i| put_u32(i.boot(), 80, 8), FsError::Corrupt),
            (|i| put_u32(i.boot(), 84, 1), FsError::Corrupt),
            (|i| put_u32(i.boot(), 88, 2047), FsError::Corrupt),
            (|i| put_u32(i.boot(), 92, 0), FsError::Corrupt),
            (|i| put_u32(i.boot(), 92, 5000), FsError::Corrupt),
            (|i| put_u32(i.boot(), 96, 1), FsError::Corrupt),
        ];
        for (number, (damage, error)) in cases.into_iter().enumerate() {
            let mut image = Image::new();
            damage(&mut image);
            image.seal();
            assert_eq!(image.mount_err(), error, "case {number}");
        }
        // The active FAT must exist.
        let mut image = Image::new();
        image.boot()[106] = 1;
        image.seal();
        assert_eq!(image.mount_err(), FsError::Corrupt);
    }

    #[test]
    fn refuses_a_bad_boot_checksum_or_block_size() {
        let mut image = Image::new();
        image.bytes[512 + 7] ^= 1;
        assert_eq!(image.mount_err(), FsError::Corrupt);
        let mut image = Image::new();
        image.boot()[100] ^= 1;
        assert_eq!(image.mount_err(), FsError::Corrupt);
        let mut disk = Image::new().disk();
        disk.block_size = 4096;
        assert_eq!(
            ExfatFileSystem::mount(disk).err(),
            Some(FsError::Unsupported)
        );
        // Shorter than the volume it describes.
        let mut disk = Image::new().disk();
        disk.bytes.truncate(1 << 19);
        assert_eq!(ExfatFileSystem::mount(disk).err(), Some(FsError::Corrupt));
    }

    /// Slot of the bitmap (0) and up-case (1) entries in the root.
    fn root_entry(image: &mut Image, slot: usize) -> &mut [u8] {
        image.entry(ROOT, slot)
    }

    #[test]
    fn refuses_missing_or_damaged_bitmap_and_upcase_table() {
        let cases: [fn(&mut Image); 7] = [
            |i| root_entry(i, 0)[0] = 0x01,
            |i| root_entry(i, 1)[0] = 0x02,
            |i| put_u64(root_entry(i, 0), 24, 10),
            |i| put_u32(root_entry(i, 0), 20, 9999),
            |i| put_u32(root_entry(i, 1), 4, 0),
            |i| put_u64(root_entry(i, 1), 24, 3),
            |i| {
                let copy: [u8; 32] = root_entry(i, 1).try_into().unwrap();
                i.append(ROOT, copy);
            },
        ];
        for (number, damage) in cases.into_iter().enumerate() {
            let mut image = Image::new();
            damage(&mut image);
            assert_eq!(image.mount_err(), FsError::Corrupt, "case {number}");
        }
        // A changed byte in the table no longer matches its checksum.
        let mut image = Image::new();
        let upcase = le_u32(root_entry(&mut image, 1), 20);
        let offset = image.cluster_offset(upcase);
        image.bytes[offset + 10] ^= 1;
        assert_eq!(image.mount_err(), FsError::Corrupt);
    }

    #[test]
    fn refuses_broken_chains() {
        // The root's chain loops back on itself.
        let mut image = Image::new();
        let root = image.dirs[ROOT].clusters[0];
        image.set_fat(root, root);
        assert_eq!(image.mount_err(), FsError::Corrupt);

        let damage: [fn(&mut Image, u32); 4] = [
            |i, first| i.set_fat(first, 5000),
            |i, first| i.set_fat(first, FAT_END),
            |i, first| i.set_fat(first, 0xFFFF_FFF7),
            |i, first| i.set_fat(first, 0),
        ];
        for (number, damage) in damage.into_iter().enumerate() {
            let mut image = Image::new();
            let slot = image.add_file(ROOT, "f", &pattern(2000, 0));
            let first = le_u32(image.entry(ROOT, slot + 1), 20);
            damage(&mut image, first);
            let mut fs = image.mount();
            assert_eq!(
                try_read_all(&mut fs, b"/f").unwrap_err(),
                FsError::Corrupt,
                "case {number}"
            );
        }

        // A looping file chain cannot hang a read: it ends at the file's
        // size.
        let mut image = Image::new();
        let slot = image.add_file(ROOT, "f", &pattern(2000, 0));
        let first = le_u32(image.entry(ROOT, slot + 1), 20);
        image.set_fat(first, first);
        let mut fs = image.mount();
        assert_eq!(read_all(&mut fs, b"/f").len(), 2000);

        // A looping directory chain ends at the directory's length.
        let mut image = Image::new();
        let dir = image.add_dir(ROOT, "loop", 4, false);
        image.add_file(dir, "a", b"a");
        let clusters = image.dirs[dir].clusters.clone();
        image.set_fat(clusters[1], clusters[0]);
        let mut fs = image.mount();
        let listed = list(&mut fs, b"/loop");
        assert!(listed.iter().all(|(name, _)| name == "a"));
    }

    /// Change the stream entry of the file set at `slot` and reseal the set.
    fn edit_stream(image: &mut Image, slot: usize, edit: impl Fn(&mut [u8])) {
        edit(image.entry(ROOT, slot + 1));
        image.reseal_set(ROOT, slot);
    }

    #[test]
    fn refuses_bad_streams() {
        let cases: [fn(&mut [u8]); 7] = [
            |e| put_u32(e, 20, 1),
            |e| put_u32(e, 20, 5000),
            |e| put_u64(e, 24, u64::MAX),
            |e| put_u64(e, 8, 4000),
            |e| e[1] = 0,
            // A contiguous run past the end of the heap.
            |e| {
                e[1] |= FLAG_NO_FAT_CHAIN;
                put_u64(e, 24, 1 << 20);
            },
            |e| e[3] = 0,
        ];
        for (number, edit) in cases.into_iter().enumerate() {
            let mut image = Image::new();
            let slot = image.add_file(ROOT, "f", &pattern(2000, 0));
            edit_stream(&mut image, slot, edit);
            let mut fs = image.mount();
            assert_eq!(
                try_list(&mut fs, b"/").unwrap_err(),
                FsError::Corrupt,
                "case {number}"
            );
        }
        // Directories must be whole clusters, all valid, at most 256 MiB.
        let cases: [fn(&mut [u8]); 3] = [
            |e| put_u64(e, 24, 100),
            |e| put_u64(e, 8, 0),
            |e| put_u64(e, 24, 512 << 20),
        ];
        for (number, edit) in cases.into_iter().enumerate() {
            let mut image = Image::new();
            image.add_dir(ROOT, "d", 1, false);
            let slot = 2;
            edit_stream(&mut image, slot, edit);
            let mut fs = image.mount();
            assert_eq!(
                try_list(&mut fs, b"/").unwrap_err(),
                FsError::Corrupt,
                "case {number}"
            );
        }
    }

    #[test]
    fn refuses_damaged_entry_sets() {
        let cases: [(SetDamage, FsError); 8] = [
            // The set checksum no longer matches.
            (|i, s| i.entry(ROOT, s + 2)[2] ^= 1, FsError::Corrupt),
            (
                |i, s| {
                    i.entry(ROOT, s)[1] = 1;
                    i.reseal_set(ROOT, s);
                },
                FsError::Corrupt,
            ),
            (
                |i, s| {
                    i.entry(ROOT, s)[1] = 19;
                    i.reseal_set(ROOT, s);
                },
                FsError::Corrupt,
            ),
            // A name entry where the stream extension belongs.
            (
                |i, s| {
                    i.entry(ROOT, s + 1)[0] = ENTRY_NAME;
                    i.reseal_set(ROOT, s);
                },
                FsError::Corrupt,
            ),
            // The name needs more entries than the set has.
            (
                |i, s| {
                    i.entry(ROOT, s + 1)[3] = 16;
                    i.reseal_set(ROOT, s);
                },
                FsError::Corrupt,
            ),
            // A deleted entry inside the set.
            (
                |i, s| {
                    i.entry(ROOT, s + 2)[0] &= !ENTRY_IN_USE;
                    i.reseal_set(ROOT, s);
                },
                FsError::Corrupt,
            ),
            // An unknown critical secondary.
            (
                |i, s| {
                    i.entry(ROOT, s)[1] = 3;
                    i.entry(ROOT, s + 3)[0] = 0xC7;
                    i.reseal_set(ROOT, s);
                },
                FsError::Unsupported,
            ),
            // A secondary entry with no primary.
            (|i, s| i.entry(ROOT, s)[0] = ENTRY_NAME, FsError::Corrupt),
        ];
        for (number, (damage, error)) in cases.into_iter().enumerate() {
            let mut image = Image::new();
            let slot = image.add_file(ROOT, "f", b"data");
            image.add_file(ROOT, "g", b"more");
            damage(&mut image, slot);
            let mut fs = image.mount();
            assert_eq!(try_list(&mut fs, b"/").unwrap_err(), error, "case {number}");
        }

        // Primaries this reader does not know, and root-only entries
        // elsewhere.
        for (kind, error) in [
            (0x86, FsError::Unsupported),
            (ENTRY_UPCASE, FsError::Corrupt),
        ] {
            let mut image = Image::new();
            let dir = image.add_dir(ROOT, "d", 1, false);
            let mut raw = [0u8; 32];
            raw[0] = kind;
            image.append(dir, raw);
            let mut fs = image.mount();
            assert_eq!(try_list(&mut fs, b"/d").unwrap_err(), error);
        }
    }

    #[test]
    fn refuses_a_set_cut_off_by_the_end_of_its_directory() {
        let mut image = Image::new();
        let dir = image.add_dir(ROOT, "d", 1, false);
        // Fill the cluster so the last set starts in its final slot.
        let per_cluster = image.cluster_bytes() / 32;
        for number in 0..(per_cluster - 1) / 3 {
            image.add_file(dir, &std::format!("{number}"), b"");
        }
        while image.dirs[dir].next_slot < per_cluster - 1 {
            image.append(dir, [0x01; 32]);
        }
        let mut file = [0u8; 32];
        file[0] = ENTRY_FILE;
        file[1] = 2;
        image.append(dir, file);
        let mut fs = image.mount();
        assert_eq!(try_list(&mut fs, b"/d").unwrap_err(), FsError::Corrupt);
    }

    #[test]
    fn refuses_stale_or_forged_nodes() {
        let mut fs = Image::new().mount();
        let mut buf = [0u8; 4];
        // Not a stream extension entry, or outside the cluster heap.
        for id in [1, 16 * 3, u64::MAX] {
            let node = Node {
                kind: NodeKind::File,
                size: 4,
                id,
            };
            assert_eq!(fs.read(&node, 0, &mut buf), Err(FsError::Corrupt));
        }

        let mut fs = sample().mount();
        let mut node = fs.lookup(b"/hello.txt").unwrap();
        node.size += 1;
        assert_eq!(fs.read(&node, 0, &mut buf), Err(FsError::Corrupt));
    }
}
