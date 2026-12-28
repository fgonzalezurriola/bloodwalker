/* Glyph bitmaps from the user's fonts, through Fontconfig and FreeType. Every function returns 0,
 * a positive errno or one of the BW_FONT_ codes below. Nothing it returns points into a face. */
#include <errno.h>
#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    BW_FONT_NO_GLYPH = 30001, /* no face has the character */
    BW_FONT_NO_FONT = 30002,  /* Fontconfig knows no usable font */
    BW_FONT_BAD_BITMAP = 30003, /* not 8-bit grey, or of an impossible shape */
};

enum { STYLES = 3, FALLBACKS = 6, MAX_MISSING = 64, MAX_SIDE = 1024, MAX_SIZE_26_6 = 512 * 64 };

static const char *const STYLE_NAMES[STYLES] = { "sans-serif", "sans-serif:bold", "monospace" };

struct style {
    FT_Face primary;
    FT_Face fallback[FALLBACKS]; /* opened as characters call for them */
    int32_t fallbacks;
    uint32_t missing[MAX_MISSING]; /* codepoints known not to exist in any font */
    int32_t missing_count;
    bool open_failed;
};

struct fonts {
    FT_Library library;
    struct style style[STYLES];
};

static FT_Face open_face(struct fonts *f, FcPattern *font) {
    FcChar8 *file = NULL;
    int index = 0;
    FcBool scalable = FcTrue, color = FcFalse;
    if (FcPatternGetString(font, FC_FILE, 0, &file) != FcResultMatch) return NULL;
    if (FcPatternGetInteger(font, FC_INDEX, 0, &index) != FcResultMatch) index = 0;
    if (FcPatternGetBool(font, FC_SCALABLE, 0, &scalable) == FcResultMatch && !scalable) return NULL;
    if (FcPatternGetBool(font, FC_COLOR, 0, &color) == FcResultMatch && color) return NULL;
    FT_Face face = NULL;
    /* The index carries a variable font's named instance in its high half, as FreeType wants. */
    if (FT_New_Face(f->library, (const char *)file, index, &face) != 0) return NULL;
    if (!FT_IS_SCALABLE(face) || FT_Select_Charmap(face, FT_ENCODING_UNICODE) != 0) {
        FT_Done_Face(face);
        return NULL;
    }
    return face;
}

static FcPattern *make_pattern(FcConfig *cfg, const char *name) {
    FcPattern *pat = FcNameParse((const FcChar8 *)name);
    if (!pat) return NULL;
    FcPatternAddBool(pat, FC_SCALABLE, FcTrue);
    FcPatternAddBool(pat, FC_COLOR, FcFalse);
    if (!FcConfigSubstitute(cfg, pat, FcMatchPattern)) {
        FcPatternDestroy(pat);
        return NULL;
    }
    FcDefaultSubstitute(pat);
    return pat;
}

static bool open_style(struct fonts *f, FcConfig *cfg, struct style *s, const char *name) {
    FcPattern *pat = make_pattern(cfg, name);
    if (!pat) return false;
    FcResult result = FcResultNoMatch;
    FcPattern *best = FcFontMatch(cfg, pat, &result);
    FcPatternDestroy(pat);
    if (!best) return false;
    s->primary = open_face(f, best);
    FcPatternDestroy(best);
    return s->primary != NULL;
}

static pthread_mutex_t fc_mutex = PTHREAD_MUTEX_INITIALIZER;

