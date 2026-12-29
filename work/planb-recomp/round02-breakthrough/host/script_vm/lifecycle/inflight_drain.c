#include "inflight_drain.h"

#include <string.h>

static int origin_is_valid(const DrOrigin *origin)
{
    return origin->script_id != 0u && origin->script_version != 0u &&
           origin->statement_no != 0u;
}

static int reason_is_valid(DrDrainReason reason)
{
    return reason == DR_REASON_SCENE_SWITCH ||
           reason == DR_REASON_LOAD_SAVE ||
           reason == DR_REASON_CANCEL_REQUEST ||
           reason == DR_REASON_EXIT;
}

static int kind_is_valid(DrHandleKind kind)
{
    return kind == DR_HANDLE_RESOURCE ||
           kind == DR_HANDLE_AUDIO ||
           kind == DR_HANDLE_ANIMATION ||
           kind == DR_HANDLE_WAIT;
}

static DrHandle *find_handle_mut(DrManager *m, uint64_t handle_id)
{
    uint32_t i;
    for (i = 0u; i < m->handle_count; ++i) {
        if (m->handles[i].handle_id == handle_id)
            return &m->handles[i];
    }
    return NULL;
}

static const DrHandle *find_handle_const(const DrManager *m, uint64_t handle_id)
{
    uint32_t i;
    for (i = 0u; i < m->handle_count; ++i) {
        if (m->handles[i].handle_id == handle_id)
            return &m->handles[i];
    }
    return NULL;
}

static DrDrainRecord *find_drain_mut(DrManager *m, uint64_t drain_id)
{
    uint32_t i;
    for (i = 0u; i < m->drain_count; ++i) {
        if (m->drains[i].drain_id == drain_id)
            return &m->drains[i];
    }
    return NULL;
}

static const DrDrainRecord *find_drain_const(const DrManager *m,
                                             uint64_t drain_id)
{
    uint32_t i;
    for (i = 0u; i < m->drain_count; ++i) {
        if (m->drains[i].drain_id == drain_id)
            return &m->drains[i];
    }
    return NULL;
}

static void append_event(DrManager *m, const DrEvent *event)
{
    uint32_t slot = m->event_count % DR_MAX_EVENTS;
    m->events[slot] = *event;
    m->event_count += 1u;
}

static void log_event(DrManager *m, DrOperation operation, DrStatus status,
                      uint32_t outcome, uint64_t action_id,
                      uint64_t caller_thread, const DrOrigin *origin,
                      uint64_t instance_id, uint64_t generation,
                      uint64_t handle_id, uint64_t drain_id,
                      uint32_t state_writes, uint32_t active_before,
                      uint64_t visible_output_id, uint64_t logical_tick)
{
    DrEvent event;

    memset(&event, 0, sizeof(event));
    m->next_event_seq += 1u;
    event.event_seq = m->next_event_seq;
    event.operation = operation;
    event.status = status;
    event.outcome = outcome;
    event.action_id = action_id;
    event.caller_thread = caller_thread;
    if (origin != NULL)
        event.origin = *origin;
    event.instance_id = instance_id;
    event.generation = generation;
    event.handle_id = handle_id;
    event.drain_id = drain_id;
    event.state_writes = state_writes;
    event.active_before = active_before;
    event.active_after = m->active_count;
    event.peak_handles = m->peak_handles;
    event.residual_after = m->active_count;
    event.visible_output_id = visible_output_id;
    event.logical_tick = logical_tick;
    append_event(m, &event);
}

static void finalize_drain(DrManager *m, DrDrainRecord *record,
                           DrDrainResult result, uint64_t logical_tick,
                           uint32_t active_before)
{
    record->result = result;
    record->end_tick = logical_tick;
    record->residual_after = m->active_count;
    record->peak_handles = m->peak_handles;
    m->drain_active = 0u;
    m->active_drain_id = 0u;
    m->last_drain_id = record->drain_id;
    m->last_drain_result = result;

    if (result == DR_DRAINED)
        m->stats.drains_drained += 1u;
    else if (result == DR_DRAIN_TIMED_OUT)
        m->stats.drains_timed_out += 1u;
    else if (result == DR_DRAIN_CANCELLED)
        m->stats.drains_cancelled += 1u;

    log_event(m, DR_OP_DRAIN_RESULT, DR_OK, (uint32_t)result,
              record->drain_id, record->caller_thread, &record->origin,
              record->scope_instance_id, record->scope_generation,
              0u, record->drain_id, 1u, active_before, 0u, logical_tick);
}

