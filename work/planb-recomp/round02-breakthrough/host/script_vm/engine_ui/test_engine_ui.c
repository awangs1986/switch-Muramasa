#include <stdio.h>
#include <string.h>

#include "dialogue_consumer.h"
#include "input_consumer.h"
#include "motion_consumer.h"

static unsigned g_checks = 0u;
static unsigned g_cases = 0u;
static const char *g_case = "";

#define CHECK(condition)                                                     \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(condition)) {                                                  \
            fprintf(stderr, "FAIL case=%s line=%d check=%s\n", g_case,       \
                    __LINE__, #condition);                                   \
            return 1;                                                        \
        }                                                                    \
    } while (0)

#define CHECK_U32(actual, expected)                                          \
    do {                                                                     \
        unsigned long long a_ = (unsigned long long)(actual);                \
        unsigned long long e_ = (unsigned long long)(expected);              \
        ++g_checks;                                                          \
        if (a_ != e_) {                                                      \
            fprintf(stderr,                                                  \
                    "FAIL case=%s line=%d %s=%llu expected=%llu\n", g_case,  \
                    __LINE__, #actual, a_, e_);                              \
            return 1;                                                        \
        }                                                                    \
    } while (0)

#define CHECK_I32(actual, expected)                                          \
    do {                                                                     \
        long long a_ = (long long)(actual);                                  \
        long long e_ = (long long)(expected);                                \
        ++g_checks;                                                          \
        if (a_ != e_) {                                                      \
            fprintf(stderr,                                                  \
                    "FAIL case=%s line=%d %s=%lld expected=%lld\n", g_case,  \
                    __LINE__, #actual, a_, e_);                              \
            return 1;                                                        \
        }                                                                    \
    } while (0)

static int rects_disjoint(DlgRect a, DlgRect b)
{
    unsigned long long ax2 = (unsigned long long)a.x + a.w;
    unsigned long long ay2 = (unsigned long long)a.y + a.h;
    unsigned long long bx2 = (unsigned long long)b.x + b.w;
    unsigned long long by2 = (unsigned long long)b.y + b.h;

    if (a.w == 0u || a.h == 0u || b.w == 0u || b.h == 0u)
        return 1;
    return !((unsigned long long)a.x < bx2 &&
             (unsigned long long)b.x < ax2 &&
             (unsigned long long)a.y < by2 &&
             (unsigned long long)b.y < ay2);
}

static int rect_inside_canvas(DlgRect r, uint32_t canvas_w,
                              uint32_t canvas_h)
{
    unsigned long long rw = (unsigned long long)r.x + r.w;
    unsigned long long rh = (unsigned long long)r.y + r.h;

    if (r.w == 0u || r.h == 0u)
        return 1;
    return rw <= (unsigned long long)canvas_w &&
           rh <= (unsigned long long)canvas_h;
}

static DlgRect placed_rect(const DlgPlacedGlyph *glyph)
{
    DlgRect rect;

    rect.x = glyph->x;
    rect.y = glyph->y;
    rect.w = glyph->w;
    rect.h = glyph->h;
    return rect;
}

static int placed_in_box(const DlgPlacedGlyph *placed, uint32_t count,
                         DlgRect box)
{
    uint64_t right = (uint64_t)box.x + box.w;
    uint64_t bottom = (uint64_t)box.y + box.h;
    uint32_t i;

    for (i = 0u; i < count; ++i) {
        uint64_t x2 = (uint64_t)placed[i].x + placed[i].w;
        uint64_t y2 = (uint64_t)placed[i].y + placed[i].h;

        if (placed[i].x < box.x || placed[i].y < box.y ||
            x2 > right || y2 > bottom)
            return 0;
        if (placed[i].baseline != placed[i].y + placed[i].h)
            return 0;
    }
    return 1;
}

static int placed_no_overlap(const DlgPlacedGlyph *placed, uint32_t count)
{
    uint32_t i;
    uint32_t j;

    for (i = 0u; i < count; ++i) {
        for (j = i + 1u; j < count; ++j) {
            if (!rects_disjoint(placed_rect(&placed[i]),
                                placed_rect(&placed[j])))
                return 0;
        }
    }
    return 1;
}

static int placed_match_bytes(const DlgPlacedGlyph *placed, uint32_t count,
                              const uint8_t *expected, size_t expected_len)
{
    size_t offset = 0u;
    uint32_t i;

    for (i = 0u; i < count; ++i) {
        size_t glyph_len = (size_t)placed[i].glyph.byte_len;
        if (glyph_len == 0u || offset + glyph_len > expected_len)
            return 0;
        if (memcmp(placed[i].glyph.bytes, expected + offset, glyph_len) != 0)
            return 0;
        offset += glyph_len;
    }
    return offset == expected_len;
}

static DlgConfig default_dialogue_config(void)
{
    DlgConfig config;

    memset(&config, 0, sizeof(config));
    config.canvas_w = 320u;
    config.canvas_h = 180u;
    config.text_box.x = 10u;
    config.text_box.y = 50u;
    config.text_box.w = 64u;
    config.text_box.h = 48u;
    config.name_x = 10u;
    config.name_y = 10u;
    config.cell_w = 8u;
    config.cell_h = 16u;
    config.line_height = 16u;
    config.name_pad = 4u;
    config.chars_per_page = 5u;
    return config;
}

static int case_dialogue_decode_and_wrap(void)
{
    static const uint8_t pair[] = {0xD6u, 0xD0u};
    static const uint8_t trail40[] = {0xD6u, 0x40u};
    static const uint8_t bad_trail[] = {0xD6u, 0x7Fu};
    static const uint8_t truncated[] = {0xD6u};
    static const uint8_t invalid_ff[] = {0xFFu};
    static const uint8_t control[] = {0x01u};
    static const uint8_t mixed[] = {
        'A', 'B', 0xD6u, 0xD0u, 0xCEu, 0xC4u
    };
    static const uint8_t crlf[] = {
        'A', '\r', '\n', 'B', '\n', 'C'
    };
    static const uint8_t three_wide[] = {
        0xD6u, 0xD0u, 0xCEu, 0xC4u, 0xB0u, 0xA2u
    };
    DlgGlyph glyph;
    DlgLayout layout;
    size_t next = 0u;
    DlgStatus status;

    g_case = "dialogue_decode_and_wrap";
    CHECK(dlg_decode_next(pair, sizeof(pair), 0u, &glyph, &next) == DLG_OK);
    CHECK_U32(glyph.source_offset, 0u);
    CHECK_U32(glyph.byte_len, 2u);
    CHECK_U32(glyph.cells, 2u);
    CHECK(glyph.bytes[0] == 0xD6u && glyph.bytes[1] == 0xD0u);
    CHECK_U32(next, 2u);

    CHECK(dlg_decode_next((const uint8_t *)"A", 1u, 0u, &glyph, &next) ==
          DLG_OK);
    CHECK_U32(glyph.byte_len, 1u);
    CHECK_U32(glyph.cells, 1u);
    CHECK(glyph.bytes[0] == 'A');

    {
        static const uint8_t euro[] = {0x80u};
        CHECK(dlg_decode_next(euro, sizeof(euro), 0u, &glyph, &next) ==
              DLG_OK);
        CHECK_U32(glyph.byte_len, 1u);
        CHECK_U32(glyph.cells, 1u);
    }

    CHECK(dlg_decode_next(trail40, sizeof(trail40), 0u, &glyph, &next) ==
          DLG_OK);
    CHECK_U32(glyph.byte_len, 2u);
    CHECK(dlg_decode_next(bad_trail, sizeof(bad_trail), 0u, &glyph, &next) ==
          DLG_ERR_ENCODING);
    CHECK(dlg_decode_next(truncated, sizeof(truncated), 0u, &glyph, &next) ==
          DLG_ERR_ENCODING);
    CHECK(dlg_decode_next(invalid_ff, sizeof(invalid_ff), 0u, &glyph, &next) ==
          DLG_ERR_ENCODING);
    CHECK(dlg_decode_next(control, sizeof(control), 0u, &glyph, &next) ==
          DLG_ERR_ENCODING);
    CHECK(dlg_decode_next(pair, sizeof(pair), 2u, &glyph, &next) ==
          DLG_ERR_ARGUMENT);

    status = dlg_wrap(mixed, sizeof(mixed), 5u, 2u, &layout);
    CHECK(status == DLG_OK);
    CHECK_U32(layout.glyph_count, 4u);
    CHECK_U32(layout.line_count, 2u);
    CHECK_U32(layout.max_cells, 4u);
    CHECK_U32(layout.lines[0].first_glyph, 0u);
    CHECK_U32(layout.lines[0].glyph_count, 3u);
    CHECK_U32(layout.lines[0].cells, 4u);
    CHECK_U32(layout.lines[1].first_glyph, 3u);
    CHECK_U32(layout.lines[1].glyph_count, 1u);
    CHECK_U32(layout.lines[1].cells, 2u);
    CHECK_U32(layout.glyphs[0].bytes[0], 'A');
    CHECK_U32(layout.glyphs[1].bytes[0], 'B');
    CHECK_U32(layout.glyphs[2].source_offset, 2u);
    CHECK(layout.glyphs[2].bytes[0] == 0xD6u &&
          layout.glyphs[2].bytes[1] == 0xD0u);
    CHECK_U32(layout.glyphs[3].source_offset, 4u);
    CHECK(layout.glyphs[3].bytes[0] == 0xCEu &&
          layout.glyphs[3].bytes[1] == 0xC4u);

    CHECK(dlg_wrap(crlf, sizeof(crlf), 8u, 3u, &layout) == DLG_OK);
    CHECK_U32(layout.glyph_count, 3u);
    CHECK_U32(layout.line_count, 3u);
    CHECK_U32(layout.lines[0].glyph_count, 1u);
    CHECK_U32(layout.lines[1].glyph_count, 1u);
    CHECK_U32(layout.lines[2].glyph_count, 1u);
    CHECK_U32(layout.glyphs[0].source_offset, 0u);
    CHECK_U32(layout.glyphs[1].source_offset, 3u);
    CHECK_U32(layout.glyphs[2].source_offset, 5u);

    CHECK(dlg_wrap(mixed, sizeof(mixed), 1u, 2u, &layout) ==
          DLG_ERR_BOX_TOO_NARROW);
    CHECK_U32(layout.glyph_count, 0u);
    CHECK_U32(layout.line_count, 0u);

    CHECK(dlg_wrap(three_wide, sizeof(three_wide), 4u, 1u, &layout) ==
          DLG_ERR_TEXT_OVERFLOW);
    CHECK_U32(layout.glyph_count, 0u);
    CHECK_U32(layout.line_count, 0u);

    CHECK(dlg_wrap(NULL, 0u, 4u, 2u, &layout) == DLG_OK);
    CHECK_U32(layout.glyph_count, 0u);
    CHECK_U32(layout.line_count, 0u);
    return 0;
}

static int case_dialogue_pages(void)
{
    static const uint8_t text[] = {
        0xD6u, 0xD0u, 'A', 0xCEu, 0xC4u, '\n',
        0xB0u, 0xA2u, 'B', 0xC3u, 0xFBu, 'C'
    };
    static const uint8_t bad[] = {0xD6u};
    DlgPage pages[8];
    uint32_t page_count = 99u;
    uint32_t i;

    g_case = "dialogue_pages";
    CHECK(dlg_make_pages(text, sizeof(text), 3u, pages, 8u, &page_count) ==
          DLG_OK);
    CHECK_U32(page_count, 3u);
    CHECK_U32(pages[0].byte_offset, 0u);
    CHECK_U32(pages[0].byte_len, 6u);
    CHECK_U32(pages[0].glyph_count, 3u);
    CHECK_U32(pages[1].byte_offset, 6u);
    CHECK_U32(pages[1].byte_len, 5u);
    CHECK_U32(pages[1].glyph_count, 3u);
    CHECK_U32(pages[2].byte_offset, 11u);
    CHECK_U32(pages[2].byte_len, 1u);
    CHECK_U32(pages[2].glyph_count, 1u);

    for (i = 0u; i < page_count; ++i) {
        DlgLayout layout;
        DlgStatus status = dlg_wrap(text + pages[i].byte_offset,
                                    pages[i].byte_len, 8u, 2u, &layout);
        CHECK(status == DLG_OK);
        CHECK_U32(layout.glyph_count, pages[i].glyph_count);
        if (i + 1u < page_count) {
            CHECK(pages[i].byte_offset + pages[i].byte_len ==
                  pages[i + 1u].byte_offset);
        }
    }
    CHECK(pages[page_count - 1u].byte_offset +
              pages[page_count - 1u].byte_len ==
          sizeof(text));

    CHECK(dlg_make_pages(text, sizeof(text), 3u, pages, 2u, &page_count) ==
          DLG_ERR_CAPACITY);
    CHECK_U32(page_count, 0u);
    CHECK(dlg_make_pages(bad, sizeof(bad), 3u, pages, 8u, &page_count) ==
          DLG_ERR_ENCODING);
    CHECK_U32(page_count, 0u);
    return 0;
}

static int case_dialogue_names(void)
{
    static const uint8_t name_zh[] = {0xD0u, 0xD5u, 0xC3u, 0xFBu};
    static const uint8_t bad_name[] = {0xD0u};
    static const uint8_t long_name[] = {
        'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A',
        'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A', 'A'
    };
    DlgConfig config = default_dialogue_config();
    DlgSession session;
    uint32_t i;

    g_case = "dialogue_names";
    CHECK(dlg_init(&session, &config) == DLG_OK);
    CHECK_U32(session.name.glyph_count, 0u);
    CHECK(dlg_set_name(&session, name_zh, sizeof(name_zh)) == DLG_OK);
    CHECK_U32(session.name.glyph_count, 2u);
    CHECK_U32(session.name.generation, 1u);
    CHECK_U32(session.name_clears, 0u);
    CHECK_U32(session.name.rect.x, 10u);
    CHECK_U32(session.name.rect.y, 10u);
    CHECK_U32(session.name.rect.w, 40u);
    CHECK_U32(session.name.rect.h, 24u);
    CHECK(rect_inside_canvas(session.name.rect, config.canvas_w,
                             config.canvas_h));
    CHECK(rects_disjoint(session.name.rect, config.text_box));
    CHECK_U32(session.name.glyphs[0].x, 14u);
    CHECK_U32(session.name.glyphs[0].y, 14u);
    CHECK_U32(session.name.glyphs[0].w, 16u);
    CHECK_U32(session.name.glyphs[1].x, 30u);
    CHECK(session.name.glyphs[0].glyph.bytes[0] == 0xD0u &&
          session.name.glyphs[0].glyph.bytes[1] == 0xD5u);
    CHECK(session.name.glyphs[1].glyph.bytes[0] == 0xC3u &&
          session.name.glyphs[1].glyph.bytes[1] == 0xFBu);
    CHECK(placed_no_overlap(session.name.glyphs,
                            session.name.glyph_count));

    CHECK(dlg_set_name(&session, (const uint8_t *)"Bob", 3u) == DLG_OK);
    CHECK_U32(session.name.glyph_count, 3u);
    CHECK_U32(session.name.generation, 2u);
    CHECK_U32(session.name_clears, 1u);
    CHECK_U32(session.name.rect.w, 32u);
    CHECK(placed_match_bytes(session.name.glyphs, session.name.glyph_count,
                             (const uint8_t *)"Bob", 3u));
    for (i = 0u; i < session.name.glyph_count; ++i) {
        CHECK_U32(session.name.glyphs[i].w, 8u);
        CHECK(session.name.glyphs[i].glyph.cells == 1u);
        CHECK(session.name.glyphs[i].glyph.bytes[0] != 0xD0u);
    }
    CHECK(placed_no_overlap(session.name.glyphs,
                            session.name.glyph_count));
    CHECK(rect_inside_canvas(session.name.rect, config.canvas_w,
                             config.canvas_h));
    CHECK(rects_disjoint(session.name.rect, config.text_box));

    CHECK(dlg_set_name(&session, bad_name, sizeof(bad_name)) ==
          DLG_ERR_ENCODING);
    CHECK_U32(session.name.generation, 2u);
    CHECK_U32(session.name.glyph_count, 3u);
    CHECK(placed_match_bytes(session.name.glyphs, session.name.glyph_count,
                             (const uint8_t *)"Bob", 3u));
    CHECK(dlg_set_name(&session, long_name, sizeof(long_name)) ==
          DLG_ERR_NAME_OVERFLOW);
    CHECK_U32(session.name.generation, 2u);
    CHECK_U32(session.name.glyph_count, 3u);

    CHECK(dlg_set_name(&session, NULL, 0u) == DLG_OK);
    CHECK_U32(session.name.glyph_count, 0u);
    CHECK_U32(session.name.generation, 3u);
    CHECK_U32(session.name_clears, 2u);
    CHECK_U32(session.name.rect.w, 0u);
    CHECK_U32(session.name.rect.h, 0u);

    {
        DlgConfig overlap = default_dialogue_config();
        DlgSession bad;
        overlap.name_y = 38u;
        CHECK(dlg_init(&bad, &overlap) == DLG_OK);
        CHECK(dlg_set_name(&bad, (const uint8_t *)"A", 1u) ==
              DLG_ERR_GEOMETRY);
        CHECK_U32(bad.name.glyph_count, 0u);
        CHECK_U32(bad.name.generation, 0u);
    }
    return 0;
}

static int case_dialogue_long_paging_and_fast_forward(void)
{
    static const uint8_t name_a[] = {0xB0u, 0xA2u, 0xB3u, 0xCEu};
    static const uint8_t name_xin[] = {0xD0u, 0xC2u};
    static const uint8_t malformed[] = {0xD6u};
    DlgConfig config = default_dialogue_config();
    uint8_t long_text[28];
    DlgSession base;
    DlgSession normal;
    DlgSession fast;
    DlgSession snapshot;
    uint32_t i;
    uint32_t pages_advanced = 0u;
    int advanced = -1;

    g_case = "dialogue_long_paging_and_fast_forward";
    for (i = 0u; i < 14u; ++i) {
        if ((i & 1u) == 0u) {
            long_text[i * 2u] = 0xD6u;
            long_text[i * 2u + 1u] = 0xD0u;
        } else {
            long_text[i * 2u] = 0xCEu;
            long_text[i * 2u + 1u] = 0xC4u;
        }
    }

    CHECK(dlg_init(&base, &config) == DLG_OK);
    CHECK(dlg_begin(&base, name_a, sizeof(name_a), long_text,
                    sizeof(long_text)) == DLG_OK);
    CHECK_U32(base.page_count, 3u);
    CHECK_U32(base.page_index, 0u);
    CHECK_U32(base.completed, 0u);
    CHECK_U32(base.placed_count, 5u);
    CHECK_U32(base.layout.glyph_count, 5u);
    CHECK_U32(base.layout.line_count, 2u);
    CHECK_U32(base.name.glyph_count, 2u);
    CHECK_U32(base.name_clears, 0u);
    CHECK(placed_match_bytes(base.placed, base.placed_count, long_text, 10u));
    CHECK(placed_in_box(base.placed, base.placed_count, config.text_box));
    CHECK(placed_no_overlap(base.placed, base.placed_count));
    CHECK_U32(base.placed[0].x, 10u);
    CHECK_U32(base.placed[0].y, 50u);
    CHECK_U32(base.placed[0].w, 16u);
    CHECK_U32(base.placed[3].x, 58u);
    CHECK_U32(base.placed[4].x, 10u);
    CHECK_U32(base.placed[4].y, 66u);
    CHECK_U32(base.placed[4].row, 1u);
    for (i = 0u; i < base.placed_count; ++i) {
        CHECK_U32(base.placed[i].glyph.byte_len, 2u);
        CHECK_U32(base.placed[i].glyph.cells, 2u);
    }

    snapshot = base;
    CHECK(dlg_begin(&base, name_xin, sizeof(name_xin), malformed,
                    sizeof(malformed)) == DLG_ERR_ENCODING);
    CHECK(memcmp(&base, &snapshot, sizeof(base)) == 0);

    normal = base;
    fast = base;

    CHECK(dlg_advance(&normal, &advanced) == DLG_OK);
    CHECK_I32(advanced, 1);
    CHECK_U32(normal.page_index, 1u);
    CHECK_U32(normal.page_steps, 1u);
    CHECK_U32(normal.normal_advances, 1u);
    CHECK(placed_match_bytes(normal.placed, normal.placed_count,
                             long_text + 10u, 10u));
    CHECK(placed_in_box(normal.placed, normal.placed_count,
                        config.text_box));
    CHECK(placed_no_overlap(normal.placed, normal.placed_count));

    CHECK(dlg_advance(&normal, &advanced) == DLG_OK);
    CHECK_I32(advanced, 1);
    CHECK_U32(normal.page_index, 2u);
    CHECK_U32(normal.page_steps, 2u);
    CHECK_U32(normal.normal_advances, 2u);
    CHECK_U32(normal.placed_count, 4u);
    CHECK(placed_match_bytes(normal.placed, normal.placed_count,
                             long_text + 20u, 8u));
    CHECK(placed_in_box(normal.placed, normal.placed_count,
                        config.text_box));
    CHECK(placed_no_overlap(normal.placed, normal.placed_count));

    CHECK(dlg_advance(&normal, &advanced) == DLG_OK);
    CHECK_I32(advanced, 0);
    CHECK_U32(normal.completed, 1u);
    CHECK_U32(normal.page_steps, 3u);
    CHECK_U32(normal.normal_advances, 3u);
    CHECK(dlg_is_completed(&normal));
    CHECK(dlg_advance(&normal, &advanced) == DLG_ERR_STATE);

    CHECK(dlg_fast_forward(&fast, &pages_advanced) == DLG_OK);
    CHECK_U32(pages_advanced, 2u);
    CHECK_U32(fast.fast_forward_calls, 1u);
    CHECK_U32(fast.fast_pages_advanced, 2u);
    CHECK_U32(fast.normal_advances, 0u);
    CHECK_U32(fast.completed, normal.completed);
    CHECK_U32(fast.page_index, normal.page_index);
    CHECK_U32(fast.page_count, normal.page_count);
    CHECK_U32(fast.page_steps, normal.page_steps);
    CHECK_U32(fast.placed_count, normal.placed_count);
    CHECK_U32(fast.layout.glyph_count, normal.layout.glyph_count);
    CHECK(memcmp(fast.text, normal.text, normal.text_size) == 0);
    CHECK(memcmp(&fast.layout, &normal.layout, sizeof(fast.layout)) == 0);
    CHECK(memcmp(fast.placed, normal.placed,
                 sizeof(fast.placed[0]) * fast.placed_count) == 0);
    CHECK(dlg_is_completed(&fast));
    CHECK(dlg_fast_forward(&fast, &pages_advanced) == DLG_ERR_STATE);

    /* Switch speaker while the same long line is displayed: old name glyphs
     * are gone, name remains disjoint, and the page layout is untouched. */
    snapshot = normal;
    CHECK(dlg_set_name(&normal, name_xin, sizeof(name_xin)) == DLG_OK);
    CHECK_U32(normal.name.glyph_count, 1u);
    CHECK_U32(normal.name.glyphs[0].glyph.bytes[0], 0xD0u);
    CHECK_U32(normal.name.glyphs[0].glyph.bytes[1], 0xC2u);
    CHECK_U32(normal.name_clears, 1u);
    CHECK(placed_no_overlap(normal.name.glyphs, normal.name.glyph_count));
    CHECK(rects_disjoint(normal.name.rect, config.text_box));
    CHECK_U32(normal.placed_count, snapshot.placed_count);
    CHECK(memcmp(normal.placed, snapshot.placed,
                 sizeof(normal.placed[0]) * normal.placed_count) == 0);

    CHECK(dlg_begin(&normal, (const uint8_t *)"B", 1u,
                    (const uint8_t *)"AB", 2u) == DLG_OK);
    CHECK_U32(normal.completed, 0u);
    CHECK_U32(normal.page_count, 1u);
    CHECK_U32(normal.page_index, 0u);
    CHECK_U32(normal.page_steps, 0u);
    CHECK_U32(normal.name_clears, 2u);
    CHECK_U32(normal.name.glyph_count, 1u);
    CHECK(placed_match_bytes(normal.placed, normal.placed_count,
                             (const uint8_t *)"AB", 2u));
    return 0;
}

static int case_motion_parallel_midpoint_and_end(void)
{
    MotionConsumer consumer;
    MotionSnapshot at0;
    MotionSnapshot at50;
    MotionSnapshot at100;
    MotionSnapshot at150;
    MotionSpec spec;
    uint32_t move_id = 0u;
    uint32_t fade_id = 0u;
    uint32_t mask_id = 0u;

    g_case = "motion_parallel_midpoint_and_end";
    CHECK(motion_init(&consumer, 0u) == MOTION_OK);
    spec = motion_move_spec(5u, 0u, 100u, -20, 10, 80, 110);
    CHECK(motion_add(&consumer, &spec, &move_id) == MOTION_OK);
    spec = motion_fade_spec(2u, 0u, 100u, 0u, MOTION_Q16_ONE);
    CHECK(motion_add(&consumer, &spec, &fade_id) == MOTION_OK);
    {
        MotionRect from_mask = {0, 0, 0, 0};
        MotionRect to_mask = {100, 40, 200, 80};
        spec = motion_mask_spec(3u, 0u, 100u, from_mask, to_mask);
        CHECK(motion_add(&consumer, &spec, &mask_id) == MOTION_OK);
    }
    CHECK_U32(consumer.animation_count, 3u);
    CHECK_U32(move_id, 1u);
    CHECK_U32(fade_id, 2u);
    CHECK_U32(mask_id, 3u);
    CHECK_U32(consumer.wait_pending, 1u);
    CHECK_U32(consumer.wait_released, 0u);

    CHECK(motion_snapshot(&consumer, &at0) == MOTION_OK);
    CHECK_U32(at0.count, 3u);
    CHECK_U32(at0.items[0].layer, 2u);
    CHECK(at0.items[0].kind == MOTION_KIND_FADE);
    CHECK(at0.items[0].id == fade_id);
    CHECK_U32(at0.items[1].layer, 3u);
    CHECK(at0.items[1].kind == MOTION_KIND_MASK);
    CHECK_U32(at0.items[2].layer, 5u);
    CHECK(at0.items[2].kind == MOTION_KIND_MOVE);
    CHECK_I32(at0.items[2].values.x, -20);
    CHECK_I32(at0.items[2].values.y, 10);
    CHECK_U32(at0.items[0].values.alpha_q16, 0u);
    CHECK_U32(at0.items[1].values.mask.w, 0u);
    CHECK_U32(at0.items[0].progress_q16, 0u);
    CHECK_U32(at0.items[0].terminal, MOTION_TERM_NONE);

    CHECK(motion_tick(&consumer, 50u) == MOTION_OK);
    CHECK(motion_snapshot(&consumer, &at50) == MOTION_OK);
    CHECK_U32(consumer.event_count, 0u);
    CHECK_U32(consumer.wait_pending, 1u);
    CHECK_U32(at50.items[0].progress_q16, 32768u);
    CHECK_U32(at50.items[0].elapsed_ticks, 50u);
    CHECK_U32(at50.items[0].values.alpha_q16, 32768u);
    CHECK_U32(at50.items[1].values.mask.x, 50u);
    CHECK_U32(at50.items[1].values.mask.y, 20u);
    CHECK_U32(at50.items[1].values.mask.w, 100u);
    CHECK_U32(at50.items[1].values.mask.h, 40u);
    CHECK_I32(at50.items[2].values.x, 30);
    CHECK_I32(at50.items[2].values.y, 60);
    CHECK_U32(at50.items[2].terminal, MOTION_TERM_NONE);

    CHECK(motion_tick(&consumer, 100u) == MOTION_OK);
    CHECK(motion_snapshot(&consumer, &at100) == MOTION_OK);
    CHECK_U32(at100.items[0].terminal, MOTION_TERM_COMPLETED);
    CHECK_U32(at100.items[1].terminal, MOTION_TERM_COMPLETED);
    CHECK_U32(at100.items[2].terminal, MOTION_TERM_COMPLETED);
    CHECK_U32(at100.items[0].progress_q16, MOTION_Q16_ONE);
    CHECK_U32(at100.items[1].progress_q16, MOTION_Q16_ONE);
    CHECK_U32(at100.items[2].progress_q16, MOTION_Q16_ONE);
    CHECK_U32(at100.items[0].values.alpha_q16, MOTION_Q16_ONE);
    CHECK_U32(at100.items[1].values.mask.x, 100u);
    CHECK_U32(at100.items[1].values.mask.y, 40u);
    CHECK_U32(at100.items[1].values.mask.w, 200u);
    CHECK_U32(at100.items[1].values.mask.h, 80u);
    CHECK_I32(at100.items[2].values.x, 80);
    CHECK_I32(at100.items[2].values.y, 110);
    CHECK_U32(consumer.event_count, 4u);
    CHECK_U32(consumer.events[0].sequence, 1u);
    CHECK_U32(consumer.events[0].layer, 2u);
    CHECK(consumer.events[0].type == MOTION_EVENT_ANIMATION);
    CHECK_U32(consumer.events[0].id, fade_id);
    CHECK_U32(consumer.events[0].terminal, MOTION_TERM_COMPLETED);
    CHECK_U32(consumer.events[0].tick, 100u);
    CHECK_U32(consumer.events[1].layer, 3u);
    CHECK_U32(consumer.events[1].id, mask_id);
    CHECK_U32(consumer.events[2].layer, 5u);
    CHECK_U32(consumer.events[2].id, move_id);
    CHECK_U32(consumer.events[3].sequence, 4u);
    CHECK(consumer.events[3].type == MOTION_EVENT_WAIT_RELEASE);
    CHECK_U32(consumer.events[3].tick, 100u);
    CHECK_U32(consumer.wait_pending, 0u);
    CHECK_U32(consumer.wait_released, 1u);
    CHECK_U32(consumer.release_tick, 100u);

    CHECK(motion_tick(&consumer, 150u) == MOTION_OK);
    CHECK(motion_snapshot(&consumer, &at150) == MOTION_OK);
    CHECK_U32(consumer.event_count, 4u);
    CHECK(memcmp(&at100, &at150, sizeof(at100)) == 0);
    CHECK_U32(consumer.release_tick, 100u);
    return 0;
}

static int case_motion_voice_overlay(void)
{
    MotionConsumer consumer;
    MotionSnapshot snapshot;
    MotionSpec spec;
    uint32_t move_id = 0u;

    g_case = "motion_voice_overlay";
    CHECK(motion_init(&consumer, 0u) == MOTION_OK);
    spec = motion_move_spec(1u, 0u, 100u, 0, 0, 100, 0);
    CHECK(motion_add(&consumer, &spec, &move_id) == MOTION_OK);
    CHECK(motion_voice_start(&consumer, 77u, 10u, 140u) == MOTION_OK);
    CHECK(motion_tick(&consumer, 50u) == MOTION_OK);
    CHECK(motion_snapshot(&consumer, &snapshot) == MOTION_OK);
    CHECK_U32(snapshot.items[0].values.x, 50u);
    CHECK_U32(snapshot.voice_active, 1u);
    CHECK_U32(snapshot.voice_id, 77u);
    CHECK_U32(snapshot.voice_end_tick, 140u);
    CHECK_U32(consumer.event_count, 0u);
    CHECK_U32(consumer.wait_pending, 1u);

    CHECK(motion_tick(&consumer, 100u) == MOTION_OK);
    CHECK(motion_snapshot(&consumer, &snapshot) == MOTION_OK);
    CHECK_U32(snapshot.items[0].terminal, MOTION_TERM_COMPLETED);
    CHECK_U32(snapshot.items[0].values.x, 100u);
    CHECK_U32(consumer.event_count, 1u);
    CHECK_U32(consumer.events[0].tick, 100u);
    CHECK_U32(consumer.wait_pending, 1u);
    CHECK_U32(consumer.wait_released, 0u);

    CHECK(motion_tick(&consumer, 120u) == MOTION_OK);
    CHECK_U32(consumer.event_count, 1u);
    CHECK_U32(consumer.wait_pending, 1u);
    CHECK(motion_tick(&consumer, 140u) == MOTION_OK);
    CHECK_U32(consumer.event_count, 3u);
    CHECK(consumer.events[1].type == MOTION_EVENT_VOICE);
    CHECK_U32(consumer.events[1].id, 77u);
    CHECK_U32(consumer.events[1].layer, 10u);
    CHECK_U32(consumer.events[1].tick, 140u);
    CHECK(consumer.events[2].type == MOTION_EVENT_WAIT_RELEASE);
    CHECK_U32(consumer.events[2].tick, 140u);
    CHECK_U32(consumer.release_tick, 140u);
    CHECK_U32(consumer.wait_pending, 0u);
    CHECK_U32(snapshot.voice_active, 1u);

    CHECK(motion_tick(&consumer, 180u) == MOTION_OK);
    CHECK(motion_snapshot(&consumer, &snapshot) == MOTION_OK);
    CHECK_U32(snapshot.items[0].values.x, 100u);
    CHECK_U32(snapshot.items[0].terminal, MOTION_TERM_COMPLETED);
    CHECK_U32(snapshot.voice_active, 0u);
    CHECK(snapshot.voice_terminal == MOTION_TERM_COMPLETED);
    CHECK_U32(consumer.event_count, 3u);

    /* Early voice end does not release a still-running animation wait. */
    CHECK(motion_init(&consumer, 0u) == MOTION_OK);
    spec = motion_fade_spec(1u, 0u, 100u, 0u, MOTION_Q16_ONE);
    CHECK(motion_add(&consumer, &spec, NULL) == MOTION_OK);
    CHECK(motion_voice_start(&consumer, 5u, 2u, 500u) == MOTION_OK);
    CHECK(motion_tick(&consumer, 30u) == MOTION_OK);
    CHECK(motion_voice_end(&consumer, 5u) == MOTION_OK);
    CHECK_U32(consumer.event_count, 1u);
    CHECK_U32(consumer.events[0].tick, 30u);
    CHECK(consumer.events[0].type == MOTION_EVENT_VOICE);
    CHECK(consumer.events[0].terminal == MOTION_TERM_COMPLETED);
    CHECK_U32(consumer.voice.active, 0u);
    CHECK_U32(consumer.wait_pending, 1u);
    CHECK(motion_voice_end(&consumer, 5u) == MOTION_ERR_NOT_FOUND);
    CHECK(motion_tick(&consumer, 100u) == MOTION_OK);
    CHECK_U32(consumer.event_count, 3u);
    CHECK_U32(consumer.events[1].tick, 100u);
    CHECK(consumer.events[1].type == MOTION_EVENT_ANIMATION);
    CHECK(consumer.events[2].type == MOTION_EVENT_WAIT_RELEASE);
    CHECK_U32(consumer.events[2].tick, 100u);
    CHECK_U32(consumer.release_tick, 100u);
    return 0;
}

static int case_motion_interrupt_freeze(void)
{
    MotionConsumer consumer;
    MotionSnapshot before;
    MotionSnapshot after;
    MotionSpec spec;
    uint32_t move_id = 0u;
    uint32_t fade_id = 0u;

    g_case = "motion_interrupt_freeze";
    CHECK(motion_init(&consumer, 0u) == MOTION_OK);
    spec = motion_move_spec(4u, 0u, 100u, 0, 0, 100, 0);
    CHECK(motion_add(&consumer, &spec, &move_id) == MOTION_OK);
    spec = motion_fade_spec(2u, 0u, 200u, 0u, MOTION_Q16_ONE);
    CHECK(motion_add(&consumer, &spec, &fade_id) == MOTION_OK);
    CHECK(motion_voice_start(&consumer, 9u, 8u, 150u) == MOTION_OK);

    CHECK(motion_tick(&consumer, 50u) == MOTION_OK);
    CHECK(motion_interrupt(&consumer, move_id) == MOTION_OK);
    CHECK_U32(consumer.event_count, 1u);
    CHECK_U32(consumer.events[0].id, move_id);
    CHECK_U32(consumer.events[0].layer, 4u);
    CHECK_U32(consumer.events[0].tick, 50u);
    CHECK(consumer.events[0].terminal == MOTION_TERM_INTERRUPTED);
    CHECK_U32(consumer.wait_pending, 1u);
    CHECK(motion_interrupt(&consumer, move_id) == MOTION_ERR_STATE);

    CHECK(motion_tick(&consumer, 60u) == MOTION_OK);
    CHECK(motion_snapshot(&consumer, &before) == MOTION_OK);
    CHECK_U32(before.items[0].layer, 2u);
    CHECK_U32(before.items[1].layer, 4u);
    CHECK_U32(before.items[1].terminal, MOTION_TERM_INTERRUPTED);
    CHECK_U32(before.items[1].progress_q16, 32768u);
    CHECK_U32(before.items[1].values.x, 50u);
    CHECK_U32(before.items[0].progress_q16, 19660u);
    CHECK_U32(before.items[0].terminal, MOTION_TERM_NONE);

    CHECK(motion_tick(&consumer, 80u) == MOTION_OK);
    CHECK(motion_interrupt(&consumer, fade_id) == MOTION_OK);
    CHECK_U32(consumer.event_count, 2u);
    CHECK_U32(consumer.events[1].id, fade_id);
    CHECK_U32(consumer.events[1].layer, 2u);
    CHECK_U32(consumer.events[1].tick, 80u);
    CHECK(consumer.events[1].terminal == MOTION_TERM_INTERRUPTED);
    CHECK_U32(consumer.wait_pending, 1u);

    CHECK(motion_tick(&consumer, 150u) == MOTION_OK);
    CHECK_U32(consumer.wait_pending, 0u);
    CHECK_U32(consumer.release_tick, 150u);
    CHECK_U32(consumer.event_count, 4u);
    CHECK(consumer.events[2].type == MOTION_EVENT_VOICE);
    CHECK_U32(consumer.events[2].tick, 150u);
    CHECK(consumer.events[3].type == MOTION_EVENT_WAIT_RELEASE);
    CHECK_U32(consumer.events[2].id, 9u);

    CHECK(motion_tick(&consumer, 300u) == MOTION_OK);
    CHECK(motion_snapshot(&consumer, &after) == MOTION_OK);
    CHECK_U32(consumer.event_count, 4u);
    CHECK(memcmp(&before.items[1], &after.items[1],
                 sizeof(before.items[1])) == 0);
    CHECK_U32(after.items[0].terminal, MOTION_TERM_INTERRUPTED);
    CHECK_U32(after.items[0].progress_q16, 26214u);
    CHECK_U32(after.items[1].values.x, 50u);
    CHECK_U32(after.items[0].values.alpha_q16, 26214u);

    /* Interrupt-all uses layer order and releases immediately without voice. */
    CHECK(motion_init(&consumer, 0u) == MOTION_OK);
    spec = motion_move_spec(3u, 0u, 100u, 10, 0, 110, 0);
    CHECK(motion_add(&consumer, &spec, NULL) == MOTION_OK);
    spec = motion_fade_spec(1u, 0u, 100u, 0u, MOTION_Q16_ONE);
    CHECK(motion_add(&consumer, &spec, NULL) == MOTION_OK);
    CHECK(motion_tick(&consumer, 25u) == MOTION_OK);
    CHECK(motion_interrupt_all(&consumer) == MOTION_OK);
    CHECK_U32(consumer.event_count, 3u);
    CHECK_U32(consumer.events[0].layer, 1u);
    CHECK_U32(consumer.events[1].layer, 3u);
    CHECK(consumer.events[2].type == MOTION_EVENT_WAIT_RELEASE);
    CHECK_U32(consumer.release_tick, 25u);
    CHECK(motion_snapshot(&consumer, &after) == MOTION_OK);
    CHECK_U32(after.items[0].progress_q16, 16384u);
    CHECK_U32(after.items[1].progress_q16, 16384u);
    CHECK_U32(after.items[1].values.x, 35u);
    CHECK(motion_interrupt_all(&consumer) == MOTION_ERR_STATE);
    return 0;
}

static MotionStatus build_skip_fixture(MotionConsumer *consumer)
{
    MotionSpec spec;
    MotionRect from_mask = {0, 0, 0, 0};
    MotionRect to_mask = {80, 60, 160, 80};
    MotionStatus status;

    status = motion_init(consumer, 0u);
    if (status != MOTION_OK)
        return status;
    spec = motion_move_spec(5u, 0u, 100u, 0, 0, 100, 50);
    status = motion_add(consumer, &spec, NULL);
    if (status != MOTION_OK)
        return status;
    spec = motion_fade_spec(2u, 0u, 100u, 0u, MOTION_Q16_ONE);
    status = motion_add(consumer, &spec, NULL);
    if (status != MOTION_OK)
        return status;
    spec = motion_mask_spec(3u, 0u, 100u, from_mask, to_mask);
    status = motion_add(consumer, &spec, NULL);
    if (status != MOTION_OK)
        return status;
    return motion_voice_start(consumer, 42u, 9u, 120u);
}

static int case_motion_skip_matches_final_frame(void)
{
    MotionConsumer natural;
    MotionConsumer skipped;
    MotionSnapshot natural_final;
    MotionSnapshot skipped_final;
    MotionSnapshot skipped_late;
    uint32_t i;

    g_case = "motion_skip_matches_final_frame";
    CHECK(build_skip_fixture(&natural) == MOTION_OK);
    CHECK(build_skip_fixture(&skipped) == MOTION_OK);
    CHECK(motion_tick(&natural, 50u) == MOTION_OK);
    CHECK(motion_tick(&natural, 200u) == MOTION_OK);
    CHECK(motion_snapshot(&natural, &natural_final) == MOTION_OK);
    CHECK_U32(natural_final.count, 3u);
    CHECK_U32(natural.event_count, 5u);
    CHECK_U32(natural.release_tick, 120u);
    CHECK_U32(natural.events[0].tick, 100u);
    CHECK_U32(natural.events[0].layer, 2u);
    CHECK_U32(natural.events[3].type, MOTION_EVENT_VOICE);
    CHECK_U32(natural.events[3].tick, 120u);
    CHECK_U32(natural.events[4].type, MOTION_EVENT_WAIT_RELEASE);
    CHECK_U32(natural.events[4].tick, 120u);

    CHECK(motion_tick(&skipped, 30u) == MOTION_OK);
    CHECK(motion_snapshot(&skipped, &skipped_final) == MOTION_OK);
    CHECK_U32(skipped_final.items[0].terminal, MOTION_TERM_NONE);
    CHECK_U32(skipped_final.items[0].progress_q16, 19660u);
    CHECK(motion_skip(&skipped) == MOTION_OK);
    CHECK(motion_snapshot(&skipped, &skipped_final) == MOTION_OK);
    CHECK_U32(skipped.event_count, 5u);
    CHECK_U32(skipped.events[0].layer, 2u);
    CHECK_U32(skipped.events[1].layer, 3u);
    CHECK_U32(skipped.events[2].layer, 5u);
    CHECK_U32(skipped.events[3].type, MOTION_EVENT_VOICE);
    CHECK_U32(skipped.events[4].type, MOTION_EVENT_WAIT_RELEASE);
    for (i = 0u; i < 5u; ++i) {
        CHECK_U32(skipped.events[i].tick, 30u);
        if (i < 4u)
            CHECK(skipped.events[i].terminal == MOTION_TERM_SKIPPED);
    }
    CHECK_U32(skipped.release_tick, 30u);
    CHECK_U32(skipped.voice.active, 0u);
    CHECK(skipped.voice.terminal == MOTION_TERM_SKIPPED);
    CHECK(motion_skip(&skipped) == MOTION_ERR_STATE);
    CHECK(motion_tick(&skipped, 500u) == MOTION_OK);
    CHECK(motion_snapshot(&skipped, &skipped_late) == MOTION_OK);
    CHECK(memcmp(&skipped_final, &skipped_late, sizeof(skipped_final)) == 0);
    CHECK_U32(skipped.event_count, 5u);

    for (i = 0u; i < 3u; ++i) {
        CHECK_U32(skipped_final.items[i].progress_q16, MOTION_Q16_ONE);
        CHECK_U32(skipped_final.items[i].elapsed_ticks, 100u);
        CHECK_U32(skipped_final.items[i].end_tick, 100u);
        CHECK_U32(skipped_final.items[i].terminal, MOTION_TERM_SKIPPED);
        CHECK_U32(natural_final.items[i].terminal,
                  MOTION_TERM_COMPLETED);
        CHECK(memcmp(&natural_final.items[i].values,
                     &skipped_final.items[i].values,
                     sizeof(MotionValues)) == 0);
        CHECK_U32(natural_final.items[i].progress_q16,
                  skipped_final.items[i].progress_q16);
    }
    return 0;
}

static int case_motion_argument_guards(void)
{
    MotionConsumer consumer;
    MotionSpec spec;
    MotionSnapshot snapshot;

    g_case = "motion_argument_guards";
    CHECK(motion_init(&consumer, 10u) == MOTION_OK);
    spec = motion_move_spec(1u, 10u, 0u, 0, 0, 1, 1);
    CHECK(motion_add(&consumer, &spec, NULL) == MOTION_ERR_TIME);
    spec = motion_fade_spec(1u, 10u, 10u, 0u, MOTION_Q16_ONE + 1u);
    CHECK(motion_add(&consumer, &spec, NULL) == MOTION_ERR_ARGUMENT);
    spec = motion_move_spec(1u, 5u, 10u, 0, 0, 1, 1);
    CHECK(motion_add(&consumer, &spec, NULL) == MOTION_ERR_TIME);
    spec = motion_move_spec(1u, 10u, 10u, 0, 0, 1, 1);
    CHECK(motion_add(&consumer, &spec, NULL) == MOTION_OK);
    CHECK(motion_tick(&consumer, 20u) == MOTION_OK);
    CHECK(motion_tick(&consumer, 19u) == MOTION_ERR_TIME);
    CHECK(motion_interrupt(&consumer, 999u) == MOTION_ERR_NOT_FOUND);
    CHECK(motion_snapshot(&consumer, &snapshot) == MOTION_OK);
    CHECK_U32(snapshot.items[0].values.x, 1u);
    return 0;
}

static InputEvent make_input_event(uint64_t event_id, uint64_t instance_id,
                                   uint64_t generation, InputEventKind kind,
                                   InputButton button, uint32_t option_index)
{
    InputEvent event;

    memset(&event, 0, sizeof(event));
    event.event_id = event_id;
    event.instance_id = instance_id;
    event.generation = generation;
    event.kind = kind;
    event.button = button;
    event.option_index = option_index;
    event.tick = event_id;
    return event;
}

static InputWaitSpec make_advance_spec(uint32_t tag, uint32_t auto_allowed)
{
    InputWaitSpec spec;

    memset(&spec, 0, sizeof(spec));
    spec.kind = INPUT_WAIT_ADVANCE;
    spec.tag = tag;
    spec.auto_allowed = auto_allowed;
    return spec;
}

static InputWaitSpec make_menu_spec(uint32_t tag, uint32_t focus,
                                    uint32_t option_count, const uint32_t *tags)
{
    InputWaitSpec spec;
    uint32_t i;

    memset(&spec, 0, sizeof(spec));
    spec.kind = INPUT_WAIT_MENU;
    spec.tag = tag;
    spec.focus_index = focus;
    spec.option_count = option_count;
    for (i = 0u; i < option_count; ++i)
        spec.option_tags[i] = tags[i];
    return spec;
}

static int case_input_press_release_cancel_isolation(void)
{
    InputConsumer consumer;
    InputWaitSpec adv_a = make_advance_spec(100u, 1u);
    InputWaitSpec adv_b = make_advance_spec(200u, 0u);
    InputInstanceState b_before;
    InputEvent event;
    InputOutcome outcome;
    const InputInstanceState *state_a;
    const InputInstanceState *state_b;

    g_case = "input_press_release_cancel_isolation";
    input_init(&consumer);
    CHECK_U32(consumer.initialized, 1u);
    CHECK(input_bind_instance(&consumer, 1u, 11u) == INPUT_OK);
    CHECK(input_bind_instance(&consumer, 2u, 22u) == INPUT_OK);
    CHECK(input_bind_instance(&consumer, 1u, 11u) == INPUT_ERR_EXISTS);
    CHECK(input_bind_instance(&consumer, 0u, 1u) == INPUT_ERR_ARGUMENT);
    CHECK(input_push_wait(&consumer, 1u, 11u, &adv_a) == INPUT_OK);
    CHECK(input_push_wait(&consumer, 2u, 22u, &adv_b) == INPUT_OK);
    state_b = input_instance(&consumer, 2u);
    CHECK(state_b != NULL);
    b_before = *state_b;

    event = make_input_event(1u, 1u, 11u, INPUT_EVENT_PRESS,
                             INPUT_BUTTON_CONFIRM, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK_U32(outcome.consumed, 1u);
    CHECK(outcome.action == INPUT_ACTION_HOLD_START);
    CHECK_U32(outcome.focus_after, 0u);
    state_a = input_instance(&consumer, 1u);
    CHECK(state_a != NULL);
    CHECK_U32(state_a->hold_active, 1u);
    CHECK_U32(state_a->hold_button, INPUT_BUTTON_CONFIRM);
    CHECK_U32(state_a->advance_count, 0u);
    CHECK_U32(state_a->wait_depth, 1u);
    CHECK(memcmp(input_instance(&consumer, 2u), &b_before,
                 sizeof(b_before)) == 0);

    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_DUPLICATE);
    CHECK_U32(outcome.consumed, 0u);
    CHECK_U32(consumer.total_duplicates, 1u);
    CHECK_U32(input_instance(&consumer, 1u)->consumed_events, 1u);
    CHECK_U32(input_instance(&consumer, 1u)->advance_count, 0u);

    event = make_input_event(2u, 1u, 11u, INPUT_EVENT_PRESS,
                             INPUT_BUTTON_CONFIRM, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) ==
          INPUT_NOT_APPLICABLE);
    CHECK_U32(outcome.consumed, 0u);
    CHECK_U32(input_instance(&consumer, 1u)->hold_active, 1u);
    CHECK_U32(input_instance(&consumer, 1u)->advance_count, 0u);

    event = make_input_event(3u, 1u, 11u, INPUT_EVENT_RELEASE,
                             INPUT_BUTTON_CONFIRM, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK_U32(outcome.consumed, 1u);
    CHECK(outcome.action == INPUT_ACTION_ADVANCE);
    CHECK_U32(outcome.selected_index, INPUT_NO_SELECTION);
    CHECK(outcome.next_wait_kind == INPUT_WAIT_NONE);
    CHECK_U32(outcome.next_wait_tag, 0u);
    CHECK_U32(input_instance(&consumer, 1u)->advance_count, 1u);
    CHECK_U32(input_instance(&consumer, 1u)->wait_depth, 0u);
    CHECK_U32(input_instance(&consumer, 1u)->hold_active, 0u);
    CHECK_U32(input_instance(&consumer, 1u)->consumed_events, 2u);
    CHECK(memcmp(input_instance(&consumer, 2u), &b_before,
                 sizeof(b_before)) == 0);

    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_DUPLICATE);
    CHECK_U32(input_instance(&consumer, 1u)->advance_count, 1u);
    event = make_input_event(4u, 1u, 11u, INPUT_EVENT_RELEASE,
                             INPUT_BUTTON_CONFIRM, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) ==
          INPUT_NOT_APPLICABLE);
    CHECK_U32(input_instance(&consumer, 1u)->advance_count, 1u);

    adv_a = make_advance_spec(101u, 0u);
    CHECK(input_push_wait(&consumer, 1u, 11u, &adv_a) == INPUT_OK);
    event = make_input_event(5u, 1u, 11u, INPUT_EVENT_PRESS,
                             INPUT_BUTTON_CONFIRM, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    event = make_input_event(6u, 1u, 11u, INPUT_EVENT_CANCEL,
                             INPUT_BUTTON_NONE, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK(outcome.action == INPUT_ACTION_CANCEL_HOLD);
    CHECK_U32(outcome.consumed, 1u);
    CHECK_U32(input_instance(&consumer, 1u)->cancel_count, 1u);
    CHECK_U32(input_instance(&consumer, 1u)->hold_active, 0u);
    CHECK_U32(input_instance(&consumer, 1u)->wait_depth, 1u);
    CHECK(input_instance(&consumer, 1u)->advance_count == 1u);
    event = make_input_event(7u, 1u, 11u, INPUT_EVENT_RELEASE,
                             INPUT_BUTTON_CONFIRM, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) ==
          INPUT_NOT_APPLICABLE);
    CHECK_U32(input_instance(&consumer, 1u)->advance_count, 1u);
    CHECK(memcmp(input_instance(&consumer, 2u), &b_before,
                 sizeof(b_before)) == 0);
    return 0;
}

static int case_input_menu_focus_back_touch(void)
{
    InputConsumer consumer;
    InputWaitSpec adv_a = make_advance_spec(1u, 1u);
    InputWaitSpec adv_b = make_advance_spec(2u, 1u);
    static const uint32_t tags1[3] = {101u, 102u, 103u};
    static const uint32_t tags2[3] = {201u, 202u, 203u};
    static const uint32_t tags3[3] = {301u, 302u, 303u};
    InputWaitSpec menu;
    InputInstanceState a_before;
    InputEvent event;
    InputOutcome outcome;
    uint64_t next_id = 1u;

    g_case = "input_menu_focus_back_touch";
    input_init(&consumer);
    CHECK(input_bind_instance(&consumer, 10u, 1u) == INPUT_OK);
    CHECK(input_bind_instance(&consumer, 20u, 2u) == INPUT_OK);
    CHECK(input_push_wait(&consumer, 10u, 1u, &adv_a) == INPUT_OK);
    CHECK(input_push_wait(&consumer, 20u, 2u, &adv_b) == INPUT_OK);
    a_before = *input_instance(&consumer, 10u);

    menu = make_menu_spec(30u, 0u, 3u, tags1);
    CHECK(input_push_wait(&consumer, 20u, 2u, &menu) == INPUT_OK);
    CHECK_U32(input_instance(&consumer, 20u)->wait_depth, 2u);

    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_PRESS,
                             INPUT_BUTTON_DOWN, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK_U32(outcome.consumed, 1u);
    CHECK(outcome.action == INPUT_ACTION_HOLD_START);
    CHECK_U32(outcome.focus_before, 0u);
    CHECK_U32(outcome.focus_after, 0u);
    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_RELEASE,
                             INPUT_BUTTON_DOWN, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK(outcome.action == INPUT_ACTION_HIGHLIGHT);
    CHECK_U32(outcome.focus_before, 0u);
    CHECK_U32(outcome.focus_after, 1u);
    CHECK(outcome.next_wait_kind == INPUT_WAIT_MENU);
    CHECK_U32(outcome.next_wait_tag, 30u);
    CHECK_U32(input_instance(&consumer, 20u)->waits[1].focus_index, 1u);

    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_PRESS,
                             INPUT_BUTTON_DOWN, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_RELEASE,
                             INPUT_BUTTON_DOWN, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK_U32(outcome.focus_before, 1u);
    CHECK_U32(outcome.focus_after, 2u);

    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_PRESS,
                             INPUT_BUTTON_DOWN, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_RELEASE,
                             INPUT_BUTTON_DOWN, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK_U32(outcome.focus_before, 2u);
    CHECK_U32(outcome.focus_after, 2u);

    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_PRESS,
                             INPUT_BUTTON_UP, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_RELEASE,
                             INPUT_BUTTON_UP, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK_U32(outcome.focus_before, 2u);
    CHECK_U32(outcome.focus_after, 1u);
    CHECK_U32(input_instance(&consumer, 20u)->highlight_count, 4u);

    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_MENU_BACK,
                             INPUT_BUTTON_NONE, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK(outcome.action == INPUT_ACTION_MENU_BACK);
    CHECK(outcome.next_wait_kind == INPUT_WAIT_ADVANCE);
    CHECK_U32(outcome.next_wait_tag, 2u);
    CHECK_U32(input_instance(&consumer, 20u)->wait_depth, 1u);
    CHECK_U32(input_instance(&consumer, 20u)->menu_back_count, 1u);
    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_MENU_BACK,
                             INPUT_BUTTON_NONE, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) ==
          INPUT_NOT_APPLICABLE);
    CHECK_U32(input_instance(&consumer, 20u)->wait_depth, 1u);
    CHECK_U32(input_instance(&consumer, 20u)->menu_back_count, 1u);

    menu = make_menu_spec(31u, 0u, 3u, tags2);
    CHECK(input_push_wait(&consumer, 20u, 2u, &menu) == INPUT_OK);
    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_PRESS,
                             INPUT_BUTTON_CONFIRM, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_RELEASE,
                             INPUT_BUTTON_CONFIRM, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK(outcome.action == INPUT_ACTION_SELECT);
    CHECK_U32(outcome.selected_index, 0u);
    CHECK_U32(outcome.selected_branch, 201u);
    CHECK_U32(outcome.focus_before, 0u);
    CHECK_U32(outcome.focus_after, 0u);
    CHECK(outcome.next_wait_kind == INPUT_WAIT_ADVANCE);
    CHECK_U32(outcome.next_wait_tag, 2u);
    CHECK_U32(input_instance(&consumer, 20u)->select_count, 1u);
    CHECK_U32(input_instance(&consumer, 20u)->selected_branch, 201u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_DUPLICATE);
    CHECK_U32(input_instance(&consumer, 20u)->select_count, 1u);

    menu = make_menu_spec(32u, 0u, 3u, tags3);
    CHECK(input_push_wait(&consumer, 20u, 2u, &menu) == INPUT_OK);
    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_TOUCH,
                             INPUT_BUTTON_NONE, 2u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK(outcome.action == INPUT_ACTION_SELECT);
    CHECK_U32(outcome.selected_index, 2u);
    CHECK_U32(outcome.selected_branch, 303u);
    CHECK_U32(outcome.focus_before, 0u);
    CHECK_U32(outcome.focus_after, 2u);
    CHECK(outcome.next_wait_kind == INPUT_WAIT_ADVANCE);
    CHECK_U32(input_instance(&consumer, 20u)->select_count, 2u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_DUPLICATE);
    CHECK_U32(input_instance(&consumer, 20u)->select_count, 2u);

    menu = make_menu_spec(33u, 1u, 3u, tags3);
    CHECK(input_push_wait(&consumer, 20u, 2u, &menu) == INPUT_OK);
    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_TOUCH,
                             INPUT_BUTTON_NONE, 5u);
    CHECK(input_dispatch(&consumer, &event, &outcome) ==
          INPUT_NOT_APPLICABLE);
    CHECK_U32(input_instance(&consumer, 20u)->wait_depth, 2u);
    CHECK_U32(input_instance(&consumer, 20u)->select_count, 2u);
    event = make_input_event(next_id++, 20u, 2u, INPUT_EVENT_TOUCH,
                             INPUT_BUTTON_NONE, 1u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK_U32(outcome.selected_branch, 302u);
    CHECK_U32(input_instance(&consumer, 20u)->select_count, 3u);
    CHECK(memcmp(input_instance(&consumer, 10u), &a_before,
                 sizeof(a_before)) == 0);
    return 0;
}

