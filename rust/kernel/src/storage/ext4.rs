//! Read-only ext4 reader, which also reads ext2 and ext3.
//!
//! Mounts an ext2, ext3 or ext4 volume from any 512-byte-block
//! [`BlockDevice`] and implements [`FileSystem`]. It never writes: there is
//! no write path in this module at all. The writable ext2 driver lives in
//! `ext2.rs` and stays limited to what it can keep safe; this module is the
//! one that opens Linux disks as people find them.
//!
//! Supported: block sizes from 1 to 64 KiB, revision 0 and 1 superblocks,
//! inode sizes from 128 bytes up to the block size, extent trees (up to five
//! levels, with uninitialized extents read as zeros) and the classic block
//! map, 64-bit block numbers, `flex_bg`, `meta_bg`, `bigalloc`, `huge_file`,
//! `large_dir`, typed and untyped directory entries, and hashed (htree)
//! directories, which are read linearly. With `metadata_csum` the
//! superblock, every group descriptor, inode, extent tree block and
//! directory leaf block used is checked against its CRC32C checksum before
//! anything in it is trusted; with the older `gdt_csum` the group
//! descriptors are checked with CRC16. Hashed directories' index blocks are
//! recognised by their layout and skipped; their own checksums are not
//! checked, since the linear walk never follows them.
//!
//! A volume Linux did not unmount cleanly is read as Linux would see it
//! after replaying its journal: the committed changes in the journal are
//! read in place of the blocks they replace, in memory only (see
//! [`journal`]). A journal that is damaged is refused as
//! [`FsError::NeedsCheck`], and one using features the replay does not
//! know as [`FsError::Unsupported`].
//!
//! Small files, directories and links kept inside their inode
//! (`inline_data`) are read: their bytes, or a directory's entries after
//! its parent's number, start in `i_block` and continue in the inode's
//! `system.data` extended attribute. Encrypted files, directories and
//! links (`fscrypt`) are listed but refused as [`FsError::Unsupported`]
//! when read or followed, since their contents and names need keys the
//! reader does not have; [`Ext4FileSystem::is_encrypted`] tells that
//! case apart.
//!
//! Refused when mounting: compression, an external journal device,
//! multi-mount protection and Lustre's `dirdata` ([`FsError::Unsupported`]).
//! Symbolic links are listed and read, whether their target is kept in the
//! inode ("fast" links, shorter than 60 bytes) or in a data block;
//! [`FileSystem::lookup`] follows them. Devices, pipes and sockets are
//! skipped. Names are compared exactly, as ext4 stores them, also in
//! case-folded directories.
//!
//! Everything read from the disk is untrusted: the superblock is checked
//! against the device size, every block and inode number is range-checked,
//! every extent and index entry must be in order and inside the volume, and
//! every directory entry must stay inside its block. A directory entry that
//! names an inode outside the used part of its group's table, or a free
//! inode, is corruption. Directory walks advance at least twelve bytes per
//! entry and the extent tree at most five levels, so every walk ends. The
//! reader allocates nothing and keeps one 512-byte sector cache, plus about
//! 2.3 KiB of journal state that is used only when a journal is replayed.

use super::block::BlockDevice;
use super::fs::{DirCursor, DirEntry, FileSystem, FsError, MAX_NAME_LEN, Node, NodeKind};

mod journal;

const SECTOR_SIZE: usize = 512;
/// Most sectors read straight into a caller's buffer in one request.
const MAX_TRANSFER_SECTORS: usize = 128;

const SUPERBLOCK_OFFSET: u64 = 1024;
const SUPERBLOCK_LEN: usize = 1024;
const MAGIC: u16 = 0xEF53;
const ROOT_INODE: u32 = 2;
/// Largest block size: 1 KiB << 6.
const MAX_LOG_BLOCK_SIZE: u32 = 6;

// Superblock fields.
const SB_INODES_COUNT: usize = 0x00;
const SB_BLOCKS_COUNT_LO: usize = 0x04;
const SB_FIRST_DATA_BLOCK: usize = 0x14;
const SB_LOG_BLOCK_SIZE: usize = 0x18;
const SB_LOG_CLUSTER_SIZE: usize = 0x1C;
const SB_BLOCKS_PER_GROUP: usize = 0x20;
const SB_CLUSTERS_PER_GROUP: usize = 0x24;
const SB_INODES_PER_GROUP: usize = 0x28;
const SB_MAGIC: usize = 0x38;
const SB_STATE: usize = 0x3A;
const SB_REV_LEVEL: usize = 0x4C;
const SB_INODE_SIZE: usize = 0x58;
const SB_FEATURE_COMPAT: usize = 0x5C;
const SB_FEATURE_INCOMPAT: usize = 0x60;
const SB_FEATURE_RO_COMPAT: usize = 0x64;
const SB_UUID: usize = 0x68;
const SB_DESC_SIZE: usize = 0xFE;
const SB_JOURNAL_INUM: usize = 0xE0;
const SB_FIRST_META_BG: usize = 0x104;
const SB_BLOCKS_COUNT_HI: usize = 0x150;
const SB_CHECKSUM_TYPE: usize = 0x175;
const SB_BACKUP_BGS: usize = 0x24C;
const SB_CHECKSUM_SEED: usize = 0x270;
const SB_CHECKSUM: usize = 0x3FC;

const STATE_VALID: u16 = 0x0001;
const STATE_ERROR: u16 = 0x0002;
const CHECKSUM_TYPE_CRC32C: u8 = 1;

const COMPAT_HAS_JOURNAL: u32 = 0x0004;
const COMPAT_SPARSE_SUPER2: u32 = 0x0200;

const INCOMPAT_COMPRESSION: u32 = 0x0001;
const INCOMPAT_FILETYPE: u32 = 0x0002;
const INCOMPAT_RECOVER: u32 = 0x0004;
const INCOMPAT_JOURNAL_DEV: u32 = 0x0008;
const INCOMPAT_META_BG: u32 = 0x0010;
const INCOMPAT_EXTENTS: u32 = 0x0040;
const INCOMPAT_64BIT: u32 = 0x0080;
const INCOMPAT_MMP: u32 = 0x0100;
const INCOMPAT_FLEX_BG: u32 = 0x0200;
const INCOMPAT_EA_INODE: u32 = 0x0400;
const INCOMPAT_DIRDATA: u32 = 0x1000;
const INCOMPAT_CSUM_SEED: u32 = 0x2000;
const INCOMPAT_LARGEDIR: u32 = 0x4000;
const INCOMPAT_INLINE_DATA: u32 = 0x8000;
const INCOMPAT_ENCRYPT: u32 = 0x1_0000;
const INCOMPAT_CASEFOLD: u32 = 0x2_0000;
/// Incompatible features this reader understands. The others named above
/// are refused; any bit not named at all is refused too.
const INCOMPAT_READABLE: u32 = INCOMPAT_FILETYPE
    | INCOMPAT_META_BG
    | INCOMPAT_EXTENTS
    | INCOMPAT_64BIT
    | INCOMPAT_FLEX_BG
    | INCOMPAT_EA_INODE
    | INCOMPAT_CSUM_SEED
    | INCOMPAT_LARGEDIR
    | INCOMPAT_INLINE_DATA
    | INCOMPAT_ENCRYPT
    | INCOMPAT_CASEFOLD;
const _: () = assert!(
    INCOMPAT_READABLE
        & (INCOMPAT_COMPRESSION
            | INCOMPAT_RECOVER
            | INCOMPAT_JOURNAL_DEV
            | INCOMPAT_MMP
            | INCOMPAT_DIRDATA)
        == 0
);

// Read-only-compatible features only matter to writers, except these,
// which change how metadata is checked or laid out.
const RO_COMPAT_SPARSE_SUPER: u32 = 0x0001;
const RO_COMPAT_GDT_CSUM: u32 = 0x0010;
const RO_COMPAT_BIGALLOC: u32 = 0x0200;
const RO_COMPAT_METADATA_CSUM: u32 = 0x0400;

// Group descriptor fields.
const GD_INODE_TABLE_LO: usize = 0x08;
const GD_FLAGS: usize = 0x12;
const GD_ITABLE_UNUSED_LO: usize = 0x1C;
const GD_CHECKSUM: u64 = 0x1E;
const GD_INODE_TABLE_HI: usize = 0x28;
const GD_ITABLE_UNUSED_HI: usize = 0x32;
const GD_SIZE_32: u64 = 32;
const GD_SIZE_64_MIN: u64 = 64;
const GD_SIZE_MAX: u64 = 1024;
const GD_HEAD_LEN: usize = 0x34;
const BG_INODE_UNINIT: u16 = 0x0001;

// Inode fields.
const I_MODE: usize = 0x00;
const I_SIZE_LO: usize = 0x04;
const I_FLAGS: usize = 0x20;
const I_BLOCK: usize = 0x28;
const I_BLOCK_LEN: usize = 60;
const I_GENERATION: usize = 0x64;
const I_SIZE_HIGH: usize = 0x6C;
const I_CHECKSUM_LO: u64 = 0x7C;
const I_EXTRA_ISIZE: usize = 0x80;
const I_CHECKSUM_HI: u64 = 0x82;
const GOOD_OLD_INODE_SIZE: u64 = 128;
/// Bytes of an inode the reader looks at: the classic 128, the extra size
/// and the upper half of the checksum.
const INODE_HEAD_LEN: usize = 0x84;

const MODE_TYPE_MASK: u16 = 0xF000;
const MODE_DIRECTORY: u16 = 0x4000;
const MODE_REGULAR: u16 = 0x8000;
const MODE_SYMLINK: u16 = 0xA000;
/// Longest symbolic link target Linux writes (`PATH_MAX` less the NUL).
const MAX_LINK_TARGET: u64 = 4095;

const INODE_FLAG_ENCRYPT: u32 = 0x0000_0800;
const INODE_FLAG_INDEX: u32 = 0x0000_1000;
const INODE_FLAG_EXTENTS: u32 = 0x0008_0000;
const INODE_FLAG_INLINE_DATA: u32 = 0x1000_0000;
/// Inodes whose contents this reader cannot read.
const INODE_FLAGS_UNREADABLE: u32 = INODE_FLAG_ENCRYPT;

// Extended attributes kept inside the inode, after its extra fields. With
// `inline_data`, a small file's bytes (or a small directory's entries) live
// in `i_block` and continue in the value of the attribute `system.data`.
const XATTR_MAGIC: u32 = 0xEA02_0000;
const XATTR_ENTRY_LEN: u64 = 16;
const XATTR_INDEX_SYSTEM: u8 = 7;
/// An inline directory's `i_block` starts with its parent's inode number;
/// its entries follow.
const INLINE_DIR_START: u64 = 4;

// Extent trees.
const EXTENT_MAGIC: u16 = 0xF30A;
const EXTENT_HEADER_LEN: u64 = 12;
const EXTENT_ENTRY_LEN: u64 = 12;
const EXTENT_MAX_DEPTH: u16 = 5;
/// Entries that fit after the header in an inode's 60-byte `i_block`.
const EXTENT_ROOT_MAX: u16 = 4;
/// An extent longer than this is uninitialized (reads as zeros).
const EXTENT_INIT_MAX_LEN: u16 = 32_768;
/// Logical block numbers are 32 bits wide.
const LOGICAL_BLOCK_LIMIT: u64 = 1 << 32;

const DIRECT_BLOCKS: u64 = 12;

// Directory entries.
const DIRENT_HEADER_LEN: u64 = 8;
/// Smallest valid entry: header plus a one-byte name, rounded to 4.
const DIRENT_MIN_LEN: u64 = 12;
/// Size of the checksum entry at the end of a leaf block.
const DIRENT_TAIL_LEN: u64 = 12;
const DIRENT_TAIL_TYPE: u8 = 0xDE;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum InodeKind {
    File,
    Directory,
    Symlink,
    Other,
}

/// The parts of an inode the reader uses.
#[derive(Clone, Copy)]
struct Inode {
    kind: InodeKind,
    size: u64,
    flags: u32,
    /// Block map or extent tree root.
    block: [u8; I_BLOCK_LEN],
    /// Starting value for this inode's metadata checksums.
    csum_seed: u32,
    /// With `inline_data`: where on the disk the bytes after `block`
    /// continue (the value of `system.data`), and how many there are.
    inline_at: u64,
    inline_len: u64,
}

/// A stretch of a file's logical blocks that one lookup found.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct Run {
    /// First physical block, or `None` when the stretch reads as zeros.
    physical: Option<u64>,
    /// Logical blocks in the stretch, at least 1.
    blocks: u64,
}

/// Which checksum a range of the disk is fed through.
#[derive(Clone, Copy, Eq, PartialEq)]
enum Crc {
    /// CRC32C, with checksum fields read as zeros.
    C32,
    /// CRC16, with checksum fields left out.
    C16,
}

/// Where the inodes of one block group are.
#[derive(Clone, Copy)]
struct GroupInodes {
    group: u64,
    table: u64,
    /// Inodes at the start of the table that may be in use.
    used: u32,
}

