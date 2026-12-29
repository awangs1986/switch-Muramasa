/* PLANB T27 opt-in bounded read-only NPA payload handle cache.
 * Default OFF.  Enabled only by sdmc:/muramasa/b04-t27-npa-handle.txt
 * (Switch) or B04_T27_NPA_HANDLE (Win64).  On Switch each cached FsFile is
 * read with fsFileRead(offset) so there is no shared seek position; each
 * guest thread has its own bounded handle slots.  Cache entries are bound to
 * exact path, length and archive generation.  Any open/read/short-read
 * failure closes that entry and falls back to the original fopen/fseek/fread
 * path, which reopens the source; final return/error behavior is unchanged.
 *
 * Stage p08 adds a zero-amplification whole-entry RAM cache:
 *   - <=16 MiB files are still preloaded whole on first read (one read).
 *   - Large files have NO on-demand chunking: an uncached cold read falls
 *     straight through to the single authoritative fsFileRead/fread.
 *   - A bounded 64 MiB exact-entry RAM cache (T27EntryCache, keyed by
 *     path_hash + offset + len + generation) is populated ONLY by an opt-in
 *     Core 1 background preloader reading
 *     sdmc:/muramasa/b04-t27-preload-list.txt (or B04_T27_PRELOAD_LIST on
 *     Win64), whose lines are 'relpath,offset,len'.
 *   - An opt-in read-capture logger (b04-t27-preload-cap.txt /
 *     B04_T27_PRELOAD_CAP) writes unique (relpath,offset,len) lines to
 *     b04-t27-preload-out.txt (sdmc:/muramasa on Switch). */
#ifndef B04_T27_NPA_CACHE_INC
#define B04_T27_NPA_CACHE_INC

#define T27_NPA_TIDS 64u
#define T27_NPA_SLOTS 8u
#define T27_NPA_PATH_MAX 240u

typedef struct {
    int valid;
    uint32_t generation;
    uint64_t hash;
    uint32_t path_len;
    uint64_t stamp;
    char path[T27_NPA_PATH_MAX];
#ifdef __SWITCH__
    FsFile file;
#else
    FILE *file;
#endif
    uint64_t file_size;
    int file_size_known;
} T27NpaCacheSlot;

static T27NpaCacheSlot t27_npa_slots[T27_NPA_TIDS][T27_NPA_SLOTS];
/* Shared across guest tids (npa_read_at_path runs after the NPA lock); access
 * only through t27_npa_add64 so concurrent stamp increments are race-free. */
static uint64_t t27_npa_stamp;
static int t27_npa_mode = -1;
static int t27_npa_banner;
static int t27_npa_reported;
static int t27_npa_force_fallback;
static volatile uint64_t t27_npa_hits;
static volatile uint64_t t27_npa_misses;
static volatile uint64_t t27_npa_opens;
static volatile uint64_t t27_npa_closes;
static volatile uint64_t t27_npa_fallbacks;
static volatile uint64_t t27_npa_short_reads;
static volatile uint64_t t27_npa_errors;
static volatile uint32_t t27_npa_open_handles;
static volatile uint32_t t27_npa_peak_handles;
#ifdef __SWITCH__
static FsFileSystem t27_npa_sd_fs;
static volatile int t27_npa_sd_state; /* 0 uninit, 1 ready, -1 failed */
#endif

static uint64_t t27_npa_add64(volatile uint64_t *p, uint64_t d);
static uint64_t t27_npa_ld64(const volatile uint64_t *p);
static uint32_t t27_npa_inc32(volatile uint32_t *p);
static uint32_t t27_npa_ld32(const volatile uint32_t *p);
static uint64_t t27_npa_hash(const char *s, uint32_t *len_out);

/* ---- T27-RAM: small-file whole preload + bounded whole-entry preload cache ---- */
#define T27_RAM_SMALL_MAX_FILES 8u
#define T27_RAM_SMALL_MAX_BYTES (16u * 1024u * 1024u) /* 16 MiB */
#define T27_ENTRY_CACHE_MAX_ENTRIES 1024u
#define T27_ENTRY_CACHE_MAX_BYTES (256u * 1024u * 1024u) /* 256 MiB */
#define T27_PRELOAD_SOURCE_GENS 64u
#define T27_PRELOAD_LINE_MAX 512u
#define T27_CAPTURE_MAX_UNIQUE 4096u

typedef struct {
    int valid;
    uint32_t generation;
    uint64_t key_hash;
    uint64_t size;
    unsigned char *data;
    char path[T27_NPA_PATH_MAX];
    uint32_t path_len;
} T27RamSmallFile;

/* Exact-entry cache.  Populated only by the opt-in background preloader.
 * generation == 0 means "preloaded before the first archive generation was
 * observed"; the first source registration binds it to that generation. */
typedef struct {
    int valid;
    uint32_t generation;
    uint64_t path_hash;
    uint64_t offset;
    uint64_t len;
    uint64_t stamp;
    unsigned char *data;
} T27EntryCache;

typedef struct {
    int valid;
    uint64_t key_hash;
    uint32_t generation;
    uint64_t stamp;
} T27PreloadSource;

static int t27_npa_ram_mode = -1;
static int t27_npa_ram_banner;
static int t27_npa_preload_mode = -1;
static int t27_npa_preload_banner;
static int t27_npa_capture_mode = -1;
static int t27_npa_capture_banner;
static volatile int t27_ram_spin;
static uint64_t t27_ram_lru_stamp;
static T27RamSmallFile t27_ram_small[T27_RAM_SMALL_MAX_FILES];
static T27EntryCache t27_entry_cache[T27_ENTRY_CACHE_MAX_ENTRIES];
static T27PreloadSource t27_preload_sources[T27_PRELOAD_SOURCE_GENS];
static uint64_t t27_preload_source_stamp;
static char t27_preload_list_path[T27_NPA_PATH_MAX];
static volatile uint64_t t27_entry_used_bytes;
static volatile uint64_t t27_entry_peak_bytes;
static volatile uint64_t t27_ram_small_hits;
static volatile uint64_t t27_entry_hits;
static volatile uint64_t t27_entry_misses;
static volatile uint64_t t27_entry_stores;
static volatile uint64_t t27_entry_evictions;
static volatile uint64_t t27_entry_drops;
static volatile uint64_t t27_ram_bytes_served;
static volatile uint32_t t27_ram_small_count;

/* Background preloader state. */
static volatile int t27_ram_stop;
static int t27_preload_thread_created;
static volatile int t27_preload_thread_alive;
#ifdef __SWITCH__
static Thread t27_preload_thread;
static u8 t27_preload_stack[0x10000] __attribute__((aligned(0x1000)));
#elif defined(_MSC_VER)
static HANDLE t27_preload_thread;
#endif
static volatile uint64_t t27_preload_lines;
static volatile uint64_t t27_preload_reads;
static volatile uint64_t t27_preload_stored;
static volatile uint64_t t27_preload_skipped;
static volatile uint64_t t27_preload_stale;
static volatile uint64_t t27_preload_io_fail;
#if defined(_MSC_VER) || defined(__SWITCH__)
#ifdef __SWITCH__
static FsFileSystem t27_preload_sd_fs;
static int t27_preload_sd_ready;
static FsFile t27_preload_file;
#else
static FILE *t27_preload_file;
#endif
static int t27_preload_file_valid;
static char t27_preload_file_path[T27_NPA_PATH_MAX];
static uint32_t t27_preload_file_path_len;
#endif

/* Opt-in read-capture logger. */
static volatile int t27_cap_spin;
static FILE *t27_cap_file;
static int t27_cap_output_started;
static uint64_t t27_cap_seen[T27_CAPTURE_MAX_UNIQUE];
static uint32_t t27_cap_seen_count;
static volatile uint64_t t27_cap_unique;
static volatile uint64_t t27_cap_writes;
static volatile uint64_t t27_cap_drops;

#ifdef B04_T27_NPA_RAM_TEST
#if defined(_MSC_VER)
#define T27_RAM_TEST_TLS __declspec(thread)
#else
#define T27_RAM_TEST_TLS _Thread_local
#endif
static T27_RAM_TEST_TLS int t27_ram_test_lock_depth;
static volatile uint64_t t27_ram_test_foreground_io_calls;
static volatile uint64_t t27_ram_test_worker_io_calls;
static volatile uint64_t t27_ram_test_io_under_lock;
static volatile int t27_ram_test_short_fg_left;
static volatile int t27_ram_test_short_worker_left;
static volatile int t27_ram_test_hold_worker;
static volatile int t27_ram_test_worker_in_io;
#endif

#if defined(_MSC_VER) || defined(__SWITCH__) || defined(B04_T27_NPA_RAM_TEST)
static void t27_ram_sleep_ms(unsigned ms)
{
    if (ms == 0u) ms = 1u;
#ifdef __SWITCH__
    svcSleepThread((uint64_t)ms * 1000000ull);
#elif defined(_MSC_VER)
    Sleep(ms);
#else
    (void)ms;
#endif
}
#endif

#ifdef B04_T27_NPA_RAM_TEST
static void t27_ram_test_io_begin(int worker)
{
    if (t27_ram_test_lock_depth != 0) {
        t27_npa_add64(&t27_ram_test_io_under_lock, 1ull);
    }
    if (worker) t27_npa_add64(&t27_ram_test_worker_io_calls, 1ull);
    else t27_npa_add64(&t27_ram_test_foreground_io_calls, 1ull);
    if (worker && t27_ram_test_hold_worker) {
        t27_ram_test_worker_in_io = 1;
        while (t27_ram_test_hold_worker) t27_ram_sleep_ms(1u);
        t27_ram_test_worker_in_io = 0;
    }
}

