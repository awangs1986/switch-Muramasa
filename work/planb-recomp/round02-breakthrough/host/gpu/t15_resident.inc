/* Plan B T15 — GPU Resident Renderer implementation (included in host/gpu/gpu.c).
 *
 * T15-2: 12-slot single-plane GPU resident texture pool (28.5 MiB, reuses replay.mem[1])
 *        with O(1) allocation-generation hit detection and per-row dirty fallback.
 * T15-3: Ping-pong GPU resident 1024x576 BGRA canvas (canvas_mem[0..1]) + lazy
 *        on-demand GPU->CPU sync via heap page-table trapping (zero fast-path cost).
 * T15-4/5/6: Unified 4-deep async compute command ring batching up to 12 layers
 *        (A2, C2, D2, F, 421BD0, 422EC0, ZERO32) per compute dispatch with zero
 *        inter-layer CPU wait or readback.
 * T15-7: Direct M9 GPU presentation via async GPU CopyBuffer -> FrameSlot.upload
 *        + hardware dkQueueSignalFence / dkQueueWaitFence handoff to g.out.q.
 * T15-8: Byte-exact full-canvas verification mode (T15_VERIFY) + automatic CPU
 *        fallback on any mismatch or GPU queue fault. */

#include "t15_resident.h"
#include "t25_flush.h"
#include "t29a_layer_cache.h"

atomic_uint b04_t15_mode;
atomic_uint b04_t15_fx_mode;
atomic_uint b04_t15_dirty_va;
atomic_uint b04_t15_resident_va;
unsigned b04_t15_min_pixels;
unsigned b04_t15_verify_limit = 300u;

static unsigned t15_requested;
static unsigned t15_fx_requested;
static unsigned t29a_requested;

typedef struct {
    uintptr_t key;
    uint64_t serial;
    uint32_t alloc_idx;
    uint32_t alloc_gen;
    uint32_t inflight_mask;
    uint32_t valid;
    const uint8_t *row_ptr[GH];
    uint32_t row_n[GH];
} T15PoolSlot;

typedef struct {
    DkCmdBuf cb;
    DkMemBlock batch_mem;
    DkFence done;
    bool in_flight;
} T15CmdSlot;

static struct {
    Mutex lock;
    bool initialized;
    const DkShader *fx_shader;
    DkMemBlock canvas_mem[2];
    DkMemBlock readback_mem;
    T15CmdSlot ring[T15_INFLIGHT];
    unsigned ring_next;
    T15PoolSlot pool[T15_POOL_SLOTS];
    uint64_t pool_serial;
    uint32_t batch_slot_mask;

    uint32_t resident_va;
    uint8_t *resident_cpu;
    unsigned cur_buf;
    bool dirty;
    bool has_canvas;
    Batch batch;

    /* Telemetry */
    uint64_t draws_enqueued;
    uint64_t clears_gpu;
    uint64_t batches_flushed;
    uint64_t layers_flushed;
    uint64_t frames_direct;
    uint64_t canvas_uploads;
    uint64_t pool_gen_hits;
    uint64_t pool_cmp_hits;
    uint64_t pool_row_uploads;
    uint64_t upload_bytes;
    uint64_t reused_bytes;
    uint64_t sync_ticks;
    uint64_t present_ticks;
    uint64_t stage_ticks;
    uint64_t pool_flush_calls;
    uint64_t pool_flush_bytes;
    uint64_t pool_flush_old_calls;
    uint64_t pool_flush_old_bytes;
    uint64_t t29a_pinned_reuse;
    uint64_t t29a_cow_slots;
    uint64_t t29a_flush_retries;
    uint32_t sync_counts[T15_SYNC_REASONS];
    uint32_t verified_frames;
    uint32_t verify_mismatches;
    uint32_t frame_digest;
} t15;

static unsigned t29a_request(void)
{
    FILE *fp = fopen(T29A_MARKER_PATH, "rb");
    if (!fp) return 0u;
    char token[16] = {0};
    unsigned char extra = 0u;
    int n = fscanf(fp, "%15s %c", token, &extra);
    fclose(fp);
    return (n == 1 && t29a_marker_is_on(token)) ? 1u : 0u;
}

static unsigned t15_request(void)
{
    FILE *fp = fopen("sdmc:/muramasa/b04-t15.txt", "rb");
    if (!fp) return 0u;
    char mode[24] = {0};
    unsigned arg = 0u;
    int n = fscanf(fp, "%23s %u", mode, &arg);
    fclose(fp);
    if (n < 1) return 0u;
    {
        FILE *ff = fopen("sdmc:/muramasa/b04-t15-fx.txt", "rb");
        if (ff) {
            char fxm[16] = {0};
            if (fscanf(ff, "%15s", fxm) == 1 &&
                (!strcmp(fxm, "on") || !strcmp(fxm, "1") || !strcmp(fxm, "all"))) {
                t15_fx_requested = 1u;
            }
            fclose(ff);
        }
    }
    if (!strcmp(mode, "resident")) {
        t29a_requested = t29a_request();
        t15_requested = T15_RESIDENT;
        b04_t15_min_pixels = (n >= 2) ? arg : 0u;
        return t15_requested;
    }
    if (!strcmp(mode, "verify")) {
        t29a_requested = t29a_request();
        t15_requested = T15_VERIFY;
        b04_t15_min_pixels = 0u;
        b04_t15_verify_limit = (n >= 2 && arg > 0u) ? arg : 300u;
        return t15_requested;
    }
    return 0u;
}

#include "s22_upload.inc"

