//! Journal replay tests. The journals here are written by a small writer of
//! this test's own, following the JBD2 format, so they check the reader
//! against an independent description of the format; the CI step that runs
//! `scripts/ext4-test-images.py` checks it against e2fsprogs' own writer.

use super::*;

const J_MAGIC: u32 = 0xC03B_3998;
const JOURNAL_INODE: u32 = 8;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum JSums {
    None,
    V2,
    V3,
}

fn put_be32(bytes: &mut [u8], offset: usize, value: u32) {
    bytes[offset..offset + 4].copy_from_slice(&value.to_be_bytes());
}

fn put_be16(bytes: &mut [u8], offset: usize, value: u16) {
    bytes[offset..offset + 2].copy_from_slice(&value.to_be_bytes());
}

/// Where a transaction's blocks went, as log block numbers.
#[derive(Default, Debug)]
struct Written {
    revoke: Option<u32>,
    descriptor: Option<u32>,
    data: Vec<u32>,
    commit: Option<u32>,
}

/// A JBD2 journal inside an [`Image`], written transaction by transaction.
struct Writer {
    /// First volume block of the journal.
    at: usize,
    len: u32,
    sums: JSums,
    wide: bool,
    first_seq: u32,
    start: u32,
    seq: u32,
    pos: u32,
    seed: u32,
    seconds: u64,
    features: u32,
}

impl Writer {
    /// Give `image` an empty journal of `len` blocks in inode 8 whose log
    /// starts at block `start`, and mark the volume as needing recovery.
    fn add(image: &mut Image, len: u32, sums: JSums, wide: bool, start: u32) -> Self {
        let bs = image.bs;
        let at = image.alloc(len as usize);
        image.block_mut(at).fill(0);
        let root = Image::extent_root(&[Image::extent(0, len as u16, at)], 0);
        image.write_inode(
            JOURNAL_INODE,
            0x8180,
            u64::from(len) * bs as u64,
            INODE_FLAG_EXTENTS,
            &root,
        );
        let sb = image.sb_mut();
        let compat = le_u32(sb, SB_FEATURE_COMPAT) | COMPAT_HAS_JOURNAL;
        put_u32(sb, SB_FEATURE_COMPAT, compat);
        put_u32(sb, SB_JOURNAL_INUM, JOURNAL_INODE);
        let incompat = le_u32(sb, SB_FEATURE_INCOMPAT) | INCOMPAT_RECOVER;
        put_u32(sb, SB_FEATURE_INCOMPAT, incompat);
        image.seal_superblock();
        let mut features = 0x1; // revoke
        if wide {
            features |= 0x2;
        }
        features |= match sums {
            JSums::None => 0,
            JSums::V2 => 0x8,
            JSums::V3 => 0x10,
        };
        let writer = Self {
            at,
            len,
            sums,
            wide,
            first_seq: 7,
            start,
            seq: 7,
            pos: start,
            seed: crc32c(!0, &UUID),
            seconds: 1_700_000_000,
            features,
        };
        writer.write_super(image);
        writer
    }

