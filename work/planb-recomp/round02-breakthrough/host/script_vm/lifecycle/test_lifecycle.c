#include "edge_input.h"
#include "inflight_drain.h"

#include <stdio.h>
#include <string.h>

static unsigned g_cases = 0u;
static unsigned g_assertions = 0u;
static unsigned g_failures = 0u;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_assertions += 1u;                                                  \
        if (!(cond)) {                                                       \
            g_failures += 1u;                                                \
            printf("  FAIL line %d: %s\n", __LINE__, #cond);                 \
        }                                                                    \
    } while (0)

static void begin_case(const char *name)
{
    g_cases += 1u;
    printf("CASE %s\n", name);
}

static EdiOrigin make_edi_origin(uint64_t script_id, uint64_t script_version,
                                 uint64_t statement_no)
{
    EdiOrigin origin;
    origin.script_id = script_id;
    origin.script_version = script_version;
    origin.statement_no = statement_no;
    return origin;
}

static DrOrigin make_dr_origin(uint64_t script_id, uint64_t script_version,
                               uint64_t statement_no)
{
    DrOrigin origin;
    origin.script_id = script_id;
    origin.script_version = script_version;
    origin.statement_no = statement_no;
    return origin;
}

static EdiInput make_edi_input(uint64_t input_id, uint64_t instance_id,
                               uint64_t generation, uint64_t caller_thread,
                               uint64_t logical_tick, EdiOrigin origin)
{
    EdiInput input;
    memset(&input, 0, sizeof(input));
    input.input_id = input_id;
    input.instance_id = instance_id;
    input.generation = generation;
    input.caller_thread = caller_thread;
    input.logical_tick = logical_tick;
    input.key_mask = 1u;
    input.origin = origin;
    return input;
}

static EdiInstanceSpec make_edi_spec(uint64_t instance_id, uint64_t generation,
                                     uint64_t caller_thread, EdiPhase phase,
                                     EdiOrigin origin)
{
    EdiInstanceSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.instance_id = instance_id;
    spec.generation = generation;
    spec.caller_thread = caller_thread;
    spec.phase = phase;
    spec.origin = origin;
    return spec;
}

static DrAcquireSpec make_acquire_spec(uint64_t request_id,
                                       uint64_t instance_id,
                                       uint64_t generation,
                                       uint64_t branch_id,
                                       uint64_t caller_thread,
                                       DrHandleKind kind,
                                       DrOrigin origin,
                                       uint64_t logical_tick)
{
    DrAcquireSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.request_id = request_id;
    spec.instance_id = instance_id;
    spec.generation = generation;
    spec.branch_id = branch_id;
    spec.caller_thread = caller_thread;
    spec.kind = kind;
    spec.origin = origin;
    spec.logical_tick = logical_tick;
    return spec;
}

static DrPresentSpec make_present_spec(uint64_t event_id, uint64_t instance_id,
                                       uint64_t generation,
                                       uint64_t caller_thread,
                                       uint64_t logical_tick,
                                       uint64_t content_id, DrOrigin origin)
{
    DrPresentSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.event_id = event_id;
    spec.instance_id = instance_id;
    spec.generation = generation;
    spec.caller_thread = caller_thread;
    spec.logical_tick = logical_tick;
    spec.content_id = content_id;
    spec.origin = origin;
    return spec;
}

static DrDrainRequest make_drain_request(uint64_t drain_id,
                                         DrDrainReason reason,
                                         uint64_t caller_thread,
                                         uint64_t instance_id,
                                         uint64_t generation,
                                         DrOrigin origin,
                                         uint64_t logical_tick,
                                         uint64_t deadline_tick)
{
    DrDrainRequest request;
    memset(&request, 0, sizeof(request));
    request.drain_id = drain_id;
    request.reason = reason;
    request.caller_thread = caller_thread;
    request.scope_instance_id = instance_id;
    request.scope_generation = generation;
    request.origin = origin;
    request.logical_tick = logical_tick;
    request.deadline_tick = deadline_tick;
    return request;
}

/* ------------------------------------------------------------------------- */
/* Ticket 34: cross-scene edge input isolation                               */
/* ------------------------------------------------------------------------- */

