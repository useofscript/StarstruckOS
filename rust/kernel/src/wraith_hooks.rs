//! The kernel side of the hooks for Fyxa WRAITH, the built-in malware
//! protection (`docs/architecture/wraith-hooks.md`,
//! `docs/security/WRAITH.md` §10, `docs/security/WRAITH_PROTECTIONS.md` §5.1).
//!
//! This module owns the wire format between the kernel and the WRAITH
//! service, and the rules for what the kernel does when the service gives no
//! answer. It never decides whether a program is malware: that is WRAITH's
//! (`rust/wraith`), and nothing here changes WRAITH's rules.
//!
//! - Every event is one fixed 64-byte record, the size of one channel
//!   message, so the kernel can hand it over without allocating.
//! - Questions (a program starting, a guarded action) carry a sequence
//!   number; the service answers with a 16-byte record naming it. The kernel
//!   waits at most [`ANSWER_TIMEOUT_MS`].
//! - Notices (file changes, signs of hiding) need no answer and may be
//!   dropped under load; a [`EventKind::Dropped`] record then says how many.
//!
//! Pure logic: encoding, decoding and the no-answer rules. No memory is read
//! beyond the buffers passed in.

/// Layout version of every record.
pub const WRAITH_HOOK_VERSION: u16 = 1;
/// Size of one event record (one channel message).
pub const EVENT_SIZE: usize = 64;
/// Size of one answer record.
pub const ANSWER_SIZE: usize = 16;
/// Longest the kernel waits for an answer (WRAITH.md §3.2, §5.1).
pub const ANSWER_TIMEOUT_MS: u64 = 2000;

/// What an event record is about.
#[repr(u16)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum EventKind {
    /// A program is about to start. Question.
    Launch = 1,
    /// A program tries a guarded action. Question.
    Guarded = 2,
    /// A file was changed. Notice.
    FileChange = 3,
    /// A program shows a sign of hiding itself. Notice.
    Hiding = 4,
    /// Notices were dropped because the service was behind. Notice.
    Dropped = 5,
}

impl EventKind {
    const fn from_raw(raw: u16) -> Option<Self> {
        match raw {
            1 => Some(Self::Launch),
            2 => Some(Self::Guarded),
            3 => Some(Self::FileChange),
            4 => Some(Self::Hiding),
            5 => Some(Self::Dropped),
            _ => None,
        }
    }

    /// Questions wait for an answer; notices do not.
    pub const fn is_question(self) -> bool {
        matches!(self, Self::Launch | Self::Guarded)
    }
}

/// Where the program file came from, as Storage will record it. Same order
/// as `wraith::launch::Origin`, with 0 for "Storage could not say".
#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Origin {
    Unknown = 0,
    BaseSystem = 1,
    SignedPackage = 2,
    LocalBuild = 3,
    FromOutside = 4,
}

impl Origin {
    const fn from_raw(raw: u8) -> Option<Self> {
        match raw {
            0 => Some(Self::Unknown),
            1 => Some(Self::BaseSystem),
            2 => Some(Self::SignedPackage),
            3 => Some(Self::LocalBuild),
            4 => Some(Self::FromOutside),
            _ => None,
        }
    }
}

/// A guarded action (same list as `wraith::behavior::GuardedAction`).
#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GuardedAction {
    ProtectedAreaWrite = 1,
    StartupEntry = 2,
    RecoveryPointDelete = 3,
    OtherProcessMemory = 4,
    DebuggerAttach = 5,
}

impl GuardedAction {
    const fn from_raw(raw: u8) -> Option<Self> {
        match raw {
            1 => Some(Self::ProtectedAreaWrite),
            2 => Some(Self::StartupEntry),
            3 => Some(Self::RecoveryPointDelete),
            4 => Some(Self::OtherProcessMemory),
            5 => Some(Self::DebuggerAttach),
            _ => None,
        }
    }
}

/// A file change (same list as `wraith::behavior::FileChange`).
#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FileChange {
    Overwrite = 1,
    Rename = 2,
    Delete = 3,
    Create = 4,
}

