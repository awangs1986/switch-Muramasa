#include "t39_native_lookup.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TM_MAX_MAPS 8u
#define TM_SINGLETON_PAGE 0x005DC000u
#define TM_QUERY_BASE 0x10000000u
#define TM_QUERY_SIZE 0x2000u
#define TM_TABLE_BASE 0x20000000u
#define TM_TABLE_SIZE 0x16EC000u

typedef struct TestMap {
    uint32_t base;
    uint32_t size;
    uint8_t *data;
} TestMap;

typedef struct TestMem {
    TestMap maps[TM_MAX_MAPS];
    unsigned map_count;
    unsigned range_calls;
    unsigned read8_calls;
    unsigned read32_calls;
    unsigned bad_accesses;
    int deny_active;
    uint32_t deny_lo;
    uint32_t deny_hi;
} TestMem;

static TestMem g_mem;
static unsigned g_assertions;
static unsigned g_failures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_assertions;                                                      \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            fprintf(stderr, "FAIL assertion %u at %s:%d: %s\n",              \
                    g_assertions, __FILE__, __LINE__, #cond);                \
        }                                                                    \
    } while (0)

static int tm_covered(const TestMem *m, uint32_t va, uint32_t size)
{
    uint64_t end = (uint64_t)va + (uint64_t)size;
    unsigned i;

    if (end > 0x100000000ULL)
        return 0;
    if (m->deny_active &&
        (uint64_t)va < (uint64_t)m->deny_hi &&
        end > (uint64_t)m->deny_lo)
        return 0;
    for (i = 0u; i < m->map_count; ++i) {
        const TestMap *map = &m->maps[i];
        if (va >= map->base &&
            end <= (uint64_t)map->base + (uint64_t)map->size)
            return 1;
    }
    return 0;
}

static uint8_t *tm_ptr(TestMem *m, uint32_t va)
{
    unsigned i;

    for (i = 0u; i < m->map_count; ++i) {
        TestMap *map = &m->maps[i];
        if (va >= map->base &&
            (uint64_t)va < (uint64_t)map->base + (uint64_t)map->size)
            return map->data + (size_t)(va - map->base);
    }
    return NULL;
}

static int tm_range_ok(void *ctx, uint32_t va, uint32_t size)
{
    TestMem *m = (TestMem *)ctx;
    ++m->range_calls;
    return tm_covered(m, va, size);
}

static uint8_t tm_read8(void *ctx, uint32_t va)
{
    TestMem *m = (TestMem *)ctx;
    uint8_t *p;
    ++m->read8_calls;
    if (!tm_covered(m, va, 1u)) {
        ++m->bad_accesses;
        return 0u;
    }
    p = tm_ptr(m, va);
    if (p == NULL) {
        ++m->bad_accesses;
        return 0u;
    }
    return *p;
}

