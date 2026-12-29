#ifndef RCV_RECOVERY_RECORD_H
#define RCV_RECOVERY_RECORD_H

#include <stddef.h>
#include <stdint.h>

#include "command_record.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Pure C11 committed-command recovery layer built on the T38 BcrBackend.
 * It prechecks a whole script segment, submits commands through the existing
 * exactly-once command ledger, and records the recovery point when a command
 * is accepted without a receipt, has an unknown result, is cancelled, or is
 * settled by a late/duplicate/stale notification. It never allocates, reads a
 * clock, touches files, or calls a device.
 */

#define RCV_MAX_SEGMENT 24u
#define RCV_NO_INDEX 0xFFFFFFFFu
#define RCV_CANCEL_RESULT_CODE (-987654321)

typedef enum RcvDomain {
    RCV_DOMAIN_VOICE = 1,
    RCV_DOMAIN_LAYER = 2,
    RCV_DOMAIN_SAVE = 3,
    RCV_DOMAIN_FLAG = 4,
    RCV_DOMAIN_INPUT = 5
} RcvDomain;

typedef struct RcvVoiceArgs {
    uint32_t voice_id;
    uint32_t track_id;
    uint32_t volume;
    uint32_t replay_tick;
} RcvVoiceArgs;

typedef struct RcvLayerArgs {
    uint32_t surface_id;
    uint32_t layer;
    uint32_t width;
    uint32_t height;
    uint64_t content_tag;
} RcvLayerArgs;

typedef struct RcvSaveArgs {
    uint32_t slot_id;
    uint32_t reason_code;
    uint64_t save_token;
} RcvSaveArgs;

typedef struct RcvFlagArgs {
    uint32_t flag_id;
    int32_t value;
} RcvFlagArgs;

typedef struct RcvInputArgs {
    uint64_t input_mask;
    uint32_t replay_tick;
} RcvInputArgs;

typedef struct RcvCommandSpec {
    RcvDomain domain;
    uint64_t instance_id;
    uint64_t generation;
    uint64_t sequence;       /* nonzero, strictly increasing per instance+gen */
    uint64_t caller_thread;  /* must match session owner thread */
    BcrOrigin origin;        /* versioned original script position */
    uint32_t resume_statement_no; /* nonzero continuation position */
    union {
        RcvVoiceArgs voice;
        RcvLayerArgs layer;
        RcvSaveArgs save;
        RcvFlagArgs flag;
        RcvInputArgs input;
    } args;
} RcvCommandSpec;

typedef enum RcvState {
    RCV_STATE_PLANNED = 0,
    RCV_STATE_PENDING = 1,
    RCV_STATE_COMMITTED = 2,
    RCV_STATE_FAILED = 3,
    RCV_STATE_UNKNOWN = 4,
    RCV_STATE_CANCELLED = 5,
    RCV_STATE_REJECTED = 6,
    RCV_STATE_ABANDONED = 7
} RcvState;

typedef struct RcvSegmentItem {
    RcvCommandSpec spec;
    RcvState state;
    uint32_t submitted;
} RcvSegmentItem;

typedef struct RcvSegment {
    uint32_t prepared;
    uint64_t segment_id;
    uint32_t count;
    uint32_t cursor; /* next item index that has not been submitted */
    RcvSegmentItem items[RCV_MAX_SEGMENT];
} RcvSegment;

typedef struct RcvRecoveryPoint {
    uint64_t segment_id;
    uint32_t complete;
    uint32_t blocked_index; /* RCV_NO_INDEX when no submitted item blocks */
    RcvState blocked_state;
    uint64_t instance_id;
    uint64_t generation;
    uint64_t sequence;
    BcrOrigin blocked_origin;
    uint32_t blocked_resume_statement_no;
    uint32_t next_index; /* next unsubmitted item index */
    uint32_t next_resume_statement_no; /* 0 when no planned item remains */
} RcvRecoveryPoint;

typedef enum RcvRunStatus {
    RCV_RUN_COMPLETED = 1,
    RCV_RUN_STOPPED_PENDING = 2,
    RCV_RUN_STOPPED_UNKNOWN = 3,
    RCV_RUN_STOPPED_FAILED = 4,
    RCV_RUN_STOPPED_REJECTED = 5,
    RCV_RUN_STOPPED_CANCELLED = 6,
    RCV_RUN_STOPPED_ABANDONED = 7,
    RCV_RUN_BLOCKED_UNRESOLVED = 8,
    RCV_RUN_NOT_PREPARED = 9,
    RCV_RUN_ERROR = 10
} RcvRunStatus;

