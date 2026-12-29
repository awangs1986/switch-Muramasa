#include "roundtrip_switch.h"

#include <stdio.h>
#include <string.h>

static unsigned long g_assertions = 0u;
static unsigned long g_cases = 0u;
static unsigned long g_failures = 0u;
static const char *g_case_name = "";

static int expect_status_impl(RswStatus got, RswStatus want, int line,
                              const char *expr)
{
    ++g_assertions;
    if (got != want) {
        fprintf(stderr, "FAIL %s:%d: %s -> %s, want %s\n",
                g_case_name, line, expr,
                rsw_status_name(got), rsw_status_name(want));
        return 0;
    }
    return 1;
}

#define CHECK(expr)                                                          \
    do {                                                                     \
        ++g_assertions;                                                      \
        if (!(expr)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", g_case_name, __LINE__,       \
                    #expr);                                                  \
            return 0;                                                        \
        }                                                                    \
    } while (0)

#define EXPECT_STATUS(expr, want)                                            \
    do {                                                                     \
        if (!expect_status_impl((expr), (want), __LINE__, #expr)) {          \
            return 0;                                                        \
        }                                                                    \
    } while (0)

static RswOrigin origin_at(uint32_t offset)
{
    RswOrigin origin;
    origin.script_id = 7u;
    origin.script_version = 3u;
    origin.source_offset = offset;
    origin.converted_offset = offset + 0x20u;
    origin.statement_no = offset + 1u;
    return origin;
}

static RswState make_initial(const RswOrigin *cursor)
{
    RswState state;
    rsw_state_init(&state, 0x1001u, 7u, cursor);
    state.logic_time = 100u;

    state.global_count = 1u;
    state.globals[0].id = 10u;
    state.globals[0].type_tag = 1u;
    state.globals[0].value = 0u;

    state.frame_count = 1u;
    state.frames[0].frame_id = 1u;
    state.frames[0].caller_site = 0x472FBDu;
    state.frames[0].return_origin = *cursor;
    state.frames[0].local_count = 1u;
    state.frames[0].locals[0].id = 100u;
    state.frames[0].locals[0].type_tag = 1u;
    state.frames[0].locals[0].value = 5u;
    return state;
}

/* Fixture opcodes model both executors over the same canonical state API. */
typedef enum FxKind {
    FX_SHOW = 1,
    FX_VOICE,
    FX_LAYER,
    FX_FLAG,
    FX_SAVE,
    FX_WAIT,
    FX_SET_VAR,
    FX_UNSUPPORTED,
    FX_RESOURCE,
    FX_CALL,
    FX_RETURN
} FxKind;

typedef struct FxOp {
    RswOrigin origin;
    FxKind kind;
    uint64_t arg;
    uint32_t caller_site;
    uint32_t ticks;
    uint32_t var_id;
    uint32_t var_type;
    uint32_t expected_type;
    uint32_t wait_mask;
    uint64_t input_id;
    uint32_t frame_id;
    uint32_t local_id;
    uint32_t local_type;
} FxOp;

#define FX_MAX_OPS 16u

typedef struct FxProgram {
    FxOp ops[FX_MAX_OPS];
    uint32_t count;
    uint32_t base_offset;
    RswOrigin terminal;
} FxProgram;

typedef enum FxExec {
    FX_EXEC_NATIVE = 1,
    FX_EXEC_PURE_REF = 2,
    FX_EXEC_SWITCHED_REF = 3
} FxExec;

typedef struct FxRun {
    RswMachine machine;
    uint32_t native_effects;
    uint32_t reference_effects;
    uint32_t stub_callbacks;
} FxRun;

static void fx_program_init(FxProgram *program, uint32_t base_offset)
{
    memset(program, 0, sizeof(*program));
    program->base_offset = base_offset;
    program->terminal = origin_at(base_offset + 0x80u);
}

static FxOp *fx_add_op(FxProgram *program, FxKind kind)
{
    FxOp *op;
    if (program->count >= FX_MAX_OPS) {
        return NULL;
    }
    op = &program->ops[program->count];
    memset(op, 0, sizeof(*op));
    op->origin = origin_at(program->base_offset + program->count * 8u);
    op->kind = kind;
    op->caller_site = 0x438820u;
    op->ticks = 1u;
    ++program->count;
    return op;
}

static RswStatus fx_run_init(FxRun *run, const RswState *initial)
{
    memset(run, 0, sizeof(*run));
    return rsw_machine_init(&run->machine, initial);
}

static RswOrigin fx_next_origin(const FxProgram *program, uint32_t index)
{
    if (index + 1u < program->count) {
        return program->ops[index + 1u].origin;
    }
    return program->terminal;
}

static void fx_set_var(RswState *state, uint32_t id, uint32_t type_tag,
                       uint64_t value)
{
    uint32_t i;

    if (state->frame_count > 0u) {
        RswFrame *frame = &state->frames[state->frame_count - 1u];
        for (i = 0u; i < frame->local_count; ++i) {
            if (frame->locals[i].id == id) {
                frame->locals[i].type_tag = type_tag;
                frame->locals[i].value = value;
                return;
            }
        }
    }
    for (i = 0u; i < state->global_count; ++i) {
        if (state->globals[i].id == id) {
            state->globals[i].type_tag = type_tag;
            state->globals[i].value = value;
            return;
        }
    }
    if (state->global_count < RSW_MAX_GLOBALS) {
        RswVar *var = &state->globals[state->global_count];
        var->id = id;
        var->type_tag = type_tag;
        var->value = value;
        ++state->global_count;
    }
}

static RswCommandKind fx_command_kind(FxKind kind)
{
    switch (kind) {
    case FX_SHOW:
        return RSW_CMD_TEXT;
    case FX_VOICE:
        return RSW_CMD_VOICE;
    case FX_LAYER:
        return RSW_CMD_LAYER;
    case FX_FLAG:
        return RSW_CMD_FLAG;
    case FX_SAVE:
        return RSW_CMD_SAVE;
    default:
        return RSW_CMD_INPUT;
    }
}

static RswStatus fx_commit(FxRun *run, FxExec exec,
                           const RswHandoff *handoff,
                           const RswState *next_state)
{
    if (exec == FX_EXEC_SWITCHED_REF) {
        return rsw_commit_reference_step(&run->machine, handoff, next_state);
    }
    return rsw_commit_native_step(&run->machine, next_state);
}

static void fx_count_effect(FxRun *run, FxExec exec)
{
    if (exec == FX_EXEC_NATIVE) {
        ++run->native_effects;
    } else {
        ++run->reference_effects;
    }
}

static RswStatus fx_exec_op(FxRun *run, const FxProgram *program,
                            uint32_t index, FxExec exec,
                            const RswHandoff *handoff)
{
    const RswState *current_ptr;
    RswState current;
    RswState next;
    RswOrigin next_origin;
    const FxOp *op;
    RswStatus status;

    if (index >= program->count) {
        return RSW_ERR_INVALID_REQUEST;
    }
    if (run == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    op = &program->ops[index];
    current_ptr = rsw_machine_state(&run->machine);
    if (current_ptr == NULL) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    current = *current_ptr;
    next = current;
    next_origin = fx_next_origin(program, index);

    switch (op->kind) {
    case FX_SHOW:
    case FX_VOICE:
    case FX_LAYER:
    case FX_FLAG:
    case FX_SAVE:
        if (op->kind == FX_FLAG) {
            fx_set_var(&next, op->var_id, op->var_type == 0u ? 1u
                                                             : op->var_type,
                       op->arg);
        }
        status = rsw_command_submit(&run->machine, fx_command_kind(op->kind),
                                    op->arg, op->caller_site,
                                    RSW_CMD_PHASE_COMMITTED, NULL);
        if (status != RSW_OK) {
            return status;
        }
        next.cursor = next_origin;
        next.logic_time += op->ticks;
        status = fx_commit(run, exec, handoff, &next);
        if (status == RSW_OK) {
            fx_count_effect(run, exec);
        }
        return status;

    case FX_SET_VAR:
        fx_set_var(&next, op->var_id, op->var_type, op->arg);
        next.cursor = next_origin;
        next.logic_time += op->ticks;
        status = fx_commit(run, exec, handoff, &next);
        if (status == RSW_OK) {
            fx_count_effect(run, exec);
        }
        return status;

    case FX_WAIT: {
        RswState arm = current;
        RswState armed;
        RswState finish;
        if (current.wait.generation == UINT64_MAX) {
            return RSW_ERR_CAPACITY;
        }
        arm.wait.active = 1u;
        arm.wait.mask = op->wait_mask;
        arm.wait.resume_statement_no = op->origin.statement_no;
        arm.wait.generation = current.wait.generation + 1u;
        status = fx_commit(run, exec, handoff, &arm);
        if (status != RSW_OK) {
            return status;
        }
        armed = *rsw_machine_state(&run->machine);
        status = rsw_consume_input(&run->machine, current.instance_id,
                                   current.generation, armed.wait.generation,
                                   op->wait_mask, op->input_id);
        if (status != RSW_OK) {
            return status;
        }
        status = rsw_command_submit(&run->machine, RSW_CMD_INPUT,
                                    op->input_id, op->caller_site,
                                    RSW_CMD_PHASE_COMMITTED, NULL);
        if (status != RSW_OK) {
            return status;
        }
        finish = *rsw_machine_state(&run->machine);
        finish.cursor = next_origin;
        finish.logic_time += op->ticks;
        status = fx_commit(run, exec, handoff, &finish);
        if (status == RSW_OK) {
            fx_count_effect(run, exec);
        }
        return status;
    }

    case FX_UNSUPPORTED:
    case FX_RESOURCE:
        if (exec == FX_EXEC_NATIVE) {
            return RSW_ERR_INVALID_STATE;
        }
        if (op->kind == FX_RESOURCE) {
            ++run->stub_callbacks;
            fx_set_var(&next, op->var_id,
                       op->var_type == 0u ? 1u : op->var_type, op->arg);
            status = rsw_command_submit(&run->machine, RSW_CMD_LAYER, op->arg,
                                        op->caller_site,
                                        RSW_CMD_PHASE_COMMITTED, NULL);
        } else {
            fx_set_var(&next, op->var_id,
                       op->var_type == 0u ? 1u : op->var_type, op->arg);
            status = rsw_command_submit(&run->machine, RSW_CMD_TEXT, op->arg,
                                        op->caller_site,
                                        RSW_CMD_PHASE_COMMITTED, NULL);
        }
        if (status != RSW_OK) {
            return status;
        }
        next.cursor = next_origin;
        next.logic_time += op->ticks;
        status = fx_commit(run, exec, handoff, &next);
        if (status == RSW_OK) {
            fx_count_effect(run, exec);
        }
        return status;

    case FX_CALL:
        if (next.frame_count >= RSW_MAX_FRAMES) {
            return RSW_ERR_CAPACITY;
        }
        {
            RswFrame *frame = &next.frames[next.frame_count];
            memset(frame, 0, sizeof(*frame));
            frame->frame_id = op->frame_id;
            frame->caller_site = op->caller_site;
            frame->return_origin = next_origin;
            frame->local_count = 1u;
            frame->locals[0].id = op->local_id;
            frame->locals[0].type_tag = op->local_type;
            frame->locals[0].value = op->arg;
        }
        ++next.frame_count;
        next.cursor = next_origin;
        next.logic_time += op->ticks;
        status = fx_commit(run, exec, handoff, &next);
        if (status == RSW_OK) {
            fx_count_effect(run, exec);
        }
        return status;

    case FX_RETURN:
        if (next.frame_count == 0u) {
            return RSW_ERR_INVALID_STATE;
        }
        --next.frame_count;
        next.cursor = next_origin;
        next.logic_time += op->ticks;
        status = fx_commit(run, exec, handoff, &next);
        if (status == RSW_OK) {
            fx_count_effect(run, exec);
        }
        return status;

    default:
        return RSW_ERR_INVALID_REQUEST;
    }
}

static RswStatus fx_exec_range(FxRun *run, const FxProgram *program,
                               uint32_t start, uint32_t count, FxExec exec,
                               const RswHandoff *handoff)
{
    uint32_t i;
    if (start > program->count || count > program->count - start) {
        return RSW_ERR_INVALID_REQUEST;
    }
    for (i = 0u; i < count; ++i) {
        RswStatus status = fx_exec_op(run, program, start + i, exec, handoff);
        if (status != RSW_OK) {
            return status;
        }
    }
    return RSW_OK;
}

static int fx_records_equal(const RswCommandRecord *a,
                            const RswCommandRecord *b)
{
    return a->instance_id == b->instance_id &&
           a->generation == b->generation &&
           a->sequence == b->sequence &&
           rsw_origin_equal(&a->origin, &b->origin) &&
           a->caller_site == b->caller_site &&
           a->kind == b->kind &&
           a->phase == b->phase &&
           a->argument == b->argument;
}

static int fx_compare_final(const FxRun *actual, const FxRun *baseline)
{
    uint32_t i;
    uint32_t kind;

    if (!rsw_state_equal(&actual->machine.state, &baseline->machine.state)) {
        return 0;
    }
    if (actual->machine.ledger_count != baseline->machine.ledger_count) {
        return 0;
    }
    for (i = 0u; i < actual->machine.ledger_count; ++i) {
        if (!fx_records_equal(&actual->machine.ledger[i],
                              &baseline->machine.ledger[i])) {
            return 0;
        }
    }
    for (kind = 1u; kind < (uint32_t)RSW_CMD_KIND_COUNT; ++kind) {
        RswCommandKind k = (RswCommandKind)kind;
        if (rsw_attempted_count(&actual->machine, k) !=
                rsw_attempted_count(&baseline->machine, k) ||
            rsw_committed_count(&actual->machine, k) !=
                rsw_committed_count(&baseline->machine, k) ||
            rsw_rejected_count(&actual->machine, k) !=
                rsw_rejected_count(&baseline->machine, k)) {
            return 0;
        }
    }
    if (actual->stub_callbacks != baseline->stub_callbacks ||
        actual->machine.input_consumed != baseline->machine.input_consumed ||
        actual->machine.last_input_id != baseline->machine.last_input_id) {
        return 0;
    }
    return 1;
}

static RswSwitchRequest fx_request(const RswOrigin *origin,
                                   RswSwitchReason reason, uint64_t input_id,
                                   uint32_t caller_site)
{
    RswSwitchRequest request;
    memset(&request, 0, sizeof(request));
    request.input_id = input_id;
    request.caller_site = caller_site;
    request.reason = reason;
    request.origin = *origin;
    request.at_segment_entry = 0u;
    request.at_safe_boundary = 1u;
    request.origin_mapped = 1u;
    request.recovery_point_mapped = 1u;
    return request;
}

static int test_state_validation_and_names(void)
{
    RswOrigin origin = origin_at(0x100u);
    RswOrigin bad;
    RswState state = make_initial(&origin);
    RswState other;
    uint64_t digest;

    CHECK(rsw_origin_valid(&origin));
    bad = origin;
    bad.statement_no = 0u;
    CHECK(!rsw_origin_valid(&bad));
    bad = origin;
    bad.source_offset = bad.converted_offset + 1u;
    CHECK(!rsw_origin_valid(&bad));
    CHECK(!rsw_origin_valid(NULL));

    rsw_state_init(NULL, 1u, 1u, &origin);
    EXPECT_STATUS(rsw_validate_state(NULL), RSW_ERR_NULL_ARGUMENT);
    EXPECT_STATUS(rsw_validate_state(&state), RSW_OK);

    other = state;
    other.instance_id = 0u;
    EXPECT_STATUS(rsw_validate_state(&other), RSW_ERR_INVALID_STATE);
    other = state;
    other.cursor = bad;
    EXPECT_STATUS(rsw_validate_state(&other), RSW_ERR_INVALID_ORIGIN);

    other = state;
    other.global_count = 2u;
    other.globals[1] = other.globals[0];
    EXPECT_STATUS(rsw_validate_state(&other), RSW_ERR_INVALID_STATE);

    other = state;
    other.frame_count = 2u;
    other.frames[1] = other.frames[0];
    EXPECT_STATUS(rsw_validate_state(&other), RSW_ERR_INVALID_STATE);

    other = state;
    other.frames[0].local_count = 2u;
    other.frames[0].locals[1] = other.frames[0].locals[0];
    EXPECT_STATUS(rsw_validate_state(&other), RSW_ERR_INVALID_STATE);

    other = state;
    other.wait.active = 1u;
    other.wait.mask = 0u;
    other.wait.generation = 1u;
    other.wait.resume_statement_no = 1u;
    EXPECT_STATUS(rsw_validate_state(&other), RSW_ERR_INVALID_STATE);

    other = state;
    other.wait.mask = 4u;
    EXPECT_STATUS(rsw_validate_state(&other), RSW_ERR_INVALID_STATE);

    other = state;
    CHECK(rsw_state_equal(&state, &other));
    digest = rsw_state_digest(&state);
    CHECK(digest == rsw_state_digest(&other));
    other.globals[RSW_MAX_GLOBALS - 1u].id = 999u;
    other.globals[RSW_MAX_GLOBALS - 1u].value = 0xdeadbeefu;
    CHECK(rsw_state_equal(&state, &other));
    CHECK(rsw_state_digest(&other) == digest);
    other.globals[0].value += 1u;
    CHECK(!rsw_state_equal(&state, &other));
    CHECK(rsw_state_digest(&other) != digest);
    CHECK(!rsw_state_equal(&state, NULL));
    CHECK(rsw_state_digest(NULL) == 0u);

    CHECK(strcmp(rsw_status_name(RSW_ERR_PENDING_COMMAND),
                 "RSW_ERR_PENDING_COMMAND") == 0);
    CHECK(strcmp(rsw_status_name(RSW_OK), "RSW_OK") == 0);
    CHECK(strcmp(rsw_mode_name(RSW_MODE_NATIVE), "native") == 0);
    CHECK(strcmp(rsw_command_kind_name(RSW_CMD_VOICE), "voice") == 0);
    CHECK(strcmp(rsw_phase_name(RSW_CMD_PHASE_COMMITTED), "committed") == 0);
    CHECK(strcmp(rsw_reason_name(RSW_SWITCH_TYPE_CHANGE), "type-change") == 0);
    return 1;
}

static int test_unsupported_roundtrip(void)
{
    FxProgram program;
    FxOp *op;
    RswState initial;
    FxRun rt;
    FxRun baseline;
    RswSwitchRequest request;
    RswHandoff handoff;
    RswReturnInfo info;
    RswState before_switch;
    const RswTraceEntry *trace;

    fx_program_init(&program, 0x100u);
    op = fx_add_op(&program, FX_FLAG);
    op->arg = 0x11u;
    op->var_id = 10u;
    op->var_type = 1u;
    op->caller_site = 0x438820u;
    op = fx_add_op(&program, FX_UNSUPPORTED);
    op->arg = 0x22u;
    op->var_id = 11u;
    op->var_type = 2u;
    op->caller_site = 0x438840u;
    op = fx_add_op(&program, FX_VOICE);
    op->arg = 0x33u;
    op->caller_site = 0x4389A0u;
    op = fx_add_op(&program, FX_LAYER);
    op->arg = 0x44u;
    op->caller_site = 0x4389B0u;

    initial = make_initial(&program.ops[0].origin);
    EXPECT_STATUS(fx_run_init(&rt, &initial), RSW_OK);

    EXPECT_STATUS(fx_exec_op(&rt, &program, 0u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    CHECK(rt.native_effects == 1u);
    CHECK(rsw_origin_equal(&rsw_machine_state(&rt.machine)->cursor,
                           &program.ops[1].origin));
    CHECK(rt.machine.ledger_count == 1u);
    CHECK(rt.machine.native_steps_in_segment == 1u);
    before_switch = *rsw_machine_state(&rt.machine);

    request = fx_request(&program.ops[1].origin,
                         RSW_SWITCH_UNSUPPORTED_OPCODE, 0x9001u, 0x472FBDu);
    memset(&handoff, 0, sizeof(handoff));
    handoff.token = 999u;
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &handoff),
                  RSW_OK);
    CHECK(rsw_machine_mode(&rt.machine) == RSW_MODE_REFERENCE);
    CHECK(handoff.token == 1u);
    CHECK(handoff.input_id == 0x9001u);
    CHECK(handoff.caller_site == 0x472FBDu);
    CHECK(handoff.reason == RSW_SWITCH_UNSUPPORTED_OPCODE);
    CHECK(rsw_origin_equal(&handoff.origin, &program.ops[1].origin));
    CHECK(handoff.native_steps_at_switch == 1u);
    CHECK(rsw_state_equal(&handoff.entry_state, &before_switch));
    CHECK(handoff.entry_state.frame_count == 1u);
    CHECK(handoff.entry_state.global_count == 1u);
    CHECK(rt.machine.trace_count == 1u);

    EXPECT_STATUS(fx_exec_range(&rt, &program, 1u, 2u,
                                FX_EXEC_SWITCHED_REF, &handoff),
                  RSW_OK);
    CHECK(rt.reference_effects == 2u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_TEXT) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_VOICE) == 1u);
    CHECK(rsw_origin_equal(&rsw_machine_state(&rt.machine)->cursor,
                           &program.ops[3].origin));

    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &handoff, &info), RSW_OK);
    CHECK(rsw_machine_mode(&rt.machine) == RSW_MODE_NATIVE);
    CHECK(info.token == 1u);
    CHECK(info.input_id == 0x9001u);
    CHECK(info.reason == RSW_SWITCH_UNSUPPORTED_OPCODE);
    CHECK(rsw_origin_equal(&info.origin, &program.ops[1].origin));
    CHECK(info.reference_steps == 2u);
    CHECK(info.state_changed == 1u);
    CHECK(info.entry.stack_depth == 1u);
    CHECK(info.exit.stack_depth == 1u);
    CHECK(info.entry.global_count == 1u);
    CHECK(info.exit.global_count == 2u);
    CHECK(rsw_origin_equal(&info.exit.cursor, &program.ops[3].origin));
    CHECK(!info.exit.wait.active);
    CHECK(rt.machine.trace_count == 2u);
    CHECK(rt.machine.roundtrip_count == 1u);
    CHECK(rt.machine.native_steps_in_segment == 0u);

    trace = rsw_trace_at(&rt.machine, 0u);
    CHECK(trace != NULL);
    CHECK(trace->kind == RSW_TRACE_TO_REFERENCE);
    CHECK(trace->token == 1u);
    CHECK(trace->input_id == 0x9001u);
    CHECK(trace->caller_site == 0x472FBDu);
    CHECK(rsw_origin_equal(&trace->origin, &program.ops[1].origin));
    CHECK(trace->stack_depth_before == 1u);
    CHECK(trace->stack_depth_after == 1u);
    CHECK(trace->ledger_count == 1u);
    CHECK(trace->state_digest_before == rsw_state_digest(&before_switch));
    CHECK(trace->state_digest_after == trace->state_digest_before);

    trace = rsw_trace_at(&rt.machine, 1u);
    CHECK(trace != NULL);
    CHECK(trace->kind == RSW_TRACE_TO_NATIVE);
    CHECK(trace->token == 1u);
    CHECK(trace->input_id == 0x9001u);
    CHECK(trace->caller_site == 0x472FBDu);
    CHECK(trace->stack_depth_before == 1u);
    CHECK(trace->stack_depth_after == 1u);
    CHECK(trace->ledger_count == 3u);
    CHECK(trace->reference_steps == 2u);
    CHECK(trace->state_digest_before ==
          rsw_state_digest(&handoff.entry_state));
    CHECK(trace->state_digest_after ==
          rsw_state_digest(rsw_machine_state(&rt.machine)));
    CHECK(rsw_trace_at(&rt.machine, 2u) == NULL);

    EXPECT_STATUS(fx_exec_op(&rt, &program, 3u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    CHECK(rt.native_effects == 2u);
    CHECK(rsw_origin_equal(&rsw_machine_state(&rt.machine)->cursor,
                           &program.terminal));
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_FLAG) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_LAYER) == 1u);
    CHECK(rsw_attempted_count(&rt.machine, RSW_CMD_FLAG) == 1u);
    CHECK(rsw_rejected_count(&rt.machine, RSW_CMD_FLAG) == 0u);
    CHECK(rt.machine.input_consumed == 0u);

    EXPECT_STATUS(fx_run_init(&baseline, &initial), RSW_OK);
    EXPECT_STATUS(fx_exec_range(&baseline, &program, 0u, program.count,
                                FX_EXEC_PURE_REF, NULL),
                  RSW_OK);
    CHECK(fx_compare_final(&rt, &baseline));
    CHECK(baseline.machine.switch_count == 0u);
    CHECK(baseline.machine.roundtrip_count == 0u);
    CHECK(baseline.machine.trace_count == 0u);
    CHECK(rt.machine.ledger_count == 4u);
    CHECK(rt.machine.next_command_sequence == 5u);
    CHECK(rsw_committed_count(&baseline.machine, RSW_CMD_TEXT) == 1u);
    CHECK(rsw_committed_count(&baseline.machine, RSW_CMD_VOICE) == 1u);
    return 1;
}

