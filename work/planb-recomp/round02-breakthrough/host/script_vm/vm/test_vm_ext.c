#include "vm_expr.h"
#include "vm_control.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static unsigned assertions;
static unsigned failures;
static unsigned cases_run;
static const char *current_case = "";

#define CHECK(expr) do { \
    ++assertions; \
    if (!(expr)) { \
        ++failures; \
        printf("FAIL case=%s line=%d expr=%s\n", \
               current_case, __LINE__, #expr); \
    } \
} while (0)

#define CHECK_U64(expr, expected) do { \
    uint64_t actual_ = (uint64_t)(expr); \
    uint64_t expected_ = (uint64_t)(expected); \
    ++assertions; \
    if (actual_ != expected_) { \
        ++failures; \
        printf("FAIL case=%s line=%d expr=%s actual=%llu expected=%llu\n", \
               current_case, __LINE__, #expr, \
               (unsigned long long)actual_, \
               (unsigned long long)expected_); \
    } \
} while (0)

#define CHECK_I64(expr, expected) do { \
    int64_t actual_ = (int64_t)(expr); \
    int64_t expected_ = (int64_t)(expected); \
    ++assertions; \
    if (actual_ != expected_) { \
        ++failures; \
        printf("FAIL case=%s line=%d expr=%s actual=%lld expected=%lld\n", \
               current_case, __LINE__, #expr, \
               (long long)actual_, (long long)expected_); \
    } \
} while (0)

typedef struct EffectFixture {
    uint32_t total_calls;
    uint32_t write_calls;
    uint32_t random_calls;
    uint32_t clock_calls;
    int64_t writes[160];
    uint32_t write_count;
    uint64_t random_values[160];
    uint32_t random_count;
    uint64_t rng_state;
    uint64_t clock_value;
} EffectFixture;

static void fixture_init(EffectFixture *fixture, uint64_t seed)
{
    memset(fixture, 0, sizeof(*fixture));
    fixture->rng_state = seed;
    fixture->clock_value = 100u;
}

static int fixture_effect(void *context, uint32_t effect_id,
                          int64_t argument, int64_t *out_value)
{
    EffectFixture *fixture = (EffectFixture *)context;

    if (fixture == NULL || out_value == NULL)
        return 1;
    ++fixture->total_calls;
    switch (effect_id) {
    case VM_EXPR_EFFECT_RANDOM:
        ++fixture->random_calls;
        fixture->rng_state = fixture->rng_state * 6364136223846793005ULL +
                             1442695040888963407ULL;
        *out_value = (int64_t)((fixture->rng_state >> 33u) % 1000000ULL) + 1;
        if (fixture->random_count < 160u)
            fixture->random_values[fixture->random_count] = (uint64_t)*out_value;
        ++fixture->random_count;
        return 0;
    case VM_EXPR_EFFECT_WRITE:
        ++fixture->write_calls;
        if (fixture->write_count < 160u)
            fixture->writes[fixture->write_count] = argument;
        ++fixture->write_count;
        *out_value = argument;
        return 0;
    case VM_EXPR_EFFECT_CLOCK:
        ++fixture->clock_calls;
        *out_value = (int64_t)fixture->clock_value;
        ++fixture->clock_value;
        return 0;
    default:
        return 1;
    }
}

static void set_expr(VmExprInsn *insn, uint32_t opcode, uint32_t operand,
                     int64_t immediate, const char *text)
{
    insn->opcode = opcode;
    insn->operand = operand;
    insn->immediate = immediate;
    insn->text = text;
}

static void set_ctrl(VmCtrlInsn *insn, uint32_t opcode, uint32_t operand,
                     int64_t immediate)
{
    insn->opcode = opcode;
    insn->operand = operand;
    insn->immediate = immediate;
}

static void expect_compare(const VmExprValue *left, const VmExprValue *right,
                           enum VmExprCompareOp op, int expected)
{
    int result = -1;
    CHECK_U64(vm_expr_compare(left, right, op, &result), VM_EXPR_OK);
    CHECK_U64(result, (uint64_t)expected);
}

static void expect_compare_error(const VmExprValue *left,
                                 const VmExprValue *right,
                                 enum VmExprCompareOp op,
                                 enum VmExprStatus expected)
{
    int result = -1;
    CHECK_U64(vm_expr_compare(left, right, op, &result), expected);
}

static void expect_binary(enum VmExprBinaryOp op,
                          int64_t left_value, int64_t right_value,
                          int64_t expected)
{
    VmExprValue left;
    VmExprValue right;
    VmExprValue out;
    vm_expr_value_int(&left, left_value);
    vm_expr_value_int(&right, right_value);
    vm_expr_value_null(&out);
    CHECK_U64(vm_expr_binary(op, &left, &right, &out), VM_EXPR_OK);
    CHECK_U64(out.type, VM_EXPR_INT);
    CHECK_I64(out.as.integer, expected);
}

static void expect_binary_error(enum VmExprBinaryOp op,
                                int64_t left_value, int64_t right_value,
                                enum VmExprStatus expected)
{
    VmExprValue left;
    VmExprValue right;
    VmExprValue out;
    vm_expr_value_int(&left, left_value);
    vm_expr_value_int(&right, right_value);
    vm_expr_value_int(&out, 123);
    CHECK_U64(vm_expr_binary(op, &left, &right, &out), expected);
}

