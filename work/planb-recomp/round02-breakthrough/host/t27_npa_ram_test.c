/* Standalone C11 unit & lifecycle test for the opt-in T27 NPA RAM cache.
 *
 * Stage p08 verification:
 *   - <=16 MiB small-file whole RAM preload
 *   - zero on-demand chunk amplification on uncached large cold reads
 *   - exact-entry T27EntryCache preload hit + generation binding/reload
 *   - bounded 64 MiB whole-entry cache
 *   - opt-in read-capture logger unique output
 *   - clean Core 1 preloader shutdown / join
 *
 * Build/run (MSVC x64, /W4 /WX):
 *   cl /nologo /std:c11 /W4 /WX /O2 /Fe:t27_npa_ram_test.exe t27_npa_ram_test.c
 *   t27_npa_ram_test.exe
 *
 * Syntax/object-only cross compile (ARM64 GCC):
 *   aarch64-none-elf-gcc -std=c11 -Wall -Wextra -Werror -c t27_npa_ram_test.c
 *   aarch64-none-elf-gcc -D__SWITCH__ -std=c11 -Wall -Wextra -Werror -c t27_npa_ram_test.c
 *
 * The test compiles the real t27_npa_cache.inc in an isolated translation unit.
 * B04_T27_NPA_RAM_TEST adds counters/timing hooks only in this test build; the
 * production build has none of those hooks. */
#define B04_T27_NPA_RAM_TEST 1
#ifdef _MSC_VER
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#endif

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#ifdef _MSC_VER
#include <windows.h>
#endif

/* Minimal libnx ABI surface for ARM64 syntax/object checking of the Switch
 * branch.  Never linked into the real Switch build. */
#if defined(__SWITCH__)
typedef signed long long s64;
typedef unsigned long long u64;
typedef unsigned int u32;
typedef unsigned char u8;
typedef unsigned int Result;
#define R_SUCCEEDED(x) ((x) == 0u)
#define R_FAILED(x) ((x) != 0u)
#define FsOpenMode_Read 1u
typedef struct { int dummy; } FsFile;
typedef struct { int dummy; } FsFileSystem;
typedef struct { int dummy; } Thread;
static Result fsFileGetSize(const FsFile *file, s64 *sz)
{
    (void)file;
    if (sz != NULL) *sz = 0;
    return 1u;
}
static Result fsFileRead(const FsFile *file, s64 off, void *dst, u64 len,
                         u32 flags, u64 *got)
{
    (void)file; (void)off; (void)dst; (void)len; (void)flags;
    if (got != NULL) *got = 0ull;
    return 1u;
}
static void fsFileClose(FsFile *file) { (void)file; }
static Result fsOpenSdCardFileSystem(FsFileSystem *fs)
{
    (void)fs;
    return 1u;
}
static Result fsFsOpenFile(const FsFileSystem *fs, const char *path,
                           u32 mode, FsFile *out)
{
    (void)fs; (void)path; (void)mode; (void)out;
    return 1u;
}
static void fsFsClose(FsFileSystem *fs) { (void)fs; }
static Result threadCreate(Thread *t, void (*entry)(void *), void *arg,
                           void *stack, size_t stack_size, int prio, int core)
{
    (void)entry; (void)arg; (void)stack; (void)stack_size;
    (void)prio; (void)core;
    if (t != NULL) t->dummy = 0;
    return 0u;
}
static Result threadStart(Thread *t) { (void)t; return 0u; }
static Result threadWaitForExit(Thread *t) { (void)t; return 0u; }
static void threadClose(Thread *t) { (void)t; }
static void svcSleepThread(u64 ns) { (void)ns; }
#endif

static unsigned b04_thread_id = 1u;
static void b04_sw_evidence(const char *text) { (void)text; }

