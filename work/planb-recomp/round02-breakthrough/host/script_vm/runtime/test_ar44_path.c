#include "ar44_path.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Unit tests for the pure 0x00438820 literal-vs-expression dispatcher.
 * No guest process, generated startup_lifted.c, CRT table or worker hook is
 * used here: the first-byte CRT classification result is supplied explicitly.
 */

#define GUARD 16

typedef struct GuardedOutput {
    uint8_t before[GUARD];
    uint8_t out[AR44_PATH_OUTPUT_CAP];
    uint8_t after[GUARD];
} GuardedOutput;

static unsigned g_checks;

static void fail(const char *label, const char *detail)
{
    fprintf(stderr, "FAIL: %s: %s\n", label, detail);
    exit(1);
}

static void check_case(int condition, const char *label, const char *detail)
{
    ++g_checks;
    if (!condition)
        fail(label, detail);
}

static void fill_bytes(uint8_t *p, size_t n, uint8_t value)
{
    size_t i;
    for (i = 0u; i < n; ++i)
        p[i] = value;
}

static int all_bytes(const uint8_t *p, size_t n, uint8_t value)
{
    size_t i;
    for (i = 0u; i < n; ++i) {
        if (p[i] != value)
            return 0;
    }
    return 1;
}

static int bytes_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    size_t i;
    for (i = 0u; i < n; ++i) {
        if (a[i] != b[i])
            return 0;
    }
    return 1;
}

static void guarded_init(GuardedOutput *g)
{
    fill_bytes(&g->before[0], sizeof(*g), 0xA5u);
}

static int guarded_untouched(const GuardedOutput *g)
{
    return all_bytes(&g->before[0], sizeof(*g), 0xA5u);
}

static void expect_expression(const uint8_t *src, size_t cap,
                              int crt_first_classified, size_t expected_len,
                              const char *label)
{
    GuardedOutput g;
    Ar44PathDecision d;

    guarded_init(&g);
    d = ar44_path_dispatch(src, cap, crt_first_classified, g.out);
    check_case(d.kind == AR44_PATH_EXPRESSION, label,
               "expected expression kind");
    check_case(d.reason == AR44_PATH_REASON_OK, label,
               "expected OK reason for expression");
    check_case(d.length == expected_len, label,
               "expression length mismatch");
    check_case(guarded_untouched(&g), label,
               "expression must not write output or guards");
}

static void expect_literal_copy(const uint8_t *src, size_t cap,
                                int crt_first_classified, size_t expected_len,
                                const char *label)
{
    GuardedOutput g;
    Ar44PathDecision d;
    size_t copy_len = expected_len + 1u;

    check_case(copy_len <= (size_t)AR44_PATH_OUTPUT_CAP, label,
               "test literal exceeds output capacity");
    guarded_init(&g);
    d = ar44_path_dispatch(src, cap, crt_first_classified, g.out);
    check_case(d.kind == AR44_PATH_PURE_LITERAL, label,
               "expected pure literal kind");
    check_case(d.reason == AR44_PATH_REASON_OK, label,
               "expected OK reason for literal");
    check_case(d.length == expected_len, label, "literal length mismatch");
    check_case(all_bytes(&g.before[0], GUARD, 0xA5u), label,
               "literal wrote prefix guard");
    check_case(all_bytes(&g.after[0], GUARD, 0xA5u), label,
               "literal wrote suffix guard");
    check_case(bytes_equal(g.out, src, copy_len), label,
               "literal bytes or terminating NUL mismatch");
    if (copy_len < (size_t)AR44_PATH_OUTPUT_CAP) {
        check_case(all_bytes(g.out + copy_len,
                             (size_t)AR44_PATH_OUTPUT_CAP - copy_len, 0xA5u),
                   label, "literal wrote beyond NUL or padded output");
    }
}

static void expect_invalid(const uint8_t *src, size_t cap,
                           int crt_first_classified, Ar44PathReason reason,
                           const char *label)
{
    GuardedOutput g;
    Ar44PathDecision d;

    guarded_init(&g);
    d = ar44_path_dispatch(src, cap, crt_first_classified, g.out);
    check_case(d.kind == AR44_PATH_INVALID, label,
               "expected invalid kind");
    check_case(d.reason == reason, label, "invalid reason mismatch");
    check_case(guarded_untouched(&g), label,
               "invalid call must not write output or guards");
}

