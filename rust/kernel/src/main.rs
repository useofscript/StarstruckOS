#![no_std]
#![no_main]
#![deny(unsafe_op_in_unsafe_fn)]

use core::arch::asm;
use core::panic::PanicInfo;

/// Linker entry for the standalone x86-64 Rust kernel artifact.
///
/// This symbol is not connected to the current boot path yet. The existing
/// bootloader must not jump here until a validated stack and boot ABI exist.
#[unsafe(no_mangle)]
#[unsafe(link_section = ".text.entry")]
pub extern "C" fn _start() -> ! {
    starstruck_rust_kernel_entry()
}

/// Stable C ABI boundary for a future bootloader/kernel integration.
///
/// The initial implementation deliberately performs no hardware discovery,
/// memory allocation, or global initialization. It only proves that a
/// freestanding Rust kernel image can be built for the target architecture.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_kernel_entry() -> ! {
    halt_forever()
}

#[panic_handler]
fn panic(_info: &PanicInfo<'_>) -> ! {
    halt_forever()
}

#[inline(never)]
fn halt_forever() -> ! {
    loop {
        // SAFETY: This routine is only used as a terminal kernel halt path.
        // Interrupts are disabled before HLT, so ordinary maskable IRQs
        // cannot resume execution into an unknown state.
        unsafe {
            asm!("cli", "hlt", options(nomem, nostack));
        }
    }
}
