/* PLANB T29-A host fixture: compiles the real host/gpu/t15_resident.inc
 * against a small deko3d test double. No game data, no emulator, no OS or
 * device state. It counts staged source bytes, generation/byte-compare hits,
 * queue-double flush calls/bytes/fence waits, and checks staged/canvas bytes
 * against a direct source oracle. */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "t15_resident.h"
#include "../s11_api.h"
/* This standalone fake has no game telemetry sink. The fixture oracle
 * checks canvas bytes and counters, independently of S11 route receipts. */
static void b04_s11_stamp(unsigned seq,unsigned kind,uint64_t v)
{(void)seq;(void)kind;(void)v;}
static void s11_full(unsigned seq){(void)seq;}

/* ---------- fake deko3d objects and accounting ---------- */
typedef struct FakeBlock {
    uint8_t *cpu;
    uint32_t size;
    uint32_t flags;
    struct FakeBlock *next;
} *DkMemBlock;
typedef struct FakeCmd { int used; struct { uint64_t addr; uint32_t size; } bind[4]; } *DkCmdBuf;
typedef struct FakeQueue { int error; } *DkQueue;
typedef struct FakeShader { int valid; } DkShader;
typedef struct FakeFence { int signaled; } DkFence;
typedef struct FakeUEvent { uint64_t x; } UEvent;
typedef int DkResult;
enum { DkResult_Success = 0, DkResult_Timeout = 1, DkResult_Failure = 2 };
enum { DkMemBlockFlags_CpuCached = 1u, DkMemBlockFlags_CpuUncached = 2u, DkMemBlockFlags_GpuCached = 4u };
enum { DkStageFlag_Compute = 1, DkStage_Compute = 1, DkBarrier_Full = 1, DkInvalidateFlags_L2Cache = 1 };
#define MODULE(i,name) ((const DkShader *)NULL)

typedef int Mutex;
static void mutexInit(Mutex *m) { *m = 0; }
static void mutexLock(Mutex *m) { (void)m; }
static void mutexUnlock(Mutex *m) { (void)m; }
static uint64_t armGetSystemTick(void) { static uint64_t t; return ++t; }
static void waitSingle(int x, uint64_t ns) { (void)x; (void)ns; }
static int waiterForUEvent(UEvent *e) { (void)e; return 0; }
static void ueventSignal(UEvent *e) { (void)e; }

typedef struct {
    DkQueue q;
    const DkShader *shader;
    DkMemBlock mem[4];
} Replay;
typedef struct {
    DkMemBlock upload;
    DkFence done, compute_done;
    atomic_uint state;
    bool busy, overlay, wide, gpu_direct;
    uint32_t seq, guest_seq, content;
    uint64_t copy_ticks, pub_tick;
} FrameSlot;
static struct {
    Replay replay;
    FrameSlot slot[3];
    uint32_t serial;
    atomic_bool game;
    atomic_uint published, drops;
} g;
static atomic_flag writer = ATOMIC_FLAG_INIT;
static bool t14_gpu_fifo;
static UEvent t14_gpu_free;
static atomic_uint t14_gpu_waiting;
enum { W=1024, H=576, NSLOT=3 };
enum { FREE_SLOT=0, WRITING=1, READY=2, HELD=3 };

static struct FakeBlock *fake_blocks;
static struct FakeQueue fake_queue_obj = {0};
static struct FakeShader fake_shader_obj = {1};
static struct FakeCmd fake_cmd_obj;
static int fake_cmd_count;
static struct FakeCmd fake_cmds[8];
static uint64_t fake_flush_calls, fake_flush_bytes;
static uint64_t fake_fence_signals, fake_fence_waits;
static int fail_flush_at = -1;   /* operation-relative flush call index */
static int fail_wait_at = -1;    /* operation-relative fence wait index */
static int fake_queue_error;
static int fake_armed, fake_arm_calls, fake_disarm_calls;

static char fake_evidence[32][192];
static unsigned fake_evidence_n;
static void b04_sw_evidence(const char *s)
{
    if (fake_evidence_n < 32u) {
        snprintf(fake_evidence[fake_evidence_n], sizeof(fake_evidence[0]), "%s", s ? s : "");
    }
    ++fake_evidence_n;
}
void b04_sw_gpu_waited(uint64_t since, bool timeout) { (void)since; (void)timeout; }
int b04_t25_gpu_enabled(void) { return 0; }
void b04_t15_arm_canvas_pages(uint32_t va, uint32_t bytes)
{ (void)va; (void)bytes; ++fake_arm_calls; fake_armed = 1; }
void b04_t15_disarm_canvas_pages(void)
{ ++fake_disarm_calls; fake_armed = 0; }