static bool t15_open(void)
{
    s22_init();
    Replay *r = &g.replay;
    if (!r->q || !r->shader || !r->mem[1] ||
        dkMemBlockGetSize(r->mem[1]) < (uint32_t)T15_POOL_SLOTS * T11_PLANE * 4u)
        return false;
    mutexInit(&t15.lock);
    for (unsigned i = 0; i < 2u; ++i) {
        t15.canvas_mem[i] = block(T15_CANVAS_BYTES, DkMemBlockFlags_CpuCached);
        if (!t15.canvas_mem[i]) return false;
    }
    t15.readback_mem = block(T15_CANVAS_BYTES, DkMemBlockFlags_CpuUncached);
    if (!t15.readback_mem) return false;
    for (unsigned i = 0; i < T15_INFLIGHT; ++i) {
        t15.ring[i].cb = cmd_buffer();
        t15.ring[i].batch_mem = block(sizeof(Batch), DkMemBlockFlags_CpuCached);
        if (!t15.ring[i].cb || !t15.ring[i].batch_mem) return false;
    }
    memset(dkMemBlockGetCpuAddr(r->mem[1]), 0, (size_t)T15_POOL_SLOTS * T11_PLANE * 4u);
    if (dkMemBlockFlushCpuCache(r->mem[1], 0, (uint32_t)T15_POOL_SLOTS * T11_PLANE * 4u) != DkResult_Success)
        return false;
    if (t15_fx_requested) {
        t15.fx_shader = MODULE(7, fx_effects);
        if (!t15.fx_shader) {
            t15_fx_requested = 0u;
            b04_sw_evidence("T15_FX_UNAVAILABLE fallback=blend_batch");
        }
    }
    t15.initialized = true;
    atomic_store_explicit(&b04_t15_fx_mode, t15_fx_requested, memory_order_release);
    atomic_store_explicit(&b04_t15_mode, t15_requested, memory_order_release);
    char msg[180];
    snprintf(msg, sizeof(msg),
             "T15_ON mode=%u fx=%u pool_slots=%u inflight=%u min_px=%u verify_lim=%u",
             t15_requested, t15_fx_requested, T15_POOL_SLOTS, T15_INFLIGHT,
             b04_t15_min_pixels, b04_t15_verify_limit);
    b04_sw_evidence(msg);
    if (t29a_requested) {
        b04_sw_evidence("T29A_LAYER_CACHE mode=1 policy=pinned_same_key_cow slots=12 extra_bytes=0");
    }
    return true;
}

static void t15_fault_locked(const char *reason)
{
    atomic_store_explicit(&b04_t15_mode, T15_OFF, memory_order_release);
    atomic_store_explicit(&b04_t15_dirty_va, 0u, memory_order_release);
    atomic_store_explicit(&b04_t15_resident_va, 0u, memory_order_release);
    b04_t15_disarm_canvas_pages();
    t15.dirty = false;
    t15.has_canvas = false;
    t15.resident_va = 0u;
    t15.batch.layers = 0u;
    t15.batch_slot_mask = 0u;
    b04_sw_evidence(reason);
}

static bool t15_wait_ring_slot_locked(unsigned k)
{
    T15CmdSlot *cs = &t15.ring[k];
    if (!cs->in_flight) return true;
    DkResult res = dkFenceWait(&cs->done, 500000000LL);
    if (res != DkResult_Success || dkQueueIsInErrorState(g.replay.q)) {
        t15_fault_locked("T15_GPU_ERROR reason=ring_fence fallback=cpu");
        return false;
    }
    cs->in_flight = false;
    uint32_t bit = 1u << k;
    for (unsigned i = 0; i < T15_POOL_SLOTS; ++i)
        t15.pool[i].inflight_mask &= ~bit;
    return true;
}

static bool t15_wait_all_locked(void)
{
    for (unsigned i = 0; i < T15_INFLIGHT; ++i)
        if (!t15_wait_ring_slot_locked(i)) return false;
    return true;
}

static bool t15_flush_batch_locked(bool copy_to_slot, FrameSlot *present_slot, bool copy_to_readback)
{
    Replay *r = &g.replay;
    if (!t15.batch.layers && !copy_to_slot && !copy_to_readback) return true;
    unsigned k = t15.ring_next;
    t15.ring_next = (k + 1u) % T15_INFLIGHT;
    if (!t15_wait_ring_slot_locked(k)) return false;

    T15CmdSlot *cs = &t15.ring[k];
    DkCmdBuf cb = cs->cb;
    dkCmdBufClear(cb);

    if (t15.batch.layers > 0u) {
        uint32_t bsz = 16u + GH * t15.batch.layers * (uint32_t)sizeof(GpuRow);
        memcpy(dkMemBlockGetCpuAddr(cs->batch_mem), &t15.batch, bsz);
        if (dkMemBlockFlushCpuCache(cs->batch_mem, 0, bsz) != DkResult_Success) {
            t15_fault_locked("T15_GPU_ERROR reason=batch_flush fallback=cpu");
            return false;
        }
        const DkShader *prog[] = { t15.fx_shader ? t15.fx_shader : r->shader };
        dkCmdBufBindShaders(cb, DkStageFlag_Compute, prog, 1);
        dkCmdBufBindStorageBuffer(cb, DkStage_Compute, 0,
                                  dkMemBlockGetGpuAddr(cs->batch_mem), bsz);
        dkCmdBufBindStorageBuffer(cb, DkStage_Compute, 1,
                                  dkMemBlockGetGpuAddr(r->mem[1]),
                                  (uint32_t)T15_POOL_SLOTS * T11_PLANE * 4u);
        dkCmdBufBindStorageBuffer(cb, DkStage_Compute, 2,
                                  dkMemBlockGetGpuAddr(t15.canvas_mem[t15.cur_buf]),
                                  T15_CANVAS_BYTES);
        dkCmdBufBindStorageBuffer(cb, DkStage_Compute, 3,
                                  dkMemBlockGetGpuAddr(t15.canvas_mem[t15.cur_buf ^ 1u]),
                                  T15_CANVAS_BYTES);
        dkCmdBufDispatchCompute(cb, (GW + 15u) / 16u, (GH + 7u) / 8u, 1u);
        t15.cur_buf ^= 1u;
        ++t15.batches_flushed;
        t15.layers_flushed += t15.batch.layers;

        uint32_t bit = 1u << k;
        for (unsigned i = 0; i < T15_POOL_SLOTS; ++i)
            if (t15.batch_slot_mask & (1u << i)) t15.pool[i].inflight_mask |= bit;
        t15.batch.layers = 0u;
        t15.batch_slot_mask = 0u;
    }

    if (copy_to_slot && present_slot) {
        dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_L2Cache);
        dkCmdBufCopyBuffer(cb,
                           dkMemBlockGetGpuAddr(t15.canvas_mem[t15.cur_buf]),
                           dkMemBlockGetGpuAddr(present_slot->upload),
                           T15_CANVAS_BYTES);
    }
    if (copy_to_readback) {
        dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_L2Cache);
        dkCmdBufCopyBuffer(cb,
                           dkMemBlockGetGpuAddr(t15.canvas_mem[t15.cur_buf]),
                           dkMemBlockGetGpuAddr(t15.readback_mem),
                           T15_CANVAS_BYTES);
    }

    dkQueueSubmitCommands(r->q, dkCmdBufFinishList(cb));
    dkQueueSignalFence(r->q, &cs->done, copy_to_readback);
    cs->in_flight = true;
    if (copy_to_slot && present_slot) {
        dkQueueSignalFence(r->q, &present_slot->compute_done, true);
    }
    dkQueueFlush(r->q);
    if (dkQueueIsInErrorState(r->q)) {
        t15_fault_locked("T15_GPU_ERROR reason=queue_submit fallback=cpu");
        return false;
    }
    if (copy_to_readback) {
        if (!t15_wait_ring_slot_locked(k)) return false;
    }
    return true;
}

