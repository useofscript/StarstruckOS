//! USB core: finding out what a newly reset device is, and keeping HID boot
//! keyboards and mice.
//!
//! Step 2 of `docs/architecture/usb.md`. For one device on a root port: get
//! a slot, give the device an address, read its device and configuration
//! descriptors and its product name, and choose its configuration. A device
//! with a HID boot keyboard or mouse interface is kept; any other device is
//! described for the device list and its slot is given back.

use crate::drivers::xhci_controller::{
    BUFFER_BYTES, BUFFER_OFFSET, Controller, DEVICE_CONTEXT_OFFSET, DEVICE_RING_TRBS,
    EP0_RING_OFFSET, INTERRUPT_RING_OFFSETS, PAGE_SHARED, REPORT_BYTES, REPORT_OFFSETS, Ring,
    SPEED_FULL, SPEED_HIGH, SPEED_LOW, SPEED_SUPER, STORAGE_IN_RING_OFFSET,
    STORAGE_OUT_RING_OFFSET, Setup, TRB_ADDRESS_DEVICE, TRB_CONFIGURE_ENDPOINT,
    TRB_EVALUATE_CONTEXT, UsbError, XhciHardware, delay, read_bytes,
};

pub const NAME_MAX: usize = 32;
/// HID boot interfaces kept per device (a wireless receiver often has a
/// keyboard and a mouse in one device).
pub const MAX_INTERFACES: usize = 2;

// Standard requests and descriptor types.
const REQUEST_GET_DESCRIPTOR: u8 = 6;
const REQUEST_SET_CONFIGURATION: u8 = 9;
// HID class requests.
const HID_SET_IDLE: u8 = 0x0A;
const HID_SET_PROTOCOL: u8 = 0x0B;
const HID_PROTOCOL_BOOT: u16 = 0;
const DESCRIPTOR_DEVICE: u8 = 1;
const DESCRIPTOR_CONFIGURATION: u8 = 2;
const DESCRIPTOR_STRING: u8 = 3;
const DESCRIPTOR_INTERFACE: u8 = 4;
const DESCRIPTOR_ENDPOINT: u8 = 5;
const ENGLISH_US: u16 = 0x0409;

// Interface classes.
pub const CLASS_AUDIO: u8 = 0x01;
pub const CLASS_COMMUNICATIONS: u8 = 0x02;
pub const CLASS_HID: u8 = 0x03;
pub const CLASS_PRINTER: u8 = 0x07;
pub const CLASS_STORAGE: u8 = 0x08;
pub const CLASS_HUB: u8 = 0x09;
pub const CLASS_VIDEO: u8 = 0x0E;
pub const CLASS_WIRELESS: u8 = 0xE0;
pub const HID_SUBCLASS_BOOT: u8 = 1;
pub const HID_PROTOCOL_KEYBOARD: u8 = 1;
pub const HID_PROTOCOL_MOUSE: u8 = 2;
/// Mass storage: SCSI commands over the bulk-only transport (USB sticks).
pub const STORAGE_SUBCLASS_SCSI: u8 = 6;
pub const STORAGE_PROTOCOL_BULK_ONLY: u8 = 0x50;

// What a device is (`UsbDeviceInfo::kind`), shared with C (`usb.h`).
pub const KIND_OTHER: u8 = 0;
pub const KIND_KEYBOARD: u8 = 1;
pub const KIND_MOUSE: u8 = 2;
pub const KIND_KEYBOARD_AND_MOUSE: u8 = 3;
pub const KIND_HUB: u8 = 4;
pub const KIND_STORAGE: u8 = 5;
pub const KIND_INPUT_OTHER: u8 = 6;
pub const KIND_AUDIO: u8 = 7;

/// One HID boot interface and its interrupt IN endpoint.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct BootInterface {
    pub number: u8,
    /// [`HID_PROTOCOL_KEYBOARD`] or [`HID_PROTOCOL_MOUSE`].
    pub protocol: u8,
    /// Endpoint address (bit 7 set: IN).
    pub endpoint: u8,
    pub max_packet: u16,
    /// bInterval as the descriptor gives it.
    pub interval: u8,
}

