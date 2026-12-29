#include "command_record.h"

#include <assert.h>
#include <string.h>

static BcrInstanceState *find_instance_mut(BcrBackend *backend,
                                            uint64_t instance_id)
{
    uint32_t i;
    for (i = 0u; i < backend->instance_count; ++i) {
        if (backend->instances[i].bound != 0u &&
            backend->instances[i].instance_id == instance_id)
            return &backend->instances[i];
    }
    return NULL;
}

static const BcrInstanceState *find_instance_const(const BcrBackend *backend,
                                                    uint64_t instance_id)
{
    uint32_t i;
    for (i = 0u; i < backend->instance_count; ++i) {
        if (backend->instances[i].bound != 0u &&
            backend->instances[i].instance_id == instance_id)
            return &backend->instances[i];
    }
    return NULL;
}

static BcrRecord *find_record_mut(BcrBackend *backend, uint64_t instance_id,
                                  uint64_t generation, uint64_t sequence)
{
    uint32_t i;
    for (i = 0u; i < backend->record_count; ++i) {
        const BcrCommand *cmd = &backend->records[i].command;
        if (cmd->instance_id == instance_id &&
            cmd->generation == generation &&
            cmd->sequence == sequence)
            return &backend->records[i];
    }
    return NULL;
}

static const BcrRecord *find_record_const(const BcrBackend *backend,
                                          uint64_t instance_id,
                                          uint64_t generation,
                                          uint64_t sequence)
{
    uint32_t i;
    for (i = 0u; i < backend->record_count; ++i) {
        const BcrCommand *cmd = &backend->records[i].command;
        if (cmd->instance_id == instance_id &&
            cmd->generation == generation &&
            cmd->sequence == sequence)
            return &backend->records[i];
    }
    return NULL;
}

static int text_is_valid(const char *text)
{
    const char *nul = (const char *)memchr(text, '\0', (size_t)BCR_TEXT_CAP);
    return nul != NULL && nul != text;
}

static void text_copy(char destination[BCR_TEXT_CAP], const char *source)
{
    size_t i = 0u;
    while (i + 1u < (size_t)BCR_TEXT_CAP && source[i] != '\0') {
        destination[i] = source[i];
        ++i;
    }
    destination[i] = '\0';
}

static BcrError validate_command_shape(const BcrCommand *command)
{
    if (command->instance_id == 0u)
        return BCR_ERR_BAD_INSTANCE;
    if (command->generation == 0u)
        return BCR_ERR_BAD_GENERATION;
    if (command->sequence == 0u)
        return BCR_ERR_BAD_SEQUENCE;
    if (command->origin.script_id == 0u ||
        command->origin.script_version == 0u ||
        command->origin.statement_no == 0u)
        return BCR_ERR_BAD_ORIGIN;

    switch (command->kind) {
    case BCR_KIND_SHOW_TEXT: {
        const BcrShowTextArgs *args;
        if (command->params.kind != BCR_PARAM_SHOW_TEXT)
            return BCR_ERR_PARAM_TAG_MISMATCH;
        args = &command->params.value.show_text;
        if (args->text_id == 0u || args->box_w == 0u || args->box_h == 0u ||
            !text_is_valid(args->text))
            return BCR_ERR_BAD_PARAMS;
        return BCR_OK;
    }
    case BCR_KIND_WAIT_INPUT: {
        const BcrWaitInputArgs *args;
        if (command->params.kind != BCR_PARAM_WAIT_INPUT)
            return BCR_ERR_PARAM_TAG_MISMATCH;
        args = &command->params.value.wait_input;
        if (args->input_mask == 0u || args->resume_statement_no == 0u)
            return BCR_ERR_BAD_PARAMS;
        return BCR_OK;
    }
    case BCR_KIND_SET_FLAG: {
        const BcrSetFlagArgs *args;
        if (command->params.kind != BCR_PARAM_SET_FLAG)
            return BCR_ERR_PARAM_TAG_MISMATCH;
        args = &command->params.value.set_flag;
        if (args->flag_id == 0u || args->flag_id > BCR_MAX_FLAGS ||
            (args->value != 0 && args->value != 1))
            return BCR_ERR_BAD_PARAMS;
        return BCR_OK;
    }
    case BCR_KIND_AUDIO_CUE: {
        const BcrAudioCueArgs *args;
        if (command->params.kind != BCR_PARAM_AUDIO_CUE)
            return BCR_ERR_PARAM_TAG_MISMATCH;
        args = &command->params.value.audio_cue;
        if (args->cue_id == 0u || args->track_id == 0u ||
            args->volume > 100u)
            return BCR_ERR_BAD_PARAMS;
        return BCR_OK;
    }
    case BCR_KIND_PRESENT_FRAME: {
        const BcrPresentFrameArgs *args;
        if (command->params.kind != BCR_PARAM_PRESENT_FRAME)
            return BCR_ERR_PARAM_TAG_MISMATCH;
        args = &command->params.value.present_frame;
        if (args->surface_id == 0u || args->layer >= 32u ||
            args->width == 0u || args->height == 0u)
            return BCR_ERR_BAD_PARAMS;
        return BCR_OK;
    }
    case BCR_KIND_SAVE_STATE: {
        const BcrSaveStateArgs *args;
        if (command->params.kind != BCR_PARAM_SAVE_STATE)
            return BCR_ERR_PARAM_TAG_MISMATCH;
        args = &command->params.value.save_state;
        if (args->slot_id == 0u || args->reason_code == 0u)
            return BCR_ERR_BAD_PARAMS;
        return BCR_OK;
    }
    default:
        return BCR_ERR_BAD_KIND;
    }
}

