#include "calculator_app.h"

#define CALC_INK 0x1B3A52U
#define CALC_MUTED 0x6A8399U
#define CALC_ACCENT 0x2F7FC8U
#define CALC_PANE 0xEAF3F9U
#define CALC_LINE 0xC8DCEAU
#define CALC_RED 0xB43C38U

typedef unsigned long long calc_u64;

static const calc_u64 calc_scale = (calc_u64)STARSTRUCK_CALC_SCALE;
static const calc_u64 calc_limit = (calc_u64)STARSTRUCK_CALC_LIMIT;
/* Largest whole part allowed: 10^12 - 1. */
static const calc_u64 calc_whole_limit = 1000000000000ULL;

static void clear_bytes(void *block, uint32_t size)
{
    volatile uint8_t *bytes = (volatile uint8_t *)block;
    uint32_t i;
    for (i = 0U; i < size; ++i)
        bytes[i] = 0U;
}

static void set_entry(struct starstruck_calc_state *calc, const char *text)
{
    uint32_t i;
    for (i = 0U; text[i] != '\0' && i + 1U < sizeof(calc->entry); ++i)
        calc->entry[i] = text[i];
    calc->entry[i] = '\0';
    calc->entry_length = (uint8_t)i;
}

void starstruck_calc_init(struct starstruck_calc_state *calc)
{
    if (calc == 0)
        return;
    clear_bytes(calc, (uint32_t)sizeof(*calc));
    set_entry(calc, "0");
}

static calc_u64 magnitude(int64_t value)
{
    return value < 0 ? (calc_u64)0 - (calc_u64)value : (calc_u64)value;
}

/* Builds a signed result from a size and a sign, checking the limit. */
static uint32_t finish(calc_u64 size, int negative, int64_t *out)
{
    if (size >= calc_limit)
        return STARSTRUCK_CALC_ERROR_TOO_BIG;
    *out = negative && size != 0U ? -(int64_t)size : (int64_t)size;
    return STARSTRUCK_CALC_OK;
}

uint32_t starstruck_calc_apply(int64_t left, uint32_t op, int64_t right,
                               int64_t *out)
{
    calc_u64 a, b, size;
    int negative;

    if (out == 0)
        return STARSTRUCK_CALC_ERROR_TOO_BIG;
    a = magnitude(left);
    b = magnitude(right);
    if (a >= calc_limit || b >= calc_limit)
        return STARSTRUCK_CALC_ERROR_TOO_BIG;

    switch (op) {
    case STARSTRUCK_CALC_OP_ADD:
    case STARSTRUCK_CALC_OP_SUBTRACT: {
        /* Both stay below 10^18, so the sum fits in 64 bits. */
        int64_t r = op == STARSTRUCK_CALC_OP_ADD ? left + right : left - right;
        return finish(magnitude(r), r < 0, out);
    }
    case STARSTRUCK_CALC_OP_MULTIPLY: {
        calc_u64 ai = a / calc_scale, af = a % calc_scale;
        calc_u64 bi = b / calc_scale, bf = b % calc_scale;
        negative = (left < 0) != (right < 0);
        if (ai != 0U && bi >= (calc_whole_limit + ai - 1U) / ai)
            return STARSTRUCK_CALC_ERROR_TOO_BIG;
        /* Each part is below 10^18; the sum stays below 2^64. */
        size = ai * bi * calc_scale + ai * bf + af * bi +
            (af * bf + calc_scale / 2U) / calc_scale;
        return finish(size, negative, out);
    }
    case STARSTRUCK_CALC_OP_DIVIDE: {
        calc_u64 whole, rest, digit;
        uint32_t i;
        if (b == 0U)
            return STARSTRUCK_CALC_ERROR_DIVIDE_BY_ZERO;
        negative = (left < 0) != (right < 0);
        whole = a / b;
        rest = a % b;
        if (whole >= calc_whole_limit)
            return STARSTRUCK_CALC_ERROR_TOO_BIG;
        size = whole;
        /* Long division, one decimal at a time (rest * 10 fits). */
        for (i = 0U; i < STARSTRUCK_CALC_MAX_DECIMALS; ++i) {
            rest *= 10U;
            digit = rest / b;
            rest %= b;
            size = size * 10U + digit;
        }
        rest *= 10U;
        if (rest / b >= 5U)
            ++size;
        return finish(size, negative, out);
    }
    default:
        return finish(b, right < 0, out);
    }
}