impl BootInterface {
    /// The endpoint's device context index: 2 x number + 1 for IN.
    pub const fn context_index(&self) -> u8 {
        (self.endpoint & 0x0F) * 2 + 1
    }

    /// Bytes asked for per transfer: one packet, at most the report buffer.
    pub fn transfer_bytes(&self) -> u32 {
        u32::from(self.max_packet.clamp(1, REPORT_BYTES as u16))
    }
}

/// A USB stick's bulk-only mass storage interface and its two endpoints.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct StorageInterface {
    pub number: u8,
    /// Endpoint addresses (bit 7 set: IN).
    pub bulk_in: u8,
    pub bulk_out: u8,
    pub max_packet_in: u16,
    pub max_packet_out: u16,
}

impl StorageInterface {
    /// Device context index of the bulk IN endpoint (2 x number + 1).
    pub const fn in_index(&self) -> u8 {
        (self.bulk_in & 0x0F) * 2 + 1
    }

    /// Device context index of the bulk OUT endpoint (2 x number).
    pub const fn out_index(&self) -> u8 {
        (self.bulk_out & 0x0F) * 2
    }

    const fn complete(&self) -> bool {
        self.bulk_in != 0 && self.bulk_out != 0
    }
}

/// What a configuration descriptor says, as far as this driver cares.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct ConfigSummary {
    pub value: u8,
    pub boot: [BootInterface; MAX_INTERFACES],
    pub boot_count: u8,
    /// The first bulk-only SCSI storage interface with both endpoints.
    pub storage: Option<StorageInterface>,
    /// Class of the first interface (to name devices with no driver).
    pub first_class: u8,
    pub first_subclass: u8,
}

/// Walks a configuration descriptor and its interfaces and endpoints. Only
/// alternate setting 0 counts. Stops at the first malformed descriptor.
pub fn parse_configuration(bytes: &[u8]) -> ConfigSummary {
    let mut summary = ConfigSummary::default();
    let mut current: Option<(u8, u8, u8, u8, u8)> = None; // number, alt, class, sub, protocol
    let mut seen_interface = false;
    let mut storage = StorageInterface::default();
    let mut at = 0usize;
    while at + 2 <= bytes.len() {
        let length = usize::from(bytes[at]);
        if length < 2 || at + length > bytes.len() {
            break;
        }
        let item = &bytes[at..at + length];
        match item[1] {
            DESCRIPTOR_CONFIGURATION if length >= 9 => summary.value = item[5],
            DESCRIPTOR_INTERFACE if length >= 9 => {
                current = Some((item[2], item[3], item[5], item[6], item[7]));
                if !seen_interface {
                    seen_interface = true;
                    summary.first_class = item[5];
                    summary.first_subclass = item[6];
                }
            }
            DESCRIPTOR_ENDPOINT if length >= 7 => {
                let bulk = item[3] & 0x3 == 0x2;
                if let Some((
                    number,
                    0,
                    CLASS_STORAGE,
                    STORAGE_SUBCLASS_SCSI,
                    STORAGE_PROTOCOL_BULK_ONLY,
                )) = current
                    && bulk
                    && summary.storage.is_none()
                    && (storage.bulk_in == 0 && storage.bulk_out == 0 || storage.number == number)
                {
                    let max_packet = u16::from_le_bytes([item[4], item[5]]) & 0x7FF;
                    storage.number = number;
                    if item[2] & 0x80 != 0 && storage.bulk_in == 0 {
                        storage.bulk_in = item[2];
                        storage.max_packet_in = max_packet;
                    } else if item[2] & 0x80 == 0 && storage.bulk_out == 0 {
                        storage.bulk_out = item[2];
                        storage.max_packet_out = max_packet;
                    }
                    if storage.complete() {
                        summary.storage = Some(storage);
                    }
                }
                if let Some((number, 0, CLASS_HID, HID_SUBCLASS_BOOT, protocol)) = current {
                    let is_interrupt_in = item[2] & 0x80 != 0 && item[3] & 0x3 == 0x3;
                    let known = protocol == HID_PROTOCOL_KEYBOARD || protocol == HID_PROTOCOL_MOUSE;
                    let count = usize::from(summary.boot_count);
                    let taken = summary.boot[..count].iter().any(|b| b.number == number);
                    if is_interrupt_in && known && !taken && count < MAX_INTERFACES {
                        summary.boot[count] = BootInterface {
                            number,
                            protocol,
                            endpoint: item[2],
                            max_packet: u16::from_le_bytes([item[4], item[5]]) & 0x7FF,
                            interval: item[6],
                        };
                        summary.boot_count += 1;
                    }
                }
            }
            _ => {}
        }
        at += length;
    }
    summary
}

