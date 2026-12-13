#ifndef STARSTRUCK_X64_XSTATE_H
#define STARSTRUCK_X64_XSTATE_H

#include <stdint.h>

#define STARSTRUCK_X64_XSAVE_LEGACY_AREA_SIZE 512U
#define STARSTRUCK_X64_XSAVE_HEADER_SIZE 64U
#define STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE 576U
#define STARSTRUCK_X64_XSTATE_MAX_AREA_SIZE 4096U
#define STARSTRUCK_X64_XCR0_X87 (1ULL << 0)
#define STARSTRUCK_X64_XCR0_SSE (1ULL << 1)
#define STARSTRUCK_X64_XCR0_AVX (1ULL << 2)
#define STARSTRUCK_X64_XCR0_LEGACY (STARSTRUCK_X64_XCR0_X87 | STARSTRUCK_X64_XCR0_SSE)

enum starstruck_x64_xstate_mode {
    STARSTRUCK_X64_XSTATE_FXSAVE = 0,
    STARSTRUCK_X64_XSTATE_XSAVE = 1
};

struct starstruck_x64_xstate_capabilities {
    uint64_t supported_xcr0;
    uint32_t enabled_area_size;
    uint32_t maximum_area_size;
    uint8_t xsave_supported;
    uint8_t osxsave_enabled;
};

extern uint32_t starstruck_x64_xstate_mode;
extern uint32_t starstruck_x64_xstate_area_size;
extern uint64_t starstruck_x64_xstate_mask;

/*
 * Parse CPUID.(EAX=1):ECX and CPUID.(EAX=0xD,ECX=0) registers.
 * Pure helper: no privileged instructions or CPU state changes.
 */
int starstruck_x64_xstate_parse_capabilities(
    uint32_t leaf1_ecx,
    uint32_t leafd0_eax,
    uint32_t leafd0_ebx,
    uint32_t leafd0_ecx,
    uint32_t leafd0_edx,
    struct starstruck_x64_xstate_capabilities *capabilities);

int starstruck_x64_xstate_supports_x87_sse(
    const struct starstruck_x64_xstate_capabilities *capabilities);

/*
 * Initialize x87/SSE state management and, when safely supported, enable
 * XSAVE with x87/SSE and AVX only. Must run once on the bootstrap CPU before
 * any task context is initialized or any FXSAVE/XSAVE instruction executes.
 */
int starstruck_x64_xstate_initialize(void);

#endif