/* Fake immutable allocation table for source generation. */
typedef struct { const uint8_t *base; uint32_t bytes; uint32_t idx; uint32_t gen; } FakeAlloc;
static FakeAlloc fake_allocs[64];
static unsigned fake_alloc_n;
static void fake_alloc_add(const uint8_t *base, uint32_t bytes, uint32_t idx, uint32_t gen)
{
    if (fake_alloc_n < 64u) {
        fake_allocs[fake_alloc_n++] = (FakeAlloc){base, bytes, idx, gen};
    }
}
uint32_t b04_t15_src_gen(const void *host_ptr, uint32_t *out_alloc_idx)
{
    if (out_alloc_idx) *out_alloc_idx = 0u;
    if (!host_ptr) return 0u;
    uintptr_t p = (uintptr_t)host_ptr;
    for (unsigned i = 0; i < fake_alloc_n; ++i) {
        uintptr_t b = (uintptr_t)fake_allocs[i].base;
        if (!fake_allocs[i].idx || !fake_allocs[i].gen) continue;
        if (p >= b && p - b < fake_allocs[i].bytes) {
            if (out_alloc_idx) *out_alloc_idx = fake_allocs[i].idx;
            return fake_allocs[i].gen;
        }
    }
    return 0u;
}

static DkMemBlock block(uint32_t size, uint32_t flags)
{
    struct FakeBlock *b = (struct FakeBlock *)calloc(1, sizeof(*b));
    if (!b) return NULL;
    b->size = size;
    b->flags = flags;
    b->cpu = (uint8_t *)calloc(1, size ? size : 1u);
    if (!b->cpu) { free(b); return NULL; }
    b->next = fake_blocks;
    fake_blocks = b;
    return b;
}
static DkCmdBuf cmd_buffer(void)
{
    if (fake_cmd_count >= (int)(sizeof(fake_cmds)/sizeof(fake_cmds[0]))) return NULL;
    memset(&fake_cmds[fake_cmd_count], 0, sizeof(fake_cmds[0]));
    return &fake_cmds[fake_cmd_count++];
}
static uint32_t dkMemBlockGetSize(DkMemBlock b) { return b ? b->size : 0u; }
static void *dkMemBlockGetCpuAddr(DkMemBlock b) { return b ? b->cpu : NULL; }
static uint64_t dkMemBlockGetGpuAddr(DkMemBlock b) { return b ? (uint64_t)(uintptr_t)b->cpu : 0u; }
static DkResult dkMemBlockFlushCpuCache(DkMemBlock b, uint32_t off, uint32_t bytes)
{
    (void)b; (void)off;
    if (fail_flush_at >= 0 && fake_flush_calls == (uint64_t)fail_flush_at) {
        ++fake_flush_calls;
        return DkResult_Failure;
    }
    ++fake_flush_calls;
    fake_flush_bytes += bytes;
    return DkResult_Success;
}
static uint8_t *fake_from_gpu(uint64_t addr)
{
    for (struct FakeBlock *b = fake_blocks; b; b = b->next) {
        uint64_t base = (uint64_t)(uintptr_t)b->cpu;
        if (addr >= base && addr - base < b->size) return b->cpu + (addr - base);
    }
    return NULL;
}
static void fake_dispatch(DkCmdBuf c)
{
    /* SSBO bindings: 0=batch, 1=pool, 2=canvas-in, 3=canvas-out. */
    if (!c) return;
    uint64_t a0 = c->bind[0].addr, a1 = c->bind[1].addr;
    uint64_t a2 = c->bind[2].addr, a3 = c->bind[3].addr;
    uint8_t *pb = (uint8_t *)fake_from_gpu(a0);
    uint8_t *pool = (uint8_t *)fake_from_gpu(a1);
    uint8_t *cin = (uint8_t *)fake_from_gpu(a2);
    uint8_t *cout = (uint8_t *)fake_from_gpu(a3);
    if (!pb || !pool || !cin || !cout) return;
    memcpy(cout, cin, (size_t)W * H * 4u);
    Batch *batch = (Batch *)pb;
    const uint32_t *p32 = (const uint32_t *)pool;
    uint32_t *out = (uint32_t *)cout;
    for (uint32_t layer = 0; layer < batch->layers; ++layer) {
        for (unsigned y = 0; y < H; ++y) {
            const GpuRow *r = &batch->row[layer][y];
            if (!r->mode) continue;
            uint32_t op = r->mode & 255u;
            uint32_t *dst = out + y * W + r->x;
            if (op == ZERO32) {
                memset(dst, 0, (size_t)r->count * 4u);
                continue;
            }
            if (op == COPY32) {
                for (uint32_t i = 0; i < r->count; ++i) {
                    uint32_t ph = r->phase + i * r->step;
                    uint32_t col = ph >> 16;
                    dst[i] = p32[r->base + col];
                }
                continue;
            }
            if (op == T11_BILERP_PAIR) {
                /* Deterministic test double, not GLSL: combine both planes. */
                for (uint32_t i = 0; i < r->count; ++i) {
                    uint32_t ph = r->phase + i * r->step;
                    uint32_t col = ph >> 16;
                    dst[i] = p32[r->base + col] ^ p32[r->aux + col];
                }
                continue;
            }
            /* Other modes are outside this cache-fixture's oracle. */
        }
    }
}
static void dkCmdBufClear(DkCmdBuf c) { memset(c, 0, sizeof(*c)); }
static void dkCmdBufBindShaders(DkCmdBuf c, int stage, const DkShader *const *p, unsigned n)
{ (void)c; (void)stage; (void)p; (void)n; }
static void dkCmdBufBindStorageBuffer(DkCmdBuf c, int stage, unsigned idx, uint64_t addr, uint32_t size)
{ (void)stage; if (c && idx < 4u) { c->bind[idx].addr = addr; c->bind[idx].size = size; } }
static void dkCmdBufDispatchCompute(DkCmdBuf c, unsigned x, unsigned y, unsigned z)
{ (void)x; (void)y; (void)z; fake_dispatch(c); }
static void dkCmdBufBarrier(DkCmdBuf c, int b, int flags) { (void)c; (void)b; (void)flags; }
static void dkCmdBufCopyBuffer(DkCmdBuf c, uint64_t src, uint64_t dst, uint32_t bytes)
{
    (void)c;
    uint8_t *s = fake_from_gpu(src), *d = fake_from_gpu(dst);
    if (s && d) memcpy(d, s, bytes);
}
static void *dkCmdBufFinishList(DkCmdBuf c) { return (void *)c; }
static void dkQueueSubmitCommands(DkQueue q, void *cmds) { (void)q; (void)cmds; }
static void dkQueueSignalFence(DkQueue q, DkFence *f, bool flush)
{ (void)q; (void)flush; ++fake_fence_signals; if (f) f->signaled = 1; }
static void dkQueueFlush(DkQueue q) { (void)q; }
static int dkQueueIsInErrorState(DkQueue q) { (void)q; return fake_queue_error; }
static DkResult dkFenceWait(DkFence *f, int64_t timeout)
{
    (void)timeout;
    if (fail_wait_at >= 0 && fake_fence_waits == (uint64_t)fail_wait_at) {
        ++fake_fence_waits;
        return DkResult_Failure;
    }
    ++fake_fence_waits;
    if (!f || !f->signaled) return DkResult_Timeout;
    f->signaled = 0;
    return DkResult_Success;
}
static void dkQueueWaitIdle(DkQueue q) { (void)q; }
static void dkCmdBufDestroy(DkCmdBuf c) { (void)c; }