static uint32_t tm_read32(void *ctx, uint32_t va)
{
    TestMem *m = (TestMem *)ctx;
    uint8_t *p;
    ++m->read32_calls;
    if (!tm_covered(m, va, 4u)) {
        ++m->bad_accesses;
        return 0u;
    }
    p = tm_ptr(m, va);
    if (p == NULL) {
        ++m->bad_accesses;
        return 0u;
    }
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static T39NlMemory tm_api(TestMem *m)
{
    T39NlMemory api;
    api.ctx = m;
    api.range_ok = tm_range_ok;
    api.read8 = tm_read8;
    api.read32 = tm_read32;
    return api;
}

static void tm_write8_raw(TestMem *m, uint32_t va, uint8_t value)
{
    uint8_t *p = tm_ptr(m, va);
    if (p != NULL)
        *p = value;
}

static void tm_write32_raw(TestMem *m, uint32_t va, uint32_t value)
{
    uint8_t *p = tm_ptr(m, va);
    if (p != NULL) {
        p[0] = (uint8_t)(value & 0xFFu);
        p[1] = (uint8_t)((value >> 8) & 0xFFu);
        p[2] = (uint8_t)((value >> 16) & 0xFFu);
        p[3] = (uint8_t)((value >> 24) & 0xFFu);
    }
}

static void tm_put_cstr(TestMem *m, uint32_t va, const char *text)
{
    uint32_t i = 0u;
    while (text[i] != '\0') {
        tm_write8_raw(m, va + i, (uint8_t)text[i]);
        ++i;
    }
    tm_write8_raw(m, va + i, 0u);
}

static void tm_fill_cstr(TestMem *m, uint32_t va, uint8_t byte,
                         uint32_t len)
{
    uint32_t i;
    for (i = 0u; i < len; ++i)
        tm_write8_raw(m, va + i, byte);
    tm_write8_raw(m, va + len, 0u);
}

static uint32_t tm_hash_bytes(const char *text)
{
    uint32_t hash = 0u;
    uint32_t i = 0u;
    while (text[i] != '\0') {
        hash += (uint32_t)(uint8_t)text[i];
        ++i;
    }
    return hash;
}

static uint32_t tm_table_record_va(uint32_t table_base, uint32_t index)
{
    return table_base + index * (uint32_t)T39_NL_RECORD_STRIDE;
}

static void tm_set_record(TestMem *m, uint32_t table_base, uint32_t index,
                          const char *path, uint32_t stored_hash)
{
    uint32_t record_va = tm_table_record_va(table_base, index);
    uint32_t path_va = record_va + (uint32_t)T39_NL_RECORD_PATH_OFFSET;
    uint32_t i;

    tm_write32_raw(m, record_va + (uint32_t)T39_NL_RECORD_HASH_OFFSET,
                   stored_hash);
    for (i = 0u; i < (uint32_t)T39_NL_PATH_CAP; ++i)
        tm_write8_raw(m, path_va + i, 0u);
    tm_put_cstr(m, path_va, path);
}

static int tm_add_map(TestMem *m, uint32_t base, uint32_t size)
{
    uint8_t *data;
    if (m->map_count >= TM_MAX_MAPS)
        return 0;
    data = (uint8_t *)calloc((size_t)size, 1u);
    if (data == NULL)
        return 0;
    m->maps[m->map_count].base = base;
    m->maps[m->map_count].size = size;
    m->maps[m->map_count].data = data;
    ++m->map_count;
    return 1;
}

static int tm_init(void)
{
    memset(&g_mem, 0, sizeof(g_mem));
    if (!tm_add_map(&g_mem, TM_SINGLETON_PAGE, 0x2000u))
        return 0;
    if (!tm_add_map(&g_mem, TM_QUERY_BASE, TM_QUERY_SIZE))
        return 0;
    if (!tm_add_map(&g_mem, TM_TABLE_BASE, TM_TABLE_SIZE))
        return 0;
    return 1;
}

static void tm_free(void)
{
    unsigned i;
    for (i = 0u; i < g_mem.map_count; ++i)
        free(g_mem.maps[i].data);
    memset(&g_mem, 0, sizeof(g_mem));
}

static void tm_reset(void)
{
    unsigned i;

    for (i = 0u; i < g_mem.map_count; ++i)
        memset(g_mem.maps[i].data, 0, (size_t)g_mem.maps[i].size);
    g_mem.range_calls = 0u;
    g_mem.read8_calls = 0u;
    g_mem.read32_calls = 0u;
    g_mem.bad_accesses = 0u;
    g_mem.deny_active = 0;
    g_mem.deny_lo = 0u;
    g_mem.deny_hi = 0u;
    tm_write32_raw(&g_mem, (uint32_t)T39_NL_SINGLETON_VA, TM_TABLE_BASE);
}

static void test_status_names(void)
{
    CHECK(t39_nl_status_name(T39_NL_OK) != NULL);
    CHECK(t39_nl_status_name(T39_NL_OK)[0] != '\0');
    CHECK(t39_nl_status_name(T39_NL_ERR_ARGUMENT) != NULL);
    CHECK(t39_nl_status_name(T39_NL_ERR_ARGUMENT)[0] != '\0');
    CHECK(t39_nl_status_name(T39_NL_ERR_UNMAPPED) != NULL);
    CHECK(t39_nl_status_name(T39_NL_ERR_UNMAPPED)[0] != '\0');
    CHECK(t39_nl_status_name(T39_NL_ERR_OVERFLOW) != NULL);
    CHECK(t39_nl_status_name(T39_NL_ERR_OVERFLOW)[0] != '\0');
    CHECK(t39_nl_status_name(T39_NL_ERR_PATH_LIMIT) != NULL);
    CHECK(t39_nl_status_name(T39_NL_ERR_PATH_LIMIT)[0] != '\0');
    CHECK(t39_nl_status_name(T39_NL_ERR_CHAIN_LIMIT) != NULL);
    CHECK(t39_nl_status_name(T39_NL_ERR_CHAIN_LIMIT)[0] != '\0');
    CHECK(t39_nl_status_name(T39_NL_ERR_UNSUPPORTED) != NULL);
    CHECK(t39_nl_status_name(T39_NL_ERR_UNSUPPORTED)[0] != '\0');
    CHECK(t39_nl_status_name((T39NlStatus)999) != NULL);
    CHECK(t39_nl_status_name((T39NlStatus)999)[0] != '\0');
}

static void test_hash_helper(void)
{
    T39NlMemory api;
    uint32_t hash;
    T39NlStatus status;
    uint32_t base = TM_QUERY_BASE;

    tm_reset();
    api = tm_api(&g_mem);

    tm_put_cstr(&g_mem, base, "#abc");
    hash = 123u;
    status = t39_nl_path_hash_va(&api, base, &hash);
    CHECK(status == T39_NL_OK);
    CHECK(hash == 329u);

    tm_put_cstr(&g_mem, base + 0x10u, "#acb");
    hash = 123u;
    status = t39_nl_path_hash_va(&api, base + 0x10u, &hash);
    CHECK(status == T39_NL_OK);
    CHECK(hash == 329u);                   /* hash collision with #abc */

    tm_put_cstr(&g_mem, base + 0x20u, "$");
    hash = 0u;
    status = t39_nl_path_hash_va(&api, base + 0x20u, &hash);
    CHECK(status == T39_NL_OK);
    CHECK(hash == 36u);

    tm_put_cstr(&g_mem, base + 0x30u, "abc");
    hash = 0u;
    status = t39_nl_path_hash_va(&api, base + 0x30u, &hash);
    CHECK(status == T39_NL_OK);
    CHECK(hash == 294u);

    tm_put_cstr(&g_mem, base + 0x40u, "");
    hash = 99u;
    status = t39_nl_path_hash_va(&api, base + 0x40u, &hash);
    CHECK(status == T39_NL_OK);
    CHECK(hash == 0u);

    tm_fill_cstr(&g_mem, base + 0x100u, 0x41u, (uint32_t)T39_NL_PATH_MAX);
    hash = 0u;
    status = t39_nl_path_hash_va(&api, base + 0x100u, &hash);
    CHECK(status == T39_NL_OK);
    CHECK(hash == 8255u);                  /* 127 * 'A' == 127*65 */

    tm_fill_cstr(&g_mem, base + 0x200u, 0x41u, (uint32_t)T39_NL_PATH_CAP);
    hash = 77u;
    status = t39_nl_path_hash_va(&api, base + 0x200u, &hash);
    CHECK(status == T39_NL_ERR_PATH_LIMIT);
    CHECK(hash == 0u);

    hash = 55u;
    status = t39_nl_path_hash_va(&api, 0xDEAD0000u, &hash);
    CHECK(status == T39_NL_ERR_UNMAPPED);
    CHECK(hash == 0u);

    status = t39_nl_path_hash_va(&api, 0u, &hash);
    CHECK(status == T39_NL_ERR_UNMAPPED);

    status = t39_nl_path_hash_va(&api, base, NULL);
    CHECK(status == T39_NL_ERR_ARGUMENT);
    status = t39_nl_path_hash_va(NULL, base, &hash);
    CHECK(status == T39_NL_ERR_ARGUMENT);

    tm_write8_raw(&g_mem, TM_QUERY_BASE + TM_QUERY_SIZE - 1u, 0x41u);
    status = t39_nl_path_hash_va(&api, TM_QUERY_BASE + TM_QUERY_SIZE - 1u,
                                 &hash);
    CHECK(status == T39_NL_ERR_UNMAPPED);
}

static void test_compare_helper(void)
{
    T39NlMemory api;
    T39NlStatus status;
    int equal;
    uint32_t base = TM_QUERY_BASE;
    uint32_t i;

    tm_reset();
    api = tm_api(&g_mem);

    tm_put_cstr(&g_mem, base, "abc");
    tm_put_cstr(&g_mem, base + 0x10u, "abc");
    equal = -1;
    status = t39_nl_path_compare_va(&api, base, base + 0x10u, &equal);
    CHECK(status == T39_NL_OK);
    CHECK(equal == 1);

    tm_put_cstr(&g_mem, base + 0x20u, "abd");
    equal = -1;
    status = t39_nl_path_compare_va(&api, base, base + 0x20u, &equal);
    CHECK(status == T39_NL_OK);
    CHECK(equal == 0);

    tm_put_cstr(&g_mem, base + 0x30u, "ab");
    equal = -1;
    status = t39_nl_path_compare_va(&api, base, base + 0x30u, &equal);
    CHECK(status == T39_NL_OK);
    CHECK(equal == 0);

    tm_put_cstr(&g_mem, base + 0x40u, "");
    equal = -1;
    status = t39_nl_path_compare_va(&api, base + 0x40u, base + 0x40u,
                                    &equal);
    CHECK(status == T39_NL_OK);
    CHECK(equal == 0);                     /* original rejects empty strings */

    equal = -1;
    status = t39_nl_path_compare_va(&api, base + 0x40u, base, &equal);
    CHECK(status == T39_NL_OK);
    CHECK(equal == 0);

    tm_fill_cstr(&g_mem, base + 0x100u, 0x42u, 100u);
    tm_fill_cstr(&g_mem, base + 0x200u, 0x42u, 100u);
    equal = -1;
    status = t39_nl_path_compare_va(&api, base + 0x100u, base + 0x200u,
                                    &equal);
    CHECK(status == T39_NL_OK);
    CHECK(equal == 1);

    tm_write8_raw(&g_mem, base + 0x200u + 99u, 0x43u);
    equal = -1;
    status = t39_nl_path_compare_va(&api, base + 0x100u, base + 0x200u,
                                    &equal);
    CHECK(status == T39_NL_OK);
    CHECK(equal == 0);

    for (i = 1u; i < 4u; ++i) {
        tm_put_cstr(&g_mem, base + 0x300u + i * 0x10u, "abcd");
    }
    tm_put_cstr(&g_mem, base + 0x340u, "abce");
    equal = -1;
    status = t39_nl_path_compare_va(&api, base + 0x300u, base + 0x340u,
                                    &equal);
    CHECK(status == T39_NL_OK);
    CHECK(equal == 0);

    equal = 1;
    status = t39_nl_path_compare_va(&api, 0u, base, &equal);
    CHECK(status == T39_NL_ERR_UNMAPPED);
    CHECK(equal == 0);
    status = t39_nl_path_compare_va(&api, base, 0u, &equal);
    CHECK(status == T39_NL_ERR_UNMAPPED);
    status = t39_nl_path_compare_va(&api, base, 0xDEADBEEFu, &equal);
    CHECK(status == T39_NL_ERR_UNMAPPED);

    tm_fill_cstr(&g_mem, base + 0x500u, 0x44u, (uint32_t)T39_NL_PATH_CAP);
    status = t39_nl_path_compare_va(&api, base + 0x500u, base, &equal);
    CHECK(status == T39_NL_ERR_PATH_LIMIT);

    status = t39_nl_path_compare_va(&api, base, base + 0x10u, NULL);
    CHECK(status == T39_NL_ERR_ARGUMENT);
    status = t39_nl_path_compare_va(NULL, base, base + 0x10u, &equal);
    CHECK(status == T39_NL_ERR_ARGUMENT);
}

static void test_prefix_miss_and_trivial(void)
{
    T39NlMemory api;
    T39NlResult r;
    uint32_t ret;
    uint32_t base = TM_QUERY_BASE;

    tm_reset();
    api = tm_api(&g_mem);

    tm_put_cstr(&g_mem, base, "#miss");
    ret = t39_nl_script_path_462600(&api, base, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_OK);
    CHECK(r.found == 0);
    CHECK(r.record_va == 0u);
    CHECK(r.record_index == 0u);
    CHECK(r.entries_scanned == (uint32_t)T39_NL_HASH_COUNT);
    CHECK(r.hash_matches == 0u);
    CHECK(r.hash == tm_hash_bytes("#miss"));

    tm_put_cstr(&g_mem, base + 0x20u, "$miss");
    ret = t39_nl_script_path_462600(&api, base + 0x20u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_OK);
    CHECK(r.found == 0);
    CHECK(r.entries_scanned == (uint32_t)T39_NL_DOLLAR_COUNT);
    CHECK(r.hash_matches == 0u);
    CHECK(r.hash == tm_hash_bytes("$miss"));

    tm_put_cstr(&g_mem, base + 0x40u, "x#miss");
    ret = t39_nl_script_path_462600(&api, base + 0x40u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_OK);
    CHECK(r.entries_scanned == 0u);
    CHECK(r.hash == 0u);

    tm_put_cstr(&g_mem, base + 0x60u, "");
    ret = t39_nl_script_path_462600(&api, base + 0x60u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_OK);
    CHECK(r.entries_scanned == 0u);

    ret = t39_nl_script_path_462600(&api, 0u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_UNMAPPED);

    ret = t39_nl_script_path_462600(&api, 0xDEADBEEFu, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_UNMAPPED);
    CHECK(r.entries_scanned == 0u);

    tm_put_cstr(&g_mem, base + 0x80u, "#abc");
    ret = t39_nl_script_path_462600(&api, base + 0x80u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_OK);
    CHECK(r.entries_scanned == (uint32_t)T39_NL_HASH_COUNT);
    CHECK(r.hash_matches == 0u);
    CHECK(r.hash == 329u);
}

static void test_unmapped_and_global(void)
{
    T39NlMemory api;
    T39NlResult r;
    uint32_t ret;
    uint32_t q = TM_QUERY_BASE;

    tm_reset();
    api = tm_api(&g_mem);
    tm_put_cstr(&g_mem, q, "#abc");

    g_mem.deny_active = 1;
    g_mem.deny_lo = TM_SINGLETON_PAGE;
    g_mem.deny_hi = TM_SINGLETON_PAGE + 0x2000u;
    ret = t39_nl_script_path_462600(&api, q, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_UNMAPPED);
    CHECK(r.entries_scanned == 0u);
    CHECK(g_mem.bad_accesses == 0u);
    g_mem.deny_active = 0;

    tm_write32_raw(&g_mem, (uint32_t)T39_NL_SINGLETON_VA, 0u);
    ret = t39_nl_script_path_462600(&api, q, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_UNSUPPORTED);
    CHECK(r.entries_scanned == 0u);

    tm_write32_raw(&g_mem, (uint32_t)T39_NL_SINGLETON_VA, 0xFFF00000u);
    ret = t39_nl_script_path_462600(&api, q, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_OVERFLOW);
    CHECK(r.entries_scanned == 0u);

    tm_put_cstr(&g_mem, q + 0x20u, "$abc");
    tm_write32_raw(&g_mem, (uint32_t)T39_NL_SINGLETON_VA, 0xFFFF0000u);
    ret = t39_nl_script_path_462600(&api, q + 0x20u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_OVERFLOW);
    CHECK(r.entries_scanned == 0u);

    tm_reset();
    tm_put_cstr(&g_mem, q, "#miss");
    g_mem.deny_active = 1;
    g_mem.deny_lo = tm_table_record_va(TM_TABLE_BASE, 5u) +
                    (uint32_t)T39_NL_RECORD_HASH_OFFSET;
    g_mem.deny_hi = g_mem.deny_lo + 4u;
    ret = t39_nl_script_path_462600(&api, q, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_UNMAPPED);
    CHECK(r.entries_scanned == 5u);
    CHECK(r.found == 0);
    CHECK(g_mem.bad_accesses == 0u);
    g_mem.deny_active = 0;

    tm_reset();
    tm_put_cstr(&g_mem, q, "#abc");
    tm_set_record(&g_mem, TM_TABLE_BASE, 2u, "#abc", 329u);
    g_mem.deny_active = 1;
    g_mem.deny_lo = tm_table_record_va(TM_TABLE_BASE, 2u) +
                    (uint32_t)T39_NL_RECORD_PATH_OFFSET + 1u;
    g_mem.deny_hi = g_mem.deny_lo + 1u;
    ret = t39_nl_script_path_462600(&api, q, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_UNMAPPED);
    CHECK(r.entries_scanned == 3u);
    CHECK(r.hash_matches == 1u);
    CHECK(r.found == 0);
    CHECK(g_mem.bad_accesses == 0u);
    g_mem.deny_active = 0;

    tm_reset();
    tm_put_cstr(&g_mem, q, "#abc");
    tm_set_record(&g_mem, TM_TABLE_BASE, 0u, "#abc", 329u);
    tm_fill_cstr(&g_mem,
                 tm_table_record_va(TM_TABLE_BASE, 0u) +
                     (uint32_t)T39_NL_RECORD_PATH_OFFSET,
                 0x5Au, (uint32_t)T39_NL_PATH_CAP);
    ret = t39_nl_script_path_462600(&api, q, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_PATH_LIMIT);
    CHECK(r.entries_scanned == 1u);
    CHECK(r.hash_matches == 1u);
    CHECK(r.found == 0);

    tm_reset();
    tm_write8_raw(&g_mem, q, 0x23u);
    {
        uint32_t i;
        for (i = 1u; i < (uint32_t)T39_NL_PATH_CAP; ++i)
            tm_write8_raw(&g_mem, q + i, 0x41u);
        tm_write8_raw(&g_mem, q + (uint32_t)T39_NL_PATH_CAP, 0u);
    }
    ret = t39_nl_script_path_462600(&api, q, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_PATH_LIMIT);
    CHECK(r.entries_scanned == 0u);

    tm_reset();
    tm_write8_raw(&g_mem, TM_QUERY_BASE + TM_QUERY_SIZE - 2u, (uint8_t)'#');
    tm_write8_raw(&g_mem, TM_QUERY_BASE + TM_QUERY_SIZE - 1u, (uint8_t)'a');
    ret = t39_nl_script_path_462600(&api, TM_QUERY_BASE + TM_QUERY_SIZE - 2u,
                                    NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_UNMAPPED);
    CHECK(r.entries_scanned == 0u);

    {
        T39NlMemory bad = api;
        bad.read32 = NULL;
        ret = t39_nl_script_path_462600(&bad, q, NULL, &r);
        CHECK(ret == 0u);
        CHECK(r.status == T39_NL_ERR_ARGUMENT);
        bad = api;
        bad.read8 = NULL;
        ret = t39_nl_script_path_462600(&bad, q, NULL, &r);
        CHECK(ret == 0u);
        CHECK(r.status == T39_NL_ERR_ARGUMENT);
        bad = api;
        bad.range_ok = NULL;
        ret = t39_nl_script_path_462600(&bad, q, NULL, &r);
        CHECK(ret == 0u);
        CHECK(r.status == T39_NL_ERR_ARGUMENT);
        ret = t39_nl_script_path_462600(NULL, q, NULL, &r);
        CHECK(ret == 0u);
        CHECK(r.status == T39_NL_ERR_ARGUMENT);
    }
}

static void test_hash_collisions_and_chain(void)
{
    T39NlMemory api;
    T39NlResult r;
    uint32_t ret;
    uint32_t q = TM_QUERY_BASE;
    uint32_t dollar_base = TM_TABLE_BASE +
                           (uint32_t)T39_NL_DOLLAR_TABLE_OFFSET;

    tm_reset();
    api = tm_api(&g_mem);

    tm_put_cstr(&g_mem, q, "#abc");
    tm_put_cstr(&g_mem, q + 0x20u, "#acb");
    tm_put_cstr(&g_mem, q + 0x40u, "#aad");
    tm_put_cstr(&g_mem, q + 0x60u, "#ab");
    tm_put_cstr(&g_mem, q + 0x80u, "#bca");
    tm_put_cstr(&g_mem, q + 0xA0u, "#ccc");

    CHECK(tm_hash_bytes("#abc") == 329u);
    CHECK(tm_hash_bytes("#acb") == 329u);
    CHECK(tm_hash_bytes("#aad") == 329u);
    CHECK(tm_hash_bytes("#bca") == 329u);
    CHECK(tm_hash_bytes("#ab") == 230u);
    CHECK(tm_hash_bytes("#ccc") == 332u);

    tm_set_record(&g_mem, TM_TABLE_BASE, 0u, "#acb", 329u);
    tm_set_record(&g_mem, TM_TABLE_BASE, 1u, "#aad", 329u);
    tm_set_record(&g_mem, TM_TABLE_BASE, 2u, "#ab", 329u);
    tm_set_record(&g_mem, TM_TABLE_BASE, 3u, "#abc", 329u);
    tm_set_record(&g_mem, TM_TABLE_BASE, 4u, "#bca", 329u);

    ret = t39_nl_script_path_462600(&api, q, NULL, &r);
    CHECK(ret == tm_table_record_va(TM_TABLE_BASE, 3u));
    CHECK(r.status == T39_NL_OK);
    CHECK(r.found == 1);
    CHECK(r.record_index == 3u);
    CHECK(r.record_va == tm_table_record_va(TM_TABLE_BASE, 3u));
    CHECK(r.entries_scanned == 4u);
    CHECK(r.hash_matches == 4u);
    CHECK(r.hash == 329u);

    ret = t39_nl_script_path_462600(&api, q + 0x20u, NULL, &r);
    CHECK(ret == tm_table_record_va(TM_TABLE_BASE, 0u));
    CHECK(r.found == 1);
    CHECK(r.record_index == 0u);
    CHECK(r.entries_scanned == 1u);
    CHECK(r.hash_matches == 1u);

    ret = t39_nl_script_path_462600(&api, q + 0x40u, NULL, &r);
    CHECK(ret == tm_table_record_va(TM_TABLE_BASE, 1u));
    CHECK(r.found == 1);
    CHECK(r.record_index == 1u);
    CHECK(r.entries_scanned == 2u);
    CHECK(r.hash_matches == 2u);

    ret = t39_nl_script_path_462600(&api, q + 0x80u, NULL, &r);
    CHECK(ret == tm_table_record_va(TM_TABLE_BASE, 4u));
    CHECK(r.found == 1);
    CHECK(r.record_index == 4u);
    CHECK(r.entries_scanned == 5u);
    CHECK(r.hash_matches == 5u);

    ret = t39_nl_script_path_462600(&api, q + 0xA0u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_OK);
    CHECK(r.found == 0);
    CHECK(r.entries_scanned == (uint32_t)T39_NL_HASH_COUNT);
    CHECK(r.hash_matches == 0u);
    CHECK(r.hash == 332u);

    ret = t39_nl_script_path_462600(&api, q + 0x60u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_OK);
    CHECK(r.found == 0);
    CHECK(r.entries_scanned == (uint32_t)T39_NL_HASH_COUNT);
    CHECK(r.hash_matches == 0u);
    CHECK(r.hash == 230u);

    /* Chain traversal must ignore uninitialized/zero holes and reach the
     * last indexed record of both the '#' and '$' tables. */
    tm_reset();
    tm_put_cstr(&g_mem, q, "#deep");
    tm_set_record(&g_mem, TM_TABLE_BASE, 777u, "#deep",
                  tm_hash_bytes("#deep"));
    ret = t39_nl_script_path_462600(&api, q, NULL, &r);
    CHECK(ret == tm_table_record_va(TM_TABLE_BASE, 777u));
    CHECK(r.found == 1);
    CHECK(r.record_index == 777u);
    CHECK(r.entries_scanned == 778u);
    CHECK(r.hash_matches == 1u);

    tm_put_cstr(&g_mem, q + 0x20u, "#last");
    tm_set_record(&g_mem, TM_TABLE_BASE,
                  (uint32_t)T39_NL_HASH_COUNT - 1u, "#last",
                  tm_hash_bytes("#last"));
    ret = t39_nl_script_path_462600(&api, q + 0x20u, NULL, &r);
    CHECK(ret == tm_table_record_va(TM_TABLE_BASE,
                                    (uint32_t)T39_NL_HASH_COUNT - 1u));
    CHECK(r.found == 1);
    CHECK(r.record_index == (uint32_t)T39_NL_HASH_COUNT - 1u);
    CHECK(r.entries_scanned == (uint32_t)T39_NL_HASH_COUNT);
    CHECK(r.hash_matches == 1u);

    tm_put_cstr(&g_mem, q + 0x40u, "$tail");
    tm_set_record(&g_mem, dollar_base,
                  (uint32_t)T39_NL_DOLLAR_COUNT - 1u, "$tail",
                  tm_hash_bytes("$tail"));
    ret = t39_nl_script_path_462600(&api, q + 0x40u, NULL, &r);
    CHECK(ret == tm_table_record_va(dollar_base,
                                    (uint32_t)T39_NL_DOLLAR_COUNT - 1u));
    CHECK(r.found == 1);
    CHECK(r.record_index == (uint32_t)T39_NL_DOLLAR_COUNT - 1u);
    CHECK(r.entries_scanned == (uint32_t)T39_NL_DOLLAR_COUNT);
    CHECK(r.hash_matches == 1u);

    /* A '#' query never sees a record placed only in the '$' table. */
    tm_put_cstr(&g_mem, q + 0x60u, "#onlydollar");
    tm_set_record(&g_mem, dollar_base, 0u, "#onlydollar",
                  tm_hash_bytes("#onlydollar"));
    ret = t39_nl_script_path_462600(&api, q + 0x60u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.found == 0);
    CHECK(r.entries_scanned == (uint32_t)T39_NL_HASH_COUNT);
}

static void test_loop_and_overflow_bounds(void)
{
    T39NlMemory api;
    T39NlResult r;
    T39NlConfig cfg;
    uint32_t ret;
    uint32_t q = TM_QUERY_BASE;
    const uint8_t path[4] = { (uint8_t)'#', (uint8_t)'a', (uint8_t)'b',
                              (uint8_t)'c' };
    uint8_t bad_path[4] = { (uint8_t)'#', (uint8_t)'a', 0u, (uint8_t)'b' };
    unsigned before32;
    unsigned before8;

    tm_reset();
    api = tm_api(&g_mem);
    tm_put_cstr(&g_mem, q, "#abc");

    before32 = g_mem.read32_calls;
    ret = 0u;
    {
        int found = t39_nl_lookup_table(&api, TM_TABLE_BASE,
                                        (uint32_t)T39_NL_DOLLAR_COUNT + 1u,
                                        path, 4u, NULL, &r);
        CHECK(found == 0);
    }
    CHECK(r.status == T39_NL_ERR_CHAIN_LIMIT);
    CHECK(r.entries_scanned == 0u);
    CHECK(g_mem.read32_calls == before32);

    cfg.max_chain = 3u;
    ret = t39_nl_script_path_462600(&api, q, &cfg, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_CHAIN_LIMIT);
    CHECK(r.entries_scanned == 0u);
    CHECK(r.found == 0);

    cfg.max_chain = (uint32_t)T39_NL_MAX_CHAIN + 1u;
    {
        int found = t39_nl_lookup_table(&api, TM_TABLE_BASE, 4u, path, 4u,
                                        &cfg, &r);
        CHECK(found == 0);
    }
    CHECK(r.status == T39_NL_ERR_CHAIN_LIMIT);
    CHECK(r.entries_scanned == 0u);

    cfg.max_chain = (uint32_t)T39_NL_MAX_CHAIN;
    {
        int found = t39_nl_lookup_table(&api, TM_TABLE_BASE,
                                        (uint32_t)T39_NL_DOLLAR_COUNT,
                                        path, 4u, &cfg, &r);
        CHECK(found == 0);
    }
    CHECK(r.status == T39_NL_OK);
    CHECK(r.entries_scanned == (uint32_t)T39_NL_DOLLAR_COUNT);
    CHECK(r.found == 0);

    {
        int found = t39_nl_lookup_table(&api, TM_TABLE_BASE, 0u, path, 4u,
                                        NULL, &r);
        CHECK(found == 0);
    }
    CHECK(r.status == T39_NL_OK);
    CHECK(r.entries_scanned == 0u);

    {
        int found = t39_nl_lookup_table(&api, 0u, 4u, path, 4u, NULL, &r);
        CHECK(found == 0);
    }
    CHECK(r.status == T39_NL_ERR_UNMAPPED);

    {
        int found = t39_nl_lookup_table(&api, 0xFFFF0000u, 0x100u, path, 4u,
                                        NULL, &r);
        CHECK(found == 0);
    }
    CHECK(r.status == T39_NL_ERR_OVERFLOW);
    CHECK(r.entries_scanned == 0u);

    {
        int found = t39_nl_lookup_table(&api, 0xFFFFFFF0u, 1u, path, 4u,
                                        NULL, &r);
        CHECK(found == 0);
    }
    CHECK(r.status == T39_NL_ERR_OVERFLOW);

    {
        int found = t39_nl_lookup_table(&api, TM_TABLE_BASE, 4u, NULL, 4u,
                                        NULL, &r);
        CHECK(found == 0);
    }
    CHECK(r.status == T39_NL_ERR_ARGUMENT);

    {
        int found = t39_nl_lookup_table(&api, TM_TABLE_BASE, 4u, path, 0u,
                                        NULL, &r);
        CHECK(found == 0);
    }
    CHECK(r.status == T39_NL_ERR_ARGUMENT);

    {
        int found = t39_nl_lookup_table(&api, TM_TABLE_BASE, 4u, path,
                                        (uint32_t)T39_NL_PATH_CAP, NULL, &r);
        CHECK(found == 0);
    }
    CHECK(r.status == T39_NL_ERR_PATH_LIMIT);

    {
        int found = t39_nl_lookup_table(&api, TM_TABLE_BASE, 4u, bad_path,
                                        4u, NULL, &r);
        CHECK(found == 0);
    }
    CHECK(r.status == T39_NL_ERR_ARGUMENT);

    before8 = g_mem.read8_calls;
    {
        int found = t39_nl_lookup_table(NULL, TM_TABLE_BASE, 4u, path, 4u,
                                        NULL, &r);
        CHECK(found == 0);
    }
    CHECK(r.status == T39_NL_ERR_ARGUMENT);
    CHECK(g_mem.read8_calls == before8);
}

static void test_unsupported_branches(void)
{
    T39NlMemory api;
    T39NlResult r;
    uint32_t ret;
    uint32_t q = TM_QUERY_BASE;

    tm_reset();
    api = tm_api(&g_mem);

    tm_put_cstr(&g_mem, q, "#a/b");
    tm_set_record(&g_mem, TM_TABLE_BASE, 0u, "#a/b",
                  tm_hash_bytes("#a/b"));
    ret = t39_nl_script_path_462600(&api, q, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_UNSUPPORTED);
    CHECK(r.entries_scanned == 0u);
    CHECK(r.found == 0);

    tm_put_cstr(&g_mem, q + 0x20u, "$x/y");
    tm_set_record(&g_mem, TM_TABLE_BASE +
                               (uint32_t)T39_NL_DOLLAR_TABLE_OFFSET,
                  0u, "$x/y", tm_hash_bytes("$x/y"));
    ret = t39_nl_script_path_462600(&api, q + 0x20u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_UNSUPPORTED);
    CHECK(r.entries_scanned == 0u);

    tm_put_cstr(&g_mem, q + 0x40u, "#a[b");
    tm_set_record(&g_mem, TM_TABLE_BASE, 0u, "#a[b",
                  tm_hash_bytes("#a[b"));
    ret = t39_nl_script_path_462600(&api, q + 0x40u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_UNSUPPORTED);
    CHECK(r.entries_scanned == 0u);

    tm_put_cstr(&g_mem, q + 0x60u, "$a[b");
    ret = t39_nl_script_path_462600(&api, q + 0x60u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_UNSUPPORTED);
    CHECK(r.entries_scanned == 0u);

    tm_put_cstr(&g_mem, q + 0x80u, "#[/");
    ret = t39_nl_script_path_462600(&api, q + 0x80u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_ERR_UNSUPPORTED);

    tm_put_cstr(&g_mem, q + 0xA0u, "/abc");
    ret = t39_nl_script_path_462600(&api, q + 0xA0u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_OK);
    CHECK(r.entries_scanned == 0u);

    tm_put_cstr(&g_mem, q + 0xC0u, "[abc");
    ret = t39_nl_script_path_462600(&api, q + 0xC0u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_OK);
    CHECK(r.entries_scanned == 0u);

    tm_put_cstr(&g_mem, q + 0xE0u, "abc/");
    ret = t39_nl_script_path_462600(&api, q + 0xE0u, NULL, &r);
    CHECK(ret == 0u);
    CHECK(r.status == T39_NL_OK);
    CHECK(r.entries_scanned == 0u);

    /* A '/' or '[' after the terminating NUL is not part of the C string. */
    tm_reset();
    tm_put_cstr(&g_mem, q, "#ok");
    tm_write8_raw(&g_mem, q + 3u, 0u);
    tm_write8_raw(&g_mem, q + 4u, (uint8_t)'[');
    tm_write8_raw(&g_mem, q + 5u, (uint8_t)'/');
    tm_set_record(&g_mem, TM_TABLE_BASE, 0u, "#ok",
                  tm_hash_bytes("#ok"));
    ret = t39_nl_script_path_462600(&api, q, NULL, &r);
    CHECK(ret == tm_table_record_va(TM_TABLE_BASE, 0u));
    CHECK(r.status == T39_NL_OK);
    CHECK(r.found == 1);
    CHECK(r.record_index == 0u);
}

static void test_lowlevel_table_lookup(void)
{
    T39NlMemory api;
    T39NlResult r;
    uint32_t q = TM_QUERY_BASE;
    const uint8_t p_hit[4] = { (uint8_t)'#', (uint8_t)'a', (uint8_t)'b',
                               (uint8_t)'c' };
    const uint8_t p_miss[4] = { (uint8_t)'#', (uint8_t)'z', (uint8_t)'z',
                                (uint8_t)'z' };
    int found;

    tm_reset();
    api = tm_api(&g_mem);
    tm_set_record(&g_mem, TM_TABLE_BASE, 2u, "#abc", 329u);

    found = t39_nl_lookup_table(&api, TM_TABLE_BASE, 10u, p_hit, 4u,
                                NULL, &r);
    CHECK(found == 1);
    CHECK(r.status == T39_NL_OK);
    CHECK(r.found == 1);
    CHECK(r.record_va == tm_table_record_va(TM_TABLE_BASE, 2u));
    CHECK(r.record_index == 2u);
    CHECK(r.entries_scanned == 3u);
    CHECK(r.hash_matches == 1u);
    CHECK(r.hash == 329u);

    found = t39_nl_lookup_table(&api, TM_TABLE_BASE, 10u, p_hit, 4u,
                                NULL, NULL);
    CHECK(found == 1);

    r.status = T39_NL_ERR_OVERFLOW;
    r.found = 9;
    r.record_va = 0xDEADu;
    r.record_index = 9u;
    r.hash = 9u;
    r.entries_scanned = 9u;
    r.hash_matches = 9u;
    found = t39_nl_lookup_table(&api, TM_TABLE_BASE, 10u, p_miss, 4u,
                                NULL, &r);
    CHECK(found == 0);
    CHECK(r.status == T39_NL_OK);
    CHECK(r.found == 0);
    CHECK(r.record_va == 0u);
    CHECK(r.record_index == 0u);
    CHECK(r.entries_scanned == 10u);
    CHECK(r.hash_matches == 0u);
    CHECK(r.hash == tm_hash_bytes("#zzz"));

    /* 0x7F-byte host path is the maximum accepted, 0x80 is rejected. */
    {
        uint8_t long_path[(uint32_t)T39_NL_PATH_CAP];
        uint32_t i;
        for (i = 0u; i < (uint32_t)T39_NL_PATH_CAP; ++i)
            long_path[i] = (uint8_t)'A';
        found = t39_nl_lookup_table(&api, TM_TABLE_BASE, 4u,
                                    long_path, (uint32_t)T39_NL_PATH_MAX,
                                    NULL, &r);
        CHECK(found == 0);
        CHECK(r.status == T39_NL_OK);
        CHECK(r.entries_scanned == 4u);
        found = t39_nl_lookup_table(&api, TM_TABLE_BASE, 4u,
                                    long_path, (uint32_t)T39_NL_PATH_CAP,
                                    NULL, &r);
        CHECK(found == 0);
        CHECK(r.status == T39_NL_ERR_PATH_LIMIT);
    }

    (void)q;
}

static void test_repeatability_no_state(void)
{
    T39NlMemory api;
    T39NlResult r1;
    T39NlResult r2;
    uint32_t ret1;
    uint32_t ret2;
    uint32_t h1;
    uint32_t h2;
    int eq1;
    int eq2;
    uint32_t q = TM_QUERY_BASE;

    tm_reset();
    api = tm_api(&g_mem);
    tm_put_cstr(&g_mem, q, "#repeat");
    tm_set_record(&g_mem, TM_TABLE_BASE, 9u, "#repeat",
                  tm_hash_bytes("#repeat"));
    tm_put_cstr(&g_mem, q + 0x20u, "#repeat");

    ret1 = t39_nl_script_path_462600(&api, q, NULL, &r1);
    ret2 = t39_nl_script_path_462600(&api, q, NULL, &r2);
    CHECK(ret1 == ret2);
    CHECK(ret1 == tm_table_record_va(TM_TABLE_BASE, 9u));
    CHECK(r1.status == r2.status);
    CHECK(r1.found == r2.found);
    CHECK(r1.record_va == r2.record_va);
    CHECK(r1.record_index == r2.record_index);
    CHECK(r1.hash == r2.hash);
    CHECK(r1.entries_scanned == r2.entries_scanned);
    CHECK(r1.hash_matches == r2.hash_matches);

    CHECK(t39_nl_path_hash_va(&api, q, &h1) == T39_NL_OK);
    CHECK(t39_nl_path_hash_va(&api, q, &h2) == T39_NL_OK);
    CHECK(h1 == h2);
    CHECK(t39_nl_path_compare_va(&api, q, q + 0x20u, &eq1) == T39_NL_OK);
    CHECK(t39_nl_path_compare_va(&api, q, q + 0x20u, &eq2) == T39_NL_OK);
    CHECK(eq1 == 1);
    CHECK(eq1 == eq2);
}

int main(void)
{
    if (!tm_init()) {
        fprintf(stderr, "test memory allocation failed\n");
        return 2;
    }

    test_status_names();
    test_hash_helper();
    test_compare_helper();
    test_prefix_miss_and_trivial();
    test_unmapped_and_global();
    test_hash_collisions_and_chain();
    test_loop_and_overflow_bounds();
    test_unsupported_branches();
    test_lowlevel_table_lookup();
    test_repeatability_no_state();

    printf("T39_NL_TEST assertions=%u failures=%u\n", g_assertions,
           g_failures);
    tm_free();
    return (g_failures == 0u) ? 0 : 1;
}
