#ifndef STARSTRUCK_LIVE_WELCOME_H
#define STARSTRUCK_LIVE_WELCOME_H

#include <stdint.h>
#include "desktop_layout.h"

/*
 * The live disc's first desktop screen (docs/architecture/live-image.md):
 * a glass card with two big choices, "Try it now" and "Install to this
 * PC", and a placeholder screen for the installer until it exists. The
 * renderer draws them and the kernel hit-tests them with the same numbers,
 * so they sit in a header that both include without linking each other.
 */

#define STARSTRUCK_LIVE_SCREEN_NONE 0U
#define STARSTRUCK_LIVE_SCREEN_WELCOME 1U
#define STARSTRUCK_LIVE_SCREEN_INSTALL 2U

#define STARSTRUCK_LIVE_CHOICE_NONE 0U
#define STARSTRUCK_LIVE_CHOICE_TRY 1U
#define STARSTRUCK_LIVE_CHOICE_INSTALL 2U
/* The placeholder screen's one button. */
#define STARSTRUCK_LIVE_CHOICE_BACK 3U

#define STARSTRUCK_LIVE_CARD_WIDTH 600U
#define STARSTRUCK_LIVE_CARD_HEIGHT 330U
#define STARSTRUCK_LIVE_TILE_WIDTH 255U
#define STARSTRUCK_LIVE_TILE_HEIGHT 150U
#define STARSTRUCK_LIVE_INSTALL_WIDTH 460U
#define STARSTRUCK_LIVE_INSTALL_HEIGHT 210U
#define STARSTRUCK_LIVE_BACK_WIDTH 120U
#define STARSTRUCK_LIVE_BACK_HEIGHT 32U
/* Smallest screen the cards fit on; smaller ones skip straight on. */
#define STARSTRUCK_LIVE_MIN_WIDTH 640U
#define STARSTRUCK_LIVE_MIN_HEIGHT 400U

/* The card for `screen` (WELCOME or INSTALL), centred. 0 if it won't fit. */
static inline int starstruck_live_card(uint32_t width, uint32_t height,
    uint32_t screen, struct starstruck_desktop_rect *out)
{
    uint32_t w = screen == STARSTRUCK_LIVE_SCREEN_INSTALL ?
        STARSTRUCK_LIVE_INSTALL_WIDTH : STARSTRUCK_LIVE_CARD_WIDTH;
    uint32_t h = screen == STARSTRUCK_LIVE_SCREEN_INSTALL ?
        STARSTRUCK_LIVE_INSTALL_HEIGHT : STARSTRUCK_LIVE_CARD_HEIGHT;
    if (out == 0 || width < STARSTRUCK_LIVE_MIN_WIDTH ||
        height < STARSTRUCK_LIVE_MIN_HEIGHT ||
        (screen != STARSTRUCK_LIVE_SCREEN_WELCOME &&
         screen != STARSTRUCK_LIVE_SCREEN_INSTALL))
        return 0;
    out->x = (int32_t)((width - w) / 2U);
    out->y = (int32_t)((height - h) / 2U);
    out->width = w;
    out->height = h;
    return 1;
}

/* Where choice TRY, INSTALL (welcome screen) or BACK (placeholder) is. */
static inline int starstruck_live_choice_rect(uint32_t width, uint32_t height,
    uint32_t choice, struct starstruck_desktop_rect *out)
{
    struct starstruck_desktop_rect card;
    uint32_t screen = choice == STARSTRUCK_LIVE_CHOICE_BACK ?
        STARSTRUCK_LIVE_SCREEN_INSTALL : STARSTRUCK_LIVE_SCREEN_WELCOME;
    if (out == 0 || choice == STARSTRUCK_LIVE_CHOICE_NONE ||
        choice > STARSTRUCK_LIVE_CHOICE_BACK ||
        !starstruck_live_card(width, height, screen, &card))
        return 0;
    if (choice == STARSTRUCK_LIVE_CHOICE_BACK) {
        out->x = card.x + (int32_t)((card.width - STARSTRUCK_LIVE_BACK_WIDTH) / 2U);
        out->y = card.y + (int32_t)card.height - 54;
        out->width = STARSTRUCK_LIVE_BACK_WIDTH;
        out->height = STARSTRUCK_LIVE_BACK_HEIGHT;
        return 1;
    }
    /* Two tiles side by side with 30 px around and between them. */
    out->x = card.x + 30 + (choice == STARSTRUCK_LIVE_CHOICE_INSTALL ?
        (int32_t)STARSTRUCK_LIVE_TILE_WIDTH + 30 : 0);
    out->y = card.y + 120;
    out->width = STARSTRUCK_LIVE_TILE_WIDTH;
    out->height = STARSTRUCK_LIVE_TILE_HEIGHT;
    return 1;
}

/* The choice under (x, y) on `screen`, or CHOICE_NONE. */
static inline uint32_t starstruck_live_choice_at(uint32_t width,
    uint32_t height, uint32_t screen, int32_t x, int32_t y)
{
    uint32_t first = screen == STARSTRUCK_LIVE_SCREEN_INSTALL ?
        STARSTRUCK_LIVE_CHOICE_BACK : STARSTRUCK_LIVE_CHOICE_TRY;
    uint32_t last = screen == STARSTRUCK_LIVE_SCREEN_INSTALL ?
        STARSTRUCK_LIVE_CHOICE_BACK : STARSTRUCK_LIVE_CHOICE_INSTALL;
    uint32_t choice;
    struct starstruck_desktop_rect r;
    for (choice = first; choice <= last; ++choice) {
        if (starstruck_live_choice_rect(width, height, choice, &r) &&
            x >= r.x && x < r.x + (int32_t)r.width &&
            y >= r.y && y < r.y + (int32_t)r.height)
            return choice;
    }
    return STARSTRUCK_LIVE_CHOICE_NONE;
}

#endif
