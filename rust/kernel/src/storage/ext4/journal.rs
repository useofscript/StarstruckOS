//! Read-only replay of an ext3 or ext4 journal (JBD2).
//!
//! Linux writes every change to ext3 and ext4 metadata to the journal
//! first, then to its place on the disk. A volume Linux did not unmount
//! cleanly (power cut, crash, unplugged disk) can have committed changes
//! that only the journal holds; the superblock says so with the
//! `needs_recovery` feature. Linux and `e2fsck` replay those changes by
//! copying them to their places. This reader cannot write, so it replays
//! them in memory instead: when a block is read, the newest committed copy
//! of it in the journal is read in its place. The disk is never changed,
//! and a later Linux mount replays the journal as usual.
//!
//! The overlay keeps no table of replayed blocks, so its memory use does
//! not grow with the journal: at mount, one walk over the log checks it
//! and sets a bit per journaled block in a small fixed filter. A read of
//! a block whose bit is clear goes straight to the disk; that is nearly
//! every read, since the journal mostly holds metadata. For the others the
//! log is walked again to find the block's newest copy, and the answer is
//! kept in a small cache. The walk follows the replay rules of Linux's
//! `fs/jbd2/recovery.c`: transactions in order up to the first one without
//! a valid commit block, revoke records cancelling earlier copies (and
//! copies in their own transaction), and escaped blocks getting their first
//! four bytes back.
//!
//! Checked, and refused as [`FsError::NeedsCheck`] when wrong: the journal
//! superblock's checksum, every descriptor and revoke block's checksum in
//! a committed transaction, and the checksum of each journaled block when
//! it is first used (with `journal_csum_v2` or `v3`, which `metadata_csum`
//! volumes use). A commit block that fails its checksum ends the log there,
//! as in Linux. Refused as [`FsError::Unsupported`]: fast commits,
//! asynchronous commits, the old version 1 transaction checksums and any
//! journal feature this module does not know. Everything read from the
//! journal is range-checked, and every walk is bounded by the journal's
//! length.

use super::*;

const MAGIC: u32 = 0xC03B_3998;

const BLOCK_DESCRIPTOR: u32 = 1;
const BLOCK_COMMIT: u32 = 2;
const BLOCK_SUPER_V1: u32 = 3;
const BLOCK_SUPER_V2: u32 = 4;
const BLOCK_REVOKE: u32 = 5;

/// Every journal block starts with magic, type and sequence.
const HEADER_LEN: usize = 12;

// Journal superblock fields, all big-endian.
const JSB_LEN: usize = 1024;
const JSB_BLOCK_SIZE: usize = 0x0C;
const JSB_MAX_LEN: usize = 0x10;
const JSB_FIRST: usize = 0x14;
const JSB_SEQUENCE: usize = 0x18;
const JSB_START: usize = 0x1C;
const JSB_COMPAT: usize = 0x24;
const JSB_INCOMPAT: usize = 0x28;
const JSB_RO_COMPAT: usize = 0x2C;
const JSB_UUID: usize = 0x30;
const JSB_CHECKSUM_TYPE: usize = 0x50;
const JSB_CHECKSUM: usize = 0xFC;

const COMPAT_CHECKSUM: u32 = 0x01;
const INCOMPAT_REVOKE: u32 = 0x01;
const INCOMPAT_64BIT: u32 = 0x02;
const INCOMPAT_CSUM_V2: u32 = 0x08;
const INCOMPAT_CSUM_V3: u32 = 0x10;
/// Journal features this module replays. Asynchronous commits (0x04),
/// fast commits (0x20) and anything unknown are refused.
const INCOMPAT_KNOWN: u32 = INCOMPAT_REVOKE | INCOMPAT_64BIT | INCOMPAT_CSUM_V2 | INCOMPAT_CSUM_V3;
const CHECKSUM_CRC32C: u8 = 4;

// Descriptor block tags. The flags are read as 16 bits at byte 6 in every
// tag format, as Linux does.
const TAG_ESCAPE: u16 = 0x1;
const TAG_SAME_UUID: u16 = 0x2;
const TAG_LAST: u16 = 0x8;
const TAG_MAX_LEN: usize = 16;
const UUID_LEN: u32 = 16;
/// Checksum at the end of descriptor and revoke blocks.
const TAIL_LEN: u32 = 4;

