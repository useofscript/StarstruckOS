#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "address_space.h"
#include "handle_table.h"
#include "pmm.h"
#include "program_limits.h"
#include "program_spawn.h"
#include "scheduler.h"
#include "user_process.h"
#include "user_process_elf_launch.h"
#include "user_process_reap.h"
#include "vmm.h"

/* Fakes for memory, the ELF launcher and the scheduler. The handle table is
 * the real Rust one, so moving handles is tested for real. */

#define FAKE_RECORDS 6U
static uint8_t fake_pages[FAKE_RECORDS][2U * 4096U]
    __attribute__((aligned(4096)));
static int page_used[FAKE_RECORDS];
static unsigned alloc_calls, free_calls, map_calls, unmap_calls;
static int alloc_fails, map_fail_at;
static unsigned create_calls, destroy_calls;
static int create_fails, destroy_fails;
static unsigned launch_calls;
static int launch_result;
static uint64_t next_task_id;
static uint64_t exited_task;
static uint64_t exited_status;
static int reap_result;
static unsigned released;
static uint32_t released_objects[16];

static struct starstruck_x64_scheduler fake_scheduler;
static struct starstruck_vmm fake_vmm;
static struct starstruck_pmm fake_pmm;

/* Which table each fake process was given, so the fake reap can close it. */
static struct {
    struct starstruck_x64_user_process *process;
    struct starstruck_handle_table *table;
} launched[FAKE_RECORDS];

static uint8_t fake_image_pages[16U * 4096U] __attribute__((aligned(4096)));
static int image_pages_used;
static uint64_t image_page_count;

int starstruck_pmm_alloc_contiguous(
    struct starstruck_pmm *pmm, uint64_t page_count, uint64_t *base_out)
{
    unsigned i;
    assert(pmm == &fake_pmm);
    if (page_count != 2U) {
        /* An image buffer for spawn_from_user. */
        assert(page_count >= 1U && page_count <= 16U && !image_pages_used);
        ++alloc_calls;
        if (alloc_fails)
            return 0;
        image_pages_used = 1;
        image_page_count = page_count;
        memset(fake_image_pages, 0xA5, sizeof(fake_image_pages));
        *base_out = (uint64_t)(uintptr_t)fake_image_pages;
        return 1;
    }
    ++alloc_calls;
    if (alloc_fails)
        return 0;
    for (i = 0U; i < FAKE_RECORDS; ++i) {
        if (!page_used[i]) {
            page_used[i] = 1;
            memset(fake_pages[i], 0xA5, sizeof(fake_pages[i]));
            *base_out = (uint64_t)(uintptr_t)fake_pages[i];
            return 1;
        }
    }
    return 0;
}

int starstruck_pmm_free_contiguous(
    struct starstruck_pmm *pmm, uint64_t base, uint64_t page_count)
{
    unsigned i;
    assert(pmm == &fake_pmm);
    if (base == (uint64_t)(uintptr_t)fake_image_pages) {
        assert(image_pages_used && page_count == image_page_count);
        image_pages_used = 0;
        ++free_calls;
        return 1;
    }
    assert(page_count == 2U);
    for (i = 0U; i < FAKE_RECORDS; ++i) {
        if ((uint64_t)(uintptr_t)fake_pages[i] == base) {
            assert(page_used[i]);
            page_used[i] = 0;
            ++free_calls;
            return 1;
        }
    }
    assert(0);
    return 0;
}

int starstruck_vmm_map_allocated_page(
    struct starstruck_vmm *vmm, struct starstruck_pmm *pmm, uint64_t physical)
{
    assert(vmm == &fake_vmm && pmm == &fake_pmm && physical != 0U);
    ++map_calls;
    return !(map_fail_at != 0 && (int)map_calls == map_fail_at);
}

int starstruck_vmm_unmap_allocated_page(
    struct starstruck_vmm *vmm, struct starstruck_pmm *pmm, uint64_t physical)
{
    assert(vmm == &fake_vmm && pmm == &fake_pmm && physical != 0U);
    ++unmap_calls;
    return 1;
}

/* The calling program's memory, for spawn_from_user. */
#define FAKE_USER_BASE 0x700000010000ULL
static uint8_t fake_user_memory[16384];
static struct starstruck_address_space fake_user_space;
static int copy_fail_at;
static unsigned copy_calls;
static const void *last_image_seen;

