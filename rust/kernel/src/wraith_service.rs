//! C ABI for the Fyxa WRAITH service's first job: checking a file that just
//! arrived in Downloads (`docs/security/WRAITH_PROTECTIONS.md` §4, "Check
//! downloads"). The kernel's desktop task takes Storage's new-file notice,
//! reads the file and calls [`starstruck_wraith_check_new_file`]; this
//! module scans it with the definitions, applies the owner's settings from
//! the Protection page and says what to do. The kernel then moves the file
//! into Storage's quarantine (`wraith_store.h`) when told to, outside live
//! mode. Every rule comes from `starstruck_wraith`, unchanged.
//!
//! Definitions: the built-in test definitions (`starstruck_wraith::builtin`)
//! until Storage keeps a saved copy of a real definitions file.
//!
//! The matcher lives in caller-owned storage of
//! [`WRAITH_SERVICE_STORAGE_BYTES`] bytes, aligned to 8, so its 8 KiB filter
//! is not on a kernel stack.

use starstruck_wraith::builtin;
use starstruck_wraith::definitions::{Definitions, SHA256_SIZE};
use starstruck_wraith::downloads::{ArrivalDecision, ArrivalSwitches, decide_arrival};
use starstruck_wraith::launch::Allowance;
use starstruck_wraith::matcher::Matcher;
use starstruck_wraith::quarantine::{HEADER_SIZE, QuarantineRecord};
use starstruck_wraith::scan::{Reader, scan_file};
use starstruck_wraith::sha256::Sha256Hasher;

use crate::wraith_ffi::page_settings;

/// Bytes of storage the caller provides for the service (aligned to 8).
pub const WRAITH_SERVICE_STORAGE_BYTES: usize = 9 * 1024;

