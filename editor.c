#include "editor.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct UndoItem {
    int kind; /* 0=delete nbytes at y,x | 1=insert t at y,x (t malloc) */
    size_t y, x;
    size_t nbytes;
    char *t;
} UndoItem;

static void ed_line_free(EdLine *L) {
    free(L->data);
    L->data = NULL;
    L->len = L->cap = 0;
}

static void line_reserve(EdLine *L, size_t extra) {
    size_t need = L->len + extra + 1;
    if (need <= L->cap)
        return;
    size_t ncap = L->cap ? L->cap : 32;
    while (ncap < need)
        ncap *= 2;
    L->data = (char *)realloc(L->data, ncap);
    L->cap = ncap;
}

static void line_insert(EdLine *L, size_t pos, const char *s, size_t n) {
    if (pos > L->len)
        pos = L->len;
    line_reserve(L, n);
    memmove(L->data + pos + n, L->data + pos, L->len - pos + 1);
    memcpy(L->data + pos, s, n);
    L->len += n;
}

static void line_delete(EdLine *L, size_t pos, size_t n) {
    if (pos > L->len)
        return;
    if (pos + n > L->len)
        n = L->len - pos;
    memmove(L->data + pos, L->data + pos + n, L->len - (pos + n) + 1);
    L->len -= n;
}

static size_t utf8_dec_len(unsigned char c) {
    if ((c & 0x80u) == 0)
        return 1;
    if ((c & 0xE0u) == 0xC0u)
        return 2;
    if ((c & 0xF0u) == 0xE0u)
        return 3;
    if ((c & 0xF8u) == 0xF0u)
        return 4;
    return 1;
}

static size_t utf8_prev(const char *s, size_t pos) {
    if (pos == 0)
        return 0;
    size_t i = pos - 1;
    while (i > 0 && ((unsigned char)s[i] & 0xC0u) == 0x80u)
        i--;
    return i;
}

static size_t utf8_next(const char *s, size_t len, size_t pos) {
    if (pos >= len)
        return len;
    return pos + utf8_dec_len((unsigned char)s[pos]);
}

static int utf8_decode_fwd(const char *s, size_t len, size_t pos, int *cp, size_t *adv) {
    if (pos >= len)
        return 0;
    unsigned char c0 = (unsigned char)s[pos];
    if (c0 < 0x80u) {
        *cp = c0;
        *adv = 1;
        return 1;
    }
    if ((c0 & 0xE0u) == 0xC0u && pos + 1 < len) {
        *cp = ((int)(c0 & 0x1Fu) << 6) | ((int)(s[pos + 1] & 0x3Fu));
        *adv = 2;
        return 1;
    }
    if ((c0 & 0xF0u) == 0xE0u && pos + 2 < len) {
        *cp = ((int)(c0 & 0x0Fu) << 12) | (((int)(unsigned char)s[pos + 1] & 0x3F) << 6) |
             ((int)(unsigned char)s[pos + 2] & 0x3F);
        *adv = 3;
        return 1;
    }
    if ((c0 & 0xF8u) == 0xF0u && pos + 3 < len) {
        *cp = ((int)(c0 & 0x07u) << 18) | (((int)(unsigned char)s[pos + 1] & 0x3F) << 12) |
             (((int)(unsigned char)s[pos + 2] & 0x3F) << 6) | ((int)(unsigned char)s[pos + 3] & 0x3F);
        *adv = 4;
        return 1;
    }
    *cp = (int)c0;
    *adv = 1;
    return 1;
}

static int is_unicode_word_cp(int cp) {
    if (cp == '_')
        return 1;
    if (cp >= 0 && cp < 128)
        return isalnum(cp) != 0;
    if (cp >= 0x0600 && cp <= 0x06FF)
        return 1;
    if (cp >= 0x0750 && cp <= 0x077F)
        return 1;
    if (cp >= 0x08A0 && cp <= 0x08FF)
        return 1;
    if (cp >= 0xFB50 && cp <= 0xFDFF)
        return 1;
    if (cp >= 0xFE70 && cp <= 0xFEFF)
        return 1;
    if (cp >= 0x0400 && cp <= 0x04FF)
        return 1;
    if (cp >= 0x0590 && cp <= 0x05FF)
        return 1;
    return 0;
}

static void undo_free_item(UndoItem *u) {
    free(u->t);
    u->t = NULL;
}