/// What kind of device this is, from its boot interfaces or classes.
pub fn device_kind(device_class: u8, summary: &ConfigSummary) -> u8 {
    let boot = &summary.boot[..usize::from(summary.boot_count)];
    let keyboard = boot.iter().any(|b| b.protocol == HID_PROTOCOL_KEYBOARD);
    let mouse = boot.iter().any(|b| b.protocol == HID_PROTOCOL_MOUSE);
    match (keyboard, mouse) {
        (true, true) => return KIND_KEYBOARD_AND_MOUSE,
        (true, false) => return KIND_KEYBOARD,
        (false, true) => return KIND_MOUSE,
        _ => {}
    }
    let class = if device_class != 0 {
        device_class
    } else {
        summary.first_class
    };
    match class {
        CLASS_HUB => KIND_HUB,
        CLASS_STORAGE => KIND_STORAGE,
        CLASS_HID => KIND_INPUT_OTHER,
        CLASS_AUDIO => KIND_AUDIO,
        _ => KIND_OTHER,
    }
}

/// A built-in name for when the device gives none.
pub fn kind_name(kind: u8, class: u8) -> &'static str {
    match kind {
        KIND_KEYBOARD => "USB KEYBOARD",
        KIND_MOUSE => "USB MOUSE",
        KIND_KEYBOARD_AND_MOUSE => "USB KEYBOARD AND MOUSE",
        KIND_HUB => "USB HUB",
        KIND_STORAGE => "USB STORAGE DEVICE",
        KIND_INPUT_OTHER => "USB INPUT DEVICE",
        KIND_AUDIO => "USB AUDIO DEVICE",
        _ => match class {
            CLASS_COMMUNICATIONS => "USB NETWORK DEVICE",
            CLASS_PRINTER => "USB PRINTER",
            CLASS_VIDEO => "USB CAMERA",
            CLASS_WIRELESS => "USB BLUETOOTH ADAPTER",
            _ => "USB DEVICE",
        },
    }
}

/// Copies a UTF-16LE string descriptor's text as plain uppercase ASCII
/// (anything else becomes `?`), trimmed, NUL-terminated. Returns its length.
pub fn string_to_name(descriptor: &[u8], name: &mut [u8; NAME_MAX]) -> usize {
    name.fill(0);
    if descriptor.len() < 2 || descriptor[1] != DESCRIPTOR_STRING {
        return 0;
    }
    let length = usize::from(descriptor[0]).min(descriptor.len());
    let mut written = 0;
    let (units, _) = descriptor[2..length].as_chunks::<2>();
    for unit in units {
        if written == NAME_MAX - 1 {
            break;
        }
        let code = u16::from_le_bytes([unit[0], unit[1]]);
        let byte = match code {
            0x20..=0x7E => (code as u8).to_ascii_uppercase(),
            _ => b'?',
        };
        if byte == b' ' && written == 0 {
            continue;
        }
        name[written] = byte;
        written += 1;
    }
    while written > 0 && name[written - 1] == b' ' {
        written -= 1;
        name[written] = 0;
    }
    written
}

/// The first endpoint 0 packet size to use, by port speed. Full-speed
/// devices may use 8 to 64; the device descriptor says which.
pub const fn default_max_packet(speed: u8) -> u16 {
    match speed {
        SPEED_LOW | SPEED_FULL => 8,
        SPEED_HIGH => 64,
        _ => 512,
    }
}

/// xHCI endpoint interval (2^n x 125 microseconds) from bInterval.
pub fn interrupt_interval(speed: u8, b_interval: u8) -> u8 {
    match speed {
        SPEED_LOW | SPEED_FULL => {
            // bInterval in milliseconds (1 to 255) = 8 x that in 125 us units.
            let units = u32::from(b_interval.max(1)) * 8;
            (31 - units.leading_zeros()).clamp(3, 10) as u8
        }
        _ => b_interval.clamp(1, 16) - 1,
    }
}