static size_t t27_ram_test_io_end(size_t got, int worker)
{
    if (worker) {
        if (t27_ram_test_short_worker_left > 0) {
            t27_ram_test_short_worker_left = t27_ram_test_short_worker_left - 1;
            got /= 2u;
        }
    } else if (t27_ram_test_short_fg_left > 0) {
        t27_ram_test_short_fg_left = t27_ram_test_short_fg_left - 1;
        got /= 2u;
    }
    return got;
}
#endif

static void t27_ram_acquire(void)
{
#ifdef _MSC_VER
    while (InterlockedExchange((volatile LONG *)&t27_ram_spin, 1) != 0) {
        SwitchToThread();
    }
#else
    while (__atomic_exchange_n(&t27_ram_spin, 1, __ATOMIC_ACQUIRE) != 0) {
        __asm__ volatile("yield");
    }
#endif
#ifdef B04_T27_NPA_RAM_TEST
    t27_ram_test_lock_depth++;
#endif
}

static void t27_ram_release(void)
{
#ifdef B04_T27_NPA_RAM_TEST
    t27_ram_test_lock_depth--;
#endif
#ifdef _MSC_VER
    InterlockedExchange((volatile LONG *)&t27_ram_spin, 0);
#else
    __atomic_store_n(&t27_ram_spin, 0, __ATOMIC_RELEASE);
#endif
}

static void t27_cap_acquire(void)
{
#ifdef _MSC_VER
    while (InterlockedExchange((volatile LONG *)&t27_cap_spin, 1) != 0) {
        SwitchToThread();
    }
#else
    while (__atomic_exchange_n(&t27_cap_spin, 1, __ATOMIC_ACQUIRE) != 0) {
        __asm__ volatile("yield");
    }
#endif
}

static void t27_cap_release(void)
{
#ifdef _MSC_VER
    InterlockedExchange((volatile LONG *)&t27_cap_spin, 0);
#else
    __atomic_store_n(&t27_cap_spin, 0, __ATOMIC_RELEASE);
#endif
}

#if defined(_MSC_VER) || defined(__SWITCH__)
static int t27_ram_stop_get(void)
{
#ifdef _MSC_VER
    return InterlockedCompareExchange((volatile LONG *)&t27_ram_stop, 0, 0) != 0;
#else
    return __atomic_load_n(&t27_ram_stop, __ATOMIC_ACQUIRE) != 0;
#endif
}
#endif

static void t27_ram_stop_set(int value)
{
#ifdef _MSC_VER
    InterlockedExchange((volatile LONG *)&t27_ram_stop, value ? 1 : 0);
#else
    __atomic_store_n(&t27_ram_stop, value ? 1 : 0, __ATOMIC_RELEASE);
#endif
}

static int t27_npa_ram_enabled(void)
{
    if (t27_npa_ram_mode < 0) {
        int on = 0;
#ifdef __SWITCH__
        FILE *f = fopen("sdmc:/muramasa/b04-t27-npa-ram.txt", "rb");
        if (f != NULL) {
            char buf[16] = {0};
            if (fgets(buf, sizeof(buf), f) != NULL) {
                buf[strcspn(buf, "\r\n \t")] = 0;
                on = buf[0] != 0 && buf[0] != '0' && strcmp(buf, "off") != 0;
            }
            fclose(f);
        }
#else
        const char *v = getenv("B04_T27_NPA_RAM");
        on = v != NULL && v[0] != 0 && v[0] != '0' && strcmp(v, "off") != 0;
#endif
        t27_npa_ram_mode = on ? 1 : 0;
        if (on && !t27_npa_ram_banner) {
            static const char msg[] = "T27_NPA_RAM mode=on small_cap=16MiB entry_cap=256MiB chunking=off";
            fprintf(stderr, "%s\n", msg);
            fflush(stderr);
            b04_sw_evidence(msg);
            t27_npa_ram_banner = 1;
        }
    }
    return t27_npa_ram_mode;
}

static int t27_npa_preload_enabled(void)
{
    if (t27_npa_preload_mode < 0) {
        int on = 0;
        char path[T27_NPA_PATH_MAX];
        path[0] = 0;
#ifdef __SWITCH__
        {
            const char *def = "sdmc:/muramasa/b04-t27-preload-list.txt";
            FILE *f = fopen(def, "rb");
            if (f != NULL) {
                fclose(f);
                on = 1;
                snprintf(path, sizeof(path), "%s", def);
            }
        }
#else
        {
            const char *v = getenv("B04_T27_PRELOAD_LIST");
            if (v != NULL && v[0] != 0 && strcmp(v, "0") != 0 &&
                strcmp(v, "off") != 0) {
                FILE *f = fopen(v, "rb");
                if (f != NULL) {
                    fclose(f);
                    on = 1;
                    snprintf(path, sizeof(path), "%s", v);
                }
            }
        }
#endif
        if (on) {
            snprintf(t27_preload_list_path, sizeof(t27_preload_list_path), "%s", path);
        } else {
            t27_preload_list_path[0] = 0;
        }
        t27_npa_preload_mode = on ? 1 : 0;
        if (on && !t27_npa_preload_banner) {
            static const char msg[] = "T27_NPA_PRELOAD mode=on core=1 whole_entry=1";
            fprintf(stderr, "%s\n", msg);
            fflush(stderr);
            b04_sw_evidence(msg);
            t27_npa_preload_banner = 1;
        }
    }
    return t27_npa_preload_mode;
}

static int t27_npa_capture_enabled(void)
{
    if (t27_npa_capture_mode < 0) {
        int on = 0;
#ifdef __SWITCH__
        FILE *f = fopen("sdmc:/muramasa/b04-t27-preload-cap.txt", "rb");
        if (f != NULL) {
            fclose(f);
            on = 1;
        }
#else
        const char *v = getenv("B04_T27_PRELOAD_CAP");
        on = v != NULL && v[0] != 0 && v[0] != '0' && strcmp(v, "off") != 0;
#endif
        t27_npa_capture_mode = on ? 1 : 0;
        if (on && !t27_npa_capture_banner) {
            static const char msg[] = "T27_PRELOAD_CAPTURE mode=on";
            fprintf(stderr, "%s\n", msg);
            fflush(stderr);
            b04_sw_evidence(msg);
            t27_npa_capture_banner = 1;
        }
    }
    return t27_npa_capture_mode;
}

