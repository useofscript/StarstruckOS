#include "pci_native.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    struct starstruck_pci_io io = starstruck_pci_native_io();

    assert(io.context == 0);
    assert(io.read_config_dword != 0);
    assert(io.write_config_dword != 0);
    puts("Native PCI I/O adapter construction test passed.");
    return 0;
}
