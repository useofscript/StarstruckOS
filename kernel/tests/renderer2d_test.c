#include <assert.h>
#include <string.h>
#include <stdint.h>
#include "renderer2d.h"
#include "desktop_layout.h"

static struct starstruck_framebuffer_info info(uint32_t format)
{
    struct starstruck_framebuffer_info value = {
        0xE0000000ULL, 64ULL * 48ULL * 4ULL,
        64U, 48U, 64U, format, 0U, 0U, 0U, 0U
    };
    return value;
}

/* The desktop with a terminal window, as the kernel draws it, for hover tests. */
static void hover_scene(struct starstruck_renderer2d *r, uint32_t control)
{
    starstruck_renderer2d_set_hover_control(r, control);
    starstruck_renderer2d_desktop_taskbar_hover(r, 1U << 2, 2U,
        STARSTRUCK_DESKTOP_DOCK_SLOTS);
    starstruck_renderer2d_app_window(
        r, 60, 40, 520U, 250U, 3U,
        "/", 0, 0U, 0U, 0U, 0U, 0, 0, 0U, 0U,
        "HELP", "", 0, "HELP ABOUT CLEAR ECHO",
        0, 0, 0, 0U, 0U);
}

/* Count pixels that differ inside and outside [x0,x1) x [y0,y1). */
static void hover_diff(const uint32_t *a, const uint32_t *b,
    int32_t x0, int32_t y0, int32_t x1, int32_t y1,
    uint32_t *inside, uint32_t *outside)
{
    int32_t x, y;
    *inside = 0U;
    *outside = 0U;
    for (y = 0; y < 400; ++y)
        for (x = 0; x < 640; ++x)
            if (a[y * 640 + x] != b[y * 640 + x]) {
                if (x >= x0 && x < x1 && y >= y0 && y < y1) ++*inside;
                else ++*outside;
            }
}

/* The desktop as the kernel draws it, with the window and menu from layout. */
/*
 * A window whose text changes as keys are typed: the Browser's address
 * bar. (File Explorer and the Terminal draw their own bodies in
 * explorer_app.c and terminal_app.c, so the shared window code cannot
 * show their text changing.)
 */
static void typed_scene(struct starstruck_renderer2d *r,
    const struct starstruck_desktop_layout *layout,
    const char *input, const char *output)
{
    (void)output;
    starstruck_renderer2d_desktop_taskbar_hover(r, 1U << 1, 1U,
        STARSTRUCK_DESKTOP_DOCK_SLOTS);
    starstruck_renderer2d_app_window(
        r, layout->window.x, layout->window.y,
        layout->window.width, layout->window.height, 2U,
        "/", 0, 0U, 0U, 0U, 0U, 0, 0, 0U, 0U,
        "", "", 0, "",
        input, "Start page", "", 0U, 1U);
    starstruck_renderer2d_start_menu(r, layout);
}

static void layout_scene(struct starstruck_renderer2d *r,
    const struct starstruck_desktop_layout *layout)
{
    starstruck_renderer2d_desktop_taskbar_hover(r, 1U << 2, 2U,
        STARSTRUCK_DESKTOP_DOCK_SLOTS);
    starstruck_renderer2d_app_window(
        r, layout->window.x, layout->window.y,
        layout->window.width, layout->window.height, 3U,
        "/", 0, 0U, 0U, 0U, 0U, 0, 0, 0U, 0U,
        "HELP", "", 0, "HELP ABOUT CLEAR ECHO",
        0, 0, 0, 0U, 0U);
    starstruck_renderer2d_start_menu(r, layout);
}

/*
 * Typing changes only what is inside the open window. Draw the window with
 * one line of text, then redraw only the window's area (grown as the
 * kernel grows it) with new text, and check that matches a full redraw.
 */
static void check_window_typing(uint32_t *full, uint32_t *part,
    const struct starstruck_framebuffer_info *fb,
    int32_t x, int32_t y, uint32_t width, uint32_t height, uint8_t menu_open)
{
    struct starstruck_renderer2d rf, rp;
    struct starstruck_desktop_layout layout;
    struct starstruck_desktop_rect damage;
    uint32_t i, differ = 0U;
    assert(starstruck_renderer2d_init(&rf, full, fb->byte_size, fb));
    assert(starstruck_renderer2d_init(&rp, part, fb->byte_size, fb));
    assert(starstruck_desktop_layout_init(&layout, fb->width, fb->height));
    assert(starstruck_desktop_layout_set_start_menu_open(&layout, menu_open));
    assert(starstruck_desktop_layout_set_window(&layout, x, y, width, height));
    typed_scene(&rp, &layout, "about:he", "");
    damage = layout.window;
    assert(starstruck_desktop_expand_damage(&layout, &damage));
    starstruck_renderer2d_set_clip(&rp, damage.x, damage.y,
        damage.width, damage.height);
    typed_scene(&rp, &layout, "about:help", "");
    starstruck_renderer2d_clear_clip(&rp);
    typed_scene(&rf, &layout, "about:he", "");
    for (i = 0U; i < fb->width * fb->height; ++i)
        if (part[i] != full[i]) ++differ;
    assert(differ != 0U); /* the new text really changed some pixels */
    typed_scene(&rf, &layout, "about:help", "");
    for (i = 0U; i < fb->width * fb->height; ++i) assert(part[i] == full[i]);
}

/*
 * Draw the window at (ax, ay), then move it to (bx, by) redrawing only the
 * grown damage area under the clip, and check that matches a full redraw.
 */
static void check_window_move(uint32_t *full, uint32_t *part,
    const struct starstruck_framebuffer_info *fb,
    int32_t ax, int32_t ay, int32_t bx, int32_t by,
    uint32_t width, uint32_t height, uint8_t menu_open)
{
    struct starstruck_renderer2d rf, rp;
    struct starstruck_desktop_layout layout;
    struct starstruck_desktop_rect damage, b;
    uint32_t i;
    assert(starstruck_renderer2d_init(&rf, full, fb->byte_size, fb));
    assert(starstruck_renderer2d_init(&rp, part, fb->byte_size, fb));
    assert(starstruck_desktop_layout_init(&layout, fb->width, fb->height));
    assert(starstruck_desktop_layout_set_start_menu_open(&layout, menu_open));
    assert(starstruck_desktop_layout_set_window(&layout, ax, ay, width, height));
    layout_scene(&rp, &layout);
    damage = layout.window;
    assert(starstruck_desktop_layout_set_window(&layout, bx, by, width, height));
    b = layout.window;
    /* What the kernel queues: both spots, 16 px wider all round. */
    {
        int32_t left = damage.x < b.x ? damage.x : b.x;
        int32_t top = damage.y < b.y ? damage.y : b.y;
        int32_t right = damage.x > b.x ? damage.x : b.x;
        int32_t bottom = damage.y > b.y ? damage.y : b.y;
        damage.x = left - 16;
        damage.y = top - 16;
        damage.width = (uint32_t)(right - left) + width + 32U;
        damage.height = (uint32_t)(bottom - top) + height + 32U;
    }
    assert(starstruck_desktop_expand_damage(&layout, &damage));
    starstruck_renderer2d_set_clip(&rp, damage.x, damage.y,
        damage.width, damage.height);
    layout_scene(&rp, &layout);
    starstruck_renderer2d_clear_clip(&rp);
    layout_scene(&rf, &layout);
    for (i = 0U; i < fb->width * fb->height; ++i) assert(part[i] == full[i]);
}