impl FileChange {
    const fn from_raw(raw: u8) -> Option<Self> {
        match raw {
            1 => Some(Self::Overwrite),
            2 => Some(Self::Rename),
            3 => Some(Self::Delete),
            4 => Some(Self::Create),
            _ => None,
        }
    }
}

/// A sign of hiding (same list as `wraith::behavior::HidingSign`).
#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HidingSign {
    DeletedOwnProgramFile = 1,
    TookSystemProgramName = 2,
    HiddenFromProcessList = 3,
}

impl HidingSign {
    const fn from_raw(raw: u8) -> Option<Self> {
        match raw {
            1 => Some(Self::DeletedOwnProgramFile),
            2 => Some(Self::TookSystemProgramName),
            3 => Some(Self::HiddenFromProcessList),
            _ => None,
        }
    }
}

/// `FileChange` flag: the file is one of the owner's (Home, user data).
pub const FILE_OWNERS: u8 = 1;
/// `FileChange` flag: a rename changed the extension.
pub const FILE_EXTENSION_CHANGED: u8 = 2;
/// `FileChange` flag: the written content looks scrambled.
pub const FILE_SCRAMBLED: u8 = 4;
const FILE_FLAGS: u8 = FILE_OWNERS | FILE_EXTENSION_CHANGED | FILE_SCRAMBLED;

/// What one event is about, beyond the common header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Payload {
    Launch {
        origin: Origin,
        /// The program that asked for the start, or 0 for the kernel.
        parent_pid: u32,
        /// Storage's identity of the program file, or 0 if it has none.
        file_id: u64,
        /// Storage's change counter for the file, for verdict caching.
        change_counter: u64,
        /// Size of the program image in bytes.
        image_size: u64,
    },
    Guarded {
        action: GuardedAction,
        /// The other program, for memory access and debugger attach.
        target_pid: u32,
        /// What is being touched, as a class the service can name (0 if
        /// the action has none).
        target_class: u16,
    },
    FileChange {
        change: FileChange,
        /// `FILE_*` flags.
        flags: u8,
    },
    Hiding {
        sign: HidingSign,
    },
    Dropped {
        /// Notices dropped since the last one delivered.
        count: u32,
    },
}

/// One event, decoded.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Event {
    /// Matches the answer to the question; 0 for notices.
    pub sequence: u32,
    /// The program the event is about.
    pub pid: u32,
    /// Kernel monotonic time in milliseconds.
    pub at_ms: u64,
    pub payload: Payload,
}

impl Event {
    pub const fn kind(&self) -> EventKind {
        match self.payload {
            Payload::Launch { .. } => EventKind::Launch,
            Payload::Guarded { .. } => EventKind::Guarded,
            Payload::FileChange { .. } => EventKind::FileChange,
            Payload::Hiding { .. } => EventKind::Hiding,
            Payload::Dropped { .. } => EventKind::Dropped,
        }
    }
}

/// Why a record was refused.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    WrongSize,
    WrongVersion,
    UnknownKind,
    BadField,
    /// A question with sequence 0, or a notice with a sequence.
    BadSequence,
}

fn put_u16(out: &mut [u8], at: usize, value: u16) {
    out[at..at + 2].copy_from_slice(&value.to_le_bytes());
}
fn put_u32(out: &mut [u8], at: usize, value: u32) {
    out[at..at + 4].copy_from_slice(&value.to_le_bytes());
}
fn put_u64(out: &mut [u8], at: usize, value: u64) {
    out[at..at + 8].copy_from_slice(&value.to_le_bytes());
}
fn get_u16(bytes: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([bytes[at], bytes[at + 1]])
}
fn get_u32(bytes: &[u8], at: usize) -> u32 {
    let mut raw = [0u8; 4];
    raw.copy_from_slice(&bytes[at..at + 4]);
    u32::from_le_bytes(raw)
}
fn get_u64(bytes: &[u8], at: usize) -> u64 {
    let mut raw = [0u8; 8];
    raw.copy_from_slice(&bytes[at..at + 8]);
    u64::from_le_bytes(raw)
}

// Header: version u16 @0, kind u16 @2, sequence u32 @4, pid u32 @8,
// reserved u32 @12, at_ms u64 @16. Payload from @24; the rest stays zero.
const PAYLOAD: usize = 24;

