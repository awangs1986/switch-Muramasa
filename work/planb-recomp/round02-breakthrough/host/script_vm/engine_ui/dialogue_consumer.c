#include "dialogue_consumer.h"

#include <string.h>

static void clear_name(DlgNameState *name)
{
    memset(name, 0, sizeof(*name));
}

void dlg_layout_clear(DlgLayout *layout)
{
    if (layout != NULL)
        memset(layout, 0, sizeof(*layout));
}

DlgStatus dlg_decode_next(const uint8_t *text, size_t len, size_t offset,
                          DlgGlyph *glyph, size_t *next_offset)
{
    uint8_t first;
    uint8_t second;

    if (text == NULL || glyph == NULL || next_offset == NULL || offset >= len)
        return DLG_ERR_ARGUMENT;
    if (offset > (size_t)0xFFFFFFFFu)
        return DLG_ERR_CAPACITY;

    memset(glyph, 0, sizeof(*glyph));
    first = text[offset];
    glyph->source_offset = (uint32_t)offset;

    if (first >= 0x81u) {
        if (first > 0xFEu || offset + 1u >= len)
            return DLG_ERR_ENCODING;
        second = text[offset + 1u];
        if (second < 0x40u || second > 0xFEu || second == 0x7Fu)
            return DLG_ERR_ENCODING;
        glyph->bytes[0] = first;
        glyph->bytes[1] = second;
        glyph->byte_len = 2u;
        glyph->cells = 2u;
        *next_offset = offset + 2u;
        return DLG_OK;
    }

    if (first == 0xFFu || first < 0x20u || first == 0x7Fu)
        return DLG_ERR_ENCODING;

    /* 0x80 is the single-byte euro sign in CP936. */
    glyph->bytes[0] = first;
    glyph->bytes[1] = 0u;
    glyph->byte_len = 1u;
    glyph->cells = 1u;
    *next_offset = offset + 1u;
    return DLG_OK;
}

static DlgStatus add_line(DlgLayout *layout, uint32_t max_rows,
                          uint32_t glyph_count)
{
    DlgLine *line;

    if (layout->line_count >= max_rows)
        return DLG_ERR_TEXT_OVERFLOW;
    if (layout->line_count >= DLG_MAX_LINES)
        return DLG_ERR_CAPACITY;
    line = &layout->lines[layout->line_count];
    line->first_glyph = glyph_count;
    line->glyph_count = 0u;
    line->cells = 0u;
    layout->line_count += 1u;
    return DLG_OK;
}

DlgStatus dlg_wrap(const uint8_t *text, size_t len, uint32_t max_cols,
                   uint32_t max_rows, DlgLayout *layout)
{
    size_t offset = 0u;
    int open_line = 0;
    DlgStatus status = DLG_OK;

    if (layout == NULL)
        return DLG_ERR_ARGUMENT;
    dlg_layout_clear(layout);
    if (text == NULL && len != 0u)
        return DLG_ERR_ARGUMENT;
    if (max_cols == 0u || max_rows == 0u)
        return DLG_ERR_ARGUMENT;
    if (len > (size_t)0xFFFFFFFFu)
        return DLG_ERR_CAPACITY;
    layout->source_bytes = (uint32_t)len;

    while (offset < len) {
        uint8_t first = text[offset];

        if (first == '\n' || first == '\r') {
            if (first == '\r' && offset + 1u < len &&
                text[offset + 1u] == '\n')
                offset += 2u;
            else
                offset += 1u;

            if (open_line) {
                open_line = 0;
            } else {
                status = add_line(layout, max_rows, layout->glyph_count);
                if (status != DLG_OK) {
                    dlg_layout_clear(layout);
                    return status;
                }
            }
            continue;
        }

        {
            DlgGlyph glyph;
            size_t next = 0u;
            DlgLine *line;

            status = dlg_decode_next(text, len, offset, &glyph, &next);
            if (status != DLG_OK) {
                dlg_layout_clear(layout);
                return status;
            }
            if (glyph.cells > max_cols) {
                dlg_layout_clear(layout);
                return DLG_ERR_BOX_TOO_NARROW;
            }
            if (layout->glyph_count >= DLG_MAX_PAGE_GLYPHS) {
                dlg_layout_clear(layout);
                return DLG_ERR_CAPACITY;
            }

            if (!open_line) {
                status = add_line(layout, max_rows, layout->glyph_count);
                if (status != DLG_OK) {
                    dlg_layout_clear(layout);
                    return status;
                }
                open_line = 1;
            }
            line = &layout->lines[layout->line_count - 1u];

            if (line->glyph_count != 0u &&
                line->cells + (uint32_t)glyph.cells > max_cols) {
                status = add_line(layout, max_rows, layout->glyph_count);
                if (status != DLG_OK) {
                    dlg_layout_clear(layout);
                    return status;
                }
                line = &layout->lines[layout->line_count - 1u];
            }

            layout->glyphs[layout->glyph_count] = glyph;
            layout->glyph_count += 1u;
            line->glyph_count += 1u;
            line->cells += (uint32_t)glyph.cells;
            if (line->cells > layout->max_cells)
                layout->max_cells = line->cells;
            offset = next;
        }
    }

    return DLG_OK;
}

