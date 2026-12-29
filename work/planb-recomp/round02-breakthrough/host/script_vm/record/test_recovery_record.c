#include <stdio.h>
#include <string.h>

#include "recovery_record.h"

#define OWNER_THREAD ((uint64_t)7u)
#define OTHER_THREAD ((uint64_t)99u)
#define FAKE_MAX_STEPS 64u
#define FAKE_MAX_CALLS 64u

typedef struct FakeStep {
    BcrError return_error;
    BcrDisposition disposition;
    int32_t result_code;
    uint64_t result_value;
} FakeStep;

typedef struct FakeEngine {
    FakeStep steps[FAKE_MAX_STEPS];
    uint32_t step_count;
    uint32_t step_next;
    BcrCommand calls[FAKE_MAX_CALLS];
    uint32_t call_count;
} FakeEngine;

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

static void fake_reset(FakeEngine *fake)
{
    memset(fake, 0, sizeof(*fake));
}

static void fake_push_full(FakeEngine *fake, BcrError return_error,
                           BcrDisposition disposition, int32_t result_code,
                           uint64_t result_value)
{
    FakeStep *step;
    if (fake->step_count >= FAKE_MAX_STEPS)
        return;
    step = &fake->steps[fake->step_count];
    fake->step_count += 1u;
    step->return_error = return_error;
    step->disposition = disposition;
    step->result_code = result_code;
    step->result_value = result_value;
}

static void fake_push(FakeEngine *fake, BcrDisposition disposition,
                      int32_t result_code, uint64_t result_value)
{
    fake_push_full(fake, BCR_OK, disposition, result_code, result_value);
}

static BcrError fake_dispatch(void *context, const BcrCommand *command,
                              BcrEngineReply *reply)
{
    FakeEngine *fake = (FakeEngine *)context;
    if (fake->call_count < FAKE_MAX_CALLS) {
        fake->calls[fake->call_count] = *command;
        fake->call_count += 1u;
    }
    if (fake->step_next < fake->step_count) {
        const FakeStep *step = &fake->steps[fake->step_next];
        fake->step_next += 1u;
        reply->disposition = step->disposition;
        reply->result_code = step->result_code;
        reply->result_value = step->result_value;
        return step->return_error;
    }
    reply->disposition = BCR_DISPOSE_IMMEDIATE;
    reply->result_code = 0;
    reply->result_value = command->sequence;
    return BCR_OK;
}

static BcrBackendOps make_ops(FakeEngine *fake)
{
    BcrBackendOps ops;
    ops.context = fake;
    ops.dispatch = fake_dispatch;
    return ops;
}

static BcrOrigin make_origin(uint32_t statement_no)
{
    BcrOrigin origin;
    memset(&origin, 0, sizeof(origin));
    origin.script_id = 21u;
    origin.script_version = 5u;
    origin.source_offset = statement_no * 10u;
    origin.converted_offset = statement_no * 8u;
    origin.statement_no = statement_no;
    return origin;
}

static RcvCommandSpec base_spec(RcvDomain domain, uint64_t sequence,
                                uint32_t resume_statement_no)
{
    RcvCommandSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.domain = domain;
    spec.instance_id = 900u;
    spec.generation = 1u;
    spec.sequence = sequence;
    spec.caller_thread = OWNER_THREAD;
    spec.origin = make_origin(100u + (uint32_t)sequence);
    spec.resume_statement_no = resume_statement_no;
    return spec;
}

static RcvCommandSpec make_voice_spec(uint64_t sequence,
                                      uint32_t resume_statement_no)
{
    RcvCommandSpec spec = base_spec(RCV_DOMAIN_VOICE, sequence,
                                    resume_statement_no);
    spec.args.voice.voice_id = 11u;
    spec.args.voice.track_id = 2u;
    spec.args.voice.volume = 80u;
    spec.args.voice.replay_tick = 5u;
    return spec;
}

static RcvCommandSpec make_layer_spec(uint64_t sequence,
                                      uint32_t resume_statement_no)
{
    RcvCommandSpec spec = base_spec(RCV_DOMAIN_LAYER, sequence,
                                    resume_statement_no);
    spec.args.layer.surface_id = 21u;
    spec.args.layer.layer = 3u;
    spec.args.layer.width = 640u;
    spec.args.layer.height = 360u;
    spec.args.layer.content_tag = 0x55u;
    return spec;
}

static RcvCommandSpec make_save_spec(uint64_t sequence,
                                     uint32_t resume_statement_no)
{
    RcvCommandSpec spec = base_spec(RCV_DOMAIN_SAVE, sequence,
                                    resume_statement_no);
    spec.args.save.slot_id = 4u;
    spec.args.save.reason_code = 9u;
    spec.args.save.save_token = 0x1234u;
    return spec;
}

static RcvCommandSpec make_flag_spec(uint64_t sequence,
                                     uint32_t resume_statement_no)
{
    RcvCommandSpec spec = base_spec(RCV_DOMAIN_FLAG, sequence,
                                    resume_statement_no);
    spec.args.flag.flag_id = 6u;
    spec.args.flag.value = 1;
    return spec;
}

static RcvCommandSpec make_input_spec(uint64_t sequence,
                                      uint32_t resume_statement_no)
{
    RcvCommandSpec spec = base_spec(RCV_DOMAIN_INPUT, sequence,
                                    resume_statement_no);
    spec.args.input.input_mask = 0x7u;
    spec.args.input.replay_tick = 12u;
    return spec;
}

static BcrCompletion make_completion(uint64_t instance_id, uint64_t generation,
                                     uint64_t sequence, int32_t result_code,
                                     uint64_t result_value)
{
    BcrCompletion completion;
    memset(&completion, 0, sizeof(completion));
    completion.instance_id = instance_id;
    completion.generation = generation;
    completion.sequence = sequence;
    completion.thread_id = OWNER_THREAD;
    completion.result_code = result_code;
    completion.result_value = result_value;
    return completion;
}

