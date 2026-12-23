//! A small xHCI controller with USB devices, in memory, for host tests.
//!
//! It follows what QEMU's `qemu-xhci` does with the same register writes:
//! it reads the rings from the lent pages when a doorbell is rung, answers
//! commands and control requests at once, writes events into the event
//! ring, and completes an interrupt transfer when a report is waiting.
//! QEMU's own checks are kept, so a test fails where QEMU would refuse:
//! Address Device needs add flags exactly 0b11, Configure Endpoint needs A0
//! and not A1, the event ring must be set up before ERSTBA's high half, and
//! the dequeue pointer must stay inside the event ring.

extern crate std;

use std::collections::VecDeque;
use std::vec;
use std::vec::Vec;

use crate::drivers::xhci_controller::{
    PAGE_BYTES, TRB_ADDRESS_DEVICE, TRB_COMMAND_COMPLETION, TRB_CONFIGURE_ENDPOINT, TRB_CYCLE,
    TRB_DATA, TRB_DISABLE_SLOT, TRB_ENABLE_SLOT, TRB_EVALUATE_CONTEXT, TRB_IOC, TRB_LINK,
    TRB_NORMAL, TRB_PORT_STATUS_CHANGE, TRB_RESET_ENDPOINT, TRB_SET_DEQUEUE, TRB_SETUP,
    TRB_SHORT_OK, TRB_STATUS, TRB_TOGGLE_CYCLE, TRB_TRANSFER_EVENT, XhciHardware, trb_type, typed,
};

pub const CAP_LENGTH: u32 = 0x40;
pub const RUNTIME: u32 = 0x1000;
pub const DOORBELLS: u32 = 0x2000;
pub const WINDOW: u32 = 0x4000;
pub const PAGE_BASE: u64 = 0x7_0000_0000;

const CC_SUCCESS: u32 = 1;
const CC_TRB_ERROR: u32 = 5;
const CC_STALL: u32 = 6;
const CC_SHORT: u32 = 13;
const CC_CONTEXT_STATE: u32 = 19;

/// One device on a root port.
#[derive(Clone, Debug)]
pub struct FakeDevice {
    pub port: u8,
    pub speed: u8,
    pub device: Vec<u8>,
    pub config: Vec<u8>,
    pub product: Option<&'static str>,
    pub stall_set_idle: bool,
    pub stall_everything: bool,
    /// Requests seen: (request type, request, value, index, length).
    pub requests: Vec<(u8, u8, u16, u16, u16)>,
    pub configured: u8,
    pub protocol_boot: Vec<u16>,
    /// Reports waiting per endpoint context index (bulk IN data too).
    pub reports: Vec<(u8, VecDeque<Vec<u8>>)>,
    /// A stick's contents (512-byte sectors); empty for other devices.
    pub disk: Vec<u8>,
    /// SCSI operation codes the stick received, in order.
    pub scsi: Vec<u8>,
    /// How many TEST UNIT READY commands fail first ("not ready").
    pub not_ready: u32,
}

/// QEMU's USB keyboard (usb-kbd): full speed, endpoint 1 IN, 8 bytes.
pub fn qemu_keyboard(port: u8) -> FakeDevice {
    FakeDevice {
        port,
        speed: 1,
        device: vec![
            18, 1, 0x00, 0x02, 0, 0, 0, 8, 0x27, 0x06, 0x01, 0x00, 0, 0, 1, 3, 0, 1,
        ],
        config: vec![
            9, 2, 34, 0, 1, 1, 0, 0xA0, 50, // configuration 1
            9, 4, 0, 0, 1, 3, 1, 1, 0, // interface 0: HID boot keyboard
            9, 0x21, 0x11, 0x01, 0, 1, 0x22, 63, 0, // HID descriptor
            7, 5, 0x81, 3, 8, 0, 10, // endpoint 1 IN, interrupt, 8 bytes, 10 ms
        ],
        product: Some("QEMU USB Keyboard"),
        stall_set_idle: false,
        stall_everything: false,
        requests: Vec::new(),
        configured: 0,
        protocol_boot: Vec::new(),
        reports: Vec::new(),
        disk: Vec::new(),
        scsi: Vec::new(),
        not_ready: 0,
    }
}

/// QEMU's USB mouse (usb-mouse): full speed, endpoint 1 IN, 4 bytes.
pub fn qemu_mouse(port: u8) -> FakeDevice {
    FakeDevice {
        port,
        speed: 1,
        device: vec![
            18, 1, 0x00, 0x02, 0, 0, 0, 8, 0x27, 0x06, 0x01, 0x00, 0, 0, 1, 3, 0, 1,
        ],
        config: vec![
            9, 2, 34, 0, 1, 1, 0, 0xA0, 50, //
            9, 4, 0, 0, 1, 3, 1, 2, 0, // interface 0: HID boot mouse
            9, 0x21, 0x01, 0x00, 0, 1, 0x22, 52, 0, //
            7, 5, 0x81, 3, 4, 0, 10,
        ],
        product: Some("QEMU USB Mouse"),
        stall_set_idle: false,
        stall_everything: false,
        requests: Vec::new(),
        configured: 0,
        protocol_boot: Vec::new(),
        reports: Vec::new(),
        disk: Vec::new(),
        scsi: Vec::new(),
        not_ready: 0,
    }
}

