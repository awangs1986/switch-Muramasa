/* Stage 36 ticket 03 implementation.  Included by b04_probe.c after S11
 * types and before t39_real_bridge.inc.  No Guest memory reads, no per-byte
 * clocks, no execution changes.  Output is numeric CSV written once at
 * finish(). */
#include "host/s36_config.h"
#include <stdio.h>
#include <string.h>

#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)

#ifndef S36_CONFIG_MAX_CFG_DEPTH
#define S36_CONFIG_MAX_CFG_DEPTH 8u
#define S36_CONFIG_MAX_474920_DEPTH 4u
#define S36_CONFIG_MAX_4751F0_DEPTH 4u
#endif

typedef struct {
    uint32_t valid;
    uint32_t tid, gate_epoch, outer_seq;
    uint64_t gate_start, start_tick, end_tick;
    uint32_t cfg_calls, cfg_native, cfg_lifted, reentry_count, abnormal_flags;
    uint32_t src_len_known; uint64_t src_len;
    unsigned r37_reason, r37_live, r37_orig, r37_conv, r37_segments, r37_max;
    int r37_status;
    uint64_t r37_slow, r37_hit, r37_empty, r37_miss, r37_invalid;
    uint64_t component[2];
    /* 0x473990 */
    uint64_t k990_calls, k990_reuse, k990_create, k990_fail, k990_unknown_branch;
    uint64_t k990_nodes, k990_alloc_calls, k990_alloc_bytes, k990_zero_bytes;
    uint64_t k990_helper_zero_bytes, k990_boundary_fallback;
    /* 0x474920 */
    uint64_t k920_calls, k920_impl_calls, k920_abnormal, k920_unknown_path;
    uint64_t k920_scan_iters, k920_scan_span, k920_scan_line_calls, k920_scan_dbs_calls;
    uint64_t k920_lookup_calls, k920_copy_calls, k920_copy_bytes;
    uint64_t k920_zero_calls, k920_zero_bytes, k920_alloc_calls, k920_alloc_bytes;
    uint64_t k920_list_calls, k920_list_steps;
    uint64_t k920_group_ticks[S36_G_N], k920_total_ticks;
    /* 0x4751F0 aggregates */
    uint64_t k51f0_calls, k51f0_branch[5], k51f0_nodes, k51f0_path_compares;
    uint32_t k51f0_src_len_known; uint64_t k51f0_src_len;
    uint64_t k51f0_alloc_bytes, k51f0_zero_bytes, k51f0_path_zero_bytes, k51f0_path_copy_bytes;
    uint64_t k51f0_rewrites, k51f0_first_scan_bytes, k51f0_second_scan_bytes;
    uint64_t k51f0_line_scans, k51f0_line_scan_zero, k51f0_line_scan_nonzero;
    uint64_t k51f0_range_fills, k51f0_range_fill_bytes, k51f0_unknown_exits;
} S36Outer;

typedef struct {
    uint32_t valid, outer_idx;
    uint64_t seq, start_tick, end_tick;
    uint32_t branch, result, abnormal;
    uint32_t node_visits, path_compares;
    uint32_t src_len_known; uint64_t src_len;
    uint64_t buffer_size, alloc_bytes, zero_bytes, path_zero_bytes, path_copy_bytes;
    uint64_t normalize_rewrites, first_scan_bytes, second_scan_bytes;
    uint64_t line_scan_calls, line_scan_zero, line_scan_nonzero;
    uint64_t range_fill_calls, range_fill_bytes;
} S364751F0Rec;

typedef struct { uint32_t active, adopted, closed, container; } S36Pending;
typedef struct { uint32_t active, native_seen, abnormal; } S36CfgFrame;
typedef struct {
    uint32_t active, adopted, branch_set, branch, abnormal;
    uint64_t alloc_bytes, zero_bytes, helper_zero_bytes;
} S36K990Frame;
typedef struct {
    uint32_t active, adopted, impl_seen, abnormal;
    uint64_t start_tick, total_ticks, group_ticks[S36_G_N];
    int op_group; uint64_t op_start;
    uint64_t scan_first, scan_max; uint32_t scan_iter;
    uint64_t lookup_calls, copy_calls, copy_bytes, zero_calls, zero_bytes;
    uint64_t alloc_calls, alloc_bytes, list_calls, list_steps;
    uint64_t scan_line_calls, scan_dbs_calls;
#if defined(B04_S41_PROBE) && defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST) && !defined(S36_CONFIG_TEST)
    S36Token probe41;
#endif
} S36K920Frame;
typedef struct {
    uint32_t active, adopted, branch, branch_set, result, abnormal;
    uint64_t start_tick;
    uint64_t node_visits, path_compares;
    uint32_t src_len_known; uint64_t src_len, buffer_size;
    uint64_t alloc_bytes, zero_bytes, path_zero_bytes, path_copy_bytes;
    uint64_t normalize_rewrites, first_scan_bytes, second_scan_bytes;
    uint32_t norm_active; uint64_t norm_start;
    uint32_t pass2_active; uint64_t pass2_start;
    uint32_t line_active; uint64_t line_start;
    uint64_t line_scan_calls, line_scan_zero, line_scan_nonzero;
    uint64_t range_fill_calls, range_fill_bytes;
#if defined(B04_S41_PROBE) && defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST) && !defined(S36_CONFIG_TEST)
    S36Token probe41;
#endif
} S36K51Frame;

int b04_s37_full_enabled;
static int s36_started, s36_finished;
static S36Outer s36_outer[S36_CONFIG_OUTER_CAP];
static uint32_t s36_outer_count, s36_outer_dropped, s36_outer_active = 0xFFFFFFFFu;
static S364751F0Rec s36_51rec[S36_CONFIG_4751F0_CAP];
static uint32_t s36_51rec_count, s36_51rec_dropped, s36_51seq;