static int case_precheck_atomic_and_five_domains(void)
{
    FakeEngine fake;
    RcvSession session;
    BcrBackendOps ops;
    RcvSegment segment;
    RcvSegment bad_segment;
    RcvCommandSpec specs[5];
    RcvCommandSpec duplicate_specs[2];
    RcvRunResult run;
    RcvQueryResult query;
    uint32_t bad_index = 0u;
    uint32_t i;

    fake_reset(&fake);
    ops = make_ops(&fake);
    CHECK(rcv_session_init(&session, OWNER_THREAD, &ops) == BCR_OK);
    CHECK(rcv_bind_instance(&session, 900u, 1u, OWNER_THREAD) == BCR_OK);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 101u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 102u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 103u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 104u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 105u);

    specs[0] = make_voice_spec(1u, 11u);
    specs[1] = make_layer_spec(2u, 12u);
    specs[2] = make_save_spec(3u, 13u);
    specs[3] = make_flag_spec(4u, 14u);
    specs[4] = make_input_spec(5u, 15u);

    CHECK(rcv_segment_precheck(&session, &bad_segment, 99u, specs, 5u,
                               &bad_index) == BCR_OK);
    CHECK_U32(bad_index, RCV_NO_INDEX);
    duplicate_specs[0] = make_voice_spec(1u, 11u);
    duplicate_specs[1] = make_layer_spec(1u, 12u);
    CHECK(rcv_segment_precheck(&session, &bad_segment, 98u,
                               duplicate_specs, 2u, &bad_index) ==
          BCR_ERR_DUPLICATE_SEQUENCE);
    CHECK_U32(bad_index, 1u);
    CHECK_U32(bad_segment.prepared, 0u);
    CHECK_U32(session.stats.segments_prechecked, 1u);
    CHECK_U32(session.stats.precheck_rejects, 1u);
    CHECK_U32(fake.call_count, 0u);
    CHECK_U32(session.counts.total, 0u);

    {
        RcvCommandSpec invalid_specs[3];
        invalid_specs[0] = make_voice_spec(1u, 11u);
        invalid_specs[1] = make_layer_spec(2u, 12u);
        invalid_specs[2] = make_save_spec(3u, 13u);
        invalid_specs[2].args.save.slot_id = 0u;
        CHECK(rcv_segment_precheck(&session, &bad_segment, 97u,
                                   invalid_specs, 3u, &bad_index) ==
              BCR_ERR_BAD_PARAMS);
        CHECK_U32(bad_index, 2u);
        CHECK_U32(bad_segment.prepared, 0u);
        CHECK_U32(fake.call_count, 0u);
        CHECK_U32(session.counts.total, 0u);
        CHECK_U32(rcv_backend_stats(&session)->submissions, 0u);
    }

    CHECK(rcv_segment_precheck(&session, &segment, 1u, specs, 5u,
                               &bad_index) == BCR_OK);
    CHECK_U32(segment.prepared, 1u);
    CHECK_U32(segment.count, 5u);
    CHECK_U32(segment.cursor, 0u);
    CHECK_U32(bad_index, RCV_NO_INDEX);
    CHECK_U32(fake.call_count, 0u);
    CHECK_U32(rcv_effect_count(&session), 0u);

    CHECK(rcv_segment_run(&session, &segment, &run) == RCV_RUN_COMPLETED);
    CHECK_U32(run.status, RCV_RUN_COMPLETED);
    CHECK(run.error == BCR_OK);
    CHECK_U32(run.submitted_now, 5u);
    CHECK_U32(segment.cursor, 5u);
    CHECK_U32(run.recovery.complete, 1u);
    CHECK_U32(run.recovery.blocked_index, RCV_NO_INDEX);
    CHECK_U32(run.recovery.next_index, 5u);
    CHECK_U32(run.recovery.next_resume_statement_no, 0u);
    CHECK_U32(fake.call_count, 5u);
    CHECK_U32(rcv_effect_count(&session), 5u);
    CHECK_U32(session.counts.voice, 1u);
    CHECK_U32(session.counts.layer, 1u);
    CHECK_U32(session.counts.save, 1u);
    CHECK_U32(session.counts.flag, 1u);
    CHECK_U32(session.counts.input, 1u);
    CHECK_U32(session.counts.total, 5u);
    CHECK_U32(rcv_backend_stats(&session)->completed_total, 5u);
    CHECK_U32(rcv_backend_stats(&session)->effect_count, 5u);

    for (i = 0u; i < 5u; ++i) {
        const BcrCommand *call = &fake.calls[i];
        const BcrEffect *effect = rcv_effect_at(&session, i);
        CHECK(effect != NULL);
        CHECK_U64(call->sequence, (uint64_t)(i + 1u));
        CHECK_U64(call->caller_thread, OWNER_THREAD);
        CHECK_U64(effect->sequence, (uint64_t)(i + 1u));
        CHECK_U64(effect->commit_order, (uint64_t)(i + 1u));
        CHECK_U64(effect->thread_id, OWNER_THREAD);
        CHECK_U64(effect->origin.statement_no,
                  (uint64_t)(101u + i));
        CHECK_U64(effect->engine_value, (uint64_t)(101u + i));
    }
    CHECK(rcv_effect_at(&session, 0u)->kind == BCR_KIND_AUDIO_CUE);
    CHECK(rcv_effect_at(&session, 1u)->kind == BCR_KIND_PRESENT_FRAME);
    CHECK(rcv_effect_at(&session, 2u)->kind == BCR_KIND_SAVE_STATE);
    CHECK_U64(rcv_effect_at(&session, 2u)->state_before, 0u);
    CHECK_U64(rcv_effect_at(&session, 2u)->state_after, 4u);
    CHECK(rcv_effect_at(&session, 3u)->kind == BCR_KIND_SET_FLAG);
    CHECK(rcv_effect_at(&session, 4u)->kind == BCR_KIND_WAIT_INPUT);
    CHECK_U64(fake.calls[4].params.value.wait_input.resume_statement_no, 15u);

    CHECK(rcv_query(&session, 900u, 1u, 3u, &query) == BCR_QUERY_FOUND);
    CHECK(query.state == RCV_STATE_COMMITTED);
    CHECK(query.domain == RCV_DOMAIN_SAVE);
    CHECK_U64(query.origin.statement_no, 103u);
    CHECK_U64(query.caller_thread, OWNER_THREAD);
    CHECK_U64(query.engine_value, 103u);
    CHECK_U64(query.commit_order, 3u);
    CHECK(query.error == BCR_OK);
    CHECK_U32(session.stats.queries, 1u);

    CHECK(rcv_segment_run(&session, &segment, &run) == RCV_RUN_COMPLETED);
    CHECK_U32(run.submitted_now, 0u);
    CHECK_U32(fake.call_count, 5u);
    CHECK_U32(rcv_effect_count(&session), 5u);

    printf("observed domains=5 effects=5 engine_calls=%u "
           "precheck_rejects=%u\n",
           (unsigned)fake.call_count,
           (unsigned)session.stats.precheck_rejects);
    return 0;
}

