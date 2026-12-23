//! C ABI for the user data store (`storage::user_data`) on a virtio-blk disk.
//!
//! The desktop keeps its files, notes and settings in one saved state on a
//! disk set aside for user data. Such a disk is recognised by
//! [`USER_DATA_SIGNATURE`] at the start of sector 0 (the boot-code area of a
//! GPT protective MBR, which nothing else uses). Both calls read sector 0
//! first and refuse any other disk with [`BLK_NOT_USER_DATA`], so the kernel
//! never reads saved state from, or writes it to, a disk that was not made
//! for it. Like every virtio-blk call, each one brings the device up, does
//! its work and resets it before returning.
//!
//! Status codes are the `BLK_*` codes of [`super::ffi`], plus the two below.

use super::blk::{DmaRegion, MmioBlkTransport, SECTOR_SIZE, VirtioBlk, VirtioBlockDevice};
use super::ffi::{
    BLK_FS_INVALID, BLK_FS_NOT_FOUND, BLK_FS_WRITE_REFUSED, BLK_PARTITION_INVALID,
    BLK_READ_BAD_ARGUMENT, BLK_READ_REQUEST_FAILED, BLK_VERIFY_MISMATCH, DETAIL_BLOCK_LAYER,
    VirtioBlkMmioFfi, VirtioDmaPageFfi, blk_error_code, blk_session, fs_error_code,
    partition_error_code,
};
use crate::storage::fs::FsError;
use crate::storage::partition::PartitionError;
use crate::storage::user_data::{
    StoreFile, USER_DATA_MAX, UserDataError, UserDataVolume, read_store_file, recover_user_data,
    write_store_file,
};

/// Sector 0 of a user data disk starts with these bytes.
pub const USER_DATA_SIGNATURE: &[u8] = b"STARSTRUCK USER DATA DISK";

/// Sector 0 does not carry [`USER_DATA_SIGNATURE`]; nothing was read past
/// sector 0 and nothing was written.
pub const BLK_NOT_USER_DATA: u32 = 11;
/// The saved state is larger than [`USER_DATA_MAX`] or the caller's buffer;
/// nothing was read or written.
pub const BLK_USER_DATA_TOO_LARGE: u32 = 12;

/// What a user data call found or did.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct VirtioBlkUserDataFfi {
    /// Partition holding the store (0 is the first table entry).
    pub partition_index: u32,
    /// 16 or 32.
    pub fat_bits: u32,
    /// Read: 1 if a saved state was found, 0 if nothing was saved yet.
    /// Write: 1 if this was the first save, 0 if it replaced one.
    pub found: u32,
    /// Bytes read, or written and read back.
    pub bytes: u32,
}

/// What a recovery call found or did.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct VirtioBlkUserDataRecoveryFfi {
    pub partition_index: u32,
    pub fat_bits: u32,
    /// 1 if the volume was left dirty by a cut-off save and was repaired;
    /// 0 if it was clean and nothing was written.
    pub repaired: u32,
    /// Leaked clusters freed.
    pub freed_clusters: u32,
    /// FAT sectors whose mirror copies were brought in line.
    pub fat_sectors_fixed: u32,
    pub reserved: u32,
}

fn failure(error: UserDataError, disk: &VirtioBlockDevice<'_, '_, MmioBlkTransport>) -> (u32, u32) {
    let io = || disk.last_error().map_or(DETAIL_BLOCK_LAYER, blk_error_code);
    match error {
        UserDataError::Partition(PartitionError::Io(_)) | UserDataError::Fs(FsError::Io(_)) => {
            (BLK_READ_REQUEST_FAILED, io())
        }
        UserDataError::Partition(error) => (BLK_PARTITION_INVALID, partition_error_code(error)),
        UserDataError::NoVolume => (BLK_FS_NOT_FOUND, 0),
        UserDataError::TooLarge => (BLK_USER_DATA_TOO_LARGE, 0),
        UserDataError::VerifyMismatch => (BLK_VERIFY_MISMATCH, 0),
        UserDataError::Fs(
            error @ (FsError::NotFound | FsError::NotADirectory | FsError::NotAFile),
        ) => (BLK_FS_NOT_FOUND, fs_error_code(error)),
        UserDataError::Fs(error @ (FsError::Corrupt | FsError::NotThisFormat)) => {
            (BLK_FS_INVALID, fs_error_code(error))
        }
        UserDataError::Fs(error) => (BLK_FS_WRITE_REFUSED, fs_error_code(error)),
    }
}

