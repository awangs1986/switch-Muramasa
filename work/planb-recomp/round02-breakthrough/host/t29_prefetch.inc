/* PLANB T29-D opt-in first-use resource prefetch.
 *
 * Default OFF: marker sdmc:/muramasa/b04-t29-prefetch.txt (Switch) or
 * B04_T29_PREFETCH (Win64).  No marker -> no worker, no scan allocation.
 *
 * Scope: a bounded, read-only scanner inspects a .nss script when the original
 * engine load path already has its bytes in host memory.  It only accepts
 * complete literal image paths in straight-line top-level chapter statements;
 * comments, PRE text, concatenations, format patterns, functions and
 * conditional/loop/selection blocks are skipped.  It never executes a script.
 *
 * The single low-priority worker opens private read-only FILE handles, parses
 * the archive directory and payload into private host memory, verifies the
 * native archive rules (decrypt, zlib), and optionally decodes the image with
 * the existing native decoder.  No guest pointer, GPU resource, archive file
 * or shared decoder state is touched by the worker.
 *
 * At the original NPA member consumption point the foreground validates the
 * normalized path, archive path, payload offset/stored/expanded sizes, name
 * size/sum/key, compression/encryption flags and generation; a ready match
 * receives a fresh expanded-byte copy.  At the original image consumer it
 * additionally validates the complete source bytes, dimensions, format and
 * generation before receiving a fresh pixel copy.  Any miss, mismatch, stale
 * generation, allocation failure or late worker result immediately runs the
 * original path without waiting.  Queue/ready slots and tracked bytes are
 * bounded; scene/save/load/jump/reload and shutdown cancel through the same
 * generation bump and join lifecycle as the existing async work. */
#ifndef B04_T29_PREFETCH_INC
#define B04_T29_PREFETCH_INC

#define T29_MAX_PATH 240u
#define T29_MAX_ARCHIVE_PATH 600u
#define T29_QUEUE_CAP 8u
/* Physical storage. Both admission checks use the immutable run limit.
 * Lookups, cancellation and shutdown always inspect every physical slot. */
#define T29_READY_CAP 8u
#define T29_DEFAULT_BUDGET (48ull * 1024ull * 1024ull)
#define T29_MAX_SCRIPT_BYTES (1u * 1024u * 1024u)
#define T29_MAX_HINTS_PER_SCRIPT 8u
#define T29_MAX_STORED (16u * 1024u * 1024u)
#define T29_MAX_EXPANDED (8u * 1024u * 1024u)
#define T29_MAX_PIXELS (4u * 1024u * 1024u)
#define T29_MAX_PIX_BYTES ((uint64_t)T29_MAX_PIXELS * 4ull)
#define T29_MAX_DIM 4096u
#define T29_MAX_DIR (4u * 1024u * 1024u)

typedef struct {
    int valid;
    uint32_t gen;
    uint16_t len;
    char norm[T29_MAX_PATH + 1u];
} T29Job;

typedef struct {
    int valid;
    int used;
    uint32_t gen;
    uint16_t norm_len, name_size;
    char norm[T29_MAX_PATH + 1u];
    char archive[T29_MAX_ARCHIVE_PATH + 1u];
    uint64_t offset;
    uint32_t stored, expanded, name_sum, archive_key;
    uint8_t compressed, encrypted;
    uint8_t *src;
    uint32_t src_len;
    uint8_t *pix;
    uint32_t pix_len;
    unsigned w, h, fmt;
    uint64_t read_us, decode_us;
    uint32_t image_hits; /* per ready entry, independent of raw reads */
} T29Ready;

static int t29_mode = -1;
static int t29_banner;
static int t29_reported;
static volatile uint32_t t29_lock;
static volatile uint32_t t29_gen = 1u;
static volatile int t29_stop;
static T29Job t29_queue[T29_QUEUE_CAP];
static uint32_t t29_qhead, t29_qtail, t29_qcount;
static T29Ready t29_ready[T29_READY_CAP];
static int t29_running;
static uint32_t t29_running_gen;
static char t29_running_path[T29_MAX_PATH + 1u];
static uint16_t t29_running_len;
static uint64_t t29_alloc_bytes;
static uint64_t t29_peak_bytes;
static uint64_t t29_budget = T29_DEFAULT_BUDGET;
static int t29_thread_created;
static volatile int t29_thread_alive;
static int t29_joined_clean;
static int t29_joining;
static char t29_reason[24];
static const char *t29_root_override;

/* Counters are relaxed statistics; spinlock protects structural state. */
static volatile uint64_t t29_scan_calls;
static volatile uint64_t t29_scan_bytes;
static volatile uint64_t t29_scan_us;
static volatile uint64_t t29_scan_hints;
static volatile uint64_t t29_submitted;
static volatile uint64_t t29_prepared;
static volatile uint64_t t29_skipped_duplicate;
static volatile uint64_t t29_skipped_full;
static volatile uint64_t t29_skipped_budget;
static volatile uint64_t t29_skipped_ready_full;
static volatile uint64_t t29_skipped_oversize;
static volatile uint64_t t29_errors;
static volatile uint64_t t29_alloc_fail;
static volatile uint64_t t29_take_alloc_fail;
static volatile uint64_t t29_raw_hits;
static volatile uint64_t t29_img_hits;
static volatile uint64_t t29_first_img_hits;
static volatile uint64_t t29_repeat_img_hits;
static volatile uint64_t t29_useful_jobs;
static volatile uint64_t t29_useless_jobs;
static volatile uint64_t t29_cancelled_wait;
static volatile uint64_t t29_cancelled_run;
static volatile uint64_t t29_cancelled_ready;
static volatile uint64_t t29_miss_not_ready;
static volatile uint64_t t29_miss_wrong_source;
static volatile uint64_t t29_miss_wrong_params;
static volatile uint64_t t29_miss_stale_gen;
static volatile uint64_t t29_saved_read_us;
static volatile uint64_t t29_saved_decode_us;
static volatile uint64_t t29_take_copy_bytes;
static volatile uint64_t t29_take_us;
static volatile uint64_t t29_bg_jobs;
static volatile uint64_t t29_bg_cpu_us;
static volatile uint64_t t29_bg_cpu_ok;
static volatile uint64_t t29_bg_thread_cycles;
static volatile uint64_t t29_bg_cycle_ok;
static volatile uint64_t t29_bg_wall_us;
static volatile uint64_t t29_bg_read_us;
static volatile uint64_t t29_bg_decode_us;
static volatile uint64_t t29_bg_read_bytes;
static volatile uint64_t t29_bg_decode_bytes;

#ifndef __SWITCH__
static volatile int t29_test_hold_worker;
static volatile int t29_test_pause_after_read;
static volatile int t29_test_pause_before_publish;
static volatile int t29_test_paused;
static volatile int t29_test_fail_alloc; /* 1 stored, 2 expanded, 3 pixel reserve */
static volatile int t29_test_fail_take;
static volatile int t29_test_join_timeout;
static int t29_test_accumulate;
static HANDLE t29_thread;
static DWORD WINAPI t29_worker_entry(LPVOID arg);
#else
static Thread t29_thread;
static u8 t29_stack[0x10000] __attribute__((aligned(0x1000)));
static void t29_worker_entry(void *arg);
#endif

static uint64_t t29_ld64(const volatile uint64_t *p)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64 *)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