static int case_lost_notification_and_recovery_point(void)
{
    FakeEngine fake;
    RcvSession session;
    BcrBackendOps ops;
    RcvSegment segment;
    RcvCommandSpec specs[3];
    RcvRunResult run;
    RcvQueryResult query;
    BcrCompletion completion;
    uint32_t bad_index = 0u;

    fake_reset(&fake);
    ops = make_ops(&fake);
    CHECK(rcv_session_init(&session, OWNER_THREAD, &ops) == BCR_OK);
    CHECK(rcv_bind_instance(&session, 900u, 1u, OWNER_THREAD) == BCR_OK);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 201u);
    fake_push(&fake, BCR_DISPOSE_PENDING, 0, 777u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 203u);

    specs[0] = make_voice_spec(1u, 21u);
    specs[1] = make_layer_spec(2u, 22u);
    specs[2] = make_flag_spec(3u, 23u);
    CHECK(rcv_segment_precheck(&session, &segment, 2u, specs, 3u,
                               &bad_index) == BCR_OK);

    CHECK(rcv_segment_run(&session, &segment, &run) ==
          RCV_RUN_STOPPED_PENDING);
    CHECK_U32(run.status, RCV_RUN_STOPPED_PENDING);
    CHECK_U32(run.submitted_now, 2u);
    CHECK_U32(segment.cursor, 2u);
    CHECK_U32(fake.call_count, 2u);
    CHECK_U32(run.recovery.complete, 0u);
    CHECK_U32(run.recovery.blocked_index, 1u);
    CHECK(run.recovery.blocked_state == RCV_STATE_PENDING);
    CHECK_U64(run.recovery.instance_id, 900u);
    CHECK_U64(run.recovery.generation, 1u);
    CHECK_U64(run.recovery.sequence, 2u);
    CHECK_U64(run.recovery.blocked_origin.statement_no, 102u);
    CHECK_U32(run.recovery.blocked_resume_statement_no, 22u);
    CHECK_U32(run.recovery.next_index, 2u);
    CHECK_U32(run.recovery.next_resume_statement_no, 23u);
    CHECK_U32(session.counts.voice, 1u);
    CHECK_U32(session.counts.layer, 0u);
    CHECK_U32(session.counts.flag, 0u);
    CHECK_U32(session.counts.total, 1u);
    CHECK_U32(rcv_effect_count(&session), 1u);

    CHECK(rcv_query(&session, 900u, 1u, 2u, &query) == BCR_QUERY_FOUND);
    CHECK(query.state == RCV_STATE_PENDING);
    CHECK(query.domain == RCV_DOMAIN_LAYER);
    CHECK_U64(query.origin.statement_no, 102u);
    CHECK_U64(query.engine_value, 777u);
    CHECK_U32(query.completion_receipts, 0u);

    CHECK(rcv_segment_run(&session, &segment, &run) ==
          RCV_RUN_BLOCKED_UNRESOLVED);
    CHECK_U32(run.submitted_now, 0u);
    CHECK_U32(fake.call_count, 2u);
    CHECK_U32(session.stats.blocked_resumes, 1u);
    CHECK_U32(rcv_effect_count(&session), 1u);
    CHECK_U32(segment.cursor, 2u);

    completion = make_completion(900u, 1u, 2u, 0, 777u);
    CHECK(rcv_ack(&session, &completion) == BCR_ACK_COMMITTED);
    CHECK_U32(session.stats.notifications, 1u);
    CHECK_U32(session.stats.late_notifications, 0u);
    CHECK_U32(session.counts.layer, 1u);
    CHECK_U32(session.counts.total, 2u);
    CHECK_U32(rcv_effect_count(&session), 2u);
    CHECK(rcv_effect_at(&session, 1u)->kind == BCR_KIND_PRESENT_FRAME);
    CHECK_U64(rcv_effect_at(&session, 1u)->commit_order, 2u);
    CHECK(rcv_effect_at(&session, 1u)->engine_value == 777u);

    CHECK(rcv_ack(&session, &completion) == BCR_ACK_DUPLICATE);
    CHECK_U32(session.stats.notifications, 2u);
    CHECK_U32(session.stats.duplicate_notifications, 1u);
    CHECK_U32(rcv_backend_stats(&session)->duplicate_acks, 1u);
    CHECK_U32(session.counts.total, 2u);
    CHECK_U32(rcv_effect_count(&session), 2u);

    CHECK(rcv_segment_refresh(&session, &segment) == BCR_OK);
    rcv_recovery_point(&segment, &run.recovery);
    CHECK_U32(run.recovery.blocked_index, RCV_NO_INDEX);
    CHECK_U32(run.recovery.next_index, 2u);
    CHECK_U32(run.recovery.next_resume_statement_no, 23u);
    CHECK_U32(run.recovery.complete, 0u);
    CHECK(segment.items[0].state == RCV_STATE_COMMITTED);
    CHECK(segment.items[1].state == RCV_STATE_COMMITTED);
    CHECK(segment.items[2].state == RCV_STATE_PLANNED);

    CHECK(rcv_segment_run(&session, &segment, &run) == RCV_RUN_COMPLETED);
    CHECK_U32(run.submitted_now, 1u);
    CHECK_U32(fake.call_count, 3u);
    CHECK_U32(run.recovery.complete, 1u);
    CHECK_U32(run.recovery.next_index, 3u);
    CHECK_U32(session.counts.voice, 1u);
    CHECK_U32(session.counts.layer, 1u);
    CHECK_U32(session.counts.flag, 1u);
    CHECK_U32(session.counts.total, 3u);
    CHECK_U32(rcv_effect_count(&session), 3u);
    CHECK_U64(fake.calls[0].sequence, 1u);
    CHECK_U64(fake.calls[1].sequence, 2u);
    CHECK_U64(fake.calls[2].sequence, 3u);
    CHECK(rcv_effect_at(&session, 2u)->kind == BCR_KIND_SET_FLAG);

    printf("observed pending_recovery_index=1 next=2 resumed=1 "
           "duplicate_acks=%u\n",
           (unsigned)session.stats.duplicate_notifications);
    return 0;
}

