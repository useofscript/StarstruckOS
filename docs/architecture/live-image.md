# Live disc image (DVD-R and USB stick)

Status: stages L1, L2 and the kernel half of L4 done (December 21, 2026);
L3 done (December 23, 2026): no disk writes, and a capped RAM folder.
Everything else here is a plan.
Tested only in QEMU with OVMF. StarstruckOS has never started on a real PC.

## What it is

`make iso` builds `build/starstruckos-live.iso`: one file that starts
StarstruckOS in UEFI mode

- from a DVD-R (or CD-R) burned with the file, through the disc's El Torito
  UEFI boot entry, and
- from a USB stick written with the file byte for byte (`dd`, Rufus in DD
  mode, balenaEtcher), through a GPT with an EFI System Partition.

Both ways point at the same small FAT image inside the ISO, which holds the
three files the OS is today: `EFI/BOOT/BOOTX64.EFI` (the loader),
`EFI/STARSTRUCK/starstruck.conf` and `EFI/STARSTRUCK/kernel.elf`. The loader
reads them exactly as it does from a disk, so no loader change was needed.
The ISO 9660 part only holds `README.TXT` for people who open the disc on
another computer. Built by `scripts/build-iso.sh` with `xorriso`, `mtools`
and `mkfs.vfat`.

`make test-iso` (CI job "Live disc image", `.github/workflows/live-iso.yml`)
checks the file's layout, then boots it twice under OVMF with no other disks:
as a SATA DVD drive and as a USB stick on an xHCI controller. Each boot must
show the boot menu with both entries, start the default one, and reach the
idle desktop; the image's SHA-256 must not change. CI prints the image size
and the RAM numbers and keeps the ISO as a download for 14 days.

Old PCs that only start in "Legacy BIOS" mode are not supported, and
Secure Boot must be off for an unsigned disc. A signed disc (L5, see
`docs/security/LIVE_DISC_SIGNING.md`) also starts with Secure Boot on once
the owner has added the StarstruckOS certificate to the PC's firmware.

## The first screen: try it or install it

