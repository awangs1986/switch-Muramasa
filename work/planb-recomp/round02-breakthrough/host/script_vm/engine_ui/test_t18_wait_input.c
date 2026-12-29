#include <stdio.h>
#include <string.h>

#include "t18_wait_input.h"

static unsigned g_checks = 0u;
static unsigned g_cases = 0u;
static const char *g_case = "";

#define CHECK(condition)                                                     \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(condition)) {                                                  \
            fprintf(stderr, "FAIL case=%s line=%d check=%s\n", g_case,       \
                    __LINE__, #condition);                                   \
            return 1;                                                        \
        }                                                                    \
    } while (0)

#define CHECK_U32(actual, expected)                                          \
    do {                                                                     \
        unsigned long long a_ = (unsigned long long)(actual);                \
        unsigned long long e_ = (unsigned long long)(expected);              \
        ++g_checks;                                                          \
        if (a_ != e_) {                                                      \
            fprintf(stderr,                                                  \
                    "FAIL case=%s line=%d %s=%llu expected=%llu\n", g_case,  \
                    __LINE__, #actual, a_, e_);                              \
            return 1;                                                        \
        }                                                                    \
    } while (0)

static T18InputEvent make_event(uint64_t instance_id, uint64_t generation,
                                T18InputSource source, T18InputCode code,
                                T18InputEdge edge)
{
    T18InputEvent event;

    memset(&event, 0, sizeof(event));
    event.instance_id = instance_id;
    event.generation = generation;
    event.source = source;
    event.code = code;
    event.edge = edge;
    return event;
}

static int same_state(const T18WaitInput *before, const T18WaitInput *after)
{
    return memcmp(before, after, sizeof(*before)) == 0;
}

static int case_early_confirm_accelerates_without_skipping(void)
{
    T18WaitInput ctx;
    T18WaitInput before;
    T18WaitSpec spec;
    T18InputEvent event;
    T18Outcome outcome;

    g_case = "early_confirm_accelerates_without_skipping";
    CHECK(t18_wait_input_init(&ctx, 1u, 1u) == T18_OK);
    CHECK(ctx.phase == T18_PHASE_IDLE);
    CHECK_U32(ctx.logical_position, 0u);
    CHECK_U32(ctx.sentence_no, 0u);
    CHECK_U32(ctx.command_count, 0u);

    memset(&spec, 0, sizeof(spec));
    spec.logical_position = 40u;
    spec.sentence_no = 7u;
    spec.reveal_ticks = 12u;
    CHECK(t18_wait_input_begin_wait(&ctx, &spec, &outcome) == T18_OK);
    CHECK(outcome.status == T18_OK);
    CHECK(outcome.phase_before == T18_PHASE_IDLE);
    CHECK(outcome.phase_after == T18_PHASE_NOT_READY);
    CHECK_U32(outcome.consumed, 0u);
    CHECK(ctx.phase == T18_PHASE_NOT_READY);
    CHECK_U32(ctx.reveal_progress, 0u);
    CHECK_U32(ctx.reveal_total, 12u);
    CHECK_U32(ctx.logical_position, 40u);
    CHECK_U32(ctx.sentence_no, 7u);
    CHECK_U32(ctx.command_count, 0u);

    event = make_event(1u, 1u, T18_SOURCE_GAMEPAD, T18_CODE_GAMEPAD_A,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_ACCELERATED);
    CHECK_U32(outcome.consumed, 1u);
    CHECK_U32(outcome.accelerated, 1u);
    CHECK_U32(outcome.advanced, 0u);
    CHECK(outcome.phase_before == T18_PHASE_NOT_READY);
    CHECK(outcome.phase_after == T18_PHASE_WAIT_CONFIRM);
    CHECK_U32(outcome.reveal_progress_before, 0u);
    CHECK_U32(outcome.reveal_progress_after, 12u);
    CHECK_U32(outcome.logical_position_before, 40u);
    CHECK_U32(outcome.logical_position_after, 40u);
    CHECK_U32(outcome.sentence_no_before, 7u);
    CHECK_U32(outcome.sentence_no_after, 7u);
    CHECK_U32(outcome.command_count_before, 0u);
    CHECK_U32(outcome.command_count_after, 0u);
    CHECK(ctx.phase == T18_PHASE_WAIT_CONFIRM);
    CHECK_U32(ctx.reveal_progress, 12u);
    CHECK_U32(ctx.logical_position, 40u);
    CHECK_U32(ctx.sentence_no, 7u);
    CHECK_U32(ctx.command_count, 0u);
    CHECK_U32(ctx.held_mask, 1u);

    memcpy(&before, &ctx, sizeof(before));
    event.edge = T18_EDGE_PRESS;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
          T18_IGNORED_HELD);
    CHECK_U32(outcome.consumed, 0u);
    CHECK(same_state(&before, &ctx));
    event.edge = T18_EDGE_REPEAT;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
          T18_IGNORED_REPEAT);
    CHECK_U32(outcome.consumed, 0u);
    CHECK(same_state(&before, &ctx));
    CHECK(t18_wait_input_schedule(&ctx, 999u, &outcome) == T18_OK);
    CHECK(outcome.phase_before == T18_PHASE_WAIT_CONFIRM);
    CHECK(outcome.phase_after == T18_PHASE_WAIT_CONFIRM);
    CHECK_U32(outcome.advanced, 0u);
    CHECK(same_state(&before, &ctx));

    event.edge = T18_EDGE_RELEASE;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_RELEASED);
    CHECK_U32(outcome.consumed, 0u);
    CHECK_U32(ctx.held_mask, 0u);
    CHECK(ctx.phase == T18_PHASE_WAIT_CONFIRM);
    CHECK_U32(ctx.logical_position, 40u);
    CHECK_U32(ctx.sentence_no, 7u);
    CHECK_U32(ctx.command_count, 0u);

    event.edge = T18_EDGE_PRESS;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_ADVANCED);
    CHECK_U32(outcome.consumed, 1u);
    CHECK_U32(outcome.accelerated, 0u);
    CHECK_U32(outcome.advanced, 1u);
    CHECK(outcome.phase_before == T18_PHASE_WAIT_CONFIRM);
    CHECK(outcome.phase_after == T18_PHASE_ADVANCED);
    CHECK_U32(outcome.logical_position_before, 40u);
    CHECK_U32(outcome.logical_position_after, 41u);
    CHECK_U32(outcome.sentence_no_before, 7u);
    CHECK_U32(outcome.sentence_no_after, 8u);
    CHECK_U32(outcome.command_count_before, 0u);
    CHECK_U32(outcome.command_count_after, 1u);
    CHECK(ctx.phase == T18_PHASE_ADVANCED);
    CHECK_U32(ctx.logical_position, 41u);
    CHECK_U32(ctx.sentence_no, 8u);
    CHECK_U32(ctx.command_count, 1u);
    CHECK_U32(outcome.target_instance_id, 1u);
    CHECK_U32(outcome.target_generation, 1u);

    event.edge = T18_EDGE_RELEASE;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_RELEASED);
    memcpy(&before, &ctx, sizeof(before));
    event.edge = T18_EDGE_PRESS;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
          T18_IGNORED_NOT_ACTIVE);
    CHECK_U32(outcome.consumed, 0u);
    CHECK(same_state(&before, &ctx));
    CHECK_U32(ctx.command_count, 1u);

    spec.logical_position = 100u;
    spec.sentence_no = 20u;
    spec.reveal_ticks = 3u;
    CHECK(t18_wait_input_begin_wait(&ctx, &spec, &outcome) == T18_OK);
    CHECK(ctx.phase == T18_PHASE_NOT_READY);
    CHECK_U32(ctx.logical_position, 100u);
    CHECK_U32(ctx.sentence_no, 20u);
    CHECK_U32(ctx.command_count, 1u);
    return 0;
}

