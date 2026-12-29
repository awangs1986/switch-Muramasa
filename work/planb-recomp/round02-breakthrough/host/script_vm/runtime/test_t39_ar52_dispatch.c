#include "t39_ar52_dispatch.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TM_SINGLETON_PAGE 0x005DC000u
#define TM_PAGE_SIZE 0x1000u
#define TM_TABLE_BASE 0x20000000u
#define TM_MAX_RECORDS 8u
#define TM_TABLE_SIZE (TM_MAX_RECORDS * T39_AR52_RECORD_STRIDE)

typedef struct TestMem {
    uint8_t page[TM_PAGE_SIZE];
    uint8_t table[TM_TABLE_SIZE];
    uint32_t mapped_records;
    int writable;
    uint32_t deny_read_lo;
    uint32_t deny_read_hi;
    uint32_t deny_write_lo;
    uint32_t deny_write_hi;
    uint32_t range_calls;
    uint32_t range_writable_calls;
    uint32_t read8_calls;
    uint32_t read32_calls;
    uint32_t write8_calls;
    uint32_t write32_calls;
    uint32_t bad_reads;
    uint32_t bad_writes;
} TestMem;

static TestMem g_mem;
static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        ++g_checks;                                                           \
        if (!(cond)) {                                                        \
            ++g_failures;                                                     \
            fprintf(stderr, "FAIL assertion %u at %s:%d: %s\n", g_checks,     \
                    __FILE__, __LINE__, #cond);                               \
        }                                                                     \
    } while (0)

static int tm_overlaps(uint32_t lo, uint32_t hi, uint32_t a, uint32_t b)
{
    return lo < hi && a < b && lo < b && a < hi;
}

static int tm_covered(const TestMem *m, uint32_t va, uint32_t size)
{
    uint64_t end = (uint64_t)va + (uint64_t)size;
    uint64_t table_end;

    if (size == 0u || end > 0x100000000ULL)
        return 0;
    if (va >= TM_SINGLETON_PAGE &&
        end <= (uint64_t)TM_SINGLETON_PAGE + (uint64_t)TM_PAGE_SIZE)
        return 1;
    table_end = (uint64_t)TM_TABLE_BASE +
                (uint64_t)m->mapped_records *
                    (uint64_t)T39_AR52_RECORD_STRIDE;
    if (m->mapped_records != 0u && va >= TM_TABLE_BASE && end <= table_end)
        return 1;
    return 0;
}

static uint8_t *tm_raw_ptr(TestMem *m, uint32_t va)
{
    if (va >= TM_SINGLETON_PAGE && va < TM_SINGLETON_PAGE + TM_PAGE_SIZE)
        return &m->page[va - TM_SINGLETON_PAGE];
    if (va >= TM_TABLE_BASE && va < TM_TABLE_BASE + (uint32_t)TM_TABLE_SIZE)
        return &m->table[va - TM_TABLE_BASE];
    return NULL;
}

static void tm_raw_write8(TestMem *m, uint32_t va, uint8_t value)
{
    uint8_t *p = tm_raw_ptr(m, va);
    if (p != NULL)
        *p = value;
}

static uint8_t tm_raw_read8(TestMem *m, uint32_t va)
{
    const uint8_t *p = tm_raw_ptr(m, va);
    if (p == NULL)
        return 0u;
    return *p;
}

