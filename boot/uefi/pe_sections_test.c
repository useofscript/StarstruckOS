#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pe_sections.h"

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void make_image(uint8_t *image)
{
    const size_t pe = 0x80U, opt = pe + 24U, sections = opt + 0xf0U;
    memset(image, 0, 0x5000U);
    put16(image, 0x5a4dU);
    put32(image + 0x3cU, (uint32_t)pe);
    put32(image + pe, 0x00004550U);
    put16(image + pe + 4U, 0x8664U);
    put16(image + pe + 6U, 3U);
    put16(image + pe + 20U, 0xf0U);
    put16(image + opt, 0x20bU);
    put32(image + opt + 32U, 0x200U);
    put32(image + opt + 56U, 0x5000U);
    /* .text: executable, .rdata: read-only, .data: writable */
    put32(image + sections + 8U, 0x800U);
    put32(image + sections + 12U, 0x1000U);
    put32(image + sections + 16U, 0x800U);
    put32(image + sections + 36U, 0x60000020U);
    put32(image + sections + 40U + 8U, 0x800U);
    put32(image + sections + 40U + 12U, 0x2000U);
    put32(image + sections + 40U + 16U, 0x800U);
    put32(image + sections + 40U + 36U, 0x40000040U);
    put32(image + sections + 80U + 8U, 0x800U);
    put32(image + sections + 80U + 12U, 0x3000U);
    put32(image + sections + 80U + 16U, 0x800U);
    put32(image + sections + 80U + 36U, 0xc0000040U);
}

int main(void)
{
    uint8_t image[0x5000U];
    struct starstruck_x64_map_range ranges[STARSTRUCK_PE_MAX_SECTIONS];
    size_t count = 0U;
    make_image(image);
    assert(starstruck_pe_sections_parse(image, sizeof(image), 0x100000U,
        ranges, STARSTRUCK_PE_MAX_SECTIONS, &count) == STARSTRUCK_PE_SECTIONS_OK);
    assert(count == 3U);
    assert(ranges[0].physical_base == 0x101000U);
    assert(ranges[0].byte_size == 0x1000U);
    assert(ranges[0].flags == (STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_EXEC));
    assert(ranges[1].physical_base == 0x102000U);
    assert(ranges[1].flags == STARSTRUCK_X64_MAP_READ);
    assert(ranges[2].physical_base == 0x103000U);
    assert(ranges[2].flags == (STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE));

    /* A final section may end before the firmware's page-rounded allocation end. */
    make_image(image);
    put32(image + 0x80U + 24U + 56U, 0x4400U);
    put32(image + 0x80U + 24U + 0xf0U + 80U + 8U, 0x400U);
    put32(image + 0x80U + 24U + 0xf0U + 80U + 12U, 0x4000U);
    put32(image + 0x80U + 24U + 0xf0U + 80U + 16U, 0x400U);
    assert(starstruck_pe_sections_parse(image, sizeof(image), 0x100000U,
        ranges, STARSTRUCK_PE_MAX_SECTIONS, &count) == STARSTRUCK_PE_SECTIONS_OK);
    assert(count == 3U);
    assert(ranges[2].physical_base == 0x104000U);
    assert(ranges[2].byte_size == 0x1000U);

    /* Adjacent virtual sections sharing one 4 KiB page combine permissions. */
    put32(image + 0x80U + 24U + 0xf0U + 40U + 12U, 0x1800U);
    assert(starstruck_pe_sections_parse(image, sizeof(image), 0x100000U,
        ranges, STARSTRUCK_PE_MAX_SECTIONS, &count) == STARSTRUCK_PE_SECTIONS_OK);
    assert(count == 2U);
    assert(ranges[0].flags == (STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_EXEC));

    /* Shared page that would become writable+executable must be rejected. */
    put32(image + 0x80U + 24U + 0xf0U + 40U + 12U, 0x1800U);
    put32(image + 0x80U + 24U + 0xf0U + 40U + 36U, 0xc0000040U);
    assert(starstruck_pe_sections_parse(image, sizeof(image), 0x100000U,
        ranges, STARSTRUCK_PE_MAX_SECTIONS, &count) == STARSTRUCK_PE_SECTIONS_PERMISSIONS);

    make_image(image);
    put32(image + 0x3cU, 0xfffffff0U);
    assert(starstruck_pe_sections_parse(image, sizeof(image), 0x100000U,
        ranges, STARSTRUCK_PE_MAX_SECTIONS, &count) == STARSTRUCK_PE_SECTIONS_FORMAT);
    make_image(image);
    put16(image + 0x80U + 4U, 0x014cU);
    assert(starstruck_pe_sections_parse(image, sizeof(image), 0x100000U,
        ranges, STARSTRUCK_PE_MAX_SECTIONS, &count) == STARSTRUCK_PE_SECTIONS_FORMAT);
    make_image(image);
    assert(starstruck_pe_sections_parse(image, sizeof(image), 0x100000U,
        ranges, 2U, &count) == STARSTRUCK_PE_SECTIONS_LIMIT);
    assert(starstruck_pe_sections_parse(image, sizeof(image), 0x100001U,
        ranges, STARSTRUCK_PE_MAX_SECTIONS, &count) == STARSTRUCK_PE_SECTIONS_ARGUMENT);
    puts("PE section parser tests passed.");
    return 0;
}
