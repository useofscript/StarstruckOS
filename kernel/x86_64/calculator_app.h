#ifndef STARSTRUCK_X86_64_CALCULATOR_APP_H
#define STARSTRUCK_X86_64_CALCULATOR_APP_H

#include <stdint.h>
#include "renderer2d.h"

/*
 * Calculator (docs/architecture/builtin-apps.md 2.5): a standard four-sum
 * calculator in the glass style, drawn into a window body at (x, y),
 * width x height. Coordinates below are relative to that area.
 *
 * The kernel is built without floating point, so numbers are fixed point:
 * a whole part of up to 12 digits and 6 decimals, stored as an int64 times
 * 1 000 000. Anything bigger reads "Too big" instead of a wrong answer.
 * Works like the Windows one: 2 + 3 x 4 = gives 20 (each step as you go),
 * and pressing = again repeats the last step.
 */

#define STARSTRUCK_CALC_SCALE 1000000LL
#define STARSTRUCK_CALC_MAX_WHOLE_DIGITS 12U
#define STARSTRUCK_CALC_MAX_DECIMALS 6U
/* Every value stays below 10^12 in its whole part. */
#define STARSTRUCK_CALC_LIMIT 1000000000000000000LL

#define STARSTRUCK_CALC_COLUMNS 4U
#define STARSTRUCK_CALC_ROWS 5U
#define STARSTRUCK_CALC_MAX_WIDTH 320U
#define STARSTRUCK_CALC_DISPLAY_Y 8
#define STARSTRUCK_CALC_DISPLAY_HEIGHT 58U
#define STARSTRUCK_CALC_KEYS_Y 72
#define STARSTRUCK_CALC_KEY_GAP 4U
#define STARSTRUCK_CALC_MIN_WIDTH 200U
#define STARSTRUCK_CALC_MIN_HEIGHT 200U

enum starstruck_calc_op {
    STARSTRUCK_CALC_OP_NONE = 0,
    STARSTRUCK_CALC_OP_ADD,
    STARSTRUCK_CALC_OP_SUBTRACT,
    STARSTRUCK_CALC_OP_MULTIPLY,
    STARSTRUCK_CALC_OP_DIVIDE
};

enum starstruck_calc_error {
    STARSTRUCK_CALC_OK = 0,
    STARSTRUCK_CALC_ERROR_TOO_BIG,
    STARSTRUCK_CALC_ERROR_DIVIDE_BY_ZERO
};

/* The keys on screen, left to right, top to bottom (0 is wide). */
enum starstruck_calc_key {
    STARSTRUCK_CALC_KEY_CLEAR = 0,   /* C: start over */
    STARSTRUCK_CALC_KEY_CLEAR_ENTRY, /* CE: clear the number being typed */
    STARSTRUCK_CALC_KEY_DELETE,      /* DEL: remove the last digit */
    STARSTRUCK_CALC_KEY_DIVIDE,
    STARSTRUCK_CALC_KEY_7, STARSTRUCK_CALC_KEY_8, STARSTRUCK_CALC_KEY_9,
    STARSTRUCK_CALC_KEY_MULTIPLY,
    STARSTRUCK_CALC_KEY_4, STARSTRUCK_CALC_KEY_5, STARSTRUCK_CALC_KEY_6,
    STARSTRUCK_CALC_KEY_SUBTRACT,
    STARSTRUCK_CALC_KEY_1, STARSTRUCK_CALC_KEY_2, STARSTRUCK_CALC_KEY_3,
    STARSTRUCK_CALC_KEY_ADD,
    STARSTRUCK_CALC_KEY_0,           /* two columns wide */
    STARSTRUCK_CALC_KEY_POINT,
    STARSTRUCK_CALC_KEY_EQUALS,
    STARSTRUCK_CALC_KEY_COUNT
};

struct starstruck_calc_state {
    /* The number being typed, as text ("12.5"); used while typing != 0. */
    char entry[24];
    uint8_t entry_length;
    uint8_t typing;
    uint8_t op;
    uint8_t error;
    uint8_t last_op;
    uint8_t reserved[3];
    int64_t value;
    int64_t last_operand;
};

void starstruck_calc_init(struct starstruck_calc_state *calc);

/* Press one key. Returns 1 when the screen changes. */
int starstruck_calc_press(struct starstruck_calc_state *calc, uint32_t key);

/*
 * A typed character: digits, '.', ',', '+', '-', '*', 'x', '/', '=',
 * '\n', '\b'; 0x1B (Esc) clears everything. Returns 1 when it was used.
 */
int starstruck_calc_type(struct starstruck_calc_state *calc, char c);

/* The big number on the display ("0", "-12.5", "Too big"). */
uint32_t starstruck_calc_display(const struct starstruck_calc_state *calc,
                                 char *out, uint32_t capacity);

/* Fixed point helpers, exposed for tests. Return a starstruck_calc_error. */
uint32_t starstruck_calc_apply(int64_t left, uint32_t op, int64_t right,
                               int64_t *out);
uint32_t starstruck_calc_format(int64_t value, char *out, uint32_t capacity);
int starstruck_calc_parse(const char *text, int64_t *out);

/* Where a key sits; 0 if the area is too small. */
int starstruck_calc_key_rect(uint32_t width, uint32_t height, uint32_t key,
                             int32_t *x, int32_t *y, uint32_t *key_width,
                             uint32_t *key_height);
/* The key under (x, y), or STARSTRUCK_CALC_KEY_COUNT. */
uint32_t starstruck_calc_hit(uint32_t width, uint32_t height, int32_t x, int32_t y);

void starstruck_calc_draw(struct starstruck_renderer2d *renderer,
                          int32_t x, int32_t y, uint32_t width, uint32_t height,
                          const struct starstruck_calc_state *calc);

/* A left click at (x, y) in the area. Returns 1 when the screen changes. */
int starstruck_calc_click(struct starstruck_calc_state *calc,
                          uint32_t width, uint32_t height, int32_t x, int32_t y);

#endif
