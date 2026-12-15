//! C ABI for virtio PCI discovery and the first virtio-blk read.
//!
//! The C kernel walks the PCI bus and, for each function, asks Rust whether
//! it is a virtio device and whether its capability list describes a usable
//! modern register layout. Rust reads configuration space only through the
//! callback the caller supplies, and never writes it.
//!
//! [`starstruck_rust_virtio_blk_read_sector`] drives one read-only request on
//! a virtio-blk device whose registers and DMA pages the C side has mapped,
//! and always resets the device before returning so no DMA stays active.

use core::ffi::c_void;
use core::ptr;

use super::blk::{
    BlkError, DmaRegion, MmioBlkTransport, SECTOR_SIZE, ScratchError, VirtioBlk, VirtioBlockDevice,
    write_test_pattern,
};
use super::gpu::{GpuError, VirtioGpu, VirtioGpuDisplay, draw_test_picture};
use super::pci::{
    BarKind, PciConfigSpace, VirtioCapabilityError, VirtioDeviceKind, VirtioRegion,
    classify_device, decode_bar, parse_virtio_capabilities,
};
use crate::drivers::display::Rect;
use crate::storage::block::BlockDevice;
use crate::storage::exfat::ExfatFileSystem;
use crate::storage::ext2::Ext2FileSystem;
use crate::storage::fat::{FatFileSystem, FatType};
use crate::storage::fs::{FileSystem, FsError, NodeKind};
use crate::storage::ntfs::NtfsFileSystem;
use crate::storage::partition::{
    PartitionDevice, PartitionError, PartitionTable, TableKind, check_gpt_backup,
    read_partition_table,
};
use core::cell::UnsafeCell;
use core::sync::atomic::{AtomicBool, Ordering};

/// Reads one dword of the probed function's configuration space.
///
/// Must return non-zero and store the value on success, or return zero.
pub type PciConfigReadFn =
    unsafe extern "C" fn(context: *mut c_void, offset: u8, value: *mut u32) -> i32;

pub const PROBE_NOT_VIRTIO: u32 = 0;
pub const PROBE_OK: u32 = 1;
pub const PROBE_INVALID_LAYOUT: u32 = 2;
pub const PROBE_BAD_ARGUMENT: u32 = 3;

pub const KIND_OTHER: u32 = 0xFFFF;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct VirtioRegionFfi {
    pub bar: u32,
    pub offset: u32,
    pub length: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct VirtioPciProbeResult {
    /// Virtio device type (2 = block), or [`KIND_OTHER`].
    pub kind: u32,
    /// 1-based [`VirtioCapabilityError`] code when the layout is invalid.
    pub error: u32,
    pub has_device_config: u32,
    pub notify_offset_multiplier: u32,
    pub common: VirtioRegionFfi,
    pub notify: VirtioRegionFfi,
    pub isr: VirtioRegionFfi,
    pub device: VirtioRegionFfi,
}

const fn kind_code(kind: VirtioDeviceKind) -> u32 {
    match kind {
        VirtioDeviceKind::Network => 1,
        VirtioDeviceKind::Block => 2,
        VirtioDeviceKind::Console => 3,
        VirtioDeviceKind::Entropy => 4,
        VirtioDeviceKind::Gpu => 16,
        VirtioDeviceKind::Input => 18,
        VirtioDeviceKind::Other(_) => KIND_OTHER,
    }
}

const fn error_code(error: VirtioCapabilityError) -> u32 {
    match error {
        VirtioCapabilityError::ConfigRead => 1,
        VirtioCapabilityError::NoCapabilityList => 2,
        VirtioCapabilityError::InvalidCapabilityPointer => 3,
        VirtioCapabilityError::CapabilityListTooLong => 4,
        VirtioCapabilityError::MalformedVirtioCapability => 5,
        VirtioCapabilityError::RegionOverflow => 6,
        VirtioCapabilityError::MissingCommonConfig => 7,
        VirtioCapabilityError::MissingNotifyConfig => 8,
        VirtioCapabilityError::MissingIsrConfig => 9,
        VirtioCapabilityError::MissingDeviceConfig => 10,
    }
}

const fn region(r: VirtioRegion) -> VirtioRegionFfi {
    VirtioRegionFfi {
        bar: r.bar as u32,
        offset: r.offset,
        length: r.length,
    }
}

struct CallbackConfig {
    read: PciConfigReadFn,
    context: *mut c_void,
}

impl PciConfigSpace for CallbackConfig {
    fn read_dword(&mut self, offset: u8) -> Result<u32, VirtioCapabilityError> {
        let mut value = 0u32;
        // SAFETY: the caller of `starstruck_rust_virtio_pci_probe` guarantees
        // that `read` is valid to call with `context`, and `value` is a live
        // local the callback may write.
        let ok = unsafe { (self.read)(self.context, offset, &mut value) };
        if ok != 0 {
            Ok(value)
        } else {
            Err(VirtioCapabilityError::ConfigRead)
        }
    }
}

/// Classify one PCI function and, if it is virtio, parse its capabilities.
///
/// Returns [`PROBE_NOT_VIRTIO`], [`PROBE_OK`] (layout written to `output`),
/// [`PROBE_INVALID_LAYOUT`] (`output.kind` and `output.error` set), or
/// [`PROBE_BAD_ARGUMENT`] when `read` or `output` is null.
///
/// # Safety
///
/// `output` must be null or valid for a write of `VirtioPciProbeResult`.
/// `read` must be safe to call with `context` for any dword-aligned offset
/// in 0..=0xFC for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_pci_probe(
    vendor_id: u16,
    device_id: u16,
    read: Option<PciConfigReadFn>,
    context: *mut c_void,
    output: *mut VirtioPciProbeResult,
) -> u32 {
    let Some(read) = read else {
        return PROBE_BAD_ARGUMENT;
    };
    if output.is_null() {
        return PROBE_BAD_ARGUMENT;
    }
    let Some(kind) = classify_device(vendor_id, device_id) else {
        return PROBE_NOT_VIRTIO;
    };
    let mut result = VirtioPciProbeResult {
        kind: kind_code(kind),
        ..VirtioPciProbeResult::default()
    };
    let mut config = CallbackConfig { read, context };
    let status = match parse_virtio_capabilities(&mut config) {
        Ok(layout) => {
            result.common = region(layout.common);
            result.notify = region(layout.notify);
            result.isr = region(layout.isr);
            result.notify_offset_multiplier = layout.notify_offset_multiplier;
            if let Some(device) = layout.device {
                result.has_device_config = 1;
                result.device = region(device);
            }
            PROBE_OK
        }
        Err(error) => {
            result.error = error_code(error);
            PROBE_INVALID_LAYOUT
        }
    };
    // SAFETY: checked non-null above; the caller guarantees it is writable.
    unsafe { output.write(result) };
    status
}

/// Highest physical address bit a device region may reach (52-bit physical).
const PHYSICAL_ADDRESS_LIMIT: u64 = 1 << 52;

/// Resolve a virtio register region to a physical address.
///
/// `bar_low` and `bar_high` are the raw BAR register and the one after it
/// (only used for a 64-bit BAR). Only memory BARs are accepted. Returns 1 and
/// stores the address on success, 0 on any failure. Reads nothing itself.
///
/// # Safety
///
/// `physical_out` must be null or valid for a `u64` write.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_region_physical(
    bar_low: u32,
    bar_high: u32,
    region_offset: u32,
    region_length: u32,
    physical_out: *mut u64,
) -> u32 {
    if physical_out.is_null() || region_length == 0 {
        return 0;
    }
    let base = match decode_bar(bar_low, bar_high) {
        BarKind::Memory32 { address, .. } => u64::from(address),
        BarKind::Memory64 { address, .. } => address,
        _ => return 0,
    };
    let Some(start) = base.checked_add(u64::from(region_offset)) else {
        return 0;
    };
    match start.checked_add(u64::from(region_length)) {
        Some(end) if end <= PHYSICAL_ADDRESS_LIMIT => {
            // SAFETY: checked non-null above; caller guarantees validity.
            unsafe { physical_out.write(start) };
            1
        }
        _ => 0,
    }
}

/// Mapped register windows of one virtio-blk device.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct VirtioBlkMmioFfi {
    pub common: u64,
    pub notify: u64,
    pub device: u64,
    pub common_length: u32,
    pub notify_length: u32,
    pub device_length: u32,
    pub notify_offset_multiplier: u32,
}

/// One page of DMA memory: its kernel pointer and its bus (physical) address.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct VirtioDmaPageFfi {
    pub virt: u64,
    pub phys: u64,
}

pub const BLK_READ_OK: u32 = 0;
pub const BLK_READ_BAD_ARGUMENT: u32 = 1;
pub const BLK_READ_INIT_FAILED: u32 = 2;
pub const BLK_READ_REQUEST_FAILED: u32 = 3;
/// The device could not be reset: DMA may still be active, so the caller
/// must not reuse or release the DMA pages.
pub const BLK_READ_RESET_FAILED: u32 = 4;
/// Scratch write check only: sector 0 lacks the writable scratch signature,
/// so nothing was written.
pub const BLK_NOT_SCRATCH: u32 = 5;
/// Scratch write check only: the sector read back differs from the write.
pub const BLK_VERIFY_MISMATCH: u32 = 6;
/// Partition scan only: the disk has no acceptable partition table. The
/// detail code says why (see `partition_error_code`).
pub const BLK_PARTITION_INVALID: u32 = 7;
/// File read only: a volume of the requested format was found but is
/// damaged. The detail code says why (see `fs_error_code`).
pub const BLK_FS_INVALID: u32 = 8;
/// File read only: no partition holds a volume of the requested format
/// (detail 0), or the volume has no file at the path (detail is an
/// `fs_error_code`).
pub const BLK_FS_NOT_FOUND: u32 = 9;
/// File write only: the volume was found but refused the write, for example
/// because it is full, needs a check, or the name is not a plain 8.3 name.
/// The detail code says why (see `fs_error_code`).
pub const BLK_FS_WRITE_REFUSED: u32 = 10;

/// File read: which format to look for.
pub const FS_KIND_FAT: u32 = 1;
pub const FS_KIND_EXT2: u32 = 2;
pub const FS_KIND_EXFAT: u32 = 3;
pub const FS_KIND_NTFS: u32 = 4;

/// File read result: `format` for an ext2 volume. FAT volumes report 12, 16
/// or 32.
pub const FORMAT_EXT2: u32 = 2;
/// File read result: `format` for an exFAT volume.
pub const FORMAT_EXFAT: u32 = 3;
/// File read result: `format` for an NTFS volume.
pub const FORMAT_NTFS: u32 = 4;

/// Longest path, in bytes, that a file read accepts from the caller.
pub const FILE_READ_MAX_PATH: usize = 256;
/// Number of bytes from the start of the file that a file read copies out.
pub const FILE_READ_PREFIX_LEN: usize = 64;

/// Most bytes a file write accepts from the caller.
pub const FILE_WRITE_MAX_DATA: usize = 512;

/// File write result: what happened to the file.
pub const FILE_WRITE_CREATED: u32 = 1;
pub const FILE_WRITE_REPLACED: u32 = 2;

/// Partition scan result: table kinds.
pub const PARTITION_KIND_MBR: u32 = 1;
pub const PARTITION_KIND_GPT: u32 = 2;

/// Number of bytes of the first partition's first block that a partition scan
/// copies out, so the caller can check a known marker.
pub const PARTITION_PREFIX_LEN: usize = 32;

/// Partition scan result: backup GPT state. An MBR disk has no backup.
pub const GPT_BACKUP_NOT_CHECKED: u32 = 0;
pub const GPT_BACKUP_VERIFIED: u32 = 1;
/// The backup header or array is damaged or disagrees with the primary;
/// `gpt_backup_detail` says why. The primary table is still reported, and
/// nothing is repaired.
pub const GPT_BACKUP_PROBLEM: u32 = 2;

/// What a read-only partition scan found.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct VirtioBlkPartitionScanFfi {
    /// `PARTITION_KIND_MBR` or `PARTITION_KIND_GPT`.
    pub kind: u32,
    /// Number of used partitions.
    pub count: u32,
    /// First LBA and size of the first partition (zero when there is none).
    pub first_lba: u64,
    pub block_count: u64,
    /// Start of block 0 of the first partition, read through `PartitionDevice`.
    pub first_block_prefix: [u8; PARTITION_PREFIX_LEN],
    /// One of the `GPT_BACKUP_*` values.
    pub gpt_backup: u32,
    /// For `GPT_BACKUP_PROBLEM`, a `partition_error_code`; otherwise 0.
    pub gpt_backup_detail: u32,
}

