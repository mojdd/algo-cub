#include <glad/glad.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb/stb_truetype.h"

#include "text_gl.h"

#define ATLAS_W 2048
#define ATLAS_H 2048
#define LATIN_FIRST 32
#define LATIN_NUM 224
/* Arabic + Arabic Supplement (U+0600..U+077F); avoids tofu for common text without a huge atlas */
#define ARAB_FIRST 0x0600
#define ARAB_NUM 384
#define MAX_VERT_FLOATS 262144
#define GCACHE 6144

#ifdef CUB_SHAPER
#include <ft2build.h>
#include FT_FREETYPE_H
#include <raqm.h>
#define HB_PX (1.0f / 64.0f)
#endif

struct FontGL {
    GLuint tex;
    GLuint tex_prog;
    GLuint solid_prog;
    GLuint vao;
    GLuint vbo;
    GLuint vao_solid;
    GLuint vbo_solid;
    GLint uOrtho_tex;
    GLint uTex;
    GLint uTint;
    GLint uOrtho_solid;
    GLint uColor;
    float ortho[16];
    int win_w, win_h;
    float fs;
    float line_h;
    float space_adv;
    stbtt_fontinfo font;
    unsigned char *font_blob;
#ifndef CUB_SHAPER
    stbtt_packedchar pch[LATIN_NUM];
    stbtt_packedchar pch_arab[ARAB_NUM];
    int has_arab_pack;
#else
    FT_Library ftlib;
    FT_Face ftface;        /* shaping/metrics face — used ONLY by raqm/HarfBuzz */
    FT_Face ftface_render; /* rendering face — used ONLY by pack_glyph for bitmaps */
    int apx, apy, arowh;
    struct {
        int gid;
        float u0, v0, u1, v1;
        int ix0, iy0, ix1, iy1;
    } gc[GCACHE];
    int ngc;
#endif
    float *vert_tmp;
    size_t vert_n;
    float tr, tg, tb, ta; /* current text tint color */
};

int font_has_complex_shaping(const FontGL *f) {
    (void)f;
#ifdef CUB_SHAPER
    return 1;
#else
    return 0;
#endif
}

static void ortho_mat(float *m, float w, float h) {
    memset(m, 0, 16 * sizeof(float));
    m[0] = 2.0f / w;
    m[5] = -2.0f / h;
    m[10] = -1.0f;
    m[12] = -1.0f;
    m[13] = 1.0f;
    m[15] = 1.0f;
}

static GLuint compile(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char buf[512];
        glGetShaderInfoLog(s, sizeof buf, NULL, buf);
        fprintf(stderr, "shader: %s\n", buf);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint link_prog(GLuint vs, GLuint fs) {
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char buf[512];
        glGetProgramInfoLog(p, sizeof buf, NULL, buf);
        fprintf(stderr, "program: %s\n", buf);
        glDeleteProgram(p);
        p = 0;
    }
    glDeleteShader(vs);
    glDeleteShader(fs);
    return p;
}

static const char *vs_tex = "#version 330 core\n"
                           "layout(location=0) in vec2 aP;\n"
                           "layout(location=1) in vec2 aU;\n"
                           "uniform mat4 uO;\n"
                           "out vec2 vU;\n"
                           "void main(){ vU=aU; gl_Position=uO*vec4(aP,0,1); }\n";

static const char *fs_tex = "#version 330 core\n"
                             "in vec2 vU;\n"
                             "uniform sampler2D T;\n"
                             "uniform vec4 K;\n"
                             "out vec4 o;\n"
                             "void main(){ float a=texture(T,vU).r; o=vec4(K.rgb,K.a*a); }\n";

static const char *vs_sol = "#version 330 core\n"
                             "layout(location=0) in vec2 aP;\n"
                             "uniform mat4 uO;\n"
                             "void main(){ gl_Position=uO*vec4(aP,0,1); }\n";

static const char *fs_sol = "#version 330 core\n"
                             "uniform vec4 C;\n"
                             "out vec4 o;\n"
                             "void main(){ o=C; }\n";

static void flush_tex(FontGL *f) {
    if (f->vert_n == 0)
        return;
    glUseProgram(f->tex_prog);
    glUniform4f(f->uTint, f->tr, f->tg, f->tb, f->ta);
    glUniformMatrix4fv(f->uOrtho_tex, 1, GL_FALSE, f->ortho);
    glUniform1i(f->uTex, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, f->tex);
    glBindVertexArray(f->vao);
    glBindBuffer(GL_ARRAY_BUFFER, f->vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(f->vert_n * sizeof(float)), f->vert_tmp);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(f->vert_n / 4));
    f->vert_n = 0;
}