/// A USB stick (mass storage, bulk only, endpoints 0x81 IN and 0x02 OUT)
/// holding `disk` (whole 512-byte sectors).
pub fn usb_stick_with(port: u8, disk: Vec<u8>) -> FakeDevice {
    let mut stick = usb_stick(port);
    stick.disk = disk;
    stick
}

/// The first 72 KiB of an ISO image whose volume name is `name`.
pub fn iso_image(name: &[u8]) -> Vec<u8> {
    let mut image = vec![0u8; 72 * 1024];
    let descriptor = &mut image[32768..34816];
    descriptor[0] = 1;
    descriptor[1..6].copy_from_slice(b"CD001");
    descriptor[6] = 1;
    descriptor[40..72].fill(b' ');
    descriptor[40..40 + name.len()].copy_from_slice(name);
    image
}

/// A USB stick (mass storage, bulk only) with nothing on it.
pub fn usb_stick(port: u8) -> FakeDevice {
    FakeDevice {
        port,
        speed: 3,
        device: vec![
            18, 1, 0x00, 0x02, 0, 0, 0, 64, 0x81, 0x07, 0x81, 0x55, 0, 1, 1, 2, 3, 1,
        ],
        config: vec![
            9, 2, 32, 0, 1, 1, 0, 0x80, 50, //
            9, 4, 0, 0, 2, 8, 6, 0x50, 0, //
            7, 5, 0x81, 2, 0, 2, 0, //
            7, 5, 0x02, 2, 0, 2, 0,
        ],
        product: Some("Ultra USB 3.0"),
        stall_set_idle: false,
        stall_everything: false,
        requests: Vec::new(),
        configured: 0,
        protocol_boot: Vec::new(),
        reports: Vec::new(),
        disk: Vec::new(),
        scsi: Vec::new(),
        not_ready: 0,
    }
}

#[derive(Clone, Copy, Debug, Default)]
struct RingState {
    dequeue: u64,
    cycle: bool,
}

#[derive(Clone, Debug)]
struct Endpoint {
    dci: u8,
    /// Endpoint type from its context (4 control, 2 bulk OUT, 6 bulk IN,
    /// 7 interrupt IN).
    kind: u32,
    ring: RingState,
    max_packet: u16,
    halted: bool,
    /// A Normal TRB waiting for a report: (TRB address, buffer, length, ISP, IOC).
    pending: Option<(u64, u64, u32, bool, bool)>,
}

#[derive(Clone, Debug)]
struct Slot {
    id: u8,
    device: Option<usize>,
    addressed: bool,
    endpoints: Vec<Endpoint>,
    setup: Option<(u8, u8, u16, u16, u16)>,
    data_short: bool,
}

pub struct FakeXhci {
    pub pages: Vec<Vec<u8>>,
    pub devices: Vec<FakeDevice>,
    pub max_ports: u8,
    pub max_slots: u8,
    pub context_bytes: u16,
    pub scratchpads: u32,
    pub bios_owned: bool,
    pub bios_lets_go: bool,
    pub ac64: bool,
    pub stuck_halt: bool,
    pub now: u64,
    pub clock_stopped: bool,
    usbcmd: u32,
    usbsts: u32,
    config: u32,
    dcbaap: u64,
    crcr_low: u32,
    command: RingState,
    iman: u32,
    erstsz: u32,
    erstba_low: u32,
    erdp: u64,
    event_start: u64,
    event_size: u32,
    event_index: u32,
    event_cycle: bool,
    event_ready: bool,
    pub events_written: u32,
    pub legacy: u32,
    pub legacy_control: u32,
    portsc: Vec<u32>,
    slots: Vec<Slot>,
    pub doorbells: u32,
    pub errors: Vec<&'static str>,
}

impl FakeXhci {
    pub fn new(devices: Vec<FakeDevice>) -> Self {
        let max_ports = 8;
        let mut fake = Self {
            pages: vec![vec![0u8; PAGE_BYTES]; 6],
            devices,
            max_ports,
            max_slots: 64,
            context_bytes: 32,
            scratchpads: 0,
            bios_owned: false,
            bios_lets_go: true,
            ac64: true,
            stuck_halt: false,
            now: 0,
            clock_stopped: false,
            usbcmd: 0,
            usbsts: 1, // halted
            config: 0,
            dcbaap: 0,
            crcr_low: 0,
            command: RingState::default(),
            iman: 0,
            erstsz: 0,
            erstba_low: 0,
            erdp: 0,
            event_start: 0,
            event_size: 0,
            event_index: 0,
            event_cycle: true,
            event_ready: false,
            events_written: 0,
            legacy: 0,
            legacy_control: 0xE000_0011,
            portsc: vec![0; usize::from(max_ports)],
            slots: Vec::new(),
            doorbells: 0,
            errors: Vec::new(),
        };
        fake.reset_ports();
        fake
    }

    pub fn with_pages(mut self, pages: usize) -> Self {
        self.pages = vec![vec![0u8; PAGE_BYTES]; pages];
        self
    }

    fn reset_ports(&mut self) {
        for port in 1..=self.max_ports {
            let mut status = 1 << 9; // powered
            if let Some(device) = self.devices.iter().find(|d| d.port == port) {
                status |= 1 | 1 << 17 | u32::from(device.speed) << 10;
                if device.speed == 4 {
                    status |= 1 << 1; // USB 3 ports enable themselves
                }
            }
            self.portsc[usize::from(port - 1)] = status;
        }
    }

