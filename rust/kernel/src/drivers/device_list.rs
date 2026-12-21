//! The whole-system device list: every piece of hardware the kernel found,
//! with the driver bound to it and its state, like Windows' Device Manager.
//! Design: `docs/architecture/device-list.md`.
//!
//! Read-only: the list describes hardware, it never changes it. It lives in
//! one fixed-size table (2 KiB) that the kernel owns; nothing in it leaves
//! the machine. The PCI scan adds each function it sees, drivers mark the
//! devices they bound, and devices that are not on PCI (the PS/2 keyboard
//! and mouse, the timer, the interrupt controller, the boot display) are
//! added by name.

use core::ffi::c_int;
use core::mem::size_of;

/// Most devices kept. A typical PC has 20 to 40 PCI functions; the rest are
/// counted in `dropped`.
pub const MAX_DEVICES: usize = 32;
/// Room for a device name and a driver name, NUL included.
pub const NAME_MAX: usize = 32;
pub const DRIVER_MAX: usize = 16;

// What kind of device it is (`DeviceEntry::category`).
pub const CATEGORY_AUDIO: u8 = 0;
pub const CATEGORY_DISPLAY: u8 = 1;
pub const CATEGORY_INPUT: u8 = 2;
pub const CATEGORY_STORAGE: u8 = 3;
pub const CATEGORY_USB: u8 = 4;
pub const CATEGORY_NETWORK: u8 = 5;
pub const CATEGORY_BRIDGE: u8 = 6;
/// Timers, interrupt controllers and other core chips.
pub const CATEGORY_SYSTEM: u8 = 7;
pub const CATEGORY_OTHER: u8 = 8;

// Where it sits (`DeviceEntry::bus_kind`).
pub const BUS_PCI: u8 = 0;
/// Not on PCI: legacy chips and what the firmware handed over.
pub const BUS_BUILT_IN: u8 = 1;
/// On a USB controller's root port: `bus` is the port number, `vendor_id`
/// and `device_id` are the USB ids and `class` is the USB class.
pub const BUS_USB: u8 = 2;

// What its driver is doing (`DeviceEntry::state`).
pub const STATE_NO_DRIVER: u8 = 0;
/// A driver found it and checked it, but it is not in use right now.
pub const STATE_READY: u8 = 1;
pub const STATE_RUNNING: u8 = 2;
/// The driver tried and gave up; the device is not used.
pub const STATE_ERROR: u8 = 3;

/// One device. Shared with C as `struct starstruck_device_entry`
/// (`kernel/x86_64/device_list.h`).
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct DeviceEntry {
    pub category: u8,
    pub bus_kind: u8,
    /// PCI bus, device and function (0 for built-in devices; the root port
    /// number in `bus` for USB devices).
    pub bus: u8,
    pub device: u8,
    pub function: u8,
    /// PCI class, subclass and programming interface.
    pub class: u8,
    pub subclass: u8,
    pub prog_if: u8,
    pub vendor_id: u16,
    pub device_id: u16,
    pub state: u8,
    pub reserved: [u8; 3],
    /// Plain uppercase ASCII, NUL-terminated; empty when no driver is bound.
    pub driver: [u8; DRIVER_MAX],
    /// Plain uppercase ASCII, NUL-terminated.
    pub name: [u8; NAME_MAX],
}

const _: () = assert!(size_of::<DeviceEntry>() == 64);

impl DeviceEntry {
    pub const EMPTY: Self = Self {
        category: CATEGORY_OTHER,
        bus_kind: BUS_PCI,
        bus: 0,
        device: 0,
        function: 0,
        class: 0,
        subclass: 0,
        prog_if: 0,
        vendor_id: 0,
        device_id: 0,
        state: STATE_NO_DRIVER,
        reserved: [0; 3],
        driver: [0; DRIVER_MAX],
        name: [0; NAME_MAX],
    };

    pub fn name_str(&self) -> &str {
        text(&self.name)
    }

    pub fn driver_str(&self) -> &str {
        text(&self.driver)
    }
}

fn text(bytes: &[u8]) -> &str {
    let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
    core::str::from_utf8(&bytes[..end]).unwrap_or("")
}

/// Copies `source` as plain uppercase ASCII, cut to fit with a NUL at the
/// end. Anything else becomes `?`, so the menu's font can draw it.
fn copy_name(target: &mut [u8], source: &[u8]) {
    target.fill(0);
    let room = target.len() - 1;
    for (slot, &byte) in target[..room].iter_mut().zip(source) {
        *slot = match byte.to_ascii_uppercase() {
            b @ 0x20..=0x7E => b,
            _ => b'?',
        };
    }
}