static int case_unknown_result_no_blind_replay(void)
{
    FakeEngine fake;
    RcvSession session;
    BcrBackendOps ops;
    RcvSegment segment;
    RcvSegment replay_segment;
    RcvCommandSpec specs[2];
    RcvCommandSpec replay_specs[1];
    RcvRunResult run;
    RcvQueryResult query;
    BcrCompletion completion;
    uint32_t bad_index = 0u;
    FakeEngine fake2;
    RcvSession session2;
    BcrBackendOps ops2;
    RcvSegment segment2;
    RcvCommandSpec specs2[1];
    RcvRunResult run2;
    BcrCompletion cancel_or_fail;

    fake_reset(&fake);
    ops = make_ops(&fake);
    CHECK(rcv_session_init(&session, OWNER_THREAD, &ops) == BCR_OK);
    CHECK(rcv_bind_instance(&session, 900u, 1u, OWNER_THREAD) == BCR_OK);
    fake_push(&fake, BCR_DISPOSE_UNKNOWN, 0, 501u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 502u);

    specs[0] = make_input_spec(1u, 31u);
    specs[1] = make_save_spec(2u, 32u);
    CHECK(rcv_segment_precheck(&session, &segment, 3u, specs, 2u,
                               &bad_index) == BCR_OK);
    CHECK(rcv_segment_run(&session, &segment, &run) ==
          RCV_RUN_STOPPED_UNKNOWN);
    CHECK_U32(run.status, RCV_RUN_STOPPED_UNKNOWN);
    CHECK_U32(run.submitted_now, 1u);
    CHECK_U32(segment.cursor, 1u);
    CHECK_U32(fake.call_count, 1u);
    CHECK_U32(run.recovery.blocked_index, 0u);
    CHECK(run.recovery.blocked_state == RCV_STATE_UNKNOWN);
    CHECK_U64(run.recovery.sequence, 1u);
    CHECK_U64(run.recovery.blocked_origin.statement_no, 101u);
    CHECK_U32(run.recovery.blocked_resume_statement_no, 31u);
    CHECK_U32(run.recovery.next_index, 1u);
    CHECK_U32(run.recovery.next_resume_statement_no, 32u);
    CHECK_U32(session.counts.total, 0u);
    CHECK_U32(rcv_effect_count(&session), 0u);
    CHECK_U32(rcv_backend_stats(&session)->unknown_count, 1u);

    CHECK(rcv_query(&session, 900u, 1u, 1u, &query) == BCR_QUERY_FOUND);
    CHECK(query.state == RCV_STATE_UNKNOWN);
    CHECK(query.domain == RCV_DOMAIN_INPUT);
    CHECK(query.error == BCR_OK);
    CHECK(query.engine_value == 501u);

    CHECK(rcv_segment_run(&session, &segment, &run) ==
          RCV_RUN_BLOCKED_UNRESOLVED);
    CHECK_U32(run.submitted_now, 0u);
    CHECK_U32(fake.call_count, 1u);
    CHECK_U32(session.stats.blocked_resumes, 1u);
    CHECK_U32(session.counts.total, 0u);

    replay_specs[0] = make_input_spec(1u, 31u);
    CHECK(rcv_segment_precheck(&session, &replay_segment, 4u,
                               replay_specs, 1u, &bad_index) ==
          BCR_ERR_DUPLICATE_SEQUENCE);
    CHECK_U32(bad_index, 0u);
    CHECK_U32(session.stats.blind_replay_rejects, 1u);
    CHECK_U32(session.stats.precheck_rejects, 1u);
    CHECK_U32(fake.call_count, 1u);
    CHECK_U32(session.counts.total, 0u);

    completion = make_completion(900u, 1u, 1u, 0, 501u);
    CHECK(rcv_ack(&session, &completion) == BCR_ACK_COMMITTED);
    CHECK_U32(session.stats.notifications, 1u);
    CHECK_U32(session.stats.late_notifications, 1u);
    CHECK_U32(rcv_backend_stats(&session)->late_unknown_commits, 1u);
    CHECK_U32(session.counts.input, 1u);
    CHECK_U32(session.counts.total, 1u);
    CHECK_U32(rcv_effect_count(&session), 1u);
    CHECK(rcv_effect_at(&session, 0u)->kind == BCR_KIND_WAIT_INPUT);
    CHECK(rcv_ack(&session, &completion) == BCR_ACK_DUPLICATE);
    CHECK_U32(session.stats.duplicate_notifications, 1u);
    CHECK_U32(rcv_effect_count(&session), 1u);

    CHECK(rcv_segment_run(&session, &segment, &run) == RCV_RUN_COMPLETED);
    CHECK_U32(run.submitted_now, 1u);
    CHECK_U32(fake.call_count, 2u);
    CHECK_U32(session.counts.input, 1u);
    CHECK_U32(session.counts.save, 1u);
    CHECK_U32(session.counts.total, 2u);
    CHECK_U32(run.recovery.complete, 1u);

    /* Unknown resolved by an explicit failure produces no effect. */
    fake_reset(&fake2);
    ops2 = make_ops(&fake2);
    CHECK(rcv_session_init(&session2, OWNER_THREAD, &ops2) == BCR_OK);
    CHECK(rcv_bind_instance(&session2, 901u, 1u, OWNER_THREAD) == BCR_OK);
    fake_push(&fake2, BCR_DISPOSE_UNKNOWN, 0, 601u);
    specs2[0] = make_save_spec(1u, 41u);
    specs2[0].instance_id = 901u;
    CHECK(rcv_segment_precheck(&session2, &segment2, 5u, specs2, 1u,
                               &bad_index) == BCR_OK);
    CHECK(rcv_segment_run(&session2, &segment2, &run2) ==
          RCV_RUN_STOPPED_UNKNOWN);
    cancel_or_fail = make_completion(901u, 1u, 1u, -5, 601u);
    CHECK(rcv_ack(&session2, &cancel_or_fail) == BCR_ACK_FAILED);
    CHECK_U32(session2.stats.late_notifications, 1u);
    CHECK_U32(session2.counts.total, 0u);
    CHECK_U32(rcv_effect_count(&session2), 0u);
    CHECK_U32(rcv_backend_stats(&session2)->failed_total, 1u);
    CHECK(rcv_segment_run(&session2, &segment2, &run2) ==
          RCV_RUN_STOPPED_FAILED);
    CHECK_U32(run2.submitted_now, 0u);
    CHECK_U32(fake2.call_count, 1u);
    CHECK_U32(run2.recovery.blocked_index, 0u);
    CHECK(run2.recovery.blocked_state == RCV_STATE_FAILED);
    CHECK_U32(session2.counts.total, 0u);

    printf("observed blind_replay_rejects=%u unknown_late=%u "
           "unknown_failed_effects=0\n",
           (unsigned)session.stats.blind_replay_rejects,
           (unsigned)session.stats.late_notifications);
    return 0;
}