static void reset_generation_state(BcrInstanceState *instance)
{
    memset(instance->flags, 0, sizeof(instance->flags));
    instance->last_sequence = 0u;
    instance->wait_mask = 0u;
    instance->last_text_id = 0u;
    instance->last_audio_track = 0u;
    instance->last_surface_id = 0u;
    instance->last_save_slot = 0u;
}

static void commit_effect(BcrBackend *backend, BcrRecord *record,
                          BcrInstanceState *instance)
{
    const BcrCommand *command = &record->command;
    uint32_t effect_index = backend->stats.effect_count;
    BcrEffect *effect;

    assert(effect_index < BCR_MAX_JOURNAL);
    effect = &backend->effects[effect_index];
    memset(effect, 0, sizeof(*effect));
    effect->commit_order = backend->next_commit_order;
    backend->next_commit_order += 1u;
    effect->instance_id = command->instance_id;
    effect->generation = command->generation;
    effect->sequence = command->sequence;
    effect->thread_id = command->caller_thread;
    effect->origin = command->origin;
    effect->kind = command->kind;
    effect->engine_value = record->engine_value;

    switch (command->kind) {
    case BCR_KIND_SHOW_TEXT: {
        const BcrShowTextArgs *args = &command->params.value.show_text;
        effect->state_before = (uint64_t)instance->last_text_id;
        effect->state_after = (uint64_t)args->text_id;
        instance->last_text_id = args->text_id;
        text_copy(effect->visible_text, args->text);
        break;
    }
    case BCR_KIND_WAIT_INPUT: {
        const BcrWaitInputArgs *args = &command->params.value.wait_input;
        effect->state_before = instance->wait_mask;
        effect->state_after = args->input_mask;
        instance->wait_mask = args->input_mask;
        break;
    }
    case BCR_KIND_SET_FLAG: {
        const BcrSetFlagArgs *args = &command->params.value.set_flag;
        uint32_t index = args->flag_id - 1u;
        effect->state_before = (uint64_t)(uint32_t)instance->flags[index];
        effect->state_after = (uint64_t)(uint32_t)args->value;
        instance->flags[index] = args->value;
        break;
    }
    case BCR_KIND_AUDIO_CUE: {
        const BcrAudioCueArgs *args = &command->params.value.audio_cue;
        effect->state_before = (uint64_t)instance->last_audio_track;
        effect->state_after = (uint64_t)args->track_id;
        instance->last_audio_track = args->track_id;
        break;
    }
    case BCR_KIND_PRESENT_FRAME: {
        const BcrPresentFrameArgs *args = &command->params.value.present_frame;
        effect->state_before = (uint64_t)instance->last_surface_id;
        effect->state_after = (uint64_t)args->surface_id;
        instance->last_surface_id = args->surface_id;
        break;
    }
    case BCR_KIND_SAVE_STATE: {
        const BcrSaveStateArgs *args = &command->params.value.save_state;
        effect->state_before = (uint64_t)instance->last_save_slot;
        effect->state_after = (uint64_t)args->slot_id;
        instance->last_save_slot = args->slot_id;
        break;
    }
    default:
        break;
    }

    record->commit_order = effect->commit_order;
    backend->stats.effect_count += 1u;
    backend->stats.completed_total += 1u;
}

