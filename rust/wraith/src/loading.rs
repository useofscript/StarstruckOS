//! Which definitions WRAITH uses, and which new ones it accepts.
//!
//! Rules from `docs/security/WRAITH.md` sections 5.2 to 5.4:
//!
//! - **Never backwards.** WRAITH keeps, in its protected state area, the
//!   highest definitions version it has ever accepted and a copy of that
//!   file. A file with a lower version is never used, even though it is
//!   signed, so old definitions can't be replayed to hide a newer detection.
//! - **Roll back keeps the newest definitions.** After the owner rolls the
//!   system back to an older release, that release's `wraith.defs` is older
//!   than the stored copy, so WRAITH keeps using the stored copy.
//! - **Damage is said out loud.** If no usable file is left, the result says
//!   so; WRAITH never silently runs with no definitions.
//! - **Whole-file check first.** Every file goes through
//!   [`Definitions::parse`] before it is compared or used.
//!
//! The signature, the file hash and the "newer" rule for a definitions-only
//! update are checked first by the update manifest checker
//! (`boot/state/update_manifest.c`). [`accept_update`] checks again here so
//! WRAITH never relies on another component for its own floor.
//!
//! Pure logic: no I/O, no allocation. The service reads the bytes and saves
//! what [`Startup`] and [`accept_update`] tell it to save.

use crate::definitions::{Definitions, DefinitionsError};

/// Definitions older than this are reported as old (WRAITH.md 5.4, same
/// 30 days as the update reminder).
pub const OLD_AFTER_SECONDS: u64 = 30 * 86_400;

/// Where the definitions in use came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Source {
    /// `wraith.defs` in the running system slot.
    SystemSlot,
    /// WRAITH's own stored copy of the newest accepted file.
    StoredCopy,
}

/// Something the Protection screen should mention. Only
/// [`Notice::NoUsableDefinitions`] and the damage notices need the owner;
/// [`Notice::SlotOlderKeptNewer`] is the normal result of a roll back.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Notice {
    None,
    /// The running release carries older definitions (after a roll back);
    /// the newer stored copy stays in use.
    SlotOlderKeptNewer {
        slot_version: u64,
    },
    /// The release's file is damaged; the stored copy is in use.
    SlotDamaged(DefinitionsError),
    /// The stored copy is damaged; the release's file is in use and will be
    /// saved again as the copy.
    StoredDamaged(DefinitionsError),
    /// No file at or above the highest accepted version is usable.
    /// Screen: "Protection definitions are damaged" with a link to recovery.
    NoUsableDefinitions,
}

/// What to use after the service starts or a new slot becomes active.
#[derive(Clone, Copy, Debug)]
pub struct Startup<'a> {
    /// The checked definitions to use, or None (see `notice`).
    pub active: Option<(Source, Definitions<'a>)>,
    /// Store this as the new highest accepted version (never lower than
    /// before).
    pub highest_accepted: u64,
    /// The service must save the system slot's file as the new stored copy
    /// (together with `highest_accepted`).
    pub save_slot_as_copy: bool,
    pub notice: Notice,
}