/// What a read-only file read found.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct VirtioBlkFileReadFfi {
    /// Slot of the partition holding the volume in its table (0-based).
    pub partition_index: u32,
    /// 12, 16 or 32 for FAT; `FORMAT_EXT2` for ext2; `FORMAT_EXFAT` for exFAT;
    /// `FORMAT_NTFS` for NTFS.
    pub format: u32,
    /// Size of the file in bytes, from its directory entry.
    pub file_size: u64,
    /// Bytes copied into `data` (at most `FILE_READ_PREFIX_LEN`).
    pub bytes_read: u32,
    pub reserved: u32,
    /// Start of the file.
    pub data: [u8; FILE_READ_PREFIX_LEN],
}

impl Default for VirtioBlkFileReadFfi {
    fn default() -> Self {
        Self {
            partition_index: 0,
            format: 0,
            file_size: 0,
            bytes_read: 0,
            reserved: 0,
            data: [0; FILE_READ_PREFIX_LEN],
        }
    }
}

/// What a file write did.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct VirtioBlkFileWriteFfi {
    /// Slot of the partition holding the volume in its table (0-based).
    pub partition_index: u32,
    /// 16 or 32.
    pub format: u32,
    /// `FILE_WRITE_CREATED` or `FILE_WRITE_REPLACED`.
    pub action: u32,
    /// Bytes written, and read back through a fresh read-only mount.
    pub bytes_written: u32,
}

const DMA_PAGE_SIZE: usize = 4096;
const POLL_LIMIT: u32 = 10_000_000;

const fn blk_error_code(error: BlkError) -> u32 {
    match error {
        BlkError::Transport(_) => 1,
        BlkError::Queue(_) => 2,
        BlkError::BadRegion => 3,
        BlkError::QueueUnavailable => 4,
        BlkError::QueueTooSmall => 5,
        BlkError::NotifyOutOfRange => 6,
        BlkError::DeviceConfigRead => 7,
        BlkError::EmptyDisk => 8,
        BlkError::SectorOutOfRange => 9,
        BlkError::Timeout => 10,
        BlkError::UnexpectedCompletion => 11,
        BlkError::ShortTransfer => 12,
        BlkError::DeviceStatus(_) => 13,
        BlkError::ReadOnly => 14,
        BlkError::FlushUnsupported => 17,
    }
}

/// Detail code for a scratch check refused because it named sector 0.
const DETAIL_PROTECTED_SECTOR: u32 = 15;
/// Detail code for a transfer the block layer refused before any request.
const DETAIL_BLOCK_LAYER: u32 = 16;

/// Detail code for `BLK_PARTITION_INVALID`.
const fn partition_error_code(error: PartitionError) -> u32 {
    match error {
        PartitionError::Io(_) => 1,
        PartitionError::UnsupportedBlockSize => 2,
        PartitionError::DeviceTooSmall => 3,
        PartitionError::NoPartitionTable => 4,
        PartitionError::InvalidMbrEntry => 5,
        PartitionError::ExtendedPartitionUnsupported => 6,
        PartitionError::InvalidProtectiveMbr => 7,
        PartitionError::PartitionOutOfRange => 8,
        PartitionError::OverlappingPartitions => 9,
        PartitionError::TooManyPartitions => 10,
        PartitionError::BadGptSignature => 11,
        PartitionError::InvalidGptHeader => 12,
        PartitionError::GptHeaderChecksum => 13,
        PartitionError::InvalidGptEntryArray => 14,
        PartitionError::GptEntryArrayChecksum => 15,
        PartitionError::InvalidGptEntry => 16,
        PartitionError::ArithmeticOverflow => 17,
        PartitionError::NotGpt => 18,
        PartitionError::InvalidBackupGptHeader => 19,
        PartitionError::BackupGptMismatch => 20,
        PartitionError::BackupGptEntryArrayChecksum => 21,
    }
}

/// Detail code for `BLK_FS_INVALID` and `BLK_FS_NOT_FOUND`.
const fn fs_error_code(error: FsError) -> u32 {
    match error {
        FsError::Io(_) => 1,
        FsError::NotThisFormat => 2,
        FsError::Unsupported => 3,
        FsError::Corrupt => 4,
        FsError::NotFound => 5,
        FsError::NotADirectory => 6,
        FsError::NotAFile => 7,
        FsError::InvalidPath => 8,
        FsError::PathTooDeep => 9,
        FsError::ReadOnly => 10,
        FsError::NeedsCheck => 11,
        FsError::NoSpace => 12,
        FsError::AlreadyExists => 13,
        FsError::NotEmpty => 14,
    }
}

/// Map a filesystem error that is not an I/O failure to `(status, detail)`.
const fn fs_failure(error: FsError) -> (u32, u32) {
    let status = match error {
        FsError::NotFound | FsError::NotADirectory | FsError::NotAFile => BLK_FS_NOT_FOUND,
        FsError::InvalidPath | FsError::PathTooDeep => BLK_READ_BAD_ARGUMENT,
        _ => BLK_FS_INVALID,
    };
    (status, fs_error_code(error))
}

fn summarize_partitions(table: &PartitionTable) -> VirtioBlkPartitionScanFfi {
    let mut scan = VirtioBlkPartitionScanFfi {
        kind: match table.kind() {
            TableKind::Mbr => PARTITION_KIND_MBR,
            TableKind::Gpt => PARTITION_KIND_GPT,
        },
        // At most `MAX_PARTITIONS`, so this always fits.
        count: table.partitions().len() as u32,
        ..VirtioBlkPartitionScanFfi::default()
    };
    if let Some(first) = table.partitions().first() {
        scan.first_lba = first.first_lba;
        scan.block_count = first.block_count;
    }
    scan
}

/// Read the partition table and block 0 of the first partition from any
/// block device, and for GPT also check the backup header. Reads only; maps
/// failures to `(status, detail)` codes. A bad backup GPT is reported in the
/// result rather than failing the scan, because the primary table is valid.
fn scan_partitions<D: BlockDevice>(
    disk: &mut D,
    io_detail: impl Fn(&D) -> u32,
) -> Result<VirtioBlkPartitionScanFfi, (u32, u32)> {
    let table = match read_partition_table(disk) {
        Ok(table) => table,
        Err(PartitionError::Io(_)) => return Err((BLK_READ_REQUEST_FAILED, io_detail(disk))),
        Err(error) => return Err((BLK_PARTITION_INVALID, partition_error_code(error))),
    };
    let mut scan = summarize_partitions(&table);
    if table.kind() == TableKind::Gpt {
        match check_gpt_backup(disk) {
            Ok(()) => scan.gpt_backup = GPT_BACKUP_VERIFIED,
            Err(PartitionError::Io(_)) => return Err((BLK_READ_REQUEST_FAILED, io_detail(disk))),
            Err(error) => {
                scan.gpt_backup = GPT_BACKUP_PROBLEM;
                scan.gpt_backup_detail = partition_error_code(error);
            }
        }
    }
    if let Some(first) = table.partitions().first() {
        let mut block = [0u8; SECTOR_SIZE];
        let read = PartitionDevice::new(&mut *disk, first)
            .map_err(|error| (BLK_PARTITION_INVALID, partition_error_code(error)))?
            .read_blocks(0, 1, &mut block);
        if read.is_err() {
            return Err((BLK_READ_REQUEST_FAILED, io_detail(disk)));
        }
        scan.first_block_prefix
            .copy_from_slice(&block[..PARTITION_PREFIX_LEN]);
    }
    Ok(scan)
}

/// Which on-disk format a file read looks for.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum VolumeKind {
    Fat,
    Ext2,
    Exfat,
    Ntfs,
}

/// A mount result as the partition search uses it: `Ok(Some)` to read from
/// the volume, `Ok(None)` to skip the partition, `Err` to stop.
type Mounted<F> = Result<Option<F>, Result<FsError, (u32, u32)>>;

fn mounted<F>(result: Result<F, FsError>) -> Mounted<F> {
    match result {
        Ok(fs) => Ok(Some(fs)),
        Err(FsError::NotThisFormat | FsError::Unsupported) => Ok(None),
        Err(error) => Err(Ok(error)),
    }
}

fn copy_file_start<F: FileSystem>(
    fs: &mut F,
    path: &[u8],
    result: &mut VirtioBlkFileReadFfi,
) -> Result<(), FsError> {
    let node = fs.lookup(path)?;
    if node.kind != NodeKind::File {
        return Err(FsError::NotAFile);
    }
    let read = fs.read(&node, 0, &mut result.data)?;
    result.file_size = node.size;
    // At most `FILE_READ_PREFIX_LEN`, so this always fits.
    result.bytes_read = read as u32;
    Ok(())
}

/// Find the first partition holding a volume of `kind` and copy the start of
/// the file at `path` out of it. Reads only. A partition in another format
/// (or a variant the reader does not support, such as ext4) is
/// skipped; a volume of `kind` that is damaged stops the search, because
/// guessing past a corrupt volume would hide the problem.
fn read_volume_file<D: BlockDevice>(
    disk: &mut D,
    kind: VolumeKind,
    path: &[u8],
    io_detail: impl Fn(&D) -> u32,
) -> Result<VirtioBlkFileReadFfi, (u32, u32)> {
    let table = match read_partition_table(disk) {
        Ok(table) => table,
        Err(PartitionError::Io(_)) => return Err((BLK_READ_REQUEST_FAILED, io_detail(disk))),
        Err(error) => return Err((BLK_PARTITION_INVALID, partition_error_code(error))),
    };
    for partition in table.partitions() {
        // The filesystem borrows `disk`; keep it inside this block so the
        // I/O detail can be read from `disk` afterwards.
        let outcome = (|| {
            let mut device = PartitionDevice::new(&mut *disk, partition)
                .map_err(|error| Err((BLK_PARTITION_INVALID, partition_error_code(error))))?;
            let mut result = VirtioBlkFileReadFfi {
                partition_index: partition.table_index,
                ..VirtioBlkFileReadFfi::default()
            };
            match kind {
                VolumeKind::Fat => {
                    // An NTFS boot sector keeps FAT's layout; skip it rather
                    // than report it as a damaged FAT volume.
                    if NtfsFileSystem::has_signature(&mut device).map_err(Ok)? {
                        return Ok(None);
                    }
                    let Some(mut fs) = mounted(FatFileSystem::mount(device))? else {
                        return Ok(None);
                    };
                    result.format = match fs.fat_type() {
                        FatType::Fat12 => 12,
                        FatType::Fat16 => 16,
                        FatType::Fat32 => 32,
                    };
                    copy_file_start(&mut fs, path, &mut result).map_err(Ok)?;
                }
                VolumeKind::Ext2 => {
                    let Some(mut fs) = mounted(Ext2FileSystem::mount(device))? else {
                        return Ok(None);
                    };
                    result.format = FORMAT_EXT2;
                    copy_file_start(&mut fs, path, &mut result).map_err(Ok)?;
                }
                VolumeKind::Exfat => {
                    let Some(mut fs) = mounted(ExfatFileSystem::mount(device))? else {
                        return Ok(None);
                    };
                    result.format = FORMAT_EXFAT;
                    copy_file_start(&mut fs, path, &mut result).map_err(Ok)?;
                }
                VolumeKind::Ntfs => {
                    let Some(mut fs) = mounted(NtfsFileSystem::mount(device))? else {
                        return Ok(None);
                    };
                    result.format = FORMAT_NTFS;
                    copy_file_start(&mut fs, path, &mut result).map_err(Ok)?;
                }
            }
            Ok(Some(result))
        })();
        match outcome {
            Ok(Some(result)) => return Ok(result),
            Ok(None) => continue,
            Err(Ok(FsError::Io(_))) => return Err((BLK_READ_REQUEST_FAILED, io_detail(disk))),
            Err(Ok(error)) => return Err(fs_failure(error)),
            Err(Err(failure)) => return Err(failure),
        }
    }
    Err((BLK_FS_NOT_FOUND, 0))
}

/// Map a filesystem error from a write that is not an I/O failure to
/// `(status, detail)`.
const fn fs_write_failure(error: FsError) -> (u32, u32) {
    let status = match error {
        FsError::NotFound | FsError::NotADirectory | FsError::NotAFile => BLK_FS_NOT_FOUND,
        FsError::InvalidPath | FsError::PathTooDeep => BLK_READ_BAD_ARGUMENT,
        FsError::Corrupt | FsError::NotThisFormat => BLK_FS_INVALID,
        _ => BLK_FS_WRITE_REFUSED,
    };
    (status, fs_error_code(error))
}