static void tm_raw_write32(TestMem *m, uint32_t va, uint32_t value)
{
    uint8_t *p = tm_raw_ptr(m, va);
    if (p == NULL)
        return;
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static uint32_t tm_raw_read32(TestMem *m, uint32_t va)
{
    const uint8_t *p = tm_raw_ptr(m, va);
    if (p == NULL)
        return 0u;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void tm_raw_write_double(TestMem *m, uint32_t va, double value)
{
    uint64_t bits = 0u;
    uint32_t i;
    uint8_t *p = tm_raw_ptr(m, va);
    if (p == NULL)
        return;
    memcpy(&bits, &value, sizeof(bits));
    for (i = 0u; i < 8u; ++i)
        p[i] = (uint8_t)((bits >> (8u * i)) & 0xFFu);
}

static double tm_raw_read_double(TestMem *m, uint32_t va)
{
    uint64_t bits = 0u;
    double value = 0.0;
    uint32_t i;
    const uint8_t *p = tm_raw_ptr(m, va);
    if (p == NULL)
        return 0.0;
    for (i = 0u; i < 8u; ++i)
        bits |= ((uint64_t)p[i]) << (8u * i);
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static void tm_raw_put_cstr(TestMem *m, uint32_t va, const char *text)
{
    size_t i = 0u;
    while (text[i] != '\0') {
        tm_raw_write8(m, va + (uint32_t)i, (uint8_t)text[i]);
        ++i;
    }
    tm_raw_write8(m, va + (uint32_t)i, 0u);
}

static int tm_range_ok(void *ctx, uint32_t va, uint32_t size)
{
    TestMem *m = (TestMem *)ctx;
    uint64_t end = (uint64_t)va + (uint64_t)size;
    ++m->range_calls;
    if (!tm_covered(m, va, size))
        return 0;
    if (m->deny_read_lo < m->deny_read_hi &&
        tm_overlaps(m->deny_read_lo, m->deny_read_hi, va, (uint32_t)end))
        return 0;
    return 1;
}

static int tm_range_writable(void *ctx, uint32_t va, uint32_t size)
{
    TestMem *m = (TestMem *)ctx;
    uint64_t end = (uint64_t)va + (uint64_t)size;
    ++m->range_writable_calls;
    if (!m->writable || !tm_covered(m, va, size))
        return 0;
    if (m->deny_write_lo < m->deny_write_hi &&
        tm_overlaps(m->deny_write_lo, m->deny_write_hi, va, (uint32_t)end))
        return 0;
    if (m->deny_read_lo < m->deny_read_hi &&
        tm_overlaps(m->deny_read_lo, m->deny_read_hi, va, (uint32_t)end))
        return 0;
    return 1;
}

static uint8_t tm_read8(void *ctx, uint32_t va)
{
    TestMem *m = (TestMem *)ctx;
    uint8_t *p;
    ++m->read8_calls;
    if (!tm_covered(m, va, 1u)) {
        ++m->bad_reads;
        return 0u;
    }
    p = tm_raw_ptr(m, va);
    if (p == NULL) {
        ++m->bad_reads;
        return 0u;
    }
    return *p;
}

static uint32_t tm_read32(void *ctx, uint32_t va)
{
    TestMem *m = (TestMem *)ctx;
    uint32_t value;
    ++m->read32_calls;
    if (!tm_covered(m, va, 4u)) {
        ++m->bad_reads;
        return 0u;
    }
    value = tm_raw_read32(m, va);
    return value;
}

static void tm_write8(void *ctx, uint32_t va, uint8_t value)
{
    TestMem *m = (TestMem *)ctx;
    ++m->write8_calls;
    if (!m->writable || !tm_covered(m, va, 1u)) {
        ++m->bad_writes;
        return;
    }
    tm_raw_write8(m, va, value);
}

static void tm_write32(void *ctx, uint32_t va, uint32_t value)
{
    TestMem *m = (TestMem *)ctx;
    ++m->write32_calls;
    if (!m->writable || !tm_covered(m, va, 4u)) {
        ++m->bad_writes;
        return;
    }
    tm_raw_write32(m, va, value);
}

static T39Ar52Memory tm_api(TestMem *m)
{
    T39Ar52Memory api;
    api.ctx = m;
    api.range_ok = tm_range_ok;
    api.range_writable = tm_range_writable;
    api.read8 = tm_read8;
    api.read32 = tm_read32;
    api.write8 = tm_write8;
    api.write32 = tm_write32;
    return api;
}

static T39Ar52Config tm_cfg(int on)
{
    T39Ar52Config cfg;
    cfg.b04_t39_fast_eval = on;
    return cfg;
}

static uint32_t tm_record_va(uint32_t index)
{
    return TM_TABLE_BASE + index * (uint32_t)T39_AR52_RECORD_STRIDE;
}

static void tm_reset(TestMem *m)
{
    memset(m, 0, sizeof(*m));
    m->mapped_records = TM_MAX_RECORDS;
    m->writable = 1;
    tm_raw_write32(m, (uint32_t)T39_AR52_SINGLETON_VA, TM_TABLE_BASE);
}

static void tm_zero_record(TestMem *m, uint32_t index)
{
    uint32_t va = tm_record_va(index);
    uint8_t *p = tm_raw_ptr(m, va);
    if (p != NULL)
        memset(p, 0, (size_t)T39_AR52_RECORD_STRIDE);
}

static void tm_init_record(TestMem *m, uint32_t index, const char *name,
                           uint8_t type, double value, const char *text)
{
    uint32_t va = tm_record_va(index);
    uint32_t hash;
    size_t i;

    tm_zero_record(m, index);
    hash = t39_ar52_record_hash((const uint8_t *)name, strlen(name));
    tm_raw_write8(m, va, type);
    tm_raw_write32(m, va + 4u, 1u);
    tm_raw_write32(m, va + 8u, hash);
    tm_raw_write_double(m, va + 0x10u, value);
    for (i = 0u; i <= strlen(name); ++i)
        tm_raw_write8(m, va + 0x18u + (uint32_t)i, (uint8_t)name[i]);
    if (text != NULL)
        tm_raw_put_cstr(m, va + 0x98u, text);
}

static int tm_range_is_zero(TestMem *m, uint32_t va, uint32_t len)
{
    uint32_t i;
    for (i = 0u; i < len; ++i) {
        uint8_t *p = tm_raw_ptr(m, va + i);
        if (p == NULL || *p != 0u)
            return 0;
    }
    return 1;
}

static int tm_record_name_equals(TestMem *m, uint32_t va, const char *name)
{
    size_t len = strlen(name);
    size_t i;
    for (i = 0u; i <= len; ++i) {
        uint8_t *p = tm_raw_ptr(m, va + 0x18u + (uint32_t)i);
        if (p == NULL || *p != (uint8_t)name[i])
            return 0;
    }
    return 1;
}

static int tm_double_is(TestMem *m, uint32_t va, double expected)
{
    double got = tm_raw_read_double(m, va);
    return got == expected;
}

static int tm_string_region_is(TestMem *m, uint32_t va, const char *prefix,
                               uint8_t fill_after)
{
    size_t plen = strlen(prefix);
    size_t i;
    for (i = 0u; i < plen; ++i) {
        uint8_t *p = tm_raw_ptr(m, va + 0x98u + (uint32_t)i);
        if (p == NULL || *p != (uint8_t)prefix[i])
            return 0;
    }
    for (i = plen; i < (size_t)T39_AR52_RECORD_STRING_CAP; ++i) {
        uint8_t *p = tm_raw_ptr(m, va + 0x98u + (uint32_t)i);
        if (p == NULL || *p != fill_after)
            return 0;
    }
    return 1;
}

/* ---- Metadata and record helper tests ---- */

static void test_metadata(void)
{
    int i;
    for (i = 0; i <= (int)T39_AR52_ERR_NOT_MATCH; ++i) {
        const char *n = t39_ar52_status_name((T39Ar52Status)i);
        CHECK(n != NULL);
        CHECK(n[0] != '\0');
        CHECK(strcmp(n, "unknown") != 0);
    }
    CHECK(strcmp(t39_ar52_status_name((T39Ar52Status)999), "unknown") == 0);
    CHECK(strcmp(t39_ar52_builtin_name(T39_AR52_BUILTIN_NONE), "none") == 0);
    CHECK(strcmp(t39_ar52_builtin_name(T39_AR52_BUILTIN_CONQUEST),
                 "Conquest") == 0);
    CHECK(strcmp(t39_ar52_builtin_name(T39_AR52_BUILTIN_ARRAY),
                 "Array") == 0);
    CHECK(strcmp(t39_ar52_builtin_name(T39_AR52_BUILTIN_ASSOC_ARRAY),
                 "AssocArray") == 0);
    CHECK(strcmp(t39_ar52_builtin_name((T39Ar52Builtin)99), "unknown") == 0);

    {
        const char *s = "#ev001";
        uint32_t expect = 0u;
        size_t j;
        for (j = 0u; j < strlen(s); ++j)
            expect += (uint32_t)(uint8_t)s[j];
        CHECK(t39_ar52_record_hash((const uint8_t *)s, strlen(s)) == expect);
        CHECK(t39_ar52_record_hash(NULL, 5u) == 0u);
    }
}

static void test_flag_new_record(void)
{
    TestMem *m = &g_mem;
    T39Ar52Config cfg = tm_cfg(1);
    T39Ar52Memory api;
    T39Ar52FlagResult res;
    const char *src = "#ev001=TRUE";
    uint32_t expect_hash = 0u;
    size_t i;
    int rc;

    tm_reset(m);
    api = tm_api(m);
    for (i = 0u; i < strlen(src) - 5u; ++i)
        expect_hash += (uint32_t)(uint8_t)src[i];

    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 1);
    CHECK(res.status == T39_AR52_OK);
    CHECK(res.record_va == tm_record_va(0u));
    CHECK(res.record_index == 0u);
    CHECK(res.hash == expect_hash);
    CHECK(res.name_len == 6u);
    CHECK(res.source_len == strlen(src));
    CHECK(res.previous_type == 0u);
    CHECK(res.final_type == 2u);
    CHECK(res.created == 1u);
    CHECK(res.string_updated == 0u);
    CHECK(strcmp(res.name, "#ev001") == 0);
    CHECK(strcmp(res.source_text, "#ev001=TRUE") == 0);

    CHECK(tm_raw_read8(m, tm_record_va(0u)) == 2u);
    CHECK(tm_raw_read32(m, tm_record_va(0u) + 4u) == 1u);
    CHECK(tm_raw_read32(m, tm_record_va(0u) + 8u) == expect_hash);
    CHECK(tm_double_is(m, tm_record_va(0u) + 0x10u, 1.0));
    CHECK(tm_record_name_equals(m, tm_record_va(0u), "#ev001"));
    CHECK(tm_range_is_zero(m, tm_record_va(0u) + 0x98u,
                           (uint32_t)T39_AR52_RECORD_STRING_CAP));
    CHECK(tm_range_is_zero(m, tm_record_va(1u),
                           (uint32_t)T39_AR52_RECORD_STRIDE));
    CHECK(m->bad_reads == 0u);
    CHECK(m->bad_writes == 0u);
    CHECK(m->write8_calls != 0u);
    CHECK(m->write32_calls != 0u);
}

static void test_flag_existing_types(void)
{
    TestMem *m = &g_mem;
    T39Ar52Config cfg = tm_cfg(1);
    T39Ar52Memory api;
    T39Ar52FlagResult res;
    int rc;

    /* Existing type 2 row behind two used rows. */
    tm_reset(m);
    api = tm_api(m);
    tm_init_record(m, 0u, "#ev000", 2u, 3.0, "IGN");
    tm_init_record(m, 1u, "#ev002", 2u, 0.5, "KEEP");
    tm_raw_write8(m, tm_record_va(1u) + 0x98u + 16u, (uint8_t)0x5Au);
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)"#ev002=TRUE", 11u, &res);
    CHECK(rc == 1);
    CHECK(res.created == 0u);
    CHECK(res.record_index == 1u);
    CHECK(res.previous_type == 2u);
    CHECK(res.final_type == 2u);
    CHECK(res.string_updated == 0u);
    CHECK(tm_raw_read8(m, tm_record_va(1u)) == 2u);
    CHECK(tm_double_is(m, tm_record_va(1u) + 0x10u, 1.0));
    CHECK(tm_raw_read8(m, tm_record_va(1u) + 0x98u + 16u) == 0x5Au);
    CHECK(tm_record_name_equals(m, tm_record_va(1u), "#ev002"));

    /* Existing type 0 row: string field untouched. */
    tm_reset(m);
    api = tm_api(m);
    tm_init_record(m, 0u, "#ev003", 0u, 7.0, "KEEP2");
    tm_raw_write8(m, tm_record_va(0u) + 0x98u + 16u, (uint8_t)0x33u);
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)"#ev003=TRUE", 11u, &res);
    CHECK(rc == 1);
    CHECK(res.created == 0u);
    CHECK(res.previous_type == 0u);
    CHECK(res.string_updated == 0u);
    CHECK(tm_raw_read8(m, tm_record_va(0u)) == 2u);
    CHECK(tm_double_is(m, tm_record_va(0u) + 0x10u, 1.0));
    CHECK(tm_raw_read8(m, tm_record_va(0u) + 0x98u + 16u) == 0x33u);
    {
        uint8_t *sp = tm_raw_ptr(m, tm_record_va(0u) + 0x98u);
        CHECK(sp != NULL && memcmp(sp, "KEEP2", 6u) == 0);
    }

    /* Existing type 1 row: string zeroed, "TRUE" written, then type=2/1.0. */
    tm_reset(m);
    api = tm_api(m);
    tm_init_record(m, 0u, "#ev004", 1u, 9.25, "OLDSTR");
    {
        uint8_t *sp = tm_raw_ptr(m, tm_record_va(0u) + 0x98u);
        if (sp != NULL)
            memset(sp, 0x5A, (size_t)T39_AR52_RECORD_STRING_CAP);
    }
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)"#ev004=TRUE", 11u, &res);
    CHECK(rc == 1);
    CHECK(res.created == 0u);
    CHECK(res.previous_type == 1u);
    CHECK(res.final_type == 2u);
    CHECK(res.string_updated == 1u);
    CHECK(tm_raw_read8(m, tm_record_va(0u)) == 2u);
    CHECK(tm_double_is(m, tm_record_va(0u) + 0x10u, 1.0));
    CHECK(tm_string_region_is(m, tm_record_va(0u), "TRUE", 0u));

    /* Existing unknown type 9: fail closed with zero writes. */
    tm_reset(m);
    api = tm_api(m);
    tm_init_record(m, 0u, "#ev005", 9u, 4.5, "ODD");
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)"#ev005=TRUE", 11u, &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_RECORD);
    CHECK(m->write8_calls == 0u);
    CHECK(m->write32_calls == 0u);
    CHECK(tm_raw_read8(m, tm_record_va(0u)) == 9u);
    CHECK(tm_double_is(m, tm_record_va(0u) + 0x10u, 4.5));

    /* First unused row wins before a later matching row (exact scan order). */
    tm_reset(m);
    api = tm_api(m);
    tm_init_record(m, 1u, "#ev009", 2u, 0.0, "OLD");
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)"#ev009=TRUE", 11u, &res);
    CHECK(rc == 1);
    CHECK(res.created == 1u);
    CHECK(res.record_index == 0u);
    CHECK(tm_raw_read8(m, tm_record_va(1u)) == 2u);
    CHECK(tm_double_is(m, tm_record_va(1u) + 0x10u, 0.0));
    CHECK(tm_raw_read8(m, tm_record_va(0u)) == 2u);
    CHECK(tm_record_name_equals(m, tm_record_va(0u), "#ev009"));
}

