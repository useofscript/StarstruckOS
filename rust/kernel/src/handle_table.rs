//! Per-process handle table.
//!
//! A handle is the number a program uses to name a kernel object it was given
//! (later: an IPC channel, a file, a shared memory region). The program never
//! sees kernel pointers or object ids, only handles from its own table.
//!
//! Design, chosen for low RAM and safety:
//! - Fixed size: [`HANDLE_TABLE_SLOTS`] entries of 8 bytes, 264 bytes per
//!   process, no allocation, no locking inside (the caller serializes).
//! - A handle value is `generation << 16 | (slot + 1)`. Closing a handle and
//!   reusing its slot bumps the slot's generation, so an old handle value can
//!   never reach the new object (no use-after-close confusion).
//! - Every handle carries a kind and a set of rights. A lookup must name the
//!   kind it expects and the rights it needs. Duplicating a handle can only
//!   keep or drop rights, never add them.
//! - Value 0 is never a valid handle.

use core::mem::{align_of, size_of};
use core::ptr;

/// Number of handles one process can hold at once.
pub const HANDLE_TABLE_SLOTS: usize = 32;

pub const HANDLE_OK: i32 = 0;
/// The handle value is not open in this table (closed, stale or malformed).
pub const HANDLE_EBADF: i32 = -9;
/// The handle is open but lacks a required right.
pub const HANDLE_EACCES: i32 = -13;
/// A bad argument: null pointer, zero kind, zero rights, zero object, or a
/// handle of a different kind than expected.
pub const HANDLE_EINVAL: i32 = -22;
/// Every slot is in use.
pub const HANDLE_EMFILE: i32 = -24;

const SLOT_BITS: u32 = 16;
const SLOT_MASK: u32 = (1 << SLOT_BITS) - 1;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct HandleEntry {
    /// Bumped every time the slot is filled; never 0 once used.
    pub generation: u16,
    /// 0 means the slot is free.
    pub kind: u8,
    pub rights: u8,
    /// Kernel object id; meaningful only while `kind != 0`.
    pub object: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct HandleTable {
    pub entries: [HandleEntry; HANDLE_TABLE_SLOTS],
    /// Number of open handles.
    pub live: u32,
    pub reserved: u32,
}

const _: () = assert!(size_of::<HandleEntry>() == 8);
const _: () = assert!(size_of::<HandleTable>() == 264);
const _: () = assert!(align_of::<HandleTable>() == 4);
const _: () = assert!(HANDLE_TABLE_SLOTS < SLOT_MASK as usize);

/// What a closed handle referred to, so the caller can drop its reference.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct ClosedHandle {
    pub kind: u8,
    pub object: u32,
}

fn encode(slot: usize, generation: u16) -> u32 {
    (u32::from(generation) << SLOT_BITS) | (slot as u32 + 1)
}

impl HandleTable {
    pub const fn new() -> Self {
        Self {
            entries: [HandleEntry {
                generation: 0,
                kind: 0,
                rights: 0,
                object: 0,
            }; HANDLE_TABLE_SLOTS],
            live: 0,
            reserved: 0,
        }
    }

    /// Slot index of an open handle, or `HANDLE_EBADF`.
    fn slot_of(&self, handle: u32) -> Result<usize, i32> {
        let low = handle & SLOT_MASK;
        let generation = handle >> SLOT_BITS;
        if low == 0 || low as usize > HANDLE_TABLE_SLOTS || generation == 0 {
            return Err(HANDLE_EBADF);
        }
        let slot = low as usize - 1;
        let entry = &self.entries[slot];
        if entry.kind == 0 || u32::from(entry.generation) != generation {
            return Err(HANDLE_EBADF);
        }
        Ok(slot)
    }

    /// Store a new handle and return its value.
    pub fn insert(&mut self, kind: u8, rights: u8, object: u32) -> Result<u32, i32> {
        if kind == 0 || rights == 0 || object == 0 {
            return Err(HANDLE_EINVAL);
        }
        let Some(slot) = self.entries.iter().position(|entry| entry.kind == 0) else {
            return Err(HANDLE_EMFILE);
        };
        let entry = &mut self.entries[slot];
        let mut generation = entry.generation.wrapping_add(1);
        if generation == 0 {
            generation = 1;
        }
        *entry = HandleEntry {
            generation,
            kind,
            rights,
            object,
        };
        self.live += 1;
        Ok(encode(slot, generation))
    }