static void case_expr_values_and_errors(void)
{
    VmExprValue left;
    VmExprValue right;
    VmExprValue out;
    VmExprValue bad;
    VmExprVm vm;
    VmExprProgram program;
    VmExprInsn code[40];
    EffectFixture fixture;
    uint32_t index;
    int result = 0;

    current_case = "expr_values_and_errors";
    ++cases_run;

    vm_expr_value_null(NULL);
    vm_expr_value_bool(NULL, 1);
    vm_expr_value_int(NULL, 1);
    CHECK_U64(vm_expr_value_string(NULL, "x"), VM_EXPR_ERR_ARGUMENT);
    CHECK_U64(vm_expr_value_string(&left, NULL), VM_EXPR_ERR_ARGUMENT);
    {
        char too_long[80];
        memset(too_long, 'x', sizeof(too_long));
        too_long[sizeof(too_long) - 1u] = '\0';
        CHECK_U64(vm_expr_value_string(&left, too_long),
                  VM_EXPR_ERR_STRING);
    }
    CHECK_U64(vm_expr_value_string(&left, ""), VM_EXPR_OK);
    CHECK_U64(left.type, VM_EXPR_STRING);
    CHECK(strcmp(left.as.string, "") == 0);

    CHECK(strcmp(vm_expr_status_name(VM_EXPR_ERR_TYPE),
                 "VM_EXPR_ERR_TYPE") == 0);
    CHECK(strcmp(vm_expr_status_name((enum VmExprStatus)99),
                 "VM_EXPR_ERR_UNKNOWN") == 0);
    CHECK(strcmp(vm_expr_type_name(VM_EXPR_STRING), "VM_EXPR_STRING") == 0);
    CHECK(strcmp(vm_expr_type_name((enum VmExprType)99),
                 "VM_EXPR_UNKNOWN_TYPE") == 0);
    CHECK_U64(vm_expr_compare(NULL, &left, VM_EXPR_CMP_EQ, &result),
              VM_EXPR_ERR_ARGUMENT);
    CHECK_U64(vm_expr_binary(VM_EXPR_BINARY_ADD, NULL, &left, &out),
              VM_EXPR_ERR_ARGUMENT);
    CHECK_U64(vm_expr_negate(NULL, &out), VM_EXPR_ERR_ARGUMENT);

    /* Numeric comparisons, including equal, negative, and boundary values. */
    vm_expr_value_int(&left, -5);
    vm_expr_value_int(&right, 7);
    expect_compare(&left, &right, VM_EXPR_CMP_EQ, 0);
    expect_compare(&left, &right, VM_EXPR_CMP_NE, 1);
    expect_compare(&left, &right, VM_EXPR_CMP_LT, 1);
    expect_compare(&left, &right, VM_EXPR_CMP_LE, 1);
    expect_compare(&left, &right, VM_EXPR_CMP_GT, 0);
    expect_compare(&left, &right, VM_EXPR_CMP_GE, 0);
    vm_expr_value_int(&left, INT64_MIN);
    vm_expr_value_int(&right, INT64_MAX);
    expect_compare(&left, &right, VM_EXPR_CMP_LT, 1);
    vm_expr_value_int(&left, INT64_MAX);
    vm_expr_value_int(&right, INT64_MAX);
    expect_compare(&left, &right, VM_EXPR_CMP_EQ, 1);
    expect_compare(&left, &right, VM_EXPR_CMP_GE, 1);

    /* String comparisons are bytewise and distinguish empty from non-empty. */
    CHECK_U64(vm_expr_value_string(&left, "alpha"), VM_EXPR_OK);
    CHECK_U64(vm_expr_value_string(&right, "beta"), VM_EXPR_OK);
    expect_compare(&left, &right, VM_EXPR_CMP_EQ, 0);
    expect_compare(&left, &right, VM_EXPR_CMP_NE, 1);
    expect_compare(&left, &right, VM_EXPR_CMP_LT, 1);
    expect_compare(&left, &right, VM_EXPR_CMP_LE, 1);
    expect_compare(&left, &right, VM_EXPR_CMP_GT, 0);
    expect_compare(&left, &right, VM_EXPR_CMP_GE, 0);
    CHECK_U64(vm_expr_value_string(&right, "alpha"), VM_EXPR_OK);
    expect_compare(&left, &right, VM_EXPR_CMP_EQ, 1);
    expect_compare(&left, &right, VM_EXPR_CMP_LE, 1);
    CHECK_U64(vm_expr_value_string(&left, ""), VM_EXPR_OK);
    CHECK_U64(vm_expr_value_string(&right, "a"), VM_EXPR_OK);
    expect_compare(&left, &right, VM_EXPR_CMP_LT, 1);

    /* Null, bool, cross-type equality, and relational type errors. */
    vm_expr_value_null(&left);
    vm_expr_value_null(&right);
    expect_compare(&left, &right, VM_EXPR_CMP_EQ, 1);
    expect_compare(&left, &right, VM_EXPR_CMP_NE, 0);
    expect_compare_error(&left, &right, VM_EXPR_CMP_LT, VM_EXPR_ERR_TYPE);
    vm_expr_value_int(&right, 0);
    expect_compare(&left, &right, VM_EXPR_CMP_EQ, 0);
    expect_compare(&left, &right, VM_EXPR_CMP_NE, 1);
    expect_compare_error(&left, &right, VM_EXPR_CMP_GT, VM_EXPR_ERR_TYPE);
    vm_expr_value_bool(&left, 1);
    vm_expr_value_int(&right, 1);
    expect_compare(&left, &right, VM_EXPR_CMP_EQ, 0);
    expect_compare(&left, &right, VM_EXPR_CMP_NE, 1);
    expect_compare_error(&left, &right, VM_EXPR_CMP_LE, VM_EXPR_ERR_TYPE);
    vm_expr_value_bool(&right, 0);
    expect_compare(&left, &right, VM_EXPR_CMP_NE, 1);
    expect_compare_error(&left, &right, VM_EXPR_CMP_LT, VM_EXPR_ERR_TYPE);
    vm_expr_value_int(&left, 7);
    CHECK_U64(vm_expr_value_string(&right, "7"), VM_EXPR_OK);
    expect_compare(&left, &right, VM_EXPR_CMP_EQ, 0);
    expect_compare(&left, &right, VM_EXPR_CMP_NE, 1);
    expect_compare_error(&left, &right, VM_EXPR_CMP_GE, VM_EXPR_ERR_TYPE);
    CHECK_U64(vm_expr_compare(&left, &right,
                              (enum VmExprCompareOp)99, &result),
              VM_EXPR_ERR_ARGUMENT);

    memset(&bad, 0, sizeof(bad));
    bad.type = VM_EXPR_STRING;
    memset(bad.as.string, 'x', sizeof(bad.as.string));
    expect_compare_error(&bad, &bad, VM_EXPR_CMP_EQ, VM_EXPR_ERR_STRING);

    CHECK(vm_expr_is_truthy(&left));
    vm_expr_value_null(&left);
    CHECK(!vm_expr_is_truthy(&left));
    CHECK(!vm_expr_is_truthy(NULL));

    /* Normal arithmetic and exact signed-int64 boundaries. */
    expect_binary(VM_EXPR_BINARY_ADD, 20, 22, 42);
    expect_binary(VM_EXPR_BINARY_SUB, 20, 22, -2);
    expect_binary(VM_EXPR_BINARY_MUL, -3, 7, -21);
    expect_binary(VM_EXPR_BINARY_DIV, -7, 2, -3);
    expect_binary(VM_EXPR_BINARY_MOD, -7, 2, -1);
    expect_binary(VM_EXPR_BINARY_ADD, INT64_MAX, 0, INT64_MAX);
    expect_binary(VM_EXPR_BINARY_SUB, INT64_MIN, 0, INT64_MIN);
    expect_binary(VM_EXPR_BINARY_MUL, INT64_MAX, 1, INT64_MAX);
    expect_binary(VM_EXPR_BINARY_MUL, INT64_MIN, 1, INT64_MIN);
    expect_binary(VM_EXPR_BINARY_MUL, INT64_MIN, 0, 0);
    expect_binary(VM_EXPR_BINARY_MUL, -1, -1, 1);
    expect_binary_error(VM_EXPR_BINARY_ADD, INT64_MAX, 1,
                        VM_EXPR_ERR_OVERFLOW);
    expect_binary_error(VM_EXPR_BINARY_ADD, INT64_MIN, -1,
                        VM_EXPR_ERR_OVERFLOW);
    expect_binary_error(VM_EXPR_BINARY_SUB, INT64_MAX, -1,
                        VM_EXPR_ERR_OVERFLOW);
    expect_binary_error(VM_EXPR_BINARY_SUB, INT64_MIN, 1,
                        VM_EXPR_ERR_OVERFLOW);
    expect_binary_error(VM_EXPR_BINARY_MUL, INT64_MAX, 2,
                        VM_EXPR_ERR_OVERFLOW);
    expect_binary_error(VM_EXPR_BINARY_MUL, INT64_MIN, -1,
                        VM_EXPR_ERR_OVERFLOW);
    expect_binary_error(VM_EXPR_BINARY_DIV, 7, 0, VM_EXPR_ERR_DIV_ZERO);
    expect_binary_error(VM_EXPR_BINARY_MOD, 7, 0, VM_EXPR_ERR_DIV_ZERO);
    expect_binary_error(VM_EXPR_BINARY_DIV, INT64_MIN, -1,
                        VM_EXPR_ERR_OVERFLOW);
    expect_binary_error(VM_EXPR_BINARY_MOD, INT64_MIN, -1,
                        VM_EXPR_ERR_OVERFLOW);
    vm_expr_value_string(&left, "x");
    vm_expr_value_int(&right, 0);
    vm_expr_value_int(&out, 9);
    CHECK_U64(vm_expr_binary(VM_EXPR_BINARY_DIV, &left, &right, &out),
              VM_EXPR_ERR_TYPE);
    CHECK_U64(vm_expr_binary((enum VmExprBinaryOp)99, &right, &right, &out),
              VM_EXPR_ERR_ARGUMENT);

    vm_expr_value_int(&left, 5);
    CHECK_U64(vm_expr_negate(&left, &out), VM_EXPR_OK);
    CHECK_I64(out.as.integer, -5);
    vm_expr_value_int(&left, INT64_MIN);
    CHECK_U64(vm_expr_negate(&left, &out), VM_EXPR_ERR_OVERFLOW);
    vm_expr_value_string(&left, "x");
    CHECK_U64(vm_expr_negate(&left, &out), VM_EXPR_ERR_TYPE);

    /* Program evaluation with locals, strings, and arithmetic opcodes. */
    memset(code, 0, sizeof(code));
    set_expr(&code[0], VM_EXPR_OP_LOAD, 0u, 0, NULL);
    set_expr(&code[1], VM_EXPR_OP_STRING, 0u, 0, "beta");
    set_expr(&code[2], VM_EXPR_OP_COMPARE, VM_EXPR_CMP_GT, 0, NULL);
    set_expr(&code[3], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr(&code[4], VM_EXPR_OP_END, 0u, 0, NULL);
    program.code = code;
    program.count = 5u;
    program.local_count = 1u;
    vm_expr_init(&vm);
    CHECK_U64(vm_expr_value_string(&left, "gamma"), VM_EXPR_OK);
    CHECK_U64(vm_expr_set_local(&vm, 0u, &left), VM_EXPR_OK);
    CHECK_U64(vm_expr_set_local(&vm, 32u, &left), VM_EXPR_ERR_LOCAL);
    CHECK_U64(vm_expr_set_local(NULL, 0u, &left), VM_EXPR_ERR_ARGUMENT);
    fixture_init(&fixture, 1u);
    vm_expr_value_null(&out);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 16u,
                           &out), VM_EXPR_OK);
    CHECK_U64(out.type, VM_EXPR_BOOL);
    CHECK_U64(out.as.boolean, 1u);
    CHECK_U64(vm.steps, 5u);
    CHECK_U64(vm.effect_calls, 0u);
    CHECK_U64(vm.stack_depth, 1u);

    set_expr(&code[0], VM_EXPR_OP_INT, 0u, 6, NULL);
    set_expr(&code[1], VM_EXPR_OP_INT, 0u, 7, NULL);
    set_expr(&code[2], VM_EXPR_OP_MUL, 0u, 0, NULL);
    set_expr(&code[3], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 4u;
    program.local_count = 0u;
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 8u, &out),
              VM_EXPR_OK);
    CHECK_U64(out.type, VM_EXPR_INT);
    CHECK_I64(out.as.integer, 42);
    CHECK_U64(vm.effect_calls, 0u);

    set_expr(&code[0], VM_EXPR_OP_INT, 0u, INT64_MAX, NULL);
    set_expr(&code[1], VM_EXPR_OP_INT, 0u, 1, NULL);
    set_expr(&code[2], VM_EXPR_OP_ADD, 0u, 0, NULL);
    set_expr(&code[3], VM_EXPR_OP_END, 0u, 0, NULL);
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 8u, &out),
              VM_EXPR_ERR_OVERFLOW);
    CHECK_U64(vm.status, VM_EXPR_ERR_OVERFLOW);
    CHECK_U64(vm.error_pc, 2u);
    CHECK_U64(vm.steps, 2u);
    CHECK_U64(out.type, VM_EXPR_NULL);

    set_expr(&code[0], VM_EXPR_OP_INT, 0u, 7, NULL);
    set_expr(&code[1], VM_EXPR_OP_INT, 0u, 0, NULL);
    set_expr(&code[2], VM_EXPR_OP_DIV, 0u, 0, NULL);
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 8u, &out),
              VM_EXPR_ERR_DIV_ZERO);
    CHECK_U64(vm.error_pc, 2u);
    CHECK_U64(vm.steps, 2u);

    set_expr(&code[0], VM_EXPR_OP_STRING, 0u, 0, "x");
    set_expr(&code[1], VM_EXPR_OP_INT, 0u, 1, NULL);
    set_expr(&code[2], VM_EXPR_OP_ADD, 0u, 0, NULL);
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 8u, &out),
              VM_EXPR_ERR_TYPE);
    CHECK_U64(vm.error_pc, 2u);

    set_expr(&code[0], VM_EXPR_OP_NULL, 0u, 0, NULL);
    set_expr(&code[1], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr(&code[2], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 3u;
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 8u, &out),
              VM_EXPR_OK);
    CHECK_U64(out.type, VM_EXPR_BOOL);
    CHECK_U64(out.as.boolean, 0u);

    /* Stack/program/budget/effect error paths. */
    set_expr(&code[0], VM_EXPR_OP_ADD, 0u, 0, NULL);
    set_expr(&code[1], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 2u;
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 8u, &out),
              VM_EXPR_ERR_STACK);
    CHECK_U64(vm.error_pc, 0u);
    CHECK_U64(vm.steps, 0u);

    set_expr(&code[0], VM_EXPR_OP_LOAD, 1u, 0, NULL);
    program.local_count = 1u;
    program.count = 2u;
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 8u, &out),
              VM_EXPR_ERR_LOCAL);
    CHECK_U64(vm.error_pc, 0u);

    set_expr(&code[0], (uint32_t)99, 0u, 0, NULL);
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 8u, &out),
              VM_EXPR_ERR_PROGRAM);
    CHECK_U64(vm.error_pc, 0u);

    set_expr(&code[0], VM_EXPR_OP_INT, 0u, 1, NULL);
    set_expr(&code[1], VM_EXPR_OP_INT, 0u, 2, NULL);
    set_expr(&code[2], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 3u;
    program.local_count = 0u;
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 2u, &out),
              VM_EXPR_ERR_BUDGET);
    CHECK_U64(vm.error_pc, 2u);
    CHECK_U64(vm.steps, 2u);
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 0u, &out),
              VM_EXPR_ERR_BUDGET);
    CHECK_U64(vm.steps, 0u);
    CHECK_U64(vm.error_pc, 0u);

    set_expr(&code[0], VM_EXPR_OP_INT, 0u, 1, NULL);
    program.count = 1u;
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 5u, &out),
              VM_EXPR_ERR_PROGRAM);
    CHECK_U64(vm.error_pc, 1u);
    CHECK_U64(vm.steps, 1u);
    program.count = 0u;
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 5u, &out),
              VM_EXPR_ERR_PROGRAM);
    program.code = NULL;
    program.count = 1u;
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 5u, &out),
              VM_EXPR_ERR_PROGRAM);
    program.code = code;
    program.local_count = 40u;
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 5u, &out),
              VM_EXPR_ERR_PROGRAM);
    CHECK_U64(vm_expr_eval(NULL, &program, NULL, NULL, 5u, &out),
              VM_EXPR_ERR_ARGUMENT);

    set_expr(&code[0], VM_EXPR_OP_INT, 0u, 1, NULL);
    set_expr(&code[1], VM_EXPR_OP_EFFECT, 99u, 0, NULL);
    set_expr(&code[2], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 3u;
    program.local_count = 0u;
    fixture_init(&fixture, 1u);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 8u,
                           &out), VM_EXPR_ERR_EFFECT);
    CHECK_U64(vm.error_pc, 1u);
    CHECK_U64(vm.effect_calls, 0u);
    CHECK_U64(fixture.total_calls, 1u);
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 8u, &out),
              VM_EXPR_ERR_EFFECT);
    CHECK_U64(vm.error_pc, 1u);

    for (index = 0u; index < 32u; ++index)
        set_expr(&code[index], VM_EXPR_OP_INT, 0u, (int64_t)index, NULL);
    set_expr(&code[32], VM_EXPR_OP_INT, 0u, 99, NULL);
    set_expr(&code[33], VM_EXPR_OP_END, 0u, 0, NULL);
    program.code = code;
    program.count = 34u;
    program.local_count = 0u;
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 64u, &out),
              VM_EXPR_ERR_STACK);
    CHECK_U64(vm.error_pc, 32u);
    CHECK_U64(vm.steps, 32u);
}

