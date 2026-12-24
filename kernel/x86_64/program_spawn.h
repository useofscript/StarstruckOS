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
 * A parent can also get a process object for its child (a handle of kind
 * PROCESS in the system call). Through it the parent waits for the child's
 * exit status. The child record then stays until both have happened: the
 * child has exited and been reaped, and the last process handle is closed.
 * A record nobody holds a handle to is freed as soon as the child is reaped.
 * Object ids carry a generation, so an old id never reaches a new child.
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
#define STARSTRUCK_X64_SPAWN_EAGAIN_WAIT (-11)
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
    /* Bumped each time a slot is freed; part of each process object id. */
    uint32_t generations[STARSTRUCK_X64_SPAWN_MAX_CHILDREN];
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
 * scheduled but has not run yet. With `process_object_out` not NULL it also
 * returns a process object id holding one reference (for the caller's
 * handle); with NULL the kernel alone looks after the child. Returns 0 and
 * its task id, or a negative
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
    uint64_t *task_id_out,
    uint32_t *process_object_out);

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
    uint64_t *task_id_out,
    uint32_t *process_object_out);

/* Process objects: a reference per handle; see the top of this file. */
int starstruck_x64_spawn_object_retain(
    struct starstruck_x64_spawner *spawner, uint32_t object);
void starstruck_x64_spawn_object_release(
    struct starstruck_x64_spawner *spawner, uint32_t object);

/*
 * The child's exit status: 0 and the status once it has exited (reaping it
 * now if the kernel has not yet), -EAGAIN while it runs, -EBADF for an id
 * that names no child, -EIO if reaping failed.
 */
int32_t starstruck_x64_spawn_object_wait(
    struct starstruck_x64_spawner *spawner, uint32_t object,
    uint64_t *status_out);

/*
 * The exit status of a child ended by process_kill: -9 as a u64, so a
 * parent can tell it from a normal exit (a program could still choose to
 * exit with this value itself).
 */
#define STARSTRUCK_X64_SPAWN_KILLED_STATUS 0xFFFFFFFFFFFFFFF7ULL

/*
 * End a child that is still running: it becomes a zombie with
 * STARSTRUCK_X64_SPAWN_KILLED_STATUS and is reaped as usual (its handles
 * close then, and a parent asleep in process_wait is woken). Returns 0 with
 * its task id (also when it had already ended), -EBADF for an id that names
 * no child, -EINVAL if it is the program running now, -EIO if its cleanup
 * failed earlier.
 */
int32_t starstruck_x64_spawn_object_kill(
    struct starstruck_x64_spawner *spawner, uint32_t object,
    uint64_t *task_id_out);

/*
 * Ask to be woken when the kernel reaps this child: the task `task_id`
 * (about to go to sleep in process_wait) is woken by
 * starstruck_x64_spawn_reap_exited once the child is finished, and should
 * then wait again. Returns 1, or 0 if the id names no running child (it has
 * already been reaped, cleanup failed, or no such child).
 */
int starstruck_x64_spawn_object_watch(
    struct starstruck_x64_spawner *spawner, uint32_t object,
    uint64_t task_id);

/*
 * Finish one child that has exited: reap it (closing its handles through
 * the release callback), destroy its address space and wake a task asleep
 * waiting for it; its record's pages
 * go back too unless a process handle still holds it (the status then waits
 * there for the parent). Returns 1 with its task id and exit status, 0 if
 * no child has exited, or -EIO if cleanup failed (that child is then kept
 * back).
 */
int32_t starstruck_x64_spawn_reap_exited(
    struct starstruck_x64_spawner *spawner,
    uint64_t *task_id_out,
    uint64_t *status_out);

/* Number of child records in use (running, or kept for a process handle). */
uint32_t starstruck_x64_spawn_live_children(
    const struct starstruck_x64_spawner *spawner);

/* Non-zero if task_id is a program this spawner started that has not been cleaned up. */
int starstruck_x64_spawn_has_live_task(
    const struct starstruck_x64_spawner *spawner, uint64_t task_id);

/*
 * Children `parent_task_id` started that are not yet reaped (running, or
 * ended and waiting to be cleaned up); 0 for the kernel (id 0).
 */
uint32_t starstruck_x64_spawn_children_of(
    const struct starstruck_x64_spawner *spawner, uint64_t parent_task_id);

struct starstruck_program_limits;

/*
 * A spawned program's limits (program_limits.h), by its task id. Returns 0
 * when the task is not a live spawned program (the kernel started it, or it
 * ended): such a program has the default limits.
 */
int starstruck_x64_spawn_limits_of(
    const struct starstruck_x64_spawner *spawner,
    uint64_t task_id,
    struct starstruck_program_limits *limits_out);

/* Sets a live spawned program's limits. Returns 0 when there is none. */
int starstruck_x64_spawn_set_limits(
    struct starstruck_x64_spawner *spawner,
    uint64_t task_id,
    const struct starstruck_program_limits *limits);

#endif
