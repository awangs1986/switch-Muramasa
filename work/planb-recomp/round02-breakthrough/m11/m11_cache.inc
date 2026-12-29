/* Plan B M11. Included by b04_probe.c on both hosts after the NPA helpers.
 * Mount once before guest workers exist. No borrowed archive pointers survive
 * the NPA lock. The two bounded pack bodies live for the process lifetime. */
enum { M11_OFF, M11_VERIFY, M11_ON, M11_FAST };
enum { M11_RECORD = 32, M11_MAX_BODY = 32 << 20, M11_MAX_SOURCE = 64 << 20 };
typedef struct {
    const uint8_t *body, *payload;
    uint32_t entries, nwords, bytes;
} M11Pack;

typedef struct {
    const uint8_t *ref;
    uint32_t size;
    int rewritten;
    int served;
} M11Candidate;

static M11Pack m11_packs[2];
static const uint8_t *m11_words[4096];
static int m11_mode;
int b04_m11_runs_enabled;
int b04_m11_runs_verify;
static volatile uint32_t m11_run_checks, m11_run_bad;
static B04_TLS struct {
    const uint8_t *word;
    uint32_t src, dst, sp, obj, quote, next_edx;
} m11_prediction;
static volatile uint32_t m11_hit, m11_miss, m11_compared, m11_bad;
static volatile uint32_t m11_rewrites, m11_bytes, m11_runs, m11_chars;
static uint64_t m11_mount_ms;

static void m11_log(const char *s)
{
    fprintf(stderr, "%s\n", s);
    b04_sw_evidence(s);
}

static uint32_t m11_crc(const uint8_t *p, uint32_t n)
{
    return (uint32_t)crc32(0L, p, n);
}

static int m11_source_ok(const char *path, uint32_t size, uint32_t want)
{
    if (size < NPA_HEADER_BYTES || size > M11_MAX_SOURCE) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t *block = (uint8_t *)malloc(65536);
    uint32_t hash = 0;
    int ok = 0;
    if (block) {
        while (size) {
            uint32_t n = size < 65536u ? size : 65536u;
            if (fread(block, 1, n, f) != n) break;
            hash = (uint32_t)crc32(hash, block, n);
            size -= n;
        }
        ok = size == 0u && fgetc(f) == EOF && !ferror(f) && hash == want;
    }
    free(block);
    fclose(f);
    return ok;
}

static uint32_t m11_word_slot(const uint8_t *p)
{
    return (npa_u32(p) * 2654435761u) >> 20;
}

static int m11_ident(uint8_t c)
{
    return c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9');
}

