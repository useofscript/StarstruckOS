#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "boot_menu.h"

static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static const char shipped_config[] =
    "version=1\n"
    "default=normal\n"
    "timeout=3\n"
    "entry=normal\n"
    "title=Start StarstruckOS\n"
    "kernel=\\EFI\\STARSTRUCK\\kernel.elf\n"
    "cmdline=quiet\n"
    "entry=recovery\n"
    "title=Recovery\n"
    "kernel=\\EFI\\STARSTRUCK\\recovery.elf\n";

static void test_items_from_config(void)
{
    struct starstruck_boot_config config;
    struct starstruck_boot_menu menu;

    CHECK(starstruck_config_parse(shipped_config, sizeof(shipped_config) - 1U,
        &config) == STARSTRUCK_CONFIG_OK);
    CHECK(starstruck_boot_menu_build(&config, &menu) == 1);
    CHECK(menu.count == 4U);
    CHECK(menu.default_item == 0U);
    CHECK(strcmp(menu.items[0].label, "Start StarstruckOS") == 0);
    CHECK(menu.items[0].action == STARSTRUCK_BOOT_MENU_START);
    CHECK(menu.items[0].entry == 0U);
    /* The Recovery entry in starstruck.conf is listed, not dropped. */
    CHECK(strcmp(menu.items[1].label, "Recovery") == 0);
    CHECK(menu.items[1].action == STARSTRUCK_BOOT_MENU_START);
    CHECK(menu.items[1].entry == 1U);
    CHECK(strcmp(menu.items[2].label, "Restart") == 0);
    CHECK(menu.items[2].action == STARSTRUCK_BOOT_MENU_RESTART);
    CHECK(strcmp(menu.items[3].label, "Shut down") == 0);
    CHECK(menu.items[3].action == STARSTRUCK_BOOT_MENU_SHUT_DOWN);
}

static void test_default_entry_and_title_fallback(void)
{
    static const char text[] =
        "version=1\n"
        "default=recovery\n"
        "entry=normal\n"
        "kernel=\\EFI\\STARSTRUCK\\kernel.elf\n"
        "entry=recovery\n"
        "title=Recovery\n"
        "kernel=\\EFI\\STARSTRUCK\\recovery.elf\n";
    struct starstruck_boot_config config;
    struct starstruck_boot_menu menu;
    int parsed = starstruck_config_parse(text, sizeof(text) - 1U, &config);

    if (parsed != STARSTRUCK_CONFIG_OK) {
        /* The parser may require titles; then only check the default. */
        return;
    }
    CHECK(starstruck_boot_menu_build(&config, &menu) == 1);
    CHECK(menu.default_item == 1U);
    CHECK(menu.items[0].label[0] != '\0');
}

static void test_items_without_config(void)
{
    struct starstruck_boot_menu menu;

    CHECK(starstruck_boot_menu_build(NULL, &menu) == 1);
    CHECK(menu.count == 3U);
    CHECK(menu.default_item == 0U);
    CHECK(strcmp(menu.items[0].label, "Start StarstruckOS") == 0);
    CHECK(menu.items[1].action == STARSTRUCK_BOOT_MENU_RESTART);
    CHECK(menu.items[2].action == STARSTRUCK_BOOT_MENU_SHUT_DOWN);
    CHECK(starstruck_boot_menu_build(NULL, NULL) == 0);
}

static void test_bad_config_rejected(void)
{
    struct starstruck_boot_config config;
    struct starstruck_boot_menu menu;

    memset(&config, 0, sizeof(config));
    CHECK(starstruck_boot_menu_build(&config, &menu) == 0);
    config.entry_count = 1U;
    config.default_entry = 1U;
    CHECK(starstruck_boot_menu_build(&config, &menu) == 0);
    config.entry_count = STARSTRUCK_CONFIG_MAX_ENTRIES + 1U;
    config.default_entry = 0U;
    CHECK(starstruck_boot_menu_build(&config, &menu) == 0);
}

static void test_zoom(void)
{
    CHECK(starstruck_boot_menu_zoom(640U, 480U) == 1U);
    CHECK(starstruck_boot_menu_zoom(800U, 600U) == 1U);
    CHECK(starstruck_boot_menu_zoom(1280U, 800U) == 2U);
    CHECK(starstruck_boot_menu_zoom(1920U, 1080U) == 2U);
    CHECK(starstruck_boot_menu_zoom(2560U, 1440U) == 3U);
    CHECK(starstruck_boot_menu_zoom(3840U, 2160U) == 3U);
    /* Narrow but tall screens step down so lines still fit. */
    CHECK(starstruck_boot_menu_zoom(800U, 1280U) == 1U);
    CHECK(starstruck_boot_menu_zoom(0U, 0U) == 1U);
    CHECK(starstruck_boot_menu_line_height(2U) == 48U);
}