static void push_quad_tex(FontGL *f, float x0, float y0, float x1, float y1, float s0, float t0, float s1,
                           float t1) {
    float *d = f->vert_tmp + f->vert_n;
    if (f->vert_n + 24 > MAX_VERT_FLOATS)
        flush_tex(f), d = f->vert_tmp;
    d[0] = x0;
    d[1] = y0;
    d[2] = s0;
    d[3] = t0;
    d[4] = x1;
    d[5] = y0;
    d[6] = s1;
    d[7] = t0;
    d[8] = x1;
    d[9] = y1;
    d[10] = s1;
    d[11] = t1;
    d[12] = x0;
    d[13] = y0;
    d[14] = s0;
    d[15] = t0;
    d[16] = x1;
    d[17] = y1;
    d[18] = s1;
    d[19] = t1;
    d[20] = x0;
    d[21] = y1;
    d[22] = s0;
    d[23] = t1;
    f->vert_n += 24;
}

void font_flush(FontGL *f) {
    if (!f)
        return;
    flush_tex(f);
}

#ifndef CUB_SHAPER
static int glyph_index_latin(int cp) {
    if (cp >= LATIN_FIRST && cp < LATIN_FIRST + LATIN_NUM)
        return cp - LATIN_FIRST;
    if (cp == '\t')
        return ' ' - LATIN_FIRST;
    return '?' - LATIN_FIRST;
}

static int glyph_index_arab(int cp) {
    if (cp >= ARAB_FIRST && cp < ARAB_FIRST + ARAB_NUM)
        return cp - ARAB_FIRST;
    return -1;
}
#endif

#ifdef CUB_SHAPER
static int find_gc(FontGL *f, int gid) {
    for (int i = 0; i < f->ngc; i++)
        if (f->gc[i].gid == gid)
            return i;
    return -1;
}