/* Include the production resident renderer implementation. */
#include "t15_resident.inc"
#define T29A_FIXTURE_CACHE 1

/* ---------- fixture state and trace helpers ---------- */
static uint8_t *fake_canvas[4];
static uint8_t *oracle_canvas[4];
static uint8_t *plane_buf[40];
static unsigned plane_n;
enum { PLANE_ROWS = 576, PLANE_WORDS = 1024, PLANE_STRIDE = 1032 };
enum { PLANE_BYTES = PLANE_ROWS * PLANE_STRIDE * 4 };

static void fixture_reset(void)
{
    if (t15.initialized) b04_t15_shutdown();
    struct FakeBlock *b = fake_blocks;
    while (b) { struct FakeBlock *n = b->next; free(b->cpu); free(b); b = n; }
    fake_blocks = NULL;
    memset(&g, 0, sizeof(g));
    memset(&t15, 0, sizeof(t15));
    atomic_store(&b04_t15_mode, 0u);
    atomic_store(&b04_t15_fx_mode, 0u);
    atomic_store(&b04_t15_dirty_va, 0u);
    atomic_store(&b04_t15_resident_va, 0u);
    b04_t15_min_pixels = 0u;
    b04_t15_verify_limit = 300u;
    atomic_flag_clear(&writer);
    memset(&fake_cmd_obj, 0, sizeof(fake_cmd_obj));
    fake_cmd_count = 0;
    fake_flush_calls = fake_flush_bytes = 0;
    fake_fence_signals = fake_fence_waits = 0;
    fail_flush_at = fail_wait_at = -1;
    fake_queue_error = 0;
    fake_armed = fake_arm_calls = fake_disarm_calls = 0;
    fake_evidence_n = 0;
    fake_alloc_n = 0;
    for (unsigned i = 0; i < plane_n; ++i) { free(plane_buf[i]); plane_buf[i] = NULL; }
    plane_n = 0;
    g.replay.q = &fake_queue_obj;
    g.replay.shader = &fake_shader_obj;
    g.serial = 0;
    atomic_store(&g.game, false);
    atomic_store(&g.published, 0u);
    atomic_store(&g.drops, 0u);
}

static int fixture_open(int cache_on)
{
    fixture_reset();
    uint32_t words = T11_WORDS;
#ifdef T29A_FIXTURE_CACHE
    t29a_requested = cache_on ? 1u : 0u;
#else
    (void)cache_on;
#endif
    t15_requested = T15_RESIDENT;
    t15_fx_requested = 0u;
    g.replay.mem[1] = block(words * 4u, DkMemBlockFlags_CpuCached);
    if (!g.replay.mem[1]) return 0;
    for (unsigned i = 0; i < NSLOT; ++i) {
        g.slot[i].upload = block(T15_CANVAS_BYTES, DkMemBlockFlags_CpuCached);
        if (!g.slot[i].upload) return 0;
    }
    if (!t15_open()) return 0;
    /* Count only operation-phase flushes/fences, not open's pool zero flush. */
    fake_flush_calls = fake_flush_bytes = 0;
    fake_fence_signals = fake_fence_waits = 0;
    return 1;
}

