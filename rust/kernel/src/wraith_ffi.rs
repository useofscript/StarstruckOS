//! C ABI for the Settings > Protection page (`kernel/x86_64/protection_page.c`):
//! the five Fyxa WRAITH protections, their "Are you sure?" warnings and the
//! status card, all from [`starstruck_wraith::settings`]. The desktop only
//! shows these and sends the owner's presses back; every rule (turning off
//! warns and needs the password, turning on never asks, stale warnings do
//! nothing, timed pauses come back by themselves) and every text lives in
//! that module, unchanged.
//!
//! The page state lives in caller-owned storage of
//! [`WRAITH_PAGE_STORAGE_BYTES`] bytes, aligned to 8, that only these
//! functions touch. Every function checks its pointers and arguments.

use starstruck_wraith::PRODUCT_NAME;
use starstruck_wraith::settings::{
    ALL, KEEP_BUTTON, OffFor, Protection, ProtectionSettings, RecordStatus, SettingsError,
    Standing, TURN_OFF_BUTTON, TurnOffWarning,
};

/// The settings and the warning on screen, if any.
struct WraithPage {
    settings: ProtectionSettings,
    warning: Option<TurnOffWarning>,
}

/// Bytes of storage the caller provides for the page (aligned to 8).
pub const WRAITH_PAGE_STORAGE_BYTES: usize = 192;

const _: () = assert!(core::mem::size_of::<WraithPage>() <= WRAITH_PAGE_STORAGE_BYTES);
const _: () = assert!(core::mem::align_of::<WraithPage>() <= 8);

/// Results, as numbers for C: 0 is success.
pub const WRAITH_OK: u32 = 0;
pub const WRAITH_ERROR_ALREADY_OFF: u32 = 1;
pub const WRAITH_ERROR_NOT_OFFERED: u32 = 2;
pub const WRAITH_ERROR_STALE_WARNING: u32 = 3;
pub const WRAITH_ERROR_PASSWORD_NEEDED: u32 = 4;
pub const WRAITH_ERROR_NO_WARNING: u32 = 5;
pub const WRAITH_ERROR_BAD_ARGUMENT: u32 = 6;

/// How a protection stands, for its switch.
pub const WRAITH_STANDING_ON: u32 = 0;
pub const WRAITH_STANDING_OFF_FOR_SECONDS: u32 = 1;
pub const WRAITH_STANDING_OFF_UNTIL_RESTART: u32 = 2;
pub const WRAITH_STANDING_OFF_UNTIL_TURNED_ON: u32 = 3;

/// Lengths of time, as numbers for C (the order of `OffFor`).
pub const WRAITH_OFF_ONE_HOUR: u32 = 0;
pub const WRAITH_OFF_UNTIL_RESTART: u32 = 1;
pub const WRAITH_OFF_UNTIL_TURNED_ON: u32 = 2;

/// Texts [`starstruck_wraith_text`] copies out.
pub const WRAITH_TEXT_NAME: u32 = 0;
pub const WRAITH_TEXT_DESCRIPTION: u32 = 1;
pub const WRAITH_TEXT_WARNING_TITLE: u32 = 2;
pub const WRAITH_TEXT_WARNING_TEXT: u32 = 3;
/// `item` is a length of time (`WRAITH_OFF_*`).
pub const WRAITH_TEXT_OFF_LABEL: u32 = 4;
pub const WRAITH_TEXT_KEEP_BUTTON: u32 = 5;
pub const WRAITH_TEXT_TURN_OFF_BUTTON: u32 = 6;
pub const WRAITH_TEXT_PRODUCT_NAME: u32 = 7;

fn protection_from_number(number: u32) -> Option<Protection> {
    ALL.get(number as usize).copied()
}

fn off_for_from_number(number: u32) -> Option<OffFor> {
    match number {
        WRAITH_OFF_ONE_HOUR => Some(OffFor::OneHour),
        WRAITH_OFF_UNTIL_RESTART => Some(OffFor::UntilRestart),
        WRAITH_OFF_UNTIL_TURNED_ON => Some(OffFor::UntilTurnedOn),
        _ => None,
    }
}

