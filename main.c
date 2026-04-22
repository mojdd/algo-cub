#include <glad/glad.h>
#include <GLFW/glfw3.h>

#include "editor.h"
#include "terminal.h"
#include "text_gl.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Editor g_ed;
static FontGL *g_font = NULL;
static GLFWwindow *g_win = NULL;

static float g_caret_phase = 0.0f;
static int g_help = 0;
static int g_drag = 0;
static double g_last_click_t = 0;
static double g_last_mx = 0, g_last_my = 0;

static TermPane *g_term = NULL;
static int g_term_visible = 0;
static bool g_dbg_term_fullscreen = false;
static int g_term_focus = 0;
static char g_term_in[4096];
static size_t g_term_in_len = 0;
static int g_term_scroll = 0;
/* After non-empty shell submit: send double Ctrl+C at this time if still alive (see render_frame). */
static double g_term_auto_interrupt_at = 0.0;
static int g_term_ctrl_c_suppress_char;
/* DEBUG: physical D sent in key_callback; drop paired char so terminal input does not duplicate. */
static int g_dbg_phys_d_suppress_char;

static TermPane *g_dbg_term = NULL;
static size_t g_dbg_term_pos = 0;

static float g_font_px = 17.0f;

static const float PAD = 10.0f;
static const float GUTTER_RPAD = 6.0f;

/* 0 = Normal, 1 = Insert, 2 = Debug */
static int g_edit_mode = 1;

static char g_status_msg[1024] = "";

static float line_number_gutter_w(void) {
    if (g_edit_mode == 2)
        return 0.0f;
    int last = g_ed.nlines > 0 ? (int)g_ed.nlines : 1;
    char buf[20];
    int n = snprintf(buf, sizeof buf, "%d", last);
    if (n < 1)
        n = 1;
    return font_text_width(g_font, buf, (size_t)n) + GUTTER_RPAD + 8.0f;
}

static float editor_text_x0(void) {
    return PAD + line_number_gutter_w();
}

static float editor_clip_bottom(int win_h) {
    float sh = g_font ? font_line_height(g_font) + 12.0f : 24.0f;
    if (!g_term_visible)
        return (float)win_h - sh;
    float th = (float)win_h * 0.32f;
    if (th < 140.0f)
        th = 140.0f;
    if (th > (float)win_h - PAD - 90.0f)
        th = (float)win_h - PAD - 90.0f;
    return (float)win_h - th - sh;
}

static void term_submit_line(void) {
    if (!g_term || !term_is_alive(g_term))
        return;
    size_t tin = g_term_in_len;
    char logpre[4200];
    int el = snprintf(logpre, sizeof logpre, "> %.*s\r\n", (int)g_term_in_len, g_term_in);
    if (el > 0)
        term_append_log(g_term, logpre, (size_t)el);
#if defined(_WIN32)
    if (g_term_in_len)
        term_send_bytes(g_term, g_term_in, g_term_in_len);
    term_send_bytes(g_term, "\r\n", 2);
#else
    if (g_term_in_len)
        term_send_bytes(g_term, g_term_in, g_term_in_len);
    term_send_bytes(g_term, "\n", 1);
#endif
    g_term_in_len = 0;
    g_term_in[0] = '\0';
    g_term_scroll = 0;
    if (tin > 0)
        g_term_auto_interrupt_at = glfwGetTime() + 1.0;
    else
        g_term_auto_interrupt_at = 0.0;
}

static void integrated_term_close_kill(void) {
    if (!g_term)
        return;
    if (term_is_alive(g_term))
        term_stop(g_term);
    term_clear_output(g_term);
    g_term_in_len = 0;
    g_term_in[0] = '\0';
    g_term_scroll = 0;
    g_term_visible = 0;
    g_term_focus = 0;
    g_term_auto_interrupt_at = 0.0;
    g_term_ctrl_c_suppress_char = 0;
    g_dbg_phys_d_suppress_char = 0;
}

static void term_send_interrupt_burst(TermPane *t) {
    static const char etx2[] = "\x03\x03";
    if (!t || !term_is_alive(t))
        return;
    term_send_bytes(t, etx2, sizeof(etx2) - 1);
}

static void draw_terminal_panel(TermPane *tp, int scroll_lines, const char *prompt_in, size_t prompt_len, int win_w, int win_h, float split_y, bool show_input) {
    if (!tp) return;
    float sh = g_font ? font_line_height(g_font) + 12.0f : 24.0f;
    float bot_y = (float)win_h - (show_input ? sh : 0.0f);
    font_draw_filled_rect(g_font, 0.0f, split_y, (float)win_w, bot_y, 0.06f, 0.06f, 0.08f, 1.0f);
    font_draw_filled_rect(g_font, 0.0f, split_y, (float)win_w, split_y + 2.0f, 0.25f, 0.45f, 0.55f, 1.0f);
    const char *s = term_get_output(tp);
    size_t len = term_get_output_len(tp);
    float lh = font_line_height(g_font);
    float y0 = split_y + 8.0f;
    float in_h = show_input ? lh * 1.4f : 0.0f;
    float maxh = (float)win_h - y0 - in_h - 10.0f;
    if (maxh < lh * 2.0f)
        maxh = lh * 2.0f;
    int max_lines = (int)(maxh / lh);
    if (max_lines < 1)
        max_lines = 1;
    int skip = scroll_lines;
    if (skip < 0)
        skip = 0;
    size_t line_start = 0;
    if (len > 0) {
        size_t i = len;
        int cnt = 0;
        while (i > 0) {
            i--;
            if (s[i] == '\n') {
                cnt++;
                if (cnt >= max_lines + skip) {
                    line_start = i + 1;
                    break;
                }
            }
        }
    }
    float y = y0;
    for (size_t i = line_start; i <= len && y + lh <= y0 + maxh;) {
        const char *nl = (const char *)memchr(s + i, '\n', len - i);
        size_t chunk = nl ? (size_t)(nl - (s + i)) : len - i;
        if (y + lh > y0 + maxh)
            break;
        font_draw_text(g_font, s + i, chunk, PAD, y, NULL);
        y += lh;
        if (!nl)
            break;
        i = (size_t)(nl - s) + 1;
    }
    float in_y = 0.0f;
    if (show_input) {
        char prompt[4600];
        snprintf(prompt, sizeof prompt, "> %.*s", (int)prompt_len, prompt_in);
        in_y = (float)win_h - in_h - 6.0f;
        font_draw_text(g_font, prompt, (size_t)strlen(prompt), PAD, in_y, NULL);
    }
    /* Only draw terminal caret when terminal is focused (avoids two carets with editor) */
    if (show_input && g_term_focus) {
        char prompt[4600];
        snprintf(prompt, sizeof prompt, "> %.*s", (int)prompt_len, prompt_in);
        float cx = PAD + font_text_width(g_font, prompt, strlen(prompt));
        float blink = fmodf(g_caret_phase, 1.0f) > 0.45f ? 1.0f : 0.0f;
        font_draw_caret(g_font, cx, in_y, lh, blink);
    }
    (void)win_w;
}

