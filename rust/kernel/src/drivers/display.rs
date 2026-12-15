//! Display driver interface.
//!
//! Every display driver (the UEFI GOP framebuffer today, virtio-gpu next,
//! real GPUs much later) is reached through the same small contract, so the
//! desktop draws the same way on all of them:
//!
//! - [`DisplayMode`]: the size, row stride and pixel format of the scanout
//!   buffer, validated once when the driver starts.
//! - [`ScanoutBuffer`]: a bounds-checked view of the pixels the device shows.
//!   Every write is clipped to the mode and uses volatile stores, because the
//!   memory may be device memory.
//! - [`DisplayDevice::flush`]: "this rectangle changed". The GOP framebuffer is
//!   scanned out directly, so flushing it costs nothing; a virtio-gpu driver
//!   copies only that rectangle to the host. Drawers should flush only what
//!   they changed ([`DamageList`] helps), never the whole screen by habit.
//!
//! [`FramebufferInfo`] mirrors `struct starstruck_framebuffer_info` from
//! `boot/include/boot_info.h`, and [`DisplayMode::from_info`] accepts exactly
//! what the bootloader's `starstruck_framebuffer_validate` accepts. Colours
//! are `0x00RRGGBB` everywhere; [`DisplayMode::encode`] converts to the device
//! format with the same rounding as `renderer2d.c`. A C test checks both
//! against the C code through the `starstruck_rust_display_*` exports.
//!
//! Nothing here allocates, and no driver behind this interface sends data
//! anywhere.

use core::mem::{offset_of, size_of};
use core::ptr::NonNull;

/// `STARSTRUCK_PIXEL_FORMAT_RGBX8`: bytes R, G, B, X in memory.
pub const PIXEL_FORMAT_RGBX8: u32 = 1;
/// `STARSTRUCK_PIXEL_FORMAT_BGRX8`: bytes B, G, R, X in memory.
pub const PIXEL_FORMAT_BGRX8: u32 = 2;
/// `STARSTRUCK_PIXEL_FORMAT_BITMASK`: channels given by the four masks.
pub const PIXEL_FORMAT_BITMASK: u32 = 3;

/// Largest width or height accepted, as in the C validator.
pub const MAX_DIMENSION: u32 = 16_384;
/// Largest row stride in pixels, as in the C validator.
pub const MAX_STRIDE: u32 = 32_768;
const PAGE_SIZE: u64 = 4096;
const LOWER_CANONICAL_LIMIT: u64 = 0x0000_8000_0000_0000;
const BYTES_PER_PIXEL: u64 = 4;

/// Mirrors `struct starstruck_framebuffer_info`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct FramebufferInfo {
    pub physical_base: u64,
    pub byte_size: u64,
    pub width: u32,
    pub height: u32,
    pub pixels_per_scanline: u32,
    pub pixel_format: u32,
    pub red_mask: u32,
    pub green_mask: u32,
    pub blue_mask: u32,
    pub reserved_mask: u32,
}

const _: () = {
    assert!(offset_of!(FramebufferInfo, byte_size) == 8);
    assert!(offset_of!(FramebufferInfo, width) == 16);
    assert!(offset_of!(FramebufferInfo, pixel_format) == 28);
    assert!(offset_of!(FramebufferInfo, reserved_mask) == 44);
    assert!(size_of::<FramebufferInfo>() == 48);
};

/// How a pixel's 32 bits hold its colour.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum PixelFormat {
    Rgbx8,
    Bgrx8,
    Bitmask {
        red: u32,
        green: u32,
        blue: u32,
        reserved: u32,
    },
}

/// Why a display operation was refused.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum DisplayError {
    /// The mode description is invalid (see [`DisplayMode::from_info`]).
    InvalidMode,
    /// The mapped memory is null or smaller than the mode needs.
    MappingTooSmall,
    /// The device did not complete a request (bounded wait expired or error).
    DeviceFailed,
}

/// A validated display mode: 32-bit pixels, `stride` pixels per row.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct DisplayMode {
    width: u32,
    height: u32,
    stride: u32,
    format: PixelFormat,
}