static void test_texture_paths(void)
{
    typedef struct PathCase {
        const char *path;
        const char *expected_name;
    } PathCase;
    static const PathCase good[] = {
        { "/tex/ev001.png", "#ev001" },
        { "/tex/bg_main.bmp", "#bg_main" },
        { "ev002.JPG", "#ev002" },
        { "dir/bg7.JpG", "#bg7" },
        { "ev.png", "#ev" },
        { "bg0012", "#bg001" }
    };
    static const char *bad[] = {
        "ev01",
        "fx001.png",
        "EV001.PNG",
        "ev[1].png",
        "ev=1.png",
        "ev 1.png",
        "ev001.xyz"
    };
    TestMem *m = &g_mem;
    T39Ar52Config cfg = tm_cfg(1);
    T39Ar52Memory api;
    T39Ar52FlagResult res;
    size_t i;

    for (i = 0u; i < sizeof(good) / sizeof(good[0]); ++i) {
        char expected_src[64];
        int rc;
        tm_reset(m);
        api = tm_api(m);
        rc = t39_ar52_texture_flag_true_from_path(
            &cfg, &api, (const uint8_t *)good[i].path, strlen(good[i].path),
            &res);
        CHECK(rc == 1);
        CHECK(res.status == T39_AR52_OK);
        CHECK(strcmp(res.name, good[i].expected_name) == 0);
        {
            size_t nlen = strlen(good[i].expected_name);
            memcpy(expected_src, good[i].expected_name, nlen);
            memcpy(expected_src + nlen, "=TRUE", 6u);
        }
        CHECK(strcmp(res.source_text, expected_src) == 0);
        CHECK(res.source_len == strlen(expected_src));
        CHECK(tm_record_name_equals(m, res.record_va, good[i].expected_name));
    }

    for (i = 0u; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        int rc;
        tm_reset(m);
        api = tm_api(m);
        rc = t39_ar52_texture_flag_true_from_path(
            &cfg, &api, (const uint8_t *)bad[i], strlen(bad[i]), &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_PRECONDITION);
        CHECK(m->write8_calls == 0u);
        CHECK(m->write32_calls == 0u);
    }

    /* Embedded NUL and NULL/empty paths. */
    {
        const uint8_t with_nul[10] = { 'e', 'v', '0', '0', '1', '.',
                                       'p', 'n', 'g', 0u };
        int rc;
        tm_reset(m);
        api = tm_api(m);
        rc = t39_ar52_texture_flag_true_from_path(&cfg, &api, with_nul, 10u,
                                                  &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_ARGUMENT);
        rc = t39_ar52_texture_flag_true_from_path(&cfg, &api, NULL, 0u, &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_ARGUMENT);
    }

    /* Basename > 126 bytes after extension trim. */
    {
        char big[200];
        int rc;
        memset(big, 'a', sizeof(big));
        big[0] = 'e';
        big[1] = 'v';
        memcpy(big + 127u, ".png", 4u);
        tm_reset(m);
        api = tm_api(m);
        rc = t39_ar52_texture_flag_true_from_path(&cfg, &api,
                                                  (const uint8_t *)big, 131u,
                                                  &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_PRECONDITION);
        CHECK(m->write8_calls == 0u);
        CHECK(m->write32_calls == 0u);
    }

    /* Overlong path rejected by the input cap before any memory access. */
    {
        char huge[T39_AR52_PATH_CAP + 8u];
        int rc;
        memset(huge, 'a', sizeof(huge));
        tm_reset(m);
        api = tm_api(m);
        rc = t39_ar52_texture_flag_true_from_path(
            &cfg, &api, (const uint8_t *)huge, sizeof(huge), &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_LIMIT);
        CHECK(m->range_calls == 0u);
    }
}

