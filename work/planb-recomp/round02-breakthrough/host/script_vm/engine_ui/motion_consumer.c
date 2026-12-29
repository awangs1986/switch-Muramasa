#include "motion_consumer.h"

#include <limits.h>
#include <string.h>

static MotionSpec base_spec(MotionKind kind, uint32_t layer,
                            uint64_t start_tick, uint32_t duration_ticks)
{
    MotionSpec spec;

    memset(&spec, 0, sizeof(spec));
    spec.kind = kind;
    spec.layer = layer;
    spec.start_tick = start_tick;
    spec.duration_ticks = duration_ticks;
    spec.from.alpha_q16 = MOTION_Q16_ONE;
    spec.to.alpha_q16 = MOTION_Q16_ONE;
    return spec;
}

MotionSpec motion_move_spec(uint32_t layer, uint64_t start_tick,
                            uint32_t duration_ticks, int32_t from_x,
                            int32_t from_y, int32_t to_x, int32_t to_y)
{
    MotionSpec spec = base_spec(MOTION_KIND_MOVE, layer, start_tick,
                                duration_ticks);

    spec.from.x = from_x;
    spec.from.y = from_y;
    spec.to.x = to_x;
    spec.to.y = to_y;
    return spec;
}

MotionSpec motion_fade_spec(uint32_t layer, uint64_t start_tick,
                            uint32_t duration_ticks, uint32_t from_alpha,
                            uint32_t to_alpha)
{
    MotionSpec spec = base_spec(MOTION_KIND_FADE, layer, start_tick,
                                duration_ticks);

    spec.from.alpha_q16 = from_alpha;
    spec.to.alpha_q16 = to_alpha;
    return spec;
}

MotionSpec motion_mask_spec(uint32_t layer, uint64_t start_tick,
                            uint32_t duration_ticks, MotionRect from_mask,
                            MotionRect to_mask)
{
    MotionSpec spec = base_spec(MOTION_KIND_MASK, layer, start_tick,
                                duration_ticks);

    spec.from.mask = from_mask;
    spec.to.mask = to_mask;
    return spec;
}

MotionStatus motion_init(MotionConsumer *consumer, uint64_t start_tick)
{
    if (consumer == NULL)
        return MOTION_ERR_ARGUMENT;
    memset(consumer, 0, sizeof(*consumer));
    consumer->current_tick = start_tick;
    consumer->next_id = 1u;
    consumer->next_order = 1u;
    consumer->wait_pending = 1u;
    return MOTION_OK;
}

static MotionStatus validate_spec(const MotionSpec *spec)
{
    if (spec == NULL)
        return MOTION_ERR_ARGUMENT;
    if (spec->kind != MOTION_KIND_MOVE && spec->kind != MOTION_KIND_FADE &&
        spec->kind != MOTION_KIND_MASK)
        return MOTION_ERR_ARGUMENT;
    if (spec->duration_ticks == 0u)
        return MOTION_ERR_TIME;
    if (spec->start_tick > UINT64_MAX - (uint64_t)spec->duration_ticks)
        return MOTION_ERR_TIME;
    if (spec->from.alpha_q16 > MOTION_Q16_ONE ||
        spec->to.alpha_q16 > MOTION_Q16_ONE)
        return MOTION_ERR_ARGUMENT;
    if (spec->from.mask.w < 0 || spec->from.mask.h < 0 ||
        spec->to.mask.w < 0 || spec->to.mask.h < 0)
        return MOTION_ERR_ARGUMENT;
    return MOTION_OK;
}

MotionStatus motion_add(MotionConsumer *consumer, const MotionSpec *spec,
                        uint32_t *out_id)
{
    MotionAnimation *animation;
    MotionStatus status;

    if (consumer == NULL)
        return MOTION_ERR_ARGUMENT;
    status = validate_spec(spec);
    if (status != MOTION_OK)
        return status;
    if (consumer->wait_pending == 0u)
        return MOTION_ERR_STATE;
    if (spec->start_tick < consumer->current_tick)
        return MOTION_ERR_TIME;
    if (consumer->animation_count >= MOTION_MAX_ANIMATIONS ||
        consumer->next_id == 0u || consumer->next_order == 0u)
        return MOTION_ERR_CAPACITY;

    animation = &consumer->animations[consumer->animation_count];
    memset(animation, 0, sizeof(*animation));
    animation->id = consumer->next_id;
    animation->order = consumer->next_order;
    animation->kind = spec->kind;
    animation->layer = spec->layer;
    animation->start_tick = spec->start_tick;
    animation->duration_ticks = spec->duration_ticks;
    animation->end_tick = spec->start_tick +
                          (uint64_t)spec->duration_ticks;
    animation->from = spec->from;
    animation->to = spec->to;
    animation->terminal = (uint8_t)MOTION_TERM_NONE;
    consumer->next_id += 1u;
    consumer->next_order += 1u;
    consumer->animation_count += 1u;
    if (out_id != NULL)
        *out_id = animation->id;
    return MOTION_OK;
}

