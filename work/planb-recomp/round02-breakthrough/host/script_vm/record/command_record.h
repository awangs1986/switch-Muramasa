#ifndef BCR_COMMAND_RECORD_H
#define BCR_COMMAND_RECORD_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Standalone, pure C11 command-recording backend fixture for PLANB T38.
 *
 * This directory defines its own interface. It has no engine, platform, clock,
 * random, allocator, or file-system dependency. The caller supplies logical
 * instance/generation/sequence/origin/thread values and a deterministic
 * dispatch callback. Storage is fixed-size and belongs to BcrBackend.
 */

#ifndef BCR_MAX_JOURNAL
#define BCR_MAX_JOURNAL 128u
#endif
#ifndef BCR_MAX_INSTANCES
#define BCR_MAX_INSTANCES 8u
#endif
#ifndef BCR_MAX_FLAGS
#define BCR_MAX_FLAGS 32u
#endif
#ifndef BCR_TEXT_CAP
#define BCR_TEXT_CAP 64u
#endif

/* Versioned original script position. Offsets are byte offsets; statement is
 * the logical statement number and must be nonzero. */
typedef struct BcrOrigin {
    uint32_t script_id;
    uint32_t script_version;
    uint32_t source_offset;
    uint32_t converted_offset;
    uint32_t statement_no;
} BcrOrigin;

typedef enum BcrCommandKind {
    BCR_KIND_SHOW_TEXT = 1,
    BCR_KIND_WAIT_INPUT = 2,
    BCR_KIND_SET_FLAG = 3,
    BCR_KIND_AUDIO_CUE = 4,
    BCR_KIND_PRESENT_FRAME = 5,
    BCR_KIND_SAVE_STATE = 6
} BcrCommandKind;

/* The parameter tag is stored separately from the command kind so a caller
 * can be rejected when the typed payload does not match the command. */
typedef enum BcrParamKind {
    BCR_PARAM_SHOW_TEXT = 1,
    BCR_PARAM_WAIT_INPUT = 2,
    BCR_PARAM_SET_FLAG = 3,
    BCR_PARAM_AUDIO_CUE = 4,
    BCR_PARAM_PRESENT_FRAME = 5,
    BCR_PARAM_SAVE_STATE = 6
} BcrParamKind;

typedef struct BcrShowTextArgs {
    uint32_t text_id;        /* nonzero */
    uint32_t style_id;
    uint32_t box_x;
    uint32_t box_y;
    uint32_t box_w;          /* nonzero */
    uint32_t box_h;          /* nonzero */
    char text[BCR_TEXT_CAP]; /* NUL-terminated, non-empty */
} BcrShowTextArgs;

typedef struct BcrWaitInputArgs {
    uint64_t input_mask;          /* nonzero */
    uint32_t replay_tick;         /* caller-supplied logical tick, not a clock */
    uint32_t resume_statement_no; /* nonzero */
} BcrWaitInputArgs;

typedef struct BcrSetFlagArgs {
    uint32_t flag_id; /* 1..BCR_MAX_FLAGS */
    int32_t value;    /* 0 or 1 */
} BcrSetFlagArgs;

typedef struct BcrAudioCueArgs {
    uint32_t cue_id;   /* nonzero */
    uint32_t track_id; /* nonzero */
    uint32_t volume;   /* 0..100 */
    uint32_t replay_tick;
} BcrAudioCueArgs;

typedef struct BcrPresentFrameArgs {
    uint32_t surface_id; /* nonzero */
    uint32_t layer;      /* 0..31 */
    uint32_t width;      /* nonzero */
    uint32_t height;     /* nonzero */
    uint64_t content_tag;
} BcrPresentFrameArgs;

typedef struct BcrSaveStateArgs {
    uint32_t slot_id;     /* nonzero */
    uint32_t reason_code; /* nonzero */
    uint64_t save_token;
} BcrSaveStateArgs;