static BcrSubmitStatus reject_submit(BcrSubmitResult *result, BcrError error)
{
    result->status = BCR_SUBMIT_REJECTED;
    result->error = error;
    return result->status;
}

BcrError bcr_backend_init(BcrBackend *backend, uint64_t owner_thread,
                          const BcrBackendOps *ops)
{
    if (backend == NULL || ops == NULL || ops->dispatch == NULL)
        return BCR_ERR_NULL_ARGUMENT;
    if (owner_thread == 0u)
        return BCR_ERR_WRONG_THREAD;

    memset(backend, 0, sizeof(*backend));
    backend->owner_thread = owner_thread;
    backend->ops = *ops;
    backend->initialized = 1u;
    backend->next_commit_order = 1u;
    return BCR_OK;
}

BcrError bcr_backend_bind_instance(BcrBackend *backend, uint64_t instance_id,
                                   uint64_t generation, uint64_t thread_id)
{
    BcrInstanceState *instance;

    if (backend == NULL)
        return BCR_ERR_NULL_ARGUMENT;
    if (backend->initialized == 0u)
        return BCR_ERR_NOT_INITIALIZED;
    if (backend->dispatch_active != 0u) {
        backend->stats.reentrant_rejects += 1u;
        return BCR_ERR_REENTRANT;
    }
    if (instance_id == 0u)
        return BCR_ERR_BAD_INSTANCE;
    if (generation == 0u)
        return BCR_ERR_BAD_GENERATION;
    if (thread_id == 0u || thread_id != backend->owner_thread)
        return BCR_ERR_WRONG_THREAD;
    if (find_instance_const(backend, instance_id) != NULL)
        return BCR_ERR_INSTANCE_EXISTS;
    if (backend->instance_count >= BCR_MAX_INSTANCES)
        return BCR_ERR_FULL;

    instance = &backend->instances[backend->instance_count];
    backend->instance_count += 1u;
    memset(instance, 0, sizeof(*instance));
    instance->instance_id = instance_id;
    instance->generation = generation;
    instance->bound = 1u;
    return BCR_OK;
}

BcrError bcr_backend_replace_generation(BcrBackend *backend,
                                        uint64_t instance_id,
                                        uint64_t expected_generation,
                                        uint64_t new_generation,
                                        uint64_t thread_id)
{
    BcrInstanceState *instance;
    uint32_t i;

    if (backend == NULL)
        return BCR_ERR_NULL_ARGUMENT;
    if (backend->initialized == 0u)
        return BCR_ERR_NOT_INITIALIZED;
    if (backend->dispatch_active != 0u) {
        backend->stats.reentrant_rejects += 1u;
        return BCR_ERR_REENTRANT;
    }
    if (instance_id == 0u)
        return BCR_ERR_BAD_INSTANCE;
    if (expected_generation == 0u || new_generation == 0u)
        return BCR_ERR_BAD_GENERATION;
    if (thread_id == 0u || thread_id != backend->owner_thread)
        return BCR_ERR_WRONG_THREAD;

    instance = find_instance_mut(backend, instance_id);
    if (instance == NULL)
        return BCR_ERR_UNKNOWN_INSTANCE;
    if (expected_generation != instance->generation)
        return BCR_ERR_GENERATION_CONFLICT;
    if (new_generation <= instance->generation)
        return BCR_ERR_BAD_GENERATION;

    for (i = 0u; i < backend->record_count; ++i) {
        BcrRecord *record = &backend->records[i];
        if (record->command.instance_id != instance_id ||
            record->command.generation != expected_generation)
            continue;
        if (record->state == BCR_RECORD_PENDING) {
            backend->stats.pending_count -= 1u;
        } else if (record->state == BCR_RECORD_UNKNOWN) {
            backend->stats.unknown_count -= 1u;
        } else {
            continue;
        }
        record->state = BCR_RECORD_ABANDONED;
        backend->stats.abandoned_count += 1u;
    }

    reset_generation_state(instance);
    instance->generation = new_generation;
    return BCR_OK;
}

