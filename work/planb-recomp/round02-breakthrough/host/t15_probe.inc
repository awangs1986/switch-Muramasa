/* Plan B T15 — Probe-side heap page-table trap & source generation tracker.
 * Included in b04_probe.c after b04_heap_lock() / find_alloc_by_guest().
 *
 * When a 1024x576 canvas is GPU-dirty in T15_RESIDENT mode, its 576 heap pages
 * in b04_heap_page_owner[] are temporarily marked B04_HEAP_PAGE_SLOW under
 * b04_heap_lock(). This adds ZERO instructions to the hot b04_mem_ptr() fast
 * path while guaranteeing that ANY CPU read/write via b04_mem_ptr() traps into
 * b04_mem_ptr_cold() -> b04_t15_sync_to_cpu() automatically. */

static B04_TLS int t15_in_blit_capture;

#if defined(__SWITCH__) && defined(B04_GPU)
#include "gpu/t15_resident.h"

enum { T15_MAX_TRAP_PAGES = (T15_CANVAS_BYTES >> B04_HEAP_PAGE_SHIFT) + 4u };
static uint32_t t15_trap_p0, t15_trap_p1;
static uint16_t t15_trap_saved[T15_MAX_TRAP_PAGES];
static int t15_trap_armed;

void b04_t15_arm_canvas_pages(uint32_t va, uint32_t bytes)
{
    if (!bytes || va < B04_GUEST_HEAP_BASE) return;
    uint32_t off = va - B04_GUEST_HEAP_BASE;
    if (off >= B04_GUEST_HEAP_SIZE || bytes > B04_GUEST_HEAP_SIZE - off) return;
    uint32_t p0 = off >> B04_HEAP_PAGE_SHIFT;
    uint32_t p1 = ((off + bytes - 1u) >> B04_HEAP_PAGE_SHIFT) + 1u;
    if (p1 <= p0 || (p1 - p0) > T15_MAX_TRAP_PAGES) return;

    b04_heap_lock();
    if (t15_trap_armed) {
        for (uint32_t p = t15_trap_p0; p < t15_trap_p1; ++p) {
            if (heap_page_owner[p] == B04_HEAP_PAGE_SLOW && t15_trap_saved[p - t15_trap_p0] != 0u) {
                heap_page_owner[p] = t15_trap_saved[p - t15_trap_p0];
            }
        }
        t15_trap_armed = 0;
    }
    t15_trap_p0 = p0;
    t15_trap_p1 = p1;
    for (uint32_t p = p0; p < p1; ++p) {
        uint16_t cur = heap_page_owner[p];
        t15_trap_saved[p - p0] = (cur != B04_HEAP_PAGE_SLOW) ? cur : 0u;
        if (cur != 0u && cur != B04_HEAP_PAGE_SLOW) {
            heap_page_owner[p] = B04_HEAP_PAGE_SLOW;
        }
    }
    t15_trap_armed = 1;
    b04_heap_unlock();
}

void b04_t15_disarm_canvas_pages(void)
{
    b04_heap_lock();
    if (t15_trap_armed) {
        for (uint32_t p = t15_trap_p0; p < t15_trap_p1; ++p) {
            uint16_t saved = t15_trap_saved[p - t15_trap_p0];
            if (heap_page_owner[p] == B04_HEAP_PAGE_SLOW && saved != 0u) {
                heap_page_owner[p] = saved;
            }
        }
        t15_trap_armed = 0;
        t15_trap_p0 = t15_trap_p1 = 0u;
    }
    b04_heap_unlock();
}

static void b04_t15_disarm_locked_if_overlap(uint32_t va, uint32_t bytes)
{
    if (!t15_trap_armed || !bytes || va < B04_GUEST_HEAP_BASE) return;
    uint32_t off = va - B04_GUEST_HEAP_BASE;
    if (off >= B04_GUEST_HEAP_SIZE) return;
    uint32_t end = (bytes > B04_GUEST_HEAP_SIZE - off) ? B04_GUEST_HEAP_SIZE : (off + bytes);
    uint32_t p0 = off >> B04_HEAP_PAGE_SHIFT;
    uint32_t p1 = ((end - 1u) >> B04_HEAP_PAGE_SHIFT) + 1u;
    if (p1 <= t15_trap_p0 || p0 >= t15_trap_p1) return;
    for (uint32_t p = t15_trap_p0; p < t15_trap_p1; ++p) {
        uint16_t saved = t15_trap_saved[p - t15_trap_p0];
        if (heap_page_owner[p] == B04_HEAP_PAGE_SLOW && saved != 0u) {
            heap_page_owner[p] = saved;
        }
    }
    t15_trap_armed = 0;
    t15_trap_p0 = t15_trap_p1 = 0u;
}

