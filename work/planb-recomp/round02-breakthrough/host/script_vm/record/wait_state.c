#include "wait_state.h"

#include <string.h>

static WsgInstanceState *find_instance_mut(WsgManager *manager,
                                           uint64_t instance_id)
{
    uint32_t i;
    for (i = 0u; i < manager->instance_count; ++i) {
        if (manager->instances[i].bound != 0u &&
            manager->instances[i].instance_id == instance_id)
            return &manager->instances[i];
    }
    return NULL;
}

static const WsgInstanceState *find_instance_const(const WsgManager *manager,
                                                   uint64_t instance_id)
{
    uint32_t i;
    for (i = 0u; i < manager->instance_count; ++i) {
        if (manager->instances[i].bound != 0u &&
            manager->instances[i].instance_id == instance_id)
            return &manager->instances[i];
    }
    return NULL;
}

static int origin_is_valid(const BcrOrigin *origin)
{
    return origin->script_id != 0u && origin->script_version != 0u &&
           origin->statement_no != 0u;
}

static WsgError validate_wait_spec(const WsgWaitSpec *spec)
{
    if (spec->instance_id == 0u)
        return WSG_ERR_BAD_INSTANCE;
    if (spec->generation == 0u)
        return WSG_ERR_BAD_GENERATION;
    if (spec->caller_thread == 0u)
        return WSG_ERR_WRONG_THREAD;
    if (!origin_is_valid(&spec->origin))
        return WSG_ERR_BAD_ORIGIN;
    if (spec->reason_code == 0u || spec->resume_statement_no == 0u)
        return WSG_ERR_BAD_PARAMS;

    switch (spec->kind) {
    case WSG_WAIT_TIMER:
        if (spec->condition.id == 0u || spec->timeout_tick == 0u)
            return WSG_ERR_BAD_PARAMS;
        return WSG_OK;
    case WSG_WAIT_VOICE:
        if (spec->condition.id == 0u || spec->condition.aux_id == 0u)
            return WSG_ERR_BAD_PARAMS;
        return WSG_OK;
    case WSG_WAIT_ANIMATION:
        if (spec->condition.id == 0u)
            return WSG_ERR_BAD_PARAMS;
        return WSG_OK;
    case WSG_WAIT_INPUT:
        if (spec->condition.mask == 0u)
            return WSG_ERR_BAD_PARAMS;
        return WSG_OK;
    case WSG_WAIT_RESOURCE:
        if (spec->condition.id == 0u)
            return WSG_ERR_BAD_PARAMS;
        return WSG_OK;
    default:
        return WSG_ERR_BAD_KIND;
    }
}

static WsgError validate_event_shape(const WsgEvent *event)
{
    if (event->instance_id == 0u)
        return WSG_ERR_BAD_INSTANCE;
    if (event->generation == 0u)
        return WSG_ERR_BAD_GENERATION;
    if (event->caller_thread == 0u)
        return WSG_ERR_WRONG_THREAD;
    if (event->event_id == 0u)
        return WSG_ERR_BAD_PARAMS;

    switch (event->kind) {
    case WSG_WAIT_TIMER:
        if (event->payload_id == 0u)
            return WSG_ERR_BAD_PARAMS;
        return WSG_OK;
    case WSG_WAIT_VOICE:
        if (event->payload_id == 0u || event->payload_aux == 0u)
            return WSG_ERR_BAD_PARAMS;
        return WSG_OK;
    case WSG_WAIT_ANIMATION:
        if (event->payload_id == 0u)
            return WSG_ERR_BAD_PARAMS;
        return WSG_OK;
    case WSG_WAIT_INPUT:
        if (event->payload_mask == 0u)
            return WSG_ERR_BAD_PARAMS;
        return WSG_OK;
    case WSG_WAIT_RESOURCE:
        if (event->payload_id == 0u)
            return WSG_ERR_BAD_PARAMS;
        return WSG_OK;
    default:
        return WSG_ERR_BAD_KIND;
    }
}

