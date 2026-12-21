//! C ABI for first-boot setup: the flow rules in [`crate::setup_flow`], the
//! name rules in [`crate::account_names`] and the setup-state record in
//! [`crate::setup_state`], for the setup screens drawn by
//! `kernel/x86_64/setup_screen.c` and the boot code that will load and save
//! the record once Storage gives it a place on disk.
//!
//! The flow state lives in caller-owned storage of
//! [`SETUP_FLOW_STORAGE_BYTES`] bytes, aligned to 8, that only these functions
//! touch. Every function checks its pointers and treats name bytes as
//! untrusted input.

use crate::account_names::{
    NameError, check_computer_name, check_display_name, check_user_name, suggest_user_name,
};
use crate::setup_flow::{Action, Effects, FlowError, Screen, SetupFlow};
use crate::setup_state::{
    RECORD_SIZE, SetupDecision, SetupState, SetupStateRecord, Slot, decide, select, slot_to_write,
};

/// Bytes of storage the caller provides for one flow (aligned to 8).
pub const SETUP_FLOW_STORAGE_BYTES: usize = 16;

const _: () = assert!(core::mem::size_of::<SetupFlow>() <= SETUP_FLOW_STORAGE_BYTES);
const _: () = assert!(core::mem::align_of::<SetupFlow>() <= 8);

/// Effect bits returned by [`starstruck_setup_flow_handle`] and
/// [`starstruck_setup_flow_note_input`].
pub const SETUP_EFFECT_WRITE_IN_PROGRESS: u32 = 1 << 0;
pub const SETUP_EFFECT_HASH_PASSWORD: u32 = 1 << 1;
pub const SETUP_EFFECT_WIPE_PASSWORD: u32 = 1 << 2;
pub const SETUP_EFFECT_RESET_SCREEN: u32 = 1 << 3;
pub const SETUP_EFFECT_COMMIT: u32 = 1 << 4;
/// Bits 8..15 hold the screen number (1 to 8) to reset to its defaults.
pub const SETUP_EFFECT_RESET_SHIFT: u32 = 8;

/// Actions, as numbers for C.
pub const SETUP_ACTION_NEXT: u32 = 1;
pub const SETUP_ACTION_BACK: u32 = 2;
pub const SETUP_ACTION_SKIP: u32 = 3;
pub const SETUP_ACTION_CHANGE: u32 = 4;
pub const SETUP_ACTION_FINISH: u32 = 5;

/// Results of [`starstruck_setup_flow_handle`]: 0 is success.
pub const SETUP_OK: u32 = 0;
pub const SETUP_ERROR_NOT_READY: u32 = 1;
pub const SETUP_ERROR_PASSWORD_MISSING: u32 = 2;
pub const SETUP_ERROR_NOT_SKIPPABLE: u32 = 3;
pub const SETUP_ERROR_NO_BACK: u32 = 4;
pub const SETUP_ERROR_USE_FINISH: u32 = 5;
pub const SETUP_ERROR_NOT_ON_REVIEW: u32 = 6;
pub const SETUP_ERROR_BAD_CHANGE_TARGET: u32 = 7;
pub const SETUP_ERROR_INCOMPLETE: u32 = 8;
pub const SETUP_ERROR_FINISHED: u32 = 9;
pub const SETUP_ERROR_BAD_ARGUMENT: u32 = 10;

fn screen_from_number(number: u32) -> Option<Screen> {
    Screen::ALL
        .iter()
        .copied()
        .find(|screen| u32::from(screen.number()) == number)
}

fn effects_bits(fx: Effects) -> u32 {
    let mut bits = 0;
    if fx.write_in_progress {
        bits |= SETUP_EFFECT_WRITE_IN_PROGRESS;
    }
    if fx.hash_password {
        bits |= SETUP_EFFECT_HASH_PASSWORD;
    }
    if fx.wipe_typed_password {
        bits |= SETUP_EFFECT_WIPE_PASSWORD;
    }
    if let Some(screen) = fx.reset_to_defaults {
        bits |=
            SETUP_EFFECT_RESET_SCREEN | (u32::from(screen.number()) << SETUP_EFFECT_RESET_SHIFT);
    }
    if fx.commit {
        bits |= SETUP_EFFECT_COMMIT;
    }
    bits
}

