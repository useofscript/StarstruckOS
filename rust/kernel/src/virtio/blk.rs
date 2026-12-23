//! Minimal virtio-blk driver: bring-up and single-sector reads and writes.
//!
//! This is the first code in the kernel that lets a device perform DMA. It is
//! deliberately narrow:
//!
//! - one request queue of [`QUEUE_SIZE`] entries, polled (no interrupts);
//! - one 512-byte sector per request, read or write, plus flush requests
//!   when the device offers VIRTIO_BLK_F_FLUSH;
//! - writes are refused when the device offers VIRTIO_BLK_F_RO, and the
//!   kernel only writes through [`VirtioBlk::scratch_write_check`], which
//!   refuses any disk whose sector 0 lacks the writable scratch signature;
//! - in live mode (`crate::storage::live`) no write or flush request is ever
//!   put on the queue, whatever the device or the caller says;
//! - every wait is bounded, and every value the device returns is checked;
//! - [`VirtioBlk::shutdown`] resets the device, which stops all DMA, and the
//!   caller must call it before releasing the queue or request memory.
//!
//! Register access goes through [`BlkTransport`] so the whole flow runs on the
//! host against a simulated device in tests.

use core::ptr;
use core::sync::atomic::{Ordering, fence};

use super::queue::{Buffer, QueueError, SplitQueue};
use super::transport::{
    CommonConfig, TransportError, mark_failed, negotiate, offset, read_consistent, reset_device,
    status,
};
use crate::storage::block::{BlockDevice, BlockError, BlockRange};

/// Entries in the request queue. Small, fixed and a power of two.
pub const QUEUE_SIZE: usize = 8;
pub const SECTOR_SIZE: usize = 512;

/// The device is read-only. Accepted, and then every write is refused.
pub const VIRTIO_BLK_F_RO: u64 = 1 << 5;
/// The device accepts flush requests. Accepted when offered; without it the
/// driver refuses to flush, and the scratch write check refuses to write.
pub const VIRTIO_BLK_F_FLUSH: u64 = 1 << 9;

const VIRTIO_BLK_T_IN: u32 = 0;
const VIRTIO_BLK_T_OUT: u32 = 1;
const VIRTIO_BLK_T_FLUSH: u32 = 4;
const VIRTIO_BLK_S_OK: u8 = 0;

/// Sector 0 of a disposable disk this kernel is allowed to write to must
/// start with these bytes. `make test-uefi` creates such an image fresh on
/// every run; no other disk carries it.
pub const WRITABLE_SCRATCH_SIGNATURE: &[u8] = b"STARSTRUCK VIRTIO-BLK WRITABLE SCRATCH DISK";
/// First bytes of the pattern [`write_test_pattern`] produces.
pub const WRITE_TEST_MARKER: &[u8; 32] = b"STARSTRUCK VIRTIO-BLK WRITE TEST";

/// The deterministic sector contents used by the scratch write check: the
/// marker, the sector number (little endian), then a byte pattern.
pub fn write_test_pattern(sector: u64) -> [u8; SECTOR_SIZE] {
    let mut data = [0u8; SECTOR_SIZE];
    for (i, byte) in data.iter_mut().enumerate() {
        *byte = (i as u8) ^ 0xA5;
    }
    data[..32].copy_from_slice(WRITE_TEST_MARKER);
    data[32..40].copy_from_slice(&sector.to_le_bytes());
    data
}

/// Layout of the request page: header, data sector, status byte.
const HEADER_OFFSET: usize = 0;
const HEADER_LEN: usize = 16;
const DATA_OFFSET: usize = 512;
const STATUS_OFFSET: usize = DATA_OFFSET + SECTOR_SIZE;
/// Minimum size of the request region.
pub const REQUEST_REGION_LEN: usize = STATUS_OFFSET + 1;

/// Device access beyond the common configuration window.
pub trait BlkTransport: CommonConfig {
    /// Read a dword from the device-specific configuration window.
    fn device_read32(&mut self, offset: u16) -> Option<u32>;
    /// Write `queue` to the notification address for `notify_off`.
    /// Returns false if that address is outside the notify window.
    fn notify(&mut self, notify_off: u16, queue: u16) -> bool;
}

/// A region of DMA-capable memory: identity of its CPU view and bus address.
#[derive(Clone, Copy, Debug)]
pub struct DmaRegion {
    pub virt: *mut u8,
    pub phys: u64,
    pub len: usize,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum BlkError {
    Transport(TransportError),
    Queue(QueueError),
    /// A DMA region was null, too small or misaligned.
    BadRegion,
    /// The device reports no queues, or queue 0 has size 0.
    QueueUnavailable,
    /// Queue 0 is smaller than [`QUEUE_SIZE`].
    QueueTooSmall,
    /// The notification address computed for queue 0 is out of range.
    NotifyOutOfRange,
    /// Device configuration could not be read.
    DeviceConfigRead,
    /// The device reports zero capacity.
    EmptyDisk,
    /// The requested sector is past the end of the disk.
    SectorOutOfRange,
    /// The device did not complete the request within the poll limit.
    Timeout,
    /// A completion arrived for a request this driver did not submit.
    UnexpectedCompletion,
    /// The device reported writing a different number of bytes than asked.
    ShortTransfer,
    /// The device returned a non-OK status byte.
    DeviceStatus(u8),
    /// A write was asked of a device that negotiated VIRTIO_BLK_F_RO.
    ReadOnly,
    /// A flush was asked of a device that did not offer VIRTIO_BLK_F_FLUSH.
    FlushUnsupported,
    /// A write or flush was asked while the system runs in live mode, which
    /// writes to no disk (`crate::storage::live`). Nothing was submitted.
    LiveMode,
}

/// Why [`VirtioBlk::scratch_write_check`] did not complete.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum ScratchError {
    Blk(BlkError),
    /// Sector 0 does not carry [`WRITABLE_SCRATCH_SIGNATURE`]; nothing was
    /// written.
    NotScratch,
    /// Sector 0 holds the signature and is never overwritten.
    ProtectedSector,
    /// The sector read back differs from what was written.
    VerifyMismatch,
}

impl From<BlkError> for ScratchError {
    fn from(error: BlkError) -> Self {
        Self::Blk(error)
    }
}

impl From<TransportError> for BlkError {
    fn from(error: TransportError) -> Self {
        Self::Transport(error)
    }
}

impl From<QueueError> for BlkError {
    fn from(error: QueueError) -> Self {
        Self::Queue(error)
    }
}

/// A virtio-blk device after DRIVER_OK, with one polled request queue.
pub struct VirtioBlk<'t, T: BlkTransport> {
    transport: &'t mut T,
    queue: *mut SplitQueue<QUEUE_SIZE>,
    notify_off: u16,
    capacity_sectors: u64,
    read_only: bool,
    flush_supported: bool,
    max_polls: u32,
}