uint32_t starstruck_calc_format(int64_t value, char *out, uint32_t capacity)
{
    char digits[24];
    calc_u64 size = magnitude(value), whole, part;
    uint32_t length = 0U, count = 0U, i, decimals;

    if (out == 0 || capacity == 0U)
        return 0U;
    whole = size / calc_scale;
    part = size % calc_scale;
    decimals = STARSTRUCK_CALC_MAX_DECIMALS;
    while (decimals > 0U && part != 0U && part % 10U == 0U) {
        part /= 10U;
        --decimals;
    }

    if (value < 0 && length + 1U < capacity)
        out[length++] = '-';
    do {
        digits[count++] = (char)('0' + (uint32_t)(whole % 10U));
        whole /= 10U;
    } while (whole != 0U && count < sizeof(digits));
    while (count > 0U && length + 1U < capacity)
        out[length++] = digits[--count];
    if (part != 0U) {
        if (length + 1U < capacity)
            out[length++] = '.';
        for (i = 0U; i < decimals; ++i) {
            digits[i] = (char)('0' + (uint32_t)(part % 10U));
            part /= 10U;
        }
        while (decimals > 0U && length + 1U < capacity)
            out[length++] = digits[--decimals];
    }
    out[length] = '\0';
    return length;
}

int starstruck_calc_parse(const char *text, int64_t *out)
{
    calc_u64 whole = 0U, part = 0U;
    uint32_t i = 0U, whole_digits = 0U, decimals = 0U, any = 0U;
    int negative = 0, point = 0;

    if (text == 0 || out == 0)
        return 0;
    if (text[0] == '-') {
        negative = 1;
        i = 1U;
    }
    for (; text[i] != '\0'; ++i) {
        char c = text[i];
        if (c == '.') {
            if (point)
                return 0;
            point = 1;
            continue;
        }
        if (c < '0' || c > '9')
            return 0;
        any = 1U;
        if (point) {
            if (decimals >= STARSTRUCK_CALC_MAX_DECIMALS)
                return 0;
            part = part * 10U + (calc_u64)(c - '0');
            ++decimals;
        } else {
            if (whole != 0U || c != '0')
                ++whole_digits;
            if (whole_digits > STARSTRUCK_CALC_MAX_WHOLE_DIGITS)
                return 0;
            whole = whole * 10U + (calc_u64)(c - '0');
        }
    }
    if (!any)
        return 0;
    while (decimals < STARSTRUCK_CALC_MAX_DECIMALS) {
        part *= 10U;
        ++decimals;
    }
    *out = (int64_t)(whole * calc_scale + part);
    if (negative)
        *out = -*out;
    return 1;
}

/* The number the display shows right now. */
static int64_t current(const struct starstruck_calc_state *calc)
{
    int64_t value = calc->value;
    if (calc->typing && !starstruck_calc_parse(calc->entry, &value))
        value = 0;
    return value;
}

static void start_over(struct starstruck_calc_state *calc)
{
    starstruck_calc_init(calc);
}

static void set_value(struct starstruck_calc_state *calc, uint32_t result,
                      int64_t value)
{
    if (result != STARSTRUCK_CALC_OK) {
        starstruck_calc_init(calc);
        calc->error = (uint8_t)result;
        return;
    }
    calc->value = value;
}

static void type_digit(struct starstruck_calc_state *calc, char digit)
{
    uint32_t i, whole = 0U, decimals = 0U, point = 0U;
    if (!calc->typing) {
        set_entry(calc, "0");
        calc->typing = 1U;
    }
    for (i = 0U; i < calc->entry_length; ++i) {
        if (calc->entry[i] == '.')
            point = 1U;
        else if (point)
            ++decimals;
        else
            ++whole;
    }
    if (point && decimals >= STARSTRUCK_CALC_MAX_DECIMALS)
        return;
    if (!point && calc->entry_length == 1U && calc->entry[0] == '0') {
        calc->entry[0] = digit;
        return;
    }
    if (!point && whole >= STARSTRUCK_CALC_MAX_WHOLE_DIGITS)
        return;
    if ((uint32_t)calc->entry_length + 1U >= sizeof(calc->entry))
        return;
    calc->entry[calc->entry_length++] = digit;
    calc->entry[calc->entry_length] = '\0';
}