DlgStatus dlg_make_pages(const uint8_t *text, size_t len,
                         uint32_t chars_per_page, DlgPage *pages,
                         uint32_t page_capacity, uint32_t *page_count)
{
    size_t offset = 0u;
    uint32_t count = 0u;

    if (page_count == NULL)
        return DLG_ERR_ARGUMENT;
    *page_count = 0u;
    if (text == NULL && len != 0u)
        return DLG_ERR_ARGUMENT;
    if (chars_per_page == 0u)
        return DLG_ERR_ARGUMENT;
    if (len != 0u && (pages == NULL || page_capacity == 0u))
        return DLG_ERR_ARGUMENT;

    while (offset < len) {
        size_t start = offset;
        uint32_t glyphs = 0u;
        DlgPage page;

        while (offset < len) {
            uint8_t first = text[offset];
            DlgGlyph glyph;
            size_t next = 0u;
            DlgStatus status;

            if (first == '\n' || first == '\r') {
                if (first == '\r' && offset + 1u < len &&
                    text[offset + 1u] == '\n')
                    offset += 2u;
                else
                    offset += 1u;
                continue;
            }
            if (glyphs >= chars_per_page)
                break;

            status = dlg_decode_next(text, len, offset, &glyph, &next);
            if (status != DLG_OK) {
                uint32_t i;
                *page_count = 0u;
                for (i = 0u; i < count; ++i)
                    memset(&pages[i], 0, sizeof(pages[i]));
                return status;
            }
            offset = next;
            glyphs += 1u;
        }

        page.byte_offset = start;
        page.byte_len = offset - start;
        page.glyph_count = glyphs;
        if (page.byte_len == 0u) {
            *page_count = 0u;
            return DLG_ERR_ENCODING;
        }
        if (count >= page_capacity) {
            uint32_t i;
            *page_count = 0u;
            for (i = 0u; i < count; ++i)
                memset(&pages[i], 0, sizeof(pages[i]));
            return DLG_ERR_CAPACITY;
        }
        pages[count] = page;
        count += 1u;
    }

    *page_count = count;
    return DLG_OK;
}

static int rect_inside(uint64_t x, uint64_t y, uint64_t w, uint64_t h,
                       uint32_t canvas_w, uint32_t canvas_h)
{
    if (x > (uint64_t)canvas_w || y > (uint64_t)canvas_h)
        return 0;
    if (w > (uint64_t)canvas_w - x)
        return 0;
    if (h > (uint64_t)canvas_h - y)
        return 0;
    return 1;
}

static int rects_overlap(const DlgRect *a, const DlgRect *b)
{
    uint64_t ax2 = (uint64_t)a->x + (uint64_t)a->w;
    uint64_t ay2 = (uint64_t)a->y + (uint64_t)a->h;
    uint64_t bx2 = (uint64_t)b->x + (uint64_t)b->w;
    uint64_t by2 = (uint64_t)b->y + (uint64_t)b->h;

    if (a->w == 0u || a->h == 0u || b->w == 0u || b->h == 0u)
        return 0;
    return (uint64_t)a->x < bx2 && (uint64_t)b->x < ax2 &&
           (uint64_t)a->y < by2 && (uint64_t)b->y < ay2;
}

