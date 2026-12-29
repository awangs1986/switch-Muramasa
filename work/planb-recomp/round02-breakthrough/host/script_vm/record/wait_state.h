#ifndef WSG_WAIT_STATE_H
#define WSG_WAIT_STATE_H

#include <stddef.h>
#include <stdint.h>

#include "command_record.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Standalone, pure C11 asynchronous wait and scene-generation fixture for
 * PLANB T51. It has no clock, random source, allocator, device, or file-system
 * dependency. All time values are caller-supplied logical ticks and all
 * events are injected explicitly through wsg_deliver_event.
 */

#define WSG_MAX_INSTANCES 4u
#define WSG_MAX_ACTIVE_WAITS 16u
#define WSG_MAX_EARLY_EVENTS 16u
#define WSG_MAX_SEEN_EVENTS 32u
#define WSG_MAX_WAKES 128u
#define WSG_MAX_RELEASES 64u
#define WSG_NO_WAIT_ID 0u
#define WSG_NO_INDEX 0xFFFFFFFFu

typedef enum WsgWaitKind {
    WSG_WAIT_TIMER = 1,
    WSG_WAIT_VOICE = 2,
    WSG_WAIT_ANIMATION = 3,
    WSG_WAIT_INPUT = 4,
    WSG_WAIT_RESOURCE = 5
} WsgWaitKind;

typedef enum WsgReasonCode {
    WSG_REASON_TIMER_DEADLINE = 1,
    WSG_REASON_VOICE_TRACK_END = 2,
    WSG_REASON_ANIMATION_END = 3,
    WSG_REASON_INPUT_MASK = 4,
    WSG_REASON_RESOURCE_READY = 5
} WsgReasonCode;

typedef enum WsgOutcome {
    WSG_OUTCOME_EVENT = 1,      /* event matched an already-armed wait */
    WSG_OUTCOME_EVENT_EARLY = 2,/* event was buffered before arm */
    WSG_OUTCOME_TIMEOUT = 3,
    WSG_OUTCOME_CANCELLED = 4,
    WSG_OUTCOME_ABANDONED = 5   /* old generation retired by scene/save load */
} WsgOutcome;

typedef enum WsgError {
    WSG_OK = 0,
    WSG_ERR_NULL_ARGUMENT,
    WSG_ERR_NOT_INITIALIZED,
    WSG_ERR_BAD_INSTANCE,
    WSG_ERR_BAD_GENERATION,
    WSG_ERR_UNKNOWN_INSTANCE,
    WSG_ERR_INSTANCE_EXISTS,
    WSG_ERR_GENERATION_CONFLICT,
    WSG_ERR_STALE_GENERATION,
    WSG_ERR_FUTURE_GENERATION,
    WSG_ERR_WRONG_THREAD,
    WSG_ERR_BAD_KIND,
    WSG_ERR_BAD_PARAMS,
    WSG_ERR_BAD_ORIGIN,
    WSG_ERR_BAD_TICK,
    WSG_ERR_FULL,
    WSG_ERR_NOT_FOUND
} WsgError;

/*
 * Logical condition for a wait. Field use by kind:
 *   TIMER      id = timer id (nonzero), timeout_tick is mandatory deadline
 *   VOICE      id = voice id (nonzero), aux_id = track id (nonzero)
 *   ANIMATION  id = animation id (nonzero), aux_id = channel
 *   INPUT      mask = required input bits (nonzero)
 *   RESOURCE   id = resource id (nonzero), aux_id = optional kind tag
 */
typedef struct WsgCondition {
    uint32_t id;
    uint32_t aux_id;
    uint64_t mask;
} WsgCondition;

typedef struct WsgWaitSpec {
    uint64_t instance_id;
    uint64_t generation;
    uint64_t caller_thread; /* must equal manager owner thread */
    WsgWaitKind kind;
    uint32_t reason_code;   /* nonzero reason recorded in wake log */
    WsgCondition condition;
    BcrOrigin origin;       /* versioned original script position */
    uint32_t resume_statement_no; /* nonzero continuation position */
    uint32_t resume_offset; /* converted continuation byte offset */
    uint64_t timeout_tick;  /* 0 = no timeout; TIMER requires nonzero */
} WsgWaitSpec;

typedef struct WsgEvent {
    uint64_t instance_id;
    uint64_t generation;
    uint64_t caller_thread; /* must equal manager owner thread */
    uint64_t event_id;      /* nonzero stable input identity */
    WsgWaitKind kind;
    uint64_t logical_tick;  /* caller-supplied logical tick */
    uint64_t payload_id;
    uint64_t payload_aux;
    uint64_t payload_mask;
} WsgEvent;

typedef struct WsgWake {
    uint64_t wake_seq;      /* monotonic append order, starts at 1 */
    uint64_t instance_id;
    uint64_t generation;
    uint64_t wait_id;       /* nonzero per instance+generation */
    uint64_t event_id;      /* event identity, 0 for timeout/cancel/abandon */
    uint64_t caller_thread;
    WsgWaitKind kind;
    uint32_t reason_code;
    WsgCondition condition;
    BcrOrigin origin;
    uint32_t resume_statement_no;
    uint32_t resume_offset;
    WsgOutcome outcome;
    uint64_t completion_tick;
    uint32_t cancel_reason; /* nonzero for CANCELLED, 0 otherwise */
    uint32_t active_before; /* armed wait count before state transition */
    uint32_t active_after;  /* armed wait count after state transition */
    uint32_t resource_released;
} WsgWake;

