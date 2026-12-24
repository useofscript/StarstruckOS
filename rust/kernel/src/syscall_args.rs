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
/// `channel_create(pair_out)`: make a channel; store its two endpoint
/// handles (two u32s) at `pair_out`.
pub const SYSCALL_CHANNEL_CREATE: u64 = 5;
/// `channel_send(handle, buffer, length)`: queue one message.
pub const SYSCALL_CHANNEL_SEND: u64 = 6;
/// `channel_receive(handle, buffer, capacity)`: take the oldest message and
/// return its length.
pub const SYSCALL_CHANNEL_RECEIVE: u64 = 7;
/// `spawn(image, image_size, handles, handle_count)`: start a program from a
/// static ELF image in the caller's memory and move `handle_count` handles
/// (a u32 array at `handles`) into it; returns 0.
pub const SYSCALL_SPAWN: u64 = 8;
/// `process_wait(handle, status_out)`: store a child's exit status (u64) at
/// `status_out` once it has ended; the caller sleeps while it runs.
pub const SYSCALL_PROCESS_WAIT: u64 = 9;
/// `process_kill(handle)`: stop a child program that is not running right
/// now; it ends as if it had exited with the "killed" status.
pub const SYSCALL_PROCESS_KILL: u64 = 10;
/// `process_control(wraith_handle, pid, action)`: Fyxa WRAITH pauses (1),
/// resumes (2) or ends (3) a program by its process id. Only the holder of
/// the kernel's WRAITH channel may call it.
pub const SYSCALL_PROCESS_CONTROL: u64 = 11;
/// `process_control` actions.
pub const PROCESS_CONTROL_SUSPEND: u64 = 1;
pub const PROCESS_CONTROL_RESUME: u64 = 2;
pub const PROCESS_CONTROL_END: u64 = 3;
/// `memory_grow(page_count)`: add zeroed, writable, not-executable pages to
/// the caller's memory; returns the address of the first new page. Pages
/// stay until the program ends.
pub const SYSCALL_MEMORY_GROW: u64 = 12;
/// `sleep(milliseconds)`: the caller waits without using the processor, for
/// at least that long (rounded up to whole 10 ms timer ticks). 0 returns at
/// once.
pub const SYSCALL_SLEEP: u64 = 13;
/// Longest single sleep: one minute.
pub const MAX_SLEEP_MS: u64 = 60_000;
/// Milliseconds per timer tick (100 Hz).
pub const MS_PER_TICK: u64 = 10;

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
pub const E2BIG: i64 = 7;
pub const EBADF: i64 = 9;
pub const EFAULT: i64 = 14;
pub const EINVAL: i64 = 22;
pub const ENOSYS: i64 = 38;
pub const EMSGSIZE: i64 = 90;

/// Largest channel message. Matches `CHANNEL_MESSAGE_MAX` in `channel.rs`.
pub const MAX_MESSAGE: u64 = crate::channel::CHANNEL_MESSAGE_MAX as u64;
/// Bytes `channel_create` writes: two u32 handles.
pub const CHANNEL_PAIR_BYTES: u64 = 8;

/// Largest ELF image `spawn` copies from the caller. Matches
/// `STARSTRUCK_X64_SPAWN_MAX_IMAGE` in `program_spawn.h`.
pub const MAX_SPAWN_IMAGE: u64 = 64 * 1024;
/// Most handles one `spawn` may pass. Matches
/// `STARSTRUCK_X64_SPAWN_MAX_HANDLES` in `program_spawn.h`.
pub const MAX_SPAWN_HANDLES: u64 = 8;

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
    ChannelCreate = 5,
    ChannelSend = 6,
    ChannelReceive = 7,
    Spawn = 8,
    ProcessWait = 9,
    ProcessKill = 10,
    ProcessControl = 11,
    MemoryGrow = 12,
    Sleep = 13,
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
        SYSCALL_CHANNEL_CREATE => SyscallKind::ChannelCreate,
        SYSCALL_CHANNEL_SEND => SyscallKind::ChannelSend,
        SYSCALL_CHANNEL_RECEIVE => SyscallKind::ChannelReceive,
        SYSCALL_SPAWN => SyscallKind::Spawn,
        SYSCALL_PROCESS_WAIT => SyscallKind::ProcessWait,
        SYSCALL_PROCESS_KILL => SyscallKind::ProcessKill,
        SYSCALL_PROCESS_CONTROL => SyscallKind::ProcessControl,
        SYSCALL_MEMORY_GROW => SyscallKind::MemoryGrow,
        SYSCALL_SLEEP => SyscallKind::Sleep,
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

