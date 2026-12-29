#ifndef ENGINE_UI_DIALOGUE_CONSUMER_H
#define ENGINE_UI_DIALOGUE_CONSUMER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Pure C11 narrow consumer for ticket 29 (names and long dialogue).
 *
 * The module models CP936/GBK double-byte text without decoding glyphs into
 * Unicode: one CP936 pair is kept byte-for-byte as one two-cell glyph, while
 * printable ASCII is one one-cell glyph.  Geometry and timing are caller
 * supplied logical values; there is no clock, allocator, renderer, or device
 * dependency.  All outputs are fixed-capacity and owned by the caller.
 */

#define DLG_MAX_LINES 8u
#define DLG_MAX_PAGE_GLYPHS 128u
#define DLG_MAX_TEXT_BYTES 512u
#define DLG_MAX_PAGES 128u
#define DLG_MAX_NAME_GLYPHS 24u
#define DLG_MAX_NAME_BYTES 32u

typedef enum DlgStatus {
    DLG_OK = 0,
    DLG_ERR_ARGUMENT = 1,
    DLG_ERR_STATE = 2,
    DLG_ERR_ENCODING = 3,
    DLG_ERR_BOX_TOO_NARROW = 4,
    DLG_ERR_TEXT_OVERFLOW = 5,
    DLG_ERR_NAME_OVERFLOW = 6,
    DLG_ERR_GEOMETRY = 7,
    DLG_ERR_CAPACITY = 8
} DlgStatus;

typedef struct DlgGlyph {
    uint32_t source_offset; /* byte offset in the slice passed to the function */
    uint8_t bytes[2];
    uint8_t byte_len;       /* 1 or 2 */
    uint8_t cells;          /* 1 or 2 display cells */
} DlgGlyph;

typedef struct DlgLine {
    uint32_t first_glyph;
    uint32_t glyph_count;
    uint32_t cells;
} DlgLine;

typedef struct DlgLayout {
    DlgGlyph glyphs[DLG_MAX_PAGE_GLYPHS];
    DlgLine lines[DLG_MAX_LINES];
    uint32_t glyph_count;
    uint32_t line_count;
    uint32_t max_cells;
    uint32_t source_bytes;
} DlgLayout;

typedef struct DlgPage {
    size_t byte_offset;
    size_t byte_len;
    uint32_t glyph_count;
} DlgPage;

typedef struct DlgRect {
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
} DlgRect;

typedef struct DlgPlacedGlyph {
    DlgGlyph glyph;
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
    uint32_t row;
    uint32_t baseline;
} DlgPlacedGlyph;

typedef struct DlgConfig {
    uint32_t canvas_w;
    uint32_t canvas_h;
    DlgRect text_box;
    uint32_t name_x;
    uint32_t name_y;
    uint32_t cell_w;
    uint32_t cell_h;
    uint32_t line_height;   /* must be >= cell_h */
    uint32_t name_pad;
    uint32_t chars_per_page; /* "same display count": visible glyphs per page */
} DlgConfig;

typedef struct DlgNameState {
    DlgPlacedGlyph glyphs[DLG_MAX_NAME_GLYPHS];
    uint32_t glyph_count;
    uint32_t byte_len;
    uint8_t bytes[DLG_MAX_NAME_BYTES];
    DlgRect rect;            /* zero-sized when the name is empty */
    uint32_t generation;
} DlgNameState;

typedef struct DlgSession {
    DlgConfig config;
    uint8_t initialized;
    uint8_t active;
    uint8_t completed;
    uint8_t reserved;
    DlgNameState name;
    uint8_t text[DLG_MAX_TEXT_BYTES];
    uint32_t text_size;
    DlgPage pages[DLG_MAX_PAGES];
    uint32_t page_count;
    uint32_t page_index;
    DlgLayout layout;
    DlgPlacedGlyph placed[DLG_MAX_PAGE_GLYPHS];
    uint32_t placed_count;
    uint32_t normal_advances;
    uint32_t fast_forward_calls;
    uint32_t fast_pages_advanced;
    uint32_t page_steps;
    uint32_t name_clears;
} DlgSession;

/* Decode exactly one CP936 glyph at offset.  A lead byte 0x81..0xFE must be
 * followed by a valid trail byte 0x40..0xFE excluding 0x7F; the pair is never
 * split.  0x80 is accepted as a one-cell single-byte glyph.  Control bytes,
 * 0xFF, bad trails, and truncated pairs return DLG_ERR_ENCODING. */
DlgStatus dlg_decode_next(const uint8_t *text, size_t len, size_t offset,
                          DlgGlyph *glyph, size_t *next_offset);

void dlg_layout_clear(DlgLayout *layout);

/* Wrap CP936 text by display cells.  max_cols is the usable cell width and
 * max_rows is the maximum number of lines in the box.  Explicit CR/LF ends a
 * line; a double-cell glyph that does not fit wraps whole to the next line.
 * On any error the output layout is fully cleared. */
DlgStatus dlg_wrap(const uint8_t *text, size_t len, uint32_t max_cols,
                   uint32_t max_rows, DlgLayout *layout);

/* Slice text into pages containing at most chars_per_page visible glyphs.
 * Newline bytes are attached to the page being built and are not counted as
 * visible glyphs.  Page slices are contiguous, non-overlapping, and reproduce
 * the input bytes exactly when concatenated. */
DlgStatus dlg_make_pages(const uint8_t *text, size_t len,
                         uint32_t chars_per_page, DlgPage *pages,
                         uint32_t page_capacity, uint32_t *page_count);

DlgStatus dlg_init(DlgSession *session, const DlgConfig *config);

/* Transactionally switch the name box.  A successful switch clears every old
 * name glyph, validates the new CP936 name, and rejects geometry that leaves
 * the canvas or intersects the dialogue box without changing prior state. */
DlgStatus dlg_set_name(DlgSession *session, const uint8_t *name,
                       size_t name_len);

/* Transactionally start a dialogue line with the given speaker and text.
 * Every page is wrapped and bounds-checked before the previous line is
 * replaced.  Text must be non-empty and fit DLG_MAX_TEXT_BYTES. */
DlgStatus dlg_begin(DlgSession *session, const uint8_t *name, size_t name_len,
                    const uint8_t *text, size_t text_len);

/* Advance one page.  *advanced is 1 when moving to another page and 0 when
 * the final page is dismissed (which sets completed).  Calling again after
 * completion returns DLG_ERR_STATE. */
DlgStatus dlg_advance(DlgSession *session, int *advanced);

/* Fast-forward through the exact same page-step path and final page state as
 * repeated dlg_advance calls.  pages_advanced counts page-to-page transitions
 * (not the final dismissal); page_steps includes both paths identically. */
DlgStatus dlg_fast_forward(DlgSession *session, uint32_t *pages_advanced);

int dlg_is_completed(const DlgSession *session);

#ifdef __cplusplus
}
#endif

#endif