static unsigned t15_pool_reserve_locked(uintptr_t key)
{
    unsigned best = T15_POOL_SLOTS;
    for (unsigned i = 0; i < T15_POOL_SLOTS; ++i) {
        if (t15.batch_slot_mask & (1u << i)) continue;
        if (key && t15.pool[i].valid && t15.pool[i].key == key) return i;
        if (best == T15_POOL_SLOTS || t15.pool[i].serial < t15.pool[best].serial)
            best = i;
    }
    return best;
}

static bool t15_pool_rows_match_locked(const T15PoolSlot *v, unsigned slot,
                                       const T11Draw *d, unsigned plane,
                                       const GpuRow *out_rows, uintptr_t key,
                                       uint32_t alloc_idx, uint32_t cur_gen,
                                       const uint32_t *pool)
{
    if (!v->valid || v->key != key) return false;
    bool fast = (alloc_idx != 0u && v->alloc_idx == alloc_idx &&
                 v->alloc_gen == cur_gen);
    unsigned start = slot * T11_PLANE;
    for (unsigned y = 0; y < GH; ++y) {
        const T11Row *p = &d->rows[y];
        const GpuRow *row = &out_rows[y];
        if (!row->mode) continue;
        unsigned op = row->mode & 255u;
        if (op == ADD_SOLID || op == ZERO32 ||
            (op >= T15_FX_ADD_PAIR && op <= T15_FX_CURVE_COLOR)) continue;
        const uint8_t *src = plane ? p->b : p->a;
        if (!src) continue;
        uint32_t at = start + y * T11_STRIDE;
        uint32_t bytes = 4u * p->n;
        if (fast && v->row_ptr[y] == src && v->row_n[y] == p->n) continue;
        if (v->row_n[y] >= p->n && !memcmp(pool + at, src, bytes)) continue;
        return false;
    }
    return true;
}

/* T29-A reservation: a slot already pinned by the current unflushed batch is
 * still read-only reusable for the same key when every active row matches
 * (generation hit or full byte compare). If content changed, never overwrite
 * a pinned slot: prefer an unpinned key slot (copy-on-write), else an unpinned
 * LRU victim, else let the caller flush and retry. */
static unsigned t29a_pool_reserve_locked(uintptr_t key, const T11Draw *d,
                                         unsigned plane, const GpuRow *out_rows,
                                         uint32_t alloc_idx, uint32_t cur_gen)
{
    Replay *r = &g.replay;
    const uint32_t *pool = dkMemBlockGetCpuAddr(r->mem[1]);
    bool saw_pinned = false;
    if (key) {
        for (unsigned i = 0; i < T15_POOL_SLOTS; ++i) {
            T15PoolSlot *v = &t15.pool[i];
            if (!v->valid || v->key != key ||
                !(t15.batch_slot_mask & (1u << i))) continue;
            saw_pinned = true;
            if (t15_pool_rows_match_locked(v, i, d, plane, out_rows, key,
                                           alloc_idx, cur_gen, pool)) {
                ++t15.t29a_pinned_reuse;
                return i;
            }
        }
        unsigned best = T15_POOL_SLOTS;
        for (unsigned i = 0; i < T15_POOL_SLOTS; ++i) {
            if (t15.batch_slot_mask & (1u << i)) continue;
            T15PoolSlot *v = &t15.pool[i];
            if (!v->valid || v->key != key) continue;
            if (best == T15_POOL_SLOTS || v->serial > t15.pool[best].serial)
                best = i;
        }
        if (best < T15_POOL_SLOTS) {
            if (saw_pinned) ++t15.t29a_cow_slots;
            return best;
        }
        if (saw_pinned) ++t15.t29a_cow_slots;
    }
    unsigned best = T15_POOL_SLOTS;
    for (unsigned i = 0; i < T15_POOL_SLOTS; ++i) {
        if (t15.batch_slot_mask & (1u << i)) continue;
        if (best == T15_POOL_SLOTS || t15.pool[i].serial < t15.pool[best].serial)
            best = i;
    }
    return best;
}

