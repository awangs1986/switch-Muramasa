#include "t18_display_adapter.h"

#include <string.h>

static BcrError reject_precommit(BcrEngineReply *reply, BcrError reason)
{
    reply->disposition = BCR_DISPOSE_REJECT_PRECOMMIT;
    reply->result_code = (int32_t)reason;
    reply->result_value = 0u;
    return BCR_OK;
}

static int find_instance_track(const T18DisplayAdapter *a,
                               uint64_t instance_id)
{
    uint32_t i;

    for (i = 0u; i < a->instance_count; ++i) {
        if (a->instances[i].instance_id == instance_id)
            return (int)i;
    }
    return -1;
}

static int seen_sequence_exists(const T18DisplayAdapter *a,
                                uint64_t instance_id, uint64_t generation,
                                uint64_t sequence)
{
    uint32_t i;

    for (i = 0u; i < a->seen_count; ++i) {
        if (a->seen[i].instance_id == instance_id &&
            a->seen[i].generation == generation &&
            a->seen[i].sequence == sequence)
            return 1;
    }
    return 0;
}

static void record_seen_sequence(T18DisplayAdapter *a, uint64_t instance_id,
                                 uint64_t generation, uint64_t sequence)
{
    T18DisplaySeenKey *key = &a->seen[a->seen_count];

    key->instance_id = instance_id;
    key->generation = generation;
    key->sequence = sequence;
    a->seen_count += 1u;
}

static int update_instance_generation(T18DisplayAdapter *a,
                                      uint64_t instance_id,
                                      uint64_t generation)
{
    int index = find_instance_track(a, instance_id);

    if (index >= 0) {
        T18DisplayInstanceTrack *track = &a->instances[(uint32_t)index];
        if (generation < track->generation)
            return 0;
        track->generation = generation;
        return 1;
    }
    if (a->instance_count >= T18_DISP_MAX_INSTANCES)
        return -1;
    a->instances[a->instance_count].instance_id = instance_id;
    a->instances[a->instance_count].generation = generation;
    a->instance_count += 1u;
    return 1;
}

static int command_shape_valid(const BcrCommand *cmd)
{
    const BcrShowTextArgs *args;

    if (cmd->instance_id == 0u || cmd->generation == 0u ||
        cmd->sequence == 0u)
        return 0;
    if (cmd->kind != BCR_KIND_SHOW_TEXT ||
        cmd->params.kind != BCR_PARAM_SHOW_TEXT)
        return 0;
    args = &cmd->params.value.show_text;
    if (args->text_id == 0u || args->box_w == 0u || args->box_h == 0u)
        return 0;
    if (args->text[0] == '\0')
        return 0;
    return 1;
}

/* Build desensitized style metadata from the Bcr show-text command.
 * BcrShowTextArgs carries style_id and box geometry, but no raw name or speed
 * field.  box_id maps to style_id, font_size maps to box height, and
 * style_flags packs the box geometry (width in high 16 bits, height in low
 * 16 bits).  No prose bytes are copied. */
static void build_style(const BcrShowTextArgs *args, T18DisplayStyle *style)
{
    memset(style, 0, sizeof(*style));
    style->box_id = args->style_id;
    style->font_size = args->box_h;
    style->text_speed_ms = 0u;
    style->name_box_present = 0u;
    style->name_hash64 = 0u;
    style->style_flags = ((args->box_w & 0xFFFFu) << 16u) |
                         (args->box_h & 0xFFFFu);
}

static int observation_call(T18DisplayAdapter *a, T18DisplayCommit *commit)
{
    uint32_t glyphs = 0u;
    uint32_t dbcs = 0u;
    uint32_t frame_seq = 0u;
    uint64_t glyph_h = 0u;
    int rc;

    if (a->ops.observe_glyphs == NULL)
        return 0;
    rc = a->ops.observe_glyphs(a->ops_ctx, &glyphs, &dbcs, &glyph_h,
                               &frame_seq);
    if (rc != 0)
        return 0;
    commit->glyph_count = glyphs;
    commit->dbcs_count = dbcs;
    commit->glyph_stream_hash64 = glyph_h;
    commit->frame_seq = frame_seq;
    return 1;
}

static void activate_commit(T18DisplayAdapter *a, uint32_t commit_index,
                            const T18DisplayCommit *commit)
{
    a->active = 1u;
    a->active_commit_index = commit_index;
    a->active_text_id = commit->text_id;
    a->active_sequence = commit->sequence;
    a->active_instance_id = commit->instance_id;
    a->active_generation = commit->generation;
}

