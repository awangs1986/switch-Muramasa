/*
 * t18_preflight.h - Ticket 18 pre-takeover preflight gate and segment
 * transaction contract (pure C11, Win64 + Switch ARM64).
 *
 * The gate is designed to sit directly before the two real script seams
 * (0x473280 config parse and 0x438820 script eval). It is deliberately
 * generic:
 *   - no source length constant (any live buffer length is hashed);
 *   - no preset visible=1 (the caller supplies visible_flag on bind);
 *   - no fixed thread id (any nonzero owner/acting thread is accepted);
 *   - never copies the expected source_id from the pack header: the caller
 *     passes a 32-byte SHA-256 computed from the live buffer, the conversion
 *     rule version, and the expected row offset table.  The gate recomputes
 *     the live SHA-256 and compares it independently with both the caller
 *     expectation and the pack header.
 *
 * A successful check mounts one immutable ScriptPackage.  Independent objects
 * bind to that package and own separate slots/pc/commit ledgers.  Segment
 * batches are validated in full before the first slot write (an unsupported
 * segment rolls back the whole batch with zero side effects), and committed
 * transaction ids are retained fail-closed so committed side effects are
 * never replayed.
 */
#ifndef B04_T18_PREFLIGHT_H
#define B04_T18_PREFLIGHT_H

#include <stddef.h>
#include <stdint.h>

#include "../pack/pack.h"
#include "../pack/instance.h"

