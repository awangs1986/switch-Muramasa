#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "ar44_expr.h"

#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TVARS 24
#define THCACHE 8
#define TARRAYS 16

typedef struct TestVar {
    char name[T39_FE_NAME_CAP];
    T39FeValue value;
    int present;
} TestVar;

typedef struct TestArray {
    char path[256];
    uint32_t count;
    T39FeValue value;
    int has_value;
} TestArray;

typedef struct TestHost {
    TestVar vars[TVARS];
    unsigned var_count;

    TestVar hcache[THCACHE];
    unsigned hcache_count;
    int hcache_enabled;

    TestArray arrays[TARRAYS];
    unsigned array_count;

    int fail_find;
    int fail_read_bool;
    int fail_set_num;
    int fail_set_str;
    int fail_copy;

    int no_find;
    int no_set_num;
    int no_set_str;
    int no_copy;
    int no_read_bool;
    int no_cache_get;
    int no_cache_put;
    int no_array_count;
    int no_array_get;

    unsigned find_calls;
    unsigned read_bool_calls;
    unsigned set_num_calls;
    unsigned set_str_calls;
    unsigned copy_calls;
    unsigned cache_get_calls;
    unsigned cache_put_calls;
    unsigned array_count_calls;
    unsigned array_get_calls;
    unsigned writes;
} TestHost;

static unsigned g_checks;

static void check(int cond, const char *msg)
{
    ++g_checks;
    if (!cond) {
        fprintf(stderr, "FAIL[%u]: %s\n", g_checks, msg);
        exit(1);
    }
}

static void copy_name(char *dst, size_t cap, const char *src)
{
    size_t len = strlen(src);
    check(len < cap, "test name fits");
    memcpy(dst, src, len + 1u);
}

static TestVar *th_find_var_ptr(TestHost *h, const char *name)
{
    unsigned i;
    for (i = 0u; i < h->var_count; ++i) {
        if (h->vars[i].present && strcmp(h->vars[i].name, name) == 0)
            return &h->vars[i];
    }
    return NULL;
}

static TestVar *th_ensure_var(TestHost *h, const char *name)
{
    TestVar *v = th_find_var_ptr(h, name);
    if (v != NULL)
        return v;
    check(h->var_count < (unsigned)TVARS, "test var table room");
    if (h->var_count >= (unsigned)TVARS)
        return NULL;
    v = &h->vars[h->var_count++];
    memset(v, 0, sizeof(*v));
    copy_name(v->name, sizeof(v->name), name);
    v->present = 1;
    t39_fe_value_init(&v->value);
    return v;
}

static void th_set_num(TestHost *h, const char *name, double number)
{
    TestVar *v = th_ensure_var(h, name);
    if (v != NULL)
        t39_fe_value_number(&v->value, number);
}

static void th_set_bool(TestHost *h, const char *name, int boolean)
{
    TestVar *v = th_ensure_var(h, name);
    if (v != NULL)
        t39_fe_value_bool(&v->value, boolean);
}

static void th_set_str(TestHost *h, const char *name, const char *text)
{
    TestVar *v = th_ensure_var(h, name);
    if (v != NULL) {
        check(t39_fe_value_string(&v->value, text, strlen(text)) == 1,
              "test string var fits");
    }
}

static TestArray *th_find_array(TestHost *h, const char *path)
{
    unsigned i;
    for (i = 0u; i < h->array_count; ++i) {
        if (strcmp(h->arrays[i].path, path) == 0)
            return &h->arrays[i];
    }
    return NULL;
}

static TestArray *th_ensure_array(TestHost *h, const char *path)
{
    TestArray *slot = th_find_array(h, path);
    if (slot != NULL)
        return slot;
    check(h->array_count < (unsigned)TARRAYS, "test array room");
    if (h->array_count >= (unsigned)TARRAYS)
        return NULL;
    slot = &h->arrays[h->array_count++];
    memset(slot, 0, sizeof(*slot));
    copy_name(slot->path, sizeof(slot->path), path);
    t39_fe_value_init(&slot->value);
    return slot;
}

static void th_set_array_count(TestHost *h, const char *path, uint32_t count)
{
    TestArray *slot = th_ensure_array(h, path);
    if (slot != NULL)
        slot->count = count;
}

static void th_set_array_num(TestHost *h, const char *path, double number)
{
    TestArray *slot = th_ensure_array(h, path);
    if (slot != NULL) {
        slot->has_value = 1;
        t39_fe_value_number(&slot->value, number);
    }
}

static void th_set_array_str(TestHost *h, const char *path, const char *text)
{
    TestArray *slot = th_ensure_array(h, path);
    if (slot != NULL) {
        slot->has_value = 1;
        check(t39_fe_value_string(&slot->value, text, strlen(text)) == 1,
              "test array string fits");
    }
}

static void th_preload_cache(TestHost *h, const char *name,
                             const T39FeValue *value)
{
    TestVar *v;
    check(h->hcache_count < (unsigned)THCACHE, "test hcache room");
    if (h->hcache_count >= (unsigned)THCACHE)
        return;
    v = &h->hcache[h->hcache_count++];
    memset(v, 0, sizeof(*v));
    copy_name(v->name, sizeof(v->name), name);
    v->present = 1;
    v->value = *value;
}

static int th_find_var(void *ctx, const char *name, T39FeValue *out)
{
    TestHost *h = (TestHost *)ctx;
    TestVar *v;
    ++h->find_calls;
    if (h->fail_find)
        return T39_FE_LOOKUP_ERROR;
    v = th_find_var_ptr(h, name);
    if (v == NULL)
        return T39_FE_LOOKUP_MISSING;
    *out = v->value;
    return T39_FE_LOOKUP_FOUND;
}

static int th_set_num_cb(void *ctx, const char *name, double value)
{
    TestHost *h = (TestHost *)ctx;
    TestVar *v;
    ++h->set_num_calls;
    if (h->fail_set_num)
        return 0;
    v = th_ensure_var(h, name);
    if (v == NULL)
        return 0;
    t39_fe_value_number(&v->value, value);
    ++h->writes;
    h->hcache_count = 0u;
    return 1;
}

static int th_set_str_cb(void *ctx, const char *name, const char *value,
                         size_t len)
{
    TestHost *h = (TestHost *)ctx;
    TestVar *v;
    ++h->set_str_calls;
    if (h->fail_set_str || len >= (size_t)T39_FE_STRING_CAP)
        return 0;
    v = th_ensure_var(h, name);
    if (v == NULL || !t39_fe_value_string(&v->value, value, len))
        return 0;
    ++h->writes;
    h->hcache_count = 0u;
    return 1;
}