MotionStatus motion_voice_start(MotionConsumer *consumer, uint32_t voice_id,
                                uint32_t layer, uint32_t duration_ticks)
{
    if (consumer == NULL)
        return MOTION_ERR_ARGUMENT;
    if (voice_id == 0u || duration_ticks == 0u)
        return MOTION_ERR_ARGUMENT;
    if (consumer->wait_pending == 0u)
        return MOTION_ERR_STATE;
    if (consumer->voice.active != 0u)
        return MOTION_ERR_STATE;
    if (consumer->current_tick > UINT64_MAX - (uint64_t)duration_ticks ||
        consumer->next_order == 0u)
        return MOTION_ERR_TIME;

    memset(&consumer->voice, 0, sizeof(consumer->voice));
    consumer->voice.active = 1u;
    consumer->voice.terminal = (uint8_t)MOTION_TERM_NONE;
    consumer->voice.id = voice_id;
    consumer->voice.layer = layer;
    consumer->voice.order = consumer->next_order;
    consumer->voice.duration_ticks = duration_ticks;
    consumer->voice.start_tick = consumer->current_tick;
    consumer->voice.end_tick = consumer->current_tick +
                               (uint64_t)duration_ticks;
    consumer->next_order += 1u;
    return MOTION_OK;
}

static MotionStatus emit_event(MotionConsumer *consumer,
                               MotionEventType type, uint32_t id,
                               uint32_t layer, MotionTerminal terminal,
                               uint64_t tick)
{
    MotionEvent *event;

    if (consumer->event_count >= MOTION_MAX_EVENTS)
        return MOTION_ERR_CAPACITY;
    event = &consumer->events[consumer->event_count];
    event->sequence = consumer->event_count + 1u;
    event->type = type;
    event->id = id;
    event->layer = layer;
    event->terminal = terminal;
    event->tick = tick;
    consumer->event_count += 1u;
    return MOTION_OK;
}

static int all_animations_terminal(const MotionConsumer *consumer)
{
    uint32_t i;

    for (i = 0u; i < consumer->animation_count; ++i) {
        if (consumer->animations[i].terminal ==
            (uint8_t)MOTION_TERM_NONE)
            return 0;
    }
    return 1;
}

static MotionStatus check_wait_release(MotionConsumer *consumer,
                                       uint64_t tick)
{
    MotionStatus status;

    if (consumer->wait_pending == 0u || consumer->wait_released != 0u)
        return MOTION_OK;
    if (!all_animations_terminal(consumer) || consumer->voice.active != 0u)
        return MOTION_OK;

    status = emit_event(consumer, MOTION_EVENT_WAIT_RELEASE, 0u, 0u,
                        MOTION_TERM_COMPLETED, tick);
    if (status != MOTION_OK)
        return status;
    consumer->wait_pending = 0u;
    consumer->wait_released = 1u;
    consumer->release_tick = tick;
    return MOTION_OK;
}

MotionStatus motion_voice_end(MotionConsumer *consumer, uint32_t voice_id)
{
    MotionStatus status;

    if (consumer == NULL)
        return MOTION_ERR_ARGUMENT;
    if (consumer->voice.active == 0u || consumer->voice.id != voice_id)
        return MOTION_ERR_NOT_FOUND;

    status = emit_event(consumer, MOTION_EVENT_VOICE, consumer->voice.id,
                        consumer->voice.layer, MOTION_TERM_COMPLETED,
                        consumer->current_tick);
    if (status != MOTION_OK)
        return status;
    consumer->voice.active = 0u;
    consumer->voice.terminal = (uint8_t)MOTION_TERM_COMPLETED;
    consumer->voice.settled_tick = consumer->current_tick;
    return check_wait_release(consumer, consumer->current_tick);
}