static S36Pending s36_pend_990, s36_pend_920, s36_pend_51;
static S36CfgFrame s36_cfg[S36_CONFIG_MAX_CFG_DEPTH]; static uint32_t s36_cfg_depth;
static S36K990Frame s36_k990[S36_CONFIG_MAX_4751F0_DEPTH]; static uint32_t s36_k990_depth;
static S36K920Frame s36_k920[S36_CONFIG_MAX_474920_DEPTH]; static uint32_t s36_k920_depth;
static S36K51Frame s36_k51[S36_CONFIG_MAX_4751F0_DEPTH]; static uint32_t s36_k51_depth;

#ifdef S36_CONFIG_TEST
const char *s36_config_test_prefix = NULL;
static unsigned s36_test_tid = 3u;
extern uint64_t s36_config_test_tick(void);
static uint64_t s36_tick(void) { return s36_config_test_tick(); }
static int s36_tid_ok(void) { return s36_test_tid == 3u; }
#else
static uint64_t s36_tick(void) { return svcGetSystemTick(); }
static int s36_tid_ok(void) { return (unsigned)b04_thread_id == 3u; }
#endif

static S36Outer *s36_cur(void)
{
    if (!s36_tid_ok()) return NULL;
    if (!b04_s37_full_enabled || s36_outer_active >= S36_CONFIG_OUTER_CAP) return NULL;
    S36Outer *o = &s36_outer[s36_outer_active];
    return o->valid ? o : NULL;
}
static uint64_t s36_delta(uint64_t a, uint64_t b) { return a >= b ? a - b : 0u; }

#include "s37_collect.inc"

static void s36_config_start(int enabled)
{
    if (s36_started) { b04_s37_full_enabled = enabled ? 1 : 0; return; }
    if (!enabled) return;
    memset(s36_outer, 0, sizeof(s36_outer));
    memset(s36_51rec, 0, sizeof(s36_51rec));
    memset(&s36_pend_990, 0, sizeof(s36_pend_990));
    memset(&s36_pend_920, 0, sizeof(s36_pend_920));
    memset(&s36_pend_51, 0, sizeof(s36_pend_51));
    memset(s36_cfg, 0, sizeof(s36_cfg));
    memset(s36_k990, 0, sizeof(s36_k990));
    memset(s36_k920, 0, sizeof(s36_k920));
    memset(s36_k51, 0, sizeof(s36_k51));
    s36_outer_count = s36_outer_dropped = 0u;
    s36_outer_active = 0xFFFFFFFFu;
    s36_51rec_count = s36_51rec_dropped = s36_51seq = 0u;
    s36_cfg_depth = s36_k990_depth = s36_k920_depth = s36_k51_depth = 0u;
    s36_started = 1;
    s36_finished = 0;
    b04_s37_full_enabled = enabled ? 1 : 0;
}

static void s36_config_outer_begin(uint32_t tid, uint32_t gate_epoch,
                                   uint64_t gate_start, uint32_t outer_seq)
{
    if (!s36_tid_ok()) return;
    if (!s36_started || !b04_s37_full_enabled || s36_finished) return;
    if (s36_outer_active < S36_CONFIG_OUTER_CAP) {
        S36Outer *o = &s36_outer[s36_outer_active];
        if (o->valid) { ++o->reentry_count; return; }
    }
    if (s36_outer_count >= S36_CONFIG_OUTER_CAP) {
        ++s36_outer_dropped;
        s36_outer_active = 0xFFFFFFFFu;
        return;
    }
    uint32_t idx = s36_outer_count++;
    S36Outer *o = &s36_outer[idx];
    memset(o, 0, sizeof(*o));
    o->valid = 1u; o->tid = tid; o->gate_epoch = gate_epoch;
    o->gate_start = gate_start; o->outer_seq = outer_seq;
    o->start_tick = s36_tick();
    s36_outer_active = idx;
    s36_cfg_depth = s36_k990_depth = s36_k920_depth = s36_k51_depth = 0u;
}

static void s36_config_outer_end(void)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur();
    if (!o) return;
    if (s36_cfg_depth) { o->abnormal_flags |= S36_ABN_UNBALANCED_CFG; s36_cfg_depth = 0u; }
    if (s36_k990_depth) { o->abnormal_flags |= S36_ABN_UNBALANCED_473990; s36_k990_depth = 0u; }
    if (s36_k920_depth) { o->abnormal_flags |= S36_ABN_UNBALANCED_474920; s36_k920_depth = 0u; }
    if (s36_k51_depth) { o->abnormal_flags |= S36_ABN_UNBALANCED_4751F0; s36_k51_depth = 0u; }
    if (s36_pend_990.active || s36_pend_920.active || s36_pend_51.active) {
        o->abnormal_flags |= S36_ABN_BOUNDARY_MISS;
        memset(&s36_pend_990, 0, sizeof(s36_pend_990));
        memset(&s36_pend_920, 0, sizeof(s36_pend_920));
        memset(&s36_pend_51, 0, sizeof(s36_pend_51));
    }
    o->end_tick = s36_tick();
    s36_outer_active = 0xFFFFFFFFu;
}

