#include "layer_consumer.h"

#include <string.h>

static LcLayer *find_layer(LcConsumer *consumer, uint32_t layer_id)
{
    uint32_t i;
    for (i = 0u; i < LC_MAX_LAYERS; ++i) {
        if (consumer->layers[i].used &&
            consumer->layers[i].spec.layer_id == layer_id)
            return &consumer->layers[i];
    }
    return 0;
}

static bool valid_origin(const LcOrigin *origin)
{
    return origin != 0 && origin->script_id != 0u &&
           origin->statement_no != 0u && origin->caller_thread != 0u;
}

static void make_draw(const LcLayerSpec *spec, LcDraw *draw)
{
    int64_t left;
    int64_t top;
    int64_t right;
    int64_t bottom;

    memset(draw, 0, sizeof(*draw));
    draw->layer_id = spec->layer_id;
    draw->kind = spec->kind;
    draw->asset_id = spec->asset_id;
    draw->content_id = spec->content_id;
    draw->generation = spec->generation;
    draw->crop_x = spec->crop_x;
    draw->crop_y = spec->crop_y;
    draw->crop_w = spec->crop_w;
    draw->crop_h = spec->crop_h;
    draw->dest_x = spec->dest_x;
    draw->dest_y = spec->dest_y;
    draw->dest_w = spec->dest_w;
    draw->dest_h = spec->dest_h;
    draw->z = spec->z;
    draw->alpha = spec->alpha;
    draw->origin = spec->origin;

    left = (int64_t)spec->dest_x;
    top = (int64_t)spec->dest_y;
    right = left + (int64_t)spec->dest_w;
    bottom = top + (int64_t)spec->dest_h;
    if (left < 0)
        left = 0;
    if (top < 0)
        top = 0;
    if (right > (int64_t)LC_CANVAS_WIDTH)
        right = (int64_t)LC_CANVAS_WIDTH;
    if (bottom > (int64_t)LC_CANVAS_HEIGHT)
        bottom = (int64_t)LC_CANVAS_HEIGHT;
    if (right <= left || bottom <= top) {
        draw->clip_x = (int32_t)left;
        draw->clip_y = (int32_t)top;
        draw->clip_w = 0u;
        draw->clip_h = 0u;
    } else {
        draw->clip_x = (int32_t)left;
        draw->clip_y = (int32_t)top;
        draw->clip_w = (uint32_t)(right - left);
        draw->clip_h = (uint32_t)(bottom - top);
    }
}

static bool draw_before(const LcDraw *a, const LcDraw *b)
{
    if (a->z != b->z)
        return a->z < b->z;
    return a->layer_id < b->layer_id;
}

static LcError collect_sorted(const LcConsumer *consumer, LcDraw *out_draws,
                              uint32_t max_draws, uint32_t *out_count,
                              uint32_t *out_stale)
{
    uint32_t i;
    uint32_t needed = 0u;
    uint32_t stale = 0u;
    uint32_t n = 0u;

    if (consumer == 0 || out_count == 0)
        return LC_ERR_INVALID;

    for (i = 0u; i < LC_MAX_LAYERS; ++i) {
        const LcLayer *layer = &consumer->layers[i];
        if (!layer->used || !layer->spec.visible)
            continue;
        if (layer->spec.generation != consumer->generation) {
            stale++;
            continue;
        }
        needed++;
    }
    if (out_stale != 0)
        *out_stale = stale;
    if (needed > max_draws) {
        *out_count = needed;
        return LC_ERR_CAPACITY;
    }
    if (needed > 0u && out_draws == 0)
        return LC_ERR_INVALID;

    for (i = 0u; i < LC_MAX_LAYERS; ++i) {
        const LcLayer *layer = &consumer->layers[i];
        if (!layer->used || !layer->spec.visible)
            continue;
        if (layer->spec.generation != consumer->generation)
            continue;
        make_draw(&layer->spec, &out_draws[n]);
        n++;
    }

    for (i = 1u; i < n; ++i) {
        LcDraw key = out_draws[i];
        uint32_t j = i;
        while (j > 0u && draw_before(&key, &out_draws[j - 1u])) {
            out_draws[j] = out_draws[j - 1u];
            j--;
        }
        out_draws[j] = key;
    }
    *out_count = n;
    return LC_OK;
}