static void test_flag_abi_and_source_fail(void)
{
    TestMem *m = &g_mem;
    T39Ar52Config on = tm_cfg(1);
    T39Ar52Config off = tm_cfg(0);
    T39Ar52Memory api;
    T39Ar52Memory bad_api;
    T39Ar52FlagResult res;
    const char *src = "#ev001=TRUE";
    int rc;

    tm_reset(m);
    api = tm_api(m);
    rc = t39_ar52_eval_462b42(&off, &api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_DISABLED);
    CHECK(m->range_calls == 0u);
    CHECK(m->write8_calls == 0u);
    CHECK(m->write32_calls == 0u);

    tm_reset(m);
    api = tm_api(m);
    rc = t39_ar52_eval_462b42(&on, &api, 1u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_PRECONDITION);
    CHECK(m->range_calls == 0u);
    rc = t39_ar52_eval_462b42(&on, &api, 0u, 1u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_PRECONDITION);
    CHECK(m->range_calls == 0u);

    {
        const char *bad_src[] = {
            "#ev001=true",
            "#ev001=TRUE;",
            "#ev001=TRUE ",
            "#e=TRUE",
            "#fx001=TRUE",
            "#ev001=FALSE",
            "ev001=TRUE",
            "#ev001=TRUE!"
        };
        size_t i;
        for (i = 0u; i < sizeof(bad_src) / sizeof(bad_src[0]); ++i) {
            tm_reset(m);
            api = tm_api(m);
            rc = t39_ar52_eval_462b42(&on, &api, 0u, 0u,
                                      (const uint8_t *)bad_src[i],
                                      strlen(bad_src[i]), &res);
            CHECK(rc == 0);
            CHECK(res.status == T39_AR52_ERR_PRECONDITION);
            CHECK(m->write8_calls == 0u);
            CHECK(m->write32_calls == 0u);
        }
    }

    {
        const uint8_t nul_src[12] = { '#', 'e', 'v', '0', '0', '1',
                                      '=', 'T', 'R', 'U', 'E', 0u };
        tm_reset(m);
        api = tm_api(m);
        rc = t39_ar52_eval_462b42(&on, &api, 0u, 0u, nul_src, 12u, &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_ARGUMENT);
        rc = t39_ar52_eval_462b42(&on, &api, 0u, 0u, NULL, 0u, &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_ARGUMENT);
        rc = t39_ar52_eval_462b42(&on, &api, 0u, 0u, NULL, 10u, &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_ARGUMENT);
    }

    /* Missing memory callbacks reject before touching memory. */
    tm_reset(m);
    api = tm_api(m);
    bad_api = api;
    bad_api.write8 = NULL;
    rc = t39_ar52_eval_462b42(&on, &bad_api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_ARGUMENT);
    CHECK(m->range_calls == 0u);
    CHECK(m->write8_calls == 0u);

    /* Direct lower-level helper name validation. */
    {
        const uint8_t sym_us[8] = { '#', 'S', 'Y', 'S', 'T', 'E',
                                    'M', '_' };
        const uint8_t slash_name[5] = { '#', 'e', 'v', '/', 'x' };
        const uint8_t brack_name[5] = { '#', 'e', 'v', '[', 'x' };
        const uint8_t nul_name[3] = { '#', 'e', 0u };
        const uint8_t good_name[4] = { '#', 'e', 'v', '9' };
        tm_reset(m);
        api = tm_api(m);
        rc = t39_ar52_set_flag_true(&on, &api, (const uint8_t *)"$ev9", 4u,
                                    &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_PRECONDITION);
        rc = t39_ar52_set_flag_true(&on, &api, sym_us, sizeof(sym_us), &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_PRECONDITION);
        rc = t39_ar52_set_flag_true(&on, &api, slash_name, sizeof(slash_name),
                                    &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_PRECONDITION);
        rc = t39_ar52_set_flag_true(&on, &api, brack_name, sizeof(brack_name),
                                    &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_PRECONDITION);
        rc = t39_ar52_set_flag_true(&on, &api, nul_name, sizeof(nul_name),
                                    &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_ARGUMENT);
        CHECK(m->write8_calls == 0u);
        CHECK(m->write32_calls == 0u);
        CHECK(t39_ar52_set_flag_true(&on, &api, (const uint8_t *)"#ev9", 4u,
                                     NULL) == 0);
        rc = t39_ar52_set_flag_true(&off, &api, good_name, sizeof(good_name),
                                    &res);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_DISABLED);
        CHECK(m->write8_calls == 0u);
        rc = t39_ar52_set_flag_true(&on, &api, good_name, sizeof(good_name),
                                    &res);
        CHECK(rc == 1);
        CHECK(res.status == T39_AR52_OK);
        CHECK(strcmp(res.name, "#ev9") == 0);
        CHECK(strcmp(res.source_text, "#ev9=TRUE") == 0);
    }
}

