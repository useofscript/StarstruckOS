//! Fixed-capacity task lifecycle registry and round-robin ready-task selection.
//!
//! The public C layout and ABI remain stable. All state transitions and queue
//! selection are implemented here; callers serialize access on one CPU.

use core::mem::{offset_of, size_of};
use core::ptr;

pub const TASK_MAX_COUNT: usize = 32;
pub const TASK_INVALID_ID: u64 = 0;
pub const TASK_FREE: u32 = 0;
pub const TASK_READY: u32 = 1;
pub const TASK_RUNNING: u32 = 2;
pub const TASK_BLOCKED: u32 = 3;
pub const TASK_ZOMBIE: u32 = 4;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct Task {
    pub id: u64,
    // Use the raw C enum representation so malformed values can be rejected
    // without ever constructing an invalid Rust enum discriminant.
    pub state: u32,
}

#[repr(C)]
pub struct TaskManager {
    pub tasks: [Task; TASK_MAX_COUNT],
    pub capacity: usize,
    pub round_robin_cursor: usize,
    pub current_task_id: u64,
    pub next_task_id: u64,
}

const _: () = assert!(size_of::<Task>() == 16);
const _: () = assert!(offset_of!(Task, id) == 0);
const _: () = assert!(offset_of!(Task, state) == 8);
const _: () = assert!(size_of::<TaskManager>() == 544);
const _: () = assert!(offset_of!(TaskManager, capacity) == 512);
const _: () = assert!(offset_of!(TaskManager, round_robin_cursor) == 520);
const _: () = assert!(offset_of!(TaskManager, current_task_id) == 528);
const _: () = assert!(offset_of!(TaskManager, next_task_id) == 536);

fn validate(manager: &TaskManager) -> bool {
    if manager.capacity == 0
        || manager.capacity > TASK_MAX_COUNT
        || manager.round_robin_cursor >= manager.capacity
        || manager.next_task_id == TASK_INVALID_ID
    {
        return false;
    }

    let mut running_count = 0usize;
    let mut maximum_id = 0u64;
    for (index, task) in manager.tasks[..manager.capacity].iter().enumerate() {
        if task.state == TASK_FREE {
            if task.id != TASK_INVALID_ID {
                return false;
            }
            continue;
        }
        if task.id == TASK_INVALID_ID || !(TASK_READY..=TASK_ZOMBIE).contains(&task.state) {
            return false;
        }
        maximum_id = maximum_id.max(task.id);
        if task.state == TASK_RUNNING {
            running_count += 1;
            if task.id != manager.current_task_id {
                return false;
            }
        }
        if manager.tasks[index + 1..manager.capacity]
            .iter()
            .any(|later| later.state != TASK_FREE && later.id == task.id)
        {
            return false;
        }
    }

    (manager.current_task_id == TASK_INVALID_ID && running_count == 0
        || manager.current_task_id != TASK_INVALID_ID && running_count == 1)
        && manager.next_task_id > maximum_id
}

fn find_index(manager: &TaskManager, task_id: u64) -> Option<usize> {
    if task_id == TASK_INVALID_ID {
        return None;
    }
    manager.tasks[..manager.capacity]
        .iter()
        .position(|task| task.id == task_id && task.state != TASK_FREE)
}

unsafe fn manager_ref<'a>(manager: *const TaskManager) -> Option<&'a TaskManager> {
    if manager.is_null() || !(manager as usize).is_multiple_of(core::mem::align_of::<TaskManager>())
    {
        return None;
    }
    // SAFETY: The C ABI contract requires a readable manager object.
    Some(unsafe { &*manager })
}

unsafe fn manager_mut<'a>(manager: *mut TaskManager) -> Option<&'a mut TaskManager> {
    if manager.is_null() || !(manager as usize).is_multiple_of(core::mem::align_of::<TaskManager>())
    {
        return None;
    }
    // SAFETY: The C ABI contract requires an exclusively writable manager object.
    Some(unsafe { &mut *manager })
}

/// Initialize the fixed-capacity registry.
///
/// # Safety
/// A non-null manager pointer must reference writable, aligned storage for a `TaskManager`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_manager_init(
    manager: *mut TaskManager,
    capacity: usize,
) -> u32 {
    if capacity == 0 || capacity > TASK_MAX_COUNT {
        return 0;
    }
    let Some(manager) = (unsafe { manager_mut(manager) }) else {
        return 0;
    };
    // SAFETY: The caller provides a writable, correctly aligned manager.
    unsafe { ptr::write_bytes(manager, 0, 1) };
    manager.capacity = capacity;
    manager.round_robin_cursor = capacity - 1;
    manager.next_task_id = 1;
    1
}

/// Validate the registry's layout-independent lifecycle invariants.
///
/// # Safety
/// A non-null manager pointer must reference readable, aligned storage for a `TaskManager`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_manager_validate(manager: *const TaskManager) -> u32 {
    let Some(manager) = (unsafe { manager_ref(manager) }) else {
        return 0;
    };
    u32::from(validate(manager))
}