fn off_for_number(off_for: OffFor) -> u32 {
    match off_for {
        OffFor::OneHour => WRAITH_OFF_ONE_HOUR,
        OffFor::UntilRestart => WRAITH_OFF_UNTIL_RESTART,
        OffFor::UntilTurnedOn => WRAITH_OFF_UNTIL_TURNED_ON,
    }
}

fn error_number(error: SettingsError) -> u32 {
    match error {
        SettingsError::AlreadyOff => WRAITH_ERROR_ALREADY_OFF,
        SettingsError::NotOffered => WRAITH_ERROR_NOT_OFFERED,
        SettingsError::StaleWarning => WRAITH_ERROR_STALE_WARNING,
        SettingsError::PasswordNeeded => WRAITH_ERROR_PASSWORD_NEEDED,
    }
}

/// # Safety
/// `storage` is null or points to page storage set up by
/// [`starstruck_wraith_page_init`] and used only through these functions.
unsafe fn page<'a>(storage: *mut u8) -> Option<&'a mut WraithPage> {
    if storage.is_null() || !(storage as usize).is_multiple_of(8) {
        return None;
    }
    // SAFETY: the caller promises the storage holds a page from init.
    Some(unsafe { &mut *storage.cast::<WraithPage>() })
}

/// Sets up page storage with every protection on and no warning.
///
/// # Safety
/// `storage` is null or points to [`WRAITH_PAGE_STORAGE_BYTES`] writable
/// bytes aligned to 8.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_page_init(storage: *mut u8) {
    if storage.is_null() || !(storage as usize).is_multiple_of(8) {
        return;
    }
    let fresh = WraithPage {
        settings: ProtectionSettings::default(),
        warning: None,
    };
    // SAFETY: checked non-null and aligned; the caller gives enough bytes.
    unsafe { storage.cast::<WraithPage>().write(fresh) };
}

/// How `protection` stands at `now` (seconds since boot); for a timed pause
/// the seconds left go to `seconds_left` when it is not null.
///
/// # Safety
/// As for [`page`]; `seconds_left` is null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_page_standing(
    storage: *mut u8,
    protection: u32,
    now: u64,
    seconds_left: *mut u64,
) -> u32 {
    // SAFETY: forwarded from the caller.
    let (Some(page), Some(p)) = (unsafe { page(storage) }, protection_from_number(protection))
    else {
        return WRAITH_STANDING_ON;
    };
    let (kind, left) = match page.settings.standing(p, now) {
        Standing::On => (WRAITH_STANDING_ON, 0),
        Standing::OffForSeconds(s) => (WRAITH_STANDING_OFF_FOR_SECONDS, s),
        Standing::OffUntilRestart => (WRAITH_STANDING_OFF_UNTIL_RESTART, 0),
        Standing::OffUntilTurnedOn => (WRAITH_STANDING_OFF_UNTIL_TURNED_ON, 0),
    };
    if !seconds_left.is_null() {
        // SAFETY: checked non-null; the caller promises it is writable.
        unsafe { seconds_left.write(left) };
    }
    kind
}

/// Bit `i` set when protection `i` (screen order) is off: the status card.
/// Zero means "You're protected".
///
/// # Safety
/// As for [`page`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_page_off_mask(storage: *mut u8, now: u64) -> u32 {
    // SAFETY: forwarded from the caller.
    let Some(page) = (unsafe { page(storage) }) else {
        return 0;
    };
    let status = page.settings.status(now);
    let mut mask = 0u32;
    for (i, p) in ALL.iter().enumerate() {
        if status.off().any(|off| off == *p) {
            mask |= 1 << i;
        }
    }
    mask
}