static int test_type_and_resource_roundtrips(void)
{
    FxProgram program;
    FxOp *op;
    RswState initial;
    FxRun rt;
    FxRun baseline;
    RswSwitchRequest request;
    RswHandoff h1;
    RswHandoff h2;
    RswReturnInfo info;
    const RswTraceEntry *trace;

    fx_program_init(&program, 0x200u);
    op = fx_add_op(&program, FX_SAVE);
    op->arg = 0x50u;
    op = fx_add_op(&program, FX_SET_VAR);
    op->var_id = 10u;
    op->var_type = 1u;
    op->expected_type = 1u;
    op->arg = 777u;
    op = fx_add_op(&program, FX_SHOW);
    op->arg = 0x60u;
    op = fx_add_op(&program, FX_CALL);
    op->arg = 42u;
    op->frame_id = 2u;
    op->caller_site = 0x439000u;
    op->local_id = 101u;
    op->local_type = 2u;
    op = fx_add_op(&program, FX_RESOURCE);
    op->arg = 0x70u;
    op->var_id = 101u;
    op->var_type = 1u;
    op = fx_add_op(&program, FX_RETURN);
    op = fx_add_op(&program, FX_VOICE);
    op->arg = 0x80u;
    op = fx_add_op(&program, FX_SAVE);
    op->arg = 0x90u;

    initial = make_initial(&program.ops[0].origin);
    initial.globals[0].type_tag = 3u;
    initial.globals[0].value = 99u;
    EXPECT_STATUS(fx_run_init(&rt, &initial), RSW_OK);

    EXPECT_STATUS(fx_exec_op(&rt, &program, 0u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    CHECK(rt.machine.native_steps_in_segment == 1u);
    CHECK(rsw_machine_state(&rt.machine)->globals[0].type_tag == 3u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_SAVE) == 1u);

    request = fx_request(&program.ops[1].origin, RSW_SWITCH_TYPE_CHANGE,
                         0x9101u, 0x472FBDu);
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &h1),
                  RSW_OK);
    CHECK(h1.token == 1u);
    CHECK(h1.entry_state.globals[0].type_tag == 3u);
    CHECK(h1.entry_state.globals[0].value == 99u);
    CHECK(h1.entry_state.frame_count == 1u);
    CHECK(h1.native_steps_at_switch == 1u);

    EXPECT_STATUS(fx_exec_range(&rt, &program, 1u, 2u,
                                FX_EXEC_SWITCHED_REF, &h1),
                  RSW_OK);
    CHECK(rsw_machine_state(&rt.machine)->globals[0].type_tag == 1u);
    CHECK(rsw_machine_state(&rt.machine)->globals[0].value == 777u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_TEXT) == 1u);
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &h1, &info), RSW_OK);
    CHECK(info.token == 1u);
    CHECK(info.reference_steps == 2u);
    CHECK(info.entry.stack_depth == 1u);
    CHECK(info.exit.stack_depth == 1u);
    CHECK(info.state_changed == 1u);
    CHECK(rsw_origin_equal(&info.exit.cursor, &program.ops[3].origin));

    EXPECT_STATUS(fx_exec_op(&rt, &program, 3u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    CHECK(rsw_machine_state(&rt.machine)->frame_count == 2u);
    CHECK(rsw_machine_state(&rt.machine)->frames[1].locals[0].id == 101u);
    CHECK(rsw_machine_state(&rt.machine)->frames[1].locals[0].type_tag == 2u);
    CHECK(rsw_machine_state(&rt.machine)->frames[1].locals[0].value == 42u);
    CHECK(rt.machine.native_steps_in_segment == 1u);

    request = fx_request(&program.ops[4].origin,
                         RSW_SWITCH_RESOURCE_FAILURE, 0x9102u, 0x472FBDu);
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &h2),
                  RSW_OK);
    CHECK(h2.token == 2u);
    CHECK(h2.entry_state.frame_count == 2u);
    CHECK(h2.entry_state.frames[1].locals[0].id == 101u);
    CHECK(h2.entry_state.frames[1].locals[0].type_tag == 2u);
    CHECK(h2.entry_state.frames[1].locals[0].value == 42u);
    CHECK(h2.native_steps_at_switch == 1u);
    CHECK(rt.machine.ledger_count == 2u);

    EXPECT_STATUS(fx_exec_range(&rt, &program, 4u, 2u,
                                FX_EXEC_SWITCHED_REF, &h2),
                  RSW_OK);
    CHECK(rt.stub_callbacks == 1u);
    CHECK(rsw_machine_state(&rt.machine)->frame_count == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_LAYER) == 1u);
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &h2, &info), RSW_OK);
    CHECK(info.token == 2u);
    CHECK(info.input_id == 0x9102u);
    CHECK(info.reference_steps == 2u);
    CHECK(info.entry.stack_depth == 2u);
    CHECK(info.exit.stack_depth == 1u);
    CHECK(info.entry.local_count == 2u);
    CHECK(info.exit.local_count == 1u);
    CHECK(info.state_changed == 1u);
    CHECK(rsw_origin_equal(&info.exit.cursor, &program.ops[6].origin));
    CHECK(rt.machine.trace_count == 4u);

    EXPECT_STATUS(fx_exec_op(&rt, &program, 6u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    EXPECT_STATUS(fx_exec_op(&rt, &program, 7u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    CHECK(rsw_origin_equal(&rsw_machine_state(&rt.machine)->cursor,
                           &program.terminal));
    CHECK(rt.native_effects == 4u);
    CHECK(rt.reference_effects == 4u);
    CHECK(rt.machine.native_steps_total == 4u);
    CHECK(rt.machine.reference_steps_total == 4u);
    CHECK(rt.machine.switch_count == 2u);
    CHECK(rt.machine.roundtrip_count == 2u);
    CHECK(rt.machine.next_handoff_token == 3u);
    CHECK(rt.machine.ledger_count == 5u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_SAVE) == 2u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_TEXT) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_LAYER) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_VOICE) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_FLAG) == 0u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_INPUT) == 0u);
    CHECK(rsw_origin_valid(&rsw_machine_state(&rt.machine)->cursor));

    trace = rsw_trace_at(&rt.machine, 1u);
    CHECK(trace != NULL);
    CHECK(trace->kind == RSW_TRACE_TO_NATIVE);
    CHECK(trace->token == 1u);
    CHECK(trace->ledger_count == 2u);
    CHECK(trace->reference_steps == 2u);
    trace = rsw_trace_at(&rt.machine, 2u);
    CHECK(trace != NULL);
    CHECK(trace->kind == RSW_TRACE_TO_REFERENCE);
    CHECK(trace->token == 2u);
    CHECK(trace->stack_depth_before == 2u);
    CHECK(trace->stack_depth_after == 2u);
    CHECK(trace->ledger_count == 2u);
    trace = rsw_trace_at(&rt.machine, 3u);
    CHECK(trace != NULL);
    CHECK(trace->kind == RSW_TRACE_TO_NATIVE);
    CHECK(trace->token == 2u);
    CHECK(trace->stack_depth_before == 2u);
    CHECK(trace->stack_depth_after == 1u);
    CHECK(trace->ledger_count == 3u);
    CHECK(trace->reference_steps == 2u);

    EXPECT_STATUS(fx_run_init(&baseline, &initial), RSW_OK);
    EXPECT_STATUS(fx_exec_range(&baseline, &program, 0u, program.count,
                                FX_EXEC_PURE_REF, NULL),
                  RSW_OK);
    CHECK(fx_compare_final(&rt, &baseline));
    CHECK(baseline.stub_callbacks == 1u);
    CHECK(rt.machine.input_consumed == 0u);
    CHECK(rt.machine.active_handoff.token == 0u);
    CHECK(rt.machine.state.frame_count == 1u);
    CHECK(rsw_committed_count(&baseline.machine, RSW_CMD_SAVE) == 2u);
    return 1;
}

