//! Resource-owning task runtime for the single-CPU cooperative scheduler.
//!
//! Lifecycle and execution-ownership bookkeeping are Rust-owned. The existing
//! C PMM/VMM stack-backing implementation remains the narrow resource boundary.

use core::ffi::c_void;
use core::mem::{align_of, offset_of, size_of};
use core::ptr;

use crate::task_context::X64TaskContext;
use crate::task_manager::{TASK_FREE, TASK_INVALID_ID, TASK_RUNNING, TASK_ZOMBIE, TaskManager};
use crate::virtual_range::VirtualRangeAllocator;

const TASK_RUNTIME_MAX_COUNT: usize = 32;
const KERNEL_STACK_MIN_PAGES: u64 = 4;
const KERNEL_STACK_MAX_PAGES: u64 = 64;

pub type TaskEntry = unsafe extern "C" fn(*mut c_void) -> u64;
pub type TaskExit = unsafe extern "C" fn(u64);

#[repr(C)]
pub struct KernelStack {
    pub reservation_base: u64,
    pub reservation_pages: u64,
    pub stack_base: u64,
    pub stack_size: u64,
}

#[repr(C)]
pub struct KernelStackBacking {
    pub stack: KernelStack,
    pub physical_pages: [u64; KERNEL_STACK_MAX_PAGES as usize],
    pub page_state: [u8; KERNEL_STACK_MAX_PAGES as usize],
    pub page_count: u64,
    pub reservation_active: u8,
}

#[repr(C, align(64))]
pub struct TaskRuntimeSlot {
    pub stack: KernelStackBacking,
    pub context: X64TaskContext,
    pub execution_active: u8,
}

#[repr(C, align(64))]
pub struct TaskRuntime {
    pub manager: TaskManager,
    pub slots: [TaskRuntimeSlot; TASK_RUNTIME_MAX_COUNT],
    pub ranges: *mut c_void,
    pub pmm: *mut c_void,
    pub vmm: *mut c_void,
    pub stack_pages: u64,
}

const _: () = assert!(size_of::<KernelStack>() == 32);
const _: () = assert!(size_of::<KernelStackBacking>() == 624);
const _: () = assert!(offset_of!(KernelStackBacking, page_count) == 608);
const _: () = assert!(offset_of!(KernelStackBacking, reservation_active) == 616);
const _: () = assert!(size_of::<X64TaskContext>() == 1152);
const _: () = assert!(align_of::<X64TaskContext>() == 64);
const _: () = assert!(offset_of!(TaskRuntimeSlot, context) == 640);
const _: () = assert!(offset_of!(TaskRuntimeSlot, execution_active) == 1792);
const _: () = assert!(size_of::<TaskRuntimeSlot>() == 1856);
const _: () = assert!(offset_of!(TaskRuntime, slots) == 576);
const _: () = assert!(offset_of!(TaskRuntime, ranges) == 59968);
const _: () = assert!(offset_of!(TaskRuntime, pmm) == 59976);
const _: () = assert!(offset_of!(TaskRuntime, vmm) == 59984);
const _: () = assert!(offset_of!(TaskRuntime, stack_pages) == 59992);
const _: () = assert!(size_of::<TaskRuntime>() == 60032);
const _: () = assert!(align_of::<TaskRuntime>() == 64);

unsafe extern "C" {
    fn starstruck_vrange_validate(ranges: *const VirtualRangeAllocator) -> i32;
    fn starstruck_pmm_validate(pmm: *const c_void) -> i32;
    fn starstruck_kernel_stack_backing_init(backing: *mut KernelStackBacking);
    fn starstruck_kernel_stack_backing_validate(
        backing: *const KernelStackBacking,
        ranges: *const c_void,
    ) -> i32;
    fn starstruck_kernel_stack_backing_reserve(
        backing: *mut KernelStackBacking,
        ranges: *mut c_void,
        pmm: *mut c_void,
        vmm: *mut c_void,
        usable_stack_pages: u64,
    ) -> i32;
    fn starstruck_kernel_stack_backing_release(
        backing: *mut KernelStackBacking,
        ranges: *mut c_void,
        pmm: *mut c_void,
        vmm: *mut c_void,
    ) -> i32;
    fn starstruck_x64_task_context_initialize(
        context: *mut X64TaskContext,
        stack_base: u64,
        stack_size: u64,
        entry: Option<TaskEntry>,
        argument: *mut c_void,
        on_exit: Option<TaskExit>,
    ) -> i32;
    fn starstruck_x64_task_context_valid(context: *const X64TaskContext) -> i32;
}

