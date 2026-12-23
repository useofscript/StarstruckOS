#include <stddef.h>
#include "renderer2d.h"
#include "desktop_apps.h"
#include "live_welcome.h"
#include "mascot.h"
#include "explorer_paging.h"
#include "framebuffer.h"
#include "font_atlas.h"

static uint32_t channel_to_mask(uint8_t value, uint32_t mask)
{
    uint32_t bit, count = 0U, source = 0U, packed = 0U;
    uint32_t maximum, scaled;
    for (bit = 0U; bit < 32U; ++bit)
        if ((mask & (1U << bit)) != 0U) ++count;
    if (count == 0U) return 0U;
    maximum = count == 32U ? UINT32_MAX : ((1U << count) - 1U);
    scaled = (uint32_t)(((uint64_t)value * maximum + 127U) / 255U);
    for (bit = 0U; bit < 32U; ++bit) {
        if ((mask & (1U << bit)) != 0U) {
            if ((scaled & (1U << source)) != 0U) packed |= (1U << bit);
            ++source;
        }
    }
    return packed;
}

static uint8_t channel_from_mask(uint32_t pixel, uint32_t mask)
{
    uint32_t bit, target = 0U, value = 0U, maximum;
    for (bit = 0U; bit < 32U; ++bit) {
        if ((mask & (1U << bit)) != 0U) {
            if ((pixel & (1U << bit)) != 0U) value |= (1U << target);
            ++target;
        }
    }
    if (target == 0U) return 0U;
    maximum = target == 32U ? UINT32_MAX : ((1U << target) - 1U);
    return (uint8_t)(((uint64_t)value * 255U + maximum / 2U) / maximum);
}

static uint32_t encode_rgb(
    const struct starstruck_framebuffer_info *info, uint32_t rgb)
{
    uint8_t red = (uint8_t)(rgb >> 16);
    uint8_t green = (uint8_t)(rgb >> 8);
    uint8_t blue = (uint8_t)rgb;
    if (info->pixel_format == STARSTRUCK_PIXEL_FORMAT_RGBX8)
        return (uint32_t)red | ((uint32_t)green << 8) | ((uint32_t)blue << 16);
    if (info->pixel_format == STARSTRUCK_PIXEL_FORMAT_BGRX8)
        return (uint32_t)blue | ((uint32_t)green << 8) | ((uint32_t)red << 16);
    return channel_to_mask(red, info->red_mask) |
        channel_to_mask(green, info->green_mask) |
        channel_to_mask(blue, info->blue_mask) |
        info->reserved_mask;
}

static uint32_t decode_rgb(
    const struct starstruck_framebuffer_info *info, uint32_t pixel)
{
    uint8_t red, green, blue;
    if (info->pixel_format == STARSTRUCK_PIXEL_FORMAT_RGBX8) {
        red = (uint8_t)pixel; green = (uint8_t)(pixel >> 8);
        blue = (uint8_t)(pixel >> 16);
    } else if (info->pixel_format == STARSTRUCK_PIXEL_FORMAT_BGRX8) {
        blue = (uint8_t)pixel; green = (uint8_t)(pixel >> 8);
        red = (uint8_t)(pixel >> 16);
    } else {
        red = channel_from_mask(pixel, info->red_mask);
        green = channel_from_mask(pixel, info->green_mask);
        blue = channel_from_mask(pixel, info->blue_mask);
    }
    return ((uint32_t)red << 16) | ((uint32_t)green << 8) | blue;
}

static uint8_t blend_channel(uint8_t foreground, uint8_t background, uint8_t alpha)
{
    return (uint8_t)(((uint32_t)foreground * alpha +
        (uint32_t)background * (255U - alpha) + 127U) / 255U);
}

/*
 * Blends one pixel at an offset the caller has already checked. Alpha 0
 * and 255 give the background and the colour exactly, so callers need no
 * special cases.
 */
static void blend_offset(
    struct starstruck_renderer2d *renderer, uint64_t offset,
    uint32_t rgb, uint8_t alpha)
{
    uint32_t old_rgb = decode_rgb(renderer->info, renderer->pixels[offset]);
    uint8_t red = blend_channel((uint8_t)(rgb >> 16),
        (uint8_t)(old_rgb >> 16), alpha);
    uint8_t green = blend_channel((uint8_t)(rgb >> 8),
        (uint8_t)(old_rgb >> 8), alpha);
    uint8_t blue = blend_channel((uint8_t)rgb, (uint8_t)old_rgb, alpha);
    renderer->pixels[offset] = encode_rgb(renderer->info,
        ((uint32_t)red << 16) | ((uint32_t)green << 8) | blue);
}

int starstruck_renderer2d_init(
    struct starstruck_renderer2d *renderer,
    volatile void *pixels,
    uint64_t mapped_bytes,
    const struct starstruck_framebuffer_info *info)
{
    struct starstruck_framebuffer_mapping mapping;
    if (renderer == NULL || pixels == NULL ||
        !starstruck_framebuffer_validate(info) ||
        !starstruck_framebuffer_mapping_range(info, &mapping) ||
        mapped_bytes < mapping.byte_size)
        return 0;
    renderer->pixels = (volatile uint32_t *)pixels;
    renderer->info = info;
    renderer->mapped_bytes = mapped_bytes;
    renderer->clip_active = 0U;
    renderer->hover_control = STARSTRUCK_RENDERER2D_HOVER_NONE;
    {
        uint32_t i;
        for (i = 0U; i < STARSTRUCK_DESKTOP_DOCK_SLOTS; ++i)
            renderer->taskbar_apps[i] = (uint8_t)(i + 1U);
        renderer->taskbar_count = STARSTRUCK_DESKTOP_PINNED_SLOTS;
    }
    renderer->clock_time[0] = '\0';
    renderer->clock_date[0] = '\0';
    return 1;
}

int starstruck_renderer2d_set_taskbar(struct starstruck_renderer2d *renderer,
    const uint8_t *apps, uint32_t count)
{
    uint32_t i;
    if (renderer == NULL || apps == NULL ||
        count < STARSTRUCK_DESKTOP_PINNED_SLOTS ||
        count > STARSTRUCK_DESKTOP_DOCK_SLOTS)
        return 0;
    for (i = 0U; i < count; ++i)
        if (apps[i] < 1U || apps[i] > STARSTRUCK_RENDERER2D_TASKBAR_APPS)
            return 0;
    for (i = 0U; i < count; ++i)
        renderer->taskbar_apps[i] = apps[i];
    renderer->taskbar_count = count;
    return 1;
}

void starstruck_renderer2d_set_clip(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height)
{
    int64_t x0 = x, y0 = y, x1, y1;
    if (renderer == NULL || renderer->info == NULL) return;
    x1 = x0 + (int64_t)width;
    y1 = y0 + (int64_t)height;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > renderer->info->width) x1 = renderer->info->width;
    if (y1 > renderer->info->height) y1 = renderer->info->height;
    /* An empty clip is still a clip: nothing draws until it is cleared. */
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    renderer->clip_left = (int32_t)x0;
    renderer->clip_top = (int32_t)y0;
    renderer->clip_right = (int32_t)x1;
    renderer->clip_bottom = (int32_t)y1;
    renderer->clip_active = 1U;
}

void starstruck_renderer2d_clear_clip(struct starstruck_renderer2d *renderer)
{
    if (renderer != NULL) renderer->clip_active = 0U;
}

void starstruck_renderer2d_set_context_hover(
    struct starstruck_renderer2d *renderer, uint32_t row)
{
    if (renderer != NULL)
        renderer->hover_context = row <= STARSTRUCK_DESKTOP_CONTEXT_ITEMS ?
            row : 0U;
}

static void copy_short(char *to, const char *from, uint32_t room)
{
    uint32_t i = 0U;
    if (from != NULL)
        for (; i + 1U < room && from[i] != '\0'; ++i)
            to[i] = from[i];
    to[i] = '\0';
}

void starstruck_renderer2d_set_clock(struct starstruck_renderer2d *renderer,
    const char *time, const char *date)
{
    if (renderer == NULL)
        return;
    copy_short(renderer->clock_time, time, sizeof renderer->clock_time);
    copy_short(renderer->clock_date, date, sizeof renderer->clock_date);
}

void starstruck_renderer2d_set_hover_control(
    struct starstruck_renderer2d *renderer, uint32_t control)
{
    if (renderer == NULL) return;
    renderer->hover_control =
        control <= STARSTRUCK_RENDERER2D_HOVER_CLOSE ?
            control : STARSTRUCK_RENDERER2D_HOVER_NONE;
}

/* Fast skips for loops that draw one column or row at a time. */
static int column_clipped(const struct starstruck_renderer2d *renderer, uint32_t x)
{
    return renderer->clip_active != 0U &&
        ((int64_t)x < renderer->clip_left || (int64_t)x >= renderer->clip_right);
}

static int row_clipped(const struct starstruck_renderer2d *renderer, uint32_t y)
{
    return renderer->clip_active != 0U &&
        ((int64_t)y < renderer->clip_top || (int64_t)y >= renderer->clip_bottom);
}

static int inside_clip(
    const struct starstruck_renderer2d *renderer, int32_t x, int32_t y)
{
    return renderer->clip_active == 0U ||
        (x >= renderer->clip_left && x < renderer->clip_right &&
         y >= renderer->clip_top && y < renderer->clip_bottom);
}

/*
 * Same result as a 1 x 1 starstruck_renderer2d_blend, without the rectangle
 * clipping work: the wallpaper blends hundreds of thousands of single
 * pixels per redraw, so that work was most of its cost.
 */
static void blend_at(
    struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
    uint32_t rgb, uint8_t alpha)
{
    if (x < 0 || y < 0 || (uint32_t)x >= renderer->info->width ||
        (uint32_t)y >= renderer->info->height || !inside_clip(renderer, x, y))
        return;
    blend_offset(renderer, (uint64_t)(uint32_t)y *
        renderer->info->pixels_per_scanline + (uint32_t)x, rgb, alpha);
}

int starstruck_renderer2d_present_rows(
    struct starstruck_renderer2d *screen,
    const struct starstruck_renderer2d *back,
    uint32_t top, uint32_t rows)
{
    const struct starstruck_framebuffer_info *a, *b;
    uint64_t stride, limit;
    uint32_t y, x, end;

    if (screen == NULL || back == NULL || screen->pixels == NULL ||
        back->pixels == NULL || screen->info == NULL || back->info == NULL)
        return 0;
    a = screen->info;
    b = back->info;
    if (a->width != b->width || a->height != b->height ||
        a->pixels_per_scanline != b->pixels_per_scanline ||
        a->pixel_format != b->pixel_format)
        return 0;
    if (top >= a->height || rows == 0U)
        return 1;
    end = rows > a->height - top ? a->height : top + rows;
    stride = a->pixels_per_scanline;
    limit = screen->mapped_bytes < back->mapped_bytes ?
        screen->mapped_bytes : back->mapped_bytes;
    limit /= sizeof(uint32_t);
    for (y = top; y < end; ++y) {
        uint64_t row = (uint64_t)y * stride;
        if (row + a->width > limit)
            return 0;
        for (x = 0U; x < a->width; ++x)
            screen->pixels[row + x] = back->pixels[row + x];
    }
    return 1;
}

void starstruck_renderer2d_pixel(
    struct starstruck_renderer2d *renderer, int32_t x, int32_t y, uint32_t rgb)
{
    uint64_t offset;
    if (renderer == NULL || renderer->pixels == NULL || x < 0 || y < 0 ||
        (uint32_t)x >= renderer->info->width ||
        (uint32_t)y >= renderer->info->height || !inside_clip(renderer, x, y))
        return;
    offset = (uint64_t)(uint32_t)y * renderer->info->pixels_per_scanline +
        (uint32_t)x;
    if (offset > (renderer->mapped_bytes / sizeof(uint32_t)) - 1U)
        return;
    renderer->pixels[offset] = encode_rgb(renderer->info, rgb);
}

static int clip_rectangle(
    const struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    int32_t *left, int32_t *top, int32_t *right, int32_t *bottom)
{
    int64_t x0 = x, y0 = y;
    int64_t x1 = x0 + (int64_t)width;
    int64_t y1 = y0 + (int64_t)height;
    if (renderer == NULL || renderer->info == NULL ||
        width == 0U || height == 0U)
        return 0;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > renderer->info->width) x1 = renderer->info->width;
    if (y1 > renderer->info->height) y1 = renderer->info->height;
    if (renderer->clip_active != 0U) {
        if (x0 < renderer->clip_left) x0 = renderer->clip_left;
        if (y0 < renderer->clip_top) y0 = renderer->clip_top;
        if (x1 > renderer->clip_right) x1 = renderer->clip_right;
        if (y1 > renderer->clip_bottom) y1 = renderer->clip_bottom;
    }
    if (x0 >= x1 || y0 >= y1) return 0;
    *left = (int32_t)x0;
    *top = (int32_t)y0;
    *right = (int32_t)x1;
    *bottom = (int32_t)y1;
    return 1;
}

void starstruck_renderer2d_fill(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height, uint32_t rgb)
{
    int32_t left, top, right, bottom, row, column;
    uint32_t pixel;
    if (renderer == NULL || renderer->pixels == NULL ||
        !clip_rectangle(renderer, x, y, width, height,
            &left, &top, &right, &bottom))
        return;
    /*
     * clip_rectangle keeps the rectangle on screen and inside the clip, and
     * init checked that the mapping covers every on-screen pixel, so the
     * rows can be written directly with the colour encoded once.
     */
    pixel = encode_rgb(renderer->info, rgb);
    for (row = top; row < bottom; ++row) {
        volatile uint32_t *line = renderer->pixels +
            (uint64_t)(uint32_t)row * renderer->info->pixels_per_scanline;
        for (column = left; column < right; ++column)
            line[column] = pixel;
    }
}

void starstruck_renderer2d_blend(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    uint32_t rgb, uint8_t alpha)
{
    int32_t left, top, right, bottom, row, column;
    if (renderer == NULL || renderer->pixels == NULL ||
        !clip_rectangle(renderer, x, y, width, height,
            &left, &top, &right, &bottom))
        return;
    if (alpha == 255U) {
        starstruck_renderer2d_fill(renderer, x, y, width, height, rgb);
        return;
    }
    if (alpha == 0U) return;
    for (row = top; row < bottom; ++row) {
        for (column = left; column < right; ++column)
            blend_offset(renderer, (uint64_t)(uint32_t)row *
                renderer->info->pixels_per_scanline + (uint32_t)column,
                rgb, alpha);
    }
}

