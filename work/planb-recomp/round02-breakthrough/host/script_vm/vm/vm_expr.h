#ifndef B04_SCRIPT_VM_EXPR_H
#define B04_SCRIPT_VM_EXPR_H

#include <stdint.h>

/*
 * Pure C11 expression evaluator for tickets 21/22.
 *
 * The evaluator owns no heap, clock, or random source. All values are fixed
 * size. Side effects are possible only through an explicit host callback;
 * tests use that boundary to replay random values and visible writes. Every
 * failure is reported with a stable VmExprStatus code.
 */

enum VmExprType {
    VM_EXPR_NULL = 0,
    VM_EXPR_BOOL,
    VM_EXPR_INT,
    VM_EXPR_STRING
};

enum VmExprStatus {
    VM_EXPR_OK = 0,
    VM_EXPR_ERR_ARGUMENT,
    VM_EXPR_ERR_TYPE,
    VM_EXPR_ERR_OVERFLOW,
    VM_EXPR_ERR_DIV_ZERO,
    VM_EXPR_ERR_STRING,
    VM_EXPR_ERR_STACK,
    VM_EXPR_ERR_PROGRAM,
    VM_EXPR_ERR_LOCAL,
    VM_EXPR_ERR_EFFECT,
    VM_EXPR_ERR_BUDGET
};

enum VmExprCompareOp {
    VM_EXPR_CMP_EQ = 0,
    VM_EXPR_CMP_NE,
    VM_EXPR_CMP_LT,
    VM_EXPR_CMP_LE,
    VM_EXPR_CMP_GT,
    VM_EXPR_CMP_GE
};

enum VmExprBinaryOp {
    VM_EXPR_BINARY_ADD = 0,
    VM_EXPR_BINARY_SUB,
    VM_EXPR_BINARY_MUL,
    VM_EXPR_BINARY_DIV,
    VM_EXPR_BINARY_MOD
};

enum VmExprOpcode {
    VM_EXPR_OP_END = 1,
    VM_EXPR_OP_NULL,
    VM_EXPR_OP_BOOL,
    VM_EXPR_OP_INT,
    VM_EXPR_OP_STRING,
    VM_EXPR_OP_LOAD,
    VM_EXPR_OP_NOT,
    VM_EXPR_OP_TO_BOOL,
    VM_EXPR_OP_COMPARE,
    VM_EXPR_OP_ADD,
    VM_EXPR_OP_SUB,
    VM_EXPR_OP_MUL,
    VM_EXPR_OP_DIV,
    VM_EXPR_OP_MOD,
    VM_EXPR_OP_NEG,
    VM_EXPR_OP_AND,
    VM_EXPR_OP_OR,
    VM_EXPR_OP_EFFECT,
    VM_EXPR_OP_WRITE
};

enum {
    VM_EXPR_STRING_CAP = 64,
    VM_EXPR_STACK_CAP = 32,
    VM_EXPR_LOCAL_CAP = 32
};

enum {
    VM_EXPR_EFFECT_RANDOM = 1,
    VM_EXPR_EFFECT_WRITE = 2,
    VM_EXPR_EFFECT_CLOCK = 3
};

typedef struct VmExprValue {
    enum VmExprType type;
    union {
        int boolean;
        int64_t integer;
        char string[VM_EXPR_STRING_CAP];
    } as;
} VmExprValue;

/*
 * Program instructions:
 * - AND/OR operand is the absolute instruction index of the merge target.
 *   The selected right-hand side must end with TO_BOOL; the unselected side
 *   is skipped without executing any instruction or effect inside it.
 * - PUSH_STRING borrows insn->text for the duration of the evaluation.
 * - EFFECT calls the host callback with argument 0 and pushes its result.
 * - WRITE removes the top INT and passes it to the host callback.
 */
typedef struct VmExprInsn {
    uint32_t opcode;
    uint32_t operand;
    int64_t immediate;
    const char *text;
} VmExprInsn;

typedef struct VmExprProgram {
    const VmExprInsn *code;
    uint32_t count;
    uint32_t local_count;
} VmExprProgram;

/* Return 0 on success; any nonzero return becomes VM_EXPR_ERR_EFFECT. */
typedef int (*VmExprEffectFn)(void *context, uint32_t effect_id,
                              int64_t argument, int64_t *out_value);

typedef struct VmExprVm {
    VmExprValue stack[VM_EXPR_STACK_CAP];
    VmExprValue locals[VM_EXPR_LOCAL_CAP];
    uint32_t stack_depth;
    uint64_t steps;
    uint64_t effect_calls;
    uint32_t error_pc;
    enum VmExprStatus status;
} VmExprVm;

void vm_expr_value_null(VmExprValue *out);
void vm_expr_value_bool(VmExprValue *out, int value);
void vm_expr_value_int(VmExprValue *out, int64_t value);
enum VmExprStatus vm_expr_value_string(VmExprValue *out, const char *text);

int vm_expr_is_truthy(const VmExprValue *value);
enum VmExprStatus vm_expr_compare(const VmExprValue *left,
                                  const VmExprValue *right,
                                  enum VmExprCompareOp op, int *out_boolean);
enum VmExprStatus vm_expr_binary(enum VmExprBinaryOp op,
                                 const VmExprValue *left,
                                 const VmExprValue *right,
                                 VmExprValue *out);
enum VmExprStatus vm_expr_negate(const VmExprValue *value, VmExprValue *out);

void vm_expr_init(VmExprVm *vm);
enum VmExprStatus vm_expr_set_local(VmExprVm *vm, uint32_t index,
                                    const VmExprValue *value);
enum VmExprStatus vm_expr_eval(VmExprVm *vm, const VmExprProgram *program,
                               VmExprEffectFn effect, void *effect_context,
                               uint32_t budget, VmExprValue *out);
const char *vm_expr_status_name(enum VmExprStatus status);
const char *vm_expr_type_name(enum VmExprType type);

#endif
