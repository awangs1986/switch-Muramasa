/* PLANB T25 P0a: bounded NPA member metadata memo + decompressed payload
 * cache, plus a Win64 differential selftest.  Active only when
 * b04-t25-npa.txt / B04_T25_NPA is native.  The cache never changes the
 * archive lookup rules: metadata misses run the original code verbatim, and
 * payload entries are copied out as fresh malloc blocks to the existing
 * caller ownership contract.  Any archive release clears both caches. */

#define T25_NPA_MEMO_SLOTS 64u
#define T25_NPA_PAYLOAD_SLOTS 16u
#define T25_NPA_PAYLOAD_BUDGET (16u * 1024u * 1024u)
#define T25_NPA_MAX_PATH 600u

typedef struct {
    int used;
    uint64_t stamp;
    char norm[520];
    char path[T25_NPA_MAX_PATH];
    uint32_t arc_gen;
    uint32_t matched;
    uint32_t name_off;
    uint32_t name_size;
    uint32_t name_dir_index;
    uint32_t name_sum;
    uint32_t stored;
    uint32_t expanded;
    uint32_t archive_key;
    uint64_t offset64;
    uint8_t compressed;
    uint8_t encrypted;
} T25NpaMemo;

typedef struct {
    int used;
    uint64_t stamp;
    uint32_t arc_gen;
    uint32_t stored;
    uint32_t expanded;
    uint32_t name_size;
    uint32_t name_sum;
    uint32_t archive_key;
    uint64_t offset64;
    uint8_t compressed;
    uint8_t encrypted;
    uint8_t *data;
} T25NpaPayload;

static T25NpaMemo t25_npa_memo[T25_NPA_MEMO_SLOTS];
static T25NpaPayload t25_npa_payload[T25_NPA_PAYLOAD_SLOTS];
static uint64_t t25_npa_memo_stamp;
static uint64_t t25_npa_payload_stamp;
static size_t t25_npa_payload_bytes;
static uint32_t t25_npa_memo_hits, t25_npa_memo_misses;
static uint32_t t25_npa_payload_hits, t25_npa_payload_misses;
static uint32_t t25_npa_payload_stores, t25_npa_payload_evicts;

static uint32_t t25_npa_gen;
static uint32_t t25_npa_archive_generation;

static void t25_npa_cache_clear(void)
{
    unsigned i;
    for (i = 0; i < T25_NPA_PAYLOAD_SLOTS; ++i) {
        if (t25_npa_payload[i].used && t25_npa_payload[i].data)
            free(t25_npa_payload[i].data);
    }
    memset(t25_npa_memo, 0, sizeof(t25_npa_memo));
    memset(t25_npa_payload, 0, sizeof(t25_npa_payload));
    t25_npa_payload_bytes = 0u;
    t25_npa_memo_stamp = 0u;
    t25_npa_payload_stamp = 0u;
}

static T25NpaMemo *t25_npa_memo_find(uint32_t arc_gen, const char *norm,
                                     const char *path)
{
    unsigned i;
    for (i = 0; i < T25_NPA_MEMO_SLOTS; ++i) {
        T25NpaMemo *m = &t25_npa_memo[i];
        if (!m->used) continue;
        if (m->arc_gen == arc_gen && !strcmp(m->norm, norm) &&
            !strcmp(m->path, path)) {
            m->stamp = ++t25_npa_memo_stamp;
            return m;
        }
    }
    return NULL;
}

static void t25_npa_memo_store(uint32_t arc_gen, const char *norm,
                               const char *path, uint32_t matched,
                               uint32_t name_off, uint32_t name_size,
                               uint32_t name_dir_index, uint32_t name_sum,
                               uint32_t stored, uint32_t expanded,
                               uint32_t archive_key, uint64_t offset64,
                               uint8_t compressed, uint8_t encrypted)
{
    unsigned i, best = 0u;
    T25NpaMemo *m = NULL;
    for (i = 0; i < T25_NPA_MEMO_SLOTS; ++i) {
        if (!t25_npa_memo[i].used) { best = i; m = &t25_npa_memo[i]; break; }
        if (t25_npa_memo[i].stamp < t25_npa_memo[best].stamp) best = i;
    }
    if (!m) m = &t25_npa_memo[best];
    memset(m, 0, sizeof(*m));
    m->used = 1;
    m->stamp = ++t25_npa_memo_stamp;
    snprintf(m->norm, sizeof(m->norm), "%s", norm);
    snprintf(m->path, sizeof(m->path), "%s", path);
    m->arc_gen = arc_gen;
    m->matched = matched;
    m->name_off = name_off;
    m->name_size = name_size;
    m->name_dir_index = name_dir_index;
    m->name_sum = name_sum;
    m->stored = stored;
    m->expanded = expanded;
    m->archive_key = archive_key;
    m->offset64 = offset64;
    m->compressed = compressed;
    m->encrypted = encrypted;
}