/// The table. Shared with C as `struct starstruck_device_list`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct DeviceList {
    pub count: u32,
    /// Devices seen after the table was full.
    pub dropped: u32,
    pub entries: [DeviceEntry; MAX_DEVICES],
}

const _: () = assert!(size_of::<DeviceList>() == 8 + 64 * MAX_DEVICES);

impl Default for DeviceList {
    fn default() -> Self {
        Self::new()
    }
}

/// Names for devices QEMU and common PCs have, by PCI vendor and device id.
/// Anything else is named by its class.
const KNOWN: &[(u16, u16, u8, &str)] = &[
    (0x8086, 0x29C0, CATEGORY_BRIDGE, "Q35 HOST BRIDGE"),
    (0x8086, 0x2918, CATEGORY_BRIDGE, "ICH9 LPC BRIDGE"),
    (0x8086, 0x2922, CATEGORY_STORAGE, "ICH9 SATA CONTROLLER"),
    (0x8086, 0x2930, CATEGORY_OTHER, "ICH9 SMBUS CONTROLLER"),
    (0x8086, 0x293E, CATEGORY_AUDIO, "INTEL ICH9 HD AUDIO"),
    (0x8086, 0x1237, CATEGORY_BRIDGE, "I440FX HOST BRIDGE"),
    (0x8086, 0x7000, CATEGORY_BRIDGE, "PIIX3 ISA BRIDGE"),
    (0x8086, 0x10D3, CATEGORY_NETWORK, "INTEL 82574L NETWORK"),
    (0x8086, 0x100E, CATEGORY_NETWORK, "INTEL 82540EM NETWORK"),
    (0x1234, 0x1111, CATEGORY_DISPLAY, "QEMU STANDARD VGA"),
    (0x1AF4, 0x1000, CATEGORY_NETWORK, "VIRTIO NETWORK"),
    (0x1AF4, 0x1041, CATEGORY_NETWORK, "VIRTIO NETWORK"),
    (0x1AF4, 0x1001, CATEGORY_STORAGE, "VIRTIO BLOCK DEVICE"),
    (0x1AF4, 0x1042, CATEGORY_STORAGE, "VIRTIO BLOCK DEVICE"),
    (0x1AF4, 0x1050, CATEGORY_DISPLAY, "VIRTIO GPU"),
    (0x1AF4, 0x1052, CATEGORY_INPUT, "VIRTIO INPUT"),
    (0x1AF4, 0x1059, CATEGORY_AUDIO, "VIRTIO SOUND"),
    (0x1B36, 0x000D, CATEGORY_USB, "QEMU XHCI USB CONTROLLER"),
    (0x1033, 0x0194, CATEGORY_USB, "NEC XHCI USB CONTROLLER"),
];

/// Category and name from the PCI class, for devices not in [`KNOWN`].
pub fn classify(class: u8, subclass: u8) -> (u8, &'static str) {
    match (class, subclass) {
        (0x01, _) => (CATEGORY_STORAGE, "STORAGE CONTROLLER"),
        (0x02, _) => (CATEGORY_NETWORK, "NETWORK CONTROLLER"),
        (0x03, _) => (CATEGORY_DISPLAY, "DISPLAY ADAPTER"),
        (0x04, 0x01 | 0x03) => (CATEGORY_AUDIO, "SOUND CARD"),
        (0x04, _) => (CATEGORY_OTHER, "MULTIMEDIA DEVICE"),
        (0x06, 0x00) => (CATEGORY_BRIDGE, "HOST BRIDGE"),
        (0x06, 0x01) => (CATEGORY_BRIDGE, "ISA BRIDGE"),
        (0x06, 0x04) => (CATEGORY_BRIDGE, "PCI BRIDGE"),
        (0x06, _) => (CATEGORY_BRIDGE, "BRIDGE"),
        (0x08, _) => (CATEGORY_SYSTEM, "SYSTEM DEVICE"),
        (0x09, _) => (CATEGORY_INPUT, "INPUT CONTROLLER"),
        (0x0C, 0x03) => (CATEGORY_USB, "USB CONTROLLER"),
        (0x0C, 0x05) => (CATEGORY_OTHER, "SMBUS CONTROLLER"),
        (0x0D, _) => (CATEGORY_NETWORK, "WIRELESS CONTROLLER"),
        _ => (CATEGORY_OTHER, "UNKNOWN DEVICE"),
    }
}

