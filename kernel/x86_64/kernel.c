#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"
#include "memory_map.h"

#define STARSTRUCK_KERNEL_PAGE_SIZE 4096ULL
#define STARSTRUCK_X64_LOWER_CANONICAL_LIMIT 0x0000800000000000ULL
#define STARSTRUCK_IDT_ENTRIES 256U

struct starstruck_idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attributes;
    uint16_t offset_middle;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed));

struct starstruck_idtr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static volatile struct starstruck_idt_entry starstruck_idt[STARSTRUCK_IDT_ENTRIES]
    __attribute__((aligned(16), section(".data"))) = {
        {0U, 0x08U, 0U, 0x8EU, 0U, 0U, 0U}
    };

extern void starstruck_isr_default(void);
extern void (*starstruck_isr_stub_table[32])(void);

static void debug_write(const char *text)
{
    while (*text != '\0') {
        __asm__ __volatile__("outb %0, %1" : : "a"(*text), "Nd"(0xE9));
        ++text;
    }
}

static void debug_write_hex_u64(uint64_t value)
{
    static const char digits[] = "0123456789ABCDEF";
    int shift;
    debug_write("0x");
    for (shift = 60; shift >= 0; shift -= 4) {
        char character = digits[(value >> (unsigned int)shift) & 0x0FU];
        __asm__ __volatile__("outb %0, %1" : : "a"(character), "Nd"(0xE9));
    }
}

static void debug_write_u64(uint64_t value)
{
    char digits[21];
    size_t count = 0U;
    do {
        digits[count++] = (char)('0' + (value % 10U));
        value /= 10U;
    } while (value != 0U && count < sizeof(digits));
    while (count > 0U) {
        char character = digits[--count];
        __asm__ __volatile__("outb %0, %1" : : "a"(character), "Nd"(0xE9));
    }
}

static __attribute__((noreturn)) void kernel_halt(void)
{
    __asm__ __volatile__("cli");
    for (;;) __asm__ __volatile__("hlt");
}

static __attribute__((noreturn)) void kernel_panic(const char *message)
{
    debug_write("STARSTRUCKOS: PANIC: ");
    debug_write(message);
    debug_write("\r\n");
    kernel_halt();
}

static void idt_set_gate(size_t vector, uintptr_t handler)
{
    volatile struct starstruck_idt_entry *entry = &starstruck_idt[vector];
    entry->offset_low = (uint16_t)(handler & 0xFFFFU);
    entry->selector = 0x08U;
    entry->ist = 0U;
    entry->type_attributes = 0x8EU;
    entry->offset_middle = (uint16_t)((handler >> 16) & 0xFFFFU);
    entry->offset_high = (uint32_t)(handler >> 32);
    entry->reserved = 0U;
}

static void install_idt(void)
{
    uintptr_t fallback = (uintptr_t)&starstruck_isr_default;
    size_t i;
    struct starstruck_idtr idtr;

    for (i = 0U; i < STARSTRUCK_IDT_ENTRIES; ++i)
        idt_set_gate(i, fallback);

    for (i = 0U; i < 32U; ++i)
        idt_set_gate(i, (uintptr_t)starstruck_isr_stub_table[i]);

    idtr.limit = (uint16_t)(sizeof(starstruck_idt) - 1U);
    idtr.base = (uint64_t)(uintptr_t)&starstruck_idt[0];
    __asm__ __volatile__("lidt %0" : : "m"(idtr) : "memory");
}

__attribute__((noreturn))
void starstruck_exception_report(uint64_t vector, uint64_t error_code, uint64_t instruction_pointer)
{
    debug_write("STARSTRUCKOS: EXCEPTION vector=");
    debug_write_u64(vector);
    debug_write(" error=");
    debug_write_u64(error_code);
    debug_write(" rip=");
    debug_write_hex_u64(instruction_pointer);
    debug_write("\r\nSTARSTRUCKOS: halted after exception\r\n");
    kernel_halt();
}

