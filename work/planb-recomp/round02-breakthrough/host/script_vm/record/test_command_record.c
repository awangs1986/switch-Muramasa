#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "command_record.h"

#define OWNER_THREAD ((uint64_t)7u)
#define OTHER_THREAD ((uint64_t)99u)
#define FAKE_MAX_STEPS 160u
#define FAKE_MAX_CALLS 160u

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

static int expect_i32(int32_t actual, int32_t expected, const char *expr,
                      int line)
{
    ++g_case_checks;
    if (actual == expected)
        return 1;
    fprintf(stderr, "FAIL case=%s line=%d expr=%s actual=%d expected=%d\n",
            g_case_name, line, expr, (int)actual, (int)expected);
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

#define CHECK_I32(actual, expected)                                          \
    do {                                                                     \
        if (!expect_i32((int32_t)(actual), (int32_t)(expected), #actual,     \
                        __LINE__))                                           \
            return 1;                                                        \
    } while (0)

static void copy_text(char destination[BCR_TEXT_CAP], const char *source)
{
    size_t i = 0u;
    while (i + 1u < (size_t)BCR_TEXT_CAP && source[i] != '\0') {
        destination[i] = source[i];
        ++i;
    }
    destination[i] = '\0';
}

static void fake_reset(FakeEngine *fake)
{
    memset(fake, 0, sizeof(*fake));
}

static void fake_push(FakeEngine *fake, BcrDisposition disposition,
                      int32_t result_code, uint64_t result_value)
{
    FakeStep *step;
    assert(fake->step_count < FAKE_MAX_STEPS);
    step = &fake->steps[fake->step_count];
    fake->step_count += 1u;
    step->return_error = BCR_OK;
    step->disposition = disposition;
    step->result_code = result_code;
    step->result_value = result_value;
}

static void fake_push_error(FakeEngine *fake, BcrError error)
{
    FakeStep *step;
    assert(fake->step_count < FAKE_MAX_STEPS);
    step = &fake->steps[fake->step_count];
    fake->step_count += 1u;
    step->return_error = error;
    step->disposition = (BcrDisposition)0;
    step->result_code = 0;
    step->result_value = 0u;
}

static BcrError fake_dispatch(void *context, const BcrCommand *command,
                              BcrEngineReply *reply)
{
    FakeEngine *fake = (FakeEngine *)context;
    const FakeStep *step;

    if (fake->call_count < FAKE_MAX_CALLS)
        fake->calls[fake->call_count] = *command;
    fake->call_count += 1u;

    if (fake->step_next >= fake->step_count) {
        /* Deliberately malformed default reply: a missing scripted answer
         * cannot be mistaken for successful engine acceptance. */
        reply->disposition = (BcrDisposition)0;
        reply->result_code = 0;
        reply->result_value = 0u;
        return BCR_ERR_UNSUPPORTED;
    }
    step = &fake->steps[fake->step_next];
    fake->step_next += 1u;
    reply->disposition = step->disposition;
    reply->result_code = step->result_code;
    reply->result_value = step->result_value;
    return step->return_error;
}

static BcrError fake_backend_init(BcrBackend *backend, FakeEngine *fake)
{
    BcrBackendOps ops;
    fake_reset(fake);
    ops.context = fake;
    ops.dispatch = fake_dispatch;
    return bcr_backend_init(backend, OWNER_THREAD, &ops);
}

static BcrCommand command_base(uint64_t instance_id, uint64_t generation,
                               uint64_t sequence, uint64_t thread_id)
{
    BcrCommand command;
    uint32_t seq32 = (uint32_t)sequence;

    memset(&command, 0, sizeof(command));
    command.instance_id = instance_id;
    command.generation = generation;
    command.sequence = sequence;
    command.origin.script_id = 41u;
    command.origin.script_version = 3u;
    command.origin.source_offset = 0x1000u + seq32 * 8u;
    command.origin.converted_offset = 0x2000u + seq32 * 8u;
    command.origin.statement_no = 100u + seq32;
    command.caller_thread = thread_id;
    return command;
}

static BcrCommand make_show_text(uint64_t instance_id, uint64_t generation,
                                 uint64_t sequence, uint64_t thread_id,
                                 uint32_t text_id, const char *text)
{
    BcrCommand command =
        command_base(instance_id, generation, sequence, thread_id);
    BcrShowTextArgs *args = &command.params.value.show_text;

    command.kind = BCR_KIND_SHOW_TEXT;
    command.params.kind = BCR_PARAM_SHOW_TEXT;
    args->text_id = text_id;
    args->style_id = 2u;
    args->box_x = 10u;
    args->box_y = 20u;
    args->box_w = 320u;
    args->box_h = 80u;
    copy_text(args->text, text);
    return command;
}

static BcrCommand make_wait_input(uint64_t instance_id, uint64_t generation,
                                  uint64_t sequence, uint64_t thread_id,
                                  uint64_t input_mask, uint32_t tick)
{
    BcrCommand command =
        command_base(instance_id, generation, sequence, thread_id);
    BcrWaitInputArgs *args = &command.params.value.wait_input;

    command.kind = BCR_KIND_WAIT_INPUT;
    command.params.kind = BCR_PARAM_WAIT_INPUT;
    args->input_mask = input_mask;
    args->replay_tick = tick;
    args->resume_statement_no = 200u + (uint32_t)sequence;
    return command;
}

static BcrCommand make_set_flag(uint64_t instance_id, uint64_t generation,
                                uint64_t sequence, uint64_t thread_id,
                                uint32_t flag_id, int32_t value)
{
    BcrCommand command =
        command_base(instance_id, generation, sequence, thread_id);
    BcrSetFlagArgs *args = &command.params.value.set_flag;

    command.kind = BCR_KIND_SET_FLAG;
    command.params.kind = BCR_PARAM_SET_FLAG;
    args->flag_id = flag_id;
    args->value = value;
    return command;
}

static BcrCommand make_audio_cue(uint64_t instance_id, uint64_t generation,
                                 uint64_t sequence, uint64_t thread_id,
                                 uint32_t cue_id, uint32_t track_id,
                                 uint32_t tick)
{
    BcrCommand command =
        command_base(instance_id, generation, sequence, thread_id);
    BcrAudioCueArgs *args = &command.params.value.audio_cue;

    command.kind = BCR_KIND_AUDIO_CUE;
    command.params.kind = BCR_PARAM_AUDIO_CUE;
    args->cue_id = cue_id;
    args->track_id = track_id;
    args->volume = 80u;
    args->replay_tick = tick;
    return command;
}

static BcrCommand make_present_frame(uint64_t instance_id,
                                     uint64_t generation, uint64_t sequence,
                                     uint64_t thread_id, uint32_t surface_id,
                                     uint32_t layer, uint64_t content_tag)
{
    BcrCommand command =
        command_base(instance_id, generation, sequence, thread_id);
    BcrPresentFrameArgs *args = &command.params.value.present_frame;

    command.kind = BCR_KIND_PRESENT_FRAME;
    command.params.kind = BCR_PARAM_PRESENT_FRAME;
    args->surface_id = surface_id;
    args->layer = layer;
    args->width = 640u;
    args->height = 360u;
    args->content_tag = content_tag;
    return command;
}

static BcrCompletion make_completion(uint64_t instance_id, uint64_t generation,
                                     uint64_t sequence, uint64_t thread_id,
                                     int32_t result_code,
                                     uint64_t result_value)
{
    BcrCompletion completion;
    memset(&completion, 0, sizeof(completion));
    completion.instance_id = instance_id;
    completion.generation = generation;
    completion.sequence = sequence;
    completion.thread_id = thread_id;
    completion.result_code = result_code;
    completion.result_value = result_value;
    return completion;
}

typedef struct ReentrantEngine {
    BcrBackend *backend;
    uint32_t calls;
    BcrSubmitStatus nested_submit_status;
    BcrError nested_submit_error;
    uint32_t nested_submit_recorded;
    uint32_t nested_submit_record_index;
    BcrError nested_bind_error;
    BcrError nested_replace_error;
    BcrAckStatus nested_ack_status;
} ReentrantEngine;

static BcrError reentrant_dispatch(void *context,
                                   const BcrCommand *command,
                                   BcrEngineReply *reply)
{
    ReentrantEngine *engine = (ReentrantEngine *)context;
    (void)command;
    engine->calls += 1u;
    memset(reply, 0, sizeof(*reply));

    if (engine->calls == 1u) {
        reply->disposition = BCR_DISPOSE_PENDING;
        return BCR_OK;
    }
    if (engine->calls < BCR_MAX_JOURNAL) {
        reply->disposition = BCR_DISPOSE_REJECT_PRECOMMIT;
        reply->result_code = -101;
        return BCR_OK;
    }
    if (engine->calls == BCR_MAX_JOURNAL) {
        BcrCommand nested = make_show_text(950u, 1u, 999u, OWNER_THREAD, 82u,
                                           "Nested");
        BcrSubmitResult nested_result;
        BcrCompletion nested_completion =
            make_completion(950u, 1u, 1u, OWNER_THREAD, 0, 555u);

        engine->nested_submit_status =
            bcr_backend_submit(engine->backend, &nested, &nested_result);
        engine->nested_submit_error = nested_result.error;
        engine->nested_submit_recorded = nested_result.recorded;
        engine->nested_submit_record_index = nested_result.record_index;
        engine->nested_bind_error = bcr_backend_bind_instance(
            engine->backend, 951u, 1u, OWNER_THREAD);
        engine->nested_replace_error = bcr_backend_replace_generation(
            engine->backend, 950u, 1u, 2u, OWNER_THREAD);
        engine->nested_ack_status = bcr_backend_ack(engine->backend,
                                                   &nested_completion);
        reply->disposition = BCR_DISPOSE_IMMEDIATE;
        reply->result_code = 0;
        reply->result_value = 888u;
        return BCR_OK;
    }
    return BCR_ERR_UNSUPPORTED;
}

static int case_outcomes_and_effects(void)
{
    BcrBackend backend;
    FakeEngine fake;
    BcrSubmitResult result;
    const BcrRecord *record = NULL;
    const BcrEffect *effect;
    const BcrInstanceState *instance;
    BcrCommand command;
    BcrCompletion completion;
    BcrAckStatus ack_status;
    int32_t flag_value = -1;

    CHECK(fake_backend_init(&backend, &fake) == BCR_OK);
    CHECK(bcr_backend_bind_instance(&backend, 101u, 1u, OWNER_THREAD) ==
          BCR_OK);
    CHECK(bcr_backend_bind_instance(&backend, 202u, 1u, OWNER_THREAD) ==
          BCR_OK);
    CHECK(bcr_backend_bind_instance(&backend, 101u, 1u, OWNER_THREAD) ==
          BCR_ERR_INSTANCE_EXISTS);

    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 41u);
    fake_push(&fake, BCR_DISPOSE_PENDING, 0, 0u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 7u);
    fake_push(&fake, BCR_DISPOSE_UNKNOWN, -77, 9u);
    fake_push(&fake, BCR_DISPOSE_REJECT_PRECOMMIT, -22, 0u);

    command = make_show_text(101u, 1u, 1u, OWNER_THREAD, 11u, "Alpha");
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_IMMEDIATE);
    CHECK(result.error == BCR_OK);
    CHECK_I32(result.engine_code, 0);
    CHECK_U64(result.engine_value, 41u);
    CHECK_U64(result.commit_order, 1u);
    CHECK_U32(result.recorded, 1u);
    CHECK_U32(result.record_index, 0u);
    CHECK_U32(backend.stats.submissions, 1u);
    CHECK_U32(backend.stats.accepted_total, 1u);
    CHECK_U32(backend.stats.accepted_immediate, 1u);
    CHECK_U32(backend.stats.completed_total, 1u);
    CHECK_U32(backend.stats.effect_count, 1u);
    CHECK_U32(backend.stats.engine_calls, 1u);
    CHECK(bcr_backend_query(&backend, 101u, 1u, 1u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record != NULL);
    CHECK(record->state == BCR_RECORD_IMMEDIATE);
    CHECK(record->submit_status == BCR_SUBMIT_IMMEDIATE);
    CHECK_U64(record->commit_order, 1u);
    CHECK_U32(record->completion_receipts, 0u);
    CHECK(record->command.origin.script_id == 41u);
    CHECK(record->command.origin.script_version == 3u);
    CHECK(record->command.origin.source_offset == command.origin.source_offset);
    CHECK_U64(record->command.caller_thread, OWNER_THREAD);
    effect = bcr_backend_effect_at(&backend, 0u);
    CHECK(effect != NULL);
    CHECK_U64(effect->commit_order, 1u);
    CHECK_U64(effect->instance_id, 101u);
    CHECK_U64(effect->generation, 1u);
    CHECK_U64(effect->sequence, 1u);
    CHECK_U64(effect->thread_id, OWNER_THREAD);
    CHECK(effect->origin.statement_no == command.origin.statement_no);
    CHECK(effect->kind == BCR_KIND_SHOW_TEXT);
    CHECK_U64(effect->engine_value, 41u);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 11u);
    CHECK(strcmp(effect->visible_text, "Alpha") == 0);
    instance = bcr_backend_instance(&backend, 101u);
    CHECK(instance != NULL);
    CHECK_U32(instance->last_text_id, 11u);

    command = make_wait_input(202u, 1u, 1u, OWNER_THREAD, 0x5u, 91u);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_PENDING);
    CHECK(result.error == BCR_OK);
    CHECK_U32(result.recorded, 1u);
    CHECK_U32(result.record_index, 1u);
    CHECK_U64(result.commit_order, 0u);
    CHECK_U32(backend.stats.submissions, 2u);
    CHECK_U32(backend.stats.accepted_total, 2u);
    CHECK_U32(backend.stats.accepted_pending, 1u);
    CHECK_U32(backend.stats.pending_count, 1u);
    CHECK_U32(backend.stats.completed_total, 1u);
    CHECK_U32(backend.stats.effect_count, 1u);
    CHECK(bcr_backend_query(&backend, 202u, 1u, 1u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_PENDING);

    command = make_set_flag(101u, 1u, 2u, OWNER_THREAD, 3u, 1);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_IMMEDIATE);
    CHECK_U64(result.commit_order, 2u);
    CHECK_U32(backend.stats.submissions, 3u);
    CHECK_U32(backend.stats.accepted_total, 3u);
    CHECK_U32(backend.stats.accepted_immediate, 2u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 2u);
    effect = bcr_backend_effect_at(&backend, 1u);
    CHECK(effect != NULL);
    CHECK(effect->kind == BCR_KIND_SET_FLAG);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 1u);
    CHECK_U64(effect->engine_value, 7u);
    CHECK(bcr_backend_flag(&backend, 101u, 3u, &flag_value) == BCR_OK);
    CHECK_I32(flag_value, 1);
    CHECK(bcr_backend_flag(&backend, 202u, 3u, &flag_value) == BCR_OK);
    CHECK_I32(flag_value, 0);

    command = make_show_text(202u, 1u, 2u, OWNER_THREAD, 22u, "Beta");
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_UNKNOWN);
    CHECK(result.error == BCR_OK);
    CHECK_I32(result.engine_code, -77);
    CHECK_U64(result.engine_value, 9u);
    CHECK_U32(result.recorded, 1u);
    CHECK_U32(result.record_index, 3u);
    CHECK_U64(result.commit_order, 0u);
    CHECK_U32(backend.stats.submissions, 4u);
    CHECK_U32(backend.stats.accepted_total, 3u);
    CHECK_U32(backend.stats.unknown_count, 1u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 2u);
    CHECK(bcr_backend_query(&backend, 202u, 1u, 2u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_UNKNOWN);
    CHECK_I32(record->engine_code, -77);
    instance = bcr_backend_instance(&backend, 202u);
    CHECK(instance != NULL);
    CHECK_U32(instance->last_text_id, 0u);
    CHECK(bcr_backend_effect_at(&backend, 2u) == NULL);

    command = make_wait_input(101u, 1u, 3u, OWNER_THREAD, 0x3u, 92u);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_ENGINE_REJECTED);
    CHECK_I32(result.engine_code, -22);
    CHECK_U32(result.recorded, 1u);
    CHECK_U32(result.record_index, 4u);
    CHECK_U64(result.commit_order, 0u);
    CHECK_U32(backend.stats.submissions, 5u);
    CHECK_U32(backend.stats.accepted_total, 3u);
    CHECK_U32(backend.stats.rejected_precommit, 1u);
    CHECK_U32(backend.stats.rejected_engine, 1u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 2u);
    CHECK(bcr_backend_query(&backend, 101u, 1u, 3u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_REJECTED);
    CHECK(record->submit_status == BCR_SUBMIT_REJECTED);
    CHECK(record->error == BCR_ERR_ENGINE_REJECTED);

    /* A rejected command still consumed its sequence number. */
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_DUPLICATE_SEQUENCE);
    CHECK_U32(result.recorded, 0u);
    CHECK_U32(backend.stats.submissions, 6u);
    CHECK_U32(backend.stats.rejected_precommit, 2u);
    CHECK_U32(backend.stats.rejected_sequence, 1u);
    CHECK_U32(backend.stats.rejected_engine, 1u);
    CHECK_U32(backend.stats.engine_calls, 5u);
    CHECK_U32(fake.call_count, 5u);

    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 55u);
    command = make_audio_cue(101u, 1u, 4u, OWNER_THREAD, 44u, 9001u, 120u);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_IMMEDIATE);
    CHECK(result.error == BCR_OK);
    CHECK_U64(result.commit_order, 3u);
    CHECK_U32(result.recorded, 1u);
    CHECK_U32(result.record_index, 5u);
    CHECK_U32(backend.stats.submissions, 7u);
    CHECK_U32(backend.stats.accepted_total, 4u);
    CHECK_U32(backend.stats.accepted_immediate, 3u);
    CHECK_U32(backend.stats.pending_count, 1u);
    CHECK_U32(backend.stats.unknown_count, 1u);
    CHECK_U32(backend.stats.completed_total, 3u);
    CHECK_U32(backend.stats.effect_count, 3u);
    CHECK_U32(backend.stats.engine_calls, 6u);
    effect = bcr_backend_effect_at(&backend, 2u);
    CHECK(effect != NULL);
    CHECK(effect->kind == BCR_KIND_AUDIO_CUE);
    CHECK_U64(effect->commit_order, 3u);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 9001u);
    CHECK_U64(effect->engine_value, 55u);
    instance = bcr_backend_instance(&backend, 101u);
    CHECK(instance != NULL);
    CHECK_U32(instance->last_audio_track, 9001u);
    CHECK_U32(fake.call_count, 6u);
    CHECK_U64(fake.calls[5].caller_thread, OWNER_THREAD);
    CHECK_U64(fake.calls[5].sequence, 4u);

    completion = make_completion(101u, 1u, 3u, OWNER_THREAD, 0, 0u);
    ack_status = bcr_backend_ack(&backend, &completion);
    CHECK(ack_status == BCR_ACK_NOT_ACCEPTED);
    CHECK_U32(backend.stats.ack_calls, 1u);
    CHECK_U32(backend.stats.rejected_acks, 1u);
    CHECK_U32(backend.stats.completed_total, 3u);
    CHECK_U32(backend.stats.effect_count, 3u);
    CHECK(bcr_backend_effect_at(&backend, 3u) == NULL);

    printf("observed accepted=%u completed=%u rejected_precommit=%u "
           "effects=%u\n",
           (unsigned)backend.stats.accepted_total,
           (unsigned)backend.stats.completed_total,
           (unsigned)backend.stats.rejected_precommit,
           (unsigned)backend.stats.effect_count);
    return 0;
}

