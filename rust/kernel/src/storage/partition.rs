//! Read-only partition table discovery (MBR and GPT).
//!
//! Everything on the disk is treated as untrusted input. The parser reads
//! through the [`BlockDevice`] contract only, uses fixed-size stack buffers,
//! never writes, and checks every offset, length, count and checksum before a
//! partition is exposed. A validated partition can then be used as its own
//! read-only block device through [`PartitionDevice`].
//!
//! Scope of this first version:
//! - 512-byte logical blocks only.
//! - Classic MBR with up to four primary partitions. Extended partitions are
//!   refused rather than walked, and hybrid MBRs (a GPT protective entry next
//!   to other entries) are refused.
//! - GPT through the primary header and entry array. Both CRC32 checksums are
//!   verified. The backup header is not read yet, so a damaged primary table
//!   is reported as an error rather than recovered from the backup.
//! - At most [`MAX_PARTITIONS`] used partitions; more are refused, not
//!   silently dropped.

use super::block::{BlockDevice, BlockError, BlockRange};

/// The only logical block size this parser accepts.
pub const SECTOR_SIZE: usize = 512;

/// Largest number of used partitions a table may describe.
pub const MAX_PARTITIONS: usize = 16;

/// Largest GPT entry array the parser will read, in entries.
pub const MAX_GPT_ENTRIES: u32 = 128;

const MBR_SIGNATURE_OFFSET: usize = 510;
const MBR_TABLE_OFFSET: usize = 446;
const MBR_ENTRY_SIZE: usize = 16;
const MBR_TYPE_GPT_PROTECTIVE: u8 = 0xEE;
const MBR_EXTENDED_TYPES: [u8; 3] = [0x05, 0x0F, 0x85];

const GPT_SIGNATURE: &[u8; 8] = b"EFI PART";
const GPT_REVISION_1_0: u32 = 0x0001_0000;
const GPT_HEADER_LBA: u64 = 1;
const GPT_MIN_HEADER_SIZE: u32 = 92;

/// Which kind of table described the disk.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum TableKind {
    Mbr,
    Gpt,
}

/// The partition type as stored on disk.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum PartitionType {
    /// One-byte MBR system ID.
    Mbr(u8),
    /// GPT partition type GUID, in on-disk byte order.
    Gpt([u8; 16]),
}

/// One validated partition.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Partition {
    /// Slot of this partition in the on-disk table (0-based).
    pub table_index: u32,
    /// First logical block of the partition on the parent device.
    pub first_lba: u64,
    /// Number of logical blocks in the partition (never zero).
    pub block_count: u64,
    /// Type identifier from the table.
    pub partition_type: PartitionType,
}

const EMPTY_PARTITION: Partition = Partition {
    table_index: 0,
    first_lba: 0,
    block_count: 0,
    partition_type: PartitionType::Mbr(0),
};

/// A validated partition table: no partition overlaps another or leaves the
/// device (and, for GPT, the usable range).
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct PartitionTable {
    kind: TableKind,
    count: usize,
    partitions: [Partition; MAX_PARTITIONS],
}

impl PartitionTable {
    const fn new(kind: TableKind) -> Self {
        Self {
            kind,
            count: 0,
            partitions: [EMPTY_PARTITION; MAX_PARTITIONS],
        }
    }

    pub const fn kind(&self) -> TableKind {
        self.kind
    }

    /// The used partitions, in table order.
    pub fn partitions(&self) -> &[Partition] {
        &self.partitions[..self.count]
    }

    fn push(&mut self, partition: Partition) -> Result<(), PartitionError> {
        let end = partition_end(&partition)?;
        for existing in self.partitions() {
            // Both ranges are half-open and already checked for overflow.
            let existing_end = existing.first_lba + existing.block_count;
            if partition.first_lba < existing_end && existing.first_lba < end {
                return Err(PartitionError::OverlappingPartitions);
            }
        }
        let slot = self
            .partitions
            .get_mut(self.count)
            .ok_or(PartitionError::TooManyPartitions)?;
        *slot = partition;
        self.count += 1;
        Ok(())
    }
}

/// Why a partition table was not accepted.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum PartitionError {
    /// Reading from the device failed.
    Io(BlockError),
    /// The device does not use 512-byte logical blocks.
    UnsupportedBlockSize,
    /// The device is too small to hold the table it claims to have.
    DeviceTooSmall,
    /// Sector 0 has no 0x55AA boot signature.
    NoPartitionTable,
    /// An MBR entry has a bad status byte, a zero start or a zero length.
    InvalidMbrEntry,
    /// An MBR describes an extended partition, which is not walked yet.
    ExtendedPartitionUnsupported,
    /// A GPT protective entry is mixed with other entries or does not start at
    /// LBA 1.
    InvalidProtectiveMbr,
    /// A partition reaches past the end of the device or the usable range.
    PartitionOutOfRange,
    /// Two partitions share at least one block.
    OverlappingPartitions,
    /// More than [`MAX_PARTITIONS`] partitions are in use.
    TooManyPartitions,
    /// The GPT header signature or revision is wrong.
    BadGptSignature,
    /// The GPT header size, LBA fields or reserved field are invalid.
    InvalidGptHeader,
    /// The GPT header checksum does not match.
    GptHeaderChecksum,
    /// The GPT entry array location, count or entry size is invalid.
    InvalidGptEntryArray,
    /// The GPT entry array checksum does not match.
    GptEntryArrayChecksum,
    /// A used GPT entry has its last LBA before its first LBA.
    InvalidGptEntry,
    /// A block count or LBA calculation overflowed.
    ArithmeticOverflow,
    /// The disk has a plain MBR, so there is no backup GPT header to check.
    NotGpt,
    /// The backup GPT header is missing, damaged or in the wrong place.
    InvalidBackupGptHeader,
    /// The backup GPT header is valid but disagrees with the primary header.
    BackupGptMismatch,
    /// The backup GPT entry array does not match its checksum.
    BackupGptEntryArrayChecksum,
}

impl From<BlockError> for PartitionError {
    fn from(error: BlockError) -> Self {
        Self::Io(error)
    }
}