/// Check that `[address, address + length)` lies inside the user window,
/// else `EFAULT`. A zero length touches nothing and always passes. The end
/// is checked by subtraction, so no addition can overflow. Only a numeric
/// check: the dispatcher must still check the pages.
pub const fn check_user_range(address: u64, length: u64) -> Result<(), i64> {
    if length == 0 {
        return Ok(());
    }
    if address < USER_BASE || address >= USER_LIMIT || length > USER_LIMIT - address {
        return Err(EFAULT);
    }
    Ok(())
}

/// Check `channel_send(handle, buffer, length)` in a fixed order: handle
/// (`EBADF`), then length (`EMSGSIZE` above `MAX_MESSAGE`), then buffer
/// (`EFAULT`). Returns the handle.
pub const fn check_channel_send(handle: u64, buffer: u64, length: u64) -> Result<u32, i64> {
    let handle = match check_handle(handle) {
        Ok(handle) => handle,
        Err(errno) => return Err(errno),
    };
    if length > MAX_MESSAGE {
        return Err(EMSGSIZE);
    }
    match check_user_range(buffer, length) {
        Ok(()) => Ok(handle),
        Err(errno) => Err(errno),
    }
}

/// Bytes `channel_receive` may write: the capacity, capped at `MAX_MESSAGE`
/// because no message is longer.
pub const fn receive_window(capacity: u64) -> u64 {
    if capacity > MAX_MESSAGE {
        MAX_MESSAGE
    } else {
        capacity
    }
}

/// `channel_receive` flag (R10): return `EAGAIN` at once instead of sleeping
/// while the inbox is empty and the other end is open.
pub const CHANNEL_RECEIVE_NO_WAIT: u64 = 1;

/// Check `channel_receive`'s flags: only [`CHANNEL_RECEIVE_NO_WAIT`] is
/// known; any other bit is `EINVAL`.
pub const fn check_channel_receive_flags(flags: u64) -> Result<(), i64> {
    if flags & !CHANNEL_RECEIVE_NO_WAIT != 0 {
        return Err(EINVAL);
    }
    Ok(())
}

/// C ABI: check `channel_receive`'s flags. Returns 0 or `-EINVAL`.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_syscall_channel_receive_flags_check(flags: u64) -> i64 {
    match check_channel_receive_flags(flags) {
        Ok(()) => 0,
        Err(errno) => -errno,
    }
}

/// Check `channel_receive(handle, buffer, capacity)`: handle (`EBADF`), then
/// the buffer's usable window (`EFAULT`). Returns the handle and the window.
pub const fn check_channel_receive(
    handle: u64,
    buffer: u64,
    capacity: u64,
) -> Result<(u32, u64), i64> {
    let handle = match check_handle(handle) {
        Ok(handle) => handle,
        Err(errno) => return Err(errno),
    };
    let window = receive_window(capacity);
    match check_user_range(buffer, window) {
        Ok(()) => Ok((handle, window)),
        Err(errno) => Err(errno),
    }
}

