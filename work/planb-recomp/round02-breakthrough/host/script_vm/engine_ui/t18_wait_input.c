#include "t18_wait_input.h"

#include <string.h>

static void capture_before(T18Outcome *outcome, const T18WaitInput *ctx)
{
    memset(outcome, 0, sizeof(*outcome));
    outcome->status = T18_ERR_ARGUMENT;
    if (ctx == NULL)
        return;
    outcome->phase_before = ctx->phase;
    outcome->reveal_progress_before = ctx->reveal_progress;
    outcome->logical_position_before = ctx->logical_position;
    outcome->sentence_no_before = ctx->sentence_no;
    outcome->command_count_before = ctx->command_count;
}

static void finish_outcome(T18Outcome *outcome, const T18WaitInput *ctx,
                           T18Status status)
{
    outcome->status = status;
    if (ctx == NULL)
        return;
    outcome->phase_after = ctx->phase;
    outcome->reveal_progress_after = ctx->reveal_progress;
    outcome->logical_position_after = ctx->logical_position;
    outcome->sentence_no_after = ctx->sentence_no;
    outcome->command_count_after = ctx->command_count;
}

static uint32_t legal_input_bit(T18InputSource source, T18InputCode code)
{
    switch (source) {
    case T18_SOURCE_GAMEPAD:
        return code == T18_CODE_GAMEPAD_A ? (1u << 0) : 0u;
    case T18_SOURCE_TOUCH:
        return code == T18_CODE_TOUCH_CLICK ? (1u << 1) : 0u;
    case T18_SOURCE_KEYBOARD:
        return code == T18_CODE_KEY_CONFIRM ? (1u << 2) : 0u;
    case T18_SOURCE_MOUSE:
        return code == T18_CODE_MOUSE_LEFT ? (1u << 3) : 0u;
    default:
        return 0u;
    }
}

T18Status t18_wait_input_init(T18WaitInput *ctx, uint64_t instance_id,
                              uint64_t generation)
{
    if (ctx == NULL)
        return T18_ERR_ARGUMENT;
    memset(ctx, 0, sizeof(*ctx));
    if (instance_id == 0u || generation == 0u)
        return T18_ERR_ARGUMENT;

    ctx->initialized = 1u;
    ctx->instance_id = instance_id;
    ctx->generation = generation;
    ctx->phase = T18_PHASE_IDLE;
    return T18_OK;
}

T18Status t18_wait_input_switch_generation(T18WaitInput *ctx,
                                           uint64_t new_generation)
{
    if (ctx == NULL || ctx->initialized == 0u || new_generation == 0u ||
        new_generation <= ctx->generation)
        return T18_ERR_ARGUMENT;

    ctx->generation = new_generation;
    ctx->phase = T18_PHASE_IDLE;
    ctx->logical_position = 0u;
    ctx->sentence_no = 0u;
    ctx->command_count = 0u;
    ctx->reveal_progress = 0u;
    ctx->reveal_total = 0u;
    ctx->held_mask = 0u;
    ctx->generation_switches += 1u;
    return T18_OK;
}

T18Status t18_wait_input_begin_wait(T18WaitInput *ctx,
                                    const T18WaitSpec *spec,
                                    T18Outcome *outcome)
{
    if (outcome == NULL)
        return T18_ERR_ARGUMENT;
    capture_before(outcome, ctx);
    if (ctx == NULL || ctx->initialized == 0u || spec == NULL)
        return T18_ERR_ARGUMENT;

    outcome->target_instance_id = ctx->instance_id;
    outcome->target_generation = ctx->generation;
    if (ctx->phase == T18_PHASE_NOT_READY ||
        ctx->phase == T18_PHASE_WAIT_CONFIRM) {
        finish_outcome(outcome, ctx, T18_ERR_STATE);
        return T18_ERR_STATE;
    }

    ctx->logical_position = spec->logical_position;
    ctx->sentence_no = spec->sentence_no;
    ctx->reveal_progress = 0u;
    ctx->reveal_total = spec->reveal_ticks;
    ctx->held_mask = 0u;
    ctx->phase = spec->reveal_ticks == 0u ? T18_PHASE_WAIT_CONFIRM
                                           : T18_PHASE_NOT_READY;
    finish_outcome(outcome, ctx, T18_OK);
    return T18_OK;
}