static int case_natural_display_and_boundaries(void)
{
    T18WaitInput ctx;
    T18WaitInput before;
    T18WaitSpec spec;
    T18InputEvent event;
    T18Outcome outcome;

    g_case = "natural_display_and_boundaries";
    CHECK(t18_wait_input_init(&ctx, 2u, 5u) == T18_OK);
    memset(&spec, 0, sizeof(spec));
    spec.logical_position = 11u;
    spec.sentence_no = 2u;
    spec.reveal_ticks = 5u;
    CHECK(t18_wait_input_begin_wait(&ctx, &spec, &outcome) == T18_OK);

    memcpy(&before, &ctx, sizeof(before));
    CHECK(t18_wait_input_schedule(&ctx, 0u, &outcome) == T18_OK);
    CHECK_U32(outcome.reveal_progress_before, 0u);
    CHECK_U32(outcome.reveal_progress_after, 0u);
    CHECK(same_state(&before, &ctx));

    CHECK(t18_wait_input_schedule(&ctx, 4u, &outcome) == T18_OK);
    CHECK_U32(ctx.reveal_progress, 4u);
    CHECK(ctx.phase == T18_PHASE_NOT_READY);
    CHECK_U32(ctx.logical_position, 11u);
    CHECK_U32(ctx.sentence_no, 2u);
    CHECK_U32(ctx.command_count, 0u);

    CHECK(t18_wait_input_schedule(&ctx, 1u, &outcome) == T18_OK);
    CHECK(outcome.phase_before == T18_PHASE_NOT_READY);
    CHECK(outcome.phase_after == T18_PHASE_WAIT_CONFIRM);
    CHECK_U32(outcome.advanced, 0u);
    CHECK_U32(ctx.reveal_progress, 5u);
    CHECK(ctx.phase == T18_PHASE_WAIT_CONFIRM);
    CHECK_U32(ctx.logical_position, 11u);
    CHECK_U32(ctx.sentence_no, 2u);
    CHECK_U32(ctx.command_count, 0u);

    memcpy(&before, &ctx, sizeof(before));
    CHECK(t18_wait_input_schedule(&ctx, UINT32_MAX, &outcome) == T18_OK);
    CHECK(same_state(&before, &ctx));
    CHECK(ctx.phase == T18_PHASE_WAIT_CONFIRM);

    event = make_event(2u, 5u, T18_SOURCE_MOUSE, T18_CODE_MOUSE_LEFT,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_ADVANCED);
    CHECK_U32(ctx.logical_position, 12u);
    CHECK_U32(ctx.sentence_no, 3u);
    CHECK_U32(ctx.command_count, 1u);
    CHECK_U32(ctx.held_mask, 8u);
    return 0;
}

