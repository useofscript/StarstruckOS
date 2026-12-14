//! Pure CPUID capability parsing and x86-64 extended-state policy.
//!
//! This module deliberately does not execute CPUID, modify CR0/CR4/XCR0, or
//! enable processor features. Hardware discovery and state activation remain
//! separate privileged operations.

pub const XSAVE_LEGACY_AREA_SIZE: u32 = 512;
pub const XSAVE_HEADER_SIZE: u32 = 64;
pub const XSAVE_MINIMUM_AREA_SIZE: u32 = XSAVE_LEGACY_AREA_SIZE + XSAVE_HEADER_SIZE;
/// Must match STARSTRUCK_X64_XSTATE_MAX_AREA_SIZE in kernel/x86_64/xstate.h.
/// x87+SSE+AVX need 832 bytes; larger reported sizes fall back (see
/// `select_configuration`).
pub const XSTATE_MAX_AREA_SIZE: u32 = 1024;
pub const AVX_STATE_SIZE: u32 = 256;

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
    if supported & XCR0_X87 == 0 || leafd0_ecx < XSAVE_MINIMUM_AREA_SIZE || leafd0_ebx > leafd0_ecx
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
///
/// This reports hardware capability. It does not imply that CR4.OSXSAVE has
/// been enabled; that is a separate privileged initialization step.
pub const fn supports_x87_sse(capabilities: &XstateCapabilities) -> bool {
    capabilities.xsave_supported
        && capabilities.supported_xcr0 & XCR0_LEGACY == XCR0_LEGACY
        && capabilities.maximum_area_size >= XSAVE_MINIMUM_AREA_SIZE
}

