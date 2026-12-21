//! Whole-file scan: one pass over a file's bytes that computes its SHA-256
//! for the hash list and runs the pattern matcher over the same bytes
//! (WRAITH.md section 3.3).
//!
//! The library does not choose a SHA-256 implementation (WRAITH.md section
//! 4, CRYPTO_DECISION.md). The caller passes one in through [`Sha256`], and
//! reads the file through [`Reader`], so this code needs no allocator, no
//! file system and no network.

use crate::category::{Category, category};
use crate::definitions::{FileKind, HashMatch, MAX_PATTERN_END, SHA256_SIZE};
use crate::launch::{Allowance, HashVerdict, PatternVerdict};
use crate::matcher::{Matcher, PatternHit, detect_kind};

/// Size of the pieces a scan reads (WRAITH.md section 3.3).
pub const PIECE_SIZE: usize = 64 * 1024;

/// Smallest buffer a scan accepts. The file kind is read from the first
/// bytes, so the first piece must hold them.
pub const MIN_BUFFER_SIZE: usize = 64;

/// A SHA-256 implementation, supplied by the caller.
pub trait Sha256 {
    fn update(&mut self, bytes: &[u8]);
    fn finish(self) -> [u8; SHA256_SIZE];
}

/// Where a scan gets the file's bytes. Works like `std::io::Read::read`:
/// returns how many bytes were put in `buf`, and 0 at the end of the file.
/// A short read is fine; the scan asks again.
pub trait Reader {
    type Error;
    fn read(&mut self, buf: &mut [u8]) -> Result<usize, Self::Error>;
}

/// Why a scan did not finish.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ScanError<E> {
    /// The caller's buffer is smaller than [`MIN_BUFFER_SIZE`].
    BufferTooSmall,
    /// The reader failed. Nothing is known about the file.
    Read(E),
}

/// What one scan found.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ScanReport<'a> {
    /// SHA-256 of the whole file.
    pub sha256: [u8; SHA256_SIZE],
    /// File size in bytes.
    pub size: u64,
    /// What the first bytes say the file is.
    pub kind: Option<FileKind>,
    /// The hash list entry for this file, if it has one.
    pub hash_match: Option<HashMatch<'a>>,
    /// The first malware pattern in the file, if any.
    pub pattern_hit: Option<PatternHit>,
    /// The detection name of `pattern_hit`.
    pub pattern_detection: Option<&'a str>,
    /// The first unwanted-app (PUP) pattern, if any. Patterns are still
    /// searched for malware after one is found.
    pub unwanted_hit: Option<PatternHit>,
    /// The detection name of `unwanted_hit`.
    pub unwanted_detection: Option<&'a str>,
    /// False when the file is larger than [`MAX_PATTERN_END`]: patterns were
    /// checked in the first 256 MiB only. The hash always covers the whole
    /// file.
    pub patterns_cover_whole_file: bool,
}

impl<'a> ScanReport<'a> {
    /// The hash result in the form the launch decision takes.
    pub fn hash_verdict(&self) -> HashVerdict<'a> {
        match self.hash_match {
            Some(m) => HashVerdict::Match {
                detection: m.name,
                high_confidence: m.high_confidence,
            },
            None => HashVerdict::Clean,
        }
    }

    /// The pattern result in the form the launch decision takes.
    pub fn pattern_verdict(&self) -> PatternVerdict<'a> {
        match self.pattern_detection {
            Some(detection) => PatternVerdict::Match { detection },
            None => PatternVerdict::Clean,
        }
    }

    /// The unwanted-app pattern, for `LaunchFacts::unwanted_pattern`.
    pub fn unwanted_pattern(&self) -> Option<&'a str> {
        self.unwanted_detection
    }

    /// True when the hash list or the patterns found something.
    pub fn is_detection(&self) -> bool {
        self.hash_match.is_some() || self.pattern_hit.is_some() || self.unwanted_hit.is_some()
    }

    /// What a scan of this file reports, for on-demand scans and download
    /// checks: malware first, then unwanted apps if that protection is on.
    /// A detection the owner allowed despite is not reported.
    pub fn finding(&self, allowance: Allowance<'_>, unwanted_apps: bool) -> Finding<'a> {
        let reported = |name: &str| !matches!(allowance, Allowance::AllowedDespite(a) if a == name);
        let mut unwanted = None;
        if let Some(m) = self.hash_match
            && reported(m.name)
        {
            match category(m.name) {
                Category::Malware => {
                    return Finding::Malware {
                        detection: m.name,
                        sure: m.high_confidence,
                    };
                }
                Category::Unwanted => unwanted = Some(m.name),
            }
        }
        if let Some(name) = self.pattern_detection
            && reported(name)
        {
            match category(name) {
                Category::Malware => {
                    return Finding::Malware {
                        detection: name,
                        sure: false,
                    };
                }
                Category::Unwanted => unwanted = unwanted.or(Some(name)),
            }
        }
        if let Some(name) = self.unwanted_detection
            && reported(name)
        {
            unwanted = unwanted.or(Some(name));
        }
        match unwanted {
            Some(detection) if unwanted_apps => Finding::Unwanted { detection },
            _ => Finding::Clean,
        }
    }
}