static int validate_boot_information(
    const struct starstruck_boot_info *info,
    uint64_t *usable_pages_out)
{
    const struct starstruck_memory_map_entry *entries;
    uint64_t kernel_end, map_bytes, map_end, usable_pages = 0U;
    uint64_t previous_end = 0U;
    uint32_t i;

    if (info == NULL || usable_pages_out == NULL) return 0;
    if ((uint64_t)(uintptr_t)info >= STARSTRUCK_X64_LOWER_CANONICAL_LIMIT)
        return 0;
    if (info->version != STARSTRUCK_BOOT_INFO_VERSION ||
        info->structure_size < sizeof(*info))
        return 0;
    if ((info->flags & STARSTRUCK_BOOT_FLAG_UEFI) == 0U ||
        info->boot_mode != (uint32_t)STARSTRUCK_BOOT_MODE_UEFI)
        return 0;

    if (info->kernel_physical_base == 0U ||
        (info->kernel_physical_base % STARSTRUCK_KERNEL_PAGE_SIZE) != 0U ||
        info->kernel_size == 0U ||
        (info->kernel_size % STARSTRUCK_KERNEL_PAGE_SIZE) != 0U ||
        info->kernel_size > UINT64_MAX - info->kernel_physical_base)
        return 0;
    kernel_end = info->kernel_physical_base + info->kernel_size;
    if (kernel_end > STARSTRUCK_X64_LOWER_CANONICAL_LIMIT ||
        info->kernel_entry < info->kernel_physical_base ||
        info->kernel_entry >= kernel_end)
        return 0;

    if (info->memory_map_physical_address == 0U ||
        (info->memory_map_physical_address % STARSTRUCK_KERNEL_PAGE_SIZE) != 0U ||
        info->memory_map_entry_size != sizeof(struct starstruck_memory_map_entry) ||
        info->memory_map_entry_count == 0U ||
        info->memory_map_entry_count > STARSTRUCK_MEMORY_MAP_MAX_ENTRIES)
        return 0;
    if ((uint64_t)info->memory_map_entry_count >
        UINT64_MAX / info->memory_map_entry_size)
        return 0;
    map_bytes = (uint64_t)info->memory_map_entry_count * info->memory_map_entry_size;
    if (map_bytes > UINT64_MAX - info->memory_map_physical_address)
        return 0;
    map_end = info->memory_map_physical_address + map_bytes;
    if (map_end > STARSTRUCK_X64_LOWER_CANONICAL_LIMIT)
        return 0;

    entries = (const struct starstruck_memory_map_entry *)(uintptr_t)
        info->memory_map_physical_address;
    for (i = 0U; i < info->memory_map_entry_count; ++i) {
        const struct starstruck_memory_map_entry *entry = &entries[i];
        uint64_t bytes, end;

        if (entry->physical_base >= STARSTRUCK_X64_LOWER_CANONICAL_LIMIT ||
            (entry->physical_base % STARSTRUCK_KERNEL_PAGE_SIZE) != 0U ||
            entry->page_count == 0U ||
            entry->page_count > UINT64_MAX / STARSTRUCK_KERNEL_PAGE_SIZE)
            return 0;
        bytes = entry->page_count * STARSTRUCK_KERNEL_PAGE_SIZE;
        if (bytes > UINT64_MAX - entry->physical_base) return 0;
        end = entry->physical_base + bytes;
        if (end > STARSTRUCK_X64_LOWER_CANONICAL_LIMIT ||
            (i != 0U && entry->physical_base < previous_end))
            return 0;
        if (entry->type < (uint32_t)STARSTRUCK_MEMORY_USABLE ||
            entry->type > (uint32_t)STARSTRUCK_MEMORY_FRAMEBUFFER)
            return 0;
        if (entry->type == (uint32_t)STARSTRUCK_MEMORY_USABLE) {
            if (entry->page_count > UINT64_MAX - usable_pages) return 0;
            usable_pages += entry->page_count;
        }
        previous_end = end;
    }

    *usable_pages_out = usable_pages;
    return 1;
}

__attribute__((noreturn))
void starstruck_kernel_main(struct starstruck_boot_info *info)
{
    uint64_t usable_pages = 0U;

    install_idt();
    if (!validate_boot_information(info, &usable_pages))
        kernel_panic("invalid boot-information or memory-map structure");

    debug_write("STARSTRUCKOS: boot-info v2 validated\r\n");
    debug_write("STARSTRUCKOS: usable memory MiB: ");
    debug_write_u64(usable_pages / 256U);
    debug_write("\r\n");
    debug_write("STARSTRUCKOS: kernel online\r\n");

    /* Exercise the installed vector-3 gate and exception reporting path. */
    __asm__ __volatile__("int3");
    kernel_halt();
}