int starstruck_address_space_copy_from_user(
    struct starstruck_address_space *space, void *destination,
    uint64_t source, size_t length)
{
    assert(space == &fake_user_space);
    ++copy_calls;
    if (copy_fail_at != 0 && (int)copy_calls == copy_fail_at)
        return 0;
    assert(source >= FAKE_USER_BASE &&
        source - FAKE_USER_BASE + length <= sizeof(fake_user_memory));
    memcpy(destination, fake_user_memory + (source - FAKE_USER_BASE), length);
    return 1;
}

int starstruck_address_space_create(struct starstruck_address_space *space,
    struct starstruck_vmm *kernel_vmm, struct starstruck_pmm *pmm,
    uint32_t table_pool_page_count)
{
    const uint8_t *bytes = (const uint8_t *)space;
    size_t i;
    assert(kernel_vmm == &fake_vmm && pmm == &fake_pmm);
    assert(table_pool_page_count == STARSTRUCK_X64_SPAWN_TABLE_PAGES);
    /* The record must hand over a zeroed object. */
    for (i = 0U; i < sizeof(*space); ++i)
        assert(bytes[i] == 0U);
    ++create_calls;
    if (create_fails)
        return 0;
    space->initialized = 1U;
    return 1;
}

int starstruck_address_space_destroy(struct starstruck_address_space *space)
{
    assert(space->initialized == 1U);
    ++destroy_calls;
    if (destroy_fails)
        return 0;
    space->initialized = 0U;
    return 1;
}

int starstruck_x64_user_process_launch_elf(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    struct starstruck_handle_table *handles,
    struct starstruck_address_space *address_space,
    const void *image, size_t image_size,
    const char *const argv[], size_t argc,
    const char *const envp[], size_t envc,
    uint64_t requested_rflags,
    const struct starstruck_x64_launch_handle *initial_handles,
    size_t initial_handle_count,
    uint64_t *task_id_out)
{
    size_t i;
    assert(scheduler == &fake_scheduler && process != NULL && handles != NULL);
    assert(address_space->initialized == 1U && image != NULL && image_size != 0U);
    assert(argv == NULL && argc == 0U && envp == NULL && envc == 0U);
    assert(requested_rflags == 0x202U);
    ++launch_calls;
    last_image_seen = image;
    if (launch_result != STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_OK)
        return launch_result;
    assert(starstruck_rust_handle_table_init(handles) == STARSTRUCK_HANDLE_OK);
    for (i = 0U; i < initial_handle_count; ++i) {
        uint32_t handle = 0U;
        assert(starstruck_rust_handle_insert(handles, initial_handles[i].kind,
            initial_handles[i].rights, initial_handles[i].object, &handle) ==
            STARSTRUCK_HANDLE_OK);
        assert(handle == STARSTRUCK_HANDLE_FIRST + (uint32_t)i);
    }
    for (i = 0U; i < FAKE_RECORDS; ++i) {
        if (launched[i].process == NULL) {
            launched[i].process = process;
            launched[i].table = handles;
            break;
        }
    }
    *task_id_out = ++next_task_id;
    return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_OK;
}

/* Root switching is the scheduler's (tested there); count the pairing. */
static unsigned root_enters, root_leaves;

int starstruck_x64_scheduler_enter_kernel_root(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_kernel_root_section *section)
{
    assert(scheduler == &fake_scheduler && root_enters == root_leaves);
    ++root_enters;
    section->active = 1U;
    return 1;
}

void starstruck_x64_scheduler_leave_kernel_root(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_kernel_root_section *section)
{
    assert(scheduler == &fake_scheduler && section->active == 1U);
    section->active = 0U;
    ++root_leaves;
    assert(root_leaves == root_enters);
}

int starstruck_x64_scheduler_get_exit_status(
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id, uint64_t *status_out)
{
    assert(scheduler == &fake_scheduler);
    if (task_id != exited_task)
        return 0;
    *status_out = exited_status;
    return 1;
}

/* Killing a child: the fake ends the task right away. */
static unsigned kill_calls;
static int kill_refuses;

int starstruck_x64_scheduler_kill_user_process(
    struct starstruck_x64_scheduler *scheduler, uint64_t task_id,
    uint64_t status)
{
    assert(scheduler == &fake_scheduler);
    ++kill_calls;
    if (kill_refuses)
        return 0;
    exited_task = task_id;
    exited_status = status;
    return 1;
}

