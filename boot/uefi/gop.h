#ifndef STARSTRUCK_UEFI_GOP_H
#define STARSTRUCK_UEFI_GOP_H

#include <efi.h>
#include "../include/boot_info.h"

/* Capture the active UEFI Graphics Output Protocol mode without changing it. */
int starstruck_gop_capture(
    EFI_BOOT_SERVICES *boot_services,
    struct starstruck_framebuffer_info *framebuffer);

#endif
