#ifndef B04_EDGE_INPUT_H
#define B04_EDGE_INPUT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * PLANB tickets 34 (T50.2) standalone pure-C11 edge-input router.
 *
 * A single key/pointer edge is bound to one logical target instance and one
 * exact generation.  The router accepts the edge only when the target is the
 * current queue owner, the generation is exact, the original script position
 * matches, and the phase can consume the edge.  Every accepted edge advances
 * the target by exactly one sentence and never leaks into an old or new
 * instance.  Rejected/duplicate/late edges perform zero game-state writes.
 *
 * There is no clock, allocator, device, or OS dependency: logical ticks and
 * all events are supplied explicitly by the caller.
 */

#define EDI_MAX_INSTANCES 8u
#define EDI_MAX_RECORDS 128u
#define EDI_MAX_SEEN_IDS 128u

typedef enum EdiPhase {
    EDI_PHASE_IDLE = 0,
    EDI_PHASE_LOAD_WAIT = 1,
    EDI_PHASE_VOICE_WAIT = 2,
    EDI_PHASE_TRANSITION_LAST_FRAME = 3,
    EDI_PHASE_DIALOGUE_WAIT = 4,
    EDI_PHASE_COMPLETED = 5
} EdiPhase;

typedef enum EdiDisposition {
    EDI_CONSUMED = 1,
    EDI_IGNORED_DUPLICATE = 2,
    EDI_IGNORED_WRONG_THREAD = 3,
    EDI_IGNORED_UNASSOCIATED = 4,
    EDI_IGNORED_UNKNOWN_INSTANCE = 5,
    EDI_IGNORED_STALE_GENERATION = 6,
    EDI_IGNORED_FUTURE_GENERATION = 7,
    EDI_IGNORED_WRONG_FOCUS = 8,
    EDI_IGNORED_ORIGIN_MISMATCH = 9,
    EDI_IGNORED_PHASE = 10
} EdiDisposition;

typedef enum EdiStatus {
    EDI_OK = 0,
    EDI_ERR_NULL_ARGUMENT = 1,
    EDI_ERR_NOT_INITIALIZED = 2,
    EDI_ERR_BAD_PARAMS = 3,
    EDI_ERR_WRONG_THREAD = 4,
    EDI_ERR_FULL = 5,
    EDI_ERR_INSTANCE_NOT_FOUND = 6,
    EDI_ERR_GENERATION_MISMATCH = 7,
    EDI_ERR_GENERATION_REGRESSION = 8,
    EDI_ERR_BAD_PHASE = 9,
    EDI_ERR_BAD_ORIGIN = 10
} EdiStatus;

typedef struct EdiOrigin {
    uint64_t script_id;
    uint64_t script_version;
    uint64_t statement_no;
} EdiOrigin;

typedef struct EdiOwner {
    uint64_t instance_id;
    uint64_t generation;
} EdiOwner;

typedef struct EdiInstanceSpec {
    uint64_t instance_id;
    uint64_t generation;
    uint64_t caller_thread;
    EdiPhase phase;
    EdiOrigin origin;
} EdiInstanceSpec;

typedef struct EdiInput {
    uint64_t input_id;     /* nonzero stable input identity */
    uint64_t instance_id;  /* 0 = unassociated press */
    uint64_t generation;
    uint64_t caller_thread;
    uint64_t logical_tick; /* caller-supplied logical tick */
    uint64_t key_mask;     /* nonzero single-key/edge mask */
    EdiOrigin origin;      /* original position attached by caller */
} EdiInput;

typedef struct EdiDeliverResult {
    EdiDisposition disposition;
    uint64_t record_seq;
    uint64_t consume_seq;
    uint64_t next_sentence_no;
    uint64_t visible_output_id;
    uint32_t state_writes;
    uint32_t queue_owner_preserved;
} EdiDeliverResult;

typedef struct EdiRecord {
    uint64_t record_seq;
    uint64_t input_id;
    uint64_t caller_thread;
    uint64_t logical_tick;
    uint64_t key_mask;
    uint64_t target_instance_id;
    uint64_t target_generation;
    uint64_t consume_seq;
    EdiOrigin origin;
    EdiOrigin instance_origin_after;
    EdiPhase phase_before;
    EdiPhase phase_after;
    EdiDisposition disposition;
    uint32_t state_writes;
    uint32_t queue_owner_preserved;
    uint64_t queue_owner_instance_before;
    uint64_t queue_owner_generation_before;
    uint64_t queue_owner_instance_after;
    uint64_t queue_owner_generation_after;
    uint64_t sentence_before;
    uint64_t sentence_after;
    uint64_t visible_output_id;
} EdiRecord;

typedef struct EdiInstance {
    uint32_t active;
    uint64_t instance_id;
    uint64_t generation;
    EdiPhase phase;
    EdiOrigin origin;
    uint64_t consume_count;
    uint64_t last_consume_seq;
} EdiInstance;

typedef struct EdiInstanceView {
    uint64_t instance_id;
    uint64_t generation;
    EdiPhase phase;
    EdiOrigin origin;
    uint64_t sentence_no;
    uint64_t consume_count;
    uint64_t last_consume_seq;
} EdiInstanceView;

typedef struct EdiStats {
    uint32_t deliveries;
    uint32_t consumed;
    uint32_t consumed_load;
    uint32_t consumed_voice;
    uint32_t consumed_transition;
    uint32_t consumed_dialogue;
    uint32_t duplicate;
    uint32_t wrong_thread;
    uint32_t unassociated;
    uint32_t unknown_instance;
    uint32_t stale_generation;
    uint32_t future_generation;
    uint32_t wrong_focus;
    uint32_t origin_mismatch;
    uint32_t phase_rejected;
    uint32_t activations;
    uint32_t retirements;
    uint32_t focus_switches;
    uint32_t phase_changes;
} EdiStats;

typedef struct EdiManager {
    uint32_t initialized;
    uint64_t owner_thread;
    uint64_t next_record_seq;
    uint64_t next_consume_seq;
    EdiOwner queue_owner;
    uint32_t instance_count;
    EdiInstance instances[EDI_MAX_INSTANCES];
    uint32_t record_count;
    EdiRecord records[EDI_MAX_RECORDS];
    uint32_t seen_count;
    uint32_t seen_next;
    uint64_t seen[EDI_MAX_SEEN_IDS];
    EdiStats stats;
} EdiManager;

EdiStatus edi_init(EdiManager *m, uint64_t owner_thread);
EdiStatus edi_activate(EdiManager *m, const EdiInstanceSpec *spec);
EdiStatus edi_retire(EdiManager *m, uint64_t instance_id,
                     uint64_t generation, uint64_t caller_thread);
EdiStatus edi_set_phase(EdiManager *m, uint64_t instance_id,
                        uint64_t generation, EdiPhase phase,
                        uint64_t caller_thread);
EdiStatus edi_set_focus(EdiManager *m, uint64_t instance_id,
                        uint64_t generation, uint64_t caller_thread);
EdiStatus edi_deliver(EdiManager *m, const EdiInput *input,
                      EdiDeliverResult *out);
int edi_instance_view(const EdiManager *m, uint64_t instance_id,
                      EdiInstanceView *out);
const EdiRecord *edi_record_at(const EdiManager *m, uint32_t index);
const EdiRecord *edi_last_record(const EdiManager *m);
const EdiRecord *edi_find_record(const EdiManager *m, uint64_t input_id);
const EdiStats *edi_stats(const EdiManager *m);

#ifdef __cplusplus
}
#endif

#endif
