#pragma once
/* Call after the last producer and presenter have stopped. */
void b04_ring_finish(void);
/* The early PC-note array often fills while scanning save slots. */
unsigned b04_late_init_mask(void);
unsigned b04_init_bit(unsigned pc);
#ifndef __SWITCH__
int b04_bounded_host_smoke(unsigned *limit,unsigned *frame);
typedef struct {
    unsigned enabled, input_ok;
    volatile uint32_t images, mismatches, canvases, invalid_canvases;
    volatile uint64_t bytes;
} T14CachedSmoke;
extern T14CachedSmoke t14_cached;
unsigned b04_t14_cache_errors(void);
#endif
