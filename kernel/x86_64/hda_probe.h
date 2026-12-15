#ifndef STARSTRUCK_X64_HDA_PROBE_H
#define STARSTRUCK_X64_HDA_PROBE_H

#include <stdint.h>

/*
 * Intel HD Audio controller discovery, implemented in
 * rust/kernel/src/drivers/hda.rs (docs/architecture/audio.md, step 2).
 * Read-only: configuration space is only read, nothing is mapped or started.
 */

#define STARSTRUCK_HDA_PROBE_NOT_HDA 0U
#define STARSTRUCK_HDA_PROBE_OK 1U
#define STARSTRUCK_HDA_PROBE_UNUSABLE 2U
#define STARSTRUCK_HDA_PROBE_BAD_ARGUMENT 3U

#define STARSTRUCK_HDA_ERROR_NONE 0U
#define STARSTRUCK_HDA_ERROR_CONFIG_READ 1U
#define STARSTRUCK_HDA_ERROR_BAR_UNASSIGNED 2U
#define STARSTRUCK_HDA_ERROR_BAR_NOT_MEMORY 3U
#define STARSTRUCK_HDA_ERROR_BAR_MISALIGNED 4U

#define STARSTRUCK_HDA_NAME_MAX 32U

struct starstruck_hda_probe_result {
    /* Physical address of the 16 KiB register window; 0 when unusable. */
    uint64_t register_base;
    uint32_t bar_is_64bit;
    uint32_t error;
    /* Plain uppercase ASCII, NUL-terminated. */
    char name[STARSTRUCK_HDA_NAME_MAX];
};

_Static_assert(sizeof(struct starstruck_hda_probe_result) == 48, "HD Audio probe ABI");

typedef int (*starstruck_hda_config_read)(void *context, uint8_t offset, uint32_t *value);

/* Writes `output` only when the function is an HD Audio controller. */
uint32_t starstruck_rust_hda_pci_probe(
    uint8_t class_code,
    uint8_t subclass,
    uint16_t vendor_id,
    uint16_t device_id,
    starstruck_hda_config_read read,
    void *context,
    struct starstruck_hda_probe_result *output);

#endif