impl DisplayMode {
    /// Builds a mode from bootloader framebuffer metadata.
    ///
    /// Accepts exactly what `starstruck_framebuffer_validate` accepts: a
    /// page-aligned, non-zero physical range below the canonical limit,
    /// 1..=16384 pixels each way, a stride of at least the width and at most
    /// 32768, enough bytes for every row, and RGBX8, BGRX8, or a bitmask
    /// format with non-zero, non-overlapping red, green and blue masks.
    pub fn from_info(info: &FramebufferInfo) -> Result<Self, DisplayError> {
        if info.physical_base == 0
            || info.byte_size == 0
            || !info.physical_base.is_multiple_of(PAGE_SIZE)
            || info.width == 0
            || info.height == 0
            || info.width > MAX_DIMENSION
            || info.height > MAX_DIMENSION
            || info.pixels_per_scanline < info.width
            || info.pixels_per_scanline > MAX_STRIDE
            || info.physical_base >= LOWER_CANONICAL_LIMIT
        {
            return Err(DisplayError::InvalidMode);
        }
        let end = info
            .physical_base
            .checked_add(info.byte_size)
            .ok_or(DisplayError::InvalidMode)?;
        if end > LOWER_CANONICAL_LIMIT {
            return Err(DisplayError::InvalidMode);
        }
        let required = u64::from(info.pixels_per_scanline)
            .checked_mul(u64::from(info.height))
            .and_then(|pixels| pixels.checked_mul(BYTES_PER_PIXEL))
            .ok_or(DisplayError::InvalidMode)?;
        if required > info.byte_size {
            return Err(DisplayError::InvalidMode);
        }
        let format = match info.pixel_format {
            PIXEL_FORMAT_RGBX8 => PixelFormat::Rgbx8,
            PIXEL_FORMAT_BGRX8 => PixelFormat::Bgrx8,
            PIXEL_FORMAT_BITMASK => {
                let masks = [
                    info.red_mask,
                    info.green_mask,
                    info.blue_mask,
                    info.reserved_mask,
                ];
                if masks[0] == 0 || masks[1] == 0 || masks[2] == 0 {
                    return Err(DisplayError::InvalidMode);
                }
                for i in 0..masks.len() {
                    for j in i + 1..masks.len() {
                        if masks[i] & masks[j] != 0 {
                            return Err(DisplayError::InvalidMode);
                        }
                    }
                }
                PixelFormat::Bitmask {
                    red: info.red_mask,
                    green: info.green_mask,
                    blue: info.blue_mask,
                    reserved: info.reserved_mask,
                }
            }
            _ => return Err(DisplayError::InvalidMode),
        };
        Ok(Self {
            width: info.width,
            height: info.height,
            stride: info.pixels_per_scanline,
            format,
        })
    }

    /// Builds a mode for a driver-owned buffer (for example virtio-gpu), with
    /// the same size limits as a firmware framebuffer.
    pub fn new(
        width: u32,
        height: u32,
        stride: u32,
        format: PixelFormat,
    ) -> Result<Self, DisplayError> {
        let (pixel_format, red, green, blue, reserved) = match format {
            PixelFormat::Rgbx8 => (PIXEL_FORMAT_RGBX8, 0, 0, 0, 0),
            PixelFormat::Bgrx8 => (PIXEL_FORMAT_BGRX8, 0, 0, 0, 0),
            PixelFormat::Bitmask {
                red,
                green,
                blue,
                reserved,
            } => (PIXEL_FORMAT_BITMASK, red, green, blue, reserved),
        };
        let byte_size = u64::from(stride) * u64::from(height) * BYTES_PER_PIXEL;
        Self::from_info(&FramebufferInfo {
            // A placeholder page: only the shape is being validated here.
            physical_base: PAGE_SIZE,
            byte_size,
            width,
            height,
            pixels_per_scanline: stride,
            pixel_format,
            red_mask: red,
            green_mask: green,
            blue_mask: blue,
            reserved_mask: reserved,
        })
    }

    pub const fn width(&self) -> u32 {
        self.width
    }

    pub const fn height(&self) -> u32 {
        self.height
    }

    /// Pixels from the start of one row to the start of the next.
    pub const fn stride(&self) -> u32 {
        self.stride
    }

    pub const fn format(&self) -> PixelFormat {
        self.format
    }

    /// Bytes the scanout buffer needs: `stride * height * 4`.
    pub const fn byte_len(&self) -> u64 {
        self.stride as u64 * self.height as u64 * BYTES_PER_PIXEL
    }

    /// The whole visible area.
    pub const fn bounds(&self) -> Rect {
        Rect::new(0, 0, self.width, self.height)
    }

    /// Converts `0x00RRGGBB` to this mode's pixel value.
    pub fn encode(&self, rgb: u32) -> u32 {
        let red = (rgb >> 16) as u8;
        let green = (rgb >> 8) as u8;
        let blue = rgb as u8;
        match self.format {
            PixelFormat::Rgbx8 => u32::from(red) | u32::from(green) << 8 | u32::from(blue) << 16,
            PixelFormat::Bgrx8 => u32::from(blue) | u32::from(green) << 8 | u32::from(red) << 16,
            PixelFormat::Bitmask {
                red: red_mask,
                green: green_mask,
                blue: blue_mask,
                reserved,
            } => {
                channel_to_mask(red, red_mask)
                    | channel_to_mask(green, green_mask)
                    | channel_to_mask(blue, blue_mask)
                    | reserved
            }
        }
    }

