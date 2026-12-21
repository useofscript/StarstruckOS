#include "program_spawn.h"

#include "address_space.h"
#include "handle_table.h"
#include "pmm.h"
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
    /* Set when cleanup failed: the record is kept back and never reused. */
    uint32_t broken;
};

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
    for (i = 0U; i < STARSTRUCK_X64_SPAWN_MAX_CHILDREN; ++i)
        spawner->children[i] = NULL;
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
    uint64_t *task_id_out);

int32_t starstruck_x64_spawn(
    struct starstruck_x64_spawner *spawner,
    const void *image,
    size_t image_size,
    struct starstruck_handle_table *parent_handles,
    const uint32_t handles[],
    size_t handle_count,
    uint64_t *task_id_out)
{
    struct starstruck_x64_kernel_root_section section;
    int32_t result;

    if (task_id_out != NULL)
        *task_id_out = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
    if (spawner == NULL || spawner->initialized != 1U)
        return STARSTRUCK_X64_SPAWN_EINVAL;
    /* The loader writes the child's pages: run under the kernel's root. */
    if (!starstruck_x64_scheduler_enter_kernel_root(spawner->scheduler, &section))
        return STARSTRUCK_X64_SPAWN_EINVAL;
    result = spawn_in_kernel_root(spawner, image, image_size, parent_handles,
        handles, handle_count, task_id_out);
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
    uint64_t *task_id_out)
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
    uint64_t *task_id_out)
{
    uint32_t handle_values[STARSTRUCK_X64_SPAWN_MAX_HANDLES];
    uint64_t buffer;
    uint32_t pages;
    int32_t result;
    size_t i;

    if (task_id_out != NULL)
        *task_id_out = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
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
            task_id_out);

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
        int status_valid = 0;

        if (record == NULL || record->broken != 0U ||
            !starstruck_x64_scheduler_get_exit_status(
                spawner->scheduler, record->task_id, &status))
            continue;

        if (starstruck_x64_user_process_reap(spawner->scheduler,
                &record->process, record->task_id, spawner->release,
                spawner->release_context, &status, &status_valid) !=
                STARSTRUCK_X64_USER_PROCESS_REAP_OK ||
            status_valid != 1 ||
            !starstruck_address_space_destroy(&record->space)) {
            record->broken = 1U;
            return STARSTRUCK_X64_SPAWN_EIO;
        }
        *task_id_out = record->task_id;
        *status_out = status;
        spawner->children[i] = NULL;
        if (!record_free(spawner, record))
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
