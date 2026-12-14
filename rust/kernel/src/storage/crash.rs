//! Crash-injection helpers for host tests of write ordering.
//!
//! [`RecordingDevice`] is an in-memory block device that logs every sector
//! write and every flush. [`for_each_crash_state`] then rebuilds every disk
//! image a crash could leave behind, under the assumptions in
//! `docs/architecture/storage-write-safety.md`:
//!
//! - a single 512-byte sector write is atomic, so a multi-sector write is
//!   logged as one write per sector and may land partly;
//! - every write issued before a completed flush is durable;
//! - writes issued since the last flush may land in any combination, and a
//!   sector written more than once since then may hold any of those values
//!   (the device may reorder them).
//!
//! A filesystem test runs an operation on a [`RecordingDevice`], then checks
//! its invariants on every state.

extern crate std;

use std::vec::Vec;

use super::block::{BlockDevice, BlockError, BlockRange};

pub(crate) const SECTOR: usize = 512;

/// One logged request.
#[derive(Clone, Debug, Eq, PartialEq)]
pub(crate) enum Op {
    Write { sector: u64, data: Vec<u8> },
    Flush,
}

/// An in-memory disk that logs writes and flushes.
pub(crate) struct RecordingDevice {
    image: Vec<u8>,
    ops: Vec<Op>,
}

impl RecordingDevice {
    pub(crate) fn new(image: Vec<u8>) -> Self {
        assert!(!image.is_empty() && image.len().is_multiple_of(SECTOR));
        Self {
            image,
            ops: Vec::new(),
        }
    }

    /// Requests in the order they were made.
    pub(crate) fn ops(&self) -> &[Op] {
        &self.ops
    }

    /// The disk as it is after every logged request.
    pub(crate) fn image(&self) -> &[u8] {
        &self.image
    }
}

impl BlockDevice for RecordingDevice {
    fn block_size_bytes(&self) -> u32 {
        SECTOR as u32
    }

    fn block_count(&self) -> u64 {
        (self.image.len() / SECTOR) as u64
    }

    fn read_blocks_impl(&mut self, range: BlockRange, buffer: &mut [u8]) -> Result<(), BlockError> {
        let start = range.byte_offset();
        buffer.copy_from_slice(&self.image[start..start + range.byte_len()]);
        Ok(())
    }

    fn write_blocks_impl(&mut self, range: BlockRange, buffer: &[u8]) -> Result<(), BlockError> {
        let start = range.byte_offset();
        self.image[start..start + range.byte_len()].copy_from_slice(buffer);
        let (sectors, _) = buffer.as_chunks::<SECTOR>();
        for (i, data) in sectors.iter().enumerate() {
            self.ops.push(Op::Write {
                sector: range.lba() + i as u64,
                data: data.to_vec(),
            });
        }
        Ok(())
    }

    fn flush(&mut self) -> Result<(), BlockError> {
        self.ops.push(Op::Flush);
        Ok(())
    }
}

fn put(image: &mut [u8], sector: u64, data: &[u8]) {
    let start = sector as usize * SECTOR;
    image[start..start + SECTOR].copy_from_slice(data);
}

/// Call `check(crash_point, image)` for every image a crash could leave if
/// `ops` were applied to `base`. `crash_point` is the number of requests the
/// driver had issued when the crash happened, from 0 to `ops.len()`.
///
/// Panics if more than `limit` states would be produced at one crash point,
/// which means the operation under test writes too much between flushes for
/// an exhaustive check. Returns the number of states checked.
pub(crate) fn for_each_crash_state(
    base: &[u8],
    ops: &[Op],
    limit: usize,
    mut check: impl FnMut(usize, &[u8]),
) -> usize {
    let mut durable = base.to_vec();
    // Sectors written since the last flush, in first-write order, with every
    // value written to each.
    let mut pending: Vec<(u64, Vec<&[u8]>)> = Vec::new();
    let mut total = 0;
    for crash_point in 0..=ops.len() {
        if crash_point > 0 {
            match &ops[crash_point - 1] {
                Op::Write { sector, data } => {
                    assert_eq!(data.len(), SECTOR);
                    match pending.iter_mut().find(|(s, _)| s == sector) {
                        Some((_, values)) => values.push(data),
                        None => pending.push((*sector, std::vec![data.as_slice()])),
                    }
                }
                Op::Flush => {
                    // Everything issued so far is durable, in issue order.
                    for op in ops[..crash_point - 1].iter().rev() {
                        if let Op::Write { sector, data } = op
                            && let Some(index) = pending.iter().position(|(s, _)| s == sector)
                        {
                            put(&mut durable, *sector, data);
                            pending.remove(index);
                        }
                    }
                    assert!(pending.is_empty());
                }
            }
        }
        let states = pending.iter().try_fold(1usize, |count, (_, values)| {
            count.checked_mul(values.len() + 1)
        });
        let states = match states {
            Some(states) if states <= limit => states,
            _ => panic!(
                "crash point {crash_point}: too many states; {} unflushed sectors",
                pending.len()
            ),
        };
        // Each pending sector holds its durable value (choice 0) or one of
        // the values written to it (choice 1..).
        let mut image = durable.clone();
        for state in 0..states {
            let mut rest = state;
            for (sector, values) in &pending {
                let choice = rest % (values.len() + 1);
                rest /= values.len() + 1;
                if choice == 0 {
                    let start = *sector as usize * SECTOR;
                    let original = &durable[start..start + SECTOR];
                    image[start..start + SECTOR].copy_from_slice(original);
                } else {
                    put(&mut image, *sector, values[choice - 1]);
                }
            }
            check(crash_point, &image);
        }
        total += states;
    }
    total
}

