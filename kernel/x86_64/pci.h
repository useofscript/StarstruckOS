#ifndef STARSTRUCK_X64_PCI_H
#define STARSTRUCK_X64_PCI_H

#include <stdint.h>

#define STARSTRUCK_PCI_CONFIG_ADDRESS_PORT 0x0CF8U
#define STARSTRUCK_PCI_CONFIG_DATA_PORT 0x0CFCU
#define STARSTRUCK_PCI_MAX_DEVICE 31U
#define STARSTRUCK_PCI_MAX_FUNCTION 7U
#define STARSTRUCK_PCI_CONFIG_DWORD_MAX 0xFCU

struct starstruck_pci_io {
    void *context;
    int (*read_config_dword)(void *context, uint32_t address, uint32_t *value);
    int (*write_config_dword)(void *context, uint32_t address, uint32_t value);
};

struct starstruck_pci_device {
    uint8_t bus;
    uint8_t device;
    uint8_t function;
    uint8_t header_type;
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t class_code;
    uint8_t subclass;
    uint8_t programming_interface;
    uint8_t revision;
};

typedef int (*starstruck_pci_visitor)(
    void *context,
    const struct starstruck_pci_device *device);

int starstruck_pci_config_address(
    uint8_t bus,
    uint8_t device,
    uint8_t function,
    uint16_t offset,
    uint32_t *address);

int starstruck_pci_read(
    const struct starstruck_pci_io *io,
    uint8_t bus,
    uint8_t device,
    uint8_t function,
    uint8_t offset,
    uint32_t *value);

int starstruck_pci_write(
    const struct starstruck_pci_io *io,
    uint8_t bus,
    uint8_t device,
    uint8_t function,
    uint8_t offset,
    uint32_t value);

/* Scans only the requested bus interval. A visitor returning zero stops the scan. */
int starstruck_pci_enumerate(
    const struct starstruck_pci_io *io,
    uint8_t first_bus,
    uint16_t bus_count,
    starstruck_pci_visitor visitor,
    void *visitor_context);

#endif