typedef struct BcrTypedParams {
    BcrParamKind kind;
    union {
        BcrShowTextArgs show_text;
        BcrWaitInputArgs wait_input;
        BcrSetFlagArgs set_flag;
        BcrAudioCueArgs audio_cue;
        BcrPresentFrameArgs present_frame;
        BcrSaveStateArgs save_state;
    } value;
} BcrTypedParams;

typedef struct BcrCommand {
    uint64_t instance_id;   /* nonzero */
    uint64_t generation;    /* nonzero */
    uint64_t sequence;      /* nonzero, strictly increasing per instance+gen */
    BcrOrigin origin;
    uint64_t caller_thread; /* nonzero and equal to the backend owner thread */
    BcrCommandKind kind;
    BcrTypedParams params;
} BcrCommand;

typedef enum BcrError {
    BCR_OK = 0,
    BCR_ERR_NULL_ARGUMENT,
    BCR_ERR_NOT_INITIALIZED,
    BCR_ERR_BAD_INSTANCE,
    BCR_ERR_BAD_GENERATION,
    BCR_ERR_BAD_SEQUENCE,
    BCR_ERR_BAD_ORIGIN,
    BCR_ERR_BAD_KIND,
    BCR_ERR_PARAM_TAG_MISMATCH,
    BCR_ERR_BAD_PARAMS,
    BCR_ERR_UNKNOWN_INSTANCE,
    BCR_ERR_INSTANCE_EXISTS,
    BCR_ERR_WRONG_THREAD,
    BCR_ERR_STALE_GENERATION,
    BCR_ERR_GENERATION_CONFLICT,
    BCR_ERR_DUPLICATE_SEQUENCE,
    BCR_ERR_NON_MONOTONIC_SEQUENCE,
    BCR_ERR_ENGINE_REJECTED,
    BCR_ERR_BAD_DISPATCH_REPLY,
    BCR_ERR_FULL,
    BCR_ERR_REENTRANT,
    BCR_ERR_UNSUPPORTED
} BcrError;

typedef enum BcrDisposition {
    BCR_DISPOSE_IMMEDIATE = 1,
    BCR_DISPOSE_PENDING = 2,
    BCR_DISPOSE_REJECT_PRECOMMIT = 3,
    BCR_DISPOSE_UNKNOWN = 4
} BcrDisposition;

/* Reply written by the engine dispatch callback. */
typedef struct BcrEngineReply {
    BcrDisposition disposition;
    int32_t result_code;   /* 0 success; nonzero engine result/error */
    uint64_t result_value; /* immediate value or completion token */
} BcrEngineReply;

/* The only engine boundary. A real adapter or deterministic test fixture can
 * implement this callback; the recording backend itself calls no engine. */
typedef BcrError (*BcrDispatchFn)(void *context, const BcrCommand *command,
                                  BcrEngineReply *reply);

typedef struct BcrBackendOps {
    void *context;
    BcrDispatchFn dispatch;
} BcrBackendOps;

typedef enum BcrSubmitStatus {
    BCR_SUBMIT_IMMEDIATE = 1,
    BCR_SUBMIT_PENDING = 2,
    BCR_SUBMIT_REJECTED = 3,
    BCR_SUBMIT_UNKNOWN = 4
} BcrSubmitStatus;

typedef struct BcrSubmitResult {
    BcrSubmitStatus status;
    BcrError error;         /* specific precommit cause when REJECTED */
    int32_t engine_code;    /* engine result/error code, or 0 */
    uint64_t engine_value;  /* engine immediate value, or 0 */
    uint64_t commit_order;  /* nonzero only after a successful commit */
    uint32_t record_index;  /* valid when recorded != 0 */
    uint32_t recorded;      /* 1 if this submission is in the journal */
} BcrSubmitResult;