static void t29_add64(volatile uint64_t *p, uint64_t v)
{
#ifdef _MSC_VER
    InterlockedExchangeAdd64((volatile LONG64 *)p, (LONG64)v);
#else
    __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static uint32_t t29_ld32(const volatile uint32_t *p)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedCompareExchange((volatile LONG *)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

static void t29_spin_lock(void)
{
    for (;;) {
#ifdef _MSC_VER
        if (InterlockedCompareExchange((volatile LONG *)&t29_lock, 1, 0) == 0) break;
        Sleep(0);
#else
        if (__atomic_exchange_n(&t29_lock, 1u, __ATOMIC_ACQUIRE) == 0u) break;
#endif
    }
}

static void t29_spin_unlock(void)
{
#ifdef _MSC_VER
    InterlockedExchange((volatile LONG *)&t29_lock, 0);
#else
    __atomic_store_n(&t29_lock, 0u, __ATOMIC_RELEASE);
#endif
}

static void t29_sleep_ms(unsigned ms)
{
    if (ms == 0u) ms = 1u;
#ifdef __SWITCH__
    svcSleepThread((uint64_t)ms * 1000000ull);
#else
    Sleep(ms);
#endif
}

int b04_t29_prefetch_enabled(void)
{
    if (t29_mode < 0) {
        int on = 0;
#ifdef __SWITCH__
        FILE *f = fopen("sdmc:/muramasa/b04-t29-prefetch.txt", "rb");
        if (f != NULL) {
            char buf[16] = {0};
            if (fgets(buf, sizeof(buf), f) != NULL) {
                buf[strcspn(buf, "\r\n \t")] = 0;
                on = buf[0] != 0 && buf[0] != '0' && strcmp(buf, "off") != 0;
            }
            fclose(f);
        }
#else
        const char *v = getenv("B04_T29_PREFETCH");
        on = v != NULL && v[0] != 0 && v[0] != '0' && strcmp(v, "off") != 0;
#endif
        t29_mode = on ? 1 : 0;
        if (on && !t29_banner) {
            static const char msg[] = "T29_PREFETCH mode=native";
            fprintf(stderr, "%s\n", msg);
            fflush(stderr);
            b04_sw_evidence(msg);
            t29_banner = 1;
        }
    }
    return t29_mode;
}

static uint64_t t29_hash64(const uint8_t *p, uint32_t n)
{
    uint64_t h = 1469598103934665603ull;
    uint32_t i;
    for (i = 0u; i < n; ++i)
        h = (h ^ (uint64_t)p[i]) * 1099511628211ull;
    return h;
}

static int t29_worker_cpu_us(uint64_t *out)
{
#ifdef __SWITCH__
    uint64_t raw = 0ull;
    if (!b04_t04r_thread_tick(&raw)) return 0;
    *out = (raw * 5ull) / 96ull;
    return 1;
#else
    FILETIME ct, et, kt, ut;
    uint64_t k, u;
    if (!GetThreadTimes(GetCurrentThread(), &ct, &et, &kt, &ut)) return 0;
    k = ((uint64_t)kt.dwHighDateTime << 32) | (uint64_t)kt.dwLowDateTime;
    u = ((uint64_t)ut.dwHighDateTime << 32) | (uint64_t)ut.dwLowDateTime;
    *out = (k + u) / 10ull;
    return 1;
#endif
}

static int t29_worker_cycles(uint64_t *out)
{
#ifndef __SWITCH__
    ULONG64 cycles = 0ull;
    if (!QueryThreadCycleTime(GetCurrentThread(), &cycles)) return 0;
    *out = (uint64_t)cycles;
    return 1;
#else
    (void)out;
    return 0;
#endif
}

static int t29_budget_reserve(uint64_t bytes)
{
    int ok = 0;
    t29_spin_lock();
    if (!t29_stop && t29_alloc_bytes + bytes <= t29_budget) {
        t29_alloc_bytes += bytes;
        if (t29_alloc_bytes > t29_peak_bytes) t29_peak_bytes = t29_alloc_bytes;
        ok = 1;
    }
    t29_spin_unlock();
    return ok;
}

static void t29_budget_release(uint64_t bytes)
{
    t29_spin_lock();
    if (t29_alloc_bytes >= bytes) t29_alloc_bytes -= bytes;
    else t29_alloc_bytes = 0u;
    t29_spin_unlock();
}

static int t29_norm_path(const char *in, char *out, size_t cap, uint16_t *len_out)
{
    size_t n = 0u;
    const char *p = in;
    if (in == NULL || out == NULL || cap == 0u) return 0;
    while (p[0] == '.' && (p[1] == '/' || p[1] == '\\')) p += 2;
    while (p[0] == '/' || p[0] == '\\') ++p;
    while (p[n] != '\0') {
        unsigned char c = (unsigned char)p[n];
        if (n + 1u >= cap) return 0;
        if (c == '\\') c = '/';
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        out[n] = (char)c;
        ++n;
    }
    out[n] = '\0';
    if (len_out != NULL) *len_out = (uint16_t)n;
    return n > 0u;
}

static const char *const t29_archive_names[] = {
    "cg", "cg2", "nss", "sound", "sound2", "system", "voice", "voice2"
};

static int t29_package_prefix(const char *path, uint16_t len)
{
    size_t i;
    for (i = 0u; i < sizeof(t29_archive_names) / sizeof(t29_archive_names[0]); ++i) {
        size_t plen = strlen(t29_archive_names[i]);
        if ((size_t)len > plen + 1u && memcmp(path, t29_archive_names[i], plen) == 0 &&
            path[plen] == '/')
            return 1;
    }
    return 0;
}

static int t29_image_suffix(const char *path, uint16_t len)
{
    static const char *const exts[] = { ".png", ".jpg", ".jpeg" };
    size_t i;
    for (i = 0u; i < sizeof(exts) / sizeof(exts[0]); ++i) {
        size_t elen = strlen(exts[i]);
        if ((size_t)len > elen && memcmp(path + len - elen, exts[i], elen) == 0)
            return 1;
    }
    return 0;
}

/* ---- restricted static script scanner (read-only, no execution) ---- */
static int t29_scan_skip_ws_comments(const uint8_t *s, uint32_t n, uint32_t i)
{
    for (;;) {
        if (i >= n) return (int)i;
        if (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n') {
            ++i;
            continue;
        }
        if (i + 1u < n && s[i] == '/' && s[i + 1u] == '/') {
            i += 2u;
            while (i < n && s[i] != '\n' && s[i] != '\r') ++i;
            continue;
        }
        if (s[i] == '.' && (i == 0u || s[i - 1u] == '\n' || s[i - 1u] == '\r')) {
            while (i < n && s[i] != '\n' && s[i] != '\r') ++i;
            continue;
        }
        if (i + 1u < n && s[i] == '/' && s[i + 1u] == '*') {
            int depth = 1;
            i += 2u;
            while (i < n && depth > 0) {
                if (i + 1u < n && s[i] == '/' && s[i + 1u] == '*') {
                    ++depth;
                    i += 2u;
                } else if (i + 1u < n && s[i] == '*' && s[i + 1u] == '/') {
                    --depth;
                    i += 2u;
                } else {
                    ++i;
                }
            }
            continue;
        }
        if (i + 4u <= n && memcmp(s + i, "<PRE", 4u) == 0 &&
            (i + 4u == n || s[i + 4u] == '>' || s[i + 4u] == ' ' ||
             s[i + 4u] == '\t' || s[i + 4u] == '\r' || s[i + 4u] == '\n')) {
            i += 4u;
            while (i + 6u <= n && memcmp(s + i, "</PRE>", 6u) != 0) ++i;
            if (i + 6u <= n) i += 6u; else i = n;
            continue;
        }
        return (int)i;
    }
}

static int t29_ident_start(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static int t29_ident_part(unsigned char c)
{
    return t29_ident_start(c) || (c >= '0' && c <= '9');
}

static int t29_scan_script_text(const uint8_t *s, uint32_t n,
                                char hints[T29_MAX_HINTS_PER_SCRIPT][T29_MAX_PATH + 1u],
                                uint16_t hint_lens[T29_MAX_HINTS_PER_SCRIPT])
{
    uint32_t i = 0u;
    int depth = 0;
    int chapter_depth = 0;
    int chapter_pending = 0;
    int skip_stmt = 0;
    int count = 0;

    if (s == NULL) return 0;
    if (n > T29_MAX_SCRIPT_BYTES) n = T29_MAX_SCRIPT_BYTES;
    while (i < n) {
        int j = t29_scan_skip_ws_comments(s, n, i);
        unsigned char c;
        if (j < 0) return count;
        i = (uint32_t)j;
        if (i >= n) break;
        c = s[i];
        if (c == '"') {
            uint32_t q = i + 1u;
            uint32_t start, end;
            char norm[T29_MAX_PATH + 1u];
            uint16_t nlen = 0u;
            int bad = 0;
            while (q < n) {
                if (s[q] == '\\' && q + 1u < n) { q += 2u; continue; }
                if (s[q] == '"') break;
                if (s[q] == '\r' || s[q] == '\n') { bad = 1; break; }
                ++q;
            }
            if (q >= n || s[q] != '"') {
                i = (q < n) ? q + 1u : n;
                continue;
            }
            start = i + 1u;
            end = q;
            i = q + 1u;
            if (!bad && chapter_depth > 0 && depth == chapter_depth && !skip_stmt) {
                uint32_t k;
                int plus_adj = 0;
                int ok = 1;
                if (end <= start || end - start > T29_MAX_PATH) ok = 0;
                if (ok) {
                    /* Skip neighbours for concatenation only (spaces/comments
                       were already skipped, so inspect raw adjacent tokens). */
                    uint32_t b = start;
                    while (b > 0u && (s[b - 1u] == ' ' || s[b - 1u] == '\t')) --b;
                    if (b > 0u && s[b - 1u] == '+') plus_adj = 1;
                    k = end + 1u;
                    while (k < n && (s[k] == ' ' || s[k] == '\t')) ++k;
                    if (k < n && s[k] == '+') plus_adj = 1;
                }
                if (!ok || plus_adj) {
                    /* Dynamic concatenation is deliberately not a hint. */
                } else {
                    for (k = start; k < end; ++k) {
                        unsigned char ch = s[k];
                        if (ch == '%' || ch == '#' || ch == '\'' ||
                            ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
                            ok = 0;
                            break;
                        }
                        if (ch == '\\') ch = '/';
                        if (ch >= 'A' && ch <= 'Z') ch = (unsigned char)(ch - 'A' + 'a');
                        norm[k - start] = (char)ch;
                    }
                    if (ok) {
                        nlen = (uint16_t)(end - start);
                        norm[nlen] = '\0';
                        if (!t29_package_prefix(norm, nlen) ||
                            !t29_image_suffix(norm, nlen))
                            ok = 0;
                    }
                    if (ok) {
                        int dup = 0, h;
                        for (h = 0; h < count; ++h) {
                            if (hint_lens[h] == nlen &&
                                memcmp(hints[h], norm, nlen) == 0) {
                                dup = 1;
                                break;
                            }
                        }
                        if (!dup && count < T29_MAX_HINTS_PER_SCRIPT) {
                            memcpy(hints[count], norm, (size_t)nlen + 1u);
                            hint_lens[count] = nlen;
                            ++count;
                        }
                    }
                }
            }
            continue;
        }
        if (c == '{') {
            ++depth;
            if (chapter_pending && depth == 1) {
                chapter_depth = 1;
                chapter_pending = 0;
                skip_stmt = 0;
            }
            ++i;
            continue;
        }
        if (c == '}') {
            if (chapter_depth > 0 && depth == chapter_depth + 1 && skip_stmt) {
                --depth;
                skip_stmt = 0;
                ++i;
                continue;
            }
            if (chapter_depth > 0 && depth == chapter_depth) {
                chapter_depth = 0;
                skip_stmt = 0;
            }
            if (depth > 0) --depth;
            ++i;
            continue;
        }
        if (c == ';') {
            if (chapter_depth > 0 && depth == chapter_depth && skip_stmt)
                skip_stmt = 0;
            ++i;
            continue;
        }
        if (t29_ident_start(c)) {
            uint32_t a = i++;
            while (i < n && t29_ident_part(s[i])) ++i;
            if (depth == 0 && chapter_depth == 0) {
                uint32_t len = i - a;
                if (len == 7u && memcmp(s + a, "chapter", 7u) == 0) {
                    chapter_pending = 1;
                } else if (len == 5u && memcmp(s + a, "scene", 5u) == 0) {
                    chapter_pending = 1;
                } else if (chapter_pending &&
                           ((len == 8u && memcmp(s + a, "function", 8u) == 0) ||
                            (len == 7u && memcmp(s + a, "include", 7u) == 0))) {
                    chapter_pending = 0;
                }
            } else if (chapter_depth > 0 && depth == chapter_depth) {
                uint32_t len = i - a;
                if ((len == 2u && memcmp(s + a, "if", 2u) == 0) ||
                    (len == 4u && memcmp(s + a, "else", 4u) == 0) ||
                    (len == 5u && memcmp(s + a, "while", 5u) == 0) ||
                    (len == 6u && memcmp(s + a, "select", 6u) == 0) ||
                    (len == 4u && memcmp(s + a, "case", 4u) == 0) ||
                    (len == 6u && memcmp(s + a, "switch", 6u) == 0)) {
                    skip_stmt = 1;
                }
            }
            continue;
        }
        ++i;
    }
    return count;
}

/* ---- private host-only NPA reader used by the worker ---- */
static uint32_t t29_byte_sum(uint32_t v)
{
    return (v & 255u) + ((v >> 8) & 255u) + ((v >> 16) & 255u) + (v >> 24);
}

static uint32_t t29_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int t29_file_read_at(FILE *f, uint64_t off, void *buf, size_t len)
{
#if defined(_WIN32)
    if (_fseeki64(f, (__int64)off, SEEK_SET) != 0) return 0;
#else
    if (fseek(f, (long)off, SEEK_SET) != 0) return 0;
#endif
    return fread(buf, 1, len, f) == len;
}

static int t29_split_archive_entry(const char *norm, const char *root,
                                   char *archive_out, size_t acap,
                                   char *entry_out, size_t ecap,
                                   char *archive_path, size_t pcap)
{
    char abuf[32];
    const char *entry = norm;
    const char *scan = norm;
    int found = 0;
    if (root == NULL || norm == NULL) return 0;
    while (*scan != '\0') {
        const char *slash = strchr(scan, '/');
        size_t clen = slash ? (size_t)(slash - scan) : strlen(scan);
        if (clen > 0u && clen < sizeof(abuf)) {
            size_t i;
            for (i = 0u; i < sizeof(t29_archive_names) / sizeof(t29_archive_names[0]); ++i) {
                if (strlen(t29_archive_names[i]) == clen &&
                    memcmp(scan, t29_archive_names[i], clen) == 0) {
                    memcpy(abuf, scan, clen);
                    abuf[clen] = '\0';
                    entry = slash ? slash + 1 : "";
                    found = 1;
                    break;
                }
            }
            if (found) break;
        }
        if (slash == NULL) break;
        scan = slash + 1;
    }
    if (!found) {
        const char *slash = strchr(norm, '/');
        if (slash == NULL) return 0;
        memcpy(abuf, norm, (size_t)(slash - norm));
        abuf[(size_t)(slash - norm)] = '\0';
        entry = slash + 1;
    }
    if (entry == NULL || entry[0] == '\0' || strlen(entry) + 1u > ecap ||
        strlen(abuf) + 1u > acap)
        return 0;
    snprintf(archive_out, acap, "%s", abuf);
    snprintf(entry_out, ecap, "%s", entry);
    if (snprintf(archive_path, pcap, "%s/%s.npa", root, abuf) <= 0 ||
        strlen(archive_path) + 1u > pcap)
        return 0;
    return 1;
}

typedef struct {
    uint8_t *src;
    uint32_t src_len;
    char archive[T29_MAX_ARCHIVE_PATH + 1u];
    uint64_t offset;
    uint32_t stored, expanded, name_size, name_sum, archive_key;
    uint8_t compressed, encrypted;
    uint64_t read_us;
} T29ReadResult;

static const char *t29_effective_root(void)
{
    if (t29_root_override != NULL && t29_root_override[0] != '\0')
        return t29_root_override;
    return guest_game_root();
}

static int t29_raw_read_archive(const char *norm, T29ReadResult *rr)
{
    char archive[32], entry[200], archive_path[T29_MAX_ARCHIVE_PATH + 1u];
    char norm_copy[T29_MAX_PATH + 1u];
    uint16_t nlen = 0u;
    const char *root = t29_effective_root();
    FILE *f = NULL;
    uint8_t header[41];
    uint8_t *dir = NULL;
    uint32_t key, count, dir_size, arc_key;
    uint32_t scanned, cursor, stored = 0u, expanded = 0u, offset_rel = 0u;
    uint32_t name_size = 0u, name_sum = 0u, name_dir_index = 0u;
    int found = 0;
    uint8_t compressed, encrypted;
    uint8_t *stored_bytes = NULL, *decoded = NULL;
    uint64_t t0, t1;
    memset(rr, 0, sizeof(*rr));
    if (!t29_norm_path(norm, norm_copy, sizeof(norm_copy), &nlen)) return 0;
    norm = norm_copy;
    if (!t29_split_archive_entry(norm, root, archive, sizeof(archive), entry,
                                 sizeof(entry), archive_path, sizeof(archive_path)))
        return 0;
    t0 = b04_p2_now_us();
    f = fopen(archive_path, "rb");
    if (f == NULL) { t29_add64(&t29_errors, 1ull); return 0; }
    if (!t29_file_read_at(f, 0ull, header, sizeof(header)) ||
        memcmp(header, "NPA\x01", 4u) != 0) {
        fclose(f);
        t29_add64(&t29_errors, 1ull);
        return 0;
    }
    compressed = header[15];
    encrypted = header[16];
    if (compressed > 1u || encrypted > 1u) {
        fclose(f);
        t29_add64(&t29_errors, 1ull);
        return 0;
    }
    key = t29_le32(header + 7) * t29_le32(header + 11);
    arc_key = key;
    count = t29_le32(header + 17);
    dir_size = t29_le32(header + 37);
    if (count == 0u || count > 100000u || dir_size == 0u || dir_size > T29_MAX_DIR) {
        fclose(f);
        t29_add64(&t29_errors, 1ull);
        return 0;
    }
    dir = (uint8_t *)malloc(dir_size);
    if (dir == NULL) {
        fclose(f);
        t29_add64(&t29_alloc_fail, 1ull);
        return 0;
    }
    if (!t29_file_read_at(f, 41ull, dir, dir_size)) {
        free(dir);
        fclose(f);
        t29_add64(&t29_errors, 1ull);
        return 0;
    }
    cursor = 0u;
    for (scanned = 0u; scanned < count; ++scanned) {
        uint32_t sz, bias, i;
        const uint8_t *name, *info;
        int match = 1;
        if (dir_size - cursor < 4u) break;
        sz = t29_le32(dir + cursor);
        cursor += 4u;
        if (sz == 0u || dir_size - cursor < sz + 17u) break;
        name = dir + cursor;
        info = name + sz;
        bias = t29_byte_sum(key) + t29_byte_sum(scanned);
        if (info[0] != 2u || sz != strlen(entry)) match = 0;
        for (i = 0u; match && i < sz; ++i) {
            unsigned ch = (name[i] + 0xfcu * i - bias) & 255u;
            unsigned want = (unsigned char)entry[i];
            if (ch == '\\') ch = '/';
            if (ch >= 'A' && ch <= 'Z') ch = ch - 'A' + 'a';
            if (want >= 'A' && want <= 'Z') want = want - 'A' + 'a';
            if (ch != want) match = 0;
        }
        if (match) {
            for (i = 0u; i < sz; ++i)
                name_sum += (name[i] + 0xfcu * i - bias) & 255u;
            name_size = sz;
            name_dir_index = scanned;
            stored = t29_le32(info + 9);
            expanded = t29_le32(info + 13);
            offset_rel = t29_le32(info + 5);
            found = 1;
            break;
        }
        cursor += sz + 17u;
    }
    free(dir);
    if (!found || stored == 0u || expanded == 0u ||
        stored > T29_MAX_STORED || expanded > T29_MAX_EXPANDED ||
        expanded > 0x7fffffffu) {
        fclose(f);
        if (!found) t29_add64(&t29_errors, 1ull);
        else t29_add64(&t29_skipped_oversize, 1ull);
        return 0;
    }
    if (t29_ld32(&t29_gen) != t29_running_gen || t29_stop) {
        fclose(f);
        return 0;
    }
    if (!t29_budget_reserve((uint64_t)stored)) {
        fclose(f);
        t29_add64(&t29_skipped_budget, 1ull);
        return 0;
    }
#ifndef __SWITCH__
    if (t29_test_fail_alloc == 1) stored_bytes = NULL;
    else
#endif
        stored_bytes = (uint8_t *)malloc(stored);
    if (stored_bytes == NULL) {
        t29_budget_release((uint64_t)stored);
        fclose(f);
        t29_add64(&t29_alloc_fail, 1ull);
        return 0;
    }
    if (!t29_file_read_at(f, (uint64_t)41u + (uint64_t)dir_size + (uint64_t)offset_rel,
                          stored_bytes, stored)) {
        t29_budget_release((uint64_t)stored);
        free(stored_bytes);
        fclose(f);
        t29_add64(&t29_errors, 1ull);
        return 0;
    }
    fclose(f);
    f = NULL;
    if (encrypted) {
        uint32_t entry_key = ((0x87654321u - name_sum) * name_size + arc_key) * expanded;
        uint32_t limit = (stored < 0x1000u + name_size) ? stored : 0x1000u + name_size;
        uint32_t i;
        for (i = 0u; i < limit; ++i)
            stored_bytes[i] = (uint8_t)(entry_decoder_table[stored_bytes[i]] -
                                        entry_key - i);
    }
    if (compressed) {
        uLongf dlen = (uLongf)expanded;
        int zr;
        if (!t29_budget_reserve((uint64_t)expanded)) {
            t29_budget_release((uint64_t)stored);
            free(stored_bytes);
            t29_add64(&t29_skipped_budget, 1ull);
            return 0;
        }
#ifndef __SWITCH__
        if (t29_test_fail_alloc == 2) decoded = NULL;
        else
#endif
            decoded = (uint8_t *)malloc(expanded);
        if (decoded == NULL) {
            t29_budget_release((uint64_t)expanded);
            t29_budget_release((uint64_t)stored);
            free(stored_bytes);
            t29_add64(&t29_alloc_fail, 1ull);
            return 0;
        }
        zr = (int)uncompress(decoded, &dlen, stored_bytes, (uLong)stored);
        t29_budget_release((uint64_t)stored);
        free(stored_bytes);
        if (zr != Z_OK || dlen != (uLongf)expanded) {
            t29_budget_release((uint64_t)expanded);
            free(decoded);
            t29_add64(&t29_errors, 1ull);
            return 0;
        }
        stored_bytes = decoded;
    } else {
        if (expanded != stored) {
            t29_budget_release((uint64_t)stored);
            free(stored_bytes);
            t29_add64(&t29_errors, 1ull);
            return 0;
        }
    }
    t1 = b04_p2_now_us();
    rr->src = stored_bytes;
    rr->src_len = expanded;
    snprintf(rr->archive, sizeof(rr->archive), "%s", archive_path);
    rr->offset = (uint64_t)41u + (uint64_t)dir_size + (uint64_t)offset_rel;
    rr->stored = stored;
    rr->expanded = expanded;
    rr->name_size = name_size;
    rr->name_sum = name_sum;
    rr->archive_key = arc_key;
    rr->compressed = compressed;
    rr->encrypted = encrypted;
    rr->read_us = (t1 >= t0 ? t1 - t0 : 0ull);
    return 1;
}

/* ---- worker lifecycle ---- */
static int t29_ensure_thread_locked(void)
{
    int ok = 0;
    if (t29_stop) return 0;
    if (t29_thread_created) return 1;
#ifdef __SWITCH__
    {
        Result rc = threadCreate(&t29_thread, t29_worker_entry, NULL,
                                 t29_stack, sizeof(t29_stack), 0x3B, 2);
        if (R_SUCCEEDED(rc)) {
            rc = threadStart(&t29_thread);
            if (R_SUCCEEDED(rc)) ok = 1;
            else threadClose(&t29_thread);
        }
        if (!ok) {
            char line[120];
            snprintf(line, sizeof(line),
                     "T29_PREFETCH_THREAD_FAIL rc=0x%08x prio=0x3B cpu=2",
                     (unsigned)rc);
            fprintf(stderr, "%s\n", line);
            fflush(stderr);
            b04_sw_evidence(line);
        }
    }
#else
    {
        DWORD tid = 0u;
        t29_thread = CreateThread(NULL, 256u * 1024u, t29_worker_entry, NULL,
                                  CREATE_SUSPENDED, &tid);
        if (t29_thread != NULL) {
            SetThreadPriority(t29_thread, THREAD_PRIORITY_BELOW_NORMAL);
            if (ResumeThread(t29_thread) != (DWORD)-1) ok = 1;
            else {
                CloseHandle(t29_thread);
                t29_thread = NULL;
            }
        }
    }
#endif
    if (ok) {
        t29_thread_created = 1;
        t29_thread_alive = 1;
        t29_joined_clean = 0;
    }
    return ok;
}

static void t29_drop_ready_locked(int index, int count_cancel, int count_ready_cancel)
{
    T29Ready *r = &t29_ready[index];
    uint64_t bytes;
    if (!r->valid) return;
    bytes = (uint64_t)r->src_len + (uint64_t)r->pix_len;
    if (r->src != NULL) free(r->src);
    if (r->pix != NULL) free(r->pix);
    if (t29_alloc_bytes >= bytes) t29_alloc_bytes -= bytes;
    else t29_alloc_bytes = 0u;
    if (count_ready_cancel) t29_add64(&t29_cancelled_ready, 1ull);
    if (!r->used) t29_add64(&t29_useless_jobs, 1ull);
    if (count_cancel) (void)count_cancel;
    memset(r, 0, sizeof(*r));
}

static void t29_clear_wait_locked(void)
{
    uint32_t i;
    for (i = 0u; i < T29_QUEUE_CAP; ++i) {
        if (t29_queue[i].valid) {
            memset(&t29_queue[i], 0, sizeof(t29_queue[i]));
            t29_add64(&t29_cancelled_wait, 1ull);
            t29_add64(&t29_useless_jobs, 1ull);
        }
    }
    t29_qhead = t29_qtail = t29_qcount = 0u;
}

static void t29_clear_ready_locked(void)
{
    unsigned i;
    for (i = 0u; i < T29_READY_CAP; ++i)
        if (t29_ready[i].valid) t29_drop_ready_locked((int)i, 0, 1);
}

static void t29_worker_loop_body(void)
{
    for (;;) {
        T29Job job;
        int have = 0;
        uint8_t *pixels = NULL;
        unsigned w = 0u, h = 0u, fmt = 0u;
        T29ReadResult rr;
        uint32_t gen0;
        uint64_t wall0 = 0ull, wall1 = 0ull, cpu0 = 0ull, cpu1 = 0ull;
        uint64_t cyc0 = 0ull, cyc1 = 0ull;
        uint64_t decode_elapsed = 0ull;
        int cpu0ok = 0, cpu1ok = 0, cyc0ok = 0, cyc1ok = 0;
        int reserve_ok = 0, discard = 0;
        int failed_read = 0, counted_drop = 0, published = 0;

        t29_spin_lock();
        if (t29_stop) { t29_spin_unlock(); break; }
#ifndef __SWITCH__
        if (t29_test_hold_worker) {
            t29_spin_unlock();
            t29_sleep_ms(1u);
            continue;
        }
#endif
        if (t29_qcount > 0u) {
            job = t29_queue[t29_qhead];
            memset(&t29_queue[t29_qhead], 0, sizeof(t29_queue[t29_qhead]));
            t29_qhead = (t29_qhead + 1u) % T29_QUEUE_CAP;
            --t29_qcount;
            /* Exactly one producer. A consumer copies the result, it does
             * not free the slot. A full generation cannot publish a new
             * result. Cancel also invalidates the job, so never decode it. */
            if (s8_mode & 2u) {
                unsigned r;
                for (r = 0; r < s9_ready_limit; ++r)
                    if (!t29_ready[r].valid) break;
                if (r == s9_ready_limit) {
                    t29_add64(&s8_queue_skips, 1ull);
                    t29_add64(&t29_skipped_ready_full, 1ull);
                    t29_add64(&t29_useless_jobs, 1ull);
                    t29_spin_unlock();
                    continue;
                }
            }
            have = 1;
            t29_running = 1;
            t29_running_gen = job.gen;
            t29_running_len = job.len;
            memcpy(t29_running_path, job.norm, (size_t)job.len + 1u);
        }
        t29_spin_unlock();
        if (!have) {
            t29_sleep_ms(1u);
            continue;
        }
        gen0 = job.gen;
        (void)gen0;
        wall0 = b04_p2_now_us();
        cpu0ok = t29_worker_cpu_us(&cpu0);
        cyc0ok = t29_worker_cycles(&cyc0);
        memset(&rr, 0, sizeof(rr));
        if (b04_t27_on || t29_ld32(&t29_gen) != t29_running_gen) {
            discard = 1;
        } else if (!t29_raw_read_archive(job.norm, &rr)) {
            discard = 1;
            failed_read = 1;
        }
#ifndef __SWITCH__
        if (!discard && t29_test_pause_after_read) {
            t29_test_paused = 1;
            while (t29_test_pause_after_read && !t29_stop) t29_sleep_ms(1u);
            t29_test_paused = 0;
            if (t29_stop || t29_ld32(&t29_gen) != t29_running_gen) discard = 1;
        }
#endif
        if (!discard && rr.src != NULL) {
            int dec_ok = 0;
            uint64_t d0 = b04_p2_now_us();
            if (t29_ld32(&t29_gen) != t29_running_gen || t29_stop) {
                discard = 1;
            } else if (!t29_budget_reserve(T29_MAX_PIX_BYTES)) {
                t29_add64(&t29_skipped_budget, 1ull);
                discard = 1;
            } else {
                reserve_ok = 1;
#ifndef __SWITCH__
                if (t29_test_fail_alloc == 3) {
                    dec_ok = 0;
                    t29_add64(&t29_alloc_fail, 1ull);
                    discard = 1;
                } else
#endif
                {
                    dec_ok = b04_natimg_decode_stb(rr.src, rr.src_len, &pixels,
                                                   &w, &h, &fmt);
                    if (dec_ok && pixels != NULL) {
                        uint64_t pix_len64 = (uint64_t)w * (uint64_t)h * 4u;
                        if (w == 0u || h == 0u || w > T29_MAX_DIM || h > T29_MAX_DIM ||
                            (uint64_t)w * (uint64_t)h > T29_MAX_PIXELS ||
                            pix_len64 > T29_MAX_PIX_BYTES ||
                            (fmt != 1u && fmt != 7u && fmt != 0x101u)) {
                            free(pixels);
                            pixels = NULL;
                            dec_ok = 0;
                        }
                    } else {
                        dec_ok = 0;
                    }
                }
                if (reserve_ok) {
                    uint64_t actual = dec_ok ? ((uint64_t)w * (uint64_t)h * 4ull) : 0ull;
                    t29_budget_release(T29_MAX_PIX_BYTES - actual);
                    reserve_ok = 0;
                    if (discard && pixels != NULL) {
                        free(pixels);
                        pixels = NULL;
                        t29_budget_release(actual);
                    }
                }
            }
            if (!discard) {
                uint64_t dec_elapsed = b04_p2_now_us() - d0;
                decode_elapsed = dec_elapsed;
                t29_add64(&t29_bg_decode_us, dec_elapsed);
                if (!dec_ok) pixels = NULL;
            }
        }
#ifndef __SWITCH__
        if (!discard && t29_test_pause_before_publish) {
            t29_test_paused = 1;
            while (t29_test_pause_before_publish && !t29_stop) t29_sleep_ms(1u);
            t29_test_paused = 0;
            if (t29_stop || t29_ld32(&t29_gen) != t29_running_gen) discard = 1;
        }
#endif
        wall1 = b04_p2_now_us();
        cpu1ok = t29_worker_cpu_us(&cpu1);
        cyc1ok = t29_worker_cycles(&cyc1);
        t29_add64(&t29_bg_jobs, 1ull);
        t29_add64(&t29_bg_wall_us, wall1 >= wall0 ? wall1 - wall0 : 0ull);
        if (cpu0ok && cpu1ok && cpu1 >= cpu0) {
            t29_add64(&t29_bg_cpu_us, cpu1 - cpu0);
            t29_add64(&t29_bg_cpu_ok, 1ull);
        }
        if (cyc0ok && cyc1ok && cyc1 >= cyc0) {
            t29_add64(&t29_bg_thread_cycles, cyc1 - cyc0);
            t29_add64(&t29_bg_cycle_ok, 1ull);
        }
        if (rr.src != NULL) t29_add64(&t29_bg_read_bytes, (uint64_t)rr.src_len);
        if (pixels != NULL) {
            t29_add64(&t29_bg_decode_bytes,
                      (uint64_t)w * (uint64_t)h * 4ull);
        }
        if (rr.src != NULL) t29_add64(&t29_bg_read_us, rr.read_us);

        t29_spin_lock();
        if (!discard && !t29_stop && t29_ld32(&t29_gen) == t29_running_gen) {
            int slot = -1;
            unsigned i;
            for (i = 0u; i < s9_ready_limit; ++i) {
                if (!t29_ready[i].valid) { slot = (int)i; break; }
            }
            if (slot < 0) {
                t29_add64(&t29_skipped_ready_full, 1ull);
                t29_add64(&t29_useless_jobs, 1ull);
                counted_drop = 1;
                discard = 1;
            } else {
                T29Ready *r = &t29_ready[slot];
                memset(r, 0, sizeof(*r));
                r->valid = 1;
                r->gen = t29_running_gen;
                r->norm_len = t29_running_len;
                memcpy(r->norm, t29_running_path, (size_t)t29_running_len + 1u);
                snprintf(r->archive, sizeof(r->archive), "%s", rr.archive);
                r->offset = rr.offset;
                r->stored = rr.stored;
                r->expanded = rr.expanded;
                r->name_size = rr.name_size;
                r->name_sum = rr.name_sum;
                r->archive_key = rr.archive_key;
                r->compressed = rr.compressed;
                r->encrypted = rr.encrypted;
                r->src = rr.src;
                r->src_len = rr.src_len;
                r->pix = pixels;
                r->pix_len = (pixels != NULL) ? (uint32_t)((uint64_t)w * (uint64_t)h * 4ull) : 0u;
                r->w = w;
                r->h = h;
                r->fmt = fmt;
                r->read_us = rr.read_us;
                r->decode_us = (pixels != NULL) ? decode_elapsed : 0ull;
                rr.src = NULL;
                pixels = NULL;
                published = 1;
                t29_add64(&t29_prepared, 1ull);
            }
        } else if (!discard) {
            discard = 1;
        }
        if (discard && !counted_drop && !published) {
            if (failed_read) {
                t29_add64(&t29_useless_jobs, 1ull);
                counted_drop = 1;
            } else {
                t29_add64(&t29_cancelled_run, 1ull);
                t29_add64(&t29_useless_jobs, 1ull);
                counted_drop = 1;
            }
        }
        (void)published;
        t29_running = 0;
        t29_running_len = 0u;
        t29_running_path[0] = '\0';
        t29_running_gen = 0u;
        t29_spin_unlock();

        if (rr.src != NULL) {
            t29_budget_release((uint64_t)rr.src_len);
            free(rr.src);
        }
        if (pixels != NULL) {
            t29_budget_release((uint64_t)w * (uint64_t)h * 4ull);
            free(pixels);
        }
        if (reserve_ok) t29_budget_release(T29_MAX_PIX_BYTES);
    }
    t29_spin_lock();
    t29_thread_alive = 0;
    t29_spin_unlock();
}

#ifdef __SWITCH__
static void t29_worker_entry(void *arg)
{
    (void)arg;
    t29_worker_loop_body();
}
#else
static DWORD WINAPI t29_worker_entry(LPVOID arg)
{
    (void)arg;
    t29_worker_loop_body();
    return 0u;
}
#endif

static int t29_enqueue_path(const char *norm, uint16_t nlen, uint32_t gen)
{
    unsigned i;
    uint32_t idx;
    if (norm == NULL || nlen == 0u || nlen > T29_MAX_PATH) return 0;
    t29_spin_lock();
    if (t29_stop || gen != t29_ld32(&t29_gen)) {
        t29_spin_unlock();
        return 0;
    }
    if (t29_running && t29_running_gen == gen && t29_running_len == nlen &&
        memcmp(t29_running_path, norm, nlen) == 0) {
        t29_add64(&t29_skipped_duplicate, 1ull);
        t29_spin_unlock();
        return 0;
    }
    for (i = 0u; i < T29_READY_CAP; ++i) {
        if (t29_ready[i].valid && t29_ready[i].norm_len == nlen &&
            memcmp(t29_ready[i].norm, norm, nlen) == 0) {
            t29_add64(&t29_skipped_duplicate, 1ull);
            t29_spin_unlock();
            return 0;
        }
    }
    for (i = 0u; i < T29_QUEUE_CAP; ++i) {
        if (t29_queue[i].valid && t29_queue[i].len == nlen &&
            memcmp(t29_queue[i].norm, norm, nlen) == 0) {
            t29_add64(&t29_skipped_duplicate, 1ull);
            t29_spin_unlock();
            return 0;
        }
    }
    if (t29_qcount >= T29_QUEUE_CAP) {
        t29_add64(&t29_skipped_full, 1ull);
        t29_spin_unlock();
        return 0;
    }
    if (!t29_ensure_thread_locked()) {
        t29_add64(&t29_alloc_fail, 1ull);
        t29_spin_unlock();
        return 0;
    }
    idx = t29_qtail;
    memset(&t29_queue[idx], 0, sizeof(t29_queue[idx]));
    t29_queue[idx].valid = 1;
    t29_queue[idx].gen = gen;
    t29_queue[idx].len = nlen;
    memcpy(t29_queue[idx].norm, norm, (size_t)nlen + 1u);
    t29_qtail = (idx + 1u) % T29_QUEUE_CAP;
    ++t29_qcount;
    t29_add64(&t29_submitted, 1ull);
    t29_spin_unlock();
    return 1;
}

void b04_t29_prefetch_scan_script(const char *path, const uint8_t *bytes, uint32_t size)
{
    char hints[T29_MAX_HINTS_PER_SCRIPT][T29_MAX_PATH + 1u];
    uint16_t lens[T29_MAX_HINTS_PER_SCRIPT];
    uint64_t t0, t1;
    uint32_t gen;
    int count, i;
    if (!b04_t29_prefetch_enabled()) return;
    if (bytes == NULL || size == 0u) return;
    if (path == NULL || strstr(path, ".nss") == NULL) return;
    /* Avoid cross-thread T27 diagnostic instrumentation/unconfirmed diag. */
    if (b04_t27_on) return;
    memset(hints, 0, sizeof(hints));
    memset(lens, 0, sizeof(lens));
    t0 = b04_p2_now_us();
    gen = t29_ld32(&t29_gen);
    count = t29_scan_script_text(bytes, size, hints, lens);
    t1 = b04_p2_now_us();
    t29_add64(&t29_scan_calls, 1ull);
    t29_add64(&t29_scan_bytes, (uint64_t)size);
    t29_add64(&t29_scan_us, t1 >= t0 ? t1 - t0 : 0ull);
    for (i = 0; i < count; ++i) {
        if (t29_enqueue_path(hints[i], lens[i], gen))
            t29_add64(&t29_scan_hints, 1ull);
    }
}

void b04_t29_prefetch_cancel(const char *reason)
{
    (void)reason;
    if (t29_mode <= 0 && !t29_thread_created) return;
    t29_spin_lock();
    t29_gen = t29_gen + 1u;
    if (t29_gen == 0u) t29_gen = 1u;
    t29_clear_wait_locked();
    t29_clear_ready_locked();
    t29_spin_unlock();
}

void b04_t29_prefetch_shutdown(void)
{
    int created;
    if (t29_mode <= 0 && !t29_thread_created) return;
    t29_spin_lock();
    t29_stop = 1;
    t29_gen = t29_gen + 1u;
    if (t29_gen == 0u) t29_gen = 1u;
    t29_clear_wait_locked();
    t29_clear_ready_locked();
    created = t29_thread_created && !t29_joining;
    if (created) t29_joining = 1;
    t29_spin_unlock();
    if (created) {
        int joined;
#ifdef __SWITCH__
        joined = R_SUCCEEDED(threadWaitForExit(&t29_thread));
        if (joined) threadClose(&t29_thread);
#else
        joined = t29_thread != NULL && !t29_test_join_timeout &&
                 WaitForSingleObject(t29_thread, 5000u) == WAIT_OBJECT_0;
        if (joined) {
            CloseHandle(t29_thread);
            t29_thread = NULL;
        }
#endif
        t29_spin_lock();
        t29_joining = 0;
        if (joined) t29_thread_created = 0;
        t29_joined_clean = joined && !t29_thread_alive && !t29_running;
        t29_spin_unlock();
    }
}

int b04_t29_prefetch_take_raw(const char *guest_path, const char *archive_path,
                              uint64_t offset, uint32_t stored, uint32_t expanded,
                              uint8_t compressed, uint8_t encrypted,
                              uint32_t archive_key, uint16_t name_size,
                              uint32_t name_sum, uint8_t **out, uint32_t *out_size)
{
    char norm[T29_MAX_PATH + 1u];
    uint16_t nlen = 0u;
    unsigned i;
    int found_path = 0, matched = 0, stale = 0;
    uint8_t *copy = NULL;
    uint64_t t0, t1;
    if (!b04_t29_prefetch_enabled()) return 0;
    if (guest_path == NULL || archive_path == NULL || out == NULL || out_size == NULL)
        return 0;
    if (!t29_norm_path(guest_path, norm, sizeof(norm), &nlen)) return 0;
    t0 = b04_p2_now_us();
    t29_spin_lock();
    for (i = 0u; i < T29_READY_CAP; ++i) {
        T29Ready *r = &t29_ready[i];
        if (!r->valid) continue;
        if (r->norm_len != nlen || memcmp(r->norm, norm, nlen) != 0) continue;
        found_path = 1;
        if (r->gen != t29_ld32(&t29_gen)) { stale = 1; continue; }
        if (strcmp(r->archive, archive_path) != 0 || r->offset != offset ||
            r->stored != stored || r->expanded != expanded ||
            r->compressed != compressed || r->encrypted != encrypted ||
            r->archive_key != archive_key || r->name_size != name_size ||
            r->name_sum != name_sum) {
            t29_add64(&t29_miss_wrong_params, 1ull);
            continue;
        }
        if (r->src == NULL || r->src_len != expanded || expanded == 0u) continue;
#ifndef __SWITCH__
        if (t29_test_fail_take) copy = NULL;
        else
#endif
            copy = (uint8_t *)malloc(r->src_len);
        if (copy == NULL) {
            t29_add64(&t29_take_alloc_fail, 1ull);
            continue;
        }
        memcpy(copy, r->src, r->src_len);
        *out = copy;
        *out_size = r->src_len;
        t29_add64(&t29_raw_hits, 1ull);
        t29_add64(&t29_saved_read_us, r->read_us);
        t29_add64(&t29_take_copy_bytes, r->src_len);
        if (!r->used) {
            r->used = 1;
            t29_add64(&t29_useful_jobs, 1ull);
        }
        matched = 1;
        break;
    }
    t29_spin_unlock();
    if (stale) t29_add64(&t29_miss_stale_gen, 1ull);
    if (!matched) {
        if (!found_path) t29_add64(&t29_miss_not_ready, 1ull);
        return 0;
    }
    t1 = b04_p2_now_us();
    t29_add64(&t29_take_us, t1 >= t0 ? t1 - t0 : 0ull);
    return 1;
}

int b04_t29_prefetch_try_take_image(const uint8_t *src, unsigned n, uint8_t **out,
                                    unsigned *w, unsigned *h, unsigned *fmt)
{
    unsigned i;
    int found_same_len = 0, wrong_bytes = 0, stale = 0, matched = 0;
    uint8_t *copy = NULL;
    uint64_t t0, t1;
    if (!b04_t29_prefetch_enabled()) return 0;
    if (src == NULL || n == 0u || out == NULL || w == NULL || h == NULL || fmt == NULL)
        return 0;
    t0 = b04_p2_now_us();
    t29_spin_lock();
    for (i = 0u; i < T29_READY_CAP; ++i) {
        T29Ready *r = &t29_ready[i];
        if (!r->valid) continue;
        if (r->gen != t29_ld32(&t29_gen)) { stale = 1; continue; }
        if (r->src == NULL || r->src_len != n) continue;
        found_same_len = 1;
        if (r->pix == NULL || memcmp(r->src, src, n) != 0) {
            if (memcmp(r->src, src, n) != 0) wrong_bytes = 1;
            continue;
        }
        if (r->w == 0u || r->h == 0u || r->w > T29_MAX_DIM || r->h > T29_MAX_DIM ||
            (uint64_t)r->w * (uint64_t)r->h > T29_MAX_PIXELS ||
            (uint64_t)r->w * (uint64_t)r->h * 4ull != r->pix_len ||
            (r->fmt != 1u && r->fmt != 7u && r->fmt != 0x101u))
            continue;
#ifndef __SWITCH__
        if (t29_test_fail_take) copy = NULL;
        else
#endif
            copy = (uint8_t *)malloc(r->pix_len);
        if (copy == NULL) {
            t29_add64(&t29_take_alloc_fail, 1ull);
            continue;
        }
        memcpy(copy, r->pix, r->pix_len);
        *out = copy;
        *w = r->w;
        *h = r->h;
        *fmt = r->fmt;
        if (r->image_hits == 0u) t29_add64(&t29_first_img_hits, 1ull);
        else t29_add64(&t29_repeat_img_hits, 1ull);
        r->image_hits += 1u;
        t29_add64(&t29_img_hits, 1ull);
        t29_add64(&t29_saved_decode_us, r->decode_us);
        t29_add64(&t29_take_copy_bytes, (uint64_t)r->pix_len);
        if (!r->used) {
            r->used = 1;
            t29_add64(&t29_useful_jobs, 1ull);
        }
        matched = 1;
        break;
    }
    t29_spin_unlock();
    if (stale) t29_add64(&t29_miss_stale_gen, 1ull);
    if (wrong_bytes && !matched) t29_add64(&t29_miss_wrong_source, 1ull);
    if (!matched) {
        if (!found_same_len) t29_add64(&t29_miss_not_ready, 1ull);
        return 0;
    }
    t1 = b04_p2_now_us();
    t29_add64(&t29_take_us, t1 >= t0 ? t1 - t0 : 0ull);
    return 1;
}

void b04_t29_prefetch_report(void)
{
    char line[1600];
    if (t29_reported || !b04_t29_prefetch_enabled()) return;
    t29_reported = 1;
    snprintf(line, sizeof(line),
             "T29_PREFETCH_REPORT threshold=literal_image budget=%llu "
             "scan_calls=%llu scan_bytes=%llu scan_us=%llu scan_hints=%llu "
             "submitted=%llu prepared=%llu skipped_duplicate=%llu "
             "skipped_full=%llu skipped_budget=%llu skipped_ready_full=%llu "
             "skipped_oversize=%llu errors=%llu alloc_fail=%llu "
             "take_alloc_fail=%llu raw_hits=%llu img_hits=%llu "
             "first_img_hits=%llu repeat_img_hits=%llu useful_jobs=%llu "
             "useless_jobs=%llu cancelled_wait=%llu cancelled_run=%llu "
             "cancelled_ready=%llu miss_not_ready=%llu wrong_source=%llu "
             "wrong_params=%llu stale_gen=%llu saved_read_est_us=%llu "
             "saved_decode_est_us=%llu take_copy_bytes=%llu take_us=%llu "
             "bg_jobs=%llu bg_cpu_us=%llu bg_cpu_ok=%llu bg_wall_us=%llu "
             "bg_read_us=%llu bg_decode_us=%llu bg_read_bytes=%llu "
             "bg_decode_bytes=%llu peak_bytes=%llu live_bytes=%llu "
             "bg_thread_cycles=%llu bg_cycle_ok=%llu "
             "thread_created=%d thread_alive=%d joined_clean=%d",
             (unsigned long long)t29_budget,
             (unsigned long long)t29_ld64(&t29_scan_calls),
             (unsigned long long)t29_ld64(&t29_scan_bytes),
             (unsigned long long)t29_ld64(&t29_scan_us),
             (unsigned long long)t29_ld64(&t29_scan_hints),
             (unsigned long long)t29_ld64(&t29_submitted),
             (unsigned long long)t29_ld64(&t29_prepared),
             (unsigned long long)t29_ld64(&t29_skipped_duplicate),
             (unsigned long long)t29_ld64(&t29_skipped_full),
             (unsigned long long)t29_ld64(&t29_skipped_budget),
             (unsigned long long)t29_ld64(&t29_skipped_ready_full),
             (unsigned long long)t29_ld64(&t29_skipped_oversize),
             (unsigned long long)t29_ld64(&t29_errors),
             (unsigned long long)t29_ld64(&t29_alloc_fail),
             (unsigned long long)t29_ld64(&t29_take_alloc_fail),
             (unsigned long long)t29_ld64(&t29_raw_hits),
             (unsigned long long)t29_ld64(&t29_img_hits),
             (unsigned long long)t29_ld64(&t29_first_img_hits),
             (unsigned long long)t29_ld64(&t29_repeat_img_hits),
             (unsigned long long)t29_ld64(&t29_useful_jobs),
             (unsigned long long)t29_ld64(&t29_useless_jobs),
             (unsigned long long)t29_ld64(&t29_cancelled_wait),
             (unsigned long long)t29_ld64(&t29_cancelled_run),
             (unsigned long long)t29_ld64(&t29_cancelled_ready),
             (unsigned long long)t29_ld64(&t29_miss_not_ready),
             (unsigned long long)t29_ld64(&t29_miss_wrong_source),
             (unsigned long long)t29_ld64(&t29_miss_wrong_params),
             (unsigned long long)t29_ld64(&t29_miss_stale_gen),
             (unsigned long long)t29_ld64(&t29_saved_read_us),
             (unsigned long long)t29_ld64(&t29_saved_decode_us),
             (unsigned long long)t29_ld64(&t29_take_copy_bytes),
             (unsigned long long)t29_ld64(&t29_take_us),
             (unsigned long long)t29_ld64(&t29_bg_jobs),
             (unsigned long long)t29_ld64(&t29_bg_cpu_us),
             (unsigned long long)t29_ld64(&t29_bg_cpu_ok),
             (unsigned long long)t29_ld64(&t29_bg_wall_us),
             (unsigned long long)t29_ld64(&t29_bg_read_us),
             (unsigned long long)t29_ld64(&t29_bg_decode_us),
             (unsigned long long)t29_ld64(&t29_bg_read_bytes),
             (unsigned long long)t29_ld64(&t29_bg_decode_bytes),
             (unsigned long long)t29_peak_bytes,
             (unsigned long long)t29_ld64(&t29_alloc_bytes),
             (unsigned long long)t29_ld64(&t29_bg_thread_cycles),
             (unsigned long long)t29_ld64(&t29_bg_cycle_ok),
             t29_thread_created, t29_thread_alive, t29_joined_clean);
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
}

/* ---- deterministic Win64 selftest with synthetic NPA fixtures ---- */
#ifndef __SWITCH__
static void t29_test_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 255u);
    p[1] = (uint8_t)((v >> 8) & 255u);
    p[2] = (uint8_t)((v >> 16) & 255u);
    p[3] = (uint8_t)((v >> 24) & 255u);
}

static int t29_test_write_fixture_archive(const char *scratch)
{
    static const char *names[5] = { "t29/one.png", "t29/two.jpg", "t29/odd.png",
                                    "t29/four.png", "t29/five.png" };
    const uint8_t *payload[5];
    uint32_t plen[5];
    uint8_t *encbuf[5];
    uint32_t stored[5];
    uint32_t key1 = 0x11223344u, key2 = 0x55667788u;
    uint32_t arc_key = key1 * key2;
    uint8_t inv[256];
    uint8_t dir[2048];
    uint32_t dpos = 0u, rel = 0u;
    uint8_t header[41];
    FILE *f;
    char path[700];
    unsigned ei, i;
    payload[0] = t27_fix_png_rgb; plen[0] = T27_FIX_PNG_RGB_LEN;
    payload[1] = t27_fix_jpg_small; plen[1] = T27_FIX_JPG_SMALL_LEN;
    payload[2] = t27_fix_png_odd; plen[2] = T27_FIX_PNG_ODD_LEN;
    payload[3] = t27_fix_png_rgb; plen[3] = T27_FIX_PNG_RGB_LEN;
    payload[4] = t27_fix_jpg_small; plen[4] = T27_FIX_JPG_SMALL_LEN;
    for (i = 0u; i < 256u; ++i) inv[entry_decoder_table[i]] = (uint8_t)i;
    memset(header, 0, sizeof(header));
    memcpy(header, "NPA\x01", 4u);
    t29_test_put32(header + 7, key1);
    t29_test_put32(header + 11, key2);
    header[15] = 1u;
    header[16] = 1u;
    t29_test_put32(header + 17, 5u);
    t29_test_put32(header + 21, 0u);
    t29_test_put32(header + 25, 5u);
    for (ei = 0u; ei < 5u; ++ei) {
        uint32_t name_len = (uint32_t)strlen(names[ei]);
        uint32_t bias = t29_byte_sum(arc_key) + t29_byte_sum(ei);
        uint32_t name_sum = 0u;
        uint32_t entry_key, zlen, pos = 0u;
        uint32_t ad = adler32(adler32(0u, Z_NULL, 0u), payload[ei], plen[ei]);
        uint8_t *comp = (uint8_t *)malloc((size_t)plen[ei] + 16u);
        if (comp == NULL) return 0;
        comp[pos++] = 0x78u;
        comp[pos++] = 0x01u;
        comp[pos++] = (plen[ei] <= 65535u) ? 0x01u : 0x00u;
        comp[pos++] = (uint8_t)(plen[ei] & 255u);
        comp[pos++] = (uint8_t)((plen[ei] >> 8) & 255u);
        comp[pos++] = (uint8_t)((~plen[ei]) & 255u);
        comp[pos++] = (uint8_t)(((~plen[ei]) >> 8) & 255u);
        memcpy(comp + pos, payload[ei], plen[ei]);
        pos += plen[ei];
        comp[pos++] = (uint8_t)((ad >> 24) & 255u);
        comp[pos++] = (uint8_t)((ad >> 16) & 255u);
        comp[pos++] = (uint8_t)((ad >> 8) & 255u);
        comp[pos++] = (uint8_t)(ad & 255u);
        zlen = pos;
        stored[ei] = zlen;
        encbuf[ei] = (uint8_t *)malloc((size_t)zlen);
        if (encbuf[ei] == NULL) { free(comp); return 0; }
        for (i = 0u; i < name_len; ++i) name_sum += (unsigned char)names[ei][i];
        entry_key = ((0x87654321u - name_sum) * name_len + arc_key) * plen[ei];
        memcpy(encbuf[ei], comp, (size_t)zlen);
        for (i = 0u; i < stored[ei] && i < 0x1000u + name_len; ++i) {
            uint32_t need = (comp[i] + entry_key + i) & 255u;
            encbuf[ei][i] = inv[need];
        }
        free(comp);
        if (dpos + 4u + name_len + 17u > sizeof(dir)) return 0;
        t29_test_put32(dir + dpos, name_len);
        dpos += 4u;
        for (i = 0u; i < name_len; ++i)
            dir[dpos + i] = (uint8_t)((unsigned char)names[ei][i] + bias - 0xfcu * i);
        dpos += name_len;
        dir[dpos] = 2u;
        t29_test_put32(dir + dpos + 1, 0u);
        t29_test_put32(dir + dpos + 5, rel);
        t29_test_put32(dir + dpos + 9, stored[ei]);
        t29_test_put32(dir + dpos + 13, plen[ei]);
        dpos += 17u;
        rel += stored[ei];
    }
    t29_test_put32(header + 37, dpos);
    snprintf(path, sizeof(path), "%s/cg.npa", scratch);
    f = fopen(path, "wb");
    if (f == NULL) return 0;
    if (fwrite(header, 1u, sizeof(header), f) != sizeof(header) ||
        fwrite(dir, 1u, dpos, f) != dpos) {
        fclose(f);
        return 0;
    }
    for (ei = 0u; ei < 5u; ++ei) {
        if (fwrite(encbuf[ei], 1u, stored[ei], f) != stored[ei]) {
            fclose(f);
            return 0;
        }
    }
    fclose(f);
    for (ei = 0u; ei < 5u; ++ei) { free(encbuf[ei]); }
    return 1;
}

static void t29_test_reset(void)
{
    unsigned i;
    t29_test_hold_worker = 0;
    t29_test_pause_after_read = 0;
    t29_test_pause_before_publish = 0;
    t29_test_paused = 0;
    t29_test_fail_alloc = 0;
    t29_test_fail_take = 0;
    b04_t29_prefetch_shutdown();
    t29_spin_lock();
    t29_clear_wait_locked();
    t29_stop = 0;
    t29_joining = 0;
    for (i = 0u; i < T29_READY_CAP; ++i) {
        memset(&t29_ready[i], 0, sizeof(t29_ready[i]));
    }
    t29_running = 0;
    t29_running_len = 0u;
    t29_running_gen = 0u;
    t29_alloc_bytes = 0ull;
    if (!t29_test_accumulate) t29_peak_bytes = 0ull;
    t29_budget = T29_DEFAULT_BUDGET;
    t29_gen = 1u;
    t29_thread_created = 0;
    t29_thread_alive = 0;
    t29_joined_clean = 0;
    if (!t29_test_accumulate) {
        t29_scan_calls = t29_scan_bytes = t29_scan_us = t29_scan_hints = 0ull;
        t29_submitted = t29_prepared = 0ull;
        t29_skipped_duplicate = t29_skipped_full = 0ull;
        t29_skipped_budget = t29_skipped_ready_full = t29_skipped_oversize = 0ull;
        t29_errors = t29_alloc_fail = t29_take_alloc_fail = 0ull;
        t29_raw_hits = t29_img_hits = t29_first_img_hits = t29_repeat_img_hits = 0ull;
        t29_useful_jobs = t29_useless_jobs = 0ull;
        t29_cancelled_wait = t29_cancelled_run = t29_cancelled_ready = 0ull;
        t29_miss_not_ready = t29_miss_wrong_source = 0ull;
        t29_miss_wrong_params = t29_miss_stale_gen = 0ull;
        t29_saved_read_us = t29_saved_decode_us = 0ull;
        t29_take_copy_bytes = t29_take_us = 0ull;
        t29_bg_jobs = t29_bg_cpu_us = t29_bg_cpu_ok = t29_bg_wall_us = 0ull;
        t29_bg_thread_cycles = t29_bg_cycle_ok = 0ull;
        t29_bg_read_us = t29_bg_decode_us = 0ull;
        t29_bg_read_bytes = t29_bg_decode_bytes = 0ull;
    }
    t29_spin_unlock();
}

static int t29_test_wait_prepared(uint64_t target, unsigned timeout_ms)
{
    uint64_t deadline = b04_p2_now_us() + (uint64_t)timeout_ms * 1000ull;
    for (;;) {
        if (t29_ld64(&t29_prepared) >= target) return 1;
        if (b04_p2_now_us() >= deadline) break;
        t29_sleep_ms(1u);
    }
    return t29_ld64(&t29_prepared) >= target;
}

static int t29_test_wait_idle(unsigned timeout_ms)
{
    uint64_t deadline = b04_p2_now_us() + (uint64_t)timeout_ms * 1000ull;
    for (;;) {
        int busy;
        t29_spin_lock();
        busy = t29_qcount > 0u || t29_running;
        t29_spin_unlock();
        if (!busy) return 1;
        if (b04_p2_now_us() >= deadline) break;
        t29_sleep_ms(1u);
    }
    return 0;
}

static int t29_test_wait_paused(unsigned timeout_ms)
{
    uint64_t deadline = b04_p2_now_us() + (uint64_t)timeout_ms * 1000ull;
    for (;;) {
        if (t29_test_paused) return 1;
        if (b04_p2_now_us() >= deadline) break;
        t29_sleep_ms(1u);
    }
    return t29_test_paused;
}

static int t29_test_find_ready(const char *norm, T29Ready *copy)
{
    unsigned i;
    int found = 0;
    t29_spin_lock();
    for (i = 0u; i < T29_READY_CAP; ++i) {
        if (t29_ready[i].valid && strcmp(t29_ready[i].norm, norm) == 0) {
            if (copy != NULL) *copy = t29_ready[i];
            found = 1;
            break;
        }
    }
    t29_spin_unlock();
    return found;
}

static DWORD WINAPI t29_test_shutdown_thread(LPVOID arg)
{
    (void)arg;
    b04_t29_prefetch_shutdown();
    return 0u;
}

int b04_t29_prefetch_selftest(const char *scratch)
{
    int saved_mode = t29_mode;
    int saved_t27_on = b04_t27_on;
    const char *saved_override = t29_root_override;
    int ok = 1, cases = 0;
    char script[1400];
    char hints[T29_MAX_HINTS_PER_SCRIPT][T29_MAX_PATH + 1u];
    uint16_t lens[T29_MAX_HINTS_PER_SCRIPT];
    int hn;
    uint8_t *ref = NULL, *got = NULL;
    unsigned rw = 0u, rh = 0u, rf = 0u, gw = 0u, gh = 0u, gf = 0u;
    T29Ready rc;
    uint8_t *raw = NULL;
    uint32_t raw_len = 0u;
    uint64_t base, base_alloc, base_fail, base_hit, base_wrong;
    char norm_copy[600];

    if (scratch == NULL || scratch[0] == '\0') return 0;
    t29_root_override = scratch;
    b04_t27_on = 0;
    t29_test_accumulate = 0;
    t29_mode = 1;
    t29_test_reset();
    t29_test_accumulate = 1;

    if (!t29_test_write_fixture_archive(scratch)) ok = 0;
    cases++;

    /* 1. Default/off did not create a worker before mode was forced. */
    if (t29_thread_created || t29_alloc_bytes != 0ull) ok = 0;
    cases++;

    /* 2. Restricted scanner: only straight-line literal chapter refs. */
    snprintf(script, sizeof(script),
        "#include \"nss/function.nss\"\n"
        "function hidden() { CreateTextureEX(\"x\",1,0,0,\"cg/t29/fn.png\"); }\n"
        "chapter main {\n"
        " // CreateTextureEX(\"x\",1,0,0,\"cg/t29/comment.png\");\n"
        " /* nested /* cg/t29/block.png */ end */\n"
        " CreateTextureEX(\"a\",1,0,0,\"cg/t29/one.png\");\n"
        " $x = \"cg/t29/dyn.png\" + $y;\n"
        " if($f) { CreateTextureEX(\"b\",1,0,0,\"cg/t29/branch.png\"); }\n"
        " if($g) CreateTextureEX(\"c\",1,0,0,\"cg/t29/branch2.png\");\n"
        " <PRE>\"cg/t29/pre.png\"</PRE>\n"
        " CreateTextureEX(\"d\",1,0,0,\"cg/t29/pattern-%%03d.png\");\n"
        " CreateTextureEX(\"e\",1,0,0,\"cg/t29/two.jpg\");\n"
        "}\n"
        "scene aux { CreateTextureEX(\"f\",1,0,0,\"cg/t29/odd.png\"); }\n");
    hn = t29_scan_script_text((const uint8_t *)script, (uint32_t)strlen(script),
                              hints, lens);
    if (hn != 3 || strcmp(hints[0], "cg/t29/one.png") != 0 ||
        strcmp(hints[1], "cg/t29/two.jpg") != 0 ||
        strcmp(hints[2], "cg/t29/odd.png") != 0)
        ok = 0;
    cases++;

    /* 3. Worker prefetch/read/decode compared with direct decoder. */
    base = t29_ld64(&t29_prepared);
    b04_t29_prefetch_scan_script("nss/test.nss", (const uint8_t *)script,
                                 (uint32_t)strlen(script));
    if (!t29_test_wait_prepared(base + 3ull, 3000u)) ok = 0;
    if (ok) {
        if (!t29_test_find_ready("cg/t29/one.png", &rc)) ok = 0;
        if (ok) {
            if (!b04_natimg_decode_stb(t27_fix_png_rgb, T27_FIX_PNG_RGB_LEN,
                                       &ref, &rw, &rh, &rf)) ok = 0;
            if (ok && (rc.src_len != T27_FIX_PNG_RGB_LEN ||
                       memcmp(rc.src, t27_fix_png_rgb, rc.src_len) != 0 ||
                       rc.pix_len != (uint32_t)(rw * rh * 4u) ||
                       rc.w != rw || rc.h != rh || rc.fmt != rf ||
                       memcmp(rc.pix, ref, rc.pix_len) != 0)) ok = 0;
            if (ref != NULL) { free(ref); ref = NULL; }
            if (ok) {
                if (!b04_t29_prefetch_try_take_image(t27_fix_png_rgb,
                                                     T27_FIX_PNG_RGB_LEN,
                                                     &got, &gw, &gh, &gf)) ok = 0;
                if (ok) {
                    if (!b04_natimg_decode_stb(t27_fix_png_rgb, T27_FIX_PNG_RGB_LEN,
                                               &ref, &rw, &rh, &rf) ||
                        gw != rw || gh != rh || gf != rf ||
                        memcmp(got, ref, (size_t)gw * gh * 4u) != 0) ok = 0;
                    free(got); got = NULL;
                    if (ref != NULL) { free(ref); ref = NULL; }
                }
            }
        }
    }
    cases++;

    /* 4. Full raw take validation, wrong params, wrong source, stale gen. */
    if (ok && t29_test_find_ready("cg/t29/one.png", &rc)) {
        if (!b04_t29_prefetch_take_raw("cg/t29/one.png", rc.archive, rc.offset,
                                       rc.stored, rc.expanded, rc.compressed,
                                       rc.encrypted, rc.archive_key, rc.name_size,
                                       rc.name_sum, &raw, &raw_len)) ok = 0;
        if (ok) {
            if (raw_len != T27_FIX_PNG_RGB_LEN ||
                memcmp(raw, t27_fix_png_rgb, raw_len) != 0) ok = 0;
            free(raw); raw = NULL;
        }
        base_alloc = t29_ld64(&t29_miss_wrong_params);
        {
            uint8_t *no = NULL; uint32_t ns = 0u;
            if (b04_t29_prefetch_take_raw("cg/t29/one.png", rc.archive,
                                          rc.offset + 1u, rc.stored, rc.expanded,
                                          rc.compressed, rc.encrypted,
                                          rc.archive_key, rc.name_size,
                                          rc.name_sum, &no, &ns))
                ok = 0;
            if (no != NULL) { free(no); ok = 0; }
        }
        if (t29_ld64(&t29_miss_wrong_params) <= base_alloc) ok = 0;
        base_wrong = t29_ld64(&t29_miss_wrong_source);
        {
            uint8_t badbuf[T27_FIX_PNG_RGB_LEN];
            uint8_t *no = NULL; unsigned nw = 0u, nh = 0u, nf = 0u;
            memcpy(badbuf, t27_fix_png_rgb, sizeof(badbuf));
            badbuf[0] ^= 0xFFu;
            if (b04_t29_prefetch_try_take_image(badbuf, sizeof(badbuf),
                                                &no, &nw, &nh, &nf)) ok = 0;
            if (no != NULL) { free(no); ok = 0; }
        }
        if (t29_ld64(&t29_miss_wrong_source) <= base_wrong) ok = 0;
    } else ok = 0;
    cases++;

    /* 5. Take allocation failure falls back; entry remains valid. */
    if (ok) {
        uint8_t *no = NULL; uint32_t ns = 0u;
        base_fail = t29_ld64(&t29_take_alloc_fail);
        t29_test_fail_take = 1;
        if (b04_t29_prefetch_take_raw("cg/t29/one.png", rc.archive, rc.offset,
                                      rc.stored, rc.expanded, rc.compressed,
                                      rc.encrypted, rc.archive_key, rc.name_size,
                                      rc.name_sum, &no, &ns)) ok = 0;
        t29_test_fail_take = 0;
        if (t29_ld64(&t29_take_alloc_fail) <= base_fail) ok = 0;
        if (no != NULL) { free(no); ok = 0; }
        if (ok && !b04_t29_prefetch_take_raw("cg/t29/one.png", rc.archive,
                                             rc.offset, rc.stored, rc.expanded,
                                             rc.compressed, rc.encrypted,
                                             rc.archive_key, rc.name_size,
                                             rc.name_sum, &raw, &raw_len))
            ok = 0;
        if (raw != NULL) { free(raw); raw = NULL; }
    }
    cases++;

    /* 6. Worker OOM stages: stored alloc, expanded alloc, pixel reserve. */
    b04_t29_prefetch_cancel("test_oom");
    for (int phase = 1; phase <= 3 && ok; ++phase) {
        base = t29_ld64(&t29_prepared);
        base_fail = t29_ld64(&t29_alloc_fail);
        t29_test_fail_alloc = phase;
        b04_t29_prefetch_scan_script("nss/oom.nss",
            (const uint8_t *)"chapter main { CreateTextureEX(\"x\",1,0,0,\"cg/t29/two.jpg\"); }",
            (uint32_t)strlen("chapter main { CreateTextureEX(\"x\",1,0,0,\"cg/t29/two.jpg\"); }"));
        if (!t29_test_wait_idle(3000u)) ok = 0;
        t29_test_fail_alloc = 0;
        if (t29_ld64(&t29_prepared) != base) ok = 0;
        if (t29_ld64(&t29_alloc_fail) <= base_fail) ok = 0;
        if (t29_ld64(&t29_alloc_bytes) != 0ull) ok = 0;
        t29_spin_lock();
        t29_gen++;
        t29_clear_wait_locked();
        t29_clear_ready_locked();
        t29_spin_unlock();
        b04_t29_prefetch_cancel("test_oom_next");
    }
    cases++;

    /* 7. Queue full with held worker, cancel wait, duplicate suppression. */
    b04_t29_prefetch_cancel("test_full");
    t29_test_hold_worker = 1;
    {
        char many[3000];
        int p = 0, i;
        p += snprintf(many + p, sizeof(many) - (size_t)p, "chapter main {");
        for (i = 0; i < 8; ++i)
            p += snprintf(many + p, sizeof(many) - (size_t)p,
                          " CreateTextureEX(\"x\",1,0,0,\"cg/t29/a%02d.png\");", i);
        p += snprintf(many + p, sizeof(many) - (size_t)p, " }");
        b04_t29_prefetch_scan_script("nss/many.nss", (const uint8_t *)many, (uint32_t)p);
        b04_t29_prefetch_scan_script("nss/many.nss", (const uint8_t *)many, (uint32_t)p);
        p = 0;
        p += snprintf(many + p, sizeof(many) - (size_t)p, "chapter main {");
        for (i = 0; i < 8; ++i)
            p += snprintf(many + p, sizeof(many) - (size_t)p,
                          " CreateTextureEX(\"x\",1,0,0,\"cg/t29/b%02d.png\");", i);
        p += snprintf(many + p, sizeof(many) - (size_t)p, " }");
        b04_t29_prefetch_scan_script("nss/many2.nss", (const uint8_t *)many, (uint32_t)p);
        t29_spin_lock();
        if (t29_qcount != T29_QUEUE_CAP) ok = 0;
        t29_spin_unlock();
        if (t29_ld64(&t29_skipped_full) == 0ull) ok = 0;
        if (t29_ld64(&t29_skipped_duplicate) == 0ull) ok = 0;
    }
    t29_test_hold_worker = 0;
    b04_t29_prefetch_cancel("test_full_cancel");
    if (!t29_test_wait_idle(3000u)) ok = 0;
    if (t29_ld64(&t29_cancelled_wait) == 0ull) ok = 0;
    if (t29_ld64(&t29_alloc_bytes) != 0ull) ok = 0;
    cases++;

    /* 7b. Ready-slot cap and budget rejection. */
    b04_t29_prefetch_cancel("test_cap");
    uint64_t previous_full = t29_ld64(&t29_skipped_ready_full);
    uint64_t expected_ready = s9_ready_limit<5u ? s9_ready_limit : 5u;
    uint64_t previous_jobs = t29_ld64(&t29_bg_jobs);
    uint64_t previous_skips = t29_ld64(&s8_queue_skips);
    base = t29_ld64(&t29_prepared);
    {
        static const char cap_script[] =
            "chapter main { CreateTextureEX(\"a\",1,0,0,\"cg/t29/one.png\"); "
            "CreateTextureEX(\"b\",1,0,0,\"cg/t29/two.jpg\"); "
            "CreateTextureEX(\"c\",1,0,0,\"cg/t29/odd.png\"); "
            "CreateTextureEX(\"d\",1,0,0,\"cg/t29/four.png\"); "
            "CreateTextureEX(\"e\",1,0,0,\"cg/t29/five.png\"); }";
        b04_t29_prefetch_scan_script("nss/cap.nss", (const uint8_t *)cap_script,
                                     (uint32_t)strlen(cap_script));
    }
    if (!t29_test_wait_idle(3000u)) ok = 0;
    if (t29_ld64(&t29_prepared) - base != expected_ready) ok = 0;
    if (t29_ld64(&t29_skipped_ready_full)-previous_full != 5u-expected_ready) ok = 0;
    if ((s8_mode & 2u) && (t29_ld64(&t29_bg_jobs)-previous_jobs != expected_ready ||
        t29_ld64(&s8_queue_skips)-previous_skips != 5u-expected_ready)) ok = 0;
    b04_t29_prefetch_cancel("test_cap_done");
    if (t29_ld64(&t29_alloc_bytes) != 0ull) ok = 0;
    base = t29_ld64(&t29_skipped_budget);
    base_fail = t29_ld64(&t29_prepared);
    t29_budget = 1024ull;
    {
        static const char budget_script[] =
            "chapter main { CreateTextureEX(\"x\",1,0,0,\"cg/t29/one.png\"); }";
        b04_t29_prefetch_scan_script("nss/budget.nss", (const uint8_t *)budget_script,
                                     (uint32_t)strlen(budget_script));
    }
    if (!t29_test_wait_idle(3000u)) ok = 0;
    t29_budget = T29_DEFAULT_BUDGET;
    if (t29_ld64(&t29_skipped_budget) <= base) ok = 0;
    if (t29_ld64(&t29_prepared) != base_fail) ok = 0;
    if (t29_ld64(&t29_alloc_bytes) != 0ull) ok = 0;
    b04_t29_prefetch_cancel("test_budget_done");
    cases++;

    /* 8. Read error/missing member does not publish and does not wait. */
    base = t29_ld64(&t29_prepared);
    base_fail = t29_ld64(&t29_errors);
    b04_t29_prefetch_scan_script("nss/miss.nss",
        (const uint8_t *)"chapter main { CreateTextureEX(\"x\",1,0,0,\"cg/t29/missing.png\"); }",
        (uint32_t)strlen("chapter main { CreateTextureEX(\"x\",1,0,0,\"cg/t29/missing.png\"); }"));
    if (!t29_test_wait_idle(3000u)) ok = 0;
    if (t29_ld64(&t29_prepared) != base) ok = 0;
    if (t29_ld64(&t29_errors) <= base_fail) ok = 0;
    if (t29_ld64(&t29_alloc_bytes) != 0ull) ok = 0;
    cases++;

    /* 9. Cancel during running read/decode discards late result. */
    base = t29_ld64(&t29_cancelled_run);
    t29_test_pause_after_read = 1;
    b04_t29_prefetch_scan_script("nss/cancel.nss",
        (const uint8_t *)"chapter main { CreateTextureEX(\"x\",1,0,0,\"cg/t29/two.jpg\"); }",
        (uint32_t)strlen("chapter main { CreateTextureEX(\"x\",1,0,0,\"cg/t29/two.jpg\"); }"));
    if (!t29_test_wait_paused(3000u)) ok = 0;
    b04_t29_prefetch_cancel("scene_jump_load");
    /* The cancelled worker must not suppress a same-path new generation. */
    const char *retry_path = "cg/t29/two.jpg";
    if (!t29_enqueue_path(retry_path, (uint16_t)strlen(retry_path),
                          t29_ld32(&t29_gen))) ok = 0;
    b04_t29_prefetch_cancel("cancel_retry");
    t29_test_pause_after_read = 0;
    if (!t29_test_wait_idle(3000u)) ok = 0;
    if (t29_ld64(&t29_cancelled_run) <= base) ok = 0;
    if (t29_ld64(&t29_alloc_bytes) != 0ull) ok = 0;
    if (t29_test_find_ready("cg/t29/two.jpg", NULL)) ok = 0;
    cases++;

    /* 10. Shutdown concurrent with a paused running worker. */
    t29_test_pause_before_publish = 1;
    b04_t29_prefetch_scan_script("nss/shutdown.nss",
        (const uint8_t *)"chapter main { CreateTextureEX(\"x\",1,0,0,\"cg/t29/two.jpg\"); }",
        (uint32_t)strlen("chapter main { CreateTextureEX(\"x\",1,0,0,\"cg/t29/two.jpg\"); }"));
    if (!t29_test_wait_paused(3000u)) ok = 0;
    if (ok) {
        HANDLE ht = CreateThread(NULL, 0u, t29_test_shutdown_thread, NULL, 0u, NULL);
        if (ht == NULL) ok = 0;
        else {
            t29_sleep_ms(20u);
            t29_test_pause_before_publish = 0;
            if (WaitForSingleObject(ht, 6000u) != WAIT_OBJECT_0) ok = 0;
            CloseHandle(ht);
        }
    } else {
        t29_test_pause_before_publish = 0;
    }
    if (!t29_test_wait_idle(3000u)) ok = 0;
    if (t29_ld64(&t29_alloc_bytes) != 0ull) ok = 0;
    if (t29_ld64(&t29_alloc_bytes) != 0ull) ok = 0;
    if (!t29_joined_clean) ok = 0;
    if (t29_thread_alive) ok = 0;
    if (t29_test_find_ready("cg/t29/two.jpg", NULL)) ok = 0;
    if (b04_t29_prefetch_take_raw("cg/t29/two.jpg", rc.archive, rc.offset,
                                  rc.stored, rc.expanded, rc.compressed,
                                  rc.encrypted, rc.archive_key, rc.name_size,
                                  rc.name_sum, &raw, &raw_len))
        ok = 0;
    if (raw != NULL) { free(raw); raw = NULL; }
    cases++;

    /* 11. Default OFF: no thread, no allocation, no hits. */
    saved_mode = t29_mode;
    t29_mode = 0;
    if (t29_thread_created || t29_alloc_bytes != 0ull) ok = 0;
    if (b04_t29_prefetch_try_take_image(t27_fix_png_rgb, T27_FIX_PNG_RGB_LEN,
                                        &got, &gw, &gh, &gf)) ok = 0;
    if (b04_t29_prefetch_take_raw("cg/t29/one.png", rc.archive, rc.offset,
                                  rc.stored, rc.expanded, rc.compressed,
                                  rc.encrypted, rc.archive_key, rc.name_size,
                                  rc.name_sum, &raw, &raw_len)) ok = 0;
    if (got != NULL) { free(got); got = NULL; ok = 0; }
    if (raw != NULL) { free(raw); raw = NULL; ok = 0; }
    cases++;

    /* Final clean shutdown and report. */
    t29_mode = 1;
    b04_t29_prefetch_cancel("selftest_end");
    b04_t29_prefetch_shutdown();
    if (t29_alloc_bytes != 0ull || !t29_joined_clean) ok = 0;
    cases++;

    fprintf(stderr,
            "T29_PREFETCH_SELFTEST ok=%d cases=%d scan_hints=%llu submitted=%llu "
            "prepared=%llu raw_hits=%llu img_hits=%llu first_img_hits=%llu "
            "useful_jobs=%llu useless_jobs=%llu skipped_full=%llu "
            "skipped_duplicate=%llu skipped_budget=%llu skipped_ready_full=%llu "
            "errors=%llu alloc_fail=%llu take_alloc_fail=%llu cancelled_wait=%llu "
            "cancelled_run=%llu cancelled_ready=%llu wrong_source=%llu "
            "wrong_params=%llu saved_decode_est_us=%llu bg_jobs=%llu "
            "bg_cpu_us=%llu bg_cpu_ok=%llu bg_wall_us=%llu bg_read_us=%llu "
            "bg_decode_us=%llu peak_bytes=%llu live_bytes=%llu "
            "bg_thread_cycles=%llu joined_clean=%d\n",
            ok ? 1 : 0, cases,
            (unsigned long long)t29_ld64(&t29_scan_hints),
            (unsigned long long)t29_ld64(&t29_submitted),
            (unsigned long long)t29_ld64(&t29_prepared),
            (unsigned long long)t29_ld64(&t29_raw_hits),
            (unsigned long long)t29_ld64(&t29_img_hits),
            (unsigned long long)t29_ld64(&t29_first_img_hits),
            (unsigned long long)t29_ld64(&t29_useful_jobs),
            (unsigned long long)t29_ld64(&t29_useless_jobs),
            (unsigned long long)t29_ld64(&t29_skipped_full),
            (unsigned long long)t29_ld64(&t29_skipped_duplicate),
            (unsigned long long)t29_ld64(&t29_skipped_budget),
            (unsigned long long)t29_ld64(&t29_skipped_ready_full),
            (unsigned long long)t29_ld64(&t29_errors),
            (unsigned long long)t29_ld64(&t29_alloc_fail),
            (unsigned long long)t29_ld64(&t29_take_alloc_fail),
            (unsigned long long)t29_ld64(&t29_cancelled_wait),
            (unsigned long long)t29_ld64(&t29_cancelled_run),
            (unsigned long long)t29_ld64(&t29_cancelled_ready),
            (unsigned long long)t29_ld64(&t29_miss_wrong_source),
            (unsigned long long)t29_ld64(&t29_miss_wrong_params),
            (unsigned long long)t29_ld64(&t29_saved_decode_us),
            (unsigned long long)t29_ld64(&t29_bg_jobs),
            (unsigned long long)t29_ld64(&t29_bg_cpu_us),
            (unsigned long long)t29_ld64(&t29_bg_cpu_ok),
            (unsigned long long)t29_ld64(&t29_bg_wall_us),
            (unsigned long long)t29_ld64(&t29_bg_read_us),
            (unsigned long long)t29_ld64(&t29_bg_decode_us),
            (unsigned long long)t29_peak_bytes,
            (unsigned long long)t29_ld64(&t29_alloc_bytes),
            (unsigned long long)t29_ld64(&t29_bg_thread_cycles),
            t29_joined_clean);
    fflush(stderr);

    t29_root_override = saved_override;
    b04_t27_on = saved_t27_on;
    t29_mode = saved_mode;
    return ok;
}
#endif /* !__SWITCH__ */

#endif /* B04_T29_PREFETCH_INC */