static T25NpaPayload *t25_npa_payload_find(uint32_t arc_gen, uint64_t offset64,
                                           uint32_t stored, uint32_t expanded,
                                           uint32_t name_size, uint32_t name_sum,
                                           uint32_t archive_key,
                                           uint8_t compressed, uint8_t encrypted)
{
    unsigned i;
    for (i = 0; i < T25_NPA_PAYLOAD_SLOTS; ++i) {
        T25NpaPayload *p = &t25_npa_payload[i];
        if (!p->used) continue;
        if (p->arc_gen == arc_gen && p->offset64 == offset64 &&
            p->stored == stored && p->expanded == expanded &&
            p->name_size == name_size && p->name_sum == name_sum &&
            p->archive_key == archive_key && p->compressed == compressed &&
            p->encrypted == encrypted) {
            p->stamp = ++t25_npa_payload_stamp;
            return p;
        }
    }
    return NULL;
}

static void t25_npa_payload_evict_one(void)
{
    /* Byte pressure can precede slot exhaustion. Ignore holes, including
     * a free slot zero, and evict the oldest populated entry. */
    unsigned i, best = T25_NPA_PAYLOAD_SLOTS;
    for (i = 0; i < T25_NPA_PAYLOAD_SLOTS; ++i) {
        if (!t25_npa_payload[i].used) continue;
        if (best == T25_NPA_PAYLOAD_SLOTS ||
            t25_npa_payload[i].stamp < t25_npa_payload[best].stamp) best = i;
    }
    if (best == T25_NPA_PAYLOAD_SLOTS) return;
    if (t25_npa_payload[best].used && t25_npa_payload[best].data) {
        t25_npa_payload_bytes -= t25_npa_payload[best].expanded;
        free(t25_npa_payload[best].data);
        ++t25_npa_payload_evicts;
    }
    memset(&t25_npa_payload[best], 0, sizeof(t25_npa_payload[best]));
}

static void t25_npa_payload_store(uint32_t arc_gen, uint64_t offset64,
                                  uint32_t stored, uint32_t expanded,
                                  uint32_t name_size, uint32_t name_sum,
                                  uint32_t archive_key, uint8_t compressed,
                                  uint8_t encrypted, const uint8_t *data)
{
    unsigned i, free_slot = T25_NPA_PAYLOAD_SLOTS;
    T25NpaPayload *p;
    uint8_t *copy;
    if (!data || expanded == 0u || expanded > T25_NPA_PAYLOAD_BUDGET) return;
    if (t25_npa_payload_find(arc_gen, offset64, stored, expanded, name_size,
                             name_sum, archive_key, compressed, encrypted) != NULL)
        return;
    while (t25_npa_payload_bytes + expanded > T25_NPA_PAYLOAD_BUDGET) {
        size_t before = t25_npa_payload_bytes;
        t25_npa_payload_evict_one();
        if (t25_npa_payload_bytes >= before) return;
    }
    for (i = 0; i < T25_NPA_PAYLOAD_SLOTS; ++i) {
        if (!t25_npa_payload[i].used) { free_slot = i; break; }
    }
    if (free_slot == T25_NPA_PAYLOAD_SLOTS) {
        t25_npa_payload_evict_one();
        for (i = 0; i < T25_NPA_PAYLOAD_SLOTS; ++i) {
            if (!t25_npa_payload[i].used) { free_slot = i; break; }
        }
        if (free_slot == T25_NPA_PAYLOAD_SLOTS) return;
    }
    copy = (uint8_t *)malloc(expanded);
    if (!copy) return;
    memcpy(copy, data, expanded);
    p = &t25_npa_payload[free_slot];
    memset(p, 0, sizeof(*p));
    p->used = 1;
    p->stamp = ++t25_npa_payload_stamp;
    p->arc_gen = arc_gen;
    p->stored = stored;
    p->expanded = expanded;
    p->name_size = name_size;
    p->name_sum = name_sum;
    p->archive_key = archive_key;
    p->offset64 = offset64;
    p->compressed = compressed;
    p->encrypted = encrypted;
    p->data = copy;
    t25_npa_payload_bytes += expanded;
    ++t25_npa_payload_stores;
}

