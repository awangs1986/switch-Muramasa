/* T15-Sidx: O(1) hash-indexed script function lookup for 0x004130A0
 * (b04_nat_worker_script_lookup).
 *
 * The engine stores ~1,400 NSS function nodes (each 0x9F40 bytes = ~56 MiB
 * total) in a doubly-linked list rooted at (base + 0x2C130), linked via
 * +0x1EB4 (next) / +0x1EB8 (prev). During Chapter 1 gameplay, 0x004130A0 is
 * called ~600k times (~3.3k/s), walking ~660M scattered heap nodes (~45s of
 * single-core L2/DRAM pointer-chasing on tid=4).
 *
 * Invalidation hooks at every list mutation site (0x00473EAF init, 0x00473A27
 * append, 0x00473CE7 unlink, 0x00473632/DC/E2 type=8 & name write) plus
 * release_guest_range() invalidate the cached topology at known mutation sites.
 * Every hash hit also re-validates live guest memory (type==8, name bytes,
 * kind, cur, end) and self-heals on any unexpected in-place mutation.
 *
 * Control file: sdmc:/muramasa/b04-t15-sidx.txt (or env B04_T15_SIDX):
 *   "on" / "native" (explicit opt-in; absent defaults off except script verify)
 *   "off"           (disable O(1) index, fall back to T14 linear scan)
 *   "verify"        (run BOTH O(1) index and full O(N) scan, check 0-diff)
 */

#define T15_SIDX_MAX_NODES 8192u
#define T15_SIDX_BUCKETS   4096u
#define T15_SIDX_MASK      (T15_SIDX_BUCKETS - 1u)

enum {
    T15_SIDX_FALLBACK = 0,
    T15_SIDX_DONE     = 1, /* not found (or flag=1 only), return out_result */
    T15_SIDX_FOUND    = 2  /* action==2 hit: hand (out_node, out_flag) to loc_004130D4 */
};

typedef struct {
    uint32_t node_va;
    uint32_t hash;
    uint16_t name_len;
    int16_t  next;
} T15SidxEntry;

static unsigned t15_sidx_mode = 0u; /* 0=off, 1=on, 2=verify */
static volatile uint32_t b04_t15_slist_gen = 1u;
static volatile uint32_t t15_sidx_lock_word = 0;

static struct {
    uint32_t base_va;
    uint32_t built_gen;
    uint32_t count;
    int valid;
    int16_t head[T15_SIDX_BUCKETS];
    T15SidxEntry entries[T15_SIDX_MAX_NODES];
} g_t15_sidx;

static volatile uint64_t t15_sidx_stats[10];
/* 0: calls, 1: hit_done, 2: hit_found, 3: rebuilds, 4: fallback,
 * 5: stale, 6: checked, 7: bad, 8: bucket_probes, 9: max_nodes */

void b04_t15_slist_invalidate(void)
{
#ifdef _MSC_VER
    InterlockedIncrement((volatile LONG *)&b04_t15_slist_gen);
#else
    __atomic_fetch_add(&b04_t15_slist_gen, 1u, __ATOMIC_RELEASE);
#endif
}

static inline int t15_sidx_try_lock(void)
{
#ifdef _MSC_VER
    return InterlockedCompareExchange((volatile LONG *)&t15_sidx_lock_word, 1, 0) == 0;
#else
    return __atomic_exchange_n(&t15_sidx_lock_word, 1, __ATOMIC_ACQUIRE) == 0;
#endif
}

static inline void t15_sidx_unlock(void)
{
    b04_atomic_store_u32(&t15_sidx_lock_word, 0u);
}

static void t15_sidx_init(void)
{
    char opt[16] = {0};
#ifdef __SWITCH__
    FILE *f = fopen("sdmc:/muramasa/b04-t15-sidx.txt", "rb");
    if (f) {
        if (!fgets(opt, sizeof(opt), f)) opt[0] = 0;
        opt[strcspn(opt, "\r\n")] = 0;
        fclose(f);
    }
#else
    const char *env = getenv("B04_T15_SIDX");
    if (env && strlen(env) < sizeof(opt)) memcpy(opt, env, strlen(env) + 1u);
#endif
    if (!strcmp(opt, "off") || !strcmp(opt, "0")) t15_sidx_mode = 0u;
    else if (!strcmp(opt, "verify") || !strcmp(opt, "2")) t15_sidx_mode = 2u;
    else if (!strcmp(opt, "on") || !strcmp(opt, "native") || !strcmp(opt, "1")) t15_sidx_mode = 1u;
    else t15_sidx_mode = (t14_script_mode == 2u) ? 2u : 0u;
}

