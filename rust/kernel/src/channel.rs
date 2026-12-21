//! Bounded message channels: the first kernel IPC object.
//!
//! A channel is a pair of endpoints. A message sent on one endpoint waits in
//! the other endpoint's inbox until it is received. Programs will reach an
//! endpoint only through a handle (see `handle_table.rs`); this module only
//! keeps the channels themselves.
//!
//! Design, chosen for low RAM, speed and safety:
//! - Fixed pool: [`CHANNEL_SLOTS`] channels, each with two inboxes of
//!   [`CHANNEL_QUEUE_DEPTH`] messages of at most [`CHANNEL_MESSAGE_MAX`]
//!   bytes. 4,488 bytes in total, no allocation, no locking inside (the
//!   caller serializes).
//! - Bounded queues with backpressure: a full inbox refuses a send with
//!   `EAGAIN` instead of growing. Nothing a program does can make the kernel
//!   use more memory.
//! - Every endpoint has a reference count; each handle to it holds one
//!   reference. When an endpoint's count reaches zero it is closed: messages
//!   still waiting for it are wiped, and its peer gets `EPIPE` when sending,
//!   or when receiving once its inbox is empty. When both endpoints are
//!   closed the slot is free again.
//! - An endpoint id is `generation << 16 | (slot * 2 + endpoint + 1)`. The
//!   generation changes every time the slot is reused, so a stale id can never
//!   reach a later channel. Id 0 is never valid.
//! - A receive into a buffer that is too small fails with `EMSGSIZE` and
//!   leaves the message queued, so no message is ever cut short silently.

use core::mem::{align_of, size_of};
use core::ptr;

/// Number of channels the kernel can hold at once.
pub const CHANNEL_SLOTS: usize = 8;
/// Messages one inbox can hold before sends are refused with `EAGAIN`.
pub const CHANNEL_QUEUE_DEPTH: usize = 4;
/// Largest message, in bytes.
pub const CHANNEL_MESSAGE_MAX: usize = 64;

pub const CHANNEL_OK: i32 = 0;
/// The endpoint id is not open (closed, stale or malformed).
pub const CHANNEL_EBADF: i32 = -9;
/// Inbox full (send) or empty while the peer is still open (receive).
pub const CHANNEL_EAGAIN: i32 = -11;
/// The reference count is at its limit.
pub const CHANNEL_ENOMEM: i32 = -12;
/// A bad argument: null pointer, misaligned pool, or a damaged pool.
pub const CHANNEL_EINVAL: i32 = -22;
/// Every channel slot is in use.
pub const CHANNEL_ENFILE: i32 = -23;
/// The peer endpoint is closed.
pub const CHANNEL_EPIPE: i32 = -32;
/// The message is larger than [`CHANNEL_MESSAGE_MAX`], or larger than the
/// receive buffer.
pub const CHANNEL_EMSGSIZE: i32 = -90;

const SLOT_BITS: u32 = 16;
const SLOT_MASK: u32 = (1 << SLOT_BITS) - 1;

#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct Message {
    length: u32,
    bytes: [u8; CHANNEL_MESSAGE_MAX],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct Inbox {
    messages: [Message; CHANNEL_QUEUE_DEPTH],
    head: u8,
    count: u8,
    reserved: u16,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct Channel {
    /// `inboxes[e]` holds messages waiting to be received on endpoint `e`.
    inboxes: [Inbox; 2],
    /// References held on each endpoint; 0 means that endpoint is closed.
    refs: [u16; 2],
    /// Bumped every time the slot is used; never 0 once used.
    generation: u16,
    /// 1 while either endpoint is open.
    open: u16,
}

/// The kernel's channel pool. C keeps it as opaque storage of the same size.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct ChannelPool {
    channels: [Channel; CHANNEL_SLOTS],
    live: u32,
    reserved: u32,
}

