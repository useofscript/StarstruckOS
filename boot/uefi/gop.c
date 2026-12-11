#include <efi.h>
#include "gop.h"
#include "framebuffer.h"

struct starstruck_efi_pixel_bitmask {
    UINT32 red;
    UINT32 green;
    UINT32 blue;
    UINT32 reserved;
};

struct starstruck_efi_gop_mode_info {
    UINT32 version;
    UINT32 horizontal_resolution;
    UINT32 vertical_resolution;
    UINT32 pixel_format;
    struct starstruck_efi_pixel_bitmask pixel_information;
    UINT32 pixels_per_scanline;
};

struct starstruck_efi_gop_mode {
    UINT32 max_mode;
    UINT32 mode;
    struct starstruck_efi_gop_mode_info *info;
    UINTN size_of_info;
    EFI_PHYSICAL_ADDRESS framebuffer_base;
    UINTN framebuffer_size;
};

struct starstruck_efi_gop {
    VOID *query_mode;
    VOID *set_mode;
    VOID *blt;
    struct starstruck_efi_gop_mode *mode;
};

int starstruck_gop_capture(
    EFI_BOOT_SERVICES *boot_services,
    struct starstruck_framebuffer_info *framebuffer)
{
    static EFI_GUID gop_guid = {
        0x9042A9DEU, 0x23DCU, 0x4A38U,
        {0x96U, 0xFBU, 0x7AU, 0xDEU, 0xD0U, 0x80U, 0x51U, 0x6AU}
    };
    struct starstruck_efi_gop *gop = 0;
    struct starstruck_efi_gop_mode_info *mode_info;
    EFI_STATUS status;
    struct starstruck_framebuffer_info candidate;

    if (framebuffer == 0)
        return 0;
    {
        UINT8 *bytes = (UINT8 *)framebuffer;
        UINTN i;
        for (i = 0U; i < sizeof(*framebuffer); ++i)
            bytes[i] = 0U;
    }
    if (boot_services == 0)
        return 0;

    status = uefi_call_wrapper(
        boot_services->LocateProtocol, 3, &gop_guid, 0, (VOID **)&gop);
    if (EFI_ERROR(status) || gop == 0 || gop->mode == 0 ||
        gop->mode->info == 0 || gop->mode->size_of_info <
            sizeof(struct starstruck_efi_gop_mode_info))
        return 0;

    mode_info = gop->mode->info;
    candidate.physical_base = (uint64_t)gop->mode->framebuffer_base;
    candidate.byte_size = (uint64_t)gop->mode->framebuffer_size;
    candidate.width = mode_info->horizontal_resolution;
    candidate.height = mode_info->vertical_resolution;
    candidate.pixels_per_scanline = mode_info->pixels_per_scanline;
    candidate.red_mask = mode_info->pixel_information.red;
    candidate.green_mask = mode_info->pixel_information.green;
    candidate.blue_mask = mode_info->pixel_information.blue;
    candidate.reserved_mask = mode_info->pixel_information.reserved;

    if (mode_info->pixel_format == 0U)
        candidate.pixel_format = STARSTRUCK_PIXEL_FORMAT_RGBX8;
    else if (mode_info->pixel_format == 1U)
        candidate.pixel_format = STARSTRUCK_PIXEL_FORMAT_BGRX8;
    else if (mode_info->pixel_format == 2U)
        candidate.pixel_format = STARSTRUCK_PIXEL_FORMAT_BITMASK;
    else
        return 0;

    if (!starstruck_framebuffer_validate(&candidate))
        return 0;
    *framebuffer = candidate;
    return 1;
}
