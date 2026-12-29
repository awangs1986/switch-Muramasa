#ifndef ENGINE_UI_T18_DISPLAY_ADAPTER_H
#define ENGINE_UI_T18_DISPLAY_ADAPTER_H

#include <stddef.h>
#include <stdint.h>

#include "../record/command_record.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Pure C11 display-interface adapter and read-only phase/parity verifier for
 * ticket 18 (SetTextEXH / name-box / glyph / frame alignment).
 *
 * The module owns fixed-size storage only: no heap, clock, random source,
 * filesystem, renderer, or platform dependency.  It bridges the T38
 * BcrBackend dispatch callback to a caller-supplied display engine while
 * preserving three hard invariants:
 *   - a single owner thread (foreign callers are rejected before any write);
 *   - an anti-double-draw line guard (no second submit_text for a repeated
 *     command sequence or for an active line that has not been legally
 *     advanced/reset);
 *   - read-only observation in SHADOW mode (apply_var/submit_text are never
 *     invoked) and exactly one submit_text call in NATIVE mode.
 *
 * Raw story text is never stored in T18DisplayStyle/T18DisplayCommit or in the
 * adapter.  Only derived style metadata and hashes/counts are retained.
 */

#ifndef T18_DISP_MAX_COMMITS
#define T18_DISP_MAX_COMMITS 64u
#endif
#ifndef T18_DISP_MAX_SEEN
#define T18_DISP_MAX_SEEN 64u
#endif
#ifndef T18_DISP_MAX_INSTANCES
#define T18_DISP_MAX_INSTANCES 8u
#endif

typedef enum T18DisplayMode {
    T18_DISP_OFF = 0,
    T18_DISP_SHADOW = 1,
    T18_DISP_NATIVE = 2
} T18DisplayMode;

/* Desensitized SetTextEXH / TypeBeginHIO style parameters.  name_hash64 is a
 * one-way hash of name-box metadata (never the raw name prose). */
typedef struct T18DisplayStyle {
    uint32_t box_id;
    uint32_t font_size;
    uint32_t text_speed_ms;
    uint32_t name_box_present;
    uint64_t name_hash64;
    uint32_t style_flags;
} T18DisplayStyle;

/* One accepted display line.  committed_to_engine is 0 in SHADOW and 1 in
 * NATIVE.  engine_seq is the unique sequence returned by submit_text (0 when
 * the engine was not written). */
typedef struct T18DisplayCommit {
    uint64_t sequence;
    uint64_t instance_id;
    uint64_t generation;
    uint64_t owner_thread;
    uint32_t text_id;
    uint32_t box_id;
    uint32_t glyph_count;
    uint32_t dbcs_count;
    uint64_t glyph_stream_hash64;
    uint32_t frame_seq;
    uint32_t committed_to_engine;
    T18DisplayStyle style;
    uint64_t engine_seq;
} T18DisplayCommit;

/* Real display-engine boundary supplied by the integrator.  apply_var is the
 * TypeBeginHIO/SetTextEXH variable-write seam; it is NEVER called in OFF or
 * SHADOW mode.  observe_glyphs is strictly read-only and may be called in
 * SHADOW and NATIVE modes to snapshot the current glyph/frame phase. */
typedef struct T18EngineDisplayOps {
    int (*apply_var)(void *ctx, const char *name, uint8_t type,
                     double num_val, const char *str_val);
    int (*submit_text)(void *ctx, uint32_t text_id,
                       const T18DisplayStyle *style,
                       uint64_t *out_engine_seq);
    int (*observe_glyphs)(void *ctx, uint32_t *out_glyphs,
                          uint32_t *out_dbcs, uint64_t *out_glyph_h,
                          uint32_t *out_frame_seq);
} T18EngineDisplayOps;

/* Parity mismatch bitmask used by t18_disp_verify_parity. */
#define T18_PARITY_MISMATCH_NONE               0u
#define T18_PARITY_MISMATCH_TEXT_ID            (1u << 0u)
#define T18_PARITY_MISMATCH_BOX_ID             (1u << 1u)
#define T18_PARITY_MISMATCH_NAME_HASH64        (1u << 2u)
#define T18_PARITY_MISMATCH_GLYPH_COUNT        (1u << 3u)
#define T18_PARITY_MISMATCH_DBCS_COUNT         (1u << 4u)
#define T18_PARITY_MISMATCH_GLYPH_STREAM_HASH64 (1u << 5u)
#define T18_PARITY_MISMATCH_STYLE_FLAGS        (1u << 6u)
#define T18_PARITY_MISMATCH_ALL                0x7Fu

