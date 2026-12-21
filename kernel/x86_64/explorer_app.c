#include "explorer_app.h"

/* Colours shared with Settings and the start menu. */
#define EXPLORER_INK 0x1B3A52U
#define EXPLORER_MUTED 0x4F6A80U
#define EXPLORER_ACCENT 0x2F7FC8U
#define EXPLORER_PANE 0xC8E2F0U
#define EXPLORER_DISABLED 0x9FB2C1U
#define EXPLORER_FOLDER 0xE8B84AU
#define EXPLORER_FOLDER_DARK 0xC9962CU

static const char *const menu_labels[STARSTRUCK_EXPLORER_MENU_COUNT] = {
    "Open", "Rename", "Delete", "New folder", "New file"
};

static const char *const button_labels[STARSTRUCK_EXPLORER_BUTTON_COUNT] = {
    "Up", "New folder", "New file", "Rename", "Delete"
};

static size_t text_length(const char *text)
{
    size_t length = 0U;
    while (text != 0 && text[length] != '\0')
        ++length;
    return length;
}

const char *starstruck_explorer_type_name(const struct starstruck_vfs_entry *entry)
{
    size_t length;
    if (entry == 0)
        return "";
    if (entry->type == STARSTRUCK_VFS_DIRECTORY)
        return "Folder";
    length = text_length(entry->name);
    if (length > 4U && entry->name[length - 4U] == '.' &&
        (entry->name[length - 3U] | 0x20) == 't' &&
        (entry->name[length - 2U] | 0x20) == 'x' &&
        (entry->name[length - 1U] | 0x20) == 't')
        return "Text file";
    return "File";
}

static uint32_t append_text(char *out, uint32_t capacity, uint32_t length,
                            const char *text)
{
    while (text != 0 && *text != '\0' && length + 1U < capacity)
        out[length++] = *text++;
    if (capacity != 0U)
        out[length] = '\0';
    return length;
}

static uint32_t append_number(char *out, uint32_t capacity, uint32_t length,
                              uint64_t value)
{
    char digits[20];
    uint32_t count = 0U;
    do {
        digits[count++] = (char)('0' + (value % 10U));
        value /= 10U;
    } while (value != 0U && count < sizeof(digits));
    while (count != 0U && length + 1U < capacity)
        out[length++] = digits[--count];
    if (capacity != 0U)
        out[length] = '\0';
    return length;
}

uint32_t starstruck_explorer_count_text(size_t count, char *out, uint32_t capacity)
{
    uint32_t length;
    if (out == 0 || capacity == 0U)
        return 0U;
    length = append_number(out, capacity, 0U, count);
    return append_text(out, capacity, length, count == 1U ? " item" : " items");
}

uint32_t starstruck_explorer_menu_items(const struct starstruck_explorer_menu *menu,
                                        uint8_t items[STARSTRUCK_EXPLORER_MENU_COUNT])
{
    if (menu == 0 || items == 0)
        return 0U;
    if (menu->on_item != 0U) {
        items[0] = STARSTRUCK_EXPLORER_MENU_OPEN;
        items[1] = STARSTRUCK_EXPLORER_MENU_RENAME;
        items[2] = STARSTRUCK_EXPLORER_MENU_DELETE;
        return 3U;
    }
    items[0] = STARSTRUCK_EXPLORER_MENU_NEW_FOLDER;
    items[1] = STARSTRUCK_EXPLORER_MENU_NEW_FILE;
    return 2U;
}

void starstruck_explorer_menu_open(struct starstruck_explorer_menu *menu,
                                   uint32_t width, uint32_t height,
                                   int32_t x, int32_t y, int on_item)
{
    uint8_t items[STARSTRUCK_EXPLORER_MENU_COUNT];
    uint32_t menu_height;
    if (menu == 0)
        return;
    menu->on_item = on_item ? 1U : 0U;
    menu_height = starstruck_explorer_menu_items(menu, items) *
        (uint32_t)STARSTRUCK_EXPLORER_MENU_ROW + 8U;
    /* Keep the whole menu inside the window body, as Windows does. */
    if (x + (int32_t)STARSTRUCK_EXPLORER_MENU_WIDTH > (int32_t)width - 4)
        x = (int32_t)width - 4 - (int32_t)STARSTRUCK_EXPLORER_MENU_WIDTH;
    if (y + (int32_t)menu_height > (int32_t)height - 4)
        y = (int32_t)height - 4 - (int32_t)menu_height;
    if (x < 4)
        x = 4;
    if (y < 4)
        y = 4;
    menu->x = (int16_t)x;
    menu->y = (int16_t)y;
    menu->open = 1U;
}