static int case_cancel_late_and_duplicate_notifications(void)
{
    FakeEngine fake;
    RcvSession session;
    BcrBackendOps ops;
    RcvSegment segment;
    RcvSegment segment2;
    RcvSegment segment3;
    RcvSegment segment4;
    RcvCommandSpec specs[2];
    RcvCommandSpec specs2[3];
    RcvCommandSpec spec3[1];
    RcvCommandSpec spec4[2];
    RcvRunResult run;
    RcvQueryResult query;
    BcrCompletion completion;
    uint32_t bad_index = 0u;

    fake_reset(&fake);
    ops = make_ops(&fake);
    CHECK(rcv_session_init(&session, OWNER_THREAD, &ops) == BCR_OK);
    CHECK(rcv_bind_instance(&session, 900u, 1u, OWNER_THREAD) == BCR_OK);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 701u);
    fake_push(&fake, BCR_DISPOSE_PENDING, 0, 702u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 703u);
    fake_push(&fake, BCR_DISPOSE_PENDING, 0, 704u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 705u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 706u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 707u);

    specs[0] = make_voice_spec(1u, 51u);
    specs[1] = make_layer_spec(2u, 52u);
    CHECK(rcv_segment_precheck(&session, &segment, 6u, specs, 2u,
                               &bad_index) == BCR_OK);
    CHECK(rcv_segment_run(&session, &segment, &run) ==
          RCV_RUN_STOPPED_PENDING);
    CHECK_U32(session.counts.voice, 1u);
    CHECK_U32(session.counts.layer, 0u);
    CHECK_U32(session.counts.total, 1u);
    CHECK_U32(fake.call_count, 2u);

    CHECK(rcv_cancel(&session, 900u, 1u, 2u, OWNER_THREAD, 55u) ==
          RCV_CANCEL_APPLIED);
    CHECK_U32(session.stats.cancel_applied, 1u);
    CHECK(rcv_query(&session, 900u, 1u, 2u, &query) == BCR_QUERY_FOUND);
    CHECK(query.state == RCV_STATE_CANCELLED);
    CHECK(query.domain == RCV_DOMAIN_LAYER);
    CHECK(query.engine_code == (int32_t)RCV_CANCEL_RESULT_CODE);
    CHECK(query.engine_value == 55u);
    CHECK_U32(session.counts.total, 1u);
    CHECK_U32(rcv_effect_count(&session), 1u);

    CHECK(rcv_cancel(&session, 900u, 1u, 2u, OWNER_THREAD, 56u) ==
          RCV_CANCEL_ALREADY_SETTLED);
    CHECK_U32(session.stats.cancel_applied, 1u);
    CHECK_U32(session.stats.cancel_misses, 1u);
    CHECK(rcv_cancel(&session, 900u, 1u, 1u, OWNER_THREAD, 57u) ==
          RCV_CANCEL_ALREADY_SETTLED);
    CHECK(rcv_cancel(&session, 900u, 1u, 2u, OTHER_THREAD, 58u) ==
          RCV_CANCEL_WRONG_THREAD);
    CHECK(rcv_cancel(&session, 900u, 1u, 2u, OWNER_THREAD, 0u) ==
          RCV_CANCEL_INVALID_ARGUMENT);
    CHECK(rcv_cancel(&session, 900u, 1u, 999u, OWNER_THREAD, 58u) ==
          RCV_CANCEL_NOT_FOUND);
    CHECK_U32(session.counts.total, 1u);
    CHECK_U32(rcv_effect_count(&session), 1u);

    completion = make_completion(900u, 1u, 2u, 0, 702u);
    CHECK(rcv_ack(&session, &completion) == BCR_ACK_DUPLICATE);
    CHECK_U32(session.stats.duplicate_notifications, 1u);
    CHECK_U32(session.counts.layer, 0u);
    CHECK_U32(session.counts.total, 1u);
    CHECK_U32(rcv_effect_count(&session), 1u);
    CHECK(rcv_segment_run(&session, &segment, &run) ==
          RCV_RUN_STOPPED_CANCELLED);
    CHECK_U32(run.submitted_now, 0u);
    CHECK_U32(fake.call_count, 2u);
    CHECK_U32(run.recovery.blocked_index, 1u);
    CHECK(run.recovery.blocked_state == RCV_STATE_CANCELLED);

    specs2[0] = make_save_spec(3u, 53u);
    specs2[1] = make_flag_spec(4u, 54u);
    specs2[2] = make_input_spec(5u, 55u);
    CHECK(rcv_segment_precheck(&session, &segment2, 7u, specs2, 3u,
                               &bad_index) == BCR_OK);
    CHECK(rcv_segment_run(&session, &segment2, &run) ==
          RCV_RUN_STOPPED_PENDING);
    CHECK_U32(run.submitted_now, 2u);
    CHECK_U32(fake.call_count, 4u);
    CHECK_U32(session.counts.save, 1u);
    CHECK_U32(session.counts.flag, 0u);
    CHECK_U32(session.counts.total, 2u);
    CHECK(rcv_cancel(&session, 900u, 1u, 4u, OWNER_THREAD, 66u) ==
          RCV_CANCEL_APPLIED);
    CHECK_U32(session.stats.cancel_applied, 2u);
    completion = make_completion(900u, 1u, 4u, 0, 704u);
    CHECK(rcv_ack(&session, &completion) == BCR_ACK_DUPLICATE);
    CHECK_U32(session.stats.duplicate_notifications, 2u);
    CHECK(rcv_segment_run(&session, &segment2, &run) ==
          RCV_RUN_STOPPED_CANCELLED);
    CHECK_U32(run.submitted_now, 0u);
    CHECK_U32(fake.call_count, 4u);
    CHECK_U32(session.counts.total, 2u);

    spec3[0] = make_input_spec(5u, 55u);
    CHECK(rcv_segment_precheck(&session, &segment3, 8u, spec3, 1u,
                               &bad_index) == BCR_OK);
    CHECK(rcv_segment_run(&session, &segment3, &run) == RCV_RUN_COMPLETED);
    CHECK_U32(run.submitted_now, 1u);
    CHECK_U32(fake.call_count, 5u);
    CHECK_U32(session.counts.input, 1u);
    CHECK_U32(session.counts.total, 3u);

    spec4[0] = make_layer_spec(6u, 56u);
    spec4[1] = make_flag_spec(7u, 57u);
    CHECK(rcv_segment_precheck(&session, &segment4, 9u, spec4, 2u,
                               &bad_index) == BCR_OK);
    CHECK(rcv_segment_run(&session, &segment4, &run) == RCV_RUN_COMPLETED);
    CHECK_U32(run.submitted_now, 2u);
    CHECK_U32(fake.call_count, 7u);
    CHECK_U32(session.counts.voice, 1u);
    CHECK_U32(session.counts.layer, 1u);
    CHECK_U32(session.counts.save, 1u);
    CHECK_U32(session.counts.flag, 1u);
    CHECK_U32(session.counts.input, 1u);
    CHECK_U32(session.counts.total, 5u);
    CHECK_U32(rcv_effect_count(&session), 5u);
    CHECK_U32(rcv_backend_stats(&session)->failed_total, 2u);
    CHECK_U32(rcv_backend_stats(&session)->duplicate_acks, 2u);
    CHECK_U32(rcv_backend_stats(&session)->completed_total, 5u);

    printf("observed cancelled_domains=2 duplicate_notifications=%u "
           "each_domain_effect=1 total=5\n",
           (unsigned)session.stats.duplicate_notifications);
    return 0;
}

