#ifndef STARSTRUCK_X86_64_NOTEPAD_APP_H
#define STARSTRUCK_X86_64_NOTEPAD_APP_H

#include <stdint.h>
#include "renderer2d.h"
#include "vfs.h"

/*
 * Notepad (docs/architecture/builtin-apps.md 2.5): a plain text editor in
 * its own window, opened from the start menu. Text is drawn in the fixed
 * width terminal face, as Windows Notepad uses a fixed width font, so long
 * lines wrap at a whole number of characters.
 *
 * A note is one file in the in-memory file system, so for now it holds at
 * most STARSTRUCK_VFS_CONTENT_CAPACITY characters and is gone after a
 * restart (bigger, saved files wait for persistent storage). The page says
 * so instead of hiding it. Saving is done by the caller (kernel.c), which
 * owns the file system: a key or click that asks for it returns
 * STARSTRUCK_NOTEPAD_ACTION_SAVE, then the caller reports back with
 * starstruck_notepad_saved().
 *
 * Coordinates are relative to the window body (width x height).
 */

#define STARSTRUCK_NOTEPAD_CAPACITY STARSTRUCK_VFS_CONTENT_CAPACITY
#define STARSTRUCK_NOTEPAD_TOOLBAR_Y 8
#define STARSTRUCK_NOTEPAD_BUTTON_HEIGHT 22U
#define STARSTRUCK_NOTEPAD_BUTTON_WIDTH 58U
#define STARSTRUCK_NOTEPAD_TEXT_Y 38
#define STARSTRUCK_NOTEPAD_STATUS_HEIGHT 24U
#define STARSTRUCK_NOTEPAD_TEXT_INSET 8
#define STARSTRUCK_NOTEPAD_LINE_HEIGHT 15U
#define STARSTRUCK_NOTEPAD_MIN_WIDTH 220U
#define STARSTRUCK_NOTEPAD_MIN_HEIGHT 140U

enum starstruck_notepad_action {
    STARSTRUCK_NOTEPAD_ACTION_NONE = 0,
    STARSTRUCK_NOTEPAD_ACTION_REDRAW,
    STARSTRUCK_NOTEPAD_ACTION_SAVE
};

enum starstruck_notepad_status {
    STARSTRUCK_NOTEPAD_STATUS_NONE = 0,
    STARSTRUCK_NOTEPAD_STATUS_SAVED,
    STARSTRUCK_NOTEPAD_STATUS_SAVE_FAILED,
    STARSTRUCK_NOTEPAD_STATUS_FULL,
    STARSTRUCK_NOTEPAD_STATUS_DISCARD_ARMED
};

enum starstruck_notepad_button {
    STARSTRUCK_NOTEPAD_BUTTON_NEW = 0,
    STARSTRUCK_NOTEPAD_BUTTON_SAVE,
    STARSTRUCK_NOTEPAD_BUTTON_COUNT
};

/* Keys that have no character (PS/2 set 1 scancodes, with the E0 prefix). */
enum starstruck_notepad_move {
    STARSTRUCK_NOTEPAD_MOVE_LEFT = 1,
    STARSTRUCK_NOTEPAD_MOVE_RIGHT,
    STARSTRUCK_NOTEPAD_MOVE_UP,
    STARSTRUCK_NOTEPAD_MOVE_DOWN,
    STARSTRUCK_NOTEPAD_MOVE_HOME,
    STARSTRUCK_NOTEPAD_MOVE_END,
    STARSTRUCK_NOTEPAD_MOVE_DOC_START,
    STARSTRUCK_NOTEPAD_MOVE_DOC_END,
    STARSTRUCK_NOTEPAD_DELETE_FORWARD
};

struct starstruck_notepad_state {
    char text[STARSTRUCK_NOTEPAD_CAPACITY + 1U];
    /* Where the note is saved, e.g. "/note1.txt"; empty for a new note. */
    char path[STARSTRUCK_VFS_PATH_CAPACITY];
    uint16_t length;
    uint16_t cursor;
    /* The first wrapped line shown. */
    uint16_t top_line;
    uint8_t dirty;
    uint8_t status;
};

void starstruck_notepad_init(struct starstruck_notepad_state *pad);

/* Load a file's text (length bytes) as the note at `path`. */
int starstruck_notepad_load(struct starstruck_notepad_state *pad,
                            const char *path, const char *text, uint32_t length);

/* A typed character: printable ASCII, '\n', '\b' or '\t'. */
uint32_t starstruck_notepad_type(struct starstruck_notepad_state *pad,
                                 uint32_t width, uint32_t height, char c);

/* A movement key (enum starstruck_notepad_move). */
uint32_t starstruck_notepad_move(struct starstruck_notepad_state *pad,
                                 uint32_t width, uint32_t height, uint32_t move);

/* The New button or Ctrl+N: a blank note (asks twice over unsaved text). */
uint32_t starstruck_notepad_new(struct starstruck_notepad_state *pad);

/* The caller saved the note at `path` (ok != 0) or could not. */
void starstruck_notepad_saved(struct starstruck_notepad_state *pad,
                              const char *path, int ok);

/* A left click at (x, y) in the body. */
uint32_t starstruck_notepad_click(struct starstruck_notepad_state *pad,
                                  uint32_t width, uint32_t height,
                                  int32_t x, int32_t y);

/* Characters per wrapped line and lines that fit; 0 when too small. */
uint32_t starstruck_notepad_columns(uint32_t width);
uint32_t starstruck_notepad_rows(uint32_t height);

/* Wrapped line and column of the cursor. */
void starstruck_notepad_cursor_position(const struct starstruck_notepad_state *pad,
                                        uint32_t columns, uint32_t *line,
                                        uint32_t *column);

int starstruck_notepad_button_rect(uint32_t width, uint32_t height, uint32_t button,
                                   int32_t *x, int32_t *y, uint32_t *button_width);

/*
 * Whether saved notes are kept after a restart (a user data disk is in use
 * and saving works). The "Saved." message says so; off by default.
 */
void starstruck_notepad_set_keeps_after_restart(int keeps);

/*
 * Live mode (started from the live disc): saved notes stay in the RAM
 * folder only and are gone at shut down; the "Saved" message says so.
 * Off by default.
 */
void starstruck_notepad_set_live_mode(int live);

/* The status message shown after a save, for the mode set above. */
const char *starstruck_notepad_saved_message(void);

void starstruck_notepad_draw(struct starstruck_renderer2d *renderer,
                             int32_t x, int32_t y, uint32_t width, uint32_t height,
                             const struct starstruck_notepad_state *pad);

#endif