/* ---------------- 0x473280 parse wrapper / path ---------------- */
void s36_config_cfg_enter(void)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    if (s36_cfg_depth) ++o->reentry_count;
    if (s36_cfg_depth >= S36_CONFIG_MAX_CFG_DEPTH) { o->abnormal_flags |= S36_ABN_UNBALANCED_CFG; return; }
    S36CfgFrame *f = &s36_cfg[s36_cfg_depth++];
    memset(f, 0, sizeof(*f)); f->active = 1u;
    ++o->cfg_calls;
}
void s36_config_cfg_leave(void)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    if (!s36_cfg_depth) { o->abnormal_flags |= S36_ABN_UNBALANCED_CFG; return; }
    S36CfgFrame *f = &s36_cfg[--s36_cfg_depth];
    if (f->native_seen) ++o->cfg_native; else ++o->cfg_lifted;
    if (f->abnormal) o->abnormal_flags |= f->abnormal;
    f->active = 0u;
}
void s36_config_native_cfg_begin(uint32_t known_len)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    if (s36_cfg_depth) {
        S36CfgFrame *f = &s36_cfg[s36_cfg_depth - 1u];
        f->native_seen = 1u;
        o->src_len_known = 1u; o->src_len = known_len;
    }
}
void s36_config_native_cfg_abort(int mutated)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    o->abnormal_flags |= S36_ABN_NATIVE_ABORT;
    if (s36_cfg_depth) s36_cfg[s36_cfg_depth - 1u].abnormal |= S36_ABN_NATIVE_ABORT;
    if (mutated) ++o->abnormal_flags; /* bitwise marker: mutation present */
}

/* ---------------- 0x473990 ---------------- */
static void s36_k990_finish_frame(S36Outer *o, S36K990Frame *f, int ok, uint32_t node, int from_boundary)
{
    ++o->k990_calls;
    if (!f->branch_set) ++o->k990_unknown_branch;
    else if (f->branch == 1) ++o->k990_reuse;
    else if (f->branch == 2) ++o->k990_create;
    if (ok && node) ++o->k990_nodes;
    if (!ok) ++o->k990_fail;
    if (f->alloc_bytes) { ++o->k990_alloc_calls; o->k990_alloc_bytes += f->alloc_bytes; }
    o->k990_zero_bytes += f->zero_bytes;
    o->k990_helper_zero_bytes += f->helper_zero_bytes;
    if (from_boundary) ++o->k990_boundary_fallback;
}
void s36_config_473990_enter(void)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    if (s36_k990_depth >= S36_CONFIG_MAX_4751F0_DEPTH) { o->abnormal_flags |= S36_ABN_UNBALANCED_473990; return; }
    S36K990Frame *f = &s36_k990[s36_k990_depth++];
    memset(f, 0, sizeof(*f)); f->active = 1u;
    if (s36_pend_990.active && !s36_pend_990.adopted) {
        s36_pend_990.adopted = 1u; f->adopted = 1u;
    }
}
void s36_config_473990_leave(uint32_t ok)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    if (!s36_k990_depth) { o->abnormal_flags |= S36_ABN_UNBALANCED_473990; return; }
    S36K990Frame *f = &s36_k990[--s36_k990_depth];
    uint32_t node = ok ? 1u : 0u;
    s36_k990_finish_frame(o, f, ok ? 1 : 0, node, 0);
    if (f->adopted && s36_pend_990.active) s36_pend_990.closed = 1u;
    f->active = 0u;
}
void s36_config_473990_branch(int reuse)
{
    if (!s36_tid_ok() || !s36_k990_depth) return;
    S36K990Frame *f = &s36_k990[s36_k990_depth - 1u];
    if (!f->branch_set) { f->branch_set = 1u; f->branch = reuse ? 1u : 2u; }
}
void s36_config_473990_alloc_passed(uint64_t bytes)
{
    if (!s36_tid_ok() || !s36_k990_depth) return;
    s36_k990[s36_k990_depth - 1u].alloc_bytes += bytes;
}
void s36_config_473990_zero_passed(uint64_t bytes)
{
    if (!s36_tid_ok() || !s36_k990_depth) return;
    s36_k990[s36_k990_depth - 1u].zero_bytes += bytes;
}
void s36_config_helper_zero_passed(uint64_t bytes)
{
    if (s36_tid_ok() && s36_k990_depth) s36_k990[s36_k990_depth - 1u].helper_zero_bytes += bytes;
}
void s36_config_473990_boundary_enter(uint32_t container)
{
    if (!s36_tid_ok() || !s36_cur()) return;
    s36_pend_990.active = 1u; s36_pend_990.adopted = 0u;
    s36_pend_990.closed = 0u; s36_pend_990.container = container;
}
void s36_config_473990_boundary_leave(int ok, uint32_t node, uint32_t container)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    if (s36_pend_990.active && s36_pend_990.adopted) {
        if (!s36_pend_990.closed) o->abnormal_flags |= S36_ABN_BOUNDARY_MISS;
        s36_pend_990.active = 0u;
        return;
    }
    if (!s36_pend_990.active) return;
    S36K990Frame f; memset(&f, 0, sizeof(f));
    if (ok && node) {
        f.branch_set = 1u;
        if (container && node == container + 0x2C130u) f.branch = 1u; /* reuse head */
        else { f.branch = 2u; f.alloc_bytes = 0x9F40u; f.zero_bytes = 0x9F40u; }
        f.helper_zero_bytes = 0x9EC8u;
    }
    s36_k990_finish_frame(o, &f, ok ? 1 : 0, node, 1);
    s36_pend_990.active = 0u;
}
void s36_config_473990_native_result(uint32_t container, uint32_t node)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    int adopted = 0;
    if (s36_pend_990.active && !s36_pend_990.adopted) {
        s36_pend_990.adopted = 1u; s36_pend_990.closed = 1u;
        s36_pend_990.active = 0u; adopted = 1;
    }
    S36K990Frame f; memset(&f, 0, sizeof(f));
    if (node != 0u) {
        f.branch_set = 1u;
        if (node == container + 0x2C130u) f.branch = 1u;
        else { f.branch = 2u; f.alloc_bytes = 0x9F40u; f.zero_bytes = 0x9F40u; }
        f.helper_zero_bytes = 0x9EC8u;
    }
    s36_k990_finish_frame(o, &f, node != 0u ? 1 : 0, node, 0);
    (void)adopted;
}

