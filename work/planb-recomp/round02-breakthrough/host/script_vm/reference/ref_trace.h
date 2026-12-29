#ifndef B04_REF_TRACE_H
#define B04_REF_TRACE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * T40.1 (Ticket 01): Bounded, zero-allocation reference capture contract for
 * both script entry seams (0x473280 config parse, 0x438820 script eval) and
 * engine command boundaries.
 *
 * All raw guest/host addresses are mapped to deterministic logical object IDs
 * before storage so exported traces contain no absolute pointers or raw script
 * text.
 */

#ifndef REF_TRACE_CAP
#define REF_TRACE_CAP 256u
#endif
#ifndef REF_OBJ_MAP_CAP
#define REF_OBJ_MAP_CAP 64u
#endif

typedef enum RefEntryKind {
    REF_ENTRY_CFG_PARSE_473280 = 1,
    REF_ENTRY_SCRIPT_EVAL_438820 = 2,
    REF_ENTRY_ENGINE_CMD = 3,
    REF_ENTRY_BRANCH = 4,
    REF_ENTRY_WAIT = 5,
    REF_ENTRY_ADVANCE = 6
} RefEntryKind;

typedef enum RefClockSource {
    REF_CLK_NONE = 0,
    REF_CLK_WALL = 1,
    REF_CLK_REPLAY = 2
} RefClockSource;

typedef struct RefOrigin {
    uint32_t script_id;
    uint32_t source_offset;
    uint32_t converted_offset;
    uint32_t statement_no;
} RefOrigin;

typedef struct RefContextState {
    uint32_t pc;
    uint32_t stack_depth;
    uint32_t flags_hash;
    uint32_t visible_flag;
    uint32_t effect_count;
} RefContextState;

typedef struct RefEvent {
    uint64_t seq;
    uint32_t entry;          /* RefEntryKind */
    uint32_t caller_site;    /* e.g. 0x004729AC or 0x0047051A */
    uint32_t logical_obj_id; /* stable 1-based ID mapped from raw address */
    uint32_t instance_id;
    uint32_t generation;
    uint32_t input_bytes;
    uint64_t input_digest;   /* FNV-1a/64 or truncated SHA-256 fingerprint */
    uint32_t clock_source;   /* RefClockSource */
    uint32_t effect_order;   /* monotonic committed effect counter */
    int32_t  branch_value;   /* branch/result code */
    RefOrigin origin;
    RefContextState before;
    RefContextState after;
} RefEvent;

typedef struct RefObjMapEntry {
    uint64_t raw_addr;
    uint32_t logical_id;
} RefObjMapEntry;

typedef struct RefTrace {
    uint32_t enabled;
    uint32_t count;
    uint64_t next_seq;
    uint64_t dropped_events;
    uint32_t obj_map_count;
    uint32_t obj_map_overflow;
    RefObjMapEntry obj_map[REF_OBJ_MAP_CAP];
    RefEvent events[REF_TRACE_CAP];
} RefTrace;

void ref_trace_init(RefTrace *t, int enabled);
void ref_trace_reset(RefTrace *t);
uint32_t ref_trace_map_obj(RefTrace *t, uint64_t raw_addr);
int ref_trace_record(RefTrace *t, const RefEvent *ev);
uint64_t ref_trace_fnv64(const void *data, size_t len);
int ref_trace_same_key_diff_obj(const RefEvent *a, const RefEvent *b);
const RefEvent *ref_trace_at(const RefTrace *t, uint32_t index);

#ifdef __cplusplus
}
#endif

#endif