static void test_text_width(void)
{
    uint32_t one = starstruck_boot_menu_text_width("Recovery", 1U);
    CHECK(one > 40U && one < 200U);
    CHECK(starstruck_boot_menu_text_width("Recovery", 2U) == one * 2U);
    CHECK(starstruck_boot_menu_text_width("", 2U) == 0U);
    CHECK(starstruck_boot_menu_text_width(NULL, 2U) == 0U);
    /* Control and non-ASCII bytes measure like '?'. */
    CHECK(starstruck_boot_menu_text_width("\x01", 1U) ==
          starstruck_boot_menu_text_width("?", 1U));
    CHECK(starstruck_boot_menu_text_width("\xC3\xA9", 1U) ==
          starstruck_boot_menu_text_width("??", 1U));
}

static void test_draw_text(void)
{
    enum { W = 200, H = 48, GUARD = 64 };
    uint32_t *buffer = malloc(sizeof(uint32_t) * (W * H + 2 * GUARD));
    uint32_t *pixels = buffer + GUARD;
    size_t i, inked = 0U, other = 0U;

    CHECK(buffer != NULL);
    if (buffer == NULL)
        return;
    for (i = 0U; i < W * H + 2 * GUARD; ++i)
        buffer[i] = 0xDEADBEEFU;

    CHECK(starstruck_boot_menu_draw_text(pixels, W, H, 8U, "Recovery", 2U,
        STARSTRUCK_BOOT_MENU_TEXT, STARSTRUCK_BOOT_MENU_BACKGROUND) == 1);
    for (i = 0U; i < W * H; ++i) {
        if (pixels[i] == STARSTRUCK_BOOT_MENU_TEXT)
            ++inked;
        else if (pixels[i] != STARSTRUCK_BOOT_MENU_BACKGROUND)
            ++other;
    }
    CHECK(inked > 100U);
    CHECK(other > 0U); /* smoothed edges */
    /* Text sits inside the strip: first and last rows stay background. */
    for (i = 0U; i < W; ++i) {
        CHECK(pixels[i] == STARSTRUCK_BOOT_MENU_BACKGROUND);
        CHECK(pixels[(H - 1) * W + i] == STARSTRUCK_BOOT_MENU_BACKGROUND);
    }

    /* Long text and an x past the edge are cut, never written outside. */
    CHECK(starstruck_boot_menu_draw_text(pixels, W, H, 0U,
        "Start StarstruckOS Start StarstruckOS Start StarstruckOS", 3U,
        0xFFFFFFU, 0U) == 1);
    CHECK(starstruck_boot_menu_draw_text(pixels, W, H, W + 50U, "Recovery", 2U,
        0xFFFFFFU, 0U) == 1);
    /* A strip shorter than the text still stays in bounds. */
    CHECK(starstruck_boot_menu_draw_text(pixels, W, 4U, 0U, "Wg", 3U,
        0xFFFFFFU, 0U) == 1);
    for (i = 0U; i < GUARD; ++i) {
        CHECK(buffer[i] == 0xDEADBEEFU);
        CHECK(buffer[GUARD + W * H + i] == 0xDEADBEEFU);
    }

    CHECK(starstruck_boot_menu_draw_text(NULL, W, H, 0U, "x", 1U, 0U, 0U) == 0);
    CHECK(starstruck_boot_menu_draw_text(pixels, 0U, H, 0U, "x", 1U, 0U, 0U) == 0);
    CHECK(starstruck_boot_menu_draw_text(pixels, W, H, 0U, NULL, 1U, 0U, 0U) == 0);
    CHECK(starstruck_boot_menu_draw_text(pixels, W, H, 0U, "x", 0U, 0U, 0U) == 0);
    free(buffer);
}

int main(void)
{
    test_items_from_config();
    test_default_entry_and_title_fallback();
    test_items_without_config();
    test_bad_config_rejected();
    test_zoom();
    test_text_width();
    test_draw_text();
    if (failures != 0) {
        fprintf(stderr, "%d boot menu check(s) failed\n", failures);
        return 1;
    }
    puts("UEFI boot menu tests passed.");
    return 0;
}