DrStatus dr_init(DrManager *m, uint64_t owner_thread)
{
    if (m == NULL)
        return DR_ERR_NULL_ARGUMENT;
    if (owner_thread == 0u)
        return DR_ERR_BAD_PARAMS;
    memset(m, 0, sizeof(*m));
    m->initialized = 1u;
    m->owner_thread = owner_thread;
    m->last_drain_result = DR_DRAIN_NONE;
    return DR_OK;
}

DrStatus dr_open_generation(DrManager *m, uint64_t instance_id,
                            uint64_t generation, uint64_t branch_id,
                            uint64_t caller_thread, const DrOrigin *origin)
{
    uint32_t active_before;

    if (m == NULL || origin == NULL)
        return DR_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return DR_ERR_NOT_INITIALIZED;
    if (caller_thread != m->owner_thread)
        return DR_ERR_WRONG_THREAD;
    if (instance_id == 0u || generation == 0u || branch_id == 0u)
        return DR_ERR_BAD_PARAMS;
    if (!origin_is_valid(origin))
        return DR_ERR_BAD_ORIGIN;
    if (m->exited != 0u)
        return DR_ERR_EXITED;
    if (m->drain_active != 0u)
        return DR_ERR_DRAIN_PENDING;
    if (m->active_count != 0u)
        return DR_ERR_RESIDUAL_HANDLES;
    if (m->gate_open != 0u)
        return DR_ERR_GATE_OPEN;
    if (generation <= m->current_generation)
        return DR_ERR_GENERATION_REGRESSION;

    active_before = m->active_count;
    m->current_instance_id = instance_id;
    m->current_generation = generation;
    m->selected_branch_id = branch_id;
    m->current_origin = *origin;
    m->gate_open = 1u;
    m->stats.generations_opened += 1u;
    log_event(m, DR_OP_OPEN_GENERATION, DR_OK, (uint32_t)DR_OK,
              generation, caller_thread, origin, instance_id, generation,
              0u, 0u, 1u, active_before, 0u, m->logical_tick);
    return DR_OK;
}

