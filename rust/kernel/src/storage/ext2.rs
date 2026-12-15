//! ext2 reader, with careful writes.
//!
//! Mounts an ext2 volume (or an ext3 volume whose journal is clean) from any
//! 512-byte-block [`BlockDevice`] and implements [`FileSystem`]. Files are
//! found through the classic block map: twelve direct pointers, then single,
//! double and triple indirect blocks. Pointers of 0 are holes and read as
//! zeros.
//!
//! Supported: block sizes of 1, 2 and 4 KiB, revision 0 and 1 superblocks,
//! any power-of-two inode size up to the block size, typed directory entries
//! (`filetype`), `flex_bg`, files larger than 4 GiB (`large_file`), and
//! hashed directories, which are read linearly. Refused as
//! [`FsError::Unsupported`]: extents, 64-bit block numbers, `meta_bg`,
//! compression, inline data, and a journal that needs recovery. Only regular
//! files and directories are listed; symbolic links, devices, pipes and
//! sockets are skipped.
//!
//! Everything read from the disk is untrusted: the superblock is checked
//! against the device size, every block and inode number is range-checked,
//! and every directory entry is checked to stay inside its block and its
//! directory. Directory walks advance at least eight bytes per entry, so a
//! listing always ends. The reader allocates nothing.
//!
//! Mounting never writes. Changes are possible only between
//! [`Ext2FileSystem::begin_writes`] and [`Ext2FileSystem::end_writes`], which
//! follow `docs/architecture/storage-write-safety.md`: the superblock state
//! is set to "not clean" (and flushed) before the first change and back to
//! "clean" only after every change is flushed. Writes are refused on a
//! volume with a journal (ext3) and on read-only-compatible features this
//! driver does not keep up to date, such as group descriptor checksums.
//! [`Ext2FileSystem::allocate_blocks`] and
//! [`Ext2FileSystem::allocate_inode`] take the lowest free blocks or inode
//! from the bitmaps and keep the group and superblock free counts in step;
//! the matching `free_*` calls give them back.
//! [`Ext2FileSystem::create_file`] makes a new file, with the directory
//! entry as the commit point; [`Ext2FileSystem::replace_file`] and
//! [`Ext2FileSystem::delete_file`] commit with one small write to the entry
//! too, and free the old blocks only after that.
//! [`Ext2FileSystem::create_dir`] and [`Ext2FileSystem::delete_dir`] do the
//! same for empty folders, keeping the parent's link count from ever being
//! too low.

use super::block::BlockDevice;
use super::fs::{
    DirCursor, DirEntry, FileSystem, FsError, MAX_NAME_LEN, Node, NodeKind, split_path,
};

const SECTOR_SIZE: usize = 512;
const SUPERBLOCK_OFFSET: u64 = 1024;
const SUPERBLOCK_LEN: usize = 1024;
const MAGIC: u16 = 0xEF53;
const ROOT_INODE: u32 = 2;
const GROUP_DESCRIPTOR_SIZE: u64 = 32;
const DIRECT_BLOCKS: u64 = 12;
/// Bytes of an inode this reader looks at.
const INODE_READ_LEN: usize = 128;

const INCOMPAT_FILETYPE: u32 = 0x0002;
const INCOMPAT_FLEX_BG: u32 = 0x0200;
const INCOMPAT_SUPPORTED: u32 = INCOMPAT_FILETYPE | INCOMPAT_FLEX_BG;

/// A journal (ext3). Writes would bypass it, so they are refused.
const COMPAT_HAS_JOURNAL: u32 = 0x0004;
const RO_COMPAT_SPARSE_SUPER: u32 = 0x0001;
const RO_COMPAT_LARGE_FILE: u32 = 0x0002;
/// Read-only-compatible features this driver keeps correct when it writes.
/// Any other one (checksums, `huge_file`, `dir_nlink`, ...) refuses writes.
const RO_COMPAT_WRITABLE: u32 = RO_COMPAT_SPARSE_SUPER | RO_COMPAT_LARGE_FILE;
/// First inode that is not reserved, for revision 0 volumes.
const GOOD_OLD_FIRST_INODE: u32 = 11;

/// Superblock fields (byte offsets from the superblock start).
const SB_FREE_BLOCKS: u64 = 12;
const SB_FREE_INODES: u64 = 16;
const SB_STATE: u64 = 58;
/// `s_state` bits: unmounted cleanly, and errors detected.
const STATE_VALID: u16 = 0x0001;
const STATE_ERROR: u16 = 0x0002;

/// Group descriptor fields.
const GD_BLOCK_BITMAP: u64 = 0;
const GD_INODE_BITMAP: u64 = 4;
const GD_INODE_TABLE: u64 = 8;
const GD_FREE_BLOCKS: u64 = 12;
const GD_FREE_INODES: u64 = 14;
const GD_USED_DIRS: u64 = 16;

/// Bitmap bytes looked at per step: one sector's worth.
const BITMAP_CHUNK: usize = SECTOR_SIZE;

const INODE_FLAG_COMPRESSED: u32 = 0x0000_0200;
/// A hashed (htree) directory. This driver adds entries linearly, so it
/// clears the flag on any directory it changes; the linear entries stay
/// valid and `e2fsck -D` can rebuild the index.
const INODE_FLAG_INDEX: u32 = 0x0000_1000;
const INODE_FLAG_EXTENTS: u32 = 0x0008_0000;
const INODE_FLAG_INLINE_DATA: u32 = 0x1000_0000;
const INODE_FLAGS_UNSUPPORTED: u32 =
    INODE_FLAG_COMPRESSED | INODE_FLAG_EXTENTS | INODE_FLAG_INLINE_DATA;
/// Files that may not be changed or removed (`chattr +i`, `chattr +a`).
const INODE_FLAG_IMMUTABLE: u32 = 0x0000_0010;
const INODE_FLAG_APPEND_ONLY: u32 = 0x0000_0020;
/// Plain attribute flags a replaced file keeps: secure deletion, undelete,
/// synchronous updates, no dump and no access time.
const INODE_FLAGS_KEPT: u32 = 0x01 | 0x02 | 0x08 | 0x40 | 0x80;
/// Superblock: the resize inode's reserved descriptor blocks follow the
/// group descriptor table.
const COMPAT_RESIZE_INODE: u32 = 0x0010;
const SB_RESERVED_GDT_BLOCKS: u64 = 206;

const MODE_TYPE_MASK: u16 = 0xF000;
const MODE_DIRECTORY: u16 = 0x4000;
const MODE_REGULAR: u16 = 0x8000;
const MODE_PERMISSIONS: u16 = 0x0FFF;
/// Permissions of a new file: read and write for the owner, read for the
/// rest (`rw-r--r--`).
const NEW_FILE_PERMISSIONS: u16 = 0o644;
/// Directory entry type byte of a regular file.
const ENTRY_TYPE_FILE: u8 = 1;
/// Directory entry type byte of a directory.
const ENTRY_TYPE_DIR: u8 = 2;
/// Permissions of a new directory: everything for the owner, read and
/// enter for the rest (`rwxr-xr-x`).
const NEW_DIR_PERMISSIONS: u16 = 0o755;
/// Most links an inode may have. A directory has two plus one per
/// subdirectory, so this caps subdirectories, as Linux's ext2 does.
const MAX_LINKS: u16 = 32_000;

// Inode field offsets.
const INODE_SIZE: u64 = 4;
const INODE_LINKS: usize = 26;
const INODE_SECTORS: u64 = 28;
const INODE_FLAGS: u64 = 32;
const INODE_BLOCKS: u64 = 40;
const INODE_FILE_ACL: usize = 104;
const INODE_SIZE_HIGH: usize = 108;
/// Owner, group and the three times, which a replaced file keeps.
const INODE_KEPT_RANGES: [(usize, usize); 4] = [(2, 4), (8, 20), (24, 26), (120, 124)];

/// Bytes a directory entry for a name of `name_len` bytes takes.
const fn entry_len(name_len: usize) -> u64 {
    (8 + name_len).next_multiple_of(4) as u64
}

/// Where logical block `logical` of a file sits in the block map: the inode
/// slot (0 to 14), how many indirect blocks lie on the way (0 to 3), and
/// the entry used in each of them, top first. `None` past what the triple
/// indirect block covers.
fn block_path(per_block: u64, logical: u64) -> Option<(usize, usize, [u64; 3])> {
    if logical < DIRECT_BLOCKS {
        return Some((logical as usize, 0, [0; 3]));
    }
    let mut rest = logical - DIRECT_BLOCKS;
    // Data blocks covered by one entry of the top block at this level.
    let mut span = 1u64;
    for level in 0..3usize {
        let entries = span * per_block;
        if rest < entries {
            let mut indices = [0u64; 3];
            let mut step = span;
            for index in indices.iter_mut().take(level + 1) {
                *index = rest / step;
                rest %= step;
                step /= per_block;
            }
            return Some((DIRECT_BLOCKS as usize + level, level + 1, indices));
        }
        rest -= entries;
        span = entries;
    }
    None
}

/// Indirect blocks a file of `blocks` data blocks needs, or `None` when the
/// block map cannot hold that many.
fn indirect_blocks_for(per_block: u64, blocks: u64) -> Option<u64> {
    let mut rest = blocks.saturating_sub(DIRECT_BLOCKS);
    let mut total = 0;
    let mut span = 1u64;
    for level in 0..3 {
        if rest == 0 {
            break;
        }
        let entries = span * per_block;
        let take = rest.min(entries);
        // One level of indirect blocks per hop: each block at the lowest
        // level covers `per_block` data blocks, one level up `per_block`
        // times that, and so on to the single top block.
        let mut unit = per_block;
        for _ in 0..=level {
            total += take.div_ceil(unit);
            unit *= per_block;
        }
        rest -= take;
        span = entries;
    }
    (rest == 0).then_some(total)
}

fn le_u16(bytes: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes([bytes[offset], bytes[offset + 1]])
}

fn le_u32(bytes: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes([
        bytes[offset],
        bytes[offset + 1],
        bytes[offset + 2],
        bytes[offset + 3],
    ])
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum InodeKind {
    File,
    Directory,
    /// Symbolic link, device, pipe or socket.
    Other,
}

/// Which of a group's two bitmaps.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum Bitmap {
    Blocks,
    Inodes,
}

#[derive(Clone, Copy, Debug)]
struct Inode {
    kind: InodeKind,
    size: u64,
    flags: u32,
    blocks: [u32; 15],
}

/// Where a new directory entry goes.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum Slot {
    /// An unused entry (inode 0) at this byte offset of the device, large
    /// enough for the new one. Its record length stays as it is.
    Unused { at: u64 },
    /// In the spare room after the entry at `at`, whose name needs only
    /// `used` of its `record` bytes.
    Split { at: u64, used: u16, record: u16 },
    /// No room: the directory grows by one block.
    Append,
}

/// A directory entry header, checked to stay inside its block.
#[derive(Clone, Copy, Debug)]
struct RawEntry {
    /// Byte offset of the entry on the device.
    at: u64,
    number: u32,
    record: u64,
    /// 0 for an unused entry.
    name_len: usize,
}

/// A named entry found in a directory.
#[derive(Clone, Copy, Debug)]
struct EntryAt {
    at: u64,
    /// The entry just before it in the same block, if any.
    previous: Option<u64>,
    number: u32,
}

/// A regular file or empty directory about to lose a name, checked
/// before anything changes.
struct Doomed {
    number: u32,
    inode: Inode,
    raw: [u8; INODE_READ_LEN],
    /// Names left before this one goes; 1 when it is the last (always, for
    /// a directory).
    links: u16,
    /// Blocks in its map (data and indirect), when this is its last name.
    blocks: u64,
    /// A directory: its group's directory count drops when it goes.
    directory: bool,
}

/// What a new file of a given size needs.
#[derive(Clone, Copy, Debug)]
struct FilePlan {
    size: u64,
    data_blocks: u64,
    map_blocks: u64,
    /// `i_blocks`: 512-byte units.
    sectors: u64,
}

impl FilePlan {
    const fn blocks(&self) -> u64 {
        self.data_blocks + self.map_blocks
    }
}

/// Inode fields of a new file: `rw-r--r--`, owner root, times of 0.
const fn new_file_fields() -> [u8; INODE_READ_LEN] {
    let mut raw = [0u8; INODE_READ_LEN];
    let mode = NEW_FILE_PERMISSIONS.to_le_bytes();
    raw[0] = mode[0];
    raw[1] = mode[1];
    raw
}

/// The fields of `old` a replacement keeps: permissions, owner, times and
/// plain attribute flags. Everything else is zero.
fn kept_fields(old: &[u8; INODE_READ_LEN]) -> [u8; INODE_READ_LEN] {
    let mut raw = [0u8; INODE_READ_LEN];
    raw[0..2].copy_from_slice(&(le_u16(old, 0) & MODE_PERMISSIONS).to_le_bytes());
    for (start, end) in INODE_KEPT_RANGES {
        raw[start..end].copy_from_slice(&old[start..end]);
    }
    let flags = le_u32(old, INODE_FLAGS as usize) & INODE_FLAGS_KEPT;
    raw[INODE_FLAGS as usize..][..4].copy_from_slice(&flags.to_le_bytes());
    raw
}

/// Blocks handed out one at a time from batches of `allocate`, so no list
/// of every block is kept. `check_room` must already have found `left`
/// free blocks.
struct BlockPool {
    batch: [u32; 64],
    len: usize,
    next: usize,
    left: u64,
}

impl BlockPool {
    const fn new(count: u64) -> Self {
        Self {
            batch: [0; 64],
            len: 0,
            next: 0,
            left: count,
        }
    }

    fn take<D: BlockDevice>(&mut self, fs: &mut Ext2FileSystem<D>) -> Result<u32, FsError> {
        if self.next == self.len {
            if self.left == 0 {
                // More blocks were needed than were counted: a driver bug.
                // The caller's `guarded` stops further changes.
                return Err(FsError::Corrupt);
            }
            let count = self.left.min(self.batch.len() as u64) as usize;
            fs.allocate(Bitmap::Blocks, &mut self.batch[..count])?;
            self.len = count;
            self.next = 0;
            self.left -= count as u64;
        }
        let block = self.batch[self.next];
        self.next += 1;
        Ok(block)
    }

    /// Blocks counted but not handed out yet.
    const fn remaining(&self) -> u64 {
        self.left + (self.len - self.next) as u64
    }
}

/// A mounted ext2 volume.
pub struct Ext2FileSystem<D: BlockDevice> {
    device: D,
    block_size: u64,
    blocks_count: u64,
    first_data_block: u64,
    blocks_per_group: u64,
    groups: u64,
    inodes_count: u32,
    inodes_per_group: u32,
    inode_size: u64,
    first_inode: u32,
    compat: u32,
    ro_compat: u32,
    /// Whether directory entries carry a type byte after a one-byte length.
    typed_entries: bool,
    /// Whether regular files keep the upper 32 bits of their size.
    large_sizes: bool,
    sector: [u8; SECTOR_SIZE],
    sector_lba: Option<u64>,
    /// The cached sector holds changes not yet written to the device.
    sector_dirty: bool,
    /// Changes are allowed (between `begin_writes` and `end_writes`).
    writable: bool,
}

impl<D: BlockDevice> Ext2FileSystem<D> {
    /// Check the superblock and mount the volume. Reads only.
    pub fn mount(mut device: D) -> Result<Self, FsError> {
        if device.block_size_bytes() as usize != SECTOR_SIZE {
            return Err(FsError::Unsupported);
        }
        let device_bytes = device
            .block_count()
            .checked_mul(SECTOR_SIZE as u64)
            .ok_or(FsError::Corrupt)?;
        if device_bytes < SUPERBLOCK_OFFSET + SUPERBLOCK_LEN as u64 {
            return Err(FsError::NotThisFormat);
        }
        let mut sb = [0u8; SUPERBLOCK_LEN];
        device.read_blocks(
            SUPERBLOCK_OFFSET / SECTOR_SIZE as u64,
            (SUPERBLOCK_LEN / SECTOR_SIZE) as u32,
            &mut sb,
        )?;
        if le_u16(&sb, 56) != MAGIC {
            return Err(FsError::NotThisFormat);
        }

        let log_block_size = le_u32(&sb, 24);
        if log_block_size > 2 {
            return Err(FsError::Unsupported);
        }
        let block_size = 1024u64 << log_block_size;
        let rev_level = le_u32(&sb, 76);
        let (inode_size, incompat) = match rev_level {
            0 => (128u64, 0u32),
            1 => (u64::from(le_u16(&sb, 88)), le_u32(&sb, 96)),
            _ => return Err(FsError::Unsupported),
        };
        // Revision 0 has no feature fields; they read as zero there.
        let (first_inode, compat, ro_compat) = if rev_level == 0 {
            (GOOD_OLD_FIRST_INODE, 0, 0)
        } else {
            (le_u32(&sb, 84), le_u32(&sb, 92), le_u32(&sb, 100))
        };
        if incompat & !INCOMPAT_SUPPORTED != 0 {
            return Err(FsError::Unsupported);
        }
        if inode_size < INODE_READ_LEN as u64
            || !inode_size.is_power_of_two()
            || inode_size > block_size
        {
            return Err(FsError::Corrupt);
        }

        let inodes_count = le_u32(&sb, 0);
        let blocks_count = u64::from(le_u32(&sb, 4));
        let first_data_block = u64::from(le_u32(&sb, 20));
        let blocks_per_group = u64::from(le_u32(&sb, 32));
        let inodes_per_group = le_u32(&sb, 40);
        let bits_per_block = block_size * 8;
        if first_data_block != u64::from(block_size == 1024)
            || blocks_count <= first_data_block + 1
            || blocks_per_group == 0
            || blocks_per_group > bits_per_block
            || inodes_per_group == 0
            || u64::from(inodes_per_group) > bits_per_block
            || inodes_count < ROOT_INODE
        {
            return Err(FsError::Corrupt);
        }
        let volume_bytes = blocks_count
            .checked_mul(block_size)
            .ok_or(FsError::Corrupt)?;
        if volume_bytes > device_bytes {
            return Err(FsError::Corrupt);
        }
        let groups = (blocks_count - first_data_block).div_ceil(blocks_per_group);
        if u64::from(inodes_count) > groups * u64::from(inodes_per_group) {
            return Err(FsError::Corrupt);
        }
        // The group descriptor table follows the superblock's block.
        let table_end = (first_data_block + 1) * block_size + groups * GROUP_DESCRIPTOR_SIZE;
        if table_end > volume_bytes {
            return Err(FsError::Corrupt);
        }

        let mut fs = Self {
            device,
            block_size,
            blocks_count,
            first_data_block,
            blocks_per_group,
            groups,
            inodes_count,
            inodes_per_group,
            inode_size,
            first_inode,
            compat,
            ro_compat,
            typed_entries: incompat & INCOMPAT_FILETYPE != 0,
            large_sizes: rev_level >= 1,
            sector: [0; SECTOR_SIZE],
            sector_lba: None,
            sector_dirty: false,
            writable: false,
        };
        if fs.read_inode(ROOT_INODE)?.kind != InodeKind::Directory {
            return Err(FsError::Corrupt);
        }
        Ok(fs)
    }

    /// Block size of the volume in bytes.
    pub const fn block_size(&self) -> u64 {
        self.block_size
    }

    /// Give the device back.
    pub fn into_device(self) -> D {
        self.device
    }

    /// Make `lba` the cached sector, writing back a changed one first.
    fn load_sector(&mut self, lba: u64) -> Result<(), FsError> {
        if self.sector_lba == Some(lba) {
            return Ok(());
        }
        self.write_back()?;
        self.sector_lba = None;
        self.device.read_blocks(lba, 1, &mut self.sector)?;
        self.sector_lba = Some(lba);
        Ok(())
    }

    /// Copy `out.len()` bytes starting at byte `offset` of the device.
    fn read_bytes(&mut self, mut offset: u64, out: &mut [u8]) -> Result<(), FsError> {
        let mut done = 0;
        while done < out.len() {
            let lba = offset / SECTOR_SIZE as u64;
            self.load_sector(lba)?;
            let within = (offset % SECTOR_SIZE as u64) as usize;
            let count = (SECTOR_SIZE - within).min(out.len() - done);
            out[done..done + count].copy_from_slice(&self.sector[within..within + count]);
            done += count;
            offset += count as u64;
        }
        Ok(())
    }

    fn read_u16(&mut self, offset: u64) -> Result<u16, FsError> {
        let mut bytes = [0u8; 2];
        self.read_bytes(offset, &mut bytes)?;
        Ok(u16::from_le_bytes(bytes))
    }

    fn read_u32(&mut self, offset: u64) -> Result<u32, FsError> {
        let mut bytes = [0u8; 4];
        self.read_bytes(offset, &mut bytes)?;
        Ok(u32::from_le_bytes(bytes))
    }