/// Makes the "Are you sure?" warning for turning `protection` off for
/// `off_for`, and keeps it as the one on screen (replacing any other).
///
/// # Safety
/// As for [`page`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_page_request_turn_off(
    storage: *mut u8,
    protection: u32,
    off_for: u32,
    now: u64,
) -> u32 {
    // SAFETY: forwarded from the caller.
    let Some(page) = (unsafe { page(storage) }) else {
        return WRAITH_ERROR_BAD_ARGUMENT;
    };
    let (Some(p), Some(how)) = (
        protection_from_number(protection),
        off_for_from_number(off_for),
    ) else {
        return WRAITH_ERROR_BAD_ARGUMENT;
    };
    match page.settings.request_turn_off(p, how, now) {
        Ok(warning) => {
            page.warning = Some(warning);
            WRAITH_OK
        }
        Err(e) => error_number(e),
    }
}

/// The owner pressed *Turn off* on the warning on screen and the password
/// step came back with `password_ok` (nonzero only when the password was
/// checked and right). The warning is used up either way.
///
/// # Safety
/// As for [`page`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_page_confirm_turn_off(
    storage: *mut u8,
    password_ok: u32,
    now: u64,
) -> u32 {
    // SAFETY: forwarded from the caller.
    let Some(page) = (unsafe { page(storage) }) else {
        return WRAITH_ERROR_BAD_ARGUMENT;
    };
    let Some(warning) = page.warning.take() else {
        return WRAITH_ERROR_NO_WARNING;
    };
    match page
        .settings
        .confirm_turn_off(&warning, password_ok != 0, now)
    {
        Ok(()) => WRAITH_OK,
        Err(e) => error_number(e),
    }
}

/// *Keep it on* (or Esc): the warning on screen is dropped, nothing changes.
///
/// # Safety
/// As for [`page`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_page_keep_on(storage: *mut u8) {
    // SAFETY: forwarded from the caller.
    if let Some(page) = unsafe { page(storage) } {
        page.warning = None;
    }
}

/// The warning on screen: its protection and length of time, as numbers.
/// Returns 0 when there is none.
///
/// # Safety
/// As for [`page`]; the out pointers are null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_page_warning(
    storage: *mut u8,
    protection: *mut u32,
    off_for: *mut u32,
) -> u32 {
    // SAFETY: forwarded from the caller.
    let Some(page) = (unsafe { page(storage) }) else {
        return 0;
    };
    let Some(warning) = page.warning else {
        return 0;
    };
    let index = ALL
        .iter()
        .position(|&p| p == warning.protection)
        .unwrap_or(0) as u32;
    if !protection.is_null() {
        // SAFETY: checked non-null; the caller promises it is writable.
        unsafe { protection.write(index) };
    }
    if !off_for.is_null() {
        // SAFETY: as above.
        unsafe { off_for.write(off_for_number(warning.off_for)) };
    }
    1
}

/// Turns `protection` on: no warning, no password. Returns 1 when it was off.
///
/// # Safety
/// As for [`page`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_page_turn_on(
    storage: *mut u8,
    protection: u32,
    now: u64,
) -> u32 {
    // SAFETY: forwarded from the caller.
    let (Some(page), Some(p)) = (unsafe { page(storage) }, protection_from_number(protection))
    else {
        return 0;
    };
    u32::from(page.settings.turn_on(p, now))
}

/// Ends pauses whose hour is up. Returns 1 when anything came back on.
///
/// # Safety
/// As for [`page`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_page_tick(storage: *mut u8, now: u64) -> u32 {
    // SAFETY: forwarded from the caller.
    let Some(page) = (unsafe { page(storage) }) else {
        return 0;
    };
    u32::from(page.settings.tick(now))
}

/// The lengths of time offered for turning `protection` off, in order, as
/// `WRAITH_OFF_*` numbers. Returns how many (at most `capacity` are written).
///
/// # Safety
/// `out` is null or has room for `capacity` values.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_off_choices(
    protection: u32,
    out: *mut u32,
    capacity: u32,
) -> u32 {
    let Some(p) = protection_from_number(protection) else {
        return 0;
    };
    let choices = p.off_choices();
    if !out.is_null() {
        for (i, c) in choices.iter().take(capacity as usize).enumerate() {
            // SAFETY: i < capacity, which the caller promises fits.
            unsafe { out.add(i).write(off_for_number(*c)) };
        }
    }
    choices.len() as u32
}

