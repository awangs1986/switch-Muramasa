#ifndef ENGINE_UI_MOTION_CONSUMER_H
#define ENGINE_UI_MOTION_CONSUMER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Pure C11 logical motion/transition consumer for ticket 30.
 *
 * All timing is supplied by the caller with monotonic logical ticks.  There is
 * no wall clock, frame timer, renderer, allocator, or device dependency.
 * Transforms are interpolated with deterministic Q16 integer math so x64 and
 * AArch64 produce identical samples.  A voice overlay shares the same logical
 * timeline but never shortens or extends animation duration; the wait gate is
 * released only when every animation is terminal and no voice is active.
 */

#define MOTION_MAX_ANIMATIONS 16u
#define MOTION_MAX_EVENTS 128u
#define MOTION_Q16_ONE 65536u

typedef enum MotionStatus {
    MOTION_OK = 0,
    MOTION_ERR_ARGUMENT = 1,
    MOTION_ERR_STATE = 2,
    MOTION_ERR_TIME = 3,
    MOTION_ERR_CAPACITY = 4,
    MOTION_ERR_NOT_FOUND = 5
} MotionStatus;

typedef enum MotionKind {
    MOTION_KIND_MOVE = 1,
    MOTION_KIND_FADE = 2,
    MOTION_KIND_MASK = 3
} MotionKind;

typedef enum MotionTerminal {
    MOTION_TERM_NONE = 0,
    MOTION_TERM_COMPLETED = 1,
    MOTION_TERM_INTERRUPTED = 2,
    MOTION_TERM_SKIPPED = 3
} MotionTerminal;

typedef enum MotionEventType {
    MOTION_EVENT_ANIMATION = 1,
    MOTION_EVENT_VOICE = 2,
    MOTION_EVENT_WAIT_RELEASE = 3
} MotionEventType;

typedef struct MotionRect {
    int32_t x;
    int32_t y;
    int32_t w; /* must be >= 0 */
    int32_t h; /* must be >= 0 */
} MotionRect;

/* One interpolated transform value.  Move uses x/y, fade uses alpha_q16,
 * mask uses mask (x/y/w/h); all fields are still interpolated and emitted. */
typedef struct MotionValues {
    int32_t x;
    int32_t y;
    uint32_t alpha_q16; /* 0..MOTION_Q16_ONE */
    MotionRect mask;
} MotionValues;

typedef struct MotionSpec {
    MotionKind kind;
    uint32_t layer;         /* draw/commit layer; smaller draws earlier */
    uint64_t start_tick;
    uint32_t duration_ticks; /* nonzero logical duration, never scaled */
    MotionValues from;
    MotionValues to;
} MotionSpec;

typedef struct MotionEvent {
    uint32_t sequence;      /* 1-based emission order */
    MotionEventType type;
    uint32_t id;            /* animation/voice id, or 0 for wait release */
    uint32_t layer;
    MotionTerminal terminal;
    uint64_t tick;          /* logical tick when this event became due */
} MotionEvent;

typedef struct MotionAnimation {
    uint32_t id;
    uint32_t order;         /* commit order assigned at add */
    MotionKind kind;
    uint32_t layer;
    uint64_t start_tick;
    uint32_t duration_ticks;
    uint64_t end_tick;
    MotionValues from;
    MotionValues to;
    uint8_t terminal;       /* MotionTerminal; NONE while active */
    uint64_t settled_tick;
    uint32_t frozen_elapsed; /* used only when INTERRUPTED */
} MotionAnimation;

typedef struct MotionVoice {
    uint8_t active;
    uint8_t terminal;
    uint32_t id;
    uint32_t layer;
    uint32_t order;
    uint32_t duration_ticks;
    uint64_t start_tick;
    uint64_t end_tick;
    uint64_t settled_tick;
} MotionVoice;

/* Fixed-capacity storage; treat fields as read-only after initialization and
 * use the functions below from a single logical owner. */