    /// Change `data.len()` bytes at byte `offset` of the device in the
    /// sector cache. Changed sectors reach the device when the cache moves
    /// to another sector or at the next `sync`.
    fn write_bytes(&mut self, mut offset: u64, data: &[u8]) -> Result<(), FsError> {
        self.require_writable()?;
        let mut done = 0;
        while done < data.len() {
            let lba = offset / SECTOR_SIZE as u64;
            let within = (offset % SECTOR_SIZE as u64) as usize;
            let count = (SECTOR_SIZE - within).min(data.len() - done);
            if count == SECTOR_SIZE && self.sector_lba != Some(lba) {
                // The whole sector changes, so its old contents need not
                // be read.
                self.write_back()?;
                self.sector_lba = Some(lba);
            } else {
                self.load_sector(lba)?;
            }
            self.sector[within..within + count].copy_from_slice(&data[done..done + count]);
            self.sector_dirty = true;
            done += count;
            offset += count as u64;
        }
        Ok(())
    }

    /// Change `len` bytes from `offset` to zeros.
    fn zero_bytes(&mut self, mut offset: u64, mut len: u64) -> Result<(), FsError> {
        const ZEROS: [u8; SECTOR_SIZE] = [0; SECTOR_SIZE];
        while len > 0 {
            let count = (SECTOR_SIZE as u64 - offset % SECTOR_SIZE as u64).min(len);
            self.write_bytes(offset, &ZEROS[..count as usize])?;
            offset += count;
            len -= count;
        }
        Ok(())
    }

    fn write_u16(&mut self, offset: u64, value: u16) -> Result<(), FsError> {
        self.write_bytes(offset, &value.to_le_bytes())
    }

    fn write_u32(&mut self, offset: u64, value: u32) -> Result<(), FsError> {
        self.write_bytes(offset, &value.to_le_bytes())
    }

    /// Write the cached sector to the device if it changed.
    fn write_back(&mut self) -> Result<(), FsError> {
        if !self.sector_dirty {
            return Ok(());
        }
        let Some(lba) = self.sector_lba else {
            return Ok(());
        };
        self.device.write_blocks(lba, 1, &self.sector)?;
        self.sector_dirty = false;
        Ok(())
    }

    /// Write back the cached sector and flush the device.
    fn sync(&mut self) -> Result<(), FsError> {
        self.write_back()?;
        self.device.flush()?;
        Ok(())
    }

    /// Byte offset of a block that must lie inside the volume.
    fn block_offset(&self, block: u64) -> Result<u64, FsError> {
        if block < self.first_data_block || block >= self.blocks_count {
            return Err(FsError::Corrupt);
        }
        // `blocks_count * block_size` was checked at mount, so this fits.
        Ok(block * self.block_size)
    }

    /// Byte offset of inode `number`, checked to lie inside the volume.
    fn inode_offset(&mut self, number: u32) -> Result<u64, FsError> {
        if number == 0 || number > self.inodes_count {
            return Err(FsError::Corrupt);
        }
        let group = u64::from((number - 1) / self.inodes_per_group);
        let index = u64::from((number - 1) % self.inodes_per_group);
        let descriptor = self.descriptor_offset(group);
        let table = self.read_u32(descriptor + GD_INODE_TABLE)?;
        let table_start = self.block_offset(u64::from(table))?;
        let table_end = table_start + u64::from(self.inodes_per_group) * self.inode_size;
        if table_end > self.blocks_count * self.block_size {
            return Err(FsError::Corrupt);
        }
        Ok(table_start + index * self.inode_size)
    }

    fn read_inode(&mut self, number: u32) -> Result<Inode, FsError> {
        let at = self.inode_offset(number)?;
        let mut raw = [0u8; INODE_READ_LEN];
        self.read_bytes(at, &mut raw)?;

        let mode = le_u16(&raw, 0);
        let kind = match mode & MODE_TYPE_MASK {
            MODE_DIRECTORY => InodeKind::Directory,
            MODE_REGULAR => InodeKind::File,
            _ => InodeKind::Other,
        };
        let mut size = u64::from(le_u32(&raw, 4));
        if kind == InodeKind::File && self.large_sizes {
            size |= u64::from(le_u32(&raw, 108)) << 32;
        }
        let mut blocks = [0u32; 15];
        for (i, block) in blocks.iter_mut().enumerate() {
            *block = le_u32(&raw, 40 + i * 4);
        }
        Ok(Inode {
            kind,
            size,
            flags: le_u32(&raw, 32),
            blocks,
        })
    }

    /// Entry `index` of indirect block `block`.
    fn indirect(&mut self, block: u32, index: u64) -> Result<u32, FsError> {
        let start = self.block_offset(u64::from(block))?;
        let mut pointer = [0u8; 4];
        self.read_bytes(start + index * 4, &mut pointer)?;
        Ok(le_u32(&pointer, 0))
    }

    /// Physical block holding `logical` block of a file, or 0 for a hole.
    fn map_block(&mut self, inode: &Inode, logical: u64) -> Result<u32, FsError> {
        let per_block = self.block_size / 4;
        if logical < DIRECT_BLOCKS {
            return Ok(inode.blocks[logical as usize]);
        }
        let mut rest = logical - DIRECT_BLOCKS;
        // Levels of indirection, and the span of one entry at the top level.
        let mut span = 1u64;
        for level in 0..3usize {
            let entries = span * per_block;
            if rest < entries {
                let mut block = inode.blocks[12 + level];
                let mut step = span;
                for _ in 0..=level {
                    if block == 0 {
                        return Ok(0);
                    }
                    block = self.indirect(block, rest / step)?;
                    rest %= step;
                    step /= per_block.max(1);
                }
                return Ok(block);
            }
            rest -= entries;
            span = entries;
        }
        Err(FsError::Corrupt)
    }

    /// Copy file data, treating holes as zeros. `size` bounds the read.
    fn read_data(
        &mut self,
        inode: &Inode,
        offset: u64,
        buffer: &mut [u8],
    ) -> Result<usize, FsError> {
        if inode.flags & INODE_FLAGS_UNSUPPORTED != 0 {
            return Err(FsError::Unsupported);
        }
        if offset >= inode.size || buffer.is_empty() {
            return Ok(0);
        }
        let wanted = buffer
            .len()
            .min((inode.size - offset).min(usize::MAX as u64) as usize);
        let mut done = 0;
        while done < wanted {
            let position = offset + done as u64;
            let within = position % self.block_size;
            let count = ((self.block_size - within) as usize).min(wanted - done);
            let block = self.map_block(inode, position / self.block_size)?;
            let out = &mut buffer[done..done + count];
            if block == 0 {
                out.fill(0);
            } else {
                let start = self.block_offset(u64::from(block))?;
                self.read_bytes(start + within, out)?;
            }
            done += count;
        }
        Ok(done)
    }

    fn directory_inode(&mut self, dir: &Node) -> Result<Inode, FsError> {
        if dir.kind != NodeKind::Directory {
            return Err(FsError::NotADirectory);
        }
        let number = u32::try_from(dir.id).map_err(|_| FsError::Corrupt)?;
        let inode = self.read_inode(number)?;
        if inode.kind != InodeKind::Directory {
            return Err(FsError::NotADirectory);
        }
        Ok(inode)
    }

    /// Byte offset of group `group`'s descriptor. The table was checked at
    /// mount to cover every group.
    const fn descriptor_offset(&self, group: u64) -> u64 {
        (self.first_data_block + 1) * self.block_size + group * GROUP_DESCRIPTOR_SIZE
    }

    /// Whether changes are allowed (between `begin_writes` and
    /// `end_writes`).
    pub const fn is_writable(&self) -> bool {
        self.writable
    }

    /// Prepare the volume for changes.
    ///
    /// Refuses, without writing anything, a volume with a journal, a volume
    /// using a read-only-compatible feature this driver would not keep
    /// correct, a device that cannot flush, and a volume that was not
    /// unmounted cleanly or has recorded errors. Otherwise clears the
    /// superblock's "clean" state and flushes, so a crash from here on
    /// leaves a volume that `e2fsck` checks before it is trusted again.
    pub fn begin_writes(&mut self) -> Result<(), FsError> {
        if self.writable {
            return Ok(());
        }
        if self.compat & COMPAT_HAS_JOURNAL != 0 || self.ro_compat & !RO_COMPAT_WRITABLE != 0 {
            return Err(FsError::Unsupported);
        }
        if self.first_inode <= ROOT_INODE || self.first_inode > self.inodes_count {
            return Err(FsError::Corrupt);
        }
        // A flush with nothing pending changes nothing; it proves the device
        // can order writes before any is issued.
        self.device.flush()?;
        let state = self.read_u16(SUPERBLOCK_OFFSET + SB_STATE)?;
        if state & STATE_VALID == 0 || state & STATE_ERROR != 0 {
            return Err(FsError::NeedsCheck);
        }
        self.writable = true;
        let result = self
            .write_u16(SUPERBLOCK_OFFSET + SB_STATE, state & !STATE_VALID)
            .and_then(|()| self.sync());
        if result.is_err() {
            self.poison();
        }
        result
    }

    /// Write back every change, flush, set the superblock state to clean and
    /// flush again. Further changes need another `begin_writes`.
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

    fn mark_clean(&mut self) -> Result<(), FsError> {
        self.sync()?;
        let state = self.read_u16(SUPERBLOCK_OFFSET + SB_STATE)?;
        self.write_u16(SUPERBLOCK_OFFSET + SB_STATE, state | STATE_VALID)?;
        self.sync()
    }

    fn require_writable(&self) -> Result<(), FsError> {
        if self.writable {
            Ok(())
        } else {
            Err(FsError::ReadOnly)
        }
    }

    /// Stop all further changes after a failed write and drop the cached
    /// sector, which may hold changes that never reached the device.
    fn poison(&mut self) {
        self.writable = false;
        self.sector_dirty = false;
        self.sector_lba = None;
    }

    /// Run a change; any error stops further changes.
    fn guarded<T>(
        &mut self,
        change: impl FnOnce(&mut Self) -> Result<T, FsError>,
    ) -> Result<T, FsError> {
        self.require_writable()?;
        let result = change(self);
        if result.is_err() {
            self.poison();
        }
        result
    }

    /// Number of valid bits in group `group`'s bitmap of `kind`. The last
    /// block group can be short, and the inode count can end mid-group.
    fn group_bits(&self, kind: Bitmap, group: u64) -> u64 {
        match kind {
            Bitmap::Blocks => {
                let start = group * self.blocks_per_group;
                (self.blocks_count - self.first_data_block - start).min(self.blocks_per_group)
            }
            Bitmap::Inodes => {
                let start = group * u64::from(self.inodes_per_group);
                u64::from(self.inodes_count)
                    .saturating_sub(start)
                    .min(u64::from(self.inodes_per_group))
            }
        }
    }

    /// The block or inode number of bit `bit` of group `group`.
    fn item_number(&self, kind: Bitmap, group: u64, bit: u64) -> u32 {
        // Both fit: block numbers stay below `blocks_count` (a 32-bit field)
        // and inode numbers at or below `inodes_count`.
        match kind {
            Bitmap::Blocks => (self.first_data_block + group * self.blocks_per_group + bit) as u32,
            Bitmap::Inodes => (group * u64::from(self.inodes_per_group) + bit + 1) as u32,
        }
    }

    /// Whether bit `bit` of group `group` may be handed out. Reserved
    /// inodes (below `first_inode`) never are, whatever their bitmap says.
    fn allocatable(&self, kind: Bitmap, group: u64, bit: u64) -> bool {
        kind == Bitmap::Blocks || self.item_number(kind, group, bit) >= self.first_inode
    }

    /// Byte offset of group `group`'s bitmap of `kind`.
    fn bitmap_offset(&mut self, kind: Bitmap, group: u64) -> Result<u64, FsError> {
        let field = match kind {
            Bitmap::Blocks => GD_BLOCK_BITMAP,
            Bitmap::Inodes => GD_INODE_BITMAP,
        };
        let block = self.read_u32(self.descriptor_offset(group) + field)?;
        // At most `block_size * 8` bits per group (checked at mount), so the
        // bitmap fits in its block.
        self.block_offset(u64::from(block))
    }

    /// Byte offset of group `group`'s free count of `kind` (16 bits).
    const fn free_count_offset(&self, kind: Bitmap, group: u64) -> u64 {
        self.descriptor_offset(group)
            + match kind {
                Bitmap::Blocks => GD_FREE_BLOCKS,
                Bitmap::Inodes => GD_FREE_INODES,
            }
    }

    const fn total_free_offset(kind: Bitmap) -> u64 {
        SUPERBLOCK_OFFSET
            + match kind {
                Bitmap::Blocks => SB_FREE_BLOCKS,
                Bitmap::Inodes => SB_FREE_INODES,
            }
    }

    /// Count the free, allocatable bits of a group, stopping once `limit`
    /// are found. Bounded by the group's bit count.
    fn count_free(&mut self, kind: Bitmap, group: u64, limit: u64) -> Result<u64, FsError> {
        let bits = self.group_bits(kind, group);
        let bitmap = self.bitmap_offset(kind, group)?;
        let mut chunk = [0u8; BITMAP_CHUNK];
        let mut found = 0;
        let mut bit = 0;
        while bit < bits && found < limit {
            let chunk_bits = (bits - bit).min(BITMAP_CHUNK as u64 * 8);
            let bytes = chunk_bits.div_ceil(8) as usize;
            self.read_bytes(bitmap + bit / 8, &mut chunk[..bytes])?;
            for i in 0..chunk_bits {
                if found == limit {
                    break;
                }
                let free = chunk[(i / 8) as usize] & (1 << (i % 8)) == 0;
                if free && self.allocatable(kind, group, bit + i) {
                    found += 1;
                }
            }
            bit += chunk_bits;
        }
        Ok(found)
    }

    /// Check, writing nothing, that `need` items of `kind` are free and
    /// that every count involved agrees with the bitmaps.
    fn check_room(&mut self, kind: Bitmap, need: u64) -> Result<(), FsError> {
        self.require_writable()?;
        let mut found = 0;
        for group in 0..self.groups {
            let take = self.count_free(kind, group, need - found)?;
            if take > 0 {
                let count = self.read_u16(self.free_count_offset(kind, group))?;
                if u64::from(count) < take {
                    return Err(FsError::NeedsCheck);
                }
            }
            found += take;
            if found == need {
                break;
            }
        }
        if found < need {
            return Err(FsError::NoSpace);
        }
        let total = self.read_u32(Self::total_free_offset(kind))?;
        if u64::from(total) < need {
            return Err(FsError::NeedsCheck);
        }
        Ok(())
    }

    /// Mark the `out.len()` lowest free items of `kind` and lower the
    /// counts. `check_room` has already found them and checked the counts.
    fn allocate(&mut self, kind: Bitmap, out: &mut [u32]) -> Result<(), FsError> {
        let need = out.len() as u64;
        let mut done = 0usize;
        for group in 0..self.groups {
            if done == out.len() {
                break;
            }
            let bits = self.group_bits(kind, group);
            let bitmap = self.bitmap_offset(kind, group)?;
            let mut chunk = [0u8; BITMAP_CHUNK];
            let mut taken: u16 = 0;
            let mut bit = 0;
            while bit < bits && done < out.len() {
                let chunk_bits = (bits - bit).min(BITMAP_CHUNK as u64 * 8);
                let bytes = chunk_bits.div_ceil(8) as usize;
                self.read_bytes(bitmap + bit / 8, &mut chunk[..bytes])?;
                let mut changed = false;
                for i in 0..chunk_bits {
                    if done == out.len() {
                        break;
                    }
                    let mask = 1 << (i % 8);
                    let at = (i / 8) as usize;
                    if chunk[at] & mask == 0 && self.allocatable(kind, group, bit + i) {
                        chunk[at] |= mask;
                        out[done] = self.item_number(kind, group, bit + i);
                        done += 1;
                        taken += 1;
                        changed = true;
                    }
                }
                if changed {
                    self.write_bytes(bitmap + bit / 8, &chunk[..bytes])?;
                }
                bit += chunk_bits;
            }
            if taken > 0 {
                let at = self.free_count_offset(kind, group);
                let count = self.read_u16(at)?;
                self.write_u16(at, count - taken)?;
            }
        }
        let at = Self::total_free_offset(kind);
        let total = self.read_u32(at)?;
        self.write_u32(at, total - need as u32)?;
        Ok(())
    }

    /// Group and bit of block or inode `number`, which must be one this
    /// volume could hand out.
    fn locate(&self, kind: Bitmap, number: u32) -> Result<(u64, u64), FsError> {
        let index = match kind {
            Bitmap::Blocks => {
                let number = u64::from(number);
                if number < self.first_data_block || number >= self.blocks_count {
                    return Err(FsError::Corrupt);
                }
                (number - self.first_data_block, self.blocks_per_group)
            }
            Bitmap::Inodes => {
                if number < self.first_inode || number > self.inodes_count {
                    return Err(FsError::Corrupt);
                }
                (u64::from(number - 1), u64::from(self.inodes_per_group))
            }
        };
        Ok((index.0 / index.1, index.0 % index.1))
    }

    /// Whether `number` is marked in use.
    fn is_marked(&mut self, kind: Bitmap, number: u32) -> Result<bool, FsError> {
        let (group, bit) = self.locate(kind, number)?;
        let bitmap = self.bitmap_offset(kind, group)?;
        let mut byte = [0u8; 1];
        self.read_bytes(bitmap + bit / 8, &mut byte)?;
        Ok(byte[0] & (1 << (bit % 8)) != 0)
    }

    /// Clear `number`'s bit and raise the group and superblock free counts.
    /// A bit already clear, or a count that would pass the group's size,
    /// means damage.
    fn release(&mut self, kind: Bitmap, number: u32) -> Result<(), FsError> {
        let group = self.clear_bit(kind, number)?;
        self.add_free(kind, group, 1)?;
        self.add_total_free(kind, 1)
    }

    /// Clear `number`'s bit and return its group. The counts are left to
    /// the caller.
    fn clear_bit(&mut self, kind: Bitmap, number: u32) -> Result<u64, FsError> {
        let (group, bit) = self.locate(kind, number)?;
        let bitmap = self.bitmap_offset(kind, group)?;
        let mut byte = [0u8; 1];
        self.read_bytes(bitmap + bit / 8, &mut byte)?;
        let mask = 1 << (bit % 8);
        if byte[0] & mask == 0 {
            return Err(FsError::Corrupt);
        }
        byte[0] &= !mask;
        self.write_bytes(bitmap + bit / 8, &byte)?;
        Ok(group)
    }

    /// Raise group `group`'s free count of `kind` by `freed`.
    fn add_free(&mut self, kind: Bitmap, group: u64, freed: u64) -> Result<(), FsError> {
        let at = self.free_count_offset(kind, group);
        let count = u64::from(self.read_u16(at)?) + freed;
        if count > self.group_bits(kind, group) {
            return Err(FsError::NeedsCheck);
        }
        self.write_u16(at, count as u16)
    }

    /// Raise the superblock's free count of `kind` by `freed`.
    fn add_total_free(&mut self, kind: Bitmap, freed: u64) -> Result<(), FsError> {
        let at = Self::total_free_offset(kind);
        let total = u64::from(self.read_u32(at)?) + freed;
        let limit = match kind {
            Bitmap::Blocks => self.blocks_count,
            Bitmap::Inodes => u64::from(self.inodes_count),
        };
        if total > limit {
            return Err(FsError::NeedsCheck);
        }
        self.write_u32(at, total as u32)
    }

    /// Allocate `out.len()` free blocks, lowest first, and flush. The
    /// blocks' contents are left as they are.
    ///
    /// Nothing points at the new blocks until the caller commits them, so a
    /// crash in here only leaks blocks, which `e2fsck` gives back. When
    /// fewer are free, nothing is written.
    ///
    /// Every group's bitmap is checked against its free count first: a group
    /// whose bitmap shows more free blocks than its count records is
    /// damaged, and nothing changes.
    pub fn allocate_blocks(&mut self, out: &mut [u32]) -> Result<(), FsError> {
        if out.is_empty() {
            return self.require_writable();
        }
        self.check_room(Bitmap::Blocks, out.len() as u64)?;
        self.guarded(|fs| {
            fs.allocate(Bitmap::Blocks, out)?;
            fs.sync()
        })
    }

    /// Free `blocks` and flush.
    ///
    /// The caller must already have made the blocks unreachable (and flushed
    /// that), as the write-ordering rules require. Every block is checked to
    /// be inside the volume and in use before anything changes; a block
    /// listed twice is caught when its bit is found already clear, which
    /// stops further changes.
    pub fn free_blocks(&mut self, blocks: &[u32]) -> Result<(), FsError> {
        self.require_writable()?;
        for &block in blocks {
            if !self.is_marked(Bitmap::Blocks, block)? {
                return Err(FsError::Corrupt);
            }
        }
        self.guarded(|fs| {
            for &block in blocks {
                fs.release(Bitmap::Blocks, block)?;
            }
            fs.sync()
        })
    }