#[cfg(test)]
mod tests {
    use std::vec;

    use super::*;

    fn sector_of(image: &[u8], sector: usize) -> u8 {
        image[sector * SECTOR]
    }

    #[test]
    fn records_writes_per_sector_and_flushes() {
        let mut device = RecordingDevice::new(vec![0; 4 * SECTOR]);
        device.write_blocks(1, 2, &[5u8; 2 * SECTOR]).unwrap();
        device.flush().unwrap();
        assert_eq!(
            device.write_blocks(3, 2, &[0u8; 2 * SECTOR]),
            Err(BlockError::OutOfRange)
        );
        assert_eq!(device.ops().len(), 3);
        assert_eq!(
            device.ops()[0],
            Op::Write {
                sector: 1,
                data: vec![5; SECTOR]
            }
        );
        assert!(matches!(device.ops()[1], Op::Write { sector: 2, .. }));
        assert_eq!(device.ops()[2], Op::Flush);
        let mut back = [0u8; SECTOR];
        device.read_blocks(2, 1, &mut back).unwrap();
        assert_eq!(back, [5; SECTOR]);
        assert_eq!(sector_of(device.image(), 3), 0);
    }

    #[test]
    fn unflushed_writes_land_in_any_combination() {
        let base = vec![0u8; 3 * SECTOR];
        let mut device = RecordingDevice::new(base.clone());
        device.write_blocks(0, 1, &[1u8; SECTOR]).unwrap();
        device.flush().unwrap();
        device.write_blocks(1, 1, &[2u8; SECTOR]).unwrap();
        device.write_blocks(1, 1, &[3u8; SECTOR]).unwrap();
        device.write_blocks(2, 1, &[4u8; SECTOR]).unwrap();

        let mut seen = Vec::new();
        let total = for_each_crash_state(&base, device.ops(), 64, |point, image| {
            let state = (
                point,
                sector_of(image, 0),
                sector_of(image, 1),
                sector_of(image, 2),
            );
            if point >= 2 {
                assert_eq!(state.1, 1, "flushed write lost");
            }
            seen.push(state);
        });
        // Points 0..=5 give 1 + 2 + 1 + 2 + 3 + 6 states.
        assert_eq!(total, 15);
        assert_eq!(seen.len(), 15);
        // The later write to sector 2 can land without either earlier write
        // to sector 1, and the older value of sector 1 can win.
        assert!(seen.contains(&(5, 1, 0, 4)));
        assert!(seen.contains(&(5, 1, 2, 4)));
        assert!(seen.contains(&(5, 1, 3, 0)));
        // Before the flush, the first write may be missing.
        assert!(seen.contains(&(1, 0, 0, 0)));
    }

    #[test]
    fn multi_sector_writes_can_tear() {
        let base = vec![0u8; 2 * SECTOR];
        let mut device = RecordingDevice::new(base.clone());
        device.write_blocks(0, 2, &[9u8; 2 * SECTOR]).unwrap();
        let mut finals = Vec::new();
        for_each_crash_state(&base, device.ops(), 8, |point, image| {
            if point == 2 {
                finals.push((sector_of(image, 0), sector_of(image, 1)));
            }
        });
        finals.sort();
        assert_eq!(finals, [(0, 0), (0, 9), (9, 0), (9, 9)]);
    }

    #[test]
    #[should_panic(expected = "too many states")]
    fn refuses_to_enumerate_unbounded_state_spaces() {
        let base = vec![0u8; 8 * SECTOR];
        let mut device = RecordingDevice::new(base.clone());
        device.write_blocks(0, 8, &[1u8; 8 * SECTOR]).unwrap();
        for_each_crash_state(&base, device.ops(), 100, |_, _| {});
    }
}
