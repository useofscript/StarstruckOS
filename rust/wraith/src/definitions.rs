//! The definitions file (`wraith.defs`, format "SSWD" version 1) and the
//! hash-list lookup. Format: `docs/security/WRAITH.md` section 4.
//!
//! The file is checked completely before anything in it is used. A file
//! that fails any rule is refused as a whole; there is no partial load. The
//! layout is strict: header, then the hash table, then the pattern table,
//! then the name table, with no gaps and nothing after the end. That leaves
//! no room for overlapping tables or hidden bytes.
//!
//! Every value is read byte by byte as little-endian, so the file can be
//! used straight from a read-only memory mapping with any alignment, and
//! nothing is copied. Lookups are binary searches over the mapped bytes.
//!
//! Trust does not come from this file: it comes from the signed update
//! bundle that delivered it (WRAITH.md section 5). This module only makes
//! sure the bytes are well formed, so the matcher can rely on that.

use core::cmp::Ordering;

/// "SSWD" (StarstruckOS WRAITH Definitions) as stored at offset 0.
pub const MAGIC: [u8; 4] = *b"SSWD";
/// The only format version this code reads.
pub const FORMAT_VERSION: u16 = 1;

pub const HEADER_SIZE: usize = 64;
pub const HASH_RECORD_SIZE: usize = 40;
pub const PATTERN_RECORD_SIZE: usize = 80;
pub const NAME_RECORD_SIZE: usize = 48;

pub const MAX_HASHES: usize = 262_144;
pub const MAX_PATTERNS: usize = 4_096;
pub const MAX_NAMES: usize = 65_536;
/// Largest definitions file: 16 MiB.
pub const MAX_FILE_SIZE: usize = 16 * 1024 * 1024;

pub const SHA256_SIZE: usize = 32;
pub const MIN_PATTERN_LEN: usize = 4;
pub const MAX_PATTERN_LEN: usize = 64;
/// Fixed-offset patterns must end inside the part of a file the scanner
/// pattern-matches (WRAITH.md section 3.3: 256 MiB).
pub const MAX_PATTERN_END: u64 = 256 * 1024 * 1024;

/// Hash record flag: an exact match may be quarantined without asking.
pub const HASH_FLAG_HIGH_CONFIDENCE: u32 = 1;
const HASH_FLAGS_KNOWN: u32 = HASH_FLAG_HIGH_CONFIDENCE;

// Header field offsets.
const H_MAGIC: usize = 0;
const H_FORMAT_VERSION: usize = 4;
const H_HEADER_SIZE: usize = 6;
const H_DEFINITIONS_VERSION: usize = 8;
const H_ISSUED_AT: usize = 16;
const H_HASH_COUNT: usize = 24;
const H_HASH_OFFSET: usize = 28;
const H_PATTERN_COUNT: usize = 32;
const H_PATTERN_OFFSET: usize = 36;
const H_NAME_COUNT: usize = 40;
const H_NAME_OFFSET: usize = 44;
const H_TOTAL_SIZE: usize = 48;
const H_RESERVED: usize = 52;

// Hash record field offsets.
const HR_NAME_INDEX: usize = 32;
const HR_FLAGS: usize = 36;

// Pattern record field offsets.
const PR_NAME_INDEX: usize = 0;
const PR_FLAGS: usize = 4;
const PR_KIND: usize = 8;
const PR_ANCHOR: usize = 9;
const PR_LENGTH: usize = 10;
const PR_RESERVED: usize = 11;
const PR_OFFSET: usize = 12;
const PR_BYTES: usize = 16;

/// Why a definitions file was refused. Each rule has its own error so tests
/// (and the Protection screen's "details") can say exactly what was wrong.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DefinitionsError {
    /// Shorter than the header.
    TooSmall,
    /// Larger than [`MAX_FILE_SIZE`].
    TooLarge,
    Magic,
    FormatVersion,
    HeaderSize,
    /// A reserved header byte is not zero.
    Reserved,
    /// A table has more records than its limit.
    Counts,
    /// Offsets or total size do not describe the strict layout, or do not
    /// match the file's length.
    Layout,
    /// Hash records are not strictly ascending (unsorted or duplicate).
    HashOrder,
    /// A hash record sets a flag this version does not know.
    HashFlags,
    /// A record names a family that is not in the name table.
    NameIndex,
    /// A pattern record sets a flag (none are defined in version 1).
    PatternFlags,
    PatternKind,
    PatternAnchor,
    PatternLength,
    /// An anchored pattern ends past [`MAX_PATTERN_END`], or an "anywhere"
    /// pattern has a non-zero offset.
    PatternOffset,
    /// Reserved or unused pattern bytes are not zero.
    PatternPadding,
    /// Pattern records are not sorted by anchor, then first byte (anywhere)
    /// or offset (anchored).
    PatternOrder,
    /// A name is empty, too long, or holds a byte that is not printable
    /// ASCII without spaces.
    Name,
}