static int event_matches_spec(const WsgWaitSpec *spec, const WsgEvent *event)
{
    if (event->kind != spec->kind)
        return 0;
    switch (spec->kind) {
    case WSG_WAIT_TIMER:
        return event->payload_id == (uint64_t)spec->condition.id;
    case WSG_WAIT_VOICE:
        return event->payload_id == (uint64_t)spec->condition.id &&
               event->payload_aux == (uint64_t)spec->condition.aux_id;
    case WSG_WAIT_ANIMATION:
        return event->payload_id == (uint64_t)spec->condition.id &&
               event->payload_aux == (uint64_t)spec->condition.aux_id;
    case WSG_WAIT_INPUT:
        return (event->payload_mask & spec->condition.mask) != 0u;
    case WSG_WAIT_RESOURCE:
        if (event->payload_id != (uint64_t)spec->condition.id)
            return 0;
        return spec->condition.aux_id == 0u ||
               event->payload_aux == (uint64_t)spec->condition.aux_id;
    default:
        return 0;
    }
}

static int is_duplicate_event(const WsgInstanceState *instance,
                              const WsgEvent *event)
{
    uint32_t i;
    for (i = 0u; i < instance->seen_count; ++i) {
        if (instance->seen[i].kind == (uint64_t)event->kind &&
            instance->seen[i].event_id == event->event_id)
            return 1;
    }
    return 0;
}

static void remember_event(WsgInstanceState *instance, const WsgEvent *event)
{
    WsgSeenEvent *slot = &instance->seen[instance->seen_next];
    slot->kind = (uint64_t)event->kind;
    slot->event_id = event->event_id;
    if (instance->seen_count < WSG_MAX_SEEN_EVENTS)
        instance->seen_count += 1u;
    instance->seen_next = (instance->seen_next + 1u) % WSG_MAX_SEEN_EVENTS;
}

static void remove_wait_at(WsgInstanceState *instance, uint32_t index)
{
    uint32_t i;
    for (i = index; i + 1u < instance->wait_count; ++i)
        instance->waits[i] = instance->waits[i + 1u];
    instance->wait_count -= 1u;
    memset(&instance->waits[instance->wait_count], 0,
           sizeof(instance->waits[instance->wait_count]));
}

static void remove_early_at(WsgInstanceState *instance, uint32_t index)
{
    uint32_t i;
    for (i = index; i + 1u < instance->early_count; ++i)
        instance->early[i] = instance->early[i + 1u];
    instance->early_count -= 1u;
    memset(&instance->early[instance->early_count], 0,
           sizeof(instance->early[instance->early_count]));
}

static int append_release(WsgManager *manager, const WsgWaitSpec *spec,
                          uint64_t wait_id, WsgOutcome trigger)
{
    WsgRelease *release;
    if (spec->kind != WSG_WAIT_RESOURCE)
        return 0;
    if (manager->release_count >= WSG_MAX_RELEASES)
        return 0;
    release = &manager->releases[manager->release_count];
    memset(release, 0, sizeof(*release));
    manager->next_release_seq += 1u;
    release->release_seq = manager->next_release_seq;
    release->instance_id = spec->instance_id;
    release->generation = spec->generation;
    release->wait_id = wait_id;
    release->resource_id = spec->condition.id;
    release->trigger = trigger;
    manager->release_count += 1u;
    manager->stats.releases += 1u;
    return 1;
}

static void append_wake(WsgManager *manager, const WsgWaitSpec *spec,
                        uint64_t wait_id, uint64_t event_id,
                        WsgOutcome outcome, uint64_t completion_tick,
                        uint32_t cancel_reason, uint32_t active_before,
                        uint32_t active_after, uint32_t resource_released)
{
    WsgWake *wake = &manager->wakes[manager->wake_count];
    memset(wake, 0, sizeof(*wake));
    manager->next_wake_seq += 1u;
    wake->wake_seq = manager->next_wake_seq;
    wake->instance_id = spec->instance_id;
    wake->generation = spec->generation;
    wake->wait_id = wait_id;
    wake->event_id = event_id;
    wake->caller_thread = spec->caller_thread;
    wake->kind = spec->kind;
    wake->reason_code = spec->reason_code;
    wake->condition = spec->condition;
    wake->origin = spec->origin;
    wake->resume_statement_no = spec->resume_statement_no;
    wake->resume_offset = spec->resume_offset;
    wake->outcome = outcome;
    wake->completion_tick = completion_tick;
    wake->cancel_reason = cancel_reason;
    wake->active_before = active_before;
    wake->active_after = active_after;
    wake->resource_released = resource_released;
    manager->wake_count += 1u;
    manager->stats.wakes += 1u;
}

