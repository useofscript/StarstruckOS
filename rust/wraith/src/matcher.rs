//! Streaming pattern matcher (`docs/security/WRAITH.md` sections 3.3 and 8).
//!
//! The scanner reads a file once, in pieces of any size, and feeds each
//! piece to a [`Scan`]. The scan keeps only the last 63 bytes of the
//! previous piece, so a pattern that crosses a piece boundary is still
//! found. Memory use is fixed: it does not grow with the file's size or
//! with the number of patterns.
//!
//! Each start position is checked against a pattern exactly once, at the
//! moment all of that pattern's bytes are available. In "window" terms
//! (the kept tail followed by the new piece), a pattern of length `len`
//! starting at window position `s` is checked when
//! `tail_len < s + len <= window_len`: its last byte is new, and all its
//! bytes are present.
//!
//! For speed, "anywhere" patterns are found through a 65,536-bit filter of
//! their first two bytes (8 KiB) and a jump table into the pattern table,
//! which the definitions format keeps sorted by first byte. On ordinary
//! data almost every position is rejected by one bit test. Anchored patterns are
//! sorted by offset, so only those whose bytes fall in the window are
//! looked at.

use crate::category::{Category, category};
use crate::definitions::{Anchor, Definitions, FileKind, MAX_PATTERN_LEN};

/// Bytes kept from one piece to the next.
pub const TAIL_SIZE: usize = MAX_PATTERN_LEN - 1;

/// A pattern found in a file.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PatternHit {
    /// Index into the definitions' pattern table.
    pub pattern_index: usize,
    /// Detection family, for [`Definitions::name`].
    pub name_index: u32,
    /// Where the pattern starts, in bytes from the start of the file.
    pub offset: u64,
}

/// Guesses what kind of file this is from its first bytes, so patterns for
/// other kinds can be skipped. Unknown files only get [`FileKind::Any`]
/// patterns.
pub fn detect_kind(first_bytes: &[u8]) -> Option<FileKind> {
    if first_bytes.starts_with(b"\x7fELF") {
        Some(FileKind::Elf)
    } else if first_bytes.starts_with(b"MZ") {
        Some(FileKind::Pe)
    } else if first_bytes.starts_with(b"#!") {
        Some(FileKind::Script)
    } else {
        None
    }
}

/// Lookup tables built once per definitions file: about 8.5 KiB.
#[derive(Clone, Debug)]
pub struct Matcher<'a> {
    defs: Definitions<'a>,
    /// Bit `b0 * 256 + b1` is set when some "anywhere" pattern starts with
    /// bytes `b0, b1`.
    first_two: [u64; 1024],
    /// "Anywhere" patterns starting with byte `b` are at table indexes
    /// `jump[b]..jump[b + 1]`.
    jump: [u16; 257],
    /// "Anywhere" patterns come first in the table; anchored ones follow.
    anywhere_count: usize,
}

impl<'a> Matcher<'a> {
    pub fn new(defs: Definitions<'a>) -> Self {
        let count = defs.pattern_count();
        let mut anywhere_count = 0;
        while anywhere_count < count {
            match defs.pattern(anywhere_count) {
                Some(p) if p.anchor == Anchor::Anywhere => anywhere_count += 1,
                _ => break,
            }
        }

        let mut first_two = [0u64; 1024];
        let mut jump = [0u16; 257];
        // Counting pass, then prefix sums. The table is sorted by first
        // byte (checked by `Definitions::parse`), so the ranges are exact.
        for index in 0..anywhere_count {
            if let Some(p) = defs.pattern(index) {
                let b = p.bytes[0] as usize;
                let pair = b * 256 + p.bytes[1] as usize;
                first_two[pair / 64] |= 1 << (pair % 64);
                jump[b + 1] += 1;
            }
        }
        for b in 0..256 {
            jump[b + 1] += jump[b];
        }

        Self {
            defs,
            first_two,
            jump,
            anywhere_count,
        }
    }

