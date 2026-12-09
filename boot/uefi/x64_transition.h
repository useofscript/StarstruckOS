#ifndef STARSTRUCK_X64_TRANSITION_H
#define STARSTRUCK_X64_TRANSITION_H

#include <stdint.h>

/*
 * Non-returning x86-64 handoff primitive.
 *
 * Called with the System V AMD64 C ABI from the UEFI application's C runtime:
 *   RDI = physical address of the validated PML4 root
 *   RSI = 16-byte-aligned top of the reserved kernel stack
 *   RDX = identity-mapped kernel entry point
 *   RCX = identity-mapped boot-information structure
 *
 * The kernel entry receives the boot-information pointer in RDI and an
 * aligned RSP. Interrupts are disabled, a private flat GDT is loaded, EFER.NXE
 * and CR0.WP are enabled, PAE is set, and CR3 is loaded before the jump.
 *
 * Preconditions: firmware services have already been exited successfully;
 * the root, transition code/data, GDT, stack, entry point, and boot-info
 * structure are all present in the new address space; and the CPU supports NX.
 * This primitive must never be called while firmware services are still in use.
 */
#if defined(__GNUC__)
__attribute__((noreturn))
#endif
void starstruck_x64_enter_kernel(
    uint64_t page_table_root,
    uint64_t stack_top,
    uint64_t entry_point,
    uint64_t boot_info);

#endif