    /// Return the object behind `handle` if it has `kind` and every right in
    /// `required_rights`.
    pub fn lookup(&self, handle: u32, kind: u8, required_rights: u8) -> Result<u32, i32> {
        if kind == 0 {
            return Err(HANDLE_EINVAL);
        }
        let entry = &self.entries[self.slot_of(handle)?];
        if entry.kind != kind {
            return Err(HANDLE_EINVAL);
        }
        if entry.rights & required_rights != required_rights {
            return Err(HANDLE_EACCES);
        }
        Ok(entry.object)
    }

    /// Report the kind, rights and object of an open handle of any kind,
    /// without changing the table.
    pub fn describe(&self, handle: u32) -> Result<(u8, u8, u32), i32> {
        let entry = &self.entries[self.slot_of(handle)?];
        Ok((entry.kind, entry.rights, entry.object))
    }

    /// Close `handle` and report what it referred to.
    pub fn close(&mut self, handle: u32) -> Result<ClosedHandle, i32> {
        let slot = self.slot_of(handle)?;
        Ok(self.clear_slot(slot))
    }

    /// Make a second handle to the same object with `rights`, which must be a
    /// non-empty subset of the source handle's rights.
    pub fn duplicate(&mut self, handle: u32, rights: u8) -> Result<u32, i32> {
        let source = self.entries[self.slot_of(handle)?];
        if rights == 0 {
            return Err(HANDLE_EINVAL);
        }
        if rights & !source.rights != 0 {
            return Err(HANDLE_EACCES);
        }
        self.insert(source.kind, rights, source.object)
    }

    /// Close the lowest open handle, for process teardown. `None` when empty.
    pub fn take_next(&mut self) -> Option<ClosedHandle> {
        let slot = self.entries.iter().position(|entry| entry.kind != 0)?;
        Some(self.clear_slot(slot))
    }

    fn clear_slot(&mut self, slot: usize) -> ClosedHandle {
        let entry = &mut self.entries[slot];
        let closed = ClosedHandle {
            kind: entry.kind,
            object: entry.object,
        };
        // Keep the generation so the next insert into this slot bumps it.
        entry.kind = 0;
        entry.rights = 0;
        entry.object = 0;
        self.live -= 1;
        closed
    }

    /// Number of open handles of one kind.
    pub fn count_kind(&self, kind: u8) -> u32 {
        self.entries
            .iter()
            .filter(|entry| entry.kind == kind && kind != 0)
            .count() as u32
    }

    /// Check the table's own invariants.
    pub fn validate(&self) -> bool {
        let mut open = 0u32;
        for entry in &self.entries {
            if entry.kind == 0 {
                if entry.rights != 0 || entry.object != 0 {
                    return false;
                }
            } else {
                if entry.generation == 0 || entry.rights == 0 || entry.object == 0 {
                    return false;
                }
                open += 1;
            }
        }
        open == self.live && self.reserved == 0
    }
}

unsafe fn table_ref<'a>(table: *const HandleTable) -> Option<&'a HandleTable> {
    if table.is_null() || !(table as usize).is_multiple_of(align_of::<HandleTable>()) {
        return None;
    }
    // SAFETY: The caller guarantees a readable, aligned table object.
    Some(unsafe { &*table })
}

unsafe fn table_mut<'a>(table: *mut HandleTable) -> Option<&'a mut HandleTable> {
    if table.is_null() || !(table as usize).is_multiple_of(align_of::<HandleTable>()) {
        return None;
    }
    // SAFETY: The caller guarantees an exclusively writable, aligned table object.
    Some(unsafe { &mut *table })
}

fn narrow(value: u32) -> Option<u8> {
    u8::try_from(value).ok()
}

unsafe fn write_out(out: *mut u32, value: u32) {
    if !out.is_null() {
        // SAFETY: The caller guarantees a non-null output is writable and aligned.
        unsafe { ptr::write(out, value) };
    }
}

/// Reset `table` to empty (all generations 0).
///
/// # Safety
/// A non-null pointer must reference writable, aligned storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_handle_table_init(table: *mut HandleTable) -> i32 {
    let Some(table) = (unsafe { table_mut(table) }) else {
        return HANDLE_EINVAL;
    };
    *table = HandleTable::new();
    HANDLE_OK
}