static int pack_glyph(FontGL *f, int gid) {
    if (f->ngc >= GCACHE)
        return -1;
    int pad = 2;
    int bw = 0, bh = 0, ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    unsigned char *stb_buf = NULL; /* only set when using stb fallback */

    /* Use separate render face — keeps ftface clean for raqm/HarfBuzz shaping */
    if (FT_Load_Glyph(f->ftface_render, (FT_UInt)gid, FT_LOAD_RENDER) == 0) {
        FT_GlyphSlot gs = f->ftface_render->glyph;
        FT_Bitmap *bmp = &gs->bitmap;
        if (bmp->buffer && bmp->width > 0 && bmp->rows > 0) {
            bw  = (int)bmp->width;
            bh  = (int)bmp->rows;
            ix0 = gs->bitmap_left;
            iy0 = -(int)gs->bitmap_top;
            ix1 = ix0 + bw;
            iy1 = iy0 + bh;
        }
        /* whitespace: bw/bh = 0, no bitmap to upload */
    } else {
        /* FreeType failed — stb_truetype fallback */
        float scale = stbtt_ScaleForPixelHeight(&f->font, f->fs);
        stbtt_GetGlyphBitmapBoxSubpixel(&f->font, gid, scale, scale, 0.0f, 0.0f, &ix0, &iy0, &ix1, &iy1);
        bw = ix1 - ix0;
        bh = iy1 - iy0;
        if (bw > 0 && bh > 0) {
            stb_buf = (unsigned char *)calloc((size_t)(bw * bh), 1);
            if (!stb_buf) return -1;
            stbtt_MakeGlyphBitmapSubpixel(&f->font, stb_buf, bw, bw, bh, scale, scale, 0.0f, 0.0f, gid);
        } else {
            bw = 0; bh = 0;
        }
    }

    int w = (bw > 0 ? bw : 1) + pad * 2 + 1;
    int h = (bh > 0 ? bh : 1) + pad * 2 + 1;
    if (w > ATLAS_W - 4 || h > ATLAS_H - 4) { free(stb_buf); return -1; }
    if (f->apx + w + 2 >= ATLAS_W) {
        f->apx = 1;
        f->apy += f->arowh + 2;
        f->arowh = 0;
    }
    if (f->apy + h + 2 >= ATLAS_H) { free(stb_buf); return -1; }
    if (h > f->arowh) f->arowh = h;

    int ax = f->apx + pad;
    int ay = f->apy + pad;

    /* Upload bitmap — MUST bind atlas texture before glTexSubImage2D */
    if (bw > 0 && bh > 0) {
        glBindTexture(GL_TEXTURE_2D, f->tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (stb_buf) {
            /* stb: stride == width */
            glTexSubImage2D(GL_TEXTURE_2D, 0, ax, ay, bw, bh, GL_RED, GL_UNSIGNED_BYTE, stb_buf);
        } else {
            /* FreeType: pitch may differ from width or be negative */
            FT_Bitmap *bmp = &f->ftface_render->glyph->bitmap;
            int pitch = bmp->pitch;
            unsigned char *row = bmp->buffer;
            if (pitch == bw) {
                glTexSubImage2D(GL_TEXTURE_2D, 0, ax, ay, bw, bh, GL_RED, GL_UNSIGNED_BYTE, row);
            } else {
                for (int r = 0; r < bh; r++, row += pitch)
                    glTexSubImage2D(GL_TEXTURE_2D, 0, ax, ay + r, bw, 1, GL_RED, GL_UNSIGNED_BYTE, row);
            }
        }
    }
    free(stb_buf);

    int slot = f->ngc++;
    f->gc[slot].gid = gid;
    f->gc[slot].ix0 = ix0;  f->gc[slot].iy0 = iy0;
    f->gc[slot].ix1 = ix1;  f->gc[slot].iy1 = iy1;
    f->gc[slot].u0  = (float)(ax - pad)      / (float)ATLAS_W;
    f->gc[slot].v0  = (float)(ay - pad)      / (float)ATLAS_H;
    f->gc[slot].u1  = (float)(ax + bw + pad) / (float)ATLAS_W;
    f->gc[slot].v1  = (float)(ay + bh + pad) / (float)ATLAS_H;
    f->apx += w + 2;
    return slot;
}

static int ensure_glyph(FontGL *f, int gid) {
    int ix = find_gc(f, gid);
    if (ix >= 0)
        return ix;
    return pack_glyph(f, gid);
}

static void draw_glyph_slot(FontGL *f, int slot, float gx, float yb) {
    if (slot < 0)
        return;
    float ix0 = (float)f->gc[slot].ix0;
    float iy0 = (float)f->gc[slot].iy0;
    float ix1 = (float)f->gc[slot].ix1;
    float iy1 = (float)f->gc[slot].iy1;
    float x0 = gx + ix0;
    float y0 = yb + iy0;
    float x1 = gx + ix1;
    float y1 = yb + iy1;
    float u0 = f->gc[slot].u0, v0 = f->gc[slot].v0, u1 = f->gc[slot].u1, v1 = f->gc[slot].v1;
    push_quad_tex(f, x0, y0, x1, y1, u0, v0, u1, v1);
}

static float baseline_ft(const FontGL *f, float y_top) {
    return y_top + (float)f->ftface->size->metrics.ascender / 64.0f;
}

static raqm_direction_t pick_raqm_par_dir(const char *s, size_t len) {
    int has_ar = 0, has_lat = 0;
    for (size_t i = 0; i < len;) {
        unsigned char c0 = (unsigned char)s[i];
        int cp = (int)c0;
        size_t step = 1;
        if (c0 == '\t' || c0 == '\n' || c0 == '\r') {
            i++;
            continue;
        }
        if (c0 < 0x80u) {
            cp = c0;
            step = 1;
            if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z'))
                has_lat = 1;
        } else if ((c0 & 0xE0u) == 0xC0u && i + 1 < len) {
            cp = ((int)(c0 & 0x1Fu) << 6) | ((int)(s[i + 1] & 0x3Fu));
            step = 2;
        } else if ((c0 & 0xF0u) == 0xE0u && i + 2 < len) {
            cp = ((int)(c0 & 0x0Fu) << 12) | (((int)(unsigned char)s[i + 1] & 0x3F) << 6) |
                 ((int)(unsigned char)s[i + 2] & 0x3F);
            step = 3;
        } else if ((c0 & 0xF8u) == 0xF0u && i + 3 < len) {
            cp = ((int)(c0 & 0x07u) << 18) | (((int)(unsigned char)s[i + 1] & 0x3F) << 12) |
                 (((int)(unsigned char)s[i + 2] & 0x3F) << 6) | ((int)(unsigned char)s[i + 3] & 0x3F);
            step = 4;
        } else {
            i++;
            continue;
        }
        if ((cp >= 0x0600 && cp <= 0x06FF) || (cp >= 0x0750 && cp <= 0x077F) || (cp >= 0x08A0 && cp <= 0x08FF) ||
            (cp >= 0xFB50 && cp <= 0xFDFF) || (cp >= 0xFE70 && cp <= 0xFEFF))
            has_ar = 1;
        i += step;
    }
    if (has_ar && !has_lat)
        return RAQM_DIRECTION_RTL;
    if (has_lat && !has_ar)
        return RAQM_DIRECTION_LTR;
    return RAQM_DIRECTION_DEFAULT; /* same constant names, just typedef alias */
}

static raqm_t *layout_raqm(FontGL *f, const char *s, size_t len) {
    /* raqm_set_text_utf8 with len==0 fails in some libraqm versions; handle empty lines early. */
    if (len == 0) {
        raqm_t *rq = raqm_create();
        if (!rq)
            return NULL;
        /* Use a single space as placeholder so layout succeeds, then return empty glyph list via
         * a properly initialised (but effectively empty) object. We destroy it immediately and
         * return NULL so callers get 0-width / 0-glyph results — which is correct for "" lines. */
        raqm_destroy(rq);
        return NULL; /* callers already handle NULL gracefully for empty lines */
    }
    raqm_t *rq = raqm_create();
    if (!rq) {
        FILE *dbg = fopen("debug_cub.txt", "a"); if(dbg){fprintf(dbg,"raqm_create FAILED\n");fclose(dbg);}
        return NULL;
    }
    raqm_direction_t dir = pick_raqm_par_dir(s, len);
    /* IMPORTANT: set text FIRST so raqm knows the character count,
     * then set face (which is applied per-character), then direction. */
    if (!raqm_set_text_utf8(rq, s, len) ||
        !raqm_set_freetype_face(rq, f->ftface) ||
        !raqm_set_par_direction(rq, dir)) {
        raqm_destroy(rq);
        return NULL;
    }
    /* Only set Arabic language tag when the paragraph is actually RTL/Arabic */
    if (len && dir == RAQM_DIRECTION_RTL)
        (void)raqm_set_language(rq, "ar", 0, len);
    if (!raqm_layout(rq)) {
        raqm_destroy(rq);
        return NULL;
    }
    return rq;
}

static float raqm_line_width(FontGL *f, const char *s, size_t len) {
    raqm_t *rq = layout_raqm(f, s, len);
    if (!rq)
        return 0;
    size_t ng = 0;
    raqm_glyph_t *g = raqm_get_glyphs(rq, &ng);
    float pen = 0;
    for (size_t i = 0; i < ng; i++) {
        pen += (float)g[i].x_offset * HB_PX;
        pen += (float)g[i].x_advance * HB_PX;
    }
    raqm_destroy(rq);
    return pen;
}

static void draw_raqm_line(FontGL *f, const char *s, size_t len, float x0, float y_top, float *outw) {
    raqm_t *rq = layout_raqm(f, s, len);
    if (!rq) {
        if (outw)
            *outw = 0;
        return;
    }
    size_t ng = 0;
    raqm_glyph_t *g = raqm_get_glyphs(rq, &ng);
    float yb = baseline_ft(f, y_top);
    float pen = x0;
    for (size_t i = 0; i < ng; i++) {
        pen += (float)g[i].x_offset * HB_PX;
        int sl = ensure_glyph(f, (int)g[i].index);
        draw_glyph_slot(f, sl, pen, yb);
        pen += (float)g[i].x_advance * HB_PX;
    }
    if (outw)
        *outw = pen - x0;
    raqm_destroy(rq);
}

static size_t raqm_hit(FontGL *f, const char *s, size_t len, float local_x) {
    raqm_t *rq = layout_raqm(f, s, len);
    if (!rq)
        return 0;
    size_t idx = 0;
    /* raqm_position_to_index takes pixel coordinates (not FT 26.6 units) */
    int xi = (int)floorf(local_x + 0.5f);
    if (!raqm_position_to_index(rq, xi, 0, &idx)) {
        raqm_destroy(rq);
        return len; /* click past end → end of line */
    }
    raqm_destroy(rq);
    if (idx > len)
        idx = len;
    return idx;
}

static float raqm_caret_x(FontGL *f, const char *s, size_t len, size_t byte_index) {
    if (byte_index > len)
        byte_index = len;
    raqm_t *rq = layout_raqm(f, s, len);
    if (!rq)
        return 0;
    if (byte_index == len) {
        float w = 0;
        size_t ng = 0;
        raqm_glyph_t *g = raqm_get_glyphs(rq, &ng);
        for (size_t i = 0; i < ng; i++) {
            w += (float)g[i].x_offset * HB_PX;
            w += (float)g[i].x_advance * HB_PX;
        }
        raqm_destroy(rq);
        return w;
    }
    size_t idx = byte_index;
    int xi = 0, yi = 0;
    if (!raqm_index_to_position(rq, &idx, &xi, &yi)) {
        raqm_destroy(rq);
        return raqm_line_width(f, s, len);
    }
    raqm_destroy(rq);
    /* raqm_index_to_position returns pixel coordinates (not FT 26.6 units) */
    return (float)xi;
}
#endif

int font_init(FontGL **out, const char *ttf_path, float pixel_height) {
    FILE *fp = fopen(ttf_path, "rb");
    if (!fp)
        return -1;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(fp);
        return -1;
    }
    FontGL *f = (FontGL *)calloc(1, sizeof(FontGL));
    f->font_blob = (unsigned char *)malloc((size_t)sz);
    if (!f->font_blob) {
        fclose(fp);
        free(f);
        return -1;
    }
    fread(f->font_blob, 1, (size_t)sz, fp);
    fclose(fp);
    if (!stbtt_InitFont(&f->font, f->font_blob, 0)) {
        free(f->font_blob);
        free(f);
        return -1;
    }
    f->fs = pixel_height;

    unsigned char *atlas = NULL;
#ifndef CUB_SHAPER
    atlas = (unsigned char *)malloc(ATLAS_W * ATLAS_H);
    if (!atlas) {
        free(f->font_blob);
        free(f);
        return -1;
    }
    stbtt_pack_context pc;
    if (!stbtt_PackBegin(&pc, atlas, ATLAS_W, ATLAS_H, 0, 2, NULL)) {
        free(atlas);
        free(f->font_blob);
        free(f);
        return -1;
    }
    stbtt_PackSetOversampling(&pc, 2, 2);
    if (!stbtt_PackFontRange(&pc, f->font_blob, 0, pixel_height, LATIN_FIRST, LATIN_NUM, f->pch)) {
        stbtt_PackEnd(&pc);
        free(atlas);
        free(f->font_blob);
        free(f);
        return -1;
    }
    f->has_arab_pack = stbtt_PackFontRange(&pc, f->font_blob, 0, pixel_height, ARAB_FIRST, ARAB_NUM, f->pch_arab);
    stbtt_PackEnd(&pc);
#else
    if (FT_Init_FreeType(&f->ftlib)) {
        free(f->font_blob);
        free(f);
        return -1;
    }
    if (FT_New_Memory_Face(f->ftlib, f->font_blob, (FT_Long)sz, 0, &f->ftface)) {
        FT_Done_FreeType(f->ftlib);
        free(f->font_blob);
        free(f);
        return -1;
    }
    /* Second face for bitmap rendering — keeps ftface clean for raqm shaping */
    if (FT_New_Memory_Face(f->ftlib, f->font_blob, (FT_Long)sz, 0, &f->ftface_render)) {
        FT_Done_Face(f->ftface);
        FT_Done_FreeType(f->ftlib);
        free(f->font_blob);
        free(f);
        return -1;
    }
    FT_UInt pxi = (FT_UInt)(pixel_height + 0.5f);
    if (pxi < 1)
        pxi = 1;
    FT_Set_Pixel_Sizes(f->ftface, 0, pxi);
    FT_Set_Pixel_Sizes(f->ftface_render, 0, pxi);
    atlas = (unsigned char *)calloc((size_t)ATLAS_W * (size_t)ATLAS_H, 1);
    if (!atlas) {
        FT_Done_Face(f->ftface_render);
        FT_Done_Face(f->ftface);
        FT_Done_FreeType(f->ftlib);
        free(f->font_blob);
        free(f);
        return -1;
    }
    f->apx = 1;
    f->apy = 1;
    f->arowh = 0;
    f->ngc = 0;
#endif

    glGenTextures(1, &f->tex);
    glBindTexture(GL_TEXTURE_2D, f->tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RED, ATLAS_W, ATLAS_H, 0, GL_RED, GL_UNSIGNED_BYTE, atlas);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    free(atlas);

    GLuint v = compile(GL_VERTEX_SHADER, vs_tex), g = compile(GL_FRAGMENT_SHADER, fs_tex);
    f->tex_prog = link_prog(v, g);
    v = compile(GL_VERTEX_SHADER, vs_sol);
    g = compile(GL_FRAGMENT_SHADER, fs_sol);
    f->solid_prog = link_prog(v, g);
    if (!f->tex_prog || !f->solid_prog) {
        font_free(f);
        return -1;
    }
    f->uOrtho_tex = glGetUniformLocation(f->tex_prog, "uO");
    f->uTex = glGetUniformLocation(f->tex_prog, "T");
    f->uTint = glGetUniformLocation(f->tex_prog, "K");
    f->uOrtho_solid = glGetUniformLocation(f->solid_prog, "uO");
    f->uColor = glGetUniformLocation(f->solid_prog, "C");

    glGenVertexArrays(1, &f->vao);
    glGenBuffers(1, &f->vbo);
    glBindVertexArray(f->vao);
    glBindBuffer(GL_ARRAY_BUFFER, f->vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(MAX_VERT_FLOATS * sizeof(float)), NULL, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void *)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void *)(2 * sizeof(float)));

    glGenVertexArrays(1, &f->vao_solid);
    glGenBuffers(1, &f->vbo_solid);
    glBindVertexArray(f->vao_solid);
    glBindBuffer(GL_ARRAY_BUFFER, f->vbo_solid);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void *)0);
    glBindVertexArray(0);

    f->vert_tmp = (float *)malloc(MAX_VERT_FLOATS * sizeof(float));
    if (!f->vert_tmp) {
        font_free(f);
        return -1;
    }

