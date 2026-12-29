#include <stdio.h>
#include <string.h>

#include "wait_state.h"

#define OWNER_THREAD ((uint64_t)7u)
#define OTHER_THREAD ((uint64_t)99u)

static const char *g_case_name = "";
static unsigned g_case_checks = 0u;
static unsigned g_total_checks = 0u;

static int expect_u32(uint32_t actual, uint32_t expected, const char *expr,
                      int line)
{
    ++g_case_checks;
    if (actual == expected)
        return 1;
    fprintf(stderr, "FAIL case=%s line=%d expr=%s actual=%u expected=%u\n",
            g_case_name, line, expr, (unsigned)actual, (unsigned)expected);
    return 0;
}

static int expect_u64(uint64_t actual, uint64_t expected, const char *expr,
                      int line)
{
    ++g_case_checks;
    if (actual == expected)
        return 1;
    fprintf(stderr,
            "FAIL case=%s line=%d expr=%s actual=%llu expected=%llu\n",
            g_case_name, line, expr, (unsigned long long)actual,
            (unsigned long long)expected);
    return 0;
}

#define CHECK(condition)                                                     \
    do {                                                                     \
        ++g_case_checks;                                                     \
        if (!(condition)) {                                                  \
            fprintf(stderr, "FAIL case=%s line=%d check=%s\n", g_case_name,  \
                    __LINE__, #condition);                                   \
            return 1;                                                        \
        }                                                                    \
    } while (0)

#define CHECK_U32(actual, expected)                                          \
    do {                                                                     \
        if (!expect_u32((uint32_t)(actual), (uint32_t)(expected), #actual,   \
                        __LINE__))                                           \
            return 1;                                                        \
    } while (0)

#define CHECK_U64(actual, expected)                                          \
    do {                                                                     \
        if (!expect_u64((uint64_t)(actual), (uint64_t)(expected), #actual,   \
                        __LINE__))                                           \
            return 1;                                                        \
    } while (0)

static BcrOrigin make_origin(uint32_t statement_no)
{
    BcrOrigin origin;
    memset(&origin, 0, sizeof(origin));
    origin.script_id = 11u;
    origin.script_version = 3u;
    origin.source_offset = statement_no * 10u;
    origin.converted_offset = statement_no * 8u;
    origin.statement_no = statement_no;
    return origin;
}

static WsgWaitSpec make_spec(uint64_t instance_id, uint64_t generation,
                             WsgWaitKind kind, uint32_t id, uint32_t aux_id,
                             uint64_t mask, uint32_t reason_code,
                             uint32_t resume_statement_no,
                             uint64_t timeout_tick)
{
    WsgWaitSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.instance_id = instance_id;
    spec.generation = generation;
    spec.caller_thread = OWNER_THREAD;
    spec.kind = kind;
    spec.reason_code = reason_code;
    spec.condition.id = id;
    spec.condition.aux_id = aux_id;
    spec.condition.mask = mask;
    spec.origin = make_origin(resume_statement_no + 100u);
    spec.resume_statement_no = resume_statement_no;
    spec.resume_offset = resume_statement_no * 8u;
    spec.timeout_tick = timeout_tick;
    return spec;
}

static WsgEvent make_event(uint64_t instance_id, uint64_t generation,
                           uint64_t event_id, WsgWaitKind kind,
                           uint64_t logical_tick, uint64_t payload_id,
                           uint64_t payload_aux, uint64_t payload_mask)
{
    WsgEvent event;
    memset(&event, 0, sizeof(event));
    event.instance_id = instance_id;
    event.generation = generation;
    event.caller_thread = OWNER_THREAD;
    event.event_id = event_id;
    event.kind = kind;
    event.logical_tick = logical_tick;
    event.payload_id = payload_id;
    event.payload_aux = payload_aux;
    event.payload_mask = payload_mask;
    return event;
}

static int case_five_kinds_and_trace(void)
{
    WsgManager manager;
    WsgWaitSpec spec;
    WsgEvent event;
    WsgDeliverResult deliver;
    WsgWake wake;
    uint64_t wait_ids[5];
    uint32_t i;

    CHECK(wsg_init(&manager, OWNER_THREAD) == WSG_OK);
    CHECK(wsg_bind_instance(&manager, 100u, 1u, OWNER_THREAD) == WSG_OK);

    spec = make_spec(100u, 1u, WSG_WAIT_TIMER, 1u, 0u, 0u,
                     WSG_REASON_TIMER_DEADLINE, 10u, 100u);
    CHECK(wsg_arm(&manager, &spec, &wait_ids[0]) == WSG_OK);
    spec = make_spec(100u, 1u, WSG_WAIT_VOICE, 21u, 3u, 0u,
                     WSG_REASON_VOICE_TRACK_END, 20u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_ids[1]) == WSG_OK);
    spec = make_spec(100u, 1u, WSG_WAIT_ANIMATION, 31u, 2u, 0u,
                     WSG_REASON_ANIMATION_END, 30u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_ids[2]) == WSG_OK);
    spec = make_spec(100u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0x5u,
                     WSG_REASON_INPUT_MASK, 40u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_ids[3]) == WSG_OK);
    spec = make_spec(100u, 1u, WSG_WAIT_RESOURCE, 51u, 7u, 0u,
                     WSG_REASON_RESOURCE_READY, 50u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_ids[4]) == WSG_OK);

    for (i = 0u; i < 5u; ++i)
        CHECK_U64(wait_ids[i], (uint64_t)(i + 1u));
    CHECK_U32(wsg_active_wait_count(&manager, 100u), 5u);
    CHECK_U32(wsg_stats(&manager)->arms_armed, 5u);
    CHECK_U64(wsg_snapshot(&manager).logical_tick, 0u);

    event = make_event(100u, 1u, 1001u, WSG_WAIT_TIMER, 10u, 1u, 0u, 0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);
    CHECK_U64(deliver.wait_id, 1u);
    CHECK_U32(deliver.wake_appended, 1u);

    event = make_event(100u, 1u, 1002u, WSG_WAIT_VOICE, 10u, 21u, 3u, 0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);
    CHECK_U64(deliver.wait_id, 2u);

    event = make_event(100u, 1u, 1003u, WSG_WAIT_ANIMATION, 10u, 31u, 2u,
                       0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);
    CHECK_U64(deliver.wait_id, 3u);

    event = make_event(100u, 1u, 1004u, WSG_WAIT_INPUT, 10u, 0u, 0u, 0x4u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);
    CHECK_U64(deliver.wait_id, 4u);

    event = make_event(100u, 1u, 1005u, WSG_WAIT_RESOURCE, 10u, 51u, 7u,
                       0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);
    CHECK_U64(deliver.wait_id, 5u);

    CHECK_U32(wsg_active_wait_count(&manager, 100u), 0u);
    CHECK_U32(wsg_stats(&manager)->events_matched, 5u);
    CHECK_U32(wsg_stats(&manager)->wakes, 5u);
    CHECK_U32(manager.release_count, 1u);

    for (i = 0u; i < 5u; ++i) {
        const WsgWake *log = wsg_wake_at(&manager, i);
        CHECK(log != NULL);
        CHECK_U64(log->wake_seq, (uint64_t)(i + 1u));
        CHECK_U64(log->wait_id, wait_ids[i]);
        CHECK_U64(log->caller_thread, OWNER_THREAD);
        CHECK_U64(log->origin.script_id, 11u);
        CHECK_U64(log->origin.script_version, 3u);
        CHECK_U64(log->origin.statement_no, (uint64_t)(110u + i * 10u));
        CHECK_U32(log->resume_statement_no,
                  (uint32_t)(10u + i * 10u));
        CHECK_U32(log->resume_offset, (uint32_t)((10u + i * 10u) * 8u));
        CHECK(log->outcome == WSG_OUTCOME_EVENT);
        CHECK_U64(log->completion_tick, 10u);
        CHECK_U64(log->event_id, 1001u + i);
        CHECK_U32(log->active_before, 5u - i);
        CHECK_U32(log->active_after, 4u - i);
    }
    CHECK(wsg_wake_at(&manager, 0u)->kind == WSG_WAIT_TIMER);
    CHECK_U32(wsg_wake_at(&manager, 0u)->reason_code,
              WSG_REASON_TIMER_DEADLINE);
    CHECK(wsg_wake_at(&manager, 1u)->kind == WSG_WAIT_VOICE);
    CHECK_U32(wsg_wake_at(&manager, 1u)->condition.id, 21u);
    CHECK_U32(wsg_wake_at(&manager, 1u)->condition.aux_id, 3u);
    CHECK(wsg_wake_at(&manager, 2u)->kind == WSG_WAIT_ANIMATION);
    CHECK(wsg_wake_at(&manager, 3u)->kind == WSG_WAIT_INPUT);
    CHECK_U64(wsg_wake_at(&manager, 3u)->condition.mask, 0x5u);
    CHECK(wsg_wake_at(&manager, 4u)->kind == WSG_WAIT_RESOURCE);
    CHECK_U32(wsg_wake_at(&manager, 4u)->resource_released, 1u);
    CHECK(wsg_wake_at(&manager, 0u)->resource_released == 0u);

    CHECK(wsg_release_at(&manager, 0u) != NULL);
    CHECK_U64(wsg_release_at(&manager, 0u)->release_seq, 1u);
    CHECK_U64(wsg_release_at(&manager, 0u)->generation, 1u);
    CHECK_U64(wsg_release_at(&manager, 0u)->wait_id, 5u);
    CHECK_U32(wsg_release_at(&manager, 0u)->resource_id, 51u);
    CHECK(wsg_release_at(&manager, 0u)->trigger == WSG_OUTCOME_EVENT);

    for (i = 0u; i < 5u; ++i) {
        CHECK(wsg_next_wake(&manager, &wake) == WSG_OK);
        CHECK_U64(wake.wake_seq, (uint64_t)(i + 1u));
        CHECK_U64(wake.wait_id, wait_ids[i]);
    }
    CHECK(wsg_next_wake(&manager, &wake) == WSG_ERR_NOT_FOUND);
    CHECK_U32(wsg_pending_wake_count(&manager), 0u);
    CHECK_U32(wsg_stats(&manager)->wake_drains, 5u);
    CHECK_U32(wsg_stats(&manager)->drain_empty, 1u);

    printf("observed five_kinds=5 wakes=%u releases=%u matched=%u\n",
           (unsigned)manager.wake_count, (unsigned)manager.release_count,
           (unsigned)manager.stats.events_matched);
    return 0;
}