static const char *m11_mount(unsigned id, const char *name)
{
    char path[768], source[768];
    const char *root = guest_game_root();
    int a = snprintf(path, sizeof path, "%s/cache/m11/%s.m11", root, name);
    int b = snprintf(source, sizeof source, "%s/%s.npa", root, name);
    if (a < 0 || b < 0 || (size_t)a >= sizeof path || (size_t)b >= sizeof source)
        return "path";
    FILE *f = fopen(path, "rb");
    if (!f) return "absent";
    uint8_t header[48], *body = NULL;
    const char *error = "header";
    uint32_t entries, words, payload, offset = 0;
    uint64_t total;
    if (fread(header, 1, sizeof header, f) != sizeof header ||
        memcmp(header, "M11PACK1", 8) || npa_u32(header + 8) != id ||
        npa_u32(header + 24) != M11_RECORD ||
        npa_u32(header + 40) != B04_HORIZONTAL_CACHE_ABI ||
        npa_u32(header + 44) != m11_crc(header, 44)) goto reject;
    entries = npa_u32(header + 20);
    words = npa_u32(header + 28);
    payload = npa_u32(header + 32);
    total = (uint64_t)entries * M11_RECORD + (uint64_t)words * 32u + payload;
    error = "limits";
    if (!entries || entries > 100000u || words > 4096u || (words && id != 1u) ||
        !payload || total > M11_MAX_BODY) goto reject;
    error = "source_changed";
    if (!m11_source_ok(source, npa_u32(header + 12), npa_u32(header + 16))) goto reject;
    error = "memory";
    body = (uint8_t *)malloc((size_t)total);
    if (!body) goto reject;
    error = "body";
    if (fread(body, 1, (size_t)total, f) != total || fgetc(f) != EOF || ferror(f) ||
        m11_crc(body, (uint32_t)total) != npa_u32(header + 36)) goto reject;
    error = "index";
    offset = (entries + words) * 32u;
    for (uint32_t i = 0; i < entries; ++i) {
        const uint8_t *e = body + i * M11_RECORD;
        uint32_t start = npa_u32(e + 12), n = npa_u32(e + 16);
        if (!n) continue;
        uint32_t stored = npa_u32(e + 4), expanded = npa_u32(e + 8);
        uint32_t flags = npa_u32(e + 24);
        if (n > NPA_ENTRY_LIMIT || start > payload || n > payload - start ||
            !stored || stored > NPA_ENTRY_LIMIT || !expanded || expanded > NPA_ENTRY_LIMIT ||
            flags > 1u || (!flags && n != expanded) ||
            (flags && n > expanded + expanded/4u + 64u) || npa_u32(e + 28)) goto reject;
    }
    error = "words";
    for (uint32_t i = 0; i < words; ++i) {
        const uint8_t *word = body + entries * M11_RECORD + i * 32u;
        if (word[0] < 6 || word[0] > 31) goto reject;
        for (unsigned j = 1; j <= word[0]; ++j)
            if (!m11_ident(word[j])) goto reject;
    }
    fclose(f);
    M11Pack *pack = &m11_packs[id-1u];
    pack->body = body;
    pack->payload = body + offset;
    pack->entries = entries;
    pack->nwords = words;
    pack->bytes = (uint32_t)total;
    for (uint32_t i = 0; i < words; ++i) {
        const uint8_t *word = body + entries * M11_RECORD + i * 32u;
        m11_words[m11_word_slot(word + 1)] = word;
    }
    return "ready";
reject:
    free(body);
    fclose(f);
    return error;
}

static void m11_init(void)
{
    static int initialized;
    if (initialized) return;
    initialized = 1;
    char mode[16] = "off", line[256];
    const char *env = getenv("B04_M11");
    if (env && env[0]) snprintf(mode, sizeof mode, "%s", env);
    else {
        char path[768];
        int n = snprintf(path, sizeof path, "%s/b04-m11.txt", guest_game_root());
        if (n < 0 || (size_t)n >= sizeof path) return;
        FILE *f = fopen(path, "rb");
        if (!f) return;
        if (!fgets(mode, sizeof mode, f)) mode[0] = 0;
        fclose(f);
        mode[strcspn(mode, " \t\r\n")] = 0;
    }
    if (!strcmp(mode, "verify")) m11_mode = M11_VERIFY;
    else if (!strcmp(mode, "on")) m11_mode = M11_ON;
    else if (!strcmp(mode, "fast")) m11_mode = M11_FAST;
    else return;
    uint64_t t = b04_now_ms();
    const char *nss = m11_mount(1, "nss");
    const char *system_status = m11_mount(2, "system");
    m11_mount_ms = b04_now_ms() - t;
    b04_m11_runs_verify = m11_mode == M11_VERIFY && m11_packs[0].nwords != 0;
    b04_m11_runs_enabled = (m11_mode == M11_FAST && m11_packs[0].nwords != 0) ||
                           b04_m11_runs_verify;
    snprintf(line, sizeof line,
             "M11_MOUNT mode=%s nss=%s system=%s ms=%llu ram=%u words=%u fast=%d",
             mode, nss, system_status, (unsigned long long)m11_mount_ms,
             m11_packs[0].bytes + m11_packs[1].bytes, m11_packs[0].nwords,
             b04_m11_runs_enabled && !b04_m11_runs_verify);
    m11_log(line);
}

