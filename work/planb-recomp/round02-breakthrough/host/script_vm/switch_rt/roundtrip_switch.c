#include "roundtrip_switch.h"

#include <string.h>

#define RSW_MACHINE_MAGIC 0x5253574Du

static const uint64_t RSW_FNV_OFFSET = 14695981039346656037ull;
static const uint64_t RSW_FNV_PRIME = 1099511628211ull;

static int machine_ready(const RswMachine *machine)
{
    return machine != NULL && machine->magic == RSW_MACHINE_MAGIC;
}

static int reason_valid(RswSwitchReason reason)
{
    switch (reason) {
    case RSW_SWITCH_UNSUPPORTED_OPCODE:
    case RSW_SWITCH_TYPE_CHANGE:
    case RSW_SWITCH_RESOURCE_FAILURE:
    case RSW_SWITCH_ENTRY_NO_RECOVERY_POINT:
        return 1;
    default:
        return 0;
    }
}

static int kind_valid(RswCommandKind kind)
{
    switch (kind) {
    case RSW_CMD_TEXT:
    case RSW_CMD_VOICE:
    case RSW_CMD_LAYER:
    case RSW_CMD_FLAG:
    case RSW_CMD_SAVE:
    case RSW_CMD_INPUT:
        return 1;
    default:
        return 0;
    }
}

static int phase_valid(RswCommandPhase phase)
{
    switch (phase) {
    case RSW_CMD_PHASE_COMMITTED:
    case RSW_CMD_PHASE_PENDING:
    case RSW_CMD_PHASE_REJECTED:
    case RSW_CMD_PHASE_UNKNOWN:
    case RSW_CMD_PHASE_FAILED:
        return 1;
    default:
        return 0;
    }
}

static int phase_unresolved(RswCommandPhase phase)
{
    return phase == RSW_CMD_PHASE_PENDING || phase == RSW_CMD_PHASE_UNKNOWN;
}

static int phase_terminal(RswCommandPhase phase)
{
    return phase == RSW_CMD_PHASE_COMMITTED ||
           phase == RSW_CMD_PHASE_REJECTED ||
           phase == RSW_CMD_PHASE_FAILED;
}

static int origin_fields_equal(const RswOrigin *a, const RswOrigin *b)
{
    return a->script_id == b->script_id &&
           a->script_version == b->script_version &&
           a->source_offset == b->source_offset &&
           a->converted_offset == b->converted_offset &&
           a->statement_no == b->statement_no;
}

int rsw_origin_valid(const RswOrigin *origin)
{
    if (origin == NULL) {
        return 0;
    }
    if (origin->script_id == 0u || origin->script_version == 0u ||
        origin->statement_no == 0u) {
        return 0;
    }
    if (origin->source_offset > origin->converted_offset) {
        return 0;
    }
    return 1;
}

int rsw_origin_equal(const RswOrigin *a, const RswOrigin *b)
{
    if (a == NULL || b == NULL) {
        return 0;
    }
    return origin_fields_equal(a, b);
}

void rsw_state_init(RswState *state, uint64_t instance_id, uint64_t generation,
                    const RswOrigin *origin)
{
    if (state == NULL) {
        return;
    }
    memset(state, 0, sizeof(*state));
    state->instance_id = instance_id;
    state->generation = generation;
    if (origin != NULL) {
        state->cursor = *origin;
    }
}

