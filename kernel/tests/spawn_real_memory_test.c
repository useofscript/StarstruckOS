#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "address_space.h"
#include "boot_page_tables.h"
#include "handle_table.h"
#include "program_spawn.h"
#include "scheduler.h"
#include "user_process.h"
#include "user_process_elf_launch.h"
#include "user_process_reap.h"

/*
 * Spawning with the real page allocator, page tables, address spaces, ELF
 * loader and process code, on host memory that stands in for physical RAM.
 * Only the scheduler is faked. It loads the same hand-built ELF program the
 * boot smoke uses, and checks that every page comes back afterwards.
 */

#define TEST_PAGES 256U
static uint8_t test_memory[TEST_PAGES * STARSTRUCK_VMM_PAGE_SIZE]
    __attribute__((aligned(4096)));
static struct starstruck_pmm_frame_metadata test_metadata[TEST_PAGES]
    __attribute__((aligned(4096)));
static uint64_t kernel_root[512] __attribute__((aligned(4096)));
static uint8_t kernel_pool[STARSTRUCK_VMM_MAX_TABLE_PAGES *
    STARSTRUCK_VMM_PAGE_SIZE] __attribute__((aligned(4096)));
static struct starstruck_pmm pmm;
static struct starstruck_vmm kernel_vmm;
static struct starstruck_x64_scheduler fake_scheduler;

extern const uint8_t starstruck_spawn_smoke_image_start[];
extern const uint8_t starstruck_spawn_smoke_image_end[];

static int schedule_ok;
static uint64_t next_task_id;
static uint64_t exited_task;
static unsigned released;
static uint32_t last_released;