static int th_copy_var_cb(void *ctx, const char *dst_name,
                          const char *src_name)
{
    TestHost *h = (TestHost *)ctx;
    TestVar *src;
    TestVar *dst;
    ++h->copy_calls;
    if (h->fail_copy)
        return 0;
    src = th_find_var_ptr(h, src_name);
    if (src == NULL)
        return 0;
    dst = th_ensure_var(h, dst_name);
    if (dst == NULL)
        return 0;
    dst->value = src->value;
    ++h->writes;
    h->hcache_count = 0u;
    return 1;
}

static int th_read_bool(void *ctx, const char *name, int *out_truth)
{
    TestHost *h = (TestHost *)ctx;
    TestVar *v;
    ++h->read_bool_calls;
    if (h->fail_read_bool)
        return 0;
    v = th_find_var_ptr(h, name);
    if (v == NULL)
        *out_truth = 0;
    else
        *out_truth = t39_fe_value_truthy(&v->value);
    return 1;
}

static TestVar *th_find_cache(TestHost *h, const char *name)
{
    unsigned i;
    for (i = 0u; i < h->hcache_count; ++i) {
        if (h->hcache[i].present && strcmp(h->hcache[i].name, name) == 0)
            return &h->hcache[i];
    }
    return NULL;
}

static int th_cache_get(void *ctx, const char *name, T39FeValue *out)
{
    TestHost *h = (TestHost *)ctx;
    TestVar *v;
    ++h->cache_get_calls;
    if (!h->hcache_enabled)
        return 0;
    v = th_find_cache(h, name);
    if (v == NULL)
        return 0;
    *out = v->value;
    return 1;
}

static void th_cache_put(void *ctx, const char *name,
                         const T39FeValue *value)
{
    TestHost *h = (TestHost *)ctx;
    TestVar *v;
    ++h->cache_put_calls;
    if (!h->hcache_enabled)
        return;
    v = th_find_cache(h, name);
    if (v == NULL) {
        if (h->hcache_count >= (unsigned)THCACHE)
            return;
        v = &h->hcache[h->hcache_count++];
        memset(v, 0, sizeof(*v));
        copy_name(v->name, sizeof(v->name), name);
        v->present = 1;
    }
    v->value = *value;
}

static int th_array_count_cb(void *ctx, const char *path, uint32_t *out_len)
{
    TestHost *h = (TestHost *)ctx;
    TestArray *slot;
    ++h->array_count_calls;
    slot = th_find_array(h, path);
    if (slot == NULL)
        return 0;
    *out_len = slot->count;
    return 1;
}

static int th_array_get_cb(void *ctx, const char *path, T39FeValue *out)
{
    TestHost *h = (TestHost *)ctx;
    TestArray *slot;
    ++h->array_get_calls;
    slot = th_find_array(h, path);
    if (slot == NULL || !slot->has_value)
        return T39_FE_LOOKUP_MISSING;
    *out = slot->value;
    return T39_FE_LOOKUP_FOUND;
}

static void th_init(TestHost *h)
{
    memset(h, 0, sizeof(*h));
}

static void th_reset_counts(TestHost *h)
{
    h->find_calls = 0u;
    h->read_bool_calls = 0u;
    h->set_num_calls = 0u;
    h->set_str_calls = 0u;
    h->copy_calls = 0u;
    h->cache_get_calls = 0u;
    h->cache_put_calls = 0u;
    h->array_count_calls = 0u;
    h->array_get_calls = 0u;
    h->writes = 0u;
}

static void th_bind(TestHost *h, T39FeHost *host, uint32_t cache_limit)
{
    memset(host, 0, sizeof(*host));
    host->ctx = h;
    if (!h->no_find)
        host->find_var = th_find_var;
    if (!h->no_set_num)
        host->set_num = th_set_num_cb;
    if (!h->no_set_str)
        host->set_str = th_set_str_cb;
    if (!h->no_copy)
        host->copy_var = th_copy_var_cb;
    if (!h->no_read_bool)
        host->read_bool = th_read_bool;
    if (!h->no_cache_get)
        host->cache_get = th_cache_get;
    if (!h->no_cache_put)
        host->cache_put = th_cache_put;
    if (!h->no_array_count)
        host->array_count = th_array_count_cb;
    if (!h->no_array_get)
        host->array_get = th_array_get_cb;
    host->cache_limit = cache_limit;
}

static void check_no_calls(const TestHost *h, const char *label)
{
    check(h->find_calls == 0u && h->read_bool_calls == 0u &&
          h->set_num_calls == 0u && h->set_str_calls == 0u &&
          h->copy_calls == 0u && h->cache_get_calls == 0u &&
          h->cache_put_calls == 0u && h->array_count_calls == 0u &&
          h->array_get_calls == 0u && h->writes == 0u, label);
}

static int values_equal(const T39FeValue *a, const T39FeValue *b)
{
    if (a->type != b->type)
        return 0;
    switch (a->type) {
    case T39_FE_NULL:
        return 1;
    case T39_FE_NUMBER:
        return memcmp(&a->number, &b->number, sizeof(double)) == 0;
    case T39_FE_BOOL:
        return (a->boolean != 0) == (b->boolean != 0);
    case T39_FE_STRING:
        return a->str_len == b->str_len &&
               (a->str_len == 0u ||
                memcmp(a->string, b->string, a->str_len) == 0);
    case T39_FE_MISSING:
        return 1;
    default:
        return 0;
    }
}

static int host_state_equal(const TestHost *a, const TestHost *b)
{
    unsigned i;
    if (a->var_count != b->var_count)
        return 0;
    for (i = 0u; i < a->var_count; ++i) {
        if (a->vars[i].present != b->vars[i].present ||
            strcmp(a->vars[i].name, b->vars[i].name) != 0 ||
            !values_equal(&a->vars[i].value, &b->vars[i].value))
            return 0;
    }
    return 1;
}