BcrSubmitStatus bcr_backend_submit(BcrBackend *backend,
                                   const BcrCommand *command,
                                   BcrSubmitResult *result)
{
    BcrSubmitResult temporary;
    BcrInstanceState *instance;
    BcrRecord *record;
    BcrRecord *duplicate;
    BcrEngineReply reply;
    BcrError error;
    uint32_t record_index;

    if (result == NULL)
        return BCR_SUBMIT_REJECTED;
    memset(&temporary, 0, sizeof(temporary));
    if (backend == NULL || command == NULL) {
        temporary.error = BCR_ERR_NULL_ARGUMENT;
        *result = temporary;
        return reject_submit(result, BCR_ERR_NULL_ARGUMENT);
    }
    if (backend->initialized == 0u) {
        temporary.error = BCR_ERR_NOT_INITIALIZED;
        *result = temporary;
        return reject_submit(result, BCR_ERR_NOT_INITIALIZED);
    }

    backend->stats.submissions += 1u;

    if (backend->dispatch_active != 0u) {
        backend->stats.rejected_precommit += 1u;
        backend->stats.rejected_reentrant += 1u;
        backend->stats.reentrant_rejects += 1u;
        *result = temporary;
        return reject_submit(result, BCR_ERR_REENTRANT);
    }

    if (command->caller_thread == 0u ||
        command->caller_thread != backend->owner_thread) {
        backend->stats.rejected_precommit += 1u;
        backend->stats.rejected_wrong_thread += 1u;
        *result = temporary;
        return reject_submit(result, BCR_ERR_WRONG_THREAD);
    }

    error = validate_command_shape(command);
    if (error != BCR_OK) {
        backend->stats.rejected_precommit += 1u;
        backend->stats.rejected_validation += 1u;
        *result = temporary;
        return reject_submit(result, error);
    }

    instance = find_instance_mut(backend, command->instance_id);
    if (instance == NULL) {
        backend->stats.rejected_precommit += 1u;
        backend->stats.rejected_validation += 1u;
        *result = temporary;
        return reject_submit(result, BCR_ERR_UNKNOWN_INSTANCE);
    }
    if (command->generation < instance->generation) {
        backend->stats.rejected_precommit += 1u;
        backend->stats.rejected_stale_generation += 1u;
        *result = temporary;
        return reject_submit(result, BCR_ERR_STALE_GENERATION);
    }
    if (command->generation > instance->generation) {
        backend->stats.rejected_precommit += 1u;
        backend->stats.rejected_validation += 1u;
        *result = temporary;
        return reject_submit(result, BCR_ERR_GENERATION_CONFLICT);
    }
    if (command->sequence <= instance->last_sequence) {
        duplicate = find_record_mut(backend, command->instance_id,
                                    command->generation, command->sequence);
        backend->stats.rejected_precommit += 1u;
        backend->stats.rejected_sequence += 1u;
        *result = temporary;
        return reject_submit(result, duplicate != NULL
                                         ? BCR_ERR_DUPLICATE_SEQUENCE
                                         : BCR_ERR_NON_MONOTONIC_SEQUENCE);
    }
    if (backend->record_count >= BCR_MAX_JOURNAL) {
        backend->stats.rejected_precommit += 1u;
        backend->stats.rejected_full += 1u;
        *result = temporary;
        return reject_submit(result, BCR_ERR_FULL);
    }

    instance->last_sequence = command->sequence;
    memset(&reply, 0, sizeof(reply));
    backend->dispatch_active = 1u;
    error = backend->ops.dispatch(backend->ops.context, command, &reply);
    backend->dispatch_active = 0u;
    backend->stats.engine_calls += 1u;

    record_index = backend->record_count;
    backend->record_count += 1u;
    record = &backend->records[record_index];
    memset(record, 0, sizeof(*record));
    record->command = *command;
    record->engine_code = reply.result_code;
    record->engine_value = reply.result_value;
    temporary.recorded = 1u;
    temporary.record_index = record_index;
    temporary.engine_code = reply.result_code;
    temporary.engine_value = reply.result_value;

    if (error != BCR_OK) {
        /* The callback failed around the engine boundary, so commit state is
         * genuinely unknown rather than a proven precommit rejection. */
        record->submit_status = BCR_SUBMIT_UNKNOWN;
        record->state = BCR_RECORD_UNKNOWN;
        record->error = error;
        backend->stats.unknown_count += 1u;
        temporary.status = BCR_SUBMIT_UNKNOWN;
        temporary.error = error;
        *result = temporary;
        return temporary.status;
    }

    switch (reply.disposition) {
    case BCR_DISPOSE_IMMEDIATE:
        record->submit_status = BCR_SUBMIT_IMMEDIATE;
        backend->stats.accepted_total += 1u;
        backend->stats.accepted_immediate += 1u;
        if (reply.result_code == 0) {
            record->state = BCR_RECORD_IMMEDIATE;
            commit_effect(backend, record, instance);
            temporary.commit_order = record->commit_order;
        } else {
            record->state = BCR_RECORD_FAILED;
            backend->stats.failed_total += 1u;
        }
        temporary.status = BCR_SUBMIT_IMMEDIATE;
        temporary.error = BCR_OK;
        break;

    case BCR_DISPOSE_PENDING:
        record->submit_status = BCR_SUBMIT_PENDING;
        record->state = BCR_RECORD_PENDING;
        backend->stats.accepted_total += 1u;
        backend->stats.accepted_pending += 1u;
        backend->stats.pending_count += 1u;
        temporary.status = BCR_SUBMIT_PENDING;
        temporary.error = BCR_OK;
        break;

    case BCR_DISPOSE_REJECT_PRECOMMIT:
        record->submit_status = BCR_SUBMIT_REJECTED;
        record->state = BCR_RECORD_REJECTED;
        record->error = BCR_ERR_ENGINE_REJECTED;
        backend->stats.rejected_precommit += 1u;
        backend->stats.rejected_engine += 1u;
        temporary.status = BCR_SUBMIT_REJECTED;
        temporary.error = BCR_ERR_ENGINE_REJECTED;
        break;

    case BCR_DISPOSE_UNKNOWN:
        record->submit_status = BCR_SUBMIT_UNKNOWN;
        record->state = BCR_RECORD_UNKNOWN;
        backend->stats.unknown_count += 1u;
        temporary.status = BCR_SUBMIT_UNKNOWN;
        temporary.error = BCR_OK;
        break;

    default:
        /* A malformed engine reply cannot prove the engine rejected before
         * commit, so it is recorded as unknown. */
        record->submit_status = BCR_SUBMIT_UNKNOWN;
        record->state = BCR_RECORD_UNKNOWN;
        record->error = BCR_ERR_BAD_DISPATCH_REPLY;
        backend->stats.unknown_count += 1u;
        temporary.status = BCR_SUBMIT_UNKNOWN;
        temporary.error = BCR_ERR_BAD_DISPATCH_REPLY;
        break;
    }

    *result = temporary;
    return temporary.status;
}