unsafe fn runtime_ref<'a>(runtime: *const TaskRuntime) -> Option<&'a TaskRuntime> {
    if runtime.is_null() || !(runtime as usize).is_multiple_of(align_of::<TaskRuntime>()) {
        return None;
    }
    // SAFETY: The C ABI contract requires a readable, aligned runtime object.
    Some(unsafe { &*runtime })
}

unsafe fn runtime_mut<'a>(runtime: *mut TaskRuntime) -> Option<&'a mut TaskRuntime> {
    if runtime.is_null() || !(runtime as usize).is_multiple_of(align_of::<TaskRuntime>()) {
        return None;
    }
    // SAFETY: The C ABI contract requires an exclusively writable runtime object.
    Some(unsafe { &mut *runtime })
}

fn dependencies_valid(runtime: &TaskRuntime) -> bool {
    if runtime.ranges.is_null()
        || runtime.pmm.is_null()
        || runtime.vmm.is_null()
        || !(KERNEL_STACK_MIN_PAGES..=KERNEL_STACK_MAX_PAGES).contains(&runtime.stack_pages)
    {
        return false;
    }

    // SAFETY: The runtime stores the opaque allocator pointers supplied at initialization.
    unsafe {
        starstruck_vrange_validate(runtime.ranges.cast()) != 0
            && starstruck_pmm_validate(runtime.pmm) != 0
    }
}

fn slot_index(runtime: &TaskRuntime, task_id: u64) -> usize {
    runtime.manager.tasks[..runtime.manager.capacity]
        .iter()
        .position(|task| task.id == task_id && task.state != TASK_FREE)
        .unwrap_or(TASK_RUNTIME_MAX_COUNT)
}

fn task_context_valid(context: &X64TaskContext) -> bool {
    // SAFETY: The context is embedded in a live runtime slot.
    unsafe { starstruck_x64_task_context_valid(context) != 0 }
}

fn stack_backing_valid(backing: &KernelStackBacking, ranges: *const c_void) -> bool {
    // SAFETY: Both pointers refer to live runtime/allocator objects.
    unsafe { starstruck_kernel_stack_backing_validate(backing, ranges) != 0 }
}

fn validate(runtime: &TaskRuntime) -> bool {
    if !dependencies_valid(runtime)
        // SAFETY: The task manager is embedded in the runtime object.
        || unsafe { crate::task_manager::starstruck_rust_task_manager_validate(&runtime.manager) }
            == 0
    {
        return false;
    }

    for (index, slot) in runtime.slots.iter().enumerate() {
        if index >= runtime.manager.capacity {
            if slot.stack.reservation_active != 0
                || slot.context.flags != 0
                || slot.context.stack_base != 0
                || slot.context.stack_size != 0
                || slot.execution_active != 0
            {
                return false;
            }
            continue;
        }

        let task = &runtime.manager.tasks[index];
        if task.state == TASK_FREE {
            if !stack_backing_valid(&slot.stack, runtime.ranges)
                || slot.context.flags != 0
                || slot.context.stack_base != 0
                || slot.context.stack_size != 0
                || slot.execution_active != 0
            {
                return false;
            }
            continue;
        }

        if slot.execution_active > 1
            || (task.state == TASK_RUNNING && slot.execution_active == 0)
            || slot.stack.reservation_active == 0
            || !stack_backing_valid(&slot.stack, runtime.ranges)
        {
            return false;
        }

        if task.state != TASK_ZOMBIE && !task_context_valid(&slot.context) {
            return false;
        }
        if slot.context.flags != 0 && !task_context_valid(&slot.context) {
            return false;
        }
    }
    true
}

