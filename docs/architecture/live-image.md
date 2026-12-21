# Live disc image (DVD-R and USB stick)

Status: stages L1 and L2 done (December 21, 2026). Everything else here is a plan.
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
Secure Boot must be off until stage L5.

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
- In a virtual machine with virtio disks attached, today's kernel **does**
  write to a disk marked as a StarstruckOS saved-work or test disk. So live
  mode is not amnesic yet in VMs.
- The kernel knows when it is in live mode (L2): the disc's "Try it now"
  entry has the word `live` on its command line, the loader turns that into
  the boot-information flag `STARSTRUCK_BOOT_FLAG_LIVE`, and the kernel sets
  `starstruck_live_mode()` (`kernel/x86_64/live_mode.h`) before any driver
  starts and logs "live mode on". Nothing acts on it yet; that is L3 and L4.
- No RAM wipe and no removal detection exist yet. The kernel cannot see the
  disc or stick after it starts (no ATAPI or USB storage driver).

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

## RAM cost

Stage L1 adds no RAM: the loader already copies the kernel into RAM before
starting it, from a disc exactly as from a disk, and the kernel is the same
file. CI prints the live boot's kernel RAM and the RAM not free for
programs; they match a normal boot (kernel budget 7,552 KiB, see
`performance-budget.md`). Later stages cost RAM and must say how much:

- L3 RAM folder: grows only as files are saved there, with a hard cap
  (planned default 64 MiB or a quarter of RAM, whichever is smaller) so the
  2 GiB reference machine stays usable.
- L4 wipe: no lasting cost; it runs once at the end.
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
| L3 | Live mode writes no disk: storage drivers refuse writes, RAM folder for files | Storage |
| L4 | Wipe RAM at shut down and restart; detect disc or stick removal, then wipe and power off | Kernel core (wipe), Drivers (removal) |
| L5 | Signed boot manifest on the image; Secure Boot | Security and recovery |
| L6 | Opt-in encrypted saved work on a drive the person picks | Storage, Security and recovery |
| L7 | Installer | Storage, Security and recovery, Desktop |

## What each area needs to supply

**Kernel core (this channel):** done: L2 live flag in the boot information
and the `starstruck_live_mode()` query other areas can ask. Next: L4 RAM wipe of every page the kernel
owns before power-off or restart, with a QEMU test that reads guest memory
afterwards; keep live mode inside the RAM budget gate.

**Storage:** in live mode, mount nothing for writing and refuse every disk
write in the block layer, not just in the file systems, including virtio
disks; never write the boot medium; a RAM folder with a size cap; later the
opt-in saved-work drive (encrypted, picked by the person); for the
installer, writing the GPT, ESP and saved-work partition to a chosen drive,
tested only on QEMU scratch images.

**Drivers:** USB mass storage and SATA/ATAPI drivers that can notice the boot
stick or disc going away, and send that as an event the kernel can act on;
in live mode they must expose disks read-only unless Storage asks otherwise.

**Security and recovery:** sign the boot manifest that goes on the image and
check it from read-only media; a Secure Boot story for the live disc; treat
live mode in the threat model (cold boot, tampered sticks, firmware); the
first-boot setup runs after the installer, not during live mode; the
"Recovery" entry on installed systems stays theirs.

**Desktop:** a glass-style welcome screen for "Try it now / Install to this
PC" once the kernel knows it is live (L2), replacing the loader's menu; a
clear "Live mode: nothing is saved" badge; the installer's screens,
including the erase warning.
