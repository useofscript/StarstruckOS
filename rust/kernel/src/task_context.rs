//! Rust-owned validation and initialization for cooperative x86-64 task contexts.
//!
//! The context-switch register transfer remains in the small assembly routine;
//! this module owns the C-compatible context layout, stack checks, and state-area
//! initialization.

use core::mem::{align_of, offset_of, size_of};
use core::ptr;

use crate::ffi::{MODE_FXSAVE, MODE_XSAVE};
use crate::xstate::{
    XCR0_AVX, XCR0_LEGACY, XSAVE_LEGACY_AREA_SIZE, XSAVE_MINIMUM_AREA_SIZE,
    XSTATE_MAX_AREA_SIZE,
};

const TASK_CONTEXT_STACK_MINIMUM: u64 = 4096;
const TASK_CONTEXT_ADDRESS_LIMIT: u64 = 0x0000_8000_0000_0000;
const TASK_CONTEXT_PREPARED: u64 = 1;
const TASK_CONTEXT_INITIAL: u64 = 2;
const TASK_CONTEXT_SAVED: u64 = 4;
const XSTATE_AREA_SIZE: usize = 4096;

#[repr(C, align(64))]
struct AlignedXstateArea([u8; XSTATE_AREA_SIZE]);

#[repr(C, align(64))]
#[allow(dead_code)] // Callee-saved register slots are consumed by the assembly switch routine.
pub struct X64TaskContext {
    rsp: u64,
    rip: u64,
    rbx: u64,
    rbp: u64,
    r12: u64,
    r13: u64,
    r14: u64,
    r15: u64,
    stack_base: u64,
    stack_size: u64,
    flags: u64,
    xstate_area: AlignedXstateArea,
}

const _: () = assert!(offset_of!(X64TaskContext, rsp) == 0);
const _: () = assert!(offset_of!(X64TaskContext, rip) == 8);
const _: () = assert!(offset_of!(X64TaskContext, rbx) == 16);
const _: () = assert!(offset_of!(X64TaskContext, rbp) == 24);
const _: () = assert!(offset_of!(X64TaskContext, r12) == 32);
const _: () = assert!(offset_of!(X64TaskContext, r13) == 40);
const _: () = assert!(offset_of!(X64TaskContext, r14) == 48);
const _: () = assert!(offset_of!(X64TaskContext, r15) == 56);
const _: () = assert!(offset_of!(X64TaskContext, stack_base) == 64);
const _: () = assert!(offset_of!(X64TaskContext, stack_size) == 72);
const _: () = assert!(offset_of!(X64TaskContext, flags) == 80);
const _: () = assert!(offset_of!(X64TaskContext, xstate_area) == 128);
const _: () = assert!(size_of::<X64TaskContext>() == 4224);
const _: () = assert!(align_of::<X64TaskContext>() >= 64);

unsafe extern "C" {
    static mut starstruck_x64_xstate_mode: u32;
    static mut starstruck_x64_xstate_area_size: u32;
    static mut starstruck_x64_xstate_mask: u64;
}

fn xstate_configuration_valid() -> bool {
    // SAFETY: The C globals are initialized once during bootstrap and remain
    // stable while task contexts are prepared or validated.
    let mode = unsafe {
        ptr::read_volatile(ptr::addr_of!(starstruck_x64_xstate_mode))
    };
    // SAFETY: Same immutable-after-bootstrap configuration contract.
    let area_size = unsafe {
        ptr::read_volatile(ptr::addr_of!(starstruck_x64_xstate_area_size))
    };
    // SAFETY: Same immutable-after-bootstrap configuration contract.
    let mask = unsafe {
        ptr::read_volatile(ptr::addr_of!(starstruck_x64_xstate_mask))
    };

    if mode == MODE_FXSAVE {
        return area_size == XSAVE_LEGACY_AREA_SIZE;
    }
    if mode != MODE_XSAVE {
        return false;
    }

    (mask == XCR0_LEGACY || mask == (XCR0_LEGACY | XCR0_AVX))
        && area_size >= XSAVE_MINIMUM_AREA_SIZE
        && area_size <= XSTATE_MAX_AREA_SIZE
}

fn stack_range_valid(base: u64, size: u64) -> bool {
    base >= TASK_CONTEXT_STACK_MINIMUM
        && base & 0xFFF == 0
        && size >= TASK_CONTEXT_STACK_MINIMUM
        && size & 0xFFF == 0
        && base < TASK_CONTEXT_ADDRESS_LIMIT
        && size <= TASK_CONTEXT_ADDRESS_LIMIT - base
}

/// Prepare a zeroed context and initialize its selected xstate format.
///
/// # Safety
/// The context pointer must be valid, writable, and 64-byte aligned.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_context_prepare_current(
    context: *mut X64TaskContext,
    stack_base: u64,
    stack_size: u64,
) -> u32 {
    if context.is_null()
        || (context as usize & 0x3F) != 0
        || !xstate_configuration_valid()
        || !stack_range_valid(stack_base, stack_size)
    {
        return 0;
    }

    // SAFETY: The caller guarantees a writable, aligned context object.
    unsafe {
        ptr::write_bytes(context.cast::<u8>(), 0, size_of::<X64TaskContext>());
        (*context).stack_base = stack_base;
        (*context).stack_size = stack_size;
        (*context).flags = TASK_CONTEXT_PREPARED;

        if starstruck_x64_xstate_mode == MODE_FXSAVE {
            let area = (*context).xstate_area.0.as_mut_ptr();
            ptr::write_unaligned(area.cast::<u16>(), 0x037F);
            ptr::write_unaligned(area.add(24).cast::<u32>(), 0x0000_1F80);
            ptr::write_unaligned(area.add(28).cast::<u32>(), 0x0000_FFBF);
        }
    }

    1
}

/// Validate a prepared or saved cooperative task context.
///
/// # Safety
/// The context pointer must reference a readable, initialized context object.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_context_valid(
    context: *const X64TaskContext,
) -> u32 {
    if context.is_null() || (context as usize & 0x3F) != 0 || !xstate_configuration_valid() {
        return 0;
    }

    // SAFETY: The caller guarantees a readable, initialized context object.
    let context = unsafe { &*context };
    if (context.xstate_area.0.as_ptr() as usize & 0x3F) != 0
        || !stack_range_valid(context.stack_base, context.stack_size)
        || context.stack_size > u64::MAX - context.stack_base
        || context.rip < 0x1000
        || context.rip >= TASK_CONTEXT_ADDRESS_LIMIT
        || context.rsp < context.stack_base
    {
        return 0;
    }

    let stack_end = context.stack_base + context.stack_size;
    if context.rsp >= stack_end {
        return 0;
    }

    match context.flags {
        flags if flags == (TASK_CONTEXT_PREPARED | TASK_CONTEXT_INITIAL) => {
            u32::from(context.rsp & 0xF == 8)
        }
        flags if flags == (TASK_CONTEXT_PREPARED | TASK_CONTEXT_SAVED) => {
            u32::from(context.rsp & 0xF == 0)
        }
        _ => 0,
    }
}