#ifndef CUB_SHAPER
    int ascent = 0, descent = 0, lg = 0;
    stbtt_GetFontVMetrics(&f->font, &ascent, &descent, &lg);
    float scale = stbtt_ScaleForPixelHeight(&f->font, pixel_height);
    f->line_h = (float)(ascent - descent + lg) * scale * 1.05f;
    if (f->line_h < pixel_height * 1.1f)
        f->line_h = pixel_height * 1.1f;
    int adv = 0;
    stbtt_GetCodepointHMetrics(&f->font, ' ', &adv, NULL);
    f->space_adv = adv * scale;
#else
    f->line_h = (float)f->ftface->size->metrics.height / 64.0f * 1.08f;
    if (f->line_h < pixel_height * 1.05f)
        f->line_h = pixel_height * 1.05f;
    if (FT_Load_Char(f->ftface, ' ', FT_LOAD_DEFAULT) == 0)
        f->space_adv = (float)(f->ftface->glyph->advance.x >> 6);
    else
        f->space_adv = pixel_height * 0.35f;
#endif

    f->tr = 1.0f; f->tg = 1.0f; f->tb = 1.0f; f->ta = 1.0f;
    *out = f;
    return 0;
}

void font_free(FontGL *f) {
    if (!f)
        return;
    free(f->vert_tmp);
#ifdef CUB_SHAPER
    if (f->ftface_render)
        FT_Done_Face(f->ftface_render);
    if (f->ftface)
        FT_Done_Face(f->ftface);
    if (f->ftlib)
        FT_Done_FreeType(f->ftlib);
#endif
    free(f->font_blob);
    glDeleteTextures(1, &f->tex);
    glDeleteProgram(f->tex_prog);
    glDeleteProgram(f->solid_prog);
    glDeleteBuffers(1, &f->vbo_solid);
    glDeleteVertexArrays(1, &f->vao_solid);
    glDeleteBuffers(1, &f->vbo);
    glDeleteVertexArrays(1, &f->vao);
    free(f);
}