DrStatus dr_acquire(DrManager *m, const DrAcquireSpec *spec,
                    uint64_t *out_handle_id)
{
    uint32_t active_before;
    uint64_t handle_id;
    DrHandle *handle;

    if (m == NULL || spec == NULL)
        return DR_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return DR_ERR_NOT_INITIALIZED;
    if (spec->request_id == 0u || spec->instance_id == 0u ||
        spec->generation == 0u || spec->branch_id == 0u ||
        spec->caller_thread == 0u || !kind_is_valid(spec->kind))
        return DR_ERR_BAD_PARAMS;
    if (!origin_is_valid(&spec->origin))
        return DR_ERR_BAD_ORIGIN;

    m->stats.acquire_attempts += 1u;
    active_before = m->active_count;

    if (spec->caller_thread != m->owner_thread) {
        log_event(m, DR_OP_ACQUIRE, DR_ERR_WRONG_THREAD,
                  (uint32_t)DR_ERR_WRONG_THREAD, spec->request_id,
                  spec->caller_thread, &spec->origin, spec->instance_id,
                  spec->generation, 0u, m->active_drain_id, 0u,
                  active_before, 0u, spec->logical_tick);
        return DR_ERR_WRONG_THREAD;
    }
    if (m->exited != 0u) {
        m->stats.acquire_gate_rejects += 1u;
        log_event(m, DR_OP_ACQUIRE, DR_ERR_EXITED,
                  (uint32_t)DR_ERR_EXITED, spec->request_id,
                  spec->caller_thread, &spec->origin, spec->instance_id,
                  spec->generation, 0u, 0u, 0u, active_before, 0u,
                  spec->logical_tick);
        return DR_ERR_EXITED;
    }
    if (m->gate_open == 0u) {
        m->stats.acquire_gate_rejects += 1u;
        log_event(m, DR_OP_ACQUIRE, DR_ERR_GATE_CLOSED,
                  (uint32_t)DR_ERR_GATE_CLOSED, spec->request_id,
                  spec->caller_thread, &spec->origin, spec->instance_id,
                  spec->generation, 0u, m->active_drain_id, 0u,
                  active_before, 0u, spec->logical_tick);
        return DR_ERR_GATE_CLOSED;
    }
    if (spec->generation != m->current_generation) {
        m->stats.acquire_generation_rejects += 1u;
        log_event(m, DR_OP_ACQUIRE, DR_ERR_STALE_GENERATION,
                  (uint32_t)DR_ERR_STALE_GENERATION, spec->request_id,
                  spec->caller_thread, &spec->origin, spec->instance_id,
                  spec->generation, 0u, 0u, 0u, active_before, 0u,
                  spec->logical_tick);
        return DR_ERR_STALE_GENERATION;
    }
    if (spec->instance_id != m->current_instance_id) {
        m->stats.acquire_instance_rejects += 1u;
        log_event(m, DR_OP_ACQUIRE, DR_ERR_WRONG_INSTANCE,
                  (uint32_t)DR_ERR_WRONG_INSTANCE, spec->request_id,
                  spec->caller_thread, &spec->origin, spec->instance_id,
                  spec->generation, 0u, 0u, 0u, active_before, 0u,
                  spec->logical_tick);
        return DR_ERR_WRONG_INSTANCE;
    }
    if (spec->branch_id != m->selected_branch_id) {
        m->stats.acquire_branch_rejects += 1u;
        log_event(m, DR_OP_ACQUIRE, DR_ERR_UNSELECTED_BRANCH,
                  (uint32_t)DR_ERR_UNSELECTED_BRANCH, spec->request_id,
                  spec->caller_thread, &spec->origin, spec->instance_id,
                  spec->generation, 0u, 0u, 0u, active_before, 0u,
                  spec->logical_tick);
        return DR_ERR_UNSELECTED_BRANCH;
    }
    if (m->handle_count >= DR_MAX_HANDLES) {
        m->stats.acquire_full_rejects += 1u;
        log_event(m, DR_OP_ACQUIRE, DR_ERR_FULL, (uint32_t)DR_ERR_FULL,
                  spec->request_id, spec->caller_thread, &spec->origin,
                  spec->instance_id, spec->generation, 0u, 0u, 0u,
                  active_before, 0u, spec->logical_tick);
        return DR_ERR_FULL;
    }

    m->next_handle_id += 1u;
    handle_id = m->next_handle_id;
    handle = &m->handles[m->handle_count];
    m->handle_count += 1u;
    memset(handle, 0, sizeof(*handle));
    handle->state = DR_HANDLE_ACTIVE;
    handle->kind = spec->kind;
    handle->handle_id = handle_id;
    handle->instance_id = spec->instance_id;
    handle->generation = spec->generation;
    handle->branch_id = spec->branch_id;
    handle->origin = spec->origin;
    handle->request_id = spec->request_id;
    handle->caller_thread = spec->caller_thread;
    handle->acquire_tick = spec->logical_tick;
    handle->result_code = DR_RESULT_OK;
    m->active_count += 1u;
    if (m->active_count > m->peak_handles) {
        m->peak_handles = m->active_count;
        m->stats.peak_handles = m->peak_handles;
    }
    m->stats.acquired += 1u;
    if (spec->logical_tick > m->logical_tick)
        m->logical_tick = spec->logical_tick;
    if (out_handle_id != NULL)
        *out_handle_id = handle_id;
    log_event(m, DR_OP_ACQUIRE, DR_OK, (uint32_t)DR_OK,
              spec->request_id, spec->caller_thread, &spec->origin,
              spec->instance_id, spec->generation, handle_id, 0u, 1u,
              active_before, 0u, spec->logical_tick);
    return DR_OK;
}

