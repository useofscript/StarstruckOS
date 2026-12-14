//! C ABI for xstate policy and bootstrap CPUID discovery.
//!
//! This module reads CPUID, applies pure policy, and exposes narrow privileged
//! register operations with explicit capability and sequencing checks.

use crate::xstate::{
    XCR0_LEGACY, XstateCapabilities, XstateMode, XstateSelectionInput, select_configuration,
    valid_xcr0_selection,
};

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
pub unsafe extern "C" fn starstruck_rust_xstate_discover(output: *mut XstateHardwareFacts) -> u32 {
    if output.is_null() {
        return 0;
    }

    #[cfg(target_arch = "x86_64")]
    {
        // SAFETY: CPUID leaf 0 is always available in long mode.
        let basic = core::arch::x86_64::__cpuid_count(0, 0);
        if basic.eax < 1 {
            return 0;
        }

        // SAFETY: The maximum basic leaf advertises leaf 1 support.
        let leaf1 = core::arch::x86_64::__cpuid_count(1, 0);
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

        if facts.maximum_basic_leaf >= 0xD && facts.flags & FLAG_XSAVE_SUPPORTED != 0 {
            // SAFETY: CPUID leaf D is advertised and XSAVE is supported.
            let leafd0 = core::arch::x86_64::__cpuid_count(0xD, 0);
            facts.supported_xcr0 = (leafd0.eax as u64) | ((leafd0.edx as u64) << 32);
            facts.maximum_area_size = leafd0.ecx;

            if facts.flags & FLAG_AVX_CPU_SUPPORTED != 0
                && facts.supported_xcr0 & CPUID_LEAFD_AVX != 0
            {
                // SAFETY: The AVX state component is advertised in leaf D.
                let leafd2 = core::arch::x86_64::__cpuid_count(0xD, 2);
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
        let basic = core::arch::x86_64::__cpuid_count(0, 0);
        if basic.eax < 0xD {
            return 0;
        }

        // SAFETY: Leaf 1 is available because basic.eax >= 0xD.
        let leaf1 = core::arch::x86_64::__cpuid_count(1, 0);
        if leaf1.ecx & CPUID_LEAF1_XSAVE == 0 {
            return 0;
        }

        // SAFETY: Leaf D is advertised and XSAVE is supported.
        core::arch::x86_64::__cpuid_count(0xD, 0).ebx
    }

    #[cfg(not(target_arch = "x86_64"))]
    {
        0
    }
}

const CR0_MP: u64 = 1 << 1;
const CR0_EM: u64 = 1 << 2;
const CR0_NE: u64 = 1 << 5;
const CR0_TS: u64 = 1 << 3;
const CR4_OSFXSR: u64 = 1 << 9;
const CR4_OSXMMEXCPT: u64 = 1 << 10;
const CR4_OSXSAVE: u64 = 1 << 18;

/// Configure the legacy x87/SSE execution baseline.
///
/// # Safety
/// Must be called at CPL0 during bootstrap before task execution begins.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_xstate_prepare_legacy() -> u32 {
    #[cfg(target_arch = "x86_64")]
    {
        let cr0: u64;
        // SAFETY: The caller guarantees CPL0 execution.
        unsafe { core::arch::asm!("mov {}, cr0", out(reg) cr0, options(nostack)) };
        let cr0 = (cr0 & !(CR0_EM | CR0_TS)) | CR0_MP | CR0_NE;
        // SAFETY: The caller guarantees CPL0 execution.
        unsafe { core::arch::asm!("mov cr0, {}", in(reg) cr0, options(nostack)) };

        let cr4: u64;
        // SAFETY: The caller guarantees CPL0 execution.
        unsafe { core::arch::asm!("mov {}, cr4", out(reg) cr4, options(nostack)) };
        let cr4 = (cr4 & !CR4_OSXSAVE) | CR4_OSFXSR | CR4_OSXMMEXCPT;
        // SAFETY: The caller guarantees CPL0 execution.
        unsafe { core::arch::asm!("mov cr4, {}", in(reg) cr4, options(nostack)) };
        1
    }

    #[cfg(not(target_arch = "x86_64"))]
    {
        0
    }
}

/// Enable CR4.OSXSAVE after verifying the CPU's legacy XSAVE capability.
///
/// # Safety
/// Must be called at CPL0 during bootstrap before XSETBV or task execution.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_xstate_enable_osxsave() -> u32 {
    #[cfg(target_arch = "x86_64")]
    {
        let basic = core::arch::x86_64::__cpuid_count(0, 0);
        if basic.eax < 0xD {
            return 0;
        }
        let leaf1 = core::arch::x86_64::__cpuid_count(1, 0);
        if leaf1.ecx & CPUID_LEAF1_XSAVE == 0 {
            return 0;
        }
        let leafd0 = core::arch::x86_64::__cpuid_count(0xD, 0);
        let supported = (leafd0.eax as u64) | ((leafd0.edx as u64) << 32);
        if supported & XCR0_LEGACY != XCR0_LEGACY
            || leafd0.ecx < crate::xstate::XSAVE_MINIMUM_AREA_SIZE
        {
            return 0;
        }

        let cr4: u64;
        // SAFETY: The caller guarantees CPL0 execution.
        unsafe { core::arch::asm!("mov {}, cr4", out(reg) cr4, options(nostack)) };
        // SAFETY: The caller guarantees CPL0 execution and the hardware
        // capability checks above establish that OSXSAVE can be enabled.
        unsafe {
            core::arch::asm!(
                "mov cr4, {}",
                in(reg) (cr4 | CR4_OSXSAVE),
                options(nostack)
            )
        };
        1
    }

    #[cfg(not(target_arch = "x86_64"))]
    {
        0
    }
}