fn error_code(error: FlowError) -> u32 {
    match error {
        FlowError::NotReady => SETUP_ERROR_NOT_READY,
        FlowError::PasswordMissing => SETUP_ERROR_PASSWORD_MISSING,
        FlowError::NotSkippable => SETUP_ERROR_NOT_SKIPPABLE,
        FlowError::NoBack => SETUP_ERROR_NO_BACK,
        FlowError::UseFinish => SETUP_ERROR_USE_FINISH,
        FlowError::NotOnReview => SETUP_ERROR_NOT_ON_REVIEW,
        FlowError::BadChangeTarget => SETUP_ERROR_BAD_CHANGE_TARGET,
        FlowError::Incomplete(_) => SETUP_ERROR_INCOMPLETE,
        FlowError::Finished => SETUP_ERROR_FINISHED,
    }
}

/// # Safety
/// `storage` must be null or point to [`SETUP_FLOW_STORAGE_BYTES`] writable
/// bytes aligned to 8 that are not in use by anything else.
unsafe fn flow_mut<'a>(storage: *mut u8) -> Option<&'a mut SetupFlow> {
    if storage.is_null() || !(storage as usize).is_multiple_of(8) {
        return None;
    }
    // SAFETY: checked non-null and aligned; the caller promises the storage
    // was set up by `starstruck_setup_flow_init` and is not aliased.
    Some(unsafe { &mut *(storage as *mut SetupFlow) })
}

/// Start a fresh flow on the Welcome screen. Returns 1, or 0 for bad storage.
///
/// # Safety
/// `storage` must point to [`SETUP_FLOW_STORAGE_BYTES`] writable bytes
/// aligned to 8.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_setup_flow_init(storage: *mut u8) -> u32 {
    if storage.is_null() || !(storage as usize).is_multiple_of(8) {
        return 0;
    }
    // SAFETY: checked non-null and aligned; size is checked at compile time.
    unsafe { core::ptr::write(storage as *mut SetupFlow, SetupFlow::new()) };
    1
}

/// The current screen number (1 to 8), or 0 for bad storage.
///
/// # Safety
/// `storage` must have been set up by [`starstruck_setup_flow_init`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_setup_flow_screen(storage: *mut u8) -> u32 {
    // SAFETY: forwarded caller contract.
    unsafe { flow_mut(storage) }.map_or(0, |flow| u32::from(flow.screen().number()))
}

/// 1 once Finish has been accepted.
///
/// # Safety
/// `storage` must have been set up by [`starstruck_setup_flow_init`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_setup_flow_finished(storage: *mut u8) -> u32 {
    // SAFETY: forwarded caller contract.
    unsafe { flow_mut(storage) }.map_or(0, |flow| u32::from(flow.is_finished()))
}

/// 1 when Skip may be shown on the current screen.
///
/// # Safety
/// `storage` must have been set up by [`starstruck_setup_flow_init`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_setup_flow_can_skip(storage: *mut u8) -> u32 {
    // SAFETY: forwarded caller contract.
    unsafe { flow_mut(storage) }.map_or(0, |flow| u32::from(flow.can_skip()))
}

/// 1 when Back may be shown on the current screen.
///
/// # Safety
/// `storage` must have been set up by [`starstruck_setup_flow_init`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_setup_flow_can_go_back(storage: *mut u8) -> u32 {
    // SAFETY: forwarded caller contract.
    unsafe { flow_mut(storage) }.map_or(0, |flow| u32::from(flow.can_go_back()))
}

/// 1 when screen `number` was skipped and so keeps its defaults.
///
/// # Safety
/// `storage` must have been set up by [`starstruck_setup_flow_init`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_setup_flow_skipped(storage: *mut u8, number: u32) -> u32 {
    // SAFETY: forwarded caller contract.
    let Some(flow) = (unsafe { flow_mut(storage) }) else {
        return 0;
    };
    screen_from_number(number).map_or(0, |screen| u32::from(flow.is_skipped(screen)))
}

/// The owner typed or clicked something. Returns effect bits.
///
/// # Safety
/// `storage` must have been set up by [`starstruck_setup_flow_init`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_setup_flow_note_input(storage: *mut u8) -> u32 {
    // SAFETY: forwarded caller contract.
    unsafe { flow_mut(storage) }.map_or(0, |flow| effects_bits(flow.note_input()))
}

