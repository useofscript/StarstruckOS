//! Pointer event queue and on-screen pointer position.
//!
//! This replaces `kernel/x86_64/pointer.c`. The C header
//! `kernel/x86_64/pointer.h` stays the ABI: the structures below mirror its
//! layout exactly, and the five `starstruck_pointer_*` functions are exported
//! under the same names, so `kernel.c`, `event_loop.c` and
//! `desktop_manager.c` use them unchanged.
//!
//! Concurrency model (single CPU, unchanged from the C version):
//! - The IRQ12 handler is the only producer. `push` writes the slot at `head`
//!   and then publishes the new `head`; it only reads `tail`.
//! - The foreground event loop is the only consumer. `pop` reads the slot at
//!   `tail` after seeing `head`, then publishes the new `tail`.
//! - `head`, `tail` and `dropped_events` are `volatile` in C, so they are read
//!   and written with volatile accesses here, with a compiler fence where the
//!   C code has its memory clobber. `kernel.c` also reads `head` and `tail`
//!   directly to ask whether events wait.

use core::ffi::c_int;
use core::mem::{offset_of, size_of};
use core::ptr::{addr_of, addr_of_mut};
use core::sync::atomic::{Ordering, compiler_fence};

use super::ps2_mouse::MouseEvent;

/// Ring capacity. One slot stays empty, so at most 63 events wait.
pub const QUEUE_CAPACITY: usize = 64;
const CAPACITY_U16: u16 = QUEUE_CAPACITY as u16;

/// Mirrors `struct starstruck_pointer_queue`.
#[repr(C)]
pub struct PointerQueue {
    pub head: u16,
    pub tail: u16,
    pub dropped_events: u32,
    pub events: [MouseEvent; QUEUE_CAPACITY],
}

/// Mirrors `struct starstruck_pointer_state`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PointerState {
    pub x: i32,
    pub y: i32,
    pub width: u32,
    pub height: u32,
    pub buttons: u8,
    pub events_applied: u64,
}

const _: () = {
    assert!(offset_of!(PointerQueue, tail) == 2);
    assert!(offset_of!(PointerQueue, dropped_events) == 4);
    assert!(offset_of!(PointerQueue, events) == 8);
    assert!(size_of::<PointerQueue>() == 8 + 6 * QUEUE_CAPACITY);
    assert!(offset_of!(PointerState, width) == 8);
    assert!(offset_of!(PointerState, buttons) == 16);
    assert!(offset_of!(PointerState, events_applied) == 24);
    assert!(size_of::<PointerState>() == 32);
};

/// Largest width or height accepted, so positions always fit in an `i32`.
const MAX_EXTENT: u32 = 0x7FFF_FFFF;

/// # Safety
/// `queue` must be valid for writes.
unsafe fn queue_init_raw(queue: *mut PointerQueue) {
    // SAFETY: valid per the caller contract. Event slots are left as they
    // are, as in C; nothing reads a slot before it is written.
    unsafe {
        addr_of_mut!((*queue).head).write_volatile(0);
        addr_of_mut!((*queue).tail).write_volatile(0);
        addr_of_mut!((*queue).dropped_events).write_volatile(0);
    }
}

/// Producer side. Returns false when the queue is full (counted as dropped).
///
/// # Safety
/// `queue` must be valid; only the producer may call this.
unsafe fn push_raw(queue: *mut PointerQueue, event: MouseEvent) -> bool {
    // SAFETY: valid per the caller contract; the producer owns `head` and
    // the slot at `head`, and only reads `tail`.
    unsafe {
        let head = addr_of!((*queue).head).read_volatile();
        let next = head.wrapping_add(1) % CAPACITY_U16;
        if next == addr_of!((*queue).tail).read_volatile() {
            let dropped = addr_of_mut!((*queue).dropped_events);
            dropped.write_volatile(dropped.read_volatile().wrapping_add(1));
            return false;
        }
        addr_of_mut!((*queue).events)
            .cast::<MouseEvent>()
            .add(usize::from(head) % QUEUE_CAPACITY)
            .write_volatile(event);
        // Publish the slot before the head that announces it.
        compiler_fence(Ordering::SeqCst);
        addr_of_mut!((*queue).head).write_volatile(next);
        true
    }
}