static void test_edge_load_wait_isolation(void)
{
    EdiManager m;
    EdiInstanceSpec spec;
    EdiInput input;
    EdiDeliverResult out;
    EdiInstanceView old_view;
    EdiInstanceView restored_view;
    const EdiRecord *record;
    const EdiStats *stats;

    begin_case("edge_load_wait_isolation");
    CHECK(edi_init(&m, 7001u) == EDI_OK);

    spec = make_edi_spec(10u, 1u, 7001u, EDI_PHASE_DIALOGUE_WAIT,
                         make_edi_origin(100u, 1u, 200u));
    CHECK(edi_activate(&m, &spec) == EDI_OK);
    spec = make_edi_spec(20u, 1u, 7001u, EDI_PHASE_LOAD_WAIT,
                         make_edi_origin(100u, 2u, 500u));
    CHECK(edi_activate(&m, &spec) == EDI_OK);
    /* Activation never steals the existing queue owner. */
    CHECK(m.queue_owner.instance_id == 10u);
    CHECK(m.queue_owner.generation == 1u);

    input = make_edi_input(1000u, 20u, 1u, 7001u, 100u,
                           make_edi_origin(100u, 2u, 500u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_WRONG_FOCUS);
    CHECK(out.state_writes == 0u);
    CHECK(out.visible_output_id == 0u);
    CHECK(out.queue_owner_preserved == 1u);
    CHECK(m.queue_owner.instance_id == 10u);
    CHECK(edi_instance_view(&m, 20u, &restored_view) != 0);
    CHECK(restored_view.sentence_no == 500u);
    CHECK(restored_view.consume_count == 0u);

    CHECK(edi_set_focus(&m, 20u, 1u, 7001u) == EDI_OK);
    input = make_edi_input(1001u, 20u, 1u, 7001u, 101u,
                           make_edi_origin(100u, 2u, 500u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_CONSUMED);
    CHECK(out.state_writes == 1u);
    CHECK(out.consume_seq == 1u);
    CHECK(out.next_sentence_no == 501u);
    CHECK(out.visible_output_id == 501u);
    CHECK(out.queue_owner_preserved == 1u);
    CHECK(edi_instance_view(&m, 20u, &restored_view) != 0);
    CHECK(restored_view.sentence_no == 501u);
    CHECK(restored_view.phase == EDI_PHASE_DIALOGUE_WAIT);
    CHECK(restored_view.consume_count == 1u);
    CHECK(edi_instance_view(&m, 10u, &old_view) != 0);
    CHECK(old_view.sentence_no == 200u);
    CHECK(old_view.consume_count == 0u);
    CHECK(old_view.phase == EDI_PHASE_DIALOGUE_WAIT);
    record = edi_find_record(&m, 1001u);
    CHECK(record != NULL);
    if (record != NULL) {
        CHECK(record->input_id == 1001u);
        CHECK(record->caller_thread == 7001u);
        CHECK(record->origin.script_id == 100u);
        CHECK(record->origin.script_version == 2u);
        CHECK(record->origin.statement_no == 500u);
        CHECK(record->phase_before == EDI_PHASE_LOAD_WAIT);
        CHECK(record->phase_after == EDI_PHASE_DIALOGUE_WAIT);
        CHECK(record->sentence_before == 500u);
        CHECK(record->sentence_after == 501u);
        CHECK(record->visible_output_id == 501u);
        CHECK(record->disposition == EDI_CONSUMED);
        CHECK(record->state_writes == 1u);
        CHECK(record->queue_owner_preserved == 1u);
    }

    input = make_edi_input(1002u, 20u, 1u, 7001u, 102u,
                           make_edi_origin(100u, 2u, 501u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_CONSUMED);
    CHECK(out.consume_seq == 2u);
    CHECK(out.next_sentence_no == 502u);
    CHECK(out.visible_output_id == 502u);
    CHECK(edi_instance_view(&m, 20u, &restored_view) != 0);
    CHECK(restored_view.sentence_no == 502u);
    CHECK(restored_view.consume_count == 2u);

    /* Duplicate edge at the load boundary must not push a second line. */
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_DUPLICATE);
    CHECK(out.state_writes == 0u);
    CHECK(out.consume_seq == 0u);
    CHECK(out.visible_output_id == 0u);
    CHECK(out.queue_owner_preserved == 1u);
    CHECK(edi_instance_view(&m, 20u, &restored_view) != 0);
    CHECK(restored_view.sentence_no == 502u);
    CHECK(restored_view.consume_count == 2u);
    record = edi_find_record(&m, 1002u);
    CHECK(record != NULL);
    if (record != NULL) {
        CHECK(record->disposition == EDI_IGNORED_DUPLICATE);
        CHECK(record->state_writes == 0u);
        CHECK(record->origin.statement_no == 501u);
    }
    record = edi_record_at(&m, 2u);
    CHECK(record != NULL);
    if (record != NULL) {
        CHECK(record->input_id == 1002u);
        CHECK(record->disposition == EDI_CONSUMED);
        CHECK(record->origin.statement_no == 501u);
        CHECK(record->state_writes == 1u);
    }
    stats = edi_stats(&m);
    CHECK(stats != NULL);
    if (stats != NULL) {
        CHECK(stats->consumed == 2u);
        CHECK(stats->consumed_load == 1u);
        CHECK(stats->consumed_dialogue == 1u);
        CHECK(stats->duplicate == 1u);
        CHECK(stats->wrong_focus == 1u);
    }
}

static void test_edge_voice_wait_boundary(void)
{
    EdiManager m;
    EdiInstanceSpec spec;
    EdiInput input;
    EdiDeliverResult out;
    EdiInstanceView view_a;
    EdiInstanceView view_b;
    const EdiRecord *record;
    const EdiStats *stats;

    begin_case("edge_voice_wait_boundary");
    CHECK(edi_init(&m, 7002u) == EDI_OK);
    spec = make_edi_spec(30u, 3u, 7002u, EDI_PHASE_VOICE_WAIT,
                         make_edi_origin(30u, 3u, 300u));
    CHECK(edi_activate(&m, &spec) == EDI_OK);
    CHECK(m.queue_owner.instance_id == 30u);
    CHECK(m.queue_owner.generation == 3u);

    input = make_edi_input(2001u, 30u, 3u, 7002u, 2000u,
                           make_edi_origin(30u, 3u, 300u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_CONSUMED);
    CHECK(out.consume_seq == 1u);
    CHECK(out.next_sentence_no == 301u);
    CHECK(out.visible_output_id == 301u);
    CHECK(edi_instance_view(&m, 30u, &view_a) != 0);
    CHECK(view_a.sentence_no == 301u);
    CHECK(view_a.consume_count == 1u);
    CHECK(view_a.phase == EDI_PHASE_DIALOGUE_WAIT);
    /* Single edge advances exactly one sentence, never two. */
    CHECK(view_a.sentence_no != 302u);
    record = edi_find_record(&m, 2001u);
    CHECK(record != NULL);
    if (record != NULL) {
        CHECK(record->phase_before == EDI_PHASE_VOICE_WAIT);
        CHECK(record->phase_after == EDI_PHASE_DIALOGUE_WAIT);
        CHECK(record->sentence_before == 300u);
        CHECK(record->sentence_after == 301u);
        CHECK(record->state_writes == 1u);
    }

    /* Duplicate voice-boundary edge is ignored with zero writes. */
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_DUPLICATE);
    CHECK(out.state_writes == 0u);
    CHECK(edi_instance_view(&m, 30u, &view_a) != 0);
    CHECK(view_a.sentence_no == 301u);
    CHECK(view_a.consume_count == 1u);

    /* Wrong original statement/version cannot consume or silently advance. */
    input = make_edi_input(2002u, 30u, 3u, 7002u, 2002u,
                           make_edi_origin(30u, 3u, 299u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_ORIGIN_MISMATCH);
    CHECK(out.state_writes == 0u);
    input = make_edi_input(2003u, 30u, 3u, 7002u, 2003u,
                           make_edi_origin(30u, 4u, 301u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_ORIGIN_MISMATCH);
    CHECK(out.state_writes == 0u);
    CHECK(edi_instance_view(&m, 30u, &view_a) != 0);
    CHECK(view_a.sentence_no == 301u);
    CHECK(view_a.consume_count == 1u);

    /* Stale/future generation and wrong thread are rejected safely. */
    input = make_edi_input(2004u, 30u, 2u, 7002u, 2004u,
                           make_edi_origin(30u, 3u, 301u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_STALE_GENERATION);
    CHECK(out.state_writes == 0u);
    input = make_edi_input(2005u, 30u, 4u, 7002u, 2005u,
                           make_edi_origin(30u, 3u, 301u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_FUTURE_GENERATION);
    CHECK(out.state_writes == 0u);
    input = make_edi_input(2006u, 30u, 3u, 9999u, 2006u,
                           make_edi_origin(30u, 3u, 301u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_WRONG_THREAD);
    CHECK(out.state_writes == 0u);
    CHECK(edi_instance_view(&m, 30u, &view_a) != 0);
    CHECK(view_a.sentence_no == 301u);
    CHECK(view_a.consume_count == 1u);

    /* A second instance exists but does not own input until focused. */
    spec = make_edi_spec(31u, 1u, 7002u, EDI_PHASE_DIALOGUE_WAIT,
                         make_edi_origin(31u, 1u, 700u));
    CHECK(edi_activate(&m, &spec) == EDI_OK);
    input = make_edi_input(2007u, 31u, 1u, 7002u, 2007u,
                           make_edi_origin(31u, 1u, 700u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_WRONG_FOCUS);
    CHECK(out.state_writes == 0u);
    CHECK(out.queue_owner_preserved == 1u);
    CHECK(edi_instance_view(&m, 31u, &view_b) != 0);
    CHECK(view_b.sentence_no == 700u);
    CHECK(view_b.consume_count == 0u);

    CHECK(edi_set_focus(&m, 31u, 1u, 7002u) == EDI_OK);
    input = make_edi_input(2008u, 31u, 1u, 7002u, 2008u,
                           make_edi_origin(31u, 1u, 700u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_CONSUMED);
    CHECK(out.consume_seq == 2u);
    CHECK(out.next_sentence_no == 701u);
    CHECK(out.visible_output_id == 701u);
    CHECK(edi_instance_view(&m, 31u, &view_b) != 0);
    CHECK(view_b.sentence_no == 701u);
    CHECK(edi_instance_view(&m, 30u, &view_a) != 0);
    CHECK(view_a.sentence_no == 301u);

    /* Return focus to 30: next press at the next line advances one step. */
    CHECK(edi_set_focus(&m, 30u, 3u, 7002u) == EDI_OK);
    input = make_edi_input(2009u, 30u, 3u, 7002u, 2009u,
                           make_edi_origin(30u, 3u, 301u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_CONSUMED);
    CHECK(out.consume_seq == 3u);
    CHECK(out.next_sentence_no == 302u);
    CHECK(out.visible_output_id == 302u);
    CHECK(edi_instance_view(&m, 30u, &view_a) != 0);
    CHECK(view_a.sentence_no == 302u);
    CHECK(view_a.consume_count == 2u);

    stats = edi_stats(&m);
    CHECK(stats != NULL);
    if (stats != NULL) {
        CHECK(stats->consumed == 3u);
        CHECK(stats->consumed_voice == 1u);
        CHECK(stats->consumed_dialogue == 2u);
        CHECK(stats->duplicate == 1u);
        CHECK(stats->origin_mismatch == 2u);
        CHECK(stats->stale_generation == 1u);
        CHECK(stats->future_generation == 1u);
        CHECK(stats->wrong_thread == 1u);
        CHECK(stats->wrong_focus == 1u);
    }
}

static void test_edge_transition_last_frame(void)
{
    EdiManager m;
    EdiInstanceSpec spec;
    EdiInput input;
    EdiDeliverResult out;
    EdiInstanceView transition_view;
    EdiInstanceView next_view;
    EdiInstanceView same_id_view;
    const EdiStats *stats;

    begin_case("edge_transition_last_frame");
    CHECK(edi_init(&m, 7003u) == EDI_OK);

    /* Transition owner is old scene instance 40/gen5; next scene 41/gen1
     * is already registered but must not receive the last-frame press. */
    spec = make_edi_spec(40u, 5u, 7003u, EDI_PHASE_TRANSITION_LAST_FRAME,
                         make_edi_origin(40u, 5u, 400u));
    CHECK(edi_activate(&m, &spec) == EDI_OK);
    spec = make_edi_spec(41u, 1u, 7003u, EDI_PHASE_DIALOGUE_WAIT,
                         make_edi_origin(41u, 1u, 700u));
    CHECK(edi_activate(&m, &spec) == EDI_OK);

    input = make_edi_input(3000u, 41u, 1u, 7003u, 3000u,
                           make_edi_origin(41u, 1u, 700u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_WRONG_FOCUS);
    CHECK(out.state_writes == 0u);
    CHECK(edi_instance_view(&m, 41u, &next_view) != 0);
    CHECK(next_view.sentence_no == 700u);
    CHECK(next_view.consume_count == 0u);

    input = make_edi_input(3001u, 40u, 5u, 7003u, 3001u,
                           make_edi_origin(40u, 5u, 400u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_CONSUMED);
    CHECK(out.consume_seq == 1u);
    CHECK(out.next_sentence_no == 401u);
    CHECK(out.visible_output_id == 401u);
    CHECK(edi_instance_view(&m, 40u, &transition_view) != 0);
    CHECK(transition_view.phase == EDI_PHASE_DIALOGUE_WAIT);
    CHECK(transition_view.sentence_no == 401u);
    CHECK(transition_view.consume_count == 1u);
    CHECK(edi_instance_view(&m, 41u, &next_view) != 0);
    CHECK(next_view.sentence_no == 700u);
    CHECK(next_view.consume_count == 0u);

    /* Same instance id, new generation after transition release. */
    spec = make_edi_spec(50u, 1u, 7003u, EDI_PHASE_TRANSITION_LAST_FRAME,
                         make_edi_origin(50u, 1u, 900u));
    CHECK(edi_activate(&m, &spec) == EDI_OK);
    CHECK(edi_set_focus(&m, 50u, 1u, 7003u) == EDI_OK);
    input = make_edi_input(3002u, 50u, 1u, 7003u, 3002u,
                           make_edi_origin(50u, 1u, 900u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_CONSUMED);
    CHECK(out.consume_seq == 2u);
    CHECK(out.next_sentence_no == 901u);

    spec = make_edi_spec(50u, 2u, 7003u, EDI_PHASE_DIALOGUE_WAIT,
                         make_edi_origin(50u, 2u, 1000u));
    CHECK(edi_activate(&m, &spec) == EDI_OK);
    CHECK(m.queue_owner.instance_id == 50u);
    CHECK(m.queue_owner.generation == 1u);

    input = make_edi_input(3003u, 50u, 1u, 7003u, 3003u,
                           make_edi_origin(50u, 1u, 901u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_STALE_GENERATION);
    CHECK(out.state_writes == 0u);
    CHECK(out.queue_owner_preserved == 1u);
    CHECK(edi_instance_view(&m, 50u, &same_id_view) != 0);
    CHECK(same_id_view.generation == 2u);
    CHECK(same_id_view.sentence_no == 1000u);
    CHECK(same_id_view.consume_count == 0u);

    CHECK(edi_set_focus(&m, 50u, 2u, 7003u) == EDI_OK);
    input = make_edi_input(3004u, 50u, 2u, 7003u, 3004u,
                           make_edi_origin(50u, 1u, 901u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_ORIGIN_MISMATCH);
    CHECK(out.state_writes == 0u);
    CHECK(edi_instance_view(&m, 50u, &same_id_view) != 0);
    CHECK(same_id_view.sentence_no == 1000u);
    CHECK(same_id_view.consume_count == 0u);

    input = make_edi_input(3005u, 50u, 2u, 7003u, 3005u,
                           make_edi_origin(50u, 2u, 1000u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_CONSUMED);
    CHECK(out.consume_seq == 3u);
    CHECK(out.next_sentence_no == 1001u);
    CHECK(out.visible_output_id == 1001u);
    CHECK(edi_instance_view(&m, 50u, &same_id_view) != 0);
    CHECK(same_id_view.sentence_no == 1001u);
    CHECK(same_id_view.consume_count == 1u);

    /* Retired old transition target cannot be revived or hit new scene. */
    CHECK(edi_retire(&m, 40u, 5u, 7003u) == EDI_OK);
    CHECK(edi_set_focus(&m, 41u, 1u, 7003u) == EDI_OK);
    input = make_edi_input(3006u, 40u, 5u, 7003u, 3006u,
                           make_edi_origin(40u, 5u, 400u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_UNKNOWN_INSTANCE);
    CHECK(out.state_writes == 0u);
    CHECK(out.queue_owner_preserved == 1u);
    input = make_edi_input(3007u, 41u, 1u, 7003u, 3007u,
                           make_edi_origin(41u, 1u, 700u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_CONSUMED);
    CHECK(out.consume_seq == 4u);
    CHECK(out.next_sentence_no == 701u);
    CHECK(out.visible_output_id == 701u);
    CHECK(edi_instance_view(&m, 41u, &next_view) != 0);
    CHECK(next_view.sentence_no == 701u);
    CHECK(next_view.consume_count == 1u);

    stats = edi_stats(&m);
    CHECK(stats != NULL);
    if (stats != NULL) {
        CHECK(stats->consumed_transition == 2u);
        CHECK(stats->consumed_dialogue == 2u);
        CHECK(stats->stale_generation == 1u);
        CHECK(stats->origin_mismatch == 1u);
        CHECK(stats->retirements == 2u);
        CHECK(stats->unknown_instance == 1u);
    }
}

static void test_edge_guards_and_api(void)
{
    EdiManager m;
    EdiInstanceSpec spec;
    EdiInput input;
    EdiDeliverResult out;
    EdiInstanceView view;
    const EdiRecord *record;
    const EdiStats *stats;
    uint32_t i;

    begin_case("edge_guards_and_api");
    CHECK(edi_init(NULL, 7004u) == EDI_ERR_NULL_ARGUMENT);
    CHECK(edi_init(&m, 0u) == EDI_ERR_BAD_PARAMS);
    memset(&m, 0, sizeof(m));
    CHECK(edi_activate(&m, &spec) == EDI_ERR_NOT_INITIALIZED);
    CHECK(edi_deliver(&m, &input, &out) == EDI_ERR_NOT_INITIALIZED);
    CHECK(edi_init(&m, 7004u) == EDI_OK);
    CHECK(edi_last_record(&m) == NULL);
    CHECK(edi_record_at(&m, 0u) == NULL);
    CHECK(edi_stats(&m) != NULL);
    CHECK(edi_instance_view(&m, 1u, &view) == 0);

    spec = make_edi_spec(60u, 1u, 7004u, EDI_PHASE_DIALOGUE_WAIT,
                         make_edi_origin(60u, 1u, 600u));
    CHECK(edi_activate(&m, &spec) == EDI_OK);
    CHECK(edi_activate(&m, NULL) == EDI_ERR_NULL_ARGUMENT);
    CHECK(edi_activate(&m, &spec) == EDI_ERR_GENERATION_REGRESSION);
    spec.generation = 0u;
    CHECK(edi_activate(&m, &spec) == EDI_ERR_BAD_PARAMS);
    spec = make_edi_spec(61u, 1u, 9999u, EDI_PHASE_DIALOGUE_WAIT,
                         make_edi_origin(61u, 1u, 610u));
    CHECK(edi_activate(&m, &spec) == EDI_ERR_WRONG_THREAD);
    spec = make_edi_spec(61u, 1u, 7004u, EDI_PHASE_IDLE,
                         make_edi_origin(61u, 1u, 610u));
    CHECK(edi_activate(&m, &spec) == EDI_ERR_BAD_PHASE);
    spec.phase = EDI_PHASE_DIALOGUE_WAIT;
    spec.origin.statement_no = 0u;
    CHECK(edi_activate(&m, &spec) == EDI_ERR_BAD_ORIGIN);

    CHECK(edi_set_phase(&m, 60u, 2u, EDI_PHASE_VOICE_WAIT, 7004u) ==
          EDI_ERR_GENERATION_MISMATCH);
    CHECK(edi_set_phase(&m, 77u, 1u, EDI_PHASE_VOICE_WAIT, 7004u) ==
          EDI_ERR_INSTANCE_NOT_FOUND);
    CHECK(edi_set_phase(&m, 60u, 1u, EDI_PHASE_IDLE, 7004u) ==
          EDI_ERR_BAD_PHASE);
    CHECK(edi_set_phase(&m, 60u, 1u, EDI_PHASE_VOICE_WAIT, 9999u) ==
          EDI_ERR_WRONG_THREAD);
    CHECK(edi_set_phase(&m, 60u, 1u, EDI_PHASE_VOICE_WAIT, 7004u) == EDI_OK);
    CHECK(edi_set_focus(&m, 60u, 2u, 7004u) == EDI_ERR_GENERATION_MISMATCH);
    CHECK(edi_set_focus(&m, 60u, 1u, 7004u) == EDI_OK);
    CHECK(edi_retire(&m, 60u, 2u, 7004u) == EDI_ERR_GENERATION_MISMATCH);
    CHECK(edi_retire(&m, 60u, 1u, 9999u) == EDI_ERR_WRONG_THREAD);

    CHECK(edi_deliver(&m, NULL, &out) == EDI_ERR_NULL_ARGUMENT);
    input = make_edi_input(0u, 60u, 1u, 7004u, 1u,
                           make_edi_origin(60u, 1u, 600u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_ERR_BAD_PARAMS);
    CHECK(edi_last_record(&m) == NULL);

    /* Unassociated edge preserves current queue owner and writes nothing. */
    input = make_edi_input(4001u, 0u, 0u, 7004u, 4001u,
                           make_edi_origin(60u, 1u, 600u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_UNASSOCIATED);
    CHECK(out.state_writes == 0u);
    CHECK(out.queue_owner_preserved == 1u);
    CHECK(m.queue_owner.instance_id == 60u);
    CHECK(m.queue_owner.generation == 1u);
    record = edi_find_record(&m, 4001u);
    CHECK(record != NULL);
    if (record != NULL) {
        CHECK(record->origin.statement_no == 600u);
        CHECK(record->caller_thread == 7004u);
        CHECK(record->state_writes == 0u);
    }

    /* Phase rejection: completed instance does not consume input. */
    CHECK(edi_set_phase(&m, 60u, 1u, EDI_PHASE_COMPLETED, 7004u) == EDI_OK);
    input = make_edi_input(4002u, 60u, 1u, 7004u, 4002u,
                           make_edi_origin(60u, 1u, 600u));
    CHECK(edi_deliver(&m, &input, &out) == EDI_OK);
    CHECK(out.disposition == EDI_IGNORED_PHASE);
    CHECK(out.state_writes == 0u);
    CHECK(edi_instance_view(&m, 60u, &view) != 0);
    CHECK(view.sentence_no == 600u);
    CHECK(view.consume_count == 0u);

    /* Ring query sanity across all appended records. */
    for (i = 0u; i < m.record_count; ++i) {
        record = edi_record_at(&m, i);
        CHECK(record != NULL);
        if (record != NULL) {
            if (record->disposition == EDI_CONSUMED) {
                CHECK(record->state_writes == 1u);
                CHECK(record->sentence_after == record->sentence_before + 1u);
                CHECK(record->visible_output_id == record->sentence_after);
                CHECK(record->consume_seq != 0u);
            } else {
                CHECK(record->state_writes == 0u);
                CHECK(record->consume_seq == 0u);
                CHECK(record->visible_output_id == 0u);
            }
        }
    }
    CHECK(edi_record_at(&m, m.record_count) == NULL);
    stats = edi_stats(&m);
    CHECK(stats != NULL);
    if (stats != NULL) {
        CHECK(stats->unassociated == 1u);
        CHECK(stats->phase_rejected == 1u);
        CHECK(stats->focus_switches == 1u);
        CHECK(stats->phase_changes == 2u);
    }
}

/* ------------------------------------------------------------------------- */
/* Ticket 35: in-flight resource drain and normal exit                       */
/* ------------------------------------------------------------------------- */

static void test_drain_scene_switch_delayed_access(void)
{
    DrManager m;
    DrAcquireSpec acquire;
    DrDrainRequest drain;
    DrPresentSpec present;
    DrPresentResult present_out;
    DrCompleteResult complete_out;
    DrCompletion completion;
    DrSnapshot snap;
    DrOrigin origin;
    const DrDrainRecord *drain_record;
    const DrHandle *handle;
    const DrEvent *event;
    const DrStats *stats;
    uint64_t h1 = 0u;
    uint64_t h2 = 0u;
    uint64_t h3 = 0u;

    begin_case("drain_scene_switch_delayed_access");
    CHECK(dr_init(&m, 9001u) == DR_OK);
    origin = make_dr_origin(1u, 1u, 10u);
    CHECK(dr_open_generation(&m, 1u, 1u, 11u, 9001u, &origin) == DR_OK);
    dr_snapshot(&m, &snap);
    CHECK(snap.current_generation == 1u);
    CHECK(snap.current_instance_id == 1u);
    CHECK(snap.selected_branch_id == 11u);
    CHECK(snap.gate_open == 1u);
    CHECK(snap.active_handles == 0u);
    CHECK(snap.peak_handles == 0u);
    CHECK(snap.residual_handles == 0u);
    CHECK(snap.exited == 0u);

    acquire = make_acquire_spec(5001u, 1u, 1u, 11u, 9001u,
                                DR_HANDLE_RESOURCE,
                                make_dr_origin(1u, 1u, 20u), 100u);
    CHECK(dr_acquire(&m, &acquire, &h1) == DR_OK);
    CHECK(h1 == 1u);

    /* Unselected branch cannot prepare a resource or consume a handle id. */
    acquire = make_acquire_spec(5002u, 1u, 1u, 12u, 9001u,
                                DR_HANDLE_RESOURCE,
                                make_dr_origin(1u, 1u, 21u), 101u);
    CHECK(dr_acquire(&m, &acquire, NULL) == DR_ERR_UNSELECTED_BRANCH);

    acquire = make_acquire_spec(5003u, 1u, 1u, 11u, 9001u,
                                DR_HANDLE_AUDIO,
                                make_dr_origin(1u, 1u, 22u), 102u);
    CHECK(dr_acquire(&m, &acquire, &h2) == DR_OK);
    CHECK(h2 == 2u);

    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 2u);
    CHECK(snap.peak_handles == 2u);
    CHECK(snap.residual_handles == 2u);
    CHECK(snap.total_handles == 2u);
    stats = dr_stats(&m);
    CHECK(stats != NULL);
    if (stats != NULL) {
        CHECK(stats->acquired == 2u);
        CHECK(stats->acquire_branch_rejects == 1u);
        CHECK(stats->peak_handles == 2u);
    }

    drain = make_drain_request(6001u, DR_REASON_SCENE_SWITCH, 9001u,
                               1u, 1u, make_dr_origin(1u, 1u, 23u),
                               200u, 0u);
    CHECK(dr_begin_drain(&m, &drain) == DR_OK);
    dr_snapshot(&m, &snap);
    CHECK(snap.gate_open == 0u);
    CHECK(snap.drain_active == 1u);
    CHECK(snap.active_drain_id == 6001u);
    CHECK(snap.last_drain_id == 6001u);
    CHECK(snap.last_drain_result == DR_DRAIN_PENDING);
    CHECK(snap.active_handles == 2u);
    CHECK(snap.peak_handles == 2u);
    CHECK(snap.residual_handles == 2u);
    drain_record = dr_find_drain(&m, 6001u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL) {
        CHECK(drain_record->reason == DR_REASON_SCENE_SWITCH);
        CHECK(drain_record->result == DR_DRAIN_PENDING);
        CHECK(drain_record->active_at_begin == 2u);
        CHECK(drain_record->residual_after == 2u);
        CHECK(drain_record->gate_closed_first == 1u);
        CHECK(drain_record->begin_tick == 200u);
        CHECK(drain_record->end_tick == 0u);
    }

    /* First stop accepting new work after the drain begins. */
    acquire = make_acquire_spec(5004u, 1u, 1u, 11u, 9001u,
                                DR_HANDLE_WAIT,
                                make_dr_origin(1u, 1u, 24u), 201u);
    CHECK(dr_acquire(&m, &acquire, NULL) == DR_ERR_GATE_CLOSED);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 2u);
    CHECK(snap.total_handles == 2u);

    /* Old generation cannot present while draining. */
    present = make_present_spec(7001u, 1u, 1u, 9001u, 202u, 111u,
                                make_dr_origin(1u, 1u, 24u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_REJECTED_DRAINING);
    CHECK(present_out.state_writes == 0u);
    CHECK(present_out.visible_output_id == 0u);
    CHECK(present_out.visible_outputs_total == 0u);
    dr_snapshot(&m, &snap);
    CHECK(snap.visible_outputs == 0u);

    /* Deliberately delayed final access is still valid and does not release. */
    CHECK(dr_access(&m, h1, 1u, 9001u, 203u) == DR_OK);
    handle = dr_find_handle(&m, h1);
    CHECK(handle != NULL);
    if (handle != NULL) {
        CHECK(handle->state == DR_HANDLE_ACTIVE);
        CHECK(handle->access_count == 1u);
        CHECK(handle->last_access_tick == 203u);
        CHECK(handle->drain_id == 6001u);
    }
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 2u);
    CHECK(snap.residual_handles == 2u);
    drain_record = dr_find_drain(&m, 6001u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL)
        CHECK(drain_record->result == DR_DRAIN_PENDING);

    /* First in-flight completion releases only its own handle. */
    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8001u;
    completion.handle_id = h1;
    completion.generation = 1u;
    completion.caller_thread = 9001u;
    completion.logical_tick = 204u;
    completion.result_code = DR_RESULT_OK;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_RELEASED);
    CHECK(complete_out.released == 1u);
    CHECK(complete_out.state_writes == 1u);
    CHECK(complete_out.active_after == 1u);
    CHECK(complete_out.residual_after == 1u);
    CHECK(complete_out.drain_id == 6001u);
    handle = dr_find_handle(&m, h1);
    CHECK(handle != NULL);
    if (handle != NULL) {
        CHECK(handle->state == DR_HANDLE_RELEASED);
        CHECK(handle->release_tick == 204u);
        CHECK(handle->result_code == DR_RESULT_OK);
        CHECK(handle->release_seq == 1u);
    }
    drain_record = dr_find_drain(&m, 6001u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL) {
        CHECK(drain_record->result == DR_DRAIN_PENDING);
        CHECK(drain_record->completed_count == 1u);
        CHECK(drain_record->residual_after == 1u);
    }

    /* Access after release is rejected without touching the old handle. */
    CHECK(dr_access(&m, h1, 1u, 9001u, 205u) == DR_ERR_RELEASED);
    stats = dr_stats(&m);
    CHECK(stats != NULL);
    if (stats != NULL)
        CHECK(stats->access_after_release == 1u);

    /* Final in-flight completion finishes the drain with residual zero. */
    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8002u;
    completion.handle_id = h2;
    completion.generation = 1u;
    completion.caller_thread = 9001u;
    completion.logical_tick = 206u;
    completion.result_code = DR_RESULT_FAILED;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_RELEASED);
    CHECK(complete_out.active_after == 0u);
    CHECK(complete_out.residual_after == 0u);
    dr_snapshot(&m, &snap);
    CHECK(snap.drain_active == 0u);
    CHECK(snap.gate_open == 0u);
    CHECK(snap.last_drain_result == DR_DRAINED);
    CHECK(snap.active_handles == 0u);
    CHECK(snap.residual_handles == 0u);
    CHECK(snap.peak_handles == 2u);
    drain_record = dr_find_drain(&m, 6001u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL) {
        CHECK(drain_record->result == DR_DRAINED);
        CHECK(drain_record->end_tick == 206u);
        CHECK(drain_record->completed_count == 2u);
        CHECK(drain_record->residual_after == 0u);
        CHECK(drain_record->late_discarded == 0u);
    }

    /* Late duplicate completion is discarded and cannot alter residual. */
    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8003u;
    completion.handle_id = h1;
    completion.generation = 1u;
    completion.caller_thread = 9001u;
    completion.logical_tick = 207u;
    completion.result_code = DR_RESULT_OK;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_DISCARDED_RELEASED);
    CHECK(complete_out.state_writes == 0u);
    CHECK(complete_out.released == 0u);
    CHECK(complete_out.active_after == 0u);
    CHECK(complete_out.residual_after == 0u);
    drain_record = dr_find_drain(&m, 6001u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL)
        CHECK(drain_record->late_discarded == 1u);

    /* Open the next generation only after the drain is complete. */
    origin = make_dr_origin(1u, 2u, 50u);
    CHECK(dr_open_generation(&m, 1u, 2u, 22u, 9001u, &origin) == DR_OK);
    dr_snapshot(&m, &snap);
    CHECK(snap.current_generation == 2u);
    CHECK(snap.selected_branch_id == 22u);
    CHECK(snap.gate_open == 1u);
    CHECK(snap.active_handles == 0u);
    CHECK(snap.peak_handles == 2u);

    present = make_present_spec(7002u, 1u, 2u, 9001u, 208u, 222u,
                                make_dr_origin(1u, 2u, 50u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_SHOWN);
    CHECK(present_out.state_writes == 1u);
    CHECK(present_out.visible_output_id == 222u);
    CHECK(present_out.visible_outputs_total == 1u);

    present = make_present_spec(7003u, 1u, 1u, 9001u, 209u, 223u,
                                make_dr_origin(1u, 1u, 23u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_REJECTED_STALE_GENERATION);
    CHECK(present_out.state_writes == 0u);
    CHECK(present_out.visible_output_id == 0u);
    CHECK(present_out.visible_outputs_total == 1u);

    /* Old generation acquisition is rejected, including unselected branch. */
    acquire = make_acquire_spec(5005u, 1u, 1u, 11u, 9001u,
                                DR_HANDLE_RESOURCE,
                                make_dr_origin(1u, 1u, 23u), 209u);
    CHECK(dr_acquire(&m, &acquire, NULL) == DR_ERR_STALE_GENERATION);

    /* New generation selected-branch acquisition works and reuses no id. */
    acquire = make_acquire_spec(5006u, 1u, 2u, 22u, 9001u,
                                DR_HANDLE_RESOURCE,
                                make_dr_origin(1u, 2u, 50u), 210u);
    CHECK(dr_acquire(&m, &acquire, &h3) == DR_OK);
    CHECK(h3 == 3u);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 1u);
    CHECK(snap.peak_handles == 2u);
    CHECK(snap.total_handles == 3u);

    /* Presentation guards: wrong generation/instance/origin/thread. */
    present = make_present_spec(7004u, 1u, 3u, 9001u, 211u, 224u,
                                make_dr_origin(1u, 2u, 50u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_REJECTED_STALE_GENERATION);
    CHECK(present_out.state_writes == 0u);
    present = make_present_spec(7005u, 2u, 2u, 9001u, 212u, 224u,
                                make_dr_origin(1u, 2u, 50u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_REJECTED_WRONG_INSTANCE);
    CHECK(present_out.state_writes == 0u);
    present = make_present_spec(7006u, 1u, 2u, 9001u, 213u, 224u,
                                make_dr_origin(1u, 4u, 50u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_REJECTED_ORIGIN);
    CHECK(present_out.state_writes == 0u);
    present = make_present_spec(7007u, 1u, 2u, 9999u, 214u, 224u,
                                make_dr_origin(1u, 2u, 50u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_REJECTED_WRONG_THREAD);
    CHECK(present_out.state_writes == 0u);
    dr_snapshot(&m, &snap);
    CHECK(snap.visible_outputs == 1u);

    /* R1/R2 event log records identifiers, origins, callers and diffs. */
    event = dr_find_event(&m, 5001u);
    CHECK(event != NULL);
    if (event != NULL) {
        CHECK(event->operation == DR_OP_ACQUIRE);
        CHECK(event->handle_id == h1);
        CHECK(event->caller_thread == 9001u);
        CHECK(event->origin.statement_no == 20u);
        CHECK(event->state_writes == 1u);
        CHECK(event->active_before == 0u);
        CHECK(event->active_after == 1u);
    }
    event = dr_find_event(&m, 7001u);
    CHECK(event != NULL);
    if (event != NULL) {
        CHECK(event->operation == DR_OP_PRESENT);
        CHECK(event->caller_thread == 9001u);
        CHECK(event->origin.statement_no == 24u);
        CHECK(event->state_writes == 0u);
        CHECK(event->visible_output_id == 0u);
    }
    event = dr_find_event(&m, 6001u);
    CHECK(event != NULL);
    if (event != NULL) {
        CHECK(event->operation == DR_OP_DRAIN_RESULT);
        CHECK(event->outcome == (uint32_t)DR_DRAINED);
        CHECK(event->residual_after == 0u);
        CHECK(event->state_writes == 1u);
    }
    event = dr_find_event(&m, 8003u);
    CHECK(event != NULL);
    if (event != NULL) {
        CHECK(event->operation == DR_OP_COMPLETE);
        CHECK(event->state_writes == 0u);
        CHECK(event->residual_after == 0u);
    }
    stats = dr_stats(&m);
    CHECK(stats != NULL);
    if (stats != NULL) {
        CHECK(stats->acquired == 3u);
        CHECK(stats->completions == 2u);
        CHECK(stats->completed_ok == 1u);
        CHECK(stats->completed_failed == 1u);
        CHECK(stats->late_discarded == 1u);
        CHECK(stats->drains_started == 1u);
        CHECK(stats->drains_drained == 1u);
        CHECK(stats->presented == 1u);
        CHECK(stats->present_rejected_drain == 1u);
        CHECK(stats->present_rejected_stale == 2u);
        CHECK(stats->present_rejected_instance == 1u);
        CHECK(stats->present_rejected_origin == 1u);
        CHECK(stats->present_rejected_thread == 1u);
    }
}

static void test_drain_load_timeout_and_branch_gate(void)
{
    DrManager m;
    DrAcquireSpec acquire;
    DrDrainRequest drain;
    DrPresentSpec present;
    DrPresentResult present_out;
    DrCompleteResult complete_out;
    DrCompletion completion;
    DrSnapshot snap;
    DrOrigin origin;
    const DrDrainRecord *drain_record;
    const DrHandle *handle;
    const DrStats *stats;
    uint64_t h1 = 0u;
    uint64_t h2 = 0u;
    uint64_t h3 = 0u;

    begin_case("drain_load_timeout_and_branch_gate");
    CHECK(dr_init(&m, 9002u) == DR_OK);
    origin = make_dr_origin(2u, 1u, 100u);
    CHECK(dr_open_generation(&m, 2u, 1u, 5u, 9002u, &origin) == DR_OK);

    acquire = make_acquire_spec(5101u, 2u, 1u, 5u, 9002u,
                                DR_HANDLE_RESOURCE,
                                make_dr_origin(2u, 1u, 110u), 310u);
    CHECK(dr_acquire(&m, &acquire, &h1) == DR_OK);
    /* Unselected branch is rejected before any state/resource preparation. */
    acquire = make_acquire_spec(5102u, 2u, 1u, 6u, 9002u,
                                DR_HANDLE_AUDIO,
                                make_dr_origin(2u, 1u, 111u), 311u);
    CHECK(dr_acquire(&m, &acquire, NULL) == DR_ERR_UNSELECTED_BRANCH);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 1u);
    CHECK(snap.total_handles == 1u);
    CHECK(snap.peak_handles == 1u);
    acquire = make_acquire_spec(5103u, 2u, 1u, 5u, 9002u,
                                DR_HANDLE_AUDIO,
                                make_dr_origin(2u, 1u, 112u), 312u);
    CHECK(dr_acquire(&m, &acquire, &h2) == DR_OK);
    CHECK(h2 == 2u);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 2u);
    CHECK(snap.peak_handles == 2u);

    drain = make_drain_request(6101u, DR_REASON_LOAD_SAVE, 9002u,
                               2u, 1u, make_dr_origin(2u, 1u, 120u),
                               320u, 330u);
    CHECK(dr_begin_drain(&m, &drain) == DR_OK);
    CHECK(dr_access(&m, h2, 1u, 9002u, 325u) == DR_OK);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 2u);
    CHECK(snap.drain_active == 1u);

    present = make_present_spec(7201u, 2u, 1u, 9002u, 326u, 301u,
                                make_dr_origin(2u, 1u, 120u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_REJECTED_DRAINING);
    CHECK(present_out.visible_outputs_total == 0u);

    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8101u;
    completion.handle_id = h2;
    completion.generation = 1u;
    completion.caller_thread = 9002u;
    completion.logical_tick = 327u;
    completion.result_code = DR_RESULT_OK;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_RELEASED);
    CHECK(complete_out.active_after == 1u);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 1u);
    CHECK(snap.drain_active == 1u);

    /* Before the deadline the in-flight handle remains protected. */
    CHECK(dr_tick(&m, 329u) == DR_OK);
    dr_snapshot(&m, &snap);
    CHECK(snap.drain_active == 1u);
    CHECK(snap.active_handles == 1u);
    CHECK(snap.last_drain_result == DR_DRAIN_PENDING);
    drain_record = dr_find_drain(&m, 6101u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL) {
        CHECK(drain_record->result == DR_DRAIN_PENDING);
        CHECK(drain_record->timed_out_count == 0u);
        CHECK(drain_record->completed_count == 1u);
    }

    /* Deadline expiry force-releases only the remaining in-flight handle. */
    CHECK(dr_tick(&m, 330u) == DR_OK);
    dr_snapshot(&m, &snap);
    CHECK(snap.drain_active == 0u);
    CHECK(snap.active_handles == 0u);
    CHECK(snap.residual_handles == 0u);
    CHECK(snap.last_drain_result == DR_DRAIN_TIMED_OUT);
    drain_record = dr_find_drain(&m, 6101u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL) {
        CHECK(drain_record->result == DR_DRAIN_TIMED_OUT);
        CHECK(drain_record->timed_out_count == 1u);
        CHECK(drain_record->completed_count == 1u);
        CHECK(drain_record->residual_after == 0u);
        CHECK(drain_record->end_tick == 330u);
    }
    handle = dr_find_handle(&m, h1);
    CHECK(handle != NULL);
    if (handle != NULL) {
        CHECK(handle->state == DR_HANDLE_TIMED_OUT);
        CHECK(handle->result_code == DR_RESULT_TIMED_OUT);
        CHECK(handle->release_tick == 330u);
    }
    handle = dr_find_handle(&m, h2);
    CHECK(handle != NULL);
    if (handle != NULL) {
        CHECK(handle->state == DR_HANDLE_RELEASED);
        CHECK(handle->result_code == DR_RESULT_OK);
    }

    origin = make_dr_origin(2u, 2u, 200u);
    CHECK(dr_open_generation(&m, 2u, 2u, 7u, 9002u, &origin) == DR_OK);
    present = make_present_spec(7202u, 2u, 1u, 9002u, 340u, 302u,
                                make_dr_origin(2u, 1u, 120u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_REJECTED_STALE_GENERATION);
    CHECK(present_out.visible_outputs_total == 0u);
    present = make_present_spec(7203u, 2u, 2u, 9002u, 341u, 303u,
                                make_dr_origin(2u, 2u, 200u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_SHOWN);
    CHECK(present_out.visible_output_id == 303u);

    /* New generation acquire gets id 3: earlier rejects consumed no ids. */
    acquire = make_acquire_spec(5104u, 2u, 2u, 7u, 9002u,
                                DR_HANDLE_RESOURCE,
                                make_dr_origin(2u, 2u, 200u), 342u);
    CHECK(dr_acquire(&m, &acquire, &h3) == DR_OK);
    CHECK(h3 == 3u);

    /* Late callbacks for old generation are discarded safely. */
    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8102u;
    completion.handle_id = h1;
    completion.generation = 1u;
    completion.caller_thread = 9002u;
    completion.logical_tick = 343u;
    completion.result_code = DR_RESULT_OK;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_DISCARDED_STALE_GENERATION);
    CHECK(complete_out.state_writes == 0u);
    completion.completion_id = 8103u;
    completion.handle_id = h2;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_DISCARDED_STALE_GENERATION);
    CHECK(complete_out.state_writes == 0u);
    drain_record = dr_find_drain(&m, 6101u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL)
        CHECK(drain_record->late_discarded == 2u);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 1u);
    CHECK(snap.late_discarded_total == 2u);

    /* Wrong-generation completion cannot release the active new handle. */
    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8104u;
    completion.handle_id = h3;
    completion.generation = 1u;
    completion.caller_thread = 9002u;
    completion.logical_tick = 344u;
    completion.result_code = DR_RESULT_OK;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_DISCARDED_STALE_GENERATION);
    CHECK(complete_out.active_after == 1u);
    handle = dr_find_handle(&m, h3);
    CHECK(handle != NULL);
    if (handle != NULL)
        CHECK(handle->state == DR_HANDLE_ACTIVE);

    completion.completion_id = 8105u;
    completion.generation = 2u;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_RELEASED);
    CHECK(complete_out.active_after == 0u);
    CHECK(complete_out.residual_after == 0u);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 0u);
    CHECK(snap.peak_handles == 2u);
    stats = dr_stats(&m);
    CHECK(stats != NULL);
    if (stats != NULL) {
        CHECK(stats->acquired == 3u);
        CHECK(stats->completions == 2u);
        CHECK(stats->timeout_handles == 1u);
        CHECK(stats->late_discarded == 3u);
        CHECK(stats->stale_generation_discarded == 3u);
        CHECK(stats->drains_timed_out == 1u);
    }
}

static void test_drain_cancel_and_timeout_results(void)
{
    DrManager m;
    DrAcquireSpec acquire;
    DrDrainRequest drain;
    DrCompleteResult complete_out;
    DrCompletion completion;
    DrSnapshot snap;
    DrOrigin origin;
    const DrDrainRecord *drain_record;
    const DrHandle *handle;
    uint64_t h1 = 0u;
    uint64_t h2 = 0u;
    uint64_t h3 = 0u;

    begin_case("drain_cancel_and_timeout_results");
    CHECK(dr_init(&m, 9003u) == DR_OK);
    origin = make_dr_origin(3u, 1u, 10u);
    CHECK(dr_open_generation(&m, 3u, 1u, 9u, 9003u, &origin) == DR_OK);
    acquire = make_acquire_spec(5201u, 3u, 1u, 9u, 9003u,
                                DR_HANDLE_RESOURCE,
                                make_dr_origin(3u, 1u, 12u), 10u);
    CHECK(dr_acquire(&m, &acquire, &h1) == DR_OK);
    acquire = make_acquire_spec(5202u, 3u, 1u, 9u, 9003u,
                                DR_HANDLE_AUDIO,
                                make_dr_origin(3u, 1u, 13u), 11u);
    CHECK(dr_acquire(&m, &acquire, &h2) == DR_OK);

    drain = make_drain_request(6201u, DR_REASON_CANCEL_REQUEST, 9003u,
                               3u, 1u, make_dr_origin(3u, 1u, 14u),
                               20u, 0u);
    CHECK(dr_begin_drain(&m, &drain) == DR_OK);
    /* Second drain while one is pending is rejected. */
    drain.drain_id = 6202u;
    CHECK(dr_begin_drain(&m, &drain) == DR_ERR_DRAIN_ACTIVE);
    CHECK(dr_tick(&m, 25u) == DR_OK);
    dr_snapshot(&m, &snap);
    CHECK(snap.drain_active == 1u);
    CHECK(snap.active_handles == 2u);

    CHECK(dr_cancel_drain(&m, 6201u, 9003u, 26u) == DR_OK);
    dr_snapshot(&m, &snap);
    CHECK(snap.drain_active == 0u);
    CHECK(snap.active_handles == 0u);
    CHECK(snap.residual_handles == 0u);
    CHECK(snap.last_drain_result == DR_DRAIN_CANCELLED);
    drain_record = dr_find_drain(&m, 6201u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL) {
        CHECK(drain_record->result == DR_DRAIN_CANCELLED);
        CHECK(drain_record->cancelled_count == 2u);
        CHECK(drain_record->residual_after == 0u);
        CHECK(drain_record->end_tick == 26u);
    }
    handle = dr_find_handle(&m, h1);
    CHECK(handle != NULL);
    if (handle != NULL) {
        CHECK(handle->state == DR_HANDLE_CANCELLED);
        CHECK(handle->result_code == DR_RESULT_CANCELLED);
        CHECK(handle->release_tick == 26u);
    }
    CHECK(dr_cancel_drain(&m, 6201u, 9003u, 27u) == DR_ERR_NO_DRAIN);

    /* Late completion after cancellation is discarded with zero writes. */
    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8201u;
    completion.handle_id = h1;
    completion.generation = 1u;
    completion.caller_thread = 9003u;
    completion.logical_tick = 28u;
    completion.result_code = DR_RESULT_OK;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_DISCARDED_RELEASED);
    CHECK(complete_out.state_writes == 0u);
    CHECK(complete_out.active_after == 0u);

    drain = make_drain_request(6203u, DR_REASON_SCENE_SWITCH, 9003u,
                               3u, 1u, make_dr_origin(3u, 1u, 14u),
                               29u, 0u);
    CHECK(dr_begin_drain(&m, &drain) == DR_ERR_GATE_CLOSED);
    origin = make_dr_origin(3u, 2u, 100u);
    CHECK(dr_open_generation(&m, 3u, 1u, 10u, 9003u, &origin) ==
          DR_ERR_GENERATION_REGRESSION);
    CHECK(dr_open_generation(&m, 3u, 2u, 10u, 9003u, &origin) == DR_OK);

    completion.completion_id = 8202u;
    completion.handle_id = h2;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_DISCARDED_STALE_GENERATION);
    drain_record = dr_find_drain(&m, 6201u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL)
        CHECK(drain_record->late_discarded == 2u);

    acquire = make_acquire_spec(5203u, 3u, 2u, 10u, 9003u,
                                DR_HANDLE_RESOURCE,
                                make_dr_origin(3u, 2u, 100u), 30u);
    CHECK(dr_acquire(&m, &acquire, &h3) == DR_OK);
    CHECK(h3 == 3u);
    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8203u;
    completion.handle_id = h3;
    completion.generation = 2u;
    completion.caller_thread = 9003u;
    completion.logical_tick = 31u;
    completion.result_code = DR_RESULT_OK;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_RELEASED);
    CHECK(complete_out.active_after == 0u);

    /* Zero in-flight handles drain immediately to DRAINED. */
    drain = make_drain_request(6204u, DR_REASON_SCENE_SWITCH, 9003u,
                               3u, 2u, make_dr_origin(3u, 2u, 100u),
                               32u, 0u);
    CHECK(dr_begin_drain(&m, &drain) == DR_OK);
    drain_record = dr_find_drain(&m, 6204u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL) {
        CHECK(drain_record->result == DR_DRAINED);
        CHECK(drain_record->active_at_begin == 0u);
        CHECK(drain_record->residual_after == 0u);
        CHECK(drain_record->end_tick == 32u);
    }
    dr_snapshot(&m, &snap);
    CHECK(snap.drain_active == 0u);
    CHECK(snap.last_drain_result == DR_DRAINED);
    CHECK(snap.active_handles == 0u);
    CHECK(snap.residual_handles == 0u);
}

static void test_drain_exit_zero_residual_and_late_callbacks(void)
{
    DrManager m;
    DrManager empty_m;
    DrAcquireSpec acquire;
    DrDrainRequest drain;
    DrPresentSpec present;
    DrPresentResult present_out;
    DrCompleteResult complete_out;
    DrCompletion completion;
    DrExitRequest exit_request;
    DrExitRecord exit_record;
    DrSnapshot snap;
    DrOrigin origin;
    const DrDrainRecord *drain_record;
    const DrHandle *handle;
    const DrStats *stats;
    uint64_t h1 = 0u;
    uint64_t h2 = 0u;

    begin_case("drain_exit_zero_residual_and_late_callbacks");
    CHECK(dr_init(&m, 9004u) == DR_OK);
    origin = make_dr_origin(4u, 1u, 50u);
    CHECK(dr_open_generation(&m, 4u, 1u, 12u, 9004u, &origin) == DR_OK);
    acquire = make_acquire_spec(5301u, 4u, 1u, 12u, 9004u,
                                DR_HANDLE_RESOURCE,
                                make_dr_origin(4u, 1u, 60u), 100u);
    CHECK(dr_acquire(&m, &acquire, &h1) == DR_OK);
    acquire = make_acquire_spec(5302u, 4u, 1u, 12u, 9004u,
                                DR_HANDLE_AUDIO,
                                make_dr_origin(4u, 1u, 61u), 101u);
    CHECK(dr_acquire(&m, &acquire, &h2) == DR_OK);
    present = make_present_spec(7101u, 4u, 1u, 9004u, 102u, 5u,
                                make_dr_origin(4u, 1u, 61u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_SHOWN);
    CHECK(present_out.visible_outputs_total == 1u);

    memset(&exit_request, 0, sizeof(exit_request));
    exit_request.exit_id = 6401u;
    exit_request.caller_thread = 9004u;
    exit_request.origin = make_dr_origin(4u, 1u, 62u);
    exit_request.logical_tick = 109u;
    CHECK(dr_finish_exit(&m, &exit_request) == DR_ERR_DRAIN_REQUIRED);
    CHECK(dr_last_exit(&m, &exit_record) == 0);
    dr_snapshot(&m, &snap);
    CHECK(snap.exited == 0u);
    CHECK(snap.active_handles == 2u);
    CHECK(snap.residual_handles == 2u);

    drain = make_drain_request(6301u, DR_REASON_EXIT, 9004u,
                               4u, 1u, make_dr_origin(4u, 1u, 63u),
                               110u, 120u);
    CHECK(dr_begin_drain(&m, &drain) == DR_OK);
    exit_request.logical_tick = 111u;
    CHECK(dr_finish_exit(&m, &exit_request) == DR_ERR_DRAIN_PENDING);
    dr_snapshot(&m, &snap);
    CHECK(snap.exited == 0u);
    CHECK(snap.drain_active == 1u);

    present = make_present_spec(7102u, 4u, 1u, 9004u, 112u, 6u,
                                make_dr_origin(4u, 1u, 63u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_REJECTED_DRAINING);
    CHECK(present_out.visible_outputs_total == 1u);

    CHECK(dr_access(&m, h1, 1u, 9004u, 115u) == DR_OK);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 2u);

    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8301u;
    completion.handle_id = h2;
    completion.generation = 1u;
    completion.caller_thread = 9004u;
    completion.logical_tick = 116u;
    completion.result_code = DR_RESULT_OK;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_RELEASED);
    CHECK(complete_out.active_after == 1u);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 1u);
    CHECK(snap.drain_active == 1u);

    CHECK(dr_tick(&m, 119u) == DR_OK);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 1u);
    CHECK(snap.drain_active == 1u);
    CHECK(dr_tick(&m, 120u) == DR_OK);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 0u);
    CHECK(snap.drain_active == 0u);
    CHECK(snap.last_drain_result == DR_DRAIN_TIMED_OUT);
    handle = dr_find_handle(&m, h1);
    CHECK(handle != NULL);
    if (handle != NULL) {
        CHECK(handle->state == DR_HANDLE_TIMED_OUT);
        CHECK(handle->result_code == DR_RESULT_TIMED_OUT);
    }
    CHECK(dr_access(&m, h1, 1u, 9004u, 120u) == DR_ERR_RELEASED);

    /* Late callback after timeout, before exit, is discarded safely. */
    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8302u;
    completion.handle_id = h1;
    completion.generation = 1u;
    completion.caller_thread = 9004u;
    completion.logical_tick = 120u;
    completion.result_code = DR_RESULT_OK;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_DISCARDED_RELEASED);
    CHECK(complete_out.state_writes == 0u);
    CHECK(complete_out.residual_after == 0u);

    exit_request.exit_id = 6401u;
    exit_request.caller_thread = 9004u;
    exit_request.origin = make_dr_origin(4u, 1u, 64u);
    exit_request.logical_tick = 121u;
    CHECK(dr_finish_exit(&m, &exit_request) == DR_OK);
    dr_snapshot(&m, &snap);
    CHECK(snap.exited == 1u);
    CHECK(snap.gate_open == 0u);
    CHECK(snap.active_handles == 0u);
    CHECK(snap.residual_handles == 0u);
    CHECK(snap.peak_handles == 2u);
    CHECK(snap.total_handles == 2u);
    CHECK(snap.visible_outputs == 1u);
    CHECK(dr_last_exit(&m, &exit_record) == 1);
    CHECK(exit_record.exit_id == 6401u);
    CHECK(exit_record.caller_thread == 9004u);
    CHECK(exit_record.origin.statement_no == 64u);
    CHECK(exit_record.logical_tick == 121u);
    CHECK(exit_record.last_drain_id == 6301u);
    CHECK(exit_record.last_drain_result == DR_DRAIN_TIMED_OUT);
    CHECK(exit_record.residual_handles == 0u);
    CHECK(exit_record.peak_handles == 2u);
    CHECK(exit_record.total_handles_acquired == 2u);
    CHECK(exit_record.completed_total == 1u);
    CHECK(exit_record.timed_out_total == 1u);
    CHECK(exit_record.late_discarded_total == 1u);
    CHECK(exit_record.visible_outputs == 1u);
    CHECK(exit_record.state_writes == 1u);
    drain_record = dr_find_drain(&m, 6301u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL) {
        CHECK(drain_record->result == DR_DRAIN_TIMED_OUT);
        CHECK(drain_record->residual_after == 0u);
        CHECK(drain_record->late_discarded == 1u);
    }

    CHECK(dr_finish_exit(&m, &exit_request) == DR_ERR_ALREADY_EXITED);
    present = make_present_spec(7103u, 4u, 1u, 9004u, 122u, 7u,
                                make_dr_origin(4u, 1u, 64u));
    CHECK(dr_present(&m, &present, &present_out) == DR_OK);
    CHECK(present_out.disposition == DR_PRESENT_REJECTED_EXITED);
    CHECK(present_out.state_writes == 0u);
    CHECK(present_out.visible_outputs_total == 1u);
    acquire = make_acquire_spec(5303u, 4u, 1u, 12u, 9004u,
                                DR_HANDLE_RESOURCE,
                                make_dr_origin(4u, 1u, 64u), 123u);
    CHECK(dr_acquire(&m, &acquire, NULL) == DR_ERR_EXITED);
    CHECK(dr_open_generation(&m, 4u, 2u, 13u, 9004u, &origin) ==
          DR_ERR_EXITED);

    /* Late callback after normal exit is discarded, residual stays zero. */
    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8303u;
    completion.handle_id = h2;
    completion.generation = 1u;
    completion.caller_thread = 9004u;
    completion.logical_tick = 124u;
    completion.result_code = DR_RESULT_OK;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_DISCARDED_EXITED);
    CHECK(complete_out.state_writes == 0u);
    CHECK(complete_out.residual_after == 0u);
    drain_record = dr_find_drain(&m, 6301u);
    CHECK(drain_record != NULL);
    if (drain_record != NULL)
        CHECK(drain_record->late_discarded == 2u);
    dr_snapshot(&m, &snap);
    CHECK(snap.exited == 1u);
    CHECK(snap.active_handles == 0u);
    CHECK(snap.residual_handles == 0u);
    CHECK(snap.late_discarded_total == 2u);
    CHECK(snap.visible_outputs == 1u);
    CHECK(dr_access(&m, h2, 1u, 9004u, 125u) == DR_ERR_RELEASED);
    stats = dr_stats(&m);
    CHECK(stats != NULL);
    if (stats != NULL) {
        CHECK(stats->exits == 1u);
        CHECK(stats->acquired == 2u);
        CHECK(stats->completions == 1u);
        CHECK(stats->timeout_handles == 1u);
        CHECK(stats->late_discarded == 2u);
        CHECK(stats->drains_timed_out == 1u);
        CHECK(stats->present_rejected_exited == 1u);
        CHECK(stats->access_after_release == 2u);
    }

    /* Zero in-flight exit completes cleanly with residual zero. */
    CHECK(dr_init(&empty_m, 9006u) == DR_OK);
    origin = make_dr_origin(6u, 1u, 1u);
    CHECK(dr_open_generation(&empty_m, 6u, 1u, 1u, 9006u, &origin) == DR_OK);
    drain = make_drain_request(6302u, DR_REASON_EXIT, 9006u,
                               6u, 1u, make_dr_origin(6u, 1u, 2u),
                               200u, 210u);
    CHECK(dr_begin_drain(&empty_m, &drain) == DR_OK);
    dr_snapshot(&empty_m, &snap);
    CHECK(snap.drain_active == 0u);
    CHECK(snap.last_drain_result == DR_DRAINED);
    exit_request.exit_id = 6402u;
    exit_request.caller_thread = 9006u;
    exit_request.origin = make_dr_origin(6u, 1u, 3u);
    exit_request.logical_tick = 201u;
    CHECK(dr_finish_exit(&empty_m, &exit_request) == DR_OK);
    CHECK(dr_last_exit(&empty_m, &exit_record) == 1);
    CHECK(exit_record.residual_handles == 0u);
    CHECK(exit_record.peak_handles == 0u);
    CHECK(exit_record.last_drain_result == DR_DRAINED);
}

static void test_drain_api_guards_and_snapshot(void)
{
    DrManager m;
    DrAcquireSpec acquire;
    DrDrainRequest drain;
    DrCompleteResult complete_out;
    DrCompletion completion;
    DrExitRequest exit_request;
    DrExitRecord exit_record;
    DrSnapshot snap;
    DrOrigin origin;
    DrOrigin bad_origin;
    const DrEvent *event;
    const DrStats *stats;
    uint64_t h1 = 0u;

    begin_case("drain_api_guards_and_snapshot");
    CHECK(dr_init(NULL, 9005u) == DR_ERR_NULL_ARGUMENT);
    CHECK(dr_init(&m, 0u) == DR_ERR_BAD_PARAMS);
    memset(&m, 0, sizeof(m));
    origin = make_dr_origin(5u, 1u, 1u);
    CHECK(dr_open_generation(&m, 5u, 1u, 1u, 9005u, &origin) ==
          DR_ERR_NOT_INITIALIZED);
    CHECK(dr_init(&m, 9005u) == DR_OK);
    CHECK(dr_open_generation(NULL, 5u, 1u, 1u, 9005u, &origin) ==
          DR_ERR_NULL_ARGUMENT);
    CHECK(dr_open_generation(&m, 5u, 1u, 1u, 9005u, NULL) ==
          DR_ERR_NULL_ARGUMENT);
    CHECK(dr_open_generation(&m, 5u, 1u, 1u, 9999u, &origin) ==
          DR_ERR_WRONG_THREAD);
    CHECK(dr_open_generation(&m, 0u, 1u, 1u, 9005u, &origin) ==
          DR_ERR_BAD_PARAMS);
    bad_origin.script_id = 0u;
    bad_origin.script_version = 1u;
    bad_origin.statement_no = 1u;
    CHECK(dr_open_generation(&m, 5u, 1u, 1u, 9005u, &bad_origin) ==
          DR_ERR_BAD_ORIGIN);
    CHECK(dr_open_generation(&m, 5u, 1u, 1u, 9005u, &origin) == DR_OK);
    CHECK(dr_open_generation(&m, 5u, 2u, 2u, 9005u, &origin) ==
          DR_ERR_GATE_OPEN);

    /* Acquire shape/thread/generation/instance/branch guards. */
    memset(&acquire, 0, sizeof(acquire));
    acquire.request_id = 5401u;
    acquire.instance_id = 5u;
    acquire.generation = 1u;
    acquire.branch_id = 1u;
    acquire.caller_thread = 9005u;
    acquire.kind = DR_HANDLE_RESOURCE;
    acquire.origin = origin;
    acquire.logical_tick = 10u;
    CHECK(dr_acquire(NULL, &acquire, &h1) == DR_ERR_NULL_ARGUMENT);
    acquire.branch_id = 0u;
    CHECK(dr_acquire(&m, &acquire, &h1) == DR_ERR_BAD_PARAMS);
    acquire.branch_id = 1u;
    acquire.origin.statement_no = 0u;
    CHECK(dr_acquire(&m, &acquire, &h1) == DR_ERR_BAD_ORIGIN);
    acquire.origin.statement_no = 1u;
    acquire.caller_thread = 9999u;
    CHECK(dr_acquire(&m, &acquire, &h1) == DR_ERR_WRONG_THREAD);
    acquire.caller_thread = 9005u;
    acquire.generation = 2u;
    CHECK(dr_acquire(&m, &acquire, &h1) == DR_ERR_STALE_GENERATION);
    acquire.generation = 1u;
    acquire.instance_id = 6u;
    CHECK(dr_acquire(&m, &acquire, &h1) == DR_ERR_WRONG_INSTANCE);
    acquire.instance_id = 5u;
    acquire.branch_id = 2u;
    CHECK(dr_acquire(&m, &acquire, &h1) == DR_ERR_UNSELECTED_BRANCH);
    dr_snapshot(&m, &snap);
    CHECK(snap.active_handles == 0u);
    CHECK(snap.total_handles == 0u);
    CHECK(snap.peak_handles == 0u);
    CHECK(snap.residual_handles == 0u);

    acquire.branch_id = 1u;
    CHECK(dr_acquire(&m, &acquire, &h1) == DR_OK);
    CHECK(h1 == 1u);
    stats = dr_stats(&m);
    CHECK(stats != NULL);
    if (stats != NULL) {
        CHECK(stats->acquire_attempts == 5u);
        CHECK(stats->acquired == 1u);
        CHECK(stats->acquire_branch_rejects == 1u);
        CHECK(stats->acquire_generation_rejects == 1u);
        CHECK(stats->acquire_instance_rejects == 1u);
    }

    /* Access guards: wrong caller, stale generation, unknown/released. */
    CHECK(dr_access(&m, h1, 1u, 9999u, 11u) == DR_ERR_WRONG_THREAD);
    CHECK(dr_access(&m, h1, 2u, 9005u, 11u) == DR_ERR_STALE_GENERATION);
    CHECK(dr_access(&m, 99u, 1u, 9005u, 11u) == DR_ERR_BAD_HANDLE);
    CHECK(dr_access(&m, h1, 1u, 9005u, 12u) == DR_OK);
    CHECK(dr_find_handle(&m, h1) != NULL);
    if (dr_find_handle(&m, h1) != NULL)
        CHECK(dr_find_handle(&m, h1)->access_count == 1u);

    /* Complete guards and a failed completion still release exactly once. */
    CHECK(dr_complete(NULL, &completion, &complete_out) == DR_ERR_NULL_ARGUMENT);
    memset(&completion, 0, sizeof(completion));
    completion.completion_id = 8401u;
    completion.handle_id = h1;
    completion.generation = 1u;
    completion.caller_thread = 9999u;
    completion.logical_tick = 13u;
    completion.result_code = DR_RESULT_OK;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_ERR_WRONG_THREAD);
    CHECK(complete_out.disposition == DR_COMPLETE_DISCARDED_WRONG_THREAD);
    CHECK(complete_out.state_writes == 0u);
    CHECK(complete_out.active_after == 1u);
    completion.completion_id = 0u;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_ERR_BAD_PARAMS);
    completion.completion_id = 8402u;
    completion.caller_thread = 9005u;
    completion.result_code = DR_RESULT_FAILED;
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_RELEASED);
    CHECK(complete_out.active_after == 0u);
    CHECK(dr_complete(&m, &completion, &complete_out) == DR_OK);
    CHECK(complete_out.disposition == DR_COMPLETE_DISCARDED_RELEASED);

    /* Drain request guards and tick progression. */
    CHECK(dr_begin_drain(NULL, &drain) == DR_ERR_NULL_ARGUMENT);
    drain = make_drain_request(6501u, DR_REASON_SCENE_SWITCH, 9005u,
                               5u, 1u, make_dr_origin(5u, 1u, 2u),
                               20u, 0u);
    drain.caller_thread = 9999u;
    CHECK(dr_begin_drain(&m, &drain) == DR_ERR_WRONG_THREAD);
    drain.caller_thread = 9005u;
    drain.scope_generation = 2u;
    CHECK(dr_begin_drain(&m, &drain) == DR_ERR_STALE_GENERATION);
    drain.scope_generation = 1u;
    drain.scope_instance_id = 6u;
    CHECK(dr_begin_drain(&m, &drain) == DR_ERR_WRONG_INSTANCE);
    drain.scope_instance_id = 5u;
    drain.logical_tick = 19u;
    drain.deadline_tick = 18u;
    CHECK(dr_begin_drain(&m, &drain) == DR_ERR_BAD_PARAMS);
    drain.logical_tick = 1u;
    drain.deadline_tick = 0u;
    CHECK(dr_begin_drain(&m, &drain) == DR_ERR_TICK_REGRESSION);
    drain.logical_tick = 20u;
    drain.deadline_tick = 30u;
    CHECK(dr_begin_drain(&m, &drain) == DR_OK);
    CHECK(dr_begin_drain(&m, &drain) == DR_ERR_GATE_CLOSED);
    CHECK(dr_tick(&m, 19u) == DR_ERR_TICK_REGRESSION);
    CHECK(dr_tick(&m, 21u) == DR_OK);

    origin = make_dr_origin(5u, 2u, 10u);
    CHECK(dr_open_generation(&m, 5u, 2u, 2u, 9005u, &origin) == DR_OK);

    /* Exit guards require a completed drain and valid caller/origin. */
    exit_request.exit_id = 6403u;
    exit_request.caller_thread = 9005u;
    exit_request.origin = make_dr_origin(5u, 2u, 11u);
    exit_request.logical_tick = 30u;
    CHECK(dr_finish_exit(NULL, &exit_request) == DR_ERR_NULL_ARGUMENT);
    CHECK(dr_finish_exit(&m, &exit_request) == DR_ERR_DRAIN_REQUIRED);
    drain = make_drain_request(6502u, DR_REASON_EXIT, 9005u,
                               5u, 2u, make_dr_origin(5u, 2u, 12u),
                               31u, 40u);
    CHECK(dr_begin_drain(&m, &drain) == DR_OK);
    exit_request.logical_tick = 32u;
    CHECK(dr_finish_exit(&m, &exit_request) == DR_OK);
    CHECK(dr_last_exit(&m, &exit_record) == 1);
    CHECK(exit_record.residual_handles == 0u);
    CHECK(exit_record.peak_handles == 1u);
    CHECK(exit_record.total_handles_acquired == 1u);
    CHECK(exit_record.completed_total == 1u);
    CHECK(exit_record.last_drain_id == 6502u);
    CHECK(exit_record.last_drain_result == DR_DRAINED);
    dr_snapshot(&m, &snap);
    CHECK(snap.exited == 1u);
    CHECK(snap.residual_handles == 0u);
    CHECK(snap.peak_handles == 1u);
    CHECK(snap.gate_open == 0u);

    event = dr_event_at(&m, 0u);
    CHECK(event != NULL);
    if (event != NULL)
        CHECK(event->operation == DR_OP_OPEN_GENERATION);
    CHECK(dr_event_at(&m, m.event_count) == NULL);
    CHECK(dr_last_event(&m) != NULL);
    if (dr_last_event(&m) != NULL)
        CHECK(dr_last_event(&m)->operation == DR_OP_FINISH_EXIT);
    CHECK(dr_find_event(&m, 6403u) != NULL);
    if (dr_find_event(&m, 6403u) != NULL) {
        CHECK(dr_find_event(&m, 6403u)->caller_thread == 9005u);
        CHECK(dr_find_event(&m, 6403u)->origin.statement_no == 11u);
        CHECK(dr_find_event(&m, 6403u)->state_writes == 1u);
        CHECK(dr_find_event(&m, 6403u)->residual_after == 0u);
    }
    CHECK(dr_last_exit(&m, NULL) == 0);
    CHECK(dr_find_drain(&m, 9999u) == NULL);
    CHECK(dr_find_handle(&m, 9999u) == NULL);
}

int main(void)
{
    test_edge_load_wait_isolation();
    test_edge_voice_wait_boundary();
    test_edge_transition_last_frame();
    test_edge_guards_and_api();
    test_drain_scene_switch_delayed_access();
    test_drain_load_timeout_and_branch_gate();
    test_drain_cancel_and_timeout_results();
    test_drain_exit_zero_residual_and_late_callbacks();
    test_drain_api_guards_and_snapshot();

    if (g_failures == 0u) {
        printf("LIFECYCLE_FIXTURE PASS cases=%u assertions=%u failures=0\n",
               g_cases, g_assertions);
        return 0;
    }
    printf("LIFECYCLE_FIXTURE FAIL cases=%u assertions=%u failures=%u\n",
           g_cases, g_assertions, g_failures);
    return 1;
}
