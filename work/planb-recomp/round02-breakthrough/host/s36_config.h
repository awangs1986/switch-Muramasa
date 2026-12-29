/* Stage 36 ticket 03: numeric, low-disturbance breakdown for the two long
 * configuration parse calls.  This header is documentation + prototypes for
 * the module compiled into b04_probe.c (host/s36_config.inc) and for the
 * external hook symbols that generated/startup_lifted.c may call when the
 * guarded Switch build enables the module.
 *
 * All hook functions are observation-only.  They never read Guest memory;
 * every value is a scalar already available in the original path (pointer,
 * loop bound, or the exact size argument passed to an existing call).
 * Clocks are read only at outer/function entry/exit and at existing coarse
 * call boundaries, never per byte.  Bytes are accumulated only when the
 * original call actually receives them.
 */
#ifndef B04_S36_CONFIG_H
#define B04_S36_CONFIG_H

#include <stdint.h>

#define S36_CONFIG_OUTER_CAP 128u
#define S36_CONFIG_4751F0_CAP 512u

enum {
    S36_G_SCAN = 0,
    S36_G_LOOKUP = 1,
    S36_G_COPY = 2,
    S36_G_ZERO = 3,
    S36_G_ALLOC = 4,
    S36_G_LIST = 5,
    S36_G_N
};

enum {
    S36_4751F0_UNKNOWN = 0,
    S36_4751F0_HIT = 1,
    S36_4751F0_NOTFOUND = 2,
    S36_4751F0_REBUILD_LEN = 3,
    S36_4751F0_FAIL = 4
};

enum {
    S36_ABN_NATIVE_ABORT = 1u,
    S36_ABN_UNBALANCED_CFG = 2u,
    S36_ABN_UNBALANCED_473990 = 4u,
    S36_ABN_UNBALANCED_474920 = 8u,
    S36_ABN_UNBALANCED_4751F0 = 16u,
    S36_ABN_FINISH_ACTIVE = 32u,
    S36_ABN_NESTED_OP = 64u,
    S36_ABN_BOUNDARY_MISS = 128u
};

/* Lifecycle functions are static definitions in host/s36_config.inc (included
 * by b04_probe.c), called there as:
 *   static void s36_config_start(int enabled);
 *   static void s36_config_finish(void);
 *   static void s36_config_outer_begin(uint32_t tid, uint32_t gate_epoch,
 *                                      uint64_t gate_start, uint32_t outer_seq);
 *   static void s36_config_outer_end(void);
 * They are intentionally not declared here so generated/startup_lifted.c can
 * include this header under the Switch guard without unused-static warnings. */

#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
extern void s36_config_cfg_enter(void);
extern void s36_config_cfg_leave(void);
extern void s36_config_native_cfg_begin(uint32_t known_len);
extern void s36_config_native_cfg_abort(int mutated);

/* 0x473990 hooks (generated lifted body + native-leaf boundary fallback). */
extern void s36_config_473990_enter(void);
extern void s36_config_473990_leave(uint32_t ok);
extern void s36_config_473990_branch(int reuse);
extern void s36_config_473990_alloc_passed(uint64_t bytes);
extern void s36_config_473990_zero_passed(uint64_t bytes);
extern void s36_config_helper_zero_passed(uint64_t bytes);
extern void s36_config_473990_boundary_enter(uint32_t container);
extern void s36_config_473990_boundary_leave(int ok, uint32_t node, uint32_t container);
extern void s36_config_473990_native_result(uint32_t container, uint32_t node);

/* 0x474920 hooks (wrapper frame + mutually exclusive groups). */
extern void s36_config_474920_enter(void);
extern void s36_config_474920_leave(void);
extern void s36_config_474920_impl_enter(void);
extern void s36_config_474920_abnormal(void);
extern void s36_config_474920_op_begin(int group, uint64_t bytes);
extern void s36_config_474920_op_end(int group);
extern void s36_config_474920_scan_cursor(uint32_t va);
extern void s36_config_474920_scan_call(int is_line_scan);
extern void s36_config_474920_list_begin(void);
extern void s36_config_474920_list_step(void);
extern void s36_config_474920_list_end(void);
extern void s36_config_474920_boundary_enter(void);
extern void s36_config_474920_boundary_leave(int ok, uint32_t result);

/* 0x4751F0 hooks (real branches, counts and pointer-difference volumes). */
extern void s36_config_4751f0_enter(void);
extern void s36_config_4751f0_leave(uint32_t result);
extern void s36_config_4751f0_branch(int branch);
extern void s36_config_4751f0_len_compare(uint32_t node_len, uint32_t cur_len);
extern void s36_config_4751f0_node_compare(void);
extern void s36_config_4751f0_src_len(uint32_t len);
extern void s36_config_4751f0_alloc_size(uint64_t bytes);
extern void s36_config_4751f0_zero_size(uint64_t bytes);
extern void s36_config_4751f0_path_zero(uint64_t bytes);
extern void s36_config_4751f0_path_copy(uint64_t bytes);
extern void s36_config_4751f0_norm_start(uint32_t va);
extern void s36_config_4751f0_norm_end(uint32_t va);
extern void s36_config_4751f0_rewrite(void);
extern void s36_config_4751f0_pass2_start(uint32_t va);
extern void s36_config_4751f0_pass2_end(uint32_t va);
extern void s36_config_4751f0_line_scan_begin(uint32_t va);
extern void s36_config_4751f0_line_scan_end(int result, uint32_t new_va);
extern void s36_config_4751f0_range_fill(uint64_t bytes);
extern void s36_config_4751f0_boundary_enter(void);
extern void s36_config_4751f0_boundary_leave(int ok, uint32_t result);
#endif

#endif /* B04_S36_CONFIG_H */
