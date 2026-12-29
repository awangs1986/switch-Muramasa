#include "t39_native_objpath.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TM_MAX_MAPS 8u
#define TM_PATH_BASE 0x10000000u
#define TM_PATH_SIZE 0x2000u
#define TM_NODE_BASE 0x20000000u
#define TM_NODE_SIZE 0x00100000u
#define TM_GLOBAL_BASE 0x00500000u
#define TM_GLOBAL_SIZE 0x00100000u
#define TM_HIGH_BASE 0xFFFF0000u
#define TM_HIGH_SIZE 0x00010000u
#define TM_GLOBAL_FLAG_VA 0x005D4040u
#define TM_GLOBAL_HEAD_VA 0x0055E74Cu
#define TM_GLOBAL_HEAD_ALT_VA 0x0055E768u
#define TM_OBJECT_NAME_OFFSET 0x100u
#define TM_OBJECT_FIRST_CHILD_OFFSET 0x12D8u
#define TM_GLOBAL_OBJ_OFFSET 0x0Cu
#define TM_GLOBAL_NEXT_OFFSET 0x18u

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

static T39OpMemory tm_api(TestMem *m)
{
    T39OpMemory api;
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

static void tm_fill_bytes(TestMem *m, uint32_t va, uint8_t byte,
                          uint32_t len)
{
    uint32_t i;
    for (i = 0u; i < len; ++i)
        tm_write8_raw(m, va + i, byte);
}

static void tm_memset_raw(TestMem *m, uint32_t va, uint8_t value,
                          uint32_t len)
{
    tm_fill_bytes(m, va, value, len);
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
    if (!tm_add_map(&g_mem, TM_PATH_BASE, TM_PATH_SIZE))
        return 0;
    if (!tm_add_map(&g_mem, TM_NODE_BASE, TM_NODE_SIZE))
        return 0;
    if (!tm_add_map(&g_mem, TM_GLOBAL_BASE, TM_GLOBAL_SIZE))
        return 0;
    if (!tm_add_map(&g_mem, TM_HIGH_BASE, TM_HIGH_SIZE))
        return 0;
    return 1;
}

static void tm_free(void)
{
    unsigned i;
    for (i = 0u; i < g_mem.map_count; ++i) {
        free(g_mem.maps[i].data);
        g_mem.maps[i].data = NULL;
    }
    g_mem.map_count = 0u;
}

static uint32_t tm_node_va(unsigned index)
{
    return TM_NODE_BASE + (uint32_t)index * 0x1400u;
}

/* Build a node with key at +0 (0x80-byte field), optional sibling and
 * first-child links.  The node's 0x12E0 body is zeroed first. */
static uint32_t tm_make_node(unsigned index, const char *key,
                             uint32_t next_sibling, uint32_t first_child)
{
    uint32_t va = tm_node_va(index);
    tm_memset_raw(&g_mem, va, 0u, 0x12E0u);
    tm_put_cstr(&g_mem, va + (uint32_t)T39_OP_NODE_KEY_OFFSET, key);
    tm_write32_raw(&g_mem,
                   va + (uint32_t)T39_OP_NODE_NEXT_SIBLING_OFFSET,
                   next_sibling);
    tm_write32_raw(&g_mem,
                   va + (uint32_t)T39_OP_NODE_FIRST_CHILD_OFFSET,
                   first_child);
    return va;
}

/* Global-list objects carry their name at +0x100 and first child at
 * +0x12D8; the 0x12E0 body is zeroed first. */
static uint32_t tm_make_object(unsigned index, const char *name,
                               uint32_t first_child)
{
    uint32_t va = tm_node_va(index);
    tm_memset_raw(&g_mem, va, 0u, 0x12E0u);
    tm_put_cstr(&g_mem, va + (uint32_t)TM_OBJECT_NAME_OFFSET, name);
    tm_write32_raw(&g_mem,
                   va + (uint32_t)TM_OBJECT_FIRST_CHILD_OFFSET,
                   first_child);
    return va;
}

/* Global object-list node: object pointer at +0x0C, next node at +0x18. */
static uint32_t tm_make_global_node(unsigned index, uint32_t obj,
                                    uint32_t next)
{
    uint32_t va = tm_node_va(index);
    tm_memset_raw(&g_mem, va, 0u, 0x40u);
    tm_write32_raw(&g_mem, va + (uint32_t)TM_GLOBAL_OBJ_OFFSET, obj);
    tm_write32_raw(&g_mem, va + (uint32_t)TM_GLOBAL_NEXT_OFFSET, next);
    return va;
}

static void tm_set_global_root(uint32_t flag_value, uint32_t head)
{
    tm_write32_raw(&g_mem, TM_GLOBAL_FLAG_VA, flag_value);
    if (flag_value == (uint32_t)T39_OP_GLOBAL_FLAG_MAGIC) {
        tm_write32_raw(&g_mem, TM_GLOBAL_HEAD_ALT_VA, head);
    } else {
        tm_write32_raw(&g_mem, TM_GLOBAL_HEAD_VA, head);
    }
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
}

static void test_status_names(void)
{
    CHECK(strcmp(t39_op_status_name(T39_OP_OK), "ok") == 0);
    CHECK(strcmp(t39_op_status_name(T39_OP_ERR_ARGUMENT), "argument") == 0);
    CHECK(strcmp(t39_op_status_name(T39_OP_ERR_UNMAPPED), "unmapped") == 0);
    CHECK(strcmp(t39_op_status_name(T39_OP_ERR_OVERFLOW), "overflow") == 0);
    CHECK(strcmp(t39_op_status_name(T39_OP_ERR_PATH_LIMIT), "path_limit") == 0);
    CHECK(strcmp(t39_op_status_name(T39_OP_ERR_CHAIN_LIMIT), "chain_limit") == 0);
    CHECK(strcmp(t39_op_status_name(T39_OP_ERR_UNSUPPORTED), "unsupported") == 0);
    CHECK(strcmp(t39_op_status_name((T39OpStatus)999), "unknown") == 0);
}

static void test_null_empty_and_first_node(void)
{
    T39OpMemory api;
    T39OpResult r;
    uint32_t n0;
    uint32_t p = TM_PATH_BASE;

    tm_reset();
    api = tm_api(&g_mem);
    n0 = tm_make_node(0u, "alpha", 0u, 0u);
    tm_put_cstr(&g_mem, p, "alpha");

    /* arg0 == 0 returns 0 before touching arg1, even if arg1 is unmapped. */
    CHECK(t39_op_resolve_path_44C6F0(&api, 0u, 0xDEAD0000u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);
    CHECK(g_mem.bad_accesses == 0u);

    /* arg1 == 0 returns 0. */
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, 0u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);

    /* Empty path returns 0. */
    tm_put_cstr(&g_mem, p + 0x10u, "");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x10u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);
    CHECK(r.path_len == 0u);

    /* Leading '/' is an empty segment, which 0x0044C7B0 rejects. */
    tm_put_cstr(&g_mem, p + 0x20u, "/alpha");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x20u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);
    CHECK(r.segments_resolved == 0u);

    /* Single node hit; result_va is the node pointer itself. */
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == n0);
    CHECK(r.segments_resolved == 1u);
    CHECK(r.nodes_compared == 1u);
    CHECK(g_mem.bad_accesses == 0u);
}

