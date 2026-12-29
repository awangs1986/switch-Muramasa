/*
 * save_state.h - standalone C11 save serialization and recovery for the
 * script VM fixtures (PLAN B tickets 32 and 33).
 *
 * The module is intentionally self-contained: no heap allocation, no file I/O,
 * no clock/random source, no host pointers and no dependency on the engine or
 * other script_vm modules.  A save is a deterministic little-endian byte image
 * with a fixed header (format version, total/payload size, slot id, CRC32 of
 * payload and header) followed by one canonical payload.
 *
 * Slot 1 (ordinary) and slot 9998 (quick) share the exact same payload format.
 * The header records the slot that wrote the image, but restore accepts either
 * slot id so the two slots can read each other's images.
 *
 * Restore is fail-closed: on every error the input bytes are only read, the
 * caller's live state is left untouched (so it remains at the original
 * position and wait state), and an explicit SaveStatus plus a report are
 * returned.  The caller can then continue the original path.
 */
#ifndef B04_SCRIPT_VM_SAVE_STATE_H
#define B04_SCRIPT_VM_SAVE_STATE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SAVE_FORMAT_VERSION 1u
#define SAVE_HEADER_SIZE 48u
#define SAVE_SHA256_SIZE 32u
#define SAVE_MAX_ENCODED_SIZE 4096u

#define SAVE_SLOT_ORDINARY 1u
#define SAVE_SLOT_QUICK 9998u

#define SAVE_TEXT_CAP 96u
#define SAVE_NAME_CAP 32u
#define SAVE_MAX_VARIABLES 24u
#define SAVE_MAX_STACK 12u
#define SAVE_MAX_LAYERS 8u
#define SAVE_MAX_HISTORY 24u

/* Fixed header offsets.  Every multi-byte field is little-endian. */
#define SAVE_HDR_OFF_MAGIC 0u
#define SAVE_HDR_OFF_FORMAT_VERSION 8u
#define SAVE_HDR_OFF_HEADER_SIZE 12u
#define SAVE_HDR_OFF_TOTAL_SIZE 16u
#define SAVE_HDR_OFF_SLOT_ID 20u
#define SAVE_HDR_OFF_FLAGS 24u
#define SAVE_HDR_OFF_PAYLOAD_SIZE 28u
#define SAVE_HDR_OFF_PAYLOAD_CRC 32u
#define SAVE_HDR_OFF_RESERVED0 36u
#define SAVE_HDR_OFF_RESERVED1 40u
#define SAVE_HDR_OFF_HEADER_CRC 44u

typedef enum SaveStatus {
    SAVE_OK = 0,
    SAVE_ERR_ARGUMENT = 1,
    SAVE_ERR_BUFFER_TOO_SMALL = 2,
    SAVE_ERR_MISSING_PACKAGE = 3,
    SAVE_ERR_FORMAT_VERSION = 4,
    SAVE_ERR_VERSION_MISMATCH = 5,
    SAVE_ERR_SOURCE_MISMATCH = 6,
    SAVE_ERR_MAPPING_INVALID = 7,
    SAVE_ERR_TRUNCATED = 8,
    SAVE_ERR_BAD_MAGIC = 9,
    SAVE_ERR_CRC_MISMATCH = 10,
    SAVE_ERR_CORRUPT = 11,
    SAVE_ERR_SLOT_INVALID = 12,
    SAVE_ERR_NOT_FOUND = 13,
    SAVE_ERR_WAIT_MISMATCH = 14,
    SAVE_ERR_END_OF_SCRIPT = 15,
    SAVE_ERR_INVALID_STATE = 16
} SaveStatus;

typedef enum SaveWaitKind {
    SAVE_WAIT_NONE = 0,
    SAVE_WAIT_ACK = 1,
    SAVE_WAIT_INPUT = 2,
    SAVE_WAIT_TIMER = 3,
    SAVE_WAIT_RESOURCE = 4
} SaveWaitKind;

/* Logical package/script identity.  Contains no host pointer or temporary
 * object number; source_sha256 is the SHA-256 of the original script bytes. */
typedef struct SavePackageInfo {
    uint32_t package_id;
    uint32_t package_version;
    uint32_t script_id;
    uint32_t script_version;
    uint32_t rewrite_rule_version;
    uint32_t source_size;
    uint32_t converted_size;
    uint8_t source_sha256[SAVE_SHA256_SIZE];
} SavePackageInfo;

