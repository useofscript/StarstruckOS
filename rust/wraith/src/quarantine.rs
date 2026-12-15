//! Quarantine records (`docs/security/WRAITH.md` section 6).
//!
//! A quarantined file is stored in WRAITH's own area as a 512-byte record
//! header followed by the file's bytes, XOR-masked so other scanners and
//! indexers do not trip over them. The mask is **not** encryption and does
//! not claim to be; the quarantine area's protection comes from the
//! kernel's access rules (only WRAITH can read it, nothing can run it).
//!
//! The header says where the file came from and why it was caught, so the
//! Protection screen can list it and restore can put it back. It carries a
//! CRC-32 to catch damage; it is not a security check, because only WRAITH
//! can write the area.
//!
//! Layout (all integers little-endian):
//!
//! | Offset | Size | Field |
//! |---|---|---|
//! | 0 | 4 | magic `SSWQ` |
//! | 4 | 2 | format version (1) |
//! | 6 | 2 | header size (512) |
//! | 8 | 8 | quarantined at (seconds since 1970) |
//! | 16 | 8 | original size in bytes |
//! | 24 | 32 | SHA-256 of the original file |
//! | 56 | 8 | definitions version that caught it |
//! | 64 | 4 | owner's user ID |
//! | 68 | 4 | flags (bit 0: exact high-confidence match) |
//! | 72 | 48 | detection name, NUL-padded |
//! | 120 | 2 | original path length |
//! | 122 | 6 | reserved, zero |
//! | 128 | 380 | original path, UTF-8, zero-padded |
//! | 508 | 4 | CRC-32 of bytes 0 to 507 |

use crate::definitions::{NAME_RECORD_SIZE, SHA256_SIZE, is_valid_name};

pub const MAGIC: [u8; 4] = *b"SSWQ";
pub const FORMAT_VERSION: u16 = 1;
pub const HEADER_SIZE: usize = 512;
/// Longest original path that fits in the header.
pub const MAX_PATH_LEN: usize = 380;
/// Record flag: the file matched an exact, high-confidence hash, so
/// restoring it needs the owner's password.
pub const FLAG_HIGH_CONFIDENCE: u32 = 1;
const FLAGS_KNOWN: u32 = FLAG_HIGH_CONFIDENCE;

const O_VERSION: usize = 4;
const O_HEADER_SIZE: usize = 6;
const O_QUARANTINED_AT: usize = 8;
const O_SIZE: usize = 16;
const O_SHA256: usize = 24;
const O_DEFS_VERSION: usize = 56;
const O_OWNER: usize = 64;
const O_FLAGS: usize = 68;
const O_NAME: usize = 72;
const O_PATH_LEN: usize = 120;
const O_RESERVED: usize = 122;
const O_PATH: usize = 128;
const O_CRC: usize = 508;

/// The fixed mask key: 16 bytes, repeated. Chosen to turn common file
/// signatures (ELF, MZ, `#!`) into bytes no scanner treats as a program.
const MASK: [u8; 16] = [
    0x5a, 0xc3, 0x96, 0x3c, 0xa5, 0x69, 0xf0, 0x0f, 0x87, 0x78, 0xe1, 0x1e, 0xd2, 0x2d, 0xb4, 0x4b,
];

