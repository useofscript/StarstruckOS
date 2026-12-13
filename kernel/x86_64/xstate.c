#include "xstate.h"

#include <stddef.h>

#define CPUID_LEAF1_XSAVE (1U << 26)
#define CPUID_LEAF1_OSXSAVE (1U << 27)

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

    if ((leaf1_ecx & CPUID_LEAF1_XSAVE) == 0U) {
        /* OSXSAVE without XSAVE is an inconsistent CPUID report. */
        return (leaf1_ecx & CPUID_LEAF1_OSXSAVE) == 0U;
    }

    supported = (uint64_t)leafd0_eax |
        ((uint64_t)leafd0_edx << 32);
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
    const uint64_t required =
        STARSTRUCK_X64_XCR0_X87 | STARSTRUCK_X64_XCR0_SSE;

    return capabilities != NULL &&
        capabilities->xsave_supported == 1U &&
        (capabilities->supported_xcr0 & required) == required &&
        capabilities->maximum_area_size >=
            STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE;
}
