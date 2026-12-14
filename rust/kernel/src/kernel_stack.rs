//! Guarded virtual kernel-stack reservation.
//!
//! The allocator remains a fixed-capacity C primitive. Rust validates the
//! reservation geometry and owns the stack reservation lifecycle.

use core::ffi::c_void;
use core::mem::{align_of, offset_of, size_of};
use core::ptr;

use crate::task_runtime::KernelStack;

const PAGE_SIZE: u64 = 4096;
const MIN_STACK_PAGES: u64 = 4;
const MAX_STACK_PAGES: u64 = 64;
const GUARD_PAGES: u64 = 2;
const LOWER_LIMIT: u64 = 0x0000_8000_0000_0000;
const MAX_FREE_RANGES: usize = 128;
const MAX_ALLOCATIONS: usize = 256;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
struct VirtualRange {
    virtual_base: u64,
    page_count: u64,
}

#[repr(C)]
pub(crate) struct VirtualRangeAllocator {
    free_ranges: [VirtualRange; MAX_FREE_RANGES],
    allocated_ranges: [VirtualRange; MAX_ALLOCATIONS],
    free_range_count: usize,
    allocated_range_count: usize,
    managed_base: u64,
    managed_pages: u64,
    free_pages: u64,
    allocated_pages: u64,
}

const _: () = assert!(size_of::<KernelStack>() == 32);
const _: () = assert!(size_of::<VirtualRange>() == 16);
const _: () = assert!(size_of::<VirtualRangeAllocator>() == 6192);
const _: () = assert!(offset_of!(VirtualRangeAllocator, allocated_ranges) == 2048);
const _: () = assert!(offset_of!(VirtualRangeAllocator, free_range_count) == 6144);
const _: () = assert!(offset_of!(VirtualRangeAllocator, allocated_range_count) == 6152);
const _: () = assert!(offset_of!(VirtualRangeAllocator, managed_base) == 6160);
const _: () = assert!(offset_of!(VirtualRangeAllocator, allocated_pages) == 6184);

unsafe extern "C" {
    fn starstruck_vrange_validate(allocator: *const VirtualRangeAllocator) -> i32;
    fn starstruck_vrange_alloc(
        allocator: *mut VirtualRangeAllocator,
        page_count: u64,
        virtual_base_out: *mut u64,
    ) -> i32;
    fn starstruck_vrange_free(
        allocator: *mut VirtualRangeAllocator,
        virtual_base: u64,
        page_count: u64,
    ) -> i32;
}

unsafe fn stack_ref<'a>(stack: *const KernelStack) -> Option<&'a KernelStack> {
    if stack.is_null() || !(stack as usize).is_multiple_of(align_of::<KernelStack>()) {
        return None;
    }
    // SAFETY: The caller guarantees a readable stack record.
    Some(unsafe { &*stack })
}

unsafe fn stack_mut<'a>(stack: *mut KernelStack) -> Option<&'a mut KernelStack> {
    if stack.is_null() || !(stack as usize).is_multiple_of(align_of::<KernelStack>()) {
        return None;
    }
    // SAFETY: The caller guarantees an exclusively writable stack record.
    Some(unsafe { &mut *stack })
}

unsafe fn ranges_ref<'a>(
    ranges: *const VirtualRangeAllocator,
) -> Option<&'a VirtualRangeAllocator> {
    if ranges.is_null() || !(ranges as usize).is_multiple_of(align_of::<VirtualRangeAllocator>()) {
        return None;
    }
    // SAFETY: The caller guarantees a readable allocator object.
    Some(unsafe { &*ranges })
}

unsafe fn ranges_mut<'a>(
    ranges: *mut VirtualRangeAllocator,
) -> Option<&'a mut VirtualRangeAllocator> {
    if ranges.is_null() || !(ranges as usize).is_multiple_of(align_of::<VirtualRangeAllocator>()) {
        return None;
    }
    // SAFETY: The caller guarantees an exclusively writable allocator object.
    Some(unsafe { &mut *ranges })
}

fn layout_valid(stack: &KernelStack) -> bool {
    if stack.reservation_base < PAGE_SIZE
        || stack.reservation_base & (PAGE_SIZE - 1) != 0
        || !(MIN_STACK_PAGES + GUARD_PAGES..=MAX_STACK_PAGES + GUARD_PAGES)
            .contains(&stack.reservation_pages)
    {
        return false;
    }

    let Some(reservation_bytes) = stack.reservation_pages.checked_mul(PAGE_SIZE) else {
        return false;
    };
    let Some(reservation_end) = stack.reservation_base.checked_add(reservation_bytes) else {
        return false;
    };
    if reservation_end > LOWER_LIMIT {
        return false;
    }

    let Some(stack_bytes) = (stack.reservation_pages - GUARD_PAGES).checked_mul(PAGE_SIZE) else {
        return false;
    };
    let Some(expected_stack_base) = stack.reservation_base.checked_add(PAGE_SIZE) else {
        return false;
    };
    if stack.stack_base != expected_stack_base
        || stack.stack_size != stack_bytes
        || stack.stack_size < MIN_STACK_PAGES * PAGE_SIZE
        || stack.stack_size & (PAGE_SIZE - 1) != 0
    {
        return false;
    }

    stack
        .stack_base
        .checked_add(stack.stack_size)
        .and_then(|end| end.checked_add(PAGE_SIZE))
        == Some(reservation_end)
}