    pub fn definitions(&self) -> &Definitions<'a> {
        &self.defs
    }

    /// Starts scanning one file. `kind` comes from [`detect_kind`]; `None`
    /// means only kind-independent patterns apply.
    pub fn start(&self, kind: Option<FileKind>) -> Scan<'_, 'a> {
        Scan {
            matcher: self,
            kind,
            tail: [0; TAIL_SIZE],
            tail_len: 0,
            consumed: 0,
            hit: None,
            unwanted_hit: None,
        }
    }

    #[inline]
    fn start_possible(&self, b0: u8, b1: u8) -> bool {
        let pair = (b0 as usize) * 256 + b1 as usize;
        self.first_two[pair / 64] & (1 << (pair % 64)) != 0
    }

    /// The first anchored pattern whose offset is at least `offset`.
    fn first_anchored_at_or_after(&self, offset: u64) -> usize {
        let mut low = self.anywhere_count;
        let mut high = self.defs.pattern_count();
        while low < high {
            let mid = low + (high - low) / 2;
            let at = match self.defs.pattern(mid).map(|p| p.anchor) {
                Some(Anchor::AtOffset(o)) => u64::from(o),
                _ => u64::MAX,
            };
            if at < offset {
                low = mid + 1;
            } else {
                high = mid;
            }
        }
        low
    }
}

/// Whether a pattern's detection is an unwanted app (`PUP.` name). An
/// unreadable name counts as malware, the stricter choice.
fn is_unwanted(defs: &Definitions<'_>, name_index: u32) -> bool {
    defs.name(name_index)
        .is_some_and(|name| category(name) == Category::Unwanted)
}

/// One file being scanned. Fixed size: 63 tail bytes plus a few counters.
#[derive(Debug)]
pub struct Scan<'m, 'a> {
    matcher: &'m Matcher<'a>,
    kind: Option<FileKind>,
    tail: [u8; TAIL_SIZE],
    tail_len: usize,
    consumed: u64,
    /// The first malware pattern found; the scan stops there.
    hit: Option<PatternHit>,
    /// The first unwanted-app (PUP) pattern found; the scan goes on looking
    /// for malware after it, because malware wins.
    unwanted_hit: Option<PatternHit>,
}

/// The tail of the previous piece followed by the new piece, without
/// copying either.
struct Window<'s> {
    tail: &'s [u8],
    chunk: &'s [u8],
}

impl Window<'_> {
    fn len(&self) -> usize {
        self.tail.len() + self.chunk.len()
    }

    fn byte(&self, at: usize) -> u8 {
        if at < self.tail.len() {
            self.tail[at]
        } else {
            self.chunk[at - self.tail.len()]
        }
    }

    /// Whether `pattern` is at window position `start`. The caller makes
    /// sure it fits.
    fn matches(&self, start: usize, pattern: &[u8]) -> bool {
        let tail_len = self.tail.len();
        if start >= tail_len {
            let s = start - tail_len;
            return &self.chunk[s..s + pattern.len()] == pattern;
        }
        let in_tail = (tail_len - start).min(pattern.len());
        self.tail[start..start + in_tail] == pattern[..in_tail]
            && self.chunk[..pattern.len() - in_tail] == pattern[in_tail..]
    }
}

impl Scan<'_, '_> {
    fn kind_applies(&self, kind: FileKind) -> bool {
        kind == FileKind::Any || Some(kind) == self.kind
    }