uint32_t b04_t15_src_gen(const void *host_ptr, uint32_t *out_alloc_idx)
{
    static uint32_t mru_idx[16];
    static unsigned mru_next;
    if (out_alloc_idx) *out_alloc_idx = 0u;
    if (!host_ptr) return 0u;
    uintptr_t p = (uintptr_t)host_ptr;
    for (unsigned c = 0; c < 16u; ++c) {
        uint32_t idx = mru_idx[c];
        if (!idx || idx > heap_alloc_highwater) continue;
        const GuestHeapAlloc *a = &heap_allocs[idx - 1u];
        if (!a->active || !a->t15_immutable_img || !a->native_ptr) continue;
        uintptr_t base = (uintptr_t)a->native_ptr;
        if (p >= base && (p - base) < (uintptr_t)a->guest_size) {
            if (out_alloc_idx) *out_alloc_idx = idx;
            return a->t15_gen;
        }
    }
    unsigned hw = heap_alloc_highwater;
    for (unsigned i = 0; i < hw; ++i) {
        const GuestHeapAlloc *a = &heap_allocs[i];
        if (!a->active || !a->t15_immutable_img || !a->native_ptr) continue;
        uintptr_t base = (uintptr_t)a->native_ptr;
        if (p >= base && (p - base) < (uintptr_t)a->guest_size) {
            uint32_t idx = i + 1u;
            mru_idx[mru_next++ & 15u] = idx;
            if (out_alloc_idx) *out_alloc_idx = idx;
            return a->t15_gen;
        }
    }
    return 0u;
}

static void b04_t15_mark_immutable_va(uint32_t va, uint32_t bytes)
{
    if (!atomic_load_explicit(&b04_t15_mode, memory_order_relaxed) || !bytes) return;
    GuestHeapAlloc *a = find_alloc_by_guest(va, bytes);
    if (a && a->active) {
        ++a->t15_gen;
        a->t15_immutable_img = 1u;
    }
}

static void b04_t15_bump_gen_va(uint32_t va, uint32_t bytes)
{
    if (!atomic_load_explicit(&b04_t15_mode, memory_order_relaxed) || !bytes) return;
    if (va < B04_GUEST_HEAP_BASE || (va - B04_GUEST_HEAP_BASE) >= B04_GUEST_HEAP_SIZE) return;
    uint32_t off = va - B04_GUEST_HEAP_BASE;
    uint16_t idx = b04_heap_page_owner[off >> B04_HEAP_PAGE_SHIFT];
    if (idx == 0u) return;
    if (idx != B04_HEAP_PAGE_SLOW && idx <= B04_MAX_HEAP_ALLOCS) {
        GuestHeapAlloc *a = &heap_allocs[idx - 1u];
        if (!a->active || !a->t15_immutable_img) return;
    }
    GuestHeapAlloc *a = find_alloc_by_guest(va, bytes);
    if (a && a->active && a->t15_immutable_img) {
        a->t15_immutable_img = 0u;
        ++a->t15_gen;
    }
}

static inline void b04_t15_check_cold_va(uint32_t address)
{
    uint32_t dva = atomic_load_explicit(&b04_t15_dirty_va, memory_order_acquire);
    if (unlikely(dva != 0u && !t15_in_blit_capture && (address - dva) < T15_CANVAS_BYTES)) {
        b04_t15_sync_to_cpu(dva, T15_SYNC_MEM_COLD);
    }
}

static void b04_t15_check_span_va(uint32_t va, uint32_t bytes, unsigned reason)
{
    if (unlikely(t15_in_blit_capture)) return;
    uint32_t rva = atomic_load_explicit(&b04_t15_resident_va, memory_order_acquire);
    if (unlikely(rva != 0u && bytes != 0u)) {
        bool overlap = (va <= rva) ? ((rva - va) < bytes) : ((va - rva) < T15_CANVAS_BYTES);
        if (overlap) b04_t15_invalidate_range(va, bytes, reason);
    }
}

#else
static inline void b04_t15_disarm_locked_if_overlap(uint32_t va, uint32_t bytes) { (void)va; (void)bytes; }
static inline void b04_t15_mark_immutable_va(uint32_t va, uint32_t bytes) { (void)va; (void)bytes; }
static inline void b04_t15_bump_gen_va(uint32_t va, uint32_t bytes) { (void)va; (void)bytes; }
static inline void b04_t15_check_cold_va(uint32_t address) { (void)address; }
static void b04_t15_check_span_va(uint32_t va, uint32_t bytes, unsigned reason) { (void)va; (void)bytes; (void)reason; }
#endif