void starstruck_renderer2d_round_rect(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    uint32_t radius, uint32_t rgb, uint8_t alpha)
{
    int32_t left, top, right, bottom, row, column;
    if (renderer == NULL || renderer->pixels == NULL ||
        !clip_rectangle(renderer, x, y, width, height,
            &left, &top, &right, &bottom))
        return;
    if (radius > width / 2U) radius = width / 2U;
    if (radius > height / 2U) radius = height / 2U;
    for (row = top; row < bottom; ++row) {
        int64_t local_y = (int64_t)row - y;
        for (column = left; column < right; ++column) {
            int64_t local_x = (int64_t)column - x;
            int64_t dx = 0, dy = 0;
            if ((uint64_t)local_x < radius)
                dx = (int64_t)radius - local_x - 1;
            else if ((uint64_t)local_x >= (uint64_t)width - radius)
                dx = local_x - ((int64_t)width - radius);
            if ((uint64_t)local_y < radius)
                dy = (int64_t)radius - local_y - 1;
            else if ((uint64_t)local_y >= (uint64_t)height - radius)
                dy = local_y - ((int64_t)height - radius);
            /* (column, row) is inside the clipped rectangle, so on screen. */
            if ((uint64_t)(dx * dx + dy * dy) <= (uint64_t)radius * radius)
                blend_offset(renderer, (uint64_t)(uint32_t)row *
                    renderer->info->pixels_per_scanline + (uint32_t)column,
                    rgb, alpha);
        }
    }
}

static int pixel_offset(
    const struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint64_t *offset)
{
    uint64_t value;
    if (x < 0 || y < 0 || (uint32_t)x >= renderer->info->width ||
        (uint32_t)y >= renderer->info->height || !inside_clip(renderer, x, y))
        return 0;
    value = (uint64_t)(uint32_t)y * renderer->info->pixels_per_scanline +
        (uint32_t)x;
    if (value > (renderer->mapped_bytes / sizeof(uint32_t)) - 1U)
        return 0;
    *offset = value;
    return 1;
}

/*
 * One sliding-window box pass over `count` pixels that are `step` apart.
 * The ring keeps the original colours the window still needs after they have
 * been overwritten, so the pass is in place, allocation-free and costs the
 * same for every radius.
 */
static void blur_line(
    struct starstruck_renderer2d *renderer,
    uint64_t start, uint64_t step, uint32_t count, uint32_t radius)
{
    uint32_t ring[STARSTRUCK_RENDERER2D_MAX_BLUR_RADIUS * 2U + 1U];
    uint32_t window = radius * 2U + 1U;
    uint32_t red = 0U, green = 0U, blue = 0U;
    uint32_t i;
    int64_t k;
    for (k = -(int64_t)radius; k <= (int64_t)radius; ++k) {
        uint64_t index = k < 0 ? 0U :
            ((uint64_t)k >= count ? count - 1U : (uint64_t)k);
        uint32_t rgb = decode_rgb(renderer->info,
            renderer->pixels[start + index * step]);
        ring[(uint32_t)(k + (int64_t)radius) % window] = rgb;
        red += (rgb >> 16) & 255U;
        green += (rgb >> 8) & 255U;
        blue += rgb & 255U;
    }
    for (i = 0U; i < count; ++i) {
        uint32_t slot = i % window;
        uint32_t leaving, entering;
        uint64_t next;
        renderer->pixels[start + (uint64_t)i * step] = encode_rgb(
            renderer->info,
            ((red / window) << 16) | ((green / window) << 8) | (blue / window));
        if (i + 1U == count) break;
        next = (uint64_t)i + radius + 1U;
        if (next >= count) next = count - 1U;
        leaving = ring[slot];
        entering = decode_rgb(renderer->info,
            renderer->pixels[start + next * step]);
        ring[slot] = entering;
        red = red - ((leaving >> 16) & 255U) + ((entering >> 16) & 255U);
        green = green - ((leaving >> 8) & 255U) + ((entering >> 8) & 255U);
        blue = blue - (leaving & 255U) + (entering & 255U);
    }
}

void starstruck_renderer2d_frost(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height, uint32_t radius)
{
    int32_t left, top, right, bottom, row, column;
    uint64_t first, last;
    if (renderer == NULL || renderer->pixels == NULL || radius == 0U ||
        !clip_rectangle(renderer, x, y, width, height,
            &left, &top, &right, &bottom))
        return;
    if (radius > STARSTRUCK_RENDERER2D_MAX_BLUR_RADIUS)
        radius = STARSTRUCK_RENDERER2D_MAX_BLUR_RADIUS;
    /* Both corners must be inside the mapping; every pixel between them is. */
    if (!pixel_offset(renderer, left, top, &first) ||
        !pixel_offset(renderer, right - 1, bottom - 1, &last))
        return;
    (void)last;
    for (row = top; row < bottom; ++row) {
        uint64_t start;
        (void)pixel_offset(renderer, left, row, &start);
        blur_line(renderer, start, 1U, (uint32_t)(right - left), radius);
    }
    for (column = left; column < right; ++column) {
        uint64_t start;
        (void)pixel_offset(renderer, column, top, &start);
        blur_line(renderer, start, renderer->info->pixels_per_scanline,
            (uint32_t)(bottom - top), radius);
    }
}

void starstruck_renderer2d_reflect(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t source_bottom, uint32_t width,
    int32_t dest_top, uint32_t rows, uint8_t start_alpha)
{
    uint32_t r;
    if (renderer == NULL || renderer->pixels == NULL || renderer->info == NULL ||
        width == 0U || rows == 0U || start_alpha == 0U ||
        dest_top < source_bottom)
        return;
    for (r = 0U; r < rows; ++r) {
        int64_t source_row = (int64_t)source_bottom - 1 - (int64_t)r;
        int64_t dest_row = (int64_t)dest_top + (int64_t)r;
        /* Squared fade: bright at the floor line, gone well before the end,
         * like a reflection on real glass. */
        uint64_t left = (uint64_t)(rows - r);
        uint8_t alpha = (uint8_t)(((uint64_t)start_alpha * left * left) /
            ((uint64_t)rows * rows));
        uint32_t c;
        if (source_row < 0 || dest_row > INT32_MAX) break;
        if (alpha == 0U) continue;
        for (c = 0U; c < width; ++c) {
            int64_t column = (int64_t)x + c;
            uint64_t from, to;
            uint32_t source, under;
            if (column < 0 || column > INT32_MAX) continue;
            if (!pixel_offset(renderer, (int32_t)column, (int32_t)source_row, &from) ||
                !pixel_offset(renderer, (int32_t)column, (int32_t)dest_row, &to))
                continue;
            source = decode_rgb(renderer->info, renderer->pixels[from]);
            under = decode_rgb(renderer->info, renderer->pixels[to]);
            renderer->pixels[to] = encode_rgb(renderer->info,
                ((uint32_t)blend_channel((uint8_t)(source >> 16), (uint8_t)(under >> 16), alpha) << 16) |
                ((uint32_t)blend_channel((uint8_t)(source >> 8), (uint8_t)(under >> 8), alpha) << 8) |
                blend_channel((uint8_t)source, (uint8_t)under, alpha));
        }
    }
}

void starstruck_renderer2d_gradient(
    struct starstruck_renderer2d *renderer, uint32_t top_rgb, uint32_t bottom_rgb)
{
    uint32_t y, height;
    if (renderer == NULL || renderer->info == NULL) return;
    height = renderer->info->height;
    for (y = 0U; y < height; ++y) {
        uint32_t denominator = height > 1U ? height - 1U : 1U;
        uint32_t red = (((top_rgb >> 16) & 255U) * (height - 1U - y) +
            ((bottom_rgb >> 16) & 255U) * y) / denominator;
        uint32_t green = (((top_rgb >> 8) & 255U) * (height - 1U - y) +
            ((bottom_rgb >> 8) & 255U) * y) / denominator;
        uint32_t blue = ((top_rgb & 255U) * (height - 1U - y) +
            (bottom_rgb & 255U) * y) / denominator;
        starstruck_renderer2d_fill(renderer, 0, (int32_t)y,
            renderer->info->width, 1U, (red << 16) | (green << 8) | blue);
    }
}

/*
 * Text (docs/architecture/desktop-fonts.md): Arimo, a free font with the
 * same letter widths as Arial, pre-drawn at build time into 4-bit coverage
 * tables, blended into the frame one pixel at a time. Scale 1 is the normal
 * 12 px UI size, scale 2 the 20 px heading size. `y` is the top of the
 * capital letters, as it was for the old 5x7 block font, so layouts keep
 * their vertical rhythm; descenders (g, p, y) hang a few pixels below.
 */
struct text_style {
    const struct starstruck_font_face *face;
    int32_t baseline; /* from y to the baseline */
    int32_t line_height;
    uint32_t zoom; /* whole-pixel enlargement for scale 3 and up */
    uint32_t mono_advance; /* nonzero: every character takes this width */
};

static struct text_style text_style(uint32_t scale, int mono)
{
    struct text_style style;
    style.zoom = 1U;
    style.mono_advance = 0U;
    if (mono) {
        style.face = &starstruck_font_mono;
        style.baseline = 8;
        style.line_height = 15;
        style.mono_advance = STARSTRUCK_RENDERER2D_MONO_ADVANCE;
    } else if (scale <= 1U) {
        style.face = &starstruck_font_ui;
        style.baseline = 8;
        style.line_height = 15;
    } else {
        style.face = &starstruck_font_heading;
        style.zoom = scale / 2U;
        style.baseline = 14 * (int32_t)style.zoom;
        style.line_height = 24 * (int32_t)style.zoom;
    }
    return style;
}

/*
 * Reads the next character: plain ASCII, or a UTF-8 sequence for U+0080 to
 * U+07FF. A byte that is not valid UTF-8 counts as one unknown character,
 * so broken text still moves forward one byte at a time.
 */
static uint32_t next_codepoint(const char **text)
{
    const unsigned char *at = (const unsigned char *)*text;
    uint32_t value = at[0];
    if (value < 0x80U) {
        *text += 1;
        return value;
    }
    if (value >= 0xC2U && value <= 0xDFU && (at[1] & 0xC0U) == 0x80U) {
        *text += 2;
        return ((value & 0x1FU) << 6) | (at[1] & 0x3FU);
    }
    *text += 1;
    return 0xFFFDU;
}

static const struct starstruck_font_glyph *glyph_for(
    const struct starstruck_font_face *face, uint32_t codepoint)
{
    return &face->glyphs[starstruck_font_index(codepoint)];
}

static uint32_t glyph_advance(const struct text_style *style,
    const struct starstruck_font_glyph *glyph)
{
    return (style->mono_advance != 0U ? style->mono_advance : glyph->advance) *
        style->zoom;
}

static void draw_glyph(struct starstruck_renderer2d *renderer,
    const struct text_style *style, const struct starstruck_font_glyph *glyph,
    int32_t pen_x, int32_t baseline, uint32_t rgb)
{
    const uint8_t *bits = style->face->bits + glyph->offset;
    uint32_t stride = ((uint32_t)glyph->width + 1U) / 2U;
    uint32_t row, column, zoom = style->zoom;
    int32_t left = pen_x + (int32_t)glyph->left * (int32_t)zoom;
    int32_t top = baseline - (int32_t)glyph->top * (int32_t)zoom;
    /* Cousine is drawn slightly narrower than its cell: centre it. */
    if (style->mono_advance != 0U && glyph->advance < style->mono_advance)
        left += (int32_t)(style->mono_advance - glyph->advance) / 2;
    for (row = 0U; row < glyph->height; ++row) {
        const uint8_t *line = bits + row * stride;
        for (column = 0U; column < glyph->width; ++column) {
            uint32_t coverage = (column & 1U) == 0U ?
                (uint32_t)(line[column / 2U] >> 4) :
                (uint32_t)(line[column / 2U] & 15U);
            int32_t px, py;
            uint32_t dx, dy;
            if (coverage == 0U) continue;
            px = left + (int32_t)(column * zoom);
            py = top + (int32_t)(row * zoom);
            for (dy = 0U; dy < zoom; ++dy)
                for (dx = 0U; dx < zoom; ++dx)
                    blend_at(renderer, px + (int32_t)dx, py + (int32_t)dy,
                        rgb, (uint8_t)(coverage * 17U));
        }
    }
}

/* Width in pixels of the widest line of `text` in `style`. */
static uint32_t measure(const struct text_style *style, const char *text)
{
    uint32_t width = 0U, widest = 0U;
    while (*text != '\0') {
        uint32_t codepoint;
        if (*text == '\n') {
            if (width > widest) widest = width;
            width = 0U;
            ++text;
            continue;
        }
        codepoint = next_codepoint(&text);
        width += glyph_advance(style, glyph_for(style->face, codepoint));
    }
    return width > widest ? width : widest;
}

/* Width of the line starting at `text` (up to a newline or the end). */
static uint32_t line_width(const struct text_style *style, const char *text)
{
    uint32_t width = 0U;
    while (*text != '\0' && *text != '\n')
        width += glyph_advance(style,
            glyph_for(style->face, next_codepoint(&text)));
    return width;
}

/*
 * Draws `text`; with max_width nonzero, a line wider than max_width is cut
 * short and ends in "..." so it never runs past its box.
 */
static void draw_text(struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, const char *text, uint32_t rgb,
    const struct text_style *style, uint32_t max_width)
{
    const struct starstruck_font_glyph *dot = glyph_for(style->face, '.');
    uint32_t dots_width = glyph_advance(style, dot) * 3U;
    if (renderer == NULL || renderer->info == NULL || text == NULL) return;
    while (*text != '\0') {
        uint32_t used = 0U;
        int cut = max_width != 0U && line_width(style, text) > max_width;
        uint32_t room = !cut ? UINT32_MAX :
            (dots_width < max_width ? max_width - dots_width : 0U);
        while (*text != '\0' && *text != '\n') {
            const char *after = text;
            const struct starstruck_font_glyph *glyph =
                glyph_for(style->face, next_codepoint(&after));
            uint32_t advance = glyph_advance(style, glyph);
            if (used + advance > room) break;
            draw_glyph(renderer, style, glyph, x + (int32_t)used,
                y + style->baseline, rgb);
            used += advance;
            text = after;
        }
        if (cut) {
            int i;
            if (dots_width <= max_width)
                for (i = 0; i < 3; ++i) {
                    draw_glyph(renderer, style, dot, x + (int32_t)used,
                        y + style->baseline, rgb);
                    used += glyph_advance(style, dot);
                }
            while (*text != '\0' && *text != '\n') ++text;
        }
        if (*text == '\n') {
            y += style->line_height;
            ++text;
        }
    }
}