/// Writes `event` as one 64-byte record. Every byte is written, so no
/// kernel memory leaks through padding.
pub fn encode(event: &Event, out: &mut [u8; EVENT_SIZE]) {
    *out = [0; EVENT_SIZE];
    put_u16(out, 0, WRAITH_HOOK_VERSION);
    put_u16(out, 2, event.kind() as u16);
    put_u32(out, 4, event.sequence);
    put_u32(out, 8, event.pid);
    put_u64(out, 16, event.at_ms);
    match event.payload {
        Payload::Launch {
            origin,
            parent_pid,
            file_id,
            change_counter,
            image_size,
        } => {
            out[PAYLOAD] = origin as u8;
            put_u32(out, PAYLOAD + 4, parent_pid);
            put_u64(out, PAYLOAD + 8, file_id);
            put_u64(out, PAYLOAD + 16, change_counter);
            put_u64(out, PAYLOAD + 24, image_size);
        }
        Payload::Guarded {
            action,
            target_pid,
            target_class,
        } => {
            out[PAYLOAD] = action as u8;
            put_u16(out, PAYLOAD + 2, target_class);
            put_u32(out, PAYLOAD + 4, target_pid);
        }
        Payload::FileChange { change, flags } => {
            out[PAYLOAD] = change as u8;
            out[PAYLOAD + 1] = flags & FILE_FLAGS;
        }
        Payload::Hiding { sign } => out[PAYLOAD] = sign as u8,
        Payload::Dropped { count } => put_u32(out, PAYLOAD + 4, count),
    }
}

/// Reads one event record (the WRAITH service's side, and the tests').
pub fn decode(bytes: &[u8]) -> Result<Event, DecodeError> {
    if bytes.len() != EVENT_SIZE {
        return Err(DecodeError::WrongSize);
    }
    if get_u16(bytes, 0) != WRAITH_HOOK_VERSION {
        return Err(DecodeError::WrongVersion);
    }
    let kind = EventKind::from_raw(get_u16(bytes, 2)).ok_or(DecodeError::UnknownKind)?;
    let sequence = get_u32(bytes, 4);
    if kind.is_question() != (sequence != 0) {
        return Err(DecodeError::BadSequence);
    }
    if get_u32(bytes, 12) != 0 {
        return Err(DecodeError::BadField);
    }
    let p = &bytes[PAYLOAD..];
    let payload = match kind {
        EventKind::Launch => Payload::Launch {
            origin: Origin::from_raw(p[0]).ok_or(DecodeError::BadField)?,
            parent_pid: get_u32(p, 4),
            file_id: get_u64(p, 8),
            change_counter: get_u64(p, 16),
            image_size: get_u64(p, 24),
        },
        EventKind::Guarded => Payload::Guarded {
            action: GuardedAction::from_raw(p[0]).ok_or(DecodeError::BadField)?,
            target_class: get_u16(p, 2),
            target_pid: get_u32(p, 4),
        },
        EventKind::FileChange => {
            if p[1] & !FILE_FLAGS != 0 {
                return Err(DecodeError::BadField);
            }
            Payload::FileChange {
                change: FileChange::from_raw(p[0]).ok_or(DecodeError::BadField)?,
                flags: p[1],
            }
        }
        EventKind::Hiding => Payload::Hiding {
            sign: HidingSign::from_raw(p[0]).ok_or(DecodeError::BadField)?,
        },
        EventKind::Dropped => Payload::Dropped {
            count: get_u32(p, 4),
        },
    };
    Ok(Event {
        sequence,
        pid: get_u32(bytes, 8),
        at_ms: get_u64(bytes, 16),
        payload,
    })
}

/// The service's answer to a question.
#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Answer {
    Allow = 1,
    Block = 2,
}

/// Answer record: version u16 @0, kind u16 @2 (always 0x100), sequence u32
/// @4, answer u8 @8, the rest zero.
const ANSWER_KIND: u16 = 0x100;

pub fn encode_answer(sequence: u32, answer: Answer, out: &mut [u8; ANSWER_SIZE]) {
    *out = [0; ANSWER_SIZE];
    put_u16(out, 0, WRAITH_HOOK_VERSION);
    put_u16(out, 2, ANSWER_KIND);
    put_u32(out, 4, sequence);
    out[8] = answer as u8;
}

