//! The user data store: where the desktop keeps files, notes and settings
//! between restarts.
//!
//! Everything the desktop saves lives in one file, [`USER_DATA_PATH`], on
//! the first FAT16 or FAT32 volume of the user data disk. The desktop hands
//! over the whole saved state at once and this module swaps it in with the
//! FAT writer's crash-safe replace (see
//! `docs/architecture/storage-write-safety.md`): after a crash or power cut
//! at any moment, the file holds either the complete previous save or the
//! complete new one, never a mix. One file for everything means one commit
//! point for everything, so a folder and the note saved inside it can never
//! come back half saved.
//!
//! The format of the file's contents is the desktop's business; this module
//! only stores and returns bytes, at most [`USER_DATA_MAX`] of them. Nothing
//! here allocates, and reads and writes go straight between the caller's
//! buffer and the disk one sector at a time.
//!
//! Which disk may hold user data is decided by the caller (the virtio layer
//! checks the disk's signature first). This module only ever touches the
//! blocks of the volume it picked.

use super::block::BlockDevice;
use super::fat::{FatFileSystem, FatType, Recovery};
use super::fs::{FileSystem, FsError, NodeKind};
use super::partition::{Partition, PartitionDevice, PartitionError, read_partition_table};

/// The folder that holds the store on the volume.
pub const USER_DATA_DIR: &[u8] = b"/STARSTRUCK";
/// The one file the store keeps.
pub const USER_DATA_PATH: &[u8] = b"/STARSTRUCK/USERDATA.BIN";
/// Largest saved state, in bytes.
pub const USER_DATA_MAX: usize = 32 * 1024;

const SECTOR: usize = 512;

/// Where the store lives.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct UserDataVolume {
    /// Index of the partition in the partition table (0 is the first).
    pub partition_index: u32,
    /// 16 or 32.
    pub fat_bits: u32,
}

/// What a read found.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct UserDataRead {
    pub volume: UserDataVolume,
    /// `None` when nothing has been saved yet.
    pub size: Option<usize>,
}

/// What a write did.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct UserDataWrite {
    pub volume: UserDataVolume,
    /// True when this was the first save on the volume.
    pub created: bool,
}

/// What a recovery found.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct UserDataRecovery {
    pub volume: UserDataVolume,
    pub recovery: Recovery,
}

/// Why the store could not be read or written.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum UserDataError {
    /// The partition table could not be read or is not valid.
    Partition(PartitionError),
    /// No partition holds a FAT16 or FAT32 volume.
    NoVolume,
    /// The volume refused, or is damaged. [`FsError::NeedsCheck`] means a
    /// save was cut off earlier: the last complete save still reads, but
    /// writes stay off until the volume is checked.
    Fs(FsError),
    /// The saved state is bigger than [`USER_DATA_MAX`] or than the caller's
    /// buffer. Nothing was read or written.
    TooLarge,
    /// The file read back after a save differs from what was written.
    VerifyMismatch,
}

impl From<FsError> for UserDataError {
    fn from(error: FsError) -> Self {
        Self::Fs(error)
    }
}

/// The first partition holding a FAT16 or FAT32 volume, mounted read-only.
/// FAT12 volumes are skipped (the writer does not support them), and so are
/// partitions in other formats. A FAT volume that is damaged stops the
/// search.
fn find_volume<D: BlockDevice + ?Sized>(
    disk: &mut D,
) -> Result<(Partition, UserDataVolume), UserDataError> {
    let table = read_partition_table(disk).map_err(UserDataError::Partition)?;
    for partition in table.partitions() {
        let device =
            PartitionDevice::new(&mut *disk, partition).map_err(UserDataError::Partition)?;
        let fs = match FatFileSystem::mount(device) {
            Ok(fs) => fs,
            Err(FsError::NotThisFormat | FsError::Unsupported) => continue,
            Err(error) => return Err(error.into()),
        };
        let fat_bits = match fs.fat_type() {
            FatType::Fat12 => continue,
            FatType::Fat16 => 16,
            FatType::Fat32 => 32,
        };
        return Ok((
            *partition,
            UserDataVolume {
                partition_index: partition.table_index,
                fat_bits,
            },
        ));
    }
    Err(UserDataError::NoVolume)
}

