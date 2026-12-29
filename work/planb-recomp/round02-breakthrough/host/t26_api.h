/* PLANB T26 API shared by b04_probe.c, switch_main.c, gpu.c and ring.inc.
 * All new paths are opt-in and default OFF. */
#ifndef B04_T26_API_H
#define B04_T26_API_H

#include <stdint.h>

void b04_t26_init(void);
void b04_t26_flush(void);
void b04_t26_finish(void);
int  b04_t26_trace_enabled(void);

void b04_t26_frame_publish(uint32_t frame_index);
void b04_t26_frame_submit(uint32_t seq, uint32_t hash,
                          uint64_t ready, uint64_t acquired,
                          uint64_t ended, int submitted);
void b04_t26_frame_add_draw_us(uint64_t us);
void b04_t26_frame_wait_note(uint32_t pc, uint64_t begin_us, uint64_t end_us);
void b04_t26_frame_sleep_note(uint64_t us);
void b04_t26_audio_snapshot(uint32_t underruns, uint32_t append_bad,
                            uint32_t inflight, uint64_t mix_max_us);
void b04_t26_sample_pc(unsigned tid, uint32_t pc);

int  b04_t26_route_enabled(void);
int  b04_t26_route_stop_requested(void);
void b04_t26_route_nss(const char *path);
void b04_t26_route_glyph(uint32_t ch, unsigned tid, unsigned pc);
void b04_t26_route_capture(const void *pixels, unsigned seq, uint64_t tick);
int  b04_t26_route_done(void);
void b04_t26_route_finish(void);

#endif