/// Initialize the task runtime and all fixed-capacity stack backing records.
///
/// # Safety
/// Runtime must reference writable, 64-byte-aligned storage. Allocator pointers
/// must reference valid C runtime objects and remain alive for the runtime lifetime.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_init(
    runtime: *mut TaskRuntime,
    capacity: usize,
    ranges: *mut c_void,
    pmm: *mut c_void,
    vmm: *mut c_void,
    stack_pages: u64,
) -> u32 {
    if runtime.is_null()
        || !(runtime as usize).is_multiple_of(align_of::<TaskRuntime>())
        || ranges.is_null()
        || pmm.is_null()
        || vmm.is_null()
        || !(KERNEL_STACK_MIN_PAGES..=KERNEL_STACK_MAX_PAGES).contains(&stack_pages)
    {
        return 0;
    }

    // Preserve the C initializer's validation-before-mutation behavior.
    // SAFETY: The caller supplies valid allocator pointers; the C validators
    // reject malformed allocator state without modifying it.
    if unsafe { starstruck_vrange_validate(ranges.cast()) } == 0
        || unsafe { starstruck_pmm_validate(pmm) } == 0
    {
        return 0;
    }

    // SAFETY: The caller provides a writable, aligned runtime object.
    let runtime = unsafe { &mut *runtime };
    // SAFETY: The task manager is embedded in the runtime object.
    if unsafe {
        crate::task_manager::starstruck_rust_task_manager_init(&mut runtime.manager, capacity)
    } == 0
    {
        return 0;
    }

    // SAFETY: Each slot contains only integer fields, byte arrays, and the
    // integer-only task-context ABI, all of which accept an all-zero state.
    unsafe { ptr::write_bytes(runtime.slots.as_mut_ptr(), 0, TASK_RUNTIME_MAX_COUNT) };
    runtime.ranges = ranges;
    runtime.pmm = pmm;
    runtime.vmm = vmm;
    runtime.stack_pages = stack_pages;

    for slot in &mut runtime.slots {
        // SAFETY: Each backing record is writable and exclusively owned here.
        unsafe { starstruck_kernel_stack_backing_init(&mut slot.stack) };
    }
    u32::from(validate(runtime))
}

/// Validate allocator dependencies, task states, context metadata, and stack ownership.
///
/// # Safety
/// A non-null runtime pointer must reference readable, 64-byte-aligned storage
/// for a fully initialized TaskRuntime.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_validate(runtime: *const TaskRuntime) -> u32 {
    let Some(runtime) = (unsafe { runtime_ref(runtime) }) else {
        return 0;
    };
    u32::from(validate(runtime))
}

