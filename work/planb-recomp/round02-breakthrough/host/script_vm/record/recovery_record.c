#include "recovery_record.h"

#include <string.h>

static BcrError validate_spec_shape(const RcvCommandSpec *spec,
                                    uint64_t owner_thread)
{
    if (spec->instance_id == 0u)
        return BCR_ERR_BAD_INSTANCE;
    if (spec->generation == 0u)
        return BCR_ERR_BAD_GENERATION;
    if (spec->sequence == 0u)
        return BCR_ERR_BAD_SEQUENCE;
    if (spec->origin.script_id == 0u || spec->origin.script_version == 0u ||
        spec->origin.statement_no == 0u)
        return BCR_ERR_BAD_ORIGIN;
    if (spec->resume_statement_no == 0u)
        return BCR_ERR_BAD_PARAMS;
    if (spec->caller_thread == 0u || spec->caller_thread != owner_thread)
        return BCR_ERR_WRONG_THREAD;

    switch (spec->domain) {
    case RCV_DOMAIN_VOICE:
        if (spec->args.voice.voice_id == 0u ||
            spec->args.voice.track_id == 0u ||
            spec->args.voice.volume > 100u)
            return BCR_ERR_BAD_PARAMS;
        return BCR_OK;
    case RCV_DOMAIN_LAYER:
        if (spec->args.layer.surface_id == 0u ||
            spec->args.layer.layer >= 32u ||
            spec->args.layer.width == 0u ||
            spec->args.layer.height == 0u)
            return BCR_ERR_BAD_PARAMS;
        return BCR_OK;
    case RCV_DOMAIN_SAVE:
        if (spec->args.save.slot_id == 0u ||
            spec->args.save.reason_code == 0u)
            return BCR_ERR_BAD_PARAMS;
        return BCR_OK;
    case RCV_DOMAIN_FLAG:
        if (spec->args.flag.flag_id == 0u ||
            spec->args.flag.flag_id > BCR_MAX_FLAGS ||
            (spec->args.flag.value != 0 && spec->args.flag.value != 1))
            return BCR_ERR_BAD_PARAMS;
        return BCR_OK;
    case RCV_DOMAIN_INPUT:
        if (spec->args.input.input_mask == 0u)
            return BCR_ERR_BAD_PARAMS;
        return BCR_OK;
    default:
        return BCR_ERR_BAD_KIND;
    }
}

static RcvDomain domain_from_kind(BcrCommandKind kind)
{
    switch (kind) {
    case BCR_KIND_AUDIO_CUE: return RCV_DOMAIN_VOICE;
    case BCR_KIND_PRESENT_FRAME: return RCV_DOMAIN_LAYER;
    case BCR_KIND_SAVE_STATE: return RCV_DOMAIN_SAVE;
    case BCR_KIND_SET_FLAG: return RCV_DOMAIN_FLAG;
    case BCR_KIND_WAIT_INPUT: return RCV_DOMAIN_INPUT;
    default: return (RcvDomain)0;
    }
}

static RcvState map_record_state(const BcrRecord *record)
{
    switch (record->state) {
    case BCR_RECORD_PENDING: return RCV_STATE_PENDING;
    case BCR_RECORD_IMMEDIATE:
    case BCR_RECORD_COMPLETED: return RCV_STATE_COMMITTED;
    case BCR_RECORD_REJECTED: return RCV_STATE_REJECTED;
    case BCR_RECORD_UNKNOWN: return RCV_STATE_UNKNOWN;
    case BCR_RECORD_ABANDONED: return RCV_STATE_ABANDONED;
    case BCR_RECORD_FAILED:
        if (record->engine_code == (int32_t)RCV_CANCEL_RESULT_CODE)
            return RCV_STATE_CANCELLED;
        return RCV_STATE_FAILED;
    default: return RCV_STATE_PLANNED;
    }
}