static void draw_menu(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                      const struct starstruck_explorer_menu *menu)
{
    uint8_t items[STARSTRUCK_EXPLORER_MENU_COUNT];
    uint32_t count = starstruck_explorer_menu_items(menu, items), i;
    uint32_t height = count * (uint32_t)STARSTRUCK_EXPLORER_MENU_ROW + 8U;
    int32_t mx = x + menu->x, my = y + menu->y;
    /* A soft shadow, then the white panel with a thin edge. */
    starstruck_renderer2d_round_rect(renderer, mx + 2, my + 3,
        STARSTRUCK_EXPLORER_MENU_WIDTH, height, 7U, 0x0D2236U, 60U);
    starstruck_renderer2d_round_rect(renderer, mx, my,
        STARSTRUCK_EXPLORER_MENU_WIDTH, height, 7U, 0x9FC3DCU, 255U);
    starstruck_renderer2d_round_rect(renderer, mx + 1, my + 1,
        STARSTRUCK_EXPLORER_MENU_WIDTH - 2U, height - 2U, 6U, 0xFAFDFFU, 255U);
    for (i = 0U; i < count; ++i) {
        int32_t ry = my + 4 + (int32_t)i * STARSTRUCK_EXPLORER_MENU_ROW;
        if (items[i] == STARSTRUCK_EXPLORER_MENU_DELETE)
            starstruck_renderer2d_blend(renderer, mx + 8, ry - 1,
                STARSTRUCK_EXPLORER_MENU_WIDTH - 16U, 1U, 0x9FC3DCU, 160U);
        starstruck_renderer2d_text(renderer, mx + 14, ry + 7, menu_labels[items[i]],
            items[i] == STARSTRUCK_EXPLORER_MENU_DELETE ? 0xA0302BU : EXPLORER_INK, 1U);
    }
}

/* Toolbar buttons sit side by side, each as wide as its label. */
static uint32_t button_width(uint32_t button)
{
    return starstruck_renderer2d_text_width(button_labels[button], 1U) + 20U;
}

static int32_t button_x(uint32_t button)
{
    int32_t x = STARSTRUCK_EXPLORER_CONTENT_X;
    uint32_t i;
    for (i = 0U; i < button; ++i)
        x += (int32_t)button_width(i) + 6;
    return x;
}

static size_t shown_rows(const struct starstruck_explorer_view *view)
{
    size_t start = view->page * STARSTRUCK_EXPLORER_PAGE_SIZE;
    size_t shown = start < view->entry_count ? view->entry_count - start : 0U;
    if (view->entries == 0)
        return 0U;
    return shown > STARSTRUCK_EXPLORER_PAGE_SIZE ? STARSTRUCK_EXPLORER_PAGE_SIZE : shown;
}

static int has_selection(const struct starstruck_explorer_view *view)
{
    return view->entries != 0 && view->selected_row < shown_rows(view);
}

int starstruck_explorer_button_enabled(
    const struct starstruck_explorer_view *view, uint32_t button)
{
    if (view == 0 || button >= STARSTRUCK_EXPLORER_BUTTON_COUNT)
        return 0;
    switch (button) {
    case STARSTRUCK_EXPLORER_BUTTON_UP:
        return view->path != 0 && view->path[0] == '/' && view->path[1] != '\0';
    case STARSTRUCK_EXPLORER_BUTTON_RENAME:
    case STARSTRUCK_EXPLORER_BUTTON_DELETE:
        return has_selection(view);
    default:
        return 1;
    }
}

const struct starstruck_vfs_entry *starstruck_explorer_place(
    const struct starstruck_explorer_view *view, uint32_t place)
{
    size_t i;
    uint32_t seen = 0U;
    if (view == 0 || view->top_entries == 0 || place == 0U ||
        place > STARSTRUCK_EXPLORER_PLACES_MAX)
        return 0;
    for (i = 0U; i < view->top_count; ++i) {
        if (view->top_entries[i].type != STARSTRUCK_VFS_DIRECTORY)
            continue;
        if (++seen == place)
            return &view->top_entries[i];
    }
    return 0;
}