static void editor_clear_redo(Editor *e) {
    for (size_t i = 0; i < e->redo_len; i++)
        undo_free_item(&e->redo[i]);
    e->redo_len = 0;
}

static void undo_push_noclear(Editor *e, int kind, size_t y, size_t x, size_t nbytes, char *t) {
    if (e->undo_len >= e->undo_cap) {
        size_t ncap = e->undo_cap ? e->undo_cap * 2 : 64;
        UndoItem *nu = (UndoItem *)realloc(e->undo, ncap * sizeof(UndoItem));
        if (!nu)
            return;
        e->undo = nu;
        e->undo_cap = ncap;
    }
    UndoItem *u = &e->undo[e->undo_len++];
    u->kind = kind;
    u->y = y;
    u->x = x;
    u->nbytes = nbytes;
    u->t = t;
}

static void undo_push(Editor *e, int kind, size_t y, size_t x, size_t nbytes, char *t) {
    editor_clear_redo(e);
    undo_push_noclear(e, kind, y, x, nbytes, t);
}

static void redo_push(Editor *e, int kind, size_t y, size_t x, size_t nbytes, char *t) {
    if (e->redo_len >= e->redo_cap) {
        size_t ncap = e->redo_cap ? e->redo_cap * 2 : 64;
        UndoItem *nr = (UndoItem *)realloc(e->redo, ncap * sizeof(UndoItem));
        if (!nr)
            return;
        e->redo = nr;
        e->redo_cap = ncap;
    }
    UndoItem *r = &e->redo[e->redo_len++];
    r->kind = kind;
    r->y = y;
    r->x = x;
    r->nbytes = nbytes;
    r->t = t;
}

static UndoItem undo_pop(Editor *e) {
    UndoItem z = {0};
    if (e->undo_len == 0)
        return z;
    return e->undo[--e->undo_len];
}

static UndoItem redo_pop(Editor *e) {
    UndoItem z = {0};
    if (e->redo_len == 0)
        return z;
    return e->redo[--e->redo_len];
}

void editor_init(Editor *e) {
    memset(e, 0, sizeof(*e));
    e->lines_cap = 8;
    e->lines = (EdLine *)calloc(e->lines_cap, sizeof(EdLine));
    e->nlines = 1;
    line_reserve(&e->lines[0], 1);
    e->lines[0].data[0] = '\0';
    e->lines[0].len = 0;
}

void editor_free(Editor *e) {
    for (size_t i = 0; i < e->nlines; i++)
        ed_line_free(&e->lines[i]);
    free(e->lines);
    for (size_t i = 0; i < e->undo_len; i++)
        undo_free_item(&e->undo[i]);
    free(e->undo);
    for (size_t i = 0; i < e->redo_len; i++)
        undo_free_item(&e->redo[i]);
    free(e->redo);
    free(e->filepath);
    memset(e, 0, sizeof(*e));
}

void editor_reset(Editor *e) {
    char *fp = e->filepath;
    e->filepath = NULL;
    editor_free(e);
    editor_init(e);
    e->filepath = fp;
}

static void editor_ensure_lines(Editor *e, size_t n) {
    if (e->nlines + n <= e->lines_cap)
        return;
    size_t ncap = e->lines_cap;
    while (ncap < e->nlines + n)
        ncap *= 2;
    e->lines = (EdLine *)realloc(e->lines, ncap * sizeof(EdLine));
    memset(e->lines + e->lines_cap, 0, (ncap - e->lines_cap) * sizeof(EdLine));
    e->lines_cap = ncap;
}

static void editor_insert_line_at(Editor *e, size_t idx, const char *s, size_t n) {
    editor_ensure_lines(e, 1);
    memmove(e->lines + idx + 1, e->lines + idx, (e->nlines - idx) * sizeof(EdLine));
    e->nlines++;
    memset(&e->lines[idx], 0, sizeof(EdLine));
    if (n)
        line_insert(&e->lines[idx], 0, s, n);
    else {
        line_reserve(&e->lines[idx], 1);
        e->lines[idx].data[0] = '\0';
        e->lines[idx].len = 0;
    }
}

static void editor_remove_line_at(Editor *e, size_t idx) {
    if (e->nlines <= 1)
        return;
    ed_line_free(&e->lines[idx]);
    memmove(e->lines + idx, e->lines + idx + 1, (e->nlines - idx - 1) * sizeof(EdLine));
    e->nlines--;
}

