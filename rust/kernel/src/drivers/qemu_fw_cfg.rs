//! QEMU's firmware configuration device (fw_cfg), read for one thing only:
//! whether the automated test run asked for the boot self-checks.
//!
//! The QEMU boot test starts QEMU with
//! `-fw_cfg name=opt/starstruck/selftest,string=1`. Only then does boot play
//! the test tone and run the microphone check
//! (`docs/architecture/audio.md`). A normal boot, in QEMU or on a real PC,
//! never opens the microphone and plays no test tone.
//!
//! Read-only: the device is only asked for its signature and its file list.
//! Its I/O ports are touched only when the CPU reports QEMU's or KVM's
//! hypervisor, so a real PC never sees these port accesses.

use core::ffi::c_int;

/// Selector port (16-bit write) and data port (8-bit reads), x86.
pub const SELECTOR_PORT: u16 = 0x510;
pub const DATA_PORT: u16 = 0x511;
/// Selector keys from QEMU's specification.
pub const KEY_SIGNATURE: u16 = 0x0000;
pub const KEY_FILE_DIR: u16 = 0x0019;
/// Bytes in one file directory entry: size (4), key (2), reserved (2),
/// name (56).
const FILE_ENTRY_BYTES: usize = 64;
const FILE_NAME_BYTES: usize = 56;
/// Most directory entries looked at. QEMU lists a few dozen.
pub const MAX_FILES: u32 = 256;

/// The file the test run sets.
pub const SELF_TEST_FILE: &[u8] = b"opt/starstruck/selftest";

pub trait FwCfgPorts {
    /// Chooses what the data port reads next.
    fn select(&mut self, key: u16);
    fn read8(&mut self) -> u8;
}

fn read_bytes(io: &mut impl FwCfgPorts, out: &mut [u8]) {
    for byte in out {
        *byte = io.read8();
    }
}

/// True when the device answers with QEMU's signature.
pub fn present(io: &mut impl FwCfgPorts) -> bool {
    io.select(KEY_SIGNATURE);
    let mut signature = [0u8; 4];
    read_bytes(io, &mut signature);
    &signature == b"QEMU"
}

/// The selector key and size of file `name`, from the file directory.
pub fn find_file(io: &mut impl FwCfgPorts, name: &[u8]) -> Option<(u16, u32)> {
    if name.len() >= FILE_NAME_BYTES {
        return None;
    }
    io.select(KEY_FILE_DIR);
    let mut count = [0u8; 4];
    read_bytes(io, &mut count);
    let count = u32::from_be_bytes(count).min(MAX_FILES);
    let mut found = None;
    for _ in 0..count {
        let mut entry = [0u8; FILE_ENTRY_BYTES];
        read_bytes(io, &mut entry);
        let entry_name = &entry[8..];
        let length = entry_name
            .iter()
            .position(|&b| b == 0)
            .unwrap_or(FILE_NAME_BYTES);
        if found.is_none() && &entry_name[..length] == name {
            let size = u32::from_be_bytes([entry[0], entry[1], entry[2], entry[3]]);
            let key = u16::from_be_bytes([entry[4], entry[5]]);
            found = Some((key, size));
        }
    }
    found
}

/// True only when QEMU's fw_cfg holds [`SELF_TEST_FILE`] starting with `1`.
pub fn self_test_requested(io: &mut impl FwCfgPorts) -> bool {
    if !present(io) {
        return false;
    }
    let Some((key, size)) = find_file(io, SELF_TEST_FILE) else {
        return false;
    };
    if size == 0 {
        return false;
    }
    io.select(key);
    io.read8() == b'1'
}

/// True when the CPU says it runs under QEMU (TCG) or KVM, whose virtual
/// machines are the ones with fw_cfg.
#[cfg(target_arch = "x86_64")]
fn under_qemu_or_kvm() -> bool {
    // CPUID is always available on x86-64 and only reads.
    let leaf1 = core::arch::x86_64::__cpuid_count(1, 0);
    if leaf1.ecx & (1 << 31) == 0 {
        return false;
    }
    // The hypervisor bit is set, so leaf 0x40000000 is defined.
    let vendor = core::arch::x86_64::__cpuid_count(0x4000_0000, 0);
    let mut name = [0u8; 12];
    name[..4].copy_from_slice(&vendor.ebx.to_le_bytes());
    name[4..8].copy_from_slice(&vendor.ecx.to_le_bytes());
    name[8..].copy_from_slice(&vendor.edx.to_le_bytes());
    &name == b"TCGTCGTCGTCG" || &name == b"KVMKVMKVM\0\0\0"
}