/* ---------------- 0x474920 ---------------- */
void s36_config_474920_enter(void)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    if (s36_k920_depth >= S36_CONFIG_MAX_474920_DEPTH) { o->abnormal_flags |= S36_ABN_UNBALANCED_474920; return; }
    S36K920Frame *f = &s36_k920[s36_k920_depth++];
    memset(f, 0, sizeof(*f));
#if defined(B04_S41_PROBE) && defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST) && !defined(S36_CONFIG_TEST)
    f->probe41 = s36_owner_enter_kind(S41_APPLY, 0u, 0u);
#endif
    f->active = 1u; f->op_group = -1;
    f->start_tick = s36_tick();
    if (s36_pend_920.active && !s36_pend_920.adopted) {
        s36_pend_920.adopted = 1u; f->adopted = 1u;
    }
    ++o->k920_calls;
}
void s36_config_474920_impl_enter(void)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o || !s36_k920_depth) return;
    s36_k920[s36_k920_depth - 1u].impl_seen = 1u;
    ++o->k920_impl_calls;
}
void s36_config_474920_abnormal(void)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    ++o->k920_abnormal;
    if (s36_k920_depth) s36_k920[s36_k920_depth - 1u].abnormal = 1u;
}
void s36_config_474920_op_begin(int group, uint64_t bytes)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o || !s36_k920_depth || group < 0 || group >= S36_G_N) return;
    S36K920Frame *f = &s36_k920[s36_k920_depth - 1u];
    if (group == S36_G_LOOKUP) ++f->lookup_calls;
    else if (group == S36_G_COPY) { ++f->copy_calls; f->copy_bytes += bytes; }
    else if (group == S36_G_ZERO) { ++f->zero_calls; f->zero_bytes += bytes; }
    else if (group == S36_G_ALLOC) { ++f->alloc_calls; f->alloc_bytes += bytes; }
    if (f->op_group >= 0) {
        o->abnormal_flags |= S36_ABN_NESTED_OP;
        return; /* keep outer exclusive span; counts still exact */
    }
    f->op_group = group; f->op_start = s36_tick();
}
void s36_config_474920_op_end(int group)
{
    if (!s36_tid_ok() || !s36_k920_depth) return;
    S36K920Frame *f = &s36_k920[s36_k920_depth - 1u];
    if (f->op_group != group) return;
    uint64_t now = s36_tick();
    f->group_ticks[group] += s36_delta(now, f->op_start);
    f->op_group = -1;
}
void s36_config_474920_scan_cursor(uint32_t va)
{
    if (!s36_tid_ok() || !s36_k920_depth) return;
    S36K920Frame *f = &s36_k920[s36_k920_depth - 1u];
    if (f->scan_iter == 0u) { f->scan_first = va; f->scan_max = va; }
    else if (va > f->scan_max) f->scan_max = va;
    ++f->scan_iter;
}
void s36_config_474920_scan_call(int is_line_scan)
{
    if (!s36_tid_ok() || !s36_k920_depth) return;
    if (is_line_scan) ++s36_k920[s36_k920_depth - 1u].scan_line_calls;
    else ++s36_k920[s36_k920_depth - 1u].scan_dbs_calls;
}
void s36_config_474920_list_begin(void)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o || !s36_k920_depth) return;
    S36K920Frame *f = &s36_k920[s36_k920_depth - 1u];
    ++f->list_calls;
    s36_config_474920_op_begin(S36_G_LIST, 0u);
}
void s36_config_474920_list_step(void)
{
    if (s36_tid_ok() && s36_k920_depth) ++s36_k920[s36_k920_depth - 1u].list_steps;
}
void s36_config_474920_list_end(void) { s36_config_474920_op_end(S36_G_LIST); }
void s36_config_474920_boundary_enter(void)
{
    if (!s36_tid_ok() || !s36_cur()) return;
    s36_pend_920.active = 1u; s36_pend_920.adopted = 0u; s36_pend_920.closed = 0u;
}
void s36_config_474920_boundary_leave(int ok, uint32_t result)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    (void)result;
    if (s36_pend_920.active && s36_pend_920.adopted) {
        if (!s36_pend_920.closed) o->abnormal_flags |= S36_ABN_BOUNDARY_MISS;
        s36_pend_920.active = 0u; return;
    }
    if (s36_pend_920.active) {
        ++o->k920_calls;
        if (!ok) ++o->k920_abnormal;
        else ++o->k920_unknown_path;
        s36_pend_920.active = 0u;
    }
}
void s36_config_474920_leave(void)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    if (!s36_k920_depth) { o->abnormal_flags |= S36_ABN_UNBALANCED_474920; return; }
    S36K920Frame *f = &s36_k920[--s36_k920_depth];
#if defined(B04_S41_PROBE) && defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST) && !defined(S36_CONFIG_TEST)
    s36_owner_leave(f->probe41, 0u, 0u, 0u);