/// Check `spawn(image, image_size, handles, handle_count)` before any user
/// memory is read: size (`EINVAL` for 0, `E2BIG` above `MAX_SPAWN_IMAGE`),
/// then count (`EINVAL` above `MAX_SPAWN_HANDLES`), then both ranges
/// (`EFAULT`). The handle array may be anything when the count is 0.
pub const fn check_spawn(
    image: u64,
    image_size: u64,
    handles: u64,
    handle_count: u64,
) -> Result<(), i64> {
    if image_size == 0 {
        return Err(EINVAL);
    }
    if image_size > MAX_SPAWN_IMAGE {
        return Err(E2BIG);
    }
    if handle_count > MAX_SPAWN_HANDLES {
        return Err(EINVAL);
    }
    if let Err(errno) = check_user_range(image, image_size) {
        return Err(errno);
    }
    check_user_range(handles, handle_count * 4)
}

/// Check `process_wait(handle, status_out)`: handle (`EBADF`), then the
/// 8-byte status buffer (`EFAULT`). Returns the handle.
pub const fn check_process_wait(handle: u64, status_out: u64) -> Result<u32, i64> {
    let handle = match check_handle(handle) {
        Ok(handle) => handle,
        Err(errno) => return Err(errno),
    };
    match check_user_range(status_out, 8) {
        Ok(()) => Ok(handle),
        Err(errno) => Err(errno),
    }
}

/// Check `process_kill(handle)`: the handle (`EBADF`). Returns it.
pub const fn check_process_kill(handle: u64) -> Result<u32, i64> {
    check_handle(handle)
}

/// Check `process_control(handle, pid, action)`: the handle (`EBADF`), then
/// the process id (1 to `u32::MAX`, the ids WRAITH's events carry) and the
/// action (`EINVAL`). Returns the handle.
pub const fn check_process_control(handle: u64, pid: u64, action: u64) -> Result<u32, i64> {
    let handle = match check_handle(handle) {
        Ok(handle) => handle,
        Err(errno) => return Err(errno),
    };
    if pid == 0 || pid > u32::MAX as u64 {
        return Err(EINVAL);
    }
    if action < PROCESS_CONTROL_SUSPEND || action > PROCESS_CONTROL_END {
        return Err(EINVAL);
    }
    Ok(handle)
}

/// C ABI: decode a syscall number. Returns 0 (exit), 1 (write), 2 (yield),
/// 3 (close), 4 (duplicate), 5 (channel_create), 6 (channel_send),
/// 7 (channel_receive), 8 (spawn), 9 (process_wait), 10 (process_kill),
/// 11 (process_control), 12 (memory_grow), 13 (sleep), or `0xFFFF_FFFF` for
/// an unknown number.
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

/// C ABI: check a `channel_create` output pointer. Returns 0 or `-EFAULT`.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_syscall_channel_pair_check(pair_out: u64) -> i64 {
    match check_user_range(pair_out, CHANNEL_PAIR_BYTES) {
        Ok(()) => 0,
        Err(errno) => -errno,
    }
}

/// C ABI: check `channel_send` arguments. Returns the handle (positive) or a
/// negative errno.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_syscall_channel_send_check(
    handle: u64,
    buffer: u64,
    length: u64,
) -> i64 {
    match check_channel_send(handle, buffer, length) {
        Ok(handle) => i64::from(handle),
        Err(errno) => -errno,
    }
}

/// C ABI: check `channel_receive` arguments. Returns the handle (positive)
/// and stores the writable window (0..=`MAX_MESSAGE` bytes) in
/// `window_out`, or returns a negative errno and stores 0.
///
/// # Safety
/// `window_out` must be null or a writable, aligned u64.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_syscall_channel_receive_check(
    handle: u64,
    buffer: u64,
    capacity: u64,
    window_out: *mut u64,
) -> i64 {
    if window_out.is_null() {
        return -EINVAL;
    }
    // SAFETY: Checked non-null above; the caller guarantees it is writable.
    unsafe { window_out.write(0) };
    match check_channel_receive(handle, buffer, capacity) {
        Ok((handle, window)) => {
            // SAFETY: As above.
            unsafe { window_out.write(window) };
            i64::from(handle)
        }
        Err(errno) => -errno,
    }
}

/// C ABI: check `spawn` arguments. Returns 0 or a negative errno.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_syscall_spawn_check(
    image: u64,
    image_size: u64,
    handles: u64,
    handle_count: u64,
) -> i64 {
    match check_spawn(image, image_size, handles, handle_count) {
        Ok(()) => 0,
        Err(errno) => -errno,
    }
}