const REVOKE_HEADER_LEN: u32 = 16;
const COMMIT_CHECKSUM: u64 = 16;
const COMMIT_SECONDS: usize = 0x30;

/// Bits in the filter of journaled blocks (2 KiB).
const FILTER_BITS: usize = 1 << 14;
/// Lookups whose answers are kept.
const CACHE_LEN: usize = 8;

/// Put back the four bytes Linux replaced in an escaped block: a block
/// that starts like a journal block is stored with its first word zeroed.
pub(super) fn restore_magic(block_start: &mut [u8]) {
    block_start[..4].copy_from_slice(&MAGIC.to_be_bytes());
}

fn be_u32(bytes: &[u8], offset: usize) -> u32 {
    u32::from_be_bytes([
        bytes[offset],
        bytes[offset + 1],
        bytes[offset + 2],
        bytes[offset + 3],
    ])
}

fn be_u16(bytes: &[u8], offset: usize) -> u16 {
    u16::from_be_bytes([bytes[offset], bytes[offset + 1]])
}

fn filter_bit(block: u64) -> usize {
    (block.wrapping_mul(0x9E37_79B9_7F4A_7C15) >> (64 - FILTER_BITS.trailing_zeros())) as usize
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum Sums {
    None,
    /// 16-bit block checksums in the tags.
    V2,
    /// 32-bit block checksums in the tags.
    V3,
}

/// How the log is laid out. Fixed once the journal superblock is read.
#[derive(Clone, Copy)]
struct Layout {
    /// The journal inode, as on the disk.
    inode: Inode,
    /// First log block; block 0 is the journal superblock.
    first: u32,
    /// Journal length in blocks: the log wraps from here to `first`.
    last: u32,
    tag_len: u32,
    wide: bool,
    sums: Sums,
    seed: u32,
}

impl Layout {
    fn next(&self, block: u32) -> u32 {
        if block + 1 >= self.last {
            self.first
        } else {
            block + 1
        }
    }

    /// Bytes at the end of descriptor and revoke blocks that hold their
    /// checksum.
    fn tail(&self) -> u32 {
        if self.sums == Sums::None { 0 } else { TAIL_LEN }
    }
}

/// A journaled copy of a volume block.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) struct Logged {
    /// Volume block that holds the copy.
    block: u64,
    /// Its first four bytes must be put back (see [`restore_magic`]).
    escaped: bool,
}

#[derive(Clone, Copy)]
struct CacheEntry {
    block: u64,
    found: Option<Logged>,
}

/// The committed part of the log of a volume that needs recovery.
pub(super) struct Journal {
    layout: Layout,
    start: u32,
    start_seq: u32,
    /// First transaction not replayed.
    end_seq: u32,
    /// One bit per hash of every journaled block number.
    filter: [u8; FILTER_BITS / 8],
    cache: [Option<CacheEntry>; CACHE_LEN],
    cache_next: usize,
}

impl Journal {
    fn may_hold(&self, block: u64) -> bool {
        let bit = filter_bit(block);
        self.filter[bit / 8] & (1 << (bit % 8)) != 0
    }

    fn cached(&self, block: u64) -> Option<Option<Logged>> {
        self.cache
            .iter()
            .flatten()
            .find(|entry| entry.block == block)
            .map(|entry| entry.found)
    }

    fn remember(&mut self, block: u64, found: Option<Logged>) {
        self.cache[self.cache_next] = Some(CacheEntry { block, found });
        self.cache_next = (self.cache_next + 1) % CACHE_LEN;
    }
}

/// One thing found in the log.
#[derive(Clone, Copy, Debug)]
enum Step {
    /// A journaled copy of volume block `target`, in log block `at`.
    Tag {
        target: u64,
        at: u32,
        flags: u16,
        checksum: u32,
    },
    /// Earlier copies of `target` must not be replayed.
    Revoke { target: u64 },
    /// The transaction is committed. `sound` is false when the commit
    /// block fails its checksum; `damaged` when a descriptor or revoke
    /// block of the transaction did.
    Commit {
        seconds: u64,
        sound: bool,
        damaged: bool,
    },
    /// The log ends before this transaction.
    End,
}

