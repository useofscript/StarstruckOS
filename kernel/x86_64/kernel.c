#include <stddef.h>
#include <stdint.h>

#include "live_mode.h"
#include "live_welcome.h"
#include "boot_medium.h"
#include "dvd.h"
#include "live_wipe.h"
#include "boot_info.h"
#include "memory_map.h"
#include "pmm.h"
#include "pmm_boot.h"
#include "boot_metadata.h"
#include "boot_page_tables.h"
#include "tss.h"
#include "vmm.h"
#include "virtual_range.h"
#include "heap_memory.h"
#include "program_spawn.h"
#include "interrupts.h"
#include "interrupt_frame.h"
#include "exception_policy.h"
#include "user_fault.h"
#include "keyboard.h"
#include "ps2.h"
#include "ps2_mouse.h"
#include "mouse.h"
#include "pointer.h"
#include "terminal.h"
#include "terminal_output.h"
#include "event_loop.h"
#include "desktop_layout.h"
#include "rtc.h"
#include "desktop_manager.h"
#include "settings_app.h"
#include "setup_screen.h"
#include "task_manager_app.h"
#include "calculator_app.h"
#include "notepad_app.h"
#include "terminal_app.h"
#include "explorer_app.h"
#include "audio_engine.h"
#include "audio_menu.h"
#include "sound_page.h"
#include "update_source.h"
#include "updates_page.h"
#include "security_source.h"
#include "security_page.h"
#include "protection_page.h"
#include "shell.h"
#include "vfs.h"
#include "user_data.h"
#include "user_data_disk.h"
#include "storage_live.h"
#include "user_data_store.h"
#include "wraith_store.h"
#include "wraith_service.h"
#include "explorer_paging.h"
#include "framebuffer.h"
#include "renderer2d.h"
#include "task_context.h"
#include "xstate.h"
#include "task_runtime.h"
#include "scheduler.h"
#include "address_space.h"
#include "syscall_entry.h"
#include "syscall_gate.h"

/*
 * The kernel-core boot self-tests (ring-3 programs, channels, spawn, faults,
 * timer preemption, the WRAITH launch check). The test kernel runs them;
 * build with -DSTARSTRUCK_BOOT_SELF_TESTS=0 to leave them out.
 */
#ifndef STARSTRUCK_BOOT_SELF_TESTS
#define STARSTRUCK_BOOT_SELF_TESTS 1
#endif
#include "user_process.h"
#include "user_process_reap.h"
#include "channel.h"
#include "handle_table.h"
#include "pci.h"
#include "pci_native.h"
#include "virtio_probe.h"
#include "hda_probe.h"
#include "device_list.h"
#include "usb.h"

#define STARSTRUCK_KERNEL_PAGE_SIZE 4096ULL
#define STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT 0x0000800000000000ULL
#define STARSTRUCK_IDT_ENTRIES 256U
#define STARSTRUCK_IST_STACK_SIZE (16U * 1024U)
#define STARSTRUCK_TSS_SELECTOR 0x28U
#define STARSTRUCK_PRIVILEGE_STACK_SIZE (16U * 1024U)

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

static uint64_t starstruck_gdt[7]
    __attribute__((aligned(16), section(".data")));
static struct starstruck_x64_tss starstruck_tss
    __attribute__((aligned(16), section(".data")));
static uint8_t starstruck_privilege_stack[STARSTRUCK_PRIVILEGE_STACK_SIZE]
    __attribute__((aligned(4096), section(".bss")));
static uint8_t starstruck_double_fault_stack[STARSTRUCK_IST_STACK_SIZE]
    __attribute__((aligned(4096), section(".bss")));

extern void starstruck_ist_test_stub(void);
extern void starstruck_x64_syscall_entry(void);
extern const uint8_t starstruck_user_smoke_start[];
extern const uint8_t starstruck_user_smoke_end[];
extern const uint8_t starstruck_user_fault_smoke_start[];
extern const uint8_t starstruck_user_fault_smoke_end[];
extern const uint8_t starstruck_user_irq_smoke_start[];
extern const uint8_t starstruck_user_irq_smoke_end[];
extern const uint8_t starstruck_user_xstate_a_start[];
extern const uint8_t starstruck_user_xstate_a_end[];
extern const uint8_t starstruck_user_xstate_b_start[];
extern const uint8_t starstruck_user_xstate_b_end[];
extern const uint8_t starstruck_user_preempt_spinner_start[];
extern const uint8_t starstruck_user_preempt_spinner_end[];
extern const uint8_t starstruck_user_preempt_setter_start[];
extern const uint8_t starstruck_user_preempt_setter_end[];
extern const uint8_t starstruck_user_channel_ping_start[];
extern const uint8_t starstruck_user_channel_ping_end[];
extern const uint8_t starstruck_user_channel_pong_start[];
extern const uint8_t starstruck_user_channel_pong_end[];
extern const uint8_t starstruck_spawn_smoke_image_start[];
extern const uint8_t starstruck_spawn_smoke_image_end[];
extern const uint8_t starstruck_first_program_image_start[];
extern const uint8_t starstruck_first_program_image_end[];
extern const uint8_t starstruck_spawn_parent_start[];
extern const uint8_t starstruck_spawn_parent_end[];
extern const uint8_t starstruck_wraith_smoke_service_start[];
extern const uint8_t starstruck_wraith_smoke_service_end[];
extern const uint8_t starstruck_wraith_smoke_launcher_start[];
extern const uint8_t starstruck_wraith_smoke_launcher_end[];
extern const uint8_t starstruck_user_irq_smoke_exit[];

static struct starstruck_pmm starstruck_physical_memory;
static struct starstruck_vmm starstruck_virtual_memory;
static struct starstruck_vrange_allocator starstruck_heap_virtual_ranges;
static struct starstruck_heap_memory starstruck_kernel_heap_memory;
static uint8_t starstruck_runtime_page_tables[STARSTRUCK_VMM_MAX_TABLE_PAGES * STARSTRUCK_VMM_PAGE_SIZE]
    __attribute__((aligned(4096), section(".bss")));

static volatile uint64_t starstruck_timer_ticks;
/* The taskbar clock's text (see desktop_clock_update). */
static char starstruck_clock_time_text[STARSTRUCK_RTC_TIME_TEXT];
static char starstruck_clock_date_text[STARSTRUCK_RTC_DATE_TEXT];
/* The Windows key: held now, and whether another key was pressed with it. */
static uint8_t starstruck_desktop_start_key_down;
static uint8_t starstruck_desktop_start_key_used;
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
static struct starstruck_desktop_manager starstruck_desktop_manager_state;
/* Settings app state (docs/architecture/builtin-apps.md 2.1). */
static struct starstruck_settings_state starstruck_settings_app;
static struct starstruck_taskmgr_state starstruck_task_manager_app;
static struct starstruck_calc_state starstruck_calculator_app;
static struct starstruck_notepad_state starstruck_notepad_app;
/*
 * The sound menu. Until the Drivers work gives the desktop a real sound
 * driver, it shows clearly marked sample devices (audio_source.c).
 */
/* The real sound backend: drivers add devices, the sound menu reads it. */
static struct starstruck_audio_engine starstruck_audio_engine_state;
/* Every device found and its driver, like Device Manager (device_list.h). */
struct starstruck_device_list starstruck_device_list_state;
static struct starstruck_audio_backend starstruck_audio_backend_state;
static struct starstruck_audio_menu starstruck_audio_menu_state;
/* Settings > Sound: the devices and their drivers. */
static struct starstruck_sound_page starstruck_sound_page_state;
/*
 * Settings > Updates. Until Security and recovery connect the update
 * service, it shows a clearly marked sample machine (update_source.c).
 */
static struct starstruck_update_placeholder starstruck_update_sample;
static struct starstruck_update_backend starstruck_update_backend_state;
/*
 * First-boot setup (docs/security/FIRST_BOOT_SETUP.md). Every boot is a
 * first boot for now: there is no saved setup record or account store yet,
 * so setup runs before the desktop and its choices last until restart.
 */
static struct starstruck_setup_state starstruck_setup_app;
static uint8_t starstruck_setup_active;
/*
 * The live disc's first screen (live_welcome.h): which one is showing
 * (STARSTRUCK_LIVE_SCREEN_*), the choice the keyboard has picked and the
 * one under the pointer. Only a live boot ever shows it.
 */
static uint8_t starstruck_live_screen;
static uint8_t starstruck_live_focus = STARSTRUCK_LIVE_CHOICE_TRY;
static uint8_t starstruck_live_hover;
static void desktop_live_choose(uint8_t choice);
static struct starstruck_updates_page starstruck_updates_page_state;
/*
 * Settings > Security. Until Security and recovery connect their service,
 * every fact reads as unknown (security_source.c), never as "on".
 */
static struct starstruck_security_placeholder starstruck_security_sample;
static struct starstruck_security_backend starstruck_security_backend_state;
static struct starstruck_security_page starstruck_security_page_state;
/* Settings > Protection (Fyxa WRAITH). No password check is passed in:
 * nothing keeps the owner's password yet, so nothing can be turned off. */
static struct starstruck_protection_page starstruck_protection_page_state;
/* Fyxa WRAITH service (wraith_service.h), defined after WRAITH's store. */
static void wraith_service_start(void);
static void wraith_service_poll(void);
static struct starstruck_renderer2d starstruck_desktop_renderer;
/* RAM copy of the screen the desktop draws into before showing a frame. */
static struct starstruck_renderer2d starstruck_desktop_back_renderer;
static uint8_t starstruck_desktop_back_ready;
/* The screen renderer draws into a RAM frame that a virtio-gpu card shows;
 * screen_show() sends it what changed. The GOP framebuffer is the fallback. */
static uint8_t starstruck_screen_on_virtio_gpu;
static uint64_t starstruck_screen_gop_base;
static uint64_t starstruck_screen_gop_bytes;
static void screen_show(int64_t x, int64_t y, uint64_t width, uint64_t height);
static void screen_show_all(void);
static struct starstruck_x64_task_context starstruck_bootstrap_context;
static struct starstruck_task_runtime starstruck_task_runtime_state;
static struct starstruck_x64_scheduler starstruck_scheduler_state;
static struct starstruck_x64_syscall_context starstruck_syscall_context;
/* Every message channel in the system (8 channels, about 4.4 KiB). */
static struct starstruck_channel_pool starstruck_channel_pool_state;
/*
 * The boot self-tests run one after another, and each destroys its address
 * space before the next starts (destroy zeroes the object, and create refuses
 * one that is not zero). So they share one object, plus a second for the AVX
 * test that needs two programs at once: 8 KiB of .bss instead of 24 KiB.
 */
static struct starstruck_address_space starstruck_smoke_space;
static struct starstruck_address_space starstruck_smoke_second_space;
static struct starstruck_x64_user_process starstruck_user_smoke_process;
static struct starstruck_handle_table starstruck_user_smoke_handles;
/* The second program's table in the two-program channel smoke. */
static struct starstruck_handle_table starstruck_user_smoke_peer_handles;
/* Starts programs from ELF images; child records use pages only while alive. */
static struct starstruck_x64_spawner starstruck_spawner_state;
/* What handles can name: the context of the kernel's object callbacks. */
static struct starstruck_x64_kernel_objects starstruck_kernel_objects = {
    .channels = &starstruck_channel_pool_state,
    .spawner = &starstruck_spawner_state,
    .scheduler = &starstruck_scheduler_state,
    .ticks = &starstruck_timer_ticks,
};
static struct starstruck_x64_user_process starstruck_user_fault_process;
static struct starstruck_x64_user_process starstruck_user_irq_process;
static uint64_t starstruck_user_irq_task_id;
static struct starstruck_x64_user_process starstruck_user_xstate_a_process;
static uint64_t starstruck_user_xstate_a_task_id;
static struct starstruck_x64_user_process starstruck_user_xstate_b_process;
static uint64_t starstruck_user_xstate_b_task_id;
static volatile uint8_t starstruck_user_irq_test_active;
/* Timer preemption of user programs: on from its boot smoke onward. */
static volatile uint8_t starstruck_preemption_enabled;
static volatile uint8_t starstruck_preempt_smoke_active;
static volatile uint32_t starstruck_preempt_smoke_ticks;
static volatile uint8_t starstruck_user_irq_frame_valid;
static volatile uint64_t starstruck_user_irq_frame_count;
static uint64_t starstruck_user_fault_task_id;
static uint64_t starstruck_user_smoke_task_id;
static struct starstruck_x64_user_fault_record starstruck_last_user_fault;
static uint64_t starstruck_scheduler_prewarm_task_id;
static uint64_t starstruck_scheduler_smoke_task_id;
static volatile uint8_t starstruck_scheduler_smoke_passed;
static uint64_t starstruck_desktop_task_id;
/* The first program started after startup; reported once when it ends. */
static uint64_t starstruck_first_program_task_id;
static uint8_t starstruck_renderer_ready;
static uint8_t starstruck_desktop_layout_ready;
static uint8_t starstruck_desktop_manager_ready;
static uint8_t starstruck_desktop_redraw_pending;
/*
 * Screen area to redraw on the next pass when no full redraw is queued
 * (where a dragged window was and now is), grown as more moves come in.
 */
static uint8_t starstruck_desktop_damage_pending;
/* The lock screen is up (start menu > Lock); a key or a click ends it. */
static uint8_t starstruck_desktop_locked;
static struct starstruck_desktop_rect starstruck_desktop_damage;
/* Dock slot under the pointer (DOCK_SLOTS for none), and whether the back
 * buffer holds a whole frame, so a taskbar-only redraw can build on it. */
/* What the pointer rests on, for hover highlights (HIT_NONE for nothing). */
static enum starstruck_desktop_hit starstruck_desktop_hover =
    STARSTRUCK_DESKTOP_HIT_NONE;
static uint8_t starstruck_desktop_back_painted;
static char starstruck_terminal_status[64] = "Type help";
static struct starstruck_terminal_output starstruck_terminal_output_state;
static char starstruck_explorer_current_path[STARSTRUCK_VFS_PATH_CAPACITY] = "/";
static struct starstruck_vfs_entry starstruck_explorer_entries[STARSTRUCK_VFS_MAX_NODES];
static size_t starstruck_explorer_entry_count;
static size_t starstruck_explorer_page;
static size_t starstruck_explorer_selected_row;
static char starstruck_explorer_status[64];
static uint8_t starstruck_explorer_rename_active;
static char starstruck_explorer_rename_buffer[STARSTRUCK_VFS_NAME_CAPACITY];
static size_t starstruck_explorer_rename_length;
static uint8_t starstruck_explorer_delete_pending;
static uint8_t starstruck_explorer_status_hold;
static char starstruck_browser_address[STARSTRUCK_VFS_PATH_CAPACITY];
static size_t starstruck_browser_address_length;
static char starstruck_browser_title[64];
static char starstruck_browser_content[STARSTRUCK_VFS_CONTENT_CAPACITY];
static size_t starstruck_browser_content_length;
static uint8_t starstruck_browser_address_focus;
static uint8_t starstruck_browser_initialized;
static struct starstruck_vfs starstruck_vfs_state;

/*
 * The user data store (docs/architecture/storage.md, "User data store"):
 * Files (and the notes Notepad saves there) and the Settings choices are
 * loaded from a user data disk at desktop start and saved back after each
 * change. Without such a disk they last until restart, as before.
 */
enum starstruck_user_data_state {
    STARSTRUCK_USER_DATA_NO_DISK = 0,
    STARSTRUCK_USER_DATA_ON,
    /* A disk is there, but saving stopped (see the debug log for why). */
    STARSTRUCK_USER_DATA_PAUSED,
    /*
     * Live mode (live_mode.h): no disk is used. Files, notes and settings
     * live only in the RAM folder (starstruck_vfs_state, fixed size, so it
     * cannot grow past its cap) and are gone at shut down, when the live
     * RAM wipe clears them.
     */
    STARSTRUCK_USER_DATA_LIVE
};
static uint8_t starstruck_user_data_state;
static void user_data_load(void);
static void desktop_draw_notice(struct starstruck_renderer2d *target);
static void desktop_dismiss_notice(void);
static void desktop_account_name_load(void);
static void user_data_bytes_zero(void *at, size_t length);
static void user_data_sync(void);
static void user_data_test_save(void);
static uint8_t starstruck_keyboard_ready;
static uint8_t starstruck_mouse_ready;
/* Live mode: the DVD drive holding the live disc is polled from the idle loop. */
static uint8_t starstruck_dvd_running;
/* USB keyboards and mice are polled from the idle loop (docs/architecture/usb.md). */
static uint8_t starstruck_usb_running;
/* QEMU test run only: log the first USB key and mouse move that arrive. */
static uint8_t starstruck_usb_log_input;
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
static void set_terminal_status(const char *value, size_t length);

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

static inline void port_out16(uint16_t port, uint16_t value)
{
    __asm__ __volatile__("outw %0, %1" : : "a"(value), "Nd"(port));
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

/* The PIC and PIT sequences live in Rust (rust/kernel/src/drivers/pic_pit.rs). */
static void pit_start(uint32_t frequency_hz)
{
    if (!starstruck_pit_start(frequency_hz))
        kernel_panic("invalid PIT frequency");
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

    /* Acknowledges the slave first for cascaded IRQs, then the master. */
    starstruck_pic_end_of_interrupt(vector);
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

    starstruck_pic_remap_and_mask();
    pit_start(100U);
    starstruck_timer_ticks = 0U;
    starstruck_unexpected_irq_count = 0U;

    /* Unmask only IRQ0; all other legacy IRQ lines remain disabled. */
    starstruck_pic_set_masks(0xFEU, 0xFFU);
    __asm__ __volatile__("sti" : : : "memory");
    for (spin = 0U; spin < 50000000ULL && starstruck_timer_ticks < 3U; ++spin)
        __asm__ __volatile__("pause");
    __asm__ __volatile__("cli" : : : "memory");
    starstruck_pic_set_masks(0xFFU, 0xFFU);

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

static int terminal_output_matches_smoke(void)
{
    static const char expected[] = "STARSTRUCKOS: ring3 syscall smoke passed";
    const char *line;
    size_t i;

    size_t index;

    if (starstruck_terminal_output_state.count == 0U)
        return 0;
    index = (size_t)starstruck_terminal_output_state.count - 1U;
    line = starstruck_terminal_output_line(
        &starstruck_terminal_output_state, index);
    if (line == NULL)
        return 0;
    if (line[0] == '\0' && index != 0U) {
        --index;
        line = starstruck_terminal_output_line(
            &starstruck_terminal_output_state, index);
    }
    if (line == NULL)
        return 0;
    for (i = 0U; i < sizeof(expected); ++i) {
        if (line[i] != expected[i])
            return 0;
    }
    return 1;
}

static int syscall_terminal_write(void *context, const char *bytes, size_t length)
{
    struct starstruck_terminal_output *output =
        (struct starstruck_terminal_output *)context;

    if (output != &starstruck_terminal_output_state ||
        (bytes == NULL && length != 0U) ||
        !starstruck_terminal_output_write(output, bytes, length))
        return 0;

    starstruck_desktop_redraw_pending = 1U;
    return 1;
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

static inline uint64_t read_tsc(void)
{
    uint32_t low;
    uint32_t high;
    __asm__ __volatile__("rdtsc" : "=a"(low), "=d"(high));
    return ((uint64_t)high << 32) | low;
}

/* Boot-time and footprint facts for the low-end performance budget check. */
static uint64_t starstruck_boot_tsc_kernel_entry;
static uint64_t starstruck_boot_usable_pages;
static uint64_t starstruck_boot_kernel_image_bytes;
static uint64_t starstruck_boot_kernel_stack_bytes;
static uint64_t starstruck_boot_frame_metadata_bytes;
static uint8_t starstruck_idle_reported;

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

static int idt_set_gate_dpl3(size_t vector, uintptr_t handler, uint8_t ist_index)
{
    struct starstruck_x64_idt_gate gate;
    volatile struct starstruck_idt_entry *entry;

    if (vector >= STARSTRUCK_IDT_ENTRIES ||
        !starstruck_x64_build_syscall_gate(&gate, (uint64_t)handler, ist_index))
        return 0;

    entry = &starstruck_idt[vector];
    entry->offset_low = gate.offset_low;
    entry->selector = gate.selector;
    entry->ist = gate.ist;
    entry->type_attributes = gate.type_attributes;
    entry->offset_middle = gate.offset_middle;
    entry->offset_high = gate.offset_high;
    entry->reserved = gate.reserved;
    return 1;
}

static int install_tss(void)
{
    struct starstruck_gdtr gdtr;
    uint16_t task_register = 0U;
    uint64_t stack_base = (uint64_t)(uintptr_t)&starstruck_double_fault_stack[0];

    if (!starstruck_tss_configure_ist1(
            &starstruck_tss, stack_base, sizeof(starstruck_double_fault_stack)) ||
        !starstruck_tss_configure_rsp0(
            &starstruck_tss,
            (uint64_t)(uintptr_t)&starstruck_privilege_stack[0],
            sizeof(starstruck_privilege_stack)))
        return 0;

    /*
     * Selectors: kernel CS=0x08, kernel DS=0x10, user CS=0x1B,
     * user DS/SS=0x23, and the 64-bit TSS descriptor at selector 0x28.
     * Only the controlled vector-0x80 boot smoke enters through these selectors.
     */
    starstruck_gdt[0] = 0U;
    starstruck_gdt[1] = 0x00AF9A000000FFFFULL;
    starstruck_gdt[2] = 0x00CF92000000FFFFULL;
    starstruck_gdt[3] = 0x00AFFA000000FFFFULL;
    starstruck_gdt[4] = 0x00CFF2000000FFFFULL;
    if (!starstruck_tss_encode_descriptor(
            (uint64_t)(uintptr_t)&starstruck_tss,
            (uint32_t)(sizeof(starstruck_tss) - 1U),
            &starstruck_gdt[5], &starstruck_gdt[6]))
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
        "movw $0x28, %%ax\n"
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
    if (!idt_set_gate_dpl3(
            0x80U, (uintptr_t)&starstruck_x64_syscall_entry, 0U))
        kernel_panic("unable to construct DPL3 syscall gate");

    idtr.limit = (uint16_t)(sizeof(starstruck_idt) - 1U);
    idtr.base = (uint64_t)(uintptr_t)&starstruck_idt[0];
    __asm__ __volatile__("lidt %0" : : "m"(idtr) : "memory");
}

int starstruck_exception_report(
    const struct starstruck_x64_interrupt_frame *frame)
{
    if (frame == NULL)
        kernel_panic("null interrupt frame");

    debug_write("STARSTRUCKOS: EXCEPTION vector=");
    debug_write_u64(frame->vector);
    debug_write(" error=");
    debug_write_u64(frame->error_code);
    debug_write(" rip=");
    debug_write_hex_u64(frame->instruction_pointer);

    if (starstruck_x64_frame_from_user(frame)) {
        debug_write(" origin=user rsp=");
        debug_write_hex_u64(starstruck_x64_frame_user_stack_pointer(frame));
        debug_write(" ss=");
        debug_write_hex_u64(starstruck_x64_frame_user_stack_segment(frame));
    } else {
        debug_write(" origin=kernel");
    }
    debug_write("\r\n");

    /*
     * Only the intentional kernel breakpoint probe may resume. User-origin
     * exceptions are recorded and handed to the scheduler for permanent task
     * termination; kernel-origin exceptions remain fatal.
     */
    if (starstruck_x64_exception_classify(frame) ==
        STARSTRUCK_X64_EXCEPTION_RESUME_KERNEL_BREAKPOINT)
        return 1;

    if (starstruck_x64_frame_from_user(frame)) {
        uint64_t fault_address = 0U;
        if (frame->vector == STARSTRUCK_X64_PAGE_FAULT_VECTOR)
            __asm__ __volatile__("mov %%cr2, %0" : "=r"(fault_address) : : "memory");
        if (!starstruck_x64_user_fault_capture(
                &starstruck_last_user_fault, frame,
                starstruck_scheduler_state.current_task_id, fault_address))
            kernel_panic("unable to capture user exception record");
        debug_write("STARSTRUCKOS: captured user fault for task ");
        debug_write_u64(starstruck_last_user_fault.task_id);
        debug_write(" vector=");
        debug_write_u64(starstruck_last_user_fault.vector);
        debug_write(" fault-address=");
        debug_write_hex_u64(starstruck_last_user_fault.fault_address);
        debug_write("\r\n");
        /*
         * The exception arrived through this task's TSS RSP0 stack. The
         * scheduler marks it faulted and switches away; reclamation remains
         * deferred until another context acknowledges that the stack is
         * inactive. The scheduler rejects tasks without a validated private
         * address space or the expected active CR3.
         */
        debug_write("STARSTRUCKOS: handing faulted user task to scheduler\r\n");
        starstruck_x64_scheduler_fault_current(&starstruck_scheduler_state);
    }

    /* Kernel-origin exceptions remain fatal except for the breakpoint above. */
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
    return;
}

/* Set once from validated boot information; see live_mode.h. */
static uint8_t starstruck_live_mode_on;

int starstruck_live_mode(void)
{
    return starstruck_live_mode_on != 0U;
}

static int validate_boot_information(
    const struct starstruck_boot_info *info,
    uint64_t *usable_pages_out,
    uint64_t current_stack_pointer)
{
    const struct starstruck_memory_map_entry *entries;
    uint64_t kernel_end, map_bytes, map_end, usable_pages = 0U;
    uint64_t previous_end = 0U;
    uint32_t i;

    if (info == NULL || usable_pages_out == NULL) return 0;
    if ((uint64_t)(uintptr_t)info >= STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT)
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
    if (kernel_end > STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT ||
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
    if (map_end > STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT)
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

        if (entry->physical_base >= STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT ||
            (entry->physical_base % STARSTRUCK_KERNEL_PAGE_SIZE) != 0U ||
            entry->page_count == 0U ||
            entry->page_count > UINT64_MAX / STARSTRUCK_KERNEL_PAGE_SIZE)
            return 0;
        bytes = entry->page_count * STARSTRUCK_KERNEL_PAGE_SIZE;
        if (bytes > UINT64_MAX - entry->physical_base) return 0;
        end = entry->physical_base + bytes;
        if (end > STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT ||
            (i != 0U && entry->physical_base < previous_end))
            return 0;
        if (entry->type < (uint32_t)STARSTRUCK_MEMORY_USABLE ||
            entry->type > (uint32_t)STARSTRUCK_MEMORY_FRAMEBUFFER)
            return 0;
        {
            uint64_t start, allocatable_end, pages;
            if (starstruck_pmm_entry_allocatable_range(
                    entry, &start, &allocatable_end)) {
                pages = (allocatable_end - start) / STARSTRUCK_KERNEL_PAGE_SIZE;
                if (pages > UINT64_MAX - usable_pages) return 0;
                usable_pages += pages;
            }
        }
        previous_end = end;
    }

    if (info->kernel_stack_physical_base >= STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT ||
        info->kernel_stack_size == 0U ||
        info->kernel_stack_size > UINT64_MAX - info->kernel_stack_physical_base ||
        current_stack_pointer < info->kernel_stack_physical_base ||
        current_stack_pointer >= info->kernel_stack_physical_base +
            info->kernel_stack_size)
        return 0;
    if (!starstruck_boot_metadata_validate(
            info, entries, info->memory_map_entry_count,
            (uint64_t)(uintptr_t)info))
        return 0;
    {
        uint64_t cr3;
        const uint64_t *root_table;
        __asm__ __volatile__("mov %%cr3, %0" : "=r"(cr3));
        root_table = (const uint64_t *)(uintptr_t)
            (cr3 & 0x000ffffffffff000ULL);
        if (!starstruck_x64_identity_range_rw_nx(
                root_table,
                info->frame_metadata_physical_base,
                info->frame_metadata_size) ||
            !starstruck_x64_identity_range_rw_nx(
                root_table,
                info->kernel_stack_physical_base,
                info->kernel_stack_size))
            return 0;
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


/*
 * Back buffer for the desktop (docs/architecture/desktop-glass.md 3.3).
 * Each redraw is drawn into ordinary RAM and then copied to the screen in
 * one pass, so the user never sees a half-drawn frame, and the blur and
 * blending read cached RAM instead of slow video memory. It costs one
 * screen's worth of RAM (about 4 MiB at 1280 x 800). If it cannot be set up
 * the desktop keeps drawing straight to the screen as before.
 */
#define STARSTRUCK_DESKTOP_BACK_BUFFER_BASE 0x0000610000000000ULL
#define STARSTRUCK_DESKTOP_BACK_BUFFER_MAX_BYTES (16ULL * 1024ULL * 1024ULL)

static void desktop_back_buffer_init(void)
{
    struct starstruck_framebuffer_mapping mapping;
    uint64_t pages, physical_base, i;
    const uint64_t page_size = 4096ULL;

    starstruck_desktop_back_ready = 0U;
    if (starstruck_renderer_ready == 0U ||
        starstruck_desktop_renderer.info == 0 ||
        !starstruck_framebuffer_mapping_range(
            starstruck_desktop_renderer.info, &mapping) ||
        mapping.byte_size == 0U ||
        mapping.byte_size > STARSTRUCK_DESKTOP_BACK_BUFFER_MAX_BYTES) {
        debug_write("STARSTRUCKOS: desktop back buffer skipped\r\n");
        return;
    }
    pages = (mapping.byte_size + page_size - 1U) / page_size;
    if (!starstruck_pmm_alloc_contiguous(
            &starstruck_physical_memory, pages, &physical_base)) {
        debug_write("STARSTRUCKOS: desktop back buffer skipped (no memory)\r\n");
        return;
    }
    for (i = 0U; i < pages; ++i) {
        if (!starstruck_vmm_map_page(
                &starstruck_virtual_memory, &starstruck_physical_memory,
                physical_base + i * page_size,
                STARSTRUCK_DESKTOP_BACK_BUFFER_BASE + i * page_size)) {
            while (i > 0U) {
                --i;
                if (!starstruck_vmm_unmap_page(
                        &starstruck_virtual_memory,
                        &starstruck_physical_memory,
                        physical_base + i * page_size,
                        STARSTRUCK_DESKTOP_BACK_BUFFER_BASE + i * page_size))
                    kernel_panic("unable to roll back desktop back buffer");
            }
            if (!starstruck_pmm_free_contiguous(
                    &starstruck_physical_memory, physical_base, pages))
                kernel_panic("unable to release desktop back buffer");
            debug_write("STARSTRUCKOS: desktop back buffer skipped (map failed)\r\n");
            return;
        }
    }
    if (!starstruck_renderer2d_init(
            &starstruck_desktop_back_renderer,
            (volatile void *)(uintptr_t)STARSTRUCK_DESKTOP_BACK_BUFFER_BASE,
            pages * page_size,
            starstruck_desktop_renderer.info))
        kernel_panic("unable to initialize desktop back buffer renderer");
    starstruck_desktop_back_ready = 1U;
    debug_write("STARSTRUCKOS: desktop back buffer ready\r\n");
}

/* Put back what was under the cursor, without telling the screen. */
static void cursor_restore_pixels(void)
{
    uint32_t row, column;
    struct starstruck_renderer2d *renderer = &starstruck_desktop_renderer;

    if (starstruck_cursor_drawn == 0U || renderer->pixels == 0 ||
        renderer->info == 0)
        return;

    for (row = 0U; row < 19U; ++row) {
        for (column = 0U; column < 13U; ++column) {
            int64_t x = (int64_t)starstruck_cursor_x + column;
            int64_t y = (int64_t)starstruck_cursor_y + row;
            uint64_t offset;
            if (x < 0 || y < 0 ||
                x >= renderer->info->width || y >= renderer->info->height)
                continue;
            offset = (uint64_t)y * renderer->info->pixels_per_scanline +
                (uint64_t)x;
            if (offset < renderer->mapped_bytes / sizeof(uint32_t))
                renderer->pixels[offset] =
                    starstruck_cursor_background[row * 13U + column];
        }
    }
    starstruck_cursor_drawn = 0U;
}

/* The cursor image is 13 x 19 pixels. */
#define STARSTRUCK_CURSOR_WIDTH 13U
#define STARSTRUCK_CURSOR_HEIGHT 19U

static void cursor_restore_background(void)
{
    uint8_t was_drawn = starstruck_cursor_drawn;
    int32_t x = starstruck_cursor_x, y = starstruck_cursor_y;

    cursor_restore_pixels();
    if (was_drawn != 0U)
        screen_show(x, y, STARSTRUCK_CURSOR_WIDTH, STARSTRUCK_CURSOR_HEIGHT);
}

static void cursor_draw_at(int32_t x, int32_t y)
{
    uint32_t row, column;
    struct starstruck_renderer2d *renderer = &starstruck_desktop_renderer;
    uint8_t was_drawn = starstruck_cursor_drawn;
    int64_t left = x, top = y, right, bottom;

    if (starstruck_renderer_ready == 0U ||
        renderer->pixels == 0 || renderer->info == 0)
        return;

    /* Show the old and new cursor spots in one update. */
    if (was_drawn != 0U) {
        if (starstruck_cursor_x < left)
            left = starstruck_cursor_x;
        if (starstruck_cursor_y < top)
            top = starstruck_cursor_y;
    }
    right = (int64_t)x + STARSTRUCK_CURSOR_WIDTH;
    bottom = (int64_t)y + STARSTRUCK_CURSOR_HEIGHT;
    if (was_drawn != 0U) {
        if ((int64_t)starstruck_cursor_x + STARSTRUCK_CURSOR_WIDTH > right)
            right = (int64_t)starstruck_cursor_x + STARSTRUCK_CURSOR_WIDTH;
        if ((int64_t)starstruck_cursor_y + STARSTRUCK_CURSOR_HEIGHT > bottom)
            bottom = (int64_t)starstruck_cursor_y + STARSTRUCK_CURSOR_HEIGHT;
    }

    cursor_restore_pixels();
    for (row = 0U; row < 19U; ++row) {
        for (column = 0U; column < 13U; ++column) {
            int64_t px = (int64_t)x + column;
            int64_t py = (int64_t)y + row;
            uint64_t offset;
            uint32_t index = row * 13U + column;
            starstruck_cursor_background[index] = 0U;
            if (px < 0 || py < 0 ||
                px >= renderer->info->width || py >= renderer->info->height)
                continue;
            offset = (uint64_t)py * renderer->info->pixels_per_scanline +
                (uint64_t)px;
            if (offset < renderer->mapped_bytes / sizeof(uint32_t))
                starstruck_cursor_background[index] = renderer->pixels[offset];
        }
    }

    starstruck_renderer2d_pointer_cursor(renderer, x, y);
    starstruck_cursor_x = x;
    starstruck_cursor_y = y;
    starstruck_cursor_drawn = 1U;
    screen_show(left, top, (uint64_t)(right - left), (uint64_t)(bottom - top));
}

static void set_terminal_status(const char *value, size_t length);

static void refresh_explorer_listing(void)
{
    starstruck_explorer_entry_count = 0U;
    if (!starstruck_vfs_list_directory(
            &starstruck_vfs_state,
            starstruck_explorer_current_path,
            starstruck_explorer_entries,
            STARSTRUCK_VFS_MAX_NODES,
            &starstruck_explorer_entry_count)) {
        starstruck_explorer_status[0] = 'D';
        starstruck_explorer_status[1] = 'I';
        starstruck_explorer_status[2] = 'R';
        starstruck_explorer_status[3] = 'E';
        starstruck_explorer_status[4] = 'C';
        starstruck_explorer_status[5] = 'T';
        starstruck_explorer_status[6] = 'O';
        starstruck_explorer_status[7] = 'R';
        starstruck_explorer_status[8] = 'Y';
        starstruck_explorer_status[9] = ' ';
        starstruck_explorer_status[10] = 'R';
        starstruck_explorer_status[11] = 'E';
        starstruck_explorer_status[12] = 'A';
        starstruck_explorer_status[13] = 'D';
        starstruck_explorer_status[14] = ' ';
        starstruck_explorer_status[15] = 'F';
        starstruck_explorer_status[16] = 'A';
        starstruck_explorer_status[17] = 'I';
        starstruck_explorer_status[18] = 'L';
        starstruck_explorer_status[19] = 'E';
        starstruck_explorer_status[20] = 'D';
        starstruck_explorer_status[21] = '\0';
        starstruck_explorer_entry_count = 0U;
        starstruck_explorer_page = 0U;
    } else {
        if (starstruck_explorer_status_hold == 0U &&
            starstruck_explorer_rename_active == 0U &&
            starstruck_explorer_delete_pending == 0U)
            starstruck_explorer_status[0] = '\0';
        starstruck_explorer_status_hold = 0U;
        starstruck_explorer_page = starstruck_explorer_page_clamp(
            starstruck_explorer_page, starstruck_explorer_entry_count);
    }
}

static void explorer_set_status(const char *value, size_t length);

/*
 * Open a text file from File Explorer in Notepad. If Notepad already holds
 * unsaved text from another note, nothing is thrown away: Explorer says to
 * save it first. Returns 1 when something changed on screen.
 */
static int desktop_explorer_open_in_notepad(const char *path,
                                            size_t path_length)
{
    static char buffer[STARSTRUCK_VFS_CONTENT_CAPACITY];
    struct starstruck_notepad_state *pad = &starstruck_notepad_app;
    size_t content_length = 0U;
    size_t i;
    int same_file = 1;

    for (i = 0U; i <= path_length; ++i) {
        if (pad->path[i] != path[i]) {
            same_file = 0;
            break;
        }
    }
    if (pad->dirty != 0U && same_file == 0) {
        explorer_set_status("Notepad has unsaved text. Save it first.", 40U);
        return 1;
    }
    if (same_file == 0 || pad->dirty == 0U) {
        if (!starstruck_vfs_read_file(&starstruck_vfs_state, path, buffer,
                sizeof(buffer), &content_length) ||
            !starstruck_notepad_load(pad, path, buffer,
                (uint32_t)content_length)) {
            explorer_set_status("Could not open that file.", 25U);
            return 1;
        }
    }
    (void)starstruck_desktop_manager_launch_app(
        &starstruck_desktop_manager_state,
        &starstruck_desktop_layout_state,
        STARSTRUCK_DESKTOP_APP_NOTEPAD);
    return 1;
}

static void desktop_window_body(struct starstruck_desktop_rect *body);

/* Quick access lists the folders at the top of the disk. */
static struct starstruck_vfs_entry starstruck_explorer_top_entries[STARSTRUCK_VFS_MAX_NODES];
static uint64_t starstruck_explorer_last_click_tick;
static struct starstruck_explorer_menu starstruck_explorer_menu_state;
static size_t starstruck_explorer_last_click_index = (size_t)-1;

static void explorer_fill_view(struct starstruck_explorer_view *view)
{
    size_t top_count = 0U;
    if (!starstruck_vfs_list_directory(&starstruck_vfs_state, "/",
            starstruck_explorer_top_entries, STARSTRUCK_VFS_MAX_NODES, &top_count))
        top_count = 0U;
    view->path = starstruck_explorer_current_path;
    view->entries = starstruck_explorer_entries;
    view->entry_count = starstruck_explorer_entry_count;
    view->page = starstruck_explorer_page;
    view->selected_row = starstruck_explorer_selected_row;
    view->top_entries = starstruck_explorer_top_entries;
    view->top_count = top_count;
    view->status = starstruck_explorer_status;
    view->busy = starstruck_explorer_rename_active != 0U ? 1U :
        (starstruck_explorer_delete_pending != 0U ? 2U : 0U);
    view->menu = starstruck_explorer_menu_state;
}

static size_t explorer_path_length(void)
{
    size_t length = 0U;
    while (length < sizeof(starstruck_explorer_current_path) &&
           starstruck_explorer_current_path[length] != '\0')
        ++length;
    return length;
}

/* Show a folder by its full path; 1 when it exists and is now shown. */
static int explorer_show_folder(const char *path)
{
    size_t count = 0U, i;
    for (i = 0U; path[i] != '\0'; ++i)
        if (i + 1U >= sizeof(starstruck_explorer_current_path))
            return 0;
    /* Check it is a folder first, into the scratch list, so a bad path
     * leaves the shown folder untouched. */
    if (!starstruck_vfs_list_directory(&starstruck_vfs_state, path,
            starstruck_explorer_top_entries, STARSTRUCK_VFS_MAX_NODES, &count))
        return 0;
    for (i = 0U; path[i] != '\0'; ++i)
        starstruck_explorer_current_path[i] = path[i];
    starstruck_explorer_current_path[i] = '\0';
    starstruck_explorer_page = 0U;
    starstruck_explorer_selected_row = 0U;
    starstruck_explorer_last_click_index = (size_t)-1;
    starstruck_explorer_menu_state.open = 0U;
    refresh_explorer_listing();
    return 1;
}

static int explorer_go_up(void)
{
    size_t length = explorer_path_length(), slash;
    if (length <= 1U)
        return 0;
    slash = length;
    while (slash > 0U && starstruck_explorer_current_path[slash - 1U] != '/')
        --slash;
    if (slash <= 1U)
        starstruck_explorer_current_path[1] = '\0';
    else
        starstruck_explorer_current_path[slash - 1U] = '\0';
    starstruck_explorer_page = 0U;
    starstruck_explorer_selected_row = 0U;
    starstruck_explorer_last_click_index = (size_t)-1;
    refresh_explorer_listing();
    return 1;
}

/* Open entry `index` of the folder: go into a folder, or open a file in
 * Notepad. */
static int explorer_open_index(size_t index)
{
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
    const struct starstruck_vfs_entry *entry;
    size_t path_length = explorer_path_length(), name_length = 0U, i;
    if (index >= starstruck_explorer_entry_count)
        return 0;
    entry = &starstruck_explorer_entries[index];
    while (entry->name[name_length] != '\0')
        ++name_length;
    if (path_length + (path_length > 1U ? 1U : 0U) + name_length >= sizeof(path))
        return 0;
    for (i = 0U; i < path_length; ++i)
        path[i] = starstruck_explorer_current_path[i];
    if (path_length > 1U)
        path[path_length++] = '/';
    for (i = 0U; i < name_length; ++i)
        path[path_length++] = entry->name[i];
    path[path_length] = '\0';
    if (entry->type == STARSTRUCK_VFS_DIRECTORY)
        return explorer_show_folder(path);
    return desktop_explorer_open_in_notepad(path, path_length);
}

static void explorer_begin_rename(void);

/*
 * Make "New-folder" (or "New-file.txt"), then "New-folder-2" and so on.
 * Names cannot hold spaces yet, so a dash stands in for one. The new item
 * is selected and its rename starts at once, as in Windows.
 */
static int explorer_create(int folder)
{
    char name[STARSTRUCK_VFS_NAME_CAPACITY];
    uint32_t number;
    size_t i;
    for (number = 1U; number < 100U; ++number) {
        const char *base = folder ? "New-folder" : "New-file";
        size_t n = 0U;
        int made;
        while (base[n] != '\0') {
            name[n] = base[n];
            ++n;
        }
        if (number > 1U) {
            name[n++] = '-';
            if (number >= 10U)
                name[n++] = (char)('0' + number / 10U);
            name[n++] = (char)('0' + number % 10U);
        }
        if (!folder) {
            name[n++] = '.'; name[n++] = 't'; name[n++] = 'x'; name[n++] = 't';
        }
        name[n] = '\0';
        made = folder ?
            starstruck_vfs_create_directory(&starstruck_vfs_state,
                starstruck_explorer_current_path, name) :
            starstruck_vfs_create_file(&starstruck_vfs_state,
                starstruck_explorer_current_path, name);
        if (!made)
            continue;
        refresh_explorer_listing();
        for (i = 0U; i < starstruck_explorer_entry_count; ++i) {
            size_t k = 0U;
            while (k <= n && starstruck_explorer_entries[i].name[k] == name[k])
                ++k;
            if (k > n) {
                starstruck_explorer_page = i / STARSTRUCK_EXPLORER_PAGE_SIZE;
                starstruck_explorer_selected_row = i % STARSTRUCK_EXPLORER_PAGE_SIZE;
                explorer_begin_rename();
                return 1;
            }
        }
        return 1;
    }
    explorer_set_status(folder ? "Could not make a folder: no room left." :
        "Could not make a file: no room left.", folder ? 38U : 36U);
    return 1;
}

static void explorer_ask_delete(void);
static void explorer_confirm_delete(void);

static int desktop_explorer_click(
    const struct starstruck_pointer_state *pointer)
{
    struct starstruck_desktop_rect body;
    struct starstruck_explorer_view view;
    struct starstruck_explorer_hit hit;
    size_t index;

    desktop_window_body(&body);
    explorer_fill_view(&view);
    hit = starstruck_explorer_hit_test(&view, body.width, body.height,
        pointer->x - body.x, pointer->y - body.y);

    /* With the right-click menu open, a click picks from it or closes it. */
    if (view.menu.open != 0U) {
        starstruck_explorer_menu_state.open = 0U;
        if (hit.kind != STARSTRUCK_EXPLORER_HIT_MENU)
            return 1;
        index = starstruck_explorer_page * STARSTRUCK_EXPLORER_PAGE_SIZE +
            starstruck_explorer_selected_row;
        switch (hit.index) {
        case STARSTRUCK_EXPLORER_MENU_OPEN:
            (void)explorer_open_index(index);
            return 1;
        case STARSTRUCK_EXPLORER_MENU_RENAME:
            explorer_begin_rename();
            return 1;
        case STARSTRUCK_EXPLORER_MENU_DELETE:
            explorer_ask_delete();
            return 1;
        case STARSTRUCK_EXPLORER_MENU_NEW_FOLDER:
            (void)explorer_create(1);
            return 1;
        case STARSTRUCK_EXPLORER_MENU_NEW_FILE:
            (void)explorer_create(0);
            return 1;
        default:
            return 1;
        }
    }

    /* While a rename or delete waits, only Delete (to confirm) answers. */
    if (view.busy != 0U) {
        if (starstruck_explorer_delete_pending != 0U &&
            hit.kind == STARSTRUCK_EXPLORER_HIT_BUTTON &&
            hit.index == STARSTRUCK_EXPLORER_BUTTON_DELETE) {
            explorer_confirm_delete();
            return 1;
        }
        return 0;
    }

    switch (hit.kind) {
    case STARSTRUCK_EXPLORER_HIT_BUTTON:
        if (!starstruck_explorer_button_enabled(&view, hit.index))
            return 0;
        switch (hit.index) {
        case STARSTRUCK_EXPLORER_BUTTON_UP:
            return explorer_go_up();
        case STARSTRUCK_EXPLORER_BUTTON_NEW_FOLDER:
            return explorer_create(1);
        case STARSTRUCK_EXPLORER_BUTTON_NEW_FILE:
            return explorer_create(0);
        case STARSTRUCK_EXPLORER_BUTTON_RENAME:
            explorer_begin_rename();
            return 1;
        case STARSTRUCK_EXPLORER_BUTTON_DELETE:
            explorer_ask_delete();
            return 1;
        default:
            return 0;
        }
    case STARSTRUCK_EXPLORER_HIT_ROW:
        index = starstruck_explorer_page * STARSTRUCK_EXPLORER_PAGE_SIZE + hit.index;
        /* A second click on the same item within half a second opens it. */
        if (index == starstruck_explorer_last_click_index &&
            hit.index == starstruck_explorer_selected_row &&
            starstruck_timer_ticks - starstruck_explorer_last_click_tick <= 50U) {
            starstruck_explorer_last_click_index = (size_t)-1;
            return explorer_open_index(index);
        }
        starstruck_explorer_last_click_index = index;
        starstruck_explorer_last_click_tick = starstruck_timer_ticks;
        if (starstruck_explorer_selected_row == hit.index)
            return 0;
        starstruck_explorer_selected_row = hit.index;
        return 1;
    case STARSTRUCK_EXPLORER_HIT_PREVIOUS_PAGE:
    case STARSTRUCK_EXPLORER_HIT_NEXT_PAGE:
        if (!starstruck_explorer_page_move(&starstruck_explorer_page,
                starstruck_explorer_entry_count,
                hit.kind == STARSTRUCK_EXPLORER_HIT_NEXT_PAGE ? 1 : -1))
            return 0;
        starstruck_explorer_selected_row = 0U;
        return 1;
    case STARSTRUCK_EXPLORER_HIT_PLACE:
        if (hit.index == 0U)
            return explorer_show_folder("/");
        {
            const struct starstruck_vfs_entry *folder =
                starstruck_explorer_place(&view, hit.index);
            char path[STARSTRUCK_VFS_PATH_CAPACITY];
            size_t i;
            if (folder == 0)
                return 0;
            path[0] = '/';
            for (i = 0U; folder->name[i] != '\0' && i + 2U < sizeof(path); ++i)
                path[i + 1U] = folder->name[i];
            path[i + 1U] = '\0';
            return explorer_show_folder(path);
        }
    default:
        return 0;
    }
}

/*
 * A right click in File Explorer: on an item, select it and offer Open,
 * Rename and Delete; on empty space, offer New folder and New file.
 * Returns 1 when the window must be redrawn.
 */
static int desktop_explorer_right_click(
    const struct starstruck_pointer_state *pointer)
{
    struct starstruck_desktop_rect body;
    struct starstruck_explorer_view view;
    struct starstruck_explorer_hit hit;
    int32_t x, y;

    desktop_window_body(&body);
    x = pointer->x - body.x;
    y = pointer->y - body.y;
    if (x < 0 || y < 0 || (uint32_t)x >= body.width || (uint32_t)y >= body.height)
        return 0;
    if (starstruck_explorer_rename_active != 0U ||
        starstruck_explorer_delete_pending != 0U)
        return 0;
    starstruck_explorer_menu_state.open = 0U;
    explorer_fill_view(&view);
    hit = starstruck_explorer_hit_test(&view, body.width, body.height, x, y);
    if (hit.kind == STARSTRUCK_EXPLORER_HIT_ROW) {
        starstruck_explorer_selected_row = hit.index;
        starstruck_explorer_last_click_index = (size_t)-1;
        starstruck_explorer_menu_open(&starstruck_explorer_menu_state,
            body.width, body.height, x, y, 1);
        return 1;
    }
    if (x >= STARSTRUCK_EXPLORER_CONTENT_X && y >= STARSTRUCK_EXPLORER_ROW_Y &&
        y < (int32_t)body.height - 26) {
        starstruck_explorer_menu_open(&starstruck_explorer_menu_state,
            body.width, body.height, x, y, 0);
        return 1;
    }
    return 0;
}

static void desktop_draw_explorer(struct starstruck_renderer2d *target)
{
    struct starstruck_desktop_rect body;
    struct starstruck_explorer_view view;
    desktop_window_body(&body);
    explorer_fill_view(&view);
    starstruck_explorer_draw(target, body.x, body.y, body.width, body.height, &view);
}

static int split_vfs_path(
    const char *path,
    size_t length,
    char parent[STARSTRUCK_VFS_PATH_CAPACITY],
    char name[STARSTRUCK_VFS_NAME_CAPACITY])
{
    size_t slash = length;
    size_t name_length;
    size_t i;
    size_t parent_length;

    if (path == 0 || length == 0U ||
        length >= STARSTRUCK_VFS_PATH_CAPACITY || path[0] != '/')
        return 0;
    while (slash > 0U && path[slash - 1U] != '/')
        --slash;
    if (slash == 0U || slash == length)
        return 0;

    name_length = length - slash;
    if (name_length == 0U || name_length >= STARSTRUCK_VFS_NAME_CAPACITY)
        return 0;
    parent_length = slash == 1U ? 1U : slash - 1U;
    for (i = 0U; i < parent_length; ++i)
        parent[i] = path[i];
    parent[parent_length] = '\0';
    for (i = 0U; i < name_length; ++i)
        name[i] = path[slash + i];
    name[name_length] = '\0';
    return 1;
}

/*
 * Turn what was typed after cd or ls into a full path: "/notes" as it is,
 * "notes" inside the current folder, ".." one folder up, "." or nothing
 * the current folder. Returns the path's length, or 0 if it is too long.
 */
static size_t terminal_resolve_path(const char *arguments, size_t length,
                                    char path[STARSTRUCK_VFS_PATH_CAPACITY])
{
    return starstruck_terminal_app_resolve(starstruck_explorer_current_path,
        arguments, length, path, STARSTRUCK_VFS_PATH_CAPACITY);
}

static int terminal_command_cd(
    void *context, const char *arguments, size_t length)
{
    struct starstruck_vfs_entry entries[STARSTRUCK_VFS_MAX_NODES];
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
    size_t count = 0U, i, path_length;
    (void)context;

    if (length == 0U) {
        path[0] = '/';
        path[1] = '\0';
        path_length = 1U;
    } else {
        path_length = terminal_resolve_path(arguments, length, path);
    }
    if (path_length == 0U) {
        set_terminal_status("cd: that path is too long", 25U);
        return 0;
    }
    if (!starstruck_vfs_list_directory(
            &starstruck_vfs_state, path, entries,
            STARSTRUCK_VFS_MAX_NODES, &count)) {
        set_terminal_status("cd: no such folder", 18U);
        return 0;
    }
    for (i = 0U; i <= path_length; ++i)
        starstruck_explorer_current_path[i] = path[i];
    starstruck_explorer_page = 0U;
    refresh_explorer_listing();
    /* The prompt now shows the new folder, so nothing is printed. */
    return 0;
}

static int terminal_command_pwd(
    void *context, const char *arguments, size_t length)
{
    size_t path_length = 0U;
    (void)context;
    (void)arguments;
    (void)length;
    while (path_length < sizeof(starstruck_explorer_current_path) &&
           starstruck_explorer_current_path[path_length] != '\0')
        ++path_length;
    set_terminal_status(starstruck_explorer_current_path, path_length);
    return 0;
}

static int terminal_command_ls(
    void *context, const char *arguments, size_t length)
{
    struct starstruck_vfs_entry entries[STARSTRUCK_VFS_MAX_NODES];
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
    char line[STARSTRUCK_TERMINAL_OUTPUT_LINE_CAPACITY];
    size_t count = 0U, i, used = 0U;
    (void)context;

    if (terminal_resolve_path(arguments, length, path) == 0U) {
        set_terminal_status("ls: that path is too long", 25U);
        return 0;
    }
    if (!starstruck_vfs_list_directory(
            &starstruck_vfs_state, path, entries,
            STARSTRUCK_VFS_MAX_NODES, &count)) {
        set_terminal_status("ls: no such folder", 18U);
        return 0;
    }
    if (count == 0U) {
        set_terminal_status("(empty folder)", 14U);
        return 0;
    }
    /* Names side by side, folders ending in "/", a new line when full. */
    for (i = 0U; i < count; ++i) {
        size_t name_length = 0U, j;
        size_t need;
        while (entries[i].name[name_length] != '\0')
            ++name_length;
        need = name_length +
            (entries[i].type == STARSTRUCK_VFS_DIRECTORY ? 1U : 0U);
        if (used != 0U && used + 2U + need >= sizeof(line)) {
            set_terminal_status(line, used);
            used = 0U;
        }
        if (used != 0U) {
            line[used++] = ' ';
            line[used++] = ' ';
        }
        for (j = 0U; j < name_length && used + 2U < sizeof(line); ++j)
            line[used++] = entries[i].name[j];
        if (entries[i].type == STARSTRUCK_VFS_DIRECTORY && used + 1U < sizeof(line))
            line[used++] = '/';
        line[used] = '\0';
    }
    if (used != 0U)
        set_terminal_status(line, used);
    return 0;
}

static int terminal_path_contains(const char *parent, const char *child)
{
    size_t i = 0U;
    if (parent == 0 || child == 0)
        return 0;
    if (parent[0] == '/' && parent[1] == '\0')
        return child[0] == '/';
    while (parent[i] != '\0' && parent[i] == child[i])
        ++i;
    return parent[i] == '\0' &&
        (child[i] == '\0' || child[i] == '/');
}

static int terminal_command_rm(
    void *context, const char *arguments, size_t length)
{
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
    (void)context;
    if (length == 0U || terminal_resolve_path(arguments, length, path) <= 1U) {
        set_terminal_status("rm: say which file or folder", 28U);
        return 0;
    }
    if (terminal_path_contains(path, starstruck_explorer_current_path)) {
        set_terminal_status("Cannot remove current directory", 31U);
        return 0;
    }
    if (!starstruck_vfs_delete(&starstruck_vfs_state, path)) {
        set_terminal_status("rm: no such file, or the folder is not empty", 44U);
        return 0;
    }
    refresh_explorer_listing();
    set_terminal_status("Entry removed", 13U);
    return 0;
}

static int terminal_command_mv(
    void *context, const char *arguments, size_t length)
{
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
    char name[STARSTRUCK_VFS_NAME_CAPACITY];
    size_t path_length = 0U;
    size_t name_length = 0U;
    size_t i;
    (void)context;
    while (path_length < length && arguments[path_length] != ' ' &&
           arguments[path_length] != '\t')
        ++path_length;
    i = path_length;
    while (i < length && (arguments[i] == ' ' || arguments[i] == '\t'))
        ++i;
    if (path_length == 0U || path_length >= sizeof(path) || i >= length) {
        set_terminal_status("mv path or name invalid", 23U);
        return 0;
    }
    while (i < length && arguments[i] != ' ' && arguments[i] != '\t') {
        if (name_length + 1U >= sizeof(name)) {
            set_terminal_status("mv name too long", 16U);
            return 0;
        }
        name[name_length++] = arguments[i++];
    }
    while (i < length && (arguments[i] == ' ' || arguments[i] == '\t'))
        ++i;
    if (i != length || name_length == 0U) {
        set_terminal_status("mv expects one new name", 23U);
        return 0;
    }
    if (terminal_resolve_path(arguments, path_length, path) <= 1U) {
        set_terminal_status("mv path or name invalid", 23U);
        return 0;
    }
    name[name_length] = '\0';
    if (terminal_path_contains(path, starstruck_explorer_current_path)) {
        set_terminal_status("Cannot rename current path", 26U);
        return 0;
    }
    if (!starstruck_vfs_rename(&starstruck_vfs_state, path, name)) {
        set_terminal_status("mv failed", 9U);
        return 0;
    }
    refresh_explorer_listing();
    set_terminal_status("Entry renamed", 13U);
    return 0;
}

static int terminal_command_mkdir(
    void *context, const char *arguments, size_t length)
{
    char full[STARSTRUCK_VFS_PATH_CAPACITY];
    char parent[STARSTRUCK_VFS_PATH_CAPACITY];
    char name[STARSTRUCK_VFS_NAME_CAPACITY];
    size_t full_length;
    (void)context;
    full[0] = '\0';
    full_length = length != 0U ?
        terminal_resolve_path(arguments, length, full) : 0U;
    if (!split_vfs_path(full, full_length, parent, name) ||
        !starstruck_vfs_create_directory(
            &starstruck_vfs_state, parent, name)) {
        set_terminal_status("mkdir: could not make that folder", 33U);
        return 0;
    }
    set_terminal_status("Directory created", 17U);
    refresh_explorer_listing();
    return 0;
}

static int terminal_command_touch(
    void *context, const char *arguments, size_t length)
{
    char full[STARSTRUCK_VFS_PATH_CAPACITY];
    char parent[STARSTRUCK_VFS_PATH_CAPACITY];
    char name[STARSTRUCK_VFS_NAME_CAPACITY];
    size_t full_length;
    (void)context;
    full[0] = '\0';
    full_length = length != 0U ?
        terminal_resolve_path(arguments, length, full) : 0U;
    if (!split_vfs_path(full, full_length, parent, name) ||
        !starstruck_vfs_create_file(&starstruck_vfs_state, parent, name)) {
        set_terminal_status("touch: could not make that file", 31U);
        return 0;
    }
    set_terminal_status("File created", 12U);
    refresh_explorer_listing();
    return 0;
}

static int terminal_command_cat(
    void *context, const char *arguments, size_t length)
{
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
    char content[STARSTRUCK_VFS_CONTENT_CAPACITY];
    size_t content_length = 0U;
    (void)context;
    if (length == 0U || terminal_resolve_path(arguments, length, path) == 0U) {
        set_terminal_status("cat: say which file", 19U);
        return 0;
    }
    if (!starstruck_vfs_read_file(
            &starstruck_vfs_state, path, content,
            sizeof(content), &content_length)) {
        set_terminal_status("cat: no such file", 17U);
        return 0;
    }
    set_terminal_status(content, content_length);
    return 0;
}

static int terminal_command_write(
    void *context, const char *arguments, size_t length)
{
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
    char parent[STARSTRUCK_VFS_PATH_CAPACITY];
    char name[STARSTRUCK_VFS_NAME_CAPACITY];
    size_t path_length = 0U, full_length;
    size_t content_offset;
    (void)context;

    path[0] = '\0';
    while (path_length < length && arguments[path_length] != ' ' &&
           arguments[path_length] != '\t')
        ++path_length;
    full_length = path_length != 0U ?
        terminal_resolve_path(arguments, path_length, path) : 0U;
    if (!split_vfs_path(path, full_length, parent, name)) {
        set_terminal_status("write path invalid", 18U);
        return 0;
    }
    content_offset = path_length;
    while (content_offset < length &&
           (arguments[content_offset] == ' ' ||
            arguments[content_offset] == '\t'))
        ++content_offset;
    if (length - content_offset > STARSTRUCK_VFS_CONTENT_CAPACITY) {
        set_terminal_status("Content too long", 16U);
        return 0;
    }

    (void)starstruck_vfs_create_file(
        &starstruck_vfs_state, parent, name);
    if (!starstruck_vfs_write_file(
            &starstruck_vfs_state, path,
            arguments + content_offset, length - content_offset)) {
        set_terminal_status("write failed", 12U);
        return 0;
    }
    set_terminal_status("File written", 12U);
    refresh_explorer_listing();
    return 0;
}

static void browser_set_text_page(const char *title, const char *content)
{
    size_t i;
    for (i = 0U; i + 1U < sizeof(starstruck_browser_title) &&
         title[i] != '\0'; ++i)
        starstruck_browser_title[i] = title[i];
    starstruck_browser_title[i] = '\0';
    for (i = 0U; i + 1U < sizeof(starstruck_browser_content) &&
         content[i] != '\0'; ++i)
        starstruck_browser_content[i] = content[i];
    starstruck_browser_content[i] = '\0';
    starstruck_browser_content_length = i;
}

static int browser_address_equals(const char *value)
{
    size_t i = 0U;
    while (value[i] != '\0' && starstruck_browser_address[i] == value[i])
        ++i;
    return value[i] == '\0' && starstruck_browser_address[i] == '\0';
}

static int browser_address_starts_with(const char *prefix)
{
    size_t i = 0U;
    while (prefix[i] != '\0') {
        if (starstruck_browser_address[i] != prefix[i])
            return 0;
        ++i;
    }
    return 1;
}

static void browser_navigate(void)
{
    if (starstruck_browser_address_length == 0U ||
        browser_address_equals("about:starstruckos")) {
        browser_set_text_page(
            "StarstruckOS",
            "Welcome to StarstruckOS. This local page confirms the browser shell is active.");
    } else if (browser_address_equals("about:help")) {
        browser_set_text_page(
            "Browser help",
            "Use Ctrl+L to enter an address. Local routes: about:starstruckos, about:help, and file:///path. HTTP networking is not available yet.");
    } else if (browser_address_starts_with("file:///")) {
        char path[STARSTRUCK_VFS_PATH_CAPACITY];
        size_t source = 8U;
        size_t length = 1U;
        path[0] = '/';
        while (starstruck_browser_address[source] != '\0' &&
               length + 1U < sizeof(path))
            path[length++] = starstruck_browser_address[source++];
        path[length] = '\0';
        if (starstruck_browser_address[source] != '\0' ||
            !starstruck_vfs_read_file(
                &starstruck_vfs_state, path, starstruck_browser_content,
                sizeof(starstruck_browser_content),
                &starstruck_browser_content_length)) {
            browser_set_text_page("Local file not found", "The requested VFS file could not be opened.");
        } else {
            size_t i;
            const char *title = "Local file";
            for (i = 0U; i + 1U < sizeof(starstruck_browser_title) &&
                 title[i] != '\0'; ++i)
                starstruck_browser_title[i] = title[i];
            starstruck_browser_title[i] = '\0';
            if (starstruck_browser_content_length <
                sizeof(starstruck_browser_content))
                starstruck_browser_content[starstruck_browser_content_length] = '\0';
        }
    } else if (browser_address_starts_with("http://") ||
               browser_address_starts_with("https://")) {
        browser_set_text_page(
            "Network not ready",
            "The browser shell is active, but the network stack and HTTP client are not implemented yet.");
    } else {
        browser_set_text_page(
            "Page not found",
            "Try about:starstruckos, about:help, or file:///path.");
    }
}

/* The dock slot to light up for a hover target, or the slot count for none. */
static uint32_t desktop_hover_dock_slot(enum starstruck_desktop_hit target)
{
    return starstruck_desktop_hit_dock_slot(target);
}

/* The renderer's name for a hovered orb or caption button. */
static uint32_t desktop_hover_control(enum starstruck_desktop_hit target)
{
    switch (target) {
    case STARSTRUCK_DESKTOP_HIT_START_ORB:
        return STARSTRUCK_RENDERER2D_HOVER_START_ORB;
    case STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE:
        return STARSTRUCK_RENDERER2D_HOVER_MINIMIZE;
    case STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE:
        return STARSTRUCK_RENDERER2D_HOVER_MAXIMIZE;
    case STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE:
        return STARSTRUCK_RENDERER2D_HOVER_CLOSE;
    default:
        return STARSTRUCK_RENDERER2D_HOVER_NONE;
    }
}

/* The window body, where apps draw, for the window that is on screen. */
static void desktop_window_body(struct starstruck_desktop_rect *body)
{
    const struct starstruck_desktop_rect *window =
        &starstruck_desktop_manager_state.window;
    body->x = window->x + STARSTRUCK_DESKTOP_WINDOW_BODY_X;
    body->y = window->y + STARSTRUCK_DESKTOP_WINDOW_BODY_Y;
    body->width = window->width > STARSTRUCK_DESKTOP_WINDOW_FRAME * 2U ?
        window->width - STARSTRUCK_DESKTOP_WINDOW_FRAME * 2U : 0U;
    body->height = window->height > STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT +
        STARSTRUCK_DESKTOP_WINDOW_FRAME ? window->height -
        STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT - STARSTRUCK_DESKTOP_WINDOW_FRAME : 0U;
}

/* Seconds since boot, for Fyxa WRAITH's timed pauses (the PIT runs at 100 Hz). */
static uint64_t desktop_seconds(void)
{
    return starstruck_timer_ticks / 100U;
}

/* Settings: fill in the facts its System page shows, then draw it. */
static void desktop_draw_settings(struct starstruck_renderer2d *target)
{
    struct starstruck_settings_info info;
    struct starstruck_desktop_rect body;
    desktop_window_body(&body);
    info.memory_total_kib = starstruck_physical_memory.managed_pages * 4U;
    info.memory_used_kib = starstruck_physical_memory.allocated_pages * 4U;
    info.screen_width = target->info->width;
    info.screen_height = target->info->height;
    /* The PIT runs at 100 Hz (pit_start above). */
    info.uptime_seconds = starstruck_timer_ticks / 100U;
    info.keeps_after_restart =
        starstruck_user_data_state == STARSTRUCK_USER_DATA_ON ? 1U : 0U;
    info.live_mode = starstruck_user_data_state == STARSTRUCK_USER_DATA_LIVE ? 1U : 0U;
    starstruck_settings_draw(target, body.x, body.y, body.width, body.height,
        &starstruck_settings_app, &info);
    if (starstruck_settings_app.page == STARSTRUCK_SETTINGS_PAGE_SOUND &&
        body.width > (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X + 12U)
        starstruck_sound_page_draw(target,
            body.x + STARSTRUCK_SETTINGS_CONTENT_X, body.y,
            body.width - (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X - 12U,
            body.height, &starstruck_sound_page_state);
    if (starstruck_settings_app.page == STARSTRUCK_SETTINGS_PAGE_UPDATES &&
        body.width > (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X + 12U)
        starstruck_updates_page_draw(target,
            body.x + STARSTRUCK_SETTINGS_CONTENT_X, body.y,
            body.width - (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X - 12U,
            body.height, &starstruck_updates_page_state);
    if (starstruck_settings_app.page == STARSTRUCK_SETTINGS_PAGE_SECURITY &&
        body.width > (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X + 12U)
        starstruck_security_page_draw(target,
            body.x + STARSTRUCK_SETTINGS_CONTENT_X, body.y,
            body.width - (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X - 12U,
            body.height, &starstruck_security_page_state);
    if (starstruck_settings_app.page == STARSTRUCK_SETTINGS_PAGE_PROTECTION &&
        body.width > (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X + 12U) {
        (void)starstruck_protection_page_tick(&starstruck_protection_page_state,
            desktop_seconds());
        starstruck_protection_page_draw(target,
            body.x + STARSTRUCK_SETTINGS_CONTENT_X, body.y,
            body.width - (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X - 12U,
            body.height,
            starstruck_settings_accent_rgb(starstruck_settings_app.accent),
            &starstruck_protection_page_state, desktop_seconds());
    }
}

/* Read the update state again for Settings > Updates. */
static void desktop_updates_refresh(void)
{
    /* A fresh visit starts without the last press's message. */
    starstruck_updates_page_state.result = STARSTRUCK_UPDATES_PAGE_RESULT_NONE;
    starstruck_updates_page_state.rollback_armed = 0U;
    starstruck_updates_page_refresh(&starstruck_updates_page_state,
        &starstruck_update_backend_state);
}

/* Read the protection state again for Settings > Security. */
static void desktop_security_refresh(void)
{
    /* A fresh visit starts without the last press's message or question. */
    starstruck_security_page_state.result = STARSTRUCK_SECURITY_PAGE_RESULT_NONE;
    starstruck_security_page_state.recovery_armed = 0U;
    starstruck_security_page_refresh(&starstruck_security_page_state,
        &starstruck_security_backend_state);
}

/* Read the sound devices again for the Sound page and the sound menu. */
static void desktop_sound_refresh(void)
{
    starstruck_sound_page_refresh(&starstruck_sound_page_state,
        &starstruck_audio_backend_state);
    (void)starstruck_audio_menu_refresh(&starstruck_audio_menu_state,
        &starstruck_audio_backend_state);
}

/* Task Manager: what it shows, read from state the kernel already keeps. */
static void desktop_task_manager_info(struct starstruck_taskmgr_info *info)
{
    size_t i;
    const struct starstruck_task_manager *tasks =
        &starstruck_task_runtime_state.manager;
    info->open_apps = starstruck_desktop_manager_open_apps(
        &starstruck_desktop_manager_state);
    info->active_app = (uint32_t)starstruck_desktop_manager_state.active_app;
    info->window_visible = starstruck_desktop_manager_state.window_visible;
    info->memory_total_kib = starstruck_physical_memory.managed_pages * 4U;
    info->memory_used_kib = starstruck_physical_memory.allocated_pages * 4U;
    info->tasks_running = 0U;
    info->tasks_ready = 0U;
    info->tasks_waiting = 0U;
    for (i = 0U; i < tasks->capacity && i < STARSTRUCK_TASK_MAX_COUNT; ++i) {
        if (tasks->tasks[i].state == STARSTRUCK_TASK_RUNNING)
            ++info->tasks_running;
        else if (tasks->tasks[i].state == STARSTRUCK_TASK_READY)
            ++info->tasks_ready;
        else if (tasks->tasks[i].state == STARSTRUCK_TASK_BLOCKED)
            ++info->tasks_waiting;
    }
    /* The PIT runs at 100 Hz (pit_start above). */
    info->uptime_seconds = starstruck_timer_ticks / 100U;
}

static int desktop_task_manager_visible(void)
{
    return starstruck_desktop_manager_ready != 0U &&
        starstruck_desktop_manager_state.window_visible != 0U &&
        starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_TASK_MANAGER;
}

static void desktop_draw_task_manager(struct starstruck_renderer2d *target)
{
    struct starstruck_taskmgr_info info;
    struct starstruck_desktop_rect body;
    desktop_window_body(&body);
    desktop_task_manager_info(&info);
    (void)starstruck_taskmgr_sample(&starstruck_task_manager_app, &info);
    starstruck_taskmgr_draw(target, body.x, body.y, body.width, body.height,
        &starstruck_task_manager_app, &info);
}

static int desktop_calculator_visible(void)
{
    return starstruck_desktop_manager_ready != 0U &&
        starstruck_desktop_manager_state.window_visible != 0U &&
        starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_CALCULATOR;
}

static void desktop_draw_calculator(struct starstruck_renderer2d *target)
{
    struct starstruck_desktop_rect body;
    desktop_window_body(&body);
    starstruck_calc_draw(target, body.x, body.y, body.width, body.height,
        &starstruck_calculator_app);
}

static int desktop_notepad_visible(void)
{
    return starstruck_desktop_manager_ready != 0U &&
        starstruck_desktop_manager_state.window_visible != 0U &&
        starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_NOTEPAD;
}

static void desktop_draw_terminal(struct starstruck_renderer2d *target)
{
    struct starstruck_desktop_rect body;
    desktop_window_body(&body);
    starstruck_terminal_app_draw(target, body.x, body.y, body.width, body.height,
        &starstruck_terminal_output_state, starstruck_explorer_current_path,
        starstruck_terminal.line);
}

static void desktop_draw_notepad(struct starstruck_renderer2d *target)
{
    struct starstruck_desktop_rect body;
    desktop_window_body(&body);
    starstruck_notepad_draw(target, body.x, body.y, body.width, body.height,
        &starstruck_notepad_app);
}

/*
 * Save the note: to its file when it has one, else to the first free
 * /noteN.txt. With a user data disk, the change then reaches the disk on
 * the desktop task's next pass (user_data_sync); without one, notes last
 * until restart.
 */
static void desktop_notepad_save(void)
{
    struct starstruck_notepad_state *pad = &starstruck_notepad_app;
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
    char name[16];
    uint32_t i, n, number;
    int ok = 0;

    path[0] = '\0';
    if (pad->path[0] != '\0') {
        for (i = 0U; pad->path[i] != '\0' && i + 1U < sizeof(path); ++i)
            path[i] = pad->path[i];
        path[i] = '\0';
        ok = starstruck_vfs_write_file(&starstruck_vfs_state, path,
            pad->text, pad->length);
    } else {
        for (number = 1U; number < 100U && ok == 0; ++number) {
            n = 0U;
            name[n++] = 'n'; name[n++] = 'o'; name[n++] = 't'; name[n++] = 'e';
            if (number >= 10U)
                name[n++] = (char)('0' + number / 10U);
            name[n++] = (char)('0' + number % 10U);
            name[n++] = '.'; name[n++] = 't'; name[n++] = 'x'; name[n++] = 't';
            name[n] = '\0';
            if (!starstruck_vfs_create_file(&starstruck_vfs_state, "/", name))
                continue;
            path[0] = '/';
            for (i = 0U; i <= n; ++i)
                path[i + 1U] = name[i];
            ok = starstruck_vfs_write_file(&starstruck_vfs_state, path,
                pad->text, pad->length);
            break;
        }
    }
    starstruck_notepad_saved(pad, path, ok);
    refresh_explorer_listing();
}

/* The speaker button at the right end of the taskbar. */
static void desktop_draw_tray(struct starstruck_renderer2d *target)
{
    const struct starstruck_desktop_layout *layout =
        &starstruck_desktop_layout_state;
    const struct starstruck_audio_snapshot *sound =
        &starstruck_audio_menu_state.snapshot;
    if (layout->has_volume == 0U)
        return;
    starstruck_audio_draw_tray_button(target, layout->volume_button.x,
        layout->volume_button.y, layout->volume_button.width,
        starstruck_desktop_hover == STARSTRUCK_DESKTOP_HIT_VOLUME,
        layout->audio_menu_open,
        sound->volume[STARSTRUCK_AUDIO_OUTPUT],
        sound->muted[STARSTRUCK_AUDIO_OUTPUT]);
}

/* Draw the whole desktop scene (wallpaper, taskbar, window, start menu). */
/*
 * Draw one app's window at `window`. The app bodies find their area with
 * desktop_window_body(), which reads the focused window, so for a window
 * under it that rectangle is swapped in while it is drawn and then put
 * back. Each app has one window, so its own state draws it either way.
 */
static void desktop_draw_app_window(struct starstruck_renderer2d *target,
    enum starstruck_desktop_app app, const struct starstruck_desktop_rect *window)
{
    struct starstruck_desktop_rect focused =
        starstruck_desktop_manager_state.window;
    starstruck_desktop_manager_state.window = *window;
    starstruck_renderer2d_app_window(
        target,
        window->x, window->y, window->width, window->height,
        (uint32_t)app,
        starstruck_explorer_current_path,
        starstruck_explorer_entries,
        starstruck_explorer_entry_count,
        starstruck_explorer_page,
        starstruck_explorer_selected_row,
        0U, "", "", 0U, 0U, /* text files open in Notepad now */
        starstruck_explorer_status,
        starstruck_terminal.line,
        &starstruck_terminal_output_state,
        starstruck_terminal_status,
        starstruck_browser_address,
        starstruck_browser_title,
        starstruck_browser_content,
        starstruck_browser_content_length,
        starstruck_browser_address_focus);
    if (app == STARSTRUCK_DESKTOP_APP_SETTINGS)
        desktop_draw_settings(target);
    else if (app == STARSTRUCK_DESKTOP_APP_TASK_MANAGER)
        desktop_draw_task_manager(target);
    else if (app == STARSTRUCK_DESKTOP_APP_CALCULATOR)
        desktop_draw_calculator(target);
    else if (app == STARSTRUCK_DESKTOP_APP_NOTEPAD)
        desktop_draw_notepad(target);
    else if (app == STARSTRUCK_DESKTOP_APP_TERMINAL)
        desktop_draw_terminal(target);
    else if (app == STARSTRUCK_DESKTOP_APP_FILE_EXPLORER)
        desktop_draw_explorer(target);
    starstruck_desktop_manager_state.window = focused;
}

static void desktop_draw_scene(struct starstruck_renderer2d *target)
{
    if (starstruck_live_screen == STARSTRUCK_LIVE_SCREEN_WELCOME) {
        starstruck_renderer2d_live_welcome(target, starstruck_live_focus,
            starstruck_live_hover);
        return;
    }
    if (starstruck_live_screen == STARSTRUCK_LIVE_SCREEN_INSTALL) {
        starstruck_renderer2d_live_install(target, starstruck_live_hover);
        return;
    }
    if (starstruck_setup_active != 0U) {
        starstruck_setup_draw(target, &starstruck_setup_app);
        return;
    }

    /* Locked: the lock screen is all there is, whatever is redrawn. */
    if (starstruck_desktop_locked != 0U) {
        starstruck_renderer2d_lock_screen(target,
            starstruck_renderer2d_account_label());
        return;
    }
    starstruck_renderer2d_set_hover_control(target,
        desktop_hover_control(starstruck_desktop_hover));
    {
        /* A button for each pinned app, then each other open app. */
        enum starstruck_desktop_app apps[STARSTRUCK_DESKTOP_DOCK_SLOTS];
        uint8_t ids[STARSTRUCK_DESKTOP_DOCK_SLOTS];
        uint32_t count = starstruck_desktop_manager_taskbar(
            &starstruck_desktop_manager_state, apps,
            STARSTRUCK_DESKTOP_DOCK_SLOTS), i;
        for (i = 0U; i < count; ++i)
            ids[i] = (uint8_t)apps[i];
        (void)starstruck_renderer2d_set_taskbar(target, ids, count);
    }
    starstruck_renderer2d_set_clock(target, starstruck_clock_time_text,
        starstruck_clock_date_text);
    starstruck_renderer2d_desktop_taskbar_hover(
        target,
        starstruck_desktop_manager_running_mask(
            &starstruck_desktop_manager_state),
        starstruck_desktop_manager_focused_slot(
            &starstruck_desktop_manager_state),
        desktop_hover_dock_slot(starstruck_desktop_hover));
    desktop_draw_tray(target);
    {
        /*
         * Windows under the focused one first, bottom of the pile first.
         * Their caption buttons never glow: the pointer belongs to the
         * focused window.
         */
        enum starstruck_desktop_app apps[STARSTRUCK_DESKTOP_APP_LAST];
        struct starstruck_desktop_rect rects[STARSTRUCK_DESKTOP_APP_LAST];
        uint32_t count = starstruck_desktop_manager_background(
            &starstruck_desktop_manager_state, apps, rects,
            STARSTRUCK_DESKTOP_APP_LAST), i;
        starstruck_renderer2d_set_hover_control(target,
            STARSTRUCK_RENDERER2D_HOVER_NONE);
        for (i = 0U; i < count; ++i)
            desktop_draw_app_window(target, apps[i], &rects[i]);
        starstruck_renderer2d_set_hover_control(target,
            desktop_hover_control(starstruck_desktop_hover));
    }
    /* Aero Snap: where the dragged window lands if it is let go now. */
    if (starstruck_desktop_manager_state.dragging != 0U) {
        struct starstruck_desktop_rect snap;
        if (starstruck_desktop_manager_snap_rect(
                &starstruck_desktop_layout_state,
                starstruck_desktop_manager_state.snap, &snap))
            starstruck_renderer2d_snap_preview(target, snap.x, snap.y,
                snap.width, snap.height);
    }
    if (starstruck_desktop_manager_state.window_visible != 0U)
        desktop_draw_app_window(target,
            starstruck_desktop_manager_state.active_app,
            &starstruck_desktop_manager_state.window);
    starstruck_renderer2d_start_menu(target,
        &starstruck_desktop_layout_state);
    if (starstruck_desktop_layout_state.audio_menu_open != 0U)
        starstruck_audio_menu_draw(target,
            starstruck_desktop_layout_state.audio_menu.x,
            starstruck_desktop_layout_state.audio_menu.y,
            &starstruck_audio_menu_state);
    /* The right-click menu, with the row under the pointer lit. */
    starstruck_renderer2d_set_context_hover(target,
        starstruck_desktop_hover >= STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_0 &&
        starstruck_desktop_hover <= STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_3 ?
            (uint32_t)(starstruck_desktop_hover -
                STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_0) + 1U : 0U);
    starstruck_renderer2d_context_menu(target, &starstruck_desktop_layout_state);
    /* The name of the taskbar button under the pointer, on top of it all. */
    starstruck_renderer2d_taskbar_tooltip(target,
        &starstruck_desktop_layout_state,
        desktop_hover_dock_slot(starstruck_desktop_hover));
    desktop_draw_notice(target);
    /* Running live: say so the whole time, over everything. */
    if (starstruck_live_mode())
        starstruck_renderer2d_live_badge(target, &starstruck_desktop_layout_state);
}

static void desktop_redraw(void)
{
    /* Draw into the back buffer when there is one, else straight on screen. */
    struct starstruck_renderer2d *target = starstruck_desktop_back_ready != 0U ?
        &starstruck_desktop_back_renderer : &starstruck_desktop_renderer;

    if (starstruck_renderer_ready == 0U ||
        starstruck_desktop_manager_ready == 0U)
        return;

    starstruck_cursor_drawn = 0U;
    /* A full redraw covers any area that was waiting to be redrawn. */
    starstruck_desktop_damage_pending = 0U;
    if (starstruck_desktop_manager_state.active_app ==
        STARSTRUCK_DESKTOP_APP_FILE_EXPLORER) {
        refresh_explorer_listing();
        if (starstruck_explorer_entry_count == 0U)
            starstruck_explorer_selected_row = 0U;
        else if (starstruck_explorer_selected_row >=
                 STARSTRUCK_EXPLORER_PAGE_SIZE)
            starstruck_explorer_selected_row = STARSTRUCK_EXPLORER_PAGE_SIZE - 1U;
    }
    desktop_draw_scene(target);
    if (target != &starstruck_desktop_renderer &&
        !starstruck_renderer2d_present_rows(
            &starstruck_desktop_renderer, target, 0U,
            starstruck_desktop_renderer.info->height))
        kernel_panic("unable to show the desktop back buffer");
    if (target != &starstruck_desktop_renderer)
        starstruck_desktop_back_painted = 1U;
    cursor_draw_at(starstruck_pointer.x, starstruck_pointer.y);
    screen_show_all();
}

/*
 * Redraw only the part of the screen a hover target sits in (the taskbar
 * strip for dock icons and the orb, the title bar for caption buttons),
 * using the renderer's clip: the rest of the back buffer already holds the
 * last full frame. When that is not safe (no back buffer yet, a full redraw
 * already queued, or another glass surface reaching into that area), queue
 * a full redraw instead.
 */
static void desktop_add_damage(const struct starstruck_desktop_rect *area);

static void desktop_redraw_hover_area(enum starstruck_desktop_hit target)
{
    struct starstruck_renderer2d *back = &starstruck_desktop_back_renderer;
    const struct starstruck_desktop_layout *layout =
        &starstruck_desktop_layout_state;
    struct starstruck_desktop_rect damage;
    int alone;

    if (target == STARSTRUCK_DESKTOP_HIT_NONE ||
        starstruck_renderer_ready == 0U ||
        starstruck_desktop_manager_ready == 0U ||
        starstruck_desktop_redraw_pending != 0U)
        return;
    /* A right-click menu row: redraw the (solid) menu alone. */
    if (target >= STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_0 &&
        target <= STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_3) {
        if (layout->context_menu_open != 0U)
            desktop_add_damage(&layout->context_menu);
        return;
    }
    if (target == STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE ||
        target == STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE ||
        target == STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE)
        alone = starstruck_desktop_caption_redraw_alone(layout) &&
            starstruck_desktop_caption_damage(layout, &damage);
    else
        alone = starstruck_desktop_taskbar_redraw_alone(layout) &&
            starstruck_desktop_taskbar_damage(layout, &damage);
    if (starstruck_desktop_back_ready == 0U ||
        starstruck_desktop_back_painted == 0U || !alone ||
        damage.y < 0 ||
        (uint64_t)damage.y + damage.height >
            starstruck_desktop_renderer.info->height) {
        starstruck_desktop_redraw_pending = 1U;
        return;
    }
    starstruck_renderer2d_set_clip(back, damage.x, damage.y,
        damage.width, damage.height);
    desktop_draw_scene(back);
    starstruck_renderer2d_clear_clip(back);
    /* Put the screen back under the cursor before those rows are replaced. */
    cursor_restore_background();
    if (!starstruck_renderer2d_present_rows(&starstruck_desktop_renderer,
            back, (uint32_t)damage.y, damage.height))
        kernel_panic("unable to show the hover redraw");
    cursor_draw_at(starstruck_pointer.x, starstruck_pointer.y);
    screen_show(0, damage.y, starstruck_desktop_renderer.info->width, damage.height);
}

/* Add an area to the next partial redraw (the smallest box around both). */
static void desktop_add_damage(const struct starstruck_desktop_rect *area)
{
    int64_t left, top, right, bottom;
    if (area->width == 0U || area->height == 0U)
        return;
    if (starstruck_desktop_damage_pending == 0U) {
        starstruck_desktop_damage = *area;
        starstruck_desktop_damage_pending = 1U;
        return;
    }
    left = starstruck_desktop_damage.x < area->x ?
        starstruck_desktop_damage.x : area->x;
    top = starstruck_desktop_damage.y < area->y ?
        starstruck_desktop_damage.y : area->y;
    right = (int64_t)starstruck_desktop_damage.x +
        starstruck_desktop_damage.width;
    bottom = (int64_t)starstruck_desktop_damage.y +
        starstruck_desktop_damage.height;
    if ((int64_t)area->x + area->width > right)
        right = (int64_t)area->x + area->width;
    if ((int64_t)area->y + area->height > bottom)
        bottom = (int64_t)area->y + area->height;
    starstruck_desktop_damage.x = (int32_t)left;
    starstruck_desktop_damage.y = (int32_t)top;
    starstruck_desktop_damage.width = (uint32_t)(right - left);
    starstruck_desktop_damage.height = (uint32_t)(bottom - top);
}

/* Window shadows and button glows reach this far past the window. */
#define STARSTRUCK_DESKTOP_WINDOW_REACH 16

/* Queue the area a window covered before and after a drag step. */
static void desktop_add_window_move_damage(
    const struct starstruck_desktop_rect *before,
    const struct starstruck_desktop_rect *after)
{
    const struct starstruck_desktop_rect *both[2];
    uint32_t i;
    both[0] = before;
    both[1] = after;
    for (i = 0U; i < 2U; ++i) {
        struct starstruck_desktop_rect area = *both[i];
        area.x -= STARSTRUCK_DESKTOP_WINDOW_REACH;
        area.y -= STARSTRUCK_DESKTOP_WINDOW_REACH;
        area.width += 2U * STARSTRUCK_DESKTOP_WINDOW_REACH;
        area.height += 2U * STARSTRUCK_DESKTOP_WINDOW_REACH;
        desktop_add_damage(&area);
    }
}

/*
 * Something inside the open app's window changed (typed text, a moved
 * selection, a new status line). Queue just that window, title bar
 * included, for a partial redraw; with no window on screen, redraw it all.
 * Changes that open, close or switch apps are caught in the event loop,
 * which compares the window state before and after each step.
 */
static void desktop_window_changed(void)
{
    if (starstruck_desktop_manager_state.window_visible == 0U ||
        starstruck_desktop_manager_state.minimized != 0U) {
        starstruck_desktop_redraw_pending = 1U;
        return;
    }
    desktop_add_damage(&starstruck_desktop_manager_state.window);
}

/* What a step must not change without a full redraw (position may move). */
struct desktop_window_shape {
    enum starstruck_desktop_app active_app;
    uint32_t open_apps;
    uint32_t width, height;
    uint8_t visible, minimized, maximized, resizing;
};

static void desktop_window_shape_read(struct desktop_window_shape *shape)
{
    const struct starstruck_desktop_manager *m =
        &starstruck_desktop_manager_state;
    shape->active_app = m->active_app;
    shape->open_apps = m->open_apps;
    shape->width = m->window.width;
    shape->height = m->window.height;
    shape->visible = m->window_visible;
    shape->minimized = m->minimized;
    shape->maximized = m->maximized;
    shape->resizing = m->resizing;
}

static int desktop_window_shape_same(
    const struct desktop_window_shape *a, const struct desktop_window_shape *b)
{
    /* A resize in progress changes the size on purpose; the pointer
     * code queues the area it needs. */
    return a->active_app == b->active_app && a->open_apps == b->open_apps &&
        ((a->width == b->width && a->height == b->height) ||
         (a->resizing != 0U && b->resizing != 0U)) &&
        a->visible == b->visible && a->minimized == b->minimized &&
        a->maximized == b->maximized;
}

/*
 * Redraw only the queued area, under the renderer's clip, and copy just
 * those rows to the screen. The area is first grown to take in any glass
 * surface it touches, so the result matches a full redraw. Without a back
 * buffer holding a finished frame, do a full redraw instead.
 */
static void desktop_redraw_damage(void)
{
    struct starstruck_renderer2d *back = &starstruck_desktop_back_renderer;
    struct starstruck_desktop_rect damage = starstruck_desktop_damage;
    /* Title bars of the windows under the focused one are glass too. */
    struct starstruck_desktop_rect bars[STARSTRUCK_DESKTOP_APP_LAST];
    uint32_t bar_count = starstruck_desktop_manager_background(
        &starstruck_desktop_manager_state, 0, bars,
        STARSTRUCK_DESKTOP_APP_LAST), i;
    for (i = 0U; i < bar_count; ++i)
        bars[i].height = STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT;

    if (starstruck_desktop_damage_pending == 0U ||
        starstruck_renderer_ready == 0U ||
        starstruck_desktop_manager_ready == 0U)
        return;
    starstruck_desktop_damage_pending = 0U;
    if (starstruck_desktop_back_ready == 0U ||
        starstruck_desktop_back_painted == 0U ||
        starstruck_desktop_layout_ready == 0U ||
        !starstruck_desktop_expand_damage_with(
            &starstruck_desktop_layout_state, &damage, bars, bar_count)) {
        desktop_redraw();
        return;
    }
    starstruck_renderer2d_set_clip(back, damage.x, damage.y,
        damage.width, damage.height);
    desktop_draw_scene(back);
    starstruck_renderer2d_clear_clip(back);
    cursor_restore_background();
    if (!starstruck_renderer2d_present_rows(&starstruck_desktop_renderer,
            back, (uint32_t)damage.y, damage.height))
        kernel_panic("unable to show the window move");
    cursor_draw_at(starstruck_pointer.x, starstruck_pointer.y);
    screen_show(0, damage.y, starstruck_desktop_renderer.info->width, damage.height);
}

/* Track what the pointer rests on; redraw the old and new spots on change. */
static void desktop_update_hover(const struct starstruck_pointer_state *state)
{
    enum starstruck_desktop_hit target, previous;
    if (starstruck_desktop_layout_ready == 0U)
        return;
    target = starstruck_desktop_hover_target(
        &starstruck_desktop_layout_state, state->x, state->y);
    previous = starstruck_desktop_hover;
    if (target == previous)
        return;
    starstruck_desktop_hover = target;
    desktop_redraw_hover_area(previous);
    desktop_redraw_hover_area(target);
}

static int desktop_store_click(
    const struct starstruck_pointer_state *pointer)
{
    const struct starstruck_desktop_rect *window =
        &starstruck_desktop_manager_state.window;
    int64_t relative_y;
    enum starstruck_desktop_app app;

    if (pointer->x < window->x + STARSTRUCK_DESKTOP_WINDOW_BODY_X + 8 ||
        pointer->x >= window->x + STARSTRUCK_DESKTOP_WINDOW_BODY_X + 234)
        return 0;
    relative_y = (int64_t)pointer->y -
        ((int64_t)window->y + STARSTRUCK_DESKTOP_WINDOW_BODY_Y + 48);
    if (relative_y < 0 || relative_y >= 90)
        return 0;
    switch ((unsigned int)(relative_y / 30)) {
    case 0U:
        app = STARSTRUCK_DESKTOP_APP_FILE_EXPLORER;
        break;
    case 1U:
        app = STARSTRUCK_DESKTOP_APP_BROWSER;
        break;
    case 2U:
        app = STARSTRUCK_DESKTOP_APP_TERMINAL;
        break;
    default:
        return 0;
    }
    return starstruck_desktop_manager_launch_app(
        &starstruck_desktop_manager_state,
        &starstruck_desktop_layout_state, app);
}

/*
 * Presses, drags and releases that belong to the open sound menu. Returns 1
 * when the event was the menu's. Changes inside the menu redraw only the
 * menu and the taskbar (the speaker shows the volume); Advanced opens
 * Settings.
 */
static int desktop_audio_menu_pointer(
    const struct starstruck_mouse_event *event,
    const struct starstruck_pointer_state *state)
{
    struct starstruck_desktop_layout *layout = &starstruck_desktop_layout_state;
    struct starstruck_audio_menu *menu = &starstruck_audio_menu_state;
    const int32_t rx = state->x - layout->audio_menu.x;
    const int32_t ry = state->y - layout->audio_menu.y;
    const int left_down = (event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U;
    const int left_changed =
        (event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U;
    int inside, result = STARSTRUCK_AUDIO_MENU_NOTHING;

    if (layout->audio_menu_open == 0U) {
        menu->dragging = 0U;
        return 0;
    }
    inside = starstruck_desktop_hit_test(layout, state->x, state->y) ==
        STARSTRUCK_DESKTOP_HIT_AUDIO_MENU;
    if (menu->dragging != 0U) {
        /* A slider drag follows the pointer even outside the menu. */
        if (left_changed && !left_down)
            starstruck_audio_menu_release(menu);
        else if (event->delta_x != 0 || event->delta_y != 0)
            result = starstruck_audio_menu_drag(menu,
                &starstruck_audio_backend_state, rx, ry);
    } else if (inside && left_changed && left_down) {
        result = starstruck_audio_menu_press(menu,
            &starstruck_audio_backend_state, rx, ry);
    } else {
        return 0;
    }
    if (result == STARSTRUCK_AUDIO_MENU_ADVANCED) {
        (void)starstruck_desktop_layout_set_audio_menu_open(layout, 0U);
        menu->dragging = 0U;
        (void)starstruck_settings_show_page(&starstruck_settings_app,
            STARSTRUCK_SETTINGS_PAGE_SOUND);
        desktop_sound_refresh();
        (void)starstruck_desktop_manager_launch_app(
            &starstruck_desktop_manager_state, layout,
            STARSTRUCK_DESKTOP_APP_SETTINGS);
        starstruck_browser_address_focus = 0U;
        (void)starstruck_event_loop_set_terminal_focus(
            &starstruck_event_loop_state, 0);
        starstruck_desktop_redraw_pending = 1U;
    } else if (result == STARSTRUCK_AUDIO_MENU_REDRAW) {
        struct starstruck_desktop_rect area = layout->audio_menu;
        struct starstruck_desktop_rect taskbar;
        /* The menu's shadow reaches past its edge. */
        area.x -= STARSTRUCK_DESKTOP_WINDOW_REACH;
        area.y -= STARSTRUCK_DESKTOP_WINDOW_REACH;
        area.width += 2U * STARSTRUCK_DESKTOP_WINDOW_REACH;
        area.height += 2U * STARSTRUCK_DESKTOP_WINDOW_REACH;
        desktop_add_damage(&area);
        if (starstruck_desktop_taskbar_damage(layout, &taskbar))
            desktop_add_damage(&taskbar);
    }
    cursor_draw_at(state->x, state->y);
    return 1;
}

/*
 * Another app's window got the focus (a click, the taskbar, Alt+Tab, a
 * close): reset what belonged to the old one and set up the new one.
 * `was_open` is the open-apps mask from before the change.
 */
static void desktop_focus_changed(uint32_t was_open)
{
    starstruck_explorer_rename_active = 0U;
    starstruck_explorer_rename_buffer[0] = '\0';
    starstruck_explorer_rename_length = 0U;
    starstruck_explorer_delete_pending = 0U;
    starstruck_explorer_status_hold = 0U;
    if (starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_SETTINGS &&
        starstruck_settings_app.page == STARSTRUCK_SETTINGS_PAGE_SOUND)
        desktop_sound_refresh();
    if (starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_SETTINGS &&
        starstruck_settings_app.page == STARSTRUCK_SETTINGS_PAGE_UPDATES)
        desktop_updates_refresh();
    if (starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_SETTINGS &&
        starstruck_settings_app.page == STARSTRUCK_SETTINGS_PAGE_SECURITY)
        desktop_security_refresh();
    if (starstruck_desktop_manager_state.active_app ==
        STARSTRUCK_DESKTOP_APP_BROWSER) {
        if (starstruck_browser_initialized == 0U) {
            starstruck_browser_address[0] = '\0';
            starstruck_browser_address_length = 0U;
            starstruck_browser_address_focus = 1U;
            browser_set_text_page(
                "Start page",
                "Enter about:starstruckos, about:help, or a file:///path address.");
            starstruck_browser_initialized = 1U;
        } else {
            starstruck_browser_address_focus = 0U;
        }
    }
    /*
     * Start a fresh terminal only when it was not already open;
     * switching back to an open terminal keeps what it showed.
     */
    if (starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_TERMINAL &&
        (was_open & (1U << (STARSTRUCK_DESKTOP_APP_TERMINAL - 1U))) ==
            0U) {
        starstruck_tty_init(&starstruck_terminal);
        starstruck_terminal_output_clear(
            &starstruck_terminal_output_state);
        set_terminal_status("Type help to see the commands.", 30U);
    }
    if (!starstruck_event_loop_set_terminal_focus(
            &starstruck_event_loop_state,
            starstruck_desktop_manager_state.active_app ==
                STARSTRUCK_DESKTOP_APP_TERMINAL &&
            starstruck_desktop_manager_state.window_visible != 0U))
        kernel_panic("unable to update terminal keyboard focus");
    debug_write("STARSTRUCKOS: active desktop app changed\r\n");
}

/*
 * Power: what the start menu's Lock, Restart and Shut down buttons do.
 * The kernel has no ACPI power-off yet (Kernel core: read the FADT and
 * the DSDT's _S5 sleep type); until then Shut down powers off only under
 * QEMU, and otherwise shows that it is safe to switch the PC off.
 */

static void desktop_unlock(void)
{
    starstruck_desktop_locked = 0U;
    /* Keys go back to the Terminal if it is the window in front. */
    (void)starstruck_event_loop_set_terminal_focus(&starstruck_event_loop_state,
        starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_TERMINAL &&
        starstruck_desktop_manager_state.window_visible != 0U);
    starstruck_desktop_redraw_pending = 1U;
    debug_write("STARSTRUCKOS: desktop unlocked\r\n");
}

static void desktop_lock(void)
{
    starstruck_desktop_locked = 1U;
    (void)starstruck_desktop_layout_set_start_menu_open(
        &starstruck_desktop_layout_state, 0U);
    (void)starstruck_desktop_layout_set_audio_menu_open(
        &starstruck_desktop_layout_state, 0U);
    starstruck_audio_menu_state.dragging = 0U;
    starstruck_desktop_manager_state.dragging = 0U;
    /* Nothing typed on the lock screen may reach the Terminal. */
    (void)starstruck_event_loop_set_terminal_focus(&starstruck_event_loop_state, 0);
    starstruck_desktop_redraw_pending = 1U;
    debug_write("STARSTRUCKOS: desktop locked\r\n");
}

/* Fill the whole screen with a message card and show it at once. */
static void desktop_show_message(const char *title, const char *line)
{
    struct starstruck_renderer2d *target = starstruck_desktop_back_ready != 0U ?
        &starstruck_desktop_back_renderer : &starstruck_desktop_renderer;
    if (starstruck_renderer_ready == 0U)
        return;
    starstruck_renderer2d_clear_clip(target);
    starstruck_renderer2d_message_screen(target, title, line);
    if (target != &starstruck_desktop_renderer)
        (void)starstruck_renderer2d_present_rows(&starstruck_desktop_renderer,
            target, 0U, starstruck_desktop_renderer.info->height);
    screen_show_all();
}

/*
 * QEMU (or KVM under QEMU): the CPU names the hypervisor, and QEMU's
 * firmware configuration device answers "QEMU". Its ports are read only
 * once the CPU has said so, so a real PC never sees them touched.
 */
static int power_running_in_qemu(void)
{
    uint32_t a, b, c, d, i;
    char vendor[12], signature[4];
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                         : "a"(1U), "c"(0U));
    if ((c & (1U << 31)) == 0U)
        return 0;
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                         : "a"(0x40000000U), "c"(0U));
    for (i = 0U; i < 4U; ++i) {
        vendor[i] = (char)(b >> (i * 8U));
        vendor[4U + i] = (char)(c >> (i * 8U));
        vendor[8U + i] = (char)(d >> (i * 8U));
    }
    {
        static const char tcg[12] = {'T','C','G','T','C','G','T','C','G','T','C','G'};
        static const char kvm[12] = {'K','V','M','K','V','M','K','V','M',0,0,0};
        int is_tcg = 1, is_kvm = 1;
        for (i = 0U; i < 12U; ++i) {
            if (vendor[i] != tcg[i]) is_tcg = 0;
            if (vendor[i] != kvm[i]) is_kvm = 0;
        }
        if (!is_tcg && !is_kvm)
            return 0;
    }
    port_out16(0x510U, 0x0000U); /* fw_cfg: select the signature */
    for (i = 0U; i < 4U; ++i)
        signature[i] = (char)port_in8(0x511U);
    return signature[0] == 'Q' && signature[1] == 'E' &&
        signature[2] == 'M' && signature[3] == 'U';
}

static __attribute__((noreturn)) void power_halt_forever(void)
{
    for (;;)
        __asm__ __volatile__("cli; hlt" : : : "memory");
}

/*
 * Live mode RAM wipe (docs/architecture/live-image.md, stage L4). Prepared
 * once at boot in live mode only: a few pages for page tables that
 * identity-map all RAM, plus one stack page. At shut down or restart the
 * kernel shows a message, switches to those tables and that stack, zeroes
 * every range live_wipe.c plans, and then powers off or resets without
 * touching any kernel data again. A normal boot reserves nothing.
 */
extern uint8_t starstruck_kernel_writable_start[];
extern uint8_t starstruck_kernel_writable_end[];

struct live_wipe_job {
    struct starstruck_live_wipe_plan plan;
    uint32_t restart;
    uint32_t in_qemu;
};

static struct {
    struct starstruck_live_wipe_plan plan;
    uint64_t tables_physical;
    uint64_t stack_physical;
    uint32_t table_pages;
    uint32_t ready;
} starstruck_live_wipe_state;

static int power_running_in_qemu(void);

static int cpu_has_1g_pages(void)
{
    uint32_t a, b, c, d;
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                         : "a"(0x80000000U), "c"(0U));
    if (a < 0x80000001U)
        return 0;
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                         : "a"(0x80000001U), "c"(0U));
    return (d & (1U << 26)) != 0U;
}

static void live_wipe_prepare(const struct starstruck_boot_info *info)
{
    struct starstruck_live_wipe_plan *plan = &starstruck_live_wipe_state.plan;
    uint64_t writable_start = (uint64_t)(uintptr_t)starstruck_kernel_writable_start;
    uint64_t writable_end = (uint64_t)(uintptr_t)starstruck_kernel_writable_end;
    uint64_t limit, area = 0U;
    uint32_t table_pages, i;
    int huge = cpu_has_1g_pages();

    if (!starstruck_live_mode() || writable_end <= writable_start ||
        writable_start <= info->kernel_physical_base)
        return;
    plan->map = (const struct starstruck_memory_map_entry *)(uintptr_t)
        info->memory_map_physical_address;
    plan->map_count = info->memory_map_entry_count;
    plan->extra[0].base = writable_start;
    plan->extra[0].size = writable_end - writable_start;
    plan->extra[1].base = info->frame_metadata_physical_base;
    plan->extra[1].size = info->frame_metadata_size;
    plan->extra[2].base = info->kernel_stack_physical_base;
    plan->extra[2].size = info->kernel_stack_size;
    plan->extra_count = 3U;
    /* Kernel code and read-only data: never zeroed, but must stay mapped. */
    plan->keep[1].base = info->kernel_physical_base;
    plan->keep[1].size = writable_start - info->kernel_physical_base;
    /* The memory map the wipe walks: read during the wipe, never zeroed. */
    plan->keep[2].base = info->memory_map_physical_address;
    plan->keep[2].size = (uint64_t)info->memory_map_entry_count *
        sizeof(struct starstruck_memory_map_entry);
    plan->keep_count = 3U;
    limit = starstruck_live_wipe_limit(plan);
    table_pages = starstruck_live_wipe_table_pages(limit, huge);
    if (table_pages == 0U ||
        !starstruck_pmm_alloc_contiguous(&starstruck_physical_memory,
            (uint64_t)table_pages + 1U, &area)) {
        debug_write("STARSTRUCKOS: live mode: memory wipe could not be prepared\r\n");
        return;
    }
    for (i = 0U; i <= table_pages; ++i) {
        if (!starstruck_vmm_map_allocated_page(&starstruck_virtual_memory,
                &starstruck_physical_memory,
                area + (uint64_t)i * STARSTRUCK_LIVE_WIPE_PAGE_SIZE)) {
            debug_write("STARSTRUCKOS: live mode: memory wipe pages could not be mapped\r\n");
            return;
        }
    }
    if (!starstruck_live_wipe_build_tables((uint64_t *)(uintptr_t)area, area,
            table_pages, limit, huge)) {
        debug_write("STARSTRUCKOS: live mode: memory wipe tables could not be built\r\n");
        return;
    }
    plan->keep[0].base = area;
    plan->keep[0].size = ((uint64_t)table_pages + 1U) * STARSTRUCK_LIVE_WIPE_PAGE_SIZE;
    plan->limit = limit;
    starstruck_live_wipe_state.tables_physical = area;
    starstruck_live_wipe_state.stack_physical =
        area + (uint64_t)table_pages * STARSTRUCK_LIVE_WIPE_PAGE_SIZE;
    starstruck_live_wipe_state.table_pages = table_pages;
    starstruck_live_wipe_state.ready = 1U;
    debug_write("STARSTRUCKOS: live mode: memory wipe ready; reserved KiB: ");
    debug_write_u64(((uint64_t)table_pages + 1U) * 4U);
    debug_write("; reaches GiB: ");
    debug_write_u64(limit / STARSTRUCK_LIVE_WIPE_GIB);
    debug_write(huge ? "; 1 GiB pages\r\n" : "; 2 MiB pages\r\n");
}

static void live_wipe_zero(uint64_t base, uint64_t size)
{
    uint64_t words = size / 8U, bytes = size % 8U;
    void *destination = (void *)(uintptr_t)base;
    __asm__ __volatile__("cld; rep stosq"
                         : "+D"(destination), "+c"(words)
                         : "a"(0ULL) : "memory");
    __asm__ __volatile__("rep stosb"
                         : "+D"(destination), "+c"(bytes)
                         : "a"(0ULL) : "memory");
}

/*
 * Runs on the wipe stack under the wipe page tables with interrupts off.
 * Touches only *job (on the wipe stack), code, read-only data and I/O ports,
 * because everything else is being zeroed.
 */
static __attribute__((noreturn, used)) void live_wipe_run(const struct live_wipe_job *job)
{
    struct starstruck_live_wipe_cursor cursor = {0U, 0U, 0U};
    struct starstruck_live_wipe_range range;
    uint64_t total = 0U, ranges = 0U, start = read_tsc(), cycles;
    uint32_t i;

    debug_write("STARSTRUCKOS: live mode: wiping memory\r\n");
    while (starstruck_live_wipe_next(&job->plan, &cursor, &range)) {
        live_wipe_zero(range.base, range.size);
        total += range.size;
        ++ranges;
    }
    cycles = read_tsc() - start;
    debug_write("STARSTRUCKOS: live mode: memory wiped; bytes: ");
    debug_write_u64(total);
    debug_write("; ranges: ");
    debug_write_u64(ranges);
    debug_write("; tsc cycles: ");
    debug_write_u64(cycles);
    debug_write("\r\n");

    if (job->restart != 0U) {
        struct __attribute__((packed)) { uint16_t limit; uint64_t base; } no_idt = {0U, 0U};
        debug_write("STARSTRUCKOS: restarting\r\n");
        for (i = 0U; i < 100000U && (port_in8(0x64U) & 0x02U) != 0U; ++i)
            __asm__ __volatile__("pause");
        port_out8(0x64U, 0xFEU);
        for (i = 0U; i < 10000000U; ++i)
            __asm__ __volatile__("pause");
        __asm__ __volatile__("lidt %0; int3" : : "m"(no_idt) : "memory");
    } else {
        debug_write("STARSTRUCKOS: shutting down\r\n");
        if (job->in_qemu != 0U) {
            port_out16(0x604U, 0x2000U);
            port_out16(0xB004U, 0x2000U);
        }
        debug_write("STARSTRUCKOS: safe to turn off\r\n");
    }
    for (;;)
        __asm__ __volatile__("cli; hlt" : : : "memory");
}

/* Returns only when no wipe was prepared; the caller then goes on as usual. */
static void live_wipe_and_finish(int restart)
{
    struct live_wipe_job *job;
    uint64_t stack_top;

    if (!starstruck_live_mode())
        return;
    if (starstruck_live_wipe_state.ready == 0U) {
        debug_write("STARSTRUCKOS: live mode: no memory wipe prepared; RAM is not wiped\r\n");
        return;
    }
    desktop_show_message("Wiping memory",
        restart ? "Nothing from this session is kept. Restarting next."
                : "Nothing from this session is kept. Turn the PC off when the screen goes black.");
    stack_top = starstruck_live_wipe_state.stack_physical + STARSTRUCK_LIVE_WIPE_PAGE_SIZE;
    job = (struct live_wipe_job *)(uintptr_t)
        ((stack_top - sizeof(*job)) & ~(uint64_t)15U);
    job->plan = starstruck_live_wipe_state.plan;
    job->restart = restart ? 1U : 0U;
    job->in_qemu = power_running_in_qemu() ? 1U : 0U;
    __asm__ __volatile__(
        "cli\n\t"
        "mov %0, %%cr3\n\t"
        "mov %1, %%rsp\n\t"
        "mov %2, %%rdi\n\t"
        "call *%3\n\t"
        "ud2"
        :
        : "r"(starstruck_live_wipe_state.tables_physical),
          "r"(((uint64_t)(uintptr_t)job - 64U) & ~(uint64_t)15U),
          "r"((uint64_t)(uintptr_t)job),
          "r"(live_wipe_run)
        : "memory");
    __builtin_unreachable();
}

/*
 * QEMU test hook only: opt/starstruck/live-wipe-test in fw_cfg. "plant"
 * leaves known marker bytes in RAM; "wipe" plants them and shuts down, so
 * scripts/test-iso-boot.py can read guest RAM afterwards and check they are
 * gone. Never runs on a real PC (fw_cfg is read only under QEMU).
 */
static __attribute__((noreturn)) void desktop_shut_down(void);
static uint8_t starstruck_live_wipe_test_bss[64];

static void live_wipe_marker(volatile uint8_t *out)
{
    uint32_t i;
    for (i = 0U; i < 64U; ++i)
        out[i] = (uint8_t)((i * 37U + 11U) ^ 0xA5U);
}

static uint8_t qemu_fw_cfg_first_byte(const char *name)
{
    uint8_t raw[4];
    uint32_t count, entry, i;

    if (!power_running_in_qemu())
        return 0U;
    port_out16(0x510U, 0x0019U); /* file directory */
    for (i = 0U; i < 4U; ++i)
        raw[i] = port_in8(0x511U);
    count = ((uint32_t)raw[0] << 24) | ((uint32_t)raw[1] << 16) |
            ((uint32_t)raw[2] << 8) | raw[3];
    if (count > 256U)
        count = 256U;
    for (entry = 0U; entry < count; ++entry) {
        uint8_t record[64];
        int match = 1;
        for (i = 0U; i < 64U; ++i)
            record[i] = port_in8(0x511U);
        for (i = 0U; i < 56U; ++i) {
            if ((uint8_t)name[i] != record[8U + i]) {
                match = 0;
                break;
            }
            if (name[i] == '\0')
                break;
        }
        if (match && i < 56U && record[0] == 0U && record[1] == 0U &&
            (record[2] != 0U || record[3] != 0U)) {
            port_out16(0x510U, (uint16_t)(((uint16_t)record[4] << 8) | record[5]));
            return port_in8(0x511U);
        }
    }
    return 0U;
}

static void live_wipe_test_hook(void)
{
    uint8_t request;
    uint64_t kept = 0U, freed = 0U;
    volatile uint8_t on_stack[64];

    if (!starstruck_live_mode())
        return;
    request = qemu_fw_cfg_first_byte("opt/starstruck/live-wipe-test");
    if (request != (uint8_t)'p' && request != (uint8_t)'w')
        return;
    live_wipe_marker(starstruck_live_wipe_test_bss);
    live_wipe_marker(on_stack);
    if (starstruck_vmm_alloc_zeroed_page(&starstruck_virtual_memory,
            &starstruck_physical_memory, &kept))
        live_wipe_marker((volatile uint8_t *)(uintptr_t)kept);
    if (starstruck_vmm_alloc_zeroed_page(&starstruck_virtual_memory,
            &starstruck_physical_memory, &freed)) {
        live_wipe_marker((volatile uint8_t *)(uintptr_t)freed);
        (void)starstruck_vmm_free_page(&starstruck_virtual_memory,
            &starstruck_physical_memory, freed);
    }
    debug_write("STARSTRUCKOS: QEMU test run: live wipe markers planted\r\n");
    if (request == (uint8_t)'w')
        desktop_shut_down();
}

static __attribute__((noreturn)) void desktop_restart(void)

{
    uint32_t i;
    struct __attribute__((packed)) { uint16_t limit; uint64_t base; } no_idt = {0U, 0U};
    live_wipe_and_finish(1);
    desktop_show_message("Restarting", "See you in a moment.");
    debug_write("STARSTRUCKOS: restarting\r\n");
    __asm__ __volatile__("cli" : : : "memory");
    /* The keyboard controller's reset line, as PCs have had since the AT. */
    for (i = 0U; i < 100000U && (port_in8(0x64U) & 0x02U) != 0U; ++i)
        __asm__ __volatile__("pause");
    port_out8(0x64U, 0xFEU);
    for (i = 0U; i < 10000000U; ++i)
        __asm__ __volatile__("pause");
    /* Still here: an empty interrupt table turns a breakpoint into a reset. */
    __asm__ __volatile__("lidt %0; int3" : : "m"(no_idt) : "memory");
    power_halt_forever();
}

static __attribute__((noreturn)) void desktop_shut_down(void)
{
    live_wipe_and_finish(0);
    desktop_show_message("Shutting down", "");
    debug_write("STARSTRUCKOS: shutting down\r\n");
    if (power_running_in_qemu()) {
        /* QEMU's ACPI power-management control: sleep type 0 (S5) and
         * the enable bit, at the q35 and the older PC machine's ports. */
        port_out16(0x604U, 0x2000U);
        port_out16(0xB004U, 0x2000U);
    }
    desktop_show_message("It's now safe to turn off your PC",
        "StarstruckOS can't switch this PC off by itself yet.");
    debug_write("STARSTRUCKOS: safe to turn off\r\n");
    power_halt_forever();
}

/* Act on a power button the window manager saw pressed. */
static void desktop_power_request(void)
{
    uint8_t request = starstruck_desktop_manager_state.power_request;
    starstruck_desktop_manager_state.power_request = STARSTRUCK_DESKTOP_POWER_NONE;
    if (request == STARSTRUCK_DESKTOP_POWER_LOCK)
        desktop_lock();
    else if (request == STARSTRUCK_DESKTOP_POWER_RESTART)
        desktop_restart();
    else if (request == STARSTRUCK_DESKTOP_POWER_SHUT_DOWN)
        desktop_shut_down();
}

/*
 * A short line drawn over the desktop until the next click or key press,
 * for news the owner should see once, like setup not being saved; or 0.
 */
static const char *starstruck_desktop_notice;

static void desktop_draw_notice(struct starstruck_renderer2d *target)
{
    uint32_t width, screen_width;
    int32_t x;

    if (starstruck_desktop_notice == 0 || target->info == 0)
        return;
    screen_width = target->info->width;
    width = starstruck_renderer2d_text_width(starstruck_desktop_notice, 1U) + 32U;
    if (width + 16U > screen_width)
        width = screen_width > 16U ? screen_width - 16U : screen_width;
    x = (int32_t)((screen_width - width) / 2U);
    starstruck_renderer2d_round_rect(target, x, 16, width, 32U, 10U, 0x1B1F2AU, 235U);
    starstruck_renderer2d_text_fit(target, x + 16, 26, starstruck_desktop_notice,
        0xF2F4F8U, 1U, width - 32U);
}

/* Clear the notice on a click or key press; the press still counts. */
static void desktop_dismiss_notice(void)
{
    if (starstruck_desktop_notice == 0)
        return;
    starstruck_desktop_notice = 0;
    starstruck_desktop_redraw_pending = 1U;
}

/* The two saved copies of setup's finished note (setup_state.rs), as the
 * user data store has them; a length of 0 means that copy is not saved. */
struct setup_saved_slots {
    uint8_t a[STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE];
    uint8_t b[STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE];
    size_t a_length, b_length;
};

static void setup_load_slots(struct setup_saved_slots *slots)
{
    slots->a_length = starstruck_user_data_setup_load(STARSTRUCK_USER_DATA_SETUP_SLOT_A,
        slots->a) == STARSTRUCK_USER_DATA_STORE_OK ? sizeof(slots->a) : 0U;
    slots->b_length = starstruck_user_data_setup_load(STARSTRUCK_USER_DATA_SETUP_SLOT_B,
        slots->b) == STARSTRUCK_USER_DATA_STORE_OK ? sizeof(slots->b) : 0U;
}

/*
 * Desktop start, after user_data_load: does first-boot setup run? Decided
 * by setup_state.rs from the saved finished note and whether an account
 * name is saved (docs/security/FIRST_BOOT_SETUP.md). Returns 1 when setup
 * should show. Never logs a name.
 */
static int setup_needed_at_boot(void)
{
    struct setup_saved_slots slots;
    char user[STARSTRUCK_USER_DATA_USER_NAME_MAX + 1U];
    char display[STARSTRUCK_USER_DATA_DISPLAY_NAME_MAX + 1U];
    uint32_t has_account, decision;

    /* Started from the live disc's "Try it now": setup belongs to an
     * installed system, never to live mode, so nothing is read or saved for
     * it here (docs/security/FIRST_BOOT_SETUP.md, "Live mode"). */
    if (starstruck_live_mode()) {
        debug_write("STARSTRUCKOS: live mode: first-boot setup skipped; it runs after installing\r\n");
        return 0;
    }

    setup_load_slots(&slots);
    has_account = starstruck_user_data_account_load(user, sizeof(user), display,
        sizeof(display)) == STARSTRUCK_USER_DATA_STORE_OK ? 1U : 0U;
    decision = starstruck_setup_state_decide(
        slots.a_length != 0U ? slots.a : 0, slots.a_length,
        slots.b_length != 0U ? slots.b : 0, slots.b_length, has_account);
    /* desktop_account_name_load shows the saved name; only whether one
     * exists matters here. */
    user_data_bytes_zero(user, sizeof(user));
    user_data_bytes_zero(display, sizeof(display));
    switch (decision) {
    case STARSTRUCK_SETUP_DECIDE_LOGIN:
        debug_write("STARSTRUCKOS: first-boot setup already finished; saved account name loaded\r\n");
        return 0;
    case STARSTRUCK_SETUP_DECIDE_LOGIN_RECORD_MISMATCH:
        /* A power cut between saving the name and the finished note: keep
         * the account rather than run setup over it. */
        debug_write("STARSTRUCKOS: an account name is saved but setup's finished note is not; "
                    "keeping the account, setup not shown\r\n");
        return 0;
    case STARSTRUCK_SETUP_DECIDE_RECOVERY_NEEDED:
        debug_write("STARSTRUCKOS: setup's finished note is saved but no account name; "
                    "setup runs again\r\n");
        starstruck_setup_app.message =
            "Setup ran before, but no account name was found, so it runs again.";
        return 1;
    default:
        debug_write("STARSTRUCKOS: first-boot setup shown; no saved setup record or account yet\r\n");
        return 1;
    }
}

/*
 * Setup finished: save the account name, then the finished note (the note
 * last, so a power cut between the two keeps the name and never shows setup
 * over it). Says plainly on screen when it could not be saved.
 */
static void setup_save_finished(void)
{
    struct setup_saved_slots slots;
    uint8_t record[STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE];
    uint32_t slot = 0U;
    uint32_t name_result, record_result = STARSTRUCK_USER_DATA_STORE_INVALID;

    name_result = starstruck_user_data_account_save(starstruck_setup_app.user_name,
        starstruck_setup_app.display_name);
    setup_load_slots(&slots);
    if (name_result != STARSTRUCK_USER_DATA_STORE_INVALID &&
        starstruck_setup_state_next_record(
            slots.a_length != 0U ? slots.a : 0, slots.a_length,
            slots.b_length != 0U ? slots.b : 0, slots.b_length,
            STARSTRUCK_SETUP_RECORD_COMPLETE, record, sizeof(record), &slot) != 0U)
        record_result = starstruck_user_data_setup_save(
            slot == STARSTRUCK_SETUP_RECORD_SLOT_B ? STARSTRUCK_USER_DATA_SETUP_SLOT_B
                                                   : STARSTRUCK_USER_DATA_SETUP_SLOT_A,
            record);
    if (name_result == STARSTRUCK_USER_DATA_STORE_OK &&
        record_result == STARSTRUCK_USER_DATA_STORE_OK) {
        debug_write("STARSTRUCKOS: first-boot setup saved; it shows only on the first start\r\n");
        starstruck_desktop_notice = 0;
    } else if (name_result == STARSTRUCK_USER_DATA_STORE_UNTIL_RESTART &&
               record_result == STARSTRUCK_USER_DATA_STORE_UNTIL_RESTART) {
        debug_write("STARSTRUCKOS: first-boot setup kept until restart; nothing could be saved\r\n");
        starstruck_desktop_notice =
            "Nothing could be saved on this computer, so setup will show again after a restart.";
    } else {
        debug_write("STARSTRUCKOS: first-boot setup only partly saved\r\n");
        starstruck_desktop_notice =
            "Setup could not be fully saved. Some choices last only until you restart.";
    }
}

/*
 * Test images only (TEST SAVE, from user_data_test_save): finish setup the
 * way the owner would, with a test account, through the same save as
 * setup_finish, so the restart run can check that setup is skipped and the
 * name comes back.
 */
static void setup_test_finish(void)
{
    static const char user[] = "tester";
    static const char display[] = "Test User";
    uint32_t i;

    if (starstruck_setup_active == 0U)
        return;
    for (i = 0U; i < sizeof(user); ++i)
        starstruck_setup_app.user_name[i] = user[i];
    for (i = 0U; i < sizeof(display); ++i)
        starstruck_setup_app.display_name[i] = display[i];
    starstruck_setup_app.user_length = (uint8_t)(sizeof(user) - 1U);
    starstruck_setup_app.display_length = (uint8_t)(sizeof(display) - 1U);
    debug_write("STARSTRUCKOS: setup test finished setup with a test account\r\n");
    starstruck_renderer2d_set_saved_account_name(starstruck_setup_app.user_name,
        starstruck_setup_app.display_name);
    setup_save_finished();
    starstruck_setup_wipe(&starstruck_setup_app);
    starstruck_setup_active = 0U;
    starstruck_desktop_redraw_pending = 1U;
}

/*
 * Setup finished: hand its choices to the desktop's apps, save the account
 * name and the finished note, wipe setup's own copy (names and any password
 * are gone from setup's memory) and show the desktop. The password is never
 * saved.
 */
static void setup_finish(void)
{
    const struct starstruck_setup_choices *choices = &starstruck_setup_app.choices;
    struct starstruck_update_backend *updates = &starstruck_update_backend_state;

    starstruck_settings_app.privacy[STARSTRUCK_SETTINGS_LOCATION_SERVICES] =
        choices->location_services;
    starstruck_settings_app.privacy[STARSTRUCK_SETTINGS_NETWORK_TIME_SYNC] =
        choices->network_time_sync;
    starstruck_settings_app.privacy[STARSTRUCK_SETTINGS_DIAGNOSTIC_HISTORY_LOCAL] =
        choices->diagnostic_history;
    starstruck_settings_app.time_zone = choices->time_zone;
    if (updates->command != NULL) {
        (void)updates->command(updates->context,
            STARSTRUCK_UPDATE_SET_AUTO_CHECK, choices->update_check);
        (void)updates->command(updates->context,
            STARSTRUCK_UPDATE_SET_INSTALL_AUTOMATIC, choices->update_auto_install);
        (void)updates->command(updates->context,
            STARSTRUCK_UPDATE_SET_RECOVERY_POINT, choices->update_recovery_point);
    }
    starstruck_renderer2d_set_saved_account_name(starstruck_setup_app.user_name,
        starstruck_setup_app.display_name);
    debug_write("STARSTRUCKOS: first-boot setup finished\r\n");
    setup_save_finished();
    starstruck_setup_wipe(&starstruck_setup_app);
    starstruck_setup_active = 0U;
    starstruck_desktop_redraw_pending = 1U;
}

static void setup_pointer_event(
    const struct starstruck_mouse_event *event,
    const struct starstruck_pointer_state *state)
{
    if ((event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U &&
        (event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U &&
        starstruck_setup_click(&starstruck_setup_app,
            starstruck_desktop_renderer.info->width,
            starstruck_desktop_renderer.info->height, state->x, state->y)) {
        if (starstruck_setup_finished(&starstruck_setup_app))
            setup_finish();
        starstruck_desktop_redraw_pending = 1U;
        return;
    }
    cursor_draw_at(state->x, state->y);
}

static void desktop_pointer_event(
    void *context,
    const struct starstruck_mouse_event *event,
    const struct starstruck_pointer_state *state)
{
    enum starstruck_desktop_app previous_app;
    struct starstruck_desktop_rect window_before;
    uint8_t was_dragging, was_resizing = 0U, was_visible;
    uint8_t snap_before = STARSTRUCK_DESKTOP_SNAP_NONE;
    uint32_t was_open = 0U;
    int changed = 0;
    (void)context;

    /* The live disc's first screen: light the tile under the pointer,
     * and a press on one chooses it. */
    if (starstruck_live_screen != STARSTRUCK_LIVE_SCREEN_NONE) {
        uint8_t under = (uint8_t)starstruck_live_choice_at(
            starstruck_desktop_renderer.info->width,
            starstruck_desktop_renderer.info->height, starstruck_live_screen,
            state->x, state->y);
        if ((event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U &&
            (event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U &&
            under != STARSTRUCK_LIVE_CHOICE_NONE) {
            desktop_live_choose(under);
            return;
        }
        if (under != starstruck_live_hover) {
            starstruck_live_hover = under;
            if (under != STARSTRUCK_LIVE_CHOICE_NONE &&
                under != STARSTRUCK_LIVE_CHOICE_BACK)
                starstruck_live_focus = under;
            starstruck_desktop_redraw_pending = 1U;
        }
        return;
    }

    if (starstruck_setup_active != 0U) {
        setup_pointer_event(event, state);
        return;
    }

    if ((event->changed_buttons & event->buttons) != 0U)
        desktop_dismiss_notice();

    /* Locked: only a press counts, and it unlocks. */
    if (starstruck_desktop_locked != 0U) {
        if ((event->changed_buttons & event->buttons) != 0U)
            desktop_unlock();
        return;
    }

    if (starstruck_desktop_manager_ready != 0U &&
        desktop_audio_menu_pointer(event, state))
        return;

    if (starstruck_desktop_manager_ready != 0U) {
        uint8_t audio_was_open = starstruck_desktop_layout_state.audio_menu_open;
        previous_app = starstruck_desktop_manager_state.active_app;
        window_before = starstruck_desktop_manager_state.window;
        was_dragging = starstruck_desktop_manager_state.dragging;
        was_resizing = starstruck_desktop_manager_state.resizing;
        snap_before = starstruck_desktop_manager_state.snap;
        was_visible = starstruck_desktop_manager_state.window_visible;
        was_open = starstruck_desktop_manager_open_apps(
            &starstruck_desktop_manager_state);
        starstruck_desktop_manager_state.now_ticks = starstruck_timer_ticks;
        changed = starstruck_desktop_manager_handle_pointer(
            &starstruck_desktop_manager_state,
            &starstruck_desktop_layout_state,
            event, state);
        /* Read the sound devices each time the menu opens; no polling. */
        if (audio_was_open == 0U &&
            starstruck_desktop_layout_state.audio_menu_open != 0U)
            starstruck_audio_menu_open(&starstruck_audio_menu_state,
                &starstruck_audio_backend_state);
        if (changed == 0 &&
            starstruck_desktop_manager_state.active_app ==
                STARSTRUCK_DESKTOP_APP_STORE &&
            (event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U &&
            (event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U)
            changed = desktop_store_click(state);
        if (changed == 0 &&
            starstruck_desktop_manager_state.window_visible != 0U &&
            starstruck_desktop_manager_state.active_app ==
                STARSTRUCK_DESKTOP_APP_SETTINGS &&
            (event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U &&
            (event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U) {
            struct starstruck_desktop_rect body;
            desktop_window_body(&body);
            changed = starstruck_settings_click(&starstruck_settings_app,
                body.width, body.height,
                state->x - body.x, state->y - body.y);
            /* Leaving Protection drops an open warning: nothing changes. */
            if (changed != 0 &&
                starstruck_settings_app.page != STARSTRUCK_SETTINGS_PAGE_PROTECTION)
                starstruck_protection_page_cancel(&starstruck_protection_page_state);
            if (starstruck_settings_app.page == STARSTRUCK_SETTINGS_PAGE_SOUND) {
                if (changed != 0)
                    desktop_sound_refresh();
                else if (body.width > (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X + 12U &&
                         starstruck_sound_page_click(&starstruck_sound_page_state,
                             &starstruck_audio_backend_state,
                             body.width - (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X - 12U,
                             body.height,
                             state->x - body.x - STARSTRUCK_SETTINGS_CONTENT_X,
                             state->y - body.y)) {
                    /* The taskbar speaker follows the new default device. */
                    (void)starstruck_audio_menu_refresh(&starstruck_audio_menu_state,
                        &starstruck_audio_backend_state);
                    changed = 1;
                }
            } else if (starstruck_settings_app.page ==
                       STARSTRUCK_SETTINGS_PAGE_UPDATES) {
                if (changed != 0)
                    desktop_updates_refresh();
                else if (body.width > (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X + 12U)
                    changed = starstruck_updates_page_click(
                        &starstruck_updates_page_state,
                        &starstruck_update_backend_state,
                        body.width - (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X - 12U,
                        body.height,
                        state->x - body.x - STARSTRUCK_SETTINGS_CONTENT_X,
                        state->y - body.y);
            } else if (starstruck_settings_app.page ==
                       STARSTRUCK_SETTINGS_PAGE_PROTECTION) {
                if (changed == 0 &&
                    body.width > (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X + 12U)
                    changed = starstruck_protection_page_click(
                        &starstruck_protection_page_state,
                        body.width - (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X - 12U,
                        body.height,
                        state->x - body.x - STARSTRUCK_SETTINGS_CONTENT_X,
                        state->y - body.y, desktop_seconds());
            } else if (starstruck_settings_app.page ==
                       STARSTRUCK_SETTINGS_PAGE_SECURITY) {
                if (changed != 0)
                    desktop_security_refresh();
                else if (body.width > (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X + 12U)
                    changed = starstruck_security_page_click(
                        &starstruck_security_page_state,
                        &starstruck_security_backend_state,
                        body.width - (uint32_t)STARSTRUCK_SETTINGS_CONTENT_X - 12U,
                        body.height,
                        state->x - body.x - STARSTRUCK_SETTINGS_CONTENT_X,
                        state->y - body.y);
            }
        }
        if (changed == 0 && desktop_task_manager_visible() &&
            (event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U &&
            (event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U) {
            struct starstruck_desktop_rect body;
            struct starstruck_taskmgr_info info;
            uint32_t end_app = 0U;
            int click;
            desktop_window_body(&body);
            desktop_task_manager_info(&info);
            click = starstruck_taskmgr_click(&starstruck_task_manager_app,
                &info, body.width, body.height,
                state->x - body.x, state->y - body.y, &end_app);
            if (click == STARSTRUCK_TASKMGR_CLICK_END_TASK)
                (void)starstruck_desktop_manager_end_app(
                    &starstruck_desktop_manager_state,
                    &starstruck_desktop_layout_state,
                    (enum starstruck_desktop_app)end_app);
            changed = click != STARSTRUCK_TASKMGR_CLICK_NONE;
        }
        if (changed == 0 && desktop_calculator_visible() &&
            (event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U &&
            (event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U) {
            struct starstruck_desktop_rect body;
            desktop_window_body(&body);
            changed = starstruck_calc_click(&starstruck_calculator_app,
                body.width, body.height, state->x - body.x, state->y - body.y);
        }
        if (changed == 0 && desktop_notepad_visible() &&
            (event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U &&
            (event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U) {
            struct starstruck_desktop_rect body;
            uint32_t action;
            desktop_window_body(&body);
            action = starstruck_notepad_click(&starstruck_notepad_app,
                body.width, body.height, state->x - body.x, state->y - body.y);
            if (action == STARSTRUCK_NOTEPAD_ACTION_SAVE)
                desktop_notepad_save();
            changed = action != STARSTRUCK_NOTEPAD_ACTION_NONE;
        }
        /*
         * A drag step that only moved the window: redraw just where it was
         * and where it is now (a full redraw costs far more on slow
         * machines). Ending the drag still does a full redraw.
         */
        /*
         * A resize step: the same, since the window only grows or shrinks
         * inside the area of both rectangles.
         */
        if (changed != 0 && was_resizing != 0U && was_visible != 0U &&
            starstruck_desktop_manager_state.resizing != 0U &&
            starstruck_desktop_manager_state.window_visible != 0U &&
            previous_app == starstruck_desktop_manager_state.active_app) {
            desktop_add_window_move_damage(&window_before,
                &starstruck_desktop_manager_state.window);
            return;
        }
        if (changed != 0 && was_dragging != 0U && was_visible != 0U &&
            starstruck_desktop_manager_state.dragging != 0U &&
            starstruck_desktop_manager_state.window_visible != 0U &&
            starstruck_desktop_manager_state.snap == snap_before &&
            previous_app == starstruck_desktop_manager_state.active_app &&
            window_before.width ==
                starstruck_desktop_manager_state.window.width &&
            window_before.height ==
                starstruck_desktop_manager_state.window.height) {
            enum starstruck_desktop_hit hover = starstruck_desktop_hover_target(
                &starstruck_desktop_layout_state, state->x, state->y);
            desktop_add_window_move_damage(&window_before,
                &starstruck_desktop_manager_state.window);
            /* The pointer moves with the title bar, so the hover rarely
             * changes; if it does, the old spot may be elsewhere. */
            if (hover != starstruck_desktop_hover) {
                starstruck_desktop_hover = hover;
                starstruck_desktop_redraw_pending = 1U;
            }
            return;
        }
        if (changed != 0) {
            starstruck_desktop_redraw_pending = 1U;
            /* The full redraw that is now queued draws the new hover too. */
            starstruck_desktop_hover = starstruck_desktop_hover_target(
                &starstruck_desktop_layout_state, state->x, state->y);
            /* Minimizing or restoring the only window changes no app,
             * but keyboard focus must still follow what is on screen. */
            if (previous_app != starstruck_desktop_manager_state.active_app ||
                was_visible != starstruck_desktop_manager_state.window_visible)
                desktop_focus_changed(was_open);
            return;
        }
    }

    /* Browser: a click in the address bar starts typing there, keeping the
     * address so it can be edited, like any browser. */
    if (starstruck_desktop_manager_ready != 0U &&
        starstruck_desktop_manager_state.window_visible != 0U &&
        starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_BROWSER &&
        (event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U &&
        (event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U) {
        const struct starstruck_desktop_rect *window =
            &starstruck_desktop_manager_state.window;
        int32_t bar_x = window->x + STARSTRUCK_DESKTOP_WINDOW_BODY_X + 8;
        int32_t bar_y = window->y + STARSTRUCK_DESKTOP_WINDOW_BODY_Y + 8;
        int32_t bar_right = window->x + (int32_t)window->width -
            (int32_t)STARSTRUCK_DESKTOP_WINDOW_FRAME - 8;
        int in_bar = state->x >= bar_x && state->x < bar_right &&
            state->y >= bar_y && state->y < bar_y + 28;
        if (in_bar != (starstruck_browser_address_focus != 0U) &&
            state->y >= window->y + STARSTRUCK_DESKTOP_WINDOW_BODY_Y) {
            starstruck_browser_address_focus = in_bar ? 1U : 0U;
            desktop_window_changed();
            return;
        }
    }

    if (starstruck_desktop_manager_ready != 0U &&
        starstruck_desktop_manager_state.window_visible != 0U &&
        starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_FILE_EXPLORER &&
        (event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_RIGHT) != 0U &&
        (event->buttons & STARSTRUCK_MOUSE_BUTTON_RIGHT) != 0U) {
        if (desktop_explorer_right_click(state)) {
            desktop_window_changed();
            return;
        }
    }

    if (starstruck_desktop_manager_ready != 0U &&
        starstruck_desktop_manager_state.window_visible != 0U &&
        starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_FILE_EXPLORER &&
        (event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U &&
        (event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) != 0U) {
        if (desktop_explorer_click(state)) {
            starstruck_desktop_redraw_pending = 1U;
            desktop_redraw();
            starstruck_desktop_redraw_pending = 0U;
            return;
        }
    }
    desktop_update_hover(state);
    cursor_draw_at(state->x, state->y);
}

static void explorer_set_status(const char *value, size_t length)
{
    size_t i;
    if (length >= sizeof(starstruck_explorer_status))
        length = sizeof(starstruck_explorer_status) - 1U;
    for (i = 0U; i < length; ++i)
        starstruck_explorer_status[i] = value[i];
    starstruck_explorer_status[length] = '\0';
    starstruck_explorer_status_hold = 1U;
}

static int desktop_explorer_selected_path(
    char path[STARSTRUCK_VFS_PATH_CAPACITY])
{
    size_t index = starstruck_explorer_page * STARSTRUCK_EXPLORER_PAGE_SIZE +
        starstruck_explorer_selected_row;
    size_t path_length = 0U;
    size_t name_length = 0U;
    size_t i;
    if (index >= starstruck_explorer_entry_count)
        return 0;
    while (path_length < sizeof(starstruck_explorer_current_path) &&
           starstruck_explorer_current_path[path_length] != '\0')
        ++path_length;
    while (starstruck_explorer_entries[index].name[name_length] != '\0')
        ++name_length;
    if (path_length == 0U || path_length >= sizeof(starstruck_explorer_current_path) ||
        path_length + (path_length > 1U ? 1U : 0U) + name_length >=
            STARSTRUCK_VFS_PATH_CAPACITY)
        return 0;
    for (i = 0U; i < path_length; ++i)
        path[i] = starstruck_explorer_current_path[i];
    if (path_length > 1U)
        path[path_length++] = '/';
    for (i = 0U; i < name_length; ++i)
        path[path_length + i] = starstruck_explorer_entries[index].name[i];
    path[path_length + name_length] = '\0';
    return 1;
}

static void explorer_update_rename_status(void)
{
    static const char prefix[] = "New name: ";
    char status[sizeof(starstruck_explorer_status)];
    size_t i, length = sizeof(prefix) - 1U;
    for (i = 0U; i < length; ++i)
        status[i] = prefix[i];
    for (i = 0U; i < starstruck_explorer_rename_length &&
         length + 1U < sizeof(status); ++i)
        status[length++] = starstruck_explorer_rename_buffer[i];
    /* A cursor, then how to finish. */
    {
        static const char hint[] = "_  Enter saves, Esc cancels";
        for (i = 0U; hint[i] != '\0' && length + 1U < sizeof(status); ++i)
            status[length++] = hint[i];
    }
    status[length] = '\0';
    explorer_set_status(status, length);
}

static void explorer_begin_rename(void)
{
    size_t index = starstruck_explorer_page * STARSTRUCK_EXPLORER_PAGE_SIZE +
        starstruck_explorer_selected_row;
    size_t i;
    if (index >= starstruck_explorer_entry_count) {
        explorer_set_status("Pick an item first", 18U);
        return;
    }
    for (i = 0U; i + 1U < sizeof(starstruck_explorer_rename_buffer) &&
         starstruck_explorer_entries[index].name[i] != '\0'; ++i)
        starstruck_explorer_rename_buffer[i] =
            starstruck_explorer_entries[index].name[i];
    starstruck_explorer_rename_buffer[i] = '\0';
    starstruck_explorer_rename_length = i;
    starstruck_explorer_rename_active = 1U;
    starstruck_explorer_delete_pending = 0U;
    explorer_update_rename_status();
}

static void explorer_finish_rename(void)
{
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
    int success = 0;
    if (starstruck_explorer_rename_length != 0U &&
        desktop_explorer_selected_path(path))
        success = starstruck_vfs_rename(
            &starstruck_vfs_state, path, starstruck_explorer_rename_buffer);
    starstruck_explorer_rename_active = 0U;
    starstruck_explorer_rename_buffer[0] = '\0';
    starstruck_explorer_rename_length = 0U;
    refresh_explorer_listing();
    if (success)
        explorer_set_status("Renamed", 7U);
    else
        explorer_set_status("Could not rename: that name is taken or not allowed", 51U);
}

static void explorer_ask_delete(void)
{
    static const char ask[] = "Delete it? Press Delete again or Enter. Esc keeps it.";
    size_t index = starstruck_explorer_page * STARSTRUCK_EXPLORER_PAGE_SIZE +
        starstruck_explorer_selected_row;
    if (index >= starstruck_explorer_entry_count) {
        explorer_set_status("Pick an item first", 18U);
        return;
    }
    starstruck_explorer_delete_pending = 1U;
    starstruck_explorer_rename_active = 0U;
    explorer_set_status(ask, sizeof(ask) - 1U);
}

static void explorer_confirm_delete(void)
{
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
    int success = desktop_explorer_selected_path(path) &&
        starstruck_vfs_delete(&starstruck_vfs_state, path);
    starstruck_explorer_delete_pending = 0U;
    if (success) {
        refresh_explorer_listing();
        starstruck_explorer_page = starstruck_explorer_page_clamp(
            starstruck_explorer_page, starstruck_explorer_entry_count);
        {
            size_t start = starstruck_explorer_page *
                STARSTRUCK_EXPLORER_PAGE_SIZE;
            size_t visible = start < starstruck_explorer_entry_count ?
                starstruck_explorer_entry_count - start : 0U;
            if (visible > STARSTRUCK_EXPLORER_PAGE_SIZE)
                visible = STARSTRUCK_EXPLORER_PAGE_SIZE;
            if (visible == 0U)
                starstruck_explorer_selected_row = 0U;
            else if (starstruck_explorer_selected_row >= visible)
                starstruck_explorer_selected_row = visible - 1U;
        }
        explorer_set_status("Deleted", 7U);
    } else {
        explorer_set_status("Could not delete: a folder must be empty first", 46U);
    }
}

/* Act on a choice on the live disc's first screens. */
static void desktop_live_choose(uint8_t choice)
{
    if (choice == STARSTRUCK_LIVE_CHOICE_TRY) {
        starstruck_live_screen = STARSTRUCK_LIVE_SCREEN_NONE;
        debug_write("STARSTRUCKOS: live welcome: try it now\r\n");
    } else if (choice == STARSTRUCK_LIVE_CHOICE_INSTALL) {
        starstruck_live_screen = STARSTRUCK_LIVE_SCREEN_INSTALL;
        debug_write("STARSTRUCKOS: live welcome: installer not available yet\r\n");
    } else if (choice == STARSTRUCK_LIVE_CHOICE_BACK) {
        starstruck_live_screen = STARSTRUCK_LIVE_SCREEN_WELCOME;
        starstruck_live_focus = STARSTRUCK_LIVE_CHOICE_TRY;
    } else {
        return;
    }
    starstruck_live_hover = STARSTRUCK_LIVE_CHOICE_NONE;
    starstruck_desktop_redraw_pending = 1U;
}

/* Keys on the live screens: arrows or Tab pick, Enter or Space choose;
 * on the installer screen Enter, Space, Esc or Backspace go back. */
static void desktop_live_key(const struct starstruck_keyboard_event *event)
{
    uint8_t key = event->scancode;
    if (event->pressed == 0U)
        return;
    if (starstruck_live_screen == STARSTRUCK_LIVE_SCREEN_INSTALL) {
        if (key == 0x1CU || key == 0x01U || key == 0x0EU || key == 0x39U)
            desktop_live_choose(STARSTRUCK_LIVE_CHOICE_BACK);
        return;
    }
    if (key == 0x1CU || (key == 0x39U && event->extended == 0U)) {
        desktop_live_choose(starstruck_live_focus);
        return;
    }
    if (key == 0x0FU || (event->extended != 0U &&
            (key == 0x4BU || key == 0x4DU || key == 0x48U || key == 0x50U))) {
        starstruck_live_focus = starstruck_live_focus == STARSTRUCK_LIVE_CHOICE_TRY ?
            STARSTRUCK_LIVE_CHOICE_INSTALL : STARSTRUCK_LIVE_CHOICE_TRY;
        starstruck_desktop_redraw_pending = 1U;
    }
}

static void desktop_keyboard_event(
    void *context,
    const struct starstruck_keyboard_event *event)
{
    (void)context;
    if (event == 0)
        return;

    /* The live disc's first screen takes every key until it is left. */
    if (starstruck_live_screen != STARSTRUCK_LIVE_SCREEN_NONE) {
        desktop_live_key(event);
        return;
    }

    /* Setup takes every key until it is finished; no shortcuts skip it. */
    if (starstruck_setup_active != 0U) {
        if (event->pressed != 0U &&
            starstruck_setup_key(&starstruck_setup_app, event->ascii,
                event->scancode, event->extended, event->modifiers)) {
            if (starstruck_setup_finished(&starstruck_setup_app))
                setup_finish();
            starstruck_desktop_redraw_pending = 1U;
        }
        return;
    }

    if (event->pressed != 0U)
        desktop_dismiss_notice();

    /* Locked: a key press unlocks, and does nothing else. */
    if (starstruck_desktop_locked != 0U) {
        if (event->pressed != 0U)
            desktop_unlock();
        return;
    }

    /*
     * The Windows key opens or closes the start menu when it is let go,
     * unless another key was pressed while it was held (a shortcut).
     */
    if (starstruck_event_loop_is_start_key(event)) {
        if (event->pressed != 0U) {
            if (starstruck_desktop_start_key_down == 0U)
                starstruck_desktop_start_key_used = 0U;
            starstruck_desktop_start_key_down = 1U;
            return;
        }
        if (starstruck_desktop_start_key_down != 0U &&
            starstruck_desktop_start_key_used == 0U &&
            starstruck_desktop_manager_ready != 0U &&
            starstruck_desktop_manager_toggle_start(
                &starstruck_desktop_manager_state,
                &starstruck_desktop_layout_state)) {
            starstruck_audio_menu_state.dragging = 0U;
            starstruck_desktop_redraw_pending = 1U;
        }
        starstruck_desktop_start_key_down = 0U;
        return;
    }
    if (event->pressed == 0U)
        return;
    if (starstruck_desktop_start_key_down != 0U)
        starstruck_desktop_start_key_used = 1U;

    /* Alt+F4 closes the focused window, as on Windows. */
    if (starstruck_event_loop_is_alt_f4(event)) {
        uint32_t was_open;
        if (starstruck_desktop_manager_ready == 0U)
            return;
        was_open = starstruck_desktop_manager_open_apps(
            &starstruck_desktop_manager_state);
        if (starstruck_desktop_manager_close_focused(
                &starstruck_desktop_manager_state,
                &starstruck_desktop_layout_state)) {
            desktop_focus_changed(was_open);
            starstruck_desktop_redraw_pending = 1U;
        }
        return;
    }

    /* Alt+Tab gives the focus to the window used before, as on Windows. */
    if (starstruck_event_loop_is_alt_tab(event)) {
        uint32_t was_open;
        if (starstruck_desktop_manager_ready == 0U)
            return;
        was_open = starstruck_desktop_manager_open_apps(
            &starstruck_desktop_manager_state);
        if (starstruck_desktop_manager_switch(
                &starstruck_desktop_manager_state,
                &starstruck_desktop_layout_state)) {
            (void)starstruck_desktop_layout_set_start_menu_open(
                &starstruck_desktop_layout_state, 0U);
            (void)starstruck_desktop_layout_set_audio_menu_open(
                &starstruck_desktop_layout_state, 0U);
            starstruck_audio_menu_state.dragging = 0U;
            desktop_focus_changed(was_open);
            starstruck_desktop_redraw_pending = 1U;
        }
        return;
    }

    /* Ctrl+Shift+Esc opens Task Manager from anywhere, as on Windows. */
    if (starstruck_event_loop_is_task_manager_key(event)) {
        if (starstruck_desktop_manager_ready != 0U &&
            starstruck_desktop_manager_launch_app(
                &starstruck_desktop_manager_state,
                &starstruck_desktop_layout_state,
                STARSTRUCK_DESKTOP_APP_TASK_MANAGER)) {
            (void)starstruck_desktop_layout_set_start_menu_open(
                &starstruck_desktop_layout_state, 0U);
            (void)starstruck_desktop_layout_set_audio_menu_open(
                &starstruck_desktop_layout_state, 0U);
            starstruck_audio_menu_state.dragging = 0U;
            starstruck_browser_address_focus = 0U;
            (void)starstruck_event_loop_set_terminal_focus(
                &starstruck_event_loop_state, 0);
            starstruck_desktop_redraw_pending = 1U;
        }
        return;
    }

    /* Esc closes an open menu (start, sound, right-click) before anything. */
    if (event->scancode == 0x01U && event->extended == 0U &&
        (starstruck_desktop_layout_state.audio_menu_open != 0U ||
         starstruck_desktop_layout_state.start_menu_open != 0U ||
         starstruck_desktop_layout_state.context_menu_open != 0U)) {
        starstruck_desktop_layout_close_context_menu(
            &starstruck_desktop_layout_state);
        (void)starstruck_desktop_layout_set_audio_menu_open(
            &starstruck_desktop_layout_state, 0U);
        (void)starstruck_desktop_layout_set_start_menu_open(
            &starstruck_desktop_layout_state, 0U);
        starstruck_audio_menu_state.dragging = 0U;
        starstruck_desktop_redraw_pending = 1U;
        return;
    }

    /*
     * With the start menu open, typing searches it: letters go in the
     * search box, Up and Down pick a row and Enter starts it. No key
     * reaches the window behind the menu.
     */
    if (starstruck_desktop_layout_state.start_menu_open != 0U &&
        starstruck_desktop_manager_ready != 0U) {
        struct starstruck_desktop_layout *layout = &starstruck_desktop_layout_state;
        int changed = 0;
        if (event->extended != 0U && event->scancode == 0x48U)
            changed = starstruck_desktop_start_search_move(layout, -1);
        else if (event->extended != 0U && event->scancode == 0x50U)
            changed = starstruck_desktop_start_search_move(layout, 1);
        else if (event->scancode == 0x1CU) {
            uint32_t app = starstruck_desktop_start_search_choice(layout);
            uint32_t was_open = starstruck_desktop_manager_open_apps(
                &starstruck_desktop_manager_state);
            if (app != 0U) {
                (void)starstruck_desktop_layout_set_start_menu_open(layout, 0U);
                (void)starstruck_desktop_manager_launch_app(
                    &starstruck_desktop_manager_state, layout,
                    (enum starstruck_desktop_app)app);
                desktop_focus_changed(was_open);
                starstruck_desktop_redraw_pending = 1U;
            }
            return;
        } else if (event->extended == 0U && event->scancode == 0x0EU)
            changed = starstruck_desktop_start_search_erase(layout);
        else if (event->extended == 0U && event->ascii != 0U &&
                 (event->modifiers & (STARSTRUCK_KEYBOARD_MOD_CTRL |
                                      STARSTRUCK_KEYBOARD_MOD_ALT)) == 0U)
            changed = starstruck_desktop_start_search_type(layout,
                (char)event->ascii);
        if (changed)
            desktop_add_damage(&layout->start_menu);
        return;
    }

    /*
     * Settings > Protection: while its warning, password step or message is
     * open, it takes every key (Esc and Enter keep the protection on).
     */
    if (starstruck_desktop_manager_ready != 0U &&
        starstruck_desktop_manager_state.window_visible != 0U &&
        starstruck_desktop_manager_state.active_app == STARSTRUCK_DESKTOP_APP_SETTINGS &&
        starstruck_settings_app.page == STARSTRUCK_SETTINGS_PAGE_PROTECTION &&
        starstruck_protection_page_key(&starstruck_protection_page_state,
            event->ascii, event->scancode, event->extended, event->modifiers,
            desktop_seconds())) {
        desktop_window_changed();
        return;
    }

    /*
     * Calculator: number keys, + - * / = Enter and Backspace work as on its
     * buttons; Esc starts over and Delete clears the number being typed.
     */
    if (desktop_calculator_visible()) {
        int used;
        if (event->scancode == 0x01U && event->extended == 0U)
            used = starstruck_calc_press(&starstruck_calculator_app,
                STARSTRUCK_CALC_KEY_CLEAR);
        else if (event->scancode == 0x53U && event->extended != 0U)
            used = starstruck_calc_press(&starstruck_calculator_app,
                STARSTRUCK_CALC_KEY_CLEAR_ENTRY);
        else if ((event->modifiers & STARSTRUCK_KEYBOARD_MOD_CTRL) != 0U)
            used = 0;
        else
            used = starstruck_calc_type(&starstruck_calculator_app, event->ascii);
        if (used)
            desktop_window_changed();
        return;
    }

    /*
     * Notepad: typing, arrows, Home/End (Ctrl for the whole note), Delete,
     * Ctrl+S to save and Ctrl+N for a new note.
     */
    if (desktop_notepad_visible()) {
        struct starstruck_desktop_rect body;
        struct starstruck_notepad_state *pad = &starstruck_notepad_app;
        uint32_t action = STARSTRUCK_NOTEPAD_ACTION_NONE, move = 0U;
        int ctrl = (event->modifiers & STARSTRUCK_KEYBOARD_MOD_CTRL) != 0U;
        desktop_window_body(&body);
        if (event->extended != 0U || event->ascii == 0U) {
            switch (event->scancode) {
            case 0x4BU: move = STARSTRUCK_NOTEPAD_MOVE_LEFT; break;
            case 0x4DU: move = STARSTRUCK_NOTEPAD_MOVE_RIGHT; break;
            case 0x48U: move = STARSTRUCK_NOTEPAD_MOVE_UP; break;
            case 0x50U: move = STARSTRUCK_NOTEPAD_MOVE_DOWN; break;
            case 0x47U: move = ctrl ? STARSTRUCK_NOTEPAD_MOVE_DOC_START :
                                      STARSTRUCK_NOTEPAD_MOVE_HOME; break;
            case 0x4FU: move = ctrl ? STARSTRUCK_NOTEPAD_MOVE_DOC_END :
                                      STARSTRUCK_NOTEPAD_MOVE_END; break;
            case 0x53U: move = STARSTRUCK_NOTEPAD_DELETE_FORWARD; break;
            default: break;
            }
        }
        if (move != 0U)
            action = starstruck_notepad_move(pad, body.width, body.height, move);
        else if (ctrl && event->scancode == 0x1FU)
            action = STARSTRUCK_NOTEPAD_ACTION_SAVE;
        else if (ctrl && event->scancode == 0x31U)
            action = starstruck_notepad_new(pad);
        else if (!ctrl && event->ascii != 0U)
            action = starstruck_notepad_type(pad, body.width, body.height,
                (char)event->ascii);
        if (action == STARSTRUCK_NOTEPAD_ACTION_SAVE)
            desktop_notepad_save();
        if (action != STARSTRUCK_NOTEPAD_ACTION_NONE)
            desktop_window_changed();
        return;
    }

    if (starstruck_desktop_manager_state.active_app ==
        STARSTRUCK_DESKTOP_APP_BROWSER) {
        if (event->extended != 0U)
            return;
        if ((event->modifiers & STARSTRUCK_KEYBOARD_MOD_CTRL) != 0U &&
            (event->ascii == 'l' || event->ascii == 'L')) {
            starstruck_browser_address_focus = 1U;
            starstruck_browser_address_length = 0U;
            starstruck_browser_address[0] = '\0';
            desktop_window_changed();
            return;
        }
        if (starstruck_browser_address_focus == 0U)
            return;
        if (event->scancode == 0x01U) {
            starstruck_browser_address_focus = 0U;
            desktop_window_changed();
            return;
        }
        if (event->ascii == '\n') {
            browser_navigate();
            starstruck_browser_address_focus = 0U;
            desktop_window_changed();
            return;
        }
        if (event->ascii == '\b') {
            if (starstruck_browser_address_length != 0U) {
                --starstruck_browser_address_length;
                starstruck_browser_address[
                    starstruck_browser_address_length] = '\0';
                desktop_window_changed();
            }
            return;
        }
        if (event->ascii >= 0x20U && event->ascii <= 0x7EU &&
            starstruck_browser_address_length + 1U <
                sizeof(starstruck_browser_address)) {
            starstruck_browser_address[
                starstruck_browser_address_length++] = (char)event->ascii;
            starstruck_browser_address[
                starstruck_browser_address_length] = '\0';
            desktop_window_changed();
        }
        return;
    }

    if (starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_FILE_EXPLORER) {
        size_t page_start = starstruck_explorer_page *
            STARSTRUCK_EXPLORER_PAGE_SIZE;
        size_t visible = page_start < starstruck_explorer_entry_count ?
            starstruck_explorer_entry_count - page_start : 0U;
        if (visible > STARSTRUCK_EXPLORER_PAGE_SIZE)
            visible = STARSTRUCK_EXPLORER_PAGE_SIZE;

        /* Any key closes the right-click menu; Esc does only that. */
        if (starstruck_explorer_menu_state.open != 0U) {
            starstruck_explorer_menu_state.open = 0U;
            desktop_window_changed();
            if (event->scancode == 0x01U)
                return;
        }

        if (starstruck_explorer_rename_active != 0U) {
            if (event->scancode == 0x01U) {
                starstruck_explorer_rename_active = 0U;
                starstruck_explorer_rename_buffer[0] = '\0';
                starstruck_explorer_rename_length = 0U;
                explorer_set_status("Rename cancelled", 16U);
            } else if (event->ascii == '\n') {
                explorer_finish_rename();
            } else if (event->ascii == '\b') {
                if (starstruck_explorer_rename_length != 0U) {
                    --starstruck_explorer_rename_length;
                    starstruck_explorer_rename_buffer[
                        starstruck_explorer_rename_length] = '\0';
                    explorer_update_rename_status();
                }
            } else if (event->extended == 0U &&
                       event->ascii >= 0x21U && event->ascii <= 0x7EU &&
                       starstruck_explorer_rename_length + 1U <
                           sizeof(starstruck_explorer_rename_buffer)) {
                starstruck_explorer_rename_buffer[
                    starstruck_explorer_rename_length++] = (char)event->ascii;
                starstruck_explorer_rename_buffer[
                    starstruck_explorer_rename_length] = '\0';
                explorer_update_rename_status();
            }
            desktop_window_changed();
            return;
        }

        if (starstruck_explorer_delete_pending != 0U) {
            if (event->scancode == 0x01U) {
                starstruck_explorer_delete_pending = 0U;
                explorer_set_status("Delete cancelled", 16U);
            } else if (event->ascii == '\n' ||
                       (event->extended != 0U && event->scancode == 0x53U)) {
                explorer_confirm_delete();
            }
            desktop_window_changed();
            return;
        }

        if (event->extended != 0U) {
            switch (event->scancode) {
            case 0x48U: /* Up */
                if (starstruck_explorer_selected_row > 0U)
                    --starstruck_explorer_selected_row;
                else if (starstruck_explorer_page != 0U &&
                         starstruck_explorer_page_move(
                             &starstruck_explorer_page,
                             starstruck_explorer_entry_count, -1)) {
                    size_t previous_start = starstruck_explorer_page *
                        STARSTRUCK_EXPLORER_PAGE_SIZE;
                    size_t previous_count = starstruck_explorer_entry_count -
                        previous_start;
                    starstruck_explorer_selected_row =
                        previous_count < STARSTRUCK_EXPLORER_PAGE_SIZE ?
                        previous_count - 1U : STARSTRUCK_EXPLORER_PAGE_SIZE - 1U;
                }
                desktop_window_changed();
                return;
            case 0x50U: /* Down */
                if (starstruck_explorer_selected_row + 1U < visible)
                    ++starstruck_explorer_selected_row;
                else if (starstruck_explorer_page_move(
                             &starstruck_explorer_page,
                             starstruck_explorer_entry_count, 1))
                    starstruck_explorer_selected_row = 0U;
                desktop_window_changed();
                return;
            case 0x49U: /* Page Up */
                if (starstruck_explorer_page_move(
                        &starstruck_explorer_page,
                        starstruck_explorer_entry_count, -1))
                    starstruck_explorer_selected_row = 0U;
                desktop_window_changed();
                return;
            case 0x53U: /* Delete: asks first, as the Delete button does */
                explorer_ask_delete();
                desktop_window_changed();
                return;
            case 0x51U: /* Page Down */
                if (starstruck_explorer_page_move(
                        &starstruck_explorer_page,
                        starstruck_explorer_entry_count, 1))
                    starstruck_explorer_selected_row = 0U;
                desktop_window_changed();
                return;
            case 0x47U: /* Home */
                starstruck_explorer_page = 0U;
                starstruck_explorer_selected_row = 0U;
                desktop_window_changed();
                return;
            case 0x4FU: /* End */
                starstruck_explorer_page = starstruck_explorer_page_count(
                    starstruck_explorer_entry_count);
                if (starstruck_explorer_page != 0U)
                    --starstruck_explorer_page;
                visible = starstruck_explorer_entry_count -
                    starstruck_explorer_page * STARSTRUCK_EXPLORER_PAGE_SIZE;
                starstruck_explorer_selected_row = visible == 0U ? 0U :
                    (visible < STARSTRUCK_EXPLORER_PAGE_SIZE ?
                     visible - 1U : STARSTRUCK_EXPLORER_PAGE_SIZE - 1U);
                desktop_window_changed();
                return;
            default:
                return;
            }
        }

        if (event->scancode == 0x3CU && event->extended == 0U) {
            explorer_begin_rename();
            desktop_window_changed();
            return;
        }
        if (event->ascii == '\b') {
            if (explorer_go_up())
                desktop_window_changed();
            return;
        }
        if (event->ascii == '\n' && visible != 0U &&
            starstruck_explorer_selected_row < visible) {
            if (explorer_open_index(page_start + starstruck_explorer_selected_row))
                desktop_window_changed();
            return;
        }
        return;
    }

}

static void set_terminal_status(
    const char *value, size_t length)
{
    size_t i;
    /* Each message is a line of its own, so outputs never run together. */
    (void)starstruck_terminal_output_write(
        &starstruck_terminal_output_state, value, length);
    (void)starstruck_terminal_output_write(
        &starstruck_terminal_output_state, "\n", 1U);
    if (length >= sizeof(starstruck_terminal_status))
        length = sizeof(starstruck_terminal_status) - 1U;
    for (i = 0U; i < length; ++i)
        starstruck_terminal_status[i] = value[i];
    starstruck_terminal_status[length] = '\0';
}

static int terminal_command_help(
    void *context, const char *arguments, size_t length)
{
    (void)context;
    (void)arguments;
    (void)length;
    set_terminal_status("Commands: help about clear echo uname", 37U);
    set_terminal_status("Files: pwd cd ls mkdir touch cat write rm mv", 44U);
    return 0;
}

static int terminal_command_about(
    void *context, const char *arguments, size_t length)
{
    (void)context;
    (void)arguments;
    (void)length;
    set_terminal_status("StarstruckOS early desktop", 26U);
    return 0;
}

static int terminal_command_uname(
    void *context, const char *arguments, size_t length)
{
    (void)context;
    (void)arguments;
    (void)length;
    set_terminal_status("StarstruckOS developer preview x86_64", 37U);
    return 0;
}

static int terminal_command_clear(
    void *context, const char *arguments, size_t length)
{
    (void)context;
    (void)arguments;
    (void)length;
    starstruck_terminal_output_clear(&starstruck_terminal_output_state);
    starstruck_terminal_status[0] = '\0';
    return 0;
}

static int terminal_command_echo(
    void *context, const char *arguments, size_t length)
{
    (void)context;
    set_terminal_status(arguments, length);
    return 0;
}

static void desktop_command_line(void *context, const char *line, size_t length)
{
    static const struct starstruck_shell_command commands[] = {
        {"help", terminal_command_help, 0},
        {"about", terminal_command_about, 0},
        {"clear", terminal_command_clear, 0},
        {"echo", terminal_command_echo, 0},
        {"uname", terminal_command_uname, 0},
        {"pwd", terminal_command_pwd, 0},
        {"cd", terminal_command_cd, 0},
        {"ls", terminal_command_ls, 0},
        {"mkdir", terminal_command_mkdir, 0},
        {"touch", terminal_command_touch, 0},
        {"cat", terminal_command_cat, 0},
        {"write", terminal_command_write, 0},
        {"rm", terminal_command_rm, 0},
        {"mv", terminal_command_mv, 0}
    };
    enum starstruck_shell_result result;
    char prompt[STARSTRUCK_TERMINAL_APP_PROMPT_CAPACITY];
    uint32_t prompt_length;
    (void)context;

    /* Keep what was typed above its output, after the prompt, as Linux
     * terminals and the Windows command prompt do. */
    prompt_length = starstruck_terminal_app_prompt(
        starstruck_explorer_current_path, prompt, sizeof(prompt));
    (void)starstruck_terminal_output_write(
        &starstruck_terminal_output_state, prompt, prompt_length);
    (void)starstruck_terminal_output_write(
        &starstruck_terminal_output_state, line, length);
    (void)starstruck_terminal_output_write(
        &starstruck_terminal_output_state, "\n", 1U);

    result = starstruck_shell_execute(
        line, length, commands,
        sizeof(commands) / sizeof(commands[0]));
    if (result == STARSTRUCK_SHELL_UNKNOWN_COMMAND)
        set_terminal_status("Unknown command. Type help to see the commands.", 47U);
    else if (result == STARSTRUCK_SHELL_INVALID ||
             result == STARSTRUCK_SHELL_HANDLER_FAILED)
        set_terminal_status("Command error", 13U);

    debug_write("STARSTRUCKOS: terminal input: ");
    debug_write(line);
    debug_write("\r\n");
    desktop_window_changed();
}

/*
 * The taskbar clock. The PC's clock (CMOS RTC) is read when the desktop
 * starts and every ten minutes after; between reads the time comes from
 * the 100 Hz timer. The time zone from Settings is added for the text.
 */
static struct starstruck_rtc_time starstruck_clock_base;
static uint64_t starstruck_clock_base_second; /* timer seconds at the read */
static uint64_t starstruck_clock_next_second; /* when the minute turns */
static uint8_t starstruck_clock_valid;

static uint8_t cmos_read(uint8_t reg)
{
    /* Bit 7 of the index port is the NMI mask; leave NMIs on. */
    port_out8(0x70U, (uint8_t)(reg & 0x7FU));
    return port_in8(0x71U);
}

static void cmos_read_raw(struct starstruck_rtc_raw *raw)
{
    uint32_t spin;
    for (spin = 0U; spin < 100000U &&
         (cmos_read(STARSTRUCK_RTC_STATUS_A) & STARSTRUCK_RTC_UPDATING) != 0U;
         ++spin)
        __asm__ __volatile__("pause");
    raw->second = cmos_read(STARSTRUCK_RTC_SECONDS);
    raw->minute = cmos_read(STARSTRUCK_RTC_MINUTES);
    raw->hour = cmos_read(STARSTRUCK_RTC_HOURS);
    raw->day = cmos_read(STARSTRUCK_RTC_DAY);
    raw->month = cmos_read(STARSTRUCK_RTC_MONTH);
    raw->year = cmos_read(STARSTRUCK_RTC_YEAR);
    raw->status_b = cmos_read(STARSTRUCK_RTC_STATUS_B);
}

/* Read the PC's clock until two reads agree (an update can land between). */
static void desktop_clock_read(void)
{
    struct starstruck_rtc_raw first, second;
    uint32_t tries;
    cmos_read_raw(&first);
    for (tries = 0U; tries < 4U; ++tries) {
        cmos_read_raw(&second);
        if (first.second == second.second && first.minute == second.minute &&
            first.hour == second.hour && first.day == second.day &&
            first.month == second.month && first.year == second.year)
            break;
        first = second;
    }
    starstruck_clock_base_second = starstruck_timer_ticks / 100U;
    starstruck_clock_valid = (uint8_t)starstruck_rtc_decode(&second,
        &starstruck_clock_base);
    if (starstruck_clock_valid == 0U)
        debug_write("STARSTRUCKOS: the PC's clock holds no valid time\r\n");
}

/* Bring the taskbar text up to date; queue a redraw of it when it changed. */
static void desktop_clock_update(void)
{
    struct starstruck_rtc_time now;
    char time_text[STARSTRUCK_RTC_TIME_TEXT], date_text[STARSTRUCK_RTC_DATE_TEXT];
    uint64_t seconds = starstruck_timer_ticks / 100U;
    uint32_t i;
    int changed = 0;
    if (starstruck_desktop_layout_state.has_clock == 0U)
        return;
    if (starstruck_clock_valid == 0U ||
        seconds - starstruck_clock_base_second >= 600U)
        desktop_clock_read();
    if (starstruck_clock_valid == 0U)
        return;
    now = starstruck_clock_base;
    starstruck_rtc_add_seconds(&now,
        (int64_t)(seconds - starstruck_clock_base_second) +
        (int64_t)starstruck_settings_time_zone_offset(
            starstruck_settings_app.time_zone) * 60);
    starstruck_clock_next_second = seconds + 60U - now.second;
    (void)starstruck_rtc_format_time(&now, time_text);
    (void)starstruck_rtc_format_date(&now, date_text);
    for (i = 0U; i < STARSTRUCK_RTC_TIME_TEXT; ++i) {
        if (time_text[i] != starstruck_clock_time_text[i])
            changed = 1;
        starstruck_clock_time_text[i] = time_text[i];
        if (time_text[i] == '\0')
            break;
    }
    for (i = 0U; i < STARSTRUCK_RTC_DATE_TEXT; ++i) {
        if (date_text[i] != starstruck_clock_date_text[i])
            changed = 1;
        starstruck_clock_date_text[i] = date_text[i];
        if (date_text[i] == '\0')
            break;
    }
    if (changed)
        desktop_add_damage(&starstruck_desktop_layout_state.clock);
}

static int desktop_clock_due(void)
{
    return starstruck_clock_valid != 0U &&
        starstruck_timer_ticks / 100U >= starstruck_clock_next_second;
}

/*
 * Programs after startup. The kernel starts one small program beside the
 * desktop; the bootstrap loop below runs ready programs between desktop
 * events and cleans up the ones that end. The timer sends a program that
 * keeps the processor back to that loop after each slice.
 */
static void start_after_boot_program(void)
{
    size_t size = (size_t)(
        (uintptr_t)starstruck_first_program_image_end -
        (uintptr_t)starstruck_first_program_image_start);
    uint64_t task_id = 0U;
    int32_t result;

    /* Loading uses the kernel's page tables; keep interrupts off meanwhile. */
    __asm__ __volatile__("cli" : : : "memory");
    result = starstruck_x64_spawn(&starstruck_spawner_state,
            starstruck_first_program_image_start, size,
            NULL, NULL, 0U, &task_id, NULL);
    __asm__ __volatile__("sti" : : : "memory");
    if (result != 0 || task_id == 0U) {
        /* A program that cannot start does not stop the desktop. */
        debug_write("STARSTRUCKOS: first program after startup could not start: error -");
        debug_write_u64((uint64_t)(-(int64_t)result));
        debug_write("\r\n");
        return;
    }
    starstruck_first_program_task_id = task_id;
    debug_write("STARSTRUCKOS: first program after startup started\r\n");
}

static void reap_finished_programs(void)
{
    for (;;) {
        uint64_t task_id = 0U, status = 0U;
        int32_t reaped = starstruck_x64_spawn_reap_exited(
            &starstruck_spawner_state, &task_id, &status);
        if (reaped < 0)
            kernel_panic("unable to clean up a finished program");
        if (reaped == 0)
            return;
        if (task_id == starstruck_first_program_task_id &&
            starstruck_first_program_task_id != 0U) {
            starstruck_first_program_task_id = 0U;
            debug_write("STARSTRUCKOS: first program after startup ended with status ");
            debug_write_u64(status);
            debug_write("\r\n");
        }
    }
}

static int desktop_task_blocked(void)
{
    const struct starstruck_task *task = starstruck_task_find(
        &starstruck_task_runtime_state.manager, starstruck_desktop_task_id);
    return task != NULL && task->state == STARSTRUCK_TASK_BLOCKED;
}

static int desktop_input_pending(void)
{
    return starstruck_keyboard_state.head != starstruck_keyboard_state.tail ||
        starstruck_pointer_events.head != starstruck_pointer_events.tail ||
        /* Task Manager on screen: wake once a second for its memory graph. */
        (desktop_task_manager_visible() &&
         starstruck_taskmgr_sample_due(&starstruck_task_manager_app,
             starstruck_timer_ticks / 100U)) ||
        /* And when the minute turns, for the taskbar clock. */
        desktop_clock_due();
}

/*
 * Keys go to the Terminal only while it is the window in front and no
 * start menu is open over it (the start menu's search takes them then).
 */
static void desktop_sync_terminal_focus(void)
{
    uint8_t want;
    if (starstruck_desktop_manager_ready == 0U)
        return;
    want = starstruck_desktop_manager_state.active_app ==
            STARSTRUCK_DESKTOP_APP_TERMINAL &&
        starstruck_desktop_manager_state.window_visible != 0U &&
        starstruck_desktop_layout_state.start_menu_open == 0U &&
        starstruck_desktop_locked == 0U &&
        starstruck_live_screen == STARSTRUCK_LIVE_SCREEN_NONE;
    if (want != starstruck_event_loop_state.terminal_focused)
        (void)starstruck_event_loop_set_terminal_focus(
            &starstruck_event_loop_state, want);
}

/*
 * Act on a row of the desktop's right-click menu: open the Terminal, or
 * Settings at Personalization, System (the display) or About.
 */
static void desktop_context_request(void)
{
    uint8_t request = starstruck_desktop_manager_state.context_request;
    uint32_t was_open = starstruck_desktop_manager_open_apps(
        &starstruck_desktop_manager_state);
    enum starstruck_desktop_app app = STARSTRUCK_DESKTOP_APP_SETTINGS;
    starstruck_desktop_manager_state.context_request =
        STARSTRUCK_DESKTOP_CONTEXT_NONE;
    if (request == STARSTRUCK_DESKTOP_CONTEXT_TERMINAL)
        app = STARSTRUCK_DESKTOP_APP_TERMINAL;
    else if (request == STARSTRUCK_DESKTOP_CONTEXT_PERSONALIZE)
        starstruck_settings_app.page = STARSTRUCK_SETTINGS_PAGE_PERSONALIZATION;
    else if (request == STARSTRUCK_DESKTOP_CONTEXT_DISPLAY)
        starstruck_settings_app.page = STARSTRUCK_SETTINGS_PAGE_SYSTEM;
    else if (request == STARSTRUCK_DESKTOP_CONTEXT_ABOUT)
        starstruck_settings_app.page = STARSTRUCK_SETTINGS_PAGE_ABOUT;
    else
        return;
    if (starstruck_desktop_manager_launch_app(&starstruck_desktop_manager_state,
            &starstruck_desktop_layout_state, app))
        desktop_focus_changed(was_open);
    starstruck_desktop_redraw_pending = 1U;
}

static uint64_t desktop_event_task(void *context)
{
    size_t processed;
    struct desktop_window_shape before, after;
    (void)context;

    user_data_test_save();
    for (;;) {
        desktop_window_shape_read(&before);
        processed = starstruck_event_loop_step(
            &starstruck_event_loop_state,
            STARSTRUCK_EVENT_LOOP_MAX_EVENTS,
            desktop_command_line,
            0);
        /* Anything the events changed in Files or Settings goes to disk. */
        user_data_sync();
        /* New downloads are checked; changed protection settings saved. */
        wraith_service_poll();
        desktop_sync_terminal_focus();
        /*
         * Typing only changes what is inside the open window, so keys queue
         * a partial redraw of that window. If this step opened, closed or
         * switched an app, or changed the window's size or state (a typed
         * command can do that), the taskbar and desktop change too: redraw
         * everything. Moving the window alone is handled by the drag code.
         */
        if (starstruck_desktop_manager_state.power_request !=
            STARSTRUCK_DESKTOP_POWER_NONE)
            desktop_power_request();
        if (starstruck_desktop_manager_state.context_request !=
            STARSTRUCK_DESKTOP_CONTEXT_NONE)
            desktop_context_request();
        desktop_window_shape_read(&after);
        if (!desktop_window_shape_same(&before, &after))
            starstruck_desktop_redraw_pending = 1U;
        else if (starstruck_event_loop_state.terminal_keys != 0U &&
                 starstruck_desktop_manager_state.active_app ==
                    STARSTRUCK_DESKTOP_APP_TERMINAL)
            desktop_window_changed();
        /*
         * Task Manager on screen: once a second, redraw only its window
         * body so the memory graph moves (a full redraw costs far more).
         */
        if (desktop_task_manager_visible()) {
            struct starstruck_taskmgr_info info;
            desktop_task_manager_info(&info);
            if (starstruck_taskmgr_sample(&starstruck_task_manager_app, &info)) {
                struct starstruck_desktop_rect body;
                desktop_window_body(&body);
                desktop_add_damage(&body);
            }
        }
        desktop_clock_update();
        if (starstruck_desktop_redraw_pending != 0U) {
            desktop_redraw();
            starstruck_desktop_redraw_pending = 0U;
        } else if (starstruck_desktop_damage_pending != 0U) {
            desktop_redraw_damage();
        }

        if (processed == 0U && starstruck_desktop_redraw_pending == 0U &&
            starstruck_desktop_damage_pending == 0U) {
            /* Close the queue-check/block race with the IRQ producers. */
            __asm__ __volatile__("cli" : : : "memory");
            if (desktop_input_pending()) {
                __asm__ __volatile__("sti" : : : "memory");
                continue;
            }
            if (!starstruck_x64_scheduler_block_current(
                    &starstruck_scheduler_state))
                kernel_panic("desktop event task could not block");
            __asm__ __volatile__("sti" : : : "memory");
        }
    }
}

static uint64_t scheduler_stack_prewarm_task(void *argument)
{
    (void)argument;
    return 0U;
}

static uint64_t scheduler_address_space_smoke_task(void *argument)
{
    struct starstruck_address_space *space =
        (struct starstruck_address_space *)argument;
    uint64_t current_cr3;
    struct starstruck_x64_scheduler_task *current =
        starstruck_scheduler_state.current;

    __asm__ __volatile__("mov %%cr3, %0" : "=r"(current_cr3) : : "memory");
    if (space != &starstruck_smoke_space || current == NULL ||
        current->context == NULL ||
        (current_cr3 & 0x000FFFFFFFFFF000ULL) !=
            space->vmm.root_physical_address ||
        starstruck_scheduler_state.active_cr3 !=
            space->vmm.root_physical_address ||
        starstruck_tss.rsp0 !=
            current->context->stack_base + current->context->stack_size ||
        !starstruck_address_space_validate(space))
        kernel_panic("address-space CR3 switch smoke test failed");

    starstruck_scheduler_smoke_passed = 1U;
    return 0U;
}


#define STARSTRUCK_USER_SMOKE_CODE_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x1000ULL)
#define STARSTRUCK_USER_SMOKE_STACK_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x2000ULL)
#define STARSTRUCK_USER_SMOKE_STACK_TOP \
    (STARSTRUCK_USER_SMOKE_STACK_PAGE + STARSTRUCK_KERNEL_PAGE_SIZE)

static uint64_t user_smoke_entry(void *argument)
{
    starstruck_x64_user_process_enter(
        &starstruck_scheduler_state,
        (struct starstruck_x64_user_process *)argument);
    __builtin_trap();
}

static void run_user_mode_smoke(void)
{
    int exit_status_valid = 0;
    uint64_t code_physical = 0U;
    uint64_t stack_physical = 0U;
    uint64_t exit_status = 0U;
    size_t code_size = (size_t)(
        (uintptr_t)starstruck_user_smoke_end -
        (uintptr_t)starstruck_user_smoke_start);
    if (code_size == 0U || code_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        !starstruck_address_space_create(
            &starstruck_smoke_space,
            &starstruck_virtual_memory,
            &starstruck_physical_memory,
            16U) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_CODE_PAGE, &code_physical) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_STACK_PAGE, &stack_physical) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_CODE_PAGE,
            starstruck_user_smoke_start, code_size) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_CODE_PAGE,
            (STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE)) ||
        !starstruck_x64_user_process_prepare(
            &starstruck_user_smoke_process,
            &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_CODE_PAGE,
            STARSTRUCK_USER_SMOKE_STACK_TOP,
            0x202U) ||
        starstruck_rust_handle_table_init(&starstruck_user_smoke_handles) !=
            STARSTRUCK_HANDLE_OK ||
        !starstruck_x64_user_process_attach_handles(
            &starstruck_user_smoke_process, &starstruck_user_smoke_handles) ||
        starstruck_rust_channel_pool_validate(&starstruck_channel_pool_state) != 0)
        kernel_panic("unable to prepare ring-3 syscall smoke process");
    if (code_physical == 0U || stack_physical == 0U)
        kernel_panic("ring-3 smoke pages have invalid physical backing");

    starstruck_syscall_context.scheduler = &starstruck_scheduler_state;
    starstruck_syscall_context.write = syscall_terminal_write;
    starstruck_syscall_context.write_context = &starstruck_terminal_output_state;
    if (!starstruck_x64_scheduler_create_user_process(
            &starstruck_scheduler_state,
            &starstruck_user_smoke_process,
            user_smoke_entry,
            &starstruck_user_smoke_process,
            &starstruck_user_smoke_task_id))
        kernel_panic("unable to create ring-3 syscall smoke task");

    /* Keep all hardware IRQs masked; the smoke process uses software INT 0x80. */
    starstruck_pic_set_masks(0xFFU, 0xFFU);
    __asm__ __volatile__("cli" : : : "memory");

    if (!starstruck_x64_scheduler_run(&starstruck_scheduler_state) ||
        starstruck_x64_scheduler_get_exit_status(
            &starstruck_scheduler_state,
            starstruck_user_smoke_task_id, &exit_status))
        kernel_panic("ring-3 process failed to yield cooperatively");

    /* Exit, then the full teardown: reap, close handles, destroy. */
    exit_status = 0U;
    if (!starstruck_x64_scheduler_run(&starstruck_scheduler_state) ||
        starstruck_x64_user_process_reap(
            &starstruck_scheduler_state,
            &starstruck_user_smoke_process,
            starstruck_user_smoke_task_id,
            starstruck_x64_kernel_object_release, &starstruck_kernel_objects,
            &exit_status, &exit_status_valid) !=
            STARSTRUCK_X64_USER_PROCESS_REAP_OK ||
        exit_status_valid != 1 || exit_status != 0x5AU ||
        /* The program closed one end; teardown closed the other, freeing it. */
        starstruck_rust_channel_pool_validate(&starstruck_channel_pool_state) != 0 ||
        starstruck_rust_handle_table_validate(&starstruck_user_smoke_handles) != 0 ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_STACK_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_CODE_PAGE) ||
        !starstruck_address_space_destroy(&starstruck_smoke_space) ||
        !terminal_output_matches_smoke())
        kernel_panic("ring-3 syscall, terminal output, yield, exit, or cleanup smoke failed");

    debug_write("STARSTRUCKOS: ring3 syscall smoke passed\r\n");
    debug_write("STARSTRUCKOS: ring-3 IRETQ and syscall smoke passed\r\n");
}

/*
 * Two programs talk through one channel. The kernel connects them before
 * they run (each gets one end as its first handle), the ping program sends
 * "ping", the pong program answers "pong", and both exit. Reaping each one
 * closes its end; after both, the channel must be gone. The smoke reuses the
 * AVX smoke's process objects, which run later and start from zero again
 * after destroy.
 */
static void run_user_channel_smoke(void)
{
    struct starstruck_x64_user_process *ping = &starstruck_user_xstate_a_process;
    struct starstruck_x64_user_process *pong = &starstruck_user_xstate_b_process;
    uint64_t code_physical[2] = {0U, 0U};
    uint64_t stack_physical[2] = {0U, 0U};
    uint64_t ping_status = UINT64_MAX;
    uint64_t pong_status = UINT64_MAX;
    uint32_t ping_handle = 0U;
    uint32_t pong_handle = 0U;
    int ping_status_valid = 0;
    int pong_status_valid = 0;
    unsigned int runs = 0U;
    size_t ping_size = (size_t)(
        (uintptr_t)starstruck_user_channel_ping_end -
        (uintptr_t)starstruck_user_channel_ping_start);
    size_t pong_size = (size_t)(
        (uintptr_t)starstruck_user_channel_pong_end -
        (uintptr_t)starstruck_user_channel_pong_start);

    if (ping_size == 0U || ping_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        pong_size == 0U || pong_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        !starstruck_address_space_create(
            &starstruck_smoke_space,
            &starstruck_virtual_memory, &starstruck_physical_memory, 16U) ||
        !starstruck_address_space_create(
            &starstruck_smoke_second_space,
            &starstruck_virtual_memory, &starstruck_physical_memory, 16U) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_CODE_PAGE, &code_physical[0]) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_STACK_PAGE, &stack_physical[0]) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_second_space,
            STARSTRUCK_USER_SMOKE_CODE_PAGE, &code_physical[1]) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_second_space,
            STARSTRUCK_USER_SMOKE_STACK_PAGE, &stack_physical[1]) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_CODE_PAGE,
            starstruck_user_channel_ping_start, ping_size) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_second_space, STARSTRUCK_USER_SMOKE_CODE_PAGE,
            starstruck_user_channel_pong_start, pong_size) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_CODE_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_second_space, STARSTRUCK_USER_SMOKE_CODE_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE) ||
        !starstruck_x64_user_process_prepare(
            ping, &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_CODE_PAGE, STARSTRUCK_USER_SMOKE_STACK_TOP, 0x202U) ||
        !starstruck_x64_user_process_prepare(
            pong, &starstruck_smoke_second_space,
            STARSTRUCK_USER_SMOKE_CODE_PAGE, STARSTRUCK_USER_SMOKE_STACK_TOP, 0x202U) ||
        starstruck_rust_handle_table_init(&starstruck_user_smoke_handles) !=
            STARSTRUCK_HANDLE_OK ||
        starstruck_rust_handle_table_init(&starstruck_user_smoke_peer_handles) !=
            STARSTRUCK_HANDLE_OK ||
        !starstruck_x64_user_process_attach_handles(
            ping, &starstruck_user_smoke_handles) ||
        !starstruck_x64_user_process_attach_handles(
            pong, &starstruck_user_smoke_peer_handles) ||
        starstruck_x64_channel_connect(&starstruck_channel_pool_state,
            &starstruck_user_smoke_handles, &starstruck_user_smoke_peer_handles,
            &ping_handle, &pong_handle) != 0 ||
        ping_handle != STARSTRUCK_HANDLE_FIRST ||
        pong_handle != STARSTRUCK_HANDLE_FIRST ||
        !starstruck_x64_scheduler_create_user_process(
            &starstruck_scheduler_state, ping, user_smoke_entry, ping,
            &starstruck_user_xstate_a_task_id) ||
        !starstruck_x64_scheduler_create_user_process(
            &starstruck_scheduler_state, pong, user_smoke_entry, pong,
            &starstruck_user_xstate_b_task_id))
        kernel_panic("unable to prepare the two-program channel smoke");
    if (code_physical[0] == 0U || stack_physical[0] == 0U ||
        code_physical[1] == 0U || stack_physical[1] == 0U)
        kernel_panic("channel smoke pages lack physical backing");

    starstruck_pic_set_masks(0xFFU, 0xFFU);
    __asm__ __volatile__("cli" : : : "memory");
    /* Each yield may come back here; run again until both have exited. */
    while (!starstruck_x64_scheduler_get_exit_status(
               &starstruck_scheduler_state, starstruck_user_xstate_a_task_id,
               &ping_status) ||
           !starstruck_x64_scheduler_get_exit_status(
               &starstruck_scheduler_state, starstruck_user_xstate_b_task_id,
               &pong_status)) {
        if (++runs > 160U ||
            !starstruck_x64_scheduler_run(&starstruck_scheduler_state))
            kernel_panic("two-program channel smoke did not finish");
    }

    if (starstruck_x64_user_process_reap(
            &starstruck_scheduler_state, ping, starstruck_user_xstate_a_task_id,
            starstruck_x64_kernel_object_release, &starstruck_kernel_objects,
            &ping_status, &ping_status_valid) !=
            STARSTRUCK_X64_USER_PROCESS_REAP_OK ||
        /* One end is still open in the pong program. */
        starstruck_rust_channel_pool_validate(&starstruck_channel_pool_state) != 1 ||
        starstruck_x64_user_process_reap(
            &starstruck_scheduler_state, pong, starstruck_user_xstate_b_task_id,
            starstruck_x64_kernel_object_release, &starstruck_kernel_objects,
            &pong_status, &pong_status_valid) !=
            STARSTRUCK_X64_USER_PROCESS_REAP_OK ||
        ping_status_valid != 1 || ping_status != 0x50U ||
        pong_status_valid != 1 || pong_status != 0x51U ||
        starstruck_rust_channel_pool_validate(&starstruck_channel_pool_state) != 0 ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_STACK_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_CODE_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_second_space, STARSTRUCK_USER_SMOKE_STACK_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_second_space, STARSTRUCK_USER_SMOKE_CODE_PAGE) ||
        !starstruck_address_space_destroy(&starstruck_smoke_space) ||
        !starstruck_address_space_destroy(&starstruck_smoke_second_space))
        kernel_panic("two-program channel exchange or cleanup failed");

    debug_write("STARSTRUCKOS: two-program channel smoke passed\r\n");
}

/*
 * The kernel starts a program from a real ELF image and moves one end of a
 * channel into it. The program finds that end at its first handle, waits for
 * "ping", answers "pong" and exits. Reaping it closes its end and gives its
 * child record back; the kernel then reads "pong" and closes its own end.
 */
static void run_spawn_smoke(void)
{
    struct starstruck_handle_table *kernel_table =
        &starstruck_user_smoke_peer_handles;
    static const uint8_t ping[4] = {'p', 'i', 'n', 'g'};
    uint8_t message[64];
    uint32_t mine = 0U, theirs = 0U, kind = 0U, rights = 0U, object = 0U;
    uint32_t length = 0U;
    uint64_t task_id = 0U, reaped_id = 0U, status = 0U;
    unsigned int runs = 0U;
    int32_t reaped, spawned;
    size_t image_size = (size_t)(
        (uintptr_t)starstruck_spawn_smoke_image_end -
        (uintptr_t)starstruck_spawn_smoke_image_start);

    if (starstruck_rust_handle_table_init(kernel_table) != STARSTRUCK_HANDLE_OK ||
        starstruck_x64_channel_connect(&starstruck_channel_pool_state,
            kernel_table, kernel_table, &mine, &theirs) != 0)
        kernel_panic("unable to connect the spawn smoke channel");
    spawned = starstruck_x64_spawn(&starstruck_spawner_state,
        starstruck_spawn_smoke_image_start, image_size,
        kernel_table, &theirs, 1U, &task_id, NULL);
    if (spawned != 0) {
        debug_write("STARSTRUCKOS: spawn failed: error -");
        debug_write_u64((uint64_t)(-(int64_t)spawned));
        debug_write(", step ");
        debug_write_u64(starstruck_spawner_state.last_failure_step);
        debug_write(", launch result ");
        debug_write_u64((uint64_t)(uint32_t)starstruck_spawner_state.last_launch_result);
        debug_write("\r\n");
        kernel_panic("unable to spawn the smoke program");
    }
    if (
        /* The passed end left the kernel's table. */
        starstruck_rust_handle_table_validate(kernel_table) != 1 ||
        starstruck_rust_handle_describe(kernel_table, theirs,
            &kind, &rights, &object) == STARSTRUCK_HANDLE_OK ||
        starstruck_x64_spawn_live_children(&starstruck_spawner_state) != 1U ||
        starstruck_rust_handle_describe(kernel_table, mine,
            &kind, &rights, &object) != STARSTRUCK_HANDLE_OK ||
        starstruck_rust_channel_send(&starstruck_channel_pool_state,
            object, ping, sizeof(ping)) != STARSTRUCK_CHANNEL_OK)
        kernel_panic("unable to start the spawn smoke program");

    starstruck_pic_set_masks(0xFFU, 0xFFU);
    __asm__ __volatile__("cli" : : : "memory");
    while ((reaped = starstruck_x64_spawn_reap_exited(
                &starstruck_spawner_state, &reaped_id, &status)) == 0) {
        if (++runs > 160U ||
            !starstruck_x64_scheduler_run(&starstruck_scheduler_state))
            kernel_panic("spawn smoke program did not finish");
    }

    if (reaped != 1 || reaped_id != task_id || status != 0x52U ||
        starstruck_x64_spawn_live_children(&starstruck_spawner_state) != 0U ||
        starstruck_rust_channel_receive(&starstruck_channel_pool_state,
            object, message, sizeof(message), &length) != STARSTRUCK_CHANNEL_OK ||
        length != 4U || message[0] != 'p' || message[1] != 'o' ||
        message[2] != 'n' || message[3] != 'g' ||
        /* The child's end closed when it was reaped. */
        starstruck_rust_channel_receive(&starstruck_channel_pool_state,
            object, message, sizeof(message), &length) != STARSTRUCK_CHANNEL_EPIPE ||
        starstruck_rust_handle_close(kernel_table, mine, &kind, &object) !=
            STARSTRUCK_HANDLE_OK)
        kernel_panic("spawn smoke exchange or reap failed");
    starstruck_x64_kernel_object_release(&starstruck_kernel_objects,
        kind, object);
    if (starstruck_rust_channel_pool_validate(&starstruck_channel_pool_state) != 0 ||
        starstruck_rust_handle_table_validate(kernel_table) != 0)
        kernel_panic("spawn smoke left a channel or handle behind");

    debug_write("STARSTRUCKOS: spawn with handles smoke passed\r\n");
}

/* Where the spawn system call smoke places the child's ELF image. */
#define STARSTRUCK_SPAWN_PARENT_IMAGE_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x3000ULL)

/*
 * A ring-3 program starts another program itself. The kernel loads a parent
 * program and puts the child's ELF file, read-only, in its memory. The
 * parent makes a channel, calls spawn (system call 8) with one end, sends
 * "ping", waits for "pong", then waits for the child's exit status through
 * its process handle (system call 9) and closes it. The kernel only runs the
 * scheduler and reaps; afterwards no channel, handle or child record is left.
 */
static void run_spawn_syscall_smoke(void)
{
    struct starstruck_x64_user_process *parent = &starstruck_user_xstate_a_process;
    uint64_t code_physical = 0U, stack_physical = 0U, image_physical = 0U;
    uint64_t parent_status = UINT64_MAX, child_status = UINT64_MAX;
    uint64_t child_id = 0U;
    int parent_status_valid = 0, child_reaped = 0;
    int saw_pong_child = 0, saw_killed_child = 0;
    unsigned int runs = 0U;
    size_t parent_size = (size_t)(
        (uintptr_t)starstruck_spawn_parent_end -
        (uintptr_t)starstruck_spawn_parent_start);
    size_t image_size = (size_t)(
        (uintptr_t)starstruck_spawn_smoke_image_end -
        (uintptr_t)starstruck_spawn_smoke_image_start);

    if (parent_size == 0U || parent_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        image_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        !starstruck_address_space_create(
            &starstruck_smoke_space,
            &starstruck_virtual_memory, &starstruck_physical_memory, 16U) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_CODE_PAGE, &code_physical) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_STACK_PAGE, &stack_physical) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_SPAWN_PARENT_IMAGE_PAGE, &image_physical) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_CODE_PAGE,
            starstruck_spawn_parent_start, parent_size) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_space, STARSTRUCK_SPAWN_PARENT_IMAGE_PAGE,
            starstruck_spawn_smoke_image_start, image_size) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_CODE_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_space, STARSTRUCK_SPAWN_PARENT_IMAGE_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ) ||
        !starstruck_x64_user_process_prepare(
            parent, &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_CODE_PAGE, STARSTRUCK_USER_SMOKE_STACK_TOP, 0x202U) ||
        starstruck_rust_handle_table_init(&starstruck_user_smoke_handles) !=
            STARSTRUCK_HANDLE_OK ||
        !starstruck_x64_user_process_attach_handles(
            parent, &starstruck_user_smoke_handles) ||
        !starstruck_x64_scheduler_create_user_process(
            &starstruck_scheduler_state, parent, user_smoke_entry, parent,
            &starstruck_user_xstate_a_task_id))
        kernel_panic("unable to prepare the spawn system call smoke");
    if (code_physical == 0U || stack_physical == 0U || image_physical == 0U)
        kernel_panic("spawn system call smoke pages lack physical backing");

    starstruck_pic_set_masks(0xFFU, 0xFFU);
    __asm__ __volatile__("cli" : : : "memory");
    for (;;) {
        /* Either the kernel or the parent's wait may reap the child first. */
        uint64_t status_now = 0U;
        int32_t reaped = starstruck_x64_spawn_reap_exited(
            &starstruck_spawner_state, &child_id, &status_now);
        if (reaped < 0)
            kernel_panic("spawn system call smoke could not reap the child");
        if (reaped == 1) {
            /* Later calls report 0; keep the status from the reap itself. */
            ++child_reaped;
            /* 0x54: it ran with the 4-page limit its parent gave it. */
            if (status_now == 0x54U)
                saw_pong_child = 1;
            else if (status_now == STARSTRUCK_X64_SPAWN_KILLED_STATUS)
                saw_killed_child = 1;
            child_status = status_now;
        }
        if (starstruck_x64_scheduler_get_exit_status(
                &starstruck_scheduler_state, starstruck_user_xstate_a_task_id,
                &parent_status))
            break;
        if (++runs > 200U ||
            !starstruck_x64_scheduler_run(&starstruck_scheduler_state)) {
            debug_write("STARSTRUCKOS: spawn system call smoke stuck: children ");
            debug_write_u64(starstruck_x64_spawn_live_children(
                &starstruck_spawner_state));
            debug_write(", last spawn step ");
            debug_write_u64(starstruck_spawner_state.last_failure_step);
            debug_write(", launch result ");
            debug_write_u64((uint64_t)(uint32_t)
                starstruck_spawner_state.last_launch_result);
            debug_write("\r\n");
            kernel_panic("spawn system call smoke did not finish");
        }
    }

    if (starstruck_x64_user_process_reap(
            &starstruck_scheduler_state, parent, starstruck_user_xstate_a_task_id,
            starstruck_x64_kernel_object_release, &starstruck_kernel_objects,
            &parent_status, &parent_status_valid) !=
            STARSTRUCK_X64_USER_PROCESS_REAP_OK ||
        parent_status_valid != 1 || parent_status != 0x53U ||
        /*
         * The kernel reaps both children: the one that answered "pong" and
         * the one the parent killed while it slept in its receive.
         */
        child_reaped != 2 || !saw_pong_child || !saw_killed_child ||
        starstruck_x64_spawn_live_children(&starstruck_spawner_state) != 0U ||
        starstruck_rust_channel_pool_validate(&starstruck_channel_pool_state) != 0 ||
        starstruck_rust_handle_table_validate(&starstruck_user_smoke_handles) != 0 ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_SPAWN_PARENT_IMAGE_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_STACK_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_CODE_PAGE) ||
        !starstruck_address_space_destroy(&starstruck_smoke_space)) {
        debug_write("STARSTRUCKOS: spawn system call smoke: parent status ");
        debug_write_u64(parent_status);
        debug_write(", child status ");
        debug_write_u64(child_status);
        debug_write(", kernel reaped child ");
        debug_write_u64((uint64_t)child_reaped);
        debug_write(", children left ");
        debug_write_u64(starstruck_x64_spawn_live_children(
            &starstruck_spawner_state));
        debug_write("\r\n");
        kernel_panic("spawn system call smoke exchange or cleanup failed");
    }

    debug_write("STARSTRUCKOS: spawn system call smoke passed\r\n");
}

#define STARSTRUCK_USER_FAULT_CODE_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x4000ULL)
#define STARSTRUCK_USER_FAULT_STACK_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x5000ULL)
#define STARSTRUCK_USER_FAULT_STACK_TOP \
    (STARSTRUCK_USER_FAULT_STACK_PAGE + STARSTRUCK_KERNEL_PAGE_SIZE)
#define STARSTRUCK_USER_FAULT_ADDRESS \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x9000ULL)

static void run_user_fault_smoke(void)
{
    uint64_t code_physical = 0U;
    uint64_t stack_physical = 0U;
    size_t code_size = (size_t)(
        (uintptr_t)starstruck_user_fault_smoke_end -
        (uintptr_t)starstruck_user_fault_smoke_start);

    starstruck_last_user_fault = (struct starstruck_x64_user_fault_record){0};
    if (code_size == 0U || code_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        !starstruck_address_space_create(
            &starstruck_smoke_space,
            &starstruck_virtual_memory,
            &starstruck_physical_memory,
            16U) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_FAULT_CODE_PAGE, &code_physical) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_FAULT_STACK_PAGE, &stack_physical) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_space,
            STARSTRUCK_USER_FAULT_CODE_PAGE,
            starstruck_user_fault_smoke_start, code_size) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_FAULT_CODE_PAGE,
            (STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE)) ||
        !starstruck_x64_user_process_prepare(
            &starstruck_user_fault_process,
            &starstruck_smoke_space,
            STARSTRUCK_USER_FAULT_CODE_PAGE,
            STARSTRUCK_USER_FAULT_STACK_TOP,
            0x202U))
        kernel_panic("unable to prepare ring-3 page-fault smoke process");
    if (code_physical == 0U || stack_physical == 0U)
        kernel_panic("ring-3 page-fault smoke pages lack physical backing");

    if (!starstruck_x64_scheduler_create_user_process(
            &starstruck_scheduler_state,
            &starstruck_user_fault_process,
            user_smoke_entry,
            &starstruck_user_fault_process,
            &starstruck_user_fault_task_id))
        kernel_panic("unable to create ring-3 page-fault smoke task");

    starstruck_pic_set_masks(0xFFU, 0xFFU);
    __asm__ __volatile__("cli" : : : "memory");
    if (!starstruck_x64_scheduler_run(&starstruck_scheduler_state) ||
        starstruck_scheduler_state.current != NULL ||
        starstruck_scheduler_state.active_cr3 !=
            starstruck_virtual_memory.root_physical_address ||
        starstruck_last_user_fault.valid == 0U ||
        starstruck_last_user_fault.task_id != starstruck_user_fault_task_id ||
        starstruck_last_user_fault.vector != STARSTRUCK_X64_PAGE_FAULT_VECTOR ||
        starstruck_last_user_fault.fault_address != STARSTRUCK_USER_FAULT_ADDRESS ||
        (starstruck_last_user_fault.error_code & 0x7ULL) != 0x4ULL ||
        starstruck_last_user_fault.instruction_pointer <
            STARSTRUCK_USER_FAULT_CODE_PAGE ||
        starstruck_last_user_fault.instruction_pointer >=
            STARSTRUCK_USER_FAULT_CODE_PAGE + STARSTRUCK_KERNEL_PAGE_SIZE ||
        starstruck_last_user_fault.user_stack_pointer <=
            STARSTRUCK_USER_FAULT_STACK_PAGE ||
        starstruck_last_user_fault.user_stack_pointer >
            STARSTRUCK_USER_FAULT_STACK_TOP ||
        starstruck_last_user_fault.user_stack_segment !=
            STARSTRUCK_X64_USER_DATA_SELECTOR ||
        !starstruck_x64_scheduler_reap(
            &starstruck_scheduler_state, starstruck_user_fault_task_id) ||
        !starstruck_x64_user_process_destroy(&starstruck_user_fault_process) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_FAULT_STACK_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_FAULT_CODE_PAGE) ||
        !starstruck_address_space_destroy(&starstruck_smoke_space))
        kernel_panic("ring-3 page-fault containment or cleanup smoke failed");

    debug_write("STARSTRUCKOS: ring-3 user page-fault containment smoke passed\r\n");
}


#define STARSTRUCK_USER_IRQ_CODE_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x6000ULL)
#define STARSTRUCK_USER_IRQ_STACK_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x7000ULL)
#define STARSTRUCK_USER_IRQ_STACK_TOP \
    (STARSTRUCK_USER_IRQ_STACK_PAGE + STARSTRUCK_KERNEL_PAGE_SIZE)

void starstruck_irq_frame_report(
    struct starstruck_x64_interrupt_frame *frame)
{
    /*
     * The timer stopped a user program: count its slice and pause it once
     * the slice is used. The interrupt is already acknowledged, so the timer
     * keeps ticking while other tasks run; kernel code is never paused.
     */
    if (starstruck_preemption_enabled != 0U && frame != NULL &&
        frame->vector == 0x20U && starstruck_x64_frame_from_user(frame)) {
        if (starstruck_preempt_smoke_active != 0U &&
            ++starstruck_preempt_smoke_ticks > 200U)
            kernel_panic("timer preemption smoke: the spinning program was never paused");
        (void)starstruck_x64_scheduler_timer_tick(&starstruck_scheduler_state, 1);
        return;
    }
    if (starstruck_user_irq_test_active == 0U || frame == NULL ||
        frame->vector != 0x20U || !starstruck_x64_frame_from_user(frame))
        return;

    ++starstruck_user_irq_frame_count;
    if (frame->error_code == 0U &&
        frame->code_segment == STARSTRUCK_X64_USER_CODE_SELECTOR &&
        frame->stack_segment == STARSTRUCK_X64_USER_DATA_SELECTOR &&
        (frame->rflags & 0x200U) != 0U &&
        frame->instruction_pointer >= STARSTRUCK_USER_IRQ_CODE_PAGE &&
        frame->instruction_pointer <
            STARSTRUCK_USER_IRQ_CODE_PAGE + STARSTRUCK_KERNEL_PAGE_SIZE &&
        frame->stack_pointer > STARSTRUCK_USER_IRQ_STACK_PAGE &&
        frame->stack_pointer <= STARSTRUCK_USER_IRQ_STACK_TOP) {
        /*
         * Redirect this one fixed test frame to its user-mode exit stub.
         * IRETQ must still restore CPL3; the continuation then exits normally.
         */
        frame->instruction_pointer = STARSTRUCK_USER_IRQ_CODE_PAGE +
            ((uintptr_t)starstruck_user_irq_smoke_exit -
             (uintptr_t)starstruck_user_irq_smoke_start);
        starstruck_user_irq_frame_valid = 1U;
    }
}

static void run_user_irq_return_smoke(void)
{
    uint64_t code_physical = 0U;
    uint64_t stack_physical = 0U;
    uint64_t exit_status = UINT64_MAX;
    uint64_t ticks_before;
    size_t code_size = (size_t)(
        (uintptr_t)starstruck_user_irq_smoke_end -
        (uintptr_t)starstruck_user_irq_smoke_start);

    if (code_size == 0U || code_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        !starstruck_address_space_create(
            &starstruck_smoke_space,
            &starstruck_virtual_memory,
            &starstruck_physical_memory,
            16U) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_IRQ_CODE_PAGE, &code_physical) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_IRQ_STACK_PAGE, &stack_physical) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_space,
            STARSTRUCK_USER_IRQ_CODE_PAGE,
            starstruck_user_irq_smoke_start, code_size) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_IRQ_CODE_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ |
                STARSTRUCK_VMM_USER_ACCESS_EXECUTE) ||
        !starstruck_x64_user_process_prepare(
            &starstruck_user_irq_process,
            &starstruck_smoke_space,
            STARSTRUCK_USER_IRQ_CODE_PAGE,
            STARSTRUCK_USER_IRQ_STACK_TOP,
            0x202U) ||
        !starstruck_x64_scheduler_create_user_process(
            &starstruck_scheduler_state,
            &starstruck_user_irq_process,
            user_smoke_entry,
            &starstruck_user_irq_process,
            &starstruck_user_irq_task_id))
        kernel_panic("unable to prepare ring-3 IRQ-return smoke process");
    if (code_physical == 0U || stack_physical == 0U)
        kernel_panic("ring-3 IRQ smoke pages lack physical backing");

    starstruck_user_irq_frame_valid = 0U;
    starstruck_user_irq_frame_count = 0U;
    starstruck_user_irq_test_active = 1U;
    ticks_before = starstruck_timer_ticks;
    /* Only IRQ0 is enabled; the existing 100 Hz PIT is already configured. */
    starstruck_pic_set_masks(0xFEU, 0xFFU);
    __asm__ __volatile__("cli" : : : "memory");

    if (!starstruck_x64_scheduler_run(&starstruck_scheduler_state) ||
        !starstruck_x64_scheduler_get_exit_status(
            &starstruck_scheduler_state,
            starstruck_user_irq_task_id, &exit_status) ||
        exit_status != 0xA6U)
        kernel_panic("ring-3 IRQ-return smoke process did not exit cleanly");

    __asm__ __volatile__("cli" : : : "memory");
    starstruck_user_irq_test_active = 0U;
    starstruck_pic_set_masks(0xFFU, 0xFFU);
    if (starstruck_user_irq_frame_count == 0U ||
        starstruck_user_irq_frame_valid == 0U ||
        starstruck_timer_ticks <= ticks_before ||
        starstruck_scheduler_state.current != NULL ||
        starstruck_scheduler_state.active_cr3 !=
            starstruck_virtual_memory.root_physical_address ||
        !starstruck_x64_scheduler_reap(
            &starstruck_scheduler_state, starstruck_user_irq_task_id) ||
        !starstruck_x64_user_process_destroy(&starstruck_user_irq_process) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_IRQ_STACK_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_IRQ_CODE_PAGE) ||
        !starstruck_address_space_destroy(&starstruck_smoke_space))
        kernel_panic("ring-3 IRQ frame validation, IRETQ return, or cleanup failed");

    debug_write("STARSTRUCKOS: ring-3 hardware IRQ0 return and cleanup smoke passed\r\n");
}


#define STARSTRUCK_USER_XSTATE_CODE_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x8000ULL)
#define STARSTRUCK_USER_XSTATE_STACK_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x9000ULL)
#define STARSTRUCK_USER_XSTATE_STACK_TOP \
    (STARSTRUCK_USER_XSTATE_STACK_PAGE + STARSTRUCK_KERNEL_PAGE_SIZE)

static void run_user_xstate_smoke(void)
{
    uint64_t code_a_physical = 0U;
    uint64_t stack_a_physical = 0U;
    uint64_t code_b_physical = 0U;
    uint64_t stack_b_physical = 0U;
    uint64_t status_a = UINT64_MAX;
    uint64_t status_b = UINT64_MAX;
    size_t code_a_size = (size_t)(
        (uintptr_t)starstruck_user_xstate_a_end -
        (uintptr_t)starstruck_user_xstate_a_start);
    size_t code_b_size = (size_t)(
        (uintptr_t)starstruck_user_xstate_b_end -
        (uintptr_t)starstruck_user_xstate_b_start);

    if (starstruck_x64_xstate_mode != STARSTRUCK_X64_XSTATE_XSAVE ||
        (starstruck_x64_xstate_mask & STARSTRUCK_X64_XCR0_AVX) == 0U) {
        debug_write("STARSTRUCKOS: user-mode AVX state isolation smoke skipped; AVX unavailable\r\n");
        return;
    }

    if (code_a_size == 0U || code_a_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        code_b_size == 0U || code_b_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        !starstruck_address_space_create(
            &starstruck_smoke_space,
            &starstruck_virtual_memory, &starstruck_physical_memory, 16U) ||
        !starstruck_address_space_create(
            &starstruck_smoke_second_space,
            &starstruck_virtual_memory, &starstruck_physical_memory, 16U) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_XSTATE_CODE_PAGE, &code_a_physical) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_XSTATE_STACK_PAGE, &stack_a_physical) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_second_space,
            STARSTRUCK_USER_XSTATE_CODE_PAGE, &code_b_physical) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_second_space,
            STARSTRUCK_USER_XSTATE_STACK_PAGE, &stack_b_physical) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_space, STARSTRUCK_USER_XSTATE_CODE_PAGE,
            starstruck_user_xstate_a_start, code_a_size) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_second_space, STARSTRUCK_USER_XSTATE_CODE_PAGE,
            starstruck_user_xstate_b_start, code_b_size) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_XSTATE_CODE_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_second_space, STARSTRUCK_USER_XSTATE_CODE_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE) ||
        !starstruck_x64_user_process_prepare(
            &starstruck_user_xstate_a_process, &starstruck_smoke_space,
            STARSTRUCK_USER_XSTATE_CODE_PAGE, STARSTRUCK_USER_XSTATE_STACK_TOP,
            0x202U) ||
        !starstruck_x64_user_process_prepare(
            &starstruck_user_xstate_b_process, &starstruck_smoke_second_space,
            STARSTRUCK_USER_XSTATE_CODE_PAGE, STARSTRUCK_USER_XSTATE_STACK_TOP,
            0x202U) ||
        !starstruck_x64_scheduler_create_user_process(
            &starstruck_scheduler_state, &starstruck_user_xstate_a_process,
            user_smoke_entry, &starstruck_user_xstate_a_process,
            &starstruck_user_xstate_a_task_id) ||
        !starstruck_x64_scheduler_create_user_process(
            &starstruck_scheduler_state, &starstruck_user_xstate_b_process,
            user_smoke_entry, &starstruck_user_xstate_b_process,
            &starstruck_user_xstate_b_task_id))
        kernel_panic("unable to prepare paired user-mode AVX isolation tasks");
    if (code_a_physical == 0U || stack_a_physical == 0U ||
        code_b_physical == 0U || stack_b_physical == 0U)
        kernel_panic("user-mode AVX smoke pages lack physical backing");

    starstruck_pic_set_masks(0xFFU, 0xFFU);
    __asm__ __volatile__("cli" : : : "memory");
    if (!starstruck_x64_scheduler_run(&starstruck_scheduler_state) ||
        !starstruck_x64_scheduler_get_exit_status(
            &starstruck_scheduler_state, starstruck_user_xstate_a_task_id,
            &status_a) ||
        !starstruck_x64_scheduler_get_exit_status(
            &starstruck_scheduler_state, starstruck_user_xstate_b_task_id,
            &status_b) ||
        status_a != 0xA1U || status_b != 0xB1U ||
        starstruck_scheduler_state.current != NULL ||
        starstruck_scheduler_state.active_cr3 !=
            starstruck_virtual_memory.root_physical_address ||
        !starstruck_x64_scheduler_reap(
            &starstruck_scheduler_state, starstruck_user_xstate_a_task_id) ||
        !starstruck_x64_scheduler_reap(
            &starstruck_scheduler_state, starstruck_user_xstate_b_task_id) ||
        !starstruck_x64_user_process_destroy(&starstruck_user_xstate_a_process) ||
        !starstruck_x64_user_process_destroy(&starstruck_user_xstate_b_process) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_XSTATE_STACK_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_XSTATE_CODE_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_second_space, STARSTRUCK_USER_XSTATE_STACK_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_second_space, STARSTRUCK_USER_XSTATE_CODE_PAGE) ||
        !starstruck_address_space_destroy(&starstruck_smoke_space) ||
        !starstruck_address_space_destroy(&starstruck_smoke_second_space))
        kernel_panic("user-mode AVX state isolation or cleanup smoke failed");

    debug_write("STARSTRUCKOS: user-mode AVX task-state isolation smoke passed\r\n");
}

#define STARSTRUCK_USER_PREEMPT_SPINNER_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x10000ULL)
#define STARSTRUCK_USER_PREEMPT_SETTER_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x11000ULL)
#define STARSTRUCK_USER_PREEMPT_SPINNER_STACK_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x12000ULL)
#define STARSTRUCK_USER_PREEMPT_SETTER_STACK_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x13000ULL)
/* Fixed in user_xstate_smoke.S: the page both programs share. */
#define STARSTRUCK_USER_PREEMPT_SHARED_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x14000ULL)

/*
 * A program that never gives the processor back is paused by the timer.
 * The spinner loops until the setter writes a word to their shared page.
 * The setter yields once before writing, so the spinner is already spinning
 * whichever task the scheduler starts first, and the write can only happen
 * after the timer pauses the spinner. Both share one address space here only to share the
 * page; the timer pauses programs in separate spaces the same way.
 */
/*
 * Two programs share a page: the spinner never yields and loops until the
 * setter writes it. With spinner_share 0 the timer must pause the spinner
 * (timer preemption). With a share, the spinner hits its processor-time
 * budget at once and waits for the next window, which this test shortens to
 * 3 ticks (docs/architecture/service-manager.md, step 2).
 */
static void run_preempt_programs(uint32_t spinner_share)
{
    struct starstruck_x64_user_process *spinner = &starstruck_user_xstate_a_process;
    struct starstruck_x64_user_process *setter = &starstruck_user_xstate_b_process;
    uint64_t spinner_code = 0U, setter_code = 0U, spinner_stack = 0U;
    uint64_t setter_stack = 0U, shared = 0U;
    uint64_t spinner_status = UINT64_MAX, setter_status = UINT64_MAX;
    uint64_t preemptions_before = starstruck_scheduler_state.preemptions;
    uint64_t throttles_before = starstruck_scheduler_state.throttles;
    uint64_t spinner_ticks = 0U;
    unsigned int runs = 0U;
    size_t spinner_size = (size_t)(
        (uintptr_t)starstruck_user_preempt_spinner_end -
        (uintptr_t)starstruck_user_preempt_spinner_start);
    size_t setter_size = (size_t)(
        (uintptr_t)starstruck_user_preempt_setter_end -
        (uintptr_t)starstruck_user_preempt_setter_start);

    if (spinner_size == 0U || spinner_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        setter_size == 0U || setter_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        !starstruck_address_space_create(
            &starstruck_smoke_space,
            &starstruck_virtual_memory, &starstruck_physical_memory, 16U) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_PREEMPT_SPINNER_PAGE, &spinner_code) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_PREEMPT_SETTER_PAGE, &setter_code) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_PREEMPT_SPINNER_STACK_PAGE, &spinner_stack) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_PREEMPT_SETTER_STACK_PAGE, &setter_stack) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_PREEMPT_SHARED_PAGE, &shared) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_space, STARSTRUCK_USER_PREEMPT_SPINNER_PAGE,
            starstruck_user_preempt_spinner_start, spinner_size) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_space, STARSTRUCK_USER_PREEMPT_SETTER_PAGE,
            starstruck_user_preempt_setter_start, setter_size) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_PREEMPT_SPINNER_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_PREEMPT_SETTER_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE) ||
        !starstruck_x64_user_process_prepare(
            spinner, &starstruck_smoke_space,
            STARSTRUCK_USER_PREEMPT_SPINNER_PAGE,
            STARSTRUCK_USER_PREEMPT_SPINNER_STACK_PAGE + STARSTRUCK_KERNEL_PAGE_SIZE,
            0x202U) ||
        !starstruck_x64_user_process_prepare(
            setter, &starstruck_smoke_space,
            STARSTRUCK_USER_PREEMPT_SETTER_PAGE,
            STARSTRUCK_USER_PREEMPT_SETTER_STACK_PAGE + STARSTRUCK_KERNEL_PAGE_SIZE,
            0x202U) ||
        !starstruck_x64_scheduler_create_user_process(
            &starstruck_scheduler_state, spinner, user_smoke_entry, spinner,
            &starstruck_user_xstate_a_task_id) ||
        !starstruck_x64_scheduler_create_user_process(
            &starstruck_scheduler_state, setter, user_smoke_entry, setter,
            &starstruck_user_xstate_b_task_id))
        kernel_panic("unable to prepare the timer preemption smoke");
    if (spinner_code == 0U || setter_code == 0U || spinner_stack == 0U ||
        setter_stack == 0U || shared == 0U)
        kernel_panic("timer preemption smoke pages lack physical backing");

    if (spinner_share != 0U) {
        starstruck_scheduler_state.cpu_window_length = 3U;
        starstruck_scheduler_state.cpu_window_start = starstruck_timer_ticks;
        if (!starstruck_x64_scheduler_set_cpu_share(&starstruck_scheduler_state,
                starstruck_user_xstate_a_task_id, spinner_share))
            kernel_panic("unable to give the spinner a processor-time budget");
    }
    starstruck_preempt_smoke_ticks = 0U;
    starstruck_preempt_smoke_active = 1U;
    starstruck_preemption_enabled = 1U;
    /* Only the timer; the 100 Hz PIT is already running. */
    starstruck_pic_set_masks(0xFEU, 0xFFU);
    __asm__ __volatile__("cli" : : : "memory");
    while (!starstruck_x64_scheduler_get_exit_status(
               &starstruck_scheduler_state, starstruck_user_xstate_a_task_id,
               &spinner_status) ||
           !starstruck_x64_scheduler_get_exit_status(
               &starstruck_scheduler_state, starstruck_user_xstate_b_task_id,
               &setter_status)) {
        if (++runs > 400U)
            kernel_panic("timer preemption smoke did not finish");
        (void)starstruck_x64_scheduler_roll_cpu_window(
            &starstruck_scheduler_state, starstruck_timer_ticks);
        if (!starstruck_x64_scheduler_run(&starstruck_scheduler_state)) {
            /* Only a program waiting for its next budget window. */
            if (spinner_share == 0U)
                kernel_panic("timer preemption smoke did not finish");
            __asm__ __volatile__("sti; hlt; cli" : : : "memory");
        }
    }
    starstruck_scheduler_state.cpu_window_length = STARSTRUCK_X64_CPU_WINDOW_TICKS;
    __asm__ __volatile__("cli" : : : "memory");
    starstruck_pic_set_masks(0xFFU, 0xFFU);
    starstruck_preempt_smoke_active = 0U;

    /* The spinner ran at least one full slice: its processor time shows it. */
    if (!starstruck_x64_scheduler_cpu_ticks(&starstruck_scheduler_state,
            starstruck_user_xstate_a_task_id, &spinner_ticks))
        spinner_ticks = 0U;
    if (spinner_status != 0xA7U || setter_status != 0xB7U ||
        (spinner_share == 0U &&
         (spinner_ticks < STARSTRUCK_X64_SCHEDULER_SLICE_TICKS ||
          starstruck_scheduler_state.preemptions == preemptions_before)) ||
        (spinner_share != 0U &&
         (spinner_ticks < spinner_share ||
          starstruck_scheduler_state.throttles == throttles_before)) ||
        starstruck_scheduler_state.current != NULL ||
        starstruck_scheduler_state.active_cr3 !=
            starstruck_virtual_memory.root_physical_address ||
        !starstruck_x64_scheduler_reap(
            &starstruck_scheduler_state, starstruck_user_xstate_a_task_id) ||
        !starstruck_x64_scheduler_reap(
            &starstruck_scheduler_state, starstruck_user_xstate_b_task_id) ||
        !starstruck_x64_user_process_destroy(spinner) ||
        !starstruck_x64_user_process_destroy(setter) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_PREEMPT_SHARED_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_PREEMPT_SETTER_STACK_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_PREEMPT_SPINNER_STACK_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_PREEMPT_SETTER_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_PREEMPT_SPINNER_PAGE) ||
        !starstruck_address_space_destroy(&starstruck_smoke_space)) {
        debug_write("STARSTRUCKOS: timer preemption smoke: spinner status ");
        debug_write_u64(spinner_status);
        debug_write(", setter status ");
        debug_write_u64(setter_status);
        debug_write(", spinner ticks ");
        debug_write_u64(spinner_ticks);
        debug_write(", pauses ");
        debug_write_u64(starstruck_scheduler_state.preemptions - preemptions_before);
        debug_write(", budget stops ");
        debug_write_u64(starstruck_scheduler_state.throttles - throttles_before);
        debug_write("\r\n");
        kernel_panic(spinner_share == 0U ? "timer preemption smoke failed"
                                         : "processor-time budget smoke failed");
    }

    if (spinner_share == 0U) {
        debug_write("STARSTRUCKOS: timer preemption smoke passed: a program that never yields was paused ");
        debug_write_u64(starstruck_scheduler_state.preemptions - preemptions_before);
        debug_write(" time(s)\r\n");
    } else {
        debug_write("STARSTRUCKOS: processor-time budget smoke passed: a program over its share waited ");
        debug_write_u64(starstruck_scheduler_state.throttles - throttles_before);
        debug_write(" time(s) for its next window\r\n");
    }
}

static void run_user_preemption_smoke(void)
{
    run_preempt_programs(0U);
}

static void run_cpu_budget_smoke(void)
{
    run_preempt_programs(1U);
}



/* The stand-in WRAITH service's code and stack (wraith launch smoke). */
#define STARSTRUCK_WRAITH_SMOKE_SERVICE_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x10000ULL)
#define STARSTRUCK_WRAITH_SMOKE_SERVICE_STACK_PAGE \
    (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x12000ULL)
/*
 * The wait for an answer in this smoke: 2 ticks rather than 2 s. That is at
 * least one full tick (10 ms) for the answers that do come, which arrive
 * within microseconds, and keeps the silent case short at startup.
 */
#define STARSTRUCK_WRAITH_SMOKE_TIMEOUT_TICKS 2U

/*
 * The WRAITH program-start check, end to end (docs/architecture/
 * wraith-hooks.md). The kernel registers a stand-in WRAITH service and gives
 * it the channel's other end; a second program starts the first-program
 * image four times with the spawn system call. The service allows the
 * first, blocks the second, stays silent on the third (the kernel's wait
 * runs out) and quits on the fourth. Only the first runs. Afterwards the
 * kernel forgets the stand-in, so the running system is not armed by it.
 */
static void run_wraith_launch_smoke(void)
{
    struct starstruck_x64_user_process *launcher = &starstruck_user_xstate_a_process;
    struct starstruck_x64_user_process *service = &starstruck_user_xstate_b_process;
    const struct starstruck_x64_wraith_monitor *monitor =
        &starstruck_kernel_objects.wraith;
    uint64_t launcher_code = 0U, launcher_stack = 0U, image_page = 0U;
    uint64_t service_code = 0U, service_stack = 0U;
    uint64_t launcher_status = UINT64_MAX, service_status = UINT64_MAX;
    uint64_t start_ticks;
    uint32_t service_endpoint = 0U, service_handle = 0U;
    int launcher_valid = 0, service_valid = 0, service_reaped = 0;
    int children = 0;
    size_t launcher_size = (size_t)(
        (uintptr_t)starstruck_wraith_smoke_launcher_end -
        (uintptr_t)starstruck_wraith_smoke_launcher_start);
    size_t service_size = (size_t)(
        (uintptr_t)starstruck_wraith_smoke_service_end -
        (uintptr_t)starstruck_wraith_smoke_service_start);
    size_t image_size = (size_t)(
        (uintptr_t)starstruck_first_program_image_end -
        (uintptr_t)starstruck_first_program_image_start);

    if (launcher_size == 0U || launcher_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        service_size == 0U || service_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        image_size == 0U || image_size > STARSTRUCK_KERNEL_PAGE_SIZE ||
        monitor->armed != 0U ||
        !starstruck_address_space_create(
            &starstruck_smoke_space,
            &starstruck_virtual_memory, &starstruck_physical_memory, 16U) ||
        /* The service in memory of its own, as the real one will be. */
        !starstruck_address_space_create(
            &starstruck_smoke_second_space,
            &starstruck_virtual_memory, &starstruck_physical_memory, 16U) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_CODE_PAGE, &launcher_code) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_STACK_PAGE, &launcher_stack) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_space,
            STARSTRUCK_SPAWN_PARENT_IMAGE_PAGE, &image_page) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_second_space,
            STARSTRUCK_WRAITH_SMOKE_SERVICE_PAGE, &service_code) ||
        !starstruck_address_space_allocate_user_page(
            &starstruck_smoke_second_space,
            STARSTRUCK_WRAITH_SMOKE_SERVICE_STACK_PAGE, &service_stack) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_CODE_PAGE,
            starstruck_wraith_smoke_launcher_start, launcher_size) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_space, STARSTRUCK_SPAWN_PARENT_IMAGE_PAGE,
            starstruck_first_program_image_start, image_size) ||
        !starstruck_address_space_copy_to_user(
            &starstruck_smoke_second_space, STARSTRUCK_WRAITH_SMOKE_SERVICE_PAGE,
            starstruck_wraith_smoke_service_start, service_size) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_CODE_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_space, STARSTRUCK_SPAWN_PARENT_IMAGE_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ) ||
        !starstruck_address_space_seal_user_page(
            &starstruck_smoke_second_space, STARSTRUCK_WRAITH_SMOKE_SERVICE_PAGE,
            STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE) ||
        !starstruck_x64_user_process_prepare(
            launcher, &starstruck_smoke_space,
            STARSTRUCK_USER_SMOKE_CODE_PAGE, STARSTRUCK_USER_SMOKE_STACK_TOP, 0x202U) ||
        !starstruck_x64_user_process_prepare(
            service, &starstruck_smoke_second_space,
            STARSTRUCK_WRAITH_SMOKE_SERVICE_PAGE,
            STARSTRUCK_WRAITH_SMOKE_SERVICE_STACK_PAGE + STARSTRUCK_KERNEL_PAGE_SIZE,
            0x202U) ||
        starstruck_rust_handle_table_init(&starstruck_user_smoke_handles) !=
            STARSTRUCK_HANDLE_OK ||
        starstruck_rust_handle_table_init(&starstruck_user_smoke_peer_handles) !=
            STARSTRUCK_HANDLE_OK ||
        !starstruck_x64_user_process_attach_handles(
            launcher, &starstruck_user_smoke_handles) ||
        !starstruck_x64_user_process_attach_handles(
            service, &starstruck_user_smoke_peer_handles) ||
        starstruck_x64_wraith_register(
            &starstruck_kernel_objects, &service_endpoint) != 0 ||
        starstruck_rust_handle_insert(&starstruck_user_smoke_peer_handles,
            STARSTRUCK_X64_OBJECT_KIND_CHANNEL, STARSTRUCK_X64_CHANNEL_RIGHTS,
            service_endpoint, &service_handle) != STARSTRUCK_HANDLE_OK ||
        service_handle != 0x10001U ||
        !starstruck_x64_scheduler_create_user_process(
            &starstruck_scheduler_state, service, user_smoke_entry, service,
            &starstruck_user_xstate_b_task_id) ||
        !starstruck_x64_scheduler_create_user_process(
            &starstruck_scheduler_state, launcher, user_smoke_entry, launcher,
            &starstruck_user_xstate_a_task_id))
        kernel_panic("unable to prepare the WRAITH launch smoke");
    if (launcher_code == 0U || launcher_stack == 0U || image_page == 0U ||
        service_code == 0U || service_stack == 0U)
        kernel_panic("WRAITH launch smoke pages lack physical backing");
    starstruck_kernel_objects.wraith.timeout_ticks =
        STARSTRUCK_WRAITH_SMOKE_TIMEOUT_TICKS;

    /* The timer runs, so the silent question's wait can run out. */
    starstruck_pic_set_masks(0xFEU, 0xFFU);
    __asm__ __volatile__("cli" : : : "memory");
    start_ticks = starstruck_timer_ticks;
    for (;;) {
        uint64_t child_id = 0U, child_status = 0U;
        int32_t reaped = starstruck_x64_spawn_reap_exited(
            &starstruck_spawner_state, &child_id, &child_status);
        if (reaped < 0)
            kernel_panic("WRAITH launch smoke could not reap a child");
        if (reaped == 1)
            ++children;
        /* The service's end closes when it is cleaned up: that wakes the asker. */
        if (!service_reaped && starstruck_x64_scheduler_get_exit_status(
                &starstruck_scheduler_state, starstruck_user_xstate_b_task_id,
                &service_status)) {
            if (starstruck_x64_user_process_reap(
                    &starstruck_scheduler_state, service,
                    starstruck_user_xstate_b_task_id,
                    starstruck_x64_kernel_object_release,
                    &starstruck_kernel_objects,
                    &service_status, &service_valid) !=
                    STARSTRUCK_X64_USER_PROCESS_REAP_OK)
                kernel_panic("WRAITH launch smoke could not reap the service");
            service_reaped = 1;
        }
        if (starstruck_x64_scheduler_get_exit_status(
                &starstruck_scheduler_state, starstruck_user_xstate_a_task_id,
                &launcher_status))
            break;
        (void)starstruck_x64_scheduler_wake_expired(
            &starstruck_scheduler_state, starstruck_timer_ticks);
        if (starstruck_timer_ticks - start_ticks > 100U) {
            debug_write("STARSTRUCKOS: WRAITH launch smoke stuck: asked ");
            debug_write_u64(monitor->asked);
            debug_write(", answered ");
            debug_write_u64(monitor->answered);
            debug_write(", unanswered ");
            debug_write_u64(monitor->unanswered);
            debug_write("\r\n");
            kernel_panic("WRAITH launch smoke did not finish");
        }
        if (!starstruck_x64_scheduler_run(&starstruck_scheduler_state))
            /* Everyone asleep: wait for the next tick. */
            __asm__ __volatile__("sti; hlt; cli" : : : "memory");
    }
    __asm__ __volatile__("cli" : : : "memory");
    starstruck_pic_set_masks(0xFFU, 0xFFU);

    if (starstruck_x64_user_process_reap(
            &starstruck_scheduler_state, launcher,
            starstruck_user_xstate_a_task_id,
            starstruck_x64_kernel_object_release, &starstruck_kernel_objects,
            &launcher_status, &launcher_valid) !=
            STARSTRUCK_X64_USER_PROCESS_REAP_OK ||
        launcher_valid != 1 || launcher_status != 0x58U ||
        !service_reaped || service_valid != 1 || service_status != 0x57U ||
        /* Four questions: two answers, one wait run out, one service gone. */
        monitor->asked != 4U || monitor->answered != 2U ||
        monitor->unanswered != 2U || monitor->service_gone == 0U ||
        monitor->pending_sequence != 0U ||
        starstruck_x64_spawn_live_children(&starstruck_spawner_state) != 0U ||
        children > 1) {
        debug_write("STARSTRUCKOS: WRAITH launch smoke: launcher status ");
        debug_write_u64(launcher_status);
        debug_write(", service status ");
        debug_write_u64(service_status);
        debug_write(", asked ");
        debug_write_u64(monitor->asked);
        debug_write(", answered ");
        debug_write_u64(monitor->answered);
        debug_write(", unanswered ");
        debug_write_u64(monitor->unanswered);
        debug_write("\r\n");
        kernel_panic("WRAITH launch smoke failed");
    }
    starstruck_x64_wraith_reset(&starstruck_kernel_objects);
    if (starstruck_kernel_objects.wraith.armed != 0U ||
        starstruck_rust_channel_pool_validate(&starstruck_channel_pool_state) != 0 ||
        starstruck_rust_handle_table_validate(&starstruck_user_smoke_handles) != 0 ||
        starstruck_rust_handle_table_validate(&starstruck_user_smoke_peer_handles) != 0 ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_second_space, STARSTRUCK_WRAITH_SMOKE_SERVICE_STACK_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_second_space, STARSTRUCK_WRAITH_SMOKE_SERVICE_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_SPAWN_PARENT_IMAGE_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_STACK_PAGE) ||
        !starstruck_address_space_unmap_user_page(
            &starstruck_smoke_space, STARSTRUCK_USER_SMOKE_CODE_PAGE) ||
        !starstruck_address_space_destroy(&starstruck_smoke_space) ||
        !starstruck_address_space_destroy(&starstruck_smoke_second_space))
        kernel_panic("WRAITH launch smoke cleanup failed");

    debug_write("STARSTRUCKOS: WRAITH launch check smoke passed: allowed 1, blocked 1, no answer in time 1, service gone 1\r\n");
}

/*
 * Printed once, the first time the bootstrap context has nothing to do and
 * halts. scripts/perf-budget.py reads these two lines; keep their format.
 * Memory: free and in-use pages of the usable pool, pages the kernel itself
 * allocated, and the loader-placed kernel image, kernel stack and frame
 * metadata (which live outside the usable pool). Time: raw TSC values; under
 * QEMU -icount they count virtual nanoseconds since machine reset.
 */
/* The startup theme (start_startup_sound, below the HD Audio start-up). */
static uint8_t starstruck_startup_sound_active;
static void start_startup_sound(void);
static void pump_startup_sound(void);

static void report_idle_footprint(void)
{
    uint64_t idle_tsc = read_tsc();
    uint64_t free_pages = starstruck_physical_memory.free_pages;
    uint64_t in_use_pages = starstruck_boot_usable_pages >= free_pages ?
        starstruck_boot_usable_pages - free_pages : 0U;

    debug_write("STARSTRUCKOS: idle memory; usable pages: ");
    debug_write_u64(starstruck_boot_usable_pages);
    debug_write("; free pages: ");
    debug_write_u64(free_pages);
    debug_write("; in-use pages: ");
    debug_write_u64(in_use_pages);
    debug_write("; kernel-allocated pages: ");
    debug_write_u64(starstruck_physical_memory.allocated_pages);
    debug_write("; heap bytes: ");
    debug_write_u64(starstruck_kernel_heap_memory.heap.allocated_bytes);
    debug_write("; kernel image bytes: ");
    debug_write_u64(starstruck_boot_kernel_image_bytes);
    debug_write("; kernel stack bytes: ");
    debug_write_u64(starstruck_boot_kernel_stack_bytes);
    debug_write("; frame metadata bytes: ");
    debug_write_u64(starstruck_boot_frame_metadata_bytes);
    debug_write("\r\n");
    debug_write("STARSTRUCKOS: idle timing; tsc at kernel entry: ");
    debug_write_u64(starstruck_boot_tsc_kernel_entry);
    debug_write("; tsc at idle: ");
    debug_write_u64(idle_tsc);
    debug_write("\r\n");
}

/*
 * The first time the bootstrap loop has nothing to run: report the idle
 * footprint (boot time and RAM), then start what must not be measured.
 */
static void report_first_idle(void)
{
    if (starstruck_idle_reported != 0U)
        return;
    starstruck_idle_reported = 1U;
    report_idle_footprint();
    /* After the idle report, so boot time and idle memory are measured without it. */
    start_startup_sound();
    live_wipe_test_hook();
}

static void debug_write_hex_byte(uint8_t value);

static void debug_write_signed(int32_t value)
{
    if (value < 0) {
        debug_write("-");
        debug_write_u64((uint64_t)(-(int64_t)value));
    } else {
        debug_write_u64((uint64_t)value);
    }
}

/*
 * USB keyboards and mice (docs/architecture/usb.md, step 3): one poll per
 * wake of the idle loop, with interrupts off, into the PS/2 queues. Which
 * key was pressed is logged only in the QEMU test run, and only once.
 */
static void poll_usb_input(void)
{
    static uint8_t logged_key;
    static uint8_t logged_move;
    struct starstruck_usb_poll_result result;

    if (starstruck_usb_running == 0U)
        return;
    if (!starstruck_rust_usb_poll(
            (struct starstruck_keyboard *)&starstruck_keyboard_state,
            (struct starstruck_pointer_queue *)&starstruck_pointer_events, &result) ||
        starstruck_usb_log_input == 0U)
        return;
    if (result.key_events != 0U && logged_key == 0U) {
        logged_key = 1U;
        debug_write("STARSTRUCKOS: QEMU test run: USB keyboard key reached the keyboard queue: set-1 code 0x");
        debug_write_hex_byte(result.last_key);
        debug_write("\r\n");
    }
    if (result.mouse_events != 0U && logged_move == 0U) {
        logged_move = 1U;
        debug_write("STARSTRUCKOS: QEMU test run: USB mouse move reached the pointer queue: x ");
        debug_write_signed(result.last_dx);
        debug_write(", y ");
        debug_write_signed(result.last_dy);
        debug_write("\r\n");
    }
}

/*
 * Live mode (docs/architecture/live-image.md, stage L4): the USB stick and
 * DVD drivers report when the disc or stick the live session started from
 * goes away. This logs it once. Acting on it (the RAM wipe and power off)
 * is the kernel core's part; until that is hooked up nothing else happens.
 */
static void poll_boot_medium(void)
{
    static uint8_t reported;
    struct starstruck_boot_medium medium;

    if (starstruck_dvd_running != 0U)
        (void)starstruck_rust_dvd_poll();
    if (reported != 0U || !starstruck_live_mode() ||
        starstruck_rust_boot_medium_removed(&medium) == 0U)
        return;
    reported = 1U;
    debug_write("STARSTRUCKOS: live mode: boot medium removed: ");
    debug_write(medium.kind == STARSTRUCK_BOOT_MEDIUM_DVD ? "DVD drive on SATA port "
                                                          : "USB stick on port ");
    debug_write_u64(medium.location);
    debug_write("\r\n");
}

static __attribute__((noreturn)) void start_desktop_session(
    const struct starstruck_boot_info *info)
{
    const struct starstruck_ps2_io io = {
        0, ps2_read_status, ps2_read_data, ps2_write_command, ps2_write_data
    };
    uint8_t keyboard_active = 0U;
    uint8_t mouse_active = 0U;
    uint8_t master_mask = 0xFEU;
    uint8_t slave_mask = 0xFFU;
    if (info == NULL)
        kernel_panic("missing boot information for desktop scheduler");

    __asm__ __volatile__("cli" : : : "memory");
    starstruck_pic_set_masks(0xFFU, 0xFFU);

    starstruck_terminal_output_init(&starstruck_terminal_output_state);
    if (!starstruck_vfs_init(&starstruck_vfs_state))
        kernel_panic("unable to initialize in-memory VFS");
    refresh_explorer_listing();

    if (starstruck_renderer_ready != 0U) {
        if (!starstruck_pointer_state_init(
                &starstruck_pointer,
                starstruck_desktop_renderer.info->width,
                starstruck_desktop_renderer.info->height))
            kernel_panic("unable to initialize desktop pointer state");
        starstruck_desktop_layout_ready = (uint8_t)
            starstruck_desktop_layout_init(
                &starstruck_desktop_layout_state,
                starstruck_desktop_renderer.info->width,
                starstruck_desktop_renderer.info->height);
        if (starstruck_desktop_layout_ready != 0U)
            starstruck_desktop_manager_ready = (uint8_t)
                starstruck_desktop_manager_init(
                    &starstruck_desktop_manager_state,
                    &starstruck_desktop_layout_state);
        if (starstruck_desktop_manager_ready != 0U)
            desktop_back_buffer_init();
        starstruck_settings_init(&starstruck_settings_app);
        starstruck_taskmgr_init(&starstruck_task_manager_app);
        starstruck_calc_init(&starstruck_calculator_app);
        starstruck_notepad_init(&starstruck_notepad_app);
        /* Saved files, notes and settings replace the starting ones. */
        user_data_load();
        desktop_account_name_load();
        /* The sound menu shows what the drivers found, not sample devices. */
        if (!starstruck_audio_engine_attach(&starstruck_audio_engine_state,
                &starstruck_audio_backend_state))
            kernel_panic("unable to attach the audio engine");
        starstruck_audio_menu_init(&starstruck_audio_menu_state);
        starstruck_sound_page_init(&starstruck_sound_page_state);
        starstruck_update_placeholder_init(&starstruck_update_sample,
            &starstruck_update_backend_state);
        starstruck_updates_page_init(&starstruck_updates_page_state);
        starstruck_security_placeholder_init(&starstruck_security_sample,
            &starstruck_security_backend_state);
        starstruck_security_page_init(&starstruck_security_page_state);
        starstruck_protection_page_init(&starstruck_protection_page_state);
        wraith_service_start();
        /* Read once so the taskbar speaker shows the volume from the start. */
        (void)starstruck_audio_menu_refresh(&starstruck_audio_menu_state,
            &starstruck_audio_backend_state);
        /* First-boot setup runs only until it has been finished and saved
         * (setup_needed_at_boot). */
        starstruck_setup_init(&starstruck_setup_app);
        starstruck_setup_active = (uint8_t)setup_needed_at_boot();
        /*
         * Live disc: its own first screen instead of first-boot setup,
         * which belongs to an installed system (live-image.md). On a
         * screen too small for the cards it goes straight to the desktop.
         */
        if (starstruck_live_mode()) {
            struct starstruck_desktop_rect card;
            starstruck_setup_active = 0U;
            if (starstruck_live_card(starstruck_desktop_renderer.info->width,
                    starstruck_desktop_renderer.info->height,
                    STARSTRUCK_LIVE_SCREEN_WELCOME, &card)) {
                starstruck_live_screen = STARSTRUCK_LIVE_SCREEN_WELCOME;
                debug_write("STARSTRUCKOS: live welcome screen shown\r\n");
            }
        }
        if (starstruck_setup_active != 0U &&
            starstruck_user_data_state != STARSTRUCK_USER_DATA_ON)
            debug_write("STARSTRUCKOS: no place to save setup; it will show again after a restart\r\n");
        /* With a user data disk the Privacy switches were just loaded from
         * it and are saved again: setup starts from them and says so. */
        if (starstruck_user_data_state == STARSTRUCK_USER_DATA_ON) {
            starstruck_setup_app.saving_on = 1U;
            starstruck_setup_app.choices.location_services =
                starstruck_settings_app.privacy[STARSTRUCK_SETTINGS_LOCATION_SERVICES];
            starstruck_setup_app.choices.network_time_sync =
                starstruck_settings_app.privacy[STARSTRUCK_SETTINGS_NETWORK_TIME_SYNC];
            starstruck_setup_app.choices.diagnostic_history =
                starstruck_settings_app.privacy[STARSTRUCK_SETTINGS_DIAGNOSTIC_HISTORY_LOCAL];
        }
        starstruck_desktop_redraw_pending = 1U;
    } else {
        if (!starstruck_pointer_state_init(&starstruck_pointer, 640U, 400U))
            kernel_panic("unable to initialize headless pointer state");
        starstruck_desktop_layout_ready = 0U;
        starstruck_desktop_manager_ready = 0U;
    }

    starstruck_tty_init(&starstruck_terminal);
    starstruck_event_loop_init(
        &starstruck_event_loop_state,
        &starstruck_keyboard_state,
        &starstruck_terminal);
    if (!starstruck_event_loop_attach_pointer(
            &starstruck_event_loop_state,
            &starstruck_pointer_events,
            &starstruck_pointer) ||
        !starstruck_event_loop_set_pointer_handler(
            &starstruck_event_loop_state, desktop_pointer_event, 0) ||
        !starstruck_event_loop_set_keyboard_handler(
            &starstruck_event_loop_state, desktop_keyboard_event, 0) ||
        !starstruck_event_loop_set_terminal_focus(
            &starstruck_event_loop_state,
            starstruck_desktop_manager_state.active_app ==
                STARSTRUCK_DESKTOP_APP_TERMINAL))
        kernel_panic("unable to attach desktop input handlers");
    if (starstruck_desktop_redraw_pending != 0U) {
        desktop_redraw();
        starstruck_desktop_redraw_pending = 0U;
    }

    if (!starstruck_task_runtime_init(
            &starstruck_task_runtime_state,
            8U,
            &starstruck_heap_virtual_ranges,
            &starstruck_physical_memory,
            &starstruck_virtual_memory,
            16U) ||
        !starstruck_x64_scheduler_init(
            &starstruck_scheduler_state,
            &starstruck_task_runtime_state,
            info->kernel_stack_physical_base,
            info->kernel_stack_size) ||
        !starstruck_x64_scheduler_configure_tss(
            &starstruck_scheduler_state, &starstruck_tss) ||
        !starstruck_x64_scheduler_configure_kernel_vmm(
            &starstruck_scheduler_state, &starstruck_virtual_memory))
        kernel_panic("unable to initialize cooperative desktop scheduler");

    /* Keep the dispatcher context ready, but do not install the DPL3 IDT gate. */
    starstruck_syscall_context.scheduler = &starstruck_scheduler_state;
    starstruck_syscall_context.write = syscall_terminal_write;
    starstruck_syscall_context.write_context = &starstruck_terminal_output_state;
    /* Handles hold references on channels; close and teardown drop them. */
    if (starstruck_rust_channel_pool_init(&starstruck_channel_pool_state) !=
        STARSTRUCK_CHANNEL_OK)
        kernel_panic("unable to initialize the message channel pool");
    starstruck_syscall_context.retain_object = starstruck_x64_kernel_object_retain;
    starstruck_syscall_context.release_object = starstruck_x64_kernel_object_release;
    starstruck_syscall_context.object_context = &starstruck_kernel_objects;
    starstruck_syscall_context.channels = &starstruck_channel_pool_state;
    /* Initialized with the scheduler below, before any program can run. */
    starstruck_syscall_context.spawner = &starstruck_spawner_state;
    if (!starstruck_x64_syscall_entry_configure(&starstruck_syscall_context))
        kernel_panic("unable to configure syscall dispatcher context");
    debug_write("STARSTRUCKOS: syscall dispatcher context configured; DPL3 gate reserved for the fixed ring-3 smoke\r\n");

    /* Establish the shared kernel-stack PML4 slot before cloning address spaces. */
    if (!starstruck_x64_scheduler_create(
            &starstruck_scheduler_state,
            scheduler_stack_prewarm_task,
            NULL,
            &starstruck_scheduler_prewarm_task_id) ||
        !starstruck_task_runtime_terminate(
            &starstruck_task_runtime_state,
            starstruck_scheduler_prewarm_task_id) ||
        !starstruck_x64_scheduler_reap(
            &starstruck_scheduler_state,
            starstruck_scheduler_prewarm_task_id))
        kernel_panic("unable to prewarm shared kernel task-stack mappings");

    if (!starstruck_x64_spawner_init(&starstruck_spawner_state,
            &starstruck_scheduler_state, &starstruck_virtual_memory,
            &starstruck_physical_memory, starstruck_x64_kernel_object_release,
            &starstruck_kernel_objects))
        kernel_panic("unable to initialize the program spawner");

    if (STARSTRUCK_BOOT_SELF_TESTS) {
    if (!starstruck_address_space_create(
            &starstruck_smoke_space,
            &starstruck_virtual_memory,
            &starstruck_physical_memory,
            16U) ||
        !starstruck_x64_scheduler_create_in_address_space(
            &starstruck_scheduler_state,
            &starstruck_smoke_space,
            scheduler_address_space_smoke_task,
            &starstruck_smoke_space,
            &starstruck_scheduler_smoke_task_id) ||
        !starstruck_x64_scheduler_run(&starstruck_scheduler_state) ||
        starstruck_scheduler_smoke_passed == 0U ||
        starstruck_scheduler_state.active_cr3 !=
            starstruck_virtual_memory.root_physical_address ||
        !starstruck_x64_scheduler_reap(
            &starstruck_scheduler_state,
            starstruck_scheduler_smoke_task_id) ||
        !starstruck_address_space_destroy(&starstruck_smoke_space))
        kernel_panic("unable to validate scheduler address-space switching");

    debug_write("STARSTRUCKOS: scheduler CR3 and TSS smoke test passed\r\n");
    run_user_mode_smoke();
    run_user_channel_smoke();
    run_spawn_smoke();
    run_spawn_syscall_smoke();
    run_user_fault_smoke();
    run_user_irq_return_smoke();
    run_user_xstate_smoke();
    run_user_preemption_smoke();
    run_cpu_budget_smoke();
    run_wraith_launch_smoke();
    }
    /* The timer pauses programs from here on (the preemption smoke also turned it on). */
    starstruck_preemption_enabled = 1U;

    /*
     * The ring-3 smoke writes through the real write() system call into the
     * Terminal's output so that path is tested end to end. That text is for
     * the debug log only, so wipe it before the desktop shows the Terminal.
     */
    starstruck_terminal_output_clear(&starstruck_terminal_output_state);
    if (starstruck_terminal_output_state.count != 0U)
        kernel_panic("self-test text left in the Terminal");
    debug_write("STARSTRUCKOS: self-test text cleared from the Terminal\r\n");

    if (!starstruck_x64_scheduler_create(
            &starstruck_scheduler_state,
            desktop_event_task,
            NULL,
            &starstruck_desktop_task_id))
        kernel_panic("unable to create cooperative desktop task");
    debug_write("STARSTRUCKOS: desktop event task created with guarded stack\r\n");

    /* Configure controller IRQ bits while PIC lines are still masked. */
    if (starstruck_ps2_set_device_irqs(
            &io, &starstruck_ps2_state,
            starstruck_keyboard_ready != 0U,
            starstruck_mouse_ready != 0U)) {
        if (starstruck_keyboard_ready != 0U)
            keyboard_active = (uint8_t)
                starstruck_ps2_keyboard_command(&io, 0xF4U);
        if (starstruck_mouse_ready != 0U)
            mouse_active = (uint8_t)starstruck_ps2_mouse_enable_scanning(
                &io, &starstruck_ps2_mouse_state);

        /* Disable controller IRQ generation for devices whose scanning failed. */
        if (!starstruck_ps2_set_device_irqs(
                &io, &starstruck_ps2_state, keyboard_active, mouse_active)) {
            keyboard_active = 0U;
            mouse_active = 0U;
            debug_write("STARSTRUCKOS: unable to finalize PS/2 IRQ configuration; input disabled\r\n");
        }
    } else {
        keyboard_active = 0U;
        mouse_active = 0U;
        debug_write("STARSTRUCKOS: PS/2 controller IRQ setup unavailable; input disabled\r\n");
    }

    if (keyboard_active != 0U) {
        master_mask = (uint8_t)(master_mask & (uint8_t)~0x02U);
        debug_write("STARSTRUCKOS: PS/2 keyboard scanning enabled\r\n");
    }
    if (mouse_active != 0U) {
        master_mask = (uint8_t)(master_mask & (uint8_t)~0x04U);
        slave_mask = (uint8_t)(slave_mask & (uint8_t)~0x10U);
        debug_write("STARSTRUCKOS: PS/2 mouse scanning and IRQ12 enabled\r\n");
    }

    starstruck_pic_set_masks(master_mask, slave_mask);
    debug_write("STARSTRUCKOS: persistent foreground input session started\r\n");
    __asm__ __volatile__("sti" : : : "memory");
    debug_write("STARSTRUCKOS: cooperative desktop scheduler active\r\n");
    start_after_boot_program();

    /* Start the foreground task; it blocks back to this bootstrap context. */
    if (!starstruck_x64_scheduler_run(&starstruck_scheduler_state))
        kernel_panic("unable to start cooperative desktop scheduler");

    for (;;) {
        int input, programs, woken;

        __asm__ __volatile__("cli" : : : "memory");
        poll_usb_input();
        poll_boot_medium();
        if (starstruck_startup_sound_active != 0U)
            pump_startup_sound();
        reap_finished_programs();
        /* Timed sleeps end here; the timer brings the loop back every tick. */
        woken = starstruck_x64_scheduler_wake_expired(
            &starstruck_scheduler_state, starstruck_timer_ticks) != 0U;
        /* A new processor-time window lets programs over budget run again. */
        if (starstruck_x64_scheduler_roll_cpu_window(
                &starstruck_scheduler_state, starstruck_timer_ticks))
            woken = 1;
        input = desktop_input_pending();
        programs = starstruck_x64_spawn_live_children(
            &starstruck_spawner_state) != 0U;
        if (!input && !programs && !woken) {
            report_first_idle();
            /* STI inhibits recognition until HLT, preventing a lost wakeup. */
            __asm__ __volatile__("sti; hlt" : : : "memory");
            continue;
        }
        __asm__ __volatile__("sti" : : : "memory");
        /* The desktop may still be ready from last time if a program ran first. */
        if (input && desktop_task_blocked() &&
            !starstruck_x64_scheduler_wake(
                &starstruck_scheduler_state, starstruck_desktop_task_id))
            kernel_panic("unable to wake cooperative desktop task");
        if (!starstruck_x64_scheduler_run(&starstruck_scheduler_state)) {
            if (input)
                kernel_panic("unable to run cooperative desktop task");
            /*
             * Programs remain but none is ready (all asleep or waiting): the
             * kernel is idle too, so startup ends here as well.
             */
            __asm__ __volatile__("cli" : : : "memory");
            report_first_idle();
            __asm__ __volatile__("sti; hlt" : : : "memory");
        }
    }
}

struct virtio_probe_function {
    const struct starstruck_pci_io *io;
    uint8_t bus;
    uint8_t device;
    uint8_t function;
};

#define VIRTIO_BLK_MAX_DEVICES 2U

struct virtio_probe_summary {
    const struct starstruck_pci_io *io;
    uint32_t pci_functions;
    uint32_t virtio_functions;
    uint32_t virtio_block_devices;
    uint32_t virtio_gpu_devices;
    uint32_t rejected_layouts;
    /* HD Audio controllers found (docs/architecture/audio.md). */
    uint32_t hda_controllers;
    /* The first usable one, started after the scan. */
    uint32_t hda_have_first;
    struct virtio_probe_function hda_function;
    uint64_t hda_register_base;
    /* USB xHCI controllers found (docs/architecture/usb.md). */
    uint32_t xhci_controllers;
    uint32_t xhci_have_first;
    struct virtio_probe_function xhci_function;
    uint64_t xhci_register_base;
    /* The first AHCI (SATA) controller, for the live disc's DVD drive. */
    uint32_t ahci_have_first;
    struct virtio_probe_function ahci_function;
    uint64_t ahci_register_base;
    /* The first virtio-blk functions found, for the read/write smoke tests. */
    struct virtio_probe_function block_functions[VIRTIO_BLK_MAX_DEVICES];
    struct starstruck_virtio_probe_result block_layouts[VIRTIO_BLK_MAX_DEVICES];
    /* The first virtio-gpu function found; the desktop is shown through it. */
    uint32_t gpu_have_first;
    struct virtio_probe_function gpu_function;
    struct starstruck_virtio_probe_result gpu_layout;
};

static int virtio_probe_read_config(void *context, uint8_t offset, uint32_t *value)
{
    const struct virtio_probe_function *function = context;

    if (function == 0)
        return 0;
    return starstruck_pci_read(
        function->io, function->bus, function->device, function->function, offset, value);
}

static void debug_write_hex_byte(uint8_t value)
{
    static const char digits[] = "0123456789ABCDEF";
    char text[3];

    text[0] = digits[(value >> 4U) & 0xFU];
    text[1] = digits[value & 0xFU];
    text[2] = '\0';
    debug_write(text);
}

static void debug_write_pci_location(const struct starstruck_pci_device *found)
{
    debug_write_hex_byte(found->bus);
    debug_write(":");
    debug_write_hex_byte(found->device);
    debug_write(".");
    debug_write_hex_byte(found->function);
}

/*
 * HD Audio discovery (docs/architecture/audio.md, step 2). Read-only: the
 * controller is named and its register window found; the first usable one is
 * started after the scan. A missing or unusable controller only means no
 * sound; boot carries on.
 */
static void probe_hda_controller(struct virtio_probe_summary *summary,
                                 struct virtio_probe_function *function,
                                 const struct starstruck_pci_device *found)
{
    struct starstruck_hda_probe_result result;
    uint32_t status = starstruck_rust_hda_pci_probe(
        found->class_code, found->subclass, found->vendor_id, found->device_id,
        virtio_probe_read_config, function, &result);

    if (status == STARSTRUCK_HDA_PROBE_NOT_HDA || status == STARSTRUCK_HDA_PROBE_BAD_ARGUMENT)
        return;
    result.name[STARSTRUCK_HDA_NAME_MAX - 1U] = '\0';
    if (status != STARSTRUCK_HDA_PROBE_OK) {
        debug_write("STARSTRUCKOS: HD Audio controller at ");
        debug_write_pci_location(found);
        debug_write(" has no usable register window (error ");
        debug_write_u64(result.error);
        debug_write("); sound stays off\r\n");
        return;
    }
    summary->hda_controllers += 1U;
    if (!summary->hda_have_first) {
        summary->hda_have_first = 1U;
        summary->hda_function = *function;
        summary->hda_register_base = result.register_base;
    }
    debug_write("STARSTRUCKOS: HD Audio controller discovered at ");
    debug_write_pci_location(found);
    debug_write(": ");
    debug_write(result.name);
    debug_write("; registers at ");
    debug_write_hex_u64(result.register_base);
    debug_write("\r\n");
}

/*
 * USB xHCI discovery (docs/architecture/usb.md, step 1). Read-only: the
 * controller is named and its register window found. A missing or unusable
 * controller only means no USB input; the PS/2 drivers carry on.
 */
static void probe_xhci_controller(struct virtio_probe_summary *summary,
                                  struct virtio_probe_function *function,
                                  const struct starstruck_pci_device *found)
{
    struct starstruck_xhci_probe_result result;
    uint32_t status = starstruck_rust_xhci_pci_probe(
        found->class_code, found->subclass, found->programming_interface,
        found->vendor_id, found->device_id, virtio_probe_read_config, function, &result);

    if (status == STARSTRUCK_XHCI_PROBE_NOT_XHCI || status == STARSTRUCK_XHCI_PROBE_BAD_ARGUMENT)
        return;
    result.name[STARSTRUCK_XHCI_NAME_MAX - 1U] = '\0';
    if (status != STARSTRUCK_XHCI_PROBE_OK) {
        debug_write("STARSTRUCKOS: USB xHCI controller at ");
        debug_write_pci_location(found);
        debug_write(" has no usable register window (error ");
        debug_write_u64(result.error);
        debug_write("); USB stays off\r\n");
        (void)starstruck_device_list_bind(&starstruck_device_list_state, found->bus,
            found->device, found->function, "XHCI", STARSTRUCK_DEVICE_ERROR);
        return;
    }
    summary->xhci_controllers += 1U;
    if (!summary->xhci_have_first) {
        summary->xhci_have_first = 1U;
        summary->xhci_function = *function;
        summary->xhci_register_base = result.register_base;
    }
    (void)starstruck_device_list_bind(&starstruck_device_list_state, found->bus,
        found->device, found->function, "XHCI", STARSTRUCK_DEVICE_READY);
    debug_write("STARSTRUCKOS: USB xHCI controller discovered at ");
    debug_write_pci_location(found);
    debug_write(": ");
    debug_write(result.name);
    debug_write("; registers at ");
    debug_write_hex_u64(result.register_base);
    debug_write("\r\n");
}

/*
 * AHCI (SATA) controllers: only remembered, by their BAR5 register
 * window. Nothing is written; the DVD driver starts after the scan, and
 * only in live mode.
 */
static void probe_ahci_controller(struct virtio_probe_summary *summary,
                                  struct virtio_probe_function *function,
                                  const struct starstruck_pci_device *found)
{
    uint32_t bar;

    if (summary->ahci_have_first || found->class_code != 0x01U || found->subclass != 0x06U ||
        found->programming_interface != 0x01U)
        return;
    if (!starstruck_pci_read(function->io, function->bus, function->device, function->function,
            0x24U, &bar) || (bar & 0x1U) != 0U || (bar & 0xFFFFF000U) == 0U)
        return;
    summary->ahci_have_first = 1U;
    summary->ahci_function = *function;
    summary->ahci_register_base = bar & 0xFFFFF000U;
}

static int visit_pci_function_for_virtio(void *context, const struct starstruck_pci_device *found)
{
    struct virtio_probe_summary *summary = context;
    struct virtio_probe_function function;
    struct starstruck_virtio_probe_result result;
    uint32_t status;

    summary->pci_functions += 1U;
    (void)starstruck_device_list_add_pci(&starstruck_device_list_state, found->bus, found->device,
        found->function, found->vendor_id, found->device_id, found->class_code, found->subclass,
        found->programming_interface);
    function.io = summary->io;
    function.bus = found->bus;
    function.device = found->device;
    function.function = found->function;
    probe_hda_controller(summary, &function, found);
    probe_xhci_controller(summary, &function, found);
    probe_ahci_controller(summary, &function, found);
    status = starstruck_rust_virtio_pci_probe(
        found->vendor_id, found->device_id, virtio_probe_read_config, &function, &result);
    if (status == STARSTRUCK_VIRTIO_PROBE_NOT_VIRTIO)
        return 1;

    summary->virtio_functions += 1U;
    if (status != STARSTRUCK_VIRTIO_PROBE_OK) {
        summary->rejected_layouts += 1U;
        debug_write("STARSTRUCKOS: virtio function rejected; layout error ");
        debug_write_u64(result.error);
        debug_write("\r\n");
        return 1;
    }
    if (result.kind == STARSTRUCK_VIRTIO_KIND_BLOCK && result.has_device_config != 0U) {
        if (summary->virtio_block_devices < VIRTIO_BLK_MAX_DEVICES) {
            summary->block_functions[summary->virtio_block_devices] = function;
            summary->block_layouts[summary->virtio_block_devices] = result;
        }
        summary->virtio_block_devices += 1U;
        (void)starstruck_device_list_bind(&starstruck_device_list_state, found->bus,
            found->device, found->function, "VIRTIO-BLK", STARSTRUCK_DEVICE_READY);
        debug_write("STARSTRUCKOS: virtio-blk modern device discovered at ");
        debug_write_hex_byte(found->bus);
        debug_write(":");
        debug_write_hex_byte(found->device);
        debug_write(".");
        debug_write_hex_byte(found->function);
        debug_write("; common config BAR ");
        debug_write_u64(result.common.bar);
        debug_write(" (read-only probe)\r\n");
    }
    if (result.kind == STARSTRUCK_VIRTIO_KIND_GPU && result.has_device_config != 0U) {
        /* Discovery writes nothing. After the scan the desktop moves onto the
         * first device; the GOP framebuffer stays as the fallback. */
        if (!summary->gpu_have_first) {
            summary->gpu_have_first = 1U;
            summary->gpu_function = function;
            summary->gpu_layout = result;
        }
        summary->virtio_gpu_devices += 1U;
        (void)starstruck_device_list_bind(&starstruck_device_list_state, found->bus,
            found->device, found->function, "VIRTIO-GPU", STARSTRUCK_DEVICE_READY);
        debug_write("STARSTRUCKOS: virtio-gpu modern device discovered at ");
        debug_write_hex_byte(found->bus);
        debug_write(":");
        debug_write_hex_byte(found->device);
        debug_write(".");
        debug_write_hex_byte(found->function);
        debug_write("; common config BAR ");
        debug_write_u64(result.common.bar);
        debug_write(" (read-only probe)\r\n");
    }
    return 1;
}

static const char *device_category_word(uint8_t category)
{
    static const char *const words[] = {
        "sound", "display", "input", "storage", "usb", "network", "bridge", "system", "other",
    };

    return category < sizeof(words) / sizeof(words[0]) ? words[category] : "other";
}

static const char *device_state_word(uint8_t state)
{
    static const char *const words[] = { "no driver", "ready", "running", "error" };

    return state < sizeof(words) / sizeof(words[0]) ? words[state] : "error";
}

/* Logs the device list, one line per device (docs/architecture/device-list.md). */
static void report_device_list(void)
{
    const struct starstruck_device_list *list = &starstruck_device_list_state;
    struct starstruck_device_entry entry;
    uint32_t i;

    for (i = 0U; starstruck_device_list_get(list, i, &entry); ++i) {
        debug_write("STARSTRUCKOS: device: ");
        debug_write(device_category_word(entry.category));
        debug_write(" | ");
        debug_write(entry.name);
        if (entry.bus_kind == STARSTRUCK_DEVICE_BUS_PCI) {
            debug_write(" | PCI ");
            debug_write_hex_byte(entry.bus);
            debug_write(":");
            debug_write_hex_byte(entry.device);
            debug_write(".");
            debug_write_hex_byte(entry.function);
        } else if (entry.bus_kind == STARSTRUCK_DEVICE_BUS_USB) {
            debug_write(" | USB port ");
            debug_write_u64(entry.bus);
        } else {
            debug_write(" | built in");
        }
        debug_write(" | driver ");
        debug_write(entry.driver[0] != '\0' ? entry.driver : "none");
        debug_write(" | ");
        debug_write(device_state_word(entry.state));
        debug_write("\r\n");
    }
    debug_write("STARSTRUCKOS: device list: ");
    debug_write_u64(list->count);
    debug_write(" devices; dropped ");
    debug_write_u64(list->dropped);
    debug_write("\r\n");
}

#define VIRTIO_BLK_MMIO_SLOT_SIZE 0x10000ULL
#define VIRTIO_BLK_MMIO_MAX_PAGES 16U
#define VIRTIO_BLK_DMA_WINDOW (STARSTRUCK_VMM_MMIO_WINDOW_BASE + 0x100000ULL)
#define PCI_COMMAND_OFFSET 0x04U
#define PCI_COMMAND_MEMORY_SPACE 0x0002U
#define PCI_COMMAND_BUS_MASTER 0x0004U
#define PCI_COMMAND_INTX_DISABLE 0x0400U

struct virtio_mmio_mapping {
    uint64_t physical_page;
    uint64_t virtual_base;
    uint32_t pages;
};

static void unmap_virtio_region(const struct virtio_mmio_mapping *mapping)
{
    uint32_t i;

    for (i = 0U; i < mapping->pages; ++i) {
        if (!starstruck_vmm_unmap_mmio_page(
                &starstruck_virtual_memory,
                mapping->physical_page + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE,
                mapping->virtual_base + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE))
            kernel_panic("unable to unmap virtio register window");
    }
}

/*
 * Maps one virtio register region uncached into its own slot of the MMIO
 * window. The BAR is decoded from its current value only: no BAR sizing.
 */
static int map_virtio_region(
    const struct virtio_probe_function *function,
    const struct starstruck_virtio_region *region,
    uint32_t slot,
    struct virtio_mmio_mapping *mapping,
    uint64_t *virtual_out)
{
    uint32_t low;
    uint32_t high = 0U;
    uint64_t physical;
    uint64_t end;
    uint64_t pages;
    uint32_t i;

    mapping->pages = 0U;
    if (region->bar > 5U || region->length == 0U)
        return 0;
    if (!starstruck_pci_read(function->io, function->bus, function->device, function->function,
            (uint8_t)(0x10U + region->bar * 4U), &low))
        return 0;
    if ((low & 0x7U) == 0x4U) {
        /* A 64-bit memory BAR needs the next register; BAR 5 has none. */
        if (region->bar == 5U ||
            !starstruck_pci_read(function->io, function->bus, function->device,
                function->function, (uint8_t)(0x14U + region->bar * 4U), &high))
            return 0;
    }
    if (!starstruck_rust_virtio_region_physical(
            low, high, region->offset, region->length, &physical))
        return 0;
    mapping->physical_page = physical & ~(STARSTRUCK_VMM_PAGE_SIZE - 1U);
    end = physical + region->length;
    pages = (end - mapping->physical_page + STARSTRUCK_VMM_PAGE_SIZE - 1U) /
        STARSTRUCK_VMM_PAGE_SIZE;
    if (pages == 0U || pages > VIRTIO_BLK_MMIO_MAX_PAGES)
        return 0;
    mapping->virtual_base = STARSTRUCK_VMM_MMIO_WINDOW_BASE +
        (uint64_t)slot * VIRTIO_BLK_MMIO_SLOT_SIZE;
    for (i = 0U; i < (uint32_t)pages; ++i) {
        if (!starstruck_vmm_map_mmio_page(
                &starstruck_virtual_memory,
                &starstruck_physical_memory,
                mapping->physical_page + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE,
                mapping->virtual_base + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE)) {
            unmap_virtio_region(mapping);
            return 0;
        }
        mapping->pages = i + 1U;
    }
    *virtual_out = mapping->virtual_base + (physical - mapping->physical_page);
    return 1;
}

static const char virtio_blk_scratch_signature[] = "STARSTRUCK VIRTIO-BLK SCRATCH DISK";
static const char virtio_blk_writable_signature[] =
    "STARSTRUCK VIRTIO-BLK WRITABLE SCRATCH DISK";

/*
 * The raw scratch write check writes here and to the next two sectors:
 * past the GPT (sectors 1-33) and before the first partition (sector 2048)
 * of the writable scratch disk. Sector 0 keeps the signature.
 */
#define VIRTIO_BLK_SCRATCH_TEST_SECTOR 40U

/* A file that `make test-uefi` puts on one volume of the read-only scratch disk. */
struct virtio_blk_file_target {
    uint32_t kind;      /* STARSTRUCK_FS_KIND_* */
    const char *label;  /* for failure messages */
    const char *path;
    const char *marker; /* expected start of the file */
};

/*
 * FAT12 in the second partition, ext2 in the third, exFAT in the fourth,
 * NTFS in the fifth, ext4 in the sixth. The exFAT file is stored as /Starstruck/Hello.txt and
 * the NTFS file as /Starstruck.txt, so their lookups also check that names
 * match regardless of case.
 */
static const struct virtio_blk_file_target virtio_blk_file_targets[] = {
    { STARSTRUCK_FS_KIND_FAT, "FAT read", "/STARSTRUCK/HELLO.TXT", "STARSTRUCK FAT FILE MARKER" },
    { STARSTRUCK_FS_KIND_EXT2, "ext2 read", "/starstruck/hello.txt", "STARSTRUCK EXT2 FILE MARKER" },
    { STARSTRUCK_FS_KIND_EXFAT, "exFAT read", "/starstruck/hello.txt", "STARSTRUCK EXFAT FILE MARKER" },
    { STARSTRUCK_FS_KIND_NTFS, "NTFS read", "/starstruck.txt", "STARSTRUCK NTFS FILE MARKER" },
    { STARSTRUCK_FS_KIND_EXT4, "ext4 read", "/starstruck/hello.txt", "STARSTRUCK EXT4 FILE MARKER" },
};

/*
 * The file the kernel keeps on the FAT16 volume of the writable scratch disk:
 * the marker line, then "boot count: N" and a newline. Each boot reads the
 * count the previous boot wrote and writes it back one higher.
 */
static const struct virtio_blk_file_target virtio_blk_boot_file = {
    STARSTRUCK_FS_KIND_FAT, "FAT write", "/STARSTRUCK/BOOT.TXT",
    "STARSTRUCK BOOT WRITE MARKER\nboot count: "
};

/* Highest boot count the kernel writes; a larger stored count is refused. */
#define VIRTIO_BLK_BOOT_COUNT_MAX 9999U

struct virtio_blk_file_job {
    const struct virtio_blk_file_target *target;
    struct starstruck_virtio_blk_file_read result;
    struct starstruck_virtio_blk_file_write written;
    const uint8_t *data; /* file write and user data write only */
    size_t data_length;
    uint8_t *buffer; /* user data read only */
    size_t capacity;
    struct starstruck_virtio_blk_user_data user_data;
    struct starstruck_virtio_blk_user_data_recovery recovery;
    /* User data read and write: STARSTRUCK_USER_DATA_STORE_FILE or _WRAITH. */
    uint32_t store;
};

static size_t virtio_blk_string_length(const char *text)
{
    size_t length = 0U;

    while (text[length] != '\0')
        ++length;
    return length;
}

enum virtio_blk_operation {
    VIRTIO_BLK_READ_SECTOR0,
    VIRTIO_BLK_SCRATCH_WRITE_CHECK,
    VIRTIO_BLK_PARTITION_SCAN,
    VIRTIO_BLK_FILE_READ,
    VIRTIO_BLK_FILE_WRITE,
    VIRTIO_BLK_USER_DATA_READ,
    VIRTIO_BLK_USER_DATA_WRITE,
    VIRTIO_BLK_USER_DATA_RECOVER,
};

/*
 * Runs one virtio-blk operation in a self-contained session: map the
 * register windows, allocate two DMA pages, enable bus mastering (legacy
 * interrupts masked), let Rust initialize the device, do the request(s) and
 * reset it, then restore the PCI command register and release everything.
 * Returns 0 without touching the device if a register window is unusable.
 */
static int run_virtio_blk_operation(
    const struct virtio_probe_function *function,
    const struct starstruck_virtio_probe_result *layout,
    enum virtio_blk_operation operation,
    uint8_t *sector,
    struct starstruck_virtio_blk_partition_scan *scan,
    struct virtio_blk_file_job *file_job,
    uint64_t *capacity,
    uint32_t *detail,
    uint32_t *status)
{
    struct virtio_mmio_mapping common_map;
    struct virtio_mmio_mapping notify_map;
    struct virtio_mmio_mapping device_map;
    struct starstruck_virtio_blk_mmio mmio;
    struct starstruck_virtio_dma_page queue_page;
    struct starstruck_virtio_dma_page request_page;
    uint32_t command_status;
    uint32_t original_command;

    if (!map_virtio_region(function, &layout->common, 0U, &common_map, &mmio.common)) {
        debug_write("STARSTRUCKOS: virtio-blk skipped; common window unusable\r\n");
        return 0;
    }
    if (!map_virtio_region(function, &layout->notify, 1U, &notify_map, &mmio.notify)) {
        unmap_virtio_region(&common_map);
        debug_write("STARSTRUCKOS: virtio-blk skipped; notify window unusable\r\n");
        return 0;
    }
    if (!map_virtio_region(function, &layout->device, 2U, &device_map, &mmio.device)) {
        unmap_virtio_region(&notify_map);
        unmap_virtio_region(&common_map);
        debug_write("STARSTRUCKOS: virtio-blk skipped; device window unusable\r\n");
        return 0;
    }
    mmio.common_length = layout->common.length;
    mmio.notify_length = layout->notify.length;
    mmio.device_length = layout->device.length;
    mmio.notify_offset_multiplier = layout->notify_offset_multiplier;

    queue_page.virt = VIRTIO_BLK_DMA_WINDOW;
    request_page.virt = VIRTIO_BLK_DMA_WINDOW + STARSTRUCK_VMM_PAGE_SIZE;
    if (!starstruck_vmm_alloc_zeroed_page_at(&starstruck_virtual_memory,
            &starstruck_physical_memory, queue_page.virt, &queue_page.phys) ||
        !starstruck_vmm_alloc_zeroed_page_at(&starstruck_virtual_memory,
            &starstruck_physical_memory, request_page.virt, &request_page.phys))
        kernel_panic("unable to allocate virtio-blk DMA pages");

    if (!starstruck_pci_read(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET, &command_status))
        kernel_panic("unable to read virtio-blk PCI command register");
    original_command = command_status & 0xFFFFU;
    /* The upper half is the status register (write-1-to-clear): write zeros. */
    if (!starstruck_pci_write(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET,
            original_command | PCI_COMMAND_MEMORY_SPACE | PCI_COMMAND_BUS_MASTER |
                PCI_COMMAND_INTX_DISABLE))
        kernel_panic("unable to enable virtio-blk bus mastering");

    if (operation == VIRTIO_BLK_SCRATCH_WRITE_CHECK)
        *status = starstruck_rust_virtio_blk_scratch_write_check(&mmio, &queue_page,
            &request_page, VIRTIO_BLK_SCRATCH_TEST_SECTOR, capacity, detail);
    else if (operation == VIRTIO_BLK_PARTITION_SCAN)
        *status = starstruck_rust_virtio_blk_partition_scan(
            &mmio, &queue_page, &request_page, scan, capacity, detail);
    else if (operation == VIRTIO_BLK_FILE_READ)
        *status = starstruck_rust_virtio_blk_file_read(&mmio, &queue_page, &request_page,
            file_job->target->kind, (const uint8_t *)file_job->target->path,
            virtio_blk_string_length(file_job->target->path), &file_job->result, capacity,
            detail);
    else if (operation == VIRTIO_BLK_FILE_WRITE)
        *status = starstruck_rust_virtio_blk_file_write(&mmio, &queue_page, &request_page,
            (const uint8_t *)file_job->target->path,
            virtio_blk_string_length(file_job->target->path),
            file_job->data, file_job->data_length, &file_job->written, capacity, detail);
    else if (operation == VIRTIO_BLK_USER_DATA_READ)
        *status = starstruck_rust_virtio_blk_user_data_read(&mmio, &queue_page, &request_page,
            file_job->store, file_job->buffer, file_job->capacity, &file_job->user_data, capacity, detail);
    else if (operation == VIRTIO_BLK_USER_DATA_WRITE)
        *status = starstruck_rust_virtio_blk_user_data_write(&mmio, &queue_page, &request_page,
            file_job->store, file_job->data, file_job->data_length, &file_job->user_data, capacity, detail);
    else if (operation == VIRTIO_BLK_USER_DATA_RECOVER)
        *status = starstruck_rust_virtio_blk_user_data_recover(&mmio, &queue_page, &request_page,
            file_job->buffer, file_job->capacity, &file_job->recovery, capacity, detail);
    else
        *status = starstruck_rust_virtio_blk_read_sector(
            &mmio, &queue_page, &request_page, 0U, sector, capacity, detail);

    /* Bus mastering off again, whatever happened: the device can no longer DMA. */
    if (!starstruck_pci_write(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET, original_command))
        kernel_panic("unable to restore virtio-blk PCI command register");

    if (*status == STARSTRUCK_VIRTIO_BLK_READ_RESET_FAILED) {
        /* The device ignored reset; keep its DMA pages out of circulation. */
        debug_write("STARSTRUCKOS: virtio-blk reset failed; DMA pages withheld\r\n");
    } else if (!starstruck_vmm_free_page_at(&starstruck_virtual_memory,
                   &starstruck_physical_memory, request_page.phys, request_page.virt) ||
               !starstruck_vmm_free_page_at(&starstruck_virtual_memory,
                   &starstruck_physical_memory, queue_page.phys, queue_page.virt)) {
        kernel_panic("unable to release virtio-blk DMA pages");
    }
    unmap_virtio_region(&device_map);
    unmap_virtio_region(&notify_map);
    unmap_virtio_region(&common_map);
    return 1;
}

static int sector_starts_with(const uint8_t *sector, const char *signature, size_t length)
{
    size_t i;

    for (i = 0U; i < length; ++i) {
        if (sector[i] != (uint8_t)signature[i])
            return 0;
    }
    return 1;
}

static void report_virtio_blk_failure(const char *what, uint32_t status, uint32_t detail)
{
    debug_write("STARSTRUCKOS: virtio-blk ");
    debug_write(what);
    debug_write(" failed; status ");
    debug_write_u64(status);
    debug_write("; detail ");
    debug_write_u64(detail);
    debug_write("\r\n");
}

/* Written by `make test-uefi` to block 0 of the read-only disk's first partition. */
static const char virtio_blk_partition_marker[] = "STARSTRUCK SCRATCH PARTITION ONE";

/*
 * Reads the partition table of the read-only scratch disk through the Rust
 * block layer, plus block 0 of its first partition. Reads only.
 */
static void scan_virtio_blk_partitions(
    const struct virtio_probe_function *function,
    const struct starstruck_virtio_probe_result *layout)
{
    struct starstruck_virtio_blk_partition_scan scan;
    uint64_t capacity = 0U;
    uint32_t detail = 0U;
    uint32_t status = 0U;
    size_t i;

    scan.kind = 0U;
    scan.count = 0U;
    scan.first_lba = 0U;
    scan.block_count = 0U;
    for (i = 0U; i < STARSTRUCK_PARTITION_PREFIX_LEN; ++i)
        scan.first_block_prefix[i] = 0U;
    scan.gpt_backup = STARSTRUCK_GPT_BACKUP_NOT_CHECKED;
    scan.gpt_backup_detail = 0U;
    if (!run_virtio_blk_operation(function, layout, VIRTIO_BLK_PARTITION_SCAN, 0, &scan, 0,
            &capacity, &detail, &status))
        return;
    if (status != STARSTRUCK_VIRTIO_BLK_READ_OK) {
        report_virtio_blk_failure("partition scan", status, detail);
        return;
    }
    debug_write("STARSTRUCKOS: virtio-blk partition table: ");
    debug_write(scan.kind == STARSTRUCK_PARTITION_KIND_GPT ? "GPT" : "MBR");
    debug_write("; partitions: ");
    debug_write_u64(scan.count);
    if (scan.count != 0U) {
        debug_write("; first: LBA ");
        debug_write_u64(scan.first_lba);
        debug_write(", sectors ");
        debug_write_u64(scan.block_count);
        debug_write(sector_starts_with(scan.first_block_prefix, virtio_blk_partition_marker,
                        sizeof(virtio_blk_partition_marker) - 1U)
                ? "; partition marker verified"
                : "; partition marker missing");
    }
    if (scan.gpt_backup == STARSTRUCK_GPT_BACKUP_VERIFIED) {
        debug_write("; backup GPT verified");
    } else if (scan.gpt_backup == STARSTRUCK_GPT_BACKUP_PROBLEM) {
        debug_write("; backup GPT problem ");
        debug_write_u64(scan.gpt_backup_detail);
    }
    debug_write("; device reset\r\n");
}

/*
 * Finds one volume on the read-only scratch disk through the Rust block,
 * partition and filesystem layers and reads the start of a known file.
 * Reads only.
 */
static void read_virtio_blk_file(
    const struct virtio_probe_function *function,
    const struct starstruck_virtio_probe_result *layout,
    const struct virtio_blk_file_target *target)
{
    struct virtio_blk_file_job job;
    uint64_t capacity = 0U;
    uint32_t detail = 0U;
    uint32_t status = 0U;
    size_t marker_length = virtio_blk_string_length(target->marker);
    size_t i;

    job.target = target;
    job.result.partition_index = 0U;
    job.result.format = 0U;
    job.result.file_size = 0U;
    job.result.bytes_read = 0U;
    job.result.reserved = 0U;
    for (i = 0U; i < STARSTRUCK_FILE_READ_PREFIX_LEN; ++i)
        job.result.data[i] = 0U;
    if (!run_virtio_blk_operation(function, layout, VIRTIO_BLK_FILE_READ, 0, 0, &job,
            &capacity, &detail, &status))
        return;
    if (status != STARSTRUCK_VIRTIO_BLK_READ_OK) {
        report_virtio_blk_failure(target->label, status, detail);
        return;
    }
    if (job.result.format == STARSTRUCK_FORMAT_EXT2) {
        debug_write("STARSTRUCKOS: virtio-blk ext2");
    } else if (job.result.format == STARSTRUCK_FORMAT_EXFAT) {
        debug_write("STARSTRUCKOS: virtio-blk exFAT");
    } else if (job.result.format == STARSTRUCK_FORMAT_NTFS) {
        debug_write("STARSTRUCKOS: virtio-blk NTFS");
    } else if (job.result.format == STARSTRUCK_FORMAT_EXT4) {
        debug_write("STARSTRUCKOS: virtio-blk ext4");
    } else {
        debug_write("STARSTRUCKOS: virtio-blk FAT");
        debug_write_u64(job.result.format);
    }
    debug_write(" volume on partition ");
    debug_write_u64((uint64_t)job.result.partition_index + 1U);
    debug_write("; read ");
    debug_write(target->path);
    debug_write(": ");
    debug_write_u64(job.result.file_size);
    debug_write(" bytes");
    debug_write(job.result.bytes_read >= marker_length &&
                    sector_starts_with(job.result.data, target->marker, marker_length)
            ? "; file marker verified"
            : "; file marker missing");
    debug_write("; device reset\r\n");
}

/*
 * Parses the boot count from the start of the boot file: the marker prefix,
 * one to four decimal digits, then a newline. Returns 1 and the count on
 * success, 0 for anything else.
 */
static int parse_virtio_blk_boot_count(const uint8_t *data, uint32_t length, uint32_t *count)
{
    size_t prefix = virtio_blk_string_length(virtio_blk_boot_file.marker);
    uint32_t value = 0U;
    size_t i;

    if (length <= prefix || !sector_starts_with(data, virtio_blk_boot_file.marker, prefix))
        return 0;
    for (i = prefix; i < length && i < prefix + 4U; ++i) {
        if (data[i] < '0' || data[i] > '9')
            break;
        value = value * 10U + (uint32_t)(data[i] - '0');
    }
    if (i == prefix || i >= length || data[i] != '\n' || i + 1U != length)
        return 0;
    *count = value;
    return 1;
}

/*
 * Reads the boot count an earlier boot left in the boot file. Returns 1 with
 * the count (0 when there is no file or no partition table yet), or 0 if the
 * file could not be read or does not hold a valid count; then nothing should
 * be written. Reads only.
 */
static int read_virtio_blk_boot_count(
    const struct virtio_probe_function *function,
    const struct starstruck_virtio_probe_result *layout,
    uint32_t *count)
{
    struct virtio_blk_file_job job;
    uint64_t capacity = 0U;
    uint32_t detail = 0U;
    uint32_t status = 0U;
    size_t i;

    job.target = &virtio_blk_boot_file;
    job.result.partition_index = 0U;
    job.result.format = 0U;
    job.result.file_size = 0U;
    job.result.bytes_read = 0U;
    job.result.reserved = 0U;
    for (i = 0U; i < STARSTRUCK_FILE_READ_PREFIX_LEN; ++i)
        job.result.data[i] = 0U;
    job.data = 0;
    job.data_length = 0U;
    *count = 0U;
    if (!run_virtio_blk_operation(function, layout, VIRTIO_BLK_FILE_READ, 0, 0, &job,
            &capacity, &detail, &status))
        return 0;
    if (status == STARSTRUCK_VIRTIO_BLK_FS_NOT_FOUND ||
        status == STARSTRUCK_VIRTIO_BLK_PARTITION_INVALID) {
        debug_write("STARSTRUCKOS: virtio-blk no boot file from an earlier boot\r\n");
        return 1;
    }
    if (status != STARSTRUCK_VIRTIO_BLK_READ_OK) {
        report_virtio_blk_failure("boot file read", status, detail);
        return 0;
    }
    if (job.result.file_size != job.result.bytes_read ||
        !parse_virtio_blk_boot_count(job.result.data, job.result.bytes_read, count) ||
        *count >= VIRTIO_BLK_BOOT_COUNT_MAX) {
        debug_write("STARSTRUCKOS: virtio-blk boot file from an earlier boot is not valid; "
                    "left unchanged\r\n");
        return 0;
    }
    debug_write("STARSTRUCKOS: virtio-blk read ");
    debug_write(virtio_blk_boot_file.path);
    debug_write(" from an earlier boot; boot count ");
    debug_write_u64(*count);
    debug_write("; device reset\r\n");
    return 1;
}

/*
 * Reads the boot count an earlier boot left on the FAT16 volume of the
 * writable scratch disk, then creates or replaces the boot file with the
 * count one higher, through the Rust block, partition and FAT layers, which
 * read it back through a fresh mount. Rust re-checks the writable signature.
 */
static void write_virtio_blk_boot_file(
    const struct virtio_probe_function *function,
    const struct starstruck_virtio_probe_result *layout)
{
    struct virtio_blk_file_job job;
    uint8_t data[64];
    uint8_t digits[4];
    size_t length;
    size_t digit_count = 0U;
    uint64_t capacity = 0U;
    uint32_t detail = 0U;
    uint32_t status = 0U;
    uint32_t count;
    uint32_t new_count;
    size_t i;

    if (!read_virtio_blk_boot_count(function, layout, &count))
        return;
    new_count = count + 1U;
    count = new_count;
    length = virtio_blk_string_length(virtio_blk_boot_file.marker);
    for (i = 0U; i < length; ++i)
        data[i] = (uint8_t)virtio_blk_boot_file.marker[i];
    do {
        digits[digit_count++] = (uint8_t)('0' + count % 10U);
        count /= 10U;
    } while (count != 0U && digit_count < sizeof(digits));
    while (digit_count != 0U)
        data[length++] = digits[--digit_count];
    data[length++] = '\n';

    job.target = &virtio_blk_boot_file;
    job.data = data;
    job.data_length = length;
    job.written.partition_index = 0U;
    job.written.format = 0U;
    job.written.action = 0U;
    job.written.bytes_written = 0U;
    if (!run_virtio_blk_operation(function, layout, VIRTIO_BLK_FILE_WRITE, 0, 0, &job,
            &capacity, &detail, &status))
        return;
    if (status == STARSTRUCK_VIRTIO_BLK_LIVE_MODE) {
        debug_write("STARSTRUCKOS: virtio-blk boot file write refused in live mode; "
                    "nothing written\r\n");
        return;
    }
    if (status != STARSTRUCK_VIRTIO_BLK_READ_OK) {
        report_virtio_blk_failure(job.target->label, status, detail);
        return;
    }
    debug_write("STARSTRUCKOS: virtio-blk FAT");
    debug_write_u64(job.written.format);
    debug_write(" volume on partition ");
    debug_write_u64((uint64_t)job.written.partition_index + 1U);
    debug_write(job.written.action == STARSTRUCK_FILE_WRITE_CREATED ? "; created " : "; replaced ");
    debug_write(job.target->path);
    debug_write(" with boot count ");
    debug_write_u64(new_count);
    debug_write(": ");
    debug_write_u64(job.written.bytes_written);
    debug_write(" bytes written, flushed and read back; device reset\r\n");
}

/* The first user data disk found in the PCI scan, kept for later saves. */
static uint8_t starstruck_user_data_have_disk;
/* Test images only (make test-uefi): what the disk's sector 0 asks for. */
enum { USER_DATA_TEST_NONE = 0, USER_DATA_TEST_SAVE, USER_DATA_TEST_REPORT };
static uint8_t starstruck_user_data_test;
static struct starstruck_pci_io starstruck_user_data_io;
static struct virtio_probe_function starstruck_user_data_function;
static struct starstruck_virtio_probe_result starstruck_user_data_layout;
/* What is on disk now, so a pass with no changes writes nothing. */
static uint32_t starstruck_user_data_saved_generation;
static struct starstruck_user_settings starstruck_user_data_saved_settings;

/*
 * Room for the largest state the desktop can have: 63 items, each with a
 * 31-byte name and 256 bytes of contents, plus each item's file facts
 * (9 bytes), the settings, both setup records, the longest account names
 * and the headers.
 */
#define USER_DATA_BUFFER_SIZE 20480U
_Static_assert(STARSTRUCK_USER_DATA_HEADER_SIZE + 6U +
                   (STARSTRUCK_VFS_MAX_NODES - 1U) *
                       (6U + (STARSTRUCK_VFS_NAME_CAPACITY - 1U) +
                        STARSTRUCK_VFS_CONTENT_CAPACITY + 9U) +
                   4U + 6U +
                   6U + STARSTRUCK_USER_DATA_PRIVACY_MAX +
                   4U + 1U + STARSTRUCK_USER_DATA_SETUP_SLOTS *
                                 STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE +
                   4U + 2U + STARSTRUCK_USER_DATA_USER_NAME_MAX +
                   STARSTRUCK_USER_DATA_DISPLAY_NAME_MAX <=
               USER_DATA_BUFFER_SIZE,
               "user data buffer holds the largest saved state");
_Static_assert(USER_DATA_BUFFER_SIZE <= STARSTRUCK_USER_DATA_MAX, "user data buffer limit");
_Static_assert(STARSTRUCK_SETTINGS_PRIVACY_COUNT <= STARSTRUCK_USER_DATA_PRIVACY_MAX,
               "every privacy switch is saved");
static uint8_t starstruck_user_data_buffer[USER_DATA_BUFFER_SIZE];

static const char user_data_test_save_tag[] = "\nTEST SAVE";
static const char user_data_test_report_tag[] = "\nTEST REPORT";

static void user_data_remember_disk(
    const struct virtio_probe_function *function,
    const struct starstruck_virtio_probe_result *layout,
    const uint8_t *sector)
{
    size_t prefix = sizeof(STARSTRUCK_USER_DATA_SIGNATURE) - 1U;

    if (starstruck_user_data_have_disk != 0U) {
        debug_write("STARSTRUCKOS: second user data disk left untouched\r\n");
        return;
    }
    /* The scan's I/O description lives on its stack: keep a copy. */
    starstruck_user_data_io = *function->io;
    starstruck_user_data_function = *function;
    starstruck_user_data_function.io = &starstruck_user_data_io;
    starstruck_user_data_layout = *layout;
    starstruck_user_data_have_disk = 1U;
    if (sector_starts_with(sector + prefix, user_data_test_save_tag,
            sizeof(user_data_test_save_tag) - 1U))
        starstruck_user_data_test = USER_DATA_TEST_SAVE;
    else if (sector_starts_with(sector + prefix, user_data_test_report_tag,
                 sizeof(user_data_test_report_tag) - 1U))
        starstruck_user_data_test = USER_DATA_TEST_REPORT;
}

/* The setup-state record and account name (user_data_store.h), as loaded
 * or last saved through those calls. Only those fields are used here. */
static struct starstruck_user_settings starstruck_user_data_identity;

static void user_data_bytes_zero(void *at, size_t length)
{
    volatile uint8_t *bytes = (volatile uint8_t *)at;
    size_t i;

    for (i = 0U; i < length; ++i)
        bytes[i] = 0U;
}

static void user_data_identity_copy(struct starstruck_user_settings *to,
                                    const struct starstruck_user_settings *from)
{
    uint32_t slot, i;

    to->setup_slots = from->setup_slots;
    for (slot = 0U; slot < STARSTRUCK_USER_DATA_SETUP_SLOTS; ++slot) {
        for (i = 0U; i < STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE; ++i)
            to->setup_record[slot][i] = from->setup_record[slot][i];
    }
    to->user_name_length = from->user_name_length;
    to->display_name_length = from->display_name_length;
    for (i = 0U; i < STARSTRUCK_USER_DATA_USER_NAME_MAX; ++i)
        to->user_name[i] = i < from->user_name_length ? from->user_name[i] : '\0';
    for (i = 0U; i < STARSTRUCK_USER_DATA_DISPLAY_NAME_MAX; ++i)
        to->display_name[i] = i < from->display_name_length ? from->display_name[i] : '\0';
}

static void user_data_settings_from_app(struct starstruck_user_settings *out)
{
    uint32_t i;

    user_data_bytes_zero(out, sizeof(*out));
    out->privacy_count = STARSTRUCK_SETTINGS_PRIVACY_COUNT;
    for (i = 0U; i < STARSTRUCK_USER_DATA_PRIVACY_MAX; ++i)
        out->privacy[i] = i < STARSTRUCK_SETTINGS_PRIVACY_COUNT
            ? (starstruck_settings_app.privacy[i] != 0U ? 1U : 0U)
            : 0U;
    out->diagnostic_history_days = starstruck_settings_app.diagnostic_history_days;
    user_data_identity_copy(out, &starstruck_user_data_identity);
}

static void user_data_settings_to_app(const struct starstruck_user_settings *in)
{
    uint32_t i;

    for (i = 0U; i < STARSTRUCK_SETTINGS_PRIVACY_COUNT; ++i)
        starstruck_settings_app.privacy[i] = in->privacy[i];
    starstruck_settings_app.diagnostic_history_days = in->diagnostic_history_days;
    user_data_identity_copy(&starstruck_user_data_identity, in);
}

/* Both come from user_data_settings_from_app or a copy of one, so every
 * byte is set (the struct is all bytes, with no padding). */
static int user_data_settings_same(const struct starstruck_user_settings *a,
                                   const struct starstruck_user_settings *b)
{
    const uint8_t *x = (const uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    size_t i;

    for (i = 0U; i < sizeof(*a); ++i) {
        if (x[i] != y[i])
            return 0;
    }
    return 1;
}

static void user_data_set_state(uint8_t state)
{
    starstruck_user_data_state = state;
    starstruck_notepad_set_keeps_after_restart(state == STARSTRUCK_USER_DATA_ON);
    starstruck_notepad_set_live_mode(state == STARSTRUCK_USER_DATA_LIVE);
}

static void user_data_write_volume(const struct starstruck_virtio_blk_user_data *found)
{
    debug_write(" partition ");
    debug_write_u64((uint64_t)found->partition_index + 1U);
    debug_write(" (FAT");
    debug_write_u64(found->fat_bits);
    debug_write(")");
}

/* Test images only: list what was loaded, contents included. */
/*
 * WRAITH's store token for this boot. The store hands it out once
 * (starstruck_wraith_store_claim), so the service and the user data test
 * runs share it through here. Returns 1 with `*token` set, or 0.
 */
static int wraith_service_token(uint64_t *token)
{
    static uint64_t held;
    static uint8_t tried;

    if (tried == 0U) {
        tried = 1U;
        if (starstruck_wraith_store_claim(&held) != STARSTRUCK_WRAITH_STORE_OK)
            held = 0U;
    }
    *token = held;
    return held != 0U;
}

static void user_data_test_report(void)
{
    uint16_t i;

    for (i = 1U; i < starstruck_vfs_state.count; ++i) {
        const struct starstruck_vfs_node *node = &starstruck_vfs_state.nodes[i];
        uint16_t chain[STARSTRUCK_VFS_MAX_NODES];
        uint32_t depth = 0U;
        uint16_t at = i;
        char text[STARSTRUCK_VFS_CONTENT_CAPACITY + 1U];
        uint32_t j;

        if (node->used == 0U)
            continue;
        while (at != 0U && depth < STARSTRUCK_VFS_MAX_NODES) {
            chain[depth++] = at;
            at = starstruck_vfs_state.nodes[at].parent;
        }
        debug_write("STARSTRUCKOS: user data item: ");
        while (depth != 0U) {
            debug_write("/");
            debug_write(starstruck_vfs_state.nodes[chain[--depth]].name);
        }
        if (node->type == STARSTRUCK_VFS_DIRECTORY) {
            debug_write(" folder\r\n");
            continue;
        }
        for (j = 0U; j < node->size && j < STARSTRUCK_VFS_CONTENT_CAPACITY; ++j)
            text[j] = node->content[j] >= 0x20 && node->content[j] < 0x7F
                ? node->content[j] : '?';
        text[j] = '\0';
        debug_write(" file: ");
        debug_write(text);
        debug_write(" (changes ");
        debug_write_u64(node->changes);
        if ((node->flags & STARSTRUCK_VFS_FLAG_FROM_OUTSIDE) != 0U)
            debug_write(", from outside");
        debug_write(")\r\n");
    }
    debug_write("STARSTRUCKOS: user data settings: privacy");
    for (i = 0U; i < STARSTRUCK_SETTINGS_PRIVACY_COUNT; ++i) {
        debug_write(" ");
        debug_write_u64(starstruck_settings_app.privacy[i]);
    }
    debug_write("; history days ");
    debug_write_u64(starstruck_settings_app.diagnostic_history_days);
    debug_write("\r\n");
    {
        static const char hex[] = "0123456789abcdef";
        uint8_t record[STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE];
        char user[STARSTRUCK_USER_DATA_USER_NAME_MAX + 1U];
        char display[STARSTRUCK_USER_DATA_DISPLAY_NAME_MAX + 1U];
        char line[2U * STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE + 1U];
        uint32_t slot;

        for (slot = 0U; slot < STARSTRUCK_USER_DATA_SETUP_SLOTS; ++slot) {
            uint32_t j;

            if (starstruck_user_data_setup_load(slot, record) != STARSTRUCK_USER_DATA_STORE_OK)
                continue;
            for (j = 0U; j < STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE; ++j) {
                line[2U * j] = hex[record[j] >> 4];
                line[2U * j + 1U] = hex[record[j] & 15U];
            }
            line[2U * STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE] = '\0';
            debug_write(slot == STARSTRUCK_USER_DATA_SETUP_SLOT_A
                ? "STARSTRUCKOS: user data setup record: slot A "
                : "STARSTRUCKOS: user data setup record: slot B ");
            debug_write(line);
            debug_write("\r\n");
        }
        if (starstruck_user_data_account_load(user, sizeof(user), display, sizeof(display)) ==
            STARSTRUCK_USER_DATA_STORE_OK) {
            debug_write("STARSTRUCKOS: user data account: user ");
            debug_write(user);
            debug_write("; display ");
            debug_write(display);
            debug_write("\r\n");
        }
    }
    /* WRAITH's protected store: the list the save run kept there. */
    {
        static const char hex[] = "0123456789abcdef";
        uint8_t list[16];
        char line[2U * sizeof(list) + 1U];
        uint64_t token = 0U;
        size_t length = 0U, j;

        if (wraith_service_token(&token) &&
            starstruck_wraith_list_load(token, STARSTRUCK_WRAITH_LIST_STATE, list, sizeof(list),
                &length) == STARSTRUCK_WRAITH_STORE_OK) {
            for (j = 0U; j < length; ++j) {
                line[2U * j] = hex[list[j] >> 4];
                line[2U * j + 1U] = hex[list[j] & 15U];
            }
            line[2U * length] = '\0';
            debug_write("STARSTRUCKOS: WRAITH store list 1: ");
            debug_write(line);
            debug_write("\r\n");
        }
        if (token != 0U) {
            struct starstruck_wraith_quarantine_entry entries[4];
            size_t count = 0U, n;

            if (starstruck_wraith_quarantine_list(token, entries, 4U, &count) ==
                STARSTRUCK_WRAITH_STORE_OK) {
                for (n = 0U; n < count && n < 4U; ++n) {
                    debug_write("STARSTRUCKOS: WRAITH quarantine item ");
                    debug_write_u64(entries[n].item);
                    debug_write(": ");
                    debug_write(entries[n].path);
                    debug_write("; ");
                    debug_write_u64(entries[n].size);
                    debug_write(entries[n].from_outside != 0U ? " bytes; from outside\r\n"
                                                              : " bytes\r\n");
                }
            }
        }
    }
}

/*
 * Desktop start, after user_data_load: show the account name saved on the
 * user data disk in the start menu, lock screen and Settings > Accounts.
 * Read only: writing it is first-boot setup's job. Nothing saved, no disk
 * or a bad answer leaves no name, and those places show "User". The copies
 * here are wiped, and the name is never logged.
 */
static void desktop_account_name_load(void)
{
    char user[STARSTRUCK_USER_DATA_USER_NAME_MAX + 1U];
    char display[STARSTRUCK_USER_DATA_DISPLAY_NAME_MAX + 1U];

    user[0] = '\0';
    display[0] = '\0';
    if (starstruck_user_data_account_load(user, sizeof(user), display, sizeof(display)) ==
        STARSTRUCK_USER_DATA_STORE_OK)
        starstruck_renderer2d_set_saved_account_name(user, display);
    user_data_bytes_zero(user, sizeof(user));
    user_data_bytes_zero(display, sizeof(display));
}

/*
 * Desktop start, before loading: if a save was cut off (crash or power cut),
 * the user data volume is still marked dirty and every save would be
 * refused. Repair it: free the space the cut-off save left in use and make
 * the FAT copies match, keeping the last complete save as it is
 * (storage/user_data.rs, recover_user_data). Returns 1 when the volume is
 * clean afterwards (or was already), 0 if it could not be repaired; then
 * saving stays off and nothing was written.
 */
static int user_data_recover(void)
{
    struct virtio_blk_file_job job;
    uint64_t capacity = 0U;
    uint32_t detail = 0U;
    uint32_t status = 0U;

    job.target = 0;
    job.data = 0;
    job.data_length = 0U;
    /* The load buffer is free until the read below: lend it as the bitmap. */
    job.buffer = starstruck_user_data_buffer;
    job.capacity = sizeof(starstruck_user_data_buffer);
    job.recovery.partition_index = 0U;
    job.recovery.fat_bits = 0U;
    job.recovery.repaired = 0U;
    job.recovery.freed_clusters = 0U;
    job.recovery.fat_sectors_fixed = 0U;
    job.recovery.reserved = 0U;
    if (!run_virtio_blk_operation(&starstruck_user_data_function, &starstruck_user_data_layout,
            VIRTIO_BLK_USER_DATA_RECOVER, 0, 0, &job, &capacity, &detail, &status))
        return 0;
    if (status != STARSTRUCK_VIRTIO_BLK_READ_OK) {
        report_virtio_blk_failure("user data check", status, detail);
        debug_write("STARSTRUCKOS: user data disk needs a check that could not be done "
                    "automatically; nothing was changed\r\n");
        return 0;
    }
    if (job.recovery.repaired != 0U) {
        debug_write("STARSTRUCKOS: user data disk recovered after a cut-off save: freed ");
        debug_write_u64(job.recovery.freed_clusters);
        debug_write(" clusters; fixed ");
        debug_write_u64(job.recovery.fat_sectors_fixed);
        debug_write(" FAT sectors; last full save kept\r\n");
    }
    return 1;
}

/*
 * Desktop start: replace the starting files and settings with the saved
 * ones. A damaged or unreadable save is left on the disk unchanged and
 * saving stays off, so nothing on it is lost; the desktop starts with its
 * defaults. Logs counts only, never names or contents.
 */
static void user_data_load(void)
{
    struct virtio_blk_file_job job;
    struct starstruck_user_settings settings;
    uint64_t capacity = 0U;
    uint32_t detail = 0U;
    uint32_t status = 0U;

    uint8_t saving;

    user_data_settings_from_app(&settings);
    /* Live mode keeps files and settings in RAM only (live-image.md). */
    if (starstruck_live_mode()) {
        /* No disk was taken in the PCI scan: everything stays in RAM. */
        debug_write("STARSTRUCKOS: live mode: files and settings kept in the RAM folder only (");
        debug_write_u64(STARSTRUCK_VFS_MAX_NODES - 1U);
        debug_write(" items of up to ");
        debug_write_u64(STARSTRUCK_VFS_CONTENT_CAPACITY);
        debug_write(" bytes); gone at shut down\r\n");
        user_data_set_state(STARSTRUCK_USER_DATA_LIVE);
        return;
    }
    if (starstruck_user_data_have_disk == 0U) {
        debug_write("STARSTRUCKOS: no user data disk; files and settings last until restart\r\n");
        user_data_set_state(STARSTRUCK_USER_DATA_NO_DISK);
        return;
    }
    /* Saving turns on only on a clean volume; loading works either way. */
    saving = user_data_recover() != 0 ? STARSTRUCK_USER_DATA_ON : STARSTRUCK_USER_DATA_PAUSED;
    job.target = 0;
    job.data = 0;
    job.data_length = 0U;
    job.buffer = starstruck_user_data_buffer;
    job.capacity = sizeof(starstruck_user_data_buffer);
    job.store = STARSTRUCK_USER_DATA_STORE_FILE;
    job.user_data.partition_index = 0U;
    job.user_data.fat_bits = 0U;
    job.user_data.found = 0U;
    job.user_data.bytes = 0U;
    user_data_set_state(STARSTRUCK_USER_DATA_PAUSED);
    if (!run_virtio_blk_operation(&starstruck_user_data_function, &starstruck_user_data_layout,
            VIRTIO_BLK_USER_DATA_READ, 0, 0, &job, &capacity, &detail, &status)) {
        debug_write("STARSTRUCKOS: user data disk unusable; saving is off\r\n");
    } else if (status != STARSTRUCK_VIRTIO_BLK_READ_OK) {
        report_virtio_blk_failure("user data read", status, detail);
        debug_write("STARSTRUCKOS: user data not loaded; saving is off\r\n");
    } else if (job.user_data.found == 0U) {
        debug_write("STARSTRUCKOS: user data disk");
        user_data_write_volume(&job.user_data);
        debug_write(": nothing saved yet\r\n");
        user_data_set_state(saving);
    } else if (!starstruck_user_data_decode(starstruck_user_data_buffer, job.user_data.bytes,
                   &starstruck_vfs_state, &settings)) {
        debug_write("STARSTRUCKOS: saved user data is not valid; left unchanged on disk; "
                    "started with defaults; saving is off\r\n");
    } else {
        uint16_t i;
        uint32_t items = 0U;

        user_data_settings_to_app(&settings);
        /* Saves from before the Downloads folder existed get one. */
        (void)starstruck_vfs_ensure_downloads(&starstruck_vfs_state);
        for (i = 1U; i < starstruck_vfs_state.count; ++i)
            items += starstruck_vfs_state.nodes[i].used != 0U ? 1U : 0U;
        debug_write("STARSTRUCKOS: user data loaded from");
        user_data_write_volume(&job.user_data);
        debug_write(": ");
        debug_write_u64(job.user_data.bytes);
        debug_write(" bytes; ");
        debug_write_u64(items);
        debug_write(" items; settings restored\r\n");
        user_data_set_state(saving);
    }
    if (starstruck_user_data_state == STARSTRUCK_USER_DATA_PAUSED)
        debug_write("STARSTRUCKOS: user data saving is off\r\n");
    starstruck_user_data_saved_generation = starstruck_vfs_state.generation;
    user_data_settings_from_app(&starstruck_user_data_saved_settings);
    if (starstruck_user_data_test == USER_DATA_TEST_REPORT)
        user_data_test_report();
}

/*
 * If Files, Settings, the setup-state record or the account name changed
 * since the last save, save everything in one crash-safe step. Returns 1
 * when the disk holds the current state (saved now, or nothing changed),
 * 0 otherwise. A failed save stops saving (the apps then say changes last
 * until restart) and keeps the last good save on the disk.
 */
static int user_data_save_now(void)
{
    struct virtio_blk_file_job job;
    struct starstruck_user_settings now;
    uint64_t capacity = 0U;
    uint32_t detail = 0U;
    uint32_t status = 0U;
    size_t length;

    if (starstruck_user_data_state != STARSTRUCK_USER_DATA_ON)
        return 0;
    user_data_settings_from_app(&now);
    if (starstruck_vfs_state.generation == starstruck_user_data_saved_generation &&
        user_data_settings_same(&now, &starstruck_user_data_saved_settings))
        return 1;
    length = starstruck_user_data_encode(&starstruck_vfs_state, &now,
        starstruck_user_data_buffer, sizeof(starstruck_user_data_buffer));
    if (length == 0U) {
        debug_write("STARSTRUCKOS: user data could not be packed; saving is off\r\n");
        user_data_set_state(STARSTRUCK_USER_DATA_PAUSED);
        starstruck_desktop_redraw_pending = 1U;
        return 0;
    }
    job.target = 0;
    job.data = starstruck_user_data_buffer;
    job.data_length = length;
    job.store = STARSTRUCK_USER_DATA_STORE_FILE;
    job.buffer = 0;
    job.capacity = 0U;
    job.user_data.partition_index = 0U;
    job.user_data.fat_bits = 0U;
    job.user_data.found = 0U;
    job.user_data.bytes = 0U;
    if (!run_virtio_blk_operation(&starstruck_user_data_function, &starstruck_user_data_layout,
            VIRTIO_BLK_USER_DATA_WRITE, 0, 0, &job, &capacity, &detail, &status) ||
        status != STARSTRUCK_VIRTIO_BLK_READ_OK) {
        report_virtio_blk_failure("user data save", status, detail);
        if (status == STARSTRUCK_VIRTIO_BLK_FS_WRITE_REFUSED &&
            detail == STARSTRUCK_USER_DATA_DETAIL_NEEDS_CHECK)
            debug_write("STARSTRUCKOS: an earlier save was cut off; the user data disk "
                        "needs a check; saving is off\r\n");
        else
            debug_write("STARSTRUCKOS: user data not saved; saving is off\r\n");
        user_data_set_state(STARSTRUCK_USER_DATA_PAUSED);
        starstruck_desktop_redraw_pending = 1U;
        return 0;
    }
    starstruck_user_data_saved_generation = starstruck_vfs_state.generation;
    starstruck_user_data_saved_settings = now;
    debug_write("STARSTRUCKOS: user data saved to");
    user_data_write_volume(&job.user_data);
    debug_write(job.user_data.found != 0U ? ": first save; " : ": replaced; ");
    debug_write_u64(job.user_data.bytes);
    debug_write(" bytes written, flushed and read back\r\n");
    return 1;
}

/* After each pass of the desktop task: save whatever changed. */
static void user_data_sync(void)
{
    (void)user_data_save_now();
}

/* Save calls for the setup-state record and account name: see
 * user_data_store.h. */
uint32_t starstruck_user_data_setup_save(uint32_t slot, const uint8_t *record)
{
    uint32_t i;

    if (slot >= STARSTRUCK_USER_DATA_SETUP_SLOTS || record == 0)
        return STARSTRUCK_USER_DATA_STORE_INVALID;
    for (i = 0U; i < STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE; ++i)
        starstruck_user_data_identity.setup_record[slot][i] = record[i];
    starstruck_user_data_identity.setup_slots |= (uint8_t)(1U << slot);
    return user_data_save_now() ? STARSTRUCK_USER_DATA_STORE_OK
                                : STARSTRUCK_USER_DATA_STORE_UNTIL_RESTART;
}

uint32_t starstruck_user_data_setup_load(uint32_t slot, uint8_t *record)
{
    uint32_t i;

    if (slot >= STARSTRUCK_USER_DATA_SETUP_SLOTS || record == 0)
        return STARSTRUCK_USER_DATA_STORE_INVALID;
    if ((starstruck_user_data_identity.setup_slots & (1U << slot)) == 0U)
        return STARSTRUCK_USER_DATA_STORE_NOTHING_SAVED;
    for (i = 0U; i < STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE; ++i)
        record[i] = starstruck_user_data_identity.setup_record[slot][i];
    return STARSTRUCK_USER_DATA_STORE_OK;
}

/* Length of `text` if it ends within `max` bytes, else max + 1. */
static size_t user_data_text_length(const char *text, size_t max)
{
    size_t length = 0U;

    while (length <= max && text[length] != '\0')
        ++length;
    return length;
}

uint32_t starstruck_user_data_account_save(const char *user_name, const char *display_name)
{
    size_t user_length, display_length, i;

    if (user_name == 0 || display_name == 0)
        return STARSTRUCK_USER_DATA_STORE_INVALID;
    user_length = user_data_text_length(user_name, STARSTRUCK_USER_DATA_USER_NAME_MAX);
    display_length = user_data_text_length(display_name, STARSTRUCK_USER_DATA_DISPLAY_NAME_MAX);
    if (user_length == 0U || user_length > STARSTRUCK_USER_DATA_USER_NAME_MAX ||
        display_length > STARSTRUCK_USER_DATA_DISPLAY_NAME_MAX ||
        !starstruck_user_data_valid_account_text(user_name, user_length) ||
        !starstruck_user_data_valid_account_text(display_name, display_length))
        return STARSTRUCK_USER_DATA_STORE_INVALID;
    for (i = 0U; i < STARSTRUCK_USER_DATA_USER_NAME_MAX; ++i)
        starstruck_user_data_identity.user_name[i] = i < user_length ? user_name[i] : '\0';
    for (i = 0U; i < STARSTRUCK_USER_DATA_DISPLAY_NAME_MAX; ++i)
        starstruck_user_data_identity.display_name[i] =
            i < display_length ? display_name[i] : '\0';
    starstruck_user_data_identity.user_name_length = (uint8_t)user_length;
    starstruck_user_data_identity.display_name_length = (uint8_t)display_length;
    return user_data_save_now() ? STARSTRUCK_USER_DATA_STORE_OK
                                : STARSTRUCK_USER_DATA_STORE_UNTIL_RESTART;
}

uint32_t starstruck_user_data_account_load(
    char *user_name, size_t user_capacity, char *display_name, size_t display_capacity)
{
    const struct starstruck_user_settings *id = &starstruck_user_data_identity;
    uint32_t i;

    if (user_name == 0 || display_name == 0 ||
        user_capacity < STARSTRUCK_USER_DATA_USER_NAME_MAX + 1U ||
        display_capacity < STARSTRUCK_USER_DATA_DISPLAY_NAME_MAX + 1U)
        return STARSTRUCK_USER_DATA_STORE_INVALID;
    if (id->user_name_length == 0U)
        return STARSTRUCK_USER_DATA_STORE_NOTHING_SAVED;
    for (i = 0U; i < id->user_name_length; ++i)
        user_name[i] = id->user_name[i];
    user_name[i] = '\0';
    for (i = 0U; i < id->display_name_length; ++i)
        display_name[i] = id->display_name[i];
    display_name[i] = '\0';
    return STARSTRUCK_USER_DATA_STORE_OK;
}

/*
 * Fyxa WRAITH's protected store (wraith_store.h): a second file on the user
 * data disk, /STARSTRUCK/WRAITH.BIN, written through the same crash-safe
 * replace as the desktop's file. It is read into the user data buffer,
 * changed there and written back, so it costs no RAM of its own beyond the
 * token. Calls run from the desktop task, one at a time.
 */
static uint8_t starstruck_wraith_store_claimed;
static uint64_t starstruck_wraith_store_token;

uint32_t starstruck_wraith_store_claim(uint64_t *token)
{
    uint64_t value;

    if (token == 0)
        return STARSTRUCK_WRAITH_STORE_INVALID;
    if (starstruck_wraith_store_claimed != 0U)
        return STARSTRUCK_WRAITH_STORE_DENIED;
    /* Not a secret from kernel code (which can read this variable); it
     * keeps the store off every path but the one WRAITH was handed. */
    value = read_tsc() ^ ((uint64_t)(uintptr_t)token << 17) ^ 0x5772616974685354ULL;
    if (value == 0U)
        value = 1U;
    starstruck_wraith_store_token = value;
    starstruck_wraith_store_claimed = 1U;
    *token = value;
    return STARSTRUCK_WRAITH_STORE_OK;
}

static int wraith_token_ok(uint64_t token)
{
    return starstruck_wraith_store_claimed != 0U && token == starstruck_wraith_store_token;
}

/*
 * Read WRAITH.BIN into the user data buffer (an empty store if nothing was
 * saved yet). Sets `*length`. Returns a STARSTRUCK_WRAITH_STORE_* result.
 */
static uint32_t wraith_store_read(size_t *length)
{
    struct virtio_blk_file_job job;
    uint64_t capacity = 0U;
    uint32_t detail = 0U;
    uint32_t status = 0U;

    if (starstruck_user_data_have_disk == 0U ||
        starstruck_user_data_state == STARSTRUCK_USER_DATA_NO_DISK)
        return STARSTRUCK_WRAITH_STORE_NO_DISK;
    job.target = 0;
    job.data = 0;
    job.data_length = 0U;
    job.buffer = starstruck_user_data_buffer;
    job.capacity = sizeof(starstruck_user_data_buffer);
    job.store = STARSTRUCK_USER_DATA_STORE_WRAITH;
    job.user_data.partition_index = 0U;
    job.user_data.fat_bits = 0U;
    job.user_data.found = 0U;
    job.user_data.bytes = 0U;
    if (!run_virtio_blk_operation(&starstruck_user_data_function, &starstruck_user_data_layout,
            VIRTIO_BLK_USER_DATA_READ, 0, 0, &job, &capacity, &detail, &status) ||
        status != STARSTRUCK_VIRTIO_BLK_READ_OK) {
        report_virtio_blk_failure("WRAITH store read", status, detail);
        return status == STARSTRUCK_VIRTIO_BLK_USER_DATA_TOO_LARGE
            ? STARSTRUCK_WRAITH_STORE_DAMAGED : STARSTRUCK_WRAITH_STORE_FAILED;
    }
    if (job.user_data.found == 0U) {
        *length = starstruck_wraith_store_empty(starstruck_user_data_buffer,
            sizeof(starstruck_user_data_buffer));
        return STARSTRUCK_WRAITH_STORE_OK;
    }
    if (!starstruck_wraith_store_check(starstruck_user_data_buffer, job.user_data.bytes)) {
        debug_write("STARSTRUCKOS: WRAITH store is damaged; left unchanged\r\n");
        return STARSTRUCK_WRAITH_STORE_DAMAGED;
    }
    *length = job.user_data.bytes;
    return STARSTRUCK_WRAITH_STORE_OK;
}

/* Write the store in the user data buffer (`length` bytes) to the disk. */
static uint32_t wraith_store_write(size_t length)
{
    struct virtio_blk_file_job job;
    uint64_t capacity = 0U;
    uint32_t detail = 0U;
    uint32_t status = 0U;

    /* Saving off means the disk is not known to be safe to write. */
    if (starstruck_user_data_state != STARSTRUCK_USER_DATA_ON)
        return STARSTRUCK_WRAITH_STORE_NO_DISK;
    job.target = 0;
    job.data = starstruck_user_data_buffer;
    job.data_length = length;
    job.buffer = 0;
    job.capacity = 0U;
    job.store = STARSTRUCK_USER_DATA_STORE_WRAITH;
    job.user_data.partition_index = 0U;
    job.user_data.fat_bits = 0U;
    job.user_data.found = 0U;
    job.user_data.bytes = 0U;
    if (!run_virtio_blk_operation(&starstruck_user_data_function, &starstruck_user_data_layout,
            VIRTIO_BLK_USER_DATA_WRITE, 0, 0, &job, &capacity, &detail, &status) ||
        status != STARSTRUCK_VIRTIO_BLK_READ_OK) {
        report_virtio_blk_failure("WRAITH store save", status, detail);
        return STARSTRUCK_WRAITH_STORE_FAILED;
    }
    debug_write("STARSTRUCKOS: WRAITH store saved: ");
    debug_write_u64(length);
    debug_write(" bytes written, flushed and read back\r\n");
    return STARSTRUCK_WRAITH_STORE_OK;
}

uint32_t starstruck_wraith_list_save(
    uint64_t token, uint32_t list, const uint8_t *data, size_t length)
{
    size_t stored = 0U, updated;
    uint32_t result;

    if (!wraith_token_ok(token))
        return STARSTRUCK_WRAITH_STORE_DENIED;
    if (list >= STARSTRUCK_WRAITH_LISTS || length > STARSTRUCK_WRAITH_LIST_MAX ||
        (data == 0 && length != 0U))
        return STARSTRUCK_WRAITH_STORE_INVALID;
    if (starstruck_user_data_state != STARSTRUCK_USER_DATA_ON)
        return STARSTRUCK_WRAITH_STORE_NO_DISK;
    result = wraith_store_read(&stored);
    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    updated = starstruck_wraith_store_put(starstruck_user_data_buffer, stored,
        sizeof(starstruck_user_data_buffer), STARSTRUCK_WRAITH_SECTION_LIST, list, data, length);
    if (updated == 0U)
        return STARSTRUCK_WRAITH_STORE_FULL;
    return wraith_store_write(updated);
}

/* ---- Quarantine (wraith_store.h). ---- */

/* The checks every quarantine call starts with. */
static uint32_t wraith_quarantine_ready(uint64_t token)
{
    if (!wraith_token_ok(token))
        return STARSTRUCK_WRAITH_STORE_DENIED;
    if (starstruck_user_data_state != STARSTRUCK_USER_DATA_ON)
        return STARSTRUCK_WRAITH_STORE_NO_DISK;
    return STARSTRUCK_WRAITH_STORE_OK;
}

uint32_t starstruck_wraith_quarantine_add(
    uint64_t token, const char *path, const uint8_t *record, size_t record_length,
    uint32_t *item)
{
    const struct starstruck_vfs_node *node;
    size_t stored = 0U, updated;
    uint32_t result, number;
    int slot;

    result = wraith_quarantine_ready(token);
    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    if (path == 0 || item == 0 || (record == 0 && record_length != 0U) ||
        record_length > STARSTRUCK_WRAITH_RECORD_MAX)
        return STARSTRUCK_WRAITH_STORE_INVALID;
    slot = starstruck_vfs_slot(&starstruck_vfs_state, path);
    if (slot <= 0 || starstruck_vfs_state.nodes[slot].type != STARSTRUCK_VFS_FILE)
        return STARSTRUCK_WRAITH_STORE_INVALID;
    node = &starstruck_vfs_state.nodes[slot];
    result = wraith_store_read(&stored);
    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    number = starstruck_wraith_quarantine_next_item(starstruck_user_data_buffer, stored);
    updated = starstruck_wraith_quarantine_append(starstruck_user_data_buffer, stored,
        sizeof(starstruck_user_data_buffer),
        (node->flags & STARSTRUCK_VFS_FLAG_FROM_OUTSIDE) != 0U
            ? STARSTRUCK_WRAITH_QUARANTINE_FROM_OUTSIDE : 0U,
        node->id, path, record, record_length, (const uint8_t *)node->content, node->size);
    if (updated == 0U)
        return STARSTRUCK_WRAITH_STORE_FULL;
    /* 1. The item is on the disk; until then the file stays where it is. */
    result = wraith_store_write(updated);
    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    *item = number;
    /* 2. Only now out of Files. If this save fails the file is in both
     * places (the last save of Files still has it), never in neither. */
    if (!starstruck_vfs_delete(&starstruck_vfs_state, path))
        return STARSTRUCK_WRAITH_STORE_FAILED;
    (void)user_data_save_now();
    debug_write("STARSTRUCKOS: a file was moved to quarantine\r\n");
    return STARSTRUCK_WRAITH_STORE_OK;
}

uint32_t starstruck_wraith_quarantine_list(
    uint64_t token, struct starstruck_wraith_quarantine_entry *entries, size_t capacity,
    size_t *count)
{
    struct starstruck_wraith_quarantine_view view;
    size_t stored = 0U, n = 0U, i;
    uint32_t result;

    if (!wraith_token_ok(token))
        return STARSTRUCK_WRAITH_STORE_DENIED;
    if (count == 0 || (entries == 0 && capacity != 0U))
        return STARSTRUCK_WRAITH_STORE_INVALID;
    result = wraith_store_read(&stored);
    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    while (starstruck_wraith_quarantine_at(starstruck_user_data_buffer, stored, n, &view)) {
        if (n < capacity) {
            struct starstruck_wraith_quarantine_entry *entry = &entries[n];

            entry->item = view.item;
            entry->file_id = view.file_id;
            entry->size = (uint16_t)view.size;
            entry->record_length = (uint16_t)view.record_length;
            entry->from_outside =
                (view.flags & STARSTRUCK_WRAITH_QUARANTINE_FROM_OUTSIDE) != 0U ? 1U : 0U;
            for (i = 0U; i < view.path_length; ++i)
                entry->path[i] = (char)view.path[i];
            entry->path[view.path_length] = '\0';
        }
        ++n;
    }
    *count = n;
    return STARSTRUCK_WRAITH_STORE_OK;
}

/* Read the store and find `item` in it. */
static uint32_t wraith_quarantine_find(
    uint64_t token, uint32_t item, size_t *stored, struct starstruck_wraith_quarantine_view *view)
{
    uint32_t result;

    if (!wraith_token_ok(token))
        return STARSTRUCK_WRAITH_STORE_DENIED;
    result = wraith_store_read(stored);
    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    if (!starstruck_wraith_quarantine_find(starstruck_user_data_buffer, *stored, item, view))
        return STARSTRUCK_WRAITH_STORE_NOTHING_SAVED;
    return STARSTRUCK_WRAITH_STORE_OK;
}

uint32_t starstruck_wraith_quarantine_record(
    uint64_t token, uint32_t item, uint8_t *record, size_t capacity, size_t *length)
{
    struct starstruck_wraith_quarantine_view view;
    size_t stored = 0U, i;
    uint32_t result;

    if (length == 0 || (record == 0 && capacity != 0U))
        return wraith_token_ok(token) ? STARSTRUCK_WRAITH_STORE_INVALID
                                      : STARSTRUCK_WRAITH_STORE_DENIED;
    result = wraith_quarantine_find(token, item, &stored, &view);
    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    *length = view.record_length;
    if (view.record_length > capacity)
        return STARSTRUCK_WRAITH_STORE_INVALID;
    for (i = 0U; i < view.record_length; ++i)
        record[i] = view.record[i];
    return STARSTRUCK_WRAITH_STORE_OK;
}

uint32_t starstruck_wraith_quarantine_read(
    uint64_t token, uint32_t item, uint8_t *bytes, size_t capacity, size_t *length)
{
    struct starstruck_wraith_quarantine_view view;
    size_t stored = 0U, i;
    uint32_t result;

    if (length == 0 || (bytes == 0 && capacity != 0U))
        return wraith_token_ok(token) ? STARSTRUCK_WRAITH_STORE_INVALID
                                      : STARSTRUCK_WRAITH_STORE_DENIED;
    result = wraith_quarantine_find(token, item, &stored, &view);
    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    *length = view.size;
    if (view.size > capacity)
        return STARSTRUCK_WRAITH_STORE_INVALID;
    for (i = 0U; i < view.size; ++i)
        bytes[i] = view.masked[i];
    starstruck_wraith_mask(bytes, view.size, 0U);
    return STARSTRUCK_WRAITH_STORE_OK;
}

/* Remove `item` from the store on the disk. */
static uint32_t wraith_quarantine_remove(uint32_t item)
{
    size_t stored = 0U, updated;
    uint32_t result = wraith_store_read(&stored);

    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    updated = starstruck_wraith_store_remove(starstruck_user_data_buffer, stored,
        STARSTRUCK_WRAITH_SECTION_QUARANTINE, item);
    if (updated == 0U)
        return STARSTRUCK_WRAITH_STORE_FAILED;
    if (updated == stored)
        return STARSTRUCK_WRAITH_STORE_NOTHING_SAVED;
    return wraith_store_write(updated);
}

uint32_t starstruck_wraith_quarantine_delete(uint64_t token, uint32_t item)
{
    uint32_t result = wraith_quarantine_ready(token);

    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    result = wraith_quarantine_remove(item);
    if (result == STARSTRUCK_WRAITH_STORE_OK)
        debug_write("STARSTRUCKOS: a quarantined file was deleted\r\n");
    return result;
}

uint32_t starstruck_wraith_quarantine_restore(
    uint64_t token, uint32_t item, char *restored, size_t capacity)
{
    struct starstruck_wraith_quarantine_view view;
    char parent[STARSTRUCK_VFS_PATH_CAPACITY];
    char name[STARSTRUCK_VFS_NAME_CAPACITY];
    size_t stored = 0U, i, cut = 0U, name_length, parent_length;
    uint8_t *bytes;
    uint32_t result, attempt;
    int folder;

    result = wraith_quarantine_ready(token);
    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    if (restored == 0 || capacity < STARSTRUCK_VFS_PATH_CAPACITY)
        return STARSTRUCK_WRAITH_STORE_INVALID;
    result = wraith_quarantine_find(token, item, &stored, &view);
    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    /* Split the original path into its folder and name. */
    for (i = 0U; i < view.path_length; ++i)
        cut = view.path[i] == '/' ? i : cut;
    name_length = view.path_length - cut - 1U;
    if (name_length == 0U || name_length >= STARSTRUCK_VFS_NAME_CAPACITY)
        return STARSTRUCK_WRAITH_STORE_DAMAGED;
    for (i = 0U; i < name_length; ++i)
        name[i] = (char)view.path[cut + 1U + i];
    name[name_length] = '\0';
    parent_length = cut == 0U ? 1U : cut;
    for (i = 0U; i < parent_length; ++i)
        parent[i] = (char)view.path[i];
    parent[parent_length] = '\0';
    folder = starstruck_vfs_slot(&starstruck_vfs_state, parent);
    if (folder < 0 || starstruck_vfs_state.nodes[folder].type != STARSTRUCK_VFS_DIRECTORY) {
        parent[0] = '/'; parent[1] = 'h'; parent[2] = 'o'; parent[3] = 'm'; parent[4] = 'e';
        parent[5] = '\0';
        parent_length = 5U;
    }
    /* The original name, or the name with ~1 to ~9 if it is taken. */
    for (attempt = 0U; attempt < 10U; ++attempt) {
        if (attempt != 0U) {
            size_t keep = name_length;

            if (keep > STARSTRUCK_VFS_NAME_CAPACITY - 3U)
                keep = STARSTRUCK_VFS_NAME_CAPACITY - 3U;
            name[keep] = '~';
            name[keep + 1U] = (char)('0' + attempt);
            name[keep + 2U] = '\0';
        }
        if (starstruck_vfs_create_file(&starstruck_vfs_state, parent, name))
            break;
    }
    if (attempt == 10U)
        return STARSTRUCK_WRAITH_STORE_FULL;
    /* The restored path. */
    for (i = 0U; i < parent_length; ++i)
        restored[i] = parent[i];
    if (parent_length > 1U)
        restored[i++] = '/';
    {
        size_t j;
        for (j = 0U; name[j] != '\0' && i + 1U < STARSTRUCK_VFS_PATH_CAPACITY; ++j)
            restored[i++] = name[j];
    }
    restored[i] = '\0';
    /* The bytes, unmasked in the buffer they sit in (it is read again below). */
    bytes = starstruck_user_data_buffer + (view.masked - starstruck_user_data_buffer);
    starstruck_wraith_mask(bytes, view.size, 0U);
    if (!starstruck_vfs_write_file(&starstruck_vfs_state, restored, (const char *)bytes,
            view.size) ||
        ((view.flags & STARSTRUCK_WRAITH_QUARANTINE_FROM_OUTSIDE) != 0U &&
         !starstruck_vfs_mark_from_outside(&starstruck_vfs_state, restored))) {
        (void)starstruck_vfs_delete(&starstruck_vfs_state, restored);
        return STARSTRUCK_WRAITH_STORE_FAILED;
    }
    /* 1. Files is saved with the file back; until then the item stays. */
    if (!user_data_save_now()) {
        (void)starstruck_vfs_delete(&starstruck_vfs_state, restored);
        return STARSTRUCK_WRAITH_STORE_FAILED;
    }
    /* 2. Only now out of quarantine. */
    result = wraith_quarantine_remove(item);
    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return STARSTRUCK_WRAITH_STORE_FAILED;
    debug_write("STARSTRUCKOS: a quarantined file was restored\r\n");
    return STARSTRUCK_WRAITH_STORE_OK;
}

uint32_t starstruck_wraith_downloads_next(uint64_t token, struct starstruck_vfs_notice *notice)
{
    if (!wraith_token_ok(token))
        return STARSTRUCK_WRAITH_STORE_DENIED;
    if (notice == 0)
        return STARSTRUCK_WRAITH_STORE_INVALID;
    return starstruck_vfs_downloads_next(&starstruck_vfs_state, notice)
        ? STARSTRUCK_WRAITH_STORE_OK : STARSTRUCK_WRAITH_STORE_NOTHING_SAVED;
}

/* ---- Fyxa WRAITH service (wraith_service.h) ---- */

static uint64_t starstruck_wraith_service_storage[STARSTRUCK_WRAITH_SERVICE_STORAGE_BYTES / 8U];
static uint8_t starstruck_wraith_service_ready;
/* The settings record as last loaded or saved, to save only on change. */
static uint8_t starstruck_wraith_settings_saved[STARSTRUCK_WRAITH_SETTINGS_RECORD_BYTES];

static uint8_t *wraith_page_storage(void)
{
    return (uint8_t *)starstruck_protection_page_state.storage;
}

static void wraith_service_start(void)
{
    uint8_t record[STARSTRUCK_WRAITH_SETTINGS_RECORD_BYTES];
    size_t length = 0U;
    uint64_t token = 0U;
    uint32_t loaded = STARSTRUCK_WRAITH_RECORD_MISSING;

    if (starstruck_wraith_service_init((uint8_t *)starstruck_wraith_service_storage) != 1U) {
        debug_write("STARSTRUCKOS: WRAITH service could not start\r\n");
        return;
    }
    if (wraith_service_token(&token) &&
        starstruck_wraith_list_load(token, STARSTRUCK_WRAITH_LIST_SETTINGS, record,
            sizeof(record), &length) == STARSTRUCK_WRAITH_STORE_OK)
        loaded = starstruck_wraith_page_load_record(wraith_page_storage(), record, length);
    if (loaded == STARSTRUCK_WRAITH_RECORD_DAMAGED)
        debug_write("STARSTRUCKOS: WRAITH settings were damaged; every protection is on\r\n");
    (void)starstruck_wraith_page_record(wraith_page_storage(),
        starstruck_wraith_settings_saved, sizeof(starstruck_wraith_settings_saved));
    starstruck_wraith_service_ready = 1U;
    debug_write(loaded == STARSTRUCK_WRAITH_RECORD_LOADED
        ? "STARSTRUCKOS: WRAITH service started; saved protection settings loaded\r\n"
        : "STARSTRUCKOS: WRAITH service started; every protection on\r\n");
}

/* Save the protection settings if the owner changed them (never in live
 * mode, where nothing goes to disk). */
static void wraith_service_save_settings(uint64_t token)
{
    uint8_t record[STARSTRUCK_WRAITH_SETTINGS_RECORD_BYTES];
    size_t i;
    uint32_t result;

    if (starstruck_wraith_page_record(wraith_page_storage(), record, sizeof(record)) !=
        sizeof(record))
        return;
    for (i = 0U; i < sizeof(record); ++i)
        if (record[i] != starstruck_wraith_settings_saved[i])
            break;
    if (i == sizeof(record))
        return;
    /* Remembered first, so a failing disk is tried once per change, not
     * on every pass of the desktop loop. */
    for (i = 0U; i < sizeof(record); ++i)
        starstruck_wraith_settings_saved[i] = record[i];
    if (starstruck_live_mode() || token == 0U)
        return;
    result = starstruck_wraith_list_save(token, STARSTRUCK_WRAITH_LIST_SETTINGS, record,
        sizeof(record));
    if (result == STARSTRUCK_WRAITH_STORE_OK)
        debug_write("STARSTRUCKOS: WRAITH protection settings saved\r\n");
    else if (result != STARSTRUCK_WRAITH_STORE_NO_DISK)
        debug_write("STARSTRUCKOS: WRAITH protection settings could not be saved\r\n");
}

/* Check one file in Downloads, by name. */
static void wraith_service_check_download(uint64_t token, const char *name)
{
    static const char folder[] = STARSTRUCK_VFS_DOWNLOADS_PATH "/";
    /* Static: the desktop task is the only caller, and its stack is small. */
    static char path[STARSTRUCK_VFS_PATH_CAPACITY];
    static char content[STARSTRUCK_VFS_CONTENT_CAPACITY];
    static uint8_t record[STARSTRUCK_WRAITH_QUARANTINE_RECORD_BYTES];
    static char detection[48];
    size_t at = 0U, i, length = 0U;
    uint32_t action, item = 0U, result;

    for (i = 0U; folder[i] != '\0' && at + 1U < sizeof(path); ++i)
        path[at++] = folder[i];
    for (i = 0U; name[i] != '\0' && at + 1U < sizeof(path); ++i)
        path[at++] = name[i];
    if (name[i] != '\0')
        return;
    path[at] = '\0';
    if (!starstruck_vfs_read_file(&starstruck_vfs_state, path, content, sizeof(content), &length))
        return; /* a folder, or gone already */
    detection[0] = '\0';
    action = starstruck_wraith_check_new_file((uint8_t *)starstruck_wraith_service_storage,
        wraith_page_storage(), desktop_seconds(), (const uint8_t *)content, length, path,
        0U, 0U, record, detection, sizeof(detection));
    if (action == STARSTRUCK_WRAITH_NEW_FILE_QUARANTINE) {
        if (starstruck_live_mode()) {
            debug_write("STARSTRUCKOS: WRAITH found ");
            debug_write(detection);
            debug_write(" in ");
            debug_write(path);
            debug_write("; live mode, so it was left in place\r\n");
            return;
        }
        result = starstruck_wraith_quarantine_add(token, path, record, sizeof(record), &item);
        if (result == STARSTRUCK_WRAITH_STORE_OK) {
            debug_write("STARSTRUCKOS: WRAITH quarantined ");
            debug_write(path);
            debug_write(": ");
            debug_write(detection);
            debug_write("\r\n");
        } else {
            debug_write("STARSTRUCKOS: WRAITH found ");
            debug_write(detection);
            debug_write(" in ");
            debug_write(path);
            debug_write(" but could not move it to quarantine\r\n");
        }
    } else if (action == STARSTRUCK_WRAITH_NEW_FILE_ASK_MALWARE ||
               action == STARSTRUCK_WRAITH_NEW_FILE_ASK_UNWANTED) {
        /* Left where it is; the Protection screen asks the owner once
         * Desktop shows findings. */
        debug_write(action == STARSTRUCK_WRAITH_NEW_FILE_ASK_UNWANTED
            ? "STARSTRUCKOS: WRAITH found an unwanted app, "
            : "STARSTRUCKOS: WRAITH found possible malware, ");
        debug_write(detection);
        debug_write(", in ");
        debug_write(path);
        debug_write("; left in place for the owner to decide\r\n");
    }
}

static void wraith_service_poll(void)
{
    static struct starstruck_vfs_entry entries[STARSTRUCK_VFS_MAX_NODES];
    struct starstruck_vfs_notice notice;
    uint64_t token = 0U;
    size_t count = 0U, i;
    unsigned taken;

    if (starstruck_wraith_service_ready == 0U)
        return;
    (void)wraith_service_token(&token);
    wraith_service_save_settings(token);
    if (token == 0U)
        return;
    /* A few notices per pass keeps the desktop responsive. */
    for (taken = 0U; taken < 4U; ++taken) {
        if (starstruck_wraith_downloads_next(token, &notice) != STARSTRUCK_WRAITH_STORE_OK)
            break;
        if (notice.dropped == 0U) {
            wraith_service_check_download(token, notice.name);
            continue;
        }
        /* Some notices were lost: check the whole folder. */
        if (starstruck_vfs_list_directory(&starstruck_vfs_state, STARSTRUCK_VFS_DOWNLOADS_PATH,
                entries, STARSTRUCK_VFS_MAX_NODES, &count))
            for (i = 0U; i < count && i < STARSTRUCK_VFS_MAX_NODES; ++i)
                if (entries[i].type != STARSTRUCK_VFS_DIRECTORY)
                    wraith_service_check_download(token, entries[i].name);
    }
}

uint32_t starstruck_wraith_list_load(
    uint64_t token, uint32_t list, uint8_t *data, size_t capacity, size_t *length)
{
    const uint8_t *value = 0;
    size_t stored = 0U, value_length = 0U, i;
    uint32_t result;

    if (!wraith_token_ok(token))
        return STARSTRUCK_WRAITH_STORE_DENIED;
    if (list >= STARSTRUCK_WRAITH_LISTS || length == 0 || (data == 0 && capacity != 0U))
        return STARSTRUCK_WRAITH_STORE_INVALID;
    result = wraith_store_read(&stored);
    if (result != STARSTRUCK_WRAITH_STORE_OK)
        return result;
    if (!starstruck_wraith_store_find(starstruck_user_data_buffer, stored,
            STARSTRUCK_WRAITH_SECTION_LIST, list, &value, &value_length))
        return STARSTRUCK_WRAITH_STORE_NOTHING_SAVED;
    *length = value_length;
    if (value_length > capacity)
        return STARSTRUCK_WRAITH_STORE_INVALID;
    for (i = 0U; i < value_length; ++i)
        data[i] = value[i];
    return STARSTRUCK_WRAITH_STORE_OK;
}

/*
 * Test images only (sector 0 says TEST SAVE): make a folder and a file in
 * Files, save a note in Notepad and flip a Privacy switch, through the same
 * calls the apps use, so the first pass of the desktop task saves them.
 */
static void user_data_test_save(void)
{
    static const char plan[] = "Plan: keep my work";
    static const char note[] = "Hello from before the restart";
    struct starstruck_notepad_state *pad = &starstruck_notepad_app;
    uint32_t i;

    if (starstruck_user_data_test != USER_DATA_TEST_SAVE ||
        starstruck_user_data_state != STARSTRUCK_USER_DATA_ON)
        return;
    starstruck_user_data_test = USER_DATA_TEST_NONE;
    if (!starstruck_vfs_create_directory(&starstruck_vfs_state, "/home", "Projects") ||
        !starstruck_vfs_create_file(&starstruck_vfs_state, "/home/Projects", "plan.txt") ||
        !starstruck_vfs_write_file(&starstruck_vfs_state, "/home/Projects/plan.txt",
            plan, sizeof(plan) - 1U)) {
        debug_write("STARSTRUCKOS: user data test could not make its files\r\n");
        return;
    }
    /* A file brought in from outside, written twice: WRAITH's mark and the
     * change counter must come back after the restart. */
    if (!starstruck_vfs_create_file(&starstruck_vfs_state, "/home/Projects", "fetched.txt") ||
        !starstruck_vfs_write_file(&starstruck_vfs_state, "/home/Projects/fetched.txt",
            "From the web", 12U) ||
        !starstruck_vfs_write_file(&starstruck_vfs_state, "/home/Projects/fetched.txt",
            "From the web!", 13U) ||
        !starstruck_vfs_mark_from_outside(&starstruck_vfs_state, "/home/Projects/fetched.txt")) {
        debug_write("STARSTRUCKOS: user data test could not make its outside file\r\n");
        return;
    }
    (void)starstruck_notepad_new(pad);
    for (i = 0U; note[i] != '\0'; ++i)
        (void)starstruck_notepad_type(pad, STARSTRUCK_NOTEPAD_MIN_WIDTH * 2U,
            STARSTRUCK_NOTEPAD_MIN_HEIGHT * 2U, note[i]);
    desktop_notepad_save();
    starstruck_settings_app.privacy[STARSTRUCK_SETTINGS_LOCATION_SERVICES] = 1U;
    starstruck_settings_app.changed = 1U;
    debug_write("STARSTRUCKOS: user data test made a folder, a file, a note and a "
                "settings change\r\n");
    /* A setup-state record as setup_state.rs lays one out (sequence 1,
     * complete, schema 1) in slot B, and an account name, through the calls
     * Security and recovery and the desktop use. Each saves at once. */
    {
        uint8_t record[STARSTRUCK_USER_DATA_SETUP_RECORD_SIZE];
        uint32_t crc;

        for (i = 0U; i < sizeof(record); ++i)
            record[i] = 0U;
        record[0] = 'S'; record[1] = 'S'; record[2] = 'S'; record[3] = 'U';
        record[4] = 1U;     /* format version */
        record[6] = 32U;    /* size */
        record[8] = 1U;     /* sequence */
        record[16] = 3U;    /* complete */
        record[20] = 1U;    /* schema version */
        crc = starstruck_user_data_crc32(record, 28U);
        record[28] = (uint8_t)crc;
        record[29] = (uint8_t)(crc >> 8);
        record[30] = (uint8_t)(crc >> 16);
        record[31] = (uint8_t)(crc >> 24);
        if (starstruck_user_data_setup_save(STARSTRUCK_USER_DATA_SETUP_SLOT_B, record) !=
                STARSTRUCK_USER_DATA_STORE_OK ||
            starstruck_user_data_account_save("tester", "Test User") !=
                STARSTRUCK_USER_DATA_STORE_OK) {
            debug_write("STARSTRUCKOS: user data test could not save setup state or account\r\n");
            return;
        }
        debug_write("STARSTRUCKOS: user data test saved a setup record and an account name\r\n");
    }
    /* WRAITH's protected store: claim it, keep a list, and check that a
     * second claim and a wrong token are refused. */
    {
        static const uint8_t state[8] = { 0x2A, 0, 0, 0, 0, 0, 0, 0x01 };
        uint64_t token = 0U, other = 0U;

        if (!wraith_service_token(&token) ||
            starstruck_wraith_store_claim(&other) != STARSTRUCK_WRAITH_STORE_DENIED ||
            starstruck_wraith_list_save(token ^ 1U, STARSTRUCK_WRAITH_LIST_STATE, state,
                sizeof(state)) != STARSTRUCK_WRAITH_STORE_DENIED ||
            starstruck_wraith_list_save(token, STARSTRUCK_WRAITH_LIST_STATE, state,
                sizeof(state)) != STARSTRUCK_WRAITH_STORE_OK) {
            debug_write("STARSTRUCKOS: user data test could not use the WRAITH store\r\n");
            return;
        }
        debug_write("STARSTRUCKOS: user data test kept a WRAITH list; other callers refused\r\n");
        /* A download: marked from outside by the store, and WRAITH hears of it. */
        {
            struct starstruck_vfs_notice notice;

            while (starstruck_wraith_downloads_next(token, &notice) == STARSTRUCK_WRAITH_STORE_OK)
                ;
            if (!starstruck_vfs_create_file(&starstruck_vfs_state, STARSTRUCK_VFS_DOWNLOADS_PATH,
                    "tool.exe") ||
                !starstruck_vfs_write_file(&starstruck_vfs_state, "/home/Downloads/tool.exe",
                    "MZ test", 7U) ||
                starstruck_wraith_downloads_next(token ^ 1U, &notice) !=
                    STARSTRUCK_WRAITH_STORE_DENIED ||
                starstruck_wraith_downloads_next(token, &notice) != STARSTRUCK_WRAITH_STORE_OK ||
                notice.changes != 1U || notice.size != 7U || notice.dropped != 0U ||
                notice.name[0] != 't' ||
                starstruck_wraith_downloads_next(token, &notice) !=
                    STARSTRUCK_WRAITH_STORE_NOTHING_SAVED) {
                debug_write("STARSTRUCKOS: user data test got no Downloads notice\r\n");
                return;
            }
            debug_write("STARSTRUCKOS: user data test read a Downloads notice\r\n");
        }
        /* Quarantine: move two downloads in, check what is kept, restore one
         * and leave the other for the report run to list. */
        {
            static const uint8_t record[4] = { 'S', 'S', 'W', 'Q' };
            struct starstruck_wraith_quarantine_entry entries[4];
            uint8_t bytes[16];
            char restored[STARSTRUCK_VFS_PATH_CAPACITY];
            uint32_t first = 0U, second = 0U;
            size_t count = 0U, length = 0U;

            if (!starstruck_vfs_create_file(&starstruck_vfs_state, STARSTRUCK_VFS_DOWNLOADS_PATH,
                    "bad.exe") ||
                !starstruck_vfs_write_file(&starstruck_vfs_state, "/home/Downloads/bad.exe",
                    "EVIL", 4U) ||
                !starstruck_vfs_create_file(&starstruck_vfs_state, STARSTRUCK_VFS_DOWNLOADS_PATH,
                    "worse.exe") ||
                !starstruck_vfs_write_file(&starstruck_vfs_state, "/home/Downloads/worse.exe",
                    "WORSE", 5U) ||
                starstruck_wraith_quarantine_add(token ^ 1U, "/home/Downloads/bad.exe", record,
                    sizeof(record), &first) != STARSTRUCK_WRAITH_STORE_DENIED ||
                starstruck_wraith_quarantine_add(token, "/home/Downloads/bad.exe", record,
                    sizeof(record), &first) != STARSTRUCK_WRAITH_STORE_OK ||
                starstruck_wraith_quarantine_add(token, "/home/Downloads/worse.exe", 0, 0U,
                    &second) != STARSTRUCK_WRAITH_STORE_OK ||
                starstruck_vfs_slot(&starstruck_vfs_state, "/home/Downloads/bad.exe") >= 0 ||
                starstruck_wraith_quarantine_list(token, entries, 4U, &count) !=
                    STARSTRUCK_WRAITH_STORE_OK || count != 2U ||
                entries[0].item != first || entries[0].from_outside != 1U ||
                entries[0].size != 4U || entries[0].record_length != sizeof(record) ||
                starstruck_wraith_quarantine_read(token, first, bytes, sizeof(bytes), &length) !=
                    STARSTRUCK_WRAITH_STORE_OK || length != 4U || bytes[0] != 'E' ||
                bytes[3] != 'L' ||
                starstruck_wraith_quarantine_record(token, first, bytes, sizeof(bytes),
                    &length) != STARSTRUCK_WRAITH_STORE_OK || length != sizeof(record) ||
                bytes[3] != 'Q' ||
                starstruck_wraith_quarantine_restore(token, second, restored,
                    sizeof(restored)) != STARSTRUCK_WRAITH_STORE_OK ||
                starstruck_vfs_slot(&starstruck_vfs_state, "/home/Downloads/worse.exe") <= 0 ||
                starstruck_wraith_quarantine_list(token, entries, 4U, &count) !=
                    STARSTRUCK_WRAITH_STORE_OK || count != 1U) {
                debug_write("STARSTRUCKOS: user data test could not use quarantine\r\n");
                return;
            }
            debug_write("STARSTRUCKOS: user data test quarantined two files and restored one\r\n");
        }
        /* A download WRAITH's own check must catch: the EICAR antivirus
         * test file (harmless; rust/wraith/src/builtin.rs). The desktop
         * task's first WRAITH poll moves it into quarantine. */
        {
            static const char eicar[] =
                "X5O!P%@AP[4\\PZX54(P^)7CC)7}$EICAR-STANDARD-ANTIVIRUS-TEST-FILE!$H+H*";

            if (!starstruck_vfs_create_file(&starstruck_vfs_state, STARSTRUCK_VFS_DOWNLOADS_PATH,
                    "eicar.com") ||
                !starstruck_vfs_write_file(&starstruck_vfs_state, "/home/Downloads/eicar.com",
                    eicar, sizeof(eicar) - 1U)) {
                debug_write("STARSTRUCKOS: user data test could not make a test download\r\n");
                return;
            }
        }
    }
    /* Then setup's own save, as when the owner presses Finish. */
    setup_test_finish();
}

/*
 * Reads sector 0 of one virtio-blk device, then resets it. If, and only if,
 * sector 0 carries the writable scratch signature, a second session writes a
 * test pattern to three sectors and reads it back, and a third writes a file
 * to its FAT16 volume (Rust re-checks the signature each time and refuses
 * read-only devices). Any other disk is left untouched. Under
 * QEMU both disks are disposable images created by `make test-uefi`.
 */
static void exercise_virtio_blk_device(
    const struct virtio_probe_function *function,
    const struct starstruck_virtio_probe_result *layout)
{
    uint8_t sector[512];
    uint64_t capacity = 0U;
    uint32_t detail = 0U;
    uint32_t status = 0U;
    size_t i;

    for (i = 0U; i < sizeof(sector); ++i)
        sector[i] = 0U;
    if (!run_virtio_blk_operation(function, layout, VIRTIO_BLK_READ_SECTOR0, sector, 0, 0,
            &capacity, &detail, &status))
        return;
    if (status != STARSTRUCK_VIRTIO_BLK_READ_OK) {
        report_virtio_blk_failure("read", status, detail);
        return;
    }
    debug_write("STARSTRUCKOS: virtio-blk sector 0 read; capacity sectors: ");
    debug_write_u64(capacity);
    if (sector_starts_with(sector, STARSTRUCK_USER_DATA_SIGNATURE,
            sizeof(STARSTRUCK_USER_DATA_SIGNATURE) - 1U)) {
        if (starstruck_live_mode()) {
            /* Live mode mounts nothing for writing: not even for loading. */
            debug_write("; user data disk left untouched in live mode; device reset\r\n");
            return;
        }
        debug_write("; user data disk signature verified; device reset\r\n");
        user_data_remember_disk(function, layout, sector);
        return;
    }
    if (sector_starts_with(
            sector, virtio_blk_scratch_signature, sizeof(virtio_blk_scratch_signature) - 1U)) {
        debug_write("; scratch signature verified; device reset\r\n");
        scan_virtio_blk_partitions(function, layout);
        for (i = 0U; i < sizeof(virtio_blk_file_targets) / sizeof(virtio_blk_file_targets[0]);
             ++i)
            read_virtio_blk_file(function, layout, &virtio_blk_file_targets[i]);
        return;
    }
    if (!sector_starts_with(
            sector, virtio_blk_writable_signature, sizeof(virtio_blk_writable_signature) - 1U)) {
        debug_write("; not a scratch disk; left untouched; device reset\r\n");
        return;
    }
    debug_write("; writable scratch signature verified; device reset\r\n");

    if (!run_virtio_blk_operation(function, layout, VIRTIO_BLK_SCRATCH_WRITE_CHECK, 0, 0, 0,
            &capacity, &detail, &status))
        return;
    if (status == STARSTRUCK_VIRTIO_BLK_LIVE_MODE) {
        /* Asked on purpose: the test disk proves Rust refuses on its own. */
        debug_write("STARSTRUCKOS: virtio-blk scratch write refused in live mode; "
                    "nothing written\r\n");
        write_virtio_blk_boot_file(function, layout);
        return;
    }
    if (status != STARSTRUCK_VIRTIO_BLK_READ_OK) {
        report_virtio_blk_failure("scratch write", status, detail);
        /* Still ask for the file write: Rust must refuse it on its own. */
        write_virtio_blk_boot_file(function, layout);
        return;
    }
    debug_write("STARSTRUCKOS: virtio-blk scratch sector ");
    debug_write_u64(VIRTIO_BLK_SCRATCH_TEST_SECTOR);
    debug_write(" written, flushed, read back and verified; block layer sectors ");
    debug_write_u64(VIRTIO_BLK_SCRATCH_TEST_SECTOR + 1U);
    debug_write("-");
    debug_write_u64(VIRTIO_BLK_SCRATCH_TEST_SECTOR + 2U);
    debug_write(" written, flushed and verified; device reset\r\n");
    write_virtio_blk_boot_file(function, layout);
}

static void exercise_virtio_blk_devices(const struct virtio_probe_summary *summary)
{
    uint32_t i;

    for (i = 0U; i < summary->virtio_block_devices && i < VIRTIO_BLK_MAX_DEVICES; ++i)
        exercise_virtio_blk_device(&summary->block_functions[i], &summary->block_layouts[i]);
}

/*
 * HD Audio start-up (docs/architecture/audio.md, steps 3 and 4). Maps the
 * register window, lends the controller one DMA page for its command rings
 * and one for samples, lets Rust list the jacks and play a quarter-second
 * test tone, and gives the pages back. The tone only plays through QEMU's
 * virtual codec: on a real sound card only "get" commands are sent and
 * nothing plays. On QEMU's codec the first output also stays on, with the
 * register window mapped and memory space on (bus mastering off), so the
 * menu's volume slider and mute switch set the card's volume. Any failure
 * means no sound.
 */
#define HDA_MMIO_SLOT 8U
#define HDA_REGISTER_PAGES 4U
#define HDA_DMA_PAGE (VIRTIO_BLK_DMA_WINDOW + 8U * STARSTRUCK_VMM_PAGE_SIZE)
#define HDA_SAMPLE_PAGE (VIRTIO_BLK_DMA_WINDOW + 9U * STARSTRUCK_VMM_PAGE_SIZE)
/* The startup theme's BDL page and 16-page ring (slots 10 to 31 stay free for other drivers). */
#define HDA_PLAYER_BDL_PAGE (VIRTIO_BLK_DMA_WINDOW + 32U * STARSTRUCK_VMM_PAGE_SIZE)
#define HDA_PLAYER_RING (VIRTIO_BLK_DMA_WINDOW + 33U * STARSTRUCK_VMM_PAGE_SIZE)

/* What the start-up left on, for the startup theme. */
static uint8_t starstruck_hda_kept_on;
/* Bus, device and function only: the scan's PCI access table lived on its stack. */
static uint8_t starstruck_hda_kept_bus;
static uint8_t starstruck_hda_kept_device;
static uint8_t starstruck_hda_kept_slot_function;
static uint32_t starstruck_hda_kept_command;
static struct starstruck_hda_player_config starstruck_startup_sound_config;
static struct starstruck_hda_player starstruck_startup_sound;

static void debug_write_hex_u32(uint32_t value)
{
    debug_write("0x");
    debug_write_hex_byte((uint8_t)(value >> 24U));
    debug_write_hex_byte((uint8_t)(value >> 16U));
    debug_write_hex_byte((uint8_t)(value >> 8U));
    debug_write_hex_byte((uint8_t)value);
}

static void report_hda_jacks(const struct starstruck_hda_report *report)
{
    uint32_t i;
    uint32_t outputs = 0U;
    uint32_t inputs = 0U;
    uint32_t count = report->endpoint_count;

    if (count > STARSTRUCK_HDA_MAX_ENDPOINTS)
        count = STARSTRUCK_HDA_MAX_ENDPOINTS;
    for (i = 0U; i < report->codecs_read && i < 4U; ++i) {
        debug_write("STARSTRUCKOS: HD Audio codec ");
        debug_write_u64(i);
        debug_write(": vendor ");
        debug_write_hex_u32(report->codec_vendor[i]);
        debug_write("\r\n");
    }
    for (i = 0U; i < count; ++i) {
        const struct starstruck_hda_endpoint *jack = &report->endpoints[i];
        char name[STARSTRUCK_HDA_ENDPOINT_NAME_MAX];
        uint32_t j;

        for (j = 0U; j < STARSTRUCK_HDA_ENDPOINT_NAME_MAX; ++j)
            name[j] = jack->name[j];
        name[STARSTRUCK_HDA_ENDPOINT_NAME_MAX - 1U] = '\0';
        if (jack->direction == STARSTRUCK_HDA_OUTPUT) {
            outputs += 1U;
            debug_write("STARSTRUCKOS: HD Audio output: ");
        } else {
            inputs += 1U;
            debug_write("STARSTRUCKOS: HD Audio input: ");
        }
        debug_write(name);
        debug_write(" (codec ");
        debug_write_u64(jack->codec);
        debug_write(", pin ");
        debug_write_u64(jack->node);
        debug_write(")\r\n");
    }
    debug_write("STARSTRUCKOS: HD Audio started; codecs: ");
    debug_write_u64(report->codecs_read);
    debug_write("; outputs: ");
    debug_write_u64(outputs);
    debug_write("; inputs: ");
    debug_write_u64(inputs);
    if (report->codecs_failed != 0U) {
        debug_write("; codecs that stopped answering: ");
        debug_write_u64(report->codecs_failed);
    }
    if (report->endpoints_dropped != 0U) {
        debug_write("; jacks not listed: ");
        debug_write_u64(report->endpoints_dropped);
    }
    if (report->live.status == STARSTRUCK_HDA_LIVE_ON)
        debug_write("; kept on for volume control\r\n");
    else
        debug_write("; back in reset\r\n");
}

static void report_hda_check(uint32_t status, const struct starstruck_hda_volume_check *check,
                             const char *passed, const char *failed)
{
    debug_write(status == STARSTRUCK_HDA_CHECK_OK ? passed : failed);
    if (status != STARSTRUCK_HDA_CHECK_OK) {
        debug_write_u64(status);
        debug_write("); full ");
    }
    debug_write_u64(check->full);
    debug_write(", half ");
    debug_write_u64(check->half);
    debug_write(", muted ");
    debug_write_u64(check->muted);
    debug_write("\r\n");
}

static void check_hda_volume(void)
{
    struct starstruck_hda_volume_check check;
    uint32_t status = starstruck_rust_hda_check_volume(&starstruck_audio_engine_state, &check);

    report_hda_check(status, &check, "STARSTRUCKOS: sound card volume follows the menu: full ",
                     "STARSTRUCKOS: sound card volume check failed (reason ");
    /* The driver page's "Restart driver" button: reset the card, reopen the jack. */
    status = starstruck_rust_hda_check_restart(&starstruck_audio_engine_state, &check);
    report_hda_check(status, &check, "STARSTRUCKOS: sound driver restart works: full ",
                     "STARSTRUCKOS: sound driver restart check failed (reason ");
}

static void report_hda_tone(const struct starstruck_hda_report *report)
{
    switch (report->tone_status) {
    case STARSTRUCK_HDA_TONE_NOT_ASKED:
        return;
    case STARSTRUCK_HDA_TONE_PLAYED:
        debug_write("STARSTRUCKOS: HD Audio test tone played: ");
        debug_write_u64(STARSTRUCK_HDA_TONE_HZ);
        debug_write(" Hz, ");
        debug_write_u64(report->tone_bytes);
        debug_write(" bytes from converter ");
        debug_write_u64(report->tone_converter);
        debug_write(" to pin ");
        debug_write_u64(report->tone_pin);
        debug_write(" in ");
        debug_write_u64(report->tone_ms);
        debug_write(" ms\r\n");
        return;
    case STARSTRUCK_HDA_TONE_SKIPPED_REAL_HARDWARE:
        debug_write("STARSTRUCKOS: HD Audio test tone skipped: real sound cards stay silent at start-up\r\n");
        return;
    default:
        debug_write("STARSTRUCKOS: HD Audio test tone not played (reason ");
        debug_write_u64(report->tone_status);
        debug_write("; ");
        debug_write_u64(report->tone_bytes);
        debug_write(" bytes in ");
        debug_write_u64(report->tone_ms);
        debug_write(" ms)\r\n");
        return;
    }
}

static void report_hda_mic(const struct starstruck_hda_report *report)
{
    const struct starstruck_hda_mic_check *mic = &report->mic;

    switch (mic->status) {
    case STARSTRUCK_HDA_MIC_NOT_ASKED:
        return;
    case STARSTRUCK_HDA_MIC_SKIPPED_REAL_HARDWARE:
        debug_write("STARSTRUCKOS: HD Audio microphone check skipped: real microphones stay off at start-up\r\n");
        return;
    case STARSTRUCK_HDA_MIC_RECORDED:
        debug_write("STARSTRUCKOS: HD Audio microphone check: recorded ");
        break;
    default:
        debug_write("STARSTRUCKOS: HD Audio microphone check failed (reason ");
        debug_write_u64(mic->status);
        debug_write("); recorded ");
        break;
    }
    debug_write_u64(mic->bytes);
    debug_write(" bytes from codec ");
    debug_write_u64(mic->codec);
    debug_write(" pin ");
    debug_write_u64(mic->pin);
    debug_write(" in ");
    debug_write_u64(mic->ms);
    debug_write(" ms; ");
    debug_write(mic->wiped ? "recording wiped" : "recording not wiped");
    debug_write(", microphone off\r\n");
}

static void start_hda_controller(const struct virtio_probe_summary *summary)
{
    const struct virtio_probe_function *function = &summary->hda_function;
    struct virtio_mmio_mapping registers;
    struct starstruck_hda_mmio mmio;
    struct starstruck_hda_report report;
    uint32_t command_status;
    uint32_t original_command;
    uint32_t pci_ids;
    uint32_t listed;
    uint32_t status;
    uint32_t keep_on;
    uint32_t i;

    if (!summary->hda_have_first)
        return;
    registers.physical_page = summary->hda_register_base;
    registers.virtual_base = STARSTRUCK_VMM_MMIO_WINDOW_BASE +
        (uint64_t)HDA_MMIO_SLOT * VIRTIO_BLK_MMIO_SLOT_SIZE;
    registers.pages = 0U;
    for (i = 0U; i < HDA_REGISTER_PAGES; ++i) {
        if (!starstruck_vmm_map_mmio_page(&starstruck_virtual_memory, &starstruck_physical_memory,
                registers.physical_page + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE,
                registers.virtual_base + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE)) {
            unmap_virtio_region(&registers);
            debug_write("STARSTRUCKOS: HD Audio registers could not be mapped; sound stays off\r\n");
            return;
        }
        registers.pages = i + 1U;
    }

    mmio.registers = registers.virtual_base;
    mmio.dma_virtual = HDA_DMA_PAGE;
    /* The test tone and the microphone check run only in the QEMU test
     * run; a normal boot never opens the microphone. */
    mmio.options = STARSTRUCK_HDA_OPTION_KEEP_ON;
    if (starstruck_rust_qemu_self_test_requested()) {
        mmio.options |= STARSTRUCK_HDA_OPTION_TEST_TONE | STARSTRUCK_HDA_OPTION_MIC_CHECK;
        debug_write("STARSTRUCKOS: QEMU test run: HD Audio boot self-checks on (test tone, microphone check)\r\n");
    } else {
        debug_write("STARSTRUCKOS: HD Audio boot self-checks off: no test tone; microphone not opened\r\n");
    }
    mmio.reserved = 0U;
    if (!starstruck_vmm_alloc_zeroed_page_at(&starstruck_virtual_memory,
            &starstruck_physical_memory, mmio.dma_virtual, &mmio.dma_physical)) {
        unmap_virtio_region(&registers);
        debug_write("STARSTRUCKOS: HD Audio has no DMA page; sound stays off\r\n");
        return;
    }
    /* No sample page only means no test tone. */
    mmio.sample_virtual = HDA_SAMPLE_PAGE;
    if (!starstruck_vmm_alloc_zeroed_page_at(&starstruck_virtual_memory,
            &starstruck_physical_memory, mmio.sample_virtual, &mmio.sample_physical)) {
        mmio.sample_virtual = 0U;
        mmio.sample_physical = 0U;
    }

    if (!starstruck_pci_read(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET, &command_status))
        kernel_panic("unable to read HD Audio PCI command register");
    original_command = command_status & 0xFFFFU;
    /* The upper half is the status register (write-1-to-clear): write zeros. */
    if (!starstruck_pci_write(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET,
            original_command | PCI_COMMAND_MEMORY_SPACE | PCI_COMMAND_BUS_MASTER |
                PCI_COMMAND_INTX_DISABLE))
        kernel_panic("unable to enable HD Audio bus mastering");

    /* Vendor in the low half, device in the high half; shown in the menu. */
    if (!starstruck_pci_read(function->io, function->bus, function->device, function->function,
            0U, &pci_ids))
        kernel_panic("unable to read HD Audio PCI ids");

    for (i = 0U; i < sizeof(report); ++i)
        ((uint8_t *)&report)[i] = 0U;
    status = starstruck_rust_hda_start_and_list(&mmio, &report);
    keep_on = status == STARSTRUCK_HDA_START_OK &&
        report.live.status == STARSTRUCK_HDA_LIVE_ON;

    /*
     * Bus mastering off again, whatever happened: the controller can no
     * longer DMA. With an output kept on, its registers stay reachable.
     */
    if (!starstruck_pci_write(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET,
            keep_on ? (original_command | PCI_COMMAND_MEMORY_SPACE | PCI_COMMAND_INTX_DISABLE) &
                    ~(uint32_t)PCI_COMMAND_BUS_MASTER
                    : original_command))
        kernel_panic("unable to restore HD Audio PCI command register");

    if (status == STARSTRUCK_HDA_START_STOP_FAILED) {
        /* DMA ignored stop; keep both pages out of circulation. */
        debug_write("STARSTRUCKOS: HD Audio DMA did not stop; DMA pages withheld; sound stays off\r\n");
    } else {
        if (!starstruck_vmm_free_page_at(&starstruck_virtual_memory,
                &starstruck_physical_memory, mmio.dma_physical, mmio.dma_virtual))
            kernel_panic("unable to release HD Audio DMA page");
        if (mmio.sample_virtual != 0U &&
            !starstruck_vmm_free_page_at(&starstruck_virtual_memory,
                &starstruck_physical_memory, mmio.sample_physical, mmio.sample_virtual))
            kernel_panic("unable to release HD Audio sample page");
    }
    /* Kept on: the window stays mapped for the rest of the run (slot 8 is HD Audio's). */
    if (!keep_on)
        unmap_virtio_region(&registers);
    if (keep_on) {
        starstruck_hda_kept_on = 1U;
        starstruck_hda_kept_bus = function->bus;
        starstruck_hda_kept_device = function->device;
        starstruck_hda_kept_slot_function = function->function;
        starstruck_hda_kept_command = (original_command | PCI_COMMAND_MEMORY_SPACE |
            PCI_COMMAND_INTX_DISABLE) & ~(uint32_t)PCI_COMMAND_BUS_MASTER;
        for (i = 0U; i < sizeof(starstruck_startup_sound_config); ++i)
            ((uint8_t *)&starstruck_startup_sound_config)[i] = 0U;
        starstruck_startup_sound_config.registers = registers.virtual_base;
        starstruck_startup_sound_config.codec = report.live.amp.codec;
        starstruck_startup_sound_config.converter = report.live.converter;
        starstruck_startup_sound_config.input_streams = report.input_streams;
        starstruck_startup_sound_config.output_streams = report.output_streams;
    }

    (void)starstruck_device_list_bind(&starstruck_device_list_state, function->bus,
        function->device, function->function, "HD AUDIO",
        status != STARSTRUCK_HDA_START_OK ? STARSTRUCK_DEVICE_ERROR
        : keep_on ? STARSTRUCK_DEVICE_RUNNING : STARSTRUCK_DEVICE_READY);
    if (status == STARSTRUCK_HDA_START_OK) {
        report_hda_jacks(&report);
        report_hda_tone(&report);
        report_hda_mic(&report);
        listed = starstruck_rust_hda_add_to_engine(&starstruck_audio_engine_state, &report,
            (uint16_t)(pci_ids & 0xFFFFU), (uint16_t)(pci_ids >> 16),
            keep_on ? registers.virtual_base : 0U);
        debug_write("STARSTRUCKOS: sound menu lists HD Audio jacks: ");
        debug_write_u64(listed);
        debug_write("\r\n");
        if (keep_on)
            check_hda_volume();
    } else if (status != STARSTRUCK_HDA_START_STOP_FAILED) {
        debug_write("STARSTRUCKOS: HD Audio start-up stopped (error ");
        debug_write_u64(status);
        debug_write("); sound stays off\r\n");
    }
}

/*
 * USB start-up (docs/architecture/usb.md, step 2). The register window is
 * mapped into its own slot (the size comes from the capability registers;
 * the BAR is never sized), six zeroed DMA pages are lent, and bus mastering
 * is turned on with the PCI interrupt line masked: the driver polls. When a
 * keyboard or mouse is kept the controller keeps running with the pages it
 * uses; every other page is given back. Anything failing means no USB input
 * and one log line.
 */
#define XHCI_MMIO_SLOT 10U
#define XHCI_MMIO_MAX_BYTES 0x10000U
#define XHCI_DMA_FIRST_PAGE 16U

static const char *usb_speed_words(uint8_t speed)
{
    static const char *const words[] = { "unknown speed", "full speed", "low speed",
                                         "high speed", "SuperSpeed" };

    return speed < sizeof(words) / sizeof(words[0]) ? words[speed] : "SuperSpeed";
}

static const char *usb_kind_word(uint8_t kind)
{
    static const char *const words[] = { "device", "keyboard", "mouse", "keyboard and mouse",
                                         "hub", "storage", "input device", "audio" };

    return kind < sizeof(words) / sizeof(words[0]) ? words[kind] : "device";
}

static uint8_t usb_kind_category(uint8_t kind)
{
    switch (kind) {
    case STARSTRUCK_USB_KIND_KEYBOARD:
    case STARSTRUCK_USB_KIND_MOUSE:
    case STARSTRUCK_USB_KIND_KEYBOARD_AND_MOUSE:
    case STARSTRUCK_USB_KIND_INPUT_OTHER:
        return STARSTRUCK_DEVICE_INPUT;
    case STARSTRUCK_USB_KIND_STORAGE:
        return STARSTRUCK_DEVICE_STORAGE;
    case STARSTRUCK_USB_KIND_AUDIO:
        return STARSTRUCK_DEVICE_AUDIO;
    default:
        return STARSTRUCK_DEVICE_USB;
    }
}

static void debug_write_hex_u16(uint16_t value)
{
    debug_write_hex_byte((uint8_t)(value >> 8));
    debug_write_hex_byte((uint8_t)value);
}

static void report_usb_devices(const struct starstruck_usb_report *report)
{
    uint32_t i;

    for (i = 0U; i < report->listed && i < STARSTRUCK_USB_MAX_LISTED; ++i) {
        const struct starstruck_usb_report_device *device = &report->devices[i];
        char name[STARSTRUCK_USB_NAME_MAX];
        uint32_t j;

        for (j = 0U; j < STARSTRUCK_USB_NAME_MAX; ++j)
            name[j] = device->name[j];
        name[STARSTRUCK_USB_NAME_MAX - 1U] = '\0';
        debug_write("STARSTRUCKOS: USB port ");
        debug_write_u64(device->port);
        debug_write(": ");
        debug_write(usb_kind_word(device->kind));
        debug_write(" | ");
        debug_write(name);
        debug_write(" | ");
        debug_write_hex_u16(device->vendor_id);
        debug_write(":");
        debug_write_hex_u16(device->product_id);
        debug_write(" | ");
        debug_write(usb_speed_words(device->speed));
        debug_write(" | ");
        debug_write(device_state_word(device->state));
        debug_write("\r\n");
        (void)starstruck_device_list_add_usb(&starstruck_device_list_state,
            usb_kind_category(device->kind), device->port, device->vendor_id,
            device->product_id, device->class_code, name,
            device->state == STARSTRUCK_DEVICE_NO_DRIVER ? ""
            : device->kind == STARSTRUCK_USB_KIND_STORAGE ? "USB STORAGE" : "USB HID",
            device->state);
    }
}

static void start_xhci_controller(const struct virtio_probe_summary *summary)
{
    const struct virtio_probe_function *function = &summary->xhci_function;
    struct virtio_mmio_mapping registers;
    struct starstruck_usb_mmio mmio;
    struct starstruck_usb_report report;
    uint32_t command_status;
    uint32_t original_command;
    uint32_t bytes;
    uint32_t pages;
    uint32_t status;
    uint32_t kept;
    uint32_t i;

    if (!summary->xhci_have_first)
        return;
    registers.physical_page = summary->xhci_register_base;
    registers.virtual_base = STARSTRUCK_VMM_MMIO_WINDOW_BASE +
        (uint64_t)XHCI_MMIO_SLOT * VIRTIO_BLK_MMIO_SLOT_SIZE;
    registers.pages = 0U;
    if (!starstruck_vmm_map_mmio_page(&starstruck_virtual_memory, &starstruck_physical_memory,
            registers.physical_page, registers.virtual_base)) {
        debug_write("STARSTRUCKOS: USB controller registers could not be mapped; USB stays off\r\n");
        return;
    }
    registers.pages = 1U;
    bytes = starstruck_rust_xhci_register_bytes(registers.virtual_base, XHCI_MMIO_MAX_BYTES);
    pages = (bytes + (uint32_t)STARSTRUCK_VMM_PAGE_SIZE - 1U) / (uint32_t)STARSTRUCK_VMM_PAGE_SIZE;
    for (i = 1U; i < pages; ++i) {
        if (!starstruck_vmm_map_mmio_page(&starstruck_virtual_memory, &starstruck_physical_memory,
                registers.physical_page + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE,
                registers.virtual_base + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE)) {
            unmap_virtio_region(&registers);
            debug_write("STARSTRUCKOS: USB controller registers could not be mapped; USB stays off\r\n");
            return;
        }
        registers.pages = i + 1U;
    }

    for (i = 0U; i < sizeof(mmio); ++i)
        ((uint8_t *)&mmio)[i] = 0U;
    mmio.registers = registers.virtual_base;
    mmio.register_bytes = registers.pages * (uint32_t)STARSTRUCK_VMM_PAGE_SIZE;
    for (i = 0U; i < STARSTRUCK_USB_MAX_PAGES; ++i) {
        mmio.page_virtual[i] = VIRTIO_BLK_DMA_WINDOW +
            (uint64_t)(XHCI_DMA_FIRST_PAGE + i) * STARSTRUCK_VMM_PAGE_SIZE;
        if (!starstruck_vmm_alloc_zeroed_page_at(&starstruck_virtual_memory,
                &starstruck_physical_memory, mmio.page_virtual[i], &mmio.page_physical[i]))
            break;
        mmio.page_count = i + 1U;
    }

    if (!starstruck_pci_read(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET, &command_status))
        kernel_panic("unable to read USB controller PCI command register");
    original_command = command_status & 0xFFFFU;
    /* The upper half is the status register (write-1-to-clear): write zeros. */
    if (!starstruck_pci_write(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET,
            original_command | PCI_COMMAND_MEMORY_SPACE | PCI_COMMAND_BUS_MASTER |
                PCI_COMMAND_INTX_DISABLE))
        kernel_panic("unable to enable USB controller bus mastering");

    for (i = 0U; i < sizeof(report); ++i)
        ((uint8_t *)&report)[i] = 0U;
    status = starstruck_rust_usb_start(&mmio, &report);

    /* Not running: bus mastering off again, so it can no longer DMA. */
    if (report.running == 0U &&
        !starstruck_pci_write(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET, original_command))
        kernel_panic("unable to restore USB controller PCI command register");
    kept = report.pages_used < mmio.page_count ? report.pages_used : mmio.page_count;
    for (i = kept; i < mmio.page_count; ++i) {
        if (!starstruck_vmm_free_page_at(&starstruck_virtual_memory, &starstruck_physical_memory,
                mmio.page_physical[i], mmio.page_virtual[i]))
            kernel_panic("unable to release USB DMA page");
    }
    /* Running: the window stays mapped for the rest of the run (slot 10 is USB's). */
    if (report.running == 0U && kept == 0U)
        unmap_virtio_region(&registers);
    if (kept != 0U && report.running == 0U)
        debug_write("STARSTRUCKOS: USB controller did not stop; its pages are withheld\r\n");

    (void)starstruck_device_list_bind(&starstruck_device_list_state, function->bus,
        function->device, function->function, "XHCI",
        status != STARSTRUCK_USB_START_OK ? STARSTRUCK_DEVICE_ERROR
        : report.running != 0U ? STARSTRUCK_DEVICE_RUNNING : STARSTRUCK_DEVICE_READY);
    if (status != STARSTRUCK_USB_START_OK) {
        debug_write("STARSTRUCKOS: USB controller start-up stopped (error ");
        debug_write_u64(status);
        debug_write("); USB stays off\r\n");
        return;
    }
    starstruck_usb_running = report.running;
    starstruck_usb_log_input = (uint8_t)(report.running != 0U &&
        starstruck_rust_qemu_self_test_requested() != 0);
    debug_write("STARSTRUCKOS: USB controller started: xHCI ");
    debug_write_u64(report.version >> 8);
    debug_write(".");
    debug_write_u64((report.version >> 4) & 0xFU);
    debug_write("; ports ");
    debug_write_u64(report.max_ports);
    debug_write("; devices found ");
    debug_write_u64(report.connected);
    debug_write("; keyboards and mice ");
    debug_write_u64(report.hid_devices);
    if (report.boot_stick_port != 0U)
        debug_write("; live boot stick 1");
    debug_write("; failed ");
    debug_write_u64(report.failed_ports);
    if (report.failed_ports != 0U) {
        debug_write(" (last error ");
        debug_write_u64(report.detail);
        debug_write(")");
    }
    debug_write("; RAM ");
    debug_write_u64((uint64_t)kept * 4U);
    debug_write(" KiB");
    if (report.firmware_handoff != 0U)
        debug_write("; taken over from the firmware");
    debug_write("\r\n");
    report_usb_devices(&report);
    if (report.boot_stick_port != 0U) {
        debug_write("STARSTRUCKOS: live mode: boot medium is the USB stick on port ");
        debug_write_u64(report.boot_stick_port);
        debug_write("; read-only; watched for removal\r\n");
    }
}

/*
 * The live disc's DVD drive (docs/architecture/live-image.md, stage L4),
 * live mode only: the AHCI registers (BAR5, at most two pages) are mapped
 * into their own slot, one zeroed page is lent, and bus mastering is on
 * with the PCI interrupt line masked. When the live disc is found the
 * drive keeps running and the idle loop polls it; otherwise everything is
 * given back. A normal boot does none of this.
 */
#define AHCI_MMIO_SLOT 11U
#define AHCI_DMA_PAGE (VIRTIO_BLK_DMA_WINDOW + 24U * STARSTRUCK_VMM_PAGE_SIZE)

static void start_live_dvd_drive(const struct virtio_probe_summary *summary)
{
    const struct virtio_probe_function *function = &summary->ahci_function;
    struct virtio_mmio_mapping registers;
    struct starstruck_dvd_mmio mmio;
    struct starstruck_dvd_report report = {0U, 0U, 0U, 0U};
    uint32_t command_status;
    uint32_t original_command;
    uint32_t i;

    if (!starstruck_live_mode() || !summary->ahci_have_first)
        return;
    registers.physical_page = summary->ahci_register_base;
    registers.virtual_base = STARSTRUCK_VMM_MMIO_WINDOW_BASE +
        (uint64_t)AHCI_MMIO_SLOT * VIRTIO_BLK_MMIO_SLOT_SIZE;
    registers.pages = 0U;
    for (i = 0U; i < 2U; ++i) {
        if (!starstruck_vmm_map_mmio_page(&starstruck_virtual_memory, &starstruck_physical_memory,
                registers.physical_page + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE,
                registers.virtual_base + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE))
            break;
        registers.pages = i + 1U;
    }
    if (registers.pages == 0U) {
        debug_write("STARSTRUCKOS: live mode: SATA registers could not be mapped; DVD not watched\r\n");
        return;
    }
    for (i = 0U; i < sizeof(mmio); ++i)
        ((uint8_t *)&mmio)[i] = 0U;
    mmio.registers = registers.virtual_base;
    mmio.register_bytes = registers.pages * (uint32_t)STARSTRUCK_VMM_PAGE_SIZE;
    mmio.page_virtual = AHCI_DMA_PAGE;
    if (!starstruck_vmm_alloc_zeroed_page_at(&starstruck_virtual_memory,
            &starstruck_physical_memory, mmio.page_virtual, &mmio.page_physical)) {
        unmap_virtio_region(&registers);
        debug_write("STARSTRUCKOS: live mode: no page for the DVD drive; DVD not watched\r\n");
        return;
    }
    if (!starstruck_pci_read(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET, &command_status))
        kernel_panic("unable to read SATA controller PCI command register");
    original_command = command_status & 0xFFFFU;
    if (!starstruck_pci_write(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET,
            original_command | PCI_COMMAND_MEMORY_SPACE | PCI_COMMAND_BUS_MASTER |
                PCI_COMMAND_INTX_DISABLE))
        kernel_panic("unable to enable SATA controller bus mastering");

    starstruck_dvd_running = (uint8_t)(starstruck_rust_dvd_start(&mmio, &report) != 0U);
    debug_write("STARSTRUCKOS: live mode: SATA ports ");
    debug_write_u64(report.ports);
    debug_write("; DVD drives ");
    debug_write_u64(report.drives);
    debug_write("\r\n");
    if (starstruck_dvd_running != 0U) {
        (void)starstruck_device_list_bind(&starstruck_device_list_state, function->bus,
            function->device, function->function, "AHCI DVD", STARSTRUCK_DEVICE_RUNNING);
        debug_write("STARSTRUCKOS: live mode: boot medium is the DVD drive on SATA port ");
        debug_write_u64(report.port);
        debug_write("; read-only; watched for removal; RAM 4 KiB\r\n");
        return;
    }
    if (!starstruck_pci_write(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET, original_command))
        kernel_panic("unable to restore SATA controller PCI command register");
    if (!starstruck_vmm_free_page_at(&starstruck_virtual_memory, &starstruck_physical_memory,
            mmio.page_physical, mmio.page_virtual))
        kernel_panic("unable to release DVD DMA page");
    unmap_virtio_region(&registers);
}

/*
 * The startup theme (docs/architecture/audio.md, step 8): once the desktop
 * is first idle, the theme built into the kernel plays on the output the
 * start-up kept on. Only QEMU's virtual codec keeps one on, so real sound
 * cards stay silent. It borrows 17 pages (68 KiB: the BDL and a 16-page
 * ring) and bus mastering, and gives both back when the theme ends or
 * anything fails. The microphone is never touched.
 */
static void free_startup_sound_pages(uint32_t ring_pages)
{
    struct starstruck_hda_player_config *config = &starstruck_startup_sound_config;
    uint32_t i;

    for (i = 0U; i < ring_pages; ++i) {
        if (!starstruck_vmm_free_page_at(&starstruck_virtual_memory, &starstruck_physical_memory,
                config->ring_physical[i], config->ring_virtual + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE))
            kernel_panic("unable to release startup sound page");
    }
    if (!starstruck_vmm_free_page_at(&starstruck_virtual_memory, &starstruck_physical_memory,
            config->bdl_physical, config->bdl_virtual))
        kernel_panic("unable to release startup sound BDL page");
}

static int set_hda_bus_master(uint32_t on)
{
    const struct starstruck_pci_io io = starstruck_pci_native_io();

    return starstruck_pci_write(&io, starstruck_hda_kept_bus, starstruck_hda_kept_device,
        starstruck_hda_kept_slot_function, PCI_COMMAND_OFFSET,
        on ? starstruck_hda_kept_command | PCI_COMMAND_BUS_MASTER : starstruck_hda_kept_command);
}

static void finish_startup_sound(void)
{
    const struct starstruck_hda_player *player = &starstruck_startup_sound;

    starstruck_startup_sound_active = 0U;
    /* The controller can no longer DMA, whatever happened. */
    if (!set_hda_bus_master(0U))
        kernel_panic("unable to turn HD Audio bus mastering off");
    if (player->reason == STARSTRUCK_HDA_PLAYER_REASON_STOP_FAILED) {
        debug_write("STARSTRUCKOS: startup sound stream did not stop; its pages are withheld\r\n");
        return;
    }
    free_startup_sound_pages(STARSTRUCK_HDA_PLAYER_RING_PAGES);
    if (player->status == STARSTRUCK_HDA_PLAYER_FINISHED) {
        debug_write("STARSTRUCKOS: startup sound finished: ");
        debug_write_u64(player->frames_written);
        debug_write(" frames in ");
        debug_write_u64(player->ms);
        debug_write(" ms; underruns: ");
        debug_write_u64(player->underruns);
        debug_write("; stream stopped, 68 KiB freed, microphone untouched\r\n");
    } else {
        debug_write("STARSTRUCKOS: startup sound stopped early (reason ");
        debug_write_u64(player->reason);
        debug_write(") after ");
        debug_write_u64(player->frames_written);
        debug_write(" frames; 68 KiB freed\r\n");
    }
}

static void start_startup_sound(void)
{
    struct starstruck_hda_player_config *config = &starstruck_startup_sound_config;
    uint32_t status;
    uint32_t i;

    if (!starstruck_hda_kept_on) {
        debug_write("STARSTRUCKOS: startup sound skipped: no sound output to play it on\r\n");
        return;
    }
    config->bdl_virtual = HDA_PLAYER_BDL_PAGE;
    config->ring_virtual = HDA_PLAYER_RING;
    if (!starstruck_vmm_alloc_zeroed_page_at(&starstruck_virtual_memory,
            &starstruck_physical_memory, config->bdl_virtual, &config->bdl_physical)) {
        debug_write("STARSTRUCKOS: startup sound skipped: no memory\r\n");
        return;
    }
    for (i = 0U; i < STARSTRUCK_HDA_PLAYER_RING_PAGES; ++i) {
        if (!starstruck_vmm_alloc_zeroed_page_at(&starstruck_virtual_memory,
                &starstruck_physical_memory,
                config->ring_virtual + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE,
                &config->ring_physical[i])) {
            free_startup_sound_pages(i);
            debug_write("STARSTRUCKOS: startup sound skipped: no memory\r\n");
            return;
        }
    }
    if (!set_hda_bus_master(1U)) {
        free_startup_sound_pages(STARSTRUCK_HDA_PLAYER_RING_PAGES);
        debug_write("STARSTRUCKOS: startup sound skipped: bus mastering refused\r\n");
        return;
    }
    status = starstruck_rust_hda_player_start(&starstruck_startup_sound, config,
        &starstruck_audio_engine_state, starstruck_timer_ticks * 10U);
    if (status != STARSTRUCK_HDA_PLAYER_PLAYING) {
        finish_startup_sound();
        return;
    }
    starstruck_startup_sound_active = 1U;
    debug_write("STARSTRUCKOS: startup sound playing: ");
    debug_write_u64(starstruck_startup_sound.total_frames);
    debug_write(" frames at 48000 Hz on codec ");
    debug_write_u64(config->codec);
    debug_write(" converter ");
    debug_write_u64(config->converter);
    debug_write(" from a 64 KiB ring\r\n");
}

static void pump_startup_sound(void)
{
    if (starstruck_rust_hda_player_pump(&starstruck_startup_sound,
            &starstruck_audio_engine_state, starstruck_timer_ticks * 10U) !=
        STARSTRUCK_HDA_PLAYER_PLAYING)
        finish_startup_sound();
}

/*
 * Read-only PCI scan. It reads vendor, class and capability registers only:
 * no command-register writes, no BAR sizing, no bus mastering and no device
 * initialization. After the scan, the virtio-blk smoke tests run on at most
 * two virtio-blk devices; only a disk signed as a writable scratch disk is
 * ever written.
 */
/*
 * The desktop's screen on virtio-gpu (docs/architecture/display-driver.md).
 *
 * When QEMU has a virtio-gpu card, the screen renderer stops writing to the
 * GOP framebuffer and writes to a frame in RAM that the card shows instead;
 * screen_show() then tells the card which rectangle changed. The desktop
 * still draws into its back buffer and copies finished rows to the screen
 * renderer exactly as before, so nothing above this layer changes. Without a
 * card, or if anything fails, the GOP framebuffer stays (or becomes again)
 * the screen.
 *
 * Cost: one frame of RAM (width * height * 4, about 4 MiB at 1280 x 800),
 * only on machines that have the card.
 */
#define VIRTIO_GPU_BACKING_BASE 0x0000620000000000ULL
/* The screen keeps its register windows mapped, so it uses its own slots
 * (virtio-blk sessions use 0-2, HD Audio 8). */
#define VIRTIO_GPU_SCREEN_SLOT 3U

struct virtio_gpu_screen {
    struct virtio_probe_function function;
    struct virtio_mmio_mapping common_map;
    struct virtio_mmio_mapping notify_map;
    struct virtio_mmio_mapping device_map;
    struct starstruck_virtio_dma_page queue_page;
    struct starstruck_virtio_dma_page command_page;
    uint64_t frame_physical;
    uint64_t frame_pages;
    uint32_t original_command;
};

static struct virtio_gpu_screen starstruck_gpu_screen;

static void unmap_virtio_gpu_backing(uint64_t physical_base, uint64_t pages)
{
    uint64_t i = pages;

    while (i > 0U) {
        --i;
        if (!starstruck_vmm_unmap_page(&starstruck_virtual_memory, &starstruck_physical_memory,
                physical_base + i * STARSTRUCK_VMM_PAGE_SIZE,
                VIRTIO_GPU_BACKING_BASE + i * STARSTRUCK_VMM_PAGE_SIZE))
            kernel_panic("unable to unmap virtio-gpu frame");
    }
}

static int map_virtio_gpu_backing(uint64_t pages, uint64_t *physical_out)
{
    uint64_t physical_base;
    uint64_t i;

    if (!starstruck_pmm_alloc_contiguous(&starstruck_physical_memory, pages, &physical_base))
        return 0;
    for (i = 0U; i < pages; ++i) {
        if (!starstruck_vmm_map_page(&starstruck_virtual_memory, &starstruck_physical_memory,
                physical_base + i * STARSTRUCK_VMM_PAGE_SIZE,
                VIRTIO_GPU_BACKING_BASE + i * STARSTRUCK_VMM_PAGE_SIZE)) {
            unmap_virtio_gpu_backing(physical_base, i);
            if (!starstruck_pmm_free_contiguous(&starstruck_physical_memory, physical_base, pages))
                kernel_panic("unable to release virtio-gpu frame");
            return 0;
        }
    }
    *physical_out = physical_base;
    return 1;
}

/* Copy every visible pixel between two renderers of the same size. */
static void screen_copy_all(struct starstruck_renderer2d *to, const struct starstruck_renderer2d *from)
{
    uint32_t row, column;

    for (row = 0U; row < from->info->height; ++row)
        for (column = 0U; column < from->info->width; ++column)
            to->pixels[(uint64_t)row * to->info->pixels_per_scanline + column] =
                from->pixels[(uint64_t)row * from->info->pixels_per_scanline + column];
}

/*
 * Give back what the screen holds: bus mastering off, then the pages, frame
 * and register windows. Only after the card was reset (or never started).
 */
static void virtio_gpu_screen_release(struct virtio_gpu_screen *screen, int reset_ok)
{
    struct virtio_probe_function *function = &screen->function;

    if (!starstruck_pci_write(function->io, function->bus, function->device, function->function,
            PCI_COMMAND_OFFSET, screen->original_command))
        kernel_panic("unable to restore virtio-gpu PCI command register");
    if (!reset_ok) {
        /* The card ignored reset and may still read this memory. */
        debug_write("STARSTRUCKOS: virtio-gpu reset failed; frame and DMA pages withheld\r\n");
    } else {
        if (!starstruck_vmm_free_page_at(&starstruck_virtual_memory, &starstruck_physical_memory,
                screen->command_page.phys, screen->command_page.virt) ||
            !starstruck_vmm_free_page_at(&starstruck_virtual_memory, &starstruck_physical_memory,
                screen->queue_page.phys, screen->queue_page.virt))
            kernel_panic("unable to release virtio-gpu DMA pages");
        unmap_virtio_gpu_backing(screen->frame_physical, screen->frame_pages);
        if (!starstruck_pmm_free_contiguous(
                &starstruck_physical_memory, screen->frame_physical, screen->frame_pages))
            kernel_panic("unable to release virtio-gpu frame");
    }
    unmap_virtio_region(&screen->device_map);
    unmap_virtio_region(&screen->notify_map);
    unmap_virtio_region(&screen->common_map);
}

/* Put the screen back on the GOP framebuffer after a card failure. */
static void screen_fall_back_to_gop(uint32_t status, uint32_t detail)
{
    struct starstruck_renderer2d frame = starstruck_desktop_renderer;
    uint32_t close_detail = 0U;
    uint32_t closed;

    starstruck_screen_on_virtio_gpu = 0U;
    if (!starstruck_renderer2d_init(&starstruck_desktop_renderer,
            (volatile void *)(uintptr_t)starstruck_screen_gop_base,
            starstruck_screen_gop_bytes, frame.info))
        kernel_panic("unable to return the screen to the GOP framebuffer");
    screen_copy_all(&starstruck_desktop_renderer, &frame);
    closed = starstruck_rust_virtio_gpu_screen_close(&close_detail);
    debug_write("STARSTRUCKOS: virtio-gpu screen failed (status ");
    debug_write_u64(status);
    debug_write(", detail ");
    debug_write_u64(detail);
    debug_write("); display back on the GOP framebuffer\r\n");
    virtio_gpu_screen_release(&starstruck_gpu_screen,
        closed == STARSTRUCK_VIRTIO_GPU_SCREEN_OK);
}

static void screen_show(int64_t x, int64_t y, uint64_t width, uint64_t height)
{
    const struct starstruck_framebuffer_info *info = starstruck_desktop_renderer.info;
    int64_t right, bottom;
    uint32_t detail = 0U;
    uint32_t status;

    if (starstruck_screen_on_virtio_gpu == 0U || info == 0)
        return;
    right = x + (int64_t)width;
    bottom = y + (int64_t)height;
    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;
    if (right > (int64_t)info->width)
        right = (int64_t)info->width;
    if (bottom > (int64_t)info->height)
        bottom = (int64_t)info->height;
    if (right <= x || bottom <= y)
        return;
    status = starstruck_rust_virtio_gpu_screen_flush((uint32_t)x, (uint32_t)y,
        (uint32_t)(right - x), (uint32_t)(bottom - y), &detail);
    if (status != STARSTRUCK_VIRTIO_GPU_SCREEN_OK)
        screen_fall_back_to_gop(status, detail);
}

static void screen_show_all(void)
{
    if (starstruck_desktop_renderer.info != 0)
        screen_show(0, 0, starstruck_desktop_renderer.info->width,
            starstruck_desktop_renderer.info->height);
}

/*
 * Move the screen onto the first virtio-gpu card, at the size the GOP
 * framebuffer already has, so the desktop's layout does not change.
 */
static void move_screen_to_virtio_gpu(const struct virtio_probe_summary *summary)
{
    struct virtio_gpu_screen *screen = &starstruck_gpu_screen;
    const struct starstruck_virtio_probe_result *layout = &summary->gpu_layout;
    const struct starstruck_framebuffer_info *info = starstruck_desktop_renderer.info;
    struct starstruck_renderer2d frame;
    struct starstruck_virtio_blk_mmio mmio;
    struct starstruck_virtio_gpu_backing backing;
    uint64_t frame_bytes;
    uint32_t command_status;
    uint32_t detail = 0U;
    uint32_t status;

    if (!summary->gpu_have_first)
        return;
    if (starstruck_renderer_ready == 0U || info == 0 ||
        info->pixel_format != STARSTRUCK_PIXEL_FORMAT_BGRX8 ||
        info->pixels_per_scanline != info->width) {
        debug_write("STARSTRUCKOS: virtio-gpu not used; the screen's layout does not match the card\r\n");
        return;
    }
    screen->function = summary->gpu_function;
    if (!map_virtio_region(&screen->function, &layout->common, VIRTIO_GPU_SCREEN_SLOT,
            &screen->common_map, &mmio.common)) {
        debug_write("STARSTRUCKOS: virtio-gpu not used; common window unusable\r\n");
        return;
    }
    if (!map_virtio_region(&screen->function, &layout->notify, VIRTIO_GPU_SCREEN_SLOT + 1U,
            &screen->notify_map, &mmio.notify)) {
        unmap_virtio_region(&screen->common_map);
        debug_write("STARSTRUCKOS: virtio-gpu not used; notify window unusable\r\n");
        return;
    }
    if (!map_virtio_region(&screen->function, &layout->device, VIRTIO_GPU_SCREEN_SLOT + 2U,
            &screen->device_map, &mmio.device)) {
        unmap_virtio_region(&screen->notify_map);
        unmap_virtio_region(&screen->common_map);
        debug_write("STARSTRUCKOS: virtio-gpu not used; device window unusable\r\n");
        return;
    }
    mmio.common_length = layout->common.length;
    mmio.notify_length = layout->notify.length;
    mmio.device_length = layout->device.length;
    mmio.notify_offset_multiplier = layout->notify_offset_multiplier;

    frame_bytes = (uint64_t)info->width * info->height * 4U;
    screen->frame_pages = (frame_bytes + STARSTRUCK_VMM_PAGE_SIZE - 1U) / STARSTRUCK_VMM_PAGE_SIZE;
    if (!map_virtio_gpu_backing(screen->frame_pages, &screen->frame_physical)) {
        unmap_virtio_region(&screen->device_map);
        unmap_virtio_region(&screen->notify_map);
        unmap_virtio_region(&screen->common_map);
        debug_write("STARSTRUCKOS: virtio-gpu not used; no memory for a frame\r\n");
        return;
    }
    backing.virt = VIRTIO_GPU_BACKING_BASE;
    backing.phys = screen->frame_physical;
    backing.len = screen->frame_pages * STARSTRUCK_VMM_PAGE_SIZE;
    /* Start the card on what the screen shows now (the boot splash). */
    if (!starstruck_renderer2d_init(&frame, (volatile void *)(uintptr_t)backing.virt,
            backing.len, info))
        kernel_panic("unable to set up the virtio-gpu frame");
    screen_copy_all(&frame, &starstruck_desktop_renderer);

    screen->queue_page.virt = VIRTIO_BLK_DMA_WINDOW + 4U * STARSTRUCK_VMM_PAGE_SIZE;
    screen->command_page.virt = VIRTIO_BLK_DMA_WINDOW + 5U * STARSTRUCK_VMM_PAGE_SIZE;
    if (!starstruck_vmm_alloc_zeroed_page_at(&starstruck_virtual_memory,
            &starstruck_physical_memory, screen->queue_page.virt, &screen->queue_page.phys) ||
        !starstruck_vmm_alloc_zeroed_page_at(&starstruck_virtual_memory,
            &starstruck_physical_memory, screen->command_page.virt, &screen->command_page.phys))
        kernel_panic("unable to allocate virtio-gpu DMA pages");

    if (!starstruck_pci_read(screen->function.io, screen->function.bus, screen->function.device,
            screen->function.function, PCI_COMMAND_OFFSET, &command_status))
        kernel_panic("unable to read virtio-gpu PCI command register");
    screen->original_command = command_status & 0xFFFFU;
    /* The upper half is the status register (write-1-to-clear): write zeros.
     * Bus mastering stays on while the card shows the desktop. */
    if (!starstruck_pci_write(screen->function.io, screen->function.bus, screen->function.device,
            screen->function.function, PCI_COMMAND_OFFSET,
            screen->original_command | PCI_COMMAND_MEMORY_SPACE | PCI_COMMAND_BUS_MASTER |
                PCI_COMMAND_INTX_DISABLE))
        kernel_panic("unable to enable virtio-gpu bus mastering");

    status = starstruck_rust_virtio_gpu_screen_open(&mmio, &screen->queue_page,
        &screen->command_page, &backing, info->width, info->height, &detail);
    if (status != STARSTRUCK_VIRTIO_GPU_SCREEN_OK) {
        debug_write("STARSTRUCKOS: virtio-gpu not used (status ");
        debug_write_u64(status);
        debug_write(", detail ");
        debug_write_u64(detail);
        debug_write("); display stays on the GOP framebuffer\r\n");
        virtio_gpu_screen_release(screen, status != STARSTRUCK_VIRTIO_GPU_SCREEN_RESET_FAILED);
        return;
    }

    starstruck_screen_gop_base = (uint64_t)(uintptr_t)starstruck_desktop_renderer.pixels;
    starstruck_screen_gop_bytes = starstruck_desktop_renderer.mapped_bytes;
    starstruck_desktop_renderer = frame;
    starstruck_screen_on_virtio_gpu = 1U;
    screen_show_all();
    if (starstruck_screen_on_virtio_gpu == 0U)
        return;
    debug_write("STARSTRUCKOS: display moved to virtio-gpu at ");
    debug_write_u64(info->width);
    debug_write("x");
    debug_write_u64(info->height);
    debug_write("; GOP framebuffer kept as fallback\r\n");
}

/* Devices that are not on PCI, after their boot checks ran. */
static void add_built_in_devices(void)
{
    struct starstruck_device_list *list = &starstruck_device_list_state;

    (void)starstruck_device_list_add_built_in(list, STARSTRUCK_DEVICE_SYSTEM,
        "PROGRAMMABLE INTERRUPT CONTROLLER", "PIC", STARSTRUCK_DEVICE_RUNNING);
    (void)starstruck_device_list_add_built_in(list, STARSTRUCK_DEVICE_SYSTEM,
        "PROGRAMMABLE INTERVAL TIMER", "PIT", STARSTRUCK_DEVICE_RUNNING);
    if (starstruck_keyboard_ready != 0U)
        (void)starstruck_device_list_add_built_in(list, STARSTRUCK_DEVICE_INPUT,
            "PS/2 KEYBOARD", "PS/2 KEYBOARD", STARSTRUCK_DEVICE_RUNNING);
    if (starstruck_mouse_ready != 0U)
        (void)starstruck_device_list_add_built_in(list, STARSTRUCK_DEVICE_INPUT,
            "PS/2 MOUSE", "PS/2 MOUSE", STARSTRUCK_DEVICE_RUNNING);
}

static void probe_virtio_devices(void)
{
    const struct starstruck_pci_io io = starstruck_pci_native_io();
    struct virtio_probe_summary summary = { 0 };

    summary.io = &io;

    if (!starstruck_pci_enumerate(&io, 0U, 256U, visit_pci_function_for_virtio, &summary)) {
        debug_write("STARSTRUCKOS: PCI scan failed\r\n");
        return;
    }
    debug_write("STARSTRUCKOS: read-only PCI scan complete; functions: ");
    debug_write_u64(summary.pci_functions);
    debug_write("; virtio: ");
    debug_write_u64(summary.virtio_functions);
    debug_write("; virtio-blk: ");
    debug_write_u64(summary.virtio_block_devices);
    debug_write("; rejected: ");
    debug_write_u64(summary.rejected_layouts);
    debug_write("\r\n");
    if (summary.hda_controllers != 0U) {
        debug_write("STARSTRUCKOS: HD Audio controllers: ");
        debug_write_u64(summary.hda_controllers);
        debug_write("\r\n");
        start_hda_controller(&summary);
    } else {
        debug_write("STARSTRUCKOS: no HD Audio controller found; sound stays off\r\n");
    }
    debug_write("STARSTRUCKOS: USB xHCI controllers: ");
    debug_write_u64(summary.xhci_controllers);
    debug_write("\r\n");
    start_xhci_controller(&summary);
    start_live_dvd_drive(&summary);
    if (summary.virtio_gpu_devices != 0U) {
        debug_write("STARSTRUCKOS: virtio-gpu devices: ");
        debug_write_u64(summary.virtio_gpu_devices);
        debug_write("\r\n");
        move_screen_to_virtio_gpu(&summary);
        if (starstruck_screen_on_virtio_gpu != 0U)
            (void)starstruck_device_list_bind(&starstruck_device_list_state,
                summary.gpu_function.bus, summary.gpu_function.device,
                summary.gpu_function.function, "VIRTIO-GPU", STARSTRUCK_DEVICE_RUNNING);
    }
    exercise_virtio_blk_devices(&summary);
}

__attribute__((noreturn))
void starstruck_kernel_main(struct starstruck_boot_info *info)
{
    uint64_t usable_pages = 0U;
    uint64_t current_stack_pointer;
    starstruck_boot_tsc_kernel_entry = read_tsc();
    __asm__ __volatile__("movq %%rsp, %0" : "=r"(current_stack_pointer));

    if (!install_tss())
        kernel_panic("unable to install x86-64 TSS");
    if (starstruck_x64_xstate_mode == STARSTRUCK_X64_XSTATE_XSAVE)
        debug_write("STARSTRUCKOS: XSAVE task-state management active; area bytes: ");
    else
        debug_write("STARSTRUCKOS: FXSAVE task-state fallback active; area bytes: ");
    debug_write_u64(starstruck_x64_xstate_area_size);
    debug_write("\r\n");
    /* The performance gate's low-end machine has no AVX (scripts/perf-budget.py). */
    if (starstruck_x64_xstate_mode != STARSTRUCK_X64_XSTATE_XSAVE ||
        (starstruck_x64_xstate_mask & STARSTRUCK_X64_XCR0_AVX) == 0U)
        debug_write("STARSTRUCKOS: AVX unavailable; task state holds x87 and SSE only\r\n");
    debug_write("STARSTRUCKOS: extended processor state initialized\r\n");
    install_idt();
    if (!validate_boot_information(info, &usable_pages, current_stack_pointer))
        kernel_panic("invalid boot-information, memory-map, or bootstrap stack");
    if (!starstruck_x64_task_context_prepare_current(
            &starstruck_bootstrap_context,
            info->kernel_stack_physical_base,
            info->kernel_stack_size))
        kernel_panic("unable to prepare validated bootstrap context");
    debug_write("STARSTRUCKOS: bootstrap stack validated; context prepared\r\n");

    if (!starstruck_pmm_bootstrap(
            &starstruck_physical_memory,
            info,
            (const struct starstruck_memory_map_entry *)(uintptr_t)
                info->memory_map_physical_address))
        kernel_panic("physical page allocator rejected boot reservations");

    if ((info->flags & STARSTRUCK_BOOT_FLAG_FRAMEBUFFER) != 0U)
        debug_write("STARSTRUCKOS: GOP framebuffer handoff validated\r\n");
    /* Before any driver starts, so every area can check it. */
    starstruck_live_mode_on = (info->flags & STARSTRUCK_BOOT_FLAG_LIVE) != 0U ? 1U : 0U;
    debug_write(starstruck_live_mode_on != 0U
        ? "STARSTRUCKOS: live mode on: started from the live disc entry\r\n"
        : "STARSTRUCKOS: live mode off\r\n");
    /* Storage (L3): from here on no disk write or flush can reach a device. */
    if (starstruck_live_mode_on != 0U) {
        starstruck_rust_storage_enter_live_mode();
        debug_write("STARSTRUCKOS: live mode: every disk write refused\r\n");
    }
    /* Drivers watch the boot medium (stick or disc) in live mode. */
    starstruck_rust_drivers_set_live_mode(starstruck_live_mode_on);

    test_physical_allocator_runtime();
    test_virtual_memory_runtime();
    render_boot_splash(info);
    test_kernel_heap_runtime();
    test_legacy_timer_interrupt();
    test_ps2_keyboard_controller();
    /* Before the drivers, which add the devices they find to it. */
    if (!starstruck_audio_engine_init(&starstruck_audio_engine_state))
        kernel_panic("unable to set up the audio engine");
    if (!starstruck_device_list_init(&starstruck_device_list_state))
        kernel_panic("unable to set up the device list");
    add_built_in_devices();
    probe_virtio_devices();
    /* The boot display: in use unless the desktop moved to virtio-gpu. */
    if ((info->flags & STARSTRUCK_BOOT_FLAG_FRAMEBUFFER) != 0U)
        (void)starstruck_device_list_add_built_in(&starstruck_device_list_state,
            STARSTRUCK_DEVICE_DISPLAY, "BOOT DISPLAY (UEFI GOP)", "GOP FRAMEBUFFER",
            starstruck_screen_on_virtio_gpu != 0U ? STARSTRUCK_DEVICE_READY
                                                  : STARSTRUCK_DEVICE_RUNNING);
    report_device_list();
    live_wipe_prepare(info);
    debug_write("STARSTRUCKOS: boot-info v4, frame metadata, and bootstrap stack validated\r\n");
    debug_write("STARSTRUCKOS: physical allocator initialized; managed pages: ");
    debug_write_u64(starstruck_physical_memory.managed_pages);
    debug_write("; free pages: ");
    debug_write_u64(starstruck_physical_memory.free_pages);
    debug_write("\r\n");
    starstruck_boot_usable_pages = usable_pages;
    starstruck_boot_kernel_image_bytes = info->kernel_size;
    starstruck_boot_kernel_stack_bytes = info->kernel_stack_size;
    starstruck_boot_frame_metadata_bytes = info->frame_metadata_size;
    debug_write("STARSTRUCKOS: usable memory MiB: ");
    debug_write_u64(usable_pages / 256U);
    debug_write("\r\n");
    debug_write("STARSTRUCKOS: kernel online\r\n");

    /* Exercise vector 3, then verify hardware switches to IST1 on vector 0x81. */
    __asm__ __volatile__("int3");
    __asm__ __volatile__("int $0x81");
    start_desktop_session(info);
}