BcrAckStatus bcr_backend_ack(BcrBackend *backend,
                             const BcrCompletion *completion)
{
    BcrInstanceState *instance;
    BcrRecord *record;

    if (backend == NULL || completion == NULL || backend->initialized == 0u)
        return BCR_ACK_INVALID_ARGUMENT;
    if (backend->dispatch_active != 0u) {
        backend->stats.reentrant_rejects += 1u;
        return BCR_ACK_REENTRANT;
    }
    backend->stats.ack_calls += 1u;

    if (completion->instance_id == 0u || completion->generation == 0u ||
        completion->sequence == 0u || completion->thread_id == 0u)
        return BCR_ACK_INVALID_ARGUMENT;

    if (completion->thread_id != backend->owner_thread) {
        backend->stats.wrong_thread_acks += 1u;
        return BCR_ACK_WRONG_THREAD;
    }

    instance = find_instance_mut(backend, completion->instance_id);
    if (instance == NULL)
        return BCR_ACK_UNKNOWN_COMMAND;
    if (completion->generation < instance->generation) {
        backend->stats.stale_generation_acks += 1u;
        return BCR_ACK_STALE_GENERATION;
    }
    if (completion->generation > instance->generation)
        return BCR_ACK_UNKNOWN_COMMAND;

    record = find_record_mut(backend, completion->instance_id,
                             completion->generation, completion->sequence);
    if (record == NULL)
        return BCR_ACK_UNKNOWN_COMMAND;

    if (record->state == BCR_RECORD_PENDING ||
        record->state == BCR_RECORD_UNKNOWN) {
        int was_unknown = record->state == BCR_RECORD_UNKNOWN;
        if (was_unknown)
            backend->stats.unknown_count -= 1u;
        else
            backend->stats.pending_count -= 1u;

        record->completion_receipts = 1u;
        record->engine_code = completion->result_code;
        record->engine_value = completion->result_value;
        if (was_unknown) {
            backend->stats.accepted_total += 1u;
            backend->stats.accepted_late_unknown += 1u;
        }
        if (completion->result_code == 0) {
            if (was_unknown)
                backend->stats.late_unknown_commits += 1u;
            record->state = BCR_RECORD_COMPLETED;
            commit_effect(backend, record, instance);
            return BCR_ACK_COMMITTED;
        }
        record->state = BCR_RECORD_FAILED;
        backend->stats.failed_total += 1u;
        return BCR_ACK_FAILED;
    }

    if (record->state == BCR_RECORD_IMMEDIATE ||
        record->state == BCR_RECORD_COMPLETED ||
        record->state == BCR_RECORD_FAILED) {
        backend->stats.duplicate_acks += 1u;
        return BCR_ACK_DUPLICATE;
    }

    backend->stats.rejected_acks += 1u;
    return BCR_ACK_NOT_ACCEPTED;
}

