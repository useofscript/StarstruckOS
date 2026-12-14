//! Rust-owned validation and initialization for cooperative x86-64 task contexts.
//!
//! The context-switch register transfer remains in the small assembly routine;
//! this module owns the C-compatible context layout, stack checks, and state-area
//! initialization.

use core::ffi::c_void;
use core::mem::{align_of, offset_of, size_of};
use core::ptr;

use crate::ffi::{MODE_FXSAVE, MODE_XSAVE};
use crate::xstate::{
    XCR0_AVX, XCR0_LEGACY, XSAVE_LEGACY_AREA_SIZE, XSAVE_MINIMUM_AREA_SIZE, XSTATE_MAX_AREA_SIZE,
};

const TASK_CONTEXT_STACK_MINIMUM: u64 = 4096;
const TASK_CONTEXT_ADDRESS_LIMIT: u64 = 0x0000_8000_0000_0000;
const TASK_CONTEXT_PREPARED: u64 = 1;
const TASK_CONTEXT_INITIAL: u64 = 2;
const TASK_CONTEXT_SAVED: u64 = 4;
const TASK_CONTEXT_PREPARED_INITIAL: u64 = TASK_CONTEXT_PREPARED | TASK_CONTEXT_INITIAL;
const TASK_CONTEXT_PREPARED_SAVED: u64 = TASK_CONTEXT_PREPARED | TASK_CONTEXT_SAVED;
const XSTATE_AREA_SIZE: usize = XSTATE_MAX_AREA_SIZE as usize;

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
    pub(crate) stack_base: u64,
    pub(crate) stack_size: u64,
    pub(crate) flags: u64,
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
const _: () = assert!(size_of::<X64TaskContext>() == 1152);
const _: () = assert!(align_of::<X64TaskContext>() >= 64);

unsafe extern "C" {
    fn starstruck_x64_task_start() -> !;
    fn starstruck_x64_task_context_switch_asm(
        current: *mut X64TaskContext,
        next: *const X64TaskContext,
    );
    static mut starstruck_x64_xstate_mode: u32;
    static mut starstruck_x64_xstate_area_size: u32;
    static mut starstruck_x64_xstate_mask: u64;
}

fn xstate_configuration_valid() -> bool {
    // SAFETY: The C globals are initialized once during bootstrap and remain
    // stable while task contexts are prepared or validated.
    let mode = unsafe { ptr::read_volatile(ptr::addr_of!(starstruck_x64_xstate_mode)) };
    // SAFETY: Same immutable-after-bootstrap configuration contract.
    let area_size = unsafe { ptr::read_volatile(ptr::addr_of!(starstruck_x64_xstate_area_size)) };
    // SAFETY: Same immutable-after-bootstrap configuration contract.
    let mask = unsafe { ptr::read_volatile(ptr::addr_of!(starstruck_x64_xstate_mask)) };

    if mode == MODE_FXSAVE {
        return area_size == XSAVE_LEGACY_AREA_SIZE;
    }
    if mode != MODE_XSAVE {
        return false;
    }

    (mask == XCR0_LEGACY || mask == (XCR0_LEGACY | XCR0_AVX))
        && (XSAVE_MINIMUM_AREA_SIZE..=XSTATE_MAX_AREA_SIZE).contains(&area_size)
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

fn context_valid_ref(context: &X64TaskContext) -> bool {
    if (context.xstate_area.0.as_ptr() as usize & 0x3F) != 0
        || !stack_range_valid(context.stack_base, context.stack_size)
        || context.stack_size > u64::MAX - context.stack_base
        || context.rip < 0x1000
        || context.rip >= TASK_CONTEXT_ADDRESS_LIMIT
        || context.rsp < context.stack_base
    {
        return false;
    }

    let stack_end = context.stack_base + context.stack_size;
    if context.rsp >= stack_end {
        return false;
    }

    match context.flags {
        flags if flags == (TASK_CONTEXT_PREPARED | TASK_CONTEXT_INITIAL) => context.rsp & 0xF == 8,
        flags if flags == (TASK_CONTEXT_PREPARED | TASK_CONTEXT_SAVED) => context.rsp & 0xF == 0,
        _ => false,
    }
}

/// Validate a prepared or saved cooperative task context.
///
/// # Safety
/// The context pointer must reference a readable, initialized context object.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_context_valid(context: *const X64TaskContext) -> u32 {
    if context.is_null() || (context as usize & 0x3F) != 0 || !xstate_configuration_valid() {
        return 0;
    }

    // SAFETY: The caller guarantees a readable, initialized context object.
    let context = unsafe { &*context };
    u32::from(context_valid_ref(context))
}