static void sync_effects(RcvSession *session)
{
    const BcrStats *backend_stats = bcr_backend_stats(&session->backend);
    if (backend_stats == NULL)
        return;
    while (session->last_effect_count < backend_stats->effect_count) {
        const BcrEffect *effect =
            bcr_backend_effect_at(&session->backend,
                                  session->last_effect_count);
        if (effect == NULL)
            break;
        switch (effect->kind) {
        case BCR_KIND_AUDIO_CUE: session->counts.voice += 1u; break;
        case BCR_KIND_PRESENT_FRAME: session->counts.layer += 1u; break;
        case BCR_KIND_SAVE_STATE: session->counts.save += 1u; break;
        case BCR_KIND_SET_FLAG: session->counts.flag += 1u; break;
        case BCR_KIND_WAIT_INPUT: session->counts.input += 1u; break;
        default: break;
        }
        session->counts.total += 1u;
        session->last_effect_count += 1u;
    }
}

static void build_command(const RcvCommandSpec *spec, BcrCommand *command)
{
    memset(command, 0, sizeof(*command));
    command->instance_id = spec->instance_id;
    command->generation = spec->generation;
    command->sequence = spec->sequence;
    command->origin = spec->origin;
    command->caller_thread = spec->caller_thread;

    switch (spec->domain) {
    case RCV_DOMAIN_VOICE:
        command->kind = BCR_KIND_AUDIO_CUE;
        command->params.kind = BCR_PARAM_AUDIO_CUE;
        command->params.value.audio_cue.cue_id = spec->args.voice.voice_id;
        command->params.value.audio_cue.track_id = spec->args.voice.track_id;
        command->params.value.audio_cue.volume = spec->args.voice.volume;
        command->params.value.audio_cue.replay_tick =
            spec->args.voice.replay_tick;
        break;
    case RCV_DOMAIN_LAYER:
        command->kind = BCR_KIND_PRESENT_FRAME;
        command->params.kind = BCR_PARAM_PRESENT_FRAME;
        command->params.value.present_frame.surface_id =
            spec->args.layer.surface_id;
        command->params.value.present_frame.layer = spec->args.layer.layer;
        command->params.value.present_frame.width = spec->args.layer.width;
        command->params.value.present_frame.height = spec->args.layer.height;
        command->params.value.present_frame.content_tag =
            spec->args.layer.content_tag;
        break;
    case RCV_DOMAIN_SAVE:
        command->kind = BCR_KIND_SAVE_STATE;
        command->params.kind = BCR_PARAM_SAVE_STATE;
        command->params.value.save_state.slot_id = spec->args.save.slot_id;
        command->params.value.save_state.reason_code =
            spec->args.save.reason_code;
        command->params.value.save_state.save_token =
            spec->args.save.save_token;
        break;
    case RCV_DOMAIN_FLAG:
        command->kind = BCR_KIND_SET_FLAG;
        command->params.kind = BCR_PARAM_SET_FLAG;
        command->params.value.set_flag.flag_id = spec->args.flag.flag_id;
        command->params.value.set_flag.value = spec->args.flag.value;
        break;
    case RCV_DOMAIN_INPUT:
        command->kind = BCR_KIND_WAIT_INPUT;
        command->params.kind = BCR_PARAM_WAIT_INPUT;
        command->params.value.wait_input.input_mask =
            spec->args.input.input_mask;
        command->params.value.wait_input.replay_tick =
            spec->args.input.replay_tick;
        command->params.value.wait_input.resume_statement_no =
            spec->resume_statement_no;
        break;
    default:
        break;
    }
}

static void fill_result_point(RcvSession *session, RcvSegment *segment,
                              RcvRunResult *result)
{
    (void)session;
    rcv_recovery_point(segment, &result->recovery);
}

BcrError rcv_session_init(RcvSession *session, uint64_t owner_thread,
                          const BcrBackendOps *ops)
{
    BcrError error;
    if (session == NULL || ops == NULL)
        return BCR_ERR_NULL_ARGUMENT;
    memset(session, 0, sizeof(*session));
    error = bcr_backend_init(&session->backend, owner_thread, ops);
    if (error != BCR_OK)
        return error;
    session->owner_thread = owner_thread;
    session->initialized = 1u;
    return BCR_OK;
}