/// Reads an answer record. Anything malformed is refused, and the kernel
/// then treats the question as unanswered.
pub fn decode_answer(bytes: &[u8]) -> Result<(u32, Answer), DecodeError> {
    if bytes.len() != ANSWER_SIZE {
        return Err(DecodeError::WrongSize);
    }
    if get_u16(bytes, 0) != WRAITH_HOOK_VERSION {
        return Err(DecodeError::WrongVersion);
    }
    if get_u16(bytes, 2) != ANSWER_KIND {
        return Err(DecodeError::UnknownKind);
    }
    let sequence = get_u32(bytes, 4);
    if sequence == 0 {
        return Err(DecodeError::BadSequence);
    }
    if bytes[9..].iter().any(|&b| b != 0) {
        return Err(DecodeError::BadField);
    }
    let answer = match bytes[8] {
        1 => Answer::Allow,
        2 => Answer::Block,
        _ => return Err(DecodeError::BadField),
    };
    Ok((sequence, answer))
}

/// What the kernel does with a program start when no answer came: the
/// service is not running, did not answer in time, or answered with a
/// malformed record.
///
/// - Before any WRAITH service has registered since boot (`armed` false:
///   this build has no service yet, or it has not started), the program
///   runs. WRAITH's checks cannot be applied without WRAITH.
/// - Once armed, WRAITH's own rule applies (`wraith::launch::
///   decide_without_service`, WRAITH.md §3.2): the base system and signed
///   packages run; anything else is not started. An origin Storage could
///   not give counts as "anything else".
pub const fn launch_without_answer(origin: Origin, armed: bool) -> Answer {
    if !armed {
        return Answer::Allow;
    }
    match origin {
        Origin::BaseSystem | Origin::SignedPackage => Answer::Allow,
        Origin::Unknown | Origin::LocalBuild | Origin::FromOutside => Answer::Block,
    }
}

/// What the kernel does with a guarded action when no answer came: it is
/// allowed. Behavior monitoring must never stop the system from working
/// (WRAITH_PROTECTIONS.md §5.1).
pub const fn guarded_without_answer() -> Answer {
    Answer::Allow
}

/// Milliseconds since boot from the 100 Hz timer's tick count.
pub const fn ticks_to_ms(ticks: u64) -> u64 {
    ticks.saturating_mul(10)
}

/// Timer ticks of the 100 Hz timer the kernel waits for an answer.
pub const ANSWER_TIMEOUT_TICKS: u64 = ANSWER_TIMEOUT_MS / 10;

// C ABI.

/// C ABI: encode a launch question. Returns 0, or -22 for a NULL buffer,
/// sequence 0 or an origin above 4.
///
/// # Safety
/// `out` must be NULL or point to 64 writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_wraith_encode_launch(
    out: *mut u8,
    sequence: u32,
    pid: u32,
    at_ms: u64,
    origin: u8,
    parent_pid: u32,
    file_id: u64,
    change_counter: u64,
    image_size: u64,
) -> i32 {
    let Some(origin) = Origin::from_raw(origin) else {
        return -22;
    };
    if out.is_null() || sequence == 0 {
        return -22;
    }
    let event = Event {
        sequence,
        pid,
        at_ms,
        payload: Payload::Launch {
            origin,
            parent_pid,
            file_id,
            change_counter,
            image_size,
        },
    };
    // SAFETY: The caller guarantees 64 writable bytes at `out`.
    let out = unsafe { &mut *(out as *mut [u8; EVENT_SIZE]) };
    encode(&event, out);
    0
}

/// C ABI: encode a guarded-action question. Returns 0 or -22.
///
/// # Safety
/// `out` must be NULL or point to 64 writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_wraith_encode_guarded(
    out: *mut u8,
    sequence: u32,
    pid: u32,
    at_ms: u64,
    action: u8,
    target_pid: u32,
    target_class: u16,
) -> i32 {
    let Some(action) = GuardedAction::from_raw(action) else {
        return -22;
    };
    if out.is_null() || sequence == 0 {
        return -22;
    }
    let event = Event {
        sequence,
        pid,
        at_ms,
        payload: Payload::Guarded {
            action,
            target_pid,
            target_class,
        },
    };
    // SAFETY: As above.
    let out = unsafe { &mut *(out as *mut [u8; EVENT_SIZE]) };
    encode(&event, out);
    0
}