static bool open_fallback_with_cfg(struct fonts *f, FcConfig *cfg, int32_t style_idx, uint32_t ch, FT_UInt *out_glyph,
                                   FT_Face *out_face) {
    struct style *s = &f->style[style_idx];
    if (s->fallbacks >= FALLBACKS) return false;
    FcPattern *pat = make_pattern(cfg, STYLE_NAMES[style_idx]);
    if (!pat) return false;
    FcResult result = FcResultNoMatch;
    FcFontSet *sorted = FcFontSort(cfg, pat, FcTrue, NULL, &result);
    bool found = false;
    if (sorted) {
        for (int i = 0; i < sorted->nfont; i++) {
            FcCharSet *has = NULL;
            FcPattern *font = sorted->fonts[i];
            if (FcPatternGetCharSet(font, FC_CHARSET, 0, &has) != FcResultMatch || !FcCharSetHasChar(has, ch))
                continue;
            FT_Face face = open_face(f, font);
            if (!face) continue;
            FT_UInt g = FT_Get_Char_Index(face, ch);
            if (g) {
                s->fallback[s->fallbacks++] = face;
                if (out_glyph) *out_glyph = g;
                if (out_face) *out_face = face;
                found = true;
                break;
            }
            FT_Done_Face(face);
        }
        FcFontSetDestroy(sorted);
    }
    FcPatternDestroy(pat);
    return found;
}

static bool ensure_primary(struct fonts *f, int32_t style_idx) {
    struct style *s = &f->style[style_idx];
    if (s->primary) return true;
    if (s->open_failed) return false;
    pthread_mutex_lock(&fc_mutex);
    FcConfig *cfg = FcInitLoadConfigAndFonts();
    bool ok = false;
    if (cfg) {
        ok = open_style(f, cfg, s, STYLE_NAMES[style_idx]);
        FcConfigDestroy(cfg);
        FcFini();
    }
    pthread_mutex_unlock(&fc_mutex);
    if (!ok) s->open_failed = true;
    return ok;
}

void bw_font_destroy(uint64_t handle) {
    struct fonts *f = (struct fonts *)(uintptr_t)handle;
    for (size_t i = 0; i < STYLES; i++) {
        struct style *s = &f->style[i];
        for (int32_t k = 0; k < s->fallbacks; k++) FT_Done_Face(s->fallback[k]);
        if (s->primary) FT_Done_Face(s->primary);
    }
    if (f->library) FT_Done_FreeType(f->library);
    free(f);
}

/* Opens the regular and bold faces plus the common UI symbol fallback; monospace opens on first
 * use. Fontconfig is finalized right afterwards so its multi-megabyte mmap caches stay out of RSS. */
int32_t bw_font_new(uint64_t *out) {
    *out = 0;
    struct fonts *f = calloc(1, sizeof *f);
    if (!f) return ENOMEM;
    int32_t err = 0;
    if (FT_Init_FreeType(&f->library) != 0) err = ENOMEM;
    if (!err) {
        pthread_mutex_lock(&fc_mutex);
        FcConfig *cfg = FcInitLoadConfigAndFonts();
        if (!cfg) {
            err = BW_FONT_NO_FONT;
        } else {
            for (size_t i = 0; i < 2 && !err; i++) {
                if (!open_style(f, cfg, &f->style[i], STYLE_NAMES[i])) err = BW_FONT_NO_FONT;
            }
            /* Pre-resolve the symbol fallback used by footer hints ('⏎' U+23CE) using the same
             * FcConfig so first draw does not reload Fontconfig. */
            if (!err && FT_Get_Char_Index(f->style[0].primary, 0x23CEu) == 0) {
                (void)open_fallback_with_cfg(f, cfg, 0, 0x23CEu, NULL, NULL);
            }
            FcConfigDestroy(cfg);
            FcFini();
        }
        pthread_mutex_unlock(&fc_mutex);
    }
    if (err) {
        bw_font_destroy((uint64_t)(uintptr_t)f);
        return err;
    }
    *out = (uint64_t)(uintptr_t)f;
    return 0;
}

static bool is_known_missing(const struct style *s, uint32_t ch) {
    for (int32_t i = 0; i < s->missing_count; i++) {
        if (s->missing[i] == ch) return true;
    }
    return false;
}

static void remember_missing(struct style *s, uint32_t ch) {
    if (s->missing_count < MAX_MISSING) s->missing[s->missing_count++] = ch;
}

/* The face to draw `ch` with, and its glyph there. Fontconfig is loaded transiently only when a
 * character is missing from the primary and already-opened fallback faces, then finalized right
 * away so fontconfig's cache mappings do not linger in resident memory. */