const _: () = assert!(core::mem::size_of::<Matcher<'static>>() <= WRAITH_SERVICE_STORAGE_BYTES);
const _: () = assert!(core::mem::align_of::<Matcher<'static>>() <= 8);

/// Size of the record [`starstruck_wraith_check_new_file`] writes for a
/// file to quarantine (`STARSTRUCK_WRAITH_RECORD_MAX`).
pub const WRAITH_RECORD_BYTES: usize = HEADER_SIZE;

/// What the kernel does with a new file.
pub const WRAITH_NEW_FILE_NOT_SCANNED: u32 = 0;
pub const WRAITH_NEW_FILE_CLEAN: u32 = 1;
/// Sure malware: move it to quarantine with the record written.
pub const WRAITH_NEW_FILE_QUARANTINE: u32 = 2;
/// Malware, not sure: leave it, mark it blocked, ask the owner.
pub const WRAITH_NEW_FILE_ASK_MALWARE: u32 = 3;
/// An unwanted app: leave it, ask the owner.
pub const WRAITH_NEW_FILE_ASK_UNWANTED: u32 = 4;
/// The file could not be checked (for example a bad path).
pub const WRAITH_NEW_FILE_COULD_NOT_CHECK: u32 = 5;
pub const WRAITH_NEW_FILE_BAD_ARGUMENT: u32 = 6;

/// # Safety
/// `storage` is null or points to service storage set up by
/// [`starstruck_wraith_service_init`].
unsafe fn service<'a>(storage: *mut u8) -> Option<&'a Matcher<'static>> {
    if storage.is_null() || !(storage as usize).is_multiple_of(8) {
        return None;
    }
    // SAFETY: the caller promises the storage holds a matcher from init.
    Some(unsafe { &*storage.cast::<Matcher<'static>>() })
}

/// Sets up the service with the built-in definitions. Returns 1, or 0 if
/// `storage` is unusable or the definitions are damaged.
///
/// # Safety
/// `storage` is null or points to [`WRAITH_SERVICE_STORAGE_BYTES`] writable
/// bytes aligned to 8.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_service_init(storage: *mut u8) -> u32 {
    if storage.is_null() || !(storage as usize).is_multiple_of(8) {
        return 0;
    }
    let Ok(defs) = Definitions::parse(builtin::DEFINITIONS) else {
        return 0;
    };
    // SAFETY: checked non-null and aligned; the caller gives enough bytes.
    unsafe { storage.cast::<Matcher<'static>>().write(Matcher::new(defs)) };
    1
}

struct SliceReader<'d>(&'d [u8]);

impl Reader for SliceReader<'_> {
    type Error = ();
    fn read(&mut self, buf: &mut [u8]) -> Result<usize, ()> {
        let n = buf.len().min(self.0.len());
        buf[..n].copy_from_slice(&self.0[..n]);
        self.0 = &self.0[n..];
        Ok(n)
    }
}

/// Copies `text` into `out` as a zero-terminated string, cut to fit.
///
/// # Safety
/// `out` is null or has `capacity` writable bytes.
unsafe fn copy_text(text: &str, out: *mut u8, capacity: usize) {
    if out.is_null() || capacity == 0 {
        return;
    }
    let n = text.len().min(capacity - 1);
    // SAFETY: checked non-null; n + 1 <= capacity.
    unsafe {
        core::ptr::copy_nonoverlapping(text.as_ptr(), out, n);
        out.add(n).write(0);
    }
}

/// Checks a file that just arrived. `bytes`/`length` are its contents,
/// `path` its zero-terminated path in Files. `page` is the Protection page
/// storage (the owner's settings); `now` is seconds since boot,
/// `quarantined_at` seconds since 1970 (0 when the clock is unknown).
///
/// On [`WRAITH_NEW_FILE_QUARANTINE`], [`WRAITH_RECORD_BYTES`] are written
/// to `record`. On any detection, its name goes to `detection` (cut to
/// `detection_capacity`, zero-terminated).
///
/// # Safety
/// Each pointer is null or valid for the sizes given; `path` is null or a
/// zero-terminated string; `service` and `page` come from their init calls.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_wraith_check_new_file(
    service_storage: *mut u8,
    page: *mut u8,
    now: u64,
    bytes: *const u8,
    length: usize,
    path: *const u8,
    quarantined_at: u64,
    owner_uid: u32,
    record: *mut u8,
    detection: *mut u8,
    detection_capacity: usize,
) -> u32 {
    // SAFETY: forwarded from the caller.
    let (Some(matcher), Some(settings)) = (unsafe { service(service_storage) }, unsafe {
        page_settings(page)
    }) else {
        return WRAITH_NEW_FILE_BAD_ARGUMENT;
    };
    if record.is_null() || (bytes.is_null() && length != 0) || path.is_null() {
        return WRAITH_NEW_FILE_BAD_ARGUMENT;
    }
    let switches = ArrivalSwitches::from_settings(&settings, now);
    if !switches.check_downloads {
        return WRAITH_NEW_FILE_NOT_SCANNED;
    }
    let content: &[u8] = if length == 0 {
        &[]
    } else {
        // SAFETY: checked non-null; the caller promises `length` bytes.
        unsafe { core::slice::from_raw_parts(bytes, length) }
    };
    // SAFETY: checked non-null; the caller promises a zero-terminated string.
    let path = unsafe { core::ffi::CStr::from_ptr(path.cast()) };
    let Ok(path) = path.to_str() else {
        return WRAITH_NEW_FILE_COULD_NOT_CHECK;
    };

    let mut buf = [0u8; 256];
    let report = match scan_file(
        matcher,
        &mut SliceReader(content),
        Sha256Hasher::new(),
        &mut buf,
    ) {
        Ok(report) => report,
        Err(_) => return WRAITH_NEW_FILE_COULD_NOT_CHECK,
    };
    // No allow-list yet: nothing is allowed despite a detection.
    let finding = report.finding(Allowance::None, switches.unwanted_apps);
    let action = match decide_arrival(switches, Some(finding), false) {
        ArrivalDecision::NotScanned => return WRAITH_NEW_FILE_NOT_SCANNED,
        ArrivalDecision::Clean => return WRAITH_NEW_FILE_CLEAN,
        ArrivalDecision::CouldNotCheck => return WRAITH_NEW_FILE_COULD_NOT_CHECK,
        ArrivalDecision::Quarantine { detection: name } => {
            let entry = QuarantineRecord {
                quarantined_at,
                original_size: report.size,
                sha256: report.sha256,
                definitions_version: matcher.definitions().definitions_version(),
                owner_uid,
                high_confidence: true,
                detection: name,
                original_path: path,
            };
            let mut out = [0u8; HEADER_SIZE];
            if entry.encode(&mut out).is_err() {
                return WRAITH_NEW_FILE_COULD_NOT_CHECK;
            }
            // SAFETY: checked non-null; the caller gives the record bytes.
            unsafe { core::ptr::copy_nonoverlapping(out.as_ptr(), record, HEADER_SIZE) };
            (WRAITH_NEW_FILE_QUARANTINE, name)
        }
        ArrivalDecision::BlockAndAsk { detection: name } => (WRAITH_NEW_FILE_ASK_MALWARE, name),
        ArrivalDecision::AskUnwanted { detection: name } => (WRAITH_NEW_FILE_ASK_UNWANTED, name),
    };
    // SAFETY: forwarded from the caller.
    unsafe { copy_text(action.1, detection, detection_capacity) };
    action.0
}