    fn page_of(&self, physical: u64) -> Option<(usize, usize)> {
        let page = physical.checked_sub(PAGE_BASE)? as usize / PAGE_BYTES;
        (page < self.pages.len()).then_some((page, (physical as usize) % PAGE_BYTES))
    }

    pub fn read_mem32(&mut self, physical: u64) -> u32 {
        match self.page_of(physical) {
            Some((page, offset)) if offset + 4 <= PAGE_BYTES => {
                u32::from_le_bytes(self.pages[page][offset..offset + 4].try_into().unwrap())
            }
            _ => {
                self.errors.push("controller read outside the lent pages");
                0
            }
        }
    }

    pub fn write_mem32(&mut self, physical: u64, value: u32) {
        match self.page_of(physical) {
            Some((page, offset)) if offset + 4 <= PAGE_BYTES => {
                self.pages[page][offset..offset + 4].copy_from_slice(&value.to_le_bytes());
            }
            _ => self.errors.push("controller wrote outside the lent pages"),
        }
    }

    fn write_mem(&mut self, physical: u64, bytes: &[u8]) {
        for (index, &byte) in bytes.iter().enumerate() {
            match self.page_of(physical + index as u64) {
                Some((page, offset)) => self.pages[page][offset] = byte,
                None => self.errors.push("controller wrote outside the lent pages"),
            }
        }
    }

    fn read_trb(&mut self, address: u64) -> [u32; 4] {
        [
            self.read_mem32(address),
            self.read_mem32(address + 4),
            self.read_mem32(address + 8),
            self.read_mem32(address + 12),
        ]
    }

    /// Next TRB of a ring the driver fills, following link TRBs.
    fn fetch(&mut self, ring: &mut RingState) -> Option<(u64, [u32; 4])> {
        for _ in 0..4 {
            let trb = self.read_trb(ring.dequeue);
            if (trb[3] & TRB_CYCLE != 0) != ring.cycle {
                return None;
            }
            if trb_type(trb[3]) == TRB_LINK {
                if trb[3] & TRB_TOGGLE_CYCLE != 0 {
                    ring.cycle = !ring.cycle;
                }
                ring.dequeue = (u64::from(trb[0]) | u64::from(trb[1]) << 32) & !0xF;
                continue;
            }
            let address = ring.dequeue;
            ring.dequeue += 16;
            return Some((address, trb));
        }
        None
    }

    fn event(&mut self, trb: [u32; 4]) {
        if !self.event_ready {
            self.errors.push("event before the event ring was set up");
            return;
        }
        if self.erdp < self.event_start
            || self.erdp >= self.event_start + 16 * u64::from(self.event_size)
        {
            self.errors.push("ERDP outside the event ring");
            return;
        }
        let next = (self.event_index + 1) % self.event_size;
        if self.event_start + 16 * u64::from(next) == self.erdp & !0xF {
            self.errors.push("event ring full");
            return;
        }
        let address = self.event_start + 16 * u64::from(self.event_index);
        self.write_mem32(address, trb[0]);
        self.write_mem32(address + 4, trb[1]);
        self.write_mem32(address + 8, trb[2]);
        self.write_mem32(
            address + 12,
            (trb[3] & !TRB_CYCLE) | u32::from(self.event_cycle),
        );
        self.event_index = next;
        if next == 0 {
            self.event_cycle = !self.event_cycle;
        }
        self.events_written += 1;
    }

    fn complete_command(&mut self, address: u64, code: u32, slot: u8) {
        self.event([
            address as u32,
            (address >> 32) as u32,
            code << 24,
            typed(TRB_COMMAND_COMPLETION) | u32::from(slot) << 24,
        ]);
    }

    fn transfer_event(&mut self, address: u64, code: u32, residual: u32, slot: u8, dci: u8) {
        self.event([
            address as u32,
            (address >> 32) as u32,
            code << 24 | residual,
            typed(TRB_TRANSFER_EVENT) | u32::from(slot) << 24 | u32::from(dci) << 16,
        ]);
    }

    fn context(&self, base: u64, index: usize) -> u64 {
        base + (index * usize::from(self.context_bytes)) as u64
    }

    fn slot_index(&self, id: u8) -> Option<usize> {
        self.slots.iter().position(|s| s.id == id)
    }