    /// Converts a pixel value in this mode back to `0x00RRGGBB`.
    pub fn decode(&self, pixel: u32) -> u32 {
        let (red, green, blue) = match self.format {
            PixelFormat::Rgbx8 => (pixel as u8, (pixel >> 8) as u8, (pixel >> 16) as u8),
            PixelFormat::Bgrx8 => ((pixel >> 16) as u8, (pixel >> 8) as u8, pixel as u8),
            PixelFormat::Bitmask {
                red, green, blue, ..
            } => (
                channel_from_mask(pixel, red),
                channel_from_mask(pixel, green),
                channel_from_mask(pixel, blue),
            ),
        };
        u32::from(red) << 16 | u32::from(green) << 8 | u32::from(blue)
    }
}

/// Scales an 8-bit channel to the width of `mask` and spreads it over the
/// mask's bits, lowest first. Same arithmetic as `renderer2d.c`.
fn channel_to_mask(value: u8, mask: u32) -> u32 {
    let count = mask.count_ones();
    if count == 0 {
        return 0;
    }
    let maximum = if count == 32 {
        u64::from(u32::MAX)
    } else {
        (1u64 << count) - 1
    };
    let scaled = (u64::from(value) * maximum + 127) / 255;
    let mut packed = 0u32;
    let mut source = 0u32;
    for bit in 0..32 {
        if mask & (1 << bit) != 0 {
            if scaled & (1 << source) != 0 {
                packed |= 1 << bit;
            }
            source += 1;
        }
    }
    packed
}

fn channel_from_mask(pixel: u32, mask: u32) -> u8 {
    let mut value = 0u64;
    let mut target = 0u32;
    for bit in 0..32 {
        if mask & (1 << bit) != 0 {
            if pixel & (1 << bit) != 0 {
                value |= 1 << target;
            }
            target += 1;
        }
    }
    if target == 0 {
        return 0;
    }
    let maximum = if target == 32 {
        u64::from(u32::MAX)
    } else {
        (1u64 << target) - 1
    };
    ((value * 255 + maximum / 2) / maximum) as u8
}

/// A rectangle in pixels. Width or height 0 means empty.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct Rect {
    pub x: u32,
    pub y: u32,
    pub width: u32,
    pub height: u32,
}

impl Rect {
    pub const fn new(x: u32, y: u32, width: u32, height: u32) -> Self {
        Self {
            x,
            y,
            width,
            height,
        }
    }

    pub const fn is_empty(&self) -> bool {
        self.width == 0 || self.height == 0
    }

    // u64 edges: x + width can exceed u32::MAX.
    const fn right(&self) -> u64 {
        self.x as u64 + self.width as u64
    }

    const fn bottom(&self) -> u64 {
        self.y as u64 + self.height as u64
    }

    /// The overlap of two rectangles, or an empty rectangle.
    pub fn intersect(&self, other: &Rect) -> Rect {
        let left = self.x.max(other.x);
        let top = self.y.max(other.y);
        let right = self.right().min(other.right());
        let bottom = self.bottom().min(other.bottom());
        if self.is_empty()
            || other.is_empty()
            || right <= u64::from(left)
            || bottom <= u64::from(top)
        {
            return Rect::default();
        }
        // Both differences fit in u32: each is at most one input's size.
        Rect::new(
            left,
            top,
            (right - u64::from(left)) as u32,
            (bottom - u64::from(top)) as u32,
        )
    }

    /// The smallest rectangle covering both. An empty side is ignored.
    /// Saturates at `u32::MAX` edges rather than wrapping.
    pub fn union(&self, other: &Rect) -> Rect {
        if self.is_empty() {
            return *other;
        }
        if other.is_empty() {
            return *self;
        }
        let left = self.x.min(other.x);
        let top = self.y.min(other.y);
        let right = self.right().max(other.right());
        let bottom = self.bottom().max(other.bottom());
        Rect::new(
            left,
            top,
            (right - u64::from(left)).min(u64::from(u32::MAX)) as u32,
            (bottom - u64::from(top)).min(u64::from(u32::MAX)) as u32,
        )
    }

    /// Pixel count, for deciding whether merging rectangles is worth it.
    pub const fn area(&self) -> u64 {
        self.width as u64 * self.height as u64
    }
}

/// A bounded list of changed rectangles, clipped to the screen.
///
/// Holds at most `N` rectangles. A rectangle that overlaps or touches one
/// already listed is merged with it; when the list is full, the new one is
/// merged with whichever listed rectangle grows least. So the list never
/// allocates and never drops damage, at the cost of sometimes flushing a
/// little more than changed.
#[derive(Clone, Copy, Debug)]
pub struct DamageList<const N: usize> {
    screen: Rect,
    rects: [Rect; N],
    len: usize,
}

impl<const N: usize> DamageList<N> {
    pub const fn new(screen: Rect) -> Self {
        Self {
            screen,
            rects: [Rect::new(0, 0, 0, 0); N],
            len: 0,
        }
    }

