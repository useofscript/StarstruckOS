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
_Static_assert(sizeof(struct starstruck_boot_info) == 168,
               "boot info ABI size changed");

int main(void)
{
    return STARSTRUCK_BOOT_INFO_VERSION == 1u ? 0 : 1;
}
