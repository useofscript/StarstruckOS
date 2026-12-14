//! Fixed-capacity lower-half virtual-address extent allocator.

use core::mem::{align_of, offset_of, size_of};
use core::ptr;

const PAGE_SIZE: u64 = 4096;
const PAGE_MASK: u64 = PAGE_SIZE - 1;
const MAX_FREE_RANGES: usize = 128;
const MAX_ALLOCATIONS: usize = 256;
const LOWER_LIMIT: u64 = 0x0000_8000_0000_0000;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub(crate) struct VirtualRange {
    pub(crate) virtual_base: u64,
    pub(crate) page_count: u64,
}

#[repr(C)]
pub(crate) struct VirtualRangeAllocator {
    pub(crate) free_ranges: [VirtualRange; MAX_FREE_RANGES],
    pub(crate) allocated_ranges: [VirtualRange; MAX_ALLOCATIONS],
    pub(crate) free_range_count: usize,
    pub(crate) allocated_range_count: usize,
    pub(crate) managed_base: u64,
    pub(crate) managed_pages: u64,
    pub(crate) free_pages: u64,
    pub(crate) allocated_pages: u64,
}

const _: () = assert!(size_of::<VirtualRange>() == 16);
const _: () = assert!(size_of::<VirtualRangeAllocator>() == 6192);
const _: () = assert!(offset_of!(VirtualRangeAllocator, allocated_ranges) == 2048);
const _: () = assert!(offset_of!(VirtualRangeAllocator, free_range_count) == 6144);
const _: () = assert!(offset_of!(VirtualRangeAllocator, allocated_range_count) == 6152);
const _: () = assert!(offset_of!(VirtualRangeAllocator, managed_base) == 6160);
const _: () = assert!(offset_of!(VirtualRangeAllocator, allocated_pages) == 6184);

unsafe fn allocator_ref<'a>(
    allocator: *const VirtualRangeAllocator,
) -> Option<&'a VirtualRangeAllocator> {
    if allocator.is_null()
        || !(allocator as usize).is_multiple_of(align_of::<VirtualRangeAllocator>())
    {
        return None;
    }
    // SAFETY: The caller guarantees a readable, aligned allocator object.
    Some(unsafe { &*allocator })
}

unsafe fn allocator_mut<'a>(
    allocator: *mut VirtualRangeAllocator,
) -> Option<&'a mut VirtualRangeAllocator> {
    if allocator.is_null()
        || !(allocator as usize).is_multiple_of(align_of::<VirtualRangeAllocator>())
    {
        return None;
    }
    // SAFETY: The caller guarantees an exclusively writable, aligned allocator object.
    Some(unsafe { &mut *allocator })
}

fn range_end(base: u64, pages: u64) -> Option<u64> {
    if pages == 0 || pages > u64::MAX / PAGE_SIZE {
        return None;
    }
    base.checked_add(pages.checked_mul(PAGE_SIZE)?)
}

fn valid_extent(base: u64, pages: u64) -> bool {
    base != 0
        && base & PAGE_MASK == 0
        && range_end(base, pages).is_some_and(|end| end <= LOWER_LIMIT)
}

fn allocated_insert_index(allocator: &VirtualRangeAllocator, base: u64) -> usize {
    allocator.allocated_ranges[..allocator.allocated_range_count]
        .partition_point(|range| range.virtual_base < base)
}

fn insert_allocated(allocator: &mut VirtualRangeAllocator, base: u64, pages: u64) -> bool {
    if allocator.allocated_range_count >= MAX_ALLOCATIONS {
        return false;
    }
    let index = allocated_insert_index(allocator, base);
    for current in (index..allocator.allocated_range_count).rev() {
        allocator.allocated_ranges[current + 1] = allocator.allocated_ranges[current];
    }
    allocator.allocated_ranges[index] = VirtualRange {
        virtual_base: base,
        page_count: pages,
    };
    allocator.allocated_range_count += 1;
    true
}

fn free_insert_would_fit(allocator: &VirtualRangeAllocator, base: u64, pages: u64) -> bool {
    let Some(end) = range_end(base, pages) else {
        return false;
    };
    let index = allocator.free_ranges[..allocator.free_range_count]
        .partition_point(|range| range.virtual_base < base);
    let mut joins_left = false;
    let mut joins_right = false;

    if index > 0 {
        let left = allocator.free_ranges[index - 1];
        let Some(left_end) = range_end(left.virtual_base, left.page_count) else {
            return false;
        };
        if left_end > base {
            return false;
        }
        joins_left = left_end == base;
    }

    if index < allocator.free_range_count {
        let right = allocator.free_ranges[index];
        if end > right.virtual_base {
            return false;
        }
        joins_right = end == right.virtual_base;
    }

    allocator.free_range_count < MAX_FREE_RANGES || joins_left || joins_right
}

