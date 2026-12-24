#include "program_spawn.h"

#include "address_space.h"
#include "handle_table.h"
#include "pmm.h"
#include "program_limits.h"
#include "scheduler.h"
#include "user_process.h"
#include "user_process_elf_launch.h"
#include "user_process_reap.h"
#include "vmm.h"

#define SPAWN_RECORD_PAGES 2U

struct starstruck_x64_spawned_program {
    /* Must start zeroed: starstruck_address_space_create requires it. */
    struct starstruck_address_space space;
    struct starstruck_x64_user_process process;
    struct starstruck_handle_table handles;
    uint64_t task_id;
    uint64_t record_physical;
    uint64_t exit_status;
    /* Process handles that name this child. */
    uint32_t handle_references;
    /* Set once the task is reaped and the address space destroyed. */
    uint32_t reaped;
    /* Set when cleanup failed: the record is kept back and never reused. */
    uint32_t broken;
    /* A task asleep until this child is reaped, or 0 (no task has id 0). */
    uint64_t waiter_task_id;
    /* The program that started it (its limit counts it), or 0: the kernel. */
    uint64_t parent_task_id;    /* Its limits (program_limits.h); the defaults until set. */
    struct starstruck_program_limits limits;
};

#define SPAWN_OBJECT_SLOT_MASK 0xFFU
#define SPAWN_OBJECT_GENERATION_SHIFT 8U
#define SPAWN_OBJECT_GENERATION_MASK 0x00FFFFFFU

_Static_assert(sizeof(struct starstruck_x64_spawned_program) <=
    SPAWN_RECORD_PAGES * STARSTRUCK_VMM_PAGE_SIZE,
    "a child record must fit in its pages");

static void zero_record(struct starstruck_x64_spawned_program *record)
{
    volatile uint8_t *bytes = (volatile uint8_t *)record;
    size_t i;
    for (i = 0U; i < sizeof(*record); ++i)
        bytes[i] = 0U;
}

/* Contiguous kernel pages, mapped at their physical address, or 0. */
static uint64_t kernel_pages_alloc(
    struct starstruck_x64_spawner *spawner, uint32_t page_count)
{
    uint64_t physical = 0U;
    uint32_t mapped = 0U;

    if (!starstruck_pmm_alloc_contiguous(
            spawner->pmm, page_count, &physical) || physical == 0U)
        return 0U;
    for (; mapped < page_count; ++mapped) {
        if (!starstruck_vmm_map_allocated_page(spawner->kernel_vmm, spawner->pmm,
                physical + (uint64_t)mapped * STARSTRUCK_VMM_PAGE_SIZE))
            break;
    }
    if (mapped != page_count) {
        while (mapped > 0U) {
            --mapped;
            (void)starstruck_vmm_unmap_allocated_page(spawner->kernel_vmm,
                spawner->pmm,
                physical + (uint64_t)mapped * STARSTRUCK_VMM_PAGE_SIZE);
        }
        (void)starstruck_pmm_free_contiguous(spawner->pmm, physical, page_count);
        return 0U;
    }
    return physical;
}

