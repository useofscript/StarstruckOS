#include "xstate.h"

#include <stddef.h>

#define CPUID_LEAF1_XSAVE (1U << 26)
#define CPUID_LEAF1_AVX (1U << 28)
#define CPUID_LEAF1_FXSR (1U << 24)
#define CPUID_LEAF1_SSE (1U << 25)
#define CPUID_LEAFD_AVX (1U << 2)
#define CR0_MP (1ULL << 1)
#define CR0_EM (1ULL << 2)
#define CR0_NE (1ULL << 5)
#define CR0_TS (1ULL << 3)
#define CR4_OSFXSR (1ULL << 9)
#define CR4_OSXMMEXCPT (1ULL << 10)
#define CR4_OSXSAVE (1ULL << 18)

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
        return (leaf1_ecx & (1U << 27)) == 0U;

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
        (uint8_t)((leaf1_ecx & (1U << 27)) != 0U);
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
static void cpuid(
    uint32_t leaf, uint32_t subleaf,
    uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx)
{
    __asm__ __volatile__(
        "cpuid"
        : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
        : "a"(leaf), "c"(subleaf)
        : "memory");
}

static uint64_t read_cr0(void)
{
    uint64_t value;
    __asm__ __volatile__("mov %%cr0, %0" : "=r"(value));
    return value;
}

static void write_cr0(uint64_t value)
{
    __asm__ __volatile__("mov %0, %%cr0" : : "r"(value) : "memory");
}

static uint64_t read_cr4(void)
{
    uint64_t value;
    __asm__ __volatile__("mov %%cr4, %0" : "=r"(value));
    return value;
}

static void write_cr4(uint64_t value)
{
    __asm__ __volatile__("mov %0, %%cr4" : : "r"(value) : "memory");
}

static void write_xcr0(uint64_t value)
{
    uint32_t low = (uint32_t)value;
    uint32_t high = (uint32_t)(value >> 32);
    __asm__ __volatile__(
        "xsetbv"
        :
        : "c"(0U), "a"(low), "d"(high)
        : "memory");
}

static void restore_fxsave_mode(uint64_t cr4)
{
    write_xcr0(STARSTRUCK_X64_XCR0_LEGACY);
    cr4 &= ~CR4_OSXSAVE;
    write_cr4(cr4);
}
#endif

int starstruck_x64_xstate_initialize(void)
{
#if defined(__x86_64__) && defined(STARSTRUCK_XSTATE_FREESTANDING)
    uint32_t max_leaf, eax, ebx, ecx, edx;
    uint32_t leaf1_ecx;
    uint32_t maximum_area_size;
    uint32_t component_size = 0U;
    uint32_t component_offset = 0U;
    uint32_t legacy_area_size;
    uint32_t avx_area_size = 0U;
    uint64_t supported, selected, cr0, cr4;
    struct starstruck_rust_xstate_selection_input selection_input = {0};
    struct starstruck_rust_xstate_selection_output selection_output = {0};

    starstruck_x64_xstate_mode = STARSTRUCK_X64_XSTATE_FXSAVE;
    starstruck_x64_xstate_area_size = STARSTRUCK_X64_XSAVE_LEGACY_AREA_SIZE;
    starstruck_x64_xstate_mask = STARSTRUCK_X64_XCR0_LEGACY;

    cpuid(0U, 0U, &max_leaf, &ebx, &ecx, &edx);
    cpuid(1U, 0U, &eax, &ebx, &leaf1_ecx, &edx);
    if ((edx & (CPUID_LEAF1_FXSR | CPUID_LEAF1_SSE)) !=
        (CPUID_LEAF1_FXSR | CPUID_LEAF1_SSE))
        return 0;

    cr0 = read_cr0();
    cr0 &= ~(CR0_EM | CR0_TS);
    cr0 |= CR0_MP | CR0_NE;
    write_cr0(cr0);

    cr4 = read_cr4();
    cr4 &= ~CR4_OSXSAVE;
    cr4 |= CR4_OSFXSR | CR4_OSXMMEXCPT;
    write_cr4(cr4);

    if (max_leaf < 0xDU || (leaf1_ecx & CPUID_LEAF1_XSAVE) == 0U)
        return 1;

    cpuid(0xDU, 0U, &eax, &ebx, &ecx, &edx);
    supported = (uint64_t)eax | ((uint64_t)edx << 32);
    maximum_area_size = ecx;
    if ((supported & STARSTRUCK_X64_XCR0_LEGACY) !=
            STARSTRUCK_X64_XCR0_LEGACY ||
        maximum_area_size < STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE)
        return 1;

    if ((leaf1_ecx & CPUID_LEAF1_AVX) != 0U &&
        (supported & CPUID_LEAFD_AVX) != 0U)
        cpuid(0xDU, 2U, &component_size, &component_offset, &ecx, &edx);

    /*
     * Read the actual legacy save-area size first. The Rust policy uses this
     * value to decide whether XSAVE is safe before we attempt the AVX mask.
     */
    cr4 |= CR4_OSXSAVE;
    write_cr4(cr4);
    write_xcr0(STARSTRUCK_X64_XCR0_LEGACY);
    cpuid(0xDU, 0U, &eax, &ebx, &ecx, &edx);
    legacy_area_size = ebx;

    selection_input.flags =
        STARSTRUCK_RUST_XSTATE_FLAG_FXSR_SUPPORTED |
        STARSTRUCK_RUST_XSTATE_FLAG_SSE_SUPPORTED |
        STARSTRUCK_RUST_XSTATE_FLAG_XSAVE_SUPPORTED;
    if ((leaf1_ecx & CPUID_LEAF1_AVX) != 0U)
        selection_input.flags |= STARSTRUCK_RUST_XSTATE_FLAG_AVX_CPU_SUPPORTED;
    selection_input.maximum_basic_leaf = max_leaf;
    selection_input.avx_component_size = component_size;
    selection_input.avx_component_offset = component_offset;
    selection_input.legacy_area_size = legacy_area_size;
    /* Valid placeholder used only to ask Rust whether the AVX mask is eligible. */
    selection_input.avx_area_size = STARSTRUCK_X64_XSAVE_MINIMUM_AREA_SIZE;
    selection_input.supported_xcr0 = supported;
    selection_input.maximum_area_size = maximum_area_size;

    if (starstruck_rust_xstate_select(&selection_input, &selection_output) == 0U) {
        restore_fxsave_mode(cr4);
        return 1;
    }

    selected = selection_output.xcr0_mask;
    if (selection_output.mode == STARSTRUCK_RUST_XSTATE_MODE_XSAVE &&
        (selected & STARSTRUCK_X64_XCR0_AVX) != 0U) {
        write_xcr0(selected);
        cpuid(0xDU, 0U, &eax, &ebx, &ecx, &edx);
        avx_area_size = ebx;
    }

    selection_input.avx_area_size = avx_area_size;
    if (starstruck_rust_xstate_select(&selection_input, &selection_output) == 0U ||
        selection_output.mode != STARSTRUCK_RUST_XSTATE_MODE_XSAVE) {
        restore_fxsave_mode(cr4);
        return 1;
    }

    if (selection_output.xcr0_mask != selected)
        write_xcr0(selection_output.xcr0_mask);

    starstruck_x64_xstate_mode = STARSTRUCK_X64_XSTATE_XSAVE;
    starstruck_x64_xstate_area_size = selection_output.area_size;
    starstruck_x64_xstate_mask = selection_output.xcr0_mask;
    return 1;
#else
    return 0;
#endif
}