void editor_sorted_sel(const Editor *e, size_t *y0, size_t *x0, size_t *y1, size_t *x1) {
    if (!e->has_sel) {
        *y0 = e->cy;
        *x0 = e->cx;
        *y1 = e->cy;
        *x1 = e->cx;
        return;
    }
    if (e->sy < e->cy || (e->sy == e->cy && e->sx <= e->cx)) {
        *y0 = e->sy;
        *x0 = e->sx;
        *y1 = e->cy;
        *x1 = e->cx;
    } else {
        *y0 = e->cy;
        *x0 = e->cx;
        *y1 = e->sy;
        *x1 = e->sx;
    }
}

bool editor_has_selection(const Editor *e) {
    if (!e->has_sel)
        return false;
    return e->sy != e->cy || e->sx != e->cx;
}

void editor_clear_selection(Editor *e) {
    e->has_sel = false;
}

void editor_select_all(Editor *e) {
    e->has_sel = true;
    e->sy = 0;
    e->sx = 0;
    e->cy = e->nlines ? e->nlines - 1 : 0;
    e->cx = e->nlines ? e->lines[e->cy].len : 0;
}

char *editor_get_selection_text(const Editor *e) {
    if (!editor_has_selection(e))
        return NULL;
    size_t y0, x0, y1, x1;
    editor_sorted_sel(e, &y0, &x0, &y1, &x1);
    size_t total = 0;
    for (size_t y = y0; y <= y1; y++) {
        size_t a = (y == y0) ? x0 : 0;
        size_t b = (y == y1) ? x1 : e->lines[y].len;
        if (b > a)
            total += b - a;
        if (y < y1)
            total += 1;
    }
    char *out = (char *)malloc(total + 1);
    if (!out)
        return NULL;
    size_t w = 0;
    for (size_t y = y0; y <= y1; y++) {
        size_t a = (y == y0) ? x0 : 0;
        size_t b = (y == y1) ? x1 : e->lines[y].len;
        if (b > a) {
            memcpy(out + w, e->lines[y].data + a, b - a);
            w += b - a;
        }
        if (y < y1)
            out[w++] = '\n';
    }
    out[w] = '\0';
    return out;
}

void editor_delete_selection(Editor *e) {
    if (!editor_has_selection(e))
        return;
    size_t y0, x0, y1, x1;
    editor_sorted_sel(e, &y0, &x0, &y1, &x1);
    char *removed = editor_get_selection_text(e);
    if (y0 == y1) {
        line_delete(&e->lines[y0], x0, x1 - x0);
    } else {
        EdLine *L0 = &e->lines[y0];
        EdLine *L1 = &e->lines[y1];
        size_t tail_len = L1->len - x1;
        char *tail = (char *)malloc(tail_len + 1);
        if (tail) {
            memcpy(tail, L1->data + x1, tail_len + 1);
        }
        line_delete(L0, x0, L0->len - x0);
        if (tail)
            line_insert(L0, L0->len, tail, tail_len);
        free(tail);
        for (size_t y = y1; y > y0; y--)
            editor_remove_line_at(e, y);
    }
    e->cy = y0;
    e->cx = x0;
    e->has_sel = false;
    undo_push(e, 1, y0, x0, 0, removed);
}

static void clamp_cursor(Editor *e) {
    if (e->nlines == 0) {
        editor_ensure_lines(e, 1);
        e->nlines = 1;
        line_reserve(&e->lines[0], 1);
        e->lines[0].data[0] = '\0';
    }
    if (e->cy >= e->nlines)
        e->cy = e->nlines - 1;
    if (e->cx > e->lines[e->cy].len)
        e->cx = e->lines[e->cy].len;
}

void editor_set_cursor(Editor *e, size_t y, size_t x, bool extend_sel) {
    if (!extend_sel && e->has_sel)
        e->has_sel = false;
    if (extend_sel && !e->has_sel) {
        e->has_sel = true;
        e->sy = e->cy;
        e->sx = e->cx;
    }
    if (y >= e->nlines)
        y = e->nlines ? e->nlines - 1 : 0;
    if (x > e->lines[y].len)
        x = e->lines[y].len;
    e->cy = y;
    e->cx = x;
    clamp_cursor(e);
}

