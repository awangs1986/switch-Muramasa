#include "vm_control.h"

#include <limits.h>
#include <stddef.h>
#include <string.h>

static const VmCtrlFrame *current_frame(const VmCtrlVm *vm)
{
    return &vm->frames[vm->frame_count - 1u];
}

static VmCtrlFrame *current_frame_mut(VmCtrlVm *vm)
{
    return &vm->frames[vm->frame_count - 1u];
}

static int has_stack_values(const VmCtrlVm *vm, uint32_t count)
{
    const VmCtrlFrame *frame = current_frame(vm);

    if (vm->stack_depth < frame->stack_base)
        return 0;
    return vm->stack_depth - frame->stack_base >= count;
}

static enum VmCtrlError push_value(VmCtrlVm *vm, int64_t value)
{
    if (vm->stack_depth >= (uint32_t)VM_CTRL_STACK_CAP)
        return VC_ERR_STACK;
    vm->stack[vm->stack_depth] = value;
    vm->stack_depth += 1u;
    return VC_OK;
}

static int find_binding(const VmCtrlVm *vm, const VmCtrlFrame *frame,
                        uint32_t symbol, uint32_t *out_index)
{
    uint32_t cursor = vm->binding_count;

    while (cursor > frame->binding_base) {
        --cursor;
        if (vm->bindings[cursor].symbol == symbol) {
            if (out_index != NULL)
                *out_index = cursor;
            return 1;
        }
    }
    return 0;
}

static enum VmCtrlError lookup_label(const VmCtrlProgram *program,
                                     uint32_t label_id, uint32_t *out_target)
{
    uint32_t index;

    for (index = 0u; index < program->label_count; ++index) {
        if (program->labels[index].id == label_id) {
            if (program->labels[index].target >= program->count)
                return VC_ERR_LABEL;
            *out_target = program->labels[index].target;
            return VC_OK;
        }
    }
    return VC_ERR_UNKNOWN_LABEL;
}

static enum VmCtrlError validate_program(const VmCtrlProgram *program)
{
    uint32_t index;
    uint32_t other;

    if (program == NULL || program->code == NULL || program->count == 0u)
        return VC_ERR_PROGRAM;
    if (program->label_count != 0u && program->labels == NULL)
        return VC_ERR_LABEL;
    for (index = 0u; index < program->label_count; ++index) {
        if (program->labels[index].target >= program->count)
            return VC_ERR_LABEL;
        for (other = index + 1u; other < program->label_count; ++other) {
            if (program->labels[other].id == program->labels[index].id)
                return VC_ERR_LABEL;
        }
    }
    return VC_OK;
}

static int safe_add(int64_t left, int64_t right, int64_t *out)
{
    if ((right > 0 && left > INT64_MAX - right) ||
        (right < 0 && left < INT64_MIN - right))
        return 0;
    *out = left + right;
    return 1;
}

static int safe_sub(int64_t left, int64_t right, int64_t *out)
{
    if ((right < 0 && left > INT64_MAX + right) ||
        (right > 0 && left < INT64_MIN + right))
        return 0;
    *out = left - right;
    return 1;
}

static int compare_int(int64_t left, int64_t right, enum VmCtrlCompare op)
{
    switch (op) {
    case VC_CMP_EQ: return left == right;
    case VC_CMP_NE: return left != right;
    case VC_CMP_LT: return left < right;
    case VC_CMP_LE: return left <= right;
    case VC_CMP_GT: return left > right;
    case VC_CMP_GE: return left >= right;
    default: return 0;
    }
}