static bool t15_stage_plane_locked(const T11Draw *d, unsigned plane, GpuRow *out_rows)
{
    Replay *r = &g.replay;
    uintptr_t key = 0;
    for (unsigned y = 0; y < GH; ++y) {
        const uint8_t *src = plane ? d->rows[y].b : d->rows[y].a;
        if (src) { key = (uintptr_t)src; break; }
    }
    if (!key) return true;

    uint32_t alloc_idx = 0u;
    uint32_t cur_gen = 0u;
    if (t29a_requested) cur_gen = b04_t15_src_gen((const void *)key, &alloc_idx);
    unsigned slot = t29a_requested
        ? t29a_pool_reserve_locked(key, d, plane, out_rows, alloc_idx, cur_gen)
        : t15_pool_reserve_locked(key);
    if (slot >= T15_POOL_SLOTS) {
        /* All 12 slots pinned by current batch — flush async and retry. */
        if (!t15_flush_batch_locked(false, NULL, false)) return false;
        if (t29a_requested) {
            ++t15.t29a_flush_retries;
            slot = t29a_pool_reserve_locked(key, d, plane, out_rows, alloc_idx, cur_gen);
        } else {
            slot = t15_pool_reserve_locked(key);
        }
        if (slot >= T15_POOL_SLOTS) return false;
    }
    T15PoolSlot *v = &t15.pool[slot];
    unsigned start = slot * T11_PLANE;
    uint32_t *pool = dkMemBlockGetCpuAddr(r->mem[1]);

    if (!t29a_requested) cur_gen = b04_t15_src_gen((const void *)key, &alloc_idx);
    bool fast_gen_hit = (v->valid && v->key == key && alloc_idx != 0u &&
                         v->alloc_idx == alloc_idx && v->alloc_gen == cur_gen);

    uint32_t low = T15_POOL_SLOTS * T11_PLANE, high = 0u;
    bool waited_for_write = false;
    const bool sparse = b04_t25_gpu_enabled();
    T25Flush dirty = {0};

    for (unsigned y = 0; y < GH; ++y) {
        const T11Row *p = &d->rows[y];
        GpuRow *row = &out_rows[y];
        if (!row->mode) continue;
        unsigned op = row->mode & 255u;
        if (op == ADD_SOLID || op == ZERO32 ||
            (op >= T15_FX_ADD_PAIR && op <= T15_FX_CURVE_COLOR)) continue;
        const uint8_t *src = plane ? p->b : p->a;
        if (!src) continue;
        uint32_t at = start + y * T11_STRIDE;
        if (plane) row->aux = at; else row->base = at;
        uint32_t bytes = 4u * p->n;

        if (fast_gen_hit && v->row_ptr[y] == src && v->row_n[y] == p->n) {
            t15.reused_bytes += bytes;
            ++t15.pool_gen_hits;
            continue;
        }
        if (v->valid && v->row_n[y] >= p->n && !memcmp(pool + at, src, bytes)) {
            v->row_ptr[y] = src;
            v->row_n[y] = p->n;
            t15.reused_bytes += bytes;
            ++t15.pool_cmp_hits;
            continue;
        }
        /* About to overwrite slot memory — ensure no in-flight GPU dispatch is reading it. */
        if (!waited_for_write && v->inflight_mask) {
            uint32_t mask = v->inflight_mask;
            for (unsigned k = 0; k < T15_INFLIGHT; ++k) {
                if (mask & (1u << k)) {
                    if (!t15_wait_ring_slot_locked(k)) return false;
                }
            }
            waited_for_write = true;
        }
        memcpy(pool + at, src, bytes);
        v->row_ptr[y] = src;
        v->row_n[y] = p->n;
        t15.upload_bytes += bytes;
        ++t15.pool_row_uploads;
        if (at < low) low = at;
        if (at + p->n > high) high = at + p->n;
        if (sparse) t25_flush_add(&dirty, at, at + p->n);
    }

    if (high > low) {
        /* At most two driver calls. The same fence protects both ranges.
         * Never mark the slot valid after a partial flush failure. */
        bool split = sparse && t25_flush_split(&dirty, low, high);
        unsigned calls = split ? 2u : 1u;
        for (unsigned i = 0; i < calls; ++i) {
            uint32_t first = i ? dirty.gap_end : low;
            uint32_t last = split && !i ? dirty.gap_start : high;
            uint32_t bytes = (last - first) * 4u;
            if (dkMemBlockFlushCpuCache(r->mem[1], first * 4u, bytes) != DkResult_Success) {
                t15_fault_locked("T15_GPU_ERROR reason=pool_flush fallback=cpu");
                return false;
            }
            ++t15.pool_flush_calls;
            t15.pool_flush_bytes += bytes;
        }
        ++t15.pool_flush_old_calls;
        t15.pool_flush_old_bytes += (uint64_t)(high - low) * 4u;
    }
    v->valid = 1u;
    v->key = key;
    v->alloc_idx = alloc_idx;
    v->alloc_gen = cur_gen;
    v->serial = ++t15.pool_serial;
    t15.batch_slot_mask |= (1u << slot);
    return true;
}