static int case_four_input_sources_and_invalid_pairs(void)
{
    static const T18InputSource sources[4] = {
        T18_SOURCE_GAMEPAD, T18_SOURCE_TOUCH,
        T18_SOURCE_KEYBOARD, T18_SOURCE_MOUSE
    };
    static const T18InputCode codes[4] = {
        T18_CODE_GAMEPAD_A, T18_CODE_TOUCH_CLICK,
        T18_CODE_KEY_CONFIRM, T18_CODE_MOUSE_LEFT
    };
    static const T18InputCode wrong_codes[4] = {
        T18_CODE_KEY_CONFIRM, T18_CODE_MOUSE_LEFT,
        T18_CODE_GAMEPAD_A, T18_CODE_TOUCH_CLICK
    };
    T18WaitInput ctx;
    T18WaitInput before;
    T18WaitSpec spec;
    T18InputEvent event;
    T18Outcome outcome;
    uint32_t i;

    g_case = "four_input_sources_and_invalid_pairs";
    for (i = 0u; i < 4u; ++i) {
        uint64_t instance_id = (uint64_t)(10u + i);
        uint32_t bit = 1u << i;

        CHECK(t18_wait_input_init(&ctx, instance_id, 1u) == T18_OK);
        memset(&spec, 0, sizeof(spec));
        spec.logical_position = 20u + i;
        spec.sentence_no = 4u * i;
        spec.reveal_ticks = 0u;
        CHECK(t18_wait_input_begin_wait(&ctx, &spec, &outcome) == T18_OK);
        CHECK(ctx.phase == T18_PHASE_WAIT_CONFIRM);

        memcpy(&before, &ctx, sizeof(before));
        event = make_event(instance_id, 1u, sources[i], wrong_codes[i],
                           T18_EDGE_PRESS);
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
              T18_ERR_INVALID_INPUT);
        CHECK_U32(outcome.consumed, 0u);
        CHECK(same_state(&before, &ctx));

        event = make_event(instance_id, 1u, sources[i], codes[i],
                           (T18InputEdge)99);
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
              T18_ERR_INVALID_INPUT);
        CHECK(same_state(&before, &ctx));

        event = make_event(instance_id, 1u, (T18InputSource)99,
                           codes[i], T18_EDGE_PRESS);
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
              T18_ERR_INVALID_INPUT);
        CHECK(same_state(&before, &ctx));

        event = make_event(instance_id, 1u, sources[i], codes[i],
                           T18_EDGE_RELEASE);
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
              T18_IGNORED_NOT_ACTIVE);
        CHECK(same_state(&before, &ctx));

        event = make_event(instance_id, 1u, sources[i], codes[i],
                           T18_EDGE_REPEAT);
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
              T18_IGNORED_REPEAT);
        CHECK(same_state(&before, &ctx));

        event = make_event(instance_id, 1u, sources[i], codes[i],
                           T18_EDGE_PRESS);
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_ADVANCED);
        CHECK_U32(outcome.advanced, 1u);
        CHECK_U32(ctx.logical_position, 21u + i);
        CHECK_U32(ctx.sentence_no, 4u * i + 1u);
        CHECK_U32(ctx.command_count, 1u);
        CHECK_U32(ctx.held_mask, bit);
        CHECK(ctx.phase == T18_PHASE_ADVANCED);

        event.edge = T18_EDGE_RELEASE;
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_RELEASED);
        CHECK_U32(ctx.held_mask, 0u);

        spec.logical_position = 70u + i;
        spec.sentence_no = 9u + i;
        spec.reveal_ticks = 2u;
        CHECK(t18_wait_input_begin_wait(&ctx, &spec, &outcome) == T18_OK);
        event.edge = T18_EDGE_PRESS;
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
              T18_ACCELERATED);
        CHECK_U32(outcome.accelerated, 1u);
        CHECK_U32(ctx.command_count, 1u);
        CHECK(ctx.phase == T18_PHASE_WAIT_CONFIRM);
        event.edge = T18_EDGE_RELEASE;
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_RELEASED);
        event.edge = T18_EDGE_PRESS;
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_ADVANCED);
        CHECK_U32(ctx.command_count, 2u);
        CHECK_U32(ctx.logical_position, 71u + i);
        CHECK_U32(ctx.sentence_no, 10u + i);
    }
    return 0;
}

