#include "pci.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

struct fake_pci {
    uint32_t last_address;
    uint32_t last_write;
    unsigned int reads;
    unsigned int writes;
};

static int fake_read(void *context, uint32_t address, uint32_t *value)
{
    struct fake_pci *fake = (struct fake_pci *)context;
    uint8_t bus = (uint8_t)(address >> 16U);
    uint8_t device = (uint8_t)((address >> 11U) & 0x1FU);
    uint8_t function = (uint8_t)((address >> 8U) & 7U);
    uint8_t offset = (uint8_t)(address & 0xFCU);

    fake->last_address = address;
    ++fake->reads;
    if (bus == 2U && device == 3U && function == 0U) {
        if (offset == 0U) *value = 0x100E8086U;
        else if (offset == 0x0CU) *value = 0x00800000U;
        else if (offset == 0x08U) *value = 0x01060102U;
        else *value = 0U;
        return 1;
    }
    if (bus == 2U && device == 3U && function == 1U) {
        if (offset == 0U) *value = 0x29228086U;
        else if (offset == 0x0CU) *value = 0U;
        else if (offset == 0x08U) *value = 0x06010001U;
        else *value = 0U;
        return 1;
    }
    if (offset == 0U) *value = 0x0000FFFFU;
    else *value = 0U;
    return 1;
}

static int fake_write(void *context, uint32_t address, uint32_t value)
{
    struct fake_pci *fake = (struct fake_pci *)context;
    fake->last_address = address;
    fake->last_write = value;
    ++fake->writes;
    return 1;
}

struct visit_state {
    unsigned int count;
    struct starstruck_pci_device last;
};

static int visit(void *context, const struct starstruck_pci_device *device)
{
    struct visit_state *state = (struct visit_state *)context;
    ++state->count;
    state->last = *device;
    return 1;
}

static int stop_after_first(void *context, const struct starstruck_pci_device *device)
{
    struct visit_state *state = (struct visit_state *)context;
    (void)device;
    ++state->count;
    return 0;
}

int main(void)
{
    struct fake_pci fake = {0};
    struct starstruck_pci_io io = {&fake, fake_read, fake_write};
    struct visit_state state = {0};
    uint32_t address = 0;
    uint32_t value = 0;

    assert(starstruck_pci_config_address(2, 3, 1, 0x08, &address));
    assert(address == 0x80021908U);
    assert(!starstruck_pci_config_address(0, 32, 0, 0, &address));
    assert(!starstruck_pci_config_address(0, 0, 8, 0, &address));
    assert(!starstruck_pci_config_address(0, 0, 0, 2, &address));
    assert(!starstruck_pci_config_address(0, 0, 0, 0x100, &address));
    assert(!starstruck_pci_config_address(0, 0, 0, 0, 0));

    assert(starstruck_pci_read(&io, 2, 3, 1, 0, &value));
    assert(value == 0x29228086U);
    assert(fake.last_address == 0x80021900U);
    assert(starstruck_pci_write(&io, 2, 3, 1, 0x10, 0x12345678U));
    assert(fake.last_address == 0x80021910U);
    assert(fake.last_write == 0x12345678U);
    assert(!starstruck_pci_read(&io, 0, 0, 0, 0, 0));

    assert(starstruck_pci_enumerate(&io, 2, 1, visit, &state));
    assert(state.count == 2U);
    assert(state.last.bus == 2U);
    assert(state.last.device == 3U);
    assert(state.last.function == 1U);
    assert(state.last.vendor_id == 0x8086U);
    assert(state.last.device_id == 0x2922U);
    assert(state.last.class_code == 0x06U);
    assert(state.last.subclass == 0x01U);
    assert(state.last.programming_interface == 0U);
    assert(state.last.revision == 1U);

    state.count = 0;
    assert(starstruck_pci_enumerate(&io, 2, 1, stop_after_first, &state));
    assert(state.count == 1U);
    assert(!starstruck_pci_enumerate(&io, 255, 2, visit, &state));
    assert(!starstruck_pci_enumerate(&io, 0, 0, visit, &state));
    assert(!starstruck_pci_enumerate(&io, 0, 1, 0, &state));

    puts("PCI configuration and enumeration tests passed.");
    return 0;
}