/// Validate the only XCR0 combinations currently supported by the kernel.
///
/// The kernel deliberately enables either x87/SSE or x87/SSE/AVX. Other
/// processor state components remain disabled until task-state preservation
/// and interrupt handling explicitly support them.
pub const fn valid_xcr0_selection(mask: u64, supported_xcr0: u64) -> bool {
    (mask == XCR0_LEGACY || mask == (XCR0_LEGACY | XCR0_AVX)) && mask & supported_xcr0 == mask
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum XstateMode {
    Fxsave,
    Xsave,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct XstateConfiguration {
    pub mode: XstateMode,
    pub area_size: u32,
    pub xcr0_mask: u64,
}

impl XstateConfiguration {
    pub const fn fxsave() -> Self {
        Self {
            mode: XstateMode::Fxsave,
            area_size: XSAVE_LEGACY_AREA_SIZE,
            xcr0_mask: XCR0_LEGACY,
        }
    }
}

/// CPUID facts and post-XCR0 area sizes needed by the existing C initializer.
///
/// The two area sizes are the CPUID leaf 0xD subleaf 0 EBX values observed
/// after selecting the corresponding XCR0 mask. The caller must obtain them
/// without enabling unsupported state components.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct XstateSelectionInput {
    pub fxsr_supported: bool,
    pub sse_supported: bool,
    pub maximum_basic_leaf: u32,
    pub avx_cpu_supported: bool,
    pub avx_component_size: u32,
    pub avx_component_offset: u32,
    pub legacy_area_size: u32,
    pub avx_area_size: u32,
}

const fn valid_area_size(size: u32) -> bool {
    size >= XSAVE_MINIMUM_AREA_SIZE && size <= XSTATE_MAX_AREA_SIZE
}

/// Select FXSAVE or XSAVE policy without executing privileged instructions.
///
/// None means the processor lacks the FXSR/SSE baseline required by the
/// current kernel. Otherwise, invalid or unavailable XSAVE/AVX capabilities
/// conservatively fall back to the existing FXSAVE or legacy XSAVE mode.
pub const fn select_configuration(
    capabilities: &XstateCapabilities,
    input: &XstateSelectionInput,
) -> Option<XstateConfiguration> {
    if !input.fxsr_supported || !input.sse_supported {
        return None;
    }

    let fallback = XstateConfiguration::fxsave();
    if input.maximum_basic_leaf < 0xD || !supports_x87_sse(capabilities) {
        return Some(fallback);
    }

    let avx_component_valid = input.avx_cpu_supported
        && capabilities.supported_xcr0 & XCR0_AVX != 0
        && input.avx_component_size >= AVX_STATE_SIZE
        && input.avx_component_offset >= XSAVE_MINIMUM_AREA_SIZE
        && input.avx_component_offset <= XSTATE_MAX_AREA_SIZE
        && input.avx_component_size <= XSTATE_MAX_AREA_SIZE - input.avx_component_offset;

    if avx_component_valid && valid_area_size(input.avx_area_size) {
        return Some(XstateConfiguration {
            mode: XstateMode::Xsave,
            area_size: input.avx_area_size,
            xcr0_mask: XCR0_LEGACY | XCR0_AVX,
        });
    }

    if valid_area_size(input.legacy_area_size) {
        Some(XstateConfiguration {
            mode: XstateMode::Xsave,
            area_size: input.legacy_area_size,
            xcr0_mask: XCR0_LEGACY,
        })
    } else {
        Some(fallback)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const XSAVE: u32 = 1 << 26;
    const OSXSAVE: u32 = 1 << 27;

    fn capabilities(supported_xcr0: u64, maximum_area_size: u32) -> XstateCapabilities {
        XstateCapabilities {
            supported_xcr0,
            enabled_area_size: XSAVE_MINIMUM_AREA_SIZE,
            maximum_area_size,
            xsave_supported: true,
            osxsave_enabled: false,
        }
    }

    fn selection_input() -> XstateSelectionInput {
        XstateSelectionInput {
            fxsr_supported: true,
            sse_supported: true,
            maximum_basic_leaf: 0xD,
            avx_cpu_supported: true,
            avx_component_size: AVX_STATE_SIZE,
            avx_component_offset: XSAVE_MINIMUM_AREA_SIZE,
            legacy_area_size: XSAVE_MINIMUM_AREA_SIZE,
            avx_area_size: 832,
        }
    }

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

    #[test]
    fn selects_avx_only_when_cpu_component_and_area_are_valid() {
        let caps = capabilities(XCR0_LEGACY | XCR0_AVX, 1024);
        let selected = select_configuration(&caps, &selection_input()).unwrap();
        assert_eq!(
            selected,
            XstateConfiguration {
                mode: XstateMode::Xsave,
                area_size: 832,
                xcr0_mask: XCR0_LEGACY | XCR0_AVX,
            }
        );
    }

    #[test]
    fn selects_legacy_xsave_when_avx_is_not_advertised() {
        let caps = capabilities(XCR0_LEGACY, 1024);
        let selected = select_configuration(&caps, &selection_input()).unwrap();
        assert_eq!(
            selected,
            XstateConfiguration {
                mode: XstateMode::Xsave,
                area_size: 576,
                xcr0_mask: XCR0_LEGACY,
            }
        );
    }

    #[test]
    fn rejects_avx_component_metadata_outside_safe_bounds() {
        let caps = capabilities(XCR0_LEGACY | XCR0_AVX, 1024);
        let mut input = selection_input();
        input.avx_component_size = AVX_STATE_SIZE - 1;
        assert_eq!(
            select_configuration(&caps, &input).unwrap().xcr0_mask,
            XCR0_LEGACY
        );

        input = selection_input();
        input.avx_component_offset = XSTATE_MAX_AREA_SIZE + 1;
        assert_eq!(
            select_configuration(&caps, &input).unwrap().xcr0_mask,
            XCR0_LEGACY
        );
    }

    #[test]
    fn falls_back_to_legacy_when_avx_area_is_too_large() {
        let caps = capabilities(XCR0_LEGACY | XCR0_AVX, 8192);
        let mut input = selection_input();
        input.avx_area_size = XSTATE_MAX_AREA_SIZE + 1;
        let selected = select_configuration(&caps, &input).unwrap();
        assert_eq!(selected.xcr0_mask, XCR0_LEGACY);
        assert_eq!(selected.area_size, XSAVE_MINIMUM_AREA_SIZE);
    }

    #[test]
    fn falls_back_to_fxsave_when_legacy_area_is_invalid() {
        let caps = capabilities(XCR0_LEGACY | XCR0_AVX, 8192);
        let mut input = selection_input();
        input.avx_area_size = XSTATE_MAX_AREA_SIZE + 1;
        input.legacy_area_size = XSTATE_MAX_AREA_SIZE + 1;
        assert_eq!(
            select_configuration(&caps, &input).unwrap(),
            XstateConfiguration::fxsave()
        );
    }

    #[test]
    fn falls_back_to_fxsave_when_xsave_or_leaf_d_is_unavailable() {
        let caps = XstateCapabilities::default();
        let mut input = selection_input();
        input.maximum_basic_leaf = 0xC;
        assert_eq!(
            select_configuration(&caps, &input).unwrap(),
            XstateConfiguration::fxsave()
        );
        input.maximum_basic_leaf = 0xD;
        assert_eq!(
            select_configuration(&caps, &input).unwrap(),
            XstateConfiguration::fxsave()
        );
    }

    #[test]
    fn validates_only_supported_legacy_and_avx_xcr0_masks() {
        assert!(valid_xcr0_selection(XCR0_LEGACY, XCR0_LEGACY));
        assert!(valid_xcr0_selection(
            XCR0_LEGACY | XCR0_AVX,
            XCR0_LEGACY | XCR0_AVX
        ));
        assert!(!valid_xcr0_selection(XCR0_X87, XCR0_LEGACY));
        assert!(!valid_xcr0_selection(XCR0_LEGACY | XCR0_AVX, XCR0_LEGACY));
        assert!(!valid_xcr0_selection(XCR0_LEGACY | (1 << 5), u64::MAX));
    }

    #[test]
    fn requires_fxsr_and_sse_baseline() {
        let caps = capabilities(XCR0_LEGACY | XCR0_AVX, 1024);
        let mut input = selection_input();
        input.fxsr_supported = false;
        assert_eq!(select_configuration(&caps, &input), None);
        input.fxsr_supported = true;
        input.sse_supported = false;
        assert_eq!(select_configuration(&caps, &input), None);
    }
}
