#include "pci.h"

static int valid_io(const struct starstruck_pci_io *io)
{
    return io != 0 && io->read_config_dword != 0 &&
           io->write_config_dword != 0;
}

int starstruck_pci_config_address(
    uint8_t bus,
    uint8_t device,
    uint8_t function,
    uint16_t offset,
    uint32_t *address)
{
    if (address == 0 || device > STARSTRUCK_PCI_MAX_DEVICE ||
        function > STARSTRUCK_PCI_MAX_FUNCTION ||
        offset > STARSTRUCK_PCI_CONFIG_DWORD_MAX ||
        (offset & 3U) != 0U)
        return 0;

    *address = 0x80000000U |
              ((uint32_t)bus << 16U) |
              ((uint32_t)device << 11U) |
              ((uint32_t)function << 8U) |
              (uint32_t)offset;
    return 1;
}

int starstruck_pci_read(
    const struct starstruck_pci_io *io,
    uint8_t bus,
    uint8_t device,
    uint8_t function,
    uint8_t offset,
    uint32_t *value)
{
    uint32_t address;

    if (!valid_io(io) || value == 0 ||
        !starstruck_pci_config_address(bus, device, function, offset, &address))
        return 0;
    return io->read_config_dword(io->context, address, value);
}

int starstruck_pci_write(
    const struct starstruck_pci_io *io,
    uint8_t bus,
    uint8_t device,
    uint8_t function,
    uint8_t offset,
    uint32_t value)
{
    uint32_t address;

    if (!valid_io(io) ||
        !starstruck_pci_config_address(bus, device, function, offset, &address))
        return 0;
    return io->write_config_dword(io->context, address, value);
}

int starstruck_pci_enumerate(
    const struct starstruck_pci_io *io,
    uint8_t first_bus,
    uint16_t bus_count,
    starstruck_pci_visitor visitor,
    void *visitor_context)
{
    uint16_t bus_index;

    if (!valid_io(io) || visitor == 0 || bus_count == 0U ||
        (uint16_t)first_bus + bus_count > 256U)
        return 0;

    for (bus_index = 0; bus_index < bus_count; ++bus_index) {
        uint8_t bus = (uint8_t)((uint16_t)first_bus + bus_index);
        uint8_t device;

        for (device = 0; device <= STARSTRUCK_PCI_MAX_DEVICE; ++device) {
            uint32_t id;
            uint32_t header;
            uint8_t function_count;
            uint8_t function;

            if (!starstruck_pci_read(io, bus, device, 0, 0, &id))
                return 0;
            if ((id & 0xFFFFU) == 0xFFFFU)
                continue;
            if (!starstruck_pci_read(io, bus, device, 0, 0x0CU, &header))
                return 0;
            function_count = ((header >> 16U) & 0x80U) != 0U ? 8U : 1U;

            for (function = 0; function < function_count; ++function) {
                struct starstruck_pci_device found;
                uint32_t function_id;
                uint32_t class_revision;
                uint32_t function_header;

                if (function == 0U) {
                    function_id = id;
                    function_header = header;
                } else {
                    if (!starstruck_pci_read(
                            io, bus, device, function, 0, &function_id))
                        return 0;
                    if ((function_id & 0xFFFFU) == 0xFFFFU)
                        continue;
                    if (!starstruck_pci_read(
                            io, bus, device, function, 0x0CU, &function_header))
                        return 0;
                }
                if (!starstruck_pci_read(
                        io, bus, device, function, 0x08U, &class_revision))
                    return 0;

                found.bus = bus;
                found.device = device;
                found.function = function;
                found.header_type = (uint8_t)(function_header >> 16U);
                found.vendor_id = (uint16_t)function_id;
                found.device_id = (uint16_t)(function_id >> 16U);
                found.revision = (uint8_t)class_revision;
                found.programming_interface = (uint8_t)(class_revision >> 8U);
                found.subclass = (uint8_t)(class_revision >> 16U);
                found.class_code = (uint8_t)(class_revision >> 24U);
                if (!visitor(visitor_context, &found))
                    return 1;
            }
        }
    }
    return 1;
}