RswStatus rsw_validate_state(const RswState *state)
{
    uint32_t i;
    uint32_t j;

    if (state == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    if (state->instance_id == 0u || state->generation == 0u) {
        return RSW_ERR_INVALID_STATE;
    }
    if (!rsw_origin_valid(&state->cursor)) {
        return RSW_ERR_INVALID_ORIGIN;
    }
    if (state->frame_count > RSW_MAX_FRAMES ||
        state->global_count > RSW_MAX_GLOBALS) {
        return RSW_ERR_INVALID_STATE;
    }

    for (i = 0u; i < state->global_count; ++i) {
        if (state->globals[i].id == 0u || state->globals[i].type_tag == 0u) {
            return RSW_ERR_INVALID_STATE;
        }
        for (j = 0u; j < i; ++j) {
            if (state->globals[j].id == state->globals[i].id) {
                return RSW_ERR_INVALID_STATE;
            }
        }
    }

    for (i = 0u; i < state->frame_count; ++i) {
        const RswFrame *frame = &state->frames[i];
        if (frame->frame_id == 0u || frame->caller_site == 0u) {
            return RSW_ERR_INVALID_STATE;
        }
        if (!rsw_origin_valid(&frame->return_origin)) {
            return RSW_ERR_INVALID_ORIGIN;
        }
        if (frame->local_count > RSW_MAX_LOCALS) {
            return RSW_ERR_INVALID_STATE;
        }
        for (j = 0u; j < i; ++j) {
            if (state->frames[j].frame_id == frame->frame_id) {
                return RSW_ERR_INVALID_STATE;
            }
        }
        for (j = 0u; j < frame->local_count; ++j) {
            uint32_t k;
            if (frame->locals[j].id == 0u ||
                frame->locals[j].type_tag == 0u) {
                return RSW_ERR_INVALID_STATE;
            }
            for (k = 0u; k < j; ++k) {
                if (frame->locals[k].id == frame->locals[j].id) {
                    return RSW_ERR_INVALID_STATE;
                }
            }
        }
    }

    if (state->wait.active != 0u) {
        if (state->wait.mask == 0u || state->wait.generation == 0u ||
            state->wait.resume_statement_no == 0u) {
            return RSW_ERR_INVALID_STATE;
        }
    } else {
        if (state->wait.mask != 0u ||
            state->wait.resume_statement_no != 0u) {
            return RSW_ERR_INVALID_STATE;
        }
    }
    return RSW_OK;
}

int rsw_state_equal(const RswState *a, const RswState *b)
{
    uint32_t i;

    if (a == NULL || b == NULL) {
        return 0;
    }
    if (a->instance_id != b->instance_id ||
        a->generation != b->generation ||
        !origin_fields_equal(&a->cursor, &b->cursor) ||
        a->logic_time != b->logic_time ||
        a->frame_count != b->frame_count ||
        a->global_count != b->global_count ||
        a->wait.active != b->wait.active ||
        a->wait.resume_statement_no != b->wait.resume_statement_no ||
        a->wait.mask != b->wait.mask ||
        a->wait.generation != b->wait.generation) {
        return 0;
    }
    for (i = 0u; i < a->global_count; ++i) {
        if (a->globals[i].id != b->globals[i].id ||
            a->globals[i].type_tag != b->globals[i].type_tag ||
            a->globals[i].value != b->globals[i].value) {
            return 0;
        }
    }
    for (i = 0u; i < a->frame_count; ++i) {
        uint32_t j;
        if (a->frames[i].frame_id != b->frames[i].frame_id ||
            a->frames[i].caller_site != b->frames[i].caller_site ||
            !origin_fields_equal(&a->frames[i].return_origin,
                                 &b->frames[i].return_origin) ||
            a->frames[i].local_count != b->frames[i].local_count) {
            return 0;
        }
        for (j = 0u; j < a->frames[i].local_count; ++j) {
            if (a->frames[i].locals[j].id != b->frames[i].locals[j].id ||
                a->frames[i].locals[j].type_tag !=
                    b->frames[i].locals[j].type_tag ||
                a->frames[i].locals[j].value !=
                    b->frames[i].locals[j].value) {
                return 0;
            }
        }
    }
    return 1;
}

static uint64_t hash_u32(uint64_t hash, uint32_t value)
{
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        hash ^= (uint64_t)((value >> (i * 8u)) & 0xffu);
        hash *= RSW_FNV_PRIME;
    }
    return hash;
}

static uint64_t hash_u64(uint64_t hash, uint64_t value)
{
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        uint32_t shift = i * 8u;
        hash ^= (value >> shift) & 0xffu;
        hash *= RSW_FNV_PRIME;
    }
    return hash;
}

static uint64_t hash_origin(uint64_t hash, const RswOrigin *origin)
{
    hash = hash_u32(hash, origin->script_id);
    hash = hash_u32(hash, origin->script_version);
    hash = hash_u32(hash, origin->source_offset);
    hash = hash_u32(hash, origin->converted_offset);
    hash = hash_u32(hash, origin->statement_no);
    return hash;
}

static uint64_t hash_var(uint64_t hash, const RswVar *var)
{
    hash = hash_u32(hash, var->id);
    hash = hash_u32(hash, var->type_tag);
    hash = hash_u64(hash, var->value);
    return hash;
}

uint64_t rsw_state_digest(const RswState *state)
{
    uint64_t hash;
    uint32_t i;

    if (state == NULL) {
        return 0u;
    }
    hash = RSW_FNV_OFFSET;
    hash = hash_u64(hash, state->instance_id);
    hash = hash_u64(hash, state->generation);
    hash = hash_origin(hash, &state->cursor);
    hash = hash_u64(hash, state->logic_time);
    hash = hash_u32(hash, state->frame_count);
    hash = hash_u32(hash, state->global_count);
    hash = hash_u32(hash, state->wait.active);
    hash = hash_u32(hash, state->wait.resume_statement_no);
    hash = hash_u64(hash, state->wait.mask);
    hash = hash_u64(hash, state->wait.generation);

    for (i = 0u; i < state->global_count; ++i) {
        hash = hash_var(hash, &state->globals[i]);
    }
    for (i = 0u; i < state->frame_count; ++i) {
        uint32_t j;
        const RswFrame *frame = &state->frames[i];
        hash = hash_u32(hash, frame->frame_id);
        hash = hash_u32(hash, frame->caller_site);
        hash = hash_origin(hash, &frame->return_origin);
        hash = hash_u32(hash, frame->local_count);
        for (j = 0u; j < frame->local_count; ++j) {
            hash = hash_var(hash, &frame->locals[j]);
        }
    }
    return hash;
}