static int test_no_recovery_entry_switch(void)
{
    FxProgram program;
    FxOp *op;
    RswState initial;
    RswState before;
    FxRun rt;
    FxRun baseline;
    RswSwitchRequest request;
    RswHandoff handoff;
    RswReturnInfo info;

    fx_program_init(&program, 0x280u);
    op = fx_add_op(&program, FX_RESOURCE);
    op->arg = 0xA0u;
    op->var_id = 12u;
    op->var_type = 1u;
    op = fx_add_op(&program, FX_SHOW);
    op->arg = 0xA1u;
    op = fx_add_op(&program, FX_VOICE);
    op->arg = 0xA2u;

    initial = make_initial(&program.ops[0].origin);
    EXPECT_STATUS(fx_run_init(&rt, &initial), RSW_OK);
    before = *rsw_machine_state(&rt.machine);
    EXPECT_STATUS(rsw_native_enter_segment(&rt.machine,
                                           &program.ops[0].origin),
                  RSW_OK);
    CHECK(rt.machine.segment_entries == 1u);
    CHECK(rt.machine.native_steps_in_segment == 0u);
    CHECK(rt.native_effects == 0u);
    CHECK(rt.machine.ledger_count == 0u);

    request = fx_request(&program.ops[0].origin,
                         RSW_SWITCH_ENTRY_NO_RECOVERY_POINT,
                         0x9201u, 0x472FBDu);
    request.at_segment_entry = 1u;
    request.recovery_point_mapped = 0u;
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &handoff),
                  RSW_OK);
    CHECK(handoff.token == 1u);
    CHECK(handoff.native_steps_at_switch == 0u);
    CHECK(handoff.at_segment_entry == 1u);
    CHECK(handoff.recovery_point_mapped == 0u);
    CHECK(rsw_state_equal(&handoff.entry_state, &before));
    CHECK(rt.native_effects == 0u);
    CHECK(rt.machine.ledger_count == 0u);
    CHECK(rt.machine.native_steps_total == 0u);

    EXPECT_STATUS(fx_exec_range(&rt, &program, 0u, program.count,
                                FX_EXEC_SWITCHED_REF, &handoff),
                  RSW_OK);
    CHECK(rt.native_effects == 0u);
    CHECK(rt.reference_effects == 3u);
    CHECK(rt.stub_callbacks == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_LAYER) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_TEXT) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_VOICE) == 1u);
    CHECK(rt.machine.ledger_count == 3u);

    memset(&info, 0, sizeof(info));
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &handoff, &info), RSW_OK);
    CHECK(info.token == 1u);
    CHECK(info.reference_steps == 3u);
    CHECK(info.state_changed == 1u);
    CHECK(info.entry.stack_depth == 1u);
    CHECK(info.exit.stack_depth == 1u);
    CHECK(rsw_origin_equal(&info.exit.cursor, &program.terminal));
    CHECK(rt.machine.native_steps_total == 0u);
    CHECK(rt.machine.native_steps_in_segment == 0u);
    CHECK(rt.machine.roundtrip_count == 1u);
    CHECK(rt.machine.trace_count == 2u);

    EXPECT_STATUS(fx_run_init(&baseline, &initial), RSW_OK);
    EXPECT_STATUS(fx_exec_range(&baseline, &program, 0u, program.count,
                                FX_EXEC_PURE_REF, NULL),
                  RSW_OK);
    CHECK(fx_compare_final(&rt, &baseline));
    CHECK(rt.stub_callbacks == 1u);
    CHECK(baseline.stub_callbacks == 1u);
    CHECK(rt.machine.input_consumed == 0u);
    return 1;
}