/// Where a walk over the log is.
struct Walk {
    /// Next log block to read a header from.
    next: u32,
    /// Transaction being read.
    seq: u32,
    /// Stop before this transaction, if set.
    stop: Option<u32>,
    /// Log blocks passed, to bound the walk.
    passed: u32,
    /// The descriptor or revoke block being read: its log block, type,
    /// the offset of its next entry and the end of its entries.
    block: Option<(u32, u32, u32, u32)>,
    /// Log block of the next tag's data.
    data: u32,
    damaged: bool,
}

impl Walk {
    fn new(journal_start: u32, seq: u32, stop: Option<u32>) -> Self {
        Self {
            next: journal_start,
            seq,
            stop,
            passed: 0,
            block: None,
            data: 0,
            damaged: false,
        }
    }
}

impl<D: BlockDevice> Ext4FileSystem<D> {
    /// Read the disk as it is while `f` runs. The sector cache is emptied
    /// on the way in and out, so no sector read one way is used the other.
    fn with_raw<T>(&mut self, f: impl FnOnce(&mut Self) -> T) -> T {
        let was = self.raw;
        self.raw = true;
        self.sector_lba = None;
        let result = f(self);
        self.raw = was;
        self.sector_lba = None;
        result
    }

    /// Where to read `sectors` sectors starting at `lba` (at least one):
    /// the first source sector, how many can be read from there in one
    /// transfer, and whether the first of them starts an escaped block.
    pub(super) fn source_run(
        &mut self,
        lba: u64,
        sectors: usize,
    ) -> Result<(u64, usize, bool), FsError> {
        if self.raw || self.journal.is_none() {
            return Ok((lba, sectors, false));
        }
        let per_block = self.block_size / SECTOR_SIZE as u64;
        let block = lba / per_block;
        let within = lba % per_block;
        let in_block = ((per_block - within) as usize).min(sectors);
        if let Some(logged) = self.logged_copy(block)? {
            let source = logged.block * per_block + within;
            return Ok((source, in_block, logged.escaped && within == 0));
        }
        let mut count = in_block;
        let mut next = block + 1;
        while count < sectors {
            if self.logged_copy(next)?.is_some() {
                break;
            }
            count += (per_block as usize).min(sectors - count);
            next += 1;
        }
        Ok((lba, count, false))
    }

    /// The newest committed copy of volume block `block` in the journal.
    fn logged_copy(&mut self, block: u64) -> Result<Option<Logged>, FsError> {
        let Some(journal) = &self.journal else {
            return Ok(None);
        };
        if !journal.may_hold(block) {
            return Ok(None);
        }
        if let Some(found) = journal.cached(block) {
            return Ok(found);
        }
        let (layout, start, start_seq, end_seq) = (
            journal.layout,
            journal.start,
            journal.start_seq,
            journal.end_seq,
        );
        let found =
            self.with_raw(|fs| fs.find_logged(&layout, start, start_seq, end_seq, block))?;
        if let Some(journal) = &mut self.journal {
            journal.remember(block, found);
        }
        Ok(found)
    }

    /// Walk the committed log for the copy of `block` that Linux would
    /// replay last, and check it against its tag's checksum.
    fn find_logged(
        &mut self,
        layout: &Layout,
        start: u32,
        start_seq: u32,
        end_seq: u32,
        block: u64,
    ) -> Result<Option<Logged>, FsError> {
        let mut walk = Walk::new(start, start_seq, Some(end_seq));
        // The copy, its tag's flags and checksum, and its transaction.
        let mut best: Option<(u32, u16, u32, u32)> = None;
        let mut revoked_in: Option<u32> = None;
        loop {
            match self.next_step(layout, &mut walk)? {
                Step::Tag {
                    target,
                    at,
                    flags,
                    checksum,
                } if target == block => {
                    // A revoke record also cancels copies later in its
                    // own transaction.
                    if revoked_in != Some(walk.seq) {
                        best = Some((at, flags, checksum, walk.seq));
                    }
                }
                Step::Revoke { target } if target == block => {
                    best = None;
                    revoked_in = Some(walk.seq);
                }
                Step::End => break,
                _ => {}
            }
        }
        if walk.seq != end_seq {
            // The log changed under us, or the walks disagree.
            return Err(FsError::NeedsCheck);
        }
        let Some((at, flags, checksum, seq)) = best else {
            return Ok(None);
        };
        let offset = self.log_offset(layout, at)?;
        if layout.sums != Sums::None {
            let crc = crc32c(layout.seed, &seq.to_be_bytes());
            let crc = self.checksum(Crc::C32, crc, offset, self.block_size, None)?;
            let matches = match layout.sums {
                Sums::V3 => crc == checksum,
                _ => crc & 0xFFFF == checksum,
            };
            if !matches {
                return Err(FsError::NeedsCheck);
            }
        }
        Ok(Some(Logged {
            block: offset >> self.block_shift,
            escaped: flags & TAG_ESCAPE != 0,
        }))
    }

