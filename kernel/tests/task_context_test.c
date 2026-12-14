#include "task_context.h"
#include "kernel_stack.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

/* Task-context tests do not exercise the resource-owning task runtime. */
int starstruck_vrange_validate(const struct starstruck_vrange_allocator *ranges)
{
    (void)ranges;
    return 1;
}

int starstruck_vrange_alloc(
    struct starstruck_vrange_allocator *allocator,
    uint64_t page_count,
    uint64_t *virtual_base_out)
{
    (void)allocator;
    (void)page_count;
    (void)virtual_base_out;
    return 1;
}

int starstruck_vrange_free(
    struct starstruck_vrange_allocator *allocator,
    uint64_t virtual_base,
    uint64_t page_count)
{
    (void)allocator;
    (void)virtual_base;
    (void)page_count;
    return 1;
}

int starstruck_pmm_validate(const void *pmm)
{
    (void)pmm;
    return 1;
}

void starstruck_kernel_stack_backing_init(void *backing)
{
    (void)backing;
}

int starstruck_kernel_stack_backing_validate(const void *backing, const void *ranges)
{
    (void)backing;
    (void)ranges;
    return 1;
}

int starstruck_kernel_stack_backing_reserve(
    void *backing, void *ranges, void *pmm, void *vmm, uint64_t stack_pages)
{
    (void)backing;
    (void)ranges;
    (void)pmm;
    (void)vmm;
    (void)stack_pages;
    return 1;
}

int starstruck_kernel_stack_backing_release(void *backing, void *ranges, void *pmm, void *vmm)
{
    (void)backing;
    (void)ranges;
    (void)pmm;
    (void)vmm;
    return 1;
}

int starstruck_kernel_stack_validate(
    const struct starstruck_kernel_stack *stack,
    const struct starstruck_vrange_allocator *ranges)
{
    (void)stack;
    (void)ranges;
    return 1;
}

int starstruck_kernel_stack_reserve(
    struct starstruck_kernel_stack *stack,
    struct starstruck_vrange_allocator *ranges,
    uint64_t usable_stack_pages)
{
    (void)stack;
    (void)ranges;
    (void)usable_stack_pages;
    return 1;
}

int starstruck_kernel_stack_release(
    struct starstruck_kernel_stack *stack,
    struct starstruck_vrange_allocator *ranges)
{
    (void)stack;
    (void)ranges;
    return 1;
}

int starstruck_pmm_alloc_page(void *pmm, uint64_t *physical_address_out)
{
    (void)pmm;
    (void)physical_address_out;
    return 1;
}

int starstruck_pmm_free_page(void *pmm, uint64_t physical_address)
{
    (void)pmm;
    (void)physical_address;
    return 1;
}

int starstruck_vmm_map_page(void *vmm, void *pmm, uint64_t physical_address, uint64_t virtual_address)
{
    (void)vmm;
    (void)pmm;
    (void)physical_address;
    (void)virtual_address;
    return 1;
}

int starstruck_vmm_unmap_page(void *vmm, void *pmm, uint64_t physical_address, uint64_t virtual_address)
{
    (void)vmm;
    (void)pmm;
    (void)physical_address;
    (void)virtual_address;
    return 1;
}

static struct starstruck_x64_task_context main_context;
static struct starstruck_x64_task_context worker_context;
static uint8_t worker_stack[16U * 1024U] __attribute__((aligned(4096)));
static volatile uint32_t worker_stage;
static volatile uint64_t worker_result;

static void xmm15_set(uint32_t value)
{
    __asm__ __volatile__("movd %0, %%xmm15" : : "r"(value) : "xmm15");
}

static uint32_t xmm15_get(void)
{
    uint32_t value;
    __asm__ __volatile__("movd %%xmm15, %0" : "=r"(value));
    return value;
}

static uint64_t worker_entry(void *argument)
{
    assert(argument == (void *)(uintptr_t)0x1234U);
    assert(xmm15_get() == 0U);
    xmm15_set(0x22222222U);
    worker_stage = 1U;
    assert(starstruck_x64_task_context_switch(&worker_context, &main_context));
    assert(xmm15_get() == 0x22222222U);
    worker_stage = 2U;
    return 0xA55A1234ULL;
}

static void worker_exit(uint64_t result)
{
    assert(xmm15_get() == 0x22222222U);
    worker_result = result;
    assert(starstruck_x64_task_context_switch(&worker_context, &main_context));
    __builtin_trap();
}