const _: () = assert!(SHA256_SIZE == 32);

#[cfg(test)]
mod tests {
    use super::*;
    use crate::wraith_ffi::{
        WRAITH_OFF_UNTIL_TURNED_ON, WRAITH_OK, WRAITH_PAGE_STORAGE_BYTES,
        starstruck_wraith_page_confirm_turn_off, starstruck_wraith_page_init,
        starstruck_wraith_page_request_turn_off,
    };

    #[repr(C, align(8))]
    struct ServiceStorage([u8; WRAITH_SERVICE_STORAGE_BYTES]);
    #[repr(C, align(8))]
    struct PageStorage([u8; WRAITH_PAGE_STORAGE_BYTES]);

    struct Setup {
        service: ServiceStorage,
        page: PageStorage,
    }

    fn setup() -> Setup {
        let mut s = Setup {
            service: ServiceStorage([0; WRAITH_SERVICE_STORAGE_BYTES]),
            page: PageStorage([0; WRAITH_PAGE_STORAGE_BYTES]),
        };
        unsafe {
            assert_eq!(starstruck_wraith_service_init(s.service.0.as_mut_ptr()), 1);
            starstruck_wraith_page_init(s.page.0.as_mut_ptr());
        }
        s
    }

    /// The action and the detection name (zero-padded).
    fn check(s: &mut Setup, content: &[u8], record: &mut [u8; HEADER_SIZE]) -> (u32, [u8; 48]) {
        let mut name = [0u8; 48];
        let action = unsafe {
            starstruck_wraith_check_new_file(
                s.service.0.as_mut_ptr(),
                s.page.0.as_mut_ptr(),
                0,
                content.as_ptr(),
                content.len(),
                c"/home/Downloads/test.com".as_ptr().cast(),
                1_797_984_000,
                1000,
                record.as_mut_ptr(),
                name.as_mut_ptr(),
                name.len(),
            )
        };
        (action, name)
    }

    fn named(text: &[u8]) -> [u8; 48] {
        let mut out = [0u8; 48];
        out[..text.len()].copy_from_slice(text);
        out
    }

    /// `prefix` followed by `tail`, in a fixed buffer.
    fn joined(prefix: &[u8], tail: &[u8]) -> ([u8; 128], usize) {
        let mut out = [0u8; 128];
        out[..prefix.len()].copy_from_slice(prefix);
        out[prefix.len()..prefix.len() + tail.len()].copy_from_slice(tail);
        (out, prefix.len() + tail.len())
    }

    fn turn_off(s: &mut Setup, protection: u32) {
        unsafe {
            let p = s.page.0.as_mut_ptr();
            assert_eq!(
                starstruck_wraith_page_request_turn_off(
                    p,
                    protection,
                    WRAITH_OFF_UNTIL_TURNED_ON,
                    0
                ),
                WRAITH_OK
            );
            assert_eq!(starstruck_wraith_page_confirm_turn_off(p, 1, 0), WRAITH_OK);
        }
    }