    /// Scans the next piece of the file. Returns the hit as soon as one is
    /// found; after that, further pieces are ignored and the same hit is
    /// returned. Pieces may be any size, including empty.
    pub fn feed(&mut self, chunk: &[u8]) -> Option<PatternHit> {
        if self.hit.is_some() {
            self.consumed += chunk.len() as u64;
            return self.hit;
        }
        let window = Window {
            tail: &self.tail[..self.tail_len],
            chunk,
        };
        let window_len = window.len();
        let window_base = self.consumed - self.tail_len as u64;
        let tail_len = self.tail_len;
        let defs = self.matcher.definitions();

        // A pattern at window position `s` is checked here exactly when
        // its last byte is new and all of it is present.
        let due = |s: usize, len: usize| s + len > tail_len && s + len <= window_len;

        let mut hit = None;
        let mut unwanted_hit = self.unwanted_hit;
        // Every pattern is at least 4 bytes, so a start needs at least two
        // bytes after it to be due; the last position can be skipped.
        let starts = window_len.saturating_sub(1);
        let mut s = 0;
        while s < starts && hit.is_none() {
            let (b0, b1) = if s + 1 < tail_len {
                (window.tail[s], window.tail[s + 1])
            } else if s >= tail_len {
                // Fast path: both bytes in the new piece.
                let c = s - tail_len;
                (chunk[c], chunk[c + 1])
            } else {
                (window.byte(s), window.byte(s + 1))
            };
            if self.matcher.start_possible(b0, b1) {
                let from = self.matcher.jump[b0 as usize] as usize;
                let to = self.matcher.jump[b0 as usize + 1] as usize;
                for index in from..to {
                    let Some(p) = defs.pattern(index) else {
                        continue;
                    };
                    if p.bytes[1] == b1
                        && due(s, p.bytes.len())
                        && self.kind_applies(p.kind)
                        && window.matches(s, p.bytes)
                    {
                        let found = PatternHit {
                            pattern_index: index,
                            name_index: p.name_index,
                            offset: window_base + s as u64,
                        };
                        if is_unwanted(defs, p.name_index) {
                            unwanted_hit = unwanted_hit.or(Some(found));
                            continue;
                        }
                        hit = Some(found);
                        break;
                    }
                }
            }
            s += 1;
        }

        if hit.is_none() {
            let window_end = window_base + window_len as u64;
            let mut index = self.matcher.first_anchored_at_or_after(window_base);
            while let Some(p) = defs.pattern(index) {
                let Anchor::AtOffset(offset) = p.anchor else {
                    break;
                };
                let offset = u64::from(offset);
                if offset >= window_end {
                    break;
                }
                let s = (offset - window_base) as usize;
                if due(s, p.bytes.len()) && self.kind_applies(p.kind) && window.matches(s, p.bytes)
                {
                    let found = PatternHit {
                        pattern_index: index,
                        name_index: p.name_index,
                        offset,
                    };
                    if is_unwanted(defs, p.name_index) {
                        unwanted_hit = unwanted_hit.or(Some(found));
                    } else {
                        hit = Some(found);
                        break;
                    }
                }
                index += 1;
            }
        }

        // Keep the last bytes of the window for the next piece.
        let keep = window_len.min(TAIL_SIZE);
        let mut next_tail = [0u8; TAIL_SIZE];
        for (i, slot) in next_tail.iter_mut().enumerate().take(keep) {
            *slot = window.byte(window_len - keep + i);
        }
        self.tail = next_tail;
        self.tail_len = keep;
        self.consumed += chunk.len() as u64;
        self.hit = hit;
        self.unwanted_hit = unwanted_hit;
        hit
    }

    /// The first malware hit, if one was found so far.
    pub fn result(&self) -> Option<PatternHit> {
        self.hit
    }

    /// The first unwanted-app (PUP) hit, if one was found so far.
    pub fn unwanted_result(&self) -> Option<PatternHit> {
        self.unwanted_hit
    }