/* Current and next logical statement positions.  next_statement_no == 0 is
 * the terminal sentinel and requires both next offsets to be zero. */
typedef struct SaveOrigin {
    uint32_t orig_offset;
    uint32_t converted_offset;
    uint32_t statement_no;
    uint32_t next_orig_offset;
    uint32_t next_converted_offset;
    uint32_t next_statement_no;
} SaveOrigin;

typedef struct SaveLayer {
    uint32_t layer_id;
    uint32_t resource_id;
    uint32_t z_order;
    uint32_t visible;
    uint32_t opacity; /* 0..1000 */
    uint32_t effect_id;
    char name[SAVE_NAME_CAP];
} SaveLayer;

typedef struct SaveBackground {
    uint32_t background_id;
    uint32_t effect_id;
    uint32_t canvas_width;
    uint32_t canvas_height;
    uint64_t gate_mask;
    char name[SAVE_NAME_CAP];
    uint32_t layer_count;
    SaveLayer layers[SAVE_MAX_LAYERS];
} SaveBackground;

typedef struct SaveVariable {
    uint32_t id;
    uint32_t type;
    int64_t value;
    char name[SAVE_NAME_CAP];
} SaveVariable;

typedef struct SaveCallFrame {
    uint32_t script_id;
    uint32_t script_version;
    uint32_t function_id;
    uint32_t orig_offset;
    uint32_t converted_offset;
    uint32_t statement_no;
    uint32_t return_orig_offset;
    uint32_t return_converted_offset;
    uint32_t return_statement_no;
} SaveCallFrame;

typedef struct SaveHistoryEntry {
    uint32_t statement_no;
    uint32_t orig_offset;
    uint32_t converted_offset;
    uint32_t branch_taken;
} SaveHistoryEntry;

typedef struct SaveBranchState {
    uint32_t boolean_reg;
    uint32_t last_branch_statement;
    uint32_t branch_taken;
    uint32_t target_statement;
    uint32_t target_orig_offset;
} SaveBranchState;

typedef struct SaveWaitState {
    uint32_t kind;         /* SaveWaitKind */
    uint32_t timer_ticks;  /* remaining logical ticks for WAIT_TIMER */
    uint32_t resource_id;  /* logical resource id for WAIT_RESOURCE */
    uint32_t ack_pending;  /* 0 or 1 for WAIT_ACK */
    uint64_t input_mask;   /* nonzero for WAIT_INPUT */
    uint64_t pending_seq;  /* nonzero for WAIT_ACK */
    uint64_t instance_id;
    uint64_t generation;
} SaveWaitState;

typedef struct SaveState {
    SavePackageInfo identity;
    SaveOrigin origin;
    uint32_t text_id;
    char sentence[SAVE_TEXT_CAP];
    SaveBackground background;
    uint32_t variable_count;
    SaveVariable variables[SAVE_MAX_VARIABLES];
    uint32_t stack_depth;
    SaveCallFrame stack[SAVE_MAX_STACK];
    uint32_t history_count;
    SaveHistoryEntry history[SAVE_MAX_HISTORY];
    SaveBranchState branch;
    uint64_t logic_time;
    uint64_t native_steps;
    uint64_t pending_cmd_seq;
    uint64_t next_sequence;
    uint64_t commit_order;
    uint64_t instance_id;
    uint64_t generation;
    SaveWaitState wait;
} SaveState;

/* Ordered mapping rows from original script bytes to converted bytes.  Rows
 * are strictly increasing in statement_no, orig_offset and converted_offset.
 * Rows partition the source in order; no zero-length row is allowed. */
typedef struct SaveSourceSpan {
    uint32_t statement_no; /* 1-based logical statement number */
    uint32_t orig_offset;
    uint32_t orig_len;
    uint32_t converted_offset;
    uint32_t converted_len;
} SaveSourceSpan;

typedef struct SaveSourceMap {
    const SaveSourceSpan *spans;
    uint32_t span_count;
    uint32_t source_size;
    uint32_t converted_size;
} SaveSourceMap;

typedef struct SaveRestoreContext {
    const SavePackageInfo *package; /* NULL => package missing */
    const SaveSourceMap *map;       /* NULL => mapping unavailable */
} SaveRestoreContext;