static int find_matching_armed(const WsgInstanceState *instance,
                               const WsgEvent *event, uint32_t *index_out)
{
    uint32_t i;
    for (i = 0u; i < instance->wait_count; ++i) {
        if (event_matches_spec(&instance->waits[i].spec, event)) {
            *index_out = i;
            return 1;
        }
    }
    return 0;
}

static int find_matching_early(const WsgInstanceState *instance,
                               const WsgWaitSpec *spec, uint32_t *index_out)
{
    uint32_t i;
    for (i = 0u; i < instance->early_count; ++i) {
        if (event_matches_spec(spec, &instance->early[i])) {
            *index_out = i;
            return 1;
        }
    }
    return 0;
}

static uint64_t count_due_wakes(const WsgManager *manager, uint64_t limit,
                                int strict)
{
    uint64_t total = 0u;
    uint32_t i;
    uint32_t j;
    for (i = 0u; i < manager->instance_count; ++i) {
        const WsgInstanceState *instance = &manager->instances[i];
        if (instance->bound == 0u)
            continue;
        for (j = 0u; j < instance->wait_count; ++j) {
            uint64_t deadline = instance->waits[j].spec.timeout_tick;
            if (deadline == 0u)
                continue;
            if ((strict != 0 && deadline < limit) ||
                (strict == 0 && deadline <= limit))
                total += 1u;
        }
    }
    return total;
}

static uint64_t count_due_releases(const WsgManager *manager, uint64_t limit,
                                   int strict)
{
    uint64_t total = 0u;
    uint32_t i;
    uint32_t j;
    for (i = 0u; i < manager->instance_count; ++i) {
        const WsgInstanceState *instance = &manager->instances[i];
        if (instance->bound == 0u)
            continue;
        for (j = 0u; j < instance->wait_count; ++j) {
            uint64_t deadline = instance->waits[j].spec.timeout_tick;
            if (deadline == 0u ||
                instance->waits[j].spec.kind != WSG_WAIT_RESOURCE)
                continue;
            if ((strict != 0 && deadline < limit) ||
                (strict == 0 && deadline <= limit))
                total += 1u;
        }
    }
    return total;
}

static int find_earliest_due(const WsgManager *manager, uint64_t limit,
                             int strict, uint32_t *instance_out,
                             uint32_t *wait_out)
{
    int found = 0;
    uint64_t best_deadline = 0u;
    uint32_t best_instance = 0u;
    uint32_t best_wait = 0u;
    uint32_t i;
    uint32_t j;
    for (i = 0u; i < manager->instance_count; ++i) {
        const WsgInstanceState *instance = &manager->instances[i];
        if (instance->bound == 0u)
            continue;
        for (j = 0u; j < instance->wait_count; ++j) {
            uint64_t deadline = instance->waits[j].spec.timeout_tick;
            int due;
            if (deadline == 0u)
                continue;
            due = strict != 0 ? deadline < limit : deadline <= limit;
            if (!due)
                continue;
            if (!found || deadline < best_deadline ||
                (deadline == best_deadline &&
                 (i < best_instance ||
                  (i == best_instance && j < best_wait)))) {
                found = 1;
                best_deadline = deadline;
                best_instance = i;
                best_wait = j;
            }
        }
    }
    if (!found)
        return 0;
    *instance_out = best_instance;
    *wait_out = best_wait;
    return 1;
}

static WsgError expire_due(WsgManager *manager, uint64_t limit, int strict,
                           uint32_t *expired_out)
{
    uint64_t due = count_due_wakes(manager, limit, strict);
    uint64_t due_releases = count_due_releases(manager, limit, strict);
    uint32_t expired = 0u;
    uint32_t instance_index;
    uint32_t wait_index;

    if (expired_out != NULL)
        *expired_out = 0u;
    if ((uint64_t)manager->wake_count + due > (uint64_t)WSG_MAX_WAKES)
        return WSG_ERR_FULL;
    if ((uint64_t)manager->release_count + due_releases >
        (uint64_t)WSG_MAX_RELEASES)
        return WSG_ERR_FULL;

    while (find_earliest_due(manager, limit, strict, &instance_index,
                             &wait_index) != 0) {
        WsgInstanceState *instance = &manager->instances[instance_index];
        WsgWaitEntry entry = instance->waits[wait_index];
        uint32_t before = instance->wait_count;
        uint32_t released;
        remove_wait_at(instance, wait_index);
        released = (uint32_t)append_release(manager, &entry.spec,
                                            entry.wait_id,
                                            WSG_OUTCOME_TIMEOUT);
        append_wake(manager, &entry.spec, entry.wait_id, 0u,
                    WSG_OUTCOME_TIMEOUT, entry.spec.timeout_tick, 0u, before,
                    instance->wait_count, released);
        manager->stats.timeouts += 1u;
        expired += 1u;
    }
    if (expired_out != NULL)
        *expired_out = expired;
    return WSG_OK;
}