/// Create a READY task with an owned guarded kernel stack and initial context.
///
/// # Safety
/// Runtime must be exclusively writable. Entry/exit callbacks must be valid
/// kernel function pointers. The output pointer must be separate writable storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_create(
    runtime: *mut TaskRuntime,
    entry: Option<TaskEntry>,
    argument: *mut c_void,
    on_exit: Option<TaskExit>,
    task_id_out: *mut u64,
) -> u32 {
    if task_id_out.is_null() || !(task_id_out as usize).is_multiple_of(align_of::<u64>()) {
        return 0;
    }
    // SAFETY: The caller provides a writable, aligned output pointer.
    unsafe { task_id_out.write(TASK_INVALID_ID) };

    let Some(runtime) = (unsafe { runtime_mut(runtime) }) else {
        return 0;
    };
    if !validate(runtime) || entry.is_none() || on_exit.is_none() {
        return 0;
    }

    let mut task_id = TASK_INVALID_ID;
    // SAFETY: The manager is exclusively borrowed through this runtime.
    if unsafe {
        crate::task_manager::starstruck_rust_task_create(&mut runtime.manager, &mut task_id)
    } == 0
    {
        return 0;
    }

    let index = slot_index(runtime, task_id);
    if index >= runtime.manager.capacity {
        // SAFETY: The new task is READY and not executing.
        let _ = unsafe {
            crate::task_manager::starstruck_rust_task_terminate(&mut runtime.manager, task_id)
        };
        // SAFETY: The task is now a non-running ZOMBIE with no owned stack.
        let _ = unsafe {
            crate::task_manager::starstruck_rust_task_reap(&mut runtime.manager, task_id)
        };
        return 0;
    }

    let slot = &mut runtime.slots[index];
    // SAFETY: The slot is free and exclusively owned by this runtime operation.
    unsafe { starstruck_kernel_stack_backing_init(&mut slot.stack) };
    // SAFETY: The allocator pointers were validated and are retained by runtime.
    if unsafe {
        starstruck_kernel_stack_backing_reserve(
            &mut slot.stack,
            runtime.ranges,
            runtime.pmm,
            runtime.vmm,
            runtime.stack_pages,
        )
    } == 0
    {
        // SAFETY: The new task is READY and not executing.
        let _ = unsafe {
            crate::task_manager::starstruck_rust_task_terminate(&mut runtime.manager, task_id)
        };
        if slot.stack.reservation_active != 0 {
            // SAFETY: The caller supplied a separate output location.
            unsafe { task_id_out.write(task_id) };
            return 0;
        }
        // SAFETY: No resources remain owned by the slot.
        let _ = unsafe {
            crate::task_manager::starstruck_rust_task_reap(&mut runtime.manager, task_id)
        };
        return 0;
    }

    // SAFETY: Stack backing has been reserved and mapped; callback pointers
    // are validated as non-null before forwarding to the context initializer.
    if unsafe {
        starstruck_x64_task_context_initialize(
            &mut slot.context,
            slot.stack.stack.stack_base,
            slot.stack.stack.stack_size,
            entry,
            argument,
            on_exit,
        )
    } == 0
    {
        // SAFETY: The task has not been scheduled and remains READY.
        let _ = unsafe {
            crate::task_manager::starstruck_rust_task_terminate(&mut runtime.manager, task_id)
        };
        // SAFETY: The stack has never been entered; release preserves retry state.
        if unsafe {
            starstruck_kernel_stack_backing_release(
                &mut slot.stack,
                runtime.ranges,
                runtime.pmm,
                runtime.vmm,
            )
        } == 0
        {
            // SAFETY: The caller supplied a separate output location.
            unsafe { task_id_out.write(task_id) };
            return 0;
        }
        // SAFETY: Context storage is exclusively owned and no task can execute it.
        unsafe { ptr::write_bytes(&mut slot.context as *mut X64TaskContext, 0, 1) };
        // SAFETY: All resources have been released.
        let _ = unsafe {
            crate::task_manager::starstruck_rust_task_reap(&mut runtime.manager, task_id)
        };
        return 0;
    }

    if !validate(runtime) {
        // SAFETY: The task has not been selected and is not executing.
        let _ = unsafe {
            crate::task_manager::starstruck_rust_task_terminate(&mut runtime.manager, task_id)
        };
        // SAFETY: The caller supplied a separate output location.
        unsafe { task_id_out.write(task_id) };
        return 0;
    }

    // SAFETY: The caller supplied a separate output location.
    unsafe { task_id_out.write(task_id) };
    1
}

/// Select the next READY task while excluding stacks that are still executing.
///
/// # Safety
/// Runtime must be exclusively writable and the output pointer must reference
/// separate, writable storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_select_next(
    runtime: *mut TaskRuntime,
    task_id_out: *mut u64,
) -> u32 {
    // SAFETY: Forwarded unchanged; no extra exclusions.
    unsafe {
        starstruck_rust_task_runtime_select_next_excluding(
            runtime,
            core::ptr::null(),
            0,
            task_id_out,
        )
    }
}