static int case_early_arrival_all_kinds(void)
{
    WsgManager manager;
    WsgWaitSpec spec;
    WsgEvent event;
    WsgDeliverResult deliver;
    uint64_t wait_id = 0u;
    uint32_t i;

    CHECK(wsg_init(&manager, OWNER_THREAD) == WSG_OK);
    CHECK(wsg_bind_instance(&manager, 200u, 4u, OWNER_THREAD) == WSG_OK);

    event = make_event(200u, 4u, 2001u, WSG_WAIT_TIMER, 1u, 11u, 0u, 0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_EARLY_BUFFERED);
    CHECK_U32(deliver.wake_appended, 0u);
    event = make_event(200u, 4u, 2002u, WSG_WAIT_VOICE, 2u, 22u, 4u, 0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_EARLY_BUFFERED);
    event = make_event(200u, 4u, 2003u, WSG_WAIT_ANIMATION, 3u, 33u, 1u,
                       0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_EARLY_BUFFERED);
    event = make_event(200u, 4u, 2004u, WSG_WAIT_INPUT, 4u, 0u, 0u, 0x8u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_EARLY_BUFFERED);
    event = make_event(200u, 4u, 2005u, WSG_WAIT_RESOURCE, 5u, 44u, 1u, 0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_EARLY_BUFFERED);

    CHECK_U32(wsg_find_instance(&manager, 200u)->early_count, 5u);
    CHECK_U32(wsg_stats(&manager)->events_buffered_early, 5u);
    CHECK_U32(wsg_stats(&manager)->wakes, 0u);

    spec = make_spec(200u, 4u, WSG_WAIT_INPUT, 0u, 0u, 0x8u,
                     WSG_REASON_INPUT_MASK, 41u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 1u);
    spec = make_spec(200u, 4u, WSG_WAIT_RESOURCE, 44u, 1u, 0u,
                     WSG_REASON_RESOURCE_READY, 42u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 2u);
    spec = make_spec(200u, 4u, WSG_WAIT_TIMER, 11u, 0u, 0u,
                     WSG_REASON_TIMER_DEADLINE, 43u, 100u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 3u);
    spec = make_spec(200u, 4u, WSG_WAIT_ANIMATION, 33u, 1u, 0u,
                     WSG_REASON_ANIMATION_END, 44u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 4u);
    spec = make_spec(200u, 4u, WSG_WAIT_VOICE, 22u, 4u, 0u,
                     WSG_REASON_VOICE_TRACK_END, 45u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 5u);

    CHECK_U32(wsg_find_instance(&manager, 200u)->early_count, 0u);
    CHECK_U32(wsg_active_wait_count(&manager, 200u), 0u);
    CHECK_U32(wsg_stats(&manager)->arms_immediate, 5u);
    CHECK_U32(wsg_stats(&manager)->events_early_consumed, 5u);
    CHECK_U32(manager.release_count, 1u);

    for (i = 0u; i < 5u; ++i) {
        const WsgWake *wake = wsg_wake_at(&manager, i);
        CHECK(wake != NULL);
        CHECK(wake->outcome == WSG_OUTCOME_EVENT_EARLY);
        CHECK_U64(wake->wait_id, (uint64_t)(i + 1u));
        CHECK_U32(wake->active_before, 0u);
        CHECK_U32(wake->active_after, 0u);
    }
    CHECK(wsg_wake_at(&manager, 0u)->kind == WSG_WAIT_INPUT);
    CHECK_U64(wsg_wake_at(&manager, 0u)->event_id, 2004u);
    CHECK_U64(wsg_wake_at(&manager, 0u)->completion_tick, 4u);
    CHECK(wsg_wake_at(&manager, 1u)->kind == WSG_WAIT_RESOURCE);
    CHECK_U64(wsg_wake_at(&manager, 1u)->event_id, 2005u);
    CHECK_U32(wsg_wake_at(&manager, 1u)->resource_released, 1u);
    CHECK(wsg_wake_at(&manager, 2u)->kind == WSG_WAIT_TIMER);
    CHECK_U64(wsg_wake_at(&manager, 2u)->event_id, 2001u);
    CHECK_U64(wsg_wake_at(&manager, 2u)->completion_tick, 1u);
    CHECK(wsg_wake_at(&manager, 3u)->kind == WSG_WAIT_ANIMATION);
    CHECK(wsg_wake_at(&manager, 4u)->kind == WSG_WAIT_VOICE);
    CHECK_U64(wsg_wake_at(&manager, 4u)->event_id, 2002u);
    CHECK_U64(wsg_wake_at(&manager, 4u)->completion_tick, 2u);

    event = make_event(200u, 4u, 2010u, WSG_WAIT_INPUT, 6u, 0u, 0u, 0x10u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_EARLY_BUFFERED);
    spec = make_spec(200u, 4u, WSG_WAIT_INPUT, 0u, 0u, 0x1u,
                     WSG_REASON_INPUT_MASK, 46u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 6u);
    CHECK_U32(wsg_active_wait_count(&manager, 200u), 1u);
    CHECK_U32(wsg_find_instance(&manager, 200u)->early_count, 1u);
    spec = make_spec(200u, 4u, WSG_WAIT_INPUT, 0u, 0u, 0x10u,
                     WSG_REASON_INPUT_MASK, 47u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 7u);
    CHECK_U32(wsg_active_wait_count(&manager, 200u), 1u);
    CHECK_U32(wsg_find_instance(&manager, 200u)->early_count, 0u);
    CHECK_U32(wsg_wake_at(&manager, 5u)->active_before, 1u);
    CHECK_U32(wsg_wake_at(&manager, 5u)->active_after, 1u);
    CHECK_U64(wsg_wake_at(&manager, 5u)->event_id, 2010u);

    printf("observed early_buffered=5 early_consumed=%u unmatched_kept=1\n",
           (unsigned)manager.stats.events_early_consumed);
    return 0;
}