static void type_point(struct starstruck_calc_state *calc)
{
    uint32_t i;
    if (!calc->typing) {
        set_entry(calc, "0");
        calc->typing = 1U;
    }
    for (i = 0U; i < calc->entry_length; ++i)
        if (calc->entry[i] == '.')
            return;
    if ((uint32_t)calc->entry_length + 1U >= sizeof(calc->entry))
        return;
    calc->entry[calc->entry_length++] = '.';
    calc->entry[calc->entry_length] = '\0';
}

static void choose_op(struct starstruck_calc_state *calc, uint32_t op)
{
    if (calc->typing) {
        int64_t number = current(calc), result = number;
        uint32_t status = STARSTRUCK_CALC_OK;
        if (calc->op != STARSTRUCK_CALC_OP_NONE)
            status = starstruck_calc_apply(calc->value, calc->op, number, &result);
        calc->typing = 0U;
        set_value(calc, status, result);
        if (calc->error)
            return;
    }
    calc->op = (uint8_t)op;
    calc->last_op = STARSTRUCK_CALC_OP_NONE;
}

static void equals(struct starstruck_calc_state *calc)
{
    int64_t result = 0;
    uint32_t status;
    if (calc->op != STARSTRUCK_CALC_OP_NONE) {
        /* "5 + =" uses the shown number again, as Windows does. */
        int64_t operand = current(calc);
        status = starstruck_calc_apply(calc->value, calc->op, operand, &result);
        calc->last_op = calc->op;
        calc->last_operand = operand;
        calc->op = STARSTRUCK_CALC_OP_NONE;
        calc->typing = 0U;
        set_value(calc, status, result);
        return;
    }
    if (calc->typing) {
        calc->value = current(calc);
        calc->typing = 0U;
    }
    if (calc->last_op != STARSTRUCK_CALC_OP_NONE) {
        uint8_t last_op = calc->last_op;
        int64_t last_operand = calc->last_operand;
        status = starstruck_calc_apply(calc->value, last_op, last_operand, &result);
        set_value(calc, status, result);
        if (!calc->error) {
            calc->last_op = last_op;
            calc->last_operand = last_operand;
        }
    }
}

int starstruck_calc_press(struct starstruck_calc_state *calc, uint32_t key)
{
    if (calc == 0 || key >= STARSTRUCK_CALC_KEY_COUNT)
        return 0;
    if (calc->error) {
        /* After an error only clearing or a new number does anything. */
        if (key == STARSTRUCK_CALC_KEY_CLEAR || key == STARSTRUCK_CALC_KEY_CLEAR_ENTRY ||
            key == STARSTRUCK_CALC_KEY_DELETE || key == STARSTRUCK_CALC_KEY_EQUALS) {
            start_over(calc);
            return 1;
        }
        if (key == STARSTRUCK_CALC_KEY_DIVIDE || key == STARSTRUCK_CALC_KEY_MULTIPLY ||
            key == STARSTRUCK_CALC_KEY_SUBTRACT || key == STARSTRUCK_CALC_KEY_ADD)
            return 0;
        start_over(calc);
    }

    switch (key) {
    case STARSTRUCK_CALC_KEY_CLEAR:
        start_over(calc);
        return 1;
    case STARSTRUCK_CALC_KEY_CLEAR_ENTRY:
        set_entry(calc, "0");
        calc->typing = 1U;
        return 1;
    case STARSTRUCK_CALC_KEY_DELETE:
        if (!calc->typing)
            return 0;
        if (calc->entry_length > 1U) {
            calc->entry[--calc->entry_length] = '\0';
            if (calc->entry_length == 1U && calc->entry[0] == '-')
                set_entry(calc, "0");
        } else {
            set_entry(calc, "0");
        }
        return 1;
    case STARSTRUCK_CALC_KEY_DIVIDE:
        choose_op(calc, STARSTRUCK_CALC_OP_DIVIDE);
        return 1;
    case STARSTRUCK_CALC_KEY_MULTIPLY:
        choose_op(calc, STARSTRUCK_CALC_OP_MULTIPLY);
        return 1;
    case STARSTRUCK_CALC_KEY_SUBTRACT:
        choose_op(calc, STARSTRUCK_CALC_OP_SUBTRACT);
        return 1;
    case STARSTRUCK_CALC_KEY_ADD:
        choose_op(calc, STARSTRUCK_CALC_OP_ADD);
        return 1;
    case STARSTRUCK_CALC_KEY_POINT:
        type_point(calc);
        return 1;
    case STARSTRUCK_CALC_KEY_EQUALS:
        equals(calc);
        return 1;
    case STARSTRUCK_CALC_KEY_0:
        type_digit(calc, '0');
        return 1;
    default: {
        /* Rows of 7-8-9, 4-5-6 and 1-2-3. */
        static const char digit_for_key[STARSTRUCK_CALC_KEY_COUNT] = {
            0, 0, 0, 0, '7', '8', '9', 0, '4', '5', '6', 0,
            '1', '2', '3', 0, '0', 0, 0
        };
        if (digit_for_key[key] == 0)
            return 0;
        type_digit(calc, digit_for_key[key]);
        return 1;
    }
    }
}