typedef enum BcrRecordState {
    BCR_RECORD_PENDING = 1,
    BCR_RECORD_IMMEDIATE, /* committed synchronously during submit */
    BCR_RECORD_REJECTED,  /* explicitly rejected before commit */
    BCR_RECORD_UNKNOWN,   /* outcome not yet known */
    BCR_RECORD_COMPLETED, /* committed by one accepted completion receipt */
    BCR_RECORD_FAILED,    /* settled with a nonzero result code */
    BCR_RECORD_ABANDONED  /* old generation retired before completion */
} BcrRecordState;

typedef struct BcrRecord {
    BcrCommand command;
    BcrSubmitStatus submit_status;
    BcrRecordState state;
    BcrError error;      /* validation/callback error, or ENGINE_REJECTED */
    int32_t engine_code;
    uint64_t engine_value;
    uint64_t commit_order;
    uint32_t completion_receipts; /* 0 or 1; duplicates never increment */
} BcrRecord;

typedef struct BcrCompletion {
    uint64_t instance_id;
    uint64_t generation;
    uint64_t sequence;
    uint64_t thread_id;     /* must equal the backend owner thread */
    int32_t result_code;    /* 0 commits; nonzero records failure */
    uint64_t result_value;
} BcrCompletion;

typedef enum BcrAckStatus {
    BCR_ACK_COMMITTED = 0,
    BCR_ACK_FAILED,
    BCR_ACK_DUPLICATE,
    BCR_ACK_WRONG_THREAD,
    BCR_ACK_STALE_GENERATION,
    BCR_ACK_UNKNOWN_COMMAND,
    BCR_ACK_NOT_ACCEPTED,
    BCR_ACK_REENTRANT,
    BCR_ACK_INVALID_ARGUMENT
} BcrAckStatus;

typedef enum BcrQueryStatus {
    BCR_QUERY_FOUND = 0,
    BCR_QUERY_NOT_FOUND,
    BCR_QUERY_INVALID_ARGUMENT
} BcrQueryStatus;

/* One deterministic state-delta record, appended exactly once per successful
 * commit. state_before/state_after are kind-specific:
 *   SHOW_TEXT     last visible text_id
 *   WAIT_INPUT    armed input mask
 *   SET_FLAG      addressed flag value
 *   AUDIO_CUE     last audio track_id
 *   PRESENT_FRAME last presented surface_id
 *   SAVE_STATE    last saved slot_id
 * visible_text is populated for SHOW_TEXT and empty otherwise. */
typedef struct BcrEffect {
    uint64_t commit_order;
    uint64_t instance_id;
    uint64_t generation;
    uint64_t sequence;
    uint64_t thread_id;
    BcrOrigin origin;
    BcrCommandKind kind;
    uint64_t engine_value;
    uint64_t state_before;
    uint64_t state_after;
    char visible_text[BCR_TEXT_CAP];
} BcrEffect;

typedef struct BcrStats {
    uint32_t submissions;         /* non-null submit calls on this backend */
    uint32_t accepted_total;      /* immediate + pending + resolved unknown */
    uint32_t accepted_immediate;
    uint32_t accepted_pending;
    uint32_t accepted_late_unknown;
    uint32_t unknown_count;       /* unresolved outcomes, not in accepted_total */
    uint32_t pending_count;
    uint32_t completed_total;     /* successful commits, each with one effect */
    uint32_t failed_total;        /* accepted commands settled with error */
    uint32_t rejected_precommit;  /* all rejected submissions, sum below */
    uint32_t rejected_validation;
    uint32_t rejected_engine;
    uint32_t rejected_sequence;
    uint32_t rejected_stale_generation;
    uint32_t rejected_wrong_thread;
    uint32_t rejected_full;
    uint32_t rejected_reentrant;  /* reentrant submits; included above */
    uint32_t reentrant_rejects;   /* all guarded API reentry attempts */
    uint32_t engine_calls;
    uint32_t ack_calls;
    uint32_t duplicate_acks;
    uint32_t wrong_thread_acks;
    uint32_t stale_generation_acks;
    uint32_t rejected_acks;
    uint32_t late_unknown_commits; /* unknown resolved successfully */
    uint32_t abandoned_count;
    uint32_t effect_count;
} BcrStats;