static int case_completion_exactly_once(void)
{
    BcrBackend backend;
    FakeEngine fake;
    BcrSubmitResult result;
    BcrCompletion completion;
    const BcrRecord *record = NULL;
    const BcrEffect *effect;
    BcrCommand command;
    int32_t flag_value = -1;

    CHECK(fake_backend_init(&backend, &fake) == BCR_OK);
    CHECK(bcr_backend_bind_instance(&backend, 55u, 1u, OWNER_THREAD) ==
          BCR_OK);
    fake_push(&fake, BCR_DISPOSE_PENDING, 0, 0u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 777u);
    fake_push(&fake, BCR_DISPOSE_REJECT_PRECOMMIT, -31, 0u);
    fake_push(&fake, BCR_DISPOSE_UNKNOWN, -503, 0u);
    fake_push(&fake, BCR_DISPOSE_PENDING, 0, 0u);
    fake_push(&fake, BCR_DISPOSE_UNKNOWN, -8, 0u);

    command = make_show_text(55u, 1u, 1u, OWNER_THREAD, 21u, "Once");
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_PENDING);
    CHECK_U32(result.recorded, 1u);

    /* A wrong-thread receipt cannot complete the pending command. */
    completion = make_completion(55u, 1u, 1u, OTHER_THREAD, 0, 501u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_WRONG_THREAD);
    CHECK_U32(backend.stats.ack_calls, 1u);
    CHECK_U32(backend.stats.wrong_thread_acks, 1u);
    CHECK_U32(backend.stats.pending_count, 1u);
    CHECK_U32(backend.stats.completed_total, 0u);
    CHECK_U32(backend.stats.effect_count, 0u);
    CHECK(bcr_backend_query(&backend, 55u, 1u, 1u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_PENDING);

    completion = make_completion(55u, 1u, 1u, OWNER_THREAD, 0, 501u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_COMMITTED);
    CHECK_U32(backend.stats.ack_calls, 2u);
    CHECK_U32(backend.stats.pending_count, 0u);
    CHECK_U32(backend.stats.accepted_total, 1u);
    CHECK_U32(backend.stats.completed_total, 1u);
    CHECK_U32(backend.stats.effect_count, 1u);
    CHECK(record->state == BCR_RECORD_COMPLETED);
    CHECK_U32(record->completion_receipts, 1u);
    CHECK_U64(record->commit_order, 1u);
    CHECK_U64(record->engine_value, 501u);
    effect = bcr_backend_effect_at(&backend, 0u);
    CHECK(effect != NULL);
    CHECK_U64(effect->commit_order, 1u);
    CHECK_U64(effect->engine_value, 501u);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 21u);
    CHECK(strcmp(effect->visible_text, "Once") == 0);

    completion = make_completion(55u, 1u, 1u, OWNER_THREAD, 0, 501u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_DUPLICATE);
    CHECK_U32(backend.stats.ack_calls, 3u);
    CHECK_U32(backend.stats.duplicate_acks, 1u);
    CHECK_U32(backend.stats.completed_total, 1u);
    CHECK_U32(backend.stats.effect_count, 1u);

    /* A conflicting duplicate receipt is still a no-op. */
    completion = make_completion(55u, 1u, 1u, OWNER_THREAD, -9, 999u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_DUPLICATE);
    CHECK_U32(backend.stats.ack_calls, 4u);
    CHECK_U32(backend.stats.duplicate_acks, 2u);
    CHECK_U32(backend.stats.completed_total, 1u);
    CHECK_U32(backend.stats.failed_total, 0u);
    CHECK(bcr_backend_query(&backend, 55u, 1u, 1u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_COMPLETED);
    CHECK_I32(record->engine_code, 0);
    CHECK_U64(record->engine_value, 501u);
    CHECK_U32(record->completion_receipts, 1u);

    command = make_present_frame(55u, 1u, 2u, OWNER_THREAD, 31u, 2u,
                                 0xA1B2C3D4u);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_IMMEDIATE);
    CHECK(result.commit_order == 2u);
    CHECK_U32(backend.stats.submissions, 2u);
    CHECK_U32(backend.stats.accepted_total, 2u);
    CHECK_U32(backend.stats.accepted_immediate, 1u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 2u);
    effect = bcr_backend_effect_at(&backend, 1u);
    CHECK(effect != NULL);
    CHECK(effect->kind == BCR_KIND_PRESENT_FRAME);
    CHECK_U64(effect->commit_order, 2u);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 31u);
    CHECK_U64(effect->engine_value, 777u);

    completion = make_completion(55u, 1u, 2u, OWNER_THREAD, 0, 777u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_DUPLICATE);
    CHECK_U32(backend.stats.ack_calls, 5u);
    CHECK_U32(backend.stats.duplicate_acks, 3u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 2u);

    command = make_show_text(55u, 1u, 3u, OWNER_THREAD, 23u, "Rejected");
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_ENGINE_REJECTED);
    CHECK_I32(result.engine_code, -31);
    CHECK_U32(result.recorded, 1u);
    CHECK_U32(backend.stats.rejected_precommit, 1u);
    CHECK_U32(backend.stats.rejected_engine, 1u);
    completion = make_completion(55u, 1u, 3u, OWNER_THREAD, 0, 0u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_NOT_ACCEPTED);
    CHECK_U32(backend.stats.ack_calls, 6u);
    CHECK_U32(backend.stats.rejected_acks, 1u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_NOT_ACCEPTED);
    CHECK_U32(backend.stats.ack_calls, 7u);
    CHECK_U32(backend.stats.rejected_acks, 2u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 2u);

    command = make_set_flag(55u, 1u, 4u, OWNER_THREAD, 4u, 1);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_UNKNOWN);
    CHECK_U32(backend.stats.unknown_count, 1u);
    CHECK_U32(backend.stats.accepted_total, 2u);
    completion = make_completion(55u, 1u, 4u, OTHER_THREAD, 0, 0u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_WRONG_THREAD);
    CHECK_U32(backend.stats.ack_calls, 8u);
    CHECK_U32(backend.stats.wrong_thread_acks, 2u);
    CHECK_U32(backend.stats.unknown_count, 1u);
    CHECK_U32(backend.stats.accepted_total, 2u);

    completion = make_completion(55u, 1u, 4u, OWNER_THREAD, 0, 0u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_COMMITTED);
    CHECK_U32(backend.stats.ack_calls, 9u);
    CHECK_U32(backend.stats.unknown_count, 0u);
    CHECK_U32(backend.stats.accepted_total, 3u);
    CHECK_U32(backend.stats.accepted_late_unknown, 1u);
    CHECK_U32(backend.stats.late_unknown_commits, 1u);
    CHECK_U32(backend.stats.completed_total, 3u);
    CHECK_U32(backend.stats.effect_count, 3u);
    CHECK(bcr_backend_flag(&backend, 55u, 4u, &flag_value) == BCR_OK);
    CHECK_I32(flag_value, 1);
    effect = bcr_backend_effect_at(&backend, 2u);
    CHECK(effect != NULL);
    CHECK_U64(effect->commit_order, 3u);
    CHECK(effect->kind == BCR_KIND_SET_FLAG);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 1u);
    CHECK_U64(effect->engine_value, 0u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_DUPLICATE);
    CHECK_U32(backend.stats.ack_calls, 10u);
    CHECK_U32(backend.stats.duplicate_acks, 4u);
    CHECK_U32(backend.stats.completed_total, 3u);
    CHECK_U32(backend.stats.effect_count, 3u);

    command = make_wait_input(55u, 1u, 5u, OWNER_THREAD, 0x9u, 130u);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_PENDING);
    CHECK_U32(backend.stats.pending_count, 1u);
    CHECK_U32(backend.stats.accepted_pending, 2u);
    completion = make_completion(55u, 1u, 5u, OWNER_THREAD, -7, 0u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_FAILED);
    CHECK_U32(backend.stats.ack_calls, 11u);
    CHECK_U32(backend.stats.pending_count, 0u);
    CHECK_U32(backend.stats.failed_total, 1u);
    CHECK_U32(backend.stats.completed_total, 3u);
    CHECK_U32(backend.stats.effect_count, 3u);
    CHECK(bcr_backend_query(&backend, 55u, 1u, 5u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_FAILED);
    CHECK_I32(record->engine_code, -7);
    CHECK_U32(record->completion_receipts, 1u);
    CHECK_U64(record->commit_order, 0u);
    completion = make_completion(55u, 1u, 5u, OWNER_THREAD, 0, 100u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_DUPLICATE);
    CHECK_U32(backend.stats.ack_calls, 12u);
    CHECK_U32(backend.stats.duplicate_acks, 5u);
    CHECK_U32(backend.stats.failed_total, 1u);
    CHECK_I32(record->engine_code, -7);
    CHECK_U64(record->engine_value, 0u);

    command = make_audio_cue(55u, 1u, 6u, OWNER_THREAD, 45u, 8002u, 140u);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_UNKNOWN);
    completion = make_completion(55u, 1u, 6u, OWNER_THREAD, -8, 0u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_FAILED);
    CHECK_U32(backend.stats.ack_calls, 13u);
    CHECK_U32(backend.stats.unknown_count, 0u);
    CHECK_U32(backend.stats.accepted_total, 5u);
    CHECK_U32(backend.stats.accepted_late_unknown, 2u);
    CHECK_U32(backend.stats.late_unknown_commits, 1u);
    CHECK_U32(backend.stats.failed_total, 2u);
    CHECK_U32(backend.stats.completed_total, 3u);
    CHECK_U32(backend.stats.effect_count, 3u);
    CHECK(bcr_backend_effect_at(&backend, 3u) == NULL);

    CHECK_U32(backend.stats.submissions, 6u);
    CHECK_U32(backend.stats.accepted_total, 5u);
    CHECK_U32(backend.stats.accepted_immediate, 1u);
    CHECK_U32(backend.stats.accepted_pending, 2u);
    CHECK_U32(backend.stats.accepted_late_unknown, 2u);
    CHECK_U32(backend.stats.unknown_count, 0u);
    CHECK_U32(backend.stats.pending_count, 0u);
    CHECK_U32(backend.stats.completed_total, 3u);
    CHECK_U32(backend.stats.failed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 3u);
    CHECK_U32(backend.stats.engine_calls, 6u);
    CHECK_U32(backend.stats.rejected_precommit, 1u);
    CHECK_U32(backend.stats.rejected_engine, 1u);
    CHECK_U32(backend.stats.ack_calls, 13u);
    CHECK_U32(backend.stats.duplicate_acks, 5u);
    CHECK_U32(backend.stats.wrong_thread_acks, 2u);
    CHECK_U32(backend.stats.rejected_acks, 2u);
    CHECK_U32(backend.stats.stale_generation_acks, 0u);
    CHECK_U32(backend.stats.abandoned_count, 0u);
    CHECK_U32(backend.stats.rejected_sequence, 0u);
    CHECK_U32(backend.stats.rejected_wrong_thread, 0u);
    CHECK_U32(backend.stats.rejected_validation, 0u);
    CHECK_U32(bcr_backend_record_count(&backend), 6u);
    CHECK_U32(bcr_backend_effect_count(&backend), 3u);

    printf("observed accepted=%u completed=%u failed=%u effects=%u "
           "duplicate_acks=%u\n",
           (unsigned)backend.stats.accepted_total,
           (unsigned)backend.stats.completed_total,
           (unsigned)backend.stats.failed_total,
           (unsigned)backend.stats.effect_count,
           (unsigned)backend.stats.duplicate_acks);
    return 0;
}

