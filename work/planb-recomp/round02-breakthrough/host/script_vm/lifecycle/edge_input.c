#include "edge_input.h"

#include <string.h>

static int origin_is_valid(const EdiOrigin *origin)
{
    return origin->script_id != 0u && origin->script_version != 0u &&
           origin->statement_no != 0u;
}

static int phase_can_consume(EdiPhase phase)
{
    return phase == EDI_PHASE_LOAD_WAIT ||
           phase == EDI_PHASE_VOICE_WAIT ||
           phase == EDI_PHASE_TRANSITION_LAST_FRAME ||
           phase == EDI_PHASE_DIALOGUE_WAIT;
}

static EdiInstance *find_instance_mut(EdiManager *m, uint64_t instance_id)
{
    uint32_t i;
    for (i = 0u; i < m->instance_count; ++i) {
        if (m->instances[i].active != 0u &&
            m->instances[i].instance_id == instance_id)
            return &m->instances[i];
    }
    return NULL;
}

static const EdiInstance *find_instance_const(const EdiManager *m,
                                              uint64_t instance_id)
{
    uint32_t i;
    for (i = 0u; i < m->instance_count; ++i) {
        if (m->instances[i].active != 0u &&
            m->instances[i].instance_id == instance_id)
            return &m->instances[i];
    }
    return NULL;
}

static int input_id_seen(const EdiManager *m, uint64_t input_id)
{
    uint32_t i;
    for (i = 0u; i < m->seen_count; ++i) {
        if (m->seen[i] == input_id)
            return 1;
    }
    return 0;
}

static void remember_input_id(EdiManager *m, uint64_t input_id)
{
    m->seen[m->seen_next] = input_id;
    m->seen_next = (m->seen_next + 1u) % EDI_MAX_SEEN_IDS;
    if (m->seen_count < EDI_MAX_SEEN_IDS)
        m->seen_count += 1u;
}

static void append_record(EdiManager *m, const EdiRecord *record)
{
    uint32_t slot = m->record_count % EDI_MAX_RECORDS;
    m->records[slot] = *record;
    m->record_count += 1u;
}

EdiStatus edi_init(EdiManager *m, uint64_t owner_thread)
{
    if (m == NULL)
        return EDI_ERR_NULL_ARGUMENT;
    if (owner_thread == 0u)
        return EDI_ERR_BAD_PARAMS;
    memset(m, 0, sizeof(*m));
    m->initialized = 1u;
    m->owner_thread = owner_thread;
    return EDI_OK;
}

EdiStatus edi_activate(EdiManager *m, const EdiInstanceSpec *spec)
{
    EdiInstance *instance;

    if (m == NULL || spec == NULL)
        return EDI_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return EDI_ERR_NOT_INITIALIZED;
    if (spec->caller_thread != m->owner_thread)
        return EDI_ERR_WRONG_THREAD;
    if (spec->instance_id == 0u || spec->generation == 0u)
        return EDI_ERR_BAD_PARAMS;
    if (!phase_can_consume(spec->phase))
        return EDI_ERR_BAD_PHASE;
    if (!origin_is_valid(&spec->origin))
        return EDI_ERR_BAD_ORIGIN;

    instance = find_instance_mut(m, spec->instance_id);
    if (instance != NULL) {
        if (spec->generation <= instance->generation)
            return EDI_ERR_GENERATION_REGRESSION;
        m->stats.retirements += 1u;
    } else {
        if (m->instance_count >= EDI_MAX_INSTANCES)
            return EDI_ERR_FULL;
        instance = &m->instances[m->instance_count];
        m->instance_count += 1u;
        memset(instance, 0, sizeof(*instance));
    }

    instance->active = 1u;
    instance->instance_id = spec->instance_id;
    instance->generation = spec->generation;
    instance->phase = spec->phase;
    instance->origin = spec->origin;
    instance->consume_count = 0u;
    instance->last_consume_seq = 0u;
    m->stats.activations += 1u;

    /* First activation takes initial queue ownership.  Later activations
     * never steal an existing queue owner; the caller must explicitly focus
     * the target generation at the approved boundary. */
    if (m->queue_owner.instance_id == 0u) {
        m->queue_owner.instance_id = spec->instance_id;
        m->queue_owner.generation = spec->generation;
    }
    return EDI_OK;
}

EdiStatus edi_retire(EdiManager *m, uint64_t instance_id,
                     uint64_t generation, uint64_t caller_thread)
{
    uint32_t i;

    if (m == NULL)
        return EDI_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return EDI_ERR_NOT_INITIALIZED;
    if (caller_thread != m->owner_thread)
        return EDI_ERR_WRONG_THREAD;

    for (i = 0u; i < m->instance_count; ++i) {
        if (m->instances[i].active != 0u &&
            m->instances[i].instance_id == instance_id) {
            if (m->instances[i].generation != generation)
                return EDI_ERR_GENERATION_MISMATCH;
            m->instance_count -= 1u;
            if (i != m->instance_count)
                m->instances[i] = m->instances[m->instance_count];
            memset(&m->instances[m->instance_count], 0,
                   sizeof(m->instances[m->instance_count]));
            m->stats.retirements += 1u;
            return EDI_OK;
        }
    }
    return EDI_ERR_INSTANCE_NOT_FOUND;
}

