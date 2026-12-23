# USB: keyboards and mice through xHCI

Status: all four steps on `main`, Dec 21, 2026: USB keyboards and mice work
in QEMU. No real USB controller has been driven yet.

## Why

Most PCs sold in the last ten years have no PS/2 port. Their keyboard and
mouse are USB devices behind an xHCI controller (USB 3 host controllers,
which also run USB 1 and USB 2 devices). Without a USB driver, StarstruckOS
has no input on those machines. This page describes the smallest driver that
makes a USB keyboard and mouse work, feeding the input paths the PS/2 drivers
already use, so the desktop needs no change.

## Rules

1. **Missing or broken USB never blocks boot.** Every wait has a time limit
   and gives up quietly with one line in the debug log. The PS/2 drivers keep
   working whatever happens here.
2. **Small and fixed.** No heap. A fixed number of DMA pages (below), fixed
   tables, at most 4 USB devices driven.
3. **Private.** Nothing leaves the machine. Key presses go only into the
   keyboard queue; the driver never logs which key was pressed, except for
   QEMU's virtual keyboard in the boot test. Device names come from the
   device's own descriptors or a built-in table, never from a lookup.
4. **One way in for input.** USB keys become the same Set-1 scancodes the
   PS/2 keyboard produces, in the same queue (`keyboard.h`). USB mouse moves
   become the same `struct starstruck_mouse_event` in the same pointer queue
   (`pointer.h`). The desktop cannot tell them apart.
5. **QEMU first.** `qemu-xhci` with `usb-kbd` and `usb-mouse`, under OVMF.

## The layers

```
Desktop (unchanged): event loop reads the keyboard and pointer queues
                |  Set-1 scancodes, struct starstruck_mouse_event
HID boot driver (Rust): boot keyboard and boot mouse reports -> queues
                |
USB core (Rust): find devices on root ports, read descriptors, configure
                |
xHCI controller driver (Rust): rings, contexts, doorbells, events
                |
PCI scan (kernel.c) and the device list
```

## Steps

1. **Discovery** (done): the read-only PCI scan recognises xHCI controllers
   (class 0x0C, subclass 0x03, interface 0x30), names them and finds their
   register window from BAR0. Nothing is written. The controller shows in the
   device list as `ready`. Code: `rust/kernel/src/drivers/xhci.rs`,
   `kernel/x86_64/usb.h`.
2. **Controller start-up and enumeration** (done): take the controller from the
   firmware (the "BIOS handoff"), reset it, set up the command ring, one
   event ring and the device context table, start it, and look at every root
   port. For each device found: reset the port, enable a slot, give the
   device an address, read its device and configuration descriptors and
   choose its configuration. Keyboards and mice that offer the HID boot
   protocol are kept; everything else is listed in the device list with no
   driver and its slot is given back. Code:
   `rust/kernel/src/drivers/xhci_controller.rs` (rings, commands, ports,
   control transfers), `usb_device.rs` (descriptors, enumeration) and
   `usb_host.rs` (start-up for the kernel, the report it logs). Host tests run
   it all against an in-memory controller (`xhci_fake.rs`) that keeps QEMU's
   own checks. The boot test checks that QEMU's keyboard and mouse are found.
3. **Input** (done): put the keyboard and mouse into boot protocol, configure their
   interrupt endpoints and keep one transfer waiting on each. A small poll
   (below) turns finished transfers into scancodes and mouse events. Code:
   `rust/kernel/src/drivers/usb_hid.rs` (reports to Set-1 scancodes and
   mouse events; a test sends every mapped key through the real PS/2 Set-1
   decoder) and the poll in `usb_host.rs`. A second QEMU run
   (`scripts/test-uefi-usb-input.py`, part of `make test-uefi`) presses a key
   and moves the mouse through QMP and checks both reach the queues.
4. **Device list** (done): each USB device gets its own line (category input or
   USB, bus kind USB, root port number, USB vendor and product ids), named
   from the device's own product string. The controller shows as
   `running` while a keyboard or mouse is kept.

## Live mode: the boot USB stick

Stage L4 of `live-image.md`. Only in live mode, a bulk-only mass storage
device (a USB stick or card reader: class 8, SCSI subclass, protocol 0x50)
is configured too, and `usb_storage.rs` sends it three SCSI commands over
the bulk-only transport: TEST UNIT READY, READ CAPACITY (10) and one READ
(10) of the sector that holds byte 32,768. If that is an ISO volume named
`STARSTRUCKOS`, the stick holds the live image: it is kept as the boot
medium (`boot_medium.rs`), listed as `running` with driver `USB STORAGE`,
and the controller keeps running. Any other stick, and every stick outside
live mode, is left alone as before (slot given back, nothing read).

There is no write command in the driver at all. While the session runs,
each USB poll reads the stick's port status register once; when the stick
is unplugged the kernel is told, once. Sticks with sectors larger than
1 KiB are not read (they are rare; the live image is written with 512-byte
sectors). The QEMU live-disc test unplugs the stick while the desktop runs
(`device_del`) and checks the kernel logs the removal.

Cost: one more 4 KiB page while the boot stick is kept (live mode only),
and about 8 KiB of kernel code.

## Interrupts or polling

The kernel's interrupt dispatch is C code owned by the kernel core work, and
xHCI interrupts need MSI or MSI-X on most machines. So this driver does not
use interrupts. The controller's interrupter stays disabled and the PCI
interrupt line is masked. Instead, the kernel's idle loop calls
`starstruck_rust_usb_poll()` each time it wakes. The 100 Hz timer wakes it at
least every 10 ms, which matches the 10 ms report interval of USB boot
keyboards and mice, so a key press reaches the queue within about 10 ms.

One poll reads one 16-byte event from RAM when nothing happened. When
interrupts are available to drivers, the poll can move into an interrupt
handler without changing anything above it.

## Memory

Only on machines with an xHCI controller:

| What | Size |
| --- | --- |
| Register window (mapped, uncached; no RAM) | 16 to 64 KiB of address space |
| Controller page: device context table, command ring, event ring | 4 KiB |
| Shared page: input context and descriptor buffer | 4 KiB |
| One page per driven device: device context, two transfer rings, report buffer | 4 KiB each, at most 4 |

So 8 KiB plus 4 KiB per keyboard or mouse: 16 KiB for one keyboard and one
mouse. Machines without USB pay nothing beyond the code.

## What is not covered (yet)

- **Hubs.** Only devices plugged straight into the controller's own ports.
  Many laptops put the internal keyboard behind a hub, and QEMU's devices are
  on root ports.
- **Hot-plug.** Devices are found once at start-up; plugging one in later
  is not seen yet.
- **USB storage as a disk** (reading files from a stick): only the live
  boot stick check above. Also **audio, network, tablets** (absolute pointers) and any device
  that needs its report descriptor parsed.** Only the HID boot protocol.
- **Keyboard lights** (Caps Lock LED).
- **Other controllers**: EHCI, OHCI and UHCI (older USB 2 and USB 1 chips).
- **Controllers that need scratchpad buffers** (many real ones do; QEMU's
  does not). The driver refuses them for now and says so in the log.
- **Interrupts** (see above) and **real hardware**.