const _: () = assert!(size_of::<Message>() == 68);
const _: () = assert!(size_of::<Inbox>() == 276);
const _: () = assert!(size_of::<Channel>() == 560);
const _: () = assert!(size_of::<ChannelPool>() == 4488);
const _: () = assert!(align_of::<ChannelPool>() == 4);
const _: () = assert!(CHANNEL_SLOTS * 2 < SLOT_MASK as usize);
const _: () = assert!(CHANNEL_QUEUE_DEPTH <= u8::MAX as usize);

const EMPTY_MESSAGE: Message = Message {
    length: 0,
    bytes: [0; CHANNEL_MESSAGE_MAX],
};
const EMPTY_INBOX: Inbox = Inbox {
    messages: [EMPTY_MESSAGE; CHANNEL_QUEUE_DEPTH],
    head: 0,
    count: 0,
    reserved: 0,
};
const EMPTY_CHANNEL: Channel = Channel {
    inboxes: [EMPTY_INBOX; 2],
    refs: [0; 2],
    generation: 0,
    open: 0,
};

fn encode(slot: usize, endpoint: usize, generation: u16) -> u32 {
    (u32::from(generation) << SLOT_BITS) | (slot as u32 * 2 + endpoint as u32 + 1)
}

impl Inbox {
    fn wipe(&mut self) {
        *self = EMPTY_INBOX;
    }

    fn push(&mut self, bytes: &[u8]) -> Result<(), i32> {
        if usize::from(self.count) >= CHANNEL_QUEUE_DEPTH {
            return Err(CHANNEL_EAGAIN);
        }
        let index = (usize::from(self.head) + usize::from(self.count)) % CHANNEL_QUEUE_DEPTH;
        let message = &mut self.messages[index];
        message.bytes = [0; CHANNEL_MESSAGE_MAX];
        message.bytes[..bytes.len()].copy_from_slice(bytes);
        message.length = bytes.len() as u32;
        self.count += 1;
        Ok(())
    }

    fn front_length(&self) -> Option<usize> {
        if self.count == 0 {
            return None;
        }
        Some(self.messages[usize::from(self.head)].length as usize)
    }

    fn pop_into(&mut self, buffer: &mut [u8]) -> usize {
        let message = &mut self.messages[usize::from(self.head)];
        let length = message.length as usize;
        buffer[..length].copy_from_slice(&message.bytes[..length]);
        // Leave nothing of a received message behind in kernel memory.
        *message = EMPTY_MESSAGE;
        self.head = ((usize::from(self.head) + 1) % CHANNEL_QUEUE_DEPTH) as u8;
        self.count -= 1;
        length
    }

    fn valid(&self) -> bool {
        usize::from(self.head) < CHANNEL_QUEUE_DEPTH
            && usize::from(self.count) <= CHANNEL_QUEUE_DEPTH
            && self.reserved == 0
            && self
                .messages
                .iter()
                .all(|message| message.length as usize <= CHANNEL_MESSAGE_MAX)
    }
}

impl Default for ChannelPool {
    fn default() -> Self {
        Self::new()
    }
}

impl ChannelPool {
    pub const fn new() -> Self {
        Self {
            channels: [EMPTY_CHANNEL; CHANNEL_SLOTS],
            live: 0,
            reserved: 0,
        }
    }

    /// Number of channels with at least one open endpoint.
    pub fn live(&self) -> u32 {
        self.live
    }

    /// Slot and endpoint of an open endpoint id, or `CHANNEL_EBADF`.
    fn locate(&self, object: u32) -> Result<(usize, usize), i32> {
        let low = object & SLOT_MASK;
        let generation = object >> SLOT_BITS;
        if low == 0 || low as usize > CHANNEL_SLOTS * 2 || generation == 0 {
            return Err(CHANNEL_EBADF);
        }
        let slot = (low as usize - 1) / 2;
        let endpoint = (low as usize - 1) % 2;
        let channel = &self.channels[slot];
        if channel.open == 0
            || u32::from(channel.generation) != generation
            || channel.refs[endpoint] == 0
        {
            return Err(CHANNEL_EBADF);
        }
        Ok((slot, endpoint))
    }