/// Create or replace one file on a writable FAT volume, then mark the volume
/// clean again. The volume is marked clean even when the change is refused,
/// so a refusal leaves it as it was; a failure part way leaves the volume
/// marked dirty, which is what makes the next mount refuse writes until it is
/// checked.
fn change_fat_file<D: BlockDevice>(
    fs: &mut FatFileSystem<D>,
    path: &[u8],
    data: &[u8],
) -> Result<u32, FsError> {
    fs.begin_writes()?;
    let change = match fs.lookup(path) {
        Ok(node) if node.kind == NodeKind::File => {
            fs.replace_file(path, data).map(|()| FILE_WRITE_REPLACED)
        }
        Ok(_) => Err(FsError::NotAFile),
        Err(FsError::NotFound) => fs.create_file(path, data).map(|()| FILE_WRITE_CREATED),
        Err(error) => Err(error),
    };
    let ended = fs.end_writes();
    let action = change?;
    ended?;
    Ok(action)
}

/// Read the file at `path` back through a fresh read-only mount and check
/// that it holds exactly `data`.
fn verify_fat_file<D: BlockDevice>(device: D, path: &[u8], data: &[u8]) -> Result<bool, FsError> {
    let mut fs = FatFileSystem::mount(device)?;
    let node = fs.lookup(path)?;
    if node.kind != NodeKind::File || node.size != data.len() as u64 {
        return Ok(false);
    }
    let mut back = [0u8; FILE_WRITE_MAX_DATA];
    let read = fs.read(&node, 0, &mut back[..data.len()])?;
    Ok(read == data.len() && back[..read] == *data)
}

/// Find the first partition holding a FAT16 or FAT32 volume and create the
/// file at `path` with `data`, or replace it if it is already there; then
/// read it back through a fresh read-only mount. Partitions in other formats,
/// and FAT12 volumes (which the writer does not support), are skipped.
///
/// Writes go only to blocks inside that partition. The caller decides
/// whether the disk may be written at all.
fn write_volume_file<D: BlockDevice>(
    disk: &mut D,
    path: &[u8],
    data: &[u8],
    io_detail: impl Fn(&D) -> u32,
) -> Result<VirtioBlkFileWriteFfi, (u32, u32)> {
    if data.len() > FILE_WRITE_MAX_DATA {
        return Err((BLK_READ_BAD_ARGUMENT, 0));
    }
    let table = match read_partition_table(disk) {
        Ok(table) => table,
        Err(PartitionError::Io(_)) => return Err((BLK_READ_REQUEST_FAILED, io_detail(disk))),
        Err(error) => return Err((BLK_PARTITION_INVALID, partition_error_code(error))),
    };
    for partition in table.partitions() {
        let outcome = (|| {
            let device = PartitionDevice::new_writable(&mut *disk, partition)
                .map_err(|error| Err((BLK_PARTITION_INVALID, partition_error_code(error))))?;
            let Some(mut fs) = mounted(FatFileSystem::mount(device))? else {
                return Ok(None);
            };
            let format = match fs.fat_type() {
                FatType::Fat12 => return Ok(None),
                FatType::Fat16 => 16,
                FatType::Fat32 => 32,
            };
            let action = change_fat_file(&mut fs, path, data).map_err(Ok)?;
            let device = PartitionDevice::new(fs.into_device().into_parent(), partition)
                .map_err(|error| Err((BLK_PARTITION_INVALID, partition_error_code(error))))?;
            if !verify_fat_file(device, path, data).map_err(Ok)? {
                return Err(Err((BLK_VERIFY_MISMATCH, 0)));
            }
            Ok(Some(VirtioBlkFileWriteFfi {
                partition_index: partition.table_index,
                format,
                action,
                // At most `FILE_WRITE_MAX_DATA`, so this always fits.
                bytes_written: data.len() as u32,
            }))
        })();
        match outcome {
            Ok(Some(result)) => return Ok(result),
            Ok(None) => continue,
            Err(Ok(FsError::Io(_))) => return Err((BLK_READ_REQUEST_FAILED, io_detail(disk))),
            Err(Ok(error)) => return Err(fs_write_failure(error)),
            Err(Err(failure)) => return Err(failure),
        }
    }
    Err((BLK_FS_NOT_FOUND, 0))
}

fn dma_region(page: &VirtioDmaPageFfi) -> Option<DmaRegion> {
    if page.virt == 0
        || page.phys == 0
        || !page.virt.is_multiple_of(DMA_PAGE_SIZE as u64)
        || !page.phys.is_multiple_of(DMA_PAGE_SIZE as u64)
    {
        return None;
    }
    Some(DmaRegion {
        virt: page.virt as *mut u8,
        phys: page.phys,
        len: DMA_PAGE_SIZE,
    })
}

/// Bring up a virtio-blk device, run `work` against it, then reset it.
///
/// Returns one of the `BLK_*` codes; `work` returns `Err((code, detail))`.
/// `detail_out` receives 0 first and a driver error code on failure. The
/// device is reset before returning whenever initialization got far enough to
/// touch it; only [`BLK_READ_RESET_FAILED`] means that reset did not complete.
///
/// # Safety
///
/// As for [`starstruck_rust_virtio_blk_read_sector`].
unsafe fn blk_session(
    mmio: *const VirtioBlkMmioFfi,
    queue_page: *const VirtioDmaPageFfi,
    request_page: *const VirtioDmaPageFfi,
    capacity_out: *mut u64,
    detail_out: *mut u32,
    work: impl FnOnce(&mut VirtioBlk<'_, MmioBlkTransport>, DmaRegion) -> Result<(), (u32, u32)>,
) -> u32 {
    let report = |detail: u32| {
        if !detail_out.is_null() {
            // SAFETY: caller guarantees a non-null `detail_out` is writable.
            unsafe { detail_out.write(detail) };
        }
    };
    report(0);
    if mmio.is_null() || queue_page.is_null() || request_page.is_null() {
        return BLK_READ_BAD_ARGUMENT;
    }
    // SAFETY: checked non-null; caller guarantees they point to valid values.
    let (mmio, queue_page, request_page) = unsafe { (*mmio, *queue_page, *request_page) };
    let (Some(queue_mem), Some(request_mem)) = (dma_region(&queue_page), dma_region(&request_page))
    else {
        return BLK_READ_BAD_ARGUMENT;
    };
    if queue_page.phys == request_page.phys || queue_page.virt == request_page.virt {
        return BLK_READ_BAD_ARGUMENT;
    }
    // SAFETY: the caller guarantees the windows are mapped with these lengths.
    let transport = unsafe {
        MmioBlkTransport::new(
            mmio.common as *mut u8,
            mmio.common_length as usize,
            mmio.notify as *mut u8,
            mmio.notify_length as usize,
            mmio.notify_offset_multiplier,
            mmio.device as *mut u8,
            mmio.device_length as usize,
        )
    };
    let Some(mut transport) = transport else {
        return BLK_READ_BAD_ARGUMENT;
    };
    // SAFETY: the queue page meets `init`'s requirements (see above).
    let mut device = match unsafe { VirtioBlk::init(&mut transport, queue_mem, POLL_LIMIT) } {
        Ok(device) => device,
        Err(error) => {
            report(blk_error_code(error));
            // `init` resets the device on its own failure paths; a reset that
            // times out shows up as a transport error from negotiation.
            return BLK_READ_INIT_FAILED;
        }
    };
    if !capacity_out.is_null() {
        // SAFETY: caller guarantees a non-null `capacity_out` is writable.
        unsafe { capacity_out.write(device.capacity_sectors()) };
    }
    let result = work(&mut device, request_mem);
    if device.shutdown().is_err() {
        report(blk_error_code(BlkError::Transport(
            super::transport::TransportError::ResetTimeout,
        )));
        return BLK_READ_RESET_FAILED;
    }
    match result {
        Ok(()) => BLK_READ_OK,
        Err((code, detail)) => {
            report(detail);
            code
        }
    }
}

/// Initialize a virtio-blk device, read one sector, and reset the device.
///
/// Returns one of the `BLK_READ_*` codes. On failure, `detail_out` (if not
/// null) receives a non-zero code naming the driver error. The device is
/// reset before returning whenever initialization got far enough to touch
/// it; only [`BLK_READ_RESET_FAILED`] means that reset did not complete.
///
/// # Safety
///
/// `mmio` must describe uncached mappings of the device's common, notify and
/// device-config windows. `queue_page` and `request_page` must each be a
/// distinct, zeroed, page-aligned 4 KiB page that the device can reach at
/// `phys` and the CPU at `virt`, used by nothing else during the call.
/// `sector_out` must be valid for 512 bytes of writes, and `capacity_out` and
/// `detail_out` must be null or valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_blk_read_sector(
    mmio: *const VirtioBlkMmioFfi,
    queue_page: *const VirtioDmaPageFfi,
    request_page: *const VirtioDmaPageFfi,
    sector: u64,
    sector_out: *mut u8,
    capacity_out: *mut u64,
    detail_out: *mut u32,
) -> u32 {
    if sector_out.is_null() {
        if !detail_out.is_null() {
            // SAFETY: caller guarantees a non-null `detail_out` is writable.
            unsafe { detail_out.write(0) };
        }
        return BLK_READ_BAD_ARGUMENT;
    }
    let work = |device: &mut VirtioBlk<'_, MmioBlkTransport>, request_mem: DmaRegion| {
        let mut data = [0u8; SECTOR_SIZE];
        // SAFETY: the request page meets `read_sector`'s requirements.
        unsafe { device.read_sector(request_mem, sector, &mut data) }
            .map_err(|error| (BLK_READ_REQUEST_FAILED, blk_error_code(error)))?;
        // SAFETY: caller guarantees 512 writable bytes at `sector_out`.
        unsafe { ptr::copy_nonoverlapping(data.as_ptr(), sector_out, SECTOR_SIZE) };
        Ok(())
    };
    // SAFETY: forwarded from the caller.
    unsafe {
        blk_session(
            mmio,
            queue_page,
            request_page,
            capacity_out,
            detail_out,
            work,
        )
    }
}

/// Write the test pattern to `sector` of a disposable scratch disk, flush,
/// read it back and compare; then write, flush and verify the next two
/// sectors through the generic [`BlockDevice`] layer; then reset the device.
///
/// Nothing is written unless the device is writable, can flush, and its
/// sector 0 starts with the writable scratch signature ([`BLK_NOT_SCRATCH`]
/// otherwise);
/// sector 0 is never written. Returns one of the `BLK_*` codes.
///
/// # Safety
///
/// As for [`starstruck_rust_virtio_blk_read_sector`], without `sector_out`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_blk_scratch_write_check(
    mmio: *const VirtioBlkMmioFfi,
    queue_page: *const VirtioDmaPageFfi,
    request_page: *const VirtioDmaPageFfi,
    sector: u64,
    capacity_out: *mut u64,
    detail_out: *mut u32,
) -> u32 {
    let work = |device: &mut VirtioBlk<'_, MmioBlkTransport>, request_mem: DmaRegion| {
        // SAFETY: the request page meets the driver's requirements.
        unsafe { device.scratch_write_check(request_mem, sector) }.map_err(
            |error| match error {
                ScratchError::Blk(error) => (BLK_READ_REQUEST_FAILED, blk_error_code(error)),
                ScratchError::NotScratch => (BLK_NOT_SCRATCH, 0),
                ScratchError::ProtectedSector => (BLK_READ_BAD_ARGUMENT, DETAIL_PROTECTED_SECTOR),
                ScratchError::VerifyMismatch => (BLK_VERIFY_MISMATCH, 0),
            },
        )?;
        // The disk is now known to be a writable, signed scratch disk. Run the
        // next two sectors through the generic block layer as one transfer.
        let first = sector.checked_add(1).ok_or((BLK_READ_BAD_ARGUMENT, 0))?;
        let mut expected = [0u8; 2 * SECTOR_SIZE];
        expected[..SECTOR_SIZE].copy_from_slice(&write_test_pattern(first));
        expected[SECTOR_SIZE..].copy_from_slice(&write_test_pattern(
            first.checked_add(1).ok_or((BLK_READ_BAD_ARGUMENT, 0))?,
        ));
        // SAFETY: as above.
        let mut disk = unsafe { VirtioBlockDevice::new(device, request_mem) }
            .map_err(|error| (BLK_READ_REQUEST_FAILED, blk_error_code(error)))?;
        let block_failure = |disk: &VirtioBlockDevice<'_, '_, MmioBlkTransport>| {
            (
                BLK_READ_REQUEST_FAILED,
                disk.last_error().map_or(DETAIL_BLOCK_LAYER, blk_error_code),
            )
        };
        if disk.write_blocks(first, 2, &expected).is_err() {
            return Err(block_failure(&disk));
        }
        if disk.flush().is_err() {
            return Err(block_failure(&disk));
        }
        let mut back = [0u8; 2 * SECTOR_SIZE];
        if disk.read_blocks(first, 2, &mut back).is_err() {
            return Err(block_failure(&disk));
        }
        if back != expected {
            return Err((BLK_VERIFY_MISMATCH, 0));
        }
        Ok(())
    };
    // SAFETY: forwarded from the caller.
    unsafe {
        blk_session(
            mmio,
            queue_page,
            request_page,
            capacity_out,
            detail_out,
            work,
        )
    }
}

