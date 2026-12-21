//! Read-only NTFS reader.
//!
//! Mounts an NTFS volume (version 3.0 or 3.1, the format every Windows
//! release since Windows 2000 writes) from any 512-byte-block
//! [`BlockDevice`] (usually a [`PartitionDevice`](super::PartitionDevice))
//! and implements [`FileSystem`]. Sectors of 512 to 4096 bytes, clusters of
//! up to 2 MiB, and MFT records and index blocks of up to
//! [`MAX_RECORD_SIZE`] bytes are read.
//!
//! Everything read from the disk is treated as untrusted:
//!
//! - The boot sector's geometry is checked against the device size, and the
//!   fields that NTFS requires to be zero must be zero.
//! - Every MFT record and index block must carry a valid update sequence
//!   (the "fixup" that detects a torn write) before any of it is used, and
//!   every header, attribute and index entry is bounds-checked against the
//!   record that holds it.
//! - Data runs are decoded on the fly from the record, with every cluster
//!   range checked against the volume and every run list's length checked
//!   against the attribute's allocated size.
//! - Walking a directory's B-tree is bounded by [`MAX_INDEX_DEPTH`], so an
//!   index block that points back at its own ancestors cannot hang a lookup.
//!
//! Nothing is allocated, and no buffer is sized by an on-disk value.
//!
//! A [`Node`]'s `id` is the NTFS file reference: the MFT record number in the
//! low 48 bits and the record's sequence number in the high 16, so a node
//! whose record was reused is refused instead of misread.
//!
//! Directory listings walk the `$I30` index: the entries in `$INDEX_ROOT`,
//! then every index block that the index's `$BITMAP` marks in use. Entries
//! in the DOS (8.3) name space are skipped, because the same file is also
//! listed under its long name, and so are the NTFS metadata files (records
//! below 16, such as `$MFT`). Lookups descend the B-tree, comparing names
//! through the volume's own `$UpCase` table, as Windows does, so they ignore
//! case for every character; the first [`UPCASE_CACHED`] entries of the
//! table are kept in memory and the rest are read on demand.
//!
//! Supported: resident and non-resident data, fragmented files, sparse files
//! (holes read as zeros), and bytes past a file's initialized size (read as
//! zeros). A file or directory whose attributes spill into other MFT records
//! (a very fragmented or very large file, or a directory with a big index)
//! is read through its `$ATTRIBUTE_LIST`: each piece of a stream is found in
//! its extension record, which must name the file as its base, and the
//! pieces must cover the stream in order with no gaps or overlaps. Nothing is
//! cached for this; a read walks the list again, so memory stays the same
//! however many pieces a file has.
//!
//! Compressed files (LZNT1, what Explorer's "compress contents" and
//! `compact` write) are decompressed as they are read: NTFS compresses in
//! units of 16 clusters, each all holes, stored whole, or a run of chunks
//! that each decompress to 4 KiB. A read decompresses only the chunks it
//! covers, from a 512-byte window of compressed bytes into one 4 KiB chunk
//! buffer on the stack, so nothing is added to the mount and memory does
//! not grow with the file. Back references, chunk lengths and output size
//! are all checked; anything out of range is [`FsError::Corrupt`].
//!
//! Symbolic links and junctions (folder links), and the symbolic links WSL
//! makes, are returned as [`NodeKind::Symlink`] and followed by lookups
//! through the shared resolver in [`super::fs`], so they can never lead off
//! this volume: `..` stops at the root, and an absolute Windows target such
//! as `\??\C:\Users\me` is taken from this volume's root (`/Users/me`),
//! since the drive letter it names is not known here. Links to a network
//! share or to another volume by its GUID are not followed.
//!
//! Refused as [`FsError::Unsupported`] rather than misread, and still
//! listed: encrypted (EFS) files, compression on clusters over 4 KiB or
//! with another unit size (Windows writes neither), and files with other
//! reparse points (OneDrive files not downloaded, Windows "compact" files,
//! deduplicated files). [`NtfsFileSystem::special`] says which, with a
//! plain-words description, so the desktop can tell the user why.
//!
//! The volume's dirty flag is reported ([`NtfsFileSystem::is_dirty`]) but
//! does not stop reading. The journal (`$LogFile`) is not replayed, and the
//! `$MFTMirr` copy is not compared; both are repair-tool jobs.

use core::cmp::Ordering;

use super::block::BlockDevice;
use super::fs::{
    DirCursor, DirEntry, FileSystem, FsError, MAX_LINK_PATH, MAX_NAME_LEN, Node, NodeKind,
};

const BLOCK_SIZE: usize = 512;
const BLOCK_SHIFT: u32 = 9;
/// Update sequences protect every 512 bytes of a record, whatever the
/// volume's sector size.
const FIXUP_STRIDE: usize = 512;
/// Largest MFT record and index block this reader handles.
pub const MAX_RECORD_SIZE: usize = 4096;
const MIN_RECORD_SIZE: usize = 1024;
const MIN_INDEX_BLOCK: usize = 512;
/// Windows formats clusters of up to 2 MiB.
const MAX_CLUSTER_SHIFT: u32 = 21;
/// Most data runs the `$MFT` itself may have. More would need the MFT's
/// own run list kept on the heap.
const MAX_MFT_RUNS: usize = 32;
const MAX_UPCASE_RUNS: usize = 8;
/// How many `$UpCase` entries are kept in memory (Latin, Greek, Cyrillic).
pub const UPCASE_CACHED: usize = 0x500;
const UPCASE_BYTES: u64 = 0x1_0000 * 2;
/// Deepest directory B-tree a lookup descends.
pub const MAX_INDEX_DEPTH: usize = 32;
/// Most device blocks read in one request.
const MAX_TRANSFER_BLOCKS: usize = 128;

const MFT_RECORD: u64 = 0;
const VOLUME_RECORD: u64 = 3;
const ROOT_RECORD: u64 = 5;
const UPCASE_RECORD: u64 = 10;
/// Records 0 to 15 hold NTFS metadata, never user files.
const FIRST_USER_RECORD: u64 = 16;
const RECORD_NUMBER_MASK: u64 = (1 << 48) - 1;

const AT_ATTRIBUTE_LIST: u32 = 0x20;
const AT_FILE_NAME: u32 = 0x30;
const AT_VOLUME_INFORMATION: u32 = 0x70;
const AT_DATA: u32 = 0x80;
const AT_INDEX_ROOT: u32 = 0x90;
const AT_INDEX_ALLOCATION: u32 = 0xA0;
const AT_BITMAP: u32 = 0xB0;
const AT_REPARSE_POINT: u32 = 0xC0;
const AT_END: u32 = 0xFFFF_FFFF;

const ATTR_COMPRESSION_MASK: u16 = 0x00FF;
/// The one compression method NTFS has: LZNT1.
const ATTR_LZNT1: u16 = 0x0001;
const ATTR_ENCRYPTED: u16 = 0x4000;
const ATTR_SPARSE: u16 = 0x8000;

const RECORD_IN_USE: u16 = 0x0001;
const RECORD_IS_DIRECTORY: u16 = 0x0002;

const ENTRY_HAS_SUBNODE: u16 = 0x0001;
const ENTRY_LAST: u16 = 0x0002;

const NAMESPACE_DOS: u8 = 2;
const COLLATION_FILE_NAME: u32 = 1;
/// `$I30`, the name of a directory's file-name index.
const I30: [u16; 4] = [0x24, 0x49, 0x33, 0x30];

/// Smallest update sequence offset in a FILE and an INDX header.
const FILE_HEADER_LEN: usize = 0x2A;
const INDX_HEADER_LEN: usize = 0x28;
/// Size of the FILE_NAME attribute before its name.
const FILE_NAME_HEADER_LEN: usize = 66;

const SPARSE_LCN: u64 = u64::MAX;

/// Bytes one LZNT1 chunk decompresses to.
const LZNT1_CHUNK: usize = 4096;
/// log2 of the clusters in a compression unit. Windows writes no other
/// size, and compresses only volumes with clusters up to 4 KiB.
const COMPRESSION_UNIT_SHIFT: u16 = 4;
const MAX_COMPRESSED_CLUSTER_SHIFT: u32 = 12;
/// Compressed bytes read from disk at a time while decompressing.
const LZNT1_WINDOW: usize = 512;

// An `$ATTRIBUTE_LIST` entry: which record holds which attribute (or which
// piece of one, from which VCN).
const LIST_ENTRY_HEADER_LEN: usize = 0x1A;
const LIST_TYPE: usize = 0;
const LIST_LENGTH: usize = 4;
const LIST_NAME_UNITS: usize = 6;
const LIST_NAME_OFFSET: usize = 7;
const LIST_START_VCN: usize = 8;
const LIST_REFERENCE: usize = 16;

// Reparse point tags (the first four bytes of `$REPARSE_POINT`).
const REPARSE_TAG_SYMLINK: u32 = 0xA000_000C;
/// A junction, or a mount point for another volume.
const REPARSE_TAG_MOUNT_POINT: u32 = 0xA000_0003;
/// A symbolic link made by the Windows Subsystem for Linux.
const REPARSE_TAG_LX_SYMLINK: u32 = 0xA000_001D;
/// Windows' "compact" system compression.
const REPARSE_TAG_WOF: u32 = 0x8000_0017;
const REPARSE_TAG_DEDUP: u32 = 0x8000_0013;
/// OneDrive and other cloud files, with a sub-type in bits 12..16.
const REPARSE_TAG_CLOUD: u32 = 0x9000_001A;
const REPARSE_TAG_CLOUD_MASK: u32 = 0xFFFF_0FFF;
/// A symbolic link's target is relative to the link's folder.
const SYMLINK_FLAG_RELATIVE: u32 = 1;
const REPARSE_HEADER_LEN: u64 = 8;
/// `\??\`, the prefix of a Windows link's absolute target.
const NT_PREFIX: [u16; 4] = [0x5C, 0x3F, 0x3F, 0x5C];

/// What kind of special file or folder an NTFS node is, so the desktop can
/// say why a file cannot be opened, or show a link as a link.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum NtfsSpecial {
    /// An ordinary file or folder.
    None,
    /// A Windows symbolic link, followed by lookups.
    SymbolicLink,
    /// A junction (a link to a folder), followed by lookups.
    Junction,
    /// A symbolic link made by the Windows Subsystem for Linux, followed by
    /// lookups.
    LinuxLink,
    /// A link or junction whose target is on another drive or a network
    /// share, or has a name this reader cannot show, so it is not followed.
    LinkElsewhere,
    /// Encrypted by Windows (EFS): it can only be read on the Windows
    /// account that encrypted it.
    Encrypted,
    /// Compressed by Windows' "compact" system compression.
    SystemCompressed,
    /// A OneDrive (or other cloud) file that is not downloaded.
    CloudFile,
    /// Kept in Windows Server's deduplication store.
    Deduplicated,
    /// Another kind of reparse point, with its tag.
    Other(u32),
}

impl NtfsSpecial {
    /// A short plain-words description for the user.
    pub const fn describe(self) -> &'static str {
        match self {
            Self::None => "ordinary file",
            Self::SymbolicLink => "shortcut (symbolic link)",
            Self::Junction => "folder shortcut (junction)",
            Self::LinuxLink => "Linux shortcut (WSL symbolic link)",
            Self::LinkElsewhere => "shortcut to another drive or a network share",
            Self::Encrypted => "encrypted by Windows (EFS), can only be opened in Windows",
            Self::SystemCompressed => "compressed by Windows (compact), cannot be opened yet",
            Self::CloudFile => "cloud file that is not downloaded, open it in Windows first",
            Self::Deduplicated => "deduplicated by Windows Server, cannot be opened",
            Self::Other(_) => "special Windows file, cannot be opened",
        }
    }
}

/// What a reparse point turned out to be.
enum Reparse {
    /// A link to follow: its kind and the target's length in bytes.
    Link(NtfsSpecial, usize),
    /// Anything else.
    Not(NtfsSpecial),
}

/// A mounted, read-only NTFS volume.
pub struct NtfsFileSystem<D: BlockDevice> {
    vol: Volume<D>,
    /// File reference of the root directory.
    root: u64,
    dirty: bool,
    version: (u8, u8),
    index: IndexCache,
}

/// Compressed bytes being read from a stream, a window at a time.
struct Lznt1Input {
    /// Stream offset of the first byte.
    start: u64,
    len: usize,
    pos: usize,
    /// `window` holds the bytes from `window_at`, `window_len` of them.
    window_at: usize,
    window_len: usize,
    window: [u8; LZNT1_WINDOW],
}

/// The device and the volume's geometry: everything needed to read records
/// and streams.
struct Volume<D: BlockDevice> {
    device: D,
    /// log2 of the cluster size in bytes.
    cluster_shift: u32,
    cluster_count: u64,
    record_size: usize,
    /// Number of records the MFT holds.
    mft_records: u64,
    mft: Extents<MAX_MFT_RUNS>,
    upcase_runs: Extents<MAX_UPCASE_RUNS>,
    upcase: [u16; UPCASE_CACHED],
    /// The last 512-byte piece of `$UpCase` read past the cached part.
    upcase_chunk: [u8; BLOCK_SIZE],
    upcase_chunk_offset: Option<u64>,
}

/// The last directory index block read, so a listing does not re-read it
/// for every entry.
struct IndexCache {
    /// Directory reference and block number of `data`.
    key: Option<(u64, u64)>,
    data: [u8; MAX_RECORD_SIZE],
}

/// One data run: `len` clusters from virtual cluster `vcn`, stored from
/// logical cluster `lcn`, or a hole when `lcn` is [`SPARSE_LCN`].
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
struct Run {
    vcn: u64,
    lcn: u64,
    len: u64,
}

/// A decoded run list kept for metadata read often (`$MFT`, `$UpCase`).
#[derive(Clone, Copy)]
struct Extents<const N: usize> {
    runs: [Run; N],
    count: usize,
}

impl<const N: usize> Extents<N> {
    const EMPTY: Self = Self {
        runs: [Run {
            vcn: 0,
            lcn: 0,
            len: 0,
        }; N],
        count: 0,
    };

    /// Decode a run list that must have no holes and at most `N` runs.
    fn decode(pairs: Pairs<'_>) -> Result<Self, FsError> {
        let mut extents = Self::EMPTY;
        for run in pairs {
            let run = run?;
            let slot = extents
                .runs
                .get_mut(extents.count)
                .ok_or(FsError::Unsupported)?;
            *slot = run;
            extents.count += 1;
        }
        Ok(extents)
    }

    fn iter(self) -> impl Iterator<Item = Result<Run, FsError>> {
        let count = self.count;
        self.runs.into_iter().take(count).map(Ok)
    }
}

/// Decoder for an attribute's mapping pairs (its run list).
#[derive(Clone)]
struct Pairs<'a> {
    bytes: &'a [u8],
    pos: usize,
    vcn: u64,
    lcn: i64,
    cluster_count: u64,
    allow_sparse: bool,
    done: bool,
}

impl<'a> Pairs<'a> {
    fn new(bytes: &'a [u8], cluster_count: u64, allow_sparse: bool) -> Self {
        Self::new_at(bytes, cluster_count, allow_sparse, 0)
    }

    /// Decode the run list of a piece of an attribute that starts at
    /// `vcn` (its lowest VCN). Each piece's LCNs count from zero again.
    fn new_at(bytes: &'a [u8], cluster_count: u64, allow_sparse: bool, vcn: u64) -> Self {
        Self {
            bytes,
            pos: 0,
            vcn,
            lcn: 0,
            cluster_count,
            allow_sparse,
            done: false,
        }
    }

    fn step(&mut self) -> Result<Option<Run>, FsError> {
        // The list must end with a zero byte inside the attribute.
        let header = *self.bytes.get(self.pos).ok_or(FsError::Corrupt)?;
        if header == 0 {
            return Ok(None);
        }
        let len_size = usize::from(header & 0x0F);
        let offset_size = usize::from(header >> 4);
        if len_size == 0 || len_size > 8 || offset_size > 8 {
            return Err(FsError::Corrupt);
        }
        let start = self.pos + 1;
        let end = start + len_size + offset_size;
        let field = self.bytes.get(start..end).ok_or(FsError::Corrupt)?;
        let len = signed_le(&field[..len_size]);
        if len <= 0 {
            return Err(FsError::Corrupt);
        }
        let len = len as u64;
        self.pos = end;
        let vcn = self.vcn;
        self.vcn = vcn.checked_add(len).ok_or(FsError::Corrupt)?;
        if offset_size == 0 {
            if !self.allow_sparse {
                return Err(FsError::Corrupt);
            }
            return Ok(Some(Run {
                vcn,
                lcn: SPARSE_LCN,
                len,
            }));
        }
        let lcn = self
            .lcn
            .checked_add(signed_le(&field[len_size..]))
            .ok_or(FsError::Corrupt)?;
        if lcn < 0 {
            return Err(FsError::Corrupt);
        }
        self.lcn = lcn;
        let lcn = lcn as u64;
        if lcn
            .checked_add(len)
            .is_none_or(|end| end > self.cluster_count)
        {
            return Err(FsError::Corrupt);
        }
        Ok(Some(Run { vcn, lcn, len }))
    }
}

impl Iterator for Pairs<'_> {
    type Item = Result<Run, FsError>;

    fn next(&mut self) -> Option<Self::Item> {
        if self.done {
            return None;
        }
        match self.step() {
            Ok(Some(run)) => Some(Ok(run)),
            Ok(None) => {
                self.done = true;
                None
            }
            Err(error) => {
                self.done = true;
                Some(Err(error))
            }
        }
    }
}

/// A parsed MFT record whose update sequence has been applied.
struct Record<'a> {
    bytes: &'a [u8],
    flags: u16,
    seq: u16,
    base: u64,
    /// Offset of the first attribute.
    attrs: usize,
    /// Bytes of the record in use.
    used: usize,
}

#[derive(Clone, Copy)]
enum Value<'a> {
    Resident(&'a [u8]),
    NonResident(NonResident<'a>),
}

#[derive(Clone, Copy)]
struct NonResident<'a> {
    lowest_vcn: u64,
    highest_vcn: u64,
    compression_unit: u16,
    allocated: u64,
    size: u64,
    initialized: u64,
    pairs: &'a [u8],
}

#[derive(Clone, Copy)]
struct Attr<'a> {
    kind: u32,
    flags: u16,
    /// UTF-16LE bytes.
    name: &'a [u8],
    value: Value<'a>,
}

struct AttrIter<'a> {
    bytes: &'a [u8],
    pos: usize,
    used: usize,
    done: bool,
}

impl<'a> Record<'a> {
    /// Parse the header of record `number`, already fixed up, of
    /// `bytes.len()` bytes.
    fn parse(bytes: &'a [u8], number: u64) -> Result<Self, FsError> {
        let usa_offset = usize::from(le_u16(bytes, 4));
        let usa_end = usa_offset + 2 * usize::from(le_u16(bytes, 6));
        let attrs = usize::from(le_u16(bytes, 20));
        let used = le_u32(bytes, 24) as usize;
        if le_u32(bytes, 28) as usize != bytes.len()
            || used > bytes.len()
            || !used.is_multiple_of(8)
            || !attrs.is_multiple_of(8)
            || attrs < usa_end
            || attrs + 8 > used
        {
            return Err(FsError::Corrupt);
        }
        // NTFS 3.1 headers also store the record's own number.
        if usa_offset >= 0x30 && u64::from(le_u32(bytes, 44)) != number & 0xFFFF_FFFF {
            return Err(FsError::Corrupt);
        }
        Ok(Self {
            bytes,
            flags: le_u16(bytes, 22),
            seq: le_u16(bytes, 16),
            base: le_u64(bytes, 32),
            attrs,
            used,
        })
    }

    fn attributes(&self) -> AttrIter<'a> {
        AttrIter {
            bytes: self.bytes,
            pos: self.attrs,
            used: self.used,
            done: false,
        }
    }

    /// The first attribute of `kind` named `name` (empty for unnamed).
    fn find(&self, kind: u32, name: &[u16]) -> Result<Option<Attr<'a>>, FsError> {
        for attr in self.attributes() {
            let attr = attr?;
            if attr.kind == kind && name_is(attr.name, name) {
                return Ok(Some(attr));
            }
        }
        Ok(None)
    }

    fn has(&self, kind: u32) -> Result<bool, FsError> {
        for attr in self.attributes() {
            if attr?.kind == kind {
                return Ok(true);
            }
        }
        Ok(false)
    }

    /// The error for an attribute the record should hold but does not: it
    /// may live in another record, which needs the attribute list.
    fn missing(&self) -> FsError {
        match self.has(AT_ATTRIBUTE_LIST) {
            Ok(true) => FsError::Unsupported,
            Ok(false) => FsError::Corrupt,
            Err(error) => error,
        }
    }
}

impl<'a> AttrIter<'a> {
    fn step(&mut self) -> Result<Option<Attr<'a>>, FsError> {
        let pos = self.pos;
        if pos + 4 > self.used {
            return Err(FsError::Corrupt);
        }
        let kind = le_u32(self.bytes, pos);
        if kind == AT_END {
            return Ok(None);
        }
        if pos + 24 > self.used {
            return Err(FsError::Corrupt);
        }
        let length = le_u32(self.bytes, pos + 4) as usize;
        // The end marker must still fit after the attribute.
        if length < 24
            || !length.is_multiple_of(8)
            || pos
                .checked_add(length)
                .is_none_or(|end| end + 4 > self.used)
        {
            return Err(FsError::Corrupt);
        }
        let raw = &self.bytes[pos..pos + length];
        let non_resident = raw[8];
        let name_units = usize::from(raw[9]);
        let name_offset = usize::from(le_u16(raw, 10));
        let flags = le_u16(raw, 12);
        let header_len = match non_resident {
            0 => 24,
            1 => 64,
            _ => return Err(FsError::Corrupt),
        };
        if length < header_len {
            return Err(FsError::Corrupt);
        }
        let name = if name_units == 0 {
            &raw[0..0]
        } else {
            if name_offset < header_len {
                return Err(FsError::Corrupt);
            }
            raw.get(name_offset..name_offset + 2 * name_units)
                .ok_or(FsError::Corrupt)?
        };
        let value = if non_resident == 0 {
            let value_len = le_u32(raw, 16) as usize;
            let value_offset = usize::from(le_u16(raw, 20));
            if value_offset < header_len {
                return Err(FsError::Corrupt);
            }
            Value::Resident(
                raw.get(value_offset..value_offset.saturating_add(value_len))
                    .ok_or(FsError::Corrupt)?,
            )
        } else {
            let pairs_offset = usize::from(le_u16(raw, 32));
            if pairs_offset < header_len || pairs_offset >= length {
                return Err(FsError::Corrupt);
            }
            Value::NonResident(NonResident {
                lowest_vcn: le_u64(raw, 16),
                highest_vcn: le_u64(raw, 24),
                compression_unit: le_u16(raw, 34),
                allocated: le_u64(raw, 40),
                size: le_u64(raw, 48),
                initialized: le_u64(raw, 56),
                pairs: &raw[pairs_offset..],
            })
        };
        self.pos = pos + length;
        Ok(Some(Attr {
            kind,
            flags,
            name,
            value,
        }))
    }
}

impl<'a> Iterator for AttrIter<'a> {
    type Item = Result<Attr<'a>, FsError>;

    fn next(&mut self) -> Option<Self::Item> {
        if self.done {
            return None;
        }
        match self.step() {
            Ok(Some(attr)) => Some(Ok(attr)),
            Ok(None) => {
                self.done = true;
                None
            }
            Err(error) => {
                self.done = true;
                Some(Err(error))
            }
        }
    }
}

impl<'a> Attr<'a> {
    /// Compressed and encrypted streams cannot be read as plain runs.
    fn is_plain(&self) -> bool {
        let packed = self.flags & (ATTR_COMPRESSION_MASK | ATTR_ENCRYPTED) != 0;
        let unit = matches!(self.value, Value::NonResident(nr) if nr.compression_unit != 0);
        !packed && !unit
    }