static int kernel_pages_free(
    struct starstruck_x64_spawner *spawner, uint64_t physical,
    uint32_t page_count)
{
    uint32_t i;

    for (i = 0U; i < page_count; ++i) {
        if (!starstruck_vmm_unmap_allocated_page(spawner->kernel_vmm,
                spawner->pmm, physical + (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE))
            return 0;
    }
    return starstruck_pmm_free_contiguous(spawner->pmm, physical, page_count);
}

static struct starstruck_x64_spawned_program *record_alloc(
    struct starstruck_x64_spawner *spawner)
{
    struct starstruck_x64_spawned_program *record;
    uint64_t physical = kernel_pages_alloc(spawner, SPAWN_RECORD_PAGES);

    if (physical == 0U)
        return NULL;
    record = (struct starstruck_x64_spawned_program *)(uintptr_t)physical;
    zero_record(record);
    record->record_physical = physical;
    return record;
}

static int record_free(
    struct starstruck_x64_spawner *spawner,
    struct starstruck_x64_spawned_program *record)
{
    uint64_t physical = record->record_physical;

    zero_record(record);
    return kernel_pages_free(spawner, physical, SPAWN_RECORD_PAGES);
}

int starstruck_x64_spawner_init(
    struct starstruck_x64_spawner *spawner,
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_vmm *kernel_vmm,
    struct starstruck_pmm *pmm,
    starstruck_x64_spawn_release_fn release,
    void *release_context)
{
    uint32_t i;

    if (spawner == NULL || scheduler == NULL || kernel_vmm == NULL ||
        pmm == NULL || release == NULL)
        return 0;
    spawner->scheduler = scheduler;
    spawner->kernel_vmm = kernel_vmm;
    spawner->pmm = pmm;
    spawner->release = release;
    spawner->release_context = release_context;
    for (i = 0U; i < STARSTRUCK_X64_SPAWN_MAX_CHILDREN; ++i) {
        spawner->children[i] = NULL;
        spawner->generations[i] = 1U;
    }
    spawner->last_failure_step = STARSTRUCK_X64_SPAWN_STEP_NONE;
    spawner->last_launch_result = 0;
    spawner->initialized = 1U;
    return 1;
}

static int32_t launch_error(int result)
{
    switch (result) {
    case STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_ELF:
        return STARSTRUCK_X64_SPAWN_ENOEXEC;
    case STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_ARGUMENT:
        return STARSTRUCK_X64_SPAWN_EINVAL;
    case STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP:
        return STARSTRUCK_X64_SPAWN_EIO;
    default:
        return STARSTRUCK_X64_SPAWN_ENOMEM;
    }
}

static int32_t spawn_in_kernel_root(
    struct starstruck_x64_spawner *spawner,
    const void *image,
    size_t image_size,
    struct starstruck_handle_table *parent_handles,
    const uint32_t handles[],
    size_t handle_count,
    uint64_t *task_id_out,
    uint32_t *process_object_out);

int32_t starstruck_x64_spawn(
    struct starstruck_x64_spawner *spawner,
    const void *image,
    size_t image_size,
    struct starstruck_handle_table *parent_handles,
    const uint32_t handles[],
    size_t handle_count,
    uint64_t *task_id_out,
    uint32_t *process_object_out)
{
    struct starstruck_x64_kernel_root_section section;
    int32_t result;

    if (task_id_out != NULL)
        *task_id_out = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
    if (process_object_out != NULL)
        *process_object_out = 0U;
    if (spawner == NULL || spawner->initialized != 1U)
        return STARSTRUCK_X64_SPAWN_EINVAL;
    /* The loader writes the child's pages: run under the kernel's root. */
    if (!starstruck_x64_scheduler_enter_kernel_root(spawner->scheduler, &section))
        return STARSTRUCK_X64_SPAWN_EINVAL;
    result = spawn_in_kernel_root(spawner, image, image_size, parent_handles,
        handles, handle_count, task_id_out, process_object_out);
    starstruck_x64_scheduler_leave_kernel_root(spawner->scheduler, &section);
    return result;
}

static int32_t spawn_in_kernel_root(
    struct starstruck_x64_spawner *spawner,
    const void *image,
    size_t image_size,
    struct starstruck_handle_table *parent_handles,
    const uint32_t handles[],
    size_t handle_count,
    uint64_t *task_id_out,
    uint32_t *process_object_out)
{
    struct starstruck_x64_launch_handle moved[STARSTRUCK_X64_SPAWN_MAX_HANDLES];
    struct starstruck_x64_spawned_program *record;
    uint64_t task_id = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
    uint32_t slot = STARSTRUCK_X64_SPAWN_MAX_CHILDREN;
    size_t i, j;
    int result;

    if (task_id_out != NULL)
        *task_id_out = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
    if (spawner == NULL || spawner->initialized != 1U || task_id_out == NULL ||
        image == NULL || image_size == 0U ||
        handle_count > STARSTRUCK_X64_SPAWN_MAX_HANDLES ||
        (handle_count != 0U && (handles == NULL || parent_handles == NULL)))
        return STARSTRUCK_X64_SPAWN_EINVAL;

    /* Check every handle first: each must exist and appear once. */
    for (i = 0U; i < handle_count; ++i) {
        uint32_t kind = 0U, rights = 0U, object = 0U;
        for (j = 0U; j < i; ++j) {
            if (handles[j] == handles[i])
                return STARSTRUCK_X64_SPAWN_EBADF;
        }
        if (starstruck_rust_handle_describe(parent_handles, handles[i],
                &kind, &rights, &object) != STARSTRUCK_HANDLE_OK)
            return STARSTRUCK_X64_SPAWN_EBADF;
        moved[i].kind = kind;
        moved[i].rights = rights;
        moved[i].object = object;
    }

    for (i = 0U; i < STARSTRUCK_X64_SPAWN_MAX_CHILDREN; ++i) {
        if (spawner->children[i] == NULL) {
            slot = (uint32_t)i;
            break;
        }
    }
    if (slot == STARSTRUCK_X64_SPAWN_MAX_CHILDREN)
        return STARSTRUCK_X64_SPAWN_EAGAIN;

    spawner->last_failure_step = STARSTRUCK_X64_SPAWN_STEP_RECORD;
    record = record_alloc(spawner);
    if (record == NULL)
        return STARSTRUCK_X64_SPAWN_ENOMEM;
    spawner->last_failure_step = STARSTRUCK_X64_SPAWN_STEP_ADDRESS_SPACE;
    if (!starstruck_address_space_create(&record->space, spawner->kernel_vmm,
            spawner->pmm, STARSTRUCK_X64_SPAWN_TABLE_PAGES)) {
        (void)record_free(spawner, record);
        return STARSTRUCK_X64_SPAWN_ENOMEM;
    }

    spawner->last_failure_step = STARSTRUCK_X64_SPAWN_STEP_LAUNCH;
    result = starstruck_x64_user_process_launch_elf(spawner->scheduler,
        &record->process, &record->handles, &record->space, image, image_size,
        NULL, 0U, NULL, 0U, 0x202U, moved, handle_count, &task_id);
    spawner->last_launch_result = result;
    if (result != STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_OK) {
        if (result == STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP ||
            !starstruck_address_space_destroy(&record->space) ||
            !record_free(spawner, record))
            /* Pages that may still be in use are never handed out again. */
            return STARSTRUCK_X64_SPAWN_EIO;
        return launch_error(result);
    }

    /* The child owns the references now: close without releasing. */
    for (i = 0U; i < handle_count; ++i) {
        uint32_t kind = 0U, object = 0U;
        (void)starstruck_rust_handle_close(
            parent_handles, handles[i], &kind, &object);
    }

    record->task_id = task_id;
    record->limits = starstruck_rust_program_limits_default();
    /* Started from a program's system call: that program is the parent. */
    record->parent_task_id = spawner->scheduler != NULL ?
        spawner->scheduler->current_task_id : STARSTRUCK_TASK_INVALID_ID;
    if (process_object_out != NULL) {
        record->handle_references = 1U;
        *process_object_out = (spawner->generations[slot] <<
            SPAWN_OBJECT_GENERATION_SHIFT) | (slot + 1U);
    }
    spawner->children[slot] = record;
    spawner->last_failure_step = STARSTRUCK_X64_SPAWN_STEP_NONE;
    *task_id_out = task_id;
    return 0;
}

int32_t starstruck_x64_spawn_from_user(
    struct starstruck_x64_spawner *spawner,
    struct starstruck_address_space *user_space,
    struct starstruck_handle_table *parent_handles,
    uint64_t image,
    size_t image_size,
    uint64_t handles,
    size_t handle_count,
    uint64_t *task_id_out,
    uint32_t *process_object_out)
{
    uint32_t handle_values[STARSTRUCK_X64_SPAWN_MAX_HANDLES];
    uint64_t buffer;
    uint32_t pages;
    int32_t result;
    size_t i;

    if (task_id_out != NULL)
        *task_id_out = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
    if (process_object_out != NULL)
        *process_object_out = 0U;
    if (spawner == NULL || spawner->initialized != 1U || user_space == NULL ||
        task_id_out == NULL || image_size == 0U ||
        handle_count > STARSTRUCK_X64_SPAWN_MAX_HANDLES)
        return STARSTRUCK_X64_SPAWN_EINVAL;
    if (image_size > STARSTRUCK_X64_SPAWN_MAX_IMAGE)
        return STARSTRUCK_X64_SPAWN_E2BIG;
    if (handle_count != 0U &&
        !starstruck_address_space_copy_from_user(user_space, handle_values,
            handles, handle_count * sizeof(handle_values[0])))
        return STARSTRUCK_X64_SPAWN_EFAULT;

    pages = (uint32_t)((image_size + STARSTRUCK_VMM_PAGE_SIZE - 1U) /
        STARSTRUCK_VMM_PAGE_SIZE);
    buffer = kernel_pages_alloc(spawner, pages);
    if (buffer == 0U)
        return STARSTRUCK_X64_SPAWN_ENOMEM;
    if (!starstruck_address_space_copy_from_user(user_space,
            (void *)(uintptr_t)buffer, image, image_size))
        result = STARSTRUCK_X64_SPAWN_EFAULT;
    else
        result = starstruck_x64_spawn(spawner, (const void *)(uintptr_t)buffer,
            image_size, parent_handles, handle_values, handle_count,
            task_id_out, process_object_out);

    /* Leave nothing of the image behind in pages that go back to the pool. */
    for (i = 0U; i < image_size; ++i)
        ((volatile uint8_t *)(uintptr_t)buffer)[i] = 0U;
    /*
     * A failed free means the pages stay out of use. The spawn's own result
     * still stands: a child that started keeps running with its handles.
     */
    (void)kernel_pages_free(spawner, buffer, pages);
    return result;
}

/* Reap an exited child's task and destroy its address space. */
static int finish_child(
    struct starstruck_x64_spawner *spawner,
    struct starstruck_x64_spawned_program *record)
{
    struct starstruck_x64_kernel_root_section section;
    uint64_t status = 0U;
    int status_valid = 0;
    int ok;

    if (!starstruck_x64_scheduler_enter_kernel_root(spawner->scheduler, &section))
        return 0;
    ok = starstruck_x64_user_process_reap(spawner->scheduler,
            &record->process, record->task_id, spawner->release,
            spawner->release_context, &status, &status_valid) ==
            STARSTRUCK_X64_USER_PROCESS_REAP_OK &&
        status_valid == 1 &&
        starstruck_address_space_destroy(&record->space);
    starstruck_x64_scheduler_leave_kernel_root(spawner->scheduler, &section);
    if (!ok) {
        record->broken = 1U;
        return 0;
    }
    record->exit_status = status;
    record->reaped = 1U;
    return 1;
}

/* Free a reaped record nobody holds a handle to; old ids stop working. */
static int free_if_done(struct starstruck_x64_spawner *spawner, uint32_t slot)
{
    struct starstruck_x64_spawned_program *record = spawner->children[slot];

    if (record == NULL || record->reaped == 0U ||
        record->handle_references != 0U)
        return 1;
    spawner->children[slot] = NULL;
    spawner->generations[slot] = (spawner->generations[slot] + 1U) &
        SPAWN_OBJECT_GENERATION_MASK;
    if (spawner->generations[slot] == 0U)
        spawner->generations[slot] = 1U;
    return record_free(spawner, record);
}

static struct starstruck_x64_spawned_program *object_record(
    struct starstruck_x64_spawner *spawner, uint32_t object, uint32_t *slot_out)
{
    uint32_t slot = (object & SPAWN_OBJECT_SLOT_MASK) - 1U;
    struct starstruck_x64_spawned_program *record;

    if (spawner == NULL || spawner->initialized != 1U ||
        slot >= STARSTRUCK_X64_SPAWN_MAX_CHILDREN ||
        (object >> SPAWN_OBJECT_GENERATION_SHIFT) != spawner->generations[slot])
        return NULL;
    record = spawner->children[slot];
    if (record == NULL || record->handle_references == 0U)
        return NULL;
    *slot_out = slot;
    return record;
}

int starstruck_x64_spawn_object_retain(
    struct starstruck_x64_spawner *spawner, uint32_t object)
{
    uint32_t slot = 0U;
    struct starstruck_x64_spawned_program *record =
        object_record(spawner, object, &slot);

    if (record == NULL || record->handle_references == UINT32_MAX)
        return 0;
    ++record->handle_references;
    return 1;
}

void starstruck_x64_spawn_object_release(
    struct starstruck_x64_spawner *spawner, uint32_t object)
{
    uint32_t slot = 0U;
    struct starstruck_x64_spawned_program *record =
        object_record(spawner, object, &slot);

    if (record == NULL)
        return;
    /* A child nobody holds runs on; the kernel frees it once reaped. */
    --record->handle_references;
    (void)free_if_done(spawner, slot);
}

int32_t starstruck_x64_spawn_object_wait(
    struct starstruck_x64_spawner *spawner, uint32_t object,
    uint64_t *status_out)
{
    uint32_t slot = 0U;
    uint64_t status = 0U;
    struct starstruck_x64_spawned_program *record =
        object_record(spawner, object, &slot);

    if (status_out != NULL)
        *status_out = 0U;
    if (record == NULL || status_out == NULL)
        return STARSTRUCK_X64_SPAWN_EBADF;
    if (record->reaped == 0U) {
        if (record->broken != 0U)
            return STARSTRUCK_X64_SPAWN_EIO;
        if (!starstruck_x64_scheduler_get_exit_status(
                spawner->scheduler, record->task_id, &status))
            return STARSTRUCK_X64_SPAWN_EAGAIN_WAIT;
        if (!finish_child(spawner, record))
            return STARSTRUCK_X64_SPAWN_EIO;
    }
    *status_out = record->exit_status;
    return 0;
}

int32_t starstruck_x64_spawn_object_kill(
    struct starstruck_x64_spawner *spawner, uint32_t object,
    uint64_t *task_id_out)
{
    uint32_t slot = 0U;
    struct starstruck_x64_spawned_program *record =
        object_record(spawner, object, &slot);

    if (task_id_out != NULL)
        *task_id_out = STARSTRUCK_TASK_INVALID_ID;
    if (record == NULL || task_id_out == NULL)
        return STARSTRUCK_X64_SPAWN_EBADF;
    if (record->broken != 0U)
        return STARSTRUCK_X64_SPAWN_EIO;
    *task_id_out = record->task_id;
    if (record->reaped != 0U)
        return 0;
    if (!starstruck_x64_scheduler_kill_user_process(spawner->scheduler,
            record->task_id, STARSTRUCK_X64_SPAWN_KILLED_STATUS))
        return STARSTRUCK_X64_SPAWN_EINVAL;
    return 0;
}

int starstruck_x64_spawn_object_watch(
    struct starstruck_x64_spawner *spawner, uint32_t object,
    uint64_t task_id)
{
    uint32_t slot = 0U;
    struct starstruck_x64_spawned_program *record =
        object_record(spawner, object, &slot);

    if (record == NULL || task_id == STARSTRUCK_TASK_INVALID_ID ||
        record->reaped != 0U || record->broken != 0U)
        return 0;
    record->waiter_task_id = task_id;
    return 1;
}

int32_t starstruck_x64_spawn_reap_exited(
    struct starstruck_x64_spawner *spawner,
    uint64_t *task_id_out,
    uint64_t *status_out)
{
    uint32_t i;

    if (task_id_out != NULL)
        *task_id_out = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
    if (status_out != NULL)
        *status_out = 0U;
    if (spawner == NULL || spawner->initialized != 1U ||
        task_id_out == NULL || status_out == NULL)
        return STARSTRUCK_X64_SPAWN_EINVAL;

    for (i = 0U; i < STARSTRUCK_X64_SPAWN_MAX_CHILDREN; ++i) {
        struct starstruck_x64_spawned_program *record = spawner->children[i];
        uint64_t status = 0U;

        if (record == NULL || record->broken != 0U || record->reaped != 0U ||
            !starstruck_x64_scheduler_get_exit_status(
                spawner->scheduler, record->task_id, &status))
            continue;
        if (!finish_child(spawner, record))
            return STARSTRUCK_X64_SPAWN_EIO;
        if (record->waiter_task_id != STARSTRUCK_TASK_INVALID_ID) {
            /* A waiter that is no longer asleep is simply not woken. */
            (void)starstruck_x64_scheduler_wake(
                spawner->scheduler, record->waiter_task_id);
            record->waiter_task_id = STARSTRUCK_TASK_INVALID_ID;
        }
        *task_id_out = record->task_id;
        *status_out = record->exit_status;
        if (!free_if_done(spawner, i))
            return STARSTRUCK_X64_SPAWN_EIO;
        return 1;
    }
    return 0;
}

uint32_t starstruck_x64_spawn_live_children(
    const struct starstruck_x64_spawner *spawner)
{
    uint32_t i, count = 0U;

    if (spawner == NULL || spawner->initialized != 1U)
        return 0U;
    for (i = 0U; i < STARSTRUCK_X64_SPAWN_MAX_CHILDREN; ++i) {
        if (spawner->children[i] != NULL)
            ++count;
    }
    return count;
}

int starstruck_x64_spawn_has_live_task(
    const struct starstruck_x64_spawner *spawner, uint64_t task_id)
{
    uint32_t i;

    if (spawner == NULL || spawner->initialized != 1U ||
        task_id == STARSTRUCK_TASK_INVALID_ID)
        return 0;
    for (i = 0U; i < STARSTRUCK_X64_SPAWN_MAX_CHILDREN; ++i) {
        const struct starstruck_x64_spawned_program *record =
            spawner->children[i];
        if (record != NULL && record->broken == 0U && record->reaped == 0U &&
            record->task_id == task_id)
            return 1;
    }
    return 0;
}

uint32_t starstruck_x64_spawn_children_of(
    const struct starstruck_x64_spawner *spawner, uint64_t parent_task_id)
{
    uint32_t i, count = 0U;

    if (spawner == NULL || spawner->initialized != 1U ||
        parent_task_id == STARSTRUCK_TASK_INVALID_ID)
        return 0U;
    for (i = 0U; i < STARSTRUCK_X64_SPAWN_MAX_CHILDREN; ++i) {
        const struct starstruck_x64_spawned_program *record =
            spawner->children[i];
        /* A broken record never frees its slot: it keeps counting. */
        if (record != NULL && record->reaped == 0U &&
            record->parent_task_id == parent_task_id)
            ++count;
    }
    return count;
}

static struct starstruck_x64_spawned_program *live_record_of(
    const struct starstruck_x64_spawner *spawner, uint64_t task_id)
{
    uint32_t i;

    if (spawner == NULL || spawner->initialized != 1U ||
        task_id == STARSTRUCK_TASK_INVALID_ID)
        return NULL;
    for (i = 0U; i < STARSTRUCK_X64_SPAWN_MAX_CHILDREN; ++i) {
        struct starstruck_x64_spawned_program *record = spawner->children[i];
        if (record != NULL && record->broken == 0U && record->reaped == 0U &&
            record->task_id == task_id)
            return record;
    }
    return NULL;
}

int starstruck_x64_spawn_limits_of(
    const struct starstruck_x64_spawner *spawner,
    uint64_t task_id,
    struct starstruck_program_limits *limits_out)
{
    const struct starstruck_x64_spawned_program *record =
        live_record_of(spawner, task_id);

    if (record == NULL || limits_out == NULL)
        return 0;
    *limits_out = record->limits;
    return 1;
}

int starstruck_x64_spawn_set_limits(
    struct starstruck_x64_spawner *spawner,
    uint64_t task_id,
    const struct starstruck_program_limits *limits)
{
    struct starstruck_x64_spawned_program *record =
        live_record_of(spawner, task_id);

    if (record == NULL || limits == NULL)
        return 0;
    record->limits = *limits;
    return 1;
}
