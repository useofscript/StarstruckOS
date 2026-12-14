//! Read-only ext2 reader.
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
//! listing always ends. The reader allocates nothing and never writes.

use super::block::BlockDevice;
use super::fs::{DirCursor, DirEntry, FileSystem, FsError, Node, NodeKind};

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

const INODE_FLAG_COMPRESSED: u32 = 0x0000_0200;
const INODE_FLAG_EXTENTS: u32 = 0x0008_0000;
const INODE_FLAG_INLINE_DATA: u32 = 0x1000_0000;
const INODE_FLAGS_UNSUPPORTED: u32 =
    INODE_FLAG_COMPRESSED | INODE_FLAG_EXTENTS | INODE_FLAG_INLINE_DATA;

const MODE_TYPE_MASK: u16 = 0xF000;
const MODE_DIRECTORY: u16 = 0x4000;
const MODE_REGULAR: u16 = 0x8000;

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

#[derive(Clone, Copy, Debug)]
struct Inode {
    kind: InodeKind,
    size: u64,
    flags: u32,
    blocks: [u32; 15],
}

/// A mounted ext2 volume.
pub struct Ext2FileSystem<D: BlockDevice> {
    device: D,
    block_size: u64,
    blocks_count: u64,
    first_data_block: u64,
    inodes_count: u32,
    inodes_per_group: u32,
    inode_size: u64,
    /// Whether directory entries carry a type byte after a one-byte length.
    typed_entries: bool,
    /// Whether regular files keep the upper 32 bits of their size.
    large_sizes: bool,
    sector: [u8; SECTOR_SIZE],
    sector_lba: Option<u64>,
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
            inodes_count,
            inodes_per_group,
            inode_size,
            typed_entries: incompat & INCOMPAT_FILETYPE != 0,
            large_sizes: rev_level >= 1,
            sector: [0; SECTOR_SIZE],
            sector_lba: None,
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

    /// Copy `out.len()` bytes starting at byte `offset` of the device.
    fn read_bytes(&mut self, mut offset: u64, out: &mut [u8]) -> Result<(), FsError> {
        let mut done = 0;
        while done < out.len() {
            let lba = offset / SECTOR_SIZE as u64;
            if self.sector_lba != Some(lba) {
                self.sector_lba = None;
                self.device.read_blocks(lba, 1, &mut self.sector)?;
                self.sector_lba = Some(lba);
            }
            let within = (offset % SECTOR_SIZE as u64) as usize;
            let count = (SECTOR_SIZE - within).min(out.len() - done);
            out[done..done + count].copy_from_slice(&self.sector[within..within + count]);
            done += count;
            offset += count as u64;
        }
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

    fn read_inode(&mut self, number: u32) -> Result<Inode, FsError> {
        if number == 0 || number > self.inodes_count {
            return Err(FsError::Corrupt);
        }
        let group = u64::from((number - 1) / self.inodes_per_group);
        let index = u64::from((number - 1) % self.inodes_per_group);
        // The descriptor table was checked at mount to cover every group.
        let descriptor =
            (self.first_data_block + 1) * self.block_size + group * GROUP_DESCRIPTOR_SIZE;
        let mut table = [0u8; 4];
        self.read_bytes(descriptor + 8, &mut table)?;
        let table_start = self.block_offset(u64::from(le_u32(&table, 0)))?;
        let table_end = table_start + u64::from(self.inodes_per_group) * self.inode_size;
        if table_end > self.blocks_count * self.block_size {
            return Err(FsError::Corrupt);
        }
        let mut raw = [0u8; INODE_READ_LEN];
        self.read_bytes(table_start + index * self.inode_size, &mut raw)?;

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

    /// A one-group ext2 volume laid out the way `mke2fs` does: superblock,
    /// group descriptors, two bitmaps (left empty; the reader ignores them),
    /// the inode table, then data. Directories are written by `finish`.
    pub(crate) struct Image {
        bytes: Vec<u8>,
        block_size: u64,
        inode_size: u64,
        inode_table: u64,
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
            let first_data_block = u64::from(block_size == 1024);
            let inode_table = first_data_block + 4;
            let table_blocks = (u64::from(INODES) * inode_size).div_ceil(block_size);
            let mut image = Self {
                bytes: vec![0; (blocks * block_size) as usize],
                block_size,
                inode_size,
                inode_table,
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
            put_u32(sb, 32, (block_size * 8) as u32);
            put_u32(sb, 40, INODES);
            put_u16(sb, 56, MAGIC);
            put_u32(sb, 76, 1);
            put_u32(sb, 84, 11);
            put_u16(sb, 88, inode_size as u16);
            put_u32(sb, 96, if typed { INCOMPAT_FILETYPE } else { 0 });
            let descriptor = ((first_data_block + 1) * block_size) as usize;
            put_u32(&mut image.bytes, descriptor, (first_data_block + 2) as u32);
            put_u32(
                &mut image.bytes,
                descriptor + 4,
                (first_data_block + 3) as u32,
            );
            put_u32(&mut image.bytes, descriptor + 8, inode_table as u32);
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
            let pointers = self.store(data, sparse);
            self.set_inode(number, MODE_REGULAR | 0o644, data.len() as u64, &pointers);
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
                let pointers = self.store(&content, false);
                self.set_inode(
                    *dir,
                    MODE_DIRECTORY | 0o755,
                    content.len() as u64,
                    &pointers,
                );
            }
            self.bytes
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
}
