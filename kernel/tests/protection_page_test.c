#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "protection_page.h"

/* The default Settings window gives the page about this much room. */
#define W 354U
#define H 258U

static uint32_t verdict = STARSTRUCK_PROTECTION_PASSWORD_RIGHT;
static char last_password[80];

static uint32_t check(const char *password, size_t length)
{
    assert(length < sizeof(last_password));
    memcpy(last_password, password, length);
    last_password[length] = '\0';
    return verdict;
}

static void press_switch(struct starstruck_protection_page *page, uint32_t p, uint64_t now)
{
    int32_t x, y;
    /* Scroll so the switch is in view, as a person would. */
    page->scroll = 0;
    assert(starstruck_protection_page_switch_rect(W, H, page, p, now, &x, &y));
    while (y > (int32_t)H - 20) {
        page->scroll += 40;
        assert(starstruck_protection_page_switch_rect(W, H, page, p, now, &x, &y));
    }
    assert(starstruck_protection_page_click(page, W, H, x + 5, y + 5, now) == 1);
}

static void press_dialog(struct starstruck_protection_page *page, uint32_t button, uint64_t now)
{
    int32_t x, y;
    uint32_t w, h;
    assert(starstruck_protection_page_dialog_rect(W, H, page, button, &x, &y, &w, &h));
    assert(starstruck_protection_page_click(page, W, H, x + 2, y + 2, now) == 1);
}

static void type(struct starstruck_protection_page *page, const char *text, uint64_t now)
{
    for (; *text != '\0'; ++text)
        assert(starstruck_protection_page_key(page, (uint8_t)*text, 0x10U, 0U, 0U, now) == 1);
}

static void draw(const struct starstruck_protection_page *page, uint64_t now)
{
    static uint32_t pixels[640U * 400U];
    struct starstruck_framebuffer_info fb = {
        0xE0000000ULL, (uint64_t)sizeof(pixels), 640U, 400U, 640U,
        STARSTRUCK_PIXEL_FORMAT_BGRX8, 0U, 0U, 0U, 0U
    };
    struct starstruck_renderer2d r;
    assert(starstruck_renderer2d_init(&r, pixels, sizeof(pixels), &fb));
    starstruck_protection_page_draw(&r, 100, 50, W, H, 0x2F7FC8U, page, now);
    /* The page put its own clip back. */
    assert(r.clip_active == 0U);
}