static FT_Face find_face(struct fonts *f, int32_t style_idx, uint32_t ch, FT_UInt *glyph) {
    if (!ensure_primary(f, style_idx)) return NULL;
    struct style *s = &f->style[style_idx];
    *glyph = FT_Get_Char_Index(s->primary, ch);
    if (*glyph) return s->primary;
    for (int32_t i = 0; i < s->fallbacks; i++) {
        *glyph = FT_Get_Char_Index(s->fallback[i], ch);
        if (*glyph) return s->fallback[i];
    }
    if (s->fallbacks >= FALLBACKS || is_known_missing(s, ch)) return NULL;
    FT_Face found = NULL;
    pthread_mutex_lock(&fc_mutex);
    FcConfig *cfg = FcInitLoadConfigAndFonts();
    if (cfg) {
        (void)open_fallback_with_cfg(f, cfg, style_idx, ch, glyph, &found);
        FcConfigDestroy(cfg);
        FcFini();
    }
    pthread_mutex_unlock(&fc_mutex);
    if (!found) remember_missing(s, ch);
    return found;
}

static bool good_size(int32_t style, int32_t size) { return style >= 0 && style < STYLES && size >= 64 && size <= MAX_SIZE_26_6; }

/* Draws one character at `size` pixels per em, in 26.6 fixed point. `metrics` is width, height,
 * left bearing, top above the baseline, advance in 26.6. `alpha` receives width * height bytes
 * without padding, or nothing with ERANGE when `cap` is less than that. */
int32_t bw_font_rasterize(uint64_t handle, int32_t style, uint32_t ch, int32_t size, int32_t *metrics, uint8_t *alpha,
                          size_t cap) {
    struct fonts *f = (struct fonts *)(uintptr_t)handle;
    memset(metrics, 0, 5 * sizeof *metrics);
    if (!good_size(style, size)) return EINVAL;
    FT_UInt glyph = 0;
    FT_Face face = find_face(f, style, ch, &glyph);
    if (!face) return BW_FONT_NO_GLYPH;
    if (FT_Set_Char_Size(face, 0, size, 72, 72) != 0) return EIO;
    if (FT_Load_Glyph(face, glyph, FT_LOAD_TARGET_LIGHT | FT_LOAD_NO_BITMAP) != 0) return EIO;
    if (FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL) != 0) return EIO;
    const FT_GlyphSlot slot = face->glyph;
    const FT_Bitmap *b = &slot->bitmap;
    metrics[4] = (int32_t)(slot->linearHoriAdvance >> 10); /* 16.16, before hinting */
    if (b->width == 0 || b->rows == 0) return 0;
    if (b->pixel_mode != FT_PIXEL_MODE_GRAY || b->num_grays != 256 || b->pitch < 0 || (unsigned)b->pitch < b->width ||
        b->width > MAX_SIDE || b->rows > MAX_SIDE || !b->buffer)
        return BW_FONT_BAD_BITMAP;
    size_t w = b->width, h = b->rows;
    if (w * h > cap) return ERANGE;
    for (size_t y = 0; y < h; y++) memcpy(alpha + y * w, b->buffer + y * (size_t)b->pitch, w);
    metrics[0] = (int32_t)w;
    metrics[1] = (int32_t)h;
    metrics[2] = slot->bitmap_left;
    metrics[3] = slot->bitmap_top;
    return 0;
}

/* Ascender, descender (negative) and capital height of a style's primary face, in 26.6. */
int32_t bw_font_line(uint64_t handle, int32_t style, int32_t size, int32_t *out) {
    struct fonts *f = (struct fonts *)(uintptr_t)handle;
    memset(out, 0, 3 * sizeof *out);
    if (!good_size(style, size)) return EINVAL;
    if (!ensure_primary(f, style)) return BW_FONT_NO_FONT;
    FT_Face face = f->style[style].primary;
    if (FT_Set_Char_Size(face, 0, size, 72, 72) != 0) return EIO;
    out[0] = (int32_t)face->size->metrics.ascender;
    out[1] = (int32_t)face->size->metrics.descender;
    if (FT_Load_Char(face, 'H', FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) return EIO;
    out[2] = (int32_t)face->glyph->metrics.height;
    return 0;
}