/* On failure kept_original is 1 and the position/wait fields are copied from
 * the caller's untouched live state.  On success kept_original is 0 and the
 * fields describe the restored state. */
typedef struct SaveRestoreReport {
    SaveStatus status;
    uint32_t slot_id;
    uint32_t kept_original;
    uint32_t statement_no;
    uint32_t orig_offset;
    uint32_t converted_offset;
    uint32_t wait_kind;
    uint64_t wait_input_mask;
    uint64_t pending_cmd_seq;
    uint64_t logic_time;
} SaveRestoreReport;

/* In-memory image of the two save slots.  Tests and callers can fingerprint
 * these bytes; the module never touches a real file system or save file. */
typedef struct SaveSlotStore {
    uint8_t ordinary[SAVE_MAX_ENCODED_SIZE];
    uint32_t ordinary_size;
    uint8_t quick[SAVE_MAX_ENCODED_SIZE];
    uint32_t quick_size;
} SaveSlotStore;

void save_state_sha256(const uint8_t *data, size_t size,
                       uint8_t out[SAVE_SHA256_SIZE]);
uint32_t save_state_crc32(const uint8_t *data, size_t size);
const char *save_state_status_name(SaveStatus status);

/* Zero the state; the caller fills all fields explicitly. */
void save_state_init(SaveState *state);

/* Semantic validation of a state (counts, strings, bounds, wait invariants). */
SaveStatus save_state_validate(const SaveState *state);

/* Encode into a deterministic little-endian image.  On failure out is not
 * modified and *out_len is not written.  out_cap must be at least the encoded
 * size; SAVE_MAX_ENCODED_SIZE always suffices. */
SaveStatus save_state_encode(uint32_t slot_id, const SaveState *state,
                             uint8_t *out, size_t out_cap, size_t *out_len);

/* Restore into *inout_state.  On success *inout_state is replaced with the
 * decoded state.  On any failure *inout_state is left byte-for-byte untouched
 * and the report (when non-NULL) describes the kept original state. */
SaveStatus save_state_restore(const uint8_t *bytes, size_t len,
                              const SaveRestoreContext *ctx,
                              SaveState *inout_state,
                              SaveRestoreReport *out_report);

void save_state_slot_store_init(SaveSlotStore *store);

/* Write encodes first; if validation or encoding fails, the existing slot
 * image and size stay unchanged. */
SaveStatus save_state_slot_write(SaveSlotStore *store, uint32_t slot_id,
                                 const SaveState *state);

/* Read from slot 1 or 9998.  A save written by either slot can be restored
 * from either slot id.  Failure leaves *inout_state and the slot unchanged. */
SaveStatus save_state_slot_read(const SaveSlotStore *store, uint32_t slot_id,
                                const SaveRestoreContext *ctx,
                                SaveState *inout_state,
                                SaveRestoreReport *out_report);

/* Copy raw save bytes from one slot to the other.  Used to exercise the
 * ordinary <-> quick mutual-read path; the header slot id is preserved and
 * restore accepts it. */
SaveStatus save_state_slot_copy(SaveSlotStore *store, uint32_t from_slot,
                                uint32_t to_slot);

uint32_t save_state_slot_size(const SaveSlotStore *store, uint32_t slot_id);
const uint8_t *save_state_slot_bytes(const SaveSlotStore *store,
                                     uint32_t slot_id);

/* Consume a wait only on an exact match: WAIT_INPUT requires input_mask to
 * equal the recorded nonzero mask; WAIT_ACK requires completion_seq to equal
 * the recorded nonzero pending sequence.  Timer/resource waits cannot be
 * bypassed through this entry and return SAVE_ERR_WAIT_MISMATCH. */
SaveStatus save_state_resume(SaveState *state, uint64_t input_mask,
                             uint64_t completion_seq);

/* Advance one linear statement using the explicit source map.  Requires the
 * wait state to be cleared first.  No adjacent-statement guessing is done:
 * the saved next origin must match a mapping row exactly.  Appends the old
 * current statement to history and updates the next origin from the following
 * mapping row (or terminal sentinel).  The caller refreshes sentence/text from
 * the script for the new current statement. */
SaveStatus save_state_advance(SaveState *state, const SaveSourceMap *map);

#ifdef __cplusplus
}
#endif

#endif /* B04_SCRIPT_VM_SAVE_STATE_H */
