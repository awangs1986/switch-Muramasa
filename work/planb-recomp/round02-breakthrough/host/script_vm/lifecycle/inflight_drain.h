#ifndef B04_INFLIGHT_DRAIN_H
#define B04_INFLIGHT_DRAIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * PLANB tickets 35 (T53.2) standalone pure-C11 in-flight resource and wait
 * drain state machine.
 *
 * Scene switch, save load, explicit cancel and normal exit first close the
 * acquisition/presentation gate, then drain active handles without releasing
 * them early, and finally report peak/active/residual counts.  Deadline expiry
 * or explicit cancellation force-releases the remainder so exit residual is
 * strictly zero.  Late completions, stale-generation callbacks, post-release
 * accesses and old-generation presentations are rejected/discarded safely
 * with zero state writes.  Unselected branches cannot acquire resources.
 *
 * There is no clock, allocator, device, or OS dependency: logical ticks and
 * all completion/presentation events are supplied explicitly by the caller.
 */

#define DR_MAX_HANDLES 64u
#define DR_MAX_DRAINS 32u
#define DR_MAX_EVENTS 256u

typedef enum DrDrainReason {
    DR_REASON_NONE = 0,
    DR_REASON_SCENE_SWITCH = 1,
    DR_REASON_LOAD_SAVE = 2,
    DR_REASON_CANCEL_REQUEST = 3,
    DR_REASON_EXIT = 4
} DrDrainReason;

typedef enum DrDrainResult {
    DR_DRAIN_NONE = 0,
    DR_DRAIN_PENDING = 1,
    DR_DRAINED = 2,
    DR_DRAIN_TIMED_OUT = 3,
    DR_DRAIN_CANCELLED = 4
} DrDrainResult;

typedef enum DrHandleKind {
    DR_HANDLE_RESOURCE = 1,
    DR_HANDLE_AUDIO = 2,
    DR_HANDLE_ANIMATION = 3,
    DR_HANDLE_WAIT = 4
} DrHandleKind;

typedef enum DrHandleState {
    DR_HANDLE_ACTIVE = 1,
    DR_HANDLE_RELEASED = 2,
    DR_HANDLE_CANCELLED = 3,
    DR_HANDLE_TIMED_OUT = 4
} DrHandleState;

typedef enum DrCompleteDisposition {
    DR_COMPLETE_RELEASED = 1,
    DR_COMPLETE_DISCARDED_RELEASED = 2,
    DR_COMPLETE_DISCARDED_STALE_GENERATION = 3,
    DR_COMPLETE_DISCARDED_WRONG_THREAD = 4,
    DR_COMPLETE_DISCARDED_EXITED = 5
} DrCompleteDisposition;

typedef enum DrPresentDisposition {
    DR_PRESENT_SHOWN = 1,
    DR_PRESENT_REJECTED_EXITED = 2,
    DR_PRESENT_REJECTED_DRAINING = 3,
    DR_PRESENT_REJECTED_GATE_CLOSED = 4,
    DR_PRESENT_REJECTED_STALE_GENERATION = 5,
    DR_PRESENT_REJECTED_WRONG_INSTANCE = 6,
    DR_PRESENT_REJECTED_WRONG_THREAD = 7,
    DR_PRESENT_REJECTED_ORIGIN = 8
} DrPresentDisposition;

typedef enum DrStatus {
    DR_OK = 0,
    DR_ERR_NULL_ARGUMENT = 1,
    DR_ERR_NOT_INITIALIZED = 2,
    DR_ERR_BAD_PARAMS = 3,
    DR_ERR_WRONG_THREAD = 4,
    DR_ERR_FULL = 5,
    DR_ERR_GATE_CLOSED = 6,
    DR_ERR_GATE_OPEN = 7,
    DR_ERR_GENERATION_REGRESSION = 8,
    DR_ERR_STALE_GENERATION = 9,
    DR_ERR_WRONG_INSTANCE = 10,
    DR_ERR_UNSELECTED_BRANCH = 11,
    DR_ERR_EXITED = 12,
    DR_ERR_ALREADY_EXITED = 13,
    DR_ERR_BAD_HANDLE = 14,
    DR_ERR_RELEASED = 15,
    DR_ERR_DRAIN_ACTIVE = 16,
    DR_ERR_NO_DRAIN = 17,
    DR_ERR_DRAIN_PENDING = 18,
    DR_ERR_DRAIN_REQUIRED = 19,
    DR_ERR_RESIDUAL_HANDLES = 20,
    DR_ERR_TICK_REGRESSION = 21,
    DR_ERR_BAD_ORIGIN = 22
} DrStatus;

typedef enum DrOperation {
    DR_OP_ACQUIRE = 1,
    DR_OP_ACCESS = 2,
    DR_OP_COMPLETE = 3,
    DR_OP_PRESENT = 4,
    DR_OP_DRAIN_BEGIN = 5,
    DR_OP_DRAIN_RESULT = 6,
    DR_OP_OPEN_GENERATION = 7,
    DR_OP_FINISH_EXIT = 8
} DrOperation;