static uint8_t *make_plane(unsigned id, unsigned rows, int immutable)
{
    if (plane_n >= (sizeof(plane_buf)/sizeof(plane_buf[0]))) return NULL;
    uint8_t *p = (uint8_t *)calloc(1, (size_t)rows * PLANE_STRIDE * 4u);
    if (!p) return NULL;
    plane_buf[plane_n] = p;
    ++plane_n;
    for (unsigned y = 0; y < rows; ++y) {
        uint32_t *r = (uint32_t *)(p + (size_t)y * PLANE_STRIDE * 4u);
        for (unsigned x = 0; x < PLANE_WORDS; ++x) {
            r[x] = (id << 24) ^ (y * 0x9e3779b1u) ^ (x * 0x85ebca6bu + id);
        }
    }
    if (immutable) fake_alloc_add(p, (uint32_t)((size_t)rows * PLANE_STRIDE * 4u), id + 1u, 1u);
    return p;
}

static void make_draw(T11Draw *d, uint32_t va, uint8_t *canvas, unsigned y0, unsigned y1,
                      const uint8_t *a, const uint8_t *b, uint32_t x, uint32_t count)
{
    memset(d, 0, sizeof(*d));
    d->canvas = canvas;
    d->va = va;
    d->kind = 1u;
    d->touched = 0u;
    d->pixels = 0u;
    for (unsigned y = y0; y < y1; ++y) {
        T11Row *p = &d->rows[y];
        GpuRow *r = &p->cmd;
        r->mode = b ? T11_BILERP_PAIR : COPY32;
        r->x = x;
        r->count = count;
        r->factor = 128u;
        r->phase = 0u;
        r->step = 65536u;
        p->a = a + (size_t)(y - y0) * PLANE_STRIDE * 4u;
        p->b = b ? b + (size_t)(y - y0) * PLANE_STRIDE * 4u : NULL;
        p->n = b ? PLANE_WORDS + 1u : PLANE_WORDS;
        d->touched++;
        d->pixels += count;
    }
}

static void oracle_apply(const T11Draw *d, uint8_t *oracle)
{
    uint32_t *out = (uint32_t *)oracle;
    for (unsigned y = 0; y < GH; ++y) {
        const T11Row *p = &d->rows[y];
        const GpuRow *r = &p->cmd;
        if (!r->mode) continue;
        uint32_t op = r->mode & 255u;
        uint32_t *dst = out + y * GW + r->x;
        const uint32_t *a = (const uint32_t *)p->a;
        const uint32_t *b = (const uint32_t *)p->b;
        if (op == ZERO32) { memset(dst, 0, (size_t)r->count * 4u); continue; }
        if (op == COPY32) { memcpy(dst, a, (size_t)r->count * 4u); continue; }
        if (op == T11_BILERP_PAIR) {
            for (uint32_t i = 0; i < r->count; ++i) dst[i] = a[i] ^ b[i];
        }
    }
}

static int present_and_check(uint8_t *oracle, uint32_t va, uint32_t frame)
{
    FrameSlot *s = &g.slot[0];
    s->state = FREE_SLOT;
    memset(&s->compute_done, 0, sizeof(s->compute_done));
    int ok = b04_t15_present_frame(va, oracle, W, H, W * 4u, frame, 0u);
    if (!ok) return 0;
    /* fake CopyBuffer already wrote canvas_mem[cur] into s->upload */
    int eq = memcmp(dkMemBlockGetCpuAddr(s->upload), oracle, T15_CANVAS_BYTES) == 0;
    s->state = FREE_SLOT;
    return eq;
}

static uint64_t now_us(void)
{
#ifdef _WIN32
    LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
    return (uint64_t)((double)c.QuadPart * 1e6 / (double)f.QuadPart);
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
#endif
}

typedef struct {
    uint64_t upload_bytes, reused_bytes, pool_flush_bytes, flush_calls, flush_bytes;
    uint64_t gen_hits, cmp_hits, row_up, batches, layers, fence_waits, fence_signals;
    uint64_t wall_us, canvas_uploads;
    uint64_t t29a_pinned_reuse, t29a_cow_slots, t29a_flush_retries;
    int ok, mode, faults;
} Result;

static void capture_result(Result *r, int ok, uint64_t t0)
{
    r->upload_bytes = t15.upload_bytes;
    r->reused_bytes = t15.reused_bytes;
    r->pool_flush_bytes = t15.pool_flush_bytes;
    r->flush_calls = fake_flush_calls;
    r->flush_bytes = fake_flush_bytes;
    r->gen_hits = t15.pool_gen_hits;
    r->cmp_hits = t15.pool_cmp_hits;
    r->row_up = t15.pool_row_uploads;
    r->batches = t15.batches_flushed;
    r->layers = t15.layers_flushed;
    r->fence_waits = fake_fence_waits;
    r->fence_signals = fake_fence_signals;
    r->canvas_uploads = t15.canvas_uploads;
    r->t29a_pinned_reuse = t15.t29a_pinned_reuse;
    r->t29a_cow_slots = t15.t29a_cow_slots;
    r->t29a_flush_retries = t15.t29a_flush_retries;
    r->wall_us = now_us() - t0;
    r->ok = ok;
    r->mode = (int)atomic_load_explicit(&b04_t15_mode, memory_order_acquire);
    r->faults = t15.verify_mismatches;
}