int starstruck_calc_type(struct starstruck_calc_state *calc, char c)
{
    static const uint32_t digit_keys[10] = {
        STARSTRUCK_CALC_KEY_0, STARSTRUCK_CALC_KEY_1, STARSTRUCK_CALC_KEY_2,
        STARSTRUCK_CALC_KEY_3, STARSTRUCK_CALC_KEY_4, STARSTRUCK_CALC_KEY_5,
        STARSTRUCK_CALC_KEY_6, STARSTRUCK_CALC_KEY_7, STARSTRUCK_CALC_KEY_8,
        STARSTRUCK_CALC_KEY_9
    };
    if (calc == 0)
        return 0;
    if (c >= '0' && c <= '9')
        return starstruck_calc_press(calc, digit_keys[c - '0']);
    switch (c) {
    case '.':
    case ',':
        return starstruck_calc_press(calc, STARSTRUCK_CALC_KEY_POINT);
    case '+':
        return starstruck_calc_press(calc, STARSTRUCK_CALC_KEY_ADD);
    case '-':
        return starstruck_calc_press(calc, STARSTRUCK_CALC_KEY_SUBTRACT);
    case '*':
    case 'x':
    case 'X':
        return starstruck_calc_press(calc, STARSTRUCK_CALC_KEY_MULTIPLY);
    case '/':
        return starstruck_calc_press(calc, STARSTRUCK_CALC_KEY_DIVIDE);
    case '=':
    case '\n':
    case '\r':
        return starstruck_calc_press(calc, STARSTRUCK_CALC_KEY_EQUALS);
    case '\b':
        return starstruck_calc_press(calc, STARSTRUCK_CALC_KEY_DELETE);
    case 0x1B:
        return starstruck_calc_press(calc, STARSTRUCK_CALC_KEY_CLEAR);
    default:
        return 0;
    }
}

uint32_t starstruck_calc_display(const struct starstruck_calc_state *calc,
                                 char *out, uint32_t capacity)
{
    uint32_t i;
    const char *text = 0;
    if (out == 0 || capacity == 0U)
        return 0U;
    out[0] = '\0';
    if (calc == 0)
        return 0U;
    if (calc->error == STARSTRUCK_CALC_ERROR_TOO_BIG)
        text = "Too big";
    else if (calc->error == STARSTRUCK_CALC_ERROR_DIVIDE_BY_ZERO)
        text = "Cannot divide by zero";
    else if (calc->typing)
        text = calc->entry;
    if (text == 0)
        return starstruck_calc_format(calc->value, out, capacity);
    for (i = 0U; text[i] != '\0' && i + 1U < capacity; ++i)
        out[i] = text[i];
    out[i] = '\0';
    return i;
}