typedef enum DrResultCode {
    DR_RESULT_OK = 0,
    DR_RESULT_FAILED = 1,
    DR_RESULT_CANCELLED = 2,
    DR_RESULT_TIMED_OUT = 3
} DrResultCode;

typedef struct DrOrigin {
    uint64_t script_id;
    uint64_t script_version;
    uint64_t statement_no;
} DrOrigin;

typedef struct DrAcquireSpec {
    uint64_t request_id;   /* nonzero input/caller identity */
    uint64_t instance_id;
    uint64_t generation;
    uint64_t branch_id;    /* must equal currently selected branch */
    uint64_t caller_thread;
    DrHandleKind kind;
    DrOrigin origin;
    uint64_t logical_tick;
} DrAcquireSpec;

typedef struct DrCompletion {
    uint64_t completion_id; /* nonzero callback/completion identity */
    uint64_t handle_id;
    uint64_t generation;
    uint64_t caller_thread;
    uint64_t logical_tick;
    DrResultCode result_code;
} DrCompletion;

typedef struct DrCompleteResult {
    DrCompleteDisposition disposition;
    uint64_t handle_id;
    uint64_t generation;
    uint64_t drain_id;
    uint32_t state_writes;
    uint32_t released;
    uint32_t active_after;
    uint32_t residual_after;
} DrCompleteResult;

typedef struct DrPresentSpec {
    uint64_t event_id;      /* nonzero input/event identity */
    uint64_t instance_id;
    uint64_t generation;
    uint64_t caller_thread;
    uint64_t logical_tick;
    uint64_t content_id;    /* visible output identity */
    DrOrigin origin;
} DrPresentSpec;

typedef struct DrPresentResult {
    DrPresentDisposition disposition;
    uint64_t event_id;
    uint64_t visible_output_id;
    uint32_t state_writes;
    uint32_t visible_outputs_total;
    uint32_t active_after;
    uint32_t residual_after;
} DrPresentResult;

typedef struct DrDrainRequest {
    uint64_t drain_id;      /* nonzero operation/input identity */
    DrDrainReason reason;
    uint64_t caller_thread;
    uint64_t scope_instance_id;
    uint64_t scope_generation;
    DrOrigin origin;
    uint64_t logical_tick;
    uint64_t deadline_tick; /* 0 = no deadline */
} DrDrainRequest;

typedef struct DrExitRequest {
    uint64_t exit_id;       /* nonzero operation/input identity */
    uint64_t caller_thread;
    DrOrigin origin;
    uint64_t logical_tick;
} DrExitRequest;

typedef struct DrHandle {
    DrHandleState state;
    DrHandleKind kind;
    uint64_t handle_id;
    uint64_t instance_id;
    uint64_t generation;
    uint64_t branch_id;
    DrOrigin origin;
    uint64_t request_id;
    uint64_t caller_thread;
    uint64_t acquire_tick;
    uint64_t release_tick;
    uint64_t release_seq;
    uint64_t drain_id;
    uint32_t access_count;
    uint64_t last_access_tick;
    DrResultCode result_code;
} DrHandle;

typedef struct DrDrainRecord {
    uint64_t drain_id;
    DrDrainReason reason;
    DrDrainResult result;
    uint64_t scope_instance_id;
    uint64_t scope_generation;
    uint64_t caller_thread;
    DrOrigin origin;
    uint64_t begin_tick;
    uint64_t deadline_tick;
    uint64_t end_tick;
    uint32_t active_at_begin;
    uint32_t peak_handles;
    uint32_t completed_count;
    uint32_t timed_out_count;
    uint32_t cancelled_count;
    uint32_t late_discarded;
    uint32_t residual_after;
    uint32_t gate_closed_first;
} DrDrainRecord;

typedef struct DrExitRecord {
    uint64_t exit_id;
    uint64_t caller_thread;
    DrOrigin origin;
    uint64_t logical_tick;
    uint64_t last_drain_id;
    DrDrainResult last_drain_result;
    uint32_t residual_handles;
    uint32_t peak_handles;
    uint32_t total_handles_acquired;
    uint32_t completed_total;
    uint32_t cancelled_total;
    uint32_t timed_out_total;
    uint64_t late_discarded_total;
    uint32_t visible_outputs;
    uint32_t state_writes;
} DrExitRecord;

typedef struct DrEvent {
    uint64_t event_seq;
    DrOperation operation;
    DrStatus status;
    uint32_t outcome;
    uint64_t action_id;
    uint64_t caller_thread;
    DrOrigin origin;
    uint64_t instance_id;
    uint64_t generation;
    uint64_t handle_id;
    uint64_t drain_id;
    uint32_t state_writes;
    uint32_t active_before;
    uint32_t active_after;
    uint32_t peak_handles;
    uint32_t residual_after;
    uint64_t visible_output_id;
    uint64_t logical_tick;
} DrEvent;

