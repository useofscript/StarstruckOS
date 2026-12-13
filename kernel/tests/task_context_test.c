#include "task_context.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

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
    puts("cooperative x86-64 task context and extended-state isolation tests passed.");
    return 0;
}