/// Read the partition table of a virtio-blk disk through the generic block
/// layer, and block 0 of its first partition, then reset the device. Reads
/// only: this never writes to the disk.
///
/// # Safety
/// As for [`starstruck_rust_virtio_blk_read_sector`]; `scan_out` must be null
/// or point to a writable [`VirtioBlkPartitionScanFfi`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_blk_partition_scan(
    mmio: *const VirtioBlkMmioFfi,
    queue_page: *const VirtioDmaPageFfi,
    request_page: *const VirtioDmaPageFfi,
    scan_out: *mut VirtioBlkPartitionScanFfi,
    capacity_out: *mut u64,
    detail_out: *mut u32,
) -> u32 {
    if scan_out.is_null() {
        if !detail_out.is_null() {
            // SAFETY: caller guarantees a non-null `detail_out` is writable.
            unsafe { detail_out.write(0) };
        }
        return BLK_READ_BAD_ARGUMENT;
    }
    let work = |device: &mut VirtioBlk<'_, MmioBlkTransport>, request_mem: DmaRegion| {
        // SAFETY: the request page meets the driver's requirements.
        let mut disk = unsafe { VirtioBlockDevice::new(device, request_mem) }
            .map_err(|error| (BLK_READ_REQUEST_FAILED, blk_error_code(error)))?;
        let detail = |disk: &VirtioBlockDevice<'_, '_, MmioBlkTransport>| {
            disk.last_error().map_or(DETAIL_BLOCK_LAYER, blk_error_code)
        };
        let scan = scan_partitions(&mut disk, detail)?;
        // SAFETY: caller guarantees `scan_out` is writable.
        unsafe { scan_out.write(scan) };
        Ok(())
    };
    // SAFETY: forwarded from the caller.
    unsafe {
        blk_session(
            mmio,
            queue_page,
            request_page,
            capacity_out,
            detail_out,
            work,
        )
    }
}

/// Find the first partition of format `kind` (`FS_KIND_FAT`, `FS_KIND_EXT2`,
/// `FS_KIND_EXFAT` or `FS_KIND_NTFS`) on a virtio-blk disk and read the start
/// of the file at `path` (bytes, `/`-separated; FAT ignores ASCII case, exFAT
/// and NTFS ignore case through the volume's up-case table, ext2 does not),
/// then reset the device. Reads only: this never writes to the disk.
///
/// # Safety
/// As for [`starstruck_rust_virtio_blk_read_sector`]; `path` must point to
/// `path_len` readable bytes, and `result_out` must be null or point to a
/// writable [`VirtioBlkFileReadFfi`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_blk_file_read(
    mmio: *const VirtioBlkMmioFfi,
    queue_page: *const VirtioDmaPageFfi,
    request_page: *const VirtioDmaPageFfi,
    kind: u32,
    path: *const u8,
    path_len: usize,
    result_out: *mut VirtioBlkFileReadFfi,
    capacity_out: *mut u64,
    detail_out: *mut u32,
) -> u32 {
    let kind = match kind {
        FS_KIND_FAT => Some(VolumeKind::Fat),
        FS_KIND_EXT2 => Some(VolumeKind::Ext2),
        FS_KIND_EXFAT => Some(VolumeKind::Exfat),
        FS_KIND_NTFS => Some(VolumeKind::Ntfs),
        _ => None,
    };
    let Some(kind) = kind.filter(|_| {
        !result_out.is_null() && !path.is_null() && path_len != 0 && path_len <= FILE_READ_MAX_PATH
    }) else {
        if !detail_out.is_null() {
            // SAFETY: caller guarantees a non-null `detail_out` is writable.
            unsafe { detail_out.write(0) };
        }
        return BLK_READ_BAD_ARGUMENT;
    };
    // Copy the path first so nothing below reads caller memory again.
    let mut path_copy = [0u8; FILE_READ_MAX_PATH];
    // SAFETY: checked non-null; the caller guarantees `path_len` readable
    // bytes, and `path_len` fits the local buffer.
    path_copy[..path_len].copy_from_slice(unsafe { core::slice::from_raw_parts(path, path_len) });
    let path = &path_copy[..path_len];
    let work = |device: &mut VirtioBlk<'_, MmioBlkTransport>, request_mem: DmaRegion| {
        // SAFETY: the request page meets the driver's requirements.
        let mut disk = unsafe { VirtioBlockDevice::new(device, request_mem) }
            .map_err(|error| (BLK_READ_REQUEST_FAILED, blk_error_code(error)))?;
        let detail = |disk: &VirtioBlockDevice<'_, '_, MmioBlkTransport>| {
            disk.last_error().map_or(DETAIL_BLOCK_LAYER, blk_error_code)
        };
        let result = read_volume_file(&mut disk, kind, path, detail)?;
        // SAFETY: caller guarantees `result_out` is writable.
        unsafe { result_out.write(result) };
        Ok(())
    };
    // SAFETY: forwarded from the caller.
    unsafe {
        blk_session(
            mmio,
            queue_page,
            request_page,
            capacity_out,
            detail_out,
            work,
        )
    }
}

/// Create or replace the file at `path` (bytes, `/`-separated, 8.3 names)
/// with `data` on the first FAT16 or FAT32 volume of a disposable scratch
/// disk, read it back through a fresh mount, then reset the device.
///
/// Nothing is written unless the device is writable, can flush, and its
/// sector 0 starts with the writable scratch signature ([`BLK_NOT_SCRATCH`]
/// otherwise). Writes stay inside the chosen partition and follow the FAT
/// write order in `docs/architecture/storage-write-safety.md`. Returns one of
/// the `BLK_*` codes.
///
/// # Safety
/// As for [`starstruck_rust_virtio_blk_read_sector`]; `path` must point to
/// `path_len` readable bytes, `data` to `data_len` readable bytes (or be null
/// with `data_len` 0), and `result_out` must point to a writable
/// [`VirtioBlkFileWriteFfi`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_blk_file_write(
    mmio: *const VirtioBlkMmioFfi,
    queue_page: *const VirtioDmaPageFfi,
    request_page: *const VirtioDmaPageFfi,
    path: *const u8,
    path_len: usize,
    data: *const u8,
    data_len: usize,
    result_out: *mut VirtioBlkFileWriteFfi,
    capacity_out: *mut u64,
    detail_out: *mut u32,
) -> u32 {
    let arguments_ok = !result_out.is_null()
        && !path.is_null()
        && path_len != 0
        && path_len <= FILE_READ_MAX_PATH
        && data_len <= FILE_WRITE_MAX_DATA
        && (data_len == 0 || !data.is_null());
    if !arguments_ok {
        if !detail_out.is_null() {
            // SAFETY: caller guarantees a non-null `detail_out` is writable.
            unsafe { detail_out.write(0) };
        }
        return BLK_READ_BAD_ARGUMENT;
    }
    // Copy the arguments first so nothing below reads caller memory again.
    let mut path_copy = [0u8; FILE_READ_MAX_PATH];
    // SAFETY: checked non-null; the caller guarantees `path_len` readable
    // bytes, and `path_len` fits the local buffer.
    path_copy[..path_len].copy_from_slice(unsafe { core::slice::from_raw_parts(path, path_len) });
    let path = &path_copy[..path_len];
    let mut data_copy = [0u8; FILE_WRITE_MAX_DATA];
    if data_len != 0 {
        // SAFETY: checked non-null; the caller guarantees `data_len` readable
        // bytes, and `data_len` fits the local buffer.
        data_copy[..data_len]
            .copy_from_slice(unsafe { core::slice::from_raw_parts(data, data_len) });
    }
    let data = &data_copy[..data_len];
    let work = |device: &mut VirtioBlk<'_, MmioBlkTransport>, request_mem: DmaRegion| {
        // SAFETY: the request page meets the driver's requirements.
        unsafe { device.require_writable_scratch(request_mem) }.map_err(|error| match error {
            ScratchError::Blk(error) => (BLK_READ_REQUEST_FAILED, blk_error_code(error)),
            ScratchError::NotScratch => (BLK_NOT_SCRATCH, 0),
            ScratchError::ProtectedSector => (BLK_READ_BAD_ARGUMENT, DETAIL_PROTECTED_SECTOR),
            ScratchError::VerifyMismatch => (BLK_VERIFY_MISMATCH, 0),
        })?;
        // SAFETY: as above.
        let mut disk = unsafe { VirtioBlockDevice::new(device, request_mem) }
            .map_err(|error| (BLK_READ_REQUEST_FAILED, blk_error_code(error)))?;
        let detail = |disk: &VirtioBlockDevice<'_, '_, MmioBlkTransport>| {
            disk.last_error().map_or(DETAIL_BLOCK_LAYER, blk_error_code)
        };
        let result = write_volume_file(&mut disk, path, data, detail)?;
        // SAFETY: caller guarantees `result_out` is writable.
        unsafe { result_out.write(result) };
        Ok(())
    };
    // SAFETY: forwarded from the caller.
    unsafe {
        blk_session(
            mmio,
            queue_page,
            request_page,
            capacity_out,
            detail_out,
            work,
        )
    }
}

/// Memory the CPU draws into and virtio-gpu reads: one physically contiguous
/// run, page aligned.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct VirtioGpuBackingFfi {
    pub virt: u64,
    pub phys: u64,
    pub len: u64,
}

/// What [`starstruck_rust_virtio_gpu_test_picture`] reports.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct VirtioGpuTestResultFfi {
    /// The mode the picture was drawn in (0 if none was chosen).
    pub width: u32,
    pub height: u32,
    /// Flushes the device completed.
    pub flushes: u32,
    /// Non-zero names the driver error when the status is not `GPU_TEST_OK`.
    pub detail: u32,
}

pub const GPU_TEST_OK: u32 = 0;
pub const GPU_TEST_BAD_ARGUMENT: u32 = 1;
pub const GPU_TEST_INIT_FAILED: u32 = 2;
pub const GPU_TEST_START_FAILED: u32 = 3;
pub const GPU_TEST_DRAW_FAILED: u32 = 4;
/// The device did not finish its reset: DMA may still be live, so the caller
/// must keep every page it handed over out of circulation.
pub const GPU_TEST_RESET_FAILED: u32 = 5;

/// Detail code for `GPU_TEST_*` failures.
const fn gpu_error_code(error: GpuError) -> u32 {
    match error {
        GpuError::Transport(_) => 1,
        GpuError::Queue(_) => 2,
        GpuError::BadRegion => 3,
        GpuError::QueueUnavailable => 4,
        GpuError::QueueTooSmall => 5,
        GpuError::NotifyOutOfRange => 6,
        GpuError::DeviceConfigRead => 7,
        GpuError::NoDisplay => 8,
        GpuError::BackingTooSmall => 9,
        GpuError::Timeout => 10,
        GpuError::UnexpectedCompletion => 11,
        GpuError::ShortResponse => 12,
        GpuError::DeviceResponse(_) => 13,
        GpuError::NotStarted => 14,
    }
}
/// Detail code for a flush that failed while drawing.
const DETAIL_GPU_FLUSH: u32 = 15;

