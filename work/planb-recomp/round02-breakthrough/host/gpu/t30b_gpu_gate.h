/* PLANB T30-B GPU producer/teardown ordered-stop gate.
 *
 * Header-only so host/gpu/gpu.c and the deterministic offline fixture compile
 * the exact same state machine.  Default OFF in gpu.c: no gate call is made
 * and the original publish/exit paths run unchanged.  When enabled:
 *
 *   producer:
 *     enter() rejects while closing; otherwise increments inflight and
 *     rechecks closing, so a close racing the enter either waits for this
 *     producer or makes the producer reject before touching any GPU state.
 *   teardown:
 *     begin_close() clears accepting, then the caller waits for inflight==0
 *     with a bounded timeout.  Only after inflight==0 may resources be
 *     destroyed.  On timeout the caller quarantines all resources (no free,
 *     no destroy) and may retry exit later; late producers stay rejected.
 *
 * No clocks, waits or scheduling policy live in this module; gpu.c owns the
 * bounded wait and keeps the original waits/destruction order untouched.
 */
#ifndef B04_T30B_GPU_GATE_H
#define B04_T30B_GPU_GATE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>

enum {
    T30B_GATE_KIND_PUBLISH = 0,
    T30B_GATE_KIND_COMPUTE = 1
};

typedef struct {
    atomic_int initialized;
    atomic_int accepting;      /* 1 while open, 0 after begin_close */
    atomic_int destroyed;
    atomic_int quarantined;
    atomic_uint inflight;
    atomic_uint peak_inflight;
    atomic_uint admitted_publish;
    atomic_uint admitted_compute;
    atomic_uint rejected_publish;
    atomic_uint rejected_compute;
    atomic_uint close_calls;
    atomic_uint drain_ok;
    atomic_uint drain_timeouts;
    atomic_uint destroyed_marks;
} T30bGpuGate;

static inline void t30b_gate_init(T30bGpuGate *g)
{
    atomic_store_explicit(&g->accepting, 1, memory_order_relaxed);
    atomic_store_explicit(&g->destroyed, 0, memory_order_relaxed);
    atomic_store_explicit(&g->quarantined, 0, memory_order_relaxed);
    atomic_store_explicit(&g->inflight, 0u, memory_order_relaxed);
    atomic_store_explicit(&g->peak_inflight, 0u, memory_order_relaxed);
    atomic_store_explicit(&g->admitted_publish, 0u, memory_order_relaxed);
    atomic_store_explicit(&g->admitted_compute, 0u, memory_order_relaxed);
    atomic_store_explicit(&g->rejected_publish, 0u, memory_order_relaxed);
    atomic_store_explicit(&g->rejected_compute, 0u, memory_order_relaxed);
    atomic_store_explicit(&g->close_calls, 0u, memory_order_relaxed);
    atomic_store_explicit(&g->drain_ok, 0u, memory_order_relaxed);
    atomic_store_explicit(&g->drain_timeouts, 0u, memory_order_relaxed);
    atomic_store_explicit(&g->destroyed_marks, 0u, memory_order_relaxed);
    atomic_store_explicit(&g->initialized, 1, memory_order_release);
}

static inline bool t30b_gate_initialized(const T30bGpuGate *g)
{
    return atomic_load_explicit(&g->initialized, memory_order_acquire) != 0;
}

static inline void t30b_gate_note_reject(T30bGpuGate *g, int kind)
{
    if (kind == T30B_GATE_KIND_COMPUTE)
        atomic_fetch_add_explicit(&g->rejected_compute, 1u, memory_order_relaxed);
    else
        atomic_fetch_add_explicit(&g->rejected_publish, 1u, memory_order_relaxed);
}

static inline void t30b_gate_note_peak(T30bGpuGate *g, unsigned now)
{
    unsigned cur = atomic_load_explicit(&g->peak_inflight, memory_order_relaxed);
    while (now > cur &&
           !atomic_compare_exchange_weak_explicit(&g->peak_inflight, &cur, now,
                                                  memory_order_relaxed,
                                                  memory_order_relaxed)) {
        /* cur is refreshed by the failed compare-exchange */
    }
}

static inline bool t30b_gate_enter(T30bGpuGate *g, int kind)
{
    unsigned now;
    if (atomic_load_explicit(&g->accepting, memory_order_acquire) != 1 ||
        atomic_load_explicit(&g->destroyed, memory_order_acquire) != 0) {
        t30b_gate_note_reject(g, kind);
        return false;
    }
    now = atomic_fetch_add_explicit(&g->inflight, 1u, memory_order_acq_rel) + 1u;
    /* Recheck after enrolling: begin_close may have raced the increment. */
    if (atomic_load_explicit(&g->accepting, memory_order_acquire) != 1 ||
        atomic_load_explicit(&g->destroyed, memory_order_acquire) != 0) {
        atomic_fetch_sub_explicit(&g->inflight, 1u, memory_order_acq_rel);
        t30b_gate_note_reject(g, kind);
        return false;
    }
    t30b_gate_note_peak(g, now);
    if (kind == T30B_GATE_KIND_COMPUTE)
        atomic_fetch_add_explicit(&g->admitted_compute, 1u, memory_order_relaxed);
    else
        atomic_fetch_add_explicit(&g->admitted_publish, 1u, memory_order_relaxed);
    return true;
}

static inline void t30b_gate_leave(T30bGpuGate *g)
{
    atomic_fetch_sub_explicit(&g->inflight, 1u, memory_order_acq_rel);
}

static inline unsigned t30b_gate_inflight(const T30bGpuGate *g)
{
    return atomic_load_explicit(&g->inflight, memory_order_acquire);
}

static inline void t30b_gate_begin_close(T30bGpuGate *g)
{
    atomic_store_explicit(&g->accepting, 0, memory_order_release);
    atomic_fetch_add_explicit(&g->close_calls, 1u, memory_order_relaxed);
}

static inline void t30b_gate_note_drained(T30bGpuGate *g)
{
    atomic_fetch_add_explicit(&g->drain_ok, 1u, memory_order_relaxed);
    atomic_store_explicit(&g->quarantined, 0, memory_order_release);
}

static inline void t30b_gate_note_timeout(T30bGpuGate *g)
{
    atomic_fetch_add_explicit(&g->drain_timeouts, 1u, memory_order_relaxed);
    atomic_store_explicit(&g->quarantined, 1, memory_order_release);
}

static inline void t30b_gate_mark_destroyed(T30bGpuGate *g)
{
    atomic_store_explicit(&g->destroyed, 1, memory_order_release);
    atomic_fetch_add_explicit(&g->destroyed_marks, 1u, memory_order_relaxed);
}

static inline int t30b_gate_is_destroyed(const T30bGpuGate *g)
{
    return atomic_load_explicit(&g->destroyed, memory_order_acquire);
}

static inline int t30b_gate_is_quarantined(const T30bGpuGate *g)
{
    return atomic_load_explicit(&g->quarantined, memory_order_acquire);
}

#endif /* B04_T30B_GPU_GATE_H */