/// Masks or unmasks (the operation is its own inverse) a piece of a file's
/// bytes. `file_offset` is where `bytes` starts in the original file, so a
/// file can be masked in pieces of any size.
pub fn mask_in_place(bytes: &mut [u8], file_offset: u64) {
    for (i, byte) in bytes.iter_mut().enumerate() {
        let at = file_offset.wrapping_add(i as u64);
        *byte ^= MASK[(at % MASK.len() as u64) as usize];
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum QuarantineError {
    TooSmall,
    Magic,
    FormatVersion,
    HeaderSize,
    /// The CRC does not match: the header is damaged.
    Checksum,
    Reserved,
    Flags,
    Name,
    /// Path empty, too long, not absolute, not UTF-8, or has `.`, `..` or
    /// empty components.
    Path,
}

/// One quarantine record header. Text fields borrow from the bytes they
/// were read from (or from the caller, when writing).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct QuarantineRecord<'a> {
    pub quarantined_at: u64,
    pub original_size: u64,
    pub sha256: [u8; SHA256_SIZE],
    pub definitions_version: u64,
    pub owner_uid: u32,
    pub high_confidence: bool,
    pub detection: &'a str,
    pub original_path: &'a str,
}

/// CRC-32 (IEEE 802.3, reflected), the same as `crc32` in the kernel's
/// `setup_state.rs` and `starstruck_boot_state_crc32` in C.
pub fn crc32(bytes: &[u8]) -> u32 {
    let mut crc = 0xFFFF_FFFFu32;
    for &byte in bytes {
        crc ^= u32::from(byte);
        for _ in 0..8 {
            let mask = (crc & 1).wrapping_neg();
            crc = (crc >> 1) ^ (0xEDB8_8320 & mask);
        }
    }
    !crc
}

fn u16_at(data: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes([data[offset], data[offset + 1]])
}

fn u32_at(data: &[u8], offset: usize) -> u32 {
    let mut raw = [0u8; 4];
    raw.copy_from_slice(&data[offset..offset + 4]);
    u32::from_le_bytes(raw)
}

fn u64_at(data: &[u8], offset: usize) -> u64 {
    let mut raw = [0u8; 8];
    raw.copy_from_slice(&data[offset..offset + 8]);
    u64::from_le_bytes(raw)
}

/// An absolute path with no empty, `.` or `..` components and no NUL, so
/// restore can never be steered outside the place the file came from.
pub fn is_valid_path(path: &str) -> bool {
    if path.is_empty() || path.len() > MAX_PATH_LEN || !path.starts_with('/') || path.len() == 1 {
        return false;
    }
    if path.bytes().any(|b| b == 0) {
        return false;
    }
    path[1..]
        .split('/')
        .all(|part| !part.is_empty() && part != "." && part != "..")
}

impl<'a> QuarantineRecord<'a> {
    /// Writes the 512-byte header. Refuses a record that would not read
    /// back.
    pub fn encode(&self, out: &mut [u8; HEADER_SIZE]) -> Result<(), QuarantineError> {
        if !is_valid_name(self.detection.as_bytes()) {
            return Err(QuarantineError::Name);
        }
        if !is_valid_path(self.original_path) {
            return Err(QuarantineError::Path);
        }
        *out = [0; HEADER_SIZE];
        out[..4].copy_from_slice(&MAGIC);
        out[O_VERSION..O_VERSION + 2].copy_from_slice(&FORMAT_VERSION.to_le_bytes());
        out[O_HEADER_SIZE..O_HEADER_SIZE + 2].copy_from_slice(&(HEADER_SIZE as u16).to_le_bytes());
        out[O_QUARANTINED_AT..O_QUARANTINED_AT + 8]
            .copy_from_slice(&self.quarantined_at.to_le_bytes());
        out[O_SIZE..O_SIZE + 8].copy_from_slice(&self.original_size.to_le_bytes());
        out[O_SHA256..O_SHA256 + SHA256_SIZE].copy_from_slice(&self.sha256);
        out[O_DEFS_VERSION..O_DEFS_VERSION + 8]
            .copy_from_slice(&self.definitions_version.to_le_bytes());
        out[O_OWNER..O_OWNER + 4].copy_from_slice(&self.owner_uid.to_le_bytes());
        let flags = if self.high_confidence {
            FLAG_HIGH_CONFIDENCE
        } else {
            0
        };
        out[O_FLAGS..O_FLAGS + 4].copy_from_slice(&flags.to_le_bytes());
        let name = self.detection.as_bytes();
        out[O_NAME..O_NAME + name.len()].copy_from_slice(name);
        let path = self.original_path.as_bytes();
        out[O_PATH_LEN..O_PATH_LEN + 2].copy_from_slice(&(path.len() as u16).to_le_bytes());
        out[O_PATH..O_PATH + path.len()].copy_from_slice(path);
        let crc = crc32(&out[..O_CRC]);
        out[O_CRC..].copy_from_slice(&crc.to_le_bytes());
        Ok(())
    }

    /// Reads and checks a header. Anything damaged or unexpected is
    /// refused; the Protection screen then shows the item as damaged
    /// instead of guessing where it came from.
    pub fn decode(data: &'a [u8]) -> Result<Self, QuarantineError> {
        if data.len() < HEADER_SIZE {
            return Err(QuarantineError::TooSmall);
        }
        let header = &data[..HEADER_SIZE];
        if header[..4] != MAGIC {
            return Err(QuarantineError::Magic);
        }
        if u16_at(header, O_VERSION) != FORMAT_VERSION {
            return Err(QuarantineError::FormatVersion);
        }
        if u16_at(header, O_HEADER_SIZE) as usize != HEADER_SIZE {
            return Err(QuarantineError::HeaderSize);
        }
        if crc32(&header[..O_CRC]) != u32_at(header, O_CRC) {
            return Err(QuarantineError::Checksum);
        }
        if header[O_RESERVED..O_PATH].iter().any(|&b| b != 0) {
            return Err(QuarantineError::Reserved);
        }
        let flags = u32_at(header, O_FLAGS);
        if flags & !FLAGS_KNOWN != 0 {
            return Err(QuarantineError::Flags);
        }

        let name_field = &header[O_NAME..O_NAME + NAME_RECORD_SIZE];
        let name_len = name_field
            .iter()
            .position(|&b| b == 0)
            .ok_or(QuarantineError::Name)?;
        if !is_valid_name(&name_field[..name_len]) || name_field[name_len..].iter().any(|&b| b != 0)
        {
            return Err(QuarantineError::Name);
        }

        let path_len = u16_at(header, O_PATH_LEN) as usize;
        if path_len > MAX_PATH_LEN {
            return Err(QuarantineError::Path);
        }
        let path_field = &header[O_PATH..O_PATH + MAX_PATH_LEN];
        if path_field[path_len..].iter().any(|&b| b != 0) {
            return Err(QuarantineError::Path);
        }
        let original_path =
            core::str::from_utf8(&path_field[..path_len]).map_err(|_| QuarantineError::Path)?;
        if !is_valid_path(original_path) {
            return Err(QuarantineError::Path);
        }

        let mut sha256 = [0u8; SHA256_SIZE];
        sha256.copy_from_slice(&header[O_SHA256..O_SHA256 + SHA256_SIZE]);
        Ok(Self {
            quarantined_at: u64_at(header, O_QUARANTINED_AT),
            original_size: u64_at(header, O_SIZE),
            sha256,
            definitions_version: u64_at(header, O_DEFS_VERSION),
            owner_uid: u32_at(header, O_OWNER),
            high_confidence: flags & FLAG_HIGH_CONFIDENCE != 0,
            // Checked above: printable ASCII.
            detection: core::str::from_utf8(&name_field[..name_len])
                .map_err(|_| QuarantineError::Name)?,
            original_path,
        })
    }

    /// What restoring this item needs from the owner (WRAITH.md section 7).
    pub fn restore_needs(&self) -> RestoreNeeds {
        if self.high_confidence {
            RestoreNeeds::Password
        } else {
            RestoreNeeds::Confirmation
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RestoreNeeds {
    /// A confirmation on the trusted path.
    Confirmation,
    /// Confirmation and the owner's password; the file then goes on the
    /// allow-list despite this detection.
    Password,
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::string::String;
    use std::vec::Vec;

    fn sample() -> QuarantineRecord<'static> {
        QuarantineRecord {
            quarantined_at: 1_797_300_000,
            original_size: 123_456,
            sha256: [0xab; 32],
            definitions_version: 42,
            owner_uid: 1000,
            high_confidence: true,
            detection: "Test.Trojan.Alpha",
            original_path: "/home/owner/Downloads/setup.exe",
        }
    }

    fn encoded(record: &QuarantineRecord<'_>) -> [u8; HEADER_SIZE] {
        let mut out = [0u8; HEADER_SIZE];
        record.encode(&mut out).unwrap();
        out
    }

    #[test]
    fn round_trip() {
        let bytes = encoded(&sample());
        assert_eq!(&bytes[..4], b"SSWQ");
        let back = QuarantineRecord::decode(&bytes).unwrap();
        assert_eq!(back, sample());
        assert_eq!(back.restore_needs(), RestoreNeeds::Password);

        let low = QuarantineRecord {
            high_confidence: false,
            ..sample()
        };
        let bytes = encoded(&low);
        let back = QuarantineRecord::decode(&bytes).unwrap();
        assert_eq!(back.restore_needs(), RestoreNeeds::Confirmation);

        // The masked file bytes follow the header; decode ignores them.
        let mut with_body = bytes.to_vec();
        with_body.extend_from_slice(&[1, 2, 3]);
        assert_eq!(QuarantineRecord::decode(&with_body).unwrap(), back);
    }

    #[test]
    fn longest_path_and_name_fit() {
        let mut path = String::from("/");
        while path.len() < MAX_PATH_LEN {
            path.push('a');
        }
        let name = "N".repeat(NAME_RECORD_SIZE - 1);
        let record = QuarantineRecord {
            original_path: &path,
            detection: &name,
            ..sample()
        };
        let bytes = encoded(&record);
        assert_eq!(QuarantineRecord::decode(&bytes).unwrap(), record);
        // Non-ASCII paths are fine (UTF-8).
        let record = QuarantineRecord {
            original_path: "/home/owner/Téléchargements/jeu.exe",
            ..sample()
        };
        assert_eq!(QuarantineRecord::decode(&encoded(&record)).unwrap(), record);
    }

    #[test]
    fn encode_refuses_bad_fields() {
        let mut out = [0u8; HEADER_SIZE];
        let too_long = String::from("/") + &"a".repeat(MAX_PATH_LEN);
        for path in [
            "",
            "/",
            "relative/file",
            "/home//owner",
            "/home/owner/",
            "/home/../etc/passwd",
            "/home/./owner",
            "/nul\0byte",
            too_long.as_str(),
        ] {
            let record = QuarantineRecord {
                original_path: path,
                ..sample()
            };
            assert_eq!(
                record.encode(&mut out),
                Err(QuarantineError::Path),
                "{path:?}"
            );
        }
        let long_name = "N".repeat(NAME_RECORD_SIZE);
        for name in ["", "Has Space", "Café", long_name.as_str()] {
            let record = QuarantineRecord {
                detection: name,
                ..sample()
            };
            assert_eq!(
                record.encode(&mut out),
                Err(QuarantineError::Name),
                "{name:?}"
            );
        }
    }

    #[test]
    fn decode_refuses_damage() {
        let good = encoded(&sample());
        assert_eq!(
            QuarantineRecord::decode(&good[..HEADER_SIZE - 1]),
            Err(QuarantineError::TooSmall)
        );
        // Any single changed byte is caught (by the CRC or a field rule).
        for at in 0..HEADER_SIZE {
            for bit in [0x01u8, 0x80] {
                let mut bad = good;
                bad[at] ^= bit;
                assert!(
                    QuarantineRecord::decode(&bad).is_err(),
                    "byte {at} bit {bit:#x}"
                );
            }
        }
    }

    /// Rewrites the CRC after an edit, to reach the field rules behind it.
    fn reseal(bytes: &mut [u8; HEADER_SIZE]) {
        let crc = crc32(&bytes[..O_CRC]);
        bytes[O_CRC..].copy_from_slice(&crc.to_le_bytes());
    }

    #[test]
    fn decode_field_rules_behind_the_crc() {
        let good = encoded(&sample());
        let check = |edit: &dyn Fn(&mut [u8; HEADER_SIZE]), expected| {
            let mut bad = good;
            edit(&mut bad);
            reseal(&mut bad);
            assert_eq!(QuarantineRecord::decode(&bad), Err(expected));
        };
        check(&|b| b[0] = b'X', QuarantineError::Magic);
        check(&|b| b[O_VERSION] = 2, QuarantineError::FormatVersion);
        check(&|b| b[O_HEADER_SIZE + 1] = 1, QuarantineError::HeaderSize);
        check(&|b| b[O_RESERVED + 5] = 1, QuarantineError::Reserved);
        check(&|b| b[O_FLAGS] = 2, QuarantineError::Flags);
        check(&|b| b[O_NAME] = b' ', QuarantineError::Name);
        check(
            &|b| b[O_NAME + NAME_RECORD_SIZE - 1] = b'x',
            QuarantineError::Name,
        );
        check(
            &|b| b[O_NAME..O_NAME + NAME_RECORD_SIZE].fill(b'A'),
            QuarantineError::Name,
        );
        check(&|b| b[O_PATH_LEN] = 0, QuarantineError::Path);
        check(
            &|b| b[O_PATH_LEN..O_PATH_LEN + 2].copy_from_slice(&381u16.to_le_bytes()),
            QuarantineError::Path,
        );
        check(&|b| b[O_PATH_LEN] -= 1, QuarantineError::Path); // a byte left after the length
        check(&|b| b[O_PATH + 1] = 0xff, QuarantineError::Path); // not UTF-8
        check(
            &|b| b[O_PATH + 5..O_PATH + 9].copy_from_slice(b"/../"),
            QuarantineError::Path,
        );
        // The CRC itself.
        let mut bad = good;
        bad[O_CRC] ^= 1;
        assert_eq!(
            QuarantineRecord::decode(&bad),
            Err(QuarantineError::Checksum)
        );
    }

    #[test]
    fn crc_matches_the_standard_check_value() {
        assert_eq!(crc32(b"123456789"), 0xCBF4_3926);
        assert_eq!(crc32(b""), 0);
    }

    #[test]
    fn masking_is_its_own_inverse_in_any_pieces() {
        let original: Vec<u8> = (0..1000u32).map(|i| (i * 7 + 3) as u8).collect();
        let mut whole = original.clone();
        mask_in_place(&mut whole, 0);
        assert_ne!(whole, original);

        // Masking in uneven pieces gives the same bytes.
        let mut pieces = original.clone();
        let mut at = 0usize;
        for size in [1usize, 15, 16, 17, 300, 651] {
            let end = (at + size).min(pieces.len());
            mask_in_place(&mut pieces[at..end], at as u64);
            at = end;
        }
        assert_eq!(pieces, whole);

        mask_in_place(&mut whole, 0);
        assert_eq!(whole, original);
    }

    #[test]
    fn masking_hides_program_signatures() {
        for signature in [&b"\x7fELF"[..], b"MZ", b"#!"] {
            let mut bytes = signature.to_vec();
            mask_in_place(&mut bytes, 0);
            assert!(crate::matcher::detect_kind(&bytes).is_none());
        }
    }
}