static void expect_same(const TestHost *seed, uint32_t cache_limit,
                        const char *stmt, const char *label)
{
    TestHost a = *seed;
    TestHost b = *seed;
    T39FeHost ca;
    T39FeHost cb;
    T39FeResult ref;
    Ar44ExprCompileResult cr;
    Ar44ExprRunResult rr;
    uint8_t plan[AR44_EXPR_PLAN_MAX_BYTES];
    uint8_t relocated[AR44_EXPR_PLAN_MAX_BYTES + 16u];
    T39FeStatus cs;
    Ar44ExprOutcome outcome;
    size_t len = strlen(stmt);

    th_reset_counts(&a);
    th_reset_counts(&b);
    th_bind(&a, &ca, cache_limit);
    th_bind(&b, &cb, cache_limit);

    memset(&ref, 0, sizeof(ref));
    t39_fe_value_init(&ref.value);
    t39_fe_value_init(&rr.fe.value);

    check(t39_fe_eval(&ca, stmt, len, &ref) >= 0, label);
    cs = ar44_expr_compile(stmt, len, plan, sizeof(plan), &cr);
    check(cs == T39_FE_OK && cr.status == T39_FE_OK, label);
    check(cr.nodes == ref.nodes, label);
    check(cr.plan_len >= (size_t)AR44_EXPR_PLAN_HEADER_BYTES &&
          cr.plan_len <= (size_t)AR44_EXPR_PLAN_MAX_BYTES, label);
    check(ar44_expr_plan_validate(plan, cr.plan_len, NULL) ==
          AR44_EXPR_PLAN_OK, label);
    check(ar44_expr_plan_matches(plan, cr.plan_len, stmt, len) == 1, label);

    memset(relocated, 0xaa, sizeof(relocated));
    memcpy(relocated + 3u, plan, cr.plan_len);

    outcome = ar44_expr_execute(relocated + 3u, cr.plan_len, &cb, &rr);
    check(rr.plan_error == AR44_EXPR_PLAN_OK, label);
    if (ref.status == T39_FE_OK) {
        check(outcome == AR44_EXPR_OUTCOME_OK, label);
        check(rr.fe.status == T39_FE_OK, label);
    } else if (ref.status == T39_FE_ERR_WRITE) {
        check(outcome == AR44_EXPR_OUTCOME_WRITE_FAILURE, label);
        check(rr.fe.status == T39_FE_ERR_WRITE, label);
        check(rr.write_attempts == 1u, label);
    } else {
        check(outcome == AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE, label);
        check(rr.write_attempts == 0u, label);
        check(rr.fe.status == ref.status, label);
    }
    check(rr.fe.status == ref.status, label);
    check(rr.fe.error_pos == ref.error_pos, label);
    check(rr.fe.nodes == ref.nodes, label);
    check(values_equal(&rr.fe.value, &ref.value), label);
    check(rr.write_attempts == ref.write_calls, label);
    check(rr.fe.cache_hits == ref.cache_hits &&
          rr.fe.cache_misses == ref.cache_misses &&
          rr.fe.find_var_calls == ref.find_var_calls &&
          rr.fe.read_bool_calls == ref.read_bool_calls &&
          rr.fe.cache_get_calls == ref.cache_get_calls &&
          rr.fe.cache_put_calls == ref.cache_put_calls &&
          rr.fe.write_calls == ref.write_calls, label);
    check(a.find_calls == b.find_calls &&
          a.read_bool_calls == b.read_bool_calls &&
          a.set_num_calls == b.set_num_calls &&
          a.set_str_calls == b.set_str_calls &&
          a.copy_calls == b.copy_calls &&
          a.cache_get_calls == b.cache_get_calls &&
          a.cache_put_calls == b.cache_put_calls &&
          a.array_count_calls == b.array_count_calls &&
          a.array_get_calls == b.array_get_calls &&
          a.writes == b.writes, label);
    check(host_state_equal(&a, &b), label);
    check(memcmp(relocated + 3u, plan, cr.plan_len) == 0, label);
    check(ar44_expr_plan_matches(plan, cr.plan_len, stmt, len) == 1, label);
}

static void expect_parse_reject(const TestHost *seed, const char *src,
                                size_t len, const char *label)
{
    TestHost h = *seed;
    T39FeHost host;
    T39FeResult ref;
    Ar44ExprCompileResult cr;
    uint8_t plan[AR44_EXPR_PLAN_MAX_BYTES];
    T39FeStatus cs;

    th_reset_counts(&h);
    th_bind(&h, &host, 0u);
    memset(&ref, 0, sizeof(ref));
    t39_fe_value_init(&ref.value);

    check(t39_fe_eval(&host, src, len, &ref) == 0, label);
    check(ref.status != T39_FE_OK, label);
    cs = ar44_expr_compile(src, len, plan, sizeof(plan), &cr);
    check(cs != T39_FE_OK && cr.status == cs, label);
    check(cr.status == ref.status, label);
    check(cr.error_pos == ref.error_pos, label);
    check(cr.nodes == ref.nodes, label);
    check(cr.plan_len == 0u, label);
    check(ar44_expr_plan_validate(plan, 0u, NULL) != AR44_EXPR_PLAN_OK,
          label);
    check_no_calls(&h, label);
}

static void expect_corrupt_set(const uint8_t *plan, size_t len, size_t off,
                               uint8_t value, Ar44ExprPlanError expected,
                               const TestHost *seed, const char *label)
{
    uint8_t bad[AR44_EXPR_PLAN_MAX_BYTES];
    TestHost h = *seed;
    T39FeHost host;
    Ar44ExprRunResult rr;
    T39FeValue ignored;

    check(off < len, label);
    memcpy(bad, plan, len);
    bad[off] = value;
    check(ar44_expr_plan_validate(bad, len, NULL) == expected, label);
    check(ar44_expr_plan_matches(bad, len, "x", 1u) == 0, label);

    th_reset_counts(&h);
    th_bind(&h, &host, 0u);
    memset(&rr, 0, sizeof(rr));
    memset(&ignored, 0, sizeof(ignored));
    check(ar44_expr_execute(bad, len, &host, &rr) ==
          AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE, label);
    check(rr.plan_error == expected, label);
    check(rr.fe.status == T39_FE_ERR_ARGUMENT, label);
    check(rr.write_attempts == 0u && rr.fe.write_calls == 0u, label);
    check(rr.fe.nodes == 0u, label);
    check_no_calls(&h, label);
}