/* ---- Path canonicalization: runtime paths and list relpaths share one key ---- */
static void t27_path_norm(const char *in, char *out, size_t cap, int lower)
{
    size_t n = 0u;
    const char *p = in;
    if (out == NULL || cap == 0u) return;
    while (p != NULL && p[0] != 0 && n + 1u < cap) {
        char c = p[0];
        if (c == '\\') c = '/';
        if (lower && c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[n++] = c;
        ++p;
    }
    out[n] = 0;
}

static int t27_path_prefix_ci(const char *s, const char *prefix)
{
    while (*prefix != 0) {
        char a = *s;
        char b = *prefix;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
        ++s;
        ++prefix;
    }
    return 1;
}

/* Strip device/root prefixes so "sdmc:/muramasa/system.npa", "./system.npa"
 * and list relpath "system.npa" all canonicalize to "system.npa". */
static const char *t27_path_strip_roots(const char *p)
{
    for (;;) {
        if (p[0] == '.' && p[1] == '/') {
            p += 2;
            continue;
        }
        if (p[0] == '/') {
            ++p;
            continue;
        }
        break;
    }
    if (t27_path_prefix_ci(p, "sdmc:")) {
        p += 5;
        while (*p == '/') ++p;
        if (t27_path_prefix_ci(p, "muramasa/")) p += 9;
    }
#ifndef __SWITCH__
    {
        const char *root = getenv("B04_GAME_ROOT");
        if (root != NULL && root[0] != 0 && strcmp(root, ".") != 0) {
            char rnorm[T27_NPA_PATH_MAX];
            size_t rlen;
            t27_path_norm(root, rnorm, sizeof(rnorm), 1);
            rlen = strlen(rnorm);
            while (rlen > 0u && rnorm[rlen - 1u] == '/') rnorm[--rlen] = 0;
            if (rlen > 0u && t27_path_prefix_ci(p, rnorm) && p[rlen] == '/') {
                p += rlen + 1u;
            }
        }
    }
#endif
    return p;
}

static uint64_t t27_path_key_hash(const char *path)
{
    char norm[T27_NPA_PATH_MAX];
    char low[T27_NPA_PATH_MAX];
    const char *p;
    t27_path_norm(path, norm, sizeof(norm), 1);
    p = t27_path_strip_roots(norm);
    snprintf(low, sizeof(low), "%s", p);
    return t27_npa_hash(low, NULL);
}

static void t27_path_relpath(const char *path, char *out, size_t cap)
{
    char norm[T27_NPA_PATH_MAX];
    const char *p;
    if (cap == 0u) return;
    t27_path_norm(path, norm, sizeof(norm), 0);
    p = norm;
    for (;;) {
        if (p[0] == '.' && p[1] == '/') {
            p += 2;
            continue;
        }
        if (p[0] == '/') {
            ++p;
            continue;
        }
        break;
    }
    if (t27_path_prefix_ci(p, "sdmc:")) {
        p += 5;
        while (*p == '/') ++p;
        if (t27_path_prefix_ci(p, "muramasa/")) p += 9;
    }
#ifndef __SWITCH__
    {
        const char *root = getenv("B04_GAME_ROOT");
        if (root != NULL && root[0] != 0 && strcmp(root, ".") != 0) {
            char rnorm[T27_NPA_PATH_MAX];
            size_t rlen;
            t27_path_norm(root, rnorm, sizeof(rnorm), 0);
            rlen = strlen(rnorm);
            while (rlen > 0u && rnorm[rlen - 1u] == '/') rnorm[--rlen] = 0;
            if (rlen > 0u && t27_path_prefix_ci(p, rnorm) && p[rlen] == '/') {
                p += rlen + 1u;
            }
        }
    }
#endif
    snprintf(out, cap, "%s", p);
}

#if defined(_MSC_VER) || defined(__SWITCH__)
static void t27_preload_resolve_path(const char *relpath, char *out, size_t cap)
{
    char norm[T27_NPA_PATH_MAX];
    t27_path_norm(relpath, norm, sizeof(norm), 0);
#ifdef __SWITCH__
    if (t27_path_prefix_ci(norm, "sdmc:") || norm[0] == '/') {
        snprintf(out, cap, "%s", norm);
    } else {
        snprintf(out, cap, "sdmc:/muramasa/%s", norm);
    }
#else
    if (t27_path_prefix_ci(norm, "sdmc:")) {
        const char *p = norm + 5;
        const char *root = getenv("B04_GAME_ROOT");
        while (*p == '/') ++p;
        if (t27_path_prefix_ci(p, "muramasa/")) p += 9;
        if (root != NULL && root[0] != 0 && strcmp(root, ".") != 0) {
            snprintf(out, cap, "%s/%s", root, p);
        } else {
            snprintf(out, cap, "%s", p);
        }
    } else if (norm[0] == '/' ||
               (norm[0] != 0 && norm[1] == ':')) {
        snprintf(out, cap, "%s", norm);
    } else {
        const char *root = getenv("B04_GAME_ROOT");
        if (root != NULL && root[0] != 0 && strcmp(root, ".") != 0) {
            snprintf(out, cap, "%s/%s", root, norm);
        } else {
            snprintf(out, cap, "%s", norm);
        }
    }
#endif
}
#endif

#ifndef __SWITCH__
static int t27_ram_seek_stream(FILE *f, uint64_t off)
{
#ifdef _MSC_VER
    if (off > 0x7FFFFFFFFFFFFFFFull) return 0;
    return _fseeki64(f, (__int64)off, SEEK_SET) == 0;
#else
    if (off > 0x7FFFFFFFFFFFFFFFull) return 0;
    return fseek(f, (long)off, SEEK_SET) == 0;
#endif
}

static int t27_ram_stream_size(FILE *f, uint64_t *out_size)
{
#ifdef _MSC_VER
    __int64 cur = _ftelli64(f);
    __int64 sz;
    if (_fseeki64(f, 0, SEEK_END) != 0) return 0;
    sz = _ftelli64(f);
    if (cur >= 0) (void)_fseeki64(f, cur, SEEK_SET);
    if (sz < 0) return 0;
    *out_size = (uint64_t)sz;
    return 1;
#else
    long cur = ftell(f);
    long sz;
    if (fseek(f, 0, SEEK_END) != 0) return 0;
    sz = ftell(f);
    if (cur >= 0) (void)fseek(f, cur, SEEK_SET);
    if (sz < 0) return 0;
    *out_size = (uint64_t)sz;
    return 1;
#endif
}
#endif /* !__SWITCH__ */

static int t27_ram_slot_file_size(T27NpaCacheSlot *slot, uint64_t *out_size)
{
    if (slot->file_size_known) {
        *out_size = slot->file_size;
        return 1;
    }
#ifdef __SWITCH__
    {
        s64 sz = 0;
        if (R_FAILED(fsFileGetSize(&slot->file, &sz)) || sz < 0) return 0;
        slot->file_size = (uint64_t)sz;
        slot->file_size_known = 1;
        *out_size = slot->file_size;
        return 1;
    }
#else
    if (t27_ram_stream_size(slot->file, &slot->file_size)) {
        slot->file_size_known = 1;
        *out_size = slot->file_size;
        return 1;
    }
    return 0;
#endif
}

static size_t t27_ram_raw_read(T27NpaCacheSlot *slot, uint64_t off, void *dst, size_t req)
{
    size_t got = 0u;
#ifdef B04_T27_NPA_RAM_TEST
    t27_ram_test_io_begin(0);
#endif
#ifdef __SWITCH__
    {
        u64 got64 = 0ull;
        if (off <= 0x7FFFFFFFFFFFFFFFull &&
            R_SUCCEEDED(fsFileRead(&slot->file, (s64)off, dst, (u64)req, 0u, &got64))) {
            got = (size_t)got64;
        }
    }
#else
    if (t27_ram_seek_stream(slot->file, off)) {
        got = fread(dst, 1, req, slot->file);
    }
#endif
#ifdef B04_T27_NPA_RAM_TEST
    got = t27_ram_test_io_end(got, 0);
#endif
    return got;
}

/* ---- Locked exact-entry cache / source generation helpers ---- */
static uint32_t t27_source_generation_locked(uint64_t key_hash)
{
    unsigned i;
    for (i = 0u; i < T27_PRELOAD_SOURCE_GENS; ++i) {
        if (t27_preload_sources[i].valid &&
            t27_preload_sources[i].key_hash == key_hash) {
            return t27_preload_sources[i].generation;
        }
    }
    return 0u;
}

static void t27_entry_invalidate_key_locked(uint64_t key_hash, uint32_t keep_generation)
{
    unsigned i;
    for (i = 0u; i < T27_ENTRY_CACHE_MAX_ENTRIES; ++i) {
        T27EntryCache *e = &t27_entry_cache[i];
        if (!e->valid || e->path_hash != key_hash) continue;
        if (e->generation == 0u && keep_generation != 0u) {
            e->generation = keep_generation;
            continue;
        }
        if (e->generation != keep_generation) {
            if (e->data != NULL) {
                free(e->data);
                e->data = NULL;
            }
            if (t27_entry_used_bytes >= e->len) {
                t27_npa_add64(&t27_entry_used_bytes, 0ull - e->len);
            } else {
                t27_entry_used_bytes = 0ull;
            }
            e->valid = 0;
            t27_npa_add64(&t27_entry_evictions, 1ull);
        }
    }
}

static void t27_source_register_locked(uint64_t key_hash, uint32_t generation)
{
    unsigned i;
    int found = -1, empty = -1, victim = -1;
    uint64_t best_stamp = ~0ull;
    t27_entry_invalidate_key_locked(key_hash, generation);
    for (i = 0u; i < T27_PRELOAD_SOURCE_GENS; ++i) {
        T27PreloadSource *s = &t27_preload_sources[i];
        if (s->valid && s->key_hash == key_hash) {
            found = (int)i;
            break;
        }
        if (!s->valid && empty < 0) empty = (int)i;
        if (s->valid && s->stamp < best_stamp) {
            best_stamp = s->stamp;
            victim = (int)i;
        }
    }
    if (found < 0) {
        found = empty >= 0 ? empty : victim;
        if (found < 0) return;
        memset(&t27_preload_sources[found], 0, sizeof(t27_preload_sources[found]));
        t27_preload_sources[found].valid = 1;
        t27_preload_sources[found].key_hash = key_hash;
    }
    t27_preload_sources[found].generation = generation;
    t27_preload_sources[found].stamp = ++t27_preload_source_stamp;
}

static void t27_small_invalidate_key_locked(uint64_t key_hash, uint32_t generation)
{
    unsigned i;
    for (i = 0u; i < T27_RAM_SMALL_MAX_FILES; ++i) {
        T27RamSmallFile *sf = &t27_ram_small[i];
        if (sf->valid && sf->key_hash == key_hash &&
            sf->generation != generation) {
            free(sf->data);
            sf->data = NULL;
            sf->valid = 0;
        }
    }
}

static int t27_entry_find_locked(uint64_t key_hash, uint32_t generation,
                                 uint64_t offset, uint64_t len)
{
    unsigned i;
    for (i = 0u; i < T27_ENTRY_CACHE_MAX_ENTRIES; ++i) {
        T27EntryCache *e = &t27_entry_cache[i];
        if (e->valid && e->path_hash == key_hash &&
            e->generation == generation && e->offset == offset &&
            e->len == len) {
            return (int)i;
        }
    }
    return -1;
}

#if defined(_MSC_VER) || defined(__SWITCH__)
static int t27_entry_has_any_locked(uint64_t key_hash, uint64_t offset, uint64_t len)
{
    unsigned i;
    for (i = 0u; i < T27_ENTRY_CACHE_MAX_ENTRIES; ++i) {
        T27EntryCache *e = &t27_entry_cache[i];
        if (e->valid && e->path_hash == key_hash &&
            e->offset == offset && e->len == len) {
            return 1;
        }
    }
    return 0;
}
#endif

/* Takes ownership of data on success (returns 1); caller frees on 0. */
static int t27_entry_store_locked(uint64_t key_hash, uint32_t generation,
                                  uint64_t offset, uint64_t len,
                                  unsigned char *data)
{
    unsigned i;
    int slot = -1;
    if (data == NULL || len == 0ull || len > T27_ENTRY_CACHE_MAX_BYTES) {
        t27_npa_add64(&t27_entry_drops, 1ull);
        return 0;
    }
    if (t27_entry_find_locked(key_hash, generation, offset, len) >= 0) {
        return 0;
    }
    while (t27_entry_used_bytes + len > T27_ENTRY_CACHE_MAX_BYTES) {
        int victim = -1;
        uint64_t best = ~0ull;
        for (i = 0u; i < T27_ENTRY_CACHE_MAX_ENTRIES; ++i) {
            T27EntryCache *e = &t27_entry_cache[i];
            if (e->valid && e->stamp < best) {
                best = e->stamp;
                victim = (int)i;
            }
        }
        if (victim < 0) break;
        {
            T27EntryCache *v = &t27_entry_cache[victim];
            if (v->data != NULL) free(v->data);
            if (t27_entry_used_bytes >= v->len) {
                t27_npa_add64(&t27_entry_used_bytes, 0ull - v->len);
            } else {
                t27_entry_used_bytes = 0ull;
            }
            v->data = NULL;
            v->valid = 0;
            t27_npa_add64(&t27_entry_evictions, 1ull);
        }
    }
    if (t27_entry_used_bytes + len > T27_ENTRY_CACHE_MAX_BYTES) {
        t27_npa_add64(&t27_entry_drops, 1ull);
        return 0;
    }
    for (i = 0u; i < T27_ENTRY_CACHE_MAX_ENTRIES; ++i) {
        if (!t27_entry_cache[i].valid) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        uint64_t best = ~0ull;
        for (i = 0u; i < T27_ENTRY_CACHE_MAX_ENTRIES; ++i) {
            if (t27_entry_cache[i].stamp < best) {
                best = t27_entry_cache[i].stamp;
                slot = (int)i;
            }
        }
        if (slot >= 0) {
            T27EntryCache *v = &t27_entry_cache[slot];
            if (v->data != NULL) free(v->data);
            if (t27_entry_used_bytes >= v->len) {
                t27_npa_add64(&t27_entry_used_bytes, 0ull - v->len);
            } else {
                t27_entry_used_bytes = 0ull;
            }
            v->data = NULL;
            v->valid = 0;
            t27_npa_add64(&t27_entry_evictions, 1ull);
        }
    }
    if (slot < 0) {
        t27_npa_add64(&t27_entry_drops, 1ull);
        return 0;
    }
    {
        T27EntryCache *e = &t27_entry_cache[slot];
        e->valid = 1;
        e->generation = generation;
        e->path_hash = key_hash;
        e->offset = offset;
        e->len = len;
        e->stamp = ++t27_ram_lru_stamp;
        e->data = data;
    }
    t27_npa_add64(&t27_entry_used_bytes, len);
    t27_npa_add64(&t27_entry_stores, 1ull);
    {
        uint64_t used = t27_npa_ld64(&t27_entry_used_bytes);
        if (used > t27_npa_ld64(&t27_entry_peak_bytes)) {
            t27_entry_peak_bytes = used;
        }
    }
    return 1;
}

static int t27_entry_lookup_locked(uint64_t key_hash, uint32_t generation,
                                   uint64_t offset, uint64_t len, void *buf)
{
    int idx = t27_entry_find_locked(key_hash, generation, offset, len);
    if (idx < 0) return 0;
    {
        T27EntryCache *e = &t27_entry_cache[idx];
        if (e->data == NULL || e->len != len) return 0;
        memcpy(buf, e->data, (size_t)len);
        e->stamp = ++t27_ram_lru_stamp;
    }
    return 1;
}

/* ---- Opt-in read-capture logger ---- */
static uint64_t t27_capture_key_hash(const char *rel, uint64_t offset, uint64_t len)
{
    uint64_t h = 1469598103934665603ull;
    uint32_t n = 0u;
    while (rel != NULL && rel[n] != 0) {
        h = (h ^ (uint64_t)(unsigned char)rel[n]) * 1099511628211ull;
        ++n;
    }
    h = (h ^ offset) * 1099511628211ull;
    h = (h ^ len) * 1099511628211ull;
    return h;
}

static void t27_capture_note(const char *path, uint64_t offset, uint64_t len)
{
    char rel[T27_NPA_PATH_MAX];
    char line[T27_NPA_PATH_MAX + 96u];
    uint64_t key;
    int do_write = 0;
    if (!t27_npa_capture_enabled()) return;
    t27_path_relpath(path, rel, sizeof(rel));
    if (rel[0] == 0) return;
    key = t27_capture_key_hash(rel, offset, len);
    t27_ram_acquire();
    {
        uint32_t i;
        int seen = 0;
        for (i = 0u; i < t27_cap_seen_count; ++i) {
            if (t27_cap_seen[i] == key) {
                seen = 1;
                break;
            }
        }
        if (!seen) {
            if (t27_cap_seen_count < T27_CAPTURE_MAX_UNIQUE) {
                t27_cap_seen[t27_cap_seen_count++] = key;
                t27_npa_add64(&t27_cap_unique, 1ull);
                do_write = 1;
            } else {
                t27_npa_add64(&t27_cap_drops, 1ull);
            }
        }
    }
    t27_ram_release();
    if (!do_write) return;
    snprintf(line, sizeof(line), "%s,%llu,%llu\n", rel,
             (unsigned long long)offset, (unsigned long long)len);
    t27_cap_acquire();
    if (t27_cap_file == NULL) {
#ifdef __SWITCH__
        t27_cap_file = fopen("sdmc:/muramasa/b04-t27-preload-out.txt", "wb");
#else
        t27_cap_file = fopen("b04-t27-preload-out.txt", "wb");
#endif
        if (t27_cap_file != NULL) t27_cap_output_started = 1;
    } else if (t27_cap_output_started) {
        fseek(t27_cap_file, 0, SEEK_END);
    }
    if (t27_cap_file != NULL) {
        if (fwrite(line, 1, strlen(line), t27_cap_file) == strlen(line) &&
            fflush(t27_cap_file) == 0) {
            t27_npa_add64(&t27_cap_writes, 1ull);
        }
    }
    t27_cap_release();
}

/* ---- Background whole-entry preloader (opt-in, Core 1) ---- */
#if defined(_MSC_VER) || defined(__SWITCH__)
static void t27_preload_close_payload_file(void)
{
#ifdef __SWITCH__
    if (t27_preload_file_valid) {
        fsFileClose(&t27_preload_file);
        memset(&t27_preload_file, 0, sizeof(t27_preload_file));
    }
#else
    if (t27_preload_file != NULL) {
        fclose(t27_preload_file);
        t27_preload_file = NULL;
    }
#endif
    t27_preload_file_valid = 0;
    t27_preload_file_path[0] = 0;
    t27_preload_file_path_len = 0u;
}

static int t27_preload_open_payload_file(const char *path)
{
    if (t27_preload_file_valid &&
        strlen(path) == (size_t)t27_preload_file_path_len &&
        memcmp(t27_preload_file_path, path, (size_t)t27_preload_file_path_len + 1u) == 0) {
        return 1;
    }
    t27_preload_close_payload_file();
#ifdef __SWITCH__
    if (!t27_preload_sd_ready) {
        Result rc = fsOpenSdCardFileSystem(&t27_preload_sd_fs);
        if (R_FAILED(rc)) return 0;
        t27_preload_sd_ready = 1;
    }
    {
        char fs_path[T27_NPA_PATH_MAX + 2u];
        const char *p = path;
        if (strncmp(p, "sdmc:", 5u) == 0) p += 5;
        if (*p == '/') snprintf(fs_path, sizeof(fs_path), "%s", p);
        else snprintf(fs_path, sizeof(fs_path), "/%s", p);
        if (R_FAILED(fsFsOpenFile(&t27_preload_sd_fs, fs_path,
                                  FsOpenMode_Read, &t27_preload_file))) {
            return 0;
        }
    }
#else
    t27_preload_file = fopen(path, "rb");
    if (t27_preload_file == NULL) return 0;
#endif
    t27_preload_file_valid = 1;
    snprintf(t27_preload_file_path, sizeof(t27_preload_file_path), "%s", path);
    t27_preload_file_path_len = (uint32_t)strlen(t27_preload_file_path);
    return 1;
}

/* Exactly ONE whole-entry fsFileRead / fread for the requested tuple. */
static size_t t27_preload_read_whole(const char *path, uint64_t offset,
                                     void *dst, size_t len)
{
    size_t got = 0u;
    if (!t27_preload_open_payload_file(path)) return 0u;
#ifdef B04_T27_NPA_RAM_TEST
    t27_ram_test_io_begin(1);
#endif
#ifdef __SWITCH__
    {
        u64 got64 = 0ull;
        if (offset <= 0x7FFFFFFFFFFFFFFFull) {
            Result rc = fsFileRead(&t27_preload_file, (s64)offset, dst,
                                   (u64)len, 0u, &got64);
            if (R_SUCCEEDED(rc)) got = (size_t)got64;
        }
    }
#else
    if (t27_ram_seek_stream(t27_preload_file, offset)) {
        got = fread(dst, 1, len, t27_preload_file);
    }
#endif
#ifdef B04_T27_NPA_RAM_TEST
    got = t27_ram_test_io_end(got, 1);
#endif
    return got;
}

static void t27_preload_worker_body(void)
{
    FILE *list = NULL;
    char line[T27_PRELOAD_LINE_MAX];
    list = fopen(t27_preload_list_path, "rb");
    if (list != NULL) {
        while (!t27_ram_stop_get() && fgets(line, sizeof(line), list) != NULL) {
            char *c1, *c2, *e1 = NULL, *e2 = NULL;
            char *rel, *s_off, *s_len;
            uint64_t offset, len, key_hash;
            char open_path[T27_NPA_PATH_MAX];
            uint32_t initial_gen, current_gen;
            unsigned char *tmp;
            size_t got;
            int stored;
            t27_npa_add64(&t27_preload_lines, 1ull);
            {
                size_t n = strlen(line);
                while (n > 0u && (line[n - 1u] == '\n' || line[n - 1u] == '\r' ||
                                  line[n - 1u] == ' ' || line[n - 1u] == '\t')) {
                    line[--n] = 0;
                }
            }
            rel = line;
            while (*rel == ' ' || *rel == '\t') ++rel;
            if (rel[0] == 0 || rel[0] == '#') continue;
            c1 = strchr(rel, ',');
            if (c1 == NULL) continue;
            *c1 = 0;
            s_off = c1 + 1;
            c2 = strchr(s_off, ',');
            if (c2 == NULL) continue;
            *c2 = 0;
            s_len = c2 + 1;
            {
                size_t rn = strlen(rel);
                while (rn > 0u && (rel[rn - 1u] == ' ' || rel[rn - 1u] == '\t')) {
                    rel[--rn] = 0;
                }
            }
            while (*s_off == ' ' || *s_off == '\t') ++s_off;
            while (*s_len == ' ' || *s_len == '\t') ++s_len;
            offset = (uint64_t)strtoull(s_off, &e1, 10);
            len = (uint64_t)strtoull(s_len, &e2, 10);
            if (e1 == s_off || *e1 != 0 || e2 == s_len || *e2 != 0) continue;
            if (rel[0] == 0 || len == 0ull ||
                len > T27_ENTRY_CACHE_MAX_BYTES ||
                len > (uint64_t)(~(size_t)0)) {
                t27_npa_add64(&t27_entry_drops, 1ull);
                continue;
            }
            t27_preload_resolve_path(rel, open_path, sizeof(open_path));
            key_hash = t27_path_key_hash(rel);
            initial_gen = 0u;
            t27_ram_acquire();
            initial_gen = t27_source_generation_locked(key_hash);
            if (t27_entry_has_any_locked(key_hash, offset, len)) {
                t27_ram_release();
                t27_npa_add64(&t27_preload_skipped, 1ull);
                continue;
            }
            t27_ram_release();
            tmp = (unsigned char *)malloc((size_t)len);
            if (tmp == NULL) {
                t27_npa_add64(&t27_preload_io_fail, 1ull);
                continue;
            }
            got = t27_preload_read_whole(open_path, offset, tmp, (size_t)len);
            t27_npa_add64(&t27_preload_reads, 1ull);
            if (got != (size_t)len) {
                free(tmp);
                t27_npa_add64(&t27_preload_io_fail, 1ull);
                continue;
            }
            if (t27_ram_stop_get()) {
                free(tmp);
                break;
            }
            t27_ram_acquire();
            current_gen = t27_source_generation_locked(key_hash);
            if (initial_gen != 0u && current_gen != initial_gen) {
                stored = 0;
                t27_npa_add64(&t27_preload_stale, 1ull);
            } else {
                stored = t27_entry_store_locked(key_hash, current_gen,
                                                offset, len, tmp);
            }
            t27_ram_release();
            if (stored) {
                tmp = NULL;
#ifdef B04_S8_INTEGRATED
                s8_note(open_path, key_hash);
#endif
                t27_npa_add64(&t27_preload_stored, 1ull);
            } else {
                free(tmp);
            }
            t27_ram_sleep_ms(1u);
        }
        fclose(list);
    }
#ifdef B04_S8_INTEGRATED
    s8_stage();
#endif
    t27_preload_close_payload_file();
#ifdef __SWITCH__
    if (t27_preload_sd_ready) {
        fsFsClose(&t27_preload_sd_fs);
        t27_preload_sd_ready = 0;
    }
#endif
    t27_ram_acquire();
    t27_preload_thread_alive = 0;
    t27_ram_release();
}

#ifdef __SWITCH__
static void t27_preload_worker_entry(void *arg)
{
    (void)arg;
    t27_preload_worker_body();
}
#else
static DWORD WINAPI t27_preload_worker_entry(LPVOID arg)
{
    (void)arg;
    t27_preload_worker_body();
    return 0u;
}
#endif

static int t27_preload_ensure_worker_locked(void)
{
    if (t27_preload_thread_created) return 1;
    if (t27_ram_stop_get()) return 0;
#ifdef __SWITCH__
    {
        Result rc = threadCreate(&t27_preload_thread, t27_preload_worker_entry, NULL,
                                 t27_preload_stack, sizeof(t27_preload_stack), 0x3B, 1);
        if (R_FAILED(rc)) return 0;
        t27_preload_thread_created = 1;
        t27_preload_thread_alive = 1;
        rc = threadStart(&t27_preload_thread);
        if (R_FAILED(rc)) {
            threadClose(&t27_preload_thread);
            t27_preload_thread_created = 0;
            t27_preload_thread_alive = 0;
            return 0;
        }
        return 1;
    }
#else
    {
        DWORD tid = 0u;
        HANDLE h = CreateThread(NULL, 128u * 1024u, t27_preload_worker_entry,
                                NULL, CREATE_SUSPENDED, &tid);
        if (h == NULL) return 0;
        SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);
        t27_preload_thread = h;
        t27_preload_thread_created = 1;
        t27_preload_thread_alive = 1;
        if (ResumeThread(h) == (DWORD)-1) {
            CloseHandle(h);
            t27_preload_thread = NULL;
            t27_preload_thread_created = 0;
            t27_preload_thread_alive = 0;
            return 0;
        }
        return 1;
    }
#endif
}
#else
static int t27_preload_ensure_worker_locked(void)
{
    return 0;
}
#endif

