/*
 * PLANB-M15-1: NS1 three-core load profiling + Core 1 headroom assessment.
 *
 * Opt-in, bounded, zero-perturbation-when-off diagnostic collector.
 *
 *   sdmc:/muramasa/b04-m15-1.txt
 *     enabled=1
 *     period_ms=250
 *     max_seconds=420
 *     detail=0
 *
 * Missing file, missing `enabled=1`, or any illegal value disables the whole
 * module: m15_init() then creates no thread, allocates no buffer and every
 * entry point below is a no-op (one predictable load and return).
 *
 * What it records (raw tick, 64-bit, one clock: armGetSystemTick):
 *   - whole-core busy per allowed core via InfoType_IdleTickCount
 *   - per-thread CPU ticks via InfoType_ThreadTickCount
 *   - frame timeline (publish/claim/submit + a real content fingerprint)
 *   - phase durations (publisher, presenter CPU/GPU, audio)
 *   - a short busy-vs-sleep calibration that decides whether the two GetInfo
 *     counters are physically trustworthy on this runtime at all.
 *
 * It never moves, re-prioritises or re-schedules an existing thread, never
 * touches core 3, never writes to the SD card from a render lock, and never
 * writes one log line per frame (records go to pre-allocated RAM rings that a
 * single writer thread flushes once per second).
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define M15_THREAD_SLOTS 24

/* Scene ids stored in every CSV row.  The intervals are cut by real events
 * (script milestones, the 0x534818 render gate, the menu rate detector), not
 * by old frame numbers. */
typedef enum {
    M15_SC_BOOT = 0,        /* main() -> first white CSA screen            */
    M15_SC_GATE_STALL = 1,  /* a >=3 s render-gate close (overlay range)   */
    M15_SC_WHITE_TO_TITLE = 2,
    M15_SC_ACTIVE_INTRO = 3,/* first title CG -> main menu candidate       */
    M15_SC_STEADY_MENU = 4,
    M15_SC_COUNT = 5
} M15Scene;

typedef enum {
    M15_ROLE_MAIN = 0,
    M15_ROLE_PRESENTER,
    M15_ROLE_AUDIO,
    M15_ROLE_MONITOR,
    M15_ROLE_INPUT,
    M15_ROLE_SCHED,
    M15_ROLE_GUEST,
    M15_ROLE_SAMPLER,
    M15_ROLE_WRITER,
    M15_ROLE_OTHER,
    M15_ROLE_COUNT
} M15Role;

/* Phase ids.  Aggregated records carry count/total/max; `unit` is "us". */
typedef enum {
    M15_PH_PUBLISH = 0,        /* whole guest publication (copy included)   */
    M15_PH_PUBLISH_COPY,       /* CPU staging memcpy inside publication     */
    M15_PH_GPU_UPLOAD,         /* deko3d upload memcpy + cache flush        */
    M15_PH_GPU_PUBLISH,        /* whole b04_gpu_publish()                   */
    M15_PH_FB_BEGIN,           /* framebufferBegin()                        */
    M15_PH_SCALE,              /* pixel conversion / scaling                */
    M15_PH_CURSOR,             /* cursor overlay draw                       */
    M15_PH_FB_END,             /* framebufferEnd() (submit + display wait)  */
    M15_PH_FINGERPRINT,        /* content fingerprint (instrumentation)     */
    M15_PH_PRESENT_TOTAL,      /* claim -> present return                   */
    M15_PH_PRESENTER_IDLE,     /* presenter between two submissions         */
    M15_PH_PRESENTER_NOSLOT,   /* presenter nap while no READY slot         */
    M15_PH_GPU_ACQUIRE,        /* dkQueueAcquireImage()                     */
    M15_PH_GPU_RECORD,         /* command recording + submit                */
    M15_PH_GPU_PRESENT,        /* dkQueuePresentImage()                     */
    M15_PH_GPU_FENCE,          /* dkFenceWait() poll inside the pump        */
    M15_PH_GPU_PUMP,           /* whole b04_gpu_pump()                      */
    M15_PH_AUDIO_WAIT,         /* audoutWaitPlayFinish()                    */
    M15_PH_AUDIO_MIX,          /* b04_audio_mix_stereo_s16()                */
    M15_PH_AUDIO_APPEND,       /* audoutAppendAudioOutBuffer()              */
    M15_PH_AUDIO_PERIOD,       /* refill period (end to end)                */
    M15_PH_COUNT
} M15Phase;

void m15_init(const char *sdmc_root);
void m15_shutdown(void);
int m15_enabled(void);
const char *m15_run_id(void);
const char *m15_scene_name(int scene);

/* Thread registration: `thread_obj` is libnx's Thread* (NULL on non-Switch
 * builds).  The handle must stay valid until m15_unregister_thread().  Returns
 * slot+1, or 0 when the collector is off / the table is full. */
int m15_register_thread(M15Role role, int guest_id, const void *thread_obj);
void m15_unregister_thread(int slot1);

/* Scene / gate markers, callable from any thread. */
void m15_scene_mark(int scene, const char *source);
void m15_note_gate(int op);          /* 1 = SET/open, 2 = RESET/close */
void m15_note_milestone(const char *name);

/* Frame timeline.  `drops/overw/skipped` are the caller's cumulative counters;
 * the module stores per-frame deltas. */
uint32_t m15_fingerprint(const uint8_t *bgra, uint32_t w, uint32_t h,
                         uint32_t pitch);
void m15_frame(uint32_t id, uint64_t publish, uint64_t claim, uint64_t submit,
               uint32_t content, int ui_only, uint32_t drops_total,
               uint32_t overw_total, uint32_t skipped_total);

/* Phase accumulation (aggregated per phase+scene by the writer thread). */
void m15_phase_accum(M15Phase ph, uint64_t ticks, uint32_t count);
void m15_phase_span(M15Phase ph, uint64_t begin, uint64_t end);

/* audout counters (audio thread only): cumulative values. */
void m15_audio_stat(uint32_t underruns_total, uint32_t append_bad_total,
                    uint32_t refills_total, uint32_t inflight);

#ifdef __cplusplus
}
#endif
