//! Bounded virtio split-virtqueue bookkeeping.
//!
//! [`SplitQueue`] owns the three split-ring structures (descriptor table,
//! available ring and used ring) for a queue of `N` entries, where `N` is a
//! power of two no larger than [`MAX_QUEUE_SIZE`]. It tracks free descriptors,
//! builds descriptor chains, publishes them to the device and validates every
//! completion the device reports before trusting it.
//!
//! The queue stores buffer addresses but never dereferences them, and it does
//! not program the device. Fields the device reads or writes concurrently
//! (the ring indices and ring entries) are accessed with volatile operations
//! so the compiler cannot cache or elide them, and fences order them against
//! the descriptor table. Giving the rings' physical addresses to the device
//! and allocating DMA-safe buffers are separate, later steps.

use core::ptr;
use core::sync::atomic::{Ordering, fence};

/// Largest queue size this driver will configure. Keeps ring memory bounded.
pub const MAX_QUEUE_SIZE: usize = 256;

/// Largest number of buffers allowed in a single request chain.
pub const MAX_CHAIN_LEN: usize = 16;

const DESC_F_NEXT: u16 = 1;
const DESC_F_WRITE: u16 = 2;

/// One entry of the descriptor table (virtio spec `struct virtq_desc`).
#[repr(C, align(16))]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct Descriptor {
    pub addr: u64,
    pub len: u32,
    pub flags: u16,
    pub next: u16,
}

/// Driver-to-device ring (`struct virtq_avail`).
#[repr(C, align(2))]
#[derive(Debug)]
pub struct AvailRing<const N: usize> {
    pub flags: u16,
    pub idx: u16,
    pub ring: [u16; N],
    pub used_event: u16,
}

/// One used-ring element (`struct virtq_used_elem`).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct UsedElem {
    pub id: u32,
    pub len: u32,
}

/// Device-to-driver ring (`struct virtq_used`).
#[repr(C, align(4))]
#[derive(Debug)]
pub struct UsedRing<const N: usize> {
    pub flags: u16,
    pub idx: u16,
    pub ring: [UsedElem; N],
    pub avail_event: u16,
}

/// One buffer of a request, as seen by the device.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Buffer {
    /// Physical (bus) address of the buffer.
    pub addr: u64,
    pub len: u32,
    /// The device writes into this buffer (as opposed to reading from it).
    pub device_writable: bool,
}

/// A completed request returned by the device.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Completion {
    /// Head descriptor index of the finished chain, as returned by `submit`.
    pub head: u16,
    /// Bytes the device reports writing into the chain's writable buffers.
    pub written: u32,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum QueueError {
    /// The chain was empty or longer than [`MAX_CHAIN_LEN`].
    InvalidChainLength,
    /// A buffer had zero length.
    EmptyBuffer,
    /// A buffer's address range wraps around the address space.
    BufferOverflow,
    /// A device-readable buffer followed a device-writable one.
    ReadableAfterWritable,
    /// Not enough free descriptors for the chain.
    QueueFull,
    /// The device reported more completions than requests in flight.
    UsedIndexAhead,
    /// The device reported a completion for an index not in flight.
    InvalidUsedId,
    /// The device reported writing more bytes than the chain can hold.
    InvalidUsedLength,
}

/// Bookkeeping for one in-flight chain.
#[derive(Clone, Copy, Debug, Default)]
struct InFlight {
    active: bool,
    len: u16,
    writable_bytes: u64,
}

/// A split virtqueue of `N` entries with driver-side state.
pub struct SplitQueue<const N: usize> {
    desc: [Descriptor; N],
    avail: AvailRing<N>,
    used: UsedRing<N>,
    free_head: u16,
    num_free: u16,
    last_used_idx: u16,
    in_flight: [InFlight; N],
}

impl<const N: usize> SplitQueue<N> {
    const VALID_SIZE: () = assert!(
        N > 0 && N <= MAX_QUEUE_SIZE && N.is_power_of_two(),
        "queue size must be a power of two in 1..=MAX_QUEUE_SIZE"
    );

    /// Create an empty queue with every descriptor on the free list.
    pub fn new() -> Self {
        let () = Self::VALID_SIZE;
        let mut desc = [Descriptor::default(); N];
        let mut i = 0;
        while i < N {
            // Free list links each descriptor to the next; N <= 256 fits u16.
            desc[i].next = ((i + 1) % N) as u16;
            i += 1;
        }
        Self {
            desc,
            avail: AvailRing {
                flags: 0,
                idx: 0,
                ring: [0; N],
                used_event: 0,
            },
            used: UsedRing {
                flags: 0,
                idx: 0,
                ring: [UsedElem::default(); N],
                avail_event: 0,
            },
            free_head: 0,
            num_free: N as u16,
            last_used_idx: 0,
            in_flight: [InFlight::default(); N],
        }
    }