/* Waking a task asleep in process_wait: record who was woken. */
static unsigned wake_calls;
static uint64_t woken_task;

int starstruck_x64_scheduler_wake(
    struct starstruck_x64_scheduler *scheduler, uint64_t task_id)
{
    assert(scheduler == &fake_scheduler);
    ++wake_calls;
    woken_task = task_id;
    return 1;
}

int starstruck_x64_user_process_reap(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    uint64_t task_id,
    void (*release)(void *context, uint32_t kind, uint32_t object),
    void *context,
    uint64_t *status_out,
    int *status_valid_out)
{
    unsigned i;
    assert(scheduler == &fake_scheduler && task_id == exited_task);
    if (reap_result != STARSTRUCK_X64_USER_PROCESS_REAP_OK)
        return reap_result;
    for (i = 0U; i < FAKE_RECORDS; ++i) {
        if (launched[i].process == process) {
            uint32_t kind, object;
            while (starstruck_rust_handle_take_next(
                       launched[i].table, &kind, &object) == 1)
                release(context, kind, object);
            launched[i].process = NULL;
        }
    }
    *status_out = exited_status;
    *status_valid_out = 1;
    return STARSTRUCK_X64_USER_PROCESS_REAP_OK;
}

static int release_context_tag;

static void fake_release(void *context, uint32_t kind, uint32_t object)
{
    assert(context == &release_context_tag && kind == 1U);
    released_objects[released++] = object;
}

static struct starstruck_x64_spawner spawner;
static struct starstruck_handle_table parent;
static const uint8_t image[16] = {0x7fU, 'E', 'L', 'F'};

static void reset(void)
{
    memset(page_used, 0, sizeof(page_used));
    memset(launched, 0, sizeof(launched));
    alloc_calls = free_calls = map_calls = unmap_calls = 0U;
    root_enters = root_leaves = 0U;
    alloc_fails = 0;
    map_fail_at = 0;
    create_calls = destroy_calls = 0U;
    create_fails = destroy_fails = 0;
    launch_calls = 0U;
    wake_calls = 0U;
    woken_task = 0U;
    kill_calls = 0U;
    kill_refuses = 0;
    launch_result = STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_OK;
    next_task_id = 100U;
    exited_task = 0U;
    exited_status = 0U;
    reap_result = STARSTRUCK_X64_USER_PROCESS_REAP_OK;
    released = 0U;
    assert(starstruck_x64_spawner_init(&spawner, &fake_scheduler, &fake_vmm,
        &fake_pmm, fake_release, &release_context_tag));
    assert(starstruck_rust_handle_table_init(&parent) == STARSTRUCK_HANDLE_OK);
}

static uint32_t parent_insert(uint32_t object, uint32_t rights)
{
    uint32_t handle = 0U;
    assert(starstruck_rust_handle_insert(&parent, 1U, rights, object, &handle) ==
        STARSTRUCK_HANDLE_OK);
    return handle;
}

static void test_spawn_moves_handles_in_order_and_reap_releases_them(void)
{
    uint32_t handles[2];
    uint64_t task_id = 0U, reaped_id = 0U, status = 0U;
    uint32_t kind = 0U, rights = 0U, object = 0U;
    reset();
    (void)parent_insert(0x111U, 3U);
    handles[0] = parent_insert(0x222U, 1U);
    handles[1] = parent_insert(0x333U, 2U);

    /* Pass them in the opposite order to the parent's. */
    {
        uint32_t order[2] = {handles[1], handles[0]};
        assert(starstruck_x64_spawn(&spawner, image, sizeof(image), &parent,
            order, 2U, &task_id, NULL) == 0);
    }
    assert(task_id == 101U && launch_calls == 1U);
    /* The load ran between one enter and one leave of the kernel's root. */
    assert(root_enters == 1U && root_leaves == 1U);
    assert(starstruck_x64_spawn_live_children(&spawner) == 1U);
    /* Moved: gone from the parent, nothing released, the rest untouched. */
    assert(starstruck_rust_handle_table_validate(&parent) == 1);
    assert(starstruck_rust_handle_describe(&parent, handles[0], &kind, &rights,
        &object) == STARSTRUCK_HANDLE_EBADF);
    assert(released == 0U);
    assert(alloc_calls == 1U && map_calls == 2U && create_calls == 1U);

    /* Nothing has exited yet. */
    assert(starstruck_x64_spawn_reap_exited(&spawner, &reaped_id, &status) == 0);
    exited_task = task_id;
    exited_status = 0x52U;
    assert(starstruck_x64_spawn_reap_exited(&spawner, &reaped_id, &status) == 1);
    assert(reaped_id == task_id && status == 0x52U);
    /* The child held them in the order given; reap released both. */
    assert(released == 2U);
    assert(released_objects[0] == 0x333U && released_objects[1] == 0x222U);
    assert(destroy_calls == 1U && unmap_calls == 2U && free_calls == 1U);
    assert(starstruck_x64_spawn_live_children(&spawner) == 0U);
    assert(starstruck_x64_spawn_reap_exited(&spawner, &reaped_id, &status) == 0);
}