WsgError wsg_init(WsgManager *manager, uint64_t owner_thread)
{
    if (manager == NULL)
        return WSG_ERR_NULL_ARGUMENT;
    if (owner_thread == 0u)
        return WSG_ERR_WRONG_THREAD;
    memset(manager, 0, sizeof(*manager));
    manager->owner_thread = owner_thread;
    manager->initialized = 1u;
    return WSG_OK;
}

WsgError wsg_bind_instance(WsgManager *manager, uint64_t instance_id,
                           uint64_t generation, uint64_t thread_id)
{
    WsgInstanceState *instance;
    if (manager == NULL)
        return WSG_ERR_NULL_ARGUMENT;
    if (manager->initialized == 0u)
        return WSG_ERR_NOT_INITIALIZED;
    if (instance_id == 0u)
        return WSG_ERR_BAD_INSTANCE;
    if (generation == 0u)
        return WSG_ERR_BAD_GENERATION;
    if (thread_id == 0u || thread_id != manager->owner_thread)
        return WSG_ERR_WRONG_THREAD;
    if (find_instance_const(manager, instance_id) != NULL)
        return WSG_ERR_INSTANCE_EXISTS;
    if (manager->instance_count >= WSG_MAX_INSTANCES)
        return WSG_ERR_FULL;

    instance = &manager->instances[manager->instance_count];
    manager->instance_count += 1u;
    memset(instance, 0, sizeof(*instance));
    instance->bound = 1u;
    instance->instance_id = instance_id;
    instance->generation = generation;
    return WSG_OK;
}

WsgError wsg_replace_generation(WsgManager *manager, uint64_t instance_id,
                                uint64_t expected_generation,
                                uint64_t new_generation, uint64_t thread_id)
{
    WsgInstanceState *instance;
    uint32_t i;
    uint32_t resource_waits = 0u;

    if (manager == NULL)
        return WSG_ERR_NULL_ARGUMENT;
    if (manager->initialized == 0u)
        return WSG_ERR_NOT_INITIALIZED;
    if (instance_id == 0u)
        return WSG_ERR_BAD_INSTANCE;
    if (expected_generation == 0u || new_generation == 0u)
        return WSG_ERR_BAD_GENERATION;
    if (thread_id == 0u || thread_id != manager->owner_thread)
        return WSG_ERR_WRONG_THREAD;

    instance = find_instance_mut(manager, instance_id);
    if (instance == NULL)
        return WSG_ERR_UNKNOWN_INSTANCE;
    if (expected_generation != instance->generation)
        return WSG_ERR_GENERATION_CONFLICT;
    if (new_generation <= instance->generation)
        return WSG_ERR_BAD_GENERATION;

    for (i = 0u; i < instance->wait_count; ++i) {
        if (instance->waits[i].spec.kind == WSG_WAIT_RESOURCE)
            resource_waits += 1u;
    }
    if ((uint64_t)manager->wake_count + instance->wait_count >
        (uint64_t)WSG_MAX_WAKES)
        return WSG_ERR_FULL;
    if ((uint64_t)manager->release_count + resource_waits >
        (uint64_t)WSG_MAX_RELEASES)
        return WSG_ERR_FULL;

    while (instance->wait_count > 0u) {
        WsgWaitEntry entry = instance->waits[0];
        uint32_t before = instance->wait_count;
        uint32_t released;
        remove_wait_at(instance, 0u);
        released = (uint32_t)append_release(manager, &entry.spec,
                                            entry.wait_id,
                                            WSG_OUTCOME_ABANDONED);
        append_wake(manager, &entry.spec, entry.wait_id, 0u,
                    WSG_OUTCOME_ABANDONED, manager->logical_tick, 0u, before,
                    instance->wait_count, released);
        manager->stats.abandoned += 1u;
    }
    manager->stats.early_dropped += instance->early_count;
    instance->early_count = 0u;
    memset(instance->early, 0, sizeof(instance->early));
    instance->seen_count = 0u;
    instance->seen_next = 0u;
    memset(instance->seen, 0, sizeof(instance->seen));
    instance->next_wait_id = 0u;
    instance->generation = new_generation;
    manager->stats.generations_replaced += 1u;
    return WSG_OK;
}