static void term_in_back(void) {
    if (g_term_in_len == 0)
        return;
    size_t p = g_term_in_len;
    while (p > 0 && ((unsigned char)g_term_in[p - 1] & 0xC0u) == 0x80u)
        p--;
    if (p > 0)
        p--;
    g_term_in_len = p;
    g_term_in[g_term_in_len] = '\0';
}

static void term_in_append(const char *u8, size_t n) {
    if (n == 0)
        return;
    if (g_term_in_len + n >= sizeof(g_term_in) - 1)
        return;
    memcpy(g_term_in + g_term_in_len, u8, n);
    g_term_in_len += n;
    g_term_in[g_term_in_len] = '\0';
}

static void clipboard_cb(void *ud, const char *s) {
    (void)ud;
    if (g_win && s)
        glfwSetClipboardString(g_win, s);
}

static int g_j_pending = 0;
static double g_last_j_time = 0.0;

static const char *pick_font_path(void) {
    const char *e = getenv("CUB_FONT");
    if (e && e[0])
        return e;
#if defined(_WIN32)
    /* Prefer fonts with real Arabic script glyphs (not emoji-only fonts). */
    static const char *win_fonts[] = {
        "C:/Windows/Fonts/arialuni.ttf",
        "C:/Windows/Fonts/ARIALUNI.TTF",
        "C:/Windows/Fonts/segoeui.ttf",
        "C:/Windows/Fonts/seguihis.ttf",
        "C:/Windows/Fonts/tahoma.ttf",
        "C:/Windows/Fonts/tahomabd.ttf",
        "C:/Windows/Fonts/tradbdo.ttf",
        "C:/Windows/Fonts/simpbdo.ttf",
        "C:/Windows/Fonts/arabtype.ttf",
        "C:/Windows/Fonts/arial.ttf",
        "C:/Windows/Fonts/msyh.ttc",
        "C:/Windows/Fonts/calibri.ttf",
        "C:/Windows/Fonts/seguiemj.ttf",
        "C:/Windows/Fonts/consola.ttf",
        "C:/Windows/Fonts/cour.ttf",
    };
    for (size_t i = 0; i < sizeof(win_fonts) / sizeof(win_fonts[0]); i++) {
        FILE *t = fopen(win_fonts[i], "rb");
        if (t) {
            fclose(t);
            return win_fonts[i];
        }
    }
    return "C:/Windows/Fonts/arial.ttf";
#else
    static const char *candidates[] = {
        "/usr/share/fonts/truetype/noto/NotoNaskhArabic-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSansArabic-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        "/System/Library/Fonts/Menlo.ttc",
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        FILE *f = fopen(candidates[i], "rb");
        if (f) {
            fclose(f);
            return candidates[i];
        }
    }
    return "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf";
#endif
}

static void win_title_update(void) {
    char buf[512];
    const char *p = editor_get_filepath(&g_ed);
    const char *mstr = (g_edit_mode == 0) ? "[NORMAL] " : (g_edit_mode == 1) ? "[INSERT] " : "[DEBUG] ";
    if (!p || !p[0])
        snprintf(buf, sizeof buf, "cub - %sUntitled", mstr);
    else
        snprintf(buf, sizeof buf, "cub - %s%s", mstr, p);
    glfwSetWindowTitle(g_win, buf);
}

static void clamp_scroll(int win_w, int win_h) {
    (void)win_w;
    float clip = editor_clip_bottom(win_h);
    float lh = font_line_height(g_font);
    int vis = (int)((clip - PAD) / lh) - 1;
    if (vis < 1)
        vis = 1;
    if ((int)g_ed.cy < g_ed.scroll_line)
        g_ed.scroll_line = (int)g_ed.cy;
    if ((int)g_ed.cy >= g_ed.scroll_line + vis)
        g_ed.scroll_line = (int)g_ed.cy - vis + 1;
    if (g_ed.scroll_line < 0)
        g_ed.scroll_line = 0;
    int maxs = (int)g_ed.nlines - vis;
    if (maxs < 0)
        maxs = 0;
    if (g_ed.scroll_line > maxs)
        g_ed.scroll_line = maxs;

    if (g_edit_mode == 2) {
        g_ed.scroll_x_px = 0;
        return;
    }

    float tx0 = editor_text_x0();
    const char *L = g_ed.lines[g_ed.cy].data;
    size_t linelen = g_ed.lines[g_ed.cy].len;
    float cxp = tx0 + font_caret_x_at_byte(g_font, L, linelen, g_ed.cx) - g_ed.scroll_x_px;
    if (cxp < tx0 + 4.0f)
        g_ed.scroll_x_px += cxp - (tx0 + 4.0f);
    if (cxp > clip - PAD - 24.0f)
        g_ed.scroll_x_px += cxp - (clip - PAD - 24.0f);
    if (g_ed.scroll_x_px < 0)
        g_ed.scroll_x_px = 0;
}