void starstruck_renderer2d_text(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, const char *text, uint32_t rgb, uint32_t scale)
{
    struct text_style style;
    if (scale == 0U || scale > 8U) return;
    style = text_style(scale, 0);
    draw_text(renderer, x, y, text, rgb, &style, 0U);
}

void starstruck_renderer2d_text_fit(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, const char *text, uint32_t rgb, uint32_t scale,
    uint32_t max_width)
{
    struct text_style style;
    if (scale == 0U || scale > 8U || max_width == 0U) return;
    style = text_style(scale, 0);
    draw_text(renderer, x, y, text, rgb, &style, max_width);
}

void starstruck_renderer2d_text_mono(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, const char *text, uint32_t rgb)
{
    struct text_style style = text_style(1U, 1);
    draw_text(renderer, x, y, text, rgb, &style, 0U);
}

uint32_t starstruck_renderer2d_text_width(const char *text, uint32_t scale)
{
    struct text_style style;
    if (text == NULL || scale == 0U || scale > 8U) return 0U;
    style = text_style(scale, 0);
    return measure(&style, text);
}

static void circle(
    struct starstruck_renderer2d *renderer,
    int32_t cx, int32_t cy, uint32_t radius, uint32_t rgb, uint8_t alpha)
{
    int32_t dy;
    /* One blended span per row: the same pixels as testing each one. */
    for (dy = -(int32_t)radius; dy <= (int32_t)radius; ++dy) {
        int32_t half = 0;
        int64_t room = (int64_t)radius * radius - (int64_t)dy * dy;
        while ((int64_t)(half + 1) * (half + 1) <= room) ++half;
        starstruck_renderer2d_blend(renderer, cx - half, cy + dy,
            (uint32_t)(half * 2 + 1), 1U, rgb, alpha);
    }
}

/*
 * One glassy caption button: a light top half and a deeper bottom half,
 * like the Aero buttons in the mockup, with a thin dark outline.
 */
static void draw_caption_button(struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    uint32_t top, uint32_t bottom)
{
    uint32_t half = height / 2U;
    starstruck_renderer2d_round_rect(renderer, x, y, width, height, 4U,
        0x0A1E3CU, 130U);
    starstruck_renderer2d_round_rect(renderer, x + 1, y + 1,
        width - 2U, height - 2U, 3U, bottom, 235U);
    starstruck_renderer2d_round_rect(renderer, x + 1, y + 1,
        width - 2U, half - 1U, 3U, top, 235U);
    starstruck_renderer2d_blend(renderer, x + 2, y + 1, width - 4U, 1U,
        0xFFFFFFU, 220U);
}

/* Frame, title bar and caption buttons shared by every glass window. */
static void draw_window_chrome(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    const char *title)
{
    const uint32_t bar = STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT;
    const uint32_t frame = STARSTRUCK_DESKTOP_WINDOW_FRAME;
    const uint32_t cap_w = STARSTRUCK_DESKTOP_CAPTION_WIDTH;
    const uint32_t close_w = STARSTRUCK_DESKTOP_CAPTION_CLOSE_WIDTH;
    const uint32_t cap_h = STARSTRUCK_DESKTOP_CAPTION_HEIGHT;
    const int32_t gap = (int32_t)STARSTRUCK_DESKTOP_CAPTION_GAP;
    int32_t close_x, max_x, min_x, cap_y, gx, gy, i;
    uint32_t hover;
    /*
     * Glass frame: soft shadow, blur only the slim title bar (the body
     * covers the rest, so blurring it would be wasted work), a pale blue
     * tint, then a sheen that fades down the title bar and a bright top edge.
     */
    starstruck_renderer2d_round_rect(renderer, x + 4, y + 6,
        width, height, 12U, 0x163B55U, 80U);
    /*
     * See-through glass: a stronger blur of what is behind the title bar,
     * then a light tint (about 40%) so the blurred wallpaper and windows
     * show through, as on Windows 7. The tint deepens a little toward the
     * bottom of the bar for depth.
     */
    starstruck_renderer2d_frost(renderer, x, y, width, bar, 6U);
    starstruck_renderer2d_round_rect(renderer, x, y,
        width, height, 10U, 0x8CC6EEU, 104U);
    for (i = 0; i < (int32_t)bar - 2; ++i)
        starstruck_renderer2d_blend(renderer, x + 1, y + 1 + i,
            width - 2U, 1U, 0x2E6E9EU, (uint8_t)(i * 3 / 2));
    for (i = 0; i < 12; ++i)
        starstruck_renderer2d_blend(renderer, x + 6, y + 2 + i,
            width - 12U, 1U, 0xFFFFFFU, (uint8_t)(84 - i * 7));
    starstruck_renderer2d_round_rect(renderer, x + 2, y + 1,
        width - 4U, 1U, 1U, 0xFFFFFFU, 230U);
    /* A thin dark rim keeps the edge crisp on a bright background. */
    starstruck_renderer2d_blend(renderer, x + 1, y + (int32_t)bar - 1,
        width - 2U, 1U, 0x1C4A6EU, 90U);

    /*
     * Title: crisp dark navy, once, on a soft pale plate (Windows 7's
     * glow behind caption text) instead of a second offset copy, which
     * made the letters look fuzzy.
     */
    {
        const char *name = title != NULL ? title : "StarstruckOS";
        uint32_t text_w = starstruck_renderer2d_text_width(name, 1U);
        starstruck_renderer2d_round_rect(renderer, x + 2, y + 5,
            text_w + 18U, 20U, 10U, 0xFFFFFFU, 34U);
        starstruck_renderer2d_round_rect(renderer, x + 5, y + 7,
            text_w + 12U, 16U, 8U, 0xFFFFFFU, 46U);
        starstruck_renderer2d_text(renderer, x + 11, y + 11, name,
            0x0E2A44U, 1U);
    }

    /* Caption buttons, in the same spots desktop_layout.c hit-tests. */
    close_x = x + (int32_t)width - (int32_t)frame - (int32_t)close_w;
    max_x = close_x - gap - (int32_t)cap_w;
    min_x = max_x - gap - (int32_t)cap_w;
    cap_y = y + STARSTRUCK_DESKTOP_CAPTION_TOP;
    /*
     * Hover, as on Windows 7: the button under the pointer gets brighter
     * glass and a soft glow around it (pale blue, or warm red for close).
     */
    hover = renderer->hover_control;
    if (hover == STARSTRUCK_RENDERER2D_HOVER_MINIMIZE ||
        hover == STARSTRUCK_RENDERER2D_HOVER_MAXIMIZE) {
        int32_t hx = hover == STARSTRUCK_RENDERER2D_HOVER_MINIMIZE ?
            min_x : max_x;
        starstruck_renderer2d_round_rect(renderer, hx - 2, cap_y - 2,
            cap_w + 4U, cap_h + 4U, 6U, 0x7FD8FFU, 90U);
    }
    draw_caption_button(renderer, min_x, cap_y, cap_w, cap_h,
        hover == STARSTRUCK_RENDERER2D_HOVER_MINIMIZE ? 0xFFFFFFU : 0xF2F8FFU,
        hover == STARSTRUCK_RENDERER2D_HOVER_MINIMIZE ? 0xD2EEFFU : 0xB6D3F0U);
    draw_caption_button(renderer, max_x, cap_y, cap_w, cap_h,
        hover == STARSTRUCK_RENDERER2D_HOVER_MAXIMIZE ? 0xFFFFFFU : 0xF2F8FFU,
        hover == STARSTRUCK_RENDERER2D_HOVER_MAXIMIZE ? 0xD2EEFFU : 0xB6D3F0U);
    /* Close is wider and red, with a faint warm glow, as on Windows 7. */
    starstruck_renderer2d_round_rect(renderer, close_x - 2, cap_y - 2,
        close_w + 4U, cap_h + 4U, 6U, 0xFF5A3CU,
        hover == STARSTRUCK_RENDERER2D_HOVER_CLOSE ? 110U : 30U);
    draw_caption_button(renderer, close_x, cap_y, close_w, cap_h,
        hover == STARSTRUCK_RENDERER2D_HOVER_CLOSE ? 0xFFD2C6U : 0xFFB5A4U,
        hover == STARSTRUCK_RENDERER2D_HOVER_CLOSE ? 0xF8563CU : 0xE0412FU);
    /* Minimize: a short bar near the bottom. */
    starstruck_renderer2d_fill(renderer, min_x + 9, cap_y + 11,
        8U, 2U, 0x163352U);
    /* Maximize: a hollow square with a thicker top edge. */
    starstruck_renderer2d_fill(renderer, max_x + 9, cap_y + 5, 9U, 2U, 0x163352U);
    starstruck_renderer2d_fill(renderer, max_x + 9, cap_y + 12, 9U, 1U, 0x163352U);
    starstruck_renderer2d_fill(renderer, max_x + 9, cap_y + 5, 1U, 8U, 0x163352U);
    starstruck_renderer2d_fill(renderer, max_x + 17, cap_y + 5, 1U, 8U, 0x163352U);
    /* Close: a white X, two pixels thick. */
    gx = close_x + (int32_t)close_w / 2 - 4;
    gy = cap_y + 5;
    for (i = 0; i < 8; ++i) {
        starstruck_renderer2d_fill(renderer, gx + i, gy + i, 2U, 1U, 0xFFFFFFU);
        starstruck_renderer2d_fill(renderer, gx + 7 - i, gy + i, 2U, 1U, 0xFFFFFFU);
    }
}

static uint32_t app_colour(uint32_t app);

/*
 * The welcome window with Fyxa, the mascot (docs/brand/FYXA.md): she waves
 * from the right and the words sit on the left. Her sprite is const data
 * drawn straight into the frame, so this costs no RAM.
 */
static void welcome_fyxa(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height)
{
    const struct starstruck_sprite *fyxa = &starstruck_mascot_welcome;
    /* She waves from the right side, cropped at the waist (Script's pick),
     * peeking up from the window's bottom edge: the cut sits on that edge,
     * so she has no floor and no reflection to float above. */
    int32_t fx = x + (int32_t)width - (int32_t)fyxa->width - 26;
    int32_t fy = y + (int32_t)height - (int32_t)fyxa->height;

    struct starstruck_desktop_rect window = {x, y, width, height}, link;
    uint32_t i;

    starstruck_renderer2d_text(renderer, x + 20, y + 76,
        "Hi, I'm Fyxa, the StarstruckOS mascot.", 0x477B96U, 1U);
    /* Four buttons that start an app (desktop_apps.h has the places). */
    for (i = 0U; i < STARSTRUCK_DESKTOP_WELCOME_LINKS; ++i) {
        static const char *const names[STARSTRUCK_DESKTOP_WELCOME_LINKS] = {
            "Files", "Browser", "Terminal", "Store"
        };
        if (!starstruck_desktop_welcome_link(&window, i, &link))
            break;
        starstruck_renderer2d_round_rect(renderer, link.x, link.y,
            link.width, link.height, 8U, 0xC4E8F6U, 140U);
        starstruck_renderer2d_round_rect(renderer, link.x, link.y,
            link.width, 1U, 1U, 0xFFFFFFU, 200U);
        /* The app's colour as a small glossy dot (the full icons are
         * drawn for 32 px and get muddy smaller). */
        circle(renderer, link.x + 15, link.y + 16, 7U, app_colour(i + 1U), 255U);
        circle(renderer, link.x + 15, link.y + 14, 4U, 0xFFFFFFU, 60U);
        starstruck_renderer2d_text(renderer, link.x + 28, link.y + 10,
            names[i], 0x1F5576U, 1U);
    }
    starstruck_renderer2d_text(renderer, x + 20, y + 152,
        "Everything stays on this PC. Nothing", 0x376E8BU, 1U);
    starstruck_renderer2d_text(renderer, x + 20, y + 164,
        "is sent anywhere unless you say so.", 0x376E8BU, 1U);
    starstruck_renderer2d_text(renderer, x + 20, y + 190,
        "Open the start orb to begin.", 0x2F7FC8U, 1U);

    (void)starstruck_sprite_draw(renderer, fyxa, fx, fy);
}

void starstruck_renderer2d_aero_window(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    const char *title)
{
    if (renderer == NULL || renderer->info == NULL ||
        width < 180U || height < 120U)
        return;
    draw_window_chrome(renderer, x, y, width, height, title);
    starstruck_renderer2d_round_rect(renderer,
        x + STARSTRUCK_DESKTOP_WINDOW_BODY_X,
        y + STARSTRUCK_DESKTOP_WINDOW_BODY_Y,
        width - STARSTRUCK_DESKTOP_WINDOW_FRAME * 2U,
        height - STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT -
            STARSTRUCK_DESKTOP_WINDOW_FRAME, 6U, 0xF8FDFFU, 235U);
    starstruck_renderer2d_text(renderer, x + 20, y + 48,
        "Welcome to StarstruckOS", 0x28658BU, 2U);
    if (width < 420U || height < 200U) {
        /* Too small for Fyxa: the plain welcome, as before. */
        starstruck_renderer2d_text(renderer, x + 20, y + 76,
            "A fast, private desktop that's all yours.", 0x477B96U, 1U);
        starstruck_renderer2d_round_rect(renderer, x + 20, y + 100,
            width - 40U, 36U, 8U, 0xC4E8F6U, 105U);
        starstruck_renderer2d_text(renderer, x + 32, y + 114,
            "File Explorer  Browser  Terminal  Store", 0x376E8BU, 1U);
        return;
    }
    welcome_fyxa(renderer, x, y, width, height);
}

static uint32_t triangle_wave(uint32_t x, uint32_t period, uint32_t amplitude)
{
    uint32_t phase, half;
    if (period < 2U) return 0U;
    half = period / 2U;
    phase = x % period;
    return (phase < half ? phase : period - phase) * amplitude / half;
}

static uint32_t hash_byte(uint32_t value)
{
    value ^= value >> 15;
    value *= 0x2C1B3C6DU;
    value ^= value >> 12;
    value *= 0x297A2D39U;
    value ^= value >> 15;
    return value & 255U;
}