impl DeviceList {
    pub const fn new() -> Self {
        Self {
            count: 0,
            dropped: 0,
            entries: [DeviceEntry::EMPTY; MAX_DEVICES],
        }
    }

    pub fn as_slice(&self) -> &[DeviceEntry] {
        &self.entries[..(self.count as usize).min(MAX_DEVICES)]
    }

    fn push(&mut self, entry: DeviceEntry) -> bool {
        let count = self.count as usize;
        if count >= MAX_DEVICES {
            self.dropped = self.dropped.saturating_add(1);
            return false;
        }
        self.entries[count] = entry;
        self.count += 1;
        true
    }

    /// Adds a PCI function the scan found, named from [`KNOWN`] or its
    /// class, with no driver yet. False when the table is full.
    #[allow(clippy::too_many_arguments)]
    pub fn add_pci(
        &mut self,
        bus: u8,
        device: u8,
        function: u8,
        vendor_id: u16,
        device_id: u16,
        class: u8,
        subclass: u8,
        prog_if: u8,
    ) -> bool {
        let (category, name) = KNOWN
            .iter()
            .find(|&&(v, d, _, _)| v == vendor_id && d == device_id)
            .map_or_else(|| classify(class, subclass), |&(_, _, c, n)| (c, n));
        let mut entry = DeviceEntry {
            category,
            bus_kind: BUS_PCI,
            bus,
            device,
            function,
            class,
            subclass,
            prog_if,
            vendor_id,
            device_id,
            ..DeviceEntry::EMPTY
        };
        copy_name(&mut entry.name, name.as_bytes());
        self.push(entry)
    }

    /// Adds a device that is not on PCI. False when the table is full or
    /// `category` or `state` is out of range.
    pub fn add_built_in(&mut self, category: u8, name: &[u8], driver: &[u8], state: u8) -> bool {
        if category > CATEGORY_OTHER || state > STATE_ERROR {
            return false;
        }
        let mut entry = DeviceEntry {
            category,
            bus_kind: BUS_BUILT_IN,
            state,
            ..DeviceEntry::EMPTY
        };
        copy_name(&mut entry.name, name);
        copy_name(&mut entry.driver, driver);
        self.push(entry)
    }

    /// Adds a device on root port `port` of a USB controller. False when the
    /// table is full or `category` or `state` is out of range.
    #[allow(clippy::too_many_arguments)]
    pub fn add_usb(
        &mut self,
        category: u8,
        port: u8,
        vendor_id: u16,
        product_id: u16,
        class: u8,
        name: &[u8],
        driver: &[u8],
        state: u8,
    ) -> bool {
        if category > CATEGORY_OTHER || state > STATE_ERROR {
            return false;
        }
        let mut entry = DeviceEntry {
            category,
            bus_kind: BUS_USB,
            bus: port,
            class,
            vendor_id,
            device_id: product_id,
            state,
            ..DeviceEntry::EMPTY
        };
        copy_name(&mut entry.name, name);
        copy_name(&mut entry.driver, driver);
        self.push(entry)
    }

    /// Records that `driver` is bound to the PCI function at bus, device,
    /// function, and what it is doing. False when no such device is listed
    /// or `state` is out of range.
    pub fn bind(&mut self, bus: u8, device: u8, function: u8, driver: &[u8], state: u8) -> bool {
        if state > STATE_ERROR {
            return false;
        }
        let count = (self.count as usize).min(MAX_DEVICES);
        let Some(entry) = self.entries[..count].iter_mut().find(|e| {
            e.bus_kind == BUS_PCI && e.bus == bus && e.device == device && e.function == function
        }) else {
            return false;
        };
        copy_name(&mut entry.driver, driver);
        entry.state = state;
        true
    }

    /// How many listed devices are in `category`.
    pub fn count_category(&self, category: u8) -> u32 {
        self.as_slice()
            .iter()
            .filter(|e| e.category == category)
            .count() as u32
    }
}

const DONE: c_int = 1;
const REFUSED: c_int = 0;

