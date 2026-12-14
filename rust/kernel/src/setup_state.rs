//! First-boot setup-state record.
//!
//! A small, versioned, checksummed record that says whether first-boot setup
//! has finished. Two copies (slot A and slot B) are kept, like the boot-state
//! record in `boot/state/boot_state.h`: a writer always writes the slot that
//! is not currently selected, flushes, and the newer valid copy wins. Design:
//! `docs/security/FIRST_BOOT_SETUP.md`, sections 2 and 5.
//!
//! This module only decodes, encodes, selects and decides. It does no I/O.
//! Every record read from storage is untrusted input: it is decoded from
//! bytes, field by field, and rejected unless every field is valid and the
//! CRC-32 matches. The CRC catches accidental corruption only; it is not a
//! security check. Authority to run setup comes from [`decide`], which also
//! requires that no human account exists.
//!
//! On-disk layout (32 bytes, little-endian):
//!
//! | Offset | Size | Field |
//! |---|---|---|
//! | 0 | 4 | magic `"SSSU"` |
//! | 4 | 2 | format version (1) |
//! | 6 | 2 | record size (32) |
//! | 8 | 8 | sequence number |
//! | 16 | 4 | state (1 not started, 2 in progress, 3 complete) |
//! | 20 | 4 | settings schema version (`FORMAT_VERSION` in `setup-defaults.conf`) |
//! | 24 | 4 | reserved, must be 0 |
//! | 28 | 4 | CRC-32 of bytes 0..28 |
//!
//! The record holds no personal data: no names, no time stamps, no hardware
//! details.

/// `"SSSU"` read as a little-endian `u32`.
pub const MAGIC: u32 = u32::from_le_bytes(*b"SSSU");
/// Record format version this module reads and writes.
pub const FORMAT_VERSION: u16 = 1;
/// Size of one encoded record in bytes.
pub const RECORD_SIZE: usize = 32;
/// Highest settings schema version this build accepts.
pub const MAX_SCHEMA_VERSION: u32 = 1;

const CHECKSUM_OFFSET: usize = 28;
const SEQUENCE_HALF_RANGE: u64 = 1 << 63;

/// How far first-boot setup has got.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SetupState {
    NotStarted,
    InProgress,
    Complete,
}

impl SetupState {
    const fn to_raw(self) -> u32 {
        match self {
            SetupState::NotStarted => 1,
            SetupState::InProgress => 2,
            SetupState::Complete => 3,
        }
    }

    const fn from_raw(raw: u32) -> Option<Self> {
        match raw {
            1 => Some(SetupState::NotStarted),
            2 => Some(SetupState::InProgress),
            3 => Some(SetupState::Complete),
            _ => None,
        }
    }
}

/// Why a record was rejected.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SetupStateError {
    TooShort,
    BadMagic,
    UnsupportedVersion,
    BadSize,
    BadState,
    BadSchemaVersion,
    ReservedNotZero,
    BadChecksum,
}

/// A decoded, valid setup-state record.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct SetupStateRecord {
    pub sequence: u64,
    pub state: SetupState,
    pub schema_version: u32,
}

/// One of the two record copies.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Slot {
    A,
    B,
}

impl Slot {
    /// The other slot.
    pub const fn other(self) -> Self {
        match self {
            Slot::A => Slot::B,
            Slot::B => Slot::A,
        }
    }
}

/// What the system should start at boot.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SetupDecision {
    /// No human account and setup not complete: start the setup session.
    RunSetup,
    /// Setup complete and an account exists: the normal login screen.
    LoginScreen,
    /// An account exists but the record is missing, invalid or not
    /// complete. Setup must not reopen (it could create a second
    /// administrator), so boot to the login screen and log the mismatch.
    LoginScreenRecordMismatch,
    /// Setup is recorded as complete but no human account exists. Do not
    /// reopen setup silently; offer Sentinel recovery and explain.
    RecoveryNeeded,
}

/// Bitwise CRC-32 (IEEE 802.3, reflected), the same as
/// `starstruck_boot_state_crc32` in `boot/state/boot_state.c`.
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

fn read_u16(bytes: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes([bytes[offset], bytes[offset + 1]])
}

fn read_u32(bytes: &[u8], offset: usize) -> u32 {
    let mut raw = [0u8; 4];
    raw.copy_from_slice(&bytes[offset..offset + 4]);
    u32::from_le_bytes(raw)
}

fn read_u64(bytes: &[u8], offset: usize) -> u64 {
    let mut raw = [0u8; 8];
    raw.copy_from_slice(&bytes[offset..offset + 8]);
    u64::from_le_bytes(raw)
}