static bool t15_ensure_canvas_locked(uint32_t va, uint8_t *cpu_canvas)
{
    if (t15.has_canvas && t15.resident_va == va) {
        t15.resident_cpu = cpu_canvas;
        return true;
    }
    /* Switching to a different canvas VA: if old one was dirty, sync it back first. */
    if (t15.has_canvas && t15.dirty && t15.resident_va && t15.resident_cpu) {
        if (!t15_flush_batch_locked(false, NULL, true)) return false;
        memcpy(t15.resident_cpu, dkMemBlockGetCpuAddr(t15.readback_mem), T15_CANVAS_BYTES);
        b04_t15_disarm_canvas_pages();
        atomic_store_explicit(&b04_t15_dirty_va, 0u, memory_order_release);
        t15.dirty = false;
    } else if (t15.batch.layers > 0u) {
        if (!t15_flush_batch_locked(false, NULL, false)) return false;
    }
    /* Wait for any in-flight GPU work touching canvas_mem[cur_buf] before CPU upload. */
    if (!t15_wait_all_locked()) return false;
    bool skip_upload=false;
    if(s22_mode && !t15.batch.layers && !t15.batch_slot_mask && !t15.has_canvas &&
       !t15.dirty && cpu_canvas && MAX_LAYERS>1u &&
       atomic_load_explicit(&b04_t15_mode,memory_order_acquire)==T15_RESIDENT){
        uint64_t start=armGetSystemTick();
        bool zero=s22_all_zero(cpu_canvas,T15_CANVAS_BYTES);
        atomic_fetch_add(&s22.scan_ticks,armGetSystemTick()-start);
        atomic_fetch_add(&s22.attempted,1u);
        if(s22_mode==2u){
            /* A bytewise reference also checks nonzero inputs. On a zero
             * candidate compare a real GPU readback with the entire input,
             * then perform the normal CPU upload for the visible draw. */
            const volatile uint8_t *src=cpu_canvas;
            unsigned nonzero=0;
            for(unsigned i=0;i<T15_CANVAS_BYTES;i++)nonzero|=src[i];
            if(zero!=(nonzero==0u)){atomic_fetch_add(&s22.bad,1u);zero=false;}
        }
        if(zero){
            atomic_fetch_add(&s22.zero,1u);
            s22_zero_layer();
            if(s22_mode==2u){
                if(!t15_flush_batch_locked(false,NULL,true))return false;
                atomic_fetch_add(&s22.verified,1u);
                if(memcmp(dkMemBlockGetCpuAddr(t15.readback_mem),cpu_canvas,T15_CANVAS_BYTES))
                    atomic_fetch_add(&s22.bad,1u);
            }else{
                skip_upload=true;
                atomic_fetch_add(&s22.skipped,1u);
            }
        }
    }
    if(!skip_upload){
        memcpy(dkMemBlockGetCpuAddr(t15.canvas_mem[t15.cur_buf]), cpu_canvas, T15_CANVAS_BYTES);
        if (dkMemBlockFlushCpuCache(t15.canvas_mem[t15.cur_buf], 0, T15_CANVAS_BYTES) != DkResult_Success) {
            t15_fault_locked("T15_GPU_ERROR reason=canvas_upload fallback=cpu");
            return false;
        }
    }
    t15.resident_va = va;
    t15.resident_cpu = cpu_canvas;
    t15.has_canvas = true;
    if(!skip_upload)++t15.canvas_uploads;
    atomic_store_explicit(&b04_t15_resident_va, va, memory_order_release);
    return true;
}

bool b04_t15_enqueue(const T11Draw *d)
{
    unsigned mode = atomic_load_explicit(&b04_t15_mode, memory_order_acquire);
    if (!mode || !t15.initialized || !d || !d->canvas || !d->touched || !d->va)
        return false;

    uint64_t t0 = armGetSystemTick();
    mutexLock(&t15.lock);
    if (!atomic_load_explicit(&b04_t15_mode, memory_order_acquire)) {
        mutexUnlock(&t15.lock);
        return false;
    }

    if (!t15_ensure_canvas_locked(d->va, d->canvas)) {
        mutexUnlock(&t15.lock);
        return false;
    }

    if (t15.batch.layers >= MAX_LAYERS) {
        if (!t15_flush_batch_locked(false, NULL, false)) {
            mutexUnlock(&t15.lock);
            return false;
        }
    }

    /* Validate all rows before staging. */
    bool has_plane1 = false;
    GpuRow *out = t15.batch.row[t15.batch.layers];
    for (unsigned y = 0; y < GH; ++y) {
        const T11Row *p = &d->rows[y];
        GpuRow row = p->cmd;
        out[y] = row;
        if (!row.mode) continue;
        unsigned op = row.mode & 255u;
        if (!row.count || row.x >= GW || row.count > GW - row.x) {
            mutexUnlock(&t15.lock);
            return false;
        }
        if (op == ADD_SOLID || op == ZERO32) continue;
        if (op >= T15_FX_ADD_PAIR && op <= T15_FX_CURVE_COLOR) {
            if (!t15.fx_shader) {
                mutexUnlock(&t15.lock);
                return false;
            }
            continue;
        }
        if (!p->a || !p->n || p->n > T11_STRIDE || op > T11_BILERP_PAIR) {
            mutexUnlock(&t15.lock);
            return false;
        }
        if ((op == T11_BILERP || op == T11_BILERP_PAIR) != (p->b != NULL)) {
            mutexUnlock(&t15.lock);
            return false;
        }
        int64_t end = (int64_t)row.phase + (int64_t)(int32_t)row.step * (row.count - 1u);
        if (end < 0 || end > UINT32_MAX) {
            mutexUnlock(&t15.lock);
            return false;
        }
        uint32_t last = ((uint32_t)end > row.phase ? (uint32_t)end : row.phase) >> 16;
        if (last + (p->b ? 1u : 0u) >= p->n) {
            mutexUnlock(&t15.lock);
            return false;
        }
        if (p->b) has_plane1 = true;
    }

    if (!t15_stage_plane_locked(d, 0u, out) ||
        (has_plane1 && !t15_stage_plane_locked(d, 1u, out))) {
        mutexUnlock(&t15.lock);
        return false;
    }

    ++t15.batch.layers;
    ++t15.draws_enqueued;
    t15.frame_digest = (t15.frame_digest * 16777619u) ^ (d->kind + (d->pixels << 4));

    if (mode == T15_RESIDENT && !t15.dirty) {
        t15.dirty = true;
        atomic_store_explicit(&b04_t15_dirty_va, d->va, memory_order_release);
        b04_t15_arm_canvas_pages(d->va, T15_CANVAS_BYTES);
    }

    t15.stage_ticks += armGetSystemTick() - t0;
    mutexUnlock(&t15.lock);
    return true;
}