fn insert_free(allocator: &mut VirtualRangeAllocator, base: u64, pages: u64) {
    let index = allocator.free_ranges[..allocator.free_range_count]
        .partition_point(|range| range.virtual_base < base);

    if allocator.free_range_count == MAX_FREE_RANGES {
        let Some(new_end) = range_end(base, pages) else {
            return;
        };
        let joins_left = if index > 0 {
            let left = allocator.free_ranges[index - 1];
            let Some(end) = range_end(left.virtual_base, left.page_count) else {
                return;
            };
            end == base
        } else {
            false
        };
        let joins_right = index < allocator.free_range_count
            && new_end == allocator.free_ranges[index].virtual_base;

        if joins_left && joins_right {
            allocator.free_ranges[index - 1].page_count = allocator.free_ranges[index - 1]
                .page_count
                .wrapping_add(pages)
                .wrapping_add(allocator.free_ranges[index].page_count);
            for current in index..allocator.free_range_count - 1 {
                allocator.free_ranges[current] = allocator.free_ranges[current + 1];
            }
            allocator.free_range_count -= 1;
        } else if joins_left {
            allocator.free_ranges[index - 1].page_count = allocator.free_ranges[index - 1]
                .page_count
                .wrapping_add(pages);
        } else if joins_right {
            allocator.free_ranges[index].virtual_base = base;
            allocator.free_ranges[index].page_count =
                allocator.free_ranges[index].page_count.wrapping_add(pages);
        }
        return;
    }

    for current in (index..allocator.free_range_count).rev() {
        allocator.free_ranges[current + 1] = allocator.free_ranges[current];
    }
    allocator.free_ranges[index] = VirtualRange {
        virtual_base: base,
        page_count: pages,
    };
    allocator.free_range_count += 1;

    let mut merged_index = index;
    if merged_index > 0 {
        let left = allocator.free_ranges[merged_index - 1];
        let Some(left_end) = range_end(left.virtual_base, left.page_count) else {
            return;
        };
        if left_end == allocator.free_ranges[merged_index].virtual_base {
            allocator.free_ranges[merged_index - 1].page_count = left
                .page_count
                .wrapping_add(allocator.free_ranges[merged_index].page_count);
            for current in merged_index..allocator.free_range_count - 1 {
                allocator.free_ranges[current] = allocator.free_ranges[current + 1];
            }
            allocator.free_range_count -= 1;
            merged_index -= 1;
        }
    }

    if merged_index + 1 < allocator.free_range_count {
        let current = allocator.free_ranges[merged_index];
        let Some(current_end) = range_end(current.virtual_base, current.page_count) else {
            return;
        };
        if current_end == allocator.free_ranges[merged_index + 1].virtual_base {
            allocator.free_ranges[merged_index].page_count = current
                .page_count
                .wrapping_add(allocator.free_ranges[merged_index + 1].page_count);
            for next in merged_index + 1..allocator.free_range_count - 1 {
                allocator.free_ranges[next] = allocator.free_ranges[next + 1];
            }
            allocator.free_range_count -= 1;
        }
    }
}

