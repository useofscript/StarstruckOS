#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "user_elf.h"
#include "user_process.h"

#define IMAGE_SIZE 1024U
#define PAGE_SIZE 4096U
#define TEST_RX (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x1000U)
#define TEST_RW (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x3000U)
#define PF_X 1U
#define PF_W 2U
#define PF_R 4U

static struct starstruck_address_space fake_space;
static uint8_t page_memory[4][PAGE_SIZE];
static uint64_t page_addresses[4];
static uint32_t page_access[4];
static size_t page_count;
static unsigned allocation_calls;
static unsigned fail_allocation_call;
static int fail_copy;
static int fail_seal_call;
static unsigned seal_calls;

static void put16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static void put64(uint8_t *p, uint64_t value)
{
    put32(p, (uint32_t)value);
    put32(p + 4U, (uint32_t)(value >> 32));
}

int starstruck_address_space_validate(
    const struct starstruck_address_space *space)
{
    return space == &fake_space && space->initialized == 1U &&
        space->execution_bindings == 0U;
}

int starstruck_address_space_allocate_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint64_t *physical_address_out)
{
    size_t i;
    if (space != &fake_space || physical_address_out == NULL ||
        !starstruck_address_space_validate(space))
        return 0;
    *physical_address_out = 0U;
    ++allocation_calls;
    if (fail_allocation_call != 0U &&
        allocation_calls == fail_allocation_call)
        return 0;
    if (page_count >= 4U)
        return 0;
    for (i = 0U; i < page_count; ++i) {
        if (page_addresses[i] == virtual_address)
            return 0;
    }
    page_addresses[page_count] = virtual_address;
    page_access[page_count] =
        STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_WRITE;
    memset(page_memory[page_count], 0, PAGE_SIZE);
    *physical_address_out = 0x100000U + (uint64_t)page_count * PAGE_SIZE;
    ++page_count;
    space->mapping_count = (uint32_t)page_count;
    return 1;
}

int starstruck_address_space_copy_to_user(
    struct starstruck_address_space *space,
    uint64_t destination,
    const void *source,
    size_t length)
{
    const uint8_t *input = (const uint8_t *)source;
    size_t copied = 0U;
    if (fail_copy || source == NULL ||
        !starstruck_address_space_validate(space))
        return 0;
    while (copied < length) {
        uint64_t address = destination + copied;
        uint64_t base = address & ~(uint64_t)(PAGE_SIZE - 1U);
        size_t offset = (size_t)(address - base);
        size_t chunk = PAGE_SIZE - offset;
        size_t i;
        if (chunk > length - copied)
            chunk = length - copied;
        for (i = 0U; i < page_count; ++i) {
            if (page_addresses[i] == base)
                break;
        }
        if (i == page_count ||
            (page_access[i] & STARSTRUCK_VMM_USER_ACCESS_WRITE) == 0U)
            return 0;
        memcpy(page_memory[i] + offset, input + copied, chunk);
        copied += chunk;
    }
    return 1;
}

int starstruck_address_space_seal_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint32_t access)
{
    size_t i;
    ++seal_calls;
    if (!starstruck_address_space_validate(space) ||
        (fail_seal_call != 0 && seal_calls == (unsigned)fail_seal_call))
        return 0;
    for (i = 0U; i < page_count; ++i) {
        if (page_addresses[i] == virtual_address) {
            page_access[i] = access;
            return 1;
        }
    }
    return 0;
}

int starstruck_address_space_unmap_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address)
{
    size_t i, j;
    if (space != &fake_space)
        return 0;
    for (i = 0U; i < page_count; ++i) {
        if (page_addresses[i] != virtual_address)
            continue;
        for (j = i + 1U; j < page_count; ++j) {
            page_addresses[j - 1U] = page_addresses[j];
            page_access[j - 1U] = page_access[j];
            memcpy(page_memory[j - 1U], page_memory[j], PAGE_SIZE);
        }
        --page_count;
        memset(page_memory[page_count], 0, PAGE_SIZE);
        space->mapping_count = (uint32_t)page_count;
        return 1;
    }
    return 0;
}

int starstruck_address_space_unmap_user_pages(
    struct starstruck_address_space *space,
    const uint64_t virtual_addresses[],
    size_t requested_count)
{
    size_t i, j;
    if (space != &fake_space || virtual_addresses == NULL ||
        requested_count == 0U || requested_count > page_count ||
        space->execution_bindings != 0U)
        return 0;
    for (i = 0U; i < requested_count; ++i) {
        int found = 0;
        for (j = 0U; j < page_count; ++j) {
            if (page_addresses[j] == virtual_addresses[i])
                found = 1;
        }
        if (!found)
            return 0;
        for (j = 0U; j < i; ++j) {
            if (virtual_addresses[j] == virtual_addresses[i])
                return 0;
        }
    }
    for (i = requested_count; i > 0U; --i) {
        if (!starstruck_address_space_unmap_user_page(
                space, virtual_addresses[i - 1U]))
            return 0;
    }
    return 1;
}

