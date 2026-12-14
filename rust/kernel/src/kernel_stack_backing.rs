//! Guarded kernel-stack physical backing and transactional cleanup.
//!
//! Virtual-range reservation and PMM/VMM mapping remain narrow C primitives.
//! This module owns the stack backing ledger and its rollback state machine.

use core::ffi::c_void;
use core::mem::{align_of, size_of};
use core::ptr;

use crate::task_runtime::{KernelStack, KernelStackBacking};

const PAGE_SIZE: u64 = 4096;
const MIN_STACK_PAGES: u64 = 4;
const MAX_STACK_PAGES: u64 = 64;
const MAX_BACKING_PAGES: usize = 64;
const PAGE_ALLOCATED: u8 = 0x01;
const PAGE_MAPPED: u8 = 0x02;

const _: () = assert!(size_of::<KernelStack>() == 32);
const _: () = assert!(size_of::<KernelStackBacking>() == 624);

unsafe extern "C" {
    fn starstruck_kernel_stack_validate(
        stack: *const KernelStack,
        ranges: *const c_void,
    ) -> i32;
    fn starstruck_kernel_stack_reserve(
        stack: *mut KernelStack,
        ranges: *mut c_void,
        usable_stack_pages: u64,
    ) -> i32;
    fn starstruck_kernel_stack_release(stack: *mut KernelStack, ranges: *mut c_void) -> i32;
    fn starstruck_pmm_alloc_page(pmm: *mut c_void, physical_address_out: *mut u64) -> i32;
    fn starstruck_pmm_free_page(pmm: *mut c_void, physical_address: u64) -> i32;
    fn starstruck_vmm_map_page(
        vmm: *mut c_void,
        pmm: *mut c_void,
        physical_address: u64,
        virtual_address: u64,
    ) -> i32;
    fn starstruck_vmm_unmap_page(
        vmm: *mut c_void,
        pmm: *mut c_void,
        physical_address: u64,
        virtual_address: u64,
    ) -> i32;
}

unsafe fn backing_ref<'a>(
    backing: *const KernelStackBacking,
) -> Option<&'a KernelStackBacking> {
    if backing.is_null() || !(backing as usize).is_multiple_of(align_of::<KernelStackBacking>()) {
        return None;
    }
    // SAFETY: The caller guarantees a readable backing object.
    Some(unsafe { &*backing })
}

unsafe fn backing_mut<'a>(
    backing: *mut KernelStackBacking,
) -> Option<&'a mut KernelStackBacking> {
    if backing.is_null() || !(backing as usize).is_multiple_of(align_of::<KernelStackBacking>()) {
        return None;
    }
    // SAFETY: The caller guarantees an exclusively writable backing object.
    Some(unsafe { &mut *backing })
}

fn page_state_valid(state: u8) -> bool {
    state & !(PAGE_ALLOCATED | PAGE_MAPPED) == 0
        && (state & PAGE_MAPPED == 0 || state & PAGE_ALLOCATED != 0)
}

fn validate(backing: &KernelStackBacking, ranges: *const c_void) -> bool {
    if backing.page_count > MAX_BACKING_PAGES as u64 || backing.reservation_active > 1 {
        return false;
    }

    if backing.reservation_active == 0 {
        return backing.page_count == 0
            && backing.page_state.iter().all(|state| *state == 0)
            && backing.physical_pages.iter().all(|page| *page == 0);
    }

    if ranges.is_null()
        // SAFETY: The active backing record stores a reservation checked against this allocator.
        || unsafe { starstruck_kernel_stack_validate(&backing.stack, ranges) } == 0
        || backing.page_count != backing.stack.stack_size / PAGE_SIZE
    {
        return false;
    }

    for index in 0..MAX_BACKING_PAGES {
        let state = backing.page_state[index];
        let physical_address = backing.physical_pages[index];
        if !page_state_valid(state) {
            return false;
        }

        if (index as u64) < backing.page_count {
            if state & PAGE_ALLOCATED != 0 {
                if physical_address == 0 || physical_address & (PAGE_SIZE - 1) != 0 {
                    return false;
                }
                for previous in 0..index {
                    if backing.page_state[previous] & PAGE_ALLOCATED != 0
                        && backing.physical_pages[previous] == physical_address
                    {
                        return false;
                    }
                }
            } else if physical_address != 0 {
                return false;
            }
        } else if state != 0 || physical_address != 0 {
            return false;
        }
    }
    true
}

fn clear_backing(backing: &mut KernelStackBacking) {
    // SAFETY: The backing object is exclusively borrowed and its fields are
    // integer scalars and fixed-size integer arrays with an all-zero state.
    unsafe { ptr::write_bytes(backing as *mut KernelStackBacking, 0, 1) };
}