static int case_repeated_schedule_and_held_never_auto_advance(void)
{
    T18WaitInput ctx;
    T18WaitInput before;
    T18WaitSpec spec;
    T18InputEvent event;
    T18Outcome outcome;
    uint32_t i;

    g_case = "repeated_schedule_and_held_never_auto_advance";
    CHECK(t18_wait_input_init(&ctx, 3u, 1u) == T18_OK);
    memset(&spec, 0, sizeof(spec));
    spec.logical_position = 9u;
    spec.sentence_no = 4u;
    spec.reveal_ticks = 3u;
    CHECK(t18_wait_input_begin_wait(&ctx, &spec, &outcome) == T18_OK);

    event = make_event(3u, 1u, T18_SOURCE_KEYBOARD, T18_CODE_KEY_CONFIRM,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_ACCELERATED);
    CHECK(ctx.phase == T18_PHASE_WAIT_CONFIRM);
    CHECK_U32(ctx.held_mask, 4u);
    memcpy(&before, &ctx, sizeof(before));

    for (i = 0u; i < 64u; ++i) {
        CHECK(t18_wait_input_schedule(&ctx, i % 7u, &outcome) == T18_OK);
        CHECK(outcome.phase_before == T18_PHASE_WAIT_CONFIRM);
        CHECK(outcome.phase_after == T18_PHASE_WAIT_CONFIRM);
        CHECK_U32(outcome.advanced, 0u);
        CHECK_U32(ctx.logical_position, 9u);
        CHECK_U32(ctx.sentence_no, 4u);
        CHECK_U32(ctx.command_count, 0u);
    }
    CHECK(same_state(&before, &ctx));

    for (i = 0u; i < 16u; ++i) {
        event = make_event(3u, 1u, T18_SOURCE_KEYBOARD,
                           T18_CODE_KEY_CONFIRM, T18_EDGE_REPEAT);
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
              T18_IGNORED_REPEAT);
        CHECK_U32(outcome.consumed, 0u);
        CHECK(outcome.advanced == 0u);
    }
    CHECK(same_state(&before, &ctx));

    event.edge = T18_EDGE_PRESS;
    for (i = 0u; i < 8u; ++i) {
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
              T18_IGNORED_HELD);
        CHECK_U32(outcome.consumed, 0u);
    }
    CHECK(same_state(&before, &ctx));

    spec.logical_position = 999u;
    spec.sentence_no = 88u;
    spec.reveal_ticks = 0u;
    CHECK(t18_wait_input_begin_wait(&ctx, &spec, &outcome) == T18_ERR_STATE);
    CHECK(same_state(&before, &ctx));
    CHECK_U32(ctx.logical_position, 9u);
    CHECK_U32(ctx.sentence_no, 4u);
    CHECK_U32(ctx.command_count, 0u);

    event.edge = T18_EDGE_RELEASE;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_RELEASED);
    event.edge = T18_EDGE_PRESS;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_ADVANCED);
    CHECK_U32(ctx.logical_position, 10u);
    CHECK_U32(ctx.sentence_no, 5u);
    CHECK_U32(ctx.command_count, 1u);
    CHECK(ctx.phase == T18_PHASE_ADVANCED);

    memcpy(&before, &ctx, sizeof(before));
    for (i = 0u; i < 16u; ++i) {
        CHECK(t18_wait_input_schedule(&ctx, 1u, &outcome) == T18_OK);
        CHECK_U32(outcome.advanced, 0u);
    }
    CHECK(same_state(&before, &ctx));
    return 0;
}