    /// Byte offset on the volume of log block `log`.
    fn log_offset(&mut self, layout: &Layout, log: u32) -> Result<u64, FsError> {
        if log >= layout.last {
            return Err(FsError::Corrupt);
        }
        if let Some((first, block, count)) = self.journal_run
            && log >= first
            && u64::from(log - first) < count
        {
            return self.block_offset(block + u64::from(log - first));
        }
        let run = self.map(&layout.inode, u64::from(log))?;
        let block = run.physical.ok_or(FsError::Corrupt)?;
        self.journal_run = Some((log, block, run.blocks));
        self.block_offset(block)
    }

    /// Copy bytes from log block `log`, starting `offset` bytes in.
    fn read_log(
        &mut self,
        layout: &Layout,
        log: u32,
        offset: u32,
        out: &mut [u8],
    ) -> Result<(), FsError> {
        let base = self.log_offset(layout, log)?;
        self.read_bytes(base + u64::from(offset), out)
    }

    /// Whether log block `log` matches the big-endian CRC32C at byte
    /// `field`, computed with that field read as zeros.
    fn log_block_sound(&mut self, layout: &Layout, log: u32, field: u64) -> Result<bool, FsError> {
        if layout.sums == Sums::None {
            return Ok(true);
        }
        let base = self.log_offset(layout, log)?;
        let crc = self.checksum(
            Crc::C32,
            layout.seed,
            base,
            self.block_size,
            Some((base + field, 4)),
        )?;
        let mut stored = [0u8; 4];
        self.read_bytes(base + field, &mut stored)?;
        Ok(crc == be_u32(&stored, 0))
    }