WsgError wsg_arm(WsgManager *manager, const WsgWaitSpec *spec,
                 uint64_t *wait_id_out)
{
    WsgInstanceState *instance;
    WsgError error;
    uint32_t early_index = 0u;
    uint64_t new_wait_id;

    if (wait_id_out != NULL)
        *wait_id_out = WSG_NO_WAIT_ID;
    if (manager == NULL || spec == NULL)
        return WSG_ERR_NULL_ARGUMENT;
    if (manager->initialized == 0u)
        return WSG_ERR_NOT_INITIALIZED;
    manager->stats.arm_attempts += 1u;

    error = validate_wait_spec(spec);
    if (error != WSG_OK) {
        manager->stats.arm_rejects += 1u;
        return error;
    }
    if (spec->caller_thread != manager->owner_thread) {
        manager->stats.arm_rejects += 1u;
        return WSG_ERR_WRONG_THREAD;
    }

    instance = find_instance_mut(manager, spec->instance_id);
    if (instance == NULL) {
        manager->stats.arm_rejects += 1u;
        return WSG_ERR_UNKNOWN_INSTANCE;
    }
    if (spec->generation < instance->generation) {
        manager->stats.stale_attempts += 1u;
        manager->stats.arm_rejects += 1u;
        return WSG_ERR_STALE_GENERATION;
    }
    if (spec->generation > instance->generation) {
        manager->stats.arm_rejects += 1u;
        return WSG_ERR_FUTURE_GENERATION;
    }
    if (manager->wake_count >= WSG_MAX_WAKES) {
        manager->stats.arm_rejects += 1u;
        return WSG_ERR_FULL;
    }
    if (spec->kind == WSG_WAIT_RESOURCE &&
        manager->release_count >= WSG_MAX_RELEASES) {
        manager->stats.arm_rejects += 1u;
        return WSG_ERR_FULL;
    }

    new_wait_id = instance->next_wait_id + 1u;

    if (find_matching_early(instance, spec, &early_index) != 0) {
        WsgEvent event = instance->early[early_index];
        uint32_t active = instance->wait_count;
        uint32_t released;
        remove_early_at(instance, early_index);
        instance->next_wait_id = new_wait_id;
        released = (uint32_t)append_release(manager, spec, new_wait_id,
                                            WSG_OUTCOME_EVENT_EARLY);
        append_wake(manager, spec, new_wait_id, event.event_id,
                    WSG_OUTCOME_EVENT_EARLY, event.logical_tick, 0u, active,
                    active, released);
        manager->stats.arms_immediate += 1u;
        manager->stats.events_early_consumed += 1u;
        if (wait_id_out != NULL)
            *wait_id_out = new_wait_id;
        return WSG_OK;
    }

    if (spec->timeout_tick != 0u &&
        spec->timeout_tick <= manager->logical_tick) {
        uint32_t active = instance->wait_count;
        uint32_t released;
        instance->next_wait_id = new_wait_id;
        released = (uint32_t)append_release(manager, spec, new_wait_id,
                                            WSG_OUTCOME_TIMEOUT);
        append_wake(manager, spec, new_wait_id, 0u, WSG_OUTCOME_TIMEOUT,
                    spec->timeout_tick, 0u, active, active, released);
        manager->stats.arms_immediate += 1u;
        manager->stats.timeouts += 1u;
        if (wait_id_out != NULL)
            *wait_id_out = new_wait_id;
        return WSG_OK;
    }

    if (instance->wait_count >= WSG_MAX_ACTIVE_WAITS) {
        manager->stats.arm_rejects += 1u;
        return WSG_ERR_FULL;
    }
    instance->waits[instance->wait_count].wait_id = new_wait_id;
    instance->waits[instance->wait_count].spec = *spec;
    instance->wait_count += 1u;
    instance->next_wait_id = new_wait_id;
    manager->stats.arms_armed += 1u;
    if (wait_id_out != NULL)
        *wait_id_out = new_wait_id;
    return WSG_OK;
}