/// Consumer side. Returns the oldest event, or `None` when empty.
///
/// # Safety
/// `queue` must be valid; only the consumer may call this.
unsafe fn pop_raw(queue: *mut PointerQueue) -> Option<MouseEvent> {
    // SAFETY: valid per the caller contract; the consumer owns `tail` and
    // only reads `head` and the published slot.
    unsafe {
        let tail = addr_of!((*queue).tail).read_volatile();
        if tail == addr_of!((*queue).head).read_volatile() {
            return None;
        }
        // Read the slot only after seeing the head that published it.
        compiler_fence(Ordering::SeqCst);
        let event = addr_of!((*queue).events)
            .cast::<MouseEvent>()
            .add(usize::from(tail) % QUEUE_CAPACITY)
            .read_volatile();
        addr_of_mut!((*queue).tail).write_volatile(tail.wrapping_add(1) % CAPACITY_U16);
        Some(event)
    }
}

impl PointerQueue {
    pub const fn new() -> Self {
        Self {
            head: 0,
            tail: 0,
            dropped_events: 0,
            events: [MouseEvent {
                delta_x: 0,
                delta_y: 0,
                buttons: 0,
                changed_buttons: 0,
            }; QUEUE_CAPACITY],
        }
    }

    pub fn reset(&mut self) {
        // SAFETY: `self` is a valid, exclusively borrowed queue.
        unsafe { queue_init_raw(self) }
    }

    pub fn push(&mut self, event: MouseEvent) -> bool {
        // SAFETY: exclusive borrow makes this the only producer and consumer.
        unsafe { push_raw(self, event) }
    }

    pub fn pop(&mut self) -> Option<MouseEvent> {
        // SAFETY: exclusive borrow makes this the only producer and consumer.
        unsafe { pop_raw(self) }
    }

    pub fn is_empty(&self) -> bool {
        self.head == self.tail
    }
}

impl Default for PointerQueue {
    fn default() -> Self {
        Self::new()
    }
}

impl PointerState {
    /// Centers the pointer on a `width` by `height` screen. Returns `None`
    /// for a zero extent or one that does not fit in an `i32`.
    pub fn new(width: u32, height: u32) -> Option<Self> {
        if width == 0 || height == 0 || width > MAX_EXTENT || height > MAX_EXTENT {
            return None;
        }
        Some(Self {
            x: (width / 2) as i32,
            y: (height / 2) as i32,
            width,
            height,
            buttons: 0,
            events_applied: 0,
        })
    }

    /// Moves the pointer by the event and clamps it to the screen. Returns
    /// false, changing nothing, when the state has no screen size.
    pub fn apply(&mut self, event: &MouseEvent) -> bool {
        if self.width == 0 || self.height == 0 {
            return false;
        }
        // The same 64-bit arithmetic and final truncation as the C code.
        let clamp = |position: i32, delta: i16, extent: u32| -> i32 {
            let next = i64::from(position) + i64::from(delta);
            let last = i64::from(extent) - 1;
            next.clamp(0, last) as i32
        };
        self.x = clamp(self.x, event.delta_x, self.width);
        self.y = clamp(self.y, event.delta_y, self.height);
        self.buttons = event.buttons;
        self.events_applied = self.events_applied.wrapping_add(1);
        true
    }
}

/// C ABI: empties the queue. A null pointer is ignored.
///
/// # Safety
/// `queue` must be null or valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_pointer_queue_init(queue: *mut PointerQueue) {
    if queue.is_null() {
        return;
    }
    // SAFETY: non-null and valid per the caller contract.
    unsafe { queue_init_raw(queue) }
}

/// C ABI: returns 1 when queued, 0 when full (counted as dropped) or null.
///
/// Safe to call from the IRQ12 handler.
///
/// # Safety
/// `queue` must be null or valid; `event` must be null or readable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_pointer_queue_push(
    queue: *mut PointerQueue,
    event: *const MouseEvent,
) -> c_int {
    if queue.is_null() || event.is_null() {
        return 0;
    }
    // SAFETY: both pointers are non-null and valid per the caller contract.
    c_int::from(unsafe { push_raw(queue, event.read()) })
}

/// C ABI: returns 1 and writes the oldest event, or 0 when empty or null.
///
/// # Safety
/// `queue` must be null or valid; `event_out` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_pointer_queue_pop(
    queue: *mut PointerQueue,
    event_out: *mut MouseEvent,
) -> c_int {
    if queue.is_null() || event_out.is_null() {
        return 0;
    }
    // SAFETY: both pointers are non-null and valid per the caller contract.
    match unsafe { pop_raw(queue) } {
        Some(event) => {
            unsafe { event_out.write(event) };
            1
        }
        None => 0,
    }
}

/// C ABI: centers the pointer; returns 0 for null or a bad screen size,
/// leaving the state untouched.
///
/// # Safety
/// `state` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_pointer_state_init(
    state: *mut PointerState,
    width: u32,
    height: u32,
) -> c_int {
    if state.is_null() {
        return 0;
    }
    match PointerState::new(width, height) {
        Some(value) => {
            // SAFETY: non-null and writable per the caller contract.
            unsafe { state.write(value) };
            1
        }
        None => 0,
    }
}