static int case_held_does_not_chain_into_next_wait(void)
{
    T18WaitInput ctx;
    T18WaitInput before;
    T18WaitSpec spec;
    T18InputEvent event;
    T18Outcome outcome;

    g_case = "held_does_not_chain_into_next_wait";
    CHECK(t18_wait_input_init(&ctx, 4u, 2u) == T18_OK);
    memset(&spec, 0, sizeof(spec));
    spec.logical_position = 1u;
    spec.sentence_no = 1u;
    spec.reveal_ticks = 0u;
    CHECK(t18_wait_input_begin_wait(&ctx, &spec, &outcome) == T18_OK);

    event = make_event(4u, 2u, T18_SOURCE_TOUCH, T18_CODE_TOUCH_CLICK,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_ADVANCED);
    CHECK_U32(ctx.command_count, 1u);
    CHECK_U32(ctx.held_mask, 2u);

    before = ctx;
    for (uint32_t i = 0u; i < 4u; ++i) {
        event.edge = T18_EDGE_REPEAT;
        CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
              T18_IGNORED_REPEAT);
    }
    CHECK(same_state(&before, &ctx));

    spec.logical_position = 30u;
    spec.sentence_no = 6u;
    spec.reveal_ticks = 0u;
    CHECK(t18_wait_input_begin_wait(&ctx, &spec, &outcome) == T18_OK);
    CHECK(ctx.phase == T18_PHASE_WAIT_CONFIRM);
    CHECK_U32(ctx.held_mask, 0u);
    CHECK_U32(ctx.command_count, 1u);
    memcpy(&before, &ctx, sizeof(before));

    for (uint32_t i = 0u; i < 8u; ++i) {
        CHECK(t18_wait_input_schedule(&ctx, 5u, &outcome) == T18_OK);
    }
    event.edge = T18_EDGE_RELEASE;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
          T18_IGNORED_NOT_ACTIVE);
    CHECK(same_state(&before, &ctx));
    CHECK_U32(ctx.logical_position, 30u);
    CHECK_U32(ctx.sentence_no, 6u);
    CHECK_U32(ctx.command_count, 1u);

    event.edge = T18_EDGE_PRESS;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_ADVANCED);
    CHECK_U32(ctx.logical_position, 31u);
    CHECK_U32(ctx.sentence_no, 7u);
    CHECK_U32(ctx.command_count, 2u);
    return 0;
}

