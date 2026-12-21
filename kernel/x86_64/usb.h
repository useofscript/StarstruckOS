#ifndef STARSTRUCK_X64_USB_H
#define STARSTRUCK_X64_USB_H

#include <stdint.h>

/*
 * USB keyboards and mice through xHCI, implemented in Rust
 * (docs/architecture/usb.md).
 *
 * Step 1, discovery (rust/kernel/src/drivers/xhci.rs): read-only,
 * configuration space is only read.
 */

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

#endif