static int case_input_auto_and_race_isolation(void)
{
    InputConsumer consumer;
    InputWaitSpec adv = make_advance_spec(10u, 1u);
    InputWaitSpec adv_b = make_advance_spec(20u, 1u);
    InputInstanceState b_before;
    InputInstanceState a_before;
    InputEvent event;
    InputOutcome outcome;

    g_case = "input_auto_and_race_isolation";
    input_init(&consumer);
    CHECK(input_bind_instance(&consumer, 100u, 1u) == INPUT_OK);
    CHECK(input_bind_instance(&consumer, 200u, 2u) == INPUT_OK);
    CHECK(input_push_wait(&consumer, 100u, 1u, &adv) == INPUT_OK);
    CHECK(input_push_wait(&consumer, 200u, 2u, &adv_b) == INPUT_OK);
    CHECK(input_set_auto_mode(&consumer, 100u, 1u, 1) == INPUT_OK);
    CHECK(input_instance(&consumer, 100u)->auto_enabled == 1u);
    CHECK(input_instance(&consumer, 200u)->auto_enabled == 0u);

    event = make_input_event(1u, 200u, 2u, INPUT_EVENT_AUTO_ADVANCE,
                             INPUT_BUTTON_NONE, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) ==
          INPUT_NOT_APPLICABLE);
    CHECK_U32(outcome.consumed, 0u);
    CHECK_U32(input_instance(&consumer, 200u)->advance_count, 0u);

    event = make_input_event(2u, 100u, 1u, INPUT_EVENT_AUTO_ADVANCE,
                             INPUT_BUTTON_NONE, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK(outcome.action == INPUT_ACTION_AUTO_ADVANCE);
    CHECK_U32(outcome.consumed, 1u);
    CHECK(outcome.next_wait_kind == INPUT_WAIT_NONE);
    CHECK_U32(input_instance(&consumer, 100u)->advance_count, 1u);
    CHECK_U32(input_instance(&consumer, 100u)->wait_depth, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_DUPLICATE);
    CHECK_U32(input_instance(&consumer, 100u)->advance_count, 1u);
    event = make_input_event(3u, 100u, 1u, INPUT_EVENT_AUTO_ADVANCE,
                             INPUT_BUTTON_NONE, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) ==
          INPUT_NOT_APPLICABLE);
    CHECK_U32(input_instance(&consumer, 100u)->advance_count, 1u);

    adv = make_advance_spec(11u, 0u);
    CHECK(input_push_wait(&consumer, 100u, 1u, &adv) == INPUT_OK);
    event = make_input_event(4u, 100u, 1u, INPUT_EVENT_AUTO_ADVANCE,
                             INPUT_BUTTON_NONE, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) ==
          INPUT_NOT_APPLICABLE);
    CHECK_U32(input_instance(&consumer, 100u)->advance_count, 1u);
    CHECK_U32(input_instance(&consumer, 100u)->wait_depth, 1u);
    CHECK(input_clear_wait(&consumer, 100u, 1u) == INPUT_OK);

    adv = make_advance_spec(12u, 1u);
    CHECK(input_push_wait(&consumer, 100u, 1u, &adv) == INPUT_OK);
    event = make_input_event(5u, 100u, 1u, INPUT_EVENT_PRESS,
                             INPUT_BUTTON_CONFIRM, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK_U32(input_instance(&consumer, 100u)->hold_active, 1u);
    event = make_input_event(6u, 100u, 1u, INPUT_EVENT_AUTO_ADVANCE,
                             INPUT_BUTTON_NONE, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK_U32(outcome.consumed, 1u);
    CHECK(outcome.action == INPUT_ACTION_AUTO_ADVANCE);
    CHECK_U32(input_instance(&consumer, 100u)->advance_count, 2u);
    CHECK_U32(input_instance(&consumer, 100u)->wait_depth, 0u);
    CHECK_U32(input_instance(&consumer, 100u)->hold_active, 0u);
    event = make_input_event(7u, 100u, 1u, INPUT_EVENT_RELEASE,
                             INPUT_BUTTON_CONFIRM, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) ==
          INPUT_NOT_APPLICABLE);
    CHECK_U32(input_instance(&consumer, 100u)->advance_count, 2u);

    adv = make_advance_spec(13u, 0u);
    CHECK(input_push_wait(&consumer, 100u, 1u, &adv) == INPUT_OK);
    event = make_input_event(8u, 100u, 1u, INPUT_EVENT_PRESS,
                             INPUT_BUTTON_CONFIRM, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    adv = make_advance_spec(14u, 1u);
    CHECK(input_push_wait(&consumer, 100u, 1u, &adv) == INPUT_OK);
    event = make_input_event(9u, 100u, 1u, INPUT_EVENT_RELEASE,
                             INPUT_BUTTON_CONFIRM, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) ==
          INPUT_NOT_APPLICABLE);
    CHECK_U32(input_instance(&consumer, 100u)->advance_count, 2u);
    CHECK_U32(input_instance(&consumer, 100u)->wait_depth, 2u);
    CHECK(input_clear_wait(&consumer, 100u, 1u) == INPUT_OK);

    b_before = *input_instance(&consumer, 200u);
    a_before = *input_instance(&consumer, 100u);
    event = make_input_event(10u, 200u, 999u, INPUT_EVENT_AUTO_ADVANCE,
                             INPUT_BUTTON_NONE, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) ==
          INPUT_ERR_STALE_GENERATION);
    CHECK_U32(outcome.consumed, 0u);
    event = make_input_event(11u, 999u, 1u, INPUT_EVENT_AUTO_ADVANCE,
                             INPUT_BUTTON_NONE, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) ==
          INPUT_ERR_UNKNOWN_INSTANCE);
    CHECK(memcmp(input_instance(&consumer, 100u), &a_before,
                 sizeof(a_before)) == 0);
    CHECK(memcmp(input_instance(&consumer, 200u), &b_before,
                 sizeof(b_before)) == 0);

    CHECK(input_set_auto_mode(&consumer, 200u, 2u, 1) == INPUT_OK);
    event = make_input_event(12u, 200u, 2u, INPUT_EVENT_AUTO_ADVANCE,
                             INPUT_BUTTON_NONE, 0u);
    CHECK(input_dispatch(&consumer, &event, &outcome) == INPUT_OK);
    CHECK_U32(input_instance(&consumer, 200u)->advance_count, 1u);
    CHECK_U32(input_instance(&consumer, 200u)->wait_depth, 0u);
    CHECK(memcmp(input_instance(&consumer, 100u), &a_before,
                 sizeof(a_before)) == 0);

    {
        InputWaitSpec bad;
        memset(&bad, 0, sizeof(bad));
        bad.kind = INPUT_WAIT_MENU;
        CHECK(input_push_wait(&consumer, 200u, 2u, &bad) ==
              INPUT_ERR_ARGUMENT);
        CHECK(input_push_wait(&consumer, 200u, 200u, &adv) ==
              INPUT_ERR_STALE_GENERATION);
    }
    return 0;
}