static uint32_t local_total(const RswState *state)
{
    uint32_t total = 0u;
    uint32_t i;
    for (i = 0u; i < state->frame_count; ++i) {
        total += state->frames[i].local_count;
    }
    return total;
}

static void fill_summary(const RswState *state, RswStateSummary *summary)
{
    memset(summary, 0, sizeof(*summary));
    summary->cursor = state->cursor;
    summary->logic_time = state->logic_time;
    summary->stack_depth = state->frame_count;
    summary->global_count = state->global_count;
    summary->local_count = local_total(state);
    summary->wait = state->wait;
    summary->digest = rsw_state_digest(state);
}

static RswStatus validate_transition(const RswState *before,
                                     const RswState *next)
{
    RswStatus status = rsw_validate_state(next);

    if (status != RSW_OK) {
        return status;
    }
    if (next->instance_id != before->instance_id ||
        next->generation != before->generation) {
        return RSW_ERR_STATE_REGRESSION;
    }
    if (next->logic_time < before->logic_time) {
        return RSW_ERR_STATE_REGRESSION;
    }

    if (before->wait.active != 0u && next->wait.active != 0u) {
        if (!rsw_state_equal(before, next)) {
            return RSW_ERR_STATE_REGRESSION;
        }
        return RSW_OK;
    }
    if (before->wait.active != 0u && next->wait.active == 0u) {
        if (next->wait.generation <= before->wait.generation) {
            return RSW_ERR_STATE_REGRESSION;
        }
        return RSW_OK;
    }
    if (before->wait.active == 0u && next->wait.active != 0u) {
        if (next->wait.generation <= before->wait.generation) {
            return RSW_ERR_STATE_REGRESSION;
        }
        if (!rsw_origin_equal(&before->cursor, &next->cursor)) {
            return RSW_ERR_STATE_REGRESSION;
        }
        return RSW_OK;
    }
    if (next->wait.generation != before->wait.generation) {
        return RSW_ERR_STATE_REGRESSION;
    }
    return RSW_OK;
}

static RswStatus check_handoff(const RswMachine *machine,
                               const RswHandoff *handoff)
{
    const RswHandoff *active = &machine->active_handoff;

    if (active->token == 0u || handoff->token != active->token) {
        return RSW_ERR_STALE_HANDOFF;
    }
    if (handoff->input_id != active->input_id ||
        handoff->caller_site != active->caller_site ||
        handoff->reason != active->reason ||
        !origin_fields_equal(&handoff->origin, &active->origin) ||
        handoff->at_segment_entry != active->at_segment_entry ||
        handoff->recovery_point_mapped != active->recovery_point_mapped ||
        handoff->native_steps_at_switch != active->native_steps_at_switch ||
        !rsw_state_equal(&handoff->entry_state, &active->entry_state)) {
        return RSW_ERR_HANDOFF_MISMATCH;
    }
    return RSW_OK;
}