static void test_sibling_chain_and_exact_compare(void)
{
    T39OpMemory api;
    T39OpResult r;
    uint32_t n0, n1, n2;
    uint32_t p = TM_PATH_BASE;

    tm_reset();
    api = tm_api(&g_mem);
    n2 = tm_make_node(2u, "gamma", 0u, 0u);
    n1 = tm_make_node(1u, "beta", n2, 0u);
    n0 = tm_make_node(0u, "alpha", n1, 0u);

    tm_put_cstr(&g_mem, p, "beta");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == n1);
    CHECK(r.nodes_compared == 2u);

    tm_put_cstr(&g_mem, p + 0x20u, "gamma");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x20u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == n2);
    CHECK(r.nodes_compared == 3u);

    tm_put_cstr(&g_mem, p + 0x40u, "delta");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x40u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);
    CHECK(r.nodes_compared == 3u);

    /* Exact compare: prefix, case and extra suffix all miss. */
    tm_put_cstr(&g_mem, p + 0x60u, "alph");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x60u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);
    tm_put_cstr(&g_mem, p + 0x80u, "alphabet");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x80u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);
    tm_put_cstr(&g_mem, p + 0xA0u, "Alpha");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0xA0u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);
    CHECK(g_mem.bad_accesses == 0u);
}

static void test_nested_segments_and_delimiters(void)
{
    T39OpMemory api;
    T39OpResult r;
    uint32_t f1, f0, n1, n0;
    uint32_t p = TM_PATH_BASE;

    tm_reset();
    api = tm_api(&g_mem);
    f1 = tm_make_node(3u, "cc", 0u, 0u);
    f0 = tm_make_node(2u, "bb", f1, 0u);
    n1 = tm_make_node(1u, "aa2", 0u, 0u);
    n0 = tm_make_node(0u, "aa", n1, f0);

    tm_put_cstr(&g_mem, p, "aa/bb");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == f0);
    CHECK(r.segments_resolved == 2u);
    CHECK(r.nodes_compared == 2u);

    tm_put_cstr(&g_mem, p + 0x20u, "aa/cc");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x20u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == f1);
    CHECK(r.segments_resolved == 2u);
    CHECK(r.nodes_compared == 3u);

    /* Trailing slash returns the found node (resolve-path special case). */
    tm_put_cstr(&g_mem, p + 0x40u, "aa/");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x40u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == n0);
    CHECK(r.segments_resolved == 1u);

    tm_put_cstr(&g_mem, p + 0x60u, "aa/bb/");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x60u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == f0);
    CHECK(r.segments_resolved == 2u);

    /* Double slash: after descending, the next segment is empty -> 0. */
    tm_put_cstr(&g_mem, p + 0x80u, "aa//bb");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x80u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);
    CHECK(r.segments_resolved == 1u);

    /* A same-level sibling must not be reused as a child at level 2. */
    tm_put_cstr(&g_mem, p + 0xA0u, "aa/bb/zz");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0xA0u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);
    CHECK(r.segments_resolved == 2u);

    /* Hit with no first child and more path -> 0. */
    tm_put_cstr(&g_mem, p + 0xC0u, "aa/cc/xx");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0xC0u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);
    CHECK(g_mem.bad_accesses == 0u);
}