static void draw_selection_layer(int win_w, int win_h) {
    if (!editor_has_selection(&g_ed))
        return;
    float lh = font_line_height(g_font);
    size_t y0, x0, y1, x1;
    editor_sorted_sel(&g_ed, &y0, &x0, &y1, &x1);
    float y_off = PAD;
    float tx0 = editor_text_x0();
    
    if (g_edit_mode == 2) {
        float maxw = (float)win_w - tx0 - PAD;
        if (maxw < 100.0f) maxw = 100.0f;
        float current_y = PAD;
        for (size_t y = (size_t)g_ed.scroll_line; y <= y1 && current_y < editor_clip_bottom(win_h) - lh; y++) {
            const char *L = g_ed.lines[y].data;
            size_t len = g_ed.lines[y].len;
            
            bool draw_this_line = (y >= y0);
            size_t a = (y == y0) ? x0 : 0;
            size_t b = (y == y1) ? x1 : len;
            
            float cx = tx0;
            float cy = current_y;
            size_t i = 0;
            
            while (i < len) {
                size_t seg_start = i;
                while (i < len && L[i] != '\x1b') i++;
                if (i > seg_start) {
                    size_t j = seg_start;
                    while (j < i) {
                        size_t clen = 1;
                        unsigned char c0 = (unsigned char)L[j];
                        if (c0 >= 0xF0u && j + 3 < i) clen = 4;
                        else if (c0 >= 0xE0u && j + 2 < i) clen = 3;
                        else if (c0 >= 0xC0u && j + 1 < i) clen = 2;
                        
                        float cw = font_text_width(g_font, L + j, clen);
                        if (cx + cw > tx0 + maxw && cx > tx0) {
                            cy += lh;
                            cx = tx0;
                        }
                        if (draw_this_line && j >= a && j < b) {
                            font_draw_filled_rect(g_font, cx, cy, cx + cw, cy + lh, 0.15f, 0.35f, 0.55f, 0.45f);
                        }
                        cx += cw;
                        j += clen;
                    }
                }
                if (i < len && L[i] == '\x1b') {
                    i++;
                    if (i < len && L[i] == '[') {
                        i++;
                        while (i < len && L[i] != 'm') i++;
                        if (i < len) i++;
                    }
                }
            }
            if (draw_this_line && y < y1 && b == len) {
                 float sp = font_text_width(g_font, " ", 1);
                 font_draw_filled_rect(g_font, cx, cy, cx + sp, cy + lh, 0.15f, 0.35f, 0.55f, 0.45f);
            }
            current_y = cy + lh;
        }
    } else {
        for (size_t y = y0; y <= y1; y++) {
            if (y < (size_t)g_ed.scroll_line)
                continue;
            int row = (int)y - g_ed.scroll_line;
            float line_y = y_off + (float)row * lh;
            if (line_y > editor_clip_bottom(win_h) - lh)
                break;
                
            const char *L = g_ed.lines[y].data;
            size_t len = g_ed.lines[y].len;
            size_t a = (y == y0) ? x0 : 0;
            size_t b = (y == y1) ? x1 : len;
            
            if (a >= b && !(y < y1 && b == len)) continue;

            float x_left = tx0 + font_caret_x_at_byte(g_font, L, len, a) - g_ed.scroll_x_px;
            float x_right = tx0 + font_caret_x_at_byte(g_font, L, len, b) - g_ed.scroll_x_px;
            if (x_right < x_left) {
                float t = x_left;
                x_left = x_right;
                x_right = t;
            }
            if (x_right > x_left) {
                font_draw_filled_rect(g_font, x_left, line_y, x_right, line_y + lh, 0.15f, 0.35f, 0.55f, 0.45f);
            }
            if (y < y1 && b == len) {
                float sp = font_text_width(g_font, " ", 1);
                font_draw_filled_rect(g_font, x_right, line_y, x_right + sp, line_y + lh, 0.15f, 0.35f, 0.55f, 0.45f);
            }
        }
    }
    (void)win_w;
}

static void draw_editor_gutter_bg(int win_h) {
    if (g_edit_mode == 2)
        return;
    float y0 = PAD;
    float clipb = editor_clip_bottom(win_h);
    float gw = line_number_gutter_w();
    font_draw_filled_rect(g_font, 0.0f, y0, PAD + gw - 2.0f, clipb, 0.07f, 0.07f, 0.09f, 1.0f);
}

/* Map ANSI SGR code to RGB tint */
static void ansi_to_rgb(int code, float *r, float *g, float *b) {
    switch (code) {
    case 0: case 37: case 97: *r = 0.93f; *g = 0.93f; *b = 0.93f; break; /* white/reset */
    case 30: case 90:         *r = 0.50f; *g = 0.50f; *b = 0.50f; break; /* gray */
    case 31: case 91:         *r = 0.90f; *g = 0.30f; *b = 0.30f; break; /* red */
    case 32: case 92:         *r = 0.40f; *g = 0.80f; *b = 0.40f; break; /* green */
    case 33: case 93:         *r = 0.90f; *g = 0.80f; *b = 0.30f; break; /* yellow */
    case 34: case 94:         *r = 0.40f; *g = 0.60f; *b = 0.90f; break; /* blue */
    case 35: case 95:         *r = 0.75f; *g = 0.45f; *b = 0.85f; break; /* magenta */
    case 36: case 96:         *r = 0.40f; *g = 0.85f; *b = 0.85f; break; /* cyan */
    default:                  *r = 0.93f; *g = 0.93f; *b = 0.93f; break;
    }
}

/* Draw a single line with ANSI escape codes parsed into colored segments.
 * Wraps text at maxw pixels. Returns number of visual rows used. */
static int draw_ansi_line(const char *s, size_t n, float x0, float y, float maxw, float lh) {
    float x = x0;
    int vrows = 1;
    size_t i = 0;
    while (i < n) {
        /* Find next ESC or end of string */
        size_t seg_start = i;
        while (i < n && s[i] != '\x1b')
            i++;
        /* Draw text segment before the escape, character by character for wrap */
        if (i > seg_start) {
            size_t j = seg_start;
            while (j < i) {
                /* find one UTF-8 char */
                size_t clen = 1;
                unsigned char c0 = (unsigned char)s[j];
                if (c0 >= 0xF0u && j + 3 < i) clen = 4;
                else if (c0 >= 0xE0u && j + 2 < i) clen = 3;
                else if (c0 >= 0xC0u && j + 1 < i) clen = 2;
                float cw = font_text_width(g_font, s + j, clen);
                if (x + cw > x0 + maxw && x > x0) {
                    /* wrap to next visual row */
                    y += lh;
                    x = x0;
                    vrows++;
                }
                font_draw_text(g_font, s + j, clen, x, y, NULL);
                x += cw;
                j += clen;
            }
        }
        /* Parse escape sequence */
        if (i < n && s[i] == '\x1b') {
            i++;
            if (i < n && s[i] == '[') {
                i++;
                int code = 0;
                while (i < n && s[i] != 'm') {
                    if (s[i] >= '0' && s[i] <= '9') {
                        code = code * 10 + (s[i] - '0');
                    } else if (s[i] == ';') {
                        float r, g, b;
                        ansi_to_rgb(code, &r, &g, &b);
                        font_set_tint(g_font, r, g, b, 1.0f);
                        code = 0;
                    }
                    i++;
                }
                if (i < n && s[i] == 'm')
                    i++;
                float r, g, b;
                ansi_to_rgb(code, &r, &g, &b);
                font_set_tint(g_font, r, g, b, 1.0f);
            }
        }
    }
    font_set_tint(g_font, 0.93f, 0.93f, 0.93f, 1.0f);
    return vrows;
}

