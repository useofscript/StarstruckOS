//! Device drivers.
//!
//! Drivers ported from the C kernel keep the C ABI that the existing kernel
//! callers use, so a port changes where the code lives without changing how
//! it is called. `display` is new: the interface every display driver (GOP
//! framebuffer now, virtio-gpu next) implements; see
//! `docs/architecture/display-driver.md`. `device_list` is the read-only
//! list of every device and its driver (`docs/architecture/device-list.md`).
//! `hda` finds Intel High
//! Definition Audio controllers, `hda_controller` and `hda_codec` start
//! them and read their jacks, and `hda_stream` plays sound through them
//! (`docs/architecture/audio.md`). `qemu_fw_cfg` reads the one switch the
//! QEMU test run sets to turn on the boot self-checks. `xhci` finds USB xHCI
//! host controllers, `xhci_controller` starts them, `usb_device` finds out
//! what is plugged in, `usb_hid` turns keyboard and mouse reports into
//! scancodes and mouse events, `usb_storage` reads one sector of a USB
//! stick in live mode, and `usb_host` ties it together for the
//! kernel (`docs/architecture/usb.md`). `boot_medium` is live mode's
//! shared state: which drive the live session started from, whether it
//! was pulled out, and whether disks may be written
//! (`docs/architecture/live-image.md`, stage L4); `ahci_dvd` finds the
//! live disc in a SATA DVD drive and notices when it is ejected.

pub mod ahci_dvd;
pub mod boot_medium;
pub mod device_list;
pub mod display;
pub mod hda;
pub mod hda_codec;
pub mod hda_controller;
pub mod hda_player;
pub mod hda_stream;
pub mod pic_pit;
pub mod pointer;
pub mod ps2_controller;
pub mod ps2_keyboard;
pub mod ps2_mouse;
pub mod qemu_fw_cfg;
pub mod usb_device;
pub mod usb_hid;
pub mod usb_host;
pub mod usb_storage;
pub mod xhci;
pub mod xhci_controller;
#[cfg(test)]
pub mod xhci_fake;
