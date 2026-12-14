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

int starstruck_x64_xstate_initialize(void)
{
#if defined(__x86_64__) && defined(STARSTRUCK_XSTATE_FREESTANDING)
    struct starstruck_rust_xstate_selection_output configuration = {0};

    starstruck_x64_xstate_mode = STARSTRUCK_X64_XSTATE_FXSAVE;
    starstruck_x64_xstate_area_size = STARSTRUCK_X64_XSAVE_LEGACY_AREA_SIZE;
    starstruck_x64_xstate_mask = STARSTRUCK_X64_XCR0_LEGACY;

    if (starstruck_rust_xstate_initialize(&configuration) == 0U)
        return 0;

    if (configuration.mode == STARSTRUCK_RUST_XSTATE_MODE_FXSAVE &&
        configuration.area_size == STARSTRUCK_X64_XSAVE_LEGACY_AREA_SIZE &&
        configuration.xcr0_mask == STARSTRUCK_X64_XCR0_LEGACY)
        return 1;

    if (configuration.mode != STARSTRUCK_RUST_XSTATE_MODE_XSAVE ||
        configuration.area_size < STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE ||
        configuration.area_size > STARSTRUCK_X64_XSTATE_MAX_AREA_SIZE ||
        (configuration.xcr0_mask != STARSTRUCK_X64_XCR0_LEGACY &&
         configuration.xcr0_mask !=
            (STARSTRUCK_X64_XCR0_LEGACY | STARSTRUCK_X64_XCR0_AVX)))
        return 0;

    starstruck_x64_xstate_mode = STARSTRUCK_X64_XSTATE_XSAVE;
    starstruck_x64_xstate_area_size = configuration.area_size;
    starstruck_x64_xstate_mask = configuration.xcr0_mask;
    return 1;
#else
    return 0;
#endif
}