fn validate(allocator: &VirtualRangeAllocator) -> bool {
    if allocator.managed_base == 0
        || allocator.managed_base & PAGE_MASK != 0
        || allocator.managed_pages == 0
        || allocator.free_range_count > MAX_FREE_RANGES
        || allocator.allocated_range_count > MAX_ALLOCATIONS
    {
        return false;
    }

    let Some(managed_end) = range_end(allocator.managed_base, allocator.managed_pages) else {
        return false;
    };
    if managed_end > LOWER_LIMIT {
        return false;
    }

    let mut free_total = 0u64;
    let mut allocated_total = 0u64;
    let mut previous_end = 0u64;

    for (index, range) in allocator.free_ranges[..allocator.free_range_count]
        .iter()
        .enumerate()
    {
        let Some(end) = range_end(range.virtual_base, range.page_count) else {
            return false;
        };
        if !valid_extent(range.virtual_base, range.page_count)
            || range.virtual_base < allocator.managed_base
            || end > managed_end
            || (index != 0 && range.virtual_base <= previous_end)
            || free_total > u64::MAX - range.page_count
        {
            return false;
        }
        previous_end = end;
        free_total += range.page_count;
    }

    previous_end = 0;
    for (index, range) in allocator.allocated_ranges[..allocator.allocated_range_count]
        .iter()
        .enumerate()
    {
        let Some(end) = range_end(range.virtual_base, range.page_count) else {
            return false;
        };
        if !valid_extent(range.virtual_base, range.page_count)
            || range.virtual_base < allocator.managed_base
            || end > managed_end
            || (index != 0 && range.virtual_base < previous_end)
            || allocated_total > u64::MAX - range.page_count
        {
            return false;
        }
        previous_end = end;
        allocated_total += range.page_count;
    }

    for free in &allocator.free_ranges[..allocator.free_range_count] {
        let Some(free_end) = range_end(free.virtual_base, free.page_count) else {
            return false;
        };
        for allocated in &allocator.allocated_ranges[..allocator.allocated_range_count] {
            let Some(allocated_end) = range_end(allocated.virtual_base, allocated.page_count)
            else {
                return false;
            };
            if free.virtual_base < allocated_end && allocated.virtual_base < free_end {
                return false;
            }
        }
    }

    free_total <= u64::MAX - allocated_total
        && free_total == allocator.free_pages
        && allocated_total == allocator.allocated_pages
        && allocator.managed_pages == free_total + allocated_total
}

/// Initialize an allocator over the page-aligned interior of a virtual extent.
///
/// # Safety
/// A non-null allocator pointer must reference writable, correctly aligned storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_vrange_init(
    allocator: *mut VirtualRangeAllocator,
    virtual_base: u64,
    byte_size: u64,
) -> u32 {
    if virtual_base == 0 || byte_size == 0 {
        return 0;
    }
    let Some(end) = virtual_base.checked_add(byte_size) else {
        return 0;
    };
    if end > LOWER_LIMIT {
        return 0;
    }
    let Some(base_rounded) = virtual_base.checked_add(PAGE_MASK) else {
        return 0;
    };
    let aligned_base = base_rounded & !PAGE_MASK;
    let aligned_end = end & !PAGE_MASK;
    if aligned_base < virtual_base || aligned_end <= aligned_base {
        return 0;
    }
    let pages = (aligned_end - aligned_base) / PAGE_SIZE;

    let Some(allocator) = (unsafe { allocator_mut(allocator) }) else {
        return 0;
    };
    // SAFETY: The allocator is exclusively borrowed and all fields are integers
    // or fixed-size arrays of integer-only range records.
    unsafe { ptr::write_bytes(allocator as *mut VirtualRangeAllocator, 0, 1) };
    allocator.free_ranges[0] = VirtualRange {
        virtual_base: aligned_base,
        page_count: pages,
    };
    allocator.free_range_count = 1;
    allocator.managed_base = aligned_base;
    allocator.managed_pages = pages;
    allocator.free_pages = pages;
    u32::from(validate(allocator))
}

/// Allocate the first fitting contiguous page extent.
///
/// # Safety
/// The allocator must be exclusively writable. The output must reference a
/// separate, writable, aligned u64.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_vrange_alloc(
    allocator: *mut VirtualRangeAllocator,
    page_count: u64,
    virtual_base_out: *mut u64,
) -> u32 {
    if virtual_base_out.is_null()
        || !(virtual_base_out as usize).is_multiple_of(align_of::<u64>())
        || page_count == 0
    {
        return 0;
    }
    let Some(allocator) = (unsafe { allocator_mut(allocator) }) else {
        return 0;
    };
    if !validate(allocator) || allocator.allocated_range_count >= MAX_ALLOCATIONS {
        return 0;
    }

    for index in 0..allocator.free_range_count {
        let range = allocator.free_ranges[index];
        if range.page_count < page_count {
            continue;
        }
        let base = range.virtual_base;
        if range.page_count == page_count {
            for current in index..allocator.free_range_count - 1 {
                allocator.free_ranges[current] = allocator.free_ranges[current + 1];
            }
            allocator.free_range_count -= 1;
        } else {
            let Some(bytes) = page_count.checked_mul(PAGE_SIZE) else {
                return 0;
            };
            allocator.free_ranges[index].virtual_base = base + bytes;
            allocator.free_ranges[index].page_count -= page_count;
        }
        if !insert_allocated(allocator, base, page_count) {
            return 0;
        }
        allocator.free_pages -= page_count;
        allocator.allocated_pages += page_count;
        // SAFETY: The caller supplies a separate, writable output pointer.
        unsafe { virtual_base_out.write(base) };
        return 1;
    }
    0
}