float font_line_height(const FontGL *f) { return f->line_h; }

float font_space_width(const FontGL *f) { return f->space_adv; }

void font_resize(FontGL *f, int win_w, int win_h) {
    int nw = win_w > 0 ? win_w : 1;
    int nh = win_h > 0 ? win_h : 1;
    if (f->win_w == nw && f->win_h == nh)
        return;
    f->win_w = nw;
    f->win_h = nh;
    ortho_mat(f->ortho, (float)f->win_w, (float)f->win_h);
}

void font_set_pixel_height(FontGL *f, float pixel_height) {
    if (!f || pixel_height < 4.0f)
        return;
    if (fabsf(f->fs - pixel_height) < 0.25f)
        return;

#ifndef CUB_SHAPER
    unsigned char *atlas = (unsigned char *)malloc((size_t)ATLAS_W * (size_t)ATLAS_H);
    if (!atlas)
        return;
    stbtt_pack_context pc;
    if (!stbtt_PackBegin(&pc, atlas, ATLAS_W, ATLAS_H, 0, 2, NULL)) {
        free(atlas);
        return;
    }
    stbtt_PackSetOversampling(&pc, 2, 2);
    if (!stbtt_PackFontRange(&pc, f->font_blob, 0, pixel_height, LATIN_FIRST, LATIN_NUM, f->pch)) {
        stbtt_PackEnd(&pc);
        free(atlas);
        return;
    }
    f->has_arab_pack = stbtt_PackFontRange(&pc, f->font_blob, 0, pixel_height, ARAB_FIRST, ARAB_NUM, f->pch_arab);
    stbtt_PackEnd(&pc);
    glBindTexture(GL_TEXTURE_2D, f->tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RED, ATLAS_W, ATLAS_H, 0, GL_RED, GL_UNSIGNED_BYTE, atlas);
    free(atlas);
    f->fs = pixel_height;
    int ascent = 0, descent = 0, lg = 0;
    stbtt_GetFontVMetrics(&f->font, &ascent, &descent, &lg);
    float scale = stbtt_ScaleForPixelHeight(&f->font, pixel_height);
    f->line_h = (float)(ascent - descent + lg) * scale * 1.05f;
    if (f->line_h < pixel_height * 1.1f)
        f->line_h = pixel_height * 1.1f;
    int adv = 0;
    stbtt_GetCodepointHMetrics(&f->font, ' ', &adv, NULL);
    f->space_adv = adv * scale;
#else
    unsigned char *z = (unsigned char *)calloc((size_t)ATLAS_W * (size_t)ATLAS_H, 1);
    if (!z)
        return;
    FT_UInt pxi = (FT_UInt)(pixel_height + 0.5f);
    if (pxi < 1u)
        pxi = 1u;
    if (FT_Set_Pixel_Sizes(f->ftface, 0, pxi) != 0 ||
        FT_Set_Pixel_Sizes(f->ftface_render, 0, pxi) != 0) {
        free(z);
        return;
    }
    f->fs = pixel_height;
    f->line_h = (float)f->ftface->size->metrics.height / 64.0f * 1.08f;
    if (f->line_h < pixel_height * 1.05f)
        f->line_h = pixel_height * 1.05f;
    if (FT_Load_Char(f->ftface, ' ', FT_LOAD_DEFAULT) == 0)
        f->space_adv = (float)(f->ftface->glyph->advance.x >> 6);
    else
        f->space_adv = pixel_height * 0.35f;
    f->ngc = 0;
    f->apx = 1;
    f->apy = 1;
    f->arowh = 0;
    glBindTexture(GL_TEXTURE_2D, f->tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RED, ATLAS_W, ATLAS_H, 0, GL_RED, GL_UNSIGNED_BYTE, z);
    free(z);
#endif
}