impl SetupStateRecord {
    /// Decodes and validates one record from the start of `bytes`.
    /// Bytes after the first [`RECORD_SIZE`] are ignored.
    pub fn decode(bytes: &[u8]) -> Result<Self, SetupStateError> {
        let bytes = bytes.get(..RECORD_SIZE).ok_or(SetupStateError::TooShort)?;
        if read_u32(bytes, 0) != MAGIC {
            return Err(SetupStateError::BadMagic);
        }
        if read_u16(bytes, 4) != FORMAT_VERSION {
            return Err(SetupStateError::UnsupportedVersion);
        }
        if usize::from(read_u16(bytes, 6)) != RECORD_SIZE {
            return Err(SetupStateError::BadSize);
        }
        if read_u32(bytes, CHECKSUM_OFFSET) != crc32(&bytes[..CHECKSUM_OFFSET]) {
            return Err(SetupStateError::BadChecksum);
        }
        let state = SetupState::from_raw(read_u32(bytes, 16)).ok_or(SetupStateError::BadState)?;
        let schema_version = read_u32(bytes, 20);
        if schema_version == 0 || schema_version > MAX_SCHEMA_VERSION {
            return Err(SetupStateError::BadSchemaVersion);
        }
        if read_u32(bytes, 24) != 0 {
            return Err(SetupStateError::ReservedNotZero);
        }
        Ok(SetupStateRecord {
            sequence: read_u64(bytes, 8),
            state,
            schema_version,
        })
    }

    /// Encodes the record, including its checksum.
    pub fn encode(&self) -> [u8; RECORD_SIZE] {
        let mut out = [0u8; RECORD_SIZE];
        out[0..4].copy_from_slice(&MAGIC.to_le_bytes());
        out[4..6].copy_from_slice(&FORMAT_VERSION.to_le_bytes());
        out[6..8].copy_from_slice(&(RECORD_SIZE as u16).to_le_bytes());
        out[8..16].copy_from_slice(&self.sequence.to_le_bytes());
        out[16..20].copy_from_slice(&self.state.to_raw().to_le_bytes());
        out[20..24].copy_from_slice(&self.schema_version.to_le_bytes());
        // Bytes 24..28 stay zero (reserved).
        let crc = crc32(&out[..CHECKSUM_OFFSET]);
        out[CHECKSUM_OFFSET..].copy_from_slice(&crc.to_le_bytes());
        out
    }

    /// The record to write next, one sequence number after `current`.
    pub fn next(
        current: Option<&SetupStateRecord>,
        state: SetupState,
        schema_version: u32,
    ) -> Self {
        SetupStateRecord {
            sequence: current.map_or(1, |record| record.sequence.wrapping_add(1)),
            state,
            schema_version,
        }
    }
}

/// True when `candidate` was written after `reference`, allowing the
/// counter to wrap. Exactly half a range apart is ambiguous and counts as
/// not newer.
fn sequence_is_newer(candidate: u64, reference: u64) -> bool {
    let delta = candidate.wrapping_sub(reference);
    delta != 0 && delta < SEQUENCE_HALF_RANGE
}

/// Picks the current record from the two slots. Returns `None` when neither
/// slot holds a valid record. When both are valid, the newer sequence wins;
/// equal or ambiguous sequences prefer slot A, like the boot-state record.
pub fn select(slot_a: &[u8], slot_b: &[u8]) -> Option<(Slot, SetupStateRecord)> {
    match (
        SetupStateRecord::decode(slot_a),
        SetupStateRecord::decode(slot_b),
    ) {
        (Err(_), Err(_)) => None,
        (Ok(a), Err(_)) => Some((Slot::A, a)),
        (Err(_), Ok(b)) => Some((Slot::B, b)),
        (Ok(a), Ok(b)) => {
            if sequence_is_newer(b.sequence, a.sequence) {
                Some((Slot::B, b))
            } else {
                Some((Slot::A, a))
            }
        }
    }
}

/// The slot to write next: never the one that holds the current record, so
/// a torn write leaves the previous copy intact.
pub fn slot_to_write(current: Option<Slot>) -> Slot {
    current.map_or(Slot::A, Slot::other)
}