static int case_generation_abandon_and_stale_notification(void)
{
    FakeEngine fake;
    RcvSession session;
    BcrBackendOps ops;
    RcvSegment segment;
    RcvSegment old_replay;
    RcvSegment new_segment;
    RcvCommandSpec specs[2];
    RcvCommandSpec old_spec[1];
    RcvCommandSpec new_specs[2];
    RcvRunResult run;
    RcvQueryResult query;
    BcrCompletion completion;
    uint32_t bad_index = 0u;

    fake_reset(&fake);
    ops = make_ops(&fake);
    CHECK(rcv_session_init(&session, OWNER_THREAD, &ops) == BCR_OK);
    CHECK(rcv_bind_instance(&session, 900u, 1u, OWNER_THREAD) == BCR_OK);
    fake_push(&fake, BCR_DISPOSE_PENDING, 0, 801u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 802u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 803u);

    specs[0] = make_voice_spec(1u, 61u);
    specs[1] = make_layer_spec(2u, 62u);
    CHECK(rcv_segment_precheck(&session, &segment, 10u, specs, 2u,
                               &bad_index) == BCR_OK);
    CHECK(rcv_segment_run(&session, &segment, &run) ==
          RCV_RUN_STOPPED_PENDING);
    CHECK_U32(fake.call_count, 1u);
    CHECK_U32(session.counts.total, 0u);

    CHECK(rcv_replace_generation(&session, 900u, 1u, 2u, OWNER_THREAD) ==
          BCR_OK);
    CHECK_U32(session.stats.generation_replacements, 1u);
    CHECK_U32(rcv_backend_stats(&session)->abandoned_count, 1u);
    CHECK_U32(rcv_backend_stats(&session)->pending_count, 0u);
    CHECK(rcv_segment_refresh(&session, &segment) == BCR_OK);
    CHECK(segment.items[0].state == RCV_STATE_ABANDONED);
    rcv_recovery_point(&segment, &run.recovery);
    CHECK_U32(run.recovery.blocked_index, 0u);
    CHECK(run.recovery.blocked_state == RCV_STATE_ABANDONED);
    CHECK(rcv_segment_run(&session, &segment, &run) ==
          RCV_RUN_STOPPED_ABANDONED);
    CHECK_U32(run.submitted_now, 0u);
    CHECK_U32(fake.call_count, 1u);
    CHECK_U32(session.counts.total, 0u);

    completion = make_completion(900u, 1u, 1u, 0, 801u);
    CHECK(rcv_ack(&session, &completion) == BCR_ACK_STALE_GENERATION);
    CHECK_U32(session.stats.notifications, 1u);
    CHECK_U32(session.stats.stale_generation_notifications, 1u);
    CHECK_U32(rcv_backend_stats(&session)->stale_generation_acks, 1u);
    CHECK_U32(session.counts.total, 0u);
    CHECK_U32(rcv_effect_count(&session), 0u);
    CHECK(rcv_cancel(&session, 900u, 1u, 1u, OWNER_THREAD, 71u) ==
          RCV_CANCEL_STALE_GENERATION);
    CHECK(rcv_query(&session, 900u, 1u, 1u, &query) == BCR_QUERY_FOUND);
    CHECK(query.state == RCV_STATE_ABANDONED);

    old_spec[0] = make_voice_spec(1u, 61u);
    CHECK(rcv_segment_precheck(&session, &old_replay, 11u, old_spec, 1u,
                               &bad_index) == BCR_ERR_STALE_GENERATION);
    CHECK_U32(bad_index, 0u);
    CHECK_U32(fake.call_count, 1u);
    CHECK_U32(session.counts.total, 0u);

    new_specs[0] = make_save_spec(1u, 63u);
    new_specs[0].generation = 2u;
    new_specs[1] = make_flag_spec(2u, 64u);
    new_specs[1].generation = 2u;
    CHECK(rcv_segment_precheck(&session, &new_segment, 12u, new_specs, 2u,
                               &bad_index) == BCR_OK);
    CHECK(rcv_segment_run(&session, &new_segment, &run) ==
          RCV_RUN_COMPLETED);
    CHECK_U32(run.submitted_now, 2u);
    CHECK_U32(fake.call_count, 3u);
    CHECK_U32(session.counts.voice, 0u);
    CHECK_U32(session.counts.save, 1u);
    CHECK_U32(session.counts.flag, 1u);
    CHECK_U32(session.counts.total, 2u);
    CHECK_U32(rcv_effect_count(&session), 2u);
    CHECK_U64(rcv_effect_at(&session, 0u)->generation, 2u);
    CHECK_U64(rcv_effect_at(&session, 1u)->generation, 2u);
    CHECK(rcv_effect_at(&session, 0u)->kind == BCR_KIND_SAVE_STATE);
    CHECK(rcv_effect_at(&session, 1u)->kind == BCR_KIND_SET_FLAG);
    CHECK_U32(session.stats.stale_generation_notifications, 1u);

    printf("observed old_gen_abandoned=1 stale_ack_no_effect=1 "
           "new_gen_effects=2\n");
    return 0;
}

