#ifndef STARSTRUCK_X64_HANDLE_TABLE_H
#define STARSTRUCK_X64_HANDLE_TABLE_H

#include <stdint.h>

/*
 * Per-process handle table, implemented in Rust
 * (rust/kernel/src/handle_table.rs). See docs/architecture/handles.md.
 *
 * A handle is `generation << 16 | (slot + 1)`; 0 is never valid. Each handle
 * has a kind and rights; lookups must name both, and duplicates can only drop
 * rights. 264 bytes per process, no allocation. The caller serializes access.
 */

#define STARSTRUCK_HANDLE_TABLE_SLOTS 32U

#define STARSTRUCK_HANDLE_OK 0
#define STARSTRUCK_HANDLE_EBADF (-9)
#define STARSTRUCK_HANDLE_EACCES (-13)
#define STARSTRUCK_HANDLE_EINVAL (-22)
#define STARSTRUCK_HANDLE_EMFILE (-24)

struct starstruck_handle_entry {
    uint16_t generation;
    uint8_t kind;
    uint8_t rights;
    uint32_t object;
};

struct starstruck_handle_table {
    struct starstruck_handle_entry entries[STARSTRUCK_HANDLE_TABLE_SLOTS];
    uint32_t live;
    uint32_t reserved;
};

_Static_assert(sizeof(struct starstruck_handle_entry) == 8U,
    "handle entries must match the Rust layout");
_Static_assert(sizeof(struct starstruck_handle_table) == 264U,
    "handle tables must match the Rust layout");
_Static_assert(_Alignof(struct starstruck_handle_table) == 4U,
    "handle tables must match the Rust alignment");

/*
 * The first handle a fresh table hands out (slot 0, generation 1). A program
 * the kernel starts with one handle finds it here, like a startup handle.
 */
#define STARSTRUCK_HANDLE_FIRST 0x10001U

int32_t starstruck_rust_handle_table_init(struct starstruck_handle_table *table);

/* kind, rights and object must be non-zero; kind and rights fit in 8 bits. */
int32_t starstruck_rust_handle_insert(
    struct starstruck_handle_table *table,
    uint32_t kind,
    uint32_t rights,
    uint32_t object,
    uint32_t *handle_out);

int32_t starstruck_rust_handle_lookup(
    const struct starstruck_handle_table *table,
    uint32_t handle,
    uint32_t kind,
    uint32_t required_rights,
    uint32_t *object_out);

/* Any kind; outputs may be NULL. Does not change the table. */
int32_t starstruck_rust_handle_describe(
    const struct starstruck_handle_table *table,
    uint32_t handle,
    uint32_t *kind_out,
    uint32_t *rights_out,
    uint32_t *object_out);

/* kind_out and object_out may be NULL. */
int32_t starstruck_rust_handle_close(
    struct starstruck_handle_table *table,
    uint32_t handle,
    uint32_t *kind_out,
    uint32_t *object_out);

/* rights must be a non-empty subset of the source handle's rights. */
int32_t starstruck_rust_handle_duplicate(
    struct starstruck_handle_table *table,
    uint32_t handle,
    uint32_t rights,
    uint32_t *handle_out);

/* For teardown: 1 when a handle was closed, 0 when empty, negative on error. */
int32_t starstruck_rust_handle_take_next(
    struct starstruck_handle_table *table,
    uint32_t *kind_out,
    uint32_t *object_out);

/* Number of open handles, or STARSTRUCK_HANDLE_EINVAL if the table is bad. */
int32_t starstruck_rust_handle_table_validate(
    const struct starstruck_handle_table *table);

/* Open handles of one kind (0 for kind 0), or STARSTRUCK_HANDLE_EINVAL. */
int32_t starstruck_rust_handle_count_kind(
    const struct starstruck_handle_table *table, uint32_t kind);

#endif