static void test_flag_memory_fail_closed(void)
{
    TestMem *m = &g_mem;
    T39Ar52Config cfg = tm_cfg(1);
    T39Ar52Memory api;
    T39Ar52FlagResult res;
    const char *src = "#ev006=TRUE";
    int rc;

    /* Singleton not initialized. */
    tm_reset(m);
    tm_raw_write32(m, (uint32_t)T39_AR52_SINGLETON_VA, 0u);
    api = tm_api(m);
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_TABLE_UNINITIALIZED);
    CHECK(m->write8_calls == 0u);
    CHECK(m->write32_calls == 0u);
    CHECK(m->bad_reads == 0u);

    /* Singleton page denied. */
    tm_reset(m);
    m->deny_read_lo = TM_SINGLETON_PAGE;
    m->deny_read_hi = TM_SINGLETON_PAGE + TM_PAGE_SIZE;
    api = tm_api(m);
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_UNMAPPED);
    CHECK(m->write8_calls == 0u);
    CHECK(m->write32_calls == 0u);
    CHECK(m->bad_reads == 0u);

    /* Table completely unmapped. */
    tm_reset(m);
    m->mapped_records = 0u;
    api = tm_api(m);
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_UNMAPPED);
    CHECK(m->write8_calls == 0u);
    CHECK(m->write32_calls == 0u);

    /* New row read-only. */
    tm_reset(m);
    m->writable = 0;
    api = tm_api(m);
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_READONLY);
    CHECK(m->write8_calls == 0u);
    CHECK(m->write32_calls == 0u);
    CHECK(m->bad_writes == 0u);

    /* New row partially read-only: must reject before zeroing anything. */
    tm_reset(m);
    m->deny_write_lo = TM_TABLE_BASE + 0x400u;
    m->deny_write_hi = TM_TABLE_BASE + 0x418u;
    api = tm_api(m);
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_READONLY);
    CHECK(m->write8_calls == 0u);
    CHECK(m->write32_calls == 0u);
    CHECK(m->bad_writes == 0u);

    /* Existing type 1 string field read-only: no type/double write either. */
    tm_reset(m);
    tm_init_record(m, 0u, "#ev006", 1u, 2.5, "OLD");
    m->deny_write_lo = tm_record_va(0u) + 0x98u;
    m->deny_write_hi = tm_record_va(0u) + 0x498u;
    api = tm_api(m);
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_READONLY);
    CHECK(m->write8_calls == 0u);
    CHECK(m->write32_calls == 0u);
    CHECK(m->bad_writes == 0u);
    CHECK(tm_raw_read8(m, tm_record_va(0u)) == 1u);
    CHECK(tm_double_is(m, tm_record_va(0u) + 0x10u, 2.5));
    {
        uint8_t *sp = tm_raw_ptr(m, tm_record_va(0u) + 0x98u);
        CHECK(sp != NULL && memcmp(sp, "OLD", 4u) == 0);
    }

    /* Existing type 2 type/double range read-only. */
    tm_reset(m);
    tm_init_record(m, 0u, "#ev006", 2u, 2.5, "OLD");
    m->deny_write_lo = tm_record_va(0u);
    m->deny_write_hi = tm_record_va(0u) + 0x18u;
    api = tm_api(m);
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_READONLY);
    CHECK(m->write8_calls == 0u);
    CHECK(m->write32_calls == 0u);
    CHECK(m->bad_writes == 0u);
    CHECK(tm_double_is(m, tm_record_va(0u) + 0x10u, 2.5));

    /* Scan hits unmapped next row after a used non-matching row. */
    tm_reset(m);
    m->mapped_records = 1u;
    tm_init_record(m, 0u, "#ev000", 2u, 0.0, "X");
    api = tm_api(m);
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_UNMAPPED);
    CHECK(m->write8_calls == 0u);
    CHECK(m->write32_calls == 0u);

    /* Matching hash but path field lacks NUL inside 0x80 bytes. */
    tm_reset(m);
    api = tm_api(m);
    {
        uint32_t target_hash =
            t39_ar52_record_hash((const uint8_t *)"#ev006", 6u);
        uint32_t i;
        tm_raw_write32(m, tm_record_va(0u) + 4u, 1u);
        tm_raw_write32(m, tm_record_va(0u) + 8u, target_hash);
        for (i = 0u; i < (uint32_t)T39_AR52_RECORD_NAME_CAP; ++i)
            tm_raw_write8(m, tm_record_va(0u) + 0x18u + i, (uint8_t)'A');
    }
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_RECORD);
    CHECK(m->write8_calls == 0u);
    CHECK(m->write32_calls == 0u);

    /* Stale matching hash/path in an unused row is rejected fail-closed. */
    tm_reset(m);
    api = tm_api(m);
    {
        uint32_t target_hash =
            t39_ar52_record_hash((const uint8_t *)"#ev006", 6u);
        tm_raw_write32(m, tm_record_va(0u) + 8u, target_hash);
        tm_raw_put_cstr(m, tm_record_va(0u) + 0x18u, "#ev006");
    }
    rc = t39_ar52_eval_462b42(&cfg, &api, 0u, 0u,
                              (const uint8_t *)src, strlen(src), &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_RECORD);
    CHECK(m->write8_calls == 0u);
    CHECK(m->write32_calls == 0u);
}

/* ---- Engine-interface dispatch tests ---- */

typedef struct MockEngine {
    int rc;
    int calls;
    int wrong_handler;
    T39Ar52Builtin last_builtin;
    char name[32];
    char source[256];
    uint32_t argc;
    char arg_buf[T39_AR52_MAX_ARGS][64];
    uint32_t arg_len[T39_AR52_MAX_ARGS];
    size_t arg_off[T39_AR52_MAX_ARGS];
    uint32_t set_eax;
    int set_has_number;
    double set_number;
} MockEngine;

static void mock_reset(MockEngine *m, int rc)
{
    memset(m, 0, sizeof(*m));
    m->rc = rc;
    m->set_eax = 0x1234u;
    m->set_has_number = 1;
    m->set_number = 42.5;
}

static int mock_copy_call(MockEngine *m, const T39Ar52Call *call,
                          T39Ar52BuiltinResult *out,
                          T39Ar52Builtin expected)
{
    uint32_t i;
    ++m->calls;
    if (call->builtin != expected)
        m->wrong_handler = 1;
    m->last_builtin = call->builtin;
    memset(m->name, 0, sizeof(m->name));
    memset(m->source, 0, sizeof(m->source));
    m->argc = call->argc;
    if (call->name_len < sizeof(m->name)) {
        memcpy(m->name, call->name, call->name_len);
        m->name[call->name_len] = '\0';
    }
    if (call->source_len < sizeof(m->source)) {
        memcpy(m->source, call->source, call->source_len);
        m->source[call->source_len] = '\0';
    }
    for (i = 0u; i < call->argc && i < (uint32_t)T39_AR52_MAX_ARGS; ++i) {
        size_t n = call->args[i].len;
        if (n >= 64u)
            n = 63u;
        memcpy(m->arg_buf[i], call->args[i].text, n);
        m->arg_buf[i][n] = '\0';
        m->arg_len[i] = (uint32_t)n;
        m->arg_off[i] = call->args[i].offset;
    }
    out->eax = m->set_eax;
    out->has_number = m->set_has_number;
    out->number = m->set_number;
    return m->rc;
}

static int mock_conquest(void *ctx, const T39Ar52Call *call,
                         T39Ar52BuiltinResult *out)
{
    return mock_copy_call((MockEngine *)ctx, call, out,
                          T39_AR52_BUILTIN_CONQUEST);
}

static int mock_array(void *ctx, const T39Ar52Call *call,
                      T39Ar52BuiltinResult *out)
{
    return mock_copy_call((MockEngine *)ctx, call, out,
                          T39_AR52_BUILTIN_ARRAY);
}

static int mock_assoc_array(void *ctx, const T39Ar52Call *call,
                            T39Ar52BuiltinResult *out)
{
    return mock_copy_call((MockEngine *)ctx, call, out,
                          T39_AR52_BUILTIN_ASSOC_ARRAY);
}

static T39Ar52EngineOps mock_ops(MockEngine *m)
{
    T39Ar52EngineOps ops;
    ops.ctx = m;
    ops.conquest = mock_conquest;
    ops.array = mock_array;
    ops.assoc_array = mock_assoc_array;
    return ops;
}