static uint32_t lerp_rgb(uint32_t from, uint32_t to, uint32_t step, uint32_t steps)
{
    uint32_t red, green, blue;
    if (steps == 0U) return from;
    if (step > steps) step = steps;
    red = (((from >> 16) & 255U) * (steps - step) + ((to >> 16) & 255U) * step) / steps;
    green = (((from >> 8) & 255U) * (steps - step) + ((to >> 8) & 255U) * step) / steps;
    blue = ((from & 255U) * (steps - step) + (to & 255U) * step) / steps;
    return (red << 16) | (green << 8) | blue;
}

/* Height of a mountain ridge above the horizon at column x. */
static uint32_t ridge_height(uint32_t x, uint32_t width, uint32_t height, uint32_t layer)
{
    uint32_t h;
    if (layer == 0U) {
        h = height / 14U + triangle_wave(x + width / 9U, width / 3U + 1U, height / 7U) +
            triangle_wave(x + width / 5U, width / 7U + 1U, height / 16U) +
            triangle_wave(x, width / 23U + 1U, height / 60U + 1U);
    } else {
        h = height / 40U + triangle_wave(x + width / 3U, width / 4U + 1U, height / 14U) +
            triangle_wave(x, width / 11U + 1U, height / 34U + 1U);
    }
    return h;
}

/*
 * Night wallpaper from the desktop mockup: a deep blue sky, an aurora
 * curtain, stars, a moon, two mountain ridges and a still lake that mirrors
 * them. Integer maths only, and the same picture on every call, so a redraw
 * gives back exactly the same pixels.
 */
static void draw_night_wallpaper(
    struct starstruck_renderer2d *renderer, uint32_t width, uint32_t height)
{
    uint32_t horizon = height * 2U / 3U;
    uint32_t moon_x = width * 4U / 5U, moon_y = height / 6U;
    uint32_t x, y, i, seed = 0x5EED2026U, stars;

    for (y = 0U; y < horizon; ++y) {
        uint32_t rgb;
        if (row_clipped(renderer, y)) continue;
        rgb = y < horizon / 2U
            ? lerp_rgb(0x040920U, 0x0C1F4AU, y, horizon / 2U)
            : lerp_rgb(0x0C1F4AU, 0x1F5A7EU, y - horizon / 2U, horizon - horizon / 2U);
        starstruck_renderer2d_fill(renderer, 0, (int32_t)y, width, 1U, rgb);
    }
    for (y = horizon; y < height; ++y)
        if (!row_clipped(renderer, y))
            starstruck_renderer2d_fill(renderer, 0, (int32_t)y, width, 1U,
            lerp_rgb(0x0C2643U, 0x02060EU, y - horizon, height - horizon));

    /* Aurora: rays of light rising from a wavy base, green turning violet. */
    for (x = 0U; x < width; ++x) {
        uint32_t base = height * 2U / 5U + triangle_wave(x, width / 2U + 1U, height / 12U) +
            triangle_wave(x * 3U, width + 1U, height / 30U + 1U);
        uint32_t group = x / 14U, part = x % 14U;
        uint32_t ray_noise = (hash_byte(group) * (14U - part) + hash_byte(group + 1U) * part) / 14U;
        uint32_t ray = height / 10U + ray_noise * (height / 14U) / 255U +
            triangle_wave(x, 9U, height / 80U + 1U);
        uint32_t peak = 40U + triangle_wave(x, width / 3U + 1U, 70U) + (hash_byte(x / 3U) & 15U);
        uint32_t r;
        if (column_clipped(renderer, x)) continue;
        if (base >= horizon) base = horizon - 1U;
        for (r = 0U; r < ray && r <= base; ++r) {
            uint32_t alpha = peak * (ray - r) / ray;
            uint32_t rgb = r * 3U < ray * 2U ? 0x46F0A8U : 0x8A5CE6U;
            blend_at(renderer, (int32_t)x, (int32_t)(base - r),
                rgb, (uint8_t)alpha);
        }
        for (r = 1U; r < 10U && base + r < horizon; ++r)
            blend_at(renderer, (int32_t)x, (int32_t)(base + r),
                0x46F0A8U, (uint8_t)(peak * (10U - r) / 20U));
    }

    /* Stars, from a fixed seed so every redraw matches. */
    stars = width * horizon / 1600U;
    for (i = 0U; i < stars; ++i) {
        uint32_t sx, sy, bright;
        seed = seed * 1664525U + 1013904223U; sx = (seed >> 8) % width;
        seed = seed * 1664525U + 1013904223U; sy = (seed >> 8) % (horizon - horizon / 8U);
        seed = seed * 1664525U + 1013904223U; bright = 90U + ((seed >> 8) & 127U);
        blend_at(renderer, (int32_t)sx, (int32_t)sy,
            0xEAF2FFU, (uint8_t)bright);
        if ((seed >> 20) % 14U == 0U) {
            starstruck_renderer2d_blend(renderer, (int32_t)sx - 1, (int32_t)sy, 3U, 1U, 0xEAF2FFU, 90U);
            starstruck_renderer2d_blend(renderer, (int32_t)sx, (int32_t)sy - 1, 1U, 3U, 0xEAF2FFU, 90U);
        }
    }

    /* Moon with a soft halo. */
    for (i = 3U; i > 0U; --i)
        circle(renderer, (int32_t)moon_x, (int32_t)moon_y,
            height / 26U + 4U + i * (height / 40U + 2U), 0x8FB4DCU, 12U);
    circle(renderer, (int32_t)moon_x, (int32_t)moon_y, height / 26U + 4U, 0xEEF2F8U, 255U);

    /* Two mountain ridges, the far one with snow, each mirrored in the lake. */
    for (i = 0U; i < 2U; ++i) {
        uint32_t shade = i == 0U ? 0x223D63U : 0x0B162AU;
        uint32_t lit = i == 0U ? 0x3E6592U : 0x1A2C48U;
        for (x = 0U; x < width; ++x) {
            uint32_t h, r, ahead, behind, rock;
            if (column_clipped(renderer, x)) continue;
            h = ridge_height(x, width, height, i);
            ahead = ridge_height(x + 12U, width, height, i);
            behind = ridge_height(x >= 12U ? x - 12U : 0U, width, height, i);
            /* Slopes that face the moon (to the right) catch its light. */
            rock = ahead < behind ? lit : shade;
            if (h > horizon - 10U) h = horizon - 10U;
            starstruck_renderer2d_fill(renderer, (int32_t)x, (int32_t)(horizon - h),
                1U, h, rock);
            starstruck_renderer2d_blend(renderer, (int32_t)x, (int32_t)(horizon - h / 3U),
                1U, h / 3U, 0x0A1830U, 70U);
            if (i == 0U && h > height / 7U)
                starstruck_renderer2d_blend(renderer, (int32_t)x, (int32_t)(horizon - h),
                    1U, 4U, 0xC8DCF0U, 150U);
            for (r = 0U; r < h * 3U / 4U && horizon + r < height; ++r)
                blend_at(renderer, (int32_t)x, (int32_t)(horizon + r),
                    rock, (uint8_t)(r % 4U == 3U ? 60U : 120U));
        }
    }

    /* Mist on the shoreline and the moon's streak on the water. */
    starstruck_renderer2d_blend(renderer, 0, (int32_t)horizon - 1, width, 3U, 0x5AA0C0U, 70U);
    for (y = horizon + 4U; y + 1U < height; y += 3U) {
        uint32_t noise = hash_byte(y);
        uint32_t streak = 6U + (noise & 31U) + (y - horizon) / 12U;
        uint32_t alpha = 20U + 70U * (height - y) / (height - horizon);
        starstruck_renderer2d_blend(renderer,
            (int32_t)(moon_x - streak / 2U) + (int32_t)(noise >> 5) - 4, (int32_t)y,
            streak, 1U, 0xD8E4F0U, (uint8_t)alpha);
    }
}

/*
 * The start orb: a glossy blue glass ball with a white star, like the Aero
 * orb. Colour runs from a deep rim to a bright core lit from below, then a
 * soft white gloss covers the top half. Integer maths only.
 */
static void draw_start_orb(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t size)
{
    int32_t radius = (int32_t)(size / 2U);
    int32_t cx = x + radius, cy = y + radius;
    int64_t r2 = (int64_t)radius * radius;
    int32_t dx, dy, d;
    /* Under the pointer the ball glows: a halo, a brighter core and more
     * light from below. Its reflection picks this up by itself. */
    uint8_t hover = renderer->hover_control ==
        STARSTRUCK_RENDERER2D_HOVER_START_ORB;
    uint32_t core = hover ? 0x5DBBFFU : 0x3C9BE8U;
    int64_t lift = hover ? 255 : 200;

    if (hover)
        circle(renderer, cx, cy, (uint32_t)radius + 3U, 0x7FD8FFU, 80U);
    circle(renderer, cx + 1, cy + 3, (uint32_t)radius, 0x061A33U, 90U);
    for (dy = -radius; dy <= radius; ++dy) {
        for (dx = -radius; dx <= radius; ++dx) {
            int64_t dist = (int64_t)dx * dx + (int64_t)dy * dy;
            int64_t glow_dy = (int64_t)dy - radius / 2;
            int64_t glow = (int64_t)dx * dx + glow_dy * glow_dy;
            uint32_t rgb;
            if (dist > r2) continue;
            /* Rim to core: 0..255 as the distance shrinks. */
            rgb = lerp_rgb(0x0B3F86U, core,
                (uint32_t)(255 - (dist * 255) / r2), 255U);
            /* Light coming up through the bottom of the ball. */
            if (glow < r2 / 2)
                rgb = lerp_rgb(rgb, 0x8EE6FFU,
                    (uint32_t)(((r2 / 2 - glow) * lift) / (r2 / 2)), 255U);
            starstruck_renderer2d_pixel(renderer, cx + dx, cy + dy, rgb);
        }
    }
    /* Dark rim so the ball stands out against the light glass. */
    for (dy = -radius; dy <= radius; ++dy) {
        for (dx = -radius; dx <= radius; ++dx) {
            int64_t dist = (int64_t)dx * dx + (int64_t)dy * dy;
            int64_t inner = (int64_t)(radius - 2) * (radius - 2);
            if (dist <= r2 && dist > inner)
                starstruck_renderer2d_blend(renderer, cx + dx, cy + dy,
                    1U, 1U, 0x08305EU, 150U);
        }
    }
    /* Gloss: an ellipse over the top half that fades as it goes down. */
    for (dy = 0; dy < radius - 2; ++dy) {
        int32_t row = cy - radius + 3 + dy;
        int64_t ry = (int64_t)(radius - 3) - dy;
        int64_t limit = r2 - (ry * ry * 5) / 4;
        int32_t half = 0;
        while ((int64_t)(half + 1) * (half + 1) <= limit && half < radius - 4)
            ++half;
        if (half > 2)
            starstruck_renderer2d_blend(renderer, cx - half + 2, row,
                (uint32_t)(half * 2 - 4), 1U, 0xFFFFFFU,
                (uint8_t)(150 - (dy * 130) / (radius - 2)));
    }
    /* A four-point star, the StarstruckOS mark. */
    for (d = 0; d <= radius / 2; ++d) {
        int32_t thick = (radius / 2 - d) / 4;
        uint8_t alpha = (uint8_t)(255 - (d * 120) / (radius / 2 + 1));
        int32_t t;
        for (t = -thick; t <= thick; ++t) {
            starstruck_renderer2d_blend(renderer, cx + d, cy + 2 + t, 1U, 1U, 0xFFFFFFU, alpha);
            starstruck_renderer2d_blend(renderer, cx - d, cy + 2 + t, 1U, 1U, 0xFFFFFFU, alpha);
            if (d != 0) {
                starstruck_renderer2d_blend(renderer, cx + t, cy + 2 + d, 1U, 1U, 0xFFFFFFU, alpha);
                starstruck_renderer2d_blend(renderer, cx + t, cy + 2 - d, 1U, 1U, 0xFFFFFFU, alpha);
            }
        }
    }
    circle(renderer, cx, cy + 2, 2U, 0xFFFFFFU, 255U);
}

/*
 * Taskbar marks for an open app (docs/architecture/desktop-glass.md 2.1):
 * a faint glass plate behind the icon, brighter with a glow from below in
 * the icon's colour when its window is the one on screen. Drawn before the
 * icon and its reflection, so both sit on top of it.
 */
static void draw_running_plate(
    struct starstruck_renderer2d *renderer, uint32_t ix, uint32_t shelf_y,
    uint32_t icon_size, uint32_t color, int focused)
{
    uint32_t plate_x = ix - 4U, plate_y = shelf_y + 2U;
    uint32_t plate_w = icon_size + 8U;
    uint32_t plate_h = STARSTRUCK_DESKTOP_SHELF_HEIGHT - 6U;
    uint32_t glow = lerp_rgb(color, 0xFFFFFFU, 1U, 3U);
    uint32_t r;

    starstruck_renderer2d_round_rect(renderer, (int32_t)plate_x,
        (int32_t)plate_y, plate_w, plate_h, 8U, 0xFFFFFFU,
        focused ? 70U : 40U);
    starstruck_renderer2d_blend(renderer, (int32_t)plate_x + 5,
        (int32_t)plate_y, plate_w - 10U, 1U, 0xFFFFFFU,
        focused ? 170U : 100U);
    if (!focused)
        return;
    for (r = 0U; r < 20U; ++r) {
        uint32_t inset = r < 3U ? 3U - r : 1U;
        starstruck_renderer2d_blend(renderer, (int32_t)(plate_x + inset),
            (int32_t)(plate_y + plate_h - 1U - r), plate_w - inset * 2U, 1U,
            glow, (uint8_t)(150U * (20U - r) / 20U));
    }
}

/*
 * Hover: a soft glass highlight behind the icon under the pointer, like the
 * Windows 7 taskbar. On an app that is not open it is a faint plate with a
 * bright top edge and a pale glow rising from the floor; on an open app it
 * brightens the plate that is already there.
 */