/// Add a handle. `kind` and `rights` must fit in 8 bits.
///
/// # Safety
/// `table` must be exclusively writable and valid; `handle_out` must be a
/// separate, writable, aligned u32.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_handle_insert(
    table: *mut HandleTable,
    kind: u32,
    rights: u32,
    object: u32,
    handle_out: *mut u32,
) -> i32 {
    if handle_out.is_null() {
        return HANDLE_EINVAL;
    }
    unsafe { write_out(handle_out, 0) };
    let (Some(table), Some(kind), Some(rights)) =
        (unsafe { table_mut(table) }, narrow(kind), narrow(rights))
    else {
        return HANDLE_EINVAL;
    };
    match table.insert(kind, rights, object) {
        Ok(handle) => {
            unsafe { write_out(handle_out, handle) };
            HANDLE_OK
        }
        Err(error) => error,
    }
}

/// Look up an open handle of `kind` that has every right in `required_rights`.
///
/// # Safety
/// `table` must be readable and valid; `object_out` must be a separate,
/// writable, aligned u32.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_handle_lookup(
    table: *const HandleTable,
    handle: u32,
    kind: u32,
    required_rights: u32,
    object_out: *mut u32,
) -> i32 {
    if object_out.is_null() {
        return HANDLE_EINVAL;
    }
    unsafe { write_out(object_out, 0) };
    let (Some(table), Some(kind), Some(required_rights)) = (
        unsafe { table_ref(table) },
        narrow(kind),
        narrow(required_rights),
    ) else {
        return HANDLE_EINVAL;
    };
    match table.lookup(handle, kind, required_rights) {
        Ok(object) => {
            unsafe { write_out(object_out, object) };
            HANDLE_OK
        }
        Err(error) => error,
    }
}

/// Describe an open handle of any kind. The optional outputs receive its
/// kind, rights and object; the table is not changed.
///
/// # Safety
/// `table` must be readable and valid; non-null outputs must be separate,
/// writable, aligned u32s.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_handle_describe(
    table: *const HandleTable,
    handle: u32,
    kind_out: *mut u32,
    rights_out: *mut u32,
    object_out: *mut u32,
) -> i32 {
    unsafe {
        write_out(kind_out, 0);
        write_out(rights_out, 0);
        write_out(object_out, 0);
    }
    let Some(table) = (unsafe { table_ref(table) }) else {
        return HANDLE_EINVAL;
    };
    match table.describe(handle) {
        Ok((kind, rights, object)) => {
            unsafe {
                write_out(kind_out, u32::from(kind));
                write_out(rights_out, u32::from(rights));
                write_out(object_out, object);
            }
            HANDLE_OK
        }
        Err(error) => error,
    }
}

/// Close a handle. The optional outputs receive what it referred to.
///
/// # Safety
/// `table` must be exclusively writable and valid; non-null outputs must be
/// separate, writable, aligned u32s.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_handle_close(
    table: *mut HandleTable,
    handle: u32,
    kind_out: *mut u32,
    object_out: *mut u32,
) -> i32 {
    unsafe {
        write_out(kind_out, 0);
        write_out(object_out, 0);
    }
    let Some(table) = (unsafe { table_mut(table) }) else {
        return HANDLE_EINVAL;
    };
    match table.close(handle) {
        Ok(closed) => {
            unsafe {
                write_out(kind_out, u32::from(closed.kind));
                write_out(object_out, closed.object);
            }
            HANDLE_OK
        }
        Err(error) => error,
    }
}

/// Duplicate a handle with the same or fewer rights.
///
/// # Safety
/// `table` must be exclusively writable and valid; `handle_out` must be a
/// separate, writable, aligned u32.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_handle_duplicate(
    table: *mut HandleTable,
    handle: u32,
    rights: u32,
    handle_out: *mut u32,
) -> i32 {
    if handle_out.is_null() {
        return HANDLE_EINVAL;
    }
    unsafe { write_out(handle_out, 0) };
    let (Some(table), Some(rights)) = (unsafe { table_mut(table) }, narrow(rights)) else {
        return HANDLE_EINVAL;
    };
    match table.duplicate(handle, rights) {
        Ok(new_handle) => {
            unsafe { write_out(handle_out, new_handle) };
            HANDLE_OK
        }
        Err(error) => error,
    }
}

