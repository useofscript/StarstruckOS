#ifndef STARSTRUCK_X86_64_USER_PROCESS_STATE_H
#define STARSTRUCK_X86_64_USER_PROCESS_STATE_H

/*
 * PRIVATE layout of struct starstruck_x64_user_process.
 *
 * Only the process lifecycle implementation (user_process.c, user_entry.c)
 * and host tests may include this header. `make test-x64-user-process-private`
 * fails the build if any other kernel source includes it. Every other caller
 * must use the functions in user_process.h.
 */

#include <stdint.h>

#include "address_space.h"
#include "user_iret_frame.h"
#include "user_process.h"

struct starstruck_x64_scheduler;
struct starstruck_handle_table;

/*
 * may_alias: the public type is an opaque byte array, and this view is the
 * only way its fields are read or written.
 */
struct __attribute__((may_alias)) starstruck_x64_user_process_state {
    struct starstruck_address_space *address_space;
    /* Caller-owned; NULL until attach_handles. Kept out of the descriptor
     * itself so scheduler snapshots stay small. */
    struct starstruck_handle_table *handles;
    struct starstruck_x64_user_iret_frame initial_frame;
    uint64_t entry;
    uint64_t stack_pointer;
    uint64_t owned_stack_base;
    uint64_t owned_stack_top;
    uint32_t owned_stack_page_count;
    uint8_t owns_stack;
    struct starstruck_x64_scheduler *scheduler;
    uint64_t scheduler_task_id;
    uint8_t task_bound;
    uint8_t initialized;
};

/* The opaque storage must hold exactly this layout, with matching alignment. */
_Static_assert(sizeof(struct starstruck_x64_user_process_state) ==
        STARSTRUCK_X64_USER_PROCESS_STORAGE_BYTES,
    "user process storage size must match its private layout");
_Static_assert(_Alignof(struct starstruck_x64_user_process) >=
        _Alignof(struct starstruck_x64_user_process_state),
    "user process storage alignment must cover its private layout");

static inline struct starstruck_x64_user_process_state *
starstruck_x64_user_process_state(struct starstruck_x64_user_process *process)
{
    return (struct starstruck_x64_user_process_state *)(void *)process;
}

static inline const struct starstruck_x64_user_process_state *
starstruck_x64_user_process_state_const(
    const struct starstruck_x64_user_process *process)
{
    return (const struct starstruck_x64_user_process_state *)(const void *)process;
}

#endif