/// C ABI: check `process_kill` arguments. Returns the handle (positive) or
/// `-EBADF`.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_syscall_process_kill_check(handle: u64) -> i64 {
    match check_process_kill(handle) {
        Ok(handle) => i64::from(handle),
        Err(errno) => -errno,
    }
}

/// Timer ticks for a `sleep` of `milliseconds`, rounded up; `EINVAL` past
/// one minute.
pub const fn check_sleep(milliseconds: u64) -> Result<u64, i64> {
    if milliseconds > MAX_SLEEP_MS {
        return Err(EINVAL);
    }
    Ok(milliseconds.div_ceil(MS_PER_TICK))
}

/// C ABI: timer ticks for `sleep` (0 or more), or `-EINVAL`.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_syscall_sleep_ticks(milliseconds: u64) -> i64 {
    match check_sleep(milliseconds) {
        Ok(ticks) => ticks as i64,
        Err(errno) => -errno,
    }
}

/// C ABI: check `process_control` arguments. Returns the handle (positive)
/// or `-EBADF` / `-EINVAL`.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_syscall_process_control_check(
    handle: u64,
    pid: u64,
    action: u64,
) -> i64 {
    match check_process_control(handle, pid, action) {
        Ok(handle) => i64::from(handle),
        Err(errno) => -errno,
    }
}