/// The owner typed a password on the Account screen (ignored elsewhere).
///
/// # Safety
/// `storage` must have been set up by [`starstruck_setup_flow_init`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_setup_flow_note_password_typed(storage: *mut u8) {
    // SAFETY: forwarded caller contract.
    if let Some(flow) = unsafe { flow_mut(storage) } {
        flow.note_password_typed();
    }
}

/// Apply an action. `target` is the screen number for Change, else ignored.
/// On success returns [`SETUP_OK`] and writes effect bits to `effects_out`
/// (if not null); otherwise returns an error code and changes nothing.
///
/// # Safety
/// `storage` must have been set up by [`starstruck_setup_flow_init`];
/// `effects_out` must be null or point to a writable `u32`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_setup_flow_handle(
    storage: *mut u8,
    action: u32,
    target: u32,
    ready: u32,
    effects_out: *mut u32,
) -> u32 {
    // SAFETY: forwarded caller contract.
    let Some(flow) = (unsafe { flow_mut(storage) }) else {
        return SETUP_ERROR_BAD_ARGUMENT;
    };
    let action = match action {
        SETUP_ACTION_NEXT => Action::Next,
        SETUP_ACTION_BACK => Action::Back,
        SETUP_ACTION_SKIP => Action::Skip,
        SETUP_ACTION_CHANGE => match screen_from_number(target) {
            Some(screen) => Action::Change(screen),
            None => return SETUP_ERROR_BAD_ARGUMENT,
        },
        SETUP_ACTION_FINISH => Action::Finish,
        _ => return SETUP_ERROR_BAD_ARGUMENT,
    };
    match flow.handle(action, ready != 0) {
        Ok(fx) => {
            if !effects_out.is_null() {
                // SAFETY: checked non-null; caller promises it is writable.
                unsafe { *effects_out = effects_bits(fx) };
            }
            SETUP_OK
        }
        Err(error) => error_code(error),
    }
}

/// Name check results: 0 is valid.
pub const NAME_OK: u32 = 0;
pub const NAME_EMPTY: u32 = 1;
pub const NAME_TOO_LONG: u32 = 2;
pub const NAME_BAD_FIRST_CHAR: u32 = 3;
pub const NAME_BAD_CHAR: u32 = 4;
pub const NAME_BAD_LAST_CHAR: u32 = 5;
pub const NAME_RESERVED: u32 = 6;
pub const NAME_BLANK: u32 = 7;
pub const NAME_REVEALS_OWNER: u32 = 8;
/// Not valid UTF-8, or a null pointer with a non-zero length.
pub const NAME_BAD_ENCODING: u32 = 9;

fn name_code(result: Result<(), NameError>) -> u32 {
    match result {
        Ok(()) => NAME_OK,
        Err(NameError::Empty) => NAME_EMPTY,
        Err(NameError::TooLong) => NAME_TOO_LONG,
        Err(NameError::BadFirstChar) => NAME_BAD_FIRST_CHAR,
        Err(NameError::BadChar) => NAME_BAD_CHAR,
        Err(NameError::BadLastChar) => NAME_BAD_LAST_CHAR,
        Err(NameError::Reserved) => NAME_RESERVED,
        Err(NameError::Blank) => NAME_BLANK,
        Err(NameError::RevealsOwner) => NAME_REVEALS_OWNER,
    }
}

/// # Safety
/// `bytes` must be null with `length` 0, or point to `length` readable bytes.
unsafe fn name_str<'a>(bytes: *const u8, length: usize) -> Option<&'a str> {
    if bytes.is_null() {
        return if length == 0 { Some("") } else { None };
    }
    // Longer than any name rule allows: no need to read it all.
    let length = length.min(1024);
    // SAFETY: caller promises `length` readable bytes.
    let slice = unsafe { core::slice::from_raw_parts(bytes, length) };
    core::str::from_utf8(slice).ok()
}

/// Check a user name of `length` bytes. Returns a `NAME_*` code.
///
/// # Safety
/// `bytes` must be null with `length` 0, or point to `length` readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_check_user_name(bytes: *const u8, length: usize) -> u32 {
    if length > 1024 {
        return NAME_TOO_LONG;
    }
    // SAFETY: forwarded caller contract.
    unsafe { name_str(bytes, length) }
        .map_or(NAME_BAD_ENCODING, |name| name_code(check_user_name(name)))
}