    /// The next thing in the log. Reads the disk as it is: call only
    /// inside [`with_raw`](Self::with_raw).
    fn next_step(&mut self, layout: &Layout, walk: &mut Walk) -> Result<Step, FsError> {
        // The whole log fits in the journal; a walk past that has met a
        // loop that only damage can make.
        let longest = layout.last - layout.first;
        loop {
            if let Some((at, kind, offset, end)) = walk.block {
                if kind == BLOCK_DESCRIPTOR {
                    if offset + layout.tag_len > end {
                        walk.block = None;
                        walk.next = walk.data;
                        continue;
                    }
                    let mut tag = [0u8; TAG_MAX_LEN];
                    let tag = &mut tag[..layout.tag_len as usize];
                    self.read_log(layout, at, offset, tag)?;
                    let flags = be_u16(tag, 6);
                    let mut target = u64::from(be_u32(tag, 0));
                    if layout.wide {
                        target |= u64::from(be_u32(tag, 8)) << 32;
                    }
                    let checksum = match layout.sums {
                        Sums::V3 => be_u32(tag, 12),
                        Sums::V2 => u32::from(be_u16(tag, 4)),
                        Sums::None => 0,
                    };
                    let mut after = offset + layout.tag_len;
                    if flags & TAG_SAME_UUID == 0 {
                        after += UUID_LEN;
                    }
                    if flags & TAG_LAST != 0 {
                        after = end;
                    }
                    walk.block = Some((at, kind, after, end));
                    let data = walk.data;
                    walk.data = layout.next(data);
                    walk.passed += 1;
                    if walk.passed > longest {
                        return Err(FsError::NeedsCheck);
                    }
                    return Ok(Step::Tag {
                        target,
                        at: data,
                        flags,
                        checksum,
                    });
                }
                let record = if layout.wide { 8 } else { 4 };
                if offset + record > end {
                    walk.block = None;
                    continue;
                }
                let mut raw = [0u8; 8];
                let raw = &mut raw[..record as usize];
                self.read_log(layout, at, offset, raw)?;
                let target = if layout.wide {
                    (u64::from(be_u32(raw, 0)) << 32) | u64::from(be_u32(raw, 4))
                } else {
                    u64::from(be_u32(raw, 0))
                };
                walk.block = Some((at, kind, offset + record, end));
                return Ok(Step::Revoke { target });
            }

            if walk.stop == Some(walk.seq) {
                return Ok(Step::End);
            }
            let at = walk.next;
            let mut header = [0u8; HEADER_LEN + 4];
            self.read_log(layout, at, 0, &mut header)?;
            if be_u32(&header, 0) != MAGIC || be_u32(&header, 8) != walk.seq {
                return Ok(Step::End);
            }
            walk.passed += 1;
            if walk.passed > longest {
                return Err(FsError::NeedsCheck);
            }
            walk.next = layout.next(at);
            let block_end = self.block_size as u32 - layout.tail();
            match be_u32(&header, 4) {
                BLOCK_DESCRIPTOR => {
                    if !self.log_block_sound(layout, at, u64::from(block_end))? {
                        walk.damaged = true;
                    }
                    walk.block = Some((at, BLOCK_DESCRIPTOR, HEADER_LEN as u32, block_end));
                    walk.data = walk.next;
                }
                BLOCK_REVOKE => {
                    if !self.log_block_sound(layout, at, u64::from(block_end))? {
                        walk.damaged = true;
                    }
                    let used = be_u32(&header, HEADER_LEN);
                    if used > block_end || used < REVOKE_HEADER_LEN {
                        walk.damaged = true;
                    }
                    let end = used.min(block_end);
                    walk.block = Some((at, BLOCK_REVOKE, REVOKE_HEADER_LEN, end));
                }
                BLOCK_COMMIT => {
                    let sound = self.log_block_sound(layout, at, COMMIT_CHECKSUM)?;
                    let mut time = [0u8; 8];
                    self.read_log(layout, at, COMMIT_SECONDS as u32, &mut time)?;
                    let damaged = walk.damaged;
                    walk.damaged = false;
                    walk.seq = walk.seq.wrapping_add(1);
                    return Ok(Step::Commit {
                        seconds: u64::from_be_bytes(time),
                        sound,
                        damaged,
                    });
                }
                // Anything else ends the log, as in Linux.
                _ => return Ok(Step::End),
            }
        }
    }

    /// Read the journal of a volume that needs recovery, check its
    /// committed part and get ready to read through it. Leaves
    /// `self.journal` empty when there is nothing to replay.
    pub(super) fn open_journal(&mut self) -> Result<(), FsError> {
        let journal = self.with_raw(Self::read_journal);
        // The journal inode's group was read from the disk as it is.
        self.group_cache = None;
        self.journal = journal?;
        Ok(())
    }