/// Close the lowest open handle for teardown. Returns 1 when one was closed
/// (outputs filled), 0 when the table is empty, or a negative error.
///
/// # Safety
/// `table` must be exclusively writable and valid; non-null outputs must be
/// separate, writable, aligned u32s.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_handle_take_next(
    table: *mut HandleTable,
    kind_out: *mut u32,
    object_out: *mut u32,
) -> i32 {
    unsafe {
        write_out(kind_out, 0);
        write_out(object_out, 0);
    }
    let Some(table) = (unsafe { table_mut(table) }) else {
        return HANDLE_EINVAL;
    };
    match table.take_next() {
        Some(closed) => {
            unsafe {
                write_out(kind_out, u32::from(closed.kind));
                write_out(object_out, closed.object);
            }
            1
        }
        None => 0,
    }
}

/// Returns the number of open handles, or a negative error if the table is
/// null, misaligned or fails its invariants.
///
/// # Safety
/// A non-null `table` must be readable and aligned.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_handle_table_validate(table: *const HandleTable) -> i32 {
    match unsafe { table_ref(table) } {
        Some(table) if table.validate() => table.live as i32,
        _ => HANDLE_EINVAL,
    }
}

/// Returns the number of open handles of `kind` (0 for kind 0), or a
/// negative error if the table is null, misaligned or fails its invariants.
///
/// # Safety
/// A non-null `table` must be readable and aligned.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_handle_count_kind(
    table: *const HandleTable,
    kind: u32,
) -> i32 {
    match unsafe { table_ref(table) } {
        Some(table) if table.validate() => match u8::try_from(kind) {
            Ok(kind) => table.count_kind(kind) as i32,
            Err(_) => 0,
        },
        _ => HANDLE_EINVAL,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const KIND_CHANNEL: u8 = 1;
    const KIND_MEMORY: u8 = 2;
    const READ: u8 = 1;
    const WRITE: u8 = 2;
    const DUPLICATE: u8 = 4;

    #[test]
    fn count_kind_counts_open_handles_of_one_kind() {
        let mut table = HandleTable::new();
        assert_eq!(table.count_kind(KIND_CHANNEL), 0);
        let a = table.insert(KIND_CHANNEL, READ, 7).unwrap();
        table.insert(KIND_CHANNEL, READ, 8).unwrap();
        table.insert(KIND_MEMORY, READ, 9).unwrap();
        assert_eq!(table.count_kind(KIND_CHANNEL), 2);
        assert_eq!(table.count_kind(KIND_MEMORY), 1);
        assert_eq!(table.count_kind(0), 0);
        table.close(a).unwrap();
        assert_eq!(table.count_kind(KIND_CHANNEL), 1);
        // SAFETY: A live, aligned table.
        unsafe {
            assert_eq!(
                starstruck_rust_handle_count_kind(&table, KIND_CHANNEL as u32),
                1
            );
            assert_eq!(starstruck_rust_handle_count_kind(&table, 0x1FF), 0);
            assert_eq!(
                starstruck_rust_handle_count_kind(core::ptr::null(), 1),
                HANDLE_EINVAL
            );
        }
    }

    #[test]
    fn describe_reports_any_open_handle_without_changing_it() {
        let mut table = HandleTable::new();
        let handle = table.insert(KIND_MEMORY, READ | WRITE, 77).unwrap();
        assert_eq!(table.describe(handle), Ok((KIND_MEMORY, READ | WRITE, 77)));
        assert_eq!(table.live, 1);
        assert_eq!(table.describe(0), Err(HANDLE_EBADF));
        assert_eq!(table.describe(handle + 1), Err(HANDLE_EBADF));
        table.close(handle).unwrap();
        assert_eq!(table.describe(handle), Err(HANDLE_EBADF));

        let handle = table.insert(KIND_CHANNEL, WRITE, 9).unwrap();
        let (mut kind, mut rights, mut object) = (7u32, 7u32, 7u32);
        let result = unsafe {
            starstruck_rust_handle_describe(&table, handle, &mut kind, &mut rights, &mut object)
        };
        assert_eq!(result, HANDLE_OK);
        assert_eq!(
            (kind, rights, object),
            (u32::from(KIND_CHANNEL), u32::from(WRITE), 9)
        );
        let result = unsafe {
            starstruck_rust_handle_describe(
                &table,
                handle,
                core::ptr::null_mut(),
                core::ptr::null_mut(),
                &mut object,
            )
        };
        assert_eq!((result, object), (HANDLE_OK, 9));
        let result = unsafe {
            starstruck_rust_handle_describe(&table, 0, &mut kind, &mut rights, &mut object)
        };
        assert_eq!((result, kind, rights, object), (HANDLE_EBADF, 0, 0, 0));
        let result = unsafe {
            starstruck_rust_handle_describe(
                core::ptr::null(),
                handle,
                &mut kind,
                &mut rights,
                &mut object,
            )
        };
        assert_eq!(result, HANDLE_EINVAL);
    }

    #[test]
    fn insert_lookup_close_round_trip() {
        let mut table = HandleTable::new();
        let handle = table.insert(KIND_CHANNEL, READ | WRITE, 77).unwrap();
        assert_ne!(handle, 0);
        assert_eq!(table.lookup(handle, KIND_CHANNEL, READ), Ok(77));
        assert_eq!(table.lookup(handle, KIND_CHANNEL, READ | WRITE), Ok(77));
        assert_eq!(table.live, 1);
        assert!(table.validate());
        assert_eq!(
            table.close(handle),
            Ok(ClosedHandle {
                kind: KIND_CHANNEL,
                object: 77
            })
        );
        assert_eq!(table.live, 0);
        assert!(table.validate());
        assert_eq!(table.lookup(handle, KIND_CHANNEL, READ), Err(HANDLE_EBADF));
        assert_eq!(table.close(handle), Err(HANDLE_EBADF));
    }

    #[test]
    fn stale_handle_cannot_reach_new_object() {
        let mut table = HandleTable::new();
        let old = table.insert(KIND_CHANNEL, READ, 1).unwrap();
        table.close(old).unwrap();
        let new = table.insert(KIND_CHANNEL, READ, 2).unwrap();
        // Same slot, different generation.
        assert_eq!(old & SLOT_MASK, new & SLOT_MASK);
        assert_ne!(old, new);
        assert_eq!(table.lookup(old, KIND_CHANNEL, READ), Err(HANDLE_EBADF));
        assert_eq!(table.lookup(new, KIND_CHANNEL, READ), Ok(2));
    }

    #[test]
    fn generation_wraps_past_zero() {
        let mut table = HandleTable::new();
        table.entries[0].generation = u16::MAX;
        let handle = table.insert(KIND_CHANNEL, READ, 5).unwrap();
        assert_eq!(handle >> SLOT_BITS, 1);
        assert_eq!(table.lookup(handle, KIND_CHANNEL, READ), Ok(5));
    }

    #[test]
    fn kind_and_rights_are_enforced() {
        let mut table = HandleTable::new();
        let handle = table.insert(KIND_CHANNEL, READ, 9).unwrap();
        assert_eq!(table.lookup(handle, KIND_MEMORY, READ), Err(HANDLE_EINVAL));
        assert_eq!(
            table.lookup(handle, KIND_CHANNEL, WRITE),
            Err(HANDLE_EACCES)
        );
        assert_eq!(table.lookup(handle, 0, READ), Err(HANDLE_EINVAL));
    }

    #[test]
    fn malformed_handles_are_rejected() {
        let mut table = HandleTable::new();
        let handle = table.insert(KIND_CHANNEL, READ, 9).unwrap();
        for bad in [
            0,
            handle & SLOT_MASK,
            handle & !SLOT_MASK,
            (handle & !SLOT_MASK) | (HANDLE_TABLE_SLOTS as u32 + 1),
            handle ^ (1 << SLOT_BITS),
            u32::MAX,
        ] {
            assert_eq!(
                table.lookup(bad, KIND_CHANNEL, READ),
                Err(HANDLE_EBADF),
                "{bad:#x}"
            );
        }
    }

    #[test]
    fn duplicate_can_only_drop_rights() {
        let mut table = HandleTable::new();
        let handle = table.insert(KIND_MEMORY, READ | DUPLICATE, 3).unwrap();
        assert_eq!(table.duplicate(handle, READ | WRITE), Err(HANDLE_EACCES));
        assert_eq!(table.duplicate(handle, 0), Err(HANDLE_EINVAL));
        let copy = table.duplicate(handle, READ).unwrap();
        assert_ne!(copy, handle);
        assert_eq!(table.lookup(copy, KIND_MEMORY, READ), Ok(3));
        assert_eq!(
            table.lookup(copy, KIND_MEMORY, DUPLICATE),
            Err(HANDLE_EACCES)
        );
        assert_eq!(table.live, 2);
        table.close(handle).unwrap();
        assert_eq!(table.lookup(copy, KIND_MEMORY, READ), Ok(3));
    }

    #[test]
    fn full_table_and_bad_arguments() {
        let mut table = HandleTable::new();
        for i in 0..HANDLE_TABLE_SLOTS {
            table.insert(KIND_CHANNEL, READ, i as u32 + 1).unwrap();
        }
        assert_eq!(table.insert(KIND_CHANNEL, READ, 100), Err(HANDLE_EMFILE));
        assert_eq!(table.live as usize, HANDLE_TABLE_SLOTS);
        assert!(table.validate());

        let mut empty = HandleTable::new();
        assert_eq!(empty.insert(0, READ, 1), Err(HANDLE_EINVAL));
        assert_eq!(empty.insert(KIND_CHANNEL, 0, 1), Err(HANDLE_EINVAL));
        assert_eq!(empty.insert(KIND_CHANNEL, READ, 0), Err(HANDLE_EINVAL));
        assert_eq!(empty.live, 0);
    }

    #[test]
    fn take_next_drains_in_slot_order() {
        let mut table = HandleTable::new();
        let a = table.insert(KIND_CHANNEL, READ, 10).unwrap();
        let _b = table.insert(KIND_MEMORY, READ, 20).unwrap();
        let _c = table.insert(KIND_CHANNEL, READ, 30).unwrap();
        table.close(a).unwrap();
        assert_eq!(table.take_next().map(|c| c.object), Some(20));
        assert_eq!(table.take_next().map(|c| c.object), Some(30));
        assert_eq!(table.take_next(), None);
        assert_eq!(table.live, 0);
        assert!(table.validate());
    }

    #[test]
    fn validate_catches_corruption() {
        let mut table = HandleTable::new();
        table.insert(KIND_CHANNEL, READ, 1).unwrap();
        let mut broken = table;
        broken.live = 2;
        assert!(!broken.validate());
        let mut broken = table;
        broken.entries[1].object = 5;
        assert!(!broken.validate());
        let mut broken = table;
        broken.entries[0].rights = 0;
        assert!(!broken.validate());
    }

    #[test]
    fn ffi_rejects_null_and_wide_values() {
        let mut table = HandleTable::new();
        let mut handle = 0u32;
        let mut object = 0u32;
        unsafe {
            assert_eq!(
                starstruck_rust_handle_table_init(ptr::null_mut()),
                HANDLE_EINVAL
            );
            assert_eq!(starstruck_rust_handle_table_init(&mut table), HANDLE_OK);
            assert_eq!(
                starstruck_rust_handle_insert(&mut table, 256, 1, 1, &mut handle),
                HANDLE_EINVAL
            );
            assert_eq!(
                starstruck_rust_handle_insert(&mut table, 1, 1, 1, ptr::null_mut()),
                HANDLE_EINVAL
            );
            assert_eq!(
                starstruck_rust_handle_insert(&mut table, 1, 3, 42, &mut handle),
                HANDLE_OK
            );
            assert_eq!(
                starstruck_rust_handle_lookup(&table, handle, 1, 2, &mut object),
                HANDLE_OK
            );
            assert_eq!(object, 42);
            assert_eq!(starstruck_rust_handle_table_validate(&table), 1);
            assert_eq!(
                starstruck_rust_handle_close(&mut table, handle, ptr::null_mut(), ptr::null_mut()),
                HANDLE_OK
            );
            assert_eq!(starstruck_rust_handle_table_validate(&table), 0);
            assert_eq!(
                starstruck_rust_handle_table_validate(ptr::null()),
                HANDLE_EINVAL
            );
        }
    }
}