fn text_for(kind: u32, item: u32) -> Option<&'static str> {
    match kind {
        WRAITH_TEXT_NAME => protection_from_number(item).map(Protection::name),
        WRAITH_TEXT_DESCRIPTION => protection_from_number(item).map(Protection::description),
        WRAITH_TEXT_WARNING_TITLE => protection_from_number(item).map(Protection::warning_title),
        WRAITH_TEXT_WARNING_TEXT => protection_from_number(item).map(Protection::warning_text),
        WRAITH_TEXT_OFF_LABEL => off_for_from_number(item).map(OffFor::label),
        WRAITH_TEXT_KEEP_BUTTON => Some(KEEP_BUTTON),
        WRAITH_TEXT_TURN_OFF_BUTTON => Some(TURN_OFF_BUTTON),
        WRAITH_TEXT_PRODUCT_NAME => Some(PRODUCT_NAME),
        _ => None,
    }
}

/// Copies one text into `out` (at most `capacity - 1` bytes, never cut
/// inside a UTF-8 character) with a zero byte after it. Returns the length
/// of the whole text, 0 for an unknown text.
///
/// # Safety
/// `out` is null or has room for `capacity` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_text(
    kind: u32,
    item: u32,
    out: *mut u8,
    capacity: usize,
) -> usize {
    let text = text_for(kind, item).unwrap_or("");
    if !out.is_null() && capacity > 0 {
        let mut n = text.len().min(capacity - 1);
        while n > 0 && !text.is_char_boundary(n) {
            n -= 1;
        }
        // SAFETY: n < capacity, which the caller promises fits.
        unsafe {
            core::ptr::copy_nonoverlapping(text.as_ptr(), out, n);
            out.add(n).write(0);
        }
    }
    text.len()
}

/// The owner's settings, for the WRAITH service (`wraith_service.rs`).
///
/// # Safety
/// As for [`page`].
pub(crate) unsafe fn page_settings(storage: *mut u8) -> Option<ProtectionSettings> {
    // SAFETY: forwarded from the caller.
    unsafe { page(storage) }.map(|p| p.settings)
}

/// Results of [`starstruck_wraith_page_load_record`].
pub const WRAITH_RECORD_LOADED: u32 = 0;
pub const WRAITH_RECORD_MISSING: u32 = 1;
/// Unreadable: every protection was turned on (never off).
pub const WRAITH_RECORD_DAMAGED: u32 = 2;

/// Writes the settings' stored record (`RECORD_SIZE` = 16 bytes) to `out`,
/// for WRAITH's protected store. Returns the length, or 0 for a bad
/// argument. Only "off until turned on" is kept: pauses end at restart.
///
/// # Safety
/// As for [`page`]; `out` is null or has `capacity` writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_page_record(
    storage: *mut u8,
    out: *mut u8,
    capacity: usize,
) -> usize {
    // SAFETY: forwarded from the caller.
    let Some(page) = (unsafe { page(storage) }) else {
        return 0;
    };
    let record = page.settings.encode();
    if out.is_null() || capacity < record.len() {
        return 0;
    }
    // SAFETY: checked non-null and large enough.
    unsafe { core::ptr::copy_nonoverlapping(record.as_ptr(), out, record.len()) };
    record.len()
}