struct HardwareFwCfg;

impl FwCfgPorts for HardwareFwCfg {
    fn select(&mut self, key: u16) {
        // SAFETY: only used after `under_qemu_or_kvm`; writing the selector
        // has no effect beyond choosing what the data port returns.
        unsafe {
            core::arch::asm!(
                "out dx, ax",
                in("dx") SELECTOR_PORT,
                in("ax") key,
                options(nomem, nostack, preserves_flags)
            );
        }
    }
    fn read8(&mut self) -> u8 {
        let value: u8;
        // SAFETY: as above; reading the data port only reads.
        unsafe {
            core::arch::asm!(
                "in al, dx",
                in("dx") DATA_PORT,
                out("al") value,
                options(nomem, nostack, preserves_flags)
            );
        }
        value
    }
}

/// C entry point: 1 when the QEMU test run asked for the boot self-checks
/// (test tone, microphone check), else 0. Always 0 on real hardware.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_qemu_self_test_requested() -> c_int {
    #[cfg(target_arch = "x86_64")]
    {
        if under_qemu_or_kvm() {
            return c_int::from(self_test_requested(&mut HardwareFwCfg));
        }
    }
    0
}

#[cfg(test)]
mod tests {
    extern crate std;
    use super::*;
    use std::vec::Vec;

    /// A pretend fw_cfg: a signature and a list of files.
    struct FakeFwCfg {
        signature: [u8; 4],
        files: Vec<(&'static [u8], u16, Vec<u8>)>,
        stream: Vec<u8>,
        selects: u32,
    }

    impl FakeFwCfg {
        fn new(files: Vec<(&'static [u8], u16, Vec<u8>)>) -> Self {
            Self {
                signature: *b"QEMU",
                files,
                stream: Vec::new(),
                selects: 0,
            }
        }
    }

    impl FwCfgPorts for FakeFwCfg {
        fn select(&mut self, key: u16) {
            self.selects += 1;
            self.stream = match key {
                KEY_SIGNATURE => self.signature.to_vec(),
                KEY_FILE_DIR => {
                    let mut dir = (self.files.len() as u32).to_be_bytes().to_vec();
                    for (name, key, data) in &self.files {
                        let mut entry = [0u8; FILE_ENTRY_BYTES];
                        entry[..4].copy_from_slice(&(data.len() as u32).to_be_bytes());
                        entry[4..6].copy_from_slice(&key.to_be_bytes());
                        entry[8..8 + name.len()].copy_from_slice(name);
                        dir.extend_from_slice(&entry);
                    }
                    dir
                }
                other => self
                    .files
                    .iter()
                    .find(|f| f.1 == other)
                    .map_or_else(Vec::new, |f| f.2.clone()),
            };
            self.stream.reverse();
        }
        fn read8(&mut self) -> u8 {
            self.stream.pop().unwrap_or(0)
        }
    }

    fn with_self_test(value: &[u8]) -> FakeFwCfg {
        FakeFwCfg::new(std::vec![
            (b"etc/boot-fail-wait", 0x20, std::vec![0; 4]),
            (SELF_TEST_FILE, 0x2A, value.to_vec()),
        ])
    }

    #[test]
    fn the_test_runs_switch_turns_the_checks_on() {
        let mut io = with_self_test(b"1");
        assert!(present(&mut io));
        assert_eq!(find_file(&mut io, SELF_TEST_FILE), Some((0x2A, 1)));
        assert!(self_test_requested(&mut io));
    }

    #[test]
    fn a_normal_boot_keeps_them_off() {
        // No switch at all, as in any QEMU run without it.
        let mut io = FakeFwCfg::new(std::vec![(b"etc/boot-fail-wait", 0x20, std::vec![0; 4])]);
        assert!(!self_test_requested(&mut io));
        // The switch set to something else, or empty.
        assert!(!self_test_requested(&mut with_self_test(b"0")));
        assert!(!self_test_requested(&mut with_self_test(b"")));
        // Not QEMU's device: nothing past the signature is read.
        let mut other = with_self_test(b"1");
        other.signature = *b"\xFF\xFF\xFF\xFF";
        assert!(!self_test_requested(&mut other));
        assert_eq!(other.selects, 1);
    }

    #[test]
    fn names_must_match_whole() {
        let mut io = FakeFwCfg::new(std::vec![(
            b"opt/starstruck/selftest-x",
            0x2B,
            b"1".to_vec()
        )]);
        assert!(!self_test_requested(&mut io));
        assert_eq!(find_file(&mut io, &[b'a'; 60]), None);
    }
}