BcrError rcv_bind_instance(RcvSession *session, uint64_t instance_id,
                           uint64_t generation, uint64_t thread_id)
{
    if (session == NULL)
        return BCR_ERR_NULL_ARGUMENT;
    if (session->initialized == 0u)
        return BCR_ERR_NOT_INITIALIZED;
    return bcr_backend_bind_instance(&session->backend, instance_id,
                                     generation, thread_id);
}

BcrError rcv_replace_generation(RcvSession *session, uint64_t instance_id,
                                uint64_t expected_generation,
                                uint64_t new_generation, uint64_t thread_id)
{
    BcrError error;
    if (session == NULL)
        return BCR_ERR_NULL_ARGUMENT;
    if (session->initialized == 0u)
        return BCR_ERR_NOT_INITIALIZED;
    error = bcr_backend_replace_generation(&session->backend, instance_id,
                                           expected_generation,
                                           new_generation, thread_id);
    if (error == BCR_OK) {
        session->stats.generation_replacements += 1u;
        sync_effects(session);
    }
    return error;
}

BcrError rcv_segment_precheck(RcvSession *session, RcvSegment *segment,
                              uint64_t segment_id,
                              const RcvCommandSpec *specs, uint32_t count,
                              uint32_t *bad_index)
{
    uint32_t i;
    BcrError error = BCR_OK;
    uint32_t failed_at = RCV_NO_INDEX;

    if (bad_index != NULL)
        *bad_index = RCV_NO_INDEX;
    if (session == NULL || segment == NULL)
        return BCR_ERR_NULL_ARGUMENT;
    if (session->initialized == 0u)
        return BCR_ERR_NOT_INITIALIZED;
    memset(segment, 0, sizeof(*segment));
    if (segment_id == 0u || specs == NULL || count == 0u ||
        count > RCV_MAX_SEGMENT) {
        session->stats.precheck_rejects += 1u;
        return BCR_ERR_BAD_PARAMS;
    }
    if ((uint64_t)bcr_backend_record_count(&session->backend) +
            (uint64_t)count >
        (uint64_t)BCR_MAX_JOURNAL) {
        session->stats.precheck_rejects += 1u;
        return BCR_ERR_FULL;
    }

    segment->segment_id = segment_id;
    segment->count = count;
    segment->cursor = 0u;

    for (i = 0u; i < count; ++i) {
        const RcvCommandSpec *spec = &specs[i];
        const BcrInstanceState *instance;
        uint64_t previous_sequence;
        uint32_t j;
        int duplicate_backend = 0;
        int duplicate_planned = 0;
        const BcrRecord *existing = NULL;

        error = validate_spec_shape(spec, session->owner_thread);
        if (error != BCR_OK) {
            failed_at = i;
            break;
        }
        instance = bcr_backend_instance(&session->backend, spec->instance_id);
        if (instance == NULL) {
            error = BCR_ERR_UNKNOWN_INSTANCE;
            failed_at = i;
            break;
        }
        if (spec->generation < instance->generation) {
            error = BCR_ERR_STALE_GENERATION;
            failed_at = i;
            break;
        }
        if (spec->generation > instance->generation) {
            error = BCR_ERR_GENERATION_CONFLICT;
            failed_at = i;
            break;
        }
        previous_sequence = instance->last_sequence;
        for (j = 0u; j < i; ++j) {
            const RcvCommandSpec *prior = &segment->items[j].spec;
            if (prior->instance_id == spec->instance_id &&
                prior->generation == spec->generation &&
                prior->sequence > previous_sequence)
                previous_sequence = prior->sequence;
        }
        if (spec->sequence <= previous_sequence) {
            if (bcr_backend_query(&session->backend, spec->instance_id,
                                  spec->generation, spec->sequence,
                                  &existing) == BCR_QUERY_FOUND)
                duplicate_backend = 1;
            for (j = 0u; j < i; ++j) {
                const RcvCommandSpec *prior = &segment->items[j].spec;
                if (prior->instance_id == spec->instance_id &&
                    prior->generation == spec->generation &&
                    prior->sequence == spec->sequence)
                    duplicate_planned = 1;
            }
            if (duplicate_backend != 0) {
                session->stats.blind_replay_rejects += 1u;
                error = BCR_ERR_DUPLICATE_SEQUENCE;
            } else if (duplicate_planned != 0) {
                error = BCR_ERR_DUPLICATE_SEQUENCE;
            } else {
                error = BCR_ERR_NON_MONOTONIC_SEQUENCE;
            }
            failed_at = i;
            break;
        }
        segment->items[i].spec = *spec;
        segment->items[i].state = RCV_STATE_PLANNED;
        segment->items[i].submitted = 0u;
    }

    if (error != BCR_OK) {
        memset(segment, 0, sizeof(*segment));
        session->stats.precheck_rejects += 1u;
        if (bad_index != NULL)
            *bad_index = failed_at;
        return error;
    }

    segment->prepared = 1u;
    session->stats.segments_prechecked += 1u;
    return BCR_OK;
}