static uint32_t blend_pixel(uint32_t dst, uint32_t src, uint32_t alpha)
{
    uint32_t sb;
    uint32_t sg;
    uint32_t sr;
    uint32_t db;
    uint32_t dg;
    uint32_t dr;
    uint32_t da;
    uint32_t out_b;
    uint32_t out_g;
    uint32_t out_r;
    uint32_t out_a;

    if (alpha == 255u)
        return src;
    if (alpha == 0u)
        return dst;
    sb = src & 0xFFu;
    sg = (src >> 8) & 0xFFu;
    sr = (src >> 16) & 0xFFu;
    db = dst & 0xFFu;
    dg = (dst >> 8) & 0xFFu;
    dr = (dst >> 16) & 0xFFu;
    da = (dst >> 24) & 0xFFu;
    out_b = (sb * alpha + db * (255u - alpha) + 127u) / 255u;
    out_g = (sg * alpha + dg * (255u - alpha) + 127u) / 255u;
    out_r = (sr * alpha + dr * (255u - alpha) + 127u) / 255u;
    out_a = (255u * alpha + da * (255u - alpha) + 127u) / 255u;
    return (out_a << 24) | (out_r << 16) | (out_g << 8) | out_b;
}

void lc_init(LcConsumer *consumer, uint32_t generation)
{
    if (consumer == 0)
        return;
    memset(consumer, 0, sizeof(*consumer));
    consumer->generation = generation;
}

LcError lc_begin_generation(LcConsumer *consumer, uint32_t new_generation)
{
    uint32_t i;
    if (consumer == 0 || new_generation == 0u ||
        new_generation <= consumer->generation)
        return LC_ERR_INVALID;
    consumer->generation = new_generation;
    for (i = 0u; i < LC_MAX_LAYERS; ++i)
        consumer->layers[i].used = false;
    consumer->stats.generation_advances++;
    return LC_OK;
}

LcError lc_set_layer(LcConsumer *consumer, const LcLayerSpec *spec)
{
    uint32_t i;
    uint32_t free_slot = LC_MAX_LAYERS;
    LcLayer *target = 0;

    if (consumer == 0 || spec == 0)
        return LC_ERR_INVALID;
    if (spec->generation != consumer->generation) {
        consumer->stats.stale_generation_rejected++;
        return LC_ERR_STALE;
    }
    if (spec->layer_id == 0u || spec->asset_id == 0u ||
        spec->content_id == 0u || spec->image_width == 0u ||
        spec->image_height == 0u || spec->crop_w == 0u ||
        spec->crop_h == 0u || spec->dest_w == 0u || spec->dest_h == 0u ||
        spec->alpha > 255u)
        return LC_ERR_INVALID;
    if (spec->kind != LC_KIND_BG && spec->kind != LC_KIND_CHAR)
        return LC_ERR_INVALID;
    if (!valid_origin(&spec->origin))
        return LC_ERR_INVALID;
    if (spec->crop_x > spec->image_width ||
        spec->crop_w > spec->image_width - spec->crop_x ||
        spec->crop_y > spec->image_height ||
        spec->crop_h > spec->image_height - spec->crop_y) {
        consumer->stats.crop_rejected++;
        return LC_ERR_CROP;
    }

    for (i = 0u; i < LC_MAX_LAYERS; ++i) {
        if (consumer->layers[i].used) {
            if (consumer->layers[i].spec.layer_id == spec->layer_id) {
                target = &consumer->layers[i];
                break;
            }
        } else if (free_slot == LC_MAX_LAYERS) {
            free_slot = i;
        }
    }
    if (target == 0) {
        if (free_slot == LC_MAX_LAYERS)
            return LC_ERR_CAPACITY;
        target = &consumer->layers[free_slot];
        target->used = true;
    } else {
        consumer->stats.replaced_layers++;
    }
    target->spec = *spec;
    consumer->stats.set_layer_calls++;
    return LC_OK;
}

LcError lc_set_visible(LcConsumer *consumer, uint32_t layer_id, bool visible)
{
    LcLayer *layer;
    if (consumer == 0 || layer_id == 0u)
        return LC_ERR_INVALID;
    layer = find_layer(consumer, layer_id);
    if (layer == 0)
        return LC_ERR_NOT_FOUND;
    layer->spec.visible = visible;
    if (!visible)
        consumer->stats.hide_calls++;
    return LC_OK;
}

LcError lc_remove_layer(LcConsumer *consumer, uint32_t layer_id)
{
    LcLayer *layer;
    if (consumer == 0 || layer_id == 0u)
        return LC_ERR_INVALID;
    layer = find_layer(consumer, layer_id);
    if (layer == 0)
        return LC_ERR_NOT_FOUND;
    layer->used = false;
    return LC_OK;
}