static int t27_preload_ensure_started(void)
{
    int ok = 0;
    if (!t27_npa_ram_enabled() || !t27_npa_preload_enabled()) return 0;
    t27_ram_acquire();
    ok = t27_preload_ensure_worker_locked();
    t27_ram_release();
    return ok;
}

static int t27_ram_try_read(T27NpaCacheSlot *slot, const char *path, uint32_t plen,
                            uint64_t hash, uint32_t generation, uint64_t offset,
                            void *buf, size_t len)
{
    unsigned i;
    uint64_t key_hash;
    (void)hash;
    if (!t27_npa_ram_enabled() || len == 0u ||
        len > (size_t)T27_ENTRY_CACHE_MAX_BYTES) {
        return 0;
    }
    t27_preload_ensure_started();
    key_hash = t27_path_key_hash(path);
    t27_capture_note(path, offset, (uint64_t)len);

    /* Register the current archive generation: binds unbound preloaded
     * entries for this path and drops entries from older generations. */
    t27_ram_acquire();
    t27_small_invalidate_key_locked(key_hash, generation);
    t27_source_register_locked(key_hash, generation);
    t27_ram_release();

    /* 1. Fast path: small-file whole RAM preload table. */
    t27_ram_acquire();
    for (i = 0u; i < T27_RAM_SMALL_MAX_FILES; ++i) {
        T27RamSmallFile *sf = &t27_ram_small[i];
        if (sf->valid && sf->key_hash == key_hash &&
            sf->generation == generation) {
            if (offset <= sf->size && (uint64_t)len <= sf->size - offset) {
                memcpy(buf, sf->data + offset, len);
                t27_ram_release();
                t27_npa_add64(&t27_ram_small_hits, 1ull);
                t27_npa_add64(&t27_ram_bytes_served, (uint64_t)len);
                return 1;
            }
            t27_ram_release();
            return 0; /* Out-of-bounds: authoritative path handles it */
        }
    }
    t27_ram_release();

    /* 2. <=16 MiB file: one-shot whole-file preload into RAM. */
    {
        uint64_t fsz = 0ull;
        if (t27_ram_slot_file_size(slot, &fsz) &&
            fsz > 0ull && fsz <= T27_RAM_SMALL_MAX_BYTES) {
            unsigned char *whole;
            int stored = 0;
            if (offset > fsz || (uint64_t)len > fsz - offset) return 0;
            whole = (unsigned char *)malloc((size_t)fsz);
            if (whole == NULL) return 0;
            if (t27_ram_raw_read(slot, 0ull, whole, (size_t)fsz) != (size_t)fsz) {
                free(whole);
                return 0; /* Let authoritative path return short-read/error */
            }
            t27_ram_acquire();
            if (t27_source_generation_locked(key_hash) == generation) {
                for (i = 0u; i < T27_RAM_SMALL_MAX_FILES; ++i) {
                    if (!t27_ram_small[i].valid) {
                        T27RamSmallFile *sf = &t27_ram_small[i];
                        sf->path_len = plen;
                        if (plen >= T27_NPA_PATH_MAX) plen = T27_NPA_PATH_MAX - 1u;
                        memcpy(sf->path, path, plen);
                        sf->path[plen] = 0;
                        sf->key_hash = key_hash;
                        sf->generation = generation;
                        sf->size = fsz;
                        sf->data = whole;
                        sf->valid = 1;
                        t27_npa_inc32(&t27_ram_small_count);
                        stored = 1;
                        break;
                    }
                }
            }
            t27_ram_release();
            memcpy(buf, whole + offset, len);
            if (!stored) free(whole);
            t27_npa_add64(&t27_ram_small_hits, 1ull);
            t27_npa_add64(&t27_ram_bytes_served, (uint64_t)len);
            return 1;
        }
    }

    /* 3. Large file: exact-entry cache lookup ONLY (populated by preloader).
     * A miss returns 0 so the caller performs ONE authoritative read; there is
     * deliberately no on-demand chunk fetch or read-ahead. */
    {
        int hit;
        t27_ram_acquire();
        hit = t27_entry_lookup_locked(key_hash, generation, offset,
                                      (uint64_t)len, buf);
        t27_ram_release();
        if (hit) {
            t27_npa_add64(&t27_entry_hits, 1ull);
            t27_npa_add64(&t27_ram_bytes_served, (uint64_t)len);
            return 1;
        }
        t27_npa_add64(&t27_entry_misses, 1ull);
    }
    return 0;
}