    fn block<'a>(&self, image: &'a mut Image, log: u32) -> &'a mut [u8] {
        image.block_mut(self.at + log as usize)
    }

    fn write_super(&self, image: &mut Image) {
        let bs = image.bs;
        let (start, first_seq, sums, features) =
            (self.start, self.first_seq, self.sums, self.features);
        let jsb = &mut self.block(image, 0)[..1024];
        jsb.fill(0);
        put_be32(jsb, 0, J_MAGIC);
        put_be32(jsb, 4, 4);
        put_be32(jsb, 0x0C, bs as u32);
        put_be32(jsb, 0x10, self.len);
        put_be32(jsb, 0x14, 1);
        put_be32(jsb, 0x18, first_seq);
        put_be32(jsb, 0x1C, start);
        put_be32(jsb, 0x28, features);
        jsb[0x30..0x40].copy_from_slice(&UUID);
        put_be32(jsb, 0x40, 1);
        if sums != JSums::None {
            jsb[0x50] = 4;
            let crc = crc32c(!0, jsb);
            put_be32(jsb, 0xFC, crc);
        }
    }

    fn advance(&mut self) -> u32 {
        let at = self.pos;
        self.pos = if at + 1 >= self.len { 1 } else { at + 1 };
        at
    }

    /// Checksum a descriptor or revoke block into its last four bytes.
    fn seal_tail(&self, image: &mut Image, log: u32) {
        if self.sums == JSums::None {
            return;
        }
        let seed = self.seed;
        let raw = self.block(image, log);
        let tail = raw.len() - 4;
        put_be32(raw, tail, 0);
        let crc = crc32c(seed, raw);
        put_be32(raw, tail, crc);
    }

    fn tag_len(&self) -> usize {
        match self.sums {
            JSums::V3 => 16,
            JSums::V2 => 10 + if self.wide { 4 } else { 0 },
            JSums::None => 8 + if self.wide { 4 } else { 0 },
        }
    }

    /// Write one transaction: a revoke block for `revokes` (if any), then
    /// a descriptor and the new contents of `blocks`, then (if `commit`) a
    /// commit block. Revoke records come before the copies, as in Linux.
    fn transaction(
        &mut self,
        image: &mut Image,
        blocks: &[(u64, Vec<u8>)],
        revokes: &[u64],
        commit: bool,
    ) -> Written {
        let bs = image.bs;
        let seq = self.seq;
        let mut written = Written::default();
        if !revokes.is_empty() {
            let at = self.advance();
            written.revoke = Some(at);
            let wide = self.wide;
            let raw = self.block(image, at);
            raw.fill(0);
            put_be32(raw, 0, J_MAGIC);
            put_be32(raw, 4, 5);
            put_be32(raw, 8, seq);
            let mut offset = 16;
            for &target in revokes {
                if wide {
                    raw[offset..offset + 8].copy_from_slice(&target.to_be_bytes());
                    offset += 8;
                } else {
                    put_be32(raw, offset, target as u32);
                    offset += 4;
                }
            }
            put_be32(raw, 12, offset as u32);
            self.seal_tail(image, at);
        }
        if !blocks.is_empty() {
            let descriptor = self.advance();
            written.descriptor = Some(descriptor);
            let mut tags = vec![0u8; bs];
            put_be32(&mut tags, 0, J_MAGIC);
            put_be32(&mut tags, 4, 1);
            put_be32(&mut tags, 8, seq);
            let mut offset = 12;
            for (i, (target, data)) in blocks.iter().enumerate() {
                assert_eq!(data.len(), bs);
                let mut stored = data.clone();
                let mut flags = 0u16;
                if u32::from_be_bytes([data[0], data[1], data[2], data[3]]) == J_MAGIC {
                    flags |= 1;
                    stored[..4].fill(0);
                }
                if i > 0 {
                    flags |= 2;
                }
                if i + 1 == blocks.len() {
                    flags |= 8;
                }
                let crc = crc32c(crc32c(self.seed, &seq.to_be_bytes()), &stored);
                let tag = &mut tags[offset..offset + self.tag_len()];
                put_be32(tag, 0, *target as u32);
                match self.sums {
                    JSums::V3 => {
                        put_be32(tag, 4, u32::from(flags));
                        put_be32(tag, 8, (*target >> 32) as u32);
                        put_be32(tag, 12, crc);
                    }
                    sums => {
                        if sums == JSums::V2 {
                            put_be16(tag, 4, crc as u16);
                        }
                        put_be16(tag, 6, flags);
                        if self.wide {
                            put_be32(tag, 8, (*target >> 32) as u32);
                        }
                    }
                }
                offset += self.tag_len();
                if i == 0 {
                    tags[offset..offset + 16].copy_from_slice(&UUID);
                    offset += 16;
                }
                let at = self.advance();
                written.data.push(at);
                self.block(image, at).copy_from_slice(&stored);
            }
            self.block(image, descriptor).copy_from_slice(&tags);
            self.seal_tail(image, descriptor);
        }
        if commit {
            let at = self.advance();
            written.commit = Some(at);
            self.write_commit(image, at, seq, self.seconds);
            self.seconds += 5;
            self.seq += 1;
        }
        written
    }

    fn write_commit(&self, image: &mut Image, at: u32, seq: u32, seconds: u64) {
        let (sums, seed) = (self.sums, self.seed);
        let raw = self.block(image, at);
        raw.fill(0);
        put_be32(raw, 0, J_MAGIC);
        put_be32(raw, 4, 2);
        put_be32(raw, 8, seq);
        raw[0x30..0x38].copy_from_slice(&seconds.to_be_bytes());
        if sums != JSums::None {
            let crc = crc32c(seed, raw);
            put_be32(raw, 16, crc);
        }
    }
}

