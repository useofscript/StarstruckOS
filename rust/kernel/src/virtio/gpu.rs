//! Minimal virtio-gpu driver: one 2D scanout drawn by the CPU.
//!
//! This is the drawing path for QEMU's virtual graphics card (virtio-gpu
//! 2D). It is deliberately narrow, like the virtio-blk driver:
//!
//! - no 3D (virgl or Venus) and no optional features: the driver accepts only
//!   VIRTIO_F_VERSION_1;
//! - one control queue of [`QUEUE_SIZE`] entries, polled (no interrupts),
//!   one command in flight at a time, every wait bounded;
//! - one resource, `B8G8R8X8` (the same byte order as the UEFI GOP
//!   framebuffer), backed by one physically contiguous region the caller
//!   owns. The CPU draws into that region through a
//!   [`ScanoutBuffer`](crate::drivers::display::ScanoutBuffer), and
//!   [`VirtioGpu::flush`] copies the changed rectangle to the device
//!   (TRANSFER_TO_HOST_2D) and asks it to show it (RESOURCE_FLUSH);
//! - every value the device returns is checked, and
//!   [`VirtioGpu::shutdown`] resets the device, which stops all DMA. The
//!   caller must call it before releasing the queue, command or backing
//!   memory.
//!
//! Memory: the queue and the command buffer are one 4 KiB page each; the
//! backing is `width * height * 4` bytes, and the driver never picks a mode
//! larger than the backing the caller offers. Nothing is sent anywhere but
//! the device.
//!
//! Register access goes through [`BlkTransport`] (the generic virtio PCI
//! register interface the block driver introduced), so the whole flow runs
//! on the host against a simulated device in tests.

use core::ptr;
use core::sync::atomic::{Ordering, fence};

use super::blk::{BlkTransport, DmaRegion};
use super::queue::{Buffer, QueueError, SplitQueue};
use super::transport::{
    CommonConfig, TransportError, mark_failed, negotiate, offset, read_consistent, reset_device,
    status,
};
use crate::drivers::display::{
    DisplayDevice, DisplayError, DisplayMode, PixelFormat, Rect, ScanoutBuffer,
};

/// Entries in the control queue. Each command uses two.
pub const QUEUE_SIZE: usize = 8;
/// The scanouts a virtio-gpu device can report.
pub const MAX_SCANOUTS: usize = 16;
/// The one resource this driver creates.
pub const RESOURCE_ID: u32 = 1;
/// Largest width or height [`VirtioGpu::start_with_size`] accepts (QEMU's
/// own limit for a 2D resource).
pub const MAX_SIDE: u32 = 16384;

/// Command buffer layout: the request at the start, the response after it.
const REQUEST_OFFSET: usize = 0;
const REQUEST_MAX: usize = 128;
const RESPONSE_OFFSET: usize = 2048;
const HEADER_LEN: usize = 24;
const DISPLAY_INFO_LEN: usize = HEADER_LEN + MAX_SCANOUTS * 24;
/// Minimum size of the command region.
pub const COMMAND_REGION_LEN: usize = RESPONSE_OFFSET + DISPLAY_INFO_LEN;

const CMD_GET_DISPLAY_INFO: u32 = 0x0100;
const CMD_RESOURCE_CREATE_2D: u32 = 0x0101;
const CMD_SET_SCANOUT: u32 = 0x0103;
const CMD_RESOURCE_FLUSH: u32 = 0x0104;
const CMD_TRANSFER_TO_HOST_2D: u32 = 0x0105;
const CMD_RESOURCE_ATTACH_BACKING: u32 = 0x0106;
const RESP_OK_NODATA: u32 = 0x1100;
const RESP_OK_DISPLAY_INFO: u32 = 0x1101;

/// Bytes in memory: blue, green, red, unused. Matches [`PixelFormat::Bgrx8`].
pub const FORMAT_B8G8R8X8_UNORM: u32 = 2;

/// Device configuration: `num_scanouts` (the events registers come first).
const CONFIG_NUM_SCANOUTS: u16 = 8;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum GpuError {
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
    /// Device configuration could not be read, or reports no scanouts or
    /// more than [`MAX_SCANOUTS`].
    DeviceConfigRead,
    /// No scanout is enabled with a non-empty size.
    NoDisplay,
    /// The backing cannot hold even one row of the display.
    BackingTooSmall,
    /// The device did not complete the command within the poll limit.
    Timeout,
    /// A completion arrived for a command this driver did not submit.
    UnexpectedCompletion,
    /// The device wrote less than a full response.
    ShortResponse,
    /// The device answered with an error or an unexpected response type.
    DeviceResponse(u32),
    /// [`VirtioGpu::flush`] was called before [`VirtioGpu::start`].
    NotStarted,
}

impl From<TransportError> for GpuError {
    fn from(error: TransportError) -> Self {
        Self::Transport(error)
    }
}

impl From<QueueError> for GpuError {
    fn from(error: QueueError) -> Self {
        Self::Queue(error)
    }
}

/// One scanout as the device reports it.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct ScanoutInfo {
    pub rect: Rect,
    pub enabled: bool,
}

/// The mode [`VirtioGpu::start`] picks: the device's preferred size for
/// scanout 0, shrunk until it fits in `backing_len` bytes. The width is kept
/// if a full row fits; otherwise both sides shrink together.
pub fn choose_mode(preferred: Rect, backing_len: usize) -> Result<(u32, u32), GpuError> {
    if preferred.is_empty() {
        return Err(GpuError::NoDisplay);
    }
    let backing = backing_len as u64;
    let (mut width, mut height) = (u64::from(preferred.width), u64::from(preferred.height));
    if width * 4 > backing {
        // Shrink both sides by the same factor, so the picture keeps its
        // shape, until a whole frame fits.
        let area = backing / 4;
        while width > 1 && width * height > area {
            width = width * 7 / 8;
            height = (height * 7 / 8).max(1);
        }
    }
    height = height.min(backing / (width * 4));
    if width == 0 || height == 0 {
        return Err(GpuError::BackingTooSmall);
    }
    Ok((width as u32, height as u32))
}

