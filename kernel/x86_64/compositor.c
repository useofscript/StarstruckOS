#include <stddef.h>
#include "compositor.h"

static int valid_surface(const struct starstruck_surface *surface)
{
    uint64_t required;
    if (surface == NULL || surface->argb_pixels == NULL ||
        surface->width == 0U || surface->height == 0U ||
        surface->width > STARSTRUCK_COMPOSITOR_MAX_DIMENSION ||
        surface->height > STARSTRUCK_COMPOSITOR_MAX_DIMENSION ||
        surface->stride < surface->width)
        return 0;
    required = (uint64_t)surface->stride * surface->height;
    return required <= surface->pixel_count;
}

void starstruck_compositor_init(struct starstruck_compositor *compositor)
{
    size_t i;
    if (compositor == NULL) return;
    compositor->count = 0U;
    compositor->next_id = 1U;
    for (i = 0U; i < STARSTRUCK_COMPOSITOR_MAX_SURFACES; ++i) {
        compositor->slots[i].id = 0U;
        compositor->slots[i].surface.argb_pixels = NULL;
        compositor->slots[i].surface.pixel_count = 0U;
        compositor->slots[i].surface.width = 0U;
        compositor->slots[i].surface.height = 0U;
        compositor->slots[i].surface.stride = 0U;
        compositor->slots[i].surface.x = 0;
        compositor->slots[i].surface.y = 0;
        compositor->slots[i].surface.opacity = 0U;
    }
}

int starstruck_compositor_validate(
    const struct starstruck_compositor *compositor)
{
    size_t i, j;
    if (compositor == NULL ||
        compositor->count > STARSTRUCK_COMPOSITOR_MAX_SURFACES ||
        compositor->next_id == 0U)
        return 0;
    for (i = 0U; i < compositor->count; ++i) {
        if (compositor->slots[i].id == 0U ||
            compositor->slots[i].id >= compositor->next_id ||
            !valid_surface(&compositor->slots[i].surface))
            return 0;
        for (j = i + 1U; j < compositor->count; ++j)
            if (compositor->slots[i].id == compositor->slots[j].id)
                return 0;
    }
    return 1;
}

int starstruck_compositor_add(
    struct starstruck_compositor *compositor,
    const struct starstruck_surface *surface,
    uint64_t *surface_id_out)
{
    if (compositor == NULL || surface_id_out == NULL ||
        !starstruck_compositor_validate(compositor) ||
        !valid_surface(surface) ||
        compositor->count >= STARSTRUCK_COMPOSITOR_MAX_SURFACES ||
        compositor->next_id == UINT64_MAX)
        return 0;
    compositor->slots[compositor->count].id = compositor->next_id;
    compositor->slots[compositor->count].surface = *surface;
    *surface_id_out = compositor->next_id;
    ++compositor->next_id;
    ++compositor->count;
    return 1;
}

int starstruck_compositor_remove(
    struct starstruck_compositor *compositor, uint64_t surface_id)
{
    size_t i;
    if (!starstruck_compositor_validate(compositor) || surface_id == 0U)
        return 0;
    for (i = 0U; i < compositor->count; ++i) {
        if (compositor->slots[i].id == surface_id) {
            size_t j;
            for (j = i + 1U; j < compositor->count; ++j)
                compositor->slots[j - 1U] = compositor->slots[j];
            --compositor->count;
            compositor->slots[compositor->count].id = 0U;
            compositor->slots[compositor->count].surface.argb_pixels = NULL;
            return 1;
        }
    }
    return 0;
}

int starstruck_compositor_raise(
    struct starstruck_compositor *compositor, uint64_t surface_id)
{
    size_t i;
    struct starstruck_compositor_slot selected;
    if (!starstruck_compositor_validate(compositor) || surface_id == 0U)
        return 0;
    for (i = 0U; i < compositor->count; ++i) {
        if (compositor->slots[i].id == surface_id) {
            size_t j;
            selected = compositor->slots[i];
            for (j = i + 1U; j < compositor->count; ++j)
                compositor->slots[j - 1U] = compositor->slots[j];
            compositor->slots[compositor->count - 1U] = selected;
            return 1;
        }
    }
    return 0;
}

int starstruck_compositor_present(
    const struct starstruck_compositor *compositor,
    struct starstruck_renderer2d *renderer)
{
    size_t i;
    uint64_t total_pixels = 0U;
    if (!starstruck_compositor_validate(compositor) ||
        renderer == NULL || renderer->pixels == NULL || renderer->info == NULL)
        return 0;

    /* Preflight all visible surfaces so an over-budget frame draws nothing. */
    for (i = 0U; i < compositor->count; ++i) {
        const struct starstruck_surface *surface = &compositor->slots[i].surface;
        int64_t x0 = surface->x, y0 = surface->y;
        int64_t x1 = x0 + surface->width, y1 = y0 + surface->height;
        int64_t left = x0 < 0 ? 0 : x0;
        int64_t top = y0 < 0 ? 0 : y0;
        int64_t right = x1 > renderer->info->width ? renderer->info->width : x1;
        int64_t bottom = y1 > renderer->info->height ? renderer->info->height : y1;
        uint64_t area;
        if (left >= right || top >= bottom) continue;
        area = (uint64_t)(right - left) * (uint64_t)(bottom - top);
        if (area > STARSTRUCK_COMPOSITOR_MAX_PRESENT_PIXELS - total_pixels)
            return 0;
        total_pixels += area;
    }

    for (i = 0U; i < compositor->count; ++i) {
        const struct starstruck_surface *surface = &compositor->slots[i].surface;
        int64_t x0 = surface->x, y0 = surface->y;
        int64_t x1 = x0 + surface->width, y1 = y0 + surface->height;
        int64_t left = x0 < 0 ? 0 : x0;
        int64_t top = y0 < 0 ? 0 : y0;
        int64_t right = x1 > renderer->info->width ? renderer->info->width : x1;
        int64_t bottom = y1 > renderer->info->height ? renderer->info->height : y1;
        int64_t y;

        if (left >= right || top >= bottom) continue;
        for (y = top; y < bottom; ++y) {
            int64_t x;
            uint64_t source_y = (uint64_t)(y - y0);
            for (x = left; x < right; ++x) {
                uint64_t source_x = (uint64_t)(x - x0);
                uint64_t source_index = source_y * surface->stride + source_x;
                uint32_t argb = surface->argb_pixels[source_index];
                uint32_t source_alpha = argb >> 24;
                uint8_t alpha;
                if (source_alpha == 0U || surface->opacity == 0U) continue;
                alpha = (uint8_t)((source_alpha * surface->opacity + 127U) / 255U);
                if (alpha == 0U) continue;
                starstruck_renderer2d_blend(renderer,
                    (int32_t)x, (int32_t)y, 1U, 1U, argb & 0x00FFFFFFU, alpha);
            }
        }
    }
    return 1;
}