static void test_wildcard_tree_paths(void)
{
    T39OpMemory api;
    T39OpResult r;
    uint32_t n0, n1, n2, f0, f1, q;
    uint32_t p = TM_PATH_BASE;
    uint32_t i;
    const uint8_t bytes_path[] = {'a', '*', '/', 'c', '*' };

    tm_reset();
    api = tm_api(&g_mem);
    f1 = tm_make_node(5u, "cc", 0u, 0u);
    f0 = tm_make_node(4u, "cd", f1, 0u);
    n2 = tm_make_node(2u, "gamma", 0u, 0u);
    n1 = tm_make_node(1u, "beta", n2, 0u);
    n0 = tm_make_node(0u, "alpha", n1, f0);

    /* '*' with an empty prefix matches the first candidate itself. */
    tm_put_cstr(&g_mem, p, "*");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == n0);
    CHECK(r.nodes_compared == 1u);
    CHECK(r.segments_resolved == 1u);

    tm_put_cstr(&g_mem, p + 0x20u, "*zzz");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x20u, NULL, &r) == 1);
    CHECK(r.result_va == n0);
    CHECK(r.nodes_compared == 1u);

    tm_put_cstr(&g_mem, p + 0x40u, "a*");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x40u, NULL, &r) == 1);
    CHECK(r.result_va == n0);
    tm_put_cstr(&g_mem, p + 0x60u, "al*zzz");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x60u, NULL, &r) == 1);
    CHECK(r.result_va == n0);
    tm_put_cstr(&g_mem, p + 0x80u, "alpha*");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x80u, NULL, &r) == 1);
    CHECK(r.result_va == n0);
    tm_put_cstr(&g_mem, p + 0xA0u, "b*t");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0xA0u, NULL, &r) == 1);
    CHECK(r.result_va == n1);
    CHECK(r.nodes_compared == 2u);
    tm_put_cstr(&g_mem, p + 0xC0u, "g*");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0xC0u, NULL, &r) == 1);
    CHECK(r.result_va == n2);
    CHECK(r.nodes_compared == 3u);
    tm_put_cstr(&g_mem, p + 0xE0u, "z*");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0xE0u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);
    CHECK(r.nodes_compared == 3u);
    tm_put_cstr(&g_mem, p + 0x100u, "alphax*");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x100u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);

    /* Wildcard in a later segment, including bytes after '*'. */
    tm_put_cstr(&g_mem, p + 0x120u, "a*/c*");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x120u, NULL, &r) == 1);
    CHECK(r.result_va == f0);
    CHECK(r.segments_resolved == 2u);
    tm_put_cstr(&g_mem, p + 0x140u, "a*/cd");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x140u, NULL, &r) == 1);
    CHECK(r.result_va == f0);
    tm_put_cstr(&g_mem, p + 0x160u, "a*/c*/");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x160u, NULL, &r) == 1);
    CHECK(r.result_va == f0);
    tm_put_cstr(&g_mem, p + 0x180u, "a*/d*");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x180u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);
    CHECK(r.segments_resolved == 1u);

    /* Shared bytes API handles wildcards the same way. */
    CHECK(t39_op_resolve_path_bytes(&api, n0, bytes_path, 5u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == f0);
    CHECK(r.segments_resolved == 2u);

    /* Direct find_child helper handles wildcards too. */
    {
        const uint8_t seg[] = {'a', 'l', '*'};
        CHECK(t39_op_find_child_44C7B0(&api, n0, seg, 3u, NULL, &r) == 1);
        CHECK(r.status == T39_OP_OK);
        CHECK(r.result_va == n0);
    }

    /* Wildcard prefix compare reads only k key bytes: a key without any
     * NUL inside its 0x80-byte field still matches a '*' prefix. */
    q = tm_node_va(7u);
    tm_memset_raw(&g_mem, q, 0u, 0x12E0u);
    for (i = 0u; i < 0x80u; ++i)
        tm_write8_raw(&g_mem, q + i, (uint8_t)'Q');
    tm_put_cstr(&g_mem, p + 0x1A0u, "QQ*");
    CHECK(t39_op_resolve_path_44C6F0(&api, q, p + 0x1A0u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == q);
    CHECK(g_mem.bad_accesses == 0u);
}

static void test_global_object_at_paths(void)
{
    T39OpMemory api;
    T39OpResult r;
    uint32_t child1, child2, grand, box, box_node, objA, objB;
    uint32_t atnode, litnode, moneynode, hashnode, root, dead;
    uint32_t p = TM_PATH_BASE;
    static const uint8_t bytes_path[] = {'@','b','o','x','/','c','h','i','l','d'};
    static const uint8_t bytes_star[] = {'@','b','o','x','/','c','*'};

    tm_reset();
    api = tm_api(&g_mem);
    grand = tm_make_node(10u, "grand", 0u, 0u);
    child2 = tm_make_node(12u, "leaf", 0u, 0u);
    child1 = tm_make_node(11u, "child", child2, grand);
    box = tm_make_object(30u, "box", child1);
    box_node = tm_make_global_node(31u, box, 0u);
    tm_set_global_root(0u, box_node);

    tm_put_cstr(&g_mem, p, "@box");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == box);
    CHECK(r.segments_resolved == 0u);
    CHECK(r.global_compared == 1u);

    tm_put_cstr(&g_mem, p + 0x20u, "@box/");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p + 0x20u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);

    tm_put_cstr(&g_mem, p + 0x40u, "@box/child");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p + 0x40u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == child1);
    CHECK(r.segments_resolved == 1u);

    tm_put_cstr(&g_mem, p + 0x60u, "@box/leaf");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p + 0x60u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == child2);
    CHECK(r.nodes_compared == 2u);

    tm_put_cstr(&g_mem, p + 0x80u, "@box/child/grand");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p + 0x80u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == grand);
    CHECK(r.segments_resolved == 2u);

    tm_put_cstr(&g_mem, p + 0xA0u, "@box/child/");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p + 0xA0u, NULL, &r) == 1);
    CHECK(r.result_va == child1);
    tm_put_cstr(&g_mem, p + 0xC0u, "@box/nope");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p + 0xC0u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);
    /* A '*' anywhere in the global argument takes the wildcard branch
     * before '/', so a tail wildcard is matched against global object names,
     * not resolved as a tree wildcard below '@box'. */
    tm_put_cstr(&g_mem, p + 0xE0u, "@box/chi*");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p + 0xE0u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);
    tm_put_cstr(&g_mem, p + 0x100u, "@box/c*/g*");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p + 0x100u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);

    /* Bytes API handles a plain '@' + slash tail resolution; '*' in that
     * tail still takes the global wildcard branch (prefix 'box/c'). */
    CHECK(t39_op_resolve_path_bytes(&api, child1, bytes_path, 10u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == child1);
    CHECK(t39_op_resolve_path_bytes(&api, child1, bytes_star, 7u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);

    /* '@' alone is an empty global argument -> scanned miss 0. */
    tm_put_cstr(&g_mem, p + 0x120u, "@");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p + 0x120u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);
    CHECK(r.global_compared == 1u);

    /* node_va == 0 still wins before reading even an '@' path. */
    CHECK(t39_op_resolve_path_44C6F0(&api, 0u, p, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);
    CHECK(r.path_len == 0u);

    /* '@' only has meaning at a segment start; mid-segment '@', '$' and '#'
     * are literal tree keys. */
    atnode = tm_make_node(20u, "a@b", 0u, 0u);
    tm_put_cstr(&g_mem, p + 0x140u, "a@b");
    CHECK(t39_op_resolve_path_44C6F0(&api, atnode, p + 0x140u, NULL, &r) == 1);
    CHECK(r.result_va == atnode);
    moneynode = tm_make_node(22u, "$money", 0u, 0u);
    tm_put_cstr(&g_mem, p + 0x160u, "$money");
    CHECK(t39_op_resolve_path_44C6F0(&api, moneynode, p + 0x160u, NULL, &r) == 1);
    CHECK(r.result_va == moneynode);
    hashnode = tm_make_node(23u, "#tag", 0u, 0u);
    tm_put_cstr(&g_mem, p + 0x180u, "#tag");
    CHECK(t39_op_resolve_path_44C6F0(&api, hashnode, p + 0x180u, NULL, &r) == 1);
    CHECK(r.result_va == hashnode);
    litnode = tm_make_node(21u, "@lit", 0u, 0u);
    tm_put_cstr(&g_mem, p + 0x1A0u, "@lit");
    CHECK(t39_op_resolve_path_44C6F0(&api, litnode, p + 0x1A0u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);

    /* A later '@' segment still descends first: a node with no first child
     * returns 0 before the global lookup, a node with one reaches '@'. */
    root = tm_make_node(24u, "root", 0u, tm_node_va(25u));
    dead = tm_make_node(26u, "dead", 0u, 0u);
    tm_put_cstr(&g_mem, p + 0x1C0u, "root/@box/child");
    CHECK(t39_op_resolve_path_44C6F0(&api, root, p + 0x1C0u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == child1);
    tm_put_cstr(&g_mem, p + 0x1E0u, "dead/@box/child");
    CHECK(t39_op_resolve_path_44C6F0(&api, dead, p + 0x1E0u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);

    /* The alternate global head is selected only when [0x5D4040] == 0x190. */
    objA = tm_make_object(32u, "aaa", 0u);
    objB = tm_make_object(33u, "bbb", 0u);
    box_node = tm_make_global_node(34u, objA, 0u);
    tm_set_global_root(0u, box_node);
    tm_make_global_node(35u, objB, 0u);
    tm_set_global_root((uint32_t)T39_OP_GLOBAL_FLAG_MAGIC,
                       tm_node_va(35u));
    tm_put_cstr(&g_mem, p + 0x200u, "@bbb");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p + 0x200u, NULL, &r) == 1);
    CHECK(r.result_va == objB);
    tm_put_cstr(&g_mem, p + 0x220u, "@aaa");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p + 0x220u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);
    tm_set_global_root(0u, tm_node_va(34u));
    tm_put_cstr(&g_mem, p + 0x240u, "@aaa");
    CHECK(t39_op_resolve_path_44C6F0(&api, child1, p + 0x240u, NULL, &r) == 1);
    CHECK(r.result_va == objA);
    CHECK(g_mem.bad_accesses == 0u);
}

static void test_global_list_semantics(void)
{
    T39OpMemory api;
    T39OpResult r;
    T39OpConfig cfg;
    uint32_t leaf1, leaf2, leaf0;
    uint32_t obj_alpha, obj_box, obj_box2, obj_boxcar, obj_money, obj_hash;
    uint32_t gn0, gn1, gn2, gn3, gn4, gn5;
    uint32_t zero_head, cyc1, cyc2;
    uint32_t p = TM_PATH_BASE;

    tm_reset();
    api = tm_api(&g_mem);
    leaf1 = tm_make_node(60u, "leaf1", 0u, 0u);
    leaf2 = tm_make_node(61u, "leaf2", 0u, 0u);
    leaf0 = tm_make_node(62u, "leaf0", 0u, 0u);
    obj_alpha = tm_make_object(40u, "alpha", leaf0);
    obj_box = tm_make_object(41u, "box", leaf1);
    obj_box2 = tm_make_object(42u, "box2", leaf2);
    obj_boxcar = tm_make_object(43u, "boxcar", 0u);
    obj_money = tm_make_object(44u, "$money", 0u);
    obj_hash = tm_make_object(45u, "#hash", 0u);
    gn5 = tm_make_global_node(50u, obj_hash, 0u);
    gn4 = tm_make_global_node(51u, obj_money, gn5);
    gn3 = tm_make_global_node(52u, obj_box2, gn4);
    gn2 = tm_make_global_node(53u, obj_boxcar, gn3);
    gn1 = tm_make_global_node(54u, obj_box, gn2);
    gn0 = tm_make_global_node(55u, obj_alpha, gn1);
    tm_set_global_root(0u, gn0);

    tm_put_cstr(&g_mem, p, "@alpha");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p, NULL, &r) == 1);
    CHECK(r.result_va == obj_alpha);
    tm_put_cstr(&g_mem, p + 0x20u, "@box");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x20u, NULL, &r) == 1);
    CHECK(r.result_va == obj_box);
    CHECK(r.global_compared == 2u);
    tm_put_cstr(&g_mem, p + 0x40u, "@box2");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x40u, NULL, &r) == 1);
    CHECK(r.result_va == obj_box2);
    CHECK(r.global_compared == 4u);
    tm_put_cstr(&g_mem, p + 0x60u, "@none");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x60u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);
    CHECK(r.global_compared == 6u);

    /* Slash lookup requires the full object name to equal the prefix. */
    tm_put_cstr(&g_mem, p + 0x80u, "@box/leaf1");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x80u, NULL, &r) == 1);
    CHECK(r.result_va == leaf1);
    tm_put_cstr(&g_mem, p + 0xA0u, "@box2/leaf2");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0xA0u, NULL, &r) == 1);
    CHECK(r.result_va == leaf2);
    tm_put_cstr(&g_mem, p + 0xC0u, "@box2/leaf1");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0xC0u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);

    /* '*' is checked before '/' and ignores everything after '*'. */
    tm_put_cstr(&g_mem, p + 0xE0u, "@bo*");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0xE0u, NULL, &r) == 1);
    CHECK(r.result_va == obj_box);
    tm_put_cstr(&g_mem, p + 0x100u, "@boxc*");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x100u, NULL, &r) == 1);
    CHECK(r.result_va == obj_boxcar);
    tm_put_cstr(&g_mem, p + 0x120u, "@*zzz");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x120u, NULL, &r) == 1);
    CHECK(r.result_va == obj_alpha);
    tm_put_cstr(&g_mem, p + 0x140u, "@*/x");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x140u, NULL, &r) == 1);
    CHECK(r.result_va == obj_alpha);
    tm_put_cstr(&g_mem, p + 0x160u, "@box/le*");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x160u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);
    tm_put_cstr(&g_mem, p + 0x180u, "@bo*/leaf1");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x180u, NULL, &r) == 1);
    CHECK(r.result_va == obj_box);

    /* A '*' before the '$' check means '$' is a literal prefix and the
     * wildcard branch remains read-only and handled. */
    tm_put_cstr(&g_mem, p + 0x1A0u, "@$money*");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x1A0u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == obj_money);

    /* Without '*', '$'/'#' arguments invoke b04_script_path rewrites and
     * are declined fail-closed. */
    tm_put_cstr(&g_mem, p + 0x1C0u, "@$money");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x1C0u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNSUPPORTED);
    tm_put_cstr(&g_mem, p + 0x1E0u, "@#hash");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x1E0u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNSUPPORTED);
    tm_put_cstr(&g_mem, p + 0x200u, "@$money/leaf");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x200u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNSUPPORTED);
    tm_put_cstr(&g_mem, p + 0x220u, "@#/x");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x220u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNSUPPORTED);

    /* A zero object pointer stops the list scan immediately (no skip). */
    zero_head = tm_make_global_node(70u, 0u, gn1);
    tm_set_global_root(0u, zero_head);
    tm_put_cstr(&g_mem, p + 0x240u, "@box");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x240u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);
    CHECK(r.global_compared == 1u);
    tm_put_cstr(&g_mem, p + 0x260u, "@bo*");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x260u, NULL, &r) == 1);
    CHECK(r.result_va == 0u);
    tm_set_global_root(0u, gn0);

    /* Chain limit and cycle protection cover the global list. */
    cfg.max_chain = 1u;
    tm_put_cstr(&g_mem, p + 0x280u, "@alpha");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x280u, &cfg, &r) == 1);
    CHECK(r.result_va == obj_alpha);
    tm_put_cstr(&g_mem, p + 0x2A0u, "@box");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x2A0u, &cfg, &r) == 0);
    CHECK(r.status == T39_OP_ERR_CHAIN_LIMIT);
    cfg.max_chain = 2u;
    tm_put_cstr(&g_mem, p + 0x2C0u, "@boxcar");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x2C0u, &cfg, &r) == 0);
    CHECK(r.status == T39_OP_ERR_CHAIN_LIMIT);
    cyc1 = tm_make_global_node(71u, obj_alpha, 0u);
    cyc2 = tm_make_global_node(72u, obj_box, cyc1);
    tm_write32_raw(&g_mem, cyc1 + (uint32_t)TM_GLOBAL_NEXT_OFFSET, cyc2);
    tm_set_global_root(0u, cyc1);
    cfg.max_chain = 3u;
    tm_put_cstr(&g_mem, p + 0x2E0u, "@zzz");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x2E0u, &cfg, &r) == 0);
    CHECK(r.status == T39_OP_ERR_CHAIN_LIMIT);
    cfg.max_chain = 0u;
    tm_set_global_root(0u, gn0);
    CHECK(g_mem.bad_accesses == 0u);

    /* Recursion depth is bounded fail-closed for chained '@' paths. */
    {
        uint32_t chain_obj = tm_make_object(80u, "a", tm_node_va(81u));
        uint32_t chain_node = tm_make_global_node(82u, chain_obj, 0u);
        uint32_t pos = 0u;
        uint32_t k;
        tm_set_global_root(0u, chain_node);
        for (k = 0u; k < 18u; ++k) {
            tm_write8_raw(&g_mem, p + 0x380u + pos++, (uint8_t)'@');
            tm_write8_raw(&g_mem, p + 0x380u + pos++, (uint8_t)'a');
            tm_write8_raw(&g_mem, p + 0x380u + pos++, (uint8_t)'/');
        }
        tm_write8_raw(&g_mem, p + 0x380u + pos, 0u);
        CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x380u,
                                         NULL, &r) == 0);
        CHECK(r.status == T39_OP_ERR_PATH_LIMIT);
    }

    /* Global wildcard prefix compare needs no NUL after the prefix, while
     * exact path_compare requires a NUL inside the fail-closed bound. */
    {
        uint32_t objq = tm_make_object(83u, "", 0u);
        uint32_t gnq;
        tm_fill_bytes(&g_mem, objq + (uint32_t)TM_OBJECT_NAME_OFFSET,
                      (uint8_t)'Q', 0x400u);
        gnq = tm_make_global_node(84u, objq, 0u);
        tm_set_global_root(0u, gnq);
        tm_put_cstr(&g_mem, p + 0x3C0u, "@QQ*");
        CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x3C0u,
                                         NULL, &r) == 1);
        CHECK(r.status == T39_OP_OK);
        CHECK(r.result_va == objq);
        tm_put_cstr(&g_mem, p + 0x3E0u, "@QQ");
        CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x3E0u,
                                         NULL, &r) == 0);
        CHECK(r.status == T39_OP_ERR_PATH_LIMIT);
    }
    CHECK(g_mem.bad_accesses == 0u);
}