/// Replaces the settings with a stored record (any warning on screen is
/// dropped). A missing (`length` 0) or damaged record turns everything on.
///
/// # Safety
/// As for [`page`]; `bytes` is null or has `length` readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_page_load_record(
    storage: *mut u8,
    bytes: *const u8,
    length: usize,
) -> u32 {
    // SAFETY: forwarded from the caller.
    let Some(page) = (unsafe { page(storage) }) else {
        return WRAITH_RECORD_DAMAGED;
    };
    let data: &[u8] = if bytes.is_null() || length == 0 {
        &[]
    } else {
        // SAFETY: checked non-null; the caller promises `length` bytes.
        unsafe { core::slice::from_raw_parts(bytes, length) }
    };
    let (settings, status) = ProtectionSettings::decode(data);
    page.settings = settings;
    page.warning = None;
    match status {
        RecordStatus::Ok => WRAITH_RECORD_LOADED,
        RecordStatus::Missing => WRAITH_RECORD_MISSING,
        RecordStatus::Damaged => WRAITH_RECORD_DAMAGED,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[repr(align(8))]
    struct Storage([u8; WRAITH_PAGE_STORAGE_BYTES]);

    fn fresh() -> Storage {
        let mut s = Storage([0; WRAITH_PAGE_STORAGE_BYTES]);
        unsafe { starstruck_wraith_page_init(s.0.as_mut_ptr()) };
        s
    }

    #[test]
    fn turn_off_needs_warning_and_password_turn_on_never_asks() {
        let mut s = fresh();
        let p = s.0.as_mut_ptr();
        unsafe {
            assert_eq!(starstruck_wraith_page_off_mask(p, 0), 0);
            assert_eq!(
                starstruck_wraith_page_confirm_turn_off(p, 1, 0),
                WRAITH_ERROR_NO_WARNING
            );
            assert_eq!(
                starstruck_wraith_page_request_turn_off(p, 4, WRAITH_OFF_UNTIL_TURNED_ON, 0),
                WRAITH_OK
            );
            assert_eq!(
                starstruck_wraith_page_confirm_turn_off(p, 0, 0),
                WRAITH_ERROR_PASSWORD_NEEDED
            );
            assert_eq!(starstruck_wraith_page_off_mask(p, 0), 0);
            // The warning was used up: a second confirm does nothing.
            assert_eq!(
                starstruck_wraith_page_confirm_turn_off(p, 1, 0),
                WRAITH_ERROR_NO_WARNING
            );
            assert_eq!(
                starstruck_wraith_page_request_turn_off(p, 4, WRAITH_OFF_UNTIL_TURNED_ON, 0),
                WRAITH_OK
            );
            assert_eq!(starstruck_wraith_page_confirm_turn_off(p, 1, 0), WRAITH_OK);
            assert_eq!(starstruck_wraith_page_off_mask(p, 0), 1 << 4);
            assert_eq!(
                starstruck_wraith_page_standing(p, 4, 0, core::ptr::null_mut()),
                WRAITH_STANDING_OFF_UNTIL_TURNED_ON
            );
            assert_eq!(starstruck_wraith_page_turn_on(p, 4, 0), 1);
            assert_eq!(starstruck_wraith_page_off_mask(p, 0), 0);
        }
    }

    #[test]
    fn real_time_hour_comes_back_and_other_lengths_are_refused() {
        let mut s = fresh();
        let p = s.0.as_mut_ptr();
        let mut left = 0u64;
        unsafe {
            assert_eq!(
                starstruck_wraith_page_request_turn_off(p, 1, WRAITH_OFF_ONE_HOUR, 0),
                WRAITH_ERROR_NOT_OFFERED
            );
            assert_eq!(
                starstruck_wraith_page_request_turn_off(p, 0, WRAITH_OFF_ONE_HOUR, 10),
                WRAITH_OK
            );
            let (mut prot, mut how) = (9u32, 9u32);
            assert_eq!(starstruck_wraith_page_warning(p, &mut prot, &mut how), 1);
            assert_eq!((prot, how), (0, WRAITH_OFF_ONE_HOUR));
            assert_eq!(starstruck_wraith_page_confirm_turn_off(p, 1, 10), WRAITH_OK);
            assert_eq!(
                starstruck_wraith_page_standing(p, 0, 70, &mut left),
                WRAITH_STANDING_OFF_FOR_SECONDS
            );
            assert_eq!(left, 3_540);
            assert_eq!(starstruck_wraith_page_tick(p, 3_610), 1);
            assert_eq!(starstruck_wraith_page_off_mask(p, 3_610), 0);
        }
    }

    #[test]
    fn settings_record_round_trip() {
        let mut s = fresh();
        let p = s.0.as_mut_ptr();
        let mut record = [0u8; 16];
        unsafe {
            assert_eq!(starstruck_wraith_page_record(p, record.as_mut_ptr(), 15), 0);
            assert_eq!(
                starstruck_wraith_page_record(p, record.as_mut_ptr(), 16),
                16
            );
            let all_on = record;
            assert_eq!(
                starstruck_wraith_page_request_turn_off(p, 2, WRAITH_OFF_UNTIL_TURNED_ON, 0),
                WRAITH_OK
            );
            assert_eq!(starstruck_wraith_page_confirm_turn_off(p, 1, 0), WRAITH_OK);
            assert_eq!(
                starstruck_wraith_page_record(p, record.as_mut_ptr(), 16),
                16
            );
            assert_ne!(record, all_on);

            let mut t = fresh();
            let q = t.0.as_mut_ptr();
            assert_eq!(
                starstruck_wraith_page_load_record(q, record.as_ptr(), 16),
                WRAITH_RECORD_LOADED
            );
            assert_eq!(starstruck_wraith_page_off_mask(q, 0), 1 << 2);
            assert_eq!(
                starstruck_wraith_page_load_record(q, core::ptr::null(), 0),
                WRAITH_RECORD_MISSING
            );
            assert_eq!(starstruck_wraith_page_off_mask(q, 0), 0);
            record[5] ^= 0xFF;
            assert_eq!(
                starstruck_wraith_page_load_record(q, record.as_ptr(), 16),
                WRAITH_RECORD_DAMAGED
            );
            assert_eq!(starstruck_wraith_page_off_mask(q, 0), 0);
        }
    }

    #[test]
    fn stale_warning_and_keep_it_on() {
        let mut s = fresh();
        let p = s.0.as_mut_ptr();
        unsafe {
            assert_eq!(
                starstruck_wraith_page_request_turn_off(p, 2, WRAITH_OFF_UNTIL_TURNED_ON, 0),
                WRAITH_OK
            );
            starstruck_wraith_page_keep_on(p);
            assert_eq!(
                starstruck_wraith_page_warning(p, core::ptr::null_mut(), core::ptr::null_mut()),
                0
            );
            assert_eq!(
                starstruck_wraith_page_confirm_turn_off(p, 1, 0),
                WRAITH_ERROR_NO_WARNING
            );
            assert_eq!(starstruck_wraith_page_off_mask(p, 0), 0);
        }
    }

    #[test]
    fn texts_and_choices_come_from_settings() {
        let mut buf = [0xFFu8; 128];
        unsafe {
            let n = starstruck_wraith_text(WRAITH_TEXT_NAME, 0, buf.as_mut_ptr(), buf.len());
            assert_eq!(&buf[..n], Protection::RealTime.name().as_bytes());
            assert_eq!(buf[n], 0);
            let n = starstruck_wraith_text(WRAITH_TEXT_KEEP_BUTTON, 0, buf.as_mut_ptr(), buf.len());
            assert_eq!(&buf[..n], b"Keep it on");
            // Cut to fit, with the zero byte.
            let n = starstruck_wraith_text(WRAITH_TEXT_DESCRIPTION, 1, buf.as_mut_ptr(), 8);
            assert!(n > 8);
            assert_eq!(&buf[..8], b"Catches\0");
            assert_eq!(
                starstruck_wraith_text(99, 0, buf.as_mut_ptr(), buf.len()),
                0
            );
            assert_eq!(buf[0], 0);
            let mut c = [9u32; 3];
            assert_eq!(starstruck_wraith_off_choices(0, c.as_mut_ptr(), 3), 3);
            assert_eq!(
                c,
                [
                    WRAITH_OFF_ONE_HOUR,
                    WRAITH_OFF_UNTIL_RESTART,
                    WRAITH_OFF_UNTIL_TURNED_ON
                ]
            );
            assert_eq!(starstruck_wraith_off_choices(3, c.as_mut_ptr(), 3), 1);
            assert_eq!(c[0], WRAITH_OFF_UNTIL_TURNED_ON);
        }
    }
}
