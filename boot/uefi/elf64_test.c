#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "elf64.h"

#define CHECK(expression) do { \
    if (!(expression)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expression); \
        return 1; \
    } \
} while (0)

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32));
}

static void make_image(uint8_t *image)
{
    uint8_t *ph;
    memset(image, 0, 512);
    image[0] = 0x7f; image[1] = 'E'; image[2] = 'L'; image[3] = 'F';
    image[4] = 2; image[5] = 1; image[6] = 1;
    put16(image + 16, 2); put16(image + 18, 62); put32(image + 20, 1);
    put64(image + 24, 0x100100); put64(image + 32, 64);
    put16(image + 52, 64); put16(image + 54, 56); put16(image + 56, 1);
    ph = image + 64;
    put32(ph, 1); put32(ph + 4, 5);
    put64(ph + 8, 256); put64(ph + 16, 0x100000);
    put64(ph + 24, 0x100000); put64(ph + 32, 16);
    put64(ph + 40, 32); put64(ph + 48, 0x1000);
    memset(image + 256, 0x90, 16);
}

int main(void)
{
    uint8_t image[512];
    struct starstruck_elf64_plan plan;
    make_image(image);
    CHECK(starstruck_elf64_validate(image, sizeof(image), &plan) == STARSTRUCK_ELF64_OK);
    CHECK(plan.segment_count == 1U);
    CHECK(plan.entry_point == 0x100100U);
    CHECK(plan.segments[0].file_offset == 256U);
    CHECK(plan.segments[0].file_size == 16U);
    CHECK(plan.segments[0].memory_size == 32U);

    CHECK(starstruck_elf64_validate(NULL, sizeof(image), &plan) ==
          STARSTRUCK_ELF64_ERROR_ARGUMENT);
    CHECK(starstruck_elf64_validate(image, 32U, &plan) ==
          STARSTRUCK_ELF64_ERROR_SIZE);

    make_image(image); image[4] = 1;
    CHECK(starstruck_elf64_validate(image, sizeof(image), &plan) ==
          STARSTRUCK_ELF64_ERROR_FORMAT);

    make_image(image); put16(image + 18, 3);
    CHECK(starstruck_elf64_validate(image, sizeof(image), &plan) ==
          STARSTRUCK_ELF64_ERROR_FORMAT);

    make_image(image); put64(image + 32, UINT64_MAX - 8U);
    CHECK(starstruck_elf64_validate(image, sizeof(image), &plan) ==
          STARSTRUCK_ELF64_ERROR_HEADER);

    make_image(image); put64(image + 64 + 32, UINT64_MAX);
    CHECK(starstruck_elf64_validate(image, sizeof(image), &plan) ==
          STARSTRUCK_ELF64_ERROR_SEGMENT);

    make_image(image); put64(image + 64 + 40, 0U);
    CHECK(starstruck_elf64_validate(image, sizeof(image), &plan) ==
          STARSTRUCK_ELF64_ERROR_SEGMENT);

    make_image(image); put64(image + 64 + 24, 0x100008);
    CHECK(starstruck_elf64_validate(image, sizeof(image), &plan) ==
          STARSTRUCK_ELF64_ERROR_SEGMENT);

    make_image(image); put32(image + 64 + 4, 7U);
    CHECK(starstruck_elf64_validate(image, sizeof(image), &plan) ==
          STARSTRUCK_ELF64_ERROR_SEGMENT);

    make_image(image); put64(image + 24, 0x200000);
    CHECK(starstruck_elf64_validate(image, sizeof(image), &plan) ==
          STARSTRUCK_ELF64_ERROR_ENTRY);

    make_image(image); put64(image + 64 + 8, UINT64_MAX - 3U);
    CHECK(starstruck_elf64_validate(image, sizeof(image), &plan) ==
          STARSTRUCK_ELF64_ERROR_SEGMENT);

    puts("ELF64 loader validation tests passed.");
    return 0;
}