/// Check a display name of `length` bytes. Returns a `NAME_*` code.
///
/// # Safety
/// `bytes` must be null with `length` 0, or point to `length` readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_check_display_name(bytes: *const u8, length: usize) -> u32 {
    if length > 1024 {
        return NAME_TOO_LONG;
    }
    // SAFETY: forwarded caller contract.
    unsafe { name_str(bytes, length) }.map_or(NAME_BAD_ENCODING, |name| {
        name_code(check_display_name(name))
    })
}

/// Check a computer name against the owner's user name. Returns a `NAME_*`
/// code.
///
/// # Safety
/// Each pointer must be null with its length 0, or point to that many
/// readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_check_computer_name(
    bytes: *const u8,
    length: usize,
    user: *const u8,
    user_length: usize,
) -> u32 {
    if length > 1024 || user_length > 1024 {
        return NAME_TOO_LONG;
    }
    // SAFETY: forwarded caller contract.
    let (Some(name), Some(user)) = (unsafe { name_str(bytes, length) }, unsafe {
        name_str(user, user_length)
    }) else {
        return NAME_BAD_ENCODING;
    };
    name_code(check_computer_name(name, user))
}

/// Write a suggested user name for `display` into `out` as a NUL-terminated
/// string. Returns its length, or 0 if `out` is too small (needs 33 bytes)
/// or the display name is not valid UTF-8.
///
/// # Safety
/// `display` must be null with `length` 0, or point to `length` readable
/// bytes; `out` must point to `capacity` writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_suggest_user_name(
    display: *const u8,
    length: usize,
    out: *mut u8,
    capacity: usize,
) -> usize {
    if out.is_null() || capacity == 0 || length > 1024 {
        return 0;
    }
    // SAFETY: forwarded caller contract.
    let Some(display) = (unsafe { name_str(display, length) }) else {
        return 0;
    };
    let suggestion = suggest_user_name(display);
    let text = suggestion.as_str().as_bytes();
    if text.len() + 1 > capacity {
        return 0;
    }
    // SAFETY: `out` has `capacity` writable bytes, checked above.
    unsafe {
        core::ptr::copy_nonoverlapping(text.as_ptr(), out, text.len());
        *out.add(text.len()) = 0;
    }
    text.len()
}

/// Boot decisions from [`starstruck_setup_state_decide`].
pub const SETUP_DECIDE_RUN_SETUP: u32 = 1;
pub const SETUP_DECIDE_LOGIN: u32 = 2;
pub const SETUP_DECIDE_LOGIN_RECORD_MISMATCH: u32 = 3;
pub const SETUP_DECIDE_RECOVERY_NEEDED: u32 = 4;

/// Record states for [`starstruck_setup_state_next_record`].
pub const SETUP_RECORD_IN_PROGRESS: u32 = 2;
pub const SETUP_RECORD_COMPLETE: u32 = 3;

/// Slots, as numbers for C.
pub const SETUP_SLOT_A: u32 = 1;
pub const SETUP_SLOT_B: u32 = 2;

/// # Safety
/// `bytes` must be null, or point to `length` readable bytes.
unsafe fn slot_bytes<'a>(bytes: *const u8, length: usize) -> &'a [u8] {
    if bytes.is_null() {
        return &[];
    }
    // A record is 32 bytes; never read more than one record's worth.
    let length = length.min(RECORD_SIZE);
    // SAFETY: caller promises `length` readable bytes; we read no more.
    unsafe { core::slice::from_raw_parts(bytes, length) }
}

/// # Safety
/// As [`slot_bytes`], for both slots.
unsafe fn current_record(
    slot_a: *const u8,
    a_length: usize,
    slot_b: *const u8,
    b_length: usize,
) -> Option<(Slot, SetupStateRecord)> {
    // SAFETY: forwarded caller contract.
    let (a, b) = unsafe { (slot_bytes(slot_a, a_length), slot_bytes(slot_b, b_length)) };
    select(a, b)
}

/// What to start at boot, from the two saved record copies as read from
/// disk (either may be null or damaged: it is checked here) and whether a
/// human account exists. Returns a `SETUP_DECIDE_*` value.
///
/// # Safety
/// Each slot pointer must be null, or point to that many readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_setup_state_decide(
    slot_a: *const u8,
    a_length: usize,
    slot_b: *const u8,
    b_length: usize,
    has_account: u32,
) -> u32 {
    // SAFETY: forwarded caller contract.
    let current = unsafe { current_record(slot_a, a_length, slot_b, b_length) };
    match decide(current.as_ref().map(|(_, record)| record), has_account != 0) {
        SetupDecision::RunSetup => SETUP_DECIDE_RUN_SETUP,
        SetupDecision::LoginScreen => SETUP_DECIDE_LOGIN,
        SetupDecision::LoginScreenRecordMismatch => SETUP_DECIDE_LOGIN_RECORD_MISMATCH,
        SetupDecision::RecoveryNeeded => SETUP_DECIDE_RECOVERY_NEEDED,
    }
}

