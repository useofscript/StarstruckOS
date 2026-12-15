//! Pure syscall-number decoding and argument validation for the initial
//! vector-`0x80` user ABI.
//!
//! This module owns the syscall table and the numeric checks on syscall
//! arguments. It never touches user memory, page tables or scheduler state.
//! The C dispatcher (`kernel/x86_64/syscall.c`) keeps the live checks that
//! need kernel structures: the current task and process binding, the active
//! CR3, the user frame, page permissions, and the bounded copy from user
//! memory. A range accepted here is only numerically valid; it is never proof
//! that the range is mapped or readable.

/// `exit(status)`: terminate the current user task; never returns.
pub const SYSCALL_EXIT: u64 = 0;
/// `write(fd, buffer, length)`: bounded copy to a kernel output sink.
pub const SYSCALL_WRITE: u64 = 1;
/// `yield()`: cooperatively yield and resume.
pub const SYSCALL_YIELD: u64 = 2;
/// `close(handle)`: close one of the caller's handles.
pub const SYSCALL_CLOSE: u64 = 3;
/// `duplicate(handle, rights)`: make a second handle to the same object with
/// the same or fewer rights; returns the new handle.
pub const SYSCALL_DUPLICATE: u64 = 4;

/// Largest byte count one `write` call may copy.
pub const MAX_WRITE: u64 = 4096;

/// First user virtual address a syscall pointer may name. Matches
/// `STARSTRUCK_ADDRESS_SPACE_USER_BASE` in `address_space.h`.
pub const USER_BASE: u64 = 0x0000_7000_0000_0000;
/// End (exclusive) of the user window. Matches
/// `STARSTRUCK_ADDRESS_SPACE_USER_LIMIT` in `address_space.h`.
pub const USER_LIMIT: u64 = 0x0000_8000_0000_0000;

/// Positive errno values. Syscalls return them negated in RAX.
pub const EIO: i64 = 5;
pub const EBADF: i64 = 9;
pub const EFAULT: i64 = 14;
pub const EINVAL: i64 = 22;
pub const ENOSYS: i64 = 38;

/// Largest value a handle can have; handles are 32-bit.
pub const MAX_HANDLE: u64 = u32::MAX as u64;
/// Largest rights mask; rights are 8-bit.
pub const MAX_RIGHTS: u64 = u8::MAX as u64;

const STDOUT: u64 = 1;
const STDERR: u64 = 2;

const _: () = assert!(USER_BASE < USER_LIMIT);
const _: () = assert!(MAX_WRITE <= USER_LIMIT - USER_BASE);

/// Which syscall a number selects. The discriminants are the C ABI values
/// returned by [`starstruck_rust_syscall_decode`].
#[repr(u32)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SyscallKind {
    Exit = 0,
    Write = 1,
    Yield = 2,
    Close = 3,
    Duplicate = 4,
    Unknown = u32::MAX,
}

/// Map a raw RAX value to a known syscall. Every number outside the table,
/// including values that only differ in the upper bits, is `Unknown`.
pub const fn decode(number: u64) -> SyscallKind {
    match number {
        SYSCALL_EXIT => SyscallKind::Exit,
        SYSCALL_WRITE => SyscallKind::Write,
        SYSCALL_YIELD => SyscallKind::Yield,
        SYSCALL_CLOSE => SyscallKind::Close,
        SYSCALL_DUPLICATE => SyscallKind::Duplicate,
        _ => SyscallKind::Unknown,
    }
}

/// Outcome of checking `write` arguments before any user memory is read.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum WriteCheck {
    /// Zero-length write: succeed with 0 without reading user memory.
    Nothing,
    /// Copy exactly this many bytes (1..=`MAX_WRITE`) from the buffer.
    Copy(u64),
    /// Fail with this positive errno.
    Reject(i64),
}

