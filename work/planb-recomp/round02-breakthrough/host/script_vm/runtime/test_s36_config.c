/* Standalone numeric checks for Stage 36 ticket 03 (host/s36_config.inc).
 * Built only as a small Win64 console test; no emulator/guest is involved. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define __SWITCH__ 1
#define S36_CONFIG_TEST 1
#include "host/s36_config.inc"

static uint64_t g_test_tick = 1000;
uint64_t s36_config_test_tick(void) { return ++g_test_tick; }

static unsigned g_checks;
static void check(int cond, const char *msg)
{
    ++g_checks;
    if (!cond) { fprintf(stderr, "FAIL: %s\n", msg); exit(1); }
}
static int file_has_line(const char *path, const char *needle)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char line[8192];
    int ok = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, needle)) { ok = 1; break; }
    }
    fclose(f);
    return ok;
}

int main(void)
{
    const char *job = getenv("S31_JOB");
    if (!job || !job[0]) { fprintf(stderr, "S31_JOB missing\n"); return 2; }
    char prefix[512], outer_csv[560], sub_csv[600];
    snprintf(prefix, sizeof(prefix), "%s/test-s36-config", job);
    snprintf(outer_csv, sizeof(outer_csv), "%s.csv", prefix);
    snprintf(sub_csv, sizeof(sub_csv), "%s-4751f0.csv", prefix);
    s36_config_test_prefix = prefix;
    s36_test_tid = 3u;

    /* 1. disabled mode: no rows written, no lifecycle behaviour */
    remove(outer_csv); remove(sub_csv);
    s36_config_test_reset();
    s36_config_start(0);
    s36_config_outer_begin(3u, 7u, 1000u, 1u);
    s36_config_cfg_enter();
    s36_config_4751f0_enter();
    s36_config_4751f0_leave(1u);
    s36_config_cfg_leave();
    s36_config_outer_end();
    s36_config_finish();
    check(s36_outer_count == 0u, "disabled writes no outer rows");

    /* 2. single-pass hit: path compare, length equal, only 0x475350 loop */
    s36_config_test_reset();
    s36_config_start(1);
    s36_config_outer_begin(3u, 9u, 890662634ull, 42u);
    s36_config_cfg_enter();
    s36_config_native_cfg_begin(12u);
    s36_config_4751f0_enter();
    s36_config_4751f0_node_compare();
    s36_config_4751f0_node_compare();
    s36_config_4751f0_len_compare(12u, 12u);
    s36_config_4751f0_norm_start(0x1000u);
    s36_config_4751f0_rewrite();
    s36_config_4751f0_rewrite();
    s36_config_4751f0_norm_end(0x100Cu);
    s36_config_4751f0_leave(1u);
    s36_config_cfg_leave();
    s36_config_outer_end();
    s36_config_finish();
    {
        S36Outer *o = &s36_outer[0];
        S364751F0Rec *r = &s36_51rec[0];
        check(o->outer_seq == 42u && o->gate_epoch == 9u, "outer metadata");
        check(o->gate_start == 890662634ull, "outer gate_start exact");
        check(o->cfg_calls == 1u && o->cfg_native == 1u && o->cfg_lifted == 0u, "native cfg count");
        check(o->k51f0_calls == 1u && o->k51f0_branch[S36_4751F0_HIT] == 1u, "hit branch");
        check(r->branch == S36_4751F0_HIT && r->path_compares == 2u && r->node_visits == 2u, "hit compare counts");
        check(r->src_len_known == 1u && r->src_len == 12u, "hit known src len");
        check(r->normalize_rewrites == 2u && r->first_scan_bytes == 12u && r->second_scan_bytes == 0u,
              "hit single pass and rewrites");
        check(r->alloc_bytes == 0u && r->zero_bytes == 0u, "hit does not allocate/zero buffer");
        check(file_has_line(outer_csv, "k4751f0_hit") && file_has_line(outer_csv, "k474920_scan_ticks"),
              "outer CSV header (numeric columns)");
        check(file_has_line(sub_csv, "normalize_rewrites"), "sub CSV header");
    }

    /* 3. two-pass rebuild after length change */
    s36_config_test_reset();
    s36_config_start(1);
    s36_config_outer_begin(3u, 10u, 2000u, 43u);
    s36_config_cfg_enter();
    s36_config_4751f0_enter();
    s36_config_4751f0_node_compare();
    s36_config_4751f0_len_compare(12u, 20u);
    s36_config_4751f0_branch(S36_4751F0_REBUILD_LEN);
    s36_config_4751f0_path_zero(0x104u);
    s36_config_4751f0_path_zero(0x104u);
    s36_config_4751f0_path_copy(11u);
    s36_config_4751f0_src_len(20u);
    s36_config_4751f0_alloc_size(0x80u);
    s36_config_4751f0_zero_size(0x80u);
    s36_config_4751f0_norm_start(0x2000u);
    s36_config_4751f0_rewrite();
    s36_config_4751f0_rewrite();
    s36_config_4751f0_norm_end(0x2014u);
    s36_config_4751f0_pass2_start(0x2000u);
    s36_config_4751f0_line_scan_begin(0x2001u);
    s36_config_4751f0_line_scan_end(1, 0x2004u);
    s36_config_4751f0_range_fill(2u);
    s36_config_4751f0_line_scan_begin(0x2006u);
    s36_config_4751f0_line_scan_end(0, 0x2007u);
    s36_config_4751f0_pass2_end(0x2014u);
    s36_config_4751f0_leave(1u);
    s36_config_cfg_leave();
    s36_config_outer_end();
    s36_config_finish();
    {
        S36Outer *o = &s36_outer[0];
        S364751F0Rec *r = &s36_51rec[0];
        check(o->k51f0_branch[S36_4751F0_REBUILD_LEN] == 1u, "rebuild branch");
        check(r->buffer_size == 0x80u && r->alloc_bytes == 0x80u && r->zero_bytes == 0x80u,
              "real buffer size and zero amount");
        check(r->path_zero_bytes == 0x208u && r->path_copy_bytes == 11u, "path zero/copy actual bytes");
        check(r->first_scan_bytes == 20u && r->second_scan_bytes == 20u, "two-pass scan volume");
        check(r->normalize_rewrites == 2u && r->line_scan_calls == 2u &&
              r->line_scan_nonzero == 1u && r->line_scan_zero == 1u,
              "line scan boundaries 47541A/475423");
        check(r->range_fill_calls == 1u && r->range_fill_bytes == 2u,
              "range fill passed bytes");
    }

    /* 4. early exit and failure branch */
    s36_config_test_reset();
    s36_config_start(1);
    s36_config_outer_begin(3u, 11u, 3000u, 44u);
    s36_config_cfg_enter();
    s36_config_4751f0_enter();
    s36_config_4751f0_branch(S36_4751F0_FAIL);
    s36_config_4751f0_leave(0u);
    s36_config_cfg_leave();
    s36_config_outer_end();
    s36_config_finish();
    check(s36_outer[0].k51f0_branch[S36_4751F0_FAIL] == 1u &&
          s36_51rec[0].result == 0u, "failed/early exit");

    /* 5. nested config + subcall boundary adoption (no double count) + native leaf */
    s36_config_test_reset();
    s36_config_start(1);
    s36_config_outer_begin(3u, 12u, 4000u, 45u);
    s36_config_cfg_enter();
    s36_config_473990_boundary_enter(0x3000u);
    s36_config_473990_enter();
    s36_config_473990_branch(0);
    s36_config_473990_alloc_passed(0x9F40u);
    s36_config_473990_zero_passed(0x9F40u);
    s36_config_helper_zero_passed(0x9EC8u);
    s36_config_473990_leave(1u);
    s36_config_473990_boundary_leave(1, 0x5000u, 0x3000u);
    s36_config_474920_boundary_enter();
    s36_config_474920_enter();
    s36_config_474920_impl_enter();
    s36_config_474920_leave();
    s36_config_474920_boundary_leave(1, 1u);
    s36_config_4751f0_boundary_enter();
    s36_config_4751f0_enter();
    s36_config_4751f0_branch(S36_4751F0_NOTFOUND);
    s36_config_4751f0_leave(1u);
    s36_config_4751f0_boundary_leave(1, 1u);
    /* nested 0x473280: 02 keeps one outer pair, 03 tracks inner depth itself */
    s36_config_cfg_enter();
    s36_config_4751f0_enter();
    s36_config_4751f0_branch(S36_4751F0_HIT);
    s36_config_4751f0_leave(1u);
    s36_config_cfg_leave();
    s36_config_cfg_leave();
    s36_config_outer_end();
    s36_config_finish();
    {
        S36Outer *o = &s36_outer[0];
        check(o->cfg_calls == 2u && o->reentry_count == 1u, "nested config reentry recorded");
        check(o->k990_calls == 1u && o->k990_create == 1u && o->k990_alloc_bytes == 0x9F40u &&
              o->k990_zero_bytes == 0x9F40u && o->k990_helper_zero_bytes == 0x9EC8u,
              "473990 boundary adoption counts once");
        check(o->k920_calls == 1u && o->k920_impl_calls == 1u, "474920 boundary adoption once");
        check(o->k51f0_calls == 2u && o->k51f0_branch[S36_4751F0_HIT] == 1u &&
              o->k51f0_branch[S36_4751F0_NOTFOUND] == 1u,
              "4751f0 boundary adoption once per call");
    }
    /* native leaf path standalone: create and reuse, with pending adoption */
    s36_config_test_reset();
    s36_config_start(1);
    s36_config_outer_begin(3u, 13u, 5000u, 46u);
    s36_config_cfg_enter();
    s36_config_473990_native_result(0x3000u, 0x6000u);
    s36_config_473990_native_result(0x3000u, 0x3000u + 0x2C130u);
    s36_config_cfg_leave();
    s36_config_outer_end();
    s36_config_finish();
    check(s36_outer[0].k990_calls == 2u && s36_outer[0].k990_create == 1u &&
          s36_outer[0].k990_reuse == 1u && s36_outer[0].k990_nodes == 2u &&
          s36_outer[0].k990_alloc_bytes == 0x9F40u, "native leaf result branches");

    /* 6. 474920 mutually exclusive groups and exact byte arguments */
    s36_config_test_reset();
    s36_config_start(1);
    s36_config_outer_begin(3u, 14u, 6000u, 47u);
    s36_config_cfg_enter();
    s36_config_474920_enter();
    s36_config_474920_impl_enter();
    s36_config_474920_scan_call(1);
    s36_config_474920_scan_call(0);
    s36_config_474920_op_begin(S36_G_LOOKUP, 0u);
    s36_config_474920_op_end(S36_G_LOOKUP);
    s36_config_474920_op_begin(S36_G_COPY, 17u);
    s36_config_474920_op_end(S36_G_COPY);
    s36_config_474920_op_begin(S36_G_ZERO, 0x80u);
    s36_config_474920_op_end(S36_G_ZERO);
    s36_config_474920_op_begin(S36_G_ALLOC, 0x180u);
    s36_config_474920_op_end(S36_G_ALLOC);
    s36_config_474920_list_begin();
    s36_config_474920_list_step();
    s36_config_474920_list_step();
    s36_config_474920_list_end();
    s36_config_474920_abnormal();
    s36_config_474920_leave();
    s36_config_cfg_leave();
    s36_config_outer_end();
    s36_config_finish();
    {
        S36Outer *o = &s36_outer[0];
        check(o->k920_calls == 1u && o->k920_impl_calls == 1u && o->k920_abnormal == 1u, "474920 counts");
        check(o->k920_scan_line_calls == 1u && o->k920_scan_dbs_calls == 1u, "scan helper calls");
        check(o->k920_lookup_calls == 1u && o->k920_copy_calls == 1u && o->k920_copy_bytes == 17u &&
              o->k920_zero_calls == 1u && o->k920_zero_bytes == 0x80u &&
              o->k920_alloc_calls == 1u && o->k920_alloc_bytes == 0x180u &&
              o->k920_list_calls == 1u && o->k920_list_steps == 2u,
              "474920 exact group counters/bytes");
        uint64_t other = o->k920_group_ticks[S36_G_LOOKUP] + o->k920_group_ticks[S36_G_COPY] +
                         o->k920_group_ticks[S36_G_ZERO] + o->k920_group_ticks[S36_G_ALLOC] +
                         o->k920_group_ticks[S36_G_LIST];
        check(other > 0u && o->k920_group_ticks[S36_G_SCAN] + other == o->k920_total_ticks,
              "474920 groups are mutually exclusive and sum to total");
    }

    /* 7. unknown branch and non-thread-3 ignore */
    s36_config_test_reset();
    s36_config_start(1);
    s36_config_outer_begin(3u, 15u, 7000u, 48u);
    s36_config_cfg_enter();
    s36_config_4751f0_enter();
    s36_config_4751f0_leave(1u);
    s36_config_4751f0_boundary_enter();
    s36_config_4751f0_boundary_leave(1, 1u);
    s36_config_cfg_leave();
    s36_config_outer_end();
    /* thread 4: all hooks ignored, arrays untouched */
    s36_test_tid = 4u;
    s36_config_outer_begin(4u, 99u, 8000u, 49u);
    s36_config_cfg_enter();
    s36_config_4751f0_enter();
    s36_config_4751f0_leave(1u);
    s36_config_474920_op_begin(S36_G_COPY, 99u);
    s36_config_474920_op_end(S36_G_COPY);
    s36_config_cfg_leave();
    s36_config_outer_end();
    s36_test_tid = 3u;
    s36_config_finish();
    check(s36_outer_count == 1u && s36_outer[0].k51f0_branch[S36_4751F0_UNKNOWN] == 2u &&
          s36_outer[0].k51f0_unknown_exits == 2u, "unknown branch handling");
    check(s36_outer[0].k920_copy_calls == 0u, "non-tid3 hooks ignored");

    printf("S36_CONFIG_TEST PASS checks=%u outer=%u sub=%u\n",
           g_checks, s36_outer_count, s36_51rec_count);
    return 0;
}