static int pick_item_at_tick(const MotionConsumer *consumer, uint64_t tick,
                             int *is_voice, uint32_t *best_index)
{
    uint32_t best_layer = 0u;
    uint32_t best_order = 0u;
    int found = 0;
    uint32_t i;

    for (i = 0u; i < consumer->animation_count; ++i) {
        const MotionAnimation *animation = &consumer->animations[i];
        if (animation->terminal != (uint8_t)MOTION_TERM_NONE ||
            animation->end_tick != tick)
            continue;
        if (!found || animation->layer < best_layer ||
            (animation->layer == best_layer &&
             animation->order < best_order)) {
            found = 1;
            *is_voice = 0;
            *best_index = i;
            best_layer = animation->layer;
            best_order = animation->order;
        }
    }
    if (consumer->voice.active != 0u &&
        consumer->voice.end_tick == tick) {
        if (!found || consumer->voice.layer < best_layer ||
            (consumer->voice.layer == best_layer &&
             consumer->voice.order < best_order)) {
            found = 1;
            *is_voice = 1;
            *best_index = 0u;
            best_layer = consumer->voice.layer;
            best_order = consumer->voice.order;
        }
    }
    return found;
}

MotionStatus motion_tick(MotionConsumer *consumer, uint64_t target_tick)
{
    if (consumer == NULL)
        return MOTION_ERR_ARGUMENT;
    if (target_tick < consumer->current_tick)
        return MOTION_ERR_TIME;

    for (;;) {
        uint64_t next_tick = UINT64_MAX;
        uint32_t i;

        for (i = 0u; i < consumer->animation_count; ++i) {
            const MotionAnimation *animation = &consumer->animations[i];
            if (animation->terminal == (uint8_t)MOTION_TERM_NONE &&
                animation->end_tick <= target_tick &&
                animation->end_tick < next_tick)
                next_tick = animation->end_tick;
        }
        if (consumer->voice.active != 0u &&
            consumer->voice.end_tick <= target_tick &&
            consumer->voice.end_tick < next_tick)
            next_tick = consumer->voice.end_tick;
        if (next_tick == UINT64_MAX)
            break;

        for (;;) {
            int is_voice = 0;
            uint32_t index = 0u;
            MotionStatus status;

            if (!pick_item_at_tick(consumer, next_tick, &is_voice, &index))
                break;

            if (is_voice) {
                status = emit_event(
                    consumer, MOTION_EVENT_VOICE, consumer->voice.id,
                    consumer->voice.layer, MOTION_TERM_COMPLETED, next_tick);
                if (status != MOTION_OK)
                    return status;
                consumer->voice.active = 0u;
                consumer->voice.terminal = (uint8_t)MOTION_TERM_COMPLETED;
                consumer->voice.settled_tick = next_tick;
            } else {
                MotionAnimation *animation = &consumer->animations[index];
                status = emit_event(
                    consumer, MOTION_EVENT_ANIMATION, animation->id,
                    animation->layer, MOTION_TERM_COMPLETED, next_tick);
                if (status != MOTION_OK)
                    return status;
                animation->terminal = (uint8_t)MOTION_TERM_COMPLETED;
                animation->settled_tick = next_tick;
            }
        }

        {
            MotionStatus status = check_wait_release(consumer, next_tick);
            if (status != MOTION_OK)
                return status;
        }
    }

    consumer->current_tick = target_tick;
    return check_wait_release(consumer, target_tick);
}

static uint32_t frozen_elapsed_at(const MotionAnimation *animation,
                                  uint64_t current_tick)
{
    uint64_t elapsed;

    if (current_tick <= animation->start_tick)
        return 0u;
    elapsed = current_tick - animation->start_tick;
    if (elapsed >= (uint64_t)animation->duration_ticks)
        return animation->duration_ticks;
    return (uint32_t)elapsed;
}

MotionStatus motion_interrupt(MotionConsumer *consumer, uint32_t animation_id)
{
    uint32_t i;
    MotionStatus status;

    if (consumer == NULL)
        return MOTION_ERR_ARGUMENT;
    for (i = 0u; i < consumer->animation_count; ++i) {
        MotionAnimation *animation = &consumer->animations[i];
        if (animation->id != animation_id)
            continue;
        if (animation->terminal != (uint8_t)MOTION_TERM_NONE)
            return MOTION_ERR_STATE;
        status = emit_event(consumer, MOTION_EVENT_ANIMATION, animation->id,
                            animation->layer, MOTION_TERM_INTERRUPTED,
                            consumer->current_tick);
        if (status != MOTION_OK)
            return status;
        animation->frozen_elapsed =
            frozen_elapsed_at(animation, consumer->current_tick);
        animation->terminal = (uint8_t)MOTION_TERM_INTERRUPTED;
        animation->settled_tick = consumer->current_tick;
        return check_wait_release(consumer, consumer->current_tick);
    }
    return MOTION_ERR_NOT_FOUND;
}