    /// Records `rect` as changed. Parts off screen are ignored.
    pub fn add(&mut self, rect: Rect) {
        let mut rect = rect.intersect(&self.screen);
        if rect.is_empty() || N == 0 {
            return;
        }
        // Merge with every listed rectangle it touches, repeating because a
        // merged rectangle can reach further ones.
        let mut i = 0;
        while i < self.len {
            if touches(&self.rects[i], &rect) {
                rect = rect.union(&self.rects[i]);
                self.len -= 1;
                self.rects[i] = self.rects[self.len];
                i = 0;
            } else {
                i += 1;
            }
        }
        if self.len < N {
            self.rects[self.len] = rect;
            self.len += 1;
            return;
        }
        let mut best = 0;
        let mut best_growth = u64::MAX;
        for (index, listed) in self.rects.iter().enumerate() {
            let merged = listed.union(&rect);
            let growth = merged.area() - listed.area();
            if growth < best_growth {
                best = index;
                best_growth = growth;
            }
        }
        self.rects[best] = self.rects[best].union(&rect);
        // The grown rectangle may now touch others; fold them in.
        let grown = self.rects[best];
        self.len -= 1;
        self.rects[best] = self.rects[self.len];
        self.add(grown);
    }

    /// Records the whole screen as changed.
    pub fn add_all(&mut self) {
        self.add(self.screen);
    }

    pub fn as_slice(&self) -> &[Rect] {
        &self.rects[..self.len]
    }

    pub const fn is_empty(&self) -> bool {
        self.len == 0
    }

    pub fn clear(&mut self) {
        self.len = 0;
    }

    /// Flushes every listed rectangle to `device` and clears the list. Stops
    /// at the first error and keeps the rectangles not yet flushed.
    pub fn flush_to<D: DisplayDevice + ?Sized>(
        &mut self,
        device: &mut D,
    ) -> Result<(), DisplayError> {
        while self.len > 0 {
            device.flush(self.rects[self.len - 1])?;
            self.len -= 1;
        }
        Ok(())
    }
}

/// True when the rectangles overlap or share an edge.
fn touches(a: &Rect, b: &Rect) -> bool {
    u64::from(a.x) <= b.right()
        && u64::from(b.x) <= a.right()
        && u64::from(a.y) <= b.bottom()
        && u64::from(b.y) <= a.bottom()
}

/// The pixels a display shows, with bounds-checked, volatile access.
pub struct ScanoutBuffer {
    base: NonNull<u32>,
    mode: DisplayMode,
}

impl ScanoutBuffer {
    /// Wraps mapped scanout memory.
    ///
    /// # Safety
    ///
    /// `base` must point to `mapped_bytes` bytes that stay mapped, writable
    /// and 4-byte aligned for the life of the buffer, and nothing else may
    /// hold a Rust reference to them.
    pub unsafe fn new(
        base: *mut u32,
        mapped_bytes: u64,
        mode: DisplayMode,
    ) -> Result<Self, DisplayError> {
        let base = NonNull::new(base).ok_or(DisplayError::MappingTooSmall)?;
        if !base.as_ptr().is_aligned() || mapped_bytes < mode.byte_len() {
            return Err(DisplayError::MappingTooSmall);
        }
        Ok(Self { base, mode })
    }

    pub const fn mode(&self) -> DisplayMode {
        self.mode
    }

    fn index(&self, x: u32, y: u32) -> Option<usize> {
        if x >= self.mode.width || y >= self.mode.height {
            return None;
        }
        // Fits: stride * height * 4 was checked against the mapping.
        Some(y as usize * self.mode.stride as usize + x as usize)
    }

    /// Writes one `0x00RRGGBB` pixel. Off-screen writes are ignored.
    pub fn put(&mut self, x: u32, y: u32, rgb: u32) {
        if let Some(index) = self.index(x, y) {
            let value = self.mode.encode(rgb);
            // SAFETY: `index` is inside the mapping checked in `new`.
            unsafe { self.base.as_ptr().add(index).write_volatile(value) };
        }
    }

    /// Reads one pixel as `0x00RRGGBB`, or `None` off screen.
    pub fn get(&self, x: u32, y: u32) -> Option<u32> {
        let index = self.index(x, y)?;
        // SAFETY: `index` is inside the mapping checked in `new`.
        let pixel = unsafe { self.base.as_ptr().add(index).read_volatile() };
        Some(self.mode.decode(pixel))
    }

    /// Fills `rect` (clipped to the screen) with one colour and returns the
    /// part actually written, which is what to flush.
    pub fn fill(&mut self, rect: Rect, rgb: u32) -> Rect {
        let clipped = rect.intersect(&self.mode.bounds());
        if clipped.is_empty() {
            return clipped;
        }
        let value = self.mode.encode(rgb);
        for y in clipped.y..clipped.y + clipped.height {
            let row = y as usize * self.mode.stride as usize;
            for x in clipped.x..clipped.x + clipped.width {
                // SAFETY: (x, y) is on screen, so inside the mapping.
                unsafe {
                    self.base
                        .as_ptr()
                        .add(row + x as usize)
                        .write_volatile(value)
                };
            }
        }
        clipped
    }