/* ---- layout ---- */

static int area_ok(uint32_t width, uint32_t height)
{
    return width >= STARSTRUCK_CALC_MIN_WIDTH && height >= STARSTRUCK_CALC_MIN_HEIGHT;
}

static uint32_t panel_width(uint32_t width)
{
    uint32_t room = width - 16U;
    return room > STARSTRUCK_CALC_MAX_WIDTH ? STARSTRUCK_CALC_MAX_WIDTH : room;
}

int starstruck_calc_key_rect(uint32_t width, uint32_t height, uint32_t key,
                             int32_t *x, int32_t *y, uint32_t *key_width,
                             uint32_t *key_height)
{
    uint32_t panel, left, cell_w, cell_h, column, row, span = 1U;
    const uint32_t gap = STARSTRUCK_CALC_KEY_GAP;

    if (!area_ok(width, height) || key >= STARSTRUCK_CALC_KEY_COUNT)
        return 0;
    panel = panel_width(width);
    left = (width - panel) / 2U;
    cell_w = (panel - gap * (STARSTRUCK_CALC_COLUMNS - 1U)) / STARSTRUCK_CALC_COLUMNS;
    cell_h = (height - (uint32_t)STARSTRUCK_CALC_KEYS_Y - 8U -
              gap * (STARSTRUCK_CALC_ROWS - 1U)) / STARSTRUCK_CALC_ROWS;

    if (key < STARSTRUCK_CALC_KEY_0) {
        column = key % STARSTRUCK_CALC_COLUMNS;
        row = key / STARSTRUCK_CALC_COLUMNS;
    } else {
        /* Last row: a wide 0, then the point and equals. */
        row = STARSTRUCK_CALC_ROWS - 1U;
        if (key == STARSTRUCK_CALC_KEY_0) {
            column = 0U;
            span = 2U;
        } else {
            column = key == STARSTRUCK_CALC_KEY_POINT ? 2U : 3U;
        }
    }
    if (x != 0)
        *x = (int32_t)(left + column * (cell_w + gap));
    if (y != 0)
        *y = STARSTRUCK_CALC_KEYS_Y + (int32_t)(row * (cell_h + gap));
    if (key_width != 0)
        *key_width = cell_w * span + gap * (span - 1U);
    if (key_height != 0)
        *key_height = cell_h;
    return 1;
}

uint32_t starstruck_calc_hit(uint32_t width, uint32_t height, int32_t x, int32_t y)
{
    uint32_t key;
    for (key = 0U; key < STARSTRUCK_CALC_KEY_COUNT; ++key) {
        int32_t kx, ky;
        uint32_t kw, kh;
        if (!starstruck_calc_key_rect(width, height, key, &kx, &ky, &kw, &kh))
            return STARSTRUCK_CALC_KEY_COUNT;
        if (x >= kx && y >= ky && x < kx + (int32_t)kw && y < ky + (int32_t)kh)
            return key;
    }
    return STARSTRUCK_CALC_KEY_COUNT;
}

int starstruck_calc_click(struct starstruck_calc_state *calc,
                          uint32_t width, uint32_t height, int32_t x, int32_t y)
{
    uint32_t key = starstruck_calc_hit(width, height, x, y);
    if (key >= STARSTRUCK_CALC_KEY_COUNT)
        return 0;
    return starstruck_calc_press(calc, key);
}

/* ---- drawing ---- */

static int is_op_key(uint32_t key)
{
    return key == STARSTRUCK_CALC_KEY_DIVIDE || key == STARSTRUCK_CALC_KEY_MULTIPLY ||
        key == STARSTRUCK_CALC_KEY_SUBTRACT || key == STARSTRUCK_CALC_KEY_ADD;
}

static uint32_t op_for_key(uint32_t key)
{
    switch (key) {
    case STARSTRUCK_CALC_KEY_DIVIDE: return STARSTRUCK_CALC_OP_DIVIDE;
    case STARSTRUCK_CALC_KEY_MULTIPLY: return STARSTRUCK_CALC_OP_MULTIPLY;
    case STARSTRUCK_CALC_KEY_SUBTRACT: return STARSTRUCK_CALC_OP_SUBTRACT;
    case STARSTRUCK_CALC_KEY_ADD: return STARSTRUCK_CALC_OP_ADD;
    default: return STARSTRUCK_CALC_OP_NONE;
    }
}

