/* PLANB T28 opt-in bounded asynchronous image preparation.
 *
 * Default OFF: marker sdmc:/muramasa/b04-t28-async.txt (Switch) or
 * B04_T28_ASYNC (Win64).  No marker -> no worker thread and no allocation.
 *
 * Design: the foreground never waits.  On a successful first decode whose
 * measured decode cost is >= T28_ASYNC_MIN_DECODE_US, the foreground transfers
 * ownership of the already-decoded host pixel buffer (never guest memory) and
 * a private copy of the exact source bytes to one bounded worker.  The worker
 * performs the useful private preparation off-thread: it allocates an
 * independent BGRA copy, copies the decoded pixels, builds source/pixel
 * verification indexes, and publishes one ready entry.  It never re-decodes an
 * image and never touches guest memory, GPU, render gate, shared decoder state
 * or audio.
 *
 * At the original decoder call site the foreground validates the current
 * generation, exact source length, full source bytes and stored dimensions/
 * format.  A validated hit gets a fresh copy of the pixels (caller owns and
 * frees it exactly as before); a miss/wrong source/not-ready/bad generation
 * or out-of-budget state immediately runs the original decoder.  A single
 * worker, one waiting job and one ready entry are hard-bounded by a 64-bit
 * byte budget.  Cancel (scene mode change, save/load, explicit shutdown/exit)
 * bumps the generation, frees waiting/ready data, and lets a running worker
 * finish its lease then discard the result safely. */
#ifndef B04_T28_ASYNC_INC
#define B04_T28_ASYNC_INC

#define T28_ASYNC_MIN_DECODE_US 200000ull
#define T28_ASYNC_DEFAULT_BUDGET (48ull * 1024ull * 1024ull)

typedef struct {
    int valid;
    uint32_t gen;
    uint8_t *src;
    uint32_t src_len;
    uint8_t *pix;
    uint32_t pix_len;
    unsigned w, h, fmt;
    uint64_t decode_us;
    uint64_t hash_src;
    uint64_t hash_pix;
    uint64_t seq;
    uint32_t hits;
} T28AsyncBlob;

static int t28_async_mode = -1;
static int t28_async_banner;
static int t28_async_reported;
static volatile uint32_t t28_async_lock;
static volatile uint32_t t28_async_gen = 1u;
static volatile int t28_async_stop;
static T28AsyncBlob t28_async_wait_blob;
static T28AsyncBlob t28_async_run_blob;
static T28AsyncBlob t28_async_ready_blob;
static uint64_t t28_async_alloc_bytes;
static uint64_t t28_async_peak_bytes;
static uint64_t t28_async_budget = T28_ASYNC_DEFAULT_BUDGET;
static uint64_t t28_async_seq;
static int t28_async_thread_created;
static volatile int t28_async_thread_alive;
static int t28_async_joined_clean;
static int t28_async_joining;
/* Reserve the sole queue slot across the unlocked compressed-source copy. */
static int t28_async_copy_pending;
static volatile uint64_t t28_async_submitted;
static volatile uint64_t t28_async_prepared;
static volatile uint64_t t28_async_hits;
static volatile uint64_t t28_async_useful_jobs;
static volatile uint64_t t28_async_useless_jobs;
static volatile uint64_t t28_async_skipped_threshold;
static volatile uint64_t t28_async_skipped_ready;
static volatile uint64_t t28_async_skipped_busy;
static volatile uint64_t t28_async_skipped_budget;
static volatile uint64_t t28_async_alloc_fail;
static volatile uint64_t t28_async_cancelled_waiting;
static volatile uint64_t t28_async_cancelled_running;
static volatile uint64_t t28_async_cancelled_ready;
static volatile uint64_t t28_async_wrong_source;
static volatile uint64_t t28_async_take_alloc_fail;
static volatile uint64_t t28_async_take_us;
static volatile uint64_t t28_async_submit_copy_bytes;
static volatile uint64_t t28_async_submit_copy_us;
static volatile uint64_t t28_async_saved_decode_us;
static volatile uint64_t t28_async_bg_cpu_us;
static volatile uint64_t t28_async_bg_wall_us;
static volatile uint64_t t28_async_bg_copy_bytes;
static volatile uint64_t t28_async_bg_cpu_ok;
static volatile uint64_t t28_async_bg_jobs;
#ifndef __SWITCH__
static volatile int t28_async_test_hold;
static volatile int t28_async_test_pause_running;
static volatile int t28_async_test_running_seen;
static volatile int t28_async_test_fail_alloc;
static int t28_async_test_accumulate;
static int t28_async_test_copy_action;
static int t28_async_test_join_timeout;
static HANDLE t28_async_thread;
static DWORD WINAPI t28_async_worker_entry(LPVOID arg);
#else
static Thread t28_async_thread;
static u8 t28_async_stack[0x10000] __attribute__((aligned(0x1000)));
static void t28_async_worker_entry(void *arg);
#endif

static uint64_t t28_async_ld64(const volatile uint64_t *p)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64 *)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

