#include "vm.h"

#include <limits.h>
#include <string.h>

static enum VmFault validate_view(const ScriptView *view)
{
    if (view == NULL || view->rows == NULL || view->count == 0u)
        return VM_FAULT_VIEW;
    if ((uint64_t)view->count >
        (uint64_t)SP_MAX_BYTES / (uint64_t)SP_ROW_SIZE)
        return VM_FAULT_VIEW;
    if (view->string_bytes > (uint32_t)SP_MAX_BYTES)
        return VM_FAULT_VIEW;
    if (view->string_bytes != 0u && view->strings == NULL)
        return VM_FAULT_VIEW;
    if ((view->capabilities &
         ~((uint32_t)SP_STATE | (uint32_t)SP_TEXT | (uint32_t)SP_INPUT)) != 0u)
        return VM_FAULT_VIEW;
    return VM_FAULT_NONE;
}

static enum VmFault extract_text(const ScriptView *view, uint32_t operand,
                                 char out[BCR_TEXT_CAP])
{
    uint32_t limit;
    uint32_t max_len;
    uint32_t len = 0u;

    if (operand >= view->string_bytes || view->strings == NULL)
        return VM_FAULT_OPERAND;
    if (operand > 0u && view->strings[operand - 1u] != 0u)
        return VM_FAULT_OPERAND;
    max_len = (uint32_t)(BCR_TEXT_CAP - 1u);
    limit = view->string_bytes - operand;
    while (len < limit && len <= max_len &&
           view->strings[operand + len] != 0u)
        ++len;
    if (len == 0u || len > max_len || len >= limit)
        return VM_FAULT_STRING;
    memset(out, 0, (size_t)BCR_TEXT_CAP);
    memcpy(out, view->strings + operand, (size_t)len + 1u);
    return VM_FAULT_NONE;
}

static void clear_pending(ScriptVm *vm)
{
    vm->pending_cmd_seq = 0u;
    vm->pending_instance_id = 0u;
    vm->pending_generation = 0u;
    vm->pending_kind = VM_PENDING_NONE;
}

static void clear_wait(ScriptVm *vm)
{
    vm->wait_mask = 0u;
    vm->wait_instance_id = 0u;
    vm->wait_generation = 0u;
}

static uint64_t take_sequence(ScriptVm *vm)
{
    uint64_t sequence = vm->next_sequence;
    vm->next_sequence = (sequence == UINT64_MAX) ? 0u : sequence + 1u;
    return sequence;
}

static void count_native(ScriptVm *vm, VmStepOutput *local,
                         uint32_t *remaining)
{
    vm->native_steps += 1u;
    local->steps_taken += 1u;
    *remaining -= 1u;
}

static enum VmState emit(VmStepOutput *out, const VmStepOutput *local,
                         const ScriptVm *vm, const ScriptInstance *instance)
{
    VmStepOutput result = *local;
    if (vm != NULL) {
        result.state = vm->state;
        result.fault = vm->fault;
        result.logic_time = vm->logic_time;
        result.native_steps = vm->native_steps;
        result.guest_eval_count = vm->guest_eval_count;
        result.pending_cmd_seq = vm->pending_cmd_seq;
        result.next_sequence = vm->next_sequence;
    }
    if (instance != NULL)
        result.pc = instance->pc;
    if (out != NULL)
        *out = result;
    return result.state;
}

void script_vm_init(ScriptVm *vm, uint64_t input_mask)
{
    if (vm == NULL)
        return;
    memset(vm, 0, sizeof(*vm));
    vm->state = VM_READY;
    vm->fault = VM_FAULT_NONE;
    vm->pending_kind = VM_PENDING_NONE;
    vm->next_sequence = 1u;
    vm->script_id = (uint32_t)VM_DEFAULT_SCRIPT_ID;
    vm->script_version = (uint32_t)VM_DEFAULT_SCRIPT_VERSION;
    vm->input_mask = input_mask != 0u ? input_mask
                                      : (uint64_t)VM_DEFAULT_INPUT_MASK;
}