/// A device that was found and described.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct UsbDeviceInfo {
    pub port: u8,
    pub speed: u8,
    pub kind: u8,
    pub vendor_id: u16,
    pub product_id: u16,
    pub class: u8,
    pub name: [u8; NAME_MAX],
}

/// A HID boot device the driver keeps: its slot, its page and its rings.
#[derive(Clone, Copy, Debug)]
pub struct HidDevice {
    pub info: UsbDeviceInfo,
    pub slot: u8,
    pub page: usize,
    pub ep0: Ring,
    pub config: ConfigSummary,
    pub interrupt_rings: [Option<Ring>; MAX_INTERFACES],
}

/// A USB stick the driver keeps (live mode only): its slot, page and the
/// rings of its two bulk endpoints.
#[derive(Clone, Copy, Debug)]
pub struct StorageDevice {
    pub info: UsbDeviceInfo,
    pub slot: u8,
    pub page: usize,
    pub ep0: Ring,
    pub interface: StorageInterface,
    pub bulk_in: Ring,
    pub bulk_out: Ring,
}

/// What enumeration made of one port.
#[derive(Clone, Copy, Debug)]
pub enum Found {
    /// A HID boot device, kept with its slot.
    Hid(HidDevice),
    /// A bulk-only USB stick, configured and kept with its slot.
    Storage(StorageDevice),
    /// Anything else: described, slot given back.
    Other(UsbDeviceInfo),
}

/// Context fields.
const SLOT_ENTRIES_SHIFT: u32 = 27;
const SLOT_SPEED_SHIFT: u32 = 20;
const SLOT_PORT_SHIFT: u32 = 16;
const EP_ERROR_COUNT: u32 = 3 << 1;
const EP_TYPE_SHIFT: u32 = 3;
pub const EP_TYPE_CONTROL: u32 = 4;
pub const EP_TYPE_INTERRUPT_IN: u32 = 7;
pub const EP_TYPE_BULK_OUT: u32 = 2;
pub const EP_TYPE_BULK_IN: u32 = 6;

fn write_slot_context(
    controller: &Controller,
    hw: &mut impl XhciHardware,
    port: u8,
    speed: u8,
    entries: u8,
) {
    let slot = controller.input_context_offset(1);
    hw.mem_write32(
        PAGE_SHARED,
        slot,
        u32::from(entries) << SLOT_ENTRIES_SHIFT | u32::from(speed) << SLOT_SPEED_SHIFT,
    );
    hw.mem_write32(PAGE_SHARED, slot + 4, u32::from(port) << SLOT_PORT_SHIFT);
}

/// Writes endpoint context `dci` into the input context.
#[allow(clippy::too_many_arguments)]
pub fn write_endpoint_context(
    controller: &Controller,
    hw: &mut impl XhciHardware,
    dci: u8,
    kind: u32,
    max_packet: u16,
    interval: u8,
    ring: &Ring,
    average_length: u16,
) {
    let at = controller.input_context_offset(usize::from(dci) + 1);
    let dequeue = ring.dequeue_pointer(hw);
    hw.mem_write32(PAGE_SHARED, at, u32::from(interval) << 16);
    hw.mem_write32(
        PAGE_SHARED,
        at + 4,
        EP_ERROR_COUNT | kind << EP_TYPE_SHIFT | u32::from(max_packet) << 16,
    );
    hw.mem_write32(PAGE_SHARED, at + 8, dequeue as u32);
    hw.mem_write32(PAGE_SHARED, at + 12, (dequeue >> 32) as u32);
    // Average TRB length, and (for periodic endpoints) the most bytes per
    // service interval.
    let payload = if kind == EP_TYPE_INTERRUPT_IN {
        u32::from(max_packet)
    } else {
        0
    };
    hw.mem_write32(
        PAGE_SHARED,
        at + 16,
        u32::from(average_length) | payload << 16,
    );
}

