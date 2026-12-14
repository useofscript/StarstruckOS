//! Narrow C ABI for the pure Rust xstate selection policy.
//!
//! This adapter performs no CPU instructions or privileged state changes.
//! Callers supply validated CPUID facts and the observed save-area sizes.

use crate::xstate::{
    select_configuration, XstateCapabilities, XstateMode, XstateSelectionInput,
};

pub const FLAG_FXSR_SUPPORTED: u32 = 1 << 0;
pub const FLAG_SSE_SUPPORTED: u32 = 1 << 1;
pub const FLAG_AVX_CPU_SUPPORTED: u32 = 1 << 2;
pub const FLAG_XSAVE_SUPPORTED: u32 = 1 << 3;

pub const MODE_FXSAVE: u32 = 0;
pub const MODE_XSAVE: u32 = 1;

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
