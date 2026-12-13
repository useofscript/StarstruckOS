#ifndef STARSTRUCK_X64_XSTATE_H
#define STARSTRUCK_X64_XSTATE_H

#include <stdint.h>

#define STARSTRUCK_X64_XSAVE_LEGACY_AREA_SIZE 512U
#define STARSTRUCK_X64_XSAVE_HEADER_SIZE 64U
#define STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE \
    (STARSTRUCK_X64_XSAVE_LEGACY_AREA_SIZE + STARSTRUCK_X64_XSAVE_HEADER_SIZE)
#define STARSTRUCK_X64_XCR0_X87 (1ULL << 0)
#define STARSTRUCK_X64_XCR0_SSE (1ULL << 1)

struct starstruck_x64_xstate_capabilities {
    uint64_t supported_xcr0;
    uint32_t enabled_area_size;
    uint32_t maximum_area_size;
    uint8_t xsave_supported;
    uint8_t osxsave_enabled;
};

/*
 * Parse CPUID.(EAX=1):ECX and CPUID.(EAX=0xD,ECX=0) registers.
 * This is a pure helper: it does not execute CPUID, modify CR4, or write XCR0.
 * Returns zero for malformed or internally inconsistent capability data.
 */
int starstruck_x64_xstate_parse_capabilities(
    uint32_t leaf1_ecx,
    uint32_t leafd0_eax,
    uint32_t leafd0_ebx,
    uint32_t leafd0_ecx,
    uint32_t leafd0_edx,
    struct starstruck_x64_xstate_capabilities *capabilities);

/* True only when XSAVE can preserve both x87 and SSE state. */
int starstruck_x64_xstate_supports_x87_sse(
    const struct starstruck_x64_xstate_capabilities *capabilities);

#endif
