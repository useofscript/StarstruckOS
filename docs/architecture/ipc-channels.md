# IPC message channels

Status: programs can create channels and send and receive through handles
(system calls 5 to 7). The channel object is in Rust; the ring-3 boot smoke
runs a real round trip, and a second smoke has two separate programs talk
through one channel that the kernel connected before they started.

## What a channel is

A channel is a pair of endpoints. A message sent on one endpoint waits in
the other endpoint's inbox until it is received there. Programs will hold an
endpoint through a handle (see `handles.md`), so a program can only use a
channel it was given.

Code: `rust/kernel/src/channel.rs`, C header `kernel/x86_64/channel.h`.

## Limits, chosen for low RAM and steady speed

| Limit | Value |
| --- | --- |
| Channels in the whole kernel | 8 |
| Messages waiting per endpoint | 4 |
| Bytes per message | 64 |
| Memory for the whole pool | 4,488 bytes, no allocation |

These are small on purpose for a first version; raising them later only
changes constants. Every queue is bounded: a full inbox refuses a send with
`EAGAIN` (backpressure) instead of growing, so no program can make the
kernel use more memory.

## Rules

- **Endpoint ids** are `generation << 16 | (slot * 2 + endpoint + 1)`. The
  generation changes each time a slot is reused, so an old id can never
  reach a newer channel. 0 is never valid.
- **References:** each endpoint has a count, one per handle. This matches the
  `retain_object`/`release_object` callbacks the `duplicate` and `close`
  system calls already use. A new channel starts with one reference per
  endpoint.
- **Closing:** when an endpoint's last reference goes, its waiting messages
  are wiped and its id stops working. The peer can still receive what was
  already sent to it; after that, receive and send give `EPIPE`. When both
  ends are closed the slot is free.
- **Receive** returns the oldest message. A buffer smaller than the message
  gives `EMSGSIZE` and leaves the message queued, so nothing is ever cut
  short. A received message's bytes are cleared from kernel memory.
- **Errors:** `EBADF` (closed, stale or malformed id), `EAGAIN` (inbox full,
  or empty while the peer is open), `EPIPE` (peer closed), `EMSGSIZE`,
  `ENFILE` (all 8 channels in use), `ENOMEM` (reference count at its limit),
  `EINVAL` (bad pointer or damaged pool).

## System calls

| Number | Call | Result |
|---:|---|---|
| 5 | `channel_create(pair_out)` | 0 after storing two u32 handles at `pair_out`, or `-EFAULT` (not 8 writable user bytes), `-EMFILE` (fewer than two free handle slots), `-ENFILE` (all 8 channels in use) |
| 6 | `channel_send(handle, buffer, length)` | 0, or `-EBADF`, `-EINVAL` (handle is not a channel), `-EACCES` (no send right), `-EMSGSIZE` (over 64 bytes), `-EFAULT`, `-EAGAIN` (other end's inbox full), `-EPIPE` (other end closed) |
| 7 | `channel_receive(handle, buffer, capacity, flags)` | the message length, or `-EBADF`, `-EINVAL`, `-EACCES` (no receive right), `-EFAULT`, `-EPIPE` (empty, other end closed), `-EMSGSIZE` (capacity too small), `-EAGAIN` (empty, with flag 1 "do not wait", or the kernel could not put the caller to sleep), `-EINVAL` also for an unknown flag |

- **Sleeping receive:** when the inbox is empty and the other end is open,
  `channel_receive` puts the caller to sleep and checks again once woken.
  A send from the other end, or that end closing (its last handle closed or
  its program torn down), wakes it; a closed end then gives `-EPIPE`. Each
  endpoint has at most one sleeping receiver, kept in a 16-entry table in
  `struct starstruck_x64_kernel_objects` (`channel_waiters`), and the peer
  endpoint comes from `starstruck_rust_channel_peer`. Nothing else runs
  between the check and the sleep, because kernel code is never paused, so a
  message cannot be missed. Wakes may be spurious, since the receiver checks
  again. Messages the kernel itself sends straight into the pool do not wake
  anyone; the kernel only does that before a program starts.
- **Do not wait:** flags (R10) 1, `STARSTRUCK_X64_CHANNEL_RECEIVE_NO_WAIT`,
  returns `-EAGAIN` at once instead of sleeping, for a program that checks
  several things in turn or holds the other end itself. Any other flag bit
  is `-EINVAL`, checked in Rust (`check_channel_receive_flags`). The flags
  come from R10, so a program must set it (to 0 to wait) when an earlier
  call left a value there.
- **Handles and rights:** each new handle has kind 1 (channel) and two
  rights, send (1) and receive (2). `duplicate` can make a copy with fewer
  rights, for example a send-only handle to give to another program later.
- **References:** each handle holds one reference on its endpoint. The
  kernel's `retain_object`/`release_object` callbacks
  (`starstruck_x64_kernel_object_retain`/`_release`, with the channel pool as
  their context) let `close`, `duplicate` and process teardown manage them.
  When the last handle to an end closes, that end's waiting messages are
  wiped, and the channel is freed once both ends are closed.
- **Copies:** messages go through a 64-byte buffer on the kernel stack and
  the address-space copy helpers; the kernel never touches a user address
  directly. Arguments are checked in Rust first (handle, then size, then the
  user window). `channel_receive` checks that the buffer is writable before
  it takes a message, so a bad buffer or a too-small capacity loses nothing.
- **All or nothing:** `channel_create` checks the output address and that
  two handle slots are free before it makes a channel. If anything still
  fails, both handles and both endpoints are removed again.
- **Cost:** the kernel's pool is 4,488 bytes of `.bss`; the calls add about
  1.4 KB of code. Each call does a fixed amount of work.

## Connecting two programs

`starstruck_x64_channel_connect(pool, first_table, second_table, ...)` makes
a channel and puts one end, with send and receive rights, into each of two
handle tables. The kernel uses it to join two programs before they run. In a
fresh table that end is the first handle, `STARSTRUCK_HANDLE_FIRST`
(`0x10001`), so a program can find it without being told, like a startup
handle. It is all or nothing: if the second table is full, the first keeps no
handle and the pool keeps no channel. `channel_create` uses the same function
with one table for both ends.

The boot smoke "two-program channel smoke" runs this with two programs in
separate address spaces: one sends "ping", the other answers "pong", and
while a message has not arrived yet each one yields so the other can run.
Reaping the first program closes its end; reaping the second frees the
channel.

## Next steps

1. Programs can start another program and pass it a channel end with
   `spawn` (system call 8, `program-spawn.md`).
2. A blocking receive once the scheduler can put a task to sleep, so a
   waiting program stops yielding in a loop.