void editor_click_anchor(Editor *e, size_t y, size_t x, bool shift) {
    editor_set_cursor(e, y, x, shift);
    if (!shift) {
        e->has_sel = false;
        e->sy = e->cy;
        e->sx = e->cx;
    }
}

void editor_move_cursor(Editor *e, int dy, int dx_chars, bool extend_sel) {
    if (!extend_sel && e->has_sel)
        e->has_sel = false;
    if (extend_sel && !e->has_sel) {
        e->has_sel = true;
        e->sy = e->cy;
        e->sx = e->cx;
    }
    long ny = (long)e->cy + dy;
    if (ny < 0)
        ny = 0;
    if ((size_t)ny >= e->nlines)
        ny = (long)(e->nlines ? e->nlines - 1 : 0);
    e->cy = (size_t)ny;
    EdLine *L = &e->lines[e->cy];
    if (e->cx > L->len)
        e->cx = L->len;
    if (dx_chars < 0) {
        for (int i = 0; i < -dx_chars && e->cx > 0; i++)
            e->cx = utf8_prev(L->data, e->cx);
    } else if (dx_chars > 0) {
        for (int i = 0; i < dx_chars && e->cx < L->len; i++)
            e->cx = utf8_next(L->data, L->len, e->cx);
    }
    clamp_cursor(e);
}

void editor_move_word(Editor *e, int dir, bool extend_sel) {
    if (!extend_sel && e->has_sel)
        e->has_sel = false;
    if (extend_sel && !e->has_sel) {
        e->has_sel = true;
        e->sy = e->cy;
        e->sx = e->cx;
    }
    EdLine *L = &e->lines[e->cy];
    int cp = 0;
    size_t adv = 1;
    if (dir < 0) {
        if (e->cx == 0)
            return;
        size_t pos = utf8_prev(L->data, e->cx);
        utf8_decode_fwd(L->data, L->len, pos, &cp, &adv);
        if (!is_unicode_word_cp(cp)) {
            while (pos > 0) {
                size_t p2 = utf8_prev(L->data, pos);
                utf8_decode_fwd(L->data, L->len, p2, &cp, &adv);
                if (is_unicode_word_cp(cp)) {
                    pos = p2;
                    break;
                }
                pos = p2;
            }
            if (pos == 0) {
                utf8_decode_fwd(L->data, L->len, 0, &cp, &adv);
                if (!is_unicode_word_cp(cp)) {
                    e->cx = 0;
                    return;
                }
            }
        }
        while (pos > 0) {
            size_t p2 = utf8_prev(L->data, pos);
            utf8_decode_fwd(L->data, L->len, p2, &cp, &adv);
            if (!is_unicode_word_cp(cp))
                break;
            pos = p2;
        }
        e->cx = pos;
    } else {
        if (e->cx >= L->len)
            return;
        utf8_decode_fwd(L->data, L->len, e->cx, &cp, &adv);
        if (!is_unicode_word_cp(cp)) {
            size_t pos = e->cx;
            while (pos < L->len) {
                utf8_decode_fwd(L->data, L->len, pos, &cp, &adv);
                if (is_unicode_word_cp(cp))
                    break;
                pos += adv;
            }
            if (pos >= L->len) {
                e->cx = L->len;
                return;
            }
            e->cx = pos;
        }
        while (e->cx < L->len) {
            utf8_decode_fwd(L->data, L->len, e->cx, &cp, &adv);
            if (!is_unicode_word_cp(cp))
                break;
            e->cx += adv;
        }
    }
}

void editor_move_home(Editor *e, bool extend_sel) {
    editor_set_cursor(e, e->cy, 0, extend_sel);
}

void editor_move_end(Editor *e, bool extend_sel) {
    editor_set_cursor(e, e->cy, e->lines[e->cy].len, extend_sel);
}

void editor_move_doc_start(Editor *e, bool extend_sel) {
    editor_set_cursor(e, 0, 0, extend_sel);
}

void editor_move_doc_end(Editor *e, bool extend_sel) {
    size_t y = e->nlines ? e->nlines - 1 : 0;
    editor_set_cursor(e, y, e->lines[y].len, extend_sel);
}