fn validate(stack: &KernelStack, ranges: &VirtualRangeAllocator) -> bool {
    if !layout_valid(stack) {
        return false;
    }
    // SAFETY: The allocator reference is valid and aligned.
    if unsafe { starstruck_vrange_validate(ranges) } == 0 {
        return false;
    }

    ranges.allocated_ranges[..ranges.allocated_range_count]
        .iter()
        .any(|range| {
            range.virtual_base == stack.reservation_base
                && range.page_count == stack.reservation_pages
        })
}

fn clear_stack(stack: &mut KernelStack) {
    // SAFETY: The stack record is exclusively borrowed and contains only u64 fields.
    unsafe { ptr::write_bytes(stack as *mut KernelStack, 0, 1) };
}

/// Validate stack geometry and confirm that its full guard reservation is allocated.
///
/// # Safety
/// Non-null pointers must reference readable, aligned stack and range allocator
/// structures that remain alive for the duration of the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_kernel_stack_validate(
    stack: *const KernelStack,
    ranges: *const c_void,
) -> u32 {
    let Some(stack) = (unsafe { stack_ref(stack) }) else {
        return 0;
    };
    let Some(ranges) = (unsafe { ranges_ref(ranges.cast()) }) else {
        return 0;
    };
    u32::from(validate(stack, ranges))
}

/// Reserve a virtual extent containing lower and upper unmapped guard pages.
///
/// # Safety
/// Stack and allocator pointers must reference valid, exclusively writable,
/// aligned kernel objects for the duration of the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_kernel_stack_reserve(
    stack: *mut KernelStack,
    ranges: *mut c_void,
    usable_stack_pages: u64,
) -> u32 {
    if !(MIN_STACK_PAGES..=MAX_STACK_PAGES).contains(&usable_stack_pages)
        || usable_stack_pages > u64::MAX - GUARD_PAGES
    {
        return 0;
    }
    let Some(stack) = (unsafe { stack_mut(stack) }) else {
        return 0;
    };
    let Some(ranges) = (unsafe { ranges_mut(ranges.cast()) }) else {
        return 0;
    };
    // SAFETY: The allocator is exclusively borrowed and correctly aligned.
    if unsafe { starstruck_vrange_validate(ranges) } == 0 {
        return 0;
    }

    let reservation_pages = usable_stack_pages + GUARD_PAGES;
    clear_stack(stack);

    let mut reservation_base = 0;
    // SAFETY: The allocator is exclusively borrowed and the output is local.
    if unsafe { starstruck_vrange_alloc(ranges, reservation_pages, &mut reservation_base) } == 0 {
        return 0;
    }

    stack.reservation_base = reservation_base;
    stack.reservation_pages = reservation_pages;
    stack.stack_base = reservation_base + PAGE_SIZE;
    stack.stack_size = usable_stack_pages * PAGE_SIZE;

    if !validate(stack, ranges) {
        // SAFETY: This function owns the reservation and can return it on failure.
        let _ = unsafe { starstruck_vrange_free(ranges, reservation_base, reservation_pages) };
        clear_stack(stack);
        return 0;
    }
    1
}

/// Release a validated stack reservation and clear its descriptor.
///
/// # Safety
/// Stack and allocator pointers must reference valid, exclusively writable,
/// aligned kernel objects for the duration of the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_kernel_stack_release(
    stack: *mut KernelStack,
    ranges: *mut c_void,
) -> u32 {
    let Some(stack) = (unsafe { stack_mut(stack) }) else {
        return 0;
    };
    let Some(ranges) = (unsafe { ranges_mut(ranges.cast()) }) else {
        return 0;
    };
    if !validate(stack, ranges) {
        return 0;
    }

    let reservation_base = stack.reservation_base;
    let reservation_pages = stack.reservation_pages;
    // SAFETY: The validated reservation is owned by this stack descriptor.
    if unsafe { starstruck_vrange_free(ranges, reservation_base, reservation_pages) } == 0 {
        return 0;
    }
    clear_stack(stack);
    1
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn c_allocator_layout_matches_virtual_range_abi() {
        assert_eq!(size_of::<VirtualRange>(), 16);
        assert_eq!(size_of::<VirtualRangeAllocator>(), 6192);
        assert_eq!(offset_of!(VirtualRangeAllocator, allocated_ranges), 2048);
        assert_eq!(offset_of!(VirtualRangeAllocator, managed_base), 6160);
    }

    #[test]
    fn validates_guarded_stack_geometry() {
        let stack = KernelStack {
            reservation_base: 0x0000_6000_0000_0000,
            reservation_pages: 6,
            stack_base: 0x0000_6000_0000_1000,
            stack_size: 4 * PAGE_SIZE,
        };
        assert!(layout_valid(&stack));
        let mut corrupt = stack;
        corrupt.stack_base += 1;
        assert!(!layout_valid(&corrupt));
    }
}