/// What a scan found in one file, after the owner's settings.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Finding<'a> {
    Clean,
    /// Malware. `sure` is an exact match on a high-confidence definition:
    /// moved to quarantine without asking.
    Malware {
        detection: &'a str,
        sure: bool,
    },
    /// An unwanted app: only ever asked about.
    Unwanted {
        detection: &'a str,
    },
}

/// Scans one file. `buf` is the caller's working buffer, normally
/// [`PIECE_SIZE`] bytes; it is the only memory the scan uses besides the
/// matcher's fixed state and the hasher.
///
/// The hash covers every byte. Patterns are checked in the first
/// [`MAX_PATTERN_END`] bytes, and the scan stops looking for patterns after
/// the first hit but keeps hashing to the end.
pub fn scan_file<'a, R: Reader, H: Sha256>(
    matcher: &Matcher<'a>,
    reader: &mut R,
    hasher: H,
    buf: &mut [u8],
) -> Result<ScanReport<'a>, ScanError<R::Error>> {
    scan_with_limit(matcher, reader, hasher, buf, MAX_PATTERN_END)
}

fn scan_with_limit<'a, R: Reader, H: Sha256>(
    matcher: &Matcher<'a>,
    reader: &mut R,
    mut hasher: H,
    buf: &mut [u8],
    pattern_limit: u64,
) -> Result<ScanReport<'a>, ScanError<R::Error>> {
    if buf.len() < MIN_BUFFER_SIZE {
        return Err(ScanError::BufferTooSmall);
    }

    // The first piece is filled completely (or to the end of the file) so
    // the file kind is read from real first bytes, not a short read.
    let first_len = fill(reader, buf).map_err(ScanError::Read)?;
    let kind = detect_kind(&buf[..first_len]);
    let mut scan = matcher.start(kind);
    let mut size: u64 = 0;
    let mut len = first_len;

    while len > 0 {
        let piece = &buf[..len];
        hasher.update(piece);
        if scan.result().is_none() && size < pattern_limit {
            let room = pattern_limit - size;
            let take = if (len as u64) > room {
                room as usize
            } else {
                len
            };
            scan.feed(&piece[..take]);
        }
        size += len as u64;
        len = fill(reader, buf).map_err(ScanError::Read)?;
    }

    let defs = matcher.definitions();
    let sha256 = hasher.finish();
    let pattern_hit = scan.result();
    let unwanted_hit = scan.unwanted_result();
    Ok(ScanReport {
        sha256,
        size,
        kind,
        hash_match: defs.lookup_hash(&sha256),
        pattern_hit,
        pattern_detection: pattern_hit.and_then(|hit| defs.name(hit.name_index)),
        unwanted_hit,
        unwanted_detection: unwanted_hit.and_then(|hit| defs.name(hit.name_index)),
        patterns_cover_whole_file: size <= pattern_limit,
    })
}

