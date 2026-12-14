#ifndef STARSTRUCK_X64_VIRTIO_PROBE_H
#define STARSTRUCK_X64_VIRTIO_PROBE_H

#include <stdint.h>

/* Read-only virtio PCI discovery implemented in rust/kernel/src/virtio/ffi.rs. */

#define STARSTRUCK_VIRTIO_PROBE_NOT_VIRTIO 0U
#define STARSTRUCK_VIRTIO_PROBE_OK 1U
#define STARSTRUCK_VIRTIO_PROBE_INVALID_LAYOUT 2U
#define STARSTRUCK_VIRTIO_PROBE_BAD_ARGUMENT 3U

#define STARSTRUCK_VIRTIO_KIND_BLOCK 2U

struct starstruck_virtio_region {
    uint32_t bar;
    uint32_t offset;
    uint32_t length;
};

struct starstruck_virtio_probe_result {
    uint32_t kind;
    uint32_t error;
    uint32_t has_device_config;
    uint32_t notify_offset_multiplier;
    struct starstruck_virtio_region common;
    struct starstruck_virtio_region notify;
    struct starstruck_virtio_region isr;
    struct starstruck_virtio_region device;
};

_Static_assert(sizeof(struct starstruck_virtio_region) == 12, "virtio region ABI");
_Static_assert(sizeof(struct starstruck_virtio_probe_result) == 64, "virtio probe ABI");

typedef int (*starstruck_virtio_config_read)(void *context, uint8_t offset, uint32_t *value);

/* Reads configuration space only through `read`; never writes it. */
uint32_t starstruck_rust_virtio_pci_probe(
    uint16_t vendor_id,
    uint16_t device_id,
    starstruck_virtio_config_read read,
    void *context,
    struct starstruck_virtio_probe_result *output);

#endif