/// Select the next READY task, skipping stacks that are still executing and
/// the `held_count` task IDs at `held` (tasks the scheduler holds back, such
/// as paused programs). Held IDs that name no task are ignored.
///
/// # Safety
/// Runtime must be exclusively writable, the output pointer must reference
/// separate, writable storage, and `held` must point to `held_count` aligned
/// IDs (it may be null when `held_count` is 0).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_select_next_excluding(
    runtime: *mut TaskRuntime,
    held: *const u64,
    held_count: usize,
    task_id_out: *mut u64,
) -> u32 {
    if task_id_out.is_null() || !(task_id_out as usize).is_multiple_of(align_of::<u64>()) {
        return 0;
    }
    // SAFETY: The caller provides a writable, aligned output pointer.
    unsafe { task_id_out.write(TASK_INVALID_ID) };
    if held_count > TASK_RUNTIME_MAX_COUNT
        || (held_count != 0
            && (held.is_null() || !(held as usize).is_multiple_of(align_of::<u64>())))
    {
        return 0;
    }

    let Some(runtime) = (unsafe { runtime_mut(runtime) }) else {
        return 0;
    };
    if !validate(runtime) {
        return 0;
    }

    // Each excluded ID names a live slot, so the list never outgrows it.
    let mut excluded = [TASK_INVALID_ID; TASK_RUNTIME_MAX_COUNT];
    let mut excluded_count = 0usize;
    for index in 0..runtime.manager.capacity {
        let id = runtime.manager.tasks[index].id;
        let mut is_held = false;
        for h in 0..held_count {
            // SAFETY: The caller guarantees `held_count` aligned IDs at `held`.
            if id != TASK_INVALID_ID && unsafe { held.add(h).read() } == id {
                is_held = true;
                break;
            }
        }
        if runtime.slots[index].execution_active != 0 || is_held {
            excluded[excluded_count] = id;
            excluded_count += 1;
        }
    }

    let mut task_id = TASK_INVALID_ID;
    // SAFETY: The manager is exclusively borrowed through this runtime;
    // the exclusion list and output are separate local storage.
    if unsafe {
        crate::task_manager::starstruck_rust_task_schedule_next_excluding(
            &mut runtime.manager,
            excluded.as_ptr(),
            excluded_count,
            &mut task_id,
        )
    } == 0
    {
        return 0;
    }

    // Match the C API: once the manager selects a task, expose its ID even if
    // later slot bookkeeping or invariant validation reports failure.
    // SAFETY: The caller provides a writable, aligned output pointer.
    unsafe { task_id_out.write(task_id) };

    let index = slot_index(runtime, task_id);
    if index >= runtime.manager.capacity {
        return 0;
    }
    runtime.slots[index].execution_active = 1;
    u32::from(validate(runtime))
}

/// Yield the current runtime task.
///
/// # Safety
/// Runtime must reference an exclusively writable, initialized runtime.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_yield_current(
    runtime: *mut TaskRuntime,
) -> u32 {
    let Some(runtime) = (unsafe { runtime_mut(runtime) }) else {
        return 0;
    };
    if !validate(runtime) {
        return 0;
    }
    // SAFETY: The manager is embedded in the exclusively borrowed runtime.
    unsafe { crate::task_manager::starstruck_rust_task_yield_current(&mut runtime.manager) }
}

/// Block the current runtime task.
///
/// # Safety
/// Runtime must reference an exclusively writable, initialized runtime.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_block_current(
    runtime: *mut TaskRuntime,
) -> u32 {
    let Some(runtime) = (unsafe { runtime_mut(runtime) }) else {
        return 0;
    };
    if !validate(runtime) {
        return 0;
    }
    // SAFETY: The manager is embedded in the exclusively borrowed runtime.
    unsafe { crate::task_manager::starstruck_rust_task_block_current(&mut runtime.manager) }
}

/// Terminate the current runtime task.
///
/// # Safety
/// Runtime must reference an exclusively writable, initialized runtime.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_terminate_current(
    runtime: *mut TaskRuntime,
) -> u32 {
    let Some(runtime) = (unsafe { runtime_mut(runtime) }) else {
        return 0;
    };
    if !validate(runtime) {
        return 0;
    }
    // SAFETY: The manager is embedded in the exclusively borrowed runtime.
    unsafe { crate::task_manager::starstruck_rust_task_terminate_current(&mut runtime.manager) }
}

/// Wake a BLOCKED runtime task.
///
/// # Safety
/// Runtime must reference an exclusively writable, initialized runtime.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_wake(
    runtime: *mut TaskRuntime,
    task_id: u64,
) -> u32 {
    let Some(runtime) = (unsafe { runtime_mut(runtime) }) else {
        return 0;
    };
    if !validate(runtime) {
        return 0;
    }
    // SAFETY: The manager is embedded in the exclusively borrowed runtime.
    unsafe { crate::task_manager::starstruck_rust_task_wake(&mut runtime.manager, task_id) }
}

/// Terminate a non-running READY or BLOCKED runtime task.
///
/// # Safety
/// Runtime must reference an exclusively writable, initialized runtime.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_terminate(
    runtime: *mut TaskRuntime,
    task_id: u64,
) -> u32 {
    let Some(runtime) = (unsafe { runtime_mut(runtime) }) else {
        return 0;
    };
    if !validate(runtime) {
        return 0;
    }
    // SAFETY: The manager is embedded in the exclusively borrowed runtime.
    unsafe { crate::task_manager::starstruck_rust_task_terminate(&mut runtime.manager, task_id) }
}