/* Scenario 1: 12 two-plane layers = 24 distinct planes, repeated 8 frames.
 * Baseline has 12 slots and must evict/reupload; a 24-slot candidate should
 * upload only the first frame. */
static Result sc_capacity(int cache_on, int frames)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *canvas = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *oracle = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    fake_canvas[0] = canvas; oracle_canvas[0] = oracle;
    uint8_t *a[12], *b[12];
    for (unsigned i = 0; i < 12u; ++i) {
        a[i] = make_plane(i * 2u + 1u, PLANE_ROWS, 1);
        b[i] = make_plane(i * 2u + 2u, PLANE_ROWS, 1);
    }
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    for (int f = 0; f < frames && ok; ++f) {
        for (unsigned l = 0; l < 12u && ok; ++l) {
            make_draw(d, 0x1000u, canvas, 0, PLANE_ROWS, a[l], b[l], 0, PLANE_WORDS);
            oracle_apply(d, oracle);
            ok = b04_t15_enqueue(d);
        }
        if (ok) ok = present_and_check(oracle, 0x1000u, (uint32_t)f + 1u);
    }
    Result r; capture_result(&r, ok, t0);
    free(d); free(canvas); free(oracle);
    return r;
}

/* Scenario 1b: 12 layers repeat the same two-plane source pair across 4
 * frames. This is the repeated-layer class targeted by pinned reuse. */
static Result sc_repeat_batch(int cache_on, int frames)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *canvas = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *oracle = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *a = make_plane(101u, PLANE_ROWS, 1);
    uint8_t *b = make_plane(102u, PLANE_ROWS, 1);
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    t0 = now_us(); /* operation phase only, excluding allocation/open setup */
    for (int f = 0; f < frames && ok; ++f) {
        for (unsigned l = 0; l < 12u && ok; ++l) {
            make_draw(d, 0x1100u, canvas, 0, PLANE_ROWS, a, b, 0, PLANE_WORDS);
            oracle_apply(d, oracle);
            ok = b04_t15_enqueue(d);
        }
        if (ok) ok = present_and_check(oracle, 0x1100u, (uint32_t)f + 1u);
    }
    Result r; capture_result(&r, ok, t0);
    free(d); free(canvas); free(oracle);
    return r;
}

/* Scenario 2: immutable generation warm hit; the same source plane drawn
 * twice must stage once and take O(1) generation hits on the second draw. */