    /// Make a new channel. Each endpoint starts with one reference, for the
    /// handle the caller is about to create for it.
    pub fn create(&mut self) -> Result<(u32, u32), i32> {
        let Some(slot) = self.channels.iter().position(|channel| channel.open == 0) else {
            return Err(CHANNEL_ENFILE);
        };
        let channel = &mut self.channels[slot];
        let mut generation = channel.generation.wrapping_add(1);
        if generation == 0 {
            generation = 1;
        }
        *channel = Channel {
            generation,
            refs: [1, 1],
            open: 1,
            ..EMPTY_CHANNEL
        };
        self.live += 1;
        Ok((encode(slot, 0, generation), encode(slot, 1, generation)))
    }

    /// Take one more reference on an open endpoint.
    pub fn retain(&mut self, object: u32) -> Result<(), i32> {
        let (slot, endpoint) = self.locate(object)?;
        let refs = &mut self.channels[slot].refs[endpoint];
        *refs = refs.checked_add(1).ok_or(CHANNEL_ENOMEM)?;
        Ok(())
    }

    /// Drop one reference. The last reference closes the endpoint; once both
    /// endpoints are closed the slot is free.
    pub fn release(&mut self, object: u32) -> Result<(), i32> {
        let (slot, endpoint) = self.locate(object)?;
        let channel = &mut self.channels[slot];
        channel.refs[endpoint] -= 1;
        if channel.refs[endpoint] != 0 {
            return Ok(());
        }
        // Nobody can receive on this endpoint any more.
        channel.inboxes[endpoint].wipe();
        if channel.refs[1 - endpoint] == 0 {
            let generation = channel.generation;
            *channel = Channel {
                generation,
                ..EMPTY_CHANNEL
            };
            self.live -= 1;
        }
        Ok(())
    }

    /// Queue `bytes` for the peer of `object`.
    pub fn send(&mut self, object: u32, bytes: &[u8]) -> Result<(), i32> {
        let (slot, endpoint) = self.locate(object)?;
        if bytes.len() > CHANNEL_MESSAGE_MAX {
            return Err(CHANNEL_EMSGSIZE);
        }
        let channel = &mut self.channels[slot];
        let peer = 1 - endpoint;
        if channel.refs[peer] == 0 {
            return Err(CHANNEL_EPIPE);
        }
        channel.inboxes[peer].push(bytes)
    }

    /// Take the oldest message waiting on `object` into `buffer` and return
    /// its length. Messages already queued can still be received after the
    /// peer closes; after that, `EPIPE`.
    pub fn receive(&mut self, object: u32, buffer: &mut [u8]) -> Result<usize, i32> {
        let (slot, endpoint) = self.locate(object)?;
        let channel = &mut self.channels[slot];
        let inbox = &mut channel.inboxes[endpoint];
        let Some(length) = inbox.front_length() else {
            return Err(if channel.refs[1 - endpoint] == 0 {
                CHANNEL_EPIPE
            } else {
                CHANNEL_EAGAIN
            });
        };
        if length > buffer.len() {
            return Err(CHANNEL_EMSGSIZE);
        }
        Ok(inbox.pop_into(buffer))
    }

    /// Check the pool's own invariants.
    pub fn validate(&self) -> bool {
        let mut open = 0u32;
        for channel in &self.channels {
            if !channel.inboxes.iter().all(Inbox::valid) {
                return false;
            }
            match channel.open {
                0 => {
                    if channel.refs != [0, 0]
                        || channel.inboxes.iter().any(|inbox| inbox.count != 0)
                    {
                        return false;
                    }
                }
                1 => {
                    if channel.generation == 0 || channel.refs == [0, 0] {
                        return false;
                    }
                    for endpoint in 0..2 {
                        if channel.refs[endpoint] == 0 && channel.inboxes[endpoint].count != 0 {
                            return false;
                        }
                    }
                    open += 1;
                }
                _ => return false,
            }
        }
        open == self.live && self.reserved == 0
    }
}

