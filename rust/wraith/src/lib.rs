//! Fyxa WRAITH: the pure logic of the built-in antivirus.
//!
//! Design: `docs/security/WRAITH.md`. This crate does no I/O, allocates
//! nothing and draws nothing. The WRAITH service and the scanner worker will
//! link it once user space exists; until then it is tested on the host with
//! `make test-wraith`.

#![no_std]

#[cfg(test)]
extern crate std;

pub mod behavior;
pub mod builtin;
pub mod category;
pub mod definitions;
pub mod downloads;
pub mod launch;
pub mod loading;
pub mod matcher;
pub mod quarantine;
pub mod scan;
pub mod settings;
pub mod sha256;

/// The product name shown to people. Kept in this one place so it can be
/// changed without touching anything else; screens take it from here.
pub const PRODUCT_NAME: &str = "Fyxa WRAITH";

/// What the short name stands for.
pub const PRODUCT_NAME_LONG: &str = "Watchful Realtime Analysis and Integrity Threat Hunter";

/// The definitions file's name inside the system slot and update bundles.
pub const DEFINITIONS_FILE_NAME: &str = "wraith.defs";