DrStatus dr_access(DrManager *m, uint64_t handle_id, uint64_t generation,
                   uint64_t caller_thread, uint64_t logical_tick)
{
    DrHandle *handle;
    uint32_t active_before;

    if (m == NULL)
        return DR_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return DR_ERR_NOT_INITIALIZED;
    if (handle_id == 0u || generation == 0u || caller_thread == 0u)
        return DR_ERR_BAD_PARAMS;

    handle = find_handle_mut(m, handle_id);
    if (handle == NULL)
        return DR_ERR_BAD_HANDLE;
    active_before = m->active_count;

    if (caller_thread != m->owner_thread) {
        log_event(m, DR_OP_ACCESS, DR_ERR_WRONG_THREAD,
                  (uint32_t)DR_ERR_WRONG_THREAD, handle_id, caller_thread,
                  &handle->origin, handle->instance_id, handle->generation,
                  handle_id, handle->drain_id, 0u, active_before, 0u,
                  logical_tick);
        return DR_ERR_WRONG_THREAD;
    }
    if (generation != handle->generation ||
        handle->generation != m->current_generation) {
        m->stats.access_stale_generation += 1u;
        log_event(m, DR_OP_ACCESS, DR_ERR_STALE_GENERATION,
                  (uint32_t)DR_ERR_STALE_GENERATION, handle_id,
                  caller_thread, &handle->origin, handle->instance_id,
                  handle->generation, handle_id, handle->drain_id, 0u,
                  active_before, 0u, logical_tick);
        return DR_ERR_STALE_GENERATION;
    }
    if (handle->state != DR_HANDLE_ACTIVE) {
        m->stats.access_after_release += 1u;
        log_event(m, DR_OP_ACCESS, DR_ERR_RELEASED,
                  (uint32_t)DR_ERR_RELEASED, handle_id, caller_thread,
                  &handle->origin, handle->instance_id, handle->generation,
                  handle_id, handle->drain_id, 0u, active_before, 0u,
                  logical_tick);
        return DR_ERR_RELEASED;
    }

    handle->access_count += 1u;
    handle->last_access_tick = logical_tick;
    m->stats.accesses += 1u;
    if (logical_tick > m->logical_tick)
        m->logical_tick = logical_tick;
    log_event(m, DR_OP_ACCESS, DR_OK, (uint32_t)DR_OK, handle_id,
              caller_thread, &handle->origin, handle->instance_id,
              handle->generation, handle_id, handle->drain_id, 1u,
              active_before, 0u, logical_tick);
    return DR_OK;
}

DrStatus dr_complete(DrManager *m, const DrCompletion *completion,
                     DrCompleteResult *out)
{
    DrHandle *handle;
    DrDrainRecord *drain_record = NULL;
    DrCompleteResult result;
    DrCompleteDisposition disposition;
    uint32_t active_before;
    uint32_t released = 0u;
    uint32_t state_writes = 0u;
    uint64_t drain_id = 0u;
    DrOrigin origin;

    if (out != NULL)
        memset(out, 0, sizeof(*out));
    if (m == NULL || completion == NULL)
        return DR_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return DR_ERR_NOT_INITIALIZED;
    if (completion->completion_id == 0u || completion->handle_id == 0u ||
        completion->generation == 0u || completion->caller_thread == 0u)
        return DR_ERR_BAD_PARAMS;
    if (completion->result_code != DR_RESULT_OK &&
        completion->result_code != DR_RESULT_FAILED)
        return DR_ERR_BAD_PARAMS;

    handle = find_handle_mut(m, completion->handle_id);
    if (handle == NULL)
        return DR_ERR_BAD_HANDLE;
    memset(&result, 0, sizeof(result));
    memset(&origin, 0, sizeof(origin));
    origin = handle->origin;
    active_before = m->active_count;
    drain_id = handle->drain_id;
    result.handle_id = handle->handle_id;
    result.generation = handle->generation;
    result.drain_id = drain_id;

    if (completion->caller_thread != m->owner_thread) {
        disposition = DR_COMPLETE_DISCARDED_WRONG_THREAD;
        log_event(m, DR_OP_COMPLETE, DR_ERR_WRONG_THREAD,
                  (uint32_t)disposition, completion->completion_id,
                  completion->caller_thread, &origin, handle->instance_id,
                  handle->generation, handle->handle_id, drain_id, 0u,
                  active_before, 0u, completion->logical_tick);
        result.disposition = disposition;
        result.state_writes = 0u;
        result.released = 0u;
        result.active_after = active_before;
        result.residual_after = active_before;
        if (out != NULL)
            *out = result;
        return DR_ERR_WRONG_THREAD;
    }

    if (handle->state != DR_HANDLE_ACTIVE ||
        completion->generation != handle->generation ||
        handle->generation != m->current_generation) {
        if (completion->generation != handle->generation ||
            handle->generation != m->current_generation) {
            disposition = DR_COMPLETE_DISCARDED_STALE_GENERATION;
            m->stats.stale_generation_discarded += 1u;
        } else if (m->exited != 0u) {
            disposition = DR_COMPLETE_DISCARDED_EXITED;
        } else {
            disposition = DR_COMPLETE_DISCARDED_RELEASED;
        }
        m->stats.late_discarded += 1u;
        m->late_discarded_total += 1u;
        if (drain_id != 0u) {
            drain_record = find_drain_mut(m, drain_id);
            if (drain_record != NULL)
                drain_record->late_discarded += 1u;
        }
        log_event(m, DR_OP_COMPLETE, DR_OK, (uint32_t)disposition,
                  completion->completion_id, completion->caller_thread,
                  &origin, handle->instance_id, handle->generation,
                  handle->handle_id, drain_id, 0u, active_before, 0u,
                  completion->logical_tick);
        result.disposition = disposition;
        result.state_writes = 0u;
        result.released = 0u;
        result.active_after = active_before;
        result.residual_after = active_before;
        if (out != NULL)
            *out = result;
        return DR_OK;
    }

    if (drain_id != 0u)
        drain_record = find_drain_mut(m, drain_id);

    handle->state = DR_HANDLE_RELEASED;
    handle->release_tick = completion->logical_tick;
    handle->result_code = completion->result_code;
    m->next_release_seq += 1u;
    handle->release_seq = m->next_release_seq;
    m->active_count -= 1u;
    m->stats.completions += 1u;
    if (completion->result_code == DR_RESULT_OK)
        m->stats.completed_ok += 1u;
    else
        m->stats.completed_failed += 1u;
    if (drain_record != NULL)
        drain_record->completed_count += 1u;
    if (drain_record != NULL)
        drain_record->residual_after = m->active_count;
    if (completion->logical_tick > m->logical_tick)
        m->logical_tick = completion->logical_tick;
    disposition = DR_COMPLETE_RELEASED;
    released = 1u;
    state_writes = 1u;
    log_event(m, DR_OP_COMPLETE, DR_OK, (uint32_t)disposition,
              completion->completion_id, completion->caller_thread,
              &origin, handle->instance_id, handle->generation,
              handle->handle_id, drain_id, state_writes, active_before, 0u,
              completion->logical_tick);

    if (drain_record != NULL && m->drain_active != 0u &&
        m->active_drain_id == drain_id && m->active_count == 0u) {
        finalize_drain(m, drain_record, DR_DRAINED,
                       completion->logical_tick, active_before);
    }

    result.disposition = disposition;
    result.state_writes = state_writes;
    result.released = released;
    result.active_after = m->active_count;
    result.residual_after = m->active_count;
    if (out != NULL)
        *out = result;
    return DR_OK;
}

