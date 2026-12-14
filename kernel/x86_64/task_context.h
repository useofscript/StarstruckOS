#ifndef STARSTRUCK_X64_TASK_CONTEXT_H
#define STARSTRUCK_X64_TASK_CONTEXT_H

#include <stdint.h>

#include "xstate.h"

#define STARSTRUCK_X64_TASK_CONTEXT_STACK_MINIMUM 4096ULL
#define STARSTRUCK_X64_TASK_CONTEXT_ADDRESS_LIMIT 0x0000800000000000ULL
#define STARSTRUCK_X64_TASK_XSTATE_AREA_SIZE STARSTRUCK_X64_XSTATE_MAX_AREA_SIZE

typedef uint64_t (*starstruck_x64_task_entry)(void *argument);
typedef void (*starstruck_x64_task_exit)(uint64_t result);

enum starstruck_x64_task_context_flags {
    STARSTRUCK_X64_TASK_CONTEXT_PREPARED = 1U,
    STARSTRUCK_X64_TASK_CONTEXT_INITIAL = 2U,
    STARSTRUCK_X64_TASK_CONTEXT_SAVED = 4U
};

/*
 * Cooperative SysV AMD64 context. The switch preserves callee-saved integer
 * registers and the configured x87/SSE/AVX state with FXSAVE64 or XSAVE64.
 * The context and its 1024-byte state area are 64-byte aligned.
 */
struct __attribute__((aligned(64))) starstruck_x64_task_context {
    uint64_t rsp;
    uint64_t rip;
    uint64_t rbx;
    uint64_t rbp;
    uint64_t r12;
    uint64_t r13;
    uint64_t r14;
    uint64_t r15;
    uint64_t stack_base;
    uint64_t stack_size;
    uint64_t flags;
    uint8_t xstate_area[STARSTRUCK_X64_TASK_XSTATE_AREA_SIZE]
        __attribute__((aligned(64)));
};

int starstruck_x64_task_context_prepare_current(
    struct starstruck_x64_task_context *context,
    uint64_t stack_base,
    uint64_t stack_size);

int starstruck_x64_task_context_initialize(
    struct starstruck_x64_task_context *context,
    uint64_t stack_base,
    uint64_t stack_size,
    starstruck_x64_task_entry entry,
    void *argument,
    starstruck_x64_task_exit on_exit);

int starstruck_x64_task_context_valid(
    const struct starstruck_x64_task_context *context);

/*
 * Save the current integer and extended processor state and transfer to a prepared
 * context. The caller must provide the exact bounds of the active stack.
 */
int starstruck_x64_task_context_switch(
    struct starstruck_x64_task_context *current,
    struct starstruck_x64_task_context *next);

#endif
