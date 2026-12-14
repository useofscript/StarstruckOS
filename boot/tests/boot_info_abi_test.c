#include <stddef.h>
#include "boot_info.h"

_Static_assert(sizeof(struct starstruck_memory_map_entry) == 24,
               "memory map entry ABI size changed");
_Static_assert(sizeof(struct starstruck_framebuffer_info) == 48,
               "framebuffer ABI size changed");
_Static_assert(offsetof(struct starstruck_boot_info, kernel_physical_base) == 16,
               "kernel fields moved");
_Static_assert(offsetof(struct starstruck_boot_info, memory_map_physical_address) == 40,
               "memory map fields moved");
_Static_assert(offsetof(struct starstruck_boot_info, framebuffer) == 56,
               "framebuffer field moved");
_Static_assert(offsetof(struct starstruck_boot_info, acpi_rsdp_physical_address) == 104,
               "firmware table fields moved");
_Static_assert(offsetof(struct starstruck_boot_info, recovery_info_physical_address) == 168,
               "recovery pointer moved");
_Static_assert(offsetof(struct starstruck_boot_info, frame_metadata_physical_base) == 184,
               "frame metadata fields moved");
_Static_assert(offsetof(struct starstruck_boot_info, kernel_stack_physical_base) == 208,
               "kernel stack fields moved");
_Static_assert(sizeof(struct starstruck_boot_info) == 224,
               "boot info ABI size changed");
_Static_assert(offsetof(struct starstruck_recovery_info,
                        crash_record_physical_address) == 24,
               "crash record fields moved");
_Static_assert(sizeof(struct starstruck_recovery_info) == 56,
               "recovery info ABI size changed");

int main(void)
{
    return STARSTRUCK_BOOT_INFO_VERSION == 5u &&
           STARSTRUCK_BOOT_FRAME_METADATA_RECORD_SIZE == 4u &&
           STARSTRUCK_RECOVERY_INFO_VERSION == 1u ? 0 : 1;
}