/// A virtio-gpu device after DRIVER_OK, with one polled control queue.
pub struct VirtioGpu<'t, T: BlkTransport> {
    transport: &'t mut T,
    queue: *mut SplitQueue<QUEUE_SIZE>,
    command: DmaRegion,
    notify_off: u16,
    num_scanouts: u32,
    max_polls: u32,
    /// The mode, once `start` has run.
    started: Option<DisplayMode>,
}

fn write64(regs: &mut impl CommonConfig, at: u16, value: u64) {
    regs.write32(at, value as u32);
    regs.write32(at + 4, (value >> 32) as u32);
}

fn region_ok(region: &DmaRegion, len: usize, align: usize) -> bool {
    !region.virt.is_null()
        && region.len >= len
        && (region.virt as usize).is_multiple_of(align)
        && region.phys.is_multiple_of(align as u64)
        && region.phys.checked_add(region.len as u64).is_some()
}

/// Little-endian request builder over a small stack buffer.
struct Request {
    bytes: [u8; REQUEST_MAX],
    len: usize,
}

impl Request {
    fn new(kind: u32) -> Self {
        let mut request = Self {
            bytes: [0; REQUEST_MAX],
            len: 0,
        };
        // Header: type, flags, fence_id, ctx_id, ring_idx and padding.
        request.u32(kind).u32(0).u64(0).u32(0).u32(0);
        request
    }

    fn u32(&mut self, value: u32) -> &mut Self {
        self.bytes[self.len..self.len + 4].copy_from_slice(&value.to_le_bytes());
        self.len += 4;
        self
    }

    fn u64(&mut self, value: u64) -> &mut Self {
        self.bytes[self.len..self.len + 8].copy_from_slice(&value.to_le_bytes());
        self.len += 8;
        self
    }

    fn rect(&mut self, rect: Rect) -> &mut Self {
        self.u32(rect.x)
            .u32(rect.y)
            .u32(rect.width)
            .u32(rect.height)
    }
}

impl<'t, T: BlkTransport> VirtioGpu<'t, T> {
    /// Initialize the device and its control queue.
    ///
    /// On failure the device is reset (if negotiation got that far) so it is
    /// left inactive, and both regions may be released.
    ///
    /// # Safety
    ///
    /// `queue_mem` must describe at least `size_of::<SplitQueue<8>>()` bytes
    /// and `command_mem` at least [`COMMAND_REGION_LEN`] bytes of writable
    /// memory, each aligned to 16 bytes and reachable by the device at its
    /// `phys`, not overlapping, and used by nothing else until
    /// [`Self::shutdown`] returns.
    pub unsafe fn init(
        transport: &'t mut T,
        queue_mem: DmaRegion,
        command_mem: DmaRegion,
        max_polls: u32,
    ) -> Result<Self, GpuError> {
        if !region_ok(
            &queue_mem,
            core::mem::size_of::<SplitQueue<QUEUE_SIZE>>(),
            16,
        ) || !region_ok(&command_mem, COMMAND_REGION_LEN, 16)
        {
            return Err(GpuError::BadRegion);
        }
        // No optional features: no 3D, no EDID, no shared memory.
        negotiate(transport, 0, 0, max_polls)?;
        match Self::setup_queue(transport, queue_mem, max_polls) {
            Ok((notify_off, num_scanouts)) => Ok(Self {
                transport,
                queue: queue_mem.virt as *mut SplitQueue<QUEUE_SIZE>,
                command: command_mem,
                notify_off,
                num_scanouts,
                max_polls,
                started: None,
            }),
            Err(error) => {
                mark_failed(transport);
                let _ = reset_device(transport, max_polls);
                Err(error)
            }
        }
    }

