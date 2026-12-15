#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "handle_table.h"

#define KIND_CHANNEL 1U
#define KIND_MEMORY 2U
#define RIGHT_READ 1U
#define RIGHT_WRITE 2U

/* The C view of the layout must match Rust's: check offsets the kernel uses. */
static void test_layout(void)
{
    assert(offsetof(struct starstruck_handle_entry, generation) == 0U);
    assert(offsetof(struct starstruck_handle_entry, kind) == 2U);
    assert(offsetof(struct starstruck_handle_entry, rights) == 3U);
    assert(offsetof(struct starstruck_handle_entry, object) == 4U);
    assert(offsetof(struct starstruck_handle_table, live) == 256U);
}

static void test_lifecycle_through_c_abi(void)
{
    struct starstruck_handle_table table;
    uint32_t handle, copy, object, kind;

    memset(&table, 0xA5, sizeof(table));
    assert(starstruck_rust_handle_table_init(&table) == STARSTRUCK_HANDLE_OK);
    assert(starstruck_rust_handle_table_validate(&table) == 0);

    assert(starstruck_rust_handle_insert(&table, KIND_CHANNEL,
        RIGHT_READ | RIGHT_WRITE, 500U, &handle) == STARSTRUCK_HANDLE_OK);
    /* A fresh table's first handle is the documented startup handle. */
    assert(handle == STARSTRUCK_HANDLE_FIRST);
    /* The Rust side wrote fields the C struct can read directly. */
    assert(table.live == 1U);
    assert(table.entries[(handle & 0xFFFFU) - 1U].object == 500U);

    assert(starstruck_rust_handle_lookup(&table, handle, KIND_CHANNEL,
        RIGHT_WRITE, &object) == STARSTRUCK_HANDLE_OK);
    assert(object == 500U);
    assert(starstruck_rust_handle_lookup(&table, handle, KIND_MEMORY,
        RIGHT_READ, &object) == STARSTRUCK_HANDLE_EINVAL);
    assert(object == 0U);

    assert(starstruck_rust_handle_duplicate(&table, handle, RIGHT_READ,
        &copy) == STARSTRUCK_HANDLE_OK);
    assert(starstruck_rust_handle_lookup(&table, copy, KIND_CHANNEL,
        RIGHT_WRITE, &object) == STARSTRUCK_HANDLE_EACCES);

    assert(starstruck_rust_handle_close(&table, handle, &kind, &object) ==
        STARSTRUCK_HANDLE_OK);
    assert(kind == KIND_CHANNEL && object == 500U);
    assert(starstruck_rust_handle_close(&table, handle, NULL, NULL) ==
        STARSTRUCK_HANDLE_EBADF);

    assert(starstruck_rust_handle_take_next(&table, &kind, &object) == 1);
    assert(kind == KIND_CHANNEL && object == 500U);
    assert(starstruck_rust_handle_take_next(&table, &kind, &object) == 0);
    assert(starstruck_rust_handle_table_validate(&table) == 0);
}

static void test_full_table_and_corruption(void)
{
    struct starstruck_handle_table table;
    uint32_t handle, i;

    assert(starstruck_rust_handle_table_init(&table) == STARSTRUCK_HANDLE_OK);
    for (i = 0U; i < STARSTRUCK_HANDLE_TABLE_SLOTS; ++i)
        assert(starstruck_rust_handle_insert(&table, KIND_MEMORY, RIGHT_READ,
            i + 1U, &handle) == STARSTRUCK_HANDLE_OK);
    assert(starstruck_rust_handle_insert(&table, KIND_MEMORY, RIGHT_READ,
        99U, &handle) == STARSTRUCK_HANDLE_EMFILE);
    assert(handle == 0U);
    assert(starstruck_rust_handle_table_validate(&table) ==
        (int32_t)STARSTRUCK_HANDLE_TABLE_SLOTS);

    table.live = 3U;
    assert(starstruck_rust_handle_table_validate(&table) ==
        STARSTRUCK_HANDLE_EINVAL);
    assert(starstruck_rust_handle_table_validate(NULL) ==
        STARSTRUCK_HANDLE_EINVAL);
    assert(starstruck_rust_handle_insert(NULL, KIND_MEMORY, RIGHT_READ, 1U,
        &handle) == STARSTRUCK_HANDLE_EINVAL);
}

int main(void)
{
    test_layout();
    test_lifecycle_through_c_abi();
    test_full_table_and_corruption();
    puts("handle table tests passed.");
    return 0;
}
