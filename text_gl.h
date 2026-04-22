#ifndef TEXT_GL_H
#define TEXT_GL_H

#include <stddef.h>

typedef struct FontGL FontGL;

int font_init(FontGL **out, const char *ttf_path, float pixel_height);
void font_free(FontGL *f);

float font_line_height(const FontGL *f);
float font_space_width(const FontGL *f);

/* 1 if complex shaping (libraqm) is enabled, else 0 */
int font_has_complex_shaping(const FontGL *f);

void font_resize(FontGL *f, int win_w, int win_h);
void font_set_pixel_height(FontGL *f, float pixel_height);
void font_flush(FontGL *f);

void font_draw_text(FontGL *f, const char *s, size_t len, float x, float y_top, float *out_width);
float font_text_width(FontGL *f, const char *s, size_t len);

size_t font_hit_byte(FontGL *f, const char *s, size_t len, float local_x);

/* Caret X in pixels from line start (UTF-8 byte index) */
float font_caret_x_at_byte(FontGL *f, const char *s, size_t len, size_t byte_index);

/* Set text color tint (flushes current batch). Default is white 1,1,1,1. */
void font_set_tint(FontGL *f, float r, float g, float b, float a);

void font_draw_filled_rect(FontGL *f, float x0, float y0, float x1, float y1, float r, float g,
                           float b, float a);

void font_draw_caret(FontGL *f, float x, float y_top, float h, float blink);

#endif