/// Read and validate the partition table of `device`.
///
/// Reads sector 0 and, for a GPT disk, the primary header and entry array.
/// Never writes to the device.
pub fn read_partition_table<D: BlockDevice + ?Sized>(
    device: &mut D,
) -> Result<PartitionTable, PartitionError> {
    let block_count = checked_block_count(device)?;
    let mut sector = [0u8; SECTOR_SIZE];
    device.read_blocks(0, 1, &mut sector)?;
    match parse_mbr(&sector, block_count)? {
        Some(table) => Ok(table),
        None => read_gpt(device, block_count),
    }
}

/// Check the backup GPT header and entry array at the end of a GPT disk.
///
/// Reads sector 0, the primary header, the primary entry array, the backup
/// header (at the primary header's alternate LBA) and the backup entry array.
/// Both headers must be valid, both arrays must match the entry-array
/// checksum, and the backup must describe the same disk GUID, usable range
/// and entry array shape as the primary. Partition entries themselves are
/// validated by [`read_partition_table`], not here.
///
/// This only reports. It never writes to the device and never repairs either
/// copy, so a damaged backup stays as it is until a reviewed repair path
/// exists.
pub fn check_gpt_backup<D: BlockDevice + ?Sized>(device: &mut D) -> Result<(), PartitionError> {
    let block_count = checked_block_count(device)?;
    let mut sector = [0u8; SECTOR_SIZE];
    device.read_blocks(0, 1, &mut sector)?;
    if parse_mbr(&sector, block_count)?.is_some() {
        return Err(PartitionError::NotGpt);
    }
    if block_count < 3 {
        return Err(PartitionError::DeviceTooSmall);
    }

    device.read_blocks(GPT_HEADER_LBA, 1, &mut sector)?;
    let primary = parse_gpt_header(&sector, block_count, GptRole::Primary)?;
    if entry_array_crc(device, &primary)? != primary.entry_array_crc {
        return Err(PartitionError::GptEntryArrayChecksum);
    }

    // `parse_gpt_header` already placed the alternate LBA inside the device.
    device.read_blocks(primary.alternate_lba, 1, &mut sector)?;
    let backup = parse_gpt_header(&sector, block_count, GptRole::Backup(primary.alternate_lba))
        .map_err(|error| match error {
            PartitionError::Io(_) | PartitionError::ArithmeticOverflow => error,
            _ => PartitionError::InvalidBackupGptHeader,
        })?;
    if backup.disk_guid != primary.disk_guid
        || backup.first_usable != primary.first_usable
        || backup.last_usable != primary.last_usable
        || backup.entry_count != primary.entry_count
        || backup.entry_size != primary.entry_size
        || backup.entry_array_crc != primary.entry_array_crc
    {
        return Err(PartitionError::BackupGptMismatch);
    }
    if entry_array_crc(device, &backup)? != backup.entry_array_crc {
        return Err(PartitionError::BackupGptEntryArrayChecksum);
    }
    Ok(())
}

/// The device's block count, once its geometry is one this parser handles.
fn checked_block_count<D: BlockDevice + ?Sized>(device: &D) -> Result<u64, PartitionError> {
    if device.block_size_bytes() as usize != SECTOR_SIZE {
        return Err(PartitionError::UnsupportedBlockSize);
    }
    match device.block_count() {
        0 => Err(PartitionError::DeviceTooSmall),
        block_count => Ok(block_count),
    }
}

/// CRC32 of the entry array a validated header describes, read one sector at
/// a time.
fn entry_array_crc<D: BlockDevice + ?Sized>(
    device: &mut D,
    header: &GptHeader,
) -> Result<u32, PartitionError> {
    let mut sector = [0u8; SECTOR_SIZE];
    let mut crc = Crc32::new();
    let mut remaining = header.entry_count as usize * header.entry_size as usize;
    let mut lba = header.entry_lba;
    while remaining > 0 {
        device.read_blocks(lba, 1, &mut sector)?;
        let take = remaining.min(SECTOR_SIZE);
        crc.update(&sector[..take]);
        remaining -= take;
        lba += 1;
    }
    Ok(crc.finish())
}

/// Parse sector 0. `Ok(None)` means a valid GPT protective MBR: the real
/// table is the GPT.
fn parse_mbr(
    sector: &[u8; SECTOR_SIZE],
    device_blocks: u64,
) -> Result<Option<PartitionTable>, PartitionError> {
    if sector[MBR_SIGNATURE_OFFSET..] != [0x55, 0xAA] {
        return Err(PartitionError::NoPartitionTable);
    }

    let entries = &sector[MBR_TABLE_OFFSET..MBR_SIGNATURE_OFFSET];
    let (entries, _) = entries.as_chunks::<MBR_ENTRY_SIZE>();

    let protective = entries
        .iter()
        .any(|entry| entry[4] == MBR_TYPE_GPT_PROTECTIVE);
    if protective {
        // Exactly one non-empty entry, the protective one, starting at LBA 1.
        let mut used = entries.iter().filter(|entry| entry[4] != 0);
        let only = used.next();
        if used.next().is_some() {
            return Err(PartitionError::InvalidProtectiveMbr);
        }
        match only {
            Some(entry) if le_u32(entry, 8) == 1 => return Ok(None),
            _ => return Err(PartitionError::InvalidProtectiveMbr),
        }
    }

    let mut table = PartitionTable::new(TableKind::Mbr);
    for (index, entry) in entries.iter().enumerate() {
        let system_id = entry[4];
        if system_id == 0 {
            continue;
        }
        if entry[0] != 0x00 && entry[0] != 0x80 {
            return Err(PartitionError::InvalidMbrEntry);
        }
        if MBR_EXTENDED_TYPES.contains(&system_id) {
            return Err(PartitionError::ExtendedPartitionUnsupported);
        }
        let first_lba = u64::from(le_u32(entry, 8));
        let block_count = u64::from(le_u32(entry, 12));
        if first_lba == 0 || block_count == 0 {
            return Err(PartitionError::InvalidMbrEntry);
        }
        let partition = Partition {
            table_index: index as u32,
            first_lba,
            block_count,
            partition_type: PartitionType::Mbr(system_id),
        };
        if partition_end(&partition)? > device_blocks {
            return Err(PartitionError::PartitionOutOfRange);
        }
        table.push(partition)?;
    }
    Ok(Some(table))
}