/* Text uses the Arimo / Cousine glyph tables from font_atlas.h. */
static void test_text(void)
{
    static uint32_t pixels[200U * 40U + 1024U];
    struct starstruck_framebuffer_info fb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
    struct starstruck_renderer2d renderer;
    uint32_t x, y, wide, narrow, lit;

    fb.width = 200U;
    fb.height = 40U;
    fb.pixels_per_scanline = 200U;
    fb.byte_size = 200ULL * 40ULL * 4ULL;

    /* Proportional: "W" is wider than "i"; lines measure the widest. */
    wide = starstruck_renderer2d_text_width("W", 1U);
    narrow = starstruck_renderer2d_text_width("i", 1U);
    assert(wide > narrow && narrow > 0U);
    assert(starstruck_renderer2d_text_width("ab\nabcd", 1U) ==
           starstruck_renderer2d_text_width("abcd", 1U));
    assert(starstruck_renderer2d_text_width("", 1U) == 0U);
    /* Headings are bigger than body text. */
    assert(starstruck_renderer2d_text_width("Settings", 2U) >
           starstruck_renderer2d_text_width("Settings", 1U));
    /* Latin-1 letters measure like letters, not like the '?' fallback. */
    assert(starstruck_renderer2d_text_width("\xC3\xA9", 1U) ==
           starstruck_renderer2d_text_width("\xC3\xA8", 1U));

    /* Cut text never draws past its box. */
    assert(starstruck_renderer2d_init(&renderer, pixels, sizeof(pixels), &fb));
    for (x = 0U; x < 200U * 40U; ++x) pixels[x] = 0U;
    starstruck_renderer2d_text_fit(&renderer, 2, 4,
        "A long line that will not fit in this box", 0xFFFFFFU, 1U, 60U);
    for (y = 0U; y < 40U; ++y)
        for (x = 63U; x < 200U; ++x)
            assert(pixels[y * 200U + x] == 0U);
    lit = 0U;
    for (y = 0U; y < 40U; ++y)
        for (x = 0U; x < 62U; ++x)
            if (pixels[y * 200U + x] != 0U) ++lit;
    assert(lit > 20U);

    /* Mono: each character takes the same cell. */
    for (x = 0U; x < 200U * 40U; ++x) pixels[x] = 0U;
    starstruck_renderer2d_text_mono(&renderer, 0, 4, "iiii", 0xFFFFFFU);
    for (y = 0U; y < 40U; ++y)
        for (x = STARSTRUCK_RENDERER2D_MONO_ADVANCE * 4U + 2U; x < 200U; ++x)
            assert(pixels[y * 200U + x] == 0U);
    lit = 0U;
    for (y = 0U; y < 40U; ++y)
        for (x = STARSTRUCK_RENDERER2D_MONO_ADVANCE * 3U;
             x < STARSTRUCK_RENDERER2D_MONO_ADVANCE * 4U; ++x)
            if (pixels[y * 200U + x] != 0U) ++lit;
    assert(lit > 0U);
}

/* The desktop with a second window under the focused one. */
static void stacked_scene(struct starstruck_renderer2d *r,
    const struct starstruck_desktop_layout *layout,
    const struct starstruck_desktop_rect *under)
{
    starstruck_renderer2d_desktop_taskbar_hover(r, (1U << 2) | 1U, 2U,
        STARSTRUCK_DESKTOP_DOCK_SLOTS);
    starstruck_renderer2d_app_window(r, under->x, under->y,
        under->width, under->height, 1U,
        "/", 0, 0U, 0U, 0U, 0U, 0, 0, 0U, 0U,
        "READY", "", 0, "", 0, 0, 0, 0U, 0U);
    starstruck_renderer2d_app_window(
        r, layout->window.x, layout->window.y,
        layout->window.width, layout->window.height, 3U,
        "/", 0, 0U, 0U, 0U, 0U, 0, 0, 0U, 0U,
        "HELP", "", 0, "HELP ABOUT CLEAR ECHO",
        0, 0, 0, 0U, 0U);
}

/*
 * Drag the focused window across a window under it: redraw only where it
 * was and is (16 px wider), grown to take in the lower window's glass
 * title bar, and check that matches a full redraw.
 */
static void check_move_over(uint32_t *full, uint32_t *part,
    const struct starstruck_framebuffer_info *fb,
    int32_t ax, int32_t ay, int32_t bx, int32_t by)
{
    struct starstruck_renderer2d rf, rp;
    struct starstruck_desktop_layout layout;
    struct starstruck_desktop_rect under = {120, 60, 300U, 180U};
    struct starstruck_desktop_rect bar = under, damage, a, b;
    uint32_t i;
    bar.height = STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT;
    assert(starstruck_renderer2d_init(&rf, full, fb->byte_size, fb));
    assert(starstruck_renderer2d_init(&rp, part, fb->byte_size, fb));
    assert(starstruck_desktop_layout_init(&layout, fb->width, fb->height));
    assert(starstruck_desktop_layout_set_window(&layout, ax, ay, 260U, 160U));
    a = layout.window;
    stacked_scene(&rp, &layout, &under);
    assert(starstruck_desktop_layout_set_window(&layout, bx, by, 260U, 160U));
    b = layout.window;
    damage.x = (a.x < b.x ? a.x : b.x) - 16;
    damage.y = (a.y < b.y ? a.y : b.y) - 16;
    damage.width = (uint32_t)((a.x > b.x ? a.x : b.x) -
        (a.x < b.x ? a.x : b.x)) + 260U + 32U;
    damage.height = (uint32_t)((a.y > b.y ? a.y : b.y) -
        (a.y < b.y ? a.y : b.y)) + 160U + 32U;
    assert(starstruck_desktop_expand_damage_with(&layout, &damage, &bar, 1U));
    starstruck_renderer2d_set_clip(&rp, damage.x, damage.y,
        damage.width, damage.height);
    stacked_scene(&rp, &layout, &under);
    starstruck_renderer2d_clear_clip(&rp);
    stacked_scene(&rf, &layout, &under);
    for (i = 0U; i < fb->width * fb->height; ++i) assert(part[i] == full[i]);
}