static int case_engine_reject_and_dispatch_error_recovery(void)
{
    FakeEngine fake;
    RcvSession session;
    BcrBackendOps ops;
    RcvSegment segment;
    RcvSegment replay_segment;
    RcvSegment next_segment;
    RcvCommandSpec specs[2];
    RcvCommandSpec replay_specs[1];
    RcvCommandSpec next_spec[1];
    RcvRunResult run;
    RcvQueryResult query;
    BcrCompletion completion;
    uint32_t bad_index = 0u;

    fake_reset(&fake);
    ops = make_ops(&fake);
    CHECK(rcv_session_init(&session, OWNER_THREAD, &ops) == BCR_OK);
    CHECK(rcv_bind_instance(&session, 900u, 1u, OWNER_THREAD) == BCR_OK);
    fake_push(&fake, BCR_DISPOSE_REJECT_PRECOMMIT, -42, 0u);
    fake_push_full(&fake, BCR_ERR_UNSUPPORTED, BCR_DISPOSE_PENDING, 0, 901u);

    specs[0] = make_voice_spec(1u, 71u);
    specs[1] = make_flag_spec(2u, 72u);
    CHECK(rcv_segment_precheck(&session, &segment, 13u, specs, 2u,
                               &bad_index) == BCR_OK);
    CHECK(rcv_segment_run(&session, &segment, &run) ==
          RCV_RUN_STOPPED_REJECTED);
    CHECK_U32(run.status, RCV_RUN_STOPPED_REJECTED);
    CHECK(run.error == BCR_ERR_ENGINE_REJECTED);
    CHECK_U32(run.submitted_now, 1u);
    CHECK_U32(segment.cursor, 1u);
    CHECK_U32(fake.call_count, 1u);
    CHECK_U32(run.recovery.blocked_index, 0u);
    CHECK(run.recovery.blocked_state == RCV_STATE_REJECTED);
    CHECK_U64(run.recovery.blocked_origin.statement_no, 101u);
    CHECK_U32(run.recovery.blocked_resume_statement_no, 71u);
    CHECK_U32(run.recovery.next_index, 1u);
    CHECK_U32(run.recovery.next_resume_statement_no, 72u);
    CHECK_U32(session.counts.total, 0u);
    CHECK_U32(rcv_effect_count(&session), 0u);
    CHECK(rcv_query(&session, 900u, 1u, 1u, &query) == BCR_QUERY_FOUND);
    CHECK(query.state == RCV_STATE_REJECTED);
    CHECK(query.error == BCR_ERR_ENGINE_REJECTED);
    CHECK(query.engine_code == -42);

    replay_specs[0] = make_voice_spec(1u, 71u);
    CHECK(rcv_segment_precheck(&session, &replay_segment, 14u,
                               replay_specs, 1u, &bad_index) ==
          BCR_ERR_DUPLICATE_SEQUENCE);
    CHECK_U32(session.stats.blind_replay_rejects, 1u);
    CHECK_U32(fake.call_count, 1u);

    next_spec[0] = make_flag_spec(2u, 72u);
    CHECK(rcv_segment_precheck(&session, &next_segment, 15u, next_spec, 1u,
                               &bad_index) == BCR_OK);
    CHECK(rcv_segment_run(&session, &next_segment, &run) ==
          RCV_RUN_STOPPED_UNKNOWN);
    CHECK_U32(run.submitted_now, 1u);
    CHECK_U32(fake.call_count, 2u);
    CHECK_U32(run.recovery.blocked_index, 0u);
    CHECK(run.recovery.blocked_state == RCV_STATE_UNKNOWN);
    CHECK_U64(run.recovery.blocked_origin.statement_no, 102u);
    CHECK(rcv_query(&session, 900u, 1u, 2u, &query) == BCR_QUERY_FOUND);
    CHECK(query.state == RCV_STATE_UNKNOWN);
    CHECK(query.error == BCR_ERR_UNSUPPORTED);
    CHECK_U32(session.counts.total, 0u);

    completion = make_completion(900u, 1u, 2u, 0, 901u);
    CHECK(rcv_ack(&session, &completion) == BCR_ACK_COMMITTED);
    CHECK_U32(session.stats.late_notifications, 1u);
    CHECK_U32(session.counts.flag, 1u);
    CHECK_U32(session.counts.total, 1u);
    CHECK_U32(rcv_effect_count(&session), 1u);
    CHECK(rcv_segment_run(&session, &next_segment, &run) ==
          RCV_RUN_COMPLETED);
    CHECK_U32(run.submitted_now, 0u);
    CHECK_U32(fake.call_count, 2u);
    CHECK_U32(run.recovery.complete, 1u);

    printf("observed engine_rejected_consumes_seq=1 "
           "callback_error_unknown_resolved=1\n");
    return 0;
}

typedef struct ScriptResult {
    RcvCounts counts;
    RcvStats stats;
    BcrStats backend;
    BcrEffect effects[8];
    uint32_t effect_count;
    RcvQueryResult queries[5];
    RcvQueryResult query_states[5];
    RcvRunStatus final_status;
    RcvRecoveryPoint recovery;
} ScriptResult;

static int run_independent_replay(FakeEngine *fake, RcvSession *session,
                                  RcvSegment *segment, ScriptResult *out)
{
    BcrBackendOps ops = make_ops(fake);
    RcvCommandSpec specs[5];
    BcrCompletion completion;
    RcvRunResult run;
    uint32_t bad_index = 0u;
    uint32_t i;

    memset(out, 0, sizeof(*out));
    fake_reset(fake);
    CHECK(rcv_session_init(session, OWNER_THREAD, &ops) == BCR_OK);
    CHECK(rcv_bind_instance(session, 900u, 1u, OWNER_THREAD) == BCR_OK);
    fake_push(fake, BCR_DISPOSE_PENDING, 0, 1001u);
    fake_push(fake, BCR_DISPOSE_IMMEDIATE, 0, 1002u);
    fake_push(fake, BCR_DISPOSE_UNKNOWN, 0, 1003u);
    fake_push(fake, BCR_DISPOSE_PENDING, 0, 1004u);
    fake_push(fake, BCR_DISPOSE_IMMEDIATE, 0, 1005u);

    specs[0] = make_voice_spec(1u, 81u);
    specs[1] = make_layer_spec(2u, 82u);
    specs[2] = make_save_spec(3u, 83u);
    specs[3] = make_flag_spec(4u, 84u);
    specs[4] = make_input_spec(5u, 85u);
    CHECK(rcv_segment_precheck(session, segment, 16u, specs, 5u,
                               &bad_index) == BCR_OK);

    CHECK(rcv_segment_run(session, segment, &run) ==
          RCV_RUN_STOPPED_PENDING);
    completion = make_completion(900u, 1u, 1u, 0, 1001u);
    CHECK(rcv_ack(session, &completion) == BCR_ACK_COMMITTED);
    CHECK(rcv_ack(session, &completion) == BCR_ACK_DUPLICATE);

    CHECK(rcv_segment_run(session, segment, &run) ==
          RCV_RUN_STOPPED_UNKNOWN);
    completion = make_completion(900u, 1u, 3u, 0, 1003u);
    CHECK(rcv_ack(session, &completion) == BCR_ACK_COMMITTED);

    CHECK(rcv_segment_run(session, segment, &run) ==
          RCV_RUN_STOPPED_PENDING);
    completion = make_completion(900u, 1u, 4u, 0, 1004u);
    CHECK(rcv_ack(session, &completion) == BCR_ACK_COMMITTED);
    CHECK(rcv_ack(session, &completion) == BCR_ACK_DUPLICATE);

    out->final_status = rcv_segment_run(session, segment, &run);
    CHECK(out->final_status == RCV_RUN_COMPLETED);
    out->recovery = run.recovery;
    out->counts = *rcv_counts(session);
    out->stats = *rcv_stats(session);
    out->backend = *rcv_backend_stats(session);
    out->effect_count = rcv_effect_count(session);
    CHECK_U32(out->effect_count, 5u);
    for (i = 0u; i < out->effect_count; ++i)
        out->effects[i] = *rcv_effect_at(session, i);
    for (i = 0u; i < 5u; ++i) {
        CHECK(rcv_query(session, 900u, 1u, i + 1u, &out->queries[i]) ==
              BCR_QUERY_FOUND);
        out->query_states[i] = out->queries[i];
    }
    return 0;
}