    /// How many bytes have been fed so far.
    pub fn bytes_scanned(&self) -> u64 {
        self.consumed
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::definitions::builder::{Builder, PatternEntry};
    use std::vec;
    use std::vec::Vec;

    struct Rng(u64);
    impl Rng {
        fn next(&mut self) -> u64 {
            self.0 ^= self.0 >> 12;
            self.0 ^= self.0 << 25;
            self.0 ^= self.0 >> 27;
            self.0.wrapping_mul(0x2545_f491_4f6c_dd1d)
        }
        fn below(&mut self, n: usize) -> usize {
            (self.next() % n as u64) as usize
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

    fn anchored(name_index: u32, kind: u8, offset: u32, bytes: &[u8]) -> PatternEntry {
        PatternEntry {
            name_index,
            kind,
            anchor: 1,
            offset,
            bytes: bytes.to_vec(),
        }
    }

    fn build(patterns: Vec<PatternEntry>) -> Vec<u8> {
        Builder {
            definitions_version: 1,
            names: vec![b"Test.One".to_vec(), b"Test.Two".to_vec()],
            patterns,
            ..Builder::default()
        }
        .sorted()
        .build()
    }

    /// Feeds `data` in pieces of the given sizes (cycling).
    fn scan_in_pieces(
        m: &Matcher<'_>,
        kind: Option<FileKind>,
        data: &[u8],
        sizes: &[usize],
    ) -> Option<PatternHit> {
        let mut scan = m.start(kind);
        let mut at = 0;
        let mut i = 0;
        while at < data.len() {
            let n = sizes[i % sizes.len()].min(data.len() - at);
            scan.feed(&data[at..at + n]);
            at += n;
            i += 1;
        }
        assert_eq!(scan.bytes_scanned(), data.len() as u64);
        scan.result()
    }

    /// Plain whole-file search, as the reference.
    fn naive_any(defs: &Definitions<'_>, kind: Option<FileKind>, data: &[u8]) -> bool {
        naive_where(defs, kind, data, |_| true)
    }

    /// Plain whole-file search over the patterns whose name passes `keep`.
    fn naive_where(
        defs: &Definitions<'_>,
        kind: Option<FileKind>,
        data: &[u8],
        keep: impl Fn(&str) -> bool,
    ) -> bool {
        (0..defs.pattern_count()).any(|i| {
            let p = defs.pattern(i).unwrap();
            if !keep(defs.name(p.name_index).unwrap()) {
                return false;
            }
            if p.kind != FileKind::Any && Some(p.kind) != kind {
                return false;
            }
            match p.anchor {
                Anchor::Anywhere => data.windows(p.bytes.len()).any(|w| w == p.bytes),
                Anchor::AtOffset(o) => {
                    let o = o as usize;
                    data.len() >= o + p.bytes.len() && &data[o..o + p.bytes.len()] == p.bytes
                }
            }
        })
    }

    fn assert_hit_is_real(defs: &Definitions<'_>, data: &[u8], hit: PatternHit) {
        let p = defs.pattern(hit.pattern_index).unwrap();
        let o = hit.offset as usize;
        assert_eq!(&data[o..o + p.bytes.len()], p.bytes);
        assert_eq!(hit.name_index, p.name_index);
        if let Anchor::AtOffset(at) = p.anchor {
            assert_eq!(hit.offset, u64::from(at));
        }
    }

    #[test]
    fn finds_pattern_in_one_piece() {
        let file = build(vec![anywhere(0, 0, b"EVILCODE")]);
        let defs = Definitions::parse(&file).unwrap();
        let m = Matcher::new(defs);
        let hit = scan_in_pieces(&m, None, b"hello EVILCODE world", &[1000]).unwrap();
        assert_eq!(hit.offset, 6);
        assert_eq!(defs.name(hit.name_index), Some("Test.One"));
        assert_eq!(
            scan_in_pieces(&m, None, b"hello EVILCOD world", &[1000]),
            None
        );
    }

    #[test]
    fn finds_pattern_across_every_split() {
        let file = build(vec![anywhere(0, 0, b"EVILCODE")]);
        let m = Matcher::new(Definitions::parse(&file).unwrap());
        let data = b"..........EVILCODE..........";
        for split in 0..=data.len() {
            let mut scan = m.start(None);
            scan.feed(&data[..split]);
            scan.feed(&data[split..]);
            assert_eq!(scan.result().map(|h| h.offset), Some(10), "split {split}");
        }
        // One byte at a time.
        assert_eq!(
            scan_in_pieces(&m, None, data, &[1]).map(|h| h.offset),
            Some(10)
        );
    }

    #[test]
    fn longest_pattern_across_tiny_pieces() {
        let long: Vec<u8> = (0..64u8)
            .map(|i| i.wrapping_mul(7).wrapping_add(1))
            .collect();
        let file = build(vec![anywhere(1, 0, &long)]);
        let m = Matcher::new(Definitions::parse(&file).unwrap());
        let mut data = vec![0u8; 300];
        data[200..264].copy_from_slice(&long);
        for sizes in [[1usize, 1], [3, 5], [63, 1], [64, 64], [65, 2]] {
            assert_eq!(
                scan_in_pieces(&m, None, &data, &sizes).map(|h| h.offset),
                Some(200)
            );
        }
        // At the very start and at the very end.
        assert_eq!(
            scan_in_pieces(&m, None, &long, &[7]).map(|h| h.offset),
            Some(0)
        );
        let mut end = vec![9u8; 100];
        end.extend_from_slice(&long);
        assert_eq!(
            scan_in_pieces(&m, None, &end, &[13]).map(|h| h.offset),
            Some(100)
        );
        // One byte short is not a match.
        assert_eq!(scan_in_pieces(&m, None, &long[..63], &[1]), None);
    }

    #[test]
    fn anchored_patterns_match_only_at_their_offset() {
        let file = build(vec![anchored(0, 0, 100, b"\xde\xad\xbe\xef")]);
        let m = Matcher::new(Definitions::parse(&file).unwrap());
        let mut data = vec![0u8; 200];
        data[100..104].copy_from_slice(b"\xde\xad\xbe\xef");
        for sizes in [[1usize, 1], [99, 2], [101, 50], [102, 1], [500, 1]] {
            assert_eq!(
                scan_in_pieces(&m, None, &data, &sizes).map(|h| h.offset),
                Some(100)
            );
        }
        let mut moved = vec![0u8; 200];
        moved[101..105].copy_from_slice(b"\xde\xad\xbe\xef");
        assert_eq!(scan_in_pieces(&m, None, &moved, &[17]), None);
        // File ends inside the pattern.
        assert_eq!(scan_in_pieces(&m, None, &data[..103], &[10]), None);
    }

    #[test]
    fn kind_filter() {
        let file = build(vec![
            anywhere(0, 1, b"ELFONLY!"),
            anywhere(1, 2, b"PEONLY!!"),
            anywhere(1, 0, b"ANYKIND!"),
        ]);
        let m = Matcher::new(Definitions::parse(&file).unwrap());
        let elf = b"\x7fELF....ELFONLY!PEONLY!!";
        let pe = b"MZ......ELFONLY!PEONLY!!";
        assert_eq!(detect_kind(elf), Some(FileKind::Elf));
        assert_eq!(detect_kind(pe), Some(FileKind::Pe));
        assert_eq!(detect_kind(b"#!/bin/sh"), Some(FileKind::Script));
        assert_eq!(detect_kind(b"plain"), None);
        assert_eq!(detect_kind(b""), None);

        let hit = scan_in_pieces(&m, detect_kind(elf), elf, &[5]).unwrap();
        assert_eq!(hit.offset, 8);
        let hit = scan_in_pieces(&m, detect_kind(pe), pe, &[5]).unwrap();
        assert_eq!(hit.offset, 16);
        // Unknown kind: only "any" patterns.
        assert_eq!(scan_in_pieces(&m, None, b"ELFONLY!PEONLY!!", &[3]), None);
        assert!(scan_in_pieces(&m, None, b"xxANYKIND!", &[3]).is_some());
    }

    #[test]
    fn stops_after_first_hit() {
        let file = build(vec![
            anywhere(0, 0, b"FIRST!!!"),
            anywhere(1, 0, b"SECOND!!"),
        ]);
        let m = Matcher::new(Definitions::parse(&file).unwrap());
        let mut scan = m.start(None);
        let first = scan.feed(b"..FIRST!!!..").unwrap();
        assert_eq!(scan.feed(b"SECOND!!"), Some(first));
        assert_eq!(scan.result(), Some(first));
    }

    #[test]
    fn empty_definitions_and_empty_pieces() {
        let file = build(vec![]);
        let m = Matcher::new(Definitions::parse(&file).unwrap());
        let mut scan = m.start(None);
        assert_eq!(scan.feed(&[]), None);
        assert_eq!(scan.feed(&[0u8; 1000]), None);
        assert_eq!(scan.feed(&[]), None);
        assert_eq!(scan.bytes_scanned(), 1000);
    }

    #[test]
    fn many_patterns_sharing_first_bytes() {
        let mut patterns = Vec::new();
        for i in 0..50u8 {
            patterns.push(anywhere(0, 0, &[b'Q', i, b'Q', i, 0xaa]));
        }
        let file = build(patterns);
        let defs = Definitions::parse(&file).unwrap();
        let m = Matcher::new(defs);
        let data = b"QQQQ\x01Q\x01Q\x01\xaaQQ";
        let hit = scan_in_pieces(&m, None, data, &[2]).unwrap();
        assert_eq!(hit.offset, 5);
        assert_hit_is_real(&defs, data, hit);
    }

    fn build_named(patterns: Vec<PatternEntry>) -> Vec<u8> {
        Builder {
            definitions_version: 1,
            names: vec![b"Trojan.One".to_vec(), b"PUP.Adware.Two".to_vec()],
            patterns,
            ..Builder::default()
        }
        .sorted()
        .build()
    }

    #[test]
    fn an_unwanted_app_pattern_does_not_stop_the_search_for_malware() {
        let file = build_named(vec![
            anywhere(1, 0, b"ADWARE!!"),
            anywhere(0, 0, b"EVILCODE"),
        ]);
        let m = Matcher::new(Definitions::parse(&file).unwrap());
        let data = b"....ADWARE!!........EVILCODE....ADWARE!!";
        for size in [1, 3, 7, data.len()] {
            let mut scan = m.start(None);
            for piece in data.chunks(size) {
                scan.feed(piece);
            }
            let malware = scan.result().unwrap();
            assert_eq!((malware.name_index, malware.offset), (0, 20));
            let unwanted = scan.unwanted_result().unwrap();
            assert_eq!((unwanted.name_index, unwanted.offset), (1, 4));
        }

        // Only an unwanted pattern: no malware hit, the scan reads to the end.
        let data = b"....ADWARE!!....";
        let mut scan = m.start(None);
        assert_eq!(scan.feed(data), None);
        assert_eq!(scan.result(), None);
        assert_eq!(scan.unwanted_result().map(|h| h.offset), Some(4));

        // Anchored unwanted patterns count the same way.
        let file = build_named(vec![anchored(1, 0, 2, b"TOOLBAR!")]);
        let m = Matcher::new(Definitions::parse(&file).unwrap());
        let mut scan = m.start(None);
        scan.feed(b"..TOOLBAR!..");
        assert_eq!(scan.result(), None);
        assert_eq!(scan.unwanted_result().map(|h| h.offset), Some(2));
    }

    #[test]
    fn categories_agree_with_naive_search_on_random_input() {
        let mut rng = Rng(0x0dd5_eed5_0000_0042);
        for round in 0..300 {
            let alphabet = 2 + rng.below(3) as u8;
            let mut patterns = Vec::new();
            for _ in 0..(1 + rng.below(10)) {
                let len = 4 + rng.below(6);
                let bytes: Vec<u8> = (0..len)
                    .map(|_| rng.below(alphabet as usize) as u8)
                    .collect();
                let name = rng.below(2) as u32;
                if rng.below(3) == 0 {
                    patterns.push(anchored(name, 0, rng.below(300) as u32, &bytes));
                } else {
                    patterns.push(anywhere(name, 0, &bytes));
                }
            }
            let file = build_named(patterns);
            let defs = Definitions::parse(&file).unwrap();
            let m = Matcher::new(defs);
            let len = rng.below(400);
            let data: Vec<u8> = (0..len)
                .map(|_| rng.below(alphabet as usize) as u8)
                .collect();
            let want_malware = naive_where(&defs, None, &data, |n| !n.starts_with("PUP."));
            for size in [1, 1 + rng.below(70), len.max(1)] {
                let mut scan = m.start(None);
                for piece in data.chunks(size) {
                    scan.feed(piece);
                }
                assert_eq!(scan.result().is_some(), want_malware, "round {round}");
                if let Some(hit) = scan.result() {
                    assert_hit_is_real(&defs, &data, hit);
                    assert_eq!(hit.name_index, 0);
                }
                if let Some(hit) = scan.unwanted_result() {
                    assert_hit_is_real(&defs, &data, hit);
                    assert_eq!(hit.name_index, 1);
                }
                // When no malware stops the scan early, every unwanted
                // pattern in the file is noticed.
                if !want_malware {
                    let want_unwanted = naive_where(&defs, None, &data, |n| n.starts_with("PUP."));
                    assert_eq!(
                        scan.unwanted_result().is_some(),
                        want_unwanted,
                        "round {round}"
                    );
                }
            }
        }
    }

    #[test]
    fn agrees_with_naive_search_on_random_input() {
        let mut rng = Rng(0xa11c_e5ee_d000_0001);
        for round in 0..300 {
            // Small alphabet so random data hits partial matches often.
            let alphabet = 2 + rng.below(4) as u8;
            let mut patterns = Vec::new();
            for _ in 0..(1 + rng.below(12)) {
                let len = 4 + rng.below(8);
                let bytes: Vec<u8> = (0..len)
                    .map(|_| rng.below(alphabet as usize) as u8)
                    .collect();
                let kind = [0u8, 0, 1, 2][rng.below(4)];
                if rng.below(3) == 0 {
                    patterns.push(anchored(
                        rng.below(2) as u32,
                        kind,
                        rng.below(400) as u32,
                        &bytes,
                    ));
                } else {
                    patterns.push(anywhere(rng.below(2) as u32, kind, &bytes));
                }
            }
            let file = build(patterns);
            let defs = Definitions::parse(&file).unwrap();
            let m = Matcher::new(defs);
            let len = rng.below(500);
            let mut data: Vec<u8> = (0..len)
                .map(|_| rng.below(alphabet as usize) as u8)
                .collect();
            // Sometimes plant a pattern on purpose.
            if len > 20 && rng.below(2) == 0 {
                let p = defs.pattern(rng.below(defs.pattern_count())).unwrap();
                let at = match p.anchor {
                    Anchor::AtOffset(o) => o as usize,
                    Anchor::Anywhere => rng.below(len),
                };
                if at + p.bytes.len() <= len {
                    data[at..at + p.bytes.len()].copy_from_slice(p.bytes);
                }
            }
            let kind = [None, Some(FileKind::Elf), Some(FileKind::Pe)][rng.below(3)];
            let expected = naive_any(&defs, kind, &data);
            for sizes in [
                vec![len.max(1)],
                vec![1],
                vec![1 + rng.below(70), 1 + rng.below(70)],
            ] {
                let got = scan_in_pieces(&m, kind, &data, &sizes);
                assert_eq!(got.is_some(), expected, "round {round} sizes {sizes:?}");
                if let Some(hit) = got {
                    assert_hit_is_real(&defs, &data, hit);
                }
            }
        }
    }
}