    fn run_commands(&mut self) {
        let mut ring = self.command;
        while let Some((address, trb)) = self.fetch(&mut ring) {
            let slot_id = (trb[3] >> 24) as u8;
            let pointer = u64::from(trb[0]) | u64::from(trb[1]) << 32;
            match trb_type(trb[3]) {
                TRB_ENABLE_SLOT => {
                    let id = (1..=self.max_slots).find(|id| self.slot_index(*id).is_none());
                    match id {
                        Some(id) => {
                            self.slots.push(Slot {
                                id,
                                device: None,
                                addressed: false,
                                endpoints: Vec::new(),
                                setup: None,
                                data_short: false,
                            });
                            self.complete_command(address, CC_SUCCESS, id);
                        }
                        None => self.complete_command(address, 9, 0),
                    }
                }
                TRB_DISABLE_SLOT => match self.slot_index(slot_id) {
                    Some(index) => {
                        self.slots.remove(index);
                        self.complete_command(address, CC_SUCCESS, slot_id);
                    }
                    None => self.complete_command(address, 11, slot_id),
                },
                TRB_ADDRESS_DEVICE => {
                    let code = self.address_device(slot_id, pointer);
                    self.complete_command(address, code, slot_id);
                }
                TRB_EVALUATE_CONTEXT => {
                    let code = self.evaluate(slot_id, pointer);
                    self.complete_command(address, code, slot_id);
                }
                TRB_CONFIGURE_ENDPOINT => {
                    let code = self.configure(slot_id, pointer);
                    self.complete_command(address, code, slot_id);
                }
                TRB_RESET_ENDPOINT => {
                    let dci = ((trb[3] >> 16) & 0x1F) as u8;
                    let code = match self.endpoint_mut(slot_id, dci) {
                        Some(endpoint) if endpoint.halted => {
                            endpoint.halted = false;
                            CC_SUCCESS
                        }
                        Some(_) => CC_CONTEXT_STATE,
                        None => CC_TRB_ERROR,
                    };
                    self.complete_command(address, code, slot_id);
                }
                TRB_SET_DEQUEUE => {
                    let dci = ((trb[3] >> 16) & 0x1F) as u8;
                    let code = match self.endpoint_mut(slot_id, dci) {
                        Some(endpoint) if !endpoint.halted => {
                            endpoint.ring = RingState {
                                dequeue: pointer & !0xF,
                                cycle: pointer & 1 != 0,
                            };
                            endpoint.pending = None;
                            CC_SUCCESS
                        }
                        Some(_) => CC_CONTEXT_STATE,
                        None => CC_TRB_ERROR,
                    };
                    self.complete_command(address, code, slot_id);
                }
                _ => self.complete_command(address, CC_TRB_ERROR, slot_id),
            }
        }
        self.command = ring;
    }

    fn endpoint_mut(&mut self, slot: u8, dci: u8) -> Option<&mut Endpoint> {
        let index = self.slot_index(slot)?;
        self.slots[index]
            .endpoints
            .iter_mut()
            .find(|e| e.dci == dci)
    }

    fn address_device(&mut self, slot_id: u8, input: u64) -> u32 {
        let Some(index) = self.slot_index(slot_id) else {
            return 11;
        };
        let drop = self.read_mem32(input);
        let add = self.read_mem32(input + 4);
        if drop != 0 || add != 0b11 {
            self.errors
                .push("Address Device: input control context not 0/0b11");
            return CC_TRB_ERROR;
        }
        let slot_context = self.context(input, 1);
        let port = (self.read_mem32(slot_context + 4) >> 16) as u8;
        let ep0 = self.context(input, 2);
        let info = self.read_mem32(ep0 + 4);
        let dequeue =
            u64::from(self.read_mem32(ep0 + 8)) | u64::from(self.read_mem32(ep0 + 12)) << 32;
        if (info >> 3) & 7 != 4 {
            self.errors
                .push("Address Device: endpoint 0 is not a control endpoint");
            return CC_TRB_ERROR;
        }
        let output = {
            let entry = self.dcbaap + 8 * u64::from(slot_id);
            u64::from(self.read_mem32(entry)) | u64::from(self.read_mem32(entry + 4)) << 32
        };
        if output == 0 {
            self.errors
                .push("Address Device: no device context in the table");
            return CC_TRB_ERROR;
        }
        let Some(device) = self.devices.iter().position(|d| d.port == port) else {
            return 4; // USB transaction error: nobody there
        };
        let slot = &mut self.slots[index];
        slot.device = Some(device);
        slot.addressed = true;
        slot.endpoints = vec![Endpoint {
            dci: 1,
            kind: 4,
            ring: RingState {
                dequeue: dequeue & !0xF,
                cycle: dequeue & 1 != 0,
            },
            max_packet: (info >> 16) as u16,
            halted: false,
            pending: None,
        }];
        // Slot state "addressed" in the output slot context.
        self.write_mem32(output + 12, 2 << 27 | u32::from(slot_id));
        CC_SUCCESS
    }

    fn evaluate(&mut self, slot_id: u8, input: u64) -> u32 {
        let drop = self.read_mem32(input);
        let add = self.read_mem32(input + 4);
        if drop != 0 || add & !0b11 != 0 {
            self.errors.push("Evaluate Context: bad flags");
            return CC_TRB_ERROR;
        }
        let ep0 = self.context(input, 2);
        let max_packet = (self.read_mem32(ep0 + 4) >> 16) as u16;
        match self.endpoint_mut(slot_id, 1) {
            Some(endpoint) => {
                endpoint.max_packet = max_packet;
                CC_SUCCESS
            }
            None => CC_CONTEXT_STATE,
        }
    }

    fn configure(&mut self, slot_id: u8, input: u64) -> u32 {
        let Some(index) = self.slot_index(slot_id) else {
            return 11;
        };
        let drop = self.read_mem32(input);
        let add = self.read_mem32(input + 4);
        if drop & 0b11 != 0 || add & 0b11 != 0b01 {
            self.errors.push("Configure Endpoint: needs A0 and not A1");
            return CC_TRB_ERROR;
        }
        for dci in 2..32u8 {
            if add & (1 << dci) == 0 {
                continue;
            }
            let at = self.context(input, usize::from(dci) + 1);
            let info = self.read_mem32(at + 4);
            let dequeue =
                u64::from(self.read_mem32(at + 8)) | u64::from(self.read_mem32(at + 12)) << 32;
            let kind = (info >> 3) & 7;
            if !matches!(kind, 2 | 6 | 7) {
                self.errors
                    .push("Configure Endpoint: not a bulk or interrupt IN endpoint");
                return CC_TRB_ERROR;
            }
            if (kind == 6) != (dci % 2 == 1) && kind != 7 {
                self.errors
                    .push("Configure Endpoint: bulk direction does not match the index");
            }
            let interval = (self.read_mem32(at) >> 16) & 0xFF;
            if kind == 7 && !(3..=10).contains(&interval) {
                self.errors
                    .push("Configure Endpoint: full-speed interval out of range");
            }
            self.slots[index].endpoints.retain(|e| e.dci != dci);
            self.slots[index].endpoints.push(Endpoint {
                dci,
                kind,
                ring: RingState {
                    dequeue: dequeue & !0xF,
                    cycle: dequeue & 1 != 0,
                },
                max_packet: (info >> 16) as u16,
                halted: false,
                pending: None,
            });
        }
        CC_SUCCESS
    }