typedef struct WsgRelease {
    uint64_t release_seq;
    uint64_t instance_id;
    uint64_t generation;
    uint64_t wait_id;
    uint32_t resource_id;
    WsgOutcome trigger;
} WsgRelease;

typedef struct WsgWaitEntry {
    uint64_t wait_id;
    WsgWaitSpec spec;
} WsgWaitEntry;

typedef struct WsgSeenEvent {
    uint64_t kind;
    uint64_t event_id;
} WsgSeenEvent;

typedef struct WsgInstanceState {
    uint32_t bound;
    uint64_t instance_id;
    uint64_t generation;
    uint64_t next_wait_id;
    uint32_t wait_count;
    WsgWaitEntry waits[WSG_MAX_ACTIVE_WAITS];
    uint32_t early_count;
    WsgEvent early[WSG_MAX_EARLY_EVENTS];
    uint32_t seen_count;
    uint32_t seen_next;
    WsgSeenEvent seen[WSG_MAX_SEEN_EVENTS];
} WsgInstanceState;

typedef struct WsgStats {
    uint32_t arm_attempts;
    uint32_t arms_armed;
    uint32_t arms_immediate;
    uint32_t arm_rejects;
    uint32_t events;
    uint32_t events_matched;
    uint32_t events_buffered_early;
    uint32_t events_early_consumed;
    uint32_t duplicate_events;
    uint32_t stale_events;
    uint32_t future_events;
    uint32_t stale_attempts;
    uint32_t timeouts;
    uint32_t cancels;
    uint32_t cancel_misses;
    uint32_t abandoned;
    uint32_t releases;
    uint32_t wakes;
    uint32_t ticks_advanced;
    uint32_t generations_replaced;
    uint32_t early_dropped;
    uint32_t wake_drains;
    uint32_t drain_empty;
} WsgStats;

typedef struct WsgSnapshot {
    uint64_t logical_tick;
    uint64_t next_wake_seq;
    uint32_t instance_count;
    uint32_t active_wait_total;
    uint32_t early_event_total;
    uint32_t wake_log_total;
    uint32_t wake_pending_total;
    uint32_t release_total;
} WsgSnapshot;

typedef struct WsgManager {
    uint64_t owner_thread;
    uint32_t initialized;
    uint64_t logical_tick;
    uint64_t next_wake_seq;
    uint64_t next_release_seq;
    uint32_t instance_count;
    WsgInstanceState instances[WSG_MAX_INSTANCES];
    uint32_t wake_count;
    uint32_t wake_drained;
    WsgWake wakes[WSG_MAX_WAKES];
    uint32_t release_count;
    WsgRelease releases[WSG_MAX_RELEASES];
    WsgStats stats;
} WsgManager;

typedef enum WsgDeliverKind {
    WSG_DELIVER_MATCHED = 1,
    WSG_DELIVER_EARLY_BUFFERED = 2,
    WSG_DELIVER_DUPLICATE_IGNORED = 3,
    WSG_DELIVER_STALE_IGNORED = 4
} WsgDeliverKind;

typedef struct WsgDeliverResult {
    WsgDeliverKind disposition;
    uint64_t wait_id;      /* matched wait id, or 0 */
    uint64_t event_id;
    uint32_t zero_state_writes;
    uint32_t wake_appended;
} WsgDeliverResult;

WsgError wsg_init(WsgManager *manager, uint64_t owner_thread);
WsgError wsg_bind_instance(WsgManager *manager, uint64_t instance_id,
                           uint64_t generation, uint64_t thread_id);
WsgError wsg_replace_generation(WsgManager *manager, uint64_t instance_id,
                                uint64_t expected_generation,
                                uint64_t new_generation, uint64_t thread_id);
WsgError wsg_arm(WsgManager *manager, const WsgWaitSpec *spec,
                 uint64_t *wait_id_out);
WsgError wsg_deliver_event(WsgManager *manager, const WsgEvent *event,
                           WsgDeliverResult *result);
WsgError wsg_advance_time(WsgManager *manager, uint64_t new_tick,
                          uint32_t *expired_out);
WsgError wsg_cancel_wait(WsgManager *manager, uint64_t instance_id,
                         uint64_t generation, uint64_t wait_id,
                         uint64_t caller_thread, uint32_t cancel_reason);
WsgError wsg_next_wake(WsgManager *manager, WsgWake *out);

const WsgWake *wsg_wake_at(const WsgManager *manager, uint32_t index);
const WsgRelease *wsg_release_at(const WsgManager *manager, uint32_t index);
const WsgInstanceState *wsg_instance_at(const WsgManager *manager,
                                        uint32_t index);
const WsgInstanceState *wsg_find_instance(const WsgManager *manager,
                                          uint64_t instance_id);
const WsgStats *wsg_stats(const WsgManager *manager);
WsgSnapshot wsg_snapshot(const WsgManager *manager);
uint32_t wsg_active_wait_count(const WsgManager *manager,
                               uint64_t instance_id);
uint32_t wsg_pending_wake_count(const WsgManager *manager);

const char *wsg_error_name(WsgError error);
const char *wsg_kind_name(WsgWaitKind kind);
const char *wsg_outcome_name(WsgOutcome outcome);

#ifdef __cplusplus
}
#endif

#endif
