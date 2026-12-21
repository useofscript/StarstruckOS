#ifndef STARSTRUCK_X86_64_DEVICE_LIST_H
#define STARSTRUCK_X86_64_DEVICE_LIST_H

#include <stdint.h>

/*
 * The whole-system device list, like Windows' Device Manager
 * (docs/architecture/device-list.md). Implemented in Rust
 * (rust/kernel/src/drivers/device_list.rs). Read-only: it describes the
 * hardware the kernel found and the driver bound to each device; nothing
 * here changes a device, and nothing in it leaves the machine.
 *
 * For the screens: the kernel fills `starstruck_device_list_state` during
 * boot. Read `count` entries with starstruck_device_list_get(), or read
 * `entries` directly; the list does not change after boot today.
 */

#define STARSTRUCK_DEVICE_LIST_MAX 32U
#define STARSTRUCK_DEVICE_NAME_MAX 32U
#define STARSTRUCK_DEVICE_DRIVER_MAX 16U

/* struct starstruck_device_entry.category */
#define STARSTRUCK_DEVICE_AUDIO 0U
#define STARSTRUCK_DEVICE_DISPLAY 1U
#define STARSTRUCK_DEVICE_INPUT 2U
#define STARSTRUCK_DEVICE_STORAGE 3U
#define STARSTRUCK_DEVICE_USB 4U
#define STARSTRUCK_DEVICE_NETWORK 5U
#define STARSTRUCK_DEVICE_BRIDGE 6U
/* Timers, interrupt controllers and other core chips. */
#define STARSTRUCK_DEVICE_SYSTEM 7U
#define STARSTRUCK_DEVICE_OTHER 8U

/* struct starstruck_device_entry.bus_kind */
#define STARSTRUCK_DEVICE_BUS_PCI 0U
/* Not on PCI: legacy chips and what the firmware handed over. */
#define STARSTRUCK_DEVICE_BUS_BUILT_IN 1U
/* On a USB controller's root port: `bus` is the port, the ids are USB ids. */
#define STARSTRUCK_DEVICE_BUS_USB 2U

/* struct starstruck_device_entry.state */
#define STARSTRUCK_DEVICE_NO_DRIVER 0U
/* A driver found and checked it, but it is not in use right now. */
#define STARSTRUCK_DEVICE_READY 1U
#define STARSTRUCK_DEVICE_RUNNING 2U
/* The driver tried and gave up; the device is not used. */
#define STARSTRUCK_DEVICE_ERROR 3U

struct starstruck_device_entry {
    uint8_t category;
    uint8_t bus_kind;
    /* PCI bus, device and function (0 for built-in devices). */
    uint8_t bus;
    uint8_t device;
    uint8_t function;
    /* PCI class, subclass and programming interface. */
    uint8_t class_code;
    uint8_t subclass;
    uint8_t prog_if;
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t state;
    uint8_t reserved[3];
    /* Plain uppercase ASCII, NUL-terminated; empty when no driver is bound. */
    char driver[STARSTRUCK_DEVICE_DRIVER_MAX];
    /* Plain uppercase ASCII, NUL-terminated. */
    char name[STARSTRUCK_DEVICE_NAME_MAX];
};

_Static_assert(sizeof(struct starstruck_device_entry) == 64, "device entry ABI");

struct starstruck_device_list {
    uint32_t count;
    /* Devices seen after the list was full. */
    uint32_t dropped;
    struct starstruck_device_entry entries[STARSTRUCK_DEVICE_LIST_MAX];
};

_Static_assert(sizeof(struct starstruck_device_list) == 8 + 64 * STARSTRUCK_DEVICE_LIST_MAX,
               "device list ABI");

/* The kernel's list, filled during boot. */
extern struct starstruck_device_list starstruck_device_list_state;

/* All calls return 1 for done, 0 for refused (null pointer, full list, no such device). */
int starstruck_device_list_init(struct starstruck_device_list *list);
int starstruck_device_list_add_pci(struct starstruck_device_list *list, uint8_t bus,
                                   uint8_t device, uint8_t function, uint16_t vendor_id,
                                   uint16_t device_id, uint8_t class_code, uint8_t subclass,
                                   uint8_t prog_if);
int starstruck_device_list_add_built_in(struct starstruck_device_list *list, uint8_t category,
                                        const char *name, const char *driver, uint8_t state);
/* A device on root port `port` of a USB controller (USB vendor and product ids). */
int starstruck_device_list_add_usb(struct starstruck_device_list *list, uint8_t category,
                                   uint8_t port, uint16_t vendor_id, uint16_t product_id,
                                   uint8_t class_code, const char *name, const char *driver,
                                   uint8_t state);
/* A driver records that it is bound to the PCI function, and what it is doing. */
int starstruck_device_list_bind(struct starstruck_device_list *list, uint8_t bus,
                                uint8_t device, uint8_t function, const char *driver,
                                uint8_t state);
/* For the screens: copies entry `index` into `out`. */
int starstruck_device_list_get(const struct starstruck_device_list *list, uint32_t index,
                               struct starstruck_device_entry *out);

#endif
