//! Checked, allocation-free block-device interface.
//!
//! This module deliberately defines no hardware driver or on-disk format. A
//! backend receives already-validated block ranges and exact-sized byte slices.
//! Device-specific DMA alignment and cache-coherency requirements belong in
//! the backend; callers may pass ordinary byte slices.

/// A validated half-open range of logical blocks and its byte length.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct BlockRange {
    lba: u64,
    block_count: u32,
    byte_offset: usize,
    byte_len: usize,
}

impl BlockRange {
    pub const fn lba(self) -> u64 {
        self.lba
    }

    pub const fn block_count(self) -> u32 {
        self.block_count
    }

    pub const fn byte_offset(self) -> usize {
        self.byte_offset
    }

    pub const fn byte_len(self) -> usize {
        self.byte_len
    }
}

/// Errors returned before or during a block transfer.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum BlockError {
    InvalidGeometry,
    ZeroBlockCount,
    ArithmeticOverflow,
    OutOfRange,
    BufferLengthMismatch,
    DeviceIo,
    /// The device or view does not accept writes.
    ReadOnly,
    /// The device cannot promise that completed writes are durable, so
    /// callers that depend on write ordering must not write to it.
    FlushUnsupported,
    /// The system was started in live mode, which writes to no disk
    /// (see [`crate::storage::live`]). Nothing was written.
    LiveMode,
}

/// Validate a transfer against device geometry before accessing a backend.
///
/// The buffer must contain exactly `block_count * block_size_bytes` bytes.
/// No alignment requirement is imposed on the slice itself; a hardware backend
/// that needs aligned DMA buffers must provide its own safe bounce-buffer path.
pub fn validate_transfer(
    block_size_bytes: u32,
    device_block_count: u64,
    lba: u64,
    block_count: u32,
    buffer_len: usize,
) -> Result<BlockRange, BlockError> {
    if block_size_bytes == 0 || device_block_count == 0 {
        return Err(BlockError::InvalidGeometry);
    }
    if block_count == 0 {
        return Err(BlockError::ZeroBlockCount);
    }

    let end_lba = lba
        .checked_add(u64::from(block_count))
        .ok_or(BlockError::ArithmeticOverflow)?;
    if end_lba > device_block_count {
        return Err(BlockError::OutOfRange);
    }

    let block_size =
        usize::try_from(block_size_bytes).map_err(|_| BlockError::ArithmeticOverflow)?;
    let byte_offset_u64 = lba
        .checked_mul(u64::from(block_size_bytes))
        .ok_or(BlockError::ArithmeticOverflow)?;
    let byte_offset =
        usize::try_from(byte_offset_u64).map_err(|_| BlockError::ArithmeticOverflow)?;
    let byte_len = block_size
        .checked_mul(usize::try_from(block_count).map_err(|_| BlockError::ArithmeticOverflow)?)
        .ok_or(BlockError::ArithmeticOverflow)?;
    byte_offset
        .checked_add(byte_len)
        .ok_or(BlockError::ArithmeticOverflow)?;
    if buffer_len != byte_len {
        return Err(BlockError::BufferLengthMismatch);
    }

    Ok(BlockRange {
        lba,
        block_count,
        byte_offset,
        byte_len,
    })
}

/// Minimal logical-block device contract.
///
/// Implementations must not access blocks outside the supplied validated
/// range, must transfer the complete slice or return an error, and must not
/// retain the caller's slice after returning. Calls require external
/// serialization unless a backend explicitly documents stronger guarantees.
pub trait BlockDevice {
    /// Logical block size in bytes (commonly 512 or 4096).
    fn block_size_bytes(&self) -> u32;

    /// Number of addressable logical blocks.
    fn block_count(&self) -> u64;

    /// Backend read implementation. The default public method validates first.
    fn read_blocks_impl(&mut self, range: BlockRange, buffer: &mut [u8]) -> Result<(), BlockError>;

    /// Backend write implementation. The default public method validates first.
    fn write_blocks_impl(&mut self, range: BlockRange, buffer: &[u8]) -> Result<(), BlockError>;

    /// Read an exact number of complete logical blocks.
    fn read_blocks(
        &mut self,
        lba: u64,
        block_count: u32,
        buffer: &mut [u8],
    ) -> Result<(), BlockError> {
        let range = validate_transfer(
            self.block_size_bytes(),
            self.block_count(),
            lba,
            block_count,
            buffer.len(),
        )?;
        self.read_blocks_impl(range, buffer)
    }