static void expect_expression_no_output(const uint8_t *src, size_t cap,
                                        int crt_first_classified,
                                        size_t expected_len, const char *label)
{
    Ar44PathDecision d = ar44_path_dispatch(src, cap, crt_first_classified,
                                            NULL);
    check_case(d.kind == AR44_PATH_EXPRESSION, label,
               "NULL-output expression kind mismatch");
    check_case(d.reason == AR44_PATH_REASON_OK, label,
               "NULL-output expression reason mismatch");
    check_case(d.length == expected_len, label,
               "NULL-output expression length mismatch");
}

static void expect_literal_no_output(const uint8_t *src, size_t cap,
                                     int crt_first_classified,
                                     size_t expected_len, const char *label)
{
    Ar44PathDecision d = ar44_path_dispatch(src, cap, crt_first_classified,
                                            NULL);
    check_case(d.kind == AR44_PATH_PURE_LITERAL, label,
               "NULL-output literal kind mismatch");
    check_case(d.reason == AR44_PATH_REASON_OK, label,
               "NULL-output literal reason mismatch");
    check_case(d.length == expected_len, label,
               "NULL-output literal length mismatch");
}

static void test_single_and_crt_rules(void)
{
    static const char *const expression_singles[] = {
        "$", "#", "(", "+", "-",
        "$path", "#hash", "(a)", "+1", "-1", "-(x)"
    };
    static const char *const near_miss_singles[] = {
        ")", "*", "/", ".", "@", "!", "%", "&", "=", "a$b", "x#y",
        "a(b", "a+b", "a-b", " )"
    };
    static const uint8_t raw_high[] = { 0x81u, 0x40u, 0xFFu, 0x00u };
    static const uint8_t empty[] = { 0x00u };
    size_t i;

    for (i = 0u; i < sizeof(expression_singles) / sizeof(expression_singles[0]);
         ++i) {
        const char *s = expression_singles[i];
        expect_expression((const uint8_t *)s, strlen(s) + 1u, 0,
                          strlen(s), "single special prefix");
    }
    for (i = 0u; i < sizeof(near_miss_singles) / sizeof(near_miss_singles[0]);
         ++i) {
        const char *s = near_miss_singles[i];
        expect_literal_copy((const uint8_t *)s, strlen(s) + 1u, 0,
                            strlen(s), "special near miss");
    }

    /* Explicit CRT classification result is authoritative for src[0]. */
    expect_expression((const uint8_t *)"plain", 6u, 1, 5u,
                      "explicit CRT classified letter");
    expect_expression((const uint8_t *)"9", 2u, 1, 1u,
                      "explicit CRT classified digit");
    expect_literal_copy((const uint8_t *)"9", 2u, 0, 1u,
                        "explicit CRT unclassified digit");
    expect_literal_copy((const uint8_t *)"plain", 6u, 0, 5u,
                        "explicit CRT unclassified letter");
    expect_expression(empty, sizeof(empty), 1, 0u,
                      "explicit CRT classification wins before empty check");
    expect_literal_copy(empty, sizeof(empty), 0, 0u,
                        "empty string is pure literal with NUL copy");

    expect_literal_copy(raw_high, sizeof(raw_high), 0, 3u,
                        "high bytes copy literally unchanged");
    expect_expression(raw_high, sizeof(raw_high), 1, 3u,
                      "high byte explicitly classified as expression");
}

static void test_special_prefixes(void)
{
    static const char *const positives[] = {
        "Message(", "Message(x)", "Message(1,2)",
        "Conquest(", "Conquest(abc)",
        "Array(", "Array(0)", "Array()",
        "AssocArray(", "AssocArray(k,v)",
        "VariableValue(", "VariableValue($x)",
        "LockVideo(", "LockVideo(1)"
    };
    static const char *const near_misses[] = {
        "message(", "MESSAGE(", "Message", "Messag(", "Mesage(",
        "Message[", "Message (", "xMessage(",
        "conquest(", "CONQUEST(", "Conquest", "Conquest[", "Conquestt(",
        "Conquest (", "xConquest(",
        "array(", "ARRAY(", "Array", "Arra(", "Array[", "Array (",
        "Arrayy(", "xArray(",
        "assocArray(", "assocarray(", "Assocarray(", "AssocArray",
        "AsocArray(", "AssocAray(", "AssocArray[", "AssocArray (",
        "AssocArra(", "xAssocArray(",
        "VariableValue", "VariableValu(", "VariableValue[",
        "VariableValue (", "VariableValuue(", "variableValue(",
        "VARIABLEVALUE(", "xVariableValue(",
        "LockVideo", "LockVide(", "LockVideo[", "LockVideo (",
        "LockViedo(", "lockVideo(", "LOCKVIDEO(", "xLockVideo("
    };
    size_t i;

    for (i = 0u; i < sizeof(positives) / sizeof(positives[0]); ++i) {
        const char *s = positives[i];
        expect_expression((const uint8_t *)s, strlen(s) + 1u, 0,
                          strlen(s), "exact expression prefix");
    }
    for (i = 0u; i < sizeof(near_misses) / sizeof(near_misses[0]); ++i) {
        const char *s = near_misses[i];
        expect_literal_copy((const uint8_t *)s, strlen(s) + 1u, 0,
                            strlen(s), "expression prefix near miss");
    }
}