static int test_unrecoverable_rejections(void)
{
    FxProgram program;
    FxOp *op;
    RswState initial;
    RswState before;
    FxRun rt;
    RswSwitchRequest request;
    RswHandoff out;

    fx_program_init(&program, 0x300u);
    op = fx_add_op(&program, FX_FLAG);
    op->arg = 0x11u;
    op->var_id = 10u;
    op->var_type = 1u;
    op = fx_add_op(&program, FX_UNSUPPORTED);
    op->arg = 0x22u;
    op->var_id = 11u;
    op->var_type = 1u;

    initial = make_initial(&program.ops[0].origin);
    EXPECT_STATUS(fx_run_init(&rt, &initial), RSW_OK);
    EXPECT_STATUS(fx_exec_op(&rt, &program, 0u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    before = *rsw_machine_state(&rt.machine);
    CHECK(rt.machine.native_steps_in_segment == 1u);
    CHECK(rt.machine.ledger_count == 1u);
    CHECK(rt.machine.native_steps_total == 1u);

    request = fx_request(&program.ops[1].origin,
                         RSW_SWITCH_UNSUPPORTED_OPCODE, 0x9301u, 0x472FBDu);
    memset(&out, 0, sizeof(out));
    out.token = 777u;

    {
        RswSwitchRequest bad = request;
        bad.origin = program.ops[0].origin;
        EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &bad, &out),
                      RSW_ERR_ORIGIN_MISMATCH);
    }
    {
        RswSwitchRequest bad = request;
        bad.origin_mapped = 0u;
        EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &bad, &out),
                      RSW_ERR_ORIGIN_UNMAPPED);
    }
    {
        RswSwitchRequest bad = request;
        bad.at_safe_boundary = 0u;
        EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &bad, &out),
                      RSW_ERR_UNSAFE_BOUNDARY);
    }
    {
        RswSwitchRequest bad = request;
        bad.recovery_point_mapped = 0u;
        EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &bad, &out),
                      RSW_ERR_NO_RECOVERY_POINT);
    }
    {
        RswSwitchRequest bad = request;
        bad.reason = RSW_SWITCH_ENTRY_NO_RECOVERY_POINT;
        bad.at_segment_entry = 1u;
        bad.recovery_point_mapped = 0u;
        EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &bad, &out),
                      RSW_ERR_NO_RECOVERY_POINT);
    }
    {
        RswSwitchRequest bad = request;
        bad.input_id = 0u;
        EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &bad, &out),
                      RSW_ERR_INVALID_REQUEST);
    }
    {
        RswSwitchRequest bad = request;
        bad.caller_site = 0u;
        EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &bad, &out),
                      RSW_ERR_INVALID_REQUEST);
    }
    {
        RswSwitchRequest bad = request;
        bad.reason = (RswSwitchReason)99;
        EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &bad, &out),
                      RSW_ERR_INVALID_REASON);
    }
    {
        RswSwitchRequest bad = request;
        bad.origin.statement_no = 0u;
        EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &bad, &out),
                      RSW_ERR_INVALID_ORIGIN);
    }
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, NULL, &out),
                  RSW_ERR_NULL_ARGUMENT);
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, NULL),
                  RSW_ERR_NULL_ARGUMENT);

    CHECK(out.token == 777u);
    CHECK(rsw_machine_mode(&rt.machine) == RSW_MODE_NATIVE);
    CHECK(rsw_state_equal(&before, rsw_machine_state(&rt.machine)));
    CHECK(rt.machine.ledger_count == 1u);
    CHECK(rt.machine.switch_count == 0u);
    CHECK(rt.machine.roundtrip_count == 0u);
    CHECK(rt.machine.trace_count == 0u);
    CHECK(rt.machine.next_handoff_token == 1u);
    CHECK(rt.machine.active_handoff.token == 0u);
    CHECK(rt.machine.native_steps_in_segment == 1u);
    CHECK(rt.machine.native_steps_total == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_FLAG) == 1u);

    EXPECT_STATUS(rsw_native_enter_segment(&rt.machine,
                                           &program.ops[0].origin),
                  RSW_ERR_ORIGIN_MISMATCH);
    CHECK(rt.machine.native_steps_in_segment == 1u);
    return 1;
}

