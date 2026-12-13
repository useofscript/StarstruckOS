#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include "xstate.h"

#define XSAVE (1U << 26)
#define OSXSAVE (1U << 27)

static void test_supported_xsave(void)
{
    struct starstruck_x64_xstate_capabilities caps = {0};
    assert(starstruck_x64_xstate_parse_capabilities(
        XSAVE | OSXSAVE, 0x3U, 576U, 832U, 0U, &caps));
    assert(caps.xsave_supported == 1U);
    assert(caps.osxsave_enabled == 1U);
    assert(caps.supported_xcr0 == 0x3U);
    assert(caps.enabled_area_size == 576U);
    assert(caps.maximum_area_size == 832U);
    assert(starstruck_x64_xstate_supports_x87_sse(&caps));
}

static void test_xsave_available_but_os_not_enabled(void)
{
    struct starstruck_x64_xstate_capabilities caps = {0};
    assert(starstruck_x64_xstate_parse_capabilities(
        XSAVE, 0x7U, 160U, 1024U, 0U, &caps));
    assert(caps.xsave_supported == 1U);
    assert(caps.osxsave_enabled == 0U);
    assert(starstruck_x64_xstate_supports_x87_sse(&caps));
}

static void test_unsupported_and_inconsistent_reports(void)
{
    struct starstruck_x64_xstate_capabilities caps = {0};
    assert(starstruck_x64_xstate_parse_capabilities(
        0U, 0U, 0U, 0U, 0U, &caps));
    assert(caps.xsave_supported == 0U);
    assert(!starstruck_x64_xstate_supports_x87_sse(&caps));

    assert(!starstruck_x64_xstate_parse_capabilities(
        OSXSAVE, 0U, 0U, 0U, 0U, &caps));
    assert(!starstruck_x64_xstate_parse_capabilities(
        XSAVE, 0U, 576U, 832U, 0U, &caps));
    assert(!starstruck_x64_xstate_parse_capabilities(
        XSAVE, 0x3U, 832U, 576U, 0U, &caps));
    assert(starstruck_x64_xstate_parse_capabilities(
        XSAVE, 0x1U, 576U, 832U, 0U, &caps));
    assert(!starstruck_x64_xstate_supports_x87_sse(&caps));
    assert(!starstruck_x64_xstate_parse_capabilities(
        XSAVE, 0x3U, 576U, 575U, 0U, &caps));
}

static void test_null_output(void)
{
    assert(!starstruck_x64_xstate_parse_capabilities(
        XSAVE, 0x3U, 576U, 832U, 0U, NULL));
    assert(!starstruck_x64_xstate_supports_x87_sse(NULL));
}

int main(void)
{
    test_supported_xsave();
    test_xsave_available_but_os_not_enabled();
    test_unsupported_and_inconsistent_reports();
    test_null_output();
    return 0;
}