static int case_generation_isolation_and_rejects(void)
{
    BcrBackend backend;
    FakeEngine fake;
    BcrSubmitResult result;
    BcrCompletion completion;
    const BcrRecord *record = NULL;
    const BcrEffect *effect;
    const BcrInstanceState *instance;
    BcrCommand command;
    BcrCommand invalid;

    CHECK(fake_backend_init(&backend, &fake) == BCR_OK);
    CHECK(bcr_backend_bind_instance(&backend, 77u, 1u, OWNER_THREAD) ==
          BCR_OK);
    CHECK(bcr_backend_bind_instance(&backend, 78u, 1u, OTHER_THREAD) ==
          BCR_ERR_WRONG_THREAD);
    CHECK(bcr_backend_bind_instance(&backend, 78u, 0u, OWNER_THREAD) ==
          BCR_ERR_BAD_GENERATION);

    fake_push(&fake, BCR_DISPOSE_PENDING, 0, 0u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 301u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 302u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 303u);
    fake_push(&fake, BCR_DISPOSE_IMMEDIATE, 0, 304u);

    command = make_wait_input(77u, 1u, 1u, OWNER_THREAD, 0xfu, 150u);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_PENDING);
    CHECK_U32(backend.stats.accepted_total, 1u);
    CHECK_U32(backend.stats.pending_count, 1u);
    CHECK_U32(backend.stats.engine_calls, 1u);

    /* Wrong-thread submit is rejected before dispatch and consumes nothing. */
    command = make_show_text(77u, 1u, 2u, OTHER_THREAD, 30u, "WrongThread");
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_WRONG_THREAD);
    CHECK_U32(result.recorded, 0u);
    CHECK_U32(result.record_index, 0u);
    CHECK_U32(backend.stats.submissions, 2u);
    CHECK_U32(backend.stats.rejected_precommit, 1u);
    CHECK_U32(backend.stats.rejected_wrong_thread, 1u);
    CHECK_U32(backend.stats.rejected_validation, 0u);
    CHECK_U32(backend.stats.engine_calls, 1u);
    CHECK_U32(fake.call_count, 1u);
    instance = bcr_backend_instance(&backend, 77u);
    CHECK(instance != NULL);
    CHECK_U64(instance->last_sequence, 1u);

    /* Wrong typed payload tag. */
    invalid = make_show_text(77u, 1u, 2u, OWNER_THREAD, 30u, "BadTag");
    invalid.params.kind = BCR_PARAM_SET_FLAG;
    CHECK_U32(bcr_backend_submit(&backend, &invalid, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_PARAM_TAG_MISMATCH);
    CHECK_U32(result.recorded, 0u);

    /* Empty text is malformed before commit. */
    invalid = make_show_text(77u, 1u, 2u, OWNER_THREAD, 30u, "Empty");
    invalid.params.value.show_text.text[0] = '\0';
    CHECK_U32(bcr_backend_submit(&backend, &invalid, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_BAD_PARAMS);
    CHECK_U32(result.recorded, 0u);

    /* Missing original script identity. */
    invalid = make_show_text(77u, 1u, 2u, OWNER_THREAD, 30u, "BadOrigin");
    invalid.origin.script_id = 0u;
    CHECK_U32(bcr_backend_submit(&backend, &invalid, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_BAD_ORIGIN);
    CHECK_U32(result.recorded, 0u);

    /* Zero sequence is invalid, not sequence one. */
    invalid = make_show_text(77u, 1u, 0u, OWNER_THREAD, 30u, "ZeroSeq");
    CHECK_U32(bcr_backend_submit(&backend, &invalid, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_BAD_SEQUENCE);
    CHECK_U32(result.recorded, 0u);

    invalid = make_show_text(77u, 1u, 2u, OWNER_THREAD, 30u, "BadKind");
    invalid.kind = (BcrCommandKind)99;
    CHECK_U32(bcr_backend_submit(&backend, &invalid, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_BAD_KIND);
    CHECK_U32(result.recorded, 0u);

    invalid = make_set_flag(77u, 1u, 2u, OWNER_THREAD, 0u, 1);
    CHECK_U32(bcr_backend_submit(&backend, &invalid, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_BAD_PARAMS);
    CHECK_U32(result.recorded, 0u);

    /* A future generation cannot be submitted without an explicit replace. */
    invalid = make_show_text(77u, 2u, 1u, OWNER_THREAD, 30u, "Future");
    CHECK_U32(bcr_backend_submit(&backend, &invalid, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_GENERATION_CONFLICT);
    CHECK_U32(result.recorded, 0u);

    invalid = make_show_text(999u, 1u, 1u, OWNER_THREAD, 30u, "NoInstance");
    CHECK_U32(bcr_backend_submit(&backend, &invalid, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_UNKNOWN_INSTANCE);
    CHECK_U32(result.recorded, 0u);

    CHECK_U32(backend.stats.submissions, 10u);
    CHECK_U32(backend.stats.accepted_total, 1u);
    CHECK_U32(backend.stats.rejected_precommit, 9u);
    CHECK_U32(backend.stats.rejected_wrong_thread, 1u);
    CHECK_U32(backend.stats.rejected_validation, 8u);
    CHECK_U32(backend.stats.rejected_engine, 0u);
    CHECK_U32(backend.stats.engine_calls, 1u);
    CHECK_U32(fake.call_count, 1u);
    CHECK_U32(bcr_backend_record_count(&backend), 1u);

    /* Sequence two was not consumed by any rejected attempt. */
    command = make_show_text(77u, 1u, 2u, OWNER_THREAD, 31u, "First");
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_IMMEDIATE);
    CHECK_U64(result.commit_order, 1u);
    CHECK_U32(result.recorded, 1u);
    CHECK_U32(result.record_index, 1u);
    CHECK_U32(backend.stats.accepted_total, 2u);
    CHECK_U32(backend.stats.accepted_immediate, 1u);
    CHECK_U32(backend.stats.completed_total, 1u);
    CHECK_U32(backend.stats.effect_count, 1u);
    effect = bcr_backend_effect_at(&backend, 0u);
    CHECK(effect != NULL);
    CHECK(effect->kind == BCR_KIND_SHOW_TEXT);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 31u);
    CHECK(strcmp(effect->visible_text, "First") == 0);
    instance = bcr_backend_instance(&backend, 77u);
    CHECK(instance != NULL);
    CHECK_U64(instance->last_sequence, 2u);
    CHECK_U32(instance->last_text_id, 31u);

    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_DUPLICATE_SEQUENCE);
    CHECK_U32(result.recorded, 0u);
    CHECK_U32(backend.stats.rejected_sequence, 1u);
    CHECK_U32(backend.stats.engine_calls, 2u);

    /* A legal gap is allowed; a later lower unused number is not. */
    command = make_present_frame(77u, 1u, 4u, OWNER_THREAD, 32u, 1u,
                                 0x55AAu);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_IMMEDIATE);
    CHECK_U64(result.commit_order, 2u);
    CHECK_U32(backend.stats.accepted_total, 3u);
    CHECK_U32(backend.stats.accepted_immediate, 2u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 2u);
    effect = bcr_backend_effect_at(&backend, 1u);
    CHECK(effect != NULL);
    CHECK(effect->kind == BCR_KIND_PRESENT_FRAME);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 32u);
    instance = bcr_backend_instance(&backend, 77u);
    CHECK(instance != NULL);
    CHECK_U64(instance->last_sequence, 4u);
    CHECK_U32(instance->last_surface_id, 32u);

    command = make_audio_cue(77u, 1u, 3u, OWNER_THREAD, 50u, 7001u, 160u);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_NON_MONOTONIC_SEQUENCE);
    CHECK_U32(result.recorded, 0u);
    CHECK_U32(backend.stats.rejected_sequence, 2u);
    CHECK_U32(backend.stats.rejected_precommit, 11u);
    CHECK_U32(backend.stats.engine_calls, 3u);
    CHECK_U32(fake.call_count, 3u);

    /* Failed replacement requests leave the generation and pending command
     * untouched. */
    CHECK(bcr_backend_replace_generation(&backend, 77u, 1u, 2u,
                                         OTHER_THREAD) ==
          BCR_ERR_WRONG_THREAD);
    CHECK(bcr_backend_replace_generation(&backend, 77u, 9u, 2u,
                                         OWNER_THREAD) ==
          BCR_ERR_GENERATION_CONFLICT);
    CHECK(bcr_backend_replace_generation(&backend, 77u, 1u, 1u,
                                         OWNER_THREAD) ==
          BCR_ERR_BAD_GENERATION);
    instance = bcr_backend_instance(&backend, 77u);
    CHECK(instance != NULL);
    CHECK_U64(instance->generation, 1u);
    CHECK_U64(instance->last_sequence, 4u);
    CHECK_U32(backend.stats.pending_count, 1u);
    CHECK_U32(backend.stats.abandoned_count, 0u);

    CHECK(bcr_backend_replace_generation(&backend, 77u, 1u, 2u,
                                         OWNER_THREAD) == BCR_OK);
    CHECK_U32(backend.stats.accepted_total, 3u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.pending_count, 0u);
    CHECK_U32(backend.stats.unknown_count, 0u);
    CHECK_U32(backend.stats.abandoned_count, 1u);
    CHECK_U32(backend.stats.effect_count, 2u);
    CHECK(bcr_backend_query(&backend, 77u, 1u, 1u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record != NULL);
    CHECK(record->state == BCR_RECORD_ABANDONED);
    CHECK_U32(record->completion_receipts, 0u);
    instance = bcr_backend_instance(&backend, 77u);
    CHECK(instance != NULL);
    CHECK_U64(instance->generation, 2u);
    CHECK_U64(instance->last_sequence, 0u);
    CHECK_U32(instance->last_text_id, 0u);
    CHECK_U32(instance->last_surface_id, 0u);
    CHECK_U32(instance->wait_mask == 0u ? 0u : 1u, 0u);

    /* Old-generation completion receipts cannot revive or commit retired
     * resources, no matter how often they are repeated. */
    completion = make_completion(77u, 1u, 1u, OWNER_THREAD, 0, 900u);
    CHECK(bcr_backend_ack(&backend, &completion) ==
          BCR_ACK_STALE_GENERATION);
    CHECK_U32(backend.stats.ack_calls, 1u);
    CHECK_U32(backend.stats.stale_generation_acks, 1u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 2u);
    CHECK_U32(backend.stats.accepted_total, 3u);
    CHECK(bcr_backend_ack(&backend, &completion) ==
          BCR_ACK_STALE_GENERATION);
    CHECK_U32(backend.stats.ack_calls, 2u);
    CHECK_U32(backend.stats.stale_generation_acks, 2u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 2u);
    CHECK(bcr_backend_effect_at(&backend, 2u) == NULL);

    command = make_show_text(77u, 1u, 5u, OWNER_THREAD, 33u, "OldGen");
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_STALE_GENERATION);
    CHECK_U32(result.recorded, 0u);
    CHECK_U32(backend.stats.rejected_precommit, 12u);
    CHECK_U32(backend.stats.rejected_stale_generation, 1u);
    CHECK_U32(backend.stats.engine_calls, 3u);
    CHECK_U32(fake.call_count, 3u);

    /* The new generation restarts its own monotonic sequence and state. */
    command = make_show_text(77u, 2u, 1u, OWNER_THREAD, 41u, "Second");
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_IMMEDIATE);
    CHECK_U64(result.commit_order, 3u);
    CHECK_U32(result.recorded, 1u);
    CHECK_U32(result.record_index, 3u);
    CHECK_U32(backend.stats.accepted_total, 4u);
    CHECK_U32(backend.stats.accepted_immediate, 3u);
    CHECK_U32(backend.stats.completed_total, 3u);
    CHECK_U32(backend.stats.effect_count, 3u);
    effect = bcr_backend_effect_at(&backend, 2u);
    CHECK(effect != NULL);
    CHECK_U64(effect->generation, 2u);
    CHECK_U64(effect->sequence, 1u);
    CHECK_U64(effect->commit_order, 3u);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 41u);
    CHECK(strcmp(effect->visible_text, "Second") == 0);
    instance = bcr_backend_instance(&backend, 77u);
    CHECK(instance != NULL);
    CHECK_U64(instance->last_sequence, 1u);
    CHECK_U32(instance->last_text_id, 41u);

    command = make_audio_cue(77u, 2u, 2u, OTHER_THREAD, 51u, 7002u, 170u);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_WRONG_THREAD);
    CHECK_U32(backend.stats.rejected_wrong_thread, 2u);
    CHECK_U32(backend.stats.rejected_precommit, 13u);
    CHECK_U32(backend.stats.engine_calls, 4u);
    instance = bcr_backend_instance(&backend, 77u);
    CHECK(instance != NULL);
    CHECK_U64(instance->last_sequence, 1u);

    command = make_audio_cue(77u, 2u, 2u, OWNER_THREAD, 51u, 7002u, 170u);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_IMMEDIATE);
    CHECK_U64(result.commit_order, 4u);
    CHECK_U32(backend.stats.accepted_total, 5u);
    CHECK_U32(backend.stats.accepted_immediate, 4u);
    CHECK_U32(backend.stats.completed_total, 4u);
    CHECK_U32(backend.stats.effect_count, 4u);
    effect = bcr_backend_effect_at(&backend, 3u);
    CHECK(effect != NULL);
    CHECK(effect->kind == BCR_KIND_AUDIO_CUE);
    CHECK_U64(effect->generation, 2u);
    CHECK_U64(effect->sequence, 2u);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 7002u);
    CHECK_U64(effect->engine_value, 304u);

    /* Old generation records stay queryable but never advance. */
    CHECK(bcr_backend_query(&backend, 77u, 1u, 2u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_IMMEDIATE);
    CHECK(bcr_backend_query(&backend, 77u, 2u, 2u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_IMMEDIATE);
    CHECK(bcr_backend_query(&backend, 77u, 2u, 9u, &record) ==
          BCR_QUERY_NOT_FOUND);
    CHECK(record == NULL);
    completion = make_completion(77u, 1u, 2u, OWNER_THREAD, 0, 901u);
    CHECK(bcr_backend_ack(&backend, &completion) ==
          BCR_ACK_STALE_GENERATION);
    CHECK_U32(backend.stats.stale_generation_acks, 3u);
    CHECK_U32(backend.stats.completed_total, 4u);
    CHECK_U32(backend.stats.effect_count, 4u);

    CHECK_U32(backend.stats.submissions, 18u);
    CHECK_U32(backend.stats.accepted_total, 5u);
    CHECK_U32(backend.stats.accepted_immediate, 4u);
    CHECK_U32(backend.stats.accepted_pending, 1u);
    CHECK_U32(backend.stats.accepted_late_unknown, 0u);
    CHECK_U32(backend.stats.completed_total, 4u);
    CHECK_U32(backend.stats.failed_total, 0u);
    CHECK_U32(backend.stats.effect_count, 4u);
    CHECK_U32(backend.stats.pending_count, 0u);
    CHECK_U32(backend.stats.unknown_count, 0u);
    CHECK_U32(backend.stats.abandoned_count, 1u);
    CHECK_U32(backend.stats.engine_calls, 5u);
    CHECK_U32(backend.stats.rejected_precommit, 13u);
    CHECK_U32(backend.stats.rejected_validation, 8u);
    CHECK_U32(backend.stats.rejected_wrong_thread, 2u);
    CHECK_U32(backend.stats.rejected_sequence, 2u);
    CHECK_U32(backend.stats.rejected_stale_generation, 1u);
    CHECK_U32(backend.stats.rejected_engine, 0u);
    CHECK_U32(backend.stats.rejected_full, 0u);
    CHECK_U32(backend.stats.ack_calls, 3u);
    CHECK_U32(backend.stats.stale_generation_acks, 3u);
    CHECK_U32(backend.stats.duplicate_acks, 0u);
    CHECK_U32(bcr_backend_record_count(&backend), 5u);
    CHECK_U32(fake.call_count, 5u);

    printf("observed accepted=%u completed=%u abandoned=%u stale_acks=%u\n",
           (unsigned)backend.stats.accepted_total,
           (unsigned)backend.stats.completed_total,
           (unsigned)backend.stats.abandoned_count,
           (unsigned)backend.stats.stale_generation_acks);
    return 0;
}

typedef struct Replay {
    BcrBackend backend;
    FakeEngine fake;
} Replay;

static int replay_once(Replay *replay)
{
    BcrBackendOps ops;
    BcrCommand command;
    BcrSubmitResult result;

    fake_reset(&replay->fake);
    ops.context = &replay->fake;
    ops.dispatch = fake_dispatch;
    if (bcr_backend_init(&replay->backend, OWNER_THREAD, &ops) != BCR_OK)
        return 0;
    if (bcr_backend_bind_instance(&replay->backend, 301u, 1u, OWNER_THREAD) !=
        BCR_OK)
        return 0;
    if (bcr_backend_bind_instance(&replay->backend, 302u, 1u, OWNER_THREAD) !=
        BCR_OK)
        return 0;
    fake_push(&replay->fake, BCR_DISPOSE_IMMEDIATE, 0, 101u);
    fake_push(&replay->fake, BCR_DISPOSE_IMMEDIATE, 0, 102u);
    fake_push(&replay->fake, BCR_DISPOSE_IMMEDIATE, 0, 103u);
    fake_push(&replay->fake, BCR_DISPOSE_IMMEDIATE, 0, 104u);

    command = make_show_text(301u, 1u, 1u, OWNER_THREAD, 51u, "Left");
    if (bcr_backend_submit(&replay->backend, &command, &result) !=
            BCR_SUBMIT_IMMEDIATE ||
        result.commit_order != 1u)
        return 0;
    command = make_show_text(302u, 1u, 1u, OWNER_THREAD, 52u, "Right");
    if (bcr_backend_submit(&replay->backend, &command, &result) !=
            BCR_SUBMIT_IMMEDIATE ||
        result.commit_order != 2u)
        return 0;
    command = make_set_flag(301u, 1u, 2u, OWNER_THREAD, 2u, 1);
    if (bcr_backend_submit(&replay->backend, &command, &result) !=
            BCR_SUBMIT_IMMEDIATE ||
        result.commit_order != 3u)
        return 0;
    command = make_set_flag(302u, 1u, 2u, OWNER_THREAD, 2u, 1);
    if (bcr_backend_submit(&replay->backend, &command, &result) !=
            BCR_SUBMIT_IMMEDIATE ||
        result.commit_order != 4u)
        return 0;
    return 1;
}

static int case_reference_replay_and_instance_isolation(void)
{
    Replay reference;
    Replay candidate;
    const BcrEffect *effect;
    const BcrInstanceState *instance;
    const BcrRecord *record = NULL;
    int32_t flag_value = 0;

    CHECK(replay_once(&reference));
    CHECK(replay_once(&candidate));

    CHECK_U32(reference.backend.stats.accepted_total, 4u);
    CHECK_U32(reference.backend.stats.accepted_immediate, 4u);
    CHECK_U32(reference.backend.stats.completed_total, 4u);
    CHECK_U32(reference.backend.stats.effect_count, 4u);
    CHECK_U32(reference.backend.stats.rejected_precommit, 0u);
    CHECK_U32(reference.backend.stats.engine_calls, 4u);
    CHECK_U32(bcr_backend_record_count(&reference.backend), 4u);
    CHECK_U32(reference.fake.call_count, 4u);
    CHECK(memcmp(&reference.backend.stats, &candidate.backend.stats,
                 sizeof(BcrStats)) == 0);
    CHECK(memcmp(reference.backend.effects, candidate.backend.effects,
                 sizeof(BcrEffect) * 4u) == 0);

    effect = bcr_backend_effect_at(&reference.backend, 0u);
    CHECK(effect != NULL);
    CHECK_U64(effect->commit_order, 1u);
    CHECK_U64(effect->instance_id, 301u);
    CHECK_U64(effect->sequence, 1u);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 51u);
    CHECK_U64(effect->engine_value, 101u);
    CHECK(strcmp(effect->visible_text, "Left") == 0);

    effect = bcr_backend_effect_at(&reference.backend, 1u);
    CHECK(effect != NULL);
    CHECK_U64(effect->commit_order, 2u);
    CHECK_U64(effect->instance_id, 302u);
    CHECK_U64(effect->sequence, 1u);
    CHECK_U64(effect->state_after, 52u);
    CHECK(strcmp(effect->visible_text, "Right") == 0);

    effect = bcr_backend_effect_at(&reference.backend, 2u);
    CHECK(effect != NULL);
    CHECK_U64(effect->commit_order, 3u);
    CHECK_U64(effect->instance_id, 301u);
    CHECK(effect->kind == BCR_KIND_SET_FLAG);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 1u);

    effect = bcr_backend_effect_at(&reference.backend, 3u);
    CHECK(effect != NULL);
    CHECK_U64(effect->commit_order, 4u);
    CHECK_U64(effect->instance_id, 302u);
    CHECK(effect->kind == BCR_KIND_SET_FLAG);

    instance = bcr_backend_instance(&reference.backend, 301u);
    CHECK(instance != NULL);
    CHECK_U32(instance->last_text_id, 51u);
    CHECK_U64(instance->last_sequence, 2u);
    instance = bcr_backend_instance(&reference.backend, 302u);
    CHECK(instance != NULL);
    CHECK_U32(instance->last_text_id, 52u);
    CHECK_U64(instance->last_sequence, 2u);
    CHECK(bcr_backend_flag(&reference.backend, 301u, 2u, &flag_value) ==
          BCR_OK);
    CHECK_I32(flag_value, 1);
    CHECK(bcr_backend_flag(&reference.backend, 302u, 2u, &flag_value) ==
          BCR_OK);
    CHECK_I32(flag_value, 1);
    CHECK(bcr_backend_query(&reference.backend, 301u, 1u, 1u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(strcmp(record->command.params.value.show_text.text, "Left") == 0);
    CHECK(bcr_backend_query(&reference.backend, 302u, 1u, 1u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(strcmp(record->command.params.value.show_text.text, "Right") == 0);

    printf("observed deterministic_effects=%u stats_equal=1 "
           "instances=2\n",
           (unsigned)reference.backend.stats.effect_count);
    return 0;
}

static int case_reentrant_guard_last_slot(void)
{
    BcrBackend backend;
    ReentrantEngine engine;
    BcrBackendOps ops;
    BcrSubmitResult result;
    BcrCompletion completion;
    BcrCommand command;
    const BcrRecord *record = NULL;
    const BcrEffect *effect;
    const BcrInstanceState *instance;
    uint32_t i;

    memset(&engine, 0, sizeof(engine));
    engine.backend = &backend;
    ops.context = &engine;
    ops.dispatch = reentrant_dispatch;
    CHECK(bcr_backend_init(&backend, OWNER_THREAD, &ops) == BCR_OK);
    CHECK(bcr_backend_bind_instance(&backend, 950u, 1u, OWNER_THREAD) ==
          BCR_OK);

    /* Occupy all but the last journal slot. The first record stays pending so
     * the final callback can also attempt a nested completion receipt. */
    command = make_wait_input(950u, 1u, 1u, OWNER_THREAD, 0xfu, 90u);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_PENDING);
    CHECK_U32(result.recorded, 1u);
    CHECK_U32(result.record_index, 0u);

    for (i = 0u; i < 126u; ++i) {
        uint64_t sequence = 2u + (uint64_t)i;
        command = make_show_text(950u, 1u, sequence, OWNER_THREAD,
                                 70u + i, "Fill");
        CHECK_U32(bcr_backend_submit(&backend, &command, &result),
                  BCR_SUBMIT_REJECTED);
        CHECK(result.error == BCR_ERR_ENGINE_REJECTED);
        CHECK_U32(result.recorded, 1u);
        CHECK_U32(result.record_index, 1u + i);
    }
    CHECK_U32(bcr_backend_record_count(&backend), 127u);
    CHECK_U32(engine.calls, 127u);
    CHECK_U32(backend.stats.submissions, 127u);
    CHECK_U32(backend.stats.accepted_total, 1u);
    CHECK_U32(backend.stats.accepted_pending, 1u);
    CHECK_U32(backend.stats.pending_count, 1u);
    CHECK_U32(backend.stats.completed_total, 0u);
    CHECK_U32(backend.stats.effect_count, 0u);
    CHECK_U32(backend.stats.rejected_precommit, 126u);
    CHECK_U32(backend.stats.rejected_engine, 126u);
    CHECK_U32(backend.stats.rejected_reentrant, 0u);
    CHECK_U32(backend.stats.reentrant_rejects, 0u);
    CHECK_U32(backend.stats.engine_calls, 127u);

    /* This outer command owns the last slot. During its dispatch callback,
     * recursive submit/bind/replace/ack on the same backend must all fail
     * without consuming sequence, changing generation, completing seq 1, or
     * writing past slot 127. */
    command = make_show_text(950u, 1u, 128u, OWNER_THREAD, 81u, "Final");
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_IMMEDIATE);
    CHECK(result.error == BCR_OK);
    CHECK_U64(result.engine_value, 888u);
    CHECK_U64(result.commit_order, 1u);
    CHECK_U32(result.recorded, 1u);
    CHECK_U32(result.record_index, 127u);
    CHECK_U32(engine.calls, 128u);

    CHECK_U32(engine.nested_submit_status, BCR_SUBMIT_REJECTED);
    CHECK(engine.nested_submit_error == BCR_ERR_REENTRANT);
    CHECK_U32(engine.nested_submit_recorded, 0u);
    CHECK_U32(engine.nested_submit_record_index, 0u);
    CHECK(engine.nested_bind_error == BCR_ERR_REENTRANT);
    CHECK(engine.nested_replace_error == BCR_ERR_REENTRANT);
    CHECK(engine.nested_ack_status == BCR_ACK_REENTRANT);

    CHECK_U32(bcr_backend_record_count(&backend), BCR_MAX_JOURNAL);
    CHECK(bcr_backend_record_at(&backend, 127u) != NULL);
    CHECK(bcr_backend_record_at(&backend, BCR_MAX_JOURNAL) == NULL);
    CHECK(bcr_backend_query(&backend, 950u, 1u, 128u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_IMMEDIATE);
    CHECK_U64(record->command.sequence, 128u);
    CHECK(bcr_backend_query(&backend, 950u, 1u, 999u, &record) ==
          BCR_QUERY_NOT_FOUND);
    CHECK(record == NULL);
    CHECK(bcr_backend_query(&backend, 950u, 2u, 1u, &record) ==
          BCR_QUERY_NOT_FOUND);

    instance = bcr_backend_instance(&backend, 950u);
    CHECK(instance != NULL);
    CHECK_U64(instance->generation, 1u);
    CHECK_U64(instance->last_sequence, 128u);
    CHECK_U32(instance->last_text_id, 81u);
    CHECK(bcr_backend_instance(&backend, 951u) == NULL);

    CHECK_U32(backend.stats.submissions, 129u);
    CHECK_U32(backend.stats.accepted_total, 2u);
    CHECK_U32(backend.stats.accepted_immediate, 1u);
    CHECK_U32(backend.stats.accepted_pending, 1u);
    CHECK_U32(backend.stats.pending_count, 1u);
    CHECK_U32(backend.stats.completed_total, 1u);
    CHECK_U32(backend.stats.effect_count, 1u);
    CHECK_U32(backend.stats.engine_calls, 128u);
    CHECK_U32(backend.stats.rejected_precommit, 127u);
    CHECK_U32(backend.stats.rejected_engine, 126u);
    CHECK_U32(backend.stats.rejected_reentrant, 1u);
    CHECK_U32(backend.stats.reentrant_rejects, 4u);
    CHECK_U32(backend.stats.ack_calls, 0u);
    CHECK_U32(backend.stats.abandoned_count, 0u);
    CHECK_U32(backend.stats.stale_generation_acks, 0u);
    effect = bcr_backend_effect_at(&backend, 0u);
    CHECK(effect != NULL);
    CHECK_U64(effect->commit_order, 1u);
    CHECK_U64(effect->sequence, 128u);
    CHECK_U64(effect->engine_value, 888u);
    CHECK(strcmp(effect->visible_text, "Final") == 0);

    /* The guard is cleared after dispatch: the earlier pending command can
     * now be completed normally, exactly once. */
    completion = make_completion(950u, 1u, 1u, OWNER_THREAD, 0, 555u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_COMMITTED);
    CHECK_U32(backend.stats.ack_calls, 1u);
    CHECK_U32(backend.stats.pending_count, 0u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 2u);
    CHECK(bcr_backend_query(&backend, 950u, 1u, 1u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_COMPLETED);
    CHECK_U32(record->completion_receipts, 1u);
    CHECK_U64(record->commit_order, 2u);
    effect = bcr_backend_effect_at(&backend, 1u);
    CHECK(effect != NULL);
    CHECK(effect->kind == BCR_KIND_WAIT_INPUT);
    CHECK_U64(effect->commit_order, 2u);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 0xfu);
    CHECK_U64(effect->engine_value, 555u);

    printf("observed slot_record=%u record_count=%u nested_submit=%s "
           "reentrant_rejects=%u generation=%llu final_seq=%llu\n",
           (unsigned)result.record_index,
           (unsigned)bcr_backend_record_count(&backend),
           bcr_submit_status_name(engine.nested_submit_status),
           (unsigned)backend.stats.reentrant_rejects,
           (unsigned long long)instance->generation,
           (unsigned long long)instance->last_sequence);
    return 0;
}

static int case_dispatch_errors_and_capacity(void)
{
    BcrBackend backend;
    FakeEngine fake;
    BcrSubmitResult result;
    BcrCommand command;
    BcrCompletion completion;
    const BcrRecord *record = NULL;
    const BcrEffect *effect;
    const BcrInstanceState *instance;
    uint32_t i;
    int32_t flag_value = 0;

    CHECK(fake_backend_init(&backend, &fake) == BCR_OK);
    CHECK(bcr_backend_bind_instance(&backend, 900u, 1u, OWNER_THREAD) ==
          BCR_OK);

    /* Explicit argument failures never dispatch or alter counters. */
    command = make_show_text(900u, 1u, 1u, OWNER_THREAD, 60u, "Arg");
    CHECK_U32(bcr_backend_submit(NULL, &command, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_NULL_ARGUMENT);
    CHECK_U32(bcr_backend_submit(&backend, NULL, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_NULL_ARGUMENT);
    CHECK_U32(bcr_backend_submit(&backend, &command, NULL),
              BCR_SUBMIT_REJECTED);
    CHECK_U32(backend.stats.submissions, 0u);
    CHECK(bcr_backend_ack(&backend, NULL) == BCR_ACK_INVALID_ARGUMENT);
    CHECK_U32(backend.stats.ack_calls, 0u);
    CHECK(bcr_backend_query(&backend, 900u, 1u, 1u, NULL) ==
          BCR_QUERY_INVALID_ARGUMENT);
    CHECK(bcr_backend_flag(&backend, 900u, 0u, &flag_value) ==
          BCR_ERR_BAD_PARAMS);
    CHECK(bcr_backend_flag(&backend, 900u, 1u, NULL) ==
          BCR_ERR_NULL_ARGUMENT);
    CHECK(bcr_backend_flag(&backend, 900u, 1u, &flag_value) == BCR_OK);
    CHECK_I32(flag_value, 0);

    /* A reply with an unknown disposition is recorded as outcome unknown,
     * never as engine rejection. It can later settle exactly once. */
    fake_push(&fake, (BcrDisposition)0, 0, 0u);
    command = make_show_text(900u, 1u, 1u, OWNER_THREAD, 61u, "BadReply");
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_UNKNOWN);
    CHECK(result.error == BCR_ERR_BAD_DISPATCH_REPLY);
    CHECK_U32(result.recorded, 1u);
    CHECK_U32(result.record_index, 0u);
    CHECK_U32(backend.stats.submissions, 1u);
    CHECK_U32(backend.stats.accepted_total, 0u);
    CHECK_U32(backend.stats.unknown_count, 1u);
    CHECK_U32(backend.stats.completed_total, 0u);
    CHECK_U32(backend.stats.effect_count, 0u);
    CHECK_U32(backend.stats.rejected_precommit, 0u);
    CHECK_U32(backend.stats.engine_calls, 1u);
    CHECK(bcr_backend_query(&backend, 900u, 1u, 1u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_UNKNOWN);
    CHECK(record->error == BCR_ERR_BAD_DISPATCH_REPLY);

    completion = make_completion(900u, 1u, 1u, OWNER_THREAD, 0, 600u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_COMMITTED);
    CHECK_U32(backend.stats.ack_calls, 1u);
    CHECK_U32(backend.stats.unknown_count, 0u);
    CHECK_U32(backend.stats.accepted_total, 1u);
    CHECK_U32(backend.stats.accepted_late_unknown, 1u);
    CHECK_U32(backend.stats.late_unknown_commits, 1u);
    CHECK_U32(backend.stats.completed_total, 1u);
    CHECK_U32(backend.stats.effect_count, 1u);
    effect = bcr_backend_effect_at(&backend, 0u);
    CHECK(effect != NULL);
    CHECK_U64(effect->commit_order, 1u);
    CHECK_U64(effect->engine_value, 600u);
    CHECK(strcmp(effect->visible_text, "BadReply") == 0);

    /* A dispatch callback error is also unknown: it might have crossed the
     * engine boundary. */
    fake_push_error(&fake, BCR_ERR_UNSUPPORTED);
    command = make_wait_input(900u, 1u, 2u, OWNER_THREAD, 0x7u, 180u);
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_UNKNOWN);
    CHECK(result.error == BCR_ERR_UNSUPPORTED);
    CHECK_U32(result.recorded, 1u);
    CHECK_U32(result.record_index, 1u);
    CHECK_U32(backend.stats.submissions, 2u);
    CHECK_U32(backend.stats.unknown_count, 1u);
    CHECK_U32(backend.stats.accepted_total, 1u);
    CHECK_U32(backend.stats.engine_calls, 2u);
    CHECK(bcr_backend_query(&backend, 900u, 1u, 2u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_UNKNOWN);
    CHECK(record->error == BCR_ERR_UNSUPPORTED);

    /* Fill the remaining fixed journal with explicit engine rejects. */
    for (i = 0u; i < 126u; ++i) {
        uint64_t sequence = 3u + (uint64_t)i;
        fake_push(&fake, BCR_DISPOSE_REJECT_PRECOMMIT, -100, 0u);
        command = make_show_text(900u, 1u, sequence, OWNER_THREAD,
                                 70u + i, "Fill");
        CHECK_U32(bcr_backend_submit(&backend, &command, &result),
                  BCR_SUBMIT_REJECTED);
        CHECK(result.error == BCR_ERR_ENGINE_REJECTED);
        CHECK_U32(result.recorded, 1u);
        CHECK_U32(result.record_index, 2u + i);
    }
    CHECK_U32(bcr_backend_record_count(&backend), BCR_MAX_JOURNAL);
    CHECK_U32(backend.stats.submissions, 128u);
    CHECK_U32(backend.stats.accepted_total, 1u);
    CHECK_U32(backend.stats.unknown_count, 1u);
    CHECK_U32(backend.stats.completed_total, 1u);
    CHECK_U32(backend.stats.effect_count, 1u);
    CHECK_U32(backend.stats.rejected_precommit, 126u);
    CHECK_U32(backend.stats.rejected_engine, 126u);
    CHECK_U32(backend.stats.engine_calls, 128u);
    CHECK_U32(fake.call_count, 128u);
    CHECK(bcr_backend_record_at(&backend, 127u) != NULL);
    CHECK(bcr_backend_record_at(&backend, 128u) == NULL);

    /* A valid new command is rejected before dispatch when the journal is
     * full, and its sequence is not consumed. */
    command = make_show_text(900u, 1u, 129u, OWNER_THREAD, 99u, "Overflow");
    CHECK_U32(bcr_backend_submit(&backend, &command, &result),
              BCR_SUBMIT_REJECTED);
    CHECK(result.error == BCR_ERR_FULL);
    CHECK_U32(result.recorded, 0u);
    CHECK_U32(backend.stats.submissions, 129u);
    CHECK_U32(backend.stats.rejected_precommit, 127u);
    CHECK_U32(backend.stats.rejected_full, 1u);
    CHECK_U32(backend.stats.engine_calls, 128u);
    CHECK_U32(fake.call_count, 128u);
    instance = bcr_backend_instance(&backend, 900u);
    CHECK(instance != NULL);
    CHECK_U64(instance->last_sequence, 128u);
    CHECK(bcr_backend_query(&backend, 900u, 1u, 129u, &record) ==
          BCR_QUERY_NOT_FOUND);
    CHECK(record == NULL);

    /* Existing pending/unknown entries can still settle when the journal is
     * full because no new record or effect slot is needed. */
    completion = make_completion(900u, 1u, 2u, OWNER_THREAD, 0, 601u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_COMMITTED);
    CHECK_U32(backend.stats.ack_calls, 2u);
    CHECK_U32(backend.stats.unknown_count, 0u);
    CHECK_U32(backend.stats.accepted_total, 2u);
    CHECK_U32(backend.stats.accepted_late_unknown, 2u);
    CHECK_U32(backend.stats.late_unknown_commits, 2u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 2u);
    CHECK(bcr_backend_query(&backend, 900u, 1u, 2u, &record) ==
          BCR_QUERY_FOUND);
    CHECK(record->state == BCR_RECORD_COMPLETED);
    CHECK_U64(record->commit_order, 2u);
    effect = bcr_backend_effect_at(&backend, 1u);
    CHECK(effect != NULL);
    CHECK(effect->kind == BCR_KIND_WAIT_INPUT);
    CHECK_U64(effect->commit_order, 2u);
    CHECK_U64(effect->state_before, 0u);
    CHECK_U64(effect->state_after, 0x7u);
    CHECK_U64(effect->engine_value, 601u);
    CHECK(bcr_backend_ack(&backend, &completion) == BCR_ACK_DUPLICATE);
    CHECK_U32(backend.stats.ack_calls, 3u);
    CHECK_U32(backend.stats.duplicate_acks, 1u);
    CHECK_U32(backend.stats.completed_total, 2u);
    CHECK_U32(backend.stats.effect_count, 2u);
    CHECK(bcr_backend_effect_at(&backend, 2u) == NULL);

    printf("observed record_count=%u full_rejects=%u resolved_unknown=%u "
           "completed=%u\n",
           (unsigned)bcr_backend_record_count(&backend),
           (unsigned)backend.stats.rejected_full,
           (unsigned)backend.stats.late_unknown_commits,
           (unsigned)backend.stats.completed_total);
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
    if (run_case("outcomes_and_effects", case_outcomes_and_effects) != 0)
        return 1;
    ++cases;
    if (run_case("completion_exactly_once", case_completion_exactly_once) !=
        0)
        return 1;
    ++cases;
    if (run_case("generation_isolation_and_rejects",
                 case_generation_isolation_and_rejects) != 0)
        return 1;
    ++cases;
    if (run_case("reference_replay_and_instance_isolation",
                 case_reference_replay_and_instance_isolation) != 0)
        return 1;
    ++cases;
    if (run_case("reentrant_guard_last_slot",
                 case_reentrant_guard_last_slot) != 0)
        return 1;
    ++cases;
    if (run_case("dispatch_errors_and_capacity",
                 case_dispatch_errors_and_capacity) != 0)
        return 1;

    printf("BCR_RECORD_FIXTURE PASS cases=%u assertions=%u\n", cases,
           g_total_checks);
    return 0;
}
