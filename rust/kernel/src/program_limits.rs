//! Per-program limits on the kernel's shared pools, so one program cannot
//! use up what every program shares. See `docs/architecture/program-limits.md`
//! and `docs/architecture/service-manager.md`.
//!
//! The pools are small on purpose (minimal RAM): 8 message channels and 4
//! child-program records for the whole system. Without a limit, one program
//! in a loop could take all of them and every other program would fail.
//!
//! Each program carries its own [`ProgramLimits`]. A program that starts
//! another may give it smaller limits, never larger ones than its own.

/// Channel ends one program may hold when it asks for a new channel, by
/// default: 8 ends, so at most 4 whole channels, half of the system's 8.
/// Ends it received from elsewhere count too.
pub const MAX_CHANNEL_ENDS_PER_PROGRAM: u32 = 8;

/// Children one program may have started that are still running or not yet
/// cleaned up, by default: 2 of the system's 4 child records.
pub const MAX_CHILDREN_PER_PROGRAM: u32 = 2;

/// Extra memory pages one program may ask for with `memory_grow`, by
/// default: 64 pages, 256 KiB. Its image and stack come on top.
pub const MAX_HEAP_PAGES_PER_PROGRAM: u32 = 64;

/// The most extra pages any program may have: the kernel's heap window
/// (`STARSTRUCK_ADDRESS_SPACE_HEAP_WINDOW_PAGES`).
pub const HEAP_WINDOW_PAGES: u32 = 256;

/// Ticks in one processor-time window (`STARSTRUCK_X64_CPU_WINDOW_TICKS`).
pub const CPU_WINDOW_TICKS: u32 = 100;

/// Not allowed: more than the parent has.
pub const EPERM: i64 = 1;
/// Try again later: a child must end first.
pub const EAGAIN: i64 = 11;
/// Not enough memory (or the program's memory limit is reached).
pub const ENOMEM: i64 = 12;
/// Bad argument.
pub const EINVAL: i64 = 22;
/// Too many open handles (per program).
pub const EMFILE: i64 = 24;

/// One program's limits. `cpu_share` is timer ticks per 100-tick window, 0
/// for no processor-time budget.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct ProgramLimits {
    pub heap_pages: u32,
    pub children: u32,
    pub channel_ends: u32,
    pub cpu_share: u32,
}

const _: () = assert!(size_of::<ProgramLimits>() == 16);

/// What a program gets when nothing else is said: the limits above and no
/// processor-time budget.
pub const DEFAULT_LIMITS: ProgramLimits = ProgramLimits {
    heap_pages: MAX_HEAP_PAGES_PER_PROGRAM,
    children: MAX_CHILDREN_PER_PROGRAM,
    channel_ends: MAX_CHANNEL_ENDS_PER_PROGRAM,
    cpu_share: 0,
};

const fn min(a: u32, b: u32) -> u32 {
    if a < b { a } else { b }
}

/// Is `share` within `limit`, where 0 means "no budget"? A budgeted parent
/// can only give a budgeted child no more than its own share.
const fn share_within(share: u32, limit: u32) -> bool {
    if limit == 0 {
        share <= CPU_WINDOW_TICKS
    } else {
        share != 0 && share <= limit
    }
}

/// The limits a new child gets from a parent with `parent`'s limits.
///
/// - No request: the defaults, each lowered to the parent's own limit, and
///   the parent's processor-time share.
/// - A request: used as given, if every value is within what the kernel
///   supports (`EINVAL` otherwise) and within the parent's (`EPERM`).
pub const fn child_limits(
    parent: &ProgramLimits,
    requested: Option<&ProgramLimits>,
) -> Result<ProgramLimits, i64> {
    match requested {
        None => Ok(ProgramLimits {
            heap_pages: min(DEFAULT_LIMITS.heap_pages, parent.heap_pages),
            children: min(DEFAULT_LIMITS.children, parent.children),
            channel_ends: min(DEFAULT_LIMITS.channel_ends, parent.channel_ends),
            cpu_share: parent.cpu_share,
        }),
        Some(asked) => {
            if asked.heap_pages > HEAP_WINDOW_PAGES || asked.cpu_share > CPU_WINDOW_TICKS {
                return Err(EINVAL);
            }
            if asked.heap_pages > parent.heap_pages
                || asked.children > parent.children
                || asked.channel_ends > parent.channel_ends
                || !share_within(asked.cpu_share, parent.cpu_share)
            {
                return Err(EPERM);
            }
            Ok(*asked)
        }
    }
}

/// May a program holding `ends_held` channel ends create one more channel
/// (two more ends) under `limit`? `EMFILE` if not.
pub const fn check_new_channel(limit: u32, ends_held: u32) -> Result<(), i64> {
    if limit < 2 || ends_held > limit - 2 {
        return Err(EMFILE);
    }
    Ok(())
}