/// Build the next record (`SETUP_RECORD_IN_PROGRESS` or
/// `SETUP_RECORD_COMPLETE`) after the current one in the two slots, write its
/// 32 bytes to `out` and the slot to write it to (`SETUP_SLOT_*`, never the
/// slot holding the current record) to `slot_out`. Returns 1, or 0 for a bad
/// argument (nothing written).
///
/// # Safety
/// Each slot pointer must be null, or point to that many readable bytes;
/// `out` must point to `out_capacity` writable bytes and `slot_out` to a
/// writable `u32`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_setup_state_next_record(
    slot_a: *const u8,
    a_length: usize,
    slot_b: *const u8,
    b_length: usize,
    state: u32,
    out: *mut u8,
    out_capacity: usize,
    slot_out: *mut u32,
) -> u32 {
    let state = match state {
        SETUP_RECORD_IN_PROGRESS => SetupState::InProgress,
        SETUP_RECORD_COMPLETE => SetupState::Complete,
        _ => return 0,
    };
    if out.is_null() || slot_out.is_null() || out_capacity < RECORD_SIZE {
        return 0;
    }
    // SAFETY: forwarded caller contract.
    let current = unsafe { current_record(slot_a, a_length, slot_b, b_length) };
    let record = SetupStateRecord::next(
        current.as_ref().map(|(_, record)| record),
        state,
        crate::setup_state::MAX_SCHEMA_VERSION,
    );
    let slot = slot_to_write(current.map(|(slot, _)| slot));
    let bytes = record.encode();
    // SAFETY: `out` has at least RECORD_SIZE writable bytes and `slot_out`
    // is a writable u32, both checked above.
    unsafe {
        core::ptr::copy_nonoverlapping(bytes.as_ptr(), out, RECORD_SIZE);
        *slot_out = match slot {
            Slot::A => SETUP_SLOT_A,
            Slot::B => SETUP_SLOT_B,
        };
    }
    1
}

#[cfg(test)]
mod tests {
    use super::*;

    #[repr(align(8))]
    struct Storage([u8; SETUP_FLOW_STORAGE_BYTES]);

    #[test]
    fn walk_through_the_c_interface() {
        let mut s = Storage([0xA5; SETUP_FLOW_STORAGE_BYTES]);
        let p = s.0.as_mut_ptr();
        let mut fx = 0u32;
        unsafe {
            assert_eq!(starstruck_setup_flow_init(p), 1);
            assert_eq!(starstruck_setup_flow_screen(p), 1);
            assert_eq!(starstruck_setup_flow_can_go_back(p), 0);
            assert_eq!(
                starstruck_setup_flow_note_input(p),
                SETUP_EFFECT_WRITE_IN_PROGRESS
            );
            assert_eq!(
                starstruck_setup_flow_handle(p, SETUP_ACTION_NEXT, 0, 0, &mut fx),
                SETUP_ERROR_NOT_READY
            );
            assert_eq!(
                starstruck_setup_flow_handle(p, SETUP_ACTION_NEXT, 0, 1, &mut fx),
                SETUP_OK
            );
            assert_eq!(starstruck_setup_flow_screen(p), 2);
            assert_eq!(
                starstruck_setup_flow_handle(p, SETUP_ACTION_SKIP, 0, 0, &mut fx),
                SETUP_OK
            );
            assert_eq!(
                fx,
                SETUP_EFFECT_RESET_SCREEN | (2 << SETUP_EFFECT_RESET_SHIFT)
            );
            assert_eq!(starstruck_setup_flow_skipped(p, 2), 1);
            assert_eq!(
                starstruck_setup_flow_handle(p, SETUP_ACTION_NEXT, 0, 1, &mut fx),
                SETUP_OK
            );
            assert_eq!(starstruck_setup_flow_screen(p), 4);
            assert_eq!(
                starstruck_setup_flow_handle(p, SETUP_ACTION_NEXT, 0, 1, &mut fx),
                SETUP_ERROR_PASSWORD_MISSING
            );
            starstruck_setup_flow_note_password_typed(p);
            assert_eq!(
                starstruck_setup_flow_handle(p, SETUP_ACTION_NEXT, 0, 1, &mut fx),
                SETUP_OK
            );
            assert_eq!(fx, SETUP_EFFECT_HASH_PASSWORD);
            for _ in 5..8 {
                assert_eq!(
                    starstruck_setup_flow_handle(p, SETUP_ACTION_NEXT, 0, 1, core::ptr::null_mut()),
                    SETUP_OK
                );
            }
            assert_eq!(starstruck_setup_flow_screen(p), 8);
            assert_eq!(
                starstruck_setup_flow_handle(p, SETUP_ACTION_CHANGE, 9, 1, &mut fx),
                SETUP_ERROR_BAD_ARGUMENT
            );
            assert_eq!(
                starstruck_setup_flow_handle(p, SETUP_ACTION_CHANGE, 8, 1, &mut fx),
                SETUP_ERROR_BAD_CHANGE_TARGET
            );
            assert_eq!(
                starstruck_setup_flow_handle(p, 99, 0, 1, &mut fx),
                SETUP_ERROR_BAD_ARGUMENT
            );
            assert_eq!(
                starstruck_setup_flow_handle(p, SETUP_ACTION_FINISH, 0, 1, &mut fx),
                SETUP_OK
            );
            assert_eq!(fx, SETUP_EFFECT_COMMIT);
            assert_eq!(starstruck_setup_flow_finished(p), 1);
            assert_eq!(
                starstruck_setup_flow_handle(p, SETUP_ACTION_BACK, 0, 1, &mut fx),
                SETUP_ERROR_FINISHED
            );
        }
    }