/* How many Quick access rows fit, "This PC" included. */
static uint32_t place_rows(uint32_t height)
{
    uint32_t rows = 0U;
    while (rows <= STARSTRUCK_EXPLORER_PLACES_MAX &&
           (uint32_t)(STARSTRUCK_EXPLORER_PLACE_Y +
               (int32_t)(rows + 1U) * STARSTRUCK_EXPLORER_PLACE_STEP) + 8U <= height)
        ++rows;
    return rows;
}

static int place_is_current(const struct starstruck_explorer_view *view,
                            uint32_t place)
{
    const struct starstruck_vfs_entry *folder;
    size_t i;
    if (view->path == 0)
        return 0;
    if (place == 0U)
        return view->path[0] == '/' && view->path[1] == '\0';
    folder = starstruck_explorer_place(view, place);
    if (folder == 0 || view->path[0] != '/')
        return 0;
    /* The folder itself or anything inside it. */
    for (i = 0U; folder->name[i] != '\0'; ++i)
        if (view->path[i + 1U] != folder->name[i])
            return 0;
    return view->path[i + 1U] == '\0' || view->path[i + 1U] == '/';
}

/* Page controls on the status bar's right end, measured from the right. */
struct page_controls {
    int32_t prev_x, label_x, next_x;
    char label[24];
};

static size_t page_count(const struct starstruck_explorer_view *view)
{
    return starstruck_explorer_page_count(view->entry_count);
}

static void layout_pages(const struct starstruck_explorer_view *view,
                         uint32_t width, struct page_controls *controls)
{
    uint32_t length;
    size_t pages = page_count(view);
    length = append_text(controls->label, sizeof(controls->label), 0U, "Page ");
    length = append_number(controls->label, sizeof(controls->label), length,
        starstruck_explorer_page_clamp(view->page, view->entry_count) + 1U);
    length = append_text(controls->label, sizeof(controls->label), length, " of ");
    (void)append_number(controls->label, sizeof(controls->label), length,
        pages == 0U ? 1U : pages);
    controls->next_x = (int32_t)width - 10 -
        (int32_t)starstruck_renderer2d_text_width("Next", 1U);
    controls->label_x = controls->next_x - 12 -
        (int32_t)starstruck_renderer2d_text_width(controls->label, 1U);
    controls->prev_x = controls->label_x - 12 -
        (int32_t)starstruck_renderer2d_text_width("Prev", 1U);
}

static void draw_folder_icon(struct starstruck_renderer2d *renderer, int32_t x, int32_t y)
{
    starstruck_renderer2d_round_rect(renderer, x, y + 1, 7U, 4U, 1U, EXPLORER_FOLDER_DARK, 255U);
    starstruck_renderer2d_round_rect(renderer, x, y + 3, 15U, 10U, 2U, EXPLORER_FOLDER, 255U);
    starstruck_renderer2d_blend(renderer, x + 1, y + 4, 13U, 3U, 0xFFFFFFU, 90U);
}

static void draw_file_icon(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                           int text)
{
    starstruck_renderer2d_fill(renderer, x + 2, y, 9U, 14U, 0x8FA9BCU);
    starstruck_renderer2d_fill(renderer, x + 3, y + 1, 7U, 12U, 0xFFFFFFU);
    /* The folded corner. */
    starstruck_renderer2d_fill(renderer, x + 8, y + 1, 2U, 2U, 0xC9D8E3U);
    if (text) {
        starstruck_renderer2d_fill(renderer, x + 4, y + 5, 5U, 1U, 0x8FA9BCU);
        starstruck_renderer2d_fill(renderer, x + 4, y + 7, 5U, 1U, 0x8FA9BCU);
        starstruck_renderer2d_fill(renderer, x + 4, y + 9, 4U, 1U, 0x8FA9BCU);
    }
}