static int test_duplicate_and_tampered_handoff(void)
{
    FxProgram program;
    FxOp *op;
    RswState initial;
    FxRun rt;
    FxRun baseline;
    RswSwitchRequest request;
    RswHandoff handoff;
    RswHandoff bad;
    RswHandoff other;
    RswReturnInfo info;
    RswState before;
    RswState next;
    const RswTraceEntry *trace;

    fx_program_init(&program, 0x380u);
    op = fx_add_op(&program, FX_SHOW);
    op->arg = 0x41u;
    op = fx_add_op(&program, FX_VOICE);
    op->arg = 0x42u;
    op = fx_add_op(&program, FX_SAVE);
    op->arg = 0x43u;

    initial = make_initial(&program.ops[0].origin);
    EXPECT_STATUS(fx_run_init(&rt, &initial), RSW_OK);
    EXPECT_STATUS(fx_exec_op(&rt, &program, 0u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    CHECK(rt.machine.trace_count == 0u);

    request = fx_request(&program.ops[1].origin,
                         RSW_SWITCH_UNSUPPORTED_OPCODE, 0x9401u, 0x472FBDu);
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &handoff),
                  RSW_OK);
    before = *rsw_machine_state(&rt.machine);
    CHECK(handoff.token == 1u);
    CHECK(rt.machine.trace_count == 1u);
    CHECK(rt.machine.switch_count == 1u);
    CHECK(rt.machine.ledger_count == 1u);

    memset(&other, 0, sizeof(other));
    other.token = 888u;
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &other),
                  RSW_ERR_DUPLICATE_SWITCH);
    CHECK(other.token == 888u);
    CHECK(rsw_machine_mode(&rt.machine) == RSW_MODE_REFERENCE);
    CHECK(rsw_state_equal(&before, rsw_machine_state(&rt.machine)));
    CHECK(rt.machine.trace_count == 1u);
    CHECK(rt.machine.switch_count == 1u);
    CHECK(rt.machine.ledger_count == 1u);
    CHECK(rt.machine.active_handoff.token == 1u);

    next = before;
    next.cursor = program.ops[2].origin;
    next.logic_time += 1u;
    bad = handoff;
    bad.entry_state.frames[0].locals[0].value += 1u;
    EXPECT_STATUS(rsw_commit_reference_step(&rt.machine, &bad, &next),
                  RSW_ERR_HANDOFF_MISMATCH);
    CHECK(rsw_state_equal(&before, rsw_machine_state(&rt.machine)));
    CHECK(rt.machine.reference_steps_total == 0u);
    CHECK(rt.machine.reference_steps_roundtrip == 0u);

    bad = handoff;
    bad.caller_site += 1u;
    EXPECT_STATUS(rsw_commit_reference_step(&rt.machine, &bad, &next),
                  RSW_ERR_HANDOFF_MISMATCH);
    CHECK(rsw_state_equal(&before, rsw_machine_state(&rt.machine)));

    bad = handoff;
    bad.token += 7u;
    EXPECT_STATUS(rsw_commit_reference_step(&rt.machine, &bad, &next),
                  RSW_ERR_STALE_HANDOFF);
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &bad, &info),
                  RSW_ERR_STALE_HANDOFF);
    CHECK(rsw_machine_mode(&rt.machine) == RSW_MODE_REFERENCE);
    CHECK(rsw_state_equal(&before, rsw_machine_state(&rt.machine)));
    CHECK(rt.machine.roundtrip_count == 0u);

    EXPECT_STATUS(fx_exec_op(&rt, &program, 1u, FX_EXEC_SWITCHED_REF,
                             &handoff),
                  RSW_OK);
    CHECK(rt.machine.reference_steps_roundtrip == 1u);
    CHECK(rsw_origin_equal(&rsw_machine_state(&rt.machine)->cursor,
                           &program.ops[2].origin));
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &bad, &info),
                  RSW_ERR_STALE_HANDOFF);
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &handoff, &info), RSW_OK);
    CHECK(info.token == 1u);
    CHECK(info.input_id == 0x9401u);
    CHECK(info.reason == RSW_SWITCH_UNSUPPORTED_OPCODE);
    CHECK(info.reference_steps == 1u);
    CHECK(info.state_changed == 1u);
    CHECK(info.entry.stack_depth == 1u);
    CHECK(info.exit.stack_depth == 1u);
    CHECK(rt.machine.trace_count == 2u);
    CHECK(rt.machine.roundtrip_count == 1u);

    before = *rsw_machine_state(&rt.machine);
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &handoff, &info),
                  RSW_ERR_DUPLICATE_SWITCH);
    CHECK(rsw_machine_mode(&rt.machine) == RSW_MODE_NATIVE);
    CHECK(rsw_state_equal(&before, rsw_machine_state(&rt.machine)));
    CHECK(rt.machine.trace_count == 2u);
    CHECK(rt.machine.roundtrip_count == 1u);

    trace = rsw_trace_at(&rt.machine, 0u);
    CHECK(trace != NULL);
    CHECK(trace->kind == RSW_TRACE_TO_REFERENCE);
    CHECK(trace->input_id == 0x9401u);
    trace = rsw_trace_at(&rt.machine, 1u);
    CHECK(trace != NULL);
    CHECK(trace->kind == RSW_TRACE_TO_NATIVE);
    CHECK(trace->input_id == 0x9401u);

    EXPECT_STATUS(fx_exec_op(&rt, &program, 2u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    EXPECT_STATUS(fx_run_init(&baseline, &initial), RSW_OK);
    EXPECT_STATUS(fx_exec_range(&baseline, &program, 0u, program.count,
                                FX_EXEC_PURE_REF, NULL),
                  RSW_OK);
    CHECK(fx_compare_final(&rt, &baseline));
    return 1;
}

static int test_committed_replay_and_unknown(void)
{
    FxProgram program;
    FxOp *op;
    RswState initial;
    FxRun rt;
    FxRun baseline;
    FxRun unknown;
    FxRun err;
    RswSwitchRequest request;
    RswHandoff handoff;
    RswReturnInfo info;
    RswCommandRecord record;
    RswState before;

    fx_program_init(&program, 0x400u);
    op = fx_add_op(&program, FX_FLAG);
    op->arg = 0x11u;
    op->var_id = 10u;
    op->var_type = 1u;
    op = fx_add_op(&program, FX_VOICE);
    op->arg = 0x22u;
    op = fx_add_op(&program, FX_SAVE);
    op->arg = 0x33u;

    initial = make_initial(&program.ops[0].origin);
    EXPECT_STATUS(fx_run_init(&rt, &initial), RSW_OK);
    EXPECT_STATUS(fx_exec_op(&rt, &program, 0u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    CHECK(rt.machine.ledger_count == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_FLAG) == 1u);

    request = fx_request(&program.ops[0].origin,
                         RSW_SWITCH_UNSUPPORTED_OPCODE, 0x9501u, 0x472FBDu);
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &handoff),
                  RSW_ERR_ORIGIN_MISMATCH);
    CHECK(rsw_machine_mode(&rt.machine) == RSW_MODE_NATIVE);
    CHECK(rt.machine.ledger_count == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_FLAG) == 1u);
    CHECK(rt.machine.switch_count == 0u);

    request = fx_request(&program.ops[1].origin,
                         RSW_SWITCH_UNSUPPORTED_OPCODE, 0x9501u, 0x472FBDu);
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &handoff),
                  RSW_OK);
    CHECK(handoff.entry_state.frame_count == 1u);
    CHECK(rt.machine.ledger_count == 1u);
    EXPECT_STATUS(fx_exec_op(&rt, &program, 1u, FX_EXEC_SWITCHED_REF,
                             &handoff),
                  RSW_OK);
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &handoff, &info), RSW_OK);
    EXPECT_STATUS(fx_exec_op(&rt, &program, 2u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    CHECK(rt.machine.ledger_count == 3u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_FLAG) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_VOICE) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_SAVE) == 1u);
    CHECK(rt.machine.ledger[0].kind == RSW_CMD_FLAG);
    CHECK(rt.machine.ledger[1].kind == RSW_CMD_VOICE);
    CHECK(rt.machine.ledger[2].kind == RSW_CMD_SAVE);
    CHECK(rt.machine.ledger[0].sequence == 1u);
    CHECK(rt.machine.ledger[1].sequence == 2u);
    CHECK(rt.machine.ledger[2].sequence == 3u);
    EXPECT_STATUS(fx_run_init(&baseline, &initial), RSW_OK);
    EXPECT_STATUS(fx_exec_range(&baseline, &program, 0u, program.count,
                                FX_EXEC_PURE_REF, NULL),
                  RSW_OK);
    CHECK(fx_compare_final(&rt, &baseline));

    /* Unknown/pending command blocks every progression until resolved once. */
    EXPECT_STATUS(fx_run_init(&unknown, &initial), RSW_OK);
    before = *rsw_machine_state(&unknown.machine);
    EXPECT_STATUS(rsw_command_submit(&unknown.machine, RSW_CMD_VOICE, 0x71u,
                                     0x438820u, RSW_CMD_PHASE_PENDING,
                                     &record),
                  RSW_OK);
    CHECK(record.sequence == 1u);
    CHECK(record.phase == RSW_CMD_PHASE_PENDING);
    CHECK(rsw_attempted_count(&unknown.machine, RSW_CMD_VOICE) == 1u);
    CHECK(rsw_committed_count(&unknown.machine, RSW_CMD_VOICE) == 0u);
    CHECK(rsw_unresolved_count(&unknown.machine) == 1u);
    CHECK(unknown.machine.next_command_sequence == 2u);

    EXPECT_STATUS(rsw_command_submit(&unknown.machine, RSW_CMD_TEXT, 0x72u,
                                     0x438820u, RSW_CMD_PHASE_COMMITTED,
                                     NULL),
                  RSW_ERR_PENDING_COMMAND);
    CHECK(unknown.machine.ledger_count == 1u);
    CHECK(unknown.machine.next_command_sequence == 2u);
    CHECK(rsw_attempted_count(&unknown.machine, RSW_CMD_TEXT) == 0u);

    request = fx_request(&program.ops[0].origin,
                         RSW_SWITCH_UNSUPPORTED_OPCODE, 0x9502u, 0x472FBDu);
    EXPECT_STATUS(rsw_switch_to_reference(&unknown.machine, &request,
                                          &handoff),
                  RSW_ERR_PENDING_COMMAND);
    CHECK(unknown.machine.switch_count == 0u);
    CHECK(unknown.machine.trace_count == 0u);

    {
        RswState next = before;
        next.cursor = program.ops[1].origin;
        next.logic_time += 1u;
        EXPECT_STATUS(rsw_commit_native_step(&unknown.machine, &next),
                      RSW_ERR_PENDING_COMMAND);
    }
    CHECK(rsw_state_equal(&before, rsw_machine_state(&unknown.machine)));

    EXPECT_STATUS(rsw_command_resolve(&unknown.machine, 1u,
                                      RSW_CMD_PHASE_PENDING, &record),
                  RSW_ERR_INVALID_PHASE);
    EXPECT_STATUS(rsw_command_resolve(&unknown.machine, 1u,
                                      RSW_CMD_PHASE_UNKNOWN, &record),
                  RSW_OK);
    CHECK(record.phase == RSW_CMD_PHASE_UNKNOWN);
    CHECK(rsw_unresolved_count(&unknown.machine) == 1u);
    CHECK(rsw_committed_count(&unknown.machine, RSW_CMD_VOICE) == 0u);
    EXPECT_STATUS(rsw_switch_to_reference(&unknown.machine, &request,
                                          &handoff),
                  RSW_ERR_PENDING_COMMAND);

    EXPECT_STATUS(rsw_command_resolve(&unknown.machine, 1u,
                                      RSW_CMD_PHASE_COMMITTED, &record),
                  RSW_OK);
    CHECK(record.phase == RSW_CMD_PHASE_COMMITTED);
    CHECK(rsw_unresolved_count(&unknown.machine) == 0u);
    CHECK(rsw_committed_count(&unknown.machine, RSW_CMD_VOICE) == 1u);
    EXPECT_STATUS(rsw_command_resolve(&unknown.machine, 1u,
                                      RSW_CMD_PHASE_FAILED, &record),
                  RSW_ERR_DUPLICATE_COMMAND);
    CHECK(record.phase == RSW_CMD_PHASE_COMMITTED);
    CHECK(rsw_committed_count(&unknown.machine, RSW_CMD_VOICE) == 1u);
    CHECK(rsw_rejected_count(&unknown.machine, RSW_CMD_VOICE) == 0u);
    EXPECT_STATUS(rsw_command_resolve(&unknown.machine, 999u,
                                      RSW_CMD_PHASE_COMMITTED, &record),
                  RSW_ERR_UNKNOWN_COMMAND);
    EXPECT_STATUS(rsw_command_resolve(&unknown.machine, 0u,
                                      RSW_CMD_PHASE_COMMITTED, &record),
                  RSW_ERR_UNKNOWN_COMMAND);

    {
        RswState next = before;
        next.cursor = program.ops[1].origin;
        next.logic_time += 1u;
        EXPECT_STATUS(rsw_commit_native_step(&unknown.machine, &next),
                      RSW_OK);
    }
    CHECK(unknown.machine.native_steps_total == 1u);

    /* An unconfirmed command enters the error flow and stays non-replayable. */
    EXPECT_STATUS(fx_run_init(&err, &initial), RSW_OK);
    before = *rsw_machine_state(&err.machine);
    EXPECT_STATUS(rsw_command_submit(&err.machine, RSW_CMD_SAVE, 0x81u,
                                     0x438820u, RSW_CMD_PHASE_UNKNOWN,
                                     &record),
                  RSW_OK);
    CHECK(record.sequence == 1u);
    CHECK(rsw_unresolved_count(&err.machine) == 1u);
    EXPECT_STATUS(rsw_enter_engine_error(&err.machine, 999u),
                  RSW_ERR_UNKNOWN_COMMAND);
    EXPECT_STATUS(rsw_enter_engine_error(&err.machine, 1u), RSW_OK);
    CHECK(rsw_machine_mode(&err.machine) == RSW_MODE_ERROR);
    CHECK(err.machine.error_sequence == 1u);
    CHECK(rsw_state_equal(&before, rsw_machine_state(&err.machine)));
    CHECK(err.machine.ledger_count == 1u);
    CHECK(err.machine.trace_count == 0u);
    CHECK(rsw_unresolved_count(&err.machine) == 1u);
    CHECK(rsw_committed_count(&err.machine, RSW_CMD_SAVE) == 0u);

    EXPECT_STATUS(rsw_switch_to_reference(&err.machine, &request, &handoff),
                  RSW_ERR_ENGINE_ERROR);
    {
        RswState next = before;
        next.cursor = program.ops[1].origin;
        next.logic_time += 1u;
        EXPECT_STATUS(rsw_commit_native_step(&err.machine, &next),
                      RSW_ERR_ENGINE_ERROR);
    }
    EXPECT_STATUS(rsw_command_submit(&err.machine, RSW_CMD_TEXT, 0x82u,
                                     0x438820u, RSW_CMD_PHASE_COMMITTED,
                                     NULL),
                  RSW_ERR_ENGINE_ERROR);
    EXPECT_STATUS(rsw_consume_input(&err.machine, 0x1001u, 7u, 1u, 1u, 1u),
                  RSW_ERR_ENGINE_ERROR);
    EXPECT_STATUS(rsw_command_resolve(&err.machine, 1u,
                                      RSW_CMD_PHASE_COMMITTED, &record),
                  RSW_ERR_ENGINE_ERROR);
    EXPECT_STATUS(rsw_enter_engine_error(&err.machine, 1u),
                  RSW_ERR_ENGINE_ERROR);
    CHECK(err.machine.ledger_count == 1u);
    CHECK(err.machine.next_command_sequence == 2u);
    CHECK(err.machine.input_consumed == 0u);
    CHECK(rsw_committed_count(&err.machine, RSW_CMD_SAVE) == 0u);

    {
        FxRun good;
        EXPECT_STATUS(fx_run_init(&good, &initial), RSW_OK);
        EXPECT_STATUS(rsw_command_submit(&good.machine, RSW_CMD_FLAG, 1u,
                                         0x438820u,
                                         RSW_CMD_PHASE_COMMITTED, NULL),
                      RSW_OK);
        EXPECT_STATUS(rsw_enter_engine_error(&good.machine, 1u),
                      RSW_ERR_INVALID_PHASE);
        CHECK(rsw_machine_mode(&good.machine) == RSW_MODE_NATIVE);
    }
    return 1;
}