/// Disable CR4.OSXSAVE after the caller has restored the legacy XCR0 mask.
///
/// # Safety
/// Must be called at CPL0.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_xstate_disable_osxsave() -> u32 {
    #[cfg(target_arch = "x86_64")]
    {
        let cr4: u64;
        // SAFETY: The caller guarantees CPL0 execution.
        unsafe { core::arch::asm!("mov {}, cr4", out(reg) cr4, options(nostack)) };
        // SAFETY: The caller guarantees CPL0 execution.
        unsafe {
            core::arch::asm!(
                "mov cr4, {}",
                in(reg) (cr4 & !CR4_OSXSAVE),
                options(nostack)
            )
        };
        1
    }

    #[cfg(not(target_arch = "x86_64"))]
    {
        0
    }
}

/// Write a kernel-approved XCR0 mask after validating both capability reports.
///
/// # Safety
/// Must be called at CPL0 with CR4.OSXSAVE enabled and before task execution.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_xstate_write_xcr0(mask: u64, supported_xcr0: u64) -> u32 {
    if !valid_xcr0_selection(mask, supported_xcr0) {
        return 0;
    }

    #[cfg(target_arch = "x86_64")]
    {
        let cr4: u64;
        // SAFETY: The caller guarantees CPL0 execution.
        unsafe { core::arch::asm!("mov {}, cr4", out(reg) cr4, options(nostack)) };
        if cr4 & CR4_OSXSAVE == 0 {
            return 0;
        }

        let basic = core::arch::x86_64::__cpuid_count(0, 0);
        if basic.eax < 0xD {
            return 0;
        }
        let leaf1 = core::arch::x86_64::__cpuid_count(1, 0);
        if leaf1.ecx & CPUID_LEAF1_XSAVE == 0 {
            return 0;
        }
        let leafd0 = core::arch::x86_64::__cpuid_count(0xD, 0);
        let hardware_supported = (leafd0.eax as u64) | ((leafd0.edx as u64) << 32);
        if !valid_xcr0_selection(mask, hardware_supported) {
            return 0;
        }

        // SAFETY: CPL0, OSXSAVE, and both hardware and caller capability masks
        // have been validated for this exact legacy-or-AVX selection.
        unsafe {
            core::arch::asm!(
                "xsetbv",
                in("ecx") 0_u32,
                in("eax") mask as u32,
                in("edx") (mask >> 32) as u32,
                options(nostack)
            )
        };
        1
    }

    #[cfg(not(target_arch = "x86_64"))]
    {
        0
    }
}