    /// Copies one row of `0x00RRGGBB` pixels starting at (x, y), clipped to
    /// the screen. Returns the part written.
    pub fn write_row(&mut self, x: u32, y: u32, pixels: &[u32]) -> Rect {
        let len = u32::try_from(pixels.len()).unwrap_or(u32::MAX);
        let clipped = Rect::new(x, y, len, 1).intersect(&self.mode.bounds());
        if clipped.is_empty() {
            return clipped;
        }
        let row = y as usize * self.mode.stride as usize;
        for (offset, &rgb) in pixels[..clipped.width as usize].iter().enumerate() {
            let value = self.mode.encode(rgb);
            // SAFETY: (x + offset, y) is on screen, so inside the mapping.
            unsafe {
                self.base
                    .as_ptr()
                    .add(row + x as usize + offset)
                    .write_volatile(value)
            };
        }
        clipped
    }
}

/// What every display driver provides.
pub trait DisplayDevice {
    /// The current mode.
    fn mode(&self) -> DisplayMode;

    /// The pixels to draw into.
    fn scanout(&mut self) -> &mut ScanoutBuffer;

    /// Tells the device that `damage` changed and should reach the screen.
    /// Off-screen parts are ignored; an empty rectangle does nothing.
    fn flush(&mut self, damage: Rect) -> Result<(), DisplayError>;
}

/// The firmware (UEFI GOP) framebuffer: the fallback that always works.
///
/// The firmware set the mode before handoff and the hardware scans the
/// memory out directly, so `flush` has nothing to send.
pub struct GopDisplay {
    buffer: ScanoutBuffer,
}

impl GopDisplay {
    /// # Safety
    ///
    /// Same as [`ScanoutBuffer::new`]: `pixels` must be the kernel's mapping
    /// of `info.physical_base`, `mapped_bytes` long.
    pub unsafe fn new(
        info: &FramebufferInfo,
        pixels: *mut u32,
        mapped_bytes: u64,
    ) -> Result<Self, DisplayError> {
        let mode = DisplayMode::from_info(info)?;
        // SAFETY: forwarded from the caller.
        let buffer = unsafe { ScanoutBuffer::new(pixels, mapped_bytes, mode)? };
        Ok(Self { buffer })
    }
}

impl DisplayDevice for GopDisplay {
    fn mode(&self) -> DisplayMode {
        self.buffer.mode()
    }

    fn scanout(&mut self) -> &mut ScanoutBuffer {
        &mut self.buffer
    }

    fn flush(&mut self, _damage: Rect) -> Result<(), DisplayError> {
        Ok(())
    }
}

/// C ABI: 1 if `info` describes a valid mode, else 0. Never writes.
///
/// # Safety
///
/// `info` must be null or point to a readable `starstruck_framebuffer_info`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_display_mode_valid(info: *const FramebufferInfo) -> u32 {
    // SAFETY: the caller passes null or a valid pointer.
    match unsafe { info.as_ref() } {
        Some(info) => u32::from(DisplayMode::from_info(info).is_ok()),
        None => 0,
    }
}

/// C ABI: converts `0x00RRGGBB` to `info`'s pixel format. Returns 1 and
/// writes `*pixel_out`, or 0 (and writes nothing) if the mode is invalid.
///
/// # Safety
///
/// `info` must be null or readable; `pixel_out` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_display_encode(
    info: *const FramebufferInfo,
    rgb: u32,
    pixel_out: *mut u32,
) -> u32 {
    // SAFETY: the caller passes null or valid pointers.
    let (Some(info), Some(out)) = (unsafe { info.as_ref() }, unsafe { pixel_out.as_mut() }) else {
        return 0;
    };
    match DisplayMode::from_info(info) {
        Ok(mode) => {
            *out = mode.encode(rgb);
            1
        }
        Err(_) => 0,
    }
}

#[cfg(test)]
mod tests {
    extern crate std;
    use super::*;
    use std::vec;
    use std::vec::Vec;

    fn info(width: u32, height: u32, stride: u32, format: u32) -> FramebufferInfo {
        FramebufferInfo {
            physical_base: 0x8000_0000,
            byte_size: u64::from(stride) * u64::from(height) * 4,
            width,
            height,
            pixels_per_scanline: stride,
            pixel_format: format,
            ..FramebufferInfo::default()
        }
    }

    fn bitmask_565() -> FramebufferInfo {
        FramebufferInfo {
            pixel_format: PIXEL_FORMAT_BITMASK,
            red_mask: 0xF800,
            green_mask: 0x07E0,
            blue_mask: 0x001F,
            ..info(8, 4, 8, PIXEL_FORMAT_BITMASK)
        }
    }