/// C ABI: check `process_wait` arguments. Returns the handle (positive) or a
/// negative errno.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_syscall_process_wait_check(handle: u64, status_out: u64) -> i64 {
    match check_process_wait(handle, status_out) {
        Ok(handle) => i64::from(handle),
        Err(errno) => -errno,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn receive_flags_know_only_no_wait() {
        assert_eq!(check_channel_receive_flags(0), Ok(()));
        assert_eq!(check_channel_receive_flags(CHANNEL_RECEIVE_NO_WAIT), Ok(()));
        assert_eq!(check_channel_receive_flags(2), Err(EINVAL));
        assert_eq!(check_channel_receive_flags(u64::MAX), Err(EINVAL));
        assert_eq!(starstruck_rust_syscall_channel_receive_flags_check(1), 0);
        assert_eq!(
            starstruck_rust_syscall_channel_receive_flags_check(3),
            -EINVAL
        );
    }

    const BUFFER: u64 = USER_BASE + 0x2000;

    #[test]
    fn decodes_only_the_known_numbers() {
        assert_eq!(decode(0), SyscallKind::Exit);
        assert_eq!(decode(1), SyscallKind::Write);
        assert_eq!(decode(2), SyscallKind::Yield);
        assert_eq!(decode(3), SyscallKind::Close);
        assert_eq!(decode(4), SyscallKind::Duplicate);
        assert_eq!(decode(5), SyscallKind::ChannelCreate);
        assert_eq!(decode(6), SyscallKind::ChannelSend);
        assert_eq!(decode(7), SyscallKind::ChannelReceive);
        assert_eq!(decode(8), SyscallKind::Spawn);
        assert_eq!(decode(9), SyscallKind::ProcessWait);
        assert_eq!(decode(10), SyscallKind::ProcessKill);
        assert_eq!(decode(11), SyscallKind::ProcessControl);
        assert_eq!(decode(12), SyscallKind::MemoryGrow);
        assert_eq!(decode(13), SyscallKind::Sleep);
        for number in [
            14,
            (1 << 32) | 5,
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
        assert_eq!(starstruck_rust_syscall_decode(5), 5);
        assert_eq!(starstruck_rust_syscall_decode(6), 6);
        assert_eq!(starstruck_rust_syscall_decode(7), 7);
        assert_eq!(starstruck_rust_syscall_decode(8), 8);
        assert_eq!(starstruck_rust_syscall_decode(9), 9);
        assert_eq!(starstruck_rust_syscall_decode(10), 10);
        assert_eq!(starstruck_rust_syscall_decode(11), 11);
        assert_eq!(starstruck_rust_syscall_decode(12), 12);
        assert_eq!(starstruck_rust_syscall_decode(13), 13);
        assert_eq!(starstruck_rust_syscall_decode(14), u32::MAX);
    }

    #[test]
    fn process_control_checks_handle_then_pid_then_action() {
        assert_eq!(check_process_control(5, 17, 1), Ok(5));
        assert_eq!(check_process_control(5, u64::from(u32::MAX), 3), Ok(5));
        assert_eq!(check_process_control(0, 0, 0), Err(EBADF));
        assert_eq!(check_process_control(5, 0, 1), Err(EINVAL));
        assert_eq!(
            check_process_control(5, u64::from(u32::MAX) + 1, 1),
            Err(EINVAL)
        );
        assert_eq!(check_process_control(5, 17, 0), Err(EINVAL));
        assert_eq!(check_process_control(5, 17, 4), Err(EINVAL));
        assert_eq!(starstruck_rust_syscall_process_control_check(7, 1, 2), 7);
        assert_eq!(
            starstruck_rust_syscall_process_control_check(7, 1, 9),
            -EINVAL
        );
        assert_eq!(
            starstruck_rust_syscall_process_control_check(0, 1, 2),
            -EBADF
        );
    }

    #[test]
    fn process_kill_checks_the_handle() {
        assert_eq!(check_process_kill(5), Ok(5));
        assert_eq!(check_process_kill(0), Err(EBADF));
        assert_eq!(check_process_kill(u64::from(u32::MAX) + 1), Err(EBADF));
        assert_eq!(starstruck_rust_syscall_process_kill_check(7), 7);
        assert_eq!(starstruck_rust_syscall_process_kill_check(0), -EBADF);
    }

    #[test]
    fn process_wait_checks_handle_then_buffer() {
        assert_eq!(check_process_wait(5, BUFFER), Ok(5));
        assert_eq!(check_process_wait(0, BUFFER), Err(EBADF));
        assert_eq!(check_process_wait(u64::from(u32::MAX) + 1, 0), Err(EBADF));
        assert_eq!(check_process_wait(5, 0), Err(EFAULT));
        assert_eq!(check_process_wait(5, USER_LIMIT - 4), Err(EFAULT));
        assert_eq!(starstruck_rust_syscall_process_wait_check(7, BUFFER), 7);
        assert_eq!(starstruck_rust_syscall_process_wait_check(7, 0), -EFAULT);
    }

    #[test]
    fn sleep_rounds_up_to_whole_ticks() {
        assert_eq!(check_sleep(0), Ok(0));
        assert_eq!(check_sleep(1), Ok(1));
        assert_eq!(check_sleep(10), Ok(1));
        assert_eq!(check_sleep(11), Ok(2));
        assert_eq!(check_sleep(1000), Ok(100));
        assert_eq!(check_sleep(MAX_SLEEP_MS), Ok(6000));
        assert_eq!(check_sleep(MAX_SLEEP_MS + 1), Err(EINVAL));
        assert_eq!(check_sleep(u64::MAX), Err(EINVAL));
        assert_eq!(starstruck_rust_syscall_sleep_ticks(25), 3);
        assert_eq!(starstruck_rust_syscall_sleep_ticks(60_001), -EINVAL);
    }

    #[test]
    fn spawn_checks_size_then_count_then_ranges() {
        assert_eq!(check_spawn(BUFFER, 64, BUFFER, 1), Ok(()));
        assert_eq!(check_spawn(BUFFER, MAX_SPAWN_IMAGE, 0, 0), Ok(()));
        assert_eq!(check_spawn(BUFFER, 0, BUFFER, 1), Err(EINVAL));
        assert_eq!(check_spawn(0, MAX_SPAWN_IMAGE + 1, 0, 9), Err(E2BIG));
        assert_eq!(check_spawn(0, 64, 0, MAX_SPAWN_HANDLES + 1), Err(EINVAL));
        assert_eq!(check_spawn(0, 64, BUFFER, 1), Err(EFAULT));
        assert_eq!(check_spawn(USER_LIMIT - 8, 64, BUFFER, 1), Err(EFAULT));
        assert_eq!(check_spawn(BUFFER, 64, USER_LIMIT - 4, 2), Err(EFAULT));
        assert_eq!(starstruck_rust_syscall_spawn_check(BUFFER, 64, 0, 0), 0);
        assert_eq!(
            starstruck_rust_syscall_spawn_check(BUFFER, MAX_SPAWN_IMAGE + 1, 0, 0),
            -E2BIG
        );
    }

    #[test]
    fn user_range_stays_inside_the_window() {
        assert_eq!(check_user_range(0, 0), Ok(()));
        assert_eq!(check_user_range(u64::MAX, 0), Ok(()));
        assert_eq!(check_user_range(USER_BASE, 8), Ok(()));
        assert_eq!(check_user_range(USER_LIMIT - 8, 8), Ok(()));
        assert_eq!(check_user_range(USER_LIMIT - 7, 8), Err(EFAULT));
        assert_eq!(check_user_range(USER_BASE - 1, 1), Err(EFAULT));
        assert_eq!(check_user_range(u64::MAX, 8), Err(EFAULT));
        assert_eq!(starstruck_rust_syscall_channel_pair_check(BUFFER), 0);
        assert_eq!(
            starstruck_rust_syscall_channel_pair_check(USER_LIMIT - 4),
            -EFAULT
        );
        assert_eq!(starstruck_rust_syscall_channel_pair_check(0), -EFAULT);
    }

    #[test]
    fn channel_send_checks_run_in_order() {
        assert_eq!(check_channel_send(5, BUFFER, 4), Ok(5));
        assert_eq!(check_channel_send(5, 0, 0), Ok(5));
        assert_eq!(check_channel_send(5, BUFFER, MAX_MESSAGE), Ok(5));
        assert_eq!(
            check_channel_send(5, BUFFER, MAX_MESSAGE + 1),
            Err(EMSGSIZE)
        );
        assert_eq!(check_channel_send(5, 0, 1), Err(EFAULT));
        // Bad handle wins over everything, then size, then the buffer.
        assert_eq!(check_channel_send(0, 0, u64::MAX), Err(EBADF));
        assert_eq!(check_channel_send(5, 0, u64::MAX), Err(EMSGSIZE));
        assert_eq!(starstruck_rust_syscall_channel_send_check(5, BUFFER, 4), 5);
        assert_eq!(
            starstruck_rust_syscall_channel_send_check(5, BUFFER, 65),
            -EMSGSIZE
        );
    }

    #[test]
    fn channel_receive_window_is_capped() {
        assert_eq!(check_channel_receive(5, BUFFER, 4), Ok((5, 4)));
        assert_eq!(
            check_channel_receive(5, BUFFER, 1 << 20),
            Ok((5, MAX_MESSAGE))
        );
        assert_eq!(check_channel_receive(5, 0, 0), Ok((5, 0)));
        // Only the capped window must be inside user space.
        assert_eq!(
            check_channel_receive(5, USER_LIMIT - MAX_MESSAGE, u64::MAX),
            Ok((5, MAX_MESSAGE))
        );
        assert_eq!(check_channel_receive(5, USER_LIMIT - 1, 2), Err(EFAULT));
        assert_eq!(check_channel_receive(0, 0, 8), Err(EBADF));

        let mut window = 7u64;
        let result =
            unsafe { starstruck_rust_syscall_channel_receive_check(5, BUFFER, 100, &mut window) };
        assert_eq!((result, window), (5, MAX_MESSAGE));
        let result = unsafe { starstruck_rust_syscall_channel_receive_check(5, 0, 8, &mut window) };
        assert_eq!((result, window), (-EFAULT, 0));
        let result = unsafe {
            starstruck_rust_syscall_channel_receive_check(5, BUFFER, 8, core::ptr::null_mut())
        };
        assert_eq!(result, -EINVAL);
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