static void test_engine_success(void)
{
    MockEngine mock;
    T39Ar52Config cfg = tm_cfg(1);
    T39Ar52EngineOps ops;
    T39Ar52BuiltinResult res;
    T39Ar52DispatchStats stats;
    const char *conquest_src =
        "  Conquest( $ConGameName , $GameName , null )  ";
    const char *array_src = "Array(#Cg[\"bg090_x\"],\"BG\",\"No\",\"bg\")";
    const char *assoc_src = "AssocArray(\"key\",42)";
    int rc;

    /* Generic Conquest with outer whitespace. */
    mock_reset(&mock, 1);
    ops = mock_ops(&mock);
    memset(&stats, 0, sizeof(stats));
    rc = t39_ar52_dispatch_engine_call(&cfg, &ops, conquest_src,
                                       strlen(conquest_src), &res, &stats);
    CHECK(rc == 1);
    CHECK(res.status == T39_AR52_OK);
    CHECK(res.builtin == T39_AR52_BUILTIN_CONQUEST);
    CHECK(res.argc == 3u);
    CHECK(res.eax == 0x1234u);
    CHECK(res.has_number == 1);
    CHECK(res.number == 42.5);
    CHECK(mock.calls == 1);
    CHECK(mock.wrong_handler == 0);
    CHECK(mock.last_builtin == T39_AR52_BUILTIN_CONQUEST);
    CHECK(strcmp(mock.name, "Conquest") == 0);
    CHECK(strcmp(mock.source,
                 "Conquest( $ConGameName , $GameName , null )") == 0);
    CHECK(mock.argc == 3u);
    CHECK(strcmp(mock.arg_buf[0], "$ConGameName") == 0);
    CHECK(strcmp(mock.arg_buf[1], "$GameName") == 0);
    CHECK(strcmp(mock.arg_buf[2], "null") == 0);
    CHECK(mock.arg_len[0] == strlen("$ConGameName"));
    CHECK(mock.arg_off[0] == 10u);
    CHECK(mock.arg_off[1] == 25u);
    CHECK(mock.arg_off[2] == 37u);
    CHECK(stats.attempted == 1u);
    CHECK(stats.handled == 1u);
    CHECK(stats.declined == 0u);
    CHECK(stats.per_builtin_attempted[T39_AR52_BUILTIN_CONQUEST] == 1u);
    CHECK(stats.per_builtin_handled[T39_AR52_BUILTIN_CONQUEST] == 1u);

    /* Array with quoted/bracketed args including quotes in callback slice. */
    mock_reset(&mock, 1);
    ops = mock_ops(&mock);
    memset(&stats, 0, sizeof(stats));
    rc = t39_ar52_dispatch_engine_call(&cfg, &ops, array_src,
                                       strlen(array_src), &res, &stats);
    CHECK(rc == 1);
    CHECK(res.builtin == T39_AR52_BUILTIN_ARRAY);
    CHECK(res.argc == 4u);
    CHECK(mock.calls == 1);
    CHECK(mock.last_builtin == T39_AR52_BUILTIN_ARRAY);
    CHECK(strcmp(mock.name, "Array") == 0);
    CHECK(strcmp(mock.arg_buf[0], "#Cg[\"bg090_x\"]") == 0);
    CHECK(strcmp(mock.arg_buf[1], "\"BG\"") == 0);
    CHECK(strcmp(mock.arg_buf[2], "\"No\"") == 0);
    CHECK(strcmp(mock.arg_buf[3], "\"bg\"") == 0);
    CHECK(stats.per_builtin_handled[T39_AR52_BUILTIN_ARRAY] == 1u);

    /* AssocArray. */
    mock_reset(&mock, 1);
    ops = mock_ops(&mock);
    memset(&stats, 0, sizeof(stats));
    rc = t39_ar52_dispatch_engine_call(&cfg, &ops, assoc_src,
                                       strlen(assoc_src), &res, &stats);
    CHECK(rc == 1);
    CHECK(res.builtin == T39_AR52_BUILTIN_ASSOC_ARRAY);
    CHECK(res.argc == 2u);
    CHECK(mock.calls == 1);
    CHECK(strcmp(mock.name, "AssocArray") == 0);
    CHECK(strcmp(mock.arg_buf[0], "\"key\"") == 0);
    CHECK(strcmp(mock.arg_buf[1], "42") == 0);
    CHECK(stats.per_builtin_attempted[T39_AR52_BUILTIN_ASSOC_ARRAY] == 1u);
    CHECK(stats.per_builtin_handled[T39_AR52_BUILTIN_ASSOC_ARRAY] == 1u);

    /* Quoted comma is not an argument separator. */
    mock_reset(&mock, 1);
    ops = mock_ops(&mock);
    rc = t39_ar52_dispatch_array(&cfg, &ops, "Array(\"a,b\",2)", 14u, &res);
    CHECK(rc == 1);
    CHECK(res.argc == 2u);
    CHECK(strcmp(mock.arg_buf[0], "\"a,b\"") == 0);
    CHECK(strcmp(mock.arg_buf[1], "2") == 0);

    /* Escaped quote inside a string does not terminate the string. */
    mock_reset(&mock, 1);
    ops = mock_ops(&mock);
    {
        const char *esc = "Array(\"a\\\"b,c\",2)";
        rc = t39_ar52_dispatch_array(&cfg, &ops, esc, strlen(esc), &res);
        CHECK(rc == 1);
        CHECK(res.argc == 2u);
        CHECK(strcmp(mock.arg_buf[0], "\"a\\\"b,c\"") == 0);
        CHECK(strcmp(mock.arg_buf[1], "2") == 0);
    }

    /* Explicit function entry points. */
    mock_reset(&mock, 1);
    ops = mock_ops(&mock);
    rc = t39_ar52_dispatch_conquest(&cfg, &ops, "Conquest($a,$b,$c)", 18u,
                                    &res);
    CHECK(rc == 1);
    CHECK(res.builtin == T39_AR52_BUILTIN_CONQUEST);
    CHECK(mock.calls == 1);
    CHECK(mock.argc == 3u);

    mock_reset(&mock, 1);
    ops = mock_ops(&mock);
    rc = t39_ar52_dispatch_array(&cfg, &ops, "Array(1,2)", 10u, &res);
    CHECK(rc == 1);
    CHECK(res.builtin == T39_AR52_BUILTIN_ARRAY);
    CHECK(mock.calls == 1);

    mock_reset(&mock, 1);
    ops = mock_ops(&mock);
    rc = t39_ar52_dispatch_assoc_array(&cfg, &ops, "AssocArray(1,2)", 15u,
                                       &res);
    CHECK(rc == 1);
    CHECK(res.builtin == T39_AR52_BUILTIN_ASSOC_ARRAY);
    CHECK(mock.calls == 1);

    /* Explicit entry rejects another builtin. */
    mock_reset(&mock, 1);
    ops = mock_ops(&mock);
    rc = t39_ar52_dispatch_array(&cfg, &ops, "Conquest(1,2,3)", 15u, &res);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_NOT_MATCH);
    CHECK(mock.calls == 0);
}