int main(void)
{
    unsigned failures = 0u;

    failures += (unsigned)case_dialogue_decode_and_wrap();
    ++g_cases;
    failures += (unsigned)case_dialogue_pages();
    ++g_cases;
    failures += (unsigned)case_dialogue_names();
    ++g_cases;
    failures += (unsigned)case_dialogue_long_paging_and_fast_forward();
    ++g_cases;
    failures += (unsigned)case_motion_parallel_midpoint_and_end();
    ++g_cases;
    failures += (unsigned)case_motion_voice_overlay();
    ++g_cases;
    failures += (unsigned)case_motion_interrupt_freeze();
    ++g_cases;
    failures += (unsigned)case_motion_skip_matches_final_frame();
    ++g_cases;
    failures += (unsigned)case_motion_argument_guards();
    ++g_cases;
    failures += (unsigned)case_input_press_release_cancel_isolation();
    ++g_cases;
    failures += (unsigned)case_input_menu_focus_back_touch();
    ++g_cases;
    failures += (unsigned)case_input_auto_and_race_isolation();
    ++g_cases;

    if (failures != 0u) {
        fprintf(stderr, "engine_ui_test: FAIL failures=%u cases=%u\n",
                failures, g_cases);
        return 1;
    }
    printf("engine_ui_test: PASS assertions=%u cases=%u\n", g_checks, g_cases);
    return 0;
}