fn set_add_flags(controller: &Controller, hw: &mut impl XhciHardware, flags: u32) {
    let control = controller.input_context_offset(0);
    hw.mem_write32(PAGE_SHARED, control, 0);
    hw.mem_write32(PAGE_SHARED, control + 4, flags);
}

#[allow(clippy::too_many_arguments)]
fn get_descriptor(
    controller: &mut Controller,
    hw: &mut impl XhciHardware,
    slot: u8,
    ep0: &mut Ring,
    kind: u8,
    index: u8,
    language: u16,
    length: u16,
) -> Result<u16, UsbError> {
    controller.control(
        hw,
        slot,
        ep0,
        Setup {
            request_type: 0x80,
            request: REQUEST_GET_DESCRIPTOR,
            value: u16::from(kind) << 8 | u16::from(index),
            index: language,
            length,
        },
    )
}

fn read_product_name(
    controller: &mut Controller,
    hw: &mut impl XhciHardware,
    slot: u8,
    ep0: &mut Ring,
    index: u8,
    name: &mut [u8; NAME_MAX],
) -> bool {
    if index == 0 {
        return false;
    }
    // Ask which languages the device has; use the first (usually English).
    let mut language = ENGLISH_US;
    if let Ok(got) = get_descriptor(controller, hw, slot, ep0, DESCRIPTOR_STRING, 0, 0, 4)
        && got >= 4
    {
        let mut table = [0u8; 4];
        read_bytes(hw, PAGE_SHARED, BUFFER_OFFSET, &mut table);
        language = u16::from_le_bytes([table[2], table[3]]);
    }
    let Ok(got) = get_descriptor(
        controller,
        hw,
        slot,
        ep0,
        DESCRIPTOR_STRING,
        index,
        language,
        2 + 2 * NAME_MAX as u16,
    ) else {
        return false;
    };
    let mut text = [0u8; 2 + 2 * NAME_MAX];
    let got = usize::from(got).min(text.len());
    read_bytes(hw, PAGE_SHARED, BUFFER_OFFSET, &mut text[..got]);
    string_to_name(&text[..got], name) > 0
}

/// A HID class request with no data. A stall (not supported) is fine.
fn hid_request(
    controller: &mut Controller,
    hw: &mut impl XhciHardware,
    slot: u8,
    ep0: &mut Ring,
    request: u8,
    value: u16,
    interface: &BootInterface,
) -> Result<(), UsbError> {
    match controller.control(
        hw,
        slot,
        ep0,
        Setup {
            request_type: 0x21,
            request,
            value,
            index: u16::from(interface.number),
            length: 0,
        },
    ) {
        Ok(_) | Err(UsbError::Stalled) => Ok(()),
        Err(error) => Err(error),
    }
}

/// Finds out what the device on `port` is. `page` is the free device page
/// it may use. On error the slot (if one was taken) is given back.
/// With `keep_storage`, a bulk-only USB stick is configured and kept too.
pub fn enumerate(
    controller: &mut Controller,
    hw: &mut impl XhciHardware,
    port: u8,
    page: usize,
    keep_storage: bool,
) -> Result<Found, UsbError> {
    let speed = controller.reset_port(hw, port)?;
    let slot = controller.enable_slot(hw)?;
    let result = describe(controller, hw, port, speed, slot, page, keep_storage);
    match result {
        Ok(found @ (Found::Hid(_) | Found::Storage(_))) => Ok(found),
        other => {
            let _ = controller.disable_slot(hw, slot);
            other
        }
    }
}