static void test_engine_fail_closed(void)
{
    MockEngine mock;
    T39Ar52Config on = tm_cfg(1);
    T39Ar52Config off = tm_cfg(0);
    T39Ar52EngineOps ops;
    T39Ar52BuiltinResult res;
    T39Ar52DispatchStats stats;
    const char *s = "Conquest($a,$b,$c)";
    int rc;

    /* Disabled gate does not call handler or touch stats. */
    mock_reset(&mock, 1);
    ops = mock_ops(&mock);
    memset(&stats, 0, sizeof(stats));
    rc = t39_ar52_dispatch_engine_call(&off, &ops, s, strlen(s), &res,
                                       &stats);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_DISABLED);
    CHECK(mock.calls == 0);
    CHECK(stats.attempted == 0u);
    CHECK(stats.declined == 0u);

    /* NULL arguments. */
    mock_reset(&mock, 1);
    ops = mock_ops(&mock);
    rc = t39_ar52_dispatch_engine_call(&on, NULL, s, strlen(s), &res,
                                       &stats);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_ARGUMENT);
    rc = t39_ar52_dispatch_engine_call(&on, &ops, NULL, 0u, &res, &stats);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_ARGUMENT);
    rc = t39_ar52_dispatch_engine_call(&on, &ops, s, strlen(s), NULL,
                                       &stats);
    CHECK(rc == 0);
    CHECK(t39_ar52_dispatch_array(&on, &ops, s, strlen(s), NULL) == 0);

    /* Missing matching handler. */
    mock_reset(&mock, 1);
    memset(&ops, 0, sizeof(ops));
    ops.ctx = &mock;
    memset(&stats, 0, sizeof(stats));
    rc = t39_ar52_dispatch_engine_call(&on, &ops, s, strlen(s), &res,
                                       &stats);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_NO_HANDLER);
    CHECK(mock.calls == 0);
    CHECK(stats.attempted == 1u);
    CHECK(stats.declined == 1u);
    CHECK(stats.per_builtin_attempted[T39_AR52_BUILTIN_CONQUEST] == 1u);
    CHECK(stats.per_builtin_handled[T39_AR52_BUILTIN_CONQUEST] == 0u);

    /* Handler decline. */
    mock_reset(&mock, 0);
    ops = mock_ops(&mock);
    memset(&stats, 0, sizeof(stats));
    rc = t39_ar52_dispatch_engine_call(&on, &ops, "Array(1,2)", 10u, &res,
                                       &stats);
    CHECK(rc == 0);
    CHECK(res.status == T39_AR52_ERR_DECLINED);
    CHECK(res.builtin == T39_AR52_BUILTIN_ARRAY);
    CHECK(mock.calls == 1);
    CHECK(stats.attempted == 1u);
    CHECK(stats.handled == 0u);
    CHECK(stats.declined == 1u);
    CHECK(stats.per_builtin_attempted[T39_AR52_BUILTIN_ARRAY] == 1u);
    CHECK(stats.per_builtin_handled[T39_AR52_BUILTIN_ARRAY] == 0u);

    /* Unknown/case-mismatched/space-before-paren names. */
    {
        const char *bad_names[] = {
            "Message(\"x\")",
            "conquest($a,$b,$c)",
            "CONQUEST($a,$b,$c)",
            "Conquest ($a,$b,$c)",
            "Arrayy(1)",
            "AssocArra(1,2)"
        };
        size_t i;
        for (i = 0u; i < sizeof(bad_names) / sizeof(bad_names[0]); ++i) {
            mock_reset(&mock, 1);
            ops = mock_ops(&mock);
            memset(&stats, 0, sizeof(stats));
            rc = t39_ar52_dispatch_engine_call(&on, &ops, bad_names[i],
                                               strlen(bad_names[i]), &res,
                                               &stats);
            CHECK(rc == 0);
            CHECK(res.status == T39_AR52_ERR_NOT_MATCH);
            CHECK(mock.calls == 0);
            CHECK(stats.attempted == 1u);
            CHECK(stats.declined == 1u);
        }
    }

    /* Syntax / unsupported failures. */
    {
        typedef struct BadCall {
            const char *src;
            T39Ar52Status want;
        } BadCall;
        static const BadCall bad[] = {
            { "Conquest($a,$b", T39_AR52_ERR_SYNTAX },
            { "Conquest($a,$b))", T39_AR52_ERR_SYNTAX },
            { "Conquest($a,, $c)", T39_AR52_ERR_SYNTAX },
            { "Conquest(,$b,$c)", T39_AR52_ERR_SYNTAX },
            { "Conquest($a,$b,)", T39_AR52_ERR_SYNTAX },
            { "Conquest()", T39_AR52_ERR_SYNTAX },
            { "Conquest(   )", T39_AR52_ERR_SYNTAX },
            { "Conquest(\"unterminated,$b,$c)", T39_AR52_ERR_SYNTAX },
            { "Array(#Cg[\"x\"],2", T39_AR52_ERR_SYNTAX },
            { "Array(#Cg[\"x\"],2]", T39_AR52_ERR_SYNTAX },
            { "Array(#Cg[\"x\",2)", T39_AR52_ERR_UNSUPPORTED },
            { "Conquest($a,Array(1,2),$b)", T39_AR52_ERR_UNSUPPORTED },
            { "Conquest($a,($b),$c)", T39_AR52_ERR_UNSUPPORTED },
            { "   ", T39_AR52_ERR_SYNTAX }
        };
        size_t i;
        for (i = 0u; i < sizeof(bad) / sizeof(bad[0]); ++i) {
            mock_reset(&mock, 1);
            ops = mock_ops(&mock);
            memset(&stats, 0, sizeof(stats));
            rc = t39_ar52_dispatch_engine_call(&on, &ops, bad[i].src,
                                               strlen(bad[i].src), &res,
                                               &stats);
            CHECK(rc == 0);
            CHECK(res.status == bad[i].want);
            CHECK(mock.calls == 0);
            CHECK(stats.attempted == 1u);
            CHECK(stats.declined == 1u);
        }
    }

    /* Embedded NUL in explicit slice. */
    {
        const char nul_src[15] = { 'C', 'o', 'n', 'q', 'u', 'e', 's', 't',
                                   '(', '1', 0, ',', '2', ')', 0 };
        mock_reset(&mock, 1);
        ops = mock_ops(&mock);
        rc = t39_ar52_dispatch_engine_call(&on, &ops, nul_src, 14u, &res,
                                           &stats);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_SYNTAX);
        CHECK(mock.calls == 0);
    }

    /* Input cap. */
    {
        char big[T39_AR52_CALL_INPUT_CAP + 2u];
        memset(big, 'A', sizeof(big));
        mock_reset(&mock, 1);
        ops = mock_ops(&mock);
        rc = t39_ar52_dispatch_engine_call(&on, &ops, big, sizeof(big), &res,
                                           &stats);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_LIMIT);
        CHECK(mock.calls == 0);
    }

    /* Argument count limit (17 args). */
    {
        char buf[128];
        size_t pos = 0u;
        unsigned i;
        memcpy(buf + pos, "Array(", 6u);
        pos += 6u;
        for (i = 0u; i < 17u; ++i) {
            if (i != 0u)
                buf[pos++] = ',';
            buf[pos++] = '1';
        }
        buf[pos++] = ')';
        buf[pos] = '\0';
        mock_reset(&mock, 1);
        ops = mock_ops(&mock);
        rc = t39_ar52_dispatch_engine_call(&on, &ops, buf, pos, &res,
                                           &stats);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_LIMIT);
        CHECK(mock.calls == 0);
    }

    /* 16 args are accepted. */
    {
        char buf[128];
        size_t pos = 0u;
        unsigned i;
        memcpy(buf + pos, "Array(", 6u);
        pos += 6u;
        for (i = 0u; i < 16u; ++i) {
            if (i != 0u)
                buf[pos++] = ',';
            buf[pos++] = '1';
        }
        buf[pos++] = ')';
        buf[pos] = '\0';
        mock_reset(&mock, 1);
        ops = mock_ops(&mock);
        rc = t39_ar52_dispatch_engine_call(&on, &ops, buf, pos, &res,
                                           &stats);
        CHECK(rc == 1);
        CHECK(res.argc == 16u);
        CHECK(mock.calls == 1);
    }

    /* Argument slice length cap (>512 bytes). */
    {
        char buf[600];
        size_t pos = 0u;
        memcpy(buf + pos, "Array(", 6u);
        pos += 6u;
        memset(buf + pos, '1', 520u);
        pos += 520u;
        buf[pos++] = ')';
        buf[pos] = '\0';
        mock_reset(&mock, 1);
        ops = mock_ops(&mock);
        rc = t39_ar52_dispatch_engine_call(&on, &ops, buf, pos, &res,
                                           &stats);
        CHECK(rc == 0);
        CHECK(res.status == T39_AR52_ERR_LIMIT);
        CHECK(mock.calls == 0);
    }
}