    /// Compressed streams leave the unused clusters of each compression
    /// unit as holes, sparse flag or not.
    fn allows_sparse(&self) -> bool {
        self.flags & (ATTR_SPARSE | ATTR_COMPRESSION_MASK) != 0
    }
}

/// An attribute whose value is split over several MFT records, or kept in
/// another record than the file's own, as its base record's
/// `$ATTRIBUTE_LIST` describes. Very fragmented files and very large
/// directories need this: their run lists do not fit in one record.
#[derive(Clone, Copy)]
struct Listed<'a> {
    /// The base record's `$ATTRIBUTE_LIST`.
    list: Attr<'a>,
    /// File reference of the base record.
    base: u64,
    kind: u32,
    name: &'static [u16],
    /// From the first piece, which alone holds the sizes.
    flags: u16,
    resident: bool,
    compression_unit: u16,
    allocated: u64,
    size: u64,
    initialized: u64,
}

/// An attribute's value, wherever it is kept.
#[derive(Clone, Copy)]
enum Stream<'a> {
    /// All in the record at hand. Non-resident run lists were checked when
    /// the stream was found.
    Here(Attr<'a>),
    Listed(Listed<'a>),
}

impl Stream<'_> {
    fn size(&self) -> u64 {
        match self {
            Self::Here(Attr {
                value: Value::Resident(value),
                ..
            }) => value.len() as u64,
            Self::Here(Attr {
                value: Value::NonResident(nr),
                ..
            }) => nr.size,
            Self::Listed(listed) => listed.size,
        }
    }

    fn is_resident(&self) -> bool {
        match self {
            Self::Here(attr) => matches!(attr.value, Value::Resident(_)),
            Self::Listed(listed) => listed.resident,
        }
    }

    fn flags(&self) -> u16 {
        match self {
            Self::Here(attr) => attr.flags,
            Self::Listed(listed) => listed.flags,
        }
    }

    fn compression_unit(&self) -> u16 {
        match self {
            Self::Here(Attr {
                value: Value::NonResident(nr),
                ..
            }) => nr.compression_unit,
            Self::Here(_) => 0,
            Self::Listed(listed) => listed.compression_unit,
        }
    }

    /// Allocated and initialized size of a non-resident stream.
    fn extent(&self) -> (u64, u64) {
        match self {
            Self::Here(Attr {
                value: Value::NonResident(nr),
                ..
            }) => (nr.allocated, nr.initialized),
            Self::Here(Attr {
                value: Value::Resident(value),
                ..
            }) => (value.len() as u64, value.len() as u64),
            Self::Listed(listed) => (listed.allocated, listed.initialized),
        }
    }

    /// Compressed and encrypted streams cannot be read as plain runs.
    fn is_plain(&self) -> bool {
        match self {
            Self::Here(attr) => attr.is_plain(),
            Self::Listed(listed) => {
                listed.flags & (ATTR_COMPRESSION_MASK | ATTR_ENCRYPTED) == 0
                    && listed.compression_unit == 0
            }
        }
    }
}

/// A directory's `$I30` index, as its MFT record describes it.
struct DirIndex<'a> {
    /// Size of one index block.
    block_size: usize,
    /// The entries stored in `$INDEX_ROOT`.
    root: &'a [u8],
    /// Whether entries also live in index blocks.
    large: bool,
    allocation: Option<Stream<'a>>,
    bitmap: Option<Stream<'a>>,
    /// Number of index blocks `allocation` holds.
    blocks: u64,
    /// log2 of the unit index block VCNs count in.
    vcn_shift: u32,
}

/// A directory index entry.
struct IndexEntry<'a> {
    reference: u64,
    flags: u16,
    key: &'a [u8],
    subnode: Option<u64>,
    len: usize,
}

/// The name part of a FILE_NAME index key.
struct KeyName<'a> {
    /// UTF-16LE bytes.
    units: &'a [u8],
    namespace: u8,
    data_size: u64,
}

/// A directory entry read from an index, before its record is read.
struct Candidate {
    reference: u64,
    size: u64,
    units: [u16; 255],
    len: usize,
}

impl<D: BlockDevice> Volume<D> {
    fn cluster_bytes(&self) -> u64 {
        1 << self.cluster_shift
    }

    /// Copy `out.len()` bytes from volume byte `offset`.
    fn read_bytes(&mut self, offset: u64, out: &mut [u8]) -> Result<(), FsError> {
        let mut position = offset;
        let mut done = 0;
        while done < out.len() {
            let lba = position >> BLOCK_SHIFT;
            let within = (position % BLOCK_SIZE as u64) as usize;
            let left = out.len() - done;
            if within == 0 && left >= BLOCK_SIZE {
                let blocks = (left / BLOCK_SIZE).min(MAX_TRANSFER_BLOCKS);
                let bytes = blocks * BLOCK_SIZE;
                self.device
                    .read_blocks(lba, blocks as u32, &mut out[done..done + bytes])?;
                done += bytes;
                position += bytes as u64;
            } else {
                let mut block = [0u8; BLOCK_SIZE];
                self.device.read_blocks(lba, 1, &mut block)?;
                let take = (BLOCK_SIZE - within).min(left);
                out[done..done + take].copy_from_slice(&block[within..within + take]);
                done += take;
                position += take as u64;
            }
        }
        Ok(())
    }

    /// Copy bytes of a stream, from `offset`, through its runs. The runs
    /// must cover the whole range; holes read as zeros.
    fn read_runs(
        &mut self,
        runs: impl Iterator<Item = Result<Run, FsError>>,
        offset: u64,
        out: &mut [u8],
    ) -> Result<(), FsError> {
        let mut done = 0;
        for run in runs {
            if done == out.len() {
                break;
            }
            let run = run?;
            let run_start = run.vcn << self.cluster_shift;
            let run_end = run
                .vcn
                .checked_add(run.len)
                .and_then(|end| end.checked_mul(self.cluster_bytes()))
                .ok_or(FsError::Corrupt)?;
            let position = offset + done as u64;
            if run_end <= position {
                continue;
            }
            let take = (run_end - position).min((out.len() - done) as u64) as usize;
            let piece = &mut out[done..done + take];
            if run.lcn == SPARSE_LCN {
                piece.fill(0);
            } else {
                let disk = (run.lcn << self.cluster_shift) + (position - run_start);
                self.read_bytes(disk, piece)?;
            }
            done += take;
        }
        if done < out.len() {
            return Err(FsError::Corrupt);
        }
        Ok(())
    }

    fn pairs<'a>(&self, attr: &Attr<'a>, nr: &NonResident<'a>) -> Pairs<'a> {
        Pairs::new(nr.pairs, self.cluster_count, attr.allows_sparse())
    }

    /// Check a non-resident attribute's sizes and its whole run list.
    fn check_runs(&self, attr: &Attr<'_>, nr: &NonResident<'_>) -> Result<(), FsError> {
        if nr.lowest_vcn != 0 {
            // A later piece of an attribute split across records.
            return Err(FsError::Unsupported);
        }
        let clusters = nr.highest_vcn.wrapping_add(1);
        let covered = clusters
            .checked_mul(self.cluster_bytes())
            .ok_or(FsError::Corrupt)?;
        if nr.allocated > covered {
            // The rest of the run list is in another record.
            return Err(FsError::Unsupported);
        }
        if nr.allocated < covered || nr.size > nr.allocated || nr.initialized > nr.size {
            return Err(FsError::Corrupt);
        }
        let mut end = 0;
        for run in self.pairs(attr, nr) {
            let run = run?;
            end = run.vcn + run.len;
            if end > clusters {
                return Err(FsError::Corrupt);
            }
        }
        if end != clusters {
            return Err(FsError::Corrupt);
        }
        Ok(())
    }

    /// Read bytes of an attribute's value. Bytes past a non-resident
    /// value's initialized size read as zeros.
    fn read_value(&mut self, attr: &Attr<'_>, offset: u64, out: &mut [u8]) -> Result<(), FsError> {
        match attr.value {
            Value::Resident(value) => {
                let start = usize::try_from(offset).map_err(|_| FsError::Corrupt)?;
                let piece = value
                    .get(start..start.saturating_add(out.len()))
                    .ok_or(FsError::Corrupt)?;
                out.copy_from_slice(piece);
            }
            Value::NonResident(nr) => {
                let end = offset
                    .checked_add(out.len() as u64)
                    .ok_or(FsError::Corrupt)?;
                if end > nr.size {
                    return Err(FsError::Corrupt);
                }
                let from_disk =
                    nr.initialized.saturating_sub(offset).min(out.len() as u64) as usize;
                let pairs = self.pairs(attr, &nr);
                self.read_runs(pairs, offset, &mut out[..from_disk])?;
                out[from_disk..].fill(0);
            }
        }
        Ok(())
    }

    /// Find attribute `kind` named `name` of the file whose base record is
    /// `record` (file reference `base`): in the record itself, or through
    /// its attribute list. `None` when the file has no such attribute.
    fn stream<'a>(
        &mut self,
        record: &Record<'a>,
        base: u64,
        kind: u32,
        name: &'static [u16],
    ) -> Result<Option<Stream<'a>>, FsError> {
        let listed = record.has(AT_ATTRIBUTE_LIST)?;
        if let Some(attr) = record.find(kind, name)? {
            let whole = match attr.value {
                Value::Resident(_) => true,
                Value::NonResident(nr) => {
                    let covered = nr
                        .highest_vcn
                        .wrapping_add(1)
                        .checked_mul(self.cluster_bytes());
                    nr.lowest_vcn == 0 && covered.is_some_and(|bytes| nr.allocated <= bytes)
                }
            };
            if whole || !listed {
                if let Value::NonResident(nr) = attr.value {
                    self.check_runs(&attr, &nr)?;
                }
                return Ok(Some(Stream::Here(attr)));
            }
        }
        if !listed {
            return Ok(None);
        }
        Ok(self
            .listed_stream(record, base, kind, name)?
            .map(Stream::Listed))
    }

    /// Read bytes of a stream found by [`stream`](Self::stream). Bytes past
    /// a non-resident value's initialized size read as zeros.
    fn read_stream(
        &mut self,
        stream: &Stream<'_>,
        offset: u64,
        out: &mut [u8],
    ) -> Result<(), FsError> {
        match stream {
            Stream::Here(attr) => self.read_value(attr, offset, out),
            Stream::Listed(listed) => self.read_listed(listed, offset, out),
        }
    }

    /// Describe a stream kept through `record`'s attribute list, from its
    /// first piece. `None` when the list names no such attribute.
    fn listed_stream<'a>(
        &mut self,
        record: &Record<'a>,
        base: u64,
        kind: u32,
        name: &'static [u16],
    ) -> Result<Option<Listed<'a>>, FsError> {
        let list = record
            .find(AT_ATTRIBUTE_LIST, &[])?
            .ok_or(FsError::Corrupt)?;
        if !list.is_plain() {
            return Err(FsError::Corrupt);
        }
        if let Value::NonResident(nr) = list.value {
            self.check_runs(&list, &nr)?;
        }
        let mut listed = Listed {
            list,
            base,
            kind,
            name,
            flags: 0,
            resident: false,
            compression_unit: 0,
            allocated: 0,
            size: 0,
            initialized: 0,
        };
        let Some((reference, start)) = self.find_piece(&listed, 0)? else {
            return Ok(None);
        };
        if start != 0 {
            return Err(FsError::Corrupt);
        }
        let mut buf = [0u8; MAX_RECORD_SIZE];
        let record_size = self.record_size;
        let holder = self.extension_record(reference, base, &mut buf[..record_size])?;
        let attr = piece(&holder, kind, name, 0)?;
        listed.flags = attr.flags;
        match attr.value {
            Value::Resident(value) => {
                listed.resident = true;
                listed.size = value.len() as u64;
                listed.initialized = listed.size;
            }
            Value::NonResident(nr) => {
                let compressed = nr.compression_unit != 0;
                if !nr.allocated.is_multiple_of(self.cluster_bytes())
                    || (nr.size > nr.allocated && !compressed)
                    || nr.initialized > nr.size
                {
                    return Err(FsError::Corrupt);
                }
                listed.compression_unit = nr.compression_unit;
                listed.allocated = nr.allocated;
                listed.size = nr.size;
                listed.initialized = nr.initialized;
            }
        }
        Ok(Some(listed))
    }

    /// The list entry for the piece of `listed` that holds `vcn`: the last
    /// one for the stream that starts at or before it. Returns the file
    /// reference of the record holding the piece and the piece's first
    /// VCN.
    fn find_piece(&mut self, listed: &Listed<'_>, vcn: u64) -> Result<Option<(u64, u64)>, FsError> {
        let size = match listed.list.value {
            Value::Resident(value) => value.len() as u64,
            Value::NonResident(nr) => nr.size,
        };
        let mut pos = 0;
        let mut found = None;
        let mut previous: Option<u64> = None;
        while pos < size {
            if pos + LIST_ENTRY_HEADER_LEN as u64 > size {
                return Err(FsError::Corrupt);
            }
            let mut entry = [0u8; LIST_ENTRY_HEADER_LEN];
            self.read_value(&listed.list, pos, &mut entry)?;
            let length = u64::from(le_u16(&entry, LIST_LENGTH));
            let units = usize::from(entry[LIST_NAME_UNITS]);
            let name_offset = u64::from(entry[LIST_NAME_OFFSET]);
            if length < LIST_ENTRY_HEADER_LEN as u64
                || pos + length > size
                || (units > 0 && name_offset + 2 * units as u64 > length)
            {
                return Err(FsError::Corrupt);
            }
            if le_u32(&entry, LIST_TYPE) == listed.kind && units == listed.name.len() {
                let mut name = [0u8; 8];
                let name = name.get_mut(..2 * units).ok_or(FsError::Corrupt)?;
                if units > 0 {
                    self.read_value(&listed.list, pos + name_offset, name)?;
                }
                if name_is(name, listed.name) {
                    let start = le_u64(&entry, LIST_START_VCN);
                    // A stream's pieces are listed in order.
                    if previous.is_some_and(|before| start <= before) {
                        return Err(FsError::Corrupt);
                    }
                    previous = Some(start);
                    if start > vcn {
                        break;
                    }
                    found = Some((le_u64(&entry, LIST_REFERENCE), start));
                }
            }
            pos += length;
        }
        Ok(found)
    }

    /// Read a record that holds attributes of the file whose base record is
    /// `base`: the base record itself, or one of its extension records.
    fn extension_record<'b>(
        &mut self,
        reference: u64,
        base: u64,
        buf: &'b mut [u8],
    ) -> Result<Record<'b>, FsError> {
        let number = reference & RECORD_NUMBER_MASK;
        self.load_record(number, buf)?;
        let record = Record::parse(buf, number)?;
        let owner = if number == base & RECORD_NUMBER_MASK {
            0
        } else {
            base
        };
        if record.flags & RECORD_IN_USE == 0
            || u64::from(record.seq) != reference >> 48
            || record.base != owner
        {
            return Err(FsError::Corrupt);
        }
        Ok(record)
    }

    /// Read bytes of a stream kept through an attribute list, piece by
    /// piece.
    fn read_listed(
        &mut self,
        listed: &Listed<'_>,
        offset: u64,
        out: &mut [u8],
    ) -> Result<(), FsError> {
        let end = offset
            .checked_add(out.len() as u64)
            .ok_or(FsError::Corrupt)?;
        if end > listed.size {
            return Err(FsError::Corrupt);
        }
        if listed.resident {
            let mut buf = [0u8; MAX_RECORD_SIZE];
            let record_size = self.record_size;
            let (reference, _) = self.find_piece(listed, 0)?.ok_or(FsError::Corrupt)?;
            let holder = self.extension_record(reference, listed.base, &mut buf[..record_size])?;
            let Value::Resident(value) = piece(&holder, listed.kind, listed.name, 0)?.value else {
                return Err(FsError::Corrupt);
            };
            let start = offset as usize;
            out.copy_from_slice(
                value
                    .get(start..start + out.len())
                    .ok_or(FsError::Corrupt)?,
            );
            return Ok(());
        }
        let from_disk = listed
            .initialized
            .saturating_sub(offset)
            .min(out.len() as u64) as usize;
        out[from_disk..].fill(0);
        self.read_listed_runs(listed, offset, &mut out[..from_disk])
    }

    /// Read bytes of a non-resident stream kept through an attribute list
    /// as they are on disk, up to its allocated size, through the runs of
    /// each piece.
    fn read_listed_runs(
        &mut self,
        listed: &Listed<'_>,
        offset: u64,
        out: &mut [u8],
    ) -> Result<(), FsError> {
        if listed.resident
            || offset
                .checked_add(out.len() as u64)
                .is_none_or(|end| end > listed.allocated)
        {
            return Err(FsError::Corrupt);
        }
        let mut buf = [0u8; MAX_RECORD_SIZE];
        let record_size = self.record_size;
        let clusters = listed.allocated >> self.cluster_shift;
        let from_disk = out.len();
        let mut done = 0;
        while done < from_disk {
            let position = offset + done as u64;
            let vcn = position >> self.cluster_shift;
            let (reference, start) = self.find_piece(listed, vcn)?.ok_or(FsError::Corrupt)?;
            let holder = self.extension_record(reference, listed.base, &mut buf[..record_size])?;
            let attr = piece(&holder, listed.kind, listed.name, start)?;
            let Value::NonResident(nr) = attr.value else {
                return Err(FsError::Corrupt);
            };
            if nr.highest_vcn < vcn || nr.highest_vcn >= clusters {
                return Err(FsError::Corrupt);
            }
            let piece_end = (nr.highest_vcn + 1) << self.cluster_shift;
            let take = (piece_end - position).min((from_disk - done) as u64) as usize;
            let sparse = listed.flags & (ATTR_SPARSE | ATTR_COMPRESSION_MASK) != 0;
            let pairs = Pairs::new_at(nr.pairs, self.cluster_count, sparse, start);
            self.read_runs(pairs, position, &mut out[done..done + take])?;
            done += take;
        }
        Ok(())
    }

    /// Read bytes of a non-resident stream as they are on disk, up to its
    /// allocated size, ignoring compression and the initialized size.
    fn read_raw(
        &mut self,
        stream: &Stream<'_>,
        offset: u64,
        out: &mut [u8],
    ) -> Result<(), FsError> {
        match stream {
            Stream::Here(attr) => {
                let Value::NonResident(nr) = attr.value else {
                    return Err(FsError::Corrupt);
                };
                if offset
                    .checked_add(out.len() as u64)
                    .is_none_or(|end| end > nr.allocated)
                {
                    return Err(FsError::Corrupt);
                }
                let pairs = self.pairs(attr, &nr);
                self.read_runs(pairs, offset, out)
            }
            Stream::Listed(listed) => self.read_listed_runs(listed, offset, out),
        }
    }

    /// Whether virtual cluster `vcn` of a non-resident stream is a hole.
    fn is_hole(&mut self, stream: &Stream<'_>, vcn: u64) -> Result<bool, FsError> {
        let find = |pairs: Pairs<'_>| {
            for run in pairs {
                let run = run?;
                if vcn >= run.vcn && vcn - run.vcn < run.len {
                    return Ok(run.lcn == SPARSE_LCN);
                }
            }
            Err(FsError::Corrupt)
        };
        match stream {
            Stream::Here(attr) => {
                let Value::NonResident(nr) = attr.value else {
                    return Err(FsError::Corrupt);
                };
                find(self.pairs(attr, &nr))
            }
            Stream::Listed(listed) => {
                let (reference, start) = self.find_piece(listed, vcn)?.ok_or(FsError::Corrupt)?;
                let mut buf = [0u8; MAX_RECORD_SIZE];
                let record_size = self.record_size;
                let holder =
                    self.extension_record(reference, listed.base, &mut buf[..record_size])?;
                let attr = piece(&holder, listed.kind, listed.name, start)?;
                let Value::NonResident(nr) = attr.value else {
                    return Err(FsError::Corrupt);
                };
                find(Pairs::new_at(nr.pairs, self.cluster_count, true, start))
            }
        }
    }

    /// Read bytes of an LZNT1-compressed stream.
    ///
    /// NTFS compresses a stream in units of 16 clusters. A unit is either
    /// all holes (zeros), stored whole (its last cluster is not a hole), or
    /// compressed: its first clusters hold LZNT1 chunks, each of which
    /// decompresses to 4 KiB, and the rest are holes.
    ///
    /// The chunk being decompressed lives in this function's frame, which
    /// is kept out of [`FileSystem::read`] so reading an ordinary file
    /// does not pay for it on the stack.
    #[inline(never)]
    fn read_compressed(
        &mut self,
        stream: &Stream<'_>,
        offset: u64,
        out: &mut [u8],
    ) -> Result<(), FsError> {
        if stream.flags() & ATTR_COMPRESSION_MASK != ATTR_LZNT1
            || stream.compression_unit() != COMPRESSION_UNIT_SHIFT
            || self.cluster_shift > MAX_COMPRESSED_CLUSTER_SHIFT
        {
            return Err(FsError::Unsupported);
        }
        let unit_shift = self.cluster_shift + u32::from(COMPRESSION_UNIT_SHIFT);
        let unit_bytes = 1u64 << unit_shift;
        let (allocated, initialized) = stream.extent();
        if !allocated.is_multiple_of(unit_bytes) {
            return Err(FsError::Corrupt);
        }
        let chunk_bytes = LZNT1_CHUNK as u64;
        let mut decompressed = [0u8; LZNT1_CHUNK];
        let mut held: Option<u64> = None;
        let mut done = 0;
        while done < out.len() {
            let position = offset + done as u64;
            let within = (position % chunk_bytes) as usize;
            let take = (LZNT1_CHUNK - within).min(out.len() - done);
            let piece = &mut out[done..done + take];
            done += take;
            let from_disk = initialized.saturating_sub(position).min(take as u64) as usize;
            piece[from_disk..].fill(0);
            if from_disk == 0 {
                continue;
            }
            let piece = &mut piece[..from_disk];
            let chunk = position / chunk_bytes;
            if held == Some(chunk) {
                piece.copy_from_slice(&decompressed[within..within + from_disk]);
                continue;
            }
            let unit = position >> unit_shift;
            let first = unit << COMPRESSION_UNIT_SHIFT;
            if self.is_hole(stream, first)? {
                piece.fill(0);
            } else if !self.is_hole(stream, first + (1 << COMPRESSION_UNIT_SHIFT) - 1)? {
                self.read_raw(stream, position, piece)?;
            } else {
                let unit_start = unit << unit_shift;
                let index = (position - unit_start) / chunk_bytes;
                self.decompress_chunk(stream, unit_start, unit_bytes, index, &mut decompressed)?;
                held = Some(chunk);
                piece.copy_from_slice(&decompressed[within..within + from_disk]);
            }
        }
        Ok(())
    }

    /// Decompress chunk `index` of the compressed unit at stream offset
    /// `unit_start` into `out`. Chunks are found by walking the chunk
    /// headers from the start of the unit; a zero header ends the unit, and
    /// the chunks after it (and the bytes a chunk does not fill) are zeros.
    #[inline(never)]
    fn decompress_chunk(
        &mut self,
        stream: &Stream<'_>,
        unit_start: u64,
        unit_bytes: u64,
        index: u64,
        out: &mut [u8; LZNT1_CHUNK],
    ) -> Result<(), FsError> {
        let mut pos = 0u64;
        let mut chunk = 0;
        let header = loop {
            if pos + 2 > unit_bytes {
                return Err(FsError::Corrupt);
            }
            let mut raw = [0u8; 2];
            self.read_raw(stream, unit_start + pos, &mut raw)?;
            let header = u16::from_le_bytes(raw);
            if header == 0 {
                out.fill(0);
                return Ok(());
            }
            if chunk == index {
                break header;
            }
            pos += u64::from(header & 0x0FFF) + 3;
            chunk += 1;
        };
        let len = usize::from(header & 0x0FFF) + 1;
        if pos + 2 + len as u64 > unit_bytes {
            return Err(FsError::Corrupt);
        }
        let start = unit_start + pos + 2;
        if header & 0x8000 == 0 {
            // Stored as is.
            self.read_raw(stream, start, &mut out[..len])?;
            out[len..].fill(0);
            return Ok(());
        }
        let mut input = Lznt1Input {
            start,
            len,
            pos: 0,
            window_at: 0,
            window_len: 0,
            window: [0; LZNT1_WINDOW],
        };
        let mut written = 0;
        while let Some(tag) = self.lznt1_byte(stream, &mut input)? {
            for bit in 0..8 {
                if input.pos == input.len {
                    break;
                }
                if tag & (1 << bit) == 0 {
                    let byte = self
                        .lznt1_byte(stream, &mut input)?
                        .ok_or(FsError::Corrupt)?;
                    *out.get_mut(written).ok_or(FsError::Corrupt)? = byte;
                    written += 1;
                    continue;
                }
                let low = self
                    .lznt1_byte(stream, &mut input)?
                    .ok_or(FsError::Corrupt)?;
                let high = self
                    .lznt1_byte(stream, &mut input)?
                    .ok_or(FsError::Corrupt)?;
                let token = u16::from_le_bytes([low, high]);
                if written == 0 {
                    return Err(FsError::Corrupt);
                }
                // The further into the chunk, the more bits go to the
                // distance back and the fewer to the length.
                let mut length_bits = 12;
                let mut reach = written - 1;
                while reach >= 0x10 {
                    length_bits -= 1;
                    reach >>= 1;
                }
                let distance = usize::from(token >> length_bits) + 1;
                let length = usize::from(token & ((1 << length_bits) - 1)) + 3;
                if distance > written || written + length > LZNT1_CHUNK {
                    return Err(FsError::Corrupt);
                }
                for _ in 0..length {
                    out[written] = out[written - distance];
                    written += 1;
                }
            }
        }
        out[written..].fill(0);
        Ok(())
    }

    /// The next compressed byte of `input`, or `None` at its end.
    fn lznt1_byte(
        &mut self,
        stream: &Stream<'_>,
        input: &mut Lznt1Input,
    ) -> Result<Option<u8>, FsError> {
        if input.pos == input.len {
            return Ok(None);
        }
        if input.pos >= input.window_at + input.window_len {
            let len = (input.len - input.pos).min(LZNT1_WINDOW);
            let start = input.start + input.pos as u64;
            self.read_raw(stream, start, &mut input.window[..len])?;
            input.window_at = input.pos;
            input.window_len = len;
        }
        let byte = input.window[input.pos - input.window_at];
        input.pos += 1;
        Ok(Some(byte))
    }

    /// Read MFT record `number` into `buf` and apply its update sequence.
    fn load_record(&mut self, number: u64, buf: &mut [u8]) -> Result<(), FsError> {
        if number >= self.mft_records {
            return Err(FsError::Corrupt);
        }
        let mft = self.mft;
        let offset = number * self.record_size as u64;
        self.read_runs(mft.iter(), offset, buf)?;
        apply_fixups(buf, b"FILE", FILE_HEADER_LEN)
    }

    /// Read the record a file reference names. It must be in use, a base
    /// record, and still hold the same file.
    fn record<'b>(&mut self, reference: u64, buf: &'b mut [u8]) -> Result<Record<'b>, FsError> {
        let number = reference & RECORD_NUMBER_MASK;
        self.load_record(number, buf)?;
        let record = Record::parse(buf, number)?;
        if record.flags & RECORD_IN_USE == 0
            || u64::from(record.seq) != reference >> 48
            || record.base != 0
        {
            return Err(FsError::Corrupt);
        }
        Ok(record)
    }

    /// Read a metadata record by number, whatever its sequence number.
    fn system_record<'b>(&mut self, number: u64, buf: &'b mut [u8]) -> Result<Record<'b>, FsError> {
        self.load_record(number, buf)?;
        let record = Record::parse(buf, number)?;
        if record.flags & RECORD_IN_USE == 0 || record.base != 0 {
            return Err(FsError::Corrupt);
        }
        Ok(record)
    }

    /// Upper-case `unit` through the volume's `$UpCase` table.
    fn upcase(&mut self, unit: u16) -> Result<u16, FsError> {
        if let Some(&mapped) = self.upcase.get(usize::from(unit)) {
            return Ok(mapped);
        }
        let offset = u64::from(unit) * 2;
        let chunk = offset & !(BLOCK_SIZE as u64 - 1);
        if self.upcase_chunk_offset != Some(chunk) {
            self.upcase_chunk_offset = None;
            let runs = self.upcase_runs;
            let mut piece = [0u8; BLOCK_SIZE];
            self.read_runs(runs.iter(), chunk, &mut piece)?;
            self.upcase_chunk = piece;
            self.upcase_chunk_offset = Some(chunk);
        }
        Ok(le_u16(&self.upcase_chunk, (offset - chunk) as usize))
    }

    /// Upper-case `ch` through the cached part of the table only.
    fn upcase_cached(&self, ch: char) -> u32 {
        match self.upcase.get(ch as usize) {
            Some(&mapped) => u32::from(mapped),
            None => ch as u32,
        }
    }

    /// Describe the `$I30` index of directory record `record`, whose file
    /// reference is `base`.
    fn dir_index<'a>(&mut self, record: &Record<'a>, base: u64) -> Result<DirIndex<'a>, FsError> {
        let root = record
            .find(AT_INDEX_ROOT, &I30)?
            .ok_or_else(|| record.missing())?;
        let Value::Resident(value) = root.value else {
            return Err(FsError::Corrupt);
        };
        if value.len() < 32 || le_u32(value, 0) != AT_FILE_NAME {
            return Err(FsError::Corrupt);
        }
        if le_u32(value, 4) != COLLATION_FILE_NAME {
            return Err(FsError::Unsupported);
        }
        let block_size = le_u32(value, 8) as usize;
        if !block_size.is_power_of_two() || block_size < MIN_INDEX_BLOCK {
            return Err(FsError::Corrupt);
        }
        if block_size > MAX_RECORD_SIZE {
            return Err(FsError::Unsupported);
        }
        let entries = le_u32(value, 16) as usize;
        let length = le_u32(value, 20) as usize;
        if entries < 16
            || !entries.is_multiple_of(8)
            || entries > length
            || length > value.len() - 16
        {
            return Err(FsError::Corrupt);
        }
        let large = value[28] & 1 != 0;
        let vcn_shift = if block_size as u64 >= self.cluster_bytes() {
            self.cluster_shift
        } else {
            BLOCK_SHIFT
        };
        let mut index = DirIndex {
            block_size,
            root: &value[16 + entries..16 + length],
            large,
            allocation: None,
            bitmap: None,
            blocks: 0,
            vcn_shift,
        };
        if !large {
            return Ok(index);
        }
        let allocation = self
            .stream(record, base, AT_INDEX_ALLOCATION, &I30)?
            .ok_or(FsError::Corrupt)?;
        if allocation.is_resident() {
            return Err(FsError::Corrupt);
        }
        if !allocation.is_plain() {
            return Err(FsError::Unsupported);
        }
        let size = allocation.size();
        let initialized = match allocation {
            Stream::Here(Attr {
                value: Value::NonResident(nr),
                ..
            }) => nr.initialized,
            Stream::Listed(listed) => listed.initialized,
            Stream::Here(_) => return Err(FsError::Corrupt),
        };
        if size == 0 || !size.is_multiple_of(block_size as u64) || initialized != size {
            return Err(FsError::Corrupt);
        }
        let blocks = size / block_size as u64;
        let bitmap = self
            .stream(record, base, AT_BITMAP, &I30)?
            .ok_or(FsError::Corrupt)?;
        if !bitmap.is_plain() {
            return Err(FsError::Unsupported);
        }
        if bitmap.size().saturating_mul(8) < blocks {
            return Err(FsError::Corrupt);
        }
        index.allocation = Some(allocation);
        index.bitmap = Some(bitmap);
        index.blocks = blocks;
        Ok(index)
    }

    /// Whether index block `block` is in use.
    fn block_in_use(&mut self, index: &DirIndex<'_>, block: u64) -> Result<bool, FsError> {
        let bitmap = index.bitmap.ok_or(FsError::Corrupt)?;
        let byte = block / 8;
        if byte >= bitmap.size() {
            return Err(FsError::Corrupt);
        }
        let mut value = [0u8];
        self.read_stream(&bitmap, byte, &mut value)?;
        Ok(value[0] >> (block % 8) & 1 != 0)
    }

    /// The index block a subnode VCN names; it must exist and be in use.
    fn block_at(&mut self, index: &DirIndex<'_>, vcn: u64) -> Result<u64, FsError> {
        let bytes = vcn
            .checked_mul(1 << index.vcn_shift)
            .ok_or(FsError::Corrupt)?;
        if !index.large || !bytes.is_multiple_of(index.block_size as u64) {
            return Err(FsError::Corrupt);
        }
        let block = bytes / index.block_size as u64;
        if block >= index.blocks || !self.block_in_use(index, block)? {
            return Err(FsError::Corrupt);
        }
        Ok(block)
    }
}