typedef struct BcrInstanceState {
    uint64_t instance_id;
    uint64_t generation;
    uint64_t last_sequence;
    uint64_t wait_mask;
    uint32_t last_text_id;
    uint32_t last_audio_track;
    uint32_t last_surface_id;
    uint32_t last_save_slot;
    int32_t flags[BCR_MAX_FLAGS]; /* flag_id 1..BCR_MAX_FLAGS maps here */
    uint32_t bound;
} BcrInstanceState;

/* Fixed-capacity storage. Treat all members as read-only after init; use the
 * functions below and a single caller/owner thread. While the dispatch
 * callback runs, recursive submit, bind, replace-generation, and ack calls on
 * the same backend are rejected with BCR_ERR_REENTRANT / BCR_ACK_REENTRANT. */
typedef struct BcrBackend {
    uint64_t owner_thread;
    BcrBackendOps ops;
    uint32_t initialized;
    uint32_t dispatch_active;
    uint32_t instance_count;
    uint32_t record_count;
    uint64_t next_commit_order;
    BcrInstanceState instances[BCR_MAX_INSTANCES];
    BcrRecord records[BCR_MAX_JOURNAL];
    BcrEffect effects[BCR_MAX_JOURNAL];
    BcrStats stats;
} BcrBackend;

BcrError bcr_backend_init(BcrBackend *backend, uint64_t owner_thread,
                          const BcrBackendOps *ops);
BcrError bcr_backend_bind_instance(BcrBackend *backend, uint64_t instance_id,
                                   uint64_t generation, uint64_t thread_id);
BcrError bcr_backend_replace_generation(BcrBackend *backend,
                                        uint64_t instance_id,
                                        uint64_t expected_generation,
                                        uint64_t new_generation,
                                        uint64_t thread_id);

/* Validation and rejection happen before dispatch. A malformed, wrong-thread,
 * stale-generation, non-monotonic, over-capacity, or reentrant command never
 * invokes the dispatch callback and never changes an effect or visible state. */
BcrSubmitStatus bcr_backend_submit(BcrBackend *backend,
                                   const BcrCommand *command,
                                   BcrSubmitResult *result);

/* First valid completion receipt for a pending or unknown command settles it.
 * Repeated, wrong-thread, stale-generation, and rejected-command receipts do
 * not advance command or completion counts. */
BcrAckStatus bcr_backend_ack(BcrBackend *backend,
                             const BcrCompletion *completion);

/* Read the unique journal entry for an instance+generation+sequence. Exact old
 * generation entries remain queryable after a generation replacement. */
BcrQueryStatus bcr_backend_query(const BcrBackend *backend,
                                 uint64_t instance_id, uint64_t generation,
                                 uint64_t sequence, const BcrRecord **record);

const BcrStats *bcr_backend_stats(const BcrBackend *backend);
uint32_t bcr_backend_record_count(const BcrBackend *backend);
const BcrRecord *bcr_backend_record_at(const BcrBackend *backend,
                                       uint32_t index);
uint32_t bcr_backend_effect_count(const BcrBackend *backend);
const BcrEffect *bcr_backend_effect_at(const BcrBackend *backend,
                                       uint32_t index);
const BcrInstanceState *bcr_backend_instance(const BcrBackend *backend,
                                             uint64_t instance_id);
BcrError bcr_backend_flag(const BcrBackend *backend, uint64_t instance_id,
                          uint32_t flag_id, int32_t *value);

const char *bcr_error_name(BcrError error);
const char *bcr_submit_status_name(BcrSubmitStatus status);
const char *bcr_record_state_name(BcrRecordState state);

#ifdef __cplusplus
}
#endif

#endif