#endif
    uint64_t now = s36_tick();
    if (f->op_group >= 0) {
        f->group_ticks[f->op_group] += s36_delta(now, f->op_start);
        f->op_group = -1; o->abnormal_flags |= S36_ABN_NESTED_OP;
    }
    f->total_ticks = s36_delta(now, f->start_tick);
    uint64_t other = 0u;
    for (int g = 0; g < S36_G_N; ++g) if (g != S36_G_SCAN) other += f->group_ticks[g];
    if (other > f->total_ticks) other = f->total_ticks;
    f->group_ticks[S36_G_SCAN] = f->total_ticks - other;
    o->k920_scan_iters += f->scan_iter;
    o->k920_scan_span += (f->scan_iter && f->scan_max >= f->scan_first) ? (f->scan_max - f->scan_first) : 0u;
    o->k920_scan_line_calls += f->scan_line_calls;
    o->k920_scan_dbs_calls += f->scan_dbs_calls;
    o->k920_lookup_calls += f->lookup_calls;
    o->k920_copy_calls += f->copy_calls; o->k920_copy_bytes += f->copy_bytes;
    o->k920_zero_calls += f->zero_calls; o->k920_zero_bytes += f->zero_bytes;
    o->k920_alloc_calls += f->alloc_calls; o->k920_alloc_bytes += f->alloc_bytes;
    o->k920_list_calls += f->list_calls; o->k920_list_steps += f->list_steps;
    for (int g = 0; g < S36_G_N; ++g) o->k920_group_ticks[g] += f->group_ticks[g];
    o->k920_total_ticks += f->total_ticks;
    if (f->adopted && s36_pend_920.active) s36_pend_920.closed = 1u;
    if (!f->impl_seen) ++o->k920_unknown_path;
    f->active = 0u;
}

/* ---------------- 0x4751F0 ---------------- */
static S36K51Frame *s36_k51_top(void)
{
    if (!s36_tid_ok()) return NULL;
    return s36_k51_depth ? &s36_k51[s36_k51_depth - 1u] : NULL;
}
void s36_config_4751f0_enter(void)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    if (s36_k51_depth >= S36_CONFIG_MAX_4751F0_DEPTH) { o->abnormal_flags |= S36_ABN_UNBALANCED_4751F0; return; }
    S36K51Frame *f = &s36_k51[s36_k51_depth++];
    memset(f, 0, sizeof(*f));
#if defined(B04_S41_PROBE) && defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST) && !defined(S36_CONFIG_TEST)
    f->probe41 = s36_owner_enter_kind(S41_KEY, 0u, 0u);
#endif
    f->active = 1u; f->start_tick = s36_tick();
    if (s36_pend_51.active && !s36_pend_51.adopted) {
        s36_pend_51.adopted = 1u; f->adopted = 1u;
    }
}
void s36_config_4751f0_branch(int branch)
{
    S36K51Frame *f = s36_k51_top(); if (!f) return;
    if (branch == S36_4751F0_FAIL) { f->branch = branch; f->branch_set = 1u; return; }
    if (!f->branch_set) { f->branch = (uint32_t)branch; f->branch_set = 1u; }
}
void s36_config_4751f0_len_compare(uint32_t node_len, uint32_t cur_len)
{
    S36K51Frame *f = s36_k51_top(); if (!f) return;
    f->src_len_known = 1u; f->src_len = cur_len;
    if (!f->branch_set) {
        f->branch = (node_len == cur_len) ? S36_4751F0_HIT : S36_4751F0_REBUILD_LEN;
        f->branch_set = 1u;
    }
}
void s36_config_4751f0_node_compare(void)
{
    S36K51Frame *f = s36_k51_top(); if (!f) return;
    ++f->node_visits; ++f->path_compares;
}
void s36_config_4751f0_src_len(uint32_t len)
{
    S36K51Frame *f = s36_k51_top(); if (!f) return;
    f->src_len_known = 1u; f->src_len = len;
}
void s36_config_4751f0_alloc_size(uint64_t bytes) { S36K51Frame *f = s36_k51_top(); if (f) { f->buffer_size = bytes; f->alloc_bytes += bytes; } }
void s36_config_4751f0_zero_size(uint64_t bytes) { S36K51Frame *f = s36_k51_top(); if (f) f->zero_bytes += bytes; }
void s36_config_4751f0_path_zero(uint64_t bytes) { S36K51Frame *f = s36_k51_top(); if (f) f->path_zero_bytes += bytes; }
void s36_config_4751f0_path_copy(uint64_t bytes) { S36K51Frame *f = s36_k51_top(); if (f) f->path_copy_bytes += bytes; }
void s36_config_4751f0_norm_start(uint32_t va)
{
    S36K51Frame *f = s36_k51_top(); if (!f) return;
    f->norm_active = va ? 1u : 0u; f->norm_start = va;
}
void s36_config_4751f0_norm_end(uint32_t va)
{
    S36K51Frame *f = s36_k51_top(); if (!f) return;
    if (f->norm_active) {
        f->first_scan_bytes += s36_delta(va, f->norm_start);
        f->norm_active = 0u;
    }
}
void s36_config_4751f0_rewrite(void) { S36K51Frame *f = s36_k51_top(); if (f) ++f->normalize_rewrites; }
void s36_config_4751f0_pass2_start(uint32_t va)
{
    S36K51Frame *f = s36_k51_top(); if (!f) return;
    f->pass2_active = va ? 1u : 0u; f->pass2_start = va;
}
void s36_config_4751f0_pass2_end(uint32_t va)
{
    S36K51Frame *f = s36_k51_top(); if (!f) return;
    if (f->pass2_active) {
        f->second_scan_bytes += s36_delta(va, f->pass2_start);
        f->pass2_active = 0u;
    }
}
void s36_config_4751f0_line_scan_begin(uint32_t va)
{
    S36K51Frame *f = s36_k51_top(); if (!f) return;
    ++f->line_scan_calls; f->line_start = va; f->line_active = 1u;
}
void s36_config_4751f0_line_scan_end(int result, uint32_t new_va)
{
    S36K51Frame *f = s36_k51_top(); if (!f) return;
    (void)new_va;
    if (!f->line_active) return;
    f->line_active = 0u;
    if (result) ++f->line_scan_nonzero; else ++f->line_scan_zero;
}
void s36_config_4751f0_range_fill(uint64_t bytes)
{
    S36K51Frame *f = s36_k51_top(); if (!f) return;
    ++f->range_fill_calls; f->range_fill_bytes += bytes;
}
static void s36_51_emit(S36Outer *o, S36K51Frame *f, uint32_t result, uint32_t abnormal, int from_boundary)
{
    uint64_t end = s36_tick();
    uint32_t br = f->branch_set ? f->branch : S36_4751F0_UNKNOWN;
    if (br > S36_4751F0_FAIL) br = S36_4751F0_UNKNOWN;
    if (!from_boundary) {
        if (s36_51rec_count < S36_CONFIG_4751F0_CAP) {
            S364751F0Rec *r = &s36_51rec[s36_51rec_count++];
            memset(r, 0, sizeof(*r));
            r->valid = 1u; r->outer_idx = s36_outer_active; r->seq = ++s36_51seq;
            r->start_tick = f->start_tick; r->end_tick = end;
            r->branch = br; r->result = result; r->abnormal = abnormal;
            r->node_visits = (uint32_t)f->node_visits; r->path_compares = (uint32_t)f->path_compares;
            r->src_len_known = f->src_len_known; r->src_len = f->src_len;
            r->buffer_size = f->buffer_size; r->alloc_bytes = f->alloc_bytes;
            r->zero_bytes = f->zero_bytes; r->path_zero_bytes = f->path_zero_bytes;
            r->path_copy_bytes = f->path_copy_bytes;
            r->normalize_rewrites = f->normalize_rewrites;
            r->first_scan_bytes = f->first_scan_bytes; r->second_scan_bytes = f->second_scan_bytes;
            r->line_scan_calls = f->line_scan_calls; r->line_scan_zero = f->line_scan_zero;
            r->line_scan_nonzero = f->line_scan_nonzero;
            r->range_fill_calls = f->range_fill_calls; r->range_fill_bytes = f->range_fill_bytes;
        } else ++s36_51rec_dropped;
    }
    ++o->k51f0_calls; ++o->k51f0_branch[br];
    if (br == S36_4751F0_UNKNOWN) ++o->k51f0_unknown_exits;
    o->k51f0_nodes += f->node_visits; o->k51f0_path_compares += f->path_compares;
    if (f->src_len_known) { o->k51f0_src_len_known = 1u; o->k51f0_src_len = f->src_len; }
    o->k51f0_alloc_bytes += f->alloc_bytes; o->k51f0_zero_bytes += f->zero_bytes;
    o->k51f0_path_zero_bytes += f->path_zero_bytes; o->k51f0_path_copy_bytes += f->path_copy_bytes;
    o->k51f0_rewrites += f->normalize_rewrites;
    o->k51f0_first_scan_bytes += f->first_scan_bytes;
    o->k51f0_second_scan_bytes += f->second_scan_bytes;
    o->k51f0_line_scans += f->line_scan_calls;
    o->k51f0_line_scan_zero += f->line_scan_zero;
    o->k51f0_line_scan_nonzero += f->line_scan_nonzero;
    o->k51f0_range_fills += f->range_fill_calls;
    o->k51f0_range_fill_bytes += f->range_fill_bytes;
    if (abnormal) o->abnormal_flags |= abnormal;
}
void s36_config_4751f0_leave(uint32_t result)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    if (!s36_k51_depth) { o->abnormal_flags |= S36_ABN_UNBALANCED_4751F0; return; }
    S36K51Frame f = s36_k51[--s36_k51_depth];
