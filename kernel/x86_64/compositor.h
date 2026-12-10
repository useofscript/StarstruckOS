#ifndef STARSTRUCK_X86_64_COMPOSITOR_H
#define STARSTRUCK_X86_64_COMPOSITOR_H

#include <stddef.h>
#include <stdint.h>
#include "renderer2d.h"

#define STARSTRUCK_COMPOSITOR_MAX_SURFACES 16U
#define STARSTRUCK_COMPOSITOR_MAX_DIMENSION 16384U
#define STARSTRUCK_COMPOSITOR_MAX_PRESENT_PIXELS 16777216ULL

/* Source pixels are caller-owned 0xAARRGGBB values; stride and count are pixels. */
struct starstruck_surface {
    const uint32_t *argb_pixels;
    uint64_t pixel_count;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    int32_t x;
    int32_t y;
    uint8_t opacity;
};

struct starstruck_compositor_slot {
    uint64_t id;
    struct starstruck_surface surface;
};

struct starstruck_compositor {
    struct starstruck_compositor_slot slots[STARSTRUCK_COMPOSITOR_MAX_SURFACES];
    size_t count;
    uint64_t next_id;
};

void starstruck_compositor_init(struct starstruck_compositor *compositor);
int starstruck_compositor_add(
    struct starstruck_compositor *compositor,
    const struct starstruck_surface *surface,
    uint64_t *surface_id_out);
int starstruck_compositor_remove(
    struct starstruck_compositor *compositor, uint64_t surface_id);
int starstruck_compositor_raise(
    struct starstruck_compositor *compositor, uint64_t surface_id);
int starstruck_compositor_validate(
    const struct starstruck_compositor *compositor);
int starstruck_compositor_present(
    const struct starstruck_compositor *compositor,
    struct starstruck_renderer2d *renderer);

#endif
