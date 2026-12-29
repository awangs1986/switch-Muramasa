#ifndef B04_SCRIPT_VM_SWITCH_RT_H
#define B04_SCRIPT_VM_SWITCH_RT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * B04 / PLANB T46.1 standalone native <-> reference roundtrip contract.
 *
 * The module owns only bounded, fixed-size value state and a command journal.
 * It performs no allocation, I/O, wall-clock/random reads, device calls, or
 * callbacks. A native executor and an offline reference executor drive it
 * explicitly. Every switch out is proved at a mapped safe boundary, snapshots
 * the complete execution state, and leaves unresolved commands blocking until
 * the engine result is known. Switching back is only possible with the exact
 * active handoff and a valid progression of that state.
 */

#ifndef RSW_MAX_GLOBALS
#define RSW_MAX_GLOBALS 16u
#endif
#ifndef RSW_MAX_FRAMES
#define RSW_MAX_FRAMES 8u
#endif
#ifndef RSW_MAX_LOCALS
#define RSW_MAX_LOCALS 8u
#endif
#ifndef RSW_MAX_COMMANDS
#define RSW_MAX_COMMANDS 64u
#endif
#ifndef RSW_MAX_TRACE
#define RSW_MAX_TRACE 64u
#endif

typedef enum RswStatus {
    RSW_OK = 0,
    RSW_ERR_NULL_ARGUMENT = 1,
    RSW_ERR_NOT_INITIALIZED = 2,
    RSW_ERR_INVALID_STATE = 3,
    RSW_ERR_INVALID_ORIGIN = 4,
    RSW_ERR_INVALID_REQUEST = 5,
    RSW_ERR_INVALID_REASON = 6,
    RSW_ERR_INVALID_PHASE = 7,
    RSW_ERR_WRONG_MODE = 8,
    RSW_ERR_DUPLICATE_SWITCH = 9,
    RSW_ERR_UNSAFE_BOUNDARY = 10,
    RSW_ERR_ORIGIN_UNMAPPED = 11,
    RSW_ERR_ORIGIN_MISMATCH = 12,
    RSW_ERR_NO_RECOVERY_POINT = 13,
    RSW_ERR_PENDING_COMMAND = 14,
    RSW_ERR_UNKNOWN_COMMAND = 15,
    RSW_ERR_DUPLICATE_COMMAND = 16,
    RSW_ERR_HANDOFF_MISMATCH = 17,
    RSW_ERR_STALE_HANDOFF = 18,
    RSW_ERR_STATE_REGRESSION = 19,
    RSW_ERR_STALE_INPUT = 20,
    RSW_ERR_NOT_WAITING = 21,
    RSW_ERR_CAPACITY = 22,
    RSW_ERR_ENGINE_ERROR = 23
} RswStatus;

typedef enum RswMode {
    RSW_MODE_NONE = 0,
    RSW_MODE_NATIVE = 1,
    RSW_MODE_REFERENCE = 2,
    RSW_MODE_ERROR = 3
} RswMode;

/* Versioned original script position. statement_no and script identity are
 * nonzero; converted_offset is never before source_offset. */
typedef struct RswOrigin {
    uint32_t script_id;
    uint32_t script_version;
    uint32_t source_offset;
    uint32_t converted_offset;
    uint32_t statement_no;
} RswOrigin;

/* A variable's type tag is part of the handed-off state. Native code may not
 * rewrite a variable whose observed tag differs from the expected tag. */
typedef struct RswVar {
    uint32_t id;
    uint32_t type_tag;
    uint64_t value;
} RswVar;

typedef struct RswFrame {
    uint32_t frame_id;
    uint32_t caller_site;
    RswOrigin return_origin;
    uint32_t local_count;
    RswVar locals[RSW_MAX_LOCALS];
} RswFrame;

/* A wait is keyed by its generation and armed mask. Consuming one valid input
 * clears the wait and advances the generation, making duplicates stale. */
typedef struct RswWait {
    uint32_t active;
    uint32_t resume_statement_no;
    uint64_t mask;
    uint64_t generation;
} RswWait;