static float baseline_y_stb(const FontGL *f, float y_top) {
    int ascent = 0, descent = 0, lg = 0;
    stbtt_GetFontVMetrics(&f->font, &ascent, &descent, &lg);
    float scale = stbtt_ScaleForPixelHeight(&f->font, f->fs);
    return y_top + (float)ascent * scale;
}

void font_draw_text(FontGL *f, const char *s, size_t len, float x0, float y_top, float *out_width) {
#ifdef CUB_SHAPER
    draw_raqm_line(f, s, len, x0, y_top, out_width);
#else
    float x = x0;
    float yb = baseline_y_stb(f, y_top);
    for (size_t i = 0; i < len;) {
        unsigned char c0 = (unsigned char)s[i];
        int cp = c0;
        size_t step = 1;
        if (c0 == '\t') {
            float tab = f->space_adv * 4.0f;
            float nx = (float)((int)((x - x0) / tab) + 1) * tab + x0;
            x = nx;
            i++;
            continue;
        }
        if (c0 < 0x80u) {
            cp = c0;
            step = 1;
        } else if ((c0 & 0xE0u) == 0xC0u && i + 1 < len) {
            cp = ((int)(c0 & 0x1Fu) << 6) | ((int)(s[i + 1] & 0x3Fu));
            step = 2;
        } else if ((c0 & 0xF0u) == 0xE0u && i + 2 < len) {
            cp = ((int)(c0 & 0x0Fu) << 12) | (((int)(unsigned char)s[i + 1] & 0x3F) << 6) |
                 ((int)(unsigned char)s[i + 2] & 0x3F);
            step = 3;
        } else if ((c0 & 0xF8u) == 0xF0u && i + 3 < len) {
            cp = ((int)(c0 & 0x07u) << 18) | (((int)(unsigned char)s[i + 1] & 0x3F) << 12) |
                 (((int)(unsigned char)s[i + 2] & 0x3F) << 6) | ((int)(unsigned char)s[i + 3] & 0x3F);
            step = 4;
        }
        stbtt_aligned_quad q;
        float xp = x, yp = yb;
        int ai = glyph_index_arab(cp);
        if (f->has_arab_pack && ai >= 0)
            stbtt_GetPackedQuad(f->pch_arab, ATLAS_W, ATLAS_H, ai, &xp, &yp, &q, 0);
        else {
            int gi = glyph_index_latin(cp);
            stbtt_GetPackedQuad(f->pch, ATLAS_W, ATLAS_H, gi, &xp, &yp, &q, 0);
        }
        float y0 = q.y0, y1 = q.y1, t0 = q.t0, t1 = q.t1;
        if (y0 > y1) {
            float t = y0;
            y0 = y1;
            y1 = t;
            t = t0;
            t0 = t1;
            t1 = t;
        }
        push_quad_tex(f, q.x0, y0, q.x1, y1, q.s0, t0, q.s1, t1);
        x = xp;
        i += step;
    }
    if (out_width)
        *out_width = x - x0;
#endif
}

