#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include "t11.h"

/* Plan B T15 — GPU Resident Renderer (T15-1..T15-9).
 * Keeps the active 1024x576 BGRA canvas and source textures resident in GPU
 * memory across consecutive A2/C2/D2/F/421BD0/422EC0 draws and presents
 * directly through M9 deko3d with zero per-draw CPU wait or readback.
 * Any unexpected CPU access to a GPU-dirty canvas traps via the heap page
 * table (zero fast-path instructions) and triggers automatic on-demand sync. */

enum {
    T15_OFF = 0,
    T15_RESIDENT = 1,
    T15_VERIFY = 2
};

enum {
    T15_SYNC_MEM_COLD = 0,
    T15_SYNC_BLIT_SPAN = 1,
    T15_SYNC_DRAW_FALLBACK = 2,
    T15_SYNC_CLEAR = 3,
    T15_SYNC_BLUR = 4,
    T15_SYNC_BITBLT = 5,
    T15_SYNC_FREE = 6,
    T15_SYNC_FOREIGN = 7,
    T15_SYNC_REASONS = 8
};

enum {
    T15_CANVAS_BYTES = GW * GH * 4u,
    T15_POOL_SLOTS = 12,
    T15_INFLIGHT = 4,
    T15_FX_ADD_FULL = 11,
    T15_FX_ADD_PAIR = 12,
    T15_FX_FADE_PAIR = 13,
    T15_FX_TINT_PAIR = 14,
    T15_FX_FILL_PAIR = 15,
    T15_FX_CURVE_COLOR = 16
};

extern atomic_uint b04_t15_mode;
extern atomic_uint b04_t15_fx_mode;
extern atomic_uint b04_t15_dirty_va;
extern atomic_uint b04_t15_resident_va;
extern unsigned b04_t15_min_pixels;
extern unsigned b04_t15_verify_limit;
extern int b04_t25_gpu_enabled(void);

/* Implemented in b04_probe.c (heap-locked page-table trap & source generation). */
void b04_t15_arm_canvas_pages(uint32_t va, uint32_t bytes);
void b04_t15_disarm_canvas_pages(void);
uint32_t b04_t15_src_gen(const void *host_ptr, uint32_t *out_alloc_idx);

/* Implemented in host/gpu/t15_resident.inc (compiled into host/gpu/gpu.c). */
bool b04_t15_enqueue(const T11Draw *d);
bool b04_t15_sync_to_cpu(uint32_t va, unsigned reason);
void b04_t15_invalidate_range(uint32_t va, uint32_t bytes, unsigned reason);
bool b04_t15_clear_canvas(uint32_t va, uint8_t *cpu_canvas);
bool b04_t15_present_frame(uint32_t va, const uint8_t *cpu_bgra,
                           unsigned w, unsigned h, unsigned pitch,
                           uint32_t guest_seq, uint32_t content);
void b04_t15_verify_present(uint32_t va, const uint8_t *cpu_bgra, uint32_t frame);
void b04_t15_report(void);
void b04_t15_shutdown(void);
