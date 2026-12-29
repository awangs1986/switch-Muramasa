#include "vm_expr.h"

#include <limits.h>
#include <stddef.h>
#include <string.h>

static enum VmExprStatus check_string(const char *text, size_t *out_len)
{
    size_t len = 0u;

    if (text == NULL)
        return VM_EXPR_ERR_ARGUMENT;
    while (len < (size_t)VM_EXPR_STRING_CAP && text[len] != '\0')
        ++len;
    if (len >= (size_t)VM_EXPR_STRING_CAP)
        return VM_EXPR_ERR_STRING;
    if (out_len != NULL)
        *out_len = len;
    return VM_EXPR_OK;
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

static int safe_mul(int64_t left, int64_t right, int64_t *out)
{
    if (left == 0 || right == 0) {
        *out = 0;
        return 1;
    }
    if (left > 0) {
        if (right > 0) {
            if (left > INT64_MAX / right)
                return 0;
        } else if (right < INT64_MIN / left) {
            return 0;
        }
    } else {
        if (right > 0) {
            if (left < INT64_MIN / right)
                return 0;
        } else if (left < INT64_MAX / right) {
            return 0;
        }
    }
    *out = left * right;
    return 1;
}

static int compare_int(int64_t left, int64_t right, enum VmExprCompareOp op)
{
    switch (op) {
    case VM_EXPR_CMP_EQ: return left == right;
    case VM_EXPR_CMP_NE: return left != right;
    case VM_EXPR_CMP_LT: return left < right;
    case VM_EXPR_CMP_LE: return left <= right;
    case VM_EXPR_CMP_GT: return left > right;
    case VM_EXPR_CMP_GE: return left >= right;
    default: return 0;
    }
}

static int compare_order(int order, enum VmExprCompareOp op)
{
    switch (op) {
    case VM_EXPR_CMP_EQ: return order == 0;
    case VM_EXPR_CMP_NE: return order != 0;
    case VM_EXPR_CMP_LT: return order < 0;
    case VM_EXPR_CMP_LE: return order <= 0;
    case VM_EXPR_CMP_GT: return order > 0;
    case VM_EXPR_CMP_GE: return order >= 0;
    default: return 0;
    }
}

void vm_expr_value_null(VmExprValue *out)
{
    if (out == NULL)
        return;
    memset(out, 0, sizeof(*out));
    out->type = VM_EXPR_NULL;
}

void vm_expr_value_bool(VmExprValue *out, int value)
{
    if (out == NULL)
        return;
    memset(out, 0, sizeof(*out));
    out->type = VM_EXPR_BOOL;
    out->as.boolean = value != 0 ? 1 : 0;
}

void vm_expr_value_int(VmExprValue *out, int64_t value)
{
    if (out == NULL)
        return;
    memset(out, 0, sizeof(*out));
    out->type = VM_EXPR_INT;
    out->as.integer = value;
}

enum VmExprStatus vm_expr_value_string(VmExprValue *out, const char *text)
{
    size_t len = 0u;
    enum VmExprStatus status;

    if (out == NULL)
        return VM_EXPR_ERR_ARGUMENT;
    status = check_string(text, &len);
    if (status != VM_EXPR_OK)
        return status;
    memset(out, 0, sizeof(*out));
    out->type = VM_EXPR_STRING;
    if (len != 0u)
        memcpy(out->as.string, text, len);
    out->as.string[len] = '\0';
    return VM_EXPR_OK;
}

int vm_expr_is_truthy(const VmExprValue *value)
{
    if (value == NULL)
        return 0;
    switch (value->type) {
    case VM_EXPR_NULL:
        return 0;
    case VM_EXPR_BOOL:
        return value->as.boolean != 0;
    case VM_EXPR_INT:
        return value->as.integer != 0;
    case VM_EXPR_STRING:
        return value->as.string[0] != '\0';
    default:
        return 0;
    }
}

enum VmExprStatus vm_expr_compare(const VmExprValue *left,
                                  const VmExprValue *right,
                                  enum VmExprCompareOp op, int *out_boolean)
{
    size_t left_len = 0u;
    size_t right_len = 0u;
    enum VmExprStatus status;
    int order = 0;