static int case_concurrent_simultaneous_and_timeout_precedence(void)
{
    WsgManager manager;
    WsgWaitSpec spec;
    WsgEvent event;
    WsgDeliverResult deliver;
    uint32_t expired = 0u;
    uint64_t wait_a;
    uint64_t wait_b;
    uint64_t wait_c;
    uint64_t wait_d;
    uint64_t wait_e;

    CHECK(wsg_init(&manager, OWNER_THREAD) == WSG_OK);
    CHECK(wsg_bind_instance(&manager, 300u, 1u, OWNER_THREAD) == WSG_OK);

    spec = make_spec(300u, 1u, WSG_WAIT_TIMER, 1u, 0u, 0u,
                     WSG_REASON_TIMER_DEADLINE, 11u, 10u);
    CHECK(wsg_arm(&manager, &spec, &wait_a) == WSG_OK);
    spec = make_spec(300u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0x1u,
                     WSG_REASON_INPUT_MASK, 12u, 10u);
    CHECK(wsg_arm(&manager, &spec, &wait_b) == WSG_OK);
    spec = make_spec(300u, 1u, WSG_WAIT_VOICE, 7u, 9u, 0u,
                     WSG_REASON_VOICE_TRACK_END, 13u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_c) == WSG_OK);
    spec = make_spec(300u, 1u, WSG_WAIT_RESOURCE, 8u, 0u, 0u,
                     WSG_REASON_RESOURCE_READY, 14u, 20u);
    CHECK(wsg_arm(&manager, &spec, &wait_d) == WSG_OK);
    spec = make_spec(300u, 1u, WSG_WAIT_ANIMATION, 4u, 1u, 0u,
                     WSG_REASON_ANIMATION_END, 15u, 10u);
    CHECK(wsg_arm(&manager, &spec, &wait_e) == WSG_OK);
    CHECK_U64(wait_a, 1u);
    CHECK_U64(wait_b, 2u);
    CHECK_U64(wait_c, 3u);
    CHECK_U64(wait_d, 4u);
    CHECK_U64(wait_e, 5u);

    event = make_event(300u, 1u, 3001u, WSG_WAIT_INPUT, 10u, 0u, 0u, 0x1u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);
    CHECK_U64(deliver.wait_id, wait_b);
    event = make_event(300u, 1u, 3002u, WSG_WAIT_VOICE, 10u, 7u, 9u, 0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);
    CHECK_U64(deliver.wait_id, wait_c);

    CHECK(wsg_advance_time(&manager, 10u, &expired) == WSG_OK);
    CHECK_U32(expired, 2u);
    CHECK_U32(wsg_wake_at(&manager, 0u)->wait_id == wait_b, 1u);
    CHECK(wsg_wake_at(&manager, 0u)->outcome == WSG_OUTCOME_EVENT);
    CHECK_U64(wsg_wake_at(&manager, 0u)->completion_tick, 10u);
    CHECK(wsg_wake_at(&manager, 1u)->wait_id == wait_c);
    CHECK(wsg_wake_at(&manager, 1u)->outcome == WSG_OUTCOME_EVENT);
    CHECK(wsg_wake_at(&manager, 2u)->wait_id == wait_a);
    CHECK(wsg_wake_at(&manager, 2u)->outcome == WSG_OUTCOME_TIMEOUT);
    CHECK_U64(wsg_wake_at(&manager, 2u)->completion_tick, 10u);
    CHECK(wsg_wake_at(&manager, 3u)->wait_id == wait_e);
    CHECK(wsg_wake_at(&manager, 3u)->outcome == WSG_OUTCOME_TIMEOUT);
    CHECK_U32(wsg_active_wait_count(&manager, 300u), 1u);
    CHECK_U32(manager.release_count, 0u);

    CHECK(wsg_advance_time(&manager, 20u, &expired) == WSG_OK);
    CHECK_U32(expired, 1u);
    CHECK(wsg_wake_at(&manager, 4u)->wait_id == wait_d);
    CHECK(wsg_wake_at(&manager, 4u)->outcome == WSG_OUTCOME_TIMEOUT);
    CHECK_U32(manager.release_count, 1u);
    CHECK_U64(wsg_release_at(&manager, 0u)->wait_id, wait_d);
    CHECK(wsg_release_at(&manager, 0u)->trigger == WSG_OUTCOME_TIMEOUT);
    CHECK_U32(wsg_active_wait_count(&manager, 300u), 0u);

    /* Two waits of the same kind: one event per wait, FIFO by wait id. */
    spec = make_spec(300u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0x2u,
                     WSG_REASON_INPUT_MASK, 16u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_a) == WSG_OK);
    spec = make_spec(300u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0x2u,
                     WSG_REASON_INPUT_MASK, 17u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_b) == WSG_OK);
    event = make_event(300u, 1u, 3003u, WSG_WAIT_INPUT, 20u, 0u, 0u, 0x2u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK_U64(deliver.wait_id, wait_a);
    event = make_event(300u, 1u, 3004u, WSG_WAIT_INPUT, 20u, 0u, 0u, 0x2u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK_U64(deliver.wait_id, wait_b);
    CHECK(wsg_wake_at(&manager, 5u)->wait_id == wait_a);
    CHECK(wsg_wake_at(&manager, 6u)->wait_id == wait_b);
    CHECK_U32(wsg_active_wait_count(&manager, 300u), 0u);

    /* Event after a deadline: timeout fires first, event is then buffered. */
    spec = make_spec(300u, 1u, WSG_WAIT_TIMER, 2u, 0u, 0u,
                     WSG_REASON_TIMER_DEADLINE, 18u, 30u);
    CHECK(wsg_arm(&manager, &spec, &wait_c) == WSG_OK);
    event = make_event(300u, 1u, 3005u, WSG_WAIT_TIMER, 35u, 2u, 0u, 0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_EARLY_BUFFERED);
    CHECK(wsg_wake_at(&manager, 7u)->wait_id == wait_c);
    CHECK(wsg_wake_at(&manager, 7u)->outcome == WSG_OUTCOME_TIMEOUT);
    CHECK_U64(wsg_wake_at(&manager, 7u)->completion_tick, 30u);
    CHECK_U64(wsg_wake_at(&manager, 7u)->wake_seq, 8u);
    CHECK_U32(manager.wake_count, 8u);
    CHECK_U64(wsg_snapshot(&manager).logical_tick, 35u);
    CHECK_U32(wsg_find_instance(&manager, 300u)->early_count, 1u);

    printf("observed simultaneous_wakes=4 timeout_after_event=%u "
           "fifo_same_kind=2\n",
           (unsigned)manager.stats.timeouts);
    return 0;
}

static int case_timeout_cancel_and_duplicate(void)
{
    WsgManager manager;
    WsgWaitSpec spec;
    WsgEvent event;
    WsgDeliverResult deliver;
    WsgWake wake;
    uint32_t expired = 0u;
    uint64_t wait_timer;
    uint64_t wait_resource;
    uint64_t wait_voice;
    uint64_t wait_input;
    uint64_t wait_id;
    uint32_t wakes_before;

    CHECK(wsg_init(&manager, OWNER_THREAD) == WSG_OK);
    CHECK(wsg_bind_instance(&manager, 400u, 2u, OWNER_THREAD) == WSG_OK);

    spec = make_spec(400u, 2u, WSG_WAIT_TIMER, 1u, 0u, 0u,
                     WSG_REASON_TIMER_DEADLINE, 21u, 5u);
    CHECK(wsg_arm(&manager, &spec, &wait_timer) == WSG_OK);
    spec = make_spec(400u, 2u, WSG_WAIT_RESOURCE, 9u, 0u, 0u,
                     WSG_REASON_RESOURCE_READY, 22u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_resource) == WSG_OK);
    spec = make_spec(400u, 2u, WSG_WAIT_VOICE, 3u, 4u, 0u,
                     WSG_REASON_VOICE_TRACK_END, 23u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_voice) == WSG_OK);
    spec = make_spec(400u, 2u, WSG_WAIT_INPUT, 0u, 0u, 0x1u,
                     WSG_REASON_INPUT_MASK, 24u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_input) == WSG_OK);

    CHECK(wsg_advance_time(&manager, 3u, &expired) == WSG_OK);
    CHECK_U32(expired, 0u);
    CHECK_U32(manager.wake_count, 0u);
    CHECK(wsg_advance_time(&manager, 5u, &expired) == WSG_OK);
    CHECK_U32(expired, 1u);
    CHECK_U32(manager.wake_count, 1u);
    CHECK(wsg_wake_at(&manager, 0u)->wait_id == wait_timer);
    CHECK(wsg_wake_at(&manager, 0u)->outcome == WSG_OUTCOME_TIMEOUT);
    CHECK_U64(wsg_wake_at(&manager, 0u)->completion_tick, 5u);
    CHECK_U32(wsg_stats(&manager)->timeouts, 1u);

    CHECK(wsg_cancel_wait(&manager, 400u, 2u, wait_resource, OWNER_THREAD,
                          77u) == WSG_OK);
    CHECK_U32(manager.wake_count, 2u);
    CHECK(wsg_wake_at(&manager, 1u)->outcome == WSG_OUTCOME_CANCELLED);
    CHECK_U32(wsg_wake_at(&manager, 1u)->cancel_reason, 77u);
    CHECK_U32(wsg_wake_at(&manager, 1u)->active_before, 3u);
    CHECK_U32(wsg_wake_at(&manager, 1u)->active_after, 2u);
    CHECK_U64(wsg_wake_at(&manager, 1u)->completion_tick, 5u);
    CHECK_U32(wsg_wake_at(&manager, 1u)->resource_released, 1u);
    CHECK_U32(manager.release_count, 1u);
    CHECK(wsg_release_at(&manager, 0u)->trigger == WSG_OUTCOME_CANCELLED);
    CHECK(wsg_cancel_wait(&manager, 400u, 2u, wait_resource, OWNER_THREAD,
                          78u) == WSG_ERR_NOT_FOUND);
    CHECK_U32(manager.wake_count, 2u);
    CHECK_U32(manager.release_count, 1u);
    CHECK_U32(wsg_stats(&manager)->cancel_misses, 1u);
    CHECK(wsg_cancel_wait(&manager, 400u, 2u, wait_voice, OTHER_THREAD,
                          79u) == WSG_ERR_WRONG_THREAD);
    CHECK_U32(manager.wake_count, 2u);
    CHECK_U32(wsg_active_wait_count(&manager, 400u), 2u);

    event = make_event(400u, 2u, 4001u, WSG_WAIT_INPUT, 5u, 0u, 0u, 0x1u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);
    CHECK_U64(deliver.wait_id, wait_input);
    CHECK_U32(manager.wake_count, 3u);
    wakes_before = manager.wake_count;
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_DUPLICATE_IGNORED);
    CHECK_U32(deliver.zero_state_writes, 1u);
    CHECK_U32(manager.wake_count, wakes_before);
    CHECK_U32(wsg_stats(&manager)->duplicate_events, 1u);
    CHECK_U32(wsg_active_wait_count(&manager, 400u), 1u);

    spec = make_spec(400u, 2u, WSG_WAIT_TIMER, 5u, 0u, 0u,
                     WSG_REASON_TIMER_DEADLINE, 25u, 5u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK(wsg_wake_at(&manager, 3u)->wait_id == wait_id);
    CHECK(wsg_wake_at(&manager, 3u)->outcome == WSG_OUTCOME_TIMEOUT);
    CHECK_U32(wsg_stats(&manager)->arms_immediate, 1u);
    spec = make_spec(400u, 2u, WSG_WAIT_RESOURCE, 19u, 0u, 0u,
                     WSG_REASON_RESOURCE_READY, 26u, 4u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK(wsg_wake_at(&manager, 4u)->outcome == WSG_OUTCOME_TIMEOUT);
    CHECK_U32(wsg_wake_at(&manager, 4u)->resource_released, 1u);
    CHECK_U32(manager.release_count, 2u);
    CHECK(wsg_release_at(&manager, 1u)->trigger == WSG_OUTCOME_TIMEOUT);
    CHECK_U32(wsg_active_wait_count(&manager, 400u), 1u);

    CHECK(wsg_cancel_wait(&manager, 400u, 2u, wait_voice, OWNER_THREAD,
                          80u) == WSG_OK);
    CHECK(wsg_wake_at(&manager, 5u)->outcome == WSG_OUTCOME_CANCELLED);
    CHECK_U32(wsg_active_wait_count(&manager, 400u), 0u);
    wakes_before = manager.wake_count;
    CHECK(wsg_advance_time(&manager, 50u, &expired) == WSG_OK);
    CHECK_U32(expired, 0u);
    CHECK_U32(manager.wake_count, wakes_before);
    CHECK(wsg_next_wake(&manager, &wake) == WSG_OK);
    CHECK_U64(wake.wake_seq, 1u);
    CHECK(wake.outcome == WSG_OUTCOME_TIMEOUT);
    while (wsg_next_wake(&manager, &wake) == WSG_OK)
        CHECK(wake.wake_seq <= (uint64_t)wakes_before);
    CHECK(wsg_next_wake(&manager, &wake) == WSG_ERR_NOT_FOUND);
    CHECK_U32(wsg_active_wait_count(&manager, 400u), 0u);

    printf("observed timeouts=%u cancels=%u duplicates=%u releases=%u\n",
           (unsigned)manager.stats.timeouts,
           (unsigned)manager.stats.cancels,
           (unsigned)manager.stats.duplicate_events,
           (unsigned)manager.release_count);
    return 0;
}

static int case_generation_isolation_releases(void)
{
    WsgManager manager;
    WsgWaitSpec spec;
    WsgEvent event;
    WsgDeliverResult deliver;
    WsgSnapshot before;
    WsgSnapshot after;
    uint64_t wait_id;
    uint32_t expired = 0u;

    CHECK(wsg_init(&manager, OWNER_THREAD) == WSG_OK);
    CHECK(wsg_bind_instance(&manager, 500u, 1u, OWNER_THREAD) == WSG_OK);

    spec = make_spec(500u, 1u, WSG_WAIT_RESOURCE, 50u, 0u, 0u,
                     WSG_REASON_RESOURCE_READY, 31u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 1u);
    spec = make_spec(500u, 1u, WSG_WAIT_TIMER, 2u, 0u, 0u,
                     WSG_REASON_TIMER_DEADLINE, 32u, 100u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 2u);
    spec = make_spec(500u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0x1u,
                     WSG_REASON_INPUT_MASK, 33u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 3u);
    event = make_event(500u, 1u, 5001u, WSG_WAIT_VOICE, 1u, 9u, 8u, 0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_EARLY_BUFFERED);

    before = wsg_snapshot(&manager);
    CHECK_U32(before.active_wait_total, 3u);
    CHECK_U32(before.early_event_total, 1u);
    CHECK(wsg_replace_generation(&manager, 500u, 1u, 2u, OWNER_THREAD) ==
          WSG_OK);
    CHECK_U32(manager.wake_count, 3u);
    CHECK_U32(manager.release_count, 1u);
    CHECK(wsg_wake_at(&manager, 0u)->wait_id == 1u);
    CHECK(wsg_wake_at(&manager, 0u)->outcome == WSG_OUTCOME_ABANDONED);
    CHECK(wsg_wake_at(&manager, 0u)->generation == 1u);
    CHECK_U32(wsg_wake_at(&manager, 0u)->resource_released, 1u);
    CHECK(wsg_wake_at(&manager, 1u)->wait_id == 2u);
    CHECK(wsg_wake_at(&manager, 2u)->wait_id == 3u);
    CHECK(wsg_release_at(&manager, 0u)->generation == 1u);
    CHECK_U32(wsg_release_at(&manager, 0u)->resource_id, 50u);
    CHECK(wsg_release_at(&manager, 0u)->trigger == WSG_OUTCOME_ABANDONED);
    CHECK_U32(wsg_active_wait_count(&manager, 500u), 0u);
    CHECK_U32(wsg_find_instance(&manager, 500u)->early_count, 0u);
    CHECK_U32(wsg_stats(&manager)->abandoned, 3u);
    CHECK_U32(wsg_stats(&manager)->early_dropped, 1u);
    CHECK_U32(wsg_stats(&manager)->generations_replaced, 1u);

    spec = make_spec(500u, 2u, WSG_WAIT_RESOURCE, 50u, 0u, 0u,
                     WSG_REASON_RESOURCE_READY, 34u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 1u);
    spec = make_spec(500u, 2u, WSG_WAIT_INPUT, 0u, 0u, 0x1u,
                     WSG_REASON_INPUT_MASK, 35u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 2u);
    spec = make_spec(500u, 2u, WSG_WAIT_TIMER, 3u, 0u, 0u,
                     WSG_REASON_TIMER_DEADLINE, 36u, 200u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 3u);
    CHECK_U32(wsg_active_wait_count(&manager, 500u), 3u);

    before = wsg_snapshot(&manager);
    event = make_event(500u, 1u, 5002u, WSG_WAIT_RESOURCE, 2u, 50u, 0u, 0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) ==
          WSG_ERR_STALE_GENERATION);
    CHECK(deliver.disposition == WSG_DELIVER_STALE_IGNORED);
    CHECK_U32(deliver.zero_state_writes, 1u);
    after = wsg_snapshot(&manager);
    CHECK(memcmp(&before, &after, sizeof(before)) == 0);
    CHECK_U32(manager.wake_count, 3u);
    CHECK_U32(manager.release_count, 1u);
    CHECK_U32(wsg_stats(&manager)->stale_events, 1u);
    CHECK_U32(wsg_active_wait_count(&manager, 500u), 3u);

    spec = make_spec(500u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0x1u,
                     WSG_REASON_INPUT_MASK, 37u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_ERR_STALE_GENERATION);
    CHECK_U64(wait_id, 0u);
    CHECK(wsg_cancel_wait(&manager, 500u, 1u, 1u, OWNER_THREAD, 91u) ==
          WSG_ERR_STALE_GENERATION);
    event = make_event(500u, 1u, 5003u, WSG_WAIT_INPUT, 1u, 0u, 0u, 0x1u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) ==
          WSG_ERR_STALE_GENERATION);
    after = wsg_snapshot(&manager);
    CHECK(memcmp(&before, &after, sizeof(before)) == 0);
    CHECK_U32(wsg_stats(&manager)->stale_attempts, 2u);
    CHECK_U32(wsg_stats(&manager)->stale_events, 2u);

    event = make_event(500u, 2u, 5010u, WSG_WAIT_INPUT, 2u, 0u, 0u, 0x1u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);
    CHECK_U64(deliver.wait_id, 2u);
    CHECK(wsg_wake_at(&manager, 3u)->generation == 2u);
    CHECK(wsg_wake_at(&manager, 3u)->outcome == WSG_OUTCOME_EVENT);
    CHECK(wsg_advance_time(&manager, 200u, &expired) == WSG_OK);
    CHECK_U32(expired, 1u);
    CHECK(wsg_wake_at(&manager, 4u)->generation == 2u);
    CHECK(wsg_wake_at(&manager, 4u)->outcome == WSG_OUTCOME_TIMEOUT);
    CHECK_U32(manager.release_count, 1u);
    CHECK_U32(wsg_active_wait_count(&manager, 500u), 1u);

    event = make_event(500u, 1u, 5011u, WSG_WAIT_RESOURCE, 200u, 50u, 0u, 0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) ==
          WSG_ERR_STALE_GENERATION);
    CHECK_U32(wsg_active_wait_count(&manager, 500u), 1u);
    CHECK_U32(manager.release_count, 1u);

    event = make_event(500u, 2u, 5012u, WSG_WAIT_RESOURCE, 200u, 50u, 0u, 0u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);
    CHECK_U64(deliver.wait_id, 1u);
    CHECK_U32(wsg_active_wait_count(&manager, 500u), 0u);
    CHECK_U32(manager.release_count, 2u);
    CHECK(wsg_release_at(&manager, 0u)->generation == 1u);
    CHECK(wsg_release_at(&manager, 1u)->generation == 2u);
    CHECK(wsg_release_at(&manager, 1u)->trigger == WSG_OUTCOME_EVENT);
    CHECK_U32(wsg_release_at(&manager, 1u)->resource_id, 50u);

    printf("observed abandoned=%u old_releases=%u new_releases=1 "
           "stale_zero_writes=1\n",
           (unsigned)manager.stats.abandoned, 1u);
    return 0;
}