    #[test]
    fn accepts_gop_modes() {
        let mode = DisplayMode::from_info(&info(1280, 800, 1280, PIXEL_FORMAT_BGRX8)).unwrap();
        assert_eq!(
            (mode.width(), mode.height(), mode.stride()),
            (1280, 800, 1280)
        );
        assert_eq!(mode.byte_len(), 1280 * 800 * 4);
        assert!(DisplayMode::from_info(&info(1024, 768, 1088, PIXEL_FORMAT_RGBX8)).is_ok());
        assert!(DisplayMode::from_info(&bitmask_565()).is_ok());
        assert!(DisplayMode::from_info(&info(16384, 1, 32768, PIXEL_FORMAT_RGBX8)).is_ok());
    }

    #[test]
    fn rejects_bad_modes() {
        let good = info(640, 480, 640, PIXEL_FORMAT_BGRX8);
        let cases = [
            FramebufferInfo {
                physical_base: 0,
                ..good
            },
            FramebufferInfo {
                physical_base: 0x1001,
                ..good
            },
            FramebufferInfo {
                byte_size: 0,
                ..good
            },
            FramebufferInfo {
                byte_size: good.byte_size - 4,
                ..good
            },
            FramebufferInfo { width: 0, ..good },
            FramebufferInfo { height: 0, ..good },
            FramebufferInfo {
                width: 16385,
                pixels_per_scanline: 16385,
                byte_size: 16385 * 480 * 4,
                ..good
            },
            FramebufferInfo {
                pixels_per_scanline: 639,
                ..good
            },
            FramebufferInfo {
                pixels_per_scanline: 32769,
                byte_size: 32769 * 480 * 4,
                ..good
            },
            FramebufferInfo {
                physical_base: LOWER_CANONICAL_LIMIT,
                ..good
            },
            FramebufferInfo {
                physical_base: LOWER_CANONICAL_LIMIT - 4096,
                ..good
            },
            FramebufferInfo {
                physical_base: 0x1000,
                byte_size: u64::MAX,
                ..good
            },
            FramebufferInfo {
                pixel_format: 0,
                ..good
            },
            FramebufferInfo {
                pixel_format: 4,
                ..good
            },
            FramebufferInfo {
                pixel_format: PIXEL_FORMAT_BITMASK,
                red_mask: 0xFF,
                green_mask: 0xFF00,
                blue_mask: 0,
                ..good
            },
            FramebufferInfo {
                pixel_format: PIXEL_FORMAT_BITMASK,
                red_mask: 0xFF,
                green_mask: 0x1FF00,
                blue_mask: 0xFF0000,
                ..good
            },
            FramebufferInfo {
                pixel_format: PIXEL_FORMAT_BITMASK,
                red_mask: 0xFF,
                green_mask: 0xFF00,
                blue_mask: 0xFF0000,
                reserved_mask: 0x80,
                ..good
            },
        ];
        for case in cases {
            assert_eq!(
                DisplayMode::from_info(&case),
                Err(DisplayError::InvalidMode),
                "{case:?}"
            );
        }
    }

    #[test]
    fn encodes_like_renderer2d() {
        let bgrx = DisplayMode::from_info(&info(4, 4, 4, PIXEL_FORMAT_BGRX8)).unwrap();
        let rgbx = DisplayMode::from_info(&info(4, 4, 4, PIXEL_FORMAT_RGBX8)).unwrap();
        assert_eq!(bgrx.encode(0x0012_3456), 0x0012_3456);
        assert_eq!(rgbx.encode(0x0012_3456), 0x0056_3412);
        let rgb565 = DisplayMode::from_info(&bitmask_565()).unwrap();
        assert_eq!(rgb565.encode(0x00FF_FFFF), 0xFFFF);
        assert_eq!(rgb565.encode(0x00FF_0000), 0xF800);
        assert_eq!(rgb565.encode(0x0000_0000), 0);
        // 0x80 * 31 / 255 rounds to 16; * 63 / 255 rounds to 32.
        assert_eq!(rgb565.encode(0x0080_8080), (16 << 11) | (32 << 5) | 16);
        let with_reserved = DisplayMode::from_info(&FramebufferInfo {
            reserved_mask: 0xFF00_0000,
            red_mask: 0x00FF_0000,
            green_mask: 0x0000_FF00,
            blue_mask: 0x0000_00FF,
            ..info(4, 4, 4, PIXEL_FORMAT_BITMASK)
        })
        .unwrap();
        assert_eq!(with_reserved.encode(0x0012_3456), 0xFF12_3456);
    }

