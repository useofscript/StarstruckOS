#ifndef STARSTRUCK_X64_USB_H
#define STARSTRUCK_X64_USB_H

#include <stdint.h>

/*
 * USB keyboards and mice through xHCI, implemented in Rust
 * (docs/architecture/usb.md).
 *
 * Step 1, discovery (rust/kernel/src/drivers/xhci.rs): read-only,
 * configuration space is only read.
 *
 * Step 2, start-up (rust/kernel/src/drivers/usb_host.rs, xhci_controller.rs
 * and usb_device.rs): the controller is taken from the firmware, reset and
 * started with interrupts off, and every device on its own ports is
 * described. HID boot keyboards and mice are kept with their slots.
 *
 * Step 3, input (rust/kernel/src/drivers/usb_hid.rs): keyboards and mice are
 * put into boot protocol and each has one transfer waiting. The idle loop
 * calls starstruck_rust_usb_poll(), which turns finished transfers into
 * Set-1 scancodes and mouse events in the same queues the PS/2 drivers use.
 *
 * Live mode (rust/kernel/src/drivers/usb_storage.rs, docs/architecture/
 * live-image.md): a USB stick holding the live image is kept too (read
 * only: one sector is read to recognise it) and the poll watches its port;
 * unplugging it is reported through boot_medium.h.
 */

struct starstruck_keyboard;
struct starstruck_pointer_queue;

#define STARSTRUCK_XHCI_PROBE_NOT_XHCI 0U
#define STARSTRUCK_XHCI_PROBE_OK 1U
#define STARSTRUCK_XHCI_PROBE_UNUSABLE 2U
#define STARSTRUCK_XHCI_PROBE_BAD_ARGUMENT 3U

#define STARSTRUCK_XHCI_ERROR_NONE 0U
#define STARSTRUCK_XHCI_ERROR_CONFIG_READ 1U
#define STARSTRUCK_XHCI_ERROR_BAR_UNASSIGNED 2U
#define STARSTRUCK_XHCI_ERROR_BAR_NOT_MEMORY 3U
#define STARSTRUCK_XHCI_ERROR_BAR_MISALIGNED 4U

#define STARSTRUCK_XHCI_NAME_MAX 32U

struct starstruck_xhci_probe_result {
    /* Physical address of the register window; 0 when unusable. */
    uint64_t register_base;
    uint32_t bar_is_64bit;
    uint32_t error;
    /* Plain uppercase ASCII, NUL-terminated. */
    char name[STARSTRUCK_XHCI_NAME_MAX];
};

_Static_assert(sizeof(struct starstruck_xhci_probe_result) == 48, "xHCI probe ABI");

typedef int (*starstruck_xhci_config_read)(void *context, uint8_t offset, uint32_t *value);

/* Writes `output` only when the function is an xHCI controller. */
uint32_t starstruck_rust_xhci_pci_probe(
    uint8_t class_code,
    uint8_t subclass,
    uint8_t prog_if,
    uint16_t vendor_id,
    uint16_t device_id,
    starstruck_xhci_config_read read,
    void *context,
    struct starstruck_xhci_probe_result *output);

/* How many bytes of the register window to map, read from its first page. */
uint32_t starstruck_rust_xhci_register_bytes(uint64_t registers, uint32_t limit);

#define STARSTRUCK_USB_MAX_PAGES 6U
#define STARSTRUCK_USB_MAX_LISTED 8U
#define STARSTRUCK_USB_NAME_MAX 32U

/* Start-up status (struct starstruck_usb_report.status). */
#define STARSTRUCK_USB_START_OK 0U
#define STARSTRUCK_USB_START_BAD_ARGUMENT 1U
#define STARSTRUCK_USB_START_BAD_REGISTERS 2U
#define STARSTRUCK_USB_START_RESET_STUCK 3U
#define STARSTRUCK_USB_START_PAGE_SIZE_UNSUPPORTED 4U
#define STARSTRUCK_USB_START_SCRATCHPAD_UNSUPPORTED 5U
#define STARSTRUCK_USB_START_DMA_OUT_OF_REACH 6U
#define STARSTRUCK_USB_START_NOT_ENOUGH_PAGES 7U
#define STARSTRUCK_USB_START_RUN_STUCK 8U
#define STARSTRUCK_USB_START_ALREADY_STARTED 9U