#define T18_PARITY_OK        0
#define T18_PARITY_MISMATCH  1
#define T18_PARITY_INVALID  -1

typedef struct T18DisplaySeenKey {
    uint64_t instance_id;
    uint64_t generation;
    uint64_t sequence;
} T18DisplaySeenKey;

typedef struct T18DisplayInstanceTrack {
    uint64_t instance_id;
    uint64_t generation;
} T18DisplayInstanceTrack;

typedef struct T18DisplayAdapter {
    T18DisplayMode mode;
    uint64_t owner_thread;
    T18EngineDisplayOps ops;
    void *ops_ctx;
    uint32_t initialized;

    /* Rejection / commit counters. */
    uint32_t foreign_thread_rejects;
    uint32_t double_draw_blocked;
    uint32_t stale_generation_rejects;
    uint32_t off_rejects;
    uint32_t invalid_rejects;
    uint32_t full_rejects;
    uint32_t engine_rejects;
    uint32_t shadow_commits;
    uint32_t native_commits;
    uint32_t engine_submit_count;
    uint32_t dispatch_count;
    uint32_t reset_count;

    /* Recorded accepted lines (fixed capacity, chronological). */
    uint32_t commit_count;
    T18DisplayCommit commits[T18_DISP_MAX_COMMITS];

    /* Active-line anti-double-draw guard. */
    uint32_t active;
    uint32_t active_commit_index;
    uint32_t active_text_id;
    uint64_t active_sequence;
    uint64_t active_instance_id;
    uint64_t active_generation;

    /* Read-only glyph-phase observation for the active line. */
    uint32_t glyph_phase_records;
    uint32_t glyph_phase_mismatches;
    uint32_t observed_text_id;
    uint32_t observed_glyph_count;
    uint32_t observed_dbcs_count;
    uint64_t observed_glyph_stream_hash64;
    uint32_t observed_frame_seq;

    /* Fixed-capacity duplicate-sequence and generation history. */
    uint32_t seen_count;
    T18DisplaySeenKey seen[T18_DISP_MAX_SEEN];
    uint32_t instance_count;
    T18DisplayInstanceTrack instances[T18_DISP_MAX_INSTANCES];
} T18DisplayAdapter;

/* Initialize an adapter in OFF, SHADOW, or NATIVE mode.  ops may be NULL for
 * OFF/SHADOW; NATIVE requires ops->submit_text.  ops is copied by value and
 * ops_ctx is passed back verbatim to callbacks. */
void t18_disp_init(T18DisplayAdapter *a, T18DisplayMode mode,
                   uint64_t owner_thread, const T18EngineDisplayOps *ops,
                   void *ops_ctx);

/* BcrBackend-compatible dispatch callback.
 *
 * Pre-commit rejections return BCR_OK with reply->disposition set to
 * BCR_DISPOSE_REJECT_PRECOMMIT so BcrBackend records them as explicit
 * rejections rather than unknown outcomes.  Accepted SHOW_TEXT commands
 * return BCR_OK with BCR_DISPOSE_IMMEDIATE.  Null arguments return
 * BCR_ERR_NULL_ARGUMENT. */
BcrError t18_disp_dispatch(T18DisplayAdapter *a, const BcrCommand *cmd,
                           BcrEngineReply *reply);

/* Record/check a read-only glyph observation for the currently active line.
 * Returns 1 when text_id matches the active line and glyphs is nonzero (and
 * dbcs <= glyphs), updating the active T18DisplayCommit; returns 0 on a
 * mismatch, missing active line, or invalid observation.  Never infers a
 * glyph count (in particular, never guesses a three-glyph phrase). */
int t18_disp_record_glyph_phase(T18DisplayAdapter *a, uint32_t text_id,
                                uint32_t glyphs, uint32_t dbcs,
                                uint64_t glyph_h, uint32_t frame_seq);

/* Compare reference and native commits field by field into an exact bitmask
 * (T18_PARITY_MISMATCH_*).  Returns T18_PARITY_OK (0) when the mask is zero,
 * T18_PARITY_MISMATCH (1) when one or more bits differ, and
 * T18_PARITY_INVALID (-1) for a NULL commit pointer. */
int t18_disp_verify_parity(const T18DisplayCommit *ref_c,
                           const T18DisplayCommit *nat_c,
                           uint32_t *out_mismatch_mask);

/* Unlock the next line.  The caller must invoke this only after a legal
 * wait-advance has completed.  Commit history and duplicate-sequence guards
 * remain intact across resets. */
void t18_disp_reset_active_line(T18DisplayAdapter *a);

#ifdef __cplusplus
}
#endif

#endif