/* A previous present copies into its own upload slot. Never replace a
 * partial write, a pending batch or a read. Only the engine's explicit
 * whole-surface clear can enter here. The CPU still writes every original
 * byte, including any margins. The next command performs the usual upload. */
bool b04_t15_overwrite_zero(uint32_t dst,uint32_t bytes,uint8_t *host,bool audit)
{
    if(!t15.initialized || !dst || !host || bytes<T15_CANVAS_BYTES ||
       dst>UINT32_MAX-bytes ||
       atomic_load_explicit(&b04_t15_mode,memory_order_acquire)!=T15_RESIDENT)
        return false;
    bool ok=false;
    mutexLock(&t15.lock);
    uint32_t va=t15.resident_va;
    if(!t15.has_canvas || !t15.dirty || !va || t15.batch.layers || t15.batch_slot_mask ||
       va<dst || va-dst>bytes-T15_CANVAS_BYTES ||
       host+(va-dst)!=t15.resident_cpu ||
       atomic_load_explicit(&b04_t15_mode,memory_order_acquire)!=T15_RESIDENT ||
       atomic_load_explicit(&b04_t15_resident_va,memory_order_acquire)!=va ||
       atomic_load_explicit(&b04_t15_dirty_va,memory_order_acquire)!=va)goto done;
    if(audit){ok=true;goto done;}
    if(!t15_wait_all_locked())goto done;
    /* All users of GPU canvas storage are complete. Keep the trap armed
     * until the entire authoritative CPU surface has its new contents. */
    memset(host,0,bytes);
    b04_t15_disarm_canvas_pages();
    atomic_store_explicit(&b04_t15_dirty_va,0u,memory_order_release);
    atomic_store_explicit(&b04_t15_resident_va,0u,memory_order_release);
    t15.dirty=false;
    t15.has_canvas=false;
    t15.resident_va=0u;
    ok=true;
done:
    mutexUnlock(&t15.lock);
    return ok;
}

bool b04_t15_clear_canvas(uint32_t va, uint8_t *cpu_canvas)
{
    unsigned mode = atomic_load_explicit(&b04_t15_mode, memory_order_acquire);
    if (!mode || !t15.initialized || !va) return false;

    mutexLock(&t15.lock);
    if (!atomic_load_explicit(&b04_t15_mode, memory_order_acquire) ||
        !t15.has_canvas || t15.resident_va != va) {
        mutexUnlock(&t15.lock);
        return false;
    }
    /* Discard any prior un-flushed layers for this canvas — they are completely overwritten by 0. */
    t15.batch.layers = 0u;
    t15.batch_slot_mask = 0u;
    s22_zero_layer();
    t15.resident_cpu = cpu_canvas;
    ++t15.clears_gpu;
    t15.frame_digest = (t15.frame_digest * 16777619u) ^ 0x5A320001u;
    if (mode == T15_RESIDENT && !t15.dirty) {
        t15.dirty = true;
        atomic_store_explicit(&b04_t15_dirty_va, va, memory_order_release);
        b04_t15_arm_canvas_pages(va, T15_CANVAS_BYTES);
    }
    mutexUnlock(&t15.lock);
    return true;
}

#ifdef __SWITCH__
extern uint32_t b04_s16_gpu_active;
extern void b04_s16_gpu(uint64_t,uint64_t,uint64_t,uint64_t,unsigned,unsigned,unsigned);
#endif
bool b04_t15_sync_to_cpu(uint32_t va, unsigned reason)
{
    if (!t15.initialized) return false;
    uint64_t t0 = armGetSystemTick();
    mutexLock(&t15.lock);
    if (!t15.has_canvas || !t15.dirty || (va && t15.resident_va != va)) {
        mutexUnlock(&t15.lock);
        return false;
    }
    if (reason < T15_SYNC_REASONS) ++t15.sync_counts[reason];
#ifdef __SWITCH__
    unsigned sample16=__atomic_load_n(&b04_s16_gpu_active,__ATOMIC_ACQUIRE);
    unsigned layers16=t15.batch.layers;
    uint64_t locked16=sample16?armGetSystemTick():0;
#endif
    bool ok = t15_flush_batch_locked(false, NULL, true);
#ifdef __SWITCH__
    uint64_t flushed16=sample16?armGetSystemTick():0;
#endif
    if (ok && t15.resident_cpu) {
        memcpy(t15.resident_cpu, dkMemBlockGetCpuAddr(t15.readback_mem), T15_CANVAS_BYTES);
    }
    b04_t15_disarm_canvas_pages();
    atomic_store_explicit(&b04_t15_dirty_va, 0u, memory_order_release);
    atomic_store_explicit(&b04_t15_resident_va, 0u, memory_order_release);
    t15.dirty = false;
    t15.has_canvas = false;
    t15.resident_va = 0u;
    uint64_t end16=armGetSystemTick();
    t15.sync_ticks += end16-t0;
#ifdef __SWITCH__
    if(sample16)b04_s16_gpu(t0,locked16,flushed16,end16,reason,layers16,(unsigned)ok);
#endif
    mutexUnlock(&t15.lock);
    return ok;
}

