//! Per-program limits on the kernel's shared pools, so one program cannot
//! use up what every program shares. See `docs/architecture/program-limits.md`.
//!
//! The pools are small on purpose (minimal RAM): 8 message channels and 4
//! child-program records for the whole system. Without a limit, one program
//! in a loop could take all of them and every other program would fail.

/// Channel ends one program may hold when it asks for a new channel: 8 ends,
/// so at most 4 whole channels, half of the system's 8. Ends it received
/// from elsewhere count too.
pub const MAX_CHANNEL_ENDS_PER_PROGRAM: u32 = 8;

/// Children one program may have started that are still running or not yet
/// cleaned up: 2 of the system's 4 child records.
pub const MAX_CHILDREN_PER_PROGRAM: u32 = 2;

/// Too many open handles (per program).
pub const EMFILE: i64 = 24;
/// Try again later: a child must end first.
pub const EAGAIN: i64 = 11;

/// May a program holding `ends_held` channel ends create one more channel
/// (two more ends)? `EMFILE` if not.
pub const fn check_new_channel(ends_held: u32) -> Result<(), i64> {
    if ends_held > MAX_CHANNEL_ENDS_PER_PROGRAM - 2 {
        return Err(EMFILE);
    }
    Ok(())
}

/// May a program with `live_children` start another? `EAGAIN` if not.
pub const fn check_new_child(live_children: u32) -> Result<(), i64> {
    if live_children >= MAX_CHILDREN_PER_PROGRAM {
        return Err(EAGAIN);
    }
    Ok(())
}

/// C ABI: 0, or `-EMFILE` when a new channel would pass the limit.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_program_limit_new_channel(ends_held: u32) -> i64 {
    match check_new_channel(ends_held) {
        Ok(()) => 0,
        Err(errno) => -errno,
    }
}

/// C ABI: 0, or `-EAGAIN` when a new child would pass the limit.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_program_limit_new_child(live_children: u32) -> i64 {
    match check_new_child(live_children) {
        Ok(()) => 0,
        Err(errno) => -errno,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn channels_stop_at_four_whole_channels() {
        for held in 0..=6 {
            assert_eq!(check_new_channel(held), Ok(()));
        }
        assert_eq!(check_new_channel(7), Err(EMFILE));
        assert_eq!(check_new_channel(8), Err(EMFILE));
        assert_eq!(check_new_channel(u32::MAX), Err(EMFILE));
        assert_eq!(starstruck_rust_program_limit_new_channel(6), 0);
        assert_eq!(starstruck_rust_program_limit_new_channel(7), -EMFILE);
    }

    #[test]
    fn children_stop_at_two() {
        assert_eq!(check_new_child(0), Ok(()));
        assert_eq!(check_new_child(1), Ok(()));
        assert_eq!(check_new_child(2), Err(EAGAIN));
        assert_eq!(check_new_child(u32::MAX), Err(EAGAIN));
        assert_eq!(starstruck_rust_program_limit_new_child(1), 0);
        assert_eq!(starstruck_rust_program_limit_new_child(2), -EAGAIN);
    }
}