unsafe fn pool_ref<'a>(pool: *const ChannelPool) -> Option<&'a ChannelPool> {
    if pool.is_null() || !(pool as usize).is_multiple_of(align_of::<ChannelPool>()) {
        return None;
    }
    // SAFETY: The caller guarantees a readable, aligned pool object.
    Some(unsafe { &*pool })
}

unsafe fn pool_mut<'a>(pool: *mut ChannelPool) -> Option<&'a mut ChannelPool> {
    if pool.is_null() || !(pool as usize).is_multiple_of(align_of::<ChannelPool>()) {
        return None;
    }
    // SAFETY: The caller guarantees an exclusively writable, aligned pool.
    Some(unsafe { &mut *pool })
}

unsafe fn write_out(out: *mut u32, value: u32) {
    if !out.is_null() {
        // SAFETY: The caller guarantees a writable u32 for non-null outputs.
        unsafe { ptr::write_unaligned(out, value) };
    }
}

fn status(result: Result<(), i32>) -> i32 {
    match result {
        Ok(()) => CHANNEL_OK,
        Err(error) => error,
    }
}

/// Reset `pool` to empty.
///
/// # Safety
/// A non-null pointer must reference writable, aligned storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_channel_pool_init(pool: *mut ChannelPool) -> i32 {
    let Some(pool) = (unsafe { pool_mut(pool) }) else {
        return CHANNEL_EINVAL;
    };
    *pool = ChannelPool::new();
    CHANNEL_OK
}

/// Make a channel and return its two endpoint ids, each with one reference.
///
/// # Safety
/// `pool` must be exclusively writable and valid; the outputs must be
/// separate, writable u32s.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_channel_create(
    pool: *mut ChannelPool,
    first_out: *mut u32,
    second_out: *mut u32,
) -> i32 {
    if first_out.is_null() || second_out.is_null() {
        return CHANNEL_EINVAL;
    }
    unsafe {
        write_out(first_out, 0);
        write_out(second_out, 0);
    }
    let Some(pool) = (unsafe { pool_mut(pool) }) else {
        return CHANNEL_EINVAL;
    };
    match pool.create() {
        Ok((first, second)) => {
            unsafe {
                write_out(first_out, first);
                write_out(second_out, second);
            }
            CHANNEL_OK
        }
        Err(error) => error,
    }
}

/// Take one more reference on an open endpoint.
///
/// # Safety
/// `pool` must be exclusively writable and valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_channel_retain(
    pool: *mut ChannelPool,
    object: u32,
) -> i32 {
    match unsafe { pool_mut(pool) } {
        Some(pool) => status(pool.retain(object)),
        None => CHANNEL_EINVAL,
    }
}

/// Drop one reference on an endpoint.
///
/// # Safety
/// `pool` must be exclusively writable and valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_channel_release(
    pool: *mut ChannelPool,
    object: u32,
) -> i32 {
    match unsafe { pool_mut(pool) } {
        Some(pool) => status(pool.release(object)),
        None => CHANNEL_EINVAL,
    }
}

/// Queue `length` bytes from `bytes` (kernel memory) for the peer.
///
/// # Safety
/// `pool` must be exclusively writable and valid; a non-zero `length` needs
/// `bytes` to point at that many readable bytes that do not overlap `pool`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_channel_send(
    pool: *mut ChannelPool,
    object: u32,
    bytes: *const u8,
    length: usize,
) -> i32 {
    let Some(pool) = (unsafe { pool_mut(pool) }) else {
        return CHANNEL_EINVAL;
    };
    if length > CHANNEL_MESSAGE_MAX {
        // Report a closed or stale endpoint first, as `send` does.
        return match pool.locate(object) {
            Ok(_) => CHANNEL_EMSGSIZE,
            Err(error) => error,
        };
    }
    if length != 0 && bytes.is_null() {
        return CHANNEL_EINVAL;
    }
    let bytes = if length == 0 {
        &[][..]
    } else {
        // SAFETY: The caller guarantees `length` readable bytes at `bytes`.
        unsafe { core::slice::from_raw_parts(bytes, length) }
    };
    status(pool.send(object, bytes))
}