float font_text_width(FontGL *f, const char *s, size_t len) {
#ifdef CUB_SHAPER
    return raqm_line_width(f, s, len);
#else
    float x = 0;
    for (size_t i = 0; i < len;) {
        unsigned char c0 = (unsigned char)s[i];
        int cp = c0;
        size_t step = 1;
        if (c0 == '\t') {
            float tab = f->space_adv * 4.0f;
            x = (float)((int)(x / tab) + 1) * tab;
            i++;
            continue;
        }
        if (c0 < 0x80u) {
            cp = c0;
            step = 1;
        } else if ((c0 & 0xE0u) == 0xC0u && i + 1 < len) {
            cp = ((int)(c0 & 0x1Fu) << 6) | ((int)(s[i + 1] & 0x3F));
            step = 2;
        } else if ((c0 & 0xF0u) == 0xE0u && i + 2 < len) {
            cp = ((int)(c0 & 0x0Fu) << 12) | (((int)(unsigned char)s[i + 1] & 0x3F) << 6) |
                 ((int)(unsigned char)s[i + 2] & 0x3F);
            step = 3;
        } else if ((c0 & 0xF8u) == 0xF0u && i + 3 < len) {
            cp = ((int)(c0 & 0x07u) << 18) | (((int)(unsigned char)s[i + 1] & 0x3F) << 12) |
                 (((int)(unsigned char)s[i + 2] & 0x3F) << 6) | ((int)(unsigned char)s[i + 3] & 0x3F);
            step = 4;
        }
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f->font, cp, &adv, &lsb);
        float scale = stbtt_ScaleForPixelHeight(&f->font, f->fs);
        x += adv * scale;
        i += step;
    }
    return x;
