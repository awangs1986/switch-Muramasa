#include "t39_fast_eval.h"

#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_MAX_VARS 64
#define TEST_HOST_CACHE 8
#define TEST_ARRAY_SLOTS 16

typedef struct TestVar {
    char name[T39_FE_NAME_CAP];
    T39FeValue value;
    int present;
} TestVar;

typedef struct TestArraySlot {
    char path[256];
    uint32_t count;
    T39FeValue value;
    int has_value;
} TestArraySlot;

typedef struct TestHost {
    TestVar vars[TEST_MAX_VARS];
    unsigned var_count;

    TestVar hcache[TEST_HOST_CACHE];
    unsigned hcache_count;
    int hcache_enabled;

    TestArraySlot arrays[TEST_ARRAY_SLOTS];
    unsigned array_slots;
    unsigned array_count_calls;
    unsigned array_get_calls;
    unsigned array_set_calls;

    int fail_find;
    int fail_set_num;
    int fail_set_str;
    int fail_copy;
    int fail_read_bool;
    int fail_array_get;
    int fail_array_set;
    int fail_exist_save;
    int exist_save_bad_out;
    int exist_save_exists;
    int32_t last_exist_save_slot;

    int fail_time_now;
    int fail_random_max;
    int fail_passage_time;
    int fail_module_file_name;
    double time_now_value;
    double random_max_value;
    double passage_time_value;
    double module_file_name_value;
    double last_random_max;
    double last_module_arg;
    char last_passage_name[T39_FE_NAME_CAP];

    unsigned find_calls;
    unsigned set_num_calls;
    unsigned set_str_calls;
    unsigned copy_calls;
    unsigned read_bool_calls;
    unsigned exist_save_calls;
    unsigned time_now_calls;
    unsigned random_max_calls;
    unsigned passage_time_calls;
    unsigned module_file_name_calls;
    unsigned cache_get_calls;
    unsigned cache_put_calls;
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

static char th_put_byte(unsigned int value)
{
    return (char)(value & 0xffu);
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
    check(h->var_count < (unsigned)TEST_MAX_VARS, "test var table room");
    if (h->var_count >= (unsigned)TEST_MAX_VARS)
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
    if (v != NULL)
        check(t39_fe_value_string(&v->value, text, strlen(text)) == 1,
              "test string var fits");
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

static int th_copy_var_cb(void *ctx, const char *dst_name, const char *src_name)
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

static int th_exist_save(void *ctx, int32_t slot, int *out_exists)
{
    TestHost *h = (TestHost *)ctx;
    ++h->exist_save_calls;
    h->last_exist_save_slot = slot;
    if (out_exists == NULL || h->fail_exist_save)
        return 0;
    if (h->exist_save_bad_out) {
        *out_exists = 2;
        return 1;
    }
    *out_exists = h->exist_save_exists ? 1 : 0;
    return 1;
}

static int th_time_now(void *ctx, double *out_seconds)
{
    TestHost *h = (TestHost *)ctx;
    ++h->time_now_calls;
    if (out_seconds == NULL || h->fail_time_now)
        return 0;
    *out_seconds = h->time_now_value;
    return 1;
}

static int th_random_max(void *ctx, double max, double *out_value)
{
    TestHost *h = (TestHost *)ctx;
    ++h->random_max_calls;
    h->last_random_max = max;
    if (out_value == NULL || h->fail_random_max)
        return 0;
    *out_value = h->random_max_value;
    return 1;
}

static int th_passage_time(void *ctx, const char *name, double *out_value)
{
    TestHost *h = (TestHost *)ctx;
    ++h->passage_time_calls;
    h->last_passage_name[0] = '\0';
    if (name != NULL)
        copy_name(h->last_passage_name, sizeof(h->last_passage_name), name);
    if (out_value == NULL || h->fail_passage_time)
        return 0;
    *out_value = h->passage_time_value;
    return 1;
}

static int th_module_file_name(void *ctx, double arg, double *out_value)
{
    TestHost *h = (TestHost *)ctx;
    ++h->module_file_name_calls;
    h->last_module_arg = arg;
    if (out_value == NULL || h->fail_module_file_name)
        return 0;
    *out_value = h->module_file_name_value;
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

static void th_cache_put(void *ctx, const char *name, const T39FeValue *value)
{
    TestHost *h = (TestHost *)ctx;
    TestVar *v;
    ++h->cache_put_calls;
    if (!h->hcache_enabled)
        return;
    v = th_find_cache(h, name);
    if (v == NULL) {
        if (h->hcache_count >= (unsigned)TEST_HOST_CACHE)
            return;
        v = &h->hcache[h->hcache_count++];
        memset(v, 0, sizeof(*v));
        copy_name(v->name, sizeof(v->name), name);
        v->present = 1;
    }
    v->value = *value;
}

static TestArraySlot *th_find_array(TestHost *h, const char *path)
{
    unsigned i;
    for (i = 0u; i < h->array_slots; ++i) {
        if (strcmp(h->arrays[i].path, path) == 0)
            return &h->arrays[i];
    }
    return NULL;
}

static TestArraySlot *th_ensure_array(TestHost *h, const char *path)
{
    TestArraySlot *slot = th_find_array(h, path);
    size_t len;
    if (slot != NULL)
        return slot;
    check(h->array_slots < (unsigned)TEST_ARRAY_SLOTS, "test array room");
    if (h->array_slots >= (unsigned)TEST_ARRAY_SLOTS)
        return NULL;
    slot = &h->arrays[h->array_slots++];
    memset(slot, 0, sizeof(*slot));
    len = strlen(path);
    check(len < sizeof(slot->path), "test array path fits");
    if (len >= sizeof(slot->path))
        return NULL;
    memcpy(slot->path, path, len + 1u);
    t39_fe_value_init(&slot->value);
    return slot;
}

static void th_set_array_count(TestHost *h, const char *path, uint32_t count)
{
    TestArraySlot *slot = th_ensure_array(h, path);
    if (slot != NULL)
        slot->count = count;
}

static void th_set_array_num(TestHost *h, const char *path, double number)
{
    TestArraySlot *slot = th_ensure_array(h, path);
    if (slot != NULL) {
        slot->has_value = 1;
        t39_fe_value_number(&slot->value, number);
    }
}

static void th_set_array_str(TestHost *h, const char *path, const char *text)
{
    TestArraySlot *slot = th_ensure_array(h, path);
    if (slot != NULL) {
        slot->has_value = 1;
        check(t39_fe_value_string(&slot->value, text, strlen(text)) == 1,
              "test array string fits");
    }
}

static int th_array_count_cb(void *ctx, const char *path, uint32_t *out_len)
{
    TestHost *h = (TestHost *)ctx;
    TestArraySlot *slot;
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
    TestArraySlot *slot;
    ++h->array_get_calls;
    if (h->fail_array_get)
        return T39_FE_LOOKUP_ERROR;
    slot = th_find_array(h, path);
    if (slot == NULL || !slot->has_value)
        return T39_FE_LOOKUP_MISSING;
    *out = slot->value;
    return T39_FE_LOOKUP_FOUND;
}

static int th_array_set_cb(void *ctx, const char *path,
                           const T39FeValue *value)
{
    TestHost *h = (TestHost *)ctx;
    TestArraySlot *slot;
    ++h->array_set_calls;
    if (h->fail_array_set || value == NULL)
        return 0;
    if (value->type != T39_FE_NUMBER && value->type != T39_FE_STRING)
        return 0;
    slot = th_ensure_array(h, path);
    if (slot == NULL)
        return 0;
    slot->has_value = 1;
    slot->value = *value;
    ++h->writes;
    return 1;
}

static void th_preload_cache(TestHost *h, const char *name,
                             const T39FeValue *value)
{
    TestVar *v;
    check(h->hcache_count < (unsigned)TEST_HOST_CACHE, "test cache room");
    if (h->hcache_count >= (unsigned)TEST_HOST_CACHE)
        return;
    v = &h->hcache[h->hcache_count++];
    memset(v, 0, sizeof(*v));
    copy_name(v->name, sizeof(v->name), name);
    v->present = 1;
    v->value = *value;
}

static void th_init(TestHost *h)
{
    memset(h, 0, sizeof(*h));
}

static void th_reset_counters(TestHost *h)
{
    h->fail_find = 0;
    h->fail_set_num = 0;
    h->fail_set_str = 0;
    h->fail_copy = 0;
    h->fail_read_bool = 0;
    h->fail_array_get = 0;
    h->fail_array_set = 0;
    h->fail_exist_save = 0;
    h->fail_time_now = 0;
    h->fail_random_max = 0;
    h->fail_passage_time = 0;
    h->fail_module_file_name = 0;
    h->exist_save_bad_out = 0;
    h->exist_save_calls = 0u;
    h->last_exist_save_slot = 0;
    h->time_now_calls = 0u;
    h->random_max_calls = 0u;
    h->passage_time_calls = 0u;
    h->module_file_name_calls = 0u;
    h->last_random_max = 0.0;
    h->last_module_arg = 0.0;
    h->last_passage_name[0] = '\0';
    h->find_calls = 0u;
    h->set_num_calls = 0u;
    h->set_str_calls = 0u;
    h->copy_calls = 0u;
    h->read_bool_calls = 0u;
    h->cache_get_calls = 0u;
    h->cache_put_calls = 0u;
    h->array_count_calls = 0u;
    h->array_get_calls = 0u;
    h->array_set_calls = 0u;
    h->writes = 0u;
}

static void th_bind(TestHost *h, T39FeHost *host, uint32_t cache_limit)
{
    memset(host, 0, sizeof(*host));
    host->ctx = h;
    host->find_var = th_find_var;
    host->set_num = th_set_num_cb;
    host->set_str = th_set_str_cb;
    host->copy_var = th_copy_var_cb;
    host->read_bool = th_read_bool;
    host->cache_get = th_cache_get;
    host->cache_put = th_cache_put;
    host->array_count = th_array_count_cb;
    host->array_get = th_array_get_cb;
    host->array_set = th_array_set_cb;
    host->exist_save = th_exist_save;
    host->time_now = th_time_now;
    host->random_max = th_random_max;
    host->passage_time = th_passage_time;
    host->module_file_name = th_module_file_name;
    host->cache_limit = cache_limit;
}

static T39FeResult eval_num_expect(TestHost *h, const T39FeHost *host,
                                   const char *stmt, double expected,
                                   unsigned expected_writes, const char *msg)
{
    T39FeResult r;
    int rc;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(host, stmt, &r);
    check(rc == 1, msg);
    check(r.status == T39_FE_OK, msg);
    check(r.value.type == T39_FE_NUMBER, msg);
    check(r.value.number == expected, msg);
    check(r.write_calls == expected_writes && h->writes == expected_writes,
          msg);
    return r;
}

static T39FeResult eval_bool_expect(TestHost *h, const T39FeHost *host,
                                    const char *stmt, int expected,
                                    unsigned expected_writes, const char *msg)
{
    T39FeResult r;
    int rc;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(host, stmt, &r);
    check(rc == 1, msg);
    check(r.status == T39_FE_OK, msg);
    check(r.value.type == T39_FE_BOOL, msg);
    check(r.value.boolean == (expected != 0 ? 1 : 0), msg);
    check(r.write_calls == expected_writes && h->writes == expected_writes,
          msg);
    return r;
}

static T39FeResult eval_str_expect(TestHost *h, const T39FeHost *host,
                                   const char *stmt, const char *expected,
                                   unsigned expected_writes, const char *msg)
{
    T39FeResult r;
    size_t expected_len = strlen(expected);
    int rc;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(host, stmt, &r);
    check(rc == 1, msg);
    check(r.status == T39_FE_OK, msg);
    check(r.value.type == T39_FE_STRING, msg);
    check(r.value.str_len == expected_len, msg);
    check(memcmp(r.value.string, expected, expected_len) == 0, msg);
    check(r.write_calls == expected_writes && h->writes == expected_writes,
          msg);
    return r;
}

static T39FeResult eval_fail_no_writes(TestHost *h, const T39FeHost *host,
                                       const char *stmt, const char *msg)
{
    T39FeResult r;
    int rc;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(host, stmt, &r);
    check(rc == 0, msg);
    check(r.status != T39_FE_OK, msg);
    check(r.write_calls == 0u, msg);
    check(h->set_num_calls == 0u && h->set_str_calls == 0u &&
          h->copy_calls == 0u, msg);
    check(h->writes == 0u, msg);
    return r;
}

static T39FeResult eval_parse_reject(TestHost *h, const T39FeHost *host,
                                     const char *stmt, const char *msg)
{
    T39FeResult r = eval_fail_no_writes(h, host, stmt, msg);
    check(h->find_calls == 0u, msg);
    check(h->read_bool_calls == 0u, msg);
    check(h->cache_get_calls == 0u, msg);
    check(h->cache_put_calls == 0u, msg);
    return r;
}

static void test_value_helpers(void)
{
    T39FeValue v;
    char *dummy = NULL;
    (void)dummy;

    t39_fe_value_init(NULL);
    t39_fe_value_number(NULL, 1.0);
    t39_fe_value_bool(NULL, 1);
    check(t39_fe_value_string(NULL, "x", 1u) == 0, "null string value rejected");
    check(t39_fe_value_string(&v, NULL, 1u) == 0, "null text rejected");
    check(t39_fe_value_string(&v, NULL, 0u) == 1 && v.type == T39_FE_STRING &&
          v.str_len == 0u && v.string[0] == '\0', "empty string helper");

    t39_fe_value_init(&v);
    check(v.type == T39_FE_NULL && t39_fe_value_truthy(&v) == 0,
          "null value falsey");
    check(t39_fe_value_truthy(NULL) == 0, "null pointer falsey");

    t39_fe_value_number(&v, 0.0);
    check(v.type == T39_FE_NUMBER && t39_fe_value_truthy(&v) == 0,
          "zero number falsey");
    t39_fe_value_number(&v, -0.5);
    check(t39_fe_value_truthy(&v) == 1, "nonzero number truthy");
    t39_fe_value_number(&v, 3.0);
    check(t39_fe_value_truthy(&v) == 1, "three number truthy");

    t39_fe_value_bool(&v, 0);
    check(v.type == T39_FE_BOOL && v.boolean == 0 &&
          t39_fe_value_truthy(&v) == 0, "false bool falsey");
    t39_fe_value_bool(&v, 7);
    check(v.boolean == 1 && t39_fe_value_truthy(&v) == 1,
          "nonzero bool normalized/truthy");

    check(t39_fe_value_string(&v, "", 0u) == 1 &&
          t39_fe_value_truthy(&v) == 0, "empty string falsey");
    check(t39_fe_value_string(&v, "0", 1u) == 1 &&
          t39_fe_value_truthy(&v) == 0, "string zero falsey");
    check(t39_fe_value_string(&v, "false", 5u) == 1 &&
          t39_fe_value_truthy(&v) == 0, "string false falsey");
    check(t39_fe_value_string(&v, "FALSE", 5u) == 1 &&
          t39_fe_value_truthy(&v) == 0, "string FALSE falsey");
    check(t39_fe_value_string(&v, "False", 5u) == 1 &&
          t39_fe_value_truthy(&v) == 1, "mixed case False truthy");
    check(t39_fe_value_string(&v, "true", 4u) == 1 &&
          t39_fe_value_truthy(&v) == 1, "string true truthy");
    check(t39_fe_value_string(&v, "abc", 3u) == 1 &&
          t39_fe_value_truthy(&v) == 1, "nonempty string truthy");
    {
        char long_text[T39_FE_STRING_CAP];
        memset(long_text, 'a', sizeof(long_text));
        check(t39_fe_value_string(&v, long_text, sizeof(long_text)) == 0,
              "over-cap string value rejected");
    }

    check(strcmp(t39_fe_status_name(T39_FE_OK), "ok") == 0, "status ok");
    check(strcmp(t39_fe_status_name(T39_FE_ERR_ARGUMENT), "argument") == 0,
          "status argument");
    check(strcmp(t39_fe_status_name(T39_FE_ERR_SYNTAX), "syntax") == 0,
          "status syntax");
    check(strcmp(t39_fe_status_name(T39_FE_ERR_UNSUPPORTED), "unsupported") == 0,
          "status unsupported");
    check(strcmp(t39_fe_status_name(T39_FE_ERR_FUNCTION_CALL),
                 "function_call") == 0, "status function call");
    check(strcmp(t39_fe_status_name(T39_FE_ERR_LIMIT), "limit") == 0,
          "status limit");
    check(strcmp(t39_fe_status_name(T39_FE_ERR_TYPE), "type") == 0,
          "status type");
    check(strcmp(t39_fe_status_name(T39_FE_ERR_VALUE), "value") == 0,
          "status value");
    check(strcmp(t39_fe_status_name(T39_FE_ERR_HOST), "host") == 0,
          "status host");
    check(strcmp(t39_fe_status_name(T39_FE_ERR_WRITE), "write") == 0,
          "status write");
    check(strcmp(t39_fe_status_name((T39FeStatus)99), "unknown") == 0,
          "status unknown");
}

static void test_arguments_and_limits(TestHost *h, const T39FeHost *host)
{
    T39FeResult r;
    char big[T39_FE_INPUT_CAP + 2u];
    char nested[128];
    char many[1024];
    size_t pos;
    int i;
    int rc;

    th_reset_counters(h);
    check(t39_fe_eval(NULL, "1", 1u, &r) == 0 &&
          r.status == T39_FE_ERR_ARGUMENT, "null host rejected");
    check(t39_fe_eval(host, NULL, 1u, &r) == 0 &&
          r.status == T39_FE_ERR_ARGUMENT, "null source rejected");
    check(t39_fe_eval(host, "1", 0u, &r) == 0 &&
          r.status == T39_FE_ERR_ARGUMENT, "empty source rejected");
    check(t39_fe_eval_cstr(host, NULL, &r) == 0 &&
          r.status == T39_FE_ERR_ARGUMENT, "null cstr rejected");

    memset(big, '1', sizeof(big));
    big[sizeof(big) - 1u] = '\0';
    check(t39_fe_eval(host, big, (size_t)T39_FE_INPUT_CAP + 1u, &r) == 0 &&
          r.status == T39_FE_ERR_LIMIT, "over-cap source rejected");
    check(h->writes == 0u, "over-cap source no writes");

    {
        static const char with_nul[] = {'1', '+', '\0', '2'};
        check(t39_fe_eval(host, with_nul, sizeof(with_nul), &r) == 0 &&
              r.status == T39_FE_ERR_SYNTAX, "embedded NUL rejected");
    }

    check(t39_fe_eval_cstr(host, "1+1", NULL) == 1,
          "null result pointer allowed on success");
    check(t39_fe_eval_cstr(host, "Bad()", NULL) == 0,
          "null result pointer allowed on failure");

    /* Depth limit. */
    memset(nested, 0, sizeof(nested));
    pos = 0u;
    for (i = 0; i < 40; ++i)
        nested[pos++] = '(';
    nested[pos++] = '1';
    for (i = 0; i < 40; ++i)
        nested[pos++] = ')';
    nested[pos] = '\0';
    rc = t39_fe_eval_cstr(host, nested, &r) == 0 &&
         r.status == T39_FE_ERR_LIMIT;
    check(rc, "deep parenthesis nesting rejected by limit");
    check(h->writes == 0u, "deep nesting zero writes");

    /* Node budget limit. */
    memset(many, 0, sizeof(many));
    pos = 0u;
    many[pos++] = '1';
    for (i = 0; i < 140 && pos + 3u < sizeof(many); ++i) {
        many[pos++] = '+';
        many[pos++] = '1';
    }
    many[pos] = '\0';
    rc = t39_fe_eval_cstr(host, many, &r) == 0 &&
         r.status == T39_FE_ERR_LIMIT;
    check(rc, "node budget rejected by limit");
    check(h->writes == 0u, "node budget zero writes");
}

static void test_literals_precedence(TestHost *h, const T39FeHost *host)
{
    (void)eval_num_expect(h, host, "1", 1.0, 0u, "integer literal");
    (void)eval_num_expect(h, host, "42", 42.0, 0u, "two digit literal");
    (void)eval_num_expect(h, host, "-17", -17.0, 0u, "negative literal");
    (void)eval_num_expect(h, host, "+5", 5.0, 0u, "unary plus");
    (void)eval_num_expect(h, host, "- -5", 5.0, 0u, "double unary minus");
    (void)eval_num_expect(h, host, "1.5", 1.5, 0u, "decimal literal");
    (void)eval_num_expect(h, host, "1.5 + 2.25", 3.75, 0u, "decimal add");
    (void)eval_num_expect(h, host, "1e2 + 3e1", 130.0, 0u, "exponent literal");
    (void)eval_num_expect(h, host, "2.5e-1", 0.25, 0u, "negative exponent");
    (void)eval_num_expect(h, host, "0e999", 0.0, 0u, "zero huge exponent");
    (void)eval_num_expect(h, host, "2 + 3 * 4", 14.0, 0u,
                          "multiplication precedence");
    (void)eval_num_expect(h, host, "(2 + 3) * 4", 20.0, 0u,
                          "parenthesized precedence");
    (void)eval_num_expect(h, host, "20 / 5 * 2", 8.0, 0u,
                          "left associative mul/div");
    (void)eval_num_expect(h, host, "20 / (5 * 2)", 2.0, 0u,
                          "parenthesized division");
    (void)eval_num_expect(h, host, "10 - 3 - 2", 5.0, 0u,
                          "left associative subtraction");
    (void)eval_num_expect(h, host, "10 % 3", 1.0, 0u, "modulo positive");
    (void)eval_num_expect(h, host, "-7 % 3", -1.0, 0u,
                          "modulo sign follows dividend");
    (void)eval_num_expect(h, host, "1 + 2 * 3 - 4 / 2", 5.0, 0u,
                          "mixed arithmetic precedence");
    (void)eval_num_expect(h, host, "2 * (3 + 4) * 5", 70.0, 0u,
                          "nested parenthesized arithmetic");
    (void)eval_num_expect(h, host, "100 / 10 / 5", 2.0, 0u,
                          "chained division left assoc");
    (void)eval_num_expect(h, host, "((((1))))", 1.0, 0u,
                          "nested parentheses");
    (void)eval_num_expect(h, host, "  ( 1 + 2 ) * 3 ;  ", 9.0, 0u,
                          "whitespace and trailing semicolon");
    (void)eval_num_expect(h, host, "2 + 3 % 2 * 4", 6.0, 0u,
                          "modulo/mul/add precedence");

    (void)eval_bool_expect(h, host, "true", 1, 0u, "true literal");
    (void)eval_bool_expect(h, host, "false", 0, 0u, "false literal");
    (void)eval_bool_expect(h, host, "!true", 0, 0u, "not true");
    (void)eval_bool_expect(h, host, "!false", 1, 0u, "not false");
    (void)eval_bool_expect(h, host, "!0", 1, 0u, "not zero");
    (void)eval_bool_expect(h, host, "!5", 0, 0u, "not nonzero");
    (void)eval_bool_expect(h, host, "!!5", 1, 0u, "double not");
    (void)eval_bool_expect(h, host, "!\"\"", 1, 0u, "not empty string");
    (void)eval_bool_expect(h, host, "!\"false\"", 1, 0u,
                           "not string false");
    (void)eval_bool_expect(h, host, "!\"abc\"", 0, 0u,
                           "not nonempty string");

    (void)eval_str_expect(h, host, "\"hello\"", "hello", 0u,
                          "quoted string literal");
    (void)eval_str_expect(h, host, "\"\"", "", 0u, "empty quoted string");
    (void)eval_str_expect(h, host, "\"a\\nb\\tc\\\"d\\\\e\"",
                          "a\nb\tc\"d\\e", 0u, "quoted string escapes");
    (void)eval_str_expect(h, host, "\"false\"", "false", 0u,
                          "quoted false string");
    (void)eval_str_expect(h, host, "\"123\"", "123", 0u,
                          "numeric-looking string");

    (void)eval_bool_expect(h, host, "2 == 2", 1, 0u, "numeric eq true");
    (void)eval_bool_expect(h, host, "2 != 2", 0, 0u, "numeric ne false");
    (void)eval_bool_expect(h, host, "1 < 2", 1, 0u, "numeric lt");
    (void)eval_bool_expect(h, host, "2 < 1", 0, 0u, "numeric lt false");
    (void)eval_bool_expect(h, host, "2 <= 2", 1, 0u, "numeric le");
    (void)eval_bool_expect(h, host, "2 >= 3", 0, 0u, "numeric ge false");
    (void)eval_bool_expect(h, host, "3 > 2", 1, 0u, "numeric gt");
    (void)eval_bool_expect(h, host, "3 >= 3", 1, 0u, "numeric ge true");
    (void)eval_bool_expect(h, host, "\"abc\" == \"abc\"", 1, 0u,
                           "string eq");
    (void)eval_bool_expect(h, host, "\"abc\" != \"abd\"", 1, 0u,
                           "string ne");
    (void)eval_bool_expect(h, host, "\"abc\" < \"abd\"", 1, 0u,
                           "string lt");
    (void)eval_bool_expect(h, host, "\"abd\" > \"abc\"", 1, 0u,
                           "string gt");
    (void)eval_bool_expect(h, host, "\"ab\" < \"abc\"", 1, 0u,
                           "string prefix ordering");
    (void)eval_bool_expect(h, host, "\"abc\" <= \"abc\"", 1, 0u,
                           "string le");
    (void)eval_bool_expect(h, host, "true == true", 1, 0u, "bool eq");
    (void)eval_bool_expect(h, host, "true != false", 1, 0u, "bool ne");
    (void)eval_bool_expect(h, host, "false < true", 1, 0u, "bool ordering");
    (void)eval_bool_expect(h, host, "true >= true", 1, 0u, "bool ge");
    (void)eval_bool_expect(h, host, "true == 1", 1, 0u,
                           "mixed bool/number eq coerces to numeric");
    (void)eval_bool_expect(h, host, "true != 1", 0, 0u,
                           "mixed bool/number ne coerces to numeric");
    (void)eval_bool_expect(h, host, "\"a\" == 1", 0, 0u,
                           "mixed string/number eq nonnumeric string zero");
    (void)eval_bool_expect(h, host, "\"12\" == 12", 1, 0u,
                           "mixed string/number eq numeric string");
    (void)eval_bool_expect(h, host, "12 == \"12abc\"", 1, 0u,
                           "mixed string/number eq strtol prefix");
    (void)eval_bool_expect(h, host, "\"-5\" != -4", 1, 0u,
                           "mixed string/number ne signed");

    (void)eval_bool_expect(h, host, "true && true", 1, 0u, "and true");
    (void)eval_bool_expect(h, host, "true && false", 0, 0u, "and false");
    (void)eval_bool_expect(h, host, "false && true", 0, 0u, "and left false");
    (void)eval_bool_expect(h, host, "false || false", 0, 0u, "or false");
    (void)eval_bool_expect(h, host, "false || true", 1, 0u, "or true");
    (void)eval_bool_expect(h, host, "!false && true", 1, 0u,
                           "not with and precedence");
    (void)eval_bool_expect(h, host, "false || true && false", 0, 0u,
                           "and binds tighter than or");
    (void)eval_bool_expect(h, host, "(false || true) && true", 1, 0u,
                           "parenthesized logical");
    (void)eval_bool_expect(h, host, "1 < 2 && 3 > 2", 1, 0u,
                           "comparison with logical");
    (void)eval_bool_expect(h, host, "1 == 2 || 2 == 2", 1, 0u,
                           "equality or equality");

    /* Semantic errors must not invoke write callbacks. */
    (void)eval_fail_no_writes(h, host, "1 / 0", "division by zero rejected");
    (void)eval_fail_no_writes(h, host, "1 % 0", "modulo by zero rejected");
    (void)eval_fail_no_writes(h, host, "1 / (2 - 2)",
                              "computed zero divisor rejected");
    (void)eval_fail_no_writes(h, host, "1e308 * 10",
                              "arithmetic overflow rejected");
    (void)eval_parse_reject(h, host, "1e309", "literal overflow rejected");
    {
        char huge[320];
        memset(huge, '9', 310u);
        huge[310] = '\0';
        (void)eval_parse_reject(h, host, huge,
                                "huge integer literal rejected");
    }
    (void)eval_bool_expect(h, host, "true < 1", 0, 0u,
                           "bool relational coerces to numeric");
    (void)eval_num_expect(h, host, "true + 1", 2.0, 0u,
                          "bool arithmetic coerces to numeric");
    (void)eval_fail_no_writes(h, host, "\"a\" - \"b\"",
                              "string subtraction type rejected");
    (void)eval_str_expect(h, host, "\"a\" + 1", "a1", 0u,
                          "mixed string/number add concatenates");
    (void)eval_str_expect(h, host, "1 + \"a\"", "1a", 0u,
                          "mixed number/string add concatenates");
    (void)eval_str_expect(h, host, "\"a\" + true", "a1", 0u,
                          "string plus bool concatenates integer");
    (void)eval_str_expect(h, host, "false + \"x\"", "0x", 0u,
                          "bool plus string concatenates integer");
    (void)eval_fail_no_writes(h, host, "\"1\" < 2",
                              "mixed relational string/number fails closed");
    (void)eval_fail_no_writes(h, host, "true && (1 / 0)",
                              "executed short-circuit rhs error rejected");
    (void)eval_fail_no_writes(h, host, "false || (1 / 0)",
                              "executed or rhs error rejected");
    (void)eval_parse_reject(h, host, "false && MissingCall()",
                            "call in skipped branch rejected");
    (void)eval_parse_reject(h, host, "true || MissingCall()",
                            "call in skipped or branch rejected");
    {
        T39FeResult r = eval_bool_expect(h, host, "false && (1 / 0)", 0, 0u,
                                         "short-circuit and skips division");
        check(r.find_var_calls == 0u && r.read_bool_calls == 0u,
              "short-circuit and skips rhs reads");
    }
    {
        T39FeResult r = eval_bool_expect(h, host, "true || (1 / 0)", 1, 0u,
                                         "short-circuit or skips division");
        check(r.find_var_calls == 0u && r.read_bool_calls == 0u,
              "short-circuit or skips rhs reads");
    }
    {
        T39FeResult r = eval_bool_expect(h, host, "false && $missing", 0, 0u,
                                         "short-circuit and skips missing var");
        check(r.find_var_calls == 0u && r.read_bool_calls == 0u,
              "short-circuit and skips missing read");
    }
    {
        T39FeResult r = eval_bool_expect(h, host, "true || $missing", 1, 0u,
                                         "short-circuit or skips missing var");
        check(r.find_var_calls == 0u && r.read_bool_calls == 0u,
              "short-circuit or skips missing read");
    }
}

static void test_assignments(TestHost *h, const T39FeHost *host)
{
    T39FeResult r;
    TestVar *v;

    th_init(h);
    r = eval_num_expect(h, host, "$a = 42", 42.0, 1u, "number assignment");
    check(h->set_num_calls == 1u && h->find_calls == 0u,
          "number assignment callback shape");
    v = th_find_var_ptr(h, "$a");
    check(v != NULL && v->value.type == T39_FE_NUMBER &&
          v->value.number == 42.0, "number assignment stored");
    (void)r;

    (void)eval_num_expect(h, host, "#b = -7.5", -7.5, 1u,
                          "hash sigil decimal assignment");
    v = th_find_var_ptr(h, "#b");
    check(v != NULL && v->value.number == -7.5, "hash sigil stored");

    (void)eval_num_expect(h, host, "bare = 3", 3.0, 1u,
                          "bare identifier assignment");
    v = th_find_var_ptr(h, "bare");
    check(v != NULL && v->value.number == 3.0, "bare identifier stored");

    th_set_str(h, "$srcs", "hello");
    (void)eval_str_expect(h, host, "$dsts = $srcs", "hello", 1u,
                          "string variable copy");
    check(h->copy_calls == 1u && h->set_str_calls == 0u &&
          h->set_num_calls == 0u, "string copy uses copy_var");
    v = th_find_var_ptr(h, "$dsts");
    check(v != NULL && v->value.type == T39_FE_STRING &&
          strcmp(v->value.string, "hello") == 0, "string copy stored exactly");

    th_set_num(h, "$srcn", 11.25);
    (void)eval_num_expect(h, host, "$dstn = $srcn", 11.25, 1u,
                          "numeric variable copy");
    check(h->copy_calls == 1u && h->set_num_calls == 0u,
          "numeric copy uses copy_var");

    th_set_bool(h, "$srcb", 1);
    (void)eval_bool_expect(h, host, "$dstb = $srcb", 1, 1u,
                           "bool variable copy preserves type");
    check(h->copy_calls == 1u, "bool copy uses copy_var");

    th_set_str(h, "$self", "same");
    (void)eval_str_expect(h, host, "$self = $self", "same", 1u,
                          "self copy succeeds");
    check(h->copy_calls == 1u, "self copy callback");

    (void)eval_num_expect(h, host, "$p = ($srcn)", 11.25, 1u,
                          "parenthesized copy uses copy_var");
    check(h->copy_calls == 1u, "parenthesized copy callback");

    r = eval_bool_expect(h, host, "$flag = true", 1, 1u,
                         "bool literal assignment result");
    (void)r;
    check(h->set_num_calls == 1u, "bool assignment uses set_num");
    v = th_find_var_ptr(h, "$flag");
    check(v != NULL && v->value.type == T39_FE_NUMBER &&
          v->value.number == 1.0, "bool true stored as numeric one");

    (void)eval_bool_expect(h, host, "$flag = false", 0, 1u,
                           "bool false assignment result");
    v = th_find_var_ptr(h, "$flag");
    check(v != NULL && v->value.number == 0.0, "bool false stored as zero");

    (void)eval_str_expect(h, host, "$s = \"a\\tb\"", "a\tb", 1u,
                          "string literal assignment");
    check(h->set_str_calls == 1u && h->set_num_calls == 0u &&
          h->copy_calls == 0u, "string assignment uses set_str");
    v = th_find_var_ptr(h, "$s");
    check(v != NULL && v->value.type == T39_FE_STRING &&
          v->value.str_len == 3u && memcmp(v->value.string, "a\tb", 3u) == 0,
          "string assignment stored with exact length");

    (void)eval_num_expect(h, host, "$x = 1 + 2 * 3", 7.0, 1u,
                          "expression assignment");
    v = th_find_var_ptr(h, "$x");
    check(v != NULL && v->value.number == 7.0, "expression assignment stored");

    /* Compound assignments. */
    th_set_num(h, "$n", 10.0);
    (void)eval_num_expect(h, host, "$n += 5", 15.0, 1u, "plus equals");
    check(th_find_var_ptr(h, "$n")->value.number == 15.0,
          "plus equals stored");
    check(h->set_num_calls == 1u && h->find_calls == 1u,
          "compound read/write callback shape");
    (void)eval_num_expect(h, host, "$n -= 3", 12.0, 1u, "minus equals");
    (void)eval_num_expect(h, host, "$n *= 4", 48.0, 1u, "times equals");
    (void)eval_num_expect(h, host, "$n /= 6", 8.0, 1u, "divide equals");
    check(th_find_var_ptr(h, "$n")->value.number == 8.0,
          "compound chain stored");
    th_set_num(h, "$rhs", 4.0);
    (void)eval_num_expect(h, host, "$n /= $rhs", 2.0, 1u,
                          "compound with variable rhs");

    th_set_num(h, "$z", 5.0);
    (void)eval_fail_no_writes(h, host, "$z /= 0", "compound zero divisor");
    check(th_find_var_ptr(h, "$z")->value.number == 5.0,
          "failed compound preserves value");
    (void)eval_fail_no_writes(h, host, "$z /= 0.0",
                              "compound zero divisor decimal");
    th_set_str(h, "$z", "5");
    (void)eval_str_expect(h, host, "$z += 2", "52", 1u,
                          "compound string plus number concatenates");
    (void)eval_str_expect(h, host, "$z += true", "521", 1u,
                          "compound string plus bool concatenates");
    th_set_num(h, "$z", 5.0);
    (void)eval_str_expect(h, host, "$z += \"x\"", "5x", 1u,
                          "compound number plus string concatenates");
    th_set_num(h, "$z", 5.0);
    (void)eval_num_expect(h, host, "$z += true", 6.0, 1u,
                          "compound number plus bool coerces to numeric");
    th_set_num(h, "$z", 5.0);
    (void)eval_fail_no_writes(h, host, "$missing += 1",
                              "compound missing lhs rejected");
    (void)eval_num_expect(h, host, "$missing = $gone", 0.0, 1u,
                          "missing copy source assigns numeric zero");
    check(h->copy_calls == 0u && h->set_num_calls == 1u,
          "missing source never calls copy_var");
    check(th_find_var_ptr(h, "$missing") != NULL &&
          th_find_var_ptr(h, "$missing")->value.type == T39_FE_NUMBER &&
          th_find_var_ptr(h, "$missing")->value.number == 0.0,
          "missing copy source writes numeric zero");
    (void)eval_parse_reject(h, host, "$z %= 2",
                            "percent equals is unsupported");
    {
        /* $z must remain 5 after all failed compound attempts. */
        check(th_find_var_ptr(h, "$z")->value.number == 5.0,
              "all failed compounds preserve lhs");
    }

    /* Increment/decrement statements. */
    th_set_num(h, "$i", 5.0);
    (void)eval_num_expect(h, host, "$i++", 5.0, 1u, "postfix increment result");
    check(th_find_var_ptr(h, "$i")->value.number == 6.0,
          "postfix increment stored");
    check(h->set_num_calls == 1u, "postfix increment write count");
    (void)eval_num_expect(h, host, "++$i", 7.0, 1u, "prefix increment result");
    check(th_find_var_ptr(h, "$i")->value.number == 7.0,
          "prefix increment stored");
    (void)eval_num_expect(h, host, "$i--", 7.0, 1u,
                          "postfix decrement result old");
    check(th_find_var_ptr(h, "$i")->value.number == 6.0,
          "postfix decrement stored");
    (void)eval_num_expect(h, host, "--$i", 5.0, 1u,
                          "prefix decrement result new");
    check(th_find_var_ptr(h, "$i")->value.number == 5.0,
          "prefix decrement stored");
    (void)eval_num_expect(h, host, "$i++ ;", 5.0, 1u,
                          "postfix increment semicolon");
    check(th_find_var_ptr(h, "$i")->value.number == 6.0,
          "postfix semicolon stored");
    (void)eval_num_expect(h, host, " ++$i ; ", 7.0, 1u,
                          "prefix increment whitespace");
    check(th_find_var_ptr(h, "$i")->value.number == 7.0,
          "prefix whitespace stored");

    (void)eval_fail_no_writes(h, host, "$absent++",
                              "increment missing rejected");
    th_set_str(h, "$is", "text");
    (void)eval_fail_no_writes(h, host, "$is++",
                              "increment string rejected");
    th_set_bool(h, "$ib", 1);
    (void)eval_fail_no_writes(h, host, "++$ib",
                              "increment bool rejected");
    th_set_num(h, "$imax", DBL_MAX);
    (void)eval_fail_no_writes(h, host, "$imax *= 2",
                              "compound overflow rejected");
    check(th_find_var_ptr(h, "$imax")->value.number == DBL_MAX,
          "compound overflow preserves value");

    (void)eval_parse_reject(h, host, "$a = $i++",
                            "embedded postfix increment rejected");
    (void)eval_parse_reject(h, host, "$a = ++$i",
                            "embedded prefix increment rejected");
    (void)eval_parse_reject(h, host, "($i++)",
                            "parenthesized postfix rejected");
    (void)eval_parse_reject(h, host, "++$i + 1",
                            "post-increment trailing operator rejected");
    (void)eval_parse_reject(h, host, "$a = $b = 1",
                            "chained assignment rejected");
    (void)eval_parse_reject(h, host, "$a = ($b = 1)",
                            "parenthesized assignment rejected");
    (void)eval_parse_reject(h, host, "true = false",
                            "bool literal assignment target rejected");
    (void)eval_parse_reject(h, host, "1++",
                            "literal increment rejected");
}

static void test_fail_closed_syntax(TestHost *h, const T39FeHost *host)
{
    th_init(h);
    th_set_num(h, "$keep", 99.0);

    (void)eval_parse_reject(h, host, "SetTextEXH()",
                            "zero-arg function call rejected");
    (void)eval_parse_reject(h, host, "$x = Foo(1)",
                            "assignment function call rejected");
    (void)eval_parse_reject(h, host, "Foo ( 1 )",
                            "spaced function call rejected");
    (void)eval_parse_reject(h, host, "$x = foo(1) + 2",
                            "function call inside arithmetic rejected");
    (void)eval_parse_reject(h, host, "$x = 1 + foo(2)",
                            "rhs function call rejected");
    (void)eval_parse_reject(h, host, "if ($keep)",
                            "if statement rejected");
    (void)eval_parse_reject(h, host, "while ($keep)",
                            "while statement rejected");
    (void)eval_parse_reject(h, host, "return",
                            "return is not read as a variable-only write");
    (void)eval_parse_reject(h, host, "$x = $obj.field",
                            "member access rejected");
    (void)eval_parse_reject(h, host, "$x = $arr [0]",
                            "spaced index access rejected");
    (void)eval_parse_reject(h, host, "$x = a ? b : c",
                            "ternary rejected");
    (void)eval_parse_reject(h, host, "$x = 1 & 2",
                            "bitwise and rejected");
    (void)eval_parse_reject(h, host, "$x = 1 | 2",
                            "bitwise or rejected");
    (void)eval_parse_reject(h, host, "$x = ~1",
                            "bitwise not rejected");
    (void)eval_parse_reject(h, host, "$x = 1 ^ 2",
                            "bitwise xor rejected");
    (void)eval_parse_reject(h, host, "$x = 1 << 2",
                            "shift rejected");
    (void)eval_parse_reject(h, host, "$x = 1 = 2",
                            "assignment in rhs rejected");
    (void)eval_parse_reject(h, host, "Foo(1); $x = 2",
                            "multiple statements rejected");
    (void)eval_parse_reject(h, host, "$x = 1; $y = 2",
                            "two assignments rejected");
    (void)eval_parse_reject(h, host, ";",
                            "empty semicolon statement rejected");
    (void)eval_parse_reject(h, host, "   ",
                            "whitespace-only statement rejected");
    (void)eval_parse_reject(h, host, "()",
                            "empty parentheses rejected");
    (void)eval_parse_reject(h, host, "(1 + 2",
                            "unclosed parenthesis rejected");
    (void)eval_parse_reject(h, host, "1 + 2)",
                            "extra closing parenthesis rejected");
    (void)eval_parse_reject(h, host, "$x =",
                            "missing rhs rejected");
    (void)eval_parse_reject(h, host, "$x == ",
                            "missing comparison rhs rejected");
    (void)eval_parse_reject(h, host, "1 +",
                            "trailing operator rejected");
    (void)eval_parse_reject(h, host, "1 2",
                            "adjacent literals rejected");
    (void)eval_parse_reject(h, host, "$x = \"abc",
                            "unterminated string rejected");
    (void)eval_parse_reject(h, host, "$x = \"a\nb\"",
                            "newline in string rejected");
    (void)eval_parse_reject(h, host, "$x = \"a\\q\"",
                            "unknown string escape rejected");
    (void)eval_str_expect(h, host, "$x = \"a$b\"", "a$b", 1u,
                          "literal dollar in quoted string");
    (void)eval_str_expect(h, host, "$x = \"a#b\"", "a#b", 1u,
                          "literal hash in quoted string");
    (void)eval_str_expect(h, host, "$x = \"a@b\"", "a@b", 1u,
                          "literal at marker in quoted string");
    (void)eval_parse_reject(h, host, "$x = 1.",
                            "bare decimal point rejected");
    (void)eval_parse_reject(h, host, "$x = .5",
                            "leading decimal point rejected");
    (void)eval_parse_reject(h, host, "$x = 1e",
                            "incomplete exponent rejected");
    (void)eval_parse_reject(h, host, "$x = 0x10",
                            "hex literal rejected");
    (void)eval_parse_reject(h, host, "$x = 1 // comment",
                            "line comment rejected");
    (void)eval_parse_reject(h, host, "$",
                            "sigil without name rejected");
    (void)eval_parse_reject(h, host, "#",
                            "hash sigil without name rejected");
    (void)eval_parse_reject(h, host, "foo(1) + bar(2)",
                            "two calls rejected");
    (void)eval_parse_reject(h, host, "$x = 1, 2",
                            "comma operator rejected");
    (void)eval_parse_reject(h, host, "$x = [1]",
                            "array literal rejected");
    (void)eval_parse_reject(h, host, "$x = {1}",
                            "brace literal rejected");
    (void)eval_parse_reject(h, host, "$x = %1",
                            "stray percent rejected");

    {
        char long_name[T39_FE_NAME_CAP + 8u];
        size_t i;
        long_name[0] = '$';
        for (i = 1u; i < sizeof(long_name) - 1u; ++i)
            long_name[i] = 'a';
        long_name[sizeof(long_name) - 1u] = '\0';
        (void)eval_parse_reject(h, host, long_name,
                                "over-cap variable name rejected");
    }
    {
        char long_string[T39_FE_STRING_CAP + 32u];
        size_t i;
        long_string[0] = '"';
        for (i = 1u; i < (size_t)T39_FE_STRING_CAP + 8u; ++i)
            long_string[i] = 'x';
        long_string[(size_t)T39_FE_STRING_CAP + 8u] = '"';
        long_string[(size_t)T39_FE_STRING_CAP + 9u] = '\0';
        (void)eval_parse_reject(h, host, long_string,
                                "over-cap string literal rejected");
    }

    check(th_find_var_ptr(h, "$keep")->value.number == 99.0,
          "fail-closed suite preserves host state");
}

static void test_host_contract_and_validate(TestHost *h, const T39FeHost *host)
{
    T39FeResult r;
    T39FeHost partial;
    TestVar *v;
    int rc;

    th_init(h);
    th_bind(h, &partial, 0u);
    th_set_num(h, "$x", 10.0);
    th_set_str(h, "$src", "copy");
    th_set_bool(h, "$flag", 1);

    /* Validation is read-only and must not call write callbacks. */
    th_reset_counters(h);
    rc = t39_fe_validate(host, "$x = 1 + 2", strlen("$x = 1 + 2"), &r);
    check(rc == 1 && r.status == T39_FE_OK, "validate assignment ok");
    check(r.value.type == T39_FE_NUMBER && r.value.number == 3.0,
          "validate assignment result");
    check(r.write_calls == 0u && h->set_num_calls == 0u &&
          h->writes == 0u, "validate number assignment no write");
    check(th_find_var_ptr(h, "$x")->value.number == 10.0,
          "validate keeps host value");

    th_reset_counters(h);
    rc = t39_fe_validate(host, "$x = \"abc\"", strlen("$x = \"abc\""), &r);
    check(rc == 1 && r.status == T39_FE_OK &&
          r.value.type == T39_FE_STRING, "validate string assignment ok");
    check(r.write_calls == 0u && h->set_str_calls == 0u && h->writes == 0u,
          "validate string assignment no write");

    th_reset_counters(h);
    rc = t39_fe_validate(host, "$dst = $src", strlen("$dst = $src"), &r);
    check(rc == 1 && r.status == T39_FE_OK &&
          r.value.type == T39_FE_STRING, "validate copy ok");
    check(r.write_calls == 0u && h->copy_calls == 0u && h->writes == 0u,
          "validate copy no write");
    check(r.find_var_calls >= 1u, "validate copy reads source");
    check(th_find_var_ptr(h, "$dst") == NULL, "validate did not create dst");

    th_reset_counters(h);
    rc = t39_fe_validate(host, "$x += 5", strlen("$x += 5"), &r);
    check(rc == 1 && r.value.number == 15.0, "validate compound ok");
    check(r.write_calls == 0u && h->set_num_calls == 0u && h->writes == 0u,
          "validate compound no write");
    check(th_find_var_ptr(h, "$x")->value.number == 10.0,
          "validate compound keeps value");

    th_reset_counters(h);
    rc = t39_fe_validate(host, "$x++", strlen("$x++"), &r);
    check(rc == 1 && r.value.number == 10.0, "validate postfix ok");
    check(r.write_calls == 0u && h->writes == 0u, "validate postfix no write");

    th_reset_counters(h);
    rc = t39_fe_validate(host, "Bad()", strlen("Bad()"), &r);
    check(rc == 0 && r.status == T39_FE_ERR_FUNCTION_CALL,
          "validate call rejected");
    check(strcmp(r.call_name, "Bad") == 0,
          "validate call captures callee name");
    check(r.write_calls == 0u && h->writes == 0u && h->find_calls == 0u,
          "validate unsupported zero side effects");

    th_reset_counters(h);
    rc = t39_fe_validate(host, "$x /= 0", strlen("$x /= 0"), &r);
    check(rc == 0 && r.status == T39_FE_ERR_VALUE,
          "validate division edge rejected");
    check(r.write_calls == 0u && h->writes == 0u,
          "validate edge no write");

    /* Host read failures. */
    th_reset_counters(h);
    h->fail_find = 1;
    rc = t39_fe_eval_cstr(host, "$x + 1", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST, "find_var failure status");
    check(r.write_calls == 0u && h->writes == 0u, "find_var failure no write");

    th_reset_counters(h);
    h->fail_read_bool = 1;
    rc = t39_fe_eval_cstr(host, "$flag && true", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST,
          "read_bool failure status");
    check(r.write_calls == 0u && h->writes == 0u,
          "read_bool failure no write");

    /* Host write failures. */
    th_reset_counters(h);
    h->fail_set_num = 1;
    rc = t39_fe_eval_cstr(host, "$x = 123", &r);
    check(rc == 0 && r.status == T39_FE_ERR_WRITE,
          "set_num failure status");
    check(r.write_calls == 1u && h->set_num_calls == 1u && h->writes == 0u,
          "set_num failure callback counted");
    check(th_find_var_ptr(h, "$x")->value.number == 10.0,
          "set_num failure leaves value");

    th_reset_counters(h);
    h->fail_set_str = 1;
    rc = t39_fe_eval_cstr(host, "$x = \"no\"", &r);
    check(rc == 0 && r.status == T39_FE_ERR_WRITE,
          "set_str failure status");
    check(r.write_calls == 1u && h->set_str_calls == 1u && h->writes == 0u,
          "set_str failure callback counted");
    check(th_find_var_ptr(h, "$x")->value.number == 10.0,
          "set_str failure leaves value");

    th_reset_counters(h);
    h->fail_copy = 1;
    rc = t39_fe_eval_cstr(host, "$dst = $src", &r);
    check(rc == 0 && r.status == T39_FE_ERR_WRITE, "copy failure status");
    check(r.write_calls == 1u && h->copy_calls == 1u && h->writes == 0u,
          "copy failure callback counted");
    check(th_find_var_ptr(h, "$dst") == NULL, "copy failure leaves dst absent");

    /* Missing host callbacks. */
    partial = *host;
    partial.set_num = NULL;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(&partial, "$x = 1", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST,
          "missing set_num callback rejected");
    check(r.write_calls == 0u && h->writes == 0u,
          "missing set_num zero writes");

    partial = *host;
    partial.set_str = NULL;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(&partial, "$x = \"a\"", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST,
          "missing set_str callback rejected");
    check(r.write_calls == 0u, "missing set_str zero writes");

    partial = *host;
    partial.copy_var = NULL;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(&partial, "$dst = $src", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST,
          "missing copy_var callback rejected");
    check(r.write_calls == 0u, "missing copy_var zero writes");

    partial = *host;
    partial.read_bool = NULL;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(&partial, "$flag && true", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST,
          "missing read_bool callback rejected");
    check(r.write_calls == 0u, "missing read_bool zero writes");

    partial = *host;
    partial.find_var = NULL;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(&partial, "$x + 1", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST,
          "missing find_var callback rejected");
    check(r.write_calls == 0u, "missing find_var zero writes");

    /* Invalid host value type is rejected during the dry-run plan. */
    v = th_ensure_var(h, "$badtype");
    if (v != NULL) {
        t39_fe_value_init(&v->value);
        v->value.type = (T39FeType)99;
    }
    (void)eval_fail_no_writes(h, host, "$dst = $badtype + 1",
                              "invalid host value type rejected");

    /* Successful host contract smoke after failures. */
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(host, "$x = 5", &r);
    check(rc == 1 && th_find_var_ptr(h, "$x")->value.number == 5.0,
          "host usable after failure suite");
}

static void test_cache(TestHost *h, const T39FeHost *host)
{
    T39FeHost limit_host;
    T39FeResult r;
    T39FeValue cached;

    th_init(h);
    th_set_num(h, "$a", 1.0);
    th_set_num(h, "$b", 2.0);
    th_set_num(h, "$c", 3.0);
    th_set_num(h, "$d", 4.0);
    th_set_bool(h, "$flag", 1);

    r = eval_num_expect(h, host, "$a + $a * $a + $a", 3.0, 0u,
                        "repeated variable arithmetic");
    check(r.find_var_calls == 1u && h->find_calls == 1u,
          "same variable found once per call");
    check(r.cache_misses == 1u && r.cache_hits >= 2u,
          "per-call cache serves repeated lookups");

    r = eval_num_expect(h, host, "$a + $b + $a + $b", 6.0, 0u,
                        "two variables with reuse");
    check(r.find_var_calls == 2u && h->find_calls == 2u,
          "each distinct variable found once");
    check(r.cache_misses == 2u && r.cache_hits == 2u,
          "two-entry cache hit/miss counts");

    r = eval_bool_expect(h, host, "$flag && $flag && $flag", 1, 0u,
                         "bool variable repeated");
    check(r.read_bool_calls == 1u && h->read_bool_calls == 1u,
          "read_bool cached within call");
    check(r.find_var_calls == 0u, "bool context uses read_bool not find_var");
    check(r.cache_misses == 1u && r.cache_hits == 2u,
          "bool cache counts");

    r = eval_bool_expect(h, host, "!$flag || $flag", 1, 0u,
                         "bool cache across operators");
    check(r.read_bool_calls == 1u && r.cache_hits == 1u,
          "bool cache hit across operators");

    r = eval_bool_expect(h, host, "!$missing_flag", 1, 0u,
                         "missing bool variable defaults false via host");
    check(r.read_bool_calls == 1u && r.find_var_calls == 0u,
          "missing bool used read_bool");

    th_bind(h, &limit_host, 0u);
    th_init(h);
    th_set_num(h, "$a", 1.0);
    th_set_num(h, "$b", 2.0);
    th_set_num(h, "$c", 3.0);
    th_set_num(h, "$d", 4.0);
    th_set_bool(h, "$flag", 1);

    r = eval_num_expect(h, host, "$a + $b + $a + $c + $c + $c", 13.0, 0u,
                        "default cache expression");
    check(r.find_var_calls == 3u && r.cache_misses == 3u &&
          r.cache_hits == 3u, "default cache capacity handles three vars");

    limit_host.cache_limit = 2u;
    r = eval_num_expect(h, &limit_host, "$a + $b + $a + $c + $c + $c",
                        13.0, 0u, "bounded cache expression");
    check(r.find_var_calls == 5u && r.cache_misses == 5u &&
          r.cache_hits == 1u, "cache_limit two bounds stored entries");
    check(r.find_var_calls == h->find_calls, "host find calls match result");

    limit_host.cache_limit = 1000u;
    r = eval_num_expect(h, &limit_host, "$a + $b + $a + $b", 6.0, 0u,
                        "over-large cache limit clamped");
    check(r.find_var_calls == 2u && r.cache_hits == 2u,
          "clamped cache still works");

    /* Host cache hooks and bounded local cache cooperation. */
    th_reset_counters(h);
    h->hcache_enabled = 1;
    h->hcache_count = 0u;
    t39_fe_value_number(&cached, 100.0);
    th_preload_cache(h, "$a", &cached);

    r = eval_num_expect(h, host, "$a + $b", 102.0, 0u,
                        "host cache_get supplies preloaded value");
    check(r.find_var_calls == 1u && h->find_calls == 1u,
          "host cache hit avoids find_var");
    check(r.cache_get_calls == 2u && h->cache_get_calls == 2u,
          "cache_get called for local misses");
    check(r.cache_put_calls == 1u && h->cache_put_calls == 1u,
          "cache_put called after fresh find_var");
    check(r.cache_hits == 1u && r.cache_misses == 1u,
          "host cache hit/miss stats");

    /* An invalid value from the host cache fails closed. */
    h->hcache_count = 0u;
    t39_fe_value_init(&cached);
    cached.type = (T39FeType)77;
    th_preload_cache(h, "$a", &cached);
    (void)eval_fail_no_writes(h, host, "$a = $a + 1",
                              "invalid host cache value rejected");
    h->hcache_enabled = 0;
    h->hcache_count = 0u;
}

static void test_string_concat_and_multibyte(TestHost *h,
                                              const T39FeHost *host)
{
    T39FeResult r;
    TestVar *v;
    char stmt[128];
    char over[T39_FE_INPUT_CAP + 8u];
    size_t pos;
    size_t i;
    int rc;

    th_init(h);
    th_bind(h, (T39FeHost *)host, 0u);

    /* Literal $/#/@ bytes in quoted strings (no interpolation). */
    (void)eval_str_expect(h, host, "\"a$b#c@d\"", "a$b#c@d", 0u,
                          "literal special bytes in quoted string");
    (void)eval_str_expect(h, host,
                          "\"cg/sys/skip/skip-%03d.jpg#5\"",
                          "cg/sys/skip/skip-%03d.jpg#5", 0u,
                          "path literal with hash");
    (void)eval_str_expect(h, host, "\"  Version $Revision: 28 $\"",
                          "  Version $Revision: 28 $", 0u,
                          "literal revision string");
    (void)eval_str_expect(h, host, "\"a$b\\n#c\\t@d\"",
                          "a$b\n#c\t@d", 0u,
                          "escapes mixed with literal specials");
    (void)eval_str_expect(h, host, "$lit = \"@->\"", "@->", 1u,
                          "assign literal at marker");

    /* String + string concatenation, including chained and variable forms. */
    (void)eval_str_expect(h, host, "\"ab\" + \"cd\"", "abcd", 0u,
                          "string literal concatenation");
    (void)eval_str_expect(h, host, "\"\" + \"x\" + \"\"", "x", 0u,
                          "empty string concatenation");
    th_set_str(h, "$GameName", "ma00_000");
    th_set_str(h, "$GameName2", "ma00_000_MAIN");
    (void)eval_str_expect(h, host, "$GameName2 = $GameName + \"_MAIN\"",
                          "ma00_000_MAIN", 1u,
                          "string variable concatenation assignment");
    check(h->set_str_calls == 1u && h->copy_calls == 0u,
          "string concat assignment uses set_str");
    (void)eval_str_expect(h, host,
                          "$hoge = \"nss/\" + $GameName + \"->\" + $GameName2",
                          "nss/ma00_000->ma00_000_MAIN", 1u,
                          "chained string concat assignment");
    (void)eval_bool_expect(h, host,
                           "$hoge == \"nss/\" + $GameName + \"->\" + $GameName2",
                           1, 0u, "string concat comparison");
    (void)eval_bool_expect(h, host, "false && (\"a\" + \"b\" == \"ab\")",
                           0, 0u, "short-circuit skips string concat result");
    (void)eval_bool_expect(h, host, "true || (\"a\" + \"b\" == \"ab\")",
                           1, 0u, "or short-circuit skips string concat");

    /* Compound string += (after dry-run plan, one set_str write). */
    th_set_str(h, "$s", "hello");
    (void)eval_str_expect(h, host, "$s += \"!\"", "hello!", 1u,
                          "compound string append");
    check(h->set_str_calls == 1u, "compound string append uses set_str");
    (void)eval_str_expect(h, host, "$s += $GameName", "hello!ma00_000", 1u,
                          "compound string append variable");
    (void)eval_str_expect(h, host, "$s += \"\" + \"\"", "hello!ma00_000",
                          1u, "compound string append empty");
    (void)eval_str_expect(h, host, "$s += 1", "hello!ma00_0001", 1u,
                          "compound string plus number concatenates");
    check(th_find_var_ptr(h, "$s")->value.type == T39_FE_STRING &&
          strcmp(th_find_var_ptr(h, "$s")->value.string,
                 "hello!ma00_0001") == 0,
          "string compound updated value");
    (void)eval_str_expect(h, host, "$s += true", "hello!ma00_00011", 1u,
                          "compound string plus bool concatenates");
    th_set_num(h, "$num", 3.0);
    (void)eval_str_expect(h, host, "$num += \"x\"", "3x", 1u,
                          "compound number plus string concatenates");
    check(th_find_var_ptr(h, "$num")->value.type == T39_FE_STRING,
          "number compound string result type updated");

    /* Bounded concat: overflow rejected during dry-run, no write. */
    pos = 0u;
    over[pos++] = '$';
    over[pos++] = 'b';
    over[pos++] = 'i';
    over[pos++] = 'g';
    over[pos++] = ' ';
    over[pos++] = '=';
    over[pos++] = ' ';
    over[pos++] = '"';
    for (i = 0u; i < 600u; ++i)
        over[pos++] = 'a';
    over[pos++] = '"';
    over[pos++] = ' ';
    over[pos++] = '+';
    over[pos++] = ' ';
    over[pos++] = '"';
    for (i = 0u; i < 600u; ++i)
        over[pos++] = 'b';
    over[pos++] = '"';
    over[pos] = '\0';
    th_set_str(h, "$big", "keep");
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(host, over, &r);
    check(rc == 0 && r.status == T39_FE_ERR_VALUE,
          "over-cap string concat rejected");
    check(r.write_calls == 0u && h->set_str_calls == 0u && h->writes == 0u,
          "over-cap concat zero writes");
    check(th_find_var_ptr(h, "$big") != NULL &&
          strcmp(th_find_var_ptr(h, "$big")->value.string, "keep") == 0,
          "over-cap concat preserves destination");
    (void)eval_str_expect(h, host, "$s = \"a\" + \"b\" + 1",
                          "ab1", 1u, "mixed concat chain accepted");
    th_set_str(h, "$s", "0123456789");
    (void)eval_fail_no_writes(h, host, "$s - \"x\"",
                              "string subtraction rejected");

    /* validate() runs concat and compound plan without any write. */
    th_set_str(h, "$s", "dry");
    th_reset_counters(h);
    rc = t39_fe_validate(host, "$s += \"run\"", strlen("$s += \"run\""), &r);
    check(rc == 1 && r.status == T39_FE_OK &&
          r.value.type == T39_FE_STRING &&
          r.value.str_len == 6u &&
          memcmp(r.value.string, "dryrun", 6u) == 0,
          "validate string concat result");
    check(r.write_calls == 0u && h->set_str_calls == 0u && h->writes == 0u,
          "validate string concat no write");
    check(strcmp(th_find_var_ptr(h, "$s")->value.string, "dry") == 0,
          "validate string concat preserves destination");

    /* Multi-byte CP932/GBK identifiers whose trail byte is ASCII (< 0x81). */
    {
        char name[16];
        name[0] = '$';
        name[1] = th_put_byte(0x8eu); /* lead byte */
        name[2] = th_put_byte(0x60u); /* trail byte: backtick ASCII below 0x81 */
        name[3] = 'X';
        name[4] = '\0';
        th_init(h);
        th_bind(h, (T39FeHost *)host, 0u);
        th_set_num(h, name, 7.0);
        (void)snprintf(stmt, sizeof(stmt), "%s = %s + 1", name, name);
        rc = t39_fe_eval_cstr(host, stmt, &r);
        check(rc == 1 && r.status == T39_FE_OK &&
              r.value.type == T39_FE_NUMBER && r.value.number == 8.0,
              "multibyte trail-byte identifier parses and evaluates");
        v = th_find_var_ptr(h, name);
        check(v != NULL && v->value.number == 8.0,
              "multibyte identifier assignment stored");
        (void)snprintf(stmt, sizeof(stmt), "!%s", name);
        (void)eval_bool_expect(h, host, stmt, 0, 0u,
                               "multibyte identifier bool lookup");
        name[0] = '#';
        th_set_str(h, name, "ok");
        (void)snprintf(stmt, sizeof(stmt), "%s == \"ok\"", name);
        (void)eval_bool_expect(h, host, stmt, 1, 0u,
                               "multibyte hash identifier comparison");
        name[0] = '$';
        name[1] = th_put_byte(0x95u);
        name[2] = th_put_byte(0x5cu); /* backslash trail byte below 0x81 */
        name[3] = 'Y';
        name[4] = '\0';
        th_set_str(h, name, "x");
        (void)snprintf(stmt, sizeof(stmt), "%s += \"y\"", name);
        (void)eval_str_expect(h, host, stmt, "xy", 1u,
                              "multibyte identifier string append");
        name[0] = '#';
        name[1] = th_put_byte(0x95u);
        name[2] = th_put_byte(0x40u); /* '@' trail byte below 0x81 */
        name[3] = 'Z';
        name[4] = '\0';
        (void)snprintf(stmt, sizeof(stmt), "%s = \"a$b#c@d\"", name);
        (void)eval_str_expect(h, host, stmt, "a$b#c@d", 1u,
                              "multibyte identifier with special literal");
    }
}

static void test_differential_numeric(TestHost *h, T39FeHost *host)
{
    static const int values[] = {-9, -4, -1, 0, 1, 2, 3, 7};
    static const char *arith_ops[] = {"+", "-", "*", "/", "%"};
    static const char *cmp_ops[] = {"==", "!=", "<", "<=", ">", ">="};
    char stmt[96];
    size_t i;
    size_t j;
    size_t k;

    th_init(h);
    th_bind(h, host, 0u);

    for (i = 0u; i < sizeof(values) / sizeof(values[0]); ++i) {
        for (j = 0u; j < sizeof(values) / sizeof(values[0]); ++j) {
            int a = values[i];
            int b = values[j];
            for (k = 0u; k < 3u; ++k) {
                double expected = 0.0;
                const char *op = arith_ops[k];
                if (k == 0u)
                    expected = (double)a + (double)b;
                else if (k == 1u)
                    expected = (double)a - (double)b;
                else
                    expected = (double)a * (double)b;
                (void)snprintf(stmt, sizeof(stmt), "(%d) %s (%d)", a, op, b);
                (void)eval_num_expect(h, host, stmt, expected, 0u,
                                      "differential arithmetic");
            }
            if (b != 0) {
                (void)snprintf(stmt, sizeof(stmt), "(%d) / (%d)", a, b);
                (void)eval_num_expect(h, host, stmt,
                                      (double)a / (double)b, 0u,
                                      "differential division");
                (void)snprintf(stmt, sizeof(stmt), "(%d) %% (%d)", a, b);
                (void)eval_num_expect(h, host, stmt, (double)(a % b), 0u,
                                      "differential modulo");
            }
            for (k = 0u; k < 6u; ++k) {
                int expected = 0;
                const char *op = cmp_ops[k];
                if (k == 0u)
                    expected = a == b;
                else if (k == 1u)
                    expected = a != b;
                else if (k == 2u)
                    expected = a < b;
                else if (k == 3u)
                    expected = a <= b;
                else if (k == 4u)
                    expected = a > b;
                else
                    expected = a >= b;
                (void)snprintf(stmt, sizeof(stmt), "(%d) %s (%d)", a, op, b);
                (void)eval_bool_expect(h, host, stmt, expected, 0u,
                                       "differential comparison");
            }
        }
    }

    /* Differential compound-assignment state sequence against a C reference. */
    {
        double ref[4] = {1.0, -2.0, 5.0, 10.0};
        static const char *names[4] = {"$d0", "$d1", "$d2", "$d3"};
        unsigned step;
        th_init(h);
        th_bind(h, host, 4u);
        for (i = 0u; i < 4u; ++i)
            th_set_num(h, names[i], ref[i]);
        for (step = 0u; step < 24u; ++step) {
            unsigned idx = step % 4u;
            int rhs = (int)(step % 7u) - 3;
            unsigned action = (step / 2u) % 4u;
            if (action == 0u) {
                ref[idx] += (double)rhs;
                (void)snprintf(stmt, sizeof(stmt), "%s += (%d)",
                               names[idx], rhs);
            } else if (action == 1u) {
                ref[idx] -= (double)rhs;
                (void)snprintf(stmt, sizeof(stmt), "%s -= (%d)",
                               names[idx], rhs);
            } else if (action == 2u) {
                ref[idx] *= (double)((rhs % 3) + 2);
                (void)snprintf(stmt, sizeof(stmt), "%s *= (%d)",
                               names[idx], (rhs % 3) + 2);
            } else {
                double div = (double)((step % 3u) + 1u);
                ref[idx] /= div;
                (void)snprintf(stmt, sizeof(stmt), "%s /= (%.0f)",
                               names[idx], div);
            }
            (void)eval_num_expect(h, host, stmt, ref[idx], 1u,
                                  "differential compound assignment");
            check(th_find_var_ptr(h, names[idx])->value.number == ref[idx],
                  "differential host state matches reference");
        }
        for (i = 0u; i < 4u; ++i) {
            (void)snprintf(stmt, sizeof(stmt), "%s++", names[i]);
            (void)eval_num_expect(h, host, stmt, ref[i], 1u,
                                  "differential postfix increment");
            ++ref[i];
            check(th_find_var_ptr(h, names[i])->value.number == ref[i],
                  "differential increment state");
            (void)snprintf(stmt, sizeof(stmt), "--%s", names[i]);
            --ref[i];
            (void)eval_num_expect(h, host, stmt, ref[i], 1u,
                                  "differential prefix decrement");
            check(th_find_var_ptr(h, names[i])->value.number == ref[i],
                  "differential decrement state");
        }
    }
}

static void test_differential_boolean_string(TestHost *h, T39FeHost *host)
{
    static const char *texts[] = {"", "a", "ab", "abc", "abd", "false", "0", "z"};
    static const char *cmp_ops[] = {"==", "!=", "<", "<=", ">", ">="};
    char stmt[128];
    size_t i;
    size_t j;
    size_t k;

    th_init(h);
    th_bind(h, host, 0u);

    /* Boolean expression differential against C's int truth arithmetic. */
    for (i = 0u; i < 8u; ++i) {
        int a = (int)(i & 1u);
        int b = (int)((i >> 1u) & 1u);
        int c = (int)((i >> 2u) & 1u);
        const char *sa = a ? "true" : "false";
        const char *sb = b ? "true" : "false";
        const char *sc = c ? "true" : "false";
        int expected_and = a && b;
        int expected_or = a || b;
        int expected_mix = (a && b) || c;
        int expected_not = !a;
        (void)snprintf(stmt, sizeof(stmt), "%s && %s", sa, sb);
        (void)eval_bool_expect(h, host, stmt, expected_and, 0u,
                               "differential boolean and");
        (void)snprintf(stmt, sizeof(stmt), "%s || %s", sa, sb);
        (void)eval_bool_expect(h, host, stmt, expected_or, 0u,
                               "differential boolean or");
        (void)snprintf(stmt, sizeof(stmt), "%s && %s || %s", sa, sb, sc);
        (void)eval_bool_expect(h, host, stmt, expected_mix, 0u,
                               "differential boolean precedence");
        (void)snprintf(stmt, sizeof(stmt), "!%s", sa);
        (void)eval_bool_expect(h, host, stmt, expected_not, 0u,
                               "differential boolean not");
    }

    for (i = 0u; i < sizeof(texts) / sizeof(texts[0]); ++i) {
        for (j = 0u; j < sizeof(texts) / sizeof(texts[0]); ++j) {
            for (k = 0u; k < 6u; ++k) {
                int cmp = strcmp(texts[i], texts[j]);
                int expected = 0;
                const char *op = cmp_ops[k];
                if (k == 0u)
                    expected = cmp == 0;
                else if (k == 1u)
                    expected = cmp != 0;
                else if (k == 2u)
                    expected = cmp < 0;
                else if (k == 3u)
                    expected = cmp <= 0;
                else if (k == 4u)
                    expected = cmp > 0;
                else
                    expected = cmp >= 0;
                (void)snprintf(stmt, sizeof(stmt), "\"%s\" %s \"%s\"",
                               texts[i], op, texts[j]);
                (void)eval_bool_expect(h, host, stmt, expected, 0u,
                                       "differential string comparison");
            }
        }
    }
}


static void test_pure_builtins(TestHost *h, const T39FeHost *host)
{
    T39FeResult r;
    T39FeHost noarr;
    TestHost nah;

    th_init(h);
    (void)eval_num_expect(h, host, "Strstr(\"abcdef\",\"cd\")", 3.0, 0u,
                          "Strstr finds substring");
    (void)eval_num_expect(h, host, "Strstr(\"abc\",\"z\")", 0.0, 0u,
                          "Strstr missing returns zero");
    (void)eval_num_expect(h, host, "Strstr(\"abc\",\"\")", 0.0, 0u,
                          "Strstr empty needle returns zero");
    (void)eval_num_expect(h, host, "Strstr(\"abc\",\"abc\")", 1.0, 0u,
                          "Strstr full match returns one");
    (void)eval_bool_expect(h, host,
                           "(Strstr(\"abcd\",\"bc\")&&!Strstr(\"abcd\",\"zz\"))",
                           1, 0u, "Strstr boolean composition");
    th_set_str(h, "$filename", "cg/bg/x.jpg");
    (void)eval_num_expect(h, host, "Strstr($filename,\"bg\")", 4.0, 0u,
                          "Strstr variable haystack");

    th_set_array_count(h, "#CgCategory", 3u);
    th_set_array_count(h, "#Cg[0]", 2u);
    th_set_array_str(h, "#Cg[0][1]", "name");
    th_set_array_num(h, "#Cg[0][0]", 42.0);
    th_set_array_count(h, "#VoiceName", 1u);
    th_set_array_str(h, "#VoiceName[0]", "voiceA");
    th_set_num(h, "$CgOpenWhile", 1.0);
    th_set_num(h, "$CgWhile", 0.0);
    (void)eval_num_expect(h, host, "Count(#CgCategory)", 3.0, 0u,
                          "Count array variable");
    (void)eval_bool_expect(h, host,
                           "(Count(#CgCategory)>$CgOpenWhile)", 1, 0u,
                           "Count in comparison");
    (void)eval_num_expect(h, host, "Count(#Cg[0])", 2.0, 0u,
                          "Count nested array path");
    (void)eval_str_expect(h, host, "#Cg[0][1]", "name", 0u,
                          "read nested array element");
    (void)eval_str_expect(h, host, "#Cg[$CgWhile][1]", "name", 0u,
                          "read nested array with variable index");
    (void)eval_num_expect(h, host, "#Cg[$CgWhile][0]", 42.0, 0u,
                          "read nested numeric array element");
    th_set_num(h, "#ConfigCV_voiceA[1]", 7.0);
    (void)eval_num_expect(
        h, host,
        "VariableValue(#,\"ConfigCV_\"+#VoiceName[0]+\"[1]\",false)",
        7.0, 0u, "VariableValue dynamic hash lookup");
    (void)eval_bool_expect(
        h, host, "VariableValue(#,\"missing_name\",false)", 0, 0u,
        "VariableValue missing falls back to default");
    (void)eval_bool_expect(
        h, host, "!VariableValue(#,\"missing_name\",false)", 1, 0u,
        "VariableValue missing default negation");
    th_set_str(h, "$dyn", "text");
    (void)eval_str_expect(h, host, "VariableValue($,\"dyn\",false)",
                          "text", 0u, "VariableValue dollar lookup");
    (void)eval_bool_expect(
        h, host,
        "(Strstr(\"a\"+\"bc\",\"b\")&&Count(#CgCategory)==3)", 1, 0u,
        "pure builtins compose with operators");

    r = eval_fail_no_writes(h, host, "Count(1)",
                            "Count literal rejected fail-closed");
    check(r.status == T39_FE_ERR_TYPE, "Count literal type error");
    r = eval_fail_no_writes(h, host, "Count(#MissingArray)",
                            "Count missing array fails closed");
    check(r.status == T39_FE_ERR_HOST, "Count missing array host failure");
    r = eval_num_expect(h, host, "$x = #Cg[0][1][0]", 0.0, 1u,
                        "missing nested element reads zero");
    check(r.find_var_calls == 0u, "missing array element created no variables");
    r = eval_fail_no_writes(h, host, "#Cg[\"bad\"]",
                            "string array index rejected");
    check(r.status == T39_FE_ERR_TYPE, "string array index type error");
    r = eval_fail_no_writes(h, host, "#Cg[1.5]",
                            "fractional array index rejected");
    check(r.status == T39_FE_ERR_VALUE, "fractional array index value error");
    r = eval_fail_no_writes(h, host, "$x = Strstr(1,\"a\")",
                            "Strstr number arg rejected");
    check(r.status == T39_FE_ERR_TYPE, "Strstr number arg type error");
    r = eval_fail_no_writes(h, host, "VariableValue(\"x\",\"dyn\",false)",
                            "VariableValue bad sigil rejected");
    check(r.status == T39_FE_ERR_TYPE, "VariableValue bad sigil type error");
    r = eval_fail_no_writes(h, host, "VariableValue(#,1,false)",
                            "VariableValue non-string name rejected");
    check(r.status == T39_FE_ERR_TYPE,
          "VariableValue non-string name type error");
    (void)eval_num_expect(h, host, "Strlen(\"abc\")", 3.0, 0u,
                          "Strlen string literal");
    th_set_str(h, "$filename", "cg/bg/x.jpg");
    (void)eval_num_expect(h, host, "Strlen($filename)", 11.0, 0u,
                          "Strlen string variable");
    (void)eval_num_expect(h, host, "Strlen($missing)", 0.0, 0u,
                          "Strlen missing is empty");
    r = eval_fail_no_writes(h, host, "Strlen(123)",
                            "Strlen number rejected fail-closed");
    check(r.status == T39_FE_ERR_TYPE, "Strlen number type error");
    (void)eval_num_expect(h, host, "Integer(3.9)", 3.0, 0u,
                          "Integer truncates positive");
    (void)eval_num_expect(h, host, "Integer(-3.9)", -3.0, 0u,
                          "Integer truncates negative toward zero");
    (void)eval_num_expect(h, host, "Integer(true)", 1.0, 0u,
                          "Integer bool coerces numeric");
    (void)eval_num_expect(h, host, "Integer($missing)", 0.0, 0u,
                          "Integer missing is zero");
    r = eval_fail_no_writes(h, host, "Integer(\"12\")",
                            "Integer string literal rejected fail-closed");
    check(r.status == T39_FE_ERR_TYPE, "Integer string type error");
    (void)eval_str_expect(h, host, "String(\"plain\")", "plain", 0u,
                          "String passthrough format");
    (void)eval_str_expect(h, host, "String(\"ClearRoll%02d\", 7)",
                          "ClearRoll07", 0u, "String zero padded integer");
    (void)eval_str_expect(h, host, "String(\"%s/%04d\", \"a\", 3)",
                          "a/0003", 0u, "String string and padded integer");
    (void)eval_str_expect(h, host, "String(\"%d%%\", -12)", "-12%", 0u,
                          "String negative and literal percent");
    (void)eval_str_expect(h, host, "String($missing)", "", 0u,
                          "String missing format is empty");
    r = eval_fail_no_writes(h, host, "String(\"%f\", 1)",
                            "String unsupported format fails closed");
    check(r.status == T39_FE_ERR_UNSUPPORTED,
          "String unsupported format status");
    r = eval_fail_no_writes(h, host, "String(\"%d\", \"x\")",
                            "String numeric format rejects string arg");
    check(r.status == T39_FE_ERR_TYPE, "String numeric arg type error");
    r = eval_fail_no_writes(h, host, "String(\"%d\", 1, 2)",
                            "String extra argument rejected");
    check(r.status == T39_FE_ERR_TYPE, "String extra arg type error");
    {
        char stmt[96];
        th_set_str(h, "$str", "abc");
        th_set_num(h, "$num", 3.0);
        (void)eval_str_expect(h, host, "$str + $num", "abc3", 0u,
                              "string variable plus number concatenates");
        (void)eval_str_expect(h, host, "$num + $str", "3abc", 0u,
                              "number plus string variable concatenates");
        (void)eval_str_expect(h, host, "\"x\" + 3.9", "x3", 0u,
                              "mixed concat truncates number toward zero");
        th_set_num(h, "$zero", 0.0);
        (void)eval_bool_expect(h, host, "$str == 0", 1, 0u,
                               "mixed eq nonnumeric string is zero");
        (void)snprintf(stmt, sizeof(stmt), "$x = \"%s\" + $num",
                       "pre");
        (void)eval_str_expect(h, host, stmt, "pre3", 1u,
                              "mixed concat assignment");
    }
    (void)eval_parse_reject(h, host, "Array(#CgCategory,\"x\")",
                            "Array command remains rejected");
    (void)eval_parse_reject(h, host, "RandomCall($CgWhile)",
                            "unknown call remains rejected");
    (void)eval_parse_reject(h, host, "Strstr(\"a\")",
                            "Strstr arity rejected");
    (void)eval_parse_reject(h, host, "Strstr(\"a\",\"b\",\"c\")",
                            "Strstr too many args rejected");
    (void)eval_parse_reject(h, host, "Count()",
                            "Count zero args rejected");
    (void)eval_parse_reject(h, host, "VariableValue(#,\"x\",false,1)",
                            "VariableValue too many args rejected");
    (void)eval_num_expect(h, host, "#Cg[0]=7", 7.0, 1u,
                          "indexed assignment accepted");
    check(h->array_set_calls == 1u, "indexed assignment uses array_set");
    {
        TestArraySlot *slot = th_find_array(h, "#Cg[0]");
        check(slot != NULL && slot->value.type == T39_FE_NUMBER &&
              slot->value.number == 7.0,
              "indexed assignment stored canonical path");
    }
    (void)eval_parse_reject(h, host, "Strstr (\"a\",\"b\")",
                            "spaced builtin call rejected");

    /* Optional hooks absent: array-dependent expressions fail closed without
     * invoking the old or new hooks, while Strstr still works. */
    th_init(&nah);
    th_bind(&nah, &noarr, 0u);
    noarr.array_count = NULL;
    noarr.array_get = NULL;
    th_set_array_str(&nah, "#Cg[0][1]", "x");
    th_set_num(&nah, "$CgWhile", 0.0);
    th_reset_counters(&nah);
    check(t39_fe_eval_cstr(&noarr, "Count(#CgCategory)", &r) == 0 &&
          r.status == T39_FE_ERR_UNSUPPORTED && r.write_calls == 0u &&
          nah.array_count_calls == 0u && nah.find_calls == 0u,
          "Count without hook fails closed before host calls");
    th_reset_counters(&nah);
    check(t39_fe_eval_cstr(&noarr, "$x = #Cg[0][1]", &r) == 0 &&
          r.status == T39_FE_ERR_UNSUPPORTED && r.write_calls == 0u &&
          nah.array_get_calls == 0u && nah.writes == 0u,
          "indexed read without hook fails closed before writes");
    (void)eval_num_expect(&nah, &noarr, "Strstr(\"abc\",\"b\")", 2.0, 0u,
                          "Strstr works without array hooks");
}

static void test_missing_and_indexed_assignment(TestHost *h,
                                                const T39FeHost *host)
{
    T39FeResult r;
    TestArraySlot *slot;

    th_init(h);
    th_bind(h, (T39FeHost *)host, 0u);

    (void)eval_num_expect(h, host, "$missing + 2", 2.0, 0u,
                          "missing scalar numeric context is zero");
    (void)eval_num_expect(h, host, "$missing * 3", 0.0, 0u,
                          "missing scalar multiply is zero");
    (void)eval_bool_expect(h, host, "$missing == 0", 1, 0u,
                           "missing scalar equals numeric zero");
    (void)eval_bool_expect(h, host, "$missing == false", 1, 0u,
                           "missing scalar equals false");
    (void)eval_bool_expect(h, host, "$missing == \"\"", 1, 0u,
                           "missing scalar equals empty string");
    (void)eval_bool_expect(h, host, "!$missing", 1, 0u,
                           "missing scalar truth is false");
    (void)eval_str_expect(h, host, "$missing + \"x\"", "x", 0u,
                          "missing scalar string concat is empty");
    (void)eval_str_expect(h, host, "\"x\" + $missing", "x", 0u,
                          "empty string concat with missing scalar");
    (void)eval_num_expect(h, host, "Strstr($missing,\"x\")", 0.0, 0u,
                          "Strstr missing haystack is empty");
    (void)eval_num_expect(h, host, "#Absent[1] + 5", 5.0, 0u,
                          "missing array numeric context is zero");
    (void)eval_bool_expect(h, host, "#Absent[1] == 0", 1, 0u,
                           "missing array equals numeric zero");
    (void)eval_str_expect(h, host, "#Absent[1] + \"a\"", "a", 0u,
                          "missing array string concat is empty");
    check(th_find_var_ptr(h, "$missing") == NULL,
          "missing scalar read did not create variable");
    check(th_find_array(h, "#Absent[1]") == NULL,
          "missing array read did not create slot");
    r = eval_num_expect(h, host, "$missing + $missing", 0.0, 0u,
                        "missing scalar repeated lookup");
    check(r.find_var_calls == 1u, "missing scalar cached within call");

    th_reset_counters(h);
    h->fail_find = 1;
    check(t39_fe_eval_cstr(host, "$bad + 1", &r) == 0 &&
          r.status == T39_FE_ERR_HOST && r.write_calls == 0u &&
          h->writes == 0u, "scalar lookup error fails closed");
    th_reset_counters(h);
    h->fail_array_get = 1;
    check(t39_fe_eval_cstr(host, "#arr[0] + 1", &r) == 0 &&
          r.status == T39_FE_ERR_HOST && r.write_calls == 0u &&
          h->writes == 0u, "array lookup error fails closed");

    th_init(h);
    th_bind(h, (T39FeHost *)host, 0u);
    th_set_num(h, "$i", 1.0);
    th_set_num(h, "$v", 9.0);
    (void)eval_num_expect(h, host, "#arr[$i] = 12.5", 12.5, 1u,
                          "indexed numeric assignment");
    check(h->array_set_calls == 1u && h->set_num_calls == 0u,
          "indexed assignment stages array_set only");
    slot = th_find_array(h, "#arr[1]");
    check(slot != NULL && slot->has_value &&
          slot->value.type == T39_FE_NUMBER &&
          slot->value.number == 12.5,
          "indexed numeric assignment canonical path");

    (void)eval_num_expect(h, host, "#arr[$i] = $v + 1", 10.0, 1u,
                          "indexed expression assignment");
    slot = th_find_array(h, "#arr[1]");
    check(slot != NULL && slot->value.number == 10.0,
          "indexed expression assignment stored");

    (void)eval_bool_expect(h, host, "#flags[$i] = true", 1, 1u,
                           "indexed bool assignment result");
    slot = th_find_array(h, "#flags[1]");
    check(slot != NULL && slot->value.type == T39_FE_NUMBER &&
          slot->value.number == 1.0,
          "indexed bool stored as numeric one");

    th_set_str(h, "$src", "text");
    (void)eval_str_expect(h, host, "#names[$i] = $src", "text", 1u,
                          "indexed string copy assignment");
    check(h->array_set_calls == 1u && h->copy_calls == 0u,
          "indexed string assignment uses array_set not copy_var");
    slot = th_find_array(h, "#names[1]");
    check(slot != NULL && slot->value.type == T39_FE_STRING &&
          strcmp(slot->value.string, "text") == 0,
          "indexed string assignment stored exact value");

    (void)eval_num_expect(h, host, "#grid[$i][0] = 3 + 4", 7.0, 1u,
                          "nested indexed assignment");
    slot = th_find_array(h, "#grid[1][0]");
    check(slot != NULL && slot->value.number == 7.0,
          "nested indexed assignment canonical path");

    th_set_array_num(h, "#arr[1]", 10.0);
    (void)eval_num_expect(h, host, "#arr[$i] += 5", 15.0, 1u,
                          "indexed compound add");
    check(th_find_array(h, "#arr[1]")->value.number == 15.0,
          "indexed compound add stored");
    (void)eval_num_expect(h, host, "#arr[$i]++", 15.0, 1u,
                          "indexed postfix increment result");
    check(th_find_array(h, "#arr[1]")->value.number == 16.0,
          "indexed postfix increment stored");
    (void)eval_num_expect(h, host, "--#arr[$i]", 15.0, 1u,
                          "indexed prefix decrement result");
    check(th_find_array(h, "#arr[1]")->value.number == 15.0,
          "indexed prefix decrement stored");
    th_set_array_str(h, "#names[1]", "text");
    (void)eval_str_expect(h, host, "#names[$i] += \"!\"", "text!", 1u,
                          "indexed string append");
    check(strcmp(th_find_array(h, "#names[1]")->value.string, "text!") == 0,
          "indexed string append stored");

    th_set_num(h, "$zeroIdxMissing", 0.0);
    (void)eval_num_expect(h, host, "#new[$missingIndex] = 4", 4.0, 1u,
                          "missing index expression is numeric zero");
    check(th_find_array(h, "#new[0]") != NULL &&
          th_find_array(h, "#new[0]")->value.number == 4.0,
          "missing index writes element zero");

    th_reset_counters(h);
    check(t39_fe_eval_cstr(host, "#arr[1] = 1 / 0", &r) == 0 &&
          r.status == T39_FE_ERR_VALUE && h->array_set_calls == 0u &&
          h->writes == 0u, "indexed rhs error zero writes");
    th_reset_counters(h);
    check(t39_fe_eval_cstr(host, "#arr[\"x\"] = 1", &r) == 0 &&
          r.status == T39_FE_ERR_TYPE && h->array_set_calls == 0u &&
          h->writes == 0u, "indexed bad index zero writes");
    th_reset_counters(h);
    check(t39_fe_eval_cstr(host, "#absent[0] += 1", &r) == 0 &&
          r.write_calls == 0u && h->array_set_calls == 0u &&
          h->writes == 0u && th_find_array(h, "#absent[0]") == NULL,
          "missing indexed compound target fails closed");
    th_set_array_num(h, "#keep[0]", 8.0);
    th_reset_counters(h);
    h->fail_array_set = 1;
    check(t39_fe_eval_cstr(host, "#keep[0] = 99", &r) == 0 &&
          r.status == T39_FE_ERR_WRITE && r.write_calls == 1u &&
          h->writes == 0u, "array_set failure reports write error");
    check(th_find_array(h, "#keep[0]")->value.number == 8.0,
          "array_set failure preserves old element");
}

static void test_exist_save(TestHost *h, const T39FeHost *host)
{
    T39FeResult r;
    T39FeHost partial;
    T39FeCallMissCounter miss;
    int rc;
    unsigned i;

    th_init(h);
    th_bind(h, &partial, 0u);
    h->exist_save_exists = 1;
    (void)eval_num_expect(h, host, "ExistSave(9998)", 1.0, 0u,
                          "ExistSave existing slot returns 1.0");
    check(h->exist_save_calls == 1u && h->last_exist_save_slot == 9998,
          "ExistSave passes exact slot 9998");
    check(h->find_calls == 0u && h->set_num_calls == 0u &&
          h->set_str_calls == 0u && h->copy_calls == 0u,
          "ExistSave existing zero side effects");
    h->exist_save_exists = 0;
    (void)eval_num_expect(h, host, "ExistSave(1)", 0.0, 0u,
                          "ExistSave missing slot returns 0.0");
    check(h->last_exist_save_slot == 1, "ExistSave passes slot 1");
    th_set_num(h, "$slot", 9998.0);
    h->exist_save_exists = 1;
    (void)eval_num_expect(h, host, "ExistSave($slot)", 1.0, 0u,
                          "ExistSave variable expression");
    check(h->last_exist_save_slot == 9998 && h->find_calls == 1u,
          "ExistSave evaluates numeric variable expression");
    (void)eval_num_expect(h, host, "ExistSave(9990 + 8)", 1.0, 0u,
                          "ExistSave arithmetic expression");
    th_set_bool(h, "$SYSTEM_load_lock", 0);
    (void)eval_bool_expect(h, host,
                           "(ExistSave(9998)&&!$SYSTEM_load_lock)",
                           1, 0u, "ExistSave boolean composition");
    h->exist_save_exists = 0;
    (void)eval_bool_expect(h, host, "!ExistSave(9998)", 1, 0u,
                           "ExistSave absence negation");
    h->exist_save_exists = 1;
    th_reset_counters(h);
    rc = t39_fe_validate(host, "ExistSave(9998)",
                         strlen("ExistSave(9998)"), &r);
    check(rc == 1 && r.status == T39_FE_OK &&
          r.value.type == T39_FE_NUMBER && r.value.number == 1.0,
          "ExistSave validate returns numeric result");
    check(h->exist_save_calls == 1u && r.write_calls == 0u && h->writes == 0u,
          "ExistSave validate is read-only");

    r = eval_fail_no_writes(h, host, "ExistSave(\"9998\")",
                            "ExistSave string arg rejected");
    check(r.status == T39_FE_ERR_TYPE && h->exist_save_calls == 0u,
          "ExistSave string arg type error");
    r = eval_fail_no_writes(h, host, "ExistSave(true)",
                            "ExistSave bool arg rejected");
    check(r.status == T39_FE_ERR_TYPE && h->exist_save_calls == 0u,
          "ExistSave bool arg type error");
    r = eval_fail_no_writes(h, host, "ExistSave(1.5)",
                            "ExistSave fractional arg rejected");
    check(r.status == T39_FE_ERR_VALUE && h->exist_save_calls == 0u,
          "ExistSave fractional value error");
    r = eval_fail_no_writes(h, host, "ExistSave(-1)",
                            "ExistSave negative arg rejected");
    check(r.status == T39_FE_ERR_VALUE && h->exist_save_calls == 0u,
          "ExistSave negative value error");
    r = eval_fail_no_writes(h, host, "ExistSave(2147483648)",
                            "ExistSave over-range arg rejected");
    check(r.status == T39_FE_ERR_VALUE && h->exist_save_calls == 0u,
          "ExistSave out-of-range value error");
    r = eval_parse_reject(h, host, "ExistSave()",
                          "ExistSave zero args rejected");
    check(r.status == T39_FE_ERR_SYNTAX && h->exist_save_calls == 0u,
          "ExistSave zero args syntax error");
    r = eval_parse_reject(h, host, "ExistSave(1,2)",
                          "ExistSave two args rejected");
    check(r.status == T39_FE_ERR_SYNTAX && h->exist_save_calls == 0u,
          "ExistSave two args syntax error");
    r = eval_fail_no_writes(h, host, "ExistSave (9998)",
                            "ExistSave spaced call rejected");
    check(r.status == T39_FE_ERR_FUNCTION_CALL && h->exist_save_calls == 0u &&
          strcmp(r.call_name, "ExistSave") == 0,
          "ExistSave spacing fail closed with callee id");

    partial = *host;
    partial.exist_save = NULL;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(&partial, "ExistSave(9998)", &r);
    check(rc == 0 && r.status == T39_FE_ERR_UNSUPPORTED &&
          r.write_calls == 0u && h->writes == 0u &&
          h->exist_save_calls == 0u,
          "ExistSave NULL hook fails closed");

    th_reset_counters(h);
    h->fail_exist_save = 1;
    rc = t39_fe_eval_cstr(host, "ExistSave(9998)", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST && r.write_calls == 0u &&
          h->writes == 0u && h->exist_save_calls == 1u,
          "ExistSave host hook failure fails closed");

    th_reset_counters(h);
    h->exist_save_bad_out = 1;
    rc = t39_fe_eval_cstr(host, "ExistSave(9998)", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST && r.write_calls == 0u &&
          h->writes == 0u && h->exist_save_calls == 1u,
          "ExistSave invalid out_exists fails closed");
    h->exist_save_bad_out = 0;
    h->fail_exist_save = 0;

    memset(&miss, 0, sizeof(miss));
    rc = t39_fe_eval_cstr(host, "Array(#CgCategory,\"secret raw text\")", &r);
    check(rc == 0 && r.status == T39_FE_ERR_FUNCTION_CALL &&
          strcmp(r.call_name, "Array") == 0,
          "function_call miss captures bounded callee name");
    check(strstr(r.call_name, "secret") == NULL,
          "callee name excludes raw script text");
    t39_fe_call_miss_note(&miss, &r);
    t39_fe_call_miss_note(&miss, &r);
    check(miss.function_misses == 2u && miss.overflow == 0u &&
          strcmp(miss.entries[0].name, "Array") == 0 &&
          miss.entries[0].count == 2u,
          "callee miss counter aggregates identical names");
    for (i = 0u; i < (unsigned)T39_FE_CALL_MISS_SLOTS; ++i) {
        memset(&r, 0, sizeof(r));
        r.status = T39_FE_ERR_FUNCTION_CALL;
        r.call_name[0] = (char)('A' + (int)i);
        r.call_name[1] = '\0';
        t39_fe_call_miss_note(&miss, &r);
    }
    check(miss.function_misses == 2u + (uint32_t)T39_FE_CALL_MISS_SLOTS &&
          miss.overflow == 1u, "callee miss table is bounded");
    memset(&r, 0, sizeof(r));
    r.status = T39_FE_OK;
    r.call_name[0] = 'Z';
    t39_fe_call_miss_note(&miss, &r);
    check(miss.function_misses == 2u + (uint32_t)T39_FE_CALL_MISS_SLOTS,
          "non-function_call status not counted");
    {
        static const char nonascii_call[] = "\x81\x40(\"raw\")";
        rc = t39_fe_eval_cstr(host, nonascii_call, &r);
        check(rc == 0 && r.status == T39_FE_ERR_FUNCTION_CALL,
              "non-ascii callee rejected as function_call");
        check(strlen(r.call_name) <= (size_t)T39_FE_CALLEE_CAP - 1u &&
              r.call_name[0] == '_' && r.call_name[1] == '_' &&
              r.call_name[2] == '\0',
              "callee name sanitized to bounded ASCII");
    }
}

static void test_impure_builtins(TestHost *h, const T39FeHost *host)
{
    T39FeResult r;
    T39FeHost partial;
    int rc;
    double inf = strtod("inf", NULL);
    double nan_value = strtod("nan", NULL);

    th_init(h);
    th_bind(h, (T39FeHost *)host, 0u);

    h->time_now_value = 1735689600.0;
    (void)eval_num_expect(h, host, "$t = Time()", 1735689600.0, 1u,
                          "Time zero-arg value");
    check(h->time_now_calls == 1u, "Time invokes host hook once");
    h->time_now_value = 1735689601.0;
    (void)eval_num_expect(h, host, "$t = Time()", 1735689601.0, 1u,
                          "Time is never cached");
    check(h->time_now_calls == 1u, "Time invokes host hook per eval");
    (void)eval_num_expect(h, host, "Time(1 + 2)", 1735689601.0, 0u,
                          "Time evaluates and discards argument");
    check(h->time_now_calls == 1u, "Time hook with ignored argument");
    r = eval_parse_reject(h, host, "Time(1,2)",
                          "Time two args rejected");
    check(r.status == T39_FE_ERR_SYNTAX, "Time two args syntax error");
    r = eval_parse_reject(h, host, "Time ()",
                          "Time spaced call rejected");
    check(r.status == T39_FE_ERR_FUNCTION_CALL &&
          strcmp(r.call_name, "Time") == 0,
          "Time spacing fail closed with callee id");
    partial = *host;
    partial.time_now = NULL;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(&partial, "Time()", &r);
    check(rc == 0 && r.status == T39_FE_ERR_UNSUPPORTED &&
          r.write_calls == 0u && h->writes == 0u &&
          h->time_now_calls == 0u, "Time NULL hook fails closed");
    th_reset_counters(h);
    h->fail_time_now = 1;
    rc = t39_fe_eval_cstr(host, "$t = Time()", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST &&
          r.write_calls == 0u && h->writes == 0u &&
          h->time_now_calls == 1u, "Time host failure fails closed");
    th_reset_counters(h);
    h->time_now_value = inf;
    rc = t39_fe_eval_cstr(host, "Time()", &r);
    check(rc == 0 && r.status == T39_FE_ERR_VALUE &&
          r.write_calls == 0u && h->writes == 0u &&
          h->time_now_calls == 1u, "Time non-finite hook value rejected");

    th_reset_counters(h);
    h->random_max_value = 4.0;
    (void)eval_num_expect(h, host, "$r = Random(5)", 4.0, 1u,
                          "Random result assigned");
    check(h->random_max_calls == 1u && h->last_random_max == 5.0,
          "Random passes exact max argument");
    h->random_max_value = 2.0;
    (void)eval_num_expect(h, host, "Random(5)", 2.0, 0u,
                          "Random is never cached");
    check(h->random_max_calls == 1u && h->last_random_max == 5.0,
          "Random invokes hook per eval");
    th_reset_counters(h);
    (void)eval_num_expect(h, host, "Random(0)", 0.0, 0u,
                          "Random zero max returns zero");
    check(h->random_max_calls == 0u,
          "Random zero max leaves RNG side effects untouched");
    (void)eval_num_expect(h, host, "Random(-0.0)", 0.0, 0u,
                          "Random negative zero returns zero");
    check(h->random_max_calls == 0u,
          "Random negative zero leaves RNG untouched");
    h->random_max_value = 1.0;
    (void)eval_num_expect(h, host, "Random(-3)", 1.0, 0u,
                          "Random negative max reaches hook");
    check(h->last_random_max == -3.0, "Random negative max preserved");
    (void)eval_num_expect(h, host, "Random(1.5)", 1.0, 0u,
                          "Random fractional max reaches hook");
    check(h->last_random_max == 1.5, "Random fractional max preserved");
    r = eval_fail_no_writes(h, host, "Random(\"x\")",
                            "Random string arg rejected");
    check(r.status == T39_FE_ERR_TYPE && h->random_max_calls == 0u,
          "Random string arg type error");
    r = eval_parse_reject(h, host, "Random()",
                          "Random zero args rejected");
    check(r.status == T39_FE_ERR_SYNTAX, "Random zero args syntax error");
    r = eval_parse_reject(h, host, "Random(1,2)",
                          "Random two args rejected");
    check(r.status == T39_FE_ERR_SYNTAX, "Random two args syntax error");
    th_reset_counters(h);
    h->random_max_value = nan_value;
    rc = t39_fe_eval_cstr(host, "$r = Random(5)", &r);
    check(rc == 0 && r.status == T39_FE_ERR_VALUE &&
          r.write_calls == 0u && h->writes == 0u &&
          h->random_max_calls == 1u, "Random non-finite hook value rejected");
    partial = *host;
    partial.random_max = NULL;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(&partial, "Random(5)", &r);
    check(rc == 0 && r.status == T39_FE_ERR_UNSUPPORTED &&
          r.write_calls == 0u && h->writes == 0u &&
          h->random_max_calls == 0u, "Random NULL hook fails closed");
    th_reset_counters(h);
    h->fail_random_max = 1;
    rc = t39_fe_eval_cstr(host, "$r = Random(5)", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST &&
          r.write_calls == 0u && h->writes == 0u &&
          h->set_num_calls == 0u && h->random_max_calls == 1u,
          "Random host failure fails closed without write");

    th_reset_counters(h);
    th_set_str(h, "$channel", "BGM01");
    h->passage_time_value = 0.5;
    (void)eval_num_expect(h, host, "$p = PassageTime($channel)", 0.5, 1u,
                          "PassageTime result assigned");
    check(h->passage_time_calls == 1u &&
          strcmp(h->last_passage_name, "$channel") == 0,
          "PassageTime passes plain variable name");
    h->passage_time_value = 2.5;
    (void)eval_num_expect(h, host, "PassageTime($channel)", 2.5, 0u,
                          "PassageTime is never cached");
    check(h->passage_time_calls == 1u &&
          strcmp(h->last_passage_name, "$channel") == 0,
          "PassageTime invokes hook per eval");
    (void)eval_num_expect(h, host, "PassageTime($missingCh)", 2.5, 0u,
                          "PassageTime missing variable read-only");
    check(h->passage_time_calls == 1u &&
          strcmp(h->last_passage_name, "$missingCh") == 0 &&
          th_find_var_ptr(h, "$missingCh") == NULL,
          "PassageTime missing variable not created");
    r = eval_fail_no_writes(h, host, "PassageTime(1)",
                            "PassageTime literal rejected");
    check(r.status == T39_FE_ERR_UNSUPPORTED &&
          h->passage_time_calls == 0u,
          "PassageTime non-variable argument fails closed");
    r = eval_parse_reject(h, host, "PassageTime()",
                          "PassageTime zero args rejected");
    check(r.status == T39_FE_ERR_SYNTAX,
          "PassageTime zero args syntax error");
    r = eval_parse_reject(h, host, "PassageTime($a,$b)",
                          "PassageTime two args rejected");
    check(r.status == T39_FE_ERR_SYNTAX,
          "PassageTime two args syntax error");
    partial = *host;
    partial.passage_time = NULL;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(&partial, "PassageTime($channel)", &r);
    check(rc == 0 && r.status == T39_FE_ERR_UNSUPPORTED &&
          r.write_calls == 0u && h->writes == 0u &&
          h->passage_time_calls == 0u, "PassageTime NULL hook fails closed");
    th_reset_counters(h);
    h->fail_passage_time = 1;
    rc = t39_fe_eval_cstr(host, "$p = PassageTime($channel)", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST &&
          r.write_calls == 0u && h->writes == 0u &&
          h->set_num_calls == 0u && h->passage_time_calls == 1u,
          "PassageTime host failure fails closed without write");
    th_reset_counters(h);
    h->passage_time_value = inf;
    rc = t39_fe_eval_cstr(host, "PassageTime($channel)", &r);
    check(rc == 0 && r.status == T39_FE_ERR_VALUE &&
          r.write_calls == 0u && h->writes == 0u &&
          h->passage_time_calls == 1u,
          "PassageTime non-finite hook value rejected");

    th_reset_counters(h);
    h->module_file_name_value = 0.0;
    (void)eval_num_expect(h, host, "$m = ModuleFileName()", 0.0, 1u,
                          "ModuleFileName zero-arg value");
    check(h->module_file_name_calls == 1u && h->last_module_arg == 0.0,
          "ModuleFileName passes zero for no argument");
    h->module_file_name_value = 7.0;
    (void)eval_num_expect(h, host, "ModuleFileName(7)", 7.0, 0u,
                          "ModuleFileName argument value");
    check(h->last_module_arg == 7.0 && h->module_file_name_calls == 1u,
          "ModuleFileName passes evaluated argument");
    h->module_file_name_value = 3.0;
    (void)eval_num_expect(h, host, "ModuleFileName()", 3.0, 0u,
                          "ModuleFileName is never cached");
    check(h->module_file_name_calls == 1u,
          "ModuleFileName invokes hook per eval");
    r = eval_fail_no_writes(h, host, "ModuleFileName(\"x\")",
                            "ModuleFileName string arg rejected");
    check(r.status == T39_FE_ERR_TYPE &&
          h->module_file_name_calls == 0u,
          "ModuleFileName string arg type error");
    r = eval_parse_reject(h, host, "ModuleFileName(1,2)",
                          "ModuleFileName two args rejected");
    check(r.status == T39_FE_ERR_SYNTAX,
          "ModuleFileName two args syntax error");
    partial = *host;
    partial.module_file_name = NULL;
    th_reset_counters(h);
    rc = t39_fe_eval_cstr(&partial, "ModuleFileName()", &r);
    check(rc == 0 && r.status == T39_FE_ERR_UNSUPPORTED &&
          r.write_calls == 0u && h->writes == 0u &&
          h->module_file_name_calls == 0u,
          "ModuleFileName NULL hook fails closed");
    th_reset_counters(h);
    h->fail_module_file_name = 1;
    rc = t39_fe_eval_cstr(host, "$m = ModuleFileName()", &r);
    check(rc == 0 && r.status == T39_FE_ERR_HOST &&
          r.write_calls == 0u && h->writes == 0u &&
          h->set_num_calls == 0u && h->module_file_name_calls == 1u,
          "ModuleFileName host failure fails closed without write");
    th_reset_counters(h);
    h->module_file_name_value = inf;
    rc = t39_fe_eval_cstr(host, "ModuleFileName()", &r);
    check(rc == 0 && r.status == T39_FE_ERR_VALUE &&
          r.write_calls == 0u && h->writes == 0u &&
          h->module_file_name_calls == 1u,
          "ModuleFileName non-finite hook value rejected");
}

int main(void)
{
    TestHost h;
    T39FeHost host;

    th_init(&h);
    th_bind(&h, &host, 0u);

    test_value_helpers();
    test_arguments_and_limits(&h, &host);
    test_literals_precedence(&h, &host);
    test_string_concat_and_multibyte(&h, &host);
    test_assignments(&h, &host);
    test_fail_closed_syntax(&h, &host);
    test_host_contract_and_validate(&h, &host);
    test_cache(&h, &host);
    test_differential_numeric(&h, &host);
    test_differential_boolean_string(&h, &host);
    test_pure_builtins(&h, &host);
    test_missing_and_indexed_assignment(&h, &host);
    test_exist_save(&h, &host);
    test_impure_builtins(&h, &host);

    printf("test_t39_fast_eval: PASS assertions=%u\n", g_checks);
    return 0;
}