#if defined(B04_S41_PROBE) && defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST) && !defined(S36_CONFIG_TEST)
    s36_owner_leave(f.probe41, 0u, 0u, 0u);
#endif
    uint32_t abn = f.abnormal;
    if (f.norm_active || f.pass2_active || f.line_active) abn |= S36_ABN_BOUNDARY_MISS;
    s36_51_emit(o, &f, result, abn, 0);
    if (f.adopted && s36_pend_51.active) s36_pend_51.closed = 1u;
}
void s36_config_4751f0_boundary_enter(void)
{
    if (!s36_tid_ok() || !s36_cur()) return;
    s36_pend_51.active = 1u; s36_pend_51.adopted = 0u; s36_pend_51.closed = 0u;
}
void s36_config_4751f0_boundary_leave(int ok, uint32_t result)
{
    if (!s36_tid_ok()) return;
    S36Outer *o = s36_cur(); if (!o) return;
    if (s36_pend_51.active && s36_pend_51.adopted) {
        if (!s36_pend_51.closed) o->abnormal_flags |= S36_ABN_BOUNDARY_MISS;
        s36_pend_51.active = 0u; return;
    }
    if (s36_pend_51.active) {
        S36K51Frame f; memset(&f, 0, sizeof(f));
        f.start_tick = s36_tick();
        s36_51_emit(o, &f, result, ok ? 0u : S36_ABN_BOUNDARY_MISS, 1);
        s36_pend_51.active = 0u;
    }
}