static void test_global_deny_and_bounds(void)
{
    T39OpMemory api;
    T39OpResult r;
    uint32_t leaf, box, gn;
    uint32_t p = TM_PATH_BASE;
    uint32_t high;

    tm_reset();
    api = tm_api(&g_mem);
    leaf = tm_make_node(10u, "leaf", 0u, 0u);
    box = tm_make_object(30u, "box", leaf);
    gn = tm_make_global_node(31u, box, 0u);
    tm_set_global_root(0u, gn);
    tm_put_cstr(&g_mem, p, "@box");
    tm_put_cstr(&g_mem, p + 0x20u, "@box/leaf");
    tm_put_cstr(&g_mem, p + 0x40u, "@nope");

    /* Denied flag, head slot, object name, next pointer, first-child. */
    g_mem.deny_active = 1;
    g_mem.deny_lo = TM_GLOBAL_FLAG_VA;
    g_mem.deny_hi = TM_GLOBAL_FLAG_VA + 4u;
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNMAPPED);
    g_mem.deny_active = 0;

    g_mem.deny_active = 1;
    g_mem.deny_lo = TM_GLOBAL_HEAD_VA;
    g_mem.deny_hi = TM_GLOBAL_HEAD_VA + 4u;
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNMAPPED);
    g_mem.deny_active = 0;

    g_mem.deny_active = 1;
    g_mem.deny_lo = box + (uint32_t)TM_OBJECT_NAME_OFFSET;
    g_mem.deny_hi = g_mem.deny_lo + 4u;
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNMAPPED);
    g_mem.deny_active = 0;

    g_mem.deny_active = 1;
    g_mem.deny_lo = gn + (uint32_t)TM_GLOBAL_NEXT_OFFSET;
    g_mem.deny_hi = g_mem.deny_lo + 4u;
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x40u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNMAPPED);
    g_mem.deny_active = 0;

    g_mem.deny_active = 1;
    g_mem.deny_lo = box + (uint32_t)TM_OBJECT_FIRST_CHILD_OFFSET;
    g_mem.deny_hi = g_mem.deny_lo + 4u;
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x20u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNMAPPED);
    g_mem.deny_active = 0;

    /* Tail length is bounded by the original 0x80-byte copy buffer. */
    {
        uint32_t pos = 0u;
        uint32_t k;
        tm_put_cstr(&g_mem, p + 0x100u, "@box/");
        pos = 5u;
        for (k = 0u; k < 0x80u; ++k)
            tm_write8_raw(&g_mem, p + 0x100u + pos + k, (uint8_t)'A');
        tm_write8_raw(&g_mem, p + 0x100u + pos + 0x80u, 0u);
        CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x100u,
                                         NULL, &r) == 0);
        CHECK(r.status == T39_OP_ERR_PATH_LIMIT);

        tm_put_cstr(&g_mem, p + 0x200u, "@box/");
        pos = 5u;
        for (k = 0u; k < 0x7Fu; ++k)
            tm_write8_raw(&g_mem, p + 0x200u + pos + k, (uint8_t)'z');
        tm_write8_raw(&g_mem, p + 0x200u + pos + 0x7Fu, 0u);
        CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x200u,
                                         NULL, &r) == 1);
        CHECK(r.status == T39_OP_OK);
        CHECK(r.result_va == 0u);
    }

    /* Object field address overflow is fail-closed, not wrapped. */
    gn = tm_make_global_node(32u, 0xFFFFFF80u, 0u);
    tm_set_global_root(0u, gn);
    tm_put_cstr(&g_mem, p + 0x300u, "@x");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x300u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_OVERFLOW);

    /* Name matches at the top of the address space but +0x12D8 overflows. */
    high = TM_HIGH_BASE + TM_HIGH_SIZE - 0x1000u;
    tm_memset_raw(&g_mem, high, 0u, 0x1000u);
    tm_put_cstr(&g_mem, high + (uint32_t)TM_OBJECT_NAME_OFFSET, "box");
    gn = tm_make_global_node(33u, high, 0u);
    tm_set_global_root(0u, gn);
    tm_put_cstr(&g_mem, p + 0x320u, "@box/leaf");
    CHECK(t39_op_resolve_path_44C6F0(&api, 0x1u, p + 0x320u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_OVERFLOW);

    /* Null memory callbacks stay argument errors. */
    CHECK(t39_op_resolve_path_44C6F0(NULL, box, p, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_ARGUMENT);
    CHECK(g_mem.bad_accesses == 0u);
}

static void test_bounds_and_path_limits(void)
{
    T39OpMemory api;
    T39OpResult r;
    uint32_t n0;
    uint32_t p = TM_PATH_BASE;
    uint8_t long_seg[0x80];
    uint32_t i;

    tm_reset();
    api = tm_api(&g_mem);

    for (i = 0u; i < 0x7Fu; ++i)
        long_seg[i] = (uint8_t)('A' + (i % 26u));
    long_seg[0x7Fu] = 0u;

    /* Node key of 0x7F bytes + NUL fits in the 0x80-byte key field. */
    n0 = tm_node_va(0u);
    tm_memset_raw(&g_mem, n0, 0u, 0x12E0u);
    for (i = 0u; i < 0x7Fu; ++i)
        tm_write8_raw(&g_mem, n0 + i, long_seg[i]);
    tm_write8_raw(&g_mem, n0 + 0x7Fu, 0u);
    tm_put_cstr(&g_mem, p, (const char *)long_seg);
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == n0);

    /* Path string of 0x80 A bytes exceeds the original 0x80-byte segment
     * copy budget (no NUL terminator in the frame buffer) -> unhandled. */
    tm_fill_bytes(&g_mem, p + 0x100u, (uint8_t)'B', 0x80u);
    tm_write8_raw(&g_mem, p + 0x100u + 0x80u, 0u);
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x100u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_PATH_LIMIT);

    /* Node key with no NUL in the 0x80-byte field -> unhandled. */
    tm_fill_bytes(&g_mem, n0, (uint8_t)'Z', 0x80u);
    tm_put_cstr(&g_mem, p + 0x300u, "ZZ");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x300u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_PATH_LIMIT);

    /* Guest path with no NUL inside T39_OP_PATH_CAP -> unhandled. */
    tm_fill_bytes(&g_mem, p + 0x400u, (uint8_t)'C',
                  (uint32_t)T39_OP_PATH_CAP);
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x400u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_PATH_LIMIT);

    CHECK(g_mem.bad_accesses == 0u);
}