/// The fields of a GPT header this parser uses, after validation.
struct GptHeader {
    alternate_lba: u64,
    disk_guid: [u8; 16],
    first_usable: u64,
    last_usable: u64,
    entry_lba: u64,
    entry_count: u32,
    entry_size: u32,
    entry_array_crc: u32,
}

/// Which copy of the GPT header is being parsed.
#[derive(Clone, Copy)]
enum GptRole {
    /// The primary header at LBA 1.
    Primary,
    /// The backup header, at the LBA the primary header names.
    Backup(u64),
}

fn parse_gpt_header(
    sector: &[u8; SECTOR_SIZE],
    device_blocks: u64,
    role: GptRole,
) -> Result<GptHeader, PartitionError> {
    if &sector[..8] != GPT_SIGNATURE || le_u32(sector, 8) != GPT_REVISION_1_0 {
        return Err(PartitionError::BadGptSignature);
    }
    let header_size = le_u32(sector, 12);
    if header_size < GPT_MIN_HEADER_SIZE || header_size as usize > SECTOR_SIZE {
        return Err(PartitionError::InvalidGptHeader);
    }

    let stored_crc = le_u32(sector, 16);
    let mut crc = Crc32::new();
    crc.update(&sector[..16]);
    crc.update(&[0; 4]);
    crc.update(&sector[20..header_size as usize]);
    if crc.finish() != stored_crc {
        return Err(PartitionError::GptHeaderChecksum);
    }

    let my_lba = le_u64(sector, 24);
    let alternate_lba = le_u64(sector, 32);
    let first_usable = le_u64(sector, 40);
    let last_usable = le_u64(sector, 48);
    let mut disk_guid = [0u8; 16];
    disk_guid.copy_from_slice(&sector[56..72]);
    let entry_lba = le_u64(sector, 72);
    let entry_count = le_u32(sector, 80);
    let entry_size = le_u32(sector, 84);
    let entry_array_crc = le_u32(sector, 88);

    // Both copies sit outside the usable range: the primary at LBA 1 and the
    // backup after the last usable block, each naming the other.
    let (expected_lba, expected_alternate) = match role {
        GptRole::Primary => (GPT_HEADER_LBA, alternate_lba),
        GptRole::Backup(lba) => (lba, GPT_HEADER_LBA),
    };
    let far_copy = match role {
        GptRole::Primary => alternate_lba,
        GptRole::Backup(_) => my_lba,
    };
    if le_u32(sector, 20) != 0
        || my_lba != expected_lba
        || alternate_lba != expected_alternate
        || first_usable > last_usable
        || last_usable >= device_blocks
        || far_copy <= last_usable
        || far_copy >= device_blocks
    {
        return Err(PartitionError::InvalidGptHeader);
    }

    // Entry sizes are 128 * 2^n; limiting them to one sector means an entry
    // never straddles two sectors.
    if entry_count == 0 || entry_count > MAX_GPT_ENTRIES || !matches!(entry_size, 128 | 256 | 512) {
        return Err(PartitionError::InvalidGptEntryArray);
    }
    let array_sectors = entry_array_sectors(entry_count, entry_size);
    let array_end = entry_lba
        .checked_add(array_sectors)
        .ok_or(PartitionError::ArithmeticOverflow)?;
    // The primary array sits between its header and the usable range; the
    // backup array between the usable range and its header.
    let misplaced = match role {
        GptRole::Primary => entry_lba <= GPT_HEADER_LBA || array_end > first_usable,
        GptRole::Backup(lba) => entry_lba <= last_usable || array_end > lba,
    };
    if misplaced {
        return Err(PartitionError::InvalidGptEntryArray);
    }

    Ok(GptHeader {
        alternate_lba,
        disk_guid,
        first_usable,
        last_usable,
        entry_lba,
        entry_count,
        entry_size,
        entry_array_crc,
    })
}

fn entry_array_sectors(entry_count: u32, entry_size: u32) -> u64 {
    // At most 128 * 512 bytes, so this cannot overflow.
    let bytes = u64::from(entry_count) * u64::from(entry_size);
    bytes.div_ceil(SECTOR_SIZE as u64)
}

fn read_gpt<D: BlockDevice + ?Sized>(
    device: &mut D,
    device_blocks: u64,
) -> Result<PartitionTable, PartitionError> {
    if device_blocks < 3 {
        return Err(PartitionError::DeviceTooSmall);
    }
    let mut sector = [0u8; SECTOR_SIZE];
    device.read_blocks(GPT_HEADER_LBA, 1, &mut sector)?;
    let header = parse_gpt_header(&sector, device_blocks, GptRole::Primary)?;

    let mut table = PartitionTable::new(TableKind::Gpt);
    let mut crc = Crc32::new();
    let entry_size = header.entry_size as usize;
    let mut remaining = header.entry_count as usize * entry_size;
    let mut index = 0u32;
    let mut lba = header.entry_lba;

    // Check every entry first, but only accept the table once the array
    // checksum also matches.
    let mut first_error = None;
    while remaining > 0 {
        device.read_blocks(lba, 1, &mut sector)?;
        let take = remaining.min(SECTOR_SIZE);
        crc.update(&sector[..take]);
        for entry in sector[..take].chunks_exact(entry_size) {
            if first_error.is_none()
                && let Err(error) = parse_gpt_entry(entry, index, &header, &mut table)
            {
                first_error = Some(error);
            }
            index += 1;
        }
        remaining -= take;
        lba += 1;
    }

    if crc.finish() != header.entry_array_crc {
        return Err(PartitionError::GptEntryArrayChecksum);
    }
    match first_error {
        Some(error) => Err(error),
        None => Ok(table),
    }
}

fn parse_gpt_entry(
    entry: &[u8],
    index: u32,
    header: &GptHeader,
    table: &mut PartitionTable,
) -> Result<(), PartitionError> {
    let mut type_guid = [0u8; 16];
    type_guid.copy_from_slice(&entry[..16]);
    if type_guid == [0; 16] {
        return Ok(());
    }
    let first_lba = le_u64(entry, 32);
    let last_lba = le_u64(entry, 40);
    if last_lba < first_lba {
        return Err(PartitionError::InvalidGptEntry);
    }
    if first_lba < header.first_usable || last_lba > header.last_usable {
        return Err(PartitionError::PartitionOutOfRange);
    }
    table.push(Partition {
        table_index: index,
        first_lba,
        // last_usable < device_blocks, so this cannot overflow.
        block_count: last_lba - first_lba + 1,
        partition_type: PartitionType::Gpt(type_guid),
    })
}