static void test_bad_handles_and_arguments_change_nothing(void)
{
    uint32_t handles[STARSTRUCK_X64_SPAWN_MAX_HANDLES + 1U];
    uint32_t good;
    uint64_t task_id = 7U;
    size_t i;
    reset();
    good = parent_insert(0x444U, 3U);

    handles[0] = good;
    handles[1] = good;
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), &parent,
        handles, 2U, &task_id, NULL) == STARSTRUCK_X64_SPAWN_EBADF);
    assert(task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID);
    handles[1] = good + 1U;
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), &parent,
        handles, 2U, &task_id, NULL) == STARSTRUCK_X64_SPAWN_EBADF);
    for (i = 0U; i < STARSTRUCK_X64_SPAWN_MAX_HANDLES + 1U; ++i)
        handles[i] = good;
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), &parent,
        handles, STARSTRUCK_X64_SPAWN_MAX_HANDLES + 1U, &task_id, NULL) ==
        STARSTRUCK_X64_SPAWN_EINVAL);
    assert(starstruck_x64_spawn(&spawner, NULL, 16U, &parent, NULL, 0U,
        &task_id, NULL) == STARSTRUCK_X64_SPAWN_EINVAL);
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, handles,
        1U, &task_id, NULL) == STARSTRUCK_X64_SPAWN_EINVAL);
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), &parent, NULL,
        0U, NULL, NULL) == STARSTRUCK_X64_SPAWN_EINVAL);

    assert(alloc_calls == 0U && launch_calls == 0U);
    assert(starstruck_rust_handle_table_validate(&parent) == 1);
}

static void test_failures_give_memory_and_handles_back(void)
{
    uint32_t handle;
    uint64_t task_id = 0U;
    reset();
    handle = parent_insert(0x555U, 3U);

    alloc_fails = 1;
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), &parent,
        &handle, 1U, &task_id, NULL) == STARSTRUCK_X64_SPAWN_ENOMEM);
    alloc_fails = 0;

    map_fail_at = 2;
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), &parent,
        &handle, 1U, &task_id, NULL) == STARSTRUCK_X64_SPAWN_ENOMEM);
    assert(unmap_calls == 1U && free_calls == 1U);
    map_fail_at = 0;

    create_fails = 1;
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), &parent,
        &handle, 1U, &task_id, NULL) == STARSTRUCK_X64_SPAWN_ENOMEM);
    assert(free_calls == 2U && destroy_calls == 0U);
    create_fails = 0;

    launch_result = STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_ELF;
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), &parent,
        &handle, 1U, &task_id, NULL) == STARSTRUCK_X64_SPAWN_ENOEXEC);
    assert(destroy_calls == 1U && free_calls == 3U);

    /* A launch that could not clean up keeps its pages out of use. */
    launch_result = STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP;
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), &parent,
        &handle, 1U, &task_id, NULL) == STARSTRUCK_X64_SPAWN_EIO);
    assert(destroy_calls == 1U && free_calls == 3U);

    /* Through all of it the parent kept its handle and nothing was released. */
    assert(starstruck_rust_handle_table_validate(&parent) == 1);
    assert(released == 0U);
    assert(starstruck_x64_spawn_live_children(&spawner) == 0U);
}