typedef struct DrStats {
    uint32_t acquire_attempts;
    uint32_t acquired;
    uint32_t acquire_gate_rejects;
    uint32_t acquire_generation_rejects;
    uint32_t acquire_instance_rejects;
    uint32_t acquire_branch_rejects;
    uint32_t acquire_full_rejects;
    uint32_t accesses;
    uint32_t access_after_release;
    uint32_t access_stale_generation;
    uint32_t completions;
    uint32_t completed_ok;
    uint32_t completed_failed;
    uint32_t late_discarded;
    uint32_t stale_generation_discarded;
    uint32_t timeout_handles;
    uint32_t explicit_cancel_handles;
    uint32_t drains_started;
    uint32_t drains_drained;
    uint32_t drains_timed_out;
    uint32_t drains_cancelled;
    uint32_t present_attempts;
    uint32_t presented;
    uint32_t present_rejected_exited;
    uint32_t present_rejected_drain;
    uint32_t present_rejected_gate;
    uint32_t present_rejected_stale;
    uint32_t present_rejected_instance;
    uint32_t present_rejected_origin;
    uint32_t present_rejected_thread;
    uint32_t generations_opened;
    uint32_t exits;
    uint32_t exit_residual_rejects;
    uint32_t peak_handles;
} DrStats;

typedef struct DrSnapshot {
    uint64_t current_instance_id;
    uint64_t current_generation;
    uint64_t selected_branch_id;
    uint64_t active_drain_id;
    uint64_t last_drain_id;
    uint64_t logical_tick;
    DrDrainResult last_drain_result;
    uint32_t active_handles;
    uint32_t peak_handles;
    uint32_t residual_handles;
    uint32_t total_handles;
    uint32_t drain_active;
    uint32_t gate_open;
    uint32_t exited;
    uint32_t visible_outputs;
    uint32_t late_discarded_total;
} DrSnapshot;

typedef struct DrManager {
    uint32_t initialized;
    uint64_t owner_thread;
    uint64_t current_instance_id;
    uint64_t current_generation;
    uint64_t selected_branch_id;
    DrOrigin current_origin;
    uint64_t logical_tick;
    uint32_t gate_open;
    uint32_t drain_active;
    uint64_t active_drain_id;
    uint64_t last_drain_id;
    DrDrainResult last_drain_result;
    uint32_t exited;
    uint64_t next_handle_id;
    uint64_t next_release_seq;
    uint32_t handle_count;
    DrHandle handles[DR_MAX_HANDLES];
    uint32_t active_count;
    uint32_t peak_handles;
    uint32_t drain_count;
    DrDrainRecord drains[DR_MAX_DRAINS];
    uint32_t event_count;
    uint32_t event_next;
    uint64_t next_event_seq;
    DrEvent events[DR_MAX_EVENTS];
    uint32_t visible_outputs;
    uint64_t last_visible_output_id;
    uint64_t late_discarded_total;
    uint32_t exit_count;
    DrExitRecord exit_record;
    DrStats stats;
} DrManager;

DrStatus dr_init(DrManager *m, uint64_t owner_thread);
DrStatus dr_open_generation(DrManager *m, uint64_t instance_id,
                            uint64_t generation, uint64_t branch_id,
                            uint64_t caller_thread, const DrOrigin *origin);
DrStatus dr_acquire(DrManager *m, const DrAcquireSpec *spec,
                    uint64_t *out_handle_id);
DrStatus dr_access(DrManager *m, uint64_t handle_id, uint64_t generation,
                   uint64_t caller_thread, uint64_t logical_tick);
DrStatus dr_complete(DrManager *m, const DrCompletion *completion,
                     DrCompleteResult *out);
DrStatus dr_present(DrManager *m, const DrPresentSpec *spec,
                    DrPresentResult *out);
DrStatus dr_begin_drain(DrManager *m, const DrDrainRequest *request);
DrStatus dr_cancel_drain(DrManager *m, uint64_t drain_id,
                         uint64_t caller_thread, uint64_t logical_tick);
DrStatus dr_tick(DrManager *m, uint64_t logical_tick);
DrStatus dr_finish_exit(DrManager *m, const DrExitRequest *request);
void dr_snapshot(const DrManager *m, DrSnapshot *out);
const DrHandle *dr_find_handle(const DrManager *m, uint64_t handle_id);
const DrDrainRecord *dr_find_drain(const DrManager *m, uint64_t drain_id);
const DrEvent *dr_event_at(const DrManager *m, uint32_t index);
const DrEvent *dr_last_event(const DrManager *m);
const DrEvent *dr_find_event(const DrManager *m, uint64_t action_id);
int dr_last_exit(const DrManager *m, DrExitRecord *out);
const DrStats *dr_stats(const DrManager *m);

#ifdef __cplusplus
}
#endif

#endif