/// A mounted ext2, ext3 or ext4 volume, read-only.
pub struct Ext4FileSystem<D: BlockDevice> {
    device: D,
    block_size: u64,
    block_shift: u32,
    blocks_count: u64,
    first_data_block: u64,
    blocks_per_group: u64,
    groups: u64,
    inodes_count: u32,
    inodes_per_group: u32,
    inode_size: u64,
    desc_size: u64,
    /// First block of the group descriptor table that follows the
    /// superblock.
    gdt_block: u64,
    /// First meta block group, or `u64::MAX` without `meta_bg`.
    first_meta_bg: u64,
    compat: u32,
    incompat: u32,
    ro_compat: u32,
    backup_bgs: [u32; 2],
    uuid: [u8; 16],
    /// Starting value for metadata checksums (`metadata_csum`).
    csum_seed: u32,
    metadata_csum: bool,
    /// Group descriptors carry a CRC16 (`gdt_csum` without
    /// `metadata_csum`).
    gdt_csum: bool,
    /// Directory entries carry a type byte after a one-byte name length.
    typed_entries: bool,
    /// Inodes keep the upper 32 bits of their size (revision 1).
    large_sizes: bool,
    dirty: bool,
    /// Inode holding the journal, or 0.
    journal_inum: u32,
    sector: [u8; SECTOR_SIZE],
    sector_lba: Option<u64>,
    group_cache: Option<GroupInodes>,
    /// Committed journal changes that are read in place of the blocks
    /// they replace, when Linux did not unmount the volume cleanly.
    journal: Option<journal::Journal>,
    /// The last stretch of the journal found on disk:
    /// `(first journal block, first volume block, blocks)`.
    journal_run: Option<(u32, u64, u64)>,
    /// Read the disk as it is, ignoring the journal. Set while the
    /// journal itself is read.
    raw: bool,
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

const fn crc32c_table() -> [u32; 256] {
    let mut table = [0u32; 256];
    let mut i = 0;
    while i < 256 {
        let mut crc = i as u32;
        let mut bit = 0;
        while bit < 8 {
            crc = if crc & 1 != 0 {
                (crc >> 1) ^ 0x82F6_3B78
            } else {
                crc >> 1
            };
            bit += 1;
        }
        table[i] = crc;
        i += 1;
    }
    table
}

const fn crc16_table() -> [u16; 256] {
    let mut table = [0u16; 256];
    let mut i = 0;
    while i < 256 {
        let mut crc = i as u16;
        let mut bit = 0;
        while bit < 8 {
            crc = if crc & 1 != 0 {
                (crc >> 1) ^ 0xA001
            } else {
                crc >> 1
            };
            bit += 1;
        }
        table[i] = crc;
        i += 1;
    }
    table
}

static CRC32C_TABLE: [u32; 256] = crc32c_table();
static CRC16_TABLE: [u16; 256] = crc16_table();

/// CRC32C (Castagnoli) over `bytes`, continuing from `crc`, without the
/// final inversion, as ext4 computes it.
fn crc32c(mut crc: u32, bytes: &[u8]) -> u32 {
    for &byte in bytes {
        crc = CRC32C_TABLE[((crc ^ u32::from(byte)) & 0xFF) as usize] ^ (crc >> 8);
    }
    crc
}

/// CRC16 (polynomial 0x8005, reflected) over `bytes`, continuing from
/// `crc`, as `gdt_csum` uses it.
fn crc16(mut crc: u16, bytes: &[u8]) -> u16 {
    for &byte in bytes {
        crc = CRC16_TABLE[((crc ^ u16::from(byte)) & 0xFF) as usize] ^ (crc >> 8);
    }
    crc
}

fn crc_update(kind: Crc, crc: u32, bytes: &[u8]) -> u32 {
    match kind {
        Crc::C32 => crc32c(crc, bytes),
        Crc::C16 => u32::from(crc16(crc as u16, bytes)),
    }
}

impl<D: BlockDevice> Ext4FileSystem<D> {
    /// Check the superblock and mount the volume. Reads only.
    ///
    /// A volume that Linux did not unmount cleanly has changes waiting in
    /// its journal. Those are applied in memory only (see
    /// [`journal`](self::journal)): the disk is never written, and reads
    /// see the volume as Linux would after replaying the journal.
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
        let mut fs = Self::from_superblock(device, &sb, device_bytes)?;
        if fs.incompat & INCOMPAT_RECOVER != 0 {
            // Linux did not unmount the volume cleanly.
            fs.dirty = true;
            fs.open_journal()?;
            // The journal may hold a newer superblock. Read it the way
            // everything else is read now, and start again from it.
            if fs.journal.is_some() {
                let mut replayed = [0u8; SUPERBLOCK_LEN];
                fs.read_bytes(SUPERBLOCK_OFFSET, &mut replayed)?;
                if replayed != sb {
                    let journal = fs.journal.take();
                    let mut again = Self::from_superblock(fs.device, &replayed, device_bytes)?;
                    again.journal = journal;
                    again.dirty = true;
                    fs = again;
                }
            }
        }
        if fs.read_inode(ROOT_INODE)?.kind != InodeKind::Directory {
            return Err(FsError::Corrupt);
        }
        Ok(fs)
    }

    /// Check superblock `sb` and set up a reader for it. The root
    /// directory is not checked yet, and a journal is not looked at.
    fn from_superblock(
        device: D,
        sb: &[u8; SUPERBLOCK_LEN],
        device_bytes: u64,
    ) -> Result<Self, FsError> {
        let sb = &sb[..];
        if le_u16(sb, SB_MAGIC) != MAGIC {
            return Err(FsError::NotThisFormat);
        }

        let rev_level = le_u32(sb, SB_REV_LEVEL);
        if rev_level > 1 {
            return Err(FsError::Unsupported);
        }
        // Revision 0 has no feature fields; they read as zero there.
        let (inode_size, compat, incompat, ro_compat) = if rev_level == 0 {
            (GOOD_OLD_INODE_SIZE, 0, 0, 0)
        } else {
            (
                u64::from(le_u16(sb, SB_INODE_SIZE)),
                le_u32(sb, SB_FEATURE_COMPAT),
                le_u32(sb, SB_FEATURE_INCOMPAT),
                le_u32(sb, SB_FEATURE_RO_COMPAT),
            )
        };
        if incompat & !(INCOMPAT_READABLE | INCOMPAT_RECOVER) != 0 {
            return Err(FsError::Unsupported);
        }
        let metadata_csum = ro_compat & RO_COMPAT_METADATA_CSUM != 0;
        if metadata_csum {
            if sb[SB_CHECKSUM_TYPE] != CHECKSUM_TYPE_CRC32C {
                return Err(FsError::Unsupported);
            }
            if crc32c(!0, &sb[..SB_CHECKSUM]) != le_u32(sb, SB_CHECKSUM) {
                return Err(FsError::Corrupt);
            }
        }
        let log_block_size = le_u32(sb, SB_LOG_BLOCK_SIZE);
        if log_block_size > MAX_LOG_BLOCK_SIZE {
            return Err(FsError::Unsupported);
        }
        let block_shift = 10 + log_block_size;
        let block_size = 1u64 << block_shift;
        if inode_size < GOOD_OLD_INODE_SIZE
            || !inode_size.is_power_of_two()
            || inode_size > block_size
        {
            return Err(FsError::Corrupt);
        }

        let bigalloc = ro_compat & RO_COMPAT_BIGALLOC != 0;
        let cluster_ratio_log = if bigalloc {
            le_u32(sb, SB_LOG_CLUSTER_SIZE)
                .checked_sub(log_block_size)
                .filter(|log| *log <= 16)
                .ok_or(FsError::Corrupt)?
        } else {
            0
        };

        let is_64bit = incompat & INCOMPAT_64BIT != 0;
        let desc_size = if is_64bit {
            u64::from(le_u16(sb, SB_DESC_SIZE))
        } else {
            GD_SIZE_32
        };
        if desc_size < GD_SIZE_32
            || (is_64bit && desc_size < GD_SIZE_64_MIN)
            || desc_size > GD_SIZE_MAX
            || !desc_size.is_power_of_two()
        {
            return Err(FsError::Corrupt);
        }

        let mut blocks_count = u64::from(le_u32(sb, SB_BLOCKS_COUNT_LO));
        if is_64bit {
            blocks_count |= u64::from(le_u32(sb, SB_BLOCKS_COUNT_HI)) << 32;
        }
        let first_data_block = u64::from(le_u32(sb, SB_FIRST_DATA_BLOCK));
        let blocks_per_group = u64::from(le_u32(sb, SB_BLOCKS_PER_GROUP));
        let clusters_per_group = if bigalloc {
            u64::from(le_u32(sb, SB_CLUSTERS_PER_GROUP))
        } else {
            blocks_per_group
        };
        let inodes_count = le_u32(sb, SB_INODES_COUNT);
        let inodes_per_group = le_u32(sb, SB_INODES_PER_GROUP);
        let bits_per_block = block_size * 8;
        if first_data_block != u64::from(block_size == 1024 && !bigalloc)
            || blocks_count <= first_data_block + 1
            || clusters_per_group == 0
            || clusters_per_group > bits_per_block
            || blocks_per_group != clusters_per_group << cluster_ratio_log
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

        // The descriptor table starts in the block after the superblock's.
        let gdt_block = SUPERBLOCK_OFFSET / block_size + 1;
        let descriptor_blocks = groups.div_ceil(block_size / desc_size);
        let first_meta_bg = if incompat & INCOMPAT_META_BG != 0 {
            u64::from(le_u32(sb, SB_FIRST_META_BG))
        } else {
            u64::MAX
        };
        if first_meta_bg != u64::MAX && first_meta_bg > descriptor_blocks {
            return Err(FsError::Corrupt);
        }
        if gdt_block + descriptor_blocks.min(first_meta_bg) > blocks_count {
            return Err(FsError::Corrupt);
        }

        let mut uuid = [0u8; 16];
        uuid.copy_from_slice(&sb[SB_UUID..SB_UUID + 16]);
        let csum_seed = if incompat & INCOMPAT_CSUM_SEED != 0 {
            le_u32(sb, SB_CHECKSUM_SEED)
        } else {
            crc32c(!0, &uuid)
        };
        let state = le_u16(sb, SB_STATE);

        Ok(Self {
            device,
            block_size,
            block_shift,
            blocks_count,
            first_data_block,
            blocks_per_group,
            groups,
            inodes_count,
            inodes_per_group,
            inode_size,
            desc_size,
            gdt_block,
            first_meta_bg,
            compat,
            incompat,
            ro_compat,
            backup_bgs: [le_u32(sb, SB_BACKUP_BGS), le_u32(sb, SB_BACKUP_BGS + 4)],
            uuid,
            csum_seed,
            metadata_csum,
            gdt_csum: !metadata_csum && ro_compat & RO_COMPAT_GDT_CSUM != 0,
            typed_entries: incompat & INCOMPAT_FILETYPE != 0,
            large_sizes: rev_level >= 1,
            dirty: state & STATE_VALID == 0 || state & STATE_ERROR != 0,
            journal_inum: le_u32(sb, SB_JOURNAL_INUM),
            sector: [0; SECTOR_SIZE],
            sector_lba: None,
            group_cache: None,
            journal: None,
            journal_run: None,
            raw: false,
        })
    }

    /// Block size of the volume in bytes.
    pub const fn block_size(&self) -> u64 {
        self.block_size
    }

    /// Whether the volume was not unmounted cleanly or has recorded
    /// errors. Reading still works. Without a journal to replay, the
    /// newest changes may be missing.
    pub const fn is_dirty(&self) -> bool {
        self.dirty
    }

    /// Whether changes waiting in the journal are being read in place of
    /// the blocks on the disk (the disk itself is left as it is).
    pub const fn replayed_journal(&self) -> bool {
        self.journal.is_some()
    }

    /// Whether the volume stores files in extents, the layout that makes a
    /// volume ext4 rather than ext2 or ext3.
    pub const fn uses_extents(&self) -> bool {
        self.incompat & INCOMPAT_EXTENTS != 0
    }

    /// Whether `node` is encrypted (`fscrypt`). Reading or following an
    /// encrypted node fails with [`FsError::Unsupported`]; this tells that
    /// case apart, so the reason can be shown ("this file is encrypted").
    pub fn is_encrypted(&mut self, node: &Node) -> Result<bool, FsError> {
        let number = u32::try_from(node.id).map_err(|_| FsError::Corrupt)?;
        Ok(self.read_inode(number)?.flags & INODE_FLAG_ENCRYPT != 0)
    }

    /// Give the device back.
    pub fn into_device(self) -> D {
        self.device
    }

    /// Make `lba` the cached sector.
    fn load_sector(&mut self, lba: u64) -> Result<(), FsError> {
        if self.sector_lba == Some(lba) {
            return Ok(());
        }
        self.sector_lba = None;
        // Finding the source may read the journal through the cache.
        let (source, _, escaped) = self.source_run(lba, 1)?;
        self.device.read_blocks(source, 1, &mut self.sector)?;
        if escaped {
            journal::restore_magic(&mut self.sector);
        }
        self.sector_lba = Some(lba);
        Ok(())
    }

    /// Copy `out.len()` bytes from byte `offset` of the device. Whole
    /// aligned sectors go straight into `out`; the rest goes through the
    /// sector cache.
    fn read_bytes(&mut self, mut offset: u64, out: &mut [u8]) -> Result<(), FsError> {
        let mut done = 0;
        while done < out.len() {
            let lba = offset / SECTOR_SIZE as u64;
            let within = (offset % SECTOR_SIZE as u64) as usize;
            let left = out.len() - done;
            if within == 0 && left >= SECTOR_SIZE && self.sector_lba != Some(lba) {
                let wanted = (left / SECTOR_SIZE).min(MAX_TRANSFER_SECTORS);
                let (source, sectors, escaped) = self.source_run(lba, wanted)?;
                let bytes = sectors * SECTOR_SIZE;
                let chunk = &mut out[done..done + bytes];
                self.device.read_blocks(source, sectors as u32, chunk)?;
                if escaped {
                    journal::restore_magic(chunk);
                }
                done += bytes;
                offset += bytes as u64;
                continue;
            }
            self.load_sector(lba)?;
            let count = (SECTOR_SIZE - within).min(left);
            out[done..done + count].copy_from_slice(&self.sector[within..within + count]);
            done += count;
            offset += count as u64;
        }
        Ok(())
    }

    /// Feed `len` bytes from byte `offset` of the device through a
    /// checksum. Bytes inside `field` (an absolute offset and length) read
    /// as zeros for CRC32C and are left out for CRC16.
    fn checksum(
        &mut self,
        kind: Crc,
        mut crc: u32,
        offset: u64,
        len: u64,
        field: Option<(u64, u64)>,
    ) -> Result<u32, FsError> {
        const ZEROS: [u8; 8] = [0; 8];
        let (field_start, field_end) = field.map_or((0, 0), |(start, len)| (start, start + len));
        let end = offset + len;
        let mut position = offset;
        while position < end {
            let lba = position / SECTOR_SIZE as u64;
            self.load_sector(lba)?;
            let sector_start = lba * SECTOR_SIZE as u64;
            let chunk_end = (sector_start + SECTOR_SIZE as u64).min(end);
            while position < chunk_end {
                if position >= field_start && position < field_end {
                    let stop = field_end.min(chunk_end);
                    let count = (stop - position) as usize;
                    if kind == Crc::C32 {
                        let mut left = count;
                        while left > 0 {
                            let take = left.min(ZEROS.len());
                            crc = crc32c(crc, &ZEROS[..take]);
                            left -= take;
                        }
                    }
                    position = stop;
                } else {
                    let stop = if position < field_start {
                        field_start.min(chunk_end)
                    } else {
                        chunk_end
                    };
                    let from = (position - sector_start) as usize;
                    let to = (stop - sector_start) as usize;
                    crc = crc_update(kind, crc, &self.sector[from..to]);
                    position = stop;
                }
            }
        }
        Ok(crc)
    }