    /// Write an exact number of complete logical blocks.
    ///
    /// Refused with [`BlockError::LiveMode`], before the backend is called,
    /// when the system was started in live mode.
    fn write_blocks(
        &mut self,
        lba: u64,
        block_count: u32,
        buffer: &[u8],
    ) -> Result<(), BlockError> {
        if !crate::storage::live::disk_writes_allowed() {
            return Err(BlockError::LiveMode);
        }
        let range = validate_transfer(
            self.block_size_bytes(),
            self.block_count(),
            lba,
            block_count,
            buffer.len(),
        )?;
        self.write_blocks_impl(range, buffer)
    }

    /// Make every write that completed before this call durable.
    ///
    /// Returns `Ok` only once those writes would survive a power loss. A
    /// filesystem calls this between steps whose order matters (see
    /// `docs/architecture/storage-write-safety.md`). Devices that cannot
    /// promise this keep the default, which refuses with
    /// [`BlockError::FlushUnsupported`] so ordering is never silently lost.
    fn flush(&mut self) -> Result<(), BlockError> {
        Err(BlockError::FlushUnsupported)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const BLOCK_SIZE: usize = 512;
    const BLOCK_COUNT: usize = 4;

    struct MemoryDevice {
        bytes: [u8; BLOCK_SIZE * BLOCK_COUNT],
        fail_io: bool,
        flushes: u32,
    }

    impl MemoryDevice {
        const fn new() -> Self {
            Self {
                bytes: [0; BLOCK_SIZE * BLOCK_COUNT],
                fail_io: false,
                flushes: 0,
            }
        }
    }

    impl BlockDevice for MemoryDevice {
        fn block_size_bytes(&self) -> u32 {
            BLOCK_SIZE as u32
        }

        fn block_count(&self) -> u64 {
            BLOCK_COUNT as u64
        }

        fn read_blocks_impl(
            &mut self,
            range: BlockRange,
            buffer: &mut [u8],
        ) -> Result<(), BlockError> {
            if self.fail_io {
                return Err(BlockError::DeviceIo);
            }
            let start = range.byte_offset();
            let end = start + range.byte_len();
            buffer.copy_from_slice(&self.bytes[start..end]);
            Ok(())
        }

        fn write_blocks_impl(
            &mut self,
            range: BlockRange,
            buffer: &[u8],
        ) -> Result<(), BlockError> {
            if self.fail_io {
                return Err(BlockError::DeviceIo);
            }
            let start = range.byte_offset();
            let end = start + range.byte_len();
            self.bytes[start..end].copy_from_slice(buffer);
            Ok(())
        }

        fn flush(&mut self) -> Result<(), BlockError> {
            if self.fail_io {
                return Err(BlockError::DeviceIo);
            }
            self.flushes += 1;
            Ok(())
        }
    }

    /// A device that keeps the default `flush`.
    struct NoFlushDevice;

    impl BlockDevice for NoFlushDevice {
        fn block_size_bytes(&self) -> u32 {
            BLOCK_SIZE as u32
        }

        fn block_count(&self) -> u64 {
            1
        }

        fn read_blocks_impl(&mut self, _: BlockRange, _: &mut [u8]) -> Result<(), BlockError> {
            Ok(())
        }

        fn write_blocks_impl(&mut self, _: BlockRange, _: &[u8]) -> Result<(), BlockError> {
            Ok(())
        }
    }

    #[test]
    fn flush_is_refused_unless_the_device_supports_it() {
        assert_eq!(NoFlushDevice.flush(), Err(BlockError::FlushUnsupported));
        let mut device = MemoryDevice::new();
        assert_eq!(device.flush(), Ok(()));
        assert_eq!(device.flushes, 1);
        device.fail_io = true;
        assert_eq!(device.flush(), Err(BlockError::DeviceIo));
        assert_eq!(device.flushes, 1);
    }

    #[test]
    fn validates_last_block_and_exact_capacity() {
        let range = validate_transfer(512, 4, 3, 1, 512).unwrap();
        assert_eq!(range.lba(), 3);
        assert_eq!(range.block_count(), 1);
        assert_eq!(range.byte_offset(), 1536);
        assert_eq!(range.byte_len(), 512);
        assert_eq!(
            validate_transfer(512, 4, 0, 4, 2048).unwrap().byte_len(),
            2048
        );
    }

    #[test]
    fn rejects_invalid_geometry_and_zero_length_transfers() {
        assert_eq!(
            validate_transfer(0, 4, 0, 1, 0),
            Err(BlockError::InvalidGeometry)
        );
        assert_eq!(
            validate_transfer(512, 0, 0, 1, 512),
            Err(BlockError::InvalidGeometry)
        );
        assert_eq!(
            validate_transfer(512, 4, 0, 0, 0),
            Err(BlockError::ZeroBlockCount)
        );
    }

    #[test]
    fn rejects_out_of_range_and_overflowing_lbas() {
        assert_eq!(
            validate_transfer(512, 4, 4, 1, 512),
            Err(BlockError::OutOfRange)
        );
        assert_eq!(
            validate_transfer(512, u64::MAX, u64::MAX, 1, 512),
            Err(BlockError::ArithmeticOverflow)
        );
    }

    #[test]
    fn rejects_byte_range_end_overflow() {
        let block_size = u32::MAX;
        let lba = u64::MAX / u64::from(block_size);
        assert_eq!(
            validate_transfer(block_size, u64::MAX, lba, 1, block_size as usize),
            Err(BlockError::ArithmeticOverflow)
        );
    }

    #[test]
    fn rejects_short_and_oversized_buffers() {
        assert_eq!(
            validate_transfer(512, 4, 0, 1, 511),
            Err(BlockError::BufferLengthMismatch)
        );
        assert_eq!(
            validate_transfer(512, 4, 0, 1, 513),
            Err(BlockError::BufferLengthMismatch)
        );
    }

    #[test]
    fn supports_unaligned_slices_without_weakening_length_checks() {
        let mut device = MemoryDevice::new();
        let mut backing = [0u8; BLOCK_SIZE + 1];
        backing[1..].fill(0xA5);
        device.write_blocks(1, 1, &backing[1..]).unwrap();

        let mut output = [0u8; BLOCK_SIZE + 1];
        device.read_blocks(1, 1, &mut output[1..]).unwrap();
        assert_eq!(&output[1..], &backing[1..]);
    }

    #[test]
    fn live_mode_refuses_every_write_and_keeps_reads() {
        let mut device = MemoryDevice::new();
        device.write_blocks(0, 1, &[0x11u8; BLOCK_SIZE]).unwrap();
        let before = device.bytes;
        {
            let _live = crate::storage::live::test_support::LiveModeForTest::on();
            assert_eq!(
                device.write_blocks(0, 1, &[0x22u8; BLOCK_SIZE]),
                Err(BlockError::LiveMode)
            );
            assert_eq!(
                device.write_blocks(1, 3, &[0x22u8; BLOCK_SIZE * 3]),
                Err(BlockError::LiveMode)
            );
            // Refused before validation too: nothing about the request matters.
            assert_eq!(
                device.write_blocks(99, 1, &[0u8; 3]),
                Err(BlockError::LiveMode)
            );
            let mut output = [0u8; BLOCK_SIZE];
            device.read_blocks(0, 1, &mut output).unwrap();
            assert_eq!(output, [0x11u8; BLOCK_SIZE]);
        }
        assert_eq!(device.bytes, before);
        device.write_blocks(0, 1, &[0x33u8; BLOCK_SIZE]).unwrap();
    }

    #[test]
    fn round_trips_multiple_blocks() {
        let mut device = MemoryDevice::new();
        let input = [0x3Cu8; BLOCK_SIZE * 2];
        let mut output = [0u8; BLOCK_SIZE * 2];
        device.write_blocks(1, 2, &input).unwrap();
        device.read_blocks(1, 2, &mut output).unwrap();
        assert_eq!(output, input);
    }

    #[test]
    fn propagates_backend_io_errors() {
        let mut device = MemoryDevice::new();
        device.fail_io = true;
        let mut buffer = [0u8; BLOCK_SIZE];
        assert_eq!(
            device.read_blocks(0, 1, &mut buffer),
            Err(BlockError::DeviceIo)
        );
        assert_eq!(
            device.write_blocks(0, 1, &buffer),
            Err(BlockError::DeviceIo)
        );
    }
}