/// Bytes from a NUL-terminated C string, at most `limit` of them.
///
/// # Safety
///
/// `text` must be null or point to a NUL-terminated string.
unsafe fn c_text<'a>(text: *const u8, limit: usize) -> &'a [u8] {
    if text.is_null() {
        return &[];
    }
    let mut length = 0;
    // SAFETY: the caller promises a NUL-terminated string; the walk stops
    // at its NUL or at `limit`.
    while length < limit && unsafe { *text.add(length) } != 0 {
        length += 1;
    }
    // SAFETY: the `length` bytes just read are part of the string.
    unsafe { core::slice::from_raw_parts(text, length) }
}

/// C entry point: empties the list. 0 for a null pointer.
///
/// # Safety
///
/// `list` must be null or point to a `struct starstruck_device_list`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_device_list_init(list: *mut DeviceList) -> c_int {
    // SAFETY: forwarded caller contract.
    let Some(list) = (unsafe { list.as_mut() }) else {
        return REFUSED;
    };
    *list = DeviceList::new();
    DONE
}

/// C entry point for [`DeviceList::add_pci`].
///
/// # Safety
///
/// `list` must be null or point to a list set up with
/// `starstruck_device_list_init`.
#[unsafe(no_mangle)]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn starstruck_device_list_add_pci(
    list: *mut DeviceList,
    bus: u8,
    device: u8,
    function: u8,
    vendor_id: u16,
    device_id: u16,
    class: u8,
    subclass: u8,
    prog_if: u8,
) -> c_int {
    // SAFETY: forwarded caller contract.
    let Some(list) = (unsafe { list.as_mut() }) else {
        return REFUSED;
    };
    c_int::from(list.add_pci(
        bus, device, function, vendor_id, device_id, class, subclass, prog_if,
    ))
}

/// C entry point for [`DeviceList::add_built_in`].
///
/// # Safety
///
/// `list` as for [`starstruck_device_list_add_pci`]; `name` and `driver`
/// must be null or NUL-terminated strings.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_device_list_add_built_in(
    list: *mut DeviceList,
    category: u8,
    name: *const u8,
    driver: *const u8,
    state: u8,
) -> c_int {
    // SAFETY: forwarded caller contract.
    let Some(list) = (unsafe { list.as_mut() }) else {
        return REFUSED;
    };
    // SAFETY: forwarded caller contract.
    let (name, driver) = unsafe { (c_text(name, NAME_MAX), c_text(driver, DRIVER_MAX)) };
    c_int::from(list.add_built_in(category, name, driver, state))
}

/// C entry point for [`DeviceList::add_usb`].
///
/// # Safety
///
/// As for [`starstruck_device_list_add_built_in`].
#[unsafe(no_mangle)]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn starstruck_device_list_add_usb(
    list: *mut DeviceList,
    category: u8,
    port: u8,
    vendor_id: u16,
    product_id: u16,
    class: u8,
    name: *const u8,
    driver: *const u8,
    state: u8,
) -> c_int {
    // SAFETY: forwarded caller contract.
    let Some(list) = (unsafe { list.as_mut() }) else {
        return REFUSED;
    };
    // SAFETY: forwarded caller contract.
    let (name, driver) = unsafe { (c_text(name, NAME_MAX), c_text(driver, DRIVER_MAX)) };
    c_int::from(list.add_usb(
        category, port, vendor_id, product_id, class, name, driver, state,
    ))
}

/// C entry point for [`DeviceList::bind`].
///
/// # Safety
///
/// As for [`starstruck_device_list_add_built_in`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_device_list_bind(
    list: *mut DeviceList,
    bus: u8,
    device: u8,
    function: u8,
    driver: *const u8,
    state: u8,
) -> c_int {
    // SAFETY: forwarded caller contract.
    let Some(list) = (unsafe { list.as_mut() }) else {
        return REFUSED;
    };
    // SAFETY: forwarded caller contract.
    let driver = unsafe { c_text(driver, DRIVER_MAX) };
    c_int::from(list.bind(bus, device, function, driver, state))
}