/* Zero-amplification repair for an exact large-file entry that was absent from
 * the opt-in preload list (or whose preload had not completed yet): after the
 * caller's single authoritative read succeeds, keep a bounded copy of exactly
 * the bytes already returned so a repeated read of the same tuple is served
 * from RAM.  No extra I/O is issued, small-file handling is untouched, and the
 * copy is skipped when the bounded entry cache has no free budget left. */
static void t27_ram_store_authoritative(T27NpaCacheSlot *slot, const char *path,
                                        uint32_t generation, uint64_t offset,
                                        const void *buf, size_t len)
{
    uint64_t fsz = 0ull;
    uint64_t key_hash;
    unsigned char *copy;
    int stored;
    if (!t27_npa_ram_enabled() || slot == NULL || path == NULL || buf == NULL ||
        len == 0u || len > (size_t)T27_ENTRY_CACHE_MAX_BYTES) {
        return;
    }
    if (!t27_ram_slot_file_size(slot, &fsz) ||
        fsz <= (uint64_t)T27_RAM_SMALL_MAX_BYTES) {
        return;
    }
    key_hash = t27_path_key_hash(path);
    t27_ram_acquire();
    if (t27_entry_find_locked(key_hash, generation, offset,
                              (uint64_t)len) >= 0 ||
        t27_npa_ld64(&t27_entry_used_bytes) + (uint64_t)len >
            (uint64_t)T27_ENTRY_CACHE_MAX_BYTES) {
        t27_ram_release();
        return;
    }
    t27_ram_release();
    copy = (unsigned char *)malloc(len);
    if (copy == NULL) return;
    memcpy(copy, buf, len);
    t27_ram_acquire();
    if (t27_source_generation_locked(key_hash) != generation) {
        t27_ram_release();
        free(copy);
        return;
    }
    stored = t27_entry_store_locked(key_hash, generation, offset,
                                    (uint64_t)len, copy);
    t27_ram_release();
    if (!stored) free(copy);
}