/// Which kind of file a pattern applies to.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FileKind {
    Any,
    /// Native StarstruckOS / Linux-style ELF program.
    Elf,
    /// Windows PE program (for P7 Windows compatibility).
    Pe,
    /// Text script.
    Script,
}

impl FileKind {
    pub const fn from_code(code: u8) -> Option<Self> {
        match code {
            0 => Some(FileKind::Any),
            1 => Some(FileKind::Elf),
            2 => Some(FileKind::Pe),
            3 => Some(FileKind::Script),
            _ => None,
        }
    }

    pub const fn code(self) -> u8 {
        match self {
            FileKind::Any => 0,
            FileKind::Elf => 1,
            FileKind::Pe => 2,
            FileKind::Script => 3,
        }
    }
}

/// Where in a file a pattern must appear.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Anchor {
    /// Anywhere in the scanned bytes.
    Anywhere,
    /// Exactly at this many bytes from the start of the file.
    AtOffset(u32),
}

const ANCHOR_ANYWHERE: u8 = 0;
const ANCHOR_AT_OFFSET: u8 = 1;

/// The checked header values.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Header {
    /// Only goes up between releases (WRAITH.md section 5.3).
    pub definitions_version: u64,
    /// Seconds since 1970-01-01 UTC.
    pub issued_at: u64,
    pub hash_count: usize,
    pub pattern_count: usize,
    pub name_count: usize,
}

/// One pattern from the pattern table.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Pattern<'a> {
    pub name_index: u32,
    pub kind: FileKind,
    pub anchor: Anchor,
    /// Between [`MIN_PATTERN_LEN`] and [`MAX_PATTERN_LEN`] bytes.
    pub bytes: &'a [u8],
}

/// A hash-list hit.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct HashMatch<'a> {
    /// Detection family name, for example `Trojan.Downloader.Example`.
    pub name: &'a str,
    pub name_index: u32,
    /// The definition allows quarantine without asking (WRAITH.md 3.2).
    pub high_confidence: bool,
}

/// A checked definitions file. Borrowing the bytes keeps the file mapped
/// and unchanged for as long as this value is used.
#[derive(Clone, Copy, Debug)]
pub struct Definitions<'a> {
    data: &'a [u8],
    header: Header,
    hash_offset: usize,
    pattern_offset: usize,
    name_offset: usize,
}

fn u16_at(data: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes([data[offset], data[offset + 1]])
}

fn u32_at(data: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes([
        data[offset],
        data[offset + 1],
        data[offset + 2],
        data[offset + 3],
    ])
}

fn u64_at(data: &[u8], offset: usize) -> u64 {
    let mut bytes = [0u8; 8];
    bytes.copy_from_slice(&data[offset..offset + 8]);
    u64::from_le_bytes(bytes)
}

/// Bytes allowed in a family name: printable ASCII without spaces.
const fn is_name_byte(byte: u8) -> bool {
    byte >= 0x21 && byte <= 0x7e
}

/// Whether `name` is a valid detection family name: 1 to 47 bytes of
/// printable ASCII without spaces.
pub fn is_valid_name(name: &[u8]) -> bool {
    !name.is_empty() && name.len() < NAME_RECORD_SIZE && name.iter().all(|&b| is_name_byte(b))
}

/// Checks one 48-byte name record and returns the name's length.
fn check_name(record: &[u8]) -> Result<usize, DefinitionsError> {
    let len = record
        .iter()
        .position(|&b| b == 0)
        .ok_or(DefinitionsError::Name)?;
    if len == 0 {
        return Err(DefinitionsError::Name);
    }
    if !record[..len].iter().all(|&b| is_name_byte(b)) {
        return Err(DefinitionsError::Name);
    }
    if record[len..].iter().any(|&b| b != 0) {
        return Err(DefinitionsError::Name);
    }
    Ok(len)
}

/// The sort key of a pattern record: anywhere patterns first, ordered by
/// first byte; then anchored patterns, ordered by offset.
fn pattern_sort_key(record: &[u8]) -> (u8, u32) {
    if record[PR_ANCHOR] == ANCHOR_ANYWHERE {
        (ANCHOR_ANYWHERE, u32::from(record[PR_BYTES]))
    } else {
        (ANCHOR_AT_OFFSET, u32_at(record, PR_OFFSET))
    }
}