static DlgStatus validate_config(const DlgConfig *config)
{
    uint64_t max_cols;
    uint64_t max_rows;
    uint64_t min_name_w;
    uint64_t min_name_h;

    if (config == NULL)
        return DLG_ERR_ARGUMENT;
    if (config->canvas_w == 0u || config->canvas_h == 0u ||
        config->cell_w == 0u || config->cell_h == 0u)
        return DLG_ERR_ARGUMENT;
    if (config->line_height < config->cell_h ||
        config->chars_per_page == 0u)
        return DLG_ERR_ARGUMENT;
    if (config->text_box.w == 0u || config->text_box.h == 0u)
        return DLG_ERR_GEOMETRY;
    if (!rect_inside(config->text_box.x, config->text_box.y,
                     config->text_box.w, config->text_box.h,
                     config->canvas_w, config->canvas_h))
        return DLG_ERR_GEOMETRY;

    max_cols = (uint64_t)config->text_box.w / (uint64_t)config->cell_w;
    max_rows = (uint64_t)config->text_box.h / (uint64_t)config->line_height;
    if (max_cols == 0u || max_rows == 0u)
        return DLG_ERR_BOX_TOO_NARROW;

    min_name_w = (uint64_t)config->name_pad * 2u + (uint64_t)config->cell_w;
    min_name_h = (uint64_t)config->name_pad * 2u + (uint64_t)config->cell_h;
    if (!rect_inside(config->name_x, config->name_y, min_name_w, min_name_h,
                     config->canvas_w, config->canvas_h))
        return DLG_ERR_GEOMETRY;
    return DLG_OK;
}

static DlgStatus build_name(const DlgConfig *config, const uint8_t *bytes,
                            size_t len, uint32_t generation,
                            DlgNameState *out)
{
    size_t offset = 0u;
    uint32_t total_cells = 0u;
    uint64_t width64;
    uint64_t height64;
    uint64_t cursor;
    uint32_t i;

    clear_name(out);
    if (bytes == NULL && len != 0u)
        return DLG_ERR_ARGUMENT;
    out->generation = generation;
    if (len == 0u)
        return DLG_OK;
    if (len > (size_t)DLG_MAX_NAME_BYTES)
        return DLG_ERR_NAME_OVERFLOW;

    while (offset < len) {
        DlgGlyph glyph;
        size_t next = 0u;
        DlgStatus status;

        if (bytes[offset] == '\n' || bytes[offset] == '\r')
            return DLG_ERR_ENCODING;
        status = dlg_decode_next(bytes, len, offset, &glyph, &next);
        if (status != DLG_OK)
            return status;
        if (out->glyph_count >= DLG_MAX_NAME_GLYPHS)
            return DLG_ERR_NAME_OVERFLOW;
        total_cells += (uint32_t)glyph.cells;
        out->glyphs[out->glyph_count].glyph = glyph;
        out->glyph_count += 1u;
        offset = next;
    }
    out->byte_len = (uint32_t)len;
    memcpy(out->bytes, bytes, len);

    width64 = (uint64_t)config->name_pad * 2u +
              (uint64_t)total_cells * (uint64_t)config->cell_w;
    height64 = (uint64_t)config->name_pad * 2u + (uint64_t)config->cell_h;
    if (width64 > (uint64_t)0xFFFFFFFFu ||
        height64 > (uint64_t)0xFFFFFFFFu)
        return DLG_ERR_NAME_OVERFLOW;
    out->rect.x = config->name_x;
    out->rect.y = config->name_y;
    out->rect.w = (uint32_t)width64;
    out->rect.h = (uint32_t)height64;
    if (!rect_inside(out->rect.x, out->rect.y, out->rect.w, out->rect.h,
                     config->canvas_w, config->canvas_h))
        return DLG_ERR_NAME_OVERFLOW;
    if (rects_overlap(&out->rect, &config->text_box))
        return DLG_ERR_GEOMETRY;

    cursor = (uint64_t)out->rect.x + (uint64_t)config->name_pad;
    for (i = 0u; i < out->glyph_count; ++i) {
        DlgPlacedGlyph *placed = &out->glyphs[i];
        uint64_t glyph_w = (uint64_t)placed->glyph.cells *
                           (uint64_t)config->cell_w;
        uint64_t glyph_x = cursor;
        uint64_t glyph_y = (uint64_t)out->rect.y + (uint64_t)config->name_pad;

        if (!rect_inside(glyph_x, glyph_y, glyph_w, config->cell_h,
                         config->canvas_w, config->canvas_h))
            return DLG_ERR_GEOMETRY;
        if (glyph_x < (uint64_t)out->rect.x ||
            glyph_x + glyph_w >
                (uint64_t)out->rect.x + (uint64_t)out->rect.w ||
            glyph_y + (uint64_t)config->cell_h >
                (uint64_t)out->rect.y + (uint64_t)out->rect.h)
            return DLG_ERR_GEOMETRY;
        placed->x = (uint32_t)glyph_x;
        placed->y = (uint32_t)glyph_y;
        placed->w = (uint32_t)glyph_w;
        placed->h = config->cell_h;
        placed->row = 0u;
        placed->baseline = placed->y + config->cell_h;
        cursor += glyph_w;
    }
    return DLG_OK;
}