DrStatus dr_present(DrManager *m, const DrPresentSpec *spec,
                    DrPresentResult *out)
{
    DrPresentResult result;
    DrPresentDisposition disposition;
    uint32_t active_before;
    uint32_t state_writes = 0u;
    uint64_t shown_id = 0u;

    if (out != NULL)
        memset(out, 0, sizeof(*out));
    if (m == NULL || spec == NULL)
        return DR_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return DR_ERR_NOT_INITIALIZED;
    if (spec->event_id == 0u || spec->content_id == 0u)
        return DR_ERR_BAD_PARAMS;
    if (!origin_is_valid(&spec->origin))
        return DR_ERR_BAD_ORIGIN;

    active_before = m->active_count;
    m->stats.present_attempts += 1u;

    if (spec->caller_thread != m->owner_thread) {
        disposition = DR_PRESENT_REJECTED_WRONG_THREAD;
        m->stats.present_rejected_thread += 1u;
    } else if (m->exited != 0u) {
        disposition = DR_PRESENT_REJECTED_EXITED;
        m->stats.present_rejected_exited += 1u;
    } else if (m->drain_active != 0u) {
        disposition = DR_PRESENT_REJECTED_DRAINING;
        m->stats.present_rejected_drain += 1u;
    } else if (m->gate_open == 0u) {
        disposition = DR_PRESENT_REJECTED_GATE_CLOSED;
        m->stats.present_rejected_gate += 1u;
    } else if (spec->generation != m->current_generation) {
        disposition = DR_PRESENT_REJECTED_STALE_GENERATION;
        m->stats.present_rejected_stale += 1u;
    } else if (spec->instance_id != m->current_instance_id) {
        disposition = DR_PRESENT_REJECTED_WRONG_INSTANCE;
        m->stats.present_rejected_instance += 1u;
    } else if (spec->origin.script_id != m->current_origin.script_id ||
               spec->origin.script_version != m->current_origin.script_version) {
        disposition = DR_PRESENT_REJECTED_ORIGIN;
        m->stats.present_rejected_origin += 1u;
    } else {
        disposition = DR_PRESENT_SHOWN;
        state_writes = 1u;
        shown_id = spec->content_id;
        m->stats.presented += 1u;
        m->visible_outputs += 1u;
        m->last_visible_output_id = spec->content_id;
    }

    log_event(m, DR_OP_PRESENT, DR_OK, (uint32_t)disposition,
              spec->event_id, spec->caller_thread, &spec->origin,
              spec->instance_id, spec->generation, 0u, m->active_drain_id,
              state_writes, active_before, shown_id, spec->logical_tick);

    result.disposition = disposition;
    result.event_id = spec->event_id;
    result.visible_output_id = shown_id;
    result.state_writes = state_writes;
    result.visible_outputs_total = m->visible_outputs;
    result.active_after = m->active_count;
    result.residual_after = m->active_count;
    if (out != NULL)
        *out = result;
    return DR_OK;
}