void b04_t15_invalidate_range(uint32_t va, uint32_t bytes, unsigned reason)
{
    if (!t15.initialized || !bytes) return;
    uint32_t rva = atomic_load_explicit(&b04_t15_resident_va, memory_order_acquire);
    if (!rva) return;
    /* Check overlap between [va, va+bytes) and [rva, rva+T15_CANVAS_BYTES). */
    bool overlap = (va <= rva) ? ((rva - va) < bytes) : ((va - rva) < T15_CANVAS_BYTES);
    if (!overlap) return;

    if (reason == T15_SYNC_FREE) {
        /* Caller already holds b04_heap_lock() and disarmed overlapping trap pages. */
        mutexLock(&t15.lock);
        if (t15.has_canvas && t15.resident_va == rva) {
            atomic_store_explicit(&b04_t15_dirty_va, 0u, memory_order_release);
            atomic_store_explicit(&b04_t15_resident_va, 0u, memory_order_release);
            t15.dirty = false;
            t15.has_canvas = false;
            t15.resident_va = 0u;
            t15.batch.layers = 0u;
            t15.batch_slot_mask = 0u;
            ++t15.sync_counts[T15_SYNC_FREE];
        }
        mutexUnlock(&t15.lock);
        return;
    }

    if (atomic_load_explicit(&b04_t15_dirty_va, memory_order_acquire) == rva) {
        b04_t15_sync_to_cpu(rva, reason);
    } else {
        /* Canvas was resident (e.g. in VERIFY mode or post-present) and CPU is now modifying it. */
        mutexLock(&t15.lock);
        if (t15.has_canvas && t15.resident_va == rva) {
            if (t15.batch.layers > 0u) (void)t15_flush_batch_locked(false, NULL, false);
            atomic_store_explicit(&b04_t15_resident_va, 0u, memory_order_release);
            t15.has_canvas = false;
            t15.resident_va = 0u;
        }
        mutexUnlock(&t15.lock);
    }
}

bool b04_t15_present_frame(uint32_t va, const uint8_t *cpu_bgra,
                           unsigned w, unsigned h, unsigned pitch,
                           uint32_t guest_seq, uint32_t content)
{
    (void)cpu_bgra;
    b04_s11_stamp(guest_seq,S11_DIRECT,armGetSystemTick());
    if (atomic_load_explicit(&b04_t15_mode, memory_order_acquire) != T15_RESIDENT ||
        !t15.initialized || atomic_load_explicit(&b04_t15_resident_va, memory_order_acquire) != va){
        b04_s11_stamp(guest_seq,S11_FALLBACK,S11_RESIDENT);
        return false;
    }
    if (w != W || h != H || pitch != W * 4u){
        b04_s11_stamp(guest_seq,S11_FALLBACK,S11_SHAPE);
        return false;
    }

    uint64_t t0 = armGetSystemTick();
    if (atomic_flag_test_and_set_explicit(&writer, memory_order_acquire)) {
        ++g.drops;
        b04_s11_stamp(guest_seq,S11_FALLBACK,S11_BUSY);
        return false;
    }
    FrameSlot *s = NULL;
    bool ok = false;
    uint64_t blocked = 0;
    for (;;) {
        for (unsigned i = 0; i < NSLOT; ++i) {
            unsigned state = FREE_SLOT;
            if (atomic_compare_exchange_strong(&g.slot[i].state, &state, WRITING)) {
                s = &g.slot[i];
                break;
            }
        }
        if (s || !t14_gpu_fifo) break;
        if (!blocked) {
            blocked = armGetSystemTick();
            atomic_store(&t14_gpu_waiting, 1u);
            continue;
        }
        uint64_t elapsed = armGetSystemTick() - blocked;
        if (elapsed >= 960000u) break;
        uint64_t ns = (960000u - elapsed) * 10000u / 192u;
        (void)waitSingle(waiterForUEvent(&t14_gpu_free), ns > 2000000u ? 2000000u : ns);
    }
    if (blocked) {
        atomic_store(&t14_gpu_waiting, 0u);
        b04_sw_gpu_waited(blocked, s == NULL);
    }
    if(blocked)b04_s11_stamp(guest_seq,S11_WAIT,armGetSystemTick()-blocked);
    if (!s) {
        s11_full(guest_seq);
        b04_s11_stamp(guest_seq,S11_FALLBACK,S11_FULL);
        goto finish;
    }
    b04_s11_stamp(guest_seq,S11_SLOT,1u+(unsigned)(s-g.slot));

    mutexLock(&t15.lock);
    if (!t15.has_canvas || t15.resident_va != va ||
        !t15_flush_batch_locked(true, s, false)) {
        b04_s11_stamp(guest_seq,S11_FALLBACK,S11_CANVAS);
        mutexUnlock(&t15.lock);
        s->state = FREE_SLOT;
        goto finish;
    }
    uint32_t digest = content ? content : t15.frame_digest;
    t15.frame_digest = 0u;
    ++t15.frames_direct;
    t15.present_ticks += armGetSystemTick() - t0;
    mutexUnlock(&t15.lock);

    s->overlay = false;
    s->wide = false;
    s->gpu_direct = true;
    s->copy_ticks = armGetSystemTick() - t0;
    s->guest_seq = guest_seq;
    s->content = digest;
    s->seq = ++g.serial;
    s->pub_tick = armGetSystemTick();
    g.game = true;
    ++g.published;
    b04_s11_stamp(guest_seq,S11_READY,s->pub_tick);
    atomic_store_explicit(&s->state, READY, memory_order_release);
    ok = true;

finish:
    atomic_flag_clear_explicit(&writer, memory_order_release);
    if (!ok) ++g.drops;
    return ok;
}