/// Allocate a monotonic task ID and mark its slot READY.
///
/// # Safety
/// The manager must be exclusively writable. `task_id_out` must reference a separate, writable, aligned `u64`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_create(
    manager: *mut TaskManager,
    task_id_out: *mut u64,
) -> u32 {
    if task_id_out.is_null() || !(task_id_out as usize).is_multiple_of(core::mem::align_of::<u64>())
    {
        return 0;
    }
    let task_id = {
        let Some(manager) = (unsafe { manager_mut(manager) }) else {
            return 0;
        };
        if !validate(manager)
            || manager.next_task_id == TASK_INVALID_ID
            || manager.next_task_id == u64::MAX
        {
            return 0;
        }

        let Some(index) = manager.tasks[..manager.capacity]
            .iter()
            .position(|task| task.state == TASK_FREE)
        else {
            return 0;
        };
        let task_id = manager.next_task_id;
        manager.tasks[index].id = task_id;
        manager.tasks[index].state = TASK_READY;
        manager.next_task_id += 1;
        task_id
    };
    // The manager borrow has ended before writing a caller-owned output.
    // SAFETY: The caller provides a writable, aligned output pointer.
    unsafe { task_id_out.write(task_id) };
    1
}

/// Select the next READY task in round-robin order, skipping excluded IDs.
///
/// # Safety
/// The manager must be exclusively writable. A nonzero exclusion count requires a readable array of that many IDs. The output must be a separate, writable, aligned `u64`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_schedule_next_excluding(
    manager: *mut TaskManager,
    excluded_task_ids: *const u64,
    excluded_count: usize,
    task_id_out: *mut u64,
) -> u32 {
    if task_id_out.is_null()
        || !(task_id_out as usize).is_multiple_of(core::mem::align_of::<u64>())
        || excluded_count > TASK_MAX_COUNT
        || (excluded_count != 0
            && (excluded_task_ids.is_null()
                || !(excluded_task_ids as usize).is_multiple_of(core::mem::align_of::<u64>())))
    {
        return 0;
    }
    // Copy exclusions before borrowing the manager mutably: callers may
    // legally pass IDs stored in memory adjacent to the manager.
    let mut excluded_copy = [TASK_INVALID_ID; TASK_MAX_COUNT];
    for (index, slot) in excluded_copy.iter_mut().take(excluded_count).enumerate() {
        // SAFETY: The caller guarantees an aligned array of excluded_count IDs.
        *slot = unsafe { excluded_task_ids.add(index).read() };
    }
    let selected_id = {
        let Some(manager) = (unsafe { manager_mut(manager) }) else {
            return 0;
        };
        if !validate(manager) || manager.current_task_id != TASK_INVALID_ID {
            return 0;
        }

        let mut selected_id = TASK_INVALID_ID;
        for step in 1..=manager.capacity {
            let index = (manager.round_robin_cursor + step) % manager.capacity;
            let task = &mut manager.tasks[index];
            if task.state == TASK_READY && !excluded_copy[..excluded_count].contains(&task.id) {
                task.state = TASK_RUNNING;
                manager.current_task_id = task.id;
                manager.round_robin_cursor = index;
                selected_id = task.id;
                break;
            }
        }
        selected_id
    };
    // The manager borrow has ended before writing a caller-owned output.
    // SAFETY: The caller provides a writable, aligned output pointer.
    unsafe { task_id_out.write(selected_id) };
    u32::from(selected_id != TASK_INVALID_ID)
}

/// Select the next READY task in round-robin order.
///
/// # Safety
/// The manager must be exclusively writable and the output must reference a separate, writable, aligned `u64`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_schedule_next(
    manager: *mut TaskManager,
    task_id_out: *mut u64,
) -> u32 {
    // SAFETY: This forwards the original C ABI pointers unchanged.
    unsafe { starstruck_rust_task_schedule_next_excluding(manager, ptr::null(), 0, task_id_out) }
}

unsafe fn transition_current(manager: *mut TaskManager, next_state: u32) -> u32 {
    if !matches!(next_state, TASK_READY | TASK_BLOCKED | TASK_ZOMBIE) {
        return 0;
    }
    let Some(manager) = (unsafe { manager_mut(manager) }) else {
        return 0;
    };
    if !validate(manager) || manager.current_task_id == TASK_INVALID_ID {
        return 0;
    }
    let Some(index) = find_index(manager, manager.current_task_id) else {
        return 0;
    };
    if manager.tasks[index].state != TASK_RUNNING {
        return 0;
    }
    manager.tasks[index].state = next_state;
    manager.current_task_id = TASK_INVALID_ID;
    1
}

/// Move the current RUNNING task back to READY.
///
/// # Safety
/// The manager pointer must reference an exclusively writable, valid `TaskManager`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_yield_current(manager: *mut TaskManager) -> u32 {
    // SAFETY: The caller supplies an exclusive manager pointer.
    unsafe { transition_current(manager, TASK_READY) }
}