BcrQueryStatus bcr_backend_query(const BcrBackend *backend,
                                 uint64_t instance_id, uint64_t generation,
                                 uint64_t sequence, const BcrRecord **record)
{
    const BcrRecord *found;

    if (record == NULL)
        return BCR_QUERY_INVALID_ARGUMENT;
    *record = NULL;
    if (backend == NULL || backend->initialized == 0u ||
        instance_id == 0u || generation == 0u || sequence == 0u)
        return BCR_QUERY_INVALID_ARGUMENT;

    found = find_record_const(backend, instance_id, generation, sequence);
    if (found == NULL)
        return BCR_QUERY_NOT_FOUND;
    *record = found;
    return BCR_QUERY_FOUND;
}

const BcrStats *bcr_backend_stats(const BcrBackend *backend)
{
    return backend != NULL ? &backend->stats : NULL;
}

uint32_t bcr_backend_record_count(const BcrBackend *backend)
{
    return backend != NULL ? backend->record_count : 0u;
}

const BcrRecord *bcr_backend_record_at(const BcrBackend *backend,
                                       uint32_t index)
{
    if (backend == NULL || index >= backend->record_count)
        return NULL;
    return &backend->records[index];
}

uint32_t bcr_backend_effect_count(const BcrBackend *backend)
{
    return backend != NULL ? backend->stats.effect_count : 0u;
}

const BcrEffect *bcr_backend_effect_at(const BcrBackend *backend,
                                       uint32_t index)
{
    if (backend == NULL || index >= backend->stats.effect_count)
        return NULL;
    return &backend->effects[index];
}

const BcrInstanceState *bcr_backend_instance(const BcrBackend *backend,
                                             uint64_t instance_id)
{
    if (backend == NULL || backend->initialized == 0u)
        return NULL;
    return find_instance_const(backend, instance_id);
}

