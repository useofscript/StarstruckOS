# Device list (like Device Manager)

Status: first version on `main` (Dec 21, 2026). Read-only. QEMU-tested.

## What it is

One list of every piece of hardware the kernel found, with the driver bound
to each device and what that driver is doing, like Windows' Device Manager.
The Desktop work can show it as a page in Settings. This page describes the
interface for those screens; it does not design them.

Rules:

- **Read-only.** The list describes hardware; nothing in it changes a
  device. Turning devices off is not offered (audio.md section 7 has the
  safety rules for a later step, if the owner wants one).
- **Local only.** Nothing in the list leaves the machine.
- **Small.** One fixed table of 32 entries of 64 bytes (2 KiB), no heap.
  A typical PC has 20 to 40 PCI functions; devices past 32 are counted in
  `dropped`.

## What fills it

| Who | What it adds |
| --- | --- |
| Kernel start-up | The interrupt controller (PIC) and the timer (PIT); the PS/2 keyboard and mouse when their checks passed |
| PCI scan | Every PCI function, named from a short built-in table of known devices (QEMU's and common chips) or else by its PCI class, with no driver |
| Drivers | Bind themselves to the devices they handle: HD Audio, virtio-blk, virtio-gpu, xHCI (USB) |
| USB start-up | Every device on the USB controller's own ports, by port number, with its USB ids and product name; keyboards and mice with the USB HID driver, the rest with no driver |
| After the drivers | The boot display (UEFI GOP framebuffer): running, or ready when the desktop moved to virtio-gpu |

States: `no driver`, `ready` (a driver found and checked it, but it is not
in use now), `running`, `error` (the driver tried and gave up).

Categories: sound, display, input, storage, USB, network, bridge, system
(timers, interrupt controllers), other.

## Interface for the screens

C header `kernel/x86_64/device_list.h`, Rust
`rust/kernel/src/drivers/device_list.rs`.

```c
extern struct starstruck_device_list starstruck_device_list_state;

struct starstruck_device_entry entry;
for (uint32_t i = 0; starstruck_device_list_get(&starstruck_device_list_state, i, &entry); ++i) {
    /* entry.name, entry.driver ("" = none), entry.category, entry.state,
     * entry.bus_kind (PCI, built in or USB), entry.bus/device/function
     * (for USB: entry.bus is the root port),
     * entry.vendor_id/device_id, entry.class_code/subclass/prog_if */
}
```

Names and driver names are plain uppercase ASCII, NUL-terminated, so the
menu's font can draw them. The list is filled once during boot and does not
change afterwards today; when devices can come and go (USB), a generation
counter will be added, as the audio engine has.

## Tests

- Rust unit tests: naming, binding, built-in devices, long and non-ASCII
  names, a full list, and the C calls' pointer checks.
- QEMU boot test (`make test-uefi`): the log lists every device, one line
  each (`STARSTRUCKOS: device: sound | INTEL ICH9 HD AUDIO | PCI 00:..
  | driver HD AUDIO | running`), and the test checks the sound card, the
  virtio disks, the host bridge, the timer, the boot display and the
  summary line.