static int test_command_categories_and_capacity(void)
{
    RswOrigin origin = origin_at(0x480u);
    RswState initial = make_initial(&origin);
    FxRun run;
    RswCommandRecord record;
    uint32_t i;
    uint32_t total_committed = 0u;
    uint64_t seq_before;
    uint32_t ledger_before;
    uint32_t flag_before;

    EXPECT_STATUS(fx_run_init(&run, &initial), RSW_OK);
    for (i = 1u; i < (uint32_t)RSW_CMD_KIND_COUNT; ++i) {
        RswCommandKind kind = (RswCommandKind)i;
        uint64_t argument = 0x100u + (uint64_t)i;
        EXPECT_STATUS(rsw_command_submit(&run.machine, kind, argument,
                                         0x438820u,
                                         RSW_CMD_PHASE_COMMITTED, &record),
                      RSW_OK);
        CHECK(record.sequence == (uint64_t)i);
        CHECK(record.kind == kind);
        CHECK(record.argument == argument);
        CHECK(record.caller_site == 0x438820u);
        CHECK(record.phase == RSW_CMD_PHASE_COMMITTED);
        CHECK(rsw_origin_equal(&record.origin, &origin));
        CHECK(record.instance_id == initial.instance_id);
        CHECK(record.generation == initial.generation);
        CHECK(rsw_attempted_count(&run.machine, kind) == 1u);
        CHECK(rsw_committed_count(&run.machine, kind) == 1u);
        CHECK(rsw_rejected_count(&run.machine, kind) == 0u);
    }
    CHECK(run.machine.ledger_count == 6u);
    CHECK(run.machine.next_command_sequence == 7u);
    CHECK(rsw_unresolved_count(&run.machine) == 0u);
    for (i = 0u; i < 6u; ++i) {
        const RswCommandRecord *entry = rsw_command_at(&run.machine, i);
        CHECK(entry != NULL);
        CHECK(entry->sequence == (uint64_t)i + 1u);
        CHECK(entry->kind == (RswCommandKind)(i + 1u));
    }
    CHECK(rsw_command_at(&run.machine, 6u) == NULL);

    EXPECT_STATUS(rsw_command_submit(&run.machine, (RswCommandKind)0, 1u,
                                     0x438820u, RSW_CMD_PHASE_COMMITTED,
                                     &record),
                  RSW_ERR_INVALID_REQUEST);
    EXPECT_STATUS(rsw_command_submit(&run.machine, RSW_CMD_TEXT, 1u, 0u,
                                     RSW_CMD_PHASE_COMMITTED, &record),
                  RSW_ERR_INVALID_REQUEST);
    EXPECT_STATUS(rsw_command_submit(&run.machine, RSW_CMD_TEXT, 1u,
                                     0x438820u, (RswCommandPhase)99,
                                     &record),
                  RSW_ERR_INVALID_PHASE);
    CHECK(run.machine.ledger_count == 6u);

    i = 6u;
    while (run.machine.ledger_count < RSW_MAX_COMMANDS) {
        RswCommandKind kind = (RswCommandKind)((i % 6u) + 1u);
        EXPECT_STATUS(rsw_command_submit(&run.machine, kind,
                                         0x200u + (uint64_t)i, 0x438820u,
                                         RSW_CMD_PHASE_COMMITTED, NULL),
                      RSW_OK);
        ++i;
    }
    CHECK(run.machine.ledger_count == RSW_MAX_COMMANDS);
    CHECK(run.machine.next_command_sequence ==
          (uint64_t)RSW_MAX_COMMANDS + 1u);
    for (i = 1u; i < (uint32_t)RSW_CMD_KIND_COUNT; ++i) {
        total_committed +=
            rsw_committed_count(&run.machine, (RswCommandKind)i);
    }
    CHECK(total_committed == RSW_MAX_COMMANDS);

    seq_before = run.machine.next_command_sequence;
    ledger_before = run.machine.ledger_count;
    flag_before = rsw_committed_count(&run.machine, RSW_CMD_FLAG);
    EXPECT_STATUS(rsw_command_submit(&run.machine, RSW_CMD_FLAG, 0xdeadu,
                                     0x438820u, RSW_CMD_PHASE_COMMITTED,
                                     &record),
                  RSW_ERR_CAPACITY);
    CHECK(run.machine.next_command_sequence == seq_before);
    CHECK(run.machine.ledger_count == ledger_before);
    CHECK(rsw_committed_count(&run.machine, RSW_CMD_FLAG) == flag_before);
    EXPECT_STATUS(rsw_command_resolve(&run.machine, 1u,
                                      RSW_CMD_PHASE_COMMITTED, &record),
                  RSW_ERR_DUPLICATE_COMMAND);
    EXPECT_STATUS(rsw_command_resolve(&run.machine, 999u,
                                      RSW_CMD_PHASE_COMMITTED, &record),
                  RSW_ERR_UNKNOWN_COMMAND);
    return 1;
}

static int test_wait_handoff_and_stale_input(void)
{
    FxProgram program;
    FxOp *op;
    RswState initial;
    FxRun rt;
    FxRun baseline;
    RswSwitchRequest request;
    RswHandoff handoff;
    RswReturnInfo info;
    RswState armed_state;
    RswState stale_before;
    RswState next;
    const RswTraceEntry *trace;

    fx_program_init(&program, 0x500u);
    op = fx_add_op(&program, FX_SHOW);
    op->arg = 0x31u;
    op = fx_add_op(&program, FX_WAIT);
    op->wait_mask = 0x4u;
    op->input_id = 0x555u;
    op->caller_site = 0x438830u;
    op->ticks = 5u;
    op = fx_add_op(&program, FX_VOICE);
    op->arg = 0x32u;

    initial = make_initial(&program.ops[0].origin);
    EXPECT_STATUS(fx_run_init(&rt, &initial), RSW_OK);
    EXPECT_STATUS(fx_exec_op(&rt, &program, 0u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    CHECK(rt.machine.ledger_count == 1u);

    armed_state = *rsw_machine_state(&rt.machine);
    armed_state.wait.active = 1u;
    armed_state.wait.mask = 0x4u;
    armed_state.wait.resume_statement_no = program.ops[1].origin.statement_no;
    armed_state.wait.generation = 1u;
    EXPECT_STATUS(rsw_commit_native_step(&rt.machine, &armed_state), RSW_OK);
    CHECK(rsw_machine_state(&rt.machine)->wait.active == 1u);
    CHECK(rsw_machine_state(&rt.machine)->wait.generation == 1u);
    CHECK(rt.machine.native_steps_total == 2u);
    CHECK(rt.machine.ledger_count == 1u);

    request = fx_request(&program.ops[1].origin,
                         RSW_SWITCH_UNSUPPORTED_OPCODE, 0x9601u, 0x472FBDu);
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &handoff),
                  RSW_OK);
    CHECK(handoff.entry_state.wait.active == 1u);
    CHECK(handoff.entry_state.wait.generation == 1u);
    CHECK(handoff.entry_state.wait.mask == 0x4u);
    CHECK(handoff.entry_state.wait.resume_statement_no ==
          program.ops[1].origin.statement_no);
    CHECK(rsw_origin_equal(&handoff.entry_state.cursor,
                           &program.ops[1].origin));
    stale_before = *rsw_machine_state(&rt.machine);
    CHECK(rt.machine.input_consumed == 0u);

    EXPECT_STATUS(rsw_consume_input(&rt.machine, initial.instance_id + 1u,
                                    initial.generation, 1u, 0x4u, 0x555u),
                  RSW_ERR_STALE_INPUT);
    EXPECT_STATUS(rsw_consume_input(&rt.machine, initial.instance_id,
                                    initial.generation + 1u, 1u, 0x4u,
                                    0x555u),
                  RSW_ERR_STALE_INPUT);
    EXPECT_STATUS(rsw_consume_input(&rt.machine, initial.instance_id,
                                    initial.generation, 2u, 0x4u, 0x555u),
                  RSW_ERR_STALE_INPUT);
    EXPECT_STATUS(rsw_consume_input(&rt.machine, initial.instance_id,
                                    initial.generation, 1u, 0x8u, 0x555u),
                  RSW_ERR_STALE_INPUT);
    EXPECT_STATUS(rsw_consume_input(&rt.machine, initial.instance_id,
                                    initial.generation, 1u, 0x4u, 0u),
                  RSW_ERR_INVALID_REQUEST);
    EXPECT_STATUS(rsw_consume_input(&rt.machine, initial.instance_id,
                                    initial.generation, 0u, 0x4u, 0x555u),
                  RSW_ERR_INVALID_REQUEST);
    EXPECT_STATUS(rsw_consume_input(&rt.machine, initial.instance_id,
                                    initial.generation, 1u, 0u, 0x555u),
                  RSW_ERR_INVALID_REQUEST);
    CHECK(rsw_state_equal(&stale_before, rsw_machine_state(&rt.machine)));
    CHECK(rt.machine.input_consumed == 0u);
    CHECK(rt.machine.ledger_count == 1u);

    EXPECT_STATUS(rsw_consume_input(&rt.machine, initial.instance_id,
                                    initial.generation, 1u, 0x5u, 0x555u),
                  RSW_OK);
    CHECK(rsw_machine_state(&rt.machine)->wait.active == 0u);
    CHECK(rsw_machine_state(&rt.machine)->wait.mask == 0u);
    CHECK(rsw_machine_state(&rt.machine)->wait.resume_statement_no == 0u);
    CHECK(rsw_machine_state(&rt.machine)->wait.generation == 2u);
    CHECK(rsw_machine_state(&rt.machine)->frame_count == 1u);
    CHECK(rsw_machine_state(&rt.machine)->logic_time ==
          stale_before.logic_time);
    CHECK(rt.machine.input_consumed == 1u);
    CHECK(rt.machine.last_input_id == 0x555u);

    EXPECT_STATUS(rsw_command_submit(&rt.machine, RSW_CMD_INPUT, 0x555u,
                                     program.ops[1].caller_site,
                                     RSW_CMD_PHASE_COMMITTED, NULL),
                  RSW_OK);
    CHECK(rt.machine.ledger_count == 2u);
    EXPECT_STATUS(rsw_consume_input(&rt.machine, initial.instance_id,
                                    initial.generation, 1u, 0x4u, 0x555u),
                  RSW_ERR_NOT_WAITING);
    CHECK(rt.machine.input_consumed == 1u);
    CHECK(rt.machine.ledger_count == 2u);

    next = *rsw_machine_state(&rt.machine);
    next.cursor = program.ops[2].origin;
    next.logic_time += program.ops[1].ticks;
    EXPECT_STATUS(rsw_commit_reference_step(&rt.machine, &handoff, &next),
                  RSW_OK);
    CHECK(rt.machine.reference_steps_roundtrip == 1u);
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &handoff, &info), RSW_OK);
    CHECK(info.token == 1u);
    CHECK(info.input_id == 0x9601u);
    CHECK(info.reference_steps == 1u);
    CHECK(info.state_changed == 1u);
    CHECK(info.entry.wait.active == 1u);
    CHECK(info.entry.wait.generation == 1u);
    CHECK(info.exit.wait.active == 0u);
    CHECK(info.exit.wait.generation == 2u);
    CHECK(info.entry.stack_depth == 1u);
    CHECK(info.exit.stack_depth == 1u);
    CHECK(rsw_origin_equal(&info.exit.cursor, &program.ops[2].origin));
    CHECK(rt.machine.trace_count == 2u);

    trace = rsw_trace_at(&rt.machine, 0u);
    CHECK(trace != NULL);
    CHECK(trace->wait_before.active == 1u);
    CHECK(trace->wait_before.generation == 1u);
    CHECK(trace->wait_after.generation == 1u);
    trace = rsw_trace_at(&rt.machine, 1u);
    CHECK(trace != NULL);
    CHECK(trace->wait_before.active == 1u);
    CHECK(trace->wait_before.generation == 1u);
    CHECK(trace->wait_after.active == 0u);
    CHECK(trace->wait_after.generation == 2u);
    CHECK(trace->ledger_count == 2u);
    CHECK(trace->reference_steps == 1u);

    EXPECT_STATUS(fx_exec_op(&rt, &program, 2u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    CHECK(rsw_origin_equal(&rsw_machine_state(&rt.machine)->cursor,
                           &program.terminal));
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_TEXT) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_INPUT) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_VOICE) == 1u);

    EXPECT_STATUS(fx_run_init(&baseline, &initial), RSW_OK);
    EXPECT_STATUS(fx_exec_range(&baseline, &program, 0u, program.count,
                                FX_EXEC_PURE_REF, NULL),
                  RSW_OK);
    CHECK(fx_compare_final(&rt, &baseline));
    CHECK(rt.machine.input_consumed == 1u);
    CHECK(baseline.machine.input_consumed == 1u);
    CHECK(rt.machine.last_input_id == 0x555u);
    CHECK(rt.machine.ledger_count == 3u);
    return 1;
}