/// Move the current RUNNING task to BLOCKED.
///
/// # Safety
/// The manager pointer must reference an exclusively writable, valid `TaskManager`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_block_current(manager: *mut TaskManager) -> u32 {
    // SAFETY: The caller supplies an exclusive manager pointer.
    unsafe { transition_current(manager, TASK_BLOCKED) }
}

/// Move the current RUNNING task to ZOMBIE.
///
/// # Safety
/// The manager pointer must reference an exclusively writable, valid `TaskManager`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_terminate_current(manager: *mut TaskManager) -> u32 {
    // SAFETY: The caller supplies an exclusive manager pointer.
    unsafe { transition_current(manager, TASK_ZOMBIE) }
}

/// Move a BLOCKED task to READY.
///
/// # Safety
/// The manager pointer must reference an exclusively writable, valid `TaskManager`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_wake(manager: *mut TaskManager, task_id: u64) -> u32 {
    let Some(manager) = (unsafe { manager_mut(manager) }) else {
        return 0;
    };
    if !validate(manager) {
        return 0;
    }
    let Some(index) = find_index(manager, task_id) else {
        return 0;
    };
    if manager.tasks[index].state != TASK_BLOCKED {
        return 0;
    }
    manager.tasks[index].state = TASK_READY;
    1
}

/// Mark a non-running READY or BLOCKED task as ZOMBIE.
///
/// # Safety
/// The manager pointer must reference an exclusively writable, valid `TaskManager`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_terminate(
    manager: *mut TaskManager,
    task_id: u64,
) -> u32 {
    let Some(manager) = (unsafe { manager_mut(manager) }) else {
        return 0;
    };
    if !validate(manager) {
        return 0;
    }
    let Some(index) = find_index(manager, task_id) else {
        return 0;
    };
    if manager.tasks[index].state != TASK_READY && manager.tasks[index].state != TASK_BLOCKED {
        return 0;
    }
    manager.tasks[index].state = TASK_ZOMBIE;
    1
}

/// Release a ZOMBIE task's registry slot.
///
/// # Safety
/// The manager pointer must reference an exclusively writable, valid `TaskManager`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_reap(manager: *mut TaskManager, task_id: u64) -> u32 {
    let Some(manager) = (unsafe { manager_mut(manager) }) else {
        return 0;
    };
    if !validate(manager) || manager.current_task_id == task_id {
        return 0;
    }
    let Some(index) = find_index(manager, task_id) else {
        return 0;
    };
    if manager.tasks[index].state != TASK_ZOMBIE {
        return 0;
    }
    manager.tasks[index] = Task::default();
    1
}

/// Find a registered task without changing lifecycle state.
///
/// # Safety
/// A non-null manager pointer must reference readable, aligned storage for a `TaskManager`. The returned pointer is valid only while that manager remains alive and unmodified.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_task_find(
    manager: *const TaskManager,
    task_id: u64,
) -> *const Task {
    let Some(manager) = (unsafe { manager_ref(manager) }) else {
        return ptr::null();
    };
    if !validate(manager) {
        return ptr::null();
    }
    find_index(manager, task_id)
        .map(|index| ptr::addr_of!(manager.tasks[index]))
        .unwrap_or(ptr::null())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn c_layout_matches_fixed_capacity_contract() {
        assert_eq!(size_of::<Task>(), 16);
        assert_eq!(size_of::<TaskManager>(), 544);
        assert_eq!(offset_of!(TaskManager, capacity), 512);
    }

    #[test]
    fn excluded_round_robin_selection_preserves_cursor_when_no_candidate() {
        let mut manager = TaskManager {
            tasks: [Task::default(); TASK_MAX_COUNT],
            capacity: 3,
            round_robin_cursor: 2,
            current_task_id: TASK_INVALID_ID,
            next_task_id: 4,
        };
        manager.tasks[0] = Task {
            id: 1,
            state: TASK_READY,
        };
        manager.tasks[1] = Task {
            id: 2,
            state: TASK_READY,
        };
        manager.tasks[2] = Task {
            id: 3,
            state: TASK_READY,
        };
        let excluded = [1, 2, 3];
        let mut selected = 99;
        // SAFETY: Both pointers refer to valid local values.
        assert_eq!(
            unsafe {
                starstruck_rust_task_schedule_next_excluding(
                    &mut manager,
                    excluded.as_ptr(),
                    excluded.len(),
                    &mut selected,
                )
            },
            0
        );
        assert_eq!(selected, TASK_INVALID_ID);
        assert_eq!(manager.round_robin_cursor, 2);
        assert!(validate(&manager));
    }

    #[test]
    fn rejects_corrupt_state_without_constructing_invalid_enum() {
        let mut manager = TaskManager {
            tasks: [Task::default(); TASK_MAX_COUNT],
            capacity: 1,
            round_robin_cursor: 0,
            current_task_id: TASK_INVALID_ID,
            next_task_id: 2,
        };
        manager.tasks[0] = Task {
            id: 1,
            state: u32::MAX,
        };
        assert!(!validate(&manager));
    }
}
