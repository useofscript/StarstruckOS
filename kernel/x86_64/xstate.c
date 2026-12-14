#include "xstate.h"

#include <stddef.h>

#define CPUID_LEAF1_XSAVE (1U << 26)
#define CPUID_LEAF1_OSXSAVE (1U << 27)

_Static_assert(
    offsetof(struct starstruck_rust_xstate_hardware_facts, supported_xcr0) == 8U,
    "Rust xstate hardware facts ABI alignment changed");
_Static_assert(
    sizeof(struct starstruck_rust_xstate_hardware_facts) == 32U,
    "Rust xstate hardware facts ABI size changed");
_Static_assert(
    offsetof(struct starstruck_rust_xstate_selection_input, supported_xcr0) == 24U,
    "Rust xstate input ABI alignment changed");
_Static_assert(
    sizeof(struct starstruck_rust_xstate_selection_input) == 40U,
    "Rust xstate input ABI size changed");
_Static_assert(
    sizeof(struct starstruck_rust_xstate_selection_output) == 16U,
    "Rust xstate output ABI size changed");

uint32_t starstruck_x64_xstate_mode = STARSTRUCK_X64_XSTATE_FXSAVE;
uint32_t starstruck_x64_xstate_area_size = STARSTRUCK_X64_XSAVE_LEGACY_AREA_SIZE;
uint64_t starstruck_x64_xstate_mask = STARSTRUCK_X64_XCR0_LEGACY;

int starstruck_x64_xstate_parse_capabilities(
    uint32_t leaf1_ecx,
    uint32_t leafd0_eax,
    uint32_t leafd0_ebx,
    uint32_t leafd0_ecx,
    uint32_t leafd0_edx,
    struct starstruck_x64_xstate_capabilities *capabilities)
{
    uint64_t supported;

    if (capabilities == NULL)
        return 0;
    capabilities->supported_xcr0 = 0U;
    capabilities->enabled_area_size = 0U;
    capabilities->maximum_area_size = 0U;
    capabilities->xsave_supported = 0U;
    capabilities->osxsave_enabled = 0U;

    if ((leaf1_ecx & CPUID_LEAF1_XSAVE) == 0U)
        return (leaf1_ecx & CPUID_LEAF1_OSXSAVE) == 0U;

    supported = (uint64_t)leafd0_eax | ((uint64_t)leafd0_edx << 32);
    if ((supported & STARSTRUCK_X64_XCR0_X87) == 0U ||
        leafd0_ecx < STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE ||
        leafd0_ebx > leafd0_ecx)
        return 0;

    capabilities->supported_xcr0 = supported;
    capabilities->enabled_area_size = leafd0_ebx;
    capabilities->maximum_area_size = leafd0_ecx;
    capabilities->xsave_supported = 1U;
    capabilities->osxsave_enabled =
        (uint8_t)((leaf1_ecx & CPUID_LEAF1_OSXSAVE) != 0U);
    return 1;
}

int starstruck_x64_xstate_supports_x87_sse(
    const struct starstruck_x64_xstate_capabilities *capabilities)
{
    return capabilities != NULL &&
        capabilities->xsave_supported == 1U &&
        (capabilities->supported_xcr0 & STARSTRUCK_X64_XCR0_LEGACY) ==
            STARSTRUCK_X64_XCR0_LEGACY &&
        capabilities->maximum_area_size >=
            STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE;
}

#if defined(__x86_64__) && defined(STARSTRUCK_XSTATE_FREESTANDING)
static void restore_fxsave_mode(uint64_t supported_xcr0)
{
    (void)starstruck_rust_xstate_write_xcr0(
        STARSTRUCK_X64_XCR0_LEGACY, supported_xcr0);
    (void)starstruck_rust_xstate_disable_osxsave();
}
#endif

