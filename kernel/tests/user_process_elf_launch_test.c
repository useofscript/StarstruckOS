#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "handle_table.h"
#include "user_process_elf_launch.h"
#include "user_process_state.h"

static struct starstruck_address_space fake_space;
static struct starstruck_x64_user_process fake_process;
static unsigned load_calls;
static unsigned unload_calls;
static unsigned prepare_calls;
static unsigned schedule_calls;
static unsigned destroy_calls;
static int load_result;
static int prepare_result;
static int schedule_result;
static int destroy_result;
static int unload_result;
static unsigned table_init_calls;
static unsigned attach_calls;
static int table_init_result;
static int attach_result;
static struct starstruck_handle_table fake_handles;
static struct starstruck_handle_table *attached_handles;

int32_t starstruck_rust_handle_table_init(struct starstruck_handle_table *table)
{
    assert(table == &fake_handles);
    assert(prepare_calls == 1U && schedule_calls == 0U);
    ++table_init_calls;
    return table_init_result ? STARSTRUCK_HANDLE_OK : STARSTRUCK_HANDLE_EINVAL;
}

int starstruck_x64_user_process_attach_handles(
    struct starstruck_x64_user_process *process,
    struct starstruck_handle_table *table)
{
    assert(process == &fake_process);
    assert(table == &fake_handles);
    assert(table_init_calls == 1U && schedule_calls == 0U);
    ++attach_calls;
    if (attach_result)
        attached_handles = table;
    return attach_result;
}

int starstruck_address_space_validate(
    const struct starstruck_address_space *space)
{
    return space == &fake_space && space->initialized == 1U;
}

int starstruck_x64_user_elf_load(
    struct starstruck_address_space *space,
    const void *image,
    size_t image_size,
    uint64_t *entry_point_out)
{
    assert(space == &fake_space);
    assert(image != NULL);
    assert(image_size != 0U);
    ++load_calls;
    *entry_point_out = 0x700000001000ULL;
    return load_result;
}

int starstruck_x64_user_elf_unload(
    struct starstruck_address_space *space,
    const void *image,
    size_t image_size)
{
    assert(space == &fake_space);
    assert(image != NULL);
    assert(image_size != 0U);
    ++unload_calls;
    return unload_result;
}

int starstruck_x64_user_process_prepare_with_allocated_stack(
    struct starstruck_x64_user_process *process,
    struct starstruck_address_space *space,
    uint64_t entry,
    const char *const argv[],
    size_t argc,
    const char *const envp[],
    size_t envc,
    uint64_t requested_rflags)
{
    (void)argv;
    (void)argc;
    (void)envp;
    (void)envc;
    (void)requested_rflags;
    assert(process == &fake_process);
    assert(space == &fake_space);
    assert(entry == 0x700000001000ULL);
    ++prepare_calls;
    if (prepare_result)
        starstruck_x64_user_process_state(process)->initialized = 1U;
    return prepare_result;
}

int starstruck_x64_user_process_is_prepared(
    const struct starstruck_x64_user_process *process)
{
    return process != NULL &&
           starstruck_x64_user_process_state_const(process)->initialized != 0U;
}

int starstruck_x64_user_process_schedule(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    uint64_t *task_id_out)
{
    assert(scheduler != NULL);
    assert(process == &fake_process);
    ++schedule_calls;
    if (schedule_result)
        *task_id_out = 42U;
    return schedule_result;
}

int starstruck_x64_user_process_destroy(
    struct starstruck_x64_user_process *process)
{
    assert(process == &fake_process);
    ++destroy_calls;
    if (destroy_result)
        starstruck_x64_user_process_state(process)->initialized = 0U;
    return destroy_result;
}

static void reset_fixture(void)
{
    memset(&fake_space, 0, sizeof(fake_space));
    memset(&fake_process, 0, sizeof(fake_process));
    fake_space.initialized = 1U;
    load_calls = 0U;
    unload_calls = 0U;
    prepare_calls = 0U;
    schedule_calls = 0U;
    destroy_calls = 0U;
    load_result = STARSTRUCK_X64_USER_ELF_OK;
    prepare_result = 1;
    schedule_result = 1;
    destroy_result = 1;
    unload_result = 1;
    table_init_calls = 0U;
    attach_calls = 0U;
    table_init_result = 1;
    attach_result = 1;
    attached_handles = NULL;
}

