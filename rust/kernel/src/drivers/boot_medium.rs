//! Live mode support for drivers: which disc or stick the live session
//! started from, and telling the kernel when it is pulled out.
//!
//! Stage L4 of `docs/architecture/live-image.md` (the Drivers half). The
//! kernel tells this module once, before any driver starts, whether this is a
//! live session ([`starstruck_rust_drivers_set_live_mode`]). Then:
//!
//! - A removable-media driver (USB stick, DVD drive) that finds the live
//!   image on its medium calls [`BootMedium::claim`]. Only the first claim
//!   counts, and only in live mode.
//! - When that medium goes away (stick unplugged, disc ejected), the driver
//!   calls [`BootMedium::gone`]. The kernel asks
//!   [`starstruck_rust_boot_medium_removed`] from its idle loop and decides
//!   what to do (Kernel core runs the RAM wipe and powers off). This module
//!   never wipes or powers off anything itself.
//!
//! Keeping disks read-only in live mode is Storage's gate
//! (`crate::storage::live`, stage L3). The two drivers that use this module
//! (`usb_storage`, `ahci_dvd`) have no write command at all.
//!
//! Nothing here leaves the machine and nothing is written to any disk.

use core::sync::atomic::{AtomicBool, AtomicU32, Ordering};

/// No boot medium known.
pub const MEDIUM_NONE: u8 = 0;
/// A USB stick; the location is its root port number.
pub const MEDIUM_USB_STICK: u8 = 1;
/// A DVD (or CD) drive; the location is its SATA port number.
pub const MEDIUM_DVD: u8 = 2;

/// Byte offset of the ISO 9660 primary volume descriptor (sector 16 of
/// 2048 bytes), the same on a disc and on a stick written with `dd`.
pub const PVD_BYTE_OFFSET: u64 = 16 * 2048;
/// How many bytes of the volume descriptor [`is_live_image`] looks at.
pub const PVD_CHECK_BYTES: usize = 72;
/// The volume name `scripts/build-iso.sh` gives the live image.
pub const LIVE_VOLUME_ID: &[u8] = b"STARSTRUCKOS";

/// True when `descriptor` (the first bytes of the primary volume
/// descriptor) belongs to a StarstruckOS live image: type 1, "CD001",
/// version 1, and the volume name `STARSTRUCKOS` padded with spaces.
pub fn is_live_image(descriptor: &[u8]) -> bool {
    if descriptor.len() < PVD_CHECK_BYTES {
        return false;
    }
    let volume = &descriptor[40..72];
    descriptor[0] == 1
        && &descriptor[1..6] == b"CD001"
        && descriptor[6] == 1
        && volume.starts_with(LIVE_VOLUME_ID)
        && volume[LIVE_VOLUME_ID.len()..].iter().all(|&b| b == b' ')
}

/// The live session's state, shared by every driver.
pub struct BootMedium {
    live: AtomicBool,
    /// kind << 8 | location of the claimed medium; 0 when none.
    claimed: AtomicU32,
    removed: AtomicBool,
}

impl Default for BootMedium {
    fn default() -> Self {
        Self::new()
    }
}

impl BootMedium {
    pub const fn new() -> Self {
        Self {
            live: AtomicBool::new(false),
            claimed: AtomicU32::new(0),
            removed: AtomicBool::new(false),
        }
    }

    pub fn set_live(&self, on: bool) {
        self.live.store(on, Ordering::SeqCst);
    }

    pub fn live(&self) -> bool {
        self.live.load(Ordering::SeqCst)
    }

    /// A driver found the live image on its medium. Returns true when this
    /// medium is now the boot medium: live mode, a known kind, and nothing
    /// claimed before.
    pub fn claim(&self, kind: u8, location: u8) -> bool {
        if !self.live() || !matches!(kind, MEDIUM_USB_STICK | MEDIUM_DVD) {
            return false;
        }
        let value = u32::from(kind) << 8 | u32::from(location);
        self.claimed
            .compare_exchange(0, value, Ordering::SeqCst, Ordering::SeqCst)
            .is_ok()
    }

    /// The claimed medium, as (kind, location); `(MEDIUM_NONE, 0)` if none.
    pub fn claimed(&self) -> (u8, u8) {
        let value = self.claimed.load(Ordering::SeqCst);
        ((value >> 8) as u8, value as u8)
    }

    /// A driver saw a medium go away. Returns true when it was the boot
    /// medium (the first time only).
    pub fn gone(&self, kind: u8, location: u8) -> bool {
        let (claimed_kind, claimed_location) = self.claimed();
        if claimed_kind == MEDIUM_NONE || (claimed_kind, claimed_location) != (kind, location) {
            return false;
        }
        !self.removed.swap(true, Ordering::SeqCst)
    }

    /// True once the boot medium was removed. Stays true for the boot.
    pub fn removed(&self) -> bool {
        self.removed.load(Ordering::SeqCst)
    }
}