static void test_unmapped_deny_and_overflow(void)
{
    T39OpMemory api;
    T39OpResult r;
    uint32_t n0, n1;
    uint32_t p = TM_PATH_BASE;
    uint32_t high;
    const uint8_t seg[] = {'a', 'l', 'p', 'h', 'a'};
    const uint8_t path2[] = {'a', 'l', 'p', 'h', 'a', '/', 'b'};

    tm_reset();
    api = tm_api(&g_mem);
    n1 = tm_make_node(1u, "beta", 0u, 0u);
    n0 = tm_make_node(0u, "alpha", n1, 0u);
    tm_put_cstr(&g_mem, p, "alpha");
    tm_put_cstr(&g_mem, p + 0x20u, "alpha/beta");

    /* Unmapped path pointer. */
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, 0xDEAD0000u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNMAPPED);

    /* Path read spans the end of the mapped string mapping. */
    tm_put_cstr(&g_mem, TM_PATH_BASE + TM_PATH_SIZE - 3u, "abc");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0,
                                     TM_PATH_BASE + TM_PATH_SIZE - 3u,
                                     NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNMAPPED);

    /* Sibling pointer read denied -> unhandled unmapped. */
    tm_reset();
    api = tm_api(&g_mem);
    n1 = tm_make_node(1u, "beta", 0u, 0u);
    n0 = tm_make_node(0u, "alpha", n1, 0u);
    tm_put_cstr(&g_mem, p, "nomatch");
    g_mem.deny_active = 1;
    g_mem.deny_lo = n0 + (uint32_t)T39_OP_NODE_NEXT_SIBLING_OFFSET;
    g_mem.deny_hi = g_mem.deny_lo + 4u;
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNMAPPED);
    g_mem.deny_active = 0;

    /* First-child pointer read denied after a first-segment hit -> unhandled. */
    tm_reset();
    api = tm_api(&g_mem);
    n1 = tm_make_node(1u, "beta", 0u, 0u);
    n0 = tm_make_node(0u, "alpha", n1, 0u);
    tm_put_cstr(&g_mem, p, "alpha/beta");
    g_mem.deny_active = 1;
    g_mem.deny_lo = n0 + (uint32_t)T39_OP_NODE_FIRST_CHILD_OFFSET;
    g_mem.deny_hi = g_mem.deny_lo + 4u;
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_UNMAPPED);
    g_mem.deny_active = 0;

    /* Node near the top of the 32-bit address space: sibling field
     * address overflows -> unhandled overflow, not a wrapped read. */
    high = TM_HIGH_BASE + TM_HIGH_SIZE - 0x1000u;
    tm_memset_raw(&g_mem, high, 0u, 0x12E0u);
    tm_put_cstr(&g_mem, high, "alpha");
    tm_put_cstr(&g_mem, p, "zzz");
    CHECK(t39_op_resolve_path_44C6F0(&api, high, p, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_OVERFLOW);
    CHECK(g_mem.bad_accesses == 0u);

    /* Direct helper memory validation and embedded NUL. */
    CHECK(t39_op_find_child_44C7B0(NULL, n0, seg, 5u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_ARGUMENT);
    CHECK(t39_op_resolve_path_bytes(NULL, n0, path2, 7u, NULL, &r) == 0);
    CHECK(r.status == T39_OP_ERR_ARGUMENT);
    {
        const uint8_t bad_path[] = {'a', 0u, 'b'};
        CHECK(t39_op_resolve_path_bytes(&api, n0, bad_path, 3u, NULL, &r) == 0);
        CHECK(r.status == T39_OP_ERR_ARGUMENT);
    }
    CHECK(t39_op_resolve_path_bytes(&api, n0, NULL, 0u, NULL, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == 0u);
}

static void test_chain_limit_and_config(void)
{
    T39OpMemory api;
    T39OpResult r;
    T39OpConfig cfg;
    uint32_t n0, n1, n2;
    uint32_t p = TM_PATH_BASE;

    tm_reset();
    api = tm_api(&g_mem);
    n2 = tm_make_node(2u, "gamma", 0u, 0u);
    n1 = tm_make_node(1u, "beta", n2, 0u);
    n0 = tm_make_node(0u, "alpha", n1, 0u);
    tm_put_cstr(&g_mem, p, "gamma");

    cfg.max_chain = 2u;
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, &cfg, &r) == 0);
    CHECK(r.status == T39_OP_ERR_CHAIN_LIMIT);

    cfg.max_chain = 3u;
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, &cfg, &r) == 1);
    CHECK(r.status == T39_OP_OK);
    CHECK(r.result_va == n2);
    CHECK(r.nodes_compared == 3u);

    cfg.max_chain = (uint32_t)T39_OP_MAX_CHAIN + 1u;
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, &cfg, &r) == 0);
    CHECK(r.status == T39_OP_ERR_CHAIN_LIMIT);

    cfg.max_chain = 0u;
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, &cfg, &r) == 1);
    CHECK(r.result_va == n2);

    /* Direct helper respects max_chain and reports miss/argument cases. */
    {
        const uint8_t seg_g[] = {'g', 'a', 'm', 'm', 'a'};
        CHECK(t39_op_find_child_44C7B0(&api, n0, seg_g, 5u, &cfg, &r) == 1);
        CHECK(r.result_va == n2);
        cfg.max_chain = 1u;
        CHECK(t39_op_find_child_44C7B0(&api, n0, seg_g, 5u, &cfg, &r) == 0);
        CHECK(r.status == T39_OP_ERR_CHAIN_LIMIT);
        cfg.max_chain = 0u;
        CHECK(t39_op_find_child_44C7B0(&api, 0u, seg_g, 5u, &cfg, &r) == 1);
        CHECK(r.result_va == 0u);
        CHECK(t39_op_find_child_44C7B0(&api, n0, NULL, 0u, &cfg, &r) == 1);
        CHECK(r.result_va == 0u);
    }
    CHECK(g_mem.bad_accesses == 0u);
}