static int test_multi_roundtrip_zero_leak(void)
{
    FxProgram program;
    FxOp *op;
    RswState initial;
    FxRun rt;
    FxRun baseline;
    RswSwitchRequest request;
    RswHandoff h1;
    RswHandoff h2;
    RswHandoff h3;
    RswReturnInfo info;
    uint32_t i;
    const RswTraceEntry *trace;

    fx_program_init(&program, 0x600u);
    op = fx_add_op(&program, FX_FLAG);
    op->arg = 0x51u;
    op->var_id = 10u;
    op->var_type = 1u;
    op = fx_add_op(&program, FX_UNSUPPORTED);
    op->arg = 0x52u;
    op->var_id = 11u;
    op->var_type = 1u;
    op = fx_add_op(&program, FX_SHOW);
    op->arg = 0x53u;
    op = fx_add_op(&program, FX_CALL);
    op->arg = 42u;
    op->frame_id = 2u;
    op->caller_site = 0x439000u;
    op->local_id = 101u;
    op->local_type = 2u;
    op = fx_add_op(&program, FX_RESOURCE);
    op->arg = 0x54u;
    op->var_id = 101u;
    op->var_type = 1u;
    op = fx_add_op(&program, FX_RETURN);
    op = fx_add_op(&program, FX_SAVE);
    op->arg = 0x55u;
    op = fx_add_op(&program, FX_UNSUPPORTED);
    op->arg = 0x56u;
    op->var_id = 12u;
    op->var_type = 1u;
    op = fx_add_op(&program, FX_VOICE);
    op->arg = 0x57u;

    initial = make_initial(&program.ops[0].origin);
    EXPECT_STATUS(fx_run_init(&rt, &initial), RSW_OK);

    EXPECT_STATUS(fx_exec_op(&rt, &program, 0u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    request = fx_request(&program.ops[1].origin,
                         RSW_SWITCH_UNSUPPORTED_OPCODE, 0xA101u, 0x472FBDu);
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &h1),
                  RSW_OK);
    CHECK(h1.token == 1u);
    CHECK(h1.native_steps_at_switch == 1u);
    EXPECT_STATUS(fx_exec_range(&rt, &program, 1u, 2u,
                                FX_EXEC_SWITCHED_REF, &h1),
                  RSW_OK);
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &h1, &info), RSW_OK);
    CHECK(info.token == 1u);
    CHECK(info.reference_steps == 2u);
    CHECK(info.state_changed == 1u);
    CHECK(info.entry.stack_depth == 1u);
    CHECK(info.exit.stack_depth == 1u);
    CHECK(info.exit.global_count == 2u);
    CHECK(rsw_origin_equal(&info.exit.cursor, &program.ops[3].origin));

    EXPECT_STATUS(fx_exec_op(&rt, &program, 3u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    request = fx_request(&program.ops[4].origin,
                         RSW_SWITCH_RESOURCE_FAILURE, 0xA102u, 0x472FBDu);
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &h2),
                  RSW_OK);
    CHECK(h2.token == 2u);
    CHECK(h2.entry_state.frame_count == 2u);
    CHECK(h2.entry_state.frames[1].locals[0].value == 42u);
    EXPECT_STATUS(fx_exec_range(&rt, &program, 4u, 2u,
                                FX_EXEC_SWITCHED_REF, &h2),
                  RSW_OK);
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &h2, &info), RSW_OK);
    CHECK(info.token == 2u);
    CHECK(info.reference_steps == 2u);
    CHECK(info.state_changed == 1u);
    CHECK(info.entry.stack_depth == 2u);
    CHECK(info.exit.stack_depth == 1u);
    CHECK(rsw_origin_equal(&info.exit.cursor, &program.ops[6].origin));

    EXPECT_STATUS(fx_exec_op(&rt, &program, 6u, FX_EXEC_NATIVE, NULL),
                  RSW_OK);
    request = fx_request(&program.ops[7].origin,
                         RSW_SWITCH_UNSUPPORTED_OPCODE, 0xA103u, 0x472FBDu);
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &h3),
                  RSW_OK);
    CHECK(h3.token == 3u);
    CHECK(h3.entry_state.frame_count == 1u);
    EXPECT_STATUS(fx_exec_range(&rt, &program, 7u, 2u,
                                FX_EXEC_SWITCHED_REF, &h3),
                  RSW_OK);
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &h3, &info), RSW_OK);
    CHECK(info.token == 3u);
    CHECK(info.reference_steps == 2u);
    CHECK(info.state_changed == 1u);
    CHECK(info.entry.stack_depth == 1u);
    CHECK(info.exit.stack_depth == 1u);
    CHECK(rsw_origin_equal(&info.exit.cursor, &program.terminal));

    CHECK(rt.native_effects == 3u);
    CHECK(rt.reference_effects == 6u);
    CHECK(rt.stub_callbacks == 1u);
    CHECK(rt.machine.native_steps_total == 3u);
    CHECK(rt.machine.reference_steps_total == 6u);
    CHECK(rt.machine.switch_count == 3u);
    CHECK(rt.machine.roundtrip_count == 3u);
    CHECK(rt.machine.next_handoff_token == 4u);
    CHECK(rt.machine.trace_count == 6u);
    CHECK(rt.machine.ledger_count == 7u);
    CHECK(rt.machine.next_command_sequence == 8u);
    CHECK(rt.machine.mode == RSW_MODE_NATIVE);
    CHECK(rt.machine.active_handoff.token == 0u);
    CHECK(rt.machine.native_steps_in_segment == 0u);
    CHECK(rt.machine.reference_steps_roundtrip == 0u);
    CHECK(rsw_unresolved_count(&rt.machine) == 0u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_TEXT) == 3u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_FLAG) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_LAYER) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_SAVE) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_VOICE) == 1u);
    CHECK(rsw_committed_count(&rt.machine, RSW_CMD_INPUT) == 0u);

    trace = rsw_trace_at(&rt.machine, 0u);
    CHECK(trace != NULL && trace->kind == RSW_TRACE_TO_REFERENCE);
    CHECK(trace->token == 1u);
    CHECK(trace->ledger_count == 1u);
    trace = rsw_trace_at(&rt.machine, 1u);
    CHECK(trace != NULL && trace->kind == RSW_TRACE_TO_NATIVE);
    CHECK(trace->token == 1u);
    CHECK(trace->ledger_count == 3u);
    CHECK(trace->reference_steps == 2u);
    trace = rsw_trace_at(&rt.machine, 2u);
    CHECK(trace != NULL && trace->kind == RSW_TRACE_TO_REFERENCE);
    CHECK(trace->token == 2u);
    CHECK(trace->stack_depth_before == 2u);
    CHECK(trace->ledger_count == 3u);
    trace = rsw_trace_at(&rt.machine, 3u);
    CHECK(trace != NULL && trace->kind == RSW_TRACE_TO_NATIVE);
    CHECK(trace->token == 2u);
    CHECK(trace->stack_depth_before == 2u);
    CHECK(trace->stack_depth_after == 1u);
    CHECK(trace->ledger_count == 4u);
    CHECK(trace->reference_steps == 2u);
    trace = rsw_trace_at(&rt.machine, 4u);
    CHECK(trace != NULL && trace->kind == RSW_TRACE_TO_REFERENCE);
    CHECK(trace->token == 3u);
    CHECK(trace->ledger_count == 5u);
    trace = rsw_trace_at(&rt.machine, 5u);
    CHECK(trace != NULL && trace->kind == RSW_TRACE_TO_NATIVE);
    CHECK(trace->token == 3u);
    CHECK(trace->ledger_count == 7u);
    CHECK(trace->reference_steps == 2u);
    CHECK(rsw_trace_at(&rt.machine, 6u) == NULL);

    for (i = 0u; i < rt.machine.trace_count; ++i) {
        const RswTraceEntry *entry = rsw_trace_at(&rt.machine, i);
        CHECK(entry != NULL);
        CHECK(entry->input_id == 0xA101u + (uint64_t)(i / 2u));
        CHECK(entry->caller_site == 0x472FBDu);
        CHECK(entry->stack_depth_before == entry->stack_depth_after ||
              (i == 3u && entry->stack_depth_before == 2u &&
               entry->stack_depth_after == 1u));
    }

    EXPECT_STATUS(rsw_enter_engine_error(&rt.machine, 123u),
                  RSW_ERR_UNKNOWN_COMMAND);
    EXPECT_STATUS(fx_run_init(&baseline, &initial), RSW_OK);
    EXPECT_STATUS(fx_exec_range(&baseline, &program, 0u, program.count,
                                FX_EXEC_PURE_REF, NULL),
                  RSW_OK);
    CHECK(fx_compare_final(&rt, &baseline));
    CHECK(baseline.stub_callbacks == 1u);
    CHECK(baseline.machine.switch_count == 0u);
    CHECK(baseline.machine.trace_count == 0u);
    CHECK(rt.machine.state.frame_count == 1u);
    CHECK(rt.machine.state.globals[0].value == 0x51u);
    return 1;
}