/// Initialize a virtio-gpu device, draw the test picture on scanout 0 (in
/// the largest mode that fits `backing`), and reset the device.
///
/// Returns one of the `GPU_TEST_*` codes and fills `result_out`. The device
/// is reset before returning whenever initialization got far enough to touch
/// it; only [`GPU_TEST_RESET_FAILED`] means that reset did not complete.
///
/// # Safety
///
/// `mmio` must describe uncached mappings of the device's common, notify and
/// device-config windows. `queue_page` and `command_page` must each be a
/// distinct, zeroed, page-aligned 4 KiB page, and `backing` one page-aligned
/// physically contiguous run of `len` bytes, that the device can reach at
/// `phys` and the CPU at `virt`, none overlapping, used by nothing else during
/// the call. `result_out` must be valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_gpu_test_picture(
    mmio: *const VirtioBlkMmioFfi,
    queue_page: *const VirtioDmaPageFfi,
    command_page: *const VirtioDmaPageFfi,
    backing: *const VirtioGpuBackingFfi,
    result_out: *mut VirtioGpuTestResultFfi,
) -> u32 {
    if result_out.is_null() {
        return GPU_TEST_BAD_ARGUMENT;
    }
    let mut result = VirtioGpuTestResultFfi::default();
    // SAFETY: the caller guarantees `result_out` is writable.
    let finish = |status: u32, result: VirtioGpuTestResultFfi| {
        unsafe { result_out.write(result) };
        status
    };
    if mmio.is_null() || queue_page.is_null() || command_page.is_null() || backing.is_null() {
        return finish(GPU_TEST_BAD_ARGUMENT, result);
    }
    // SAFETY: checked non-null; caller guarantees they point to valid values.
    let (mmio, queue_page, command_page, backing) =
        unsafe { (*mmio, *queue_page, *command_page, *backing) };
    let (Some(queue_mem), Some(command_mem)) = (dma_region(&queue_page), dma_region(&command_page))
    else {
        return finish(GPU_TEST_BAD_ARGUMENT, result);
    };
    let Ok(backing_len) = usize::try_from(backing.len) else {
        return finish(GPU_TEST_BAD_ARGUMENT, result);
    };
    if queue_page.phys == command_page.phys
        || backing.virt == 0
        || backing.phys == 0
        || backing_len < DMA_PAGE_SIZE
        || !backing.virt.is_multiple_of(DMA_PAGE_SIZE as u64)
        || !backing.phys.is_multiple_of(DMA_PAGE_SIZE as u64)
    {
        return finish(GPU_TEST_BAD_ARGUMENT, result);
    }
    let backing_mem = DmaRegion {
        virt: backing.virt as *mut u8,
        phys: backing.phys,
        len: backing_len,
    };
    // SAFETY: the caller guarantees the windows are mapped with these lengths.
    let transport = unsafe {
        MmioBlkTransport::new(
            mmio.common as *mut u8,
            mmio.common_length as usize,
            mmio.notify as *mut u8,
            mmio.notify_length as usize,
            mmio.notify_offset_multiplier,
            mmio.device as *mut u8,
            mmio.device_length as usize,
        )
    };
    let Some(mut transport) = transport else {
        return finish(GPU_TEST_BAD_ARGUMENT, result);
    };
    // SAFETY: the pages meet `init`'s requirements (see above).
    let gpu = match unsafe { VirtioGpu::init(&mut transport, queue_mem, command_mem, POLL_LIMIT) } {
        Ok(gpu) => gpu,
        Err(error) => {
            result.detail = gpu_error_code(error);
            return finish(GPU_TEST_INIT_FAILED, result);
        }
    };
    // SAFETY: the backing meets `start`'s requirements, and nothing in Rust
    // holds a reference into it.
    let mut display = match unsafe { VirtioGpuDisplay::start(gpu, backing_mem) } {
        Ok(display) => display,
        Err((error, reset)) => {
            result.detail = gpu_error_code(error);
            let status = if reset {
                GPU_TEST_START_FAILED
            } else {
                GPU_TEST_RESET_FAILED
            };
            return finish(status, result);
        }
    };
    let mode = crate::drivers::display::DisplayDevice::mode(&display);
    result.width = mode.width();
    result.height = mode.height();
    let drawn = draw_test_picture(&mut display);
    if let Err(error) = display.shutdown() {
        result.detail = gpu_error_code(error);
        return finish(GPU_TEST_RESET_FAILED, result);
    }
    match drawn {
        Ok(flushes) => {
            result.flushes = flushes;
            finish(GPU_TEST_OK, result)
        }
        Err(_) => {
            result.detail = DETAIL_GPU_FLUSH;
            finish(GPU_TEST_DRAW_FAILED, result)
        }
    }
}

pub const GPU_SCREEN_OK: u32 = 0;
pub const GPU_SCREEN_BAD_ARGUMENT: u32 = 1;
pub const GPU_SCREEN_INIT_FAILED: u32 = 2;
pub const GPU_SCREEN_START_FAILED: u32 = 3;
pub const GPU_SCREEN_FLUSH_FAILED: u32 = 4;
/// The device did not finish its reset: DMA may still be live, so the caller
/// must keep every page it handed over out of circulation.
pub const GPU_SCREEN_RESET_FAILED: u32 = 5;
pub const GPU_SCREEN_NOT_OPEN: u32 = 6;
/// Another call into the screen session is still running.
pub const GPU_SCREEN_BUSY: u32 = 7;

/// The one virtio-gpu device the kernel shows the desktop on. It lives from
/// [`starstruck_rust_virtio_gpu_screen_open`] to
/// [`starstruck_rust_virtio_gpu_screen_close`]; the driver borrows the
/// transport for that whole time, so both sit in statics.
struct ScreenSlot {
    transport: UnsafeCell<Option<MmioBlkTransport>>,
    gpu: UnsafeCell<Option<VirtioGpu<'static, MmioBlkTransport>>>,
    busy: AtomicBool,
}

// SAFETY: every access goes through `ScreenSlot::enter`, which lets only one
// caller in at a time.
unsafe impl Sync for ScreenSlot {}

static SCREEN: ScreenSlot = ScreenSlot {
    transport: UnsafeCell::new(None),
    gpu: UnsafeCell::new(None),
    busy: AtomicBool::new(false),
};

impl ScreenSlot {
    /// Run `f` with the slot to itself, or return [`GPU_SCREEN_BUSY`] if a
    /// call is already inside (for example from an interrupt handler).
    fn enter(
        &'static self,
        f: impl FnOnce(
            &'static mut Option<MmioBlkTransport>,
            &'static mut Option<VirtioGpu<'static, MmioBlkTransport>>,
        ) -> u32,
    ) -> u32 {
        if self
            .busy
            .compare_exchange(false, true, Ordering::Acquire, Ordering::Relaxed)
            .is_err()
        {
            return GPU_SCREEN_BUSY;
        }
        // SAFETY: `busy` gives this call sole access until it is cleared
        // below, and the statics live forever.
        let status = f(unsafe { &mut *self.transport.get() }, unsafe {
            &mut *self.gpu.get()
        });
        self.busy.store(false, Ordering::Release);
        status
    }
}

fn write_detail(detail_out: *mut u32, detail: u32) {
    if !detail_out.is_null() {
        // SAFETY: the caller passes null or a writable u32.
        unsafe { detail_out.write(detail) };
    }
}

/// Take over the first virtio-gpu device for the desktop: show `backing`
/// (`width` x `height`, BGRX, rows `width * 4` bytes apart) on scanout 0 and
/// keep the device running so [`starstruck_rust_virtio_gpu_screen_flush`]
/// can show what the CPU draws there.
///
/// On any error the device is reset before returning, unless the status is
/// [`GPU_SCREEN_RESET_FAILED`]. `detail_out` (may be null) gets a driver
/// error code.
///
/// # Safety
///
/// As for [`starstruck_rust_virtio_gpu_test_picture`]. In addition the
/// register mappings, the two pages and `backing` must stay in place, and
/// bus mastering on, until [`starstruck_rust_virtio_gpu_screen_close`]
/// returns [`GPU_SCREEN_OK`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_gpu_screen_open(
    mmio: *const VirtioBlkMmioFfi,
    queue_page: *const VirtioDmaPageFfi,
    command_page: *const VirtioDmaPageFfi,
    backing: *const VirtioGpuBackingFfi,
    width: u32,
    height: u32,
    detail_out: *mut u32,
) -> u32 {
    write_detail(detail_out, 0);
    if mmio.is_null() || queue_page.is_null() || command_page.is_null() || backing.is_null() {
        return GPU_SCREEN_BAD_ARGUMENT;
    }
    // SAFETY: checked non-null; caller guarantees they point to valid values.
    let (mmio, queue_page, command_page, backing) =
        unsafe { (*mmio, *queue_page, *command_page, *backing) };
    let (Some(queue_mem), Some(command_mem)) = (dma_region(&queue_page), dma_region(&command_page))
    else {
        return GPU_SCREEN_BAD_ARGUMENT;
    };
    let Ok(backing_len) = usize::try_from(backing.len) else {
        return GPU_SCREEN_BAD_ARGUMENT;
    };
    if queue_page.phys == command_page.phys
        || backing.virt == 0
        || backing.phys == 0
        || !backing.virt.is_multiple_of(DMA_PAGE_SIZE as u64)
        || !backing.phys.is_multiple_of(DMA_PAGE_SIZE as u64)
    {
        return GPU_SCREEN_BAD_ARGUMENT;
    }
    let backing_mem = DmaRegion {
        virt: backing.virt as *mut u8,
        phys: backing.phys,
        len: backing_len,
    };
    // SAFETY: the caller guarantees the windows are mapped with these lengths.
    let transport = unsafe {
        MmioBlkTransport::new(
            mmio.common as *mut u8,
            mmio.common_length as usize,
            mmio.notify as *mut u8,
            mmio.notify_length as usize,
            mmio.notify_offset_multiplier,
            mmio.device as *mut u8,
            mmio.device_length as usize,
        )
    };
    let Some(transport) = transport else {
        return GPU_SCREEN_BAD_ARGUMENT;
    };
    SCREEN.enter(|slot_transport, slot_gpu| {
        if slot_gpu.is_some() || slot_transport.is_some() {
            return GPU_SCREEN_BAD_ARGUMENT;
        }
        let transport: *mut MmioBlkTransport = slot_transport.insert(transport);
        // SAFETY: the transport lives in the static slot. It is cleared only
        // after the driver that borrows it has been consumed (below and in
        // `starstruck_rust_virtio_gpu_screen_close`).
        let transport = unsafe { &mut *transport };
        // SAFETY: the pages meet `init`'s requirements (see above).
        let mut gpu =
            match unsafe { VirtioGpu::init(transport, queue_mem, command_mem, POLL_LIMIT) } {
                Ok(gpu) => gpu,
                Err(error) => {
                    write_detail(detail_out, gpu_error_code(error));
                    *slot_transport = None;
                    return GPU_SCREEN_INIT_FAILED;
                }
            };
        // SAFETY: the backing meets `start_with_size`'s requirements, and
        // stays in place until close (caller's contract).
        if let Err(error) = unsafe { gpu.start_with_size(backing_mem, width, height) } {
            write_detail(detail_out, gpu_error_code(error));
            let reset = gpu.shutdown().is_ok();
            *slot_transport = None;
            return if reset {
                GPU_SCREEN_START_FAILED
            } else {
                GPU_SCREEN_RESET_FAILED
            };
        }
        *slot_gpu = Some(gpu);
        GPU_SCREEN_OK
    })
}

/// Show the rectangle `x, y, width, height` (clipped to the screen) of the
/// backing on the screen opened by
/// [`starstruck_rust_virtio_gpu_screen_open`]. On
/// [`GPU_SCREEN_FLUSH_FAILED`] the screen stays open; the caller decides
/// whether to close it.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_virtio_gpu_screen_flush(
    x: u32,
    y: u32,
    width: u32,
    height: u32,
    detail_out: *mut u32,
) -> u32 {
    write_detail(detail_out, 0);
    SCREEN.enter(|_, slot_gpu| {
        let Some(gpu) = slot_gpu.as_mut() else {
            return GPU_SCREEN_NOT_OPEN;
        };
        match gpu.flush(Rect::new(x, y, width, height)) {
            Ok(()) => GPU_SCREEN_OK,
            Err(error) => {
                write_detail(detail_out, gpu_error_code(error));
                GPU_SCREEN_FLUSH_FAILED
            }
        }
    })
}

/// Reset the screen's device, which stops all DMA, and forget it. After
/// [`GPU_SCREEN_OK`] the caller may release the register mappings, pages
/// and backing; after [`GPU_SCREEN_RESET_FAILED`] it must keep them.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_virtio_gpu_screen_close(detail_out: *mut u32) -> u32 {
    write_detail(detail_out, 0);
    SCREEN.enter(|slot_transport, slot_gpu| {
        let Some(gpu) = slot_gpu.take() else {
            return GPU_SCREEN_NOT_OPEN;
        };
        let status = match gpu.shutdown() {
            Ok(()) => GPU_SCREEN_OK,
            Err(error) => {
                write_detail(detail_out, gpu_error_code(error));
                GPU_SCREEN_RESET_FAILED
            }
        };
        *slot_transport = None;
        status
    })
}

#[cfg(test)]
mod tests {
    extern crate std;

    use super::*;

    struct Space {
        bytes: [u8; 256],
        fail: bool,
    }

    impl Space {
        fn put8(&mut self, at: usize, v: u8) {
            self.bytes[at] = v;
        }
        fn put32(&mut self, at: usize, v: u32) {
            self.bytes[at..at + 4].copy_from_slice(&v.to_le_bytes());
        }
        fn cap(&mut self, at: usize, next: u8, cfg_type: u8, bar: u8, offset: u32, len: u32) {
            self.put8(at, 0x09);
            self.put8(at + 1, next);
            self.put8(at + 2, if cfg_type == 2 { 20 } else { 16 });
            self.put8(at + 3, cfg_type);
            self.put8(at + 4, bar);
            self.put32(at + 8, offset);
            self.put32(at + 12, len);
        }
        fn modern_block() -> Self {
            let mut s = Self {
                bytes: [0; 256],
                fail: false,
            };
            s.put32(0x04, 1 << 20); // status: capability list present
            s.put8(0x34, 0x40);
            s.cap(0x40, 0x50, 1, 4, 0x0000, 0x38);
            s.cap(0x50, 0x60, 3, 4, 0x1000, 0x4);
            s.cap(0x60, 0x70, 4, 4, 0x2000, 0x60);
            s.cap(0x70, 0x00, 2, 4, 0x3000, 0x1000);
            s.put32(0x70 + 16, 4);
            s
        }
    }

