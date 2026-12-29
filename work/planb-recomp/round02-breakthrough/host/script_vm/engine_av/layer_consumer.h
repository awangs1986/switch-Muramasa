#ifndef ENGINE_AV_LAYER_CONSUMER_H
#define ENGINE_AV_LAYER_CONSUMER_H

#include <stdbool.h>
#include <stdint.h>

#define LC_CANVAS_WIDTH 1024u
#define LC_CANVAS_HEIGHT 576u
#define LC_MAX_LAYERS 16u
#define LC_CLEAR_BGRA 0x00000000u

typedef enum LcError {
    LC_OK = 0,
    LC_ERR_INVALID,
    LC_ERR_CAPACITY,
    LC_ERR_STALE,
    LC_ERR_CROP,
    LC_ERR_CANVAS,
    LC_ERR_NOT_FOUND
} LcError;

typedef enum LcKind {
    LC_KIND_BG = 0,
    LC_KIND_CHAR = 1
} LcKind;

typedef struct LcOrigin {
    uint32_t script_id;
    uint32_t statement_no;
    uint32_t caller_thread;
} LcOrigin;

typedef struct LcLayerSpec {
    uint32_t layer_id;
    LcKind kind;
    uint32_t asset_id;
    uint32_t content_id;
    uint32_t generation;
    uint32_t image_width;
    uint32_t image_height;
    uint32_t crop_x;
    uint32_t crop_y;
    uint32_t crop_w;
    uint32_t crop_h;
    int32_t dest_x;
    int32_t dest_y;
    uint32_t dest_w;
    uint32_t dest_h;
    uint32_t z;
    uint32_t alpha;
    bool visible;
    LcOrigin origin;
} LcLayerSpec;

typedef struct LcLayer {
    bool used;
    LcLayerSpec spec;
} LcLayer;

typedef struct LcDraw {
    uint32_t layer_id;
    LcKind kind;
    uint32_t asset_id;
    uint32_t content_id;
    uint32_t generation;
    uint32_t crop_x;
    uint32_t crop_y;
    uint32_t crop_w;
    uint32_t crop_h;
    int32_t dest_x;
    int32_t dest_y;
    uint32_t dest_w;
    uint32_t dest_h;
    int32_t clip_x;
    int32_t clip_y;
    uint32_t clip_w;
    uint32_t clip_h;
    uint32_t z;
    uint32_t alpha;
    LcOrigin origin;
} LcDraw;

typedef struct LcStats {
    uint32_t set_layer_calls;
    uint32_t replaced_layers;
    uint32_t stale_generation_rejected;
    uint32_t crop_rejected;
    uint32_t hide_calls;
    uint32_t build_calls;
    uint32_t render_calls;
    uint32_t generation_advances;
    uint32_t stale_refs_skipped;
    uint32_t last_draw_count;
    uint32_t last_pixels_drawn;
    uint32_t last_pixels_clipped;
} LcStats;

typedef struct LcConsumer {
    uint32_t generation;
    LcLayer layers[LC_MAX_LAYERS];
    LcStats stats;
} LcConsumer;

void lc_init(LcConsumer *consumer, uint32_t generation);
LcError lc_begin_generation(LcConsumer *consumer, uint32_t new_generation);
LcError lc_set_layer(LcConsumer *consumer, const LcLayerSpec *spec);
LcError lc_set_visible(LcConsumer *consumer, uint32_t layer_id, bool visible);
LcError lc_remove_layer(LcConsumer *consumer, uint32_t layer_id);
LcError lc_build_display_list(LcConsumer *consumer, LcDraw *out_draws,
                              uint32_t max_draws, uint32_t *out_count);
LcError lc_render(LcConsumer *consumer, uint32_t *bgra, uint32_t width,
                  uint32_t height);
uint32_t lc_source_pixel(uint32_t content_id, uint32_t image_x,
                         uint32_t image_y);
const char *lc_error_name(LcError error);

#endif