/// Validate `write(descriptor, user_buffer, length)`.
///
/// The checks run in a fixed order so error results stay stable:
/// 1. descriptor must be 1 (stdout) or 2 (stderr), else `EBADF`;
/// 2. length must be at most `MAX_WRITE`, else `EINVAL`;
/// 3. a zero length succeeds without touching the buffer;
/// 4. an output sink must exist, else `EIO`;
/// 5. `[user_buffer, user_buffer + length)` must lie inside the user window,
///    else `EFAULT`. The end is checked by subtraction, so no addition can
///    overflow.
pub const fn check_write(
    descriptor: u64,
    user_buffer: u64,
    length: u64,
    sink_present: bool,
) -> WriteCheck {
    if descriptor != STDOUT && descriptor != STDERR {
        return WriteCheck::Reject(EBADF);
    }
    if length > MAX_WRITE {
        return WriteCheck::Reject(EINVAL);
    }
    if length == 0 {
        return WriteCheck::Nothing;
    }
    if !sink_present {
        return WriteCheck::Reject(EIO);
    }
    if user_buffer < USER_BASE || user_buffer >= USER_LIMIT || length > USER_LIMIT - user_buffer {
        return WriteCheck::Reject(EFAULT);
    }
    WriteCheck::Copy(length)
}

/// Check a raw handle argument. A handle is a non-zero 32-bit value; any
/// other register value can never name an open handle, so it is `EBADF`.
/// Whether the handle is open is checked later against the caller's table.
pub const fn check_handle(raw: u64) -> Result<u32, i64> {
    if raw == 0 || raw > MAX_HANDLE {
        return Err(EBADF);
    }
    Ok(raw as u32)
}

/// Check a raw rights argument: a non-zero 8-bit mask, else `EINVAL`.
/// Whether the source handle holds these rights is checked by the table.
pub const fn check_rights(raw: u64) -> Result<u8, i64> {
    if raw == 0 || raw > MAX_RIGHTS {
        return Err(EINVAL);
    }
    Ok(raw as u8)
}

/// C ABI: decode a syscall number. Returns 0 (exit), 1 (write), 2 (yield),
/// 3 (close), 4 (duplicate), or `0xFFFF_FFFF` for an unknown number.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_syscall_decode(number: u64) -> u32 {
    decode(number) as u32
}

/// C ABI: check `write` arguments.
///
/// Returns a negative errno to reject the call, 0 when there is nothing to
/// copy, or the positive number of bytes the caller may copy (never more than
/// `MAX_WRITE`). Any non-zero `sink_present` means an output sink exists.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_syscall_write_check(
    descriptor: u64,
    user_buffer: u64,
    length: u64,
    sink_present: u32,
) -> i64 {
    match check_write(descriptor, user_buffer, length, sink_present != 0) {
        WriteCheck::Nothing => 0,
        // Copy lengths are bounded by MAX_WRITE, so the cast cannot wrap.
        WriteCheck::Copy(bytes) => bytes as i64,
        WriteCheck::Reject(errno) => -errno,
    }
}

/// C ABI: check a handle argument. Returns the handle (positive, at most
/// `u32::MAX`) or `-EBADF`.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_syscall_handle_check(raw: u64) -> i64 {
    match check_handle(raw) {
        Ok(handle) => i64::from(handle),
        Err(errno) => -errno,
    }
}