static void case_expr_program_short_circuit(void)
{
    VmExprInsn code[10];
    VmExprProgram program;
    VmExprVm vm;
    VmExprValue out;
    EffectFixture fixture;

    current_case = "expr_program_short_circuit";
    ++cases_run;

    program.code = code;
    program.local_count = 0u;
    vm_expr_init(&vm);

    /* false AND RHS: the RHS write/random/error are never executed. */
    memset(code, 0, sizeof(code));
    set_expr(&code[0], VM_EXPR_OP_BOOL, 0u, 0, NULL);
    set_expr(&code[1], VM_EXPR_OP_AND, 6u, 0, NULL);
    set_expr(&code[2], VM_EXPR_OP_INT, 0u, 5, NULL);
    set_expr(&code[3], VM_EXPR_OP_WRITE, VM_EXPR_EFFECT_WRITE, 0, NULL);
    set_expr(&code[4], VM_EXPR_OP_EFFECT, VM_EXPR_EFFECT_RANDOM, 0, NULL);
    set_expr(&code[5], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr(&code[6], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 7u;
    fixture_init(&fixture, 12345u);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 64u,
                           &out), VM_EXPR_OK);
    CHECK_U64(out.type, VM_EXPR_BOOL);
    CHECK_U64(out.as.boolean, 0u);
    CHECK_U64(vm.steps, 3u);
    CHECK_U64(vm.effect_calls, 0u);
    CHECK_U64(fixture.total_calls, 0u);
    CHECK_U64(fixture.write_calls, 0u);
    CHECK_U64(fixture.random_calls, 0u);
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 64u, &out),
              VM_EXPR_OK);

    /* true AND RHS: both visible write and random happen exactly once. */
    set_expr(&code[0], VM_EXPR_OP_BOOL, 0u, 1, NULL);
    fixture_init(&fixture, 12345u);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 64u,
                           &out), VM_EXPR_OK);
    CHECK_U64(out.type, VM_EXPR_BOOL);
    CHECK_U64(out.as.boolean, 1u);
    CHECK_U64(vm.steps, 7u);
    CHECK_U64(vm.effect_calls, 2u);
    CHECK_U64(fixture.total_calls, 2u);
    CHECK_U64(fixture.write_calls, 1u);
    CHECK_U64(fixture.random_calls, 1u);
    CHECK_I64(fixture.writes[0], 5);

    /* true OR RHS: the RHS is skipped. false OR RHS: RHS runs once. */
    memset(code, 0, sizeof(code));
    set_expr(&code[0], VM_EXPR_OP_BOOL, 0u, 1, NULL);
    set_expr(&code[1], VM_EXPR_OP_OR, 6u, 0, NULL);
    set_expr(&code[2], VM_EXPR_OP_INT, 0u, 9, NULL);
    set_expr(&code[3], VM_EXPR_OP_WRITE, VM_EXPR_EFFECT_WRITE, 0, NULL);
    set_expr(&code[4], VM_EXPR_OP_EFFECT, VM_EXPR_EFFECT_RANDOM, 0, NULL);
    set_expr(&code[5], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr(&code[6], VM_EXPR_OP_END, 0u, 0, NULL);
    fixture_init(&fixture, 777u);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 64u,
                           &out), VM_EXPR_OK);
    CHECK_U64(out.as.boolean, 1u);
    CHECK_U64(vm.steps, 3u);
    CHECK_U64(vm.effect_calls, 0u);
    CHECK_U64(fixture.total_calls, 0u);
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 64u, &out),
              VM_EXPR_OK);
    set_expr(&code[0], VM_EXPR_OP_BOOL, 0u, 0, NULL);
    fixture_init(&fixture, 777u);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 64u,
                           &out), VM_EXPR_OK);
    CHECK_U64(out.as.boolean, 1u);
    CHECK_U64(vm.steps, 7u);
    CHECK_U64(vm.effect_calls, 2u);
    CHECK_U64(fixture.write_calls, 1u);
    CHECK_I64(fixture.writes[0], 9);
    CHECK_U64(fixture.random_calls, 1u);

    /* Clock/random are host replay inputs; skipped branch consumes zero. */
    memset(code, 0, sizeof(code));
    set_expr(&code[0], VM_EXPR_OP_BOOL, 0u, 1, NULL);
    set_expr(&code[1], VM_EXPR_OP_OR, 4u, 0, NULL);
    set_expr(&code[2], VM_EXPR_OP_EFFECT, VM_EXPR_EFFECT_CLOCK, 0, NULL);
    set_expr(&code[3], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr(&code[4], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 5u;
    fixture_init(&fixture, 1u);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 32u,
                           &out), VM_EXPR_OK);
    CHECK_U64(out.as.boolean, 1u);
    CHECK_U64(vm.steps, 3u);
    CHECK_U64(vm.effect_calls, 0u);
    CHECK_U64(fixture.clock_calls, 0u);
    CHECK_U64(fixture.clock_value, 100u);

    set_expr(&code[0], VM_EXPR_OP_BOOL, 0u, 0, NULL);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 32u,
                           &out), VM_EXPR_OK);
    CHECK_U64(out.as.boolean, 1u);
    CHECK_U64(vm.steps, 5u);
    CHECK_U64(vm.effect_calls, 1u);
    CHECK_U64(fixture.clock_calls, 1u);
    CHECK_U64(fixture.clock_value, 101u);

    set_expr(&code[0], VM_EXPR_OP_EFFECT, VM_EXPR_EFFECT_CLOCK, 0, NULL);
    set_expr(&code[1], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 2u;
    fixture_init(&fixture, 1u);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 8u,
                           &out), VM_EXPR_OK);
    CHECK_I64(out.as.integer, 100);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 8u,
                           &out), VM_EXPR_OK);
    CHECK_I64(out.as.integer, 101);
    fixture_init(&fixture, 1u);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 8u,
                           &out), VM_EXPR_OK);
    CHECK_I64(out.as.integer, 100);

    set_expr(&code[0], VM_EXPR_OP_EFFECT, VM_EXPR_EFFECT_RANDOM, 0, NULL);
    set_expr(&code[1], VM_EXPR_OP_END, 0u, 0, NULL);
    fixture_init(&fixture, 42u);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 8u,
                           &out), VM_EXPR_OK);
    {
        int64_t first_random = out.as.integer;
        CHECK(first_random > 0);
        fixture_init(&fixture, 42u);
        CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 8u,
                               &out), VM_EXPR_OK);
        CHECK_I64(out.as.integer, first_random);
        CHECK_U64(fixture.random_calls, 1u);
    }

    /* An unselected RHS cannot surface overflow or divide-by-zero errors. */
    memset(code, 0, sizeof(code));
    set_expr(&code[0], VM_EXPR_OP_BOOL, 0u, 0, NULL);
    set_expr(&code[1], VM_EXPR_OP_AND, 6u, 0, NULL);
    set_expr(&code[2], VM_EXPR_OP_INT, 0u, INT64_MAX, NULL);
    set_expr(&code[3], VM_EXPR_OP_INT, 0u, 1, NULL);
    set_expr(&code[4], VM_EXPR_OP_ADD, 0u, 0, NULL);
    set_expr(&code[5], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr(&code[6], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 7u;
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 32u, &out),
              VM_EXPR_OK);
    CHECK_U64(out.as.boolean, 0u);
    CHECK_U64(vm.steps, 3u);
    set_expr(&code[0], VM_EXPR_OP_BOOL, 0u, 1, NULL);
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 32u, &out),
              VM_EXPR_ERR_OVERFLOW);
    CHECK_U64(vm.error_pc, 4u);
    CHECK_U64(vm.steps, 4u);

    memset(code, 0, sizeof(code));
    set_expr(&code[0], VM_EXPR_OP_BOOL, 0u, 1, NULL);
    set_expr(&code[1], VM_EXPR_OP_OR, 6u, 0, NULL);
    set_expr(&code[2], VM_EXPR_OP_INT, 0u, 8, NULL);
    set_expr(&code[3], VM_EXPR_OP_INT, 0u, 0, NULL);
    set_expr(&code[4], VM_EXPR_OP_DIV, 0u, 0, NULL);
    set_expr(&code[5], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr(&code[6], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 7u;
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 32u, &out),
              VM_EXPR_OK);
    CHECK_U64(out.as.boolean, 1u);
    CHECK_U64(vm.steps, 3u);
    set_expr(&code[0], VM_EXPR_OP_BOOL, 0u, 0, NULL);
    CHECK_U64(vm_expr_eval(&vm, &program, NULL, NULL, 32u, &out),
              VM_EXPR_ERR_DIV_ZERO);
    CHECK_U64(vm.error_pc, 4u);
    CHECK_U64(vm.steps, 4u);

    /* A left-side error stops before the RHS effect callback. */
    memset(code, 0, sizeof(code));
    set_expr(&code[0], VM_EXPR_OP_INT, 0u, INT64_MAX, NULL);
    set_expr(&code[1], VM_EXPR_OP_INT, 0u, 1, NULL);
    set_expr(&code[2], VM_EXPR_OP_ADD, 0u, 0, NULL);
    set_expr(&code[3], VM_EXPR_OP_BOOL, 0u, 0, NULL);
    set_expr(&code[4], VM_EXPR_OP_AND, 9u, 0, NULL);
    set_expr(&code[5], VM_EXPR_OP_INT, 0u, 5, NULL);
    set_expr(&code[6], VM_EXPR_OP_WRITE, VM_EXPR_EFFECT_WRITE, 0, NULL);
    set_expr(&code[7], VM_EXPR_OP_EFFECT, VM_EXPR_EFFECT_RANDOM, 0, NULL);
    set_expr(&code[8], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr(&code[9], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 10u;
    fixture_init(&fixture, 5u);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 32u,
                           &out), VM_EXPR_ERR_OVERFLOW);
    CHECK_U64(vm.error_pc, 2u);
    CHECK_U64(vm.steps, 2u);
    CHECK_U64(vm.effect_calls, 0u);
    CHECK_U64(fixture.total_calls, 0u);

    /* Nested short-circuit skips an inner AND and its effects entirely. */
    memset(code, 0, sizeof(code));
    set_expr(&code[0], VM_EXPR_OP_BOOL, 0u, 0, NULL);
    set_expr(&code[1], VM_EXPR_OP_OR, 9u, 0, NULL);
    set_expr(&code[2], VM_EXPR_OP_BOOL, 0u, 0, NULL);
    set_expr(&code[3], VM_EXPR_OP_AND, 8u, 0, NULL);
    set_expr(&code[4], VM_EXPR_OP_INT, 0u, 5, NULL);
    set_expr(&code[5], VM_EXPR_OP_WRITE, VM_EXPR_EFFECT_WRITE, 0, NULL);
    set_expr(&code[6], VM_EXPR_OP_EFFECT, VM_EXPR_EFFECT_RANDOM, 0, NULL);
    set_expr(&code[7], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr(&code[8], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr(&code[9], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 10u;
    fixture_init(&fixture, 9u);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 32u,
                           &out), VM_EXPR_OK);
    CHECK_U64(out.as.boolean, 0u);
    CHECK_U64(vm.steps, 6u);
    CHECK_U64(vm.effect_calls, 0u);
    CHECK_U64(fixture.total_calls, 0u);

    /* A budget failure before the RHS also prevents its effects. */
    set_expr(&code[0], VM_EXPR_OP_BOOL, 0u, 1, NULL);
    set_expr(&code[1], VM_EXPR_OP_AND, 6u, 0, NULL);
    set_expr(&code[2], VM_EXPR_OP_INT, 0u, 5, NULL);
    set_expr(&code[3], VM_EXPR_OP_WRITE, VM_EXPR_EFFECT_WRITE, 0, NULL);
    set_expr(&code[4], VM_EXPR_OP_EFFECT, VM_EXPR_EFFECT_RANDOM, 0, NULL);
    set_expr(&code[5], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr(&code[6], VM_EXPR_OP_END, 0u, 0, NULL);
    program.count = 7u;
    fixture_init(&fixture, 3u);
    CHECK_U64(vm_expr_eval(&vm, &program, fixture_effect, &fixture, 2u,
                           &out), VM_EXPR_ERR_BUDGET);
    CHECK_U64(vm.error_pc, 2u);
    CHECK_U64(fixture.total_calls, 0u);
}

static void run_option_program(int64_t option, const int64_t *expected,
                               uint32_t expected_count)
{
    VmCtrlInsn code[37];
    VmCtrlLabel labels[2];
    VmCtrlProgram program;
    VmCtrlVm vm;
    VmCtrlStepOutput out;
    EffectFixture fixture;
    uint32_t index;
    enum VmCtrlState state;

    memset(code, 0, sizeof(code));
    labels[0].id = 2u;
    labels[0].target = 17u;
    labels[1].id = 3u;
    labels[1].target = 27u;

    set_ctrl(&code[0], VC_OP_DECLARE, 1u, 10);
    set_ctrl(&code[1], VC_OP_DECLARE, 2u, option);
    set_ctrl(&code[2], VC_OP_DECLARE, 3u, 0);
    set_ctrl(&code[3], VC_OP_DECLARE, 4u, 0);
    set_ctrl(&code[4], VC_OP_LOAD, 2u, 0);
    set_ctrl(&code[5], VC_OP_JUMP_IF_FALSE, 2u, 0);
    set_ctrl(&code[6], VC_OP_ENTER_SCOPE, 0u, 0);
    set_ctrl(&code[7], VC_OP_DECLARE, 1u, 101);
    set_ctrl(&code[8], VC_OP_LOAD, 1u, 0);
    set_ctrl(&code[9], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[10], VC_OP_POP, 0u, 0);
    set_ctrl(&code[11], VC_OP_PUSH_INT, 0u, 11);
    set_ctrl(&code[12], VC_OP_STORE, 3u, 0);
    set_ctrl(&code[13], VC_OP_LEAVE_SCOPE, 0u, 0);
    set_ctrl(&code[14], VC_OP_PUSH_INT, 0u, 1);
    set_ctrl(&code[15], VC_OP_STORE, 4u, 0);
    set_ctrl(&code[16], VC_OP_JUMP, 3u, 0);
    set_ctrl(&code[17], VC_OP_ENTER_SCOPE, 0u, 0);
    set_ctrl(&code[18], VC_OP_DECLARE, 1u, 202);
    set_ctrl(&code[19], VC_OP_LOAD, 1u, 0);
    set_ctrl(&code[20], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[21], VC_OP_POP, 0u, 0);
    set_ctrl(&code[22], VC_OP_PUSH_INT, 0u, 22);
    set_ctrl(&code[23], VC_OP_STORE, 3u, 0);
    set_ctrl(&code[24], VC_OP_LEAVE_SCOPE, 0u, 0);
    set_ctrl(&code[25], VC_OP_PUSH_INT, 0u, 2);
    set_ctrl(&code[26], VC_OP_STORE, 4u, 0);
    set_ctrl(&code[27], VC_OP_LOAD, 1u, 0);
    set_ctrl(&code[28], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[29], VC_OP_POP, 0u, 0);
    set_ctrl(&code[30], VC_OP_LOAD, 3u, 0);
    set_ctrl(&code[31], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[32], VC_OP_POP, 0u, 0);
    set_ctrl(&code[33], VC_OP_LOAD, 4u, 0);
    set_ctrl(&code[34], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[35], VC_OP_POP, 0u, 0);
    set_ctrl(&code[36], VC_OP_END, 0u, 0);

    program.code = code;
    program.count = 37u;
    program.labels = labels;
    program.label_count = 2u;

    fixture_init(&fixture, 1u);
    vm_ctrl_init(&vm, 1u, 1u, 1u, 8u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 64u,
                         &out);
    CHECK_U64(state, VC_DONE);
    CHECK_U64(out.state, VC_DONE);
    CHECK_U64(out.error, VC_OK);
    CHECK_U64(vm.state, VC_DONE);
    CHECK_U64(vm.error, VC_OK);
    CHECK_U64(vm.pc, 36u);
    CHECK_U64(vm.call_depth, 0u);
    CHECK_U64(vm.frame_count, 1u);
    CHECK_U64(vm.binding_count, 4u);
    CHECK_U64(vm.scope_depth, 0u);
    CHECK_U64(vm.native_steps, vm.logic_time);
    CHECK_U64(fixture.write_calls, expected_count);
    CHECK_U64(fixture.write_count, expected_count);
    CHECK_U64(fixture.random_calls, 0u);
    CHECK_U64(fixture.clock_calls, 0u);
    CHECK_U64(fixture.total_calls, expected_count);
    for (index = 0u; index < expected_count; ++index) {
        CHECK_I64(fixture.writes[index], expected[index]);
    }
}

static void case_control_option_merge_shadow(void)
{
    static const int64_t expected_a[4] = { 101, 10, 11, 1 };
    static const int64_t expected_b[4] = { 202, 10, 22, 2 };

    current_case = "control_option_merge_shadow";
    ++cases_run;
    run_option_program(1, expected_a, 4u);
    run_option_program(0, expected_b, 4u);
}

static void run_dynamic_case(int64_t target, int64_t expected_write)
{
    VmCtrlInsn code[11];
    VmCtrlLabel labels[3];
    VmCtrlProgram program;
    VmCtrlVm vm;
    VmCtrlStepOutput out;
    EffectFixture fixture;
    enum VmCtrlState state;

    memset(code, 0, sizeof(code));
    labels[0].id = 1u;
    labels[0].target = 3u;
    labels[1].id = 2u;
    labels[1].target = 7u;
    labels[2].id = 3u;
    labels[2].target = 10u;

    set_ctrl(&code[0], VC_OP_DECLARE, 1u, target);
    set_ctrl(&code[1], VC_OP_LOAD, 1u, 0);
    set_ctrl(&code[2], VC_OP_JUMP_DYNAMIC, 0u, 0);
    set_ctrl(&code[3], VC_OP_PUSH_INT, 0u, 111);
    set_ctrl(&code[4], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[5], VC_OP_POP, 0u, 0);
    set_ctrl(&code[6], VC_OP_JUMP, 3u, 0);
    set_ctrl(&code[7], VC_OP_PUSH_INT, 0u, 222);
    set_ctrl(&code[8], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[9], VC_OP_POP, 0u, 0);
    set_ctrl(&code[10], VC_OP_END, 0u, 0);

    program.code = code;
    program.count = 11u;
    program.labels = labels;
    program.label_count = 3u;
    fixture_init(&fixture, 1u);
    vm_ctrl_init(&vm, 1u, 1u, 1u, 8u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 32u,
                         &out);
    CHECK_U64(state, VC_DONE);
    CHECK_U64(vm.pc, 10u);
    CHECK_U64(fixture.write_count, 1u);
    CHECK_I64(fixture.writes[0], expected_write);
    CHECK_U64(fixture.random_calls, 0u);
    CHECK_U64(fixture.clock_calls, 0u);
    CHECK_U64(vm.native_steps, vm.logic_time);
}

static void case_control_dynamic_labels(void)
{
    VmCtrlInsn code[11];
    VmCtrlLabel labels[3];
    VmCtrlProgram program;
    VmCtrlVm vm;
    VmCtrlStepOutput out;
    EffectFixture fixture;
    enum VmCtrlState state;
    uint64_t native_before;
    uint64_t logic_before;
    uint32_t index;

    current_case = "control_dynamic_labels";
    ++cases_run;

    run_dynamic_case(1, 111);
    run_dynamic_case(2, 222);

    memset(code, 0, sizeof(code));
    labels[0].id = 1u;
    labels[0].target = 3u;
    labels[1].id = 2u;
    labels[1].target = 7u;
    labels[2].id = 3u;
    labels[2].target = 10u;
    set_ctrl(&code[0], VC_OP_DECLARE, 1u, 99);
    set_ctrl(&code[1], VC_OP_LOAD, 1u, 0);
    set_ctrl(&code[2], VC_OP_JUMP_DYNAMIC, 0u, 0);
    set_ctrl(&code[3], VC_OP_PUSH_INT, 0u, 111);
    set_ctrl(&code[4], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[5], VC_OP_POP, 0u, 0);
    set_ctrl(&code[6], VC_OP_JUMP, 3u, 0);
    set_ctrl(&code[7], VC_OP_PUSH_INT, 0u, 222);
    set_ctrl(&code[8], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[9], VC_OP_POP, 0u, 0);
    set_ctrl(&code[10], VC_OP_END, 0u, 0);
    program.code = code;
    program.count = 11u;
    program.labels = labels;
    program.label_count = 3u;

    fixture_init(&fixture, 1u);
    vm_ctrl_init(&vm, 1u, 1u, 1u, 8u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 32u,
                         &out);
    CHECK_U64(state, VC_FAULT);
    CHECK_U64(out.state, VC_FAULT);
    CHECK_U64(out.error, VC_ERR_UNKNOWN_LABEL);
    CHECK_U64(out.pc, 2u);
    CHECK_U64(out.steps_taken, 2u);
    CHECK_U64(out.effects, 0u);
    CHECK_U64(vm.error_pc, 2u);
    CHECK_U64(vm.pc, 2u);
    CHECK_U64(vm.native_steps, 2u);
    CHECK_U64(vm.logic_time, 2u);
    CHECK_U64(fixture.total_calls, 0u);
    CHECK(strcmp(vm_ctrl_state_name(vm.state), "VC_FAULT") == 0);
    CHECK(strcmp(vm_ctrl_error_name(vm.error),
                 "VC_ERR_UNKNOWN_LABEL") == 0);

    native_before = vm.native_steps;
    logic_before = vm.logic_time;
    for (index = 0u; index < 3u; ++index) {
        state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 32u,
                             &out);
        CHECK_U64(state, VC_FAULT);
        CHECK_U64(out.steps_taken, 0u);
        CHECK_U64(out.effects, 0u);
        CHECK_U64(vm.pc, 2u);
        CHECK_U64(vm.native_steps, native_before);
        CHECK_U64(vm.logic_time, logic_before);
        CHECK_U64(fixture.total_calls, 0u);
    }
    CHECK_U64(vm_ctrl_on_input(&vm, 1u, 1u, 1u), 0u);
    CHECK_U64(vm_ctrl_resume(&vm), 0u);
    CHECK_U64(vm.state, VC_FAULT);

    set_ctrl(&code[0], VC_OP_DECLARE, 1u, -1);
    vm_ctrl_init(&vm, 1u, 1u, 1u, 8u);
    fixture_init(&fixture, 1u);
    CHECK_U64(vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 32u,
                           &out), VC_FAULT);
    CHECK_U64(vm.error, VC_ERR_UNKNOWN_LABEL);
    CHECK_U64(vm.pc, 2u);
}