/// Decides which definitions to use.
///
/// `slot` is the running release's `wraith.defs`, if it has one; `stored`
/// is WRAITH's saved copy, if any; `highest_accepted` is the stored floor
/// (0 on a fresh install).
pub fn choose_at_start<'a>(
    slot: Option<&'a [u8]>,
    stored: Option<&'a [u8]>,
    highest_accepted: u64,
) -> Startup<'a> {
    let slot = slot.map(Definitions::parse);
    let stored = stored.map(Definitions::parse);

    // Only files at or above the floor may be used.
    let usable = |parsed: &Option<Result<Definitions<'a>, DefinitionsError>>| match parsed {
        Some(Ok(d)) if d.definitions_version() >= highest_accepted => Some(*d),
        _ => None,
    };
    let slot_ok = usable(&slot);
    let stored_ok = usable(&stored);

    let (active, save_slot_as_copy) = match (slot_ok, stored_ok) {
        (Some(s), Some(c)) => {
            if s.definitions_version() > c.definitions_version() {
                (Some((Source::SystemSlot, s)), true)
            } else {
                // Same version: the stored copy is the one already saved,
                // so nothing needs writing.
                (Some((Source::StoredCopy, c)), false)
            }
        }
        (Some(s), None) => (Some((Source::SystemSlot, s)), true),
        (None, Some(c)) => (Some((Source::StoredCopy, c)), false),
        (None, None) => (None, false),
    };

    let notice = match (&active, &slot, &stored) {
        (None, _, _) => Notice::NoUsableDefinitions,
        (Some((Source::StoredCopy, _)), Some(Err(e)), _) => Notice::SlotDamaged(*e),
        (Some((Source::StoredCopy, c)), Some(Ok(s)), _)
            if s.definitions_version() < c.definitions_version() =>
        {
            Notice::SlotOlderKeptNewer {
                slot_version: s.definitions_version(),
            }
        }
        (Some((Source::SystemSlot, _)), _, Some(Err(e))) => Notice::StoredDamaged(*e),
        _ => Notice::None,
    };

    let highest = match &active {
        Some((_, d)) => d.definitions_version().max(highest_accepted),
        None => highest_accepted,
    };

    Startup {
        active,
        highest_accepted: highest,
        save_slot_as_copy,
        notice,
    }
}

/// Why a delivered definitions file was not taken.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UpdateRefusal {
    /// The file fails the whole-file check.
    Damaged(DefinitionsError),
    /// The version inside the file is not the one that was signed.
    VersionMismatch { signed: u64, in_file: u64 },
    /// Not newer than the highest version already accepted.
    NotNewer { highest_accepted: u64, offered: u64 },
}

/// Checks the `wraith.defs` of a definitions-only update that already
/// passed the update manifest check. On success the service saves the file
/// as the stored copy, raises the highest accepted version to its version,
/// and switches to it.
pub fn accept_update(
    file: &[u8],
    signed_version: u64,
    highest_accepted: u64,
) -> Result<Definitions<'_>, UpdateRefusal> {
    let defs = Definitions::parse(file).map_err(UpdateRefusal::Damaged)?;
    let in_file = defs.definitions_version();
    if in_file != signed_version {
        return Err(UpdateRefusal::VersionMismatch {
            signed: signed_version,
            in_file,
        });
    }
    if in_file <= highest_accepted {
        return Err(UpdateRefusal::NotNewer {
            highest_accepted,
            offered: in_file,
        });
    }
    Ok(defs)
}

/// How old the definitions in use are, for the Protection screen.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Age {
    Recent,
    /// More than [`OLD_AFTER_SECONDS`]: the screen says "Needs attention".
    Old {
        days: u64,
    },
    /// The clock is not set, or the file claims a future issue time.
    Unknown,
}