    /// Byte offset of a block that must lie inside the volume.
    fn block_offset(&self, block: u64) -> Result<u64, FsError> {
        if block >= self.blocks_count {
            return Err(FsError::Corrupt);
        }
        // `blocks_count * block_size` was checked at mount, so this fits.
        Ok(block << self.block_shift)
    }

    /// Whether data may live in blocks `start..start + count`: past the
    /// first data block and inside the volume.
    fn data_blocks_valid(&self, start: u64, count: u64) -> bool {
        start > self.first_data_block
            && start
                .checked_add(count)
                .is_some_and(|end| end <= self.blocks_count)
    }

    /// Whether block group `group` holds a copy of the superblock.
    fn has_super(&self, group: u64) -> bool {
        if group == 0 {
            return true;
        }
        if self.compat & COMPAT_SPARSE_SUPER2 != 0 {
            return self
                .backup_bgs
                .iter()
                .any(|&backup| u64::from(backup) == group);
        }
        if group <= 1 || self.ro_compat & RO_COMPAT_SPARSE_SUPER == 0 {
            return true;
        }
        if group.is_multiple_of(2) {
            return false;
        }
        [3u64, 5, 7].iter().any(|&base| {
            let mut power = base;
            while power < group {
                power *= base;
            }
            power == group
        })
    }

    /// Byte offset of group `group`'s descriptor.
    fn descriptor_offset(&self, group: u64) -> Result<u64, FsError> {
        let per_block = self.block_size / self.desc_size;
        let index = group / per_block;
        let block = if index >= self.first_meta_bg {
            // With `meta_bg`, each run of `per_block` groups keeps its
            // descriptors in the first block group of the run, right after
            // that group's superblock copy if it has one.
            let first = index * per_block;
            self.first_data_block + first * self.blocks_per_group + u64::from(self.has_super(first))
        } else {
            self.gdt_block + index
        };
        Ok(self.block_offset(block)? + (group % per_block) * self.desc_size)
    }

    /// Read and check group `group`'s descriptor, and say where its inodes
    /// are.
    fn group_inodes(&mut self, group: u64) -> Result<GroupInodes, FsError> {
        if let Some(cached) = self.group_cache
            && cached.group == group
        {
            return Ok(cached);
        }
        if group >= self.groups {
            return Err(FsError::Corrupt);
        }
        let at = self.descriptor_offset(group)?;
        let mut gd = [0u8; GD_HEAD_LEN];
        let head = (self.desc_size as usize).min(GD_HEAD_LEN);
        self.read_bytes(at, &mut gd[..head])?;
        let group_le = (group as u32).to_le_bytes();
        let checksum_field = Some((at + GD_CHECKSUM, 2));
        let expected = if self.metadata_csum {
            let crc = crc32c(self.csum_seed, &group_le);
            Some(self.checksum(Crc::C32, crc, at, self.desc_size, checksum_field)? & 0xFFFF)
        } else if self.gdt_csum {
            let crc = u32::from(crc16(crc16(!0, &self.uuid), &group_le));
            Some(self.checksum(Crc::C16, crc, at, self.desc_size, checksum_field)?)
        } else {
            None
        };
        if let Some(expected) = expected
            && expected != u32::from(le_u16(&gd, GD_CHECKSUM as usize))
        {
            return Err(FsError::Corrupt);
        }

        let wide = self.desc_size >= GD_SIZE_64_MIN;
        let mut table = u64::from(le_u32(&gd, GD_INODE_TABLE_LO));
        if wide {
            table |= u64::from(le_u32(&gd, GD_INODE_TABLE_HI)) << 32;
        }
        let table_blocks =
            (u64::from(self.inodes_per_group) * self.inode_size).div_ceil(self.block_size);
        if !self.data_blocks_valid(table, table_blocks) {
            return Err(FsError::Corrupt);
        }
        // Without descriptor checksums the flags and the unused count are
        // not kept up to date, so every inode of the table may be in use.
        let mut used = self.inodes_per_group;
        if expected.is_some() {
            if le_u16(&gd, GD_FLAGS) & BG_INODE_UNINIT != 0 {
                used = 0;
            } else {
                let mut unused = u32::from(le_u16(&gd, GD_ITABLE_UNUSED_LO));
                if wide {
                    unused |= u32::from(le_u16(&gd, GD_ITABLE_UNUSED_HI)) << 16;
                }
                used = self
                    .inodes_per_group
                    .checked_sub(unused)
                    .ok_or(FsError::Corrupt)?;
            }
        }
        let found = GroupInodes { group, table, used };
        self.group_cache = Some(found);
        Ok(found)
    }

    fn read_inode(&mut self, number: u32) -> Result<Inode, FsError> {
        if number == 0 || number > self.inodes_count {
            return Err(FsError::Corrupt);
        }
        let group = u64::from((number - 1) / self.inodes_per_group);
        let index = (number - 1) % self.inodes_per_group;
        let inodes = self.group_inodes(group)?;
        if index >= inodes.used {
            return Err(FsError::Corrupt);
        }
        let at = (inodes.table << self.block_shift) + u64::from(index) * self.inode_size;
        let mut raw = [0u8; INODE_HEAD_LEN];
        let head = (self.inode_size as usize).min(INODE_HEAD_LEN);
        self.read_bytes(at, &mut raw[..head])?;

        let mode = le_u16(&raw, I_MODE);
        if mode == 0 {
            // A directory entry names a free inode.
            return Err(FsError::Corrupt);
        }
        let extra_isize = if self.inode_size > GOOD_OLD_INODE_SIZE {
            u64::from(le_u16(&raw, I_EXTRA_ISIZE))
        } else {
            0
        };
        if GOOD_OLD_INODE_SIZE + extra_isize > self.inode_size || !extra_isize.is_multiple_of(4) {
            return Err(FsError::Corrupt);
        }

        let mut csum_seed = 0;
        if self.metadata_csum {
            csum_seed = crc32c(
                crc32c(self.csum_seed, &number.to_le_bytes()),
                &raw[I_GENERATION..I_GENERATION + 4],
            );
            let crc = self.checksum(
                Crc::C32,
                csum_seed,
                at,
                GOOD_OLD_INODE_SIZE,
                Some((at + I_CHECKSUM_LO, 2)),
            )?;
            // The upper half exists only when the extra fields reach it.
            let has_hi = extra_isize >= I_CHECKSUM_HI + 2 - GOOD_OLD_INODE_SIZE;
            let crc = if self.inode_size > GOOD_OLD_INODE_SIZE {
                let field = has_hi.then_some((at + I_CHECKSUM_HI, 2));
                self.checksum(
                    Crc::C32,
                    crc,
                    at + GOOD_OLD_INODE_SIZE,
                    self.inode_size - GOOD_OLD_INODE_SIZE,
                    field,
                )?
            } else {
                crc
            };
            let mut stored = u32::from(le_u16(&raw, I_CHECKSUM_LO as usize));
            let mut computed = crc;
            if has_hi {
                stored |= u32::from(le_u16(&raw, I_CHECKSUM_HI as usize)) << 16;
            } else {
                computed &= 0xFFFF;
            }
            if stored != computed {
                return Err(FsError::Corrupt);
            }
        }

        let kind = match mode & MODE_TYPE_MASK {
            MODE_DIRECTORY => InodeKind::Directory,
            MODE_REGULAR => InodeKind::File,
            MODE_SYMLINK => InodeKind::Symlink,
            _ => InodeKind::Other,
        };
        let mut size = u64::from(le_u32(&raw, I_SIZE_LO));
        let wide_size = match kind {
            InodeKind::File => self.large_sizes,
            InodeKind::Directory => self.incompat & INCOMPAT_LARGEDIR != 0,
            InodeKind::Symlink | InodeKind::Other => false,
        };
        if wide_size {
            size |= u64::from(le_u32(&raw, I_SIZE_HIGH)) << 32;
        }
        let mut block = [0u8; I_BLOCK_LEN];
        block.copy_from_slice(&raw[I_BLOCK..I_BLOCK + I_BLOCK_LEN]);
        let flags = le_u32(&raw, I_FLAGS);
        let (inline_at, inline_len) = if flags & INODE_FLAG_INLINE_DATA != 0 {
            if self.incompat & INCOMPAT_INLINE_DATA == 0 {
                return Err(FsError::Corrupt);
            }
            let extra_start = at + GOOD_OLD_INODE_SIZE + extra_isize;
            self.inline_value(extra_start, at + self.inode_size)?
        } else {
            (0, 0)
        };
        Ok(Inode {
            kind,
            size,
            flags,
            block,
            csum_seed,
            inline_at,
            inline_len,
        })
    }

    /// Find the value of `system.data` among the extended attributes kept
    /// in an inode, between byte `start` and byte `end` of the disk. Returns
    /// where it is and its length; `(0, 0)` when the inode keeps none.
    fn inline_value(&mut self, start: u64, end: u64) -> Result<(u64, u64), FsError> {
        let mut magic = [0u8; 4];
        if start + 4 > end {
            return Ok((0, 0));
        }
        self.read_bytes(start, &mut magic)?;
        if le_u32(&magic, 0) != XATTR_MAGIC {
            return Ok((0, 0));
        }
        // Values are placed relative to the first entry.
        let first = start + 4;
        let mut at = first;
        let mut found = (0, 0);
        loop {
            if at + 4 > end {
                return Err(FsError::Corrupt);
            }
            let mut entry = [0u8; XATTR_ENTRY_LEN as usize];
            self.read_bytes(at, &mut entry[..4])?;
            if le_u32(&entry, 0) == 0 {
                return Ok(found);
            }
            if at + XATTR_ENTRY_LEN > end {
                return Err(FsError::Corrupt);
            }
            self.read_bytes(at, &mut entry)?;
            let name_len = u64::from(entry[0]);
            let entry_len = (XATTR_ENTRY_LEN + name_len + 3) & !3;
            if at + entry_len > end {
                return Err(FsError::Corrupt);
            }
            let mut name = [0u8; 4];
            if entry[1] == XATTR_INDEX_SYSTEM && name_len == 4 {
                self.read_bytes(at + XATTR_ENTRY_LEN, &mut name)?;
            }
            if &name == b"data" {
                let value_at = first + u64::from(le_u16(&entry, 2));
                let value_len = u64::from(le_u32(&entry, 8));
                // A value kept in an inode of its own is not allowed here.
                if le_u32(&entry, 4) != 0 || value_at + value_len > end {
                    return Err(FsError::Corrupt);
                }
                found = (value_at, value_len);
            }
            at += entry_len;
        }
    }

    /// Copy bytes of an inline inode, `offset` counting from the start of
    /// `i_block` and running on into the inode's `system.data` value.
    fn read_inline(&mut self, inode: &Inode, offset: u64, out: &mut [u8]) -> Result<(), FsError> {
        let end = offset
            .checked_add(out.len() as u64)
            .ok_or(FsError::Corrupt)?;
        if end > I_BLOCK_LEN as u64 + inode.inline_len {
            return Err(FsError::Corrupt);
        }
        let mut done = 0;
        let mut position = offset;
        if position < I_BLOCK_LEN as u64 {
            let count = ((I_BLOCK_LEN as u64 - position) as usize).min(out.len());
            let from = position as usize;
            out[..count].copy_from_slice(&inode.block[from..from + count]);
            done = count;
            position += count as u64;
        }
        if done < out.len() {
            let at = inode.inline_at + (position - I_BLOCK_LEN as u64);
            self.read_bytes(at, &mut out[done..])?;
        }
        Ok(())
    }

    /// Find the stretch of `inode`'s blocks that starts at `logical`.
    fn map(&mut self, inode: &Inode, logical: u64) -> Result<Run, FsError> {
        if inode.flags & INODE_FLAG_EXTENTS != 0 {
            self.map_extent(inode, logical)
        } else {
            self.map_indirect(inode, logical)
        }
    }

    /// Entry `index` (or the header, for `None`) of an extent tree node,
    /// either the inode's root or the block at byte `node`.
    fn extent_entry(
        &mut self,
        inode: &Inode,
        node: Option<u64>,
        index: Option<u64>,
    ) -> Result<[u8; 12], FsError> {
        let offset = index.map_or(0, |i| EXTENT_HEADER_LEN + i * EXTENT_ENTRY_LEN);
        let mut entry = [0u8; 12];
        match node {
            None => {
                let at = offset as usize;
                entry.copy_from_slice(&inode.block[at..at + 12]);
            }
            Some(base) => self.read_bytes(base + offset, &mut entry)?,
        }
        Ok(entry)
    }