static void draw_hover_plate(
    struct starstruck_renderer2d *renderer, uint32_t ix, uint32_t shelf_y,
    uint32_t icon_size, int running)
{
    uint32_t plate_x = ix - 4U, plate_y = shelf_y + 2U;
    uint32_t plate_w = icon_size + 8U;
    uint32_t plate_h = STARSTRUCK_DESKTOP_SHELF_HEIGHT - 6U;
    uint32_t r;

    starstruck_renderer2d_round_rect(renderer, (int32_t)plate_x,
        (int32_t)plate_y, plate_w, plate_h, 8U, 0xFFFFFFU,
        running ? 36U : 46U);
    if (running)
        return;
    starstruck_renderer2d_blend(renderer, (int32_t)plate_x + 5,
        (int32_t)plate_y, plate_w - 10U, 1U, 0xFFFFFFU, 140U);
    for (r = 0U; r < 12U; ++r) {
        uint32_t inset = r < 3U ? 3U - r : 1U;
        starstruck_renderer2d_blend(renderer, (int32_t)(plate_x + inset),
            (int32_t)(plate_y + plate_h - 1U - r), plate_w - inset * 2U, 1U,
            0xCFEFFFU, (uint8_t)(70U * (12U - r) / 12U));
    }
}

/* The small bar under an open app, wider and brighter when it is focused. */
static void draw_running_bar(
    struct starstruck_renderer2d *renderer, uint32_t ix, uint32_t shelf_y,
    uint32_t icon_size, int focused)
{
    uint32_t bar_w = focused ? 16U : 8U;
    starstruck_renderer2d_round_rect(renderer,
        (int32_t)(ix + (icon_size - bar_w) / 2U),
        (int32_t)(shelf_y + STARSTRUCK_DESKTOP_SHELF_HEIGHT - 5U),
        bar_w, 2U, 1U, focused ? 0xFFFFFFU : 0xCFEFFFU,
        focused ? 240U : 180U);
}

/* Each app's colour on the taskbar: its tile, and the glow when it runs. */
static uint32_t app_colour(uint32_t app)
{
    static const uint32_t colours[STARSTRUCK_RENDERER2D_TASKBAR_APPS] = {
        0xE5B84BU, /* Files: folder yellow */
        0x4A9EE8U, /* Browser: sky blue */
        0x27465FU, /* Terminal: slate */
        0x65B97DU, /* Store: green */
        0x899BAFU, /* Settings: steel grey */
        0x2E8C8AU, /* Task Manager: teal */
        0xE0784AU, /* Calculator: orange */
        0x5B7FD6U  /* Notepad: ink blue */
    };
    return app >= 1U && app <= STARSTRUCK_RENDERER2D_TASKBAR_APPS ?
        colours[app - 1U] : 0x899BAFU;
}

/*
 * A taskbar icon: a glossy tile in the app's colour with a small white
 * picture on it, so each app can be told apart at a glance (a folder, a
 * globe, a prompt, a bag, a gear, a chart, a keypad, a page). Drawn from
 * shapes, no image files; `size` is the tile's width and height.
 */
static void draw_app_icon(struct starstruck_renderer2d *renderer,
    uint32_t app, int32_t x, int32_t y, uint32_t size)
{
    const uint32_t colour = app_colour(app);
    const int32_t s = (int32_t)size, c = s / 2;
    const uint32_t ink = 0xFFFFFFU;
    int32_t i;
    starstruck_renderer2d_round_rect(renderer, x, y, size, size, 8U,
        0xFFFFFFU, 210U);
    starstruck_renderer2d_round_rect(renderer, x + 3, y + 3, size - 6U,
        size - 6U, 6U, colour, 255U);
    switch (app) {
    case 1U: /* Files: a folder with a tab. */
        starstruck_renderer2d_round_rect(renderer, x + 8, y + 10, 8U, 4U, 1U,
            0xFFF3CFU, 255U);
        starstruck_renderer2d_round_rect(renderer, x + 8, y + 12, (uint32_t)s - 16U,
            (uint32_t)s - 22U, 2U, 0xFFF3CFU, 255U);
        starstruck_renderer2d_fill(renderer, x + 8, y + 15, (uint32_t)s - 16U, 1U,
            0xC99A2EU);
        break;
    case 2U: /* Browser: a globe with lines of latitude and longitude. */
        circle(renderer, x + c, y + c, 9U, ink, 255U);
        circle(renderer, x + c, y + c, 7U, colour, 255U);
        starstruck_renderer2d_fill(renderer, x + c - 8, y + c, 17U, 1U, ink);
        starstruck_renderer2d_fill(renderer, x + c - 6, y + c - 4, 13U, 1U, ink);
        starstruck_renderer2d_fill(renderer, x + c - 6, y + c + 4, 13U, 1U, ink);
        starstruck_renderer2d_fill(renderer, x + c, y + c - 8, 1U, 17U, ink);
        for (i = -6; i <= 6; ++i) {
            int32_t bend = i < 0 ? -i : i;
            starstruck_renderer2d_pixel(renderer, x + c - 4 + bend / 3, y + c + i, ink);
            starstruck_renderer2d_pixel(renderer, x + c + 4 - bend / 3, y + c + i, ink);
        }
        break;
    case 3U: /* Terminal: a prompt and a cursor. */
        for (i = 0; i < 4; ++i) {
            starstruck_renderer2d_fill(renderer, x + 9 + i, y + 11 + i, 2U, 1U,
                0x8CF5B4U);
            starstruck_renderer2d_fill(renderer, x + 9 + i, y + 17 - i, 2U, 1U,
                0x8CF5B4U);
        }
        starstruck_renderer2d_fill(renderer, x + 16, y + 18, 8U, 2U, ink);
        break;
    case 4U: /* Store: a shopping bag with a handle. */
        starstruck_renderer2d_round_rect(renderer, x + 9, y + 12, (uint32_t)s - 18U,
            (uint32_t)s - 20U, 2U, ink, 255U);
        starstruck_renderer2d_fill(renderer, x + 13, y + 8, 1U, 5U, ink);
        starstruck_renderer2d_fill(renderer, x + s - 14, y + 8, 1U, 5U, ink);
        starstruck_renderer2d_fill(renderer, x + 13, y + 8, (uint32_t)s - 26U, 1U, ink);
        break;
    case 5U: { /* Settings: a gear, a ring with eight teeth. */
        static const int8_t teeth[8][2] = {
            {0, -8}, {6, -6}, {8, 0}, {6, 6}, {0, 8}, {-6, 6}, {-8, 0}, {-6, -6}
        };
        for (i = 0; i < 8; ++i)
            starstruck_renderer2d_fill(renderer, x + c + teeth[i][0] - 2,
                y + c + teeth[i][1] - 2, 4U, 4U, ink);
        circle(renderer, x + c, y + c, 7U, ink, 255U);
        circle(renderer, x + c, y + c, 3U, colour, 255U);
        break;
    }
    case 6U: /* Task Manager: a rising line over a baseline. */
        starstruck_renderer2d_fill(renderer, x + 8, y + s - 9, (uint32_t)s - 16U, 1U, ink);
        starstruck_renderer2d_fill(renderer, x + 9, y + s - 15, 3U, 6U, ink);
        starstruck_renderer2d_fill(renderer, x + 14, y + s - 19, 3U, 10U, ink);
        starstruck_renderer2d_fill(renderer, x + 19, y + s - 13, 3U, 4U, ink);
        starstruck_renderer2d_fill(renderer, x + 24 - (s < 32 ? 4 : 0),
            y + s - 22, 1U, 13U, ink);
        break;
    case 7U: /* Calculator: a display above a 3 x 2 keypad. */
        starstruck_renderer2d_fill(renderer, x + 9, y + 8, (uint32_t)s - 18U, 4U, ink);
        for (i = 0; i < 6; ++i)
            starstruck_renderer2d_fill(renderer, x + 9 + (i % 3) * 5,
                y + 15 + (i / 3) * 5, 3U, 3U, ink);
        break;
    default: /* Notepad, and anything unknown: a page with lines. */
        starstruck_renderer2d_round_rect(renderer, x + 9, y + 7, (uint32_t)s - 18U,
            (uint32_t)s - 14U, 2U, ink, 255U);
        for (i = 0; i < 4; ++i)
            starstruck_renderer2d_fill(renderer, x + 11, y + 11 + i * 3,
                (uint32_t)s - (i == 3 ? 28U : 22U), 1U, colour);
        break;
    }
    /* Gloss on the upper half, over the picture, as on glass. */
    starstruck_renderer2d_round_rect(renderer, x + 3, y + 3, size - 6U,
        (size - 6U) / 2U, 6U, 0xFFFFFFU, 70U);
}

static void draw_aero_background(
    struct starstruck_renderer2d *renderer, int preview_window,
    uint32_t running_mask, uint32_t focused_slot, uint32_t hover_slot)
{
    uint32_t width, height, shelf_width, shelf_x, shelf_y;
    uint32_t icon_size = STARSTRUCK_DESKTOP_ICON_SIZE;
    uint32_t gap = STARSTRUCK_DESKTOP_ICON_GAP;
    uint32_t total, group_total, group_x, icons_x;
    uint32_t shelf_h = STARSTRUCK_DESKTOP_SHELF_HEIGHT;
    uint32_t floor_y, reflect_rows;
    int32_t clock_x = -1;
    int has_orb;
    uint32_t buttons = renderer != NULL ? renderer->taskbar_count : 0U;
    uint32_t i;
    if (renderer == NULL || renderer->info == NULL) return;
    width = renderer->info->width; height = renderer->info->height;
    if (width < 80U || height < 80U) {
        starstruck_renderer2d_gradient(renderer, 0x0C1F4AU, 0x1F5A7EU);
        starstruck_renderer2d_text(renderer, 2, 2, "StarstruckOS", 0xFFFFFFU, 1U);
        return;
    }
    draw_night_wallpaper(renderer, width, height);

    if (width < 320U || height < 160U) {
        starstruck_renderer2d_text(renderer,
            (int32_t)(width / 2U) -
                (int32_t)(starstruck_renderer2d_text_width("StarstruckOS", 1U) / 2U),
            (int32_t)(height / 2U) - 4,
            "StarstruckOS", 0xFFFFFFU, 1U);
        return;
    }
    /* Same geometry as desktop_layout.c, so clicks land on what is drawn. */
    if (buttons < STARSTRUCK_DESKTOP_PINNED_SLOTS ||
        buttons > STARSTRUCK_DESKTOP_DOCK_SLOTS)
        buttons = STARSTRUCK_DESKTOP_PINNED_SLOTS;
    total = icon_size * buttons + gap * (buttons - 1U);
    has_orb = width >= STARSTRUCK_DESKTOP_ORB_MIN_WIDTH;
    group_total = total + (has_orb ? STARSTRUCK_DESKTOP_ORB_SIZE + gap : 0U);
    shelf_width = group_total + STARSTRUCK_DESKTOP_SHELF_PAD * 2U;
    if (shelf_width > width - 24U) shelf_width = width - 24U;
    shelf_x = (width - shelf_width) / 2U;
    shelf_y = height - shelf_h - STARSTRUCK_DESKTOP_SHELF_MARGIN;
    /* The tray for the speaker button grows the glass to the right; the
     * icons stay centred (desktop_layout.c makes the same choice). */
    if (has_orb && shelf_x + shelf_width + STARSTRUCK_DESKTOP_TRAY_WIDTH + 12U <= width) {
        shelf_width += STARSTRUCK_DESKTOP_TRAY_WIDTH;
        /* And the clock after it, where it fits (the same rule again). */
        if (shelf_x + shelf_width + STARSTRUCK_DESKTOP_CLOCK_WIDTH + 12U <= width) {
            clock_x = (int32_t)(shelf_x + shelf_width) - 6;
            shelf_width += STARSTRUCK_DESKTOP_CLOCK_WIDTH;
        }
    }
    floor_y = shelf_y + (uint32_t)STARSTRUCK_DESKTOP_ICON_TOP + icon_size + 1U;
    reflect_rows = shelf_y + shelf_h - 3U - (floor_y + 2U);
    /*
     * Glass taskbar (docs/architecture/desktop-glass.md): blur what is
     * behind the shelf, tint it, then add the bright top edge and the
     * reflective floor the icons stand on. Rows, top to bottom:
     *   icon_y .. floor-1   icons (the orb's bottom touches the floor)
     *   floor               bright floor line
     *   floor+2 ..          faint mirror images, REFLECT_ROWS tall
     *   shelf_h - 2         rim light along the lower edge
     */
    starstruck_renderer2d_round_rect(renderer, (int32_t)shelf_x,
        (int32_t)(shelf_y + 4U), shelf_width, shelf_h + 6U, 14U,
        0x0A2440U, 40U);
    starstruck_renderer2d_frost(renderer, (int32_t)shelf_x,
        (int32_t)shelf_y, shelf_width, shelf_h, 6U);
    starstruck_renderer2d_round_rect(renderer, (int32_t)shelf_x,
        (int32_t)shelf_y, shelf_width, shelf_h, 14U, 0x9CD2F5U, 72U);
    /* Liquid-glass sheen: a curved highlight fading down the upper half. */
    for (i = 0U; i < 22U; ++i) {
        uint32_t inset = i < 10U ? 14U - i : 4U;
        starstruck_renderer2d_blend(renderer, (int32_t)(shelf_x + inset),
            (int32_t)(shelf_y + 2U + i), shelf_width - inset * 2U, 1U,
            0xFFFFFFU, (uint8_t)(80U * (22U - i) / 22U));
    }
    starstruck_renderer2d_round_rect(renderer, (int32_t)shelf_x + 2,
        (int32_t)shelf_y + 1, shelf_width - 4U, 2U, 1U, 0xFFFFFFU, 220U);
    /* Rim light along the lower edge, as if light comes through the glass. */
    starstruck_renderer2d_blend(renderer, (int32_t)shelf_x + 14,
        (int32_t)(shelf_y + shelf_h - 2U), shelf_width - 28U, 1U,
        0xA8E6FFU, 140U);
    /* Reflective floor: the icons stand just above its bright line. */
    starstruck_renderer2d_blend(renderer, (int32_t)shelf_x + 10,
        (int32_t)floor_y, shelf_width - 20U,
        shelf_y + shelf_h - 2U - floor_y, 0xFFFFFFU, 36U);
    starstruck_renderer2d_blend(renderer, (int32_t)shelf_x + 10,
        (int32_t)floor_y, shelf_width - 20U, 1U, 0xFFFFFFU, 150U);
    group_x = (width - group_total) / 2U;
    icons_x = group_x;
    if (has_orb) {
        draw_start_orb(renderer, (int32_t)group_x,
            (int32_t)shelf_y + STARSTRUCK_DESKTOP_ORB_TOP,
            STARSTRUCK_DESKTOP_ORB_SIZE);
        starstruck_renderer2d_reflect(renderer, (int32_t)group_x,
            (int32_t)shelf_y + STARSTRUCK_DESKTOP_ORB_TOP +
                (int32_t)STARSTRUCK_DESKTOP_ORB_SIZE,
            STARSTRUCK_DESKTOP_ORB_SIZE, (int32_t)(floor_y + 2U),
            reflect_rows, 96U);
        icons_x += STARSTRUCK_DESKTOP_ORB_SIZE + gap;
    }
    for (i = 0U; i < buttons; ++i) {
        uint32_t ix = icons_x + i * (icon_size + gap);
        uint32_t iy = shelf_y + (uint32_t)STARSTRUCK_DESKTOP_ICON_TOP;
        uint32_t app = renderer->taskbar_apps[i];
        int open = (running_mask & (1U << i)) != 0U || focused_slot == i;
        if (open)
            draw_running_plate(renderer, ix, shelf_y, icon_size,
                app_colour(app), focused_slot == i);
        if (hover_slot == i)
            draw_hover_plate(renderer, ix, shelf_y, icon_size, open);
        draw_app_icon(renderer, app, (int32_t)ix, (int32_t)iy, icon_size);
        /*
         * A true mirror image of the icon's lower edge. The icon floats one
         * row above the floor line, so its mirror starts one row below it.
         * It is kept faint and fades fast so it reads as glass, not a copy.
         */
        starstruck_renderer2d_reflect(renderer, (int32_t)ix,
            (int32_t)(iy + icon_size), icon_size,
            (int32_t)(floor_y + 2U), reflect_rows, 96U);
    }
    /* Soften the reflections a little, as glass would; radius 1 is cheap. */
    starstruck_renderer2d_frost(renderer, (int32_t)group_x,
        (int32_t)(floor_y + 2U), group_total, reflect_rows, 1U);
    /* Bars go last so the softened reflections do not blur them. */
    for (i = 0U; i < buttons; ++i) {
        if ((running_mask & (1U << i)) != 0U || focused_slot == i)
            draw_running_bar(renderer, icons_x + i * (icon_size + gap),
                shelf_y, icon_size, focused_slot == i);
    }
    /*
     * The clock: time over date, right-aligned in its area, white with a
     * soft dark shadow so it reads on the bright glass (layout's `clock`).
     */
    if (clock_x >= 0) {
        int32_t right = clock_x + (int32_t)STARSTRUCK_DESKTOP_CLOCK_WIDTH - 12;
        const char *lines[2] = { renderer->clock_time, renderer->clock_date };
        uint32_t k;
        for (k = 0U; k < 2U; ++k) {
            int32_t tx = right - (int32_t)starstruck_renderer2d_text_width(
                lines[k], 1U);
            int32_t ty = (int32_t)shelf_y + 10 + (int32_t)k * 15;
            if (lines[k][0] == '\0')
                continue;
            starstruck_renderer2d_text(renderer, tx + 1, ty + 1, lines[k],
                0x0A2440U, 1U);
            starstruck_renderer2d_text(renderer, tx, ty, lines[k],
                0xFFFFFFU, 1U);
        }
    }

    if (preview_window != 0) {
        if (width >= 640U && height >= 400U) {
            starstruck_renderer2d_aero_window(renderer,
                (int32_t)(width / 2U) - 260,
                (int32_t)(height / 2U) - 145,
                520U, 290U, "StarstruckOS");
        } else {
            starstruck_renderer2d_text(renderer,
                (int32_t)(width / 2U) -
                    (int32_t)(starstruck_renderer2d_text_width("StarstruckOS", 1U) / 2U),
                (int32_t)(height / 2U) - 4,
                "StarstruckOS", 0xFFFFFFU, 1U);
        }
    }
}