/* Called with b04_npa_lock held.  Returns 1 with a fresh malloc block if the
 * exact member payload is cached; otherwise 0 and the caller reads it. */
static int t25_npa_payload_get(uint32_t arc_gen, uint64_t offset64,
                               uint32_t stored, uint32_t expanded,
                               uint32_t name_size, uint32_t name_sum,
                               uint32_t archive_key, uint8_t compressed,
                               uint8_t encrypted, uint8_t **out,
                               uint32_t *out_size)
{
    T25NpaPayload *p;
    uint8_t *copy;
    if (!b04_t25_npa_on || !b04_t25_inited) return 0;
    p = t25_npa_payload_find(arc_gen, offset64, stored, expanded, name_size,
                             name_sum, archive_key, compressed, encrypted);
    if (!p || !p->data) {
        ++t25_npa_payload_misses;
        return 0;
    }
    copy = (uint8_t *)malloc(expanded);
    if (!copy) {
        ++t25_npa_payload_misses;
        return 0;
    }
    memcpy(copy, p->data, expanded);
    *out = copy;
    *out_size = expanded;
    ++t25_npa_payload_hits;
    return 1;
}

/* Accessors used by b04_probe.c while resolving a member under the lock. */
static int t25_npa_memo_lookup(uint32_t arc_gen, const char *norm,
                               const char *path, uint32_t *matched,
                               uint32_t *name_off, uint32_t *name_size,
                               uint32_t *name_dir_index, uint32_t *name_sum,
                               uint32_t *stored, uint32_t *expanded,
                               uint32_t *archive_key, uint64_t *offset64,
                               uint8_t *compressed, uint8_t *encrypted)
{
    T25NpaMemo *m;
    if (!b04_t25_npa_on || !b04_t25_inited) return 0;
    m = t25_npa_memo_find(arc_gen, norm, path);
    if (!m) { ++t25_npa_memo_misses; return 0; }
    ++t25_npa_memo_hits;
    *matched = m->matched;
    *name_off = m->name_off;
    *name_size = m->name_size;
    *name_dir_index = m->name_dir_index;
    *name_sum = m->name_sum;
    *stored = m->stored;
    *expanded = m->expanded;
    *archive_key = m->archive_key;
    *offset64 = m->offset64;
    *compressed = m->compressed;
    *encrypted = m->encrypted;
    return 1;
}

static void t25_npa_memo_add(uint32_t arc_gen, const char *norm,
                             const char *path, uint32_t matched,
                             uint32_t name_off, uint32_t name_size,
                             uint32_t name_dir_index, uint32_t name_sum,
                             uint32_t stored, uint32_t expanded,
                             uint32_t archive_key, uint64_t offset64,
                             uint8_t compressed, uint8_t encrypted)
{
    if (!b04_t25_npa_on || !b04_t25_inited) return;
    t25_npa_memo_store(arc_gen, norm, path, matched, name_off, name_size,
                       name_dir_index, name_sum, stored, expanded,
                       archive_key, offset64, compressed, encrypted);
}

static void t25_npa_report(void)
{
    char line[256];
    snprintf(line, sizeof(line),
             "T25_NPA fast_copy=%llu memo_hit=%u memo_miss=%u payload_hit=%u "
             "payload_miss=%u payload_store=%u evict=%u bytes=%llu",
             (unsigned long long)t25_npa_fast_calls, t25_npa_memo_hits,
             t25_npa_memo_misses, t25_npa_payload_hits, t25_npa_payload_misses,
             t25_npa_payload_stores, t25_npa_payload_evicts,
             (unsigned long long)t25_npa_payload_bytes);
    fprintf(stderr, "%s\n", line);
    b04_sw_evidence(line);
}