    #[test]
    fn null_and_misaligned_storage_are_refused() {
        let mut s = Storage([0; SETUP_FLOW_STORAGE_BYTES]);
        let mut fx = 0u32;
        unsafe {
            assert_eq!(starstruck_setup_flow_init(core::ptr::null_mut()), 0);
            assert_eq!(starstruck_setup_flow_init(s.0.as_mut_ptr().add(1)), 0);
            assert_eq!(starstruck_setup_flow_screen(core::ptr::null_mut()), 0);
            assert_eq!(
                starstruck_setup_flow_handle(
                    core::ptr::null_mut(),
                    SETUP_ACTION_NEXT,
                    0,
                    1,
                    &mut fx
                ),
                SETUP_ERROR_BAD_ARGUMENT
            );
        }
    }

    #[test]
    fn name_checks_through_the_c_interface() {
        unsafe {
            assert_eq!(starstruck_check_user_name(b"script".as_ptr(), 6), NAME_OK);
            assert_eq!(
                starstruck_check_user_name(b"root".as_ptr(), 4),
                NAME_RESERVED
            );
            assert_eq!(starstruck_check_user_name(core::ptr::null(), 0), NAME_EMPTY);
            assert_eq!(
                starstruck_check_user_name(core::ptr::null(), 3),
                NAME_BAD_ENCODING
            );
            assert_eq!(starstruck_check_display_name(b"Ronan".as_ptr(), 5), NAME_OK);
            assert_eq!(
                starstruck_check_display_name(b"\xff\xfe".as_ptr(), 2),
                NAME_BAD_ENCODING
            );
            assert_eq!(
                starstruck_check_display_name(b"a\nb".as_ptr(), 3),
                NAME_BAD_CHAR
            );
            assert_eq!(
                starstruck_check_computer_name(b"starstruck".as_ptr(), 10, b"script".as_ptr(), 6),
                NAME_OK
            );
            assert_eq!(
                starstruck_check_computer_name(b"scripts-pc".as_ptr(), 10, b"script".as_ptr(), 6),
                NAME_REVEALS_OWNER
            );
            let mut out = [0xEEu8; 33];
            assert_eq!(
                starstruck_suggest_user_name(b"Ronan Allen".as_ptr(), 11, out.as_mut_ptr(), 33),
                5
            );
            assert_eq!(&out[..6], b"ronan\0");
            assert_eq!(
                starstruck_suggest_user_name(b"Ronan".as_ptr(), 5, out.as_mut_ptr(), 5),
                0
            );
            assert_eq!(
                starstruck_suggest_user_name(b"Ronan".as_ptr(), 5, core::ptr::null_mut(), 33),
                0
            );
        }
    }