/*
 * The 5x7 font has no + x / = signs, so they are drawn from small blocks,
 * centred on (cx, cy). `unit` is the line thickness.
 */
static void draw_sign(struct starstruck_renderer2d *renderer, int32_t cx, int32_t cy,
                      uint32_t op, uint32_t unit, uint32_t color)
{
    const int32_t u = (int32_t)unit;
    const int32_t half = 5 * u;
    int32_t i;
    switch (op) {
    case STARSTRUCK_CALC_OP_ADD:
        starstruck_renderer2d_fill(renderer, cx - half, cy - u / 2, unit * 10U, unit, color);
        starstruck_renderer2d_fill(renderer, cx - u / 2, cy - half, unit, unit * 10U, color);
        break;
    case STARSTRUCK_CALC_OP_SUBTRACT:
        starstruck_renderer2d_fill(renderer, cx - half, cy - u / 2, unit * 10U, unit, color);
        break;
    case STARSTRUCK_CALC_OP_MULTIPLY:
        for (i = 0; i < 8 * u; ++i) {
            starstruck_renderer2d_fill(renderer, cx - 4 * u + i, cy - 4 * u + i, unit, unit, color);
            starstruck_renderer2d_fill(renderer, cx + 4 * u - u - i, cy - 4 * u + i, unit, unit, color);
        }
        break;
    case STARSTRUCK_CALC_OP_DIVIDE:
        starstruck_renderer2d_fill(renderer, cx - half, cy - u / 2, unit * 10U, unit, color);
        starstruck_renderer2d_fill(renderer, cx - u, cy - 4 * u, unit * 2U, unit * 2U, color);
        starstruck_renderer2d_fill(renderer, cx - u, cy + 2 * u, unit * 2U, unit * 2U, color);
        break;
    default: /* equals */
        starstruck_renderer2d_fill(renderer, cx - half, cy - 2 * u, unit * 10U, unit, color);
        starstruck_renderer2d_fill(renderer, cx - half, cy + u, unit * 10U, unit, color);
        break;
    }
}

/* Height of capital letters: 12 px text at scale 1, 20 px from scale 2. */
static int32_t cap_height(uint32_t scale)
{
    return scale <= 1U ? 9 : 14;
}

static void draw_key(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                     uint32_t width, uint32_t height, uint32_t key,
                     const struct starstruck_calc_state *calc)
{
    static const char *const labels[STARSTRUCK_CALC_KEY_COUNT] = {
        "C", "CE", "Del", "", "7", "8", "9", "", "4", "5", "6", "",
        "1", "2", "3", "", "0", ".", ""
    };
    int32_t kx, ky, cx, cy;
    uint32_t kw, kh, ink = CALC_INK, scale;
    const char *label = labels[key];

    if (!starstruck_calc_key_rect(width, height, key, &kx, &ky, &kw, &kh))
        return;
    kx += x;
    ky += y;
    cx = kx + (int32_t)(kw / 2U);
    cy = ky + (int32_t)(kh / 2U);

    if (key == STARSTRUCK_CALC_KEY_EQUALS) {
        starstruck_renderer2d_round_rect(renderer, kx, ky, kw, kh, 6U, CALC_ACCENT, 235U);
        starstruck_renderer2d_round_rect(renderer, kx + 1, ky + 1, kw - 2U, kh / 2U,
            5U, 0xFFFFFFU, 40U);
        draw_sign(renderer, cx, cy, STARSTRUCK_CALC_OP_NONE, 2U, 0xFFFFFFU);
        return;
    }
    if (is_op_key(key)) {
        /* The waiting sign stays lit until the next number is typed. */
        int lit = calc != 0 && !calc->typing && !calc->error &&
            calc->op == op_for_key(key);
        starstruck_renderer2d_round_rect(renderer, kx, ky, kw, kh, 6U,
            lit ? 0xB9DBF5U : 0xDCEBF7U, lit ? 245U : 200U);
        starstruck_renderer2d_round_rect(renderer, kx, ky, kw, kh / 2U, 6U, 0xFFFFFFU, 50U);
        draw_sign(renderer, cx, cy, op_for_key(key), 2U, CALC_ACCENT);
        return;
    }

    if (key <= STARSTRUCK_CALC_KEY_DELETE) {
        starstruck_renderer2d_round_rect(renderer, kx, ky, kw, kh, 6U, 0xDCE7EFU, 200U);
        ink = CALC_MUTED;
        scale = 1U;
    } else {
        starstruck_renderer2d_round_rect(renderer, kx, ky, kw, kh, 6U, 0xFFFFFFU, 215U);
        scale = 2U;
    }
    starstruck_renderer2d_round_rect(renderer, kx, ky, kw, kh / 2U, 6U, 0xFFFFFFU, 60U);
    starstruck_renderer2d_text(renderer,
        cx - (int32_t)(starstruck_renderer2d_text_width(label, scale) / 2U),
        cy - cap_height(scale) / 2, label, ink, scale);
}

