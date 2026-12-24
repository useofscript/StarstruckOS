#![no_std]

pub mod account_names;
pub mod audio;
pub mod channel;
pub mod drivers;
pub mod ffi;
pub mod fyxa_grants;
pub mod handle_table;
pub mod kernel_stack;
pub mod kernel_stack_backing;
pub mod program_limits;
pub mod repair_journal;
pub mod repair_plan;
pub mod sentinel_findings;
pub mod setup_ffi;
pub mod setup_flow;
pub mod setup_state;
pub mod storage;
pub mod syscall_args;
pub mod task_context;
pub mod task_manager;
pub mod task_runtime;
pub mod update_settings;
pub mod virtio;
pub mod virtual_range;
pub mod wraith_ffi;
pub mod wraith_hooks;
pub mod wraith_service;
pub mod xstate;

#[cfg(not(test))]
#[panic_handler]
fn panic(_info: &core::panic::PanicInfo<'_>) -> ! {
    loop {
        // SAFETY: A panic is terminal for this freestanding kernel library.
        unsafe {
            core::arch::asm!("cli", "hlt", options(nomem, nostack));
        }
    }
}