int starstruck_x64_xstate_initialize(void)
{
#if defined(__x86_64__) && defined(STARSTRUCK_XSTATE_FREESTANDING)
    struct starstruck_rust_xstate_hardware_facts hardware = {0};
    uint32_t legacy_area_size;
    uint32_t avx_area_size = 0U;
    uint64_t selected;
    struct starstruck_rust_xstate_selection_input selection_input = {0};
    struct starstruck_rust_xstate_selection_output selection_output = {0};

    starstruck_x64_xstate_mode = STARSTRUCK_X64_XSTATE_FXSAVE;
    starstruck_x64_xstate_area_size = STARSTRUCK_X64_XSAVE_LEGACY_AREA_SIZE;
    starstruck_x64_xstate_mask = STARSTRUCK_X64_XCR0_LEGACY;

    if (starstruck_rust_xstate_discover(&hardware) == 0U ||
        (hardware.flags & (STARSTRUCK_RUST_XSTATE_FLAG_FXSR_SUPPORTED |
                           STARSTRUCK_RUST_XSTATE_FLAG_SSE_SUPPORTED)) !=
            (STARSTRUCK_RUST_XSTATE_FLAG_FXSR_SUPPORTED |
             STARSTRUCK_RUST_XSTATE_FLAG_SSE_SUPPORTED))
        return 0;

    if (starstruck_rust_xstate_prepare_legacy() == 0U)
        return 0;

    if (hardware.maximum_basic_leaf < 0xDU ||
        (hardware.flags & STARSTRUCK_RUST_XSTATE_FLAG_XSAVE_SUPPORTED) == 0U)
        return 1;

    if ((hardware.supported_xcr0 & STARSTRUCK_X64_XCR0_LEGACY) !=
            STARSTRUCK_X64_XCR0_LEGACY ||
        hardware.maximum_area_size < STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE)
        return 1;

    /*
     * Rust owns CPUID and privileged register instructions. C retains the
     * ordering of the selection calls and publishes the chosen task-state ABI.
     */
    if (starstruck_rust_xstate_enable_osxsave() == 0U ||
        starstruck_rust_xstate_write_xcr0(
            STARSTRUCK_X64_XCR0_LEGACY, hardware.supported_xcr0) == 0U) {
        (void)starstruck_rust_xstate_disable_osxsave();
        return 1;
    }

    legacy_area_size = starstruck_rust_xstate_read_enabled_area_size();

    selection_input.flags = hardware.flags;
    selection_input.maximum_basic_leaf = hardware.maximum_basic_leaf;
    selection_input.avx_component_size = hardware.avx_component_size;
    selection_input.avx_component_offset = hardware.avx_component_offset;
    selection_input.legacy_area_size = legacy_area_size;
    /* Valid placeholder used only to ask Rust whether the AVX mask is eligible. */
    selection_input.avx_area_size = STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE;
    selection_input.supported_xcr0 = hardware.supported_xcr0;
    selection_input.maximum_area_size = hardware.maximum_area_size;

    if (starstruck_rust_xstate_select(&selection_input, &selection_output) == 0U) {
        restore_fxsave_mode(hardware.supported_xcr0);
        return 1;
    }

    selected = selection_output.xcr0_mask;
    if (selection_output.mode == STARSTRUCK_RUST_XSTATE_MODE_XSAVE &&
        (selected & STARSTRUCK_X64_XCR0_AVX) != 0U &&
        starstruck_rust_xstate_write_xcr0(selected, hardware.supported_xcr0) != 0U)
        avx_area_size = starstruck_rust_xstate_read_enabled_area_size();

    selection_input.avx_area_size = avx_area_size;
    if (starstruck_rust_xstate_select(&selection_input, &selection_output) == 0U ||
        selection_output.mode != STARSTRUCK_RUST_XSTATE_MODE_XSAVE) {
        restore_fxsave_mode(hardware.supported_xcr0);
        return 1;
    }

    if (selection_output.xcr0_mask != selected &&
        starstruck_rust_xstate_write_xcr0(
            selection_output.xcr0_mask, hardware.supported_xcr0) == 0U) {
        restore_fxsave_mode(hardware.supported_xcr0);
        return 1;
    }

    starstruck_x64_xstate_mode = STARSTRUCK_X64_XSTATE_XSAVE;
    starstruck_x64_xstate_area_size = selection_output.area_size;
    starstruck_x64_xstate_mask = selection_output.xcr0_mask;
    return 1;
#else
    return 0;
#endif
}