static void case_control_loop_input(void)
{
    VmCtrlInsn code[19];
    VmCtrlLabel labels[2];
    VmCtrlProgram program;
    VmCtrlVm vm;
    VmCtrlStepOutput out;
    EffectFixture fixture;
    enum VmCtrlState state;
    uint32_t index;
    uint32_t iteration;
    uint64_t native_before;
    uint64_t logic_before;
    uint64_t effect_before;

    current_case = "control_loop_input";
    ++cases_run;

    memset(code, 0, sizeof(code));
    labels[0].id = 1u;
    labels[0].target = 2u;
    labels[1].id = 2u;
    labels[1].target = 18u;

    set_ctrl(&code[0], VC_OP_DECLARE, 1u, 64);
    set_ctrl(&code[1], VC_OP_DECLARE, 2u, 0);
    set_ctrl(&code[2], VC_OP_LOAD, 1u, 0);
    set_ctrl(&code[3], VC_OP_PUSH_INT, 0u, 0);
    set_ctrl(&code[4], VC_OP_COMPARE, VC_CMP_GT, 0);
    set_ctrl(&code[5], VC_OP_JUMP_IF_FALSE, 2u, 0);
    set_ctrl(&code[6], VC_OP_WAIT_INPUT, 1u, 0);
    set_ctrl(&code[7], VC_OP_LOAD, 1u, 0);
    set_ctrl(&code[8], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[9], VC_OP_POP, 0u, 0);
    set_ctrl(&code[10], VC_OP_PUSH_INT, 0u, 0);
    set_ctrl(&code[11], VC_OP_EFFECT, VC_EFFECT_RANDOM, 0);
    set_ctrl(&code[12], VC_OP_POP, 0u, 0);
    set_ctrl(&code[13], VC_OP_LOAD, 1u, 0);
    set_ctrl(&code[14], VC_OP_PUSH_INT, 0u, 1);
    set_ctrl(&code[15], VC_OP_SUB, 0u, 0);
    set_ctrl(&code[16], VC_OP_STORE, 1u, 0);
    set_ctrl(&code[17], VC_OP_JUMP, 1u, 0);
    set_ctrl(&code[18], VC_OP_END, 0u, 0);

    program.code = code;
    program.count = 19u;
    program.labels = labels;
    program.label_count = 2u;

    fixture_init(&fixture, 2024u);
    vm_ctrl_init(&vm, 7u, 9u, 1u, 8u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 64u,
                         &out);
    CHECK_U64(state, VC_WAIT_INPUT);
    CHECK_U64(out.state, VC_WAIT_INPUT);
    CHECK_U64(out.pc, 6u);
    CHECK_U64(out.steps_taken, 7u);
    CHECK_U64(out.effects, 0u);
    CHECK_U64(out.budget_exhausted, 0u);
    CHECK_U64(vm.pc, 6u);
    CHECK_U64(vm.native_steps, 7u);
    CHECK_U64(vm.logic_time, 7u);
    CHECK_U64(vm.wait_mask, 1u);
    CHECK_U64(fixture.total_calls, 0u);
    CHECK_U64(fixture.clock_calls, 0u);
    CHECK_U64(fixture.clock_value, 100u);

    native_before = vm.native_steps;
    logic_before = vm.logic_time;
    effect_before = vm.effect_calls;
    for (index = 0u; index < 4u; ++index) {
        state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 64u,
                             &out);
        CHECK_U64(state, VC_WAIT_INPUT);
        CHECK_U64(out.steps_taken, 0u);
        CHECK_U64(out.effects, 0u);
        CHECK_U64(vm.pc, 6u);
        CHECK_U64(vm.native_steps, native_before);
        CHECK_U64(vm.logic_time, logic_before);
        CHECK_U64(vm.effect_calls, effect_before);
        CHECK_U64(fixture.total_calls, 0u);
    }

    CHECK_U64(vm_ctrl_on_input(&vm, 8u, 9u, 1u), 0u);
    CHECK_U64(vm_ctrl_on_input(&vm, 7u, 10u, 1u), 0u);
    CHECK_U64(vm_ctrl_on_input(&vm, 7u, 9u, 2u), 0u);
    CHECK_U64(vm_ctrl_on_input(&vm, 7u, 9u, 0u), 0u);
    CHECK_U64(vm_ctrl_on_input(&vm, 0u, 9u, 1u), 0u);
    CHECK_U64(vm.state, VC_WAIT_INPUT);
    CHECK_U64(vm.pc, 6u);
    CHECK_U64(vm.native_steps, native_before);
    CHECK_U64(vm.logic_time, logic_before);
    CHECK_U64(fixture.total_calls, 0u);

    CHECK_U64(vm_ctrl_on_input(&vm, 7u, 9u, 1u), 1u);
    CHECK_U64(vm.state, VC_RUNNING);
    CHECK_U64(vm.pc, 7u);
    CHECK_U64(vm.wait_mask, 0u);
    CHECK_U64(vm.last_input_mask, 1u);
    CHECK_U64(vm.native_steps, native_before);
    CHECK_U64(vm.logic_time, logic_before);
    CHECK_U64(vm_ctrl_on_input(&vm, 7u, 9u, 1u), 0u);

    /* A short step budget stops mid-iteration without losing state. */
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 3u, &out);
    CHECK_U64(state, VC_RUNNING);
    CHECK_U64(out.state, VC_RUNNING);
    CHECK_U64(out.pc, 10u);
    CHECK_U64(out.steps_taken, 3u);
    CHECK_U64(out.effects, 1u);
    CHECK_U64(out.budget_exhausted, 1u);
    CHECK_U64(vm.pc, 10u);
    CHECK_U64(vm.native_steps, 10u);
    CHECK_U64(vm.logic_time, 10u);
    CHECK_U64(fixture.write_count, 1u);
    CHECK_I64(fixture.writes[0], 64);
    CHECK_U64(fixture.random_calls, 0u);
    CHECK_U64(fixture.clock_calls, 0u);

    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 64u,
                         &out);
    CHECK_U64(state, VC_WAIT_INPUT);
    CHECK_U64(out.pc, 6u);
    CHECK_U64(out.steps_taken, 13u);
    CHECK_U64(out.effects, 1u);
    CHECK_U64(out.budget_exhausted, 0u);
    CHECK_U64(vm.native_steps, 23u);
    CHECK_U64(vm.logic_time, 23u);
    CHECK_U64(fixture.write_count, 1u);
    CHECK_U64(fixture.random_calls, 1u);
    CHECK_U64(fixture.clock_calls, 0u);

    for (iteration = 2u; iteration <= 64u; ++iteration) {
        CHECK_U64(vm.state, VC_WAIT_INPUT);
        CHECK_U64(vm_ctrl_on_input(&vm, 7u, 9u, 1u), 1u);
        CHECK_U64(vm.pc, 7u);
        state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 64u,
                             &out);
        CHECK_U64(out.steps_taken, 16u);
        CHECK_U64(out.effects, 2u);
        CHECK_U64(out.budget_exhausted, 0u);
        if (iteration < 64u) {
            CHECK_U64(state, VC_WAIT_INPUT);
            CHECK_U64(vm.pc, 6u);
        } else {
            CHECK_U64(state, VC_DONE);
            CHECK_U64(vm.pc, 18u);
        }
    }
    CHECK_U64(vm.state, VC_DONE);
    CHECK_U64(vm.call_depth, 0u);
    CHECK_U64(vm.frame_count, 1u);
    CHECK_U64(vm.native_steps, 1031u);
    CHECK_U64(vm.logic_time, 1031u);
    CHECK_U64(vm.effect_calls, 128u);
    CHECK_U64(fixture.write_count, 64u);
    CHECK_U64(fixture.random_calls, 64u);
    CHECK_U64(fixture.clock_calls, 0u);
    CHECK_U64(fixture.total_calls, 128u);
    CHECK_U64(fixture.clock_value, 100u);
    for (index = 0u; index < 64u; ++index) {
        CHECK_I64(fixture.writes[index], (int64_t)(64u - index));
    }

    native_before = vm.native_steps;
    logic_before = vm.logic_time;
    effect_before = vm.effect_calls;
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 64u,
                         &out);
    CHECK_U64(state, VC_DONE);
    CHECK_U64(out.steps_taken, 0u);
    CHECK_U64(vm.native_steps, native_before);
    CHECK_U64(vm.logic_time, logic_before);
    CHECK_U64(vm.effect_calls, effect_before);
}