fn check_pattern(record: &[u8], name_count: usize) -> Result<(), DefinitionsError> {
    if u32_at(record, PR_NAME_INDEX) as usize >= name_count {
        return Err(DefinitionsError::NameIndex);
    }
    if u32_at(record, PR_FLAGS) != 0 {
        return Err(DefinitionsError::PatternFlags);
    }
    if FileKind::from_code(record[PR_KIND]).is_none() {
        return Err(DefinitionsError::PatternKind);
    }
    let length = record[PR_LENGTH] as usize;
    if !(MIN_PATTERN_LEN..=MAX_PATTERN_LEN).contains(&length) {
        return Err(DefinitionsError::PatternLength);
    }
    let offset = u32_at(record, PR_OFFSET);
    match record[PR_ANCHOR] {
        ANCHOR_ANYWHERE => {
            if offset != 0 {
                return Err(DefinitionsError::PatternOffset);
            }
        }
        ANCHOR_AT_OFFSET => {
            if u64::from(offset) + length as u64 > MAX_PATTERN_END {
                return Err(DefinitionsError::PatternOffset);
            }
        }
        _ => return Err(DefinitionsError::PatternAnchor),
    }
    if record[PR_RESERVED] != 0 || record[PR_BYTES + length..].iter().any(|&b| b != 0) {
        return Err(DefinitionsError::PatternPadding);
    }
    Ok(())
}

impl<'a> Definitions<'a> {
    /// Checks the whole file. Returns the checked view, or the first rule
    /// that failed. Runs in time linear in the file's size.
    pub fn parse(data: &'a [u8]) -> Result<Self, DefinitionsError> {
        if data.len() < HEADER_SIZE {
            return Err(DefinitionsError::TooSmall);
        }
        if data.len() > MAX_FILE_SIZE {
            return Err(DefinitionsError::TooLarge);
        }
        if data[H_MAGIC..H_MAGIC + 4] != MAGIC {
            return Err(DefinitionsError::Magic);
        }
        if u16_at(data, H_FORMAT_VERSION) != FORMAT_VERSION {
            return Err(DefinitionsError::FormatVersion);
        }
        if u16_at(data, H_HEADER_SIZE) as usize != HEADER_SIZE {
            return Err(DefinitionsError::HeaderSize);
        }
        if data[H_RESERVED..HEADER_SIZE].iter().any(|&b| b != 0) {
            return Err(DefinitionsError::Reserved);
        }

        let hash_count = u32_at(data, H_HASH_COUNT) as usize;
        let pattern_count = u32_at(data, H_PATTERN_COUNT) as usize;
        let name_count = u32_at(data, H_NAME_COUNT) as usize;
        if hash_count > MAX_HASHES || pattern_count > MAX_PATTERNS || name_count > MAX_NAMES {
            return Err(DefinitionsError::Counts);
        }

        // The limits keep every product below 2^32, so none of this can
        // overflow even on a 32-bit target.
        let hash_offset = HEADER_SIZE;
        let pattern_offset = hash_offset + hash_count * HASH_RECORD_SIZE;
        let name_offset = pattern_offset + pattern_count * PATTERN_RECORD_SIZE;
        let total_size = name_offset + name_count * NAME_RECORD_SIZE;
        if u32_at(data, H_HASH_OFFSET) as usize != hash_offset
            || u32_at(data, H_PATTERN_OFFSET) as usize != pattern_offset
            || u32_at(data, H_NAME_OFFSET) as usize != name_offset
            || u32_at(data, H_TOTAL_SIZE) as usize != total_size
            || data.len() != total_size
        {
            return Err(DefinitionsError::Layout);
        }

        // Names first, so records can be checked against them.
        for index in 0..name_count {
            let start = name_offset + index * NAME_RECORD_SIZE;
            check_name(&data[start..start + NAME_RECORD_SIZE])?;
        }

        let mut previous: Option<&[u8]> = None;
        for index in 0..hash_count {
            let start = hash_offset + index * HASH_RECORD_SIZE;
            let record = &data[start..start + HASH_RECORD_SIZE];
            let hash = &record[..SHA256_SIZE];
            if let Some(prev) = previous
                && prev >= hash
            {
                return Err(DefinitionsError::HashOrder);
            }
            previous = Some(hash);
            if u32_at(record, HR_NAME_INDEX) as usize >= name_count {
                return Err(DefinitionsError::NameIndex);
            }
            if u32_at(record, HR_FLAGS) & !HASH_FLAGS_KNOWN != 0 {
                return Err(DefinitionsError::HashFlags);
            }
        }

        let mut previous_key: Option<(u8, u32)> = None;
        for index in 0..pattern_count {
            let start = pattern_offset + index * PATTERN_RECORD_SIZE;
            let record = &data[start..start + PATTERN_RECORD_SIZE];
            check_pattern(record, name_count)?;
            let key = pattern_sort_key(record);
            if let Some(prev) = previous_key
                && prev > key
            {
                return Err(DefinitionsError::PatternOrder);
            }
            previous_key = Some(key);
        }

        Ok(Self {
            data,
            header: Header {
                definitions_version: u64_at(data, H_DEFINITIONS_VERSION),
                issued_at: u64_at(data, H_ISSUED_AT),
                hash_count,
                pattern_count,
                name_count,
            },
            hash_offset,
            pattern_offset,
            name_offset,
        })
    }

    pub fn header(&self) -> Header {
        self.header
    }

    pub fn definitions_version(&self) -> u64 {
        self.header.definitions_version
    }