static DlgStatus place_page(const DlgConfig *config, const uint8_t *page_bytes,
                            size_t page_len, size_t base_offset,
                            DlgLayout *layout, DlgPlacedGlyph *placed,
                            uint32_t *placed_count)
{
    uint32_t max_cols = config->text_box.w / config->cell_w;
    uint32_t max_rows = config->text_box.h / config->line_height;
    DlgStatus status;
    uint64_t text_right = (uint64_t)config->text_box.x + config->text_box.w;
    uint64_t text_bottom = (uint64_t)config->text_box.y + config->text_box.h;
    uint32_t placed_cursor = 0u;
    uint32_t line_index;

    *placed_count = 0u;
    status = dlg_wrap(page_bytes, page_len, max_cols, max_rows, layout);
    if (status != DLG_OK)
        return status;

    for (line_index = 0u; line_index < layout->line_count; ++line_index) {
        const DlgLine *line = &layout->lines[line_index];
        uint64_t cell_cursor = 0u;
        uint64_t y64 = (uint64_t)config->text_box.y +
                       (uint64_t)line_index * (uint64_t)config->line_height;
        uint32_t k;

        for (k = 0u; k < line->glyph_count; ++k) {
            const DlgGlyph *glyph =
                &layout->glyphs[line->first_glyph + k];
            DlgPlacedGlyph *dst;
            uint64_t x64 = (uint64_t)config->text_box.x +
                           cell_cursor * (uint64_t)config->cell_w;
            uint64_t w64 = (uint64_t)glyph->cells *
                           (uint64_t)config->cell_w;
            uint32_t absolute_offset = glyph->source_offset;

            if (base_offset + (size_t)absolute_offset > (size_t)0xFFFFFFFFu)
                return DLG_ERR_CAPACITY;
            absolute_offset = (uint32_t)(base_offset +
                                         (size_t)absolute_offset);
            if (x64 + w64 > text_right ||
                y64 + (uint64_t)config->cell_h > text_bottom)
                return DLG_ERR_TEXT_OVERFLOW;
            if (placed_cursor >= DLG_MAX_PAGE_GLYPHS)
                return DLG_ERR_CAPACITY;

            dst = &placed[placed_cursor];
            dst->glyph = *glyph;
            dst->glyph.source_offset = absolute_offset;
            dst->x = (uint32_t)x64;
            dst->y = (uint32_t)y64;
            dst->w = (uint32_t)w64;
            dst->h = config->cell_h;
            dst->row = line_index;
            dst->baseline = dst->y + config->cell_h;
            placed_cursor += 1u;
            cell_cursor += (uint64_t)glyph->cells;
        }
    }
    if (placed_cursor != layout->glyph_count)
        return DLG_ERR_STATE;
    *placed_count = placed_cursor;
    return DLG_OK;
}

DlgStatus dlg_init(DlgSession *session, const DlgConfig *config)
{
    DlgStatus status;

    if (session == NULL)
        return DLG_ERR_ARGUMENT;
    status = validate_config(config);
    if (status != DLG_OK)
        return status;

    memset(session, 0, sizeof(*session));
    session->config = *config;
    session->initialized = 1u;
    return DLG_OK;
}

DlgStatus dlg_set_name(DlgSession *session, const uint8_t *name,
                       size_t name_len)
{
    DlgNameState next;
    DlgStatus status;

    if (session == NULL || session->initialized == 0u)
        return DLG_ERR_STATE;
    if (session->name.generation == (uint32_t)0xFFFFFFFFu)
        return DLG_ERR_CAPACITY;
    status = build_name(&session->config, name, name_len,
                        session->name.generation + 1u, &next);
    if (status != DLG_OK)
        return status;

    if (session->name.glyph_count != 0u)
        session->name_clears += 1u;
    session->name = next;
    return DLG_OK;
}