void editor_page_vertical(Editor *e, int delta_lines, int visible_lines, bool extend_sel) {
    if (visible_lines < 1)
        visible_lines = 1;
    long ny = (long)e->cy + (long)delta_lines * (long)visible_lines;
    if (ny < 0)
        ny = 0;
    if ((size_t)ny >= e->nlines)
        ny = (long)(e->nlines - 1);
    editor_set_cursor(e, (size_t)ny, e->cx, extend_sel);
    EdLine *L = &e->lines[e->cy];
    if (e->cx > L->len)
        e->cx = L->len;
}

void editor_insert_char(Editor *e, char c) {
    if (e->has_sel)
        editor_delete_selection(e);
    char buf[1] = {c};
    size_t y = e->cy, x = e->cx;
    line_insert(&e->lines[y], x, buf, 1);
    undo_push(e, 0, y, x, 1, NULL);
    e->cx = x + 1;
    e->has_sel = false;
}

void editor_insert_utf8(Editor *e, const char *utf8, size_t nbytes) {
    if (nbytes == 0)
        return;
    if (e->has_sel)
        editor_delete_selection(e);
    const char *p = utf8;
    const char *end = utf8 + nbytes;
    while (p < end) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        if (!nl) {
            size_t y = e->cy, x = e->cx;
            line_insert(&e->lines[y], x, p, (size_t)(end - p));
            undo_push(e, 0, y, x, (size_t)(end - p), NULL);
            e->cx = x + (size_t)(end - p);
            p = end;
        } else {
            size_t chunk = (size_t)(nl - p);
            size_t y = e->cy, x = e->cx;
            if (chunk) {
                line_insert(&e->lines[y], x, p, chunk);
                undo_push(e, 0, y, x, chunk, NULL);
                e->cx = x + chunk;
            }
            size_t ny = e->cy, nx = e->cx;
            EdLine *L = &e->lines[ny];
            const char *rest = L->data + nx;
            size_t restlen = L->len - nx;
            editor_insert_line_at(e, ny + 1, rest, restlen);
            line_delete(L, nx, L->len - nx);
            undo_push(e, 2, ny, nx, 0, NULL);
            e->cy = ny + 1;
            e->cx = 0;
            p = nl + 1;
        }
    }
    e->has_sel = false;
}

void editor_newline(Editor *e) {
    if (e->has_sel)
        editor_delete_selection(e);
    size_t y = e->cy, x = e->cx;
    EdLine *L = &e->lines[y];
    const char *rest = L->data + x;
    size_t restlen = L->len - x;
    editor_insert_line_at(e, y + 1, rest, restlen);
    line_delete(L, x, L->len - x);
    undo_push(e, 2, y, x, 0, NULL);
    e->cy = y + 1;
    e->cx = 0;
    e->has_sel = false;
}

void editor_tab(Editor *e) {
    const char spaces[] = "    ";
    editor_insert_utf8(e, spaces, 4);
}

void editor_backspace(Editor *e) {
    if (editor_has_selection(e)) {
        editor_delete_selection(e);
        return;
    }
    if (e->cx > 0) {
        EdLine *L = &e->lines[e->cy];
        size_t prev = utf8_prev(L->data, e->cx);
        size_t n = e->cx - prev;
        char *cp = (char *)malloc(n + 1);
        if (cp) {
            memcpy(cp, L->data + prev, n);
            cp[n] = '\0';
        }
        line_delete(L, prev, n);
        undo_push(e, 1, e->cy, prev, 0, cp);
        e->cx = prev;
        return;
    }
    if (e->cy > 0) {
        size_t y = e->cy;
        EdLine *prev = &e->lines[y - 1];
        EdLine *cur = &e->lines[y];
        size_t join_x = prev->len;
        line_insert(prev, prev->len, cur->data, cur->len);
        undo_push(e, 3, y - 1, join_x, 0, NULL);
        editor_remove_line_at(e, y);
        e->cy = y - 1;
        e->cx = join_x;
    }
}

void editor_delete_forward(Editor *e) {
    if (editor_has_selection(e)) {
        editor_delete_selection(e);
        return;
    }
    EdLine *L = &e->lines[e->cy];
    if (e->cx < L->len) {
        size_t nx = utf8_next(L->data, L->len, e->cx);
        size_t n = nx - e->cx;
        char *cp = (char *)malloc(n + 1);
        if (cp) {
            memcpy(cp, L->data + e->cx, n);
            cp[n] = '\0';
        }
        line_delete(L, e->cx, n);
        undo_push(e, 1, e->cy, e->cx, 0, cp);
        return;
    }
    if (e->cy + 1 < e->nlines) {
        size_t y = e->cy;
        EdLine *L0 = &e->lines[y];
        EdLine *L1 = &e->lines[y + 1];
        size_t x = L0->len;
        line_insert(L0, L0->len, L1->data, L1->len);
        undo_push(e, 4, y, x, 0, NULL);
        editor_remove_line_at(e, y + 1);
    }
}