DrStatus dr_begin_drain(DrManager *m, const DrDrainRequest *request)
{
    DrDrainRecord *record;
    uint32_t active_before;
    uint32_t i;

    if (m == NULL || request == NULL)
        return DR_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return DR_ERR_NOT_INITIALIZED;
    if (request->drain_id == 0u || request->caller_thread == 0u ||
        request->scope_instance_id == 0u ||
        request->scope_generation == 0u ||
        !reason_is_valid(request->reason))
        return DR_ERR_BAD_PARAMS;
    if (!origin_is_valid(&request->origin))
        return DR_ERR_BAD_ORIGIN;
    if (request->logical_tick < m->logical_tick)
        return DR_ERR_TICK_REGRESSION;
    if (request->deadline_tick != 0u &&
        request->deadline_tick < request->logical_tick)
        return DR_ERR_BAD_PARAMS;
    if (request->caller_thread != m->owner_thread)
        return DR_ERR_WRONG_THREAD;
    if (m->exited != 0u)
        return DR_ERR_EXITED;
    if (m->drain_active != 0u)
        return DR_ERR_DRAIN_ACTIVE;
    if (m->gate_open == 0u)
        return DR_ERR_GATE_CLOSED;
    if (request->scope_generation != m->current_generation)
        return DR_ERR_STALE_GENERATION;
    if (request->scope_instance_id != m->current_instance_id)
        return DR_ERR_WRONG_INSTANCE;
    if (m->drain_count >= DR_MAX_DRAINS)
        return DR_ERR_FULL;

    m->logical_tick = request->logical_tick;
    active_before = m->active_count;
    m->gate_open = 0u;

    record = &m->drains[m->drain_count];
    m->drain_count += 1u;
    memset(record, 0, sizeof(*record));
    record->drain_id = request->drain_id;
    record->reason = request->reason;
    record->result = (active_before == 0u) ? DR_DRAINED : DR_DRAIN_PENDING;
    record->scope_instance_id = request->scope_instance_id;
    record->scope_generation = request->scope_generation;
    record->caller_thread = request->caller_thread;
    record->origin = request->origin;
    record->begin_tick = request->logical_tick;
    record->deadline_tick = request->deadline_tick;
    record->end_tick = (active_before == 0u) ? request->logical_tick : 0u;
    record->active_at_begin = active_before;
    record->peak_handles = m->peak_handles;
    record->residual_after = active_before;
    record->gate_closed_first = 1u;
    m->stats.drains_started += 1u;
    m->last_drain_id = request->drain_id;
    m->last_drain_result = record->result;

    for (i = 0u; i < m->handle_count; ++i) {
        if (m->handles[i].state == DR_HANDLE_ACTIVE)
            m->handles[i].drain_id = request->drain_id;
    }

    if (active_before > 0u) {
        m->drain_active = 1u;
        m->active_drain_id = request->drain_id;
    } else {
        m->drain_active = 0u;
        m->active_drain_id = 0u;
    }
    log_event(m, DR_OP_DRAIN_BEGIN, DR_OK, (uint32_t)record->result,
              request->drain_id, request->caller_thread, &request->origin,
              request->scope_instance_id, request->scope_generation,
              0u, request->drain_id, 1u, active_before, 0u,
              request->logical_tick);

    if (active_before == 0u)
        finalize_drain(m, record, DR_DRAINED, request->logical_tick,
                       active_before);
    return DR_OK;
}