static void draw_button(struct starstruck_renderer2d *renderer, int32_t x, int32_t y,
                        uint32_t button, int enabled)
{
    uint32_t width = button_width(button);
    starstruck_renderer2d_round_rect(renderer, x, y, width,
        STARSTRUCK_EXPLORER_BUTTON_HEIGHT, 6U, 0xFFFFFFU, enabled ? 225U : 110U);
    starstruck_renderer2d_round_rect(renderer, x + 1, y + 1, width - 2U,
        STARSTRUCK_EXPLORER_BUTTON_HEIGHT / 2U, 5U, 0xFFFFFFU, enabled ? 90U : 30U);
    starstruck_renderer2d_text(renderer, x + 10, y + 7, button_labels[button],
        enabled ? EXPLORER_INK : EXPLORER_DISABLED, 1U);
}

void starstruck_explorer_draw(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    const struct starstruck_explorer_view *view)
{
    char text[48];
    uint32_t i, places, content_width, used;
    size_t rows, start;
    int32_t cx = x + STARSTRUCK_EXPLORER_CONTENT_X;
    int32_t status_y = y + (int32_t)height - 20;
    int32_t type_x = x + (int32_t)width - 160;
    int32_t size_x = x + (int32_t)width - 76;
    struct page_controls pages;
    uint32_t status_right;

    if (renderer == 0 || view == 0 ||
        width < STARSTRUCK_EXPLORER_MIN_WIDTH || height < STARSTRUCK_EXPLORER_MIN_HEIGHT)
        return;
    content_width = width - (uint32_t)STARSTRUCK_EXPLORER_CONTENT_X - 8U;

    /* Quick access: This PC, then the folders at the top of the disk. */
    starstruck_renderer2d_round_rect(renderer, x + STARSTRUCK_EXPLORER_SIDEBAR_X, y + 8,
        STARSTRUCK_EXPLORER_SIDEBAR_WIDTH, height - 16U, 6U, EXPLORER_PANE, 220U);
    starstruck_renderer2d_text(renderer, x + 18, y + 16, "Quick access", EXPLORER_ACCENT, 1U);
    places = place_rows(height);
    for (i = 0U; i < places; ++i) {
        const struct starstruck_vfs_entry *folder = i == 0U ? 0 :
            starstruck_explorer_place(view, i);
        int32_t py = y + STARSTRUCK_EXPLORER_PLACE_Y + (int32_t)i * STARSTRUCK_EXPLORER_PLACE_STEP;
        if (i != 0U && folder == 0)
            break;
        if (place_is_current(view, i)) {
            starstruck_renderer2d_round_rect(renderer, x + 12, py,
                STARSTRUCK_EXPLORER_SIDEBAR_WIDTH - 8U, 18U, 5U, 0xFFFFFFU, 235U);
            starstruck_renderer2d_round_rect(renderer, x + 14, py + 5, 3U, 8U, 1U,
                EXPLORER_ACCENT, 255U);
        }
        draw_folder_icon(renderer, x + 22, py + 2);
        starstruck_renderer2d_text_fit(renderer, x + 42, py + 5,
            i == 0U ? "This PC" : folder->name, EXPLORER_INK, 1U,
            STARSTRUCK_EXPLORER_SIDEBAR_WIDTH - 40U);
    }

    /* Toolbar. */
    for (i = 0U; i < STARSTRUCK_EXPLORER_BUTTON_COUNT; ++i)
        draw_button(renderer, x + button_x(i), y + STARSTRUCK_EXPLORER_TOOLBAR_Y, i,
            (view->busy == 0U ||
             (view->busy == 2U && i == STARSTRUCK_EXPLORER_BUTTON_DELETE)) &&
            starstruck_explorer_button_enabled(view, i));

    /* The path, in a white field like an address bar. */
    starstruck_renderer2d_round_rect(renderer, cx, y + STARSTRUCK_EXPLORER_PATH_Y,
        content_width, 20U, 5U, 0xFFFFFFU, 230U);
    starstruck_renderer2d_text_fit(renderer, cx + 8, y + STARSTRUCK_EXPLORER_PATH_Y + 6,
        view->path == 0 ? "" :
        (view->path[0] == '/' && view->path[1] == '\0') ? "This PC" : view->path,
        EXPLORER_INK, 1U, content_width - 16U);

    /* Column headers. */
    starstruck_renderer2d_text(renderer, cx + 26, y + STARSTRUCK_EXPLORER_HEADER_Y,
        "Name", EXPLORER_MUTED, 1U);
    starstruck_renderer2d_text(renderer, type_x, y + STARSTRUCK_EXPLORER_HEADER_Y,
        "Type", EXPLORER_MUTED, 1U);
    starstruck_renderer2d_text(renderer, size_x, y + STARSTRUCK_EXPLORER_HEADER_Y,
        "Size", EXPLORER_MUTED, 1U);
    starstruck_renderer2d_blend(renderer, cx, y + STARSTRUCK_EXPLORER_HEADER_Y + 12,
        content_width, 1U, 0x9FC3DCU, 140U);

    rows = shown_rows(view);
    start = view->page * STARSTRUCK_EXPLORER_PAGE_SIZE;
    for (i = 0U; i < rows; ++i) {
        const struct starstruck_vfs_entry *entry = &view->entries[start + i];
        int32_t ry = y + STARSTRUCK_EXPLORER_ROW_Y + (int32_t)i * STARSTRUCK_EXPLORER_ROW_STEP;
        if (i == view->selected_row) {
            starstruck_renderer2d_round_rect(renderer, cx, ry, content_width,
                STARSTRUCK_EXPLORER_ROW_HEIGHT, 5U, 0xFFFFFFU, 235U);
            starstruck_renderer2d_round_rect(renderer, cx + 2, ry + 5, 3U,
                STARSTRUCK_EXPLORER_ROW_HEIGHT - 10U, 1U, EXPLORER_ACCENT, 255U);
        }
        if (entry->type == STARSTRUCK_VFS_DIRECTORY)
            draw_folder_icon(renderer, cx + 8, ry + 2);
        else
            draw_file_icon(renderer, cx + 8, ry + 2,
                starstruck_explorer_type_name(entry)[0] == 'T');
        starstruck_renderer2d_text_fit(renderer, cx + 26, ry + 5, entry->name,
            EXPLORER_INK, 1U, (uint32_t)(type_x - cx - 34));
        starstruck_renderer2d_text(renderer, type_x, ry + 5,
            starstruck_explorer_type_name(entry), EXPLORER_MUTED, 1U);
        if (entry->type != STARSTRUCK_VFS_DIRECTORY) {
            used = append_number(text, sizeof(text), 0U, entry->size);
            (void)append_text(text, sizeof(text), used, entry->size == 1U ? " byte" : " bytes");
            starstruck_renderer2d_text(renderer, size_x, ry + 5, text, EXPLORER_MUTED, 1U);
        }
    }
    if (rows == 0U)
        starstruck_renderer2d_text(renderer, cx + 26, y + STARSTRUCK_EXPLORER_ROW_Y + 5,
            "This folder is empty.", EXPLORER_MUTED, 1U);

    /* Status bar: how many items, the last message, and pages if any. */
    starstruck_renderer2d_blend(renderer, cx, status_y - 6, content_width, 1U,
        0x9FC3DCU, 140U);
    used = starstruck_explorer_count_text(view->entry_count, text, sizeof(text));
    starstruck_renderer2d_text(renderer, cx, status_y, text, EXPLORER_MUTED, 1U);
    status_right = width - 8U;
    if (page_count(view) > 1U) {
        size_t page = starstruck_explorer_page_clamp(view->page, view->entry_count);
        layout_pages(view, width, &pages);
        starstruck_renderer2d_text(renderer, x + pages.prev_x, status_y, "Prev",
            page > 0U ? EXPLORER_ACCENT : EXPLORER_DISABLED, 1U);
        starstruck_renderer2d_text(renderer, x + pages.label_x, status_y, pages.label,
            EXPLORER_MUTED, 1U);
        starstruck_renderer2d_text(renderer, x + pages.next_x, status_y, "Next",
            page + 1U < page_count(view) ? EXPLORER_ACCENT : EXPLORER_DISABLED, 1U);
        status_right = (uint32_t)pages.prev_x - 12U;
    }
    if (view->status != 0 && view->status[0] != '\0') {
        int32_t sx = cx + (int32_t)starstruck_renderer2d_text_width(text, 1U) + 16;
        if ((uint32_t)(sx - x) + 20U < status_right)
            starstruck_renderer2d_text_fit(renderer, sx, status_y, view->status,
                view->busy != 0U ? EXPLORER_ACCENT : EXPLORER_INK, 1U,
                status_right - (uint32_t)(sx - x));
    }
    if (view->menu.open != 0U)
        draw_menu(renderer, x, y, &view->menu);
}

