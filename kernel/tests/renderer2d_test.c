#include <assert.h>
#include <stdint.h>
#include "renderer2d.h"

static struct starstruck_framebuffer_info info(uint32_t format)
{
    struct starstruck_framebuffer_info value = {
        0xE0000000ULL, 64ULL * 48ULL * 4ULL,
        64U, 48U, 64U, format, 0U, 0U, 0U, 0U
    };
    return value;
}

int main(void)
{
    uint32_t buffer[64U * 48U] = {0U};
    struct starstruck_renderer2d renderer;
    struct starstruck_framebuffer_info fb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);

    assert(starstruck_renderer2d_init(&renderer, buffer, sizeof(buffer), &fb));
    starstruck_renderer2d_pixel(&renderer, 1, 1, 0x123456U);
    assert(buffer[65] == 0x00123456U);
    starstruck_renderer2d_pixel(&renderer, -1, 1, 0xFFFFFFU);
    assert(buffer[64] == 0U);
    starstruck_renderer2d_fill(&renderer, -1, -1, UINT32_MAX, UINT32_MAX, 0x102030U);
    assert(buffer[0] == 0x00102030U);
    starstruck_renderer2d_round_rect(&renderer, -4, -4, UINT32_MAX, UINT32_MAX, 12U, 0x203040U, 255U);
    starstruck_renderer2d_fill(&renderer, -2, -2, 4U, 4U, 0x00FF00U);
    assert(buffer[0] == 0x0000FF00U);
    starstruck_renderer2d_blend(&renderer, 1, 1, 1U, 1U, 0xFFFFFFU, 128U);
    assert(buffer[65] != 0x00123456U);
    starstruck_renderer2d_round_rect(&renderer, 4, 4, 20U, 12U, 4U, 0x336699U, 255U);
    starstruck_renderer2d_text(&renderer, 1, 20, "A7", 0xFFFFFFU, 1U);
    starstruck_renderer2d_pointer_cursor(&renderer, 20, 10);
    assert(buffer[10U * 64U + 20U] == 0x00172B3AU);
    assert(buffer[12U * 64U + 21U] == 0x00F8FCFFU);
    starstruck_renderer2d_pointer_cursor(&renderer, -4, -5);
    starstruck_renderer2d_pointer_cursor(&renderer, INT32_MAX, INT32_MAX);

    fb = info(STARSTRUCK_PIXEL_FORMAT_RGBX8);
    assert(starstruck_renderer2d_init(&renderer, buffer, sizeof(buffer), &fb));
    starstruck_renderer2d_pixel(&renderer, 0, 0, 0x123456U);
    assert(buffer[0] == 0x00563412U);

    {
        uint32_t i;
        for (i = 0U; i < 64U * 48U; ++i) buffer[i] = 0U;
        fb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        fb.width = 60U;
        assert(starstruck_renderer2d_init(&renderer, buffer, sizeof(buffer), &fb));
        starstruck_renderer2d_pixel(&renderer, 0, 1, 0xFF0000U);
        assert(buffer[64] == 0x00FF0000U);
        assert(buffer[60] == 0U);
    }

    fb = info(STARSTRUCK_PIXEL_FORMAT_BITMASK);
    fb.red_mask = 0x0000F800U;
    fb.green_mask = 0x000007E0U;
    fb.blue_mask = 0x0000001FU;
    fb.byte_size = sizeof(buffer);
    assert(starstruck_renderer2d_init(&renderer, buffer, sizeof(buffer), &fb));
    starstruck_renderer2d_pixel(&renderer, 0, 0, 0xFF0000U);
    assert((buffer[0] & 0x0000F800U) == 0x0000F800U);

    {
        uint32_t splash_buffer[320U * 200U + 1024U] = {0U};
        fb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        fb.width = 320U;
        fb.height = 200U;
        fb.pixels_per_scanline = 320U;
        fb.byte_size = 320ULL * 200ULL * 4ULL;
        assert(starstruck_renderer2d_init(
            &renderer, splash_buffer, sizeof(splash_buffer), &fb));
        starstruck_renderer2d_boot_splash(&renderer);
        assert(splash_buffer[97U * 320U + 124U] == 0x00FFFFFFU);
    }

    {
        uint32_t window_buffer[640U * 400U + 1024U] = {0U};
        fb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        fb.width = 640U;
        fb.height = 400U;
        fb.pixels_per_scanline = 640U;
        fb.byte_size = 640ULL * 400ULL * 4ULL;
        assert(starstruck_renderer2d_init(
            &renderer, window_buffer, sizeof(window_buffer), &fb));
        starstruck_renderer2d_aero_window(
            &renderer, 60, 55, 520U, 290U, "STARSTRUCKOS");
        assert(window_buffer[70U * 640U + 76U] == 0x00FFFFFFU);
    }

    {
        static uint32_t desktop_buffer[640U * 400U];
        struct starstruck_framebuffer_info desktop_fb =
            info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        uint32_t background_pixel;
        desktop_fb.width = 640U;
        desktop_fb.height = 400U;
        desktop_fb.pixels_per_scanline = 640U;
        desktop_fb.byte_size = sizeof(desktop_buffer);
        assert(starstruck_renderer2d_init(
            &renderer, desktop_buffer, sizeof(desktop_buffer), &desktop_fb));
        starstruck_renderer2d_desktop_background(&renderer);
        background_pixel = desktop_buffer[55U * 640U + 300U];
        starstruck_renderer2d_app_window(
            &renderer, 60, 55, 520U, 290U, 3U,
            "/", 0, 0U, 0U, 0U, 0U, 0, 0, 0U, 0U,
            "HELP", "", 0, "HELP ABOUT CLEAR ECHO",
            0, 0, 0, 0U, 0U);
        assert(desktop_buffer[55U * 640U + 300U] != background_pixel);
        {
            struct starstruck_terminal_output output;
            starstruck_terminal_output_init(&output);
            assert(starstruck_terminal_output_write(&output, "READY\\nCOMMAND OK", 16U));
            starstruck_renderer2d_app_window(
                &renderer, 60, 55, 520U, 290U, 3U,
                "/", 0, 0U, 0U, 0U, 0U, 0, 0, 0U, 0U,
                "HELP", "", &output, "FALLBACK",
                0, 0, 0, 0U, 0U);
            assert(desktop_buffer[190U * 640U + 100U] != 0U);
        }
        {
            struct starstruck_vfs_entry entries[2] = {
                {"home", 0U, STARSTRUCK_VFS_DIRECTORY},
                {"welcome.txt", 24U, STARSTRUCK_VFS_FILE}
            };
            uint32_t before = desktop_buffer[180U * 640U + 220U];
            starstruck_renderer2d_app_window(
                &renderer, 60, 55, 520U, 290U, 1U,
                "/", entries, 2U, 0U, 0U, 0U, 0, 0, 0U, 0U, "READY", "", 0, "", 0, 0, 0, 0U, 0U);
            assert(desktop_buffer[180U * 640U + 220U] != before);
            starstruck_renderer2d_app_window(
                &renderer, 60, 55, 520U, 290U, 1U,
                "/", entries, 2U, 0U, 0U, 1U, "/welcome.txt",
                "Hello editor", 12U, 1U, "READY", "", 0, "", 0, 0, 0, 0U, 0U);
        }
        {
            uint32_t before;
            const char page[] = "Use Ctrl+L to enter an address.";
            starstruck_renderer2d_desktop_background(&renderer);
            before = desktop_buffer[210U * 640U + 220U];
            starstruck_renderer2d_app_window(
                &renderer, 60, 55, 520U, 290U, 2U,
                "/", 0, 0U, 0U, 0U, 0U, 0, 0, 0U, 0U, "", "", 0, "",
                "about:help", "BROWSER HELP", page, sizeof(page) - 1U, 0U);
            assert(desktop_buffer[210U * 640U + 220U] != before);
        }
        {
            uint32_t before;
            starstruck_renderer2d_desktop_background(&renderer);
            before = desktop_buffer[210U * 640U + 220U];
            starstruck_renderer2d_app_window(
                &renderer, 60, 55, 520U, 290U, 4U,
                "/", 0, 0U, 0U, 0U, 0U, 0, 0, 0U, 0U,
                "", "", 0, "", 0, 0, 0, 0U, 0U);
            assert(desktop_buffer[210U * 640U + 220U] != before);
        }
        assert(desktop_buffer[145U * 640U + 100U] != 0U);
        starstruck_renderer2d_desktop_background(&renderer);
        assert(desktop_buffer[55U * 640U + 300U] == background_pixel);
    }

    fb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
    assert(!starstruck_renderer2d_init(&renderer, buffer, 16U, &fb));
    assert(!starstruck_renderer2d_init(&renderer, buffer, sizeof(buffer), 0));
    return 0;
}