enum VmState script_vm_step(ScriptVm *vm, ScriptInstance *instance,
                            BcrBackend *backend, uint64_t owner_thread,
                            uint32_t budget, VmStepOutput *out)
{
    VmStepOutput local;
    const ScriptView *view;
    enum VmFault view_fault;
    uint32_t remaining;

    memset(&local, 0, sizeof(local));
    if (vm == NULL) {
        local.state = VM_FAULT;
        local.fault = VM_FAULT_ARGUMENT;
        local.pc = instance != NULL ? instance->pc : 0u;
        return emit(out, &local, NULL, instance);
    }
    if (instance == NULL || backend == NULL || owner_thread == 0u) {
        vm->state = VM_FAULT;
        vm->fault = VM_FAULT_ARGUMENT;
        return emit(out, &local, vm, instance);
    }
    if (vm->instance == NULL) {
        if (instance->id == 0u || instance->generation == 0u) {
            vm->state = VM_FAULT;
            vm->fault = VM_FAULT_ARGUMENT;
            return emit(out, &local, vm, instance);
        }
        vm->instance = instance;
        vm->instance_id = instance->id;
        vm->generation = instance->generation;
    } else if (vm->instance != instance ||
               vm->instance_id != instance->id ||
               vm->generation != instance->generation) {
        vm->state = VM_FAULT;
        vm->fault = VM_FAULT_ARGUMENT;
        return emit(out, &local, vm, instance);
    }

    /* Waiting and terminal states are sticky: no pc, time, or command
     * motion until the matching event or an explicit re-initialization. */
    if (vm->state != VM_READY && vm->state != VM_RUNNING)
        return emit(out, &local, vm, instance);

    view = script_view(instance);
    view_fault = validate_view(view);
    if (view_fault != VM_FAULT_NONE) {
        vm->state = VM_FAULT;
        vm->fault = view_fault;
        return emit(out, &local, vm, instance);
    }
    if (budget == 0u) {
        local.budget_exhausted = 1u;
        return emit(out, &local, vm, instance);
    }

    vm->owner_thread = owner_thread;
    remaining = budget;
    while (remaining > 0u &&
           (vm->state == VM_READY || vm->state == VM_RUNNING)) {
        ScriptStep step;
        BcrOrigin origin;

        if (vm->state == VM_READY)
            vm->state = VM_RUNNING;
        if (instance->pc >= view->count) {
            vm->state = VM_FAULT;
            vm->fault = VM_FAULT_PC;
            break;
        }
        if (!script_pack_step(view, instance->pc, &step)) {
            vm->state = VM_FAULT;
            vm->fault = VM_FAULT_VIEW;
            break;
        }
        if (step.source_offset >= view->original_bytes ||
            step.converted_offset >= view->converted_bytes) {
            vm->state = VM_FAULT;
            vm->fault = VM_FAULT_OPERAND;
            break;
        }

        memset(&origin, 0, sizeof(origin));
        origin.script_id = vm->script_id;
        origin.script_version = vm->script_version;
        origin.source_offset = step.source_offset;
        origin.converted_offset = step.converted_offset;
        origin.statement_no = instance->pc + 1u;

        switch (step.opcode) {
        case SP_READ:
            if (step.operand >= 256u) {
                vm->state = VM_FAULT;
                vm->fault = VM_FAULT_OPERAND;
                break;
            }
            vm->last_origin = origin;
            vm->boolean_reg = instance->slots[step.operand] != 0u ? 1u : 0u;
            instance->pc += 1u;
            vm->logic_time += 1u;
            count_native(vm, &local, &remaining);
            break;

        case SP_JUMP_FALSE:
            if (step.operand % (uint32_t)SP_ROW_SIZE != 0u ||
                step.operand / (uint32_t)SP_ROW_SIZE >= view->count) {
                vm->state = VM_FAULT;
                vm->fault = VM_FAULT_OPERAND;
                break;
            }
            vm->last_origin = origin;
            if (vm->boolean_reg == 0u)
                instance->pc = step.operand / (uint32_t)SP_ROW_SIZE;
            else
                instance->pc += 1u;
            vm->logic_time += 1u;
            count_native(vm, &local, &remaining);
            break;

        case SP_SHOW: {
            char text[BCR_TEXT_CAP];
            BcrCommand command;
            BcrSubmitResult result;
            BcrSubmitStatus status;
            uint64_t sequence;
            enum VmFault text_fault;

            text_fault = extract_text(view, step.operand, text);
            if (text_fault != VM_FAULT_NONE) {
                vm->state = VM_FAULT;
                vm->fault = text_fault;
                break;
            }
            if (vm->next_sequence == 0u) {
                vm->state = VM_FAULT;
                vm->fault = VM_FAULT_SEQUENCE;
                break;
            }

            sequence = take_sequence(vm);
            memset(&command, 0, sizeof(command));
            command.instance_id = instance->id;
            command.generation = instance->generation;
            command.sequence = sequence;
            command.origin = origin;
            command.caller_thread = owner_thread;
            command.kind = BCR_KIND_SHOW_TEXT;
            command.params.kind = BCR_PARAM_SHOW_TEXT;
            command.params.value.show_text.text_id = instance->pc + 1u;
            command.params.value.show_text.style_id = 0u;
            command.params.value.show_text.box_x = 0u;
            command.params.value.show_text.box_y = 0u;
            command.params.value.show_text.box_w = 1u;
            command.params.value.show_text.box_h = 1u;
            memcpy(command.params.value.show_text.text, text, sizeof(text));

            memset(&result, 0, sizeof(result));
            status = bcr_backend_submit(backend, &command, &result);
            vm->last_origin = origin;
            vm->last_submit_status = status;
            vm->last_error = result.error;
            vm->last_engine_code = result.engine_code;
            vm->last_engine_value = result.engine_value;
            local.submissions += 1u;
            local.last_submit_status = status;
            local.last_submit_error = result.error;
            local.last_engine_code = result.engine_code;
            local.last_engine_value = result.engine_value;
            count_native(vm, &local, &remaining);

            if (status == BCR_SUBMIT_IMMEDIATE) {
                vm->logic_time += 1u;
                clear_pending(vm);
                instance->pc += 1u;
            } else if (status == BCR_SUBMIT_PENDING) {
                vm->logic_time += 1u;
                vm->pending_cmd_seq = sequence;
                vm->pending_instance_id = instance->id;
                vm->pending_generation = instance->generation;
                vm->pending_kind = VM_PENDING_SHOW;
                vm->state = VM_WAIT_ACK;
            } else if (status == BCR_SUBMIT_REJECTED) {
                clear_pending(vm);
                vm->state = VM_FAULT;
                vm->fault = VM_FAULT_REJECTED;
            } else {
                clear_pending(vm);
                vm->state = VM_FAULT;
                vm->fault = VM_FAULT_UNKNOWN;
            }
            break;
        }

        case SP_WAIT_INPUT: {
            BcrCommand command;
            BcrSubmitResult result;
            BcrSubmitStatus status;
            uint64_t sequence;

            if (step.operand != 0u) {
                vm->state = VM_FAULT;
                vm->fault = VM_FAULT_OPERAND;
                break;
            }
            if (vm->input_mask == 0u) {
                vm->state = VM_FAULT;
                vm->fault = VM_FAULT_ARGUMENT;
                break;
            }
            if (vm->next_sequence == 0u) {
                vm->state = VM_FAULT;
                vm->fault = VM_FAULT_SEQUENCE;
                break;
            }

            sequence = take_sequence(vm);
            memset(&command, 0, sizeof(command));
            command.instance_id = instance->id;
            command.generation = instance->generation;
            command.sequence = sequence;
            command.origin = origin;
            command.caller_thread = owner_thread;
            command.kind = BCR_KIND_WAIT_INPUT;
            command.params.kind = BCR_PARAM_WAIT_INPUT;
            command.params.value.wait_input.input_mask = vm->input_mask;
            command.params.value.wait_input.replay_tick =
                (uint32_t)(vm->logic_time & 0xffffffffu);
            command.params.value.wait_input.resume_statement_no =
                instance->pc + 2u;

            memset(&result, 0, sizeof(result));
            status = bcr_backend_submit(backend, &command, &result);
            vm->last_origin = origin;
            vm->last_submit_status = status;
            vm->last_error = result.error;
            vm->last_engine_code = result.engine_code;
            vm->last_engine_value = result.engine_value;
            local.submissions += 1u;
            local.last_submit_status = status;
            local.last_submit_error = result.error;
            local.last_engine_code = result.engine_code;
            local.last_engine_value = result.engine_value;
            count_native(vm, &local, &remaining);

            if (status == BCR_SUBMIT_IMMEDIATE) {
                vm->logic_time += 1u;
                clear_pending(vm);
                vm->wait_instance_id = instance->id;
                vm->wait_generation = instance->generation;
                vm->wait_mask = vm->input_mask;
                vm->state = VM_WAIT_INPUT;
            } else if (status == BCR_SUBMIT_PENDING) {
                vm->logic_time += 1u;
                vm->pending_cmd_seq = sequence;
                vm->pending_instance_id = instance->id;
                vm->pending_generation = instance->generation;
                vm->pending_kind = VM_PENDING_WAIT_INPUT;
                vm->wait_instance_id = instance->id;
                vm->wait_generation = instance->generation;
                vm->wait_mask = vm->input_mask;
                vm->state = VM_WAIT_ACK;
            } else if (status == BCR_SUBMIT_REJECTED) {
                clear_pending(vm);
                clear_wait(vm);
                vm->state = VM_FAULT;
                vm->fault = VM_FAULT_REJECTED;
            } else {
                clear_pending(vm);
                clear_wait(vm);
                vm->state = VM_FAULT;
                vm->fault = VM_FAULT_UNKNOWN;
            }
            break;
        }

        case SP_RETURN:
            if (step.operand != 0u) {
                vm->state = VM_FAULT;
                vm->fault = VM_FAULT_OPERAND;
                break;
            }
            vm->last_origin = origin;
            vm->logic_time += 1u;
            count_native(vm, &local, &remaining);
            vm->state = VM_DONE;
            break;

        default:
            /* Unknown opcode keeps pc, counters, and logic_time untouched. */
            vm->last_origin = origin;
            vm->fault = VM_FAULT_NONE;
            vm->state = VM_UNSUPPORTED;
            break;
        }
    }

    if ((vm->state == VM_READY || vm->state == VM_RUNNING) &&
        remaining == 0u)
        local.budget_exhausted = 1u;
    return emit(out, &local, vm, instance);
}