void starstruck_renderer2d_boot_splash(struct starstruck_renderer2d *renderer)
{
    draw_aero_background(renderer, 1, 0U, STARSTRUCK_DESKTOP_DOCK_SLOTS,
        STARSTRUCK_DESKTOP_DOCK_SLOTS);
}

void starstruck_renderer2d_desktop_background(
    struct starstruck_renderer2d *renderer)
{
    draw_aero_background(renderer, 0, 0U, STARSTRUCK_DESKTOP_DOCK_SLOTS,
        STARSTRUCK_DESKTOP_DOCK_SLOTS);
}

void starstruck_renderer2d_desktop_background_taskbar(
    struct starstruck_renderer2d *renderer,
    uint32_t running_mask, uint32_t focused_slot)
{
    draw_aero_background(renderer, 0, running_mask, focused_slot,
        STARSTRUCK_DESKTOP_DOCK_SLOTS);
}

void starstruck_renderer2d_desktop_taskbar_hover(
    struct starstruck_renderer2d *renderer,
    uint32_t running_mask, uint32_t focused_slot, uint32_t hover_slot)
{
    draw_aero_background(renderer, 0, running_mask, focused_slot, hover_slot);
}

const char *starstruck_renderer2d_app_name(uint32_t app)
{
    return starstruck_desktop_app_title(app);
}

void starstruck_renderer2d_snap_preview(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height)
{
    if (renderer == NULL || renderer->info == NULL || width < 24U ||
        height < 24U)
        return;
    /* Frosted, faintly blue glass with a bright rim: where it will go. */
    starstruck_renderer2d_frost(renderer, x, y, width, height, 4U);
    starstruck_renderer2d_round_rect(renderer, x, y, width, height, 12U,
        0x9FD2F5U, 70U);
    starstruck_renderer2d_round_rect(renderer, x, y, width, 2U, 1U,
        0xFFFFFFU, 170U);
    starstruck_renderer2d_round_rect(renderer, x, y + (int32_t)height - 2,
        width, 2U, 1U, 0xFFFFFFU, 120U);
    starstruck_renderer2d_blend(renderer, x, y + 2, 2U, height - 4U,
        0xFFFFFFU, 140U);
    starstruck_renderer2d_blend(renderer, x + (int32_t)width - 2, y + 2, 2U,
        height - 4U, 0xFFFFFFU, 140U);
}

void starstruck_renderer2d_context_menu(
    struct starstruck_renderer2d *renderer,
    const struct starstruck_desktop_layout *layout)
{
    static const char *const rows[STARSTRUCK_DESKTOP_CONTEXT_ITEMS] = {
        "Open Terminal", "Personalize", "Display settings",
        "About StarstruckOS"
    };
    const struct starstruck_desktop_rect *menu;
    uint32_t i;
    if (renderer == NULL || renderer->info == NULL || layout == NULL ||
        layout->context_menu_open == 0U)
        return;
    menu = &layout->context_menu;
    /*
     * A light, nearly solid panel (no blur, so a partial redraw over it
     * is always right): soft shadow, white body, a thin blue-grey rim.
     */
    starstruck_renderer2d_round_rect(renderer, menu->x + 3, menu->y + 4,
        menu->width, menu->height, 8U, 0x0A2440U, 70U);
    starstruck_renderer2d_round_rect(renderer, menu->x, menu->y,
        menu->width, menu->height, 8U, 0x9DB6CCU, 255U);
    starstruck_renderer2d_round_rect(renderer, menu->x + 1, menu->y + 1,
        menu->width - 2U, menu->height - 2U, 7U, 0xF7FBFFU, 250U);
    for (i = 0U; i < STARSTRUCK_DESKTOP_CONTEXT_ITEMS; ++i) {
        const struct starstruck_desktop_rect *row = &layout->context_items[i];
        if (renderer->hover_context == i + 1U)
            starstruck_renderer2d_round_rect(renderer, row->x, row->y,
                row->width, row->height, 5U, 0x3D8FD8U, 50U);
        starstruck_renderer2d_text(renderer, row->x + 14, row->y + 7,
            rows[i], 0x1B3A52U, 1U);
        /* Thin lines group the rows: the app, the settings, About. */
        if (i == 0U || i == 2U)
            starstruck_renderer2d_blend(renderer, row->x + 8,
                row->y + (int32_t)row->height, row->width - 16U, 1U,
                0x9FC3DCU, 120U);
    }
}

void starstruck_renderer2d_taskbar_tooltip(
    struct starstruck_renderer2d *renderer,
    const struct starstruck_desktop_layout *layout, uint32_t slot)
{
    const struct starstruck_desktop_rect *button;
    const char *name;
    uint32_t width;
    int64_t x, y;
    if (renderer == NULL || renderer->info == NULL || layout == NULL ||
        slot >= layout->dock_count || slot >= renderer->taskbar_count ||
        layout->has_shelf == 0U)
        return;
    button = &layout->dock[slot];
    name = starstruck_renderer2d_app_name(renderer->taskbar_apps[slot]);
    if (button->width == 0U || name[0] == '\0')
        return;
    width = starstruck_renderer2d_text_width(name, 1U) + 20U;
    /* Centred over the button, kept on screen. */
    x = (int64_t)button->x + (int64_t)button->width / 2 - (int64_t)width / 2;
    if (x + width > (int64_t)renderer->info->width - 4)
        x = (int64_t)renderer->info->width - 4 - width;
    if (x < 4) x = 4;
    y = (int64_t)layout->shelf.y - STARSTRUCK_DESKTOP_TOOLTIP_GAP -
        STARSTRUCK_DESKTOP_TOOLTIP_HEIGHT;
    if (y < 0) return;
    /* A dark, nearly solid label with a light rim: readable over anything,
     * and not glass, so a partial redraw needs nothing behind it. */
    starstruck_renderer2d_round_rect(renderer, (int32_t)x + 1, (int32_t)y + 2,
        width, STARSTRUCK_DESKTOP_TOOLTIP_HEIGHT, 6U, 0x000000U, 70U);
    starstruck_renderer2d_round_rect(renderer, (int32_t)x, (int32_t)y,
        width, STARSTRUCK_DESKTOP_TOOLTIP_HEIGHT, 6U, 0xBFE3FAU, 230U);
    starstruck_renderer2d_round_rect(renderer, (int32_t)x + 1, (int32_t)y + 1,
        width - 2U, STARSTRUCK_DESKTOP_TOOLTIP_HEIGHT - 2U, 5U, 0x102A40U, 240U);
    starstruck_renderer2d_text(renderer, (int32_t)x + 10, (int32_t)y + 6,
        name, 0xFFFFFFU, 1U);
}

/*
 * The owner's display name: from first-boot setup, or the name saved on the
 * user data disk (loaded at desktop start). Room for a 255-byte UTF-8
 * display name, the most the disk keeps; empty means none is known.
 */
static char starstruck_account_name[256];

void starstruck_renderer2d_set_account_name(const char *display_name)
{
    uint32_t i = 0U;
    if (display_name != NULL)
        for (; i + 1U < sizeof(starstruck_account_name) &&
               display_name[i] != '\0'; ++i)
            starstruck_account_name[i] = display_name[i];
    /* Never end in the middle of a UTF-8 character. */
    if (display_name != NULL)
        while (i > 0U && ((uint8_t)display_name[i] & 0xC0U) == 0x80U)
            --i;
    starstruck_account_name[i] = '\0';
}

void starstruck_renderer2d_set_saved_account_name(const char *user_name,
                                                  const char *display_name)
{
    if (display_name != NULL && display_name[0] != '\0')
        starstruck_renderer2d_set_account_name(display_name);
    else
        starstruck_renderer2d_set_account_name(user_name);
}

const char *starstruck_renderer2d_account_name(void)
{
    return starstruck_account_name;
}

const char *starstruck_renderer2d_account_label(void)
{
    return starstruck_account_name[0] != '\0' ? starstruck_account_name : "User";
}