fn describe(
    controller: &mut Controller,
    hw: &mut impl XhciHardware,
    port: u8,
    speed: u8,
    slot: u8,
    page: usize,
    keep_storage: bool,
) -> Result<Found, UsbError> {
    if !matches!(speed, SPEED_FULL | SPEED_LOW | SPEED_HIGH | SPEED_SUPER) {
        return Err(UsbError::BadAnswer);
    }
    // Device context, then the input context for Address Device.
    crate::drivers::xhci_controller::zero(
        hw,
        page,
        DEVICE_CONTEXT_OFFSET,
        EP0_RING_OFFSET - DEVICE_CONTEXT_OFFSET,
    );
    let output = hw.page_physical(page) + DEVICE_CONTEXT_OFFSET as u64;
    controller.set_device_context(hw, slot, output);
    let mut ep0 = Ring::new(hw, page, EP0_RING_OFFSET, DEVICE_RING_TRBS);
    let mut max_packet = default_max_packet(speed);
    controller.clear_input_context(hw);
    set_add_flags(controller, hw, 0b11);
    write_slot_context(controller, hw, port, speed, 1);
    write_endpoint_context(controller, hw, 1, EP_TYPE_CONTROL, max_packet, 0, &ep0, 8);
    controller.context_command(hw, TRB_ADDRESS_DEVICE, slot)?;
    // SET_ADDRESS recovery time.
    delay(hw, 2_000);

    // The first 8 bytes say how big endpoint 0's packets really are.
    let got = get_descriptor(controller, hw, slot, &mut ep0, DESCRIPTOR_DEVICE, 0, 0, 8)?;
    let mut head = [0u8; 8];
    read_bytes(hw, PAGE_SHARED, BUFFER_OFFSET, &mut head);
    if got < 8 || head[1] != DESCRIPTOR_DEVICE {
        return Err(UsbError::BadAnswer);
    }
    let reported = if speed == SPEED_SUPER {
        1u16 << head[7].min(9)
    } else {
        u16::from(head[7])
    };
    if speed == SPEED_FULL && matches!(reported, 8 | 16 | 32 | 64) && reported != max_packet {
        max_packet = reported;
        controller.clear_input_context(hw);
        set_add_flags(controller, hw, 0b10);
        write_endpoint_context(controller, hw, 1, EP_TYPE_CONTROL, max_packet, 0, &ep0, 8);
        controller.context_command(hw, TRB_EVALUATE_CONTEXT, slot)?;
    }

    let got = get_descriptor(controller, hw, slot, &mut ep0, DESCRIPTOR_DEVICE, 0, 0, 18)?;
    let mut device = [0u8; 18];
    read_bytes(hw, PAGE_SHARED, BUFFER_OFFSET, &mut device);
    if got < 18 || device[1] != DESCRIPTOR_DEVICE {
        return Err(UsbError::BadAnswer);
    }
    let device_class = device[4];
    let vendor_id = u16::from_le_bytes([device[8], device[9]]);
    let product_id = u16::from_le_bytes([device[10], device[11]]);
    let product_string = device[15];

    let got = get_descriptor(
        controller,
        hw,
        slot,
        &mut ep0,
        DESCRIPTOR_CONFIGURATION,
        0,
        0,
        9,
    )?;
    let mut head = [0u8; 9];
    read_bytes(hw, PAGE_SHARED, BUFFER_OFFSET, &mut head);
    if got < 9 || head[1] != DESCRIPTOR_CONFIGURATION {
        return Err(UsbError::BadAnswer);
    }
    let total = u16::from_le_bytes([head[2], head[3]]).clamp(9, BUFFER_BYTES as u16);
    let got = get_descriptor(
        controller,
        hw,
        slot,
        &mut ep0,
        DESCRIPTOR_CONFIGURATION,
        0,
        0,
        total,
    )?;
    let mut bytes = [0u8; BUFFER_BYTES];
    let got = usize::from(got).min(BUFFER_BYTES);
    read_bytes(hw, PAGE_SHARED, BUFFER_OFFSET, &mut bytes[..got]);
    let config = parse_configuration(&bytes[..got]);
    let kind = device_kind(device_class, &config);
    let class = if device_class != 0 {
        device_class
    } else {
        config.first_class
    };

    let mut info = UsbDeviceInfo {
        port,
        speed,
        kind,
        vendor_id,
        product_id,
        class,
        name: [0; NAME_MAX],
    };
    if !read_product_name(
        controller,
        hw,
        slot,
        &mut ep0,
        product_string,
        &mut info.name,
    ) {
        let fallback = kind_name(kind, class).as_bytes();
        info.name[..fallback.len()].copy_from_slice(fallback);
    }
    if config.boot_count == 0 {
        if let (true, Some(interface)) = (keep_storage, config.storage) {
            return configure_storage(controller, hw, slot, page, ep0, info, config, interface);
        }
        return Ok(Found::Other(info));
    }

    controller.control(
        hw,
        slot,
        &mut ep0,
        Setup {
            request_type: 0x00,
            request: REQUEST_SET_CONFIGURATION,
            value: u16::from(config.value),
            index: 0,
            length: 0,
        },
    )?;
    // One interrupt endpoint per boot interface, all in one command.
    let boot = &config.boot[..usize::from(config.boot_count)];
    let mut interrupt_rings = [None; MAX_INTERFACES];
    controller.clear_input_context(hw);
    let mut flags = 1u32;
    let mut entries = 1u8;
    for (index, interface) in boot.iter().enumerate() {
        let ring = Ring::new(hw, page, INTERRUPT_RING_OFFSETS[index], DEVICE_RING_TRBS);
        crate::drivers::xhci_controller::zero(hw, page, REPORT_OFFSETS[index], REPORT_BYTES);
        let dci = interface.context_index();
        flags |= 1 << dci;
        entries = entries.max(dci);
        write_endpoint_context(
            controller,
            hw,
            dci,
            EP_TYPE_INTERRUPT_IN,
            interface.max_packet.max(1),
            interrupt_interval(speed, interface.interval),
            &ring,
            interface.transfer_bytes() as u16,
        );
        interrupt_rings[index] = Some(ring);
    }
    set_add_flags(controller, hw, flags);
    write_slot_context(controller, hw, port, speed, entries);
    controller.context_command(hw, TRB_CONFIGURE_ENDPOINT, slot)?;

    for interface in boot {
        // Boot protocol: the fixed report layout this driver reads. A stall
        // means the device has no other protocol to leave.
        hid_request(
            controller,
            hw,
            slot,
            &mut ep0,
            HID_SET_PROTOCOL,
            HID_PROTOCOL_BOOT,
            interface,
        )?;
        if interface.protocol == HID_PROTOCOL_KEYBOARD {
            // Report only on changes, not every few milliseconds.
            hid_request(controller, hw, slot, &mut ep0, HID_SET_IDLE, 0, interface)?;
        }
    }
    Ok(Found::Hid(HidDevice {
        info,
        slot,
        page,
        ep0,
        config,
        interrupt_rings,
    }))
}