/// C ABI: applies one event; returns 0 for null or an uninitialized state.
///
/// # Safety
/// `state` must be null or valid; `event` must be null or readable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_pointer_state_apply(
    state: *mut PointerState,
    event: *const MouseEvent,
) -> c_int {
    if state.is_null() || event.is_null() {
        return 0;
    }
    // SAFETY: both pointers are non-null and valid per the caller contract.
    c_int::from(unsafe { (*state).apply(&event.read()) })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn event(dx: i16, dy: i16, buttons: u8) -> MouseEvent {
        MouseEvent {
            delta_x: dx,
            delta_y: dy,
            buttons,
            changed_buttons: 0,
        }
    }

    #[test]
    fn queue_order_capacity_and_wrap() {
        let mut queue = PointerQueue::new();
        assert!(queue.push(event(3, -2, 1)));
        assert_eq!(queue.pop(), Some(event(3, -2, 1)));
        assert_eq!(queue.pop(), None);

        for i in 0..QUEUE_CAPACITY - 1 {
            assert!(queue.push(event(i as i16, 0, 0)));
        }
        assert!(!queue.push(event(99, 0, 0)));
        assert_eq!(queue.dropped_events, 1);

        for round in 0..500i16 {
            let got = queue.pop().unwrap();
            assert!(queue.push(event(round, 1, 0)));
            assert!(got.delta_y == 0 || got.delta_y == 1);
        }
        let mut count = 0;
        while queue.pop().is_some() {
            count += 1;
        }
        assert_eq!(count, QUEUE_CAPACITY - 1);
        assert!(queue.is_empty());
    }

    #[test]
    fn queue_keeps_fifo_order_across_wrap() {
        let mut queue = PointerQueue::new();
        let mut next_in = 0i16;
        let mut next_out = 0i16;
        for step in 0..2000 {
            if step % 3 != 2 {
                if queue.push(event(next_in, 0, 0)) {
                    next_in += 1;
                }
            } else if let Some(got) = queue.pop() {
                assert_eq!(got.delta_x, next_out);
                next_out += 1;
            }
        }
    }

    #[test]
    fn state_centers_and_clamps() {
        let mut state = PointerState::new(800, 600).unwrap();
        assert_eq!((state.x, state.y), (400, 300));
        assert!(state.apply(&event(20, -15, 1)));
        assert_eq!((state.x, state.y, state.buttons), (420, 285, 1));
        assert!(state.apply(&event(i16::MAX, i16::MAX, 2)));
        assert_eq!((state.x, state.y), (799, 599));
        assert!(state.apply(&event(i16::MIN, i16::MIN, 0)));
        assert_eq!((state.x, state.y, state.buttons), (0, 0, 0));
        assert_eq!(state.events_applied, 3);
    }

    #[test]
    fn state_rejects_bad_sizes() {
        assert!(PointerState::new(0, 10).is_none());
        assert!(PointerState::new(10, 0).is_none());
        assert!(PointerState::new(0x8000_0000, 10).is_none());
        assert!(PointerState::new(10, 0x8000_0000).is_none());
        assert!(PointerState::new(MAX_EXTENT, MAX_EXTENT).is_some());
        let mut blank = PointerState::default();
        assert!(!blank.apply(&event(1, 1, 0)));
        assert_eq!(blank.events_applied, 0);
    }

    #[test]
    fn c_abi_rejects_null() {
        let mut queue = PointerQueue::new();
        let mut state = PointerState::default();
        let mut out = MouseEvent::default();
        let input = event(1, 1, 0);
        let null_queue = core::ptr::null_mut::<PointerQueue>();
        let null_state = core::ptr::null_mut::<PointerState>();
        unsafe {
            starstruck_pointer_queue_init(null_queue);
            assert_eq!(starstruck_pointer_queue_push(null_queue, &input), 0);
            assert_eq!(
                starstruck_pointer_queue_push(&mut queue, core::ptr::null()),
                0
            );
            assert_eq!(starstruck_pointer_queue_pop(null_queue, &mut out), 0);
            assert_eq!(
                starstruck_pointer_queue_pop(&mut queue, core::ptr::null_mut()),
                0
            );
            assert_eq!(starstruck_pointer_state_init(null_state, 10, 10), 0);
            assert_eq!(starstruck_pointer_state_init(&mut state, 0, 10), 0);
            assert_eq!(
                state,
                PointerState::default(),
                "failed init leaves state alone"
            );
            assert_eq!(starstruck_pointer_state_apply(null_state, &input), 0);
            assert_eq!(
                starstruck_pointer_state_apply(&mut state, core::ptr::null()),
                0
            );
        }
    }
}