/// Read sector 0 and check the signature. With `writable`, also require a
/// device that accepts writes and can flush.
///
/// # Safety
/// As for [`VirtioBlk::read_sector`].
unsafe fn require_user_data_disk(
    device: &mut VirtioBlk<'_, MmioBlkTransport>,
    request_mem: DmaRegion,
    writable: bool,
) -> Result<(), (u32, u32)> {
    let mut first = [0u8; SECTOR_SIZE];
    // SAFETY: forwarded from the caller.
    unsafe { device.read_sector(request_mem, 0, &mut first) }
        .map_err(|error| (BLK_READ_REQUEST_FAILED, blk_error_code(error)))?;
    if !first.starts_with(USER_DATA_SIGNATURE) {
        return Err((BLK_NOT_USER_DATA, 0));
    }
    if writable && device.is_read_only() {
        return Err((
            BLK_READ_REQUEST_FAILED,
            blk_error_code(super::blk::BlkError::ReadOnly),
        ));
    }
    if writable && !device.supports_flush() {
        return Err((
            BLK_READ_REQUEST_FAILED,
            blk_error_code(super::blk::BlkError::FlushUnsupported),
        ));
    }
    Ok(())
}

fn report(volume: UserDataVolume, found: bool, bytes: usize) -> VirtioBlkUserDataFfi {
    VirtioBlkUserDataFfi {
        partition_index: volume.partition_index,
        fat_bits: volume.fat_bits,
        found: u32::from(found),
        // At most `USER_DATA_MAX`, so this always fits.
        bytes: bytes as u32,
    }
}