static Result sc_gen_warm_hit(int cache_on)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *canvas = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *oracle = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *a = make_plane(6u, PLANE_ROWS, 1);
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    make_draw(d, 0x1800u, canvas, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
    oracle_apply(d, oracle);
    ok = b04_t15_enqueue(d);
    uint64_t before = t15.upload_bytes;
    uint64_t gen_before = t15.pool_gen_hits;
    make_draw(d, 0x1800u, canvas, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
    oracle_apply(d, oracle);
    if (ok) ok = b04_t15_enqueue(d);
    if (ok) ok = present_and_check(oracle, 0x1800u, 1u);
    if (t15.upload_bytes != before) ok = 0;
    if (t15.pool_gen_hits - gen_before < PLANE_ROWS) ok = 0;
    Result r; capture_result(&r, ok, t0);
    free(d); free(canvas); free(oracle);
    return r;
}

/* Scenario 2b: same key content changes while its slot is pinned by the
 * current batch. Must keep the earlier layer's old pool bytes intact and put
 * the changed plane in another slot (COW), never overwrite pinned storage. */
static Result sc_pinned_change_in_batch(int cache_on)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *canvas = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *oracle = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *a = make_plane(106u, PLANE_ROWS, 1);
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    make_draw(d, 0x1900u, canvas, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
    oracle_apply(d, oracle);
    ok = b04_t15_enqueue(d);
    for (unsigned y = 10u; y < 18u; ++y) {
        uint32_t *row = (uint32_t *)(a + (size_t)y * PLANE_STRIDE * 4u);
        for (unsigned x = 0; x < PLANE_WORDS; ++x) row[x] ^= 0xa5a5a5a5u;
    }
    fake_allocs[0].gen = 2u;
    make_draw(d, 0x1900u, canvas, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
    oracle_apply(d, oracle);
    if (ok) ok = b04_t15_enqueue(d);
    if (ok) ok = present_and_check(oracle, 0x1900u, 1u);
    Result r; capture_result(&r, ok, t0);
    free(d); free(canvas); free(oracle);
    return r;
}

/* Scenario 2c: same mutable source (no generation) repeated twice inside one
 * batch. Full byte compare permits safe pinned reuse without upload. */
static Result sc_pinned_mutable_repeat(int cache_on)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *canvas = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *oracle = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *a = make_plane(107u, PLANE_ROWS, 0);
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    for (unsigned l = 0; l < 2u && ok; ++l) {
        make_draw(d, 0x1a00u, canvas, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
        oracle_apply(d, oracle);
        ok = b04_t15_enqueue(d);
    }
    if (ok) ok = present_and_check(oracle, 0x1a00u, 1u);
    Result r; capture_result(&r, ok, t0);
    free(d); free(canvas); free(oracle);
    return r;
}

/* Scenario 2d: all 12 slots pinned, then a same-key plane changes. Candidate
 * must flush, retry reservation and wait the just-submitted fence before
 * overwriting; earlier layers and the new layer remain byte-exact. */
static Result sc_pinned_no_free_cow(int cache_on)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *canvas = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *oracle = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *pa[6], *pb[6];
    for (unsigned i = 0; i < 6u; ++i) {
        pa[i] = make_plane(110u + i * 2u, PLANE_ROWS, 1);
        pb[i] = make_plane(111u + i * 2u, PLANE_ROWS, 1);
    }
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    for (unsigned i = 0; i < 6u && ok; ++i) {
        make_draw(d, 0x1b00u, canvas, 0, PLANE_ROWS, pa[i], pb[i], 0, PLANE_WORDS);
        oracle_apply(d, oracle);
        ok = b04_t15_enqueue(d);
    }
    for (unsigned y = 20u; y < 28u; ++y) {
        uint32_t *row = (uint32_t *)(pa[0] + (size_t)y * PLANE_STRIDE * 4u);
        for (unsigned x = 0; x < PLANE_WORDS; ++x) row[x] ^= 0x3c3c3c3cu;
    }
    fake_allocs[0].gen = 2u;
    make_draw(d, 0x1b00u, canvas, 0, PLANE_ROWS, pa[0], pb[0], 0, PLANE_WORDS);
    oracle_apply(d, oracle);
    if (ok) ok = b04_t15_enqueue(d);
    if (ok) ok = present_and_check(oracle, 0x1b00u, 1u);
#ifdef T29A_FIXTURE_CACHE
    if (ok && cache_on && t15.t29a_flush_retries == 0u) ok = 0;
#endif
    if (ok && fake_fence_waits == 0u) ok = 0;
    Result r; capture_result(&r, ok, t0);
    free(d); free(canvas); free(oracle);
    return r;
}

/* Scenario 3: source generation invalidation with only 8 changed rows;
 * same address content must update exactly the dirty rows. */
static Result sc_gen_dirty(int cache_on)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *canvas = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *oracle = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *a = make_plane(7u, PLANE_ROWS, 1);
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    make_draw(d, 0x2000u, canvas, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
    oracle_apply(d, oracle);
    ok = b04_t15_enqueue(d);
    if (ok) ok = present_and_check(oracle, 0x2000u, 1u);
    uint64_t before = t15.upload_bytes;
    uint64_t flush_before = t15.pool_flush_bytes;
    /* Mutate rows 100..107 in place and bump generation. */
    for (unsigned y = 100u; y < 108u; ++y) {
        uint32_t *row = (uint32_t *)(a + (size_t)y * PLANE_STRIDE * 4u);
        for (unsigned x = 0; x < PLANE_WORDS; ++x) row[x] ^= 0xffffffffu;
    }
    fake_allocs[0].gen = 2u;
    make_draw(d, 0x2000u, canvas, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
    oracle_apply(d, oracle);
    if (ok) ok = b04_t15_enqueue(d);
    if (ok) ok = present_and_check(oracle, 0x2000u, 2u);
    uint64_t dirty_upload = t15.upload_bytes - before;
    uint64_t dirty_flush = t15.pool_flush_bytes - flush_before;
    /* 8 changed rows: exact payload plus at most the T11_STRIDE row gap. */
    uint64_t min_flush = 8ull * PLANE_WORDS * 4ull;
    uint64_t max_flush = (7ull * 1032ull + PLANE_WORDS) * 4ull;
    if (dirty_upload != min_flush) ok = 0;
    if (dirty_flush < min_flush || dirty_flush > max_flush) ok = 0;
    Result r; capture_result(&r, ok, t0);
    /* per-scenario diagnostics piggyback on pool_flush_bytes field? keep real */
    if (!ok) fprintf(stderr, "gen_dirty mismatch upload=%llu flush=%llu\n",
                     (unsigned long long)dirty_upload, (unsigned long long)dirty_flush);
    free(d); free(canvas); free(oracle);
    return r;
}

/* Scenario 3: mutable same-address content change without generation. */
static Result sc_mutable_same_addr(int cache_on)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *canvas = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *oracle = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *a = make_plane(9u, PLANE_ROWS, 0); /* no immutable gen */
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    make_draw(d, 0x3000u, canvas, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
    oracle_apply(d, oracle);
    ok = b04_t15_enqueue(d);
    if (ok) ok = present_and_check(oracle, 0x3000u, 1u);
    uint64_t before = t15.upload_bytes;
    for (unsigned y = 40u; y < 44u; ++y) {
        uint32_t *row = (uint32_t *)(a + (size_t)y * PLANE_STRIDE * 4u);
        for (unsigned x = 0; x < PLANE_WORDS; ++x) row[x] ^= 0x55aa55aau;
    }
    make_draw(d, 0x3000u, canvas, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
    oracle_apply(d, oracle);
    if (ok) ok = b04_t15_enqueue(d);
    if (ok) ok = present_and_check(oracle, 0x3000u, 2u);
    uint64_t delta = t15.upload_bytes - before;
    /* No generation: per-row memcmp must catch exactly the four changed rows. */
    if (delta != 4ull * PLANE_WORDS * 4ull) ok = 0;
    Result r; capture_result(&r, ok, t0);
    free(d); free(canvas); free(oracle);
    return r;
}

/* Scenario 4: two different addresses with identical bytes (alias). Must not
 * false-hit one slot for the other; both ranges are kept byte-exact. */
static Result sc_alias(int cache_on)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *canvas = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *oracle = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *a = make_plane(11u, PLANE_ROWS, 1);
    uint8_t *b = make_plane(12u, PLANE_ROWS, 1);
    memcpy(b, a, PLANE_BYTES);
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    make_draw(d, 0x4000u, canvas, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
    oracle_apply(d, oracle);
    ok = b04_t15_enqueue(d);
    uint64_t before = t15.upload_bytes;
    make_draw(d, 0x4000u, canvas, 0, PLANE_ROWS, b, NULL, 0, PLANE_WORDS);
    oracle_apply(d, oracle);
    if (ok) ok = b04_t15_enqueue(d);
    if (ok) ok = present_and_check(oracle, 0x4000u, 1u);
    uint64_t delta = t15.upload_bytes - before;
    /* Safe baseline/candidate: distinct alias is uploaded separately. */
    if (delta != (uint64_t)PLANE_ROWS * PLANE_WORDS * 4u) ok = 0;
    Result r; capture_result(&r, ok, t0);
    free(d); free(canvas); free(oracle);
    return r;
}

/* Scenario 5: 13 two-plane layers exceeds even a 24-slot cache -> mid-batch
 * flush and in-flight overwrite must wait for the ring fence first. */
static Result sc_inflight_wait(int cache_on)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *canvas = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *oracle = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *a[13], *b[13];
    for (unsigned i = 0; i < 13u; ++i) {
        a[i] = make_plane(20u + i * 2u, PLANE_ROWS, 1);
        b[i] = make_plane(21u + i * 2u, PLANE_ROWS, 1);
    }
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    for (unsigned l = 0; l < 13u && ok; ++l) {
        make_draw(d, 0x5000u, canvas, 0, PLANE_ROWS, a[l], b[l], 0, PLANE_WORDS);
        oracle_apply(d, oracle);
        ok = b04_t15_enqueue(d);
    }
    if (ok) ok = present_and_check(oracle, 0x5000u, 1u);
    if (ok && fake_fence_waits == 0u) ok = 0;
    Result r; capture_result(&r, ok, t0);
    free(d); free(canvas); free(oracle);
    return r;
}

/* Scenario 6: moving band (same immutable source, shifted destination rows).
 * Must upload moved rows (no stale hit) and stay byte-exact. */
static Result sc_dynamic_move(int cache_on)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *canvas = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *oracle = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *a = make_plane(40u, 64u, 1);
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    unsigned prev = 0;
    for (unsigned f = 0; f < 4u && ok; ++f) {
        unsigned y0 = 32u + f * 48u;
        make_draw(d, 0x6000u, canvas, y0, y0 + 64u, a, NULL, 0, PLANE_WORDS);
        oracle_apply(d, oracle);
        ok = b04_t15_enqueue(d);
        if (ok) ok = present_and_check(oracle, 0x6000u, (uint32_t)f + 1u);
        prev = t15.upload_bytes;
    }
    (void)prev;
    Result r; capture_result(&r, ok, t0);
    free(d); free(canvas); free(oracle);
    return r;
}

/* Scenario 7: cross-scene canvas VA switch preserves old CPU canvas, reloads
 * new canvas and continues drawing byte-exactly. */
static Result sc_cross_scene(int cache_on)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *c1 = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *o1 = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *c2 = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *o2 = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    /* Give canvas 1 known bytes so readback can be compared. */
    for (size_t i = 0; i < T15_CANVAS_BYTES; ++i) c1[i] = (uint8_t)(i * 13u + 7u);
    memcpy(o1, c1, T15_CANVAS_BYTES);
    memcpy(c2, c1, T15_CANVAS_BYTES);
    memcpy(o2, c2, T15_CANVAS_BYTES);
    fake_canvas[0] = c1; fake_canvas[1] = c2;
    oracle_canvas[0] = o1; oracle_canvas[1] = o2;
    uint8_t *a = make_plane(50u, PLANE_ROWS, 1);
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    make_draw(d, 0x7000u, c1, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
    oracle_apply(d, o1);
    ok = b04_t15_enqueue(d);
    /* Switch scene without an explicit present: ensure_canvas must sync old. */
    uint8_t *b = make_plane(51u, 64u, 1);
    make_draw(d, 0x8000u, c2, 10u, 74u, b, NULL, 0, PLANE_WORDS);
    oracle_apply(d, o2);
    if (ok) ok = b04_t15_enqueue(d);
    if (ok) ok = present_and_check(o2, 0x8000u, 1u);
    if (ok && memcmp(c1, o1, T15_CANVAS_BYTES) != 0) ok = 0;
    Result r; capture_result(&r, ok, t0);
    free(d); free(c1); free(o1); free(c2); free(o2);
    return r;
}

/* Scenario 8: device flush failure and fence failure both fault T15 OFF and
 * make enqueue return false for the original CPU path. */
static Result sc_device_failure(int cache_on, int which)
{
    uint64_t t0 = now_us();
    int ok = fixture_open(cache_on);
    if (!ok) { Result r; memset(&r,0,sizeof r); return r; }
    uint8_t *canvas = (uint8_t *)calloc(1, T15_CANVAS_BYTES);
    uint8_t *a = make_plane(60u, PLANE_ROWS, 1);
    T11Draw *d = (T11Draw *)calloc(1, sizeof(*d));
    make_draw(d, 0x9000u, canvas, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
    if (which == 0) {
        fail_flush_at = 0; /* fails source pool flush */
        int r1 = b04_t15_enqueue(d);
        if (r1 != 0) ok = 0;
    } else {
        /* Force a mid-batch overwrite wait with 13 two-plane layers. */
        uint8_t *ps[26];
        for (unsigned i = 0; i < 26u; ++i) ps[i] = make_plane(61u + i, PLANE_ROWS, 1);
        fail_wait_at = 0;
        for (unsigned l = 0; l < 13u && ok; ++l) {
            make_draw(d, 0x9000u, canvas, 0, PLANE_ROWS, ps[l * 2u], ps[l * 2u + 1u], 0, PLANE_WORDS);
            if (!b04_t15_enqueue(d)) {
                /* Expected at the first overwrite-wait; mode must fault OFF. */
            }
        }
    }
    if (ok) {
        if (atomic_load_explicit(&b04_t15_mode, memory_order_acquire) != T15_OFF) ok = 0;
        /* Further enqueue must fall back to CPU path (false). */
        make_draw(d, 0x9000u, canvas, 0, PLANE_ROWS, a, NULL, 0, PLANE_WORDS);
        if (b04_t15_enqueue(d)) ok = 0;
    }
    Result r; capture_result(&r, ok, t0);
    char needle[64];
    snprintf(needle, sizeof(needle), "T15_GPU_ERROR");
    int found = 0;
    for (unsigned i = 0; i < fake_evidence_n && i < 32u; ++i)
        if (strstr(fake_evidence[i], needle)) found = 1;
    if (!found) ok = 0;
    r.ok = ok;
    free(d); free(canvas);
    return r;
}

static void print_result(const char *name, const Result *r)
{
    printf("{\"scenario\":\"%s\",\"ok\":%d,\"mode\":%d,\"upload_bytes\":%llu,"
           "\"reused_bytes\":%llu,\"pool_flush_bytes\":%llu,\"flush_calls\":%llu,"
           "\"flush_bytes\":%llu,\"gen_hits\":%llu,\"cmp_hits\":%llu,"
           "\"row_up\":%llu,\"batches\":%llu,\"layers\":%llu,"
           "\"fence_waits\":%llu,\"fence_signals\":%llu,\"canvas_uploads\":%llu,"
           "\"pinned_reuse\":%llu,\"cow_slots\":%llu,\"flush_retries\":%llu,"
           "\"wall_us\":%llu}\n",
           name, r->ok, r->mode,
           (unsigned long long)r->upload_bytes, (unsigned long long)r->reused_bytes,
           (unsigned long long)r->pool_flush_bytes, (unsigned long long)r->flush_calls,
           (unsigned long long)r->flush_bytes, (unsigned long long)r->gen_hits,
           (unsigned long long)r->cmp_hits, (unsigned long long)r->row_up,
           (unsigned long long)r->batches, (unsigned long long)r->layers,
           (unsigned long long)r->fence_waits, (unsigned long long)r->fence_signals,
           (unsigned long long)r->canvas_uploads,
           (unsigned long long)r->t29a_pinned_reuse,
           (unsigned long long)r->t29a_cow_slots,
           (unsigned long long)r->t29a_flush_retries,
           (unsigned long long)r->wall_us);
}

int main(int argc, char **argv)
{
    int cache_on = (argc > 1 && (!strcmp(argv[1], "on") || !strcmp(argv[1], "1")));
    const char *tag = cache_on ? "on" : "off";
    (void)tag;
    Result r;
#define RUN(fn, ...) do { r = fn(__VA_ARGS__); print_result(#fn, &r); } while (0)
    RUN(sc_capacity, cache_on, 8);
    RUN(sc_repeat_batch, cache_on, 4);
    RUN(sc_gen_warm_hit, cache_on);
    RUN(sc_pinned_change_in_batch, cache_on);
    RUN(sc_pinned_mutable_repeat, cache_on);
    RUN(sc_pinned_no_free_cow, cache_on);
    RUN(sc_gen_dirty, cache_on);
    RUN(sc_mutable_same_addr, cache_on);
    RUN(sc_alias, cache_on);
    RUN(sc_inflight_wait, cache_on);
    RUN(sc_dynamic_move, cache_on);
    RUN(sc_cross_scene, cache_on);
    r = sc_device_failure(cache_on, 0); print_result("sc_device_failure_flush", &r);
    r = sc_device_failure(cache_on, 1); print_result("sc_device_failure_fence", &r);
    int sw = t29a_marker_is_on("on") && t29a_marker_is_on("1") &&
             !t29a_marker_is_on("off") && !t29a_marker_is_on("on extra") &&
             !t29a_marker_is_on("");
    printf("{\"scenario\":\"sc_switch_parser\",\"ok\":%d,\"mode\":%d}\n", sw, cache_on);
    fixture_reset();
    return 0;
}
