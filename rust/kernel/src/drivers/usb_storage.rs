//! USB sticks, read-only, for live mode: is this the stick the live session
//! started from?
//!
//! Stage L4 of `docs/architecture/live-image.md`. In live mode the USB host
//! keeps a bulk-only mass storage device (`usb_device::StorageDevice`) and
//! this module talks to it with SCSI commands over the bulk-only transport:
//! a 31-byte command block goes out, the data (if any) comes in, then a
//! 13-byte status. Only three commands are ever sent: TEST UNIT READY, READ
//! CAPACITY (10) and READ (10). There is no write command in this driver at
//! all, so a stick can never be changed by it.
//!
//! It reads one sector: the one holding the ISO volume descriptor at byte
//! 32,768. If the volume name is `STARSTRUCKOS`, the stick holds the live
//! image and becomes the boot medium. After that the USB poll only watches
//! the stick's port: when it is unplugged the kernel is told
//! (`boot_medium.rs`).

use crate::drivers::boot_medium::{PVD_BYTE_OFFSET, PVD_CHECK_BYTES, is_live_image};
use crate::drivers::usb_device::StorageDevice;
use crate::drivers::xhci_controller::{
    CC_SHORT_PACKET, CC_STALL, CC_SUCCESS, Controller, Ring, STORAGE_CBW_OFFSET,
    STORAGE_CSW_OFFSET, STORAGE_DATA_BYTES, STORAGE_DATA_OFFSET, TRANSFER_MICROS, TRB_IOC,
    TRB_NORMAL, TRB_SHORT_OK, TRB_TRANSFER_EVENT, UsbError, XhciHardware, read_bytes, typed,
};

pub const CBW_SIGNATURE: u32 = 0x4342_5355; // "USBC"
pub const CSW_SIGNATURE: u32 = 0x5342_5355; // "USBS"
pub const CBW_BYTES: u32 = 31;
pub const CSW_BYTES: u32 = 13;
pub const SCSI_TEST_UNIT_READY: u8 = 0x00;
pub const SCSI_READ_CAPACITY_10: u8 = 0x25;
pub const SCSI_READ_10: u8 = 0x28;
/// How often TEST UNIT READY is asked before giving up (a stick may report
/// "just reset" or "becoming ready" first).
pub const READY_TRIES: u32 = 4;

/// Why the stick could not be checked.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum StorageError {
    Usb(UsbError),
    /// The status block was missing, malformed or for another command.
    BadStatus,
    /// The command failed (status 1 or 2).
    CommandFailed,
    /// Sector size this driver cannot read into its one-page buffer.
    BlockSize,
}

impl From<UsbError> for StorageError {
    fn from(error: UsbError) -> Self {
        Self::Usb(error)
    }
}

fn write_bytes(hw: &mut impl XhciHardware, page: usize, offset: usize, bytes: &[u8]) {
    for (index, chunk) in bytes.chunks(4).enumerate() {
        let mut word = [0u8; 4];
        word[..chunk.len()].copy_from_slice(chunk);
        hw.mem_write32(page, offset + index * 4, u32::from_le_bytes(word));
    }
}

/// One bulk transfer of `length` bytes to or from `offset` in the stick's
/// page. Returns the bytes moved.
#[allow(clippy::too_many_arguments)]
fn bulk(
    controller: &mut Controller,
    hw: &mut impl XhciHardware,
    slot: u8,
    page: usize,
    ring: &mut Ring,
    dci: u8,
    offset: usize,
    length: u32,
) -> Result<u32, UsbError> {
    let buffer = hw.page_physical(page) + offset as u64;
    let address = ring.push(
        hw,
        [
            buffer as u32,
            (buffer >> 32) as u32,
            length,
            typed(TRB_NORMAL) | TRB_IOC | TRB_SHORT_OK,
        ],
    );
    controller.ring_doorbell(hw, slot, dci);
    let event = controller
        .wait_event(hw, TRANSFER_MICROS, |event| {
            event.kind == TRB_TRANSFER_EVENT
                && event.slot == slot
                && event.endpoint == dci
                && event.pointer == address
        })
        .ok_or(UsbError::Timeout)?;
    match event.code {
        CC_SUCCESS | CC_SHORT_PACKET => Ok(length.saturating_sub(event.residual.min(length))),
        CC_STALL => {
            let _ = controller.recover_endpoint(hw, slot, dci, ring);
            Err(UsbError::Stalled)
        }
        code => Err(UsbError::Code(code)),
    }
}