/// Receive the oldest waiting message into `buffer` (kernel memory, room for
/// `capacity` bytes) and store its length in `length_out`.
///
/// # Safety
/// `pool` must be exclusively writable and valid; a non-zero `capacity`
/// needs `buffer` to point at that many writable bytes that do not overlap
/// `pool`; `length_out` must be a writable u32.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_channel_receive(
    pool: *mut ChannelPool,
    object: u32,
    buffer: *mut u8,
    capacity: usize,
    length_out: *mut u32,
) -> i32 {
    if length_out.is_null() {
        return CHANNEL_EINVAL;
    }
    unsafe { write_out(length_out, 0) };
    let Some(pool) = (unsafe { pool_mut(pool) }) else {
        return CHANNEL_EINVAL;
    };
    if capacity != 0 && buffer.is_null() {
        return CHANNEL_EINVAL;
    }
    let buffer = if capacity == 0 {
        &mut [][..]
    } else {
        // SAFETY: The caller guarantees `capacity` writable bytes at `buffer`.
        unsafe { core::slice::from_raw_parts_mut(buffer, capacity) }
    };
    match pool.receive(object, buffer) {
        Ok(length) => {
            unsafe { write_out(length_out, length as u32) };
            CHANNEL_OK
        }
        Err(error) => error,
    }
}

/// Returns the number of live channels, or `CHANNEL_EINVAL` if the pool is
/// null, misaligned or fails its invariants.
///
/// # Safety
/// A non-null `pool` must be readable and aligned.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_channel_pool_validate(pool: *const ChannelPool) -> i32 {
    match unsafe { pool_ref(pool) } {
        Some(pool) if pool.validate() => pool.live as i32,
        _ => CHANNEL_EINVAL,
    }
}