#define M11_GET(counter) ((unsigned)b04_p2_atomic_add(&(counter), 0u))
static void m11_report(const char *stage)
{
    if (!m11_mode) return;
    char line[256];
    snprintf(line, sizeof line, "M11_STATS stage=%s hit=%u miss=%u compared=%u bad=%u "
             "bytes=%u prewritten=%u runs=%u chars=%u checks=%u run_bad=%u mount_ms=%llu",
             stage, M11_GET(m11_hit), M11_GET(m11_miss), M11_GET(m11_compared),
             M11_GET(m11_bad), M11_GET(m11_bytes), M11_GET(m11_rewrites),
             M11_GET(m11_runs), M11_GET(m11_chars), M11_GET(m11_run_checks),
             M11_GET(m11_run_bad), (unsigned long long)m11_mount_ms);
    m11_log(line);
}
#undef M11_GET

/* Resolve only AFTER native archive selection, numeric aliases, duplicates
 * and original directory lookup. No I/O or cache mutation under the NPA lock. */
static int m11_read(const char *archive, const char *guest_path, uint32_t count,
                    uint32_t index, uint64_t offset, uint32_t stored, uint32_t expanded,
                    M11Candidate *candidate, uint8_t **out, uint32_t *size)
{
    if (!m11_mode) return 0;
    const M11Pack *pack;
    if (!strcmp(archive, "nss")) pack = &m11_packs[0];
    else if (!strcmp(archive, "system")) pack = &m11_packs[1];
    else return 0;
    if (!pack->body || count != pack->entries || index >= count) goto miss;
    const uint8_t *e = pack->body + index * M11_RECORD;
    uint32_t n = npa_u32(e + 16);
    if (!n || offset != npa_u32(e) || stored != npa_u32(e + 4) ||
        expanded != npa_u32(e + 8)) goto miss;
    int prewritten = npa_u32(e + 24) != 0;
    if (prewritten && (!b04_horizontal_enabled() || !b04_h_story_script(guest_path)))
        goto miss;
    const uint8_t *data = pack->payload + npa_u32(e + 12);
    if (m11_crc(data, n) != npa_u32(e + 20)) {
        b04_p2_atomic_add(&m11_bad, 1u);
        goto miss;
    }
    if (m11_mode == M11_VERIFY) {
        candidate->ref = data;
        candidate->size = n;
        candidate->rewritten = prewritten;
        return 0;
    }
    uint8_t *copy = (uint8_t *)malloc((size_t)n + 1u);
    if (!copy) goto miss;
    memcpy(copy, data, n);
    copy[n] = 0;
    *out = copy;
    *size = n;
    candidate->served = 1;
    candidate->rewritten = prewritten;
    b04_p2_atomic_add(&m11_hit, 1u);
    b04_p2_atomic_add(&m11_bytes, n);
    if (prewritten) b04_p2_atomic_add(&m11_rewrites, 1u);
    return 1;
miss:
    b04_p2_atomic_add(&m11_miss, 1u);
    return 0;
}

static void m11_compare(const M11Candidate *c, int rewritten,
                        const uint8_t *data, uint32_t n)
{
    if (!c->ref || c->rewritten != rewritten) return;
    b04_p2_atomic_add(&m11_compared, 1u);
    if (!data || c->size != n || memcmp(c->ref, data, n)) {
        if (b04_p2_atomic_add(&m11_bad, 1u) < 8u) {
            char line[128];
            snprintf(line, sizeof line, "M11_DIFF rewritten=%d expected=%u original=%u",
                     rewritten, c->size, n);
            m11_log(line);
        }
    }
}

/* 0x472E95 .. 0x472F88. A dictionary hit replaces only repeated plain ASCII
 * copy iterations, never a delimiter, escape, quote, multibyte lead or call.
 * Nothing is written until the exact input and all live ranges are checked. */