static int find_next_active_animation(const MotionConsumer *consumer,
                                      uint32_t *out_index)
{
    uint32_t best_layer = 0u;
    uint32_t best_order = 0u;
    int found = 0;
    uint32_t i;

    for (i = 0u; i < consumer->animation_count; ++i) {
        const MotionAnimation *animation = &consumer->animations[i];
        if (animation->terminal != (uint8_t)MOTION_TERM_NONE)
            continue;
        if (!found || animation->layer < best_layer ||
            (animation->layer == best_layer &&
             animation->order < best_order)) {
            found = 1;
            *out_index = i;
            best_layer = animation->layer;
            best_order = animation->order;
        }
    }
    return found;
}

MotionStatus motion_interrupt_all(MotionConsumer *consumer)
{
    uint32_t processed = 0u;
    uint32_t index = 0u;
    MotionStatus status;

    if (consumer == NULL)
        return MOTION_ERR_ARGUMENT;
    while (find_next_active_animation(consumer, &index)) {
        MotionAnimation *animation = &consumer->animations[index];
        status = emit_event(consumer, MOTION_EVENT_ANIMATION, animation->id,
                            animation->layer, MOTION_TERM_INTERRUPTED,
                            consumer->current_tick);
        if (status != MOTION_OK)
            return status;
        animation->frozen_elapsed =
            frozen_elapsed_at(animation, consumer->current_tick);
        animation->terminal = (uint8_t)MOTION_TERM_INTERRUPTED;
        animation->settled_tick = consumer->current_tick;
        processed += 1u;
    }
    if (processed == 0u)
        return MOTION_ERR_STATE;
    return check_wait_release(consumer, consumer->current_tick);
}

MotionStatus motion_skip(MotionConsumer *consumer)
{
    uint32_t active_count = 0u;
    uint32_t i;
    uint32_t index = 0u;
    MotionStatus status;

    if (consumer == NULL)
        return MOTION_ERR_ARGUMENT;
    for (i = 0u; i < consumer->animation_count; ++i) {
        if (consumer->animations[i].terminal ==
            (uint8_t)MOTION_TERM_NONE)
            active_count += 1u;
    }
    if (active_count == 0u && consumer->voice.active == 0u)
        return MOTION_ERR_STATE;
    if (consumer->event_count + active_count +
            (consumer->voice.active != 0u ? 1u : 0u) + 1u >
        MOTION_MAX_EVENTS)
        return MOTION_ERR_CAPACITY;

    while (find_next_active_animation(consumer, &index)) {
        MotionAnimation *animation = &consumer->animations[index];
        status = emit_event(consumer, MOTION_EVENT_ANIMATION, animation->id,
                            animation->layer, MOTION_TERM_SKIPPED,
                            consumer->current_tick);
        if (status != MOTION_OK)
            return status;
        animation->terminal = (uint8_t)MOTION_TERM_SKIPPED;
        animation->settled_tick = consumer->current_tick;
        animation->frozen_elapsed = 0u;
    }
    if (consumer->voice.active != 0u) {
        status = emit_event(consumer, MOTION_EVENT_VOICE,
                            consumer->voice.id, consumer->voice.layer,
                            MOTION_TERM_SKIPPED, consumer->current_tick);
        if (status != MOTION_OK)
            return status;
        consumer->voice.active = 0u;
        consumer->voice.terminal = (uint8_t)MOTION_TERM_SKIPPED;
        consumer->voice.settled_tick = consumer->current_tick;
    }
    return check_wait_release(consumer, consumer->current_tick);
}

static int32_t interpolate_i32(int32_t from, int32_t to, uint32_t progress)
{
    int64_t difference = (int64_t)to - (int64_t)from;
    int64_t value = (int64_t)from +
                    (difference * (int64_t)progress) /
                        (int64_t)MOTION_Q16_ONE;

    if (value > (int64_t)INT32_MAX)
        return INT32_MAX;
    if (value < (int64_t)INT32_MIN)
        return INT32_MIN;
    return (int32_t)value;
}

