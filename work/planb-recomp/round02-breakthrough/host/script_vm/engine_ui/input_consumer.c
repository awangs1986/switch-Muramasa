#include "input_consumer.h"

#include <string.h>

void input_init(InputConsumer *consumer)
{
    if (consumer == NULL)
        return;
    memset(consumer, 0, sizeof(*consumer));
    consumer->initialized = 1u;
}

static InputInstanceState *find_instance(InputConsumer *consumer,
                                         uint64_t instance_id)
{
    uint32_t i;

    if (consumer == NULL || consumer->initialized == 0u)
        return NULL;
    for (i = 0u; i < consumer->instance_count; ++i) {
        if (consumer->instances[i].instance_id == instance_id)
            return &consumer->instances[i];
    }
    return NULL;
}

const InputInstanceState *input_instance(const InputConsumer *consumer,
                                         uint64_t instance_id)
{
    uint32_t i;

    if (consumer == NULL || consumer->initialized == 0u)
        return NULL;
    for (i = 0u; i < consumer->instance_count; ++i) {
        if (consumer->instances[i].instance_id == instance_id)
            return &consumer->instances[i];
    }
    return NULL;
}

InputStatus input_bind_instance(InputConsumer *consumer, uint64_t instance_id,
                                uint64_t generation)
{
    InputInstanceState *instance;

    if (consumer == NULL || consumer->initialized == 0u ||
        instance_id == 0u || generation == 0u)
        return INPUT_ERR_ARGUMENT;
    if (find_instance(consumer, instance_id) != NULL)
        return INPUT_ERR_EXISTS;
    if (consumer->instance_count >= INPUT_MAX_INSTANCES)
        return INPUT_ERR_FULL;

    instance = &consumer->instances[consumer->instance_count];
    memset(instance, 0, sizeof(*instance));
    instance->instance_id = instance_id;
    instance->generation = generation;
    instance->selected_index = INPUT_NO_SELECTION;
    consumer->instance_count += 1u;
    return INPUT_OK;
}

static void bump_wait_epoch(InputInstanceState *instance)
{
    instance->wait_epoch += 1u;
    if (instance->wait_epoch == 0u)
        instance->wait_epoch = 1u;
}

static void clear_hold(InputInstanceState *instance)
{
    instance->hold_active = 0u;
    instance->hold_button = (uint32_t)INPUT_BUTTON_NONE;
    instance->hold_epoch = 0u;
}

static InputWait *top_wait(InputInstanceState *instance)
{
    if (instance->wait_depth == 0u)
        return NULL;
    return &instance->waits[instance->wait_depth - 1u];
}

static const InputWait *top_wait_const(const InputInstanceState *instance)
{
    if (instance->wait_depth == 0u)
        return NULL;
    return &instance->waits[instance->wait_depth - 1u];
}

static InputStatus validate_wait_spec(const InputWaitSpec *spec)
{
    if (spec == NULL)
        return INPUT_ERR_ARGUMENT;
    if (spec->kind == INPUT_WAIT_ADVANCE) {
        if (spec->option_count != 0u ||
            spec->focus_index >= INPUT_MAX_OPTIONS)
            return INPUT_ERR_ARGUMENT;
        return INPUT_OK;
    }
    if (spec->kind == INPUT_WAIT_MENU) {
        if (spec->option_count == 0u ||
            spec->option_count > INPUT_MAX_OPTIONS ||
            spec->focus_index >= spec->option_count)
            return INPUT_ERR_ARGUMENT;
        return INPUT_OK;
    }
    return INPUT_ERR_ARGUMENT;
}