EdiStatus edi_set_phase(EdiManager *m, uint64_t instance_id,
                        uint64_t generation, EdiPhase phase,
                        uint64_t caller_thread)
{
    EdiInstance *instance;

    if (m == NULL)
        return EDI_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return EDI_ERR_NOT_INITIALIZED;
    if (caller_thread != m->owner_thread)
        return EDI_ERR_WRONG_THREAD;
    if (phase == EDI_PHASE_IDLE)
        return EDI_ERR_BAD_PHASE;

    instance = find_instance_mut(m, instance_id);
    if (instance == NULL)
        return EDI_ERR_INSTANCE_NOT_FOUND;
    if (instance->generation != generation)
        return EDI_ERR_GENERATION_MISMATCH;
    instance->phase = phase;
    m->stats.phase_changes += 1u;
    return EDI_OK;
}

EdiStatus edi_set_focus(EdiManager *m, uint64_t instance_id,
                        uint64_t generation, uint64_t caller_thread)
{
    EdiInstance *instance;

    if (m == NULL)
        return EDI_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return EDI_ERR_NOT_INITIALIZED;
    if (caller_thread != m->owner_thread)
        return EDI_ERR_WRONG_THREAD;

    instance = find_instance_mut(m, instance_id);
    if (instance == NULL)
        return EDI_ERR_INSTANCE_NOT_FOUND;
    if (instance->generation != generation)
        return EDI_ERR_GENERATION_MISMATCH;
    m->queue_owner.instance_id = instance_id;
    m->queue_owner.generation = generation;
    m->stats.focus_switches += 1u;
    return EDI_OK;
}

EdiStatus edi_deliver(EdiManager *m, const EdiInput *input,
                      EdiDeliverResult *out)
{
    EdiRecord record;
    EdiInstance *instance = NULL;
    EdiDisposition disposition = EDI_IGNORED_UNKNOWN_INSTANCE;
    EdiOwner owner_before;
    EdiOwner owner_after;
    uint64_t consume_seq = 0u;
    uint64_t sentence_before = 0u;
    uint64_t sentence_after = 0u;
    uint32_t state_writes = 0u;
    int consumed = 0;

    if (out != NULL)
        memset(out, 0, sizeof(*out));
    if (m == NULL || input == NULL)
        return EDI_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return EDI_ERR_NOT_INITIALIZED;
    if (input->input_id == 0u)
        return EDI_ERR_BAD_PARAMS;

    memset(&record, 0, sizeof(record));
    owner_before = m->queue_owner;
    record.input_id = input->input_id;
    record.caller_thread = input->caller_thread;
    record.logical_tick = input->logical_tick;
    record.key_mask = input->key_mask;
    record.target_instance_id = input->instance_id;
    record.target_generation = input->generation;
    record.origin = input->origin;
    record.phase_before = EDI_PHASE_IDLE;
    record.phase_after = EDI_PHASE_IDLE;
    m->stats.deliveries += 1u;

    if (input->caller_thread != m->owner_thread) {
        disposition = EDI_IGNORED_WRONG_THREAD;
        m->stats.wrong_thread += 1u;
    } else if (input_id_seen(m, input->input_id)) {
        disposition = EDI_IGNORED_DUPLICATE;
        m->stats.duplicate += 1u;
    } else {
        remember_input_id(m, input->input_id);
        if (input->instance_id == 0u) {
            disposition = EDI_IGNORED_UNASSOCIATED;
            m->stats.unassociated += 1u;
        } else {
            instance = find_instance_mut(m, input->instance_id);
            if (instance == NULL) {
                disposition = EDI_IGNORED_UNKNOWN_INSTANCE;
                m->stats.unknown_instance += 1u;
            } else {
                record.phase_before = instance->phase;
                record.phase_after = instance->phase;
                record.instance_origin_after = instance->origin;
                sentence_before = instance->origin.statement_no;
                sentence_after = sentence_before;

                if (input->generation != instance->generation) {
                    if (input->generation < instance->generation) {
                        disposition = EDI_IGNORED_STALE_GENERATION;
                        m->stats.stale_generation += 1u;
                    } else {
                        disposition = EDI_IGNORED_FUTURE_GENERATION;
                        m->stats.future_generation += 1u;
                    }
                } else if (m->queue_owner.instance_id != instance->instance_id ||
                           m->queue_owner.generation != instance->generation) {
                    disposition = EDI_IGNORED_WRONG_FOCUS;
                    m->stats.wrong_focus += 1u;
                } else if (!origin_is_valid(&input->origin) ||
                           input->origin.script_id != instance->origin.script_id ||
                           input->origin.script_version != instance->origin.script_version ||
                           input->origin.statement_no != instance->origin.statement_no) {
                    disposition = EDI_IGNORED_ORIGIN_MISMATCH;
                    m->stats.origin_mismatch += 1u;
                } else if (!phase_can_consume(instance->phase)) {
                    disposition = EDI_IGNORED_PHASE;
                    m->stats.phase_rejected += 1u;
                } else {
                    disposition = EDI_CONSUMED;
                    consumed = 1;
                    state_writes = 1u;
                    m->stats.consumed += 1u;
                    switch (instance->phase) {
                    case EDI_PHASE_LOAD_WAIT:
                        m->stats.consumed_load += 1u;
                        break;
                    case EDI_PHASE_VOICE_WAIT:
                        m->stats.consumed_voice += 1u;
                        break;
                    case EDI_PHASE_TRANSITION_LAST_FRAME:
                        m->stats.consumed_transition += 1u;
                        break;
                    case EDI_PHASE_DIALOGUE_WAIT:
                        m->stats.consumed_dialogue += 1u;
                        break;
                    default:
                        break;
                    }
                    m->next_consume_seq += 1u;
                    consume_seq = m->next_consume_seq;
                    sentence_after = sentence_before + 1u;
                    instance->origin.statement_no = sentence_after;
                    instance->phase = EDI_PHASE_DIALOGUE_WAIT;
                    instance->consume_count += 1u;
                    instance->last_consume_seq = consume_seq;
                    record.phase_after = instance->phase;
                    record.instance_origin_after = instance->origin;
                }
            }
        }
    }

    owner_after = m->queue_owner;
    record.record_seq = m->next_record_seq + 1u;
    m->next_record_seq = record.record_seq;
    record.disposition = disposition;
    record.state_writes = state_writes;
    record.consume_seq = consume_seq;
    record.sentence_before = sentence_before;
    record.sentence_after = sentence_after;
    record.visible_output_id = consumed ? sentence_after : 0u;
    record.queue_owner_preserved =
        (owner_before.instance_id == owner_after.instance_id &&
         owner_before.generation == owner_after.generation) ? 1u : 0u;
    record.queue_owner_instance_before = owner_before.instance_id;
    record.queue_owner_generation_before = owner_before.generation;
    record.queue_owner_instance_after = owner_after.instance_id;
    record.queue_owner_generation_after = owner_after.generation;
    append_record(m, &record);

    if (out != NULL) {
        out->disposition = disposition;
        out->record_seq = record.record_seq;
        out->consume_seq = consume_seq;
        out->next_sentence_no = sentence_after;
        out->visible_output_id = record.visible_output_id;
        out->state_writes = state_writes;
        out->queue_owner_preserved = record.queue_owner_preserved;
    }
    return EDI_OK;
}