/// May a program with `live_children` start another under `limit`?
/// `EAGAIN` if not.
pub const fn check_new_child(limit: u32, live_children: u32) -> Result<(), i64> {
    if live_children >= limit {
        return Err(EAGAIN);
    }
    Ok(())
}

/// May a program holding `held` extra pages ask for `count` more under
/// `limit`? `EINVAL` for 0 pages, `ENOMEM` past the limit.
pub const fn check_memory_grow(limit: u32, held: u32, count: u64) -> Result<(), i64> {
    if count == 0 {
        return Err(EINVAL);
    }
    if held >= limit || count > (limit - held) as u64 {
        return Err(ENOMEM);
    }
    Ok(())
}

const fn errno_result(result: Result<(), i64>) -> i64 {
    match result {
        Ok(()) => 0,
        Err(errno) => -errno,
    }
}

/// C ABI: the default limits.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_program_limits_default() -> ProgramLimits {
    DEFAULT_LIMITS
}

/// C ABI: the child's limits from the parent's and an optional request
/// (null for none). 0, `-EPERM` or `-EINVAL` (also for a null parent or
/// output).
///
/// # Safety
/// Non-null pointers must be aligned and valid; `out` must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_program_limits_for_child(
    parent: *const ProgramLimits,
    requested: *const ProgramLimits,
    out: *mut ProgramLimits,
) -> i64 {
    if parent.is_null() || out.is_null() {
        return -EINVAL;
    }
    // SAFETY: The caller provides valid, aligned pointers.
    let parent = unsafe { *parent };
    let requested = if requested.is_null() {
        None
    } else {
        // SAFETY: As above.
        Some(unsafe { *requested })
    };
    match child_limits(&parent, requested.as_ref()) {
        Ok(limits) => {
            // SAFETY: As above.
            unsafe { out.write(limits) };
            0
        }
        Err(errno) => -errno,
    }
}

/// C ABI: 0, `-EINVAL` (0 pages) or `-ENOMEM` (past the limit).
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_program_limit_memory_grow(
    limit: u32,
    held: u32,
    count: u64,
) -> i64 {
    errno_result(check_memory_grow(limit, held, count))
}

/// C ABI: 0, or `-EMFILE` when a new channel would pass the limit.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_program_limit_new_channel(limit: u32, ends_held: u32) -> i64 {
    errno_result(check_new_channel(limit, ends_held))
}

/// C ABI: 0, or `-EAGAIN` when a new child would pass the limit.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_program_limit_new_child(limit: u32, live_children: u32) -> i64 {
    errno_result(check_new_child(limit, live_children))
}

#[cfg(test)]
mod tests {
    use super::*;

    const ENDS: u32 = MAX_CHANNEL_ENDS_PER_PROGRAM;
    const PAGES: u32 = MAX_HEAP_PAGES_PER_PROGRAM;

    #[test]
    fn channels_stop_at_the_limit() {
        for held in 0..=6 {
            assert_eq!(check_new_channel(ENDS, held), Ok(()));
        }
        assert_eq!(check_new_channel(ENDS, 7), Err(EMFILE));
        assert_eq!(check_new_channel(ENDS, 8), Err(EMFILE));
        assert_eq!(check_new_channel(ENDS, u32::MAX), Err(EMFILE));
        assert_eq!(check_new_channel(0, 0), Err(EMFILE));
        assert_eq!(check_new_channel(1, 0), Err(EMFILE));
        assert_eq!(check_new_channel(2, 0), Ok(()));
        assert_eq!(starstruck_rust_program_limit_new_channel(ENDS, 6), 0);
        assert_eq!(starstruck_rust_program_limit_new_channel(ENDS, 7), -EMFILE);
    }

    #[test]
    fn memory_stops_at_the_limit() {
        assert_eq!(check_memory_grow(PAGES, 0, 1), Ok(()));
        assert_eq!(check_memory_grow(PAGES, 0, 64), Ok(()));
        assert_eq!(check_memory_grow(PAGES, 62, 2), Ok(()));
        assert_eq!(check_memory_grow(PAGES, 0, 0), Err(EINVAL));
        assert_eq!(check_memory_grow(PAGES, 0, 65), Err(ENOMEM));
        assert_eq!(check_memory_grow(PAGES, 63, 2), Err(ENOMEM));
        assert_eq!(check_memory_grow(PAGES, 64, 1), Err(ENOMEM));
        assert_eq!(check_memory_grow(PAGES, u32::MAX, 1), Err(ENOMEM));
        assert_eq!(check_memory_grow(PAGES, 0, u64::MAX), Err(ENOMEM));
        assert_eq!(check_memory_grow(0, 0, 1), Err(ENOMEM));
        assert_eq!(check_memory_grow(8, 4, 4), Ok(()));
        assert_eq!(starstruck_rust_program_limit_memory_grow(PAGES, 2, 62), 0);
        assert_eq!(
            starstruck_rust_program_limit_memory_grow(PAGES, 2, 63),
            -ENOMEM
        );
        assert_eq!(
            starstruck_rust_program_limit_memory_grow(PAGES, 2, 0),
            -EINVAL
        );
    }

