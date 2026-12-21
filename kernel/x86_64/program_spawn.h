#ifndef STARSTRUCK_X64_PROGRAM_SPAWN_H
#define STARSTRUCK_X64_PROGRAM_SPAWN_H

#include <stddef.h>
#include <stdint.h>

/*
 * Starting a program from an ELF image and handing it handles.
 *
 * The kernel keeps each started ("spawned") program in a child record: its
 * process descriptor, its handle table and its address space. Records are
 * not kept in a fixed array: each one takes two pages from the physical
 * memory manager when a program starts and gives them back when the program
 * is reaped, so no memory is held while no child programs run.
 *
 * Handles passed to a child are moved, not copied: the parent's handles are
 * closed and the child finds the same objects, with the same rights, at its
 * first handles (STARSTRUCK_HANDLE_FIRST, then the next ones), in the order
 * given. The object references move with them, so nothing is retained or
 * released. Everything is checked before anything changes: if the spawn
 * fails, the parent keeps its handles and no child exists.
 *
 * Single CPU, called with the scheduler idle or from a system call.
 */

#define STARSTRUCK_X64_SPAWN_MAX_CHILDREN 4U
#define STARSTRUCK_X64_SPAWN_MAX_HANDLES 8U
/* Largest image the spawn system call copies from a program's memory. */
#define STARSTRUCK_X64_SPAWN_MAX_IMAGE (64U * 1024U)
/* Page-table pages reserved for each child's address space. */
#define STARSTRUCK_X64_SPAWN_TABLE_PAGES 16U

#define STARSTRUCK_X64_SPAWN_EIO (-5)
#define STARSTRUCK_X64_SPAWN_E2BIG (-7)
#define STARSTRUCK_X64_SPAWN_ENOEXEC (-8)
#define STARSTRUCK_X64_SPAWN_EBADF (-9)
#define STARSTRUCK_X64_SPAWN_EAGAIN (-11)
#define STARSTRUCK_X64_SPAWN_ENOMEM (-12)
#define STARSTRUCK_X64_SPAWN_EFAULT (-14)
#define STARSTRUCK_X64_SPAWN_EINVAL (-22)

/* Values of last_failure_step. */
#define STARSTRUCK_X64_SPAWN_STEP_NONE 0U
#define STARSTRUCK_X64_SPAWN_STEP_RECORD 1U
#define STARSTRUCK_X64_SPAWN_STEP_ADDRESS_SPACE 2U
#define STARSTRUCK_X64_SPAWN_STEP_LAUNCH 3U

struct starstruck_x64_scheduler;
struct starstruck_vmm;
struct starstruck_pmm;
struct starstruck_handle_table;
struct starstruck_address_space;
struct starstruck_x64_spawned_program;

typedef void (*starstruck_x64_spawn_release_fn)(
    void *context, uint32_t kind, uint32_t object);

struct starstruck_x64_spawner {
    struct starstruck_x64_scheduler *scheduler;
    struct starstruck_vmm *kernel_vmm;
    struct starstruck_pmm *pmm;
    /* Drops object references when a child's handles are closed at reap. */
    starstruck_x64_spawn_release_fn release;
    void *release_context;
    struct starstruck_x64_spawned_program
        *children[STARSTRUCK_X64_SPAWN_MAX_CHILDREN];
    /* Where the last failed spawn stopped, for boot diagnostics. */
    uint32_t last_failure_step;
    int32_t last_launch_result;
    uint32_t initialized;
};

/* Returns 1 on success, 0 on bad arguments. */
int starstruck_x64_spawner_init(
    struct starstruck_x64_spawner *spawner,
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_vmm *kernel_vmm,
    struct starstruck_pmm *pmm,
    starstruck_x64_spawn_release_fn release,
    void *release_context);

/*
 * Start a program from a static ELF image in kernel memory and move
 * `handles[0..handle_count)` from `parent_handles` into it. The program is
 * scheduled but has not run yet. Returns 0 and its task id, or a negative
 * errno: -EINVAL bad arguments or too many handles, -EBADF a handle is
 * missing or listed twice, -EAGAIN all child records are in use, -ENOMEM no
 * memory, -ENOEXEC the image is not a valid program, -EIO cleanup after a
 * failure did not finish (the record is then kept back, never reused).
 */
int32_t starstruck_x64_spawn(
    struct starstruck_x64_spawner *spawner,
    const void *image,
    size_t image_size,
    struct starstruck_handle_table *parent_handles,
    const uint32_t handles[],
    size_t handle_count,
    uint64_t *task_id_out);

/*
 * The spawn system call's work: copy the handle list and the ELF image out
 * of the calling program's memory (`user_space`), then spawn as above. The
 * image goes into pages taken from the physical memory manager only for the
 * length of the call (the loader copies it into the child), then wiped and
 * given back. Returns 0 or a negative errno as starstruck_x64_spawn, plus
 * -EFAULT (unreadable memory) and -E2BIG (image over the limit).
 */
int32_t starstruck_x64_spawn_from_user(
    struct starstruck_x64_spawner *spawner,
    struct starstruck_address_space *user_space,
    struct starstruck_handle_table *parent_handles,
    uint64_t image,
    size_t image_size,
    uint64_t handles,
    size_t handle_count,
    uint64_t *task_id_out);

/*
 * Finish one child that has exited: reap it (closing its handles through
 * the release callback), destroy its address space and give its record's
 * pages back. Returns 1 with its task id and exit status, 0 if no child has
 * exited, or -EIO if cleanup failed (that child is then kept back).
 */
int32_t starstruck_x64_spawn_reap_exited(
    struct starstruck_x64_spawner *spawner,
    uint64_t *task_id_out,
    uint64_t *status_out);

/* Number of child programs that have not been reaped yet. */
uint32_t starstruck_x64_spawn_live_children(
    const struct starstruck_x64_spawner *spawner);

#endif