pub fn age(issued_at: u64, now: Option<u64>) -> Age {
    match now {
        Some(now) if now >= issued_at => {
            let elapsed = now - issued_at;
            if elapsed > OLD_AFTER_SECONDS {
                Age::Old {
                    days: elapsed / 86_400,
                }
            } else {
                Age::Recent
            }
        }
        _ => Age::Unknown,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::definitions::builder::{Builder, HashEntry};
    use std::vec::Vec;

    const T0: u64 = 1_800_000_000;

    fn file(version: u64) -> Vec<u8> {
        Builder {
            definitions_version: version,
            issued_at: T0,
            hashes: std::vec![HashEntry {
                sha256: [version as u8; 32],
                name_index: 0,
                flags: 0,
            }],
            patterns: Vec::new(),
            names: std::vec![b"Test.Family".to_vec()],
        }
        .build()
    }

    fn damaged(version: u64) -> Vec<u8> {
        let mut f = file(version);
        f[0] = b'X';
        f
    }

    fn used(s: &Startup<'_>) -> Option<(Source, u64)> {
        s.active.map(|(src, d)| (src, d.definitions_version()))
    }

    #[test]
    fn builder_files_are_valid() {
        assert_eq!(
            Definitions::parse(&file(7)).unwrap().definitions_version(),
            7
        );
        assert_eq!(
            Definitions::parse(&damaged(7)).unwrap_err(),
            DefinitionsError::Magic
        );
    }

    #[test]
    fn first_start_uses_and_saves_the_release_file() {
        let slot = file(10);
        let s = choose_at_start(Some(&slot), None, 0);
        assert_eq!(used(&s), Some((Source::SystemSlot, 10)));
        assert!(s.save_slot_as_copy);
        assert_eq!(s.highest_accepted, 10);
        assert_eq!(s.notice, Notice::None);
    }

    #[test]
    fn newer_release_file_replaces_the_copy() {
        let slot = file(12);
        let copy = file(10);
        let s = choose_at_start(Some(&slot), Some(&copy), 10);
        assert_eq!(used(&s), Some((Source::SystemSlot, 12)));
        assert!(s.save_slot_as_copy);
        assert_eq!(s.highest_accepted, 12);
    }

    #[test]
    fn same_version_needs_no_write() {
        let slot = file(10);
        let copy = file(10);
        let s = choose_at_start(Some(&slot), Some(&copy), 10);
        assert_eq!(used(&s), Some((Source::StoredCopy, 10)));
        assert!(!s.save_slot_as_copy);
        assert_eq!(s.notice, Notice::None);
    }

    #[test]
    fn roll_back_keeps_the_newer_stored_copy() {
        // The owner rolled the system back; the old release has version 8.
        let slot = file(8);
        let copy = file(15);
        let s = choose_at_start(Some(&slot), Some(&copy), 15);
        assert_eq!(used(&s), Some((Source::StoredCopy, 15)));
        assert!(!s.save_slot_as_copy);
        assert_eq!(s.highest_accepted, 15);
        assert_eq!(s.notice, Notice::SlotOlderKeptNewer { slot_version: 8 });
    }

    #[test]
    fn older_file_is_never_used_even_if_the_copy_is_gone() {
        // Copy lost, but the floor survives: the old release file is refused.
        let slot = file(8);
        let s = choose_at_start(Some(&slot), None, 15);
        assert!(s.active.is_none());
        assert!(!s.save_slot_as_copy);
        assert_eq!(s.highest_accepted, 15);
        assert_eq!(s.notice, Notice::NoUsableDefinitions);
        // Same with a damaged copy.
        let copy = damaged(15);
        let s = choose_at_start(Some(&slot), Some(&copy), 15);
        assert!(s.active.is_none());
        assert_eq!(s.notice, Notice::NoUsableDefinitions);
    }

    #[test]
    fn stored_copy_below_the_floor_is_ignored() {
        // Should never happen, but a stale copy must not lower anything.
        let copy = file(9);
        let s = choose_at_start(None, Some(&copy), 10);
        assert!(s.active.is_none());
        assert_eq!(s.highest_accepted, 10);
        assert_eq!(s.notice, Notice::NoUsableDefinitions);
    }

    #[test]
    fn damaged_release_file_falls_back_to_the_copy() {
        let slot = damaged(12);
        let copy = file(10);
        let s = choose_at_start(Some(&slot), Some(&copy), 10);
        assert_eq!(used(&s), Some((Source::StoredCopy, 10)));
        assert_eq!(s.notice, Notice::SlotDamaged(DefinitionsError::Magic));
        assert!(!s.save_slot_as_copy);
    }

    #[test]
    fn damaged_copy_is_replaced_from_the_release() {
        let slot = file(10);
        let copy = damaged(10);
        let s = choose_at_start(Some(&slot), Some(&copy), 10);
        assert_eq!(used(&s), Some((Source::SystemSlot, 10)));
        assert!(s.save_slot_as_copy);
        assert_eq!(s.notice, Notice::StoredDamaged(DefinitionsError::Magic));
    }

    #[test]
    fn release_without_definitions_uses_the_copy() {
        let copy = file(10);
        let s = choose_at_start(None, Some(&copy), 10);
        assert_eq!(used(&s), Some((Source::StoredCopy, 10)));
        assert_eq!(s.notice, Notice::None);
    }

    #[test]
    fn nothing_at_all_is_said_out_loud() {
        let s = choose_at_start(None, None, 0);
        assert!(s.active.is_none());
        assert_eq!(s.notice, Notice::NoUsableDefinitions);
        assert_eq!(s.highest_accepted, 0);
        let slot = damaged(3);
        let s = choose_at_start(Some(&slot), None, 0);
        assert_eq!(s.notice, Notice::NoUsableDefinitions);
    }

    #[test]
    fn accept_update_rules() {
        let f = file(41);
        let d = accept_update(&f, 41, 40).unwrap();
        assert_eq!(d.definitions_version(), 41);
        assert_eq!(accept_update(&f, 41, 0).unwrap().definitions_version(), 41);
        assert_eq!(
            accept_update(&f, 41, 41).unwrap_err(),
            UpdateRefusal::NotNewer {
                highest_accepted: 41,
                offered: 41
            }
        );
        assert_eq!(
            accept_update(&f, 41, 99).unwrap_err(),
            UpdateRefusal::NotNewer {
                highest_accepted: 99,
                offered: 41
            }
        );
        // Older file under a newer signed number.
        let old = file(40);
        assert_eq!(
            accept_update(&old, 41, 39).unwrap_err(),
            UpdateRefusal::VersionMismatch {
                signed: 41,
                in_file: 40
            }
        );
        let bad = damaged(41);
        assert_eq!(
            accept_update(&bad, 41, 40).unwrap_err(),
            UpdateRefusal::Damaged(DefinitionsError::Magic)
        );
        // Truncated file.
        assert!(matches!(
            accept_update(&f[..f.len() - 1], 41, 40),
            Err(UpdateRefusal::Damaged(_))
        ));
    }

    #[test]
    fn accepted_update_then_roll_back_still_keeps_it() {
        // Release 1 ships definitions 10; a definitions-only update brings 11;
        // the owner rolls back to a release that shipped 9.
        let release = file(10);
        let s = choose_at_start(Some(&release), None, 0);
        assert_eq!(s.highest_accepted, 10);
        let update = file(11);
        assert!(accept_update(&update, 11, s.highest_accepted).is_ok());
        let old_release = file(9);
        let s = choose_at_start(Some(&old_release), Some(&update), 11);
        assert_eq!(used(&s), Some((Source::StoredCopy, 11)));
        assert_eq!(s.notice, Notice::SlotOlderKeptNewer { slot_version: 9 });
    }

    #[test]
    fn highest_never_goes_down() {
        // Every combination of slot/copy versions, present, damaged or absent.
        let versions = [1u64, 5, 9, 10, 11, 20];
        for &floor in &[0u64, 5, 10, 15] {
            for &sv in &versions {
                for &cv in &versions {
                    for slot_kind in 0..3 {
                        for copy_kind in 0..3 {
                            let sf = match slot_kind {
                                0 => None,
                                1 => Some(file(sv)),
                                _ => Some(damaged(sv)),
                            };
                            let cf = match copy_kind {
                                0 => None,
                                1 => Some(file(cv)),
                                _ => Some(damaged(cv)),
                            };
                            let s = choose_at_start(sf.as_deref(), cf.as_deref(), floor);
                            assert!(s.highest_accepted >= floor);
                            if let Some((_, d)) = s.active {
                                assert!(d.definitions_version() >= floor);
                                assert_eq!(d.definitions_version(), s.highest_accepted);
                            } else {
                                assert_eq!(s.notice, Notice::NoUsableDefinitions);
                            }
                            if s.save_slot_as_copy {
                                assert!(matches!(s.active, Some((Source::SystemSlot, _))));
                            }
                        }
                    }
                }
            }
        }
    }

    #[test]
    fn age_rules() {
        assert_eq!(age(T0, Some(T0)), Age::Recent);
        assert_eq!(age(T0, Some(T0 + OLD_AFTER_SECONDS)), Age::Recent);
        assert_eq!(
            age(T0, Some(T0 + OLD_AFTER_SECONDS + 1)),
            Age::Old { days: 30 }
        );
        assert_eq!(age(T0, Some(T0 + 45 * 86_400)), Age::Old { days: 45 });
        assert_eq!(age(T0, None), Age::Unknown);
        assert_eq!(age(T0, Some(T0 - 1)), Age::Unknown);
    }
}