static void test_child_limit_and_failed_reap(void)
{
    uint64_t task_id = 0U, reaped_id = 0U, status = 0U;
    unsigned i;
    reset();

    for (i = 0U; i < STARSTRUCK_X64_SPAWN_MAX_CHILDREN; ++i)
        assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL,
            0U, &task_id, NULL) == 0);
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL, 0U,
        &task_id, NULL) == STARSTRUCK_X64_SPAWN_EAGAIN);
    assert(alloc_calls == STARSTRUCK_X64_SPAWN_MAX_CHILDREN);

    /* A reap that fails keeps that child back and does not retry it. */
    exited_task = 101U;
    reap_result = STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_HANDLES;
    assert(starstruck_x64_spawn_reap_exited(&spawner, &reaped_id, &status) ==
        STARSTRUCK_X64_SPAWN_EIO);
    assert(starstruck_x64_spawn_reap_exited(&spawner, &reaped_id, &status) == 0);
    assert(starstruck_x64_spawn_live_children(&spawner) ==
        STARSTRUCK_X64_SPAWN_MAX_CHILDREN);

    /* Another child still exits and is reaped normally. */
    exited_task = 102U;
    reap_result = STARSTRUCK_X64_USER_PROCESS_REAP_OK;
    assert(starstruck_x64_spawn_reap_exited(&spawner, &reaped_id, &status) == 1);
    assert(reaped_id == 102U);
    assert(starstruck_x64_spawn_live_children(&spawner) ==
        STARSTRUCK_X64_SPAWN_MAX_CHILDREN - 1U);
}

/* Each child remembers which program started it, for that program's limit. */
static void test_children_are_counted_per_parent(void)
{
    uint64_t task_id = 0U, reaped_id = 0U, status = 0U;
    reset();

    /* Started by the kernel (no task running): counted for nobody. */
    fake_scheduler.current_task_id = 0U;
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL, 0U,
        &task_id, NULL) == 0);
    /* Two from program 7, one from program 8. */
    fake_scheduler.current_task_id = 7U;
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL, 0U,
        &task_id, NULL) == 0);
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL, 0U,
        &task_id, NULL) == 0);
    fake_scheduler.current_task_id = 8U;
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL, 0U,
        &task_id, NULL) == 0);
    fake_scheduler.current_task_id = 0U;
    assert(starstruck_x64_spawn_children_of(&spawner, 7U) == 2U);
    assert(starstruck_x64_spawn_children_of(&spawner, 8U) == 1U);
    assert(starstruck_x64_spawn_children_of(&spawner, 9U) == 0U);
    assert(starstruck_x64_spawn_children_of(&spawner, 0U) == 0U);
    assert(starstruck_x64_spawn_children_of(NULL, 7U) == 0U);

    /* Each child has the default limits until set; only live children. */
    {
        struct starstruck_program_limits limits = { 0U, 0U, 0U, 0U };
        const struct starstruck_program_limits small = { 4U, 0U, 2U, 10U };
        assert(starstruck_x64_spawn_limits_of(&spawner, task_id, &limits));
        assert(limits.heap_pages == STARSTRUCK_PROGRAM_MAX_HEAP_PAGES &&
            limits.children == STARSTRUCK_PROGRAM_MAX_CHILDREN &&
            limits.channel_ends == STARSTRUCK_PROGRAM_MAX_CHANNEL_ENDS &&
            limits.cpu_share == 0U);
        assert(starstruck_x64_spawn_set_limits(&spawner, task_id, &small));
        assert(starstruck_x64_spawn_limits_of(&spawner, task_id, &limits));
        assert(limits.heap_pages == 4U && limits.children == 0U &&
            limits.channel_ends == 2U && limits.cpu_share == 10U);
        assert(!starstruck_x64_spawn_limits_of(&spawner, 9999U, &limits));
        assert(!starstruck_x64_spawn_limits_of(&spawner, 0U, &limits));
        assert(!starstruck_x64_spawn_set_limits(&spawner, 9999U, &small));
        assert(!starstruck_x64_spawn_limits_of(NULL, task_id, &limits));
    }

    /* Once reaped, a child no longer counts. */
    exited_task = task_id;
    reap_result = STARSTRUCK_X64_USER_PROCESS_REAP_OK;
    assert(starstruck_x64_spawn_reap_exited(&spawner, &reaped_id, &status) == 1);
    assert(starstruck_x64_spawn_children_of(&spawner, 8U) == 0U);
    assert(starstruck_x64_spawn_children_of(&spawner, 7U) == 2U);
    {
        struct starstruck_program_limits limits;
        assert(!starstruck_x64_spawn_limits_of(&spawner, task_id, &limits));
    }
}