    /// The family name with this index, or `None` if out of range.
    pub fn name(&self, index: u32) -> Option<&'a str> {
        let index = index as usize;
        if index >= self.header.name_count {
            return None;
        }
        let start = self.name_offset + index * NAME_RECORD_SIZE;
        let record = &self.data[start..start + NAME_RECORD_SIZE];
        let len = record.iter().position(|&b| b == 0).unwrap_or(0);
        // Checked in `parse`: printable ASCII, so always valid UTF-8.
        core::str::from_utf8(&record[..len]).ok()
    }

    fn hash_record(&self, index: usize) -> &'a [u8] {
        let start = self.hash_offset + index * HASH_RECORD_SIZE;
        &self.data[start..start + HASH_RECORD_SIZE]
    }

    /// Looks a file's SHA-256 up in the hash list. Binary search over the
    /// mapped table: at most 19 comparisons for the largest allowed list.
    pub fn lookup_hash(&self, sha256: &[u8; SHA256_SIZE]) -> Option<HashMatch<'a>> {
        let mut low = 0usize;
        let mut high = self.header.hash_count;
        while low < high {
            let mid = low + (high - low) / 2;
            let record = self.hash_record(mid);
            match record[..SHA256_SIZE].cmp(&sha256[..]) {
                Ordering::Less => low = mid + 1,
                Ordering::Greater => high = mid,
                Ordering::Equal => {
                    let name_index = u32_at(record, HR_NAME_INDEX);
                    return Some(HashMatch {
                        name: self.name(name_index)?,
                        name_index,
                        high_confidence: u32_at(record, HR_FLAGS) & HASH_FLAG_HIGH_CONFIDENCE != 0,
                    });
                }
            }
        }
        None
    }

    pub fn pattern_count(&self) -> usize {
        self.header.pattern_count
    }

    /// The pattern with this index, in the table's sorted order.
    pub fn pattern(&self, index: usize) -> Option<Pattern<'a>> {
        if index >= self.header.pattern_count {
            return None;
        }
        let start = self.pattern_offset + index * PATTERN_RECORD_SIZE;
        let record = &self.data[start..start + PATTERN_RECORD_SIZE];
        let length = record[PR_LENGTH] as usize;
        let anchor = if record[PR_ANCHOR] == ANCHOR_ANYWHERE {
            Anchor::Anywhere
        } else {
            Anchor::AtOffset(u32_at(record, PR_OFFSET))
        };
        Some(Pattern {
            name_index: u32_at(record, PR_NAME_INDEX),
            kind: FileKind::from_code(record[PR_KIND])?,
            anchor,
            bytes: &record[PR_BYTES..PR_BYTES + length],
        })
    }
}

/// What WRAITH does with a newly delivered definitions file, given the
/// highest version it has accepted before (WRAITH.md section 5.3).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VersionDecision {
    /// Newer than anything seen: use it and raise the stored version.
    AcceptNewer,
    /// The same version again (for example after a restart): use it.
    AcceptSame,
    /// Older: refuse it and keep the stored copy, even though it is signed.
    RefuseOlder,
}

pub const fn decide_version(highest_accepted: u64, candidate: u64) -> VersionDecision {
    if candidate > highest_accepted {
        VersionDecision::AcceptNewer
    } else if candidate == highest_accepted {
        VersionDecision::AcceptSame
    } else {
        VersionDecision::RefuseOlder
    }
}

/// Builds definitions files for tests (and, later, for the release tool).
/// Not part of the device-side code path.
#[cfg(test)]
pub mod builder {
    use super::*;
    use std::vec::Vec;

    #[derive(Clone)]
    pub struct HashEntry {
        pub sha256: [u8; SHA256_SIZE],
        pub name_index: u32,
        pub flags: u32,
    }

    #[derive(Clone)]
    pub struct PatternEntry {
        pub name_index: u32,
        pub kind: u8,
        pub anchor: u8,
        pub offset: u32,
        pub bytes: Vec<u8>,
    }

    #[derive(Clone, Default)]
    pub struct Builder {
        pub definitions_version: u64,
        pub issued_at: u64,
        pub hashes: Vec<HashEntry>,
        pub patterns: Vec<PatternEntry>,
        pub names: Vec<Vec<u8>>,
    }