    pub const fn size(&self) -> u16 {
        N as u16
    }

    pub const fn free_descriptors(&self) -> u16 {
        self.num_free
    }

    /// Byte offsets of the descriptor table, available ring and used ring
    /// from the start of this structure, for computing their bus addresses
    /// when the queue lives in DMA memory.
    pub fn ring_offsets(&self) -> (usize, usize, usize) {
        let base = self as *const Self as usize;
        (
            &self.desc as *const _ as usize - base,
            &self.avail as *const _ as usize - base,
            &self.used as *const _ as usize - base,
        )
    }

    /// Descriptor table, for handing its address to the device.
    pub fn descriptors(&self) -> &[Descriptor; N] {
        &self.desc
    }

    /// Available ring, for handing its address to the device.
    pub fn avail_ring(&self) -> &AvailRing<N> {
        &self.avail
    }

    /// Used ring. Mutable because the device writes it.
    pub fn used_ring_mut(&mut self) -> &mut UsedRing<N> {
        &mut self.used
    }

    /// Validate a chain, place it in free descriptors and publish it.
    ///
    /// Device-readable buffers must come before device-writable ones, as the
    /// virtio spec requires. On success returns the head descriptor index,
    /// which identifies the request when it completes. The caller must then
    /// notify the device.
    pub fn submit(&mut self, buffers: &[Buffer]) -> Result<u16, QueueError> {
        if buffers.is_empty() || buffers.len() > MAX_CHAIN_LEN {
            return Err(QueueError::InvalidChainLength);
        }
        let mut seen_writable = false;
        let mut writable_bytes: u64 = 0;
        for buffer in buffers {
            if buffer.len == 0 {
                return Err(QueueError::EmptyBuffer);
            }
            if buffer.addr.checked_add(u64::from(buffer.len) - 1).is_none() {
                return Err(QueueError::BufferOverflow);
            }
            if buffer.device_writable {
                seen_writable = true;
                writable_bytes += u64::from(buffer.len);
            } else if seen_writable {
                return Err(QueueError::ReadableAfterWritable);
            }
        }
        if usize::from(self.num_free) < buffers.len() {
            return Err(QueueError::QueueFull);
        }

        let head = self.free_head;
        let mut index = head;
        for (position, buffer) in buffers.iter().enumerate() {
            let slot = &mut self.desc[usize::from(index)];
            let next_free = slot.next;
            let last = position + 1 == buffers.len();
            slot.addr = buffer.addr;
            slot.len = buffer.len;
            slot.flags = if buffer.device_writable {
                DESC_F_WRITE
            } else {
                0
            } | if last { 0 } else { DESC_F_NEXT };
            if last {
                self.free_head = next_free;
            } else {
                slot.next = next_free;
                index = next_free;
            }
        }
        self.num_free -= buffers.len() as u16;
        self.in_flight[usize::from(head)] = InFlight {
            active: true,
            len: buffers.len() as u16,
            writable_bytes,
        };

        let avail_idx = self.avail.idx;
        let slot = usize::from(avail_idx) % N;
        // SAFETY: both pointers come from live fields of `self`.
        unsafe { ptr::write_volatile(&mut self.avail.ring[slot], head) };
        // The descriptors and ring entry must be visible before the index.
        fence(Ordering::Release);
        // SAFETY: as above.
        unsafe { ptr::write_volatile(&mut self.avail.idx, avail_idx.wrapping_add(1)) };
        Ok(head)
    }

