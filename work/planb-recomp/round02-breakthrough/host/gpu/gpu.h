#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "blend_rows.h"

typedef struct { uint32_t x,y; bool visible; } B04Cursor;
typedef struct { uint32_t published, shown, drops, phase, skipped; } B04Stats;
#define B04_POOL_WORDS (8u*1024u*576u)

bool b04_gpu_init(const uint8_t arrow[16][16]);
void b04_gpu_exit(void);
bool b04_gpu_publish(const uint8_t *pixels, unsigned w, unsigned h, unsigned pitch, bool overlay,
                     uint32_t guest_seq, uint32_t content);
void b04_gpu_fifo_init(void);
void b04_sw_gpu_waited(uint64_t since, bool timeout);
void b04_sw_gpu_result(uint32_t guest_seq, uint32_t hash, uint64_t ready,
                       uint64_t acquired, uint64_t ended, bool submitted);
bool b04_gpu_pump(B04Cursor cursor);
B04Stats b04_gpu_stats(void);
bool b04_gpu_compute(const Batch *,const uint32_t *,uint32_t,const uint32_t *,uint32_t *);
bool b04_m10_init(void);
/* PLANB-56 M12: M10 shadow/trace capture on the plain CPU presenter.  The
 * capture hooks live in b04_probe.c and never need a deko3d device, so a
 * measurement run must not be forced onto the GPU output path it would then be
 * perturbing. */
bool b04_m10_init_cpu(void);
void b04_m10_end(void);
void b04_s11_m9_init(void);
void b04_s11_m9_drain(void);
void b04_s11_m9_finish(void);
void b04_m9_sample(const char *mode, uint64_t active_ticks, uint64_t now);