static int case_validation_wrong_thread_and_capacity(void)
{
    WsgManager manager;
    WsgManager manager2;
    WsgWaitSpec spec;
    WsgEvent event;
    WsgDeliverResult deliver;
    WsgSnapshot before;
    WsgSnapshot after;
    uint64_t wait_id;
    uint32_t expired = 0u;
    uint32_t i;

    CHECK(wsg_init(&manager, OWNER_THREAD) == WSG_OK);
    CHECK(wsg_bind_instance(&manager, 600u, 1u, OWNER_THREAD) == WSG_OK);
    CHECK(wsg_bind_instance(&manager, 600u, 1u, OWNER_THREAD) ==
          WSG_ERR_INSTANCE_EXISTS);
    CHECK(wsg_bind_instance(&manager, 601u, 1u, OTHER_THREAD) ==
          WSG_ERR_WRONG_THREAD);
    CHECK(wsg_bind_instance(&manager, 0u, 1u, OWNER_THREAD) ==
          WSG_ERR_BAD_INSTANCE);
    CHECK(wsg_bind_instance(&manager, 601u, 0u, OWNER_THREAD) ==
          WSG_ERR_BAD_GENERATION);

    before = wsg_snapshot(&manager);
    spec = make_spec(600u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0x1u,
                     WSG_REASON_INPUT_MASK, 40u, 0u);
    spec.caller_thread = OTHER_THREAD;
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_ERR_WRONG_THREAD);
    CHECK_U64(wait_id, 0u);
    spec = make_spec(600u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0x1u,
                     WSG_REASON_INPUT_MASK, 40u, 0u);
    spec.origin.statement_no = 0u;
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_ERR_BAD_ORIGIN);
    spec = make_spec(600u, 1u, WSG_WAIT_TIMER, 1u, 0u, 0u,
                     WSG_REASON_TIMER_DEADLINE, 40u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_ERR_BAD_PARAMS);
    spec = make_spec(600u, 1u, WSG_WAIT_VOICE, 1u, 0u, 0u,
                     WSG_REASON_VOICE_TRACK_END, 40u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_ERR_BAD_PARAMS);
    spec = make_spec(600u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0u,
                     WSG_REASON_INPUT_MASK, 40u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_ERR_BAD_PARAMS);
    spec = make_spec(600u, 1u, WSG_WAIT_RESOURCE, 0u, 0u, 0u,
                     WSG_REASON_RESOURCE_READY, 40u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_ERR_BAD_PARAMS);
    spec = make_spec(600u, 1u, (WsgWaitKind)9, 1u, 0u, 0u,
                     WSG_REASON_RESOURCE_READY, 40u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_ERR_BAD_KIND);
    spec = make_spec(600u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0x1u,
                     WSG_REASON_INPUT_MASK, 0u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_ERR_BAD_PARAMS);
    spec = make_spec(600u, 2u, WSG_WAIT_INPUT, 0u, 0u, 0x1u,
                     WSG_REASON_INPUT_MASK, 40u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_ERR_FUTURE_GENERATION);
    spec = make_spec(699u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0x1u,
                     WSG_REASON_INPUT_MASK, 40u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_ERR_UNKNOWN_INSTANCE);
    after = wsg_snapshot(&manager);
    CHECK(memcmp(&before, &after, sizeof(before)) == 0);

    event = make_event(600u, 1u, 6001u, WSG_WAIT_INPUT, 1u, 0u, 0u, 0x1u);
    event.caller_thread = OTHER_THREAD;
    CHECK(wsg_deliver_event(&manager, &event, &deliver) ==
          WSG_ERR_WRONG_THREAD);
    event = make_event(600u, 1u, 0u, WSG_WAIT_INPUT, 1u, 0u, 0u, 0x1u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) ==
          WSG_ERR_BAD_PARAMS);
    event = make_event(600u, 1u, 6002u, (WsgWaitKind)8, 1u, 0u, 0u, 0x1u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_ERR_BAD_KIND);
    event = make_event(600u, 2u, 6003u, WSG_WAIT_INPUT, 1u, 0u, 0u, 0x1u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) ==
          WSG_ERR_FUTURE_GENERATION);
    event = make_event(699u, 1u, 6004u, WSG_WAIT_INPUT, 1u, 0u, 0u, 0x1u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) ==
          WSG_ERR_UNKNOWN_INSTANCE);
    CHECK(wsg_advance_time(&manager, 5u, &expired) == WSG_OK);
    event = make_event(600u, 1u, 6005u, WSG_WAIT_INPUT, 4u, 0u, 0u, 0x1u);
    CHECK(wsg_deliver_event(&manager, &event, &deliver) == WSG_ERR_BAD_TICK);
    CHECK(wsg_advance_time(&manager, 4u, &expired) == WSG_ERR_BAD_TICK);

    for (i = 0u; i < WSG_MAX_ACTIVE_WAITS; ++i) {
        spec = make_spec(600u, 1u, WSG_WAIT_TIMER, i + 1u, 0u, 0u,
                         WSG_REASON_TIMER_DEADLINE, 50u + i, 1000u);
        CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_OK);
        CHECK_U64(wait_id, (uint64_t)(i + 1u));
    }
    CHECK_U32(wsg_active_wait_count(&manager, 600u),
              WSG_MAX_ACTIVE_WAITS);
    spec = make_spec(600u, 1u, WSG_WAIT_TIMER, 99u, 0u, 0u,
                     WSG_REASON_TIMER_DEADLINE, 99u, 1000u);
    CHECK(wsg_arm(&manager, &spec, &wait_id) == WSG_ERR_FULL);
    CHECK_U32(wsg_active_wait_count(&manager, 600u),
              WSG_MAX_ACTIVE_WAITS);

    CHECK(wsg_init(&manager2, OWNER_THREAD) == WSG_OK);
    CHECK(wsg_bind_instance(&manager2, 602u, 1u, OWNER_THREAD) == WSG_OK);
    for (i = 0u; i < WSG_MAX_EARLY_EVENTS; ++i) {
        event = make_event(602u, 1u, 7000u + i, WSG_WAIT_INPUT, i + 1u, 0u,
                           0u, (uint64_t)0x1u << (i % 8u));
        CHECK(wsg_deliver_event(&manager2, &event, &deliver) == WSG_OK);
        CHECK(deliver.disposition == WSG_DELIVER_EARLY_BUFFERED);
    }
    before = wsg_snapshot(&manager2);
    CHECK_U32(before.early_event_total, WSG_MAX_EARLY_EVENTS);
    event = make_event(602u, 1u, 7100u, WSG_WAIT_INPUT, 20u, 0u, 0u, 0x1u);
    CHECK(wsg_deliver_event(&manager2, &event, &deliver) == WSG_ERR_FULL);
    after = wsg_snapshot(&manager2);
    CHECK(memcmp(&before, &after, sizeof(before)) == 0);

    printf("observed rejects=%u active_capacity=%u early_capacity=%u\n",
           (unsigned)manager.stats.arm_rejects,
           (unsigned)wsg_active_wait_count(&manager, 600u),
           (unsigned)before.early_event_total);
    return 0;
}

