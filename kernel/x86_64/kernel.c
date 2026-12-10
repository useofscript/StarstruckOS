#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"
#include "memory_map.h"
#include "pmm.h"
#include "pmm_boot.h"
#include "tss.h"
#include "vmm.h"
#include "virtual_range.h"
#include "heap_memory.h"
#include "interrupts.h"
#include "keyboard.h"
#include "ps2.h"
#include "ps2_mouse.h"
#include "mouse.h"
#include "pointer.h"
#include "terminal.h"
#include "event_loop.h"
#include "desktop_layout.h"
#include "framebuffer.h"
#include "renderer2d.h"

#define STARSTRUCK_KERNEL_PAGE_SIZE 4096ULL
#define STARSTRUCK_X64_LOWER_CANONICAL_LIMIT 0x0000800000000000ULL
#define STARSTRUCK_IDT_ENTRIES 256U
#define STARSTRUCK_IST_STACK_SIZE (16U * 1024U)
#define STARSTRUCK_TSS_SELECTOR 0x18U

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

struct starstruck_gdtr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static uint64_t starstruck_gdt[5]
    __attribute__((aligned(16), section(".data")));
static struct starstruck_x64_tss starstruck_tss
    __attribute__((aligned(16), section(".data")));
static uint8_t starstruck_double_fault_stack[STARSTRUCK_IST_STACK_SIZE]
    __attribute__((aligned(4096), section(".bss")));

extern void starstruck_ist_test_stub(void);

static struct starstruck_pmm starstruck_physical_memory;
static struct starstruck_vmm starstruck_virtual_memory;
static struct starstruck_vrange_allocator starstruck_heap_virtual_ranges;
static struct starstruck_heap_memory starstruck_kernel_heap_memory;
static uint8_t starstruck_runtime_page_tables[STARSTRUCK_VMM_MAX_TABLE_PAGES * STARSTRUCK_VMM_PAGE_SIZE]
    __attribute__((aligned(4096), section(".bss")));

static volatile uint64_t starstruck_timer_ticks;
static volatile uint64_t starstruck_unexpected_irq_count;
static struct starstruck_keyboard starstruck_keyboard_state;
static struct starstruck_ps2_controller starstruck_ps2_state;
static struct starstruck_ps2_mouse_controller starstruck_ps2_mouse_state;
static struct starstruck_ps2_mouse starstruck_mouse_decoder;
static struct starstruck_pointer_queue starstruck_pointer_events;
static struct starstruck_pointer_state starstruck_pointer;
static struct starstruck_tty starstruck_terminal;
static struct starstruck_event_loop starstruck_event_loop_state;
static struct starstruck_desktop_layout starstruck_desktop_layout_state;
static struct starstruck_renderer2d starstruck_desktop_renderer;
static uint8_t starstruck_renderer_ready;
static uint8_t starstruck_desktop_layout_ready;
static uint8_t starstruck_keyboard_ready;
static uint8_t starstruck_mouse_ready;
static uint8_t starstruck_cursor_drawn;
static int32_t starstruck_cursor_x;
static int32_t starstruck_cursor_y;
static uint32_t starstruck_cursor_background[13U * 19U];

static volatile struct starstruck_idt_entry starstruck_idt[STARSTRUCK_IDT_ENTRIES]
    __attribute__((aligned(16), section(".data"))) = {
        {0U, 0x08U, 0U, 0x8EU, 0U, 0U, 0U}
    };

extern void starstruck_isr_default(void);
extern void (*starstruck_isr_stub_table[32])(void);
extern void (*starstruck_irq_stub_table[16])(void);

static __attribute__((noreturn)) void kernel_panic(const char *message);
static void debug_write(const char *text);