    fn answer(&mut self, slot_index: usize, setup: (u8, u8, u16, u16, u16)) -> Result<Vec<u8>, ()> {
        let device_index = self.slots[slot_index].device.ok_or(())?;
        let device = &mut self.devices[device_index];
        device.requests.push(setup);
        if device.stall_everything {
            return Err(());
        }
        let (request_type, request, value, index, _length) = setup;
        match (request_type, request) {
            (0x80, 6) => match (value >> 8) as u8 {
                1 => Ok(device.device.clone()),
                2 => Ok(device.config.clone()),
                3 if value & 0xFF == 0 => Ok(vec![4, 3, 0x09, 0x04]),
                3 => {
                    let Some(text) = device
                        .product
                        .filter(|_| value & 0xFF == u16::from(device.device[15]))
                    else {
                        return Err(());
                    };
                    let mut bytes = vec![0, 3];
                    for unit in text.encode_utf16() {
                        bytes.extend_from_slice(&unit.to_le_bytes());
                    }
                    bytes[0] = bytes.len() as u8;
                    Ok(bytes)
                }
                _ => Err(()),
            },
            (0x00, 9) => {
                device.configured = value as u8;
                Ok(Vec::new())
            }
            (0x21, 0x0B) => {
                if value == 0 {
                    device.protocol_boot.push(index);
                }
                Ok(Vec::new())
            }
            (0x21, 0x0A) if device.stall_set_idle => Err(()),
            (0x21, 0x0A) => Ok(Vec::new()),
            _ => Err(()),
        }
    }

    fn run_endpoint(&mut self, slot_id: u8, dci: u8) {
        let Some(slot_index) = self.slot_index(slot_id) else {
            self.errors.push("doorbell for a slot that is not enabled");
            return;
        };
        let Some(position) = self.slots[slot_index]
            .endpoints
            .iter()
            .position(|e| e.dci == dci)
        else {
            self.errors
                .push("doorbell for an endpoint that is not configured");
            return;
        };
        if self.slots[slot_index].endpoints[position].halted {
            return;
        }
        let mut ring = self.slots[slot_index].endpoints[position].ring;
        if dci == 1 {
            while let Some((address, trb)) = self.fetch(&mut ring) {
                match trb_type(trb[3]) {
                    TRB_SETUP => {
                        if trb[3] & (1 << 6) == 0 || trb[2] & 0x1FFFF != 8 {
                            self.errors.push("Setup TRB without IDT or length 8");
                        }
                        self.slots[slot_index].setup = Some((
                            trb[0] as u8,
                            (trb[0] >> 8) as u8,
                            (trb[0] >> 16) as u16,
                            trb[1] as u16,
                            (trb[1] >> 16) as u16,
                        ));
                        self.slots[slot_index].data_short = false;
                    }
                    TRB_DATA => {
                        let setup = self.slots[slot_index].setup.unwrap();
                        let buffer = u64::from(trb[0]) | u64::from(trb[1]) << 32;
                        let length = trb[2] & 0x1FFFF;
                        match self.answer(slot_index, setup) {
                            Ok(data) => {
                                let sent = data.len().min(length as usize);
                                self.write_mem(buffer, &data[..sent]);
                                if (sent as u32) < length {
                                    self.slots[slot_index].data_short = true;
                                    if trb[3] & TRB_SHORT_OK != 0 {
                                        self.transfer_event(
                                            address,
                                            CC_SHORT,
                                            length - sent as u32,
                                            slot_id,
                                            1,
                                        );
                                    }
                                }
                            }
                            Err(()) => {
                                self.transfer_event(address, CC_STALL, length, slot_id, 1);
                                self.slots[slot_index].endpoints[position].halted = true;
                                self.slots[slot_index].endpoints[position].ring = ring;
                                return;
                            }
                        }
                        self.slots[slot_index].setup = Some((setup.0, 0xFF, 0, 0, 0));
                    }
                    TRB_STATUS => {
                        let setup = self.slots[slot_index].setup.unwrap();
                        if setup.1 != 0xFF {
                            // No data stage: the request happens now.
                            if self.answer(slot_index, setup).is_err() {
                                self.transfer_event(address, CC_STALL, 0, slot_id, 1);
                                self.slots[slot_index].endpoints[position].halted = true;
                                self.slots[slot_index].endpoints[position].ring = ring;
                                return;
                            }
                        }
                        if trb[3] & TRB_IOC != 0 {
                            self.transfer_event(address, CC_SUCCESS, 0, slot_id, 1);
                        }
                    }
                    _ => self.errors.push("unexpected TRB on endpoint 0"),
                }
            }
            self.slots[slot_index].endpoints[position].ring = ring;
            return;
        }
        if self.slots[slot_index].endpoints[position].kind == 2 {
            // Bulk OUT: a stick's command blocks, handled at once.
            while let Some((address, trb)) = self.fetch(&mut ring) {
                let buffer = u64::from(trb[0]) | u64::from(trb[1]) << 32;
                let length = trb[2] & 0x1FFFF;
                let mut block = vec![0u8; length as usize];
                for (index, byte) in block.iter_mut().enumerate() {
                    let word = self.read_mem32((buffer + index as u64) & !3);
                    *byte = (word >> (((buffer as usize + index) & 3) * 8)) as u8;
                }
                self.storage_command(slot_index, &block);
                if trb[3] & TRB_IOC != 0 {
                    self.transfer_event(address, CC_SUCCESS, 0, slot_id, dci);
                }
            }
            self.slots[slot_index].endpoints[position].ring = ring;
            let in_dci = self.slots[slot_index]
                .endpoints
                .iter()
                .find(|e| e.kind == 6)
                .map(|e| e.dci);
            if let Some(in_dci) = in_dci {
                self.deliver(slot_id, in_dci);
            }
            return;
        }
        // Interrupt or bulk IN: take one Normal TRB if none is waiting.
        if self.slots[slot_index].endpoints[position].pending.is_none() {
            if let Some((address, trb)) = self.fetch(&mut ring) {
                if trb_type(trb[3]) != TRB_NORMAL {
                    self.errors.push("unexpected TRB on an interrupt endpoint");
                }
                let buffer = u64::from(trb[0]) | u64::from(trb[1]) << 32;
                self.slots[slot_index].endpoints[position].pending = Some((
                    address,
                    buffer,
                    trb[2] & 0x1FFFF,
                    trb[3] & TRB_SHORT_OK != 0,
                    trb[3] & TRB_IOC != 0,
                ));
            }
            self.slots[slot_index].endpoints[position].ring = ring;
        }
        self.deliver(slot_id, dci);
    }