#endif
}

size_t font_hit_byte(FontGL *f, const char *s, size_t len, float local_x) {
#ifdef CUB_SHAPER
    return raqm_hit(f, s, len, local_x);
#else
    if (local_x <= 0)
        return 0;
    float x = 0;
    size_t last = 0;
    for (size_t i = 0; i < len;) {
        unsigned char c0 = (unsigned char)s[i];
        int cp = c0;
        size_t step = 1;
        if (c0 == '\t') {
            float tab = f->space_adv * 4.0f;
            float nx = (float)((int)(x / tab) + 1) * tab;
            if (local_x < x + (nx - x) * 0.5f)
                return i;
            x = nx;
            i++;
            last = i;
            continue;
        }
        if (c0 < 0x80u) {
            cp = c0;
            step = 1;
        } else if ((c0 & 0xE0u) == 0xC0u && i + 1 < len) {
            cp = ((int)(c0 & 0x1Fu) << 6) | ((int)(s[i + 1] & 0x3F));
            step = 2;
        } else if ((c0 & 0xF0u) == 0xE0u && i + 2 < len) {
            cp = ((int)(c0 & 0x0Fu) << 12) | (((int)(unsigned char)s[i + 1] & 0x3F) << 6) |
                 ((int)(unsigned char)s[i + 2] & 0x3F);
            step = 3;
        } else if ((c0 & 0xF8u) == 0xF0u && i + 3 < len) {
            cp = ((int)(c0 & 0x07u) << 18) | (((int)(unsigned char)s[i + 1] & 0x3F) << 12) |
                 (((int)(unsigned char)s[i + 2] & 0x3F) << 6) | ((int)(unsigned char)s[i + 3] & 0x3F);
            step = 4;
        }
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f->font, cp, &adv, &lsb);
        float scale = stbtt_ScaleForPixelHeight(&f->font, f->fs);
        float wch = adv * scale;
        if (local_x < x + wch * 0.5f)
            return i;
        x += wch;
        i += step;
        last = i;
    }
    return last > len ? len : last;
#endif
}

float font_caret_x_at_byte(FontGL *f, const char *s, size_t len, size_t byte_index) {
#ifdef CUB_SHAPER
    return raqm_caret_x(f, s, len, byte_index);
#else
    return font_text_width(f, s, byte_index > len ? len : byte_index);
#endif
}

void font_set_tint(FontGL *f, float r, float g, float b, float a) {
    if (!f) return;
    if (f->tr == r && f->tg == g && f->tb == b && f->ta == a)
        return;
    flush_tex(f);
    f->tr = r; f->tg = g; f->tb = b; f->ta = a;
}

void font_draw_filled_rect(FontGL *f, float x0, float y0, float x1, float y1, float r, float g, float b,
                           float a) {
    flush_tex(f);
    glUseProgram(f->solid_prog);
    glUniformMatrix4fv(f->uOrtho_solid, 1, GL_FALSE, f->ortho);
    float col[4] = {r, g, b, a};
    glUniform4fv(f->uColor, 1, col);
    float v[] = {x0, y0, x1, y0, x1, y1, x0, y0, x1, y1, x0, y1};
    glBindVertexArray(f->vao_solid);
    glBindBuffer(GL_ARRAY_BUFFER, f->vbo_solid);
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

void font_draw_caret(FontGL *f, float x, float y_top, float h, float blink) {
    if (blink < 0.5f)
        return;
    font_draw_filled_rect(f, x, y_top, x + 2.0f, y_top + h, 0.95f, 0.95f, 0.95f, 1.0f);
}