/// The other endpoint of the channel `object` belongs to, with the same
/// generation: the endpoint whose receiver gets what `object` sends. Returns
/// 0 for a malformed id (it says nothing about whether either end is open).
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_channel_peer(object: u32) -> u32 {
    let low = object & SLOT_MASK;
    if low == 0 || low as usize > CHANNEL_SLOTS * 2 {
        return 0;
    }
    (object & !SLOT_MASK) | (((low - 1) ^ 1) + 1)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn peer_is_the_other_endpoint_of_the_same_channel() {
        let mut pool = ChannelPool::new();
        let (a, b) = pool.create().unwrap();
        assert_eq!(starstruck_rust_channel_peer(a), b);
        assert_eq!(starstruck_rust_channel_peer(b), a);
        let (c, d) = pool.create().unwrap();
        assert_eq!(starstruck_rust_channel_peer(c), d);
        assert_eq!(starstruck_rust_channel_peer(d), c);
        assert_eq!(starstruck_rust_channel_peer(0), 0);
        assert_eq!(starstruck_rust_channel_peer(0x0005_0000), 0);
        assert_eq!(
            starstruck_rust_channel_peer((CHANNEL_SLOTS as u32 * 2) + 1),
            0
        );
    }

    fn received(pool: &mut ChannelPool, object: u32) -> Result<([u8; 64], usize), i32> {
        let mut buffer = [0u8; 64];
        let length = pool.receive(object, &mut buffer)?;
        Ok((buffer, length))
    }

    #[test]
    fn messages_travel_both_ways_in_order() {
        let mut pool = ChannelPool::new();
        let (a, b) = pool.create().unwrap();
        assert_ne!(a, b);
        assert!(a != 0 && b != 0);
        pool.send(a, b"one").unwrap();
        pool.send(a, b"two").unwrap();
        pool.send(b, b"back").unwrap();
        let (bytes, length) = received(&mut pool, b).unwrap();
        assert_eq!(&bytes[..length], b"one");
        let (bytes, length) = received(&mut pool, b).unwrap();
        assert_eq!(&bytes[..length], b"two");
        let (bytes, length) = received(&mut pool, a).unwrap();
        assert_eq!(&bytes[..length], b"back");
        assert_eq!(received(&mut pool, a), Err(CHANNEL_EAGAIN));
        assert_eq!(received(&mut pool, b), Err(CHANNEL_EAGAIN));
        assert!(pool.validate());
    }

    #[test]
    fn full_inbox_pushes_back_and_wraps_around() {
        let mut pool = ChannelPool::new();
        let (a, b) = pool.create().unwrap();
        for round in 0..3u8 {
            for i in 0..CHANNEL_QUEUE_DEPTH as u8 {
                pool.send(a, &[round, i]).unwrap();
            }
            assert_eq!(pool.send(a, &[9]), Err(CHANNEL_EAGAIN));
            // The other direction has its own room.
            pool.send(b, &[7]).unwrap();
            assert_eq!(received(&mut pool, a).unwrap().1, 1);
            for i in 0..CHANNEL_QUEUE_DEPTH as u8 {
                let (bytes, length) = received(&mut pool, b).unwrap();
                assert_eq!(&bytes[..length], &[round, i]);
            }
            pool.send(a, &[round]).unwrap();
            assert_eq!(received(&mut pool, b).unwrap().1, 1);
            assert!(pool.validate());
        }
    }

    #[test]
    fn message_size_limits() {
        let mut pool = ChannelPool::new();
        let (a, b) = pool.create().unwrap();
        let big = [0xAB; CHANNEL_MESSAGE_MAX + 1];
        assert_eq!(pool.send(a, &big), Err(CHANNEL_EMSGSIZE));
        pool.send(a, &big[..CHANNEL_MESSAGE_MAX]).unwrap();
        pool.send(a, &[]).unwrap();

        // Too small a buffer leaves the message queued.
        let mut small = [0u8; 8];
        assert_eq!(pool.receive(b, &mut small), Err(CHANNEL_EMSGSIZE));
        let (bytes, length) = received(&mut pool, b).unwrap();
        assert_eq!(length, CHANNEL_MESSAGE_MAX);
        assert!(bytes.iter().all(|&byte| byte == 0xAB));
        // An empty message fits any buffer, even an empty one.
        assert_eq!(pool.receive(b, &mut []), Ok(0));
        assert_eq!(pool.receive(b, &mut []), Err(CHANNEL_EAGAIN));
    }

    #[test]
    fn received_messages_leave_no_bytes_behind() {
        let mut pool = ChannelPool::new();
        let (a, b) = pool.create().unwrap();
        pool.send(a, b"secret").unwrap();
        received(&mut pool, b).unwrap();
        let inbox = &pool.channels[0].inboxes[1];
        assert!(inbox.messages.iter().all(|m| *m == EMPTY_MESSAGE));
    }

    #[test]
    fn closing_one_end_wipes_its_inbox_and_tells_the_peer() {
        let mut pool = ChannelPool::new();
        let (a, b) = pool.create().unwrap();
        pool.send(a, b"to b").unwrap();
        pool.send(b, b"to a, never read").unwrap();
        pool.release(a).unwrap();
        assert_eq!(pool.live(), 1);
        assert!(pool.validate());
        assert!(
            pool.channels[0].inboxes[0]
                .messages
                .iter()
                .all(|m| *m == EMPTY_MESSAGE)
        );

        // The closed id is dead.
        assert_eq!(pool.send(a, b"x"), Err(CHANNEL_EBADF));
        assert_eq!(pool.retain(a), Err(CHANNEL_EBADF));
        assert_eq!(pool.release(a), Err(CHANNEL_EBADF));

        // b can still read what was sent before, then sees the close.
        assert_eq!(pool.send(b, b"x"), Err(CHANNEL_EPIPE));
        let (bytes, length) = received(&mut pool, b).unwrap();
        assert_eq!(&bytes[..length], b"to b");
        assert_eq!(received(&mut pool, b), Err(CHANNEL_EPIPE));

        pool.release(b).unwrap();
        assert_eq!(pool.live(), 0);
        assert!(pool.validate());
        assert_eq!(received(&mut pool, b), Err(CHANNEL_EBADF));
    }

    #[test]
    fn references_keep_an_endpoint_open() {
        let mut pool = ChannelPool::new();
        let (a, b) = pool.create().unwrap();
        pool.retain(a).unwrap();
        pool.release(a).unwrap();
        pool.send(a, b"still open").unwrap();
        pool.release(a).unwrap();
        assert_eq!(pool.send(a, b"x"), Err(CHANNEL_EBADF));
        assert_eq!(received(&mut pool, b).unwrap().1, 10);

        pool.channels[0].refs[1] = u16::MAX;
        assert_eq!(pool.retain(b), Err(CHANNEL_ENOMEM));
        assert_eq!(pool.channels[0].refs[1], u16::MAX);
    }

    #[test]
    fn pool_fills_up_and_stale_ids_never_reach_new_channels() {
        let mut pool = ChannelPool::new();
        let mut ends = [(0u32, 0u32); CHANNEL_SLOTS];
        for end in &mut ends {
            *end = pool.create().unwrap();
        }
        assert_eq!(pool.create(), Err(CHANNEL_ENFILE));
        assert_eq!(pool.live(), CHANNEL_SLOTS as u32);

        let (old_a, old_b) = ends[3];
        pool.release(old_a).unwrap();
        pool.release(old_b).unwrap();
        let (new_a, new_b) = pool.create().unwrap();
        // Same slot, new generation.
        assert_eq!(new_a & SLOT_MASK, old_a & SLOT_MASK);
        assert_ne!(new_a, old_a);
        assert_eq!(pool.send(old_a, b"x"), Err(CHANNEL_EBADF));
        assert_eq!(pool.retain(old_b), Err(CHANNEL_EBADF));
        pool.send(new_a, b"ok").unwrap();
        assert_eq!(received(&mut pool, new_b).unwrap().1, 2);
        assert!(pool.validate());
    }

    #[test]
    fn malformed_ids_are_rejected() {
        let mut pool = ChannelPool::new();
        let (a, _) = pool.create().unwrap();
        let generation = a >> SLOT_BITS;
        for object in [
            0,
            a & SLOT_MASK,
            generation << SLOT_BITS,
            (generation << SLOT_BITS) | (CHANNEL_SLOTS as u32 * 2 + 1),
            (generation << SLOT_BITS) | 3,
            a + (1 << SLOT_BITS),
            u32::MAX,
        ] {
            assert_eq!(pool.retain(object), Err(CHANNEL_EBADF), "id {object:#x}");
            assert_eq!(pool.send(object, b""), Err(CHANNEL_EBADF), "id {object:#x}");
        }
    }

    #[test]
    fn generation_skips_zero() {
        let mut pool = ChannelPool::new();
        pool.channels[0].generation = u16::MAX;
        let (a, b) = pool.create().unwrap();
        assert_eq!(a >> SLOT_BITS, 1);
        assert_eq!(b >> SLOT_BITS, 1);
    }

    #[test]
    fn validate_catches_damage() {
        let mut pool = ChannelPool::new();
        let (a, _) = pool.create().unwrap();
        pool.send(a, b"x").unwrap();
        assert!(pool.validate());

        let mut bad = pool;
        bad.live = 2;
        assert!(!bad.validate());
        let mut bad = pool;
        bad.channels[0].inboxes[1].count = CHANNEL_QUEUE_DEPTH as u8 + 1;
        assert!(!bad.validate());
        let mut bad = pool;
        bad.channels[0].inboxes[1].messages[0].length = CHANNEL_MESSAGE_MAX as u32 + 1;
        assert!(!bad.validate());
        let mut bad = pool;
        bad.channels[0].refs[1] = 0;
        assert!(!bad.validate());
        let mut bad = pool;
        bad.channels[1].refs[0] = 1;
        assert!(!bad.validate());
        let mut bad = pool;
        bad.channels[0].open = 2;
        assert!(!bad.validate());
    }

    #[test]
    fn ffi_round_trip_and_errors() {
        let mut pool = ChannelPool::new();
        let pool_ptr: *mut ChannelPool = &mut pool;
        let (mut a, mut b) = (7u32, 7u32);
        unsafe {
            pool_ptr.write(ChannelPool {
                live: 9,
                ..ChannelPool::new()
            });
            assert_eq!(starstruck_rust_channel_pool_init(pool_ptr), CHANNEL_OK);
            assert_eq!(starstruck_rust_channel_pool_validate(pool_ptr), 0);
            assert_eq!(
                starstruck_rust_channel_create(pool_ptr, &mut a, &mut b),
                CHANNEL_OK
            );
            assert_eq!(starstruck_rust_channel_pool_validate(pool_ptr), 1);
            assert_eq!(
                starstruck_rust_channel_send(pool_ptr, a, b"hi".as_ptr(), 2),
                CHANNEL_OK
            );
            assert_eq!(
                starstruck_rust_channel_send(pool_ptr, a, ptr::null(), 0),
                CHANNEL_OK
            );
            assert_eq!(
                starstruck_rust_channel_send(pool_ptr, a, ptr::null(), 1),
                CHANNEL_EINVAL
            );
            assert_eq!(
                starstruck_rust_channel_send(pool_ptr, a, b"hi".as_ptr(), 65),
                CHANNEL_EMSGSIZE
            );
            assert_eq!(
                starstruck_rust_channel_send(pool_ptr, 0, b"hi".as_ptr(), 65),
                CHANNEL_EBADF
            );

            let mut buffer = [0u8; 4];
            let mut length = 99u32;
            assert_eq!(
                starstruck_rust_channel_receive(pool_ptr, b, buffer.as_mut_ptr(), 1, &mut length),
                CHANNEL_EMSGSIZE
            );
            assert_eq!(length, 0);
            assert_eq!(
                starstruck_rust_channel_receive(pool_ptr, b, buffer.as_mut_ptr(), 4, &mut length),
                CHANNEL_OK
            );
            assert_eq!((&buffer[..2], length), (&b"hi"[..], 2));
            assert_eq!(
                starstruck_rust_channel_receive(pool_ptr, b, ptr::null_mut(), 0, &mut length),
                CHANNEL_OK
            );
            assert_eq!(length, 0);
            assert_eq!(
                starstruck_rust_channel_receive(pool_ptr, b, ptr::null_mut(), 0, &mut length),
                CHANNEL_EAGAIN
            );
            assert_eq!(
                starstruck_rust_channel_receive(pool_ptr, b, ptr::null_mut(), 4, &mut length),
                CHANNEL_EINVAL
            );
            assert_eq!(
                starstruck_rust_channel_receive(
                    pool_ptr,
                    b,
                    buffer.as_mut_ptr(),
                    4,
                    ptr::null_mut()
                ),
                CHANNEL_EINVAL
            );

            assert_eq!(starstruck_rust_channel_retain(pool_ptr, a), CHANNEL_OK);
            assert_eq!(starstruck_rust_channel_release(pool_ptr, a), CHANNEL_OK);
            assert_eq!(starstruck_rust_channel_release(pool_ptr, a), CHANNEL_OK);
            assert_eq!(starstruck_rust_channel_release(pool_ptr, b), CHANNEL_OK);
            assert_eq!(starstruck_rust_channel_pool_validate(pool_ptr), 0);
            assert_eq!(starstruck_rust_channel_release(pool_ptr, b), CHANNEL_EBADF);

            assert_eq!(
                starstruck_rust_channel_create(ptr::null_mut(), &mut a, &mut b),
                CHANNEL_EINVAL
            );
            assert_eq!(
                starstruck_rust_channel_create(pool_ptr, ptr::null_mut(), &mut b),
                CHANNEL_EINVAL
            );
            assert_eq!(
                starstruck_rust_channel_retain(ptr::null_mut(), a),
                CHANNEL_EINVAL
            );
            assert_eq!(
                starstruck_rust_channel_pool_validate(ptr::null()),
                CHANNEL_EINVAL
            );
            let misaligned = (pool_ptr as *mut u8).wrapping_add(1) as *mut ChannelPool;
            assert_eq!(
                starstruck_rust_channel_pool_validate(misaligned),
                CHANNEL_EINVAL
            );
        }
    }
}