BcrError rcv_segment_refresh(RcvSession *session, RcvSegment *segment)
{
    uint32_t i;
    if (session == NULL || segment == NULL)
        return BCR_ERR_NULL_ARGUMENT;
    if (session->initialized == 0u)
        return BCR_ERR_NOT_INITIALIZED;
    if (segment->prepared == 0u)
        return BCR_ERR_BAD_PARAMS;
    sync_effects(session);
    for (i = 0u; i < segment->count; ++i) {
        RcvSegmentItem *item = &segment->items[i];
        const BcrRecord *record = NULL;
        BcrQueryStatus query;
        if (item->submitted == 0u)
            continue;
        query = bcr_backend_query(&session->backend,
                                  item->spec.instance_id,
                                  item->spec.generation,
                                  item->spec.sequence, &record);
        if (query == BCR_QUERY_FOUND && record != NULL)
            item->state = map_record_state(record);
    }
    return BCR_OK;
}

void rcv_recovery_point(const RcvSegment *segment, RcvRecoveryPoint *out)
{
    uint32_t i;
    uint32_t blocked = RCV_NO_INDEX;

    if (out == NULL)
        return;
    memset(out, 0, sizeof(*out));
    out->blocked_index = RCV_NO_INDEX;
    if (segment == NULL)
        return;
    out->segment_id = segment->segment_id;
    out->next_index = segment->cursor;

    for (i = 0u; i < segment->count; ++i) {
        const RcvSegmentItem *item = &segment->items[i];
        if (item->submitted == 0u)
            continue;
        if (item->state == RCV_STATE_PENDING ||
            item->state == RCV_STATE_UNKNOWN ||
            item->state == RCV_STATE_FAILED ||
            item->state == RCV_STATE_CANCELLED ||
            item->state == RCV_STATE_REJECTED ||
            item->state == RCV_STATE_ABANDONED) {
            blocked = i;
            break;
        }
    }

    if (blocked != RCV_NO_INDEX) {
        const RcvSegmentItem *item = &segment->items[blocked];
        out->complete = 0u;
        out->blocked_index = blocked;
        out->blocked_state = item->state;
        out->instance_id = item->spec.instance_id;
        out->generation = item->spec.generation;
        out->sequence = item->spec.sequence;
        out->blocked_origin = item->spec.origin;
        out->blocked_resume_statement_no = item->spec.resume_statement_no;
    } else {
        out->complete =
            (segment->prepared != 0u && segment->cursor >= segment->count)
                ? 1u
                : 0u;
        out->blocked_state = RCV_STATE_PLANNED;
    }
    if (segment->cursor < segment->count) {
        out->next_index = segment->cursor;
        out->next_resume_statement_no =
            segment->items[segment->cursor].spec.resume_statement_no;
    } else {
        out->next_index = segment->count;
        out->next_resume_statement_no = 0u;
    }
}