static void t15_sidx_report(void)
{
    unsigned long long a[10];
    for (unsigned i = 0; i < 10u; ++i) a[i] = (unsigned long long)t08_add(t15_sidx_stats + i, 0);
    if (!a[0] && !a[3]) return;
    char line[300];
    snprintf(line, sizeof(line),
             "T15_SIDX mode=%u calls=%llu done=%llu found=%llu rebuilds=%llu fb=%llu "
             "stale=%llu probes=%llu max_n=%llu checked=%llu bad=%llu",
             t15_sidx_mode, a[0], a[1], a[2], a[3], a[4],
             a[5], a[8], a[9], a[6], a[7]);
    t08_emit(line);
}

static inline int t15_sidx_is_delim(uint8_t c, uint8_t next_c)
{
    if (c == '(' || c == ' ' || c == 9u || c == 0x0Du || c == 0x0Au) return 1;
    if (c == 0x81u && next_c == 0x40u) return 1;
    return 0;
}

static inline uint32_t t15_sidx_fnv1a(const uint8_t *s, uint32_t len)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < len; ++i) {
        h ^= (uint32_t)s[i];
        h *= 16777619u;
    }
    return h;
}

/* T25 P1: small direct-mapped result memo on top of the live SIDX index.  It
 * stores the exact token bytes, list generation, base and outcome; positive
 * entries are revalidated against live guest memory on every hit, and a
 * generation change invalidates the slot implicitly. */
#define T25_SIDX_CACHE_SLOTS 64u
#define T25_SIDX_TOKEN_MAX 64u
typedef struct {
    uint32_t gen;
    uint32_t base;
    uint32_t hash;
    uint32_t node_va;
    uint16_t len;
    uint8_t valid;
    uint8_t kind;
    uint8_t flag;
    uint8_t bytes[T25_SIDX_TOKEN_MAX];
} T25SidxCache;
static T25SidxCache t25_sidx_cache[T25_SIDX_CACHE_SLOTS];

static void t25_sidx_cache_put(uint32_t gen, uint32_t base, uint32_t h,
                               const uint8_t *bound, uint32_t len,
                               uint8_t kind, uint8_t flag, uint32_t node)
{
    T25SidxCache *c;
    /* With flag set an earlier node of this name was skipped because of
     * mutable kind/cur/end. It can become eligible without a generation
     * bump. Neither the miss nor a later same-name winner is stable. */
    if (!b04_t25_sidx_on || flag || len > T25_SIDX_TOKEN_MAX) return;
    c = &t25_sidx_cache[h & (T25_SIDX_CACHE_SLOTS - 1u)];
    memset(c, 0, sizeof(*c));
    c->gen = gen;
    c->base = base;
    c->hash = h;
    c->node_va = node;
    c->len = (uint16_t)len;
    c->valid = 1u;
    c->kind = kind;
    c->flag = flag;
    if (len) memcpy(c->bytes, bound, len);
}

static void t25_sidx_report(void)
{
    char line[160];
    if (!b04_t25_sidx_on) return;
    snprintf(line, sizeof(line), "T25_SIDX cache_hit=%llu cache_miss=%llu",
             (unsigned long long)t25_sidx_cache_hits,
             (unsigned long long)t25_sidx_cache_misses);
    fprintf(stderr, "%s\n", line);
    b04_sw_evidence(line);
}