/// C ABI: encode a notice. `kind` 3 (file change: `a` = change, `b` =
/// flags), 4 (hiding: `a` = sign) or 5 (dropped: `count`). Returns 0 or -22.
///
/// # Safety
/// `out` must be NULL or point to 64 writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_wraith_encode_notice(
    out: *mut u8,
    kind: u16,
    pid: u32,
    at_ms: u64,
    a: u8,
    b: u8,
    count: u32,
) -> i32 {
    let payload = match EventKind::from_raw(kind) {
        Some(EventKind::FileChange) => match FileChange::from_raw(a) {
            Some(change) if b & !FILE_FLAGS == 0 => Payload::FileChange { change, flags: b },
            _ => return -22,
        },
        Some(EventKind::Hiding) => match HidingSign::from_raw(a) {
            Some(sign) => Payload::Hiding { sign },
            None => return -22,
        },
        Some(EventKind::Dropped) => Payload::Dropped { count },
        _ => return -22,
    };
    if out.is_null() {
        return -22;
    }
    let event = Event {
        sequence: 0,
        pid,
        at_ms,
        payload,
    };
    // SAFETY: As above.
    let out = unsafe { &mut *(out as *mut [u8; EVENT_SIZE]) };
    encode(&event, out);
    0
}

/// C ABI: read an answer record of `length` bytes. Returns 1 (allow) or 2
/// (block) and stores the sequence, or 0 for anything malformed.
///
/// # Safety
/// `bytes` must point to `length` readable bytes; `sequence_out` must be
/// NULL or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_wraith_decode_answer(
    bytes: *const u8,
    length: usize,
    sequence_out: *mut u32,
) -> u8 {
    if bytes.is_null() || sequence_out.is_null() {
        return 0;
    }
    // SAFETY: The caller guarantees `length` readable bytes.
    let bytes = unsafe { core::slice::from_raw_parts(bytes, length) };
    match decode_answer(bytes) {
        Ok((sequence, answer)) => {
            // SAFETY: Checked non-null; the caller guarantees it is writable.
            unsafe { sequence_out.write(sequence) };
            answer as u8
        }
        Err(_) => 0,
    }
}

/// C ABI: `launch_without_answer`. Returns 1 (allow) or 2 (block); an
/// origin above 4 counts as unknown.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_wraith_launch_without_answer(origin: u8, armed: u8) -> u8 {
    let origin = match Origin::from_raw(origin) {
        Some(origin) => origin,
        None => Origin::Unknown,
    };
    launch_without_answer(origin, armed != 0) as u8
}

#[cfg(test)]
mod tests {
    use super::*;

    fn round_trip(event: Event) {
        let mut bytes = [0xAAu8; EVENT_SIZE];
        encode(&event, &mut bytes);
        assert_eq!(decode(&bytes), Ok(event));
    }

    #[test]
    fn every_kind_round_trips() {
        round_trip(Event {
            sequence: 7,
            pid: 42,
            at_ms: 123_456,
            payload: Payload::Launch {
                origin: Origin::FromOutside,
                parent_pid: 3,
                file_id: 0x1122_3344_5566_7788,
                change_counter: 9,
                image_size: 65_536,
            },
        });
        round_trip(Event {
            sequence: u32::MAX,
            pid: 5,
            at_ms: 1,
            payload: Payload::Guarded {
                action: GuardedAction::DebuggerAttach,
                target_pid: 6,
                target_class: 2,
            },
        });
        round_trip(Event {
            sequence: 0,
            pid: 8,
            at_ms: u64::MAX,
            payload: Payload::FileChange {
                change: FileChange::Rename,
                flags: FILE_OWNERS | FILE_EXTENSION_CHANGED,
            },
        });
        round_trip(Event {
            sequence: 0,
            pid: 9,
            at_ms: 0,
            payload: Payload::Hiding {
                sign: HidingSign::TookSystemProgramName,
            },
        });
        round_trip(Event {
            sequence: 0,
            pid: 0,
            at_ms: 10,
            payload: Payload::Dropped { count: 17 },
        });
    }