/* Fake scheduler: hand out task ids, report one task as exited. */
int starstruck_x64_user_process_schedule(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    uint64_t *task_id_out)
{
    assert(scheduler == &fake_scheduler && process != NULL);
    if (!schedule_ok)
        return 0;
    *task_id_out = ++next_task_id;
    return 1;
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

int starstruck_x64_scheduler_kill_user_process(
    struct starstruck_x64_scheduler *scheduler, uint64_t task_id,
    uint64_t status)
{
    assert(scheduler == &fake_scheduler);
    (void)task_id;
    (void)status;
    return 0;
}

int starstruck_x64_scheduler_wake(
    struct starstruck_x64_scheduler *scheduler, uint64_t task_id)
{
    assert(scheduler == &fake_scheduler);
    (void)task_id;
    return 1;
}

int starstruck_x64_scheduler_get_exit_status(
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id, uint64_t *status_out)
{
    assert(scheduler == &fake_scheduler);
    if (task_id != exited_task)
        return 0;
    *status_out = 0x52U;
    return 1;
}

/* The fake task was never bound, so the real teardown steps apply directly. */
int starstruck_x64_user_process_reap(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    uint64_t task_id,
    void (*release)(void *context, uint32_t kind, uint32_t object),
    void *context,
    uint64_t *status_out,
    int *status_valid_out)
{
    assert(scheduler == &fake_scheduler && task_id == exited_task);
    if (!starstruck_x64_user_process_close_handles(process, release, context) ||
        !starstruck_x64_user_process_destroy(process))
        return STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_DESTROY;
    *status_out = 0x52U;
    *status_valid_out = 1;
    return STARSTRUCK_X64_USER_PROCESS_REAP_OK;
}

static void count_release(void *context, uint32_t kind, uint32_t object)
{
    assert(context == &released && kind == 1U);
    ++released;
    last_released = object;
}

static size_t image_size(void)
{
    return (size_t)(starstruck_spawn_smoke_image_end -
        starstruck_spawn_smoke_image_start);
}

static void initialize_memory(void)
{
    struct starstruck_memory_map_entry map;
    map.physical_base = (uint64_t)(uintptr_t)test_memory;
    map.page_count = TEST_PAGES;
    map.type = STARSTRUCK_MEMORY_USABLE;
    map.attributes = 0U;
    assert(starstruck_pmm_init_with_metadata(&pmm, &map, 1U, NULL, 0U,
        test_metadata, TEST_PAGES));
    assert(starstruck_vmm_init(&kernel_vmm, (uint64_t)(uintptr_t)kernel_root,
        kernel_root, (uint64_t)(uintptr_t)kernel_pool, kernel_pool,
        STARSTRUCK_VMM_MAX_TABLE_PAGES));
}

static void test_spawn_run_reap_gives_every_page_back(void)
{
    struct starstruck_x64_spawner spawner;
    struct starstruck_handle_table parent;
    uint32_t handle = 0U, kind = 0U, rights = 0U, object = 0U;
    uint64_t free_before = pmm.free_pages;
    uint64_t task_id = 0U, reaped_id = 0U, status = 0U;

    schedule_ok = 1;
    released = 0U;
    assert(starstruck_x64_spawner_init(&spawner, &fake_scheduler, &kernel_vmm,
        &pmm, count_release, &released));
    assert(starstruck_rust_handle_table_init(&parent) == STARSTRUCK_HANDLE_OK);
    assert(starstruck_rust_handle_insert(&parent, 1U, 3U, 0x777U, &handle) ==
        STARSTRUCK_HANDLE_OK);

    assert(starstruck_x64_spawn(&spawner, starstruck_spawn_smoke_image_start,
        image_size(), &parent, &handle, 1U, &task_id, NULL) == 0);
    assert(starstruck_rust_handle_describe(&parent, handle, &kind, &rights,
        &object) == STARSTRUCK_HANDLE_EBADF);
    /* Record, address space, its table pool, code page and stack used pages. */
    assert(pmm.free_pages < free_before);

    exited_task = task_id;
    assert(starstruck_x64_spawn_reap_exited(&spawner, &reaped_id, &status) == 1);
    assert(reaped_id == task_id && status == 0x52U);
    /* The child held the moved object; teardown released it once. */
    assert(released == 1U && last_released == 0x777U);
    assert(pmm.free_pages == free_before);
    assert(starstruck_pmm_validate(&pmm));
}

static void test_failed_spawns_give_every_page_back(void)
{
    static uint8_t broken[512];
    struct starstruck_x64_spawner spawner;
    struct starstruck_handle_table parent;
    uint32_t handle = 0U, kind = 0U, rights = 0U, object = 0U;
    uint64_t free_before = pmm.free_pages;
    uint64_t task_id = 0U;

    released = 0U;
    assert(starstruck_x64_spawner_init(&spawner, &fake_scheduler, &kernel_vmm,
        &pmm, count_release, &released));
    assert(starstruck_rust_handle_table_init(&parent) == STARSTRUCK_HANDLE_OK);
    assert(starstruck_rust_handle_insert(&parent, 1U, 3U, 0x888U, &handle) ==
        STARSTRUCK_HANDLE_OK);

    /* The program loads but cannot be scheduled. */
    schedule_ok = 0;
    assert(starstruck_x64_spawn(&spawner, starstruck_spawn_smoke_image_start,
        image_size(), &parent, &handle, 1U, &task_id, NULL) ==
        STARSTRUCK_X64_SPAWN_ENOMEM);
    assert(pmm.free_pages == free_before);

    /* Not an ELF program at all. */
    schedule_ok = 1;
    assert(image_size() <= sizeof(broken));
    memcpy(broken, starstruck_spawn_smoke_image_start, image_size());
    broken[16] = 3U; /* e_type: ET_DYN */
    assert(starstruck_x64_spawn(&spawner, broken, image_size(), &parent,
        &handle, 1U, &task_id, NULL) == STARSTRUCK_X64_SPAWN_ENOEXEC);
    assert(pmm.free_pages == free_before);

    /* The parent still has its handle, and nothing was released. */
    assert(starstruck_rust_handle_describe(&parent, handle, &kind, &rights,
        &object) == STARSTRUCK_HANDLE_OK && object == 0x888U);
    assert(released == 0U);
    assert(starstruck_x64_spawn_live_children(&spawner) == 0U);
    assert(starstruck_pmm_validate(&pmm));
}

static void test_spawn_from_a_programs_memory(void)
{
    static struct starstruck_address_space parent_space;
    struct starstruck_x64_spawner spawner;
    struct starstruck_handle_table parent;
    const uint64_t image_va = STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x10000U;
    const uint64_t list_va = STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x20000U;
    uint64_t physical = 0U, free_before = 0U, task_id = 0U, reaped_id = 0U;
    uint64_t status = 0U;
    uint32_t handle = 0U;

    schedule_ok = 1;
    released = 0U;
    memset(&parent_space, 0, sizeof(parent_space));
    assert(starstruck_address_space_create(&parent_space, &kernel_vmm, &pmm, 16U));
    assert(starstruck_address_space_allocate_user_page(&parent_space, image_va,
        &physical));
    assert(starstruck_address_space_allocate_user_page(&parent_space, list_va,
        &physical));
    assert(starstruck_address_space_copy_to_user(&parent_space, image_va,
        starstruck_spawn_smoke_image_start, image_size()));
    assert(starstruck_x64_spawner_init(&spawner, &fake_scheduler, &kernel_vmm,
        &pmm, count_release, &released));
    assert(starstruck_rust_handle_table_init(&parent) == STARSTRUCK_HANDLE_OK);
    assert(starstruck_rust_handle_insert(&parent, 1U, 3U, 0x999U, &handle) ==
        STARSTRUCK_HANDLE_OK);
    assert(starstruck_address_space_copy_to_user(&parent_space, list_va,
        &handle, sizeof(handle)));
    free_before = pmm.free_pages;

    assert(starstruck_x64_spawn_from_user(&spawner, &parent_space, &parent,
        image_va, image_size(), list_va, 1U, &task_id, NULL) == 0);
    assert(starstruck_rust_handle_table_validate(&parent) == 0);
    /* The image buffer is already back; the child's pages are not. */
    assert(pmm.free_pages < free_before);

    /* A list that runs past the program's memory is refused. */
    {
        uint64_t unused = 0U;
        assert(starstruck_x64_spawn_from_user(&spawner, &parent_space, &parent,
            image_va, image_size(), list_va + 0x1000U, 1U, &unused, NULL) ==
            STARSTRUCK_X64_SPAWN_EFAULT);
    }

    exited_task = task_id;
    assert(starstruck_x64_spawn_reap_exited(&spawner, &reaped_id, &status) == 1);
    assert(reaped_id == task_id);
    assert(released == 1U && last_released == 0x999U);
    assert(pmm.free_pages == free_before);
    assert(starstruck_address_space_destroy(&parent_space));
    assert(starstruck_pmm_validate(&pmm));
}

static void test_wait_through_a_process_object(void)
{
    struct starstruck_x64_spawner spawner;
    uint64_t free_before = pmm.free_pages;
    uint64_t task_id = 0U, status = 0U;
    uint32_t object = 0U;

    schedule_ok = 1;
    released = 0U;
    assert(starstruck_x64_spawner_init(&spawner, &fake_scheduler, &kernel_vmm,
        &pmm, count_release, &released));
    assert(starstruck_x64_spawn(&spawner, starstruck_spawn_smoke_image_start,
        image_size(), NULL, NULL, 0U, &task_id, &object) == 0);
    assert(starstruck_x64_spawn_object_wait(&spawner, object, &status) ==
        STARSTRUCK_X64_SPAWN_EAGAIN_WAIT);
    exited_task = task_id;
    assert(starstruck_x64_spawn_object_wait(&spawner, object, &status) == 0);
    assert(status == 0x52U);
    /* Reaped: only the two record pages stay, until the handle goes. */
    assert(pmm.free_pages == free_before - 2U);
    starstruck_x64_spawn_object_release(&spawner, object);
    assert(pmm.free_pages == free_before);
    assert(starstruck_x64_spawn_live_children(&spawner) == 0U);
    assert(starstruck_pmm_validate(&pmm));
}

int main(void)
{
    initialize_memory();
    test_spawn_run_reap_gives_every_page_back();
    test_failed_spawns_give_every_page_back();
    test_spawn_from_a_programs_memory();
    test_wait_through_a_process_object();
    return 0;
}