    impl Builder {
        /// Writes the file exactly as given: no sorting, no checking, so
        /// tests can produce bad files on purpose.
        pub fn build(&self) -> Vec<u8> {
            let hash_offset = HEADER_SIZE;
            let pattern_offset = hash_offset + self.hashes.len() * HASH_RECORD_SIZE;
            let name_offset = pattern_offset + self.patterns.len() * PATTERN_RECORD_SIZE;
            let total = name_offset + self.names.len() * NAME_RECORD_SIZE;
            let mut out = Vec::with_capacity(total);
            out.extend_from_slice(&MAGIC);
            out.extend_from_slice(&FORMAT_VERSION.to_le_bytes());
            out.extend_from_slice(&(HEADER_SIZE as u16).to_le_bytes());
            out.extend_from_slice(&self.definitions_version.to_le_bytes());
            out.extend_from_slice(&self.issued_at.to_le_bytes());
            for (count, offset) in [
                (self.hashes.len(), hash_offset),
                (self.patterns.len(), pattern_offset),
                (self.names.len(), name_offset),
            ] {
                out.extend_from_slice(&(count as u32).to_le_bytes());
                out.extend_from_slice(&(offset as u32).to_le_bytes());
            }
            out.extend_from_slice(&(total as u32).to_le_bytes());
            out.resize(HEADER_SIZE, 0);
            for hash in &self.hashes {
                out.extend_from_slice(&hash.sha256);
                out.extend_from_slice(&hash.name_index.to_le_bytes());
                out.extend_from_slice(&hash.flags.to_le_bytes());
            }
            for pattern in &self.patterns {
                let start = out.len();
                out.extend_from_slice(&pattern.name_index.to_le_bytes());
                out.extend_from_slice(&0u32.to_le_bytes());
                out.push(pattern.kind);
                out.push(pattern.anchor);
                out.push(pattern.bytes.len() as u8);
                out.push(0);
                out.extend_from_slice(&pattern.offset.to_le_bytes());
                out.extend_from_slice(&pattern.bytes);
                out.resize(start + PATTERN_RECORD_SIZE, 0);
            }
            for name in &self.names {
                let start = out.len();
                out.extend_from_slice(name);
                out.resize(start + NAME_RECORD_SIZE, 0);
            }
            out
        }

        /// Sorts hashes and patterns into the order the format requires.
        pub fn sorted(mut self) -> Self {
            self.hashes.sort_by_key(|a| a.sha256);
            self.patterns.sort_by_key(|p| {
                if p.anchor == ANCHOR_ANYWHERE {
                    (0u8, u32::from(p.bytes[0]))
                } else {
                    (1u8, p.offset)
                }
            });
            self
        }
    }
}

#[cfg(test)]
mod tests {
    use super::builder::{Builder, HashEntry, PatternEntry};
    use super::*;
    use std::vec;

    /// Small deterministic generator for test data (xorshift64*).
    struct Rng(u64);
    impl Rng {
        fn next(&mut self) -> u64 {
            self.0 ^= self.0 >> 12;
            self.0 ^= self.0 << 25;
            self.0 ^= self.0 >> 27;
            self.0.wrapping_mul(0x2545_f491_4f6c_dd1d)
        }
        fn fill(&mut self, out: &mut [u8]) {
            for byte in out {
                *byte = self.next() as u8;
            }
        }
    }

    fn hash_of(seed: u8) -> [u8; 32] {
        let mut h = [0u8; 32];
        for (i, b) in h.iter_mut().enumerate() {
            *b = seed.wrapping_mul(31).wrapping_add(i as u8);
        }
        h
    }

    fn sample() -> Builder {
        Builder {
            definitions_version: 7,
            issued_at: 1_797_292_800,
            hashes: vec![
                HashEntry {
                    sha256: hash_of(1),
                    name_index: 0,
                    flags: HASH_FLAG_HIGH_CONFIDENCE,
                },
                HashEntry {
                    sha256: hash_of(2),
                    name_index: 1,
                    flags: 0,
                },
                HashEntry {
                    sha256: hash_of(3),
                    name_index: 1,
                    flags: 0,
                },
            ],
            patterns: vec![
                PatternEntry {
                    name_index: 0,
                    kind: 0,
                    anchor: ANCHOR_ANYWHERE,
                    offset: 0,
                    bytes: b"BADSTUFF".to_vec(),
                },
                PatternEntry {
                    name_index: 1,
                    kind: 1,
                    anchor: ANCHOR_AT_OFFSET,
                    offset: 16,
                    bytes: vec![0xde, 0xad, 0xbe, 0xef],
                },
            ],
            names: vec![b"Test.Trojan.Alpha".to_vec(), b"Test.Adware.Beta".to_vec()],
        }
        .sorted()
    }

    #[test]
    fn valid_file_parses_and_reads_back() {
        let file = sample().build();
        let defs = Definitions::parse(&file).expect("valid file");
        let header = defs.header();
        assert_eq!(header.definitions_version, 7);
        assert_eq!(header.issued_at, 1_797_292_800);
        assert_eq!(header.hash_count, 3);
        assert_eq!(header.pattern_count, 2);
        assert_eq!(header.name_count, 2);
        assert_eq!(defs.name(0), Some("Test.Trojan.Alpha"));
        assert_eq!(defs.name(1), Some("Test.Adware.Beta"));
        assert_eq!(defs.name(2), None);

        let first = defs.pattern(0).unwrap();
        assert_eq!(first.anchor, Anchor::Anywhere);
        assert_eq!(first.kind, FileKind::Any);
        assert_eq!(first.bytes, b"BADSTUFF");
        let second = defs.pattern(1).unwrap();
        assert_eq!(second.anchor, Anchor::AtOffset(16));
        assert_eq!(second.kind, FileKind::Elf);
        assert_eq!(second.bytes, &[0xde, 0xad, 0xbe, 0xef]);
        assert_eq!(defs.pattern(2), None);
    }