/// Read the saved state into `buffer`. Reads only.
///
/// Returns `size: None` when nothing has been saved yet (no store file, or
/// no store folder). A saved state larger than `buffer` is refused whole
/// with [`UserDataError::TooLarge`], so the caller never sees part of one.
pub fn read_user_data<D: BlockDevice + ?Sized>(
    disk: &mut D,
    buffer: &mut [u8],
) -> Result<UserDataRead, UserDataError> {
    let (partition, volume) = find_volume(disk)?;
    let device = PartitionDevice::new(&mut *disk, &partition).map_err(UserDataError::Partition)?;
    let mut fs = FatFileSystem::mount(device)?;
    let node = match fs.lookup(USER_DATA_PATH) {
        Ok(node) => node,
        Err(FsError::NotFound) => return Ok(UserDataRead { volume, size: None }),
        Err(error) => return Err(error.into()),
    };
    if node.kind != NodeKind::File {
        return Err(FsError::NotAFile.into());
    }
    let size = usize::try_from(node.size).map_err(|_| UserDataError::TooLarge)?;
    if size > USER_DATA_MAX || size > buffer.len() {
        return Err(UserDataError::TooLarge);
    }
    let read = fs.read(&node, 0, &mut buffer[..size])?;
    if read != size {
        return Err(FsError::Corrupt.into());
    }
    Ok(UserDataRead {
        volume,
        size: Some(size),
    })
}

/// Save `data` as the new state, replacing the previous save in one commit,
/// then read it back through a fresh read-only mount.
///
/// The first save also creates [`USER_DATA_DIR`] if it is missing. Every
/// check happens before the first write; the volume is marked dirty only
/// while the save runs and clean again afterwards, also when the save is
/// refused part way (for example for lack of space), so a refusal leaves the
/// previous save in place and later saves still work.
pub fn write_user_data<D: BlockDevice + ?Sized>(
    disk: &mut D,
    data: &[u8],
) -> Result<UserDataWrite, UserDataError> {
    if data.len() > USER_DATA_MAX {
        return Err(UserDataError::TooLarge);
    }
    let (partition, volume) = find_volume(disk)?;
    let device =
        PartitionDevice::new_writable(&mut *disk, &partition).map_err(UserDataError::Partition)?;
    let mut fs = FatFileSystem::mount(device)?;
    fs.begin_writes()?;
    let change = save(&mut fs, data);
    let ended = fs.end_writes();
    let created = change?;
    ended?;

    let device = PartitionDevice::new(fs.into_device().into_parent(), &partition)
        .map_err(UserDataError::Partition)?;
    verify(FatFileSystem::mount(device)?, data)?;
    Ok(UserDataWrite { volume, created })
}

/// Bring the store's volume back after a save was cut off part way.
///
/// A cut-off save leaves the volume marked dirty, which keeps every later
/// save refused (`NeedsCheck`). The FAT write order guarantees that such a
/// volume still holds the complete previous save or the complete new one,
/// and that the only other damage is leaked clusters and FAT mirrors that
/// lag behind; [`FatFileSystem::recover`] frees the first, fixes the second
/// and marks the volume clean, without changing anything a reader sees, so
/// saving can carry on. A volume that was not cut off is left alone
/// (`repaired: false`, nothing written). `scratch` is lent for the
/// recovery's bitmap of reachable clusters (one bit per cluster).
///
/// This runs only on the user data disk, whose one writer is this store,
/// so a dirty volume there can only mean a cut-off save. Anything a cut-off
/// save cannot leave (cross-linked or broken chains, a recorded I/O error)
/// is refused with nothing written, and the volume stays read-only.
pub fn recover_user_data<D: BlockDevice + ?Sized>(
    disk: &mut D,
    scratch: &mut [u8],
) -> Result<UserDataRecovery, UserDataError> {
    let (partition, volume) = find_volume(disk)?;
    let device =
        PartitionDevice::new_writable(&mut *disk, &partition).map_err(UserDataError::Partition)?;
    let mut fs = FatFileSystem::mount(device)?;
    let recovery = fs.recover(scratch)?;
    Ok(UserDataRecovery { volume, recovery })
}