#ifndef __SWITCH__
static void t25_test_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

typedef struct {
    const char *name;
    const uint8_t *data;
    uint32_t stored;
    uint32_t expanded;
} T25TestEntry;

static int t25_test_write_npa(const char *dir, const char *arc_name,
                              int compressed, const T25TestEntry *entries,
                              unsigned count)
{
    char path[768];
    uint32_t dir_size = 0u, payload_size = 0u, cursor = 0u, payoff = 0u;
    unsigned i;
    uint8_t *dirbuf, *payload, header[41];
    FILE *f;
    for (i = 0u; i < count; ++i) {
        dir_size += 4u + (uint32_t)strlen(entries[i].name) + 17u;
        payload_size += entries[i].stored;
    }
    dirbuf = (uint8_t *)calloc(1, dir_size ? dir_size : 1u);
    payload = (uint8_t *)calloc(1, payload_size ? payload_size : 1u);
    if (!dirbuf || !payload) { free(dirbuf); free(payload); return 0; }
    for (i = 0u; i < count; ++i) {
        uint32_t nlen = (uint32_t)strlen(entries[i].name);
        uint32_t bias = 1u + (i & 255u) + ((i >> 8) & 255u) +
                        ((i >> 16) & 255u) + (i >> 24);
        uint32_t j;
        uint8_t *info;
        t25_test_put32(dirbuf + cursor, nlen);
        cursor += 4u;
        for (j = 0u; j < nlen; ++j) {
            unsigned ch = (unsigned char)entries[i].name[j];
            dirbuf[cursor + j] = (uint8_t)((ch + 4u * j + bias) & 255u);
        }
        cursor += nlen;
        info = dirbuf + cursor;
        info[0] = 2u;
        t25_test_put32(info + 5, payoff);
        t25_test_put32(info + 9, entries[i].stored);
        t25_test_put32(info + 13, entries[i].expanded);
        memcpy(payload + payoff, entries[i].data, entries[i].stored);
        payoff += entries[i].stored;
        cursor += 17u;
    }
    memset(header, 0, sizeof(header));
    memcpy(header, "NPA\x01", 4u);
    header[15] = (uint8_t)(compressed ? 1 : 0);
    header[16] = 0u;
    t25_test_put32(header + 7, 1u);
    t25_test_put32(header + 11, 1u);
    t25_test_put32(header + 17, count);
    t25_test_put32(header + 37, dir_size);
    snprintf(path, sizeof(path), "%s/%s.npa", dir, arc_name);
    f = fopen(path, "wb");
    if (!f) { free(dirbuf); free(payload); return 0; }
    int ok = fwrite(header, 1, sizeof(header), f) == sizeof(header) &&
             fwrite(dirbuf, 1, dir_size, f) == dir_size &&
             fwrite(payload, 1, payload_size, f) == payload_size;
    fclose(f);
    free(dirbuf);
    free(payload);
    return ok;
}

typedef struct {
    int found;
    uint32_t size, stored, expanded;
    uint8_t *bytes;
} T25NpaResult;

static void t25_test_read_member(const char *path, T25NpaResult *r)
{
    char archive[120] = {0}, entry[160] = {0};
    M11Candidate cache;
    memset(r, 0, sizeof(*r));
    memset(&cache, 0, sizeof(cache));
    r->found = npa_read_member(path, &r->bytes, &r->size, archive, sizeof(archive),
                               entry, sizeof(entry), &r->stored, &r->expanded, &cache);
}

static int t25_test_same(const T25NpaResult *a, const T25NpaResult *b)
{
    if (a->found != b->found) return 0;
    if (!a->found) return 1;
    return a->size == b->size && a->stored == b->stored &&
           a->expanded == b->expanded && a->bytes && b->bytes &&
           memcmp(a->bytes, b->bytes, a->size) == 0;
}

static void t25_test_free(T25NpaResult *r)
{
    free(r->bytes);
    r->bytes = NULL;
}

