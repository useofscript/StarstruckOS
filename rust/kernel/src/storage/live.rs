//! Live mode write guard: the one question every disk write path asks.
//!
//! When StarstruckOS runs from the live disc or stick ("Try it now"), it must
//! leave nothing behind on any disk (docs/architecture/live-image.md, stage
//! L3). The kernel decides live mode once, from validated boot information,
//! before any driver starts (`kernel/x86_64/live_mode.h`), and then calls
//! [`starstruck_rust_storage_enter_live_mode`] so this module knows too. The
//! switch only goes one way: nothing can turn disk writes back on, so a wrong
//! "live" can only stop writes, never allow them.
//!
//! Three places ask [`disk_writes_allowed`] before anything can reach a disk:
//!
//! - the generic block layer ([`crate::storage::BlockDevice::write_blocks`]),
//!   which every filesystem writer and partition view goes through;
//! - the virtio-blk driver itself, right before a write or flush request is
//!   put on the device's queue (so even code that skips the block layer
//!   cannot write);
//! - each C-callable entry point that would write (scratch write check,
//!   file write, user data save and repair), before it touches the device.
//!
//! (A flag kept here, rather than a call back into C, keeps this library
//! free of C symbols it would need at link time.)

#[cfg(not(test))]
use core::sync::atomic::{AtomicBool, Ordering};

#[cfg(not(test))]
static LIVE: AtomicBool = AtomicBool::new(false);

/// True unless the system was started in live mode.
pub fn disk_writes_allowed() -> bool {
    !live_mode()
}

/// Called once by the kernel at boot, right after it decides the system was
/// started in live mode and before any driver starts. From then on every
/// disk write and flush is refused. There is no way to undo it.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_storage_enter_live_mode() {
    #[cfg(not(test))]
    LIVE.store(true, Ordering::SeqCst);
    #[cfg(test)]
    test_support::LIVE.with(|live| live.set(true));
}

#[cfg(not(test))]
fn live_mode() -> bool {
    LIVE.load(Ordering::SeqCst)
}

#[cfg(test)]
fn live_mode() -> bool {
    test_support::LIVE.with(|live| live.get())
}

#[cfg(test)]
pub(crate) mod test_support {
    extern crate std;

    use core::cell::Cell;

    std::thread_local! {
        pub(super) static LIVE: Cell<bool> = const { Cell::new(false) };
    }

    /// Pretend this test thread booted in live mode until the guard drops.
    pub(crate) struct LiveModeForTest {
        before: bool,
    }

    impl LiveModeForTest {
        pub(crate) fn on() -> Self {
            let before = LIVE.with(|live| live.replace(true));
            Self { before }
        }
    }

    impl Drop for LiveModeForTest {
        fn drop(&mut self) {
            LIVE.with(|live| live.set(self.before));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::test_support::{self, LiveModeForTest};
    use super::*;

    #[test]
    fn writes_are_allowed_outside_live_mode() {
        assert!(disk_writes_allowed());
    }

    #[test]
    fn live_mode_refuses_writes_until_the_guard_drops() {
        {
            let _live = LiveModeForTest::on();
            assert!(!disk_writes_allowed());
        }
        assert!(disk_writes_allowed());
    }

    #[test]
    fn the_kernel_call_turns_writes_off() {
        let _restore = LiveModeForTest::on();
        test_support::LIVE.with(|live| live.set(false));
        starstruck_rust_storage_enter_live_mode();
        assert!(!disk_writes_allowed());
    }
}