static void reset_fixture(void)
{
    memset(&fake_space, 0, sizeof(fake_space));
    memset(page_memory, 0, sizeof(page_memory));
    memset(page_addresses, 0, sizeof(page_addresses));
    memset(page_access, 0, sizeof(page_access));
    fake_space.initialized = 1U;
    page_count = 0U;
    allocation_calls = 0U;
    fail_allocation_call = 0U;
    fail_copy = 0;
    fail_seal_call = 0;
    seal_calls = 0U;
}

static void make_image(uint8_t image[IMAGE_SIZE])
{
    uint8_t *ph;
    memset(image, 0, IMAGE_SIZE);
    image[0] = 0x7fU;
    image[1] = 'E';
    image[2] = 'L';
    image[3] = 'F';
    image[4] = 2U;
    image[5] = 1U;
    image[6] = 1U;
    put16(image + 16U, 2U);
    put16(image + 18U, 62U);
    put32(image + 20U, 1U);
    put64(image + 24U, TEST_RX + 4U);
    put64(image + 32U, 64U);
    put16(image + 52U, 64U);
    put16(image + 54U, 56U);
    put16(image + 56U, 2U);

    ph = image + 64U;
    put32(ph, 1U);
    put32(ph + 4U, PF_R | PF_X);
    put64(ph + 8U, 256U);
    put64(ph + 16U, TEST_RX);
    put64(ph + 32U, 8U);
    put64(ph + 40U, 32U);
    put64(ph + 48U, 1U);

    ph += 56U;
    put32(ph, 1U);
    put32(ph + 4U, PF_R | PF_W);
    put64(ph + 8U, 512U);
    put64(ph + 16U, TEST_RW);
    put64(ph + 32U, 4U);
    put64(ph + 40U, 64U);
    put64(ph + 48U, 1U);

    memset(image + 256U, 0x90, 8U);
    memcpy(image + 512U, "DATA", 4U);
}

static int find_page(uint64_t address)
{
    size_t i;
    uint64_t base = address & ~(uint64_t)(PAGE_SIZE - 1U);
    for (i = 0U; i < page_count; ++i) {
        if (page_addresses[i] == base)
            return (int)i;
    }
    return -1;
}

static void test_validates_and_loads_rx_and_rw_segments(void)
{
    uint8_t image[IMAGE_SIZE];
    struct starstruck_x64_user_elf_plan plan;
    uint64_t entry = 0U;
    int rx, rw;

    reset_fixture();
    make_image(image);
    assert(starstruck_x64_user_elf_validate(
        image, sizeof(image), &plan) == STARSTRUCK_X64_USER_ELF_OK);
    assert(plan.segment_count == 2U);
    assert(plan.total_page_count == 2U);
    assert(plan.entry_point == TEST_RX + 4U);
    assert(starstruck_x64_user_elf_load(
        &fake_space, image, sizeof(image), &entry) ==
        STARSTRUCK_X64_USER_ELF_OK);
    assert(entry == TEST_RX + 4U);
    assert(page_count == 2U);
    rx = find_page(TEST_RX);
    rw = find_page(TEST_RW);
    assert(rx >= 0 && rw >= 0);
    assert(page_access[rx] ==
        (STARSTRUCK_VMM_USER_ACCESS_READ |
         STARSTRUCK_VMM_USER_ACCESS_EXECUTE));
    assert(page_access[rw] ==
        (STARSTRUCK_VMM_USER_ACCESS_READ |
         STARSTRUCK_VMM_USER_ACCESS_WRITE));
    assert(page_memory[rx][0] == 0x90U);
    assert(page_memory[rx][7] == 0x90U);
    assert(page_memory[rx][8] == 0U);
    assert(memcmp(page_memory[rw], "DATA", 4U) == 0);
    assert(page_memory[rw][4] == 0U);
}

static void test_unloads_only_the_image_pages(void)
{
    uint8_t image[IMAGE_SIZE];
    uint64_t entry = 0U;
    uint64_t unrelated_physical = 0U;
    const uint64_t unrelated_page = TEST_RW + PAGE_SIZE;

    reset_fixture();
    make_image(image);
    assert(starstruck_address_space_allocate_user_page(
        &fake_space, unrelated_page, &unrelated_physical));
    assert(starstruck_x64_user_elf_load(
        &fake_space, image, sizeof(image), &entry) ==
        STARSTRUCK_X64_USER_ELF_OK);
    assert(page_count == 3U);
    assert(starstruck_x64_user_elf_unload(
        &fake_space, image, sizeof(image)) ==
        STARSTRUCK_X64_USER_ELF_OK);
    assert(page_count == 1U);
    assert(find_page(unrelated_page) >= 0);
    assert(find_page(TEST_RX) < 0);
    assert(find_page(TEST_RW) < 0);
}

