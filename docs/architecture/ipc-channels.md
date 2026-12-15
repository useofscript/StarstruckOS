# IPC message channels

Status: the channel object exists in Rust and is tested on the host. It is
not yet reachable from programs; system calls that create channels and
send/receive through handles come next.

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

## Next steps

1. System calls: `channel_create` (two new handles), `channel_send` and
   `channel_receive` (bounded copies to and from user memory through the
   address-space helpers), with handle rights for send and receive.
2. Wire the pool into the kernel's `retain_object`/`release_object`
   callbacks so `close`, `duplicate` and process teardown manage channel
   references.
3. A blocking receive once the scheduler can put a task to sleep.
