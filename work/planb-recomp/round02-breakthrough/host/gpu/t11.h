#pragma once
#include "gpu.h"
#include <stdatomic.h>

/* One frame uses at most six 2-plane textures. The host pointers below are
 * borrowed only until b04_t11_submit returns. No Guest address is used by GPU. */
enum { T11_SLOTS=6, T11_STRIDE=1032, T11_PLANE=T11_STRIDE*GH,
       T11_SLOT=2*T11_PLANE, T11_WORDS=T11_SLOT*T11_SLOTS,
       T11_BILERP=9, T11_BILERP_PAIR=10 };
enum { T11_OFF, T11_VERIFY, T11_APPLY, T11_QUEUE, T11_BANDS_VERIFY, T11_BANDS };
typedef struct {
    GpuRow cmd;
    const uint8_t *a, *b;
    uint32_t n;
} T11Row;
typedef struct {
    T11Row rows[GH];
    uint8_t *canvas;
    uint32_t va, frame, kind, pixels, touched;
} T11Draw;
typedef struct {
    uint64_t upload_bytes, reused_bytes, upload_ticks, wait_ticks, read_ticks;
    uint32_t layers,staged,depth;
} T11Cost;

extern atomic_uint b04_t11_mode;
extern unsigned b04_t14_live, b04_t14_helpers, b04_t14_options, b04_t11_mask, b04_t11_from, b04_t11_until, b04_t11_limit;
bool b04_t11_submit(const T11Draw *draw, uint32_t *result, T11Cost *cost);
void b04_t11_cancel(void);
void b04_t11_expect(const void *canvas);
void b04_t11_report(void);
void b04_t11_prefix_request(void);
bool b04_t11_release(void);