static int t15_sidx_rebuild_locked(uint32_t base, uint32_t gen)
{
    g_t15_sidx.valid = 0;
    g_t15_sidx.count = 0u;
    memset(g_t15_sidx.head, -1, sizeof(g_t15_sidx.head));
    int16_t tail[T15_SIDX_BUCKETS];
    memset(tail, -1, sizeof(tail));

    uint32_t node = base + 0x2C130u;
    uint32_t walked = 0u;
    while (node != 0u) {
        if (++walked > 16384u || node > UINT32_MAX - 0x1EB7u) return 0;
        const uint8_t *p = t14_heap_known(node, 0x1EB8u);
        if (!p) {
            if (b04_blit_src_avail(node) < 0x1EB8u) return 0;
            p = b04_mem8_ptr(node);
            if (!p) return 0;
        }
        if (t08_word(p + 0x1Cu) == 8u) {
            const uint8_t *nm = p + 0x2Cu;
            uint32_t nlen = 0u;
            while (nlen < 256u) {
                uint8_t c = nm[nlen];
                if (c == 0u) break;
                if (c == '(' || c == ' ' || c == 9u || c == 0x0Du || c == 0x0Au) return 0;
                if (c == 0x81u && nlen + 1u < 256u && nm[nlen + 1u] == 0x40u) return 0;
                ++nlen;
            }
            if (nlen == 0u || nlen >= 256u) return 0;
            if (g_t15_sidx.count >= T15_SIDX_MAX_NODES) return 0;
            uint32_t h = t15_sidx_fnv1a(nm, nlen);
            uint32_t b = h & T15_SIDX_MASK;
            int16_t idx = (int16_t)g_t15_sidx.count++;
            T15SidxEntry *e = &g_t15_sidx.entries[idx];
            e->node_va = node;
            e->hash = h;
            e->name_len = (uint16_t)nlen;
            e->next = -1;
            if (tail[b] >= 0) g_t15_sidx.entries[tail[b]].next = idx;
            else g_t15_sidx.head[b] = idx;
            tail[b] = idx;
        }
        node = t08_word(p + 0x1EB4u);
    }

    if (b04_atomic_load_acq_u32(&b04_t15_slist_gen) != gen) return 0;
    g_t15_sidx.base_va = base;
    g_t15_sidx.built_gen = gen;
    g_t15_sidx.valid = 1;
    t08_add(t15_sidx_stats + 3, 1u);
    if (g_t15_sidx.count > t15_sidx_stats[9]) t15_sidx_stats[9] = g_t15_sidx.count;
    return 1;
}