DrStatus dr_cancel_drain(DrManager *m, uint64_t drain_id,
                         uint64_t caller_thread, uint64_t logical_tick)
{
    DrDrainRecord *record;
    uint32_t active_before;
    uint32_t i;

    if (m == NULL)
        return DR_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return DR_ERR_NOT_INITIALIZED;
    if (drain_id == 0u || caller_thread == 0u)
        return DR_ERR_BAD_PARAMS;
    if (logical_tick < m->logical_tick)
        return DR_ERR_TICK_REGRESSION;
    if (caller_thread != m->owner_thread)
        return DR_ERR_WRONG_THREAD;
    if (m->exited != 0u)
        return DR_ERR_EXITED;
    if (m->drain_active == 0u || m->active_drain_id != drain_id)
        return DR_ERR_NO_DRAIN;

    record = find_drain_mut(m, drain_id);
    if (record == NULL)
        return DR_ERR_NO_DRAIN;
    m->logical_tick = logical_tick;
    active_before = m->active_count;
    for (i = 0u; i < m->handle_count; ++i) {
        DrHandle *handle = &m->handles[i];
        if (handle->state == DR_HANDLE_ACTIVE) {
            handle->state = DR_HANDLE_CANCELLED;
            handle->release_tick = logical_tick;
            handle->result_code = DR_RESULT_CANCELLED;
            m->next_release_seq += 1u;
            handle->release_seq = m->next_release_seq;
            m->active_count -= 1u;
            m->stats.explicit_cancel_handles += 1u;
            record->cancelled_count += 1u;
        }
    }
    finalize_drain(m, record, DR_DRAIN_CANCELLED, logical_tick,
                   active_before);
    return DR_OK;
}

DrStatus dr_tick(DrManager *m, uint64_t logical_tick)
{
    DrDrainRecord *record;
    uint32_t active_before;
    uint32_t i;

    if (m == NULL)
        return DR_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return DR_ERR_NOT_INITIALIZED;
    if (logical_tick < m->logical_tick)
        return DR_ERR_TICK_REGRESSION;
    m->logical_tick = logical_tick;

    if (m->drain_active != 0u) {
        record = find_drain_mut(m, m->active_drain_id);
        if (record != NULL && record->deadline_tick != 0u &&
            logical_tick >= record->deadline_tick) {
            active_before = m->active_count;
            for (i = 0u; i < m->handle_count; ++i) {
                DrHandle *handle = &m->handles[i];
                if (handle->state == DR_HANDLE_ACTIVE) {
                    handle->state = DR_HANDLE_TIMED_OUT;
                    handle->release_tick = logical_tick;
                    handle->result_code = DR_RESULT_TIMED_OUT;
                    m->next_release_seq += 1u;
                    handle->release_seq = m->next_release_seq;
                    m->active_count -= 1u;
                    m->stats.timeout_handles += 1u;
                    record->timed_out_count += 1u;
                }
            }
            finalize_drain(m, record, DR_DRAIN_TIMED_OUT, logical_tick,
                           active_before);
        }
    }
    return DR_OK;
}

DrStatus dr_finish_exit(DrManager *m, const DrExitRequest *request)
{
    DrExitRecord *exit_record;
    uint32_t active_before;

    if (m == NULL || request == NULL)
        return DR_ERR_NULL_ARGUMENT;
    if (m->initialized == 0u)
        return DR_ERR_NOT_INITIALIZED;
    if (request->exit_id == 0u || request->caller_thread == 0u)
        return DR_ERR_BAD_PARAMS;
    if (!origin_is_valid(&request->origin))
        return DR_ERR_BAD_ORIGIN;
    if (request->logical_tick < m->logical_tick)
        return DR_ERR_TICK_REGRESSION;
    if (request->caller_thread != m->owner_thread)
        return DR_ERR_WRONG_THREAD;
    if (m->exited != 0u)
        return DR_ERR_ALREADY_EXITED;
    if (m->drain_active != 0u)
        return DR_ERR_DRAIN_PENDING;
    if (m->gate_open != 0u)
        return DR_ERR_DRAIN_REQUIRED;
    active_before = m->active_count;
    if (m->active_count != 0u) {
        m->stats.exit_residual_rejects += 1u;
        log_event(m, DR_OP_FINISH_EXIT, DR_ERR_RESIDUAL_HANDLES,
                  (uint32_t)DR_ERR_RESIDUAL_HANDLES, request->exit_id,
                  request->caller_thread, &request->origin,
                  m->current_instance_id, m->current_generation, 0u,
                  m->last_drain_id, 0u, active_before, 0u,
                  request->logical_tick);
        return DR_ERR_RESIDUAL_HANDLES;
    }

    m->logical_tick = request->logical_tick;
    exit_record = &m->exit_record;
    memset(exit_record, 0, sizeof(*exit_record));
    exit_record->exit_id = request->exit_id;
    exit_record->caller_thread = request->caller_thread;
    exit_record->origin = request->origin;
    exit_record->logical_tick = request->logical_tick;
    exit_record->last_drain_id = m->last_drain_id;
    exit_record->last_drain_result = m->last_drain_result;
    exit_record->residual_handles = m->active_count;
    exit_record->peak_handles = m->peak_handles;
    exit_record->total_handles_acquired = m->handle_count;
    exit_record->completed_total = m->stats.completions;
    exit_record->cancelled_total = m->stats.explicit_cancel_handles;
    exit_record->timed_out_total = m->stats.timeout_handles;
    exit_record->late_discarded_total = m->late_discarded_total;
    exit_record->visible_outputs = m->visible_outputs;
    exit_record->state_writes = 1u;
    m->exited = 1u;
    m->gate_open = 0u;
    m->exit_count += 1u;
    m->stats.exits += 1u;
    log_event(m, DR_OP_FINISH_EXIT, DR_OK, (uint32_t)DR_OK,
              request->exit_id, request->caller_thread, &request->origin,
              m->current_instance_id, m->current_generation, 0u,
              m->last_drain_id, 1u, active_before, 0u,
              request->logical_tick);
    return DR_OK;
}