static void test_spawn_from_user_copies_then_wipes_the_image(void)
{
    uint32_t handle;
    uint64_t task_id = 0U;
    size_t i;
    reset();
    memset(fake_user_memory, 0, sizeof(fake_user_memory));
    copy_fail_at = 0;
    copy_calls = 0U;
    image_pages_used = 0;
    handle = parent_insert(0x666U, 3U);
    /* Image at offset 0x100 (9000 bytes, three pages); handles at 0x3800.
     * (Three pages keeps the fake able to tell it from a two-page record.) */
    for (i = 0U; i < 9000U; ++i)
        fake_user_memory[0x100U + i] = (uint8_t)(i * 7U);
    memcpy(fake_user_memory + 0x3800U, &handle, sizeof(handle));

    assert(starstruck_x64_spawn_from_user(&spawner, &fake_user_space, &parent,
        FAKE_USER_BASE + 0x100U, 9000U, FAKE_USER_BASE + 0x3800U, 1U,
        &task_id, NULL) == 0);
    assert(task_id == 101U && copy_calls == 2U);
    /* The loader read the kernel copy, not the program's memory. */
    assert(last_image_seen == (const void *)fake_image_pages);
    assert(image_page_count == 3U && !image_pages_used);
    for (i = 0U; i < 9000U; ++i)
        assert(fake_image_pages[i] == 0U);
    assert(starstruck_rust_handle_table_validate(&parent) == 0);
}

static void test_spawn_from_user_failures(void)
{
    uint32_t handle;
    uint64_t task_id = 0U;
    reset();
    memset(fake_user_memory, 0, sizeof(fake_user_memory));
    image_pages_used = 0;
    handle = parent_insert(0x999U, 3U);
    memcpy(fake_user_memory + 0x1800U, &handle, sizeof(handle));

    assert(starstruck_x64_spawn_from_user(&spawner, &fake_user_space, &parent,
        FAKE_USER_BASE, STARSTRUCK_X64_SPAWN_MAX_IMAGE + 1U, 0U, 0U,
        &task_id, NULL) == STARSTRUCK_X64_SPAWN_E2BIG);
    assert(starstruck_x64_spawn_from_user(&spawner, &fake_user_space, &parent,
        FAKE_USER_BASE, 0U, 0U, 0U, &task_id, NULL) == STARSTRUCK_X64_SPAWN_EINVAL);

    /* Unreadable handle list: nothing allocated. */
    copy_calls = 0U;
    copy_fail_at = 1;
    assert(starstruck_x64_spawn_from_user(&spawner, &fake_user_space, &parent,
        FAKE_USER_BASE, 64U, FAKE_USER_BASE + 0x1800U, 1U, &task_id, NULL) ==
        STARSTRUCK_X64_SPAWN_EFAULT);
    assert(alloc_calls == 0U);

    /* Unreadable image: the buffer is given back. */
    copy_calls = 0U;
    copy_fail_at = 2;
    assert(starstruck_x64_spawn_from_user(&spawner, &fake_user_space, &parent,
        FAKE_USER_BASE, 64U, FAKE_USER_BASE + 0x1800U, 1U, &task_id, NULL) ==
        STARSTRUCK_X64_SPAWN_EFAULT);
    assert(alloc_calls == 1U && free_calls == 1U && !image_pages_used);

    /* No memory for the buffer. */
    copy_fail_at = 0;
    alloc_fails = 1;
    assert(starstruck_x64_spawn_from_user(&spawner, &fake_user_space, &parent,
        FAKE_USER_BASE, 64U, 0U, 0U, &task_id, NULL) == STARSTRUCK_X64_SPAWN_ENOMEM);
    alloc_fails = 0;

    /* A spawn error comes back as it is, after the buffer is freed. */
    launch_result = STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_ELF;
    assert(starstruck_x64_spawn_from_user(&spawner, &fake_user_space, &parent,
        FAKE_USER_BASE, 64U, FAKE_USER_BASE + 0x1800U, 1U, &task_id, NULL) ==
        STARSTRUCK_X64_SPAWN_ENOEXEC);
    assert(!image_pages_used);
    assert(starstruck_rust_handle_table_validate(&parent) == 1);
}