    #[test]
    fn decode_reverses_encode() {
        for mode in [
            DisplayMode::from_info(&info(4, 4, 4, PIXEL_FORMAT_BGRX8)).unwrap(),
            DisplayMode::from_info(&info(4, 4, 4, PIXEL_FORMAT_RGBX8)).unwrap(),
        ] {
            for rgb in [0, 0x00FF_FFFF, 0x0012_3456, 0x00AB_CDEF] {
                assert_eq!(mode.decode(mode.encode(rgb)), rgb);
            }
        }
        let rgb565 = DisplayMode::from_info(&bitmask_565()).unwrap();
        assert_eq!(rgb565.decode(rgb565.encode(0x00FF_00FF)), 0x00FF_00FF);
    }

    #[test]
    fn new_mode_matches_the_info_rules() {
        assert!(DisplayMode::new(1024, 768, 1024, PixelFormat::Bgrx8).is_ok());
        assert_eq!(
            DisplayMode::new(1024, 768, 1000, PixelFormat::Bgrx8),
            Err(DisplayError::InvalidMode)
        );
        assert_eq!(
            DisplayMode::new(0, 768, 1024, PixelFormat::Rgbx8),
            Err(DisplayError::InvalidMode)
        );
    }

    #[test]
    fn rect_intersect_and_union() {
        let a = Rect::new(10, 10, 20, 20);
        let b = Rect::new(25, 5, 10, 10);
        assert_eq!(a.intersect(&b), Rect::new(25, 10, 5, 5));
        assert_eq!(a.union(&b), Rect::new(10, 5, 25, 25));
        assert!(a.intersect(&Rect::new(30, 30, 5, 5)).is_empty());
        assert_eq!(a.union(&Rect::default()), a);
        let huge = Rect::new(u32::MAX - 1, 0, u32::MAX, 1);
        assert_eq!(
            huge.intersect(&Rect::new(0, 0, u32::MAX, 1)),
            Rect::new(u32::MAX - 1, 0, 1, 1)
        );
        assert_eq!(Rect::new(0, 0, 1, 1).union(&huge).width, u32::MAX);
    }

    #[test]
    fn damage_is_clipped_and_merged() {
        let mut damage = DamageList::<4>::new(Rect::new(0, 0, 100, 100));
        damage.add(Rect::new(90, 90, 50, 50));
        assert_eq!(damage.as_slice(), &[Rect::new(90, 90, 10, 10)]);
        damage.add(Rect::new(200, 200, 5, 5));
        damage.add(Rect::new(0, 0, 0, 5));
        assert_eq!(damage.as_slice().len(), 1);
        // Touching edge merges.
        damage.add(Rect::new(80, 90, 10, 10));
        assert_eq!(damage.as_slice(), &[Rect::new(80, 90, 20, 10)]);
        damage.clear();
        assert!(damage.is_empty());
    }

    #[test]
    fn full_damage_list_merges_without_losing_area() {
        let mut damage = DamageList::<2>::new(Rect::new(0, 0, 1000, 1000));
        let added = [
            Rect::new(0, 0, 10, 10),
            Rect::new(500, 500, 10, 10),
            Rect::new(20, 0, 10, 10),
            Rect::new(900, 0, 5, 5),
        ];
        for rect in added {
            damage.add(rect);
        }
        assert!(damage.as_slice().len() <= 2);
        for rect in added {
            assert!(
                damage
                    .as_slice()
                    .iter()
                    .any(|listed| listed.intersect(&rect) == rect),
                "{rect:?} not covered by {:?}",
                damage.as_slice()
            );
        }
        // Listed rectangles never overlap or touch each other.
        let listed = damage.as_slice();
        for i in 0..listed.len() {
            for j in i + 1..listed.len() {
                assert!(!touches(&listed[i], &listed[j]));
            }
        }
    }

    #[test]
    fn chained_merges_collapse() {
        let mut damage = DamageList::<8>::new(Rect::new(0, 0, 100, 100));
        damage.add(Rect::new(0, 0, 10, 10));
        damage.add(Rect::new(20, 0, 10, 10));
        damage.add(Rect::new(40, 0, 10, 10));
        assert_eq!(damage.as_slice().len(), 3);
        damage.add(Rect::new(5, 0, 40, 1));
        assert_eq!(damage.as_slice(), &[Rect::new(0, 0, 50, 10)]);
    }

    struct Recorder {
        buffer: ScanoutBuffer,
        flushed: Vec<Rect>,
        fail_after: usize,
    }

    impl DisplayDevice for Recorder {
        fn mode(&self) -> DisplayMode {
            self.buffer.mode()
        }
        fn scanout(&mut self) -> &mut ScanoutBuffer {
            &mut self.buffer
        }
        fn flush(&mut self, damage: Rect) -> Result<(), DisplayError> {
            if self.flushed.len() == self.fail_after {
                return Err(DisplayError::DeviceFailed);
            }
            self.flushed.push(damage);
            Ok(())
        }
    }