    fn map_extent(&mut self, inode: &Inode, logical: u64) -> Result<Run, FsError> {
        if logical >= LOGICAL_BLOCK_LIMIT {
            return Ok(Run {
                physical: None,
                blocks: u64::MAX,
            });
        }
        let node_max = ((self.block_size - EXTENT_HEADER_LEN) / EXTENT_ENTRY_LEN) as u16;
        // The node being read (`None` for the root in the inode), its
        // expected depth and first logical block, and the end of the
        // logical range it may cover.
        let mut node: Option<u64> = None;
        let mut expected: Option<(u16, u64)> = None;
        let mut limit = LOGICAL_BLOCK_LIMIT;
        loop {
            let header = self.extent_entry(inode, node, None)?;
            let entries = le_u16(&header, 2);
            let max = le_u16(&header, 4);
            let depth = le_u16(&header, 6);
            let max_allowed = if node.is_none() {
                EXTENT_ROOT_MAX
            } else {
                node_max
            };
            if le_u16(&header, 0) != EXTENT_MAGIC
                || max > max_allowed
                || entries > max
                || depth > EXTENT_MAX_DEPTH
                || (depth > 0 && entries == 0)
                || expected.is_some_and(|(want, _)| want != depth)
            {
                return Err(FsError::Corrupt);
            }
            if let Some(base) = node
                && self.metadata_csum
            {
                let covered = EXTENT_HEADER_LEN + u64::from(max) * EXTENT_ENTRY_LEN;
                if covered + 4 > self.block_size {
                    return Err(FsError::Corrupt);
                }
                let crc = self.checksum(Crc::C32, inode.csum_seed, base, covered, None)?;
                let mut stored = [0u8; 4];
                self.read_bytes(base + covered, &mut stored)?;
                if crc != le_u32(&stored, 0) {
                    return Err(FsError::Corrupt);
                }
            }

            if depth == 0 {
                let mut previous_end: Option<u64> = None;
                for i in 0..u64::from(entries) {
                    let extent = self.extent_entry(inode, node, Some(i))?;
                    let start = u64::from(le_u32(&extent, 0));
                    let raw_len = le_u16(&extent, 4);
                    let uninit = raw_len > EXTENT_INIT_MAX_LEN;
                    let len = u64::from(if uninit {
                        raw_len - EXTENT_INIT_MAX_LEN
                    } else {
                        raw_len
                    });
                    let physical =
                        (u64::from(le_u16(&extent, 6)) << 32) | u64::from(le_u32(&extent, 8));
                    let end = start + len;
                    if len == 0
                        || previous_end.is_some_and(|previous| start < previous)
                        || (i == 0 && expected.is_some_and(|(_, first)| first != start))
                        || end > LOGICAL_BLOCK_LIMIT
                        || !self.data_blocks_valid(physical, len)
                    {
                        return Err(FsError::Corrupt);
                    }
                    if logical < start {
                        return Ok(Run {
                            physical: None,
                            blocks: start - logical,
                        });
                    }
                    if logical < end {
                        return Ok(Run {
                            physical: (!uninit).then_some(physical + (logical - start)),
                            blocks: end - logical,
                        });
                    }
                    previous_end = Some(end);
                }
                return Ok(Run {
                    physical: None,
                    blocks: limit.saturating_sub(logical).max(1),
                });
            }

            // An index node: follow the last entry that starts at or
            // before `logical`.
            let mut chosen: Option<(u64, u64)> = None;
            let mut previous: Option<u64> = None;
            for i in 0..u64::from(entries) {
                let index = self.extent_entry(inode, node, Some(i))?;
                let start = u64::from(le_u32(&index, 0));
                let child = (u64::from(le_u16(&index, 8)) << 32) | u64::from(le_u32(&index, 4));
                if previous.is_some_and(|previous| start <= previous)
                    || (i == 0 && expected.is_some_and(|(_, first)| first != start))
                    || !self.data_blocks_valid(child, 1)
                {
                    return Err(FsError::Corrupt);
                }
                previous = Some(start);
                if start > logical {
                    limit = limit.min(start);
                    break;
                }
                chosen = Some((start, child));
            }
            let Some((start, child)) = chosen else {
                // `logical` comes before the first entry: a hole.
                let first = previous.unwrap_or(limit);
                return Ok(Run {
                    physical: None,
                    blocks: first.saturating_sub(logical).max(1),
                });
            };
            node = Some(self.block_offset(child)?);
            expected = Some((depth - 1, start));
        }
    }

    /// Entry `index` of indirect block `block`.
    fn indirect(&mut self, block: u64, index: u64) -> Result<u64, FsError> {
        if !self.data_blocks_valid(block, 1) {
            return Err(FsError::Corrupt);
        }
        let mut pointer = [0u8; 4];
        self.read_bytes(self.block_offset(block)? + index * 4, &mut pointer)?;
        Ok(u64::from(le_u32(&pointer, 0)))
    }

    /// The classic block map: twelve direct pointers, then single, double
    /// and triple indirect blocks. Pointers of 0 are holes.
    fn map_indirect(&mut self, inode: &Inode, logical: u64) -> Result<Run, FsError> {
        let pointer = |i: usize| u64::from(le_u32(&inode.block, i * 4));
        let per_block = self.block_size / 4;
        let mut block = 0;
        if logical < DIRECT_BLOCKS {
            block = pointer(logical as usize);
        } else {
            let mut rest = logical - DIRECT_BLOCKS;
            let mut span = 1u64;
            let mut found = false;
            for level in 0..3usize {
                let entries = span * per_block;
                if rest < entries {
                    block = pointer(DIRECT_BLOCKS as usize + level);
                    let mut step = span;
                    for _ in 0..=level {
                        if block == 0 {
                            break;
                        }
                        block = self.indirect(block, rest / step)?;
                        rest %= step;
                        step /= per_block;
                    }
                    found = true;
                    break;
                }
                rest -= entries;
                span = entries;
            }
            if !found {
                return Err(FsError::Corrupt);
            }
        }
        if block == 0 {
            return Ok(Run {
                physical: None,
                blocks: 1,
            });
        }
        if !self.data_blocks_valid(block, 1) {
            return Err(FsError::Corrupt);
        }
        Ok(Run {
            physical: Some(block),
            blocks: 1,
        })
    }

