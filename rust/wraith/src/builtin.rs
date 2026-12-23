//! Built-in definitions: two harmless test files, so WRAITH can be seen
//! working before any definitions update has arrived.
//!
//! - **`Test.EICAR`**: the industry-standard antivirus test file (68 ASCII
//!   bytes, published by EICAR for exactly this purpose; it is not
//!   malware). An exact copy is a sure match and goes to quarantine; the
//!   same first 64 bytes at the start of a longer file are a pattern match
//!   and are asked about.
//! - **`PUP.Test.StarstruckSample`**: a line of text that stands in for an
//!   unwanted app, so the "unwanted app" question can be tried.
//!
//! Version 1, the lowest there is: any real definitions file is newer and
//! replaces these (`loading.rs`). The file is checked in as `builtin.defs`;
//! a test rebuilds it from the recipe here and fails if they differ.

/// The standard antivirus test file.
pub const EICAR: &[u8; 68] =
    b"X5O!P%@AP[4\\PZX54(P^)7CC)7}$EICAR-STANDARD-ANTIVIRUS-TEST-FILE!$H+H*";

/// Any file containing this line is reported as a test unwanted app.
pub const PUP_TEST_LINE: &[u8] = b"STARSTRUCKOS-WRAITH-UNWANTED-APP-TEST-FILE";

/// Detection names, in the file's name table order.
pub const EICAR_NAME: &str = "Test.EICAR";
pub const PUP_TEST_NAME: &str = "PUP.Test.StarstruckSample";

/// Definitions version of the built-in file.
pub const VERSION: u64 = 1;
/// Issued Dec 23, 2026 (seconds since 1970).
pub const ISSUED_AT: u64 = 1_797_984_000;

/// The built-in definitions file.
pub static DEFINITIONS: &[u8] = include_bytes!("builtin.defs");

#[cfg(test)]
mod tests {
    use super::*;
    use crate::category::{Category, category};
    use crate::definitions::Definitions;
    use crate::definitions::builder::{Builder, HashEntry, PatternEntry};
    use crate::matcher::Matcher;
    use crate::sha256::sha256;
    use std::vec;
    use std::vec::Vec;

    fn recipe() -> Vec<u8> {
        Builder {
            definitions_version: VERSION,
            issued_at: ISSUED_AT,
            hashes: vec![HashEntry {
                sha256: sha256(EICAR),
                name_index: 0,
                flags: 1,
            }],
            patterns: vec![
                PatternEntry {
                    name_index: 0,
                    kind: 0,
                    anchor: 1,
                    offset: 0,
                    bytes: EICAR[..64].to_vec(),
                },
                PatternEntry {
                    name_index: 1,
                    kind: 0,
                    anchor: 0,
                    offset: 0,
                    bytes: PUP_TEST_LINE.to_vec(),
                },
            ],
            names: vec![
                EICAR_NAME.as_bytes().to_vec(),
                PUP_TEST_NAME.as_bytes().to_vec(),
            ],
        }
        .sorted()
        .build()
    }

    #[test]
    fn checked_in_file_matches_its_recipe() {
        let built = recipe();
        if std::env::var_os("WRAITH_WRITE_BUILTIN").is_some() {
            std::fs::write(
                concat!(env!("CARGO_MANIFEST_DIR"), "/src/builtin.defs"),
                &built,
            )
            .unwrap();
        }
        assert_eq!(
            DEFINITIONS,
            &built[..],
            "rebuild with WRAITH_WRITE_BUILTIN=1 cargo test"
        );
    }

    #[test]
    fn the_built_in_file_is_valid_and_finds_its_test_files() {
        let defs = Definitions::parse(DEFINITIONS).unwrap();
        assert_eq!(defs.definitions_version(), VERSION);
        // The published SHA-256 of the EICAR test file.
        assert_eq!(
            sha256(EICAR),
            [
                0x27, 0x5a, 0x02, 0x1b, 0xbf, 0xb6, 0x48, 0x9e, 0x54, 0xd4, 0x71, 0x89, 0x9f, 0x7d,
                0xb9, 0xd1, 0x66, 0x3f, 0xc6, 0x95, 0xec, 0x2f, 0xe2, 0xa2, 0xc4, 0x53, 0x8a, 0xab,
                0xf6, 0x51, 0xfd, 0x0f
            ]
        );
        let hit = defs.lookup_hash(&sha256(EICAR)).unwrap();
        assert_eq!(hit.name, EICAR_NAME);
        assert!(hit.high_confidence);
        assert_eq!(category(EICAR_NAME), Category::Malware);
        assert_eq!(category(PUP_TEST_NAME), Category::Unwanted);

        let m = Matcher::new(defs);
        let mut scan = m.start(None);
        let mut longer = EICAR.to_vec();
        longer.extend_from_slice(b"\r\n");
        scan.feed(&longer);
        assert_eq!(scan.result().map(|h| h.offset), Some(0));

        let mut scan = m.start(None);
        scan.feed(b"hello STARSTRUCKOS-WRAITH-UNWANTED-APP-TEST-FILE bye");
        assert_eq!(scan.result(), None);
        assert_eq!(scan.unwanted_result().map(|h| h.offset), Some(6));

        let mut scan = m.start(None);
        scan.feed(b"an ordinary note about EICAR and antivirus tests");
        assert_eq!(scan.result(), None);
        assert_eq!(scan.unwanted_result(), None);
    }
}