uint32_t b04_m11_ascii_run(uint32_t dst)
{
    uint32_t src = g_edi, sp = g_esp;
    if (!b04_m11_runs_enabled || m11_prediction.word || b04_pc_diag_active || !b04_native_leaves_enabled ||
        b04_mem_bookkeeping || watch_active || startupinfo_watch_active ||
        g_ebx != 1u || sp > UINT32_MAX-0x8018u || g_esi > UINT32_MAX-0xE00u ||
        dst < sp+0x18u || dst >= sp+0x8018u || src > UINT32_MAX-32u ||
        src < B04_GUEST_HEAP_BASE || b04_guest_read_avail(src) < 7u)
        return 0;
    const uint8_t *p = b04_mem8_ptr(src);
    if (!m11_ident(*p)) return 0;
    const uint8_t *word = m11_words[m11_word_slot(p)];
    if (!word) return 0;
    uint32_t n = word[0], cursor = g_esi+0xDFCu;
    if (n >= sp+0x8018u-dst || b04_guest_read_avail(src) <= n ||
        !b04_range_writable(dst, n+1u) || !b04_range_writable(sp+0x10u, 8u) ||
        !b04_range_writable(cursor, 4u) ||
        (src < sp+0x8018u && src+n >= sp) ||
        (cursor < sp+0x8018u && cursor+4u > sp) ||
        (cursor < src+n+1u && cursor+4u > src) ||
        b04_read32(sp+0x14u) < src+n || b04_read32(cursor) != src ||
        memcmp(p, word+1, n) != 0) return 0;

    /* Last 0x472EAF builds edx from the current byte and its lookahead.
     * The next original block overwrites its own local comparison flags. */
    uint32_t next_edx = ((uint32_t)p[n-1u] << 8) | p[n];
    if (b04_m11_runs_verify) {
        m11_prediction.word = word;
        m11_prediction.src = src;
        m11_prediction.dst = dst;
        m11_prediction.sp = sp;
        m11_prediction.obj = g_esi;
        m11_prediction.quote = g_ecx;
        m11_prediction.next_edx = next_edx;
        return 0; /* Execute the original instructions. No guest state changed. */
    }
    g_edx = next_edx;
    b04_write32(sp+0x10u, 0u);
    b04_write32(cursor, src+n);
    uint8_t *output = b04_mem8_ptr(dst);
    memcpy(output, word+1, n);
    output[n] = 0;
    g_eax = g_edi = src+n;
    b04_p2_atomic_add(&m11_runs, 1u);
    b04_p2_atomic_add(&m11_chars, n);
    return n;
}

void b04_m11_check_run(uint32_t dst)
{
    const uint8_t *word = m11_prediction.word;
    if (!word) return;
    uint32_t end = m11_prediction.src + word[0];
    int same_frame = m11_prediction.sp == g_esp && m11_prediction.obj == g_esi;
    if (same_frame && g_edi > m11_prediction.src && g_edi < end) return;
    m11_prediction.word = NULL;
    b04_p2_atomic_add(&m11_run_checks, 1u);
    if (!same_frame || dst != m11_prediction.dst + word[0] ||
        g_edi != end || g_eax != end || g_edx != m11_prediction.next_edx ||
        g_ebx != 1u || g_ecx != m11_prediction.quote ||
        b04_read32(g_esi + 0xDFCu) != end || b04_read32(g_esp + 0x10u) ||
        b04_read8(dst) || memcmp(b04_mem8_ptr(m11_prediction.dst), word + 1, word[0])) {
        if (b04_p2_atomic_add(&m11_run_bad, 1u) < 8u) {
            char line[160];
            snprintf(line, sizeof line,
                     "M11_RUN_DIFF n=%u src=%08x actual=%08x expected=%08x",
                     (unsigned)word[0], m11_prediction.src, g_edi, end);
            m11_log(line);
        }
    }
}