    unsafe extern "C" fn read_space(context: *mut c_void, offset: u8, value: *mut u32) -> i32 {
        // SAFETY: tests pass a valid `Space` and a valid out pointer.
        let space = unsafe { &*(context as *const Space) };
        if space.fail || !offset.is_multiple_of(4) {
            return 0;
        }
        let at = usize::from(offset);
        let mut word = [0u8; 4];
        word.copy_from_slice(&space.bytes[at..at + 4]);
        // SAFETY: as above.
        unsafe { value.write(u32::from_le_bytes(word)) };
        1
    }

    fn probe(vendor: u16, device: u16, space: &mut Space) -> (u32, VirtioPciProbeResult) {
        let mut out = VirtioPciProbeResult::default();
        // SAFETY: `space` and `out` outlive the call; `read_space` matches.
        let status = unsafe {
            starstruck_rust_virtio_pci_probe(
                vendor,
                device,
                Some(read_space),
                space as *mut Space as *mut c_void,
                &mut out,
            )
        };
        (status, out)
    }

    #[test]
    fn reports_modern_block_layout() {
        let (status, out) = probe(0x1AF4, 0x1042, &mut Space::modern_block());
        assert_eq!(status, PROBE_OK);
        assert_eq!(out.kind, 2);
        assert_eq!(
            out.common,
            VirtioRegionFfi {
                bar: 4,
                offset: 0,
                length: 0x38
            }
        );
        assert_eq!(out.notify.offset, 0x3000);
        assert_eq!(out.notify_offset_multiplier, 4);
        assert_eq!(out.isr.offset, 0x1000);
        assert_eq!(out.has_device_config, 1);
        assert_eq!(out.device.length, 0x60);
    }

    #[test]
    fn reports_virtio_gpu_as_kind_16() {
        // The C scan matches STARSTRUCK_VIRTIO_KIND_GPU (16) against this.
        let (status, out) = probe(0x1AF4, 0x1050, &mut Space::modern_block());
        assert_eq!(status, PROBE_OK);
        assert_eq!(out.kind, 16);
        assert_eq!(out.has_device_config, 1);
    }

    #[test]
    fn ignores_non_virtio_functions_without_reading() {
        let mut space = Space::modern_block();
        space.fail = true;
        assert_eq!(probe(0x8086, 0x29C0, &mut space).0, PROBE_NOT_VIRTIO);
    }

    #[test]
    fn reports_invalid_layouts_with_a_code() {
        let mut space = Space::modern_block();
        space.put8(0x34, 0x20); // points into the standard header
        let (status, out) = probe(0x1AF4, 0x1042, &mut space);
        assert_eq!(status, PROBE_INVALID_LAYOUT);
        assert_eq!(out.kind, 2);
        assert_eq!(
            out.error,
            error_code(VirtioCapabilityError::InvalidCapabilityPointer)
        );

        let mut space = Space::modern_block();
        space.fail = true;
        assert_eq!(probe(0x1AF4, 0x1042, &mut space).1.error, 1);
    }

    #[test]
    fn rejects_null_arguments() {
        let mut space = Space::modern_block();
        // SAFETY: null output is the case under test and is never written.
        let status = unsafe {
            starstruck_rust_virtio_pci_probe(
                0x1AF4,
                0x1042,
                Some(read_space),
                &mut space as *mut Space as *mut c_void,
                core::ptr::null_mut(),
            )
        };
        assert_eq!(status, PROBE_BAD_ARGUMENT);
        let mut out = VirtioPciProbeResult::default();
        // SAFETY: a missing callback is rejected before any use.
        let status = unsafe {
            starstruck_rust_virtio_pci_probe(0x1AF4, 0x1042, None, core::ptr::null_mut(), &mut out)
        };
        assert_eq!(status, PROBE_BAD_ARGUMENT);
    }

    #[test]
    fn c_layout_is_stable() {
        assert_eq!(core::mem::size_of::<VirtioRegionFfi>(), 12);
        assert_eq!(core::mem::size_of::<VirtioPciProbeResult>(), 16 + 4 * 12);
    }

    #[test]
    fn region_physical_accepts_memory_bars_only() {
        let mut out = 0u64;
        // 64-bit memory BAR at 0x8_0000_0000, region at +0x3000.
        let ok = unsafe {
            starstruck_rust_virtio_region_physical(0x0000_000C, 0x8, 0x3000, 0x1000, &mut out)
        };
        assert_eq!((ok, out), (1, 0x8_0000_3000));
        // 32-bit memory BAR.
        let ok =
            unsafe { starstruck_rust_virtio_region_physical(0xFEBD_0000, 0, 0x10, 0x38, &mut out) };
        assert_eq!((ok, out), (1, 0xFEBD_0010));
        // I/O BARs, unassigned BARs, empty regions and null outputs fail.
        for (low, high, len) in [(0xC001, 0, 4), (0, 0, 4), (0xFEBD_0000, 0, 0)] {
            let ok = unsafe { starstruck_rust_virtio_region_physical(low, high, 0, len, &mut out) };
            assert_eq!(ok, 0);
        }
        let ok = unsafe {
            starstruck_rust_virtio_region_physical(0xFEBD_0000, 0, 0, 4, core::ptr::null_mut())
        };
        assert_eq!(ok, 0);
        // A region past the 52-bit physical limit fails.
        let ok = unsafe {
            starstruck_rust_virtio_region_physical(0xFFFF_F00C, 0x000F_FFFF, 0, 0x2000, &mut out)
        };
        assert_eq!(ok, 0);
    }

    #[test]
    fn partition_scan_abi_is_stable() {
        assert_eq!(core::mem::size_of::<VirtioBlkPartitionScanFfi>(), 64);
        assert_eq!(
            core::mem::offset_of!(VirtioBlkPartitionScanFfi, first_lba),
            8
        );
        assert_eq!(
            core::mem::offset_of!(VirtioBlkPartitionScanFfi, first_block_prefix),
            24
        );
        assert_eq!(
            core::mem::offset_of!(VirtioBlkPartitionScanFfi, gpt_backup),
            56
        );
        assert_eq!(
            core::mem::offset_of!(VirtioBlkPartitionScanFfi, gpt_backup_detail),
            60
        );
    }

    /// In-memory disk for the partition scan tests.
    struct MemDisk(std::vec::Vec<u8>);

    impl BlockDevice for MemDisk {
        fn block_size_bytes(&self) -> u32 {
            SECTOR_SIZE as u32
        }

        fn block_count(&self) -> u64 {
            (self.0.len() / SECTOR_SIZE) as u64
        }

        fn read_blocks_impl(
            &mut self,
            range: crate::storage::block::BlockRange,
            buffer: &mut [u8],
        ) -> Result<(), crate::storage::block::BlockError> {
            let start = range.byte_offset();
            buffer.copy_from_slice(&self.0[start..start + range.byte_len()]);
            Ok(())
        }

        fn write_blocks_impl(
            &mut self,
            _: crate::storage::block::BlockRange,
            _: &[u8],
        ) -> Result<(), crate::storage::block::BlockError> {
            panic!("a partition scan must never write");
        }
    }

    fn mbr_disk(entries: &[(u8, u32, u32)]) -> MemDisk {
        let mut disk = MemDisk(std::vec![0u8; 64 * SECTOR_SIZE]);
        for (slot, &(system_id, first, len)) in entries.iter().enumerate() {
            let entry = &mut disk.0[446 + slot * 16..462 + slot * 16];
            entry[4] = system_id;
            entry[8..12].copy_from_slice(&first.to_le_bytes());
            entry[12..16].copy_from_slice(&len.to_le_bytes());
        }
        disk.0[510] = 0x55;
        disk.0[511] = 0xAA;
        disk
    }

    #[test]
    fn partition_scan_reports_the_first_partition_and_its_first_block() {
        let mut disk = mbr_disk(&[(0x83, 8, 4), (0x0C, 20, 10)]);
        disk.0[8 * SECTOR_SIZE..8 * SECTOR_SIZE + 6].copy_from_slice(b"MARKER");
        let scan = scan_partitions(&mut disk, |_| 0).unwrap();
        assert_eq!(scan.kind, PARTITION_KIND_MBR);
        assert_eq!(scan.count, 2);
        assert_eq!((scan.first_lba, scan.block_count), (8, 4));
        assert_eq!(&scan.first_block_prefix[..6], b"MARKER");
        assert!(scan.first_block_prefix[6..].iter().all(|&byte| byte == 0));
        assert_eq!(
            (scan.gpt_backup, scan.gpt_backup_detail),
            (GPT_BACKUP_NOT_CHECKED, 0)
        );
    }

    #[test]
    fn partition_scan_checks_the_backup_gpt() {
        use crate::storage::partition::tests::Gpt;

        let mut disk = Gpt::new(2048).entry(0, 34, 1000).build();
        disk.sector_mut(34)[..6].copy_from_slice(b"MARKER");
        let scan = scan_partitions(&mut disk, |_| 0).unwrap();
        assert_eq!(scan.kind, PARTITION_KIND_GPT);
        assert_eq!((scan.first_lba, scan.block_count), (34, 967));
        assert_eq!(&scan.first_block_prefix[..6], b"MARKER");
        assert_eq!(
            (scan.gpt_backup, scan.gpt_backup_detail),
            (GPT_BACKUP_VERIFIED, 0)
        );

        // A damaged backup is reported, and the primary table still is too.
        disk.sector_mut(2047).fill(0);
        let scan = scan_partitions(&mut disk, |_| 0).unwrap();
        assert_eq!((scan.kind, scan.count), (PARTITION_KIND_GPT, 1));
        assert_eq!(
            (scan.gpt_backup, scan.gpt_backup_detail),
            (GPT_BACKUP_PROBLEM, 19)
        );
    }

    /// A GPT disk whose second partition holds a FAT12 volume with
    /// `/STARSTRUCK/HELLO.TXT`, whose third holds an ext2 volume with
    /// `/starstruck/hello.txt`, whose fourth holds an exFAT volume with
    /// `/Starstruck/Hello.txt` and whose fifth holds an NTFS volume with
    /// `/Starstruck.txt`, as the QEMU boot test builds it.
    fn fat_disk() -> crate::storage::partition::tests::Disk {
        use crate::storage::fat::tests::Image;
        use crate::storage::partition::tests::Gpt;

        let mut image = Image::new(FatType::Fat12);
        let root = image.root();
        image.add_dir(root, b"STARST~1   ", Some("STARSTRUCK"), &[2]);
        let text: std::vec::Vec<u8> = (0..100u8).collect();
        image.add_file(2, b"HELLO   TXT", None, &[3], &text);
        image.add_dir(2, b"EMPTY      ", None, &[4]);
        let volume = image.into_bytes();

        let mut ext2 = crate::storage::ext2::tests::Image::new(1024, 256);
        let dir = ext2.add_dir(2, b"starstruck");
        ext2.add_file(dir, b"hello.txt", b"STARSTRUCK EXT2 FILE MARKER");
        let ext2 = ext2.finish();

        let mut exfat = crate::storage::exfat::tests::Image::new();
        let root = crate::storage::exfat::tests::ROOT;
        let dir = exfat.add_dir(root, "Starstruck", 1, true);
        exfat.add_file(dir, "Hello.txt", b"STARSTRUCK EXFAT FILE MARKER");
        let exfat = exfat.into_bytes();

        let mut ntfs = crate::storage::ntfs::tests::Image::new();
        let root = crate::storage::ntfs::tests::ROOT;
        ntfs.add_file(root, "Starstruck.txt", b"STARSTRUCK NTFS FILE MARKER");
        let ntfs = ntfs.build().into_bytes();
        assert!(ntfs.len() <= 2048 * SECTOR_SIZE);

        let mut disk = Gpt::new(8500)
            .entry(0, 34, 1000)
            .entry(1, 1100, 1100 + 2047)
            .entry(2, 3200, 3200 + 511)
            .entry(3, 4000, 4000 + 2047)
            .entry(4, 6200, 6200 + 2047)
            .build();
        let start = 6200 * SECTOR_SIZE;
        disk.bytes[start..start + ntfs.len()].copy_from_slice(&ntfs);
        let start = 4000 * SECTOR_SIZE;
        disk.bytes[start..start + exfat.len()].copy_from_slice(&exfat);
        let start = 3200 * SECTOR_SIZE;
        disk.bytes[start..start + ext2.len()].copy_from_slice(&ext2);
        disk.sector_mut(34)[..6].copy_from_slice(b"MARKER");
        let start = 1100 * SECTOR_SIZE;
        disk.bytes[start..start + volume.len()].copy_from_slice(&volume);
        disk
    }