    /// Completes the waiting transfer on `dci` if a report is queued.
    fn deliver(&mut self, slot_id: u8, dci: u8) {
        let Some(slot_index) = self.slot_index(slot_id) else {
            return;
        };
        let Some(device_index) = self.slots[slot_index].device else {
            return;
        };
        let Some(position) = self.slots[slot_index]
            .endpoints
            .iter()
            .position(|e| e.dci == dci)
        else {
            return;
        };
        let Some((address, buffer, length, short_ok, ioc)) =
            self.slots[slot_index].endpoints[position].pending
        else {
            return;
        };
        let report = self.devices[device_index]
            .reports
            .iter_mut()
            .find(|(d, _)| *d == dci)
            .and_then(|(_, queue)| queue.pop_front());
        let Some(report) = report else {
            return;
        };
        let sent = report.len().min(length as usize);
        self.write_mem(buffer, &report[..sent]);
        self.slots[slot_index].endpoints[position].pending = None;
        let residual = length - sent as u32;
        let code = if residual > 0 { CC_SHORT } else { CC_SUCCESS };
        if ioc || (residual > 0 && short_ok) {
            self.transfer_event(address, code, residual, slot_id, dci);
        }
    }

    /// A stick's bulk-only command block: queues the data (if any) and the
    /// 13-byte status on its bulk IN endpoint.
    fn storage_command(&mut self, slot_index: usize, block: &[u8]) {
        let Some(device_index) = self.slots[slot_index].device else {
            return;
        };
        let Some(in_dci) = self.slots[slot_index]
            .endpoints
            .iter()
            .find(|e| e.kind == 6)
            .map(|e| e.dci)
        else {
            self.errors
                .push("command block before the bulk IN endpoint");
            return;
        };
        if block.len() != 31 || block[0..4] != *b"USBC" {
            self.errors.push("not a 31-byte USBC command block");
            return;
        }
        let tag = [block[4], block[5], block[6], block[7]];
        let wanted = u32::from_le_bytes([block[8], block[9], block[10], block[11]]) as usize;
        let cdb = &block[15..31];
        let device = &mut self.devices[device_index];
        device.scsi.push(cdb[0]);
        let sectors = device.disk.len() / 512;
        let (data, ok): (Vec<u8>, bool) = match cdb[0] {
            0x00 if device.not_ready > 0 => {
                device.not_ready -= 1;
                (Vec::new(), false)
            }
            0x00 => (Vec::new(), true),
            0x25 => {
                let mut answer = ((sectors as u32).saturating_sub(1)).to_be_bytes().to_vec();
                answer.extend_from_slice(&512u32.to_be_bytes());
                (answer, sectors > 0)
            }
            0x28 => {
                let lba = u32::from_be_bytes([cdb[2], cdb[3], cdb[4], cdb[5]]) as usize;
                let count = u16::from_be_bytes([cdb[7], cdb[8]]) as usize;
                if lba + count <= sectors {
                    (device.disk[lba * 512..(lba + count) * 512].to_vec(), true)
                } else {
                    (Vec::new(), false)
                }
            }
            _ => {
                self.errors
                    .push("SCSI command the read-only driver must not send");
                (Vec::new(), false)
            }
        };
        if !data.is_empty() && data.len() != wanted {
            self.errors
                .push("command block length does not match the data");
        }
        let mut status = b"USBS".to_vec();
        status.extend_from_slice(&tag);
        status.extend_from_slice(&((wanted - data.len().min(wanted)) as u32).to_le_bytes());
        status.push(if ok { 0 } else { 1 });
        let queue = match device.reports.iter_mut().find(|(d, _)| *d == in_dci) {
            Some((_, queue)) => queue,
            None => {
                device.reports.push((in_dci, VecDeque::new()));
                &mut device.reports.last_mut().unwrap().1
            }
        };
        if !data.is_empty() {
            queue.push_back(data);
        }
        queue.push_back(status);
    }

