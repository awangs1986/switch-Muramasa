#include <stdio.h>
#include <string.h>

#include "audio_consumer.h"
#include "layer_consumer.h"
#include "resource_resolver.h"

static const char *g_case_name = "";
static unsigned g_case_checks = 0u;
static unsigned g_total_checks = 0u;
static unsigned g_failures = 0u;

static int expect_u32(uint32_t actual, uint32_t expected, const char *expr,
                      int line)
{
    ++g_case_checks;
    ++g_total_checks;
    if (actual == expected)
        return 1;
    ++g_failures;
    fprintf(stderr,
            "FAIL case=%s line=%d expr=%s actual=%u expected=%u\n",
            g_case_name, line, expr, (unsigned)actual, (unsigned)expected);
    return 0;
}

static int expect_i32(int32_t actual, int32_t expected, const char *expr,
                      int line)
{
    ++g_case_checks;
    ++g_total_checks;
    if (actual == expected)
        return 1;
    ++g_failures;
    fprintf(stderr,
            "FAIL case=%s line=%d expr=%s actual=%d expected=%d\n",
            g_case_name, line, expr, (int)actual, (int)expected);
    return 0;
}

static int expect_str(const char *actual, const char *expected,
                      const char *expr, int line)
{
    ++g_case_checks;
    ++g_total_checks;
    if (actual != 0 && expected != 0 && strcmp(actual, expected) == 0)
        return 1;
    ++g_failures;
    fprintf(stderr,
            "FAIL case=%s line=%d expr=%s actual=%s expected=%s\n",
            g_case_name, line, expr, actual != 0 ? actual : "(null)",
            expected != 0 ? expected : "(null)");
    return 0;
}

