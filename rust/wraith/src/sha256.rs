//! SHA-256 for WRAITH's hash list, from RustCrypto `sha2`
//! (docs/security/CRYPTO_DECISION.md, "SHA-256 for Fyxa WRAITH").
//!
//! This is a thin wrapper: WRAITH writes no hashing code of its own.

use crate::definitions::SHA256_SIZE;
use sha2::Digest;

/// A running SHA-256, for [`crate::scan::scan_file`].
#[derive(Clone, Default)]
pub struct Sha256Hasher(sha2::Sha256);

impl Sha256Hasher {
    pub fn new() -> Self {
        Self::default()
    }
}

impl crate::scan::Sha256 for Sha256Hasher {
    fn update(&mut self, bytes: &[u8]) {
        self.0.update(bytes);
    }

    fn finish(self) -> [u8; SHA256_SIZE] {
        self.0.finalize().into()
    }
}

/// SHA-256 of `bytes` in one call.
pub fn sha256(bytes: &[u8]) -> [u8; SHA256_SIZE] {
    sha2::Sha256::digest(bytes).into()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::definitions::Definitions;
    use crate::definitions::builder::{Builder, HashEntry};
    use crate::launch::HashVerdict;
    use crate::matcher::Matcher;
    use crate::scan::{PIECE_SIZE, Reader, Sha256, scan_file};
    use std::vec;
    use std::vec::Vec;

    fn hex(s: &str) -> [u8; SHA256_SIZE] {
        let mut out = [0u8; SHA256_SIZE];
        for (i, byte) in out.iter_mut().enumerate() {
            *byte = u8::from_str_radix(&s[i * 2..i * 2 + 2], 16).unwrap();
        }
        out
    }

    /// FIPS 180-2 examples (Appendix B) and the usual empty-input value.
    #[test]
    fn known_answers() {
        assert_eq!(
            sha256(b""),
            hex("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
        );
        assert_eq!(
            sha256(b"abc"),
            hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")
        );
        assert_eq!(
            sha256(b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
            hex("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1")
        );
        let mut h = Sha256Hasher::new();
        let block = [b'a'; 1000];
        for _ in 0..1000 {
            h.update(&block);
        }
        assert_eq!(
            h.finish(),
            hex("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0")
        );
    }

    #[test]
    fn pieces_give_the_same_hash_as_one_call() {
        let data: Vec<u8> = (0..10_000u32).map(|i| (i * 31 % 251) as u8).collect();
        let whole = sha256(&data);
        for step in [1, 3, 63, 64, 65, 4096] {
            let mut h = Sha256Hasher::new();
            for piece in data.chunks(step) {
                h.update(piece);
            }
            assert_eq!(h.finish(), whole, "step {step}");
        }
    }

    struct Bytes<'d>(&'d [u8]);

    impl Reader for Bytes<'_> {
        type Error = ();
        fn read(&mut self, buf: &mut [u8]) -> Result<usize, ()> {
            let n = buf.len().min(self.0.len()).min(1000);
            buf[..n].copy_from_slice(&self.0[..n]);
            self.0 = &self.0[n..];
            Ok(n)
        }
    }

    #[test]
    fn scan_finds_a_listed_file_by_its_real_hash() {
        let file: Vec<u8> = (0..150_000u32).map(|i| (i ^ (i >> 7)) as u8).collect();
        let defs_bytes = Builder {
            definitions_version: 1,
            issued_at: 0,
            hashes: vec![HashEntry {
                sha256: sha256(&file),
                name_index: 0,
                flags: 1,
            }],
            patterns: vec![],
            names: vec![b"Test.Listed.File".to_vec()],
        }
        .build();
        let matcher = Matcher::new(Definitions::parse(&defs_bytes).unwrap());
        let mut buf = vec![0u8; PIECE_SIZE];

        let report = scan_file(&matcher, &mut Bytes(&file), Sha256Hasher::new(), &mut buf).unwrap();
        assert_eq!(
            report.hash_verdict(),
            HashVerdict::Match {
                detection: "Test.Listed.File",
                high_confidence: true
            }
        );

        // One changed byte gives another hash, so the file is no longer listed.
        let mut changed = file.clone();
        changed[77_777] ^= 1;
        let report = scan_file(
            &matcher,
            &mut Bytes(&changed),
            Sha256Hasher::new(),
            &mut buf,
        )
        .unwrap();
        assert_eq!(report.hash_verdict(), HashVerdict::Clean);
    }
}