    #[test]
    fn empty_definitions_are_valid() {
        let file = Builder::default().build();
        assert_eq!(file.len(), HEADER_SIZE);
        let defs = Definitions::parse(&file).unwrap();
        assert_eq!(defs.lookup_hash(&[0; 32]), None);
        assert_eq!(defs.pattern(0), None);
    }

    #[test]
    fn hash_lookup_finds_matches_and_flags() {
        let file = sample().build();
        let defs = Definitions::parse(&file).unwrap();
        let hit = defs.lookup_hash(&hash_of(1)).unwrap();
        assert_eq!(hit.name, "Test.Trojan.Alpha");
        assert!(hit.high_confidence);
        let hit = defs.lookup_hash(&hash_of(3)).unwrap();
        assert_eq!(hit.name, "Test.Adware.Beta");
        assert!(!hit.high_confidence);
        assert_eq!(defs.lookup_hash(&hash_of(4)), None);
        assert_eq!(defs.lookup_hash(&[0; 32]), None);
        assert_eq!(defs.lookup_hash(&[0xff; 32]), None);
    }

    #[test]
    fn hash_lookup_agrees_with_linear_search() {
        let mut rng = Rng(0x5eed_1234_abcd_0001);
        for size in [1usize, 2, 3, 7, 64, 1000] {
            let mut b = Builder {
                names: vec![b"Test.Family".to_vec()],
                ..Builder::default()
            };
            for _ in 0..size {
                let mut h = [0u8; 32];
                rng.fill(&mut h);
                b.hashes.push(HashEntry {
                    sha256: h,
                    name_index: 0,
                    flags: 0,
                });
            }
            b.hashes.sort_by_key(|a| a.sha256);
            b.hashes.dedup_by(|a, b| a.sha256 == b.sha256);
            let file = b.build();
            let defs = Definitions::parse(&file).unwrap();
            for entry in &b.hashes {
                assert!(defs.lookup_hash(&entry.sha256).is_some());
                // Neighbours that differ in the last byte are not found
                // unless they are in the list too.
                let mut near = entry.sha256;
                near[31] ^= 1;
                let expected = b.hashes.iter().any(|e| e.sha256 == near);
                assert_eq!(defs.lookup_hash(&near).is_some(), expected);
            }
            for _ in 0..200 {
                let mut h = [0u8; 32];
                rng.fill(&mut h);
                let expected = b.hashes.iter().any(|e| e.sha256 == h);
                assert_eq!(defs.lookup_hash(&h).is_some(), expected);
            }
        }
    }

    #[test]
    fn header_errors() {
        let good = sample().build();
        assert_eq!(
            Definitions::parse(&good[..HEADER_SIZE - 1]).unwrap_err(),
            DefinitionsError::TooSmall
        );
        assert_eq!(
            Definitions::parse(&[]).unwrap_err(),
            DefinitionsError::TooSmall
        );

        let mut bad = good.clone();
        bad[0] = b'X';
        assert_eq!(
            Definitions::parse(&bad).unwrap_err(),
            DefinitionsError::Magic
        );

        let mut bad = good.clone();
        bad[H_FORMAT_VERSION] = 2;
        assert_eq!(
            Definitions::parse(&bad).unwrap_err(),
            DefinitionsError::FormatVersion
        );

        let mut bad = good.clone();
        bad[H_HEADER_SIZE] = 63;
        assert_eq!(
            Definitions::parse(&bad).unwrap_err(),
            DefinitionsError::HeaderSize
        );

        for i in H_RESERVED..HEADER_SIZE {
            let mut bad = good.clone();
            bad[i] = 1;
            assert_eq!(
                Definitions::parse(&bad).unwrap_err(),
                DefinitionsError::Reserved
            );
        }
    }

    #[test]
    fn too_large_is_refused_before_anything_else() {
        let big = vec![0u8; MAX_FILE_SIZE + 1];
        assert_eq!(
            Definitions::parse(&big).unwrap_err(),
            DefinitionsError::TooLarge
        );
    }

    #[test]
    fn count_limits() {
        for (field, limit) in [
            (H_HASH_COUNT, MAX_HASHES),
            (H_PATTERN_COUNT, MAX_PATTERNS),
            (H_NAME_COUNT, MAX_NAMES),
        ] {
            let mut bad = sample().build();
            bad[field..field + 4].copy_from_slice(&((limit + 1) as u32).to_le_bytes());
            assert_eq!(
                Definitions::parse(&bad).unwrap_err(),
                DefinitionsError::Counts
            );
            let mut bad = sample().build();
            bad[field..field + 4].copy_from_slice(&u32::MAX.to_le_bytes());
            assert_eq!(
                Definitions::parse(&bad).unwrap_err(),
                DefinitionsError::Counts
            );
        }
    }