void dr_snapshot(const DrManager *m, DrSnapshot *out)
{
    if (out == NULL)
        return;
    memset(out, 0, sizeof(*out));
    if (m == NULL || m->initialized == 0u)
        return;
    out->current_instance_id = m->current_instance_id;
    out->current_generation = m->current_generation;
    out->selected_branch_id = m->selected_branch_id;
    out->active_drain_id = m->active_drain_id;
    out->last_drain_id = m->last_drain_id;
    out->logical_tick = m->logical_tick;
    out->last_drain_result = m->last_drain_result;
    out->active_handles = m->active_count;
    out->peak_handles = m->peak_handles;
    out->residual_handles = m->active_count;
    out->total_handles = m->handle_count;
    out->drain_active = m->drain_active;
    out->gate_open = m->gate_open;
    out->exited = m->exited;
    out->visible_outputs = m->visible_outputs;
    out->late_discarded_total = (uint32_t)m->late_discarded_total;
}

const DrHandle *dr_find_handle(const DrManager *m, uint64_t handle_id)
{
    if (m == NULL || m->initialized == 0u)
        return NULL;
    return find_handle_const(m, handle_id);
}

const DrDrainRecord *dr_find_drain(const DrManager *m, uint64_t drain_id)
{
    if (m == NULL || m->initialized == 0u)
        return NULL;
    return find_drain_const(m, drain_id);
}

const DrEvent *dr_event_at(const DrManager *m, uint32_t index)
{
    if (m == NULL || m->initialized == 0u || index >= m->event_count)
        return NULL;
    if ((m->event_count - index) > DR_MAX_EVENTS)
        return NULL;
    return &m->events[index % DR_MAX_EVENTS];
}

const DrEvent *dr_last_event(const DrManager *m)
{
    uint32_t index;

    if (m == NULL || m->initialized == 0u || m->event_count == 0u)
        return NULL;
    index = m->event_count - 1u;
    return &m->events[index % DR_MAX_EVENTS];
}

const DrEvent *dr_find_event(const DrManager *m, uint64_t action_id)
{
    uint32_t available;
    uint32_t n;

    if (m == NULL || m->initialized == 0u)
        return NULL;
    available = m->event_count < DR_MAX_EVENTS
                    ? m->event_count
                    : DR_MAX_EVENTS;
    for (n = 0u; n < available; ++n) {
        uint32_t index = (m->event_count - 1u - n) % DR_MAX_EVENTS;
        if (m->events[index].action_id == action_id)
            return &m->events[index];
    }
    return NULL;
}

int dr_last_exit(const DrManager *m, DrExitRecord *out)
{
    if (out != NULL)
        memset(out, 0, sizeof(*out));
    if (m == NULL || out == NULL || m->initialized == 0u ||
        m->exit_count == 0u)
        return 0;
    *out = m->exit_record;
    return 1;
}

const DrStats *dr_stats(const DrManager *m)
{
    if (m == NULL || m->initialized == 0u)
        return NULL;
    return &m->stats;
}