    fn read_journal(&mut self) -> Result<Option<Journal>, FsError> {
        if self.compat & COMPAT_HAS_JOURNAL == 0 || self.journal_inum == 0 {
            // Changes are waiting in a journal the volume does not have.
            return Err(FsError::NeedsCheck);
        }
        let inode = self.read_inode(self.journal_inum)?;
        if inode.kind != InodeKind::File {
            return Err(FsError::Corrupt);
        }
        if inode.flags & (INODE_FLAGS_UNREADABLE | INODE_FLAG_INLINE_DATA) != 0 {
            return Err(FsError::Unsupported);
        }
        let blocks = inode.size >> self.block_shift;
        if blocks < 2 {
            return Err(FsError::Corrupt);
        }
        let mut layout = Layout {
            inode,
            first: 1,
            last: u32::try_from(blocks).unwrap_or(u32::MAX),
            tag_len: 0,
            wide: false,
            sums: Sums::None,
            seed: 0,
        };
        let mut jsb = [0u8; JSB_LEN];
        self.read_log(&layout, 0, 0, &mut jsb)?;
        let version = be_u32(&jsb, 4);
        if be_u32(&jsb, 0) != MAGIC || !(BLOCK_SUPER_V1..=BLOCK_SUPER_V2).contains(&version) {
            return Err(FsError::Corrupt);
        }
        if u64::from(be_u32(&jsb, JSB_BLOCK_SIZE)) != self.block_size {
            return Err(FsError::Corrupt);
        }
        let max_len = be_u32(&jsb, JSB_MAX_LEN);
        let first = be_u32(&jsb, JSB_FIRST);
        if max_len > layout.last || first == 0 || first >= max_len {
            return Err(FsError::Corrupt);
        }
        let (compat, incompat, ro_compat) = if version == BLOCK_SUPER_V2 {
            (
                be_u32(&jsb, JSB_COMPAT),
                be_u32(&jsb, JSB_INCOMPAT),
                be_u32(&jsb, JSB_RO_COMPAT),
            )
        } else {
            (0, 0, 0)
        };
        if incompat & !INCOMPAT_KNOWN != 0 || ro_compat != 0 {
            return Err(FsError::Unsupported);
        }
        let v2 = incompat & INCOMPAT_CSUM_V2 != 0;
        let v3 = incompat & INCOMPAT_CSUM_V3 != 0;
        if v2 && v3 {
            return Err(FsError::Corrupt);
        }
        if compat & COMPAT_CHECKSUM != 0 && !v2 && !v3 {
            // Version 1 checksums cover whole transactions; not replayed.
            return Err(FsError::Unsupported);
        }
        layout.first = first;
        layout.last = max_len;
        layout.wide = incompat & INCOMPAT_64BIT != 0;
        layout.sums = match (v2, v3) {
            (true, _) => Sums::V2,
            (_, true) => Sums::V3,
            _ => Sums::None,
        };
        if layout.sums != Sums::None {
            if jsb[JSB_CHECKSUM_TYPE] != CHECKSUM_CRC32C {
                return Err(FsError::Unsupported);
            }
            let crc = crc32c(crc32c(!0, &jsb[..JSB_CHECKSUM]), &[0; 4]);
            let crc = crc32c(crc, &jsb[JSB_CHECKSUM + 4..]);
            if crc != be_u32(&jsb, JSB_CHECKSUM) {
                return Err(FsError::NeedsCheck);
            }
            layout.seed = crc32c(!0, &jsb[JSB_UUID..JSB_UUID + UUID_LEN as usize]);
        }
        layout.tag_len = match layout.sums {
            Sums::V3 => 16,
            sums => 8 + if sums == Sums::V2 { 2 } else { 0 } + if layout.wide { 4 } else { 0 },
        };

        // A log start of 0 means the journal was emptied before the
        // crash: nothing to replay.
        let start = be_u32(&jsb, JSB_START);
        if start == 0 {
            return Ok(None);
        }
        if start < first || start >= max_len {
            return Err(FsError::Corrupt);
        }
        let start_seq = be_u32(&jsb, JSB_SEQUENCE);

        let mut journal = Journal {
            layout,
            start,
            start_seq,
            end_seq: start_seq,
            filter: [0; FILTER_BITS / 8],
            cache: [None; CACHE_LEN],
            cache_next: 0,
        };
        let mut walk = Walk::new(start, start_seq, None);
        let mut last_seconds = 0;
        // A tag in the current transaction names a block outside the
        // volume.
        let mut outside = false;
        loop {
            match self.next_step(&layout, &mut walk)? {
                Step::Tag { target, .. } => {
                    if target >= self.blocks_count {
                        outside = true;
                    } else {
                        let bit = filter_bit(target);
                        journal.filter[bit / 8] |= 1 << (bit % 8);
                    }
                }
                Step::Revoke { .. } => {}
                Step::Commit {
                    seconds,
                    sound,
                    damaged,
                } => {
                    let seq = walk.seq.wrapping_sub(1);
                    // A commit older than the one before it is left over
                    // from an earlier use of the journal: the log ends.
                    if seconds < last_seconds && (damaged || !sound) {
                        journal.end_seq = seq;
                        break;
                    }
                    if damaged || outside {
                        return Err(FsError::NeedsCheck);
                    }
                    if !sound {
                        // Linux replays the transactions before it and
                        // records an error; so does this reader.
                        journal.end_seq = seq;
                        break;
                    }
                    last_seconds = seconds;
                    outside = false;
                    journal.end_seq = walk.seq;
                }
                Step::End => break,
            }
        }
        if journal.end_seq == start_seq {
            return Ok(None);
        }
        Ok(Some(journal))
    }
}