    #[test]
    fn layout_must_be_exact() {
        let good = sample().build();
        for field in [H_HASH_OFFSET, H_PATTERN_OFFSET, H_NAME_OFFSET, H_TOTAL_SIZE] {
            for delta in [1u32, 40, 0x8000_0000] {
                let mut bad = good.clone();
                let value = u32_at(&bad, field).wrapping_add(delta);
                bad[field..field + 4].copy_from_slice(&value.to_le_bytes());
                assert_eq!(
                    Definitions::parse(&bad).unwrap_err(),
                    DefinitionsError::Layout,
                    "field {field} delta {delta}"
                );
            }
        }
        // A count that no longer matches the bytes that follow.
        let mut bad = good.clone();
        bad[H_HASH_COUNT] = 2;
        assert_eq!(
            Definitions::parse(&bad).unwrap_err(),
            DefinitionsError::Layout
        );
        // Trailing bytes after the name table.
        let mut bad = good.clone();
        bad.push(0);
        assert_eq!(
            Definitions::parse(&bad).unwrap_err(),
            DefinitionsError::Layout
        );
        // Every truncation is refused, never read past the end.
        for len in 0..good.len() {
            assert!(Definitions::parse(&good[..len]).is_err(), "length {len}");
        }
    }

    #[test]
    fn hashes_must_be_strictly_ascending() {
        let mut b = sample();
        b.hashes.swap(0, 2);
        assert_eq!(
            Definitions::parse(&b.build()).unwrap_err(),
            DefinitionsError::HashOrder
        );
        let mut b = sample();
        b.hashes[1].sha256 = b.hashes[0].sha256;
        assert_eq!(
            Definitions::parse(&b.build()).unwrap_err(),
            DefinitionsError::HashOrder
        );
    }

    #[test]
    fn hash_record_fields() {
        let mut b = sample();
        b.hashes[2].name_index = 2;
        assert_eq!(
            Definitions::parse(&b.build()).unwrap_err(),
            DefinitionsError::NameIndex
        );
        for flag in [2u32, 0x8000_0000] {
            let mut b = sample();
            b.hashes[0].flags = flag;
            assert_eq!(
                Definitions::parse(&b.build()).unwrap_err(),
                DefinitionsError::HashFlags
            );
        }
    }

    #[test]
    fn pattern_record_fields() {
        let check = |edit: &dyn Fn(&mut Builder), expected: DefinitionsError| {
            let mut b = sample();
            edit(&mut b);
            assert_eq!(Definitions::parse(&b.build()).unwrap_err(), expected);
        };
        check(
            &|b| b.patterns[0].name_index = 9,
            DefinitionsError::NameIndex,
        );
        check(&|b| b.patterns[0].kind = 4, DefinitionsError::PatternKind);
        check(
            &|b| b.patterns[0].kind = 0xff,
            DefinitionsError::PatternKind,
        );
        check(
            &|b| b.patterns[0].anchor = 2,
            DefinitionsError::PatternAnchor,
        );
        check(
            &|b| b.patterns[0].bytes = b"abc".to_vec(),
            DefinitionsError::PatternLength,
        );
        check(
            &|b| b.patterns[0].offset = 1,
            DefinitionsError::PatternOffset,
        );
        check(
            &|b| b.patterns[1].offset = (MAX_PATTERN_END - 3) as u32,
            DefinitionsError::PatternOffset,
        );
        check(
            &|b| b.patterns[1].offset = u32::MAX,
            DefinitionsError::PatternOffset,
        );

        // Longest pattern and an anchored pattern ending exactly at the limit
        // are fine.
        let mut b = sample();
        b.patterns[0].bytes = vec![b'Z'; MAX_PATTERN_LEN];
        b.patterns[1].offset = (MAX_PATTERN_END - 4) as u32;
        Definitions::parse(&b.build()).unwrap();

        // Length byte above 64 is refused even though the record is 80 bytes.
        let mut file = sample().build();
        let first = HEADER_SIZE + 3 * HASH_RECORD_SIZE;
        file[first + PR_LENGTH] = 65;
        assert_eq!(
            Definitions::parse(&file).unwrap_err(),
            DefinitionsError::PatternLength
        );
        file[first + PR_LENGTH] = 0;
        assert_eq!(
            Definitions::parse(&file).unwrap_err(),
            DefinitionsError::PatternLength
        );

        // Flags, the reserved byte and unused pattern bytes must be zero.
        let mut file = sample().build();
        file[first + PR_FLAGS] = 1;
        assert_eq!(
            Definitions::parse(&file).unwrap_err(),
            DefinitionsError::PatternFlags
        );
        let mut file = sample().build();
        file[first + PR_RESERVED] = 1;
        assert_eq!(
            Definitions::parse(&file).unwrap_err(),
            DefinitionsError::PatternPadding
        );
        let mut file = sample().build();
        file[first + PATTERN_RECORD_SIZE - 1] = 1;
        assert_eq!(
            Definitions::parse(&file).unwrap_err(),
            DefinitionsError::PatternPadding
        );
    }