    #[test]
    fn children_stop_at_the_limit() {
        assert_eq!(check_new_child(2, 0), Ok(()));
        assert_eq!(check_new_child(2, 1), Ok(()));
        assert_eq!(check_new_child(2, 2), Err(EAGAIN));
        assert_eq!(check_new_child(2, u32::MAX), Err(EAGAIN));
        assert_eq!(check_new_child(0, 0), Err(EAGAIN));
        assert_eq!(starstruck_rust_program_limit_new_child(2, 1), 0);
        assert_eq!(starstruck_rust_program_limit_new_child(2, 2), -EAGAIN);
    }

    #[test]
    fn a_child_gets_the_defaults_lowered_to_its_parent() {
        assert_eq!(child_limits(&DEFAULT_LIMITS, None), Ok(DEFAULT_LIMITS));
        let small = ProgramLimits {
            heap_pages: 8,
            children: 0,
            channel_ends: 2,
            cpu_share: 10,
        };
        assert_eq!(child_limits(&small, None), Ok(small));
        let big = ProgramLimits {
            heap_pages: 200,
            children: 4,
            channel_ends: 16,
            cpu_share: 0,
        };
        assert_eq!(child_limits(&big, None), Ok(DEFAULT_LIMITS));
    }

    #[test]
    fn a_child_never_gets_more_than_its_parent() {
        let parent = ProgramLimits {
            heap_pages: 32,
            children: 1,
            channel_ends: 4,
            cpu_share: 20,
        };
        let mut asked = ProgramLimits {
            heap_pages: 16,
            children: 0,
            channel_ends: 2,
            cpu_share: 5,
        };
        assert_eq!(child_limits(&parent, Some(&asked)), Ok(asked));
        asked.heap_pages = 33;
        assert_eq!(child_limits(&parent, Some(&asked)), Err(EPERM));
        asked.heap_pages = 16;
        asked.children = 2;
        assert_eq!(child_limits(&parent, Some(&asked)), Err(EPERM));
        asked.children = 0;
        asked.channel_ends = 6;
        assert_eq!(child_limits(&parent, Some(&asked)), Err(EPERM));
        asked.channel_ends = 2;
        // A budgeted parent cannot give an unbudgeted child, or a larger share.
        asked.cpu_share = 0;
        assert_eq!(child_limits(&parent, Some(&asked)), Err(EPERM));
        asked.cpu_share = 21;
        assert_eq!(child_limits(&parent, Some(&asked)), Err(EPERM));
        asked.cpu_share = 20;
        assert_eq!(child_limits(&parent, Some(&asked)), Ok(asked));
        // An unbudgeted parent may give any share, up to the window.
        let free = DEFAULT_LIMITS;
        let mut child = ProgramLimits {
            cpu_share: 100,
            ..DEFAULT_LIMITS
        };
        assert_eq!(child_limits(&free, Some(&child)), Ok(child));
        child.cpu_share = 101;
        assert_eq!(child_limits(&free, Some(&child)), Err(EINVAL));
        // More than the heap window is never possible.
        let wide = ProgramLimits {
            heap_pages: 1000,
            ..DEFAULT_LIMITS
        };
        let asked = ProgramLimits {
            heap_pages: 257,
            ..DEFAULT_LIMITS
        };
        assert_eq!(child_limits(&wide, Some(&asked)), Err(EINVAL));
    }

    #[test]
    fn ffi_for_child() {
        let parent = DEFAULT_LIMITS;
        let asked = ProgramLimits {
            heap_pages: 4,
            children: 0,
            channel_ends: 2,
            cpu_share: 10,
        };
        let mut out = ProgramLimits {
            heap_pages: 9,
            children: 9,
            channel_ends: 9,
            cpu_share: 9,
        };
        // SAFETY: Valid local pointers.
        unsafe {
            assert_eq!(
                starstruck_rust_program_limits_for_child(&parent, &asked, &mut out),
                0
            );
            assert_eq!(out, asked);
            assert_eq!(
                starstruck_rust_program_limits_for_child(&parent, core::ptr::null(), &mut out),
                0
            );
            assert_eq!(out, DEFAULT_LIMITS);
            let bad = ProgramLimits {
                children: 3,
                ..asked
            };
            assert_eq!(
                starstruck_rust_program_limits_for_child(&parent, &bad, &mut out),
                -EPERM
            );
            assert_eq!(
                starstruck_rust_program_limits_for_child(core::ptr::null(), &asked, &mut out),
                -EINVAL
            );
        }
        assert_eq!(starstruck_rust_program_limits_default(), DEFAULT_LIMITS);
    }
}