    #[test]
    fn file_read_finds_each_format_on_its_own_partition() {
        let mut disk = fat_disk();
        let result =
            read_volume_file(&mut disk, VolumeKind::Fat, b"/starstruck/hello.txt", |_| 0).unwrap();
        assert_eq!((result.partition_index, result.format), (1, 12));
        assert_eq!((result.file_size, result.bytes_read), (100, 64));
        let expected: std::vec::Vec<u8> = (0..64u8).collect();
        assert_eq!(&result.data[..], &expected[..]);

        let result =
            read_volume_file(&mut disk, VolumeKind::Ext2, b"/starstruck/hello.txt", |_| 0).unwrap();
        assert_eq!((result.partition_index, result.format), (2, FORMAT_EXT2));
        assert_eq!((result.file_size, result.bytes_read), (27, 27));
        assert_eq!(&result.data[..27], b"STARSTRUCK EXT2 FILE MARKER");
        // ext2 names are case-sensitive.
        assert_eq!(
            read_volume_file(&mut disk, VolumeKind::Ext2, b"/STARSTRUCK/HELLO.TXT", |_| 0),
            Err((BLK_FS_NOT_FOUND, 5))
        );
        // A damaged ext2 superblock (more blocks than the partition) stops
        // the search.
        disk.bytes[(3200 + 2) * SECTOR_SIZE + 4..][..4].copy_from_slice(&9999u32.to_le_bytes());
        assert_eq!(
            read_volume_file(&mut disk, VolumeKind::Ext2, b"/starstruck/hello.txt", |_| 0),
            Err((BLK_FS_INVALID, 4))
        );

        // exFAT names ignore case through the volume's up-case table.
        let result = read_volume_file(
            &mut disk,
            VolumeKind::Exfat,
            b"/STARSTRUCK/hello.TXT",
            |_| 0,
        )
        .unwrap();
        assert_eq!((result.partition_index, result.format), (3, FORMAT_EXFAT));
        assert_eq!((result.file_size, result.bytes_read), (28, 28));
        assert_eq!(&result.data[..28], b"STARSTRUCK EXFAT FILE MARKER");
        // A damaged boot checksum stops the search.
        disk.sector_mut(4000 + 11)[0] ^= 1;
        assert_eq!(
            read_volume_file(
                &mut disk,
                VolumeKind::Exfat,
                b"/starstruck/hello.txt",
                |_| 0
            ),
            Err((BLK_FS_INVALID, 4))
        );
        // With no exFAT volume at all, nothing is found.
        disk.sector_mut(4000).fill(0);
        assert_eq!(
            read_volume_file(
                &mut disk,
                VolumeKind::Exfat,
                b"/starstruck/hello.txt",
                |_| 0
            ),
            Err((BLK_FS_NOT_FOUND, 0))
        );

        // NTFS names ignore case through the volume's $UpCase table, and the
        // FAT, ext2 and blank partitions before it are skipped.
        let result =
            read_volume_file(&mut disk, VolumeKind::Ntfs, b"/STARSTRUCK.txt", |_| 0).unwrap();
        assert_eq!((result.partition_index, result.format), (4, FORMAT_NTFS));
        assert_eq!((result.file_size, result.bytes_read), (27, 27));
        assert_eq!(&result.data[..27], b"STARSTRUCK NTFS FILE MARKER");
        // Metadata files are not readable through a path.
        assert_eq!(
            read_volume_file(&mut disk, VolumeKind::Ntfs, b"/$MFT", |_| 0),
            Err((BLK_FS_NOT_FOUND, 5))
        );
        // A torn MFT record (its update sequence no longer matches) stops
        // the search.
        disk.sector_mut(6200 + 16).fill(0xA5);
        assert!(matches!(
            read_volume_file(&mut disk, VolumeKind::Ntfs, b"/starstruck.txt", |_| 0),
            Err((BLK_FS_INVALID, _))
        ));
        // With no NTFS volume at all, nothing is found.
        disk.sector_mut(6200).fill(0);
        assert_eq!(
            read_volume_file(&mut disk, VolumeKind::Ntfs, b"/starstruck.txt", |_| 0),
            Err((BLK_FS_NOT_FOUND, 0))
        );
    }

    #[test]
    fn file_read_reports_missing_files_and_bad_volumes() {
        let mut disk = fat_disk();
        assert_eq!(
            read_volume_file(&mut disk, VolumeKind::Fat, b"/STARSTRUCK/NOPE.TXT", |_| 0),
            Err((BLK_FS_NOT_FOUND, 5))
        );
        assert_eq!(
            read_volume_file(&mut disk, VolumeKind::Fat, b"/STARSTRUCK/EMPTY", |_| 0),
            Err((BLK_FS_NOT_FOUND, 7))
        );
        assert_eq!(
            read_volume_file(
                &mut disk,
                VolumeKind::Fat,
                b"/STARSTRUCK/HELLO.TXT/X",
                |_| 0
            ),
            Err((BLK_FS_NOT_FOUND, 6))
        );
        assert_eq!(
            read_volume_file(&mut disk, VolumeKind::Fat, b"/../HELLO.TXT", |_| 0),
            Err((BLK_READ_BAD_ARGUMENT, 8))
        );

        // A damaged boot sector stops the search instead of being skipped.
        disk.sector_mut(1100)[13] = 3;
        assert_eq!(
            read_volume_file(&mut disk, VolumeKind::Fat, b"/STARSTRUCK/HELLO.TXT", |_| 0),
            Err((BLK_FS_INVALID, 4))
        );

        // With no FAT volume at all, nothing is found.
        disk.sector_mut(1100).fill(0);
        assert_eq!(
            read_volume_file(&mut disk, VolumeKind::Fat, b"/STARSTRUCK/HELLO.TXT", |_| 0),
            Err((BLK_FS_NOT_FOUND, 0))
        );
    }

    #[test]
    fn file_read_rejects_bad_arguments() {
        let page = VirtioDmaPageFfi {
            virt: 0x1000,
            phys: 0x1000,
        };
        let mut result = VirtioBlkFileReadFfi::default();
        let long = [b'a'; FILE_READ_MAX_PATH + 1];
        let cases: [(u32, *const u8, usize, bool); 6] = [
            (FS_KIND_FAT, ptr::null(), 4, true),
            (FS_KIND_FAT, b"/A".as_ptr(), 0, true),
            (FS_KIND_EXT2, long.as_ptr(), long.len(), true),
            (FS_KIND_EXT2, b"/A".as_ptr(), 2, false),
            (0, b"/A".as_ptr(), 2, true),
            (3, b"/A".as_ptr(), 2, true),
        ];
        for (kind, path, len, with_result) in cases {
            let mut detail = 99u32;
            let out = if with_result {
                &mut result as *mut VirtioBlkFileReadFfi
            } else {
                ptr::null_mut()
            };
            // SAFETY: every pointer is valid or null; nothing is dereferenced
            // before the arguments are rejected.
            let status = unsafe {
                starstruck_rust_virtio_blk_file_read(
                    ptr::null(),
                    &page,
                    &page,
                    kind,
                    path,
                    len,
                    out,
                    ptr::null_mut(),
                    &mut detail,
                )
            };
            assert_eq!((status, detail), (BLK_READ_BAD_ARGUMENT, 0));
        }
        assert_eq!(result, VirtioBlkFileReadFfi::default());
    }

    /// A GPT disk with a FAT12 volume in its first partition (which the
    /// writer must skip) and a FAT16 volume with an empty `/STARSTRUCK`
    /// directory in its second, as the writable QEMU scratch disk is built.
    fn writable_fat_disk() -> crate::storage::partition::tests::Disk {
        use crate::storage::fat::tests::Image;
        use crate::storage::partition::tests::Gpt;

        let mut fat12 = Image::new(FatType::Fat12);
        let root = fat12.root();
        fat12.add_dir(root, b"STARST~1   ", Some("STARSTRUCK"), &[2]);
        let fat12 = fat12.into_bytes();
        let mut fat16 = Image::new(FatType::Fat16);
        let root = fat16.root();
        fat16.add_dir(root, b"STARST~1   ", Some("STARSTRUCK"), &[2]);
        let fat16 = fat16.into_bytes();

        let mut disk = Gpt::new(12000)
            .entry(0, 100, 100 + 2047)
            .entry(1, 2200, 2200 + 8191)
            .build();
        disk.bytes[100 * SECTOR_SIZE..][..fat12.len()].copy_from_slice(&fat12);
        disk.bytes[2200 * SECTOR_SIZE..][..fat16.len()].copy_from_slice(&fat16);
        disk.allow_writes();
        disk
    }

    const FAT16_BLOCKS: core::ops::Range<usize> = 2200..2200 + 8192;

    fn read_back(disk: &mut crate::storage::partition::tests::Disk, path: &[u8]) -> Vec<u8> {
        let result = read_volume_file(disk, VolumeKind::Fat, path, |_| 0).unwrap();
        result.data[..result.bytes_read as usize].to_vec()
    }

    use std::vec::Vec;

    #[test]
    fn file_write_creates_then_replaces_inside_the_fat16_partition() {
        let mut disk = writable_fat_disk();
        let before = disk.bytes.clone();

        let result =
            write_volume_file(&mut disk, b"/STARSTRUCK/BOOT.TXT", b"first boot", |_| 0).unwrap();
        assert_eq!(
            result,
            VirtioBlkFileWriteFfi {
                partition_index: 1,
                format: 16,
                action: FILE_WRITE_CREATED,
                bytes_written: 10,
            }
        );
        // The FAT12 volume comes first, so a read finds the FAT16 file only
        // through the second partition: check the bytes directly instead.
        let fat16 = &disk.bytes[FAT16_BLOCKS.start * SECTOR_SIZE..FAT16_BLOCKS.end * SECTOR_SIZE];
        assert!(fat16.windows(10).any(|w| w == b"first boot"));

        let longer = [b'x'; FILE_WRITE_MAX_DATA];
        let result = write_volume_file(&mut disk, b"/starstruck/boot.txt", &longer, |_| 0).unwrap();
        assert_eq!(
            (result.action, result.bytes_written),
            (FILE_WRITE_REPLACED, FILE_WRITE_MAX_DATA as u32)
        );

        // Nothing outside the FAT16 partition changed.
        for lba in 0..12000 {
            if FAT16_BLOCKS.contains(&lba) {
                continue;
            }
            let range = lba * SECTOR_SIZE..(lba + 1) * SECTOR_SIZE;
            assert_eq!(disk.bytes[range.clone()], before[range], "block {lba}");
        }
        // The volume is clean again: FAT[1] keeps both state bits.
        let fat = (FAT16_BLOCKS.start + 1) * SECTOR_SIZE;
        assert_eq!(&disk.bytes[fat + 2..fat + 4], &[0xFF, 0xFF]);

        // With the FAT12 volume gone, a plain read finds the new contents.
        disk.bytes[100 * SECTOR_SIZE..][..SECTOR_SIZE].fill(0);
        assert_eq!(
            read_back(&mut disk, b"/STARSTRUCK/BOOT.TXT")[..],
            longer[..64]
        );
    }

    #[test]
    fn file_write_creates_a_file_with_a_long_name() {
        let mut disk = writable_fat_disk();
        let written =
            write_volume_file(&mut disk, b"/STARSTRUCK/Boot notes.txt", b"notes", |_| 0).unwrap();
        assert_eq!(written.action, FILE_WRITE_CREATED);
        assert_eq!(written.bytes_written, 5);
        // Reads stop at the first FAT volume, so take the FAT12 one away.
        disk.bytes[100 * SECTOR_SIZE..][..SECTOR_SIZE].fill(0);
        assert_eq!(
            &read_back(&mut disk, b"/starstruck/boot NOTES.txt")[..],
            b"notes"
        );
    }