    /// Program queue 0 (the control queue), set DRIVER_OK and read the
    /// scanout count. The cursor queue is left disabled.
    fn setup_queue(
        transport: &mut T,
        queue_mem: DmaRegion,
        max_polls: u32,
    ) -> Result<(u16, u32), GpuError> {
        if transport.read16(offset::NUM_QUEUES) == 0 {
            return Err(GpuError::QueueUnavailable);
        }
        transport.write16(offset::QUEUE_SELECT, 0);
        let device_size = transport.read16(offset::QUEUE_SIZE);
        if device_size == 0 {
            return Err(GpuError::QueueUnavailable);
        }
        if usize::from(device_size) < QUEUE_SIZE {
            return Err(GpuError::QueueTooSmall);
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

        let num_scanouts = read_consistent(transport, max_polls, |t| {
            t.device_read32(CONFIG_NUM_SCANOUTS)
        })?
        .ok_or(GpuError::DeviceConfigRead)?;
        if num_scanouts == 0 || num_scanouts as usize > MAX_SCANOUTS {
            return Err(GpuError::DeviceConfigRead);
        }
        Ok((notify_off, num_scanouts))
    }

    /// Scanouts the device reported in its configuration.
    pub fn num_scanouts(&self) -> u32 {
        self.num_scanouts
    }

    /// Ask the device for its scanouts (GET_DISPLAY_INFO). Entries past
    /// [`Self::num_scanouts`] are reported as disabled.
    pub fn display_info(&mut self) -> Result<[ScanoutInfo; MAX_SCANOUTS], GpuError> {
        let request = Request::new(CMD_GET_DISPLAY_INFO);
        self.submit(&request, DISPLAY_INFO_LEN, RESP_OK_DISPLAY_INFO)?;
        let mut out = [ScanoutInfo::default(); MAX_SCANOUTS];
        for (i, entry) in out.iter_mut().enumerate().take(self.num_scanouts as usize) {
            let at = RESPONSE_OFFSET + HEADER_LEN + i * 24;
            let field = |n: usize| self.read_command_u32(at + n * 4);
            *entry = ScanoutInfo {
                rect: Rect::new(field(0), field(1), field(2), field(3)),
                enabled: field(4) != 0,
            };
        }
        Ok(out)
    }

    /// Create the scanout resource on `backing`, show it on scanout 0, and
    /// return its mode (see [`choose_mode`]). The picture starts as whatever
    /// `backing` holds; nothing is shown until the first [`Self::flush`].
    ///
    /// Call once. On an error the device may hold a half-built resource;
    /// [`Self::shutdown`] clears it.
    ///
    /// # Safety
    ///
    /// `backing` must be one physically contiguous run of memory, 4-byte
    /// aligned, that the device can read at `backing.phys` and the CPU can
    /// write at `backing.virt`, used by nothing else until
    /// [`Self::shutdown`] returns.
    pub unsafe fn start(&mut self, backing: DmaRegion) -> Result<DisplayMode, GpuError> {
        if self.started.is_some() || !region_ok(&backing, 4, 4) {
            return Err(GpuError::BadRegion);
        }
        let info = self.display_info()?;
        let preferred = if info[0].enabled {
            info[0].rect
        } else {
            Rect::default()
        };
        let (width, height) = choose_mode(preferred, backing.len)?;
        // SAFETY: forwarded from the caller.
        unsafe { self.show(backing, width, height) }
    }

    /// Like [`Self::start`], but in a mode the caller picks (for example the
    /// size the desktop already draws at) instead of the device's preferred
    /// one. The device shows the frame at this size; QEMU resizes its window
    /// to match.
    ///
    /// # Safety
    ///
    /// As for [`Self::start`].
    pub unsafe fn start_with_size(
        &mut self,
        backing: DmaRegion,
        width: u32,
        height: u32,
    ) -> Result<DisplayMode, GpuError> {
        if self.started.is_some() || !region_ok(&backing, 4, 4) {
            return Err(GpuError::BadRegion);
        }
        if width == 0 || height == 0 || width > MAX_SIDE || height > MAX_SIDE {
            return Err(GpuError::NoDisplay);
        }
        if u64::from(width) * u64::from(height) * 4 > backing.len as u64 {
            return Err(GpuError::BackingTooSmall);
        }
        // SAFETY: forwarded from the caller.
        unsafe { self.show(backing, width, height) }
    }

    /// Create the resource, attach `backing` and show it on scanout 0.
    ///
    /// # Safety
    ///
    /// As for [`Self::start`]; `width * height * 4` must fit in `backing`.
    unsafe fn show(
        &mut self,
        backing: DmaRegion,
        width: u32,
        height: u32,
    ) -> Result<DisplayMode, GpuError> {
        let mode = DisplayMode::new(width, height, width, PixelFormat::Bgrx8)
            .map_err(|_| GpuError::NoDisplay)?;
        let bytes = mode.byte_len();

        let mut create = Request::new(CMD_RESOURCE_CREATE_2D);
        create
            .u32(RESOURCE_ID)
            .u32(FORMAT_B8G8R8X8_UNORM)
            .u32(width)
            .u32(height);
        self.submit(&create, HEADER_LEN, RESP_OK_NODATA)?;

        let mut attach = Request::new(CMD_RESOURCE_ATTACH_BACKING);
        // One entry: the whole contiguous backing.
        attach
            .u32(RESOURCE_ID)
            .u32(1)
            .u64(backing.phys)
            .u32(bytes as u32)
            .u32(0);
        self.submit(&attach, HEADER_LEN, RESP_OK_NODATA)?;

        let mut scanout = Request::new(CMD_SET_SCANOUT);
        scanout.rect(mode.bounds()).u32(0).u32(RESOURCE_ID);
        self.submit(&scanout, HEADER_LEN, RESP_OK_NODATA)?;

        self.started = Some(mode);
        Ok(mode)
    }

    /// Copy `damage` (clipped to the screen) from the backing to the device
    /// and show it. An empty or off-screen rectangle sends nothing.
    pub fn flush(&mut self, damage: Rect) -> Result<(), GpuError> {
        let mode = self.started.ok_or(GpuError::NotStarted)?;
        let rect = damage.intersect(&mode.bounds());
        if rect.is_empty() {
            return Ok(());
        }
        // The byte offset of the rectangle's first pixel in the backing.
        let start = (u64::from(rect.y) * u64::from(mode.stride()) + u64::from(rect.x)) * 4;
        let mut transfer = Request::new(CMD_TRANSFER_TO_HOST_2D);
        transfer.rect(rect).u64(start).u32(RESOURCE_ID).u32(0);
        self.submit(&transfer, HEADER_LEN, RESP_OK_NODATA)?;

        let mut flush = Request::new(CMD_RESOURCE_FLUSH);
        flush.rect(rect).u32(RESOURCE_ID).u32(0);
        self.submit(&flush, HEADER_LEN, RESP_OK_NODATA)
    }

    /// The mode chosen by [`Self::start`], if it has run.
    pub fn mode(&self) -> Option<DisplayMode> {
        self.started
    }

    /// Reset the device, which stops scanout and all DMA. After this returns
    /// `Ok`, the queue, command and backing memory may be released.
    pub fn shutdown(self) -> Result<(), GpuError> {
        reset_device(self.transport, self.max_polls)?;
        Ok(())
    }

    fn read_command_u32(&self, at: usize) -> u32 {
        // SAFETY: callers keep `at + 4 <= COMMAND_REGION_LEN`, which `init`
        // checked against the region.
        let bytes = unsafe { ptr::read_volatile(self.command.virt.add(at) as *const [u8; 4]) };
        u32::from_le_bytes(bytes)
    }

    /// Send one command and wait (bounded) for its response.
    ///
    /// On a timeout the command may still be in flight, so the owner must
    /// call [`Self::shutdown`] before releasing any memory.
    fn submit(
        &mut self,
        request: &Request,
        response_len: usize,
        expected: u32,
    ) -> Result<(), GpuError> {
        let base = self.command.virt;
        // SAFETY: `init` checked the region holds COMMAND_REGION_LEN bytes;
        // the request fits in REQUEST_MAX and the response in
        // DISPLAY_INFO_LEN, both inside that range.
        unsafe {
            for (i, byte) in request.bytes[..request.len].iter().enumerate() {
                ptr::write_volatile(base.add(REQUEST_OFFSET + i), *byte);
            }
            for i in 0..response_len {
                ptr::write_volatile(base.add(RESPONSE_OFFSET + i), 0);
            }
        }
        let phys = self.command.phys;
        let chain = [
            Buffer {
                addr: phys + REQUEST_OFFSET as u64,
                len: request.len as u32,
                device_writable: false,
            },
            Buffer {
                addr: phys + RESPONSE_OFFSET as u64,
                len: response_len as u32,
                device_writable: true,
            },
        ];
        // SAFETY: `queue` was initialized in `init` and is only accessed
        // through `&mut self`.
        let queue = unsafe { &mut *self.queue };
        let head = queue.submit(&chain)?;
        // The command bytes and ring must be visible before the notification.
        fence(Ordering::SeqCst);
        if !self.transport.notify(self.notify_off, 0) {
            return Err(GpuError::NotifyOutOfRange);
        }

        let mut completion = None;
        for _ in 0..=self.max_polls {
            if let Some(done) = queue.pop_used()? {
                completion = Some(done);
                break;
            }
            core::hint::spin_loop();
        }
        let completion = completion.ok_or(GpuError::Timeout)?;
        if completion.head != head {
            return Err(GpuError::UnexpectedCompletion);
        }
        fence(Ordering::Acquire);
        if (completion.written as usize) < HEADER_LEN {
            return Err(GpuError::ShortResponse);
        }
        let kind = self.read_command_u32(RESPONSE_OFFSET);
        if kind != expected {
            return Err(GpuError::DeviceResponse(kind));
        }
        if (completion.written as usize) < response_len {
            return Err(GpuError::ShortResponse);
        }
        Ok(())
    }
}

/// A started [`VirtioGpu`] seen through the kernel's [`DisplayDevice`]
/// contract: draw into [`DisplayDevice::scanout`], then
/// [`DisplayDevice::flush`] what changed.
pub struct VirtioGpuDisplay<'t, T: BlkTransport> {
    gpu: VirtioGpu<'t, T>,
    buffer: ScanoutBuffer,
}