/// C ABI: check a rights argument. Returns the rights mask (1..=255) or
/// `-EINVAL`.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_syscall_rights_check(raw: u64) -> i64 {
    match check_rights(raw) {
        Ok(rights) => i64::from(rights),
        Err(errno) => -errno,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const BUFFER: u64 = USER_BASE + 0x2000;

    #[test]
    fn decodes_only_the_known_numbers() {
        assert_eq!(decode(0), SyscallKind::Exit);
        assert_eq!(decode(1), SyscallKind::Write);
        assert_eq!(decode(2), SyscallKind::Yield);
        assert_eq!(decode(3), SyscallKind::Close);
        assert_eq!(decode(4), SyscallKind::Duplicate);
        for number in [
            5,
            0x80,
            (1 << 32) | 3,
            (1 << 32) | 4,
            u32::MAX as u64,
            1 << 32,
            (1 << 32) | 1,
            u64::MAX,
        ] {
            assert_eq!(decode(number), SyscallKind::Unknown, "number {number:#x}");
        }
    }

    #[test]
    fn ffi_decode_uses_the_c_values() {
        assert_eq!(starstruck_rust_syscall_decode(0), 0);
        assert_eq!(starstruck_rust_syscall_decode(1), 1);
        assert_eq!(starstruck_rust_syscall_decode(2), 2);
        assert_eq!(starstruck_rust_syscall_decode(3), 3);
        assert_eq!(starstruck_rust_syscall_decode(4), 4);
        assert_eq!(starstruck_rust_syscall_decode(5), u32::MAX);
    }

    #[test]
    fn handle_must_be_a_nonzero_32_bit_value() {
        assert_eq!(check_handle(1), Ok(1));
        assert_eq!(check_handle(0x1_0001), Ok(0x1_0001));
        assert_eq!(check_handle(MAX_HANDLE), Ok(u32::MAX));
        for raw in [0, MAX_HANDLE + 1, (1 << 32) | 1, u64::MAX] {
            assert_eq!(check_handle(raw), Err(EBADF), "raw {raw:#x}");
        }
        assert_eq!(starstruck_rust_syscall_handle_check(0x1_0001), 0x1_0001);
        assert_eq!(
            starstruck_rust_syscall_handle_check(MAX_HANDLE),
            i64::from(u32::MAX)
        );
        assert_eq!(starstruck_rust_syscall_handle_check(0), -EBADF);
        assert_eq!(starstruck_rust_syscall_handle_check(u64::MAX), -EBADF);
    }

    #[test]
    fn rights_must_be_a_nonzero_8_bit_mask() {
        assert_eq!(check_rights(1), Ok(1));
        assert_eq!(check_rights(MAX_RIGHTS), Ok(u8::MAX));
        for raw in [0, MAX_RIGHTS + 1, 0x101, u64::MAX] {
            assert_eq!(check_rights(raw), Err(EINVAL), "raw {raw:#x}");
        }
        assert_eq!(starstruck_rust_syscall_rights_check(3), 3);
        assert_eq!(starstruck_rust_syscall_rights_check(0), -EINVAL);
        assert_eq!(starstruck_rust_syscall_rights_check(0x100), -EINVAL);
    }

    #[test]
    fn accepts_stdout_and_stderr_only() {
        assert_eq!(check_write(1, BUFFER, 8, true), WriteCheck::Copy(8));
        assert_eq!(check_write(2, BUFFER, 8, true), WriteCheck::Copy(8));
        for descriptor in [0, 3, 1 << 32 | 1, u64::MAX] {
            assert_eq!(
                check_write(descriptor, BUFFER, 8, true),
                WriteCheck::Reject(EBADF)
            );
        }
    }

    #[test]
    fn bounds_the_length() {
        assert_eq!(
            check_write(1, BUFFER, MAX_WRITE, true),
            WriteCheck::Copy(MAX_WRITE)
        );
        assert_eq!(
            check_write(1, BUFFER, MAX_WRITE + 1, true),
            WriteCheck::Reject(EINVAL)
        );
        assert_eq!(
            check_write(1, BUFFER, u64::MAX, true),
            WriteCheck::Reject(EINVAL)
        );
    }

    #[test]
    fn zero_length_succeeds_without_a_sink_or_valid_buffer() {
        assert_eq!(check_write(1, 0, 0, false), WriteCheck::Nothing);
        assert_eq!(check_write(2, u64::MAX, 0, true), WriteCheck::Nothing);
    }

    #[test]
    fn missing_sink_is_an_io_error() {
        assert_eq!(check_write(1, BUFFER, 1, false), WriteCheck::Reject(EIO));
    }

    #[test]
    fn checks_run_in_a_fixed_order() {
        // Bad descriptor wins over every other problem.
        assert_eq!(
            check_write(7, 0, u64::MAX, false),
            WriteCheck::Reject(EBADF)
        );
        // Oversized length wins over a missing sink and a bad buffer.
        assert_eq!(
            check_write(1, 0, MAX_WRITE + 1, false),
            WriteCheck::Reject(EINVAL)
        );
        // A missing sink wins over a bad buffer.
        assert_eq!(check_write(1, 0, 1, false), WriteCheck::Reject(EIO));
    }

    #[test]
    fn buffer_must_stay_inside_the_user_window() {
        assert_eq!(check_write(1, USER_BASE, 1, true), WriteCheck::Copy(1));
        assert_eq!(
            check_write(1, USER_BASE - 1, 1, true),
            WriteCheck::Reject(EFAULT)
        );
        assert_eq!(check_write(1, 0, 1, true), WriteCheck::Reject(EFAULT));
        // Last byte of the window is fine; one past it is not.
        assert_eq!(check_write(1, USER_LIMIT - 1, 1, true), WriteCheck::Copy(1));
        assert_eq!(
            check_write(1, USER_LIMIT - MAX_WRITE, MAX_WRITE, true),
            WriteCheck::Copy(MAX_WRITE)
        );
        assert_eq!(
            check_write(1, USER_LIMIT - MAX_WRITE + 1, MAX_WRITE, true),
            WriteCheck::Reject(EFAULT)
        );
        assert_eq!(
            check_write(1, USER_LIMIT, 1, true),
            WriteCheck::Reject(EFAULT)
        );
        // Kernel-half and wrapping addresses never pass.
        assert_eq!(
            check_write(1, 0xFFFF_8000_0000_0000, 1, true),
            WriteCheck::Reject(EFAULT)
        );
        assert_eq!(
            check_write(1, u64::MAX, MAX_WRITE, true),
            WriteCheck::Reject(EFAULT)
        );
    }

    #[test]
    fn ffi_write_check_encodes_results() {
        assert_eq!(starstruck_rust_syscall_write_check(1, BUFFER, 8, 1), 8);
        assert_eq!(starstruck_rust_syscall_write_check(1, BUFFER, 0, 0), 0);
        assert_eq!(starstruck_rust_syscall_write_check(3, BUFFER, 8, 1), -EBADF);
        assert_eq!(
            starstruck_rust_syscall_write_check(1, BUFFER, MAX_WRITE + 1, 1),
            -EINVAL
        );
        assert_eq!(starstruck_rust_syscall_write_check(1, BUFFER, 8, 0), -EIO);
        assert_eq!(
            starstruck_rust_syscall_write_check(1, USER_BASE - 1, 8, 1),
            -EFAULT
        );
        // Any non-zero sink flag counts as present.
        assert_eq!(starstruck_rust_syscall_write_check(2, BUFFER, 4, 0x100), 4);
    }

    #[test]
    fn copy_never_exceeds_the_bounce_buffer() {
        let samples = [
            0,
            1,
            USER_BASE - 1,
            USER_BASE,
            BUFFER,
            USER_LIMIT - 1,
            USER_LIMIT,
            u64::MAX,
        ];
        for &buffer in &samples {
            for length in [0, 1, 2, MAX_WRITE - 1, MAX_WRITE, MAX_WRITE + 1, u64::MAX] {
                for descriptor in [0, 1, 2, 3] {
                    for sink in [false, true] {
                        if let WriteCheck::Copy(bytes) =
                            check_write(descriptor, buffer, length, sink)
                        {
                            assert!((1..=MAX_WRITE).contains(&bytes));
                            assert_eq!(bytes, length);
                            assert!(buffer >= USER_BASE);
                            assert!(buffer + bytes <= USER_LIMIT);
                        }
                    }
                }
            }
        }
    }
}