static int t15_sidx_lookup(uint32_t base, uint32_t key, const uint8_t *bound, uint32_t key_span,
                           uint32_t *out_node, int *out_flag, uint32_t *out_result)
{
    if (!bound || !key_span) { t08_add(t15_sidx_stats + 4, 1u); return T15_SIDX_FALLBACK; }
    if (!t15_sidx_try_lock()) { t08_add(t15_sidx_stats + 4, 1u); return T15_SIDX_FALLBACK; }

    t08_add(t15_sidx_stats + 0, 1u);
    uint32_t gen = b04_atomic_load_acq_u32(&b04_t15_slist_gen);
    if (!g_t15_sidx.valid || g_t15_sidx.built_gen != gen || g_t15_sidx.base_va != base) {
        uint64_t start=t24_begin();
        int rebuilt=t15_sidx_rebuild_locked(base, gen);
        t24_end(T24_REBUILD,start);
        if (!rebuilt) {
            t15_sidx_unlock();
            t08_add(t15_sidx_stats + 4, 1u);
            return T15_SIDX_FALLBACK;
        }
    }

    /* Find first delimiter in key[0..key_span).
     * Because no indexed type==8 node has empty name or embedded delimiter,
     * a node matches key iff name == key[0..tok_len) and key[tok_len] is a
     * valid delimiter ('(', ' ', 9, CR, LF, or 0x81 0x40). */
    uint32_t tok_len = 0u;
    int found_delim = 0;
    int found_nul = 0;
    uint32_t scan_lim = key_span < 512u ? key_span : 512u;
    for (uint32_t i = 0u; i < scan_lim; ++i) {
        uint8_t c = bound[i];
        if (c == 0u) { found_nul = 1; break; }
        if (c == '(' || c == ' ' || c == 9u || c == 0x0Du || c == 0x0Au) {
            tok_len = i; found_delim = 1; break;
        }
        if (c == 0x81u) {
            if (i + 1u >= key_span) {
                t15_sidx_unlock();
                t08_add(t15_sidx_stats + 4, 1u);
                return T15_SIDX_FALLBACK;
            }
            if (bound[i + 1u] == 0x40u) {
                tok_len = i; found_delim = 1; break;
            }
        }
    }
    if (!found_delim) {
        t15_sidx_unlock();
        if (found_nul) {
            /* Hit NUL before any delimiter -> no node can ever match */
            *out_flag = 0;
            *out_result = key;
            t08_add(t15_sidx_stats + 1, 1u);
            return T15_SIDX_DONE;
        }
        t08_add(t15_sidx_stats + 4, 1u);
        return T15_SIDX_FALLBACK;
    }
    if (tok_len == 0u || tok_len >= 256u) {
        t15_sidx_unlock();
        *out_flag = 0;
        *out_result = key;
        t08_add(t15_sidx_stats + 1, 1u);
        return T15_SIDX_DONE;
    }

    uint32_t h = t15_sidx_fnv1a(bound, tok_len);
    if (b04_t25_sidx_on && tok_len <= T25_SIDX_TOKEN_MAX) {
        T25SidxCache *c = &t25_sidx_cache[h & (T25_SIDX_CACHE_SLOTS - 1u)];
        if (c->valid && c->gen == gen && c->base == base && c->hash == h &&
            c->len == tok_len && memcmp(c->bytes, bound, tok_len) == 0 &&
            b04_atomic_load_acq_u32(&b04_t15_slist_gen) == gen) {
            if (c->kind == T15_SIDX_DONE) {
                *out_flag = c->flag;
                *out_result = c->flag ? (key + tok_len) : key;
                ++t25_sidx_cache_hits;
                t15_sidx_unlock();
                t08_add(t15_sidx_stats + 1, 1u);
                return T15_SIDX_DONE;
            }
            if (c->kind == T15_SIDX_FOUND) {
                const uint8_t *p = t14_heap_known(c->node_va, 0x1EB8u);
                if (!p && b04_blit_src_avail(c->node_va) >= 0x1EB8u)
                    p = b04_mem8_ptr(c->node_va);
                if (p && b04_atomic_load_acq_u32(&b04_t15_slist_gen) == gen &&
                    t08_word(p + 0x1Cu) == 8u && p[0x2Cu + tok_len] == 0u &&
                    memcmp(p + 0x2Cu, bound, tok_len) == 0) {
                    uint32_t kind = t08_word(p + 4u);
                    if (kind == 0u || kind == 0x16u || kind == 0x11u ||
                        t08_word(p + 0xDFCu) >= t08_word(p + 0xDF8u)) {
                        *out_node = c->node_va;
                        *out_flag = c->flag;
                        ++t25_sidx_cache_hits;
                        t15_sidx_unlock();
                        t08_add(t15_sidx_stats + 2, 1u);
                        return T15_SIDX_FOUND;
                    }
                }
            }
            c->valid = 0u;
        }
        ++t25_sidx_cache_misses;
    }
    int16_t idx = g_t15_sidx.head[h & T15_SIDX_MASK];
    int flag = 0;
    uint32_t probes = 0u;
    while (idx >= 0) {
        ++probes;
        const T15SidxEntry *e = &g_t15_sidx.entries[idx];
        if (e->hash == h && e->name_len == (uint16_t)tok_len) {
            /* A captured host pointer cannot outlive its allocation. */
            const uint8_t *p = t14_heap_known(e->node_va, 0x1EB8u);
            if (!p && b04_blit_src_avail(e->node_va) >= 0x1EB8u)
                p = b04_mem8_ptr(e->node_va);
            /* Live memory sanity check: if mutated in place without hook, self-heal */
            if (!p || b04_atomic_load_acq_u32(&b04_t15_slist_gen) != gen ||
                t08_word(p + 0x1Cu) != 8u || p[0x2Cu + tok_len] != 0u) {
                g_t15_sidx.valid = 0;
                t15_sidx_unlock();
                t08_add(t15_sidx_stats + 5, 1u);
                t08_add(t15_sidx_stats + 4, 1u);
                return T15_SIDX_FALLBACK;
            }
            if (memcmp(p + 0x2Cu, bound, tok_len) == 0) {
                uint32_t kind = t08_word(p + 4u);
                if (kind == 0u || kind == 0x16u || kind == 0x11u ||
                    t08_word(p + 0xDFCu) >= t08_word(p + 0xDF8u)) {
                    *out_node = e->node_va;
                    *out_flag = flag;
                    t25_sidx_cache_put(gen, base, h, bound, tok_len,
                                       T15_SIDX_FOUND, (uint8_t)flag, e->node_va);
                    t15_sidx_unlock();
                    if (probes) t08_add(t15_sidx_stats + 8, probes);
                    t08_add(t15_sidx_stats + 2, 1u);
                    return T15_SIDX_FOUND;
                }
                flag = 1;
            }
        }
        idx = e->next;
    }

    t25_sidx_cache_put(gen, base, h, bound, tok_len,
                       T15_SIDX_DONE, (uint8_t)flag, 0u);
    t15_sidx_unlock();
    if (probes) t08_add(t15_sidx_stats + 8, probes);
    *out_flag = flag;
    *out_result = flag ? (key + tok_len) : key;
    t08_add(t15_sidx_stats + 1, 1u);
    return T15_SIDX_DONE;
}

/* In script verify mode t14_script_node explicitly declines, so both
 * T08 and the original scalar loop must account for their FOUND exits. */
static void t15_check_found(int rc,uint32_t predicted,int predicted_flag,
                            uint32_t node,int flag)
{
    t08_add(t15_sidx_stats + 6, 1u);
    if (rc != T15_SIDX_FOUND || predicted != node || predicted_flag != flag)
        t08_add(t15_sidx_stats + 7, 1u);
}