    /// Take one completion from the used ring, if the device has posted one.
    ///
    /// Everything the device wrote is checked before use: the used index may
    /// not run ahead of the requests in flight, the id must name an in-flight
    /// chain head, and the length may not exceed that chain's writable space.
    /// On an error the queue state is left unchanged; the caller should treat
    /// the device as broken and reset it.
    pub fn pop_used(&mut self) -> Result<Option<Completion>, QueueError> {
        // SAFETY: the pointer comes from a live field of `self`; the device
        // may update it at any time, so it must be re-read on every call.
        let device_idx = unsafe { ptr::read_volatile(&self.used.idx) };
        // Read the ring entry only after observing the index that covers it.
        fence(Ordering::Acquire);
        if device_idx == self.last_used_idx {
            return Ok(None);
        }
        let outstanding = self.avail.idx.wrapping_sub(self.last_used_idx);
        if device_idx.wrapping_sub(self.last_used_idx) > outstanding {
            return Err(QueueError::UsedIndexAhead);
        }

        // SAFETY: as above, for the ring entry covered by `device_idx`.
        let elem =
            unsafe { ptr::read_volatile(&self.used.ring[usize::from(self.last_used_idx) % N]) };
        let head = usize::try_from(elem.id)
            .ok()
            .filter(|&id| id < N && self.in_flight[id].active)
            .ok_or(QueueError::InvalidUsedId)?;
        let flight = self.in_flight[head];
        if u64::from(elem.len) > flight.writable_bytes {
            return Err(QueueError::InvalidUsedLength);
        }

        // Return the chain to the free list.
        let mut tail = head;
        for _ in 1..flight.len {
            tail = usize::from(self.desc[tail].next);
        }
        self.desc[tail].next = self.free_head;
        self.free_head = head as u16;
        self.num_free += flight.len;
        self.in_flight[head] = InFlight::default();
        self.last_used_idx = self.last_used_idx.wrapping_add(1);

        Ok(Some(Completion {
            head: head as u16,
            written: elem.len,
        }))
    }
}

impl<const N: usize> Default for SplitQueue<N> {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn read(addr: u64, len: u32) -> Buffer {
        Buffer {
            addr,
            len,
            device_writable: false,
        }
    }

    fn write(addr: u64, len: u32) -> Buffer {
        Buffer {
            addr,
            len,
            device_writable: true,
        }
    }

    /// Act as the device: take the next published chain and complete it.
    fn device_complete<const N: usize>(q: &mut SplitQueue<N>, consumed: &mut u16, written: u32) {
        let head = q.avail_ring().ring[usize::from(*consumed) % N];
        *consumed = consumed.wrapping_add(1);
        let used = q.used_ring_mut();
        used.ring[usize::from(used.idx) % N] = UsedElem {
            id: u32::from(head),
            len: written,
        };
        used.idx = used.idx.wrapping_add(1);
    }

    #[test]
    fn layouts_match_the_spec() {
        assert_eq!(core::mem::size_of::<Descriptor>(), 16);
        assert_eq!(core::mem::size_of::<UsedElem>(), 8);
        assert_eq!(core::mem::size_of::<AvailRing<8>>(), 6 + 2 * 8);
        // 4-byte header, 8 elements, avail_event, padded to 4-byte alignment.
        assert_eq!(core::mem::size_of::<UsedRing<8>>(), 4 + 8 * 8 + 4);
    }

    #[test]
    fn builds_a_block_request_shaped_chain() {
        let mut q = SplitQueue::<8>::new();
        let head = q
            .submit(&[read(0x1000, 16), write(0x2000, 512), write(0x3000, 1)])
            .unwrap();
        assert_eq!(head, 0);
        assert_eq!(q.free_descriptors(), 5);
        assert_eq!(q.avail_ring().idx, 1);
        assert_eq!(q.avail_ring().ring[0], 0);

        let d = q.descriptors();
        assert_eq!(
            d[0],
            Descriptor {
                addr: 0x1000,
                len: 16,
                flags: DESC_F_NEXT,
                next: 1
            }
        );
        assert_eq!(d[1].flags, DESC_F_NEXT | DESC_F_WRITE);
        assert_eq!(d[1].next, 2);
        assert_eq!(d[2].flags, DESC_F_WRITE);
    }

    #[test]
    fn completes_and_recycles_descriptors() {
        let mut q = SplitQueue::<4>::new();
        let mut consumed = 0;
        for round in 0..20u32 {
            let head = q.submit(&[read(0x1000, 16), write(0x2000, 513)]).unwrap();
            assert_eq!(q.pop_used(), Ok(None));
            device_complete(&mut q, &mut consumed, 513);
            assert_eq!(
                q.pop_used(),
                Ok(Some(Completion { head, written: 513 })),
                "round {round}"
            );
            assert_eq!(q.free_descriptors(), 4);
        }
    }