BcrError bcr_backend_flag(const BcrBackend *backend, uint64_t instance_id,
                          uint32_t flag_id, int32_t *value)
{
    const BcrInstanceState *instance;

    if (backend == NULL || value == NULL)
        return BCR_ERR_NULL_ARGUMENT;
    if (backend->initialized == 0u)
        return BCR_ERR_NOT_INITIALIZED;
    if (instance_id == 0u)
        return BCR_ERR_BAD_INSTANCE;
    if (flag_id == 0u || flag_id > BCR_MAX_FLAGS)
        return BCR_ERR_BAD_PARAMS;
    instance = find_instance_const(backend, instance_id);
    if (instance == NULL)
        return BCR_ERR_UNKNOWN_INSTANCE;
    *value = instance->flags[flag_id - 1u];
    return BCR_OK;
}

const char *bcr_error_name(BcrError error)
{
    switch (error) {
    case BCR_OK: return "BCR_OK";
    case BCR_ERR_NULL_ARGUMENT: return "BCR_ERR_NULL_ARGUMENT";
    case BCR_ERR_NOT_INITIALIZED: return "BCR_ERR_NOT_INITIALIZED";
    case BCR_ERR_BAD_INSTANCE: return "BCR_ERR_BAD_INSTANCE";
    case BCR_ERR_BAD_GENERATION: return "BCR_ERR_BAD_GENERATION";
    case BCR_ERR_BAD_SEQUENCE: return "BCR_ERR_BAD_SEQUENCE";
    case BCR_ERR_BAD_ORIGIN: return "BCR_ERR_BAD_ORIGIN";
    case BCR_ERR_BAD_KIND: return "BCR_ERR_BAD_KIND";
    case BCR_ERR_PARAM_TAG_MISMATCH: return "BCR_ERR_PARAM_TAG_MISMATCH";
    case BCR_ERR_BAD_PARAMS: return "BCR_ERR_BAD_PARAMS";
    case BCR_ERR_UNKNOWN_INSTANCE: return "BCR_ERR_UNKNOWN_INSTANCE";
    case BCR_ERR_INSTANCE_EXISTS: return "BCR_ERR_INSTANCE_EXISTS";
    case BCR_ERR_WRONG_THREAD: return "BCR_ERR_WRONG_THREAD";
    case BCR_ERR_STALE_GENERATION: return "BCR_ERR_STALE_GENERATION";
    case BCR_ERR_GENERATION_CONFLICT: return "BCR_ERR_GENERATION_CONFLICT";
    case BCR_ERR_DUPLICATE_SEQUENCE: return "BCR_ERR_DUPLICATE_SEQUENCE";
    case BCR_ERR_NON_MONOTONIC_SEQUENCE:
        return "BCR_ERR_NON_MONOTONIC_SEQUENCE";
    case BCR_ERR_ENGINE_REJECTED: return "BCR_ERR_ENGINE_REJECTED";
    case BCR_ERR_BAD_DISPATCH_REPLY: return "BCR_ERR_BAD_DISPATCH_REPLY";
    case BCR_ERR_FULL: return "BCR_ERR_FULL";
    case BCR_ERR_REENTRANT: return "BCR_ERR_REENTRANT";
    case BCR_ERR_UNSUPPORTED: return "BCR_ERR_UNSUPPORTED";
    default: return "BCR_ERR_<unknown>";
    }
}

const char *bcr_submit_status_name(BcrSubmitStatus status)
{
    switch (status) {
    case BCR_SUBMIT_IMMEDIATE: return "IMMEDIATE";
    case BCR_SUBMIT_PENDING: return "PENDING";
    case BCR_SUBMIT_REJECTED: return "REJECTED";
    case BCR_SUBMIT_UNKNOWN: return "UNKNOWN";
    default: return "<invalid>";
    }
}

const char *bcr_record_state_name(BcrRecordState state)
{
    switch (state) {
    case BCR_RECORD_PENDING: return "PENDING";
    case BCR_RECORD_IMMEDIATE: return "IMMEDIATE";
    case BCR_RECORD_REJECTED: return "REJECTED";
    case BCR_RECORD_UNKNOWN: return "UNKNOWN";
    case BCR_RECORD_COMPLETED: return "COMPLETED";
    case BCR_RECORD_FAILED: return "FAILED";
    case BCR_RECORD_ABANDONED: return "ABANDONED";
    default: return "<invalid>";
    }
}