int edi_instance_view(const EdiManager *m, uint64_t instance_id,
                      EdiInstanceView *out)
{
    const EdiInstance *instance;

    if (out != NULL)
        memset(out, 0, sizeof(*out));
    if (m == NULL || out == NULL || m->initialized == 0u)
        return 0;
    instance = find_instance_const(m, instance_id);
    if (instance == NULL)
        return 0;
    out->instance_id = instance->instance_id;
    out->generation = instance->generation;
    out->phase = instance->phase;
    out->origin = instance->origin;
    out->sentence_no = instance->origin.statement_no;
    out->consume_count = instance->consume_count;
    out->last_consume_seq = instance->last_consume_seq;
    return 1;
}

const EdiRecord *edi_record_at(const EdiManager *m, uint32_t index)
{
    if (m == NULL || m->initialized == 0u || index >= m->record_count)
        return NULL;
    if ((m->record_count - index) > EDI_MAX_RECORDS)
        return NULL;
    return &m->records[index % EDI_MAX_RECORDS];
}

const EdiRecord *edi_last_record(const EdiManager *m)
{
    uint32_t index;

    if (m == NULL || m->initialized == 0u || m->record_count == 0u)
        return NULL;
    index = m->record_count - 1u;
    return &m->records[index % EDI_MAX_RECORDS];
}

const EdiRecord *edi_find_record(const EdiManager *m, uint64_t input_id)
{
    uint32_t available;
    uint32_t n;

    if (m == NULL || m->initialized == 0u)
        return NULL;
    available = m->record_count < EDI_MAX_RECORDS
                    ? m->record_count
                    : EDI_MAX_RECORDS;
    for (n = 0u; n < available; ++n) {
        uint32_t index = (m->record_count - 1u - n) % EDI_MAX_RECORDS;
        if (m->records[index].input_id == input_id)
            return &m->records[index];
    }
    return NULL;
}

const EdiStats *edi_stats(const EdiManager *m)
{
    if (m == NULL || m->initialized == 0u)
        return NULL;
    return &m->stats;
}