static void test_cooperative_switch_and_resume(void)
{
    uintptr_t marker = (uintptr_t)&marker;
    uint64_t stack_base = (uint64_t)((marker & ~(uintptr_t)0xFFFU) - 0x100000U);

    assert(starstruck_x64_task_context_prepare_current(
        &main_context, stack_base, 0x200000U));
    assert(starstruck_x64_task_context_initialize(
        &worker_context,
        (uint64_t)(uintptr_t)worker_stack,
        sizeof(worker_stack),
        worker_entry,
        (void *)(uintptr_t)0x1234U,
        worker_exit));
    assert(starstruck_x64_task_context_valid(&worker_context));
    assert(((uintptr_t)main_context.xstate_area & 0x3FU) == 0U);
    assert(((uintptr_t)worker_context.xstate_area & 0x3FU) == 0U);
    assert(*(const uint16_t *)(const void *)worker_context.xstate_area == 0x037FU);
    assert(*(const uint32_t *)(const void *)(worker_context.xstate_area + 24U) == 0x1F80U);

    worker_stage = 0U;
    worker_result = 0U;
    xmm15_set(0x11111111U);
    assert(starstruck_x64_task_context_switch(&main_context, &worker_context));
    assert(worker_stage == 1U);
    assert(worker_result == 0U);
    assert(xmm15_get() == 0x11111111U);
    assert(starstruck_x64_task_context_valid(&worker_context));

    assert(starstruck_x64_task_context_switch(&main_context, &worker_context));
    assert(worker_stage == 2U);
    assert(worker_result == 0xA55A1234ULL);
    assert(xmm15_get() == 0x11111111U);
    assert(starstruck_x64_task_context_valid(&main_context));
    assert(starstruck_x64_task_context_valid(&worker_context));
}

 
static uint64_t main_ymm15[4];
static uint64_t worker_ymm15[4];
static uint32_t avx_worker_stage;

static void ymm15_set(const uint64_t value[4])
{
    __asm__ __volatile__("vmovdqu (%0), %%ymm15" : : "r"(value) : "memory");
}

static void ymm15_get(uint64_t value[4])
{
    __asm__ __volatile__("vmovdqu %%ymm15, (%0)" : : "r"(value) : "memory");
}

static int host_xsave_avx_available(uint32_t *area_size)
{
    uint32_t eax, ebx, ecx, edx;
    uint32_t max_leaf;
    uint32_t low, high;
    uint64_t xcr0, supported;

    __asm__ __volatile__("cpuid"
        : "=a"(max_leaf), "=b"(ebx), "=c"(ecx), "=d"(edx)
        : "a"(0U), "c"(0U));
    if (max_leaf < 0xDU)
        return 0;
    __asm__ __volatile__("cpuid"
        : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
        : "a"(1U), "c"(0U));
    if ((ecx & ((1U << 26) | (1U << 27) | (1U << 28))) !=
        ((1U << 26) | (1U << 27) | (1U << 28)))
        return 0;
    __asm__ __volatile__("xgetbv"
        : "=a"(low), "=d"(high)
        : "c"(0U));
    xcr0 = (uint64_t)low | ((uint64_t)high << 32);
    if ((xcr0 & 7U) != 7U)
        return 0;
    __asm__ __volatile__("cpuid"
        : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
        : "a"(0xDU), "c"(0U));
    supported = (uint64_t)eax | ((uint64_t)edx << 32);
    if ((supported & 7U) != 7U)
        return 0;
    __asm__ __volatile__("cpuid"
        : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
        : "a"(0xDU), "c"(2U));
    if (eax < 256U || ebx < STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE ||
        ebx > STARSTRUCK_X64_XSTATE_MAX_AREA_SIZE ||
        eax > STARSTRUCK_X64_XSTATE_MAX_AREA_SIZE - ebx)
        return 0;
    *area_size = ebx + eax;
    return 1;
}

static uint64_t avx_worker_entry(void *argument)
{
    uint64_t actual[4] = {0U, 0U, 0U, 0U};
    assert(argument == (void *)(uintptr_t)0x5678U);
    ymm15_get(actual);
    assert(actual[0] == 0U && actual[1] == 0U &&
           actual[2] == 0U && actual[3] == 0U);
    ymm15_set(worker_ymm15);
    avx_worker_stage = 1U;
    assert(starstruck_x64_task_context_switch(&worker_context, &main_context));
    ymm15_get(actual);
    assert(actual[0] == worker_ymm15[0] && actual[1] == worker_ymm15[1] &&
           actual[2] == worker_ymm15[2] && actual[3] == worker_ymm15[3]);
    avx_worker_stage = 2U;
    return 0xA55A5678ULL;
}