void starstruck_renderer2d_start_menu(
    struct starstruck_renderer2d *renderer,
    const struct starstruck_desktop_layout *layout)
{
    const struct starstruck_desktop_start_search *search;
    int32_t x, y, column_x, avatar_x, avatar_y;
    uint32_t width, height, pane_height, column_width, i;

    if (renderer == NULL || renderer->info == NULL || layout == NULL ||
        layout->start_menu_open == 0U || layout->has_start_menu == 0U)
        return;
    x = layout->start_menu.x;
    y = layout->start_menu.y;
    width = layout->start_menu.width;
    height = layout->start_menu.height;
    if (width < 280U || height < 120U) return;
    pane_height = height - 54U;
    /* The power strip, when the menu has one, sits under both panes. */
    if (layout->start_power[2].width != 0U)
        pane_height -= STARSTRUCK_DESKTOP_START_POWER_STRIP;
    column_width = width - 242U;
    column_x = x + 230;

    /*
     * Glass panel, built like the taskbar: shadow, blur what is behind,
     * a light blue tint, then a sheen that fades down from the top edge.
     */
    starstruck_renderer2d_round_rect(renderer, x + 5, y + 8,
        width, height, 16U, 0x0A2440U, 90U);
    starstruck_renderer2d_frost(renderer, x, y, width, height, 6U);
    starstruck_renderer2d_round_rect(renderer, x, y, width, height, 14U,
        0x7FB8E0U, 120U);
    for (i = 0U; i < 32U; ++i)
        starstruck_renderer2d_blend(renderer, x + 8, y + 3 + (int32_t)i,
            width - 16U, 1U, 0xFFFFFFU, (uint8_t)(70U * (32U - i) / 32U));
    starstruck_renderer2d_round_rect(renderer, x + 2, y + 2,
        width - 4U, 2U, 1U, 0xFFFFFFU, 210U);

    /*
     * Search box: start typing while the menu is open, as on Windows. It
     * shows the query and a caret, or a hint when nothing is typed yet.
     */
    search = &layout->search;
    starstruck_renderer2d_round_rect(renderer, x + 12, y + 12,
        width - 24U, 24U, 12U, 0xFFFFFFU, 225U);
    circle(renderer, x + 28, y + 23, 5U, 0x6A8399U, 255U);
    circle(renderer, x + 28, y + 23, 3U, 0xFFFFFFU, 255U);
    starstruck_renderer2d_fill(renderer, x + 31, y + 26, 2U, 2U, 0x6A8399U);
    starstruck_renderer2d_fill(renderer, x + 33, y + 28, 2U, 2U, 0x6A8399U);
    if (search->length == 0U) {
        starstruck_renderer2d_text(renderer, x + 42, y + 21,
            "Type to search apps", 0x7C93A6U, 1U);
    } else {
        uint32_t room = width - 24U - 30U - 14U;
        uint32_t shown = starstruck_renderer2d_text_width(search->query, 1U);
        starstruck_renderer2d_text_fit(renderer, x + 42, y + 21,
            search->query, 0x1B3A52U, 1U, room);
        if (shown > room)
            shown = room;
        starstruck_renderer2d_fill(renderer, x + 43 + (int32_t)shown, y + 18,
            1U, 15U, 0x1B3A52U);
    }

    /*
     * Left: white pane with the pinned apps, or what matches the search.
     * Rows match desktop_layout.c; the selected row (Enter starts it) has
     * a soft blue highlight.
     */
    starstruck_renderer2d_round_rect(renderer, x + 10, y + 44,
        212U, pane_height, 10U, 0xFAFDFFU, 240U);
    starstruck_renderer2d_text(renderer, x + 24, y + 54,
        search->length == 0U ? "Pinned" :
        search->count != 0U ? "Best match" : "No apps match", 0x2F5E80U, 1U);
    if (search->length != 0U && search->count == 0U)
        starstruck_renderer2d_text_fit(renderer, x + 24, y + 76,
            "Try another word, like \"files\".", 0x55708AU, 1U, 190U);
    for (i = 0U; i < STARSTRUCK_DESKTOP_START_ITEMS; ++i) {
        const struct starstruck_desktop_rect *item = &layout->start_items[i];
        uint32_t app = search->rows[i];
        if (app == 0U || item->height == 0U ||
            (int64_t)item->y + item->height > (int64_t)y + height)
            continue;
        if (search->selected == i)
            starstruck_renderer2d_round_rect(renderer, item->x - 4,
                item->y - 1, item->width + 2U, item->height + 2U, 6U,
                0x3D8FD8U, 60U);
        /* The same icon as on the taskbar. */
        draw_app_icon(renderer, app, item->x + 1, item->y + 1,
            STARSTRUCK_DESKTOP_ICON_SIZE);
        starstruck_renderer2d_text(renderer, item->x + 38, item->y + 8,
            starstruck_desktop_app_title(app), 0x1B3A52U, 1U);
        starstruck_renderer2d_text(renderer, item->x + 38, item->y + 20,
            starstruck_desktop_app_note(app), 0x55708AU, 1U);
        if (i + 1U < search->count && search->selected != i &&
            search->selected != i + 1U)
            starstruck_renderer2d_blend(renderer, item->x + 38,
                item->y + (int32_t)item->height + 1,
                item->width - 44U, 1U, 0x9FC3DCU, 110U);
    }

    /* Right: a darker glass column for the person who is signed in. */
    starstruck_renderer2d_round_rect(renderer, column_x, y + 44,
        column_width, pane_height, 10U, 0x0E2C4AU, 120U);
    avatar_x = column_x + (int32_t)(column_width / 2U);
    avatar_y = y + 78;
    circle(renderer, avatar_x, avatar_y, 20U, 0xFFFFFFU, 200U);
    circle(renderer, avatar_x, avatar_y, 17U, 0x4A9EE8U, 255U);
    circle(renderer, avatar_x, avatar_y - 5, 11U, 0xFFFFFFU, 45U);
    /* The owner's initial and name ("User" when no name is known). */
    {
        const char *name = starstruck_renderer2d_account_label();
        char initial[2];
        uint32_t name_width = starstruck_renderer2d_text_width(name, 1U);
        uint32_t name_room = column_width > 16U ? column_width - 16U : 0U;
        initial[0] = name[0];
        if (initial[0] >= 'a' && initial[0] <= 'z')
            initial[0] = (char)(initial[0] - 'a' + 'A');
        initial[1] = '\0';
        starstruck_renderer2d_text(renderer, avatar_x - 5, avatar_y - 7,
            initial, 0xFFFFFFU, 2U);
        if (name_width > name_room)
            name_width = name_room;
        starstruck_renderer2d_text_fit(renderer,
            avatar_x - (int32_t)(name_width / 2U), avatar_y + 28,
            name, 0xFFFFFFU, 1U, name_room);
    }
    starstruck_renderer2d_blend(renderer, column_x + 12, avatar_y + 44,
        column_width - 24U, 1U, 0xFFFFFFU, 70U);
    /* Links under the picture, as on Windows 7. Rows match desktop_layout.c. */
    for (i = 0U; i < STARSTRUCK_DESKTOP_START_LINKS; ++i) {
        static const char *const links[STARSTRUCK_DESKTOP_START_LINKS] = {
            "Settings", "Task Manager", "Calculator", "Notepad"
        };
        const struct starstruck_desktop_rect *link = &layout->start_links[i];
        if (link->height == 0U)
            continue;
        starstruck_renderer2d_round_rect(renderer, link->x, link->y,
            link->width, link->height, 6U, 0xFFFFFFU, 28U);
        starstruck_renderer2d_text(renderer, link->x + 8, link->y + 5,
            links[i], 0xFFFFFFU, 1U);
    }
    /* The power strip is the menu's footer; the name shows only without it. */
    if (layout->start_power[2].width == 0U)
        starstruck_renderer2d_text(renderer, avatar_x - 36,
            y + 44 + (int32_t)pane_height - 20, "StarstruckOS", 0xB9DDF4U, 1U);

    /*
     * Power strip: Lock, Restart and Shut down (rectangles from
     * desktop_layout.c). Shut down is the red one, as the button people
     * look for; a small power symbol sits beside its name.
     */
    for (i = 0U; i < STARSTRUCK_DESKTOP_START_POWER; ++i) {
        static const char *const labels[STARSTRUCK_DESKTOP_START_POWER] = {
            "Lock", "Restart", "Shut down"
        };
        const struct starstruck_desktop_rect *b = &layout->start_power[i];
        int shut = i + 1U == STARSTRUCK_DESKTOP_START_POWER;
        int32_t text_x;
        if (b->width == 0U)
            continue;
        starstruck_renderer2d_round_rect(renderer, b->x, b->y, b->width,
            b->height, 6U, shut ? 0xC8402EU : 0xFFFFFFU, shut ? 220U : 40U);
        starstruck_renderer2d_round_rect(renderer, b->x + 1, b->y + 1,
            b->width - 2U, b->height / 2U, 5U, 0xFFFFFFU, 40U);
        text_x = b->x + (int32_t)(b->width / 2U) -
            (int32_t)(starstruck_renderer2d_text_width(labels[i], 1U) / 2U);
        if (shut) {
            /* Power symbol: a ring open at the top with a bar through it. */
            int32_t px = b->x + 10, py = b->y + (int32_t)(b->height / 2U);
            text_x += 6;
            circle(renderer, px, py, 5U, 0xFFFFFFU, 255U);
            circle(renderer, px, py, 3U, 0xC8402EU, 255U);
            starstruck_renderer2d_fill(renderer, px - 2, py - 6, 5U, 4U, 0xC8402EU);
            starstruck_renderer2d_fill(renderer, px, py - 6, 1U, 6U, 0xFFFFFFU);
        }
        starstruck_renderer2d_text(renderer, text_x, b->y + 6, labels[i],
            0xFFFFFFU, 1U);
    }
}

/* A glass card in the middle of the night wallpaper, for whole-screen
 * messages. Returns the card's top-left corner. */
static void centre_card(struct starstruck_renderer2d *renderer,
    uint32_t card_width, uint32_t card_height, int32_t *cx, int32_t *cy)
{
    uint32_t width = renderer->info->width, height = renderer->info->height;
    if (card_width > width - 16U) card_width = width - 16U;
    *cx = (int32_t)((width - card_width) / 2U);
    *cy = (int32_t)((height - card_height) / 2U);
    draw_night_wallpaper(renderer, width, height);
    starstruck_renderer2d_round_rect(renderer, *cx + 5, *cy + 8, card_width,
        card_height, 16U, 0x0A2440U, 90U);
    starstruck_renderer2d_frost(renderer, *cx, *cy, card_width, card_height, 6U);
    starstruck_renderer2d_round_rect(renderer, *cx, *cy, card_width,
        card_height, 14U, 0x0E2C4AU, 150U);
    starstruck_renderer2d_round_rect(renderer, *cx + 2, *cy + 2,
        card_width - 4U, 2U, 1U, 0xFFFFFFU, 200U);
}

static void centred_text(struct starstruck_renderer2d *renderer, int32_t y,
    const char *text, uint32_t rgb, uint32_t scale)
{
    int32_t x = (int32_t)(renderer->info->width / 2U) -
        (int32_t)(starstruck_renderer2d_text_width(text, scale) / 2U);
    starstruck_renderer2d_text(renderer, x, y, text, rgb, scale);
}

void starstruck_renderer2d_message_screen(
    struct starstruck_renderer2d *renderer, const char *title,
    const char *line)
{
    int32_t cx, cy;
    if (renderer == NULL || renderer->info == NULL ||
        renderer->info->width < 320U || renderer->info->height < 200U)
        return;
    centre_card(renderer, 420U, 96U, &cx, &cy);
    if (title != NULL)
        centred_text(renderer, cy + 26, title, 0xFFFFFFU, 2U);
    if (line != NULL)
        centred_text(renderer, cy + 62, line, 0xB9DDF4U, 1U);
}

void starstruck_renderer2d_lock_screen(
    struct starstruck_renderer2d *renderer, const char *name)
{
    int32_t cx, cy, ax, ay;
    char initial[2];
    if (renderer == NULL || renderer->info == NULL ||
        renderer->info->width < 320U || renderer->info->height < 240U)
        return;
    if (name == NULL || name[0] == '\0')
        name = "User";
    centre_card(renderer, 360U, 196U, &cx, &cy);
    ax = (int32_t)(renderer->info->width / 2U);
    ay = cy + 46;
    circle(renderer, ax, ay, 26U, 0xFFFFFFU, 200U);
    circle(renderer, ax, ay, 23U, 0x4A9EE8U, 255U);
    circle(renderer, ax, ay - 6, 15U, 0xFFFFFFU, 45U);
    initial[0] = (name[0] >= 'a' && name[0] <= 'z') ?
        (char)(name[0] - 'a' + 'A') : name[0];
    initial[1] = '\0';
    centred_text(renderer, ay - 9, initial, 0xFFFFFFU, 2U);
    centred_text(renderer, cy + 84, name, 0xFFFFFFU, 2U);
    centred_text(renderer, cy + 116, "Locked", 0xB9DDF4U, 1U);
    centred_text(renderer, cy + 144, "Click or press any key to unlock.",
        0xFFFFFFU, 1U);
    /* Honest: until sign-in exists, this only hides the screen. */
    centred_text(renderer, cy + 166,
        "No password yet, so anyone here can unlock it.", 0x9FC3DCU, 1U);
}

/*
 * The live disc's screens (live_welcome.h has the places). Glass like the
 * lock screen: the night wallpaper, a frosted dark card, light text.
 */
static void live_tile(struct starstruck_renderer2d *renderer,
    const struct starstruck_desktop_rect *tile, int lit, int install,
    const char *title, const char *line1, const char *line2)
{
    int32_t ix = tile->x + 22, iy = tile->y + 22, i;
    starstruck_renderer2d_round_rect(renderer, tile->x, tile->y, tile->width,
        tile->height, 12U, 0xFFFFFFU, lit ? 58U : 26U);
    if (lit) {
        /* A bright rim and a soft blue glow on the picked choice. */
        starstruck_renderer2d_round_rect(renderer, tile->x - 3, tile->y - 3,
            tile->width + 6U, tile->height + 6U, 14U, 0x7FD8FFU, 50U);
        starstruck_renderer2d_round_rect(renderer, tile->x, tile->y,
            tile->width, 2U, 1U, 0xFFFFFFU, 230U);
    }
    /* Icon: a play button, or a drive with an arrow into it. */
    circle(renderer, ix + 18, iy + 18, 20U, install ? 0x3DAA6AU : 0x3D8FD8U, 255U);
    circle(renderer, ix + 18, iy + 13, 13U, 0xFFFFFFU, 40U);
    if (!install) {
        for (i = 0; i < 14; ++i)
            starstruck_renderer2d_fill(renderer, ix + 13 + i / 2, iy + 11 + i / 2,
                1U, (uint32_t)(14 - (i / 2) * 2), 0xFFFFFFU);
    } else {
        starstruck_renderer2d_fill(renderer, ix + 17, iy + 7, 3U, 12U, 0xFFFFFFU);
        for (i = 0; i < 5; ++i)
            starstruck_renderer2d_fill(renderer, ix + 13 + i, iy + 15 + i,
                (uint32_t)(11 - i * 2), 1U, 0xFFFFFFU);
        starstruck_renderer2d_round_rect(renderer, ix + 7, iy + 23, 23U, 7U, 2U,
            0xFFFFFFU, 255U);
        starstruck_renderer2d_fill(renderer, ix + 25, iy + 25, 2U, 2U, 0x3DAA6AU);
    }
    starstruck_renderer2d_text(renderer, tile->x + 22, tile->y + 74, title,
        0xFFFFFFU, 2U);
    starstruck_renderer2d_text_fit(renderer, tile->x + 22, tile->y + 104,
        line1, 0xD6ECFAU, 1U, tile->width - 36U);
    starstruck_renderer2d_text_fit(renderer, tile->x + 22, tile->y + 120,
        line2, 0xB9DDF4U, 1U, tile->width - 36U);
}

void starstruck_renderer2d_live_welcome(struct starstruck_renderer2d *renderer,
    uint32_t focused, uint32_t hovered)
{
    struct starstruck_desktop_rect card, tile;
    int32_t cx, cy;
    if (renderer == NULL || renderer->info == NULL ||
        !starstruck_live_card(renderer->info->width, renderer->info->height,
            STARSTRUCK_LIVE_SCREEN_WELCOME, &card))
        return;
    centre_card(renderer, card.width, card.height, &cx, &cy);
    centred_text(renderer, cy + 30, "Welcome to StarstruckOS", 0xFFFFFFU, 2U);
    centred_text(renderer, cy + 68,
        "You started from a disc or USB stick. How do you want to begin?",
        0xB9DDF4U, 1U);
    if (starstruck_live_choice_rect(renderer->info->width,
            renderer->info->height, STARSTRUCK_LIVE_CHOICE_TRY, &tile))
        live_tile(renderer, &tile, focused == STARSTRUCK_LIVE_CHOICE_TRY ||
            hovered == STARSTRUCK_LIVE_CHOICE_TRY, 0, "Try it now",
            "Use StarstruckOS straight from the disc.",
            "Nothing is kept after you shut down.");
    if (starstruck_live_choice_rect(renderer->info->width,
            renderer->info->height, STARSTRUCK_LIVE_CHOICE_INSTALL, &tile))
        live_tile(renderer, &tile, focused == STARSTRUCK_LIVE_CHOICE_INSTALL ||
            hovered == STARSTRUCK_LIVE_CHOICE_INSTALL, 1, "Install to this PC",
            "Put StarstruckOS on this PC's drive.",
            "Not ready yet: the installer comes later.");
    centred_text(renderer, cy + (int32_t)card.height - 34,
        "Click a choice, or use the arrow keys and Enter.", 0x9FC3DCU, 1U);
}