RcvRunStatus rcv_segment_run(RcvSession *session, RcvSegment *segment,
                             RcvRunResult *result)
{
    uint32_t i;
    BcrError error;

    if (result == NULL)
        return RCV_RUN_ERROR;
    memset(result, 0, sizeof(*result));
    result->error = BCR_OK;
    result->recovery.blocked_index = RCV_NO_INDEX;
    if (session == NULL || segment == NULL) {
        result->status = RCV_RUN_ERROR;
        result->error = BCR_ERR_NULL_ARGUMENT;
        return result->status;
    }
    if (session->initialized == 0u) {
        result->status = RCV_RUN_ERROR;
        result->error = BCR_ERR_NOT_INITIALIZED;
        return result->status;
    }
    if (segment->prepared == 0u) {
        result->status = RCV_RUN_NOT_PREPARED;
        rcv_recovery_point(segment, &result->recovery);
        return result->status;
    }

    error = rcv_segment_refresh(session, segment);
    if (error != BCR_OK) {
        result->status = RCV_RUN_ERROR;
        result->error = error;
        fill_result_point(session, segment, result);
        return result->status;
    }

    for (i = 0u; i < segment->count; ++i) {
        const RcvSegmentItem *item = &segment->items[i];
        if (item->submitted == 0u)
            continue;
        switch (item->state) {
        case RCV_STATE_PENDING:
        case RCV_STATE_UNKNOWN:
            session->stats.blocked_resumes += 1u;
            result->status = RCV_RUN_BLOCKED_UNRESOLVED;
            fill_result_point(session, segment, result);
            return result->status;
        case RCV_STATE_FAILED:
            result->status = RCV_RUN_STOPPED_FAILED;
            fill_result_point(session, segment, result);
            return result->status;
        case RCV_STATE_REJECTED:
            result->status = RCV_RUN_STOPPED_REJECTED;
            fill_result_point(session, segment, result);
            return result->status;
        case RCV_STATE_CANCELLED:
            result->status = RCV_RUN_STOPPED_CANCELLED;
            fill_result_point(session, segment, result);
            return result->status;
        case RCV_STATE_ABANDONED:
            result->status = RCV_RUN_STOPPED_ABANDONED;
            fill_result_point(session, segment, result);
            return result->status;
        default:
            break;
        }
    }

    while (segment->cursor < segment->count) {
        uint32_t index = segment->cursor;
        RcvSegmentItem *item = &segment->items[index];
        BcrCommand command;
        BcrSubmitResult submit;
        BcrSubmitStatus status;

        build_command(&item->spec, &command);
        status = bcr_backend_submit(&session->backend, &command, &submit);
        item->submitted = 1u;
        result->submitted_now += 1u;

        if (status == BCR_SUBMIT_IMMEDIATE) {
            if (submit.engine_code == 0) {
                item->state = RCV_STATE_COMMITTED;
                segment->cursor += 1u;
                sync_effects(session);
                continue;
            }
            item->state = RCV_STATE_FAILED;
            segment->cursor += 1u;
            sync_effects(session);
            result->status = RCV_RUN_STOPPED_FAILED;
            fill_result_point(session, segment, result);
            return result->status;
        }
        if (status == BCR_SUBMIT_PENDING) {
            item->state = RCV_STATE_PENDING;
            segment->cursor += 1u;
            sync_effects(session);
            result->status = RCV_RUN_STOPPED_PENDING;
            fill_result_point(session, segment, result);
            return result->status;
        }
        if (status == BCR_SUBMIT_UNKNOWN) {
            item->state = RCV_STATE_UNKNOWN;
            segment->cursor += 1u;
            result->status = RCV_RUN_STOPPED_UNKNOWN;
            fill_result_point(session, segment, result);
            return result->status;
        }
        if (status == BCR_SUBMIT_REJECTED) {
            item->state = RCV_STATE_REJECTED;
            result->error = submit.error;
            if (submit.error == BCR_ERR_ENGINE_REJECTED)
                segment->cursor += 1u;
            fill_result_point(session, segment, result);
            result->status = RCV_RUN_STOPPED_REJECTED;
            return result->status;
        }
        item->state = RCV_STATE_UNKNOWN;
        result->error = BCR_ERR_BAD_DISPATCH_REPLY;
        fill_result_point(session, segment, result);
        result->status = RCV_RUN_ERROR;
        return result->status;
    }

    sync_effects(session);
    result->status = RCV_RUN_COMPLETED;
    fill_result_point(session, segment, result);
    return result->status;
}