impl IndexCache {
    /// Load index block `block` of directory `dir` and return the range of
    /// its entries.
    fn load<D: BlockDevice>(
        &mut self,
        vol: &mut Volume<D>,
        dir: u64,
        index: &DirIndex<'_>,
        block: u64,
    ) -> Result<(usize, usize), FsError> {
        let size = index.block_size;
        let data = &mut self.data[..size];
        if self.key != Some((dir, block)) {
            self.key = None;
            let allocation = index.allocation.ok_or(FsError::Corrupt)?;
            vol.read_stream(&allocation, block * size as u64, data)?;
            apply_fixups(data, b"INDX", INDX_HEADER_LEN)?;
        }
        let expected_vcn = (block * size as u64) >> index.vcn_shift;
        let usa_end = usize::from(le_u16(data, 4)) + 2 * usize::from(le_u16(data, 6));
        let entries = le_u32(data, 24) as usize;
        let length = le_u32(data, 28) as usize;
        let allocated = le_u32(data, 32) as usize;
        if le_u64(data, 16) != expected_vcn
            || entries < 16
            || !entries.is_multiple_of(8)
            || 24 + entries < usa_end
            || entries > length
            || length > allocated
            || allocated > size - 24
        {
            return Err(FsError::Corrupt);
        }
        self.key = Some((dir, block));
        Ok((24 + entries, 24 + length))
    }
}

impl<D: BlockDevice> NtfsFileSystem<D> {
    /// Check the boot sector and the core metadata files of `device` and
    /// mount it read-only.
    /// Whether block 0 of `device` carries the NTFS boot-sector signature.
    /// Other readers use this to skip NTFS volumes: an NTFS boot sector
    /// keeps FAT's layout, so a FAT reader would otherwise take it for a
    /// damaged FAT volume.
    pub fn has_signature(device: &mut D) -> Result<bool, FsError> {
        if device.block_size_bytes() as usize != BLOCK_SIZE {
            return Ok(false);
        }
        let mut boot = [0u8; BLOCK_SIZE];
        device.read_blocks(0, 1, &mut boot)?;
        Ok(&boot[3..11] == b"NTFS    ")
    }

    pub fn mount(mut device: D) -> Result<Self, FsError> {
        if device.block_size_bytes() as usize != BLOCK_SIZE {
            return Err(FsError::Unsupported);
        }
        let mut boot = [0u8; BLOCK_SIZE];
        device.read_blocks(0, 1, &mut boot)?;
        if &boot[3..11] != b"NTFS    " {
            return Err(FsError::NotThisFormat);
        }
        if boot[510..512] != [0x55, 0xAA] {
            return Err(FsError::Corrupt);
        }
        let sector_size = le_u16(&boot, 11);
        if !sector_size.is_power_of_two() || !(512..=4096).contains(&sector_size) {
            return Err(FsError::Corrupt);
        }
        let sector_shift = sector_size.trailing_zeros();
        // Fields kept from FAT that NTFS requires to be zero: reserved
        // sectors, FAT count, root entries, 16-bit sector count, sectors
        // per FAT and 32-bit sector count.
        if le_u16(&boot, 14) != 0
            || boot[16] != 0
            || le_u16(&boot, 17) != 0
            || le_u16(&boot, 19) != 0
            || le_u16(&boot, 22) != 0
            || le_u32(&boot, 32) != 0
        {
            return Err(FsError::Corrupt);
        }
        let per_cluster = boot[13];
        let cluster_shift = match per_cluster {
            0 => return Err(FsError::Corrupt),
            1..=0x80 if per_cluster.is_power_of_two() => {
                sector_shift + per_cluster.trailing_zeros()
            }
            1..=0x80 => return Err(FsError::Corrupt),
            // Larger clusters are stored as a negative power of two.
            _ => sector_shift + (256 - u32::from(per_cluster)),
        };
        if cluster_shift > MAX_CLUSTER_SHIFT {
            return Err(FsError::Unsupported);
        }
        let volume_bytes = le_u64(&boot, 40)
            .checked_mul(u64::from(sector_size))
            .ok_or(FsError::Corrupt)?;
        let device_bytes = device
            .block_count()
            .checked_mul(BLOCK_SIZE as u64)
            .ok_or(FsError::Corrupt)?;
        let cluster_count = volume_bytes >> cluster_shift;
        if volume_bytes > device_bytes || cluster_count < 2 {
            return Err(FsError::Corrupt);
        }
        let record_size = scaled_size(boot[64], cluster_shift)?;
        if !(MIN_RECORD_SIZE..=MAX_RECORD_SIZE).contains(&record_size) {
            return Err(FsError::Unsupported);
        }
        let index_size = scaled_size(boot[68], cluster_shift)?;
        if !(MIN_INDEX_BLOCK..=MAX_RECORD_SIZE).contains(&index_size) {
            return Err(FsError::Unsupported);
        }
        let mft_lcn = le_u64(&boot, 48);
        let mirror_lcn = le_u64(&boot, 56);
        if mft_lcn >= cluster_count || mirror_lcn >= cluster_count {
            return Err(FsError::Corrupt);
        }

        let mut vol = Volume {
            device,
            cluster_shift,
            cluster_count,
            record_size,
            mft_records: 0,
            mft: Extents::EMPTY,
            upcase_runs: Extents::EMPTY,
            upcase: [0; UPCASE_CACHED],
            upcase_chunk: [0; BLOCK_SIZE],
            upcase_chunk_offset: None,
        };

        // The MFT's first record describes where the rest of the MFT is.
        let mut buf = [0u8; MAX_RECORD_SIZE];
        let record = &mut buf[..record_size];
        let mft_byte = mft_lcn << cluster_shift;
        if mft_byte + record_size as u64 > cluster_count << cluster_shift {
            return Err(FsError::Corrupt);
        }
        vol.read_bytes(mft_byte, record)?;
        apply_fixups(record, b"FILE", FILE_HEADER_LEN)?;
        let mft = Record::parse(record, MFT_RECORD)?;
        if mft.flags & RECORD_IN_USE == 0 || mft.base != 0 {
            return Err(FsError::Corrupt);
        }
        let (extents, size) = vol.metadata_stream::<MAX_MFT_RUNS>(&mft)?;
        if extents.runs[0].lcn != mft_lcn || !size.is_multiple_of(record_size as u64) {
            return Err(FsError::Corrupt);
        }
        let mft_records = size / record_size as u64;
        if mft_records < FIRST_USER_RECORD {
            return Err(FsError::Corrupt);
        }
        vol.mft = extents;
        vol.mft_records = mft_records;

        let volume = vol.system_record(VOLUME_RECORD, &mut buf[..record_size])?;
        let info = volume
            .find(AT_VOLUME_INFORMATION, &[])?
            .ok_or(FsError::Corrupt)?;
        let Value::Resident(info) = info.value else {
            return Err(FsError::Corrupt);
        };
        if info.len() < 12 {
            return Err(FsError::Corrupt);
        }
        let version = (info[8], info[9]);
        if version.0 != 3 || version.1 > 1 {
            return Err(FsError::Unsupported);
        }
        let dirty = le_u16(info, 10) & 1 != 0;

        let upcase = vol.system_record(UPCASE_RECORD, &mut buf[..record_size])?;
        let (extents, size) = vol.metadata_stream::<MAX_UPCASE_RUNS>(&upcase)?;
        if size != UPCASE_BYTES {
            return Err(FsError::Corrupt);
        }
        vol.upcase_runs = extents;
        let mut table = [0u8; UPCASE_CACHED * 2];
        vol.read_runs(extents.iter(), 0, &mut table)?;
        for (slot, pair) in vol.upcase.iter_mut().zip(table.as_chunks::<2>().0) {
            *slot = u16::from_le_bytes(*pair);
        }

        let root = vol.system_record(ROOT_RECORD, &mut buf[..record_size])?;
        if root.flags & RECORD_IS_DIRECTORY == 0 || root.has(AT_REPARSE_POINT)? {
            return Err(FsError::Corrupt);
        }
        let root_reference = ROOT_RECORD | u64::from(root.seq) << 48;
        vol.dir_index(&root, root_reference)?;
        let root = root_reference;

        Ok(Self {
            vol,
            root,
            dirty,
            version,
            index: IndexCache {
                key: None,
                data: [0; MAX_RECORD_SIZE],
            },
        })
    }

    /// Whether Windows marked the volume as needing a check (`chkdsk`).
    pub const fn is_dirty(&self) -> bool {
        self.dirty
    }

    /// The NTFS version, such as `(3, 1)`.
    pub const fn version(&self) -> (u8, u8) {
        self.version
    }

    /// What kind of special file or folder `node` is: a link, or a file
    /// this reader refuses (encrypted, cloud, system-compressed), so the
    /// desktop can say why in plain words.
    pub fn special(&mut self, node: &Node) -> Result<NtfsSpecial, FsError> {
        let mut buf = [0u8; MAX_RECORD_SIZE];
        let record_size = self.vol.record_size;
        let record = self.vol.record(node.id, &mut buf[..record_size])?;
        if record.has(AT_REPARSE_POINT)? {
            return Ok(match self.vol.reparse(&record, node.id, None)? {
                Some(Reparse::Link(kind, _) | Reparse::Not(kind)) => kind,
                None => NtfsSpecial::None,
            });
        }
        if record.flags & RECORD_IS_DIRECTORY == 0
            && let Some(stream) = self.vol.stream(&record, node.id, AT_DATA, &[])?
            && stream.flags() & ATTR_ENCRYPTED != 0
        {
            return Ok(NtfsSpecial::Encrypted);
        }
        Ok(NtfsSpecial::None)
    }

    pub fn into_device(self) -> D {
        self.vol.device
    }

    /// Read a directory's record and describe its `$I30` index.
    fn dir_record<'b>(&mut self, dir: &Node, buf: &'b mut [u8]) -> Result<Record<'b>, FsError> {
        if dir.kind != NodeKind::Directory {
            return Err(FsError::NotADirectory);
        }
        let record = self.vol.record(dir.id, buf)?;
        if record.flags & RECORD_IS_DIRECTORY == 0 {
            return Err(FsError::Corrupt);
        }
        if record.has(AT_REPARSE_POINT)? {
            // A junction or a mount point: its own index is not what it
            // shows.
            return Err(FsError::Unsupported);
        }
        Ok(record)
    }

    /// The next listable index entry of `dir` at or after `cursor`.
    ///
    /// `cursor.position` holds the index block in its high 32 bits (0 for
    /// the index root, `n + 1` for block `n`) and the entry's position in
    /// that block in its low 32 bits.
    fn next_candidate(
        &mut self,
        dir: &Node,
        cursor: &mut DirCursor,
    ) -> Result<Option<Candidate>, FsError> {
        let mut buf = [0u8; MAX_RECORD_SIZE];
        let record_size = self.vol.record_size;
        let record = self.dir_record(dir, &mut buf[..record_size])?;
        let index = self.vol.dir_index(&record, dir.id)?;
        let dir_record = dir.id & RECORD_NUMBER_MASK;
        loop {
            let block = cursor.position >> 32;
            let wanted = cursor.position & 0xFFFF_FFFF;
            let region = if block == 0 {
                index.root
            } else {
                let number = block - 1;
                if !index.large || number >= index.blocks {
                    return Ok(None);
                }
                if !self.vol.block_in_use(&index, number)? {
                    cursor.position = (block + 1) << 32;
                    continue;
                }
                let (start, end) = self.index.load(&mut self.vol, dir.id, &index, number)?;
                &self.index.data[start..end]
            };
            let mut pos = 0;
            let mut ordinal = 0;
            let found = loop {
                let entry = index_entry(region, pos)?;
                if entry.flags & ENTRY_LAST != 0 {
                    break None;
                }
                if ordinal == wanted {
                    break Some(entry);
                }
                pos += entry.len;
                ordinal += 1;
            };
            let Some(entry) = found else {
                if block == 0 && !index.large {
                    return Ok(None);
                }
                cursor.position = (block + 1) << 32;
                continue;
            };
            cursor.position += 1;
            let name = key_name(entry.key)?;
            let number = entry.reference & RECORD_NUMBER_MASK;
            if name.namespace == NAMESPACE_DOS || number < FIRST_USER_RECORD || number == dir_record
            {
                continue;
            }
            let mut candidate = Candidate {
                reference: entry.reference,
                size: name.data_size,
                units: [0; 255],
                len: name.units.len() / 2,
            };
            for (unit, pair) in candidate
                .units
                .iter_mut()
                .zip(name.units.as_chunks::<2>().0)
            {
                *unit = u16::from_le_bytes(*pair);
            }
            return Ok(Some(candidate));
        }
    }

    /// The node a directory entry names. `listed_size` is the size the
    /// index stores, used only when the record cannot give the real one.
    fn node_for(&mut self, reference: u64, listed_size: u64) -> Result<Node, FsError> {
        let mut buf = [0u8; MAX_RECORD_SIZE];
        let record_size = self.vol.record_size;
        let record = self.vol.record(reference, &mut buf[..record_size])?;
        if record.has(AT_REPARSE_POINT)?
            && let Some(Reparse::Link(_, len)) = self.vol.reparse(&record, reference, None)?
        {
            return Ok(Node {
                kind: NodeKind::Symlink,
                size: len as u64,
                id: reference,
            });
        }
        if record.flags & RECORD_IS_DIRECTORY != 0 {
            return Ok(Node {
                kind: NodeKind::Directory,
                size: 0,
                id: reference,
            });
        }
        let size = match self.vol.stream(&record, reference, AT_DATA, &[]) {
            Ok(Some(stream)) => stream.size(),
            // Reading such a file is refused, but it is still listed.
            Ok(None) if record.has(AT_REPARSE_POINT)? => listed_size,
            Ok(None) => return Err(FsError::Corrupt),
            Err(FsError::Unsupported) => listed_size,
            Err(error) => return Err(error),
        };
        Ok(Node {
            kind: NodeKind::File,
            size,
            id: reference,
        })
    }

    /// Find `name` in `dir` by descending its B-tree.
    fn find_in_dir(&mut self, dir: &Node, name: &[u8]) -> Result<Node, FsError> {
        if dir.kind != NodeKind::Directory {
            return Err(FsError::NotADirectory);
        }
        let mut target = [0u16; 255];
        let len = utf8_to_utf16(name, &mut target).ok_or(FsError::NotFound)?;
        for unit in &mut target[..len] {
            *unit = self.vol.upcase(*unit)?;
        }
        let (reference, size) = self
            .descend(dir, &target[..len])?
            .ok_or(FsError::NotFound)?;
        let number = reference & RECORD_NUMBER_MASK;
        if number < FIRST_USER_RECORD || number == dir.id & RECORD_NUMBER_MASK {
            return Err(FsError::NotFound);
        }
        self.node_for(reference, size)
    }

    /// Walk `dir`'s index from the root toward `target` (already
    /// upper-cased). Returns the matching entry's reference and listed size.
    fn descend(&mut self, dir: &Node, target: &[u16]) -> Result<Option<(u64, u64)>, FsError> {
        let mut buf = [0u8; MAX_RECORD_SIZE];
        let record_size = self.vol.record_size;
        let record = self.dir_record(dir, &mut buf[..record_size])?;
        let index = self.vol.dir_index(&record, dir.id)?;
        let mut region = index.root;
        let mut depth = 0;
        loop {
            let mut pos = 0;
            let next = loop {
                let entry = index_entry(region, pos)?;
                if entry.flags & ENTRY_LAST != 0 {
                    break entry.subnode;
                }
                let name = key_name(entry.key)?;
                match compare(&mut self.vol, target, name.units)? {
                    Ordering::Equal => return Ok(Some((entry.reference, name.data_size))),
                    Ordering::Less => break entry.subnode,
                    Ordering::Greater => pos += entry.len,
                }
            };
            let Some(vcn) = next else {
                return Ok(None);
            };
            depth += 1;
            if depth > MAX_INDEX_DEPTH {
                return Err(FsError::Corrupt);
            }
            let block = self.vol.block_at(&index, vcn)?;
            let (start, end) = self.index.load(&mut self.vol, dir.id, &index, block)?;
            region = &self.index.data[start..end];
        }
    }
}