static void draw_text_buffer(int win_w, int win_h) {
    float lh = font_line_height(g_font);
    float y0 = PAD;
    float clipb = editor_clip_bottom(win_h);
    float gw = line_number_gutter_w();
    float tx0 = editor_text_x0();
    int vis = (int)ceilf((clipb - y0) / lh) + 1;
    if (vis < 1)
        vis = 1;
    if (g_edit_mode == 2) {
        size_t target_cy = g_ed.cy;
        if (target_cy > 0 && g_ed.lines[target_cy].len == 0) {
            target_cy--;
        }
        float maxw = (float)win_w - tx0 - PAD;
        if (maxw < 100.0f) maxw = 100.0f;
        float y = y0;
        for (size_t li = (size_t)g_ed.scroll_line; li < g_ed.nlines && y < clipb - lh; li++) {
            const char *s = g_ed.lines[li].data;
            size_t n = g_ed.lines[li].len;
            /* Debug mode displays no line numbers */
            int vrows = draw_ansi_line(s, n, tx0, y, maxw, lh);
            
            if (li == target_cy) {
                float cx = tx0;
                for(size_t i=0; i<n; ) {
                    if (s[i] == '\033') {
                        while(i < n && s[i] != 'm') i++;
                        i++;
                        continue;
                    }
                    size_t next_i = i + 1;
                    while(next_i < n && s[next_i] != '\033') next_i++;
                    cx += font_text_width(g_font, s + i, next_i - i);
                    i = next_i;
                }
                font_set_tint(g_font, 1.0f, 0.0f, 0.0f, 1.0f);
                font_draw_text(g_font, " -->", 4, cx, y + lh * (vrows - 1), NULL);
                font_set_tint(g_font, 1.0f, 1.0f, 1.0f, 1.0f);
            }
            
            y += lh * (float)vrows;
        }
    } else {
        for (int r = 0; r < vis; r++) {
            int li = g_ed.scroll_line + r;
            if (li < 0 || (size_t)li >= g_ed.nlines)
                continue;
            const char *s = g_ed.lines[li].data;
            size_t n = g_ed.lines[li].len;
            float y = y0 + (float)r * lh;
            if (y > clipb - lh)
                break;
            char nb[16];
            int nn = snprintf(nb, sizeof nb, "%d", li + 1);
            if (nn > 0) {
                float nw = font_text_width(g_font, nb, (size_t)nn);
                font_draw_text(g_font, nb, (size_t)nn, PAD + gw - nw - GUTTER_RPAD, y, NULL);
            }
            font_draw_text(g_font, s, n, tx0 - g_ed.scroll_x_px, y, NULL);
        }
    }
    (void)win_w;
}

static void draw_caret(int win_h) {
    if (g_edit_mode == 2)
        return;
    if (g_term_visible && g_term_focus)
        return;
    float lh = font_line_height(g_font);
    float y0 = PAD;
    int row = (int)g_ed.cy - g_ed.scroll_line;
    float line_y = y0 + (float)row * lh;
    if (line_y < y0 || line_y > editor_clip_bottom(win_h) - lh)
        return;
    const char *L = g_ed.lines[g_ed.cy].data;
    size_t llen = g_ed.lines[g_ed.cy].len;
    float cx = editor_text_x0() + font_caret_x_at_byte(g_font, L, llen, g_ed.cx) - g_ed.scroll_x_px;
    float blink = fmodf(g_caret_phase, 1.0f);
    font_draw_caret(g_font, cx, line_y, lh, blink > 0.45f ? 1.0f : 0.0f);
}

static void draw_help_overlay(int win_w, int win_h) {
    if (!g_help)
        return;
    font_draw_filled_rect(g_font, 40, 50, (float)win_w - 40, (float)win_h - 50, 0.08f, 0.08f, 0.1f, 0.92f);
    const char *lines[] = {
        "F1: hide help",
        "Ctrl+S: save | Ctrl+N: new | drag a file to open",
        "Ctrl+Z / Ctrl+Y: undo / redo",
        "Ctrl+C / Ctrl+X / Ctrl+V: copy / cut / paste",
        "Ctrl+A: select all | Ctrl+Left/Right: word",
        "Home/End: line | Ctrl+Home/End: document",
        "Shift+arrows: extend selection | double-click: word",
        "Ctrl+J: show terminal | Ctrl+J again: hide and kill shell | Esc: unfocus terminal / editor",
        "Ctrl+Plus / Ctrl+Minus: zoom (also numpad +/-)",
        "F12: toggle Normal / Insert | Normal: a=append after, d=insert here | Insert: jj or Esc -> Normal",
        "DEBUG (.exe): Alt without Ctrl = tok step (n); terminal focused: Right Alt = double Ctrl+C",
        "Terminal: after a non-empty line, auto double-break after 1s if process still running",
    };
    float y = 60;
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
        font_draw_text(g_font, lines[i], strlen(lines[i]), 55, y, NULL);
        y += font_line_height(g_font);
    }
}

static void draw_status_bar(int win_w, int win_h) {
    if (!g_font) return;
    float lh = font_line_height(g_font);
    float sh = lh + 12.0f;
    float y = (float)win_h - sh;
    font_draw_filled_rect(g_font, 0.0f, y, (float)win_w, (float)win_h, 0.12f, 0.20f, 0.28f, 1.0f);
    const char *mstr = (g_edit_mode == 0) ? "NORMAL" : (g_edit_mode == 1) ? "INSERT" : "DEBUG";
    snprintf(g_status_msg, sizeof(g_status_msg), "[%s] File: %s", mstr, g_ed.filepath[0] ? g_ed.filepath : "None");
    font_draw_text(g_font, g_status_msg, strlen(g_status_msg), 15.0f, y + 6.0f, NULL);
}