The disc uses its own `boot/live/starstruck-live.conf`, so the boot menu
(the big menu from PR #323) offers:

1. **Try StarstruckOS now (live)** (default after 10 seconds)
2. **Install to this PC (coming later)**, then Restart and Shut down.

Choosing the installer today says it is not installed yet and goes back to
the menu, the same way Recovery does on a normal install. Later the
installer entry starts `installer.elf` (stage L7). The menu is drawn by the
loader, so it is not the glass desktop look yet; now that the kernel knows
it is live (L2), a desktop-drawn welcome screen can replace it.

## Privacy goal: forget everything, like Tails

Live mode should be amnesic: it uses the PC but leaves nothing behind.

1. Never write to the PC's own disks. Live mode does not mount internal
   drives for writing at all.
2. Keep everything in RAM. Files made during a live session live in a RAM
   folder that is gone at power-off.
3. Never write to the disc or USB stick it started from. (A DVD-R is
   read-only anyway; a USB stick is not, so this is a rule, not luck.)
4. Wipe RAM before powering off, and when the disc or stick is removed:
   overwrite all RAM the kernel controls with zeros, then power off.
5. Saved work stays off unless the person opts in (stage L6), and then only
   to a drive they pick, encrypted.
6. No network yet, so nothing can leak over a network today. When networking
   arrives, live mode needs its own rules (no telemetry exists to begin with).

### What is true today (honest)

- The loader never writes files or UEFI variables. The disc and stick were
  unchanged after both CI boots (and QEMU had them read-only).
- The kernel has drivers only for QEMU's virtio disks. It has no SATA, NVMe
  or USB storage driver, so on a real PC it cannot see, let alone write, the
  PC's disks. That is a missing driver, not a guarantee: rule 1 has to be
  enforced in code before those drivers exist.
- Live mode writes to no disk (L3, see "No disk writes in live mode"
  below). Before L3, a VM with a StarstruckOS saved-work or test disk
  attached was written to even in live mode; that is no longer true.
- The kernel knows when it is in live mode (L2): the disc's "Try it now"
  entry has the word `live` on its command line, the loader turns that into
  the boot-information flag `STARSTRUCK_BOOT_FLAG_LIVE`, and the kernel sets
  `starstruck_live_mode()` (`kernel/x86_64/live_mode.h`) before any driver
  starts and logs "live mode on". Nothing acts on it yet; that is L3 and L4.
- The kernel wipes RAM when a live session shuts down or restarts from the
  power menu (L4, kernel half; see "The RAM wipe" below).
- Pulling out the USB stick, or ejecting the disc from a SATA DVD drive,
  that the live session started from is noticed by the drivers and
  reported to the kernel, which logs it (L4, Drivers half, see "What each
  area needs to supply"). The kernel does not wipe and power off on it
  yet (Kernel core's step). DVD drives on old IDE (PATA) controllers or
  behind USB, and sticks behind a USB hub, are not covered.

### Limits even when it is all built

- RAM wiping only covers RAM the kernel controls. Memory kept by the
  firmware (UEFI runtime areas, ACPI tables, SMM) is not ours to wipe.
- A sudden power cut or a pulled power cord skips the wipe. RAM contents
  fade within seconds to minutes; cooled RAM keeps data longer ("cold boot"
  attacks). Removal detection plus wiping shrinks this window, it cannot
  close it.
- PC firmware may record things on its own, for example a boot entry for
  the USB stick in its NVRAM. StarstruckOS cannot stop that.
- Firmware, management engines (Intel ME, AMD PSP, server BMCs like iDRAC),
  hardware keyloggers or a tampered PC are outside what any OS can protect
  against.
- A USB stick can be changed by another computer. Without Secure Boot and a
  signed boot manifest (L5), StarstruckOS cannot tell a tampered stick from
  a good one.
- Removing a USB stick is a clear event. Ejecting a disc is too, but many
  laptops have no disc drive and some drives lock the tray. Removal-triggered
  wipe is a best effort, tested in QEMU only.
- All of this is tested only in QEMU until real hardware testing starts.

## No disk writes in live mode (stage L3, storage half)

Right after the kernel decides it is live, and before any driver starts, it
calls `starstruck_rust_storage_enter_live_mode()` (`storage_live.h`). That
switch only goes one way. From then on three gates refuse every write:

1. The block layer (`BlockDevice::write_blocks` in
   `rust/kernel/src/storage/block.rs`) answers `BlockError::LiveMode` before
   the device is asked. Every filesystem writer (FAT, ext2, the saved-work
   store) and every partition view goes through it, and so will future SATA,
   NVMe and USB storage drivers.
2. The virtio-blk driver refuses write and flush requests right before they
   would go on the device's queue, so even code that skipped the block layer
   cannot write, and a writable disk reports itself as read-only.
3. Each C call that would write (scratch write check, file write, saved-work
   save and repair) returns `STARSTRUCK_VIRTIO_BLK_LIVE_MODE` before the
   device is started.

On top of that, live mode does not use a saved-work disk at all: it is left
untouched, not even read, so nothing is loaded from it and nothing can be
saved to it. Reading other disks still works.

Checks: host tests (`cargo test`, search for `live`) prove each gate on a
simulated disk and that not a byte changes; `make test-iso` boots the ISO
from a stick QEMU lets the guest write, with a writable test disk and a
saved-work disk attached, asks for test writes on purpose, and checks that
all were refused and that the stick and both disks keep their SHA-256.
RAM cost: one byte for the switch; no new buffers.

### The RAM folder

In live mode, Files, Notepad and Settings keep everything in the RAM
folder: the in-memory file store the desktop already uses
(`kernel/x86_64/vfs.h`). Its size is fixed when the kernel is built, so it
can never grow past its cap: 63 files or folders, each with a name up to
31 bytes and up to 256 bytes of contents (about 19 KiB, already part of the
kernel's memory; live mode adds none). When it is full, saving says
"there is no room for another file", as it does on an installed system.
Everything in it is gone at shut down, and the live RAM wipe (L4) clears it.

The apps say so: Notepad's "Saved in memory only: gone at shut down." and
Settings' "Live mode: changes are gone at shut down." First-boot setup
does not run in live mode, and the setup and account save calls only keep
their values in memory (they answer "until restart").

The planned cap of "64 MiB or a quarter of RAM" waits for a file store that
holds bigger files; today no app can make a file over 256 bytes.

## The RAM wipe (stage L4, kernel half)

In live mode only, the kernel sets aside a few pages at boot: page tables
that map all RAM one to one, plus one stack page. When the person picks
Shut down or Restart, the kernel shows "Wiping memory", turns interrupts
off, switches to those tables and that stack, and writes zeros over:

- all usable and reclaimed RAM, free or in use (programs, the desktop's
  back buffer, open documents, closed ones whose pages were freed);
- the screen's framebuffer (so the screen goes black when it is done);
- the kernel's own writable data and BSS, its frame metadata and its
  bootstrap stack.

It leaves alone firmware memory, the kernel's code and read-only data, the
boot memory map it walks, and its own tables and stack page. Then it powers
off (in QEMU) or resets. A real PC cannot be switched off by StarstruckOS
yet, so there the black screen means it is safe to turn it off.

`make test-iso` checks it: one boot leaves 64 known marker bytes in a
kernel variable, an in-use page, a freed page and on the stack, and reads
guest RAM to show the check can find them; a second boot does the same,
shuts down, and guest RAM must not hold a single copy. CI prints the bytes
zeroed and the time taken. The planner (`kernel/x86_64/live_wipe.c`) has
host tests (`make test-x64-live-wipe`). A normal boot reserves nothing.

Limits on top of the general ones above: RAM above 512 GiB is not reached
(one page-directory-pointer table); a non-maskable interrupt during the
wipe would reset the machine early; the few hundred bytes of call frames
on the stack that was active when Shut down was picked are zeroed too,
because that stack lies in usable RAM; devices still running DMA could
write their own data back after the wipe. On a real PC with several GiB of
RAM, zeroing takes roughly 0.1 to 0.5 seconds per GiB (memory speed); this
is an estimate, measured only in QEMU so far.

## RAM cost

Stage L1 adds no RAM: the loader already copies the kernel into RAM before
starting it, from a disc exactly as from a disk, and the kernel is the same
file. CI prints the live boot's kernel RAM and the RAM not free for
programs; they match a normal boot (kernel budget 7,552 KiB, see
`performance-budget.md`). Later stages cost RAM and must say how much:

- L3: one byte for the no-writes switch. The RAM folder is the desktop's
  existing fixed-size file store (about 19 KiB, in every boot), so live mode
  adds nothing; a bigger, growing folder (planned cap 64 MiB or a quarter
  of RAM, whichever is smaller) waits for bigger files.
- L4 wipe: 12 KiB set aside at boot in live mode only on CPUs with 1 GiB
  pages (2 table pages and 1 stack page); without them, 4 KiB more per GiB
  of address space it must reach. Nothing in a normal boot.
- Holding the whole system in RAM so the disc can be removed while running
  (like Tails' "toram") costs the image size, a few MiB today.

## Installer plan (stage L7, after live mode)

1. Start from the disc, pick **Install to this PC**.
2. List the PC's drives with size and model, and what is on them (Windows,
   Linux, empty). Removable drives and the boot disc itself are not offered.
3. One clear screen before anything is erased: the drive's name and size,
   "Everything on this drive will be erased", and a separate confirm step
   (type the drive's size or hold a button), with Cancel as the default.
   Nothing is written before that.
4. Write the GPT, the EFI System Partition (loader, config, kernel, signed
   boot manifest) and the saved-work partition, then check what was written.
5. Restart into the installed system, which runs the normal first-boot setup
   (Fyxa, `docs/security/FIRST_BOOT_SETUP.md`) instead of the installer
   asking those questions itself.

Testing rule: the installer only ever writes QEMU scratch disk images in
tests. CI never runs it on a real disk, and no test touches a host device.
Installing next to Windows (resizing partitions) is out of scope at first.

### How other areas check live mode

```c
#include "live_mode.h"

if (starstruck_live_mode()) {
    /* Do not write to any disk; keep the work in RAM only. */
}
```

The answer is fixed for the whole boot and is set before drivers start. A
boot from the disc's installer entry, or from an installed disk, is never
live. The flag only adds caution: a wrong "live" on an installed system can
only stop writes, never allow them.

## Stages

| Stage | What | Owner |
|---|---|---|
| L1 | ISO for DVD-R and USB, try/install menu, QEMU boot test as DVD and USB stick (done) | Kernel core |
| L2 | Loader passes "live" to the kernel (boot information flag); kernel reports live mode (done) | Kernel core |
| L3 | Live mode writes no disk: storage drivers refuse writes, RAM folder for files (done) | Storage |
| L4 | Wipe RAM at shut down and restart (kernel half done); detect disc or stick removal, then wipe and power off | Kernel core (wipe), Drivers (removal) |
| L5 | Signed boot manifest on the image; Secure Boot (done: signing and checks by Security, disc build and Secure Boot boot test by Kernel core) | Security and recovery, Kernel core |
| L6 | Opt-in encrypted saved work on a drive the person picks | Storage, Security and recovery |
| L7 | Installer | Storage, Security and recovery, Desktop |

## What each area needs to supply

**Kernel core (this channel):** done: L2 live flag in the boot information
and the `starstruck_live_mode()` query other areas can ask; L4 RAM wipe at
shut down and restart with a QEMU test that reads guest RAM afterwards.
Next: a call Drivers can make when the boot medium is removed, which runs
the same wipe and powers off.

**Storage:** in live mode, mount nothing for writing and refuse every disk
write in the block layer, not just in the file systems, including virtio
disks; never write the boot medium; a RAM folder with a size cap; later the
opt-in saved-work drive (encrypted, picked by the person); for the
installer, writing the GPT, ESP and saved-work partition to a chosen drive,
tested only on QEMU scratch images.

**Drivers:** USB mass storage and SATA/ATAPI drivers that can notice the boot
stick or disc going away, and send that as an event the kernel can act on;
in live mode they must expose disks read-only unless Storage asks otherwise.

How the Drivers half works (`rust/kernel/src/drivers/boot_medium.rs`, C
interface `kernel/x86_64/boot_medium.h`):

- The kernel tells the drivers once, before any driver starts, whether the
  session is live (`starstruck_rust_drivers_set_live_mode`).
- **Read-only disks.** Storage's L3 gate (`storage/live.rs`) already
  refuses every disk write in live mode, in the block layer and in the
  virtio-blk driver. The drivers below add none: they have no write
  command at all.
- **The boot medium.** A removable-media driver that finds the live image
  on its medium (ISO volume name `STARSTRUCKOS` in the primary volume
  descriptor at byte 32,768, the same on a disc and a `dd`-written stick)
  claims it, in live mode only; the first claim wins. When that medium goes
  away the driver reports it, and `starstruck_rust_boot_medium_removed()`
  returns 1 from then on, with which drive it was. The idle loop logs
  "live mode: boot medium removed" once. Removing any other stick or disc
  changes nothing.
- **USB stick** (done): in live mode the USB driver reads the one sector
  with the volume name from each stick until it finds the live image,
  keeps that stick, and watches its port; unplugging it is reported
  (`usb.md`, "Live mode: the boot USB stick"). `make test-iso` unplugs the
  stick while the desktop runs and checks the kernel logs the removal.
- **DVD drive** (done): in live mode only, the kernel maps the SATA (AHCI)
  controller and lends one page; `ahci_dvd.rs` looks at each SATA port for
  a DVD/CD drive (hard disk ports are only looked at, never written), reads
  sector 16 of its disc, and keeps the drive whose disc is the live image.
  About twice a second the idle loop asks that drive "is the disc still
  there?" (TEST UNIT READY; REQUEST SENSE only if that fails). "Medium not
  present" or "medium may have changed", or the drive going away, is
  reported once; a passing reset is not. No write command exists in the
  driver. `make test-iso` ejects the disc while the desktop runs and checks
  the kernel logs the removal.
- **What the kernel does with it** is Kernel core's part: run the RAM wipe
  and power off. Until that is hooked up, the removal is only logged.

**Security and recovery:** sign the boot manifest that goes on the image and
check it from read-only media; a Secure Boot story for the live disc; treat
live mode in the threat model (cold boot, tampered sticks, firmware); the
first-boot setup runs after the installer, not during live mode; the
"Recovery" entry on installed systems stays theirs.

**Desktop:** a glass-style welcome screen for "Try it now / Install to this
PC" once the kernel knows it is live (L2), replacing the loader's menu; a
clear "Live mode: nothing is saved" badge; the installer's screens,
including the erase warning.