static void avx_worker_exit(uint64_t result)
{
    uint64_t actual[4];
    ymm15_get(actual);
    assert(actual[0] == worker_ymm15[0] && actual[1] == worker_ymm15[1] &&
           actual[2] == worker_ymm15[2] && actual[3] == worker_ymm15[3]);
    worker_result = result;
    assert(starstruck_x64_task_context_switch(&worker_context, &main_context));
    __builtin_trap();
}

static void test_avx_state_if_supported(void)
{
    uint32_t area_size;
    uint64_t stack_marker = (uint64_t)(uintptr_t)&area_size;
    uint64_t stack_base = (stack_marker & ~0xFFFULL) - 0x100000ULL;
    uint64_t actual[4];

    if (!host_xsave_avx_available(&area_size))
        return;

    starstruck_x64_xstate_mode = STARSTRUCK_X64_XSTATE_XSAVE;
    starstruck_x64_xstate_mask = STARSTRUCK_X64_XCR0_LEGACY |
        STARSTRUCK_X64_XCR0_AVX;
    starstruck_x64_xstate_area_size = area_size;

    main_ymm15[0] = 0x1111111122222222ULL;
    main_ymm15[1] = 0x3333333344444444ULL;
    main_ymm15[2] = 0x5555555566666666ULL;
    main_ymm15[3] = 0x7777777788888888ULL;
    worker_ymm15[0] = 0xA1A2A3A4A5A6A7A8ULL;
    worker_ymm15[1] = 0xB1B2B3B4B5B6B7B8ULL;
    worker_ymm15[2] = 0xC1C2C3C4C5C6C7C8ULL;
    worker_ymm15[3] = 0xD1D2D3D4D5D6D7D8ULL;

    assert(starstruck_x64_task_context_prepare_current(
        &main_context, stack_base, 0x200000U));
    assert(starstruck_x64_task_context_initialize(
        &worker_context, (uint64_t)(uintptr_t)worker_stack,
        sizeof(worker_stack), avx_worker_entry,
        (void *)(uintptr_t)0x5678U, avx_worker_exit));

    avx_worker_stage = 0U;
    worker_result = 0U;
    ymm15_set(main_ymm15);
    assert(starstruck_x64_task_context_switch(&main_context, &worker_context));
    assert(avx_worker_stage == 1U);
    ymm15_get(actual);
    assert(actual[0] == main_ymm15[0] && actual[1] == main_ymm15[1] &&
           actual[2] == main_ymm15[2] && actual[3] == main_ymm15[3]);

    assert(starstruck_x64_task_context_switch(&main_context, &worker_context));
    assert(avx_worker_stage == 2U && worker_result == 0xA55A5678ULL);
    ymm15_get(actual);
    assert(actual[0] == main_ymm15[0] && actual[1] == main_ymm15[1] &&
           actual[2] == main_ymm15[2] && actual[3] == main_ymm15[3]);

    starstruck_x64_xstate_mode = STARSTRUCK_X64_XSTATE_FXSAVE;
    starstruck_x64_xstate_mask = STARSTRUCK_X64_XCR0_LEGACY;
    starstruck_x64_xstate_area_size = STARSTRUCK_X64_XSAVE_LEGACY_AREA_SIZE;
}

static void test_reject_invalid_contexts(void)
{
    struct starstruck_x64_task_context invalid = {0};
    assert(!starstruck_x64_task_context_prepare_current(&invalid, 0x1001U, 0x4000U));
    assert(!starstruck_x64_task_context_prepare_current(&invalid, 0x2000U, 0x1000U - 1U));
    assert(!starstruck_x64_task_context_prepare_current(&invalid, 0x2000U, 0x5001U));
    assert(!starstruck_x64_task_context_initialize(
        &invalid, 0x2000U, 0x4000U, NULL, NULL, worker_exit));
    assert(!starstruck_x64_task_context_valid(NULL));
    assert(!starstruck_x64_task_context_switch(NULL, &worker_context));
    assert(!starstruck_x64_task_context_switch(&worker_context, &worker_context));

    invalid.stack_base = 0x2000U;
    invalid.stack_size = 0x4000U;
    invalid.rsp = 0x2010U;
    invalid.rip = 0x3000U;
    invalid.flags = STARSTRUCK_X64_TASK_CONTEXT_PREPARED |
        STARSTRUCK_X64_TASK_CONTEXT_INITIAL;
    assert(!starstruck_x64_task_context_valid(&invalid));
}

int main(void)
{
    test_cooperative_switch_and_resume();
    test_reject_invalid_contexts();
    test_avx_state_if_supported();
    puts("cooperative x86-64 task context and extended-state isolation tests passed.");
    return 0;
}