    /// Allocate the lowest free inode that is not reserved and flush. A
    /// directory also raises its group's directory count. The inode's
    /// contents are left as they are; the caller fills them in before
    /// anything points at it.
    pub fn allocate_inode(&mut self, directory: bool) -> Result<u32, FsError> {
        self.check_room(Bitmap::Inodes, 1)?;
        self.guarded(|fs| {
            let mut number = [0u32; 1];
            fs.allocate(Bitmap::Inodes, &mut number)?;
            if directory {
                fs.adjust_used_dirs(number[0], true)?;
            }
            fs.sync()?;
            Ok(number[0])
        })
    }

    /// Free inode `number` and flush. `directory` must say whether it was a
    /// directory, so the group's directory count stays right. As with
    /// blocks, nothing may point at the inode any more.
    pub fn free_inode(&mut self, number: u32, directory: bool) -> Result<(), FsError> {
        self.require_writable()?;
        if !self.is_marked(Bitmap::Inodes, number)? {
            return Err(FsError::Corrupt);
        }
        self.guarded(|fs| {
            fs.release(Bitmap::Inodes, number)?;
            if directory {
                fs.adjust_used_dirs(number, false)?;
            }
            fs.sync()
        })
    }

    /// Create a new regular file at `path` holding `data`.
    ///
    /// The name may be any bytes but `/` and NUL, up to 255 of them; names
    /// are case-sensitive, as on Linux. The file gets mode `rw-r--r--`,
    /// owner root, and times of 0, because the kernel has no clock yet.
    ///
    /// Every check happens before the first write: the parent exists and is
    /// a directory this driver can change, the name is free, and there are
    /// enough free blocks (data, block map, and a new directory block if
    /// needed) and a free inode. Then, following the write-safety design:
    /// the blocks are marked and filled (data zero-padded to the block end,
    /// indirect blocks zeroed before use), flushed; the inode is written in
    /// full, flushed; and the directory entry is the commit point, flushed.
    /// The commit is one small write inside one sector: the entry's inode
    /// number, or the shortened record length of the entry whose spare room
    /// it uses. A crash leaves the file either absent or complete; the only
    /// other damage is leaked blocks, a written inode no entry names, or an
    /// empty extra directory block, all of which `e2fsck` repairs. A hashed
    /// directory loses its index flag (flushed before the entry is written),
    /// since entries are added linearly.
    ///
    /// Files of 2 GiB or more need the `large_file` feature; files too big
    /// for the block map, or for the 32-bit sector count without
    /// `huge_file`, are `Unsupported`.
    pub fn create_file(&mut self, path: &[u8], data: &[u8]) -> Result<(), FsError> {
        self.require_writable()?;
        let (parent, name) = split_path(path)?;
        if name.contains(&0) {
            return Err(FsError::InvalidPath);
        }
        let dir_node = self.lookup(parent)?;
        let dir = self.directory_inode(&dir_node)?;
        let dir_number = u32::try_from(dir_node.id).map_err(|_| FsError::Corrupt)?;

        let plan = self.plan_file(data.len() as u64)?;

        let slot = self.find_slot(&dir, name)?;
        let dir_blocks = if slot == Slot::Append {
            if dir.size + self.block_size > u64::from(u32::MAX) {
                return Err(FsError::NoSpace);
            }
            1 + self.missing_indirect(&dir.blocks, dir.size / self.block_size)?
        } else {
            0
        };
        let blocks = plan.blocks() + dir_blocks;
        if blocks > 0 {
            self.check_room(Bitmap::Blocks, blocks)?;
        }
        self.check_room(Bitmap::Inodes, 1)?;

        self.guarded(|fs| {
            let mut pool = BlockPool::new(blocks);
            let number = fs.build_file(data, &plan, &mut pool, &new_file_fields())?;
            fs.add_entry(
                dir_number,
                &dir,
                slot,
                name,
                number,
                ENTRY_TYPE_FILE,
                &mut pool,
                dir_blocks,
            )?;
            if pool.remaining() != 0 {
                return Err(FsError::Corrupt);
            }
            Ok(())
        })
    }

    /// Replace the contents of the regular file at `path` with `data`.
    ///
    /// The new contents go into a new inode with new blocks, built exactly
    /// as [`Self::create_file`] builds one (flushed twice), keeping the old
    /// file's permissions, owner, times and plain attribute flags. The
    /// commit point is one 4-byte write: the directory entry's inode number
    /// (flushed). Only then does the old inode lose this name: if it has
    /// other hard links its link count drops by one, otherwise it is erased
    /// (flushed) and its blocks and inode are freed (flushed). A crash
    /// leaves the file with its complete old or complete new contents; the
    /// only other damage is leaked blocks or an inode no entry names, which
    /// `e2fsck` repairs. As with a new file, the file's number (its
    /// [`Node`] id) changes.
    ///
    /// Every check happens before the first write, including room for the
    /// whole new file next to the old one and a full walk of the old
    /// file's block map (see [`Self::delete_file`]). The file must not be
    /// immutable or append-only, or have an extended attribute block.
    pub fn replace_file(&mut self, path: &[u8], data: &[u8]) -> Result<(), FsError> {
        self.require_writable()?;
        let (entry, doomed) = self.find_file(path)?;
        let plan = self.plan_file(data.len() as u64)?;
        if plan.blocks() > 0 {
            self.check_room(Bitmap::Blocks, plan.blocks())?;
        }
        self.check_room(Bitmap::Inodes, 1)?;
        let kept = kept_fields(&doomed.raw);

        self.guarded(|fs| {
            let mut pool = BlockPool::new(plan.blocks());
            let number = fs.build_file(data, &plan, &mut pool, &kept)?;
            if pool.remaining() != 0 {
                return Err(FsError::Corrupt);
            }
            // Commit: the entry names the new inode.
            fs.write_u32(entry.at, number)?;
            fs.sync()?;
            fs.drop_link(&doomed)
        })
    }

    /// Delete the regular file at `path`.
    ///
    /// The commit point is one small write to the directory: the entry
    /// before it in the same block takes over its room (a 2-byte record
    /// length), or, for the first entry of a block, its inode number
    /// becomes 0 (flushed). The removed name is then wiped from the block.
    /// If the file has other hard links, its link count drops by one and
    /// nothing else changes. Otherwise its inode is erased (flushed), and
    /// only then are its blocks and inode freed (flushed). A crash leaves
    /// the file whole or gone; the only other damage is leaked blocks or a
    /// leaked inode, which `e2fsck` gives back. The file's data blocks are
    /// freed, not overwritten.
    ///
    /// Before anything is written, the whole block map is walked: every
    /// block must be inside the volume, marked in use, not part of the
    /// superblock, group descriptors or its group's bitmaps and inode table
    /// (the same check Linux's ext2 makes), and the count must match the
    /// inode's own. A damaged file is refused unchanged. Directories are
    /// refused with `NotAFile`; symbolic links and other special files,
    /// immutable or append-only files, and files with an extended attribute
    /// block with `Unsupported`.
    pub fn delete_file(&mut self, path: &[u8]) -> Result<(), FsError> {
        self.require_writable()?;
        let (entry, doomed) = self.find_file(path)?;
        self.guarded(|fs| {
            fs.remove_entry(entry)?;
            fs.drop_link(&doomed)
        })
    }

    /// Create a new, empty directory at `path`.
    ///
    /// Names follow the same rules as [`Self::create_file`]. The directory
    /// gets mode `rwxr-xr-x`, owner root, times of 0, and one block holding
    /// its `.` and `..` entries.
    ///
    /// Every check happens before the first write, as for a file. Then:
    /// the new block is marked and written (zeroed past the two entries)
    /// and the inode allocated, raising its group's directory count,
    /// flushed; the inode is written in full and the parent's link count
    /// rises by one for the new `..`, flushed; and the directory entry is
    /// the commit point, flushed. A crash leaves the directory absent or
    /// complete and empty; the only other damage is a leaked block or
    /// inode, a directory count or parent link count one too high, or an
    /// empty extra block in the parent, all of which `e2fsck` repairs. A
    /// parent already holding 31,998 directories (the ext2 link limit) is
    /// full: `NoSpace`.
    pub fn create_dir(&mut self, path: &[u8]) -> Result<(), FsError> {
        self.require_writable()?;
        let (parent, name) = split_path(path)?;
        if name.contains(&0) {
            return Err(FsError::InvalidPath);
        }
        let dir_node = self.lookup(parent)?;
        let dir = self.directory_inode(&dir_node)?;
        let dir_number = u32::try_from(dir_node.id).map_err(|_| FsError::Corrupt)?;
        let dir_at = self.inode_offset(dir_number)?;
        let parent_links = self.read_u16(dir_at + INODE_LINKS as u64)?;
        if parent_links < 2 {
            return Err(FsError::Corrupt);
        }
        if parent_links >= MAX_LINKS {
            return Err(FsError::NoSpace);
        }

        let slot = self.find_slot(&dir, name)?;
        let dir_blocks = if slot == Slot::Append {
            if dir.size + self.block_size > u64::from(u32::MAX) {
                return Err(FsError::NoSpace);
            }
            1 + self.missing_indirect(&dir.blocks, dir.size / self.block_size)?
        } else {
            0
        };
        let blocks = 1 + dir_blocks;
        self.check_room(Bitmap::Blocks, blocks)?;
        self.check_room(Bitmap::Inodes, 1)?;

        self.guarded(|fs| {
            let mut pool = BlockPool::new(blocks);
            let mut number = [0u32; 1];
            fs.allocate(Bitmap::Inodes, &mut number)?;
            let number = number[0];
            fs.adjust_used_dirs(number, true)?;
            let block = pool.take(fs)?;
            let bs = fs.block_size;
            let start = fs.block_offset(u64::from(block))?;
            fs.write_entry(start, number, 12, b".", ENTRY_TYPE_DIR)?;
            // `bs` is at most 4096, so the rest fits a record length.
            fs.write_entry(
                start + 12,
                dir_number,
                (bs - 12) as u16,
                b"..",
                ENTRY_TYPE_DIR,
            )?;
            fs.zero_bytes(start + 24, bs - 24)?;
            // The block, bitmaps and counts are durable before the inode
            // points at them.
            fs.sync()?;
            let mut pointers = [0u32; 15];
            pointers[0] = block;
            let mode = MODE_DIRECTORY | NEW_DIR_PERMISSIONS;
            let sectors = bs / SECTOR_SIZE as u64;
            fs.write_new_inode(
                number,
                &[0; INODE_READ_LEN],
                mode,
                2,
                bs,
                sectors,
                &pointers,
            )?;
            // The parent's link for the new `..` comes before the entry: a
            // crash leaves its count one too high, never too low.
            fs.write_u16(dir_at + INODE_LINKS as u64, parent_links + 1)?;
            fs.sync()?;
            fs.add_entry(
                dir_number,
                &dir,
                slot,
                name,
                number,
                ENTRY_TYPE_DIR,
                &mut pool,
                dir_blocks,
            )?;
            if pool.remaining() != 0 {
                return Err(FsError::Corrupt);
            }
            Ok(())
        })
    }

    /// Delete the empty directory at `path`.
    ///
    /// Uses the same ordering as [`Self::delete_file`]: removing the entry
    /// from the parent is the commit point (flushed), and the name is
    /// wiped. Then the parent's link count drops by one for the lost `..`,
    /// the directory's inode is erased (flushed), and its blocks and inode
    /// are freed and its group's directory count lowered (flushed). A crash
    /// leaves the directory there or gone; the only other damage is a
    /// leaked block or inode, or a parent link count or directory count one
    /// too high, which `e2fsck` repairs.
    ///
    /// Before anything is written, the directory is checked: every entry
    /// but `.` (naming itself) and `..` (naming the parent) must be unused,
    /// or it is refused with `NotEmpty`; it must have exactly two links;
    /// and its whole block map is walked as for a file. Files are refused
    /// with `NotADirectory`; immutable or append-only directories, and
    /// directories with an extended attribute block, with `Unsupported`.
    pub fn delete_dir(&mut self, path: &[u8]) -> Result<(), FsError> {
        self.require_writable()?;
        let (parent, name) = split_path(path)?;
        if name.contains(&0) {
            return Err(FsError::InvalidPath);
        }
        let dir_node = self.lookup(parent)?;
        let dir = self.directory_inode(&dir_node)?;
        let dir_number = u32::try_from(dir_node.id).map_err(|_| FsError::Corrupt)?;
        let entry = self.find_entry(&dir, name)?.ok_or(FsError::NotFound)?;
        let doomed = self.doomed_dir(entry.number, dir_number)?;
        let dir_at = self.inode_offset(dir_number)?;
        let parent_links = self.read_u16(dir_at + INODE_LINKS as u64)?;
        // The parent keeps its own two links after losing this `..`.
        if parent_links < 3 {
            return Err(FsError::Corrupt);
        }
        self.guarded(|fs| {
            fs.remove_entry(entry)?;
            // After the commit: a crash leaves the count one too high,
            // never too low.
            fs.write_u16(dir_at + INODE_LINKS as u64, parent_links - 1)?;
            fs.drop_link(&doomed)
        })
    }

    /// Sizes and block counts for a new file of `size` bytes. Files of
    /// 2 GiB or more need `large_file`; files too big for the block map or
    /// the 32-bit sector count are `Unsupported`.
    fn plan_file(&self, size: u64) -> Result<FilePlan, FsError> {
        if size > i32::MAX as u64 && self.ro_compat & RO_COMPAT_LARGE_FILE == 0 {
            return Err(FsError::Unsupported);
        }
        let per_block = self.block_size / 4;
        let sectors_per_block = self.block_size / SECTOR_SIZE as u64;
        let data_blocks = size.div_ceil(self.block_size);
        let map_blocks = indirect_blocks_for(per_block, data_blocks).ok_or(FsError::Unsupported)?;
        let sectors = (data_blocks + map_blocks) * sectors_per_block;
        if sectors > u64::from(u32::MAX) {
            return Err(FsError::Unsupported);
        }
        Ok(FilePlan {
            size,
            data_blocks,
            map_blocks,
            sectors,
        })
    }

    /// Write `data` into new blocks from `pool` (zero-padded to the block
    /// end, indirect blocks zeroed first), allocate an inode, flush, write
    /// the inode in full from `fields`, and flush. Nothing names the inode
    /// yet. Returns its number.
    fn build_file(
        &mut self,
        data: &[u8],
        plan: &FilePlan,
        pool: &mut BlockPool,
        fields: &[u8; INODE_READ_LEN],
    ) -> Result<u32, FsError> {
        let mut pointers = [0u32; 15];
        let bs = self.block_size;
        for logical in 0..plan.data_blocks {
            let block = self.attach_new(&mut pointers, logical, pool)?;
            let start = (logical * bs) as usize;
            let chunk = &data[start..data.len().min(start + bs as usize)];
            let at = self.block_offset(u64::from(block))?;
            self.write_bytes(at, chunk)?;
            self.zero_bytes(at + chunk.len() as u64, bs - chunk.len() as u64)?;
        }
        let mut number = [0u32; 1];
        self.allocate(Bitmap::Inodes, &mut number)?;
        let number = number[0];
        // The data, block map and bitmaps are durable before the inode
        // points at them.
        self.sync()?;
        self.write_file_inode(number, plan, &pointers, fields)?;
        // The inode is complete before an entry names it.
        self.sync()?;
        Ok(number)
    }

    /// Refuse a directory this driver cannot walk or change.
    fn check_dir(&self, dir: &Inode) -> Result<(), FsError> {
        if dir.flags & INODE_FLAGS_UNSUPPORTED != 0 {
            return Err(FsError::Unsupported);
        }
        if !dir.size.is_multiple_of(self.block_size) {
            return Err(FsError::Corrupt);
        }
        Ok(())
    }

    /// The entry header at byte `position` of directory `dir`, checked to
    /// stay inside its block, with a sane name length if it is in use.
    fn dir_entry(&mut self, dir: &Inode, position: u64) -> Result<RawEntry, FsError> {
        let block = self.map_block(dir, position / self.block_size)?;
        if block == 0 {
            return Err(FsError::Corrupt);
        }
        let at = self.block_offset(u64::from(block))? + position % self.block_size;
        let mut header = [0u8; 8];
        self.read_bytes(at, &mut header)?;
        let number = le_u32(&header, 0);
        let record = u64::from(le_u16(&header, 4));
        if record < 8
            || !record.is_multiple_of(4)
            || position % self.block_size + record > self.block_size
        {
            return Err(FsError::Corrupt);
        }
        let mut name_len = 0;
        if number != 0 {
            name_len = if self.typed_entries {
                usize::from(header[6])
            } else {
                usize::from(le_u16(&header, 6))
            };
            if name_len == 0 || name_len > MAX_NAME_LEN || entry_len(name_len) > record {
                return Err(FsError::Corrupt);
            }
        }
        Ok(RawEntry {
            at,
            number,
            record,
            name_len,
        })
    }

    /// Whether the in-use entry `entry` holds `name`.
    fn entry_named(&mut self, entry: &RawEntry, name: &[u8]) -> Result<bool, FsError> {
        if entry.number == 0 || entry.name_len != name.len() {
            return Ok(false);
        }
        let mut stored = [0u8; MAX_NAME_LEN];
        let stored = &mut stored[..entry.name_len];
        self.read_bytes(entry.at + 8, stored)?;
        Ok(stored == name)
    }

    /// Check that `name` is not in `dir` and find room for an entry holding
    /// it, first fit. Reads only.
    fn find_slot(&mut self, dir: &Inode, name: &[u8]) -> Result<Slot, FsError> {
        self.check_dir(dir)?;
        let need = entry_len(name.len());
        let mut slot = None;
        let mut position = 0;
        while position < dir.size {
            let entry = self.dir_entry(dir, position)?;
            if entry.number == 0 {
                if slot.is_none() && entry.record >= need {
                    slot = Some(Slot::Unused { at: entry.at });
                }
            } else {
                if self.entry_named(&entry, name)? {
                    return Err(FsError::AlreadyExists);
                }
                let used = entry_len(entry.name_len);
                if slot.is_none() && entry.record - used >= need {
                    slot = Some(Slot::Split {
                        at: entry.at,
                        used: used as u16,
                        record: entry.record as u16,
                    });
                }
            }
            position += entry.record;
        }
        Ok(slot.unwrap_or(Slot::Append))
    }

    /// The in-use entry for `name` in `dir`, if any. Reads only.
    fn find_entry(&mut self, dir: &Inode, name: &[u8]) -> Result<Option<EntryAt>, FsError> {
        self.check_dir(dir)?;
        let mut position = 0;
        let mut previous = None;
        while position < dir.size {
            if position.is_multiple_of(self.block_size) {
                previous = None;
            }
            let entry = self.dir_entry(dir, position)?;
            if self.entry_named(&entry, name)? {
                return Ok(Some(EntryAt {
                    at: entry.at,
                    previous,
                    number: entry.number,
                }));
            }
            previous = Some(entry.at);
            position += entry.record;
        }
        Ok(None)
    }

    /// The entry and regular file at `path`, checked for removal. Reads
    /// only.
    fn find_file(&mut self, path: &[u8]) -> Result<(EntryAt, Doomed), FsError> {
        let (parent, name) = split_path(path)?;
        if name.contains(&0) {
            return Err(FsError::InvalidPath);
        }
        let dir_node = self.lookup(parent)?;
        let dir = self.directory_inode(&dir_node)?;
        let entry = self.find_entry(&dir, name)?.ok_or(FsError::NotFound)?;
        let doomed = self.doomed_file(entry.number)?;
        Ok((entry, doomed))
    }

    /// Check that inode `number` is a regular file this driver can take a
    /// name from, and, if this is its last name, that its whole block map
    /// can be freed. Reads only.
    fn doomed_file(&mut self, number: u32) -> Result<Doomed, FsError> {
        let inode = self.read_inode(number)?;
        match inode.kind {
            InodeKind::File => {}
            InodeKind::Directory => return Err(FsError::NotAFile),
            InodeKind::Other => return Err(FsError::Unsupported),
        }
        let blocked = INODE_FLAGS_UNSUPPORTED | INODE_FLAG_IMMUTABLE | INODE_FLAG_APPEND_ONLY;
        if inode.flags & blocked != 0 {
            return Err(FsError::Unsupported);
        }
        let mut raw = [0u8; INODE_READ_LEN];
        let at = self.inode_offset(number)?;
        self.read_bytes(at, &mut raw)?;
        if le_u32(&raw, INODE_FILE_ACL) != 0 {
            return Err(FsError::Unsupported);
        }
        // Reserved inodes and inodes not in use are refused here too.
        if !self.is_marked(Bitmap::Inodes, number)? {
            return Err(FsError::Corrupt);
        }
        let links = le_u16(&raw, INODE_LINKS);
        if links == 0 {
            return Err(FsError::Corrupt);
        }
        let blocks = if links == 1 {
            self.owned_blocks(&inode, &raw)?
        } else {
            0
        };
        Ok(Doomed {
            number,
            inode,
            raw,
            links,
            blocks,
            directory: false,
        })
    }