/* What a device is (struct starstruck_usb_report_device.kind). */
#define STARSTRUCK_USB_KIND_OTHER 0U
#define STARSTRUCK_USB_KIND_KEYBOARD 1U
#define STARSTRUCK_USB_KIND_MOUSE 2U
#define STARSTRUCK_USB_KIND_KEYBOARD_AND_MOUSE 3U
#define STARSTRUCK_USB_KIND_HUB 4U
#define STARSTRUCK_USB_KIND_STORAGE 5U
#define STARSTRUCK_USB_KIND_INPUT_OTHER 6U
#define STARSTRUCK_USB_KIND_AUDIO 7U

/* What the kernel lends: the mapped register window and zeroed DMA pages. */
struct starstruck_usb_mmio {
    uint64_t registers;
    uint32_t register_bytes;
    uint32_t page_count;
    uint64_t page_virtual[STARSTRUCK_USB_MAX_PAGES];
    uint64_t page_physical[STARSTRUCK_USB_MAX_PAGES];
};

_Static_assert(sizeof(struct starstruck_usb_mmio) == 112, "USB mmio ABI");

struct starstruck_usb_report_device {
    uint8_t port;
    /* 1 full, 2 low, 3 high, 4 SuperSpeed. */
    uint8_t speed;
    uint8_t kind;
    /* Device list state (STARSTRUCK_DEVICE_*). */
    uint8_t state;
    uint16_t vendor_id;
    uint16_t product_id;
    uint8_t class_code;
    uint8_t reserved[3];
    /* Plain uppercase ASCII, NUL-terminated. */
    char name[STARSTRUCK_USB_NAME_MAX];
};

_Static_assert(sizeof(struct starstruck_usb_report_device) == 44, "USB report device ABI");

struct starstruck_usb_report {
    uint32_t status;
    /* The last port error: 1 timeout, 2 port not enabled, 3 stalled,
     * 4 bad answer, 0x100 + code for a controller completion code. */
    uint32_t detail;
    /* xHCI version, BCD (0x0100 = 1.0). */
    uint16_t version;
    uint8_t max_ports;
    uint8_t max_slots;
    uint8_t connected;
    uint8_t listed;
    uint8_t hid_devices;
    /* The first `pages_used` lent pages must stay lent; free the rest. */
    uint8_t pages_used;
    uint8_t failed_ports;
    uint8_t firmware_handoff;
    /* 1: the controller keeps running (bus mastering and registers stay on). */
    uint8_t running;
    /* Live mode: root port of the USB stick holding the live image (the
     * boot medium, watched for removal); 0 when none. */
    uint8_t boot_stick_port;
    struct starstruck_usb_report_device devices[STARSTRUCK_USB_MAX_LISTED];
};

_Static_assert(sizeof(struct starstruck_usb_report) == 372, "USB report ABI");

/* What one poll did. */
struct starstruck_usb_poll_result {
    uint32_t key_events;
    uint32_t mouse_events;
    /* Lost because a queue was full. */
    uint32_t dropped;
    /* Endpoints that stopped after a failed transfer. */
    uint32_t stopped;
    /* For the QEMU boot test's log only: the last key press's Set-1 code
     * and the last mouse move. */
    uint8_t last_key;
    uint8_t last_buttons;
    /* 1 when this poll saw the live session's boot stick unplugged. */
    uint8_t boot_stick_removed;
    uint8_t reserved;
    int16_t last_dx;
    int16_t last_dy;
};

_Static_assert(sizeof(struct starstruck_usb_poll_result) == 24, "USB poll ABI");

/*
 * Call with interrupts off (the PS/2 interrupt handlers fill the same
 * queues). Returns 1 when anything was queued; 0 when USB is not running.
 */
uint32_t starstruck_rust_usb_poll(struct starstruck_keyboard *keyboard,
                                  struct starstruck_pointer_queue *pointer,
                                  struct starstruck_usb_poll_result *result);

/* Start the controller once; returns report->status. */
uint32_t starstruck_rust_usb_start(const struct starstruck_usb_mmio *mmio,
                                   struct starstruck_usb_report *report);

#endif