void editor_cut(Editor *e, void (*set_clipboard)(void *ud, const char *s), void *ud) {
    char *t = editor_get_selection_text(e);
    if (!t)
        return;
    if (set_clipboard)
        set_clipboard(ud, t);
    editor_delete_selection(e);
    free(t);
}

void editor_copy(Editor *e, void (*set_clipboard)(void *ud, const char *s), void *ud) {
    char *t = editor_get_selection_text(e);
    if (!t)
        return;
    if (set_clipboard)
        set_clipboard(ud, t);
    free(t);
}

void editor_paste(Editor *e, const char *utf8) {
    if (!utf8)
        return;
    editor_insert_utf8(e, utf8, strlen(utf8));
}

static void apply_insert(Editor *e, size_t y, size_t x, const char *s, size_t n) {
    line_insert(&e->lines[y], x, s, n);
    e->cy = y;
    e->cx = x + n;
}

static void apply_delete_bytes(Editor *e, size_t y, size_t x, size_t n) {
    line_delete(&e->lines[y], x, n);
    e->cy = y;
    e->cx = x;
}

void editor_undo(Editor *e) {
    if (e->undo_len == 0)
        return;
    UndoItem u = undo_pop(e);
    if (u.kind == 0) {
        char *saved = (char *)malloc(u.nbytes + 1);
        if (saved && u.nbytes)
            memcpy(saved, e->lines[u.y].data + u.x, u.nbytes);
        if (saved)
            saved[u.nbytes] = '\0';
        apply_delete_bytes(e, u.y, u.x, u.nbytes);
        redo_push(e, 1, u.y, u.x, 0, saved);
    } else if (u.kind == 1) {
        size_t n = u.t ? strlen(u.t) : 0;
        apply_insert(e, u.y, u.x, u.t, n);
        redo_push(e, 0, u.y, u.x, n, NULL);
        free(u.t);
        u.t = NULL;
    } else if (u.kind == 2) {
        if (u.y + 1 < e->nlines) {
            EdLine *L0 = &e->lines[u.y];
            EdLine *L1 = &e->lines[u.y + 1];
            line_insert(L0, L0->len, L1->data, L1->len);
            editor_remove_line_at(e, u.y + 1);
            e->cy = u.y;
            e->cx = u.x;
            redo_push(e, 2, u.y, u.x, 0, NULL);
        }
    } else if (u.kind == 3) {
        size_t ny = u.y + 1;
        EdLine *prev = &e->lines[u.y];
        const char *tail = prev->data + u.x;
        size_t tail_len = prev->len - u.x;
        editor_insert_line_at(e, ny, tail, tail_len);
        line_delete(prev, u.x, prev->len - u.x);
        e->cy = ny;
        e->cx = 0;
        redo_push(e, 3, u.y, u.x, 0, NULL);
    } else if (u.kind == 4) {
        EdLine *L0 = &e->lines[u.y];
        const char *tail = L0->data + u.x;
        size_t tail_len = L0->len - u.x;
        editor_insert_line_at(e, u.y + 1, tail, tail_len);
        line_delete(L0, u.x, L0->len - u.x);
        e->cy = u.y + 1;
        e->cx = 0;
        redo_push(e, 4, u.y, u.x, 0, NULL);
    }
    e->has_sel = false;
}