static void case_control_calls_recursion_suspend(void)
{
    VmCtrlInsn code[31];
    VmCtrlLabel labels[2];
    VmCtrlProgram program;
    VmCtrlVm vm;
    VmCtrlStepOutput out;
    EffectFixture fixture;
    enum VmCtrlState state;
    uint32_t index;
    uint64_t native_before;
    uint64_t logic_before;
    uint64_t effect_before;

    current_case = "control_nested_calls";
    ++cases_run;

    memset(code, 0, sizeof(code));
    labels[0].id = 1u;
    labels[0].target = 6u;
    labels[1].id = 2u;
    labels[1].target = 21u;
    set_ctrl(&code[0], VC_OP_PUSH_INT, 0u, 9);
    set_ctrl(&code[1], VC_OP_CALL, 1u, 1);
    set_ctrl(&code[2], VC_OP_PUSH_INT, 0u, 77);
    set_ctrl(&code[3], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[4], VC_OP_POP, 0u, 0);
    set_ctrl(&code[5], VC_OP_END, 0u, 0);
    set_ctrl(&code[6], VC_OP_ENTER_SCOPE, 0u, 0);
    set_ctrl(&code[7], VC_OP_DECLARE, 1u, 100);
    set_ctrl(&code[8], VC_OP_LOAD_ARG, 0u, 0);
    set_ctrl(&code[9], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[10], VC_OP_POP, 0u, 0);
    set_ctrl(&code[11], VC_OP_PUSH_INT, 0u, 55);
    set_ctrl(&code[12], VC_OP_CALL, 2u, 1);
    set_ctrl(&code[13], VC_OP_LOAD, 1u, 0);
    set_ctrl(&code[14], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[15], VC_OP_POP, 0u, 0);
    set_ctrl(&code[16], VC_OP_PUSH_INT, 0u, 88);
    set_ctrl(&code[17], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[18], VC_OP_POP, 0u, 0);
    set_ctrl(&code[19], VC_OP_LEAVE_SCOPE, 0u, 0);
    set_ctrl(&code[20], VC_OP_RETURN, 0u, 0);
    set_ctrl(&code[21], VC_OP_ENTER_SCOPE, 0u, 0);
    set_ctrl(&code[22], VC_OP_DECLARE, 1u, 200);
    set_ctrl(&code[23], VC_OP_LOAD_ARG, 0u, 0);
    set_ctrl(&code[24], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[25], VC_OP_POP, 0u, 0);
    set_ctrl(&code[26], VC_OP_LOAD, 1u, 0);
    set_ctrl(&code[27], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[28], VC_OP_POP, 0u, 0);
    set_ctrl(&code[29], VC_OP_LEAVE_SCOPE, 0u, 0);
    set_ctrl(&code[30], VC_OP_RETURN, 0u, 0);
    program.code = code;
    program.count = 31u;
    program.labels = labels;
    program.label_count = 2u;

    fixture_init(&fixture, 1u);
    vm_ctrl_init(&vm, 1u, 1u, 1u, 4u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 64u,
                         &out);
    CHECK_U64(state, VC_DONE);
    CHECK_U64(vm.pc, 5u);
    CHECK_U64(vm.call_depth, 0u);
    CHECK_U64(vm.max_call_depth, 2u);
    CHECK_U64(vm.frame_count, 1u);
    CHECK_U64(vm.binding_count, 0u);
    CHECK_U64(vm.scope_depth, 0u);
    CHECK_U64(vm.native_steps, vm.logic_time);
    CHECK_U64(fixture.write_count, 6u);
    CHECK_U64(fixture.total_calls, 6u);
    {
        static const int64_t expected[6] = { 9, 55, 200, 100, 88, 77 };
        for (index = 0u; index < 6u; ++index)
            CHECK_I64(fixture.writes[index], expected[index]);
    }

    current_case = "control_recursion_limit";
    ++cases_run;

    /* Recursion success at the exact configured limit (4 nested calls). */
    memset(code, 0, sizeof(code));
    memset(labels, 0, sizeof(labels));
    labels[0].id = 1u;
    labels[0].target = 6u;
    labels[1].id = 2u;
    labels[1].target = 13u;
    set_ctrl(&code[0], VC_OP_PUSH_INT, 0u, 3);
    set_ctrl(&code[1], VC_OP_CALL, 1u, 1);
    set_ctrl(&code[2], VC_OP_PUSH_INT, 0u, 999);
    set_ctrl(&code[3], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[4], VC_OP_POP, 0u, 0);
    set_ctrl(&code[5], VC_OP_END, 0u, 0);
    set_ctrl(&code[6], VC_OP_ENTER_SCOPE, 0u, 0);
    set_ctrl(&code[7], VC_OP_LOAD_ARG, 0u, 0);
    set_ctrl(&code[8], VC_OP_PUSH_INT, 0u, 0);
    set_ctrl(&code[9], VC_OP_COMPARE, VC_CMP_EQ, 0);
    set_ctrl(&code[10], VC_OP_JUMP_IF_FALSE, 2u, 0);
    set_ctrl(&code[11], VC_OP_LEAVE_SCOPE, 0u, 0);
    set_ctrl(&code[12], VC_OP_RETURN, 0u, 0);
    set_ctrl(&code[13], VC_OP_LOAD_ARG, 0u, 0);
    set_ctrl(&code[14], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[15], VC_OP_POP, 0u, 0);
    set_ctrl(&code[16], VC_OP_LOAD_ARG, 0u, 0);
    set_ctrl(&code[17], VC_OP_PUSH_INT, 0u, 1);
    set_ctrl(&code[18], VC_OP_SUB, 0u, 0);
    set_ctrl(&code[19], VC_OP_CALL, 1u, 1);
    set_ctrl(&code[20], VC_OP_LEAVE_SCOPE, 0u, 0);
    set_ctrl(&code[21], VC_OP_RETURN, 0u, 0);
    program.code = code;
    program.count = 22u;
    program.labels = labels;
    program.label_count = 2u;

    fixture_init(&fixture, 1u);
    vm_ctrl_init(&vm, 1u, 1u, 1u, 4u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 128u,
                         &out);
    CHECK_U64(state, VC_DONE);
    CHECK_U64(vm.pc, 5u);
    CHECK_U64(vm.call_depth, 0u);
    CHECK_U64(vm.max_call_depth, 4u);
    CHECK_U64(vm.frame_count, 1u);
    CHECK_U64(vm.binding_count, 0u);
    CHECK_U64(vm.scope_depth, 0u);
    CHECK_U64(fixture.write_count, 4u);
    CHECK_I64(fixture.writes[0], 3);
    CHECK_I64(fixture.writes[1], 2);
    CHECK_I64(fixture.writes[2], 1);
    CHECK_I64(fixture.writes[3], 999);

    /* One lower limit faults safely at the attempted fifth call. */
    fixture_init(&fixture, 1u);
    vm_ctrl_init(&vm, 1u, 1u, 1u, 3u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 128u,
                         &out);
    CHECK_U64(state, VC_FAULT);
    CHECK_U64(out.error, VC_ERR_RECURSION_LIMIT);
    CHECK_U64(vm.error, VC_ERR_RECURSION_LIMIT);
    CHECK_U64(vm.error_pc, 19u);
    CHECK_U64(vm.pc, 19u);
    CHECK_U64(vm.call_depth, 3u);
    CHECK_U64(vm.max_call_depth, 3u);
    CHECK_U64(vm.frame_count, 4u);
    CHECK_U64(vm.recursion_limit, 3u);
    CHECK_U64(fixture.write_count, 3u);
    CHECK_I64(fixture.writes[0], 3);
    CHECK_I64(fixture.writes[1], 2);
    CHECK_I64(fixture.writes[2], 1);
    native_before = vm.native_steps;
    logic_before = vm.logic_time;
    for (index = 0u; index < 3u; ++index) {
        state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 128u,
                             &out);
        CHECK_U64(state, VC_FAULT);
        CHECK_U64(out.steps_taken, 0u);
        CHECK_U64(out.effects, 0u);
        CHECK_U64(vm.native_steps, native_before);
        CHECK_U64(vm.logic_time, logic_before);
        CHECK_U64(fixture.write_count, 3u);
    }

    current_case = "control_suspend_resume_stack";
    ++cases_run;

    memset(code, 0, sizeof(code));
    memset(labels, 0, sizeof(labels));
    labels[0].id = 1u;
    labels[0].target = 6u;
    set_ctrl(&code[0], VC_OP_PUSH_INT, 0u, 42);
    set_ctrl(&code[1], VC_OP_CALL, 1u, 1);
    set_ctrl(&code[2], VC_OP_PUSH_INT, 0u, 77);
    set_ctrl(&code[3], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[4], VC_OP_POP, 0u, 0);
    set_ctrl(&code[5], VC_OP_END, 0u, 0);
    set_ctrl(&code[6], VC_OP_ENTER_SCOPE, 0u, 0);
    set_ctrl(&code[7], VC_OP_DECLARE, 1u, 500);
    set_ctrl(&code[8], VC_OP_LOAD_ARG, 0u, 0);
    set_ctrl(&code[9], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[10], VC_OP_POP, 0u, 0);
    set_ctrl(&code[11], VC_OP_SUSPEND, 9u, 0);
    set_ctrl(&code[12], VC_OP_LOAD, 1u, 0);
    set_ctrl(&code[13], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&code[14], VC_OP_POP, 0u, 0);
    set_ctrl(&code[15], VC_OP_LEAVE_SCOPE, 0u, 0);
    set_ctrl(&code[16], VC_OP_RETURN, 0u, 0);
    program.code = code;
    program.count = 17u;
    program.labels = labels;
    program.label_count = 1u;

    fixture_init(&fixture, 1u);
    vm_ctrl_init(&vm, 1u, 1u, 1u, 4u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 64u,
                         &out);
    CHECK_U64(state, VC_SUSPENDED);
    CHECK_U64(out.state, VC_SUSPENDED);
    CHECK_U64(out.pc, 11u);
    CHECK_U64(out.steps_taken, 8u);
    CHECK_U64(vm.pc, 11u);
    CHECK_U64(vm.suspend_id, 9u);
    CHECK_U64(vm.call_depth, 1u);
    CHECK_U64(vm.frame_count, 2u);
    CHECK_U64(vm.binding_count, 1u);
    CHECK_U64(vm.scope_depth, 1u);
    CHECK_U64(vm.native_steps, 8u);
    CHECK_U64(vm.logic_time, 8u);
    CHECK_U64(fixture.write_count, 1u);
    CHECK_I64(fixture.writes[0], 42);

    native_before = vm.native_steps;
    logic_before = vm.logic_time;
    effect_before = vm.effect_calls;
    for (index = 0u; index < 5u; ++index) {
        state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 64u,
                             &out);
        CHECK_U64(state, VC_SUSPENDED);
        CHECK_U64(out.steps_taken, 0u);
        CHECK_U64(out.effects, 0u);
        CHECK_U64(vm.pc, 11u);
        CHECK_U64(vm.native_steps, native_before);
        CHECK_U64(vm.logic_time, logic_before);
        CHECK_U64(vm.effect_calls, effect_before);
        CHECK_U64(fixture.write_count, 1u);
    }
    CHECK_U64(vm_ctrl_on_input(&vm, 1u, 1u, 1u), 0u);
    CHECK_U64(vm.state, VC_SUSPENDED);
    CHECK_U64(vm_ctrl_resume(&vm), 1u);
    CHECK_U64(vm.state, VC_RUNNING);
    CHECK_U64(vm.pc, 12u);
    CHECK_U64(vm.suspend_id, 0u);
    CHECK_U64(vm.native_steps, native_before);
    CHECK_U64(vm.logic_time, logic_before);
    CHECK_U64(vm_ctrl_resume(&vm), 0u);

    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 64u,
                         &out);
    CHECK_U64(state, VC_DONE);
    CHECK_U64(out.steps_taken, 9u);
    CHECK_U64(vm.pc, 5u);
    CHECK_U64(vm.call_depth, 0u);
    CHECK_U64(vm.max_call_depth, 1u);
    CHECK_U64(vm.frame_count, 1u);
    CHECK_U64(vm.binding_count, 0u);
    CHECK_U64(vm.scope_depth, 0u);
    CHECK_U64(vm.native_steps, 17u);
    CHECK_U64(vm.logic_time, 17u);
    CHECK_U64(fixture.write_count, 3u);
    CHECK_I64(fixture.writes[0], 42);
    CHECK_I64(fixture.writes[1], 500);
    CHECK_I64(fixture.writes[2], 77);
}