    #[test]
    fn damage_flush_stops_at_errors_and_keeps_the_rest() {
        let mode = DisplayMode::new(10, 10, 10, PixelFormat::Bgrx8).unwrap();
        let mut memory = vec![0u32; 100];
        let buffer = unsafe { ScanoutBuffer::new(memory.as_mut_ptr(), 400, mode) }.unwrap();
        let mut device = Recorder {
            buffer,
            flushed: Vec::new(),
            fail_after: 1,
        };
        let mut damage = DamageList::<4>::new(mode.bounds());
        damage.add(Rect::new(0, 0, 2, 2));
        damage.add(Rect::new(5, 5, 2, 2));
        assert_eq!(
            damage.flush_to(&mut device),
            Err(DisplayError::DeviceFailed)
        );
        assert_eq!(device.flushed.len(), 1);
        assert_eq!(damage.as_slice().len(), 1);
        device.fail_after = usize::MAX;
        assert_eq!(damage.flush_to(&mut device), Ok(()));
        assert!(damage.is_empty());
        assert_eq!(device.flushed.len(), 2);
    }

    #[test]
    fn scanout_writes_stay_inside_the_screen() {
        // 4x3 visible, stride 6: columns 4 and 5 are padding and must stay 0.
        let mode = DisplayMode::from_info(&info(4, 3, 6, PIXEL_FORMAT_RGBX8)).unwrap();
        let mut memory = vec![0u32; 18];
        let mut buffer = unsafe { ScanoutBuffer::new(memory.as_mut_ptr(), 72, mode) }.unwrap();
        assert_eq!(
            buffer.fill(Rect::new(2, 1, 10, 10), 0x00FF_0000),
            Rect::new(2, 1, 2, 2)
        );
        buffer.put(4, 0, 0x00FF_FFFF);
        buffer.put(0, 3, 0x00FF_FFFF);
        buffer.put(0, 0, 0x0000_00FF);
        assert_eq!(
            buffer.write_row(3, 0, &[0x0000_FF00, 0x0000_FF00]),
            Rect::new(3, 0, 1, 1)
        );
        assert_eq!(buffer.get(0, 0), Some(0x0000_00FF));
        assert_eq!(buffer.get(3, 0), Some(0x0000_FF00));
        assert_eq!(buffer.get(2, 2), Some(0x00FF_0000));
        assert_eq!(buffer.get(4, 0), None);
        let red = 0xFF;
        assert_eq!(
            memory,
            vec![
                0x00FF_0000,
                0,
                0,
                0x0000_FF00,
                0,
                0, //
                0,
                0,
                red,
                red,
                0,
                0, //
                0,
                0,
                red,
                red,
                0,
                0,
            ]
        );
    }

    #[test]
    fn scanout_refuses_small_or_null_mappings() {
        let mode = DisplayMode::new(4, 4, 4, PixelFormat::Bgrx8).unwrap();
        let mut memory = vec![0u32; 16];
        assert!(matches!(
            unsafe { ScanoutBuffer::new(memory.as_mut_ptr(), 63, mode) },
            Err(DisplayError::MappingTooSmall)
        ));
        assert!(matches!(
            unsafe { ScanoutBuffer::new(core::ptr::null_mut(), 64, mode) },
            Err(DisplayError::MappingTooSmall)
        ));
    }

    #[test]
    fn gop_display_draws_and_flushes() {
        let gop = info(8, 2, 8, PIXEL_FORMAT_BGRX8);
        let mut memory = vec![0u32; 16];
        let mut display =
            unsafe { GopDisplay::new(&gop, memory.as_mut_ptr(), gop.byte_size) }.unwrap();
        let changed = display.scanout().fill(Rect::new(0, 0, 2, 2), 0x0012_3456);
        assert_eq!(display.flush(changed), Ok(()));
        assert_eq!(display.mode().width(), 8);
        assert_eq!(memory[9], 0x0012_3456);
    }

    #[test]
    fn c_exports_handle_null_and_invalid_input() {
        let good = info(4, 4, 4, PIXEL_FORMAT_RGBX8);
        let bad = FramebufferInfo {
            pixel_format: 9,
            ..good
        };
        let mut pixel = 7u32;
        unsafe {
            assert_eq!(starstruck_rust_display_mode_valid(&good), 1);
            assert_eq!(starstruck_rust_display_mode_valid(&bad), 0);
            assert_eq!(starstruck_rust_display_mode_valid(core::ptr::null()), 0);
            assert_eq!(
                starstruck_rust_display_encode(&bad, 0x00FF_0000, &mut pixel),
                0
            );
            assert_eq!(pixel, 7);
            assert_eq!(
                starstruck_rust_display_encode(&good, 0x00FF_0000, core::ptr::null_mut()),
                0
            );
            assert_eq!(
                starstruck_rust_display_encode(&good, 0x00FF_0000, &mut pixel),
                1
            );
        }
        assert_eq!(pixel, 0xFF);
    }
}