    #[test]
    fn encoding_leaves_nothing_behind_in_unused_bytes() {
        let mut bytes = [0xAAu8; EVENT_SIZE];
        encode(
            &Event {
                sequence: 0,
                pid: 1,
                at_ms: 2,
                payload: Payload::Hiding {
                    sign: HidingSign::HiddenFromProcessList,
                },
            },
            &mut bytes,
        );
        assert!(bytes[PAYLOAD + 1..].iter().all(|&b| b == 0));
        assert!(bytes[12..16].iter().all(|&b| b == 0));
    }

    #[test]
    fn malformed_events_are_refused() {
        let mut bytes = [0u8; EVENT_SIZE];
        encode(
            &Event {
                sequence: 1,
                pid: 1,
                at_ms: 0,
                payload: Payload::Launch {
                    origin: Origin::BaseSystem,
                    parent_pid: 0,
                    file_id: 0,
                    change_counter: 0,
                    image_size: 4,
                },
            },
            &mut bytes,
        );
        assert_eq!(decode(&bytes[..63]), Err(DecodeError::WrongSize));
        let mut bad = bytes;
        bad[0] = 2;
        assert_eq!(decode(&bad), Err(DecodeError::WrongVersion));
        bad = bytes;
        bad[2] = 9;
        assert_eq!(decode(&bad), Err(DecodeError::UnknownKind));
        bad = bytes;
        bad[4..8].copy_from_slice(&[0; 4]);
        assert_eq!(decode(&bad), Err(DecodeError::BadSequence));
        bad = bytes;
        bad[PAYLOAD] = 5;
        assert_eq!(decode(&bad), Err(DecodeError::BadField));
        bad = bytes;
        bad[12] = 1;
        assert_eq!(decode(&bad), Err(DecodeError::BadField));
        // A notice must not carry a sequence.
        let mut notice = [0u8; EVENT_SIZE];
        encode(
            &Event {
                sequence: 0,
                pid: 1,
                at_ms: 0,
                payload: Payload::Dropped { count: 1 },
            },
            &mut notice,
        );
        notice[4] = 1;
        assert_eq!(decode(&notice), Err(DecodeError::BadSequence));
        // Unknown file flags.
        let mut file = [0u8; EVENT_SIZE];
        encode(
            &Event {
                sequence: 0,
                pid: 1,
                at_ms: 0,
                payload: Payload::FileChange {
                    change: FileChange::Create,
                    flags: FILE_SCRAMBLED,
                },
            },
            &mut file,
        );
        file[PAYLOAD + 1] = 8;
        assert_eq!(decode(&file), Err(DecodeError::BadField));
    }

    #[test]
    fn answers_round_trip_and_malformed_ones_are_refused() {
        let mut bytes = [0xFFu8; ANSWER_SIZE];
        encode_answer(12, Answer::Block, &mut bytes);
        assert_eq!(decode_answer(&bytes), Ok((12, Answer::Block)));
        encode_answer(1, Answer::Allow, &mut bytes);
        assert_eq!(decode_answer(&bytes), Ok((1, Answer::Allow)));
        assert_eq!(decode_answer(&bytes[..15]), Err(DecodeError::WrongSize));
        let mut bad = bytes;
        bad[8] = 3;
        assert_eq!(decode_answer(&bad), Err(DecodeError::BadField));
        bad = bytes;
        bad[15] = 1;
        assert_eq!(decode_answer(&bad), Err(DecodeError::BadField));
        bad = bytes;
        bad[4..8].copy_from_slice(&[0; 4]);
        assert_eq!(decode_answer(&bad), Err(DecodeError::BadSequence));
        bad = bytes;
        bad[2] = 1;
        assert_eq!(decode_answer(&bad), Err(DecodeError::UnknownKind));
        bad = bytes;
        bad[0] = 0;
        assert_eq!(decode_answer(&bad), Err(DecodeError::WrongVersion));
    }