static void expect_control_fault(const VmCtrlProgram *program,
                                 VmCtrlEffectFn effect, void *context,
                                 enum VmCtrlError expected_error,
                                 uint32_t expected_pc)
{
    VmCtrlVm vm;
    VmCtrlStepOutput out;
    enum VmCtrlState state;

    vm_ctrl_init(&vm, 1u, 1u, 1u, 8u);
    state = vm_ctrl_step(&vm, program, effect, context, 32u, &out);
    CHECK_U64(state, VC_FAULT);
    CHECK_U64(out.state, VC_FAULT);
    CHECK_U64(out.error, expected_error);
    CHECK_U64(vm.error, expected_error);
    CHECK_U64(vm.pc, expected_pc);
    CHECK_U64(vm.error_pc, expected_pc);
}

static void case_control_errors_and_boundaries(void)
{
    VmCtrlInsn code[5];
    VmCtrlLabel labels[2];
    VmCtrlProgram program;
    VmCtrlVm vm;
    VmCtrlStepOutput out;
    EffectFixture fixture;
    enum VmCtrlState state;
    uint64_t native_before;

    current_case = "control_errors_and_boundaries";
    ++cases_run;

    vm_ctrl_init(NULL, 1u, 1u, 1u, 0u);
    CHECK_U64(vm_ctrl_step(NULL, NULL, NULL, NULL, 1u, &out), VC_FAULT);
    CHECK_U64(out.error, VC_ERR_ARGUMENT);
    CHECK_U64(vm_ctrl_on_input(NULL, 1u, 1u, 1u), 0u);
    CHECK_U64(vm_ctrl_resume(NULL), 0u);
    CHECK(strcmp(vm_ctrl_state_name((enum VmCtrlState)99),
                 "VC_UNKNOWN") == 0);
    CHECK(strcmp(vm_ctrl_error_name((enum VmCtrlError)99),
                 "VC_ERR_UNKNOWN_STATE") == 0);

    memset(code, 0, sizeof(code));
    memset(labels, 0, sizeof(labels));
    set_ctrl(&code[0], VC_OP_NOP, 0u, 0);
    set_ctrl(&code[1], VC_OP_END, 0u, 0);
    program.code = code;
    program.count = 2u;
    program.labels = NULL;
    program.label_count = 0u;

    /* Default limit and clamp, zero budget, and pinned program identity. */
    vm_ctrl_init(&vm, 1u, 1u, 1u, 0u);
    CHECK_U64(vm.recursion_limit,
              (uint64_t)VM_CTRL_DEFAULT_RECURSION_LIMIT);
    vm_ctrl_init(&vm, 1u, 1u, 1u, 99u);
    CHECK_U64(vm.recursion_limit, (uint64_t)VM_CTRL_MAX_RECURSION_LIMIT);

    fixture_init(&fixture, 1u);
    vm_ctrl_init(&vm, 1u, 1u, 1u, 8u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 0u, &out);
    CHECK_U64(state, VC_READY);
    CHECK_U64(out.steps_taken, 0u);
    CHECK_U64(out.budget_exhausted, 1u);
    CHECK_U64(vm.pc, 0u);
    CHECK_U64(vm.native_steps, 0u);
    CHECK_U64(vm.logic_time, 0u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 1u, &out);
    CHECK_U64(state, VC_RUNNING);
    CHECK_U64(out.steps_taken, 1u);
    CHECK_U64(out.budget_exhausted, 1u);
    CHECK_U64(vm.pc, 1u);
    {
        VmCtrlProgram other = program;
        state = vm_ctrl_step(&vm, &other, fixture_effect, &fixture, 8u,
                             &out);
        CHECK_U64(state, VC_FAULT);
        CHECK_U64(out.error, VC_ERR_ARGUMENT);
        CHECK_U64(vm.pc, 1u);
        CHECK_U64(vm.native_steps, 1u);
    }

    vm_ctrl_init(&vm, 1u, 1u, 1u, 8u);
    state = vm_ctrl_step(&vm, NULL, fixture_effect, &fixture, 8u, &out);
    CHECK_U64(state, VC_FAULT);
    CHECK_U64(out.error, VC_ERR_ARGUMENT);
    vm_ctrl_init(&vm, 0u, 1u, 1u, 8u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 8u, &out);
    CHECK_U64(state, VC_FAULT);
    CHECK_U64(out.error, VC_ERR_ARGUMENT);

    /* Program validation failures. */
    {
        VmCtrlProgram bad = program;
        bad.count = 0u;
        expect_control_fault(&bad, fixture_effect, &fixture,
                             VC_ERR_PROGRAM, 0u);
        bad.code = NULL;
        bad.count = 2u;
        expect_control_fault(&bad, fixture_effect, &fixture,
                             VC_ERR_PROGRAM, 0u);
    }
    labels[0].id = 1u;
    labels[0].target = 0u;
    labels[1].id = 1u;
    labels[1].target = 0u;
    program.count = 1u;
    set_ctrl(&code[0], VC_OP_END, 0u, 0);
    program.labels = labels;
    program.label_count = 2u;
    expect_control_fault(&program, fixture_effect, &fixture,
                         VC_ERR_LABEL, 0u);
    labels[1].id = 2u;
    labels[1].target = 1u;
    expect_control_fault(&program, fixture_effect, &fixture,
                         VC_ERR_LABEL, 0u);

    /* Stack/local/scope/opcode/compare/call operand failures. */
    program.labels = NULL;
    program.label_count = 0u;
    program.count = 2u;
    set_ctrl(&code[0], VC_OP_POP, 0u, 0);
    set_ctrl(&code[1], VC_OP_END, 0u, 0);
    expect_control_fault(&program, fixture_effect, &fixture,
                         VC_ERR_STACK, 0u);
    set_ctrl(&code[0], VC_OP_LOAD, 7u, 0);
    expect_control_fault(&program, fixture_effect, &fixture,
                         VC_ERR_LOCAL, 0u);
    set_ctrl(&code[0], VC_OP_LEAVE_SCOPE, 0u, 0);
    expect_control_fault(&program, fixture_effect, &fixture,
                         VC_ERR_SCOPE, 0u);
    set_ctrl(&code[0], (uint32_t)99, 0u, 0);
    expect_control_fault(&program, fixture_effect, &fixture,
                         VC_ERR_PROGRAM, 0u);
    program.count = 4u;
    set_ctrl(&code[0], VC_OP_PUSH_INT, 0u, 1);
    set_ctrl(&code[1], VC_OP_PUSH_INT, 0u, 2);
    set_ctrl(&code[2], VC_OP_COMPARE, 99u, 0);
    set_ctrl(&code[3], VC_OP_END, 0u, 0);
    expect_control_fault(&program, fixture_effect, &fixture,
                         VC_ERR_PROGRAM, 2u);
    set_ctrl(&code[0], VC_OP_CALL, 1u, 2);
    program.count = 2u;
    set_ctrl(&code[1], VC_OP_END, 0u, 0);
    expect_control_fault(&program, fixture_effect, &fixture,
                         VC_ERR_PROGRAM, 0u);

    /* Arithmetic overflow and controlled effect failures. */
    program.count = 4u;
    set_ctrl(&code[0], VC_OP_PUSH_INT, 0u, INT64_MAX);
    set_ctrl(&code[1], VC_OP_PUSH_INT, 0u, 1);
    set_ctrl(&code[2], VC_OP_ADD, 0u, 0);
    set_ctrl(&code[3], VC_OP_END, 0u, 0);
    expect_control_fault(&program, fixture_effect, &fixture,
                         VC_ERR_OVERFLOW, 2u);
    program.count = 3u;
    set_ctrl(&code[0], VC_OP_PUSH_INT, 0u, 1);
    set_ctrl(&code[1], VC_OP_EFFECT, VC_EFFECT_RANDOM, 0);
    set_ctrl(&code[2], VC_OP_END, 0u, 0);
    fixture_init(&fixture, 1u);
    expect_control_fault(&program, NULL, &fixture, VC_ERR_EFFECT, 1u);
    set_ctrl(&code[1], VC_OP_EFFECT, 99u, 0);
    fixture_init(&fixture, 1u);
    expect_control_fault(&program, fixture_effect, &fixture,
                         VC_ERR_EFFECT, 1u);
    CHECK_U64(fixture.total_calls, 1u);

    /* WAIT_INPUT operand 0 selects the configured default mask. */
    program.count = 2u;
    set_ctrl(&code[0], VC_OP_WAIT_INPUT, 0u, 0);
    set_ctrl(&code[1], VC_OP_END, 0u, 0);
    fixture_init(&fixture, 1u);
    vm_ctrl_init(&vm, 3u, 4u, 5u, 8u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 8u, &out);
    CHECK_U64(state, VC_WAIT_INPUT);
    CHECK_U64(vm.pc, 0u);
    CHECK_U64(vm.wait_mask, 5u);
    CHECK_U64(vm.native_steps, 1u);
    CHECK_U64(vm.logic_time, 1u);
    CHECK_U64(vm_ctrl_on_input(&vm, 3u, 4u, 1u), 0u);
    CHECK_U64(vm_ctrl_on_input(&vm, 3u, 4u, 5u), 1u);
    CHECK_U64(vm.pc, 1u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 8u, &out);
    CHECK_U64(state, VC_DONE);
    CHECK_U64(vm.pc, 1u);
    CHECK_U64(vm.native_steps, 2u);
    CHECK_U64(vm.logic_time, 2u);

    /* A malformed PC is reported without touching counters. */
    vm_ctrl_init(&vm, 1u, 1u, 1u, 8u);
    fixture_init(&fixture, 1u);
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 8u, &out);
    CHECK_U64(state, VC_WAIT_INPUT);
    CHECK_U64(vm_ctrl_on_input(&vm, 1u, 1u, 1u), 1u);
    vm.pc = 2u;
    native_before = vm.native_steps;
    state = vm_ctrl_step(&vm, &program, fixture_effect, &fixture, 8u, &out);
    CHECK_U64(state, VC_FAULT);
    CHECK_U64(out.error, VC_ERR_PC);
    CHECK_U64(vm.pc, 2u);
    CHECK_U64(vm.native_steps, native_before);
}