void editor_redo(Editor *e) {
    if (e->redo_len == 0)
        return;
    UndoItem r = redo_pop(e);
    if (r.kind == 0) {
        char *saved = (char *)malloc(r.nbytes + 1);
        if (saved && r.nbytes)
            memcpy(saved, e->lines[r.y].data + r.x, r.nbytes);
        if (saved)
            saved[r.nbytes] = '\0';
        apply_delete_bytes(e, r.y, r.x, r.nbytes);
        undo_push_noclear(e, 1, r.y, r.x, 0, saved);
    } else if (r.kind == 1) {
        size_t n = r.t ? strlen(r.t) : 0;
        apply_insert(e, r.y, r.x, r.t, n);
        free(r.t);
        r.t = NULL;
        undo_push_noclear(e, 0, r.y, r.x, n, NULL);
    } else if (r.kind == 2) {
        EdLine *L = &e->lines[r.y];
        const char *rest = L->data + r.x;
        size_t restlen = L->len - r.x;
        editor_insert_line_at(e, r.y + 1, rest, restlen);
        line_delete(L, r.x, L->len - r.x);
        e->cy = r.y + 1;
        e->cx = 0;
        undo_push_noclear(e, 2, r.y, r.x, 0, NULL);
    } else if (r.kind == 3) {
        EdLine *prev = &e->lines[r.y];
        EdLine *cur = &e->lines[r.y + 1];
        size_t join_x = prev->len;
        line_insert(prev, prev->len, cur->data, cur->len);
        editor_remove_line_at(e, r.y + 1);
        e->cy = r.y;
        e->cx = join_x;
        undo_push_noclear(e, 3, r.y, r.x, 0, NULL);
    } else if (r.kind == 4) {
        EdLine *L0 = &e->lines[r.y];
        EdLine *L1 = &e->lines[r.y + 1];
        size_t x = L0->len;
        line_insert(L0, L0->len, L1->data, L1->len);
        editor_remove_line_at(e, r.y + 1);
        e->cy = r.y;
        e->cx = x;
        undo_push_noclear(e, 4, r.y, r.x, 0, NULL);
    }
    e->has_sel = false;
}

const char *editor_get_filepath(const Editor *e) { return e->filepath ? e->filepath : ""; }

void editor_set_filepath(Editor *e, const char *path) {
    free(e->filepath);
    e->filepath = NULL;
    if (path && path[0])
        e->filepath = strdup(path);
}

bool editor_load_file(Editor *e, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) {
        fclose(f);
        return false;
    }
    char *raw = (char *)malloc((size_t)sz + 1);
    if (!raw) {
        fclose(f);
        return false;
    }
    size_t rd = fread(raw, 1, (size_t)sz, f);
    fclose(f);
    raw[rd] = '\0';
    char *norm = (char *)malloc(rd + 2);
    if (!norm) {
        free(raw);
        return false;
    }
    size_t w = 0;
    for (size_t i = 0; i < rd;) {
        if (raw[i] == '\r' && i + 1 < rd && raw[i + 1] == '\n') {
            norm[w++] = '\n';
            i += 2;
        } else if (raw[i] == '\r') {
            norm[w++] = '\n';
            i++;
        } else
            norm[w++] = raw[i++];
    }
    norm[w] = '\0';
    free(raw);

    editor_free(e);
    editor_init(e);
    editor_set_filepath(e, path);

    for (size_t i = 0; i < e->nlines; i++)
        ed_line_free(&e->lines[i]);
    free(e->lines);

    size_t nlines = 1;
    for (size_t i = 0; i < w; i++)
        if (norm[i] == '\n')
            nlines++;
    e->lines = (EdLine *)calloc(nlines, sizeof(EdLine));
    e->lines_cap = nlines;
    e->nlines = 0;
    size_t a = 0;
    for (size_t i = 0; i <= w; i++) {
        if (i == w || norm[i] == '\n') {
            EdLine *ln = &e->lines[e->nlines++];
            if (i > a)
                line_insert(ln, 0, norm + a, i - a);
            else {
                line_reserve(ln, 1);
                ln->data[0] = '\0';
                ln->len = 0;
            }
            a = i + 1;
        }
    }
    free(norm);
    e->undo_len = 0;
    editor_clear_redo(e);
    e->cy = e->cx = 0;
    e->scroll_line = 0;
    e->scroll_x_px = 0;
    e->has_sel = false;
    return true;
}

bool editor_save(Editor *e) {
    if (!e->filepath || !e->filepath[0])
        return false;
    FILE *f = fopen(e->filepath, "wb");
    if (!f)
        return false;
    for (size_t y = 0; y < e->nlines; y++) {
        if (fwrite(e->lines[y].data, 1, e->lines[y].len, f) != e->lines[y].len) {
            fclose(f);
            return false;
        }
        if (y + 1 < e->nlines && fputc('\n', f) == EOF) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return true;
}