static uint32_t interpolate_u32(uint32_t from, uint32_t to,
                                uint32_t progress)
{
    int64_t difference = (int64_t)to - (int64_t)from;
    int64_t value = (int64_t)from +
                    (difference * (int64_t)progress) /
                        (int64_t)MOTION_Q16_ONE;

    if (value < 0)
        return 0u;
    if (value > (int64_t)UINT32_MAX)
        return UINT32_MAX;
    return (uint32_t)value;
}

static MotionValues interpolate_values(const MotionValues *from,
                                       const MotionValues *to,
                                       uint32_t progress)
{
    MotionValues value;

    value.x = interpolate_i32(from->x, to->x, progress);
    value.y = interpolate_i32(from->y, to->y, progress);
    value.alpha_q16 = interpolate_u32(from->alpha_q16, to->alpha_q16,
                                      progress);
    value.mask.x = interpolate_i32(from->mask.x, to->mask.x, progress);
    value.mask.y = interpolate_i32(from->mask.y, to->mask.y, progress);
    value.mask.w = interpolate_i32(from->mask.w, to->mask.w, progress);
    value.mask.h = interpolate_i32(from->mask.h, to->mask.h, progress);
    return value;
}

MotionStatus motion_snapshot(const MotionConsumer *consumer,
                             MotionSnapshot *out_snapshot)
{
    uint8_t chosen[MOTION_MAX_ANIMATIONS];
    uint32_t output_index;
    uint32_t i;

    if (consumer == NULL || out_snapshot == NULL)
        return MOTION_ERR_ARGUMENT;
    memset(out_snapshot, 0, sizeof(*out_snapshot));
    memset(chosen, 0, sizeof(chosen));

    for (output_index = 0u; output_index < consumer->animation_count;
         ++output_index) {
        uint32_t best_index = 0u;
        uint32_t best_layer = 0u;
        uint32_t best_order = 0u;
        int found = 0;
        const MotionAnimation *animation;
        MotionSample *sample;
        uint64_t elapsed;
        uint32_t progress;

        for (i = 0u; i < consumer->animation_count; ++i) {
            const MotionAnimation *candidate = &consumer->animations[i];
            if (chosen[i])
                continue;
            if (!found || candidate->layer < best_layer ||
                (candidate->layer == best_layer &&
                 candidate->order < best_order)) {
                found = 1;
                best_index = i;
                best_layer = candidate->layer;
                best_order = candidate->order;
            }
        }
        chosen[best_index] = 1u;
        animation = &consumer->animations[best_index];
        sample = &out_snapshot->items[output_index];

        if (animation->terminal == (uint8_t)MOTION_TERM_COMPLETED ||
            animation->terminal == (uint8_t)MOTION_TERM_SKIPPED) {
            elapsed = (uint64_t)animation->duration_ticks;
        } else if (animation->terminal ==
                   (uint8_t)MOTION_TERM_INTERRUPTED) {
            elapsed = (uint64_t)animation->frozen_elapsed;
        } else if (consumer->current_tick <= animation->start_tick) {
            elapsed = 0u;
        } else {
            elapsed = consumer->current_tick - animation->start_tick;
            if (elapsed > (uint64_t)animation->duration_ticks)
                elapsed = (uint64_t)animation->duration_ticks;
        }
        progress = (uint32_t)((elapsed * (uint64_t)MOTION_Q16_ONE) /
                              (uint64_t)animation->duration_ticks);

        sample->id = animation->id;
        sample->layer = animation->layer;
        sample->order = animation->order;
        sample->kind = animation->kind;
        sample->terminal = animation->terminal;
        sample->start_tick = animation->start_tick;
        sample->end_tick = animation->end_tick;
        sample->elapsed_ticks = elapsed;
        sample->progress_q16 = progress;
        sample->values = interpolate_values(&animation->from,
                                            &animation->to, progress);
        out_snapshot->count += 1u;
    }

    out_snapshot->voice_active = consumer->voice.active;
    out_snapshot->voice_terminal = consumer->voice.terminal;
    out_snapshot->voice_id = consumer->voice.id;
    out_snapshot->voice_layer = consumer->voice.layer;
    out_snapshot->voice_end_tick = consumer->voice.end_tick;
    return MOTION_OK;
}