static int case_generation_switch_old_events_zero_write(void)
{
    T18WaitInput ctx;
    T18WaitInput before;
    T18WaitSpec spec;
    T18InputEvent event;
    T18Outcome outcome;

    g_case = "generation_switch_old_events_zero_write";
    CHECK(t18_wait_input_init(&ctx, 7u, 10u) == T18_OK);
    memset(&spec, 0, sizeof(spec));
    spec.logical_position = 3u;
    spec.sentence_no = 2u;
    spec.reveal_ticks = 4u;
    CHECK(t18_wait_input_begin_wait(&ctx, &spec, &outcome) == T18_OK);

    event = make_event(7u, 10u, T18_SOURCE_GAMEPAD, T18_CODE_GAMEPAD_A,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_ACCELERATED);
    event.edge = T18_EDGE_RELEASE;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_RELEASED);
    event.edge = T18_EDGE_PRESS;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_ADVANCED);
    CHECK_U32(ctx.command_count, 1u);
    CHECK_U32(ctx.held_mask, 1u);

    CHECK(t18_wait_input_switch_generation(&ctx, 11u) == T18_OK);
    CHECK_U32(ctx.generation, 11u);
    CHECK_U32(ctx.instance_id, 7u);
    CHECK(ctx.phase == T18_PHASE_IDLE);
    CHECK_U32(ctx.logical_position, 0u);
    CHECK_U32(ctx.sentence_no, 0u);
    CHECK_U32(ctx.command_count, 0u);
    CHECK_U32(ctx.reveal_progress, 0u);
    CHECK_U32(ctx.held_mask, 0u);
    CHECK_U32(ctx.generation_switches, 1u);

    memcpy(&before, &ctx, sizeof(before));
    event = make_event(7u, 10u, T18_SOURCE_MOUSE, T18_CODE_MOUSE_LEFT,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
          T18_ERR_STALE_GENERATION);
    CHECK_U32(outcome.consumed, 0u);
    CHECK_U32(outcome.target_generation, 10u);
    CHECK(same_state(&before, &ctx));
    event.edge = T18_EDGE_RELEASE;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
          T18_ERR_STALE_GENERATION);
    CHECK(same_state(&before, &ctx));
    event.edge = T18_EDGE_REPEAT;
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
          T18_ERR_STALE_GENERATION);
    CHECK(same_state(&before, &ctx));

    CHECK(t18_wait_input_switch_generation(&ctx, 11u) == T18_ERR_ARGUMENT);
    CHECK(same_state(&before, &ctx));
    CHECK(t18_wait_input_switch_generation(&ctx, 5u) == T18_ERR_ARGUMENT);
    CHECK(same_state(&before, &ctx));
    CHECK(t18_wait_input_switch_generation(&ctx, 0u) == T18_ERR_ARGUMENT);
    CHECK(same_state(&before, &ctx));

    spec.logical_position = 8u;
    spec.sentence_no = 6u;
    spec.reveal_ticks = 2u;
    CHECK(t18_wait_input_begin_wait(&ctx, &spec, &outcome) == T18_OK);
    memcpy(&before, &ctx, sizeof(before));
    event = make_event(7u, 10u, T18_SOURCE_TOUCH, T18_CODE_TOUCH_CLICK,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
          T18_ERR_STALE_GENERATION);
    CHECK(same_state(&before, &ctx));
    CHECK(ctx.phase == T18_PHASE_NOT_READY);
    CHECK_U32(ctx.reveal_progress, 0u);

    CHECK(t18_wait_input_schedule(&ctx, 2u, &outcome) == T18_OK);
    CHECK(ctx.phase == T18_PHASE_WAIT_CONFIRM);
    memcpy(&before, &ctx, sizeof(before));
    event = make_event(7u, 10u, T18_SOURCE_KEYBOARD, T18_CODE_KEY_CONFIRM,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
          T18_ERR_STALE_GENERATION);
    CHECK(same_state(&before, &ctx));
    CHECK_U32(ctx.logical_position, 8u);
    CHECK_U32(ctx.sentence_no, 6u);
    CHECK_U32(ctx.command_count, 0u);

    event = make_event(7u, 11u, T18_SOURCE_MOUSE, T18_CODE_MOUSE_LEFT,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) == T18_ADVANCED);
    CHECK_U32(ctx.logical_position, 9u);
    CHECK_U32(ctx.sentence_no, 7u);
    CHECK_U32(ctx.command_count, 1u);

    memcpy(&before, &ctx, sizeof(before));
    event = make_event(8u, 11u, T18_SOURCE_MOUSE, T18_CODE_MOUSE_LEFT,
                       T18_EDGE_RELEASE);
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
          T18_ERR_WRONG_INSTANCE);
    CHECK_U32(outcome.consumed, 0u);
    CHECK(same_state(&before, &ctx));

    event = make_event(7u, 11u, T18_SOURCE_GAMEPAD, T18_CODE_TOUCH_CLICK,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&ctx, &event, &outcome) ==
          T18_ERR_INVALID_INPUT);
    CHECK(same_state(&before, &ctx));
    return 0;
}