    /// The device at `port` is unplugged: the port loses its connection and
    /// the controller posts a port status change event.
    pub fn unplug(&mut self, port: u8) {
        let index = usize::from(port - 1);
        self.portsc[index] = (self.portsc[index] & !(1 | 1 << 1)) | 1 << 17;
        self.event([
            u32::from(port) << 24,
            0,
            CC_SUCCESS << 24,
            typed(TRB_PORT_STATUS_CHANGE),
        ]);
    }

    /// The device at `port` fails its waiting transfer on `dci` (a USB
    /// transaction error); the endpoint halts.
    pub fn fail_transfer(&mut self, port: u8, dci: u8) {
        let device_index = self.devices.iter().position(|d| d.port == port).unwrap();
        let Some(slot_index) = self
            .slots
            .iter()
            .position(|s| s.device == Some(device_index))
        else {
            return;
        };
        let slot = self.slots[slot_index].id;
        let Some(position) = self.slots[slot_index]
            .endpoints
            .iter()
            .position(|e| e.dci == dci)
        else {
            return;
        };
        if let Some((address, _, length, _, _)) =
            self.slots[slot_index].endpoints[position].pending.take()
        {
            self.slots[slot_index].endpoints[position].halted = true;
            self.transfer_event(address, 4, length, slot, dci);
        }
    }

    /// A key press or mouse move on the device at `port` (interrupt IN
    /// endpoint `dci`).
    pub fn send_report(&mut self, port: u8, dci: u8, report: &[u8]) {
        let device_index = self.devices.iter().position(|d| d.port == port).unwrap();
        let device = &mut self.devices[device_index];
        match device.reports.iter_mut().find(|(d, _)| *d == dci) {
            Some((_, queue)) => queue.push_back(report.to_vec()),
            None => device
                .reports
                .push((dci, VecDeque::from([report.to_vec()]))),
        }
        let slot = self
            .slots
            .iter()
            .find(|s| s.device == Some(device_index))
            .map(|s| s.id);
        if let Some(slot) = slot {
            self.deliver(slot, dci);
        }
    }

    pub fn device(&self, port: u8) -> &FakeDevice {
        self.devices.iter().find(|d| d.port == port).unwrap()
    }

    pub fn enabled_slots(&self) -> usize {
        self.slots.len()
    }

    pub fn running(&self) -> bool {
        self.usbsts & 1 == 0
    }

    pub fn pending_transfers(&self) -> usize {
        self.slots
            .iter()
            .flat_map(|s| s.endpoints.iter())
            .filter(|e| e.pending.is_some())
            .count()
    }

    fn reset(&mut self) {
        self.usbcmd = 0;
        self.usbsts = 1;
        self.config = 0;
        self.dcbaap = 0;
        self.crcr_low = 0;
        self.iman = 0;
        self.erstsz = 0;
        self.erstba_low = 0;
        self.erdp = 0;
        self.event_ready = false;
        self.slots.clear();
        self.reset_ports();
    }

    fn read_op(&self, offset: u32) -> u32 {
        match offset {
            0x00 => self.usbcmd,
            0x04 => self.usbsts,
            0x08 => 1, // 4 KiB pages
            0x18 => self.crcr_low & 1,
            0x30 => self.dcbaap as u32,
            0x34 => (self.dcbaap >> 32) as u32,
            0x38 => self.config,
            o if o >= 0x400
                && o < 0x400 + 0x10 * u32::from(self.max_ports)
                && (o - 0x400) % 0x10 == 0 =>
            {
                self.portsc[((o - 0x400) / 0x10) as usize]
            }
            _ => 0,
        }
    }

    fn write_op(&mut self, offset: u32, value: u32) {
        match offset {
            0x00 => {
                if value & 2 != 0 {
                    self.reset();
                    return;
                }
                self.usbcmd = value;
                if value & 1 != 0 {
                    self.usbsts &= !1;
                } else if !self.stuck_halt {
                    self.usbsts |= 1;
                }
            }
            0x04 => self.usbsts &= !(value & 0x041C),
            0x18 => self.crcr_low = value,
            0x1C => {
                self.command = RingState {
                    dequeue: (u64::from(self.crcr_low) & !0x3F) | u64::from(value) << 32,
                    cycle: self.crcr_low & 1 != 0,
                };
                if self.command.dequeue % 64 != 0 {
                    self.errors.push("command ring not 64-byte aligned");
                }
            }
            0x30 => self.dcbaap = (self.dcbaap & !0xFFFF_FFFF) | u64::from(value & !0x3F),
            0x34 => self.dcbaap = (self.dcbaap & 0xFFFF_FFFF) | u64::from(value) << 32,
            0x38 => self.config = value,
            o if o >= 0x400
                && o < 0x400 + 0x10 * u32::from(self.max_ports)
                && (o - 0x400) % 0x10 == 0 =>
            {
                let index = ((o - 0x400) / 0x10) as usize;
                let mut status = self.portsc[index];
                if value & (1 << 1) != 0 {
                    self.errors
                        .push("PORTSC write with PED set (disables the port)");
                    status &= !(1 << 1);
                }
                status &= !(value & (0x7F << 17));
                if value & (1 << 9) != 0 {
                    status |= 1 << 9;
                }
                if value & (1 << 4) != 0 && status & 1 != 0 {
                    status |= 1 << 1 | 1 << 21;
                    // QEMU queues a port status change event.
                    let port = index as u32 + 1;
                    self.event([
                        port << 24,
                        0,
                        CC_SUCCESS << 24,
                        typed(TRB_PORT_STATUS_CHANGE),
                    ]);
                }
                self.portsc[index] = status;
            }
            _ => {}
        }
    }
}