static int test_seek_file(FILE *f, uint64_t off)
{
#ifdef _MSC_VER
    if (off > 0x7FFFFFFFFFFFFFFFull) return 0;
    return _fseeki64(f, (__int64)off, SEEK_SET) == 0;
#else
    if (off > 0x7FFFFFFFFFFFFFFFull) return 0;
    return fseek(f, (long)off, SEEK_SET) == 0;
#endif
}

/* Authoritative original-style read used by the fallback path. */
static int b04_t27_npa_orig_read(const char *path, uint64_t offset,
                                 void *buf, size_t len)
{
    FILE *f;
    size_t got;
    if (path == NULL || buf == NULL || len == 0u) return 0;
    f = fopen(path, "rb");
    if (f == NULL) return 0;
    if (!test_seek_file(f, offset)) {
        fclose(f);
        return 0;
    }
    got = fread(buf, 1, len, f);
    fclose(f);
    return got == len;
}

#include "t27_npa_cache.inc"

/* ------------------------------------------------------------------ */
/* Test thread/OS helpers                                             */
/* ------------------------------------------------------------------ */
typedef void (*TestThreadFn)(void *);
typedef struct {
#ifdef _MSC_VER
    HANDLE h;
    TestThreadFn fn;
    void *arg;
#else
    int unused;
#endif
} TestThread;

#ifdef _MSC_VER
static DWORD WINAPI test_thread_trampoline(LPVOID pv)
{
    TestThread *t = (TestThread *)pv;
    t->fn(t->arg);
    return 0u;
}
static int test_thread_start(TestThread *t, TestThreadFn fn, void *arg)
{
    memset(t, 0, sizeof(*t));
    t->fn = fn;
    t->arg = arg;
    t->h = CreateThread(NULL, 0u, test_thread_trampoline, t, 0u, NULL);
    return t->h != NULL;
}
static void test_thread_join(TestThread *t)
{
    if (t->h != NULL) {
        (void)WaitForSingleObject(t->h, 30000u);
        CloseHandle(t->h);
        t->h = NULL;
    }
}
static int test_thread_running(TestThread *t)
{
    return t->h != NULL && WaitForSingleObject(t->h, 0u) == WAIT_TIMEOUT;
}
static void test_sleep_ms(unsigned ms) { Sleep(ms); }
static void test_setenv(const char *name, const char *value)
{
    (void)_putenv_s(name, value);
}
static void test_unsetenv(const char *name)
{
    (void)_putenv_s(name, "");
}
#else
static int test_thread_start(TestThread *t, TestThreadFn fn, void *arg)
{
    (void)fn; (void)arg;
    memset(t, 0, sizeof(*t));
    return 0;
}
static void test_thread_join(TestThread *t) { (void)t; }
static int test_thread_running(TestThread *t) { (void)t; return 0; }
static void test_sleep_ms(unsigned ms) { (void)ms; }
static void test_setenv(const char *name, const char *value)
{
    (void)name; (void)value;
}
static void test_unsetenv(const char *name)
{
    (void)name;
}
#endif

static int test_failures;
static void test_check(int condition, const char *what)
{
    if (!condition) {
        fprintf(stderr, "T27_NPA_RAM_TEST FAIL: %s\n", what);
        ++test_failures;
    }
}

#define TEST_SMALL_SIZE (128u * 1024u)
/* Must stay above the 16 MiB small-file cap to exercise large-file semantics. */
#define TEST_LARGE_SIZE ((uint64_t)T27_RAM_SMALL_MAX_BYTES + 65537ull)

static unsigned char test_pattern_byte(unsigned seed, uint64_t off)
{
    uint64_t x = off * 131ull + (off >> 7) * 17ull + (uint64_t)seed * 29ull;
    return (unsigned char)(x & 255u);
}