    #[test]
    fn the_test_file_goes_to_quarantine_with_a_record() {
        let mut s = setup();
        let mut record = [0u8; HEADER_SIZE];
        let (action, name) = check(&mut s, builtin::EICAR, &mut record);
        assert_eq!(action, WRAITH_NEW_FILE_QUARANTINE);
        assert_eq!(name, named(b"Test.EICAR"));
        let decoded = QuarantineRecord::decode(&record).unwrap();
        assert_eq!(decoded.detection, "Test.EICAR");
        assert_eq!(decoded.original_path, "/home/Downloads/test.com");
        assert_eq!(decoded.original_size, 68);
        assert_eq!(decoded.owner_uid, 1000);
        assert!(decoded.high_confidence);
        assert_eq!(decoded.definitions_version, builtin::VERSION);
    }

    #[test]
    fn other_findings_are_asked_about_and_clean_files_pass() {
        let mut s = setup();
        let mut record = [0u8; HEADER_SIZE];
        let (longer, n) = joined(builtin::EICAR, b"  ");
        assert_eq!(
            check(&mut s, &longer[..n], &mut record),
            (WRAITH_NEW_FILE_ASK_MALWARE, named(b"Test.EICAR"))
        );
        let (unwanted, n) = joined(b"setup bundle ", builtin::PUP_TEST_LINE);
        assert_eq!(
            check(&mut s, &unwanted[..n], &mut record),
            (
                WRAITH_NEW_FILE_ASK_UNWANTED,
                named(b"PUP.Test.StarstruckSample")
            )
        );
        assert_eq!(
            check(&mut s, b"MZ test", &mut record).0,
            WRAITH_NEW_FILE_CLEAN
        );
        assert_eq!(check(&mut s, b"", &mut record).0, WRAITH_NEW_FILE_CLEAN);
    }

    #[test]
    fn settings_switch_the_checks_off() {
        let mut s = setup();
        let mut record = [0u8; HEADER_SIZE];
        // Unwanted app blocking off (protection 1): the unwanted app passes.
        turn_off(&mut s, 1);
        let (unwanted, n) = joined(builtin::PUP_TEST_LINE, b"\n");
        assert_eq!(
            check(&mut s, &unwanted[..n], &mut record).0,
            WRAITH_NEW_FILE_CLEAN
        );
        assert_eq!(
            check(&mut s, builtin::EICAR, &mut record).0,
            WRAITH_NEW_FILE_QUARANTINE
        );
        // Check downloads off (protection 4): nothing is scanned.
        turn_off(&mut s, 4);
        assert_eq!(
            check(&mut s, builtin::EICAR, &mut record).0,
            WRAITH_NEW_FILE_NOT_SCANNED
        );
    }

    #[test]
    fn bad_arguments_are_refused() {
        let mut s = setup();
        let mut record = [0u8; HEADER_SIZE];
        unsafe {
            assert_eq!(starstruck_wraith_service_init(core::ptr::null_mut()), 0);
            assert_eq!(
                starstruck_wraith_check_new_file(
                    core::ptr::null_mut(),
                    s.page.0.as_mut_ptr(),
                    0,
                    core::ptr::null(),
                    0,
                    c"/x".as_ptr().cast(),
                    0,
                    0,
                    record.as_mut_ptr(),
                    core::ptr::null_mut(),
                    0,
                ),
                WRAITH_NEW_FILE_BAD_ARGUMENT
            );
            assert_eq!(
                starstruck_wraith_check_new_file(
                    s.service.0.as_mut_ptr(),
                    s.page.0.as_mut_ptr(),
                    0,
                    core::ptr::null(),
                    5,
                    c"/x".as_ptr().cast(),
                    0,
                    0,
                    record.as_mut_ptr(),
                    core::ptr::null_mut(),
                    0,
                ),
                WRAITH_NEW_FILE_BAD_ARGUMENT
            );
            // A path the record can't hold (relative) cannot be quarantined.
            let mut name = [0u8; 4];
            assert_eq!(
                starstruck_wraith_check_new_file(
                    s.service.0.as_mut_ptr(),
                    s.page.0.as_mut_ptr(),
                    0,
                    builtin::EICAR.as_ptr(),
                    builtin::EICAR.len(),
                    c"relative/path".as_ptr().cast(),
                    0,
                    0,
                    record.as_mut_ptr(),
                    name.as_mut_ptr(),
                    name.len(),
                ),
                WRAITH_NEW_FILE_COULD_NOT_CHECK
            );
        }
    }
}
