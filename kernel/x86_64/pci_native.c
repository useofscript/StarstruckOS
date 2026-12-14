#include "pci_native.h"

#if !defined(__x86_64__) && !defined(_M_X64)
#error "Starstruck native PCI mechanism-1 I/O requires x86-64"
#endif

static void pci_out32(uint16_t port, uint32_t value)
{
    __asm__ __volatile__("outl %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

static uint32_t pci_in32(uint16_t port)
{
    uint32_t value;
    __asm__ __volatile__("inl %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

static int native_read_config_dword(
    void *context,
    uint32_t address,
    uint32_t *value)
{
    (void)context;
    if (value == 0)
        return 0;

    pci_out32(STARSTRUCK_PCI_CONFIG_ADDRESS_PORT, address);
    *value = pci_in32(STARSTRUCK_PCI_CONFIG_DATA_PORT);
    return 1;
}

static int native_write_config_dword(
    void *context,
    uint32_t address,
    uint32_t value)
{
    (void)context;
    pci_out32(STARSTRUCK_PCI_CONFIG_ADDRESS_PORT, address);
    pci_out32(STARSTRUCK_PCI_CONFIG_DATA_PORT, value);
    return 1;
}

struct starstruck_pci_io starstruck_pci_native_io(void)
{
    const struct starstruck_pci_io io = {
        0,
        native_read_config_dword,
        native_write_config_dword
    };
    return io;
}