void t18_disp_init(T18DisplayAdapter *a, T18DisplayMode mode,
                   uint64_t owner_thread, const T18EngineDisplayOps *ops,
                   void *ops_ctx)
{
    if (a == NULL)
        return;
    memset(a, 0, sizeof(*a));
    a->mode = mode;
    a->owner_thread = owner_thread;
    if (ops != NULL)
        a->ops = *ops;
    a->ops_ctx = ops_ctx;
    a->initialized = 1u;
    a->active_commit_index = 0u;
}

BcrError t18_disp_dispatch(T18DisplayAdapter *a, const BcrCommand *cmd,
                           BcrEngineReply *reply)
{
    const BcrShowTextArgs *args;
    T18DisplayStyle style;
    T18DisplayCommit commit;
    uint32_t commit_index;
    int track_index;
    int gen_update;

    if (reply == NULL)
        return BCR_ERR_NULL_ARGUMENT;
    memset(reply, 0, sizeof(*reply));
    if (a == NULL || cmd == NULL)
        return BCR_ERR_NULL_ARGUMENT;
    if (a->initialized == 0u) {
        a->invalid_rejects += 1u;
        return reject_precommit(reply, BCR_ERR_NOT_INITIALIZED);
    }

    /* Single-owner thread precheck runs before any state change or callback. */
    if (a->owner_thread == 0u || cmd->caller_thread == 0u ||
        cmd->caller_thread != a->owner_thread) {
        a->foreign_thread_rejects += 1u;
        return reject_precommit(reply, BCR_ERR_WRONG_THREAD);
    }

    if (a->mode == T18_DISP_OFF) {
        a->off_rejects += 1u;
        return reject_precommit(reply, BCR_ERR_UNSUPPORTED);
    }
    if (a->mode != T18_DISP_SHADOW && a->mode != T18_DISP_NATIVE) {
        a->invalid_rejects += 1u;
        return reject_precommit(reply, BCR_ERR_UNSUPPORTED);
    }
    if (!command_shape_valid(cmd)) {
        a->invalid_rejects += 1u;
        return reject_precommit(reply, BCR_ERR_BAD_PARAMS);
    }

    /* Stale generation is rejected before any callback or journal change. */
    track_index = find_instance_track(a, cmd->instance_id);
    if (track_index >= 0 &&
        cmd->generation < a->instances[(uint32_t)track_index].generation) {
        a->stale_generation_rejects += 1u;
        return reject_precommit(reply, BCR_ERR_STALE_GENERATION);
    }
    if (track_index < 0 &&
        a->instance_count >= T18_DISP_MAX_INSTANCES) {
        a->full_rejects += 1u;
        return reject_precommit(reply, BCR_ERR_FULL);
    }

    /* Anti-double-draw guard 1: exact instance+generation+sequence replay. */
    if (seen_sequence_exists(a, cmd->instance_id, cmd->generation,
                             cmd->sequence)) {
        a->double_draw_blocked += 1u;
        return reject_precommit(reply, BCR_ERR_DUPLICATE_SEQUENCE);
    }
    /* Anti-double-draw guard 2: active line not reset/advanced yet. */
    if (a->active != 0u) {
        a->double_draw_blocked += 1u;
        return reject_precommit(reply, BCR_ERR_DUPLICATE_SEQUENCE);
    }

    if (a->commit_count >= T18_DISP_MAX_COMMITS ||
        a->seen_count >= T18_DISP_MAX_SEEN) {
        a->full_rejects += 1u;
        return reject_precommit(reply, BCR_ERR_FULL);
    }
    if (a->mode == T18_DISP_NATIVE && a->ops.submit_text == NULL) {
        a->engine_rejects += 1u;
        return reject_precommit(reply, BCR_ERR_UNSUPPORTED);
    }

    args = &cmd->params.value.show_text;
    build_style(args, &style);
    memset(&commit, 0, sizeof(commit));
    commit.sequence = cmd->sequence;
    commit.instance_id = cmd->instance_id;
    commit.generation = cmd->generation;
    commit.owner_thread = cmd->caller_thread;
    commit.text_id = args->text_id;
    commit.box_id = style.box_id;
    commit.style = style;
    commit.committed_to_engine = 0u;

    /* Record the sequence and generation only after all prechecks pass. */
    gen_update = update_instance_generation(a, cmd->instance_id,
                                            cmd->generation);
    if (gen_update < 0) {
        a->full_rejects += 1u;
        return reject_precommit(reply, BCR_ERR_FULL);
    }
    record_seen_sequence(a, cmd->instance_id, cmd->generation,
                         cmd->sequence);

    commit_index = a->commit_count;
    if (a->mode == T18_DISP_NATIVE) {
        uint64_t engine_seq = 0u;
        int submit_rc;

        a->engine_submit_count += 1u;
        submit_rc = a->ops.submit_text(a->ops_ctx, args->text_id, &style,
                                       &engine_seq);
        if (submit_rc != 0) {
            a->engine_rejects += 1u;
            return reject_precommit(reply, BCR_ERR_ENGINE_REJECTED);
        }
        commit.committed_to_engine = 1u;
        commit.engine_seq = engine_seq;
        (void)observation_call(a, &commit);
        a->native_commits += 1u;
    } else {
        /* SHADOW: zero apply_var/submit_text calls, read-only observe only. */
        commit.committed_to_engine = 0u;
        commit.engine_seq = 0u;
        (void)observation_call(a, &commit);
        a->shadow_commits += 1u;
    }

    a->commits[commit_index] = commit;
    a->commit_count += 1u;
    a->dispatch_count += 1u;
    activate_commit(a, commit_index, &commit);

    reply->disposition = BCR_DISPOSE_IMMEDIATE;
    reply->result_code = 0;
    reply->result_value = commit.engine_seq;
    return BCR_OK;
}