InputStatus input_push_wait(InputConsumer *consumer, uint64_t instance_id,
                            uint64_t generation,
                            const InputWaitSpec *spec)
{
    InputInstanceState *instance;
    InputWait *wait;
    InputStatus status;

    if (consumer == NULL || consumer->initialized == 0u)
        return INPUT_ERR_ARGUMENT;
    status = validate_wait_spec(spec);
    if (status != INPUT_OK)
        return status;
    instance = find_instance(consumer, instance_id);
    if (instance == NULL)
        return INPUT_ERR_UNKNOWN_INSTANCE;
    if (instance->generation != generation)
        return INPUT_ERR_STALE_GENERATION;
    if (instance->wait_depth >= INPUT_MAX_WAIT_DEPTH)
        return INPUT_ERR_CAPACITY;

    wait = &instance->waits[instance->wait_depth];
    memset(wait, 0, sizeof(*wait));
    wait->kind = spec->kind;
    wait->tag = spec->tag;
    wait->auto_allowed = spec->auto_allowed != 0u ? 1u : 0u;
    if (spec->kind == INPUT_WAIT_MENU) {
        wait->option_count = spec->option_count;
        wait->focus_index = spec->focus_index;
        memcpy(wait->option_tags, spec->option_tags,
               sizeof(wait->option_tags));
    } else {
        wait->option_count = 0u;
        wait->focus_index = 0u;
    }
    instance->wait_depth += 1u;
    clear_hold(instance);
    bump_wait_epoch(instance);
    return INPUT_OK;
}

InputStatus input_clear_wait(InputConsumer *consumer, uint64_t instance_id,
                             uint64_t generation)
{
    InputInstanceState *instance = find_instance(consumer, instance_id);

    if (consumer == NULL || consumer->initialized == 0u)
        return INPUT_ERR_ARGUMENT;
    if (instance == NULL)
        return INPUT_ERR_UNKNOWN_INSTANCE;
    if (instance->generation != generation)
        return INPUT_ERR_STALE_GENERATION;
    instance->wait_depth = 0u;
    clear_hold(instance);
    bump_wait_epoch(instance);
    return INPUT_OK;
}

InputStatus input_set_auto_mode(InputConsumer *consumer, uint64_t instance_id,
                                uint64_t generation, int enabled)
{
    InputInstanceState *instance = find_instance(consumer, instance_id);

    if (consumer == NULL || consumer->initialized == 0u)
        return INPUT_ERR_ARGUMENT;
    if (instance == NULL)
        return INPUT_ERR_UNKNOWN_INSTANCE;
    if (instance->generation != generation)
        return INPUT_ERR_STALE_GENERATION;
    instance->auto_enabled = enabled != 0 ? 1u : 0u;
    clear_hold(instance);
    return INPUT_OK;
}

static int seen_contains(const InputConsumer *consumer,
                         uint64_t instance_id, uint64_t event_id)
{
    uint32_t i;

    for (i = 0u; i < INPUT_MAX_EVENT_IDS; ++i) {
        if (consumer->seen[i].event_id == event_id &&
            consumer->seen[i].instance_id == instance_id)
            return 1;
    }
    return 0;
}

static void seen_add(InputConsumer *consumer, uint64_t instance_id,
                     uint64_t event_id)
{
    uint32_t slot = consumer->next_seen_slot;

    consumer->seen[slot].instance_id = instance_id;
    consumer->seen[slot].event_id = event_id;
    consumer->next_seen_slot = (slot + 1u) % INPUT_MAX_EVENT_IDS;
}

static int event_kind_valid(InputEventKind kind)
{
    return kind == INPUT_EVENT_PRESS || kind == INPUT_EVENT_RELEASE ||
           kind == INPUT_EVENT_CANCEL || kind == INPUT_EVENT_MENU_BACK ||
           kind == INPUT_EVENT_TOUCH || kind == INPUT_EVENT_AUTO_ADVANCE;
}

static int button_valid(InputButton button)
{
    return button == INPUT_BUTTON_CONFIRM || button == INPUT_BUTTON_UP ||
           button == INPUT_BUTTON_DOWN;
}

static int press_valid_for_wait(const InputWait *wait, InputButton button)
{
    if (wait == NULL)
        return 0;
    if (wait->kind == INPUT_WAIT_ADVANCE)
        return button == INPUT_BUTTON_CONFIRM;
    if (wait->kind == INPUT_WAIT_MENU)
        return button == INPUT_BUTTON_CONFIRM || button == INPUT_BUTTON_UP ||
               button == INPUT_BUTTON_DOWN;
    return 0;
}