/// Chooses the stick's configuration and sets up its two bulk endpoints.
#[allow(clippy::too_many_arguments)]
fn configure_storage(
    controller: &mut Controller,
    hw: &mut impl XhciHardware,
    slot: u8,
    page: usize,
    mut ep0: Ring,
    info: UsbDeviceInfo,
    config: ConfigSummary,
    interface: StorageInterface,
) -> Result<Found, UsbError> {
    controller.control(
        hw,
        slot,
        &mut ep0,
        Setup {
            request_type: 0x00,
            request: REQUEST_SET_CONFIGURATION,
            value: u16::from(config.value),
            index: 0,
            length: 0,
        },
    )?;
    let bulk_in = Ring::new(hw, page, STORAGE_IN_RING_OFFSET, DEVICE_RING_TRBS);
    let bulk_out = Ring::new(hw, page, STORAGE_OUT_RING_OFFSET, DEVICE_RING_TRBS);
    controller.clear_input_context(hw);
    let (in_dci, out_dci) = (interface.in_index(), interface.out_index());
    write_endpoint_context(
        controller,
        hw,
        in_dci,
        EP_TYPE_BULK_IN,
        interface.max_packet_in.max(8),
        0,
        &bulk_in,
        interface.max_packet_in.max(8),
    );
    write_endpoint_context(
        controller,
        hw,
        out_dci,
        EP_TYPE_BULK_OUT,
        interface.max_packet_out.max(8),
        0,
        &bulk_out,
        interface.max_packet_out.max(8),
    );
    set_add_flags(controller, hw, 1 | 1 << in_dci | 1 << out_dci);
    write_slot_context(controller, hw, info.port, info.speed, in_dci.max(out_dci));
    controller.context_command(hw, TRB_CONFIGURE_ENDPOINT, slot)?;
    Ok(Found::Storage(StorageDevice {
        info,
        slot,
        page,
        ep0,
        interface,
        bulk_in,
        bulk_out,
    }))
}