void b04_t15_verify_present(uint32_t va, const uint8_t *cpu_bgra, uint32_t frame)
{
    if (atomic_load_explicit(&b04_t15_mode, memory_order_acquire) != T15_VERIFY)
        return;
    if (!t15.initialized || !cpu_bgra) return;
    mutexLock(&t15.lock);
    if (!t15.has_canvas || t15.resident_va != va) {
        mutexUnlock(&t15.lock);
        return;
    }
    if (!t15_flush_batch_locked(false, NULL, true)) {
        mutexUnlock(&t15.lock);
        return;
    }
    const uint8_t *gpu = (const uint8_t *)dkMemBlockGetCpuAddr(t15.readback_mem);
    if (memcmp(gpu, cpu_bgra, T15_CANVAS_BYTES) != 0) {
        unsigned bad = 0u, first = 0u;
        for (unsigned i = 0; i < T15_CANVAS_BYTES; ++i) {
            if (gpu[i] != cpu_bgra[i]) {
                if (!bad) first = i;
                ++bad;
            }
        }
        ++t15.verify_mismatches;
        char msg[192];
        snprintf(msg, sizeof(msg),
                 "T15_DIFF frame=%u bad_bytes=%u first=%u cpu=%u gpu=%u -> fallback=cpu",
                 frame, bad, first, (unsigned)cpu_bgra[first], (unsigned)gpu[first]);
        t15_fault_locked(msg);
        mutexUnlock(&t15.lock);
        return;
    }
    ++t15.verified_frames;
    if (t15.verified_frames <= 5u || (t15.verified_frames % 50u) == 0u ||
        t15.verified_frames == b04_t15_verify_limit) {
        char msg[192];
        snprintf(msg, sizeof(msg),
                 "T15_VERIFY frame=%u verified=%u mismatches=%u draws=%llu batches=%llu",
                 frame, t15.verified_frames, t15.verify_mismatches,
                 (unsigned long long)t15.draws_enqueued,
                 (unsigned long long)t15.batches_flushed);
        b04_sw_evidence(msg);
    }
    if (t15.verified_frames >= b04_t15_verify_limit) {
        atomic_store_explicit(&b04_t15_mode, T15_OFF, memory_order_release);
        b04_sw_evidence("T15_VERIFY_DONE status=PASS limit_reached");
    }
    mutexUnlock(&t15.lock);
}

void b04_t15_report(void)
{
    if (!t15.initialized) return;
    char msg[512];
    snprintf(msg, sizeof(msg),
             "T15_STATS mode=%u draws=%llu clears=%llu batches=%llu layers=%llu "
             "direct_frames=%llu canvas_up=%llu gen_hits=%llu cmp_hits=%llu row_up=%llu "
             "up_bytes=%llu reuse_bytes=%llu stage_us=%llu pres_us=%llu sync_us=%llu "
             "pool_flush=%llu,%llu,%llu,%llu "
             "syncs=mem:%u,span:%u,fb:%u,clr:%u,blur:%u,blit:%u,free:%u,fgn:%u "
             "verified=%u bad=%u",
             atomic_load_explicit(&b04_t15_mode, memory_order_relaxed),
             (unsigned long long)t15.draws_enqueued,
             (unsigned long long)t15.clears_gpu,
             (unsigned long long)t15.batches_flushed,
             (unsigned long long)t15.layers_flushed,
             (unsigned long long)t15.frames_direct,
             (unsigned long long)t15.canvas_uploads,
             (unsigned long long)t15.pool_gen_hits,
             (unsigned long long)t15.pool_cmp_hits,
             (unsigned long long)t15.pool_row_uploads,
             (unsigned long long)t15.upload_bytes,
             (unsigned long long)t15.reused_bytes,
             (unsigned long long)(t15.stage_ticks * 5ull / 96ull),
             (unsigned long long)(t15.present_ticks * 5ull / 96ull),
             (unsigned long long)(t15.sync_ticks * 5ull / 96ull),
             (unsigned long long)t15.pool_flush_calls,
             (unsigned long long)t15.pool_flush_bytes,
             (unsigned long long)t15.pool_flush_old_calls,
             (unsigned long long)t15.pool_flush_old_bytes,
             t15.sync_counts[0], t15.sync_counts[1], t15.sync_counts[2], t15.sync_counts[3],
             t15.sync_counts[4], t15.sync_counts[5], t15.sync_counts[6], t15.sync_counts[7],
             t15.verified_frames, t15.verify_mismatches);
    b04_sw_evidence(msg);
    if (t29a_requested) {
        snprintf(msg, sizeof(msg),
                 "T29A_LAYER_CACHE_REPORT mode=1 slots=12 extra_bytes=0 "
                 "pinned_reuse=%llu cow_slots=%llu flush_retries=%llu up_bytes=%llu reuse_bytes=%llu",
                 (unsigned long long)t15.t29a_pinned_reuse,
                 (unsigned long long)t15.t29a_cow_slots,
                 (unsigned long long)t15.t29a_flush_retries,
                 (unsigned long long)t15.upload_bytes,
                 (unsigned long long)t15.reused_bytes);
        b04_sw_evidence(msg);
    }
}

void b04_t15_shutdown(void)
{
    if (!t15.initialized) return;
    b04_t15_report();
    atomic_store_explicit(&b04_t15_mode, T15_OFF, memory_order_release);
    atomic_store_explicit(&b04_t15_dirty_va, 0u, memory_order_release);
    atomic_store_explicit(&b04_t15_resident_va, 0u, memory_order_release);
    b04_t15_disarm_canvas_pages();
    if (g.replay.q && !dkQueueIsInErrorState(g.replay.q)) {
        dkQueueWaitIdle(g.replay.q);
    }
    for (unsigned i = 0; i < T15_INFLIGHT; ++i) {
        if (t15.ring[i].cb) {
            dkCmdBufDestroy(t15.ring[i].cb);
            t15.ring[i].cb = NULL;
        }
    }
    t15.initialized = false;
}