#define EXPECT_U32(actual, expected)                                           \
    expect_u32((uint32_t)(actual), (uint32_t)(expected), #actual, __LINE__)
#define EXPECT_I32(actual, expected)                                           \
    expect_i32((int32_t)(actual), (int32_t)(expected), #actual, __LINE__)
#define EXPECT_TRUE(cond)                                                      \
    expect_u32((cond) ? 1u : 0u, 1u, #cond, __LINE__)
#define EXPECT_STR(actual, expected)                                           \
    expect_str((actual), (expected), #actual, __LINE__)

static RrOrigin make_rr_origin(uint32_t script, uint32_t statement,
                               uint32_t thread)
{
    RrOrigin origin;
    origin.script_id = script;
    origin.statement_no = statement;
    origin.caller_thread = thread;
    return origin;
}

static AcOrigin make_ac_origin(uint32_t script, uint32_t statement,
                               uint32_t thread)
{
    AcOrigin origin;
    origin.script_id = script;
    origin.statement_no = statement;
    origin.caller_thread = thread;
    return origin;
}

static LcLayerSpec make_layer(uint32_t layer_id, LcKind kind,
                              uint32_t asset_id, uint32_t content_id,
                              uint32_t generation, uint32_t image_width,
                              uint32_t image_height, uint32_t crop_x,
                              uint32_t crop_y, uint32_t crop_w,
                              uint32_t crop_h, int32_t dest_x, int32_t dest_y,
                              uint32_t dest_w, uint32_t dest_h, uint32_t z,
                              uint32_t alpha, bool visible)
{
    LcLayerSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.layer_id = layer_id;
    spec.kind = kind;
    spec.asset_id = asset_id;
    spec.content_id = content_id;
    spec.generation = generation;
    spec.image_width = image_width;
    spec.image_height = image_height;
    spec.crop_x = crop_x;
    spec.crop_y = crop_y;
    spec.crop_w = crop_w;
    spec.crop_h = crop_h;
    spec.dest_x = dest_x;
    spec.dest_y = dest_y;
    spec.dest_w = dest_w;
    spec.dest_h = dest_h;
    spec.z = z;
    spec.alpha = alpha;
    spec.visible = visible;
    spec.origin.script_id = 3u;
    spec.origin.statement_no = 40u;
    spec.origin.caller_thread = 7u;
    return spec;
}

static uint32_t test_blend(uint32_t dst, uint32_t src, uint32_t alpha)
{
    uint32_t sb = src & 0xFFu;
    uint32_t sg = (src >> 8) & 0xFFu;
    uint32_t sr = (src >> 16) & 0xFFu;
    uint32_t db = dst & 0xFFu;
    uint32_t dg = (dst >> 8) & 0xFFu;
    uint32_t dr = (dst >> 16) & 0xFFu;
    uint32_t da = (dst >> 24) & 0xFFu;
    uint32_t out_b;
    uint32_t out_g;
    uint32_t out_r;
    uint32_t out_a;
    if (alpha == 255u)
        return src;
    if (alpha == 0u)
        return dst;
    out_b = (sb * alpha + db * (255u - alpha) + 127u) / 255u;
    out_g = (sg * alpha + dg * (255u - alpha) + 127u) / 255u;
    out_r = (sr * alpha + dr * (255u - alpha) + 127u) / 255u;
    out_a = (255u * alpha + da * (255u - alpha) + 127u) / 255u;
    return (out_a << 24) | (out_r << 16) | (out_g << 8) | out_b;
}

static uint32_t g_canvas[LC_CANVAS_WIDTH * LC_CANVAS_HEIGHT];

static uint32_t canvas_at(uint32_t x, uint32_t y)
{
    return g_canvas[y * LC_CANVAS_WIDTH + x];
}

static void case_resource_alias_missing_selection(void)
{
    RrResolver resolver;
    RrOrigin origin = make_rr_origin(3u, 12u, 7u);
    RrOrigin bad_origin = make_rr_origin(3u, 12u, 0u);
    RrHandle handle;
    RrHandle handle2;
    const RrAsset *asset = 0;
    uint32_t content = 0u;
    uint32_t address = 0u;

    g_case_name = "resource_alias_missing_selection";
    g_case_checks = 0u;
    rr_init(&resolver, 11u, 1u);

    EXPECT_U32(rr_register_asset(&resolver, 1u, "bg/room", 100u, 5u), RR_OK);
    EXPECT_U32(rr_register_asset(&resolver, 2u, "ch/aria", 200u, 6u), RR_OK);
    EXPECT_U32(rr_register_asset(&resolver, 3u, "bg/other", 300u, 7u), RR_OK);
    EXPECT_U32(rr_register_asset(&resolver, 1u, "dup/id", 400u, 8u),
               RR_ERR_DUPLICATE);
    EXPECT_U32(rr_register_asset(&resolver, 4u, "bg/room", 400u, 8u),
               RR_ERR_DUPLICATE);
    EXPECT_U32(resolver.stats.duplicate_errors, 2u);

    EXPECT_U32(rr_register_alias(&resolver, "room_alias", "bg/room"), RR_OK);
    EXPECT_U32(rr_register_alias(&resolver, "bg/current", "room_alias"), RR_OK);
    EXPECT_U32(rr_register_alias(&resolver, "loop_a", "loop_b"), RR_OK);
    EXPECT_U32(rr_register_alias(&resolver, "loop_b", "loop_a"), RR_OK);
    EXPECT_U32(rr_register_alias(&resolver, "missing_alias", "no/such"), RR_OK);
    EXPECT_U32(rr_register_alias(&resolver, "ch/aria", "bg/room"), RR_OK);
    EXPECT_U32(rr_register_alias(&resolver, "room_alias", "other"),
               RR_ERR_DUPLICATE);

    EXPECT_U32(rr_resolve(&resolver, "bg/room", &origin, &handle), RR_OK);
    EXPECT_U32(handle.instance_id, 11u);
    EXPECT_U32(handle.scene_generation, 1u);
    EXPECT_U32(handle.asset_id, 1u);
    EXPECT_U32(handle.asset_generation, 1u);
    EXPECT_U32(handle.address_id, 100u);
    EXPECT_U32(handle.content_id, 5u);
    EXPECT_U32(handle.origin.script_id, 3u);
    EXPECT_U32(handle.origin.statement_no, 12u);
    EXPECT_U32(handle.origin.caller_thread, 7u);

    EXPECT_U32(rr_resolve(&resolver, "bg/current", &origin, &handle2), RR_OK);
    EXPECT_U32(handle2.asset_id, 1u);
    EXPECT_U32(handle2.content_id, 5u);
    EXPECT_U32(handle2.address_id, 100u);
    EXPECT_U32(handle2.origin.caller_thread, 7u);
    EXPECT_U32(rr_find_asset_by_id(&resolver, 1u, &asset), RR_OK);
    EXPECT_TRUE(asset != 0);
    if (asset != 0) {
        EXPECT_U32(asset->resolve_count, 2u);
        EXPECT_U32(asset->consume_count, 0u);
    }

    EXPECT_U32(rr_resolve(&resolver, "ch/aria", &origin, &handle), RR_OK);
    EXPECT_U32(handle.asset_id, 2u);
    EXPECT_U32(handle.content_id, 6u);
    EXPECT_U32(rr_find_asset_by_id(&resolver, 2u, &asset), RR_OK);
    if (asset != 0)
        EXPECT_U32(asset->resolve_count, 1u);

    memset(&handle, 0xAB, sizeof(handle));
    EXPECT_U32(rr_resolve(&resolver, "no/such", &origin, &handle),
               RR_ERR_NOT_FOUND);
    EXPECT_U32(handle.instance_id, 0u);
    EXPECT_U32(handle.asset_id, 0u);
    EXPECT_U32(handle.content_id, 0u);
    EXPECT_U32(resolver.stats.resolve_missing, 1u);
    EXPECT_STR(resolver.stats.last_resolve_name, "no/such");
    EXPECT_U32(resolver.stats.last_origin.statement_no, 12u);

    EXPECT_U32(rr_resolve(&resolver, "loop_a", &origin, &handle),
               RR_ERR_ALIAS_LOOP);
    EXPECT_U32(resolver.stats.resolve_alias_loop, 1u);
    EXPECT_U32(rr_resolve(&resolver, "missing_alias", &origin, &handle),
               RR_ERR_NOT_FOUND);
    EXPECT_U32(resolver.stats.resolve_missing, 2u);

    EXPECT_U32(rr_resolve(&resolver, "bg/room", &bad_origin, &handle),
               RR_ERR_INVALID);
    EXPECT_U32(resolver.stats.resolve_calls, 6u);
    EXPECT_U32(resolver.stats.resolve_ok, 3u);

    EXPECT_U32(rr_find_asset_by_id(&resolver, 3u, &asset), RR_OK);
    if (asset != 0) {
        EXPECT_U32(asset->resolve_count, 0u);
        EXPECT_U32(asset->consume_count, 0u);
    }
    EXPECT_U32(rr_pending_count(&resolver), 0u);
    EXPECT_U32(resolver.stats.begin_load_ok, 0u);

    EXPECT_U32(rr_resolve(&resolver, "bg/room", &origin, &handle), RR_OK);
    EXPECT_U32(rr_consume(&resolver, &handle, &content, &address),
               RR_ERR_NOT_READY);
    EXPECT_U32(resolver.stats.not_ready_consume_rejected, 1u);
    EXPECT_U32(resolver.stats.resolve_ok, 4u);
}

static void case_resource_generation_and_late_results(void)
{
    RrResolver resolver;
    RrResolver other;
    RrOrigin origin = make_rr_origin(5u, 20u, 9u);
    RrHandle h1;
    RrHandle h2;
    RrHandle h3;
    RrHandle h4;
    RrHandle h5;
    RrHandle oh;
    uint32_t req1 = 0u;
    uint32_t req2 = 0u;
    uint32_t req3 = 0u;
    uint32_t req4 = 0u;
    uint32_t req5 = 0u;
    uint32_t oreq = 0u;
    uint32_t content = 0u;
    uint32_t address = 0u;
    uint32_t ocontent = 0u;
    uint32_t oaddress = 0u;

    g_case_name = "resource_generation_and_late_results";
    g_case_checks = 0u;
    rr_init(&resolver, 11u, 1u);
    EXPECT_U32(rr_register_asset(&resolver, 1u, "voice/a", 500u, 10u),
               RR_OK);
    EXPECT_U32(rr_resolve(&resolver, "voice/a", &origin, &h1), RR_OK);
    EXPECT_U32(rr_begin_load(&resolver, &h1, &req1), RR_OK);
    EXPECT_U32(req1, 1u);
    EXPECT_U32(rr_pending_count(&resolver), 1u);
    EXPECT_U32(rr_begin_load(&resolver, &h1, &req2), RR_ERR_BUSY);
    EXPECT_U32(resolver.stats.busy_begin_rejected, 1u);

    EXPECT_U32(rr_complete_load(&resolver, req1, 99u, 1u, 10u),
               RR_ERR_LATE_OWNER);
    EXPECT_U32(resolver.stats.late_owner_rejected, 1u);
    EXPECT_U32(rr_consume(&resolver, &h1, &content, &address),
               RR_ERR_NOT_READY);
    EXPECT_U32(resolver.stats.not_ready_consume_rejected, 1u);
    EXPECT_U32(rr_complete_load(&resolver, req1, 11u, 1u, 11u),
               RR_ERR_STALE_GENERATION);
    EXPECT_U32(resolver.stats.stale_generation_rejected, 1u);
    EXPECT_U32(rr_complete_load(&resolver, req1, 11u, 2u, 10u),
               RR_ERR_STALE_GENERATION);
    EXPECT_U32(resolver.stats.stale_generation_rejected, 2u);
    EXPECT_U32(rr_complete_load(&resolver, req1, 11u, 1u, 10u), RR_OK);
    EXPECT_U32(resolver.stats.complete_ok, 1u);
    EXPECT_U32(rr_complete_load(&resolver, req1, 11u, 1u, 10u),
               RR_ERR_DUPLICATE_RESULT);
    EXPECT_U32(resolver.stats.duplicate_result_rejected, 1u);
    EXPECT_U32(rr_consume(&resolver, &h1, &content, &address), RR_OK);
    EXPECT_U32(content, 10u);
    EXPECT_U32(address, 500u);
    EXPECT_U32(rr_pending_count(&resolver), 0u);
    EXPECT_U32(rr_begin_load(&resolver, &h1, &req2), RR_ERR_BUSY);
    EXPECT_U32(resolver.stats.busy_begin_rejected, 2u);

    EXPECT_U32(rr_replace_content(&resolver, 1u, 20u), RR_OK);
    EXPECT_U32(resolver.stats.replace_count, 1u);
    EXPECT_U32(rr_consume(&resolver, &h1, &content, &address),
               RR_ERR_STALE);
    EXPECT_U32(resolver.stats.stale_consume_rejected, 1u);
    EXPECT_U32(rr_begin_load(&resolver, &h1, &req2), RR_ERR_STALE);
    EXPECT_U32(resolver.stats.stale_begin_rejected, 1u);

    EXPECT_U32(rr_resolve(&resolver, "voice/a", &origin, &h2), RR_OK);
    EXPECT_U32(h2.asset_generation, 2u);
    EXPECT_U32(h2.content_id, 20u);
    EXPECT_U32(h2.address_id, 500u);
    EXPECT_U32(rr_consume(&resolver, &h2, &content, &address),
               RR_ERR_NOT_READY);
    EXPECT_U32(rr_begin_load(&resolver, &h2, &req2), RR_OK);
    EXPECT_U32(req2, 2u);
    EXPECT_U32(rr_pending_count(&resolver), 1u);
    EXPECT_U32(rr_replace_content(&resolver, 1u, 30u), RR_OK);
    EXPECT_U32(resolver.stats.replace_count, 2u);
    EXPECT_U32(rr_complete_load(&resolver, req2, 11u, 1u, 20u),
               RR_ERR_STALE_GENERATION);
    EXPECT_U32(resolver.stats.stale_generation_rejected, 3u);
    EXPECT_U32(rr_consume(&resolver, &h2, &content, &address),
               RR_ERR_STALE);
    EXPECT_U32(resolver.stats.stale_consume_rejected, 2u);

    EXPECT_U32(rr_resolve(&resolver, "voice/a", &origin, &h3), RR_OK);
    EXPECT_U32(h3.asset_generation, 3u);
    EXPECT_U32(h3.content_id, 30u);
    EXPECT_U32(rr_begin_load(&resolver, &h3, &req3), RR_OK);
    EXPECT_U32(req3, 3u);
    EXPECT_U32(rr_complete_load(&resolver, req3, 11u, 1u, 30u), RR_OK);
    EXPECT_U32(rr_consume(&resolver, &h3, &content, &address), RR_OK);
    EXPECT_U32(content, 30u);
    EXPECT_U32(address, 500u);

    EXPECT_U32(rr_advance_generation(&resolver, 2u), RR_OK);
    EXPECT_U32(resolver.stats.generation_advances, 1u);
    EXPECT_U32(rr_advance_generation(&resolver, 2u), RR_ERR_INVALID);
    EXPECT_U32(rr_consume(&resolver, &h3, &content, &address),
               RR_ERR_STALE);
    EXPECT_U32(resolver.stats.stale_consume_rejected, 3u);
    EXPECT_U32(rr_resolve(&resolver, "voice/a", &origin, &h4), RR_OK);
    EXPECT_U32(h4.scene_generation, 2u);
    EXPECT_U32(h4.asset_generation, 3u);
    EXPECT_U32(rr_consume(&resolver, &h4, &content, &address),
               RR_ERR_NOT_READY);
    EXPECT_U32(rr_begin_load(&resolver, &h4, &req4), RR_OK);
    EXPECT_U32(req4, 4u);
    EXPECT_U32(rr_advance_generation(&resolver, 3u), RR_OK);
    EXPECT_U32(rr_complete_load(&resolver, req4, 11u, 2u, 30u),
               RR_ERR_STALE_GENERATION);
    EXPECT_U32(resolver.stats.stale_generation_rejected, 4u);
    EXPECT_U32(rr_consume(&resolver, &h4, &content, &address),
               RR_ERR_STALE);

    EXPECT_U32(rr_resolve(&resolver, "voice/a", &origin, &h5), RR_OK);
    EXPECT_U32(h5.scene_generation, 3u);
    EXPECT_U32(h5.asset_generation, 3u);
    EXPECT_U32(rr_begin_load(&resolver, &h5, &req5), RR_OK);
    EXPECT_U32(req5, 5u);
    EXPECT_U32(rr_complete_load(&resolver, req5, 11u, 3u, 30u), RR_OK);
    EXPECT_U32(rr_consume(&resolver, &h5, &content, &address), RR_OK);
    EXPECT_U32(content, 30u);
    EXPECT_U32(rr_complete_load(&resolver, req4, 11u, 2u, 30u),
               RR_ERR_STALE_GENERATION);
    EXPECT_U32(rr_complete_load(&resolver, req3, 11u, 1u, 30u),
               RR_ERR_STALE_GENERATION);
    EXPECT_U32(rr_consume(&resolver, &h5, &content, &address), RR_OK);
    EXPECT_U32(content, 30u);

    rr_init(&other, 22u, 1u);
    EXPECT_U32(rr_register_asset(&other, 1u, "voice/a", 500u, 10u), RR_OK);
    EXPECT_U32(rr_resolve(&other, "voice/a", &origin, &oh), RR_OK);
    EXPECT_U32(rr_begin_load(&other, &oh, &oreq), RR_OK);
    EXPECT_U32(oreq, 1u);
    EXPECT_U32(rr_complete_load(&resolver, oreq, 22u, 3u, 10u),
               RR_ERR_LATE_OWNER);
    EXPECT_U32(resolver.stats.late_owner_rejected, 2u);
    EXPECT_U32(rr_complete_load(&other, oreq, 22u, 1u, 10u), RR_OK);
    EXPECT_U32(rr_consume(&other, &oh, &ocontent, &oaddress), RR_OK);
    EXPECT_U32(ocontent, 10u);
    EXPECT_U32(oaddress, 500u);
    EXPECT_U32(rr_consume(&resolver, &h5, &content, &address), RR_OK);
    EXPECT_U32(content, 30u);
}

static void case_audio_play_loop_fade_and_stale(void)
{
    AcConsumer consumer;
    AcOrigin origin = make_ac_origin(6u, 30u, 9u);
    const AcChannel *ch;
    const AcCompletion *comp;
    uint32_t gen = 0u;

    g_case_name = "audio_play_loop_fade_and_stale";
    g_case_checks = 0u;
    ac_init(&consumer, false);
    EXPECT_U32(ac_register_clip(&consumer, 1u, 100u), AC_OK);
    EXPECT_U32(ac_register_clip(&consumer, 2u, 4u), AC_OK);
    EXPECT_U32(ac_register_clip(&consumer, 1u, 20u),
               AC_ERR_DUPLICATE_CLIP);
    EXPECT_U32(ac_register_clip(&consumer, 3u, 0u), AC_ERR_INVALID);

    EXPECT_U32(ac_play(&consumer, 0u, 10u, 99u, 50u, false, 0u, &origin,
                       &gen),
               AC_ERR_MISSING_CLIP);
    EXPECT_U32(consumer.stats.missing_clip_errors, 1u);
    EXPECT_U32(ac_active_channels(&consumer), 0u);
    EXPECT_U32(ac_completion_count(&consumer), 0u);

    EXPECT_U32(ac_play(&consumer, 0u, 10u, 1u, 80u, true, 0u, &origin,
                       &gen),
               AC_OK);
    EXPECT_U32(gen, 1u);
    ch = &consumer.channels[0];
    EXPECT_U32(ch->state, AC_STATE_PLAYING);
    EXPECT_U32(ch->cue_id, 10u);
    EXPECT_U32(ch->clip_id, 1u);
    EXPECT_U32(ch->generation, 1u);
    EXPECT_U32(ch->sample_cursor, 0u);
    EXPECT_U32(ch->clip_length, 100u);
    EXPECT_U32(ch->volume, 80u);
    EXPECT_TRUE(ch->loop);
    EXPECT_U32(ch->origin.statement_no, 30u);

    EXPECT_U32(ac_play(&consumer, 0u, 99u, 1u, 50u, false, 0u, &origin,
                       &gen),
               AC_ERR_CHANNEL_BUSY);
    EXPECT_U32(consumer.stats.busy_channel_errors, 1u);
    EXPECT_U32(ch->cue_id, 10u);
    EXPECT_U32(ch->generation, 1u);
    EXPECT_U32(ac_completion_count(&consumer), 0u);

    EXPECT_U32(ac_advance(&consumer, 10u), AC_OK);
    EXPECT_U32(ch->sample_cursor, 10u);
    EXPECT_U32(ch->volume, 80u);
    EXPECT_U32(ac_completion_count(&consumer), 0u);
    EXPECT_U32(consumer.stats.mixed_frames, 10u);
    EXPECT_U32(consumer.stats.active_mix_frames, 10u);
    EXPECT_U32(consumer.stats.underrun_frames, 0u);

    EXPECT_U32(ac_advance(&consumer, 95u), AC_OK);
    EXPECT_U32(ch->sample_cursor, 5u);
    EXPECT_U32(consumer.stats.loop_wraps, 1u);
    EXPECT_U32(ac_completion_count(&consumer), 0u);
    EXPECT_U32(consumer.stats.mixed_frames, 105u);
    EXPECT_U32(consumer.stats.underrun_frames, 0u);

    EXPECT_U32(ac_stop(&consumer, 0u, 4u), AC_OK);
    EXPECT_U32(consumer.stats.stop_calls, 1u);
    EXPECT_U32(ch->state, AC_STATE_FADING_OUT);
    EXPECT_U32(ch->fade_total, 4u);
    EXPECT_U32(ac_advance(&consumer, 1u), AC_OK);
    EXPECT_U32(ch->sample_cursor, 6u);
    EXPECT_U32(ch->volume, 60u);
    EXPECT_U32(ch->state, AC_STATE_FADING_OUT);
    EXPECT_U32(consumer.stats.fade_frames, 1u);
    EXPECT_U32(ac_advance(&consumer, 1u), AC_OK);
    EXPECT_U32(ch->sample_cursor, 7u);
    EXPECT_U32(ch->volume, 40u);
    EXPECT_U32(consumer.stats.fade_frames, 2u);
    EXPECT_U32(ac_advance(&consumer, 1u), AC_OK);
    EXPECT_U32(ch->sample_cursor, 8u);
    EXPECT_U32(ch->volume, 20u);
    EXPECT_U32(consumer.stats.fade_frames, 3u);
    EXPECT_U32(ac_advance(&consumer, 1u), AC_OK);
    EXPECT_U32(ch->sample_cursor, 9u);
    EXPECT_U32(ch->volume, 0u);
    EXPECT_U32(ch->state, AC_STATE_IDLE);
    EXPECT_U32(consumer.stats.fade_frames, 4u);
    EXPECT_U32(ac_completion_count(&consumer), 1u);
    comp = ac_completion_at(&consumer, 0u);
    EXPECT_TRUE(comp != 0);
    EXPECT_U32(comp->cue_id, 10u);
    EXPECT_U32(comp->channel, 0u);
    EXPECT_U32(comp->generation, 1u);
    EXPECT_U32(comp->clip_id, 1u);
    EXPECT_U32(comp->sample_cursor, 9u);
    EXPECT_U32(comp->clip_length, 100u);
    EXPECT_U32(comp->volume, 0u);
    EXPECT_U32(comp->reason, AC_DONE_FADE_OUT);
    EXPECT_U32(comp->origin.statement_no, 30u);

    EXPECT_U32(ac_play(&consumer, 0u, 11u, 1u, 50u, false, 0u, &origin,
                       &gen),
               AC_OK);
    EXPECT_U32(gen, 2u);
    EXPECT_U32(ch->state, AC_STATE_PLAYING);
    EXPECT_U32(ac_finish_early(&consumer, 0u, 1u, 3u),
               AC_ERR_STALE_CALLBACK);
    EXPECT_U32(consumer.stats.stale_callback_errors, 1u);
    EXPECT_U32(ch->state, AC_STATE_PLAYING);
    EXPECT_U32(ch->cue_id, 11u);
    EXPECT_U32(ch->sample_cursor, 0u);
    EXPECT_U32(ac_completion_count(&consumer), 1u);
    EXPECT_U32(ac_advance(&consumer, 2u), AC_OK);
    EXPECT_U32(ch->sample_cursor, 2u);
    EXPECT_U32(ac_completion_count(&consumer), 1u);
    EXPECT_U32(ac_finish_early(&consumer, 0u, 2u, 2u), AC_OK);
    EXPECT_U32(consumer.stats.early_end_calls, 1u);
    EXPECT_U32(ch->state, AC_STATE_IDLE);
    EXPECT_U32(ac_completion_count(&consumer), 2u);
    comp = ac_completion_at(&consumer, 1u);
    EXPECT_TRUE(comp != 0);
    EXPECT_U32(comp->cue_id, 11u);
    EXPECT_U32(comp->generation, 2u);
    EXPECT_U32(comp->sample_cursor, 2u);
    EXPECT_U32(comp->volume, 50u);
    EXPECT_U32(comp->reason, AC_DONE_EARLY_END);
    EXPECT_U32(ac_finish_early(&consumer, 0u, 2u, 2u), AC_ERR_NOT_ACTIVE);

    EXPECT_U32(ac_play(&consumer, 1u, 12u, 2u, 100u, false, 2u, &origin,
                       &gen),
               AC_OK);
    EXPECT_U32(gen, 1u);
    ch = &consumer.channels[1];
    EXPECT_U32(ch->volume, 0u);
    EXPECT_U32(ch->fade_total, 2u);
    EXPECT_U32(ac_advance(&consumer, 1u), AC_OK);
    EXPECT_U32(ch->sample_cursor, 1u);
    EXPECT_U32(ch->volume, 50u);
    EXPECT_U32(consumer.stats.fade_frames, 5u);
    EXPECT_U32(ac_advance(&consumer, 1u), AC_OK);
    EXPECT_U32(ch->sample_cursor, 2u);
    EXPECT_U32(ch->volume, 100u);
    EXPECT_U32(ch->fade_total, 0u);
    EXPECT_U32(consumer.stats.fade_frames, 6u);
    EXPECT_U32(ac_advance(&consumer, 2u), AC_OK);
    EXPECT_U32(ac_completion_count(&consumer), 3u);
    comp = ac_completion_at(&consumer, 2u);
    EXPECT_TRUE(comp != 0);
    EXPECT_U32(comp->cue_id, 12u);
    EXPECT_U32(comp->channel, 1u);
    EXPECT_U32(comp->clip_id, 2u);
    EXPECT_U32(comp->sample_cursor, 4u);
    EXPECT_U32(comp->clip_length, 4u);
    EXPECT_U32(comp->volume, 100u);
    EXPECT_U32(comp->reason, AC_DONE_CLIP_END);
    EXPECT_U32(ch->state, AC_STATE_IDLE);
    EXPECT_U32(ch->sample_cursor, 4u);

    EXPECT_U32(ac_advance(&consumer, 3u), AC_OK);
    EXPECT_U32(ac_completion_count(&consumer), 3u);
    EXPECT_U32(consumer.stats.mixed_frames, 118u);
    EXPECT_U32(consumer.stats.active_mix_frames, 115u);
    EXPECT_U32(consumer.stats.underrun_frames, 3u);
    EXPECT_U32(consumer.stats.play_ok, 3u);
    EXPECT_U32(consumer.stats.completion_count, 3u);
    EXPECT_STR(ac_reason_name(AC_DONE_SKIPPED), "SKIPPED");
    EXPECT_STR(ac_state_name(AC_STATE_PAUSED), "PAUSED");
}

static void case_audio_missing_pause_skip_and_muted(void)
{
    AcConsumer consumer;
    AcConsumer muted;
    AcConsumer loud;
    AcOrigin origin = make_ac_origin(8u, 44u, 5u);
    AcOrigin bad_origin = make_ac_origin(8u, 44u, 0u);
    const AcCompletion *comp;
    const AcCompletion *mcomp;
    const AcCompletion *lcomp;
    uint32_t gen = 0u;
    uint32_t mg = 0u;
    uint32_t lg = 0u;

    g_case_name = "audio_missing_pause_skip_and_muted";
    g_case_checks = 0u;
    ac_init(&consumer, false);
    EXPECT_U32(ac_register_clip(&consumer, 1u, 100u), AC_OK);

    EXPECT_U32(ac_play(&consumer, AC_MAX_CHANNELS, 1u, 1u, 50u, false, 0u,
                       &origin, &gen),
               AC_ERR_INVALID);
    EXPECT_U32(ac_play(&consumer, 0u, 1u, 1u, 101u, false, 0u, &origin,
                       &gen),
               AC_ERR_INVALID);
    EXPECT_U32(ac_play(&consumer, 0u, 1u, 1u, 50u, false, 0u, &bad_origin,
                       &gen),
               AC_ERR_INVALID);
    EXPECT_U32(ac_play(&consumer, 0u, 1u, 7u, 50u, false, 0u, &origin,
                       &gen),
               AC_ERR_MISSING_CLIP);
    EXPECT_U32(consumer.stats.missing_clip_errors, 1u);
    EXPECT_U32(consumer.stats.play_ok, 0u);
    EXPECT_U32(ac_active_channels(&consumer), 0u);

    EXPECT_U32(ac_play(&consumer, 2u, 20u, 1u, 60u, false, 0u, &origin,
                       &gen),
               AC_OK);
    EXPECT_U32(gen, 1u);
    EXPECT_U32(ac_pause(&consumer, 2u), AC_OK);
    EXPECT_U32(consumer.channels[2].state, AC_STATE_PAUSED);
    EXPECT_U32(ac_pause(&consumer, 2u), AC_ERR_NOT_ACTIVE);
    EXPECT_U32(ac_advance(&consumer, 5u), AC_OK);
    EXPECT_U32(consumer.channels[2].sample_cursor, 0u);
    EXPECT_U32(consumer.channels[2].volume, 60u);
    EXPECT_U32(consumer.stats.paused_frames, 5u);
    EXPECT_U32(consumer.stats.underrun_frames, 5u);
    EXPECT_U32(ac_completion_count(&consumer), 0u);
    EXPECT_U32(ac_resume(&consumer, 2u), AC_OK);
    EXPECT_U32(consumer.channels[2].state, AC_STATE_PLAYING);
    EXPECT_U32(ac_advance(&consumer, 10u), AC_OK);
    EXPECT_U32(consumer.channels[2].sample_cursor, 10u);
    EXPECT_U32(consumer.channels[2].volume, 60u);
    EXPECT_U32(consumer.stats.active_mix_frames, 10u);
    EXPECT_U32(ac_skip(&consumer, 2u), AC_OK);
    EXPECT_U32(consumer.stats.skip_calls, 1u);
    EXPECT_U32(ac_completion_count(&consumer), 1u);
    comp = ac_completion_at(&consumer, 0u);
    EXPECT_TRUE(comp != 0);
    EXPECT_U32(comp->cue_id, 20u);
    EXPECT_U32(comp->channel, 2u);
    EXPECT_U32(comp->generation, 1u);
    EXPECT_U32(comp->clip_id, 1u);
    EXPECT_U32(comp->sample_cursor, 100u);
    EXPECT_U32(comp->clip_length, 100u);
    EXPECT_U32(comp->volume, 60u);
    EXPECT_U32(comp->reason, AC_DONE_SKIPPED);
    EXPECT_U32(comp->origin.statement_no, 44u);
    EXPECT_U32(consumer.channels[2].state, AC_STATE_IDLE);
    EXPECT_U32(ac_active_channels(&consumer), 0u);
    EXPECT_U32(ac_advance(&consumer, 5u), AC_OK);
    EXPECT_U32(consumer.stats.underrun_frames, 10u);
    EXPECT_U32(ac_completion_count(&consumer), 1u);

    EXPECT_U32(ac_play(&consumer, 2u, 21u, 1u, 40u, false, 0u, &origin,
                       &gen),
               AC_OK);
    EXPECT_U32(gen, 2u);
    EXPECT_U32(ac_finish_early(&consumer, 2u, 1u, 3u),
               AC_ERR_STALE_CALLBACK);
    EXPECT_U32(consumer.stats.stale_callback_errors, 1u);
    EXPECT_U32(consumer.channels[2].state, AC_STATE_PLAYING);
    EXPECT_U32(consumer.channels[2].cue_id, 21u);
    EXPECT_U32(ac_stop(&consumer, 2u, 0u), AC_OK);
    EXPECT_U32(consumer.stats.stop_calls, 1u);
    EXPECT_U32(ac_completion_count(&consumer), 2u);
    comp = ac_completion_at(&consumer, 1u);
    EXPECT_TRUE(comp != 0);
    EXPECT_U32(comp->cue_id, 21u);
    EXPECT_U32(comp->generation, 2u);
    EXPECT_U32(comp->sample_cursor, 0u);
    EXPECT_U32(comp->volume, 40u);
    EXPECT_U32(comp->reason, AC_DONE_STOPPED);
    EXPECT_U32(ac_stop(&consumer, 2u, 0u), AC_ERR_NOT_ACTIVE);
    EXPECT_U32(consumer.stats.stop_calls, 1u);
    EXPECT_U32(ac_skip(&consumer, 2u), AC_ERR_NOT_ACTIVE);

    EXPECT_U32(ac_play(&consumer, 3u, 22u, 1u, 50u, false, 0u, &origin,
                       &gen),
               AC_OK);
    EXPECT_U32(ac_stop(&consumer, 3u, 3u), AC_OK);
    EXPECT_U32(consumer.stats.stop_calls, 2u);
    EXPECT_U32(consumer.channels[3].state, AC_STATE_FADING_OUT);
    EXPECT_U32(ac_pause(&consumer, 3u), AC_ERR_INVALID);
    EXPECT_U32(ac_resume(&consumer, 3u), AC_ERR_NOT_ACTIVE);
    EXPECT_U32(ac_stop(&consumer, 3u, 0u), AC_OK);
    EXPECT_U32(consumer.stats.stop_calls, 3u);
    EXPECT_U32(ac_completion_count(&consumer), 3u);
    comp = ac_completion_at(&consumer, 2u);
    EXPECT_TRUE(comp != 0);
    EXPECT_U32(comp->cue_id, 22u);
    EXPECT_U32(comp->reason, AC_DONE_STOPPED);
    EXPECT_U32(consumer.channels[3].state, AC_STATE_IDLE);

    ac_init(&muted, true);
    ac_init(&loud, false);
    EXPECT_U32(ac_register_clip(&muted, 1u, 100u), AC_OK);
    EXPECT_U32(ac_register_clip(&loud, 1u, 100u), AC_OK);
    EXPECT_U32(ac_play(&muted, 0u, 30u, 1u, 70u, false, 0u, &origin, &mg),
               AC_OK);
    EXPECT_U32(ac_play(&loud, 0u, 30u, 1u, 70u, false, 0u, &origin, &lg),
               AC_OK);
    EXPECT_U32(mg, 1u);
    EXPECT_U32(lg, 1u);
    EXPECT_U32(ac_advance(&muted, 25u), AC_OK);
    EXPECT_U32(ac_advance(&loud, 25u), AC_OK);
    EXPECT_U32(muted.channels[0].sample_cursor, 25u);
    EXPECT_U32(loud.channels[0].sample_cursor, 25u);
    EXPECT_U32(muted.channels[0].volume, 70u);
    EXPECT_U32(loud.channels[0].volume, 70u);
    EXPECT_U32(ac_stop(&muted, 0u, 5u), AC_OK);
    EXPECT_U32(ac_stop(&loud, 0u, 5u), AC_OK);
    EXPECT_U32(ac_advance(&muted, 5u), AC_OK);
    EXPECT_U32(ac_advance(&loud, 5u), AC_OK);
    EXPECT_U32(muted.channels[0].state, AC_STATE_IDLE);
    EXPECT_U32(loud.channels[0].state, AC_STATE_IDLE);
    EXPECT_U32(muted.channels[0].sample_cursor, 30u);
    EXPECT_U32(loud.channels[0].sample_cursor, 30u);
    EXPECT_U32(muted.channels[0].volume, 0u);
    EXPECT_U32(loud.channels[0].volume, 0u);
    EXPECT_U32(ac_completion_count(&muted), 1u);
    EXPECT_U32(ac_completion_count(&loud), 1u);
    mcomp = ac_completion_at(&muted, 0u);
    lcomp = ac_completion_at(&loud, 0u);
    EXPECT_TRUE(mcomp != 0);
    EXPECT_TRUE(lcomp != 0);
    if (mcomp != 0 && lcomp != 0) {
        EXPECT_U32(mcomp->cue_id, lcomp->cue_id);
        EXPECT_U32(mcomp->channel, lcomp->channel);
        EXPECT_U32(mcomp->generation, lcomp->generation);
        EXPECT_U32(mcomp->clip_id, lcomp->clip_id);
        EXPECT_U32(mcomp->sample_cursor, lcomp->sample_cursor);
        EXPECT_U32(mcomp->clip_length, lcomp->clip_length);
        EXPECT_U32(mcomp->volume, lcomp->volume);
        EXPECT_U32(mcomp->reason, lcomp->reason);
        EXPECT_U32(mcomp->reason, AC_DONE_FADE_OUT);
        EXPECT_U32(mcomp->sample_cursor, 30u);
        EXPECT_U32(mcomp->origin.statement_no, 44u);
    }
    EXPECT_U32(muted.stats.silent_frames, 30u);
    EXPECT_U32(loud.stats.silent_frames, 0u);
    EXPECT_U32(muted.stats.active_mix_frames, 30u);
    EXPECT_U32(loud.stats.active_mix_frames, 30u);
    EXPECT_U32(muted.stats.underrun_frames, 0u);
    EXPECT_U32(loud.stats.underrun_frames, 0u);
    EXPECT_U32(muted.stats.mixed_frames, 30u);
    EXPECT_U32(loud.stats.mixed_frames, 30u);
    ac_set_muted(&muted, false);
    EXPECT_TRUE(!muted.muted);
}

static void case_layers_bind_crop_alpha_zorder(void)
{
    LcConsumer consumer;
    LcLayerSpec spec;
    LcDraw draws[LC_MAX_LAYERS];
    LcDraw small[3];
    uint32_t count = 0u;
    uint32_t expected;

    g_case_name = "layers_bind_crop_alpha_zorder";
    g_case_checks = 0u;
    lc_init(&consumer, 1u);

    g_canvas[0] = 0xDEADBEEFu;
    EXPECT_U32(lc_render(&consumer, g_canvas, 100u, 100u),
               LC_ERR_CANVAS);
    EXPECT_U32(g_canvas[0], 0xDEADBEEFu);
    EXPECT_U32(consumer.stats.render_calls, 0u);

    spec = make_layer(99u, LC_KIND_BG, 900u, 90u, 2u, 8u, 8u, 0u, 0u, 8u,
                      8u, 0, 0, 8u, 8u, 0u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_ERR_STALE);
    EXPECT_U32(consumer.stats.stale_generation_rejected, 1u);

    spec = make_layer(98u, LC_KIND_BG, 901u, 91u, 1u, 64u, 32u, 60u, 0u,
                      8u, 8u, 0, 0, 8u, 8u, 0u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_ERR_CROP);
    EXPECT_U32(consumer.stats.crop_rejected, 1u);

    spec = make_layer(97u, LC_KIND_BG, 902u, 92u, 1u, 8u, 8u, 0u, 0u, 8u,
                      8u, 0, 0, 8u, 8u, 0u, 255u, true);
    spec.origin.caller_thread = 0u;
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_ERR_INVALID);

    spec = make_layer(97u, LC_KIND_BG, 902u, 92u, 1u, 8u, 8u, 0u, 0u, 8u,
                      8u, 0, 0, 8u, 8u, 0u, 256u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_ERR_INVALID);

    spec = make_layer(97u, (LcKind)7, 902u, 92u, 1u, 8u, 8u, 0u, 0u, 8u,
                      8u, 0, 0, 8u, 8u, 0u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_ERR_INVALID);

    spec = make_layer(10u, LC_KIND_BG, 100u, 7u, 1u, 64u, 32u, 4u, 2u, 16u,
                      8u, -2, 3, 32u, 16u, 0u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_OK);
    spec = make_layer(11u, LC_KIND_CHAR, 101u, 8u, 1u, 16u, 16u, 0u, 0u,
                      16u, 16u, 0, 0, 16u, 16u, 1u, 128u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_OK);
    spec = make_layer(12u, LC_KIND_BG, 102u, 9u, 1u, 8u, 8u, 0u, 0u, 8u,
                      8u, 0, 0, 4u, 4u, 5u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_OK);
    spec = make_layer(13u, LC_KIND_CHAR, 103u, 10u, 1u, 16u, 16u, 0u, 0u,
                      16u, 16u, 900, 500, 8u, 8u, 2u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_OK);
    spec = make_layer(14u, LC_KIND_CHAR, 104u, 11u, 1u, 8u, 8u, 0u, 0u,
                      8u, 8u, 902, 502, 4u, 4u, 2u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_OK);
    spec = make_layer(15u, LC_KIND_BG, 105u, 12u, 1u, 16u, 16u, 0u, 0u,
                      16u, 16u, 1016, 568, 16u, 16u, 3u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_OK);

    count = 0u;
    EXPECT_U32(lc_build_display_list(&consumer, draws, LC_MAX_LAYERS,
                                     &count),
               LC_OK);
    EXPECT_U32(count, 6u);
    EXPECT_U32(consumer.stats.build_calls, 1u);
    EXPECT_U32(draws[0].layer_id, 10u);
    EXPECT_U32(draws[1].layer_id, 11u);
    EXPECT_U32(draws[2].layer_id, 13u);
    EXPECT_U32(draws[3].layer_id, 14u);
    EXPECT_U32(draws[4].layer_id, 15u);
    EXPECT_U32(draws[5].layer_id, 12u);
    EXPECT_U32(draws[0].z, 0u);
    EXPECT_U32(draws[4].z, 3u);
    EXPECT_U32(draws[5].z, 5u);
    EXPECT_I32(draws[0].dest_x, -2);
    EXPECT_U32(draws[0].dest_w, 32u);
    EXPECT_U32(draws[0].crop_x, 4u);
    EXPECT_U32(draws[0].crop_y, 2u);
    EXPECT_U32(draws[0].crop_w, 16u);
    EXPECT_U32(draws[0].crop_h, 8u);
    EXPECT_I32(draws[0].clip_x, 0);
    EXPECT_I32(draws[0].clip_y, 3);
    EXPECT_U32(draws[0].clip_w, 30u);
    EXPECT_U32(draws[0].clip_h, 16u);
    EXPECT_U32(draws[0].asset_id, 100u);
    EXPECT_U32(draws[0].content_id, 7u);
    EXPECT_U32(draws[0].alpha, 255u);
    EXPECT_U32(draws[0].origin.script_id, 3u);
    EXPECT_U32(draws[0].origin.statement_no, 40u);
    EXPECT_U32(draws[0].origin.caller_thread, 7u);
    EXPECT_I32(draws[4].clip_x, 1016);
    EXPECT_I32(draws[4].clip_y, 568);
    EXPECT_U32(draws[4].clip_w, 8u);
    EXPECT_U32(draws[4].clip_h, 8u);
    EXPECT_I32(draws[5].clip_x, 0);
    EXPECT_I32(draws[5].clip_y, 0);
    EXPECT_U32(draws[5].clip_w, 4u);
    EXPECT_U32(draws[5].clip_h, 4u);

    small[0].layer_id = 777u;
    count = 0u;
    EXPECT_U32(lc_build_display_list(&consumer, small, 3u, &count),
               LC_ERR_CAPACITY);
    EXPECT_U32(count, 6u);
    EXPECT_U32(small[0].layer_id, 777u);
    EXPECT_U32(consumer.stats.build_calls, 2u);

    EXPECT_U32(lc_render(&consumer, g_canvas, LC_CANVAS_WIDTH,
                         LC_CANVAS_HEIGHT),
               LC_OK);
    EXPECT_U32(consumer.stats.render_calls, 1u);
    EXPECT_U32(consumer.stats.last_draw_count, 6u);
    EXPECT_U32(consumer.stats.last_pixels_drawn, 896u);
    EXPECT_U32(consumer.stats.last_pixels_clipped, 224u);

    EXPECT_U32(canvas_at(20u, 10u), lc_source_pixel(7u, 15u, 5u));
    expected = test_blend(lc_source_pixel(7u, 5u, 5u),
                          lc_source_pixel(8u, 0u, 10u), 128u);
    EXPECT_U32(canvas_at(0u, 10u), expected);
    EXPECT_U32(canvas_at(0u, 0u), lc_source_pixel(9u, 0u, 0u));
    EXPECT_U32(canvas_at(2u, 2u), lc_source_pixel(9u, 4u, 4u));
    EXPECT_U32(canvas_at(30u, 3u), LC_CLEAR_BGRA);
    EXPECT_U32(canvas_at(0u, 19u), LC_CLEAR_BGRA);
    EXPECT_U32(canvas_at(900u, 500u), lc_source_pixel(10u, 0u, 0u));
    EXPECT_U32(canvas_at(902u, 502u), lc_source_pixel(11u, 0u, 0u));
    EXPECT_U32(canvas_at(907u, 507u), lc_source_pixel(10u, 14u, 14u));
    EXPECT_U32(canvas_at(1016u, 568u), lc_source_pixel(12u, 0u, 0u));
    EXPECT_U32(canvas_at(1023u, 575u), lc_source_pixel(12u, 7u, 7u));

    EXPECT_U32(lc_set_visible(&consumer, 12u, false), LC_OK);
    EXPECT_U32(consumer.stats.hide_calls, 1u);
    count = 0u;
    EXPECT_U32(lc_build_display_list(&consumer, draws, LC_MAX_LAYERS,
                                     &count),
               LC_OK);
    EXPECT_U32(count, 5u);
    EXPECT_U32(lc_render(&consumer, g_canvas, LC_CANVAS_WIDTH,
                         LC_CANVAS_HEIGHT),
               LC_OK);
    expected = test_blend(LC_CLEAR_BGRA, lc_source_pixel(8u, 0u, 0u),
                          128u);
    EXPECT_U32(canvas_at(0u, 0u), expected);
    EXPECT_TRUE(canvas_at(0u, 0u) != lc_source_pixel(9u, 0u, 0u));
    EXPECT_U32(lc_set_visible(&consumer, 12u, true), LC_OK);
    EXPECT_U32(consumer.stats.hide_calls, 1u);
    EXPECT_U32(lc_render(&consumer, g_canvas, LC_CANVAS_WIDTH,
                         LC_CANVAS_HEIGHT),
               LC_OK);
    EXPECT_U32(canvas_at(0u, 0u), lc_source_pixel(9u, 0u, 0u));

    EXPECT_U32(lc_remove_layer(&consumer, 14u), LC_OK);
    count = 0u;
    EXPECT_U32(lc_build_display_list(&consumer, draws, LC_MAX_LAYERS,
                                     &count),
               LC_OK);
    EXPECT_U32(count, 5u);
    EXPECT_U32(lc_render(&consumer, g_canvas, LC_CANVAS_WIDTH,
                         LC_CANVAS_HEIGHT),
               LC_OK);
    EXPECT_U32(canvas_at(902u, 502u), lc_source_pixel(10u, 4u, 4u));
    EXPECT_U32(lc_remove_layer(&consumer, 999u), LC_ERR_NOT_FOUND);
    EXPECT_U32(lc_set_visible(&consumer, 999u, false), LC_ERR_NOT_FOUND);
    EXPECT_U32(lc_set_visible(&consumer, 0u, false), LC_ERR_INVALID);
}

static void case_layers_generation_and_replacement(void)
{
    LcConsumer consumer;
    LcLayerSpec spec;
    LcDraw draws[4];
    uint32_t count = 0u;
    uint32_t old_pixel;

    g_case_name = "layers_generation_and_replacement";
    g_case_checks = 0u;
    lc_init(&consumer, 1u);

    spec = make_layer(20u, LC_KIND_BG, 200u, 30u, 1u, 32u, 32u, 0u, 0u,
                      32u, 32u, 100, 100, 16u, 16u, 0u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_OK);
    EXPECT_U32(lc_render(&consumer, g_canvas, LC_CANVAS_WIDTH,
                         LC_CANVAS_HEIGHT),
               LC_OK);
    old_pixel = lc_source_pixel(30u, 0u, 0u);
    EXPECT_U32(canvas_at(100u, 100u), old_pixel);
    EXPECT_U32(canvas_at(115u, 115u), lc_source_pixel(30u, 30u, 30u));
    EXPECT_U32(canvas_at(116u, 116u), LC_CLEAR_BGRA);

    spec = make_layer(20u, LC_KIND_BG, 200u, 31u, 1u, 32u, 32u, 0u, 0u,
                      32u, 32u, 100, 100, 16u, 16u, 0u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_OK);
    EXPECT_U32(consumer.stats.replaced_layers, 1u);
    count = 0u;
    EXPECT_U32(lc_build_display_list(&consumer, draws, 4u, &count), LC_OK);
    EXPECT_U32(count, 1u);
    EXPECT_U32(draws[0].content_id, 31u);
    EXPECT_U32(lc_render(&consumer, g_canvas, LC_CANVAS_WIDTH,
                         LC_CANVAS_HEIGHT),
               LC_OK);
    EXPECT_U32(canvas_at(100u, 100u), lc_source_pixel(31u, 0u, 0u));
    EXPECT_TRUE(canvas_at(100u, 100u) != old_pixel);
    EXPECT_U32(canvas_at(115u, 115u), lc_source_pixel(31u, 30u, 30u));

    EXPECT_U32(lc_begin_generation(&consumer, 2u), LC_OK);
    EXPECT_U32(consumer.stats.generation_advances, 1u);
    count = 0u;
    EXPECT_U32(lc_build_display_list(&consumer, draws, 4u, &count), LC_OK);
    EXPECT_U32(count, 0u);
    EXPECT_U32(lc_render(&consumer, g_canvas, LC_CANVAS_WIDTH,
                         LC_CANVAS_HEIGHT),
               LC_OK);
    EXPECT_U32(canvas_at(100u, 100u), LC_CLEAR_BGRA);
    EXPECT_U32(canvas_at(0u, 0u), LC_CLEAR_BGRA);
    spec = make_layer(20u, LC_KIND_BG, 200u, 31u, 1u, 32u, 32u, 0u, 0u,
                      32u, 32u, 100, 100, 16u, 16u, 0u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_ERR_STALE);
    EXPECT_U32(consumer.stats.stale_generation_rejected, 1u);
    count = 0u;
    EXPECT_U32(lc_build_display_list(&consumer, draws, 4u, &count), LC_OK);
    EXPECT_U32(count, 0u);
    EXPECT_U32(lc_begin_generation(&consumer, 2u), LC_ERR_INVALID);
    EXPECT_U32(lc_begin_generation(&consumer, 0u), LC_ERR_INVALID);
    EXPECT_U32(consumer.generation, 2u);

    spec = make_layer(20u, LC_KIND_BG, 200u, 32u, 2u, 32u, 32u, 0u, 0u,
                      32u, 32u, 100, 100, 16u, 16u, 0u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_OK);
    spec = make_layer(21u, LC_KIND_CHAR, 201u, 33u, 2u, 16u, 16u, 2u, 2u,
                      4u, 4u, 10, 10, 8u, 8u, 1u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_OK);
    spec = make_layer(22u, LC_KIND_CHAR, 202u, 34u, 2u, 8u, 8u, 0u, 0u,
                      8u, 8u, 1016, 568, 16u, 16u, 2u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_OK);
    spec = make_layer(23u, LC_KIND_BG, 203u, 35u, 2u, 8u, 8u, 0u, 0u, 8u,
                      8u, 2000, 2000, 8u, 8u, 3u, 255u, true);
    EXPECT_U32(lc_set_layer(&consumer, &spec), LC_OK);

    count = 0u;
    EXPECT_U32(lc_build_display_list(&consumer, draws, 4u, &count), LC_OK);
    EXPECT_U32(count, 4u);
    EXPECT_U32(draws[0].layer_id, 20u);
    EXPECT_U32(draws[1].layer_id, 21u);
    EXPECT_U32(draws[2].layer_id, 22u);
    EXPECT_U32(draws[3].layer_id, 23u);
    EXPECT_I32(draws[2].clip_x, 1016);
    EXPECT_I32(draws[2].clip_y, 568);
    EXPECT_U32(draws[2].clip_w, 8u);
    EXPECT_U32(draws[2].clip_h, 8u);
    EXPECT_U32(draws[3].clip_w, 0u);
    EXPECT_U32(draws[3].clip_h, 0u);
    EXPECT_U32(draws[3].origin.statement_no, 40u);

    EXPECT_U32(lc_render(&consumer, g_canvas, LC_CANVAS_WIDTH,
                         LC_CANVAS_HEIGHT),
               LC_OK);
    EXPECT_U32(consumer.stats.last_draw_count, 4u);
    EXPECT_U32(consumer.stats.last_pixels_drawn, 384u);
    EXPECT_U32(consumer.stats.last_pixels_clipped, 256u);

    EXPECT_U32(canvas_at(100u, 100u), lc_source_pixel(32u, 0u, 0u));
    EXPECT_TRUE(canvas_at(100u, 100u) != old_pixel);
    EXPECT_TRUE(canvas_at(100u, 100u) != lc_source_pixel(31u, 0u, 0u));
    EXPECT_U32(canvas_at(115u, 115u), lc_source_pixel(32u, 30u, 30u));
    EXPECT_U32(canvas_at(10u, 10u), lc_source_pixel(33u, 2u, 2u));
    EXPECT_U32(canvas_at(11u, 10u), lc_source_pixel(33u, 2u, 2u));
    EXPECT_U32(canvas_at(12u, 10u), lc_source_pixel(33u, 3u, 2u));
    EXPECT_U32(canvas_at(10u, 11u), lc_source_pixel(33u, 2u, 2u));
    EXPECT_U32(canvas_at(12u, 12u), lc_source_pixel(33u, 3u, 3u));
    EXPECT_U32(canvas_at(18u, 10u), LC_CLEAR_BGRA);
    EXPECT_U32(canvas_at(1016u, 568u), lc_source_pixel(34u, 0u, 0u));
    EXPECT_U32(canvas_at(1023u, 575u), lc_source_pixel(34u, 3u, 3u));
}

int main(void)
{
    case_resource_alias_missing_selection();
    case_resource_generation_and_late_results();
    case_audio_play_loop_fade_and_stale();
    case_audio_missing_pause_skip_and_muted();
    case_layers_bind_crop_alpha_zorder();
    case_layers_generation_and_replacement();

    if (g_failures == 0u) {
        printf("ENGINE_AV_FIXTURE PASS cases=6 assertions=%u\n",
               (unsigned)g_total_checks);
        return 0;
    }
    printf("ENGINE_AV_FIXTURE FAIL cases=6 assertions=%u failures=%u\n",
           (unsigned)g_total_checks, (unsigned)g_failures);
    return 1;
}
