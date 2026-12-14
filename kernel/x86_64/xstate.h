#ifndef STARSTRUCK_X64_XSTATE_H
#define STARSTRUCK_X64_XSTATE_H

#include <stdint.h>

#define STARSTRUCK_X64_XSAVE_LEGACY_AREA_SIZE 512U
#define STARSTRUCK_X64_XSAVE_HEADER_SIZE 64U
#define STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE 576U
/*
 * Largest XSAVE area a task context stores. The kernel only ever enables
 * x87, SSE and AVX, whose standard XSAVE layout is 832 bytes (512 legacy +
 * 64 header + 256 AVX). 1 KiB covers that with headroom. A CPU that reports
 * a larger area for these components falls back to legacy XSAVE or FXSAVE
 * (see rust/kernel/src/xstate.rs), so this limit never stops a boot. Raise it
 * only together with support for more XCR0 components (e.g. AVX-512).
 */
#define STARSTRUCK_X64_XSTATE_MAX_AREA_SIZE 1024U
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

#define STARSTRUCK_RUST_XSTATE_FLAG_FXSR_SUPPORTED (1U << 0)
#define STARSTRUCK_RUST_XSTATE_FLAG_SSE_SUPPORTED (1U << 1)
#define STARSTRUCK_RUST_XSTATE_FLAG_AVX_CPU_SUPPORTED (1U << 2)
#define STARSTRUCK_RUST_XSTATE_FLAG_XSAVE_SUPPORTED (1U << 3)
#define STARSTRUCK_RUST_XSTATE_MODE_FXSAVE 0U
#define STARSTRUCK_RUST_XSTATE_MODE_XSAVE 1U

/* Layouts must match rust/kernel/src/ffi.rs exactly. */
struct starstruck_rust_xstate_hardware_facts {
    uint32_t flags;
    uint32_t maximum_basic_leaf;
    uint64_t supported_xcr0;
    uint32_t maximum_area_size;
    uint32_t avx_component_size;
    uint32_t avx_component_offset;
};

struct starstruck_rust_xstate_selection_input {
    uint32_t flags;
    uint32_t maximum_basic_leaf;
    uint32_t avx_component_size;
    uint32_t avx_component_offset;
    uint32_t legacy_area_size;
    uint32_t avx_area_size;
    uint64_t supported_xcr0;
    uint32_t maximum_area_size;
};

struct starstruck_rust_xstate_selection_output {
    uint32_t mode;
    uint32_t area_size;
    uint64_t xcr0_mask;
};

uint32_t starstruck_rust_xstate_discover(
    struct starstruck_rust_xstate_hardware_facts *facts);
uint32_t starstruck_rust_xstate_read_enabled_area_size(void);
uint32_t starstruck_rust_xstate_prepare_legacy(void);
uint32_t starstruck_rust_xstate_enable_osxsave(void);
uint32_t starstruck_rust_xstate_disable_osxsave(void);
uint32_t starstruck_rust_xstate_write_xcr0(uint64_t mask, uint64_t supported_xcr0);
uint32_t starstruck_rust_xstate_initialize(
    struct starstruck_rust_xstate_selection_output *output);
uint32_t starstruck_rust_xstate_select(
    const struct starstruck_rust_xstate_selection_input *input,
    struct starstruck_rust_xstate_selection_output *output);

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