    /// Check that inode `number`, named in directory `parent`, is an empty
    /// directory this driver can remove, and that its whole block map can
    /// be freed. Reads only.
    fn doomed_dir(&mut self, number: u32, parent: u32) -> Result<Doomed, FsError> {
        let inode = self.read_inode(number)?;
        if inode.kind != InodeKind::Directory {
            return Err(FsError::NotADirectory);
        }
        // Only `.` and `..` may name the root.
        if number == ROOT_INODE {
            return Err(FsError::Corrupt);
        }
        self.check_dir(&inode)?;
        if inode.flags & (INODE_FLAG_IMMUTABLE | INODE_FLAG_APPEND_ONLY) != 0 {
            return Err(FsError::Unsupported);
        }
        let mut raw = [0u8; INODE_READ_LEN];
        let at = self.inode_offset(number)?;
        self.read_bytes(at, &mut raw)?;
        if le_u32(&raw, INODE_FILE_ACL) != 0 {
            return Err(FsError::Unsupported);
        }
        if !self.is_marked(Bitmap::Inodes, number)? {
            return Err(FsError::Corrupt);
        }
        // Empty: only `.` and `..` in use, each naming the right directory.
        let (mut dot, mut dot_dot) = (false, false);
        let mut position = 0;
        while position < inode.size {
            let entry = self.dir_entry(&inode, position)?;
            position += entry.record;
            if entry.number == 0 {
                continue;
            }
            if !dot && self.entry_named(&entry, b".")? {
                if entry.number != number {
                    return Err(FsError::Corrupt);
                }
                dot = true;
            } else if !dot_dot && self.entry_named(&entry, b"..")? {
                if entry.number != parent {
                    return Err(FsError::Corrupt);
                }
                dot_dot = true;
            } else {
                return Err(FsError::NotEmpty);
            }
        }
        // Its two links are its entry in the parent and its own `.`.
        if !dot || !dot_dot || le_u16(&raw, INODE_LINKS) != 2 {
            return Err(FsError::Corrupt);
        }
        let blocks = self.owned_blocks(&inode, &raw)?;
        Ok(Doomed {
            number,
            inode,
            raw,
            links: 1,
            blocks,
            directory: true,
        })
    }

    /// Check that every block in the map of `inode` (whose first fields are
    /// `raw`) is in use and outside the system zone, and that there are as
    /// many as its sector count says. Returns that count. Reads only.
    fn owned_blocks(&mut self, inode: &Inode, raw: &[u8; INODE_READ_LEN]) -> Result<u64, FsError> {
        let sectors_per_block = self.block_size / SECTOR_SIZE as u64;
        let sectors = u64::from(le_u32(raw, INODE_SECTORS as usize));
        if !sectors.is_multiple_of(sectors_per_block) {
            return Err(FsError::Corrupt);
        }
        let blocks = sectors / sectors_per_block;
        let walked = self.walk_map(&inode.blocks, blocks, &mut |fs, block| {
            if !fs.is_marked(Bitmap::Blocks, block)? || fs.in_system_zone(block)? {
                return Err(FsError::Corrupt);
            }
            Ok(())
        })?;
        if walked != blocks {
            return Err(FsError::Corrupt);
        }
        Ok(blocks)
    }

    /// Call `visit` on every block of the map `pointers` (data and
    /// indirect blocks), each indirect block before the ones it lists, and
    /// return how many there were. More than `limit` is `Corrupt`, which
    /// bounds the walk.
    fn walk_map(
        &mut self,
        pointers: &[u32; 15],
        limit: u64,
        visit: &mut dyn FnMut(&mut Self, u32) -> Result<(), FsError>,
    ) -> Result<u64, FsError> {
        let mut count = 0;
        for (slot, &block) in pointers.iter().enumerate() {
            if block != 0 {
                let depth = slot.saturating_sub(DIRECT_BLOCKS as usize - 1);
                self.walk_tree(block, depth, limit, &mut count, visit)?;
            }
        }
        Ok(count)
    }

    /// Visit `block` and, `depth` levels down, every block it lists.
    fn walk_tree(
        &mut self,
        block: u32,
        depth: usize,
        limit: u64,
        count: &mut u64,
        visit: &mut dyn FnMut(&mut Self, u32) -> Result<(), FsError>,
    ) -> Result<(), FsError> {
        *count += 1;
        if *count > limit {
            return Err(FsError::Corrupt);
        }
        visit(self, block)?;
        if depth == 0 {
            return Ok(());
        }
        // A sector of pointers at a time, so visits that write elsewhere
        // do not reload this block for every entry.
        let start = self.block_offset(u64::from(block))?;
        let mut chunk = [0u8; SECTOR_SIZE];
        for part in 0..self.block_size / SECTOR_SIZE as u64 {
            self.read_bytes(start + part * SECTOR_SIZE as u64, &mut chunk)?;
            for pointer in chunk.as_chunks::<4>().0 {
                let child = u32::from_le_bytes(*pointer);
                if child != 0 {
                    self.walk_tree(child, depth - 1, limit, count, visit)?;
                }
            }
        }
        Ok(())
    }

    /// Whether `block` holds the superblock, the group descriptor table or
    /// its reserved growth blocks, or its own group's bitmaps or inode
    /// table: blocks no file may own.
    fn in_system_zone(&mut self, block: u32) -> Result<bool, FsError> {
        let block = u64::from(block);
        let mut table_end = self.first_data_block
            + 1
            + (self.groups * GROUP_DESCRIPTOR_SIZE).div_ceil(self.block_size);
        if self.compat & COMPAT_RESIZE_INODE != 0 {
            table_end += u64::from(self.read_u16(SUPERBLOCK_OFFSET + SB_RESERVED_GDT_BLOCKS)?);
        }
        if block < table_end {
            return Ok(true);
        }
        let (group, _) = self.locate(Bitmap::Blocks, block as u32)?;
        let descriptor = self.descriptor_offset(group);
        let block_bitmap = u64::from(self.read_u32(descriptor + GD_BLOCK_BITMAP)?);
        let inode_bitmap = u64::from(self.read_u32(descriptor + GD_INODE_BITMAP)?);
        let table = u64::from(self.read_u32(descriptor + GD_INODE_TABLE)?);
        let table_blocks =
            (u64::from(self.inodes_per_group) * self.inode_size).div_ceil(self.block_size);
        Ok(block == block_bitmap
            || block == inode_bitmap
            || (table..table + table_blocks).contains(&block))
    }

    /// Remove `entry` from its directory: the commit point of a deletion,
    /// one write inside one sector, flushed. The removed bytes are then
    /// wiped (they are spare room by now), unflushed.
    fn remove_entry(&mut self, entry: EntryAt) -> Result<(), FsError> {
        let record = u64::from(self.read_u16(entry.at + 4)?);
        match entry.previous {
            Some(previous) => {
                let previous_record = u64::from(self.read_u16(previous + 4)?);
                if previous + previous_record != entry.at {
                    return Err(FsError::Corrupt);
                }
                // Both lie in one block of at most 4 KiB.
                self.write_u16(previous + 4, (previous_record + record) as u16)?;
                self.sync()?;
                self.zero_bytes(entry.at, record)
            }
            None => {
                self.write_u32(entry.at, 0)?;
                self.sync()?;
                // Keep the record length; clear the name length, type and
                // name.
                self.zero_bytes(entry.at + 6, record - 6)
            }
        }
    }

    /// Take one name away from `doomed`, whose entry is already gone. The
    /// last name erases the inode (flushed) and then frees its blocks and
    /// the inode itself, lowering the directory count for a directory
    /// (flushed).
    fn drop_link(&mut self, doomed: &Doomed) -> Result<(), FsError> {
        let at = self.inode_offset(doomed.number)?;
        if doomed.links > 1 {
            self.write_u16(at + INODE_LINKS as u64, doomed.links - 1)?;
            return self.sync();
        }
        // Nothing points at the blocks once the inode is erased; its block
        // map is still in hand, and the indirect blocks keep their contents.
        self.zero_bytes(at, self.inode_size)?;
        self.sync()?;
        // Group counts change once per run of blocks in one group.
        let mut run: Option<(u64, u64)> = None;
        let freed = self.walk_map(&doomed.inode.blocks, doomed.blocks, &mut |fs, block| {
            let group = fs.clear_bit(Bitmap::Blocks, block)?;
            run = match run {
                Some((current, count)) if current == group => Some((group, count + 1)),
                Some((current, count)) => {
                    fs.add_free(Bitmap::Blocks, current, count)?;
                    Some((group, 1))
                }
                None => Some((group, 1)),
            };
            Ok(())
        })?;
        if let Some((group, count)) = run {
            self.add_free(Bitmap::Blocks, group, count)?;
        }
        if freed != doomed.blocks {
            return Err(FsError::Corrupt);
        }
        if freed > 0 {
            self.add_total_free(Bitmap::Blocks, freed)?;
        }
        self.release(Bitmap::Inodes, doomed.number)?;
        if doomed.directory {
            self.adjust_used_dirs(doomed.number, false)?;
        }
        self.sync()
    }

    /// How many indirect blocks must be added before logical block
    /// `logical` can be mapped. That block must not be mapped yet. Reads
    /// only.
    fn missing_indirect(&mut self, blocks: &[u32; 15], logical: u64) -> Result<u64, FsError> {
        let (slot, hops, indices) =
            block_path(self.block_size / 4, logical).ok_or(FsError::Unsupported)?;
        let mut block = blocks[slot];
        for (hop, &index) in indices.iter().enumerate().take(hops) {
            if block == 0 {
                return Ok((hops - hop) as u64);
            }
            block = self.indirect(block, index)?;
        }
        if block == 0 {
            Ok(0)
        } else {
            Err(FsError::Corrupt)
        }
    }

    /// Map logical block `logical` to a new block from `pool` and return
    /// it, adding (zeroed) indirect blocks on the way from `pool` as needed.
    /// Direct pointers change in `pointers`; indirect ones on the device.
    fn attach_new(
        &mut self,
        pointers: &mut [u32; 15],
        logical: u64,
        pool: &mut BlockPool,
    ) -> Result<u32, FsError> {
        let (slot, hops, indices) =
            block_path(self.block_size / 4, logical).ok_or(FsError::Unsupported)?;
        if hops == 0 {
            let block = pool.take(self)?;
            pointers[slot] = block;
            return Ok(block);
        }
        if pointers[slot] == 0 {
            let block = pool.take(self)?;
            self.zero_block(block)?;
            pointers[slot] = block;
        }
        let mut block = pointers[slot];
        for (hop, &index) in indices.iter().enumerate().take(hops) {
            let at = self.block_offset(u64::from(block))? + index * 4;
            let mut next = self.read_u32(at)?;
            if hop + 1 == hops {
                if next != 0 {
                    return Err(FsError::Corrupt);
                }
                next = pool.take(self)?;
                self.write_u32(at, next)?;
                return Ok(next);
            }
            if next == 0 {
                next = pool.take(self)?;
                self.zero_block(next)?;
                self.write_u32(at, next)?;
            }
            block = next;
        }
        Err(FsError::Corrupt)
    }

    fn zero_block(&mut self, block: u32) -> Result<(), FsError> {
        let start = self.block_offset(u64::from(block))?;
        self.zero_bytes(start, self.block_size)
    }

    /// Write a new regular file's inode in full: `fields` (permissions,
    /// owner, times, flags) plus its size, one link and its block map.
    fn write_file_inode(
        &mut self,
        number: u32,
        plan: &FilePlan,
        pointers: &[u32; 15],
        fields: &[u8; INODE_READ_LEN],
    ) -> Result<(), FsError> {
        let mode = MODE_REGULAR | (le_u16(fields, 0) & MODE_PERMISSIONS);
        self.write_new_inode(number, fields, mode, 1, plan.size, plan.sectors, pointers)
    }

    /// Write inode `number` in full: `fields` (owner, times, flags) with
    /// the given mode, link count, size, sector count and block map.
    #[allow(clippy::too_many_arguments)]
    fn write_new_inode(
        &mut self,
        number: u32,
        fields: &[u8; INODE_READ_LEN],
        mode: u16,
        links: u16,
        size: u64,
        sectors: u64,
        pointers: &[u32; 15],
    ) -> Result<(), FsError> {
        let at = self.inode_offset(number)?;
        let mut raw = *fields;
        raw[0..2].copy_from_slice(&mode.to_le_bytes());
        raw[INODE_SIZE as usize..][..4].copy_from_slice(&(size as u32).to_le_bytes());
        raw[INODE_LINKS..][..2].copy_from_slice(&links.to_le_bytes());
        raw[INODE_SECTORS as usize..][..4].copy_from_slice(&(sectors as u32).to_le_bytes());
        for (i, pointer) in pointers.iter().enumerate() {
            raw[INODE_BLOCKS as usize + i * 4..][..4].copy_from_slice(&pointer.to_le_bytes());
        }
        // For a directory this field is `i_dir_acl`, which stays 0.
        if self.large_sizes && mode & MODE_TYPE_MASK == MODE_REGULAR {
            raw[INODE_SIZE_HIGH..][..4].copy_from_slice(&((size >> 32) as u32).to_le_bytes());
        }
        self.write_bytes(at, &raw)?;
        // Larger inodes: no extra fields (`i_extra_isize` 0), as ext2 does.
        self.zero_bytes(
            at + INODE_READ_LEN as u64,
            self.inode_size - INODE_READ_LEN as u64,
        )
    }

    /// Write a directory entry for `name` at byte offset `at`, with type
    /// byte `kind` where entries carry one.
    fn write_entry(
        &mut self,
        at: u64,
        number: u32,
        record: u16,
        name: &[u8],
        kind: u8,
    ) -> Result<(), FsError> {
        let mut entry = [0u8; entry_len(MAX_NAME_LEN) as usize];
        let len = entry_len(name.len()) as usize;
        entry[0..4].copy_from_slice(&number.to_le_bytes());
        entry[4..6].copy_from_slice(&record.to_le_bytes());
        if self.typed_entries {
            entry[6] = name.len() as u8;
            entry[7] = kind;
        } else {
            entry[6..8].copy_from_slice(&(name.len() as u16).to_le_bytes());
        }
        entry[8..8 + name.len()].copy_from_slice(name);
        self.write_bytes(at, &entry[..len])
    }

    /// Clear a directory's hash-index flag, if set, and flush.
    fn clear_index(&mut self, dir_at: u64, flags: u32) -> Result<(), FsError> {
        if flags & INODE_FLAG_INDEX == 0 {
            return Ok(());
        }
        self.write_u32(dir_at + INODE_FLAGS, flags & !INODE_FLAG_INDEX)?;
        self.sync()
    }

    /// Add the entry naming inode `number` (entry type `kind`) to directory
    /// `dir_number` at `slot`, as the commit point of a creation, and
    /// flush.
    #[allow(clippy::too_many_arguments)]
    fn add_entry(
        &mut self,
        dir_number: u32,
        dir: &Inode,
        slot: Slot,
        name: &[u8],
        number: u32,
        kind: u8,
        pool: &mut BlockPool,
        dir_blocks: u64,
    ) -> Result<(), FsError> {
        let dir_at = self.inode_offset(dir_number)?;
        match slot {
            Slot::Unused { at } => {
                self.clear_index(dir_at, dir.flags)?;
                let record = self.read_u16(at + 4)?;
                self.write_entry(at, 0, record, name, kind)?;
                self.sync()?;
                // Commit: the entry names the inode.
                self.write_u32(at, number)?;
            }
            Slot::Split { at, used, record } => {
                self.clear_index(dir_at, dir.flags)?;
                // Hidden in the spare room until the record shrinks.
                self.write_entry(at + u64::from(used), number, record - used, name, kind)?;
                self.sync()?;
                // Commit: the previous entry gives up its spare room.
                self.write_u16(at + 4, used)?;
            }
            Slot::Append => {
                let bs = self.block_size;
                let mut pointers = dir.blocks;
                let block = self.attach_new(&mut pointers, dir.size / bs, pool)?;
                let start = self.block_offset(u64::from(block))?;
                let len = entry_len(name.len());
                // `bs` is at most 4096, so it fits a record length.
                self.write_entry(start, 0, bs as u16, name, kind)?;
                self.zero_bytes(start + len, bs - len)?;
                self.sync()?;
                // The directory takes the block, which holds only an unused
                // entry so far. These fields share one sector of the inode.
                let sectors = self.read_u32(dir_at + INODE_SECTORS)?;
                let added = dir_blocks * (bs / SECTOR_SIZE as u64);
                let sectors = u64::from(sectors) + added;
                if sectors > u64::from(u32::MAX) {
                    return Err(FsError::NeedsCheck);
                }
                self.write_u32(dir_at + INODE_SIZE, (dir.size + bs) as u32)?;
                self.write_u32(dir_at + INODE_SECTORS, sectors as u32)?;
                self.write_u32(dir_at + INODE_FLAGS, dir.flags & !INODE_FLAG_INDEX)?;
                for (i, pointer) in pointers.iter().enumerate() {
                    self.write_u32(dir_at + INODE_BLOCKS + i as u64 * 4, *pointer)?;
                }
                self.sync()?;
                // Commit: the entry names the inode.
                self.write_u32(start, number)?;
            }
        }
        self.sync()
    }

    fn adjust_used_dirs(&mut self, inode: u32, up: bool) -> Result<(), FsError> {
        let (group, _) = self.locate(Bitmap::Inodes, inode)?;
        let at = self.descriptor_offset(group) + GD_USED_DIRS;
        let count = self.read_u16(at)?;
        let count = if up {
            count.checked_add(1)
        } else {
            count.checked_sub(1)
        };
        self.write_u16(at, count.ok_or(FsError::NeedsCheck)?)
    }
}

impl<D: BlockDevice> FileSystem for Ext2FileSystem<D> {
    fn root(&self) -> Node {
        Node {
            kind: NodeKind::Directory,
            size: 0,
            id: u64::from(ROOT_INODE),
        }
    }

    fn read_dir(
        &mut self,
        dir: &Node,
        cursor: &mut DirCursor,
    ) -> Result<Option<DirEntry>, FsError> {
        let inode = self.directory_inode(dir)?;
        loop {
            let position = cursor.position;
            if position >= inode.size {
                return Ok(None);
            }
            let mut header = [0u8; 8];
            if self.read_data(&inode, position, &mut header)? != header.len() {
                return Err(FsError::Corrupt);
            }
            let number = le_u32(&header, 0);
            let record = u64::from(le_u16(&header, 4));
            let name_len = if self.typed_entries {
                u64::from(header[6])
            } else {
                u64::from(le_u16(&header, 6))
            };
            if record < 8
                || !record.is_multiple_of(4)
                || position % self.block_size + record > self.block_size
                || position + record > inode.size
            {
                return Err(FsError::Corrupt);
            }
            cursor.position = position + record;
            if number == 0 {
                continue;
            }
            if name_len == 0 || name_len > 255 || 8 + name_len > record {
                return Err(FsError::Corrupt);
            }
            let mut name = [0u8; 255];
            let name = &mut name[..name_len as usize];
            if self.read_data(&inode, position + 8, name)? != name.len() {
                return Err(FsError::Corrupt);
            }
            if name == b"." || name == b".." {
                continue;
            }
            let child = self.read_inode(number)?;
            let (kind, size) = match child.kind {
                InodeKind::File => (NodeKind::File, child.size),
                InodeKind::Directory => (NodeKind::Directory, 0),
                InodeKind::Other => continue,
            };
            let node = Node {
                kind,
                size,
                id: u64::from(number),
            };
            return DirEntry::new(node, name).map(Some).ok_or(FsError::Corrupt);
        }
    }

    fn read(&mut self, file: &Node, offset: u64, buffer: &mut [u8]) -> Result<usize, FsError> {
        if file.kind != NodeKind::File {
            return Err(FsError::NotAFile);
        }
        let number = u32::try_from(file.id).map_err(|_| FsError::Corrupt)?;
        let inode = self.read_inode(number)?;
        if inode.kind != InodeKind::File {
            return Err(FsError::NotAFile);
        }
        self.read_data(&inode, offset, buffer)
    }
}

#[cfg(test)]
pub(crate) mod tests {
    extern crate std;

    use super::*;
    use crate::storage::block::{BlockError, BlockRange};
    use std::vec;
    use std::vec::Vec;

    /// Memory-backed device that refuses all writes.
    pub(crate) struct Disk {
        pub(crate) bytes: Vec<u8>,
    }

    impl BlockDevice for Disk {
        fn block_size_bytes(&self) -> u32 {
            SECTOR_SIZE as u32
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
            panic!("the ext2 reader must never write");
        }
    }