/// C entry point for the screens: copies entry `index` into `out`. 0 when
/// either pointer is null or `index` is past the end.
///
/// # Safety
///
/// `list` must be null or a list set up with `starstruck_device_list_init`;
/// `out` must be null or point to a `struct starstruck_device_entry`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_device_list_get(
    list: *const DeviceList,
    index: u32,
    out: *mut DeviceEntry,
) -> c_int {
    // SAFETY: forwarded caller contract.
    let (Some(list), Some(out)) = (unsafe { list.as_ref() }, unsafe { out.as_mut() }) else {
        return REFUSED;
    };
    match list.as_slice().get(index as usize) {
        Some(entry) => {
            *out = *entry;
            DONE
        }
        None => REFUSED,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn qemu_list() -> DeviceList {
        let mut list = DeviceList::new();
        assert!(list.add_pci(0, 0, 0, 0x8086, 0x29C0, 0x06, 0x00, 0));
        assert!(list.add_pci(0, 1, 0, 0x1234, 0x1111, 0x03, 0x00, 0));
        assert!(list.add_pci(0, 2, 0, 0x1AF4, 0x1042, 0x01, 0x00, 0));
        assert!(list.add_pci(0, 4, 0, 0x8086, 0x293E, 0x04, 0x03, 0));
        assert!(list.add_pci(0, 0x1F, 0, 0x8086, 0x2918, 0x06, 0x01, 0));
        list
    }

    #[test]
    fn names_known_devices_and_classifies_the_rest() {
        let mut list = qemu_list();
        let audio = list.as_slice()[3];
        assert_eq!(audio.name_str(), "INTEL ICH9 HD AUDIO");
        assert_eq!(audio.category, CATEGORY_AUDIO);
        assert_eq!((audio.bus, audio.device, audio.function), (0, 4, 0));
        assert_eq!(audio.state, STATE_NO_DRIVER);
        assert_eq!(audio.driver_str(), "");
        // Unknown ids: named by class.
        assert!(list.add_pci(1, 0, 0, 0x10DE, 0x2684, 0x03, 0x00, 0));
        assert!(list.add_pci(1, 0, 1, 0x10DE, 0x22BA, 0x04, 0x03, 0));
        assert!(list.add_pci(2, 0, 0, 0x1022, 0x43EE, 0x0C, 0x03, 0x30));
        assert!(list.add_pci(3, 0, 0, 0x1022, 0x9999, 0xFF, 0x00, 0));
        let names: [&str; 4] = core::array::from_fn(|i| list.as_slice()[5 + i].name_str());
        assert_eq!(
            names,
            [
                "DISPLAY ADAPTER",
                "SOUND CARD",
                "USB CONTROLLER",
                "UNKNOWN DEVICE"
            ]
        );
        assert_eq!(list.count_category(CATEGORY_DISPLAY), 2);
        assert_eq!(list.count_category(CATEGORY_USB), 1);
    }

    #[test]
    fn usb_devices_are_listed_by_port() {
        let mut list = qemu_list();
        assert!(list.add_usb(
            CATEGORY_INPUT,
            3,
            0x0627,
            0x0001,
            3,
            b"QEMU USB Keyboard",
            b"USB HID",
            STATE_RUNNING
        ));
        assert!(!list.add_usb(9, 1, 0, 0, 0, b"X", b"", STATE_READY));
        assert!(!list.add_usb(CATEGORY_USB, 1, 0, 0, 0, b"X", b"", 4));
        let keyboard = list.as_slice()[5];
        assert_eq!(keyboard.bus_kind, BUS_USB);
        assert_eq!(keyboard.bus, 3);
        assert_eq!((keyboard.vendor_id, keyboard.device_id), (0x0627, 0x0001));
        assert_eq!(keyboard.name_str(), "QEMU USB KEYBOARD");
        assert_eq!(keyboard.driver_str(), "USB HID");
        // A USB device is never mistaken for the PCI function at 3:0.0.
        assert!(!list.bind(3, 0, 0, b"X", STATE_READY));
        // SAFETY: valid list and strings.
        unsafe {
            assert_eq!(
                starstruck_device_list_add_usb(
                    &mut list,
                    CATEGORY_USB,
                    5,
                    0x0781,
                    0x5581,
                    8,
                    c"Ultra USB 3.0".as_ptr().cast(),
                    core::ptr::null(),
                    STATE_NO_DRIVER
                ),
                DONE
            );
            assert_eq!(
                starstruck_device_list_add_usb(
                    core::ptr::null_mut(),
                    CATEGORY_USB,
                    5,
                    0,
                    0,
                    0,
                    core::ptr::null(),
                    core::ptr::null(),
                    STATE_NO_DRIVER
                ),
                REFUSED
            );
        }
        assert_eq!(list.as_slice()[6].name_str(), "ULTRA USB 3.0");
        assert_eq!(list.count_category(CATEGORY_USB), 1);
    }

    #[test]
    fn drivers_mark_what_they_bound() {
        let mut list = qemu_list();
        assert!(list.bind(0, 4, 0, b"HD Audio", STATE_RUNNING));
        assert!(list.bind(0, 2, 0, b"virtio-blk", STATE_READY));
        let audio = list.as_slice()[3];
        assert_eq!(
            (audio.driver_str(), audio.state),
            ("HD AUDIO", STATE_RUNNING)
        );
        assert_eq!(list.as_slice()[2].driver_str(), "VIRTIO-BLK");
        // Not listed, or a state that does not exist: nothing changes.
        assert!(!list.bind(0, 9, 0, b"X", STATE_READY));
        assert!(!list.bind(0, 4, 0, b"X", 9));
        assert_eq!(list.as_slice()[3].driver_str(), "HD AUDIO");
    }

    #[test]
    fn built_in_devices_have_no_pci_location() {
        let mut list = DeviceList::new();
        assert!(list.add_built_in(CATEGORY_INPUT, b"PS/2 keyboard", b"ps/2", STATE_RUNNING));
        assert!(!list.add_built_in(42, b"X", b"", STATE_READY));
        assert!(!list.add_built_in(CATEGORY_INPUT, b"X", b"", 7));
        let keyboard = list.as_slice()[0];
        assert_eq!(keyboard.bus_kind, BUS_BUILT_IN);
        assert_eq!(keyboard.name_str(), "PS/2 KEYBOARD");
        assert_eq!(keyboard.driver_str(), "PS/2");
        assert_eq!(list.count, 1);
        // A built-in device can never be bound as a PCI one.
        assert!(!list.bind(0, 0, 0, b"X", STATE_READY));
    }

    #[test]
    fn names_are_cut_to_fit_and_kept_drawable() {
        let mut list = DeviceList::new();
        let long = [b'a'; 80];
        assert!(list.add_built_in(CATEGORY_OTHER, &long, &long, STATE_READY));
        assert!(list.add_built_in(CATEGORY_OTHER, "caf\u{e9}".as_bytes(), b"", STATE_READY));
        let entry = list.as_slice()[0];
        assert_eq!(entry.name_str().len(), NAME_MAX - 1);
        assert_eq!(entry.name[NAME_MAX - 1], 0);
        assert_eq!(entry.driver_str().len(), DRIVER_MAX - 1);
        assert_eq!(list.as_slice()[1].name_str(), "CAF??");
    }

    #[test]
    fn a_full_list_counts_what_it_drops() {
        let mut list = DeviceList::new();
        for n in 0..MAX_DEVICES as u8 + 3 {
            let added = list.add_pci(0, n, 0, 0x8086, 0x2922, 0x01, 0x06, 0x01);
            assert_eq!(added, (n as usize) < MAX_DEVICES);
        }
        assert_eq!(list.count as usize, MAX_DEVICES);
        assert_eq!(list.dropped, 3);
        assert_eq!(list.count_category(CATEGORY_STORAGE), MAX_DEVICES as u32);
    }

    #[test]
    fn the_c_calls_check_their_pointers() {
        let mut list = DeviceList::new();
        let mut entry = DeviceEntry::EMPTY;
        // SAFETY: valid pointers and NUL-terminated strings, or nulls.
        unsafe {
            assert_eq!(starstruck_device_list_init(&mut list), DONE);
            assert_eq!(starstruck_device_list_init(core::ptr::null_mut()), REFUSED);
            assert_eq!(
                starstruck_device_list_add_pci(&mut list, 0, 4, 0, 0x8086, 0x293E, 4, 3, 0),
                DONE
            );
            assert_eq!(
                starstruck_device_list_bind(&mut list, 0, 4, 0, c"hd audio".as_ptr().cast(), 2),
                DONE
            );
            assert_eq!(
                starstruck_device_list_add_built_in(
                    &mut list,
                    CATEGORY_SYSTEM,
                    c"pit timer".as_ptr().cast(),
                    core::ptr::null(),
                    STATE_RUNNING
                ),
                DONE
            );
            assert_eq!(starstruck_device_list_get(&list, 0, &mut entry), DONE);
            assert_eq!(entry.driver_str(), "HD AUDIO");
            assert_eq!(starstruck_device_list_get(&list, 1, &mut entry), DONE);
            assert_eq!((entry.name_str(), entry.driver_str()), ("PIT TIMER", ""));
            assert_eq!(starstruck_device_list_get(&list, 2, &mut entry), REFUSED);
            assert_eq!(
                starstruck_device_list_get(core::ptr::null(), 0, &mut entry),
                REFUSED
            );
        }
    }
}