impl<D: BlockDevice> Volume<D> {
    /// Read the reparse point of the file whose base record is `record`
    /// (file reference `base`), if it has one. For a link this reader
    /// follows, the target is written into `out` when given, as a path on
    /// this volume: `\` becomes `/`, and an absolute Windows target such
    /// as `\??\C:\Users` becomes `/Users`.
    fn reparse(
        &mut self,
        record: &Record<'_>,
        base: u64,
        out: Option<&mut [u8]>,
    ) -> Result<Option<Reparse>, FsError> {
        let Some(stream) = self.stream(record, base, AT_REPARSE_POINT, &[])? else {
            return Ok(None);
        };
        let size = stream.size();
        let mut header = [0u8; REPARSE_HEADER_LEN as usize];
        if size < REPARSE_HEADER_LEN {
            return Err(FsError::Corrupt);
        }
        self.read_stream(&stream, 0, &mut header)?;
        let tag = le_u32(&header, 0);
        let data_len = u64::from(le_u16(&header, 4));
        let data_end = REPARSE_HEADER_LEN + data_len;
        if data_end > size {
            return Err(FsError::Corrupt);
        }
        let (kind, fields, relative) = match tag {
            REPARSE_TAG_SYMLINK => {
                let mut fields = [0u8; 12];
                if data_len < 12 {
                    return Err(FsError::Corrupt);
                }
                self.read_stream(&stream, REPARSE_HEADER_LEN, &mut fields)?;
                let relative = le_u32(&fields, 8) & SYMLINK_FLAG_RELATIVE != 0;
                (NtfsSpecial::SymbolicLink, fields, relative)
            }
            REPARSE_TAG_MOUNT_POINT => {
                let mut fields = [0u8; 12];
                if data_len < 8 {
                    return Err(FsError::Corrupt);
                }
                self.read_stream(&stream, REPARSE_HEADER_LEN, &mut fields[..8])?;
                (NtfsSpecial::Junction, fields, false)
            }
            REPARSE_TAG_LX_SYMLINK => {
                return self.linux_link(&stream, data_end, out);
            }
            REPARSE_TAG_WOF => return Ok(Some(Reparse::Not(NtfsSpecial::SystemCompressed))),
            REPARSE_TAG_DEDUP => return Ok(Some(Reparse::Not(NtfsSpecial::Deduplicated))),
            _ if tag & REPARSE_TAG_CLOUD_MASK == REPARSE_TAG_CLOUD => {
                return Ok(Some(Reparse::Not(NtfsSpecial::CloudFile)));
            }
            _ => return Ok(Some(Reparse::Not(NtfsSpecial::Other(tag)))),
        };
        // The names follow the fixed fields: 12 bytes for a symbolic
        // link (which adds flags), 8 for a junction.
        let names = REPARSE_HEADER_LEN + if kind == NtfsSpecial::Junction { 8 } else { 12 };
        let offset = u64::from(le_u16(&fields, 0));
        let len = u64::from(le_u16(&fields, 2));
        let start = names + offset;
        if len % 2 != 0 || start + len > data_end {
            return Err(FsError::Corrupt);
        }
        Ok(Some(
            match self.windows_target(&stream, start, (len / 2) as usize, relative, out)? {
                Some(target) => Reparse::Link(kind, target),
                None => Reparse::Not(NtfsSpecial::LinkElsewhere),
            },
        ))
    }

    /// A WSL symbolic link: a version number (2), then the target in
    /// UTF-8, as Linux wrote it.
    fn linux_link(
        &mut self,
        stream: &Stream<'_>,
        data_end: u64,
        out: Option<&mut [u8]>,
    ) -> Result<Option<Reparse>, FsError> {
        let start = REPARSE_HEADER_LEN + 4;
        if data_end < start {
            return Err(FsError::Corrupt);
        }
        let mut version = [0u8; 4];
        self.read_stream(stream, REPARSE_HEADER_LEN, &mut version)?;
        let len = (data_end - start) as usize;
        if u32::from_le_bytes(version) != 2 || len == 0 || len > MAX_LINK_PATH {
            return Ok(Some(Reparse::Not(NtfsSpecial::LinkElsewhere)));
        }
        let mut target = [0u8; MAX_LINK_PATH];
        let target = &mut target[..len];
        self.read_stream(stream, start, target)?;
        if target.contains(&0) {
            return Err(FsError::Corrupt);
        }
        if let Some(out) = out {
            out.get_mut(..len)
                .ok_or(FsError::InvalidPath)?
                .copy_from_slice(target);
        }
        Ok(Some(Reparse::Link(NtfsSpecial::LinuxLink, len)))
    }

    /// Turn a Windows link target (`units` UTF-16 units of `stream` from
    /// byte `start`) into a path on this volume, written into `out` when
    /// given. Returns its length in UTF-8, or `None` when it cannot be
    /// followed here: a target on a network share or a volume named by
    /// its GUID, a drive-relative one (`C:foo`), or one with a name this
    /// reader cannot show.
    ///
    /// An absolute target names a drive letter, which this volume may not
    /// have now; it is taken as a path from this volume's root, so a link
    /// never leads off the volume.
    fn windows_target(
        &mut self,
        stream: &Stream<'_>,
        start: u64,
        units: usize,
        relative: bool,
        mut out: Option<&mut [u8]>,
    ) -> Result<Option<usize>, FsError> {
        let mut head = [0u16; 7];
        let head_len = units.min(head.len());
        for (index, unit) in head[..head_len].iter_mut().enumerate() {
            let mut raw = [0u8; 2];
            self.read_stream(stream, start + 2 * index as u64, &mut raw)?;
            *unit = u16::from_le_bytes(raw);
        }
        let head = &head[..head_len];
        let is_drive = |at: usize| {
            head.get(at)
                .is_some_and(|&unit| (u16::from(b'A')..=u16::from(b'Z')).contains(&(unit & !0x20)))
                && head.get(at + 1) == Some(&u16::from(b':'))
                && head.get(at + 2).is_none_or(|&unit| unit == 0x5C)
        };
        let skip = if head.starts_with(&NT_PREFIX) {
            if !is_drive(4) {
                return Ok(None);
            }
            6
        } else if relative {
            0
        } else if is_drive(0) {
            2
        } else if head.first() == Some(&0x5C) && head.get(1) != Some(&0x5C) {
            0
        } else {
            return Ok(None);
        };
        let mut len = 0;
        let mut put = |bytes: &[u8], out: &mut Option<&mut [u8]>| -> Result<bool, FsError> {
            if len + bytes.len() > MAX_LINK_PATH {
                return Ok(false);
            }
            if let Some(out) = out.as_deref_mut() {
                out.get_mut(len..len + bytes.len())
                    .ok_or(FsError::InvalidPath)?
                    .copy_from_slice(bytes);
            }
            len += bytes.len();
            Ok(true)
        };
        if skip == units {
            // The root of the drive.
            return Ok(if put(b"/", &mut out)? {
                Some(len)
            } else {
                None
            });
        }
        let mut high: Option<u16> = None;
        for index in skip..units {
            let mut raw = [0u8; 2];
            self.read_stream(stream, start + 2 * index as u64, &mut raw)?;
            let unit = u16::from_le_bytes(raw);
            let ch = match (high.take(), unit) {
                (None, 0xD800..=0xDBFF) => {
                    high = Some(unit);
                    continue;
                }
                (Some(first), 0xDC00..=0xDFFF) => char::from_u32(
                    0x10000 + ((u32::from(first) - 0xD800) << 10) + (u32::from(unit) - 0xDC00),
                ),
                (None, 0x5C) => Some('/'),
                (None, 0) => return Err(FsError::Corrupt),
                (None, _) => char::from_u32(u32::from(unit)),
                (Some(_), _) => None,
            };
            let Some(ch) = ch else {
                return Ok(None);
            };
            let mut utf8 = [0u8; 4];
            if !put(ch.encode_utf8(&mut utf8).as_bytes(), &mut out)? {
                return Ok(None);
            }
        }
        if high.is_some() || len == 0 {
            return Ok(None);
        }
        Ok(Some(len))
    }

    /// The run list and size of a metadata file's unnamed `$DATA`, which
    /// must be plain, have no holes, be fully initialized and fit in `N`
    /// runs.
    fn metadata_stream<const N: usize>(
        &self,
        record: &Record<'_>,
    ) -> Result<(Extents<N>, u64), FsError> {
        let attr = record.find(AT_DATA, &[])?.ok_or_else(|| record.missing())?;
        let Value::NonResident(nr) = attr.value else {
            return Err(FsError::Corrupt);
        };
        if !attr.is_plain() || attr.allows_sparse() {
            return Err(FsError::Corrupt);
        }
        self.check_runs(&attr, &nr)?;
        if nr.size == 0 || nr.initialized != nr.size {
            return Err(FsError::Corrupt);
        }
        let extents = Extents::decode(self.pairs(&attr, &nr))?;
        Ok((extents, nr.size))
    }
}

impl<D: BlockDevice> FileSystem for NtfsFileSystem<D> {
    fn root(&self) -> Node {
        Node {
            kind: NodeKind::Directory,
            size: 0,
            id: self.root,
        }
    }

    fn read_dir(
        &mut self,
        dir: &Node,
        cursor: &mut DirCursor,
    ) -> Result<Option<DirEntry>, FsError> {
        loop {
            let Some(candidate) = self.next_candidate(dir, cursor)? else {
                return Ok(None);
            };
            let node = self.node_for(candidate.reference, candidate.size)?;
            let mut name = [0u8; MAX_NAME_LEN];
            // A name longer than a `DirEntry` can hold in UTF-8 is skipped.
            if let Some(len) = utf16_to_utf8(&candidate.units[..candidate.len], &mut name)? {
                return Ok(DirEntry::new(node, &name[..len]));
            }
        }
    }

    fn read(&mut self, file: &Node, offset: u64, buffer: &mut [u8]) -> Result<usize, FsError> {
        if file.kind != NodeKind::File {
            return Err(FsError::NotAFile);
        }
        if offset >= file.size || buffer.is_empty() {
            return Ok(0);
        }
        let mut buf = [0u8; MAX_RECORD_SIZE];
        let record_size = self.vol.record_size;
        let record = self.vol.record(file.id, &mut buf[..record_size])?;
        if record.flags & RECORD_IS_DIRECTORY != 0 {
            return Err(FsError::Corrupt);
        }
        if record.has(AT_REPARSE_POINT)? {
            return Err(FsError::Unsupported);
        }
        let stream = self
            .vol
            .stream(&record, file.id, AT_DATA, &[])?
            .ok_or(FsError::Corrupt)?;
        if stream.size() != file.size {
            return Err(FsError::Corrupt);
        }
        let wanted = buffer
            .len()
            .min((file.size - offset).min(usize::MAX as u64) as usize);
        let out = &mut buffer[..wanted];
        if stream.is_plain() {
            self.vol.read_stream(&stream, offset, out)?;
        } else if stream.flags() & ATTR_ENCRYPTED != 0 {
            return Err(FsError::Unsupported);
        } else if stream.is_resident() {
            // A small file in a compressed folder: kept in the record
            // uncompressed.
            self.vol.read_stream(&stream, offset, out)?;
        } else {
            self.vol.read_compressed(&stream, offset, out)?;
        }
        Ok(wanted)
    }

    /// Names match ignoring case through the cached part of the volume's
    /// `$UpCase` table; other characters must match exactly. [`lookup`]
    /// does not use this: it compares through the whole table.
    ///
    /// [`lookup`]: FileSystem::lookup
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
                (Some(a), Some(b)) if self.vol.upcase_cached(a) == self.vol.upcase_cached(b) => {}
                _ => return false,
            }
        }
    }

    /// Descends the directory's B-tree instead of reading every entry,
    /// comparing names through the whole `$UpCase` table.
    fn find_child(&mut self, dir: &Node, name: &[u8]) -> Result<Node, FsError> {
        self.find_in_dir(dir, name)
    }

    /// Windows symbolic links and junctions, and WSL symbolic links. A
    /// Windows target is given with `/` for `\`, and an absolute one from
    /// this volume's root (see [`NtfsSpecial`]).
    fn read_link(&mut self, link: &Node, buffer: &mut [u8]) -> Result<usize, FsError> {
        if link.kind != NodeKind::Symlink {
            return Err(FsError::Unsupported);
        }
        let len = usize::try_from(link.size).map_err(|_| FsError::InvalidPath)?;
        let out = buffer.get_mut(..len).ok_or(FsError::InvalidPath)?;
        let mut buf = [0u8; MAX_RECORD_SIZE];
        let record_size = self.vol.record_size;
        let record = self.vol.record(link.id, &mut buf[..record_size])?;
        match self.vol.reparse(&record, link.id, Some(out))? {
            Some(Reparse::Link(_, read)) if read == len => Ok(len),
            _ => Err(FsError::Corrupt),
        }
    }
}

/// Check and remove the update sequence of a FILE or INDX record.
fn apply_fixups(buf: &mut [u8], magic: &[u8; 4], header_len: usize) -> Result<(), FsError> {
    if &buf[0..4] != magic {
        return Err(FsError::Corrupt);
    }
    let strides = buf.len() / FIXUP_STRIDE;
    let usa_offset = usize::from(le_u16(buf, 4));
    let count = usize::from(le_u16(buf, 6));
    // The array must sit in the header, before the first protected bytes.
    if count != strides + 1
        || usa_offset < header_len
        || !usa_offset.is_multiple_of(2)
        || usa_offset + 2 * count > FIXUP_STRIDE - 2
    {
        return Err(FsError::Corrupt);
    }
    let check = [buf[usa_offset], buf[usa_offset + 1]];
    for stride in 0..strides {
        let end = (stride + 1) * FIXUP_STRIDE - 2;
        if buf[end..end + 2] != check {
            // A torn write: part of the record is older than the rest.
            return Err(FsError::Corrupt);
        }
        let saved = usa_offset + 2 * (stride + 1);
        buf[end] = buf[saved];
        buf[end + 1] = buf[saved + 1];
    }
    Ok(())
}

/// Decode a size stored as clusters (positive) or as a power of two
/// (negative), as the boot sector stores record and index block sizes.
fn scaled_size(raw: u8, cluster_shift: u32) -> Result<usize, FsError> {
    let value = raw as i8;
    let size = match value {
        0 => return Err(FsError::Corrupt),
        1.. => (value as u64) << cluster_shift,
        -31..=-1 => 1 << (-value) as u32,
        _ => return Err(FsError::Corrupt),
    };
    if !size.is_power_of_two() {
        return Err(FsError::Corrupt);
    }
    usize::try_from(size).map_err(|_| FsError::Unsupported)
}

/// The index entry at `pos` of an entry region.
fn index_entry(region: &[u8], pos: usize) -> Result<IndexEntry<'_>, FsError> {
    let header = region.get(pos..pos + 16).ok_or(FsError::Corrupt)?;
    let len = usize::from(le_u16(header, 8));
    let key_len = usize::from(le_u16(header, 10));
    let flags = le_u16(header, 12);
    let subnode_len = if flags & ENTRY_HAS_SUBNODE != 0 { 8 } else { 0 };
    if len < 16 + subnode_len || !len.is_multiple_of(8) {
        return Err(FsError::Corrupt);
    }
    let raw = region.get(pos..pos + len).ok_or(FsError::Corrupt)?;
    let key = if flags & ENTRY_LAST != 0 {
        &raw[0..0]
    } else {
        if 16 + key_len + subnode_len > len {
            return Err(FsError::Corrupt);
        }
        &raw[16..16 + key_len]
    };
    Ok(IndexEntry {
        reference: le_u64(raw, 0),
        flags,
        key,
        subnode: (subnode_len != 0).then(|| le_u64(raw, len - 8)),
        len,
    })
}

fn key_name(key: &[u8]) -> Result<KeyName<'_>, FsError> {
    if key.len() < FILE_NAME_HEADER_LEN {
        return Err(FsError::Corrupt);
    }
    let units = usize::from(key[64]);
    let namespace = key[65];
    if units == 0 || namespace > 3 {
        return Err(FsError::Corrupt);
    }
    let name = key
        .get(FILE_NAME_HEADER_LEN..FILE_NAME_HEADER_LEN + 2 * units)
        .ok_or(FsError::Corrupt)?;
    Ok(KeyName {
        units: name,
        namespace,
        data_size: le_u64(key, 48),
    })
}

/// Compare an upper-cased name with a stored one the way NTFS orders file
/// names: unit by unit after upper-casing, then by length.
fn compare<D: BlockDevice>(
    vol: &mut Volume<D>,
    target: &[u16],
    stored: &[u8],
) -> Result<Ordering, FsError> {
    let stored_len = stored.len() / 2;
    for (index, &wanted) in target.iter().enumerate().take(stored_len) {
        let unit = vol.upcase(le_u16(stored, 2 * index))?;
        if wanted != unit {
            return Ok(wanted.cmp(&unit));
        }
    }
    Ok(target.len().cmp(&stored_len))
}

/// The piece of attribute `kind` named `name` that starts at VCN `start` in
/// `record` (a resident value counts as starting at 0).
fn piece<'a>(
    record: &Record<'a>,
    kind: u32,
    name: &[u16],
    start: u64,
) -> Result<Attr<'a>, FsError> {
    for attr in record.attributes() {
        let attr = attr?;
        if attr.kind != kind || !name_is(attr.name, name) {
            continue;
        }
        let first = match attr.value {
            Value::Resident(_) => 0,
            Value::NonResident(nr) => nr.lowest_vcn,
        };
        if first == start {
            return Ok(attr);
        }
    }
    Err(FsError::Corrupt)
}

fn name_is(stored: &[u8], wanted: &[u16]) -> bool {
    stored.len() == 2 * wanted.len()
        && wanted
            .iter()
            .enumerate()
            .all(|(index, &unit)| le_u16(stored, 2 * index) == unit)
}