/* The owner's name: setup's or the saved one, else "User". */
static void test_account_name(void)
{
    char long_name[300];
    size_t i, n;

    starstruck_renderer2d_set_account_name(NULL);
    assert(starstruck_renderer2d_account_name()[0] == '\0');
    assert(strcmp(starstruck_renderer2d_account_label(), "User") == 0);

    starstruck_renderer2d_set_saved_account_name("script", "Script Allen");
    assert(strcmp(starstruck_renderer2d_account_label(), "Script Allen") == 0);
    /* An empty saved display name shows the user name instead. */
    starstruck_renderer2d_set_saved_account_name("script", "");
    assert(strcmp(starstruck_renderer2d_account_label(), "script") == 0);
    starstruck_renderer2d_set_saved_account_name(NULL, NULL);
    assert(strcmp(starstruck_renderer2d_account_label(), "User") == 0);

    /* Setup's name replaces a saved one. */
    starstruck_renderer2d_set_saved_account_name("ana", "Ana");
    starstruck_renderer2d_set_account_name("Bea");
    assert(strcmp(starstruck_renderer2d_account_label(), "Bea") == 0);

    /* 255 bytes fit (the most the disk keeps); more is cut, never inside
     * a two-byte UTF-8 character. */
    for (i = 0U; i < 255U; ++i)
        long_name[i] = 'a';
    long_name[255] = '\0';
    starstruck_renderer2d_set_account_name(long_name);
    assert(strlen(starstruck_renderer2d_account_name()) == 255U);
    long_name[0] = 'x';
    long_name[1] = 'y';
    for (i = 2U; i + 1U < 299U; i += 2U) {
        long_name[i] = (char)0xC3;
        long_name[i + 1U] = (char)0xA9;
    }
    long_name[i] = '\0';
    starstruck_renderer2d_set_account_name(long_name);
    n = strlen(starstruck_renderer2d_account_name());
    assert(n == 254U);
    assert(((uint8_t)starstruck_renderer2d_account_name()[n - 1U]) == 0xA9U);

    starstruck_renderer2d_set_account_name(NULL);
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
    test_text();
    test_account_name();
    starstruck_renderer2d_pointer_cursor(&renderer, 20, 10);
    assert(buffer[10U * 64U + 20U] == 0x00172B3AU);
    assert(buffer[12U * 64U + 21U] == 0x00F8FCFFU);
    starstruck_renderer2d_pointer_cursor(&renderer, -4, -5);
    starstruck_renderer2d_pointer_cursor(&renderer, INT32_MAX, INT32_MAX);

    {
        /*
         * Fill, blend and rounded rectangles write rows directly. On a
         * screen whose rows are padded (pitch 40, width 32) they must never
         * touch the padding, must stay inside the clip, and a rounded
         * rectangle must leave its corners alone.
         */
        uint32_t padded[1024U]; /* one page: the mapping is page-rounded */
        struct starstruck_framebuffer_info pfb = {
            0xE0000000ULL, 40ULL * 8ULL * 4ULL,
            32U, 8U, 40U, STARSTRUCK_PIXEL_FORMAT_BGRX8, 0U, 0U, 0U, 0U
        };
        struct starstruck_renderer2d pr;
        uint32_t x, y;
        for (x = 0U; x < 1024U; ++x) padded[x] = 0xAAAAAAAAU;
        assert(starstruck_renderer2d_init(&pr, padded, sizeof(padded), &pfb));
        starstruck_renderer2d_fill(&pr, -5, -5, 100U, 100U, 0x000000U);
        starstruck_renderer2d_blend(&pr, -5, -5, 100U, 100U, 0xFFFFFFU, 255U);
        starstruck_renderer2d_round_rect(&pr, 20, 0, 40U, 8U, 4U,
            0x0000FFU, 128U);
        for (y = 0U; y < 8U; ++y) {
            for (x = 0U; x < 40U; ++x) {
                if (x >= 32U) assert(padded[y * 40U + x] == 0xAAAAAAAAU);
                else if (x < 20U) assert(padded[y * 40U + x] == 0x00FFFFFFU);
            }
        }
        assert(padded[0U * 40U + 20U] == 0x00FFFFFFU);
        assert(padded[4U * 40U + 20U] == 0x007F7FFFU);
        starstruck_renderer2d_set_clip(&pr, 2, 2, 3U, 3U);
        starstruck_renderer2d_fill(&pr, 0, 0, 32U, 8U, 0x112233U);
        starstruck_renderer2d_blend(&pr, 0, 0, 32U, 8U, 0x000000U, 0U);
        starstruck_renderer2d_clear_clip(&pr);
        for (y = 0U; y < 8U; ++y)
            for (x = 0U; x < 20U; ++x)
                assert(padded[y * 40U + x] ==
                    (x >= 2U && x < 5U && y >= 2U && y < 5U
                        ? 0x00112233U : 0x00FFFFFFU));
    }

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
        {
            /* The centred name has fully white letter pixels in its row. */
            uint32_t sx, sy, white = 0U;
            for (sy = 94U; sy < 108U; ++sy)
                for (sx = 120U; sx < 200U; ++sx)
                    if (splash_buffer[sy * 320U + sx] == 0x00FFFFFFU) ++white;
            assert(white > 20U);
        }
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
        /* The close button's white X, then its red lower half. */
        assert(window_buffer[65U * 640U + 552U] == 0x00FFFFFFU);
        {
            uint32_t red = window_buffer[74U * 640U + 540U];
            assert(((red >> 16) & 0xFFU) > 0xC0U && (red & 0xFFU) < 0x70U);
        }
        /* The minimize button stays light glass, not red. */
        {
            uint32_t pale = window_buffer[63U * 640U + 486U];
            assert((pale & 0xFFU) > 0xD0U);
        }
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
            /* The Terminal draws its own body now (terminal_app.c), so
             * clear the probe pixel and check Explorer draws over it. */
            uint32_t before = 0U;
            desktop_buffer[180U * 640U + 220U] = before;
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

    {
        /*
         * Start orb and start menu land exactly on the layout's rectangles,
         * so what is drawn is what can be clicked.
         */
        static uint32_t menu_buffer[640U * 400U], first[640U * 400U];
        struct starstruck_framebuffer_info menu_fb =
            info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        struct starstruck_desktop_layout layout;
        uint32_t pixel, i;
        menu_fb.width = 640U;
        menu_fb.height = 400U;
        menu_fb.pixels_per_scanline = 640U;
        menu_fb.byte_size = sizeof(menu_buffer);
        assert(starstruck_renderer2d_init(
            &renderer, menu_buffer, sizeof(menu_buffer), &menu_fb));
        assert(starstruck_desktop_layout_init(&layout, 640U, 400U));
        assert(layout.has_orb == 1U && layout.has_start_menu == 1U);
        starstruck_renderer2d_desktop_background(&renderer);
        /* Inside the orb, beside the star: glassy blue. */
        pixel = menu_buffer[(uint32_t)(layout.orb.y + 26) * 640U +
                            (uint32_t)(layout.orb.x + 10)];
        assert((pixel & 0xFFU) > ((pixel >> 16) & 0xFFU));
        assert((pixel & 0xFFU) > 0x60U);
        /* The centre of the star is white. */
        assert(menu_buffer[(uint32_t)(layout.orb.y + 20) * 640U +
                           (uint32_t)(layout.orb.x + 18)] == 0x00FFFFFFU);

        /* A closed menu draws nothing. */
        for (i = 0U; i < 640U * 400U; ++i) first[i] = menu_buffer[i];
        starstruck_renderer2d_start_menu(&renderer, &layout);
        for (i = 0U; i < 640U * 400U; ++i) assert(menu_buffer[i] == first[i]);

        assert(starstruck_desktop_layout_set_start_menu_open(&layout, 1U));
        starstruck_renderer2d_start_menu(&renderer, &layout);
        /* The white apps pane on the left... */
        pixel = menu_buffer[(uint32_t)(layout.start_menu.y + 60) * 640U +
                            (uint32_t)(layout.start_menu.x + 150)];
        assert((pixel & 0xFFU) > 0xE0U && ((pixel >> 16) & 0xFFU) > 0xE0U);
        /* ...each row's icon tile in its app colour... */
        pixel = menu_buffer[(uint32_t)(layout.start_items[0].y + 28) * 640U +
                            (uint32_t)(layout.start_items[0].x + 20)];
        assert(((pixel >> 16) & 0xFFU) > (pixel & 0xFFU));
        pixel = menu_buffer[(uint32_t)(layout.start_items[1].y + 28) * 640U +
                            (uint32_t)(layout.start_items[1].x + 20)];
        assert((pixel & 0xFFU) > ((pixel >> 16) & 0xFFU));
        /* ...and the darker glass column on the right, under the avatar. */
        pixel = menu_buffer[(uint32_t)(layout.start_menu.y + 200) * 640U +
                            (uint32_t)(layout.start_menu.x + 270)];
        assert(((pixel >> 16) & 0xFFU) < 0xA0U);
        /* Nothing is drawn outside the menu and its shadow. */
        assert(menu_buffer[5U * 640U + 5U] == first[5U * 640U + 5U]);
        assert(menu_buffer[(uint32_t)(layout.shelf.y + 30) * 640U + 600U] ==
               first[(uint32_t)(layout.shelf.y + 30) * 640U + 600U]);
    }

    {
        /* Night wallpaper: the same picture on every redraw, at odd sizes too. */
        static uint32_t first[641U * 401U + 1024U], second[641U * 401U + 1024U];
        struct starstruck_framebuffer_info night = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        uint32_t sizes[3][2] = {{641U, 401U}, {320U, 160U}, {100U, 90U}};
        uint32_t s, i;
        for (s = 0U; s < 3U; ++s) {
            uint32_t count = sizes[s][0] * sizes[s][1];
            night.width = sizes[s][0];
            night.height = sizes[s][1];
            night.pixels_per_scanline = sizes[s][0];
            night.byte_size = (uint64_t)count * 4ULL;
            for (i = 0U; i < count; ++i) { first[i] = 0U; second[i] = 0x00FF00FFU; }
            assert(starstruck_renderer2d_init(&renderer, first, sizeof(first), &night));
            starstruck_renderer2d_desktop_background(&renderer);
            assert(starstruck_renderer2d_init(&renderer, second, sizeof(second), &night));
            starstruck_renderer2d_desktop_background(&renderer);
            for (i = 0U; i < count; ++i) assert(first[i] == second[i]);
        }
        /* Sky above, darker lake below the horizon at two thirds. */
        night.width = 641U; night.height = 401U; night.pixels_per_scanline = 641U;
        night.byte_size = 641ULL * 401ULL * 4ULL;
        assert(starstruck_renderer2d_init(&renderer, first, sizeof(first), &night));
        starstruck_renderer2d_desktop_background(&renderer);
        assert((first[2U * 641U + 2U] & 0xFFU) > (first[2U * 641U + 2U] >> 16 & 0xFFU));
        assert(first[395U * 641U + 2U] != first[2U * 641U + 2U]);
    }

    {
        /* Frosted glass: a flat colour stays flat, a bright dot spreads,
         * and nothing outside the rectangle changes. */
        uint32_t i, ring_sum = 0U;
        fb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        assert(starstruck_renderer2d_init(&renderer, buffer, sizeof(buffer), &fb));
        for (i = 0U; i < 64U * 48U; ++i) buffer[i] = 0x00404040U;
        starstruck_renderer2d_frost(&renderer, 8, 8, 20U, 20U, 3U);
        for (i = 0U; i < 64U * 48U; ++i) assert(buffer[i] == 0x00404040U);

        for (i = 0U; i < 64U * 48U; ++i) buffer[i] = 0U;
        buffer[18U * 64U + 18U] = 0x00FFFFFFU;
        buffer[2U * 64U + 2U] = 0x00FFFFFFU; /* outside the rectangle */
        starstruck_renderer2d_frost(&renderer, 10, 10, 16U, 16U, 2U);
        assert(buffer[18U * 64U + 18U] != 0x00FFFFFFU);
        assert(buffer[18U * 64U + 18U] != 0U);
        assert(buffer[17U * 64U + 19U] != 0U);
        assert(buffer[2U * 64U + 2U] == 0x00FFFFFFU);
        assert(buffer[18U * 64U + 9U] == 0U);
        assert(buffer[18U * 64U + 26U] == 0U);
        assert(buffer[9U * 64U + 18U] == 0U);
        for (i = 0U; i < 64U * 48U; ++i) ring_sum |= buffer[i] & 0xFF000000U;
        assert(ring_sum == 0U);

        /* Radius, clipping and empty input are bounded and safe. */
        starstruck_renderer2d_frost(&renderer, -30, -30, UINT32_MAX, UINT32_MAX, 1000U);
        starstruck_renderer2d_frost(&renderer, 0, 0, 1U, 1U, 4U);
        starstruck_renderer2d_frost(&renderer, 70, 70, 4U, 4U, 2U);
        starstruck_renderer2d_frost(&renderer, 4, 4, 0U, 4U, 2U);
        starstruck_renderer2d_frost(&renderer, 4, 4, 4U, 4U, 0U);
        starstruck_renderer2d_frost(0, 4, 4, 4U, 4U, 2U);
    }

    {
        /* Reflection: the row just above the icon's bottom edge lands first,
         * fully mirrored, and fades row by row. */
        uint32_t i;
        fb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        assert(starstruck_renderer2d_init(&renderer, buffer, sizeof(buffer), &fb));
        for (i = 0U; i < 64U * 48U; ++i) buffer[i] = 0U;
        starstruck_renderer2d_fill(&renderer, 10, 10, 8U, 1U, 0xFF0000U);
        starstruck_renderer2d_fill(&renderer, 10, 19, 8U, 1U, 0x00FF00U);
        starstruck_renderer2d_reflect(&renderer, 10, 20, 8U, 22, 10U, 200U);
        assert((buffer[22U * 64U + 12U] & 0x0000FF00U) != 0U);
        assert((buffer[22U * 64U + 12U] & 0x00FF0000U) == 0U);
        assert((buffer[31U * 64U + 12U] & 0x00FF0000U) != 0U);
        assert((buffer[31U * 64U + 12U] & 0x00FF0000U) <
            (0xC8U << 16));
        assert((buffer[22U * 64U + 12U] >> 8 & 255U) == 0xC8U);
        assert(buffer[22U * 64U + 9U] == 0U);
        assert(buffer[22U * 64U + 18U] == 0U);
        assert(buffer[32U * 64U + 12U] == 0U);
        assert(buffer[19U * 64U + 12U] == 0x0000FF00U);

        /* The fade is squared, so half-way down it is well under half. */
        for (i = 0U; i < 64U * 48U; ++i) buffer[i] = 0U;
        starstruck_renderer2d_fill(&renderer, 10, 10, 8U, 10U, 0xFFFFFFU);
        starstruck_renderer2d_reflect(&renderer, 10, 20, 8U, 22, 10U, 200U);
        assert((buffer[22U * 64U + 12U] & 255U) == 0xC8U);
        assert((buffer[27U * 64U + 12U] & 255U) != 0U);
        assert((buffer[27U * 64U + 12U] & 255U) < 0x40U);
        assert((buffer[26U * 64U + 12U] & 255U) >
            (buffer[27U * 64U + 12U] & 255U));
        for (i = 0U; i < 64U * 48U; ++i) buffer[i] = 0U;

        /* Overlap, zero sizes and off-screen rows are refused or clipped. */
        starstruck_renderer2d_reflect(&renderer, 10, 20, 8U, 15, 4U, 200U);
        assert(buffer[15U * 64U + 12U] == 0U);
        starstruck_renderer2d_reflect(&renderer, 10, 20, 0U, 22, 4U, 200U);
        starstruck_renderer2d_reflect(&renderer, 10, 20, 8U, 22, 0U, 200U);
        starstruck_renderer2d_reflect(&renderer, -20, 3, 100U, 40, 30U, 255U);
        starstruck_renderer2d_reflect(&renderer, 0, 48, 64U, INT32_MAX - 2, 30U, 255U);
        starstruck_renderer2d_reflect(0, 0, 4, 4U, 8, 2U, 255U);
    }

    {
        /*
         * Open apps are marked on the taskbar: a bright bar under the
         * focused app, a dimmer bar under a minimized one, and nothing
         * under apps that are not open.
         */
        static uint32_t plain[640U * 400U], marked[640U * 400U];
        struct starstruck_framebuffer_info bar_fb =
            info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        struct starstruck_desktop_layout layout;
        uint32_t bar_y, plate_y, focused_bar, open_bar, i;
        bar_fb.width = 640U;
        bar_fb.height = 400U;
        bar_fb.pixels_per_scanline = 640U;
        bar_fb.byte_size = sizeof(plain);
        assert(starstruck_desktop_layout_init(&layout, 640U, 400U));
        assert(starstruck_renderer2d_init(
            &renderer, plain, sizeof(plain), &bar_fb));
        starstruck_renderer2d_desktop_background(&renderer);
        assert(starstruck_renderer2d_init(
            &renderer, marked, sizeof(marked), &bar_fb));
        starstruck_renderer2d_desktop_background_taskbar(
            &renderer, (1U << 0) | (1U << 2), 0U);
        bar_y = (uint32_t)layout.shelf.y + STARSTRUCK_DESKTOP_SHELF_HEIGHT - 5U;
        plate_y = (uint32_t)layout.shelf.y + 20U;
        focused_bar = marked[bar_y * 640U + (uint32_t)layout.dock[0].x + 16U];
        open_bar = marked[bar_y * 640U + (uint32_t)layout.dock[2].x + 16U];
        /* The focused bar is near white; the open one is pale but dimmer. */
        assert((focused_bar & 0xFFU) > 0xE8U &&
               ((focused_bar >> 8) & 0xFFU) > 0xE8U &&
               ((focused_bar >> 16) & 0xFFU) > 0xE8U);
        assert((open_bar & 0xFFU) > 0xC0U);
        assert(((open_bar >> 16) & 0xFFU) < ((focused_bar >> 16) & 0xFFU));
        /* The glass plate shows just left of each open icon. */
        assert(marked[plate_y * 640U + (uint32_t)layout.dock[0].x - 2U] !=
               plain[plate_y * 640U + (uint32_t)layout.dock[0].x - 2U]);
        assert(marked[plate_y * 640U + (uint32_t)layout.dock[2].x - 2U] !=
               plain[plate_y * 640U + (uint32_t)layout.dock[2].x - 2U]);
        /* Apps that are not open look exactly as before. */
        for (i = 0U; i < 40U; ++i) {
            uint32_t at = ((uint32_t)layout.shelf.y + 2U + i) * 640U +
                (uint32_t)layout.dock[1].x + 16U;
            assert(marked[at] == plain[at]);
        }
        /* No open apps draws the same pixels as the plain desktop. */
        starstruck_renderer2d_desktop_background_taskbar(
            &renderer, 0U, STARSTRUCK_DESKTOP_DOCK_SLOTS);
        for (i = 0U; i < 640U * 400U; ++i)
            assert(marked[i] == plain[i]);
    }

    {
        /*
         * A back buffer frame is copied to the screen row by row: only the
         * asked-for rows change, the padding past each row is left alone,
         * and rows past the bottom are ignored.
         */
        static uint32_t screen_px[1024U], back_px[1024U]; /* one page each */
        struct starstruck_framebuffer_info pad_fb =
            info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        struct starstruck_framebuffer_info other_fb;
        struct starstruck_renderer2d screen, back, other;
        uint32_t x, y;
        pad_fb.width = 20U;
        pad_fb.height = 10U;
        pad_fb.pixels_per_scanline = 24U;
        pad_fb.byte_size = sizeof(screen_px);
        for (y = 0U; y < 10U; ++y)
            for (x = 0U; x < 24U; ++x) {
                back_px[y * 24U + x] = 0x00100000U + y * 24U + x;
                screen_px[y * 24U + x] = 0xDEADBEEFU;
            }
        assert(starstruck_renderer2d_init(
            &screen, screen_px, sizeof(screen_px), &pad_fb));
        assert(starstruck_renderer2d_init(
            &back, back_px, sizeof(back_px), &pad_fb));
        assert(starstruck_renderer2d_present_rows(&screen, &back, 2U, 3U));
        for (y = 0U; y < 10U; ++y)
            for (x = 0U; x < 24U; ++x) {
                int copied = y >= 2U && y < 5U && x < 20U;
                assert(screen_px[y * 24U + x] ==
                       (copied ? back_px[y * 24U + x] : 0xDEADBEEFU));
            }
        /* Asking for more rows than are left stops at the bottom. */
        assert(starstruck_renderer2d_present_rows(&screen, &back, 8U, 100U));
        assert(screen_px[9U * 24U + 19U] == back_px[9U * 24U + 19U]);
        assert(screen_px[7U * 24U] == 0xDEADBEEFU);
        assert(starstruck_renderer2d_present_rows(&screen, &back, 10U, 1U));
        /* Screens of different shapes are refused. */
        other_fb = pad_fb;
        other_fb.pixels_per_scanline = 20U;
        assert(starstruck_renderer2d_init(
            &other, back_px, sizeof(back_px), &other_fb));
        assert(!starstruck_renderer2d_present_rows(&screen, &other, 0U, 1U));
        assert(!starstruck_renderer2d_present_rows(&screen, 0, 0U, 1U));
    }

    /*
     * Clip rectangle: drawing stays inside it, and redrawing the whole
     * desktop with the taskbar as the clip gives exactly the pixels a full
     * redraw gives (the taskbar's blur and reflections lie inside it).
     */
    {
        static uint32_t want[640U * 400U], got[640U * 400U];
        struct starstruck_framebuffer_info clip_fb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        struct starstruck_renderer2d full, part;
        struct starstruck_desktop_layout layout;
        int32_t sx, sy;
        uint32_t i, x, y, sw, sh;
        clip_fb.width = 640U;
        clip_fb.height = 400U;
        clip_fb.pixels_per_scanline = 640U;
        clip_fb.byte_size = sizeof(want);
        assert(starstruck_renderer2d_init(&full, want, sizeof(want), &clip_fb));
        assert(starstruck_renderer2d_init(&part, got, sizeof(got), &clip_fb));
        assert(part.clip_active == 0U);

        /* Primitives write only inside the clip; reads stay inside too. */
        for (i = 0U; i < 640U * 400U; ++i) got[i] = 0x00010203U;
        starstruck_renderer2d_set_clip(&part, 10, 20, 30U, 5U);
        starstruck_renderer2d_fill(&part, 0, 0, 640U, 400U, 0xFFFFFFU);
        starstruck_renderer2d_blend(&part, 0, 0, 640U, 400U, 0x000000U, 128U);
        starstruck_renderer2d_pixel(&part, 9, 20, 0xFF0000U);
        starstruck_renderer2d_frost(&part, 0, 0, 640U, 400U, 4U);
        starstruck_renderer2d_text(&part, 0, 18, "STARSTRUCKOS", 0x00FF00U, 2U);
        for (y = 0U; y < 400U; ++y)
            for (x = 0U; x < 640U; ++x) {
                int in = x >= 10U && x < 40U && y >= 20U && y < 25U;
                if (!in) assert(got[y * 640U + x] == 0x00010203U);
            }
        assert(got[22U * 640U + 25U] != 0x00010203U);
        /* A clip off the screen draws nothing at all. */
        starstruck_renderer2d_set_clip(&part, 700, 500, 10U, 10U);
        starstruck_renderer2d_fill(&part, 0, 0, 640U, 400U, 0x123456U);
        for (i = 0U; i < 640U * 400U; ++i)
            assert(got[i] == 0x00010203U || (i % 640U >= 10U && i % 640U < 40U));
        starstruck_renderer2d_clear_clip(&part);
        assert(part.clip_active == 0U);

        /* Old frame: nothing open. New frame: the terminal open and focused. */
        assert(starstruck_desktop_layout_init(&layout, 640U, 400U));
        starstruck_renderer2d_desktop_background_taskbar(&part, 0U,
            STARSTRUCK_DESKTOP_DOCK_SLOTS);
        starstruck_renderer2d_desktop_background_taskbar(&full, 1U << 2, 2U);
        sx = layout.shelf.x;
        sy = layout.shelf.y;
        sw = layout.shelf.width;
        sh = layout.shelf.height + STARSTRUCK_DESKTOP_SHELF_MARGIN;
        starstruck_renderer2d_set_clip(&part, sx, sy, sw, sh);
        starstruck_renderer2d_desktop_background_taskbar(&part, 1U << 2, 2U);
        starstruck_renderer2d_clear_clip(&part);
        for (i = 0U; i < 640U * 400U; ++i) assert(got[i] == want[i]);
    }

    /*
     * Hover: a highlight behind the icon under the pointer, drawn only in
     * that slot; no hover matches the plain taskbar; and redrawing just the
     * taskbar with the hover gives the same frame as a full redraw.
     */
    {
        static uint32_t plain[640U * 400U], hover[640U * 400U], part[640U * 400U];
        struct starstruck_framebuffer_info hfb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        struct starstruck_renderer2d rp, rh, rpart;
        struct starstruck_desktop_layout layout;
        struct starstruck_desktop_rect damage;
        uint32_t i, x, y, changed = 0U, outside = 0U;
        hfb.width = 640U;
        hfb.height = 400U;
        hfb.pixels_per_scanline = 640U;
        hfb.byte_size = sizeof(plain);
        assert(starstruck_desktop_layout_init(&layout, 640U, 400U));
        assert(starstruck_renderer2d_init(&rp, plain, sizeof(plain), &hfb));
        assert(starstruck_renderer2d_init(&rh, hover, sizeof(hover), &hfb));
        assert(starstruck_renderer2d_init(&rpart, part, sizeof(part), &hfb));
        starstruck_renderer2d_desktop_background_taskbar(&rp, 0U,
            STARSTRUCK_DESKTOP_DOCK_SLOTS);
        starstruck_renderer2d_desktop_taskbar_hover(&rh, 0U,
            STARSTRUCK_DESKTOP_DOCK_SLOTS, STARSTRUCK_DESKTOP_DOCK_SLOTS);
        for (i = 0U; i < 640U * 400U; ++i) assert(hover[i] == plain[i]);

        starstruck_renderer2d_desktop_taskbar_hover(&rh, 0U,
            STARSTRUCK_DESKTOP_DOCK_SLOTS, 1U);
        for (y = 0U; y < 400U; ++y)
            for (x = 0U; x < 640U; ++x) {
                int near = (int32_t)x >= layout.dock[1].x - 6 &&
                    (int32_t)x < layout.dock[1].x + 38 &&
                    (int32_t)y >= layout.shelf.y &&
                    (int32_t)y < layout.shelf.y + (int32_t)layout.shelf.height;
                if (hover[y * 640U + x] != plain[y * 640U + x]) {
                    if (near) ++changed; else ++outside;
                }
            }
        assert(changed > 100U && outside == 0U);
        /* Brighter right beside the icon, on the plate's left edge. */
        {
            uint32_t at = (uint32_t)(layout.dock[1].y + 16) * 640U +
                (uint32_t)(layout.dock[1].x - 2);
            assert((hover[at] & 0xFFU) > (plain[at] & 0xFFU));
        }
        /* Hovering an open app is different again but stays in its slot. */
        starstruck_renderer2d_desktop_taskbar_hover(&rpart, 1U << 1,
            STARSTRUCK_DESKTOP_DOCK_SLOTS, STARSTRUCK_DESKTOP_DOCK_SLOTS);
        starstruck_renderer2d_desktop_taskbar_hover(&rp, 1U << 1,
            STARSTRUCK_DESKTOP_DOCK_SLOTS, 1U);
        {
            uint32_t at = (uint32_t)(layout.dock[1].y + 16) * 640U +
                (uint32_t)(layout.dock[1].x - 2);
            assert((plain[at] & 0xFFU) > (part[at] & 0xFFU));
        }

        /* Taskbar-only redraw: plain frame, then hover slot 3 in the clip. */
        starstruck_renderer2d_desktop_background_taskbar(&rpart, 0U,
            STARSTRUCK_DESKTOP_DOCK_SLOTS);
        starstruck_renderer2d_desktop_taskbar_hover(&rh, 0U,
            STARSTRUCK_DESKTOP_DOCK_SLOTS, 3U);
        assert(starstruck_desktop_taskbar_damage(&layout, &damage));
        starstruck_renderer2d_set_clip(&rpart, damage.x, damage.y,
            damage.width, damage.height);
        starstruck_renderer2d_desktop_taskbar_hover(&rpart, 0U,
            STARSTRUCK_DESKTOP_DOCK_SLOTS, 3U);
        starstruck_renderer2d_clear_clip(&rpart);
        for (i = 0U; i < 640U * 400U; ++i) assert(part[i] == hover[i]);
    }

    /*
     * Hover on the start orb and the caption buttons: each lights up only
     * its own spot (the orb's reflection on the shelf floor included), and
     * redrawing just the taskbar or just the title bar with the new hover
     * gives the same frame as a full redraw.
     */
    {
        static uint32_t plain[640U * 400U], lit[640U * 400U], part[640U * 400U];
        struct starstruck_framebuffer_info hfb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        struct starstruck_renderer2d rp, rl, rpart;
        struct starstruck_desktop_layout layout;
        struct starstruck_desktop_rect damage;
        uint32_t inside, outside, c, i;
        hfb.width = 640U;
        hfb.height = 400U;
        hfb.pixels_per_scanline = 640U;
        hfb.byte_size = sizeof(plain);
        assert(starstruck_desktop_layout_init(&layout, 640U, 400U));
        assert(starstruck_desktop_layout_set_window(&layout, 60, 40, 520U, 250U));
        assert(starstruck_renderer2d_init(&rp, plain, sizeof(plain), &hfb));
        assert(starstruck_renderer2d_init(&rl, lit, sizeof(lit), &hfb));
        assert(starstruck_renderer2d_init(&rpart, part, sizeof(part), &hfb));
        assert(rp.hover_control == STARSTRUCK_RENDERER2D_HOVER_NONE);
        hover_scene(&rp, STARSTRUCK_RENDERER2D_HOVER_NONE);

        /* Orb: brighter core, all changes inside the taskbar near the orb. */
        hover_scene(&rl, STARSTRUCK_RENDERER2D_HOVER_START_ORB);
        assert(starstruck_desktop_taskbar_damage(&layout, &damage));
        hover_diff(plain, lit, layout.orb.x - 4, damage.y,
            layout.orb.x + (int32_t)layout.orb.width + 4,
            damage.y + (int32_t)damage.height, &inside, &outside);
        assert(inside > 200U && outside == 0U);
        {
            uint32_t at = (uint32_t)(layout.orb.y + 6) * 640U +
                (uint32_t)(layout.orb.x + 18);
            assert((lit[at] & 0xFFU) >= (plain[at] & 0xFFU));
            at = (uint32_t)(layout.orb.y + 26) * 640U +
                (uint32_t)(layout.orb.x + 8);
            assert((lit[at] & 0xFFU) > (plain[at] & 0xFFU));
        }
        /* Taskbar-only redraw of the orb hover matches the full frame. */
        for (i = 0U; i < 640U * 400U; ++i) part[i] = plain[i];
        starstruck_renderer2d_set_clip(&rpart, damage.x, damage.y,
            damage.width, damage.height);
        hover_scene(&rpart, STARSTRUCK_RENDERER2D_HOVER_START_ORB);
        starstruck_renderer2d_clear_clip(&rpart);
        for (i = 0U; i < 640U * 400U; ++i) assert(part[i] == lit[i]);

        /* Caption buttons: each changes only around itself. */
        for (c = 0U; c < 3U; ++c) {
            enum starstruck_desktop_hit hit = starstruck_desktop_hover_target(
                &layout, layout.controls[c].x + 3, layout.controls[c].y + 3);
            uint32_t control =
                hit == STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE ?
                    STARSTRUCK_RENDERER2D_HOVER_MINIMIZE :
                hit == STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE ?
                    STARSTRUCK_RENDERER2D_HOVER_MAXIMIZE :
                    STARSTRUCK_RENDERER2D_HOVER_CLOSE;
            assert(hit == STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE ||
                   hit == STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE ||
                   hit == STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE);
            hover_scene(&rl, control);
            hover_diff(plain, lit, layout.controls[c].x - 3,
                layout.controls[c].y - 3,
                layout.controls[c].x + (int32_t)layout.controls[c].width + 3,
                layout.controls[c].y + (int32_t)layout.controls[c].height + 3,
                &inside, &outside);
            assert(inside > 50U && outside == 0U);

            /* Title-bar-only redraw matches the full frame. */
            assert(starstruck_desktop_caption_damage(&layout, &damage));
            assert(starstruck_desktop_caption_redraw_alone(&layout));
            for (i = 0U; i < 640U * 400U; ++i) part[i] = plain[i];
            starstruck_renderer2d_set_clip(&rpart, damage.x, damage.y,
                damage.width, damage.height);
            hover_scene(&rpart, control);
            starstruck_renderer2d_clear_clip(&rpart);
            for (i = 0U; i < 640U * 400U; ++i) assert(part[i] == lit[i]);
        }
        /* Unknown values mean no hover. */
        starstruck_renderer2d_set_hover_control(&rl, 99U);
        assert(rl.hover_control == STARSTRUCK_RENDERER2D_HOVER_NONE);
        starstruck_renderer2d_set_hover_control(0, 1U);
    }

    /*
     * Dragging a window: redrawing only where it was and where it is now
     * (grown to take in any glass it touches) gives the same frame as a
     * full redraw, in open space, next to the taskbar and over the open
     * start menu.
     */
    {
        static uint32_t full[640U * 400U], part[640U * 400U];
        struct starstruck_framebuffer_info dfb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        struct starstruck_desktop_layout probe;
        dfb.width = 640U;
        dfb.height = 400U;
        dfb.pixels_per_scanline = 640U;
        dfb.byte_size = sizeof(full);
        check_move_over(full, part, &dfb, 300, 120, 240, 90);
        check_move_over(full, part, &dfb, 200, 20, 260, 40);
        check_window_move(full, part, &dfb, 60, 40, 90, 70, 300U, 180U, 0U);
        check_window_move(full, part, &dfb, 90, 70, 60, 40, 300U, 180U, 0U);
        check_window_move(full, part, &dfb, 60, 40, 70, 140, 400U, 220U, 0U);
        assert(starstruck_desktop_layout_init(&probe, 640U, 400U));
        assert(starstruck_desktop_layout_set_start_menu_open(&probe, 1U));
        check_window_move(full, part, &dfb,
            probe.start_menu.x + 40, 20, probe.start_menu.x + 60, 30,
            300U, 180U, 1U);
        check_window_typing(full, part, &dfb, 60, 40, 300U, 180U, 0U);
        check_window_typing(full, part, &dfb, 60, 140, 400U, 220U, 0U);
        check_window_typing(full, part, &dfb,
            probe.start_menu.x + 40, 20, 300U, 180U, 1U);
    }

    /*
     * A button for every open app: with Task Manager open the taskbar has
     * six buttons, and the drawn sixth icon sits where the layout's sixth
     * button is, so clicks land on what is drawn.
     */
    {
        static uint32_t five[640U * 400U], six[640U * 400U];
        struct starstruck_framebuffer_info tfb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        struct starstruck_renderer2d r5, r6;
        struct starstruck_desktop_layout l6;
        const uint8_t apps[6] = {1U, 2U, 3U, 4U, 5U, 6U};
        const uint8_t bad[5] = {1U, 2U, 3U, 9U, 5U};
        int32_t cx, cy;
        tfb.width = 640U; tfb.height = 400U; tfb.pixels_per_scanline = 640U;
        tfb.byte_size = sizeof(five);
        assert(starstruck_renderer2d_init(&r5, five, sizeof(five), &tfb));
        assert(starstruck_renderer2d_init(&r6, six, sizeof(six), &tfb));
        assert(r5.taskbar_count == 5U && r5.taskbar_apps[4] == 5U);
        assert(!starstruck_renderer2d_set_taskbar(&r6, apps, 4U));
        assert(!starstruck_renderer2d_set_taskbar(&r6, apps, 9U));
        assert(!starstruck_renderer2d_set_taskbar(&r6, bad, 5U));
        assert(!starstruck_renderer2d_set_taskbar(&r6, 0, 6U));
        assert(!starstruck_renderer2d_set_taskbar(0, apps, 6U));
        assert(r6.taskbar_count == 5U);
        assert(starstruck_renderer2d_set_taskbar(&r6, apps, 6U));
        assert(starstruck_desktop_layout_init(&l6, 640U, 400U));
        assert(starstruck_desktop_layout_set_dock_count(&l6, 6U));
        starstruck_renderer2d_desktop_background_taskbar(&r5, 0U, STARSTRUCK_DESKTOP_DOCK_SLOTS);
        starstruck_renderer2d_desktop_background_taskbar(&r6, 1U << 5, 5U);
        /* The icon's white rim at the layout's sixth button. */
        cx = l6.dock[5].x + 1;
        cy = l6.dock[5].y + (int32_t)l6.dock[5].height / 2;
        assert((six[cy * 640 + cx] & 0xFFU) > 0xC0U);
        assert(six[cy * 640 + cx] != five[cy * 640 + cx]);
        /* Teal tile inside it (Task Manager), not the wallpaper. */
        cx = l6.dock[5].x + 5; cy = l6.dock[5].y + 24;
        assert(six[cy * 640 + cx] != five[cy * 640 + cx]);
    }

    /*
     * A taskbar button's name label: it appears above the button under
     * the pointer, stays inside the taskbar's redraw area, and redrawing
     * only that area to show it matches a full redraw.
     */
    {
        static uint32_t plain[640U * 400U], part[640U * 400U], full[640U * 400U];
        struct starstruck_framebuffer_info tfb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
        struct starstruck_renderer2d rp, rq, rf;
        struct starstruck_desktop_layout tl;
        struct starstruck_desktop_rect area;
        uint32_t i, changed = 0U;
        tfb.width = 640U; tfb.height = 400U; tfb.pixels_per_scanline = 640U;
        tfb.byte_size = sizeof(plain);
        assert(starstruck_renderer2d_init(&rp, plain, sizeof(plain), &tfb));
        assert(starstruck_renderer2d_init(&rq, part, sizeof(part), &tfb));
        assert(starstruck_renderer2d_init(&rf, full, sizeof(full), &tfb));
        assert(starstruck_desktop_layout_init(&tl, 640U, 400U));
        assert(starstruck_desktop_taskbar_damage(&tl, &area));
        assert(strcmp(starstruck_renderer2d_app_name(6U), "Task Manager") == 0);
        assert(starstruck_renderer2d_app_name(0U)[0] == '\0');
        assert(starstruck_renderer2d_app_name(9U)[0] == '\0');
        starstruck_renderer2d_desktop_taskbar_hover(&rp, 0U,
            STARSTRUCK_DESKTOP_DOCK_SLOTS, STARSTRUCK_DESKTOP_DOCK_SLOTS);
        starstruck_renderer2d_desktop_taskbar_hover(&rq, 0U,
            STARSTRUCK_DESKTOP_DOCK_SLOTS, STARSTRUCK_DESKTOP_DOCK_SLOTS);
        /* No button, no label. */
        starstruck_renderer2d_taskbar_tooltip(&rq, &tl, STARSTRUCK_DESKTOP_DOCK_SLOTS);
        starstruck_renderer2d_taskbar_tooltip(&rq, &tl, 5U);
        starstruck_renderer2d_taskbar_tooltip(&rq, 0, 2U);
        for (i = 0U; i < 640U * 400U; ++i) assert(part[i] == plain[i]);
        /* Pointer on the Terminal button: redraw only the taskbar area. */
        starstruck_renderer2d_set_clip(&rq, area.x, area.y, area.width, area.height);
        starstruck_renderer2d_desktop_taskbar_hover(&rq, 0U,
            STARSTRUCK_DESKTOP_DOCK_SLOTS, 2U);
        starstruck_renderer2d_taskbar_tooltip(&rq, &tl, 2U);
        starstruck_renderer2d_clear_clip(&rq);
        starstruck_renderer2d_desktop_taskbar_hover(&rf, 0U,
            STARSTRUCK_DESKTOP_DOCK_SLOTS, 2U);
        starstruck_renderer2d_taskbar_tooltip(&rf, &tl, 2U);
        for (i = 0U; i < 640U * 400U; ++i) {
            int32_t px = (int32_t)(i % 640U), py = (int32_t)(i / 640U);
            assert(part[i] == full[i]);
            if (full[i] != plain[i]) {
                ++changed;
                assert(px >= area.x && py >= area.y);
                assert(px < area.x + (int32_t)area.width);
                assert(py < area.y + (int32_t)area.height);
            }
        }
        assert(changed != 0U);
        /* The label itself: dark, above the glass, over the button. */
        {
            int32_t cx = tl.dock[2].x + 16;
            int32_t cy = tl.shelf.y - (int32_t)STARSTRUCK_DESKTOP_TOOLTIP_GAP -
                (int32_t)STARSTRUCK_DESKTOP_TOOLTIP_HEIGHT + 3;
            assert((full[cy * 640 + cx] & 0xFFU) < 0x60U);
            assert(full[cy * 640 + cx] != plain[cy * 640 + cx]);
        }
    }

    fb = info(STARSTRUCK_PIXEL_FORMAT_BGRX8);
    assert(!starstruck_renderer2d_init(&renderer, buffer, 16U, &fb));
    assert(!starstruck_renderer2d_init(&renderer, buffer, sizeof(buffer), 0));
    return 0;
}
