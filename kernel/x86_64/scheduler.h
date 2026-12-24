#ifndef STARSTRUCK_X64_SCHEDULER_H
#define STARSTRUCK_X64_SCHEDULER_H

#include <stddef.h>
#include <stdint.h>

#include "task_runtime.h"
#include "tss.h"
#include "user_process.h"

struct starstruck_x64_scheduler;
struct starstruck_address_space;

#define STARSTRUCK_X64_SCHEDULER_MAX_TASKS STARSTRUCK_TASK_RUNTIME_MAX_COUNT
/* Top 8 KiB is reserved for CPL3-to-CPL0 interrupt/syscall frames. */
#define STARSTRUCK_X64_USER_INTERRUPT_STACK_RESERVE 8192ULL
/*
 * A user program that keeps the processor is paused after this many timer
 * ticks in a row (2 ticks of the 100 Hz timer: 10 to 20 ms).
 */
#define STARSTRUCK_X64_SCHEDULER_SLICE_TICKS 2U

struct starstruck_x64_scheduler_task {
    struct starstruck_x64_scheduler *scheduler;
    starstruck_x64_task_entry entry;
    void *argument;
    struct starstruck_x64_task_context *context;
    struct starstruck_address_space *address_space;
    struct starstruck_x64_user_process *user_process;
    struct starstruck_x64_user_process user_process_snapshot;
    uint64_t id;
    uint64_t exit_status;
    /* Timed sleep: tick to wake at (0 = none), and whether that woke it. */
    uint64_t wake_at_tick;
    uint8_t woke_by_deadline;
    /* Paused: never picked to run, even when ready, until resumed. */
    uint8_t suspended;
    /* Timer ticks that found this program running (its processor time). */
    uint64_t cpu_ticks;
    /*
     * Processor-time budget: ticks it may run per window (0: no budget),
     * ticks used in this window, and whether it waits for the next one.
     */
    uint32_t cpu_share;
    uint32_t window_ticks;
    uint8_t throttled;
    uint8_t exit_status_valid;
    uint8_t occupied;
};

struct starstruck_x64_scheduler {
    struct starstruck_task_runtime *runtime;
    struct starstruck_x64_task_context bootstrap_context;
    struct starstruck_x64_scheduler_task tasks[STARSTRUCK_X64_SCHEDULER_MAX_TASKS];
    struct starstruck_x64_scheduler_task *current;
    uint64_t pending_outgoing_id;
    uint64_t current_task_id;
    struct starstruck_x64_tss *tss;
    struct starstruck_vmm *kernel_vmm;
    uint64_t active_cr3;
    /* Timer slices: which task the count is for, its ticks, and pauses so far. */
    uint64_t slice_task_id;
    uint64_t preemptions;
    uint32_t slice_ticks;
    /*
     * Processor-time budgets: the window length in ticks (100: one second),
     * when this window started, and how often a program hit its budget.
     */
    uint32_t cpu_window_length;
    uint64_t cpu_window_start;
    uint64_t throttles;
    uint8_t tss_configured;
    uint8_t cr3_switching_enabled;
    uint8_t initialized;
};

/*
 * Single-CPU cooperative scheduler core. The bootstrap context is the idle
 * context: when no task is runnable, execution returns to the caller of run().
 * All APIs must be serialized on the bootstrap/task execution path.
 */
int starstruck_x64_scheduler_init(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_task_runtime *runtime,
    uint64_t bootstrap_stack_base,
    uint64_t bootstrap_stack_size);

/* Configure the TSS RSP0 to follow the currently executing task stack. */
int starstruck_x64_scheduler_configure_tss(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_tss *tss);

/* Enable address-space CR3 switching using the runtime kernel VMM root. */
int starstruck_x64_scheduler_configure_kernel_vmm(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_vmm *kernel_vmm);

int starstruck_x64_scheduler_create(
    struct starstruck_x64_scheduler *scheduler,
    starstruck_x64_task_entry entry,
    void *argument,
    uint64_t *task_id_out);

/* Create a kernel task that executes with the supplied address space active. */
int starstruck_x64_scheduler_create_in_address_space(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_address_space *address_space,
    starstruck_x64_task_entry entry,
    void *argument,
    uint64_t *task_id_out);

/*
 * Bind a validated user-process descriptor to a scheduler-owned kernel task.
 * The task runs its supplied kernel entry under the process address space;
 * this is not yet a ring-3 launch and does not execute IRETQ.
 */
int starstruck_x64_scheduler_create_user_process(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    starstruck_x64_task_entry kernel_entry,
    void *argument,
    uint64_t *task_id_out);

/* Run until a task yields/blocks/exits back to the bootstrap context. */
int starstruck_x64_scheduler_run(
    struct starstruck_x64_scheduler *scheduler);

/* Valid only from a currently running scheduler task. */
int starstruck_x64_scheduler_yield_current(
    struct starstruck_x64_scheduler *scheduler);

/* Exit a currently running, validated private-address-space user process. */
void starstruck_x64_scheduler_exit_user_process(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t status) __attribute__((noreturn));