/// Read the saved state from a user data disk into `buffer` (`capacity`
/// bytes), then reset the device. Reads only.
///
/// `found` is 0 when nothing has been saved yet. A saved state larger than
/// `capacity` is refused whole ([`BLK_USER_DATA_TOO_LARGE`]). Returns one of
/// the `BLK_*` codes.
///
/// # Safety
/// As for [`super::ffi::starstruck_rust_virtio_blk_read_sector`]; `buffer`
/// must be valid for `capacity` bytes of writes and must not be a DMA page,
/// and `result_out` must point to a writable [`VirtioBlkUserDataFfi`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_blk_user_data_read(
    mmio: *const VirtioBlkMmioFfi,
    queue_page: *const VirtioDmaPageFfi,
    request_page: *const VirtioDmaPageFfi,
    store: u32,
    buffer: *mut u8,
    capacity: usize,
    result_out: *mut VirtioBlkUserDataFfi,
    capacity_out: *mut u64,
    detail_out: *mut u32,
) -> u32 {
    let file = StoreFile::from_index(store);
    if result_out.is_null() || buffer.is_null() || capacity == 0 || file.is_none() {
        if !detail_out.is_null() {
            // SAFETY: caller guarantees a non-null `detail_out` is writable.
            unsafe { detail_out.write(0) };
        }
        return BLK_READ_BAD_ARGUMENT;
    }
    let capacity = capacity.min(USER_DATA_MAX);
    let work = |device: &mut VirtioBlk<'_, MmioBlkTransport>, request_mem: DmaRegion| {
        // SAFETY: the request page meets the driver's requirements.
        unsafe { require_user_data_disk(device, request_mem, false) }?;
        // SAFETY: as above.
        let mut disk = unsafe { VirtioBlockDevice::new(device, request_mem) }
            .map_err(|error| (BLK_READ_REQUEST_FAILED, blk_error_code(error)))?;
        // SAFETY: the caller guarantees `capacity` writable bytes at `buffer`
        // that nothing else uses during the call.
        let buffer = unsafe { core::slice::from_raw_parts_mut(buffer, capacity) };
        let file = file.unwrap_or(StoreFile::UserData);
        let read =
            read_store_file(&mut disk, file, buffer).map_err(|error| failure(error, &disk))?;
        let result = report(read.volume, read.size.is_some(), read.size.unwrap_or(0));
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

/// Save `data` (`data_len` bytes, at most [`USER_DATA_MAX`]) as the new
/// state on a user data disk, replacing the previous save in one commit,
/// read it back through a fresh mount, then reset the device.
///
/// Nothing is written unless sector 0 carries [`USER_DATA_SIGNATURE`] and
/// the device accepts writes and can flush. Writes stay inside the store's
/// FAT volume and follow `docs/architecture/storage-write-safety.md`.
/// [`BLK_FS_WRITE_REFUSED`] with detail 11 means an earlier save was cut off:
/// the last complete save still reads, but saving stays off until the volume
/// is checked. Returns one of the `BLK_*` codes.
///
/// # Safety
/// As for [`super::ffi::starstruck_rust_virtio_blk_read_sector`]; `data` must
/// point to `data_len` readable bytes that stay unchanged during the call
/// (or be null with `data_len` 0), and `result_out` must point to a writable
/// [`VirtioBlkUserDataFfi`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_blk_user_data_write(
    mmio: *const VirtioBlkMmioFfi,
    queue_page: *const VirtioDmaPageFfi,
    request_page: *const VirtioDmaPageFfi,
    store: u32,
    data: *const u8,
    data_len: usize,
    result_out: *mut VirtioBlkUserDataFfi,
    capacity_out: *mut u64,
    detail_out: *mut u32,
) -> u32 {
    if let Some(status) = super::ffi::refused_in_live_mode(detail_out) {
        return status;
    }
    let file = StoreFile::from_index(store);
    if result_out.is_null() || (data.is_null() && data_len != 0) || file.is_none() {
        if !detail_out.is_null() {
            // SAFETY: caller guarantees a non-null `detail_out` is writable.
            unsafe { detail_out.write(0) };
        }
        return BLK_READ_BAD_ARGUMENT;
    }
    if data_len > USER_DATA_MAX {
        if !detail_out.is_null() {
            // SAFETY: as above.
            unsafe { detail_out.write(0) };
        }
        return BLK_USER_DATA_TOO_LARGE;
    }
    let work = |device: &mut VirtioBlk<'_, MmioBlkTransport>, request_mem: DmaRegion| {
        // SAFETY: the request page meets the driver's requirements.
        unsafe { require_user_data_disk(device, request_mem, true) }?;
        // SAFETY: as above.
        let mut disk = unsafe { VirtioBlockDevice::new(device, request_mem) }
            .map_err(|error| (BLK_READ_REQUEST_FAILED, blk_error_code(error)))?;
        let data: &[u8] = if data_len == 0 {
            &[]
        } else {
            // SAFETY: checked non-null; the caller guarantees `data_len`
            // readable bytes that stay unchanged during the call.
            unsafe { core::slice::from_raw_parts(data, data_len) }
        };
        let file = file.unwrap_or(StoreFile::UserData);
        let written =
            write_store_file(&mut disk, file, data).map_err(|error| failure(error, &disk))?;
        let result = report(written.volume, written.created, data.len());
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

/// After a save was cut off (crash or power cut), bring the user data
/// disk's volume back to a clean state so saving can carry on, then reset
/// the device. Frees only clusters no file or folder reaches and fixes
/// lagging FAT mirrors; the last complete save is untouched. A volume that
/// was not cut off is left alone (`repaired` 0, nothing written).
///
/// Nothing is written unless sector 0 carries [`USER_DATA_SIGNATURE`] and
/// the device accepts writes and can flush. `scratch` (`scratch_len` bytes,
/// one bit per cluster of the volume) is used for the bitmap of reachable
/// clusters. Returns one of the `BLK_*` codes; damage a cut-off save cannot
/// leave is [`BLK_FS_INVALID`] or [`BLK_FS_WRITE_REFUSED`] with nothing
/// written.
///
/// # Safety
/// As for [`super::ffi::starstruck_rust_virtio_blk_read_sector`]; `scratch`
/// must be valid for `scratch_len` bytes of writes and not be a DMA page,
/// and `result_out` must point to a writable
/// [`VirtioBlkUserDataRecoveryFfi`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_virtio_blk_user_data_recover(
    mmio: *const VirtioBlkMmioFfi,
    queue_page: *const VirtioDmaPageFfi,
    request_page: *const VirtioDmaPageFfi,
    scratch: *mut u8,
    scratch_len: usize,
    result_out: *mut VirtioBlkUserDataRecoveryFfi,
    capacity_out: *mut u64,
    detail_out: *mut u32,
) -> u32 {
    if let Some(status) = super::ffi::refused_in_live_mode(detail_out) {
        return status;
    }
    if result_out.is_null() || scratch.is_null() || scratch_len == 0 {
        if !detail_out.is_null() {
            // SAFETY: caller guarantees a non-null `detail_out` is writable.
            unsafe { detail_out.write(0) };
        }
        return BLK_READ_BAD_ARGUMENT;
    }
    let work = |device: &mut VirtioBlk<'_, MmioBlkTransport>, request_mem: DmaRegion| {
        // SAFETY: the request page meets the driver's requirements.
        unsafe { require_user_data_disk(device, request_mem, true) }?;
        // SAFETY: as above.
        let mut disk = unsafe { VirtioBlockDevice::new(device, request_mem) }
            .map_err(|error| (BLK_READ_REQUEST_FAILED, blk_error_code(error)))?;
        // SAFETY: the caller guarantees `scratch_len` writable bytes at
        // `scratch` that nothing else uses during the call.
        let scratch = unsafe { core::slice::from_raw_parts_mut(scratch, scratch_len) };
        let found = recover_user_data(&mut disk, scratch).map_err(|error| failure(error, &disk))?;
        let result = VirtioBlkUserDataRecoveryFfi {
            partition_index: found.volume.partition_index,
            fat_bits: found.volume.fat_bits,
            repaired: u32::from(found.recovery.repaired),
            freed_clusters: found.recovery.freed_clusters,
            fat_sectors_fixed: found.recovery.fat_sectors_fixed,
            reserved: 0,
        };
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn c_layout_is_stable() {
        assert_eq!(core::mem::size_of::<VirtioBlkUserDataFfi>(), 16);
        assert_eq!(core::mem::align_of::<VirtioBlkUserDataFfi>(), 4);
        assert_eq!(core::mem::size_of::<VirtioBlkUserDataRecoveryFfi>(), 24);
    }

    #[test]
    fn status_codes_do_not_clash_with_the_shared_ones() {
        use super::super::ffi::{
            BLK_NOT_SCRATCH, BLK_READ_INIT_FAILED, BLK_READ_OK, BLK_READ_RESET_FAILED,
        };
        let shared = [
            BLK_READ_OK,
            BLK_READ_BAD_ARGUMENT,
            BLK_READ_INIT_FAILED,
            BLK_READ_REQUEST_FAILED,
            BLK_READ_RESET_FAILED,
            BLK_NOT_SCRATCH,
            BLK_VERIFY_MISMATCH,
            BLK_PARTITION_INVALID,
            BLK_FS_INVALID,
            BLK_FS_NOT_FOUND,
            BLK_FS_WRITE_REFUSED,
        ];
        for code in [BLK_NOT_USER_DATA, BLK_USER_DATA_TOO_LARGE] {
            assert!(!shared.contains(&code));
        }
    }

    #[test]
    fn bad_arguments_are_refused_before_the_device_is_touched() {
        let page = VirtioDmaPageFfi {
            virt: 0x1000,
            phys: 0x1000,
        };
        let mmio = VirtioBlkMmioFfi::default();
        let mut result = VirtioBlkUserDataFfi::default();
        let mut detail = 99u32;
        let mut buffer = [0u8; 8];
        // SAFETY: every pointer is either null or valid; the calls return
        // before using the (unmapped) device addresses.
        unsafe {
            assert_eq!(
                starstruck_rust_virtio_blk_user_data_read(
                    &mmio,
                    &page,
                    &page,
                    0,
                    core::ptr::null_mut(),
                    8,
                    &mut result,
                    core::ptr::null_mut(),
                    &mut detail,
                ),
                BLK_READ_BAD_ARGUMENT
            );
            assert_eq!(detail, 0);
            assert_eq!(
                starstruck_rust_virtio_blk_user_data_read(
                    &mmio,
                    &page,
                    &page,
                    0,
                    buffer.as_mut_ptr(),
                    0,
                    &mut result,
                    core::ptr::null_mut(),
                    core::ptr::null_mut(),
                ),
                BLK_READ_BAD_ARGUMENT
            );
            assert_eq!(
                starstruck_rust_virtio_blk_user_data_write(
                    &mmio,
                    &page,
                    &page,
                    0,
                    core::ptr::null(),
                    4,
                    &mut result,
                    core::ptr::null_mut(),
                    core::ptr::null_mut(),
                ),
                BLK_READ_BAD_ARGUMENT
            );
            assert_eq!(
                starstruck_rust_virtio_blk_user_data_write(
                    &mmio,
                    &page,
                    &page,
                    0,
                    buffer.as_ptr(),
                    USER_DATA_MAX + 1,
                    &mut result,
                    core::ptr::null_mut(),
                    core::ptr::null_mut(),
                ),
                BLK_USER_DATA_TOO_LARGE
            );
            assert_eq!(
                starstruck_rust_virtio_blk_user_data_write(
                    &mmio,
                    &page,
                    &page,
                    0,
                    buffer.as_ptr(),
                    4,
                    core::ptr::null_mut(),
                    core::ptr::null_mut(),
                    core::ptr::null_mut(),
                ),
                BLK_READ_BAD_ARGUMENT
            );
        }
        // An unknown store file.
        // SAFETY: as above.
        unsafe {
            assert_eq!(
                starstruck_rust_virtio_blk_user_data_read(
                    &mmio,
                    &page,
                    &page,
                    2,
                    buffer.as_mut_ptr(),
                    8,
                    &mut result,
                    core::ptr::null_mut(),
                    &mut detail,
                ),
                BLK_READ_BAD_ARGUMENT
            );
            assert_eq!(
                starstruck_rust_virtio_blk_user_data_write(
                    &mmio,
                    &page,
                    &page,
                    2,
                    buffer.as_ptr(),
                    4,
                    &mut result,
                    core::ptr::null_mut(),
                    &mut detail,
                ),
                BLK_READ_BAD_ARGUMENT
            );
        }
        assert_eq!(result, VirtioBlkUserDataFfi::default());
    }
}