    if (left == NULL || right == NULL || out_boolean == NULL)
        return VM_EXPR_ERR_ARGUMENT;
    if ((unsigned int)op > (unsigned int)VM_EXPR_CMP_GE)
        return VM_EXPR_ERR_ARGUMENT;

    if (left->type != right->type) {
        if (op == VM_EXPR_CMP_EQ || op == VM_EXPR_CMP_NE) {
            *out_boolean = op == VM_EXPR_CMP_NE ? 1 : 0;
            return VM_EXPR_OK;
        }
        return VM_EXPR_ERR_TYPE;
    }

    switch (left->type) {
    case VM_EXPR_NULL:
        if (op != VM_EXPR_CMP_EQ && op != VM_EXPR_CMP_NE)
            return VM_EXPR_ERR_TYPE;
        *out_boolean = op == VM_EXPR_CMP_EQ ? 1 : 0;
        return VM_EXPR_OK;

    case VM_EXPR_BOOL:
        if (op != VM_EXPR_CMP_EQ && op != VM_EXPR_CMP_NE)
            return VM_EXPR_ERR_TYPE;
        order = (left->as.boolean != 0) == (right->as.boolean != 0)
                    ? 0 : ((left->as.boolean != 0) ? 1 : -1);
        *out_boolean = compare_order(order, op);
        return VM_EXPR_OK;

    case VM_EXPR_INT:
        *out_boolean = compare_int(left->as.integer, right->as.integer, op);
        return VM_EXPR_OK;

    case VM_EXPR_STRING:
        status = check_string(left->as.string, &left_len);
        if (status != VM_EXPR_OK)
            return status;
        status = check_string(right->as.string, &right_len);
        if (status != VM_EXPR_OK)
            return status;
        {
            size_t common = left_len < right_len ? left_len : right_len;
            order = common == 0u
                        ? 0
                        : memcmp(left->as.string, right->as.string, common);
            if (order == 0 && left_len < right_len)
                order = -1;
            else if (order == 0 && left_len > right_len)
                order = 1;
        }
        if (order < 0)
            order = -1;
        else if (order > 0)
            order = 1;
        *out_boolean = compare_order(order, op);
        return VM_EXPR_OK;

    default:
        return VM_EXPR_ERR_TYPE;
    }
}

enum VmExprStatus vm_expr_binary(enum VmExprBinaryOp op,
                                 const VmExprValue *left,
                                 const VmExprValue *right,
                                 VmExprValue *out)
{
    int64_t a;
    int64_t b;
    int64_t result;

    if (left == NULL || right == NULL || out == NULL)
        return VM_EXPR_ERR_ARGUMENT;
    if (left->type != VM_EXPR_INT || right->type != VM_EXPR_INT)
        return VM_EXPR_ERR_TYPE;
    a = left->as.integer;
    b = right->as.integer;

    switch (op) {
    case VM_EXPR_BINARY_ADD:
        if (!safe_add(a, b, &result))
            return VM_EXPR_ERR_OVERFLOW;
        break;
    case VM_EXPR_BINARY_SUB:
        if (!safe_sub(a, b, &result))
            return VM_EXPR_ERR_OVERFLOW;
        break;
    case VM_EXPR_BINARY_MUL:
        if (!safe_mul(a, b, &result))
            return VM_EXPR_ERR_OVERFLOW;
        break;
    case VM_EXPR_BINARY_DIV:
    case VM_EXPR_BINARY_MOD:
        if (b == 0)
            return VM_EXPR_ERR_DIV_ZERO;
        if (a == INT64_MIN && b == -1)
            return VM_EXPR_ERR_OVERFLOW;
        result = op == VM_EXPR_BINARY_DIV ? a / b : a % b;
        break;
    default:
        return VM_EXPR_ERR_ARGUMENT;
    }
    vm_expr_value_int(out, result);
    return VM_EXPR_OK;
}

enum VmExprStatus vm_expr_negate(const VmExprValue *value, VmExprValue *out)
{
    if (value == NULL || out == NULL)
        return VM_EXPR_ERR_ARGUMENT;
    if (value->type != VM_EXPR_INT)
        return VM_EXPR_ERR_TYPE;
    if (value->as.integer == INT64_MIN)
        return VM_EXPR_ERR_OVERFLOW;
    vm_expr_value_int(out, -value->as.integer);
    return VM_EXPR_OK;
}

void vm_expr_init(VmExprVm *vm)
{
    uint32_t index;

    if (vm == NULL)
        return;
    memset(vm, 0, sizeof(*vm));
    for (index = 0u; index < (uint32_t)VM_EXPR_LOCAL_CAP; ++index)
        vm_expr_value_null(&vm->locals[index]);
    vm->status = VM_EXPR_OK;
}

enum VmExprStatus vm_expr_set_local(VmExprVm *vm, uint32_t index,
                                    const VmExprValue *value)
{
    if (vm == NULL || value == NULL)
        return VM_EXPR_ERR_ARGUMENT;
    if (index >= (uint32_t)VM_EXPR_LOCAL_CAP)
        return VM_EXPR_ERR_LOCAL;
    vm->locals[index] = *value;
    return VM_EXPR_OK;
}

static enum VmExprStatus push_value(VmExprVm *vm, const VmExprValue *value)
{
    if (vm->stack_depth >= (uint32_t)VM_EXPR_STACK_CAP)
        return VM_EXPR_ERR_STACK;
    vm->stack[vm->stack_depth] = *value;
    vm->stack_depth += 1u;
    return VM_EXPR_OK;
}

static enum VmExprStatus exec_one(VmExprVm *vm, const VmExprProgram *program,
                                  const VmExprInsn *insn, uint32_t pc,
                                  VmExprEffectFn effect, void *effect_context,
                                  uint32_t *next_pc, int *done)
{
    VmExprValue value;
    VmExprValue result;
    enum VmExprStatus status;
    int truthy;
    int boolean;
    int64_t effect_result = 0;

    switch (insn->opcode) {
    case VM_EXPR_OP_END:
        *done = 1;
        *next_pc = pc;
        return VM_EXPR_OK;

    case VM_EXPR_OP_NULL:
        vm_expr_value_null(&value);
        *next_pc = pc + 1u;
        return push_value(vm, &value);

    case VM_EXPR_OP_BOOL:
        vm_expr_value_bool(&value, insn->immediate != 0);
        *next_pc = pc + 1u;
        return push_value(vm, &value);

    case VM_EXPR_OP_INT:
        vm_expr_value_int(&value, insn->immediate);
        *next_pc = pc + 1u;
        return push_value(vm, &value);

    case VM_EXPR_OP_STRING:
        status = vm_expr_value_string(&value, insn->text);
        if (status != VM_EXPR_OK)
            return status;
        *next_pc = pc + 1u;
        return push_value(vm, &value);

    case VM_EXPR_OP_LOAD:
        if (insn->operand >= program->local_count ||
            insn->operand >= (uint32_t)VM_EXPR_LOCAL_CAP)
            return VM_EXPR_ERR_LOCAL;
        *next_pc = pc + 1u;
        return push_value(vm, &vm->locals[insn->operand]);

    case VM_EXPR_OP_NOT:
    case VM_EXPR_OP_TO_BOOL:
        if (vm->stack_depth == 0u)
            return VM_EXPR_ERR_STACK;
        truthy = vm_expr_is_truthy(&vm->stack[vm->stack_depth - 1u]);
        if (insn->opcode == VM_EXPR_OP_NOT)
            truthy = truthy == 0 ? 1 : 0;
        vm_expr_value_bool(&vm->stack[vm->stack_depth - 1u], truthy);
        *next_pc = pc + 1u;
        return VM_EXPR_OK;

    case VM_EXPR_OP_COMPARE:
        if ((unsigned int)insn->operand > (unsigned int)VM_EXPR_CMP_GE)
            return VM_EXPR_ERR_PROGRAM;
        if (vm->stack_depth < 2u)
            return VM_EXPR_ERR_STACK;
        status = vm_expr_compare(&vm->stack[vm->stack_depth - 2u],
                                 &vm->stack[vm->stack_depth - 1u],
                                 (enum VmExprCompareOp)insn->operand,
                                 &boolean);
        if (status != VM_EXPR_OK)
            return status;
        vm_expr_value_bool(&vm->stack[vm->stack_depth - 2u], boolean);
        vm->stack_depth -= 1u;
        *next_pc = pc + 1u;
        return VM_EXPR_OK;

    case VM_EXPR_OP_ADD:
    case VM_EXPR_OP_SUB:
    case VM_EXPR_OP_MUL:
    case VM_EXPR_OP_DIV:
    case VM_EXPR_OP_MOD: {
        enum VmExprBinaryOp binary;
        if (vm->stack_depth < 2u)
            return VM_EXPR_ERR_STACK;
        switch (insn->opcode) {
        case VM_EXPR_OP_ADD: binary = VM_EXPR_BINARY_ADD; break;
        case VM_EXPR_OP_SUB: binary = VM_EXPR_BINARY_SUB; break;
        case VM_EXPR_OP_MUL: binary = VM_EXPR_BINARY_MUL; break;
        case VM_EXPR_OP_DIV: binary = VM_EXPR_BINARY_DIV; break;
        default: binary = VM_EXPR_BINARY_MOD; break;
        }
        status = vm_expr_binary(binary,
                                &vm->stack[vm->stack_depth - 2u],
                                &vm->stack[vm->stack_depth - 1u], &result);
        if (status != VM_EXPR_OK)
            return status;
        vm->stack[vm->stack_depth - 2u] = result;
        vm->stack_depth -= 1u;
        *next_pc = pc + 1u;
        return VM_EXPR_OK;
    }

    case VM_EXPR_OP_NEG:
        if (vm->stack_depth == 0u)
            return VM_EXPR_ERR_STACK;
        status = vm_expr_negate(&vm->stack[vm->stack_depth - 1u], &result);
        if (status != VM_EXPR_OK)
            return status;
        vm->stack[vm->stack_depth - 1u] = result;
        *next_pc = pc + 1u;
        return VM_EXPR_OK;

    case VM_EXPR_OP_AND:
    case VM_EXPR_OP_OR:
        if (insn->operand >= program->count)
            return VM_EXPR_ERR_PROGRAM;
        if (vm->stack_depth == 0u)
            return VM_EXPR_ERR_STACK;
        truthy = vm_expr_is_truthy(&vm->stack[vm->stack_depth - 1u]);
        if ((insn->opcode == VM_EXPR_OP_AND && truthy == 0) ||
            (insn->opcode == VM_EXPR_OP_OR && truthy != 0)) {
            vm_expr_value_bool(&vm->stack[vm->stack_depth - 1u],
                               insn->opcode == VM_EXPR_OP_OR ? 1 : 0);
            *next_pc = insn->operand;
        } else {
            vm->stack_depth -= 1u;
            *next_pc = pc + 1u;
        }
        return VM_EXPR_OK;

    case VM_EXPR_OP_EFFECT:
        if (vm->stack_depth >= (uint32_t)VM_EXPR_STACK_CAP)
            return VM_EXPR_ERR_STACK;
        if (effect == NULL)
            return VM_EXPR_ERR_EFFECT;
        if (effect(effect_context, insn->operand, 0, &effect_result) != 0)
            return VM_EXPR_ERR_EFFECT;
        vm_expr_value_int(&value, effect_result);
        *next_pc = pc + 1u;
        status = push_value(vm, &value);
        if (status == VM_EXPR_OK)
            vm->effect_calls += 1u;
        return status;

    case VM_EXPR_OP_WRITE:
        if (vm->stack_depth == 0u)
            return VM_EXPR_ERR_STACK;
        if (vm->stack[vm->stack_depth - 1u].type != VM_EXPR_INT)
            return VM_EXPR_ERR_TYPE;
        if (effect == NULL)
            return VM_EXPR_ERR_EFFECT;
        if (effect(effect_context, insn->operand,
                   vm->stack[vm->stack_depth - 1u].as.integer,
                   &effect_result) != 0)
            return VM_EXPR_ERR_EFFECT;
        vm->stack_depth -= 1u;
        vm->effect_calls += 1u;
        *next_pc = pc + 1u;
        return VM_EXPR_OK;

    default:
        return VM_EXPR_ERR_PROGRAM;
    }
}

enum VmExprStatus vm_expr_eval(VmExprVm *vm, const VmExprProgram *program,
                               VmExprEffectFn effect, void *effect_context,
                               uint32_t budget, VmExprValue *out)
{
    enum VmExprStatus status;
    uint32_t pc = 0u;
    uint32_t remaining = budget;

    if (out != NULL)
        vm_expr_value_null(out);
    if (vm == NULL)
        return VM_EXPR_ERR_ARGUMENT;

    vm->stack_depth = 0u;
    vm->steps = 0u;
    vm->effect_calls = 0u;
    vm->error_pc = 0u;
    vm->status = VM_EXPR_OK;

    if (program == NULL || program->code == NULL || program->count == 0u ||
        program->local_count > (uint32_t)VM_EXPR_LOCAL_CAP) {
        vm->status = VM_EXPR_ERR_PROGRAM;
        return vm->status;
    }
    if (budget == 0u) {
        vm->status = VM_EXPR_ERR_BUDGET;
        return vm->status;
    }

    for (;;) {
        const VmExprInsn *insn;
        uint32_t next_pc = pc;
        int done = 0;

        if (pc >= program->count) {
            status = VM_EXPR_ERR_PROGRAM;
            vm->error_pc = pc;
            break;
        }
        if (remaining == 0u) {
            status = VM_EXPR_ERR_BUDGET;
            vm->error_pc = pc;
            break;
        }
        --remaining;
        insn = &program->code[pc];
        status = exec_one(vm, program, insn, pc, effect, effect_context,
                          &next_pc, &done);
        if (status != VM_EXPR_OK) {
            vm->error_pc = pc;
            break;
        }
        vm->steps += 1u;
        pc = next_pc;
        if (done) {
            if (vm->stack_depth == 0u) {
                status = VM_EXPR_ERR_STACK;
                vm->error_pc = pc;
                break;
            }
            if (out != NULL)
                *out = vm->stack[vm->stack_depth - 1u];
            status = VM_EXPR_OK;
            break;
        }
    }
    vm->status = status;
    if (status != VM_EXPR_OK && out != NULL)
        vm_expr_value_null(out);
    return status;
}

const char *vm_expr_status_name(enum VmExprStatus status)
{
    switch (status) {
    case VM_EXPR_OK: return "VM_EXPR_OK";
    case VM_EXPR_ERR_ARGUMENT: return "VM_EXPR_ERR_ARGUMENT";
    case VM_EXPR_ERR_TYPE: return "VM_EXPR_ERR_TYPE";
    case VM_EXPR_ERR_OVERFLOW: return "VM_EXPR_ERR_OVERFLOW";
    case VM_EXPR_ERR_DIV_ZERO: return "VM_EXPR_ERR_DIV_ZERO";
    case VM_EXPR_ERR_STRING: return "VM_EXPR_ERR_STRING";
    case VM_EXPR_ERR_STACK: return "VM_EXPR_ERR_STACK";
    case VM_EXPR_ERR_PROGRAM: return "VM_EXPR_ERR_PROGRAM";
    case VM_EXPR_ERR_LOCAL: return "VM_EXPR_ERR_LOCAL";
    case VM_EXPR_ERR_EFFECT: return "VM_EXPR_ERR_EFFECT";
    case VM_EXPR_ERR_BUDGET: return "VM_EXPR_ERR_BUDGET";
    default: return "VM_EXPR_ERR_UNKNOWN";
    }
}

const char *vm_expr_type_name(enum VmExprType type)
{
    switch (type) {
    case VM_EXPR_NULL: return "VM_EXPR_NULL";
    case VM_EXPR_BOOL: return "VM_EXPR_BOOL";
    case VM_EXPR_INT: return "VM_EXPR_INT";
    case VM_EXPR_STRING: return "VM_EXPR_STRING";
    default: return "VM_EXPR_UNKNOWN_TYPE";
    }
}