/* ---------------- output ---------------- */
uint64_t b04_s36_component_begin(void) { return s36_cur() ? s36_tick() : 0u; }
void b04_s36_component_end(unsigned slot, uint64_t start) {
    S36Outer *o = s36_cur();
    if (start && o && slot < 2u) o->component[slot] += s36_delta(s36_tick(), start);
}
static int s36_write_csvs(const char *prefix)
{
    char path[512];
    snprintf(path, sizeof(path), "%s.csv", prefix);
    FILE *fo = fopen(path, "wbx");
    if (!fo) return 0;
    fprintf(fo,
        "record,outer_seq,tid,gate_epoch,gate_start_tick,start_tick,end_tick,wall_ticks,"
        "cfg_calls,cfg_native,cfg_lifted,reentry_count,abnormal_flags,src_len_known,src_len,"
        "k473990_calls,k473990_reuse,k473990_create,k473990_fail,k473990_unknown_branch,"
        "k473990_nodes,k473990_alloc_calls,k473990_alloc_bytes,k473990_zero_bytes,"
        "k473990_helper_zero_bytes,k473990_boundary_fallback,"
        "k474920_calls,k474920_impl_calls,k474920_abnormal,k474920_unknown_path,"
        "k474920_scan_iters,k474920_scan_span,k474920_scan_line_calls,k474920_scan_dbs_calls,"
        "k474920_scan_ticks,k474920_lookup_calls,k474920_lookup_ticks,"
        "k474920_copy_calls,k474920_copy_bytes,k474920_copy_ticks,"
        "k474920_zero_calls,k474920_zero_bytes,k474920_zero_ticks,"
        "k474920_alloc_calls,k474920_alloc_bytes,k474920_alloc_ticks,"
        "k474920_list_calls,k474920_list_steps,k474920_list_ticks,k474920_total_ticks,"
        "k4751f0_calls,k4751f0_hit,k4751f0_notfound,k4751f0_rebuild_len,k4751f0_fail,"
        "k4751f0_unknown,k4751f0_nodes,k4751f0_path_compares,k4751f0_src_len_known,"
        "k4751f0_src_len,k4751f0_alloc_bytes,k4751f0_zero_bytes,k4751f0_path_zero_bytes,"
        "k4751f0_path_copy_bytes,k4751f0_rewrites,k4751f0_first_scan_bytes,"
        "k4751f0_second_scan_bytes,k4751f0_line_scans,k4751f0_line_scan_zero,"
        "k4751f0_line_scan_nonzero,k4751f0_range_fills,k4751f0_range_fill_bytes,"
        "k4751f0_unknown_exits,k474620_ticks,k4746f0_ticks,r37_reason,r37_live,r37_orig,r37_conv,r37_segments,r37_status,r37_slow,r37_hit,r37_empty,r37_miss,r37_invalid,r37_max\n");
    for (uint32_t i = 0u; i < s36_outer_count; ++i) {
        S36Outer *o = &s36_outer[i];
        fprintf(fo,
            "%u,%u,%u,%u,%llu,%llu,%llu,%llu,"
            "%u,%u,%u,%u,%u,%u,%llu,"
            "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
            "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
            "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
            "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%u,%llu,%llu,%llu,%llu,"
            "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu",
            i + 1u, o->outer_seq, o->tid, o->gate_epoch,
            (unsigned long long)o->gate_start, (unsigned long long)o->start_tick,
            (unsigned long long)o->end_tick,
            (unsigned long long)s36_delta(o->end_tick, o->start_tick),
            o->cfg_calls, o->cfg_native, o->cfg_lifted, o->reentry_count,
            o->abnormal_flags, o->src_len_known, (unsigned long long)o->src_len,
            (unsigned long long)o->k990_calls, (unsigned long long)o->k990_reuse,
            (unsigned long long)o->k990_create, (unsigned long long)o->k990_fail,
            (unsigned long long)o->k990_unknown_branch, (unsigned long long)o->k990_nodes,
            (unsigned long long)o->k990_alloc_calls, (unsigned long long)o->k990_alloc_bytes,
            (unsigned long long)o->k990_zero_bytes, (unsigned long long)o->k990_helper_zero_bytes,
            (unsigned long long)o->k990_boundary_fallback,
            (unsigned long long)o->k920_calls, (unsigned long long)o->k920_impl_calls,
            (unsigned long long)o->k920_abnormal, (unsigned long long)o->k920_unknown_path,
            (unsigned long long)o->k920_scan_iters, (unsigned long long)o->k920_scan_span,
            (unsigned long long)o->k920_scan_line_calls, (unsigned long long)o->k920_scan_dbs_calls,
            (unsigned long long)o->k920_group_ticks[S36_G_SCAN],
            (unsigned long long)o->k920_lookup_calls,
            (unsigned long long)o->k920_group_ticks[S36_G_LOOKUP],
            (unsigned long long)o->k920_copy_calls, (unsigned long long)o->k920_copy_bytes,
            (unsigned long long)o->k920_group_ticks[S36_G_COPY],
            (unsigned long long)o->k920_zero_calls, (unsigned long long)o->k920_zero_bytes,
            (unsigned long long)o->k920_group_ticks[S36_G_ZERO],
            (unsigned long long)o->k920_alloc_calls, (unsigned long long)o->k920_alloc_bytes,
            (unsigned long long)o->k920_group_ticks[S36_G_ALLOC],
            (unsigned long long)o->k920_list_calls, (unsigned long long)o->k920_list_steps,
            (unsigned long long)o->k920_group_ticks[S36_G_LIST],
            (unsigned long long)o->k920_total_ticks,
            (unsigned long long)o->k51f0_calls, (unsigned long long)o->k51f0_branch[S36_4751F0_HIT],
            (unsigned long long)o->k51f0_branch[S36_4751F0_NOTFOUND],
            (unsigned long long)o->k51f0_branch[S36_4751F0_REBUILD_LEN],
            (unsigned long long)o->k51f0_branch[S36_4751F0_FAIL],
            (unsigned long long)o->k51f0_branch[S36_4751F0_UNKNOWN],
            (unsigned long long)o->k51f0_nodes, (unsigned long long)o->k51f0_path_compares,
            o->k51f0_src_len_known, (unsigned long long)o->k51f0_src_len,
            (unsigned long long)o->k51f0_alloc_bytes, (unsigned long long)o->k51f0_zero_bytes,
            (unsigned long long)o->k51f0_path_zero_bytes,
            (unsigned long long)o->k51f0_path_copy_bytes,
            (unsigned long long)o->k51f0_rewrites,
            (unsigned long long)o->k51f0_first_scan_bytes,
            (unsigned long long)o->k51f0_second_scan_bytes,
            (unsigned long long)o->k51f0_line_scans,
            (unsigned long long)o->k51f0_line_scan_zero,
            (unsigned long long)o->k51f0_line_scan_nonzero,
            (unsigned long long)o->k51f0_range_fills,
            (unsigned long long)o->k51f0_range_fill_bytes,
            (unsigned long long)o->k51f0_unknown_exits,
            (unsigned long long)o->component[0], (unsigned long long)o->component[1]);
        if (s37_export(fo, o) < 0) { fclose(fo); return 0; }
    }
    int err_fo = ferror(fo);
    if (fclose(fo) || err_fo) return 0;

    snprintf(path, sizeof(path), "%s-4751f0.csv", prefix);
    FILE *fs = fopen(path, "wbx");
    if (!fs) return 0;
    fprintf(fs,
        "seq,outer_seq,gate_epoch,start_tick,end_tick,wall_ticks,branch,result,abnormal,"
        "node_visits,path_compares,src_len_known,src_len,buffer_size,alloc_bytes,"
        "zero_bytes,path_zero_bytes,path_copy_bytes,normalize_rewrites,first_scan_bytes,"
        "second_scan_bytes,line_scan_calls,line_scan_zero,line_scan_nonzero,"
        "range_fill_calls,range_fill_bytes\n");
    for (uint32_t i = 0u; i < s36_51rec_count; ++i) {
        S364751F0Rec *r = &s36_51rec[i];
        S36Outer *o = (r->outer_idx < s36_outer_count) ? &s36_outer[r->outer_idx] : NULL;
        fprintf(fs,
            "%llu,%u,%u,%llu,%llu,%llu,%u,%u,%u,%u,%u,%u,%llu,%llu,%llu,%llu,%llu,"
            "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
            (unsigned long long)r->seq, o ? o->outer_seq : 0u, o ? o->gate_epoch : 0u,
            (unsigned long long)r->start_tick, (unsigned long long)r->end_tick,
            (unsigned long long)s36_delta(r->end_tick, r->start_tick),
            r->branch, r->result, r->abnormal, r->node_visits, r->path_compares,
            r->src_len_known, (unsigned long long)r->src_len,
            (unsigned long long)r->buffer_size, (unsigned long long)r->alloc_bytes,
            (unsigned long long)r->zero_bytes, (unsigned long long)r->path_zero_bytes,
            (unsigned long long)r->path_copy_bytes,
            (unsigned long long)r->normalize_rewrites,
            (unsigned long long)r->first_scan_bytes,
            (unsigned long long)r->second_scan_bytes,
            (unsigned long long)r->line_scan_calls,
            (unsigned long long)r->line_scan_zero,
            (unsigned long long)r->line_scan_nonzero,
            (unsigned long long)r->range_fill_calls,
            (unsigned long long)r->range_fill_bytes);
    }
    int err_fs = ferror(fs);
    if (fclose(fs) || err_fs) return 0;
    return 1;
}