    #[test]
    fn no_answer_rules() {
        // Not armed: everything runs.
        for origin in [
            Origin::Unknown,
            Origin::BaseSystem,
            Origin::SignedPackage,
            Origin::LocalBuild,
            Origin::FromOutside,
        ] {
            assert_eq!(launch_without_answer(origin, false), Answer::Allow);
        }
        // Armed: WRAITH.md §3.2.
        assert_eq!(
            launch_without_answer(Origin::BaseSystem, true),
            Answer::Allow
        );
        assert_eq!(
            launch_without_answer(Origin::SignedPackage, true),
            Answer::Allow
        );
        assert_eq!(
            launch_without_answer(Origin::LocalBuild, true),
            Answer::Block
        );
        assert_eq!(
            launch_without_answer(Origin::FromOutside, true),
            Answer::Block
        );
        assert_eq!(launch_without_answer(Origin::Unknown, true), Answer::Block);
        assert_eq!(guarded_without_answer(), Answer::Allow);
        assert_eq!(starstruck_rust_wraith_launch_without_answer(9, 1), 2);
        assert_eq!(starstruck_rust_wraith_launch_without_answer(1, 1), 1);
        assert_eq!(starstruck_rust_wraith_launch_without_answer(4, 0), 1);
        assert_eq!(ANSWER_TIMEOUT_TICKS, 200);
        assert_eq!(ticks_to_ms(3), 30);
        assert_eq!(ticks_to_ms(u64::MAX), u64::MAX);
    }

    #[test]
    fn c_encoders_check_their_arguments() {
        let mut bytes = [0u8; EVENT_SIZE];
        // SAFETY: `bytes` is 64 writable bytes.
        unsafe {
            assert_eq!(
                starstruck_rust_wraith_encode_launch(bytes.as_mut_ptr(), 3, 4, 5, 3, 1, 2, 3, 4),
                0
            );
            assert_eq!(decode(&bytes).unwrap().kind(), EventKind::Launch);
            assert_eq!(
                starstruck_rust_wraith_encode_launch(bytes.as_mut_ptr(), 0, 4, 5, 3, 1, 2, 3, 4),
                -22
            );
            assert_eq!(
                starstruck_rust_wraith_encode_launch(bytes.as_mut_ptr(), 1, 4, 5, 5, 1, 2, 3, 4),
                -22
            );
            assert_eq!(
                starstruck_rust_wraith_encode_launch(core::ptr::null_mut(), 1, 4, 5, 1, 1, 2, 3, 4),
                -22
            );
            assert_eq!(
                starstruck_rust_wraith_encode_guarded(bytes.as_mut_ptr(), 2, 1, 0, 4, 9, 0),
                0
            );
            assert_eq!(decode(&bytes).unwrap().kind(), EventKind::Guarded);
            assert_eq!(
                starstruck_rust_wraith_encode_guarded(bytes.as_mut_ptr(), 2, 1, 0, 6, 9, 0),
                -22
            );
            assert_eq!(
                starstruck_rust_wraith_encode_notice(bytes.as_mut_ptr(), 3, 1, 0, 1, 7, 0),
                0
            );
            assert_eq!(decode(&bytes).unwrap().kind(), EventKind::FileChange);
            assert_eq!(
                starstruck_rust_wraith_encode_notice(bytes.as_mut_ptr(), 3, 1, 0, 1, 8, 0),
                -22
            );
            assert_eq!(
                starstruck_rust_wraith_encode_notice(bytes.as_mut_ptr(), 5, 1, 0, 0, 0, 4),
                0
            );
            assert_eq!(
                decode(&bytes).unwrap().payload,
                Payload::Dropped { count: 4 }
            );
            assert_eq!(
                starstruck_rust_wraith_encode_notice(bytes.as_mut_ptr(), 1, 1, 0, 1, 0, 0),
                -22
            );
            let mut answer = [0u8; ANSWER_SIZE];
            encode_answer(77, Answer::Block, &mut answer);
            let mut sequence = 0u32;
            assert_eq!(
                starstruck_rust_wraith_decode_answer(answer.as_ptr(), ANSWER_SIZE, &mut sequence),
                2
            );
            assert_eq!(sequence, 77);
            assert_eq!(
                starstruck_rust_wraith_decode_answer(answer.as_ptr(), 4, &mut sequence),
                0
            );
        }
    }
}