int main(void)
{
    struct starstruck_protection_page page;
    int32_t x, y;
    uint32_t w;
    uint64_t left = 0U;

    starstruck_protection_page_init(&page);
    assert(starstruck_protection_page_off_mask(&page, 0U) == 0U);
    assert(!starstruck_protection_page_turn_on_rect(W, H, &page, 0U, &x, &y, &w));
    assert(starstruck_protection_page_key(&page, 'a', 0x1EU, 0U, 0U, 0U) == 0);
    draw(&page, 0U);

    /* Turning off asks first; Enter on the warning keeps it on. */
    press_switch(&page, STARSTRUCK_PROTECTION_CHECK_DOWNLOADS, 0U);
    assert(page.stage == STARSTRUCK_PROTECTION_STAGE_WARNING);
    assert(page.protection == STARSTRUCK_PROTECTION_CHECK_DOWNLOADS);
    draw(&page, 0U);
    /* Only real-time protection offers lengths of time. */
    assert(!starstruck_protection_page_dialog_rect(W, H, &page,
        STARSTRUCK_PROTECTION_DIALOG_CHOICE_0, &x, &y, &w, &w));
    assert(starstruck_protection_page_key(&page, 0U, 0x1CU, 0U, 0U, 0U) == 1);
    assert(page.stage == STARSTRUCK_PROTECTION_STAGE_LIST);
    assert(starstruck_protection_page_off_mask(&page, 0U) == 0U);

    /* Keep it on, pressed. */
    press_switch(&page, STARSTRUCK_PROTECTION_CHECK_DOWNLOADS, 0U);
    press_dialog(&page, STARSTRUCK_PROTECTION_DIALOG_SAFE, 0U);
    assert(page.stage == STARSTRUCK_PROTECTION_STAGE_LIST);
    assert(starstruck_protection_page_off_mask(&page, 0U) == 0U);

    /* Turn off, then the password step. With no checker, nothing turns off. */
    press_switch(&page, STARSTRUCK_PROTECTION_CHECK_DOWNLOADS, 0U);
    press_dialog(&page, STARSTRUCK_PROTECTION_DIALOG_TURN_OFF, 0U);
    assert(page.stage == STARSTRUCK_PROTECTION_STAGE_PASSWORD);
    type(&page, "hunter2", 0U);
    assert(page.password_length == 7U);
    assert(starstruck_protection_page_key(&page, 0U, 0x0EU, 0U, 0U, 0U) == 1);
    assert(page.password_length == 6U);
    /* Ctrl+letter is not typed. */
    assert(starstruck_protection_page_key(&page, 'c', 0x2EU, 0U, 0x02U, 0U) == 1);
    assert(page.password_length == 6U);
    draw(&page, 0U);
    assert(starstruck_protection_page_key(&page, 0U, 0x1CU, 0U, 0U, 0U) == 1);
    assert(page.stage == STARSTRUCK_PROTECTION_STAGE_MESSAGE);
    assert(page.message == STARSTRUCK_PROTECTION_MESSAGE_CANNOT_CHECK);
    assert(page.password_length == 0U && page.password[0] == '\0' && page.password[5] == '\0');
    assert(starstruck_protection_page_off_mask(&page, 0U) == 0U);
    draw(&page, 0U);
    press_dialog(&page, STARSTRUCK_PROTECTION_DIALOG_SAFE, 0U);
    assert(page.stage == STARSTRUCK_PROTECTION_STAGE_LIST);

    /* A wrong password: still on, and the typed text was wiped. */
    page.check_password = check;
    verdict = STARSTRUCK_PROTECTION_PASSWORD_WRONG;
    press_switch(&page, STARSTRUCK_PROTECTION_CHECK_DOWNLOADS, 0U);
    press_dialog(&page, STARSTRUCK_PROTECTION_DIALOG_TURN_OFF, 0U);
    type(&page, "nope", 0U);
    press_dialog(&page, STARSTRUCK_PROTECTION_DIALOG_TURN_OFF, 0U);
    assert(strcmp(last_password, "nope") == 0);
    assert(page.message == STARSTRUCK_PROTECTION_MESSAGE_WRONG_PASSWORD);
    assert(page.password_length == 0U && page.password[0] == '\0');
    assert(starstruck_protection_page_off_mask(&page, 0U) == 0U);
    assert(starstruck_protection_page_key(&page, 0U, 0x01U, 0U, 0U, 0U) == 1);
    assert(page.stage == STARSTRUCK_PROTECTION_STAGE_LIST);

    /* The right password turns it off; the card says so; Turn on needs nothing. */
    verdict = STARSTRUCK_PROTECTION_PASSWORD_RIGHT;
    press_switch(&page, STARSTRUCK_PROTECTION_CHECK_DOWNLOADS, 0U);
    press_dialog(&page, STARSTRUCK_PROTECTION_DIALOG_TURN_OFF, 0U);
    type(&page, "right", 0U);
    assert(starstruck_protection_page_key(&page, 0U, 0x1CU, 0U, 0U, 0U) == 1);
    assert(page.stage == STARSTRUCK_PROTECTION_STAGE_LIST);
    assert(starstruck_protection_page_off_mask(&page, 0U) ==
           (1U << STARSTRUCK_PROTECTION_CHECK_DOWNLOADS));
    draw(&page, 0U);
    page.scroll = 0;
    assert(starstruck_protection_page_turn_on_rect(W, H, &page, 0U, &x, &y, &w));
    assert(starstruck_protection_page_click(&page, W, H, x + 2, y + 2, 0U) == 1);
    assert(starstruck_protection_page_off_mask(&page, 0U) == 0U);
    assert(page.stage == STARSTRUCK_PROTECTION_STAGE_LIST);

    /* Real-time protection: pick "Until restart", then the hour. */
    press_switch(&page, STARSTRUCK_PROTECTION_REAL_TIME, 100U);
    assert(page.protection == STARSTRUCK_PROTECTION_REAL_TIME);
    draw(&page, 100U);
    press_dialog(&page, STARSTRUCK_PROTECTION_DIALOG_CHOICE_1, 100U);
    assert(page.stage == STARSTRUCK_PROTECTION_STAGE_WARNING);
    press_dialog(&page, STARSTRUCK_PROTECTION_DIALOG_TURN_OFF, 100U);
    type(&page, "right", 100U);
    press_dialog(&page, STARSTRUCK_PROTECTION_DIALOG_TURN_OFF, 100U);
    assert(starstruck_wraith_page_standing((uint8_t *)page.storage,
        STARSTRUCK_PROTECTION_REAL_TIME, 100U, 0) == STARSTRUCK_WRAITH_STANDING_OFF_UNTIL_RESTART);
    /* Switching it back on never asks. */
    press_switch(&page, STARSTRUCK_PROTECTION_REAL_TIME, 100U);
    assert(page.stage == STARSTRUCK_PROTECTION_STAGE_LIST);
    assert(starstruck_protection_page_off_mask(&page, 100U) == 0U);

    press_switch(&page, STARSTRUCK_PROTECTION_REAL_TIME, 100U);
    press_dialog(&page, STARSTRUCK_PROTECTION_DIALOG_CHOICE_0, 100U);
    press_dialog(&page, STARSTRUCK_PROTECTION_DIALOG_TURN_OFF, 100U);
    type(&page, "right", 100U);
    press_dialog(&page, STARSTRUCK_PROTECTION_DIALOG_TURN_OFF, 100U);
    assert(starstruck_wraith_page_standing((uint8_t *)page.storage,
        STARSTRUCK_PROTECTION_REAL_TIME, 160U, &left) ==
        STARSTRUCK_WRAITH_STANDING_OFF_FOR_SECONDS);
    assert(left == 3540U);
    draw(&page, 160U);
    assert(starstruck_protection_page_tick(&page, 3699U) == 0);
    assert(starstruck_protection_page_tick(&page, 3700U) == 1);
    assert(starstruck_protection_page_off_mask(&page, 3700U) == 0U);

    /* Leaving the page drops an open warning. */
    press_switch(&page, STARSTRUCK_PROTECTION_BEHAVIOR, 0U);
    starstruck_protection_page_cancel(&page);
    assert(page.stage == STARSTRUCK_PROTECTION_STAGE_LIST);
    assert(starstruck_wraith_page_warning((uint8_t *)page.storage, 0, 0) == 0U);

    /* The list is taller than the default window: the scroll buttons move it. */
    page.scroll = 0;
    assert(starstruck_protection_page_click(&page, W, H, (int32_t)W - 16, 18, 0U) == 1);
    assert(page.scroll == STARSTRUCK_PROTECTION_SCROLL_STEP);
    assert(starstruck_protection_page_click(&page, W, H, (int32_t)W - 40, 18, 0U) == 1);
    assert(page.scroll == 0);
    /* Already at the top: nothing to redraw. */
    assert(starstruck_protection_page_click(&page, W, H, (int32_t)W - 40, 18, 0U) == 0);

    /* A very small area draws nothing and takes no clicks. */
    assert(starstruck_protection_page_click(&page, 60U, 40U, 10, 10, 0U) == 0);

    puts("x86-64 Settings Protection page tests passed");
    return 0;
}