static enum VmCtrlError exec_one(VmCtrlVm *vm, const VmCtrlProgram *program,
                                 const VmCtrlInsn *insn, uint32_t pc,
                                 VmCtrlEffectFn effect, void *effect_context,
                                 uint32_t *next_pc, int *done,
                                 int *did_effect)
{
    VmCtrlFrame *frame;
    enum VmCtrlError error;
    uint32_t target = 0u;
    uint32_t binding_index = 0u;
    int64_t left;
    int64_t right;
    int64_t result;
    int64_t effect_result = 0;

    switch (insn->opcode) {
    case VC_OP_END:
        *done = 1;
        *next_pc = pc;
        return VC_OK;

    case VC_OP_NOP:
        *next_pc = pc + 1u;
        return VC_OK;

    case VC_OP_PUSH_INT:
    case VC_OP_PUSH_BOOL:
        result = insn->opcode == VC_OP_PUSH_BOOL
                     ? (insn->immediate != 0 ? 1 : 0)
                     : insn->immediate;
        error = push_value(vm, result);
        if (error == VC_OK)
            *next_pc = pc + 1u;
        return error;

    case VC_OP_POP:
        if (!has_stack_values(vm, 1u))
            return VC_ERR_STACK;
        vm->stack_depth -= 1u;
        *next_pc = pc + 1u;
        return VC_OK;

    case VC_OP_DECLARE:
        if (vm->binding_count >= (uint32_t)VM_CTRL_BINDING_CAP)
            return VC_ERR_LOCAL;
        vm->bindings[vm->binding_count].symbol = insn->operand;
        vm->bindings[vm->binding_count].value = insn->immediate;
        vm->binding_count += 1u;
        *next_pc = pc + 1u;
        return VC_OK;

    case VC_OP_ENTER_SCOPE:
        if (vm->scope_depth >= (uint32_t)VM_CTRL_SCOPE_CAP)
            return VC_ERR_SCOPE;
        vm->scope_marks[vm->scope_depth] = vm->binding_count;
        vm->scope_depth += 1u;
        *next_pc = pc + 1u;
        return VC_OK;

    case VC_OP_LEAVE_SCOPE:
        frame = current_frame_mut(vm);
        if (vm->scope_depth <= frame->scope_base)
            return VC_ERR_SCOPE;
        vm->scope_depth -= 1u;
        vm->binding_count = vm->scope_marks[vm->scope_depth];
        *next_pc = pc + 1u;
        return VC_OK;

    case VC_OP_LOAD:
        frame = current_frame_mut(vm);
        if (!find_binding(vm, frame, insn->operand, &binding_index))
            return VC_ERR_LOCAL;
        error = push_value(vm, vm->bindings[binding_index].value);
        if (error == VC_OK)
            *next_pc = pc + 1u;
        return error;

    case VC_OP_STORE:
        if (!has_stack_values(vm, 1u))
            return VC_ERR_STACK;
        frame = current_frame_mut(vm);
        if (!find_binding(vm, frame, insn->operand, &binding_index))
            return VC_ERR_LOCAL;
        vm->stack_depth -= 1u;
        vm->bindings[binding_index].value = vm->stack[vm->stack_depth];
        *next_pc = pc + 1u;
        return VC_OK;

    case VC_OP_LOAD_ARG:
        frame = current_frame_mut(vm);
        if (frame->argc != 1u)
            return VC_ERR_LOCAL;
        error = push_value(vm, frame->arg);
        if (error == VC_OK)
            *next_pc = pc + 1u;
        return error;

    case VC_OP_COMPARE:
        if ((unsigned int)insn->operand > (unsigned int)VC_CMP_GE)
            return VC_ERR_PROGRAM;
        if (!has_stack_values(vm, 2u))
            return VC_ERR_STACK;
        left = vm->stack[vm->stack_depth - 2u];
        right = vm->stack[vm->stack_depth - 1u];
        result = compare_int(left, right, (enum VmCtrlCompare)insn->operand)
                     ? 1 : 0;
        vm->stack[vm->stack_depth - 2u] = result;
        vm->stack_depth -= 1u;
        *next_pc = pc + 1u;
        return VC_OK;

    case VC_OP_ADD:
    case VC_OP_SUB:
        if (!has_stack_values(vm, 2u))
            return VC_ERR_STACK;
        left = vm->stack[vm->stack_depth - 2u];
        right = vm->stack[vm->stack_depth - 1u];
        if (insn->opcode == VC_OP_ADD) {
            if (!safe_add(left, right, &result))
                return VC_ERR_OVERFLOW;
        } else if (!safe_sub(left, right, &result)) {
            return VC_ERR_OVERFLOW;
        }
        vm->stack[vm->stack_depth - 2u] = result;
        vm->stack_depth -= 1u;
        *next_pc = pc + 1u;
        return VC_OK;

    case VC_OP_JUMP:
        error = lookup_label(program, insn->operand, &target);
        if (error != VC_OK)
            return error;
        *next_pc = target;
        return VC_OK;

    case VC_OP_JUMP_IF_FALSE:
        if (!has_stack_values(vm, 1u))
            return VC_ERR_STACK;
        if (vm->stack[vm->stack_depth - 1u] == 0) {
            error = lookup_label(program, insn->operand, &target);
            if (error != VC_OK)
                return error;
            vm->stack_depth -= 1u;
            *next_pc = target;
        } else {
            vm->stack_depth -= 1u;
            *next_pc = pc + 1u;
        }
        return VC_OK;

    case VC_OP_JUMP_DYNAMIC:
        if (!has_stack_values(vm, 1u))
            return VC_ERR_STACK;
        left = vm->stack[vm->stack_depth - 1u];
        if (left < 0 || left > (int64_t)UINT32_MAX)
            return VC_ERR_UNKNOWN_LABEL;
        error = lookup_label(program, (uint32_t)left, &target);
        if (error != VC_OK)
            return error;
        vm->stack_depth -= 1u;
        *next_pc = target;
        return VC_OK;

    case VC_OP_CALL:
        left = insn->immediate;
        if (left < 0 || left > 1)
            return VC_ERR_PROGRAM;
        if (left == 1 && !has_stack_values(vm, 1u))
            return VC_ERR_STACK;
        error = lookup_label(program, insn->operand, &target);
        if (error != VC_OK)
            return error;
        if (vm->call_depth >= vm->recursion_limit ||
            vm->frame_count >= (uint32_t)VM_CTRL_MAX_FRAMES)
            return VC_ERR_RECURSION_LIMIT;
        result = left == 1 ? vm->stack[vm->stack_depth - 1u] : 0;
        if (left == 1)
            vm->stack_depth -= 1u;
        frame = &vm->frames[vm->frame_count];
        frame->return_pc = pc + 1u;
        frame->binding_base = vm->binding_count;
        frame->scope_base = vm->scope_depth;
        frame->stack_base = vm->stack_depth;
        frame->arg = result;
        frame->argc = (uint32_t)left;
        vm->frame_count += 1u;
        vm->call_depth += 1u;
        if (vm->call_depth > vm->max_call_depth)
            vm->max_call_depth = vm->call_depth;
        *next_pc = target;
        return VC_OK;

    case VC_OP_RETURN:
        if (vm->frame_count <= 1u) {
            *done = 1;
            *next_pc = pc;
            return VC_OK;
        }
        frame = current_frame_mut(vm);
        {
            VmCtrlFrame finished = *frame;
            vm->frame_count -= 1u;
            vm->call_depth -= 1u;
            vm->binding_count = finished.binding_base;
            vm->scope_depth = finished.scope_base;
            vm->stack_depth = finished.stack_base;
            *next_pc = finished.return_pc;
        }
        return VC_OK;

    case VC_OP_SUSPEND:
        vm->suspend_id = insn->operand;
        vm->state = VC_SUSPENDED;
        *next_pc = pc;
        return VC_OK;

    case VC_OP_WAIT_INPUT: {
        uint64_t mask = insn->operand != 0u
                            ? (uint64_t)insn->operand
                            : vm->default_input_mask;
        if (mask == 0u)
            return VC_ERR_ARGUMENT;
        vm->wait_mask = mask;
        vm->state = VC_WAIT_INPUT;
        *next_pc = pc;
        return VC_OK;
    }

    case VC_OP_EFFECT:
        if (!has_stack_values(vm, 1u))
            return VC_ERR_STACK;
        if (effect == NULL)
            return VC_ERR_EFFECT;
        left = vm->stack[vm->stack_depth - 1u];
        if (effect(effect_context, insn->operand, left, &effect_result) != 0)
            return VC_ERR_EFFECT;
        vm->stack[vm->stack_depth - 1u] = effect_result;
        vm->effect_calls += 1u;
        *did_effect = 1;
        *next_pc = pc + 1u;
        return VC_OK;

    default:
        return VC_ERR_PROGRAM;
    }
}

