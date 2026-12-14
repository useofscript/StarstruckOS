#ifndef STARSTRUCK_X86_64_PCI_NATIVE_H
#define STARSTRUCK_X86_64_PCI_NATIVE_H

#include "pci.h"

/*
 * Returns PCI mechanism-1 port-I/O callbacks for x86-64.
 * Callers must serialize all configuration-space transactions.
 * Do not invoke the callbacks outside ring 0 with I/O permission.
 */
struct starstruck_pci_io starstruck_pci_native_io(void);

#endif