static void t28_async_add64(volatile uint64_t *p, uint64_t v)
{
#ifdef _MSC_VER
    InterlockedExchangeAdd64((volatile LONG64 *)p, (LONG64)v);
#else
    __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static uint32_t t28_async_ld32(const volatile uint32_t *p)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedCompareExchange((volatile LONG *)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

static void t28_async_spin_lock(void)
{
    for (;;) {
#ifdef _MSC_VER
        if (InterlockedCompareExchange((volatile LONG *)&t28_async_lock, 1, 0) == 0) break;
        Sleep(0);
#else
        if (__atomic_exchange_n(&t28_async_lock, 1u, __ATOMIC_ACQUIRE) == 0u) break;
#endif
    }
}

static void t28_async_spin_unlock(void)
{
#ifdef _MSC_VER
    InterlockedExchange((volatile LONG *)&t28_async_lock, 0);
#else
    __atomic_store_n(&t28_async_lock, 0u, __ATOMIC_RELEASE);
#endif
}

static void t28_async_sleep_ms(unsigned ms)
{
    if (ms == 0u) ms = 1u;
#ifdef __SWITCH__
    svcSleepThread((uint64_t)ms * 1000000ull);
#else
    Sleep(ms);
#endif
}

static uint64_t t28_async_hash64(const uint8_t *p, uint32_t n, uint64_t seed)
{
    uint64_t h = 1469598103934665603ull ^ seed;
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        h = (h ^ (uint64_t)p[i]) * 1099511628211ull;
    }
    return h;
}

static int t28_async_worker_cpu_us(uint64_t *out)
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

int b04_t28_async_enabled(void)
{
    if (t28_async_mode < 0) {
        int on = 0;
#ifdef __SWITCH__
        FILE *f = fopen("sdmc:/muramasa/b04-t28-async.txt", "rb");
        if (f != NULL) {
            char buf[16] = {0};
            if (fgets(buf, sizeof(buf), f) != NULL) {
                buf[strcspn(buf, "\r\n \t")] = 0;
                on = buf[0] != 0 && buf[0] != '0' && strcmp(buf, "off") != 0;
            }
            fclose(f);
        }
#else
        const char *v = getenv("B04_T28_ASYNC");
        on = v != NULL && v[0] != 0 && v[0] != '0' && strcmp(v, "off") != 0;
#endif
        t28_async_mode = on ? 1 : 0;
        if (on && !t28_async_banner) {
            static const char msg[] = "T28_ASYNC mode=native";
            fprintf(stderr, "%s\n", msg);
            fflush(stderr);
            b04_sw_evidence(msg);
            t28_async_banner = 1;
        }
    }
    return t28_async_mode;
}

static void t28_async_free_blob_locked(T28AsyncBlob *b, int count_cancel,
                                       int count_ready_cancel)
{
    uint64_t bytes;
    if (!b->valid) return;
    bytes = (uint64_t)b->src_len + (uint64_t)b->pix_len;
    free(b->src);
    free(b->pix);
    if (t28_async_alloc_bytes >= bytes) t28_async_alloc_bytes -= bytes;
    else t28_async_alloc_bytes = 0u;
    if (count_ready_cancel) {
        t28_async_add64(&t28_async_cancelled_ready, 1ull);
        if (b->hits == 0u) {
            t28_async_add64(&t28_async_useless_jobs, 1ull);
        }
    }
    if (count_cancel) t28_async_add64(&t28_async_cancelled_waiting, 1ull);
    memset(b, 0, sizeof(*b));
}

static int t28_async_ensure_thread_locked(void)
{
    int ok = 0;
    if (t28_async_stop) return 0;
    if (t28_async_thread_created) return 1;
#ifdef __SWITCH__
    {
        /* The homebrew NPDM capability grants cores 0..2 only, and 0x3B is
         * the proven low-priority app thread priority; core 2 is audio's
         * core, but audio runs at 0x20 (higher priority), so the worker can
         * only use core-2 idle time and never preempts audio/presenter/guest.
         * Never touch the guest core/priority or request core 3. */
        Result rc = threadCreate(&t28_async_thread, t28_async_worker_entry, NULL,
                                 t28_async_stack, sizeof(t28_async_stack),
                                 0x3B, 2);
        if (R_SUCCEEDED(rc)) {
            rc = threadStart(&t28_async_thread);
            if (R_SUCCEEDED(rc)) ok = 1;
            else threadClose(&t28_async_thread);
        }
        if (!ok) {
            char line[120];
            snprintf(line, sizeof(line),
                     "T28_ASYNC_THREAD_FAIL rc=0x%08x prio=0x3B cpu=2",
                     (unsigned)rc);
            fprintf(stderr, "%s\n", line);
            fflush(stderr);
            b04_sw_evidence(line);
        }
    }
#else
    {
        DWORD tid = 0u;
        t28_async_thread = CreateThread(NULL, 256u * 1024u,
                                        t28_async_worker_entry, NULL,
                                        CREATE_SUSPENDED, &tid);
        if (t28_async_thread != NULL) {
            SetThreadPriority(t28_async_thread, THREAD_PRIORITY_BELOW_NORMAL);
            if (ResumeThread(t28_async_thread) != (DWORD)-1) ok = 1;
            else {
                CloseHandle(t28_async_thread);
                t28_async_thread = NULL;
            }
        }
    }
#endif
    if (ok) {
        t28_async_thread_created = 1;
        t28_async_thread_alive = 1;
        t28_async_joined_clean = 0;
    }
    return ok;
}

/* Worker implementation body shared by the Switch/Win64 thread entry. */
static void t28_async_worker_body(void)
{
    for (;;) {
        int have = 0;
        T28AsyncBlob *r = &t28_async_run_blob;
        uint32_t gen0;
        uint8_t *job_src, *job_pix;
        uint32_t job_src_len, job_pix_len;
        unsigned job_w, job_h, job_fmt;
        uint64_t job_decode_us, job_seq;
        uint8_t *newpix = NULL;
        uint64_t hsrc = 0ull, hpix = 0ull;
        uint64_t cpu0 = 0ull, cpu1 = 0ull, wall0, wall1;
        int cpu0ok, cpu1ok;
        int discard = 0, alloc_added = 0;

        t28_async_spin_lock();
        if (t28_async_stop) {
            t28_async_spin_unlock();
            break;
        }
#ifndef __SWITCH__
        if (t28_async_test_hold) {
            t28_async_spin_unlock();
            t28_async_sleep_ms(1u);
            continue;
        }
#endif
        if (!t28_async_run_blob.valid && t28_async_wait_blob.valid) {
            t28_async_run_blob = t28_async_wait_blob;
            memset(&t28_async_wait_blob, 0, sizeof(t28_async_wait_blob));
            have = 1;
        }
        t28_async_spin_unlock();
        if (!have) {
            t28_async_sleep_ms(1u);
            continue;
        }
        job_src = r->src;
        job_src_len = r->src_len;
        job_pix = r->pix;
        job_pix_len = r->pix_len;
        job_w = r->w; job_h = r->h; job_fmt = r->fmt;
        job_decode_us = r->decode_us;
        job_seq = r->seq;
        gen0 = r->gen;
        (void)job_w; (void)job_h; (void)job_fmt; (void)job_decode_us; (void)job_seq;

        t28_async_spin_lock();
        if (t28_async_stop || gen0 != t28_async_ld32(&t28_async_gen)) {
            uint64_t bytes = (uint64_t)job_src_len + (uint64_t)job_pix_len;
            free(job_src); free(job_pix);
            if (t28_async_alloc_bytes >= bytes) t28_async_alloc_bytes -= bytes;
            else t28_async_alloc_bytes = 0u;
            memset(r, 0, sizeof(*r));
            t28_async_add64(&t28_async_cancelled_running, 1ull);
            t28_async_add64(&t28_async_useless_jobs, 1ull);
            t28_async_spin_unlock();
            continue;
        }
        t28_async_spin_unlock();

#ifndef __SWITCH__
        if (t28_async_test_pause_running) {
            t28_async_test_running_seen = 1;
            while (t28_async_test_pause_running && !t28_async_stop) {
                t28_async_sleep_ms(1u);
            }
            t28_async_test_running_seen = 1;
        }
#endif
        wall0 = b04_p2_now_us();
        cpu0ok = t28_async_worker_cpu_us(&cpu0);

        t28_async_spin_lock();
        if (t28_async_stop || gen0 != t28_async_ld32(&t28_async_gen)) {
            discard = 1;
        } else if (t28_async_alloc_bytes + (uint64_t)job_pix_len > t28_async_budget) {
            t28_async_add64(&t28_async_skipped_budget, 1ull);
            discard = 1;
        } else {
            t28_async_alloc_bytes += (uint64_t)job_pix_len;
            alloc_added = 1;
            if (t28_async_alloc_bytes > t28_async_peak_bytes)
                t28_async_peak_bytes = t28_async_alloc_bytes;
        }
        t28_async_spin_unlock();

        if (!discard) {
#ifndef __SWITCH__
            if (t28_async_test_fail_alloc) newpix = NULL;
            else
#endif
                newpix = (uint8_t *)malloc(job_pix_len);
            if (newpix == NULL) {
                t28_async_spin_lock();
                if (alloc_added) t28_async_alloc_bytes -= (uint64_t)job_pix_len;
                {
                    uint64_t bytes = (uint64_t)job_src_len + (uint64_t)job_pix_len;
                    free(job_src); free(job_pix);
                    if (t28_async_alloc_bytes >= bytes) t28_async_alloc_bytes -= bytes;
                    else t28_async_alloc_bytes = 0u;
                }
                memset(r, 0, sizeof(*r));
                t28_async_add64(&t28_async_alloc_fail, 1ull);
                t28_async_add64(&t28_async_cancelled_running, 1ull);
                t28_async_add64(&t28_async_useless_jobs, 1ull);
                t28_async_spin_unlock();
                continue;
            }
            memcpy(newpix, job_pix, job_pix_len);
            hsrc = t28_async_hash64(job_src, job_src_len, 0x51A7ull);
            hpix = t28_async_hash64(newpix, job_pix_len, 0xC0DEull);
        }

        wall1 = b04_p2_now_us();
        cpu1ok = t28_async_worker_cpu_us(&cpu1);
        t28_async_spin_lock();
        t28_async_add64(&t28_async_bg_wall_us,
                        wall1 >= wall0 ? wall1 - wall0 : 0ull);
        if (cpu0ok && cpu1ok && cpu1 >= cpu0) {
            t28_async_add64(&t28_async_bg_cpu_us, cpu1 - cpu0);
            t28_async_add64(&t28_async_bg_cpu_ok, 1ull);
        }
        t28_async_add64(&t28_async_bg_jobs, 1ull);
        if (newpix != NULL) {
            t28_async_add64(&t28_async_bg_copy_bytes, (uint64_t)job_pix_len);
        }
        if (!discard && !t28_async_stop &&
            gen0 == t28_async_ld32(&t28_async_gen) && !t28_async_ready_blob.valid &&
            newpix != NULL) {
            free(job_pix);
            if (t28_async_alloc_bytes >= (uint64_t)job_pix_len)
                t28_async_alloc_bytes -= (uint64_t)job_pix_len;
            else
                t28_async_alloc_bytes = 0u;
            memset(&t28_async_ready_blob, 0, sizeof(t28_async_ready_blob));
            t28_async_ready_blob.valid = 1;
            t28_async_ready_blob.gen = gen0;
            t28_async_ready_blob.src = job_src;
            t28_async_ready_blob.src_len = job_src_len;
            t28_async_ready_blob.pix = newpix;
            t28_async_ready_blob.pix_len = job_pix_len;
            t28_async_ready_blob.w = job_w;
            t28_async_ready_blob.h = job_h;
            t28_async_ready_blob.fmt = job_fmt;
            t28_async_ready_blob.decode_us = job_decode_us;
            t28_async_ready_blob.hash_src = hsrc;
            t28_async_ready_blob.hash_pix = hpix;
            t28_async_ready_blob.seq = job_seq;
            t28_async_ready_blob.hits = 0u;
            memset(r, 0, sizeof(*r));
            t28_async_add64(&t28_async_prepared, 1ull);
        } else {
            uint64_t sub = (uint64_t)job_pix_len + (uint64_t)job_src_len +
                           (uint64_t)job_pix_len;
            if (newpix != NULL) {
                free(newpix);
                if (t28_async_alloc_bytes >= (uint64_t)job_pix_len)
                    t28_async_alloc_bytes -= (uint64_t)job_pix_len;
                else
                    t28_async_alloc_bytes = 0u;
            }
            free(job_src);
            free(job_pix);
            if (t28_async_alloc_bytes >= sub) t28_async_alloc_bytes -= sub;
            else t28_async_alloc_bytes = 0u;
            memset(r, 0, sizeof(*r));
            if (!t28_async_stop && gen0 == t28_async_ld32(&t28_async_gen)) {
                /* Ready slot was unexpectedly occupied; drop this job. */
                t28_async_add64(&t28_async_alloc_fail, 1ull);
            }
            t28_async_add64(&t28_async_cancelled_running, 1ull);
            t28_async_add64(&t28_async_useless_jobs, 1ull);
        }
        t28_async_spin_unlock();
    }
    t28_async_spin_lock();
    t28_async_thread_alive = 0;
    t28_async_spin_unlock();
}

#ifdef __SWITCH__
static void t28_async_worker_entry(void *arg)
{
    (void)arg;
    t28_async_worker_body();
}
#else
static DWORD WINAPI t28_async_worker_entry(LPVOID arg)
{
    (void)arg;
    t28_async_worker_body();
    return 0u;
}
#endif

void b04_t28_async_cancel(const char *reason)
{
    (void)reason;
    if (t28_async_mode <= 0 && !t28_async_thread_created) return;
    t28_async_spin_lock();
    t28_async_gen = t28_async_ld32(&t28_async_gen) + 1u;
    if (t28_async_gen == 0u) t28_async_gen = 1u;
    if (t28_async_wait_blob.valid) {
        t28_async_free_blob_locked(&t28_async_wait_blob, 1, 0);
        t28_async_add64(&t28_async_useless_jobs, 1ull);
    }
    if (t28_async_ready_blob.valid) {
        t28_async_free_blob_locked(&t28_async_ready_blob, 0, 1);
    }
    t28_async_spin_unlock();
}

void b04_t28_async_shutdown(void)
{
    int created;
    if (t28_async_mode <= 0 && !t28_async_thread_created) return;
    t28_async_spin_lock();
    t28_async_stop = 1;
    t28_async_gen = t28_async_ld32(&t28_async_gen) + 1u;
    if (t28_async_gen == 0u) t28_async_gen = 1u;
    if (t28_async_wait_blob.valid) {
        t28_async_free_blob_locked(&t28_async_wait_blob, 1, 0);
        t28_async_add64(&t28_async_useless_jobs, 1ull);
    }
    if (t28_async_ready_blob.valid) {
        t28_async_free_blob_locked(&t28_async_ready_blob, 0, 1);
    }
    created = t28_async_thread_created && !t28_async_joining;
    if (created) t28_async_joining = 1;
    t28_async_spin_unlock();
    if (created) {
        int joined;
#ifdef __SWITCH__
        joined = R_SUCCEEDED(threadWaitForExit(&t28_async_thread));
        if (joined) threadClose(&t28_async_thread);
#else
        joined = t28_async_thread != NULL && !t28_async_test_join_timeout &&
                 WaitForSingleObject(t28_async_thread, 5000u) == WAIT_OBJECT_0;
        if (joined) {
            CloseHandle(t28_async_thread);
            t28_async_thread = NULL;
        }
#endif
        /* A failed wait is not evidence of exit. Keep the handle for a
         * later join. The worker still owns its in-flight allocations. */
        t28_async_spin_lock();
        t28_async_joining = 0;
        if (joined) t28_async_thread_created = 0;
        t28_async_joined_clean = joined && !t28_async_thread_alive &&
                                 !t28_async_run_blob.valid;
        t28_async_spin_unlock();
    }
}

int b04_t28_async_try_take(const uint8_t *src, unsigned n, uint8_t **out,
                           unsigned *w, unsigned *h, unsigned *fmt)
{
    uint64_t t0, t1;
    uint8_t *copy;
    if (!b04_t28_async_enabled()) return 0;
    if (src == NULL || n == 0u || out == NULL || w == NULL || h == NULL || fmt == NULL)
        return 0;
    t0 = b04_p2_now_us();
    t28_async_spin_lock();
    if (!t28_async_ready_blob.valid ||
        t28_async_ready_blob.gen != t28_async_ld32(&t28_async_gen)) {
        t28_async_spin_unlock();
        return 0;
    }
    if (t28_async_ready_blob.src_len != (uint32_t)n) {
        t28_async_spin_unlock();
        return 0;
    }
    if (t28_async_ready_blob.src == NULL || t28_async_ready_blob.pix == NULL ||
        memcmp(t28_async_ready_blob.src, src, n) != 0) {
        t28_async_add64(&t28_async_wrong_source, 1ull);
        t28_async_spin_unlock();
        return 0;
    }
    if (t28_async_ready_blob.w == 0u || t28_async_ready_blob.h == 0u ||
        t28_async_ready_blob.w > 4096u || t28_async_ready_blob.h > 4096u ||
        (uint64_t)t28_async_ready_blob.w * t28_async_ready_blob.h > (4u << 20) ||
        (uint64_t)t28_async_ready_blob.w * t28_async_ready_blob.h * 4ull !=
            t28_async_ready_blob.pix_len ||
        (t28_async_ready_blob.fmt != 1u && t28_async_ready_blob.fmt != 7u &&
         t28_async_ready_blob.fmt != 0x101u)) {
        t28_async_spin_unlock();
        return 0;
    }
#ifndef __SWITCH__
    if (t28_async_test_fail_alloc) copy = NULL;
    else
#endif
        copy = (uint8_t *)malloc(t28_async_ready_blob.pix_len);
    if (copy == NULL) {
        t28_async_add64(&t28_async_take_alloc_fail, 1ull);
        t28_async_spin_unlock();
        return 0;
    }
    memcpy(copy, t28_async_ready_blob.pix, t28_async_ready_blob.pix_len);
    *out = copy;
    *w = t28_async_ready_blob.w;
    *h = t28_async_ready_blob.h;
    *fmt = t28_async_ready_blob.fmt;
    if (t28_async_ready_blob.hits == 0u) {
        t28_async_ready_blob.hits = 1u;
        t28_async_add64(&t28_async_useful_jobs, 1ull);
    } else {
        t28_async_ready_blob.hits += 1u;
    }
    t28_async_add64(&t28_async_hits, 1ull);
    t28_async_add64(&t28_async_saved_decode_us, t28_async_ready_blob.decode_us);
    t1 = b04_p2_now_us();
    t28_async_add64(&t28_async_take_us, t1 >= t0 ? t1 - t0 : 0ull);
    t28_async_spin_unlock();
    return 1;
}

int b04_t28_async_submit(const uint8_t *src, unsigned n, uint8_t *pix,
                         unsigned w, unsigned h, unsigned fmt, uint64_t decode_us)
{
    uint64_t pix_len64, copy_t0, copy_t1;
    uint32_t submit_gen;
    uint8_t *scopy;
    if (!b04_t28_async_enabled()) return 0;
    if (src == NULL || pix == NULL || n == 0u || w == 0u || h == 0u ||
        w > 4096u || h > 4096u)
        return 0;
    pix_len64 = (uint64_t)w * (uint64_t)h * 4ull;
    if ((uint64_t)w * (uint64_t)h > (4u << 20) ||
        pix_len64 == 0ull || pix_len64 > 0xFFFFFFFFull)
        return 0;
    if (decode_us < T28_ASYNC_MIN_DECODE_US) {
        t28_async_add64(&t28_async_skipped_threshold, 1ull);
        return 0;
    }
    t28_async_spin_lock();
    if (t28_async_stop) {
        t28_async_spin_unlock();
        return 0;
    }
    if (t28_async_ready_blob.valid) {
        int same = t28_async_ready_blob.gen == t28_async_ld32(&t28_async_gen) &&
                   t28_async_ready_blob.src_len == n &&
                   t28_async_ready_blob.src != NULL &&
                   memcmp(t28_async_ready_blob.src, src, n) == 0;
        if (same) {
            t28_async_spin_unlock();
            return 0;
        }
        t28_async_add64(&t28_async_skipped_ready, 1ull);
        t28_async_spin_unlock();
        return 0;
    }
    if (t28_async_copy_pending || t28_async_wait_blob.valid || t28_async_run_blob.valid) {
        t28_async_add64(&t28_async_skipped_busy, 1ull);
        t28_async_spin_unlock();
        return 0;
    }
    if (t28_async_alloc_bytes + (uint64_t)n + pix_len64 + pix_len64 >
        t28_async_budget) {
        t28_async_add64(&t28_async_skipped_budget, 1ull);
        t28_async_spin_unlock();
        return 0;
    }
    if (!t28_async_ensure_thread_locked()) {
        t28_async_add64(&t28_async_alloc_fail, 1ull);
        t28_async_spin_unlock();
        return 0;
    }
    submit_gen = t28_async_gen;
    t28_async_copy_pending = 1;
    t28_async_alloc_bytes += (uint64_t)n;
    if (t28_async_alloc_bytes > t28_async_peak_bytes)
        t28_async_peak_bytes = t28_async_alloc_bytes;
    t28_async_spin_unlock();

    copy_t0 = b04_p2_now_us();
#ifndef __SWITCH__
    if (t28_async_test_fail_alloc) scopy = NULL;
    else
#endif
        scopy = (uint8_t *)malloc(n);
    if (scopy == NULL) {
        t28_async_spin_lock();
        t28_async_alloc_bytes -= (uint64_t)n;
        t28_async_copy_pending = 0;
        t28_async_spin_unlock();
        t28_async_add64(&t28_async_alloc_fail, 1ull);
        return 0;
    }
    memcpy(scopy, src, n);
    copy_t1 = b04_p2_now_us();
    t28_async_add64(&t28_async_submit_copy_bytes, (uint64_t)n);
    t28_async_add64(&t28_async_submit_copy_us,
                    copy_t1 >= copy_t0 ? copy_t1 - copy_t0 : 0ull);

#ifndef __SWITCH__
    if (t28_async_test_copy_action == 1) b04_t28_async_cancel("copy");
    if (t28_async_test_copy_action == 2) b04_t28_async_shutdown();
#endif
    t28_async_spin_lock();
    t28_async_alloc_bytes -= (uint64_t)n;
    t28_async_copy_pending = 0;
    if (t28_async_stop || submit_gen != t28_async_gen) {
        free(scopy);
        t28_async_spin_unlock();
        return 0; /* pix is still owned by the caller. */
    }
    if (t28_async_ready_blob.valid || t28_async_wait_blob.valid ||
        t28_async_run_blob.valid ||
        t28_async_alloc_bytes + (uint64_t)n + pix_len64 + pix_len64 >
            t28_async_budget) {
        int ready = t28_async_ready_blob.valid ? 1 : 0;
        int busy = (t28_async_wait_blob.valid || t28_async_run_blob.valid) ? 1 : 0;
        t28_async_spin_unlock();
        free(scopy);
        if (ready) t28_async_add64(&t28_async_skipped_ready, 1ull);
        else if (busy) t28_async_add64(&t28_async_skipped_busy, 1ull);
        else t28_async_add64(&t28_async_skipped_budget, 1ull);
        return 0;
    }
    memset(&t28_async_wait_blob, 0, sizeof(t28_async_wait_blob));
    t28_async_wait_blob.valid = 1;
    t28_async_wait_blob.gen = t28_async_ld32(&t28_async_gen);
    t28_async_wait_blob.src = scopy;
    t28_async_wait_blob.src_len = (uint32_t)n;
    t28_async_wait_blob.pix = pix;
    t28_async_wait_blob.pix_len = (uint32_t)pix_len64;
    t28_async_wait_blob.w = w;
    t28_async_wait_blob.h = h;
    t28_async_wait_blob.fmt = fmt;
    t28_async_wait_blob.decode_us = decode_us;
    t28_async_wait_blob.seq = ++t28_async_seq;
    t28_async_alloc_bytes += (uint64_t)n + pix_len64;
    if (t28_async_alloc_bytes > t28_async_peak_bytes)
        t28_async_peak_bytes = t28_async_alloc_bytes;
    t28_async_add64(&t28_async_submitted, 1ull);
    t28_async_spin_unlock();
    return 1;
}

void b04_t28_async_report(void)
{
    char line[1024];
    if (t28_async_reported || !b04_t28_async_enabled()) return;
    t28_async_reported = 1;
    snprintf(line, sizeof(line),
             "T28_ASYNC_REPORT threshold_us=%llu budget=%llu submitted=%llu "
             "prepared=%llu hits=%llu useful_jobs=%llu useless_jobs=%llu "
             "skipped_threshold=%llu skipped_ready=%llu skipped_busy=%llu "
             "skipped_budget=%llu alloc_fail=%llu take_alloc_fail=%llu "
             "wrong_source=%llu cancelled_wait=%llu cancelled_run=%llu "
             "cancelled_ready=%llu saved_decode_est_us=%llu take_us=%llu "
             "submit_copy_bytes=%llu submit_copy_us=%llu bg_jobs=%llu "
             "bg_cpu_us=%llu bg_cpu_ok=%llu bg_wall_us=%llu bg_copy_bytes=%llu "
             "peak_bytes=%llu live_bytes=%llu thread_created=%d "
             "thread_alive=%d joined_clean=%d",
             (unsigned long long)T28_ASYNC_MIN_DECODE_US,
             (unsigned long long)t28_async_budget,
             (unsigned long long)t28_async_ld64(&t28_async_submitted),
             (unsigned long long)t28_async_ld64(&t28_async_prepared),
             (unsigned long long)t28_async_ld64(&t28_async_hits),
             (unsigned long long)t28_async_ld64(&t28_async_useful_jobs),
             (unsigned long long)t28_async_ld64(&t28_async_useless_jobs),
             (unsigned long long)t28_async_ld64(&t28_async_skipped_threshold),
             (unsigned long long)t28_async_ld64(&t28_async_skipped_ready),
             (unsigned long long)t28_async_ld64(&t28_async_skipped_busy),
             (unsigned long long)t28_async_ld64(&t28_async_skipped_budget),
             (unsigned long long)t28_async_ld64(&t28_async_alloc_fail),
             (unsigned long long)t28_async_ld64(&t28_async_take_alloc_fail),
             (unsigned long long)t28_async_ld64(&t28_async_wrong_source),
             (unsigned long long)t28_async_ld64(&t28_async_cancelled_waiting),
             (unsigned long long)t28_async_ld64(&t28_async_cancelled_running),
             (unsigned long long)t28_async_ld64(&t28_async_cancelled_ready),
             (unsigned long long)t28_async_ld64(&t28_async_saved_decode_us),
             (unsigned long long)t28_async_ld64(&t28_async_take_us),
             (unsigned long long)t28_async_ld64(&t28_async_submit_copy_bytes),
             (unsigned long long)t28_async_ld64(&t28_async_submit_copy_us),
             (unsigned long long)t28_async_ld64(&t28_async_bg_jobs),
             (unsigned long long)t28_async_ld64(&t28_async_bg_cpu_us),
             (unsigned long long)t28_async_ld64(&t28_async_bg_cpu_ok),
             (unsigned long long)t28_async_ld64(&t28_async_bg_wall_us),
             (unsigned long long)t28_async_ld64(&t28_async_bg_copy_bytes),
             (unsigned long long)t28_async_peak_bytes,
             (unsigned long long)t28_async_alloc_bytes,
             t28_async_thread_created, t28_async_thread_alive,
             t28_async_joined_clean);
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
}

#ifndef __SWITCH__
static void t28_async_test_reset(void)
{
    T28AsyncBlob *blobs[3] = { &t28_async_wait_blob, &t28_async_run_blob,
                               &t28_async_ready_blob };
    unsigned i;
    t28_async_test_hold = 0;
    t28_async_test_pause_running = 0;
    t28_async_test_running_seen = 0;
    t28_async_test_fail_alloc = 0;
    b04_t28_async_shutdown();
    t28_async_spin_lock();
    for (i = 0u; i < 3u; ++i) memset(blobs[i], 0, sizeof(*blobs[i]));
    t28_async_alloc_bytes = 0ull;
    if (!t28_async_test_accumulate) t28_async_peak_bytes = 0ull;
    t28_async_budget = T28_ASYNC_DEFAULT_BUDGET;
    t28_async_seq = 0ull;
    t28_async_gen = 1u;
    t28_async_stop = 0;
    if (!t28_async_test_accumulate) {
        t28_async_submitted = t28_async_prepared = t28_async_hits = 0ull;
        t28_async_useful_jobs = t28_async_useless_jobs = 0ull;
        t28_async_skipped_threshold = t28_async_skipped_ready = 0ull;
        t28_async_skipped_busy = t28_async_skipped_budget = 0ull;
        t28_async_alloc_fail = t28_async_cancelled_waiting = 0ull;
        t28_async_cancelled_running = t28_async_cancelled_ready = 0ull;
        t28_async_wrong_source = t28_async_take_alloc_fail = 0ull;
        t28_async_take_us = t28_async_submit_copy_bytes = 0ull;
        t28_async_submit_copy_us = t28_async_saved_decode_us = 0ull;
        t28_async_bg_cpu_us = t28_async_bg_wall_us = t28_async_bg_copy_bytes = 0ull;
        t28_async_bg_cpu_ok = t28_async_bg_jobs = 0ull;
        t28_async_joined_clean = 0;
    }
    t28_async_thread_created = 0;
    t28_async_thread_alive = 0;
    t28_async_spin_unlock();
}

static int t28_async_wait_prepared(uint64_t target, unsigned timeout_ms)
{
    unsigned i;
    for (i = 0u; i < timeout_ms; ++i) {
        if (t28_async_ld64(&t28_async_prepared) >= target) return 1;
        t28_async_sleep_ms(1u);
    }
    return t28_async_ld64(&t28_async_prepared) >= target;
}

static int t28_async_wait_running_seen(unsigned timeout_ms)
{
    unsigned i;
    for (i = 0u; i < timeout_ms; ++i) {
        if (t28_async_test_running_seen) return 1;
        t28_async_sleep_ms(1u);
    }
    return t28_async_test_running_seen;
}

static int t28_async_wait_idle(unsigned timeout_ms)
{
    unsigned i;
    for (i = 0u; i < timeout_ms; ++i) {
        int busy;
        t28_async_spin_lock();
        busy = t28_async_wait_blob.valid || t28_async_run_blob.valid;
        t28_async_spin_unlock();
        if (!busy) return 1;
        t28_async_sleep_ms(1u);
    }
    return 0;
}

int b04_t28_async_selftest(void)
{
    int saved_mode = t28_async_mode;
    int ok = 1, cases = 0;
    uint8_t *ref = NULL, *pix = NULL, *pix2 = NULL, *bad = NULL;
    unsigned rw = 0, rh = 0, rf = 0;
    uint8_t *copied = NULL;
    unsigned cw = 0, ch = 0, cf = 0;
    uint64_t base_prep, t0, t1;

    t28_async_test_accumulate = 0;
    t28_async_mode = 1;
    t28_async_test_reset();
    t28_async_test_accumulate = 1;

    /* 1. Production sequence: first miss decodes the reference fixture; the
     *    transferred pixels are prepared off-thread; the next same-source call
     *    validates full bytes and returns a fresh full-BGRA copy. */
    if (!b04_natimg_decode_stb(t27_fix_jpg_large, T27_FIX_JPG_LARGE_LEN,
                               &ref, &rw, &rh, &rf)) ok = 0;
    if (ok) {
        int hit0 = b04_t28_async_try_take(t27_fix_jpg_large,
                                          T27_FIX_JPG_LARGE_LEN,
                                          &pix, &cw, &ch, &cf);
        if (hit0 != 0) ok = 0; /* first use is never ready */
        cases++;
        if (ok) {
            int dec = b04_natimg_decode_stb(t27_fix_jpg_large,
                                            T27_FIX_JPG_LARGE_LEN,
                                            &pix, &cw, &ch, &cf);
            if (!dec || cw != rw || ch != rh || cf != rf ||
                memcmp(pix, ref, (size_t)rw * rh * 4u) != 0) ok = 0;
            if (ok) {
                if (!b04_t28_async_submit(t27_fix_jpg_large,
                                          T27_FIX_JPG_LARGE_LEN, pix,
                                          cw, ch, cf, 300000ull)) {
                    ok = 0;
                    free(pix);
                }
                pix = NULL; /* ownership transferred */
            }
            base_prep = t28_async_ld64(&t28_async_prepared);
            if (ok && !t28_async_wait_prepared(1ull, 2000u)) ok = 0;
            if (ok) {
                uint8_t *got = NULL;
                unsigned gw = 0, gh = 0, gf = 0;
                if (!b04_t28_async_try_take(t27_fix_jpg_large,
                                            T27_FIX_JPG_LARGE_LEN,
                                            &got, &gw, &gh, &gf)) ok = 0;
                if (ok) {
                    if (gw != rw || gh != rh || gf != rf ||
                        memcmp(got, ref, (size_t)rw * rh * 4u) != 0) ok = 0;
                    /* row-stride check: every row at y*w*4 matches reference */
                    if (ok) {
                        unsigned y;
                        for (y = 0u; y < rh; ++y) {
                            if (memcmp(got + (size_t)y * rw * 4u,
                                       ref + (size_t)y * rw * 4u,
                                       (size_t)rw * 4u) != 0) { ok = 0; break; }
                        }
                    }
                    free(got);
                }
                cases++;
            }
            (void)base_prep;
        }
    }
    if (t28_async_ld64(&t28_async_hits) != 1ull || t28_async_ld64(&t28_async_useful_jobs) != 1ull)
        ok = 0;

    /* 2. Wrong source (same length, different byte) must not hit or mutate
     *    the ready entry; the correct source still hits afterwards. */
    if (ok) {
        bad = (uint8_t *)malloc(T27_FIX_JPG_LARGE_LEN);
        if (bad == NULL) ok = 0;
        else {
            memcpy(bad, t27_fix_jpg_large, T27_FIX_JPG_LARGE_LEN);
            bad[T27_FIX_JPG_LARGE_LEN / 2u] ^= 0x5Au;
            if (b04_t28_async_try_take(bad, T27_FIX_JPG_LARGE_LEN,
                                       &copied, &cw, &ch, &cf)) ok = 0;
            if (t28_async_ld64(&t28_async_wrong_source) == 0ull) ok = 0;
            /* take-copy allocation failure: returns 0, ready stays intact */
            {
                uint64_t ta0 = t28_async_ld64(&t28_async_take_alloc_fail);
                t28_async_test_fail_alloc = 1;
                if (b04_t28_async_try_take(t27_fix_jpg_large,
                                           T27_FIX_JPG_LARGE_LEN,
                                           &copied, &cw, &ch, &cf)) ok = 0;
                t28_async_test_fail_alloc = 0;
                if (t28_async_ld64(&t28_async_take_alloc_fail) <= ta0) ok = 0;
            }
            if (!b04_t28_async_try_take(t27_fix_jpg_large,
                                        T27_FIX_JPG_LARGE_LEN,
                                        &copied, &cw, &ch, &cf)) ok = 0;
            if (ok && (cw != rw || ch != rh || cf != rf ||
                       memcmp(copied, ref, (size_t)rw * rh * 4u) != 0)) ok = 0;
            free(copied); copied = NULL;
            free(bad); bad = NULL;
            cases++;
        }
    }
    /* decode failure: a corrupted source must fail exactly like the original
     * decoder and must not consume or damage the ready entry */
    if (ok) {
        uint8_t *badimg = (uint8_t *)malloc(T27_FIX_JPG_SMALL_LEN);
        if (badimg == NULL) ok = 0;
        else {
            uint8_t *r = NULL;
            unsigned bw = 0, bh = 0, bf = 0;
            memcpy(badimg, t27_fix_jpg_small, T27_FIX_JPG_SMALL_LEN);
            badimg[0] ^= 0xFFu; badimg[1] ^= 0xFFu;
            if (b04_natimg_decode_stb(badimg, T27_FIX_JPG_SMALL_LEN,
                                      &r, &bw, &bh, &bf) != 0) ok = 0;
            free(r);
            if (!b04_t28_async_try_take(t27_fix_jpg_large,
                                        T27_FIX_JPG_LARGE_LEN,
                                        &copied, &cw, &ch, &cf)) ok = 0;
            if (ok && (cw != rw || ch != rh || cf != rf ||
                       memcmp(copied, ref, (size_t)rw * rh * 4u) != 0)) ok = 0;
            free(copied); copied = NULL;
            free(badimg);
            cases++;
        }
    }

    /* 3. Not ready / timeout fallback: hold the worker, submit, immediately
     *    try_take must return 0 without waiting; release and hit later. */
    t28_async_test_reset();
    t28_async_test_hold = 1;
    if (!b04_natimg_decode_stb(t27_fix_jpg_small, T27_FIX_JPG_SMALL_LEN,
                               &pix, &cw, &ch, &cf)) ok = 0;
    if (ok) {
        if (!b04_t28_async_submit(t27_fix_jpg_small, T27_FIX_JPG_SMALL_LEN,
                                  pix, cw, ch, cf, 250000ull)) {
            ok = 0; free(pix);
        }
        pix = NULL;
        t0 = b04_p2_now_us();
        copied = NULL;
        if (b04_t28_async_try_take(t27_fix_jpg_small, T27_FIX_JPG_SMALL_LEN,
                                   &copied, &cw, &ch, &cf)) ok = 0;
        t1 = b04_p2_now_us();
        if (t1 - t0 > 50000ull) ok = 0; /* must not wait for the worker */
        free(copied); copied = NULL;
        if (t28_async_ld64(&t28_async_skipped_busy) != 0ull) ok = 0;
        base_prep = t28_async_ld64(&t28_async_prepared);
        t28_async_test_hold = 0;
        if (!t28_async_wait_prepared(base_prep + 1ull, 2000u)) ok = 0;
        if (ok && !b04_t28_async_try_take(t27_fix_jpg_small,
                                          T27_FIX_JPG_SMALL_LEN,
                                          &copied, &cw, &ch, &cf)) ok = 0;
        free(copied); copied = NULL;
        cases++;
    }

    /* 4. Queue full: one job held, second submission rejected, rejected pix
     *    stays caller-owned; no leak after shutdown. */
    t28_async_test_reset();
    t28_async_test_hold = 1;
    if (!b04_natimg_decode_stb(t27_fix_jpg_large, T27_FIX_JPG_LARGE_LEN,
                               &ref, &rw, &rh, &rf)) ok = 0;
    if (ok) {
        uint8_t *p1 = (uint8_t *)malloc((size_t)rw * rh * 4u);
        uint8_t *p2 = (uint8_t *)malloc((size_t)rw * rh * 4u);
        if (p1 == NULL || p2 == NULL) ok = 0;
        if (ok) {
            memcpy(p1, ref, (size_t)rw * rh * 4u);
            memcpy(p2, ref, (size_t)rw * rh * 4u);
            if (!b04_t28_async_submit(t27_fix_jpg_large, T27_FIX_JPG_LARGE_LEN,
                                      p1, rw, rh, rf, 300000ull)) {
                ok = 0; free(p1);
            }
            p1 = NULL;
            if (b04_t28_async_submit(t27_fix_jpg_large, T27_FIX_JPG_LARGE_LEN,
                                     p2, rw, rh, rf, 300001ull)) {
                ok = 0; free(p2); /* should not be accepted */
            } else {
                free(p2); /* caller still owns rejected buffer */
            }
            if (t28_async_ld64(&t28_async_skipped_busy) == 0ull) ok = 0;
            {
                uint64_t bp = t28_async_ld64(&t28_async_prepared);
                t28_async_test_hold = 0;
                if (!t28_async_wait_prepared(bp + 1ull, 2000u)) ok = 0;
            }
        } else {
            free(p1); free(p2);
        }
        cases++;
    }

    /* 5. Cancel while ready: ready freed, gen bumped, old source misses,
     *    new submission works; counted as a cancelled/unused job. */
    base_prep = t28_async_ld64(&t28_async_prepared);
    b04_t28_async_cancel("scene");
    if (t28_async_ld64(&t28_async_cancelled_ready) == 0ull) ok = 0;
    copied = NULL;
    if (b04_t28_async_try_take(t27_fix_jpg_large, T27_FIX_JPG_LARGE_LEN,
                               &copied, &cw, &ch, &cf)) ok = 0;
    free(copied); copied = NULL;
    if (t28_async_ld64(&t28_async_prepared) != base_prep) ok = 0;
    cases++;

    /* 6. Running cancel / late discard: worker paused inside the running
     *    lease; cancel bumps generation; release; result must be discarded
     *    and the worker frees its lease. */
    t28_async_test_reset();
    {
        uint64_t prep0 = t28_async_ld64(&t28_async_prepared);
        uint64_t cr0 = t28_async_ld64(&t28_async_cancelled_running);
        t28_async_test_hold = 1;
        t28_async_test_pause_running = 1;
        if (!b04_natimg_decode_stb(t27_fix_png_rgb, T27_FIX_PNG_RGB_LEN,
                                   &ref, &rw, &rh, &rf)) ok = 0;
        {
            uint8_t *p1 = (uint8_t *)malloc((size_t)rw * rh * 4u);
            if (p1 == NULL) ok = 0;
            else {
                memcpy(p1, ref, (size_t)rw * rh * 4u);
                if (!b04_t28_async_submit(t27_fix_png_rgb, T27_FIX_PNG_RGB_LEN,
                                          p1, rw, rh, rf, 300000ull)) {
                    ok = 0; free(p1);
                }
                t28_async_test_hold = 0;
                if (!t28_async_wait_running_seen(2000u)) ok = 0;
                b04_t28_async_cancel("running");
                t28_async_test_pause_running = 0;
                if (!t28_async_wait_idle(2000u)) ok = 0;
                if (t28_async_ld64(&t28_async_prepared) != prep0) ok = 0;
                if (t28_async_ld64(&t28_async_cancelled_running) <= cr0) ok = 0;
                if (t28_async_alloc_bytes != 0ull) ok = 0;
            }
        }
        cases++;
    }
    t28_async_test_pause_running = 0;

    /* 7. Budget / allocation failure: both submission-side source copy and
     *    worker-side pixel copy failures fall back without leaks. */
    t28_async_test_reset();
    if (!b04_natimg_decode_stb(t27_fix_png_rgb, T27_FIX_PNG_RGB_LEN,
                               &pix, &cw, &ch, &cf)) ok = 0;
    if (pix != NULL) {
        uint8_t *keep = pix;
        uint64_t sb0 = t28_async_ld64(&t28_async_skipped_budget);
        uint64_t af0 = t28_async_ld64(&t28_async_alloc_fail);
        t28_async_budget = 0ull;
        if (b04_t28_async_submit(t27_fix_png_rgb, T27_FIX_PNG_RGB_LEN,
                                 pix, cw, ch, cf, 300000ull)) ok = 0;
        if (t28_async_ld64(&t28_async_skipped_budget) <= sb0) ok = 0;
        t28_async_budget = T28_ASYNC_DEFAULT_BUDGET;
        t28_async_test_fail_alloc = 1;
        if (b04_t28_async_submit(t27_fix_png_rgb, T27_FIX_PNG_RGB_LEN,
                                 pix, cw, ch, cf, 300000ull)) ok = 0;
        t28_async_test_fail_alloc = 0;
        if (t28_async_ld64(&t28_async_alloc_fail) <= af0) ok = 0;
        pix = NULL;
        free(keep);
        cases++;
    }
    {
        /* worker pixel-allocation failure: submit with the worker held so it
         * succeeds, then force the worker's independent-copy malloc to fail */
        uint8_t *p = (uint8_t *)malloc((size_t)256u * 256u * 4u);
        static uint8_t fake_src[128];
        uint64_t prep0 = t28_async_ld64(&t28_async_prepared);
        uint64_t af0 = t28_async_ld64(&t28_async_alloc_fail);
        if (p == NULL) ok = 0;
        else {
            memset(p, 0x3Cu, (size_t)256u * 256u * 4u);
            memset(fake_src, 0x11, sizeof(fake_src));
            t28_async_test_hold = 1;
            if (!b04_t28_async_submit(fake_src, sizeof(fake_src), p,
                                      256u, 256u, 1u, 300000ull)) {
                ok = 0; free(p);
            }
            t28_async_test_fail_alloc = 1;
            t28_async_test_hold = 0;
            if (!t28_async_wait_idle(2000u)) ok = 0;
            if (t28_async_ld64(&t28_async_prepared) != prep0) ok = 0;
            if (t28_async_ld64(&t28_async_alloc_fail) <= af0) ok = 0;
            t28_async_test_fail_alloc = 0;
        }
        cases++;
    }

    /* Cancellation / shutdown between allocation and publication must
     * reject the transfer, leaving the pixel buffer with the submitter. */
    for (int action = 1; action <= 2; ++action) {
        static const uint8_t src[4] = { 11, 33, 44, 55 };
        uint8_t *p = (uint8_t *)calloc(1, 16);
        t28_async_test_reset();
        t28_async_test_copy_action = action;
        if (p == NULL || b04_t28_async_submit(src, 4, p, 2, 2, 1, 300000ull))
            ok = 0;
        else free(p);
        t28_async_test_copy_action = 0;
        if (t28_async_alloc_bytes || t28_async_copy_pending ||
            t28_async_wait_blob.valid || t28_async_ready_blob.valid) ok = 0;
        cases++;
    }
    /* Simulate a join timeout. No handle or running job can be reclaimed
     * before the successful retry, even if the worker is about to exit. */
    t28_async_test_reset();
    {
        static const uint8_t src[4] = { 1, 2, 3, 4 };
        uint8_t *p = (uint8_t *)calloc(1, 16);
        if (!p || !b04_t28_async_submit(src, 4, p, 2, 2, 1, 300000ull)) {
            free(p); ok = 0;
        } else {
            t28_async_test_join_timeout = 1;
            b04_t28_async_shutdown();
            if (!t28_async_thread_created || !t28_async_thread || t28_async_joined_clean)
                ok = 0;
            t28_async_test_join_timeout = 0;
            b04_t28_async_shutdown();
            if (t28_async_thread_created || t28_async_thread || !t28_async_joined_clean ||
                t28_async_alloc_bytes) ok = 0;
        }
        cases++;
    }
    /* 8. Shutdown/exit while ready+running: worker joined, live bytes 0,
     *    subsequent submit/take are no-ops. */
    t28_async_test_reset();
    if (!b04_natimg_decode_stb(t27_fix_jpg_small, T27_FIX_JPG_SMALL_LEN,
                               &pix, &cw, &ch, &cf)) ok = 0;
    if (pix != NULL) {
        uint64_t bp = t28_async_ld64(&t28_async_prepared);
        if (!b04_t28_async_submit(t27_fix_jpg_small, T27_FIX_JPG_SMALL_LEN,
                                  pix, cw, ch, cf, 250000ull)) {
            ok = 0; free(pix);
        }
        pix = NULL;
        if (!t28_async_wait_prepared(bp + 1ull, 2000u)) ok = 0;
        b04_t28_async_shutdown();
        t28_async_spin_lock();
        if (t28_async_alloc_bytes != 0ull || t28_async_thread_created != 0 ||
            t28_async_joined_clean == 0 || t28_async_ready_blob.valid ||
            t28_async_wait_blob.valid || t28_async_run_blob.valid) ok = 0;
        t28_async_spin_unlock();
    }
    {
        static const uint8_t tiny_src[64] = {1};
        uint8_t *tiny_pix = (uint8_t *)malloc(64u * 64u * 4u);
        if (tiny_pix == NULL) ok = 0;
        else {
            memset(tiny_pix, 0x7Eu, 64u * 64u * 4u);
            if (b04_t28_async_submit(tiny_src, sizeof(tiny_src), tiny_pix,
                                     64u, 64u, 1u, 300000ull)) {
                ok = 0; /* shutdown must reject new work; keep ownership safe */
            } else {
                free(tiny_pix);
            }
        }
    }
    cases++;

    /* 9. Marker default-off path: with no env/marker, gate stays off and
     *    shutdown leaves zero thread/bytes. */
    t28_async_mode = -1;
    {
        int off = b04_t28_async_enabled() == 0 ? 1 : 0;
        b04_t28_async_shutdown();
        if (!off || t28_async_thread_created != 0 || t28_async_alloc_bytes != 0ull)
            ok = 0;
    }
    cases++;
    (void)pix2;
    (void)copied;
    fprintf(stderr,
            "T28_ASYNC_SELFTEST ok=%d cases=%u submitted=%llu prepared=%llu "
            "hits=%llu useful=%llu useless=%llu cancelled_wait=%llu "
            "cancelled_run=%llu cancelled_ready=%llu wrong_source=%llu "
            "alloc_fail=%llu skipped_busy=%llu skipped_budget=%llu "
            "peak_bytes=%llu live_bytes=%llu bg_jobs=%llu bg_cpu_us=%llu "
            "bg_cpu_ok=%llu bg_wall_us=%llu bg_copy_bytes=%llu "
            "saved_decode_est_us=%llu take_us=%llu submit_copy_bytes=%llu "
            "submit_copy_us=%llu joined_clean=%d\n",
            ok, (unsigned)cases,
            (unsigned long long)t28_async_ld64(&t28_async_submitted),
            (unsigned long long)t28_async_ld64(&t28_async_prepared),
            (unsigned long long)t28_async_ld64(&t28_async_hits),
            (unsigned long long)t28_async_ld64(&t28_async_useful_jobs),
            (unsigned long long)t28_async_ld64(&t28_async_useless_jobs),
            (unsigned long long)t28_async_ld64(&t28_async_cancelled_waiting),
            (unsigned long long)t28_async_ld64(&t28_async_cancelled_running),
            (unsigned long long)t28_async_ld64(&t28_async_cancelled_ready),
            (unsigned long long)t28_async_ld64(&t28_async_wrong_source),
            (unsigned long long)t28_async_ld64(&t28_async_alloc_fail),
            (unsigned long long)t28_async_ld64(&t28_async_skipped_busy),
            (unsigned long long)t28_async_ld64(&t28_async_skipped_budget),
            (unsigned long long)t28_async_peak_bytes,
            (unsigned long long)t28_async_alloc_bytes,
            (unsigned long long)t28_async_ld64(&t28_async_bg_jobs),
            (unsigned long long)t28_async_ld64(&t28_async_bg_cpu_us),
            (unsigned long long)t28_async_ld64(&t28_async_bg_cpu_ok),
            (unsigned long long)t28_async_ld64(&t28_async_bg_wall_us),
            (unsigned long long)t28_async_ld64(&t28_async_bg_copy_bytes),
            (unsigned long long)t28_async_ld64(&t28_async_saved_decode_us),
            (unsigned long long)t28_async_ld64(&t28_async_take_us),
            (unsigned long long)t28_async_ld64(&t28_async_submit_copy_bytes),
            (unsigned long long)t28_async_ld64(&t28_async_submit_copy_us),
            t28_async_joined_clean);
    fflush(stderr);
    t28_async_test_accumulate = 0;
    t28_async_mode = saved_mode;
    t28_async_test_reset();
    (void)ref;
    return ok;
}
#endif /* !__SWITCH__ */

#endif /* B04_T28_ASYNC_INC */