DlgStatus dlg_begin(DlgSession *session, const uint8_t *name, size_t name_len,
                    const uint8_t *text, size_t text_len)
{
    DlgNameState next_name;
    DlgLayout next_layout;
    DlgPlacedGlyph next_placed[DLG_MAX_PAGE_GLYPHS];
    DlgPage next_pages[DLG_MAX_PAGES];
    uint8_t next_text[DLG_MAX_TEXT_BYTES];
    uint32_t next_page_count = 0u;
    uint32_t next_placed_count = 0u;
    uint32_t i;
    DlgStatus status;

    if (session == NULL || session->initialized == 0u)
        return DLG_ERR_STATE;
    if (text == NULL || text_len == 0u ||
        (name == NULL && name_len != 0u))
        return DLG_ERR_ARGUMENT;
    if (text_len > (size_t)DLG_MAX_TEXT_BYTES)
        return DLG_ERR_CAPACITY;
    if (session->name.generation == (uint32_t)0xFFFFFFFFu)
        return DLG_ERR_CAPACITY;

    status = build_name(&session->config, name, name_len,
                        session->name.generation + 1u, &next_name);
    if (status != DLG_OK)
        return status;

    memcpy(next_text, text, text_len);
    status = dlg_make_pages(next_text, text_len,
                            session->config.chars_per_page, next_pages,
                            DLG_MAX_PAGES, &next_page_count);
    if (status != DLG_OK)
        return status;
    if (next_page_count == 0u)
        return DLG_ERR_ARGUMENT;

    for (i = 0u; i < next_page_count; ++i) {
        memset(&next_layout, 0, sizeof(next_layout));
        status = dlg_wrap(next_text + next_pages[i].byte_offset,
                          next_pages[i].byte_len,
                          session->config.text_box.w / session->config.cell_w,
                          session->config.text_box.h /
                              session->config.line_height,
                          &next_layout);
        if (status != DLG_OK)
            return status;
    }

    memset(&next_layout, 0, sizeof(next_layout));
    status = place_page(&session->config,
                        next_text + next_pages[0u].byte_offset,
                        next_pages[0u].byte_len, next_pages[0u].byte_offset,
                        &next_layout, next_placed, &next_placed_count);
    if (status != DLG_OK)
        return status;

    if (session->name.glyph_count != 0u)
        session->name_clears += 1u;
    session->name = next_name;
    memcpy(session->text, next_text, text_len);
    session->text_size = (uint32_t)text_len;
    memcpy(session->pages, next_pages, sizeof(next_pages));
    session->page_count = next_page_count;
    session->page_index = 0u;
    session->layout = next_layout;
    memcpy(session->placed, next_placed, sizeof(next_placed));
    session->placed_count = next_placed_count;
    session->normal_advances = 0u;
    session->fast_forward_calls = 0u;
    session->fast_pages_advanced = 0u;
    session->page_steps = 0u;
    session->active = 1u;
    session->completed = 0u;
    return DLG_OK;
}

static DlgStatus step_page(DlgSession *session, int *advanced)
{
    if (session->active == 0u || session->completed != 0u)
        return DLG_ERR_STATE;

    if (session->page_index + 1u < session->page_count) {
        uint32_t next_index = session->page_index + 1u;
        DlgLayout next_layout;
        DlgPlacedGlyph next_placed[DLG_MAX_PAGE_GLYPHS];
        uint32_t next_placed_count = 0u;
        DlgStatus status = place_page(
            &session->config,
            session->text + session->pages[next_index].byte_offset,
            session->pages[next_index].byte_len,
            session->pages[next_index].byte_offset, &next_layout,
            next_placed, &next_placed_count);

        if (status != DLG_OK)
            return status;
        session->page_index = next_index;
        session->layout = next_layout;
        memcpy(session->placed, next_placed, sizeof(next_placed));
        session->placed_count = next_placed_count;
        session->page_steps += 1u;
        *advanced = 1;
        return DLG_OK;
    }

    session->completed = 1u;
    session->page_steps += 1u;
    *advanced = 0;
    return DLG_OK;
}

DlgStatus dlg_advance(DlgSession *session, int *advanced)
{
    DlgStatus status;

    if (session == NULL || advanced == NULL)
        return DLG_ERR_ARGUMENT;
    status = step_page(session, advanced);
    if (status == DLG_OK)
        session->normal_advances += 1u;
    return status;
}

DlgStatus dlg_fast_forward(DlgSession *session, uint32_t *pages_advanced)
{
    uint32_t advanced_pages = 0u;
    int advanced = 0;

    if (session == NULL || pages_advanced == NULL)
        return DLG_ERR_ARGUMENT;
    if (session->active == 0u || session->completed != 0u)
        return DLG_ERR_STATE;

    session->fast_forward_calls += 1u;
    while (session->completed == 0u) {
        DlgStatus status = step_page(session, &advanced);
        if (status != DLG_OK)
            return status;
        if (advanced)
            advanced_pages += 1u;
    }
    session->fast_pages_advanced += advanced_pages;
    *pages_advanced = advanced_pages;
    return DLG_OK;
}

int dlg_is_completed(const DlgSession *session)
{
    if (session == NULL || session->initialized == 0u)
        return 0;
    return session->completed != 0u;
}
