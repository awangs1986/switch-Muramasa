/*
 * b04_font_stb.h - one portable TrueType glyph backend for both targets.
 *
 * The guest text engine never draws strings.  It asks GDI for a glyph bitmap
 * (GetGlyphOutlineA) and uploads that bitmap as a texture.  On Windows the
 * diagnostic host can forward those calls to real GDI, but the Switch build
 * has no GDI at all, so both targets need a rasterizer that lives in plain
 * C99 and answers exactly like GDI: same GLYPHMETRICS fields, same 4-byte
 * row alignment, same 0..64 gray levels for GGO_GRAY8_BITMAP.
 *
 * This module is that backend:
 *   - exact CP936 (GBK) -> UTF-16 via a generated static table
 *     (stb/cp936_to_ucs2.h), no code page state and no Win32 call,
 *   - stb_truetype v1.26 for the outlines (public domain / MIT),
 *   - GDI-compatible glyph metrics and bitmap formats,
 *   - the '@' (vertical) face behaviour GDI implements: the glyph is rotated
 *     90 degrees counter-clockwise and the metrics are rotated with it, so a
 *     four-column vertical page keeps the same geometry as the Win64 GDI run.
 *
 * The Windows x64 build uses real GDI by default and switches to this backend
 * when B04_FONT_BACKEND=stb.  The Switch ARM64 build always uses it.
 */
#ifndef B04_FONT_STB_H
#define B04_FONT_STB_H

#include <stdint.h>

/* GLYPHMETRICS, field for field, in guest 32-bit layout order. */
typedef struct {
    int32_t black_box_x;   /* gmBlackBoxX */
    int32_t black_box_y;   /* gmBlackBoxY */
    int32_t origin_x;      /* gmptGlyphOrigin.x */
    int32_t origin_y;      /* gmptGlyphOrigin.y */
    int32_t cell_inc_x;    /* gmCellIncX */
    int32_t cell_inc_y;    /* gmCellIncY */
} B04StbGlyph;

/* Bitmap formats, matching the GDI GetGlyphOutline constants. */
#define B04_STB_FMT_METRICS 0u
#define B04_STB_FMT_BITMAP 1u
#define B04_STB_FMT_GRAY2 4u
#define B04_STB_FMT_GRAY4 5u
#define B04_STB_FMT_GRAY8 6u

/* TEXTMETRICA fields the guest text engine actually reads. */
typedef struct {
    int32_t height;
    int32_t ascent;
    int32_t descent;
    int32_t internal_leading;
    int32_t external_leading;
    int32_t ave_char_width;
    int32_t max_char_width;
    int32_t weight;
    uint8_t charset;
} B04StbTextMetrics;

/* Load the font lazily.  0 = ready, negative = no font available. */
int b04_stbfont_ensure(void);

/* Non-zero once b04_stbfont_ensure() succeeded. */
int b04_stbfont_ready(void);

/* Human-readable description of where the outlines came from. */
const char *b04_stbfont_source(void);

/* Create a sized face.  `lf_height` mirrors LOGFONTA (negative = cell
 * height), `vertical` selects the '@' rotated face.  Returns a slot >= 0. */
int b04_stbfont_create(int32_t lf_height, int32_t weight, int vertical);

/* Release a face slot taken by b04_stbfont_create().
 *
 * The rasterizer keeps a fixed table of sized faces, and the guest creates
 * and DeleteObject()s fonts freely (the Chapter 1 scene code allocates a new
 * face per text object).  Without this call the table fills up after 32
 * fonts and the next CreateFontIndirectA fails, which is exactly the
 * FONTCREATE_FAIL / stalled Chapter 1 seen in PLANB-45. */
void b04_stbfont_release(int slot);

/* Glyph metrics for a CP936 code (single byte or packed lead<<8|trail).
 * Returns 0 on success and fills *out. */
int b04_stbfont_metrics(int slot, uint32_t cp936, B04StbGlyph *out);

/* Rasterize.  `format` is one of B04_STB_FMT_*.  When `out` is NULL or
 * `out_cap` is 0 only the required byte count is reported (a GDI size query).
 * Returns the byte count the format needs, or -1 when the code point has no
 * glyph.  For B04_STB_FMT_METRICS the return value is 0. */
int32_t b04_stbfont_glyph(int slot, uint32_t cp936, uint32_t format,
                          uint8_t *out, uint32_t out_cap);

/* Mode 1 skips the unused raster, mode 2 renders the reference.
 * expected is zero on any standard fallback (including a blank glyph). */
int32_t b04_stbfont_gray8_query(int slot,uint32_t cp936,unsigned mode,uint32_t *expected);

/* Fill the TEXTMETRICA shape for a slot. */
void b04_stbfont_text_metrics(int slot, B04StbTextMetrics *out);

/* CP936 -> UTF-16 through the generated exact table; 0xFFFD when invalid. */
uint16_t b04_stbfont_cp936_to_ucs2(uint32_t cp936);

/* UTF-8 rendering of a CP936 value for telemetry. */
const char *b04_stbfont_utf8(uint32_t cp936);

/* Running counters for the telemetry line. */
void b04_stbfont_stats(unsigned long *calls, unsigned long *mapped,
                       unsigned long *missing);

/* Release the Switch pl service and the font buffer. */
void b04_stbfont_shutdown(void);

/* PLANB T26 P1/P2: default-off glyph bitmap/shape cache diagnostics/self-check. */
void b04_stbfont_t26_report(void);
void b04_stbfont_t26_p2_report(void);
int b04_stbfont_p1_selftest(void);
int b04_stbfont_p2_selftest(void);

#endif /* B04_FONT_STB_H */
