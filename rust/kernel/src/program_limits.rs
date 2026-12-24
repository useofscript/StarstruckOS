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

/// Extra memory pages one program may ask for with `memory_grow`: 64 pages,
/// 256 KiB. Its image and stack come on top. Pages go back when it ends.
pub const MAX_HEAP_PAGES_PER_PROGRAM: u32 = 64;

/// Too many open handles (per program).
pub const EMFILE: i64 = 24;
/// Try again later: a child must end first.
pub const EAGAIN: i64 = 11;
/// Not enough memory (or the program's memory limit is reached).
pub const ENOMEM: i64 = 12;
/// Bad argument.
pub const EINVAL: i64 = 22;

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

/// May a program holding `held` extra pages ask for `count` more? `EINVAL`
/// for 0 pages, `ENOMEM` past the limit.
pub const fn check_memory_grow(held: u32, count: u64) -> Result<(), i64> {
    if count == 0 {
        return Err(EINVAL);
    }
    if held >= MAX_HEAP_PAGES_PER_PROGRAM || count > (MAX_HEAP_PAGES_PER_PROGRAM - held) as u64 {
        return Err(ENOMEM);
    }
    Ok(())
}

/// C ABI: 0, `-EINVAL` (0 pages) or `-ENOMEM` (past the limit).
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_program_limit_memory_grow(held: u32, count: u64) -> i64 {
    match check_memory_grow(held, count) {
        Ok(()) => 0,
        Err(errno) => -errno,
    }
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
    fn memory_stops_at_sixty_four_pages() {
        assert_eq!(check_memory_grow(0, 1), Ok(()));
        assert_eq!(check_memory_grow(0, 64), Ok(()));
        assert_eq!(check_memory_grow(62, 2), Ok(()));
        assert_eq!(check_memory_grow(0, 0), Err(EINVAL));
        assert_eq!(check_memory_grow(0, 65), Err(ENOMEM));
        assert_eq!(check_memory_grow(63, 2), Err(ENOMEM));
        assert_eq!(check_memory_grow(64, 1), Err(ENOMEM));
        assert_eq!(check_memory_grow(u32::MAX, 1), Err(ENOMEM));
        assert_eq!(check_memory_grow(0, u64::MAX), Err(ENOMEM));
        assert_eq!(starstruck_rust_program_limit_memory_grow(2, 62), 0);
        assert_eq!(starstruck_rust_program_limit_memory_grow(2, 63), -ENOMEM);
        assert_eq!(starstruck_rust_program_limit_memory_grow(2, 0), -EINVAL);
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