static void test_bounds_and_nul(void)
{
    static const uint8_t unterminated_prefix[] = {
        'A', 'r', 'r', 'a', 'y', '('
    };
    static const uint8_t terminated_prefix[] = {
        'A', 'r', 'r', 'a', 'y', '(', 0x00u
    };
    static const uint8_t terminated_with_tail[] = {
        'A', 'r', 'r', 'a', 'y', '(', 0x00u, 'x', 0x00u
    };
    static const uint8_t unterminated_digit[] = { '9', 'x' };
    static const uint8_t embedded_nul[] = {
        'M', 'e', 's', 's', 'a', 'g', 'e', 0x00u, '(', 0x00u
    };
    static const uint8_t embedded_nul_array[] = {
        'A', 'r', 'r', 'a', 'y', 0x00u, '(', 0x00u
    };
    static const uint8_t empty[] = { 0x00u };

    expect_invalid(NULL, 1u, 0, AR44_PATH_REASON_NULL_SOURCE,
                   "NULL source");
    expect_invalid(empty, 0u, 0, AR44_PATH_REASON_ZERO_CAPACITY,
                   "zero source capacity");
    expect_invalid(unterminated_prefix, sizeof(unterminated_prefix), 0,
                   AR44_PATH_REASON_UNTERMINATED,
                   "prefix without NUL in capacity");
    expect_invalid(unterminated_digit, sizeof(unterminated_digit), 1,
                   AR44_PATH_REASON_UNTERMINATED,
                   "classified first byte still requires NUL");
    expect_invalid(unterminated_prefix, sizeof(unterminated_prefix) - 1u, 0,
                   AR44_PATH_REASON_UNTERMINATED,
                   "capacity one byte too short for NUL");

    expect_expression(terminated_prefix, sizeof(terminated_prefix), 0, 6u,
                      "prefix accepted with capacity ending at NUL");
    expect_expression(terminated_with_tail, sizeof(terminated_with_tail), 0, 6u,
                      "bytes after NUL ignored");
    expect_expression((const uint8_t *)"Array(", 7u, 0, 6u,
                      "minimum capacity includes terminator");

    expect_literal_copy(embedded_nul, sizeof(embedded_nul), 0, 7u,
                        "embedded NUL ends source before '(' suffix");
    expect_literal_copy(embedded_nul_array, sizeof(embedded_nul_array), 0, 5u,
                        "embedded NUL prevents Array( prefix match");
}

static void test_literal_output_limits(void)
{
    uint8_t max_fit[AR44_PATH_OUTPUT_CAP];
    uint8_t oversize[AR44_PATH_OUTPUT_CAP + 1u];
    uint8_t long_literal[200];
    uint8_t long_expression[200];
    GuardedOutput g;
    Ar44PathDecision d;

    fill_bytes(max_fit, (size_t)AR44_PATH_LITERAL_MAX, (uint8_t)'a');
    max_fit[AR44_PATH_LITERAL_MAX] = 0x00u;
    expect_literal_copy(max_fit, sizeof(max_fit), 0,
                        (size_t)AR44_PATH_LITERAL_MAX,
                        "127 chars plus NUL exactly fills 128");

    fill_bytes(oversize, (size_t)AR44_PATH_LITERAL_MAX + 1u, (uint8_t)'a');
    oversize[(size_t)AR44_PATH_LITERAL_MAX + 1u] = 0x00u;
    expect_invalid(oversize, sizeof(oversize), 0, AR44_PATH_REASON_OVERSIZE,
                   "128 chars plus NUL is oversize and not truncated");

    fill_bytes(long_literal, 150u, (uint8_t)'b');
    long_literal[150] = 0x00u;
    expect_invalid(long_literal, sizeof(long_literal), 0,
                   AR44_PATH_REASON_OVERSIZE,
                   "long literal with output rejected");
    expect_literal_no_output(long_literal, sizeof(long_literal), 0, 150u,
                             "long literal without output skips copy");

    memcpy(long_expression, "Array(", 6u);
    fill_bytes(long_expression + 6u, 150u, (uint8_t)'x');
    long_expression[156] = 0x00u;
    expect_expression(long_expression, 157u, 0, 156u,
                      "long expression is not limited by 128-byte output");

    /* Expression and invalid paths leave the full 128-byte buffer untouched. */
    guarded_init(&g);
    d = ar44_path_dispatch((const uint8_t *)"Array(", 7u, 0, g.out);
    check_case(d.kind == AR44_PATH_EXPRESSION && guarded_untouched(&g),
               "expression output untouched", "buffer changed");
    guarded_init(&g);
    d = ar44_path_dispatch(oversize, sizeof(oversize), 0, g.out);
    check_case(d.kind == AR44_PATH_INVALID && guarded_untouched(&g),
               "oversize output untouched", "buffer changed");
}