fn release(
    backing: &mut KernelStackBacking,
    ranges: *mut c_void,
    pmm: *mut c_void,
    vmm: *mut c_void,
) -> bool {
    if ranges.is_null()
        || pmm.is_null()
        || vmm.is_null()
        || !validate(backing, ranges)
        || backing.reservation_active == 0
    {
        return false;
    }

    for index in (0..backing.page_count as usize).rev() {
        let state = &mut backing.page_state[index];
        let virtual_address = backing.stack.stack_base + index as u64 * PAGE_SIZE;
        let physical_address = backing.physical_pages[index];

        if *state & PAGE_MAPPED != 0 {
            // SAFETY: The ledger records the exact PMM frame and virtual mapping.
            if unsafe { starstruck_vmm_unmap_page(vmm, pmm, physical_address, virtual_address) }
                == 0
            {
                continue;
            }
            *state &= !PAGE_MAPPED;
        }

        if *state & PAGE_ALLOCATED != 0 {
            // SAFETY: The mapping has been removed before returning its frame.
            if unsafe { starstruck_pmm_free_page(pmm, physical_address) } == 0 {
                continue;
            }
            *state &= !PAGE_ALLOCATED;
            backing.physical_pages[index] = 0;
        }
    }

    if backing.page_state[..backing.page_count as usize]
        .iter()
        .any(|state| *state != 0)
    {
        return false;
    }

    // SAFETY: All usable mappings and frames have been released.
    if unsafe { starstruck_kernel_stack_release(&mut backing.stack, ranges) } == 0 {
        return false;
    }
    clear_backing(backing);
    true
}

/// Initialize a backing ledger to the empty state.
///
/// # Safety
/// A non-null pointer must reference writable, correctly aligned backing storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_kernel_stack_backing_init(
    backing: *mut KernelStackBacking,
) {
    if let Some(backing) = (unsafe { backing_mut(backing) }) {
        clear_backing(backing);
    }
}

/// Validate the reservation and every recorded physical-page ownership state.
///
/// # Safety
/// A non-null backing pointer must reference readable, aligned storage. If
/// reservation_active is set, ranges must reference a live range allocator.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_kernel_stack_backing_validate(
    backing: *const KernelStackBacking,
    ranges: *const c_void,
) -> u32 {
    let Some(backing) = (unsafe { backing_ref(backing) }) else {
        return 0;
    };
    u32::from(validate(backing, ranges))
}

/// Reserve a guarded virtual stack, allocate/map its frames, and zero every page.
///
/// # Safety
/// Backing, range allocator, PMM, and VMM pointers must reference valid,
/// exclusively writable kernel objects. The VMM root must be active before
/// the mapped stack virtual addresses are written.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_kernel_stack_backing_reserve(
    backing: *mut KernelStackBacking,
    ranges: *mut c_void,
    pmm: *mut c_void,
    vmm: *mut c_void,
    usable_stack_pages: u64,
) -> u32 {
    if ranges.is_null()
        || pmm.is_null()
        || vmm.is_null()
        || !(MIN_STACK_PAGES..=MAX_STACK_PAGES).contains(&usable_stack_pages)
    {
        return 0;
    }
    let Some(backing) = (unsafe { backing_mut(backing) }) else {
        return 0;
    };
    if !validate(backing, ranges) || backing.reservation_active != 0 {
        return 0;
    }

    // SAFETY: The caller supplies valid allocator objects and exclusive access.
    if unsafe { starstruck_kernel_stack_reserve(&mut backing.stack, ranges, usable_stack_pages) }
        == 0
    {
        return 0;
    }

    backing.reservation_active = 1;
    backing.page_count = usable_stack_pages;

    for index in 0..usable_stack_pages as usize {
        let mut physical_address = 0;
        let virtual_address = backing.stack.stack_base + index as u64 * PAGE_SIZE;

        // SAFETY: The PMM pointer was supplied by the caller and validated by
        // the task runtime before this operation.
        if unsafe { starstruck_pmm_alloc_page(pmm, &mut physical_address) } == 0 {
            let _ = release(backing, ranges, pmm, vmm);
            return 0;
        }
        backing.physical_pages[index] = physical_address;
        backing.page_state[index] = PAGE_ALLOCATED;

        // SAFETY: The newly allocated PMM frame is exclusively owned by this
        // backing record and is mapped into the reserved usable stack page.
        if unsafe { starstruck_vmm_map_page(vmm, pmm, physical_address, virtual_address) } == 0 {
            let _ = release(backing, ranges, pmm, vmm);
            return 0;
        }
        backing.page_state[index] |= PAGE_MAPPED;

        // The supplied VMM root must be active before touching the new mapping.
        let virtual_page = virtual_address as *mut u8;
        for offset in 0..PAGE_SIZE as usize {
            // SAFETY: The page was mapped writable and is within the usable
            // stack reservation; volatile stores ensure every byte is cleared.
            unsafe { ptr::write_volatile(virtual_page.add(offset), 0) };
        }
    }

    if !validate(backing, ranges) {
        let _ = release(backing, ranges, pmm, vmm);
        return 0;
    }
    1
}

/// Release a stack only after its execution has switched off the stack.
///
/// # Safety
/// Backing, range allocator, PMM, and VMM pointers must reference valid,
/// exclusively writable kernel objects.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_kernel_stack_backing_release(
    backing: *mut KernelStackBacking,
    ranges: *mut c_void,
    pmm: *mut c_void,
    vmm: *mut c_void,
) -> u32 {
    let Some(backing) = (unsafe { backing_mut(backing) }) else {
        return 0;
    };
    u32::from(release(backing, ranges, pmm, vmm))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn backing_layout_and_page_state_rules_match_c_abi() {
        assert_eq!(size_of::<KernelStackBacking>(), 624);
        assert!(page_state_valid(0));
        assert!(page_state_valid(PAGE_ALLOCATED));
        assert!(page_state_valid(PAGE_ALLOCATED | PAGE_MAPPED));
        assert!(!page_state_valid(PAGE_MAPPED));
        assert!(!page_state_valid(0x80));
    }
}