fn partition_end(partition: &Partition) -> Result<u64, PartitionError> {
    partition
        .first_lba
        .checked_add(partition.block_count)
        .ok_or(PartitionError::ArithmeticOverflow)
}

fn le_u32(bytes: &[u8], offset: usize) -> u32 {
    let mut raw = [0u8; 4];
    raw.copy_from_slice(&bytes[offset..offset + 4]);
    u32::from_le_bytes(raw)
}

fn le_u64(bytes: &[u8], offset: usize) -> u64 {
    let mut raw = [0u8; 8];
    raw.copy_from_slice(&bytes[offset..offset + 8]);
    u64::from_le_bytes(raw)
}

/// Standard CRC-32 (IEEE 802.3, reflected polynomial 0xEDB88320), as GPT uses.
/// This is an integrity checksum, not a security primitive.
struct Crc32(u32);

const CRC32_TABLE: [u32; 256] = {
    let mut table = [0u32; 256];
    let mut i = 0;
    while i < 256 {
        let mut value = i as u32;
        let mut bit = 0;
        while bit < 8 {
            value = if value & 1 != 0 {
                (value >> 1) ^ 0xEDB8_8320
            } else {
                value >> 1
            };
            bit += 1;
        }
        table[i] = value;
        i += 1;
    }
    table
};

impl Crc32 {
    const fn new() -> Self {
        Self(0xFFFF_FFFF)
    }

    fn update(&mut self, bytes: &[u8]) {
        for &byte in bytes {
            self.0 = (self.0 >> 8) ^ CRC32_TABLE[((self.0 ^ u32::from(byte)) & 0xFF) as usize];
        }
    }

    const fn finish(&self) -> u32 {
        !self.0
    }
}

/// A validated partition exposed as its own block device.
///
/// Block numbers are relative to the start of the partition. Every request is
/// checked against the partition's size by the block layer and then again
/// against the parent device's size when it is forwarded. A view made with
/// [`Self::new`] refuses writes and flushes; only [`Self::new_writable`]
/// forwards them, so a caller has to ask for write access by name.
pub struct PartitionDevice<'d, D: BlockDevice + ?Sized> {
    device: &'d mut D,
    first_lba: u64,
    block_count: u64,
    writable: bool,
}

impl<'d, D: BlockDevice + ?Sized> PartitionDevice<'d, D> {
    /// Wrap `partition` of `device` read-only. The partition must fit inside
    /// the device.
    pub fn new(device: &'d mut D, partition: &Partition) -> Result<Self, PartitionError> {
        Self::wrap(device, partition, false)
    }

    /// Wrap `partition` of `device` with writes and flushes forwarded to the
    /// parent, still confined to the partition's blocks. Whether the parent
    /// itself accepts writes is up to the parent.
    pub fn new_writable(device: &'d mut D, partition: &Partition) -> Result<Self, PartitionError> {
        Self::wrap(device, partition, true)
    }

    fn wrap(
        device: &'d mut D,
        partition: &Partition,
        writable: bool,
    ) -> Result<Self, PartitionError> {
        if device.block_size_bytes() as usize != SECTOR_SIZE {
            return Err(PartitionError::UnsupportedBlockSize);
        }
        if partition.block_count == 0 || partition_end(partition)? > device.block_count() {
            return Err(PartitionError::PartitionOutOfRange);
        }
        Ok(Self {
            device,
            first_lba: partition.first_lba,
            block_count: partition.block_count,
            writable,
        })
    }

    /// Give back the parent device, for example to wrap it again read-only.
    pub fn into_parent(self) -> &'d mut D {
        self.device
    }

    /// First block of the partition on the parent device.
    pub const fn first_lba(&self) -> u64 {
        self.first_lba
    }
}

impl<D: BlockDevice + ?Sized> BlockDevice for PartitionDevice<'_, D> {
    fn block_size_bytes(&self) -> u32 {
        SECTOR_SIZE as u32
    }

    fn block_count(&self) -> u64 {
        self.block_count
    }

    fn read_blocks_impl(&mut self, range: BlockRange, buffer: &mut [u8]) -> Result<(), BlockError> {
        let lba = self
            .first_lba
            .checked_add(range.lba())
            .ok_or(BlockError::ArithmeticOverflow)?;
        self.device.read_blocks(lba, range.block_count(), buffer)
    }

    fn write_blocks_impl(&mut self, range: BlockRange, buffer: &[u8]) -> Result<(), BlockError> {
        if !self.writable {
            return Err(BlockError::ReadOnly);
        }
        let lba = self
            .first_lba
            .checked_add(range.lba())
            .ok_or(BlockError::ArithmeticOverflow)?;
        self.device.write_blocks(lba, range.block_count(), buffer)
    }

    fn flush(&mut self) -> Result<(), BlockError> {
        if !self.writable {
            return Err(BlockError::ReadOnly);
        }
        self.device.flush()
    }
}

#[cfg(test)]
pub(crate) mod tests {
    extern crate std;

    use super::*;
    use std::vec;
    use std::vec::Vec;

    /// Memory-backed device that counts reads. It panics on any write or
    /// flush unless [`Disk::allow_writes`] was called, so discovery tests
    /// prove they never write.
    pub(crate) struct Disk {
        pub(crate) bytes: Vec<u8>,
        reads: usize,
        block_size: u32,
        writes_allowed: bool,
        pub(crate) writes: usize,
        pub(crate) flushes: usize,
    }

    impl Disk {
        fn new(blocks: usize) -> Self {
            Self {
                bytes: vec![0; blocks * SECTOR_SIZE],
                reads: 0,
                block_size: SECTOR_SIZE as u32,
                writes_allowed: false,
                writes: 0,
                flushes: 0,
            }
        }

        pub(crate) fn allow_writes(&mut self) {
            self.writes_allowed = true;
        }