static int test_trace_and_ledger_bounds(void)
{
    RswOrigin origin = origin_at(0x700u);
    RswState initial = make_initial(&origin);
    RswMachine machine;
    RswHandoff handoff;
    RswReturnInfo info;
    RswSwitchRequest request;
    uint32_t i;
    FxRun cap;
    uint32_t total = 0u;

    EXPECT_STATUS(rsw_machine_init(&machine, &initial), RSW_OK);
    for (i = 0u; i < 32u; ++i) {
        request = fx_request(&origin, RSW_SWITCH_UNSUPPORTED_OPCODE,
                             0xB000u + (uint64_t)i, 0x472FBDu);
        EXPECT_STATUS(rsw_switch_to_reference(&machine, &request, &handoff),
                      RSW_OK);
        CHECK(handoff.token == (uint64_t)i + 1u);
        EXPECT_STATUS(rsw_switch_to_native(&machine, &handoff, &info), RSW_OK);
        CHECK(info.token == (uint64_t)i + 1u);
        CHECK(info.reference_steps == 0u);
        CHECK(info.state_changed == 0u);
        CHECK(machine.trace_count == (i + 1u) * 2u);
    }
    CHECK(machine.trace_count == RSW_MAX_TRACE);
    CHECK(machine.switch_count == 32u);
    CHECK(machine.roundtrip_count == 32u);
    CHECK(machine.next_handoff_token == 33u);
    CHECK(machine.mode == RSW_MODE_NATIVE);
    CHECK(machine.active_handoff.token == 0u);
    CHECK(rsw_state_equal(&machine.state, &initial));

    request = fx_request(&origin, RSW_SWITCH_UNSUPPORTED_OPCODE, 0xBEEFu,
                         0x472FBDu);
    EXPECT_STATUS(rsw_switch_to_reference(&machine, &request, &handoff),
                  RSW_ERR_CAPACITY);
    CHECK(machine.trace_count == RSW_MAX_TRACE);
    CHECK(machine.switch_count == 32u);
    CHECK(machine.next_handoff_token == 33u);
    CHECK(machine.mode == RSW_MODE_NATIVE);
    CHECK(machine.active_handoff.token == 0u);
    CHECK(rsw_state_equal(&machine.state, &initial));
    CHECK(rsw_trace_at(&machine, 0u) != NULL);
    CHECK(rsw_trace_at(&machine, 0u)->token == 1u);
    CHECK(rsw_trace_at(&machine, RSW_MAX_TRACE - 1u) != NULL);
    CHECK(rsw_trace_at(&machine, RSW_MAX_TRACE - 1u)->token == 32u);
    CHECK(rsw_trace_at(&machine, RSW_MAX_TRACE) == NULL);

    EXPECT_STATUS(fx_run_init(&cap, &initial), RSW_OK);
    while (cap.machine.ledger_count < RSW_MAX_COMMANDS) {
        RswCommandKind kind =
            (RswCommandKind)((cap.machine.ledger_count % 6u) + 1u);
        EXPECT_STATUS(rsw_command_submit(&cap.machine, kind,
                                         0xC000u +
                                             (uint64_t)
                                                 cap.machine.ledger_count,
                                         0x438820u,
                                         RSW_CMD_PHASE_COMMITTED, NULL),
                      RSW_OK);
    }
    CHECK(cap.machine.ledger_count == RSW_MAX_COMMANDS);
    CHECK(cap.machine.next_command_sequence ==
          (uint64_t)RSW_MAX_COMMANDS + 1u);
    for (i = 1u; i < (uint32_t)RSW_CMD_KIND_COUNT; ++i) {
        total += rsw_committed_count(&cap.machine, (RswCommandKind)i);
    }
    CHECK(total == RSW_MAX_COMMANDS);
    EXPECT_STATUS(rsw_command_submit(&cap.machine, RSW_CMD_TEXT, 0xCAFEu,
                                     0x438820u, RSW_CMD_PHASE_COMMITTED,
                                     NULL),
                  RSW_ERR_CAPACITY);
    CHECK(cap.machine.ledger_count == RSW_MAX_COMMANDS);
    CHECK(cap.machine.next_command_sequence ==
          (uint64_t)RSW_MAX_COMMANDS + 1u);
    return 1;
}

static int test_transition_invariants_and_modes(void)
{
    RswOrigin origin = origin_at(0x780u);
    RswState initial = make_initial(&origin);
    RswState next;
    FxRun rt;
    RswState before;
    RswSwitchRequest request;
    RswHandoff handoff;
    RswReturnInfo info;

    EXPECT_STATUS(rsw_machine_init(NULL, &initial), RSW_ERR_NULL_ARGUMENT);
    CHECK(rsw_machine_state(NULL) == NULL);
    CHECK(rsw_machine_mode(NULL) == RSW_MODE_NONE);
    {
        RswMachine raw;
        memset(&raw, 0, sizeof(raw));
        EXPECT_STATUS(rsw_native_enter_segment(&raw, &origin),
                      RSW_ERR_NOT_INITIALIZED);
    }
    next = initial;
    next.cursor.statement_no = 0u;
    EXPECT_STATUS(rsw_machine_init(NULL, &next), RSW_ERR_NULL_ARGUMENT);
    {
        RswMachine raw;
        EXPECT_STATUS(rsw_machine_init(&raw, &next), RSW_ERR_INVALID_ORIGIN);
    }

    EXPECT_STATUS(fx_run_init(&rt, &initial), RSW_OK);
    before = *rsw_machine_state(&rt.machine);

    next = before;
    next.instance_id += 1u;
    EXPECT_STATUS(rsw_commit_native_step(&rt.machine, &next),
                  RSW_ERR_STATE_REGRESSION);
    next = before;
    next.logic_time -= 1u;
    EXPECT_STATUS(rsw_commit_native_step(&rt.machine, &next),
                  RSW_ERR_STATE_REGRESSION);
    next = before;
    next.wait.generation = 5u;
    EXPECT_STATUS(rsw_commit_native_step(&rt.machine, &next),
                  RSW_ERR_STATE_REGRESSION);
    next = before;
    next.global_count = 2u;
    next.globals[1] = next.globals[0];
    EXPECT_STATUS(rsw_commit_native_step(&rt.machine, &next),
                  RSW_ERR_INVALID_STATE);
    next = before;
    next.frame_count = RSW_MAX_FRAMES + 1u;
    EXPECT_STATUS(rsw_commit_native_step(&rt.machine, &next),
                  RSW_ERR_INVALID_STATE);
    next = before;
    next.wait.active = 1u;
    next.wait.mask = 4u;
    next.wait.resume_statement_no = origin.statement_no;
    next.wait.generation = 0u;
    EXPECT_STATUS(rsw_commit_native_step(&rt.machine, &next),
                  RSW_ERR_INVALID_STATE);
    CHECK(rsw_state_equal(&before, rsw_machine_state(&rt.machine)));
    CHECK(rt.machine.native_steps_total == 0u);
    CHECK(rt.machine.native_steps_in_segment == 0u);

    next = before;
    next.cursor = origin_at(0x800u);
    next.logic_time += 5u;
    EXPECT_STATUS(rsw_commit_native_step(&rt.machine, &next), RSW_OK);
    CHECK(rt.machine.native_steps_total == 1u);
    CHECK(rt.machine.native_steps_in_segment == 1u);
    CHECK(rsw_state_equal(&next, rsw_machine_state(&rt.machine)));

    EXPECT_STATUS(rsw_native_enter_segment(&rt.machine, &origin),
                  RSW_ERR_ORIGIN_MISMATCH);
    CHECK(rt.machine.native_steps_in_segment == 1u);
    EXPECT_STATUS(rsw_native_enter_segment(&rt.machine, &next.cursor),
                  RSW_OK);
    CHECK(rt.machine.native_steps_in_segment == 0u);
    CHECK(rt.machine.segment_entries == 1u);

    EXPECT_STATUS(rsw_commit_reference_step(&rt.machine, &handoff, &next),
                  RSW_ERR_WRONG_MODE);
    request = fx_request(&next.cursor, RSW_SWITCH_UNSUPPORTED_OPCODE,
                         0xD001u, 0x472FBDu);
    EXPECT_STATUS(rsw_switch_to_reference(&rt.machine, &request, &handoff),
                  RSW_OK);
    next = *rsw_machine_state(&rt.machine);
    next.logic_time += 2u;
    EXPECT_STATUS(rsw_commit_native_step(&rt.machine, &next),
                  RSW_ERR_WRONG_MODE);
    EXPECT_STATUS(rsw_commit_reference_step(&rt.machine, &handoff, &next),
                  RSW_OK);
    EXPECT_STATUS(rsw_switch_to_native(&rt.machine, &handoff, &info), RSW_OK);
    CHECK(info.reference_steps == 1u);
    CHECK(info.state_changed == 1u);
    CHECK(info.entry.logic_time == before.logic_time + 5u);
    CHECK(info.exit.logic_time == before.logic_time + 7u);
    CHECK(rt.machine.trace_count == 2u);
    CHECK(rsw_trace_at(&rt.machine, 0u)->state_digest_before ==
          rsw_trace_at(&rt.machine, 0u)->state_digest_after);

    EXPECT_STATUS(rsw_commit_reference_step(&rt.machine, &handoff, &next),
                  RSW_ERR_WRONG_MODE);
    EXPECT_STATUS(rsw_command_submit(&rt.machine, RSW_CMD_TEXT, 1u,
                                     0x438820u, (RswCommandPhase)99, NULL),
                  RSW_ERR_INVALID_PHASE);
    EXPECT_STATUS(rsw_command_submit(&rt.machine, (RswCommandKind)0, 1u,
                                     0x438820u, RSW_CMD_PHASE_COMMITTED,
                                     NULL),
                  RSW_ERR_INVALID_REQUEST);
    EXPECT_STATUS(rsw_command_submit(&rt.machine, RSW_CMD_TEXT, 1u, 0u,
                                     RSW_CMD_PHASE_COMMITTED, NULL),
                  RSW_ERR_INVALID_REQUEST);
    EXPECT_STATUS(rsw_command_resolve(&rt.machine, 1u, RSW_CMD_PHASE_PENDING,
                                      NULL),
                  RSW_ERR_INVALID_PHASE);
    EXPECT_STATUS(rsw_consume_input(&rt.machine, initial.instance_id,
                                    initial.generation, 1u, 1u, 1u),
                  RSW_ERR_NOT_WAITING);
    return 1;
}

static int run_case(const char *name, int (*fn)(void))
{
    int ok;
    g_case_name = name;
    ++g_cases;
    ok = fn();
    if (ok) {
        printf("PASS %s\n", name);
    } else {
        ++g_failures;
        printf("FAIL %s\n", name);
    }
    return ok;
}

int main(void)
{
    run_case("state_validation_and_names",
             test_state_validation_and_names);
    run_case("unsupported_roundtrip", test_unsupported_roundtrip);
    run_case("type_and_resource_roundtrips",
             test_type_and_resource_roundtrips);
    run_case("no_recovery_entry_switch", test_no_recovery_entry_switch);
    run_case("unrecoverable_rejections", test_unrecoverable_rejections);
    run_case("duplicate_and_tampered_handoff",
             test_duplicate_and_tampered_handoff);
    run_case("committed_replay_and_unknown",
             test_committed_replay_and_unknown);
    run_case("command_categories_and_capacity",
             test_command_categories_and_capacity);
    run_case("wait_handoff_and_stale_input",
             test_wait_handoff_and_stale_input);
    run_case("multi_roundtrip_zero_leak", test_multi_roundtrip_zero_leak);
    run_case("trace_and_ledger_bounds", test_trace_and_ledger_bounds);
    run_case("transition_invariants_and_modes",
             test_transition_invariants_and_modes);

    if (g_failures != 0u) {
        printf("ROUNDTRIP_SWITCH_SELFTEST FAIL cases=%lu assertions=%lu "
               "failures=%lu\n",
               g_cases, g_assertions, g_failures);
        return 1;
    }
    printf("ROUNDTRIP_SWITCH_SELFTEST PASS cases=%lu assertions=%lu\n",
           g_cases, g_assertions);
    return 0;
}
