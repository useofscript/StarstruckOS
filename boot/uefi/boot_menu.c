#include "boot_menu.h"

/* Same pre-drawn fonts as the desktop (docs/architecture/desktop-fonts.md). */
#include "../../kernel/x86_64/font_atlas.h"

#define BOOT_MENU_FACE (&starstruck_font_heading)

int starstruck_boot_menu_build(
    const struct starstruck_boot_config *config,
    struct starstruck_boot_menu *menu)
{
    size_t count = 0U;
    unsigned int i;

    if (menu == NULL)
        return 0;
    menu->count = 0U;
    menu->default_item = 0U;
    if (config != NULL &&
        (config->entry_count == 0U ||
         config->entry_count > STARSTRUCK_CONFIG_MAX_ENTRIES ||
         config->default_entry >= config->entry_count))
        return 0;

    if (config == NULL) {
        menu->items[count].label = "Start StarstruckOS";
        menu->items[count].action = STARSTRUCK_BOOT_MENU_START;
        menu->items[count].entry = 0U;
        ++count;
    } else {
        for (i = 0U; i < config->entry_count; ++i) {
            const struct starstruck_boot_entry *entry = &config->entries[i];
            menu->items[count].label =
                entry->title[0] != '\0' ? entry->title : entry->name;
            menu->items[count].action = STARSTRUCK_BOOT_MENU_START;
            menu->items[count].entry = i;
            ++count;
        }
        menu->default_item = config->default_entry;
    }
    menu->items[count].label = "Restart";
    menu->items[count].action = STARSTRUCK_BOOT_MENU_RESTART;
    menu->items[count].entry = 0U;
    ++count;
    menu->items[count].label = "Shut down";
    menu->items[count].action = STARSTRUCK_BOOT_MENU_SHUT_DOWN;
    menu->items[count].entry = 0U;
    ++count;
    menu->count = count;
    return 1;
}

uint32_t starstruck_boot_menu_zoom(uint32_t screen_width, uint32_t screen_height)
{
    uint32_t zoom = screen_height / 400U;
    if (zoom < 1U)
        zoom = 1U;
    if (zoom > 3U)
        zoom = 3U;
    /* Keep "Start StarstruckOS" and the hint line well inside narrow screens. */
    while (zoom > 1U && screen_width < zoom * 480U)
        --zoom;
    return zoom;
}

uint32_t starstruck_boot_menu_line_height(uint32_t zoom)
{
    return 24U * (zoom == 0U ? 1U : zoom);
}

static const struct starstruck_font_glyph *glyph_for(char character)
{
    uint32_t code = (uint32_t)(unsigned char)character;
    if (code < 32U || code > 126U)
        code = '?';
    return &BOOT_MENU_FACE->glyphs[starstruck_font_index(code)];
}

uint32_t starstruck_boot_menu_text_width(const char *text, uint32_t zoom)
{
    uint32_t width = 0U;
    if (text == NULL || zoom == 0U)
        return 0U;
    while (*text != '\0') {
        width += (uint32_t)glyph_for(*text)->advance * zoom;
        ++text;
    }
    return width;
}

static uint32_t mix(uint32_t foreground, uint32_t background, uint32_t coverage)
{
    uint32_t result = 0U;
    uint32_t shift;
    for (shift = 0U; shift <= 16U; shift += 8U) {
        uint32_t f = (foreground >> shift) & 0xFFU;
        uint32_t b = (background >> shift) & 0xFFU;
        result |= ((b * (15U - coverage) + f * coverage) / 15U) << shift;
    }
    return result;
}

int starstruck_boot_menu_draw_text(
    uint32_t *pixels, uint32_t width, uint32_t height,
    uint32_t x, const char *text, uint32_t zoom,
    uint32_t foreground, uint32_t background)
{
    const struct starstruck_font_face *face = BOOT_MENU_FACE;
    uint64_t total;
    uint64_t i;
    int64_t pen;
    int64_t baseline;
    uint32_t text_height;

    if (pixels == NULL || text == NULL || width == 0U || height == 0U ||
        zoom == 0U || zoom > 8U)
        return 0;
    total = (uint64_t)width * height;
    for (i = 0U; i < total; ++i)
        pixels[i] = background;

    /* Centre the ascent + descent box in the strip. */
    text_height = ((uint32_t)face->ascent + face->descent) * zoom;
    baseline = ((int64_t)height - (int64_t)text_height) / 2 +
        (int64_t)face->ascent * zoom;
    pen = x;
    while (*text != '\0') {
        const struct starstruck_font_glyph *glyph = glyph_for(*text);
        const uint8_t *bits = face->bits + glyph->offset;
        uint32_t stride = ((uint32_t)glyph->width + 1U) / 2U;
        int64_t left = pen + (int64_t)glyph->left * zoom;
        int64_t top = baseline - (int64_t)glyph->top * zoom;
        uint32_t row, column, dx, dy;

        if (pen >= (int64_t)width)
            break;
        for (row = 0U; row < glyph->height; ++row) {
            const uint8_t *line = bits + row * stride;
            for (column = 0U; column < glyph->width; ++column) {
                uint32_t coverage = (column & 1U) == 0U ?
                    (uint32_t)(line[column / 2U] >> 4) :
                    (uint32_t)(line[column / 2U] & 15U);
                uint32_t color;
                if (coverage == 0U)
                    continue;
                color = mix(foreground, background, coverage);
                for (dy = 0U; dy < zoom; ++dy) {
                    int64_t py = top + (int64_t)(row * zoom + dy);
                    if (py < 0 || py >= (int64_t)height)
                        continue;
                    for (dx = 0U; dx < zoom; ++dx) {
                        int64_t px = left + (int64_t)(column * zoom + dx);
                        if (px < 0 || px >= (int64_t)width)
                            continue;
                        pixels[(uint64_t)py * width + (uint64_t)px] = color;
                    }
                }
            }
        }
        pen += (int64_t)glyph->advance * zoom;
        ++text;
    }
    return 1;
}