int script_vm_on_ack(ScriptVm *vm, const BcrCompletion *completion)
{
    if (vm == NULL || completion == NULL)
        return 0;
    if (vm->state != VM_WAIT_ACK)
        return 0;
    if (completion->instance_id == 0u || completion->generation == 0u ||
        completion->sequence == 0u || completion->thread_id == 0u)
        return 0;
    if (completion->instance_id != vm->pending_instance_id ||
        completion->generation != vm->pending_generation ||
        completion->sequence != vm->pending_cmd_seq)
        return 0;
    if (vm->owner_thread != 0u &&
        completion->thread_id != vm->owner_thread)
        return 0;

    vm->last_engine_code = completion->result_code;
    vm->last_engine_value = completion->result_value;
    if (completion->result_code != 0) {
        clear_pending(vm);
        clear_wait(vm);
        vm->state = VM_FAULT;
        vm->fault = VM_FAULT_ACK_FAILED;
        return 1;
    }
    if (vm->pending_kind == VM_PENDING_WAIT_INPUT) {
        clear_pending(vm);
        vm->state = VM_WAIT_INPUT;
        return 1;
    }
    if (vm->pending_kind == VM_PENDING_SHOW) {
        if (vm->instance == NULL) {
            clear_pending(vm);
            vm->state = VM_FAULT;
            vm->fault = VM_FAULT_ARGUMENT;
            return 1;
        }
        clear_pending(vm);
        vm->instance->pc += 1u;
        vm->state = VM_RUNNING;
        return 1;
    }
    return 0;
}