/// First data block of a file made by `Image::file_with_extents`.
fn data_block(image: &Image, number: u32) -> u64 {
    let at = image.inode_at(number) + I_BLOCK + 12 + 8;
    u64::from(le_u32(&image.bytes, at))
}

/// The blocks that differ between two images, with their new contents.
fn changes(before: &Image, after: &Image) -> Vec<(u64, Vec<u8>)> {
    let bs = before.bs;
    before
        .bytes
        .chunks(bs)
        .zip(after.bytes.chunks(bs))
        .enumerate()
        .filter(|(_, (old, new))| old != new)
        .map(|(block, (_, new))| (block as u64, new.to_vec()))
        .collect()
}

fn names(fs: &mut Ext4FileSystem<Disk>, path: &[u8]) -> Vec<String> {
    list(fs, path)
        .unwrap()
        .into_iter()
        .map(|(name, _, _)| name)
        .collect()
}

fn try_mount(image: &Image) -> Result<Ext4FileSystem<Disk>, FsError> {
    Ext4FileSystem::mount(Disk {
        bytes: image.bytes.clone(),
    })
}

const KINDS: [(Shape, JSums, bool); 5] = [
    (META, JSums::V3, true),
    (META, JSums::V2, true),
    (GDT, JSums::V2, false),
    (PLAIN, JSums::None, false),
    (SHAPES[5], JSums::None, true),
];