WsgError wsg_deliver_event(WsgManager *manager, const WsgEvent *event,
                           WsgDeliverResult *result)
{
    WsgInstanceState *instance;
    WsgError error;
    uint32_t match_index = 0u;
    uint64_t due;
    uint64_t due_releases;
    uint32_t expired = 0u;

    if (result != NULL) {
        memset(result, 0, sizeof(*result));
        result->event_id = event != NULL ? event->event_id : 0u;
    }
    if (manager == NULL || event == NULL)
        return WSG_ERR_NULL_ARGUMENT;
    if (manager->initialized == 0u)
        return WSG_ERR_NOT_INITIALIZED;
    manager->stats.events += 1u;

    error = validate_event_shape(event);
    if (error != WSG_OK)
        return error;
    if (event->caller_thread != manager->owner_thread)
        return WSG_ERR_WRONG_THREAD;

    instance = find_instance_mut(manager, event->instance_id);
    if (instance == NULL)
        return WSG_ERR_UNKNOWN_INSTANCE;
    if (event->generation < instance->generation) {
        manager->stats.stale_events += 1u;
        if (result != NULL) {
            result->disposition = WSG_DELIVER_STALE_IGNORED;
            result->zero_state_writes = 1u;
        }
        return WSG_ERR_STALE_GENERATION;
    }
    if (event->generation > instance->generation) {
        manager->stats.future_events += 1u;
        return WSG_ERR_FUTURE_GENERATION;
    }
    if (event->logical_tick < manager->logical_tick)
        return WSG_ERR_BAD_TICK;

    if (is_duplicate_event(instance, event) != 0) {
        manager->stats.duplicate_events += 1u;
        if (result != NULL) {
            result->disposition = WSG_DELIVER_DUPLICATE_IGNORED;
            result->zero_state_writes = 1u;
        }
        return WSG_OK;
    }

    if (find_matching_armed(instance, event, &match_index) == 0 &&
        instance->early_count >= WSG_MAX_EARLY_EVENTS)
        return WSG_ERR_FULL;

    due = count_due_wakes(manager, event->logical_tick, 1);
    due_releases = count_due_releases(manager, event->logical_tick, 1);
    if ((uint64_t)manager->wake_count + due + 1u >
        (uint64_t)WSG_MAX_WAKES)
        return WSG_ERR_FULL;
    if ((uint64_t)manager->release_count + due_releases + 1u >
        (uint64_t)WSG_MAX_RELEASES)
        return WSG_ERR_FULL;

    error = expire_due(manager, event->logical_tick, 1, &expired);
    if (error != WSG_OK)
        return error;
    manager->logical_tick = event->logical_tick;
    remember_event(instance, event);

    if (find_matching_armed(instance, event, &match_index) != 0) {
        WsgWaitEntry entry = instance->waits[match_index];
        uint32_t before = instance->wait_count;
        uint32_t released;
        remove_wait_at(instance, match_index);
        released = (uint32_t)append_release(manager, &entry.spec,
                                            entry.wait_id,
                                            WSG_OUTCOME_EVENT);
        append_wake(manager, &entry.spec, entry.wait_id, event->event_id,
                    WSG_OUTCOME_EVENT, event->logical_tick, 0u, before,
                    instance->wait_count, released);
        manager->stats.events_matched += 1u;
        if (result != NULL) {
            result->disposition = WSG_DELIVER_MATCHED;
            result->wait_id = entry.wait_id;
            result->wake_appended = 1u;
        }
        return WSG_OK;
    }

    instance->early[instance->early_count] = *event;
    instance->early_count += 1u;
    manager->stats.events_buffered_early += 1u;
    if (result != NULL) {
        result->disposition = WSG_DELIVER_EARLY_BUFFERED;
        result->zero_state_writes = 0u;
        result->wake_appended = 0u;
        result->wait_id = 0u;
    }
    return WSG_OK;
}

WsgError wsg_advance_time(WsgManager *manager, uint64_t new_tick,
                          uint32_t *expired_out)
{
    WsgError error;
    if (expired_out != NULL)
        *expired_out = 0u;
    if (manager == NULL)
        return WSG_ERR_NULL_ARGUMENT;
    if (manager->initialized == 0u)
        return WSG_ERR_NOT_INITIALIZED;
    if (new_tick < manager->logical_tick)
        return WSG_ERR_BAD_TICK;
    error = expire_due(manager, new_tick, 0, expired_out);
    if (error != WSG_OK)
        return error;
    manager->logical_tick = new_tick;
    manager->stats.ticks_advanced += 1u;
    return WSG_OK;
}