/// Free an exact allocated extent and coalesce adjacent free ranges.
///
/// # Safety
/// The allocator pointer must reference an exclusively writable, aligned allocator.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_vrange_free(
    allocator: *mut VirtualRangeAllocator,
    virtual_base: u64,
    page_count: u64,
) -> u32 {
    if !valid_extent(virtual_base, page_count) {
        return 0;
    }
    let Some(allocator) = (unsafe { allocator_mut(allocator) }) else {
        return 0;
    };
    if !validate(allocator) || !free_insert_would_fit(allocator, virtual_base, page_count) {
        return 0;
    }

    let Some(index) = allocator.allocated_ranges[..allocator.allocated_range_count]
        .iter()
        .position(|range| range.virtual_base == virtual_base && range.page_count == page_count)
    else {
        return 0;
    };

    insert_free(allocator, virtual_base, page_count);
    for current in index..allocator.allocated_range_count - 1 {
        allocator.allocated_ranges[current] = allocator.allocated_ranges[current + 1];
    }
    allocator.allocated_range_count -= 1;
    allocator.allocated_pages -= page_count;
    allocator.free_pages += page_count;
    1
}

/// Validate allocator extents, ordering, accounting, and free/allocated separation.
///
/// # Safety
/// A non-null allocator pointer must reference readable, correctly aligned storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_vrange_validate(
    allocator: *const VirtualRangeAllocator,
) -> u32 {
    let Some(allocator) = (unsafe { allocator_ref(allocator) }) else {
        return 0;
    };
    u32::from(validate(allocator))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn allocator() -> VirtualRangeAllocator {
        let mut allocator =
            unsafe { core::mem::MaybeUninit::<VirtualRangeAllocator>::zeroed().assume_init() };
        assert_eq!(
            unsafe { starstruck_rust_vrange_init(&mut allocator, 0x1003, 0x10000) },
            1
        );
        allocator
    }

    #[test]
    fn c_layout_matches_fixed_capacity_allocator() {
        assert_eq!(size_of::<VirtualRange>(), 16);
        assert_eq!(size_of::<VirtualRangeAllocator>(), 6192);
        assert_eq!(offset_of!(VirtualRangeAllocator, allocated_ranges), 2048);
        assert_eq!(offset_of!(VirtualRangeAllocator, free_range_count), 6144);
        assert_eq!(offset_of!(VirtualRangeAllocator, managed_base), 6160);
    }

    #[test]
    fn first_fit_allocation_and_coalescing() {
        let mut allocator = allocator();
        let mut first = 0;
        let mut second = 0;
        assert_eq!(
            unsafe { starstruck_rust_vrange_alloc(&mut allocator, 2, &mut first) },
            1
        );
        assert_eq!(
            unsafe { starstruck_rust_vrange_alloc(&mut allocator, 3, &mut second) },
            1
        );
        assert_eq!(first, allocator.managed_base);
        assert_eq!(second, first + 2 * PAGE_SIZE);
        assert_eq!(
            unsafe { starstruck_rust_vrange_free(&mut allocator, first, 2) },
            1
        );
        assert_eq!(
            unsafe { starstruck_rust_vrange_free(&mut allocator, second, 3) },
            1
        );
        assert!(validate(&allocator));
        assert_eq!(allocator.free_range_count, 1);
        assert_eq!(allocator.free_pages, allocator.managed_pages);
    }

    #[test]
    fn rejects_double_free_and_corrupt_accounting() {
        let mut allocator = allocator();
        let mut base = 0;
        assert_eq!(
            unsafe { starstruck_rust_vrange_alloc(&mut allocator, 1, &mut base) },
            1
        );
        assert_eq!(
            unsafe { starstruck_rust_vrange_free(&mut allocator, base, 1) },
            1
        );
        assert_eq!(
            unsafe { starstruck_rust_vrange_free(&mut allocator, base, 1) },
            0
        );
        allocator.free_pages += 1;
        assert!(!validate(&allocator));
    }

    #[test]
    fn rejects_overflowing_and_out_of_range_initialization() {
        let mut allocator =
            unsafe { core::mem::MaybeUninit::<VirtualRangeAllocator>::zeroed().assume_init() };
        assert_eq!(
            unsafe { starstruck_rust_vrange_init(&mut allocator, u64::MAX - 4, 16) },
            0
        );
        assert_eq!(
            unsafe {
                starstruck_rust_vrange_init(&mut allocator, LOWER_LIMIT - PAGE_SIZE, 2 * PAGE_SIZE)
            },
            0
        );
    }
}