static void fill_outcome(const InputInstanceState *instance,
                         InputOutcome *outcome, InputStatus status,
                         uint32_t consumed, InputAction action,
                         uint32_t focus_before, uint32_t focus_after,
                         uint32_t epoch_before, uint32_t selected_index,
                         uint32_t selected_branch)
{
    const InputWait *top = instance != NULL ? top_wait_const(instance) : NULL;

    outcome->status = status;
    outcome->consumed = consumed;
    outcome->action = action;
    outcome->focus_before = focus_before;
    outcome->focus_after = focus_after;
    outcome->selected_index = selected_index;
    outcome->selected_branch = selected_branch;
    outcome->next_wait_kind = top != NULL ? top->kind : INPUT_WAIT_NONE;
    outcome->next_wait_tag = top != NULL ? top->tag : 0u;
    outcome->wait_epoch_before = epoch_before;
    outcome->wait_epoch_after =
        instance != NULL ? instance->wait_epoch : epoch_before;
}

InputStatus input_dispatch(InputConsumer *consumer, const InputEvent *event,
                           InputOutcome *outcome)
{
    InputInstanceState *instance;
    InputWait *wait;
    uint32_t focus_before;
    uint32_t epoch_before;
    InputStatus status = INPUT_OK;
    InputAction action = INPUT_ACTION_NONE;
    uint32_t consumed = 0u;
    uint32_t focus_after = 0u;
    uint32_t selected_index = INPUT_NO_SELECTION;
    uint32_t selected_branch = 0u;

    if (outcome == NULL)
        return INPUT_ERR_ARGUMENT;
    memset(outcome, 0, sizeof(*outcome));
    outcome->status = INPUT_ERR_ARGUMENT;
    outcome->selected_index = INPUT_NO_SELECTION;

    if (consumer == NULL || consumer->initialized == 0u || event == NULL)
        return INPUT_ERR_ARGUMENT;
    outcome->target_instance_id = event->instance_id;
    if (event->event_id == 0u || event->instance_id == 0u ||
        event->generation == 0u || !event_kind_valid(event->kind))
        return INPUT_ERR_ARGUMENT;
    if ((event->kind == INPUT_EVENT_PRESS ||
         event->kind == INPUT_EVENT_RELEASE) &&
        !button_valid(event->button))
        return INPUT_ERR_ARGUMENT;

    instance = find_instance(consumer, event->instance_id);
    if (instance == NULL) {
        outcome->status = INPUT_ERR_UNKNOWN_INSTANCE;
        return INPUT_ERR_UNKNOWN_INSTANCE;
    }
    if (instance->generation != event->generation) {
        outcome->status = INPUT_ERR_STALE_GENERATION;
        return INPUT_ERR_STALE_GENERATION;
    }
    if (seen_contains(consumer, event->instance_id, event->event_id)) {
        consumer->total_duplicates += 1u;
        outcome->status = INPUT_DUPLICATE;
        return INPUT_DUPLICATE;
    }

    wait = top_wait(instance);
    focus_before = wait != NULL ? wait->focus_index : 0u;
    focus_after = focus_before;
    epoch_before = instance->wait_epoch;

    switch (event->kind) {
    case INPUT_EVENT_PRESS:
        if (!press_valid_for_wait(wait, event->button)) {
            status = INPUT_NOT_APPLICABLE;
            break;
        }
        if (instance->hold_active != 0u) {
            status = INPUT_NOT_APPLICABLE;
            break;
        }
        instance->hold_active = 1u;
        instance->hold_button = (uint32_t)event->button;
        instance->hold_epoch = instance->wait_epoch;
        action = INPUT_ACTION_HOLD_START;
        consumed = 1u;
        break;

    case INPUT_EVENT_RELEASE:
        if (instance->hold_active == 0u ||
            instance->hold_button != (uint32_t)event->button) {
            status = INPUT_NOT_APPLICABLE;
            break;
        }
        if (instance->hold_epoch != instance->wait_epoch) {
            clear_hold(instance);
            status = INPUT_NOT_APPLICABLE;
            break;
        }
        clear_hold(instance);
        if (event->button == INPUT_BUTTON_CONFIRM) {
            if (wait == NULL) {
                status = INPUT_NOT_APPLICABLE;
                break;
            }
            if (wait->kind == INPUT_WAIT_ADVANCE) {
                instance->wait_depth -= 1u;
                instance->advance_count += 1u;
                bump_wait_epoch(instance);
                action = INPUT_ACTION_ADVANCE;
                consumed = 1u;
            } else if (wait->kind == INPUT_WAIT_MENU) {
                selected_index = wait->focus_index;
                selected_branch = wait->option_tags[selected_index];
                focus_after = selected_index;
                instance->selected_index = selected_index;
                instance->selected_branch = selected_branch;
                instance->wait_depth -= 1u;
                instance->select_count += 1u;
                bump_wait_epoch(instance);
                action = INPUT_ACTION_SELECT;
                consumed = 1u;
            } else {
                status = INPUT_NOT_APPLICABLE;
            }
        } else if (event->button == INPUT_BUTTON_UP ||
                   event->button == INPUT_BUTTON_DOWN) {
            if (wait == NULL || wait->kind != INPUT_WAIT_MENU) {
                status = INPUT_NOT_APPLICABLE;
                break;
            }
            if (event->button == INPUT_BUTTON_UP) {
                if (wait->focus_index > 0u)
                    wait->focus_index -= 1u;
            } else {
                if (wait->focus_index + 1u < wait->option_count)
                    wait->focus_index += 1u;
            }
            instance->highlight_count += 1u;
            focus_after = wait->focus_index;
            bump_wait_epoch(instance);
            action = INPUT_ACTION_HIGHLIGHT;
            consumed = 1u;
        } else {
            status = INPUT_NOT_APPLICABLE;
        }
        break;

    case INPUT_EVENT_CANCEL:
        if (instance->hold_active == 0u) {
            status = INPUT_NOT_APPLICABLE;
            break;
        }
        clear_hold(instance);
        instance->cancel_count += 1u;
        action = INPUT_ACTION_CANCEL_HOLD;
        consumed = 1u;
        break;

    case INPUT_EVENT_MENU_BACK:
        if (wait == NULL || wait->kind != INPUT_WAIT_MENU) {
            status = INPUT_NOT_APPLICABLE;
            break;
        }
        clear_hold(instance);
        instance->wait_depth -= 1u;
        instance->menu_back_count += 1u;
        bump_wait_epoch(instance);
        action = INPUT_ACTION_MENU_BACK;
        consumed = 1u;
        break;

    case INPUT_EVENT_TOUCH:
        if (wait == NULL || wait->kind != INPUT_WAIT_MENU) {
            status = INPUT_NOT_APPLICABLE;
            break;
        }
        if (event->option_index >= wait->option_count) {
            status = INPUT_NOT_APPLICABLE;
            break;
        }
        clear_hold(instance);
        wait->focus_index = event->option_index;
        selected_index = wait->focus_index;
        selected_branch = wait->option_tags[selected_index];
        focus_after = selected_index;
        instance->selected_index = selected_index;
        instance->selected_branch = selected_branch;
        instance->wait_depth -= 1u;
        instance->select_count += 1u;
        bump_wait_epoch(instance);
        action = INPUT_ACTION_SELECT;
        consumed = 1u;
        break;

    case INPUT_EVENT_AUTO_ADVANCE:
        if (wait == NULL || wait->kind != INPUT_WAIT_ADVANCE ||
            instance->auto_enabled == 0u || wait->auto_allowed == 0u) {
            status = INPUT_NOT_APPLICABLE;
            break;
        }
        clear_hold(instance);
        instance->wait_depth -= 1u;
        instance->advance_count += 1u;
        bump_wait_epoch(instance);
        action = INPUT_ACTION_AUTO_ADVANCE;
        consumed = 1u;
        break;

    default:
        status = INPUT_ERR_ARGUMENT;
        break;
    }

    if (consumed != 0u) {
        seen_add(consumer, event->instance_id, event->event_id);
        instance->consumed_events += 1u;
        consumer->total_consumed += 1u;
        fill_outcome(instance, outcome, INPUT_OK, 1u, action, focus_before,
                     focus_after, epoch_before, selected_index,
                     selected_branch);
        return INPUT_OK;
    }

    consumer->total_unconsumed += 1u;
    fill_outcome(instance, outcome, status, 0u, INPUT_ACTION_NONE,
                 focus_before, focus_after, epoch_before,
                 INPUT_NO_SELECTION, 0u);
    return status;
}