static int inside(int32_t x, int32_t y, int32_t left, int32_t top,
                  uint32_t width, uint32_t height)
{
    return x >= left && y >= top && x < left + (int32_t)width &&
        y < top + (int32_t)height;
}

struct starstruck_explorer_hit starstruck_explorer_hit_test(
    const struct starstruck_explorer_view *view,
    uint32_t width, uint32_t height, int32_t x, int32_t y)
{
    struct starstruck_explorer_hit hit = { STARSTRUCK_EXPLORER_HIT_NONE, 0U };
    uint32_t i;
    int32_t status_y = (int32_t)height - 20;

    if (view == 0 || width < STARSTRUCK_EXPLORER_MIN_WIDTH ||
        height < STARSTRUCK_EXPLORER_MIN_HEIGHT || x < 0 || y < 0 ||
        (uint32_t)x >= width || (uint32_t)y >= height)
        return hit;

    if (view->menu.open != 0U) {
        uint8_t items[STARSTRUCK_EXPLORER_MENU_COUNT];
        uint32_t count = starstruck_explorer_menu_items(&view->menu, items);
        int32_t top = view->menu.y + 4;
        if (x >= view->menu.x &&
            x < view->menu.x + (int32_t)STARSTRUCK_EXPLORER_MENU_WIDTH &&
            y >= top && y < top + (int32_t)count * STARSTRUCK_EXPLORER_MENU_ROW) {
            hit.kind = STARSTRUCK_EXPLORER_HIT_MENU;
            hit.index = items[(uint32_t)(y - top) / (uint32_t)STARSTRUCK_EXPLORER_MENU_ROW];
        }
        return hit;
    }

    if (x >= STARSTRUCK_EXPLORER_SIDEBAR_X + 4 &&
        x < STARSTRUCK_EXPLORER_SIDEBAR_X + (int32_t)STARSTRUCK_EXPLORER_SIDEBAR_WIDTH &&
        y >= STARSTRUCK_EXPLORER_PLACE_Y) {
        uint32_t place = (uint32_t)(y - STARSTRUCK_EXPLORER_PLACE_Y) /
            (uint32_t)STARSTRUCK_EXPLORER_PLACE_STEP;
        if (place < place_rows(height) &&
            (place == 0U || starstruck_explorer_place(view, place) != 0)) {
            hit.kind = STARSTRUCK_EXPLORER_HIT_PLACE;
            hit.index = (uint8_t)place;
        }
        return hit;
    }

    for (i = 0U; i < STARSTRUCK_EXPLORER_BUTTON_COUNT; ++i) {
        if (inside(x, y, button_x(i), STARSTRUCK_EXPLORER_TOOLBAR_Y, button_width(i),
                   STARSTRUCK_EXPLORER_BUTTON_HEIGHT)) {
            hit.kind = STARSTRUCK_EXPLORER_HIT_BUTTON;
            hit.index = (uint8_t)i;
            return hit;
        }
    }

    if (y >= status_y - 4 && page_count(view) > 1U) {
        struct page_controls pages;
        layout_pages(view, width, &pages);
        if (inside(x, y, pages.prev_x - 4, status_y - 4,
                   starstruck_renderer2d_text_width("Prev", 1U) + 8U, 18U))
            hit.kind = STARSTRUCK_EXPLORER_HIT_PREVIOUS_PAGE;
        else if (inside(x, y, pages.next_x - 4, status_y - 4,
                        starstruck_renderer2d_text_width("Next", 1U) + 8U, 18U))
            hit.kind = STARSTRUCK_EXPLORER_HIT_NEXT_PAGE;
        return hit;
    }

    if (x >= STARSTRUCK_EXPLORER_CONTENT_X && x < (int32_t)width - 8 &&
        y >= STARSTRUCK_EXPLORER_ROW_Y && y < status_y - 6) {
        uint32_t row = (uint32_t)(y - STARSTRUCK_EXPLORER_ROW_Y) /
            (uint32_t)STARSTRUCK_EXPLORER_ROW_STEP;
        if (row < shown_rows(view)) {
            hit.kind = STARSTRUCK_EXPLORER_HIT_ROW;
            hit.index = (uint8_t)row;
        }
    }
    return hit;
}