    #[test]
    fn file_write_refusals_leave_the_disk_unchanged() {
        let mut disk = writable_fat_disk();
        let before = disk.bytes.clone();
        let too_long = [0u8; FILE_WRITE_MAX_DATA + 1];
        type Case<'a> = (&'a [u8], &'a [u8], (u32, u32));
        let cases: [Case<'_>; 6] = [
            (
                b"/STARSTRUCK/BOOT.TXT",
                &too_long,
                (BLK_READ_BAD_ARGUMENT, 0),
            ),
            (b"/NOPE/BOOT.TXT", b"x", (BLK_FS_NOT_FOUND, 5)),
            (b"/STARSTRUCK", b"x", (BLK_FS_NOT_FOUND, 7)),
            (
                b"/STARSTRUCK/trailing space ",
                b"x",
                (BLK_READ_BAD_ARGUMENT, 8),
            ),
            (b"/STARSTRUCK/BAD?.TXT", b"x", (BLK_READ_BAD_ARGUMENT, 8)),
            (b"/../BOOT.TXT", b"x", (BLK_READ_BAD_ARGUMENT, 8)),
        ];
        for (path, data, expected) in cases {
            assert_eq!(
                write_volume_file(&mut disk, path, data, |_| 0),
                Err(expected),
                "{}",
                std::string::String::from_utf8_lossy(path)
            );
            assert!(
                disk.bytes == before,
                "{}",
                std::string::String::from_utf8_lossy(path)
            );
        }

        // A volume that was not shut down cleanly is not written at all.
        let fat = (FAT16_BLOCKS.start + 1) * SECTOR_SIZE;
        disk.bytes[fat + 3] &= 0x7F;
        let before = disk.bytes.clone();
        let writes = disk.writes;
        assert_eq!(
            write_volume_file(&mut disk, b"/STARSTRUCK/BOOT.TXT", b"x", |_| 0),
            Err((BLK_FS_WRITE_REFUSED, 11))
        );
        assert_eq!(disk.writes, writes);
        assert!(disk.bytes == before);

        // With only a FAT12 volume left, there is nothing to write to.
        disk.bytes[FAT16_BLOCKS.start * SECTOR_SIZE..][..SECTOR_SIZE].fill(0);
        assert_eq!(
            write_volume_file(&mut disk, b"/STARSTRUCK/BOOT.TXT", b"x", |_| 0),
            Err((BLK_FS_NOT_FOUND, 0))
        );
        assert_eq!(disk.writes, writes);
    }

    #[test]
    fn file_write_rejects_bad_arguments() {
        let page = VirtioDmaPageFfi {
            virt: 0x1000,
            phys: 0x1000,
        };
        let mut result = VirtioBlkFileWriteFfi::default();
        let long = [b'A'; FILE_READ_MAX_PATH + 1];
        let big = [0u8; FILE_WRITE_MAX_DATA + 1];
        let path = b"/A.TXT";
        let cases: [(*const u8, usize, *const u8, usize, bool); 6] = [
            (ptr::null(), 4, b"x".as_ptr(), 1, true),
            (path.as_ptr(), 0, b"x".as_ptr(), 1, true),
            (long.as_ptr(), long.len(), b"x".as_ptr(), 1, true),
            (path.as_ptr(), path.len(), ptr::null(), 1, true),
            (path.as_ptr(), path.len(), big.as_ptr(), big.len(), true),
            (path.as_ptr(), path.len(), b"x".as_ptr(), 1, false),
        ];
        for (path, path_len, data, data_len, with_result) in cases {
            let mut detail = 99u32;
            let out = if with_result {
                &mut result as *mut VirtioBlkFileWriteFfi
            } else {
                ptr::null_mut()
            };
            // SAFETY: every pointer is valid or null; nothing is dereferenced
            // before the arguments are rejected.
            let status = unsafe {
                starstruck_rust_virtio_blk_file_write(
                    ptr::null(),
                    &page,
                    &page,
                    path,
                    path_len,
                    data,
                    data_len,
                    out,
                    ptr::null_mut(),
                    &mut detail,
                )
            };
            assert_eq!((status, detail), (BLK_READ_BAD_ARGUMENT, 0));
        }
        assert_eq!(result, VirtioBlkFileWriteFfi::default());
    }

    #[test]
    fn partition_scan_handles_empty_and_invalid_tables() {
        let mut disk = mbr_disk(&[]);
        let scan = scan_partitions(&mut disk, |_| 0).unwrap();
        assert_eq!(
            (scan.kind, scan.count, scan.first_lba),
            (PARTITION_KIND_MBR, 0, 0)
        );

        let mut disk = MemDisk(std::vec![0u8; 64 * SECTOR_SIZE]);
        assert_eq!(
            scan_partitions(&mut disk, |_| 0),
            Err((BLK_PARTITION_INVALID, 4))
        );
        let mut disk = mbr_disk(&[(0x83, 60, 10)]);
        assert_eq!(
            scan_partitions(&mut disk, |_| 0),
            Err((BLK_PARTITION_INVALID, 8))
        );
    }

    #[test]
    fn partition_scan_rejects_bad_arguments() {
        let mut detail = 99u32;
        let mut scan = VirtioBlkPartitionScanFfi::default();
        let page = VirtioDmaPageFfi {
            virt: 0x1000,
            phys: 0x1000,
        };
        // SAFETY: every pointer is valid or null; nothing is dereferenced
        // before the arguments are rejected.
        unsafe {
            assert_eq!(
                starstruck_rust_virtio_blk_partition_scan(
                    ptr::null(),
                    &page,
                    &page,
                    ptr::null_mut(),
                    ptr::null_mut(),
                    &mut detail,
                ),
                BLK_READ_BAD_ARGUMENT
            );
            assert_eq!(detail, 0);
            assert_eq!(
                starstruck_rust_virtio_blk_partition_scan(
                    ptr::null(),
                    &page,
                    &page,
                    &mut scan,
                    ptr::null_mut(),
                    &mut detail,
                ),
                BLK_READ_BAD_ARGUMENT
            );
        }
        assert_eq!(scan, VirtioBlkPartitionScanFfi::default());
    }

    #[test]
    fn scratch_write_rejects_bad_arguments() {
        let mmio = VirtioBlkMmioFfi::default();
        let page = VirtioDmaPageFfi {
            virt: 0x1000,
            phys: 0x1000,
        };
        let other = VirtioDmaPageFfi {
            virt: 0x2000,
            phys: 0x2000,
        };
        let mut detail = 99u32;
        let call = |q: &VirtioDmaPageFfi, r: &VirtioDmaPageFfi, d: *mut u32| unsafe {
            starstruck_rust_virtio_blk_scratch_write_check(&mmio, q, r, 1, ptr::null_mut(), d)
        };
        assert_eq!(call(&page, &page, &mut detail), BLK_READ_BAD_ARGUMENT);
        assert_eq!(detail, 0);
        // Unmapped (null) register windows are refused before any access.
        assert_eq!(call(&page, &other, &mut detail), BLK_READ_BAD_ARGUMENT);
        assert_eq!(
            unsafe {
                starstruck_rust_virtio_blk_scratch_write_check(
                    ptr::null(),
                    &page,
                    &other,
                    1,
                    ptr::null_mut(),
                    ptr::null_mut(),
                )
            },
            BLK_READ_BAD_ARGUMENT
        );
    }

    #[test]
    fn blk_read_rejects_bad_arguments() {
        let mmio = VirtioBlkMmioFfi::default();
        let page = VirtioDmaPageFfi {
            virt: 0x1000,
            phys: 0x1000,
        };
        let unaligned = VirtioDmaPageFfi {
            virt: 0x1008,
            phys: 0x2000,
        };
        let mut sector = [0u8; 512];
        let mut detail = 99u32;
        let call = |q: &VirtioDmaPageFfi, r: &VirtioDmaPageFfi, out: *mut u8, d: *mut u32| unsafe {
            starstruck_rust_virtio_blk_read_sector(&mmio, q, r, 0, out, core::ptr::null_mut(), d)
        };
        assert_eq!(
            call(&page, &unaligned, sector.as_mut_ptr(), &mut detail),
            BLK_READ_BAD_ARGUMENT
        );
        assert_eq!(detail, 0);
        // The same page for queue and request is refused.
        assert_eq!(
            call(&page, &page, sector.as_mut_ptr(), &mut detail),
            BLK_READ_BAD_ARGUMENT
        );
        assert_eq!(
            call(&page, &page, core::ptr::null_mut(), core::ptr::null_mut()),
            BLK_READ_BAD_ARGUMENT
        );
        // Unmapped (null) register windows are refused before any access.
        let other = VirtioDmaPageFfi {
            virt: 0x2000,
            phys: 0x2000,
        };
        assert_eq!(
            call(&page, &other, sector.as_mut_ptr(), &mut detail),
            BLK_READ_BAD_ARGUMENT
        );
    }

    #[test]
    fn blk_ffi_struct_layouts_match_the_c_header() {
        assert_eq!(core::mem::size_of::<VirtioBlkMmioFfi>(), 40);
        assert_eq!(core::mem::size_of::<VirtioDmaPageFfi>(), 16);
    }

    #[test]
    fn gpu_ffi_struct_layouts_match_the_c_header() {
        assert_eq!(core::mem::size_of::<VirtioGpuBackingFfi>(), 24);
        assert_eq!(core::mem::size_of::<VirtioGpuTestResultFfi>(), 16);
    }

    #[test]
    fn gpu_test_picture_refuses_bad_arguments_before_touching_the_device() {
        let mmio = VirtioBlkMmioFfi::default();
        let queue = VirtioDmaPageFfi {
            virt: 0x1000,
            phys: 0x1000,
        };
        let command = VirtioDmaPageFfi {
            virt: 0x2000,
            phys: 0x2000,
        };
        let backing = VirtioGpuBackingFfi {
            virt: 0x10_0000,
            phys: 0x10_0000,
            len: 0x30_0000,
        };
        let mut result = VirtioGpuTestResultFfi::default();
        let call = |mmio: &VirtioBlkMmioFfi,
                    queue: &VirtioDmaPageFfi,
                    command: &VirtioDmaPageFfi,
                    backing: &VirtioGpuBackingFfi,
                    result: *mut VirtioGpuTestResultFfi| unsafe {
            starstruck_rust_virtio_gpu_test_picture(mmio, queue, command, backing, result)
        };

        // No place to report: refused without a write.
        assert_eq!(
            call(&mmio, &queue, &command, &backing, core::ptr::null_mut()),
            GPU_TEST_BAD_ARGUMENT
        );
        // Same page twice.
        assert_eq!(
            call(&mmio, &queue, &queue, &backing, &mut result),
            GPU_TEST_BAD_ARGUMENT
        );
        // Backing not page aligned, or too small.
        let crooked = VirtioGpuBackingFfi {
            phys: 0x10_0800,
            ..backing
        };
        assert_eq!(
            call(&mmio, &queue, &command, &crooked, &mut result),
            GPU_TEST_BAD_ARGUMENT
        );
        let tiny = VirtioGpuBackingFfi { len: 16, ..backing };
        assert_eq!(
            call(&mmio, &queue, &command, &tiny, &mut result),
            GPU_TEST_BAD_ARGUMENT
        );
        // Unmapped (null) register windows are refused before any access.
        assert_eq!(
            call(&mmio, &queue, &command, &backing, &mut result),
            GPU_TEST_BAD_ARGUMENT
        );
        assert_eq!((result.width, result.height, result.flushes), (0, 0, 0));
    }

    #[test]
    fn gpu_screen_refuses_bad_arguments_and_calls_before_open() {
        let mut detail = 99;
        // Nothing is open in host tests: flush and close say so.
        assert_eq!(
            starstruck_rust_virtio_gpu_screen_flush(0, 0, 8, 8, &mut detail),
            GPU_SCREEN_NOT_OPEN
        );
        assert_eq!(detail, 0);
        assert_eq!(
            starstruck_rust_virtio_gpu_screen_close(core::ptr::null_mut()),
            GPU_SCREEN_NOT_OPEN
        );
        let mmio = VirtioBlkMmioFfi::default();
        let queue = VirtioDmaPageFfi {
            virt: 0x1000,
            phys: 0x1000,
        };
        let command = VirtioDmaPageFfi {
            virt: 0x2000,
            phys: 0x2000,
        };
        let backing = VirtioGpuBackingFfi {
            virt: 0x10_0000,
            phys: 0x10_0000,
            len: 0x40_0000,
        };
        let open = |queue: &VirtioDmaPageFfi, command: &VirtioDmaPageFfi, backing| unsafe {
            starstruck_rust_virtio_gpu_screen_open(
                &mmio,
                queue,
                command,
                backing,
                1280,
                800,
                core::ptr::null_mut(),
            )
        };
        assert_eq!(open(&queue, &queue, &backing), GPU_SCREEN_BAD_ARGUMENT);
        let crooked = VirtioGpuBackingFfi {
            virt: 0x10_0004,
            ..backing
        };
        assert_eq!(open(&queue, &command, &crooked), GPU_SCREEN_BAD_ARGUMENT);
        // Unmapped (null) register windows are refused before any access.
        assert_eq!(open(&queue, &command, &backing), GPU_SCREEN_BAD_ARGUMENT);
        assert_eq!(
            unsafe {
                starstruck_rust_virtio_gpu_screen_open(
                    core::ptr::null(),
                    &queue,
                    &command,
                    &backing,
                    1,
                    1,
                    core::ptr::null_mut(),
                )
            },
            GPU_SCREEN_BAD_ARGUMENT
        );
    }
}