/// Construct an initial task context and its SysV AMD64 entry stack.
///
/// # Safety
/// The context must be writable and 64-byte aligned. The supplied stack must
/// be mapped, writable, and exclusively owned by the not-yet-scheduled task.
/// Entry and exit callbacks must be valid kernel function pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_context_initialize(
    context: *mut X64TaskContext,
    stack_base: u64,
    stack_size: u64,
    entry: Option<unsafe extern "C" fn(*mut c_void) -> u64>,
    argument: *mut c_void,
    on_exit: Option<unsafe extern "C" fn(u64)>,
) -> u32 {
    let Some(entry) = entry else {
        return 0;
    };
    let Some(on_exit) = on_exit else {
        return 0;
    };

    let entry_address = entry as usize as u64;
    let exit_address = on_exit as usize as u64;
    if !(0x1000..TASK_CONTEXT_ADDRESS_LIMIT).contains(&entry_address)
        || !(0x1000..TASK_CONTEXT_ADDRESS_LIMIT).contains(&exit_address)
        || !stack_range_valid(stack_base, stack_size)
    {
        return 0;
    }

    let Some(stack_end) = stack_base.checked_add(stack_size) else {
        return 0;
    };
    if stack_end & 0xF != 0 || stack_end < stack_base + 8 {
        return 0;
    }
    let initial_rsp = stack_end - 8;

    // SAFETY: The caller guarantees a writable, aligned context object.
    if unsafe { starstruck_rust_task_context_prepare_current(context, stack_base, stack_size) } == 0
    {
        return 0;
    }

    // SAFETY: Preparation validated the context pointer and initialized it.
    let context_ref = unsafe { &mut *context };
    context_ref.rsp = initial_rsp;
    context_ref.rip = starstruck_x64_task_start as *const () as usize as u64;
    context_ref.r12 = entry_address;
    context_ref.r13 = argument as usize as u64;
    context_ref.r14 = exit_address;
    context_ref.flags = TASK_CONTEXT_PREPARED | TASK_CONTEXT_INITIAL;

    // SAFETY: The caller guarantees the supplied stack is mapped and writable;
    // initial_rsp is within its validated range.
    unsafe { ptr::write_unaligned(initial_rsp as *mut u64, 0) };

    u32::from(context_valid_ref(context_ref))
}

/// Validate and perform a cooperative task-context switch.
///
/// # Safety
/// Both context pointers must reference valid 64-byte-aligned context objects.
/// The current stack bounds must describe the active stack, and the destination
/// context must be prepared and exclusively owned by the scheduler. This
/// function performs a non-local stack transfer and returns only when the
/// outgoing context is resumed.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_context_switch(
    current: *mut X64TaskContext,
    next: *mut X64TaskContext,
) -> u32 {
    if current.is_null()
        || next.is_null()
        || current == next
        || (current as usize & 0x3F) != 0
        || (next as usize & 0x3F) != 0
        || !xstate_configuration_valid()
    {
        return 0;
    }

    // Read the outgoing context fields without holding a Rust reference
    // across the assembly call, which mutates the saved register slots.
    // SAFETY: The caller guarantees a valid, aligned current context.
    let current_flags = unsafe { ptr::read(ptr::addr_of!((*current).flags)) };
    // SAFETY: Same context validity contract.
    let current_stack_base = unsafe { ptr::read(ptr::addr_of!((*current).stack_base)) };
    // SAFETY: Same context validity contract.
    let current_stack_size = unsafe { ptr::read(ptr::addr_of!((*current).stack_size)) };
    if !matches!(
        current_flags,
        TASK_CONTEXT_PREPARED | TASK_CONTEXT_PREPARED_INITIAL | TASK_CONTEXT_PREPARED_SAVED
    ) || !stack_range_valid(current_stack_base, current_stack_size)
        || current_stack_size > u64::MAX - current_stack_base
    {
        return 0;
    }

    // SAFETY: The caller guarantees a readable destination context.
    if unsafe { starstruck_rust_task_context_valid(next) } == 0 {
        return 0;
    }

    let current_rsp: u64;
    // SAFETY: Reading RSP is valid in this x86-64 kernel context.
    unsafe {
        core::arch::asm!(
            "mov {}, rsp",
            out(reg) current_rsp,
            options(nomem, nostack, preserves_flags)
        )
    };

    let current_stack_end = current_stack_base + current_stack_size;
    if current_rsp < current_stack_base || current_rsp >= current_stack_end {
        return 0;
    }

    // SAFETY: The caller guarantees the destination is scheduler-owned and
    // valid; the assembly routine saves the current context before transferring.
    unsafe { starstruck_x64_task_context_switch_asm(current, next) };
    1
}
