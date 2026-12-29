/* Stage 36 owner probe: bounded per-thread records for the gate-holding
 * thread.  Numeric fields only; no source text, paths or syntax ids.
 * Default OFF.  Declarations/constants only; runtime lives in s36_owner.inc. */
#ifndef B04_S36_OWNER_H
#define B04_S36_OWNER_H
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
#include <stdint.h>

#ifndef S36_TIDS
#define S36_TIDS 8u
#endif
#ifndef S36_CAP
#define S36_CAP 16384u
#endif
#ifndef S36_GATE_ROW_QUOTA
#define S36_GATE_ROW_QUOTA 4096u
#endif
#ifndef S36_STACK
#define S36_STACK 32u
#endif
#ifndef S36_GATE_CAP
#define S36_GATE_CAP 256u
#endif

enum {
    S36_K_GATE_CLOSE = 0,
    S36_K_GATE_OPEN,
    S36_K_CFG_PARSE,
    S36_K_CFG_T39_ENTRY,
    S36_K_S31_FALLBACK,
    S36_K_WAIT_SINGLE,
    S36_K_WAIT_MULTI,
    S36_K_SLEEP,
    S36_K_ARCHIVE_LOOKUP,
    S36_K_ARCHIVE_READ,
    S36_K_ARCHIVE_PAYLOAD,
    S36_K_ARCHIVE_DECRYPT,
    S36_K_ARCHIVE_INFLATE,
    S36_K_IMG_DECODE,
    S36_K_INCLUDE_FILTER,
#if defined(B04_S41_PROBE) && defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST) && !defined(S36_CONFIG_TEST)
    S41_APPLY, S41_KEY, S41_FONT, S41_METRICS, S41_GLYPH_SITE, S41_BLEND, S41_POLL_SITE,
#endif
    S36_K_N
};

enum {
    S36_F_CPU_OK = 1u,
    S36_F_CROSS_GATE = 2u,
    S36_F_FIRST_CONFIG = 4u,
    S36_F_REENTRY = 8u,
    S36_F_BAD_CLOCK = 16u,
    S36_F_CPU_UNAVAIL = 32u,
    S36_F_NO_GATE = 64u,
    S36_F_PATH_SET = 128u
};

enum {
    S36_W_REQ_TIMEOUT = 1u, /* ms==0 poll returned WAIT_TIMEOUT */
    S36_W_SATISFIED = 2u,
    S36_W_TIMEOUT = 3u,
    S36_W_FAILED = 4u,
    S36_W_INDETERMINATE = 5u,
    S36_W_N
};

typedef struct {
    volatile uint32_t ready;
    uint32_t kind, flags, tid, gate_epoch, outer_seq, depth, seq;
    uint32_t result, aux0, aux1, path_result;
    uint64_t gate_start;
    uint64_t wall_start, wall_end, self_wall;
    uint64_t cpu_start, cpu_end, self_cpu;
    uint64_t path_wall;
} S36Record;

typedef struct {
    uint32_t kind, depth, flags, gate_epoch, outer_seq, seq, rec_index;
    uint32_t result, aux0, aux1, path_result;
    uint64_t gate_start;
    uint64_t wall0, cpu0, child_wall, child_cpu;
    uint64_t path_wall;
} S36Frame;

typedef struct {
    uint32_t tid, valid, kind;
    S36Frame *frame;
} S36Token;

typedef struct {
    uint64_t records, drop, pending, overflow, reentry, bad_clock;
    uint64_t cpu_unavail, cross_gate, no_gate, gates, complete;
    uint64_t dropped_sealed;
} S36Summary;
#endif
#endif