    /// Copy file data from `offset`, treating holes as zeros. The inode's
    /// size bounds the read.
    fn read_data(
        &mut self,
        inode: &Inode,
        offset: u64,
        buffer: &mut [u8],
    ) -> Result<usize, FsError> {
        if inode.flags & INODE_FLAGS_UNREADABLE != 0 {
            return Err(FsError::Unsupported);
        }
        let inline = inode.flags & INODE_FLAG_INLINE_DATA != 0;
        if inline && inode.size > I_BLOCK_LEN as u64 + inode.inline_len {
            return Err(FsError::Corrupt);
        }
        if offset >= inode.size || buffer.is_empty() {
            return Ok(0);
        }
        let wanted = buffer
            .len()
            .min((inode.size - offset).min(usize::MAX as u64) as usize);
        if inline {
            self.read_inline(inode, offset, &mut buffer[..wanted])?;
            return Ok(wanted);
        }
        let mut done = 0;
        while done < wanted {
            let position = offset + done as u64;
            let within = position & (self.block_size - 1);
            let run = self.map(inode, position >> self.block_shift)?;
            let run_bytes = run
                .blocks
                .saturating_mul(self.block_size)
                .saturating_sub(within);
            let count = run_bytes.min((wanted - done) as u64) as usize;
            let out = &mut buffer[done..done + count];
            match run.physical {
                None => out.fill(0),
                Some(block) => {
                    let start = self.block_offset(block)?;
                    self.read_bytes(start + within, out)?;
                }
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
        if inode.flags & INODE_FLAGS_UNREADABLE != 0 {
            return Err(FsError::Unsupported);
        }
        if inode.flags & INODE_FLAG_INLINE_DATA == 0 && !inode.size.is_multiple_of(self.block_size)
        {
            return Err(FsError::Corrupt);
        }
        Ok(inode)
    }

    /// A directory entry's record length, as stored. 64 KiB blocks store a
    /// whole-block record as 0 or 65535.
    fn record_len(&self, stored: u16) -> u64 {
        if self.block_size == 1 << 16 && (stored == 0 || stored == u16::MAX) {
            1 << 16
        } else {
            u64::from(stored)
        }
    }

    /// With `metadata_csum`, check directory block `logical` of `dir`, at
    /// byte `base`: a leaf block must end with a checksum entry that
    /// matches; a hashed directory's index blocks have their own layout and
    /// list nothing.
    fn check_dir_block(&mut self, dir: &Inode, logical: u64, base: u64) -> Result<(), FsError> {
        if !self.metadata_csum {
            return Ok(());
        }
        let tail_at = base + self.block_size - DIRENT_TAIL_LEN;
        let mut tail = [0u8; DIRENT_TAIL_LEN as usize];
        self.read_bytes(tail_at, &mut tail)?;
        if le_u32(&tail, 0) == 0
            && u64::from(le_u16(&tail, 4)) == DIRENT_TAIL_LEN
            && tail[6] == 0
            && tail[7] == DIRENT_TAIL_TYPE
        {
            let crc = self.checksum(
                Crc::C32,
                dir.csum_seed,
                base,
                self.block_size - DIRENT_TAIL_LEN,
                None,
            )?;
            return if crc == le_u32(&tail, 8) {
                Ok(())
            } else {
                Err(FsError::Corrupt)
            };
        }
        if dir.flags & INODE_FLAG_INDEX == 0 {
            return Err(FsError::Corrupt);
        }
        let mut first = [0u8; 24];
        self.read_bytes(base, &mut first)?;
        let first_len = self.record_len(le_u16(&first, 4));
        let index_block = if logical == 0 {
            // The index root: "." and a ".." that covers the rest.
            first_len == DIRENT_MIN_LEN
                && self.record_len(le_u16(&first, 16)) == self.block_size - DIRENT_MIN_LEN
        } else {
            // An inner index block: one empty entry over the whole block.
            le_u32(&first, 0) == 0 && first_len == self.block_size
        };
        if index_block {
            Ok(())
        } else {
            Err(FsError::Corrupt)
        }
    }
}

impl<D: BlockDevice> FileSystem for Ext4FileSystem<D> {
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
        let inline = inode.flags & INODE_FLAG_INLINE_DATA != 0;
        loop {
            let mut position = cursor.position;
            // Where the entry at `position` is on the disk (unused for an
            // inline directory), and the end of the stretch it must stay
            // inside: a block, or one of an inline directory's two parts.
            let (base, region_end) = if inline {
                // Positions count from the start of `i_block`; the entries
                // start after the parent's number and continue in the
                // inode's `system.data` value, each part on its own.
                position = position.max(INLINE_DIR_START);
                let end = I_BLOCK_LEN as u64 + inode.inline_len;
                if position >= end {
                    return Ok(None);
                }
                let region_end = if position < I_BLOCK_LEN as u64 {
                    I_BLOCK_LEN as u64
                } else {
                    end
                };
                (0, region_end)
            } else {
                if position >= inode.size {
                    return Ok(None);
                }
                let logical = position >> self.block_shift;
                let within = position & (self.block_size - 1);
                // `hint` is the current block's physical number plus one,
                // set when the walk entered the block.
                if within == 0 || cursor.hint == 0 {
                    match self.map(&inode, logical)?.physical {
                        None => {
                            // A hole in a directory holds no entries.
                            cursor.position = (logical + 1) << self.block_shift;
                            cursor.hint = 0;
                            continue;
                        }
                        Some(block) => {
                            let base = self.block_offset(block)?;
                            self.check_dir_block(&inode, logical, base)?;
                            cursor.hint = block + 1;
                        }
                    }
                }
                let base = self.block_offset(cursor.hint - 1)? + within;
                (base, (logical + 1) << self.block_shift)
            };
            let mut header = [0u8; DIRENT_HEADER_LEN as usize];
            if inline {
                self.read_inline(&inode, position, &mut header)?;
            } else {
                self.read_bytes(base, &mut header)?;
            }
            let number = le_u32(&header, 0);
            let record = if inline {
                u64::from(le_u16(&header, 4))
            } else {
                self.record_len(le_u16(&header, 4))
            };
            if record < DIRENT_MIN_LEN
                || !record.is_multiple_of(4)
                || position + record > region_end
            {
                return Err(FsError::Corrupt);
            }
            cursor.position = position + record;
            if number == 0 {
                continue;
            }
            let name_len = if self.typed_entries {
                u64::from(header[6])
            } else {
                u64::from(le_u16(&header, 6))
            };
            if name_len == 0
                || name_len > MAX_NAME_LEN as u64
                || DIRENT_HEADER_LEN + name_len > record
            {
                return Err(FsError::Corrupt);
            }
            let mut name = [0u8; MAX_NAME_LEN];
            let name = &mut name[..name_len as usize];
            if inline {
                self.read_inline(&inode, position + DIRENT_HEADER_LEN, name)?;
            } else {
                self.read_bytes(base + DIRENT_HEADER_LEN, name)?;
            }
            if name == b"." || name == b".." {
                continue;
            }
            let child = self.read_inode(number)?;
            let (kind, size) = match child.kind {
                InodeKind::File => (NodeKind::File, child.size),
                InodeKind::Directory => (NodeKind::Directory, 0),
                InodeKind::Symlink => (NodeKind::Symlink, child.size),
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

    fn read_link(&mut self, link: &Node, buffer: &mut [u8]) -> Result<usize, FsError> {
        if link.kind != NodeKind::Symlink {
            return Err(FsError::NotAFile);
        }
        let number = u32::try_from(link.id).map_err(|_| FsError::Corrupt)?;
        let inode = self.read_inode(number)?;
        if inode.kind != InodeKind::Symlink {
            return Err(FsError::NotAFile);
        }
        if inode.flags & INODE_FLAG_ENCRYPT != 0 {
            return Err(FsError::Unsupported);
        }
        if inode.size == 0 || inode.size > MAX_LINK_TARGET {
            return Err(FsError::Corrupt);
        }
        let len = inode.size as usize;
        if buffer.len() < len {
            return Err(FsError::InvalidPath);
        }
        let target = &mut buffer[..len];
        if len < I_BLOCK_LEN {
            // A fast link: the target is kept where the block map would be,
            // as Linux decides by size alone.
            target.copy_from_slice(&inode.block[..len]);
        } else if self.read_data(&inode, 0, target)? != len {
            return Err(FsError::Corrupt);
        }
        if target.contains(&0) {
            return Err(FsError::Corrupt);
        }
        Ok(len)
    }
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
            panic!("the ext4 reader must never write");
        }
    }

    fn put_u16(bytes: &mut [u8], offset: usize, value: u16) {
        bytes[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
    }

    fn put_u32(bytes: &mut [u8], offset: usize, value: u32) {
        bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
    }

    #[derive(Clone, Copy, Debug, Eq, PartialEq)]
    enum Sums {
        None,
        Gdt,
        Meta,
    }

    #[derive(Clone, Copy, Debug)]
    struct Shape {
        block_size: usize,
        wide: bool,
        sums: Sums,
        inode_size: usize,
        typed: bool,
    }

    const SHAPES: [Shape; 6] = [
        Shape {
            block_size: 1024,
            wide: false,
            sums: Sums::None,
            inode_size: 128,
            typed: true,
        },
        Shape {
            block_size: 1024,
            wide: false,
            sums: Sums::Gdt,
            inode_size: 256,
            typed: true,
        },
        Shape {
            block_size: 4096,
            wide: true,
            sums: Sums::Meta,
            inode_size: 256,
            typed: true,
        },
        Shape {
            block_size: 1024,
            wide: true,
            sums: Sums::Meta,
            inode_size: 128,
            typed: true,
        },
        Shape {
            block_size: 2048,
            wide: false,
            sums: Sums::None,
            inode_size: 256,
            typed: false,
        },
        Shape {
            block_size: 4096,
            wide: true,
            sums: Sums::Gdt,
            inode_size: 512,
            typed: true,
        },
    ];

    const META: Shape = SHAPES[2];
    const PLAIN: Shape = SHAPES[0];
    const GDT: Shape = SHAPES[1];

    const BLOCKS: usize = 256;
    const INODES_PER_GROUP: u32 = 32;
    /// Inodes at the start of the table marked as possibly in use.
    const USED_INODES: u32 = 26;
    const UUID: [u8; 16] = *b"starstruck-ext4!";

    const HELLO: u32 = 12;
    const DOCS: u32 = 13;
    const SPARSE: u32 = 14;
    const FRAG: u32 = 15;
    const OLD: u32 = 16;
    const LINK: u32 = 17;
    const UNINIT: u32 = 18;
    const NOTE: u32 = 19;
    const BIG: u32 = 20;
    const INLINE: u32 = 21;
    const SECRET: u32 = 22;
    const HASHED: u32 = 23;
    const HASHED_FILE: u32 = 24;
    const SLOW_LINK: u32 = 25;
    const LOCKED_LINK: u32 = 26;
    /// Inline directory and an inline file too long for `i_block`.
    const INLINE_DIR: u32 = 9;
    const INLINE_LONG: u32 = 10;

    /// The slow link's target: too long for the inode, and climbing out of
    /// `docs` again.
    fn slow_target() -> Vec<u8> {
        let mut target = b"./".repeat(40);
        target.extend_from_slice(b"docs/../hello.txt");
        target
    }

    fn pattern(len: usize, seed: u8) -> Vec<u8> {
        (0..len)
            .map(|i| (i as u8).wrapping_mul(31).wrapping_add(seed) ^ (i >> 9) as u8)
            .collect()
    }

    /// A hand-built single-group volume.
    #[derive(Clone)]
    struct Image {
        bytes: Vec<u8>,
        shape: Shape,
        bs: usize,
        gdt_block: usize,
        table: usize,
        next: usize,
        seed: u32,
        /// Where things were put, for tests that damage them.
        root_block: usize,
        frag_leaf: usize,
        hashed_blocks: [usize; 2],
    }

    impl Image {
        fn new(shape: Shape) -> Self {
            let bs = shape.block_size;
            let gdt_block = 1024 / bs + 1;
            let table = gdt_block + 3;
            let table_blocks = (INODES_PER_GROUP as usize * shape.inode_size).div_ceil(bs);
            let mut image = Self {
                bytes: vec![0; BLOCKS * bs],
                shape,
                bs,
                gdt_block,
                table,
                next: table + table_blocks,
                seed: crc32c(!0, &UUID),
                root_block: 0,
                frag_leaf: 0,
                hashed_blocks: [0; 2],
            };
            image.populate();
            image.seal();
            image
        }

        fn meta(&self) -> bool {
            self.shape.sums == Sums::Meta
        }

        fn alloc(&mut self, count: usize) -> usize {
            let block = self.next;
            self.next += count;
            assert!(self.next <= BLOCKS, "test image is full");
            block
        }

        fn block_mut(&mut self, block: usize) -> &mut [u8] {
            let bs = self.bs;
            &mut self.bytes[block * bs..(block + 1) * bs]
        }

        fn write_data(&mut self, block: usize, data: &[u8]) {
            let at = block * self.bs;
            self.bytes[at..at + data.len()].copy_from_slice(data);
        }

        fn inode_at(&self, number: u32) -> usize {
            self.table * self.bs + (number as usize - 1) * self.shape.inode_size
        }

        fn inode_seed(&self, number: u32) -> u32 {
            crc32c(
                crc32c(self.seed, &number.to_le_bytes()),
                &(number * 7).to_le_bytes(),
            )
        }

        fn write_inode(&mut self, number: u32, mode: u16, size: u64, flags: u32, block: &[u8]) {
            let at = self.inode_at(number);
            let isize = self.shape.inode_size;
            let raw = &mut self.bytes[at..at + isize];
            raw.fill(0);
            put_u16(raw, I_MODE, mode);
            put_u32(raw, I_SIZE_LO, size as u32);
            put_u16(raw, 0x1A, 1);
            put_u32(raw, I_FLAGS, flags);
            raw[I_BLOCK..I_BLOCK + block.len()].copy_from_slice(block);
            put_u32(raw, I_GENERATION, number * 7);
            put_u32(raw, I_SIZE_HIGH, (size >> 32) as u32);
            if isize > 128 {
                put_u16(raw, I_EXTRA_ISIZE, 32);
            }
            self.seal_inode(number);
        }

        fn seal_inode(&mut self, number: u32) {
            if !self.meta() {
                return;
            }
            let at = self.inode_at(number);
            let isize = self.shape.inode_size;
            let seed = self.inode_seed(number);
            let raw = &mut self.bytes[at..at + isize];
            let has_hi = isize > 128 && le_u16(raw, I_EXTRA_ISIZE) >= 4;
            put_u16(raw, I_CHECKSUM_LO as usize, 0);
            if has_hi {
                put_u16(raw, I_CHECKSUM_HI as usize, 0);
            }
            let crc = crc32c(seed, raw);
            put_u16(raw, I_CHECKSUM_LO as usize, crc as u16);
            if has_hi {
                put_u16(raw, I_CHECKSUM_HI as usize, (crc >> 16) as u16);
            }
        }

        /// Keep `value` in the inode's `system.data` attribute, where an
        /// inline inode's bytes continue after `i_block`. Needs room for
        /// extra fields, so inodes larger than 128 bytes.
        fn write_inline_value(&mut self, number: u32, value: &[u8]) {
            let at = self.inode_at(number);
            let isize = self.shape.inode_size;
            assert!(isize > 128);
            let raw = &mut self.bytes[at..at + isize];
            let start = 128 + usize::from(le_u16(raw, I_EXTRA_ISIZE));
            put_u32(raw, start, XATTR_MAGIC);
            let first = start + 4;
            // The value goes at the end of the inode, on a 4-byte boundary.
            let value_at = (isize - value.len()) & !3;
            assert!(value_at >= first + 24, "value too long for the inode");
            let entry = &mut raw[first..first + 20];
            entry.fill(0);
            entry[0] = 4;
            entry[1] = XATTR_INDEX_SYSTEM;
            put_u16(entry, 2, (value_at - first) as u16);
            put_u32(entry, 8, value.len() as u32);
            entry[16..20].copy_from_slice(b"data");
            put_u32(raw, first + 20, 0);
            raw[value_at..value_at + value.len()].copy_from_slice(value);
            self.seal_inode(number);
        }

        /// Directory entries packed into `space` bytes, the last one taking
        /// what is left, as in one part of an inline directory.
        fn dir_entries(&self, space: usize, entries: &[(u32, u8, &[u8])]) -> Vec<u8> {
            let mut raw = vec![0u8; space];
            let mut at = 0;
            for (i, (number, kind, name)) in entries.iter().enumerate() {
                let len = (8 + name.len()).div_ceil(4) * 4;
                let record = if i + 1 == entries.len() {
                    space - at
                } else {
                    len
                };
                put_u32(&mut raw, at, *number);
                put_u16(&mut raw, at + 4, record as u16);
                if self.shape.typed {
                    raw[at + 6] = name.len() as u8;
                    raw[at + 7] = *kind;
                } else {
                    put_u16(&mut raw, at + 6, name.len() as u16);
                }
                raw[at + 8..at + 8 + name.len()].copy_from_slice(name);
                at += record;
            }
            raw
        }

        fn extent_root(entries: &[[u8; 12]], depth: u16) -> [u8; 60] {
            let mut root = [0u8; 60];
            put_u16(&mut root, 0, EXTENT_MAGIC);
            put_u16(&mut root, 2, entries.len() as u16);
            put_u16(&mut root, 4, EXTENT_ROOT_MAX);
            put_u16(&mut root, 6, depth);
            for (i, entry) in entries.iter().enumerate() {
                root[12 + i * 12..24 + i * 12].copy_from_slice(entry);
            }
            root
        }

        fn extent(logical: u32, len: u16, physical: usize) -> [u8; 12] {
            let mut entry = [0u8; 12];
            put_u32(&mut entry, 0, logical);
            put_u16(&mut entry, 4, len);
            put_u16(&mut entry, 6, (physical as u64 >> 32) as u16);
            put_u32(&mut entry, 8, physical as u32);
            entry
        }

        fn index(logical: u32, child: usize) -> [u8; 12] {
            let mut entry = [0u8; 12];
            put_u32(&mut entry, 0, logical);
            put_u32(&mut entry, 4, child as u32);
            put_u16(&mut entry, 8, (child as u64 >> 32) as u16);
            entry
        }

        fn write_extent_block(
            &mut self,
            block: usize,
            owner: u32,
            entries: &[[u8; 12]],
            depth: u16,
        ) {
            let max = ((self.bs - 12) / 12) as u16;
            let raw = self.block_mut(block);
            raw.fill(0);
            put_u16(raw, 0, EXTENT_MAGIC);
            put_u16(raw, 2, entries.len() as u16);
            put_u16(raw, 4, max);
            put_u16(raw, 6, depth);
            for (i, entry) in entries.iter().enumerate() {
                raw[12 + i * 12..24 + i * 12].copy_from_slice(entry);
            }
            self.seal_extent_block(block, owner);
        }

        fn seal_extent_block(&mut self, block: usize, owner: u32) {
            if !self.meta() {
                return;
            }
            let seed = self.inode_seed(owner);
            let raw = self.block_mut(block);
            let covered = 12 + usize::from(le_u16(raw, 4)) * 12;
            let crc = crc32c(seed, &raw[..covered]);
            put_u32(raw, covered, crc);
        }

        /// One directory block holding `entries`; the last one takes the
        /// rest of the block (up to the checksum entry).
        fn write_dir_block(&mut self, block: usize, owner: u32, entries: &[(u32, u8, &[u8])]) {
            let typed = self.shape.typed;
            let end = if self.meta() { self.bs - 12 } else { self.bs };
            let raw = self.block_mut(block);
            raw.fill(0);
            let mut at = 0;
            for (i, (number, kind, name)) in entries.iter().enumerate() {
                let len = (8 + name.len()).div_ceil(4) * 4;
                let record = if i + 1 == entries.len() {
                    end - at
                } else {
                    len
                };
                put_u32(raw, at, *number);
                put_u16(raw, at + 4, record as u16);
                if typed {
                    raw[at + 6] = name.len() as u8;
                    raw[at + 7] = *kind;
                } else {
                    put_u16(raw, at + 6, name.len() as u16);
                }
                raw[at + 8..at + 8 + name.len()].copy_from_slice(name);
                at += record;
            }
            self.seal_dir_block(block, owner);
        }

        fn seal_dir_block(&mut self, block: usize, owner: u32) {
            if !self.meta() {
                return;
            }
            let seed = self.inode_seed(owner);
            let bs = self.bs;
            let raw = self.block_mut(block);
            let tail = bs - 12;
            put_u32(raw, tail, 0);
            put_u16(raw, tail + 4, 12);
            raw[tail + 6] = 0;
            raw[tail + 7] = DIRENT_TAIL_TYPE;
            let crc = crc32c(seed, &raw[..tail]);
            put_u32(raw, tail + 8, crc);
        }

        fn file_with_extents(&mut self, number: u32, size: u64, data: &[u8]) {
            let blocks = data.len().div_ceil(self.bs).max(1);
            let start = self.alloc(blocks);
            self.write_data(start, data);
            let root = Self::extent_root(&[Self::extent(0, blocks as u16, start)], 0);
            self.write_inode(number, 0x81A4, size, INODE_FLAG_EXTENTS, &root);
        }

        fn dir_with_one_block(
            &mut self,
            number: u32,
            parent: u32,
            entries: &[(u32, u8, &[u8])],
        ) -> usize {
            let block = self.alloc(1);
            let mut all: Vec<(u32, u8, &[u8])> = vec![(number, 2, b"."), (parent, 2, b"..")];
            all.extend_from_slice(entries);
            self.write_dir_block(block, number, &all);
            let root = Self::extent_root(&[Self::extent(0, 1, block)], 0);
            self.write_inode(number, 0x41ED, self.bs as u64, INODE_FLAG_EXTENTS, &root);
            block
        }

        fn populate(&mut self) {
            let bs = self.bs;
            self.file_with_extents(HELLO, 100, &pattern(100, 1));
            self.file_with_extents(NOTE, 40, &pattern(40, 2));
            self.dir_with_one_block(DOCS, ROOT_INODE, &[(NOTE, 1, b"note.txt")]);

            // Two extents with holes before, between and after.
            let a = self.alloc(2);
            self.write_data(a, &pattern(2 * bs, 3));
            let b = self.alloc(1);
            self.write_data(b, &pattern(bs, 4));
            let root = Self::extent_root(&[Self::extent(3, 2, a), Self::extent(8, 1, b)], 0);
            self.write_inode(
                SPARSE,
                0x81A4,
                10 * bs as u64 + 5,
                INODE_FLAG_EXTENTS,
                &root,
            );

            // A two-level tree: the root points at one leaf of five
            // scattered extents.
            let frag = pattern(7 * bs + bs / 2, 5);
            let mut extents = Vec::new();
            for (logical, len) in [(0usize, 2usize), (2, 1), (3, 3), (6, 1), (7, 1)] {
                let start = self.alloc(len);
                self.alloc(1);
                self.write_data(
                    start,
                    &frag[logical * bs..((logical + len) * bs).min(frag.len())],
                );
                extents.push(Self::extent(logical as u32, len as u16, start));
            }
            let leaf = self.alloc(1);
            self.frag_leaf = leaf;
            self.write_extent_block(leaf, FRAG, &extents, 0);
            let root = Self::extent_root(&[Self::index(0, leaf)], 1);
            self.write_inode(FRAG, 0x81A4, frag.len() as u64, INODE_FLAG_EXTENTS, &root);

            // The classic block map: twelve direct pointers (one a hole)
            // and a single indirect block.
            let old = pattern(14 * bs - 3, 6);
            let mut map = [0u8; 60];
            let data = self.alloc(14);
            for logical in 0..14usize {
                if logical == 5 {
                    continue;
                }
                self.write_data(
                    data + logical,
                    &old[logical * bs..((logical + 1) * bs).min(old.len())],
                );
            }
            for logical in 0..12usize {
                if logical != 5 {
                    put_u32(&mut map, logical * 4, (data + logical) as u32);
                }
            }
            let indirect = self.alloc(1);
            put_u32(&mut map, 48, indirect as u32);
            let raw = self.block_mut(indirect);
            put_u32(raw, 0, (data + 12) as u32);
            put_u32(raw, 4, (data + 13) as u32);
            self.write_inode(OLD, 0x81A4, old.len() as u64, 0, &map);

            let mut target = [0u8; 60];
            target[..4].copy_from_slice(b"docs");
            self.write_inode(LINK, 0xA1FF, 4, 0, &target);

            let u = self.alloc(2);
            self.write_data(u, &pattern(2 * bs, 7));
            let root = Self::extent_root(&[Self::extent(0, EXTENT_INIT_MAX_LEN + 2, u)], 0);
            self.write_inode(UNINIT, 0x81A4, 2 * bs as u64, INODE_FLAG_EXTENTS, &root);

            // Larger than 4 GiB and all hole.
            let root = Self::extent_root(&[], 0);
            self.write_inode(BIG, 0x81A4, (1 << 32) + 10, INODE_FLAG_EXTENTS, &root);

            let mut inline = [0u8; 60];
            inline[..30].copy_from_slice(&pattern(30, 8));
            self.write_inode(INLINE, 0x81A4, 30, INODE_FLAG_INLINE_DATA, &inline);

            let block = self.alloc(1);
            self.write_dir_block(block, SECRET, &[(SECRET, 2, b"."), (ROOT_INODE, 2, b"..")]);
            let root = Self::extent_root(&[Self::extent(0, 1, block)], 0);
            self.write_inode(
                SECRET,
                0x41ED,
                bs as u64,
                INODE_FLAG_EXTENTS | INODE_FLAG_ENCRYPT,
                &root,
            );

            // A hashed directory: an index root, then one leaf.
            self.file_with_extents(HASHED_FILE, 9, &pattern(9, 9));
            let blocks = self.alloc(2);
            self.hashed_blocks = [blocks, blocks + 1];
            let dir_type = if self.shape.typed { 2 } else { 0 };
            let raw = self.block_mut(blocks);
            raw.fill(0xA5);
            put_u32(raw, 0, HASHED);
            put_u16(raw, 4, 12);
            raw[6] = 1;
            raw[7] = dir_type;
            raw[8..12].copy_from_slice(b".\0\0\0");
            put_u32(raw, 12, ROOT_INODE);
            put_u16(raw, 16, (bs - 12) as u16);
            raw[18] = 2;
            raw[19] = dir_type;
            raw[20..24].copy_from_slice(b"..\0\0");
            self.write_dir_block(blocks + 1, HASHED, &[(HASHED_FILE, 1, b"a.txt")]);
            let root = Self::extent_root(&[Self::extent(0, 2, blocks)], 0);
            self.write_inode(
                HASHED,
                0x41ED,
                2 * bs as u64,
                INODE_FLAG_EXTENTS | INODE_FLAG_INDEX,
                &root,
            );

            // A link too long for the inode, kept in a data block, and an
            // encrypted one.
            let target = slow_target();
            let block = self.alloc(1);
            self.write_data(block, &target);
            let root = Self::extent_root(&[Self::extent(0, 1, block)], 0);
            self.write_inode(
                SLOW_LINK,
                0xA1FF,
                target.len() as u64,
                INODE_FLAG_EXTENTS,
                &root,
            );
            // An inline directory: its parent and two entries in i_block,
            // more in the inode's attribute when there is room for one.
            let mut block = [0u8; 60];
            put_u32(&mut block, 0, ROOT_INODE);
            let first = self.dir_entries(56, &[(HELLO, 1, b"hello again"), (NOTE, 1, b"note")]);
            block[4..].copy_from_slice(&first);
            let wide_inode = self.shape.inode_size > 128;
            let size = if wide_inode { 60 + 40 } else { 60 };
            self.write_inode(INLINE_DIR, 0x41ED, size, INODE_FLAG_INLINE_DATA, &block);
            if wide_inode {
                let more = self.dir_entries(40, &[(INLINE_LONG, 1, b"long.txt"), (0, 0, b"")]);
                self.write_inline_value(INLINE_DIR, &more);
                let long = pattern(100, 10);
                self.write_inode(
                    INLINE_LONG,
                    0x81A4,
                    100,
                    INODE_FLAG_INLINE_DATA,
                    &long[..60],
                );
                self.write_inline_value(INLINE_LONG, &long[60..]);
            }

            let mut locked = [0u8; 60];
            locked[..8].copy_from_slice(b"\x01scrambl");
            self.write_inode(LOCKED_LINK, 0xA1FF, 8, INODE_FLAG_ENCRYPT, &locked);

            let root_entries: [(u32, u8, &[u8]); 12] = [
                (ROOT_INODE, 2, b"."),
                (ROOT_INODE, 2, b".."),
                (HELLO, 1, b"hello.txt"),
                (DOCS, 2, b"docs"),
                (SPARSE, 1, b"sparse.bin"),
                (FRAG, 1, b"frag.bin"),
                (OLD, 1, b"old.bin"),
                (LINK, 7, b"link"),
                (UNINIT, 1, b"uninit.bin"),
                (BIG, 1, b"big.bin"),
                (INLINE, 1, b"inline.txt"),
                (SECRET, 2, b"secret"),
            ];
            let block = self.alloc(2);
            self.root_block = block;
            self.write_dir_block(block, ROOT_INODE, &root_entries);
            self.write_dir_block(
                block + 1,
                ROOT_INODE,
                &[
                    (HASHED, 2, b"hashed"),
                    (SLOW_LINK, 7, b"slow link"),
                    (LOCKED_LINK, 7, b"locked link"),
                    (INLINE_DIR, 2, b"inline dir"),
                ],
            );
            let root = Self::extent_root(&[Self::extent(0, 2, block)], 0);
            self.write_inode(ROOT_INODE, 0x41ED, 2 * bs as u64, INODE_FLAG_EXTENTS, &root);
        }

        /// Write the descriptor and the superblock with fresh checksums.
        fn seal(&mut self) {
            let shape = self.shape;
            let bs = self.bs;
            let desc_size = if shape.wide { 64 } else { 32 };
            let gd_at = self.gdt_block * bs;
            {
                let gd = &mut self.bytes[gd_at..gd_at + desc_size];
                put_u32(gd, 0, (self.gdt_block + 1) as u32);
                put_u32(gd, 4, (self.gdt_block + 2) as u32);
                put_u32(gd, GD_INODE_TABLE_LO, self.table as u32);
                if shape.sums != Sums::None {
                    put_u16(
                        gd,
                        GD_ITABLE_UNUSED_LO,
                        (INODES_PER_GROUP - USED_INODES) as u16,
                    );
                }
            }
            self.seal_descriptor();

            let sb = &mut self.bytes[1024..2048];
            put_u32(sb, SB_INODES_COUNT, INODES_PER_GROUP);
            put_u32(sb, SB_BLOCKS_COUNT_LO, BLOCKS as u32);
            put_u32(sb, SB_FIRST_DATA_BLOCK, u32::from(bs == 1024));
            let log = bs.trailing_zeros() - 10;
            put_u32(sb, SB_LOG_BLOCK_SIZE, log);
            put_u32(sb, SB_LOG_CLUSTER_SIZE, log);
            put_u32(sb, SB_BLOCKS_PER_GROUP, (bs * 8) as u32);
            put_u32(sb, SB_CLUSTERS_PER_GROUP, (bs * 8) as u32);
            put_u32(sb, SB_INODES_PER_GROUP, INODES_PER_GROUP);
            put_u16(sb, SB_MAGIC, MAGIC);
            put_u16(sb, SB_STATE, STATE_VALID);
            put_u32(sb, SB_REV_LEVEL, 1);
            put_u32(sb, 0x54, 11);
            put_u16(sb, SB_INODE_SIZE, shape.inode_size as u16);
            let mut incompat = INCOMPAT_EXTENTS | INCOMPAT_FLEX_BG | INCOMPAT_INLINE_DATA;
            if shape.typed {
                incompat |= INCOMPAT_FILETYPE;
            }
            if shape.wide {
                incompat |= INCOMPAT_64BIT;
                put_u16(sb, SB_DESC_SIZE, desc_size as u16);
            }
            put_u32(sb, SB_FEATURE_INCOMPAT, incompat);
            let mut ro_compat = RO_COMPAT_SPARSE_SUPER | 0x2;
            match shape.sums {
                Sums::None => {}
                Sums::Gdt => ro_compat |= RO_COMPAT_GDT_CSUM,
                Sums::Meta => {
                    ro_compat |= RO_COMPAT_METADATA_CSUM;
                    sb[SB_CHECKSUM_TYPE] = CHECKSUM_TYPE_CRC32C;
                }
            }
            put_u32(sb, SB_FEATURE_RO_COMPAT, ro_compat);
            sb[SB_UUID..SB_UUID + 16].copy_from_slice(&UUID);
            self.seal_superblock();
        }

        fn seal_descriptor(&mut self) {
            let desc_size = if self.shape.wide { 64 } else { 32 };
            let gd_at = self.gdt_block * self.bs;
            let gd = &mut self.bytes[gd_at..gd_at + desc_size];
            put_u16(gd, GD_CHECKSUM as usize, 0);
            let group = 0u32.to_le_bytes();
            let csum = match self.shape.sums {
                Sums::None => return,
                Sums::Meta => crc32c(crc32c(self.seed, &group), gd) as u16,
                Sums::Gdt => {
                    let crc = crc16(crc16(!0, &UUID), &group);
                    let crc = crc16(crc, &gd[..GD_CHECKSUM as usize]);
                    crc16(crc, &gd[GD_CHECKSUM as usize + 2..])
                }
            };
            put_u16(gd, GD_CHECKSUM as usize, csum);
        }

        fn seal_superblock(&mut self) {
            if self.meta() {
                let sb = &mut self.bytes[1024..2048];
                let crc = crc32c(!0, &sb[..SB_CHECKSUM]);
                put_u32(sb, SB_CHECKSUM, crc);
            }
        }

        fn sb_mut(&mut self) -> &mut [u8] {
            &mut self.bytes[1024..2048]
        }

        fn inode_mut(&mut self, number: u32) -> &mut [u8] {
            let at = self.inode_at(number);
            let isize = self.shape.inode_size;
            &mut self.bytes[at..at + isize]
        }

        fn mount(self) -> Ext4FileSystem<Disk> {
            Ext4FileSystem::mount(Disk { bytes: self.bytes }).unwrap()
        }

        fn mount_err(self) -> FsError {
            match Ext4FileSystem::mount(Disk { bytes: self.bytes }) {
                Ok(_) => panic!("mount should fail"),
                Err(error) => error,
            }
        }
    }

    /// A 1 MiB ext4 volume (4 KiB blocks, 64-bit, `metadata_csum`) holding
    /// `/hello.txt` among others, and that file's contents, for other
    /// modules' tests.
    pub(crate) fn sample_volume() -> (Vec<u8>, Vec<u8>) {
        (Image::new(META).bytes, pattern(100, 1))
    }

    fn list(
        fs: &mut Ext4FileSystem<Disk>,
        path: &[u8],
    ) -> Result<Vec<(String, NodeKind, u64)>, FsError> {
        let dir = fs.lookup(path)?;
        let mut cursor = DirCursor::default();
        let mut out = Vec::new();
        while let Some(entry) = fs.read_dir(&dir, &mut cursor)? {
            let node = entry.node();
            out.push((
                String::from_utf8(entry.name().to_vec()).unwrap(),
                node.kind,
                node.size,
            ));
        }
        Ok(out)
    }

    fn read_all(fs: &mut Ext4FileSystem<Disk>, path: &[u8]) -> Result<Vec<u8>, FsError> {
        let file = fs.lookup(path)?;
        let mut data = vec![0u8; file.size as usize];
        // Odd-sized pieces cross sector, block and extent boundaries.
        let mut done = 0;
        while done < data.len() {
            let end = (done + 1000).min(data.len());
            let got = fs.read(&file, done as u64, &mut data[done..end])?;
            assert!(got > 0);
            done += got;
        }
        assert_eq!(fs.read(&file, done as u64, &mut [0u8; 4])?, 0);
        Ok(data)
    }

    fn expected_sparse(bs: usize) -> Vec<u8> {
        let mut data = vec![0u8; 10 * bs + 5];
        data[3 * bs..5 * bs].copy_from_slice(&pattern(2 * bs, 3));
        data[8 * bs..9 * bs].copy_from_slice(&pattern(bs, 4));
        data
    }

    fn expected_old(bs: usize) -> Vec<u8> {
        let mut data = pattern(14 * bs - 3, 6);
        data[5 * bs..6 * bs].fill(0);
        data
    }

    #[test]
    fn checksums_match_the_standard_check_values() {
        assert_eq!(!crc32c(!0, b"123456789"), 0xE306_9283);
        assert_eq!(crc16(0xFFFF, b"123456789"), 0x4B37);
    }

    #[test]
    fn lists_and_reads_every_shape() {
        for shape in SHAPES {
            let bs = shape.block_size;
            let mut fs = Image::new(shape).mount();
            assert_eq!(fs.block_size(), bs as u64);
            assert!(!fs.is_dirty());
            let listed = list(&mut fs, b"/").unwrap();
            let expected: Vec<(String, NodeKind, u64)> = [
                ("hello.txt", NodeKind::File, 100),
                ("docs", NodeKind::Directory, 0),
                ("sparse.bin", NodeKind::File, 10 * bs as u64 + 5),
                ("frag.bin", NodeKind::File, 7 * bs as u64 + bs as u64 / 2),
                ("old.bin", NodeKind::File, 14 * bs as u64 - 3),
                ("link", NodeKind::Symlink, 4),
                ("uninit.bin", NodeKind::File, 2 * bs as u64),
                ("big.bin", NodeKind::File, (1 << 32) + 10),
                ("inline.txt", NodeKind::File, 30),
                ("secret", NodeKind::Directory, 0),
                ("hashed", NodeKind::Directory, 0),
                ("slow link", NodeKind::Symlink, slow_target().len() as u64),
                ("locked link", NodeKind::Symlink, 8),
                ("inline dir", NodeKind::Directory, 0),
            ]
            .iter()
            .map(|(name, kind, size)| (String::from(*name), *kind, *size))
            .collect();
            assert_eq!(listed, expected, "{shape:?}");

            assert_eq!(read_all(&mut fs, b"/hello.txt").unwrap(), pattern(100, 1));
            assert_eq!(
                read_all(&mut fs, b"/docs/note.txt").unwrap(),
                pattern(40, 2)
            );
            assert_eq!(
                read_all(&mut fs, b"/sparse.bin").unwrap(),
                expected_sparse(bs)
            );
            assert_eq!(
                read_all(&mut fs, b"/frag.bin").unwrap(),
                pattern(7 * bs + bs / 2, 5),
                "{shape:?}"
            );
            assert_eq!(read_all(&mut fs, b"/old.bin").unwrap(), expected_old(bs));
            assert_eq!(read_all(&mut fs, b"/uninit.bin").unwrap(), vec![0; 2 * bs]);
            assert_eq!(read_all(&mut fs, b"/hashed/a.txt").unwrap(), pattern(9, 9));

            let big = fs.lookup(b"/big.bin").unwrap();
            let mut tail = [0xFFu8; 16];
            assert_eq!(fs.read(&big, 1 << 32, &mut tail).unwrap(), 10);
            assert_eq!(tail[..10], [0; 10]);

            // Inline data: a file kept in i_block, a directory kept there
            // and in its attribute, and a file continuing into it.
            assert_eq!(read_all(&mut fs, b"/inline.txt").unwrap(), pattern(30, 8));
            let inline_dir = list(&mut fs, b"/inline dir").unwrap();
            let mut expected_inline = vec![
                (String::from("hello again"), NodeKind::File, 100),
                (String::from("note"), NodeKind::File, 40),
            ];
            if shape.inode_size > 128 {
                expected_inline.push((String::from("long.txt"), NodeKind::File, 100));
                assert_eq!(
                    read_all(&mut fs, b"/inline dir/long.txt").unwrap(),
                    pattern(100, 10)
                );
            }
            assert_eq!(inline_dir, expected_inline, "{shape:?}");
            assert_eq!(
                read_all(&mut fs, b"/inline dir/note").unwrap(),
                pattern(40, 2)
            );
            assert_eq!(list(&mut fs, b"/secret"), Err(FsError::Unsupported));
            // A fast link to a folder, followed by lookups.
            let docs = fs.lookup(b"/docs").unwrap();
            assert_eq!(fs.lookup(b"/link"), Ok(docs));
            let link = fs.lookup_link(b"/link").unwrap();
            assert_eq!(link.kind, NodeKind::Symlink);
            let mut target = [0u8; 256];
            assert_eq!(fs.read_link(&link, &mut target), Ok(4));
            assert_eq!(&target[..4], b"docs");
            assert_eq!(
                read_all(&mut fs, b"/link/note.txt").unwrap(),
                pattern(40, 2)
            );
            assert_eq!(fs.read(&link, 0, &mut target), Err(FsError::NotAFile));
            assert_eq!(fs.read_link(&docs, &mut target), Err(FsError::NotAFile));
            // A slow link, whose target climbs back out of a folder.
            let slow = fs.lookup_link(b"/slow link").unwrap();
            let len = slow_target().len();
            assert_eq!(fs.read_link(&slow, &mut target), Ok(len));
            assert_eq!(target[..len], slow_target()[..]);
            assert_eq!(
                fs.read_link(&slow, &mut target[..len - 1]),
                Err(FsError::InvalidPath)
            );
            assert_eq!(read_all(&mut fs, b"/slow link").unwrap(), pattern(100, 1));
            // An encrypted link is listed but not followed, and can be told
            // apart from other unsupported things.
            assert_eq!(fs.lookup(b"/locked link"), Err(FsError::Unsupported));
            let locked = fs.lookup_link(b"/locked link").unwrap();
            assert_eq!(fs.is_encrypted(&locked), Ok(true));
            let secret = fs.lookup(b"/secret").unwrap();
            assert_eq!(fs.is_encrypted(&secret), Ok(true));
            assert_eq!(fs.is_encrypted(&slow), Ok(false));
            assert_eq!(fs.lookup(b"/HELLO.TXT"), Err(FsError::NotFound));
            assert_eq!(fs.lookup(b"/hello.txt/x"), Err(FsError::NotADirectory));
            let docs = fs.lookup(b"/docs").unwrap();
            assert_eq!(fs.read(&docs, 0, &mut [0u8; 4]), Err(FsError::NotAFile));
        }
    }

    #[test]
    fn refuses_bad_or_unsupported_superblocks() {
        type Damage = fn(&mut Image);
        let cases: [(Damage, FsError); 14] = [
            (
                |i| put_u16(i.sb_mut(), SB_MAGIC, 0x1234),
                FsError::NotThisFormat,
            ),
            (
                |i| put_u32(i.sb_mut(), SB_REV_LEVEL, 2),
                FsError::Unsupported,
            ),
            (|i| set_incompat(i, 0x80_0000), FsError::Unsupported),
            (|i| set_incompat(i, INCOMPAT_MMP), FsError::Unsupported),
            (
                |i| set_incompat(i, INCOMPAT_COMPRESSION),
                FsError::Unsupported,
            ),
            (
                |i| set_incompat(i, INCOMPAT_JOURNAL_DEV),
                FsError::Unsupported,
            ),
            (|i| set_incompat(i, INCOMPAT_DIRDATA), FsError::Unsupported),
            // Changes wait in a journal the volume does not have.
            (|i| set_incompat(i, INCOMPAT_RECOVER), FsError::NeedsCheck),
            (
                |i| put_u32(i.sb_mut(), SB_LOG_BLOCK_SIZE, 7),
                FsError::Unsupported,
            ),
            (
                |i| put_u32(i.sb_mut(), SB_BLOCKS_COUNT_LO, BLOCKS as u32 + 1),
                FsError::Corrupt,
            ),
            (
                |i| put_u16(i.sb_mut(), SB_INODE_SIZE, 100),
                FsError::Corrupt,
            ),
            (
                |i| put_u32(i.sb_mut(), SB_FIRST_DATA_BLOCK, 1),
                FsError::Corrupt,
            ),
            (
                |i| put_u32(i.sb_mut(), SB_INODES_COUNT, 1000),
                FsError::Corrupt,
            ),
            (
                |i| put_u32(i.sb_mut(), SB_BLOCKS_PER_GROUP, 0),
                FsError::Corrupt,
            ),
        ];
        fn set_incompat(image: &mut Image, bit: u32) {
            let sb = image.sb_mut();
            let value = le_u32(sb, SB_FEATURE_INCOMPAT) | bit;
            put_u32(sb, SB_FEATURE_INCOMPAT, value);
        }
        for (damage, error) in cases {
            // The 4 KiB shape, whose first data block must be 0, with
            // checksums kept valid so the damage itself is what is found.
            let mut image = Image::new(META);
            damage(&mut image);
            image.seal_superblock();
            assert_eq!(image.mount_err(), error);
        }

        // A 64-bit volume with a descriptor size that is too small or not
        // a power of two.
        for size in [32u16, 48, 2048] {
            let mut image = Image::new(META);
            put_u16(image.sb_mut(), SB_DESC_SIZE, size);
            image.seal_superblock();
            assert_eq!(image.mount_err(), FsError::Corrupt, "{size}");
        }

        // A first meta block group past the descriptor table.
        let mut image = Image::new(META);
        let sb = image.sb_mut();
        let value = le_u32(sb, SB_FEATURE_INCOMPAT) | INCOMPAT_META_BG;
        put_u32(sb, SB_FEATURE_INCOMPAT, value);
        put_u32(sb, SB_FIRST_META_BG, 5);
        image.seal_superblock();
        assert_eq!(image.mount_err(), FsError::Corrupt);

        // Checksum type other than CRC32C, and a wrong checksum.
        let mut image = Image::new(META);
        image.sb_mut()[SB_CHECKSUM_TYPE] = 2;
        image.seal_superblock();
        assert_eq!(image.mount_err(), FsError::Unsupported);
        let mut image = Image::new(META);
        image.sb_mut()[0x78] ^= 1;
        assert_eq!(image.mount_err(), FsError::Corrupt);

        // Too small to hold a superblock at all.
        let error = Ext4FileSystem::mount(Disk {
            bytes: vec![0; 1536],
        });
        assert!(matches!(error, Err(FsError::NotThisFormat)));
    }

    #[test]
    fn a_volume_marked_unclean_is_reported_but_still_read() {
        for state in [0, STATE_VALID | STATE_ERROR] {
            let mut image = Image::new(META);
            put_u16(image.sb_mut(), SB_STATE, state);
            image.seal_superblock();
            let mut fs = image.mount();
            assert!(fs.is_dirty());
            assert_eq!(read_all(&mut fs, b"/hello.txt").unwrap(), pattern(100, 1));
        }
    }

    #[test]
    fn refuses_metadata_that_fails_its_checksum() {
        // Group descriptors, with either kind of checksum.
        for shape in [META, GDT] {
            let mut image = Image::new(shape);
            let at = image.gdt_block * image.bs + 0x10;
            image.bytes[at] ^= 1;
            assert_eq!(image.mount_err(), FsError::Corrupt, "{shape:?}");
        }

        // An inode: listing its directory finds it.
        let mut image = Image::new(META);
        image.inode_mut(HELLO)[0x10] ^= 1;
        let mut fs = image.mount();
        assert_eq!(list(&mut fs, b"/"), Err(FsError::Corrupt));

        // Both halves of the inode checksum count.
        let mut image = Image::new(META);
        image.inode_mut(NOTE)[I_CHECKSUM_HI as usize] ^= 1;
        let mut fs = image.mount();
        assert_eq!(fs.lookup(b"/docs/note.txt"), Err(FsError::Corrupt));

        // An extent tree block.
        let mut image = Image::new(META);
        let leaf = image.frag_leaf;
        image.block_mut(leaf)[100] ^= 1;
        let mut fs = image.mount();
        assert_eq!(read_all(&mut fs, b"/frag.bin"), Err(FsError::Corrupt));
        assert_eq!(read_all(&mut fs, b"/hello.txt").unwrap(), pattern(100, 1));

        // A directory leaf block, and one without its checksum entry.
        let mut image = Image::new(META);
        let root = image.root_block;
        image.block_mut(root)[40] ^= 1;
        let mut fs = image.mount();
        assert_eq!(fs.lookup(b"/hello.txt"), Err(FsError::Corrupt));
        let mut image = Image::new(META);
        let bs = image.bs;
        let docs = le_u32(&image.inode_mut(DOCS)[I_BLOCK..], 20) as usize;
        let raw = image.block_mut(docs);
        let last = 24;
        put_u16(raw, last + 4, (bs - last) as u16);
        raw[bs - 12..].fill(0);
        let mut fs = image.mount();
        assert_eq!(list(&mut fs, b"/docs"), Err(FsError::Corrupt));

        // The index root of a hashed directory has no checksum entry; that
        // is accepted only when the directory is marked as hashed.
        let mut image = Image::new(META);
        let raw = image.inode_mut(HASHED);
        let flags = le_u32(raw, I_FLAGS) & !INODE_FLAG_INDEX;
        put_u32(raw, I_FLAGS, flags);
        image.seal_inode(HASHED);
        let mut fs = image.mount();
        assert_eq!(fs.lookup(b"/hashed/a.txt"), Err(FsError::Corrupt));
        // ...and only when it has the index root's layout.
        let mut image = Image::new(META);
        let first = image.hashed_blocks[0];
        put_u16(image.block_mut(first), 4, 16);
        let mut fs = image.mount();
        assert_eq!(fs.lookup(b"/hashed/a.txt"), Err(FsError::Corrupt));
    }

    /// Change one entry of an extent node and fix the checksums.
    fn damage_frag_leaf(image: &mut Image, entry: usize, change: impl Fn(&mut [u8])) {
        let leaf = image.frag_leaf;
        let raw = image.block_mut(leaf);
        change(&mut raw[12 + entry * 12..24 + entry * 12]);
        image.seal_extent_block(leaf, FRAG);
    }

    #[test]
    fn refuses_bad_extent_trees() {
        for shape in [PLAIN, META] {
            let blocks = BLOCKS as u32;
            type Damage = fn(&mut Image);
            let cases: [Damage; 11] = [
                // Leaf entries out of order, overlapping, empty, outside
                // the volume, on the superblock, past 2^32.
                |i| damage_frag_leaf(i, 2, |e| put_u32(e, 0, 1)),
                |i| damage_frag_leaf(i, 1, |e| put_u32(e, 0, 1)),
                |i| damage_frag_leaf(i, 0, |e| put_u16(e, 4, 0)),
                |i| damage_frag_leaf(i, 4, |e| put_u32(e, 8, BLOCKS as u32)),
                |i| damage_frag_leaf(i, 4, |e| put_u16(e, 6, 1)),
                |i| damage_frag_leaf(i, 0, |e| put_u32(e, 8, 0)),
                |i| {
                    damage_frag_leaf(i, 4, |e| {
                        put_u32(e, 0, u32::MAX);
                        put_u16(e, 4, 2);
                    })
                },
                // The child's header: magic, depth, entry count.
                |i| {
                    let leaf = i.frag_leaf;
                    put_u16(i.block_mut(leaf), 0, 0xF30B);
                    i.seal_extent_block(leaf, FRAG);
                },
                |i| {
                    let leaf = i.frag_leaf;
                    put_u16(i.block_mut(leaf), 6, 1);
                    i.seal_extent_block(leaf, FRAG);
                },
                |i| {
                    let leaf = i.frag_leaf;
                    put_u16(i.block_mut(leaf), 2, 2000);
                    i.seal_extent_block(leaf, FRAG);
                },
                // The child's first extent must start where the index says.
                |i| damage_frag_leaf(i, 0, |e| put_u32(e, 0, 1)),
            ];
            let _ = blocks;
            for (n, damage) in cases.iter().enumerate() {
                let mut image = Image::new(shape);
                damage(&mut image);
                let mut fs = image.mount();
                assert_eq!(
                    read_all(&mut fs, b"/frag.bin"),
                    Err(FsError::Corrupt),
                    "{n} {shape:?}"
                );
            }

            // The root in the inode: bad magic, too many entries, too deep,
            // an index pointing outside the volume.
            type RootDamage = fn(&mut [u8]);
            let root_cases: [RootDamage; 5] = [
                |b| put_u16(b, 0, 0),
                |b| put_u16(b, 4, 5),
                |b| put_u16(b, 6, 6),
                |b| put_u32(b, 16, BLOCKS as u32),
                |b| put_u16(b, 2, 0),
            ];
            for (n, damage) in root_cases.iter().enumerate() {
                let mut image = Image::new(shape);
                damage(&mut image.inode_mut(FRAG)[I_BLOCK..I_BLOCK + 60]);
                image.seal_inode(FRAG);
                let mut fs = image.mount();
                assert_eq!(
                    read_all(&mut fs, b"/frag.bin"),
                    Err(FsError::Corrupt),
                    "root {n}"
                );
            }
        }
    }

    #[test]
    fn refuses_bad_block_maps() {
        let mut image = Image::new(PLAIN);
        put_u32(&mut image.inode_mut(OLD)[I_BLOCK..], 0, BLOCKS as u32);
        let mut fs = image.mount();
        assert_eq!(read_all(&mut fs, b"/old.bin"), Err(FsError::Corrupt));

        let mut image = Image::new(PLAIN);
        put_u32(&mut image.inode_mut(OLD)[I_BLOCK..], 48, 1);
        let mut fs = image.mount();
        assert_eq!(read_all(&mut fs, b"/old.bin"), Err(FsError::Corrupt));
    }

    #[test]
    fn refuses_damaged_directories() {
        for shape in [PLAIN, SHAPES[4]] {
            type Damage = fn(&mut [u8]);
            // The root block's third entry ("hello.txt") starts at 24.
            let cases: [Damage; 6] = [
                |b| put_u16(b, 24 + 4, 8),
                |b| put_u16(b, 24 + 4, 22),
                |b| put_u16(b, 24 + 4, 0x7FFC),
                |b| b[24 + 6] = 30,
                |b| put_u32(b, 24, 1000),
                |b| put_u32(b, 24, 30),
            ];
            for (n, damage) in cases.iter().enumerate() {
                let mut image = Image::new(shape);
                let root = image.root_block;
                damage(image.block_mut(root));
                let mut fs = image.mount();
                assert_eq!(list(&mut fs, b"/"), Err(FsError::Corrupt), "{n} {shape:?}");
            }
        }

        // An entry naming an inode past the used part of the table.
        let mut image = Image::new(GDT);
        let root = image.root_block;
        put_u32(image.block_mut(root), 24, USED_INODES + 1);
        let mut fs = image.mount();
        assert_eq!(list(&mut fs, b"/"), Err(FsError::Corrupt));

        // A directory whose size is not a whole number of blocks.
        let mut image = Image::new(PLAIN);
        put_u32(image.inode_mut(DOCS), I_SIZE_LO, 1000);
        let mut fs = image.mount();
        assert_eq!(list(&mut fs, b"/docs"), Err(FsError::Corrupt));

        // An extra inode size that runs past the inode.
        let mut image = Image::new(META);
        put_u16(image.inode_mut(HELLO), I_EXTRA_ISIZE, 200);
        image.seal_inode(HELLO);
        let mut fs = image.mount();
        assert_eq!(list(&mut fs, b"/"), Err(FsError::Corrupt));

        // A root that is not a directory.
        let mut image = Image::new(PLAIN);
        put_u16(image.inode_mut(ROOT_INODE), I_MODE, 0x81A4);
        assert_eq!(image.mount_err(), FsError::Corrupt);
    }

    #[test]
    fn refuses_damaged_inline_data() {
        type Damage = fn(&mut Image);
        let cases: [(Damage, &[u8], FsError); 7] = [
            // Without its attribute the long file's size does not fit.
            (
                |i| i.inode_mut(INLINE_LONG)[160] ^= 1,
                b"/inline dir/long.txt",
                FsError::Corrupt,
            ),
            // A value that runs past the end of the inode.
            (
                |i| put_u32(i.inode_mut(INLINE_LONG), 172, 200),
                b"/inline dir/long.txt",
                FsError::Corrupt,
            ),
            // A value kept in an inode of its own.
            (
                |i| put_u32(i.inode_mut(INLINE_LONG), 168, 5),
                b"/inline dir/long.txt",
                FsError::Corrupt,
            ),
            // An attribute entry that runs past the end of the inode.
            (
                |i| i.inode_mut(INLINE_LONG)[164] = 250,
                b"/inline dir/long.txt",
                FsError::Corrupt,
            ),
            // An entry that crosses from i_block into the attribute.
            (
                |i| put_u16(i.inode_mut(INLINE_DIR), I_BLOCK + 4 + 20 + 4, 44),
                b"/inline dir/long.txt",
                FsError::Corrupt,
            ),
            // An entry in the attribute that runs past its end.
            (
                |i| {
                    let at = 256 - 40;
                    put_u16(i.inode_mut(INLINE_DIR), at + 4, 44);
                },
                b"/inline dir/long.txt",
                FsError::Corrupt,
            ),
            // Inline data on a volume without the feature.
            (
                |i| {
                    let sb = i.sb_mut();
                    let incompat = le_u32(sb, SB_FEATURE_INCOMPAT) & !INCOMPAT_INLINE_DATA;
                    put_u32(sb, SB_FEATURE_INCOMPAT, incompat);
                    i.seal_superblock();
                },
                b"/inline dir/note",
                FsError::Corrupt,
            ),
        ];
        for (damage, path, error) in cases {
            let mut image = Image::new(META);
            damage(&mut image);
            image.seal_inode(INLINE_LONG);
            image.seal_inode(INLINE_DIR);
            let mut fs = image.mount();
            assert_eq!(
                read_all(&mut fs, path),
                Err(error),
                "{}",
                String::from_utf8_lossy(path)
            );
        }
    }

    #[test]
    fn a_hole_in_a_directory_is_skipped() {
        let mut image = Image::new(PLAIN);
        // Move the root's second block (holding "hashed" and two links) one
        // block on,
        // leaving logical block 1 a hole.
        let block = image.root_block;
        let root = Image::extent_root(
            &[Image::extent(0, 1, block), Image::extent(2, 1, block + 1)],
            0,
        );
        let bs = image.bs as u32;
        let raw = image.inode_mut(ROOT_INODE);
        raw[I_BLOCK..I_BLOCK + 60].copy_from_slice(&root);
        put_u32(raw, I_SIZE_LO, 3 * bs);
        let mut fs = image.mount();
        let names: Vec<String> = list(&mut fs, b"/")
            .unwrap()
            .into_iter()
            .map(|e| e.0)
            .collect();
        assert_eq!(names.last().unwrap(), "inline dir");
        assert_eq!(names.len(), 14);
    }

    mod journal;

    fn script_contents(name: &str, size: usize) -> Vec<u8> {
        let seed = name.bytes().map(u32::from).sum::<u32>() % 251;
        let mut data: Vec<u8> = (0..size)
            .map(|i| ((seed as usize + i * 7 + (i >> 8)) & 0xFF) as u8)
            .collect();
        if name.starts_with("sparse") && size > 2 * 4096 {
            data[4096..size - 4096].fill(0);
        }
        if name.starts_with("journal magic") && size >= 4 {
            // Starts like a journal block, so the journal must escape it.
            data[..4].copy_from_slice(&[0xC0, 0x3B, 0x39, 0x98]);
        }
        data
    }

    /// Read volumes made by the Linux tools (`mkfs.ext4`, `debugfs`,
    /// `e2fsck`), some with journals still to replay. Runs only when
    /// STARSTRUCK_EXT4_IMAGES names the folder
    /// `scripts/ext4-test-images.py` wrote; CI sets it.
    #[test]
    fn reads_images_made_by_mkfs() {
        let Some(folder) = std::env::var_os("STARSTRUCK_EXT4_IMAGES") else {
            return;
        };
        let folder = std::path::PathBuf::from(folder);
        let mut images = 0;
        let mut paths: Vec<_> = std::fs::read_dir(&folder)
            .unwrap()
            .map(|entry| entry.unwrap().path())
            .filter(|path| path.extension().is_some_and(|extension| extension == "img"))
            .collect();
        paths.sort();
        for path in paths {
            images += 1;
            let manifest = std::fs::read_to_string(path.with_extension("txt")).unwrap();
            let disk = Disk {
                bytes: std::fs::read(&path).unwrap(),
            };
            let mut lines = manifest.lines();
            let expect = lines.next().unwrap();
            if let Some(error) = expect.strip_prefix("refuse ") {
                let got = Ext4FileSystem::mount(disk).err();
                assert_eq!(
                    std::format!("{got:?}"),
                    std::format!("Some({error})"),
                    "{}",
                    path.display()
                );
                continue;
            }
            let mut words = expect.split(' ');
            let inline_allowed = words.next() == Some("inline");
            let replayed = words.any(|word| word == "replayed");
            let mut fs = Ext4FileSystem::mount(disk)
                .unwrap_or_else(|error| panic!("{}: {error:?}", path.display()));
            assert_eq!(fs.replayed_journal(), replayed, "{}", path.display());
            let mut expected_files: Vec<(String, u64)> = Vec::new();
            let mut expected_dirs: Vec<String> = Vec::new();
            // Path, target and where the link leads.
            let mut expected_links: Vec<(String, String, String)> = Vec::new();
            for line in lines {
                let (size, name) = line.split_once('\t').unwrap();
                if size == "dir" {
                    expected_dirs.push(String::from(name));
                } else if size == "link" {
                    let mut fields = name.split('\t').map(String::from);
                    let mut field = || fields.next().unwrap();
                    expected_links.push((field(), field(), field()));
                } else {
                    expected_files.push((String::from(name), size.parse().unwrap()));
                }
            }
            // Walk every directory the manifest names.
            let mut found_files: Vec<(String, u64)> = Vec::new();
            let mut found_dirs: Vec<String> = Vec::new();
            let mut found_links: Vec<(String, u64)> = Vec::new();
            let mut pending = vec![String::new()];
            let mut inline_refused = 0;
            while let Some(dir) = pending.pop() {
                let path_name = if dir.is_empty() {
                    String::from("/")
                } else {
                    std::format!("/{dir}")
                };
                let listed = match list(&mut fs, path_name.as_bytes()) {
                    Ok(listed) => listed,
                    Err(FsError::Unsupported) if inline_allowed => {
                        inline_refused += 1;
                        // Count its files as found; the manifest cannot
                        // be checked inside an inline directory.
                        let prefix = std::format!("{dir}/");
                        found_files.extend(
                            expected_files
                                .iter()
                                .filter(|(n, _)| n.starts_with(&prefix))
                                .cloned(),
                        );
                        found_dirs.extend(
                            expected_dirs
                                .iter()
                                .filter(|n| n.starts_with(&prefix))
                                .cloned(),
                        );
                        found_links.extend(
                            expected_links
                                .iter()
                                .filter(|(n, _, _)| n.starts_with(&prefix))
                                .map(|(n, target, _)| (n.clone(), target.len() as u64)),
                        );
                        continue;
                    }
                    Err(error) => panic!("{}: {path_name}: {error:?}", path.display()),
                };
                for (name, kind, size) in listed {
                    if name == "lost+found" {
                        continue;
                    }
                    let full = if dir.is_empty() {
                        name
                    } else {
                        std::format!("{dir}/{name}")
                    };
                    match kind {
                        NodeKind::Directory => {
                            found_dirs.push(full.clone());
                            pending.push(full);
                        }
                        NodeKind::File => found_files.push((full, size)),
                        NodeKind::Symlink => found_links.push((full, size)),
                    }
                }
            }
            found_dirs.retain(|d| !d.is_empty());
            expected_files.sort();
            found_files.sort();
            expected_dirs.sort();
            found_dirs.sort();
            assert_eq!(found_dirs, expected_dirs, "{}", path.display());
            assert_eq!(found_files, expected_files, "{}", path.display());
            let mut wanted_links: Vec<(String, u64)> = expected_links
                .iter()
                .map(|(name, target, _)| (name.clone(), target.len() as u64))
                .collect();
            wanted_links.sort();
            found_links.sort();
            assert_eq!(found_links, wanted_links, "{}", path.display());
            for (name, target, leads) in &expected_links {
                let at = std::format!("/{name}");
                let link = match fs.lookup_link(at.as_bytes()) {
                    Ok(link) => link,
                    Err(FsError::Unsupported) if inline_allowed => {
                        inline_refused += 1;
                        continue;
                    }
                    Err(error) => panic!("{}: {name}: {error:?}", path.display()),
                };
                let mut read = [0u8; 4096];
                match fs.read_link(&link, &mut read) {
                    Ok(len) => assert_eq!(
                        &read[..len],
                        target.as_bytes(),
                        "{}: {name}",
                        path.display()
                    ),
                    Err(FsError::Unsupported) if inline_allowed => {
                        inline_refused += 1;
                        continue;
                    }
                    Err(error) => panic!("{}: {name}: {error:?}", path.display()),
                }
                let followed = fs.lookup(at.as_bytes());
                if leads == "-" {
                    assert!(followed.is_err(), "{}: {name}", path.display());
                } else {
                    let end = std::format!("/{leads}");
                    assert_eq!(
                        followed,
                        fs.lookup(end.as_bytes()),
                        "{}: {name}",
                        path.display()
                    );
                }
            }
            for (name, size) in &expected_files {
                let path_name = std::format!("/{name}");
                let file = std::path::Path::new(name.as_str());
                let base = file.file_name().unwrap().to_str().unwrap();
                match read_all(&mut fs, path_name.as_bytes()) {
                    Ok(data) => assert!(
                        data == script_contents(base, *size as usize),
                        "{}: {name}",
                        path.display()
                    ),
                    Err(FsError::Unsupported) if inline_allowed => inline_refused += 1,
                    Err(error) => panic!("{}: {name}: {error:?}", path.display()),
                }
            }
            if inline_allowed {
                assert!(inline_refused > 0, "{}: nothing was inline", path.display());
            }
            assert_eq!(fs.lookup(b"/nothing here"), Err(FsError::NotFound));
        }
        assert!(images > 0, "no images in {}", folder.display());
    }
}