static int launch_with(struct starstruck_handle_table *handles, uint64_t *task_id_out)
{
    static const uint8_t image[64] = {0U};
    return starstruck_x64_user_process_launch_elf(
        (struct starstruck_x64_scheduler *)(uintptr_t)1U,
        &fake_process, handles, &fake_space, image, sizeof(image),
        NULL, 0U, NULL, 0U, 0x202U, task_id_out);
}

static int launch(uint64_t *task_id_out)
{
    return launch_with(NULL, task_id_out);
}

static void test_handles_attached_before_schedule(void)
{
    uint64_t task_id = UINT64_MAX;
    reset_fixture();
    assert(launch_with(&fake_handles, &task_id) == STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_OK);
    assert(task_id == 42U);
    assert(table_init_calls == 1U && attach_calls == 1U);
    assert(attached_handles == &fake_handles);
    assert(schedule_calls == 1U && destroy_calls == 0U && unload_calls == 0U);
}

static void test_no_handles_skips_table(void)
{
    uint64_t task_id = UINT64_MAX;
    reset_fixture();
    assert(launch(&task_id) == STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_OK);
    assert(table_init_calls == 0U && attach_calls == 0U);
}

static void test_handle_setup_failure_destroys_then_unloads(void)
{
    uint64_t task_id = 7U;

    reset_fixture();
    table_init_result = 0;
    assert(launch_with(&fake_handles, &task_id) == STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_HANDLES);
    assert(task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID);
    assert(attach_calls == 0U && schedule_calls == 0U);
    assert(destroy_calls == 1U && unload_calls == 1U);

    reset_fixture();
    attach_result = 0;
    assert(launch_with(&fake_handles, &task_id) == STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_HANDLES);
    assert(attach_calls == 1U && schedule_calls == 0U);
    assert(destroy_calls == 1U && unload_calls == 1U);

    /* If teardown fails, the image mappings stay for the live owner. */
    reset_fixture();
    attach_result = 0;
    destroy_result = 0;
    assert(launch_with(&fake_handles, &task_id) == STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP);
    assert(destroy_calls == 1U && unload_calls == 0U);
}

static void test_success_schedules_process_without_unloading(void)
{
    uint64_t task_id = UINT64_MAX;
    reset_fixture();
    assert(launch(&task_id) == STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_OK);
    assert(task_id == 42U);
    assert(load_calls == 1U && prepare_calls == 1U && schedule_calls == 1U);
    assert(destroy_calls == 0U && unload_calls == 0U);
}

static void test_prepare_failure_unloads_image(void)
{
    uint64_t task_id = 7U;
    reset_fixture();
    prepare_result = 0;
    assert(launch(&task_id) == STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_PROCESS);
    assert(task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID);
    assert(load_calls == 1U && prepare_calls == 1U);
    assert(schedule_calls == 0U && destroy_calls == 0U && unload_calls == 1U);
}

static void test_schedule_failure_destroys_process_then_unloads(void)
{
    uint64_t task_id = 7U;
    reset_fixture();
    schedule_result = 0;
    assert(launch(&task_id) == STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_SCHEDULE);
    assert(task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID);
    assert(destroy_calls == 1U && unload_calls == 1U);
}

static void test_cleanup_failure_preserves_image_mappings(void)
{
    uint64_t task_id = 7U;
    reset_fixture();
    schedule_result = 0;
    destroy_result = 0;
    assert(launch(&task_id) == STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP);
    assert(destroy_calls == 1U && unload_calls == 0U);
}

static void test_load_failure_does_not_prepare_or_unload(void)
{
    uint64_t task_id = 7U;
    reset_fixture();
    load_result = STARSTRUCK_X64_USER_ELF_ERROR_FORMAT;
    assert(launch(&task_id) == STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_ELF);
    assert(task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID);
    assert(prepare_calls == 0U && schedule_calls == 0U && unload_calls == 0U);
}

int main(void)
{
    test_success_schedules_process_without_unloading();
    test_prepare_failure_unloads_image();
    test_schedule_failure_destroys_process_then_unloads();
    test_cleanup_failure_preserves_image_mappings();
    test_load_failure_does_not_prepare_or_unload();
    test_handles_attached_before_schedule();
    test_no_handles_skips_table();
    test_handle_setup_failure_destroys_then_unloads();
    return 0;
}