/// Sends one SCSI command (`cdb`, at most 16 bytes) that reads `data_in`
/// bytes (0 for none) into the data buffer. Returns the data bytes moved.
pub fn command(
    controller: &mut Controller,
    hw: &mut impl XhciHardware,
    device: &mut StorageDevice,
    tag: u32,
    cdb: &[u8],
    data_in: u32,
) -> Result<u32, StorageError> {
    let data_in = data_in.min(STORAGE_DATA_BYTES as u32);
    let mut block = [0u8; 32];
    block[0..4].copy_from_slice(&CBW_SIGNATURE.to_le_bytes());
    block[4..8].copy_from_slice(&tag.to_le_bytes());
    block[8..12].copy_from_slice(&data_in.to_le_bytes());
    block[12] = if data_in != 0 { 0x80 } else { 0 };
    block[13] = 0; // LUN 0
    let length = cdb.len().min(16);
    block[14] = length as u8;
    block[15..15 + length].copy_from_slice(&cdb[..length]);
    let (slot, page) = (device.slot, device.page);
    let (in_dci, out_dci) = (device.interface.in_index(), device.interface.out_index());
    write_bytes(hw, page, STORAGE_CBW_OFFSET, &block);
    bulk(
        controller,
        hw,
        slot,
        page,
        &mut device.bulk_out,
        out_dci,
        STORAGE_CBW_OFFSET,
        CBW_BYTES,
    )?;
    let mut moved = 0;
    if data_in != 0 {
        moved = bulk(
            controller,
            hw,
            slot,
            page,
            &mut device.bulk_in,
            in_dci,
            STORAGE_DATA_OFFSET,
            data_in,
        )?;
    }
    write_bytes(hw, page, STORAGE_CSW_OFFSET, &[0u8; 16]);
    let got = bulk(
        controller,
        hw,
        slot,
        page,
        &mut device.bulk_in,
        in_dci,
        STORAGE_CSW_OFFSET,
        CSW_BYTES,
    )?;
    let mut status = [0u8; 16];
    read_bytes(hw, page, STORAGE_CSW_OFFSET, &mut status);
    let signature = u32::from_le_bytes([status[0], status[1], status[2], status[3]]);
    let echoed = u32::from_le_bytes([status[4], status[5], status[6], status[7]]);
    if got != CSW_BYTES || signature != CSW_SIGNATURE || echoed != tag {
        return Err(StorageError::BadStatus);
    }
    if status[12] != 0 {
        return Err(StorageError::CommandFailed);
    }
    Ok(moved)
}

/// Reads the stick's sector size, then the sector holding the ISO volume
/// descriptor, and says whether it is the StarstruckOS live image.
pub fn holds_live_image(
    controller: &mut Controller,
    hw: &mut impl XhciHardware,
    device: &mut StorageDevice,
) -> Result<bool, StorageError> {
    let mut tag = 1u32;
    let mut ready = false;
    for _ in 0..READY_TRIES {
        tag += 1;
        match command(controller, hw, device, tag, &[SCSI_TEST_UNIT_READY; 6], 0) {
            Ok(_) => {
                ready = true;
                break;
            }
            Err(StorageError::CommandFailed) => continue,
            Err(error) => return Err(error),
        }
    }
    if !ready {
        return Err(StorageError::CommandFailed);
    }
    tag += 1;
    let mut cdb = [0u8; 10];
    cdb[0] = SCSI_READ_CAPACITY_10;
    if command(controller, hw, device, tag, &cdb, 8)? != 8 {
        return Err(StorageError::BadStatus);
    }
    let mut capacity = [0u8; 8];
    read_bytes(hw, device.page, STORAGE_DATA_OFFSET, &mut capacity);
    let last_block = u32::from_be_bytes([capacity[0], capacity[1], capacity[2], capacity[3]]);
    let block_size = u32::from_be_bytes([capacity[4], capacity[5], capacity[6], capacity[7]]);
    if !block_size.is_power_of_two() || !(512..=STORAGE_DATA_BYTES as u32).contains(&block_size) {
        return Err(StorageError::BlockSize);
    }
    let lba = (PVD_BYTE_OFFSET / u64::from(block_size)) as u32;
    if lba > last_block {
        return Ok(false);
    }
    tag += 1;
    let mut cdb = [0u8; 10];
    cdb[0] = SCSI_READ_10;
    cdb[2..6].copy_from_slice(&lba.to_be_bytes());
    cdb[7..9].copy_from_slice(&1u16.to_be_bytes());
    if command(controller, hw, device, tag, &cdb, block_size)? != block_size {
        return Err(StorageError::BadStatus);
    }
    let offset_in_block = (PVD_BYTE_OFFSET % u64::from(block_size)) as usize;
    let mut descriptor = [0u8; PVD_CHECK_BYTES];
    read_bytes(
        hw,
        device.page,
        STORAGE_DATA_OFFSET + offset_in_block,
        &mut descriptor,
    );
    Ok(is_live_image(&descriptor))
}