typedef struct MotionConsumer {
    uint64_t current_tick;
    uint32_t animation_count;
    uint32_t next_id;
    uint32_t next_order;
    uint32_t event_count;
    uint32_t wait_pending;
    uint32_t wait_released;
    uint64_t release_tick;
    MotionAnimation animations[MOTION_MAX_ANIMATIONS];
    MotionVoice voice;
    MotionEvent events[MOTION_MAX_EVENTS];
} MotionConsumer;

typedef struct MotionSample {
    uint32_t id;
    uint32_t layer;
    uint32_t order;
    MotionKind kind;
    uint8_t terminal;       /* MotionTerminal; NONE while active */
    uint64_t start_tick;
    uint64_t end_tick;
    uint64_t elapsed_ticks; /* clamped to duration; frozen when interrupted */
    uint32_t progress_q16;  /* 0..MOTION_Q16_ONE */
    MotionValues values;
} MotionSample;

typedef struct MotionSnapshot {
    uint32_t count;
    MotionSample items[MOTION_MAX_ANIMATIONS];
    uint8_t voice_active;
    uint8_t voice_terminal;
    uint32_t voice_id;
    uint32_t voice_layer;
    uint64_t voice_end_tick;
} MotionSnapshot;

MotionSpec motion_move_spec(uint32_t layer, uint64_t start_tick,
                            uint32_t duration_ticks, int32_t from_x,
                            int32_t from_y, int32_t to_x, int32_t to_y);
MotionSpec motion_fade_spec(uint32_t layer, uint64_t start_tick,
                            uint32_t duration_ticks, uint32_t from_alpha,
                            uint32_t to_alpha);
MotionSpec motion_mask_spec(uint32_t layer, uint64_t start_tick,
                            uint32_t duration_ticks, MotionRect from_mask,
                            MotionRect to_mask);

MotionStatus motion_init(MotionConsumer *consumer, uint64_t start_tick);

/* Add an animation starting at or after the current logical tick.  Ids are
 * assigned monotonically from 1; commit order is the add order. */
MotionStatus motion_add(MotionConsumer *consumer, const MotionSpec *spec,
                        uint32_t *out_id);

/* Attach one voice overlay to the current wait.  Its duration is independent
 * from animation durations; early natural end is reported with
 * motion_voice_end. */
MotionStatus motion_voice_start(MotionConsumer *consumer, uint32_t voice_id,
                                uint32_t layer, uint32_t duration_ticks);
MotionStatus motion_voice_end(MotionConsumer *consumer, uint32_t voice_id);

/* Advance logical time to target_tick (monotonic, may leap over boundaries).
 * Due animation/voice completions are emitted at their exact logical end tick
 * in (tick, layer, commit order) order.  Wait release is emitted once when the
 * final gate condition becomes true, stamped at that logical tick. */
MotionStatus motion_tick(MotionConsumer *consumer, uint64_t target_tick);

/* Freeze one/all active animations at the current logical tick.  Completion
 * is emitted once with INTERRUPTED; later ticks never change frozen samples. */
MotionStatus motion_interrupt(MotionConsumer *consumer, uint32_t animation_id);
MotionStatus motion_interrupt_all(MotionConsumer *consumer);

/* Explicit skip settles all active animations on their exact end frames without
 * changing declared durations, emits one SKIPPED completion per item in
 * (layer, commit order), skips active voice, and releases the wait at the
 * current tick.  No later tick emits a duplicate completion. */
MotionStatus motion_skip(MotionConsumer *consumer);

/* Snapshot at current_tick.  Items are ordered by (layer, commit order).
 * Terminal COMPLETED/SKIPPED samples hold the exact end frame, INTERRUPTED
 * samples hold the frozen interrupt frame, and active samples interpolate. */
MotionStatus motion_snapshot(const MotionConsumer *consumer,
                             MotionSnapshot *out_snapshot);

#ifdef __cplusplus
}
#endif

#endif