/// `before` with a journal, and a copy changed by `change`: `/hello.txt`
/// gets new contents and is renamed, and the superblock gains a feature.
fn changed(shape: Shape, sums: JSums, wide: bool, start: u32) -> (Image, Image, Writer) {
    let mut before = Image::new(shape);
    let writer = Writer::add(&mut before, 24, sums, wide, start);
    // The volume on the disk does not say it uses extents; the replayed
    // superblock does, which shows that it is the one in use.
    let sb = before.sb_mut();
    let incompat = le_u32(sb, SB_FEATURE_INCOMPAT) & !INCOMPAT_EXTENTS;
    put_u32(sb, SB_FEATURE_INCOMPAT, incompat);
    before.seal_superblock();

    let mut after = before.clone();
    let hello = data_block(&after, HELLO) as usize;
    after.write_data(hello, &pattern(100, 77));
    let root = after.root_block;
    let entries: [(u32, u8, &[u8]); 12] = [
        (ROOT_INODE, 2, b"."),
        (ROOT_INODE, 2, b".."),
        (HELLO, 1, b"renamed.txt"),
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
    after.write_dir_block(root, ROOT_INODE, &entries);
    let sb = after.sb_mut();
    let incompat = le_u32(sb, SB_FEATURE_INCOMPAT) | INCOMPAT_EXTENTS;
    put_u32(sb, SB_FEATURE_INCOMPAT, incompat);
    after.seal_superblock();
    (before, after, writer)
}

fn assert_after(fs: &mut Ext4FileSystem<Disk>) {
    assert!(fs.replayed_journal());
    assert!(fs.is_dirty());
    assert!(fs.uses_extents());
    let root = names(fs, b"/");
    assert!(root.contains(&String::from("renamed.txt")), "{root:?}");
    assert!(!root.contains(&String::from("hello.txt")));
    assert_eq!(read_all(fs, b"/renamed.txt").unwrap(), pattern(100, 77));
    // Blocks the journal does not hold read as before.
    assert_eq!(read_all(fs, b"/docs/note.txt").unwrap(), pattern(40, 2));
    assert_eq!(
        read_all(fs, b"/old.bin").unwrap(),
        expected_old(fs.block_size() as usize)
    );
}

fn assert_before(fs: &mut Ext4FileSystem<Disk>) {
    assert!(!fs.uses_extents());
    assert_eq!(read_all(fs, b"/hello.txt").unwrap(), pattern(100, 1));
    assert_eq!(fs.lookup(b"/renamed.txt"), Err(FsError::NotFound));
}

#[test]
fn replays_committed_changes_in_memory() {
    for (shape, sums, wide) in KINDS {
        let (mut before, after, mut writer) = changed(shape, sums, wide, 1);
        let blocks = changes(&before, &after);
        assert!(blocks.len() >= 3, "{shape:?}");
        writer.transaction(&mut before, &blocks, &[], true);
        let disk = before.bytes.clone();
        let mut fs = try_mount(&before).unwrap_or_else(|e| panic!("{shape:?} {sums:?}: {e:?}"));
        assert_after(&mut fs);
        // Nothing was written: the disk is as it was.
        assert_eq!(fs.into_device().bytes, disk);
    }
}

#[test]
fn an_emptied_journal_needs_no_replay() {
    let mut image = Image::new(META);
    Writer::add(&mut image, 24, JSums::V3, true, 0);
    let mut fs = image.mount();
    assert!(fs.is_dirty());
    assert!(!fs.replayed_journal());
    assert_eq!(read_all(&mut fs, b"/hello.txt").unwrap(), pattern(100, 1));

    // A log whose first block is not a journal block holds nothing.
    let mut image = Image::new(META);
    Writer::add(&mut image, 24, JSums::V3, true, 3);
    let mut fs = image.mount();
    assert!(!fs.replayed_journal());
    assert_eq!(read_all(&mut fs, b"/hello.txt").unwrap(), pattern(100, 1));
}

#[test]
fn transactions_apply_in_order_and_unfinished_ones_are_skipped() {
    for (shape, sums, wide) in KINDS {
        let mut image = Image::new(shape);
        let mut writer = Writer::add(&mut image, 24, sums, wide, 1);
        let bs = image.bs;
        let hello = data_block(&image, HELLO);
        let note = data_block(&image, NOTE);
        let version = |seed: u8| pattern(bs, seed);
        writer.transaction(&mut image, &[(hello, version(10))], &[], true);
        writer.transaction(
            &mut image,
            &[(note, version(11)), (hello, version(12))],
            &[],
            true,
        );
        // Written but never committed: Linux drops it, and so must we.
        writer.transaction(&mut image, &[(hello, version(13))], &[], false);
        let mut fs = try_mount(&image).unwrap();
        assert!(fs.replayed_journal());
        assert_eq!(
            read_all(&mut fs, b"/hello.txt").unwrap(),
            version(12)[..100]
        );
        assert_eq!(
            read_all(&mut fs, b"/docs/note.txt").unwrap(),
            version(11)[..40]
        );
    }
}

#[test]
fn revoke_records_cancel_earlier_copies() {
    for (shape, sums, wide) in KINDS {
        let mut image = Image::new(shape);
        let mut writer = Writer::add(&mut image, 24, sums, wide, 1);
        let bs = image.bs;
        let hello = data_block(&image, HELLO);
        let note = data_block(&image, NOTE);
        let second_root = (image.root_block + 1) as u64;
        let mut renamed = image.clone();
        renamed.write_dir_block(second_root as usize, ROOT_INODE, &[(HASHED, 2, b"hashed2")]);
        let renamed = renamed.block_mut(second_root as usize).to_vec();
        writer.transaction(
            &mut image,
            &[(hello, pattern(bs, 20)), (note, pattern(bs, 21))],
            &[],
            true,
        );
        // Revoked in a later transaction: the disk's copy stands.
        writer.transaction(&mut image, &[], &[hello], true);
        // Revoked and written again in the same transaction: Linux skips
        // the copy too.
        writer.transaction(&mut image, &[(note, pattern(bs, 22))], &[note], true);
        // A block revoked and then written in a later transaction is
        // replayed.
        writer.transaction(&mut image, &[], &[second_root], true);
        writer.transaction(&mut image, &[(second_root, renamed)], &[], true);
        let mut fs = try_mount(&image).unwrap();
        assert_eq!(read_all(&mut fs, b"/hello.txt").unwrap(), pattern(100, 1));
        assert_eq!(
            read_all(&mut fs, b"/docs/note.txt").unwrap(),
            pattern(40, 2)
        );
        assert_eq!(names(&mut fs, b"/hashed2"), ["a.txt"]);
    }
}

#[test]
fn revoking_everything_gives_the_old_volume_back() {
    for (shape, sums, wide) in KINDS {
        let (mut before, after, mut writer) = changed(shape, sums, wide, 1);
        let blocks = changes(&before, &after);
        writer.transaction(&mut before, &blocks, &[], true);
        let targets: Vec<u64> = blocks.iter().map(|(block, _)| *block).collect();
        writer.transaction(&mut before, &[], &targets, true);
        let mut fs = try_mount(&before).unwrap();
        assert!(fs.replayed_journal());
        assert_before(&mut fs);
    }
}

#[test]
fn escaped_blocks_get_their_first_bytes_back() {
    for (shape, sums, wide) in KINDS {
        let mut image = Image::new(shape);
        let mut writer = Writer::add(&mut image, 24, sums, wide, 1);
        let bs = image.bs;
        let hello = data_block(&image, HELLO);
        let mut data = pattern(bs, 30);
        data[..4].copy_from_slice(&J_MAGIC.to_be_bytes());
        let written = writer.transaction(&mut image, &[(hello, data.clone())], &[], true);
        // The journal holds the block with its first word zeroed.
        let stored = writer.block(&mut image, written.data[0]).to_vec();
        assert_eq!(stored[..4], [0; 4]);
        let mut fs = try_mount(&image).unwrap();
        assert_eq!(read_all(&mut fs, b"/hello.txt").unwrap(), data[..100]);
        // Read whole, the block goes through the multi-sector path.
        let mut whole = vec![0u8; bs];
        fs.read_bytes(hello * bs as u64, &mut whole).unwrap();
        assert_eq!(whole, data);
    }
}

#[test]
fn the_log_wraps_around_the_end_of_the_journal() {
    for (shape, sums, wide) in KINDS {
        let (mut before, after, mut writer) = changed(shape, sums, wide, 20);
        let blocks = changes(&before, &after);
        let written = writer.transaction(&mut before, &blocks, &[], true);
        assert!(written.commit.unwrap() < 20, "the log did not wrap");
        let mut fs = try_mount(&before).unwrap();
        assert_after(&mut fs);
    }
}

#[test]
fn a_damaged_journal_is_refused() {
    type Damage = fn(&mut Image, &Writer, &Written);
    let cases: [(Damage, FsError); 7] = [
        // A descriptor block that fails its checksum, in a committed
        // transaction.
        (
            |i, w, t| w.block(i, t.descriptor.unwrap())[40] ^= 1,
            FsError::NeedsCheck,
        ),
        (
            |i, w, t| w.block(i, t.revoke.unwrap())[20] ^= 1,
            FsError::NeedsCheck,
        ),
        // The journal superblock fails its checksum.
        (|i, w, _| w.block(i, 0)[0x60] ^= 1, FsError::NeedsCheck),
        // Features this reader does not replay.
        (
            |i, w, _| {
                let jsb = w.block(i, 0);
                jsb[0x2B] |= 0x20; // fast commits
                w.reseal_super(i);
            },
            FsError::Unsupported,
        ),
        (
            |i, w, _| {
                w.block(i, 0)[0x2B] |= 0x04; // asynchronous commits
                w.reseal_super(i);
            },
            FsError::Unsupported,
        ),
        (
            |i, w, _| {
                w.block(i, 0)[0x2F] |= 0x01; // an unknown read-only feature
                w.reseal_super(i);
            },
            FsError::Unsupported,
        ),
        // A journal whose length does not fit in its inode.
        (
            |i, w, _| {
                put_be32(w.block(i, 0), 0x10, 1000);
                w.reseal_super(i);
            },
            FsError::Corrupt,
        ),
    ];
    for (damage, error) in cases {
        let mut image = Image::new(META);
        let mut writer = Writer::add(&mut image, 24, JSums::V3, true, 1);
        let bs = image.bs;
        let hello = data_block(&image, HELLO);
        let note = data_block(&image, NOTE);
        let written = writer.transaction(&mut image, &[(hello, pattern(bs, 40))], &[note], true);
        damage(&mut image, &writer, &written);
        assert_eq!(try_mount(&image).err(), Some(error));
    }
}

#[test]
fn a_copy_that_fails_its_checksum_is_not_read() {
    for sums in [JSums::V2, JSums::V3] {
        let mut image = Image::new(META);
        let mut writer = Writer::add(&mut image, 24, sums, true, 1);
        let bs = image.bs;
        let hello = data_block(&image, HELLO);
        let written = writer.transaction(&mut image, &[(hello, pattern(bs, 50))], &[], true);
        writer.block(&mut image, written.data[0])[7] ^= 1;
        let mut fs = try_mount(&image).unwrap();
        assert_eq!(read_all(&mut fs, b"/hello.txt"), Err(FsError::NeedsCheck));
        assert_eq!(
            read_all(&mut fs, b"/docs/note.txt").unwrap(),
            pattern(40, 2)
        );
    }
}

#[test]
fn a_commit_that_fails_its_checksum_ends_the_log() {
    let mut image = Image::new(META);
    let mut writer = Writer::add(&mut image, 24, JSums::V3, true, 1);
    let bs = image.bs;
    let hello = data_block(&image, HELLO);
    let note = data_block(&image, NOTE);
    writer.transaction(&mut image, &[(hello, pattern(bs, 60))], &[], true);
    let second = writer.transaction(&mut image, &[(hello, pattern(bs, 61))], &[], true);
    writer.transaction(&mut image, &[(note, pattern(bs, 62))], &[], true);
    writer.block(&mut image, second.commit.unwrap())[0x40] ^= 1;
    let mut fs = try_mount(&image).unwrap();
    assert_eq!(
        read_all(&mut fs, b"/hello.txt").unwrap(),
        pattern(bs, 60)[..100]
    );
    assert_eq!(
        read_all(&mut fs, b"/docs/note.txt").unwrap(),
        pattern(40, 2)
    );
}

#[test]
fn a_damaged_transaction_left_from_earlier_ends_the_log() {
    // A transaction whose descriptor fails its checksum but whose commit
    // is older than the one before it was left by an earlier use of the
    // journal: Linux ends the log there instead of refusing.
    let mut image = Image::new(META);
    let mut writer = Writer::add(&mut image, 24, JSums::V3, true, 1);
    let bs = image.bs;
    let hello = data_block(&image, HELLO);
    writer.transaction(&mut image, &[(hello, pattern(bs, 70))], &[], true);
    writer.seconds -= 100;
    let stale = writer.transaction(&mut image, &[(hello, pattern(bs, 71))], &[], true);
    writer.block(&mut image, stale.descriptor.unwrap())[40] ^= 1;
    let mut fs = try_mount(&image).unwrap();
    assert_eq!(
        read_all(&mut fs, b"/hello.txt").unwrap(),
        pattern(bs, 70)[..100]
    );
}

#[test]
fn a_copy_of_a_block_outside_the_volume_is_refused() {
    let mut image = Image::new(PLAIN);
    let mut writer = Writer::add(&mut image, 24, JSums::None, false, 1);
    let bs = image.bs;
    writer.transaction(
        &mut image,
        &[(BLOCKS as u64 + 5, pattern(bs, 80))],
        &[],
        true,
    );
    assert_eq!(try_mount(&image).err(), Some(FsError::NeedsCheck));
}

#[test]
fn a_journaled_superblock_that_is_damaged_is_refused() {
    let (mut before, mut after, mut writer) = changed(META, JSums::V3, true, 1);
    put_u32(after.sb_mut(), SB_INODES_COUNT, 7);
    let blocks = changes(&before, &after);
    writer.transaction(&mut before, &blocks, &[], true);
    // The replayed superblock fails its own checksum.
    assert_eq!(try_mount(&before).err(), Some(FsError::Corrupt));
}

/// Small, fast pseudo-random numbers for the damage tests.
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }

    fn below(&mut self, n: usize) -> usize {
        (self.next() % n as u64) as usize
    }
}