void starstruck_calc_draw(struct starstruck_renderer2d *renderer,
                          int32_t x, int32_t y, uint32_t width, uint32_t height,
                          const struct starstruck_calc_state *calc)
{
    char shown[32];
    char pending[32];
    uint32_t panel, shown_width, scale, room, key, color;
    int32_t left, dy;

    if (renderer == 0 || calc == 0)
        return;
    if (!area_ok(width, height)) {
        if (width > 16U)
            starstruck_renderer2d_text_fit(renderer, x + 8, y + 8,
                "Make the window bigger", CALC_MUTED, 1U, width - 16U);
        return;
    }
    panel = panel_width(width);
    left = x + (int32_t)((width - panel) / 2U);
    dy = y + STARSTRUCK_CALC_DISPLAY_Y;

    /* Display pane. */
    starstruck_renderer2d_round_rect(renderer, left, dy, panel,
        STARSTRUCK_CALC_DISPLAY_HEIGHT, 8U, CALC_PANE, 235U);
    starstruck_renderer2d_round_rect(renderer, left, dy, panel,
        STARSTRUCK_CALC_DISPLAY_HEIGHT / 2U, 8U, 0xFFFFFFU, 70U);
    starstruck_renderer2d_fill(renderer, left + 8, dy + (int32_t)STARSTRUCK_CALC_DISPLAY_HEIGHT - 1,
        panel - 16U, 1U, CALC_LINE);

    /* What is waiting: "12 +" while a sign is chosen. */
    if (calc->op != STARSTRUCK_CALC_OP_NONE && !calc->error) {
        int32_t px;
        (void)starstruck_calc_format(calc->value, pending, sizeof(pending));
        px = left + (int32_t)panel - 12 - 16 -
            (int32_t)starstruck_renderer2d_text_width(pending, 1U);
        starstruck_renderer2d_text(renderer, px, dy + 8, pending, CALC_MUTED, 1U);
        draw_sign(renderer, left + (int32_t)panel - 18, dy + 12, calc->op, 1U, CALC_MUTED);
    }

    /* The number itself, right-aligned, smaller when it is long. */
    (void)starstruck_calc_display(calc, shown, sizeof(shown));
    room = panel - 24U;
    scale = 2U;
    shown_width = starstruck_renderer2d_text_width(shown, scale);
    if (shown_width > room) {
        scale = 1U;
        shown_width = starstruck_renderer2d_text_width(shown, scale);
        if (shown_width > room)
            shown_width = room;
    }
    color = calc->error ? CALC_RED : CALC_INK;
    starstruck_renderer2d_text_fit(renderer,
        left + (int32_t)panel - 12 - (int32_t)shown_width,
        dy + (int32_t)STARSTRUCK_CALC_DISPLAY_HEIGHT - 12 - cap_height(scale),
        shown, color, scale, room);

    for (key = 0U; key < STARSTRUCK_CALC_KEY_COUNT; ++key)
        draw_key(renderer, x, y, width, height, key, calc);
}