static void test_process_object_wait_and_last_close(void)
{
    uint64_t task_id = 0U, status = 7U;
    uint32_t object = 0U, stale;
    reset();

    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL, 0U,
        &task_id, &object) == 0);
    assert(object != 0U);
    /* A second handle (duplicate) holds a second reference. */
    assert(starstruck_x64_spawn_object_retain(&spawner, object));
    assert(starstruck_x64_spawn_object_wait(&spawner, object, &status) ==
        STARSTRUCK_X64_SPAWN_EAGAIN_WAIT);
    assert(status == 0U);

    /* Once the child exits, wait reaps it and gives the status. */
    exited_task = task_id;
    exited_status = 0x52U;
    assert(starstruck_x64_spawn_object_wait(&spawner, object, &status) == 0);
    assert(status == 0x52U && destroy_calls == 1U);
    /* Asking again does not reap twice; the kernel's reaper skips it too. */
    assert(starstruck_x64_spawn_object_wait(&spawner, object, &status) == 0);
    assert(destroy_calls == 1U);
    {
        uint64_t id = 0U, st = 0U;
        assert(starstruck_x64_spawn_reap_exited(&spawner, &id, &st) == 0);
    }
    /* The record stays while a handle holds it, and goes with the last one. */
    starstruck_x64_spawn_object_release(&spawner, object);
    assert(starstruck_x64_spawn_live_children(&spawner) == 1U);
    assert(free_calls == 0U);
    starstruck_x64_spawn_object_release(&spawner, object);
    assert(starstruck_x64_spawn_live_children(&spawner) == 0U);
    assert(free_calls == 1U);

    /* The old id reaches nothing, even after the slot is used again. */
    stale = object;
    assert(!starstruck_x64_spawn_object_retain(&spawner, stale));
    assert(starstruck_x64_spawn_object_wait(&spawner, stale, &status) ==
        STARSTRUCK_X64_SPAWN_EBADF);
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL, 0U,
        &task_id, &object) == 0);
    assert(object != stale && (object & 0xFFU) == (stale & 0xFFU));
    assert(!starstruck_x64_spawn_object_retain(&spawner, stale));
    starstruck_x64_spawn_object_release(&spawner, stale);
    assert(starstruck_x64_spawn_live_children(&spawner) == 1U);
}

static void test_process_object_closed_first_and_kernel_reap(void)
{
    uint64_t task_id = 0U, id = 0U, status = 0U;
    uint32_t object = 0U;
    reset();

    /* Closed while running: the child runs on and the kernel frees it. */
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL, 0U,
        &task_id, &object) == 0);
    starstruck_x64_spawn_object_release(&spawner, object);
    assert(starstruck_x64_spawn_live_children(&spawner) == 1U);
    exited_task = task_id;
    exited_status = 9U;
    assert(starstruck_x64_spawn_reap_exited(&spawner, &id, &status) == 1);
    assert(id == task_id && status == 9U);
    assert(starstruck_x64_spawn_live_children(&spawner) == 0U && free_calls == 1U);

    /* Reaped by the kernel while held: the status waits for the parent. */
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL, 0U,
        &task_id, &object) == 0);
    exited_task = task_id;
    exited_status = 0x33U;
    assert(starstruck_x64_spawn_reap_exited(&spawner, &id, &status) == 1);
    assert(starstruck_x64_spawn_live_children(&spawner) == 1U);
    assert(starstruck_x64_spawn_object_wait(&spawner, object, &status) == 0);
    assert(status == 0x33U);
    starstruck_x64_spawn_object_release(&spawner, object);
    assert(starstruck_x64_spawn_live_children(&spawner) == 0U);

    assert(starstruck_x64_spawn_object_wait(&spawner, 0U, &status) ==
        STARSTRUCK_X64_SPAWN_EBADF);
    assert(starstruck_x64_spawn_object_wait(&spawner, 0x1FFU, &status) ==
        STARSTRUCK_X64_SPAWN_EBADF);
}