static enum VmCtrlState emit(VmCtrlStepOutput *out, const VmCtrlVm *vm,
                             const VmCtrlStepOutput *local)
{
    VmCtrlStepOutput result = *local;

    if (vm != NULL) {
        result.state = vm->state;
        result.error = vm->error;
        result.pc = vm->pc;
        result.native_steps = vm->native_steps;
        result.logic_time = vm->logic_time;
        result.call_depth = vm->call_depth;
        result.max_call_depth = vm->max_call_depth;
    }
    if (out != NULL)
        *out = result;
    return result.state;
}

void vm_ctrl_init(VmCtrlVm *vm, uint64_t instance_id, uint64_t generation,
                  uint64_t input_mask, uint32_t recursion_limit)
{
    if (vm == NULL)
        return;
    memset(vm, 0, sizeof(*vm));
    vm->state = VC_READY;
    vm->error = VC_OK;
    vm->instance_id = instance_id;
    vm->generation = generation;
    vm->default_input_mask = input_mask != 0u ? input_mask : 1u;
    if (recursion_limit == 0u) {
        vm->recursion_limit = (uint32_t)VM_CTRL_DEFAULT_RECURSION_LIMIT;
    } else if (recursion_limit > (uint32_t)VM_CTRL_MAX_RECURSION_LIMIT) {
        vm->recursion_limit = (uint32_t)VM_CTRL_MAX_RECURSION_LIMIT;
    } else {
        vm->recursion_limit = recursion_limit;
    }
    vm->frame_count = 1u;
    vm->frames[0].return_pc = 0u;
    vm->frames[0].binding_base = 0u;
    vm->frames[0].scope_base = 0u;
    vm->frames[0].stack_base = 0u;
    vm->frames[0].arg = 0;
    vm->frames[0].argc = 0u;
}