typedef struct RswState {
    uint64_t instance_id;
    uint64_t generation;
    RswOrigin cursor;
    uint64_t logic_time;
    uint32_t frame_count;
    uint32_t global_count;
    RswWait wait;
    RswVar globals[RSW_MAX_GLOBALS];
    RswFrame frames[RSW_MAX_FRAMES];
} RswState;

typedef enum RswSwitchReason {
    RSW_SWITCH_UNSUPPORTED_OPCODE = 1,
    RSW_SWITCH_TYPE_CHANGE = 2,
    RSW_SWITCH_RESOURCE_FAILURE = 3,
    RSW_SWITCH_ENTRY_NO_RECOVERY_POINT = 4
} RswSwitchReason;

/* The origin and provenance fields are mandatory so each switch can be
 * audited against one logical input, one original position, and one caller. */
typedef struct RswSwitchRequest {
    uint64_t input_id;
    uint32_t caller_site;
    RswSwitchReason reason;
    RswOrigin origin;
    uint32_t at_segment_entry;
    uint32_t at_safe_boundary;
    uint32_t origin_mapped;
    uint32_t recovery_point_mapped;
} RswSwitchRequest;

typedef struct RswHandoff {
    uint64_t token;
    uint64_t input_id;
    uint32_t caller_site;
    RswSwitchReason reason;
    RswOrigin origin;
    uint32_t at_segment_entry;
    uint32_t recovery_point_mapped;
    uint32_t native_steps_at_switch;
    RswState entry_state;
} RswHandoff;

typedef enum RswCommandKind {
    RSW_CMD_TEXT = 1,
    RSW_CMD_VOICE = 2,
    RSW_CMD_LAYER = 3,
    RSW_CMD_FLAG = 4,
    RSW_CMD_SAVE = 5,
    RSW_CMD_INPUT = 6,
    RSW_CMD_KIND_COUNT = 7
} RswCommandKind;

typedef enum RswCommandPhase {
    RSW_CMD_PHASE_COMMITTED = 1,
    RSW_CMD_PHASE_PENDING = 2,
    RSW_CMD_PHASE_REJECTED = 3,
    RSW_CMD_PHASE_UNKNOWN = 4,
    RSW_CMD_PHASE_FAILED = 5
} RswCommandPhase;

typedef struct RswCommandRecord {
    uint64_t instance_id;
    uint64_t generation;
    uint64_t sequence;
    RswOrigin origin;
    uint32_t caller_site;
    RswCommandKind kind;
    RswCommandPhase phase;
    uint64_t argument;
} RswCommandRecord;

typedef struct RswStateSummary {
    RswOrigin cursor;
    uint64_t logic_time;
    uint32_t stack_depth;
    uint32_t global_count;
    uint32_t local_count;
    RswWait wait;
    uint64_t digest;
} RswStateSummary;

typedef enum RswTraceKind {
    RSW_TRACE_TO_REFERENCE = 1,
    RSW_TRACE_TO_NATIVE = 2
} RswTraceKind;

typedef struct RswTraceEntry {
    RswTraceKind kind;
    uint64_t token;
    uint64_t input_id;
    uint32_t caller_site;
    RswSwitchReason reason;
    RswOrigin origin;
    uint32_t stack_depth_before;
    uint32_t stack_depth_after;
    uint32_t global_count_before;
    uint32_t global_count_after;
    uint32_t local_count_before;
    uint32_t local_count_after;
    RswWait wait_before;
    RswWait wait_after;
    uint32_t ledger_count;
    uint32_t reference_steps;
    uint64_t state_digest_before;
    uint64_t state_digest_after;
} RswTraceEntry;

typedef struct RswReturnInfo {
    uint64_t token;
    uint64_t input_id;
    RswSwitchReason reason;
    RswOrigin origin;
    uint32_t reference_steps;
    uint32_t state_changed;
    RswStateSummary entry;
    RswStateSummary exit;
} RswReturnInfo;