BcrAckStatus rcv_ack(RcvSession *session, const BcrCompletion *completion)
{
    BcrAckStatus status;
    int was_unknown = 0;
    const BcrRecord *record = NULL;

    if (session == NULL || completion == NULL || session->initialized == 0u)
        return BCR_ACK_INVALID_ARGUMENT;
    session->stats.notifications += 1u;
    if (bcr_backend_query(&session->backend, completion->instance_id,
                          completion->generation, completion->sequence,
                          &record) == BCR_QUERY_FOUND &&
        record != NULL && record->state == BCR_RECORD_UNKNOWN)
        was_unknown = 1;

    status = bcr_backend_ack(&session->backend, completion);
    switch (status) {
    case BCR_ACK_COMMITTED:
    case BCR_ACK_FAILED:
        if (was_unknown != 0)
            session->stats.late_notifications += 1u;
        break;
    case BCR_ACK_DUPLICATE:
        session->stats.duplicate_notifications += 1u;
        break;
    case BCR_ACK_WRONG_THREAD:
        session->stats.wrong_thread_notifications += 1u;
        break;
    case BCR_ACK_STALE_GENERATION:
        session->stats.stale_generation_notifications += 1u;
        break;
    case BCR_ACK_NOT_ACCEPTED:
        session->stats.rejected_notifications += 1u;
        break;
    default:
        break;
    }
    sync_effects(session);
    return status;
}

RcvCancelStatus rcv_cancel(RcvSession *session, uint64_t instance_id,
                           uint64_t generation, uint64_t sequence,
                           uint64_t thread_id, uint32_t reason_code)
{
    const BcrInstanceState *instance;
    const BcrRecord *record = NULL;
    RcvState state;
    BcrCompletion completion;
    BcrAckStatus ack_status;

    if (session == NULL || session->initialized == 0u)
        return RCV_CANCEL_INVALID_ARGUMENT;
    if (instance_id == 0u || generation == 0u || sequence == 0u ||
        reason_code == 0u)
        return RCV_CANCEL_INVALID_ARGUMENT;
    if (thread_id == 0u || thread_id != session->owner_thread)
        return RCV_CANCEL_WRONG_THREAD;
    instance = bcr_backend_instance(&session->backend, instance_id);
    if (instance == NULL)
        return RCV_CANCEL_NOT_FOUND;
    if (generation < instance->generation)
        return RCV_CANCEL_STALE_GENERATION;
    if (generation > instance->generation)
        return RCV_CANCEL_NOT_FOUND;
    if (bcr_backend_query(&session->backend, instance_id, generation,
                          sequence, &record) != BCR_QUERY_FOUND ||
        record == NULL) {
        session->stats.cancel_misses += 1u;
        return RCV_CANCEL_NOT_FOUND;
    }
    state = map_record_state(record);
    if (state != RCV_STATE_PENDING && state != RCV_STATE_UNKNOWN) {
        session->stats.cancel_misses += 1u;
        return RCV_CANCEL_ALREADY_SETTLED;
    }

    memset(&completion, 0, sizeof(completion));
    completion.instance_id = instance_id;
    completion.generation = generation;
    completion.sequence = sequence;
    completion.thread_id = session->owner_thread;
    completion.result_code = (int32_t)RCV_CANCEL_RESULT_CODE;
    completion.result_value = (uint64_t)reason_code;
    ack_status = bcr_backend_ack(&session->backend, &completion);
    if (ack_status != BCR_ACK_FAILED) {
        session->stats.cancel_misses += 1u;
        return RCV_CANCEL_BACKEND_ERROR;
    }
    session->stats.cancel_applied += 1u;
    sync_effects(session);
    return RCV_CANCEL_APPLIED;
}