enum VmCtrlState vm_ctrl_step(VmCtrlVm *vm, const VmCtrlProgram *program,
                              VmCtrlEffectFn effect, void *effect_context,
                              uint32_t budget, VmCtrlStepOutput *out)
{
    VmCtrlStepOutput local;
    enum VmCtrlError error;
    uint32_t remaining;

    memset(&local, 0, sizeof(local));
    if (vm == NULL) {
        local.state = VC_FAULT;
        local.error = VC_ERR_ARGUMENT;
        return emit(out, NULL, &local);
    }

    if (vm->state != VC_READY && vm->state != VC_RUNNING)
        return emit(out, vm, &local);

    if (vm->instance_id == 0u || vm->generation == 0u) {
        vm->state = VC_FAULT;
        vm->error = VC_ERR_ARGUMENT;
        vm->error_pc = vm->pc;
        return emit(out, vm, &local);
    }
    if (program == NULL) {
        vm->state = VC_FAULT;
        vm->error = VC_ERR_ARGUMENT;
        vm->error_pc = vm->pc;
        return emit(out, vm, &local);
    }
    if (vm->program == NULL) {
        vm->program = program;
    } else if (vm->program != program) {
        vm->state = VC_FAULT;
        vm->error = VC_ERR_ARGUMENT;
        vm->error_pc = vm->pc;
        return emit(out, vm, &local);
    }

    error = validate_program(program);
    if (error != VC_OK) {
        vm->state = VC_FAULT;
        vm->error = error;
        vm->error_pc = vm->pc;
        return emit(out, vm, &local);
    }
    if (budget == 0u) {
        local.budget_exhausted = 1u;
        return emit(out, vm, &local);
    }

    vm->state = VC_RUNNING;
    remaining = budget;
    while (remaining > 0u &&
           (vm->state == VC_READY || vm->state == VC_RUNNING)) {
        const VmCtrlInsn *insn;
        uint32_t next_pc = vm->pc;
        int done = 0;
        int did_effect = 0;

        if (vm->pc >= program->count) {
            vm->state = VC_FAULT;
            vm->error = VC_ERR_PC;
            vm->error_pc = vm->pc;
            break;
        }
        insn = &program->code[vm->pc];
        error = exec_one(vm, program, insn, vm->pc, effect, effect_context,
                         &next_pc, &done, &did_effect);
        if (error != VC_OK) {
            vm->state = VC_FAULT;
            vm->error = error;
            vm->error_pc = vm->pc;
            break;
        }
        vm->native_steps += 1u;
        vm->logic_time += 1u;
        local.steps_taken += 1u;
        if (did_effect != 0)
            local.effects += 1u;
        remaining -= 1u;
        vm->pc = next_pc;
        if (done != 0) {
            vm->state = VC_DONE;
            break;
        }
    }
    if ((vm->state == VC_READY || vm->state == VC_RUNNING) &&
        remaining == 0u)
        local.budget_exhausted = 1u;
    return emit(out, vm, &local);
}