static void render_frame(int win_w, int win_h) {
    glViewport(0, 0, win_w, win_h);
    glClearColor(0.09f, 0.09f, 0.1f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    font_resize(g_font, win_w, win_h);
    if (g_term_visible && g_term) {
        term_poll(g_term);
        if (g_term_auto_interrupt_at > 0.0 && glfwGetTime() >= g_term_auto_interrupt_at && term_is_alive(g_term)) {
            term_send_interrupt_burst(g_term);
            g_term_auto_interrupt_at = 0.0;
        }
    }
    if (g_dbg_term_fullscreen && g_edit_mode == 2 && g_dbg_term) {
        // Draw the debugger trace terminal taking up the full screen
        draw_terminal_panel(g_dbg_term, 0, NULL, 0, win_w, win_h, 0.0f, false);
    } else {
        draw_editor_gutter_bg(win_h);
        draw_selection_layer(win_w, win_h);
        draw_text_buffer(win_w, win_h);
        draw_caret(win_h);
    }
    if (g_term_visible && g_term && !g_dbg_term_fullscreen)
        draw_terminal_panel(g_term, g_term_scroll, g_term_in, g_term_in_len, win_w, win_h, editor_clip_bottom(win_h), true);
    draw_help_overlay(win_w, win_h);
    draw_status_bar(win_w, win_h);
    font_flush(g_font);
}

static void mouse_to_caret(double mx, double my, bool shift, size_t *oy, size_t *ox) {
    int win_w, win_h;
    glfwGetFramebufferSize(g_win, &win_w, &win_h);
    float lh = font_line_height(g_font);
    float y0 = PAD;
    float tx0 = editor_text_x0();
    
    float local_x = (float)mx - tx0 + g_ed.scroll_x_px;
    if (local_x < 0) local_x = 0;
    
    int line = (int)floorf((float)(my - y0) / lh) + g_ed.scroll_line;
    if (line < 0) line = 0;
    
    if (g_edit_mode == 2) {
        float maxw = (float)win_w - tx0 - PAD;
        if (maxw < 100.0f) maxw = 100.0f;
        
        int logical_line = g_ed.scroll_line;
        float current_y = y0;
        while (logical_line < (int)g_ed.nlines) {
            const char *L = g_ed.lines[logical_line].data;
            size_t len = g_ed.lines[logical_line].len;
            
            float cx = tx0;
            int vrows = 1;
            size_t i = 0;
            
            size_t best_byte = len;
            float min_dist = 99999.0f;
            
            while (i < len) {
                float dist = fabsf((float)mx - cx);
                if (dist < min_dist) {
                    min_dist = dist;
                    best_byte = i;
                }
                
                size_t seg_start = i;
                while (i < len && L[i] != '\x1b') i++;
                
                if (i > seg_start) {
                    size_t j = seg_start;
                    while (j < i) {
                        size_t clen = 1;
                        unsigned char c0 = (unsigned char)L[j];
                        if (c0 >= 0xF0u && j + 3 < i) clen = 4;
                        else if (c0 >= 0xE0u && j + 2 < i) clen = 3;
                        else if (c0 >= 0xC0u && j + 1 < i) clen = 2;
                        
                        float cw = font_text_width(g_font, L + j, clen);
                        if (cx + cw > tx0 + maxw && cx > tx0) {
                            vrows++;
                            cx = tx0;
                        }
                        
                        float d2 = fabsf((float)mx - (cx + cw/2.0f));
                        if (d2 < min_dist) {
                            min_dist = d2;
                            best_byte = j + clen;
                        }
                        
                        cx += cw;
                        j += clen;
                    }
                }
                if (i < len && L[i] == '\x1b') {
                    i++;
                    if (i < len && L[i] == '[') {
                        i++;
                        while (i < len && L[i] != 'm') i++;
                        if (i < len) i++;
                    }
                }
            }
            float dist_end = fabsf((float)mx - cx);
            if (dist_end < min_dist)
                best_byte = len;
            
            if ((float)(my) < current_y + (float)vrows * lh) {
                *oy = (size_t)logical_line;
                *ox = best_byte;
                return;
            }
            
            current_y += (float)vrows * lh;
            logical_line++;
        }
        *oy = g_ed.nlines ? g_ed.nlines - 1 : 0;
        *ox = g_ed.nlines ? g_ed.lines[*oy].len : 0;
        return;
    }
    
    if ((size_t)line >= g_ed.nlines)
        line = (int)(g_ed.nlines ? g_ed.nlines - 1 : 0);
    const char *L = g_ed.lines[line].data;
    size_t len = g_ed.lines[line].len;
    size_t bx = font_hit_byte(g_font, L, len, local_x);
    *oy = (size_t)line;
    *ox = bx;
    (void)shift;
}

/* Physical key position (e.g. US D) for layouts where GLFW key is a different letter. */
static int cub_scancode_matches_key(int scancode, int ref_sc) {
    if (scancode == ref_sc)
        return 1;
    if ((scancode & 0xFF) == (ref_sc & 0xFF))
        return 1;
    return 0;
}

static int cub_key_phys(int key, int scancode, int glfw_key) {
    if (key == glfw_key)
        return 1;
    int ref = 0;
    switch (glfw_key) {
    case GLFW_KEY_D:
        ref = 32;
        break;
    default:
        return 0;
    }
    return cub_scancode_matches_key(scancode, ref);
}

static void char_callback(GLFWwindow *w, unsigned int codepoint) {
    (void)w;
    if (g_help)
        return;

    if (g_edit_mode == 1 && codepoint == 'j') {
        double now = glfwGetTime();
        if (g_j_pending && (now - g_last_j_time) < 0.35) {
            editor_backspace(&g_ed);
            editor_backspace(&g_ed);
            g_j_pending = 0;
            g_edit_mode = 0;
            win_title_update();
            return;
        }
        if (g_j_pending && (now - g_last_j_time) >= 0.35)
            g_j_pending = 0;
        g_j_pending = 1;
        g_last_j_time = now;
    } else if (g_edit_mode == 1) {
        g_j_pending = 0;
    }

    /* Shell input must run before DEBUG routing, or mode 2 steals every key while the terminal is open. */
    if (g_term_visible && g_term_focus) {
        if (g_term && term_is_alive(g_term) && codepoint == 3u) {
            if (g_term_ctrl_c_suppress_char) {
                g_term_ctrl_c_suppress_char = 0;
                return;
            }
            term_send_interrupt_burst(g_term);
            return;
        }
        if (g_dbg_phys_d_suppress_char) {
            g_dbg_phys_d_suppress_char = 0;
            return;
        }
        if (glfwGetKey(g_win, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
            glfwGetKey(g_win, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS)
            return;
        char u8[8];
        int n = 0;
        if (codepoint < 0x80u) {
            u8[0] = (char)codepoint;
            n = 1;
        } else if (codepoint < 0x800u) {
            u8[0] = (char)(0xC0u | (codepoint >> 6));
            u8[1] = (char)(0x80u | (codepoint & 0x3Fu));
            n = 2;
        } else if (codepoint < 0x10000u) {
            u8[0] = (char)(0xE0u | (codepoint >> 12));
            u8[1] = (char)(0x80u | ((codepoint >> 6) & 0x3Fu));
            u8[2] = (char)(0x80u | (codepoint & 0x3Fu));
            n = 3;
        } else {
            u8[0] = (char)(0xF0u | (codepoint >> 18));
            u8[1] = (char)(0x80u | ((codepoint >> 12) & 0x3Fu));
            u8[2] = (char)(0x80u | ((codepoint >> 6) & 0x3Fu));
            u8[3] = (char)(0x80u | (codepoint & 0x3Fu));
            n = 4;
        }
        term_in_append(u8, (size_t)n);
        return;
    }

    if (g_edit_mode == 2) {
        if (g_dbg_phys_d_suppress_char) {
            g_dbg_phys_d_suppress_char = 0;
            return;
        }
        if (codepoint == 'd') {
            g_dbg_term_fullscreen = true;
        } else if (codepoint == 'n') {
            g_dbg_term_fullscreen = false;
        }
        if (codepoint < 0x80u) {
            char k = (char)codepoint;
            if (g_dbg_term && term_is_alive(g_dbg_term)) {
                term_send_bytes(g_dbg_term, &k, 1);
            }
        }
        return;
    }

    if (g_edit_mode == 0) {
        if (codepoint == 'a') {
            editor_move_cursor(&g_ed, 0, 1, false);
            g_edit_mode = 1;
            g_j_pending = 0;
            win_title_update();
            return;
        }
        if (codepoint == 'd') {
            g_edit_mode = 1;
            g_j_pending = 0;
            win_title_update();
            return;
        }
        return;
    }
    if (glfwGetKey(g_win, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
        glfwGetKey(g_win, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS)
        return;
    char u8[8];
    int n = 0;
    if (codepoint < 0x80u) {
        u8[0] = (char)codepoint;
        n = 1;
    } else if (codepoint < 0x800u) {
        u8[0] = (char)(0xC0u | (codepoint >> 6));
        u8[1] = (char)(0x80u | (codepoint & 0x3Fu));
        n = 2;
    } else if (codepoint < 0x10000u) {
        u8[0] = (char)(0xE0u | (codepoint >> 12));
        u8[1] = (char)(0x80u | ((codepoint >> 6) & 0x3Fu));
        u8[2] = (char)(0x80u | (codepoint & 0x3Fu));
        n = 3;
    } else {
        u8[0] = (char)(0xF0u | (codepoint >> 18));
        u8[1] = (char)(0x80u | ((codepoint >> 12) & 0x3Fu));
        u8[2] = (char)(0x80u | ((codepoint >> 6) & 0x3Fu));
        u8[3] = (char)(0x80u | (codepoint & 0x3Fu));
        n = 4;
    }
    editor_insert_utf8(&g_ed, u8, (size_t)n);

    win_title_update();
    {
        int ww, hh;
        glfwGetFramebufferSize(g_win, &ww, &hh);
        clamp_scroll(ww, hh);
    }
}

static void key_callback(GLFWwindow *w, int key, int scancode, int action, int mods) {
    (void)w;
    if (action != GLFW_PRESS && action != GLFW_REPEAT)
        return;
    int win_w, win_h;
    glfwGetFramebufferSize(g_win, &win_w, &win_h);
    float lh = font_line_height(g_font);
    float clip = editor_clip_bottom(win_h);
    int vis = (int)((clip - PAD) / lh);
    if (vis < 1)
        vis = 1;

    bool ctrl = (mods & GLFW_MOD_CONTROL) != 0;
    bool shift = (mods & GLFW_MOD_SHIFT) != 0;
    bool alt = (mods & GLFW_MOD_ALT) != 0;

    /* Terminal: Right Alt = double Ctrl+C (before DEBUG consumes Alt). */
    if (g_term_visible && g_term_focus && g_term && term_is_alive(g_term) &&
        (action == GLFW_PRESS || action == GLFW_REPEAT) && key == GLFW_KEY_RIGHT_ALT) {
        term_send_interrupt_burst(g_term);
        return;
    }

    /* DEBUG: Left or Right Alt without Ctrl — tok step (Right Alt only when terminal not swallowing above). */
    if (g_edit_mode == 2 && action == GLFW_PRESS && !ctrl &&
        (key == GLFW_KEY_LEFT_ALT || key == GLFW_KEY_RIGHT_ALT)) {
        if (g_dbg_term && term_is_alive(g_dbg_term)) {
            char kn = 'n';
            term_send_bytes(g_dbg_term, &kn, 1);
            term_poll(g_dbg_term);
        }
        return;
    }

    /* DEBUG: physical D → tok 'd' (JMP); char_callback suppresses duplicate in terminal. */
    if (g_edit_mode == 2 && cub_key_phys(key, scancode, GLFW_KEY_D) && !ctrl && !alt) {
        g_dbg_phys_d_suppress_char = 1;
        if (g_dbg_term && term_is_alive(g_dbg_term)) {
            char kd = 'd';
            term_send_bytes(g_dbg_term, &kd, 1);
            term_poll(g_dbg_term);
        }
        return;
    }

    if (key == GLFW_KEY_F1 && action == GLFW_PRESS) {
        g_help = !g_help;
        return;
    }
    if (g_help && key != GLFW_KEY_ESCAPE)
        return;
    if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS) {
        if (g_help) {
            g_help = 0;
            return;
        }
        if (g_term_focus) {
            g_term_focus = 0;
            return;
        }
        if (g_edit_mode == 1) {
            g_edit_mode = 0;
            g_j_pending = 0;
            win_title_update();
            clamp_scroll(win_w, win_h);
            return;
        }
        return;
    }

    if (key == GLFW_KEY_F12 && action == GLFW_PRESS) {
        g_edit_mode = g_edit_mode == 0 ? 1 : 0;
        g_j_pending = 0;
        win_title_update();
        return;
    }

    if (ctrl && key == GLFW_KEY_J) {
        if (g_term_visible)
            integrated_term_close_kill();
        else {
            g_term_visible = 1;
            term_start(g_term);
            g_term_focus = 1;
        }
        return;
    }

    if (ctrl && (key == GLFW_KEY_EQUAL || key == GLFW_KEY_KP_ADD)) {
        if (g_font_px < 48.0f) {
            g_font_px += 1.0f;
            font_set_pixel_height(g_font, g_font_px);
            font_resize(g_font, win_w, win_h);
            clamp_scroll(win_w, win_h);
        }
        return;
    }
    if (ctrl && (key == GLFW_KEY_MINUS || key == GLFW_KEY_KP_SUBTRACT)) {
        if (g_font_px > 8.0f) {
            g_font_px -= 1.0f;
            font_set_pixel_height(g_font, g_font_px);
            font_resize(g_font, win_w, win_h);
            clamp_scroll(win_w, win_h);
        }
        return;
    }

    if (g_term_visible && g_term_focus && g_term && term_is_alive(g_term)) {
        if (key == GLFW_KEY_ENTER) {
            term_submit_line();
            return;
        }
        if (key == GLFW_KEY_BACKSPACE) {
            term_in_back();
            return;
        }
        if (key == GLFW_KEY_UP) {
            g_term_scroll += 2;
            return;
        }
        if (key == GLFW_KEY_DOWN) {
            g_term_scroll -= 2;
            if (g_term_scroll < 0)
                g_term_scroll = 0;
            return;
        }
        if (ctrl && key == GLFW_KEY_V) {
            const char *p = glfwGetClipboardString(g_win);
            if (p)
                term_in_append(p, strlen(p));
            return;
        }
        if (ctrl && alt && key == GLFW_KEY_C && (action == GLFW_PRESS || action == GLFW_REPEAT)) {
            term_send_interrupt_burst(g_term);
            g_term_ctrl_c_suppress_char = 1;
            return;
        }
        if (ctrl && key == GLFW_KEY_C) {
            term_send_interrupt_burst(g_term);
            g_term_ctrl_c_suppress_char = 1;
            return;
        }
        return;
    }

    if (ctrl && key == GLFW_KEY_S) {
        if (!editor_get_filepath(&g_ed)[0])
            editor_set_filepath(&g_ed, "untitled.txt");
        if (editor_save(&g_ed))
            win_title_update();
        else
            fprintf(stderr, "save failed\n");
        return;
    }
    if (ctrl && key == GLFW_KEY_N) {
        editor_reset(&g_ed);
        win_title_update();
        return;
    }
    if (ctrl && key == GLFW_KEY_O) {
        fprintf(stderr, "open file: cub.exe <path> or drag file onto window\n");
        return;
    }
    if (ctrl && key == GLFW_KEY_Z) {
        if (shift)
            editor_redo(&g_ed);
        else
            editor_undo(&g_ed);
        clamp_scroll(win_w, win_h);
        return;
    }
    if (ctrl && key == GLFW_KEY_Y) {
        editor_redo(&g_ed);
        clamp_scroll(win_w, win_h);
        return;
    }
    if (ctrl && key == GLFW_KEY_A) {
        editor_select_all(&g_ed);
        return;
    }
    if (ctrl && key == GLFW_KEY_C) {
        editor_copy(&g_ed, clipboard_cb, g_win);
        return;
    }
    if (ctrl && key == GLFW_KEY_X) {
        editor_cut(&g_ed, clipboard_cb, g_win);
        win_title_update();
        return;
    }
    if (ctrl && key == GLFW_KEY_V) {
        const char *t = glfwGetClipboardString(g_win);
        if (t)
            editor_paste(&g_ed, t);
        win_title_update();
        return;
    }
    if (ctrl && key == GLFW_KEY_LEFT) {
        editor_move_word(&g_ed, -1, shift);
        clamp_scroll(win_w, win_h);
        return;
    }
    if (ctrl && key == GLFW_KEY_RIGHT) {
        editor_move_word(&g_ed, 1, shift);
        clamp_scroll(win_w, win_h);
        return;
    }

    switch (key) {
    case GLFW_KEY_ENTER:
        if (g_edit_mode == 1) editor_newline(&g_ed);
        break;
    case GLFW_KEY_TAB:
        if (g_edit_mode == 1) editor_tab(&g_ed);
        break;
    case GLFW_KEY_BACKSPACE:
        if (g_edit_mode == 1) editor_backspace(&g_ed);
        break;
    case GLFW_KEY_DELETE:
        if (g_edit_mode == 1) editor_delete_forward(&g_ed);
        break;
    case GLFW_KEY_LEFT:
        editor_move_cursor(&g_ed, 0, -1, shift);
        break;
    case GLFW_KEY_RIGHT:
        editor_move_cursor(&g_ed, 0, 1, shift);
        break;
    case GLFW_KEY_UP:
        editor_move_cursor(&g_ed, -1, 0, shift);
        break;
    case GLFW_KEY_DOWN:
        editor_move_cursor(&g_ed, 1, 0, shift);
        break;
    case GLFW_KEY_HOME:
        if (ctrl)
            editor_move_doc_start(&g_ed, shift);
        else
            editor_move_home(&g_ed, shift);
        break;
    case GLFW_KEY_END:
        if (ctrl)
            editor_move_doc_end(&g_ed, shift);
        else
            editor_move_end(&g_ed, shift);
        break;
    case GLFW_KEY_PAGE_UP:
        editor_page_vertical(&g_ed, -1, vis, shift);
        break;
    case GLFW_KEY_PAGE_DOWN:
        editor_page_vertical(&g_ed, 1, vis, shift);
        break;
    default:
        return;
    }
    win_title_update();
    clamp_scroll(win_w, win_h);
}

static void mouse_button(GLFWwindow *w, int button, int action, int mods) {
    (void)w;
    (void)mods;
    if (button != GLFW_MOUSE_BUTTON_LEFT)
        return;
    double mx, my;
    glfwGetCursorPos(g_win, &mx, &my);
    int win_w, win_h;
    glfwGetFramebufferSize(g_win, &win_w, &win_h);
    int fw, fh;
    glfwGetWindowSize(g_win, &fw, &fh);
    if (fw > 0 && fh > 0) {
        mx *= (double)win_w / (double)fw;
        my *= (double)win_h / (double)fh;
    }
    float sh = g_font ? font_line_height(g_font) + 12.0f : 24.0f;
    if (my >= (double)(win_h - sh)) {
        if (action == GLFW_PRESS) {
            double t = glfwGetTime();
            if (t - g_last_click_t < 0.35) {
                glfwSetClipboardString(g_win, g_status_msg);
            }
            g_last_click_t = t;
        }
        return;
    }
    float clip = editor_clip_bottom(win_h);
    if (g_term_visible && (float)my >= clip) {
        g_term_focus = 1;
        return;
    }
    g_term_focus = 0;
    if (action == GLFW_PRESS) {
        if (g_edit_mode != 2) {
            g_edit_mode = 1;
            g_j_pending = 0;
        }
        double t = glfwGetTime();
        size_t y, x;
        mouse_to_caret(mx, my, glfwGetKey(g_win, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
                               glfwGetKey(g_win, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS,
                       &y, &x);
        if (t - g_last_click_t < 0.35 && fabs(mx - g_last_mx) < 4 && fabs(my - g_last_my) < 4) {
            editor_set_cursor(&g_ed, y, x, false);
            editor_move_word(&g_ed, -1, false);
            size_t w0 = g_ed.cx;
            editor_set_cursor(&g_ed, y, x, false);
            editor_move_word(&g_ed, 1, false);
            size_t w1 = g_ed.cx;
            if (w0 > w1) {
                size_t t2 = w0;
                w0 = w1;
                w1 = t2;
            }
            g_ed.has_sel = true;
            g_ed.sy = y;
            g_ed.sx = w0;
            g_ed.cy = y;
            g_ed.cx = w1;
        } else {
            editor_click_anchor(&g_ed, y, x,
                                glfwGetKey(g_win, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
                                    glfwGetKey(g_win, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS);
        }
        g_last_click_t = t;
        g_last_mx = mx;
        g_last_my = my;
        g_drag = 1;
        clamp_scroll(win_w, win_h);
    } else if (action == GLFW_RELEASE) {
        g_drag = 0;
    }
}

static void cursor_pos(GLFWwindow *w, double mx, double my) {
    (void)w;
    if (!g_drag)
        return;
    int win_w, win_h;
    glfwGetFramebufferSize(g_win, &win_w, &win_h);
    int fw, fh;
    glfwGetWindowSize(g_win, &fw, &fh);
    if (fw > 0 && fh > 0) {
        mx *= (double)win_w / (double)fw;
        my *= (double)win_h / (double)fh;
    }
    if (g_term_visible && (float)my >= editor_clip_bottom(win_h))
        return;
    size_t y, x;
    mouse_to_caret(mx, my, true, &y, &x);
    editor_set_cursor(&g_ed, y, x, true);
    clamp_scroll(win_w, win_h);
}

static void scroll_cb(GLFWwindow *w, double xoff, double yoff) {
    (void)w;
    (void)xoff;
    int win_w, win_h;
    glfwGetFramebufferSize(g_win, &win_w, &win_h);
    double mx, my;
    glfwGetCursorPos(g_win, &mx, &my);
    int fw, fh;
    glfwGetWindowSize(g_win, &fw, &fh);
    if (fw > 0 && fh > 0) {
        my *= (double)win_h / (double)fh;
    }
    if (g_term_visible && (float)my >= editor_clip_bottom(win_h)) {
        g_term_scroll += (int)yoff * 3;
        if (g_term_scroll < 0)
            g_term_scroll = 0;
        return;
    }
    g_ed.scroll_line -= (int)yoff * 3;
    if (g_ed.scroll_line < 0)
        g_ed.scroll_line = 0;
}

static void drop_cb(GLFWwindow *w, int count, const char **paths) {
    (void)w;
    if (count > 0 && paths[0]) {
        editor_load_file(&g_ed, paths[0]);
        g_edit_mode = 1;
        g_j_pending = 0;
    }
    win_title_update();
}

static void framebuffer_size_cb(GLFWwindow *w, int width, int height) {
    (void)w;
    font_resize(g_font, width, height);
    clamp_scroll(width, height);
}
static int check_exe_ext(const char *path) {
    if (!path) return 0;
    size_t len = strlen(path);
    if (len < 4) return 0;
    const char *ext = path + len - 4;
    return (ext[0] == '.' && 
           (ext[1] == 'e' || ext[1] == 'E') &&
           (ext[2] == 'x' || ext[2] == 'X') &&
           (ext[3] == 'e' || ext[3] == 'E'));
}

int main(int argc, char **argv) {
    if (!glfwInit()) {
        fprintf(stderr, "glfwInit failed\n");
        return 1;
    }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_COMPAT_PROFILE);
    g_win = glfwCreateWindow(960, 640, "cub", NULL, NULL);
    if (!g_win) {
        glfwTerminate();
        fprintf(stderr, "failed to create window (try an OpenGL 3.3 compatible profile)\n");
        return 1;
    }
    glfwMakeContextCurrent(g_win);
    glfwSwapInterval(0);
    if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) {
        fprintf(stderr, "gladLoadGL failed\n");
        glfwDestroyWindow(g_win);
        glfwTerminate();
        return 1;
    }

    editor_init(&g_ed);
    term_init(&g_term);
    if (argc > 1) {
        if (check_exe_ext(argv[1])) {
            editor_set_filepath(&g_ed, argv[1]);
            g_edit_mode = 2;
            term_init(&g_dbg_term);
            char cmd[2048];
            snprintf(cmd, sizeof cmd, "..\\tok.exe -n \"%s\"", argv[1]);
            term_start_cmd(g_dbg_term, cmd);
        } else {
            editor_load_file(&g_ed, argv[1]);
        }
    }

    const char *fontpath = pick_font_path();
    /* Debug mode: prefer monospace Consolas at smaller size to match terminal */
    if (g_edit_mode == 2) {
        g_font_px = 24.0f;
        const char *mono = "C:/Windows/Fonts/consola.ttf";
        FILE *mf = fopen(mono, "rb");
        if (mf) { fclose(mf); fontpath = mono; }
    }
    if (font_init(&g_font, fontpath, g_font_px) != 0) {
        fprintf(stderr, "failed to load font: %s\n", fontpath);
        glfwDestroyWindow(g_win);
        glfwTerminate();
        return 1;
    }
    if (font_has_complex_shaping(g_font))
        fprintf(stderr, "cub: Arabic shaping enabled (libraqm/HarfBuzz) — letters join correctly.\n");
    else
        fprintf(stderr,
                "cub: built WITHOUT libraqm — Arabic will NOT connect (isolated letters). Fix: install "
                "mingw-w64-ucrt-x86_64-libraqm in MSYS2, then run build-ucrt.bat or build where pkg-config "
                "sees libraqm (Makefile checks C:\\msys64\\ucrt64\\lib\\pkgconfig).\n");

    glfwSetCharCallback(g_win, char_callback);
    glfwSetKeyCallback(g_win, key_callback);
    glfwSetMouseButtonCallback(g_win, mouse_button);
    glfwSetCursorPosCallback(g_win, cursor_pos);
    glfwSetScrollCallback(g_win, scroll_cb);
    glfwSetDropCallback(g_win, drop_cb);
    glfwSetFramebufferSizeCallback(g_win, framebuffer_size_cb);

    int win_w, win_h;
    glfwGetFramebufferSize(g_win, &win_w, &win_h);
    font_resize(g_font, win_w, win_h);
    win_title_update();
    glfwFocusWindow(g_win); /* ensure the window has keyboard focus on startup */

    double t0 = glfwGetTime();
    while (!glfwWindowShouldClose(g_win)) {
        double t1 = glfwGetTime();
        float dt = (float)(t1 - t0);
        t0 = t1;
        g_caret_phase += dt * 1.1f;

        glfwGetFramebufferSize(g_win, &win_w, &win_h);
        render_frame(win_w, win_h);

        if (g_edit_mode == 2 && g_dbg_term && term_is_alive(g_dbg_term)) {
            term_poll(g_dbg_term);
            size_t out_len = term_get_output_len(g_dbg_term);
            if (out_len > g_dbg_term_pos) {
                const char *out = term_get_output(g_dbg_term);
                editor_move_doc_end(&g_ed, false);
                editor_insert_utf8(&g_ed, out + g_dbg_term_pos, out_len - g_dbg_term_pos);
                g_dbg_term_pos = out_len;
                clamp_scroll(win_w, win_h);
            }
        }

        glfwSwapBuffers(g_win);
        glfwPollEvents();
    }

    font_free(g_font);
    term_free(g_term);
    g_term = NULL;
    term_free(g_dbg_term);
    g_dbg_term = NULL;
    editor_free(&g_ed);
    glfwDestroyWindow(g_win);
    glfwTerminate();
    return 0;
}