static void t27_ram_close_all(void)
{
    unsigned i;
    int has_thread;
    t27_ram_acquire();
    t27_ram_stop_set(1);
    has_thread = t27_preload_thread_created;
    t27_ram_release();

#if defined(_MSC_VER) || defined(__SWITCH__)
    if (has_thread) {
#ifdef __SWITCH__
        (void)threadWaitForExit(&t27_preload_thread);
        threadClose(&t27_preload_thread);
#else
        if (t27_preload_thread != NULL) {
            (void)WaitForSingleObject(t27_preload_thread, INFINITE);
            CloseHandle(t27_preload_thread);
            t27_preload_thread = NULL;
        }
#endif
    }
    if (t27_preload_file_valid) {
        t27_preload_close_payload_file();
    }
#else
    (void)has_thread;
#endif

#ifdef B04_S8_INTEGRATED
    s8_seal();
#endif
    t27_cap_acquire();
    if (t27_cap_file != NULL) {
        fclose(t27_cap_file);
        t27_cap_file = NULL;
    }
    t27_cap_output_started = 0;
    t27_cap_release();

    t27_ram_acquire();
    t27_preload_thread_created = 0;
    t27_preload_thread_alive = 0;
    for (i = 0u; i < T27_RAM_SMALL_MAX_FILES; ++i) {
        if (t27_ram_small[i].data != NULL) {
            free(t27_ram_small[i].data);
            t27_ram_small[i].data = NULL;
        }
        t27_ram_small[i].valid = 0;
    }
    for (i = 0u; i < T27_ENTRY_CACHE_MAX_ENTRIES; ++i) {
        if (t27_entry_cache[i].data != NULL) {
            free(t27_entry_cache[i].data);
            t27_entry_cache[i].data = NULL;
        }
        t27_entry_cache[i].valid = 0;
    }
    for (i = 0u; i < T27_PRELOAD_SOURCE_GENS; ++i) {
        t27_preload_sources[i].valid = 0;
    }
    t27_preload_source_stamp = 0ull;
    t27_ram_lru_stamp = 0ull;
    t27_entry_used_bytes = 0ull;
    t27_ram_small_count = 0u;
    t27_cap_seen_count = 0u;
    t27_ram_stop_set(0);
    t27_ram_release();
}

static uint64_t t27_npa_hash(const char *s, uint32_t *len_out)
{
    uint64_t h = 1469598103934665603ull;
    uint32_t n = 0u;
    while (s != NULL && s[n] != 0) {
        h = (h ^ (uint64_t)(unsigned char)s[n]) * 1099511628211ull;
        ++n;
    }
    if (len_out != NULL) *len_out = n;
    return h;
}

static uint64_t t27_npa_add64(volatile uint64_t *p, uint64_t v)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedExchangeAdd64((volatile LONG64 *)p, (LONG64)v);
#else
    return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static uint64_t t27_npa_ld64(const volatile uint64_t *p)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64 *)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

static uint32_t t27_npa_inc32(volatile uint32_t *p)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedIncrement((volatile LONG *)p);
#else
    return __atomic_add_fetch(p, 1u, __ATOMIC_RELAXED);
#endif
}

static uint32_t t27_npa_dec32(volatile uint32_t *p)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedDecrement((volatile LONG *)p);
#else
    return __atomic_sub_fetch(p, 1u, __ATOMIC_RELAXED);
#endif
}

