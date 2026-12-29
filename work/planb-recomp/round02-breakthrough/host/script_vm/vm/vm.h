#ifndef B04_SCRIPT_VM_H
#define B04_SCRIPT_VM_H

#include <stdint.h>
#include <stddef.h>
#include "../pack/pack.h"
#include "../pack/instance.h"
#include "../record/command_record.h"

/*
 * Bounded, heap-free executor for the T41 immutable instruction view.
 *
 * One ScriptVm belongs to one ScriptInstance and generation. The first
 * script_vm_step borrows the instance; the instance must stay alive and at
 * the same address until the VM is discarded. All state is explicit and
 * fixed-size. guest_eval_count is always zero.
 */

enum VmState {
    VM_READY = 1,
    VM_RUNNING,
    VM_WAIT_ACK,
    VM_WAIT_INPUT,
    VM_DONE,
    VM_UNSUPPORTED,
    VM_FAULT
};

enum VmFault {
    VM_FAULT_NONE = 0,
    VM_FAULT_ARGUMENT,
    VM_FAULT_VIEW,
    VM_FAULT_PC,
    VM_FAULT_OPERAND,
    VM_FAULT_STRING,
    VM_FAULT_SEQUENCE,
    VM_FAULT_REJECTED,
    VM_FAULT_UNKNOWN,
    VM_FAULT_ACK_FAILED
};

enum VmPendingKind {
    VM_PENDING_NONE = 0,
    VM_PENDING_SHOW,
    VM_PENDING_WAIT_INPUT
};

enum {
    VM_DEFAULT_INPUT_MASK = 1,
    VM_DEFAULT_SCRIPT_ID = 1,
    VM_DEFAULT_SCRIPT_VERSION = 1
};

typedef struct ScriptVm {
    enum VmState state;
    enum VmFault fault;

    uint64_t native_steps;
    uint64_t guest_eval_count; /* invariant: always 0 */
    uint64_t logic_time;

    uint64_t pending_cmd_seq;
    uint64_t next_sequence;
    BcrOrigin last_origin;

    ScriptInstance *instance; /* borrowed on first step */
    uint64_t instance_id;
    uint64_t generation;
    uint64_t owner_thread;

    uint64_t pending_instance_id;
    uint64_t pending_generation;
    enum VmPendingKind pending_kind;

    uint64_t wait_instance_id;
    uint64_t wait_generation;
    uint64_t wait_mask;
    uint64_t last_input_mask;

    uint32_t script_id;
    uint32_t script_version;
    uint64_t input_mask;      /* configured expected input mask */
    uint32_t boolean_reg;     /* SP_READ / SP_JUMP_FALSE boolean register */

    BcrSubmitStatus last_submit_status;
    BcrError last_error;
    int32_t last_engine_code;
    uint64_t last_engine_value;
} ScriptVm;

typedef struct VmStepOutput {
    enum VmState state;
    enum VmFault fault;
    uint32_t pc;
    uint64_t logic_time;
    uint64_t native_steps;
    uint64_t guest_eval_count;
    uint64_t pending_cmd_seq;
    uint64_t next_sequence;
    uint32_t steps_taken;      /* instructions executed in this call */
    uint32_t submissions;      /* backend submissions made in this call */
    uint32_t budget_exhausted; /* runnable state stopped by the budget */
    BcrSubmitStatus last_submit_status;
    BcrError last_submit_error;
    int32_t last_engine_code;
    uint64_t last_engine_value;
} VmStepOutput;

/* input_mask 0 selects VM_DEFAULT_INPUT_MASK. script_id/script_version
 * default to 1 and may be changed in the returned public struct. */
void script_vm_init(ScriptVm *vm, uint64_t input_mask);

/*
 * Advance at most budget instructions. Returns the resulting state and fills
 * *out when out is non-null. WAIT_ACK and WAIT_INPUT calls do not touch pc,
 * logic_time, counters, or the backend. Terminal/unsupported states are
 * sticky until re-initialized.
 */
enum VmState script_vm_step(ScriptVm *vm, ScriptInstance *instance,
                            BcrBackend *backend, uint64_t owner_thread,
                            uint32_t budget, VmStepOutput *out);

/*
 * Apply a matching completion to the single pending command. Returns 1 only
 * when the caller's instance/generation/sequence/thread matches the pending
 * command and the wait state changes; duplicates, stale generations, wrong
 * sequences, and wrong threads return 0 without advancing pc.
 */
int script_vm_on_ack(ScriptVm *vm, const BcrCompletion *completion);

/*
 * Consume one input event in VM_WAIT_INPUT. Returns 1 only when instance_id,
 * generation, and input_mask match the recorded wait; then pc advances one
 * instruction and the VM becomes resumable. Extras and stale inputs return 0.
 */
int script_vm_on_input(ScriptVm *vm, uint64_t instance_id,
                       uint64_t generation, uint64_t input_mask);

const char *script_vm_state_name(enum VmState state);
const char *script_vm_fault_name(enum VmFault fault);

#endif