static uint64_t test_checksum(const uint8_t *plan, size_t len)
{
    uint64_t hash = 14695981039346656037ULL;
    size_t i;
    for (i = 0u; i < len; ++i) {
        if (i >= 48u && i < 56u)
            continue;
        hash ^= (uint64_t)plan[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static void test_fix_checksum(uint8_t *plan, size_t len)
{
    uint64_t h = test_checksum(plan, len);
    unsigned i;
    for (i = 0u; i < 8u; ++i)
        plan[48u + i] = (uint8_t)((h >> (i * 8u)) & 0xffu);
}

static void build_seed(TestHost *seed)
{
    th_init(seed);
    th_set_num(seed, "$a", 10.0);
    th_set_num(seed, "$b", 3.0);
    th_set_num(seed, "$c", 4.0);
    th_set_num(seed, "$idx", 0.0);
    th_set_bool(seed, "$flag", 1);
    th_set_bool(seed, "$flag0", 0);
    th_set_str(seed, "$s", "hello");
    th_set_str(seed, "$src", "copy");
    th_set_str(seed, "$self", "same");
    th_set_num(seed, "#ConfigCV_voiceA[1]", 7.0);
    th_set_array_count(seed, "#CgCategory", 3u);
    th_set_array_count(seed, "#Cg[0]", 2u);
    th_set_array_num(seed, "#Cg[0][0]", 42.0);
    th_set_array_str(seed, "#Cg[0][1]", "name");
    th_set_array_count(seed, "#VoiceName", 1u);
    th_set_array_str(seed, "#VoiceName[0]", "voiceA");
}

static void test_differential_and_language(void)
{
    TestHost seed;
    TestHost mod;
    T39FeValue cached;
    char mbname[16];
    char stmt[96];
    char nested[128];
    char many[1024];
    char maxsrc[T39_FE_INPUT_CAP + 1];
    char big[T39_FE_INPUT_CAP + 2];
    char long_name[T39_FE_NAME_CAP + 8];
    char long_string[T39_FE_STRING_CAP + 32];
    static const char embedded_nul[] = {'1', '+', '\0', '2'};
    size_t pos;
    size_t i;

    build_seed(&seed);

    expect_same(&seed, 0u, "1", "integer literal");
    expect_same(&seed, 0u, "-17", "negative literal");
    expect_same(&seed, 0u, "+5", "unary plus");
    expect_same(&seed, 0u, "1.5 + 2.25", "decimal arithmetic");
    expect_same(&seed, 0u, "2 + 3 * 4", "precedence");
    expect_same(&seed, 0u, "10 % 3", "modulo");
    expect_same(&seed, 0u, "-7 % 3", "modulo sign");
    expect_same(&seed, 0u, "1e2 + 3e1", "exponent literal");
    expect_same(&seed, 0u, "0e999", "zero huge exponent");
    expect_same(&seed, 0u, "1 / 0", "division by zero");
    expect_same(&seed, 0u, "1e308 * 10", "arithmetic overflow");
    expect_same(&seed, 0u, "true", "true literal");
    expect_same(&seed, 0u, "false", "false literal");
    expect_same(&seed, 0u, "!true", "not true");
    expect_same(&seed, 0u, "!$flag", "bool read via not");
    expect_same(&seed, 0u, "!!$a", "double not number");
    expect_same(&seed, 0u, "!\"\"", "not empty string");
    expect_same(&seed, 0u, "!\"false\"", "not false string");
    expect_same(&seed, 0u, "\"a$b#c@d\"", "raw special bytes in string");
    expect_same(&seed, 0u, "\"a\\nb\\tc\\\"d\\\\e\"", "string escapes");
    expect_same(&seed, 0u, "\"ab\" + \"cd\"", "string concatenation");
    expect_same(&seed, 0u, "\"abc\" < \"abd\"", "string ordering");
    expect_same(&seed, 0u, "true == 1", "mixed type equality");
    expect_same(&seed, 0u, "true + 1", "bool arithmetic rejected");
    expect_same(&seed, 0u, "\"a\" - \"b\"", "string subtraction rejected");
    expect_same(&seed, 0u, "\"a\" + 1", "mixed concat rejected");
    expect_same(&seed, 0u, "$a + $b * 2", "variable arithmetic");
    expect_same(&seed, 0u, "$a == 10", "variable equality");
    expect_same(&seed, 0u, "$flag && !$flag0", "bool operators");
    expect_same(&seed, 0u, "$flag && $flag && $flag",
                "repeated bool read cache");
    expect_same(&seed, 0u, "$a + $a * $a + $a", "repeated value cache");
    expect_same(&seed, 0u, "false && (1 / 0)", "short-circuit and");
    expect_same(&seed, 0u, "true || (1 / 0)", "short-circuit or");
    expect_same(&seed, 0u, "false && $missing", "short-circuit skips read");
    expect_same(&seed, 0u, "true || $missing", "or skips read");
    expect_same(&seed, 0u, "false || true && false",
                "logical precedence");
    expect_same(&seed, 0u, "$dst = $src", "variable string copy");
    expect_same(&seed, 0u, "$dstn = $a", "variable number copy");
    expect_same(&seed, 0u, "$dstb = $flag", "variable bool copy");
    expect_same(&seed, 0u, "$self = $self", "self copy");
    expect_same(&seed, 0u, "$n = $a + 1", "number assignment");
    expect_same(&seed, 0u, "$n = true", "bool assignment");
    expect_same(&seed, 0u, "$s = \"a\\tb\"", "string assignment");
    expect_same(&seed, 0u, "$a += 5", "compound add");
    expect_same(&seed, 0u, "$a -= 3", "compound sub");
    expect_same(&seed, 0u, "$a *= 4", "compound mul");
    expect_same(&seed, 0u, "$a /= 6", "compound div");
    expect_same(&seed, 0u, "$a /= 0", "compound zero divisor");
    expect_same(&seed, 0u, "$s += \"!\"", "compound string append");
    expect_same(&seed, 0u, "$s += 1", "compound string type error");
    expect_same(&seed, 0u, "$a++", "postfix increment");
    expect_same(&seed, 0u, "++$a", "prefix increment");
    expect_same(&seed, 0u, "$a--", "postfix decrement");
    expect_same(&seed, 0u, "--$a", "prefix decrement");
    expect_same(&seed, 0u, " ++$a ; ", "prefix increment whitespace");
    expect_same(&seed, 0u, "$missing++", "increment missing");
    expect_same(&seed, 0u, "$a = $src", "copy string into existing var");
    expect_same(&seed, 0u, "Strstr(\"abcdef\",\"cd\")", "Strstr found");
    expect_same(&seed, 0u, "Strstr(\"abc\",\"z\")", "Strstr missing");
    expect_same(&seed, 0u, "Strstr(\"abc\",\"\")", "Strstr empty needle");
    expect_same(&seed, 0u, "Strstr($s,\"ll\")", "Strstr variable haystack");
    expect_same(&seed, 0u, "Strstr(1,\"a\")", "Strstr type error");
    expect_same(&seed, 0u, "Count(#CgCategory)", "Count array variable");
    expect_same(&seed, 0u, "Count(#Cg[$idx])", "Count variable index path");
    expect_same(&seed, 0u, "#Cg[0][1]", "array nested string path");
    expect_same(&seed, 0u, "#Cg[$idx][0]", "array variable index path");
    expect_same(&seed, 0u, "#Cg[1.5]", "fractional array index");
    expect_same(&seed, 0u, "#Cg[\"bad\"]", "string array index");
    expect_same(&seed, 0u, "Count(#MissingArray)", "Count missing array");
    expect_same(&seed, 0u, "#Cg[0][0][0]", "missing nested element") ;
    expect_same(&seed, 0u,
                "VariableValue(#,\"ConfigCV_\"+#VoiceName[0]+\"[1]\",false)",
                "VariableValue dynamic lookup");
    expect_same(&seed, 0u, "VariableValue(#,\"missing_name\",false)",
                "VariableValue missing default");
    expect_same(&seed, 0u, "!VariableValue(#,\"missing_name\",false)",
                "VariableValue default negation");
    expect_same(&seed, 0u, "VariableValue($,\"s\",false)",
                "VariableValue dollar lookup");
    expect_same(&seed, 0u, "VariableValue(#,1,false)",
                "VariableValue bad name type");

    expect_same(&seed, 2u, "$a + $b + $a + $c + $c", "cache limit two");
    expect_same(&seed, 1000u, "$a + $b + $a + $b", "cache limit clamp");

    mod = seed;
    mod.hcache_enabled = 1;
    t39_fe_value_number(&cached, 100.0);
    th_preload_cache(&mod, "$a", &cached);
    expect_same(&mod, 0u, "$a + $b", "host cache hooks");

    mod = seed;
    mod.hcache_enabled = 1;
    t39_fe_value_init(&cached);
    cached.type = (T39FeType)77;
    th_preload_cache(&mod, "$a", &cached);
    expect_same(&mod, 0u, "$a + 1", "invalid host cache value");

    mod = seed;
    mod.no_array_count = 1;
    mod.no_array_get = 1;
    expect_same(&mod, 0u, "Count(#CgCategory)", "Count missing hook");
    expect_same(&mod, 0u, "#Cg[0][1]", "index missing hook");

    mod = seed;
    mod.no_set_num = 1;
    expect_same(&mod, 0u, "$n = 5", "missing set_num callback");
    mod = seed;
    mod.no_set_str = 1;
    expect_same(&mod, 0u, "$n = \"x\"", "missing set_str callback");
    mod = seed;
    mod.no_copy = 1;
    expect_same(&mod, 0u, "$dst = $src", "missing copy callback");
    mod = seed;
    mod.no_read_bool = 1;
    expect_same(&mod, 0u, "$flag && true", "missing read_bool callback");
    mod = seed;
    mod.no_find = 1;
    expect_same(&mod, 0u, "$a + 1", "missing find_var callback");
    mod = seed;
    mod.no_cache_get = 1;
    mod.no_cache_put = 1;
    expect_same(&mod, 0u, "$a + $b", "optional cache hooks absent");

    mod = seed;
    mod.fail_find = 1;
    expect_same(&mod, 0u, "$a + 1", "find_var failure");
    mod = seed;
    mod.fail_read_bool = 1;
    expect_same(&mod, 0u, "$flag && true", "read_bool failure");
    mod = seed;
    mod.fail_set_num = 1;
    expect_same(&mod, 0u, "$n = 5", "set_num failure");
    mod = seed;
    mod.fail_set_str = 1;
    expect_same(&mod, 0u, "$s = \"x\"", "set_str failure");
    mod = seed;
    mod.fail_copy = 1;
    expect_same(&mod, 0u, "$dst = $src", "copy failure");

    /* Multibyte CP932/GBK identifiers whose trail byte is ASCII. */
    mbname[0] = '$';
    mbname[1] = (char)0x8eu;
    mbname[2] = (char)0x60u;
    mbname[3] = 'X';
    mbname[4] = '\0';
    th_set_num(&seed, mbname, 7.0);
    strcpy(stmt, mbname);
    strcat(stmt, " = ");
    strcat(stmt, mbname);
    strcat(stmt, " + 1");
    expect_same(&seed, 0u, stmt, "multibyte identifier");

    /* Built-in Strstr multibyte character index. */
    {
        char mstr[64];
        size_t p = 0u;
        memcpy(mstr + p, "Strstr(\"X", 9u);
        p += 9u;
        mstr[p++] = (char)0x82u;
        mstr[p++] = (char)0xa0u;
        memcpy(mstr + p, "Y\",\"Y\")", 8u);
        p += 8u;
        mstr[p] = '\0';
        expect_same(&seed, 0u, mstr, "Strstr multibyte index");
    }

    /* Parse failures match t39_fe_eval and never touch the host. */
    expect_parse_reject(&seed, "", 0u, "empty source");
    expect_parse_reject(&seed, "   ", 3u, "whitespace source");
    expect_parse_reject(&seed, ";", 1u, "bare semicolon");
    expect_parse_reject(&seed, "Bad()", 5u, "unknown call");
    expect_parse_reject(&seed, "Foo(1)", 6u, "function call");
    expect_parse_reject(&seed, "$a =", 4u, "missing rhs");
    expect_parse_reject(&seed, "1 +", 3u, "trailing operator");
    expect_parse_reject(&seed, "$a = $b = 1", 11u, "chained assignment");
    expect_parse_reject(&seed, "$a = ($b = 1)", 14u,
                        "parenthesized assignment");
    expect_parse_reject(&seed, "$a %= 2", 7u, "percent equals");
    expect_parse_reject(&seed, "#Cg [0]=1", 9u, "spaced indexed target");
    expect_parse_reject(&seed, "if ($a)", 7u, "reserved word");
    expect_parse_reject(&seed, "return", 6u, "return reserved");
    expect_parse_reject(&seed, "Strstr (\"a\",\"b\")", 17u,
                        "spaced builtin call");
    expect_parse_reject(&seed, "$a = 1, 2", 9u, "comma operator");
    expect_parse_reject(&seed, "$a = .5", 7u, "leading dot");
    expect_parse_reject(&seed, "$a = 1.", 7u, "trailing dot");
    expect_parse_reject(&seed, "$a = 1e", 7u, "incomplete exponent");
    expect_parse_reject(&seed, "true = false", 12u, "bool target");
    expect_parse_reject(&seed, "$a = \"unterminated", 17u,
                        "unterminated string");
    expect_parse_reject(&seed, "$a = \"a\\q\"", 10u, "unknown escape");
    expect_parse_reject(&seed, "$a = 1; $b = 2", 14u,
                        "multiple statements");
    expect_parse_reject(&seed, embedded_nul, sizeof(embedded_nul),
                        "embedded NUL");
    expect_parse_reject(&seed, "$", 1u, "sigil without name");

    memset(nested, 0, sizeof(nested));
    pos = 0u;
    for (i = 0u; i < 40u; ++i)
        nested[pos++] = '(';
    nested[pos++] = '1';
    for (i = 0u; i < 40u; ++i)
        nested[pos++] = ')';
    nested[pos] = '\0';
    expect_parse_reject(&seed, nested, strlen(nested),
                        "deep parenthesis limit");

    memset(many, 0, sizeof(many));
    pos = 0u;
    many[pos++] = '1';
    for (i = 0u; i < 140u && pos + 3u < sizeof(many); ++i) {
        many[pos++] = '+';
        many[pos++] = '1';
    }
    many[pos] = '\0';
    expect_parse_reject(&seed, many, strlen(many), "node limit");

    long_name[0] = '$';
    for (i = 1u; i < sizeof(long_name) - 1u; ++i)
        long_name[i] = 'a';
    long_name[sizeof(long_name) - 1u] = '\0';
    expect_parse_reject(&seed, long_name, strlen(long_name),
                        "variable name limit");

    long_string[0] = '"';
    for (i = 1u; i < (size_t)T39_FE_STRING_CAP + 8u; ++i)
        long_string[i] = 'x';
    long_string[(size_t)T39_FE_STRING_CAP + 8u] = '"';
    long_string[(size_t)T39_FE_STRING_CAP + 9u] = '\0';
    expect_parse_reject(&seed, long_string, strlen(long_string),
                        "string literal limit");

    memset(big, '1', sizeof(big));
    big[sizeof(big) - 1u] = '\0';
    expect_parse_reject(&seed, big, (size_t)T39_FE_INPUT_CAP + 1u,
                        "source length limit");

    memset(maxsrc, ' ', sizeof(maxsrc));
    maxsrc[T39_FE_INPUT_CAP - 1u] = '1';
    maxsrc[T39_FE_INPUT_CAP] = '\0';
    expect_same(&seed, 0u, maxsrc, "maximum accepted source length");
}

static void test_plan_validation_and_identity(void)
{
    static const char src_plan[] = "$x = 1 + 2";
    static const char src_other[] = "$y = 1 + 2";
    static const char src_mut[] = "$x = 9 + 2";
    static const char src_rich[] = "$x = $a + Count(#CgCategory) + #Cg[0][0]";
    TestHost seed;
    TestHost h;
    T39FeHost host;
    Ar44ExprCompileResult cr;
    Ar44ExprCompileResult cr2;
    Ar44ExprRunResult rr;
    uint8_t plan[AR44_EXPR_PLAN_MAX_BYTES];
    uint8_t plan2[AR44_EXPR_PLAN_MAX_BYTES];
    uint8_t snapshot[AR44_EXPR_PLAN_MAX_BYTES];
    uint8_t bad[AR44_EXPR_PLAN_MAX_BYTES];
    uint8_t moved[AR44_EXPR_PLAN_MAX_BYTES + 8u];
    size_t source_off;
    TestVar *v;
    T39FeStatus cs;
    Ar44ExprOutcome outcome;
    size_t len = strlen(src_plan);

    build_seed(&seed);
    cs = ar44_expr_compile(src_plan, len, plan, sizeof(plan), &cr);
    check(cs == T39_FE_OK && cr.status == T39_FE_OK && cr.nodes == 3u,
          "compile simple plan");
    source_off = (size_t)AR44_EXPR_PLAN_HEADER_BYTES +
                 3u * (size_t)AR44_EXPR_PLAN_NODE_BYTES;
    check(cr.plan_len == source_off + len, "simple plan exact length");
    check(AR44_EXPR_PLAN_MAX_BYTES == 6200, "plan maximum");
    check(ar44_expr_plan_validate(plan, cr.plan_len, NULL) ==
          AR44_EXPR_PLAN_OK, "simple plan validates");

    check(ar44_expr_plan_validate(NULL, 0u, NULL) == AR44_EXPR_PLAN_NULL,
          "null plan rejected");
    check(ar44_expr_plan_validate(plan, 20u, NULL) ==
          AR44_EXPR_PLAN_TRUNCATED, "truncated plan rejected");
    check(ar44_expr_plan_validate(plan, cr.plan_len + 1u, NULL) ==
          AR44_EXPR_PLAN_LENGTH, "overlong plan rejected");

    check(ar44_expr_plan_matches(plan, cr.plan_len, src_plan, len) == 1,
          "plan identity full byte match");
    check(ar44_expr_plan_matches(plan, cr.plan_len, src_other, len) == 0,
          "plan identity mismatch");
    check(ar44_expr_plan_matches(plan, cr.plan_len, src_plan, len - 1u) ==
          0, "plan identity length mismatch");
    check(ar44_expr_plan_matches(plan, cr.plan_len, NULL, 0u) == 0,
          "plan identity null source");

    memcpy(snapshot, plan, cr.plan_len);
    th_init(&h);
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute(plan, cr.plan_len, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_OK && rr.fe.status == T39_FE_OK,
          "execute simple plan");
    check(rr.plan_error == AR44_EXPR_PLAN_OK &&
          rr.write_attempts == 1u && rr.fe.write_calls == 1u,
          "simple plan write shape");
    v = th_find_var_ptr(&h, "$x");
    check(v != NULL && v->value.type == T39_FE_NUMBER &&
          v->value.number == 3.0, "simple plan writes result");
    check(h.set_num_calls == 1u && h.writes == 1u,
          "simple plan callback count");
    check(memcmp(plan, snapshot, cr.plan_len) == 0,
          "plan immutable after execute");

    /* Relocate serialized bytes to an odd address and execute again. */
    memcpy(moved + 5u, plan, cr.plan_len);
    th_init(&h);
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute(moved + 5u, cr.plan_len, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_OK && rr.fe.value.number == 3.0,
          "relocated plan executes");

    /* input identity full-byte check rejects before any callback */
    th_init(&h);
    th_set_num(&h, "$a", 10.0);
    th_set_num(&h, "$c", 4.0);
    th_set_num(&h, "$b", 3.0);
    th_set_num(&h, "$x", 99.0);
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute_checked(plan, cr.plan_len,
                                        src_other, len, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE &&
          rr.plan_error == AR44_EXPR_PLAN_IDENTITY &&
          rr.write_attempts == 0u, "execute_checked identity failure");
    check_no_calls(&h, "identity failure no callbacks");
    check(th_find_var_ptr(&h, "$x")->value.number == 99.0,
          "identity failure preserves state");

    cs = ar44_expr_compile(src_rich, strlen(src_rich), plan2, sizeof(plan2),
                           &cr2);
    check(cs == T39_FE_OK && cr2.status == T39_FE_OK,
          "compile read-rich plan");
    th_init(&h);
    th_set_num(&h, "$a", 10.0);
    th_set_array_count(&h, "#CgCategory", 3u);
    th_set_array_num(&h, "#Cg[0][0]", 42.0);
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute_checked(plan2, cr2.plan_len,
                                        src_rich, strlen(src_rich),
                                        &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_OK && rr.fe.value.number == 55.0,
          "execute_checked rich plan");
    v = th_find_var_ptr(&h, "$x");
    check(v != NULL && v->value.number == 55.0,
          "rich plan writes result");

    th_init(&h);
    th_set_num(&h, "$a", 10.0);
    th_set_array_count(&h, "#CgCategory", 3u);
    th_set_array_num(&h, "#Cg[0][0]", 42.0);
    th_set_num(&h, "$x", 99.0);
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute_checked(plan2, cr2.plan_len,
                                        "$x = $a + 1", 12u, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE &&
          rr.plan_error == AR44_EXPR_PLAN_IDENTITY,
          "read-rich identity mismatch");
    check_no_calls(&h, "read-rich identity mismatch no callbacks");

    /* Corrupt every structural category before any side effect. */
    expect_corrupt_set(plan, cr.plan_len, 0u, 0u, AR44_EXPR_PLAN_MAGIC,
                       &seed, "corrupt magic");
    expect_corrupt_set(plan, cr.plan_len, 4u, 2u, AR44_EXPR_PLAN_VERSION,
                       &seed, "corrupt version");
    expect_corrupt_set(plan, cr.plan_len, 8u, 40u, AR44_EXPR_PLAN_HEADER,
                       &seed, "corrupt header size");
    expect_corrupt_set(plan, cr.plan_len, 12u,
                       (uint8_t)((cr.plan_len & 0xffu) + 1u),
                       AR44_EXPR_PLAN_LENGTH, &seed, "corrupt total length");
    expect_corrupt_set(plan, cr.plan_len, 16u, 1u, AR44_EXPR_PLAN_HEADER,
                       &seed, "corrupt flags");
    expect_corrupt_set(plan, cr.plan_len, 20u, 200u, AR44_EXPR_PLAN_LIMIT,
                       &seed, "corrupt node count");
    expect_corrupt_set(plan, cr.plan_len, 25u, 8u, AR44_EXPR_PLAN_LIMIT,
                       &seed, "corrupt source limit");
    expect_corrupt_set(plan, cr.plan_len, 28u, 99u,
                       AR44_EXPR_PLAN_STATEMENT, &seed, "corrupt action");
    expect_corrupt_set(plan, cr.plan_len, 32u, 200u,
                       AR44_EXPR_PLAN_OPERAND, &seed, "corrupt rhs");
    expect_corrupt_set(plan, cr.plan_len, 36u, 200u, AR44_EXPR_PLAN_RANGE,
                       &seed, "corrupt target offset");
    expect_corrupt_set(plan, cr.plan_len, 40u, 0u, AR44_EXPR_PLAN_RANGE,
                       &seed, "corrupt target length");
    expect_corrupt_set(plan, cr.plan_len, 44u, 1u, AR44_EXPR_PLAN_HEADER,
                       &seed, "corrupt reserved header");
    expect_corrupt_set(plan, cr.plan_len, 48u,
                       (uint8_t)(plan[48] ^ 1u), AR44_EXPR_PLAN_CHECKSUM,
                       &seed, "corrupt checksum");
    expect_corrupt_set(plan, cr.plan_len, 56u, 99u, AR44_EXPR_PLAN_NODE,
                       &seed, "corrupt node kind");
    expect_corrupt_set(plan, cr.plan_len, 58u, 1u, AR44_EXPR_PLAN_NODE,
                       &seed, "corrupt node reserved");
    expect_corrupt_set(plan, cr.plan_len, 121u, 99u, AR44_EXPR_PLAN_NODE,
                       &seed, "corrupt binary op");
    expect_corrupt_set(plan, cr.plan_len, 124u, 5u,
                       AR44_EXPR_PLAN_OPERAND, &seed, "corrupt operand a");
    expect_corrupt_set(plan, cr.plan_len, 128u, 5u,
                       AR44_EXPR_PLAN_OPERAND, &seed, "corrupt operand b");
    expect_corrupt_set(plan, cr.plan_len, 87u, 0x7fu,
                       AR44_EXPR_PLAN_VALUE, &seed, "corrupt nonfinite node");
    expect_corrupt_set(plan, cr.plan_len, source_off + 5u, (uint8_t)'9',
                       AR44_EXPR_PLAN_CHECKSUM, &seed, "corrupt source byte");

    /* A corrupted read-rich plan must not reach any read/write hook. */
    expect_corrupt_set(plan2, cr2.plan_len, 0u, 0u,
                       AR44_EXPR_PLAN_MAGIC, &seed,
                       "corrupt read-rich magic");
    expect_corrupt_set(plan2, cr2.plan_len, 56u, 99u,
                       AR44_EXPR_PLAN_NODE, &seed,
                       "corrupt read-rich node");

    /* Mutate stored source and repair checksum: execution uses stored nodes
     * and does not parse source, while execute_checked enforces identity. */
    memcpy(bad, plan, cr.plan_len);
    bad[source_off + 5u] = (uint8_t)'9'; /* "$x = 9 + 2" while nodes say 1+2 */
    test_fix_checksum(bad, cr.plan_len);
    check(ar44_expr_plan_validate(bad, cr.plan_len, NULL) ==
          AR44_EXPR_PLAN_OK, "checksum-repaired plan validates");
    check(ar44_expr_plan_matches(bad, cr.plan_len, src_plan, len) == 0,
          "repaired source no longer matches original identity");
    check(ar44_expr_plan_matches(bad, cr.plan_len, src_mut,
                                 strlen(src_mut)) == 1,
          "repaired source matches mutated identity");

    th_init(&h);
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute(bad, cr.plan_len, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_OK && rr.fe.value.number == 3.0,
          "precompiled nodes execute without reparsing source");
    v = th_find_var_ptr(&h, "$x");
    check(v != NULL && v->value.number == 3.0,
          "precompiled node result not source-parsed result");

    th_init(&h);
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute_checked(bad, cr.plan_len, src_plan, len,
                                        &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE &&
          rr.plan_error == AR44_EXPR_PLAN_IDENTITY,
          "checked execute rejects mutated identity before callbacks");
    check_no_calls(&h, "checked identity mutation no callbacks");

    th_init(&h);
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute_checked(bad, cr.plan_len, src_mut,
                                        strlen(src_mut), &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_OK && rr.fe.value.number == 3.0,
          "checked execute accepts matching mutated identity");
    v = th_find_var_ptr(&h, "$x");
    check(v != NULL && v->value.number == 3.0,
          "checked mutated identity executes stored nodes");

    check(strcmp(ar44_expr_plan_error_name(AR44_EXPR_PLAN_IDENTITY),
                 "identity") == 0, "plan error name");
    check(strcmp(ar44_expr_outcome_name(AR44_EXPR_OUTCOME_WRITE_FAILURE),
                 "write_failure") == 0, "outcome name");
}

static void test_outcomes_and_fresh_state(void)
{
    TestHost h;
    TestHost seed;
    T39FeHost host;
    Ar44ExprCompileResult cr;
    Ar44ExprRunResult rr;
    uint8_t plan[AR44_EXPR_PLAN_MAX_BYTES];
    uint8_t snapshot[AR44_EXPR_PLAN_MAX_BYTES];
    uint8_t moved[AR44_EXPR_PLAN_MAX_BYTES + 8u];

    T39FeStatus cs;
    Ar44ExprOutcome outcome;

    build_seed(&seed);

    cs = ar44_expr_compile("$x = 5", sizeof("$x = 5")-1, plan, sizeof(plan), &cr);
    check(cs == T39_FE_OK, "compile write plan");

    /* Pre-commit failure: no write callback, no write attempts. */
    cs = ar44_expr_compile("$x = 1 / 0", sizeof("$x = 1 / 0")-1, plan, sizeof(plan), &cr);
    check(cs == T39_FE_OK, "compile precommit-fail plan");
    th_init(&h);
    th_set_num(&h, "$x", 10.0);
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute(plan, cr.plan_len, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE &&
          rr.plan_error == AR44_EXPR_PLAN_OK &&
          rr.fe.status == T39_FE_ERR_VALUE &&
          rr.write_attempts == 0u && rr.fe.write_calls == 0u,
          "precommit failure outcome shape");
    check(h.set_num_calls == 0u && h.writes == 0u &&
          th_find_var_ptr(&h, "$x")->value.number == 10.0,
          "precommit failure no write");

    /* Write callback failure is distinct and attempted exactly once. */
    cs = ar44_expr_compile("$x = 5", sizeof("$x = 5")-1, plan, sizeof(plan), &cr);
    check(cs == T39_FE_OK, "recompile write plan");
    th_init(&h);
    th_set_num(&h, "$x", 10.0);
    h.fail_set_num = 1;
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute(plan, cr.plan_len, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_WRITE_FAILURE &&
          rr.plan_error == AR44_EXPR_PLAN_OK &&
          rr.fe.status == T39_FE_ERR_WRITE &&
          rr.write_attempts == 1u && rr.fe.write_calls == 1u,
          "write failure outcome shape");
    check(h.set_num_calls == 1u && h.writes == 0u,
          "write failure no retry");
    check(th_find_var_ptr(&h, "$x")->value.number == 10.0,
          "write failure preserves destination");

    /* Host read failure remains pre-commit. */
    cs = ar44_expr_compile("$x = $a + 1", sizeof("$x = $a + 1")-1, plan, sizeof(plan), &cr);
    check(cs == T39_FE_OK, "compile read failure plan");
    th_init(&h);
    th_set_num(&h, "$a", 2.0);
    h.fail_find = 1;
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute(plan, cr.plan_len, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE &&
          rr.fe.status == T39_FE_ERR_HOST &&
          rr.write_attempts == 0u && h.set_num_calls == 0u,
          "host read failure pre-commit");
    check(h.find_calls==1 && !h.set_num_calls && !h.set_str_calls && !h.copy_calls && !h.writes, "one failed lookup and no writes");

    /* Fresh per-call evaluator cache and working relocated plan bytes. */
    cs = ar44_expr_compile("$a + $a + $b", sizeof("$a + $a + $b")-1, plan, sizeof(plan), &cr);
    check(cs == T39_FE_OK && cr.nodes == 5u, "compile cache plan");
    memcpy(snapshot, plan, cr.plan_len);
    memcpy(moved + 7u, plan, cr.plan_len);

    th_init(&h);
    th_set_num(&h, "$a", 1.0);
    th_set_num(&h, "$b", 2.0);
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute(moved + 7u, cr.plan_len, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_OK && rr.fe.value.number == 4.0,
          "first fresh execution result");
    check(rr.fe.find_var_calls == 2u && rr.fe.cache_misses == 2u &&
          rr.fe.cache_hits == 1u && h.find_calls == 2u,
          "first fresh execution local cache");
    check(rr.write_attempts == 0u && rr.fe.write_calls == 0u,
          "expression performs no write");

    th_reset_counts(&h);
    outcome = ar44_expr_execute(moved + 7u, cr.plan_len, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_OK && rr.fe.value.number == 4.0,
          "second fresh execution result");
    check(rr.fe.find_var_calls == 2u && rr.fe.cache_misses == 2u &&
          rr.fe.cache_hits == 1u && h.find_calls == 2u,
          "second fresh execution has fresh cache");
    check(memcmp(moved + 7u, snapshot, cr.plan_len) == 0,
          "relocated plan immutable after execute");

    th_set_num(&h, "$a", 10.0);
    th_reset_counts(&h);
    outcome = ar44_expr_execute(moved + 7u, cr.plan_len, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_OK && rr.fe.value.number == 22.0,
          "same plan observes new host values");

    /* Short-circuit and bool-read preservation. */
    cs = ar44_expr_compile("false && $missing", sizeof("false && $missing")-1, plan, sizeof(plan),
                           &cr);
    check(cs == T39_FE_OK, "compile short-circuit plan");
    th_init(&h);
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute(plan, cr.plan_len, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_OK && rr.fe.value.type == T39_FE_BOOL &&
          rr.fe.value.boolean == 0 && rr.fe.read_bool_calls == 0u &&
          rr.fe.find_var_calls == 0u, "short-circuit skips bool read");
    check_no_calls(&h, "short-circuit no host callbacks");

    cs = ar44_expr_compile("$flag && $flag", sizeof("$flag && $flag")-1, plan, sizeof(plan), &cr);
    check(cs == T39_FE_OK, "compile bool cache plan");
    th_init(&h);
    th_set_bool(&h, "$flag", 1);
    th_bind(&h, &host, 0u);
    outcome = ar44_expr_execute(plan, cr.plan_len, &host, &rr);
    check(outcome == AR44_EXPR_OUTCOME_OK &&
          rr.fe.value.type == T39_FE_BOOL && rr.fe.value.boolean == 1 &&
          rr.fe.read_bool_calls == 1u && rr.fe.cache_hits == 1u &&
          h.read_bool_calls == 1u, "bool reads preserve read_bool cache");

    /* Compile output must reject a too-small plan buffer. */
    {
        uint8_t tiny[8];
        Ar44ExprCompileResult tiny_cr;
        cs = ar44_expr_compile("$a + 1", sizeof("$a + 1")-1, tiny, sizeof(tiny), &tiny_cr);
        check(cs == T39_FE_ERR_LIMIT && tiny_cr.plan_len == 0u,
              "small plan buffer rejected");
    }
}

int main(void)
{
    test_differential_and_language();
    test_plan_validation_and_identity();
    test_outcomes_and_fresh_state();
    printf("test_ar44_expr: PASS assertions=%u\n", g_checks);
    return 0;
}
