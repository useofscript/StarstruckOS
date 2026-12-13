//! Pure CPUID capability parsing for x86-64 extended processor state.
//!
//! This module deliberately does not execute CPUID, modify CR0/CR4/XCR0, or
//! enable processor features. Hardware discovery and state activation remain
//! separate privileged operations.

pub const XSAVE_LEGACY_AREA_SIZE: u32 = 512;
pub const XSAVE_HEADER_SIZE: u32 = 64;
pub const XSAVE_MINIMUM_AREA_SIZE: u32 = XSAVE_LEGACY_AREA_SIZE + XSAVE_HEADER_SIZE;
pub const XSTATE_MAX_AREA_SIZE: u32 = 4096;

pub const XCR0_X87: u64 = 1 << 0;
pub const XCR0_SSE: u64 = 1 << 1;
pub const XCR0_AVX: u64 = 1 << 2;
pub const XCR0_LEGACY: u64 = XCR0_X87 | XCR0_SSE;

const CPUID_LEAF1_XSAVE: u32 = 1 << 26;
const CPUID_LEAF1_OSXSAVE: u32 = 1 << 27;

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct XstateCapabilities {
    pub supported_xcr0: u64,
    pub enabled_area_size: u32,
    pub maximum_area_size: u32,
    pub xsave_supported: bool,
    pub osxsave_enabled: bool,
}

/// Parse CPUID leaf 1 ECX and leaf 0xD, subleaf 0 registers.
///
/// Returns None for contradictory or malformed XSAVE reports. A processor
/// that does not advertise XSAVE returns a valid capability record with XSAVE
/// disabled, matching the existing C implementation.
pub const fn parse_capabilities(
    leaf1_ecx: u32,
    leafd0_eax: u32,
    leafd0_ebx: u32,
    leafd0_ecx: u32,
    leafd0_edx: u32,
) -> Option<XstateCapabilities> {
    if leaf1_ecx & CPUID_LEAF1_XSAVE == 0 {
        return if leaf1_ecx & CPUID_LEAF1_OSXSAVE == 0 {
            Some(XstateCapabilities {
                supported_xcr0: 0,
                enabled_area_size: 0,
                maximum_area_size: 0,
                xsave_supported: false,
                osxsave_enabled: false,
            })
        } else {
            None
        };
    }

    let supported = (leafd0_eax as u64) | ((leafd0_edx as u64) << 32);
    if supported & XCR0_X87 == 0
        || leafd0_ecx < XSAVE_MINIMUM_AREA_SIZE
        || leafd0_ebx > leafd0_ecx
    {
        return None;
    }

    Some(XstateCapabilities {
        supported_xcr0: supported,
        enabled_area_size: leafd0_ebx,
        maximum_area_size: leafd0_ecx,
        xsave_supported: true,
        osxsave_enabled: leaf1_ecx & CPUID_LEAF1_OSXSAVE != 0,
    })
}

/// Whether XSAVE can preserve both the legacy x87 and SSE state components.
pub const fn supports_x87_sse(capabilities: &XstateCapabilities) -> bool {
    capabilities.xsave_supported
        && capabilities.supported_xcr0 & XCR0_LEGACY == XCR0_LEGACY
        && capabilities.maximum_area_size >= XSAVE_MINIMUM_AREA_SIZE
}

#[cfg(test)]
mod tests {
    use super::*;

    const XSAVE: u32 = 1 << 26;
    const OSXSAVE: u32 = 1 << 27;

    #[test]
    fn parses_xsave_and_osxsave_capabilities() {
        let caps = parse_capabilities(XSAVE | OSXSAVE, 0x3, 576, 832, 0).unwrap();
        assert!(caps.xsave_supported);
        assert!(caps.osxsave_enabled);
        assert_eq!(caps.supported_xcr0, 0x3);
        assert_eq!(caps.enabled_area_size, 576);
        assert_eq!(caps.maximum_area_size, 832);
        assert!(supports_x87_sse(&caps));
    }

    #[test]
    fn distinguishes_hardware_support_from_os_enablement() {
        let caps = parse_capabilities(XSAVE, 0x7, 160, 1024, 0).unwrap();
        assert!(caps.xsave_supported);
        assert!(!caps.osxsave_enabled);
        assert!(supports_x87_sse(&caps));
    }

    #[test]
    fn accepts_processors_without_xsave() {
        let caps = parse_capabilities(0, 0, 0, 0, 0).unwrap();
        assert_eq!(caps, XstateCapabilities::default());
        assert!(!supports_x87_sse(&caps));
    }

    #[test]
    fn rejects_osxsave_without_xsave() {
        assert_eq!(parse_capabilities(OSXSAVE, 0, 0, 0, 0), None);
    }

    #[test]
    fn rejects_missing_x87_component() {
        assert_eq!(parse_capabilities(XSAVE, 0, 576, 832, 0), None);
    }

    #[test]
    fn rejects_inconsistent_area_sizes() {
        assert_eq!(parse_capabilities(XSAVE, 0x3, 832, 576, 0), None);
        assert_eq!(parse_capabilities(XSAVE, 0x3, 576, 575, 0), None);
    }

    #[test]
    fn x87_only_support_does_not_claim_sse_state_support() {
        let caps = parse_capabilities(XSAVE, 0x1, 576, 832, 0).unwrap();
        assert!(!supports_x87_sse(&caps));
    }

    #[test]
    fn preserves_high_supported_xcr0_bits() {
        let caps = parse_capabilities(XSAVE, 0x3, 576, 832, 1).unwrap();
        assert_eq!(caps.supported_xcr0, (1_u64 << 32) | 0x3);
    }
}