void starstruck_renderer2d_live_install(struct starstruck_renderer2d *renderer,
    uint32_t hovered)
{
    struct starstruck_desktop_rect card, back;
    int32_t cx, cy;
    uint32_t text_w;
    if (renderer == NULL || renderer->info == NULL ||
        !starstruck_live_card(renderer->info->width, renderer->info->height,
            STARSTRUCK_LIVE_SCREEN_INSTALL, &card) ||
        !starstruck_live_choice_rect(renderer->info->width,
            renderer->info->height, STARSTRUCK_LIVE_CHOICE_BACK, &back))
        return;
    centre_card(renderer, card.width, card.height, &cx, &cy);
    centred_text(renderer, cy + 30, "The installer is coming", 0xFFFFFFU, 2U);
    centred_text(renderer, cy + 72,
        "StarstruckOS can't install itself to a drive yet.", 0xD6ECFAU, 1U);
    centred_text(renderer, cy + 90,
        "Nothing on this PC has been changed.", 0xB9DDF4U, 1U);
    centred_text(renderer, cy + 112,
        "You can still try it now from the disc.", 0xB9DDF4U, 1U);
    /* Back is the only button, so it is always the picked one. */
    starstruck_renderer2d_round_rect(renderer, back.x - 3, back.y - 3,
        back.width + 6U, back.height + 6U, 12U, 0x7FD8FFU,
        hovered == STARSTRUCK_LIVE_CHOICE_BACK ? 80U : 40U);
    starstruck_renderer2d_round_rect(renderer, back.x, back.y, back.width,
        back.height, 10U, 0xFFFFFFU,
        hovered == STARSTRUCK_LIVE_CHOICE_BACK ? 70U : 46U);
    text_w = starstruck_renderer2d_text_width("Back", 1U);
    starstruck_renderer2d_text(renderer,
        back.x + (int32_t)((back.width - text_w) / 2U), back.y + 10, "Back",
        0xFFFFFFU, 1U);
}

void starstruck_renderer2d_live_badge(struct starstruck_renderer2d *renderer,
    const struct starstruck_desktop_layout *layout)
{
    static const char text[] = "Live mode: nothing is saved";
    uint32_t text_w, w;
    int32_t x = 16, y = 12;
    if (renderer == NULL || renderer->info == NULL ||
        renderer->info->width < 320U || renderer->info->height < 120U)
        return;
    text_w = starstruck_renderer2d_text_width(text, 1U);
    w = text_w + 36U;
    /* Bottom left, level with the taskbar, where no window or menu goes;
     * at the top left when the taskbar leaves no room beside it. */
    if (layout != NULL && layout->has_shelf != 0U &&
        16 + (int32_t)w + 12 <= layout->shelf.x)
        y = layout->shelf.y + (int32_t)(layout->shelf.height - 26U) / 2;
    /* No blur, so a partial redraw over it is always right. */
    starstruck_renderer2d_round_rect(renderer, x + 2, y + 3, w, 26U, 13U,
        0x000000U, 60U);
    starstruck_renderer2d_round_rect(renderer, x, y, w, 26U, 13U,
        0x0A2440U, 190U);
    starstruck_renderer2d_round_rect(renderer, x + 1, y + 1, w - 2U, 1U, 1U,
        0xFFFFFFU, 90U);
    circle(renderer, x + 14, y + 13, 5U, 0xF2B33DU, 255U);
    circle(renderer, x + 14, y + 12, 2U, 0xFFFFFFU, 90U);
    starstruck_renderer2d_text(renderer, x + 26, y + 8, text, 0xFFFFFFU, 1U);
}

/* Copy the next line of `text` that fits `max_width` pixels into `line`,
   breaking after a space when it can. Returns how many characters it used,
   counting the space or newline it broke at. */
static size_t wrap_line(const char *text, size_t length, uint32_t max_width,
                        char *line, size_t capacity)
{
    size_t used = 0U, out = 0U, space_out = 0U, space_used = 0U;
    while (used < length && text[used] != '\n' && out + 1U < capacity) {
        line[out] = text[used];
        line[out + 1U] = '\0';
        if (out > 0U && starstruck_renderer2d_text_width(line, 1U) > max_width) {
            if (space_out > 0U) {
                line[space_out] = '\0';
                return space_used;
            }
            line[out] = '\0';
            return used;
        }
        if (text[used] == ' ') {
            space_out = out;
            space_used = used + 1U;
        }
        ++out;
        ++used;
    }
    line[out] = '\0';
    if (used < length && text[used] == '\n')
        ++used;
    return used;
}

void starstruck_renderer2d_app_window(
    struct starstruck_renderer2d *renderer,
    int32_t x,
    int32_t y,
    uint32_t width,
    uint32_t height,
    uint32_t app_id,
    const char *explorer_path,
    const struct starstruck_vfs_entry *explorer_entries,
    size_t explorer_entry_count,
    size_t explorer_page,
    size_t explorer_selected_row,
    uint8_t explorer_editor_open,
    const char *explorer_editor_path,
    const char *explorer_editor_content,
    size_t explorer_editor_length,
    uint8_t explorer_editor_dirty,
    const char *explorer_status,
    const char *terminal_input,
    const struct starstruck_terminal_output *terminal_output,
    const char *terminal_status,
    const char *browser_address,
    const char *browser_title,
    const char *browser_content,
    size_t browser_content_length,
    uint8_t browser_address_focus)
{
    const char *title = "StarstruckOS";
    int32_t body_x = x + STARSTRUCK_DESKTOP_WINDOW_BODY_X;
    int32_t body_y = y + STARSTRUCK_DESKTOP_WINDOW_BODY_Y;
    uint32_t body_width = width > STARSTRUCK_DESKTOP_WINDOW_FRAME * 2U ?
        width - STARSTRUCK_DESKTOP_WINDOW_FRAME * 2U : 0U;
    uint32_t body_height = height > STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT +
        STARSTRUCK_DESKTOP_WINDOW_FRAME ? height -
        STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT - STARSTRUCK_DESKTOP_WINDOW_FRAME : 0U;

    if (renderer == 0 || renderer->info == 0 || width < 180U || height < 120U)
        return;

    switch (app_id) {
    case 1U: title = "File Explorer"; break;
    case 2U: title = "Browser"; break;
    case 3U: title = "Terminal"; break;
    case 4U: title = "App Store"; break;
    case 5U: title = "Settings"; break;
    case 6U: title = "Task Manager"; break;
    case 7U: title = "Calculator"; break;
    case 8U: title = "Notepad"; break;
    default: break;
    }

    if (app_id == 0U) {
        starstruck_renderer2d_aero_window(
            renderer, x, y, width, height, title);
        return;
    }
    /* Chrome only: the app paints its own body, so skip the welcome text. */
    draw_window_chrome(renderer, x, y, width, height, title);

    starstruck_renderer2d_round_rect(
        renderer, body_x, body_y, body_width, body_height,
        6U, 0xEAF5FAU, 238U);

    if (app_id == 1U) {
        /* File Explorer draws itself (explorer_app.c), over this body. */
        (void)explorer_path;
        (void)explorer_entries;
        (void)explorer_entry_count;
        (void)explorer_page;
        (void)explorer_selected_row;
        (void)explorer_editor_open;
        (void)explorer_editor_path;
        (void)explorer_editor_content;
        (void)explorer_editor_length;
        (void)explorer_editor_dirty;
        (void)explorer_status;
    } else if (app_id == 2U) {
        size_t offset = 0U;
        size_t line_number = 0U;
        starstruck_renderer2d_round_rect(
            renderer, body_x + 8, body_y + 8, body_width - 16U,
            28U, 6U, 0xFFFFFFU, 235U);
        starstruck_renderer2d_text(
            renderer, body_x + 18, body_y + 18,
            "Address",
            0x23445AU, 1U);
        if (browser_address_focus != 0U)
            starstruck_renderer2d_round_rect(
                renderer, body_x + 72, body_y + 13, body_width - 88U,
                18U, 4U, 0x2F7FC8U, 60U);
        starstruck_renderer2d_text_fit(
            renderer, body_x + 78, body_y + 18,
            browser_address != 0 && browser_address[0] != '\0' ?
                browser_address : "Click here to type an address",
            browser_address != 0 && browser_address[0] != '\0' ?
                0x23445AU : 0x4F6A80U, 1U, body_width - 100U);
        if (browser_title != 0)
            starstruck_renderer2d_text(
                renderer, body_x + 18, body_y + 52,
                browser_title, 0x23445AU, 1U);
        while (browser_content != 0 && offset < browser_content_length &&
               line_number < 6U) {
            char line[96];
            offset += wrap_line(browser_content + offset,
                browser_content_length - offset,
                body_width > 36U ? body_width - 36U : 0U, line, sizeof(line));
            starstruck_renderer2d_text(
                renderer, body_x + 18,
                body_y + 78 + (int32_t)line_number * 18,
                line, 0x45677AU, 1U);
            ++line_number;
        }
        if (offset < browser_content_length)
            starstruck_renderer2d_text(
                renderer, body_x + 18, body_y + 170,
                "More text not shown", 0x45677AU, 1U);
        starstruck_renderer2d_text(
            renderer, body_x + 18,
            body_y + (int32_t)body_height - 18,
            browser_address_focus != 0U ?
                "Type an address, then Enter. Esc cancels." :
                "Click the address bar (or press Ctrl+L) to go somewhere.",
            0x45677AU, 1U);
    } else if (app_id == 3U) {
        /* The Terminal draws itself (terminal_app.c), over this body. */
        (void)terminal_input;
        (void)terminal_output;
        (void)terminal_status;
    } else if (app_id == 4U) {
        uint32_t card_width = (body_width - 32U) / 2U;
        int32_t catalog_x = body_x + 34 + (int32_t)card_width;
        starstruck_renderer2d_round_rect(
            renderer, body_x + 8, body_y + 8, card_width,
            body_height - 16U, 6U, 0xFFFFFFU, 220U);
        starstruck_renderer2d_round_rect(
            renderer, body_x + 24 + (int32_t)card_width,
            body_y + 8, card_width, body_height - 16U,
            6U, 0xFFFFFFU, 220U);
        starstruck_renderer2d_text(
            renderer, body_x + 18, body_y + 20,
            "Installed apps", 0x23445AU, 1U);
        starstruck_renderer2d_text(
            renderer, catalog_x, body_y + 20,
            "Get more apps", 0x23445AU, 1U);
        starstruck_renderer2d_text(
            renderer, body_x + 18, body_y + 62,
            "File Explorer", 0x23445AU, 1U);
        starstruck_renderer2d_text(
            renderer, body_x + 180, body_y + 62,
            "Open", 0x24734BU, 1U);
        starstruck_renderer2d_text(
            renderer, body_x + 18, body_y + 92,
            "Browser", 0x23445AU, 1U);
        starstruck_renderer2d_text(
            renderer, body_x + 180, body_y + 92,
            "Open", 0x24734BU, 1U);
        starstruck_renderer2d_text(
            renderer, body_x + 18, body_y + 122,
            "Terminal", 0x23445AU, 1U);
        starstruck_renderer2d_text(
            renderer, body_x + 180, body_y + 122,
            "Open", 0x24734BU, 1U);
        /* Plain words for what is not ready, and why. */
        starstruck_renderer2d_text_fit(
            renderer, catalog_x, body_y + 62,
            "Installing new apps is not ready yet.", 0x23445AU, 1U,
            card_width - 20U);
        starstruck_renderer2d_text_fit(
            renderer, catalog_x, body_y + 80,
            "It comes once StarstruckOS can", 0x45677AU, 1U,
            card_width - 20U);
        starstruck_renderer2d_text_fit(
            renderer, catalog_x, body_y + 94,
            "keep files after a restart.", 0x45677AU, 1U,
            card_width - 20U);
        starstruck_renderer2d_text(
            renderer, body_x + 18, body_y + 164,
            "Press Open to start an app", 0x45677AU, 1U);
    }
}

void starstruck_renderer2d_pointer_cursor(
    struct starstruck_renderer2d *renderer, int32_t x, int32_t y)
{
    static const uint16_t shape[18] = {
        0x001U, 0x003U, 0x007U, 0x00FU, 0x01FU, 0x03FU,
        0x07FU, 0x0FFU, 0x1FFU, 0x1FFU, 0x3FFU, 0x7FEU,
        0xFFCU, 0xFF8U, 0xFF0U, 0xFE0U, 0xDC0U, 0x380U
    };
    uint32_t row, column;

    if (renderer == 0 || renderer->pixels == 0 || renderer->info == 0 ||
        x > INT32_MAX - 13 || y > INT32_MAX - 19)
        return;

    /* Draw a subtle offset shadow first, then a dark edge and bright glass-white fill. */
    for (row = 0U; row < 18U; ++row) {
        for (column = 0U; column < 12U; ++column) {
            if ((shape[row] & (1U << column)) != 0U)
                starstruck_renderer2d_blend(
                    renderer, x + (int32_t)column + 1,
                    y + (int32_t)row + 1, 1U, 1U, 0x26394AU, 150U);
        }
    }

    for (row = 0U; row < 18U; ++row) {
        for (column = 0U; column < 12U; ++column) {
            uint16_t bit = (uint16_t)(1U << column);
            int edge;
            int left_missing;
            int right_missing;
            int above_missing;
            int below_missing;

            if ((shape[row] & bit) == 0U)
                continue;

            left_missing = column == 0U ||
                (shape[row] & (uint16_t)(1U << (column - 1U))) == 0U;
            right_missing = column == 11U ||
                (shape[row] & (uint16_t)(1U << (column + 1U))) == 0U;
            above_missing = row == 0U ||
                (shape[row - 1U] & bit) == 0U;
            below_missing = row == 17U ||
                (shape[row + 1U] & bit) == 0U;
            edge = left_missing || right_missing ||
                above_missing || below_missing;

            starstruck_renderer2d_pixel(
                renderer, x + (int32_t)column, y + (int32_t)row,
                edge ? 0x172B3AU : 0xF8FCFFU);
        }
    }
}