LcError lc_build_display_list(LcConsumer *consumer, LcDraw *out_draws,
                              uint32_t max_draws, uint32_t *out_count)
{
    LcError error;
    uint32_t stale = 0u;
    if (consumer == 0 || out_count == 0)
        return LC_ERR_INVALID;
    if (max_draws > 0u && out_draws == 0)
        return LC_ERR_INVALID;
    consumer->stats.build_calls++;
    error = collect_sorted(consumer, out_draws, max_draws, out_count, &stale);
    consumer->stats.stale_refs_skipped += stale;
    if (error == LC_OK)
        consumer->stats.last_draw_count = *out_count;
    return error;
}

LcError lc_render(LcConsumer *consumer, uint32_t *bgra, uint32_t width,
                  uint32_t height)
{
    LcDraw draws[LC_MAX_LAYERS];
    uint32_t count = 0u;
    uint32_t stale = 0u;
    LcError error;
    uint32_t d;
    uint32_t drawn = 0u;
    uint32_t clipped = 0u;
    uint32_t total_pixels = LC_CANVAS_WIDTH * LC_CANVAS_HEIGHT;

    if (consumer == 0 || bgra == 0)
        return LC_ERR_INVALID;
    if (width != LC_CANVAS_WIDTH || height != LC_CANVAS_HEIGHT)
        return LC_ERR_CANVAS;

    error = collect_sorted(consumer, draws, LC_MAX_LAYERS, &count, &stale);
    consumer->stats.stale_refs_skipped += stale;
    if (error != LC_OK)
        return error;

    consumer->stats.render_calls++;
    consumer->stats.last_draw_count = count;

    for (d = 0u; d < total_pixels; ++d)
        bgra[d] = LC_CLEAR_BGRA;

    for (d = 0u; d < count; ++d) {
        const LcDraw *draw = &draws[d];
        uint64_t total =
            (uint64_t)draw->dest_w * (uint64_t)draw->dest_h;
        uint64_t visible =
            (uint64_t)draw->clip_w * (uint64_t)draw->clip_h;
        uint64_t clipped64 = total > visible ? total - visible : 0u;
        int64_t py;
        int64_t px;

        clipped += (uint32_t)clipped64;
        if (draw->clip_w == 0u || draw->clip_h == 0u || draw->alpha == 0u)
            continue;

        for (py = (int64_t)draw->clip_y;
             py < (int64_t)draw->clip_y + (int64_t)draw->clip_h; ++py) {
            for (px = (int64_t)draw->clip_x;
                 px < (int64_t)draw->clip_x + (int64_t)draw->clip_w; ++px) {
                uint32_t rx = (uint32_t)(px - (int64_t)draw->dest_x);
                uint32_t ry = (uint32_t)(py - (int64_t)draw->dest_y);
                uint32_t sx =
                    draw->crop_x +
                    (uint32_t)(((uint64_t)rx * draw->crop_w) /
                               draw->dest_w);
                uint32_t sy =
                    draw->crop_y +
                    (uint32_t)(((uint64_t)ry * draw->crop_h) /
                               draw->dest_h);
                uint32_t src =
                    lc_source_pixel(draw->content_id, sx, sy);
                uint32_t index = (uint32_t)py * width + (uint32_t)px;
                bgra[index] = blend_pixel(bgra[index], src, draw->alpha);
                drawn++;
            }
        }
    }

    consumer->stats.last_pixels_drawn = drawn;
    consumer->stats.last_pixels_clipped = clipped;
    return LC_OK;
}

uint32_t lc_source_pixel(uint32_t content_id, uint32_t image_x,
                         uint32_t image_y)
{
    uint32_t b = (content_id * 31u + image_x * 7u + image_y * 13u) & 0xFFu;
    uint32_t g = (content_id * 17u + image_x * 11u + image_y * 5u) & 0xFFu;
    uint32_t r = (content_id * 23u + image_x * 3u + image_y * 19u) & 0xFFu;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

const char *lc_error_name(LcError error)
{
    switch (error) {
    case LC_OK:
        return "LC_OK";
    case LC_ERR_INVALID:
        return "LC_ERR_INVALID";
    case LC_ERR_CAPACITY:
        return "LC_ERR_CAPACITY";
    case LC_ERR_STALE:
        return "LC_ERR_STALE";
    case LC_ERR_CROP:
        return "LC_ERR_CROP";
    case LC_ERR_CANVAS:
        return "LC_ERR_CANVAS";
    case LC_ERR_NOT_FOUND:
        return "LC_ERR_NOT_FOUND";
    default:
        return "LC_ERR_UNKNOWN";
    }
}