static void s36_config_finish(void)
{
    if (!s36_started || s36_finished) return;
    s36_finished = 1;
    if (!b04_s37_full_enabled) return;
    S36Outer *o = s36_cur();
    if (o) { o->abnormal_flags |= S36_ABN_FINISH_ACTIVE; s36_config_outer_end(); }
#ifdef S36_CONFIG_TEST
    if (s36_config_test_prefix) s36_write_csvs(s36_config_test_prefix);
#else
    int ok = s36_write_csvs("sdmc:/muramasa/b04-s36-config");
    char line[192];
    snprintf(line, sizeof(line), "S36_CONFIG rows=%u k4751f0=%u dropped_outer=%u dropped_4751f0=%u io_ok=%d",
             s36_outer_count, s36_51rec_count, s36_outer_dropped, s36_51rec_dropped, ok);
    s36_owner_marker_log(line);
#endif
}

#ifdef S36_CONFIG_TEST
static void s36_config_test_reset(void)
{
    s36_started = s36_finished = b04_s37_full_enabled = 0;
    memset(s36_outer, 0, sizeof(s36_outer));
    memset(s36_51rec, 0, sizeof(s36_51rec));
    memset(&s36_pend_990, 0, sizeof(s36_pend_990));
    memset(&s36_pend_920, 0, sizeof(s36_pend_920));
    memset(&s36_pend_51, 0, sizeof(s36_pend_51));
    memset(s36_cfg, 0, sizeof(s36_cfg));
    memset(s36_k990, 0, sizeof(s36_k990));
    memset(s36_k920, 0, sizeof(s36_k920));
    memset(s36_k51, 0, sizeof(s36_k51));
    s36_outer_count = s36_outer_dropped = s36_51rec_count = s36_51rec_dropped = s36_51seq = 0u;
    s36_outer_active = 0xFFFFFFFFu;
    s36_cfg_depth = s36_k990_depth = s36_k920_depth = s36_k51_depth = 0u;
}
#endif

#else /* unsupported platform or T14 measurement build: no behaviour */

static void s36_config_start(int enabled) { (void)enabled; }
static void s36_config_finish(void) {}
static void s36_config_outer_begin(uint32_t tid, uint32_t gate_epoch,
                                   uint64_t gate_start, uint32_t outer_seq)
{ (void)tid; (void)gate_epoch; (void)gate_start; (void)outer_seq; }
static void s36_config_outer_end(void) {}

#endif