    fn put_u16(bytes: &mut [u8], offset: usize, value: u16) {
        bytes[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
    }

    fn put_u32(bytes: &mut [u8], offset: usize, value: u32) {
        bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
    }

    const INODES: u32 = 64;
    const FT_FILE: u8 = 1;
    const FT_DIR: u8 = 2;
    const FT_SYMLINK: u8 = 7;

    /// A directory entry to write: inode, name and type byte.
    type Link = (u32, Vec<u8>, u8);

    /// An ext2 volume laid out much as `mke2fs` does: superblock, group
    /// descriptors, each group's two bitmaps, the inode table (every group's
    /// part back to back), then data. Directories, bitmaps and free counts
    /// are written by `finish`, which also marks the volume clean.
    pub(crate) struct Image {
        bytes: Vec<u8>,
        block_size: u64,
        inode_size: u64,
        inode_table: u64,
        first_data_block: u64,
        blocks_per_group: u64,
        groups: u64,
        next_block: u64,
        next_inode: u32,
        typed: bool,
        /// (directory inode, entries as (inode, name, type)).
        dirs: Vec<(u32, Vec<Link>)>,
    }

    impl Image {
        pub(crate) fn new(block_size: u64, blocks: u64) -> Self {
            Self::with(block_size, blocks, 128, true)
        }

        fn with(block_size: u64, blocks: u64, inode_size: u64, typed: bool) -> Self {
            Self::grouped(block_size, blocks, inode_size, typed, block_size * 8)
        }

        /// A volume split into groups of `blocks_per_group` blocks; the
        /// inodes are shared out evenly between the groups.
        fn grouped(
            block_size: u64,
            blocks: u64,
            inode_size: u64,
            typed: bool,
            blocks_per_group: u64,
        ) -> Self {
            let first_data_block = u64::from(block_size == 1024);
            let groups = (blocks - first_data_block).div_ceil(blocks_per_group);
            assert_eq!(u64::from(INODES) % groups, 0);
            let inodes_per_group = u64::from(INODES) / groups;
            let inode_table = first_data_block + 2 + 2 * groups;
            let table_blocks = (u64::from(INODES) * inode_size).div_ceil(block_size);
            let mut image = Self {
                bytes: vec![0; (blocks * block_size) as usize],
                block_size,
                inode_size,
                inode_table,
                first_data_block,
                blocks_per_group,
                groups,
                next_block: inode_table + table_blocks,
                next_inode: 11,
                typed,
                dirs: Vec::new(),
            };
            let sb = image.superblock();
            put_u32(sb, 0, INODES);
            put_u32(sb, 4, blocks as u32);
            put_u32(sb, 20, first_data_block as u32);
            put_u32(sb, 24, (block_size / 1024).trailing_zeros());
            put_u32(sb, 32, blocks_per_group as u32);
            put_u32(sb, 40, inodes_per_group as u32);
            put_u16(sb, 56, MAGIC);
            put_u32(sb, 76, 1);
            put_u32(sb, 84, 11);
            put_u16(sb, 88, inode_size as u16);
            put_u32(sb, 96, if typed { INCOMPAT_FILETYPE } else { 0 });
            for group in 0..groups {
                let descriptor = ((first_data_block + 1) * block_size + group * 32) as usize;
                let bitmaps = first_data_block + 2 + 2 * group;
                let table = inode_table + group * inodes_per_group * inode_size / block_size;
                put_u32(&mut image.bytes, descriptor, bitmaps as u32);
                put_u32(&mut image.bytes, descriptor + 4, (bitmaps + 1) as u32);
                put_u32(&mut image.bytes, descriptor + 8, table as u32);
            }
            image.dirs.push((ROOT_INODE, Vec::new()));
            image.set_inode(ROOT_INODE, MODE_DIRECTORY | 0o755, 0, &[]);
            image
        }

        pub(crate) fn superblock(&mut self) -> &mut [u8] {
            &mut self.bytes[SUPERBLOCK_OFFSET as usize..][..SUPERBLOCK_LEN]
        }

        pub(crate) fn inode_bytes(&mut self, number: u32) -> &mut [u8] {
            let start = (self.inode_table * self.block_size
                + u64::from(number - 1) * self.inode_size) as usize;
            &mut self.bytes[start..start + INODE_READ_LEN]
        }

        fn block(&mut self, number: u64) -> &mut [u8] {
            let start = (number * self.block_size) as usize;
            &mut self.bytes[start..start + self.block_size as usize]
        }

        fn alloc(&mut self) -> u64 {
            let block = self.next_block;
            self.next_block += 1;
            assert!(block * self.block_size < self.bytes.len() as u64);
            block
        }

        /// Write `data` and return the inode's 15 block pointers, building
        /// single and double indirect blocks as needed. With `sparse`, an
        /// all-zero block becomes a hole.
        fn store(&mut self, data: &[u8], sparse: bool) -> [u32; 15] {
            let per_block = (self.block_size / 4) as usize;
            let mut pointers = [0u32; 15];
            let mut data_blocks = Vec::new();
            for chunk in data.chunks(self.block_size as usize) {
                if sparse && chunk.iter().all(|&b| b == 0) {
                    data_blocks.push(0u32);
                    continue;
                }
                let block = self.alloc();
                self.block(block)[..chunk.len()].copy_from_slice(chunk);
                data_blocks.push(block as u32);
            }
            let mut rest = data_blocks.as_slice();
            let direct = rest.len().min(12);
            pointers[..direct].copy_from_slice(&rest[..direct]);
            rest = &rest[direct..];
            if rest.is_empty() {
                return pointers;
            }
            let single = rest.len().min(per_block);
            pointers[12] = self.indirect_block(&rest[..single]);
            rest = &rest[single..];
            if rest.is_empty() {
                return pointers;
            }
            let mut singles = Vec::new();
            for group in rest.chunks(per_block) {
                singles.push(self.indirect_block(group));
            }
            assert!(singles.len() <= per_block, "test file too large");
            pointers[13] = self.indirect_block(&singles);
            pointers
        }

        fn indirect_block(&mut self, entries: &[u32]) -> u32 {
            let block = self.alloc();
            for (i, &entry) in entries.iter().enumerate() {
                put_u32(self.block(block), i * 4, entry);
            }
            block as u32
        }

        fn set_inode(&mut self, number: u32, mode: u16, size: u64, pointers: &[u32]) {
            let raw = self.inode_bytes(number);
            put_u16(raw, 0, mode);
            put_u32(raw, 4, size as u32);
            put_u16(raw, 26, 1);
            put_u32(raw, 108, (size >> 32) as u32);
            for (i, &pointer) in pointers.iter().enumerate() {
                put_u32(raw, 40 + i * 4, pointer);
            }
        }

        fn link(&mut self, dir: u32, number: u32, name: &[u8], kind: u8) {
            let entries = &mut self
                .dirs
                .iter_mut()
                .find(|(inode, _)| *inode == dir)
                .expect("parent is a directory")
                .1;
            entries.push((number, name.to_vec(), kind));
        }

        fn next(&mut self) -> u32 {
            let number = self.next_inode;
            self.next_inode += 1;
            number
        }

        pub(crate) fn add_file(&mut self, dir: u32, name: &[u8], data: &[u8]) -> u32 {
            self.add_file_with(dir, name, data, false)
        }

        fn add_file_with(&mut self, dir: u32, name: &[u8], data: &[u8], sparse: bool) -> u32 {
            let number = self.next();
            let start = self.next_block;
            let pointers = self.store(data, sparse);
            let sectors = (self.next_block - start) * (self.block_size / 512);
            self.set_inode(number, MODE_REGULAR | 0o644, data.len() as u64, &pointers);
            put_u32(self.inode_bytes(number), 28, sectors as u32);
            self.link(dir, number, name, FT_FILE);
            number
        }

        pub(crate) fn add_dir(&mut self, dir: u32, name: &[u8]) -> u32 {
            let number = self.next();
            self.set_inode(number, MODE_DIRECTORY | 0o755, 0, &[]);
            self.dirs.push((number, Vec::new()));
            self.link(dir, number, name, FT_DIR);
            number
        }

        fn add_symlink(&mut self, dir: u32, name: &[u8]) -> u32 {
            let number = self.next();
            // A fast symlink keeps its target in the block pointers.
            let raw = self.inode_bytes(number);
            put_u16(raw, 0, 0xA1FF);
            put_u32(raw, 4, 4);
            raw[40..44].copy_from_slice(b"/etc");
            self.link(dir, number, name, FT_SYMLINK);
            number
        }

        /// Write every directory: `.` and `..` first, each block's last
        /// entry stretched to the end of the block, and the inode's size a
        /// whole number of blocks.
        pub(crate) fn finish(mut self) -> Vec<u8> {
            let dirs = core::mem::take(&mut self.dirs);
            let parents: Vec<(u32, u32)> = dirs
                .iter()
                .flat_map(|(dir, entries)| {
                    entries
                        .iter()
                        .filter(|e| e.2 == FT_DIR)
                        .map(|e| (e.0, *dir))
                        .collect::<Vec<_>>()
                })
                .collect();
            for (dir, entries) in &dirs {
                let parent = parents
                    .iter()
                    .find(|(child, _)| child == dir)
                    .map_or(ROOT_INODE, |p| p.1);
                let mut all = vec![
                    (*dir, b".".to_vec(), FT_DIR),
                    (parent, b"..".to_vec(), FT_DIR),
                ];
                all.extend(entries.iter().cloned());
                let bs = self.block_size as usize;
                let mut content: Vec<u8> = Vec::new();
                let mut last_in_block: Option<usize> = None;
                for (number, name, kind) in all {
                    let len = (8 + name.len()).next_multiple_of(4);
                    if content.len() % bs + len > bs {
                        let last = last_in_block.unwrap();
                        let pad = bs - content.len() % bs;
                        let record = le_u16(&content, last + 4) as usize + pad;
                        put_u16(&mut content, last + 4, record as u16);
                        content.resize(content.len() + pad, 0);
                    }
                    let at = content.len();
                    content.resize(at + len, 0);
                    put_u32(&mut content, at, number);
                    put_u16(&mut content, at + 4, len as u16);
                    if self.typed {
                        content[at + 6] = name.len() as u8;
                        content[at + 7] = kind;
                    } else {
                        put_u16(&mut content, at + 6, name.len() as u16);
                    }
                    content[at + 8..at + 8 + name.len()].copy_from_slice(&name);
                    last_in_block = Some(at);
                }
                let pad = (bs - content.len() % bs) % bs;
                let last = last_in_block.unwrap();
                let record = le_u16(&content, last + 4) as usize + pad;
                put_u16(&mut content, last + 4, record as u16);
                content.resize(content.len() + pad, 0);
                let start = self.next_block;
                let pointers = self.store(&content, false);
                let sectors = (self.next_block - start) * (self.block_size / 512);
                self.set_inode(
                    *dir,
                    MODE_DIRECTORY | 0o755,
                    content.len() as u64,
                    &pointers,
                );
                let subdirs = entries.iter().filter(|e| e.2 == FT_DIR).count();
                let raw = self.inode_bytes(*dir);
                put_u32(raw, 28, sectors as u32);
                put_u16(raw, 26, 2 + subdirs as u16);
            }
            self.write_bitmaps(dirs.len() as u64);
            self.bytes
        }

        /// Mark the used blocks (all below `next_block`) and inodes (all
        /// below `next_inode`), set every bit past the end of each bitmap
        /// as `mke2fs` does, fill in the free counts, and mark the volume
        /// clean. All directories are counted in group 0.
        fn write_bitmaps(&mut self, directories: u64) {
            let bs = self.block_size;
            let blocks = u64::from(le_u32(self.superblock(), 4));
            let ipg = u64::from(INODES) / self.groups;
            let (mut free_blocks, mut free_inodes) = (0u32, 0u32);
            for group in 0..self.groups {
                let start = self.first_data_block + group * self.blocks_per_group;
                let count = (blocks - start).min(self.blocks_per_group);
                let mut map = vec![0xFFu8; bs as usize];
                let mut free = 0u16;
                for bit in 0..count {
                    if start + bit >= self.next_block {
                        map[(bit / 8) as usize] &= !(1 << (bit % 8));
                        free += 1;
                    }
                }
                let at = ((self.first_data_block + 2 + 2 * group) * bs) as usize;
                self.bytes[at..at + bs as usize].copy_from_slice(&map);
                let mut map = vec![0xFFu8; bs as usize];
                let mut free_i = 0u16;
                for bit in 0..ipg {
                    let number = group * ipg + bit + 1;
                    if number >= u64::from(self.next_inode) {
                        map[(bit / 8) as usize] &= !(1 << (bit % 8));
                        free_i += 1;
                    }
                }
                self.bytes[at + bs as usize..at + 2 * bs as usize].copy_from_slice(&map);
                let descriptor = ((self.first_data_block + 1) * bs + group * 32) as usize;
                put_u16(&mut self.bytes, descriptor + 12, free);
                put_u16(&mut self.bytes, descriptor + 14, free_i);
                let dirs = if group == 0 { directories as u16 } else { 0 };
                put_u16(&mut self.bytes, descriptor + 16, dirs);
                free_blocks += u32::from(free);
                free_inodes += u32::from(free_i);
            }
            let sb = self.superblock();
            put_u32(sb, 12, free_blocks);
            put_u32(sb, 16, free_inodes);
            put_u16(sb, 58, STATE_VALID);
        }
    }

    fn mount(bytes: Vec<u8>) -> Ext2FileSystem<Disk> {
        Ext2FileSystem::mount(Disk { bytes }).unwrap()
    }

    fn mount_err(bytes: Vec<u8>) -> FsError {
        match Ext2FileSystem::mount(Disk { bytes }) {
            Ok(_) => panic!("mount should fail"),
            Err(error) => error,
        }
    }

    fn list(fs: &mut Ext2FileSystem<Disk>, path: &[u8]) -> Vec<(Vec<u8>, NodeKind, u64)> {
        let dir = fs.lookup(path).unwrap();
        let mut cursor = DirCursor::default();
        let mut out = Vec::new();
        while let Some(entry) = fs.read_dir(&dir, &mut cursor).unwrap() {
            out.push((entry.name().to_vec(), entry.node().kind, entry.node().size));
        }
        out
    }

    fn read_all(fs: &mut Ext2FileSystem<Disk>, path: &[u8]) -> Vec<u8> {
        let node = fs.lookup(path).unwrap();
        let mut data = vec![0u8; node.size as usize + 10];
        let n = fs.read(&node, 0, &mut data).unwrap();
        data.truncate(n);
        data
    }

    fn pattern(len: usize) -> Vec<u8> {
        (0..len).map(|i| (i * 7 + i / 1024) as u8).collect()
    }

    fn sample(block_size: u64) -> Vec<u8> {
        let mut image = Image::new(block_size, 512);
        image.add_file(ROOT_INODE, b"hello.txt", b"hello from ext2\n");
        let docs = image.add_dir(ROOT_INODE, b"docs");
        let nested = image.add_dir(docs, b"Nested Folder");
        image.add_file(nested, "caf\u{e9}.md".as_bytes(), b"# notes\n");
        image.add_file(docs, b"empty", b"");
        image.add_symlink(ROOT_INODE, b"link");
        image.finish()
    }

    #[test]
    fn lists_and_reads_with_each_block_size() {
        for block_size in [1024, 2048, 4096] {
            let mut fs = mount(sample(block_size));
            assert_eq!(fs.block_size(), block_size);
            assert_eq!(
                list(&mut fs, b"/"),
                vec![
                    (b"hello.txt".to_vec(), NodeKind::File, 16),
                    (b"docs".to_vec(), NodeKind::Directory, 0),
                ],
                "the symlink is skipped"
            );
            assert_eq!(read_all(&mut fs, b"/hello.txt"), b"hello from ext2\n");
            assert_eq!(
                read_all(&mut fs, "/docs/Nested Folder/caf\u{e9}.md".as_bytes()),
                b"# notes\n"
            );
            assert_eq!(read_all(&mut fs, b"/docs/empty"), b"");
            // Names are case-sensitive on ext2.
            assert_eq!(fs.lookup(b"/HELLO.TXT"), Err(FsError::NotFound));
            assert_eq!(fs.lookup(b"/link"), Err(FsError::NotFound));
            let docs = fs.lookup(b"/docs").unwrap();
            assert_eq!(fs.read(&docs, 0, &mut [0; 4]), Err(FsError::NotAFile));
            let file = fs.lookup(b"/hello.txt").unwrap();
            let mut cursor = DirCursor::default();
            assert_eq!(fs.read_dir(&file, &mut cursor), Err(FsError::NotADirectory));
        }
    }

    #[test]
    fn reads_through_single_and_double_indirect_blocks() {
        // 1 KiB blocks: 12 direct + 256 single indirect, then double.
        let mut image = Image::new(1024, 512);
        let data = pattern(300 * 1024 + 77);
        image.add_file(ROOT_INODE, b"big.bin", &data);
        let mut fs = mount(image.finish());
        assert_eq!(read_all(&mut fs, b"/big.bin"), data);

        // Reads that start and end inside blocks, across every boundary.
        let node = fs.lookup(b"/big.bin").unwrap();
        for offset in [0u64, 11 * 1024 + 1000, 267 * 1024 + 5, 299 * 1024 + 900] {
            let mut part = [0u8; 2000];
            let n = fs.read(&node, offset, &mut part).unwrap();
            let end = (offset as usize + 2000).min(data.len());
            assert_eq!(&part[..n], &data[offset as usize..end]);
        }
        assert_eq!(fs.read(&node, data.len() as u64, &mut [0; 8]), Ok(0));
    }

    #[test]
    fn reads_through_triple_indirect_blocks() {
        // With 1 KiB blocks, logical block 12 + 256 + 256 * 256 is the first
        // one reached through the triple indirect pointer.
        let mut image = Image::new(1024, 512);
        let number = image.add_file(ROOT_INODE, b"far", b"");
        let data = image.alloc() as u32;
        image.block(u64::from(data))[..6].copy_from_slice(b"TRIPLE");
        let single = image.indirect_block(&[data]);
        let double = image.indirect_block(&[single]);
        let triple = image.indirect_block(&[double]);
        let first_triple = (12 + 256 + 256 * 256) * 1024u64;
        let raw = image.inode_bytes(number);
        put_u32(raw, 4, (first_triple + 6) as u32);
        put_u32(raw, 40 + 14 * 4, triple);
        let mut fs = mount(image.finish());
        let node = fs.lookup(b"/far").unwrap();
        let mut tail = [0u8; 8];
        assert_eq!(fs.read(&node, first_triple, &mut tail), Ok(6));
        assert_eq!(&tail[..6], b"TRIPLE");
        // Everything before it is a hole.
        let mut zeros = [1u8; 64];
        assert_eq!(fs.read(&node, first_triple - 64, &mut zeros), Ok(64));
        assert!(zeros.iter().all(|&b| b == 0));
    }

    #[test]
    fn holes_read_as_zeros() {
        let mut image = Image::new(1024, 512);
        let mut data = pattern(20 * 1024);
        data[2048..5 * 1024].fill(0);
        data[15 * 1024..].fill(0);
        let number = image.add_file_with(ROOT_INODE, b"sparse", &data, true);
        assert_eq!(le_u32(image.inode_bytes(number), 40 + 2 * 4), 0);
        let mut fs = mount(image.finish());
        assert_eq!(read_all(&mut fs, b"/sparse"), data);
    }

    #[test]
    fn large_inodes_untyped_entries_and_big_sizes() {
        // Revision 1 with 256-byte inodes and no `filetype` feature.
        let mut image = Image::with(1024, 256, 256, false);
        image.add_file(ROOT_INODE, b"a", b"one");
        let big = image.add_file(ROOT_INODE, b"huge", b"x");
        // A 4 GiB + 1 byte size in the high word; data is a hole after "x".
        put_u32(image.inode_bytes(big), 108, 1);
        let mut fs = mount(image.finish());
        assert_eq!(read_all(&mut fs, b"/a"), b"one");
        let node = fs.lookup(b"/huge").unwrap();
        assert_eq!(node.size, (1 << 32) + 1);
        let mut tail = [9u8; 4];
        assert_eq!(fs.read(&node, 1 << 32, &mut tail), Ok(1));
        assert_eq!(tail[0], 0);
    }

    #[test]
    fn refuses_bad_or_unsupported_superblocks() {
        let base = sample(1024);
        let with = |edit: &dyn Fn(&mut Vec<u8>)| {
            let mut bytes = base.clone();
            edit(&mut bytes);
            bytes
        };
        let sb = SUPERBLOCK_OFFSET as usize;
        assert_eq!(mount_err(with(&|b| b[sb + 56] = 0)), FsError::NotThisFormat);
        assert_eq!(mount_err(vec![0; 1024]), FsError::NotThisFormat);
        assert_eq!(
            mount_err(with(&|b| put_u32(b, sb + 24, 3))),
            FsError::Unsupported
        );
        assert_eq!(
            mount_err(with(&|b| put_u32(b, sb + 76, 2))),
            FsError::Unsupported
        );
        // Extents, 64-bit, meta_bg, journal recovery.
        for feature in [0x40, 0x80, 0x10, 0x04] {
            assert_eq!(
                mount_err(with(&|b| put_u32(b, sb + 96, INCOMPAT_FILETYPE | feature))),
                FsError::Unsupported
            );
        }
        for (offset, value) in [
            (4, 100_000u32), // more blocks than the device
            (20, 0),         // wrong first data block for 1 KiB blocks
            (32, 0),         // no blocks per group
            (40, 0),         // no inodes per group
            (0, 1000),       // more inodes than the groups hold
        ] {
            assert_eq!(
                mount_err(with(&|b| put_u32(b, sb + offset, value))),
                FsError::Corrupt,
                "superblock field {offset}"
            );
        }
        for size in [100u16, 192, 2048] {
            assert_eq!(
                mount_err(with(&|b| put_u16(b, sb + 88, size))),
                FsError::Corrupt
            );
        }
        // The root inode must be a directory.
        let table = 5 * 1024 + 128;
        assert_eq!(
            mount_err(with(&|b| put_u16(b, table, MODE_REGULAR))),
            FsError::Corrupt
        );
        // Revision 0 still mounts: 128-byte inodes, untyped entries.
        let mut rev0 = Image::with(1024, 256, 128, false);
        rev0.add_file(ROOT_INODE, b"old", b"rev0");
        let mut bytes = rev0.finish();
        put_u32(&mut bytes, sb + 76, 0);
        put_u16(&mut bytes, sb + 88, 0);
        let mut fs = mount(bytes);
        assert_eq!(read_all(&mut fs, b"/old"), b"rev0");
    }

    fn root_dir_block(bytes: &[u8]) -> usize {
        // Root inode pointer 0, in the inode table at block 5.
        let raw = &bytes[5 * 1024 + 128..];
        le_u32(raw, 40) as usize * 1024
    }

    #[test]
    fn refuses_damaged_directories() {
        let base = sample(1024);
        let damaged = |edit: &dyn Fn(&mut [u8])| {
            let mut bytes = base.clone();
            let dir = root_dir_block(&bytes);
            edit(&mut bytes[dir..dir + 1024]);
            let mut fs = mount(bytes);
            let root = fs.root();
            let mut cursor = DirCursor::default();
            let mut result = Ok(None);
            for _ in 0..10 {
                result = fs.read_dir(&root, &mut cursor);
                if !matches!(result, Ok(Some(_))) {
                    break;
                }
            }
            result
        };
        // "." is the first entry, 12 bytes long; "hello.txt" follows.
        assert_eq!(damaged(&|d| put_u16(d, 4, 0)), Err(FsError::Corrupt));
        assert_eq!(damaged(&|d| put_u16(d, 4, 6)), Err(FsError::Corrupt));
        assert_eq!(damaged(&|d| put_u16(d, 4, 14)), Err(FsError::Corrupt));
        assert_eq!(
            damaged(&|d| put_u16(d, 12 + 4, 2000)),
            Err(FsError::Corrupt)
        );
        assert_eq!(damaged(&|d| d[24 + 6] = 200), Err(FsError::Corrupt));
        assert_eq!(damaged(&|d| d[24 + 6] = 0), Err(FsError::Corrupt));
        assert_eq!(damaged(&|d| put_u32(d, 24, 9999)), Err(FsError::Corrupt));
        // A removed entry (inode 0) is skipped, not an error.
        let mut fs = {
            let mut bytes = base.clone();
            let dir = root_dir_block(&bytes);
            put_u32(&mut bytes, dir + 24, 0);
            mount(bytes)
        };
        assert_eq!(list(&mut fs, b"/").len(), 1);
    }

    #[test]
    fn refuses_bad_block_pointers_and_unsupported_inodes() {
        let mut image = Image::new(1024, 512);
        let file = image.add_file(ROOT_INODE, b"f", &pattern(14 * 1024));
        let extents = image.add_file(ROOT_INODE, b"e", b"data");
        put_u32(image.inode_bytes(extents), 32, INODE_FLAG_EXTENTS);
        let mut bytes = image.finish();
        // Point the first direct block and the indirect block off the volume.
        let raw = 5 * 1024 + (file as usize - 1) * 128;
        put_u32(&mut bytes, raw + 40, 512);
        put_u32(&mut bytes, raw + 40 + 12 * 4, 70_000);
        let mut fs = mount(bytes);
        let node = fs.lookup(b"/f").unwrap();
        let mut buffer = [0u8; 16];
        assert_eq!(fs.read(&node, 0, &mut buffer), Err(FsError::Corrupt));
        assert_eq!(fs.read(&node, 1024, &mut buffer), Ok(16));
        assert_eq!(
            fs.read(&node, 12 * 1024, &mut buffer),
            Err(FsError::Corrupt)
        );
        let node = fs.lookup(b"/e").unwrap();
        assert_eq!(fs.read(&node, 0, &mut buffer), Err(FsError::Unsupported));
    }

    #[test]
    fn refuses_inode_numbers_outside_the_volume() {
        let mut fs = mount(sample(1024));
        for id in [0u64, 65, u64::from(u32::MAX) + 1] {
            let node = Node {
                kind: NodeKind::File,
                size: 1,
                id,
            };
            assert_eq!(fs.read(&node, 0, &mut [0; 1]), Err(FsError::Corrupt));
        }
        assert_eq!(fs.into_device().bytes.len(), 512 * 1024);
    }

    // ---- Writes ----

    use crate::storage::crash::{Op, RecordingDevice, for_each_crash_state};

    fn recording(bytes: Vec<u8>) -> Ext2FileSystem<RecordingDevice> {
        Ext2FileSystem::mount(RecordingDevice::new(bytes)).unwrap()
    }

    fn writable(bytes: Vec<u8>) -> Ext2FileSystem<RecordingDevice> {
        let mut fs = recording(bytes);
        fs.begin_writes().unwrap();
        fs
    }

    fn writes(ops: &[Op]) -> usize {
        ops.iter()
            .filter(|op| matches!(op, Op::Write { .. }))
            .count()
    }

    fn state(bytes: &[u8]) -> u16 {
        le_u16(bytes, (SUPERBLOCK_OFFSET + SB_STATE) as usize)
    }

    /// Two groups of 256 blocks (1 KiB each) with some files.
    fn two_groups() -> Vec<u8> {
        let mut image = Image::grouped(1024, 512, 128, true, 256);
        image.add_file(ROOT_INODE, b"a.txt", &pattern(3000));
        let docs = image.add_dir(ROOT_INODE, b"docs");
        image.add_file(docs, b"b.bin", &pattern(20_000));
        image.finish()
    }

    /// Free counts read from the bitmaps, per group, as (blocks, inodes),
    /// with the bit numbers of the free blocks.
    fn tally(bytes: &[u8]) -> (Vec<(u16, u16)>, Vec<u32>) {
        let sb = &bytes[SUPERBLOCK_OFFSET as usize..];
        let bs = 1024usize << le_u32(sb, 24);
        let blocks = u64::from(le_u32(sb, 4));
        let first = u64::from(le_u32(sb, 20));
        let bpg = u64::from(le_u32(sb, 32));
        let ipg = u64::from(le_u32(sb, 40));
        let inodes = u64::from(le_u32(sb, 0));
        let groups = (blocks - first).div_ceil(bpg);
        let mut counts = Vec::new();
        let mut free = Vec::new();
        for group in 0..groups {
            let gd = (first as usize + 1) * bs + group as usize * 32;
            let block_map = le_u32(bytes, gd) as usize * bs;
            let inode_map = le_u32(bytes, gd + 4) as usize * bs;
            let bit = |map: usize, i: u64| bytes[map + (i / 8) as usize] & (1 << (i % 8)) != 0;
            let start = first + group * bpg;
            let mut b = 0;
            for i in 0..(blocks - start).min(bpg) {
                if !bit(block_map, i) {
                    b += 1;
                    free.push((start + i) as u32);
                }
            }
            let mut n = 0;
            for i in 0..(inodes - group * ipg).min(ipg) {
                if !bit(inode_map, i) {
                    n += 1;
                }
            }
            counts.push((b, n));
        }
        (counts, free)
    }

    /// Whether every group's free counts and the superblock's totals match
    /// the bitmaps.
    fn counts_match(bytes: &[u8]) -> bool {
        let sb = SUPERBLOCK_OFFSET as usize;
        let bs = 1024usize << le_u32(bytes, sb + 24);
        let first = le_u32(bytes, sb + 20) as usize;
        let (counts, _) = tally(bytes);
        let mut totals = (0u32, 0u32);
        for (group, &(b, n)) in counts.iter().enumerate() {
            let gd = (first + 1) * bs + group * 32;
            if le_u16(bytes, gd + 12) != b || le_u16(bytes, gd + 14) != n {
                return false;
            }
            totals.0 += u32::from(b);
            totals.1 += u32::from(n);
        }
        le_u32(bytes, sb + 12) == totals.0 && le_u32(bytes, sb + 16) == totals.1
    }

    fn descriptor(bytes: &[u8], group: usize, field: u64) -> u16 {
        le_u16(bytes, 2 * 1024 + group * 32 + field as usize)
    }

    #[test]
    fn begin_and_end_writes_flip_the_superblock_state() {
        let original = two_groups();
        assert_eq!(state(&original), STATE_VALID);
        assert!(counts_match(&original));
        let mut fs = recording(original.clone());
        assert!(!fs.is_writable());
        fs.begin_writes().unwrap();
        assert!(fs.is_writable());
        let device = fs.into_device();
        assert_eq!(state(device.image()), 0);
        // Flush first (proving the device can), then one sector, flushed.
        assert!(matches!(
            device.ops(),
            [Op::Flush, Op::Write { sector: 2, .. }, Op::Flush]
        ));

        let mut fs = Ext2FileSystem::mount(device).unwrap();
        fs.writable = true;
        fs.end_writes().unwrap();
        assert!(!fs.is_writable());
        assert_eq!(fs.into_device().image(), original.as_slice());
    }

    #[test]
    fn refuses_writes_it_cannot_do_safely() {
        let refuse = |bytes: Vec<u8>, expected: FsError| {
            let mut fs = recording(bytes);
            assert_eq!(fs.begin_writes(), Err(expected));
            assert!(!fs.is_writable());
            assert_eq!(writes(fs.into_device().ops()), 0);
        };
        let at = (SUPERBLOCK_OFFSET + SB_STATE) as usize;
        let mut dirty = two_groups();
        put_u16(&mut dirty, at, 0);
        refuse(dirty, FsError::NeedsCheck);
        let mut errors = two_groups();
        put_u16(&mut errors, at, STATE_VALID | STATE_ERROR);
        refuse(errors, FsError::NeedsCheck);
        let mut journal = two_groups();
        put_u32(
            &mut journal,
            SUPERBLOCK_OFFSET as usize + 92,
            COMPAT_HAS_JOURNAL,
        );
        refuse(journal, FsError::Unsupported);
        let mut checksums = two_groups();
        put_u32(&mut checksums, SUPERBLOCK_OFFSET as usize + 100, 0x0010);
        refuse(checksums, FsError::Unsupported);
        let mut no_first_inode = two_groups();
        put_u32(&mut no_first_inode, SUPERBLOCK_OFFSET as usize + 84, 0);
        refuse(no_first_inode, FsError::Corrupt);

        // A device that cannot flush is refused before anything is written
        // (the test `Disk` panics on any write).
        let mut fs = mount(two_groups());
        assert_eq!(
            fs.begin_writes(),
            Err(FsError::Io(BlockError::FlushUnsupported))
        );

        // Nothing changes without `begin_writes`.
        let mut fs = recording(two_groups());
        assert_eq!(fs.allocate_blocks(&mut [0; 1]), Err(FsError::ReadOnly));
        assert_eq!(fs.allocate_inode(false), Err(FsError::ReadOnly));
        assert_eq!(fs.free_blocks(&[300]), Err(FsError::ReadOnly));
        assert_eq!(fs.free_inode(11, false), Err(FsError::ReadOnly));
        assert!(fs.into_device().ops().is_empty());

        // Sparse superblocks and large files are kept correct, and a
        // revision 0 volume (no feature fields) can be written.
        let mut features = two_groups();
        put_u32(
            &mut features,
            SUPERBLOCK_OFFSET as usize + 100,
            RO_COMPAT_SPARSE_SUPER | RO_COMPAT_LARGE_FILE,
        );
        writable(features);
        let mut rev0 = Image::with(1024, 256, 128, false);
        rev0.add_file(ROOT_INODE, b"x", b"x");
        let mut rev0 = rev0.finish();
        put_u32(&mut rev0, SUPERBLOCK_OFFSET as usize + 76, 0);
        writable(rev0);
    }

    #[test]
    fn allocates_the_lowest_free_blocks_across_groups() {
        let original = two_groups();
        let (counts, free) = tally(&original);
        let in_first = usize::from(counts[0].0);
        assert!(in_first > 0 && counts.len() == 2);
        let mut fs = writable(original.clone());
        let mut blocks = vec![0u32; in_first + 3];
        fs.allocate_blocks(&mut blocks).unwrap();
        assert_eq!(blocks, free[..in_first + 3]);
        assert_eq!(&blocks[in_first..], [257, 258, 259]);
        let mut device = fs.into_device();
        let image = device.image().to_vec();
        assert!(counts_match(&image));
        assert_eq!(descriptor(&image, 0, GD_FREE_BLOCKS), 0);
        assert_eq!(descriptor(&image, 1, GD_FREE_BLOCKS), counts[1].0 - 3);
        assert!(matches!(device.ops().last(), Some(Op::Flush)));

        // Freeing them all gives back the original bitmaps and counts.
        let mut fs = Ext2FileSystem::mount(core::mem::replace(
            &mut device,
            RecordingDevice::new(vec![0; 512]),
        ))
        .unwrap();
        fs.writable = true;
        fs.free_blocks(&blocks).unwrap();
        fs.end_writes().unwrap();
        assert_eq!(fs.into_device().image(), original.as_slice());
    }

    #[test]
    fn running_out_of_blocks_writes_nothing() {
        let original = two_groups();
        let (_, free) = tally(&original);
        let mut fs = writable(original);
        let mut too_many = vec![0u32; free.len() + 1];
        assert_eq!(fs.allocate_blocks(&mut too_many), Err(FsError::NoSpace));
        assert!(fs.is_writable());
        let mut all = vec![0u32; free.len()];
        fs.allocate_blocks(&mut all).unwrap();
        assert_eq!(all, free);
        let ops_before = fs.device.ops().len();
        assert_eq!(fs.allocate_blocks(&mut [0; 1]), Err(FsError::NoSpace));
        assert_eq!(fs.device.ops().len(), ops_before);
        fs.allocate_blocks(&mut []).unwrap();
        fs.end_writes().unwrap();
        let image = fs.into_device().image().to_vec();
        assert!(counts_match(&image));
        assert_eq!(le_u32(&image, SUPERBLOCK_OFFSET as usize + 12), 0);
    }

    #[test]
    fn allocates_inodes_but_never_reserved_ones() {
        let mut original = two_groups();
        // Inode 5 is reserved; clear its bit (with matching counts) to show
        // that the bitmap alone does not make it allocatable.
        original[4 * 1024] &= !(1 << 4);
        let gd = 2 * 1024 + GD_FREE_INODES as usize;
        let count = le_u16(&original, gd) + 1;
        put_u16(&mut original, gd, count);
        let sb = SUPERBLOCK_OFFSET as usize + 16;
        let total = le_u32(&original, sb) + 1;
        put_u32(&mut original, sb, total);
        assert!(counts_match(&original));
        let dirs = descriptor(&original, 0, GD_USED_DIRS);

        let mut fs = writable(original.clone());
        let file = fs.allocate_inode(false).unwrap();
        assert_eq!(file, 14);
        let dir = fs.allocate_inode(true).unwrap();
        assert_eq!(dir, 15);
        {
            let image = fs.device.image();
            assert!(counts_match(image));
            assert_eq!(descriptor(image, 0, GD_USED_DIRS), dirs + 1);
        }
        // Inodes from the second group once the first is full (32 each).
        let mut last = dir;
        while last < 33 {
            last = fs.allocate_inode(false).unwrap();
        }
        assert_eq!(last, 33);
        assert_eq!(descriptor(fs.device.image(), 1, GD_FREE_INODES), 31);
        while fs.allocate_inode(false).is_ok() {}
        assert!(fs.is_writable());
        assert_eq!(le_u32(fs.device.image(), sb), 1, "only inode 5 is left");
        assert_eq!(fs.free_inode(5, false), Err(FsError::Corrupt));
        assert_eq!(fs.free_inode(2, true), Err(FsError::Corrupt));
        assert_eq!(fs.free_inode(65, false), Err(FsError::Corrupt));

        for number in (16..=64).rev() {
            fs.free_inode(number, false).unwrap();
        }
        fs.free_inode(dir, true).unwrap();
        fs.free_inode(file, false).unwrap();
        assert_eq!(fs.free_inode(file, false), Err(FsError::Corrupt));
        fs.end_writes().unwrap();
        assert_eq!(fs.into_device().image(), original.as_slice());
    }

    #[test]
    fn refuses_counts_that_disagree_with_the_bitmaps() {
        let check = |bytes: Vec<u8>| {
            let mut fs = writable(bytes);
            let before = fs.device.ops().len();
            assert_eq!(fs.allocate_blocks(&mut [0; 4]), Err(FsError::NeedsCheck));
            assert_eq!(fs.device.ops().len(), before);
        };
        let mut group = two_groups();
        put_u16(&mut group, 2 * 1024 + GD_FREE_BLOCKS as usize, 2);
        check(group);
        let mut total = two_groups();
        put_u32(&mut total, SUPERBLOCK_OFFSET as usize + 12, 3);
        check(total);

        // Freeing into a group whose count is already full is refused too,
        // and stops further changes.
        let original = two_groups();
        let mut fs = writable(original);
        let mut block = [0u32; 1];
        fs.allocate_blocks(&mut block).unwrap();
        let gd = 2 * 1024 + GD_FREE_BLOCKS as usize;
        let full = 256u16;
        let lba = gd as u64 / 512;
        let mut sector = [0u8; 512];
        sector.copy_from_slice(&fs.device.image()[lba as usize * 512..][..512]);
        put_u16(&mut sector, gd % 512, full);
        fs.sector_lba = None;
        fs.device.write_blocks(lba, 1, &sector).unwrap();
        assert_eq!(fs.free_blocks(&block), Err(FsError::NeedsCheck));
        assert!(!fs.is_writable());
    }

    #[test]
    fn refuses_to_free_what_is_not_in_use() {
        let original = two_groups();
        let (_, free) = tally(&original);
        let mut fs = writable(original);
        let before = fs.device.ops().len();
        for bad in [free[0], 0, 512, u32::MAX] {
            assert_eq!(fs.free_blocks(&[300, bad]), Err(FsError::Corrupt));
        }
        assert_eq!(fs.device.ops().len(), before);
        assert!(fs.is_writable());

        // A block listed twice passes the first check and is caught when
        // its bit is already clear; nothing more is written after that.
        let mut two = [0u32; 2];
        fs.allocate_blocks(&mut two).unwrap();
        assert_eq!(fs.free_blocks(&[two[0], two[0]]), Err(FsError::Corrupt));
        assert!(!fs.is_writable());
        assert_eq!(state(fs.device.image()), 0, "left marked for checking");
    }

    #[test]
    fn a_crash_while_allocating_never_leaves_a_clean_volume_with_wrong_counts() {
        let original = two_groups();
        let (counts, _) = tally(&original);
        let mut fs = recording(original.clone());
        fs.begin_writes().unwrap();
        let mut blocks = vec![0u32; usize::from(counts[0].0) + 5];
        fs.allocate_blocks(&mut blocks).unwrap();
        let dir = fs.allocate_inode(true).unwrap();
        fs.free_blocks(&blocks[2..6]).unwrap();
        fs.free_inode(dir, true).unwrap();
        fs.end_writes().unwrap();
        let device = fs.into_device();
        let finished = device.image().to_vec();
        assert_eq!(state(&finished), STATE_VALID);
        assert!(counts_match(&finished));

        let mut clean_states = 0;
        let checked = for_each_crash_state(&original, device.ops(), 1 << 12, |_, image| {
            assert_eq!(state(image) & STATE_ERROR, 0);
            if state(image) & STATE_VALID != 0 {
                clean_states += 1;
                assert!(counts_match(image));
                let mut fs = Ext2FileSystem::mount(Disk {
                    bytes: image.to_vec(),
                })
                .unwrap();
                assert_eq!(read_all(&mut fs, b"/a.txt"), pattern(3000));
            }
        });
        assert!(checked > 0 && clean_states > 0);
    }

    #[test]
    fn block_paths_and_indirect_counts_agree() {
        for per_block in [256u64, 1024] {
            assert_eq!(block_path(per_block, 0), Some((0, 0, [0; 3])));
            assert_eq!(block_path(per_block, 12), Some((12, 1, [0; 3])));
            assert_eq!(block_path(per_block, 12 + per_block), Some((13, 2, [0; 3])));
            assert_eq!(
                block_path(per_block, 12 + per_block + per_block + 3),
                Some((13, 2, [1, 3, 0]))
            );
            let triple = 12 + per_block + per_block * per_block;
            assert_eq!(block_path(per_block, triple), Some((14, 3, [0; 3])));
            let end = triple + per_block * per_block * per_block;
            assert!(block_path(per_block, end - 1).is_some());
            assert_eq!(block_path(per_block, end), None);
            assert_eq!(indirect_blocks_for(per_block, end + 1), None);
        }
        // Count the indirect blocks a file needs by walking every block's
        // path: a block at depth `d` is new when every index from `d` down
        // is 0.
        let per_block = 256;
        let mut counted = 0;
        let limit = 12 + per_block + per_block * per_block + 3 * per_block + 5;
        for logical in 0..limit {
            assert_eq!(indirect_blocks_for(per_block, logical), Some(counted));
            let (_, hops, indices) = block_path(per_block, logical).unwrap();
            for depth in 0..hops {
                if indices[depth..hops].iter().all(|&i| i == 0) {
                    counted += 1;
                }
            }
        }
    }

    fn inode_field(bytes: &[u8], number: u32, field: usize) -> u32 {
        // Single-group test images: group 0's table, 128-byte inodes.
        let sb = SUPERBLOCK_OFFSET as usize;
        let bs = 1024usize << le_u32(bytes, sb + 24);
        let first = le_u32(bytes, sb + 20) as usize;
        let table = le_u32(bytes, (first + 1) * bs + 8) as usize;
        le_u32(bytes, table * bs + (number as usize - 1) * 128 + field)
    }

    fn reopen(bytes: &[u8]) -> Ext2FileSystem<Disk> {
        mount(bytes.to_vec())
    }

    #[test]
    fn creates_files_of_every_block_map_shape() {
        let mut image = Image::new(1024, 2048);
        image.add_file(ROOT_INODE, b"a.txt", &pattern(3000));
        image.add_dir(ROOT_INODE, b"docs");
        let original = image.finish();
        let mut fs = writable(original);
        let sizes = [
            0,
            1,
            1024,
            12 * 1024,
            12 * 1024 + 1,
            268 * 1024,
            268 * 1024 + 5,
        ];
        for (i, &size) in sizes.iter().enumerate() {
            let path = std::format!("/docs/file {i}.bin");
            fs.create_file(path.as_bytes(), &pattern(size)).unwrap();
        }
        fs.create_file(b"/R\xc3\xa9sum\xc3\xa9", b"hi").unwrap();
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert_eq!(state(&bytes), STATE_VALID);
        assert!(counts_match(&bytes));
        let mut fs = reopen(&bytes);
        for (i, &size) in sizes.iter().enumerate() {
            let path = std::format!("/docs/file {i}.bin");
            assert_eq!(read_all(&mut fs, path.as_bytes()), pattern(size), "{size}");
        }
        assert_eq!(read_all(&mut fs, b"/R\xc3\xa9sum\xc3\xa9"), b"hi");
        assert_eq!(read_all(&mut fs, b"/a.txt"), pattern(3000));
        assert_eq!(list(&mut fs, b"/docs").len(), sizes.len());
        // The largest file: 269 data blocks, a single indirect block, and a
        // double indirect block with one block under it, in 512-byte units.
        let node = fs.lookup(b"/docs/file 6.bin").unwrap();
        let number = node.id as u32;
        assert_eq!(inode_field(&bytes, number, 28), (269 + 3) * 2);
        assert_eq!(inode_field(&bytes, number, 0) & 0xFFFF, 0x81A4);
        assert_eq!(inode_field(&bytes, number, 26) & 0xFFFF, 1);
    }

    #[test]
    fn new_entries_fill_spare_room_then_the_directory_grows() {
        let original = Image::new(1024, 2048).finish();
        let mut fs = writable(original);
        // 260-byte entries: three to a block, so 40 of them need 14 blocks
        // and the directory reaches its single indirect block.
        let names: Vec<Vec<u8>> = (0..40u8)
            .map(|i| {
                let mut name = vec![b'n'; 250];
                name[0] = b'a' + i % 26;
                name[1] = b'a' + i / 26;
                name
            })
            .collect();
        for name in &names {
            let mut path = vec![b'/'];
            path.extend_from_slice(name);
            fs.create_file(&path, name).unwrap();
        }
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert!(counts_match(&bytes));
        let root_size = inode_field(&bytes, ROOT_INODE, 4);
        assert_eq!(root_size, 14 * 1024);
        assert_ne!(inode_field(&bytes, ROOT_INODE, 40 + 12 * 4), 0);
        // 14 directory blocks and the indirect block, in 512-byte units.
        assert_eq!(inode_field(&bytes, ROOT_INODE, 28), 15 * 2);
        let mut fs = reopen(&bytes);
        let listed = list(&mut fs, b"/");
        assert_eq!(listed.len(), names.len());
        for name in &names {
            let mut path = vec![b'/'];
            path.extend_from_slice(name);
            assert_eq!(&read_all(&mut fs, &path), name);
        }
    }

    #[test]
    fn reuses_an_unused_entry_and_clears_the_hash_index() {
        let mut image = Image::new(1024, 512);
        image.add_file(ROOT_INODE, b"gone", b"old");
        image.add_file(ROOT_INODE, b"kept.txt", b"kept");
        let mut original = image.finish();
        // Mark "gone"'s entry unused (its inode and block simply leak) and
        // flag the root as hashed.
        let block = root_dir_block(&original);
        let gone_at = block + 24;
        assert_eq!(&original[gone_at + 8..gone_at + 12], b"gone");
        put_u32(&mut original, gone_at, 0);
        // The root is inode 2, the second in group 0's table.
        let flags_at = le_u32(&original, 2 * 1024 + 8) as usize * 1024 + 128 + 32;
        put_u32(&mut original, flags_at, INODE_FLAG_INDEX);
        let mut fs = writable(original);
        fs.create_file(b"/new", b"fresh").unwrap();
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert_eq!(le_u32(&bytes, flags_at), 0);
        assert_eq!(&bytes[gone_at + 8..gone_at + 11], b"new");
        assert_eq!(le_u16(&bytes, gone_at + 4), 12, "record length kept");
        let mut fs = reopen(&bytes);
        assert_eq!(read_all(&mut fs, b"/new"), b"fresh");
        assert_eq!(read_all(&mut fs, b"/kept.txt"), b"kept");
        assert_eq!(fs.lookup(b"/gone"), Err(FsError::NotFound));
    }

    #[test]
    fn untyped_directories_get_untyped_entries() {
        let mut image = Image::with(1024, 512, 256, false);
        image.add_file(ROOT_INODE, b"old.txt", b"old");
        let mut fs = writable(image.finish());
        fs.create_file(b"/new.txt", &pattern(5000)).unwrap();
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert!(counts_match(&bytes));
        let mut fs = reopen(&bytes);
        assert_eq!(read_all(&mut fs, b"/new.txt"), pattern(5000));
        assert_eq!(read_all(&mut fs, b"/old.txt"), b"old");
    }

    #[test]
    fn refuses_bad_creations_without_writing() {
        let original = two_groups();
        let mut fs = recording(original.clone());
        assert_eq!(fs.create_file(b"/x", b"x"), Err(FsError::ReadOnly));
        fs.begin_writes().unwrap();
        let before = writes(fs.device.ops());
        let cases: [(&[u8], FsError); 8] = [
            (b"/a.txt", FsError::AlreadyExists),
            (b"/docs/b.bin", FsError::AlreadyExists),
            (b"/missing/x", FsError::NotFound),
            (b"/a.txt/x", FsError::NotADirectory),
            (b"/bad\0name", FsError::InvalidPath),
            (b"/..", FsError::InvalidPath),
            (b"/", FsError::InvalidPath),
            (b"/../x", FsError::InvalidPath),
        ];
        for (path, error) in cases {
            assert_eq!(fs.create_file(path, b"data"), Err(error), "{path:?}");
            assert!(fs.is_writable());
        }
        // More data than the volume has free blocks.
        assert_eq!(
            fs.create_file(b"/big", &vec![1u8; 600 * 1024]),
            Err(FsError::NoSpace)
        );
        assert!(fs.is_writable());
        assert_eq!(writes(fs.device.ops()), before);
        // Use up the inodes; the next creation is refused unchanged.
        let mut made = 0;
        loop {
            let path = std::format!("/f{made}");
            match fs.create_file(path.as_bytes(), b"") {
                Ok(()) => made += 1,
                Err(error) => {
                    assert_eq!(error, FsError::NoSpace);
                    break;
                }
            }
        }
        // two_groups uses inodes up to 13.
        assert_eq!(made, INODES as usize - 13);
        assert!(fs.is_writable());
        fs.end_writes().unwrap();
        assert!(counts_match(fs.device.image()));
    }

    /// Check every crash state of creating `/new.bin` from `base`.
    fn check_create_crashes(base: &[u8], data: &[u8]) {
        let mut fs = writable(base.to_vec());
        fs.create_file(b"/new.bin", data).unwrap();
        fs.end_writes().unwrap();
        let device = fs.into_device();
        let finished = device.image().to_vec();
        assert!(counts_match(&finished));
        let (mut absent, mut whole) = (0, 0);
        let checked = for_each_crash_state(base, device.ops(), 1 << 12, |_, image| {
            assert_eq!(state(image) & STATE_ERROR, 0);
            if state(image) & STATE_VALID != 0 {
                assert!(counts_match(image));
            }
            let mut fs = reopen(image);
            assert_eq!(read_all(&mut fs, b"/a.txt"), pattern(3000));
            let names: Vec<Vec<u8>> = list(&mut fs, b"/").into_iter().map(|e| e.0).collect();
            match fs.lookup(b"/new.bin") {
                Err(FsError::NotFound) => absent += 1,
                Ok(_) => {
                    assert_eq!(read_all(&mut fs, b"/new.bin"), data);
                    whole += 1;
                }
                Err(error) => panic!("{error:?}"),
            }
            assert!(names.iter().any(|n| n == b"docs"));
        });
        assert!(checked > 0 && absent > 0 && whole > 0);
    }

    #[test]
    fn a_crash_while_creating_leaves_the_file_absent_or_whole() {
        // Room in the root's block: the entry splits the last one.
        let original = two_groups();
        check_create_crashes(&original, &pattern(1500));

        // A full root block: the directory grows by a block first.
        let mut fs = writable(original);
        let mut filler = 0;
        loop {
            let root = fs.read_inode(ROOT_INODE).unwrap();
            if root.size > 1024 {
                break;
            }
            let path = std::format!("/filler-{filler:03}-{}", "x".repeat(60));
            fs.create_file(path.as_bytes(), b"").unwrap();
            filler += 1;
        }
        fs.end_writes().unwrap();
        let mut full = fs.into_device().image().to_vec();
        // Undo the last filler's growth: rebuild from scratch with one
        // fewer, so the root's single block is exactly too full.
        let mut fs = writable(two_groups());
        for i in 0..filler - 1 {
            let path = std::format!("/filler-{i:03}-{}", "x".repeat(60));
            fs.create_file(path.as_bytes(), b"").unwrap();
        }
        fs.end_writes().unwrap();
        full.clear();
        full.extend_from_slice(fs.into_device().image());
        assert_eq!(inode_field(&full, ROOT_INODE, 4), 1024);
        check_create_crashes(&full, &pattern(700));
        let mut fs = writable(full);
        fs.create_file(b"/new.bin", b"").unwrap();
        assert_eq!(fs.read_inode(ROOT_INODE).unwrap().size, 2048);
    }

    // ---- Replacing and deleting ----

    fn free_totals(bytes: &[u8]) -> (u32, u32) {
        let sb = SUPERBLOCK_OFFSET as usize;
        (
            le_u32(bytes, sb + SB_FREE_BLOCKS as usize),
            le_u32(bytes, sb + SB_FREE_INODES as usize),
        )
    }

    fn names(fs: &mut Ext2FileSystem<Disk>, path: &[u8]) -> Vec<Vec<u8>> {
        list(fs, path).into_iter().map(|entry| entry.0).collect()
    }

    /// The bytes of a single-group 1 KiB test image's directory block
    /// `index` of inode `dir`.
    fn dir_block(bytes: &[u8], dir: u32, index: usize) -> &[u8] {
        let block = inode_field(bytes, dir, 40 + index * 4) as usize;
        &bytes[block * 1024..(block + 1) * 1024]
    }

    const SHAPES: [usize; 7] = [
        0,
        1,
        1024,
        12 * 1024,
        12 * 1024 + 1,
        268 * 1024,
        268 * 1024 + 5,
    ];

    #[test]
    fn deletes_files_of_every_block_map_shape() {
        let mut image = Image::new(1024, 2048);
        let mut numbers = Vec::new();
        for (i, &size) in SHAPES.iter().enumerate() {
            let name = std::format!("gone-{i}");
            numbers.push(image.add_file(ROOT_INODE, name.as_bytes(), &pattern(size)));
        }
        image.add_file(ROOT_INODE, b"kept.txt", b"kept");
        let original = image.finish();
        let freed: u32 = numbers
            .iter()
            .map(|&n| inode_field(&original, n, 28) / 2)
            .sum();
        let mut fs = writable(original.clone());
        for i in 0..SHAPES.len() {
            let path = std::format!("/gone-{i}");
            fs.delete_file(path.as_bytes()).unwrap();
        }
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert_eq!(state(&bytes), STATE_VALID);
        assert!(counts_match(&bytes));
        let (blocks, inodes) = free_totals(&original);
        assert_eq!(
            free_totals(&bytes),
            (blocks + freed, inodes + SHAPES.len() as u32)
        );
        for &number in &numbers {
            for field in [0, 4, 26, 28, 40, 88, 92] {
                assert_eq!(inode_field(&bytes, number, field), 0, "erased inode");
            }
        }
        let root = dir_block(&bytes, ROOT_INODE, 0);
        assert!(!root.windows(5).any(|w| w == b"gone-"), "names wiped");
        let mut fs = reopen(&bytes);
        assert_eq!(names(&mut fs, b"/"), [b"kept.txt".to_vec()]);
        assert_eq!(read_all(&mut fs, b"/kept.txt"), b"kept");
    }

    #[test]
    fn removed_entries_merge_into_the_one_before_or_become_unused() {
        // 250-byte names take 260-byte entries: three to a block, so the
        // root spans several blocks.
        let long = |i: u8| {
            let mut name = vec![b'n'; 250];
            name[0] = b'a' + i;
            name
        };
        let mut image = Image::new(1024, 512);
        for i in 0..6 {
            image.add_file(ROOT_INODE, &long(i), &[i; 10]);
        }
        let original = image.finish();
        // Block 0: ".", "..", a, b, c. Block 1: d (first), e, f.
        let block0 = dir_block(&original, ROOT_INODE, 0).to_vec();
        let block1 = dir_block(&original, ROOT_INODE, 1).to_vec();
        assert_eq!(block1[8], b'd');
        let b_at = 24 + 260;
        assert_eq!(block0[b_at + 8], b'b');
        let a_record = le_u16(&block0, 24 + 4);
        let b_record = le_u16(&block0, b_at + 4);
        let d_record = le_u16(&block1, 4);

        let mut fs = writable(original);
        let mut path = vec![b'/'];
        path.extend_from_slice(&long(1));
        fs.delete_file(&path).unwrap();
        path.truncate(1);
        path.extend_from_slice(&long(3));
        fs.delete_file(&path).unwrap();
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert!(counts_match(&bytes));

        // "b" merged into "a", and its bytes are wiped.
        let block0 = dir_block(&bytes, ROOT_INODE, 0);
        assert_eq!(le_u16(block0, 24 + 4), a_record + b_record);
        assert!(
            block0[b_at..b_at + usize::from(b_record)]
                .iter()
                .all(|&b| b == 0)
        );
        // "d", first in its block, is now unused, with its record length.
        let block1 = dir_block(&bytes, ROOT_INODE, 1);
        assert_eq!(le_u32(block1, 0), 0);
        assert_eq!(le_u16(block1, 4), d_record);
        assert!(block1[6..usize::from(d_record)].iter().all(|&b| b == 0));

        let mut fs = reopen(&bytes);
        let left = names(&mut fs, b"/");
        assert_eq!(left, [long(0), long(2), long(4), long(5)]);
        for i in [0, 2, 4, 5] {
            let mut path = vec![b'/'];
            path.extend_from_slice(&long(i));
            assert_eq!(read_all(&mut fs, &path), [i; 10]);
        }
    }

    #[test]
    fn hard_links_lose_one_name_at_a_time() {
        let mut image = Image::new(1024, 512);
        let number = image.add_file(ROOT_INODE, b"one", &pattern(5000));
        image.link(ROOT_INODE, number, b"two", FT_FILE);
        put_u16(image.inode_bytes(number), 26, 2);
        let original = image.finish();
        let mut fs = writable(original.clone());
        fs.delete_file(b"/one").unwrap();
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert_eq!(free_totals(&bytes), free_totals(&original));
        assert_eq!(inode_field(&bytes, number, 26) & 0xFFFF, 1);
        let mut fs = reopen(&bytes);
        assert_eq!(fs.lookup(b"/one"), Err(FsError::NotFound));
        assert_eq!(read_all(&mut fs, b"/two"), pattern(5000));

        let mut fs = writable(bytes);
        fs.delete_file(b"/two").unwrap();
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert!(counts_match(&bytes));
        let (blocks, inodes) = free_totals(&original);
        assert_eq!(free_totals(&bytes), (blocks + 5, inodes + 1));
    }

    #[test]
    fn replaces_files_keeping_permissions_owner_and_times() {
        let mut image = Image::new(1024, 2048);
        let old = image.add_file(ROOT_INODE, b"notes.txt", &pattern(3000));
        let raw = image.inode_bytes(old);
        put_u16(raw, 0, MODE_REGULAR | 0o600);
        put_u16(raw, 2, 1000);
        put_u32(raw, 16, 1_234_567);
        put_u16(raw, 24, 100);
        put_u32(raw, 32, 0x40);
        image.add_file(ROOT_INODE, b"other", b"other");
        let original = image.finish();
        let mut bytes = original.clone();
        let mut sizes = SHAPES.to_vec();
        sizes.push(3000);
        for size in sizes {
            let before = free_totals(&bytes);
            let mut fs = reopen(&bytes);
            let old = fs.lookup(b"/notes.txt").unwrap().id as u32;
            let old_blocks = inode_field(&bytes, old, 28) / 2;
            let mut fs = writable(bytes);
            let data: Vec<u8> = pattern(size).into_iter().map(|b| b ^ 0x5A).collect();
            fs.replace_file(b"/notes.txt", &data).unwrap();
            fs.end_writes().unwrap();
            bytes = fs.into_device().image().to_vec();
            assert!(counts_match(&bytes), "{size}");
            let mut fs = reopen(&bytes);
            assert_eq!(read_all(&mut fs, b"/notes.txt"), data, "{size}");
            assert_eq!(read_all(&mut fs, b"/other"), b"other");
            assert_eq!(names(&mut fs, b"/").len(), 2);
            let new = fs.lookup(b"/notes.txt").unwrap().id as u32;
            assert_ne!(new, old);
            assert_eq!(inode_field(&bytes, old, 0), 0, "old inode erased");
            assert_eq!(inode_field(&bytes, new, 0) & 0xFFFF, 0x8180);
            assert_eq!(inode_field(&bytes, new, 2) & 0xFFFF, 1000);
            assert_eq!(inode_field(&bytes, new, 16), 1_234_567);
            assert_eq!(inode_field(&bytes, new, 24) & 0xFFFF, 100);
            assert_eq!(inode_field(&bytes, new, 32), 0x40);
            let new_blocks = inode_field(&bytes, new, 28) / 2;
            assert_eq!(
                free_totals(&bytes),
                (before.0 + old_blocks - new_blocks, before.1)
            );
        }
    }

    #[test]
    fn replacing_one_hard_link_leaves_the_other_name_alone() {
        let mut image = Image::new(1024, 512);
        let number = image.add_file(ROOT_INODE, b"one", b"shared");
        image.link(ROOT_INODE, number, b"two", FT_FILE);
        put_u16(image.inode_bytes(number), 26, 2);
        let mut fs = writable(image.finish());
        fs.replace_file(b"/one", b"mine").unwrap();
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert!(counts_match(&bytes));
        assert_eq!(inode_field(&bytes, number, 26) & 0xFFFF, 1);
        let mut fs = reopen(&bytes);
        assert_eq!(read_all(&mut fs, b"/one"), b"mine");
        assert_eq!(read_all(&mut fs, b"/two"), b"shared");
    }

    #[test]
    fn refuses_bad_deletions_and_replacements_without_writing() {
        let mut image = Image::grouped(1024, 512, 128, true, 256);
        image.add_file(ROOT_INODE, b"a.txt", &pattern(3000));
        image.add_dir(ROOT_INODE, b"docs");
        image.add_symlink(ROOT_INODE, b"link");
        let flagged = |image: &mut Image, name: &[u8], flags: u32| {
            let number = image.add_file(ROOT_INODE, name, b"data");
            put_u32(image.inode_bytes(number), 32, flags);
        };
        flagged(&mut image, b"frozen", INODE_FLAG_IMMUTABLE);
        flagged(&mut image, b"append", INODE_FLAG_APPEND_ONLY);
        let number = image.add_file(ROOT_INODE, b"xattr", b"data");
        put_u32(image.inode_bytes(number), INODE_FILE_ACL, 300);
        let number = image.add_file(ROOT_INODE, b"miscount", b"data");
        put_u32(image.inode_bytes(number), 28, 4);
        // A file claiming a block of the inode table.
        let table = image.inode_table as u32;
        let number = image.add_file(ROOT_INODE, b"table", b"data");
        put_u32(image.inode_bytes(number), 40, table + 1);
        // A file claiming a block the bitmap shows free.
        let number = image.add_file(ROOT_INODE, b"freeblock", b"data");
        put_u32(image.inode_bytes(number), 40, 500);
        // An entry naming an inode the bitmap shows free.
        image.set_inode(60, MODE_REGULAR | 0o644, 0, &[]);
        image.link(ROOT_INODE, 60, b"ghost", FT_FILE);
        let original = image.finish();

        let mut fs = recording(original.clone());
        assert_eq!(fs.delete_file(b"/a.txt"), Err(FsError::ReadOnly));
        assert_eq!(fs.replace_file(b"/a.txt", b"x"), Err(FsError::ReadOnly));
        fs.begin_writes().unwrap();
        let before = writes(fs.device.ops());
        let cases: [(&[u8], FsError); 15] = [
            (b"/docs", FsError::NotAFile),
            (b"/missing", FsError::NotFound),
            (b"/docs/missing", FsError::NotFound),
            (b"/a.txt/x", FsError::NotADirectory),
            (b"/bad\0name", FsError::InvalidPath),
            (b"/", FsError::InvalidPath),
            (b"/docs/..", FsError::InvalidPath),
            (b"/link", FsError::Unsupported),
            (b"/frozen", FsError::Unsupported),
            (b"/append", FsError::Unsupported),
            (b"/xattr", FsError::Unsupported),
            (b"/miscount", FsError::Corrupt),
            (b"/table", FsError::Corrupt),
            (b"/freeblock", FsError::Corrupt),
            (b"/ghost", FsError::Corrupt),
        ];
        for (path, error) in cases {
            assert_eq!(fs.delete_file(path), Err(error), "delete {path:?}");
            assert_eq!(
                fs.replace_file(path, b"new"),
                Err(error),
                "replace {path:?}"
            );
            assert!(fs.is_writable());
        }
        // The new contents must fit next to the old ones.
        assert_eq!(
            fs.replace_file(b"/a.txt", &vec![1u8; 600 * 1024]),
            Err(FsError::NoSpace)
        );
        assert!(fs.is_writable());
        assert_eq!(writes(fs.device.ops()), before);
        fs.end_writes().unwrap();
        let mut fs = reopen(fs.device.image());
        assert_eq!(read_all(&mut fs, b"/a.txt"), pattern(3000));
    }

    /// Run `change` on `base` and check every crash state: `/target.bin`
    /// reads as `old` or as `new` (`None`: absent), both happen, and the
    /// other files are untouched.
    fn check_change_crashes(
        base: &[u8],
        old: &[u8],
        new: Option<&[u8]>,
        change: impl FnOnce(&mut Ext2FileSystem<RecordingDevice>),
    ) {
        let mut fs = writable(base.to_vec());
        change(&mut fs);
        fs.end_writes().unwrap();
        let device = fs.into_device();
        assert!(counts_match(device.image()));
        let (mut before, mut after) = (0, 0);
        let checked = for_each_crash_state(base, device.ops(), 1 << 12, |_, image| {
            assert_eq!(state(image) & STATE_ERROR, 0);
            if state(image) & STATE_VALID != 0 {
                assert!(counts_match(image));
            }
            let mut fs = reopen(image);
            assert_eq!(read_all(&mut fs, b"/a.txt"), pattern(3000));
            assert_eq!(read_all(&mut fs, b"/docs/b.bin"), pattern(20_000));
            let now = match fs.lookup(b"/target.bin") {
                Ok(_) => Some(read_all(&mut fs, b"/target.bin")),
                Err(FsError::NotFound) => None,
                Err(error) => panic!("{error:?}"),
            };
            if now.as_deref() == Some(old) {
                before += 1;
            } else if now.as_deref() == new {
                after += 1;
            } else {
                panic!("torn file: {:?} bytes", now.map(|n| n.len()));
            }
        });
        assert!(checked > 0 && before > 0 && after > 0);
    }

    fn with_target(data: &[u8]) -> Vec<u8> {
        let mut fs = writable(two_groups());
        fs.create_file(b"/target.bin", data).unwrap();
        fs.end_writes().unwrap();
        fs.into_device().image().to_vec()
    }

    #[test]
    fn a_crash_while_deleting_leaves_the_file_whole_or_gone() {
        // The entry merges into the one before it.
        let old = pattern(15_000);
        let base = with_target(&old);
        check_change_crashes(&base, &old, None, |fs| {
            fs.delete_file(b"/target.bin").unwrap();
        });

        // The entry is the first of its block and becomes unused.
        let mut fs = writable(two_groups());
        let mut filler = 0;
        while fs.read_inode(ROOT_INODE).unwrap().size == 1024 {
            let path = std::format!("/filler-{filler:03}-{}", "x".repeat(60));
            fs.create_file(path.as_bytes(), b"").unwrap();
            filler += 1;
        }
        // The last filler opened the second block; swap it for the target.
        let last = std::format!("/filler-{:03}-{}", filler - 1, "x".repeat(60));
        fs.delete_file(last.as_bytes()).unwrap();
        fs.create_file(b"/target.bin", &old).unwrap();
        fs.end_writes().unwrap();
        let base = fs.into_device().image().to_vec();
        let second = inode_field(&base, ROOT_INODE, 44) as usize * 1024;
        assert_eq!(&base[second + 8..second + 18], b"target.bin");
        check_change_crashes(&base, &old, None, |fs| {
            fs.delete_file(b"/target.bin").unwrap();
        });
    }

    #[test]
    fn a_crash_while_replacing_leaves_the_old_or_new_contents() {
        let old = pattern(15_000);
        let base = with_target(&old);
        let new: Vec<u8> = pattern(2000).into_iter().map(|b| !b).collect();
        check_change_crashes(&base, &old, Some(&new), |fs| {
            fs.replace_file(b"/target.bin", &new).unwrap();
        });
        check_change_crashes(&base, &old, Some(b""), |fs| {
            fs.replace_file(b"/target.bin", b"").unwrap();
        });
    }

    // ---- Folders ----

    fn links_of(fs: &mut Ext2FileSystem<Disk>, number: u32) -> u16 {
        let at = fs.inode_offset(number).unwrap();
        fs.read_u16(at + INODE_LINKS as u64).unwrap()
    }

    fn kind_of(fs: &mut Ext2FileSystem<Disk>, path: &[u8]) -> Result<NodeKind, FsError> {
        fs.lookup(path).map(|node| node.kind)
    }

    #[test]
    fn creates_and_deletes_folders() {
        let mut image = Image::new(1024, 2048);
        image.add_file(ROOT_INODE, b"a.txt", &pattern(3000));
        let docs = image.add_dir(ROOT_INODE, b"docs");
        let original = image.finish();
        let dirs_before = descriptor(&original, 0, GD_USED_DIRS);

        let mut fs = writable(original.clone());
        fs.create_dir(b"/new").unwrap();
        fs.create_dir(b"/new/inner").unwrap();
        fs.create_file(b"/new/inner/x.txt", &pattern(5000)).unwrap();
        fs.create_dir(b"/docs/sub").unwrap();
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert_eq!(state(&bytes), STATE_VALID);
        assert!(counts_match(&bytes));
        assert_eq!(descriptor(&bytes, 0, GD_USED_DIRS), dirs_before + 3);

        let mut fs = reopen(&bytes);
        assert_eq!(kind_of(&mut fs, b"/new"), Ok(NodeKind::Directory));
        assert_eq!(names(&mut fs, b"/new"), [b"inner".to_vec()]);
        assert_eq!(read_all(&mut fs, b"/new/inner/x.txt"), pattern(5000));
        assert_eq!(names(&mut fs, b"/docs"), [b"sub".to_vec()]);
        assert!(names(&mut fs, b"/docs/sub").is_empty());
        let new = fs.lookup(b"/new").unwrap().id as u32;
        let inner = fs.lookup(b"/new/inner").unwrap().id as u32;
        let sub = fs.lookup(b"/docs/sub").unwrap().id as u32;
        // Root: ".", "..", docs and new; new: its entry, "." and inner's "..".
        assert_eq!(links_of(&mut fs, ROOT_INODE), 4);
        assert_eq!(links_of(&mut fs, new), 3);
        assert_eq!(links_of(&mut fs, inner), 2);
        assert_eq!(links_of(&mut fs, docs), 3);
        assert_eq!(inode_field(&bytes, sub, 0) & 0xFFFF, 0x41ED);
        assert_eq!(inode_field(&bytes, sub, 4), 1024);
        assert_eq!(inode_field(&bytes, sub, 28), 2);
        // One block: "." naming itself, ".." naming the parent and taking
        // the rest of the block, both typed as directories.
        let block = dir_block(&bytes, sub, 0);
        assert_eq!(le_u32(block, 0), sub);
        assert_eq!(le_u16(block, 4), 12);
        assert_eq!(&block[6..9], &[1, FT_DIR, b'.']);
        assert_eq!(le_u32(block, 12), docs);
        assert_eq!(le_u16(block, 16), 1012);
        assert_eq!(&block[18..22], &[2, FT_DIR, b'.', b'.']);
        assert!(block[24..].iter().all(|&b| b == 0));
        // The parent's entry for the folder is typed as a directory too.
        let root = dir_block(&bytes, ROOT_INODE, 0);
        let at = root.windows(3).position(|w| w == b"new").unwrap() - 8;
        assert_eq!(root[at + 7], FT_DIR);

        let mut fs = writable(bytes);
        assert_eq!(fs.delete_dir(b"/new"), Err(FsError::NotEmpty));
        assert_eq!(fs.delete_dir(b"/new/inner"), Err(FsError::NotEmpty));
        fs.delete_file(b"/new/inner/x.txt").unwrap();
        fs.delete_dir(b"/new/inner").unwrap();
        fs.delete_dir(b"/new").unwrap();
        fs.delete_dir(b"/docs/sub").unwrap();
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert!(counts_match(&bytes));
        assert_eq!(free_totals(&bytes), free_totals(&original));
        assert_eq!(descriptor(&bytes, 0, GD_USED_DIRS), dirs_before);
        let mut fs = reopen(&bytes);
        assert_eq!(names(&mut fs, b"/"), [b"a.txt".to_vec(), b"docs".to_vec()]);
        assert!(names(&mut fs, b"/docs").is_empty());
        assert_eq!(links_of(&mut fs, ROOT_INODE), 3);
        assert_eq!(links_of(&mut fs, docs), 2);
        assert_eq!(fs.lookup(b"/new"), Err(FsError::NotFound));
        // The erased inodes are all zero.
        assert_eq!(inode_field(&bytes, new, 0), 0);
        assert_eq!(inode_field(&bytes, inner, 40), 0);

        // An emptied folder can go too, and a folder can be made again.
        let mut fs = writable(bytes);
        fs.delete_dir(b"/docs").unwrap();
        fs.create_dir(b"/docs").unwrap();
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert!(counts_match(&bytes));
        let mut fs = reopen(&bytes);
        assert_eq!(kind_of(&mut fs, b"/docs"), Ok(NodeKind::Directory));
        assert_eq!(links_of(&mut fs, ROOT_INODE), 3);
    }

    #[test]
    fn untyped_volumes_get_untyped_folder_entries() {
        let original = Image::with(1024, 512, 256, false).finish();
        let mut fs = writable(original);
        fs.create_dir(b"/plain").unwrap();
        fs.create_file(b"/plain/f", b"hi").unwrap();
        fs.end_writes().unwrap();
        let bytes = fs.into_device().image().to_vec();
        assert!(counts_match(&bytes));
        let mut fs = reopen(&bytes);
        assert_eq!(read_all(&mut fs, b"/plain/f"), b"hi");
        let plain = fs.lookup(b"/plain").unwrap().id as u32;
        let at = fs.inode_offset(plain).unwrap();
        let first = u64::from(fs.read_u32(at + INODE_BLOCKS).unwrap());
        let start = fs.block_offset(first).unwrap();
        // Untyped entries keep a 16-bit name length.
        assert_eq!(fs.read_u16(start + 6).unwrap(), 1);
        assert_eq!(fs.read_u16(start + 18).unwrap(), 2);
        // 256-byte inodes: the part past the first 128 bytes is zeroed.
        let mut tail = [0xAAu8; 128];
        fs.read_bytes(at + 128, &mut tail).unwrap();
        assert!(tail.iter().all(|&b| b == 0));
    }

    #[test]
    fn refuses_bad_folder_changes_without_writing() {
        let mut image = Image::new(1024, 512);
        image.add_file(ROOT_INODE, b"a.txt", &pattern(3000));
        image.add_symlink(ROOT_INODE, b"link");
        let full = image.add_dir(ROOT_INODE, b"full");
        image.add_file(full, b"inside", b"data");
        let flagged = |image: &mut Image, name: &[u8], field: usize, value: u32| {
            let number = image.add_dir(ROOT_INODE, name);
            put_u32(image.inode_bytes(number), field, value);
        };
        flagged(&mut image, b"frozen", 32, INODE_FLAG_IMMUTABLE);
        flagged(&mut image, b"append", 32, INODE_FLAG_APPEND_ONLY);
        flagged(&mut image, b"xattr", INODE_FILE_ACL, 300);
        let wrong_parent = image.add_dir(ROOT_INODE, b"wrongparent");
        let no_dot = image.add_dir(ROOT_INODE, b"nodot");
        let extra_link = image.add_dir(ROOT_INODE, b"extralink");
        image.link(ROOT_INODE, ROOT_INODE, b"loop", FT_DIR);
        let mut original = image.finish();
        let block = |bytes: &[u8], dir: u32| inode_field(bytes, dir, 40) as usize * 1024;
        let at = block(&original, wrong_parent);
        put_u32(&mut original, at + 12, 11);
        let at = block(&original, no_dot);
        put_u32(&mut original, at, 0);
        let at = (2 * 1024 + 8) as usize;
        let table = le_u32(&original, at) as usize * 1024;
        put_u16(
            &mut original,
            table + (extra_link as usize - 1) * 128 + 26,
            3,
        );

        let mut fs = recording(original.clone());
        assert_eq!(fs.create_dir(b"/x"), Err(FsError::ReadOnly));
        assert_eq!(fs.delete_dir(b"/full"), Err(FsError::ReadOnly));
        fs.begin_writes().unwrap();
        let before = writes(fs.device.ops());
        let creations: [(&[u8], FsError); 8] = [
            (b"/a.txt", FsError::AlreadyExists),
            (b"/full", FsError::AlreadyExists),
            (b"/full/inside", FsError::AlreadyExists),
            (b"/missing/x", FsError::NotFound),
            (b"/a.txt/x", FsError::NotADirectory),
            (b"/bad\0name", FsError::InvalidPath),
            (b"/", FsError::InvalidPath),
            (b"/full/..", FsError::InvalidPath),
        ];
        for (path, error) in creations {
            assert_eq!(fs.create_dir(path), Err(error), "create {path:?}");
            assert!(fs.is_writable());
        }
        let deletions: [(&[u8], FsError); 14] = [
            (b"/a.txt", FsError::NotADirectory),
            (b"/link", FsError::NotADirectory),
            (b"/missing", FsError::NotFound),
            (b"/a.txt/x", FsError::NotADirectory),
            (b"/bad\0name", FsError::InvalidPath),
            (b"/", FsError::InvalidPath),
            (b"/full/..", FsError::InvalidPath),
            (b"/full", FsError::NotEmpty),
            (b"/frozen", FsError::Unsupported),
            (b"/append", FsError::Unsupported),
            (b"/xattr", FsError::Unsupported),
            (b"/wrongparent", FsError::Corrupt),
            (b"/nodot", FsError::Corrupt),
            (b"/extralink", FsError::Corrupt),
        ];
        for (path, error) in deletions {
            assert_eq!(fs.delete_dir(path), Err(error), "delete {path:?}");
            assert!(fs.is_writable());
        }
        // An entry other than "." and ".." naming the root.
        assert_eq!(fs.delete_dir(b"/loop"), Err(FsError::Corrupt));
        assert_eq!(fs.delete_file(b"/full"), Err(FsError::NotAFile));
        assert_eq!(writes(fs.device.ops()), before);
        fs.end_writes().unwrap();

        // A parent at the link limit is full.
        let mut limited = Image::new(1024, 512).finish();
        let at = (2 * 1024 + 8) as usize;
        let table = le_u32(&limited, at) as usize * 1024;
        put_u16(&mut limited, table + 128 + 26, MAX_LINKS);
        let mut fs = writable(limited);
        let before = writes(fs.device.ops());
        assert_eq!(fs.create_dir(b"/x"), Err(FsError::NoSpace));
        assert_eq!(writes(fs.device.ops()), before);
        assert!(fs.is_writable());
        // Files do not count against it.
        fs.create_file(b"/x", b"").unwrap();
    }

    /// Run `change` on `base` and check every crash state: `/target` is a
    /// folder holding nothing or is absent, both happen, the other files
    /// are untouched, and the root's link count is never below what its
    /// folders need.
    fn check_folder_crashes(
        base: &[u8],
        change: impl FnOnce(&mut Ext2FileSystem<RecordingDevice>),
    ) {
        let mut fs = writable(base.to_vec());
        change(&mut fs);
        fs.end_writes().unwrap();
        let device = fs.into_device();
        assert!(counts_match(device.image()));
        let (mut there, mut gone) = (0, 0);
        let checked = for_each_crash_state(base, device.ops(), 1 << 12, |_, image| {
            assert_eq!(state(image) & STATE_ERROR, 0);
            if state(image) & STATE_VALID != 0 {
                assert!(counts_match(image));
            }
            let mut fs = reopen(image);
            assert_eq!(read_all(&mut fs, b"/a.txt"), pattern(3000));
            assert_eq!(read_all(&mut fs, b"/docs/b.bin"), pattern(20_000));
            match kind_of(&mut fs, b"/target") {
                Ok(NodeKind::Directory) => {
                    assert!(names(&mut fs, b"/target").is_empty());
                    there += 1;
                }
                Err(FsError::NotFound) => gone += 1,
                other => panic!("{other:?}"),
            }
            let folders = list(&mut fs, b"/")
                .iter()
                .filter(|entry| entry.1 == NodeKind::Directory)
                .count();
            assert!(usize::from(links_of(&mut fs, ROOT_INODE)) >= 2 + folders);
        });
        assert!(checked > 0 && there > 0 && gone > 0);
    }

    #[test]
    fn a_crash_while_creating_a_folder_leaves_it_absent_or_empty() {
        // Room in the root's block.
        let original = two_groups();
        check_folder_crashes(&original, |fs| fs.create_dir(b"/target").unwrap());

        // A full root block: the root grows by a block first.
        let mut fs = writable(original);
        // Long names fill the spare room with few inodes, the last one
        // exactly.
        for filler in b'a'.. {
            let root = fs.read_inode(ROOT_INODE).unwrap();
            if fs.find_slot(&root, b"target").unwrap() == Slot::Append {
                break;
            }
            let mut spare = 0;
            let mut position = 0;
            while position < root.size {
                let entry = fs.dir_entry(&root, position).unwrap();
                spare = spare.max(entry.record - entry_len(entry.name_len));
                position += entry.record;
            }
            let mut path = vec![b'/'];
            path.resize(1 + (spare as usize - 8).min(248), filler);
            fs.create_file(&path, b"").unwrap();
        }
        fs.end_writes().unwrap();
        let full = fs.into_device().image().to_vec();
        assert_eq!(inode_field(&full, ROOT_INODE, 4), 1024);
        check_folder_crashes(&full, |fs| fs.create_dir(b"/target").unwrap());
    }

    #[test]
    fn a_crash_while_deleting_a_folder_leaves_it_there_or_gone() {
        let mut fs = writable(two_groups());
        fs.create_dir(b"/target").unwrap();
        fs.end_writes().unwrap();
        let base = fs.into_device().image().to_vec();
        check_folder_crashes(&base, |fs| fs.delete_dir(b"/target").unwrap());
    }
}