static void test_repeatability_and_null_out(void)
{
    T39OpMemory api;
    T39OpResult r1;
    T39OpResult r2;
    T39OpResult r3;
    uint32_t n0, n1;
    uint32_t p = TM_PATH_BASE;
    const uint8_t path[] = {'b', 'e', 't', 'a'};

    tm_reset();
    api = tm_api(&g_mem);
    n1 = tm_make_node(1u, "beta", 0u, 0u);
    n0 = tm_make_node(0u, "alpha", n1, 0u);
    tm_put_cstr(&g_mem, p, "beta");

    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, NULL, &r1) == 1);
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, NULL, &r2) == 1);
    CHECK(r1.status == r2.status);
    CHECK(r1.result_va == r2.result_va);
    CHECK(r1.segments_resolved == r2.segments_resolved);
    CHECK(r1.nodes_compared == r2.nodes_compared);
    CHECK(r1.result_va == n1);

    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p, NULL, NULL) == 1);
    CHECK(t39_op_resolve_path_bytes(&api, n0, path, 4u, NULL, NULL) == 1);
    CHECK(t39_op_find_child_44C7B0(&api, n0, path, 4u, NULL, NULL) == 1);

    r3.status = T39_OP_ERR_UNMAPPED;
    r3.result_va = 0xDEADu;
    r3.segments_resolved = 7u;
    r3.nodes_compared = 9u;
    r3.path_len = 11u;
    tm_put_cstr(&g_mem, p + 0x20u, "beta");
    CHECK(t39_op_resolve_path_44C6F0(&api, n0, p + 0x20u, NULL, &r3) == 1);
    CHECK(r3.status == T39_OP_OK);
    CHECK(r3.result_va == n1);
    CHECK(r3.segments_resolved == 1u);
    CHECK(r3.nodes_compared == 2u);
    CHECK(r3.path_len == 4u);
    CHECK(g_mem.bad_accesses == 0u);
}

int main(void)
{
    if (!tm_init()) {
        fprintf(stderr, "test memory allocation failed\n");
        return 2;
    }

    test_status_names();
    test_null_empty_and_first_node();
    test_sibling_chain_and_exact_compare();
    test_nested_segments_and_delimiters();
    test_wildcard_tree_paths();
    test_global_object_at_paths();
    test_global_list_semantics();
    test_global_deny_and_bounds();
    test_bounds_and_path_limits();
    test_unmapped_deny_and_overflow();
    test_chain_limit_and_config();
    test_repeatability_and_null_out();

    printf("T39_OP_TEST assertions=%u failures=%u\n",
           g_assertions, g_failures);
    tm_free();
    return (g_failures == 0u) ? 0 : 1;
}