impl<'t, T: BlkTransport> VirtioGpuDisplay<'t, T> {
    /// Start `gpu` on `backing` and wrap it.
    ///
    /// On an error the device is reset before returning, so all memory may
    /// be released (the error is returned even if that reset fails; the
    /// caller then cannot know DMA stopped and must keep the memory).
    ///
    /// # Safety
    ///
    /// As for [`VirtioGpu::start`]; in addition nothing else may hold a Rust
    /// reference into `backing` while the display exists.
    pub unsafe fn start(
        mut gpu: VirtioGpu<'t, T>,
        backing: DmaRegion,
    ) -> Result<Self, (GpuError, bool)> {
        // SAFETY: forwarded from the caller.
        let mode = match unsafe { gpu.start(backing) } {
            Ok(mode) => mode,
            Err(error) => return Err((error, gpu.shutdown().is_ok())),
        };
        // SAFETY: `start` checked the backing is non-null, aligned and long
        // enough for the mode (`choose_mode` keeps the frame inside it).
        match unsafe { ScanoutBuffer::new(backing.virt as *mut u32, backing.len as u64, mode) } {
            Ok(buffer) => Ok(Self { gpu, buffer }),
            Err(_) => Err((GpuError::BadRegion, gpu.shutdown().is_ok())),
        }
    }

    /// Reset the device; see [`VirtioGpu::shutdown`].
    pub fn shutdown(self) -> Result<(), GpuError> {
        self.gpu.shutdown()
    }
}

impl<T: BlkTransport> DisplayDevice for VirtioGpuDisplay<'_, T> {
    fn mode(&self) -> DisplayMode {
        self.buffer.mode()
    }

    fn scanout(&mut self) -> &mut ScanoutBuffer {
        &mut self.buffer
    }

    fn flush(&mut self, damage: Rect) -> Result<(), DisplayError> {
        self.gpu
            .flush(damage)
            .map_err(|_| DisplayError::DeviceFailed)
    }
}

/// Colours of the bars in [`draw_test_picture`], left to right.
pub const TEST_BARS: [u32; 8] = [
    0xFF_FF_FF, 0xFF_FF_00, 0x00_FF_FF, 0x00_FF_00, 0xFF_00_FF, 0xFF_00_00, 0x00_00_FF, 0x10_10_10,
];
/// Background and border colours of [`draw_test_picture`].
pub const TEST_BACKGROUND: u32 = 0x0B_10_2A;
pub const TEST_BORDER: u32 = 0xFF_FF_FF;
/// The small box the second, partial update draws.
pub const TEST_BOX: u32 = 0xFF_A5_00;

/// Draw a test picture and show it: colour bars over a dark background with
/// a white border, flushed as one frame, then a small orange box in the
/// lower right, flushed on its own (the path every later desktop update
/// takes). Returns how many flushes reached the device.
pub fn draw_test_picture<D: DisplayDevice + ?Sized>(display: &mut D) -> Result<u32, DisplayError> {
    let bounds = display.mode().bounds();
    let (width, height) = (bounds.width, bounds.height);
    let screen = display.scanout();
    screen.fill(bounds, TEST_BACKGROUND);
    let bar_width = (width / TEST_BARS.len() as u32).max(1);
    for (i, &colour) in TEST_BARS.iter().enumerate() {
        screen.fill(
            Rect::new(i as u32 * bar_width, 0, bar_width, height * 2 / 3),
            colour,
        );
    }
    let edge = (width.min(height) / 64).max(1);
    screen.fill(Rect::new(0, 0, width, edge), TEST_BORDER);
    screen.fill(
        Rect::new(0, height.saturating_sub(edge), width, edge),
        TEST_BORDER,
    );
    screen.fill(Rect::new(0, 0, edge, height), TEST_BORDER);
    screen.fill(
        Rect::new(width.saturating_sub(edge), 0, edge, height),
        TEST_BORDER,
    );
    display.flush(bounds)?;

    let side = (width.min(height) / 8).max(1);
    let corner = Rect::new(
        width.saturating_sub(side * 2),
        height.saturating_sub(side * 2),
        side,
        side,
    );
    let changed = display.scanout().fill(corner, TEST_BOX);
    display.flush(changed)?;
    Ok(2)
}