BcrQueryStatus rcv_query(RcvSession *session, uint64_t instance_id,
                         uint64_t generation, uint64_t sequence,
                         RcvQueryResult *out)
{
    const BcrRecord *record = NULL;
    BcrQueryStatus status;

    if (out != NULL)
        memset(out, 0, sizeof(*out));
    if (session == NULL || out == NULL || session->initialized == 0u)
        return BCR_QUERY_INVALID_ARGUMENT;
    session->stats.queries += 1u;
    status = bcr_backend_query(&session->backend, instance_id, generation,
                               sequence, &record);
    if (status != BCR_QUERY_FOUND || record == NULL)
        return status;
    out->state = map_record_state(record);
    out->domain = domain_from_kind(record->command.kind);
    out->origin = record->command.origin;
    out->instance_id = record->command.instance_id;
    out->generation = record->command.generation;
    out->sequence = record->command.sequence;
    out->caller_thread = record->command.caller_thread;
    out->engine_code = record->engine_code;
    out->engine_value = record->engine_value;
    out->commit_order = record->commit_order;
    out->completion_receipts = record->completion_receipts;
    out->error = record->error;
    return BCR_QUERY_FOUND;
}

const RcvCounts *rcv_counts(const RcvSession *session)
{
    return session != NULL ? &session->counts : NULL;
}

const RcvStats *rcv_stats(const RcvSession *session)
{
    return session != NULL ? &session->stats : NULL;
}

const BcrStats *rcv_backend_stats(const RcvSession *session)
{
    if (session == NULL)
        return NULL;
    return bcr_backend_stats(&session->backend);
}

uint32_t rcv_effect_count(const RcvSession *session)
{
    if (session == NULL)
        return 0u;
    return bcr_backend_effect_count(&session->backend);
}

const BcrEffect *rcv_effect_at(const RcvSession *session, uint32_t index)
{
    if (session == NULL)
        return NULL;
    return bcr_backend_effect_at(&session->backend, index);
}

const char *rcv_state_name(RcvState state)
{
    switch (state) {
    case RCV_STATE_PLANNED: return "PLANNED";
    case RCV_STATE_PENDING: return "PENDING";
    case RCV_STATE_COMMITTED: return "COMMITTED";
    case RCV_STATE_FAILED: return "FAILED";
    case RCV_STATE_UNKNOWN: return "UNKNOWN";
    case RCV_STATE_CANCELLED: return "CANCELLED";
    case RCV_STATE_REJECTED: return "REJECTED";
    case RCV_STATE_ABANDONED: return "ABANDONED";
    default: return "<invalid>";
    }
}

const char *rcv_domain_name(RcvDomain domain)
{
    switch (domain) {
    case RCV_DOMAIN_VOICE: return "VOICE";
    case RCV_DOMAIN_LAYER: return "LAYER";
    case RCV_DOMAIN_SAVE: return "SAVE";
    case RCV_DOMAIN_FLAG: return "FLAG";
    case RCV_DOMAIN_INPUT: return "INPUT";
    default: return "<invalid>";
    }
}

const char *rcv_run_status_name(RcvRunStatus status)
{
    switch (status) {
    case RCV_RUN_COMPLETED: return "COMPLETED";
    case RCV_RUN_STOPPED_PENDING: return "STOPPED_PENDING";
    case RCV_RUN_STOPPED_UNKNOWN: return "STOPPED_UNKNOWN";
    case RCV_RUN_STOPPED_FAILED: return "STOPPED_FAILED";
    case RCV_RUN_STOPPED_REJECTED: return "STOPPED_REJECTED";
    case RCV_RUN_STOPPED_CANCELLED: return "STOPPED_CANCELLED";
    case RCV_RUN_STOPPED_ABANDONED: return "STOPPED_ABANDONED";
    case RCV_RUN_BLOCKED_UNRESOLVED: return "BLOCKED_UNRESOLVED";
    case RCV_RUN_NOT_PREPARED: return "NOT_PREPARED";
    case RCV_RUN_ERROR: return "ERROR";
    default: return "<invalid>";
    }
}