T18Status t18_wait_input_schedule(T18WaitInput *ctx, uint32_t elapsed_ticks,
                                  T18Outcome *outcome)
{
    uint32_t remaining;
    uint32_t step;

    if (outcome == NULL)
        return T18_ERR_ARGUMENT;
    capture_before(outcome, ctx);
    if (ctx == NULL || ctx->initialized == 0u)
        return T18_ERR_ARGUMENT;

    outcome->target_instance_id = ctx->instance_id;
    outcome->target_generation = ctx->generation;
    if (ctx->phase != T18_PHASE_NOT_READY) {
        finish_outcome(outcome, ctx, T18_OK);
        return T18_OK;
    }
    if (elapsed_ticks != 0u) {
        remaining = ctx->reveal_total - ctx->reveal_progress;
        step = elapsed_ticks < remaining ? elapsed_ticks : remaining;
        ctx->reveal_progress += step;
        if (ctx->reveal_progress == ctx->reveal_total)
            ctx->phase = T18_PHASE_WAIT_CONFIRM;
    }
    finish_outcome(outcome, ctx, T18_OK);
    return T18_OK;
}

T18Status t18_wait_input_dispatch(T18WaitInput *ctx,
                                  const T18InputEvent *event,
                                  T18Outcome *outcome)
{
    uint32_t bit;
    T18Status status;

    if (outcome == NULL)
        return T18_ERR_ARGUMENT;
    capture_before(outcome, ctx);
    if (ctx == NULL || ctx->initialized == 0u || event == NULL)
        return T18_ERR_ARGUMENT;

    outcome->target_instance_id = event->instance_id;
    outcome->target_generation = event->generation;

    if (event->instance_id != ctx->instance_id) {
        finish_outcome(outcome, ctx, T18_ERR_WRONG_INSTANCE);
        return T18_ERR_WRONG_INSTANCE;
    }
    if (event->generation != ctx->generation) {
        finish_outcome(outcome, ctx, T18_ERR_STALE_GENERATION);
        return T18_ERR_STALE_GENERATION;
    }
    if (event->edge != T18_EDGE_PRESS && event->edge != T18_EDGE_RELEASE &&
        event->edge != T18_EDGE_REPEAT) {
        finish_outcome(outcome, ctx, T18_ERR_INVALID_INPUT);
        return T18_ERR_INVALID_INPUT;
    }
    bit = legal_input_bit(event->source, event->code);
    if (bit == 0u) {
        finish_outcome(outcome, ctx, T18_ERR_INVALID_INPUT);
        return T18_ERR_INVALID_INPUT;
    }

    if (event->edge == T18_EDGE_REPEAT) {
        finish_outcome(outcome, ctx, T18_IGNORED_REPEAT);
        return T18_IGNORED_REPEAT;
    }
    if (event->edge == T18_EDGE_RELEASE) {
        if ((ctx->held_mask & bit) != 0u) {
            ctx->held_mask &= ~bit;
            finish_outcome(outcome, ctx, T18_RELEASED);
            return T18_RELEASED;
        }
        finish_outcome(outcome, ctx, T18_IGNORED_NOT_ACTIVE);
        return T18_IGNORED_NOT_ACTIVE;
    }

    if ((ctx->held_mask & bit) != 0u) {
        finish_outcome(outcome, ctx, T18_IGNORED_HELD);
        return T18_IGNORED_HELD;
    }

    if (ctx->phase == T18_PHASE_NOT_READY) {
        ctx->held_mask |= bit;
        ctx->reveal_progress = ctx->reveal_total;
        ctx->phase = T18_PHASE_WAIT_CONFIRM;
        outcome->consumed = 1u;
        outcome->accelerated = 1u;
        status = T18_ACCELERATED;
    } else if (ctx->phase == T18_PHASE_WAIT_CONFIRM) {
        if (ctx->logical_position == UINT32_MAX ||
            ctx->sentence_no == UINT32_MAX ||
            ctx->command_count == UINT32_MAX) {
            finish_outcome(outcome, ctx, T18_ERR_STATE);
            return T18_ERR_STATE;
        }
        ctx->held_mask |= bit;
        ctx->phase = T18_PHASE_ADVANCED;
        ctx->logical_position += 1u;
        ctx->sentence_no += 1u;
        ctx->command_count += 1u;
        outcome->consumed = 1u;
        outcome->advanced = 1u;
        status = T18_ADVANCED;
    } else {
        finish_outcome(outcome, ctx, T18_IGNORED_NOT_ACTIVE);
        return T18_IGNORED_NOT_ACTIVE;
    }

    finish_outcome(outcome, ctx, status);
    return status;
}