static void test_overlap_rejection(void)
{
    uint8_t buf[256];
    uint8_t before[256];
    Ar44PathDecision d;

    fill_bytes(buf, sizeof(buf), 0xCCu);
    memcpy(buf, "echo", 5u); /* includes NUL */
    memcpy(before, buf, sizeof(buf));

    d = ar44_path_dispatch(buf, 5u, 0, buf);
    check_case(d.kind == AR44_PATH_INVALID &&
               d.reason == AR44_PATH_REASON_OVERLAP,
               "self overlap", "not rejected");
    check_case(bytes_equal(buf, before, sizeof(buf)),
               "self overlap unchanged", "buffer modified");

    d = ar44_path_dispatch(buf, 5u, 0, buf + 1u);
    check_case(d.kind == AR44_PATH_INVALID &&
               d.reason == AR44_PATH_REASON_OVERLAP,
               "forward overlap", "not rejected");
    check_case(bytes_equal(buf, before, sizeof(buf)),
               "forward overlap unchanged", "buffer modified");

    fill_bytes(buf, sizeof(buf), 0xCCu);
    memcpy(buf + 4u, "echo", 5u);
    memcpy(before, buf, sizeof(buf));
    d = ar44_path_dispatch(buf + 4u, 5u, 0, buf);
    check_case(d.kind == AR44_PATH_INVALID &&
               d.reason == AR44_PATH_REASON_OVERLAP,
               "backward overlap", "not rejected");
    check_case(bytes_equal(buf, before, sizeof(buf)),
               "backward overlap unchanged", "buffer modified");

    /* Adjacent ranges are disjoint: source [0,5), output write [5,10). */
    fill_bytes(buf, sizeof(buf), 0x5Au);
    memcpy(buf, "echo", 5u);
    d = ar44_path_dispatch(buf, 5u, 0, buf + 5u);
    check_case(d.kind == AR44_PATH_PURE_LITERAL &&
               d.reason == AR44_PATH_REASON_OK &&
               d.length == 4u,
               "adjacent non-overlap", "unexpected decision");
    check_case(bytes_equal(buf + 5u, (const uint8_t *)"echo", 5u),
               "adjacent copy", "copied bytes wrong");
    check_case(all_bytes(buf + 10u, sizeof(buf) - 10u, 0x5Au),
               "adjacent copy length", "wrote beyond NUL");
    check_case(bytes_equal(buf, (const uint8_t *)"echo", 5u),
               "adjacent source intact", "source changed");
}

static void test_null_output_paths(void)
{
    static const uint8_t special[] = { '#', 'p', 'a', 't', 'h', 0x00u };
    static const uint8_t literal[] = { 'p', 'l', 'a', 'i', 'n', 0x00u };

    expect_expression_no_output(special, sizeof(special), 0, 5u,
                                "expression with NULL output");
    expect_literal_no_output(literal, sizeof(literal), 0, 5u,
                             "literal with NULL output");
    expect_literal_no_output((const uint8_t *)"", 1u, 0, 0u,
                             "empty literal with NULL output");
}

int main(void)
{
    test_single_and_crt_rules();
    test_special_prefixes();
    test_bounds_and_nul();
    test_literal_output_limits();
    test_overlap_rejection();
    test_null_output_paths();
    printf("ar44_path: %u checks passed\n", g_checks);
    return 0;
}