int t18_disp_record_glyph_phase(T18DisplayAdapter *a, uint32_t text_id,
                                uint32_t glyphs, uint32_t dbcs,
                                uint64_t glyph_h, uint32_t frame_seq)
{
    T18DisplayCommit *commit;

    if (a == NULL || a->initialized == 0u)
        return 0;
    if (a->active == 0u ||
        a->active_commit_index >= a->commit_count) {
        a->glyph_phase_mismatches += 1u;
        return 0;
    }
    if (text_id == 0u || text_id != a->active_text_id) {
        a->glyph_phase_mismatches += 1u;
        return 0;
    }
    if (glyphs == 0u || dbcs > glyphs) {
        a->glyph_phase_mismatches += 1u;
        return 0;
    }

    commit = &a->commits[a->active_commit_index];
    commit->glyph_count = glyphs;
    commit->dbcs_count = dbcs;
    commit->glyph_stream_hash64 = glyph_h;
    commit->frame_seq = frame_seq;

    a->observed_text_id = text_id;
    a->observed_glyph_count = glyphs;
    a->observed_dbcs_count = dbcs;
    a->observed_glyph_stream_hash64 = glyph_h;
    a->observed_frame_seq = frame_seq;
    a->glyph_phase_records += 1u;
    return 1;
}

int t18_disp_verify_parity(const T18DisplayCommit *ref_c,
                           const T18DisplayCommit *nat_c,
                           uint32_t *out_mismatch_mask)
{
    uint32_t mask = T18_PARITY_MISMATCH_NONE;

    if (out_mismatch_mask != NULL)
        *out_mismatch_mask = T18_PARITY_MISMATCH_NONE;
    if (ref_c == NULL || nat_c == NULL)
        return T18_PARITY_INVALID;

    if (ref_c->text_id != nat_c->text_id)
        mask |= T18_PARITY_MISMATCH_TEXT_ID;
    if (ref_c->box_id != nat_c->box_id)
        mask |= T18_PARITY_MISMATCH_BOX_ID;
    if (ref_c->style.name_hash64 != nat_c->style.name_hash64)
        mask |= T18_PARITY_MISMATCH_NAME_HASH64;
    if (ref_c->glyph_count != nat_c->glyph_count)
        mask |= T18_PARITY_MISMATCH_GLYPH_COUNT;
    if (ref_c->dbcs_count != nat_c->dbcs_count)
        mask |= T18_PARITY_MISMATCH_DBCS_COUNT;
    if (ref_c->glyph_stream_hash64 != nat_c->glyph_stream_hash64)
        mask |= T18_PARITY_MISMATCH_GLYPH_STREAM_HASH64;
    if (ref_c->style.style_flags != nat_c->style.style_flags)
        mask |= T18_PARITY_MISMATCH_STYLE_FLAGS;

    if (out_mismatch_mask != NULL)
        *out_mismatch_mask = mask;
    return mask == T18_PARITY_MISMATCH_NONE ? T18_PARITY_OK
                                             : T18_PARITY_MISMATCH;
}

void t18_disp_reset_active_line(T18DisplayAdapter *a)
{
    if (a == NULL)
        return;
    a->active = 0u;
    a->active_commit_index = 0u;
    a->active_text_id = 0u;
    a->active_sequence = 0u;
    a->active_instance_id = 0u;
    a->active_generation = 0u;
    a->observed_text_id = 0u;
    a->observed_glyph_count = 0u;
    a->observed_dbcs_count = 0u;
    a->observed_glyph_stream_hash64 = 0u;
    a->observed_frame_seq = 0u;
    a->reset_count += 1u;
}