typedef struct IntegrationContext {
    EffectFixture fixture;
    VmExprVm expr_vm;
    const VmExprProgram *expr_program;
    enum VmExprStatus last_expr_status;
} IntegrationContext;

static int integration_effect(void *context, uint32_t effect_id,
                              int64_t argument, int64_t *out_value)
{
    IntegrationContext *integration = (IntegrationContext *)context;
    VmExprValue value;

    if (integration == NULL || out_value == NULL)
        return 1;
    if (effect_id == 50u) {
        integration->last_expr_status =
            vm_expr_eval(&integration->expr_vm,
                         integration->expr_program,
                         fixture_effect, &integration->fixture,
                         64u, &value);
        if (integration->last_expr_status != VM_EXPR_OK)
            return 1;
        *out_value = vm_expr_is_truthy(&value) ? 1 : 0;
        return 0;
    }
    return fixture_effect(&integration->fixture, effect_id,
                          argument, out_value);
}

static void run_integration(int truthy)
{
    VmExprInsn expr_code[7];
    VmExprProgram expr_program;
    VmCtrlInsn ctrl_code[11];
    VmCtrlLabel labels[2];
    VmCtrlProgram ctrl_program;
    IntegrationContext integration;
    VmCtrlVm vm;
    VmCtrlStepOutput out;
    enum VmCtrlState state;

    memset(expr_code, 0, sizeof(expr_code));
    set_expr(&expr_code[0], VM_EXPR_OP_BOOL, 0u, truthy ? 1 : 0, NULL);
    set_expr(&expr_code[1], VM_EXPR_OP_AND, 6u, 0, NULL);
    set_expr(&expr_code[2], VM_EXPR_OP_INT, 0u, 333, NULL);
    set_expr(&expr_code[3], VM_EXPR_OP_WRITE, VM_EXPR_EFFECT_WRITE, 0, NULL);
    set_expr(&expr_code[4], VM_EXPR_OP_EFFECT, VM_EXPR_EFFECT_RANDOM, 0, NULL);
    set_expr(&expr_code[5], VM_EXPR_OP_TO_BOOL, 0u, 0, NULL);
    set_expr(&expr_code[6], VM_EXPR_OP_END, 0u, 0, NULL);
    expr_program.code = expr_code;
    expr_program.count = 7u;
    expr_program.local_count = 0u;

    memset(ctrl_code, 0, sizeof(ctrl_code));
    labels[0].id = 2u;
    labels[0].target = 7u;
    labels[1].id = 3u;
    labels[1].target = 10u;
    set_ctrl(&ctrl_code[0], VC_OP_PUSH_INT, 0u, 0);
    set_ctrl(&ctrl_code[1], VC_OP_EFFECT, 50u, 0);
    set_ctrl(&ctrl_code[2], VC_OP_JUMP_IF_FALSE, 2u, 0);
    set_ctrl(&ctrl_code[3], VC_OP_PUSH_INT, 0u, 111);
    set_ctrl(&ctrl_code[4], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&ctrl_code[5], VC_OP_POP, 0u, 0);
    set_ctrl(&ctrl_code[6], VC_OP_JUMP, 3u, 0);
    set_ctrl(&ctrl_code[7], VC_OP_PUSH_INT, 0u, 222);
    set_ctrl(&ctrl_code[8], VC_OP_EFFECT, VC_EFFECT_WRITE, 0);
    set_ctrl(&ctrl_code[9], VC_OP_POP, 0u, 0);
    set_ctrl(&ctrl_code[10], VC_OP_END, 0u, 0);
    ctrl_program.code = ctrl_code;
    ctrl_program.count = 11u;
    ctrl_program.labels = labels;
    ctrl_program.label_count = 2u;

    memset(&integration, 0, sizeof(integration));
    fixture_init(&integration.fixture, 99u);
    vm_expr_init(&integration.expr_vm);
    integration.expr_program = &expr_program;
    integration.last_expr_status = VM_EXPR_ERR_PROGRAM;

    vm_ctrl_init(&vm, 1u, 1u, 1u, 8u);
    state = vm_ctrl_step(&vm, &ctrl_program, integration_effect,
                         &integration, 64u, &out);
    CHECK_U64(state, VC_DONE);
    CHECK_U64(integration.last_expr_status, VM_EXPR_OK);
    CHECK_U64(vm.pc, 10u);
    if (truthy != 0) {
        CHECK_U64(integration.fixture.write_count, 2u);
        CHECK_I64(integration.fixture.writes[0], 333);
        CHECK_I64(integration.fixture.writes[1], 111);
        CHECK_U64(integration.fixture.random_calls, 1u);
        CHECK_U64(integration.fixture.total_calls, 3u);
    } else {
        CHECK_U64(integration.fixture.write_count, 1u);
        CHECK_I64(integration.fixture.writes[0], 222);
        CHECK_U64(integration.fixture.random_calls, 0u);
        CHECK_U64(integration.fixture.total_calls, 1u);
    }
    CHECK_U64(integration.fixture.clock_calls, 0u);
}