/// Reads until `buf` is full or the file ends. Returns the bytes read.
fn fill<R: Reader>(reader: &mut R, buf: &mut [u8]) -> Result<usize, R::Error> {
    let mut filled = 0;
    while filled < buf.len() {
        let n = reader.read(&mut buf[filled..])?;
        if n == 0 {
            break;
        }
        filled += n.min(buf.len() - filled);
    }
    Ok(filled)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::definitions::Definitions;
    use crate::definitions::builder::{Builder, HashEntry, PatternEntry};
    use std::vec;
    use std::vec::Vec;

    /// Stand-in for SHA-256 in tests: not a real hash, but every byte and
    /// its position change the result, which is all the scan logic needs.
    #[derive(Default)]
    struct TestHash {
        state: [u64; 4],
        count: u64,
    }

    impl Sha256 for TestHash {
        fn update(&mut self, bytes: &[u8]) {
            for &b in bytes {
                let lane = (self.count % 4) as usize;
                self.state[lane] = (self.state[lane] ^ u64::from(b) ^ self.count)
                    .wrapping_mul(0x0000_0100_0000_01b3)
                    .rotate_left(5);
                self.count += 1;
            }
        }
        fn finish(self) -> [u8; SHA256_SIZE] {
            let mut out = [0u8; SHA256_SIZE];
            for (i, lane) in self.state.iter().enumerate() {
                out[i * 8..i * 8 + 8].copy_from_slice(&(lane ^ self.count).to_le_bytes());
            }
            out
        }
    }

    fn test_hash(bytes: &[u8]) -> [u8; SHA256_SIZE] {
        let mut h = TestHash::default();
        h.update(bytes);
        h.finish()
    }

    /// Hands out the file in uneven pieces, to exercise short reads.
    struct SliceReader<'d> {
        data: &'d [u8],
        pos: usize,
        step: usize,
        reads: usize,
    }

    impl<'d> SliceReader<'d> {
        fn new(data: &'d [u8], step: usize) -> Self {
            Self {
                data,
                pos: 0,
                step,
                reads: 0,
            }
        }
    }

    impl Reader for SliceReader<'_> {
        type Error = ();
        fn read(&mut self, buf: &mut [u8]) -> Result<usize, ()> {
            self.reads += 1;
            // Vary the size: step, step - 1, step - 2, ... at least 1.
            let want = self.step.saturating_sub(self.reads % 3).max(1);
            let n = want.min(buf.len()).min(self.data.len() - self.pos);
            buf[..n].copy_from_slice(&self.data[self.pos..self.pos + n]);
            self.pos += n;
            Ok(n)
        }
    }

    struct FailingReader {
        good_reads: usize,
    }

    impl Reader for FailingReader {
        type Error = &'static str;
        fn read(&mut self, buf: &mut [u8]) -> Result<usize, &'static str> {
            if self.good_reads == 0 {
                return Err("disk error");
            }
            self.good_reads -= 1;
            let n = buf.len().min(10);
            buf[..n].fill(b'x');
            Ok(n)
        }
    }

    fn anywhere(name_index: u32, kind: u8, bytes: &[u8]) -> PatternEntry {
        PatternEntry {
            name_index,
            kind,
            anchor: 0,
            offset: 0,
            bytes: bytes.to_vec(),
        }
    }

    fn defs_file(hashes: Vec<HashEntry>, patterns: Vec<PatternEntry>) -> Vec<u8> {
        Builder {
            definitions_version: 1,
            issued_at: 0,
            hashes,
            patterns,
            names: vec![
                b"Trojan.Test.Hash".to_vec(),
                b"Worm.Test.Pattern".to_vec(),
                b"Elf.Test.Only".to_vec(),
            ],
        }
        .build()
    }

    fn sample_file(len: usize) -> Vec<u8> {
        let mut x: u32 = 0x1234_5678;
        (0..len)
            .map(|_| {
                x ^= x << 13;
                x ^= x >> 17;
                x ^= x << 5;
                (x % 200) as u8 + 20
            })
            .collect()
    }

    #[test]
    fn clean_file_hashes_every_byte() {
        let file = sample_file(200_000);
        let bytes = defs_file(vec![], vec![anywhere(1, 0, b"\x01\x02\x03\x04")]);
        let defs = Definitions::parse(&bytes).unwrap();
        let matcher = Matcher::new(defs);
        let mut buf = vec![0u8; PIECE_SIZE];
        let report = scan_file(
            &matcher,
            &mut SliceReader::new(&file, 7_000),
            TestHash::default(),
            &mut buf,
        )
        .unwrap();
        assert_eq!(report.size, 200_000);
        assert_eq!(report.sha256, test_hash(&file));
        assert_eq!(report.hash_verdict(), HashVerdict::Clean);
        assert_eq!(report.pattern_verdict(), PatternVerdict::Clean);
        assert!(report.patterns_cover_whole_file);
        assert!(!report.is_detection());
    }

    #[test]
    fn empty_file() {
        let bytes = defs_file(vec![], vec![]);
        let matcher = Matcher::new(Definitions::parse(&bytes).unwrap());
        let mut buf = [0u8; MIN_BUFFER_SIZE];
        let report = scan_file(
            &matcher,
            &mut SliceReader::new(&[], 5),
            TestHash::default(),
            &mut buf,
        )
        .unwrap();
        assert_eq!(report.size, 0);
        assert_eq!(report.sha256, test_hash(&[]));
        assert_eq!(report.kind, None);
        assert!(!report.is_detection());
    }

    #[test]
    fn hash_list_match_is_reported() {
        let file = sample_file(5_000);
        let bytes = defs_file(
            vec![HashEntry {
                sha256: test_hash(&file),
                name_index: 0,
                flags: 1,
            }],
            vec![],
        );
        let matcher = Matcher::new(Definitions::parse(&bytes).unwrap());
        let mut buf = vec![0u8; 1024];
        let report = scan_file(
            &matcher,
            &mut SliceReader::new(&file, 333),
            TestHash::default(),
            &mut buf,
        )
        .unwrap();
        assert_eq!(
            report.hash_verdict(),
            HashVerdict::Match {
                detection: "Trojan.Test.Hash",
                high_confidence: true
            }
        );
        assert!(report.is_detection());
    }

    #[test]
    fn pattern_split_across_pieces_is_found_and_hashing_continues() {
        let mut file = sample_file(10_000);
        let pattern = b"\x05\x06\x07\x08\x09\x0a\x0b\x0c";
        // Straddles the boundary between the first and second 64-byte piece.
        file[60..68].copy_from_slice(pattern);
        let bytes = defs_file(vec![], vec![anywhere(1, 0, pattern)]);
        let matcher = Matcher::new(Definitions::parse(&bytes).unwrap());
        let mut buf = [0u8; MIN_BUFFER_SIZE];
        let report = scan_file(
            &matcher,
            &mut SliceReader::new(&file, 13),
            TestHash::default(),
            &mut buf,
        )
        .unwrap();
        let hit = report.pattern_hit.unwrap();
        assert_eq!(hit.offset, 60);
        assert_eq!(
            report.pattern_verdict(),
            PatternVerdict::Match {
                detection: "Worm.Test.Pattern"
            }
        );
        // The hash still covers the whole file after the hit.
        assert_eq!(report.size, 10_000);
        assert_eq!(report.sha256, test_hash(&file));
    }

    #[test]
    fn file_kind_comes_from_first_bytes_even_with_tiny_reads() {
        let mut file = sample_file(3_000);
        file[..4].copy_from_slice(b"\x7fELF");
        file[2_000..2_006].copy_from_slice(b"\x11\x12\x13\x14\x15\x16");
        let bytes = defs_file(vec![], vec![anywhere(2, 1, b"\x11\x12\x13\x14\x15\x16")]);
        let matcher = Matcher::new(Definitions::parse(&bytes).unwrap());
        let mut buf = [0u8; 256];

        // Reads of one byte at a time must not hide the ELF header.
        let report = scan_file(
            &matcher,
            &mut SliceReader::new(&file, 1),
            TestHash::default(),
            &mut buf,
        )
        .unwrap();
        assert_eq!(report.kind, Some(FileKind::Elf));
        assert_eq!(report.pattern_detection, Some("Elf.Test.Only"));

        // The same bytes in a non-ELF file do not match an ELF-only pattern.
        file[..4].copy_from_slice(b"text");
        let report = scan_file(
            &matcher,
            &mut SliceReader::new(&file, 1),
            TestHash::default(),
            &mut buf,
        )
        .unwrap();
        assert_eq!(report.kind, None);
        assert_eq!(report.pattern_hit, None);
    }

    #[test]
    fn patterns_stop_at_the_limit_but_hash_covers_everything() {
        let mut file = sample_file(4_000);
        let pattern = b"\x01\x02\x03\x04\x05";
        file[3_000..3_005].copy_from_slice(pattern);
        let bytes = defs_file(vec![], vec![anywhere(1, 0, pattern)]);
        let matcher = Matcher::new(Definitions::parse(&bytes).unwrap());
        let mut buf = [0u8; 512];

        let report = scan_with_limit(
            &matcher,
            &mut SliceReader::new(&file, 100),
            TestHash::default(),
            &mut buf,
            2_000,
        )
        .unwrap();
        assert_eq!(report.pattern_hit, None);
        assert!(!report.patterns_cover_whole_file);
        assert_eq!(report.sha256, test_hash(&file));

        // A pattern that crosses the limit is not looked at, even when the
        // piece that holds it starts before the limit.
        let report = scan_with_limit(
            &matcher,
            &mut SliceReader::new(&file, 100),
            TestHash::default(),
            &mut buf,
            3_004,
        )
        .unwrap();
        assert_eq!(report.pattern_hit, None);

        // A pattern that ends exactly at the limit is still found.
        let report = scan_with_limit(
            &matcher,
            &mut SliceReader::new(&file, 100),
            TestHash::default(),
            &mut buf,
            3_005,
        )
        .unwrap();
        assert_eq!(report.pattern_hit.map(|h| h.offset), Some(3_000));
        assert!(!report.patterns_cover_whole_file);

        // A file exactly at the limit counts as fully covered.
        let report = scan_with_limit(
            &matcher,
            &mut SliceReader::new(&file, 100),
            TestHash::default(),
            &mut buf,
            4_000,
        )
        .unwrap();
        assert!(report.patterns_cover_whole_file);
    }

    fn named_defs(hashes: Vec<HashEntry>, patterns: Vec<PatternEntry>) -> Vec<u8> {
        Builder {
            definitions_version: 1,
            issued_at: 0,
            hashes,
            patterns,
            names: vec![b"Trojan.Test".to_vec(), b"PUP.Adware.Test".to_vec()],
        }
        .build()
    }

    #[test]
    fn unwanted_apps_are_reported_separately_from_malware() {
        let mut file = sample_file(5_000);
        file[100..108].copy_from_slice(b"\x01ADWARE\x02");
        let bytes = named_defs(vec![], vec![anywhere(1, 0, b"\x01ADWARE\x02")]);
        let matcher = Matcher::new(Definitions::parse(&bytes).unwrap());
        let mut buf = [0u8; 256];
        let report = scan_file(
            &matcher,
            &mut SliceReader::new(&file, 50),
            TestHash::default(),
            &mut buf,
        )
        .unwrap();
        assert_eq!(report.pattern_hit, None);
        assert_eq!(report.pattern_verdict(), PatternVerdict::Clean);
        assert_eq!(report.unwanted_pattern(), Some("PUP.Adware.Test"));
        assert!(report.is_detection());
        assert_eq!(
            report.finding(Allowance::None, true),
            Finding::Unwanted {
                detection: "PUP.Adware.Test"
            }
        );
        assert_eq!(report.finding(Allowance::None, false), Finding::Clean);
        assert_eq!(
            report.finding(Allowance::AllowedDespite("PUP.Adware.Test"), true),
            Finding::Clean
        );

        // Malware later in the same file is still found, and wins.
        file[4_000..4_008].copy_from_slice(b"\x03TROJAN\x04");
        let bytes = named_defs(
            vec![],
            vec![
                anywhere(1, 0, b"\x01ADWARE\x02"),
                anywhere(0, 0, b"\x03TROJAN\x04"),
            ],
        );
        let matcher = Matcher::new(Definitions::parse(&bytes).unwrap());
        let report = scan_file(
            &matcher,
            &mut SliceReader::new(&file, 50),
            TestHash::default(),
            &mut buf,
        )
        .unwrap();
        assert_eq!(report.pattern_detection, Some("Trojan.Test"));
        assert_eq!(report.unwanted_detection, Some("PUP.Adware.Test"));
        assert_eq!(
            report.finding(Allowance::None, false),
            Finding::Malware {
                detection: "Trojan.Test",
                sure: false
            }
        );
    }

    #[test]
    fn an_exact_unwanted_app_match_is_never_sure_malware() {
        let file = sample_file(2_000);
        let bytes = named_defs(
            vec![HashEntry {
                sha256: test_hash(&file),
                name_index: 1,
                flags: 1,
            }],
            vec![],
        );
        let matcher = Matcher::new(Definitions::parse(&bytes).unwrap());
        let mut buf = [0u8; 256];
        let report = scan_file(
            &matcher,
            &mut SliceReader::new(&file, 99),
            TestHash::default(),
            &mut buf,
        )
        .unwrap();
        assert_eq!(
            report.finding(Allowance::None, true),
            Finding::Unwanted {
                detection: "PUP.Adware.Test"
            }
        );

        let bytes = named_defs(
            vec![HashEntry {
                sha256: test_hash(&file),
                name_index: 0,
                flags: 1,
            }],
            vec![],
        );
        let matcher = Matcher::new(Definitions::parse(&bytes).unwrap());
        let report = scan_file(
            &matcher,
            &mut SliceReader::new(&file, 99),
            TestHash::default(),
            &mut buf,
        )
        .unwrap();
        assert_eq!(
            report.finding(Allowance::None, false),
            Finding::Malware {
                detection: "Trojan.Test",
                sure: true
            }
        );
        assert_eq!(
            report.finding(Allowance::AllowedDespite("Trojan.Test"), true),
            Finding::Clean
        );
    }

    #[test]
    fn read_errors_and_small_buffers_are_refused() {
        let bytes = defs_file(vec![], vec![]);
        let matcher = Matcher::new(Definitions::parse(&bytes).unwrap());
        let mut small = [0u8; MIN_BUFFER_SIZE - 1];
        assert_eq!(
            scan_file(
                &matcher,
                &mut FailingReader { good_reads: 5 },
                TestHash::default(),
                &mut small
            ),
            Err(ScanError::BufferTooSmall)
        );
        let mut buf = [0u8; 128];
        for good_reads in [0, 1, 20] {
            assert_eq!(
                scan_file(
                    &matcher,
                    &mut FailingReader { good_reads },
                    TestHash::default(),
                    &mut buf
                ),
                Err(ScanError::Read("disk error"))
            );
        }
    }

    #[test]
    fn same_result_as_matcher_on_whole_file_for_random_files() {
        let mut seed: u64 = 0x9e37_79b9_7f4a_7c15;
        let mut next = move || {
            seed ^= seed << 7;
            seed ^= seed >> 9;
            seed
        };
        let patterns = vec![
            anywhere(1, 0, b"\x10\x20\x21\x22"),
            anywhere(1, 0, b"\x30\x31\x32\x33\x34"),
            anywhere(2, 1, b"\x40\x41\x42\x43"),
        ];
        let bytes = defs_file(vec![], patterns);
        let matcher = Matcher::new(Definitions::parse(&bytes).unwrap());
        for _ in 0..200 {
            let len = (next() % 3_000) as usize;
            let mut file: Vec<u8> = (0..len).map(|_| (next() % 80) as u8).collect();
            if len >= 4 && next() % 2 == 0 {
                file[..4].copy_from_slice(b"\x7fELF");
            }
            for _ in 0..(next() % 3) {
                if len >= 4 {
                    let at = (next() as usize) % (len - 3);
                    file[at..at + 4].copy_from_slice(b"\x40\x41\x42\x43");
                }
            }
            let mut whole = matcher.start(detect_kind(&file));
            whole.feed(&file);
            let step = 1 + (next() % 200) as usize;
            let mut buf = vec![0u8; MIN_BUFFER_SIZE + (next() % 300) as usize];
            let report = scan_file(
                &matcher,
                &mut SliceReader::new(&file, step),
                TestHash::default(),
                &mut buf,
            )
            .unwrap();
            assert_eq!(report.pattern_hit, whole.result());
            assert_eq!(report.sha256, test_hash(&file));
            assert_eq!(report.size, len as u64);
        }
    }
}
