#ifndef B04_SCRIPT_VM_CONTROL_H
#define B04_SCRIPT_VM_CONTROL_H

#include <stdint.h>

/*
 * Bounded pure C11 control-flow executor for tickets 21/22.
 *
 * Supports dynamic labels, loops, lexical local shadowing, nested calls with
 * an explicit recursion limit, cooperative suspend/resume, input waits, and
 * option branches that merge. State is fixed-size and heap-free. The executor
 * never reads a clock or random source; the host effect callback is the only
 * side-effect boundary.
 */

enum VmCtrlState {
    VC_READY = 1,
    VC_RUNNING,
    VC_SUSPENDED,
    VC_WAIT_INPUT,
    VC_DONE,
    VC_FAULT
};

enum VmCtrlError {
    VC_OK = 0,
    VC_ERR_ARGUMENT,
    VC_ERR_PROGRAM,
    VC_ERR_PC,
    VC_ERR_LABEL,
    VC_ERR_UNKNOWN_LABEL,
    VC_ERR_LOCAL,
    VC_ERR_SCOPE,
    VC_ERR_STACK,
    VC_ERR_RECURSION_LIMIT,
    VC_ERR_OVERFLOW,
    VC_ERR_EFFECT
};

enum VmCtrlOpcode {
    VC_OP_NOP = 1,
    VC_OP_PUSH_INT,
    VC_OP_PUSH_BOOL,
    VC_OP_POP,
    VC_OP_LOAD,
    VC_OP_STORE,
    VC_OP_DECLARE,
    VC_OP_ENTER_SCOPE,
    VC_OP_LEAVE_SCOPE,
    VC_OP_LOAD_ARG,
    VC_OP_COMPARE,
    VC_OP_ADD,
    VC_OP_SUB,
    VC_OP_JUMP,
    VC_OP_JUMP_IF_FALSE,
    VC_OP_JUMP_DYNAMIC,
    VC_OP_CALL,
    VC_OP_RETURN,
    VC_OP_SUSPEND,
    VC_OP_WAIT_INPUT,
    VC_OP_EFFECT,
    VC_OP_END
};

enum VmCtrlCompare {
    VC_CMP_EQ = 0,
    VC_CMP_NE,
    VC_CMP_LT,
    VC_CMP_LE,
    VC_CMP_GT,
    VC_CMP_GE
};

enum {
    VC_EFFECT_RANDOM = 1,
    VC_EFFECT_WRITE = 2,
    VC_EFFECT_CLOCK = 3
};

enum {
    VM_CTRL_DEFAULT_RECURSION_LIMIT = 16,
    VM_CTRL_MAX_RECURSION_LIMIT = 32,
    VM_CTRL_MAX_FRAMES = VM_CTRL_MAX_RECURSION_LIMIT + 1,
    VM_CTRL_STACK_CAP = 64,
    VM_CTRL_BINDING_CAP = 256,
    VM_CTRL_SCOPE_CAP = 64
};

typedef struct VmCtrlLabel {
    uint32_t id;
    uint32_t target;
} VmCtrlLabel;

/*
 * DECLARE uses operand as the symbol id and immediate as the initial value.
 * LOAD/STORE use operand as the symbol id.
 * JUMP/JUMP_IF_FALSE/CALL use operand as a label id.
 * JUMP_DYNAMIC pops a label id from the value stack.
 * CALL immediate is the argument count (0 or 1); LOAD_ARG reads that value.
 * COMPARE uses operand as VmCtrlCompare.
 * SUSPEND uses operand as a host-visible suspension id.
 * WAIT_INPUT uses operand as the expected mask, or 0 for the configured mask.
 * EFFECT uses operand as the host effect id, pops one argument, pushes result.
 */
typedef struct VmCtrlInsn {
    uint32_t opcode;
    uint32_t operand;
    int64_t immediate;
} VmCtrlInsn;

typedef struct VmCtrlProgram {
    const VmCtrlInsn *code;
    uint32_t count;
    const VmCtrlLabel *labels;
    uint32_t label_count;
} VmCtrlProgram;

/* Return 0 on success; any nonzero return becomes VC_ERR_EFFECT. */
typedef int (*VmCtrlEffectFn)(void *context, uint32_t effect_id,
                              int64_t argument, int64_t *out_value);

typedef struct VmCtrlFrame {
    uint32_t return_pc;
    uint32_t binding_base;
    uint32_t scope_base;
    uint32_t stack_base;
    int64_t arg;
    uint32_t argc;
} VmCtrlFrame;

typedef struct VmCtrlBinding {
    uint32_t symbol;
    int64_t value;
} VmCtrlBinding;

typedef struct VmCtrlVm {
    enum VmCtrlState state;
    enum VmCtrlError error;
    const VmCtrlProgram *program;

    uint64_t instance_id;
    uint64_t generation;
    uint64_t default_input_mask;

    uint64_t native_steps;
    uint64_t logic_time;
    uint64_t effect_calls;
    uint32_t pc;
    uint32_t error_pc;

    uint32_t call_depth;
    uint32_t max_call_depth;
    uint32_t frame_count;
    uint32_t recursion_limit;

    uint32_t binding_count;
    uint32_t scope_depth;
    uint32_t stack_depth;

    uint32_t suspend_id;
    uint64_t wait_mask;
    uint64_t last_input_mask;

    int64_t stack[VM_CTRL_STACK_CAP];
    VmCtrlBinding bindings[VM_CTRL_BINDING_CAP];
    uint32_t scope_marks[VM_CTRL_SCOPE_CAP];
    VmCtrlFrame frames[VM_CTRL_MAX_FRAMES];
} VmCtrlVm;

typedef struct VmCtrlStepOutput {
    enum VmCtrlState state;
    enum VmCtrlError error;
    uint32_t pc;
    uint64_t native_steps;
    uint64_t logic_time;
    uint32_t steps_taken;
    uint32_t effects;
    uint32_t budget_exhausted;
    uint32_t call_depth;
    uint32_t max_call_depth;
} VmCtrlStepOutput;

/* recursion_limit 0 selects VM_CTRL_DEFAULT_RECURSION_LIMIT and values above
 * VM_CTRL_MAX_RECURSION_LIMIT are clamped to the compile-time maximum. */
void vm_ctrl_init(VmCtrlVm *vm, uint64_t instance_id, uint64_t generation,
                  uint64_t input_mask, uint32_t recursion_limit);

enum VmCtrlState vm_ctrl_step(VmCtrlVm *vm, const VmCtrlProgram *program,
                              VmCtrlEffectFn effect, void *effect_context,
                              uint32_t budget, VmCtrlStepOutput *out);

int vm_ctrl_on_input(VmCtrlVm *vm, uint64_t instance_id,
                     uint64_t generation, uint64_t input_mask);
int vm_ctrl_resume(VmCtrlVm *vm);

const char *vm_ctrl_state_name(enum VmCtrlState state);
const char *vm_ctrl_error_name(enum VmCtrlError error);

#endif