typedef struct MockKeyMap {
    const char *prefix;
    const char *key;
    const char *path;
} MockKeyMap;

static int mock_resolve_key(void *ctx, const char *prefix, size_t prefix_len,
                            const char *key, size_t key_len, char *out,
                            size_t cap, size_t *out_len)
{
    const MockKeyMap *map = (const MockKeyMap *)ctx;
    size_t i;
    if (map == NULL) return 0;
    for (i = 0u; map[i].prefix != NULL; ++i) {
        size_t pl = strlen(map[i].prefix);
        size_t kl = strlen(map[i].key);
        size_t ol = strlen(map[i].path);
        if (pl != prefix_len || kl != key_len || ol + 1u > cap)
            continue;
        if (memcmp(prefix, map[i].prefix, pl) == 0u &&
            memcmp(key, map[i].key, kl) == 0u) {
            memcpy(out, map[i].path, ol + 1u);
            *out_len = ol;
            return 1;
        }
    }
    return 0;
}

static int mock_resolve_bad_prefix(void *ctx, const char *prefix,
                                   size_t prefix_len, const char *key,
                                   size_t key_len, char *out, size_t cap,
                                   size_t *out_len)
{
    static const char bad[] = "$Cg/7";
    (void)ctx; (void)prefix; (void)prefix_len; (void)key; (void)key_len;
    if (sizeof(bad) > cap) return 0;
    memcpy(out, bad, sizeof(bad));
    *out_len = sizeof(bad) - 1u;
    return 1;
}

static void test_path_resolution_regressions(void)
{
    static const MockKeyMap map[] = {
        { "#Cg", "bg090_x", "#Cg/7" },
        { "$EndName", "\x89\x47\x97\x63", "$EndName/5" },
        { "$TitleNutName", "Start", "$TitleNutName/2" },
        { "$TitleNutName", "\x8e\x6e\x8e\x85", "$TitleNutName/1" },
        { NULL, NULL, NULL }
    };
    char out[160];
    size_t olen = 0u;

    /* Frame-8 bug: bracket string keys are associative lookups in the
     * original 0x00462870 tail-string table (record+0x498 / +0x0C), never
     * literal path components guessed from the source text. */
    CHECK(t39_ar52_canon_path_arg("#Cg[\"bg090_x\"]",
                                  strlen("#Cg[\"bg090_x\"]"), out,
                                  sizeof(out), &olen) == 0);
    CHECK(t39_ar52_resolve_path_arg("#Cg[\"bg090_x\"]",
                                    strlen("#Cg[\"bg090_x\"]"), out,
                                    sizeof(out), &olen, mock_resolve_key,
                                    (void *)map) == 1);
    CHECK(olen == strlen("#Cg/7") && strcmp(out, "#Cg/7") == 0);
    CHECK(strcmp(out, "#Cg/bg090_x") != 0);

    CHECK(t39_ar52_resolve_path_arg("$EndName[\"\x89\x47\x97\x63\"][0]",
                                    strlen("$EndName[\"\x89\x47\x97\x63\"][0]"),
                                    out, sizeof(out), &olen,
                                    mock_resolve_key, (void *)map) == 1);
    CHECK(strcmp(out, "$EndName/5/0") == 0);

    CHECK(t39_ar52_resolve_path_arg("$TitleNutName[\x8e\x6e\x8e\x85]",
                                    strlen("$TitleNutName[\x8e\x6e\x8e\x85]"),
                                    out, sizeof(out), &olen,
                                    mock_resolve_key, (void *)map) == 1);
    CHECK(strcmp(out, "$TitleNutName/1") == 0);

    CHECK(t39_ar52_resolve_path_arg("$TitleNutName[Start]",
                                    strlen("$TitleNutName[Start]"), out,
                                    sizeof(out), &olen, mock_resolve_key,
                                    (void *)map) == 1);
    CHECK(strcmp(out, "$TitleNutName/2") == 0);

    CHECK(t39_ar52_canon_path_arg("#arr[0][12]", strlen("#arr[0][12]"),
                                  out, sizeof(out), &olen) == 1);
    CHECK(strcmp(out, "#arr/0/12") == 0);
    CHECK(t39_ar52_canon_path_arg("$Root/Sub[007]", strlen("$Root/Sub[007]"),
                                  out, sizeof(out), &olen) == 1);
    CHECK(strcmp(out, "$Root/Sub/7") == 0);

    /* Fail closed: missing key, variable-bracket expression, bad resolver
     * path or unsafe literal all decline so the original body runs. */
    CHECK(t39_ar52_resolve_path_arg("#Cg[\"missing\"]",
                                    strlen("#Cg[\"missing\"]"), out,
                                    sizeof(out), &olen, mock_resolve_key,
                                    (void *)map) == 0);
    CHECK(t39_ar52_resolve_path_arg("#arr[$i]", strlen("#arr[$i]"), out,
                                    sizeof(out), &olen, mock_resolve_key,
                                    (void *)map) == 0);
    CHECK(t39_ar52_resolve_path_arg("#Cg[\"bg090_x\"]",
                                    strlen("#Cg[\"bg090_x\"]"), out,
                                    sizeof(out), &olen,
                                    mock_resolve_bad_prefix, NULL) == 0);
    CHECK(t39_ar52_canon_path_arg("Cg", 2u, out, sizeof(out), &olen) == 0);
    CHECK(t39_ar52_canon_path_arg("#Cg[]", 5u, out, sizeof(out), &olen) == 0);
    CHECK(t39_ar52_canon_path_arg("#Cg[", 4u, out, sizeof(out), &olen) == 0);
    CHECK(t39_ar52_canon_path_arg("#Cg[\"bad/key\"]",
                                  strlen("#Cg[\"bad/key\"]"), out,
                                  sizeof(out), &olen) == 0);
}

int main(void)
{
    g_checks = 0u;
    g_failures = 0u;

    test_metadata();
    test_flag_new_record();
    test_flag_existing_types();
    test_texture_paths();
    test_flag_abi_and_source_fail();
    test_flag_memory_fail_closed();
    test_engine_success();
    test_engine_fail_closed();
    test_path_resolution_regressions();

    printf("T39_AR52_DISPATCH_TESTS checks=%u failures=%u\n", g_checks,
           g_failures);
    if (g_failures != 0u)
        return 1;
    return 0;
}
