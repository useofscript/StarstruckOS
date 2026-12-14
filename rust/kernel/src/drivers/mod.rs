//! Device drivers ported from the C kernel.
//!
//! Each driver keeps the C ABI that the existing kernel callers use, so a
//! port changes where the code lives without changing how it is called.

pub mod pic_pit;
pub mod pointer;
pub mod ps2_controller;
pub mod ps2_keyboard;
pub mod ps2_mouse;