    unsafe fn next(a: Option<&[u8; 32]>, b: Option<&[u8; 32]>, state: u32) -> ([u8; 32], u32) {
        let mut out = [0u8; 32];
        let mut slot = 0u32;
        let (pa, pb) = (
            a.map_or(core::ptr::null(), |x| x.as_ptr()),
            b.map_or(core::ptr::null(), |x| x.as_ptr()),
        );
        assert_eq!(
            unsafe {
                starstruck_setup_state_next_record(
                    pa,
                    32,
                    pb,
                    32,
                    state,
                    out.as_mut_ptr(),
                    32,
                    &mut slot,
                )
            },
            1
        );
        (out, slot)
    }

    unsafe fn decide_c(a: Option<&[u8; 32]>, b: Option<&[u8; 32]>, account: u32) -> u32 {
        let (pa, pb) = (
            a.map_or(core::ptr::null(), |x| x.as_ptr()),
            b.map_or(core::ptr::null(), |x| x.as_ptr()),
        );
        unsafe { starstruck_setup_state_decide(pa, 32, pb, 32, account) }
    }

    #[test]
    fn setup_runs_once_through_the_c_interface() {
        unsafe {
            // A fresh disk: nothing saved, no account.
            assert_eq!(decide_c(None, None, 0), SETUP_DECIDE_RUN_SETUP);
            // First input: IN_PROGRESS goes to slot A.
            let (rec1, slot1) = next(None, None, SETUP_RECORD_IN_PROGRESS);
            assert_eq!(slot1, SETUP_SLOT_A);
            assert_eq!(decide_c(Some(&rec1), None, 0), SETUP_DECIDE_RUN_SETUP);
            // Finish: COMPLETE goes to the other slot, B.
            let (rec2, slot2) = next(Some(&rec1), None, SETUP_RECORD_COMPLETE);
            assert_eq!(slot2, SETUP_SLOT_B);
            assert_eq!(decide_c(Some(&rec1), Some(&rec2), 1), SETUP_DECIDE_LOGIN);
            // A torn write of B leaves A: setup again, never a lost account.
            let mut torn = rec2;
            torn[20] ^= 1;
            assert_eq!(
                decide_c(Some(&rec1), Some(&torn), 0),
                SETUP_DECIDE_RUN_SETUP
            );
            // Complete but the account is gone: recovery, not setup.
            assert_eq!(
                decide_c(Some(&rec1), Some(&rec2), 0),
                SETUP_DECIDE_RECOVERY_NEEDED
            );
            // Account but no record: login, never a second setup.
            assert_eq!(decide_c(None, None, 1), SETUP_DECIDE_LOGIN_RECORD_MISMATCH);
            // The next write after B goes back to A.
            let (_, slot3) = next(Some(&rec1), Some(&rec2), SETUP_RECORD_COMPLETE);
            assert_eq!(slot3, SETUP_SLOT_A);
        }
    }

    #[test]
    fn record_interface_refuses_bad_arguments() {
        let mut out = [0xEEu8; 32];
        let mut slot = 0u32;
        unsafe {
            let null = core::ptr::null();
            assert_eq!(
                starstruck_setup_state_next_record(
                    null,
                    0,
                    null,
                    0,
                    1,
                    out.as_mut_ptr(),
                    32,
                    &mut slot
                ),
                0
            );
            assert_eq!(
                starstruck_setup_state_next_record(
                    null,
                    0,
                    null,
                    0,
                    3,
                    out.as_mut_ptr(),
                    31,
                    &mut slot
                ),
                0
            );
            assert_eq!(
                starstruck_setup_state_next_record(
                    null,
                    0,
                    null,
                    0,
                    3,
                    core::ptr::null_mut(),
                    32,
                    &mut slot
                ),
                0
            );
            assert_eq!(
                starstruck_setup_state_next_record(
                    null,
                    0,
                    null,
                    0,
                    3,
                    out.as_mut_ptr(),
                    32,
                    core::ptr::null_mut()
                ),
                0
            );
            assert_eq!(out, [0xEE; 32]);
            // Short or oversized slot buffers are read as at most one record.
            let short = [0u8; 4];
            assert_eq!(
                starstruck_setup_state_decide(short.as_ptr(), 4, null, 1000, 0),
                SETUP_DECIDE_RUN_SETUP
            );
        }
    }
}