static int case_independent_backend_replay_and_exact_counts(void)
{
    FakeEngine fake_first;
    FakeEngine fake_second;
    RcvSession session_first;
    RcvSession session_second;
    RcvSegment segment_first;
    RcvSegment segment_second;
    ScriptResult first;
    ScriptResult second;
    uint32_t i;

    if (run_independent_replay(&fake_first, &session_first, &segment_first,
                               &first) != 0)
        return 1;
    if (run_independent_replay(&fake_second, &session_second, &segment_second,
                               &second) != 0)
        return 1;

    CHECK_U32(first.counts.voice, 1u);
    CHECK_U32(first.counts.layer, 1u);
    CHECK_U32(first.counts.save, 1u);
    CHECK_U32(first.counts.flag, 1u);
    CHECK_U32(first.counts.input, 1u);
    CHECK_U32(first.counts.total, 5u);
    CHECK_U32(first.effect_count, 5u);
    CHECK_U32(first.backend.completed_total, 5u);
    CHECK_U32(first.backend.failed_total, 0u);
    CHECK_U32(first.backend.accepted_late_unknown, 1u);
    CHECK_U32(first.backend.late_unknown_commits, 1u);
    CHECK_U32(first.backend.duplicate_acks, 2u);
    CHECK_U32(first.stats.notifications, 5u);
    CHECK_U32(first.stats.duplicate_notifications, 2u);
    CHECK_U32(first.stats.late_notifications, 1u);
    CHECK_U32(first.backend.engine_calls, 5u);
    CHECK_U32(first.recovery.complete, 1u);
    CHECK_U32(first.recovery.blocked_index, RCV_NO_INDEX);
    CHECK_U32(first.recovery.next_index, 5u);
    CHECK(first.final_status == RCV_RUN_COMPLETED);

    CHECK(rcv_effect_at(&session_first, 0u)->kind == BCR_KIND_AUDIO_CUE);
    CHECK(rcv_effect_at(&session_first, 1u)->kind == BCR_KIND_PRESENT_FRAME);
    CHECK(rcv_effect_at(&session_first, 2u)->kind == BCR_KIND_SAVE_STATE);
    CHECK(rcv_effect_at(&session_first, 3u)->kind == BCR_KIND_SET_FLAG);
    CHECK(rcv_effect_at(&session_first, 4u)->kind == BCR_KIND_WAIT_INPUT);
    for (i = 0u; i < 5u; ++i) {
        CHECK(first.queries[i].state == RCV_STATE_COMMITTED);
        CHECK(first.query_states[i].state == RCV_STATE_COMMITTED);
        CHECK_U64(first.queries[i].origin.statement_no,
                  (uint64_t)(101u + i));
        CHECK_U64(first.queries[i].commit_order, (uint64_t)(i + 1u));
    }

    CHECK(memcmp(&first.counts, &second.counts, sizeof(first.counts)) == 0);
    CHECK(memcmp(&first.stats, &second.stats, sizeof(first.stats)) == 0);
    CHECK(memcmp(&first.backend, &second.backend,
                 sizeof(first.backend)) == 0);
    CHECK(memcmp(&first.effects, &second.effects,
                 sizeof(first.effects[0]) * 5u) == 0);
    CHECK(memcmp(&first.queries, &second.queries,
                 sizeof(first.queries)) == 0);
    CHECK(memcmp(&first.recovery, &second.recovery,
                 sizeof(first.recovery)) == 0);
    CHECK_U32(fake_first.call_count, fake_second.call_count);
    CHECK(memcmp(&fake_first.calls, &fake_second.calls,
                 sizeof(fake_first.calls[0]) * 5u) == 0);

    printf("observed independent_backend_replay=1 effects_per_domain=1 "
           "total=5 duplicates=2 late_unknown=1\n");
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
    if (run_case("precheck_atomic_and_five_domains",
                 case_precheck_atomic_and_five_domains) != 0)
        return 1;
    ++cases;
    if (run_case("lost_notification_and_recovery_point",
                 case_lost_notification_and_recovery_point) != 0)
        return 1;
    ++cases;
    if (run_case("unknown_result_no_blind_replay",
                 case_unknown_result_no_blind_replay) != 0)
        return 1;
    ++cases;
    if (run_case("cancel_late_and_duplicate_notifications",
                 case_cancel_late_and_duplicate_notifications) != 0)
        return 1;
    ++cases;
    if (run_case("generation_abandon_and_stale_notification",
                 case_generation_abandon_and_stale_notification) != 0)
        return 1;
    ++cases;
    if (run_case("engine_reject_and_dispatch_error_recovery",
                 case_engine_reject_and_dispatch_error_recovery) != 0)
        return 1;
    ++cases;
    if (run_case("independent_backend_replay_and_exact_counts",
                 case_independent_backend_replay_and_exact_counts) != 0)
        return 1;

    printf("RCV_RECOVERY_FIXTURE PASS cases=%u assertions=%u\n", cases,
           g_total_checks);
    return 0;
}
