#ifndef B04_T39_RUNTIME_H
#define B04_T39_RUNTIME_H

#include <stdint.h>
#include <stddef.h>
#include "../pack/pack.h"
#include "../pack/instance.h"
#include "../record/command_record.h"
#include "../vm/vm.h"
#include "../reference/ref_trace.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Tickets 13-18 (T39): Four-layer vertical slice uniting:
 *   1. SP35 v1 precompiled pack (from PC compiler / rewrite metadata)
 *   2. Safe mount/bind + preflight + three-mode switch (off/shadow/native)
 *   3. Native ARM64 / Win64 ScriptVm bounded execution
 *   4. Engine consumer adapter (BcrBackend) with record-only shadow separation
 *
 * When a pack is missing, invalid, or unsupported, T39 falls back cleanly to
 * the reference path without altering game state or double-dispatching.
 */

typedef enum T39Mode {
    T39_MODE_OFF = 0,
    T39_MODE_SHADOW = 1,
    T39_MODE_NATIVE = 2
} T39Mode;

typedef struct T39Stats {
    uint32_t mode;
    uint32_t preflight_ok;
    uint32_t preflight_fallback;
    uint32_t fallback_missing_pack;
    uint32_t fallback_mount_err;
    uint32_t native_steps;
    uint32_t ref_scan_count;     /* must stay 0 for supported segments */
    uint32_t ref_eval_count;     /* must stay 0 for supported segments */
    uint32_t shadow_cmds;        /* record-only cmds in shadow mode */
    uint32_t native_cmds;        /* real engine cmds in native mode */
    uint32_t show_cmds;          /* BCR_KIND_SHOW_TEXT submissions */
    uint32_t visible_lines;      /* visible text lines delivered */
    uint32_t wait_count;         /* times VM entered VM_WAIT_INPUT */
    uint32_t advance_count;      /* valid single advances consumed */
    uint32_t duplicate_acks;     /* ignored duplicate acks */
    uint32_t final_vm_state;
} T39Stats;

typedef void (*T39EmitLineFn)(const char *line);
typedef int  (*T39RealShowFn)(void *ctx, uint32_t text_id, const char *text);

typedef struct T39Session {
    T39Mode mode;
    T39Stats stats;
    ScriptPackage *pkg;
    ScriptInstance inst;
    ScriptVm vm;
    BcrBackend backend;
    RefTrace trace;
    T39RealShowFn real_show;
    void *real_ctx;
    int mounted;
    int bound;
} T39Session;

void t39_session_init(T39Session *s, T39Mode mode, T39RealShowFn real_show, void *real_ctx);
void t39_session_close(T39Session *s);

/* Preflight & mount an immutable SP35 v1 pack (NULL bytes / 0 len = missing pack).
 * Returns 1 if ready for native/shadow execution, 0 if fallen back to reference. */
int t39_session_mount(T39Session *s, const uint8_t *pack_bytes, size_t pack_len,
                      const ScriptRequirements *req, uint64_t instance_id,
                      uint64_t generation, uint64_t target, uint8_t visible_flag);

/* Execute bounded steps on owner_thread; returns resulting VmState. */
enum VmState t39_session_run(T39Session *s, uint64_t owner_thread, uint32_t budget);

/* Deliver one async completion receipt or one valid input advance. */
int t39_session_ack(T39Session *s, const BcrCompletion *completion);
int t39_session_advance(T39Session *s, uint64_t input_mask);

/* Parse mode text ("off" / "shadow" / "native"). Defaults to T39_MODE_OFF. */
T39Mode t39_parse_mode(const char *text);

/* Emit one compact diagnostic line for Switch / Win64 logs. */
void t39_format_report(const T39Session *s, const char *tag, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
