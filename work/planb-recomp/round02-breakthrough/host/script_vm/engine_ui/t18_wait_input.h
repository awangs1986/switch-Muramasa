#ifndef ENGINE_UI_T18_WAIT_INPUT_H
#define ENGINE_UI_T18_WAIT_INPUT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Pure C11 TypeBeginHIO wait/input state machine for ticket 18.
 *
 * The machine makes the display phase explicit:
 *   NOT_READY     - typewriter/fade-in is still running;
 *   WAIT_CONFIRM  - display is complete and exactly one legal input edge may
 *                   commit the advance.
 *
 * A legal activation edge while NOT_READY only accelerates the display to
 * WAIT_CONFIRM.  It never skips the current sentence or changes the logical
 * position, sentence number, or command count.  Only a fresh activation edge
 * delivered in WAIT_CONFIRM advances once; that transition latches the
 * machine in ADVANCED until the next TypeBeginHIO wait begins.
 *
 * The four accepted source/code pairs are gamepad A, touch click, keyboard
 * confirm, and mouse left.  Press edges are level-tracked per source so held
 * presses and auto-repeat events cannot chain into a second confirmation.
 * Scheduling is caller-driven with logical ticks and never auto-advances.
 *
 * Every state is a caller-owned, fixed-size instance.  There is no allocator,
 * wall clock, device, filesystem, or global mutable state.  Events carry both
 * an instance id and a scene generation; mismatched events leave the context
 * byte-for-byte unchanged.
 */

typedef enum T18Phase {
    T18_PHASE_IDLE = 0,
    T18_PHASE_NOT_READY = 1,
    T18_PHASE_WAIT_CONFIRM = 2,
    T18_PHASE_ADVANCED = 3
} T18Phase;

typedef enum T18Status {
    T18_OK = 0,
    T18_ACCELERATED = 1,
    T18_ADVANCED = 2,
    T18_RELEASED = 3,
    T18_IGNORED_NOT_ACTIVE = 4,
    T18_IGNORED_HELD = 5,
    T18_IGNORED_REPEAT = 6,
    T18_ERR_ARGUMENT = 7,
    T18_ERR_STATE = 8,
    T18_ERR_WRONG_INSTANCE = 9,
    T18_ERR_STALE_GENERATION = 10,
    T18_ERR_INVALID_INPUT = 11
} T18Status;

typedef enum T18InputSource {
    T18_SOURCE_GAMEPAD = 1,
    T18_SOURCE_TOUCH = 2,
    T18_SOURCE_KEYBOARD = 3,
    T18_SOURCE_MOUSE = 4
} T18InputSource;

typedef enum T18InputCode {
    T18_CODE_NONE = 0,
    T18_CODE_GAMEPAD_A = 1,
    T18_CODE_TOUCH_CLICK = 2,
    T18_CODE_KEY_CONFIRM = 3,
    T18_CODE_MOUSE_LEFT = 4
} T18InputCode;

typedef enum T18InputEdge {
    T18_EDGE_PRESS = 1,
    T18_EDGE_RELEASE = 2,
    T18_EDGE_REPEAT = 3
} T18InputEdge;

typedef struct T18WaitSpec {
    uint32_t logical_position; /* VM logical position while this wait is active */
    uint32_t sentence_no;      /* current sentence number while waiting */
    uint32_t reveal_ticks;     /* 0 means already ready; >0 starts NOT_READY */
} T18WaitSpec;

typedef struct T18InputEvent {
    uint64_t instance_id;      /* must match the target context */
    uint64_t generation;       /* must match the target scene generation */
    T18InputSource source;
    T18InputCode code;
    T18InputEdge edge;
} T18InputEvent;

/* Read-only snapshot plus transition details; callers may inspect the context
 * itself, but all mutation goes through the functions below. */
typedef struct T18WaitInput {
    uint32_t initialized;
    uint64_t instance_id;
    uint64_t generation;
    T18Phase phase;
    uint32_t logical_position;
    uint32_t sentence_no;
    uint32_t command_count;
    uint32_t reveal_progress;
    uint32_t reveal_total;
    uint32_t held_mask;
    uint32_t generation_switches;
} T18WaitInput;

typedef struct T18Outcome {
    T18Status status;
    T18Phase phase_before;
    T18Phase phase_after;
    uint32_t consumed;       /* 1 only for ACCELERATED or ADVANCED */
    uint32_t accelerated;    /* NOT_READY press completed the display */
    uint32_t advanced;       /* WAIT_CONFIRM press committed one advance */
    uint32_t reveal_progress_before;
    uint32_t reveal_progress_after;
    uint32_t logical_position_before;
    uint32_t logical_position_after;
    uint32_t sentence_no_before;
    uint32_t sentence_no_after;
    uint32_t command_count_before;
    uint32_t command_count_after;
    uint64_t target_instance_id;
    uint64_t target_generation;
} T18Outcome;

/* Initialize an independent instance.  Both ids must be nonzero. */
T18Status t18_wait_input_init(T18WaitInput *ctx, uint64_t instance_id,
                              uint64_t generation);

/* Switch to a strictly newer scene generation.  The new scene starts idle
 * with fresh position/sentence/command/reveal state and no held inputs.  The
 * instance id is preserved. */
T18Status t18_wait_input_switch_generation(T18WaitInput *ctx,
                                           uint64_t new_generation);

/* Begin one TypeBeginHIO wait.  Allowed from IDLE or ADVANCED; beginning while
 * NOT_READY/WAIT_CONFIRM is rejected without touching the context.  The
 * command count is cumulative and survives starting a later wait. */
T18Status t18_wait_input_begin_wait(T18WaitInput *ctx,
                                    const T18WaitSpec *spec,
                                    T18Outcome *outcome);

/* Caller-driven scheduling while a wait is active.  In NOT_READY, logical
 * ticks advance only the display reveal until WAIT_CONFIRM.  In every other
 * phase this function performs no context write and never advances. */
T18Status t18_wait_input_schedule(T18WaitInput *ctx, uint32_t elapsed_ticks,
                                  T18Outcome *outcome);

/* Dispatch one source event.  Structurally malformed, wrong-instance,
 * stale-generation, and unsupported source/code events never write to ctx.
 * Held repeat edges and release edges never advance the command. */
T18Status t18_wait_input_dispatch(T18WaitInput *ctx,
                                  const T18InputEvent *event,
                                  T18Outcome *outcome);

#ifdef __cplusplus
}
#endif

#endif