typedef struct ReplayLog {
    WsgWake wakes[8];
    uint32_t wake_count;
    WsgRelease releases[4];
    uint32_t release_count;
    WsgSnapshot snapshot;
    uint64_t first_drain_wait_id;
    uint32_t drain_count;
} ReplayLog;

static int run_reentry_script(WsgManager *manager, ReplayLog *log)
{
    WsgWaitSpec spec;
    WsgEvent event;
    WsgDeliverResult deliver;
    WsgWake wake;
    uint64_t wait_id;
    uint32_t expired = 0u;
    uint32_t i;

    memset(log, 0, sizeof(*log));
    CHECK(wsg_init(manager, OWNER_THREAD) == WSG_OK);
    CHECK(wsg_bind_instance(manager, 700u, 1u, OWNER_THREAD) == WSG_OK);

    spec = make_spec(700u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0x1u,
                     WSG_REASON_INPUT_MASK, 61u, 0u);
    CHECK(wsg_arm(manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 1u);
    spec = make_spec(700u, 1u, WSG_WAIT_VOICE, 5u, 2u, 0u,
                     WSG_REASON_VOICE_TRACK_END, 62u, 0u);
    CHECK(wsg_arm(manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 2u);
    spec = make_spec(700u, 1u, WSG_WAIT_ANIMATION, 7u, 1u, 0u,
                     WSG_REASON_ANIMATION_END, 63u, 0u);
    CHECK(wsg_arm(manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 3u);

    event = make_event(700u, 1u, 7001u, WSG_WAIT_INPUT, 4u, 0u, 0u, 0x1u);
    CHECK(wsg_deliver_event(manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);
    event = make_event(700u, 1u, 7002u, WSG_WAIT_VOICE, 4u, 5u, 2u, 0u);
    CHECK(wsg_deliver_event(manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);
    CHECK_U32(wsg_pending_wake_count(manager), 2u);

    CHECK(wsg_next_wake(manager, &wake) == WSG_OK);
    log->first_drain_wait_id = wake.wait_id;
    event = make_event(700u, 1u, 7003u, WSG_WAIT_INPUT, 4u, 0u, 0u, 0x2u);
    CHECK(wsg_deliver_event(manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_EARLY_BUFFERED);
    spec = make_spec(700u, 1u, WSG_WAIT_INPUT, 0u, 0u, 0x2u,
                     WSG_REASON_INPUT_MASK, 64u, 0u);
    CHECK(wsg_arm(manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 4u);
    CHECK_U32(wsg_pending_wake_count(manager), 2u);

    CHECK(wsg_cancel_wait(manager, 700u, 1u, 3u, OWNER_THREAD, 88u) ==
          WSG_OK);
    spec = make_spec(700u, 1u, WSG_WAIT_TIMER, 9u, 0u, 0u,
                     WSG_REASON_TIMER_DEADLINE, 65u, 8u);
    CHECK(wsg_arm(manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 5u);
    CHECK(wsg_advance_time(manager, 8u, &expired) == WSG_OK);
    CHECK_U32(expired, 1u);
    CHECK(wsg_replace_generation(manager, 700u, 1u, 2u, OWNER_THREAD) ==
          WSG_OK);
    spec = make_spec(700u, 2u, WSG_WAIT_RESOURCE, 88u, 0u, 0u,
                     WSG_REASON_RESOURCE_READY, 66u, 0u);
    CHECK(wsg_arm(manager, &spec, &wait_id) == WSG_OK);
    CHECK_U64(wait_id, 1u);
    event = make_event(700u, 2u, 7004u, WSG_WAIT_RESOURCE, 9u, 88u, 0u, 0u);
    CHECK(wsg_deliver_event(manager, &event, &deliver) == WSG_OK);
    CHECK(deliver.disposition == WSG_DELIVER_MATCHED);

    while (wsg_next_wake(manager, &wake) == WSG_OK) {
        CHECK(log->drain_count < 8u);
        log->wakes[log->drain_count] = wake;
        log->drain_count += 1u;
    }
    log->wake_count = manager->wake_count;
    for (i = 0u; i < manager->wake_count; ++i)
        log->wakes[i] = *wsg_wake_at(manager, i);
    log->release_count = manager->release_count;
    for (i = 0u; i < manager->release_count; ++i)
        log->releases[i] = *wsg_release_at(manager, i);
    log->snapshot = wsg_snapshot(manager);
    return 0;
}

static int case_reentry_and_deterministic_replay(void)
{
    WsgManager first;
    WsgManager second;
    ReplayLog log_first;
    ReplayLog log_second;
    uint32_t i;

    if (run_reentry_script(&first, &log_first) != 0)
        return 1;
    if (run_reentry_script(&second, &log_second) != 0)
        return 1;

    CHECK_U64(log_first.first_drain_wait_id, 1u);
    CHECK_U32(log_first.wake_count, 6u);
    CHECK_U32(log_first.release_count, 1u);
    CHECK_U32(log_first.snapshot.active_wait_total, 0u);
    CHECK_U32(log_first.snapshot.early_event_total, 0u);
    CHECK_U32(log_first.snapshot.wake_pending_total, 0u);
    CHECK_U64(log_first.snapshot.logical_tick, 9u);

    CHECK(log_first.wakes[0].outcome == WSG_OUTCOME_EVENT);
    CHECK_U64(log_first.wakes[0].wait_id, 1u);
    CHECK(log_first.wakes[1].outcome == WSG_OUTCOME_EVENT);
    CHECK_U64(log_first.wakes[1].wait_id, 2u);
    CHECK(log_first.wakes[2].outcome == WSG_OUTCOME_EVENT_EARLY);
    CHECK_U64(log_first.wakes[2].wait_id, 4u);
    CHECK(log_first.wakes[3].outcome == WSG_OUTCOME_CANCELLED);
    CHECK_U64(log_first.wakes[3].wait_id, 3u);
    CHECK(log_first.wakes[4].outcome == WSG_OUTCOME_TIMEOUT);
    CHECK_U64(log_first.wakes[4].wait_id, 5u);
    CHECK(log_first.wakes[5].outcome == WSG_OUTCOME_EVENT);
    CHECK_U64(log_first.wakes[5].wait_id, 1u);
    CHECK_U64(log_first.wakes[5].generation, 2u);
    CHECK_U32(log_first.wakes[5].resource_released, 1u);
    for (i = 0u; i < 6u; ++i)
        CHECK_U64(log_first.wakes[i].wake_seq, (uint64_t)(i + 1u));
    CHECK(log_first.releases[0].trigger == WSG_OUTCOME_EVENT);
    CHECK_U64(log_first.releases[0].generation, 2u);
    CHECK_U32(log_first.releases[0].resource_id, 88u);

    CHECK(memcmp(&log_first, &log_second, sizeof(log_first)) == 0);
    CHECK(memcmp(&log_first.snapshot, &log_second.snapshot,
                 sizeof(log_first.snapshot)) == 0);
    CHECK_U32(wsg_stats(&first)->stale_events, 0u);
    CHECK_U32(wsg_stats(&second)->stale_events, 0u);

    printf("observed reentry_order=2_then_4 deterministic=1 wakes=%u "
           "releases=%u\n",
           (unsigned)log_first.wake_count,
           (unsigned)log_first.release_count);
    return 0;
}

static int case_deadlock_and_busy_spin_checks(void)
{
    WsgManager manager;
    WsgWaitSpec spec;
    WsgWake wake;
    WsgSnapshot base;
    WsgSnapshot now;
    uint64_t wait_resource;
    uint64_t wait_timer;
    uint32_t expired = 0u;
    uint32_t i;

    CHECK(wsg_init(&manager, OWNER_THREAD) == WSG_OK);
    CHECK(wsg_bind_instance(&manager, 800u, 1u, OWNER_THREAD) == WSG_OK);
    spec = make_spec(800u, 1u, WSG_WAIT_RESOURCE, 55u, 0u, 0u,
                     WSG_REASON_RESOURCE_READY, 71u, 0u);
    CHECK(wsg_arm(&manager, &spec, &wait_resource) == WSG_OK);
    base = wsg_snapshot(&manager);

    for (i = 0u; i < 20u; ++i) {
        CHECK(wsg_advance_time(&manager, 0u, &expired) == WSG_OK);
        CHECK_U32(expired, 0u);
        CHECK(wsg_next_wake(&manager, &wake) == WSG_ERR_NOT_FOUND);
        now = wsg_snapshot(&manager);
        CHECK(memcmp(&base, &now, sizeof(base)) == 0);
    }
    CHECK_U32(wsg_active_wait_count(&manager, 800u), 1u);
    CHECK_U32(manager.wake_count, 0u);
    CHECK_U32(manager.stats.timeouts, 0u);
    CHECK_U32(manager.stats.drain_empty, 20u);

    CHECK(wsg_advance_time(&manager, 100u, &expired) == WSG_OK);
    CHECK_U32(expired, 0u);
    CHECK_U32(wsg_active_wait_count(&manager, 800u), 1u);
    CHECK_U32(manager.wake_count, 0u);

    spec = make_spec(800u, 1u, WSG_WAIT_TIMER, 1u, 0u, 0u,
                     WSG_REASON_TIMER_DEADLINE, 72u, 150u);
    CHECK(wsg_arm(&manager, &spec, &wait_timer) == WSG_OK);
    CHECK_U32(wsg_active_wait_count(&manager, 800u), 2u);
    CHECK(wsg_advance_time(&manager, 149u, &expired) == WSG_OK);
    CHECK_U32(expired, 0u);
    CHECK(wsg_advance_time(&manager, 150u, &expired) == WSG_OK);
    CHECK_U32(expired, 1u);
    CHECK_U32(wsg_active_wait_count(&manager, 800u), 1u);
    CHECK_U32(manager.wake_count, 1u);
    CHECK(wsg_wake_at(&manager, 0u)->wait_id == wait_timer);
    CHECK(wsg_wake_at(&manager, 0u)->outcome == WSG_OUTCOME_TIMEOUT);
    CHECK(wsg_next_wake(&manager, &wake) == WSG_OK);
    CHECK_U64(wake.wait_id, wait_timer);

    CHECK(wsg_cancel_wait(&manager, 800u, 1u, wait_resource, OWNER_THREAD,
                          90u) == WSG_OK);
    CHECK(wsg_next_wake(&manager, &wake) == WSG_OK);
    CHECK_U64(wake.wait_id, wait_resource);
    CHECK(wake.outcome == WSG_OUTCOME_CANCELLED);
    CHECK(wsg_next_wake(&manager, &wake) == WSG_ERR_NOT_FOUND);
    CHECK_U32(wsg_active_wait_count(&manager, 800u), 0u);
    CHECK_U32(wsg_pending_wake_count(&manager), 0u);
    CHECK_U32(manager.release_count, 1u);
    base = wsg_snapshot(&manager);
    for (i = 0u; i < 5u; ++i) {
        CHECK(wsg_advance_time(&manager, 150u, &expired) == WSG_OK);
        CHECK_U32(expired, 0u);
        now = wsg_snapshot(&manager);
        CHECK(memcmp(&base, &now, sizeof(base)) == 0);
    }
    CHECK_U32(manager.wake_count, 2u);
    CHECK_U32(manager.stats.timeouts, 1u);

    printf("observed idle_polls=25 stable=1 bounded_timeout=1 quiescent=1\n");
    return 0;
}

static int run_case(const char *name, int (*body)(void))
{
    int status;
    g_case_name = name;
    g_case_checks = 0u;
    status = body();
    if (status != 0) {
        fprintf(stderr, "RESULT FAIL case=%s\n", name);
        return 1;
    }
    g_total_checks += g_case_checks;
    printf("CASE %s PASS assertions=%u\n", name, g_case_checks);
    return 0;
}

int main(void)
{
    unsigned cases = 0u;

    ++cases;
    if (run_case("five_kinds_and_trace", case_five_kinds_and_trace) != 0)
        return 1;
    ++cases;
    if (run_case("early_arrival_all_kinds",
                 case_early_arrival_all_kinds) != 0)
        return 1;
    ++cases;
    if (run_case("concurrent_simultaneous_and_timeout_precedence",
                 case_concurrent_simultaneous_and_timeout_precedence) != 0)
        return 1;
    ++cases;
    if (run_case("timeout_cancel_and_duplicate",
                 case_timeout_cancel_and_duplicate) != 0)
        return 1;
    ++cases;
    if (run_case("generation_isolation_releases",
                 case_generation_isolation_releases) != 0)
        return 1;
    ++cases;
    if (run_case("validation_wrong_thread_and_capacity",
                 case_validation_wrong_thread_and_capacity) != 0)
        return 1;
    ++cases;
    if (run_case("reentry_and_deterministic_replay",
                 case_reentry_and_deterministic_replay) != 0)
        return 1;
    ++cases;
    if (run_case("deadlock_and_busy_spin_checks",
                 case_deadlock_and_busy_spin_checks) != 0)
        return 1;

    printf("WSG_WAIT_FIXTURE PASS cases=%u assertions=%u\n", cases,
           g_total_checks);
    return 0;
}