static int case_second_instance_isolation(void)
{
    T18WaitInput a;
    T18WaitInput b;
    T18WaitInput a_snapshot;
    T18WaitInput b_snapshot;
    T18WaitSpec spec;
    T18InputEvent event;
    T18Outcome outcome;

    g_case = "second_instance_isolation";
    CHECK(t18_wait_input_init(&a, 100u, 1u) == T18_OK);
    CHECK(t18_wait_input_init(&b, 200u, 1u) == T18_OK);
    memset(&spec, 0, sizeof(spec));
    spec.logical_position = 10u;
    spec.sentence_no = 3u;
    spec.reveal_ticks = 0u;
    CHECK(t18_wait_input_begin_wait(&a, &spec, &outcome) == T18_OK);
    spec.logical_position = 50u;
    spec.sentence_no = 9u;
    spec.reveal_ticks = 5u;
    CHECK(t18_wait_input_begin_wait(&b, &spec, &outcome) == T18_OK);

    memcpy(&a_snapshot, &a, sizeof(a_snapshot));
    event = make_event(200u, 1u, T18_SOURCE_TOUCH, T18_CODE_TOUCH_CLICK,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&a, &event, &outcome) ==
          T18_ERR_WRONG_INSTANCE);
    CHECK_U32(outcome.consumed, 0u);
    CHECK(same_state(&a_snapshot, &a));

    CHECK(t18_wait_input_dispatch(&b, &event, &outcome) == T18_ACCELERATED);
    CHECK(b.phase == T18_PHASE_WAIT_CONFIRM);
    CHECK_U32(b.reveal_progress, 5u);
    CHECK_U32(b.held_mask, 2u);
    CHECK(same_state(&a_snapshot, &a));

    memcpy(&b_snapshot, &b, sizeof(b_snapshot));
    event = make_event(100u, 1u, T18_SOURCE_GAMEPAD, T18_CODE_GAMEPAD_A,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&b, &event, &outcome) ==
          T18_ERR_WRONG_INSTANCE);
    CHECK(same_state(&b_snapshot, &b));

    CHECK(t18_wait_input_dispatch(&a, &event, &outcome) == T18_ADVANCED);
    CHECK_U32(a.logical_position, 11u);
    CHECK_U32(a.sentence_no, 4u);
    CHECK_U32(a.command_count, 1u);
    CHECK_U32(b.logical_position, 50u);
    CHECK_U32(b.sentence_no, 9u);
    CHECK_U32(b.command_count, 0u);
    CHECK(same_state(&b_snapshot, &b));

    memcpy(&a_snapshot, &a, sizeof(a_snapshot));
    CHECK(t18_wait_input_schedule(&b, 99u, &outcome) == T18_OK);
    CHECK(same_state(&b_snapshot, &b));
    CHECK(t18_wait_input_switch_generation(&b, 2u) == T18_OK);
    CHECK_U32(b.generation, 2u);
    CHECK_U32(b.command_count, 0u);
    CHECK(same_state(&a_snapshot, &a));

    spec.logical_position = 77u;
    spec.sentence_no = 12u;
    spec.reveal_ticks = 0u;
    CHECK(t18_wait_input_begin_wait(&b, &spec, &outcome) == T18_OK);
    memcpy(&b_snapshot, &b, sizeof(b_snapshot));
    event = make_event(200u, 1u, T18_SOURCE_TOUCH, T18_CODE_TOUCH_CLICK,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&b, &event, &outcome) ==
          T18_ERR_STALE_GENERATION);
    CHECK(same_state(&b_snapshot, &b));
    CHECK(same_state(&a_snapshot, &a));

    event = make_event(200u, 2u, T18_SOURCE_MOUSE, T18_CODE_MOUSE_LEFT,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&b, &event, &outcome) == T18_ADVANCED);
    CHECK_U32(b.logical_position, 78u);
    CHECK_U32(b.sentence_no, 13u);
    CHECK_U32(b.command_count, 1u);
    CHECK(same_state(&a_snapshot, &a));
    return 0;
}