WsgError wsg_cancel_wait(WsgManager *manager, uint64_t instance_id,
                         uint64_t generation, uint64_t wait_id,
                         uint64_t caller_thread, uint32_t cancel_reason)
{
    WsgInstanceState *instance;
    WsgWaitEntry entry;
    uint32_t index;
    uint32_t found_index = 0u;
    uint32_t before;
    uint32_t released;

    if (manager == NULL)
        return WSG_ERR_NULL_ARGUMENT;
    if (manager->initialized == 0u)
        return WSG_ERR_NOT_INITIALIZED;
    if (instance_id == 0u)
        return WSG_ERR_BAD_INSTANCE;
    if (generation == 0u)
        return WSG_ERR_BAD_GENERATION;
    if (wait_id == 0u || cancel_reason == 0u)
        return WSG_ERR_BAD_PARAMS;
    if (caller_thread == 0u || caller_thread != manager->owner_thread)
        return WSG_ERR_WRONG_THREAD;

    instance = find_instance_mut(manager, instance_id);
    if (instance == NULL)
        return WSG_ERR_UNKNOWN_INSTANCE;
    if (generation < instance->generation) {
        manager->stats.stale_attempts += 1u;
        return WSG_ERR_STALE_GENERATION;
    }
    if (generation > instance->generation)
        return WSG_ERR_FUTURE_GENERATION;

    for (index = 0u; index < instance->wait_count; ++index) {
        if (instance->waits[index].wait_id == wait_id) {
            found_index = index;
            break;
        }
    }
    if (index == instance->wait_count) {
        manager->stats.cancel_misses += 1u;
        return WSG_ERR_NOT_FOUND;
    }
    if (manager->wake_count >= WSG_MAX_WAKES)
        return WSG_ERR_FULL;
    entry = instance->waits[found_index];
    if (entry.spec.kind == WSG_WAIT_RESOURCE &&
        manager->release_count >= WSG_MAX_RELEASES)
        return WSG_ERR_FULL;

    before = instance->wait_count;
    remove_wait_at(instance, found_index);
    released = (uint32_t)append_release(manager, &entry.spec, entry.wait_id,
                                        WSG_OUTCOME_CANCELLED);
    append_wake(manager, &entry.spec, entry.wait_id, 0u,
                WSG_OUTCOME_CANCELLED, manager->logical_tick, cancel_reason,
                before, instance->wait_count, released);
    manager->stats.cancels += 1u;
    return WSG_OK;
}

WsgError wsg_next_wake(WsgManager *manager, WsgWake *out)
{
    if (manager == NULL || out == NULL)
        return WSG_ERR_NULL_ARGUMENT;
    if (manager->initialized == 0u)
        return WSG_ERR_NOT_INITIALIZED;
    if (manager->wake_drained >= manager->wake_count) {
        manager->stats.drain_empty += 1u;
        return WSG_ERR_NOT_FOUND;
    }
    *out = manager->wakes[manager->wake_drained];
    manager->wake_drained += 1u;
    manager->stats.wake_drains += 1u;
    return WSG_OK;
}

const WsgWake *wsg_wake_at(const WsgManager *manager, uint32_t index)
{
    if (manager == NULL || index >= manager->wake_count)
        return NULL;
    return &manager->wakes[index];
}

const WsgRelease *wsg_release_at(const WsgManager *manager, uint32_t index)
{
    if (manager == NULL || index >= manager->release_count)
        return NULL;
    return &manager->releases[index];
}

const WsgInstanceState *wsg_instance_at(const WsgManager *manager,
                                        uint32_t index)
{
    if (manager == NULL || index >= manager->instance_count)
        return NULL;
    return &manager->instances[index];
}

const WsgInstanceState *wsg_find_instance(const WsgManager *manager,
                                          uint64_t instance_id)
{
    if (manager == NULL)
        return NULL;
    return find_instance_const(manager, instance_id);
}

const WsgStats *wsg_stats(const WsgManager *manager)
{
    if (manager == NULL)
        return NULL;
    return &manager->stats;
}