static void t25_test_release_archives(void)
{
    unsigned i;
    b04_npa_lock();
    for (i = 0; i < NPA_CACHE_SLOTS; ++i) {
        if (npa_archives[i].used) npa_archive_release(&npa_archives[i]);
    }
    t25_npa_cache_clear();
    npa_cache_opens = npa_cache_hits = npa_cache_misses = 0;
    npa_cache_dir_bytes = npa_cache_payload_bytes = 0;
    npa_cache_bytes = 0u;
    b04_npa_unlock();
}

static int t25_npa_selftest(void)
{
    static const uint8_t plain[] = "t25-payload-bytes-0123456789";
    static const uint8_t comp[] = {
        120,156,43,49,50,213,45,72,172,204,201,79,76,209,77,170,44,73,45,214,53,
        48,52,50,54,49,53,51,183,176,4,0,135,46,8,129
    };
    T25TestEntry sys_entries[2];
    T25TestEntry cg_entries[1];
    const char *dir = getenv("B04_T25_SELFTEST_DIR");
    char root[768];
    unsigned long oldlen;
    int saved_mode = b04_t25_npa_on;
    int ok = 1, cases = 0;
    if (!dir || !dir[0]) return 0;
    b04_host_mkdir_p(dir);
    sys_entries[0].name = "data/hello.bin";
    sys_entries[0].data = plain;
    sys_entries[0].stored = (uint32_t)sizeof(plain) - 1u;
    sys_entries[0].expanded = sys_entries[0].stored;
    sys_entries[1].name = "data/num002.bin";
    sys_entries[1].data = plain;
    sys_entries[1].stored = (uint32_t)sizeof(plain) - 1u;
    sys_entries[1].expanded = sys_entries[1].stored;
    cg_entries[0].name = "data/comp.bin";
    cg_entries[0].data = comp;
    cg_entries[0].stored = (uint32_t)sizeof(comp);
    cg_entries[0].expanded = (uint32_t)sizeof(plain) - 1u;
    if (!t25_test_write_npa(dir, "system", 0, sys_entries, 2u) ||
        !t25_test_write_npa(dir, "cg", 1, cg_entries, 1u)) {
        fprintf(stderr, "T25_NPA_SELFTEST write_failed dir=%s\n", dir);
        return 0;
    }
    oldlen = GetEnvironmentVariableA("B04_GAME_ROOT", root, sizeof(root));
    (void)oldlen;
    t25_game_root_override = dir;
    t25_test_release_archives();
    {
        const char *paths[] = {
            "system/data/hello.bin",
            "system/data/num001.bin",
            "cg/data/comp.bin",
            "system/data/missing.bin"
        };
        unsigned pi;
        for (pi = 0u; pi < sizeof(paths) / sizeof(paths[0]); ++pi) {
            T25NpaResult off, on1, on2;
            b04_t25_npa_on = 0;
            t25_test_read_member(paths[pi], &off);
            b04_t25_npa_on = 1;
            t25_test_read_member(paths[pi], &on1);
            t25_test_read_member(paths[pi], &on2);
            ++cases;
            if (!t25_test_same(&off, &on1) || !t25_test_same(&off, &on2)) {
                ok = 0;
                fprintf(stderr, "T25_NPA_SELFTEST mismatch case=%u path=%s\n", pi, paths[pi]);
            }
            if (!strcmp(paths[pi], "cg/data/comp.bin") &&
                (!on2.found || on2.size != (uint32_t)sizeof(plain) - 1u ||
                 memcmp(on2.bytes, plain, sizeof(plain) - 1u) != 0)) {
                ok = 0;
                fprintf(stderr, "T25_NPA_SELFTEST compressed_bytes_mismatch\n");
            }
            t25_test_free(&off); t25_test_free(&on1); t25_test_free(&on2);
        }
    }
    t25_test_release_archives();
    b04_t25_npa_on = saved_mode;
    t25_game_root_override = NULL;
    (void)root;
    if (t25_npa_memo_hits == 0u || t25_npa_payload_hits == 0u) ok = 0;
    fprintf(stderr, "T25_NPA_SELFTEST ok=%d cases=%d memo_hit=%u payload_hit=%u\n",
            ok, cases, t25_npa_memo_hits, t25_npa_payload_hits);
    return ok;
}
#else
static int t25_npa_selftest(void) { return 1; }
#endif