    #[test]
    fn handles_out_of_order_completion() {
        let mut q = SplitQueue::<8>::new();
        let a = q.submit(&[read(0x1000, 16), write(0x2000, 8)]).unwrap();
        let b = q.submit(&[read(0x3000, 16), write(0x4000, 8)]).unwrap();
        // Device finishes b (avail slot 1) before a (avail slot 0).
        device_complete(&mut q, &mut 1, 8);
        device_complete(&mut q, &mut 0, 4);
        assert_eq!(q.pop_used().unwrap().unwrap().head, b);
        assert_eq!(
            q.pop_used().unwrap().unwrap(),
            Completion {
                head: a,
                written: 4
            }
        );
        assert_eq!(q.free_descriptors(), 8);
        // Recycled descriptors are reusable for a full-size chain.
        assert!(q.submit(&[write(0x5000, 1); 8]).is_ok());
    }

    #[test]
    fn refuses_when_descriptors_run_out() {
        let mut q = SplitQueue::<4>::new();
        q.submit(&[read(0x1000, 1), read(0x1001, 1), write(0x1002, 1)])
            .unwrap();
        assert_eq!(
            q.submit(&[read(0x2000, 1), write(0x2001, 1)]),
            Err(QueueError::QueueFull)
        );
        assert_eq!(q.free_descriptors(), 1);
        assert_eq!(q.avail_ring().idx, 1, "failed submit publishes nothing");
    }

    #[test]
    fn validates_chains_before_touching_the_ring() {
        let mut q = SplitQueue::<32>::new();
        assert_eq!(q.submit(&[]), Err(QueueError::InvalidChainLength));
        assert_eq!(
            q.submit(&[read(0, 1); MAX_CHAIN_LEN + 1]),
            Err(QueueError::InvalidChainLength)
        );
        assert_eq!(q.submit(&[read(0x1000, 0)]), Err(QueueError::EmptyBuffer));
        assert_eq!(
            q.submit(&[write(u64::MAX, 2)]),
            Err(QueueError::BufferOverflow)
        );
        assert_eq!(
            q.submit(&[write(0x1000, 1), read(0x2000, 1)]),
            Err(QueueError::ReadableAfterWritable)
        );
        assert_eq!(q.free_descriptors(), 32);
        assert_eq!(q.avail_ring().idx, 0);
        assert!(
            q.submit(&[write(u64::MAX, 1)]).is_ok(),
            "last byte is addressable"
        );
    }

    #[test]
    fn rejects_used_index_running_ahead() {
        let mut q = SplitQueue::<4>::new();
        q.submit(&[write(0x1000, 4)]).unwrap();
        q.used_ring_mut().idx = 2;
        assert_eq!(q.pop_used(), Err(QueueError::UsedIndexAhead));
    }

    #[test]
    fn rejects_unknown_or_repeated_ids() {
        let mut q = SplitQueue::<4>::new();
        let a = q.submit(&[read(0x1000, 4), write(0x2000, 4)]).unwrap();
        let _b = q.submit(&[write(0x3000, 4)]).unwrap();
        let used = q.used_ring_mut();
        used.ring[0] = UsedElem { id: 1, len: 0 }; // inside chain a, not a head
        used.idx = 1;
        assert_eq!(q.pop_used(), Err(QueueError::InvalidUsedId));
        q.used_ring_mut().ring[0] = UsedElem { id: 99, len: 0 };
        assert_eq!(q.pop_used(), Err(QueueError::InvalidUsedId));

        q.used_ring_mut().ring[0] = UsedElem {
            id: u32::from(a),
            len: 4,
        };
        assert!(q.pop_used().unwrap().is_some());
        // The device reporting chain a a second time is refused.
        let used = q.used_ring_mut();
        used.ring[1] = UsedElem {
            id: u32::from(a),
            len: 0,
        };
        used.idx = 2;
        assert_eq!(q.pop_used(), Err(QueueError::InvalidUsedId));
    }

    #[test]
    fn rejects_overlong_used_length() {
        let mut q = SplitQueue::<4>::new();
        let head = q.submit(&[read(0x1000, 16), write(0x2000, 8)]).unwrap();
        let used = q.used_ring_mut();
        used.ring[0] = UsedElem {
            id: u32::from(head),
            len: 9,
        };
        used.idx = 1;
        assert_eq!(q.pop_used(), Err(QueueError::InvalidUsedLength));
        assert_eq!(q.free_descriptors(), 2, "state unchanged on error");
    }

    #[test]
    fn indices_wrap_around_u16() {
        let mut q = SplitQueue::<2>::new();
        let mut consumed = 0;
        for _ in 0..(u32::from(u16::MAX) + 10) {
            let head = q.submit(&[write(0x1000, 1)]).unwrap();
            device_complete(&mut q, &mut consumed, 1);
            assert_eq!(q.pop_used().unwrap().unwrap().head, head);
        }
        assert_eq!(q.free_descriptors(), 2);
    }
}