/// Acknowledge that execution has switched off a task's owned kernel stack.
///
/// # Safety
/// Runtime must reference an exclusively writable, initialized runtime.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_mark_switched_off(
    runtime: *mut TaskRuntime,
    task_id: u64,
) -> u32 {
    let Some(runtime) = (unsafe { runtime_mut(runtime) }) else {
        return 0;
    };
    if !validate(runtime) {
        return 0;
    }
    let Some(index) = runtime.manager.tasks[..runtime.manager.capacity]
        .iter()
        .position(|task| task.id == task_id && task.state != TASK_FREE)
    else {
        return 0;
    };
    if runtime.manager.tasks[index].state == TASK_RUNNING
        || runtime.slots[index].execution_active != 1
    {
        return 0;
    }
    runtime.slots[index].execution_active = 0;
    u32::from(validate(runtime))
}

/// Release a ZOMBIE task after its execution stack is inactive.
///
/// # Safety
/// Runtime must reference an exclusively writable, initialized runtime.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_reap(
    runtime: *mut TaskRuntime,
    task_id: u64,
) -> u32 {
    let Some(runtime) = (unsafe { runtime_mut(runtime) }) else {
        return 0;
    };
    if !validate(runtime) {
        return 0;
    }
    let Some(index) = runtime.manager.tasks[..runtime.manager.capacity]
        .iter()
        .position(|task| task.id == task_id && task.state != TASK_FREE)
    else {
        return 0;
    };
    if runtime.manager.tasks[index].state != TASK_ZOMBIE
        || runtime.manager.current_task_id == task_id
        || runtime.slots[index].execution_active != 0
    {
        return 0;
    }

    let slot = &mut runtime.slots[index];
    // SAFETY: The slot is a ZOMBIE with execution_active cleared; release
    // performs its own transactional ownership checks and retains retry state.
    if unsafe {
        starstruck_kernel_stack_backing_release(
            &mut slot.stack,
            runtime.ranges,
            runtime.pmm,
            runtime.vmm,
        )
    } == 0
    {
        return 0;
    }

    // SAFETY: The task is no longer executing on this stack.
    unsafe { ptr::write_bytes(&mut slot.context as *mut X64TaskContext, 0, 1) };
    // SAFETY: All owned resources have been released.
    if unsafe { crate::task_manager::starstruck_rust_task_reap(&mut runtime.manager, task_id) } == 0
    {
        return 0;
    }
    u32::from(validate(runtime))
}

/// Return a validated task context for a non-ZOMBIE task.
///
/// # Safety
/// A non-null runtime pointer must reference readable, aligned, initialized runtime storage.
/// The returned pointer remains valid only while the runtime slot remains allocated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_runtime_context(
    runtime: *const TaskRuntime,
    task_id: u64,
) -> *const X64TaskContext {
    let Some(runtime) = (unsafe { runtime_ref(runtime) }) else {
        return ptr::null();
    };
    if !validate(runtime) {
        return ptr::null();
    }
    let Some(index) = runtime.manager.tasks[..runtime.manager.capacity]
        .iter()
        .position(|task| task.id == task_id && task.state != TASK_FREE)
    else {
        return ptr::null();
    };
    if runtime.manager.tasks[index].state == TASK_ZOMBIE
        || !task_context_valid(&runtime.slots[index].context)
    {
        return ptr::null();
    }
    ptr::addr_of!(runtime.slots[index].context)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn c_layout_matches_runtime_abi() {
        assert_eq!(size_of::<KernelStack>(), 32);
        assert_eq!(size_of::<KernelStackBacking>(), 624);
        assert_eq!(size_of::<TaskRuntimeSlot>(), 1856);
        assert_eq!(offset_of!(TaskRuntimeSlot, context), 640);
        assert_eq!(offset_of!(TaskRuntimeSlot, execution_active), 1792);
        assert_eq!(offset_of!(TaskRuntime, slots), 576);
        assert_eq!(offset_of!(TaskRuntime, ranges), 59968);
        assert_eq!(size_of::<TaskRuntime>(), 60032);
    }
}