WsgSnapshot wsg_snapshot(const WsgManager *manager)
{
    WsgSnapshot snapshot;
    uint32_t i;
    memset(&snapshot, 0, sizeof(snapshot));
    if (manager == NULL)
        return snapshot;
    snapshot.logical_tick = manager->logical_tick;
    snapshot.next_wake_seq = manager->next_wake_seq;
    snapshot.instance_count = manager->instance_count;
    for (i = 0u; i < manager->instance_count; ++i) {
        if (manager->instances[i].bound == 0u)
            continue;
        snapshot.active_wait_total += manager->instances[i].wait_count;
        snapshot.early_event_total += manager->instances[i].early_count;
    }
    snapshot.wake_log_total = manager->wake_count;
    snapshot.wake_pending_total =
        manager->wake_count >= manager->wake_drained
            ? manager->wake_count - manager->wake_drained
            : 0u;
    snapshot.release_total = manager->release_count;
    return snapshot;
}

uint32_t wsg_active_wait_count(const WsgManager *manager,
                               uint64_t instance_id)
{
    const WsgInstanceState *instance = wsg_find_instance(manager, instance_id);
    if (instance == NULL)
        return 0u;
    return instance->wait_count;
}

uint32_t wsg_pending_wake_count(const WsgManager *manager)
{
    if (manager == NULL || manager->wake_count < manager->wake_drained)
        return 0u;
    return manager->wake_count - manager->wake_drained;
}

const char *wsg_error_name(WsgError error)
{
    switch (error) {
    case WSG_OK: return "WSG_OK";
    case WSG_ERR_NULL_ARGUMENT: return "WSG_ERR_NULL_ARGUMENT";
    case WSG_ERR_NOT_INITIALIZED: return "WSG_ERR_NOT_INITIALIZED";
    case WSG_ERR_BAD_INSTANCE: return "WSG_ERR_BAD_INSTANCE";
    case WSG_ERR_BAD_GENERATION: return "WSG_ERR_BAD_GENERATION";
    case WSG_ERR_UNKNOWN_INSTANCE: return "WSG_ERR_UNKNOWN_INSTANCE";
    case WSG_ERR_INSTANCE_EXISTS: return "WSG_ERR_INSTANCE_EXISTS";
    case WSG_ERR_GENERATION_CONFLICT: return "WSG_ERR_GENERATION_CONFLICT";
    case WSG_ERR_STALE_GENERATION: return "WSG_ERR_STALE_GENERATION";
    case WSG_ERR_FUTURE_GENERATION: return "WSG_ERR_FUTURE_GENERATION";
    case WSG_ERR_WRONG_THREAD: return "WSG_ERR_WRONG_THREAD";
    case WSG_ERR_BAD_KIND: return "WSG_ERR_BAD_KIND";
    case WSG_ERR_BAD_PARAMS: return "WSG_ERR_BAD_PARAMS";
    case WSG_ERR_BAD_ORIGIN: return "WSG_ERR_BAD_ORIGIN";
    case WSG_ERR_BAD_TICK: return "WSG_ERR_BAD_TICK";
    case WSG_ERR_FULL: return "WSG_ERR_FULL";
    case WSG_ERR_NOT_FOUND: return "WSG_ERR_NOT_FOUND";
    default: return "WSG_ERR_<unknown>";
    }
}

const char *wsg_kind_name(WsgWaitKind kind)
{
    switch (kind) {
    case WSG_WAIT_TIMER: return "TIMER";
    case WSG_WAIT_VOICE: return "VOICE";
    case WSG_WAIT_ANIMATION: return "ANIMATION";
    case WSG_WAIT_INPUT: return "INPUT";
    case WSG_WAIT_RESOURCE: return "RESOURCE";
    default: return "<invalid>";
    }
}

const char *wsg_outcome_name(WsgOutcome outcome)
{
    switch (outcome) {
    case WSG_OUTCOME_EVENT: return "EVENT";
    case WSG_OUTCOME_EVENT_EARLY: return "EVENT_EARLY";
    case WSG_OUTCOME_TIMEOUT: return "TIMEOUT";
    case WSG_OUTCOME_CANCELLED: return "CANCELLED";
    case WSG_OUTCOME_ABANDONED: return "ABANDONED";
    default: return "<invalid>";
    }
}