typedef struct RswMachine {
    uint32_t magic;
    RswMode mode;
    RswState state;

    uint64_t next_command_sequence;
    uint64_t next_handoff_token;
    RswHandoff active_handoff;

    uint32_t ledger_count;
    RswCommandRecord ledger[RSW_MAX_COMMANDS];
    uint32_t attempted[RSW_CMD_KIND_COUNT];
    uint32_t committed[RSW_CMD_KIND_COUNT];
    uint32_t rejected[RSW_CMD_KIND_COUNT];

    uint32_t trace_count;
    RswTraceEntry trace[RSW_MAX_TRACE];

    uint64_t native_steps_total;
    uint32_t native_steps_in_segment;
    uint64_t reference_steps_total;
    uint32_t reference_steps_roundtrip;
    uint32_t segment_entries;
    uint32_t switch_count;
    uint32_t roundtrip_count;
    uint32_t input_consumed;
    uint64_t last_input_id;
    uint64_t error_sequence;
} RswMachine;

void rsw_state_init(RswState *state, uint64_t instance_id, uint64_t generation,
                    const RswOrigin *origin);
int rsw_origin_valid(const RswOrigin *origin);
int rsw_origin_equal(const RswOrigin *a, const RswOrigin *b);
RswStatus rsw_validate_state(const RswState *state);
int rsw_state_equal(const RswState *a, const RswState *b);
uint64_t rsw_state_digest(const RswState *state);

RswStatus rsw_machine_init(RswMachine *machine, const RswState *initial_state);
const RswState *rsw_machine_state(const RswMachine *machine);
RswMode rsw_machine_mode(const RswMachine *machine);

/* Segment entry is an explicit boundary. It resets only the per-segment
 * native step count after proving the current cursor and settled commands. */
RswStatus rsw_native_enter_segment(RswMachine *machine,
                                   const RswOrigin *entry_origin);
RswStatus rsw_commit_native_step(RswMachine *machine,
                                 const RswState *next_state);

RswStatus rsw_switch_to_reference(RswMachine *machine,
                                  const RswSwitchRequest *request,
                                  RswHandoff *out_handoff);
RswStatus rsw_commit_reference_step(RswMachine *machine,
                                    const RswHandoff *handoff,
                                    const RswState *next_state);
RswStatus rsw_switch_to_native(RswMachine *machine,
                               const RswHandoff *handoff,
                               RswReturnInfo *out_info);

/* Applications submit exact command intents at the current cursor. Sequences
 * are allocated monotonically. Unresolved (PENDING/UNKNOWN) commands block
 * further submission, stepping, and switching until resolved. */
RswStatus rsw_command_submit(RswMachine *machine, RswCommandKind kind,
                             uint64_t argument, uint32_t caller_site,
                             RswCommandPhase initial_phase,
                             RswCommandRecord *out_record);
RswStatus rsw_command_resolve(RswMachine *machine, uint64_t sequence,
                              RswCommandPhase outcome,
                              RswCommandRecord *out_record);

/* Consume exactly one matching armed wait input. Stale instance/generation,
 * stale wait generation, or non-overlapping masks change nothing. */
RswStatus rsw_consume_input(RswMachine *machine, uint64_t instance_id,
                            uint64_t generation, uint64_t wait_generation,
                            uint64_t mask, uint64_t input_id);

/* An UNKNOWN command that cannot be confirmed enters the engine error flow.
 * No command, state step, switch, or input is accepted after that point. */
RswStatus rsw_enter_engine_error(RswMachine *machine, uint64_t unknown_sequence);

uint32_t rsw_unresolved_count(const RswMachine *machine);
uint32_t rsw_attempted_count(const RswMachine *machine, RswCommandKind kind);
uint32_t rsw_committed_count(const RswMachine *machine, RswCommandKind kind);
uint32_t rsw_rejected_count(const RswMachine *machine, RswCommandKind kind);
const RswCommandRecord *rsw_command_at(const RswMachine *machine,
                                       uint32_t index);
const RswTraceEntry *rsw_trace_at(const RswMachine *machine, uint32_t index);

const char *rsw_status_name(RswStatus status);
const char *rsw_mode_name(RswMode mode);
const char *rsw_command_kind_name(RswCommandKind kind);
const char *rsw_phase_name(RswCommandPhase phase);
const char *rsw_reason_name(RswSwitchReason reason);

#ifdef __cplusplus
}
#endif

#endif