/// One request: a sector transfer in either direction, or a flush.
enum Transfer<'a> {
    Read(&'a mut [u8; SECTOR_SIZE]),
    Write(&'a [u8; SECTOR_SIZE]),
    Flush,
}

fn write64(regs: &mut impl CommonConfig, at: u16, value: u64) {
    regs.write32(at, value as u32);
    regs.write32(at + 4, (value >> 32) as u32);
}

impl<'t, T: BlkTransport> VirtioBlk<'t, T> {
    /// Initialize the device and its request queue.
    ///
    /// On failure the device is reset (if negotiation got that far) so it is
    /// left inactive, and `queue_mem` may be released.
    ///
    /// # Safety
    ///
    /// `queue_mem` must describe at least `size_of::<SplitQueue<8>>()` bytes
    /// of writable memory, aligned to 16 bytes, that the device can reach at
    /// `queue_mem.phys`, and that nothing else uses until [`Self::shutdown`]
    /// returns. Ownership of that memory is shared with the device until then.
    pub unsafe fn init(
        transport: &'t mut T,
        queue_mem: DmaRegion,
        max_polls: u32,
    ) -> Result<Self, BlkError> {
        if queue_mem.virt.is_null()
            || queue_mem.len < core::mem::size_of::<SplitQueue<QUEUE_SIZE>>()
            || !(queue_mem.virt as usize).is_multiple_of(16)
            || !queue_mem.phys.is_multiple_of(16)
        {
            return Err(BlkError::BadRegion);
        }
        let accepted = negotiate(
            transport,
            VIRTIO_BLK_F_RO | VIRTIO_BLK_F_FLUSH,
            0,
            max_polls,
        )?;
        match Self::setup_queue(transport, queue_mem, max_polls) {
            Ok((notify_off, capacity_sectors)) => Ok(Self {
                transport,
                queue: queue_mem.virt as *mut SplitQueue<QUEUE_SIZE>,
                notify_off,
                capacity_sectors,
                read_only: accepted & VIRTIO_BLK_F_RO != 0,
                flush_supported: accepted & VIRTIO_BLK_F_FLUSH != 0,
                max_polls,
            }),
            Err(error) => {
                mark_failed(transport);
                let _ = reset_device(transport, max_polls);
                Err(error)
            }
        }
    }

    /// Program queue 0, set DRIVER_OK and read the capacity.
    /// Returns the queue's notify offset and the capacity in sectors.
    fn setup_queue(
        transport: &mut T,
        queue_mem: DmaRegion,
        max_polls: u32,
    ) -> Result<(u16, u64), BlkError> {
        if transport.read16(offset::NUM_QUEUES) == 0 {
            return Err(BlkError::QueueUnavailable);
        }
        transport.write16(offset::QUEUE_SELECT, 0);
        let device_size = transport.read16(offset::QUEUE_SIZE);
        if device_size == 0 {
            return Err(BlkError::QueueUnavailable);
        }
        if usize::from(device_size) < QUEUE_SIZE {
            return Err(BlkError::QueueTooSmall);
        }
        transport.write16(offset::QUEUE_SIZE, QUEUE_SIZE as u16);

        let queue = queue_mem.virt as *mut SplitQueue<QUEUE_SIZE>;
        // SAFETY: the caller guarantees the region is large enough, aligned
        // and exclusively ours; the device is not yet using it.
        unsafe { ptr::write(queue, SplitQueue::new()) };
        // SAFETY: just initialized above.
        let (desc, avail, used) = unsafe { (*queue).ring_offsets() };
        write64(transport, offset::QUEUE_DESC, queue_mem.phys + desc as u64);
        write64(
            transport,
            offset::QUEUE_DRIVER,
            queue_mem.phys + avail as u64,
        );
        write64(
            transport,
            offset::QUEUE_DEVICE,
            queue_mem.phys + used as u64,
        );
        let notify_off = transport.read16(offset::QUEUE_NOTIFY_OFF);
        transport.write16(offset::QUEUE_ENABLE, 1);

        let device_status = transport.read8(offset::DEVICE_STATUS);
        transport.write8(offset::DEVICE_STATUS, device_status | status::DRIVER_OK);

        let capacity = read_consistent(transport, max_polls, |t| {
            Some((t.device_read32(0)?, t.device_read32(4)?))
        })?
        .ok_or(BlkError::DeviceConfigRead)?;
        let capacity_sectors = u64::from(capacity.0) | (u64::from(capacity.1) << 32);
        if capacity_sectors == 0 {
            return Err(BlkError::EmptyDisk);
        }
        Ok((notify_off, capacity_sectors))
    }

    pub fn capacity_sectors(&self) -> u64 {
        self.capacity_sectors
    }

    /// True if writes are refused: the device negotiated VIRTIO_BLK_F_RO,
    /// or the system runs in live mode.
    pub fn is_read_only(&self) -> bool {
        self.read_only || !crate::storage::live::disk_writes_allowed()
    }

    /// True if the device negotiated VIRTIO_BLK_F_FLUSH.
    pub fn supports_flush(&self) -> bool {
        self.flush_supported
    }

    /// Read one sector into `out`, using `request_mem` for the DMA buffers.
    ///
    /// Waits for the completion with a bounded poll. On a timeout the request
    /// may still be in flight, so the caller must call [`Self::shutdown`]
    /// before reusing or releasing `request_mem`. `out` is only written on
    /// success.
    ///
    /// # Safety
    ///
    /// `request_mem` must describe at least [`REQUEST_REGION_LEN`] bytes of
    /// writable memory the device can reach at `request_mem.phys`, not used by
    /// anything else until this call returns successfully or `shutdown` runs.
    pub unsafe fn read_sector(
        &mut self,
        request_mem: DmaRegion,
        sector: u64,
        out: &mut [u8; SECTOR_SIZE],
    ) -> Result<(), BlkError> {
        // SAFETY: forwarded from the caller.
        unsafe { self.transfer(request_mem, sector, Transfer::Read(out)) }
    }

    /// Write `data` to one sector, using `request_mem` for the DMA buffers.
    ///
    /// Refused with [`BlkError::LiveMode`] in live mode and with
    /// [`BlkError::ReadOnly`] if the device is read-only, before any request.
    /// The same timeout rule as [`Self::read_sector`] applies.
    ///
    /// # Safety
    ///
    /// As for [`Self::read_sector`].
    pub unsafe fn write_sector(
        &mut self,
        request_mem: DmaRegion,
        sector: u64,
        data: &[u8; SECTOR_SIZE],
    ) -> Result<(), BlkError> {
        if !crate::storage::live::disk_writes_allowed() {
            return Err(BlkError::LiveMode);
        }
        if self.read_only {
            return Err(BlkError::ReadOnly);
        }
        // SAFETY: forwarded from the caller.
        unsafe { self.transfer(request_mem, sector, Transfer::Write(data)) }
    }

    /// Ask the device to make every completed write durable, and wait
    /// (bounded) until it reports that it has.
    ///
    /// Refused, before any request, with [`BlkError::LiveMode`] in live mode
    /// (there is nothing to make durable) and with
    /// [`BlkError::FlushUnsupported`] if the device did not offer
    /// VIRTIO_BLK_F_FLUSH. The same timeout rule as [`Self::read_sector`]
    /// applies.
    ///
    /// # Safety
    ///
    /// As for [`Self::read_sector`].
    pub unsafe fn flush(&mut self, request_mem: DmaRegion) -> Result<(), BlkError> {
        if !crate::storage::live::disk_writes_allowed() {
            return Err(BlkError::LiveMode);
        }
        if !self.flush_supported {
            return Err(BlkError::FlushUnsupported);
        }
        // SAFETY: forwarded from the caller.
        unsafe { self.transfer(request_mem, 0, Transfer::Flush) }
    }

    /// Write [`write_test_pattern`] to `sector` of a disposable scratch disk,
    /// flush it, and read it back.
    ///
    /// Nothing is written unless sector 0 starts with
    /// [`WRITABLE_SCRATCH_SIGNATURE`] and the device can flush, and sector 0
    /// itself is never written.
    ///
    /// # Safety
    ///
    /// As for [`Self::read_sector`].
    pub unsafe fn scratch_write_check(
        &mut self,
        request_mem: DmaRegion,
        sector: u64,
    ) -> Result<(), ScratchError> {
        if sector == 0 {
            return Err(ScratchError::ProtectedSector);
        }
        if sector >= self.capacity_sectors {
            return Err(BlkError::SectorOutOfRange.into());
        }
        // SAFETY: forwarded from the caller.
        unsafe { self.require_writable_scratch(request_mem) }?;
        let pattern = write_test_pattern(sector);
        // SAFETY: forwarded from the caller.
        unsafe { self.write_sector(request_mem, sector, &pattern) }?;
        // SAFETY: forwarded from the caller.
        unsafe { self.flush(request_mem) }?;
        let mut back = [0u8; SECTOR_SIZE];
        // SAFETY: forwarded from the caller.
        unsafe { self.read_sector(request_mem, sector, &mut back) }?;
        if back != pattern {
            return Err(ScratchError::VerifyMismatch);
        }
        Ok(())
    }

    /// Succeed only if this is a disposable scratch disk that may be written:
    /// sector 0 starts with [`WRITABLE_SCRATCH_SIGNATURE`], the device is not
    /// read-only, and it can flush. Reads sector 0 and writes nothing.
    ///
    /// # Safety
    ///
    /// As for [`Self::read_sector`].
    pub unsafe fn require_writable_scratch(
        &mut self,
        request_mem: DmaRegion,
    ) -> Result<(), ScratchError> {
        let mut first = [0u8; SECTOR_SIZE];
        // SAFETY: forwarded from the caller.
        unsafe { self.read_sector(request_mem, 0, &mut first) }?;
        if !first.starts_with(WRITABLE_SCRATCH_SIGNATURE) {
            return Err(ScratchError::NotScratch);
        }
        if !crate::storage::live::disk_writes_allowed() {
            return Err(BlkError::LiveMode.into());
        }
        if self.read_only {
            return Err(BlkError::ReadOnly.into());
        }
        if !self.flush_supported {
            return Err(BlkError::FlushUnsupported.into());
        }
        Ok(())
    }

    /// Submit one sector request and wait (bounded) for its completion.
    ///
    /// # Safety
    ///
    /// As for [`Self::read_sector`].
    unsafe fn transfer(
        &mut self,
        request_mem: DmaRegion,
        sector: u64,
        direction: Transfer<'_>,
    ) -> Result<(), BlkError> {
        if request_mem.virt.is_null()
            || request_mem.len < REQUEST_REGION_LEN
            || request_mem
                .phys
                .checked_add(REQUEST_REGION_LEN as u64)
                .is_none()
        {
            return Err(BlkError::BadRegion);
        }
        if sector >= self.capacity_sectors {
            return Err(BlkError::SectorOutOfRange);
        }
        // The last gate before the device: in live mode nothing but a read
        // is ever placed on the queue, even if a caller skipped the checks
        // in `write_sector` and `flush`.
        if !matches!(direction, Transfer::Read(_)) && !crate::storage::live::disk_writes_allowed() {
            return Err(BlkError::LiveMode);
        }
        let (kind, data_writable, expected_written) = match direction {
            Transfer::Read(_) => (VIRTIO_BLK_T_IN, true, SECTOR_SIZE + 1),
            // For a write or a flush the device only fills in the status byte.
            Transfer::Write(_) => (VIRTIO_BLK_T_OUT, false, 1),
            Transfer::Flush => (VIRTIO_BLK_T_FLUSH, false, 1),
        };
        let base = request_mem.virt;
        // SAFETY: the caller guarantees `base` covers REQUEST_REGION_LEN
        // writable bytes; all offsets below stay inside that range.
        unsafe {
            let header = base.add(HEADER_OFFSET);
            ptr::write_volatile(header as *mut [u8; 4], kind.to_le_bytes());
            ptr::write_volatile(header.add(4) as *mut [u8; 4], [0; 4]);
            ptr::write_volatile(header.add(8) as *mut [u8; 8], sector.to_le_bytes());
            if let Transfer::Write(data) = &direction {
                ptr::write_volatile(base.add(DATA_OFFSET) as *mut [u8; SECTOR_SIZE], **data);
            }
            ptr::write_volatile(base.add(STATUS_OFFSET), 0xFF);
        }
        let phys = request_mem.phys;
        let header_buf = Buffer {
            addr: phys + HEADER_OFFSET as u64,
            len: HEADER_LEN as u32,
            device_writable: false,
        };
        let data_buf = Buffer {
            addr: phys + DATA_OFFSET as u64,
            len: SECTOR_SIZE as u32,
            device_writable: data_writable,
        };
        let status_buf = Buffer {
            addr: phys + STATUS_OFFSET as u64,
            len: 1,
            device_writable: true,
        };
        let transfer_chain = [header_buf, data_buf, status_buf];
        // A flush carries no data buffer.
        let flush_chain = [header_buf, status_buf];
        let chain: &[Buffer] = if matches!(direction, Transfer::Flush) {
            &flush_chain
        } else {
            &transfer_chain
        };
        // SAFETY: `queue` was initialized in `init` and is only accessed
        // through `&mut self`.
        let queue = unsafe { &mut *self.queue };
        let head = queue.submit(chain)?;
        // The request bytes and ring must be visible before the notification.
        fence(Ordering::SeqCst);
        if !self.transport.notify(self.notify_off, 0) {
            return Err(BlkError::NotifyOutOfRange);
        }

        let mut completion = None;
        for _ in 0..=self.max_polls {
            if let Some(done) = queue.pop_used()? {
                completion = Some(done);
                break;
            }
            core::hint::spin_loop();
        }
        let completion = completion.ok_or(BlkError::Timeout)?;
        if completion.head != head {
            return Err(BlkError::UnexpectedCompletion);
        }
        fence(Ordering::Acquire);
        // SAFETY: the device has finished with the chain; offsets as above.
        let device_status = unsafe { ptr::read_volatile(base.add(STATUS_OFFSET)) };
        if device_status != VIRTIO_BLK_S_OK {
            return Err(BlkError::DeviceStatus(device_status));
        }
        if completion.written as usize != expected_written {
            return Err(BlkError::ShortTransfer);
        }
        if let Transfer::Read(out) = direction {
            // SAFETY: as above.
            *out = unsafe { ptr::read_volatile(base.add(DATA_OFFSET) as *const [u8; SECTOR_SIZE]) };
        }
        Ok(())
    }

    /// Reset the device, stopping all DMA. After this returns `Ok`, the queue
    /// and request memory may be released.
    pub fn shutdown(self) -> Result<(), BlkError> {
        reset_device(self.transport, self.max_polls)?;
        Ok(())
    }
}

/// A [`VirtioBlk`] seen through the kernel's generic [`BlockDevice`]
/// contract: 512-byte logical blocks, transferred one sector at a time
/// through the request page (which doubles as the bounce buffer, so callers
/// may pass ordinary, unaligned slices).
///
/// If a request fails in a way that may leave it in flight (a timeout, an
/// unexpected or malformed completion), the adapter stops issuing requests
/// and every later call returns [`BlockError::DeviceIo`]; the owner must then
/// shut the driver down before reusing the request page. A failed multi-block
/// write may already have written its earlier blocks.
pub struct VirtioBlockDevice<'d, 't, T: BlkTransport> {
    driver: &'d mut VirtioBlk<'t, T>,
    request_mem: DmaRegion,
    last_error: Option<BlkError>,
    halted: bool,
}

impl<'d, 't, T: BlkTransport> VirtioBlockDevice<'d, 't, T> {
    /// # Safety
    ///
    /// `request_mem` must meet the requirements of
    /// [`VirtioBlk::read_sector`] for the whole lifetime of the adapter.
    pub unsafe fn new(
        driver: &'d mut VirtioBlk<'t, T>,
        request_mem: DmaRegion,
    ) -> Result<Self, BlkError> {
        if request_mem.virt.is_null()
            || request_mem.len < REQUEST_REGION_LEN
            || request_mem
                .phys
                .checked_add(REQUEST_REGION_LEN as u64)
                .is_none()
        {
            return Err(BlkError::BadRegion);
        }
        Ok(Self {
            driver,
            request_mem,
            last_error: None,
            halted: false,
        })
    }

    /// The driver error behind the most recent [`BlockError::DeviceIo`].
    pub fn last_error(&self) -> Option<BlkError> {
        self.last_error
    }

    /// True once a request may have been left in flight; all I/O is refused.
    pub fn is_halted(&self) -> bool {
        self.halted
    }

    fn fail(&mut self, error: BlkError) -> BlockError {
        self.last_error = Some(error);
        // Errors raised before anything was submitted leave the queue and
        // request page idle; anything else may leave the device using them.
        if !matches!(
            error,
            BlkError::ReadOnly
                | BlkError::FlushUnsupported
                | BlkError::LiveMode
                | BlkError::SectorOutOfRange
                | BlkError::BadRegion
        ) {
            self.halted = true;
        }
        if error == BlkError::LiveMode {
            return BlockError::LiveMode;
        }
        BlockError::DeviceIo
    }

    fn check_ready(&mut self) -> Result<(), BlockError> {
        if self.halted {
            return Err(BlockError::DeviceIo);
        }
        Ok(())
    }
}

impl<T: BlkTransport> BlockDevice for VirtioBlockDevice<'_, '_, T> {
    fn block_size_bytes(&self) -> u32 {
        SECTOR_SIZE as u32
    }

    fn block_count(&self) -> u64 {
        self.driver.capacity_sectors()
    }

    fn read_blocks_impl(&mut self, range: BlockRange, buffer: &mut [u8]) -> Result<(), BlockError> {
        self.check_ready()?;
        // `validate_transfer` guarantees a whole number of sectors.
        let (sectors, _) = buffer.as_chunks_mut::<SECTOR_SIZE>();
        for (i, sector) in sectors.iter_mut().enumerate() {
            let lba = range
                .lba()
                .checked_add(i as u64)
                .ok_or(BlockError::ArithmeticOverflow)?;
            // SAFETY: `new`'s contract covers `request_mem` for our lifetime.
            unsafe { self.driver.read_sector(self.request_mem, lba, sector) }
                .map_err(|error| self.fail(error))?;
        }
        Ok(())
    }

    fn write_blocks_impl(&mut self, range: BlockRange, buffer: &[u8]) -> Result<(), BlockError> {
        self.check_ready()?;
        let (sectors, _) = buffer.as_chunks::<SECTOR_SIZE>();
        for (i, sector) in sectors.iter().enumerate() {
            let lba = range
                .lba()
                .checked_add(i as u64)
                .ok_or(BlockError::ArithmeticOverflow)?;
            // SAFETY: as above.
            unsafe { self.driver.write_sector(self.request_mem, lba, sector) }
                .map_err(|error| self.fail(error))?;
        }
        Ok(())
    }

    fn flush(&mut self) -> Result<(), BlockError> {
        self.check_ready()?;
        // SAFETY: as above.
        unsafe { self.driver.flush(self.request_mem) }.map_err(|error| match error {
            BlkError::FlushUnsupported => {
                self.last_error = Some(error);
                BlockError::FlushUnsupported
            }
            other => self.fail(other),
        })
    }
}

/// [`BlkTransport`] over mapped device-register windows.
///
/// Every access is bounds- and alignment-checked against the window it
/// targets. The offsets this driver uses are constants inside the validated
/// minimum sizes, so an out-of-range access indicates a driver bug; it is
/// dropped (writes) or reads as all-ones, the PCI "no device" value, rather
/// than touching memory outside the window.
pub struct MmioBlkTransport {
    common: *mut u8,
    common_len: usize,
    notify: *mut u8,
    notify_len: usize,
    notify_multiplier: u32,
    device: *mut u8,
    device_len: usize,
}

impl MmioBlkTransport {
    /// # Safety
    ///
    /// Each pointer must address a mapping of the corresponding device
    /// register window, at least as long as its length, mapped uncached and
    /// valid for volatile reads and writes for the lifetime of this value.
    pub unsafe fn new(
        common: *mut u8,
        common_len: usize,
        notify: *mut u8,
        notify_len: usize,
        notify_multiplier: u32,
        device: *mut u8,
        device_len: usize,
    ) -> Option<Self> {
        if common.is_null()
            || notify.is_null()
            || device.is_null()
            || common_len < super::transport::COMMON_CONFIG_MIN_LEN as usize
            || notify_len < 2
            || device_len < 8
        {
            return None;
        }
        Some(Self {
            common,
            common_len,
            notify,
            notify_len,
            notify_multiplier,
            device,
            device_len,
        })
    }

    fn checked(base: *mut u8, len: usize, offset: usize, width: usize) -> Option<*mut u8> {
        if !offset.is_multiple_of(width) || offset.checked_add(width)? > len {
            return None;
        }
        // SAFETY: offset + width <= len, and `new` requires `len` bytes.
        Some(unsafe { base.add(offset) })
    }

    fn common_at(&self, offset: u16, width: usize) -> Option<*mut u8> {
        Self::checked(self.common, self.common_len, usize::from(offset), width)
    }
}

impl CommonConfig for MmioBlkTransport {
    fn read8(&mut self, offset: u16) -> u8 {
        match self.common_at(offset, 1) {
            // SAFETY: in-bounds, mapped device register (see `new`).
            Some(p) => unsafe { ptr::read_volatile(p) },
            None => u8::MAX,
        }
    }
    fn write8(&mut self, offset: u16, value: u8) {
        if let Some(p) = self.common_at(offset, 1) {
            // SAFETY: as above.
            unsafe { ptr::write_volatile(p, value) }
        }
    }
    fn read16(&mut self, offset: u16) -> u16 {
        match self.common_at(offset, 2) {
            // SAFETY: as above; `checked` enforced 2-byte alignment.
            Some(p) => unsafe { ptr::read_volatile(p as *const u16) },
            None => u16::MAX,
        }
    }
    fn write16(&mut self, offset: u16, value: u16) {
        if let Some(p) = self.common_at(offset, 2) {
            // SAFETY: as above.
            unsafe { ptr::write_volatile(p as *mut u16, value) }
        }
    }
    fn read32(&mut self, offset: u16) -> u32 {
        match self.common_at(offset, 4) {
            // SAFETY: as above; 4-byte alignment enforced.
            Some(p) => unsafe { ptr::read_volatile(p as *const u32) },
            None => u32::MAX,
        }
    }
    fn write32(&mut self, offset: u16, value: u32) {
        if let Some(p) = self.common_at(offset, 4) {
            // SAFETY: as above.
            unsafe { ptr::write_volatile(p as *mut u32, value) }
        }
    }
}

impl BlkTransport for MmioBlkTransport {
    fn device_read32(&mut self, offset: u16) -> Option<u32> {
        let p = Self::checked(self.device, self.device_len, usize::from(offset), 4)?;
        // SAFETY: in-bounds, aligned, mapped device register.
        Some(unsafe { ptr::read_volatile(p as *const u32) })
    }

    fn notify(&mut self, notify_off: u16, queue: u16) -> bool {
        let Some(offset) = usize::from(notify_off).checked_mul(self.notify_multiplier as usize)
        else {
            return false;
        };
        match Self::checked(self.notify, self.notify_len, offset, 2) {
            Some(p) => {
                // SAFETY: in-bounds, aligned, mapped notify register.
                unsafe { ptr::write_volatile(p as *mut u16, queue) };
                true
            }
            None => false,
        }
    }
}

#[cfg(test)]
mod tests {
    extern crate std;

    use std::boxed::Box;
    use std::vec;
    use std::vec::Vec;

    use super::*;
    use crate::virtio::queue::Descriptor;
    use crate::virtio::transport::VIRTIO_F_VERSION_1;

    /// A simulated virtio-blk device. "Physical" addresses are host pointers.
    struct FakeBlk {
        status: u8,
        features: u64,
        feature_select: u32,
        driver_select: u32,
        driver_features: u64,
        num_queues: u16,
        max_queue_size: u16,
        queue_size: u16,
        queue_enable: u16,
        desc: u64,
        driver: u64,
        device: u64,
        last_avail: u16,
        disk: Vec<u8>,
        /// Ignore notifications, to test the timeout path.
        stalled: bool,
        /// Status byte to report.
        reply_status: u8,
        /// Override for the used length.
        reply_len: Option<u32>,
        notify_window: u16,
        /// Write requests seen.
        writes: u32,
        /// Acknowledge writes without storing them, to test verification.
        drop_writes: bool,
        /// Flush requests seen.
        flushes: u32,
        /// Request types in the order the device saw them.
        log: Vec<u32>,
    }

    impl FakeBlk {
        /// A writable disk whose sector 0 carries the scratch signature.
        fn writable_scratch(sectors: usize) -> Self {
            let mut device = Self::new(sectors);
            device.features = VIRTIO_F_VERSION_1 | VIRTIO_BLK_F_FLUSH;
            device.disk[..WRITABLE_SCRATCH_SIGNATURE.len()]
                .copy_from_slice(WRITABLE_SCRATCH_SIGNATURE);
            device
        }

        fn new(sectors: usize) -> Self {
            let mut disk = vec![0u8; sectors * SECTOR_SIZE];
            for (i, byte) in disk.iter_mut().enumerate() {
                *byte = (i / SECTOR_SIZE) as u8 ^ (i as u8);
            }
            if sectors > 0 {
                disk[..10].copy_from_slice(b"STARSTRUCK");
            }
            Self {
                status: 0,
                features: VIRTIO_F_VERSION_1 | VIRTIO_BLK_F_RO,
                feature_select: 0,
                driver_select: 0,
                driver_features: 0,
                num_queues: 1,
                max_queue_size: 128,
                queue_size: 0,
                queue_enable: 0,
                desc: 0,
                driver: 0,
                device: 0,
                last_avail: 0,
                disk,
                stalled: false,
                reply_status: 0,
                reply_len: None,
                notify_window: 4,
                writes: 0,
                drop_writes: false,
                flushes: 0,
                log: Vec::new(),
            }
        }

        fn set64(field: &mut u64, at: u16, base: u16, value: u32) {
            if at == base {
                *field = (*field & !0xFFFF_FFFF) | u64::from(value);
            } else {
                *field = (*field & 0xFFFF_FFFF) | (u64::from(value) << 32);
            }
        }

        /// Process every newly available chain, as a device would.
        fn process(&mut self) {
            assert_eq!(self.queue_enable, 1, "notified before queue enable");
            assert_ne!(
                self.status & status::DRIVER_OK,
                0,
                "notified before DRIVER_OK"
            );
            let size = usize::from(self.queue_size);
            // SAFETY (test): addresses are host pointers the driver gave us.
            unsafe {
                let avail = self.driver as *const u16;
                let avail_idx = ptr::read_volatile(avail.add(1));
                while self.last_avail != avail_idx {
                    let head =
                        ptr::read_volatile(avail.add(2 + usize::from(self.last_avail) % size));
                    self.last_avail = self.last_avail.wrapping_add(1);
                    let d =
                        |i: u16| ptr::read((self.desc as *const Descriptor).add(usize::from(i)));
                    let h = d(head);
                    let header = core::slice::from_raw_parts(h.addr as *const u8, 16);
                    let kind = u32::from_le_bytes(header[..4].try_into().unwrap());
                    let sector = u64::from_le_bytes(header[8..16].try_into().unwrap()) as usize;
                    self.log.push(kind);
                    if kind == VIRTIO_BLK_T_FLUSH {
                        // Header and status only.
                        assert_ne!(
                            self.features & VIRTIO_BLK_F_FLUSH,
                            0,
                            "flush sent to a device that did not offer it"
                        );
                        assert_eq!(h.flags & 1, 1, "flush header must chain to status");
                        let stat = d(h.next);
                        assert_eq!(stat.len, 1);
                        assert_eq!(stat.flags & 1, 0, "flush chain must end at status");
                        self.flushes += 1;
                        ptr::write_volatile(stat.addr as *mut u8, self.reply_status);
                        let used = self.device as *mut u16;
                        let used_idx = ptr::read_volatile(used.add(1));
                        let elem = (self.device as *mut u8)
                            .add(4 + 8 * (usize::from(used_idx) % size))
                            as *mut [u32; 2];
                        let len = self.reply_len.unwrap_or(1);
                        ptr::write_volatile(elem, [u32::from(head), len]);
                        ptr::write_volatile(used.add(1), used_idx.wrapping_add(1));
                        continue;
                    }
                    let data = d(h.next);
                    let stat = d(data.next);
                    assert_eq!(data.len as usize, SECTOR_SIZE);
                    assert_eq!(stat.len, 1);
                    let range = sector * SECTOR_SIZE..(sector + 1) * SECTOR_SIZE;
                    let default_len = match kind {
                        VIRTIO_BLK_T_IN => {
                            assert_eq!(data.flags & 2, 2, "read data must be device-writable");
                            let src = &self.disk[range];
                            ptr::copy_nonoverlapping(
                                src.as_ptr(),
                                data.addr as *mut u8,
                                SECTOR_SIZE,
                            );
                            SECTOR_SIZE as u32 + 1
                        }
                        VIRTIO_BLK_T_OUT => {
                            assert_eq!(data.flags & 2, 0, "write data must be device-readable");
                            self.writes += 1;
                            if self.reply_status == 0 && !self.drop_writes {
                                let dst = &mut self.disk[range];
                                ptr::copy_nonoverlapping(
                                    data.addr as *const u8,
                                    dst.as_mut_ptr(),
                                    SECTOR_SIZE,
                                );
                            }
                            1
                        }
                        other => panic!("unexpected request type {other}"),
                    };
                    ptr::write_volatile(stat.addr as *mut u8, self.reply_status);

                    let used = self.device as *mut u16;
                    let used_idx = ptr::read_volatile(used.add(1));
                    let elem = (self.device as *mut u8).add(4 + 8 * (usize::from(used_idx) % size))
                        as *mut [u32; 2];
                    let len = self.reply_len.unwrap_or(default_len);
                    ptr::write_volatile(elem, [u32::from(head), len]);
                    ptr::write_volatile(used.add(1), used_idx.wrapping_add(1));
                }
            }
        }
    }

    impl CommonConfig for FakeBlk {
        fn read8(&mut self, at: u16) -> u8 {
            match at {
                offset::DEVICE_STATUS => self.status,
                offset::CONFIG_GENERATION => 0,
                _ => panic!("read8 {at:#x}"),
            }
        }
        fn write8(&mut self, at: u16, value: u8) {
            assert_eq!(at, offset::DEVICE_STATUS);
            if value == 0 {
                // Reset clears driver-side state but keeps the test settings.
                self.status = 0;
                self.driver_features = 0;
                self.queue_size = 0;
                self.queue_enable = 0;
                self.desc = 0;
                self.driver = 0;
                self.device = 0;
                self.last_avail = 0;
                return;
            }
            self.status = value;
        }
        fn read16(&mut self, at: u16) -> u16 {
            match at {
                offset::NUM_QUEUES => self.num_queues,
                offset::QUEUE_SIZE => self.max_queue_size,
                offset::QUEUE_NOTIFY_OFF => 1,
                _ => panic!("read16 {at:#x}"),
            }
        }
        fn write16(&mut self, at: u16, value: u16) {
            match at {
                offset::QUEUE_SELECT => assert_eq!(value, 0),
                offset::QUEUE_SIZE => {
                    assert!(value.is_power_of_two() && value <= self.max_queue_size);
                    self.queue_size = value;
                }
                offset::QUEUE_ENABLE => {
                    assert!(self.desc != 0 && self.driver != 0 && self.device != 0);
                    self.queue_enable = value;
                }
                _ => panic!("write16 {at:#x}"),
            }
        }
        fn read32(&mut self, at: u16) -> u32 {
            assert_eq!(at, offset::DEVICE_FEATURE);
            (self.features >> (32 * self.feature_select)) as u32
        }
        fn write32(&mut self, at: u16, value: u32) {
            match at {
                offset::DEVICE_FEATURE_SELECT => self.feature_select = value,
                offset::DRIVER_FEATURE_SELECT => self.driver_select = value,
                offset::DRIVER_FEATURE => {
                    let shift = 32 * self.driver_select;
                    self.driver_features |= u64::from(value) << shift;
                }
                0x20 | 0x24 => Self::set64(&mut self.desc, at, 0x20, value),
                0x28 | 0x2C => Self::set64(&mut self.driver, at, 0x28, value),
                0x30 | 0x34 => Self::set64(&mut self.device, at, 0x30, value),
                _ => panic!("write32 {at:#x}"),
            }
        }
    }

    impl BlkTransport for FakeBlk {
        fn device_read32(&mut self, at: u16) -> Option<u32> {
            let sectors = (self.disk.len() / SECTOR_SIZE) as u64;
            match at {
                0 => Some(sectors as u32),
                4 => Some((sectors >> 32) as u32),
                _ => None,
            }
        }
        fn notify(&mut self, notify_off: u16, queue: u16) -> bool {
            assert_eq!(queue, 0);
            if notify_off >= self.notify_window {
                return false;
            }
            if !self.stalled {
                self.process();
            }
            true
        }
    }

    #[repr(C, align(4096))]
    struct Page([u8; 4096]);

    fn page() -> Box<Page> {
        Box::new(Page([0; 4096]))
    }

    fn region(page: &mut Page) -> DmaRegion {
        DmaRegion {
            virt: page.0.as_mut_ptr(),
            phys: page.0.as_mut_ptr() as u64,
            len: 4096,
        }
    }

    #[test]
    fn queue_fits_in_one_page() {
        const {
            assert!(core::mem::size_of::<SplitQueue<QUEUE_SIZE>>() <= 4096);
            assert!(REQUEST_REGION_LEN <= 4096);
        }
    }

    #[test]
    fn reads_sectors_from_a_simulated_disk() {
        let mut device = FakeBlk::new(4);
        let (mut qpage, mut rpage) = (page(), page());
        // SAFETY (test): both pages outlive the driver and are used only here.
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert_eq!(blk.capacity_sectors(), 4);
        assert_eq!(
            blk.transport.driver_features,
            VIRTIO_F_VERSION_1 | VIRTIO_BLK_F_RO
        );
        assert_eq!(blk.transport.queue_size, QUEUE_SIZE as u16);
        assert_ne!(blk.transport.status & status::DRIVER_OK, 0);
        let mut out = [0u8; SECTOR_SIZE];
        for sector in [0u64, 3, 1, 0] {
            // SAFETY (test): as above.
            unsafe { blk.read_sector(region(&mut rpage), sector, &mut out) }.unwrap();
            assert_eq!(out[20], (sector as u8) ^ 20);
        }
        unsafe { blk.read_sector(region(&mut rpage), 0, &mut out) }.unwrap();
        assert_eq!(&out[..10], b"STARSTRUCK");
        blk.shutdown().unwrap();
        assert_eq!(device.status, 0, "shutdown resets the device");
        assert_eq!(device.queue_enable, 0, "the queue is disabled again");
    }

    #[test]
    fn rejects_sectors_past_the_end() {
        let mut device = FakeBlk::new(2);
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        let mut out = [0u8; SECTOR_SIZE];
        assert_eq!(
            unsafe { blk.read_sector(region(&mut rpage), 2, &mut out) },
            Err(BlkError::SectorOutOfRange)
        );
    }

    #[test]
    fn times_out_when_the_device_never_answers() {
        let mut device = FakeBlk::new(2);
        device.stalled = true;
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 50) }.unwrap();
        let mut out = [0u8; SECTOR_SIZE];
        assert_eq!(
            unsafe { blk.read_sector(region(&mut rpage), 0, &mut out) },
            Err(BlkError::Timeout)
        );
        blk.shutdown().unwrap();
    }

    #[test]
    fn reports_device_errors_and_short_transfers() {
        let mut device = FakeBlk::new(2);
        device.reply_status = 1; // VIRTIO_BLK_S_IOERR
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 50) }.unwrap();
        let mut out = [7u8; SECTOR_SIZE];
        assert_eq!(
            unsafe { blk.read_sector(region(&mut rpage), 0, &mut out) },
            Err(BlkError::DeviceStatus(1))
        );
        assert_eq!(out, [7u8; SECTOR_SIZE], "output untouched on error");
        blk.shutdown().unwrap();

        let mut device = FakeBlk::new(2);
        device.reply_len = Some(100);
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 50) }.unwrap();
        assert_eq!(
            unsafe { blk.read_sector(region(&mut rpage), 0, &mut out) },
            Err(BlkError::ShortTransfer)
        );
        blk.shutdown().unwrap();

        // A length larger than the writable buffers is rejected by the queue.
        let mut device = FakeBlk::new(2);
        device.reply_len = Some(4096);
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 50) }.unwrap();
        assert_eq!(
            unsafe { blk.read_sector(region(&mut rpage), 0, &mut out) },
            Err(BlkError::Queue(QueueError::InvalidUsedLength))
        );
        blk.shutdown().unwrap();
    }

    #[test]
    fn refuses_small_queues_and_resets_the_device() {
        let mut device = FakeBlk::new(2);
        device.max_queue_size = 4;
        let mut qpage = page();
        let result = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 50) };
        assert!(matches!(result, Err(BlkError::QueueTooSmall)));
        assert_eq!(device.status, 0, "device reset after a failed setup");

        let mut device = FakeBlk::new(2);
        device.num_queues = 0;
        let result = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 50) };
        assert!(matches!(result, Err(BlkError::QueueUnavailable)));
    }

    #[test]
    fn refuses_empty_disks() {
        let mut device = FakeBlk::new(0);
        let mut qpage = page();
        let result = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 50) };
        assert!(matches!(result, Err(BlkError::EmptyDisk)));
    }

    #[test]
    fn rejects_bad_regions() {
        let mut device = FakeBlk::new(2);
        let mut qpage = page();
        let mut small = region(&mut qpage);
        small.len = 16;
        assert!(matches!(
            unsafe { VirtioBlk::init(&mut device, small, 50) },
            Err(BlkError::BadRegion)
        ));
        let mut misaligned = region(&mut qpage);
        misaligned.virt = unsafe { misaligned.virt.add(8) };
        assert!(matches!(
            unsafe { VirtioBlk::init(&mut device, misaligned, 50) },
            Err(BlkError::BadRegion)
        ));
        assert_eq!(device.status, 0, "nothing touched the device");
    }

    #[test]
    fn rejects_out_of_range_notify() {
        let mut device = FakeBlk::new(2);
        device.notify_window = 1;
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 50) }.unwrap();
        let mut out = [0u8; SECTOR_SIZE];
        assert_eq!(
            unsafe { blk.read_sector(region(&mut rpage), 0, &mut out) },
            Err(BlkError::NotifyOutOfRange)
        );
        blk.shutdown().unwrap();
    }

    #[test]
    fn writes_and_reads_back_on_a_writable_disk() {
        let mut device = FakeBlk::writable_scratch(4);
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert!(!blk.is_read_only());
        let data = write_test_pattern(2);
        unsafe { blk.write_sector(region(&mut rpage), 2, &data) }.unwrap();
        let mut out = [0u8; SECTOR_SIZE];
        unsafe { blk.read_sector(region(&mut rpage), 2, &mut out) }.unwrap();
        assert_eq!(out, data);
        // Neighbouring sectors are untouched.
        unsafe { blk.read_sector(region(&mut rpage), 3, &mut out) }.unwrap();
        assert_eq!(out[20], 3 ^ 20);
        blk.shutdown().unwrap();
        assert_eq!(
            &device.disk[2 * SECTOR_SIZE..2 * SECTOR_SIZE + 32],
            WRITE_TEST_MARKER
        );
        assert_eq!(device.writes, 1);
    }

    #[test]
    fn refuses_writes_to_read_only_devices() {
        let mut device = FakeBlk::new(4);
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert!(blk.is_read_only());
        assert_eq!(
            unsafe { blk.write_sector(region(&mut rpage), 1, &[0; SECTOR_SIZE]) },
            Err(BlkError::ReadOnly)
        );
        blk.shutdown().unwrap();
        assert_eq!(device.writes, 0, "no write request reached the device");
    }

    #[test]
    fn rejects_writes_past_the_end_and_device_errors() {
        let mut device = FakeBlk::writable_scratch(2);
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert_eq!(
            unsafe { blk.write_sector(region(&mut rpage), 2, &[0; SECTOR_SIZE]) },
            Err(BlkError::SectorOutOfRange)
        );
        assert_eq!(
            unsafe { blk.write_sector(region(&mut rpage), u64::MAX, &[0; SECTOR_SIZE]) },
            Err(BlkError::SectorOutOfRange)
        );
        blk.shutdown().unwrap();
        assert_eq!(device.writes, 0);

        let mut device = FakeBlk::writable_scratch(2);
        device.reply_status = 2; // VIRTIO_BLK_S_UNSUPP
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert_eq!(
            unsafe { blk.write_sector(region(&mut rpage), 1, &[0; SECTOR_SIZE]) },
            Err(BlkError::DeviceStatus(2))
        );
        blk.shutdown().unwrap();

        // A write completion must report exactly the status byte.
        let mut device = FakeBlk::writable_scratch(2);
        device.reply_len = Some(0);
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert_eq!(
            unsafe { blk.write_sector(region(&mut rpage), 1, &[0; SECTOR_SIZE]) },
            Err(BlkError::ShortTransfer)
        );
        blk.shutdown().unwrap();

        let mut device = FakeBlk::writable_scratch(2);
        device.stalled = true;
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 20) }.unwrap();
        assert_eq!(
            unsafe { blk.write_sector(region(&mut rpage), 1, &[0; SECTOR_SIZE]) },
            Err(BlkError::Timeout)
        );
        blk.shutdown().unwrap();
    }

    #[test]
    fn scratch_check_writes_only_to_signed_scratch_disks() {
        // A signed, writable scratch disk: pattern written and verified.
        let mut device = FakeBlk::writable_scratch(4);
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        unsafe { blk.scratch_write_check(region(&mut rpage), 1) }.unwrap();
        assert_eq!(
            unsafe { blk.scratch_write_check(region(&mut rpage), 0) },
            Err(ScratchError::ProtectedSector)
        );
        assert_eq!(
            unsafe { blk.scratch_write_check(region(&mut rpage), 4) },
            Err(ScratchError::Blk(BlkError::SectorOutOfRange))
        );
        blk.shutdown().unwrap();
        assert_eq!(
            &device.disk[SECTOR_SIZE..SECTOR_SIZE + 32],
            WRITE_TEST_MARKER
        );
        assert!(device.disk.starts_with(WRITABLE_SCRATCH_SIGNATURE));
        assert_eq!(device.writes, 1);

        // A writable disk without the signature is left alone.
        let mut device = FakeBlk::new(4);
        device.features = VIRTIO_F_VERSION_1;
        let before = device.disk.clone();
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert_eq!(
            unsafe { blk.scratch_write_check(region(&mut rpage), 1) },
            Err(ScratchError::NotScratch)
        );
        blk.shutdown().unwrap();
        assert_eq!(device.writes, 0);
        assert_eq!(device.disk, before);

        // A signed disk that is read-only is refused before any write.
        let mut device = FakeBlk::writable_scratch(4);
        device.features |= VIRTIO_BLK_F_RO;
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert_eq!(
            unsafe { blk.scratch_write_check(region(&mut rpage), 1) },
            Err(ScratchError::Blk(BlkError::ReadOnly))
        );
        blk.shutdown().unwrap();
        assert_eq!(device.writes, 0);

        // A device that acknowledges but drops writes fails verification.
        let mut device = FakeBlk::writable_scratch(4);
        device.drop_writes = true;
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert_eq!(
            unsafe { blk.scratch_write_check(region(&mut rpage), 1) },
            Err(ScratchError::VerifyMismatch)
        );
        blk.shutdown().unwrap();
    }

    #[test]
    fn flushes_only_devices_that_offer_it() {
        let mut device = FakeBlk::writable_scratch(4);
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert!(blk.supports_flush());
        assert_ne!(blk.transport.driver_features & VIRTIO_BLK_F_FLUSH, 0);
        unsafe { blk.flush(region(&mut rpage)) }.unwrap();
        blk.shutdown().unwrap();
        assert_eq!(device.flushes, 1);
        assert_eq!(device.log, [VIRTIO_BLK_T_FLUSH]);

        // Not offered: refused before any request.
        let mut device = FakeBlk::writable_scratch(4);
        device.features = VIRTIO_F_VERSION_1;
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert!(!blk.supports_flush());
        assert_eq!(blk.transport.driver_features & VIRTIO_BLK_F_FLUSH, 0);
        assert_eq!(
            unsafe { blk.flush(region(&mut rpage)) },
            Err(BlkError::FlushUnsupported)
        );
        blk.shutdown().unwrap();
        assert!(device.log.is_empty());
    }

    #[test]
    fn flush_reports_device_errors() {
        let (mut qpage, mut rpage) = (page(), page());
        let mut device = FakeBlk::writable_scratch(2);
        device.reply_status = 2; // VIRTIO_BLK_S_UNSUPP
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert_eq!(
            unsafe { blk.flush(region(&mut rpage)) },
            Err(BlkError::DeviceStatus(2))
        );
        blk.shutdown().unwrap();

        let mut device = FakeBlk::writable_scratch(2);
        device.reply_len = Some(0);
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert_eq!(
            unsafe { blk.flush(region(&mut rpage)) },
            Err(BlkError::ShortTransfer)
        );
        blk.shutdown().unwrap();

        let mut device = FakeBlk::writable_scratch(2);
        device.stalled = true;
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 20) }.unwrap();
        assert_eq!(
            unsafe { blk.flush(region(&mut rpage)) },
            Err(BlkError::Timeout)
        );
        blk.shutdown().unwrap();
    }

    #[test]
    fn scratch_check_flushes_between_write_and_read_back() {
        let mut device = FakeBlk::writable_scratch(4);
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        unsafe { blk.scratch_write_check(region(&mut rpage), 1) }.unwrap();
        blk.shutdown().unwrap();
        assert_eq!(
            device.log,
            [
                VIRTIO_BLK_T_IN,
                VIRTIO_BLK_T_OUT,
                VIRTIO_BLK_T_FLUSH,
                VIRTIO_BLK_T_IN
            ]
        );

        // A signed, writable disk that cannot flush is not written.
        let mut device = FakeBlk::writable_scratch(4);
        device.features = VIRTIO_F_VERSION_1;
        let before = device.disk.clone();
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        assert_eq!(
            unsafe { blk.scratch_write_check(region(&mut rpage), 1) },
            Err(ScratchError::Blk(BlkError::FlushUnsupported))
        );
        blk.shutdown().unwrap();
        assert_eq!(device.writes, 0);
        assert_eq!(device.disk, before);
    }

    #[test]
    fn block_device_flush_maps_driver_results() {
        let mut device = FakeBlk::writable_scratch(4);
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        {
            let mut disk = unsafe { VirtioBlockDevice::new(&mut blk, region(&mut rpage)) }.unwrap();
            disk.write_blocks(1, 1, &[7u8; SECTOR_SIZE]).unwrap();
            disk.flush().unwrap();
        }
        blk.shutdown().unwrap();
        assert_eq!(device.log, [VIRTIO_BLK_T_OUT, VIRTIO_BLK_T_FLUSH]);

        // Unsupported: reported as such, and the adapter keeps working.
        let mut device = FakeBlk::writable_scratch(4);
        device.features = VIRTIO_F_VERSION_1;
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        {
            let mut disk = unsafe { VirtioBlockDevice::new(&mut blk, region(&mut rpage)) }.unwrap();
            assert_eq!(disk.flush(), Err(BlockError::FlushUnsupported));
            assert_eq!(disk.last_error(), Some(BlkError::FlushUnsupported));
            assert!(!disk.is_halted());
            let mut one = [0u8; SECTOR_SIZE];
            disk.read_blocks(1, 1, &mut one).unwrap();
        }
        blk.shutdown().unwrap();

        // A device error halts the adapter like any other in-flight failure.
        let mut device = FakeBlk::writable_scratch(4);
        device.stalled = true;
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 20) }.unwrap();
        {
            let mut disk = unsafe { VirtioBlockDevice::new(&mut blk, region(&mut rpage)) }.unwrap();
            assert_eq!(disk.flush(), Err(BlockError::DeviceIo));
            assert_eq!(disk.last_error(), Some(BlkError::Timeout));
            assert!(disk.is_halted());
        }
        blk.shutdown().unwrap();
    }

    #[test]
    fn write_test_pattern_is_stable() {
        let data = write_test_pattern(1);
        assert_eq!(&data[..32], WRITE_TEST_MARKER);
        assert_eq!(&data[32..40], &1u64.to_le_bytes());
        assert_eq!(data[100], 100 ^ 0xA5);
        assert_ne!(write_test_pattern(1), write_test_pattern(2));
    }

    #[test]
    fn block_device_round_trips_multi_block_unaligned_buffers() {
        let mut device = FakeBlk::writable_scratch(8);
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        {
            let mut disk = unsafe { VirtioBlockDevice::new(&mut blk, region(&mut rpage)) }.unwrap();
            assert_eq!(disk.block_size_bytes(), 512);
            assert_eq!(disk.block_count(), 8);
            let mut input = vec![0u8; 3 * SECTOR_SIZE + 1];
            for (i, byte) in input.iter_mut().enumerate() {
                *byte = (i % 251) as u8;
            }
            disk.write_blocks(2, 3, &input[1..]).unwrap();
            let mut output = vec![0u8; 3 * SECTOR_SIZE + 1];
            disk.read_blocks(2, 3, &mut output[1..]).unwrap();
            assert_eq!(&output[1..], &input[1..]);
            // The block before and after the range are untouched.
            let mut one = [0u8; SECTOR_SIZE];
            disk.read_blocks(5, 1, &mut one).unwrap();
            assert_eq!(one[20], 5 ^ 20);
            disk.read_blocks(1, 1, &mut one).unwrap();
            assert_eq!(one[20], 1 ^ 20);
            assert_eq!(disk.last_error(), None);
        }
        blk.shutdown().unwrap();
        assert_eq!(device.writes, 3);
    }

    #[test]
    fn block_device_validates_before_touching_the_device() {
        let mut device = FakeBlk::writable_scratch(4);
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        {
            let mut disk = unsafe { VirtioBlockDevice::new(&mut blk, region(&mut rpage)) }.unwrap();
            let buffer = [0u8; 2 * SECTOR_SIZE];
            assert_eq!(
                disk.write_blocks(3, 2, &buffer),
                Err(BlockError::OutOfRange)
            );
            assert_eq!(
                disk.write_blocks(0, 1, &buffer),
                Err(BlockError::BufferLengthMismatch)
            );
            assert_eq!(
                disk.write_blocks(0, 0, &[]),
                Err(BlockError::ZeroBlockCount)
            );
            assert_eq!(
                disk.write_blocks(u64::MAX, 1, &buffer[..SECTOR_SIZE]),
                Err(BlockError::ArithmeticOverflow)
            );
            assert!(!disk.is_halted());
        }
        blk.shutdown().unwrap();
        assert_eq!(device.writes, 0, "nothing reached the device");
    }

    #[test]
    fn live_mode_puts_no_write_or_flush_on_the_queue() {
        let mut device = FakeBlk::writable_scratch(4);
        let before = device.disk.clone();
        let (mut qpage, mut rpage) = (page(), page());
        {
            let _live = crate::storage::live::test_support::LiveModeForTest::on();
            let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
            assert!(
                blk.is_read_only(),
                "a writable disk reads as read-only when live"
            );
            let data = write_test_pattern(2);
            assert_eq!(
                unsafe { blk.write_sector(region(&mut rpage), 2, &data) },
                Err(BlkError::LiveMode)
            );
            assert_eq!(
                unsafe { blk.flush(region(&mut rpage)) },
                Err(BlkError::LiveMode)
            );
            assert_eq!(
                unsafe { blk.scratch_write_check(region(&mut rpage), 2) },
                Err(ScratchError::Blk(BlkError::LiveMode))
            );
            // Even a caller that skipped every check above stops at the queue.
            assert_eq!(
                unsafe { blk.transfer(region(&mut rpage), 1, Transfer::Write(&data)) },
                Err(BlkError::LiveMode)
            );
            assert_eq!(
                unsafe { blk.transfer(region(&mut rpage), 0, Transfer::Flush) },
                Err(BlkError::LiveMode)
            );
            // Reading still works.
            let mut out = [0u8; SECTOR_SIZE];
            unsafe { blk.read_sector(region(&mut rpage), 0, &mut out) }.unwrap();
            assert!(out.starts_with(WRITABLE_SCRATCH_SIGNATURE));
            {
                let mut disk =
                    unsafe { VirtioBlockDevice::new(&mut blk, region(&mut rpage)) }.unwrap();
                assert_eq!(
                    disk.write_blocks(1, 2, &[0u8; 2 * SECTOR_SIZE]),
                    Err(BlockError::LiveMode)
                );
                let range = crate::storage::validate_transfer(512, 4, 1, 1, SECTOR_SIZE).unwrap();
                assert_eq!(
                    disk.write_blocks_impl(range, &[0u8; SECTOR_SIZE]),
                    Err(BlockError::LiveMode)
                );
                assert_eq!(disk.last_error(), Some(BlkError::LiveMode));
                assert_eq!(disk.flush(), Err(BlockError::LiveMode));
                assert!(!disk.is_halted(), "nothing was submitted");
                disk.read_blocks(0, 1, &mut out).unwrap();
            }
            blk.shutdown().unwrap();
        }
        assert_eq!(device.writes, 0, "no write request reached the device");
        assert_eq!(device.flushes, 0, "no flush request reached the device");
        assert!(
            device.log.iter().all(|&kind| kind == VIRTIO_BLK_T_IN),
            "only reads were submitted"
        );
        assert_eq!(device.disk, before, "not one byte of the disk changed");
    }

    #[test]
    fn block_device_reports_read_only_without_halting() {
        let mut device = FakeBlk::new(4);
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        {
            let mut disk = unsafe { VirtioBlockDevice::new(&mut blk, region(&mut rpage)) }.unwrap();
            assert_eq!(
                disk.write_blocks(1, 1, &[0u8; SECTOR_SIZE]),
                Err(BlockError::DeviceIo)
            );
            assert_eq!(disk.last_error(), Some(BlkError::ReadOnly));
            assert!(!disk.is_halted(), "nothing was submitted");
            let mut out = [0u8; SECTOR_SIZE];
            disk.read_blocks(0, 1, &mut out).unwrap();
            assert_eq!(&out[..10], b"STARSTRUCK");
        }
        blk.shutdown().unwrap();
        assert_eq!(device.writes, 0);
    }

    #[test]
    fn block_device_halts_after_a_timeout() {
        let mut device = FakeBlk::writable_scratch(4);
        device.stalled = true;
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 20) }.unwrap();
        {
            let mut disk = unsafe { VirtioBlockDevice::new(&mut blk, region(&mut rpage)) }.unwrap();
            let mut out = [0u8; SECTOR_SIZE];
            assert_eq!(disk.read_blocks(1, 1, &mut out), Err(BlockError::DeviceIo));
            assert_eq!(disk.last_error(), Some(BlkError::Timeout));
            assert!(disk.is_halted());
            // The request may still be in flight: no further request is issued.
            disk.driver.transport.stalled = false;
            assert_eq!(disk.read_blocks(1, 1, &mut out), Err(BlockError::DeviceIo));
            assert_eq!(
                disk.write_blocks(1, 1, &[0u8; SECTOR_SIZE]),
                Err(BlockError::DeviceIo)
            );
        }
        blk.shutdown().unwrap();
        assert_eq!(device.writes, 0);
    }

    #[test]
    fn block_device_stops_a_multi_block_write_at_the_first_error() {
        let mut device = FakeBlk::writable_scratch(4);
        device.reply_status = 1; // VIRTIO_BLK_S_IOERR
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        {
            let mut disk = unsafe { VirtioBlockDevice::new(&mut blk, region(&mut rpage)) }.unwrap();
            assert_eq!(
                disk.write_blocks(1, 3, &[0u8; 3 * SECTOR_SIZE]),
                Err(BlockError::DeviceIo)
            );
            assert_eq!(disk.last_error(), Some(BlkError::DeviceStatus(1)));
        }
        blk.shutdown().unwrap();
        assert_eq!(device.writes, 1, "no request after the failed one");
    }

    #[test]
    fn block_device_rejects_bad_request_regions() {
        let mut device = FakeBlk::writable_scratch(4);
        let (mut qpage, mut rpage) = (page(), page());
        let mut blk = unsafe { VirtioBlk::init(&mut device, region(&mut qpage), 100) }.unwrap();
        let mut small = region(&mut rpage);
        small.len = REQUEST_REGION_LEN - 1;
        assert!(matches!(
            unsafe { VirtioBlockDevice::new(&mut blk, small) },
            Err(BlkError::BadRegion)
        ));
        blk.shutdown().unwrap();
    }

    #[test]
    fn mmio_transport_checks_bounds_and_alignment() {
        let mut common = [0u8; 0x38];
        let mut notify = [0u8; 8];
        let mut device = [0u8; 8];
        device[..4].copy_from_slice(&5u32.to_le_bytes());
        // SAFETY (test): plain arrays stand in for register windows.
        let mut mmio = unsafe {
            MmioBlkTransport::new(
                common.as_mut_ptr(),
                common.len(),
                notify.as_mut_ptr(),
                notify.len(),
                4,
                device.as_mut_ptr(),
                device.len(),
            )
        }
        .unwrap();
        mmio.write16(offset::QUEUE_SIZE, 8);
        assert_eq!(mmio.read16(offset::QUEUE_SIZE), 8);
        assert_eq!(mmio.read32(0x36), u32::MAX, "past the end reads all-ones");
        assert_eq!(mmio.read16(0x17), u16::MAX, "misaligned reads all-ones");
        mmio.write32(0x38, 0xDEAD_BEEF);
        assert_eq!(mmio.device_read32(0), Some(5));
        assert_eq!(mmio.device_read32(8), None);
        assert!(mmio.notify(1, 3));
        assert!(!mmio.notify(2, 0), "offset 8 is outside the notify window");
        assert_eq!(u16::from_le_bytes([notify[4], notify[5]]), 3);
        assert_eq!(u16::from_le_bytes([common[0x18], common[0x19]]), 8);

        // Windows smaller than the spec minimum are refused.
        let refused = unsafe {
            MmioBlkTransport::new(
                common.as_mut_ptr(),
                0x20,
                notify.as_mut_ptr(),
                notify.len(),
                4,
                device.as_mut_ptr(),
                device.len(),
            )
        };
        assert!(refused.is_none());
    }
}
