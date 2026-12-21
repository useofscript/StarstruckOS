#ifndef STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_H
#define STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_H

#include <stddef.h>
#include <stdint.h>

#include "scheduler.h"
#include "user_elf.h"
#include "user_process.h"

enum starstruck_x64_user_process_elf_launch_result {
    STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_OK = 0,
    STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_ARGUMENT = 1,
    STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_ELF = 2,
    STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_PROCESS = 3,
    STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_SCHEDULE = 4,
    STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP = 5,
    STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_HANDLES = 6
};

struct starstruck_handle_table;

/* A kernel object reference to place in a new program's handle table. */
struct starstruck_x64_launch_handle {
    uint32_t kind;
    uint32_t rights;
    uint32_t object;
};

/*
 * Load a static ET_EXEC image, create its guarded argv/envp stack, prepare the
 * process descriptor, and register its ring-3 entry task.
 *
 * The address space remains caller-owned. On success, the process descriptor
 * must remain alive until its scheduler task has been reaped. On a failure
 * after process preparation, cleanup is attempted in ownership order: destroy
 * the unbound process (including its stack/reference), then unload the ELF
 * image. If cleanup itself fails, the function returns CLEANUP and leaves
 * remaining mappings intact rather than risking teardown beneath a live owner.
 *
 * If `handles` is not NULL, it is (re)initialized to an empty table and
 * attached to the process before it is scheduled, so the program starts with
 * its own handle table. Like the descriptor, the table storage is caller-owned
 * and must stay alive until the process is finished with
 * starstruck_x64_user_process_reap. If the table cannot be set up, the process
 * is destroyed and the image unloaded (HANDLES), or CLEANUP if that fails.
 *
 * `initial_handles` (with `handles` not NULL) are inserted in order, after the
 * empty table is attached and before the process is scheduled, so the program finds them at its first handles
 * (STARSTRUCK_HANDLE_FIRST, then the next slots). Each entry carries one
 * object reference that the caller hands over: on success the new table owns
 * it; on any failure the table is emptied again without releasing anything,
 * so the references stay with the caller.
 *
 * This schedules the process; the CPL0-to-CPL3 transition occurs only when the
 * caller runs the scheduler.
 */
int starstruck_x64_user_process_launch_elf(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    struct starstruck_handle_table *handles,
    struct starstruck_address_space *address_space,
    const void *image,
    size_t image_size,
    const char *const argv[],
    size_t argc,
    const char *const envp[],
    size_t envc,
    uint64_t requested_rflags,
    const struct starstruck_x64_launch_handle *initial_handles,
    size_t initial_handle_count,
    uint64_t *task_id_out);

#endif