/// Decides between setup, login and recovery at boot.
///
/// Setup runs only when no human account exists **and** the record is
/// missing, invalid, not started or in progress (FIRST_BOOT_SETUP.md §2).
pub fn decide(current: Option<&SetupStateRecord>, has_human_account: bool) -> SetupDecision {
    let complete = matches!(current, Some(record) if record.state == SetupState::Complete);
    match (complete, has_human_account) {
        (false, false) => SetupDecision::RunSetup,
        (true, true) => SetupDecision::LoginScreen,
        (false, true) => SetupDecision::LoginScreenRecordMismatch,
        (true, false) => SetupDecision::RecoveryNeeded,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn record(sequence: u64, state: SetupState) -> SetupStateRecord {
        SetupStateRecord {
            sequence,
            state,
            schema_version: 1,
        }
    }

    /// A valid encoding with one field overwritten and the CRC fixed up, so
    /// the test reaches the field check rather than the checksum.
    fn with_field(sequence: u64, offset: usize, value: &[u8]) -> [u8; RECORD_SIZE] {
        let mut bytes = record(sequence, SetupState::Complete).encode();
        bytes[offset..offset + value.len()].copy_from_slice(value);
        let crc = crc32(&bytes[..CHECKSUM_OFFSET]);
        bytes[CHECKSUM_OFFSET..].copy_from_slice(&crc.to_le_bytes());
        bytes
    }

    #[test]
    fn crc32_matches_the_standard_check_value() {
        assert_eq!(crc32(b"123456789"), 0xCBF4_3926);
        assert_eq!(crc32(b""), 0);
    }

    #[test]
    fn layout_is_stable() {
        let bytes = record(0x0102_0304_0506_0708, SetupState::InProgress).encode();
        assert_eq!(&bytes[0..4], b"SSSU");
        assert_eq!(&bytes[4..8], &[1, 0, 32, 0]);
        assert_eq!(&bytes[8..16], &[8, 7, 6, 5, 4, 3, 2, 1]);
        assert_eq!(&bytes[16..20], &[2, 0, 0, 0]);
        assert_eq!(&bytes[20..24], &[1, 0, 0, 0]);
        assert_eq!(&bytes[24..28], &[0, 0, 0, 0]);
        assert_eq!(
            u32::from_le_bytes(bytes[28..32].try_into().unwrap()),
            crc32(&bytes[..28])
        );
    }

    #[test]
    fn every_state_round_trips() {
        for state in [
            SetupState::NotStarted,
            SetupState::InProgress,
            SetupState::Complete,
        ] {
            for sequence in [0, 1, u64::MAX] {
                let original = record(sequence, state);
                assert_eq!(SetupStateRecord::decode(&original.encode()), Ok(original));
            }
        }
    }

    #[test]
    fn extra_trailing_bytes_are_ignored() {
        let mut buffer = [0xAAu8; 512];
        let original = record(7, SetupState::Complete);
        buffer[..RECORD_SIZE].copy_from_slice(&original.encode());
        assert_eq!(SetupStateRecord::decode(&buffer), Ok(original));
    }

    #[test]
    fn short_buffers_are_rejected() {
        let bytes = record(1, SetupState::Complete).encode();
        for len in 0..RECORD_SIZE {
            assert_eq!(
                SetupStateRecord::decode(&bytes[..len]),
                Err(SetupStateError::TooShort)
            );
        }
    }

    #[test]
    fn erased_or_blank_storage_is_rejected() {
        assert!(SetupStateRecord::decode(&[0u8; RECORD_SIZE]).is_err());
        assert!(SetupStateRecord::decode(&[0xFFu8; RECORD_SIZE]).is_err());
    }

    #[test]
    fn every_single_bit_flip_is_rejected() {
        let good = record(42, SetupState::Complete).encode();
        for byte in 0..RECORD_SIZE {
            for bit in 0..8 {
                let mut bad = good;
                bad[byte] ^= 1 << bit;
                assert!(
                    SetupStateRecord::decode(&bad).is_err(),
                    "flip of byte {byte} bit {bit} was accepted"
                );
            }
        }
    }

    #[test]
    fn each_bad_field_has_its_own_error() {
        assert_eq!(
            SetupStateRecord::decode(&with_field(1, 0, b"SSSB")),
            Err(SetupStateError::BadMagic)
        );
        assert_eq!(
            SetupStateRecord::decode(&with_field(1, 4, &2u16.to_le_bytes())),
            Err(SetupStateError::UnsupportedVersion)
        );
        assert_eq!(
            SetupStateRecord::decode(&with_field(1, 6, &48u16.to_le_bytes())),
            Err(SetupStateError::BadSize)
        );
        for raw in [0u32, 4, 0xFFFF_FFFF] {
            assert_eq!(
                SetupStateRecord::decode(&with_field(1, 16, &raw.to_le_bytes())),
                Err(SetupStateError::BadState)
            );
        }
        for raw in [0u32, MAX_SCHEMA_VERSION + 1, u32::MAX] {
            assert_eq!(
                SetupStateRecord::decode(&with_field(1, 20, &raw.to_le_bytes())),
                Err(SetupStateError::BadSchemaVersion)
            );
        }
        assert_eq!(
            SetupStateRecord::decode(&with_field(1, 24, &1u32.to_le_bytes())),
            Err(SetupStateError::ReservedNotZero)
        );
        let mut bad_crc = record(1, SetupState::Complete).encode();
        bad_crc[CHECKSUM_OFFSET] ^= 0xFF;
        assert_eq!(
            SetupStateRecord::decode(&bad_crc),
            Err(SetupStateError::BadChecksum)
        );
    }

    #[test]
    fn select_prefers_the_only_valid_slot() {
        let valid = record(5, SetupState::InProgress).encode();
        let broken = [0u8; RECORD_SIZE];
        assert_eq!(
            select(&valid, &broken),
            Some((Slot::A, record(5, SetupState::InProgress)))
        );
        assert_eq!(
            select(&broken, &valid),
            Some((Slot::B, record(5, SetupState::InProgress)))
        );
        assert_eq!(select(&broken, &broken), None);
        assert_eq!(select(&[], &[]), None);
    }

    #[test]
    fn select_prefers_the_newer_sequence() {
        let older = record(9, SetupState::InProgress).encode();
        let newer = record(10, SetupState::Complete).encode();
        assert_eq!(
            select(&older, &newer),
            Some((Slot::B, record(10, SetupState::Complete)))
        );
        assert_eq!(
            select(&newer, &older),
            Some((Slot::A, record(10, SetupState::Complete)))
        );
    }

    #[test]
    fn select_handles_wrapping_and_ties() {
        let before_wrap = record(u64::MAX, SetupState::InProgress).encode();
        let after_wrap = record(0, SetupState::Complete).encode();
        assert_eq!(
            select(&before_wrap, &after_wrap).map(|(slot, _)| slot),
            Some(Slot::B)
        );

        let same = record(3, SetupState::Complete).encode();
        assert_eq!(select(&same, &same).map(|(slot, _)| slot), Some(Slot::A));

        let a = record(0, SetupState::Complete).encode();
        let b = record(SEQUENCE_HALF_RANGE, SetupState::Complete).encode();
        assert_eq!(select(&a, &b).map(|(slot, _)| slot), Some(Slot::A));
    }

    #[test]
    fn writes_go_to_the_slot_not_in_use() {
        assert_eq!(slot_to_write(None), Slot::A);
        assert_eq!(slot_to_write(Some(Slot::A)), Slot::B);
        assert_eq!(slot_to_write(Some(Slot::B)), Slot::A);
    }

    #[test]
    fn next_record_follows_the_current_sequence() {
        assert_eq!(
            SetupStateRecord::next(None, SetupState::InProgress, 1).sequence,
            1
        );
        let current = record(u64::MAX, SetupState::InProgress);
        let next = SetupStateRecord::next(Some(&current), SetupState::Complete, 1);
        assert_eq!(next.sequence, 0);
        let mut slot_a = [0u8; RECORD_SIZE];
        let slot_b = current.encode();
        slot_a.copy_from_slice(&next.encode());
        assert_eq!(select(&slot_a, &slot_b), Some((Slot::A, next)));
    }

    #[test]
    fn a_torn_write_keeps_the_previous_record() {
        // The commit writes Complete into the inactive slot. If power is
        // lost part way, that slot is garbage and the old copy still wins.
        let in_progress = record(4, SetupState::InProgress);
        let complete = SetupStateRecord::next(Some(&in_progress), SetupState::Complete, 1).encode();
        let slot_a = in_progress.encode();
        for written in 0..RECORD_SIZE {
            let mut slot_b = [0u8; RECORD_SIZE];
            slot_b[..written].copy_from_slice(&complete[..written]);
            assert_eq!(select(&slot_a, &slot_b), Some((Slot::A, in_progress)));
        }
    }

    #[test]
    fn decision_table() {
        let done = record(2, SetupState::Complete);
        let started = record(1, SetupState::InProgress);
        let fresh = record(1, SetupState::NotStarted);

        assert_eq!(decide(None, false), SetupDecision::RunSetup);
        assert_eq!(decide(Some(&fresh), false), SetupDecision::RunSetup);
        assert_eq!(decide(Some(&started), false), SetupDecision::RunSetup);
        assert_eq!(decide(Some(&done), true), SetupDecision::LoginScreen);
        assert_eq!(decide(Some(&done), false), SetupDecision::RecoveryNeeded);
        // Deleting or corrupting the record on a used machine must not
        // reopen setup.
        assert_eq!(decide(None, true), SetupDecision::LoginScreenRecordMismatch);
        assert_eq!(
            decide(Some(&started), true),
            SetupDecision::LoginScreenRecordMismatch
        );
        assert_eq!(
            decide(Some(&fresh), true),
            SetupDecision::LoginScreenRecordMismatch
        );
    }
}