        pub(crate) fn sector_mut(&mut self, lba: usize) -> &mut [u8] {
            &mut self.bytes[lba * SECTOR_SIZE..(lba + 1) * SECTOR_SIZE]
        }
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
            self.reads += 1;
            let start = range.byte_offset();
            buffer.copy_from_slice(&self.bytes[start..start + range.byte_len()]);
            Ok(())
        }

        fn write_blocks_impl(
            &mut self,
            range: BlockRange,
            buffer: &[u8],
        ) -> Result<(), BlockError> {
            assert!(self.writes_allowed, "partition discovery must never write");
            self.writes += 1;
            let start = range.byte_offset();
            self.bytes[start..start + range.byte_len()].copy_from_slice(buffer);
            Ok(())
        }

        fn flush(&mut self) -> Result<(), BlockError> {
            assert!(self.writes_allowed, "partition discovery must never flush");
            self.flushes += 1;
            Ok(())
        }
    }

    fn crc32(bytes: &[u8]) -> u32 {
        let mut crc = Crc32::new();
        crc.update(bytes);
        crc.finish()
    }

    fn put_u32(bytes: &mut [u8], offset: usize, value: u32) {
        bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
    }

    fn put_u64(bytes: &mut [u8], offset: usize, value: u64) {
        bytes[offset..offset + 8].copy_from_slice(&value.to_le_bytes());
    }

    fn mbr_entry(disk: &mut Disk, slot: usize, status: u8, system_id: u8, first: u32, len: u32) {
        let sector = disk.sector_mut(0);
        let entry = &mut sector[MBR_TABLE_OFFSET + slot * MBR_ENTRY_SIZE..][..MBR_ENTRY_SIZE];
        entry[0] = status;
        entry[4] = system_id;
        put_u32(entry, 8, first);
        put_u32(entry, 12, len);
        sector[510] = 0x55;
        sector[511] = 0xAA;
    }

    const LINUX_FS: [u8; 16] = [
        0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47, 0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D,
        0xE4,
    ];

    /// A GPT layout in the style of common tools, scaled to a small disk.
    pub(crate) struct Gpt {
        blocks: usize,
        entry_count: u32,
        entry_size: u32,
        entries: Vec<(usize, [u8; 16], u64, u64)>,
    }

    impl Gpt {
        pub(crate) fn new(blocks: usize) -> Self {
            Self {
                blocks,
                entry_count: 128,
                entry_size: 128,
                entries: Vec::new(),
            }
        }

        pub(crate) fn entry(mut self, slot: usize, first: u64, last: u64) -> Self {
            self.entries.push((slot, LINUX_FS, first, last));
            self
        }

        fn array_sectors(&self) -> u64 {
            entry_array_sectors(self.entry_count, self.entry_size)
        }

        pub(crate) fn build(&self) -> Disk {
            let mut disk = Disk::new(self.blocks);
            mbr_entry(&mut disk, 0, 0, MBR_TYPE_GPT_PROTECTIVE, 1, u32::MAX);

            let array_len = (self.entry_count * self.entry_size) as usize;
            let mut array = vec![0u8; array_len.div_ceil(SECTOR_SIZE) * SECTOR_SIZE];
            for &(slot, type_guid, first, last) in &self.entries {
                let entry = &mut array[slot * self.entry_size as usize..];
                entry[..16].copy_from_slice(&type_guid);
                entry[16] = slot as u8 + 1;
                put_u64(entry, 32, first);
                put_u64(entry, 40, last);
            }
            let entry_crc = crc32(&array[..array_len]);
            let start = 2 * SECTOR_SIZE;
            disk.bytes[start..start + array.len()].copy_from_slice(&array);

            let blocks = self.blocks as u64;
            let header = disk.sector_mut(1);
            header[..8].copy_from_slice(GPT_SIGNATURE);
            put_u32(header, 8, GPT_REVISION_1_0);
            put_u32(header, 12, 92);
            put_u64(header, 24, 1);
            put_u64(header, 32, blocks - 1);
            put_u64(header, 40, 2 + self.array_sectors());
            put_u64(header, 48, blocks - 2 - self.array_sectors());
            header[56..72].copy_from_slice(&[0x42; 16]);
            put_u64(header, 72, 2);
            put_u32(header, 80, self.entry_count);
            put_u32(header, 84, self.entry_size);
            put_u32(header, 88, entry_crc);
            Self::seal_header(&mut disk);

            let backup_lba = self.blocks - 1;
            let backup_array_lba = backup_lba - self.array_sectors() as usize;
            let start = backup_array_lba * SECTOR_SIZE;
            disk.bytes[start..start + array.len()].copy_from_slice(&array);
            let mut backup = [0u8; SECTOR_SIZE];
            backup.copy_from_slice(disk.sector_mut(1));
            put_u64(&mut backup, 24, backup_lba as u64);
            put_u64(&mut backup, 32, 1);
            put_u64(&mut backup, 72, backup_array_lba as u64);
            disk.sector_mut(backup_lba).copy_from_slice(&backup);
            Self::seal_backup(&mut disk);
            disk
        }

        /// Recompute the backup header checksum after a test edits it.
        pub(crate) fn seal_backup(disk: &mut Disk) {
            let last = disk.bytes.len() / SECTOR_SIZE - 1;
            let header = disk.sector_mut(last);
            put_u32(header, 16, 0);
            let crc = crc32(&header[..92]);
            put_u32(header, 16, crc);
        }

        /// Recompute the header checksum after a test edits the header.
        fn seal_header(disk: &mut Disk) {
            let header = disk.sector_mut(1);
            put_u32(header, 16, 0);
            let crc = crc32(&header[..92]);
            put_u32(header, 16, crc);
        }

        /// Recompute both checksums after a test edits an entry.
        fn seal_entries(disk: &mut Disk, entry_count: u32, entry_size: u32) {
            let len = (entry_count * entry_size) as usize;
            let crc = crc32(&disk.bytes[2 * SECTOR_SIZE..2 * SECTOR_SIZE + len]);
            put_u32(disk.sector_mut(1), 88, crc);
            Self::seal_header(disk);
        }
    }

    #[test]
    fn crc32_matches_the_standard_check_value() {
        assert_eq!(crc32(b"123456789"), 0xCBF4_3926);
        assert_eq!(crc32(b""), 0);
    }

    #[test]
    fn parses_mbr_primary_partitions() {
        let mut disk = Disk::new(4096);
        mbr_entry(&mut disk, 0, 0x80, 0x0C, 2048, 1024);
        mbr_entry(&mut disk, 2, 0x00, 0x83, 3072, 1024);
        let table = read_partition_table(&mut disk).unwrap();
        assert_eq!(table.kind(), TableKind::Mbr);
        assert_eq!(
            table.partitions(),
            &[
                Partition {
                    table_index: 0,
                    first_lba: 2048,
                    block_count: 1024,
                    partition_type: PartitionType::Mbr(0x0C),
                },
                Partition {
                    table_index: 2,
                    first_lba: 3072,
                    block_count: 1024,
                    partition_type: PartitionType::Mbr(0x83),
                },
            ]
        );
        assert_eq!(disk.reads, 1);
    }

    #[test]
    fn accepts_an_empty_mbr() {
        let mut disk = Disk::new(16);
        disk.sector_mut(0)[510] = 0x55;
        disk.sector_mut(0)[511] = 0xAA;
        let table = read_partition_table(&mut disk).unwrap();
        assert_eq!(table.kind(), TableKind::Mbr);
        assert!(table.partitions().is_empty());
    }

    #[test]
    fn rejects_bad_mbrs() {
        let mut disk = Disk::new(64);
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::NoPartitionTable)
        );

        let cases: [(u8, u8, u32, u32, PartitionError); 6] = [
            (0x7F, 0x83, 1, 8, PartitionError::InvalidMbrEntry),
            (0x00, 0x83, 0, 8, PartitionError::InvalidMbrEntry),
            (0x00, 0x83, 8, 0, PartitionError::InvalidMbrEntry),
            (0x00, 0x83, 60, 5, PartitionError::PartitionOutOfRange),
            (
                0x00,
                0x83,
                u32::MAX,
                u32::MAX,
                PartitionError::PartitionOutOfRange,
            ),
            (
                0x00,
                0x05,
                8,
                8,
                PartitionError::ExtendedPartitionUnsupported,
            ),
        ];
        for (status, system_id, first, len, expected) in cases {
            let mut disk = Disk::new(64);
            mbr_entry(&mut disk, 1, status, system_id, first, len);
            assert_eq!(read_partition_table(&mut disk), Err(expected));
        }
    }

    #[test]
    fn rejects_overlapping_mbr_partitions() {
        let mut disk = Disk::new(64);
        mbr_entry(&mut disk, 0, 0, 0x83, 8, 16);
        mbr_entry(&mut disk, 1, 0, 0x83, 23, 4);
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::OverlappingPartitions)
        );

        // Touching but not overlapping is fine.
        let mut disk = Disk::new(64);
        mbr_entry(&mut disk, 0, 0, 0x83, 8, 16);
        mbr_entry(&mut disk, 1, 0, 0x83, 24, 4);
        assert_eq!(
            read_partition_table(&mut disk).unwrap().partitions().len(),
            2
        );
    }

    #[test]
    fn rejects_hybrid_and_misplaced_protective_mbrs() {
        let mut disk = Gpt::new(256).entry(0, 40, 50).build();
        mbr_entry(&mut disk, 1, 0, 0x83, 40, 10);
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::InvalidProtectiveMbr)
        );

        let mut disk = Gpt::new(256).entry(0, 40, 50).build();
        mbr_entry(&mut disk, 0, 0, MBR_TYPE_GPT_PROTECTIVE, 2, 100);
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::InvalidProtectiveMbr)
        );
    }

    #[test]
    fn parses_a_gpt_disk() {
        let mut disk = Gpt::new(2048)
            .entry(0, 34, 1000)
            .entry(3, 1001, 2014)
            .build();
        let table = read_partition_table(&mut disk).unwrap();
        assert_eq!(table.kind(), TableKind::Gpt);
        assert_eq!(
            table.partitions(),
            &[
                Partition {
                    table_index: 0,
                    first_lba: 34,
                    block_count: 967,
                    partition_type: PartitionType::Gpt(LINUX_FS),
                },
                Partition {
                    table_index: 3,
                    first_lba: 1001,
                    block_count: 1014,
                    partition_type: PartitionType::Gpt(LINUX_FS),
                },
            ]
        );
        // Sector 0, the header, and 32 sectors of entries.
        assert_eq!(disk.reads, 34);
    }

    #[test]
    fn parses_gpt_with_small_and_large_entry_arrays() {
        let mut gpt = Gpt::new(256).entry(1, 40, 41);
        gpt.entry_count = 4;
        let mut disk = gpt.build();
        assert_eq!(
            read_partition_table(&mut disk).unwrap().partitions().len(),
            1
        );

        let mut gpt = Gpt::new(512).entry(127, 300, 301);
        gpt.entry_size = 512;
        let mut disk = gpt.build();
        let table = read_partition_table(&mut disk).unwrap();
        assert_eq!(table.partitions()[0].table_index, 127);
    }

    #[test]
    fn rejects_corrupt_gpt_headers() {
        type HeaderEdit = fn(&mut [u8]);
        let edits: [(HeaderEdit, PartitionError); 10] = [
            (|h| h[0] = b'X', PartitionError::BadGptSignature),
            (
                |h| put_u32(h, 8, 0x0002_0000),
                PartitionError::BadGptSignature,
            ),
            (|h| put_u32(h, 12, 91), PartitionError::InvalidGptHeader),
            (|h| put_u32(h, 12, 513), PartitionError::InvalidGptHeader),
            (|h| put_u32(h, 20, 1), PartitionError::InvalidGptHeader),
            (|h| put_u64(h, 24, 2), PartitionError::InvalidGptHeader),
            (|h| put_u64(h, 48, 4096), PartitionError::InvalidGptHeader),
            (|h| put_u64(h, 40, 3000), PartitionError::InvalidGptHeader),
            (|h| put_u64(h, 32, 1), PartitionError::InvalidGptHeader),
            (|h| put_u64(h, 72, 1), PartitionError::InvalidGptEntryArray),
        ];
        for (edit, expected) in edits {
            let mut disk = Gpt::new(2048).entry(0, 34, 100).build();
            edit(disk.sector_mut(1));
            Gpt::seal_header(&mut disk);
            assert_eq!(read_partition_table(&mut disk), Err(expected));
        }

        // A header changed without fixing its checksum.
        let mut disk = Gpt::new(2048).entry(0, 34, 100).build();
        disk.sector_mut(1)[60] ^= 1;
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::GptHeaderChecksum)
        );
    }

    #[test]
    fn rejects_unbounded_or_misplaced_entry_arrays() {
        let edits: [fn(&mut [u8]); 6] = [
            |h| put_u32(h, 80, 0),
            |h| put_u32(h, 80, MAX_GPT_ENTRIES + 1),
            |h| put_u32(h, 80, u32::MAX),
            |h| put_u32(h, 84, 64),
            |h| put_u32(h, 84, 1024),
            // The array would run into the usable range.
            |h| put_u64(h, 72, 3),
        ];
        for edit in edits {
            let mut disk = Gpt::new(2048).entry(0, 34, 100).build();
            edit(disk.sector_mut(1));
            Gpt::seal_header(&mut disk);
            assert_eq!(
                read_partition_table(&mut disk),
                Err(PartitionError::InvalidGptEntryArray)
            );
            assert!(disk.reads <= 2, "no entry sectors read for a bad header");
        }

        let mut disk = Gpt::new(2048).entry(0, 34, 100).build();
        put_u64(disk.sector_mut(1), 72, u64::MAX);
        Gpt::seal_header(&mut disk);
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::ArithmeticOverflow)
        );
    }

    #[test]
    fn rejects_bad_gpt_entries() {
        // Entry array checksum mismatch.
        let mut disk = Gpt::new(2048).entry(0, 34, 100).build();
        disk.bytes[2 * SECTOR_SIZE + 40] ^= 1;
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::GptEntryArrayChecksum)
        );

        let cases: [(u64, u64, PartitionError); 4] = [
            (100, 99, PartitionError::InvalidGptEntry),
            (33, 100, PartitionError::PartitionOutOfRange),
            (34, 2015, PartitionError::PartitionOutOfRange),
            (34, u64::MAX, PartitionError::PartitionOutOfRange),
        ];
        for (first, last, expected) in cases {
            let mut disk = Gpt::new(2048).entry(0, first, last).build();
            assert_eq!(read_partition_table(&mut disk), Err(expected));
        }

        let mut disk = Gpt::new(2048).entry(0, 34, 100).entry(5, 100, 200).build();
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::OverlappingPartitions)
        );
    }

    #[test]
    fn entry_errors_still_require_a_matching_checksum() {
        // A bad entry whose checksum is also wrong reports the checksum, so a
        // corrupted array is never reported as a well-formed but odd table.
        let mut disk = Gpt::new(2048).entry(0, 100, 99).build();
        disk.bytes[2 * SECTOR_SIZE + 600] ^= 1;
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::GptEntryArrayChecksum)
        );
        Gpt::seal_entries(&mut disk, 128, 128);
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::InvalidGptEntry)
        );
    }

    #[test]
    fn refuses_more_than_the_partition_limit() {
        let mut gpt = Gpt::new(2048);
        for slot in 0..=MAX_PARTITIONS {
            let first = 40 + slot as u64 * 10;
            gpt = gpt.entry(slot, first, first + 9);
        }
        let mut disk = gpt.build();
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::TooManyPartitions)
        );
    }

    #[test]
    fn rejects_unsupported_geometry() {
        let mut disk = Disk::new(8);
        disk.block_size = 4096;
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::UnsupportedBlockSize)
        );

        let mut disk = Disk::new(0);
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::DeviceTooSmall)
        );

        let mut disk = Disk::new(2);
        mbr_entry(&mut disk, 0, 0, MBR_TYPE_GPT_PROTECTIVE, 1, 1);
        assert_eq!(
            read_partition_table(&mut disk),
            Err(PartitionError::DeviceTooSmall)
        );
    }

    #[test]
    fn backup_gpt_matches_the_primary() {
        let mut disk = Gpt::new(2048).entry(0, 34, 1000).build();
        assert_eq!(check_gpt_backup(&mut disk), Ok(()));
        // Sector 0, both headers and both 32-sector arrays.
        assert_eq!(disk.reads, 67);

        let mut gpt = Gpt::new(256).entry(1, 40, 41);
        gpt.entry_count = 4;
        assert_eq!(check_gpt_backup(&mut gpt.build()), Ok(()));
        let mut gpt = Gpt::new(512).entry(127, 300, 301);
        gpt.entry_size = 512;
        assert_eq!(check_gpt_backup(&mut gpt.build()), Ok(()));
    }

    #[test]
    fn backup_check_needs_a_gpt_disk() {
        let mut disk = Disk::new(64);
        mbr_entry(&mut disk, 0, 0x80, 0x83, 8, 4);
        assert_eq!(check_gpt_backup(&mut disk), Err(PartitionError::NotGpt));

        let mut disk = Disk::new(64);
        assert_eq!(
            check_gpt_backup(&mut disk),
            Err(PartitionError::NoPartitionTable)
        );

        let mut disk = Disk::new(8);
        disk.block_size = 4096;
        assert_eq!(
            check_gpt_backup(&mut disk),
            Err(PartitionError::UnsupportedBlockSize)
        );
    }

    #[test]
    fn backup_check_still_validates_the_primary() {
        let mut disk = Gpt::new(2048).entry(0, 34, 1000).build();
        disk.sector_mut(1)[16] ^= 1;
        assert_eq!(
            check_gpt_backup(&mut disk),
            Err(PartitionError::GptHeaderChecksum)
        );

        let mut disk = Gpt::new(2048).entry(0, 34, 1000).build();
        disk.bytes[2 * SECTOR_SIZE + 40] ^= 1;
        assert_eq!(
            check_gpt_backup(&mut disk),
            Err(PartitionError::GptEntryArrayChecksum)
        );
    }

    #[test]
    fn rejects_damaged_or_misplaced_backup_headers() {
        type HeaderEdit = fn(&mut [u8]);
        let edits: [HeaderEdit; 7] = [
            |header| header[0] = b'X',
            |header| put_u64(header, 24, 2046),
            |header| put_u64(header, 32, 2),
            |header| put_u32(header, 12, 600),
            // Entry array overlapping the usable range.
            |header| put_u64(header, 72, 2000),
            // Entry array running into the backup header.
            |header| put_u64(header, 72, 2016),
            |header| put_u32(header, 84, 100),
        ];
        for edit in edits {
            let mut disk = Gpt::new(2048).entry(0, 34, 1000).build();
            edit(disk.sector_mut(2047));
            Gpt::seal_backup(&mut disk);
            assert_eq!(
                check_gpt_backup(&mut disk),
                Err(PartitionError::InvalidBackupGptHeader)
            );
        }

        // A checksum that no longer matches.
        let mut disk = Gpt::new(2048).entry(0, 34, 1000).build();
        disk.sector_mut(2047)[60] ^= 1;
        assert_eq!(
            check_gpt_backup(&mut disk),
            Err(PartitionError::InvalidBackupGptHeader)
        );

        // No backup header at all, as after a disk image was grown.
        let mut disk = Gpt::new(2048).entry(0, 34, 1000).build();
        disk.sector_mut(2047).fill(0);
        assert_eq!(
            check_gpt_backup(&mut disk),
            Err(PartitionError::InvalidBackupGptHeader)
        );
    }

    #[test]
    fn reports_a_backup_that_disagrees_with_the_primary() {
        type HeaderEdit = fn(&mut [u8]);
        let edits: [HeaderEdit; 4] = [
            |header| header[56] ^= 1,
            |header| put_u64(header, 40, 35),
            |header| put_u64(header, 48, 2000),
            |header| header[88] ^= 1,
        ];
        for edit in edits {
            let mut disk = Gpt::new(2048).entry(0, 34, 1000).build();
            edit(disk.sector_mut(2047));
            Gpt::seal_backup(&mut disk);
            assert_eq!(
                check_gpt_backup(&mut disk),
                Err(PartitionError::BackupGptMismatch)
            );
        }
    }

    #[test]
    fn reports_a_damaged_backup_entry_array() {
        let mut disk = Gpt::new(2048).entry(0, 34, 1000).build();
        disk.bytes[2015 * SECTOR_SIZE + 33] ^= 1;
        assert_eq!(
            check_gpt_backup(&mut disk),
            Err(PartitionError::BackupGptEntryArrayChecksum)
        );
        // The primary table is still readable.
        assert_eq!(
            read_partition_table(&mut disk).unwrap().partitions().len(),
            1
        );
    }

    #[test]
    fn partition_device_reads_relative_blocks_and_refuses_writes() {
        let mut disk = Gpt::new(2048).entry(0, 100, 109).build();
        disk.sector_mut(100)[0] = 0xA1;
        disk.sector_mut(109)[0] = 0xB2;
        disk.sector_mut(110)[0] = 0xC3;
        let partition = read_partition_table(&mut disk).unwrap().partitions()[0];

        let mut slice = PartitionDevice::new(&mut disk, &partition).unwrap();
        assert_eq!(slice.first_lba(), 100);
        assert_eq!(slice.block_count(), 10);

        let mut two = [0u8; 2 * SECTOR_SIZE];
        slice.read_blocks(0, 1, &mut two[..SECTOR_SIZE]).unwrap();
        assert_eq!(two[0], 0xA1);
        slice.read_blocks(8, 2, &mut two).unwrap();
        assert_eq!(two[SECTOR_SIZE], 0xB2);

        // Block 10 of the slice would be block 110 of the disk.
        assert_eq!(
            slice.read_blocks(9, 2, &mut two),
            Err(BlockError::OutOfRange)
        );
        assert_eq!(
            slice.read_blocks(u64::MAX, 1, &mut two[..SECTOR_SIZE]),
            Err(BlockError::ArithmeticOverflow)
        );
        assert_eq!(
            slice.write_blocks(0, 1, &two[..SECTOR_SIZE]),
            Err(BlockError::ReadOnly)
        );
        assert_eq!(slice.flush(), Err(BlockError::ReadOnly));
    }

    #[test]
    fn writable_partition_device_writes_only_inside_the_partition() {
        let mut disk = Gpt::new(2048).entry(0, 100, 109).build();
        disk.allow_writes();
        let before = disk.bytes.clone();
        let partition = read_partition_table(&mut disk).unwrap().partitions()[0];

        let mut slice = PartitionDevice::new_writable(&mut disk, &partition).unwrap();
        let data = [0x5Au8; 2 * SECTOR_SIZE];
        slice.write_blocks(8, 2, &data).unwrap();
        slice.flush().unwrap();
        // Past the end, and overflowing: refused before reaching the disk.
        assert_eq!(slice.write_blocks(9, 2, &data), Err(BlockError::OutOfRange));
        assert_eq!(
            slice.write_blocks(u64::MAX, 1, &data[..SECTOR_SIZE]),
            Err(BlockError::ArithmeticOverflow)
        );
        let mut back = [0u8; 2 * SECTOR_SIZE];
        slice.read_blocks(8, 2, &mut back).unwrap();
        assert_eq!(back, data);
        assert_eq!((disk.writes, disk.flushes), (1, 1));

        // Only blocks 108 and 109 of the disk changed.
        for lba in 0..2048 {
            let range = lba * SECTOR_SIZE..(lba + 1) * SECTOR_SIZE;
            if lba == 108 || lba == 109 {
                assert!(disk.bytes[range].iter().all(|&byte| byte == 0x5A));
            } else {
                assert_eq!(disk.bytes[range.clone()], before[range], "block {lba}");
            }
        }
    }

    #[test]
    fn partition_device_rejects_partitions_outside_the_device() {
        let mut disk = Disk::new(64);
        let mut partition = Partition {
            table_index: 0,
            first_lba: 60,
            block_count: 5,
            partition_type: PartitionType::Mbr(0x83),
        };
        assert!(matches!(
            PartitionDevice::new(&mut disk, &partition),
            Err(PartitionError::PartitionOutOfRange)
        ));
        partition.block_count = 0;
        assert!(matches!(
            PartitionDevice::new(&mut disk, &partition),
            Err(PartitionError::PartitionOutOfRange)
        ));
        partition.first_lba = u64::MAX;
        partition.block_count = 2;
        assert!(matches!(
            PartitionDevice::new(&mut disk, &partition),
            Err(PartitionError::ArithmeticOverflow)
        ));
    }
}