int vm_ctrl_on_input(VmCtrlVm *vm, uint64_t instance_id,
                     uint64_t generation, uint64_t input_mask)
{
    if (vm == NULL || vm->state != VC_WAIT_INPUT)
        return 0;
    if (instance_id == 0u || generation == 0u || input_mask == 0u)
        return 0;
    if (instance_id != vm->instance_id || generation != vm->generation ||
        input_mask != vm->wait_mask)
        return 0;
    vm->last_input_mask = input_mask;
    vm->wait_mask = 0u;
    vm->pc += 1u;
    vm->state = VC_RUNNING;
    return 1;
}

int vm_ctrl_resume(VmCtrlVm *vm)
{
    if (vm == NULL || vm->state != VC_SUSPENDED)
        return 0;
    vm->suspend_id = 0u;
    vm->pc += 1u;
    vm->state = VC_RUNNING;
    return 1;
}

const char *vm_ctrl_state_name(enum VmCtrlState state)
{
    switch (state) {
    case VC_READY: return "VC_READY";
    case VC_RUNNING: return "VC_RUNNING";
    case VC_SUSPENDED: return "VC_SUSPENDED";
    case VC_WAIT_INPUT: return "VC_WAIT_INPUT";
    case VC_DONE: return "VC_DONE";
    case VC_FAULT: return "VC_FAULT";
    default: return "VC_UNKNOWN";
    }
}

const char *vm_ctrl_error_name(enum VmCtrlError error)
{
    switch (error) {
    case VC_OK: return "VC_OK";
    case VC_ERR_ARGUMENT: return "VC_ERR_ARGUMENT";
    case VC_ERR_PROGRAM: return "VC_ERR_PROGRAM";
    case VC_ERR_PC: return "VC_ERR_PC";
    case VC_ERR_LABEL: return "VC_ERR_LABEL";
    case VC_ERR_UNKNOWN_LABEL: return "VC_ERR_UNKNOWN_LABEL";
    case VC_ERR_LOCAL: return "VC_ERR_LOCAL";
    case VC_ERR_SCOPE: return "VC_ERR_SCOPE";
    case VC_ERR_STACK: return "VC_ERR_STACK";
    case VC_ERR_RECURSION_LIMIT: return "VC_ERR_RECURSION_LIMIT";
    case VC_ERR_OVERFLOW: return "VC_ERR_OVERFLOW";
    case VC_ERR_EFFECT: return "VC_ERR_EFFECT";
    default: return "VC_ERR_UNKNOWN_STATE";
    }
}