typedef struct RcvRunResult {
    RcvRunStatus status;
    BcrError error;
    uint32_t submitted_now;
    RcvRecoveryPoint recovery;
} RcvRunResult;

typedef struct RcvCounts {
    uint32_t voice;
    uint32_t layer;
    uint32_t save;
    uint32_t flag;
    uint32_t input;
    uint32_t total;
} RcvCounts;

typedef struct RcvStats {
    uint32_t segments_prechecked;
    uint32_t precheck_rejects;
    uint32_t notifications;
    uint32_t duplicate_notifications;
    uint32_t late_notifications;
    uint32_t stale_generation_notifications;
    uint32_t wrong_thread_notifications;
    uint32_t rejected_notifications;
    uint32_t cancel_applied;
    uint32_t cancel_misses;
    uint32_t blind_replay_rejects;
    uint32_t blocked_resumes;
    uint32_t queries;
    uint32_t generation_replacements;
} RcvStats;

typedef enum RcvCancelStatus {
    RCV_CANCEL_APPLIED = 1,
    RCV_CANCEL_ALREADY_SETTLED = 2,
    RCV_CANCEL_NOT_FOUND = 3,
    RCV_CANCEL_STALE_GENERATION = 4,
    RCV_CANCEL_WRONG_THREAD = 5,
    RCV_CANCEL_INVALID_ARGUMENT = 6,
    RCV_CANCEL_BACKEND_ERROR = 7
} RcvCancelStatus;

typedef struct RcvQueryResult {
    RcvState state;
    RcvDomain domain;
    BcrOrigin origin;
    uint64_t instance_id;
    uint64_t generation;
    uint64_t sequence;
    uint64_t caller_thread;
    int32_t engine_code;
    uint64_t engine_value;
    uint64_t commit_order;
    uint32_t completion_receipts;
    BcrError error;
} RcvQueryResult;

typedef struct RcvSession {
    BcrBackend backend;
    uint64_t owner_thread;
    uint32_t initialized;
    uint32_t last_effect_count;
    RcvCounts counts;
    RcvStats stats;
} RcvSession;

BcrError rcv_session_init(RcvSession *session, uint64_t owner_thread,
                          const BcrBackendOps *ops);
BcrError rcv_bind_instance(RcvSession *session, uint64_t instance_id,
                           uint64_t generation, uint64_t thread_id);
BcrError rcv_replace_generation(RcvSession *session, uint64_t instance_id,
                                uint64_t expected_generation,
                                uint64_t new_generation, uint64_t thread_id);

/* Whole-segment validation before any engine call or journal write. */
BcrError rcv_segment_precheck(RcvSession *session, RcvSegment *segment,
                              uint64_t segment_id,
                              const RcvCommandSpec *specs, uint32_t count,
                              uint32_t *bad_index);

/* Submit planned commands from the recovery cursor; never repeats submitted
 * commands. Stops at pending/unknown/failed/rejected boundaries. */
RcvRunStatus rcv_segment_run(RcvSession *session, RcvSegment *segment,
                             RcvRunResult *result);

/* Pull settled states from the backend ledger into the segment items. */
BcrError rcv_segment_refresh(RcvSession *session, RcvSegment *segment);
void rcv_recovery_point(const RcvSegment *segment,
                        RcvRecoveryPoint *out);

BcrAckStatus rcv_ack(RcvSession *session, const BcrCompletion *completion);
RcvCancelStatus rcv_cancel(RcvSession *session, uint64_t instance_id,
                           uint64_t generation, uint64_t sequence,
                           uint64_t thread_id, uint32_t reason_code);
BcrQueryStatus rcv_query(RcvSession *session, uint64_t instance_id,
                         uint64_t generation, uint64_t sequence,
                         RcvQueryResult *out);

const RcvCounts *rcv_counts(const RcvSession *session);
const RcvStats *rcv_stats(const RcvSession *session);
const BcrStats *rcv_backend_stats(const RcvSession *session);
uint32_t rcv_effect_count(const RcvSession *session);
const BcrEffect *rcv_effect_at(const RcvSession *session, uint32_t index);

const char *rcv_state_name(RcvState state);
const char *rcv_domain_name(RcvDomain domain);
const char *rcv_run_status_name(RcvRunStatus status);

#ifdef __cplusplus
}
#endif

#endif
