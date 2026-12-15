//! Device drivers.
//!
//! Drivers ported from the C kernel keep the C ABI that the existing kernel
//! callers use, so a port changes where the code lives without changing how
//! it is called. `display` is new: the interface every display driver (GOP
//! framebuffer now, virtio-gpu next) implements; see
//! `docs/architecture/display-driver.md`. `hda` finds Intel High
//! Definition Audio controllers (`docs/architecture/audio.md`).

pub mod display;
pub mod hda;
pub mod hda_codec;
pub mod hda_controller;
pub mod pic_pit;
pub mod pointer;
pub mod ps2_controller;
pub mod ps2_keyboard;
pub mod ps2_mouse;