static inline uint8_t port_in8(uint16_t port)
{
    uint8_t value;
    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void port_out8(uint16_t port, uint8_t value)
{
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static int ps2_read_status(void *context, uint8_t *value)
{
    (void)context;
    if (value == 0) return 0;
    *value = port_in8(0x64U);
    return 1;
}

static int ps2_read_data(void *context, uint8_t *value)
{
    (void)context;
    if (value == 0) return 0;
    *value = port_in8(0x60U);
    return 1;
}

static int ps2_write_command(void *context, uint8_t value)
{
    (void)context;
    port_out8(0x64U, value);
    return 1;
}

static int ps2_write_data(void *context, uint8_t value)
{
    (void)context;
    port_out8(0x60U, value);
    return 1;
}

static void io_wait(void)
{
    port_out8(0x80U, 0U);
}

static void pic_remap_and_mask(void)
{
    __asm__ __volatile__("cli");
    port_out8(0x20U, 0x11U);
    io_wait();
    port_out8(0xA0U, 0x11U);
    io_wait();
    port_out8(0x21U, 0x20U);
    io_wait();
    port_out8(0xA1U, 0x28U);
    io_wait();
    port_out8(0x21U, 0x04U);
    io_wait();
    port_out8(0xA1U, 0x02U);
    io_wait();
    port_out8(0x21U, 0x01U);
    io_wait();
    port_out8(0xA1U, 0x01U);
    io_wait();
    /* Keep every legacy IRQ masked until its handler is installed. */
    port_out8(0x21U, 0xFFU);
    port_out8(0xA1U, 0xFFU);
}

static void pic_set_masks(uint8_t master_mask, uint8_t slave_mask)
{
    port_out8(0x21U, master_mask);
    port_out8(0xA1U, slave_mask);
}

static void pit_start(uint32_t frequency_hz)
{
    uint16_t divisor;
    if (!starstruck_pit_compute_divisor(frequency_hz, &divisor))
        kernel_panic("invalid PIT frequency");
    /* Channel 0, low byte then high byte, square-wave mode, binary divisor. */
    port_out8(0x43U, 0x36U);
    port_out8(0x40U, (uint8_t)(divisor & 0xFFU));
    port_out8(0x40U, (uint8_t)(divisor >> 8));
}

void starstruck_irq_dispatch(uint64_t vector)
{
    if (vector == 0x20U) {
        ++starstruck_timer_ticks;
    } else if (vector == 0x21U) {
        uint8_t status = port_in8(0x64U);
        if ((status & 0x01U) != 0U) {
            uint8_t scancode = port_in8(0x60U);
            if ((status & 0xC0U) == 0U)
                (void)starstruck_keyboard_enqueue(&starstruck_keyboard_state, scancode);
        }
    } else if (vector == 0x2CU) {
        uint8_t status = port_in8(0x64U);
        if ((status & 0x21U) == 0x21U && (status & 0xC0U) == 0U) {
            uint8_t value = port_in8(0x60U);
            struct starstruck_mouse_event event;
            if (starstruck_mouse_feed(
                    &starstruck_mouse_decoder, value, &event))
                (void)starstruck_pointer_queue_push(
                    &starstruck_pointer_events, &event);
        }
    } else {
        ++starstruck_unexpected_irq_count;
    }

    /* Acknowledge the slave first for cascaded IRQs, then the master. */
    if (vector >= 0x28U && vector <= 0x2FU)
        port_out8(0xA0U, 0x20U);
    if (vector >= 0x20U && vector <= 0x2FU)
        port_out8(0x20U, 0x20U);
}

static void test_ps2_keyboard_controller(void)
{
    const struct starstruck_ps2_io io = {
        0, ps2_read_status, ps2_read_data, ps2_write_command, ps2_write_data
    };

    starstruck_keyboard_init(&starstruck_keyboard_state);
    starstruck_mouse_init(&starstruck_mouse_decoder);
    starstruck_pointer_queue_init(&starstruck_pointer_events);
    starstruck_keyboard_ready = (uint8_t)starstruck_ps2_initialize_keyboard(
        &io, &starstruck_ps2_state);
    if (starstruck_keyboard_ready != 0U) {
        debug_write("STARSTRUCKOS: PS/2 controller and keyboard configured; scanning deferred\r\n");
    } else {
        debug_write("STARSTRUCKOS: PS/2 controller unavailable; keyboard remains disabled\r\n");
    }
    starstruck_mouse_ready = (uint8_t)starstruck_ps2_initialize_mouse(
        &io, &starstruck_ps2_mouse_state);
    if (starstruck_mouse_ready != 0U) {
        debug_write("STARSTRUCKOS: PS/2 standard mouse configured; scanning and IRQ12 deferred\r\n");
    } else {
        debug_write("STARSTRUCKOS: PS/2 auxiliary mouse unavailable; IRQ12 remains masked\r\n");
    }
    debug_write("STARSTRUCKOS: PS/2 keyboard and mouse probes completed\r\n");
}

static void test_legacy_timer_interrupt(void)
{
    uint64_t spin;

    pic_remap_and_mask();
    pit_start(100U);
    starstruck_timer_ticks = 0U;
    starstruck_unexpected_irq_count = 0U;

    /* Unmask only IRQ0; all other legacy IRQ lines remain disabled. */
    pic_set_masks(0xFEU, 0xFFU);
    __asm__ __volatile__("sti" : : : "memory");
    for (spin = 0U; spin < 50000000ULL && starstruck_timer_ticks < 3U; ++spin)
        __asm__ __volatile__("pause");
    __asm__ __volatile__("cli" : : : "memory");
    pic_set_masks(0xFFU, 0xFFU);

    if (starstruck_timer_ticks < 3U || starstruck_unexpected_irq_count != 0U)
        kernel_panic("PIT interrupt delivery test failed");

    debug_write("STARSTRUCKOS: legacy PIC remapped; IRQ0 timer delivered and acknowledged\r\n");
}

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

static void idt_set_gate(size_t vector, uintptr_t handler, uint8_t ist_index)
{
    volatile struct starstruck_idt_entry *entry = &starstruck_idt[vector];
    entry->offset_low = (uint16_t)(handler & 0xFFFFU);
    entry->selector = 0x08U;
    entry->ist = (uint8_t)(ist_index & 0x07U);
    entry->type_attributes = 0x8EU;
    entry->offset_middle = (uint16_t)((handler >> 16) & 0xFFFFU);
    entry->offset_high = (uint32_t)(handler >> 32);
    entry->reserved = 0U;
}

static int install_tss(void)
{
    struct starstruck_gdtr gdtr;
    uint16_t task_register = 0U;
    uint64_t stack_base = (uint64_t)(uintptr_t)&starstruck_double_fault_stack[0];

    if (!starstruck_tss_configure_ist1(
            &starstruck_tss, stack_base, sizeof(starstruck_double_fault_stack)))
        return 0;

    /* Flat long-mode code/data descriptors retain the transition selectors. */
    starstruck_gdt[0] = 0U;
    starstruck_gdt[1] = 0x00AF9A000000FFFFULL;
    starstruck_gdt[2] = 0x00CF92000000FFFFULL;
    if (!starstruck_tss_encode_descriptor(
            (uint64_t)(uintptr_t)&starstruck_tss,
            (uint32_t)(sizeof(starstruck_tss) - 1U),
            &starstruck_gdt[3], &starstruck_gdt[4]))
        return 0;

    gdtr.limit = (uint16_t)(sizeof(starstruck_gdt) - 1U);
    gdtr.base = (uint64_t)(uintptr_t)&starstruck_gdt[0];

    __asm__ __volatile__(
        "lgdt (%0)\n"
        "pushq $0x08\n"
        "leaq 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        "1:\n"
        "movw $0x10, %%ax\n"
        "movw %%ax, %%ds\n"
        "movw %%ax, %%es\n"
        "movw %%ax, %%ss\n"
        "movw $0x18, %%ax\n"
        "ltr %%ax\n"
        :
        : "r"(&gdtr)
        : "rax", "memory");

    __asm__ __volatile__("str %0" : "=rm"(task_register));
    return task_register == STARSTRUCK_TSS_SELECTOR;
}

static void install_idt(void)
{
    uintptr_t fallback = (uintptr_t)&starstruck_isr_default;
    size_t i;
    struct starstruck_idtr idtr;

    for (i = 0U; i < STARSTRUCK_IDT_ENTRIES; ++i)
        idt_set_gate(i, fallback, 0U);

    for (i = 0U; i < 32U; ++i)
        idt_set_gate(i, (uintptr_t)starstruck_isr_stub_table[i], 0U);
    for (i = 0U; i < 16U; ++i)
        idt_set_gate(0x20U + i, (uintptr_t)starstruck_irq_stub_table[i], 0U);

    /* Vector 8 is the real double-fault gate; 0x81 safely probes the same IST. */
    idt_set_gate(8U, (uintptr_t)starstruck_isr_stub_table[8], 1U);
    idt_set_gate(0x81U, (uintptr_t)&starstruck_ist_test_stub, 1U);

    idtr.limit = (uint16_t)(sizeof(starstruck_idt) - 1U);
    idtr.base = (uint64_t)(uintptr_t)&starstruck_idt[0];
    __asm__ __volatile__("lidt %0" : : "m"(idtr) : "memory");
}

int starstruck_exception_report(
    uint64_t vector,
    uint64_t error_code,
    uint64_t instruction_pointer)
{
    debug_write("STARSTRUCKOS: EXCEPTION vector=");
    debug_write_u64(vector);
    debug_write(" error=");
    debug_write_u64(error_code);
    debug_write(" rip=");
    debug_write_hex_u64(instruction_pointer);
    debug_write("\r\n");

    /* #BP is a trap: after logging it is safe to resume at the saved RIP. */
    if (vector == 3U)
        return 1;

    debug_write("STARSTRUCKOS: halted after exception\r\n");
    kernel_halt();
}

void starstruck_ist_test_report(uint64_t entry_stack_pointer)
{
    uint64_t stack_base = (uint64_t)(uintptr_t)&starstruck_double_fault_stack[0];
    uint64_t stack_top = stack_base + sizeof(starstruck_double_fault_stack);

    if (entry_stack_pointer < stack_base || entry_stack_pointer >= stack_top)
        kernel_panic("IST1 stack switch failed");

    debug_write("STARSTRUCKOS: TSS loaded; double-fault IST1 stack active\r\n");
    debug_write("STARSTRUCKOS: IST1 synthetic probe passed\r\n");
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

    if ((info->flags & STARSTRUCK_BOOT_FLAG_FRAMEBUFFER) != 0U) {
        struct starstruck_framebuffer_mapping framebuffer_mapping;
        if (!starstruck_framebuffer_validate(&info->framebuffer) ||
            !starstruck_framebuffer_mapping_range(
                &info->framebuffer, &framebuffer_mapping))
            return 0;
    } else {
        const struct starstruck_framebuffer_info empty_framebuffer = {0};
        const uint8_t *fb = (const uint8_t *)&info->framebuffer;
        const uint8_t *empty = (const uint8_t *)&empty_framebuffer;
        size_t fb_index;
        for (fb_index = 0U; fb_index < sizeof(info->framebuffer); ++fb_index)
            if (fb[fb_index] != empty[fb_index]) return 0;
    }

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


static void test_physical_allocator_runtime(void)
{
    uint64_t initial_free = starstruck_physical_memory.free_pages;
    uint64_t first_page;
    uint64_t second_page;

    if (!starstruck_pmm_validate(&starstruck_physical_memory) ||
        !starstruck_pmm_alloc_page(&starstruck_physical_memory, &first_page) ||
        !starstruck_pmm_alloc_page(&starstruck_physical_memory, &second_page) ||
        first_page == second_page ||
        !starstruck_pmm_validate(&starstruck_physical_memory))
        kernel_panic("physical allocator runtime allocation test failed");

    if (!starstruck_pmm_free_page(&starstruck_physical_memory, second_page) ||
        !starstruck_pmm_free_page(&starstruck_physical_memory, first_page) ||
        !starstruck_pmm_validate(&starstruck_physical_memory) ||
        starstruck_physical_memory.free_pages != initial_free ||
        starstruck_physical_memory.allocated_pages != 0U)
        kernel_panic("physical allocator runtime free test failed");

    debug_write("STARSTRUCKOS: physical allocator invariants and allocate/free test passed\r\n");
}


static void test_virtual_memory_runtime(void)
{
    uint64_t cr3;
    uint64_t root_physical;
    uint64_t page;
    size_t i;

    __asm__ __volatile__("mov %%cr3, %0" : "=r"(cr3));
    root_physical = cr3 & 0x000ffffffffff000ULL;
    if (!starstruck_vmm_init(
            &starstruck_virtual_memory,
            root_physical,
            (uint64_t *)(uintptr_t)root_physical,
            (uint64_t)(uintptr_t)&starstruck_runtime_page_tables[0],
            &starstruck_runtime_page_tables[0],
            STARSTRUCK_VMM_MAX_TABLE_PAGES))
        kernel_panic("unable to initialize runtime identity mapper");

    if (!starstruck_vmm_alloc_zeroed_page_at(
            &starstruck_virtual_memory,
            &starstruck_physical_memory,
            STARSTRUCK_VMM_TEST_VIRTUAL_ADDRESS,
            &page))
        kernel_panic("unable to allocate and map a zeroed virtual page");

    for (i = 0U; i < STARSTRUCK_VMM_PAGE_SIZE; ++i) {
        if (((volatile uint8_t *)(uintptr_t)STARSTRUCK_VMM_TEST_VIRTUAL_ADDRESS)[i] != 0U)
            kernel_panic("allocated virtual page was not zero initialized");
    }
    ((volatile uint8_t *)(uintptr_t)STARSTRUCK_VMM_TEST_VIRTUAL_ADDRESS)[0] = 0xA5U;

    if (!starstruck_vmm_free_page_at(
            &starstruck_virtual_memory,
            &starstruck_physical_memory,
            page,
            STARSTRUCK_VMM_TEST_VIRTUAL_ADDRESS) ||
        starstruck_pmm_page_is_allocated(&starstruck_physical_memory, page) ||
        !starstruck_pmm_validate(&starstruck_physical_memory))
        kernel_panic("unable to unmap and release runtime page");

    debug_write("STARSTRUCKOS: non-identity virtual page mapped, zeroed, unmapped and freed\r\n");
}

static void render_boot_splash(const struct starstruck_boot_info *info)
{
    struct starstruck_framebuffer_mapping mapping;
    struct starstruck_renderer2d *renderer = &starstruck_desktop_renderer;

    starstruck_renderer_ready = 0U;
    if ((info->flags & STARSTRUCK_BOOT_FLAG_FRAMEBUFFER) == 0U) {
        debug_write("STARSTRUCKOS: no GOP framebuffer; display renderer skipped\r\n");
        return;
    }
    if (!starstruck_framebuffer_mapping_range(&info->framebuffer, &mapping) ||
        !starstruck_renderer2d_init(
            renderer,
            (volatile void *)(uintptr_t)info->framebuffer.physical_base,
            mapping.byte_size,
            &info->framebuffer))
        kernel_panic("unable to initialize mapped GOP framebuffer renderer");

    starstruck_renderer2d_boot_splash(renderer);
    starstruck_renderer_ready = 1U;
    debug_write("STARSTRUCKOS: first Aero-style framebuffer screen rendered\r\n");
}

static void test_kernel_heap_runtime(void)
{
    const uint64_t heap_window_base = 0x0000600000000000ULL;
    const uint64_t heap_window_size = 16ULL * 1024ULL * 1024ULL;
    const size_t heap_arena_size = 64U * 1024U;
    uint8_t *first;
    uint8_t *zeroed;
    size_t i;

    if (!starstruck_vrange_init(
            &starstruck_heap_virtual_ranges,
            heap_window_base,
            heap_window_size))
        kernel_panic("unable to initialize kernel heap virtual window");

    if (!starstruck_heap_memory_init(
            &starstruck_kernel_heap_memory,
            &starstruck_heap_virtual_ranges,
            &starstruck_virtual_memory,
            &starstruck_physical_memory,
            heap_arena_size))
        kernel_panic("unable to reserve and back kernel heap arena");

    if (!starstruck_heap_memory_validate(
            &starstruck_kernel_heap_memory,
            &starstruck_heap_virtual_ranges,
            &starstruck_physical_memory))
        kernel_panic("kernel heap backing validation failed");

    first = (uint8_t *)starstruck_kmalloc(
        &starstruck_kernel_heap_memory.heap, 257U);
    zeroed = (uint8_t *)starstruck_kcalloc(
        &starstruck_kernel_heap_memory.heap, 32U, 8U);
    if (first == NULL || zeroed == NULL)
        kernel_panic("kernel heap allocation failed");

    for (i = 0U; i < 257U; ++i)
        first[i] = (uint8_t)(i ^ 0x5AU);
    for (i = 0U; i < 256U; ++i) {
        if (zeroed[i] != 0U)
            kernel_panic("kernel heap calloc did not zero memory");
    }

    if (!starstruck_kfree(&starstruck_kernel_heap_memory.heap, zeroed) ||
        !starstruck_kfree(&starstruck_kernel_heap_memory.heap, first) ||
        !starstruck_heap_validate(&starstruck_kernel_heap_memory.heap) ||
        !starstruck_heap_memory_destroy(
            &starstruck_kernel_heap_memory,
            &starstruck_heap_virtual_ranges,
            &starstruck_virtual_memory,
            &starstruck_physical_memory) ||
        !starstruck_vrange_validate(&starstruck_heap_virtual_ranges) ||
        !starstruck_pmm_validate(&starstruck_physical_memory))
        kernel_panic("kernel heap free/release validation failed");

    debug_write("STARSTRUCKOS: PMM/VMM-backed kernel heap allocate, zero, free and release passed\r\n");
}

__attribute__((noreturn))
void starstruck_kernel_main(struct starstruck_boot_info *info)
{
    uint64_t usable_pages = 0U;

    if (!install_tss())
        kernel_panic("unable to install x86-64 TSS");
    install_idt();
    if (!validate_boot_information(info, &usable_pages))
        kernel_panic("invalid boot-information or memory-map structure");

    if (!starstruck_pmm_bootstrap(
            &starstruck_physical_memory,
            info,
            (const struct starstruck_memory_map_entry *)(uintptr_t)
                info->memory_map_physical_address))
        kernel_panic("physical page allocator rejected boot reservations");

    if ((info->flags & STARSTRUCK_BOOT_FLAG_FRAMEBUFFER) != 0U)
        debug_write("STARSTRUCKOS: GOP framebuffer handoff validated\r\n");

    test_physical_allocator_runtime();
    test_virtual_memory_runtime();
    render_boot_splash(info);
    test_kernel_heap_runtime();
    test_legacy_timer_interrupt();
    test_ps2_keyboard_controller();
    debug_write("STARSTRUCKOS: boot-info v2 validated\r\n");
    debug_write("STARSTRUCKOS: physical allocator initialized; managed pages: ");
    debug_write_u64(starstruck_physical_memory.managed_pages);
    debug_write("; free pages: ");
    debug_write_u64(starstruck_physical_memory.free_pages);
    debug_write("\r\n");
    debug_write("STARSTRUCKOS: usable memory MiB: ");
    debug_write_u64(usable_pages / 256U);
    debug_write("\r\n");
    debug_write("STARSTRUCKOS: kernel online\r\n");

    /* Exercise vector 3, then verify hardware switches to IST1 on vector 0x81. */
    __asm__ __volatile__("int3");
    __asm__ __volatile__("int $0x81");
    kernel_halt();
}