int script_vm_on_input(ScriptVm *vm, uint64_t instance_id,
                       uint64_t generation, uint64_t input_mask)
{
    if (vm == NULL || vm->state != VM_WAIT_INPUT || vm->instance == NULL)
        return 0;
    if (instance_id == 0u || generation == 0u || input_mask == 0u)
        return 0;
    if (instance_id != vm->wait_instance_id ||
        generation != vm->wait_generation ||
        input_mask != vm->wait_mask)
        return 0;

    vm->last_input_mask = input_mask;
    clear_wait(vm);
    vm->instance->pc += 1u;
    vm->state = VM_RUNNING;
    return 1;
}

const char *script_vm_state_name(enum VmState state)
{
    switch (state) {
    case VM_READY: return "VM_READY";
    case VM_RUNNING: return "VM_RUNNING";
    case VM_WAIT_ACK: return "VM_WAIT_ACK";
    case VM_WAIT_INPUT: return "VM_WAIT_INPUT";
    case VM_DONE: return "VM_DONE";
    case VM_UNSUPPORTED: return "VM_UNSUPPORTED";
    case VM_FAULT: return "VM_FAULT";
    default: return "VM_UNKNOWN";
    }
}

const char *script_vm_fault_name(enum VmFault fault)
{
    switch (fault) {
    case VM_FAULT_NONE: return "VM_FAULT_NONE";
    case VM_FAULT_ARGUMENT: return "VM_FAULT_ARGUMENT";
    case VM_FAULT_VIEW: return "VM_FAULT_VIEW";
    case VM_FAULT_PC: return "VM_FAULT_PC";
    case VM_FAULT_OPERAND: return "VM_FAULT_OPERAND";
    case VM_FAULT_STRING: return "VM_FAULT_STRING";
    case VM_FAULT_SEQUENCE: return "VM_FAULT_SEQUENCE";
    case VM_FAULT_REJECTED: return "VM_FAULT_REJECTED";
    case VM_FAULT_UNKNOWN: return "VM_FAULT_UNKNOWN";
    case VM_FAULT_ACK_FAILED: return "VM_FAULT_ACK_FAILED";
    default: return "VM_FAULT_UNKNOWN_STATE";
    }
}