#[cfg(test)]
mod tests {
    extern crate std;

    use std::boxed::Box;
    use std::vec;
    use std::vec::Vec;

    use super::*;
    use crate::drivers::display::DamageList;
    use crate::virtio::queue::Descriptor;
    use crate::virtio::transport::VIRTIO_F_VERSION_1;

    /// The resource the simulated device holds.
    struct Resource {
        width: u32,
        height: u32,
        backing: Option<(u64, u32)>,
        /// The device's copy of the pixels (what TRANSFER_TO_HOST_2D fills).
        host: Vec<u32>,
    }

    /// A simulated virtio-gpu device. "Physical" addresses are host pointers.
    struct FakeGpu {
        status: u8,
        features: u64,
        feature_select: u32,
        driver_select: u32,
        driver_features: u64,
        max_queue_size: u16,
        queue_size: u16,
        queue_enable: u16,
        desc: u64,
        driver: u64,
        device: u64,
        last_avail: u16,
        num_scanouts: u32,
        display: Rect,
        display_enabled: bool,
        resource: Option<Resource>,
        scanout_resource: u32,
        /// Rectangles the device was asked to show.
        flushed: Vec<Rect>,
        /// Command types in the order the device saw them.
        log: Vec<u32>,
        stalled: bool,
        /// Answer every command of this type with this response type.
        fail: Option<(u32, u32)>,
    }

    impl FakeGpu {
        fn new(width: u32, height: u32) -> Self {
            Self {
                status: 0,
                features: VIRTIO_F_VERSION_1 | 1, // also offers VIRGL (bit 0)
                feature_select: 0,
                driver_select: 0,
                driver_features: 0,
                max_queue_size: 64,
                queue_size: 0,
                queue_enable: 0,
                desc: 0,
                driver: 0,
                device: 0,
                last_avail: 0,
                num_scanouts: 1,
                display: Rect::new(0, 0, width, height),
                display_enabled: true,
                resource: None,
                scanout_resource: 0,
                flushed: Vec::new(),
                log: Vec::new(),
                stalled: false,
                fail: None,
            }
        }

        fn set64(field: &mut u64, at: u16, base: u16, value: u32) {
            if at == base {
                *field = (*field & !0xFFFF_FFFF) | u64::from(value);
            } else {
                *field = (*field & 0xFFFF_FFFF) | (u64::from(value) << 32);
            }
        }

        /// What the device would show: the host copy of the resource.
        fn shown(&self, x: u32, y: u32) -> u32 {
            let resource = self.resource.as_ref().unwrap();
            resource.host[(y * resource.width + x) as usize]
        }