static int case_differential_boundary_paths(void)
{
    T18WaitInput early;
    T18WaitInput natural;
    T18WaitInput before;
    T18WaitSpec spec;
    T18InputEvent event;
    T18Outcome outcome;

    g_case = "differential_boundary_paths";
    CHECK(t18_wait_input_init(&early, 1u, 1u) == T18_OK);
    CHECK(t18_wait_input_init(&natural, 1u, 1u) == T18_OK);
    memset(&spec, 0, sizeof(spec));
    spec.logical_position = 40u;
    spec.sentence_no = 7u;
    spec.reveal_ticks = 7u;
    CHECK(t18_wait_input_begin_wait(&early, &spec, &outcome) == T18_OK);
    CHECK(t18_wait_input_begin_wait(&natural, &spec, &outcome) == T18_OK);

    event = make_event(1u, 1u, T18_SOURCE_GAMEPAD, T18_CODE_GAMEPAD_A,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&early, &event, &outcome) ==
          T18_ACCELERATED);
    event.edge = T18_EDGE_RELEASE;
    CHECK(t18_wait_input_dispatch(&early, &event, &outcome) == T18_RELEASED);

    CHECK(t18_wait_input_schedule(&natural, 3u, &outcome) == T18_OK);
    CHECK(t18_wait_input_schedule(&natural, 4u, &outcome) == T18_OK);
    CHECK(t18_wait_input_schedule(&natural, 100u, &outcome) == T18_OK);
    CHECK(memcmp(&early, &natural, sizeof(early)) == 0);
    CHECK(early.phase == T18_PHASE_WAIT_CONFIRM);
    CHECK_U32(early.logical_position, 40u);
    CHECK_U32(early.sentence_no, 7u);
    CHECK_U32(early.command_count, 0u);

    event = make_event(1u, 1u, T18_SOURCE_TOUCH, T18_CODE_TOUCH_CLICK,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&early, &event, &outcome) == T18_ADVANCED);
    CHECK(t18_wait_input_dispatch(&natural, &event, &outcome) == T18_ADVANCED);
    CHECK(memcmp(&early, &natural, sizeof(early)) == 0);
    CHECK_U32(early.logical_position, 41u);
    CHECK_U32(early.sentence_no, 8u);
    CHECK_U32(early.command_count, 1u);

    CHECK(t18_wait_input_init(&early, 9u, 3u) == T18_OK);
    CHECK(t18_wait_input_init(&natural, 9u, 3u) == T18_OK);
    spec.logical_position = 5u;
    spec.sentence_no = 1u;
    spec.reveal_ticks = 1u;
    CHECK(t18_wait_input_begin_wait(&early, &spec, &outcome) == T18_OK);
    CHECK(t18_wait_input_begin_wait(&natural, &spec, &outcome) == T18_OK);

    event = make_event(9u, 3u, T18_SOURCE_KEYBOARD, T18_CODE_KEY_CONFIRM,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&early, &event, &outcome) ==
          T18_ACCELERATED);
    event.edge = T18_EDGE_RELEASE;
    CHECK(t18_wait_input_dispatch(&early, &event, &outcome) == T18_RELEASED);
    CHECK(t18_wait_input_schedule(&natural, 0u, &outcome) == T18_OK);
    CHECK(natural.phase == T18_PHASE_NOT_READY);
    CHECK(t18_wait_input_schedule(&natural, 1u, &outcome) == T18_OK);
    CHECK(memcmp(&early, &natural, sizeof(early)) == 0);
    CHECK(early.phase == T18_PHASE_WAIT_CONFIRM);

    CHECK(t18_wait_input_init(&early, 12u, 4u) == T18_OK);
    spec.logical_position = 1u;
    spec.sentence_no = 2u;
    spec.reveal_ticks = UINT32_MAX;
    CHECK(t18_wait_input_begin_wait(&early, &spec, &outcome) == T18_OK);
    CHECK(t18_wait_input_schedule(&early, UINT32_MAX - 1u, &outcome) ==
          T18_OK);
    CHECK(early.phase == T18_PHASE_NOT_READY);
    CHECK_U32(early.reveal_progress, UINT32_MAX - 1u);
    CHECK_U32(early.logical_position, 1u);
    CHECK(t18_wait_input_schedule(&early, 1u, &outcome) == T18_OK);
    CHECK(early.phase == T18_PHASE_WAIT_CONFIRM);
    CHECK_U32(early.reveal_progress, UINT32_MAX);
    CHECK_U32(early.logical_position, 1u);

    CHECK(t18_wait_input_init(&early, 13u, 4u) == T18_OK);
    spec.logical_position = UINT32_MAX;
    spec.sentence_no = 0u;
    spec.reveal_ticks = 0u;
    CHECK(t18_wait_input_begin_wait(&early, &spec, &outcome) == T18_OK);
    memcpy(&before, &early, sizeof(before));
    event = make_event(13u, 4u, T18_SOURCE_MOUSE, T18_CODE_MOUSE_LEFT,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&early, &event, &outcome) ==
          T18_ERR_STATE);
    CHECK_U32(outcome.consumed, 0u);
    CHECK(same_state(&before, &early));
    CHECK_U32(early.logical_position, UINT32_MAX);
    CHECK_U32(early.command_count, 0u);

    CHECK(t18_wait_input_init(&early, 14u, 4u) == T18_OK);
    spec.logical_position = 0u;
    spec.sentence_no = UINT32_MAX;
    spec.reveal_ticks = 0u;
    CHECK(t18_wait_input_begin_wait(&early, &spec, &outcome) == T18_OK);
    memcpy(&before, &early, sizeof(before));
    event = make_event(14u, 4u, T18_SOURCE_MOUSE, T18_CODE_MOUSE_LEFT,
                       T18_EDGE_PRESS);
    CHECK(t18_wait_input_dispatch(&early, &event, &outcome) ==
          T18_ERR_STATE);
    CHECK(same_state(&before, &early));
    CHECK_U32(early.sentence_no, UINT32_MAX);
    CHECK_U32(early.command_count, 0u);
    return 0;
}

int main(void)
{
    unsigned failures = 0u;

    failures += (unsigned)case_early_confirm_accelerates_without_skipping();
    ++g_cases;
    failures += (unsigned)case_natural_display_and_boundaries();
    ++g_cases;
    failures += (unsigned)case_four_input_sources_and_invalid_pairs();
    ++g_cases;
    failures +=
        (unsigned)case_repeated_schedule_and_held_never_auto_advance();
    ++g_cases;
    failures += (unsigned)case_held_does_not_chain_into_next_wait();
    ++g_cases;
    failures += (unsigned)case_generation_switch_old_events_zero_write();
    ++g_cases;
    failures += (unsigned)case_second_instance_isolation();
    ++g_cases;
    failures += (unsigned)case_differential_boundary_paths();
    ++g_cases;

    if (failures != 0u) {
        fprintf(stderr, "test_t18_wait_input: FAIL failures=%u cases=%u\n",
                failures, g_cases);
        return 1;
    }
    printf("test_t18_wait_input: PASS assertions=%u cases=%u\n", g_checks,
           g_cases);
    return 0;
}
