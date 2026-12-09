#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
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

static unsigned int allocation_count;
static unsigned int release_count;
static int fail_allocation;
static void *last_mapping;

static int test_allocate(uint64_t address, uint64_t pages, void **mapping, void *context)
{
    (void)address; (void)context;
    if (fail_allocation) return -1;
    *mapping = calloc((size_t)pages, 4096U);
    if (*mapping == NULL) return -1;
    last_mapping = *mapping;
    ++allocation_count;
    return 0;
}

static void test_release(uint64_t address, uint64_t pages, void *context)
{
    (void)address; (void)pages; (void)context;
    free(last_mapping);
    last_mapping = NULL;
    ++release_count;
}

static void make_image(uint8_t *image)
{
    uint8_t *ph;
    memset(image, 0, 512);
    image[0] = 0x7f; image[1] = 'E'; image[2] = 'L'; image[3] = 'F';
    image[4] = 2; image[5] = 1; image[6] = 1;
    put16(image + 16, 2); put16(image + 18, 62); put32(image + 20, 1);
    put64(image + 24, 0x100000); put64(image + 32, 64);
    put16(image + 52, 64); put16(image + 54, 56); put16(image + 56, 1);
    ph = image + 64;
    put32(ph, 1); put32(ph + 4, 5);
    put64(ph + 8, 256); put64(ph + 16, 0x100000);
    put64(ph + 24, 0x100000); put64(ph + 32, 16);
    put64(ph + 40, 32); put64(ph + 48, 1U);
    memset(image + 256, 0x90, 16);
}

int main(void)
{
    uint8_t image[512];
    struct starstruck_elf64_plan plan;
    make_image(image);
    CHECK(starstruck_elf64_validate(image, sizeof(image), &plan) == STARSTRUCK_ELF64_OK);
    CHECK(plan.segment_count == 1U);
    CHECK(plan.entry_point == 0x100000U);
    CHECK(plan.segments[0].file_offset == 256U);
    CHECK(plan.segments[0].file_size == 16U);
    CHECK(plan.segments[0].memory_size == 32U);

    {
        struct starstruck_elf64_loaded_image loaded;
        void *mapping = NULL;
        CHECK(starstruck_elf64_load(image, sizeof(image), &plan,
                                    test_allocate, test_release, NULL, &loaded) ==
              STARSTRUCK_ELF64_OK);
        CHECK(loaded.segment_count == 1U);
        CHECK(loaded.entry_point == 0x100000U);
        mapping = loaded.segments[0].mapping;
        CHECK(((uint8_t *)mapping)[0] == 0x90U);
        CHECK(((uint8_t *)mapping)[15] == 0x90U);
        CHECK(((uint8_t *)mapping)[16] == 0U);
        CHECK(((uint8_t *)mapping)[31] == 0U);
        (void)mapping;
        starstruck_elf64_unload(test_release, NULL, &loaded);
        CHECK(loaded.segment_count == 0U);
        CHECK(release_count == 1U);
        fail_allocation = 1;
        CHECK(starstruck_elf64_load(image, sizeof(image), &plan,
                                    test_allocate, test_release, NULL, &loaded) ==
              STARSTRUCK_ELF64_ERROR_SEGMENT);
        CHECK(loaded.segment_count == 0U);
        fail_allocation = 0;
    }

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

    make_image(image); put64(image + 64 + 40, STARSTRUCK_ELF64_MAX_IMAGE_SIZE + 1U);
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

    CHECK(allocation_count == 1U);
    puts("ELF64 loader validation tests passed.");
    return 0;
}