        /// Handle one command; returns the response type and length.
        fn handle(&mut self, request: &[u8], response: &mut [u8]) -> (u32, usize) {
            let word = |n: usize| u32::from_le_bytes(request[n * 4..n * 4 + 4].try_into().unwrap());
            let kind = word(0);
            self.log.push(kind);
            if let Some((on, answer)) = self.fail
                && on == kind
            {
                return (answer, HEADER_LEN);
            }
            const ERR_UNSPEC: u32 = 0x1200;
            const ERR_INVALID_RESOURCE: u32 = 0x1203;
            const ERR_INVALID_PARAMETER: u32 = 0x1205;
            match kind {
                CMD_GET_DISPLAY_INFO => {
                    assert_eq!(request.len(), HEADER_LEN);
                    let entry = &mut response[HEADER_LEN..HEADER_LEN + 24];
                    for (i, value) in [
                        self.display.x,
                        self.display.y,
                        self.display.width,
                        self.display.height,
                        u32::from(self.display_enabled),
                        0,
                    ]
                    .iter()
                    .enumerate()
                    {
                        entry[i * 4..i * 4 + 4].copy_from_slice(&value.to_le_bytes());
                    }
                    (RESP_OK_DISPLAY_INFO, DISPLAY_INFO_LEN)
                }
                CMD_RESOURCE_CREATE_2D => {
                    assert_eq!(request.len(), 40);
                    assert_eq!(word(7), FORMAT_B8G8R8X8_UNORM);
                    if word(6) == 0 || self.resource.is_some() {
                        return (ERR_INVALID_RESOURCE, HEADER_LEN);
                    }
                    let (width, height) = (word(8), word(9));
                    self.resource = Some(Resource {
                        width,
                        height,
                        backing: None,
                        host: vec![0; (width * height) as usize],
                    });
                    (RESP_OK_NODATA, HEADER_LEN)
                }
                CMD_RESOURCE_ATTACH_BACKING => {
                    assert_eq!(request.len(), 48);
                    assert_eq!(word(6), RESOURCE_ID);
                    assert_eq!(word(7), 1, "one backing entry");
                    let addr = u64::from(word(8)) | (u64::from(word(9)) << 32);
                    let len = word(10);
                    let Some(resource) = self.resource.as_mut() else {
                        return (ERR_INVALID_RESOURCE, HEADER_LEN);
                    };
                    if u64::from(len) < u64::from(resource.width * resource.height * 4) {
                        return (ERR_UNSPEC, HEADER_LEN);
                    }
                    resource.backing = Some((addr, len));
                    (RESP_OK_NODATA, HEADER_LEN)
                }
                CMD_SET_SCANOUT => {
                    assert_eq!(request.len(), 48);
                    let rect = Rect::new(word(6), word(7), word(8), word(9));
                    assert_eq!(word(10), 0, "scanout 0");
                    let Some(resource) = self.resource.as_ref() else {
                        return (ERR_INVALID_RESOURCE, HEADER_LEN);
                    };
                    let bounds = Rect::new(0, 0, resource.width, resource.height);
                    if rect.intersect(&bounds) != rect {
                        return (ERR_INVALID_PARAMETER, HEADER_LEN);
                    }
                    self.scanout_resource = word(11);
                    (RESP_OK_NODATA, HEADER_LEN)
                }
                CMD_TRANSFER_TO_HOST_2D => {
                    assert_eq!(request.len(), 56);
                    let rect = Rect::new(word(6), word(7), word(8), word(9));
                    let start = u64::from(word(10)) | (u64::from(word(11)) << 32);
                    assert_eq!(word(12), RESOURCE_ID);
                    let resource = self.resource.as_mut().unwrap();
                    let (addr, len) = resource.backing.expect("transfer before backing");
                    let bounds = Rect::new(0, 0, resource.width, resource.height);
                    if rect.intersect(&bounds) != rect {
                        return (ERR_INVALID_PARAMETER, HEADER_LEN);
                    }
                    // The spec's rule: rows are `width * 4` bytes apart and
                    // `start` is where the rectangle's first pixel lives.
                    let stride = u64::from(resource.width) * 4;
                    for row in 0..rect.height {
                        let src = start + u64::from(row) * stride;
                        assert!(src + u64::from(rect.width) * 4 <= u64::from(len));
                        for col in 0..rect.width {
                            // SAFETY (test): inside the backing, checked above.
                            let pixel = unsafe {
                                ptr::read_volatile((addr + src + u64::from(col) * 4) as *const u32)
                            };
                            let at = (rect.y + row) * resource.width + rect.x + col;
                            resource.host[at as usize] = pixel;
                        }
                    }
                    (RESP_OK_NODATA, HEADER_LEN)
                }
                CMD_RESOURCE_FLUSH => {
                    assert_eq!(request.len(), 48);
                    assert_eq!(self.scanout_resource, RESOURCE_ID);
                    self.flushed
                        .push(Rect::new(word(6), word(7), word(8), word(9)));
                    (RESP_OK_NODATA, HEADER_LEN)
                }
                other => panic!("unexpected command {other:#x}"),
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
                    let req = d(head);
                    assert_eq!(req.flags & 2, 0, "request must be device-readable");
                    assert_eq!(req.flags & 1, 1, "request must chain to the response");
                    let resp = d(req.next);
                    assert_eq!(resp.flags & 2, 2, "response must be device-writable");
                    assert_eq!(resp.flags & 1, 0, "response ends the chain");
                    let request =
                        core::slice::from_raw_parts(req.addr as *const u8, req.len as usize)
                            .to_vec();
                    let response =
                        core::slice::from_raw_parts_mut(resp.addr as *mut u8, resp.len as usize);
                    let (kind, len) = self.handle(&request, response);
                    response[..4].copy_from_slice(&kind.to_le_bytes());

                    let used = self.device as *mut u16;
                    let used_idx = ptr::read_volatile(used.add(1));
                    let elem = (self.device as *mut u8).add(4 + 8 * (usize::from(used_idx) % size))
                        as *mut [u32; 2];
                    ptr::write_volatile(elem, [u32::from(head), len as u32]);
                    ptr::write_volatile(used.add(1), used_idx.wrapping_add(1));
                }
            }
        }
    }

    impl CommonConfig for FakeGpu {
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
                // Reset: the device forgets its queue, resource and scanout.
                self.status = 0;
                self.driver_features = 0;
                self.queue_size = 0;
                self.queue_enable = 0;
                self.desc = 0;
                self.driver = 0;
                self.device = 0;
                self.last_avail = 0;
                self.resource = None;
                self.scanout_resource = 0;
                return;
            }
            self.status = value;
        }
        fn read16(&mut self, at: u16) -> u16 {
            match at {
                offset::NUM_QUEUES => 2,
                offset::QUEUE_SIZE => self.max_queue_size,
                offset::QUEUE_NOTIFY_OFF => 0,
                _ => panic!("read16 {at:#x}"),
            }
        }
        fn write16(&mut self, at: u16, value: u16) {
            match at {
                offset::QUEUE_SELECT => assert_eq!(value, 0, "only the control queue"),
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

    impl BlkTransport for FakeGpu {
        fn device_read32(&mut self, at: u16) -> Option<u32> {
            match at {
                CONFIG_NUM_SCANOUTS => Some(self.num_scanouts),
                0 | 4 | 12 => Some(0),
                _ => None,
            }
        }
        fn notify(&mut self, notify_off: u16, queue: u16) -> bool {
            assert_eq!(queue, 0);
            if notify_off != 0 {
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

    fn backing(words: &mut [u32]) -> DmaRegion {
        DmaRegion {
            virt: words.as_mut_ptr() as *mut u8,
            phys: words.as_mut_ptr() as u64,
            len: words.len() * 4,
        }
    }

    #[test]
    fn layout_fits_in_one_page_each() {
        const {
            assert!(core::mem::size_of::<SplitQueue<QUEUE_SIZE>>() <= 4096);
            assert!(COMMAND_REGION_LEN <= 4096);
            assert!(REQUEST_OFFSET + REQUEST_MAX <= RESPONSE_OFFSET);
        }
    }

    #[test]
    fn draws_through_the_display_contract() {
        let mut device = FakeGpu::new(64, 48);
        let (mut qpage, mut cpage) = (page(), page());
        let mut pixels = vec![0u32; 64 * 48];
        // SAFETY (test): every region outlives the driver and is used only here.
        let gpu =
            unsafe { VirtioGpu::init(&mut device, region(&mut qpage), region(&mut cpage), 100) }
                .unwrap();
        assert_eq!(gpu.num_scanouts(), 1);
        // SAFETY (test): as above.
        let mut display = unsafe { VirtioGpuDisplay::start(gpu, backing(&mut pixels)) }.unwrap();
        let mode = display.mode();
        assert_eq!((mode.width(), mode.height(), mode.stride()), (64, 48, 64));
        assert_eq!(mode.format(), PixelFormat::Bgrx8);

        let mut damage = DamageList::<4>::new(mode.bounds());
        damage.add(display.scanout().fill(Rect::new(0, 0, 64, 48), 0x10_20_30));
        damage.add(display.scanout().fill(Rect::new(5, 7, 10, 3), 0xFF_80_00));
        damage.flush_to(&mut display).unwrap();
        // A second, partial update only sends its own rectangle.
        let changed = display
            .scanout()
            .fill(Rect::new(60, 40, 20, 20), 0x00_00_FF);
        assert_eq!(changed, Rect::new(60, 40, 4, 8));
        display.flush(changed).unwrap();
        display.flush(Rect::new(100, 100, 5, 5)).unwrap(); // off screen: nothing sent

        let seen = &*display.gpu.transport;
        // Only VERSION_1 was accepted, though the device offered VIRGL.
        assert_eq!(seen.driver_features, VIRTIO_F_VERSION_1);
        assert_eq!(seen.shown(0, 0), 0x10_20_30);
        assert_eq!(seen.shown(5, 7), 0xFF_80_00);
        assert_eq!(seen.shown(14, 9), 0xFF_80_00);
        assert_eq!(seen.shown(15, 9), 0x10_20_30);
        assert_eq!(seen.shown(63, 47), 0x00_00_FF);
        assert_eq!(seen.shown(59, 47), 0x10_20_30);
        assert_eq!(
            seen.flushed.last(),
            Some(&Rect::new(60, 40, 4, 8)),
            "off-screen flush must not reach the device"
        );
        assert_eq!(
            seen.log[..4],
            [
                CMD_GET_DISPLAY_INFO,
                CMD_RESOURCE_CREATE_2D,
                CMD_RESOURCE_ATTACH_BACKING,
                CMD_SET_SCANOUT
            ]
        );
        display.shutdown().unwrap();
        assert_eq!(device.status, 0);
        assert!(device.resource.is_none());
    }

    #[test]
    fn test_picture_reaches_the_device() {
        let mut device = FakeGpu::new(160, 96);
        let (mut qpage, mut cpage) = (page(), page());
        let mut pixels = vec![0u32; 160 * 96];
        // SAFETY (test): as in `draws_through_the_display_contract`.
        let gpu =
            unsafe { VirtioGpu::init(&mut device, region(&mut qpage), region(&mut cpage), 100) }
                .unwrap();
        // SAFETY (test): as above.
        let mut display = unsafe { VirtioGpuDisplay::start(gpu, backing(&mut pixels)) }.unwrap();
        assert_eq!(draw_test_picture(&mut display), Ok(2));
        let seen = &*display.gpu.transport;
        assert_eq!(seen.flushed[0], Rect::new(0, 0, 160, 96));
        assert_eq!(seen.flushed[1], Rect::new(136, 72, 12, 12));
        // Bars (20 pixels wide), border (1 pixel), background, box.
        assert_eq!(seen.shown(10, 30), TEST_BARS[0]);
        assert_eq!(seen.shown(150, 30), TEST_BARS[7]);
        assert_eq!(seen.shown(0, 50), TEST_BORDER);
        assert_eq!(seen.shown(159, 95), TEST_BORDER);
        assert_eq!(seen.shown(50, 80), TEST_BACKGROUND);
        assert_eq!(seen.shown(140, 75), TEST_BOX);
        display.shutdown().unwrap();
    }

    #[test]
    fn picks_a_mode_that_fits_the_backing() {
        // Fits: unchanged.
        assert_eq!(
            choose_mode(Rect::new(0, 0, 640, 480), 640 * 480 * 4),
            Ok((640, 480))
        );
        // A full row fits: keep the width, cut rows.
        assert_eq!(
            choose_mode(Rect::new(0, 0, 640, 480), 640 * 100 * 4),
            Ok((640, 100))
        );
        // Not even a row: shrink both sides; the result always fits.
        let (w, h) = choose_mode(Rect::new(0, 0, 1280, 800), 1000 * 4).unwrap();
        assert!(w as usize * h as usize * 4 <= 4000 && w >= 1 && h >= 1);
        assert_eq!(
            choose_mode(Rect::new(0, 0, 0, 480), 1 << 20),
            Err(GpuError::NoDisplay)
        );
        assert_eq!(
            choose_mode(Rect::new(0, 0, 640, 480), 3),
            Err(GpuError::BackingTooSmall)
        );
        // A real QEMU default (1280x800) in a 1024x768 budget.
        let (w, h) = choose_mode(Rect::new(0, 0, 1280, 800), 1024 * 768 * 4).unwrap();
        assert_eq!(w, 1280);
        assert!(h as usize * 1280 * 4 <= 1024 * 768 * 4);
    }

    #[test]
    fn small_backing_gives_a_smaller_mode_the_device_accepts() {
        let mut device = FakeGpu::new(64, 48);
        let (mut qpage, mut cpage) = (page(), page());
        let mut pixels = vec![0u32; 64 * 20];
        // SAFETY (test): as in `draws_through_the_display_contract`.
        let mut gpu =
            unsafe { VirtioGpu::init(&mut device, region(&mut qpage), region(&mut cpage), 100) }
                .unwrap();
        // SAFETY (test): as above.
        let mode = unsafe { gpu.start(backing(&mut pixels)) }.unwrap();
        assert_eq!((mode.width(), mode.height()), (64, 20));
        gpu.flush(Rect::new(0, 0, 64, 48)).unwrap(); // clipped to 64x20
        assert_eq!(gpu.transport.flushed, [Rect::new(0, 0, 64, 20)]);
        gpu.shutdown().unwrap();
    }

    #[test]
    fn start_with_size_uses_the_callers_mode() {
        // The device prefers 64x48; the desktop draws at 40x30.
        let mut device = FakeGpu::new(64, 48);
        let (mut qpage, mut cpage) = (page(), page());
        let mut pixels = vec![0u32; 40 * 30];
        // SAFETY (test): as in `draws_through_the_display_contract`.
        let mut gpu =
            unsafe { VirtioGpu::init(&mut device, region(&mut qpage), region(&mut cpage), 100) }
                .unwrap();
        // SAFETY (test): as above.
        let mode = unsafe { gpu.start_with_size(backing(&mut pixels), 40, 30) }.unwrap();
        assert_eq!((mode.width(), mode.height(), mode.stride()), (40, 30, 40));
        // No display query: the size came from the caller.
        assert_eq!(
            gpu.transport.log[..3],
            [
                CMD_RESOURCE_CREATE_2D,
                CMD_RESOURCE_ATTACH_BACKING,
                CMD_SET_SCANOUT
            ]
        );
        pixels[5 * 40 + 7] = 0x00_12_34_56;
        gpu.flush(Rect::new(7, 5, 1, 1)).unwrap();
        assert_eq!(gpu.transport.shown(7, 5), 0x00_12_34_56);
        // A second start is refused.
        let mut more = vec![0u32; 40 * 30];
        // SAFETY (test): as above.
        assert_eq!(
            unsafe { gpu.start_with_size(backing(&mut more), 40, 30) },
            Err(GpuError::BadRegion)
        );
        gpu.shutdown().unwrap();
    }

    #[test]
    fn start_with_size_refuses_sizes_that_do_not_fit() {
        let mut device = FakeGpu::new(64, 48);
        let (mut qpage, mut cpage) = (page(), page());
        let mut pixels = vec![0u32; 40 * 30];
        // SAFETY (test): as in `draws_through_the_display_contract`.
        let mut gpu =
            unsafe { VirtioGpu::init(&mut device, region(&mut qpage), region(&mut cpage), 100) }
                .unwrap();
        // SAFETY (test): as above; each call is refused before any command.
        unsafe {
            assert_eq!(
                gpu.start_with_size(backing(&mut pixels), 41, 30),
                Err(GpuError::BackingTooSmall)
            );
            assert_eq!(
                gpu.start_with_size(backing(&mut pixels), 0, 30),
                Err(GpuError::NoDisplay)
            );
            assert_eq!(
                gpu.start_with_size(backing(&mut pixels), MAX_SIDE + 1, 1),
                Err(GpuError::NoDisplay)
            );
        }
        assert!(gpu.transport.log.is_empty());
        gpu.shutdown().unwrap();
    }

    #[test]
    fn device_errors_are_reported() {
        let mut device = FakeGpu::new(32, 32);
        device.fail = Some((CMD_SET_SCANOUT, 0x1205));
        let (mut qpage, mut cpage) = (page(), page());
        let mut pixels = vec![0u32; 32 * 32];
        // SAFETY (test): as above.
        let gpu =
            unsafe { VirtioGpu::init(&mut device, region(&mut qpage), region(&mut cpage), 100) }
                .unwrap();
        // SAFETY (test): as above.
        let result = unsafe { VirtioGpuDisplay::start(gpu, backing(&mut pixels)) };
        assert_eq!(result.err(), Some((GpuError::DeviceResponse(0x1205), true)));
        // The failed start reset the device, so the memory is free to reuse.
        assert_eq!(device.status, 0);
    }

    #[test]
    fn disabled_display_is_refused_before_any_resource() {
        let mut device = FakeGpu::new(32, 32);
        device.display_enabled = false;
        let (mut qpage, mut cpage) = (page(), page());
        let mut pixels = vec![0u32; 32 * 32];
        // SAFETY (test): as above.
        let mut gpu =
            unsafe { VirtioGpu::init(&mut device, region(&mut qpage), region(&mut cpage), 100) }
                .unwrap();
        // SAFETY (test): as above.
        assert_eq!(
            unsafe { gpu.start(backing(&mut pixels)) },
            Err(GpuError::NoDisplay)
        );
        assert_eq!(gpu.transport.log, [CMD_GET_DISPLAY_INFO]);
        assert_eq!(gpu.flush(Rect::new(0, 0, 1, 1)), Err(GpuError::NotStarted));
        gpu.shutdown().unwrap();
    }

    #[test]
    fn a_silent_device_times_out() {
        let mut device = FakeGpu::new(32, 32);
        device.stalled = true;
        let (mut qpage, mut cpage) = (page(), page());
        // SAFETY (test): as above.
        let mut gpu =
            unsafe { VirtioGpu::init(&mut device, region(&mut qpage), region(&mut cpage), 10) }
                .unwrap();
        assert_eq!(gpu.display_info().err(), Some(GpuError::Timeout));
        gpu.shutdown().unwrap();
    }

    #[test]
    fn bad_regions_and_configs_are_refused() {
        let (mut qpage, mut cpage) = (page(), page());
        let mut small = region(&mut cpage);
        small.len = COMMAND_REGION_LEN - 1;
        let mut device = FakeGpu::new(32, 32);
        // SAFETY (test): refused before any memory is touched.
        let result = unsafe { VirtioGpu::init(&mut device, region(&mut qpage), small, 10) };
        assert_eq!(result.err(), Some(GpuError::BadRegion));
        assert_eq!(device.status, 0, "nothing was negotiated");

        for scanouts in [0, 17] {
            let mut device = FakeGpu::new(32, 32);
            device.num_scanouts = scanouts;
            // SAFETY (test): as above.
            let result =
                unsafe { VirtioGpu::init(&mut device, region(&mut qpage), region(&mut cpage), 10) };
            assert_eq!(result.err(), Some(GpuError::DeviceConfigRead));
            assert_eq!(device.status, 0, "a failed init resets the device");
        }

        let mut device = FakeGpu::new(32, 32);
        device.max_queue_size = 4;
        // SAFETY (test): as above.
        let result =
            unsafe { VirtioGpu::init(&mut device, region(&mut qpage), region(&mut cpage), 10) };
        assert_eq!(result.err(), Some(GpuError::QueueTooSmall));
    }
}