static int test_write_file(const char *path, uint64_t size, unsigned seed,
                           int rewrite_existing)
{
    FILE *f;
    unsigned char buf[65536];
    uint64_t off = 0ull;
    f = fopen(path, rewrite_existing ? "r+b" : "wb");
    if (f == NULL) return 0;
    while (off < size) {
        size_t n = sizeof(buf);
        size_t i;
        if ((uint64_t)n > size - off) n = (size_t)(size - off);
        for (i = 0u; i < n; ++i) buf[i] = test_pattern_byte(seed, off + (uint64_t)i);
        if (fwrite(buf, 1, n, f) != n) {
            fclose(f);
            return 0;
        }
        off += (uint64_t)n;
    }
    if (fflush(f) != 0) {
        fclose(f);
        return 0;
    }
    return fclose(f) == 0;
}

static int test_read_verify(const char *path, uint64_t off, size_t len,
                            uint32_t generation, int tid, unsigned seed)
{
    unsigned char *buf;
    size_t i;
    int ok;
    buf = (unsigned char *)malloc(len);
    if (buf == NULL) return 0;
    memset(buf, 0xA5, len);
    ok = t27_npa_read_tid(path, off, buf, len, generation, tid);
    if (ok) {
        for (i = 0u; i < len; ++i) {
            if (buf[i] != test_pattern_byte(seed, off + (uint64_t)i)) {
                ok = 0;
                break;
            }
        }
    }
    free(buf);
    return ok;
}

static int test_entry_count_valid(void)
{
    int count = 0;
    unsigned i;
    t27_ram_acquire();
    for (i = 0u; i < T27_ENTRY_CACHE_MAX_ENTRIES; ++i) {
        if (t27_entry_cache[i].valid) ++count;
    }
    t27_ram_release();
    return count;
}

static int test_entry_count_gen(uint64_t key_hash, uint32_t generation)
{
    int count = 0;
    unsigned i;
    t27_ram_acquire();
    for (i = 0u; i < T27_ENTRY_CACHE_MAX_ENTRIES; ++i) {
        if (t27_entry_cache[i].valid &&
            t27_entry_cache[i].path_hash == key_hash &&
            t27_entry_cache[i].generation == generation) {
            ++count;
        }
    }
    t27_ram_release();
    return count;
}

static int test_wait_preload_done(unsigned tries)
{
    unsigned n;
    for (n = 0u; n < tries; ++n) {
        int done;
        t27_ram_acquire();
        done = t27_preload_thread_created != 0 && t27_preload_thread_alive == 0;
        t27_ram_release();
        if (done) return 1;
        test_sleep_ms(1u);
    }
    return 0;
}

static int test_wait_worker_in_io(unsigned tries)
{
    unsigned n;
    for (n = 0u; n < tries; ++n) {
        if (t27_ram_test_worker_in_io) return 1;
        test_sleep_ms(1u);
    }
    return t27_ram_test_worker_in_io != 0;
}

static int test_store_owned(uint64_t key_hash, uint32_t generation,
                            uint64_t offset, uint64_t len, unsigned char *data)
{
    int ok;
    t27_ram_acquire();
    ok = t27_entry_store_locked(key_hash, generation, offset, len, data);
    t27_ram_release();
    return ok;
}

static int test_count_output_lines(const char *path, int *dup_out,
                                   int *has_first, int *has_second)
{
    FILE *f = fopen(path, "rb");
    char line[512];
    int lines = 0;
    int dup = 0;
    if (f == NULL) return -1;
    while (fgets(line, sizeof(line), f) != NULL) {
        ++lines;
        if (strcmp(line, "t27_npa_ram_test_a.bin,4096,2048\n") == 0) {
            if (*has_first) dup = 1;
            *has_first = 1;
        } else if (strcmp(line, "t27_npa_ram_test_a.bin,8192,1024\n") == 0) {
            if (*has_second) dup = 1;
            *has_second = 1;
        }
    }
    fclose(f);
    if (dup_out != NULL) *dup_out = dup;
    return lines;
}