/*
 * Kernel work on another program's address space, such as loading a new
 * program from inside a system call, writes that space's pages through the
 * kernel's own mappings. address_space allows this only while the kernel's
 * page tables or the target's own are active, not a third program's. So
 * such work runs between enter and leave: enter saves the active page-table
 * root and the interrupt flag, turns interrupts off and switches to the
 * kernel's root; leave switches back and restores both. The scheduler's
 * record of the active root stays true throughout. Nothing may yield or
 * touch the previous program's memory in between.
 */
struct starstruck_x64_kernel_root_section {
    uint64_t saved_root;
    uint64_t interrupt_flags;
    uint32_t active;
};

int starstruck_x64_scheduler_enter_kernel_root(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_kernel_root_section *section);
void starstruck_x64_scheduler_leave_kernel_root(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_kernel_root_section *section);

/* Read a completed user-process status before its task is reaped. */
int starstruck_x64_scheduler_get_exit_status(
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id,
    uint64_t *status_out);
/*
 * Called by the timer interrupt, after the interrupt is acknowledged.
 * interrupted_user says the tick stopped ring-3 code; kernel code, including
 * system calls and kernel tasks, is never paused here. Once the current user
 * program has had STARSTRUCK_X64_SCHEDULER_SLICE_TICKS ticks in a row, it
 * stays ready and the processor goes back to the bootstrap (idle) context,
 * which runs the next ready task in turn through run(). The program resumes
 * later from this call, which returns 1. Returns 0 when nothing was paused.
 */
int starstruck_x64_scheduler_timer_tick(
    struct starstruck_x64_scheduler *scheduler,
    int interrupted_user);

/*
 * End another user program that is not running right now (ready, paused by
 * the timer, or asleep): it becomes a zombie with `status`, as if it had
 * exited, and is reaped as usual. Returns 1 once the task has ended (now, or
 * earlier), 0 if it is not a user program or is the one running (a program
 * cannot be killed from inside itself).
 */
int starstruck_x64_scheduler_kill_user_process(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id,
    uint64_t status);

int starstruck_x64_scheduler_block_current(
    struct starstruck_x64_scheduler *scheduler);

/*
 * Processor time a program has used: the 100 Hz timer ticks that found it
 * running in user mode (docs/architecture/service-manager.md, step 1).
 * Returns 1 with *ticks_out set, 0 for an unknown task.
 */
/*
 * Processor-time budgets (docs/architecture/service-manager.md, step 2). A
 * user program with a share of N runs at most N timer ticks per window; at
 * the Nth it is paused ("throttled") until the window ends, then carries on
 * where it was. Share 0 means no budget. The bootstrap loop calls
 * roll_cpu_window() with the tick count; it starts a new window once the
 * last one is cpu_window_length ticks old and lets every throttled program
 * run again. Returns how many throttled programs it let run again (0 also
 * when the window is not over yet).
 */
#define STARSTRUCK_X64_CPU_WINDOW_TICKS 100U
int starstruck_x64_scheduler_set_cpu_share(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id,
    uint32_t share);
int starstruck_x64_scheduler_roll_cpu_window(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t now_tick);

int starstruck_x64_scheduler_cpu_ticks(
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id,
    uint64_t *ticks_out);

/*
 * Pause or resume another user program that is not the one running. A
 * paused program is never picked to run; wakes still reach it (it becomes
 * ready), so it carries on where it was once resumed. Pausing twice or
 * resuming a running program is harmless. Returns 1 when the program is
 * paused (or resumed) afterwards, 0 if it is not a live user program or is
 * the one running.
 */
int starstruck_x64_scheduler_suspend_user_process(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id);
int starstruck_x64_scheduler_resume_user_process(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id);

/*
 * Timed sleep: block the running task until it is woken or until the timer
 * count reaches `deadline_tick`, whichever comes first. Nothing fires from
 * the timer interrupt: the bootstrap loop calls wake_expired() with the
 * current count each time it runs (at least every tick), so the sleep ends
 * at most about one tick late.
 *
 * Returns STARSTRUCK_X64_SLEEP_WOKEN when woken, STARSTRUCK_X64_SLEEP_DEADLINE
 * when the deadline passed (also at once, without blocking, when
 * `deadline_tick` <= `now_tick`), and 0 on failure. `deadline_tick` must not
 * be 0.
 */
#define STARSTRUCK_X64_SLEEP_WOKEN 1
#define STARSTRUCK_X64_SLEEP_DEADLINE 2
int starstruck_x64_scheduler_block_current_until(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t now_tick,
    uint64_t deadline_tick);

/*
 * From the bootstrap context only: wake every task asleep in a timed sleep
 * whose deadline is at or before `now_tick`. Returns how many it woke.
 */
uint32_t starstruck_x64_scheduler_wake_expired(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t now_tick);

int starstruck_x64_scheduler_wake(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id);

/*
 * Permanently fault the currently executing task. This is restricted to a
 * task with a validated private address space and never returns; the caller
 * must be on that task's kernel stack (for example, after a CPL3 exception).
 */
void starstruck_x64_scheduler_fault_current(
    struct starstruck_x64_scheduler *scheduler) __attribute__((noreturn));

/* Reaping is restricted to the bootstrap context, after switch-off acknowledgement. */
int starstruck_x64_scheduler_reap(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id);

#endif