static void test_unload_rejects_bound_or_invalid_image_without_mutation(void)
{
    uint8_t image[IMAGE_SIZE];
    uint64_t entry = 0U;

    reset_fixture();
    make_image(image);
    assert(starstruck_x64_user_elf_load(
        &fake_space, image, sizeof(image), &entry) ==
        STARSTRUCK_X64_USER_ELF_OK);
    fake_space.execution_bindings = 1U;
    assert(starstruck_x64_user_elf_unload(
        &fake_space, image, sizeof(image)) ==
        STARSTRUCK_X64_USER_ELF_ERROR_ARGUMENT);
    assert(page_count == 2U);
    fake_space.execution_bindings = 0U;
    image[0] = 0U;
    assert(starstruck_x64_user_elf_unload(
        &fake_space, image, sizeof(image)) ==
        STARSTRUCK_X64_USER_ELF_ERROR_FORMAT);
    assert(page_count == 2U);
}

static void test_rejects_writable_executable_and_non_executable_entry(void)
{
    uint8_t image[IMAGE_SIZE];
    struct starstruck_x64_user_elf_plan plan;

    make_image(image);
    put32(image + 64U + 4U, PF_R | PF_W | PF_X);
    assert(starstruck_x64_user_elf_validate(
        image, sizeof(image), &plan) ==
        STARSTRUCK_X64_USER_ELF_ERROR_SEGMENT);

    make_image(image);
    put32(image + 64U + 56U, 0x6474e551U);
    put32(image + 64U + 56U + 4U, PF_R | PF_X);
    assert(starstruck_x64_user_elf_validate(
        image, sizeof(image), &plan) ==
        STARSTRUCK_X64_USER_ELF_ERROR_SEGMENT);

    make_image(image);
    put64(image + 24U, TEST_RW + 1U);
    assert(starstruck_x64_user_elf_validate(
        image, sizeof(image), &plan) ==
        STARSTRUCK_X64_USER_ELF_ERROR_ENTRY);
}

static void test_rejects_page_overlap_and_out_of_range_segments(void)
{
    uint8_t image[IMAGE_SIZE];
    struct starstruck_x64_user_elf_plan plan;

    make_image(image);
    put64(image + 64U + 56U + 16U, TEST_RX + 0x100U);
    assert(starstruck_x64_user_elf_validate(
        image, sizeof(image), &plan) ==
        STARSTRUCK_X64_USER_ELF_ERROR_OVERLAP);

    make_image(image);
    put64(image + 64U + 16U,
        STARSTRUCK_ADDRESS_SPACE_USER_LIMIT - 16U);
    put64(image + 64U + 40U, 32U);
    assert(starstruck_x64_user_elf_validate(
        image, sizeof(image), &plan) ==
        STARSTRUCK_X64_USER_ELF_ERROR_BOUNDS);

    make_image(image);
    put64(image + 24U, STARSTRUCK_X64_USER_STACK_BASE + 4U);
    put64(image + 64U + 16U, STARSTRUCK_X64_USER_STACK_BASE);
    assert(starstruck_x64_user_elf_validate(
        image, sizeof(image), &plan) ==
        STARSTRUCK_X64_USER_ELF_ERROR_BOUNDS);
}

static void test_rolls_back_all_pages_on_allocation_copy_and_seal_failure(void)
{
    uint8_t image[IMAGE_SIZE];
    uint64_t entry = 0U;

    make_image(image);
    reset_fixture();
    fail_allocation_call = 2U;
    assert(starstruck_x64_user_elf_load(
        &fake_space, image, sizeof(image), &entry) ==
        STARSTRUCK_X64_USER_ELF_ERROR_MEMORY);
    assert(page_count == 0U);
    assert(fake_space.mapping_count == 0U);
    assert(entry == 0U);

    reset_fixture();
    fail_copy = 1;
    assert(starstruck_x64_user_elf_load(
        &fake_space, image, sizeof(image), &entry) ==
        STARSTRUCK_X64_USER_ELF_ERROR_MEMORY);
    assert(page_count == 0U);

    reset_fixture();
    fail_seal_call = 1;
    assert(starstruck_x64_user_elf_load(
        &fake_space, image, sizeof(image), &entry) ==
        STARSTRUCK_X64_USER_ELF_ERROR_MEMORY);
    assert(page_count == 0U);
}

int main(void)
{
    test_validates_and_loads_rx_and_rw_segments();
    test_unloads_only_the_image_pages();
    test_unload_rejects_bound_or_invalid_image_without_mutation();
    test_rejects_writable_executable_and_non_executable_entry();
    test_rejects_page_overlap_and_out_of_range_segments();
    test_rolls_back_all_pages_on_allocation_copy_and_seal_failure();
    return 0;
}