static void test_waiter_is_woken_when_the_child_is_reaped(void)
{
    uint64_t task_id = 0U, id = 0U, status = 0U;
    uint32_t object = 0U;
    reset();

    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL, 0U,
        &task_id, &object) == 0);
    /* Bad ids, and task 0, are refused. */
    assert(!starstruck_x64_spawn_object_watch(&spawner, object, 0U));
    assert(!starstruck_x64_spawn_object_watch(&spawner, 0U, 7U));
    assert(!starstruck_x64_spawn_object_watch(&spawner, object ^ 0x100U, 7U));
    assert(!starstruck_x64_spawn_object_watch(NULL, object, 7U));
    assert(starstruck_x64_spawn_object_watch(&spawner, object, 7U));

    /* Nothing to wake while the child runs. */
    assert(starstruck_x64_spawn_reap_exited(&spawner, &id, &status) == 0);
    assert(wake_calls == 0U);
    exited_task = task_id;
    exited_status = 0x44U;
    assert(starstruck_x64_spawn_reap_exited(&spawner, &id, &status) == 1);
    assert(wake_calls == 1U && woken_task == 7U);
    /* The woken parent then finds the status; a reaped child takes no waiter. */
    assert(starstruck_x64_spawn_object_wait(&spawner, object, &status) == 0);
    assert(status == 0x44U);
    assert(!starstruck_x64_spawn_object_watch(&spawner, object, 7U));
    starstruck_x64_spawn_object_release(&spawner, object);
    assert(starstruck_x64_spawn_live_children(&spawner) == 0U);

    /* A child reaped by its parent's own wait wakes nobody. */
    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL, 0U,
        &task_id, &object) == 0);
    exited_task = task_id;
    assert(starstruck_x64_spawn_object_wait(&spawner, object, &status) == 0);
    assert(wake_calls == 1U);
    starstruck_x64_spawn_object_release(&spawner, object);
}

static void test_kill_ends_a_running_child(void)
{
    uint64_t task_id = 0U, killed = 7U, id = 0U, status = 0U;
    uint32_t object = 0U;
    reset();

    assert(starstruck_x64_spawn(&spawner, image, sizeof(image), NULL, NULL, 0U,
        &task_id, &object) == 0);
    assert(starstruck_x64_spawn_object_kill(&spawner, 0U, &killed) ==
        STARSTRUCK_X64_SPAWN_EBADF);
    assert(killed == 0U);
    assert(starstruck_x64_spawn_object_kill(&spawner, object, NULL) ==
        STARSTRUCK_X64_SPAWN_EBADF);
    /* The scheduler refuses the running program itself. */
    kill_refuses = 1;
    assert(starstruck_x64_spawn_object_kill(&spawner, object, &killed) ==
        STARSTRUCK_X64_SPAWN_EINVAL);
    kill_refuses = 0;
    assert(starstruck_x64_spawn_object_watch(&spawner, object, 9U));
    assert(starstruck_x64_spawn_object_kill(&spawner, object, &killed) == 0);
    assert(killed == task_id && kill_calls == 2U);
    /* Reaped as usual, with the killed status; the waiter is woken. */
    assert(starstruck_x64_spawn_reap_exited(&spawner, &id, &status) == 1);
    assert(id == task_id && status == STARSTRUCK_X64_SPAWN_KILLED_STATUS);
    assert(wake_calls == 1U && woken_task == 9U);
    assert(starstruck_x64_spawn_object_wait(&spawner, object, &status) == 0);
    assert(status == STARSTRUCK_X64_SPAWN_KILLED_STATUS);
    /* Killing a child that has ended does nothing more. */
    assert(starstruck_x64_spawn_object_kill(&spawner, object, &killed) == 0);
    assert(kill_calls == 2U);
    starstruck_x64_spawn_object_release(&spawner, object);
    assert(starstruck_x64_spawn_live_children(&spawner) == 0U);
}

int main(void)
{
    assert(!starstruck_x64_spawner_init(&spawner, NULL, &fake_vmm, &fake_pmm,
        fake_release, NULL));
    test_spawn_moves_handles_in_order_and_reap_releases_them();
    test_bad_handles_and_arguments_change_nothing();
    test_failures_give_memory_and_handles_back();
    test_child_limit_and_failed_reap();
    test_children_are_counted_per_parent();
    test_spawn_from_user_copies_then_wipes_the_image();
    test_spawn_from_user_failures();
    test_process_object_wait_and_last_close();
    test_process_object_closed_first_and_kernel_reap();
    test_waiter_is_woken_when_the_child_is_reaped();
    test_kill_ends_a_running_child();
    return 0;
}