#ifdef __cplusplus
extern "C" {
#endif

#define T18_PREFLIGHT_SHA256_BYTES 32u
#ifndef T18_PREFLIGHT_COMMIT_CAP
#define T18_PREFLIGHT_COMMIT_CAP 64u
#endif

typedef enum T18Seam {
    T18_SEAM_CFG_473280 = 1,
    T18_SEAM_EVAL_438820 = 2
} T18Seam;

typedef enum T18PreflightStatus {
    T18_PF_OK = 0,
    T18_PF_ERR_MISSING_PACK,
    T18_PF_ERR_ARGUMENT,
    T18_PF_ERR_HEADER,
    T18_PF_ERR_VERSION,
    T18_PF_ERR_SOURCE,
    T18_PF_ERR_RULES,
    T18_PF_ERR_CAPABILITY,
    T18_PF_ERR_LENGTH,
    T18_PF_ERR_OPCODE,
    T18_PF_ERR_OPERAND,
    T18_PF_ERR_POSITION,
    T18_PF_ERR_END,
    T18_PF_ERR_SEGMENT_TABLE,
    T18_PF_ERR_UNSUPPORTED_SEGMENT,
    T18_PF_ERR_REPLAY,
    T18_PF_ERR_THREAD,
    T18_PF_ERR_STATE,
    T18_PF_ERR_COMMIT_FULL,
    T18_PF_ERR_NOMEM
} T18PreflightStatus;

/* Caller-owned expected row offset table (source -> converted offsets). */
typedef struct T18SegmentOffset {
    uint32_t source_offset;
    uint32_t converted_offset;
} T18SegmentOffset;

/* Inputs for one preflight check at either script seam. */
typedef struct T18PreflightCheck {
    T18Seam seam;                   /* 0x473280 or 0x438820 seam */
    uint64_t owner_thread;          /* any nonzero logical thread id */
    const uint8_t *pack_bytes;      /* NULL / len 0 = missing pack */
    size_t pack_len;
    const uint8_t *live_bytes;      /* actual live guest buffer */
    size_t live_len;
    const uint8_t *live_sha256;     /* computed from live_bytes by caller,
                                     * NEVER copied from the pack header */
    uint32_t encoding;              /* expected CP936 / CP932 */
    uint32_t rewrite_version;       /* expected conversion rule version */
    uint32_t capabilities;          /* supported SP capability bits */
    uint32_t expected_original_bytes;
    uint32_t expected_converted_bytes;
    const T18SegmentOffset *segments; /* expected row offset table */
    uint32_t segment_count;
} T18PreflightCheck;

typedef struct T18PreflightReport {
    T18PreflightStatus status;
    enum ScriptError pack_error;    /* SP_SOURCE / SP_RULES / SP_HEADER /
                                     * SP_LENGTH etc. for pack failures */
    uint32_t seam;
    uint64_t owner_thread;
    uint32_t mounted_now;           /* 1 only when this call mounted */
    uint32_t row_count;
    uint32_t segment_rows_matched;
    uint32_t source_bytes;
    uint32_t converted_bytes;
    uint32_t rewrite_version;
    uint8_t live_sha256[T18_PREFLIGHT_SHA256_BYTES];
} T18PreflightReport;

typedef struct T18Preflight {
    ScriptPackage *package;         /* shared immutable package */
    uint32_t mounted;
    uint8_t accepted_sha256[T18_PREFLIGHT_SHA256_BYTES];
    uint8_t accepted_pack_sha256[T18_PREFLIGHT_SHA256_BYTES];
    uint32_t accepted_encoding;
    uint32_t accepted_rewrite_version;
    uint32_t accepted_capabilities;
    uint32_t accepted_original_bytes;
    uint32_t accepted_converted_bytes;
    uint32_t accepted_segment_count;
    uint32_t accepted_pack_len;
    uint32_t check_ok;
    uint32_t check_reject;
    uint32_t missing_pack;
    uint32_t mount_count;
    uint32_t source_reject;
    uint32_t rules_reject;
    uint32_t header_reject;
    uint32_t length_reject;
    uint32_t segment_reject;
    uint32_t unsupported_reject;
    uint32_t replay_reject;
    uint32_t thread_reject;
    uint32_t commit_count;
} T18Preflight;

typedef struct T18ObjectConfig {
    uint64_t instance_id;           /* nonzero */
    uint64_t generation;            /* nonzero */
    uint64_t target;                /* nonzero */
    uint64_t owner_thread;          /* any nonzero id, never fixed to 3 */
    uint8_t visible_flag;           /* caller-controlled, never forced to 1 */
} T18ObjectConfig;

typedef void (*T18EffectFn)(void *ctx, uint64_t transaction_id,
                            uint32_t write_index, uint32_t slot,
                            uint8_t value);

typedef struct T18SegmentWrite {
    uint32_t segment_index;         /* index into accepted offset table */
    uint32_t slot;                  /* instance slot 0..255 */
    uint32_t capability;            /* SP_STATE / SP_TEXT / SP_INPUT or 0 */
    uint8_t value;
    uint8_t reserved[3];
} T18SegmentWrite;

typedef struct T18SegmentBatch {
    uint64_t transaction_id;        /* nonzero, retained for replay guard */
    const T18SegmentWrite *writes;
    uint32_t write_count;           /* nonzero */
    T18EffectFn effect;             /* optional commit observer */
    void *effect_ctx;
} T18SegmentBatch;

typedef struct T18CommitReport {
    T18PreflightStatus status;
    uint32_t committed_writes;
    uint32_t revision;
    uint32_t failed_index;          /* 0xFFFFFFFFu when not applicable */
    uint32_t replay;
} T18CommitReport;

typedef struct T18Object {
    T18Preflight *gate;
    ScriptInstance instance;
    uint64_t owner_thread;
    uint32_t bound;
    uint32_t busy;
    uint32_t revision;
    uint32_t commit_count;
    uint64_t committed_ids[T18_PREFLIGHT_COMMIT_CAP];
} T18Object;

/* Self-contained FIPS 180-4 SHA-256 one-shot helper. */
void t18_preflight_sha256(const uint8_t *data, size_t len,
                          uint8_t out[T18_PREFLIGHT_SHA256_BYTES]);

void t18_preflight_init(T18Preflight *gate);
void t18_preflight_close(T18Preflight *gate);

/* Validate live identity, rules, header/body and the caller offset table.
 * On success mounts (or verifies) the shared immutable package. */
T18PreflightStatus t18_preflight_check(T18Preflight *gate,
                              const T18PreflightCheck *check,
                              T18PreflightReport *report);

/* Bind one independent mutable object to the gate's shared read-only package. */
T18PreflightStatus t18_preflight_bind(T18Preflight *gate, T18Object *object,
                             const T18ObjectConfig *config);
void t18_object_init(T18Object *object);
void t18_object_close(T18Object *object);

/* Atomically commit a segment batch to one object.  All writes are validated
 * before the first slot changes; duplicate transaction ids are rejected
 * without invoking effects. */
T18PreflightStatus t18_object_commit(T18Object *object, uint64_t acting_thread,
                            const T18SegmentBatch *batch,
                            T18CommitReport *report);

const char *t18_status_name(T18PreflightStatus status);
const char *t18_seam_name(T18Seam seam);
enum ScriptError t18_status_pack_error(T18PreflightStatus status);

#ifdef __cplusplus
}
#endif

#endif /* B04_T18_PREFLIGHT_H */