RswStatus rsw_machine_init(RswMachine *machine, const RswState *initial_state)
{
    RswState copy;
    RswStatus status;

    if (machine == NULL || initial_state == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    copy = *initial_state;
    status = rsw_validate_state(&copy);
    if (status != RSW_OK) {
        return status;
    }
    memset(machine, 0, sizeof(*machine));
    machine->magic = RSW_MACHINE_MAGIC;
    machine->mode = RSW_MODE_NATIVE;
    machine->state = copy;
    machine->next_command_sequence = 1u;
    machine->next_handoff_token = 1u;
    return RSW_OK;
}

const RswState *rsw_machine_state(const RswMachine *machine)
{
    if (!machine_ready(machine)) {
        return NULL;
    }
    return &machine->state;
}

RswMode rsw_machine_mode(const RswMachine *machine)
{
    if (!machine_ready(machine)) {
        return RSW_MODE_NONE;
    }
    return machine->mode;
}

uint32_t rsw_unresolved_count(const RswMachine *machine)
{
    uint32_t count = 0u;
    uint32_t i;

    if (!machine_ready(machine)) {
        return 0u;
    }
    for (i = 0u; i < machine->ledger_count; ++i) {
        if (phase_unresolved(machine->ledger[i].phase)) {
            ++count;
        }
    }
    return count;
}

RswStatus rsw_native_enter_segment(RswMachine *machine,
                                   const RswOrigin *entry_origin)
{
    RswStatus status;

    if (machine == NULL || entry_origin == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    if (!machine_ready(machine)) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    if (machine->mode == RSW_MODE_ERROR) {
        return RSW_ERR_ENGINE_ERROR;
    }
    if (machine->mode != RSW_MODE_NATIVE) {
        return RSW_ERR_WRONG_MODE;
    }
    status = rsw_validate_state(&machine->state);
    if (status != RSW_OK) {
        return status;
    }
    if (!rsw_origin_valid(entry_origin)) {
        return RSW_ERR_INVALID_ORIGIN;
    }
    if (!rsw_origin_equal(entry_origin, &machine->state.cursor)) {
        return RSW_ERR_ORIGIN_MISMATCH;
    }
    if (rsw_unresolved_count(machine) != 0u) {
        return RSW_ERR_PENDING_COMMAND;
    }
    machine->native_steps_in_segment = 0u;
    ++machine->segment_entries;
    return RSW_OK;
}

RswStatus rsw_commit_native_step(RswMachine *machine,
                                 const RswState *next_state)
{
    RswStatus status;

    if (machine == NULL || next_state == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    if (!machine_ready(machine)) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    if (machine->mode == RSW_MODE_ERROR) {
        return RSW_ERR_ENGINE_ERROR;
    }
    if (machine->mode != RSW_MODE_NATIVE) {
        return RSW_ERR_WRONG_MODE;
    }
    status = validate_transition(&machine->state, next_state);
    if (status != RSW_OK) {
        return status;
    }
    if (rsw_unresolved_count(machine) != 0u) {
        return RSW_ERR_PENDING_COMMAND;
    }
    machine->state = *next_state;
    ++machine->native_steps_total;
    ++machine->native_steps_in_segment;
    return RSW_OK;
}

RswStatus rsw_switch_to_reference(RswMachine *machine,
                                  const RswSwitchRequest *request,
                                  RswHandoff *out_handoff)
{
    RswHandoff handoff;
    RswTraceEntry trace;
    RswStateSummary summary;
    RswStatus status;
    uint64_t digest;

    if (machine == NULL || request == NULL || out_handoff == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    if (!machine_ready(machine)) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    if (machine->mode == RSW_MODE_REFERENCE) {
        return RSW_ERR_DUPLICATE_SWITCH;
    }
    if (machine->mode == RSW_MODE_ERROR) {
        return RSW_ERR_ENGINE_ERROR;
    }
    if (machine->mode != RSW_MODE_NATIVE) {
        return RSW_ERR_WRONG_MODE;
    }
    status = rsw_validate_state(&machine->state);
    if (status != RSW_OK) {
        return status;
    }
    if (!reason_valid(request->reason)) {
        return RSW_ERR_INVALID_REASON;
    }
    if (request->input_id == 0u || request->caller_site == 0u) {
        return RSW_ERR_INVALID_REQUEST;
    }
    if (!rsw_origin_valid(&request->origin)) {
        return RSW_ERR_INVALID_ORIGIN;
    }
    if (rsw_unresolved_count(machine) != 0u) {
        return RSW_ERR_PENDING_COMMAND;
    }
    if (!rsw_origin_equal(&request->origin, &machine->state.cursor)) {
        return RSW_ERR_ORIGIN_MISMATCH;
    }
    if (request->origin_mapped == 0u) {
        return RSW_ERR_ORIGIN_UNMAPPED;
    }
    if (request->at_safe_boundary == 0u) {
        return RSW_ERR_UNSAFE_BOUNDARY;
    }

    if (request->reason == RSW_SWITCH_ENTRY_NO_RECOVERY_POINT) {
        if (request->at_segment_entry == 0u ||
            machine->native_steps_in_segment != 0u) {
            return RSW_ERR_NO_RECOVERY_POINT;
        }
    } else if (request->recovery_point_mapped == 0u) {
        if (request->at_segment_entry == 0u ||
            machine->native_steps_in_segment != 0u) {
            return RSW_ERR_NO_RECOVERY_POINT;
        }
    }

    if (machine->next_handoff_token == 0u ||
        machine->trace_count + 2u > RSW_MAX_TRACE) {
        return RSW_ERR_CAPACITY;
    }

    memset(&handoff, 0, sizeof(handoff));
    handoff.token = machine->next_handoff_token;
    handoff.input_id = request->input_id;
    handoff.caller_site = request->caller_site;
    handoff.reason = request->reason;
    handoff.origin = request->origin;
    handoff.at_segment_entry = request->at_segment_entry;
    handoff.recovery_point_mapped = request->recovery_point_mapped;
    handoff.native_steps_at_switch = machine->native_steps_in_segment;
    handoff.entry_state = machine->state;

    if (handoff.token == UINT64_MAX) {
        machine->next_handoff_token = 0u;
    } else {
        machine->next_handoff_token = handoff.token + 1u;
    }

    machine->mode = RSW_MODE_REFERENCE;
    machine->active_handoff = handoff;
    machine->reference_steps_roundtrip = 0u;
    ++machine->switch_count;

    fill_summary(&machine->state, &summary);
    digest = summary.digest;
    memset(&trace, 0, sizeof(trace));
    trace.kind = RSW_TRACE_TO_REFERENCE;
    trace.token = handoff.token;
    trace.input_id = handoff.input_id;
    trace.caller_site = handoff.caller_site;
    trace.reason = handoff.reason;
    trace.origin = handoff.origin;
    trace.stack_depth_before = machine->state.frame_count;
    trace.stack_depth_after = machine->state.frame_count;
    trace.global_count_before = machine->state.global_count;
    trace.global_count_after = machine->state.global_count;
    trace.local_count_before = summary.local_count;
    trace.local_count_after = summary.local_count;
    trace.wait_before = machine->state.wait;
    trace.wait_after = machine->state.wait;
    trace.ledger_count = machine->ledger_count;
    trace.reference_steps = 0u;
    trace.state_digest_before = digest;
    trace.state_digest_after = digest;
    machine->trace[machine->trace_count] = trace;
    ++machine->trace_count;

    *out_handoff = handoff;
    return RSW_OK;
}

RswStatus rsw_commit_reference_step(RswMachine *machine,
                                    const RswHandoff *handoff,
                                    const RswState *next_state)
{
    RswStatus status;

    if (machine == NULL || handoff == NULL || next_state == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    if (!machine_ready(machine)) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    if (machine->mode == RSW_MODE_ERROR) {
        return RSW_ERR_ENGINE_ERROR;
    }
    if (machine->mode != RSW_MODE_REFERENCE) {
        return RSW_ERR_WRONG_MODE;
    }
    status = check_handoff(machine, handoff);
    if (status != RSW_OK) {
        return status;
    }
    status = validate_transition(&machine->state, next_state);
    if (status != RSW_OK) {
        return status;
    }
    if (rsw_unresolved_count(machine) != 0u) {
        return RSW_ERR_PENDING_COMMAND;
    }
    machine->state = *next_state;
    ++machine->reference_steps_total;
    ++machine->reference_steps_roundtrip;
    return RSW_OK;
}

RswStatus rsw_switch_to_native(RswMachine *machine,
                               const RswHandoff *handoff,
                               RswReturnInfo *out_info)
{
    RswStatus status;
    RswReturnInfo info;
    RswTraceEntry trace;
    RswStateSummary entry_summary;
    RswStateSummary exit_summary;

    if (machine == NULL || handoff == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    if (!machine_ready(machine)) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    if (machine->mode == RSW_MODE_NATIVE) {
        return RSW_ERR_DUPLICATE_SWITCH;
    }
    if (machine->mode == RSW_MODE_ERROR) {
        return RSW_ERR_ENGINE_ERROR;
    }
    if (machine->mode != RSW_MODE_REFERENCE) {
        return RSW_ERR_WRONG_MODE;
    }
    status = check_handoff(machine, handoff);
    if (status != RSW_OK) {
        return status;
    }
    status = rsw_validate_state(&machine->state);
    if (status != RSW_OK) {
        return status;
    }
    if (rsw_unresolved_count(machine) != 0u) {
        return RSW_ERR_PENDING_COMMAND;
    }
    status = validate_transition(&machine->active_handoff.entry_state,
                                 &machine->state);
    if (status != RSW_OK) {
        return status;
    }
    if (machine->trace_count >= RSW_MAX_TRACE) {
        return RSW_ERR_CAPACITY;
    }

    fill_summary(&machine->active_handoff.entry_state, &entry_summary);
    fill_summary(&machine->state, &exit_summary);

    memset(&info, 0, sizeof(info));
    info.token = machine->active_handoff.token;
    info.input_id = machine->active_handoff.input_id;
    info.reason = machine->active_handoff.reason;
    info.origin = machine->active_handoff.origin;
    info.reference_steps = machine->reference_steps_roundtrip;
    info.state_changed =
        rsw_state_equal(&machine->active_handoff.entry_state,
                        &machine->state) ? 0u : 1u;
    info.entry = entry_summary;
    info.exit = exit_summary;

    memset(&trace, 0, sizeof(trace));
    trace.kind = RSW_TRACE_TO_NATIVE;
    trace.token = info.token;
    trace.input_id = info.input_id;
    trace.caller_site = machine->active_handoff.caller_site;
    trace.reason = info.reason;
    trace.origin = info.origin;
    trace.stack_depth_before = entry_summary.stack_depth;
    trace.stack_depth_after = exit_summary.stack_depth;
    trace.global_count_before = entry_summary.global_count;
    trace.global_count_after = exit_summary.global_count;
    trace.local_count_before = entry_summary.local_count;
    trace.local_count_after = exit_summary.local_count;
    trace.wait_before = entry_summary.wait;
    trace.wait_after = exit_summary.wait;
    trace.ledger_count = machine->ledger_count;
    trace.reference_steps = info.reference_steps;
    trace.state_digest_before = entry_summary.digest;
    trace.state_digest_after = exit_summary.digest;
    machine->trace[machine->trace_count] = trace;
    ++machine->trace_count;

    machine->mode = RSW_MODE_NATIVE;
    memset(&machine->active_handoff, 0, sizeof(machine->active_handoff));
    machine->native_steps_in_segment = 0u;
    machine->reference_steps_roundtrip = 0u;
    ++machine->roundtrip_count;

    if (out_info != NULL) {
        *out_info = info;
    }
    return RSW_OK;
}

RswStatus rsw_command_submit(RswMachine *machine, RswCommandKind kind,
                             uint64_t argument, uint32_t caller_site,
                             RswCommandPhase initial_phase,
                             RswCommandRecord *out_record)
{
    RswCommandRecord record;
    RswStatus status;
    uint64_t sequence;
    uint32_t index;

    if (machine == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    if (!machine_ready(machine)) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    if (machine->mode == RSW_MODE_ERROR) {
        return RSW_ERR_ENGINE_ERROR;
    }
    if (machine->mode != RSW_MODE_NATIVE &&
        machine->mode != RSW_MODE_REFERENCE) {
        return RSW_ERR_WRONG_MODE;
    }
    status = rsw_validate_state(&machine->state);
    if (status != RSW_OK) {
        return status;
    }
    if (!kind_valid(kind) || caller_site == 0u) {
        return RSW_ERR_INVALID_REQUEST;
    }
    if (!phase_valid(initial_phase)) {
        return RSW_ERR_INVALID_PHASE;
    }
    if (rsw_unresolved_count(machine) != 0u) {
        return RSW_ERR_PENDING_COMMAND;
    }
    if (machine->ledger_count >= RSW_MAX_COMMANDS ||
        machine->next_command_sequence == 0u) {
        return RSW_ERR_CAPACITY;
    }

    sequence = machine->next_command_sequence;
    memset(&record, 0, sizeof(record));
    record.instance_id = machine->state.instance_id;
    record.generation = machine->state.generation;
    record.sequence = sequence;
    record.origin = machine->state.cursor;
    record.caller_site = caller_site;
    record.kind = kind;
    record.phase = initial_phase;
    record.argument = argument;

    index = machine->ledger_count;
    machine->ledger[index] = record;
    ++machine->ledger_count;
    if (sequence == UINT64_MAX) {
        machine->next_command_sequence = 0u;
    } else {
        machine->next_command_sequence = sequence + 1u;
    }

    ++machine->attempted[(uint32_t)kind];
    if (initial_phase == RSW_CMD_PHASE_COMMITTED) {
        ++machine->committed[(uint32_t)kind];
    } else if (initial_phase == RSW_CMD_PHASE_REJECTED ||
               initial_phase == RSW_CMD_PHASE_FAILED) {
        ++machine->rejected[(uint32_t)kind];
    }

    if (out_record != NULL) {
        *out_record = record;
    }
    return RSW_OK;
}

RswStatus rsw_command_resolve(RswMachine *machine, uint64_t sequence,
                              RswCommandPhase outcome,
                              RswCommandRecord *out_record)
{
    RswStatus status;
    uint32_t i;

    if (machine == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    if (!machine_ready(machine)) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    if (machine->mode == RSW_MODE_ERROR) {
        return RSW_ERR_ENGINE_ERROR;
    }
    if (machine->mode != RSW_MODE_NATIVE &&
        machine->mode != RSW_MODE_REFERENCE) {
        return RSW_ERR_WRONG_MODE;
    }
    status = rsw_validate_state(&machine->state);
    if (status != RSW_OK) {
        return status;
    }
    if (!phase_valid(outcome) || outcome == RSW_CMD_PHASE_PENDING) {
        return RSW_ERR_INVALID_PHASE;
    }
    if (sequence == 0u) {
        return RSW_ERR_UNKNOWN_COMMAND;
    }

    for (i = 0u; i < machine->ledger_count; ++i) {
        RswCommandRecord *record = &machine->ledger[i];
        if (record->sequence != sequence) {
            continue;
        }
        if (record->instance_id != machine->state.instance_id ||
            record->generation != machine->state.generation) {
            return RSW_ERR_UNKNOWN_COMMAND;
        }
        if (phase_terminal(record->phase)) {
            return RSW_ERR_DUPLICATE_COMMAND;
        }
        if (!phase_unresolved(record->phase)) {
            return RSW_ERR_INVALID_PHASE;
        }
        if (outcome == RSW_CMD_PHASE_UNKNOWN) {
            if (record->phase != RSW_CMD_PHASE_PENDING) {
                return RSW_ERR_INVALID_PHASE;
            }
            record->phase = outcome;
            if (out_record != NULL) {
                *out_record = *record;
            }
            return RSW_OK;
        }
        record->phase = outcome;
        if (outcome == RSW_CMD_PHASE_COMMITTED) {
            ++machine->committed[(uint32_t)record->kind];
        } else {
            ++machine->rejected[(uint32_t)record->kind];
        }
        if (out_record != NULL) {
            *out_record = *record;
        }
        return RSW_OK;
    }
    return RSW_ERR_UNKNOWN_COMMAND;
}

RswStatus rsw_consume_input(RswMachine *machine, uint64_t instance_id,
                            uint64_t generation, uint64_t wait_generation,
                            uint64_t mask, uint64_t input_id)
{
    RswStatus status;
    uint64_t next_generation;

    if (machine == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    if (!machine_ready(machine)) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    if (machine->mode == RSW_MODE_ERROR) {
        return RSW_ERR_ENGINE_ERROR;
    }
    if (machine->mode != RSW_MODE_NATIVE &&
        machine->mode != RSW_MODE_REFERENCE) {
        return RSW_ERR_WRONG_MODE;
    }
    status = rsw_validate_state(&machine->state);
    if (status != RSW_OK) {
        return status;
    }
    if (instance_id == 0u || generation == 0u || wait_generation == 0u ||
        mask == 0u || input_id == 0u) {
        return RSW_ERR_INVALID_REQUEST;
    }
    if (rsw_unresolved_count(machine) != 0u) {
        return RSW_ERR_PENDING_COMMAND;
    }
    if (machine->state.wait.active == 0u) {
        return RSW_ERR_NOT_WAITING;
    }
    if (machine->state.instance_id != instance_id ||
        machine->state.generation != generation ||
        machine->state.wait.generation != wait_generation ||
        (machine->state.wait.mask & mask) == 0u) {
        return RSW_ERR_STALE_INPUT;
    }
    if (machine->state.wait.generation == UINT64_MAX) {
        return RSW_ERR_CAPACITY;
    }

    next_generation = machine->state.wait.generation + 1u;
    machine->state.wait.active = 0u;
    machine->state.wait.mask = 0u;
    machine->state.wait.resume_statement_no = 0u;
    machine->state.wait.generation = next_generation;
    ++machine->input_consumed;
    machine->last_input_id = input_id;
    return RSW_OK;
}

RswStatus rsw_enter_engine_error(RswMachine *machine, uint64_t unknown_sequence)
{
    uint32_t i;

    if (machine == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    if (!machine_ready(machine)) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    if (machine->mode == RSW_MODE_ERROR) {
        return RSW_ERR_ENGINE_ERROR;
    }
    if (machine->mode != RSW_MODE_NATIVE &&
        machine->mode != RSW_MODE_REFERENCE) {
        return RSW_ERR_WRONG_MODE;
    }
    if (unknown_sequence == 0u) {
        return RSW_ERR_UNKNOWN_COMMAND;
    }
    for (i = 0u; i < machine->ledger_count; ++i) {
        const RswCommandRecord *record = &machine->ledger[i];
        if (record->sequence != unknown_sequence) {
            continue;
        }
        if (record->instance_id != machine->state.instance_id ||
            record->generation != machine->state.generation) {
            return RSW_ERR_UNKNOWN_COMMAND;
        }
        if (record->phase != RSW_CMD_PHASE_UNKNOWN) {
            return RSW_ERR_INVALID_PHASE;
        }
        machine->mode = RSW_MODE_ERROR;
        machine->error_sequence = unknown_sequence;
        memset(&machine->active_handoff, 0, sizeof(machine->active_handoff));
        return RSW_OK;
    }
    return RSW_ERR_UNKNOWN_COMMAND;
}

uint32_t rsw_attempted_count(const RswMachine *machine, RswCommandKind kind)
{
    if (!machine_ready(machine) || !kind_valid(kind)) {
        return 0u;
    }
    return machine->attempted[(uint32_t)kind];
}

uint32_t rsw_committed_count(const RswMachine *machine, RswCommandKind kind)
{
    if (!machine_ready(machine) || !kind_valid(kind)) {
        return 0u;
    }
    return machine->committed[(uint32_t)kind];
}

uint32_t rsw_rejected_count(const RswMachine *machine, RswCommandKind kind)
{
    if (!machine_ready(machine) || !kind_valid(kind)) {
        return 0u;
    }
    return machine->rejected[(uint32_t)kind];
}

const RswCommandRecord *rsw_command_at(const RswMachine *machine,
                                       uint32_t index)
{
    if (!machine_ready(machine) || index >= machine->ledger_count) {
        return NULL;
    }
    return &machine->ledger[index];
}

const RswTraceEntry *rsw_trace_at(const RswMachine *machine, uint32_t index)
{
    if (!machine_ready(machine) || index >= machine->trace_count) {
        return NULL;
    }
    return &machine->trace[index];
}

const char *rsw_status_name(RswStatus status)
{
    switch (status) {
    case RSW_OK:
        return "RSW_OK";
    case RSW_ERR_NULL_ARGUMENT:
        return "RSW_ERR_NULL_ARGUMENT";
    case RSW_ERR_NOT_INITIALIZED:
        return "RSW_ERR_NOT_INITIALIZED";
    case RSW_ERR_INVALID_STATE:
        return "RSW_ERR_INVALID_STATE";
    case RSW_ERR_INVALID_ORIGIN:
        return "RSW_ERR_INVALID_ORIGIN";
    case RSW_ERR_INVALID_REQUEST:
        return "RSW_ERR_INVALID_REQUEST";
    case RSW_ERR_INVALID_REASON:
        return "RSW_ERR_INVALID_REASON";
    case RSW_ERR_INVALID_PHASE:
        return "RSW_ERR_INVALID_PHASE";
    case RSW_ERR_WRONG_MODE:
        return "RSW_ERR_WRONG_MODE";
    case RSW_ERR_DUPLICATE_SWITCH:
        return "RSW_ERR_DUPLICATE_SWITCH";
    case RSW_ERR_UNSAFE_BOUNDARY:
        return "RSW_ERR_UNSAFE_BOUNDARY";
    case RSW_ERR_ORIGIN_UNMAPPED:
        return "RSW_ERR_ORIGIN_UNMAPPED";
    case RSW_ERR_ORIGIN_MISMATCH:
        return "RSW_ERR_ORIGIN_MISMATCH";
    case RSW_ERR_NO_RECOVERY_POINT:
        return "RSW_ERR_NO_RECOVERY_POINT";
    case RSW_ERR_PENDING_COMMAND:
        return "RSW_ERR_PENDING_COMMAND";
    case RSW_ERR_UNKNOWN_COMMAND:
        return "RSW_ERR_UNKNOWN_COMMAND";
    case RSW_ERR_DUPLICATE_COMMAND:
        return "RSW_ERR_DUPLICATE_COMMAND";
    case RSW_ERR_HANDOFF_MISMATCH:
        return "RSW_ERR_HANDOFF_MISMATCH";
    case RSW_ERR_STALE_HANDOFF:
        return "RSW_ERR_STALE_HANDOFF";
    case RSW_ERR_STATE_REGRESSION:
        return "RSW_ERR_STATE_REGRESSION";
    case RSW_ERR_STALE_INPUT:
        return "RSW_ERR_STALE_INPUT";
    case RSW_ERR_NOT_WAITING:
        return "RSW_ERR_NOT_WAITING";
    case RSW_ERR_CAPACITY:
        return "RSW_ERR_CAPACITY";
    case RSW_ERR_ENGINE_ERROR:
        return "RSW_ERR_ENGINE_ERROR";
    default:
        return "RSW_ERR_UNRECOGNIZED";
    }
}

const char *rsw_mode_name(RswMode mode)
{
    switch (mode) {
    case RSW_MODE_NONE:
        return "none";
    case RSW_MODE_NATIVE:
        return "native";
    case RSW_MODE_REFERENCE:
        return "reference";
    case RSW_MODE_ERROR:
        return "error";
    default:
        return "unrecognized";
    }
}

const char *rsw_command_kind_name(RswCommandKind kind)
{
    switch (kind) {
    case RSW_CMD_TEXT:
        return "text";
    case RSW_CMD_VOICE:
        return "voice";
    case RSW_CMD_LAYER:
        return "layer";
    case RSW_CMD_FLAG:
        return "flag";
    case RSW_CMD_SAVE:
        return "save";
    case RSW_CMD_INPUT:
        return "input";
    default:
        return "unrecognized";
    }
}

const char *rsw_phase_name(RswCommandPhase phase)
{
    switch (phase) {
    case RSW_CMD_PHASE_COMMITTED:
        return "committed";
    case RSW_CMD_PHASE_PENDING:
        return "pending";
    case RSW_CMD_PHASE_REJECTED:
        return "rejected";
    case RSW_CMD_PHASE_UNKNOWN:
        return "unknown";
    case RSW_CMD_PHASE_FAILED:
        return "failed";
    default:
        return "unrecognized";
    }
}

const char *rsw_reason_name(RswSwitchReason reason)
{
    switch (reason) {
    case RSW_SWITCH_UNSUPPORTED_OPCODE:
        return "unsupported-opcode";
    case RSW_SWITCH_TYPE_CHANGE:
        return "type-change";
    case RSW_SWITCH_RESOURCE_FAILURE:
        return "resource-failure";
    case RSW_SWITCH_ENTRY_NO_RECOVERY_POINT:
        return "entry-no-recovery-point";
    default:
        return "unrecognized";
    }
}