const fn selection_output(configuration: crate::xstate::XstateConfiguration) -> XstateSelectionFfiOutput {
    XstateSelectionFfiOutput {
        mode: match configuration.mode {
            XstateMode::Fxsave => MODE_FXSAVE,
            XstateMode::Xsave => MODE_XSAVE,
        },
        area_size: configuration.area_size,
        xcr0_mask: configuration.xcr0_mask,
    }
}

/// Restore the safe FXSAVE configuration after XSAVE setup has begun.
///
/// # Safety
/// Must be called at CPL0 while CR4.OSXSAVE is enabled or after a failed
/// XSETBV attempt that left the legacy XCR0 mask active.
unsafe fn restore_fxsave_configuration(supported_xcr0: u64) {
    // SAFETY: The caller guarantees CPL0 and this helper restores only the
    // already-validated x87/SSE legacy mask before disabling OSXSAVE.
    let _ = unsafe { starstruck_rust_xstate_write_xcr0(XCR0_LEGACY, supported_xcr0) };
    // SAFETY: The caller guarantees CPL0 execution.
    let _ = unsafe { starstruck_rust_xstate_disable_osxsave() };
}

/// Initialize x87/SSE and select the kernel's FXSAVE, XSAVE, or AVX state mode.
///
/// This is the complete bootstrap xstate initialization path. It discovers
/// hardware capabilities, prepares the legacy baseline, enables OSXSAVE only
/// when supported, measures actual enabled save-area sizes, and applies the
/// pure Rust selection policy. It never enables state components beyond
/// x87/SSE/AVX.
///
/// # Safety
/// Must be called exactly once at CPL0 on the bootstrap processor before any
/// task is initialized or any FXSAVE/XSAVE instruction is executed. The output
/// pointer must reference a valid, properly aligned writable structure.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_xstate_initialize(
    output: *mut XstateSelectionFfiOutput,
) -> u32 {
    if output.is_null() {
        return 0;
    }

    #[cfg(target_arch = "x86_64")]
    {
        let mut hardware = XstateHardwareFacts::default();
        // SAFETY: The caller guarantees a valid output buffer for this FFI call.
        if unsafe { starstruck_rust_xstate_discover(&mut hardware) } == 0 {
            return 0;
        }

        let baseline = FLAG_FXSR_SUPPORTED | FLAG_SSE_SUPPORTED;
        if hardware.flags & baseline != baseline {
            return 0;
        }

        // SAFETY: This initializer's contract guarantees CPL0 bootstrap context.
        if unsafe { starstruck_rust_xstate_prepare_legacy() } == 0 {
            return 0;
        }

        let fallback = crate::xstate::XstateConfiguration::fxsave();
        if hardware.maximum_basic_leaf < 0xD
            || hardware.flags & FLAG_XSAVE_SUPPORTED == 0
            || hardware.supported_xcr0 & XCR0_LEGACY != XCR0_LEGACY
            || hardware.maximum_area_size < crate::xstate::XSAVE_MINIMUM_AREA_SIZE
        {
            // SAFETY: The legacy baseline is active and OSXSAVE remains clear.
            unsafe { output.write(selection_output(fallback)) };
            return 1;
        }

        // SAFETY: Capability checks above establish legacy XSAVE support.
        if unsafe { starstruck_rust_xstate_enable_osxsave() } == 0 {
            // SAFETY: CPL0 is guaranteed; clearing an already-clear bit is safe.
            let _ = unsafe { starstruck_rust_xstate_disable_osxsave() };
            unsafe { output.write(selection_output(fallback)) };
            return 1;
        }

        // SAFETY: The hardware and supported mask were both validated above.
        if unsafe {
            starstruck_rust_xstate_write_xcr0(XCR0_LEGACY, hardware.supported_xcr0)
        } == 0
        {
            // SAFETY: CPL0 is guaranteed; no task has been initialized yet.
            let _ = unsafe { starstruck_rust_xstate_disable_osxsave() };
            unsafe { output.write(selection_output(fallback)) };
            return 1;
        }

        let legacy_area_size = starstruck_rust_xstate_read_enabled_area_size();
        let capabilities = XstateCapabilities {
            supported_xcr0: hardware.supported_xcr0,
            enabled_area_size: legacy_area_size,
            maximum_area_size: hardware.maximum_area_size,
            xsave_supported: true,
            osxsave_enabled: false,
        };
        let mut selection = XstateSelectionInput {
            fxsr_supported: hardware.flags & FLAG_FXSR_SUPPORTED != 0,
            sse_supported: hardware.flags & FLAG_SSE_SUPPORTED != 0,
            maximum_basic_leaf: hardware.maximum_basic_leaf,
            avx_cpu_supported: hardware.flags & FLAG_AVX_CPU_SUPPORTED != 0,
            avx_component_size: hardware.avx_component_size,
            avx_component_offset: hardware.avx_component_offset,
            legacy_area_size,
            avx_area_size: crate::xstate::XSAVE_MINIMUM_AREA_SIZE,
        };

        let Some(candidate) = select_configuration(&capabilities, &selection) else {
            // SAFETY: CPL0 is guaranteed; restore legacy state before returning.
            unsafe { restore_fxsave_configuration(hardware.supported_xcr0) };
            return 0;
        };

        if candidate.mode == XstateMode::Fxsave {
            // SAFETY: CPL0 is guaranteed; restore legacy state before fallback.
            unsafe { restore_fxsave_configuration(hardware.supported_xcr0) };
            unsafe { output.write(selection_output(fallback)) };
            return 1;
        }

        let mut selected = candidate;
        let mut avx_area_size = 0;
        if candidate.xcr0_mask & crate::xstate::XCR0_AVX != 0 {
            // SAFETY: Candidate mask is restricted by the pure policy and
            // revalidated against live hardware by the XCR0 writer.
            if unsafe {
                starstruck_rust_xstate_write_xcr0(
                    candidate.xcr0_mask,
                    hardware.supported_xcr0,
                )
            } != 0
            {
                avx_area_size = starstruck_rust_xstate_read_enabled_area_size();
            }
        }

        selection.avx_area_size = avx_area_size;
        let Some(final_configuration) = select_configuration(&capabilities, &selection) else {
            // SAFETY: CPL0 is guaranteed; restore legacy state before returning.
            unsafe { restore_fxsave_configuration(hardware.supported_xcr0) };
            return 0;
        };

        if final_configuration.mode == XstateMode::Fxsave {
            // SAFETY: CPL0 is guaranteed; restore legacy state before fallback.
            unsafe { restore_fxsave_configuration(hardware.supported_xcr0) };
            unsafe { output.write(selection_output(fallback)) };
            return 1;
        }

        if final_configuration.xcr0_mask != selected.xcr0_mask {
            // SAFETY: The final mask is restricted to supported legacy/AVX bits.
            if unsafe {
                starstruck_rust_xstate_write_xcr0(
                    final_configuration.xcr0_mask,
                    hardware.supported_xcr0,
                )
            } == 0
            {
                // SAFETY: CPL0 is guaranteed; restore legacy state before fallback.
                unsafe { restore_fxsave_configuration(hardware.supported_xcr0) };
                unsafe { output.write(selection_output(fallback)) };
                return 1;
            }
        }

        selected = final_configuration;
        // SAFETY: The caller guarantees a valid writable output pointer.
        unsafe { output.write(selection_output(selected)) };
        1
    }

    #[cfg(not(target_arch = "x86_64"))]
    {
        0
    }
}