static void case_integration(void)
{
    current_case = "combined_expr_control";
    ++cases_run;
    run_integration(0);
    run_integration(1);
}

int main(void)
{
    vm_expr_init(NULL);
    CHECK_U64(vm_expr_set_local(NULL, 0u, NULL), VM_EXPR_ERR_ARGUMENT);
    CHECK(strcmp(vm_expr_status_name(VM_EXPR_OK), "VM_EXPR_OK") == 0);
    CHECK(strcmp(vm_expr_type_name(VM_EXPR_NULL), "VM_EXPR_NULL") == 0);
    vm_ctrl_init(NULL, 0u, 0u, 0u, 0u);
    CHECK_U64(vm_ctrl_step(NULL, NULL, NULL, NULL, 0u, NULL), VC_FAULT);
    CHECK(strcmp(vm_ctrl_state_name(VC_READY), "VC_READY") == 0);
    CHECK(strcmp(vm_ctrl_error_name(VC_OK), "VC_OK") == 0);

    case_expr_values_and_errors();
    case_expr_program_short_circuit();
    case_control_option_merge_shadow();
    case_control_dynamic_labels();
    case_control_loop_input();
    case_control_calls_recursion_suspend();
    case_control_errors_and_boundaries();
    case_integration();

    if (failures != 0u) {
        printf("RESULT FAIL cases=%u assertions=%u failures=%u\n",
               cases_run, assertions, failures);
        return 1;
    }
    printf("SCRIPT_VM_EXT_FIXTURE PASS cases=%u assertions=%u failures=0\n",
           cases_run, assertions);
    return 0;
}