static void test_reset_stats(void)
{
    unsigned i;
    b04_t27_npa_cache_close_all();
    t27_ram_acquire();
    t27_ram_lru_stamp = 0ull;
    t27_ram_small_hits = 0ull;
    t27_entry_hits = 0ull;
    t27_entry_misses = 0ull;
    t27_entry_stores = 0ull;
    t27_entry_evictions = 0ull;
    t27_entry_drops = 0ull;
    t27_ram_bytes_served = 0ull;
    t27_ram_small_count = 0u;
    t27_entry_used_bytes = 0ull;
    t27_entry_peak_bytes = 0ull;
    t27_preload_lines = 0ull;
    t27_preload_reads = 0ull;
    t27_preload_stored = 0ull;
    t27_preload_skipped = 0ull;
    t27_preload_stale = 0ull;
    t27_preload_io_fail = 0ull;
    t27_preload_source_stamp = 0ull;
    for (i = 0u; i < T27_PRELOAD_SOURCE_GENS; ++i) t27_preload_sources[i].valid = 0;
    for (i = 0u; i < T27_RAM_SMALL_MAX_FILES; ++i) {
        t27_ram_small[i].valid = 0;
        t27_ram_small[i].data = NULL;
    }
    for (i = 0u; i < T27_ENTRY_CACHE_MAX_ENTRIES; ++i) {
        t27_entry_cache[i].valid = 0;
        t27_entry_cache[i].data = NULL;
    }
    t27_cap_seen_count = 0u;
    t27_cap_unique = 0ull;
    t27_cap_writes = 0ull;
    t27_cap_drops = 0ull;
    t27_cap_output_started = 0;
    t27_cap_file = NULL;
    t27_ram_test_foreground_io_calls = 0ull;
    t27_ram_test_worker_io_calls = 0ull;
    t27_ram_test_io_under_lock = 0ull;
    t27_ram_test_short_fg_left = 0;
    t27_ram_test_short_worker_left = 0;
    t27_ram_test_hold_worker = 0;
    t27_ram_test_worker_in_io = 0;
    t27_ram_release();
    t27_npa_hits = 0ull;
    t27_npa_misses = 0ull;
    t27_npa_opens = 0ull;
    t27_npa_closes = 0ull;
    t27_npa_fallbacks = 0ull;
    t27_npa_short_reads = 0ull;
    t27_npa_errors = 0ull;
    t27_npa_peak_handles = 0u;
    t27_npa_open_handles = 0u;
    t27_npa_stamp = 0ull;
    t27_npa_force_fallback = 0;
}

static void test_shutdown_fn(void *arg)
{
    (void)arg;
    b04_t27_npa_cache_close_all();
}