/// The one shared state the kernel and the drivers use.
pub static BOOT_MEDIUM: BootMedium = BootMedium::new();

/// What the kernel learns about the boot medium. Shared with C as
/// `struct starstruck_boot_medium` (`boot_medium.h`).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct BootMediumStatus {
    /// `MEDIUM_*`: which kind of drive the live session started from, as
    /// far as the drivers found out; `MEDIUM_NONE` if none was found.
    pub kind: u8,
    /// USB root port or SATA port number.
    pub location: u8,
    /// 1 once that medium was removed.
    pub removed: u8,
    pub reserved: u8,
}

const _: () = assert!(core::mem::size_of::<BootMediumStatus>() == 4);

/// C entry point: the kernel says once, before drivers start, whether this
/// is a live session (`on` non-zero).
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_drivers_set_live_mode(on: u32) {
    BOOT_MEDIUM.set_live(on != 0);
}

/// C entry point: fills `status` (may be null) and returns 1 once the boot
/// medium was removed, 0 otherwise. Cheap: three atomic loads, no hardware.
///
/// # Safety
///
/// `status` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_boot_medium_removed(status: *mut BootMediumStatus) -> u32 {
    let (kind, location) = BOOT_MEDIUM.claimed();
    let removed = BOOT_MEDIUM.removed();
    if !status.is_null() {
        // SAFETY: the caller passes null or a writable status.
        unsafe {
            status.write(BootMediumStatus {
                kind,
                location,
                removed: u8::from(removed),
                reserved: 0,
            })
        };
    }
    u32::from(removed)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn descriptor(name: &[u8]) -> [u8; 2048] {
        let mut d = [0u8; 2048];
        d[0] = 1;
        d[1..6].copy_from_slice(b"CD001");
        d[6] = 1;
        d[8..40].fill(b' ');
        d[40..72].fill(b' ');
        d[40..40 + name.len()].copy_from_slice(name);
        d
    }

    #[test]
    fn recognises_the_live_image_volume_name() {
        assert!(is_live_image(&descriptor(b"STARSTRUCKOS")));
        assert!(is_live_image(
            &descriptor(b"STARSTRUCKOS")[..PVD_CHECK_BYTES]
        ));
        assert!(!is_live_image(&descriptor(b"STARSTRUCKOS2")));
        assert!(!is_live_image(&descriptor(b"UBUNTU")));
        assert!(!is_live_image(
            &descriptor(b"STARSTRUCKOS")[..PVD_CHECK_BYTES - 1]
        ));
        let mut wrong_type = descriptor(b"STARSTRUCKOS");
        wrong_type[0] = 2;
        assert!(!is_live_image(&wrong_type));
        let mut not_iso = descriptor(b"STARSTRUCKOS");
        not_iso[1] = b'X';
        assert!(!is_live_image(&not_iso));
        assert!(!is_live_image(&[0u8; 2048]));
    }

    #[test]
    fn nothing_is_claimed_outside_live_mode() {
        let state = BootMedium::new();
        assert!(!state.claim(MEDIUM_USB_STICK, 5));
        assert_eq!(state.claimed(), (MEDIUM_NONE, 0));
        assert!(!state.gone(MEDIUM_USB_STICK, 5));
        assert!(!state.removed());
    }

    #[test]
    fn only_the_claimed_medium_going_away_counts_once() {
        let state = BootMedium::new();
        state.set_live(true);
        assert!(!state.claim(MEDIUM_NONE, 1));
        assert!(!state.claim(9, 1));
        assert!(state.claim(MEDIUM_DVD, 1));
        // A second medium with the image does not take over.
        assert!(!state.claim(MEDIUM_USB_STICK, 3));
        assert_eq!(state.claimed(), (MEDIUM_DVD, 1));
        // Another stick or another drive going away changes nothing.
        assert!(!state.gone(MEDIUM_USB_STICK, 3));
        assert!(!state.gone(MEDIUM_DVD, 2));
        assert!(!state.removed());
        assert!(state.gone(MEDIUM_DVD, 1));
        assert!(state.removed());
        assert!(!state.gone(MEDIUM_DVD, 1));
        assert!(state.removed());
    }

    #[test]
    fn c_status_starts_empty() {
        // The shared state is never put in live mode by a test.
        let mut status = BootMediumStatus {
            kind: 7,
            location: 7,
            removed: 7,
            reserved: 7,
        };
        // SAFETY: a live local; null is allowed.
        assert_eq!(
            unsafe { starstruck_rust_boot_medium_removed(&mut status) },
            0
        );
        assert_eq!(status, BootMediumStatus::default());
        assert_eq!(
            unsafe { starstruck_rust_boot_medium_removed(core::ptr::null_mut()) },
            0
        );
        assert!(!BOOT_MEDIUM.claim(MEDIUM_USB_STICK, 5));
    }
}
