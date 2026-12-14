#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#define FLAG_FXSR_SUPPORTED (1U << 0)
#define FLAG_SSE_SUPPORTED (1U << 1)
#define FLAG_AVX_CPU_SUPPORTED (1U << 2)
#define FLAG_XSAVE_SUPPORTED (1U << 3)

#define MODE_FXSAVE 0U
#define MODE_XSAVE 1U
#define XCR0_LEGACY 0x3ULL
#define XCR0_AVX 0x4ULL

/* Host-link fixtures for the Rust task-context module's C-owned xstate ABI. */
uint32_t starstruck_x64_xstate_mode = 0U;
uint32_t starstruck_x64_xstate_area_size = 512U;
uint64_t starstruck_x64_xstate_mask = XCR0_LEGACY;

/* The Rust kernel is built with panic=abort; no unwinder is provided. */
void rust_eh_personality(void)
{
}

/* The host xstate-only harness links the Rust archive without the switch assembly. */
void starstruck_x64_task_start(void)
{
}

void starstruck_x64_task_context_switch_asm(void *current, const void *next)
{
    (void)current;
    (void)next;
}

/* The xstate ABI test does not exercise the task runtime. These C resource
 * boundary stubs satisfy references from the monolithic Rust host archive. */
int starstruck_vrange_validate(const void *ranges)
{
    (void)ranges;
    return 1;
}

int starstruck_vrange_alloc(void *allocator, uint64_t page_count, uint64_t *virtual_base_out)
{
    (void)allocator;
    (void)page_count;
    (void)virtual_base_out;
    return 1;
}

int starstruck_vrange_free(void *allocator, uint64_t virtual_base, uint64_t page_count)
{
    (void)allocator;
    (void)virtual_base;
    (void)page_count;
    return 1;
}

int starstruck_pmm_validate(const void *pmm)
{
    (void)pmm;
    return 1;
}

void starstruck_kernel_stack_backing_init(void *backing)
{
    (void)backing;
}

int starstruck_kernel_stack_backing_validate(const void *backing, const void *ranges)
{
    (void)backing;
    (void)ranges;
    return 1;
}

int starstruck_kernel_stack_backing_reserve(
    void *backing, void *ranges, void *pmm, void *vmm, uint64_t usable_stack_pages)
{
    (void)backing;
    (void)ranges;
    (void)pmm;
    (void)vmm;
    (void)usable_stack_pages;
    return 1;
}

int starstruck_kernel_stack_backing_release(void *backing, void *ranges, void *pmm, void *vmm)
{
    (void)backing;
    (void)ranges;
    (void)pmm;
    (void)vmm;
    return 1;
}

/* The stack-backing Rust module retains C virtual-stack and PMM/VMM primitives. */
int starstruck_kernel_stack_validate(const void *stack, const void *ranges)
{
    (void)stack;
    (void)ranges;
    return 1;
}

int starstruck_kernel_stack_reserve(void *stack, void *ranges, uint64_t pages)
{
    (void)stack;
    (void)ranges;
    (void)pages;
    return 1;
}

int starstruck_kernel_stack_release(void *stack, void *ranges)
{
    (void)stack;
    (void)ranges;
    return 1;
}

int starstruck_pmm_alloc_page(void *pmm, uint64_t *physical_address_out)
{
    (void)pmm;
    (void)physical_address_out;
    return 1;
}

int starstruck_pmm_free_page(void *pmm, uint64_t physical_address)
{
    (void)pmm;
    (void)physical_address;
    return 1;
}

int starstruck_vmm_map_page(void *vmm, void *pmm, uint64_t physical_address, uint64_t virtual_address)
{
    (void)vmm;
    (void)pmm;
    (void)physical_address;
    (void)virtual_address;
    return 1;
}

int starstruck_vmm_unmap_page(void *vmm, void *pmm, uint64_t physical_address, uint64_t virtual_address)
{
    (void)vmm;
    (void)pmm;
    (void)physical_address;
    (void)virtual_address;
    return 1;
}

int starstruck_x64_task_context_initialize(
    void *context, uint64_t stack_base, uint64_t stack_size,
    void (*entry)(void), void *argument, void (*on_exit)(void))
{
    (void)context;
    (void)stack_base;
    (void)stack_size;
    (void)entry;
    (void)argument;
    (void)on_exit;
    return 1;
}

int starstruck_x64_task_context_valid(const void *context)
{
    (void)context;
    return 1;
}

struct xstate_hardware_facts {
    uint32_t flags;
    uint32_t maximum_basic_leaf;
    uint64_t supported_xcr0;
    uint32_t maximum_area_size;
    uint32_t avx_component_size;
    uint32_t avx_component_offset;
};

struct xstate_selection_ffi_input {
    uint32_t flags;
    uint32_t maximum_basic_leaf;
    uint32_t avx_component_size;
    uint32_t avx_component_offset;
    uint32_t legacy_area_size;
    uint32_t avx_area_size;
    uint64_t supported_xcr0;
    uint32_t maximum_area_size;
};

struct xstate_selection_ffi_output {
    uint32_t mode;
    uint32_t area_size;
    uint64_t xcr0_mask;
};

extern uint32_t starstruck_rust_xstate_discover(
    struct xstate_hardware_facts *facts);
extern uint32_t starstruck_rust_xstate_read_enabled_area_size(void);
extern uint32_t starstruck_rust_xstate_select(
    const struct xstate_selection_ffi_input *input,
    struct xstate_selection_ffi_output *output);