/// Encode a UTF-8 name as UTF-16. `None` for invalid UTF-8 or a name longer
/// than NTFS allows.
fn utf8_to_utf16(name: &[u8], out: &mut [u16; 255]) -> Option<usize> {
    let name = core::str::from_utf8(name).ok()?;
    let mut len = 0;
    for unit in name.encode_utf16() {
        *out.get_mut(len)? = unit;
        len += 1;
    }
    Some(len)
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

/// Sign-extend a little-endian integer of 1 to 8 bytes.
fn signed_le(bytes: &[u8]) -> i64 {
    let mut value = [0u8; 8];
    value[..bytes.len()].copy_from_slice(bytes);
    let shift = 64 - 8 * bytes.len() as u32;
    (i64::from_le_bytes(value) << shift) >> shift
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
    use std::collections::BTreeMap;
    use std::ops::Range;
    use std::string::String;
    use std::vec;
    use std::vec::Vec;

    /// Memory-backed device that refuses all writes.
    pub(crate) struct Disk {
        bytes: Vec<u8>,
    }

    impl Disk {
        pub(crate) fn new(bytes: Vec<u8>) -> Self {
            Self { bytes }
        }
    }

    impl BlockDevice for Disk {
        fn block_size_bytes(&self) -> u32 {
            BLOCK_SIZE as u32
        }

        fn block_count(&self) -> u64 {
            (self.bytes.len() / BLOCK_SIZE) as u64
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
            panic!("the NTFS reader must never write");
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

    fn round8(value: usize) -> usize {
        (value + 7) & !7
    }

    fn utf16(name: &str) -> Vec<u16> {
        name.encode_utf16().collect()
    }

    /// A `$REPARSE_POINT` value: tag, data length, reserved, data.
    fn reparse_value(tag: u32, data: &[u8]) -> Vec<u8> {
        let mut out = tag.to_le_bytes().to_vec();
        out.extend((data.len() as u16).to_le_bytes());
        out.extend([0, 0]);
        out.extend(data);
        out
    }

    /// A Windows symbolic link (`flags` given) or junction (`None`) to
    /// `target` (UTF-16 units), shown as `print`.
    fn link_value(target: &[u16], print: &str, flags: Option<u32>) -> Vec<u8> {
        let print = utf16(print);
        let mut data = Vec::new();
        data.extend(0u16.to_le_bytes());
        data.extend(((target.len() * 2) as u16).to_le_bytes());
        data.extend(((target.len() * 2) as u16).to_le_bytes());
        data.extend(((print.len() * 2) as u16).to_le_bytes());
        let tag = match flags {
            Some(flags) => {
                data.extend(flags.to_le_bytes());
                REPARSE_TAG_SYMLINK
            }
            None => REPARSE_TAG_MOUNT_POINT,
        };
        for unit in target.iter().chain(&print) {
            data.extend(unit.to_le_bytes());
        }
        reparse_value(tag, &data)
    }

    fn symlink(target: &str, relative: bool) -> Vec<u8> {
        let flags = u32::from(relative) * SYMLINK_FLAG_RELATIVE;
        link_value(&utf16(target), target, Some(flags))
    }

    fn junction(target: &str) -> Vec<u8> {
        link_value(&utf16(target), target, None)
    }

    fn wsl_link(target: &str) -> Vec<u8> {
        let mut data = 2u32.to_le_bytes().to_vec();
        data.extend(target.bytes());
        reparse_value(REPARSE_TAG_LX_SYMLINK, &data)
    }

    /// The up-case mapping the test images use. Armenian sits past the part
    /// of the table the reader keeps in memory.
    fn upcase_of(code: u16) -> u16 {
        match code {
            0x61..=0x7A
            | 0xE0..=0xF6
            | 0xF8..=0xFE
            | 0x3B1..=0x3C1
            | 0x3C3..=0x3C9
            | 0x430..=0x44F => code - 0x20,
            0x450..=0x45F => code - 0x50,
            0x561..=0x586 => code - 0x30,
            _ => code,
        }
    }

    fn upcase_table() -> Vec<u8> {
        (0..=0xFFFFu32)
            .flat_map(|code| upcase_of(code as u16).to_le_bytes())
            .collect()
    }

    /// Write the update sequence of a FILE or INDX record whose header is
    /// already filled in.
    fn seal(buf: &mut [u8]) {
        let usa = usize::from(le_u16(buf, 4));
        let count = usize::from(le_u16(buf, 6));
        let usn = le_u16(buf, usa).wrapping_add(1).max(1);
        put_u16(buf, usa, usn);
        for stride in 0..count - 1 {
            let end = (stride + 1) * FIXUP_STRIDE - 2;
            buf.copy_within(end..end + 2, usa + 2 * (stride + 1));
            put_u16(buf, end, usn);
        }
    }

    fn signed_bytes(value: i64) -> Vec<u8> {
        let bytes = value.to_le_bytes();
        (1..=8)
            .map(|len| &bytes[..len])
            .find(|short| signed_le(short) == value)
            .unwrap()
            .to_vec()
    }

    /// Clusters of a stream: `Some(lcn)` for stored clusters, `None` for a
    /// hole.
    type Runs = Vec<(Option<u64>, u64)>;

    fn encode_runs(runs: &[(Option<u64>, u64)]) -> Vec<u8> {
        let mut out = Vec::new();
        let mut previous = 0i64;
        for &(lcn, len) in runs {
            let len = signed_bytes(len as i64);
            let offset = match lcn {
                Some(lcn) => {
                    let delta = signed_bytes(lcn as i64 - previous);
                    previous = lcn as i64;
                    delta
                }
                None => Vec::new(),
            };
            out.push((offset.len() as u8) << 4 | len.len() as u8);
            out.extend(len);
            out.extend(offset);
        }
        out.push(0);
        out
    }

    #[derive(Clone)]
    struct Stream {
        runs: Runs,
        size: u64,
        initialized: u64,
        /// Overrides for damage tests.
        allocated: Option<u64>,
        highest_vcn: Option<u64>,
        pairs: Option<Vec<u8>>,
        lowest_vcn: u64,
        compression_unit: u16,
    }

    impl Stream {
        fn new(runs: Runs, size: u64) -> Self {
            Self {
                runs,
                size,
                initialized: size,
                allocated: None,
                highest_vcn: None,
                pairs: None,
                lowest_vcn: 0,
                compression_unit: 0,
            }
        }
    }

    #[derive(Clone)]
    enum Body {
        Resident(Vec<u8>),
        NonResident(Stream),
    }

    #[derive(Clone)]
    struct AttrSpec {
        kind: u32,
        name: Vec<u16>,
        flags: u16,
        body: Body,
    }

    impl AttrSpec {
        fn resident(kind: u32, value: Vec<u8>) -> Self {
            Self {
                kind,
                name: Vec::new(),
                flags: 0,
                body: Body::Resident(value),
            }
        }
    }

    #[derive(Clone)]
    struct RecordSpec {
        seq: u16,
        flags: u16,
        attrs: Vec<AttrSpec>,
        /// File reference of the base record, for an extension record.
        base: u64,
    }

    fn encode_attr(attr: &AttrSpec, instance: usize, cluster: usize) -> Vec<u8> {
        let name: Vec<u8> = attr
            .name
            .iter()
            .flat_map(|unit| unit.to_le_bytes())
            .collect();
        let (header, mut out) = match &attr.body {
            Body::Resident(value) => {
                let value_offset = round8(24 + name.len());
                let mut out = vec![0u8; round8(value_offset + value.len())];
                put_u32(&mut out, 16, value.len() as u32);
                put_u16(&mut out, 20, value_offset as u16);
                out[value_offset..value_offset + value.len()].copy_from_slice(value);
                (24, out)
            }
            Body::NonResident(stream) => {
                let pairs = stream
                    .pairs
                    .clone()
                    .unwrap_or_else(|| encode_runs(&stream.runs));
                let clusters: u64 = stream.runs.iter().map(|run| run.1).sum();
                let pairs_offset = round8(64 + name.len());
                let mut out = vec![0u8; round8(pairs_offset + pairs.len())];
                out[8] = 1;
                put_u64(&mut out, 16, stream.lowest_vcn);
                put_u64(
                    &mut out,
                    24,
                    stream
                        .highest_vcn
                        .unwrap_or((stream.lowest_vcn + clusters).wrapping_sub(1)),
                );
                put_u16(&mut out, 32, pairs_offset as u16);
                put_u16(&mut out, 34, stream.compression_unit);
                put_u64(
                    &mut out,
                    40,
                    stream.allocated.unwrap_or(clusters * cluster as u64),
                );
                put_u64(&mut out, 48, stream.size);
                put_u64(&mut out, 56, stream.initialized);
                out[pairs_offset..pairs_offset + pairs.len()].copy_from_slice(&pairs);
                (64, out)
            }
        };
        let len = out.len() as u32;
        put_u32(&mut out, 0, attr.kind);
        put_u32(&mut out, 4, len);
        out[9] = attr.name.len() as u8;
        put_u16(&mut out, 10, header as u16);
        put_u16(&mut out, 12, attr.flags);
        put_u16(&mut out, 14, instance as u16);
        out[header..header + name.len()].copy_from_slice(&name);
        out
    }

    fn encode_record(spec: &RecordSpec, number: u64, size: usize, cluster: usize) -> Vec<u8> {
        let mut out = vec![0u8; size];
        let count = size / FIXUP_STRIDE + 1;
        let attrs_offset = round8(0x30 + 2 * count);
        out[0..4].copy_from_slice(b"FILE");
        put_u16(&mut out, 4, 0x30);
        put_u16(&mut out, 6, count as u16);
        put_u16(&mut out, 16, spec.seq);
        put_u16(&mut out, 18, 1);
        put_u16(&mut out, 20, attrs_offset as u16);
        put_u16(&mut out, 22, spec.flags);
        put_u32(&mut out, 28, size as u32);
        put_u64(&mut out, 32, spec.base);
        put_u16(&mut out, 40, spec.attrs.len() as u16);
        put_u32(&mut out, 44, number as u32);
        let mut pos = attrs_offset;
        for (instance, attr) in spec.attrs.iter().enumerate() {
            let bytes = encode_attr(attr, instance, cluster);
            assert!(pos + bytes.len() + 8 <= size, "record {number} is too full");
            out[pos..pos + bytes.len()].copy_from_slice(&bytes);
            pos += bytes.len();
        }
        put_u32(&mut out, pos, AT_END);
        put_u32(&mut out, 24, (pos + 8) as u32);
        seal(&mut out);
        out
    }

    fn file_name_key(parent: u64, name: &[u16], namespace: u8, size: u64, dir: bool) -> Vec<u8> {
        let mut key = vec![0u8; FILE_NAME_HEADER_LEN + 2 * name.len()];
        put_u64(&mut key, 0, parent);
        put_u64(&mut key, 40, size.next_multiple_of(8));
        put_u64(&mut key, 48, size);
        put_u32(&mut key, 56, if dir { 0x1000_0000 } else { 0x20 });
        key[64] = name.len() as u8;
        key[65] = namespace;
        for (index, unit) in name.iter().enumerate() {
            put_u16(&mut key, 66 + 2 * index, *unit);
        }
        key
    }

    struct Item {
        key: Vec<u8>,
        reference: u64,
        child: Option<u64>,
    }

    fn entry_size(key_len: usize, child: bool) -> usize {
        round8(16 + key_len) + if child { 8 } else { 0 }
    }

    fn entry_bytes(reference: u64, key: &[u8], child: Option<u64>, last: bool) -> Vec<u8> {
        let key_len = if last { 0 } else { key.len() };
        let len = entry_size(key_len, child.is_some());
        let mut out = vec![0u8; len];
        put_u64(&mut out, 0, if last { 0 } else { reference });
        put_u16(&mut out, 8, len as u16);
        put_u16(&mut out, 10, key_len as u16);
        let flags = if child.is_some() {
            ENTRY_HAS_SUBNODE
        } else {
            0
        } | if last { ENTRY_LAST } else { 0 };
        put_u16(&mut out, 12, flags);
        if !last {
            out[16..16 + key.len()].copy_from_slice(key);
        }
        if let Some(vcn) = child {
            put_u64(&mut out, len - 8, vcn);
        }
        out
    }

    fn node_entries(items: &[Item], tail: Option<u64>) -> Vec<u8> {
        let mut out = Vec::new();
        for item in items {
            out.extend(entry_bytes(item.reference, &item.key, item.child, false));
        }
        out.extend(entry_bytes(0, &[], tail, true));
        out
    }

    /// A directory's B-tree: the entries of the index root, and each index
    /// block's entries with whether it has children.
    struct Tree {
        root: Vec<u8>,
        blocks: Vec<(Vec<u8>, bool)>,
    }

    /// Build a B-tree bottom-up: fill nodes greedily and promote the entry
    /// that does not fit as the separator, until the top level fits in the
    /// root.
    fn build_tree(
        mut items: Vec<Item>,
        root_capacity: usize,
        block_capacity: usize,
        vcn_of: impl Fn(u64) -> u64,
    ) -> Tree {
        let mut blocks = Vec::new();
        let mut tail = None;
        loop {
            let entries = node_entries(&items, tail);
            if entries.len() <= root_capacity {
                return Tree {
                    root: entries,
                    blocks,
                };
            }
            let has_children = tail.is_some();
            let empty = entry_size(0, has_children);
            let mut next = Vec::new();
            let mut current: Vec<Item> = Vec::new();
            let mut used = empty;
            for item in items {
                let size = entry_size(item.key.len(), has_children);
                if used + size > block_capacity {
                    let vcn = vcn_of(blocks.len() as u64);
                    blocks.push((node_entries(&current, item.child), has_children));
                    next.push(Item {
                        child: Some(vcn),
                        ..item
                    });
                    current = Vec::new();
                    used = empty;
                } else {
                    used += size;
                    current.push(item);
                }
            }
            let vcn = vcn_of(blocks.len() as u64);
            blocks.push((node_entries(&current, tail), has_children));
            items = next;
            tail = Some(vcn);
        }
    }

    fn index_entries_start(block: usize) -> usize {
        round8(INDX_HEADER_LEN + 2 * (block / FIXUP_STRIDE + 1))
    }

    fn encode_index_block(entries: &[u8], has_children: bool, vcn: u64, block: usize) -> Vec<u8> {
        let mut out = vec![0u8; block];
        let start = index_entries_start(block);
        assert!(start + entries.len() <= block, "index block is too full");
        out[0..4].copy_from_slice(b"INDX");
        put_u16(&mut out, 4, INDX_HEADER_LEN as u16);
        put_u16(&mut out, 6, (block / FIXUP_STRIDE + 1) as u16);
        put_u64(&mut out, 16, vcn);
        put_u32(&mut out, 24, (start - 24) as u32);
        put_u32(&mut out, 28, (start - 24 + entries.len()) as u32);
        put_u32(&mut out, 32, (block - 24) as u32);
        out[36] = u8::from(has_children);
        out[start..start + entries.len()].copy_from_slice(entries);
        seal(&mut out);
        out
    }

    /// The disk byte ranges that hold `len` bytes of a stream from `offset`.
    fn stream_ranges(
        runs: &[(Option<u64>, u64)],
        cluster: usize,
        offset: usize,
        len: usize,
    ) -> Vec<Range<usize>> {
        let mut out = Vec::new();
        let mut vcn = 0usize;
        for &(lcn, count) in runs {
            let start = vcn * cluster;
            let end = (vcn + count as usize) * cluster;
            vcn += count as usize;
            let from = offset.max(start);
            let to = (offset + len).min(end);
            if from >= to {
                continue;
            }
            let lcn = lcn.expect("no bytes are stored in a hole") as usize;
            out.push(lcn * cluster + from - start..lcn * cluster + to - start);
        }
        assert_eq!(out.iter().map(|range| range.len()).sum::<usize>(), len);
        out
    }

    pub(crate) const ROOT: u64 = ROOT_RECORD;

    struct Child {
        reference: u64,
        name: Vec<u16>,
        namespace: u8,
        size: u64,
        dir: bool,
    }

    /// Builder for NTFS volumes.
    pub(crate) struct Image {
        sector: usize,
        cluster: usize,
        record: usize,
        index_block: usize,
        /// Most bytes of entries the index root of a directory may hold.
        root_capacity: usize,
        mft_records: u64,
        mft_runs: Runs,
        fragment_indexes: bool,
        /// A directory whose index blocks and bitmap go in extension
        /// records, through an attribute list.
        list_index: Option<u64>,
        version: (u8, u8),
        dirty: bool,
        /// Store only half of `$UpCase`.
        build_upcase_short: bool,
        data: Vec<u8>,
        next_lcn: u64,
        next_record: u64,
        records: BTreeMap<u64, RecordSpec>,
        dirs: BTreeMap<u64, Vec<Child>>,
    }

    /// A built volume, with what tests need to damage it.
    pub(crate) struct Built {
        bytes: Vec<u8>,
        cluster: usize,
        record: usize,
        index_block: usize,
        mft_runs: Runs,
        index_runs: BTreeMap<u64, Runs>,
        index_blocks: BTreeMap<u64, usize>,
    }

    impl Image {
        pub(crate) fn new() -> Self {
            Self::with(512, 4096, 4096, 64, 1)
        }

        fn with(
            sector: usize,
            cluster: usize,
            index_block: usize,
            mft_records: u64,
            mft_fragments: usize,
        ) -> Self {
            let record = 1024;
            let mft_bytes = (mft_records as usize * record).next_multiple_of(cluster);
            let mut image = Self {
                sector,
                cluster,
                record,
                index_block,
                root_capacity: 480,
                mft_records: (mft_bytes / record) as u64,
                mft_runs: Vec::new(),
                fragment_indexes: false,
                list_index: None,
                version: (3, 1),
                dirty: false,
                build_upcase_short: false,
                data: Vec::new(),
                next_lcn: (8192 / cluster).max(1) as u64,
                next_record: FIRST_USER_RECORD,
                records: BTreeMap::new(),
                dirs: BTreeMap::new(),
            };
            // Split the MFT into `mft_fragments` runs with gaps between.
            let clusters = (mft_bytes / cluster) as u64;
            let fragments = mft_fragments as u64;
            for index in 0..fragments {
                let len = clusters / fragments + u64::from(index < clusters % fragments);
                let lcn = image.next_lcn;
                image.next_lcn += len + 1;
                image.mft_runs.push((Some(lcn), len));
            }
            image.records.insert(
                ROOT_RECORD,
                RecordSpec {
                    seq: 5,
                    flags: RECORD_IN_USE | RECORD_IS_DIRECTORY,
                    attrs: Vec::new(),
                    base: 0,
                },
            );
            image.dirs.insert(ROOT_RECORD, Vec::new());
            let root = image.reference(ROOT_RECORD);
            for (name, number, seq) in [("$MFT", 0, 1), ("$Volume", 3, 3), ("$UpCase", 10, 10)] {
                image.add_child(ROOT_RECORD, number | seq << 48, utf16(name), 3, 0, false);
            }
            image.add_child(ROOT_RECORD, root, utf16("."), 3, 0, true);
            image
        }

        fn reference(&self, number: u64) -> u64 {
            number | u64::from(self.records[&number].seq) << 48
        }

        fn ensure(&mut self, end: usize) {
            if self.data.len() < end {
                self.data.resize(end, 0);
            }
        }

        fn write(&mut self, offset: usize, bytes: &[u8]) {
            self.ensure(offset + bytes.len());
            self.data[offset..offset + bytes.len()].copy_from_slice(bytes);
        }

        /// Allocate `count` clusters: in one run, or one cluster at a time
        /// in reverse order with gaps, so the runs step backwards.
        fn alloc(&mut self, count: u64, fragmented: bool) -> Runs {
            let base = self.next_lcn;
            if !fragmented {
                self.next_lcn += count;
                return vec![(Some(base), count)];
            }
            self.next_lcn += 2 * count;
            (0..count)
                .map(|index| (Some(base + 2 * (count - index) - 1), 1))
                .collect()
        }

        fn write_stream(&mut self, runs: &[(Option<u64>, u64)], offset: usize, bytes: &[u8]) {
            let mut done = 0;
            for range in stream_ranges(runs, self.cluster, offset, bytes.len()) {
                let len = range.len();
                self.write(range.start, &bytes[done..done + len]);
                done += len;
            }
        }

        /// Store `data` compressed the way Windows does: in units of 16
        /// clusters, each one all holes when it is all zeros, stored whole
        /// when LZNT1 does not save a cluster, or else its chunks followed
        /// by holes. `fragmented` puts each compressed cluster in its own
        /// run.
        fn store_compressed(&mut self, data: &[u8], fragmented: bool) -> Stream {
            let unit = 16 * self.cluster;
            let mut runs: Runs = Vec::new();
            for part in data.chunks(unit) {
                if part.iter().all(|&byte| byte == 0) {
                    runs.push((None, 16));
                    continue;
                }
                let packed: Vec<u8> = part.chunks(LZNT1_CHUNK).flat_map(lznt1_chunk).collect();
                let clusters = packed.len().div_ceil(self.cluster) as u64;
                if clusters >= 16 {
                    let stored = self.alloc(16, false);
                    self.write_stream(&stored, 0, part);
                    runs.extend(stored);
                } else {
                    runs.extend(self.place(&packed, fragmented));
                    runs.push((None, 16 - clusters));
                }
            }
            if runs.is_empty() {
                runs.push((None, 16));
            }
            let mut stream = Stream::new(runs, data.len() as u64);
            stream.compression_unit = 4;
            stream
        }

        /// Store `bytes` in newly allocated clusters and return the runs.
        fn place(&mut self, bytes: &[u8], fragmented: bool) -> Runs {
            let clusters = bytes.len().div_ceil(self.cluster) as u64;
            let runs = self.alloc(clusters, fragmented);
            self.write_stream(&runs, 0, bytes);
            runs
        }

        /// Add a compressed file whose first unit holds `packed` (hand-made
        /// chunks) and holes, `size` bytes long.
        fn add_packed(&mut self, name: &str, packed: &[u8], size: u64) -> u64 {
            let mut runs = self.place(packed, false);
            let used: u64 = runs.iter().map(|run| run.1).sum();
            runs.push((None, 16 - used));
            let mut stream = Stream::new(runs, size);
            stream.compression_unit = 4;
            self.add_stream(ROOT, name, stream, ATTR_LZNT1)
        }

        /// Store `data` in newly allocated clusters.
        fn store(&mut self, data: &[u8], fragmented: bool) -> Stream {
            let clusters = data.len().div_ceil(self.cluster).max(1) as u64;
            let runs = self.alloc(clusters, fragmented);
            self.write_stream(&runs, 0, data);
            Stream::new(runs, data.len() as u64)
        }

        fn alloc_record(&mut self, spec: RecordSpec) -> u64 {
            let number = self.next_record;
            assert!(number < self.mft_records, "the MFT is full");
            self.next_record += 1;
            self.records.insert(number, spec);
            number
        }

        fn add_child(
            &mut self,
            dir: u64,
            reference: u64,
            name: Vec<u16>,
            namespace: u8,
            size: u64,
            is_dir: bool,
        ) {
            self.dirs.get_mut(&dir).unwrap().push(Child {
                reference,
                name,
                namespace,
                size,
                dir: is_dir,
            });
        }

        fn standard_attrs(&self, parent: u64, name: &str, size: u64, dir: bool) -> Vec<AttrSpec> {
            vec![
                AttrSpec::resident(0x10, vec![0; 48]),
                AttrSpec::resident(
                    AT_FILE_NAME,
                    file_name_key(self.reference(parent), &utf16(name), 3, size, dir),
                ),
            ]
        }

        /// Add a file whose unnamed `$DATA` is `data`, listed under `name`.
        fn add_file_attr(&mut self, parent: u64, name: &str, data: AttrSpec, size: u64) -> u64 {
            let mut attrs = self.standard_attrs(parent, name, size, false);
            attrs.push(data);
            let number = self.alloc_record(RecordSpec {
                seq: 1,
                flags: RECORD_IN_USE,
                attrs,
                base: 0,
            });
            let reference = self.reference(number);
            self.add_child(parent, reference, utf16(name), 3, size, false);
            number
        }

        /// Add a file, resident when small.
        pub(crate) fn add_file(&mut self, parent: u64, name: &str, data: &[u8]) -> u64 {
            if data.len() < 256 {
                let attr = AttrSpec::resident(AT_DATA, data.to_vec());
                self.add_file_attr(parent, name, attr, data.len() as u64)
            } else {
                self.add_file_stored(parent, name, data, false)
            }
        }

        /// Add a file stored in clusters.
        fn add_file_stored(
            &mut self,
            parent: u64,
            name: &str,
            data: &[u8],
            fragmented: bool,
        ) -> u64 {
            let stream = self.store(data, fragmented);
            self.add_stream(parent, name, stream, 0)
        }

        fn add_stream(&mut self, parent: u64, name: &str, stream: Stream, flags: u16) -> u64 {
            let size = stream.size;
            let attr = AttrSpec {
                kind: AT_DATA,
                name: Vec::new(),
                flags,
                body: Body::NonResident(stream),
            };
            self.add_file_attr(parent, name, attr, size)
        }

        /// Split `attr` (a non-resident stream) into pieces of at most
        /// `per_piece` runs and put them in new extension records of base
        /// record `number`, or the first one in the base record itself when
        /// `first_here`. Then give the base record an attribute list naming
        /// every attribute it has, resident when `list_resident`.
        fn spread(
            &mut self,
            number: u64,
            attr: AttrSpec,
            per_piece: usize,
            first_here: bool,
            list_resident: bool,
            moved: Vec<AttrSpec>,
        ) {
            let Body::NonResident(stream) = &attr.body else {
                panic!("only stored streams are split");
            };
            let base = self.reference(number);
            let mut pieces = Vec::new();
            let mut vcn = 0u64;
            for (index, runs) in stream.runs.chunks(per_piece).enumerate() {
                let clusters: u64 = runs.iter().map(|run| run.1).sum();
                let mut part = Stream::new(runs.to_vec(), 0);
                part.lowest_vcn = vcn;
                part.allocated = Some(0);
                part.compression_unit = stream.compression_unit;
                if index == 0 {
                    part.size = stream.size;
                    part.initialized = stream.initialized;
                    part.allocated = Some(
                        stream.runs.iter().map(|run| run.1).sum::<u64>() * self.cluster as u64,
                    );
                }
                pieces.push((
                    vcn,
                    AttrSpec {
                        body: Body::NonResident(part),
                        ..attr.clone()
                    },
                ));
                vcn += clusters;
            }
            // (record reference, kind, name, start VCN) of every attribute.
            let mut entries: Vec<(u64, u32, Vec<u16>, u64)> = self.records[&number]
                .attrs
                .iter()
                .map(|existing| (base, existing.kind, existing.name.clone(), 0))
                .collect();
            if !moved.is_empty() {
                let extension = self.alloc_record(RecordSpec {
                    seq: 1,
                    flags: RECORD_IN_USE,
                    attrs: moved.clone(),
                    base,
                });
                let holder = self.reference(extension);
                for attr in &moved {
                    entries.push((holder, attr.kind, attr.name.clone(), 0));
                }
            }
            for (index, (start, part)) in pieces.into_iter().enumerate() {
                let holder = if index == 0 && first_here {
                    self.records
                        .get_mut(&number)
                        .unwrap()
                        .attrs
                        .push(part.clone());
                    base
                } else {
                    let extension = self.alloc_record(RecordSpec {
                        seq: 1,
                        flags: RECORD_IN_USE,
                        attrs: vec![part.clone()],
                        base,
                    });
                    self.reference(extension)
                };
                entries.push((holder, part.kind, part.name.clone(), start));
            }
            entries.sort_by(|a, b| (a.1, &a.2, a.3).cmp(&(b.1, &b.2, b.3)));
            let mut list = Vec::new();
            for (holder, kind, name, start) in entries {
                let len = round8(LIST_ENTRY_HEADER_LEN + 2 * name.len());
                let mut entry = vec![0u8; len];
                put_u32(&mut entry, LIST_TYPE, kind);
                put_u16(&mut entry, LIST_LENGTH, len as u16);
                entry[LIST_NAME_UNITS] = name.len() as u8;
                entry[LIST_NAME_OFFSET] = LIST_ENTRY_HEADER_LEN as u8;
                put_u64(&mut entry, LIST_START_VCN, start);
                put_u64(&mut entry, LIST_REFERENCE, holder);
                for (index, unit) in name.iter().enumerate() {
                    put_u16(&mut entry, LIST_ENTRY_HEADER_LEN + 2 * index, *unit);
                }
                list.extend(entry);
            }
            let list_attr = if list_resident {
                AttrSpec::resident(AT_ATTRIBUTE_LIST, list)
            } else {
                let stream = self.store(&list, false);
                AttrSpec {
                    kind: AT_ATTRIBUTE_LIST,
                    name: Vec::new(),
                    flags: 0,
                    body: Body::NonResident(stream),
                }
            };
            let attrs = &mut self.records.get_mut(&number).unwrap().attrs;
            attrs.insert(1, list_attr);
        }

        /// Add a file stored in `data.len() / cluster` scattered clusters
        /// whose run list is split over extension records through an
        /// attribute list.
        fn add_listed_file(
            &mut self,
            parent: u64,
            name: &str,
            data: &[u8],
            per_piece: usize,
            first_here: bool,
            list_resident: bool,
        ) -> u64 {
            let stream = self.store(data, true);
            self.add_listed_stream(
                parent,
                name,
                stream,
                0,
                per_piece,
                first_here,
                list_resident,
            )
        }

        /// Add a file whose `$DATA` is `stream`, split over records as
        /// [`spread`](Self::spread) does.
        #[allow(clippy::too_many_arguments)]
        fn add_listed_stream(
            &mut self,
            parent: u64,
            name: &str,
            stream: Stream,
            flags: u16,
            per_piece: usize,
            first_here: bool,
            list_resident: bool,
        ) -> u64 {
            let size = stream.size;
            let number =
                self.add_file_attr(parent, name, AttrSpec::resident(0x40, vec![0; 16]), size);
            let spec = self.records.get_mut(&number).unwrap();
            spec.attrs.retain(|attr| attr.kind != 0x40);
            let attr = AttrSpec {
                kind: AT_DATA,
                name: Vec::new(),
                flags,
                body: Body::NonResident(stream),
            };
            self.spread(
                number,
                attr,
                per_piece,
                first_here,
                list_resident,
                Vec::new(),
            );
            number
        }

        pub(crate) fn add_dir(&mut self, parent: u64, name: &str) -> u64 {
            let attrs = self.standard_attrs(parent, name, 0, true);
            let number = self.alloc_record(RecordSpec {
                seq: 1,
                flags: RECORD_IN_USE | RECORD_IS_DIRECTORY,
                attrs,
                base: 0,
            });
            self.dirs.insert(number, Vec::new());
            let reference = self.reference(number);
            self.add_child(parent, reference, utf16(name), 3, 0, true);
            number
        }

        /// Add a file (or, when `dir`, a folder) with a reparse point
        /// holding `value` and no data.
        fn add_reparse(&mut self, parent: u64, name: &str, value: Vec<u8>, dir: bool) -> u64 {
            let number = if dir {
                self.add_dir(parent, name)
            } else {
                self.add_file(parent, name, b"")
            };
            let spec = self.records.get_mut(&number).unwrap();
            spec.attrs.retain(|attr| attr.kind != AT_DATA);
            spec.attrs.push(AttrSpec::resident(AT_REPARSE_POINT, value));
            if !dir {
                // What the index lists, as Windows lists a cloud file's size.
                self.dirs.get_mut(&parent).unwrap().last_mut().unwrap().size = 10;
            }
            number
        }

        /// Give the file `number` in `dir` a DOS (8.3) name too.
        fn add_dos_name(&mut self, dir: u64, number: u64, name: &str) {
            let reference = self.reference(number);
            let children = self.dirs.get_mut(&dir).unwrap();
            let child = children
                .iter_mut()
                .find(|child| child.reference == reference)
                .unwrap();
            child.namespace = 1;
            let (size, is_dir) = (child.size, child.dir);
            self.add_child(dir, reference, utf16(name), NAMESPACE_DOS, size, is_dir);
        }

        fn system_record(&mut self, number: u64, name: &str, attr: AttrSpec) {
            let mut attrs = vec![AttrSpec::resident(0x10, vec![0; 48])];
            attrs.push(AttrSpec::resident(
                AT_FILE_NAME,
                file_name_key(ROOT_RECORD | 5 << 48, &utf16(name), 3, 0, false),
            ));
            attrs.push(attr);
            self.records.insert(
                number,
                RecordSpec {
                    seq: number.max(1) as u16,
                    flags: RECORD_IN_USE,
                    attrs,
                    base: 0,
                },
            );
        }

        fn vcn_shift(&self) -> u32 {
            if self.index_block >= self.cluster {
                self.cluster.trailing_zeros()
            } else {
                BLOCK_SHIFT
            }
        }

        /// Lay out each directory's index and add its index attributes.
        fn build_indexes(&mut self) -> BTreeMap<u64, (Runs, usize)> {
            let mut index_runs = BTreeMap::new();
            let dirs: Vec<u64> = self.dirs.keys().copied().collect();
            let block = self.index_block;
            let shift = self.vcn_shift();
            for dir in dirs {
                let parent = self.reference(dir);
                let mut items: Vec<(Vec<u16>, Item)> = self.dirs[&dir]
                    .iter()
                    .map(|child| {
                        let upper: Vec<u16> =
                            child.name.iter().map(|&unit| upcase_of(unit)).collect();
                        let key = file_name_key(
                            parent,
                            &child.name,
                            child.namespace,
                            child.size,
                            child.dir,
                        );
                        (
                            upper,
                            Item {
                                key,
                                reference: child.reference,
                                child: None,
                            },
                        )
                    })
                    .collect();
                items.sort_by(|a, b| a.0.cmp(&b.0));
                let items = items.into_iter().map(|(_, item)| item).collect();
                let tree = build_tree(
                    items,
                    self.root_capacity,
                    block - index_entries_start(block),
                    |index| (index * block as u64) >> shift,
                );
                let large = !tree.blocks.is_empty();
                let mut root = vec![0u8; 32];
                put_u32(&mut root, 0, AT_FILE_NAME);
                put_u32(&mut root, 4, COLLATION_FILE_NAME);
                put_u32(&mut root, 8, block as u32);
                put_u32(&mut root, 16, 16);
                put_u32(&mut root, 20, (16 + tree.root.len()) as u32);
                put_u32(&mut root, 24, (16 + tree.root.len()) as u32);
                root[28] = u8::from(large);
                root.extend(&tree.root);
                let mut attrs = vec![AttrSpec {
                    kind: AT_INDEX_ROOT,
                    name: I30.to_vec(),
                    flags: 0,
                    body: Body::Resident(root),
                }];
                if large {
                    let count = tree.blocks.len();
                    let bytes = count * block;
                    let runs =
                        self.alloc(bytes.div_ceil(self.cluster) as u64, self.fragment_indexes);
                    for (index, (entries, children)) in tree.blocks.iter().enumerate() {
                        let vcn = (index as u64 * block as u64) >> shift;
                        let encoded = encode_index_block(entries, *children, vcn, block);
                        self.write_stream(&runs, index * block, &encoded);
                    }
                    let mut bitmap = vec![0u8; round8(count.div_ceil(8))];
                    for index in 0..count {
                        bitmap[index / 8] |= 1 << (index % 8);
                    }
                    let allocation = AttrSpec {
                        kind: AT_INDEX_ALLOCATION,
                        name: I30.to_vec(),
                        flags: 0,
                        body: Body::NonResident(Stream::new(runs.clone(), bytes as u64)),
                    };
                    let bitmap = AttrSpec {
                        kind: AT_BITMAP,
                        name: I30.to_vec(),
                        flags: 0,
                        body: Body::Resident(bitmap),
                    };
                    index_runs.insert(dir, (runs, count));
                    if self.list_index == Some(dir) {
                        self.records.get_mut(&dir).unwrap().attrs.extend(attrs);
                        self.spread(dir, allocation, 2, false, true, vec![bitmap]);
                        continue;
                    }
                    attrs.push(allocation);
                    attrs.push(bitmap);
                }
                self.records.get_mut(&dir).unwrap().attrs.extend(attrs);
            }
            index_runs
        }

        pub(crate) fn build(mut self) -> Built {
            let mft_runs = self.mft_runs.clone();
            let mut mft = Stream::new(mft_runs.clone(), self.mft_records * self.record as u64);
            mft.allocated = None;
            self.system_record(
                MFT_RECORD,
                "$MFT",
                AttrSpec {
                    kind: AT_DATA,
                    name: Vec::new(),
                    flags: 0,
                    body: Body::NonResident(mft),
                },
            );
            let mut info = vec![0u8; 12];
            info[8] = self.version.0;
            info[9] = self.version.1;
            put_u16(&mut info, 10, u16::from(self.dirty));
            self.system_record(
                VOLUME_RECORD,
                "$Volume",
                AttrSpec::resident(AT_VOLUME_INFORMATION, info),
            );
            let mut table = upcase_table();
            if self.build_upcase_short {
                table.truncate(table.len() / 2);
            }
            let upcase = self.store(&table, false);
            self.system_record(
                UPCASE_RECORD,
                "$UpCase",
                AttrSpec {
                    kind: AT_DATA,
                    name: Vec::new(),
                    flags: 0,
                    body: Body::NonResident(upcase),
                },
            );
            let root_name = file_name_key(self.reference(ROOT_RECORD), &utf16("."), 3, 0, true);
            let root = self.records.get_mut(&ROOT_RECORD).unwrap();
            if root.attrs.is_empty() {
                root.attrs.push(AttrSpec::resident(0x10, vec![0; 48]));
                root.attrs.push(AttrSpec::resident(AT_FILE_NAME, root_name));
            }
            let index_runs = self.build_indexes();
            let mirror = self.alloc(1, false)[0].0.unwrap();

            let records: Vec<(u64, Vec<u8>)> = self
                .records
                .iter()
                .map(|(&number, spec)| {
                    (
                        number,
                        encode_record(spec, number, self.record, self.cluster),
                    )
                })
                .collect();
            for (number, bytes) in records {
                let runs = self.mft_runs.clone();
                self.write_stream(&runs, number as usize * self.record, &bytes);
            }

            // One spare cluster at the end holds the backup boot sector.
            let total = (self.next_lcn as usize + 1) * self.cluster;
            self.ensure(total);
            let mut boot = [0u8; BLOCK_SIZE];
            boot[0..3].copy_from_slice(&[0xEB, 0x52, 0x90]);
            boot[3..11].copy_from_slice(b"NTFS    ");
            put_u16(&mut boot, 11, self.sector as u16);
            let per_cluster = self.cluster / self.sector;
            boot[13] = if per_cluster <= 0x80 {
                per_cluster as u8
            } else {
                (256 - per_cluster.trailing_zeros()) as u8
            };
            boot[21] = 0xF8;
            put_u64(&mut boot, 40, (total / self.sector - 1) as u64);
            put_u64(&mut boot, 48, mft_runs[0].0.unwrap());
            put_u64(&mut boot, 56, mirror);
            let scaled = |size: usize| {
                if size >= self.cluster {
                    (size / self.cluster) as u8
                } else {
                    (-(size.trailing_zeros() as i8)) as u8
                }
            };
            boot[64] = scaled(self.record);
            boot[68] = scaled(self.index_block);
            put_u64(&mut boot, 72, 0x1234_5678_9ABC_DEF0);
            boot[510] = 0x55;
            boot[511] = 0xAA;
            self.write(0, &boot);
            self.write(total - self.sector, &boot);
            Built {
                bytes: self.data,
                cluster: self.cluster,
                record: self.record,
                index_block: self.index_block,
                mft_runs,
                index_blocks: index_runs.iter().map(|(&dir, run)| (dir, run.1)).collect(),
                index_runs: index_runs
                    .into_iter()
                    .map(|(dir, run)| (dir, run.0))
                    .collect(),
            }
        }

        fn mount(self) -> NtfsFileSystem<Disk> {
            self.build().mount()
        }

        fn mount_err(self) -> FsError {
            self.build().mount_err()
        }
    }

    impl Built {
        /// The whole volume, to place on a disk image.
        pub(crate) fn into_bytes(self) -> Vec<u8> {
            self.bytes
        }

        fn read_stream(&self, runs: &[(Option<u64>, u64)], offset: usize, len: usize) -> Vec<u8> {
            stream_ranges(runs, self.cluster, offset, len)
                .into_iter()
                .flat_map(|range| self.bytes[range].to_vec())
                .collect()
        }

        fn write_stream(&mut self, runs: &[(Option<u64>, u64)], offset: usize, bytes: &[u8]) {
            let mut done = 0;
            for range in stream_ranges(runs, self.cluster, offset, bytes.len()) {
                let len = range.len();
                self.bytes[range].copy_from_slice(&bytes[done..done + len]);
                done += len;
            }
        }

        /// Raw bytes of MFT record `number`, still sealed.
        fn record(&mut self, number: u64) -> Vec<u8> {
            let runs = self.mft_runs.clone();
            self.read_stream(&runs, number as usize * self.record, self.record)
        }

        fn put_record(&mut self, number: u64, bytes: &[u8]) {
            let runs = self.mft_runs.clone();
            self.write_stream(&runs, number as usize * self.record, bytes);
        }

        /// Edit record `number` with its update sequence removed, then seal
        /// it again.
        fn edit_record(&mut self, number: u64, edit: impl FnOnce(&mut [u8])) {
            let mut bytes = self.record(number);
            apply_fixups(&mut bytes, b"FILE", FILE_HEADER_LEN).unwrap();
            edit(&mut bytes);
            seal(&mut bytes);
            self.put_record(number, &bytes);
        }

        /// Edit a resident attribute's value in record `number`.
        fn edit_value(&mut self, number: u64, kind: u32, edit: impl FnOnce(&mut [u8])) {
            self.edit_record(number, |raw| {
                let range = attr_range(raw, kind);
                let attr = &mut raw[range];
                assert_eq!(attr[8], 0, "the attribute is not resident");
                let offset = usize::from(le_u16(attr, 20));
                let len = le_u32(attr, 16) as usize;
                edit(&mut attr[offset..offset + len]);
            });
        }

        /// Edit index block `block` of directory `dir`, then seal it again.
        fn edit_index(&mut self, dir: u64, block: usize, edit: impl FnOnce(&mut [u8])) {
            let runs = self.index_runs[&dir].clone();
            let size = self.index_block;
            let mut bytes = self.read_stream(&runs, block * size, size);
            apply_fixups(&mut bytes, b"INDX", INDX_HEADER_LEN).unwrap();
            edit(&mut bytes);
            seal(&mut bytes);
            self.write_stream(&runs, block * size, &bytes);
        }

        fn boot(&mut self) -> &mut [u8] {
            &mut self.bytes[..BLOCK_SIZE]
        }

        fn mount(self) -> NtfsFileSystem<Disk> {
            NtfsFileSystem::mount(Disk::new(self.bytes)).unwrap()
        }

        fn mount_err(self) -> FsError {
            match NtfsFileSystem::mount(Disk::new(self.bytes)) {
                Ok(_) => panic!("mount should fail"),
                Err(error) => error,
            }
        }
    }

    /// The byte range of the first attribute of `kind` in an unsealed
    /// record.
    fn attr_range(raw: &[u8], kind: u32) -> Range<usize> {
        let mut pos = usize::from(le_u16(raw, 20));
        loop {
            let this = le_u32(raw, pos);
            assert_ne!(this, AT_END, "no attribute of kind {kind:#x}");
            let len = le_u32(raw, pos + 4) as usize;
            if this == kind {
                return pos..pos + len;
            }
            pos += len;
        }
    }

    /// Compress one chunk (at most 4 KiB) with LZNT1, greedily, looking
    /// back at most `reach` bytes. Returns the chunk with its header,
    /// stored as is when compressing does not make it smaller.
    fn lznt1_chunk_with(data: &[u8], reach: usize) -> Vec<u8> {
        assert!(!data.is_empty() && data.len() <= LZNT1_CHUNK);
        let mut out = vec![0, 0];
        let mut pos = 0;
        while pos < data.len() {
            let tag = out.len();
            out.push(0);
            for bit in 0..8 {
                if pos == data.len() {
                    break;
                }
                let mut length_bits = 12;
                let mut p = pos.saturating_sub(1);
                while p >= 0x10 {
                    length_bits -= 1;
                    p >>= 1;
                }
                let max_len = (1 << length_bits) + 2;
                let max_distance = (1 << (16 - length_bits)).min(pos).min(reach);
                let mut best = (0, 0);
                for distance in 1..=max_distance {
                    let mut len = 0;
                    while len < max_len
                        && pos + len < data.len()
                        && data[pos + len] == data[pos + len - distance]
                    {
                        len += 1;
                    }
                    if len > best.0 {
                        best = (len, distance);
                    }
                }
                if best.0 >= 3 {
                    let token = ((best.1 - 1) << length_bits) | (best.0 - 3);
                    out.extend((token as u16).to_le_bytes());
                    out[tag] |= 1 << bit;
                    pos += best.0;
                } else {
                    out.push(data[pos]);
                    pos += 1;
                }
            }
        }
        if out.len() - 2 >= data.len() {
            let mut stored = (((data.len() - 1) as u16) | 0x3000).to_le_bytes().to_vec();
            stored.extend(data);
            return stored;
        }
        let header = ((out.len() - 3) as u16) | 0xB000;
        out[..2].copy_from_slice(&header.to_le_bytes());
        out
    }

    fn lznt1_chunk(data: &[u8]) -> Vec<u8> {
        lznt1_chunk_with(data, 1100)
    }

    /// Text that compresses well but not to nothing.
    fn text(len: usize) -> Vec<u8> {
        let mut out = Vec::new();
        let mut line = 0;
        while out.len() < len {
            out.extend(
                std::format!("{line:05} StarstruckOS reads compressed NTFS files\n").bytes(),
            );
            line += 1;
        }
        out.truncate(len);
        out
    }

    fn pattern(len: usize, seed: u8) -> Vec<u8> {
        (0..len)
            .map(|i| (i as u8).wrapping_mul(31).wrapping_add(seed) ^ (i >> 9) as u8)
            .collect()
    }

    fn list<D: BlockDevice>(fs: &mut NtfsFileSystem<D>, path: &[u8]) -> Vec<(String, Node)> {
        try_list(fs, path).unwrap()
    }

    fn try_list<D: BlockDevice>(
        fs: &mut NtfsFileSystem<D>,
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

    fn names<D: BlockDevice>(fs: &mut NtfsFileSystem<D>, path: &[u8]) -> Vec<String> {
        let mut names: Vec<String> = list(fs, path).into_iter().map(|(name, _)| name).collect();
        names.sort();
        names
    }

    fn read_all<D: BlockDevice>(fs: &mut NtfsFileSystem<D>, path: &[u8]) -> Vec<u8> {
        try_read_all(fs, path).unwrap()
    }

    fn try_read_all<D: BlockDevice>(
        fs: &mut NtfsFileSystem<D>,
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

    fn read_err<D: BlockDevice>(fs: &mut NtfsFileSystem<D>, path: &[u8]) -> Option<FsError> {
        try_read_all(fs, path).err()
    }

    /// The image most tests start from: a resident file, a stored one, a
    /// fragmented one, an empty one, a subdirectory, and names with
    /// non-ASCII letters.
    fn sample() -> Image {
        let mut image = Image::new();
        image.add_file(ROOT, "hello.txt", b"Hello from NTFS\n");
        image.add_file(ROOT, "big.bin", &pattern(3 * 4096 + 123, 1));
        image.add_file_stored(ROOT, "fragmented.bin", &pattern(5 * 4096 - 7, 2), true);
        image.add_file(ROOT, "empty", b"");
        let docs = image.add_dir(ROOT, "Docs");
        image.add_file(docs, "readme.TXT", b"read me");
        image.add_file(docs, "Привет.txt", b"privet");
        image.add_file(docs, "բարեւ.txt", b"barev");
        image
    }

    #[test]
    fn mounts_lists_and_reads_files() {
        let mut fs = sample().mount();
        assert!(!fs.is_dirty());
        assert_eq!(fs.version(), (3, 1));
        assert_eq!(
            names(&mut fs, b"/"),
            ["Docs", "big.bin", "empty", "fragmented.bin", "hello.txt"]
        );
        assert_eq!(read_all(&mut fs, b"/hello.txt"), b"Hello from NTFS\n");
        assert_eq!(read_all(&mut fs, b"/big.bin"), pattern(3 * 4096 + 123, 1));
        assert_eq!(
            read_all(&mut fs, b"/fragmented.bin"),
            pattern(5 * 4096 - 7, 2)
        );
        assert_eq!(read_all(&mut fs, b"/empty"), b"");
        let root = list(&mut fs, b"/");
        let big = root.iter().find(|(name, _)| name == "big.bin").unwrap().1;
        assert_eq!((big.kind, big.size), (NodeKind::File, 3 * 4096 + 123));
        let docs = root.iter().find(|(name, _)| name == "Docs").unwrap().1;
        assert_eq!((docs.kind, docs.size), (NodeKind::Directory, 0));
        assert_eq!(
            names(&mut fs, b"/Docs"),
            ["readme.TXT", "Привет.txt", "բարեւ.txt"]
        );

        let file = fs.lookup(b"/big.bin").unwrap();
        assert_eq!(file, big);
        let mut buf = [0u8; 10];
        assert_eq!(fs.read(&file, 3 * 4096 + 120, &mut buf), Ok(3));
        assert_eq!(buf[..3], pattern(3 * 4096 + 123, 1)[3 * 4096 + 120..]);
        assert_eq!(fs.read(&file, 3 * 4096 + 123, &mut buf), Ok(0));
        assert_eq!(fs.read(&file, u64::MAX, &mut buf), Ok(0));
        assert_eq!(fs.read(&docs, 0, &mut buf), Err(FsError::NotAFile));
        let mut cursor = DirCursor::default();
        assert_eq!(fs.read_dir(&file, &mut cursor), Err(FsError::NotADirectory));
        assert_eq!(fs.lookup(b"/hello.txt/x"), Err(FsError::NotADirectory));
        assert_eq!(fs.lookup(b"/missing"), Err(FsError::NotFound));
        assert_eq!(fs.lookup(b"/Docs/../hello.txt"), Err(FsError::InvalidPath));
        assert_eq!(fs.lookup(b"/./Docs//readme.TXT").unwrap().size, 7);
    }

    #[test]
    fn hides_metadata_files_and_dos_names() {
        let mut image = Image::new();
        let file = image.add_file(ROOT, "Long File Name.txt", b"long");
        image.add_dos_name(ROOT, file, "LONGFI~1.TXT");
        let mut fs = image.mount();
        assert_eq!(names(&mut fs, b"/"), ["Long File Name.txt"]);
        for hidden in ["$MFT", "$UpCase", "$Volume", "$mft"] {
            assert_eq!(fs.lookup(hidden.as_bytes()), Err(FsError::NotFound));
        }
        // Windows also finds a file by its short name.
        assert_eq!(read_all(&mut fs, b"/longfi~1.txt"), b"long");
    }

    #[test]
    fn lookup_ignores_case_through_the_upcase_table() {
        let mut fs = sample().mount();
        assert_eq!(read_all(&mut fs, b"/HELLO.TXT"), b"Hello from NTFS\n");
        assert_eq!(read_all(&mut fs, b"/docs/README.txt"), b"read me");
        assert_eq!(read_all(&mut fs, "/DOCS/ПРИВЕТ.TXT".as_bytes()), b"privet");
        // Armenian is past the part of the table kept in memory.
        assert_eq!(read_all(&mut fs, "/Docs/ԲԱՐԵՒ.txt".as_bytes()), b"barev");
        assert!(fs.name_matches("Привет".as_bytes(), "пРИВЕТ".as_bytes()));
        assert!(!fs.name_matches(b"abc", b"abd"));
        assert_eq!(
            fs.lookup("/Docs/Привет.tx".as_bytes()),
            Err(FsError::NotFound)
        );
        assert_eq!(fs.lookup(b"/Docs/\xFF"), Err(FsError::NotFound));
    }

    /// A directory with `count` files, in index blocks of `block` bytes
    /// and a small index root, so the B-tree is several levels deep.
    fn wide(sector: usize, cluster: usize, block: usize, count: usize) -> Image {
        let mut image = Image::with(sector, cluster, block, count as u64 + 32, 1);
        image.root_capacity = 200;
        let dir = image.add_dir(ROOT, "many");
        for index in 0..count {
            image.add_file(dir, &std::format!("file{index:04}.txt"), &[index as u8; 3]);
        }
        image
    }

    #[test]
    fn finds_every_name_in_a_deep_index() {
        let built = wide(512, 4096, 512, 600).build();
        assert!(built.index_runs[&16].len() == 1);
        let mut fs = built.mount();
        let listed = list(&mut fs, b"/many");
        assert_eq!(listed.len(), 600);
        let mut sorted: Vec<&String> = listed.iter().map(|(name, _)| name).collect();
        sorted.sort();
        sorted.dedup();
        assert_eq!(sorted.len(), 600);
        for index in 0..600 {
            let path = std::format!("/MANY/File{index:04}.TXT");
            assert_eq!(read_all(&mut fs, path.as_bytes()), [index as u8; 3]);
        }
        for missing in [
            "a",
            "file",
            "file0000.tx",
            "file0300.txu",
            "file0599.txt0",
            "zzz",
        ] {
            let path = std::format!("/many/{missing}");
            assert_eq!(
                fs.lookup(path.as_bytes()),
                Err(FsError::NotFound),
                "{missing}"
            );
        }
    }

    #[test]
    fn listing_resumes_from_a_cursor() {
        let mut fs = wide(512, 4096, 512, 60).mount();
        let dir = fs.lookup(b"/many").unwrap();
        let mut cursor = DirCursor::default();
        let mut first = Vec::new();
        for _ in 0..25 {
            first.push(fs.read_dir(&dir, &mut cursor).unwrap().unwrap());
        }
        let saved = cursor;
        let mut rest = Vec::new();
        while let Some(entry) = fs.read_dir(&dir, &mut cursor).unwrap() {
            rest.push(entry);
        }
        assert_eq!(first.len() + rest.len(), 60);
        let mut again = saved;
        // Reading another directory in between must not disturb it.
        assert_eq!(names(&mut fs, b"/"), ["many"]);
        for entry in &rest {
            assert_eq!(fs.read_dir(&dir, &mut again).unwrap().as_ref(), Some(entry));
        }
        assert_eq!(fs.read_dir(&dir, &mut again), Ok(None));
        assert_eq!(fs.read_dir(&dir, &mut again), Ok(None));
    }

    #[test]
    fn reads_other_sector_cluster_and_index_sizes() {
        for (sector, cluster, block) in [
            (512, 512, 4096),
            (512, 512, 1024),
            (4096, 4096, 4096),
            (512, 2048, 1024),
            (512, 65536, 4096),
            (4096, 1 << 21, 4096),
        ] {
            let mut image = wide(sector, cluster, block, 120);
            let data = pattern(3 * cluster + 5, 9);
            image.add_file_stored(ROOT, "data.bin", &data, true);
            let mut fs = image.mount();
            assert_eq!(list(&mut fs, b"/many").len(), 120, "{cluster} {block}");
            assert_eq!(read_all(&mut fs, b"/many/FILE0119.txt"), [119; 3]);
            assert_eq!(read_all(&mut fs, b"/data.bin"), data);
        }
    }

    #[test]
    fn reads_holes_and_bytes_past_the_initialized_size_as_zeros() {
        let mut image = Image::new();
        let mut stream = image.store(&pattern(3 * 4096, 3), false);
        let first = stream.runs[0].0.unwrap();
        stream.runs = vec![(Some(first), 1), (None, 2), (Some(first + 2), 1)];
        stream.size = 4 * 4096 - 100;
        stream.initialized = stream.size;
        image.add_stream(ROOT, "sparse.bin", stream, ATTR_SPARSE);
        let mut partial = image.store(&pattern(2 * 4096, 4), false);
        partial.size = 2 * 4096;
        partial.initialized = 5000;
        image.add_stream(ROOT, "partial.bin", partial, 0);
        let mut fs = image.mount();

        let sparse = read_all(&mut fs, b"/sparse.bin");
        let stored = pattern(3 * 4096, 3);
        assert_eq!(sparse[..4096], stored[..4096]);
        assert!(sparse[4096..3 * 4096].iter().all(|&byte| byte == 0));
        assert_eq!(sparse[3 * 4096..], stored[2 * 4096..3 * 4096 - 100]);

        let partial = read_all(&mut fs, b"/partial.bin");
        assert_eq!(partial[..5000], pattern(2 * 4096, 4)[..5000]);
        assert!(partial[5000..].iter().all(|&byte| byte == 0));
    }

    #[test]
    fn reads_a_fragmented_mft_and_index() {
        let mut image = Image::with(512, 4096, 4096, 340, 7);
        image.root_capacity = 200;
        image.fragment_indexes = true;
        let dir = image.add_dir(ROOT, "many");
        for index in 0..300 {
            image.add_file(dir, &std::format!("file{index:04}.txt"), &[index as u8; 3]);
        }
        let built = image.build();
        assert!(built.index_runs[&16].len() > 1);
        assert_eq!(built.mft_runs.len(), 7);
        let mut fs = built.mount();
        assert_eq!(list(&mut fs, b"/many").len(), 300);
        assert_eq!(read_all(&mut fs, b"/many/file0250.txt"), [250; 3]);
    }

    #[test]
    fn reports_a_dirty_volume_and_refuses_other_versions() {
        let mut image = sample();
        image.dirty = true;
        let mut fs = image.mount();
        assert!(fs.is_dirty());
        assert_eq!(read_all(&mut fs, b"/hello.txt"), b"Hello from NTFS\n");
        for version in [(1, 2), (3, 2), (4, 0)] {
            let mut image = sample();
            image.version = version;
            assert_eq!(image.mount_err(), FsError::Unsupported, "{version:?}");
        }
        let mut image = sample();
        image.version = (3, 0);
        assert_eq!(image.mount().version(), (3, 0));
    }

    #[test]
    fn refuses_bad_boot_sectors() {
        let edits: [(fn(&mut [u8]), FsError); 16] = [
            (|boot| boot[3] = b'X', FsError::NotThisFormat),
            (|boot| boot[511] = 0, FsError::Corrupt),
            (|boot| put_u16(boot, 11, 256), FsError::Corrupt),
            (|boot| put_u16(boot, 11, 1000), FsError::Corrupt),
            (|boot| put_u16(boot, 11, 8192), FsError::Corrupt),
            (|boot| put_u16(boot, 14, 1), FsError::Corrupt),
            (|boot| boot[16] = 2, FsError::Corrupt),
            (|boot| put_u32(boot, 32, 9), FsError::Corrupt),
            (|boot| boot[13] = 0, FsError::Corrupt),
            (|boot| boot[13] = 3, FsError::Corrupt),
            // 2^13 sectors of 512 bytes: 4 MiB clusters.
            (|boot| boot[13] = 0xF3, FsError::Unsupported),
            (|boot| put_u64(boot, 40, u64::MAX / 2), FsError::Corrupt),
            (|boot| put_u64(boot, 48, 1 << 40), FsError::Corrupt),
            // 512-byte records and 8 KiB index blocks.
            (|boot| boot[64] = 0xF7, FsError::Unsupported),
            (|boot| boot[68] = 2, FsError::Unsupported),
            (|boot| boot[64] = 0, FsError::Corrupt),
        ];
        for (index, (edit, error)) in edits.into_iter().enumerate() {
            let mut built = sample().build();
            edit(built.boot());
            assert_eq!(built.mount_err(), error, "edit {index}");
        }
        // The MFT location must hold the MFT.
        let mut built = sample().build();
        let lcn = le_u64(built.boot(), 48);
        put_u64(built.boot(), 48, lcn + 1);
        assert_eq!(built.mount_err(), FsError::Corrupt);
    }

    #[test]
    fn refuses_torn_records_and_index_blocks() {
        // A record whose second sector is newer than its first.
        for number in [MFT_RECORD, VOLUME_RECORD, ROOT_RECORD, UPCASE_RECORD] {
            let mut built = sample().build();
            let mut record = built.record(number);
            record[1022] ^= 0xFF;
            built.put_record(number, &record);
            assert_eq!(built.mount_err(), FsError::Corrupt, "record {number}");
        }
        let mut built = sample().build();
        let mut record = built.record(18);
        record[510] ^= 1;
        built.put_record(18, &record);
        let mut fs = built.mount();
        assert_eq!(fs.lookup(b"/fragmented.bin"), Err(FsError::Corrupt));
        assert_eq!(read_all(&mut fs, b"/hello.txt"), b"Hello from NTFS\n");

        let mut built = wide(512, 4096, 4096, 300).build();
        let runs = built.index_runs[&16].clone();
        let offset = stream_ranges(&runs, 4096, 4096 + 1022, 1)[0].start;
        built.bytes[offset] ^= 1;
        let mut fs = built.mount();
        assert_eq!(try_list(&mut fs, b"/many"), Err(FsError::Corrupt));

        // Update sequence arrays that do not fit or do not match the size.
        let edits: [fn(&mut [u8]); 4] = [
            |raw| put_u16(raw, 6, 2),
            |raw| put_u16(raw, 6, 4),
            |raw| put_u16(raw, 4, 0x10),
            |raw| put_u16(raw, 4, 0x1FF),
        ];
        for edit in edits {
            let mut built = sample().build();
            let mut record = built.record(ROOT_RECORD);
            edit(&mut record);
            built.put_record(ROOT_RECORD, &record);
            assert_eq!(built.mount_err(), FsError::Corrupt);
        }
        let mut built = sample().build();
        let mut record = built.record(ROOT_RECORD);
        record[0] = b'B';
        built.put_record(ROOT_RECORD, &record);
        assert_eq!(built.mount_err(), FsError::Corrupt);
    }

    #[test]
    fn refuses_damaged_record_headers_and_attributes() {
        let edits: [fn(&mut [u8]); 10] = [
            // Bytes in use past the record, or not a multiple of 8.
            |raw| put_u32(raw, 24, 2048),
            |raw| put_u32(raw, 24, le_u32(raw, 24) - 4),
            // Allocated size that is not the record size.
            |raw| put_u32(raw, 28, 4096),
            // Attributes that start inside the header.
            |raw| put_u16(raw, 20, 0x20),
            // The wrong record number.
            |raw| put_u32(raw, 44, 99),
            // No end marker: the last attribute runs into the end.
            |raw| {
                let used = le_u32(raw, 24) as usize;
                put_u32(raw, used - 8, AT_DATA);
            },
            // An attribute of length zero, or one that runs past the end.
            |raw| put_u32(raw, attr_range(raw, AT_DATA).start + 4, 0),
            |raw| put_u32(raw, attr_range(raw, AT_DATA).start + 4, 0x400),
            // A resident value past its attribute.
            |raw| {
                let start = attr_range(raw, AT_DATA).start;
                put_u32(raw, start + 16, 0x300);
            },
            // A base record that is an extension of another.
            |raw| put_u64(raw, 32, 20),
        ];
        for (index, edit) in edits.into_iter().enumerate() {
            let mut built = sample().build();
            built.edit_record(16, edit);
            let mut fs = built.mount();
            assert_eq!(
                read_err(&mut fs, b"/hello.txt"),
                Some(FsError::Corrupt),
                "edit {index}"
            );
        }
        // A record that is not in use, or that holds a newer file.
        let mut built = sample().build();
        built.edit_record(16, |raw| put_u16(raw, 22, 0));
        assert_eq!(built.mount().lookup(b"/hello.txt"), Err(FsError::Corrupt));
        let mut built = sample().build();
        built.edit_record(16, |raw| put_u16(raw, 16, 2));
        assert_eq!(built.mount().lookup(b"/hello.txt"), Err(FsError::Corrupt));
        // A directory entry pointing past the MFT.
        let mut built = sample().build();
        built.edit_index(ROOT, 0, |raw| {
            let start = 24 + le_u32(raw, 24) as usize;
            put_u64(raw, start, 1 << 40);
        });
        let mut fs = built.mount();
        assert!(try_list(&mut fs, b"/").is_err());
    }

    /// Replace the run list of the `$DATA` of `big.bin` (record 17).
    fn with_pairs(pairs: Vec<u8>) -> Built {
        let mut image = sample();
        let spec = image.records.get_mut(&17).unwrap();
        let Body::NonResident(stream) = &mut spec.attrs[2].body else {
            panic!("big.bin should be stored in clusters");
        };
        stream.pairs = Some(pairs);
        image.build()
    }

    #[test]
    fn refuses_bad_run_lists() {
        let cases: [(Vec<u8>, FsError); 7] = [
            // Past the end of the volume.
            (vec![0x31, 4, 0, 0, 0x10, 0], FsError::Corrupt),
            // A run of length zero, or a negative one.
            (vec![0x11, 0, 40, 0], FsError::Corrupt),
            (vec![0x11, 0xFC, 40, 0], FsError::Corrupt),
            // Before cluster 0.
            (vec![0x11, 4, 0x80, 0], FsError::Corrupt),
            // A size nibble that is too big, and a list with no end.
            (vec![0x19, 4, 40, 0], FsError::Corrupt),
            (vec![0x11, 1, 40, 0x11, 1, 1, 0x11, 1], FsError::Corrupt),
            // A hole in a file that is not sparse.
            (vec![0x01, 4, 0], FsError::Corrupt),
        ];
        for (index, (pairs, error)) in cases.into_iter().enumerate() {
            let mut fs = with_pairs(pairs).mount();
            assert_eq!(read_err(&mut fs, b"/big.bin"), Some(error), "case {index}");
        }
        // Runs that do not add up to the attribute's clusters.
        let mut fs = with_pairs(vec![0x11, 3, 40, 0]).mount();
        assert_eq!(read_err(&mut fs, b"/big.bin"), Some(FsError::Corrupt));
        let mut fs = with_pairs(vec![0x11, 5, 40, 0]).mount();
        assert_eq!(read_err(&mut fs, b"/big.bin"), Some(FsError::Corrupt));

        // Sizes that disagree with each other.
        for edit in [
            |stream: &mut Stream| stream.size = 5 * 4096,
            |stream: &mut Stream| stream.initialized = stream.size + 1,
            |stream: &mut Stream| stream.allocated = Some(3 * 4096),
        ] {
            let mut image = sample();
            let Body::NonResident(stream) = &mut image.records.get_mut(&17).unwrap().attrs[2].body
            else {
                unreachable!();
            };
            edit(stream);
            let mut fs = image.mount();
            assert!(try_read_all(&mut fs, b"/big.bin").is_err());
        }
        // A later piece of an attribute split over several records.
        let mut image = sample();
        let Body::NonResident(stream) = &mut image.records.get_mut(&17).unwrap().attrs[2].body
        else {
            unreachable!();
        };
        stream.lowest_vcn = 2;
        let mut fs = image.mount();
        assert_eq!(read_err(&mut fs, b"/big.bin"), Some(FsError::Unsupported));
    }

    #[test]
    fn refuses_index_loops_and_bad_subnodes() {
        // Point the first entry of every inner index block at the block
        // itself: a lookup that follows it must stop, not loop.
        let image = wide(512, 4096, 512, 200);
        let mut built = image.build();
        let blocks = built.index_blocks[&16];
        let mut changed = 0;
        for block in 0..blocks {
            built.edit_index(16, block, |raw| {
                let start = 24 + le_u32(raw, 24) as usize;
                let flags = le_u16(raw, start + 12);
                if flags & ENTRY_HAS_SUBNODE != 0 {
                    let len = usize::from(le_u16(raw, start + 8));
                    let own = le_u64(raw, 16);
                    put_u64(raw, start + len - 8, own);
                    changed += 1;
                }
            });
        }
        assert!(changed > 0);
        let mut fs = built.mount();
        let mut looped = 0;
        for index in 0..200 {
            let path = std::format!("/many/file{index:04}.txt");
            match fs.lookup(path.as_bytes()) {
                Ok(_) | Err(FsError::NotFound) => {}
                Err(FsError::Corrupt) => looped += 1,
                Err(error) => panic!("{path}: {error:?}"),
            }
        }
        assert!(looped > 0);

        // A subnode past the index, unaligned, or in a free block.
        let subnode_edits: [fn(&mut [u8]); 3] = [
            |value| put_u64(value, value.len() - 8, 1 << 20),
            |value| put_u64(value, value.len() - 8, 3),
            |_| {},
        ];
        for (index, edit) in subnode_edits.into_iter().enumerate() {
            // Clusters of 512 bytes: block VCNs count clusters, 8 to a block.
            let mut built = wide(512, 512, 4096, 300).build();
            built.edit_value(16, AT_INDEX_ROOT, |value| {
                // The root's last entry: the end entry with its subnode.
                let length = le_u32(value, 20) as usize;
                edit(&mut value[..16 + length]);
            });
            if index == 2 {
                built.edit_value(16, AT_BITMAP, |bits| bits.fill(0));
            }
            let mut fs = built.mount();
            assert_eq!(
                fs.lookup(b"/many/file0299.txt"),
                Err(FsError::Corrupt),
                "edit {index}"
            );
            if index == 2 {
                // Free blocks are skipped when listing.
                assert_eq!(list(&mut fs, b"/many"), []);
            }
        }

        // An index block that claims to be another block.
        let mut built = wide(512, 4096, 4096, 300).build();
        built.edit_index(16, 1, |raw| put_u64(raw, 16, 7));
        let mut fs = built.mount();
        assert_eq!(try_list(&mut fs, b"/many"), Err(FsError::Corrupt));
        // Entries past the block, or an entry that runs out of its node.
        let edits: [fn(&mut [u8]); 3] = [
            |raw| put_u32(raw, 28, 5000),
            |raw| put_u32(raw, 24, 4),
            |raw| {
                let start = 24 + le_u32(raw, 24) as usize;
                put_u16(raw, start + 8, 0x7F8);
            },
        ];
        for edit in edits {
            let mut built = wide(512, 4096, 4096, 300).build();
            built.edit_index(16, 0, edit);
            let mut fs = built.mount();
            assert_eq!(try_list(&mut fs, b"/many"), Err(FsError::Corrupt));
        }
    }

    #[test]
    fn reads_files_split_over_several_records() {
        // Scattered clusters, one run each, a few runs to a record.
        for (cluster, per_piece, first_here, list_resident) in [
            (4096, 3, true, true),
            (4096, 5, false, true),
            (512, 4, true, false),
            (512, 1, false, false),
        ] {
            let mut image = Image::with(512, cluster, 4096, 128, 1);
            image.add_file(ROOT, "hello.txt", b"Hello from NTFS\n");
            let data = pattern(23 * cluster - 77, 9);
            image.add_listed_file(
                ROOT,
                "spread.bin",
                &data,
                per_piece,
                first_here,
                list_resident,
            );
            let mut fs = image.mount();
            let listed = list(&mut fs, b"/");
            let node = listed
                .iter()
                .find(|entry| entry.0 == "spread.bin")
                .unwrap()
                .1;
            assert_eq!(node.size, data.len() as u64);
            assert_eq!(
                read_all(&mut fs, b"/spread.bin"),
                data,
                "{cluster} {per_piece}"
            );
            // One read across many pieces at once.
            let mut whole = vec![0u8; data.len()];
            assert_eq!(fs.read(&node, 0, &mut whole).unwrap(), data.len());
            assert_eq!(whole, data);
            assert_eq!(read_all(&mut fs, b"/hello.txt"), b"Hello from NTFS\n");
        }
    }

    #[test]
    fn reads_a_directory_whose_index_is_in_other_records() {
        let mut image = Image::with(512, 4096, 4096, 340, 1);
        image.root_capacity = 200;
        image.fragment_indexes = true;
        let dir = image.add_dir(ROOT, "many");
        image.list_index = Some(dir);
        for index in 0..300 {
            image.add_file(dir, &std::format!("file{index:04}.txt"), &[index as u8; 3]);
        }
        let built = image.build();
        assert!(built.index_runs[&dir].len() > 2);
        let mut fs = built.mount();
        assert_eq!(list(&mut fs, b"/many").len(), 300);
        for index in [0, 150, 299] {
            let path = std::format!("/many/FILE{index:04}.txt");
            assert_eq!(read_all(&mut fs, path.as_bytes()), [index as u8; 3]);
        }
    }

    /// A volume with a file split over records, and where its pieces are.
    fn spread_sample() -> (Built, u64) {
        let mut image = Image::new();
        image.add_file(ROOT, "hello.txt", b"Hello from NTFS\n");
        let number =
            image.add_listed_file(ROOT, "spread.bin", &pattern(12 * 4096, 3), 4, true, true);
        (image.build(), number)
    }

    #[test]
    fn refuses_damaged_attribute_lists() {
        type Edit = fn(&mut Built, u64);
        let cases: [(&str, Edit); 7] = [
            ("an entry of no length", |b, n| {
                b.edit_value(n, AT_ATTRIBUTE_LIST, |list| put_u16(list, LIST_LENGTH, 0))
            }),
            ("an entry past the end", |b, n| {
                b.edit_value(n, AT_ATTRIBUTE_LIST, |list| {
                    put_u16(list, LIST_LENGTH, 0x7FF8)
                })
            }),
            ("pieces out of order", |b, n| {
                b.edit_value(n, AT_ATTRIBUTE_LIST, |list| {
                    let last = list_entries(list).pop().unwrap();
                    put_u64(list, last + LIST_START_VCN, 1);
                })
            }),
            ("a piece in a record of another file", |b, n| {
                b.edit_record(n + 1, |raw| put_u64(raw, 32, ROOT_RECORD | 5 << 48))
            }),
            ("a piece the record does not hold", |b, n| {
                b.edit_record(n + 1, |raw| {
                    let range = attr_range(raw, AT_DATA);
                    put_u64(raw, range.start + 16, 999);
                })
            }),
            ("a piece past the end of the stream", |b, n| {
                b.edit_record(n + 2, |raw| {
                    let range = attr_range(raw, AT_DATA);
                    put_u64(raw, range.start + 24, 500);
                })
            }),
            ("a record that is not in use", |b, n| {
                b.edit_record(n + 1, |raw| put_u16(raw, 22, 0))
            }),
        ];
        for (what, edit) in cases {
            let (mut built, number) = spread_sample();
            edit(&mut built, number);
            let mut fs = built.mount();
            let result = fs
                .lookup(b"/spread.bin")
                .and_then(|_| try_read_all(&mut fs, b"/spread.bin"));
            assert_eq!(result.err(), Some(FsError::Corrupt), "{what}");
        }
    }

    /// Where each entry of an attribute list starts.
    fn list_entries(list: &[u8]) -> Vec<usize> {
        let mut out = Vec::new();
        let mut pos = 0;
        while pos < list.len() {
            out.push(pos);
            pos += usize::from(le_u16(list, pos + LIST_LENGTH));
        }
        out
    }

    #[test]
    fn reads_compressed_files() {
        for cluster in [512, 1024, 4096] {
            let unit = 16 * cluster;
            let mut image = Image::with(512, cluster, 4096, 128, 1);
            // Text that compresses, a unit of zeros (holes on disk), bytes
            // that do not compress (stored whole), and a short last unit.
            let mut data = text(unit + 777);
            data.resize(2 * unit, 0);
            data.extend(pattern(unit, 7));
            data.extend(text(5000));
            let stream = image.store_compressed(&data, false);
            assert!(stream.runs.iter().any(|run| run.0.is_none()));
            image.add_stream(ROOT, "mixed.bin", stream, ATTR_LZNT1);
            let small = text(3 * unit + 10);
            let stream = image.store_compressed(&small, true);
            image.add_stream(ROOT, "scattered.txt", stream, ATTR_LZNT1);
            let record = image.add_file(ROOT, "tiny.txt", b"kept in the record");
            image
                .records
                .get_mut(&record)
                .unwrap()
                .attrs
                .last_mut()
                .unwrap()
                .flags = ATTR_LZNT1;
            let mut fs = image.mount();

            assert_eq!(read_all(&mut fs, b"/mixed.bin"), data, "{cluster}");
            assert_eq!(read_all(&mut fs, b"/scattered.txt"), small, "{cluster}");
            assert_eq!(read_all(&mut fs, b"/tiny.txt"), b"kept in the record");
            // Reads that start inside a chunk, cross chunk and unit edges,
            // and switch between files.
            let mixed = fs.lookup(b"/mixed.bin").unwrap();
            let scattered = fs.lookup(b"/scattered.txt").unwrap();
            for (node, whole, offset, len) in [
                (&mixed, &data, 4090, 20),
                (&scattered, &small, 4090, 9000),
                (&mixed, &data, unit as u64 - 3, 10),
                (&mixed, &data, 3 * unit as u64 - 100, 300),
                (&scattered, &small, 3 * unit as u64 - 5, 100),
            ] {
                let mut out = vec![0xEE; len];
                let read = fs.read(node, offset, &mut out).unwrap();
                let start = offset as usize;
                let end = (start + len).min(whole.len());
                assert_eq!(read, end - start);
                assert_eq!(out[..read], whole[start..end], "{cluster} {offset}");
            }
        }
    }

    #[test]
    fn reads_compressed_files_with_far_matches_and_partial_initialization() {
        let mut image = Image::new();
        // A chunk whose second half repeats its first, 2048 bytes back.
        let mut chunk = pattern(2048, 3);
        chunk.extend(pattern(2048, 3));
        let packed = lznt1_chunk_with(&chunk, LZNT1_CHUNK);
        assert!(packed.len() < 2200);
        image.add_packed("far.bin", &packed, 4096);
        let data = text(40_000);
        let mut stream = image.store_compressed(&data, false);
        stream.initialized = 10_000;
        image.add_stream(ROOT, "partial.txt", stream, ATTR_LZNT1);
        let listed = text(9 * 65_536 + 3);
        let stream = image.store_compressed(&listed, true);
        image.add_listed_stream(ROOT, "listed.txt", stream, ATTR_LZNT1, 3, true, false);
        let mut fs = image.mount();
        assert_eq!(read_all(&mut fs, b"/far.bin"), chunk);
        let partial = read_all(&mut fs, b"/partial.txt");
        assert_eq!(partial[..10_000], data[..10_000]);
        assert!(partial[10_000..].iter().all(|&byte| byte == 0));
        assert_eq!(read_all(&mut fs, b"/listed.txt"), listed);
    }

    #[test]
    fn refuses_compressed_files_it_cannot_read() {
        // 64 KiB clusters: Windows never compresses those.
        let mut image = Image::with(512, 65536, 4096, 64, 1);
        let stream = image.store_compressed(&text(70_000), false);
        image.add_stream(ROOT, "big.txt", stream, ATTR_LZNT1);
        assert_eq!(
            read_err(&mut image.mount(), b"/big.txt"),
            Some(FsError::Unsupported)
        );

        let mut image = Image::new();
        let stream = image.store_compressed(&text(70_000), false);
        image.add_stream(ROOT, "other method.txt", stream, 0x0002);
        let mut stream = image.store_compressed(&text(70_000), false);
        stream.compression_unit = 3;
        image.add_stream(ROOT, "other unit.txt", stream, ATTR_LZNT1);
        let mut fs = image.mount();
        for name in ["/other method.txt", "/other unit.txt"] {
            assert_eq!(
                read_err(&mut fs, name.as_bytes()),
                Some(FsError::Unsupported),
                "{name}"
            );
        }
    }

    #[test]
    fn refuses_damaged_compressed_data() {
        let token =
            |distance: u16, length: u16| ((distance - 1) << 12 | (length - 3)).to_le_bytes();
        let chunk = |body: &[u8]| {
            let mut out = (((body.len() + 2 - 3) as u16) | 0xB000)
                .to_le_bytes()
                .to_vec();
            out.extend(body);
            out
        };
        let cases: Vec<(&str, Vec<u8>)> = vec![
            // A match before any byte was written.
            (
                "a match at the start",
                chunk(&[0x01, token(1, 3)[0], token(1, 3)[1]]),
            ),
            // A match further back than the chunk goes.
            (
                "a match too far back",
                chunk(&[0x02, b'a', token(2, 3)[0], token(2, 3)[1]]),
            ),
            // A match cut short at the end of the chunk.
            ("half a match", chunk(&[0x02, b'a', 0x00])),
            // More than 4 KiB of output: eight literals, then matches of
            // three bytes one byte back.
            ("too much output", {
                let mut body = vec![0x00];
                body.extend(b"aaaaaaaa");
                for _ in 0..175 {
                    body.push(0xFF);
                    body.extend([0u8; 16]);
                }
                chunk(&body)
            }),
        ];
        for (what, packed) in cases {
            let mut image = Image::new();
            image.add_packed("bad.bin", &packed, 4096);
            let mut fs = image.mount();
            assert_eq!(
                read_err(&mut fs, b"/bad.bin"),
                Some(FsError::Corrupt),
                "{what}"
            );
        }
        // With 512-byte clusters a unit is 8 KiB: two full stored chunks
        // run 4 bytes past it.
        let mut image = Image::with(512, 512, 4096, 64, 1);
        let mut packed = Vec::new();
        for _ in 0..2 {
            packed.extend((0x0FFFu16 | 0x3000).to_le_bytes());
            packed.extend(text(4096));
        }
        packed.truncate(15 * 512);
        image.add_packed("past.bin", &packed, 8192);
        let mut fs = image.mount();
        let node = fs.lookup(b"/past.bin").unwrap();
        let mut out = [0u8; 100];
        assert_eq!(fs.read(&node, 0, &mut out).unwrap(), 100);
        assert_eq!(out[..], text(100)[..]);
        assert_eq!(fs.read(&node, 4096, &mut out), Err(FsError::Corrupt));
    }

    /// /docs/readme.txt and /docs/sub/deep.txt, and links to them.
    fn linked() -> Image {
        let mut image = Image::new();
        let docs = image.add_dir(ROOT, "docs");
        image.add_file(docs, "readme.txt", b"read me");
        let sub = image.add_dir(docs, "sub");
        image.add_file(sub, "deep.txt", b"deep down");
        image.add_reparse(ROOT, "relative", symlink("docs\\readme.txt", true), false);
        image.add_reparse(
            ROOT,
            "absolute",
            symlink("\\??\\C:\\DOCS\\README.TXT", false),
            false,
        );
        image.add_reparse(ROOT, "rooted", symlink("\\docs\\readme.txt", false), false);
        image.add_reparse(ROOT, "drive", symlink("E:\\docs", false), true);
        image.add_reparse(ROOT, "junction", junction("\\??\\D:\\docs"), true);
        image.add_reparse(ROOT, "whole drive", junction("\\??\\C:\\"), true);
        image.add_reparse(sub, "up", symlink("..\\readme.txt", true), false);
        image.add_reparse(
            sub,
            "escape",
            symlink("..\\..\\..\\..\\docs\\readme.txt", true),
            false,
        );
        image.add_reparse(ROOT, "wsl", wsl_link("docs/sub/deep.txt"), false);
        image.add_reparse(ROOT, "loop a", symlink("loop b", true), false);
        image.add_reparse(ROOT, "loop b", symlink("loop a", true), false);
        image.add_reparse(ROOT, "nowhere", symlink("missing.txt", true), false);
        image
    }

    #[test]
    fn follows_symbolic_links_and_junctions() {
        let mut fs = linked().mount();
        for path in [
            "/relative",
            "/absolute",
            "/rooted",
            "/drive/readme.txt",
            "/junction/readme.txt",
            "/whole drive/docs/readme.txt",
            "/docs/sub/up",
            "/docs/sub/escape",
            "/junction/sub/up",
        ] {
            assert_eq!(read_all(&mut fs, path.as_bytes()), b"read me", "{path}");
        }
        assert_eq!(read_all(&mut fs, b"/wsl"), b"deep down");
        assert_eq!(read_all(&mut fs, b"/JUNCTION/Sub/DEEP.txt"), b"deep down");

        let link = fs.lookup_link(b"/absolute").unwrap();
        assert_eq!(link.kind, NodeKind::Symlink);
        let mut target = [0u8; 64];
        let len = fs.read_link(&link, &mut target).unwrap();
        assert_eq!(&target[..len], b"/DOCS/README.TXT");
        assert_eq!(
            fs.read_link(&link, &mut target[..3]),
            Err(FsError::InvalidPath)
        );
        let junction = fs.lookup_link(b"/junction").unwrap();
        let len = fs.read_link(&junction, &mut target).unwrap();
        assert_eq!(&target[..len], b"/docs");
        let mut cursor = DirCursor::default();
        assert_eq!(
            fs.read_dir(&junction, &mut cursor),
            Err(FsError::NotADirectory)
        );

        let listed = list(&mut fs, b"/");
        let kind_of = |name: &str| listed.iter().find(|entry| entry.0 == name).unwrap().1.kind;
        assert_eq!(kind_of("junction"), NodeKind::Symlink);
        assert_eq!(kind_of("docs"), NodeKind::Directory);

        assert_eq!(fs.lookup(b"/loop a"), Err(FsError::PathTooDeep));
        assert_eq!(fs.lookup(b"/nowhere"), Err(FsError::NotFound));
        assert_eq!(fs.lookup(b"/docs/../relative"), Err(FsError::InvalidPath));

        for (path, special) in [
            ("/relative", NtfsSpecial::SymbolicLink),
            ("/junction", NtfsSpecial::Junction),
            ("/wsl", NtfsSpecial::LinuxLink),
            ("/docs", NtfsSpecial::None),
            ("/docs/readme.txt", NtfsSpecial::None),
        ] {
            let node = fs.lookup_link(path.as_bytes()).unwrap();
            assert_eq!(fs.special(&node), Ok(special), "{path}");
        }
    }

    #[test]
    fn reports_special_files_it_cannot_open() {
        let mut image = Image::new();
        image.add_reparse(
            ROOT,
            "share",
            symlink("\\??\\UNC\\server\\share", false),
            false,
        );
        image.add_reparse(ROOT, "volume", junction("\\??\\Volume{1234}\\"), true);
        image.add_reparse(ROOT, "drive relative", symlink("C:docs", false), false);
        image.add_reparse(ROOT, "network", symlink("\\\\server\\share", false), false);
        let half = [0x61, 0xD800, 0x62];
        image.add_reparse(ROOT, "bad name", link_value(&half, "x", Some(1)), false);
        // 342 three-byte characters: 1026 bytes once in UTF-8.
        let long = utf16(&"日".repeat(342));
        image.add_reparse(ROOT, "too long", link_value(&long, "x", Some(1)), false);
        image.add_reparse(ROOT, "cloud", reparse_value(0x9000_601A, &[1, 2, 3]), false);
        image.add_reparse(
            ROOT,
            "compact",
            reparse_value(REPARSE_TAG_WOF, &[0; 16]),
            false,
        );
        image.add_reparse(
            ROOT,
            "dedup",
            reparse_value(REPARSE_TAG_DEDUP, &[0; 8]),
            false,
        );
        image.add_reparse(ROOT, "alias", reparse_value(0x8000_001B, &[0; 8]), false);
        let stream = image.store(&pattern(5000, 1), false);
        image.add_stream(ROOT, "secret.bin", stream, ATTR_ENCRYPTED);
        let mut fs = image.mount();
        for (name, special) in [
            ("share", NtfsSpecial::LinkElsewhere),
            ("volume", NtfsSpecial::LinkElsewhere),
            ("drive relative", NtfsSpecial::LinkElsewhere),
            ("network", NtfsSpecial::LinkElsewhere),
            ("bad name", NtfsSpecial::LinkElsewhere),
            ("too long", NtfsSpecial::LinkElsewhere),
            ("cloud", NtfsSpecial::CloudFile),
            ("compact", NtfsSpecial::SystemCompressed),
            ("dedup", NtfsSpecial::Deduplicated),
            ("alias", NtfsSpecial::Other(0x8000_001B)),
            ("secret.bin", NtfsSpecial::Encrypted),
        ] {
            let path = std::format!("/{name}");
            let node = fs.lookup(path.as_bytes()).unwrap();
            assert_ne!(node.kind, NodeKind::Symlink, "{name}");
            assert_eq!(fs.special(&node), Ok(special), "{name}");
            if node.kind == NodeKind::File {
                assert_eq!(
                    read_err(&mut fs, path.as_bytes()),
                    Some(FsError::Unsupported),
                    "{name}"
                );
            }
            assert!(!special.describe().is_empty());
        }
    }

    #[test]
    fn refuses_damaged_reparse_points() {
        let mut short_fields = symlink("a", true);
        put_u16(&mut short_fields, 4, 10);
        short_fields.truncate(18);
        let mut past = symlink("abc", true);
        put_u16(&mut past, 8 + 2, 40);
        let mut odd = symlink("abc", true);
        put_u16(&mut odd, 8 + 2, 3);
        let cases = [
            ("too short", vec![0x0C, 0, 0, 0xA0]),
            ("data past the value", {
                let mut value = symlink("abc", true);
                put_u16(&mut value, 4, 200);
                value
            }),
            ("link fields cut short", short_fields),
            ("a name past the data", past),
            ("half a character", odd),
            ("a NUL in the target", symlink("a\0b", true)),
            ("a NUL in a WSL target", wsl_link("a\0b")),
        ];
        for (what, value) in cases {
            let mut image = Image::new();
            image.add_reparse(ROOT, "bad", value, false);
            let mut fs = image.mount();
            assert_eq!(fs.lookup(b"/bad"), Err(FsError::Corrupt), "{what}");
        }
    }

    #[test]
    fn refuses_files_it_cannot_read_but_still_lists_them() {
        let mut image = sample();
        for (name, flags) in [("packed.bin", 0x0001), ("secret.bin", ATTR_ENCRYPTED)] {
            let stream = image.store(&pattern(8192, 5), false);
            image.add_stream(ROOT, name, stream, flags);
        }
        let mut stream = image.store(&pattern(8192, 6), false);
        stream.compression_unit = 4;
        image.add_stream(ROOT, "unit.bin", stream, 0);
        let link = image.add_file(ROOT, "link", b"");
        image.dirs.get_mut(&ROOT).unwrap().last_mut().unwrap().size = 10;
        let spec = image.records.get_mut(&link).unwrap();
        spec.attrs.retain(|attr| attr.kind != AT_DATA);
        spec.attrs
            .push(AttrSpec::resident(AT_REPARSE_POINT, vec![0; 16]));
        let mut fs = image.mount();

        let listed = list(&mut fs, b"/");
        let size_of = |name: &str| listed.iter().find(|entry| entry.0 == name).unwrap().1.size;
        assert_eq!(size_of("packed.bin"), 8192);
        for name in ["packed.bin", "secret.bin", "unit.bin", "link"] {
            let path = std::format!("/{name}");
            assert_eq!(
                read_err(&mut fs, path.as_bytes()),
                Some(FsError::Unsupported),
                "{name}"
            );
        }
        assert_eq!(read_all(&mut fs, b"/hello.txt"), b"Hello from NTFS\n");
    }

    /// The record of `/Docs` in [`sample`].
    const DOCS: u64 = 20;

    #[test]
    fn refuses_directories_it_cannot_read() {
        // A junction: a directory with a reparse point.
        let mut image = sample();
        image
            .records
            .get_mut(&DOCS)
            .unwrap()
            .attrs
            .push(AttrSpec::resident(AT_REPARSE_POINT, vec![0; 16]));
        let mut fs = image.mount();
        assert_eq!(try_list(&mut fs, b"/Docs"), Err(FsError::Unsupported));
        assert_eq!(fs.lookup(b"/Docs/readme.txt"), Err(FsError::Unsupported));

        // An index root moved to another record through an attribute list.
        let mut built = sample().build();
        built.edit_record(DOCS, |raw| {
            let range = attr_range(raw, AT_INDEX_ROOT);
            put_u32(raw, range.start, AT_ATTRIBUTE_LIST);
        });
        assert_eq!(
            try_list(&mut built.mount(), b"/Docs"),
            Err(FsError::Unsupported)
        );

        // No index root at all.
        let mut built = sample().build();
        built.edit_record(DOCS, |raw| {
            let range = attr_range(raw, AT_INDEX_ROOT);
            put_u32(raw, range.start, 0x50);
        });
        assert_eq!(
            try_list(&mut built.mount(), b"/Docs"),
            Err(FsError::Corrupt)
        );

        // An index sorted some other way, or with odd block sizes.
        let value_edits: [(fn(&mut [u8]), FsError); 5] = [
            (|value| put_u32(value, 4, 0x10), FsError::Unsupported),
            (|value| put_u32(value, 0, 0x10), FsError::Corrupt),
            (|value| put_u32(value, 8, 3000), FsError::Corrupt),
            (|value| put_u32(value, 8, 8192), FsError::Unsupported),
            (|value| put_u32(value, 20, 0x1000), FsError::Corrupt),
        ];
        for (index, (edit, error)) in value_edits.into_iter().enumerate() {
            let mut built = sample().build();
            built.edit_value(DOCS, AT_INDEX_ROOT, edit);
            assert_eq!(
                try_list(&mut built.mount(), b"/Docs"),
                Err(error),
                "edit {index}"
            );
        }
        // The root directory must be readable to mount at all.
        let mut built = sample().build();
        built.edit_value(ROOT_RECORD, AT_INDEX_ROOT, |value| put_u32(value, 0, 0));
        assert_eq!(built.mount_err(), FsError::Corrupt);
    }

    #[test]
    fn handles_names_it_cannot_show() {
        let mut image = Image::new();
        let long: String = "я".repeat(200);
        image.add_file(ROOT, &long, b"too long");
        image.add_file(ROOT, "ok", b"ok");
        let surrogate = image.add_file(ROOT, "x", b"half");
        image.dirs.get_mut(&ROOT).unwrap().last_mut().unwrap().name = vec![0x61, 0xD800, 0x62];
        let _ = surrogate;
        let mut fs = image.mount();
        // A name over 255 bytes in UTF-8 is skipped; a broken one shows `?`.
        assert_eq!(names(&mut fs, b"/"), ["a?b", "ok"]);

        let mut image = Image::new();
        image.add_file(ROOT, "a/b", b"slash");
        let mut fs = image.mount();
        assert_eq!(try_list(&mut fs, b"/"), Err(FsError::Corrupt));
    }

    #[test]
    fn refuses_stale_or_forged_nodes() {
        let mut fs = sample().mount();
        let file = fs.lookup(b"/big.bin").unwrap();
        let mut buf = [0u8; 4];
        let forged = [
            Node {
                id: file.id ^ 1 << 48,
                ..file
            },
            Node {
                size: file.size + 1,
                ..file
            },
            Node {
                id: 1 << 40,
                ..file
            },
            Node { id: 1, ..file },
            Node {
                id: fs.root().id,
                ..file
            },
        ];
        for node in forged {
            assert_eq!(
                fs.read(&node, 0, &mut buf),
                Err(FsError::Corrupt),
                "{node:?}"
            );
        }
        let dir = Node {
            kind: NodeKind::Directory,
            ..file
        };
        let mut cursor = DirCursor::default();
        assert_eq!(fs.read_dir(&dir, &mut cursor), Err(FsError::Corrupt));
    }

    #[test]
    fn refuses_damaged_metadata_files() {
        // $UpCase must be exactly 128 KiB.
        let mut image = sample();
        image.build_upcase_short = true;
        assert_eq!(image.mount_err(), FsError::Corrupt);
        // $Volume without volume information.
        let mut built = sample().build();
        built.edit_record(VOLUME_RECORD, |raw| {
            let range = attr_range(raw, AT_VOLUME_INFORMATION);
            put_u32(raw, range.start, 0x60);
        });
        assert_eq!(built.mount_err(), FsError::Corrupt);
        // An MFT that is sparse.
        let mut built = sample().build();
        built.edit_record(MFT_RECORD, |raw| {
            let range = attr_range(raw, AT_DATA);
            put_u16(raw, range.start + 12, ATTR_SPARSE);
        });
        assert_eq!(built.mount_err(), FsError::Corrupt);
    }

    /// The bytes `scripts/ntfs-test-images.py` puts in a file.
    fn script_contents(name: &str, size: usize) -> Vec<u8> {
        if name.starts_with("text") {
            return text(size);
        }
        let seed = name.bytes().map(usize::from).sum::<usize>() % 251;
        (0..size).map(|i| (seed + i * 7 + (i >> 8)) as u8).collect()
    }

    /// Check the reader against volumes made by `mkntfs` and `ntfscp`
    /// (ntfs-3g). Runs only when STARSTRUCK_NTFS_IMAGES names the folder
    /// `scripts/ntfs-test-images.py` wrote; CI sets it.
    #[test]
    fn reads_images_made_by_mkntfs() {
        let Some(folder) = std::env::var_os("STARSTRUCK_NTFS_IMAGES") else {
            return;
        };
        let folder = std::path::PathBuf::from(folder);
        let mut images = 0;
        for entry in std::fs::read_dir(&folder).unwrap() {
            let path = entry.unwrap().path();
            if path.extension().is_none_or(|extension| extension != "img") {
                continue;
            }
            images += 1;
            let manifest = std::fs::read_to_string(path.with_extension("txt")).unwrap();
            let mut fs = NtfsFileSystem::mount(Disk::new(std::fs::read(&path).unwrap()))
                .unwrap_or_else(|error| panic!("{}: {error:?}", path.display()));
            let mut expected: Vec<(String, u64)> = Vec::new();
            let mut links: Vec<(String, String)> = Vec::new();
            for line in manifest.lines() {
                if let Some(link) = line.strip_prefix("link\t") {
                    let (name, leads) = link.split_once('\t').unwrap();
                    links.push((String::from(name), String::from(leads)));
                } else {
                    let (size, name) = line.split_once('\t').unwrap();
                    expected.push((String::from(name), size.parse().unwrap()));
                }
            }
            let entries = list(&mut fs, b"/");
            let mut listed: Vec<(String, u64)> = entries
                .iter()
                .filter(|(_, node)| node.kind == NodeKind::File)
                .map(|(name, node)| (name.clone(), node.size))
                .collect();
            let mut listed_links: Vec<&String> = entries
                .iter()
                .filter(|(_, node)| node.kind == NodeKind::Symlink)
                .map(|(name, _)| name)
                .collect();
            expected.sort();
            listed.sort();
            assert_eq!(listed, expected, "{}", path.display());
            let mut link_names: Vec<&String> = links.iter().map(|(name, _)| name).collect();
            link_names.sort();
            listed_links.sort();
            assert_eq!(listed_links, link_names, "{}", path.display());
            for (name, leads) in &links {
                let link = std::format!("/{name}");
                let target = std::format!("/{leads}");
                let found = fs.lookup(target.as_bytes()).unwrap();
                assert_eq!(fs.lookup(link.as_bytes()).unwrap(), found, "{name}");
                if found.kind == NodeKind::File {
                    let file = target.rsplit('/').next().unwrap();
                    let data = read_all(&mut fs, link.as_bytes());
                    assert!(data == script_contents(file, found.size as usize), "{name}");
                }
            }
            for (name, size) in &expected {
                let path_name = std::format!("/{name}");
                let data = read_all(&mut fs, path_name.as_bytes());
                assert!(
                    data == script_contents(name, *size as usize),
                    "{}: {name}",
                    path.display()
                );
                let upper = path_name.to_uppercase();
                assert_eq!(fs.lookup(upper.as_bytes()).unwrap().size, *size, "{upper}");
            }
            for missing in ["/$MFT", "/$Bitmap", "/nothing here"] {
                assert_eq!(fs.lookup(missing.as_bytes()), Err(FsError::NotFound));
            }
        }
        assert!(images > 0, "no images in {}", folder.display());
    }

    #[test]
    fn refuses_an_mft_in_too_many_pieces() {
        let image = Image::with(512, 4096, 4096, 33 * 4, 33);
        assert_eq!(image.mount_err(), FsError::Unsupported);
        let mut image = Image::with(512, 4096, 4096, 32 * 4, 32);
        image.add_file(ROOT, "a", b"b");
        assert_eq!(read_all(&mut image.mount(), b"/a"), b"b");
    }
}
