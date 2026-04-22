#ifndef EDITOR_H
#define EDITOR_H

#include <stdbool.h>
#include <stddef.h>

struct UndoItem;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} EdLine;

typedef struct Editor {
    EdLine *lines;
    size_t nlines;
    size_t lines_cap;

    size_t cy, cx;
    bool has_sel;
    size_t sy, sx;

    char *filepath;

    int scroll_line;
    float scroll_x_px;

    struct UndoItem *undo;
    size_t undo_len, undo_cap;
    struct UndoItem *redo;
    size_t redo_len, redo_cap;
} Editor;

void editor_init(Editor *e);
void editor_free(Editor *e);

void editor_reset(Editor *e);
bool editor_load_file(Editor *e, const char *path);
bool editor_save(Editor *e);
const char *editor_get_filepath(const Editor *e);
void editor_set_filepath(Editor *e, const char *path);

void editor_insert_utf8(Editor *e, const char *utf8, size_t nbytes);
void editor_insert_char(Editor *e, char c);
void editor_newline(Editor *e);
void editor_tab(Editor *e);
void editor_backspace(Editor *e);
void editor_delete_forward(Editor *e);

void editor_move_cursor(Editor *e, int dy, int dx_chars, bool extend_sel);
void editor_move_word(Editor *e, int dir, bool extend_sel);
void editor_move_home(Editor *e, bool extend);
void editor_move_end(Editor *e, bool extend);
void editor_move_doc_start(Editor *e, bool extend);
void editor_move_doc_end(Editor *e, bool extend);
void editor_page_vertical(Editor *e, int delta_lines, int visible_lines, bool extend);

void editor_select_all(Editor *e);
void editor_clear_selection(Editor *e);
bool editor_has_selection(const Editor *e);
void editor_sorted_sel(const Editor *e, size_t *y0, size_t *x0, size_t *y1, size_t *x1);

char *editor_get_selection_text(const Editor *e);
void editor_delete_selection(Editor *e);

void editor_cut(Editor *e, void (*set_clipboard)(void *ud, const char *s), void *ud);
void editor_copy(Editor *e, void (*set_clipboard)(void *ud, const char *s), void *ud);
void editor_paste(Editor *e, const char *utf8);

void editor_undo(Editor *e);
void editor_redo(Editor *e);

void editor_set_cursor(Editor *e, size_t y, size_t x, bool extend_sel);
void editor_click_anchor(Editor *e, size_t y, size_t x, bool shift);

#endif