static uint32_t t27_npa_ld32(const volatile uint32_t *p)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedCompareExchange((volatile LONG *)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

static void t27_npa_bump_peak(void)
{
    uint32_t cur = t27_npa_inc32(&t27_npa_open_handles);
    for (;;) {
        uint32_t peak = t27_npa_ld32(&t27_npa_peak_handles);
        if (cur <= peak) break;
#ifdef _MSC_VER
        if (InterlockedCompareExchange((volatile LONG *)&t27_npa_peak_handles,
                                       (LONG)cur, (LONG)peak) == (LONG)peak) break;
#else
        if (__atomic_compare_exchange_n(&t27_npa_peak_handles, &peak, cur, 0,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) break;
#endif
    }
}

static void t27_npa_close_slot(T27NpaCacheSlot *s)
{
    if (!s->valid) return;
#ifdef __SWITCH__
    fsFileClose(&s->file);
#else
    if (s->file != NULL) fclose(s->file);
#endif
    s->valid = 0;
#ifdef __SWITCH__
    memset(&s->file, 0, sizeof(s->file));
#else
    s->file = NULL;
#endif
    s->file_size = 0ull;
    s->file_size_known = 0;
    t27_npa_add64(&t27_npa_closes, 1ull);
    t27_npa_dec32(&t27_npa_open_handles);
}

int b04_t27_npa_cache_enabled(void)
{
    if (t27_npa_mode < 0) {
        int on = 0;
#ifdef __SWITCH__
        FILE *f = fopen("sdmc:/muramasa/b04-t27-npa-handle.txt", "rb");
        if (f != NULL) {
            char buf[16] = {0};
            if (fgets(buf, sizeof(buf), f) != NULL) {
                buf[strcspn(buf, "\r\n \t")] = 0;
                on = buf[0] != 0 && buf[0] != '0' && strcmp(buf, "off") != 0;
            }
            fclose(f);
        }
#else
        const char *v = getenv("B04_T27_NPA_HANDLE");
        on = v != NULL && v[0] != 0 && v[0] != '0' && strcmp(v, "off") != 0;
#endif
        t27_npa_mode = on ? 1 : 0;
        if (on && !t27_npa_banner) {
            static const char msg[] = "T27_NPA_CACHE mode=native";
            fprintf(stderr, "%s\n", msg);
            fflush(stderr);
            b04_sw_evidence(msg);
            t27_npa_banner = 1;
        }
    }
    return t27_npa_mode;
}

void b04_t27_npa_cache_init(void)
{
    if (!b04_t27_npa_cache_enabled()) return;
#ifdef __SWITCH__
    if (t27_npa_sd_state == 0) {
        Result rc = fsOpenSdCardFileSystem(&t27_npa_sd_fs);
        if (R_SUCCEEDED(rc)) {
            t27_npa_sd_state = 1;
        } else {
            t27_npa_sd_state = -1;
            b04_sw_evidence("T27_NPA_CACHE sd_open_failed");
        }
    }
#endif
    (void)t27_preload_ensure_started();
}

static int t27_npa_is_fallback_result(int ok)
{
    return ok ? 1 : 0;
}

static int t27_npa_orig_fallback(const char *path, uint64_t offset,
                                 void *buf, size_t len)
{
    t27_npa_add64(&t27_npa_fallbacks, 1ull);
    return t27_npa_is_fallback_result(b04_t27_npa_orig_read(path, offset, buf, len));
}

static int t27_npa_read_tid(const char *path, uint64_t offset, void *buf,
                            size_t len, uint32_t generation, int tid)
{
    T27NpaCacheSlot *slot = NULL;
    uint64_t h = 0ull;
    uint32_t plen = 0u;
    int i, victim;
    if (!b04_t27_npa_cache_enabled()) {
        return b04_t27_npa_orig_read(path, offset, buf, len);
    }
    if (t27_npa_force_fallback) {
        t27_npa_force_fallback = 0;
        return t27_npa_orig_fallback(path, offset, buf, len);
    }
    if (path == NULL || len == 0u || len > 0xFFFFFFFFull || tid < 0 ||
        (unsigned)tid >= T27_NPA_TIDS) {
        t27_npa_add64(&t27_npa_errors, 1ull);
        return t27_npa_orig_fallback(path, offset, buf, len);
    }
    h = t27_npa_hash(path, &plen);
    if (plen == 0u || plen >= T27_NPA_PATH_MAX) {
        t27_npa_add64(&t27_npa_errors, 1ull);
        return t27_npa_orig_fallback(path, offset, buf, len);
    }
    /* Existing matching source+generation entry. */
    for (i = 0; i < (int)T27_NPA_SLOTS; ++i) {
        T27NpaCacheSlot *s = &t27_npa_slots[tid][i];
        if (!s->valid) continue;
        if (s->generation == generation && s->hash == h && s->path_len == plen &&
            memcmp(s->path, path, plen + 1u) == 0) {
            slot = s;
            break;
        }
    }
    if (slot == NULL) {
        /* Reuse an empty slot, else an entry for the same path with another
         * generation (reload), else evict the oldest entry in this thread. */
        victim = -1;
        for (i = 0; i < (int)T27_NPA_SLOTS; ++i) {
            T27NpaCacheSlot *s = &t27_npa_slots[tid][i];
            if (!s->valid) { victim = i; break; }
            if (s->path_len == plen && memcmp(s->path, path, plen + 1u) == 0) {
                victim = i;
                break;
            }
        }
        if (victim < 0) {
            uint64_t best = ~0ull;
            victim = 0;
            for (i = 0; i < (int)T27_NPA_SLOTS; ++i) {
                if (t27_npa_slots[tid][i].stamp < best) {
                    best = t27_npa_slots[tid][i].stamp;
                    victim = i;
                }
            }
        }
        slot = &t27_npa_slots[tid][victim];
        t27_npa_close_slot(slot);
#ifdef __SWITCH__
        if (t27_npa_sd_state != 1) {
            b04_t27_npa_cache_init();
            if (t27_npa_sd_state != 1) {
                t27_npa_add64(&t27_npa_errors, 1ull);
                return t27_npa_orig_fallback(path, offset, buf, len);
            }
        }
        {
            char fs_path[T27_NPA_PATH_MAX + 2u];
            const char *p = path;
            if (strncmp(p, "sdmc:", 5u) == 0) p += 5;
            if (*p == '/') snprintf(fs_path, sizeof(fs_path), "%s", p);
            else snprintf(fs_path, sizeof(fs_path), "/%s", p);
            if (fsFsOpenFile(&t27_npa_sd_fs, fs_path, FsOpenMode_Read, &slot->file) != 0) {
                t27_npa_add64(&t27_npa_errors, 1ull);
                return t27_npa_orig_fallback(path, offset, buf, len);
            }
        }
#else
        slot->file = fopen(path, "rb");
        if (slot->file == NULL) {
            t27_npa_add64(&t27_npa_errors, 1ull);
            return t27_npa_orig_fallback(path, offset, buf, len);
        }
#endif
        memcpy(slot->path, path, plen + 1u);
        slot->path_len = plen;
        slot->generation = generation;
        slot->hash = h;
        slot->stamp = t27_npa_add64(&t27_npa_stamp, 1ull) + 1ull;
        slot->file_size = 0ull;
        slot->file_size_known = 0;
        slot->valid = 1;
        t27_npa_add64(&t27_npa_opens, 1ull);
        t27_npa_bump_peak();
        t27_npa_add64(&t27_npa_misses, 1ull);
        /* Continue below with the newly opened handle. */
    } else {
        slot->stamp = t27_npa_add64(&t27_npa_stamp, 1ull) + 1ull;
        t27_npa_add64(&t27_npa_hits, 1ull);
    }
    {
        int ok = 0;
        if (t27_ram_try_read(slot, path, plen, h, generation, offset, buf, len)) {
            return 1;
        }
#ifdef __SWITCH__
        u64 got = 0ull;
        Result rc;
        if (offset > 0x7FFFFFFFFFFFFFFFull || len > 0x7FFFFFFFFFFFFFFFull) {
            t27_npa_close_slot(slot);
            t27_npa_add64(&t27_npa_errors, 1ull);
            return t27_npa_orig_fallback(path, offset, buf, len);
        }
#ifdef B04_T27_NPA_RAM_TEST
        t27_ram_test_io_begin(0);
#endif
        rc = fsFileRead(&slot->file, (s64)offset, buf, (u64)len, 0u, &got);
#ifdef B04_T27_NPA_RAM_TEST
        got = (u64)t27_ram_test_io_end((size_t)got, 0);
#endif
        if (R_SUCCEEDED(rc) && got == (u64)len) {
            ok = 1;
        } else {
            if (R_SUCCEEDED(rc) && got != (u64)len) {
                t27_npa_add64(&t27_npa_short_reads, 1ull);
            } else {
                t27_npa_add64(&t27_npa_errors, 1ull);
            }
        }
#else
        {
            int seek_ok;
            size_t got_sz;
#ifdef B04_T27_NPA_RAM_TEST
            t27_ram_test_io_begin(0);
#endif
            seek_ok = t27_ram_seek_stream(slot->file, offset);
            got_sz = seek_ok ? fread(buf, 1, len, slot->file) : 0u;
#ifdef B04_T27_NPA_RAM_TEST
            got_sz = t27_ram_test_io_end(got_sz, 0);
#endif
            if (seek_ok && got_sz == len) {
                ok = 1;
            } else if (ferror(slot->file)) {
                t27_npa_add64(&t27_npa_errors, 1ull);
            } else {
                t27_npa_add64(&t27_npa_short_reads, 1ull);
            }
        }
#endif
        if (ok) {
            t27_ram_store_authoritative(slot, path, generation, offset,
                                        buf, len);
            return 1;
        }
        /* Any failure: drop the cached handle and use the original reopen
         * path once; its return/error behavior is authoritative. */
        t27_npa_close_slot(slot);
        return t27_npa_orig_fallback(path, offset, buf, len);
    }
}

int b04_t27_npa_cached_read(const char *path, uint64_t offset, void *buf,
                            size_t len, uint32_t generation)
{
    return t27_npa_read_tid(path, offset, buf, len, generation, (int)b04_thread_id);
}

void b04_t27_npa_cache_close_all(void)
{
    unsigned t, i;
    for (t = 0u; t < T27_NPA_TIDS; ++t) {
        for (i = 0u; i < T27_NPA_SLOTS; ++i) {
            t27_npa_close_slot(&t27_npa_slots[t][i]);
        }
    }
    t27_ram_close_all();
#ifdef __SWITCH__
    if (t27_npa_sd_state == 1) {
        fsFsClose(&t27_npa_sd_fs);
        t27_npa_sd_state = 0;
    }
#endif
}

void b04_t27_npa_cache_report(void)
{
    char line[640];
    if (t27_npa_reported || !b04_t27_npa_cache_enabled()) return;
    t27_npa_reported = 1;
    snprintf(line, sizeof(line),
             "T27_NPA_CACHE_REPORT hits=%llu misses=%llu opens=%llu closes=%llu "
             "fallbacks=%llu short_reads=%llu errors=%llu peak_handles=%u open_now=%u",
             (unsigned long long)t27_npa_ld64(&t27_npa_hits),
             (unsigned long long)t27_npa_ld64(&t27_npa_misses),
             (unsigned long long)t27_npa_ld64(&t27_npa_opens),
             (unsigned long long)t27_npa_ld64(&t27_npa_closes),
             (unsigned long long)t27_npa_ld64(&t27_npa_fallbacks),
             (unsigned long long)t27_npa_ld64(&t27_npa_short_reads),
             (unsigned long long)t27_npa_ld64(&t27_npa_errors),
             (unsigned)t27_npa_ld32(&t27_npa_peak_handles),
             (unsigned)t27_npa_ld32(&t27_npa_open_handles));
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
    if (t27_npa_ram_enabled()) {
        snprintf(line, sizeof(line),
                 "T27_NPA_RAM_REPORT small_files=%u small_hits=%llu "
                 "entry_used=%llu entry_peak=%llu entry_hits=%llu entry_misses=%llu "
                 "entry_stores=%llu entry_evictions=%llu entry_drops=%llu "
                 "bytes_ram=%llu preload_lines=%llu preload_reads=%llu "
                 "preload_stored=%llu preload_skipped=%llu preload_stale=%llu "
                 "preload_io_fail=%llu preload_thread=%d cap_unique=%llu cap_writes=%llu",
                 (unsigned)t27_npa_ld32(&t27_ram_small_count),
                 (unsigned long long)t27_npa_ld64(&t27_ram_small_hits),
                 (unsigned long long)t27_npa_ld64(&t27_entry_used_bytes),
                 (unsigned long long)t27_npa_ld64(&t27_entry_peak_bytes),
                 (unsigned long long)t27_npa_ld64(&t27_entry_hits),
                 (unsigned long long)t27_npa_ld64(&t27_entry_misses),
                 (unsigned long long)t27_npa_ld64(&t27_entry_stores),
                 (unsigned long long)t27_npa_ld64(&t27_entry_evictions),
                 (unsigned long long)t27_npa_ld64(&t27_entry_drops),
                 (unsigned long long)t27_npa_ld64(&t27_ram_bytes_served),
                 (unsigned long long)t27_npa_ld64(&t27_preload_lines),
                 (unsigned long long)t27_npa_ld64(&t27_preload_reads),
                 (unsigned long long)t27_npa_ld64(&t27_preload_stored),
                 (unsigned long long)t27_npa_ld64(&t27_preload_skipped),
                 (unsigned long long)t27_npa_ld64(&t27_preload_stale),
                 (unsigned long long)t27_npa_ld64(&t27_preload_io_fail),
                 t27_preload_thread_created,
                 (unsigned long long)t27_npa_ld64(&t27_cap_unique),
                 (unsigned long long)t27_npa_ld64(&t27_cap_writes));
        fprintf(stderr, "%s\n", line);
        fflush(stderr);
        b04_sw_evidence(line);
    }
}

#if defined(B04_T27_NPA_RAM_TEST)
int b04_t27_npa_cache_selftest(const char *scratch_dir)
{
    (void)scratch_dir;
    return 0;
}
#elif defined(_MSC_VER)
/* ---------- Win64 targeted selftest for the handle-cache semantics ---------- */
typedef struct {
    const char *path;
    uint32_t generation;
    int tid;
    int fails;
    int loops;
    unsigned mul, add;
    uint64_t tick_us;
} T27NpaTestThread;

static DWORD WINAPI t27_npa_selftest_worker(LPVOID pv)
{
    T27NpaTestThread *a = (T27NpaTestThread *)pv;
    unsigned char buf[128];
    int i, j;
    a->fails = 0;
    a->tick_us = 0;
    for (i = 0; i < a->loops; ++i) {
        uint64_t off = (uint64_t)((i % 17) * 64);
        if (!t27_npa_read_tid(a->path, off, buf, sizeof(buf), a->generation, a->tid)) {
            ++a->fails;
            continue;
        }
        for (j = 0; j < (int)sizeof(buf); ++j) {
            unsigned char want = (unsigned char)(((off + (uint64_t)j) * a->mul + a->add) & 255u);
            if (buf[j] != want) { ++a->fails; break; }
        }
        ++a->tick_us;
    }
    return 0;
}

int b04_t27_npa_cache_selftest(const char *scratch_dir)
{
    char pa[400], pb[400];
    FILE *f;
    unsigned char data[4096], buf[512], expect[512];
    int i, ok = 1, saved_mode = t27_npa_mode;
    clock_t t0, t1;
    uint64_t cold_clk, warm_clk;
    if (scratch_dir == NULL || scratch_dir[0] == 0) return 0;
    snprintf(pa, sizeof(pa), "%s\\npa-a.bin", scratch_dir);
    snprintf(pb, sizeof(pb), "%s\\npa-b.bin", scratch_dir);
    for (i = 0; i < 4096; ++i) data[i] = (unsigned char)((i * 37 + 11) & 255);
    f = fopen(pa, "wb");
    if (f == NULL) return 0;
    if (fwrite(data, 1, sizeof(data), f) != sizeof(data)) { fclose(f); return 0; }
    fclose(f);
    for (i = 0; i < 4096; ++i) data[i] = (unsigned char)((i * 53 + 7) & 255);
    f = fopen(pb, "wb");
    if (f == NULL) return 0;
    if (fwrite(data, 1, sizeof(data), f) != sizeof(data)) { fclose(f); return 0; }
    fclose(f);
    t27_npa_mode = 1;
    b04_t27_npa_cache_close_all();
    t27_npa_hits = t27_npa_misses = t27_npa_opens = t27_npa_closes = 0ull;
    t27_npa_fallbacks = t27_npa_short_reads = t27_npa_errors = 0ull;
    /* Rebuild original A for the byte checks. */
    f = fopen(pa, "wb");
    for (i = 0; i < 4096; ++i) data[i] = (unsigned char)((i * 37 + 11) & 255);
    if (f == NULL || fwrite(data, 1, sizeof(data), f) != sizeof(data)) { if (f) fclose(f); return 0; }
    fclose(f);
    t0 = clock();
    if (!t27_npa_read_tid(pa, 0, buf, 256, 1, 1)) ok = 0;
    t1 = clock(); cold_clk = t1 - t0;
    for (i = 0; i < 256; ++i) if (buf[i] != (unsigned char)((i * 37 + 11) & 255)) ok = 0;
    if (t27_npa_opens != 1ull || t27_npa_hits != 0ull) ok = 0;
    t0 = clock();
    if (!t27_npa_read_tid(pa, 0, buf, 256, 1, 1)) ok = 0;
    t1 = clock(); warm_clk = t1 - t0;
    if (t27_npa_hits != 1ull || t27_npa_opens != 1ull) ok = 0;
    for (i = 0; i < 256; ++i) if (buf[i] != (unsigned char)((i * 37 + 11) & 255)) ok = 0;
    if (!t27_npa_read_tid(pa, 100, buf, 300, 1, 1)) ok = 0;
    for (i = 0; i < 300; ++i) if (buf[i] != (unsigned char)(((i + 100) * 37 + 11) & 255)) ok = 0;
    if (!t27_npa_read_tid(pa, 3000, buf, 400, 1, 1)) ok = 0;
    for (i = 0; i < 400; ++i) if (buf[i] != (unsigned char)(((i + 3000) * 37 + 11) & 255)) ok = 0;
    /* Wrong source path must not reuse A's bytes. */
    if (!t27_npa_read_tid(pb, 100, buf, 300, 1, 1)) ok = 0;
    for (i = 0; i < 300; ++i) if (buf[i] != (unsigned char)(((i + 100) * 53 + 7) & 255)) ok = 0;
    /* Short read fails and falls back to original, which also rejects it. */
    memset(buf, 0xA5, sizeof(buf));
    if (t27_npa_read_tid(pa, 4000, buf, 200, 1, 1)) ok = 0;
    if (t27_npa_fallbacks == 0ull) ok = 0;
    /* After failure fallback a new read reopens and succeeds. */
    if (!t27_npa_read_tid(pa, 128, buf, 128, 1, 1)) ok = 0;
    for (i = 0; i < 128; ++i) if (buf[i] != (unsigned char)(((i + 128) * 37 + 11) & 255)) ok = 0;
    /* Forced fallback path also matches original bytes. */
    t27_npa_force_fallback = 1;
    if (!t27_npa_read_tid(pa, 0, buf, 256, 1, 1)) ok = 0;
    for (i = 0; i < 256; ++i) if (buf[i] != (unsigned char)((i * 37 + 11) & 255)) ok = 0;
    /* Reload: same path, new generation and new file content. */
    for (i = 0; i < 4096; ++i) data[i] = (unsigned char)((i * 19 + 3) & 255);
    f = fopen(pa, "wb");
    if (f == NULL || fwrite(data, 1, sizeof(data), f) != sizeof(data)) { if (f) fclose(f); return 0; }
    fclose(f);
    if (!t27_npa_read_tid(pa, 200, buf, 128, 2, 1)) ok = 0;
    for (i = 0; i < 128; ++i) if (buf[i] != (unsigned char)(((i + 200) * 19 + 3) & 255)) ok = 0;
    /* Explicit release/lifecycle: close all and read again through cold open. */
    b04_t27_npa_cache_close_all();
    if (!t27_npa_read_tid(pa, 64, buf, 128, 2, 1)) ok = 0;
    for (i = 0; i < 128; ++i) if (buf[i] != (unsigned char)(((i + 64) * 19 + 3) & 255)) ok = 0;
    /* Restore A content for concurrent interleaved thread test. */
    for (i = 0; i < 4096; ++i) data[i] = (unsigned char)((i * 37 + 11) & 255);
    f = fopen(pa, "wb");
    if (f == NULL || fwrite(data, 1, sizeof(data), f) != sizeof(data)) { if (f) fclose(f); return 0; }
    fclose(f);
    {
        T27NpaTestThread a1, a2;
        HANDLE h1, h2;
        memset(&a1, 0, sizeof(a1)); memset(&a2, 0, sizeof(a2));
        a1.path = pa; a1.generation = 3u; a1.tid = 2; a1.loops = 400; a1.mul = 37u; a1.add = 11u;
        a2.path = pb; a2.generation = 3u; a2.tid = 3; a2.loops = 400; a2.mul = 53u; a2.add = 7u;
        h1 = CreateThread(NULL, 0, t27_npa_selftest_worker, &a1, 0, NULL);
        h2 = CreateThread(NULL, 0, t27_npa_selftest_worker, &a2, 0, NULL);
        if (h1 == NULL || h2 == NULL) ok = 0;
        if (h1 != NULL) WaitForSingleObject(h1, 10000);
        if (h2 != NULL) WaitForSingleObject(h2, 10000);
        if (h1 != NULL) CloseHandle(h1);
        if (h2 != NULL) CloseHandle(h2);
        if (a1.fails != 0 || a2.fails != 0) ok = 0;
    }
    (void)expect;
    fprintf(stderr,
            "T27_NPA_SELFTEST ok=%d cold_ms=%lld warm_ms=%lld opens=%llu hits=%llu "
            "misses=%llu fallbacks=%llu short=%llu errors=%llu peak=%u\n",
            ok,
            (long long)(cold_clk * 1000 / (CLOCKS_PER_SEC ? CLOCKS_PER_SEC : 1)),
            (long long)(warm_clk * 1000 / (CLOCKS_PER_SEC ? CLOCKS_PER_SEC : 1)),
            (unsigned long long)t27_npa_opens,
            (unsigned long long)t27_npa_hits,
            (unsigned long long)t27_npa_misses,
            (unsigned long long)t27_npa_fallbacks,
            (unsigned long long)t27_npa_short_reads,
            (unsigned long long)t27_npa_errors,
            (unsigned)t27_npa_peak_handles);
    fflush(stderr);
    b04_t27_npa_cache_close_all();
    t27_npa_mode = saved_mode;
    return ok;
}
#else
int b04_t27_npa_cache_selftest(const char *scratch_dir)
{
    (void)scratch_dir;
    return 0;
}
#endif

#endif /* B04_T27_NPA_CACHE_INC */