impl XhciHardware for FakeXhci {
    fn read32(&mut self, offset: u32) -> u32 {
        match offset {
            0x00 => 0x0100_0000 | CAP_LENGTH,
            0x04 => u32::from(self.max_ports) << 24 | 16 << 8 | u32::from(self.max_slots),
            0x08 => 0xF | (self.scratchpads & 0x1F) << 27 | (self.scratchpads >> 5) << 21,
            0x10 => {
                let csz = if self.context_bytes == 64 { 1 << 2 } else { 0 };
                // Extended capabilities at 0x80 (dword 0x20): legacy support.
                0x0020_0000 | csz | u32::from(self.ac64)
            }
            0x14 => DOORBELLS,
            0x18 => RUNTIME,
            0x80 => {
                let owned = if self.bios_owned { 1 << 16 } else { 0 };
                self.legacy | owned | 1
            }
            0x84 => self.legacy_control,
            o if o >= CAP_LENGTH && o < RUNTIME => self.read_op(o - CAP_LENGTH),
            o if o == RUNTIME + 0x20 => self.iman,
            o if o == RUNTIME + 0x28 => self.erstsz,
            o if o == RUNTIME + 0x38 => self.erdp as u32,
            o if o == RUNTIME + 0x3C => (self.erdp >> 32) as u32,
            _ => 0,
        }
    }

    fn write32(&mut self, offset: u32, value: u32) {
        match offset {
            0x80 => {
                self.legacy = value & !(1 << 16 | 0xFFFF);
                if value & (1 << 24) != 0 && self.bios_lets_go {
                    self.bios_owned = false;
                }
                if value & (1 << 16) == 0 && !self.bios_lets_go {
                    // The driver forced it.
                    self.bios_owned = false;
                }
            }
            0x84 => self.legacy_control = value & !(0x7 << 29),
            o if o >= CAP_LENGTH && o < RUNTIME => self.write_op(o - CAP_LENGTH, value),
            o if o == RUNTIME + 0x20 => self.iman = value & 2,
            o if o == RUNTIME + 0x28 => self.erstsz = value,
            o if o == RUNTIME + 0x30 => self.erstba_low = value & !0x3F,
            o if o == RUNTIME + 0x34 => {
                if self.erstsz != 1 {
                    self.errors
                        .push("ERSTSZ must be 1 before ERSTBA is written");
                    return;
                }
                let table = u64::from(self.erstba_low) | u64::from(value) << 32;
                let start =
                    u64::from(self.read_mem32(table)) | u64::from(self.read_mem32(table + 4)) << 32;
                let size = self.read_mem32(table + 8) & 0xFFFF;
                if !(16..=4096).contains(&size) {
                    self.errors.push("event ring segment size out of range");
                    return;
                }
                self.event_start = start & !0x3F;
                self.event_size = size;
                self.event_index = 0;
                self.event_cycle = true;
                self.event_ready = true;
            }
            o if o == RUNTIME + 0x38 => {
                self.erdp = (self.erdp & !0xFFFF_FFFF) | u64::from(value & !0xF);
            }
            o if o == RUNTIME + 0x3C => {
                self.erdp = (self.erdp & 0xFFFF_FFFF) | u64::from(value) << 32;
            }
            o if o >= DOORBELLS && o < DOORBELLS + 4 * 256 => {
                self.doorbells += 1;
                let slot = ((o - DOORBELLS) / 4) as u8;
                if self.usbsts & 1 != 0 {
                    self.errors.push("doorbell while halted");
                    return;
                }
                if slot == 0 {
                    self.run_commands();
                } else {
                    self.run_endpoint(slot, (value & 0xFF) as u8);
                }
            }
            _ => {}
        }
    }

    fn window_bytes(&self) -> u32 {
        WINDOW
    }
    fn page_count(&self) -> usize {
        self.pages.len()
    }
    fn page_physical(&self, page: usize) -> u64 {
        PAGE_BASE + (page * PAGE_BYTES) as u64
    }
    fn mem_read32(&mut self, page: usize, offset: usize) -> u32 {
        u32::from_le_bytes(self.pages[page][offset..offset + 4].try_into().unwrap())
    }
    fn mem_write32(&mut self, page: usize, offset: usize, value: u32) {
        self.pages[page][offset..offset + 4].copy_from_slice(&value.to_le_bytes());
    }
    fn now_micros(&mut self) -> u64 {
        if !self.clock_stopped {
            self.now += 10;
        }
        self.now
    }
    fn pause(&mut self) {}
}