    #[test]
    fn patterns_must_be_sorted() {
        // Anchored before anywhere.
        let mut b = sample();
        b.patterns.swap(0, 1);
        assert_eq!(
            Definitions::parse(&b.build()).unwrap_err(),
            DefinitionsError::PatternOrder
        );
        // Anywhere patterns out of first-byte order.
        let mut b = sample();
        b.patterns.insert(
            1,
            PatternEntry {
                name_index: 0,
                kind: 0,
                anchor: ANCHOR_ANYWHERE,
                offset: 0,
                bytes: b"AAAA".to_vec(),
            },
        );
        assert_eq!(
            Definitions::parse(&b.build()).unwrap_err(),
            DefinitionsError::PatternOrder
        );
        // Equal keys are allowed (two patterns with the same first byte).
        let mut b = sample();
        b.patterns.insert(
            1,
            PatternEntry {
                name_index: 1,
                kind: 2,
                anchor: ANCHOR_ANYWHERE,
                offset: 0,
                bytes: b"BAD2".to_vec(),
            },
        );
        Definitions::parse(&b.build()).unwrap();
    }

    #[test]
    fn names_must_be_printable() {
        let bad_names: [&[u8]; 6] = [
            b"",
            b"Has Space",
            b"Tab\there",
            b"\x7fDel",
            b"Caf\xc3\xa9",
            &[b'A'; NAME_RECORD_SIZE],
        ];
        for name in bad_names {
            let mut b = sample();
            b.names[1] = name.to_vec();
            assert_eq!(
                Definitions::parse(&b.build()).unwrap_err(),
                DefinitionsError::Name,
                "{name:?}"
            );
        }
        // Bytes after the terminating NUL must be zero.
        let mut file = sample().build();
        let names = file.len() - 2 * NAME_RECORD_SIZE;
        file[names + NAME_RECORD_SIZE - 1] = b'x';
        assert_eq!(
            Definitions::parse(&file).unwrap_err(),
            DefinitionsError::Name
        );
        // 47 characters is the longest name.
        let mut b = sample();
        b.names[0] = vec![b'N'; NAME_RECORD_SIZE - 1];
        let file = b.build();
        let defs = Definitions::parse(&file).unwrap();
        assert_eq!(defs.name(0).unwrap().len(), NAME_RECORD_SIZE - 1);
    }

    #[test]
    fn random_damage_never_panics_and_never_half_loads() {
        let good = sample().build();
        let mut rng = Rng(0x0dd_ba11_cafe_f00d);
        let mut accepted = 0usize;
        for _ in 0..20_000 {
            let mut file = good.clone();
            let flips = 1 + (rng.next() % 4) as usize;
            for _ in 0..flips {
                let at = (rng.next() as usize) % file.len();
                file[at] ^= 1 << (rng.next() % 8);
            }
            if let Ok(defs) = Definitions::parse(&file) {
                accepted += 1;
                // Whatever is accepted must be fully usable.
                for i in 0..defs.pattern_count() {
                    let p = defs.pattern(i).unwrap();
                    assert!(defs.name(p.name_index).is_some());
                }
                let _ = defs.lookup_hash(&hash_of(1));
            }
        }
        // Some flips land in fields with no rule (versions, hash bytes that
        // keep the order, pattern bytes), so some files stay valid.
        assert!(accepted > 0);
    }

    #[test]
    fn random_files_never_panic() {
        let mut rng = Rng(0xfeed_face_1234_5678);
        for _ in 0..5_000 {
            let len = (rng.next() % 600) as usize;
            let mut file = vec![0u8; len];
            rng.fill(&mut file);
            if len >= 4 {
                file[..4].copy_from_slice(&MAGIC);
            }
            let _ = Definitions::parse(&file);
        }
    }

    #[test]
    fn largest_allowed_tables_parse() {
        let mut b = Builder {
            names: vec![b"Test.Family".to_vec()],
            ..Builder::default()
        };
        for i in 0..MAX_PATTERNS {
            b.patterns.push(PatternEntry {
                name_index: 0,
                kind: 0,
                anchor: ANCHOR_AT_OFFSET,
                offset: i as u32,
                bytes: vec![1, 2, 3, 4],
            });
        }
        let file = b.build();
        let defs = Definitions::parse(&file).unwrap();
        assert_eq!(defs.pattern_count(), MAX_PATTERNS);
    }

    #[test]
    fn version_decision() {
        assert_eq!(decide_version(5, 6), VersionDecision::AcceptNewer);
        assert_eq!(decide_version(5, 5), VersionDecision::AcceptSame);
        assert_eq!(decide_version(5, 4), VersionDecision::RefuseOlder);
        assert_eq!(decide_version(0, 0), VersionDecision::AcceptSame);
        assert_eq!(decide_version(u64::MAX, 0), VersionDecision::RefuseOlder);
    }
}