/// Read everything reachable, ignoring errors. Panics and endless loops
/// are what this looks for.
fn read_everything(fs: &mut Ext4FileSystem<Disk>) {
    let mut pending = vec![fs.root()];
    let mut visited = 0;
    while let Some(dir) = pending.pop() {
        visited += 1;
        if visited > 64 {
            break;
        }
        let mut cursor = DirCursor::default();
        for _ in 0..256 {
            match fs.read_dir(&dir, &mut cursor) {
                Ok(Some(entry)) => {
                    let node = entry.node();
                    match node.kind {
                        NodeKind::Directory => pending.push(node),
                        NodeKind::File => {
                            let mut buffer = [0u8; 3000];
                            let _ = fs.read(&node, 0, &mut buffer);
                        }
                        NodeKind::Symlink => {
                            let mut buffer = [0u8; 4096];
                            let _ = fs.read_link(&node, &mut buffer);
                        }
                    }
                }
                _ => break,
            }
        }
    }
}

#[test]
fn damaged_journals_never_crash_the_reader() {
    let mut rng = Rng(0x5EED_1234_ABCD_0001);
    for (shape, sums, wide) in KINDS {
        let (mut before, after, mut writer) = changed(shape, sums, wide, 1);
        let bs = before.bs;
        let blocks = changes(&before, &after);
        writer.transaction(&mut before, &blocks, &[], true);
        let hello = data_block(&before, HELLO);
        let note = data_block(&before, NOTE);
        writer.transaction(&mut before, &[(note, pattern(bs, 90))], &[hello], true);
        writer.transaction(&mut before, &[(hello, pattern(bs, 91))], &[], false);
        let used = writer.pos as usize;
        for round in 0..300 {
            let mut image = before.clone();
            for _ in 0..1 + rng.below(4) {
                // Mostly in the log's headers and tags, sometimes anywhere
                // in the journal.
                let log = if round % 3 == 0 {
                    rng.below(writer.len as usize)
                } else {
                    rng.below(used)
                };
                let offset = if rng.below(2) == 0 {
                    rng.below(64)
                } else {
                    rng.below(bs)
                };
                let byte = &mut writer.block(&mut image, log as u32)[offset];
                *byte ^= 1 << rng.below(8);
            }
            if let Ok(mut fs) = try_mount(&image) {
                read_everything(&mut fs);
            }
        }
    }
}

impl Writer {
    fn reseal_super(&self, image: &mut Image) {
        if self.sums == JSums::None {
            return;
        }
        let jsb = &mut self.block(image, 0)[..1024];
        put_be32(jsb, 0xFC, 0);
        let crc = crc32c(!0, jsb);
        put_be32(jsb, 0xFC, crc);
    }
}
