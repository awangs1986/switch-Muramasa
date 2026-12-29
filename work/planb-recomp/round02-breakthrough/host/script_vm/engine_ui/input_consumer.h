#ifndef ENGINE_UI_INPUT_CONSUMER_H
#define ENGINE_UI_INPUT_CONSUMER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Pure C11 logical input consumer for ticket 31.
 *
 * It models press/hold/release/cancel, menu focus/confirm/back, touch option
 * selection, and auto-advance without any device, clock, or networking call.
 * Inputs are caller-injected logical events tagged with a target instance and
 * generation.  Only the addressed instance may change.  Every consumed event
 * is recorded by (instance_id, event_id) so replaying it is a no-op.
 *
 * Press arms a hold; release commits the action once; repeated presses while
 * held are rejected and cancel clears the hold without advancing.  Direction
 * movement changes menu focus, confirm selects the focused option branch, and
 * menu-back pops only the top menu wait.  Auto-advance only fires on an
 * ADVANCE wait with auto allowed and enabled, and invalidates any held press.
 */

#define INPUT_MAX_INSTANCES 8u
#define INPUT_MAX_OPTIONS 8u
#define INPUT_MAX_WAIT_DEPTH 4u
#define INPUT_MAX_EVENT_IDS 256u
#define INPUT_NO_SELECTION 0xFFFFFFFFu

typedef enum InputStatus {
    INPUT_OK = 0,
    INPUT_DUPLICATE = 1,
    INPUT_NOT_APPLICABLE = 2,
    INPUT_ERR_ARGUMENT = 3,
    INPUT_ERR_CAPACITY = 4,
    INPUT_ERR_FULL = 5,
    INPUT_ERR_UNKNOWN_INSTANCE = 6,
    INPUT_ERR_STALE_GENERATION = 7,
    INPUT_ERR_EXISTS = 8
} InputStatus;

typedef enum InputWaitKind {
    INPUT_WAIT_NONE = 0,
    INPUT_WAIT_ADVANCE = 1,
    INPUT_WAIT_MENU = 2
} InputWaitKind;

typedef enum InputEventKind {
    INPUT_EVENT_PRESS = 1,
    INPUT_EVENT_RELEASE = 2,
    INPUT_EVENT_CANCEL = 3,
    INPUT_EVENT_MENU_BACK = 4,
    INPUT_EVENT_TOUCH = 5,
    INPUT_EVENT_AUTO_ADVANCE = 6
} InputEventKind;

typedef enum InputButton {
    INPUT_BUTTON_NONE = 0,
    INPUT_BUTTON_CONFIRM = 1,
    INPUT_BUTTON_UP = 2,
    INPUT_BUTTON_DOWN = 3
} InputButton;

typedef enum InputAction {
    INPUT_ACTION_NONE = 0,
    INPUT_ACTION_HOLD_START = 1,
    INPUT_ACTION_ADVANCE = 2,
    INPUT_ACTION_HIGHLIGHT = 3,
    INPUT_ACTION_SELECT = 4,
    INPUT_ACTION_MENU_BACK = 5,
    INPUT_ACTION_CANCEL_HOLD = 6,
    INPUT_ACTION_AUTO_ADVANCE = 7
} InputAction;

typedef struct InputWaitSpec {
    InputWaitKind kind;       /* ADVANCE or MENU */
    uint32_t tag;             /* opaque engine wait tag */
    uint32_t auto_allowed;    /* nonzero allows auto-advance on this wait */
    uint32_t option_count;    /* MENU: 1..INPUT_MAX_OPTIONS */
    uint32_t focus_index;     /* MENU: < option_count */
    uint32_t option_tags[INPUT_MAX_OPTIONS];
} InputWaitSpec;

typedef struct InputWait {
    InputWaitKind kind;
    uint32_t tag;
    uint32_t auto_allowed;
    uint32_t option_count;
    uint32_t focus_index;
    uint32_t option_tags[INPUT_MAX_OPTIONS];
} InputWait;

typedef struct InputEvent {
    uint64_t event_id;        /* nonzero, unique per target instance */
    uint64_t instance_id;
    uint64_t generation;
    InputEventKind kind;
    InputButton button;       /* PRESS/RELEASE: CONFIRM, UP, or DOWN */
    uint32_t option_index;    /* TOUCH: menu option index */
    uint64_t tick;            /* caller logical tick, never a clock */
} InputEvent;

typedef struct InputInstanceState {
    uint64_t instance_id;
    uint64_t generation;
    uint32_t wait_depth;
    InputWait waits[INPUT_MAX_WAIT_DEPTH];
    uint32_t auto_enabled;
    uint32_t wait_epoch;
    uint32_t hold_active;
    uint32_t hold_button;
    uint32_t hold_epoch;
    uint32_t selected_branch;
    uint32_t selected_index;
    uint32_t advance_count;
    uint32_t select_count;
    uint32_t highlight_count;
    uint32_t menu_back_count;
    uint32_t cancel_count;
    uint32_t consumed_events;
} InputInstanceState;

typedef struct InputSeenEntry {
    uint64_t instance_id;
    uint64_t event_id;
} InputSeenEntry;

typedef struct InputConsumer {
    uint32_t initialized;
    uint32_t instance_count;
    uint32_t next_seen_slot;
    uint32_t total_consumed;
    uint32_t total_duplicates;
    uint32_t total_unconsumed;
    InputSeenEntry seen[INPUT_MAX_EVENT_IDS];
    InputInstanceState instances[INPUT_MAX_INSTANCES];
} InputConsumer;

typedef struct InputOutcome {
    InputStatus status;
    uint32_t consumed;          /* exactly 1 for an accepted event, else 0 */
    InputAction action;
    uint32_t focus_before;
    uint32_t focus_after;
    uint32_t selected_index;    /* INPUT_NO_SELECTION unless SELECT */
    uint32_t selected_branch;
    InputWaitKind next_wait_kind;
    uint32_t next_wait_tag;
    uint32_t wait_epoch_before;
    uint32_t wait_epoch_after;
    uint64_t target_instance_id;
} InputOutcome;

void input_init(InputConsumer *consumer);

InputStatus input_bind_instance(InputConsumer *consumer, uint64_t instance_id,
                                uint64_t generation);
const InputInstanceState *input_instance(const InputConsumer *consumer,
                                         uint64_t instance_id);

/* Push a logical wait.  The top wait is the one that consumes input; a menu
 * can sit on top of an advance wait so menu-back restores the parent wait. */
InputStatus input_push_wait(InputConsumer *consumer, uint64_t instance_id,
                            uint64_t generation,
                            const InputWaitSpec *spec);
InputStatus input_clear_wait(InputConsumer *consumer, uint64_t instance_id,
                             uint64_t generation);
InputStatus input_set_auto_mode(InputConsumer *consumer, uint64_t instance_id,
                                uint64_t generation, int enabled);

/* Dispatch one logical event to its target instance.  Event ids already
 * consumed for that instance are rejected as duplicates.  A failed event never
 * changes any instance. */
InputStatus input_dispatch(InputConsumer *consumer, const InputEvent *event,
                           InputOutcome *outcome);

#ifdef __cplusplus
}
#endif

#endif