_Static_assert(offsetof(struct xstate_hardware_facts, supported_xcr0) == 8U,
               "Rust CPUID facts ABI alignment changed");
_Static_assert(sizeof(struct xstate_hardware_facts) == 32U,
               "Rust CPUID facts ABI size changed");

static void test_live_cpuid_discovery(void)
{
    struct xstate_hardware_facts facts = {0};

    assert(starstruck_rust_xstate_discover(NULL) == 0U);
    assert(starstruck_rust_xstate_discover(&facts) == 1U);
    assert(facts.maximum_basic_leaf >= 1U);

    if ((facts.flags & FLAG_XSAVE_SUPPORTED) != 0U &&
        facts.maximum_basic_leaf >= 0xDU) {
        assert(facts.maximum_area_size >= 576U);
        (void)starstruck_rust_xstate_read_enabled_area_size();
    } else {
        assert(facts.supported_xcr0 == 0U);
        assert(facts.maximum_area_size == 0U);
    }
}

static struct xstate_selection_ffi_input base_input(void)
{
    const struct xstate_selection_ffi_input input = {
        FLAG_FXSR_SUPPORTED | FLAG_SSE_SUPPORTED | FLAG_AVX_CPU_SUPPORTED | FLAG_XSAVE_SUPPORTED,
        0xDU,
        256U,
        576U,
        576U,
        832U,
        XCR0_LEGACY | XCR0_AVX,
        1024U
    };
    return input;
}

static void test_null_arguments(void)
{
    struct xstate_selection_ffi_input input = base_input();
    struct xstate_selection_ffi_output output = {0};
    assert(starstruck_rust_xstate_select(NULL, &output) == 0U);
    assert(starstruck_rust_xstate_select(&input, NULL) == 0U);
}

static void test_missing_baseline_is_rejected(void)
{
    struct xstate_selection_ffi_input input = base_input();
    struct xstate_selection_ffi_output output = {0};
    input.flags &= ~FLAG_FXSR_SUPPORTED;
    assert(starstruck_rust_xstate_select(&input, &output) == 0U);
    input.flags |= FLAG_FXSR_SUPPORTED;
    input.flags &= ~FLAG_SSE_SUPPORTED;
    assert(starstruck_rust_xstate_select(&input, &output) == 0U);
}

static void test_no_xsave_uses_fxsave(void)
{
    struct xstate_selection_ffi_input input = base_input();
    struct xstate_selection_ffi_output output = {0};
    input.flags &= ~FLAG_XSAVE_SUPPORTED;
    assert(starstruck_rust_xstate_select(&input, &output) == 1U);
    assert(output.mode == MODE_FXSAVE);
    assert(output.area_size == 512U);
    assert(output.xcr0_mask == XCR0_LEGACY);
}

static void test_legacy_xsave_selection(void)
{
    struct xstate_selection_ffi_input input = base_input();
    struct xstate_selection_ffi_output output = {0};
    input.flags &= ~FLAG_AVX_CPU_SUPPORTED;
    input.supported_xcr0 = XCR0_LEGACY;
    assert(starstruck_rust_xstate_select(&input, &output) == 1U);
    assert(output.mode == MODE_XSAVE);
    assert(output.area_size == 576U);
    assert(output.xcr0_mask == XCR0_LEGACY);
}

static void test_avx_selection(void)
{
    struct xstate_selection_ffi_input input = base_input();
    struct xstate_selection_ffi_output output = {0};
    assert(starstruck_rust_xstate_select(&input, &output) == 1U);
    assert(output.mode == MODE_XSAVE);
    assert(output.area_size == 832U);
    assert(output.xcr0_mask == (XCR0_LEGACY | XCR0_AVX));
}

static void test_invalid_avx_falls_back_to_legacy(void)
{
    struct xstate_selection_ffi_input input = base_input();
    struct xstate_selection_ffi_output output = {0};
    input.avx_component_offset = 4097U;
    assert(starstruck_rust_xstate_select(&input, &output) == 1U);
    assert(output.mode == MODE_XSAVE);
    assert(output.area_size == 576U);
    assert(output.xcr0_mask == XCR0_LEGACY);

    input = base_input();
    input.avx_area_size = 4097U;
    assert(starstruck_rust_xstate_select(&input, &output) == 1U);
    assert(output.mode == MODE_XSAVE);
    assert(output.area_size == 576U);
    assert(output.xcr0_mask == XCR0_LEGACY);
}

static void test_invalid_legacy_area_falls_back_to_fxsave(void)
{
    struct xstate_selection_ffi_input input = base_input();
    struct xstate_selection_ffi_output output = {0};
    input.avx_component_size = 0U;
    input.legacy_area_size = 4097U;
    assert(starstruck_rust_xstate_select(&input, &output) == 1U);
    assert(output.mode == MODE_FXSAVE);
    assert(output.area_size == 512U);
    assert(output.xcr0_mask == XCR0_LEGACY);
}

int main(void)
{
    test_live_cpuid_discovery();
    test_null_arguments();
    test_missing_baseline_is_rejected();
    test_no_xsave_uses_fxsave();
    test_legacy_xsave_selection();
    test_avx_selection();
    test_invalid_avx_falls_back_to_legacy();
    test_invalid_legacy_area_falls_back_to_fxsave();
    return 0;
}
