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

static EFI_GUID starstruck_gop_guid = {
    0x9042A9DEU, 0x23DCU, 0x4A38U,
    {0x96U, 0xFBU, 0x7AU, 0xDEU, 0xD0U, 0x80U, 0x51U, 0x6AU}
};

/* EFI_GRAPHICS_OUTPUT_BLT_OPERATION values used here. */
#define STARSTRUCK_BLT_VIDEO_FILL 0U
#define STARSTRUCK_BLT_BUFFER_TO_VIDEO 2U

typedef EFI_STATUS (EFIAPI *starstruck_gop_blt_fn)(
    struct starstruck_efi_gop *self, UINT32 *buffer, UINTN operation,
    UINTN source_x, UINTN source_y, UINTN destination_x, UINTN destination_y,
    UINTN width, UINTN height, UINTN delta);

int starstruck_gop_screen_open(
    EFI_BOOT_SERVICES *boot_services,
    struct starstruck_gop_screen *screen)
{
    struct starstruck_efi_gop *gop = 0;
    EFI_STATUS status;

    if (screen == 0)
        return 0;
    screen->gop = 0;
    screen->width = 0U;
    screen->height = 0U;
    if (boot_services == 0)
        return 0;
    status = uefi_call_wrapper(
        boot_services->LocateProtocol, 3, &starstruck_gop_guid, 0, (VOID **)&gop);
    if (EFI_ERROR(status) || gop == 0 || gop->blt == 0 || gop->mode == 0 ||
        gop->mode->info == 0 || gop->mode->size_of_info <
            sizeof(struct starstruck_efi_gop_mode_info) ||
        gop->mode->info->horizontal_resolution == 0U ||
        gop->mode->info->vertical_resolution == 0U)
        return 0;
    screen->gop = gop;
    screen->width = gop->mode->info->horizontal_resolution;
    screen->height = gop->mode->info->vertical_resolution;
    return 1;
}

static int screen_rect_ok(
    const struct starstruck_gop_screen *screen,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    return screen != 0 && screen->gop != 0 && width != 0U && height != 0U &&
        x < screen->width && y < screen->height &&
        width <= screen->width - x && height <= screen->height - y;
}

int starstruck_gop_screen_fill(
    const struct starstruck_gop_screen *screen,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t rgb)
{
    struct starstruck_efi_gop *gop;
    UINT32 pixel = rgb;
    EFI_STATUS status;

    if (!screen_rect_ok(screen, x, y, width, height))
        return 0;
    gop = (struct starstruck_efi_gop *)screen->gop;
    status = uefi_call_wrapper((starstruck_gop_blt_fn)gop->blt, 10, gop, &pixel,
        (UINTN)STARSTRUCK_BLT_VIDEO_FILL, (UINTN)0U, (UINTN)0U,
        (UINTN)x, (UINTN)y, (UINTN)width, (UINTN)height, (UINTN)0U);
    return EFI_ERROR(status) ? 0 : 1;
}

int starstruck_gop_screen_put(
    const struct starstruck_gop_screen *screen, uint32_t *pixels,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    struct starstruck_efi_gop *gop;
    EFI_STATUS status;

    if (pixels == 0 || !screen_rect_ok(screen, x, y, width, height))
        return 0;
    gop = (struct starstruck_efi_gop *)screen->gop;
    status = uefi_call_wrapper((starstruck_gop_blt_fn)gop->blt, 10, gop, pixels,
        (UINTN)STARSTRUCK_BLT_BUFFER_TO_VIDEO, (UINTN)0U, (UINTN)0U,
        (UINTN)x, (UINTN)y, (UINTN)width, (UINTN)height,
        (UINTN)width * sizeof(UINT32));
    return EFI_ERROR(status) ? 0 : 1;
}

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