/// The change itself, on a volume open for writes. Returns whether the
/// store file was created.
fn save<D: BlockDevice>(fs: &mut FatFileSystem<D>, data: &[u8]) -> Result<bool, FsError> {
    match fs.lookup(USER_DATA_DIR) {
        Ok(node) if node.kind == NodeKind::Directory => {}
        Ok(_) => return Err(FsError::NotADirectory),
        Err(FsError::NotFound) => fs.create_dir(USER_DATA_DIR)?,
        Err(error) => return Err(error),
    }
    match fs.lookup(USER_DATA_PATH) {
        Ok(node) if node.kind == NodeKind::File => {
            fs.replace_file(USER_DATA_PATH, data).map(|()| false)
        }
        Ok(_) => Err(FsError::NotAFile),
        Err(FsError::NotFound) => fs.create_file(USER_DATA_PATH, data).map(|()| true),
        Err(error) => Err(error),
    }
}

/// Check, a sector at a time, that the store file holds exactly `data`.
fn verify<D: BlockDevice>(mut fs: FatFileSystem<D>, data: &[u8]) -> Result<(), UserDataError> {
    let node = fs.lookup(USER_DATA_PATH)?;
    if node.kind != NodeKind::File || node.size != data.len() as u64 {
        return Err(UserDataError::VerifyMismatch);
    }
    let mut back = [0u8; SECTOR];
    for (index, chunk) in data.chunks(SECTOR).enumerate() {
        let read = fs.read(&node, (index * SECTOR) as u64, &mut back[..chunk.len()])?;
        if read != chunk.len() || back[..read] != *chunk {
            return Err(UserDataError::VerifyMismatch);
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    extern crate std;

    use std::vec;
    use std::vec::Vec;

    use super::*;
    use crate::storage::crash::{RecordingDevice, for_each_crash_state};
    use crate::storage::fat::tests::Image;
    use crate::storage::partition::tests::{Disk, Gpt};

    const FAT16_START: usize = 100;
    const FAT16_BLOCKS: usize = 8192;
    const DISK_BLOCKS: usize = FAT16_START + FAT16_BLOCKS + 100;

    /// A GPT disk with one FAT16 volume and nothing on it, as
    /// `make test-uefi` and `make run-uefi` build the user data disk (they
    /// also make an empty `/STARSTRUCK`, which the store does not need).
    fn blank_bytes() -> Vec<u8> {
        let fat16 = Image::new(FatType::Fat16).into_bytes();
        let mut disk = Gpt::new(DISK_BLOCKS)
            .entry(
                0,
                FAT16_START as u64,
                (FAT16_START + FAT16_BLOCKS - 1) as u64,
            )
            .build();
        disk.bytes[FAT16_START * SECTOR..][..fat16.len()].copy_from_slice(&fat16);
        disk.bytes
    }

    fn blank_disk() -> Disk {
        let mut disk = Gpt::new(DISK_BLOCKS).build();
        disk.bytes = blank_bytes();
        disk.allow_writes();
        disk
    }

    fn read_all<D: BlockDevice + ?Sized>(disk: &mut D) -> Option<Vec<u8>> {
        let mut buffer = vec![0u8; USER_DATA_MAX];
        let read = read_user_data(disk, &mut buffer).unwrap();
        assert_eq!(
            read.volume,
            UserDataVolume {
                partition_index: 0,
                fat_bits: 16
            }
        );
        read.size.map(|size| buffer[..size].to_vec())
    }

    fn pattern(len: usize, seed: u8) -> Vec<u8> {
        (0..len)
            .map(|i| (i as u8).wrapping_mul(31) ^ seed)
            .collect()
    }

    #[test]
    fn a_blank_disk_has_nothing_saved() {
        let mut disk = blank_disk();
        let writes = disk.writes;
        assert_eq!(read_all(&mut disk), None);
        assert_eq!(disk.writes, writes);
    }

    #[test]
    fn saves_then_replaces_and_reads_back() {
        let mut disk = blank_disk();
        let first = pattern(1500, 1);
        let written = write_user_data(&mut disk, &first).unwrap();
        assert!(written.created);
        assert_eq!(written.volume.fat_bits, 16);
        assert_eq!(read_all(&mut disk), Some(first));

        for (len, seed) in [(USER_DATA_MAX, 2), (0, 3), (700, 4)] {
            let next = pattern(len, seed);
            let written = write_user_data(&mut disk, &next).unwrap();
            assert!(!written.created);
            assert_eq!(read_all(&mut disk), Some(next));
        }
        // The volume is marked clean again after every save.
        let fat = (FAT16_START + 1) * SECTOR;
        assert_eq!(&disk.bytes[fat + 2..fat + 4], &[0xFF, 0xFF]);
    }

    #[test]
    fn writes_stay_inside_the_volume() {
        let mut disk = blank_disk();
        let before = disk.bytes.clone();
        write_user_data(&mut disk, &pattern(5000, 9)).unwrap();
        let volume = FAT16_START * SECTOR..(FAT16_START + FAT16_BLOCKS) * SECTOR;
        for (i, (a, b)) in disk.bytes.iter().zip(&before).enumerate() {
            if !volume.contains(&i) {
                assert_eq!(a, b, "byte {i} outside the volume changed");
            }
        }
    }

    #[test]
    fn refusals_change_nothing() {
        let mut disk = blank_disk();
        write_user_data(&mut disk, b"kept").unwrap();
        let before = disk.bytes.clone();
        let writes = disk.writes;

        let too_big = vec![0u8; USER_DATA_MAX + 1];
        assert_eq!(
            write_user_data(&mut disk, &too_big),
            Err(UserDataError::TooLarge)
        );
        // A buffer too small for the saved state gets nothing.
        let mut small = [0u8; 3];
        assert_eq!(
            read_user_data(&mut disk, &mut small),
            Err(UserDataError::TooLarge)
        );
        assert_eq!(small, [0; 3]);

        // A save cut off earlier leaves the volume marked dirty: the last
        // save still reads, but no more writes happen until it is checked.
        let fat = (FAT16_START + 1) * SECTOR;
        disk.bytes[fat + 3] &= 0x7F;
        let before_dirty = disk.bytes.clone();
        assert_eq!(
            write_user_data(&mut disk, b"new"),
            Err(UserDataError::Fs(FsError::NeedsCheck))
        );
        assert_eq!(disk.writes, writes);
        assert!(disk.bytes == before_dirty);
        assert_eq!(read_all(&mut disk), Some(b"kept".to_vec()));
        disk.bytes[fat + 3] |= 0x80;
        assert!(disk.bytes == before);
    }

    #[test]
    fn a_disk_without_a_writable_fat_volume_is_refused() {
        // Only FAT12: the writer does not support it.
        let fat12 = Image::new(FatType::Fat12).into_bytes();
        let mut disk = Gpt::new(4000).entry(0, 100, 100 + 2047).build();
        disk.bytes[100 * SECTOR..][..fat12.len()].copy_from_slice(&fat12);
        disk.allow_writes();
        let mut buffer = [0u8; 16];
        assert_eq!(
            read_user_data(&mut disk, &mut buffer),
            Err(UserDataError::NoVolume)
        );
        assert_eq!(
            write_user_data(&mut disk, b"x"),
            Err(UserDataError::NoVolume)
        );
        assert_eq!(disk.writes, 0);

        // No partition table at all.
        let mut disk = Gpt::new(4000).build();
        disk.bytes.fill(0);
        disk.allow_writes();
        assert!(matches!(
            write_user_data(&mut disk, b"x"),
            Err(UserDataError::Partition(_))
        ));
        assert_eq!(disk.writes, 0);
    }

    #[test]
    fn a_store_path_taken_by_something_else_is_refused() {
        let mut image = Image::new(FatType::Fat16);
        let root = image.root();
        // A file named STARSTRUCK where the folder should be.
        image.add_file(
            root,
            b"STARST~1   ",
            Some("STARSTRUCK"),
            &[2],
            b"not a folder",
        );
        let fat16 = image.into_bytes();
        let mut disk = Gpt::new(DISK_BLOCKS)
            .entry(
                0,
                FAT16_START as u64,
                (FAT16_START + FAT16_BLOCKS - 1) as u64,
            )
            .build();
        disk.bytes[FAT16_START * SECTOR..][..fat16.len()].copy_from_slice(&fat16);
        disk.allow_writes();
        assert_eq!(
            write_user_data(&mut disk, b"x"),
            Err(UserDataError::Fs(FsError::NotADirectory))
        );
        let mut buffer = [0u8; 16];
        assert_eq!(
            read_user_data(&mut disk, &mut buffer),
            Err(UserDataError::Fs(FsError::NotADirectory))
        );
    }

    /// Every disk a crash could leave during `save` reads as exactly one of
    /// `allowed`, with the volume still mountable and its FAT copies intact
    /// enough for the reader.
    fn check_crash_states(base: &[u8], data: &[u8], allowed: &[Option<&[u8]>]) {
        let mut device = RecordingDevice::new(base.to_vec());
        write_user_data(&mut device, data).unwrap();
        let mut seen_new = false;
        let states = for_each_crash_state(base, device.ops(), 1 << 14, |point, image| {
            let mut disk = Gpt::new(DISK_BLOCKS).build();
            disk.bytes = image.to_vec();
            let got = read_all(&mut disk);
            let got = got.as_deref();
            assert!(
                allowed.contains(&got),
                "crash point {point}: read {} bytes, not an allowed save",
                got.map_or(0, <[u8]>::len)
            );
            seen_new |= got == Some(data);
        });
        assert!(states > 0);
        assert!(seen_new, "the new save never became visible");
    }

    #[test]
    fn a_crash_during_the_first_save_leaves_nothing_or_the_save() {
        let base = blank_bytes();
        let data = pattern(900, 5);
        check_crash_states(&base, &data, &[None, Some(&data)]);
    }

    #[test]
    fn a_crash_during_a_later_save_leaves_the_old_or_the_new_save() {
        let mut disk = blank_disk();
        let old = pattern(1000, 6);
        write_user_data(&mut disk, &old).unwrap();
        let new = pattern(600, 7);
        check_crash_states(&disk.bytes, &new, &[Some(&old), Some(&new)]);
    }

    /// After recovery: the volume reads as `allowed`, is clean, has no
    /// leaked clusters left (a second recovery of it, forced by marking it
    /// dirty again, frees nothing) and takes a new save.
    fn check_recovered(image: &[u8], allowed: &[Option<&[u8]>], point: usize) {
        let mut disk = Gpt::new(DISK_BLOCKS).build();
        disk.bytes = image.to_vec();
        disk.allow_writes();
        let mut scratch = vec![0u8; 4096];
        recover_user_data(&mut disk, &mut scratch)
            .unwrap_or_else(|error| panic!("crash point {point}: recovery failed: {error:?}"));
        let got = read_all(&mut disk);
        assert!(allowed.contains(&got.as_deref()), "crash point {point}");
        let fat = (FAT16_START + 1) * SECTOR;
        assert_eq!(
            &disk.bytes[fat + 2..fat + 4],
            &[0xFF, 0xFF],
            "crash point {point}"
        );
        let mut again = disk.bytes.clone();
        // Entry 1 in both FAT copies (the test volume's FATs are 32 sectors).
        again[fat + 3] &= 0x7F;
        again[fat + 32 * SECTOR + 3] &= 0x7F;
        let mut check = Gpt::new(DISK_BLOCKS).build();
        check.bytes = again;
        check.allow_writes();
        let second = recover_user_data(&mut check, &mut scratch).unwrap();
        assert!(second.recovery.repaired);
        assert_eq!(
            second.recovery.freed_clusters, 0,
            "crash point {point}: leak left"
        );
        assert_eq!(second.recovery.fat_sectors_fixed, 0, "crash point {point}");
        let next = pattern(300, 42);
        write_user_data(&mut disk, &next).unwrap();
        assert_eq!(read_all(&mut disk), Some(next));
    }

    #[test]
    fn every_crash_state_of_a_save_recovers_and_saving_carries_on() {
        // A first save, then a later one.
        let blank = blank_bytes();
        let first = pattern(900, 11);
        let mut later_base = blank_disk();
        let old = pattern(1000, 12);
        write_user_data(&mut later_base, &old).unwrap();
        let new = pattern(600, 13);
        type Case<'a> = (&'a [u8], &'a [u8], [Option<&'a [u8]>; 2]);
        let cases: [Case<'_>; 2] = [
            (&blank, &first, [None, Some(&first)]),
            (&later_base.bytes, &new, [Some(&old), Some(&new)]),
        ];
        for (base, data, allowed) in cases {
            let mut device = RecordingDevice::new(base.to_vec());
            write_user_data(&mut device, data).unwrap();
            let mut dirty_states = 0;
            for_each_crash_state(base, device.ops(), 1 << 14, |point, image| {
                let fat = (FAT16_START + 1) * SECTOR;
                dirty_states += usize::from(image[fat + 3] & 0x80 == 0);
                check_recovered(image, &allowed, point);
            });
            assert!(dirty_states > 0);
        }
    }

    #[test]
    fn a_crash_during_recovery_still_recovers() {
        let mut disk = blank_disk();
        let old = pattern(1000, 21);
        write_user_data(&mut disk, &old).unwrap();
        let new = pattern(700, 22);
        let mut device = RecordingDevice::new(disk.bytes.clone());
        write_user_data(&mut device, &new).unwrap();
        // Cut the save off at each flush, so the volume is dirty with work
        // in flight; then cut the recovery off at every point.
        let flushes: Vec<usize> = device
            .ops()
            .iter()
            .enumerate()
            .filter(|(_, op)| matches!(op, crate::storage::crash::Op::Flush))
            .map(|(i, _)| i + 1)
            .collect();
        let allowed = [Some(old.as_slice()), Some(new.as_slice())];
        let mut checked = 0;
        for &cut in &flushes[1..flushes.len() - 1] {
            let mut cut_image = disk.bytes.clone();
            for op in &device.ops()[..cut] {
                if let crate::storage::crash::Op::Write { sector, data } = op {
                    let start = *sector as usize * SECTOR;
                    cut_image[start..start + SECTOR].copy_from_slice(data);
                }
            }
            let mut recording = RecordingDevice::new(cut_image.clone());
            let mut scratch = vec![0u8; 4096];
            recover_user_data(&mut recording, &mut scratch).unwrap();
            for_each_crash_state(&cut_image, recording.ops(), 1 << 12, |point, image| {
                check_recovered(image, &allowed, point);
                checked += 1;
            });
        }
        assert!(checked > 0);
    }

    #[test]
    fn a_clean_volume_is_not_touched_by_recovery() {
        let mut disk = blank_disk();
        write_user_data(&mut disk, b"kept").unwrap();
        let before = disk.bytes.clone();
        let writes = disk.writes;
        let mut scratch = vec![0u8; 4096];
        let found = recover_user_data(&mut disk, &mut scratch).unwrap();
        assert!(!found.recovery.repaired);
        assert_eq!(disk.writes, writes);
        assert!(disk.bytes == before);
    }

    #[test]
    fn after_a_crash_the_old_save_survives_and_writes_wait_for_a_check() {
        let mut disk = blank_disk();
        let old = pattern(800, 8);
        write_user_data(&mut disk, &old).unwrap();
        let base = disk.bytes.clone();
        let mut device = RecordingDevice::new(base.clone());
        write_user_data(&mut device, &pattern(800, 9)).unwrap();
        // Cut the power right after the volume was marked dirty: the first
        // flush after the first write.
        let ops = device.ops();
        let cut = ops
            .iter()
            .enumerate()
            .filter(|(_, op)| matches!(op, crate::storage::crash::Op::Flush))
            .nth(1)
            .map(|(i, _)| i + 1)
            .unwrap();
        let mut checked = false;
        for_each_crash_state(&base, &ops[..cut], 1 << 10, |point, image| {
            if point != cut {
                return;
            }
            let mut disk = Gpt::new(DISK_BLOCKS).build();
            disk.bytes = image.to_vec();
            disk.allow_writes();
            assert_eq!(read_all(&mut disk), Some(old.clone()));
            assert_eq!(
                write_user_data(&mut disk, b"later"),
                Err(UserDataError::Fs(FsError::NeedsCheck))
            );
            checked = true;
        });
        assert!(checked);
    }
}
