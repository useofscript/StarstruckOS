//! Narrow C ABI for the pure Rust xstate selection policy.
//!
//! This adapter performs no CPU instructions or privileged state changes.
//! Callers supply validated CPUID facts and the observed save-area sizes.

use crate::xstate::{XstateCapabilities, XstateMode, XstateSelectionInput, select_configuration};

pub const FLAG_FXSR_SUPPORTED: u32 = 1 << 0;
pub const FLAG_SSE_SUPPORTED: u32 = 1 << 1;
pub const FLAG_AVX_CPU_SUPPORTED: u32 = 1 << 2;
pub const FLAG_XSAVE_SUPPORTED: u32 = 1 << 3;

pub const MODE_FXSAVE: u32 = 0;
pub const MODE_XSAVE: u32 = 1;

const CPUID_LEAF1_XSAVE: u32 = 1 << 26;
const CPUID_LEAF1_AVX: u32 = 1 << 28;
const CPUID_LEAF1_FXSR: u32 = 1 << 24;
const CPUID_LEAF1_SSE: u32 = 1 << 25;
const CPUID_LEAFD_AVX: u64 = 1 << 2;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct XstateHardwareFacts {
    pub flags: u32,
    pub maximum_basic_leaf: u32,
    pub supported_xcr0: u64,
    pub maximum_area_size: u32,
    pub avx_component_size: u32,
    pub avx_component_offset: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct XstateSelectionFfiInput {
    pub flags: u32,
    pub maximum_basic_leaf: u32,
    pub avx_component_size: u32,
    pub avx_component_offset: u32,
    pub legacy_area_size: u32,
    pub avx_area_size: u32,
    pub supported_xcr0: u64,
    pub maximum_area_size: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct XstateSelectionFfiOutput {
    pub mode: u32,
    pub area_size: u32,
    pub xcr0_mask: u64,
}

/// Apply the pure Rust xstate policy through a stable C ABI.
///
/// Returns 1 and writes the output on success. Returns 0 when the baseline
/// FXSR/SSE features are unavailable or either pointer is null.
///
/// # Safety
/// The input and output pointers must be valid, properly aligned instances
/// of their respective C-compatible structures for the duration of the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_xstate_select(
    input: *const XstateSelectionFfiInput,
    output: *mut XstateSelectionFfiOutput,
) -> u32 {
    if input.is_null() || output.is_null() {
        return 0;
    }

    // SAFETY: The caller guarantees valid, aligned pointers as documented.
    let input = unsafe { input.read() };
    let capabilities = XstateCapabilities {
        supported_xcr0: input.supported_xcr0,
        enabled_area_size: input.legacy_area_size,
        maximum_area_size: input.maximum_area_size,
        xsave_supported: input.flags & FLAG_XSAVE_SUPPORTED != 0,
        osxsave_enabled: false,
    };
    let selection = XstateSelectionInput {
        fxsr_supported: input.flags & FLAG_FXSR_SUPPORTED != 0,
        sse_supported: input.flags & FLAG_SSE_SUPPORTED != 0,
        maximum_basic_leaf: input.maximum_basic_leaf,
        avx_cpu_supported: input.flags & FLAG_AVX_CPU_SUPPORTED != 0,
        avx_component_size: input.avx_component_size,
        avx_component_offset: input.avx_component_offset,
        legacy_area_size: input.legacy_area_size,
        avx_area_size: input.avx_area_size,
    };

    let Some(configuration) = select_configuration(&capabilities, &selection) else {
        return 0;
    };
    let result = XstateSelectionFfiOutput {
        mode: match configuration.mode {
            XstateMode::Fxsave => MODE_FXSAVE,
            XstateMode::Xsave => MODE_XSAVE,
        },
        area_size: configuration.area_size,
        xcr0_mask: configuration.xcr0_mask,
    };

    // SAFETY: The caller guarantees a valid writable output pointer.
    unsafe { output.write(result) };
    1
}


/// Discover xstate-related CPUID facts on the bootstrap processor.
///
/// Returns 1 and writes the result when the required CPUID leaves are
/// available. Returns 0 for a null output pointer or a missing leaf 1.
///
/// # Safety
/// The output pointer must reference a valid, properly aligned writable
/// XstateHardwareFacts structure for the duration of the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_xstate_discover(
    output: *mut XstateHardwareFacts,
) -> u32 {
    if output.is_null() {
        return 0;
    }

    #[cfg(target_arch = "x86_64")]
    {
        // SAFETY: CPUID leaf 0 is always available in long mode.
        let basic = unsafe { core::arch::x86_64::__cpuid_count(0, 0) };
        if basic.eax < 1 {
            return 0;
        }

        // SAFETY: The maximum basic leaf advertises leaf 1 support.
        let leaf1 = unsafe { core::arch::x86_64::__cpuid_count(1, 0) };
        let mut facts = XstateHardwareFacts {
            flags: 0,
            maximum_basic_leaf: basic.eax,
            supported_xcr0: 0,
            maximum_area_size: 0,
            avx_component_size: 0,
            avx_component_offset: 0,
        };

        if leaf1.edx & CPUID_LEAF1_FXSR != 0 {
            facts.flags |= FLAG_FXSR_SUPPORTED;
        }
        if leaf1.edx & CPUID_LEAF1_SSE != 0 {
            facts.flags |= FLAG_SSE_SUPPORTED;
        }
        if leaf1.ecx & CPUID_LEAF1_AVX != 0 {
            facts.flags |= FLAG_AVX_CPU_SUPPORTED;
        }
        if leaf1.ecx & CPUID_LEAF1_XSAVE != 0 {
            facts.flags |= FLAG_XSAVE_SUPPORTED;
        }

        if facts.maximum_basic_leaf >= 0xD
            && facts.flags & FLAG_XSAVE_SUPPORTED != 0
        {
            // SAFETY: CPUID leaf D is advertised and XSAVE is supported.
            let leafd0 = unsafe { core::arch::x86_64::__cpuid_count(0xD, 0) };
            facts.supported_xcr0 =
                (leafd0.eax as u64) | ((leafd0.edx as u64) << 32);
            facts.maximum_area_size = leafd0.ecx;

            if facts.flags & FLAG_AVX_CPU_SUPPORTED != 0
                && facts.supported_xcr0 & CPUID_LEAFD_AVX != 0
            {
                // SAFETY: The AVX state component is advertised in leaf D.
                let leafd2 = unsafe { core::arch::x86_64::__cpuid_count(0xD, 2) };
                facts.avx_component_size = leafd2.eax;
                facts.avx_component_offset = leafd2.ebx;
            }
        }

        // SAFETY: The caller guarantees a valid writable output pointer.
        unsafe { output.write(facts) };
        1
    }

    #[cfg(not(target_arch = "x86_64"))]
    {
        0
    }
}

/// Read CPUID leaf D's enabled xstate area size after the caller has selected
/// XCR0 and enabled CR4.OSXSAVE. This function does not modify CPU state.
#[unsafe(no_mangle)]
pub extern "C" fn starstruck_rust_xstate_read_enabled_area_size() -> u32 {
    #[cfg(target_arch = "x86_64")]
    {
        // SAFETY: CPUID leaf 0 is always available in long mode.
        let basic = unsafe { core::arch::x86_64::__cpuid_count(0, 0) };
        if basic.eax < 0xD {
            return 0;
        }

        // SAFETY: Leaf 1 is available because basic.eax >= 0xD.
        let leaf1 = unsafe { core::arch::x86_64::__cpuid_count(1, 0) };
        if leaf1.ecx & CPUID_LEAF1_XSAVE == 0 {
            return 0;
        }

        // SAFETY: Leaf D is advertised and XSAVE is supported.
        unsafe { core::arch::x86_64::__cpuid_count(0xD, 0) }.ebx
    }

    #[cfg(not(target_arch = "x86_64"))]
    {
        0
    }
}