int main(void)
{
    const char *ps = "t27_npa_ram_test_small.bin";
    const char *pa = "t27_npa_ram_test_a.bin";
    const char *list_path = "t27_npa_ram_test_list.txt";
    const char *out_path = "b04-t27-preload-out.txt";
    const unsigned seed_s = 0x17u;
    const unsigned seed_a = 0x21u;
    const unsigned seed_new = 0x77u;
    uint64_t key_a;

    remove(out_path);
    remove(list_path);
    if (!test_write_file(ps, TEST_SMALL_SIZE, seed_s, 0) ||
        !test_write_file(pa, TEST_LARGE_SIZE, seed_a, 0)) {
        fprintf(stderr, "T27_NPA_RAM_TEST FAIL: fixture write\n");
        return 1;
    }
    key_a = t27_path_key_hash(pa);

    /* 1. Default OFF: no RAM preload/entry cache/preloader/capture. */
    test_setenv("B04_T27_NPA_RAM", "0");
    test_unsetenv("B04_T27_NPA_PREFETCH");
    test_unsetenv("B04_T27_PRELOAD_LIST");
    test_unsetenv("B04_T27_PRELOAD_CAP");
    test_setenv("B04_T27_NPA_HANDLE", "1");
    t27_npa_mode = 1;
    t27_npa_ram_mode = -1;
    t27_npa_ram_banner = 0;
    t27_npa_preload_mode = -1;
    t27_npa_preload_banner = 0;
    t27_npa_capture_mode = -1;
    t27_npa_capture_banner = 0;
    test_reset_stats();
    test_check(!t27_npa_ram_enabled(), "RAM default off");
    test_check(!t27_npa_preload_enabled(), "preload default off");
    test_check(!t27_npa_capture_enabled(), "capture default off");
    test_check(test_read_verify(pa, 0u, 4096u, 1u, 5, seed_a),
               "off read bytes");
    test_check(t27_preload_thread_created == 0 && !t27_preload_thread_alive,
               "off creates no worker");
    test_check(t27_preload_reads == 0ull && t27_entry_stores == 0ull,
               "off preloader inactive");

    /* Enable RAM only: preloader/capture stay independently OFF by default. */
    test_setenv("B04_T27_NPA_RAM", "1");
    t27_npa_ram_mode = -1;
    t27_npa_preload_mode = -1;
    t27_npa_capture_mode = -1;
    test_check(t27_npa_ram_enabled() != 0, "RAM opt-in enabled");
    test_check(t27_npa_preload_enabled() == 0,
               "preload default off when only RAM enabled");
    test_check(t27_npa_capture_enabled() == 0,
               "capture default off when only RAM enabled");

    /* 2. Small-file (<=16 MiB) whole-file preload. */
    test_reset_stats();
    test_check(test_read_verify(ps, 100u, 2048u, 1u, 10, seed_s),
               "small-file first read bytes");
    test_check(t27_ram_small_count == 1u && t27_ram_small_hits >= 1ull,
               "small file stored and served from RAM");
    test_check(t27_npa_ld64(&t27_ram_test_foreground_io_calls) == 1ull,
               "small-file preload used one whole-file read");
    test_check(t27_entry_stores == 0ull && t27_preload_thread_created == 0,
               "small preload does not involve entry preloader");
    {
        uint64_t io0 = t27_npa_ld64(&t27_ram_test_foreground_io_calls);
        uint64_t hits0 = t27_npa_ld64(&t27_ram_small_hits);
        test_check(test_read_verify(ps, (uint64_t)TEST_SMALL_SIZE - 1024u,
                                    1024u, 1u, 10, seed_s),
                   "small-file second offset bytes");
        test_check(t27_npa_ld64(&t27_ram_test_foreground_io_calls) == io0,
                   "small-file second read has zero I/O");
        test_check(t27_npa_ld64(&t27_ram_small_hits) > hits0,
                   "small-file second read counted as RAM hit");
    }

    /* 3. Large file: uncached cold read is ONE authoritative read, no
     *    on-demand chunking or extra read-ahead amplification. */
    test_reset_stats();
    test_check(test_read_verify(pa, 12345ull, 8192u, 1u, 11, seed_a),
               "large cold read bytes");
    test_check(t27_npa_ld64(&t27_ram_test_foreground_io_calls) == 1ull,
               "large cold miss executes exactly one read syscall");
    test_check(t27_entry_stores == 0ull && t27_entry_hits == 0ull &&
               t27_entry_misses == 1ull,
               "large cold miss is not cached on demand");
    test_check(t27_ram_small_count == 0u && t27_npa_ld64(&t27_entry_used_bytes) == 0ull,
               "large file bypasses small/chunk caches");
    test_check(t27_npa_ld64(&t27_ram_test_foreground_io_calls) == 1ull &&
               t27_preload_thread_created == 0,
               "no chunk amplification worker spawned");
    test_check(test_read_verify(pa, 12345ull, 8192u, 1u, 11, seed_a),
               "large second cold read bytes");
    test_check(t27_npa_ld64(&t27_ram_test_foreground_io_calls) == 2ull &&
               t27_entry_misses == 2ull && t27_entry_stores == 0ull,
               "repeated cold tuple still single authoritative read");

    /* 4. Opt-in whole-entry preloader -> exact-entry hit + reload invalidation. */
    {
        FILE *lf = fopen(list_path, "wb");
        test_check(lf != NULL, "preload list create");
        if (lf != NULL) {
            fputs("# p08 preload list\n", lf);
            fputs("t27_npa_ram_test_a.bin,0,4096\n", lf);
            fputs("t27_npa_ram_test_a.bin,8192,8192\n", lf);
            fputs("t27_npa_ram_test_a.bin,0,4096\n", lf);
            fclose(lf);
        }
    }
    test_reset_stats();
    test_setenv("B04_T27_PRELOAD_LIST", list_path);
    t27_npa_preload_mode = -1;
    t27_npa_preload_banner = 0;
    test_check(t27_npa_preload_enabled() != 0, "preload opt-in enabled");
    b04_t27_npa_cache_init();
    test_check(test_wait_preload_done(4000u), "preload worker completed list");
    test_check(t27_preload_lines >= 3ull && t27_preload_reads == 2ull &&
               t27_preload_stored == 2ull && t27_preload_io_fail == 0ull,
               "one whole-entry read per unique preload entry");
    test_check(t27_npa_ld64(&t27_ram_test_worker_io_calls) == 2ull,
               "preloader performed exactly two worker reads");
    test_check(t27_entry_stores == 2ull &&
               t27_npa_ld64(&t27_entry_used_bytes) == (4096ull + 8192ull),
               "entry cache holds bounded whole entries");
    {
        uint64_t fg0 = t27_npa_ld64(&t27_ram_test_foreground_io_calls);
        uint64_t hits0 = t27_npa_ld64(&t27_entry_hits);
        test_check(test_read_verify(pa, 0u, 4096u, 7u, 12, seed_a),
                   "preloaded exact entry bytes");
        test_check(t27_npa_ld64(&t27_ram_test_foreground_io_calls) == fg0,
                   "preloaded exact entry hit has zero foreground I/O");
        test_check(t27_npa_ld64(&t27_entry_hits) == hits0 + 1ull,
                   "preloaded exact entry counted as hit");
        test_check(test_entry_count_gen(key_a, 7u) == 2,
                   "unbound preload entries bound to live generation");
        test_check(test_read_verify(pa, 8192ull, 8192u, 7u, 12, seed_a),
                   "second preloaded exact entry bytes");
        test_check(t27_npa_ld64(&t27_entry_hits) == hits0 + 2ull &&
                   t27_npa_ld64(&t27_ram_test_foreground_io_calls) == fg0,
                   "second preloaded exact entry hit has zero I/O");
        test_check(test_read_verify(pa, 100u, 128u, 7u, 12, seed_a),
                   "non-preloaded tuple bytes");
        test_check(t27_npa_ld64(&t27_entry_hits) == hits0 + 2ull &&
                   t27_entry_misses >= 1ull &&
                   t27_npa_ld64(&t27_ram_test_foreground_io_calls) == fg0 + 1ull,
                   "exact-entry miss executes one authoritative read");
        test_check(t27_entry_stores == 2ull,
                   "exact-entry miss does not populate cache on demand");
    }
    test_check(test_write_file(pa, TEST_LARGE_SIZE, seed_new, 1),
               "reload rewrite");
    {
        uint64_t fg0 = t27_npa_ld64(&t27_ram_test_foreground_io_calls);
        uint64_t hits0 = t27_npa_ld64(&t27_entry_hits);
        test_check(test_read_verify(pa, 0u, 4096u, 8u, 12, seed_new),
                   "reloaded generation returns new bytes");
        test_check(t27_npa_ld64(&t27_entry_hits) == hits0,
                   "old-generation preload entry is not reused");
        test_check(t27_npa_ld64(&t27_ram_test_foreground_io_calls) == fg0 + 1ull,
                   "reload cold read is one authoritative read");
        test_check(test_entry_count_valid() == 0 &&
                   t27_npa_ld64(&t27_entry_used_bytes) == 0ull &&
                   t27_entry_evictions >= 2ull,
                   "old-generation entries invalidated/freed");
    }
    test_check(test_write_file(pa, TEST_LARGE_SIZE, seed_a, 1),
               "restore fixture seed");

    /* 5. Bounded 64 MiB whole-entry cache cap with LRU eviction. */
    test_reset_stats();
    test_unsetenv("B04_T27_PRELOAD_LIST");
    t27_npa_preload_mode = -1;
    {
        const uint64_t chunk = 8ull * 1024ull * 1024ull;
        const uint64_t maxb = (uint64_t)T27_ENTRY_CACHE_MAX_BYTES;
        unsigned i;
        test_check(maxb == 64ull * 1024ull * 1024ull, "entry cap constant is 64 MiB");
        for (i = 0u; i < 8u; ++i) {
            unsigned char *b = (unsigned char *)malloc((size_t)chunk);
            test_check(b != NULL, "cap fixture alloc");
            if (b != NULL) {
                int stored = test_store_owned(0xABCDEF01ull, 1u,
                                              (uint64_t)i * chunk, chunk, b);
                test_check(stored, "entry stored up to cap");
                if (!stored) free(b);
            }
        }
        test_check(t27_npa_ld64(&t27_entry_used_bytes) == maxb &&
                   t27_npa_ld64(&t27_entry_peak_bytes) == maxb &&
                   test_entry_count_valid() == 8,
                   "cache reaches exactly 64 MiB");
        {
            unsigned char *b = (unsigned char *)malloc(1024u * 1024u);
            test_check(b != NULL, "eviction fixture alloc");
            if (b != NULL) {
                int stored = test_store_owned(0xABCDEF01ull, 1u,
                                              8ull * chunk, 1024ull * 1024ull, b);
                test_check(stored, "entry stored after LRU eviction");
                if (!stored) free(b);
            }
        }
        test_check(t27_entry_evictions >= 1ull &&
                   t27_npa_ld64(&t27_entry_used_bytes) <= maxb &&
                   t27_npa_ld64(&t27_entry_peak_bytes) <= maxb &&
                   test_entry_count_valid() == 8,
                   "cache remains bounded after eviction");
        {
            unsigned char *b = (unsigned char *)malloc(1u);
            int stored;
            test_check(b != NULL, "oversize fixture alloc");
            stored = test_store_owned(0xABCDEF01ull, 1u, 0ull,
                                      maxb + 1ull, b);
            test_check(!stored && t27_entry_drops >= 1ull &&
                       t27_npa_ld64(&t27_entry_used_bytes) <= maxb,
                       "oversize entry is rejected by 64 MiB cap");
            if (!stored) free(b);
        }
    }

    /* 6. Opt-in read-capture logger writes unique relpath,offset,len lines. */
    test_reset_stats();
    remove(out_path);
    test_setenv("B04_T27_PRELOAD_CAP", "1");
    t27_npa_capture_mode = -1;
    t27_npa_capture_banner = 0;
    test_check(t27_npa_capture_enabled() != 0, "capture opt-in enabled");
    test_check(test_read_verify(pa, 4096ull, 2048u, 9u, 13, seed_a),
               "capture read 1 bytes");
    test_check(test_read_verify(pa, 4096ull, 2048u, 9u, 13, seed_a),
               "capture duplicate read bytes");
    test_check(test_read_verify(pa, 8192ull, 1024u, 9u, 13, seed_a),
               "capture read 2 bytes");
    test_check(t27_cap_unique == 2ull && t27_cap_writes == 2ull &&
               t27_cap_drops == 0ull,
               "capture counts two unique tuples");
    {
        int dup = 0, has1 = 0, has2 = 0;
        int lines = test_count_output_lines(out_path, &dup, &has1, &has2);
        test_check(lines == 2 && dup == 0 && has1 && has2,
                   "capture output has unique relpath,offset,len lines");
    }
    test_unsetenv("B04_T27_PRELOAD_CAP");
    t27_npa_capture_mode = -1;

    /* 7. Clean shutdown joins preloader blocked in an in-flight whole read. */
    {
        FILE *lf = fopen(list_path, "wb");
        test_check(lf != NULL, "shutdown list create");
        if (lf != NULL) {
            fputs("t27_npa_ram_test_a.bin,0,4096\n", lf);
            fputs("t27_npa_ram_test_a.bin,4096,4096\n", lf);
            fclose(lf);
        }
    }
    test_reset_stats();
    test_setenv("B04_T27_PRELOAD_LIST", list_path);
    t27_npa_preload_mode = -1;
    t27_npa_preload_banner = 0;
    test_check(t27_npa_preload_enabled() != 0, "restart preload enabled");
    t27_ram_test_hold_worker = 1;
    b04_t27_npa_cache_init();
    test_check(test_wait_worker_in_io(2000u), "worker blocked in preflight I/O");
    {
        TestThread sd;
        int started = test_thread_start(&sd, test_shutdown_fn, NULL);
        test_check(started, "shutdown thread start");
        test_sleep_ms(80u);
        test_check(test_thread_running(&sd) != 0,
                   "shutdown waits for in-flight worker read");
        test_check(t27_preload_thread_alive != 0,
                   "worker alive while shutdown joins");
        t27_ram_test_hold_worker = 0;
        if (started) test_thread_join(&sd);
        test_check(!test_thread_running(&sd), "shutdown thread finished");
    }
    test_check(t27_preload_thread_created == 0 && !t27_preload_thread_alive,
               "clean shutdown joined preloader thread");
    test_check(t27_ram_test_worker_in_io == 0,
               "worker left I/O during shutdown");
    test_check(test_entry_count_valid() == 0 &&
               t27_npa_ld64(&t27_entry_used_bytes) == 0ull,
               "shutdown freed all preloaded entries");
    test_check(t27_cap_file == NULL, "shutdown closed capture output");
#if defined(_MSC_VER) || defined(__SWITCH__)
    test_check(t27_preload_file_valid == 0,
               "shutdown closed private preloader payload handle");
#endif
    test_check(t27_npa_ld64(&t27_ram_test_io_under_lock) == 0ull,
               "no I/O while cache spinlock held");

    /* 8. Cache works normally after shutdown (authoritative fallback path). */
    test_unsetenv("B04_T27_PRELOAD_LIST");
    t27_npa_preload_mode = -1;
    test_reset_stats();
    test_check(test_read_verify(pa, 1024ull, 2048u, 10u, 14, seed_a),
               "read after shutdown bytes");
    test_check(t27_npa_ld64(&t27_ram_test_foreground_io_calls) == 1ull &&
               t27_entry_stores == 0ull,
               "post-shutdown large read remains single authoritative read");

    b04_t27_npa_cache_close_all();
    test_check(t27_preload_thread_created == 0 && !t27_preload_thread_alive,
               "final close leaves no preloader worker");
    test_check(test_entry_count_valid() == 0, "final close frees entries");

    fprintf(stderr,
            "T27_NPA_RAM_TEST ok=%d failures=%d entry_stores=%llu "
            "entry_hits=%llu entry_misses=%llu preload_reads=%llu "
            "preload_stored=%llu cap_unique=%llu io_under_lock=%llu\n",
            test_failures == 0 ? 1 : 0, test_failures,
            (unsigned long long)t27_npa_ld64(&t27_entry_stores),
            (unsigned long long)t27_npa_ld64(&t27_entry_hits),
            (unsigned long long)t27_npa_ld64(&t27_entry_misses),
            (unsigned long long)t27_npa_ld64(&t27_preload_reads),
            (unsigned long long)t27_npa_ld64(&t27_preload_stored),
            (unsigned long long)t27_npa_ld64(&t27_cap_unique),
            (unsigned long long)t27_npa_ld64(&t27_ram_test_io_under_lock));
    fflush(stderr);
    remove(ps);
    remove(pa);
    remove(list_path);
    remove(out_path);
    return test_failures == 0 ? 0 : 1;
}
