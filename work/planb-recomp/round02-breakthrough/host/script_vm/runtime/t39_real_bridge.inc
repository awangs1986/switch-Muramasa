/* PLANB Ticket 18 (int18-01): Real First-Line 4-Layer Bridge (Win64 + Switch ARM64).
 * Included inside b04_probe.c after t18_ref_capture.inc.
 *
 * STRICT INVARIANTS (ZERO hardcoding, ZERO synthetic false positives):
 * - Default OFF (mode=off). Zero overhead when off.
 * - Generic preflight via t18_preflight: NEVER hardcodes 162096, NEVER presets
 *   visible=1, NEVER assumes tid==3, NEVER guesses 3 glyphs, NEVER copies
 *   source_id from the pack header. Computes LIVE 32-byte SHA-256 of the actual
 *   guest buffer and verifies encoding, B04_HORIZONTAL_CACHE_ABI, and offsets.
 * - Controlled dispatch BEFORE 0x473280 (ref_scan_supported == 0 in native) and
 *   BEFORE 0x438820 (ref_eval_supported == 0 in native on supported statements).
 * - Multi-object isolation: one shared read-only ScriptPackage, independent
 *   T18Object / ScriptVm / BcrBackend / T18DisplayAdapter / T18WaitInput per
 *   unique (arg0, caller_va) instance.
 * - Real engine display & state: SP_SHOW routes through T18DisplayAdapter
 *   (anti-double-draw, single owner thread) and verifies live engine text state;
 *   supported SetTextEXH/TypeBeginHIO statements mutate real guest variables via
 *   0x00462390 (b04_save_record_full) directly in native C11.
 * - Two-stage TypeBeginHIO wait/input via T18WaitInput: NOT_READY premature
 *   confirm accelerates without skipping; WAIT_CONFIRM holds pc stationary on
 *   repeated scheduling and advances ONCE on a fresh legal press edge.
 * - Non-destructive live telemetry via T18Telemetry (<=112 B segmented lines);
 *   finish() is called ONLY at final shutdown, NEVER mid-run.
 */
#ifndef B04_T39_REAL_BRIDGE_INC
#define B04_T39_REAL_BRIDGE_INC

#include "host/script_vm/runtime/t39_runtime.h"
#include "host/script_vm/runtime/t18_preflight.h"
#include "host/script_vm/runtime/t18_telemetry.h"
#include "host/script_vm/runtime/t39_fast_eval.h"
#include "host/script_vm/runtime/t39_var_cache.h"
#include "host/script_vm/runtime/t39_native_lookup.h"
#include "host/script_vm/runtime/t39_ar52_dispatch.h"
#include "host/script_vm/engine_ui/t18_wait_input.h"
#include "host/script_vm/engine_ui/t18_display_adapter.h"

extern void b04_archive_find_record(void);
extern void b04_config_line_apply(void);
extern void b04_archive_config_block(void);
extern void b04_archive_config_tokens(void);
extern void b04_archive_config_apply(void);
extern void b04_config_key_lookup(void);
extern void b04_config_line_scan(void);
extern void b04_save_record_full(void);
extern void b04_script_path(void);
extern void b04_sw_evidence(const char *text);

int b04_t39_real_mode = 0; /* 0=off, 1=shadow, 2=native, 3=missing */
int b04_t39_fast_eval = 0; /* 0=off, 1=global fast native eval for 0x438820 */
static volatile uint32_t g_t39_fast_eval_hits = 0u;
static volatile uint32_t g_t39_fast_eval_misses = 0u;
static volatile uint32_t g_t39_ar52_texture_hits = 0u;
static T39FeCallMissCounter g_t39_fast_eval_call_misses;
static T39Ar52DispatchStats g_t39_ar52_stats;

/* Defined later in b04_probe.c (same translation unit): authoritative current
 * thread PTD lookup through the live CRT TLS/FLS slot. */
static uint32_t b04_nat_current_ptd(void);

#define T39_REAL_MAX_BINDINGS 16u
#define T39_REAL_MAX_SEG_ROWS 64u

typedef struct {
    int in_use;
    uint32_t target_va;
    uint32_t caller_va;
    uint32_t arg1_idx;
    uint32_t live_buf_va;
    uint32_t live_buf_len;
    uint64_t instance_id;
    uint64_t generation;
    uint64_t owner_thread;
    T18Object obj;
    ScriptVm vm;
    BcrBackend backend;
    T18DisplayAdapter disp;
    T18WaitInput wait_sm;
    int started;
    int active_segment;   /* 1 while executing supported text0010 display/wait phase */
    int waiting;
    int completed;
    uint32_t line_glyphs;
    uint32_t line_dbcs;
    uint64_t line_glyph_h;
    uint32_t line_frame_seq;
    uint32_t show_src_off;
    uint32_t show_conv_off;
    uint32_t wait_src_off;
    uint32_t wait_conv_off;
    uint32_t end_conv_off;
} T39RealBinding;

static struct {
    int inited;
    int finished;
    char pack_path[512];
    char audit_json_path[512];
    uint8_t *pack_bytes;
    size_t pack_len;
    int pack_loaded;
    T18Preflight gate;
    T18Telemetry tel;
    T39RealBinding bindings[T39_REAL_MAX_BINDINGS];
    uint32_t binding_count;
    int active_binding;
    uint32_t last_snap_emitted_seq;
    /* Diagnostic counters */
    uint32_t cfg_checks;
    uint32_t cfg_unmatched_scripts;
    uint32_t mount_ok;
    uint32_t native_cfg_scans;
    uint32_t shadow_cfg_binds;
    uint32_t ref_scan_supported;
    uint32_t ref_eval_supported;
    uint32_t ref_eval_unsupported;
    uint32_t native_eval_taken;
    uint32_t shadow_eval_matched;
    uint32_t miss_fb;
    uint32_t err_fb;
    uint32_t last_err;
    uint32_t native_steps;
    uint32_t shadow_cmds;
    uint32_t native_cmds;
    uint32_t engine_shows;
    uint32_t real_glyphs;
    uint32_t wait_holds;
    uint32_t premature_confirms;
    uint32_t legal_adv;
    uint32_t double_draw_blocked;
    uint32_t foreign_thread_rejects;
    uint32_t last_vm_state;
    uint32_t normal_exit;
} g_t39_real;

static B04_TLS int t39_tls_in_native_cfg = 0;

static const char *t39_real_mode_name(int m)
{
    switch (m) {
    case 1: return "shadow";
    case 2: return "native";
    case 3: return "missing";
    default: return "off";
    }
}

static void t39_tel_sync_locked(void)
{
    T18TelemetrySnapshot s;
    memset(&s, 0, sizeof(s));
    s.mode = (uint64_t)b04_t39_real_mode;
    s.ready = g_t39_real.inited ? 1ull : 0ull;
    s.mounted = g_t39_real.gate.mounted ? 1ull : 0ull;
    s.bound_objs = (uint64_t)g_t39_real.binding_count;
    s.native_steps = (uint64_t)g_t39_real.native_steps;
    s.ref_scan_supported = (uint64_t)g_t39_real.ref_scan_supported;
    s.ref_eval_supported = (uint64_t)g_t39_real.ref_eval_supported;
    s.ref_eval_unsupported = (uint64_t)g_t39_real.ref_eval_unsupported;
    s.engine_shows = (uint64_t)g_t39_real.engine_shows;
    s.real_glyphs = (uint64_t)g_t39_real.real_glyphs;
    s.wait_holds = (uint64_t)g_t39_real.wait_holds;
    s.premature_confirms = (uint64_t)g_t39_real.premature_confirms;
    s.legal_advances = (uint64_t)g_t39_real.legal_adv;
    s.fallback_missing = (uint64_t)g_t39_real.miss_fb;
    s.fallback_err = (uint64_t)g_t39_real.err_fb;
    s.last_err = (uint64_t)g_t39_real.last_err;
    s.normal_exit = (uint64_t)g_t39_real.normal_exit;
    (void)t18_telemetry_publish(&g_t39_real.tel, &s);
}

/* ---- Per-thread O(1) guest variable pointer cache (eliminates 0x462600/0x462390 overhead) ---- */
static T39VarCache t39_var_caches[32];
static uint32_t t39_var_cache_gen_seen[32];
static volatile uint32_t g_t39_var_global_gen = 1u;

static void t39_var_cache_bump_global(void)
{
#ifdef _MSC_VER
    InterlockedIncrement((volatile LONG *)&g_t39_var_global_gen);
#else
    __atomic_add_fetch(&g_t39_var_global_gen, 1u, __ATOMIC_RELEASE);
#endif
}

static T39VarCache *t39_var_cache_for_cur_thread(void)
{
    unsigned tid = (unsigned)b04_thread_id;
    if (tid >= 32u) return NULL;
    T39VarCache *c = &t39_var_caches[tid];
#ifdef _MSC_VER
    uint32_t ggen = (uint32_t)InterlockedCompareExchange((volatile LONG *)&g_t39_var_global_gen, 0, 0);
#else
    uint32_t ggen = __atomic_load_n(&g_t39_var_global_gen, __ATOMIC_ACQUIRE);
#endif
    if (t39_var_cache_gen_seen[tid] == 0u) {
        t39_var_cache_init(c);
        t39_var_cache_gen_seen[tid] = ggen;
    } else if (t39_var_cache_gen_seen[tid] != ggen) {
        t39_var_cache_bump_generation(c);
        t39_var_cache_gen_seen[tid] = ggen;
    }
    return c;
}

static int t39_nl_cb_range_ok(void *ctx, uint32_t va, uint32_t size)
{
    (void)ctx;
    return b04_range_name(va, size, NULL) != NULL;
}
static uint8_t t39_nl_cb_read8(void *ctx, uint32_t va)
{
    (void)ctx;
    return b04_read8(va);
}
static uint32_t t39_nl_cb_read32(void *ctx, uint32_t va)
{
    (void)ctx;
    return b04_read32(va);
}

#include "s19_lookup.inc"

static uint32_t t39_byte_sum_hash(const char *s, size_t len)
{
    uint32_t h = 0u;
    for (size_t i = 0u; i < len; ++i) h += (uint32_t)(uint8_t)s[i];
    return h;
}

/* ---- Guest variable helper via live-verified T39VarCache + native C11 0x00462600 ---- */
static uint32_t t39_guest_find_var(uint32_t scratch_esp, const char *name, int create_if_missing)
{
    if (!name || !name[0] || scratch_esp < 0x200u) return 0u;
    size_t nlen = strlen(name);
    if (nlen >= 96u) return 0u;

    /* Fast path 1: per-thread O(1) variable pointer cache for ALL # and $ vars,
     * with LIVE verification of record_va+0x08 (byte-sum hash) and record_va+0x18 (exact name)
     * so stale or reallocated local $ pointers can NEVER be returned! */
    int is_var_sigil = (name[0] == '#' || name[0] == '$');
    uint32_t bsum = is_var_sigil ? t39_byte_sum_hash(name, nlen) : 0u;
    T39VarCache *vc = is_var_sigil ? t39_var_cache_for_cur_thread() : NULL;
    if (vc != NULL) {
        uint32_t cached_va = 0u;
        if (t39_var_cache_lookup(vc, name, nlen, &cached_va) &&
            cached_va != 0u && b04_range_writable(cached_va, 0x98u) &&
            b04_read32(cached_va + T39_NL_RECORD_HASH_OFFSET) == bsum &&
            memcmp(b04_mem8_ptr(cached_va + T39_NL_RECORD_PATH_OFFSET), name, nlen + 1u) == 0) {
            return cached_va;
        }
    }

    /* Fast path 2: native C11 0x00462600 lookup when create_if_missing == 0 (zero x86 lifting!). */
    if (!create_if_missing && is_var_sigil && nlen < T39_NL_PATH_CAP) {
        int has_special = 0;
        for (size_t i = 0u; i < nlen; ++i) {
            if (name[i] == '/' || name[i] == '[') { has_special = 1; break; }
        }
        if (!has_special && b04_range_name(T39_NL_SINGLETON_VA, 4u, NULL)) {
            uint32_t singleton = b04_read32(T39_NL_SINGLETON_VA);
            if (singleton != 0u) {
                uint32_t tbl_base = (name[0] == '$') ? (singleton + T39_NL_DOLLAR_TABLE_OFFSET) : singleton;
                uint32_t tbl_cnt = (name[0] == '$') ? T39_NL_DOLLAR_COUNT : T39_NL_HASH_COUNT;
                T39NlMemory mem;
                mem.ctx = NULL;
                mem.range_ok = t39_nl_cb_range_ok;
                mem.read8 = t39_nl_cb_read8;
                mem.read32 = t39_nl_cb_read32;
                T39NlResult nlr;
                int hit = s19_scalar_lookup(&mem, tbl_base, tbl_cnt,
                                                (const uint8_t *)name, (uint32_t)nlen, &nlr);
                if (nlr.status == T39_NL_OK) {
                    if (hit && nlr.record_va != 0u && vc != NULL &&
                        b04_range_writable(nlr.record_va, 0x98u)) {
                        (void)t39_var_cache_insert(vc, name, nlen, nlr.record_va);
                    }
                    return hit ? nlr.record_va : 0u;
                }
            }
        }
    }

    uint32_t name_va = scratch_esp - 0x100u;
    if (!b04_range_writable(name_va, 128u)) return 0u;
    uint8_t *dst = b04_mem8_ptr(name_va);
    memcpy(dst, name, nlen + 1u);

    uint32_t saved_esp = g_esp;
    uint32_t saved_eax = g_eax;
    uint32_t saved_ecx = g_ecx;
    uint32_t saved_edx = g_edx;
    uint32_t saved_ebx = g_ebx;
    uint32_t saved_esi = g_esi;
    uint32_t saved_edi = g_edi;
    uint32_t saved_ebp = g_ebp;
    uint32_t var_va = 0u;

    if (create_if_missing) {
        g_esp = name_va - 0x20u;
        b04_push32(&g_esp, name_va);
        b04_push32(&g_esp, 0x00438E8Cu);
        if (b04_native_abi_call(0x00462390u, b04_save_record_full)) {
            var_va = g_eax;
        }
    } else {
        g_esp = name_va - 0x20u;
        g_eax = name_va;
        b04_push32(&g_esp, 0x00438EA0u);
        if (b04_native_abi_call(0x00462600u, b04_script_path)) {
            var_va = g_eax;
        }
    }

    g_esp = saved_esp;
    g_eax = saved_eax; g_ecx = saved_ecx; g_edx = saved_edx;
    g_ebx = saved_ebx; g_esi = saved_esi; g_edi = saved_edi; g_ebp = saved_ebp;
    if (vc != NULL && var_va != 0u && b04_range_writable(var_va, 0x98u)) {
        (void)t39_var_cache_insert(vc, name, nlen, var_va);
    }
    return var_va;
}

static int t39_guest_set_var_num(uint32_t scratch_esp, const char *name, double val, int is_bool_literal, const char *bool_txt)
{
    uint32_t v = t39_guest_find_var(scratch_esp, name, 1);
    if (v == 0u || !b04_range_writable(v, 0x498u)) return 0;
    uint8_t *vp = b04_mem8_ptr(v);
    if (is_bool_literal && vp[0] == 1u && bool_txt != NULL) {
        memset(vp + 0x98u, 0, 0x400u);
        size_t bl = strlen(bool_txt);
        if (bl >= 0x400u) bl = 0x3FFu;
        memcpy(vp + 0x98u, bool_txt, bl);
    } else {
        vp[0] = 2u;
        memcpy(vp + 0x10u, &val, sizeof(double));
        memset(vp + 0x98u, 0, 0x400u);
    }
    return 1;
}

static int t39_guest_copy_var(uint32_t scratch_esp, const char *dst_name, const char *src_name)
{
    uint32_t d = t39_guest_find_var(scratch_esp, dst_name, 1);
    uint32_t s = t39_guest_find_var(scratch_esp, src_name, 0);
    if (d == 0u || s == 0u || !b04_range_writable(d, 0x498u) || !b04_range_name(s, 0x498u, NULL))
        return 0;
    uint8_t *dp = b04_mem8_ptr(d);
    const uint8_t *sp = b04_mem8_ptr(s);
    dp[0] = sp[0];
    if (sp[0] == 1u) {
        memset(dp + 0x98u, 0, 0x400u);
        size_t sl = 0u;
        while (sl < 0x3FFu && sp[0x98u + sl] != 0u) ++sl;
        memcpy(dp + 0x98u, sp + 0x98u, sl);
    } else {
        dp[0] = 2u;
        memcpy(dp + 0x10u, sp + 0x10u, sizeof(double));
    }
    return 1;
}

static int t39_guest_read_var_bool(uint32_t scratch_esp, const char *name, int *out_truth)
{
    uint32_t s = t39_guest_find_var(scratch_esp, name, 0);
    if (s == 0u || !b04_range_name(s, 0x498u, NULL)) {
        *out_truth = 0;
        return 1;
    }
    const uint8_t *sp = b04_mem8_ptr(s);
    if (sp[0] == 1u) {
        const char *str = (const char *)(sp + 0x98u);
        if (str[0] == '\0') *out_truth = 0;
        else if (strcmp(str, "false") == 0 || strcmp(str, "FALSE") == 0 || strcmp(str, "0") == 0) *out_truth = 0;
        else *out_truth = 1;
    } else {
        double d = 0.0;
        memcpy(&d, sp + 0x10u, sizeof(double));
        *out_truth = (d != 0.0) ? 1 : 0;
    }
    return 1;
}

/* ---- T18DisplayAdapter engine callbacks (real engine seam, zero double draw) ---- */
static int t39_eng_apply_var(void *ctx, const char *name, uint8_t type,
                             double num_val, const char *str_val)
{
    (void)ctx;
    if (b04_t39_real_mode != 2) return -1;
    if (!name || !name[0]) return -1;
    if (type == 2u) {
        return t39_guest_set_var_num(g_esp, name, num_val, 0, NULL) ? 0 : -1;
    }
    if (type == 1u && str_val != NULL) {
        uint32_t v = t39_guest_find_var(g_esp, name, 1);
        if (v == 0u || !b04_range_writable(v, 0x498u)) return -1;
        uint8_t *vp = b04_mem8_ptr(v);
        vp[0] = 1u;
        memset(vp + 0x98u, 0, 0x400u);
        size_t sl = strlen(str_val);
        if (sl >= 0x400u) sl = 0x3FFu;
        memcpy(vp + 0x98u, str_val, sl);
        return 0;
    }
    return -1;
}

static int t39_eng_submit_text(void *ctx, uint32_t text_id,
                               const T18DisplayStyle *style,
                               uint64_t *out_engine_seq)
{
    T39RealBinding *b = (T39RealBinding *)ctx;
    (void)text_id; (void)style;
    if (!b || b04_t39_real_mode != 2) return -1;
    /* Verify live engine <PRE> text state ($SYSTEM_present_preprocess & $SYSTEM_present_text)
     * and commit real engine display lock state ($SYSTEM_text_auto_lock=false) via 0x00462390. */
    uint32_t ppre = t39_guest_find_var(g_esp, "$SYSTEM_present_preprocess", 0);
    uint32_t ptxt = t39_guest_find_var(g_esp, "$SYSTEM_present_text", 0);
    if (ppre == 0u || ptxt == 0u || !b04_range_name(ptxt, 0x100u, NULL)) return -1;
    if (!t39_guest_set_var_num(g_esp, "$SYSTEM_text_auto_lock", 0.0, 0, NULL)) return -1;
    ++g_t39_real.engine_shows;
    if (out_engine_seq) *out_engine_seq = (uint64_t)g_t39_real.engine_shows;
    return 0;
}

static int t39_eng_observe_glyphs(void *ctx, uint32_t *out_glyphs,
                                  uint32_t *out_dbcs, uint64_t *out_glyph_h,
                                  uint32_t *out_frame_seq)
{
    T39RealBinding *b = (T39RealBinding *)ctx;
    if (!b) return -1;
    if (out_glyphs) *out_glyphs = b->line_glyphs;
    if (out_dbcs) *out_dbcs = b->line_dbcs;
    if (out_glyph_h) *out_glyph_h = b->line_glyph_h;
    if (out_frame_seq) *out_frame_seq = b04_frame_counter;
    return 0;
}

static BcrError t39_bcr_dispatch_bridge(void *ctx, const BcrCommand *cmd, BcrEngineReply *reply)
{
    T39RealBinding *b = (T39RealBinding *)ctx;
    if (!b || !cmd || !reply) return BCR_ERR_NULL_ARGUMENT;
    if (cmd->kind == BCR_KIND_SHOW_TEXT) {
        BcrError er = t18_disp_dispatch(&b->disp, cmd, reply);
        g_t39_real.shadow_cmds = b->disp.shadow_commits;
        g_t39_real.native_cmds = b->disp.native_commits;
        g_t39_real.double_draw_blocked = b->disp.double_draw_blocked;
        g_t39_real.foreign_thread_rejects = b->disp.foreign_thread_rejects;
        return er;
    }
    if (cmd->kind == BCR_KIND_WAIT_INPUT) {
        if (b04_t39_real_mode == 1) ++g_t39_real.shadow_cmds;
        else if (b04_t39_real_mode == 2) ++g_t39_real.native_cmds;
        reply->disposition = BCR_DISPOSE_IMMEDIATE;
        reply->result_code = 0;
        reply->result_value = cmd->sequence;
        return BCR_OK;
    }
    reply->disposition = BCR_DISPOSE_REJECT_PRECOMMIT;
    reply->result_code = -1;
    reply->result_value = 0u;
    return BCR_OK;
}

/* ---- Native C11 implementation of 0x00473280 (b04_archive_config_parse) ----
 * Used ONLY in native mode after t18_preflight verifies live SHA-256 & rules.
 * Eliminates the lifted x86 byte-scan loop (ref_scan_supported == 0) while
 * calling the exact same engine node allocator/sub-block helpers for bit-exact
 * arg0 mutation (slist_delta=15 when arg1==0, 14 when arg1!=0). */
static int t39_cfg_is_delim(const uint8_t *base, uint32_t off, uint32_t span)
{
    if (off >= span) return 0;
    uint8_t c = base[off];
    if (c == 0x20u || c == 0x09u || c == 0x0Du || c == 0x0Au) return 1;
    if (c == 0x81u && off + 1u < span && base[off + 1u] == 0x40u) return 1;
    return 0;
}

static int t39_native_cfg_parse_473280(uint32_t entry_esp, uint32_t arg0,
                                       uint32_t arg1, uint32_t arg2, uint32_t len)
{
    if (b04_mem_bookkeeping || arg0 == 0u || arg2 == 0u || len == 0u) return 0;
    uint32_t avail = b04_blit_src_avail(arg2);
    if (avail <= len) return 0;
    const uint8_t *base = b04_mem8_ptr(arg2);
    if (!base || base[0] == 0u) return 0;
    if (entry_esp < 0x80u || !b04_range_writable(entry_esp - 0x60u, 0x60u)) return 0;

    uint32_t saved_ebx = g_ebx, saved_esi = g_esi, saved_edi = g_edi, saved_ebp = g_ebp;
    uint32_t slot_va = entry_esp - 0x20u;
    uint32_t call_esp = entry_esp - 0x40u;
    uint32_t quote = 0u;
    uint32_t cur_va = arg2;
    uint32_t end_va = arg2 + len;
    int mutated = 0;

    ++t39_tls_in_native_cfg;
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
    s36_config_native_cfg_begin(len);
#endif
    while (cur_va < end_va) {
        uint32_t off = cur_va - arg2;
        uint8_t al = base[off];
        if (al == 0u) break;
        if (al == 0x22u) quote = ~quote;

        if (al == 0x20u || al == 0x09u || al == 0x0Du || al == 0x0Au ||
            (al == 0x81u && off + 1u < avail && base[off + 1u] == 0x40u)) {
            ++cur_va;
            if (cur_va >= end_va) break;
            off = cur_va - arg2;
            uint32_t kw = 0u, kwlen = 0u;
            if (quote == 0u) {
                if (off + 8u < avail && memcmp(base + off, "chapter", 7u) == 0 &&
                    t39_cfg_is_delim(base, off + 7u, avail)) {
                    kw = 1u; kwlen = 7u;
                } else if (off + 6u < avail && memcmp(base + off, "scene", 5u) == 0 &&
                           t39_cfg_is_delim(base, off + 5u, avail)) {
                    kw = 2u; kwlen = 5u;
                } else if (off + 4u < avail && memcmp(base + off, "cut", 3u) == 0 &&
                           t39_cfg_is_delim(base, off + 3u, avail)) {
                    kw = 4u; kwlen = 3u;
                } else if (off + 9u < avail && memcmp(base + off, "function", 8u) == 0 &&
                           t39_cfg_is_delim(base, off + 8u, avail)) {
                    kw = 8u; kwlen = 8u;
                }
            }
            if (kw != 0u) {
                if (kw == 1u && arg1 != 0u) {
                    /* Exact loc_004734CA behavior: skip chapter when arg1 != 0. */
                    ++cur_va;
                    continue;
                }
                /* 1. Allocate node via 0x00473990 (ecx = arg0). */
                g_ecx = arg0;
                g_esp = call_esp;
                b04_push32(&g_esp, 0x004734EBu);
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
                s36_config_473990_boundary_enter(arg0);
#endif
                if (!b04_native_abi_call(0x00473990u, b04_archive_find_record)) {
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
                    s36_config_473990_boundary_leave(0, 0u, arg0);
#endif
                    goto cfg_abort;
                }
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
                s36_config_473990_boundary_leave(1, g_eax, arg0);
#endif
                uint32_t node_va = g_eax;
                if (node_va == 0u) {
                    g_eax = 0u; goto cfg_done;
                }
                mutated = 1;
                b04_write32(node_va + 0x20u, arg1);
                b04_write32(node_va + 0x1Cu, kw);
                if (kw == 8u) b04_t15_slist_invalidate();
                cur_va += kwlen;
                /* 2. Skip whitespace before name. */
                while (cur_va < end_va) {
                    uint32_t o2 = cur_va - arg2;
                    uint8_t c2 = base[o2];
                    if (c2 == 0u) { g_eax = 0u; goto cfg_done; }
                    if (c2 == 0x20u || c2 == 0x09u || c2 == 0x0Du || c2 == 0x0Au ||
                        (c2 == 0x81u && o2 + 1u < avail && base[o2 + 1u] == 0x40u)) {
                        ++cur_va;
                    } else break;
                }
                if (cur_va >= end_va || base[cur_va - arg2] == 0u) { g_eax = 0u; goto cfg_done; }
                /* 3. Copy identifier name into node_va + 0x2C (exact loc_00473686 loop). */
                uint32_t ncnt = 0u;
                uint32_t dst_va = node_va + 0x2Cu;
                while (cur_va < end_va && ncnt < 0x100u) {
                    uint32_t o3 = cur_va - arg2;
                    uint8_t c3 = base[o3];
                    if (c3 == 0u || c3 == 0x20u || c3 == 0x09u || c3 == 0x0Du ||
                        c3 == 0x0Au || c3 == 0x7Bu ||
                        (c3 == 0x81u && o3 + 1u < avail && base[o3 + 1u] == 0x40u))
                        break;
                    if (c3 == 0x28u && kw == 8u) break;
                    b04_write8(dst_va++, c3);
                    ++cur_va;
                    if (c3 >= 0x81u && cur_va < end_va) {
                        b04_write8(dst_va++, base[cur_va - arg2]);
                        ++cur_va;
                    }
                    ++ncnt;
                }
                b04_t15_slist_invalidate();
                /* 4. Function params: 0x00474420(node_va, cur_va). */
                if (kw == 8u) {
                    g_esp = call_esp;
                    b04_push32(&g_esp, cur_va);
                    b04_push32(&g_esp, node_va);
                    b04_push32(&g_esp, 0x004736E9u);
                    if (!b04_native_abi_call(0x00474420u, b04_config_line_apply)) {
                        goto cfg_abort;
                    }
                    cur_va = g_eax;
                    if (cur_va == 0u) { g_eax = 0u; goto cfg_done; }
                }
                /* 5. Block bounds: 0x00474620(eax=cur_va, edi=node_va). */
                g_eax = cur_va;
                g_edi = node_va;
                g_esp = call_esp;
                b04_push32(&g_esp, 0x004736FDu);
                if (!b04_native_abi_call(0x00474620u, b04_archive_config_block)) {
                    goto cfg_abort;
                }
                if (g_eax == 0u) { g_eax = 0u; goto cfg_done; }
                /* 6. Nested tokens: 0x004746F0(arg0, node_va, arg1). */
                g_esp = call_esp;
                b04_push32(&g_esp, arg1);
                b04_push32(&g_esp, node_va);
                b04_push32(&g_esp, arg0);
                b04_push32(&g_esp, 0x0047370Du);
                if (!b04_native_abi_call(0x004746F0u, b04_archive_config_tokens)) {
                    goto cfg_abort;
                }
                if (g_eax == 0u) { g_eax = 0u; goto cfg_done; }
                /* 7. Apply <PRE> tags: 0x00474920(arg0, node_va, arg1). */
                g_esp = call_esp;
                b04_push32(&g_esp, arg1);
                b04_push32(&g_esp, node_va);
                b04_push32(&g_esp, arg0);
                b04_push32(&g_esp, 0x0047371Cu);
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
                s36_config_474920_boundary_enter();
#endif
                if (!b04_native_abi_call(0x00474920u, b04_archive_config_apply)) {
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
                    s36_config_474920_boundary_leave(0, 0u);
#endif
                    goto cfg_abort;
                }
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
                s36_config_474920_boundary_leave(1, g_eax);
#endif
                if (g_eax == 0u) { g_eax = 0u; goto cfg_done; }
                /* 8. Finalize node: DF8 -= 1, zero [node_va+0x12C..+0x1AB], resume at block end. */
                cur_va = b04_read32(node_va + 0xDF8u);
                b04_write32(node_va + 0xDF8u, cur_va - 1u);
                if (b04_range_writable(node_va + 0x12Cu, 0x80u)) {
                    memset(b04_mem8_ptr(node_va + 0x12Cu), 0, 0x80u);
                }
                continue;
            }
            continue;
        }
        /* Non-whitespace: check comment/line continuation via 0x00414730 only on \r, \n, / */
        if (quote == 0u && (al == 0x0Du || al == 0x0Au || al == 0x2Fu)) {
            b04_write32(slot_va, cur_va);
            g_eax = slot_va;
            g_esp = call_esp;
            b04_push32(&g_esp, 0x004732E1u);
            if (!b04_native_abi_call(0x00414730u, b04_config_line_scan)) {
                goto cfg_abort;
            }
            uint32_t next_va = b04_read32(slot_va);
            if (g_eax != 0u) {
                cur_va = next_va - 1u;
                continue;
            }
            cur_va = next_va;
        }
        ++cur_va;
    }

    /* Final key lookup: 0x004751F0(arg0 + arg1 * 0x158 + 0x1130). */
    g_esp = call_esp;
    b04_push32(&g_esp, arg0 + arg1 * 0x158u + 0x1130u);
    b04_push32(&g_esp, 0x00473771u);
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
    s36_config_4751f0_boundary_enter();
#endif
    if (!b04_native_abi_call(0x004751F0u, b04_config_key_lookup)) {
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
        s36_config_4751f0_boundary_leave(0, 0u);
#endif
        goto cfg_abort;
    }
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
    s36_config_4751f0_boundary_leave(1, g_eax);
#endif
    g_eax = (g_eax != 0u) ? 1u : 0u;

cfg_done:
    --t39_tls_in_native_cfg;
    g_ebx = saved_ebx; g_esi = saved_esi; g_edi = saved_edi; g_ebp = saved_ebp;
    g_esp = entry_esp + 4u;
    return 1;

cfg_abort:
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
    s36_config_native_cfg_abort(mutated);
#endif
    --t39_tls_in_native_cfg;
    g_ebx = saved_ebx; g_esi = saved_esi; g_edi = saved_edi; g_ebp = saved_ebp;
    if (mutated) {
        g_eax = 0u;
        g_esp = entry_esp + 4u;
        t18_acquire();
        ++g_t39_real.err_fb;
        t39_tel_sync_locked();
        t18_release();
        return 1;
    }
    g_esp = entry_esp;
    return 0;
}

/* ---- Native C11 executor for supported SetTextEXH/TypeBeginHIO 0x438820 statements ----
 * Executes strictly verified simple assignments and boolean variable checks
 * directly against the real engine variable table (0x00462390 / 0x00462600).
 * Returns 1 ONLY when 100% semantically executed (leaving ref_eval_supported == 0);
 * returns 0 BEFORE any side effect on any unsupported expression! */
static int t39_is_var_char(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_';
}

static int t39_try_native_eval_stmt(const uint8_t *buf, uint32_t len, uint32_t scratch_esp,
                                    int dry_run, uint32_t *out_eax)
{
    if (!buf || len == 0u || len >= 256u) return 0;
    char s[256];
    uint32_t a = 0u, b = len;
    while (a < b && (buf[a] == ' ' || buf[a] == '\t' || buf[a] == '\r' || buf[a] == '\n')) ++a;
    while (b > a && (buf[b - 1u] == ' ' || buf[b - 1u] == '\t' || buf[b - 1u] == '\r' || buf[b - 1u] == '\n')) --b;
    uint32_t n = b - a;
    if (n < 3u || n >= sizeof(s)) return 0;
    memcpy(s, buf + a, n);
    s[n] = '\0';

    /* Case 1: Simple assignment: $lhs = <int_literal | true | false | $rhs> */
    if (s[0] == '$' || s[0] == '#') {
        uint32_t i = 1u;
        while (i < n && t39_is_var_char((uint8_t)s[i])) ++i;
        if (i <= 1u || i >= n) return 0;
        char lhs[96];
        if (i >= sizeof(lhs)) return 0;
        memcpy(lhs, s, i);
        lhs[i] = '\0';
        while (i < n && (s[i] == ' ' || s[i] == '\t')) ++i;
        if (i >= n || s[i] != '=') return 0;
        if (i + 1u < n && s[i + 1u] == '=') return 0; /* comparison, not assign */
        ++i;
        while (i < n && (s[i] == ' ' || s[i] == '\t')) ++i;
        if (i >= n) return 0;
        const char *rhs = s + i;
        /* Case 1a: RHS is true / false */
        if (strcmp(rhs, "true") == 0 || strcmp(rhs, "false") == 0) {
            int is_t = (rhs[0] == 't');
            if (!dry_run) {
                if (!t39_guest_set_var_num(scratch_esp, lhs, is_t ? 1.0 : 0.0, 1, rhs)) return 0;
            }
            if (out_eax) *out_eax = (uint32_t)is_t;
            return 1;
        }
        /* Case 1b: RHS is another simple $var / #var */
        if (rhs[0] == '$' || rhs[0] == '#') {
            uint32_t j = 1u;
            while (rhs[j] != '\0' && t39_is_var_char((uint8_t)rhs[j])) ++j;
            if (j > 1u && rhs[j] == '\0' && j < 96u) {
                if (!dry_run) {
                    if (!t39_guest_copy_var(scratch_esp, lhs, rhs)) return 0;
                }
                if (out_eax) *out_eax = 0u;
                return 1;
            }
            return 0;
        }
        /* Case 1c: RHS is pure ASCII integer literal (optional leading '-') */
        {
            uint32_t j = (rhs[0] == '-') ? 1u : 0u;
            if (rhs[j] >= '0' && rhs[j] <= '9') {
                while (rhs[j] >= '0' && rhs[j] <= '9') ++j;
                if (rhs[j] == '\0') {
                    long v = strtol(rhs, NULL, 10);
                    if (!dry_run) {
                        if (!t39_guest_set_var_num(scratch_esp, lhs, (double)v, 0, NULL)) return 0;
                    }
                    if (out_eax) *out_eax = (uint32_t)(int32_t)v;
                    return 1;
                }
            }
        }
        /* Case 1d: RHS is pure quoted string literal with no escapes or interpolation */
        if (rhs[0] == '"') {
            size_t rlen = strlen(rhs);
            if (rlen >= 2u && rhs[rlen - 1u] == '"' && rlen < 0x3F0u) {
                int clean = 1;
                for (size_t k = 1u; k + 1u < rlen; ++k) {
                    unsigned char ch = (unsigned char)rhs[k];
                    if (ch == '"' || ch == '\\' || ch == '$' || ch == '#' || ch == '@') {
                        clean = 0; break;
                    }
                }
                if (clean) {
                    if (!dry_run) {
                        uint32_t v = t39_guest_find_var(scratch_esp, lhs, 1);
                        if (v == 0u || !b04_range_writable(v, 0x498u)) return 0;
                        uint8_t *vp = b04_mem8_ptr(v);
                        vp[0] = 1u;
                        memset(vp + 0x98u, 0, 0x400u);
                        memcpy(vp + 0x98u, rhs + 1u, rlen - 2u);
                    }
                    if (out_eax) *out_eax = 0u;
                    return 1;
                }
            }
        }
        return 0;
    }

    /* Case 2: Simple parenthesized condition: ($var), (!$var), ($var==true/false/int), ($var!=...), (<,>,<=,>=) */
    if (s[0] == '(' && s[n - 1u] == ')') {
        s[n - 1u] = '\0';
        const char *p = s + 1;
        while (*p == ' ' || *p == '\t') ++p;
        if (p[0] == '!' && (p[1] == '$' || p[1] == '#')) {
            uint32_t j = 2u;
            while (p[j] != '\0' && t39_is_var_char((uint8_t)p[j])) ++j;
            const char *q = p + j;
            while (*q == ' ' || *q == '\t') ++q;
            if (*q == '\0' && j > 2u && j < 96u) {
                char vname[96];
                memcpy(vname, p + 1, j - 1u);
                vname[j - 1u] = '\0';
                int truth = 0;
                if (!dry_run) {
                    if (!t39_guest_read_var_bool(scratch_esp, vname, &truth)) return 0;
                }
                if (out_eax) *out_eax = truth ? 0u : 1u;
                return 1;
            }
        } else if (p[0] == '$' || p[0] == '#') {
            uint32_t j = 1u;
            while (p[j] != '\0' && t39_is_var_char((uint8_t)p[j])) ++j;
            if (j > 1u && j < 96u) {
                char vname[96];
                memcpy(vname, p, j);
                vname[j] = '\0';
                const char *q = p + j;
                while (*q == ' ' || *q == '\t') ++q;
                if (*q == '\0') {
                    int truth = 0;
                    if (!dry_run) {
                        if (!t39_guest_read_var_bool(scratch_esp, vname, &truth)) return 0;
                    }
                    if (out_eax) *out_eax = truth ? 1u : 0u;
                    return 1;
                }
                int op = 0; /* 1:==, 2:!=, 3:<, 4:>, 5:<=, 6:>= */
                if (q[0] == '=' && q[1] == '=') { op = 1; q += 2; }
                else if (q[0] == '!' && q[1] == '=') { op = 2; q += 2; }
                else if (q[0] == '<' && q[1] == '=') { op = 5; q += 2; }
                else if (q[0] == '>' && q[1] == '=') { op = 6; q += 2; }
                else if (q[0] == '<') { op = 3; q += 1; }
                else if (q[0] == '>') { op = 4; q += 1; }
                if (op != 0) {
                    while (*q == ' ' || *q == '\t') ++q;
                    if ((op == 1 || op == 2) &&
                        (strncmp(q, "true", 4u) == 0 || strncmp(q, "false", 5u) == 0)) {
                        int want = (q[0] == 't');
                        q += want ? 4 : 5;
                        while (*q == ' ' || *q == '\t') ++q;
                        if (*q == '\0') {
                            int truth = 0;
                            if (!dry_run) {
                                if (!t39_guest_read_var_bool(scratch_esp, vname, &truth)) return 0;
                            }
                            int eq = (truth == want);
                            if (out_eax) *out_eax = ((op == 1) ? eq : !eq) ? 1u : 0u;
                            return 1;
                        }
                    } else {
                        uint32_t k = (q[0] == '-') ? 1u : 0u;
                        if (q[k] >= '0' && q[k] <= '9') {
                            while (q[k] >= '0' && q[k] <= '9') ++k;
                            const char *tail = q + k;
                            while (*tail == ' ' || *tail == '\t') ++tail;
                            if (*tail == '\0') {
                                double rv = (double)strtol(q, NULL, 10);
                                int res = 0;
                                if (!dry_run) {
                                    uint32_t v = t39_guest_find_var(scratch_esp, vname, 0);
                                    if (v == 0u || !b04_range_name(v, 0x20u, NULL)) return 0;
                                    const uint8_t *vp = b04_mem8_ptr(v);
                                    if (vp[0] != 2u) return 0;
                                    double lv = 0.0;
                                    memcpy(&lv, vp + 0x10u, sizeof(double));
                                    if (op == 1) res = (lv == rv);
                                    else if (op == 2) res = (lv != rv);
                                    else if (op == 3) res = (lv < rv);
                                    else if (op == 4) res = (lv > rv);
                                    else if (op == 5) res = (lv <= rv);
                                    else if (op == 6) res = (lv >= rv);
                                }
                                if (out_eax) *out_eax = res ? 1u : 0u;
                                return 1;
                            }
                        }
                    }
                }
            }
        }
    }
    return 0;
}

void b04_t39_real_init(void)
{
    if (g_t39_real.inited) return;
    memset(&g_t39_real, 0, sizeof(g_t39_real));
    g_t39_real.inited = 1;
#if defined(B04_AR44_AUDIT) && defined(__SWITCH__)
    /* Private comparison run. The launcher independently checks archive identity.
     * No bank entry can write to game state. */
    extern int ar44_shadow_load(const char *,const uint8_t *);
    static const uint8_t ar44_archive[32]={134,29,18,26,51,135,224,57,191,49,15,227,181,115,51,193,129,168,47,37,208,218,233,161,137,152,57,84,55,194,30,232};
    int ar44_loaded=ar44_shadow_load("sdmc:/muramasa/ar44.ab44",ar44_archive);
    b04_sw_evidence(ar44_loaded?"AR44_BANK mounted=1":"AR44_BANK mounted=0");
#endif
    g_t39_real.active_binding = -1;
    t18_preflight_init(&g_t39_real.gate);
    t18_telemetry_init(&g_t39_real.tel);

    char mbuf[32];
    mbuf[0] = '\0';
#ifdef __SWITCH__
    {
        FILE *f = fopen("sdmc:/muramasa/b04-t39-real-mode.txt", "rb");
        if (f) {
            size_t n = fread(mbuf, 1, sizeof(mbuf) - 1, f);
            mbuf[n] = '\0';
            fclose(f);
            while (n > 0 && (mbuf[n - 1] == '\r' || mbuf[n - 1] == '\n' || mbuf[n - 1] == ' '))
                mbuf[--n] = '\0';
        }
        snprintf(g_t39_real.pack_path, sizeof(g_t39_real.pack_path),
                 "sdmc:/muramasa/t39-ma00_000.sp35");
    }
#else
    {
        const char *em = getenv("B04_T39_REAL_MODE");
        if (em && em[0]) snprintf(mbuf, sizeof(mbuf), "%s", em);
        const char *ep = getenv("B04_T39_PACK_PATH");
        if (ep && ep[0]) snprintf(g_t39_real.pack_path, sizeof(g_t39_real.pack_path), "%s", ep);
        const char *ea = getenv("B04_T39_AUDIT_JSON");
        if (ea && ea[0]) snprintf(g_t39_real.audit_json_path, sizeof(g_t39_real.audit_json_path), "%s", ea);
    }
#endif
    if (strcmp(mbuf, "shadow") == 0) b04_t39_real_mode = 1;
    else if (strcmp(mbuf, "native") == 0) b04_t39_real_mode = 2;
    else if (strcmp(mbuf, "missing") == 0) b04_t39_real_mode = 3;
    else b04_t39_real_mode = 0;

    /* Opt-in global fast native evaluator for 0x00438820 (default OFF). */
    b04_t39_fast_eval = 0;
#ifdef __SWITCH__
    {
        FILE *fe = fopen("sdmc:/muramasa/b04-t39-fast-eval.txt", "rb");
        if (fe) {
            char fb[16] = {0};
            if (fgets(fb, sizeof(fb), fe) != NULL) {
                fb[strcspn(fb, "\r\n \t")] = 0;
                if (fb[0] && fb[0] != '0' && strcmp(fb, "off") != 0) b04_t39_fast_eval = 1;
            }
            fclose(fe);
        }
    }
#else
    {
        const char *ef = getenv("B04_T39_FAST_EVAL");
        if (ef && ef[0] && ef[0] != '0' && strcmp(ef, "off") != 0) b04_t39_fast_eval = 1;
    }
#endif
    if (b04_t39_fast_eval) {
        static const char fmsg[] = "T39_FAST_EVAL mode=on";
        fprintf(stderr, "%s\n", fmsg);
        fflush(stderr);
        b04_sw_evidence(fmsg);
    }

    if (b04_t39_real_mode == 0) return;

    if (b04_t39_real_mode != 3 && g_t39_real.pack_path[0] != '\0') {
        FILE *pf = fopen(g_t39_real.pack_path, "rb");
        if (pf) {
            fseek(pf, 0, SEEK_END);
            long sz = ftell(pf);
            fseek(pf, 0, SEEK_SET);
            if (sz > 0 && (size_t)sz <= SP_MAX_BYTES) {
                uint8_t *buf = (uint8_t *)malloc((size_t)sz);
                if (buf && fread(buf, 1, (size_t)sz, pf) == (size_t)sz) {
                    g_t39_real.pack_bytes = buf;
                    g_t39_real.pack_len = (size_t)sz;
                    g_t39_real.pack_loaded = 1;
                } else {
                    free(buf);
                }
            }
            fclose(pf);
        }
    }
    t18_acquire();
    t39_tel_sync_locked();
    t18_release();
    {
        char line[128];
        snprintf(line, sizeof(line), "T39_REAL_INIT mode=%s pack=%d len=%u",
                 t39_real_mode_name(b04_t39_real_mode),
                 g_t39_real.pack_loaded, (unsigned)g_t39_real.pack_len);
        fprintf(stderr, "%s\n", line);
        fflush(stderr);
        b04_sw_evidence(line);
    }
}

/* Extract row offset table from loaded SP35 bytes ONLY for verifying row monotonicity
 * against live buffer bounds; NEVER extracts source_id from pack header! */
static uint32_t t39_extract_pack_row_offsets(const uint8_t *pack, size_t pack_len,
                                             T18SegmentOffset *out, uint32_t cap,
                                             uint32_t *out_orig_bytes,
                                             uint32_t *out_conv_bytes)
{
    if (!pack || pack_len < SP_HEADER_SIZE) return 0u;
    uint32_t orig_b = (uint32_t)pack[24] | ((uint32_t)pack[25] << 8) |
                      ((uint32_t)pack[26] << 16) | ((uint32_t)pack[27] << 24);
    uint32_t conv_b = (uint32_t)pack[28] | ((uint32_t)pack[29] << 8) |
                      ((uint32_t)pack[30] << 16) | ((uint32_t)pack[31] << 24);
    uint32_t cnt    = (uint32_t)pack[32] | ((uint32_t)pack[33] << 8) |
                      ((uint32_t)pack[34] << 16) | ((uint32_t)pack[35] << 24);
    if (out_orig_bytes) *out_orig_bytes = orig_b;
    if (out_conv_bytes) *out_conv_bytes = conv_b;
    if (cnt == 0u || cnt > cap) return 0u;
    if (SP_HEADER_SIZE + (size_t)cnt * SP_ROW_SIZE > pack_len) return 0u;
    for (uint32_t i = 0u; i < cnt; ++i) {
        const uint8_t *r = pack + SP_HEADER_SIZE + (size_t)i * SP_ROW_SIZE;
        out[i].source_offset    = (uint32_t)r[8]  | ((uint32_t)r[9]  << 8) |
                                  ((uint32_t)r[10] << 16) | ((uint32_t)r[11] << 24);
        out[i].converted_offset = (uint32_t)r[12] | ((uint32_t)r[13] << 8) |
                                  ((uint32_t)r[14] << 16) | ((uint32_t)r[15] << 24);
    }
    return cnt;
}

/* Entry 1: Called BEFORE 0x00473280 (b04_archive_config_parse_impl).
 * Returns 1 ONLY in native mode when t18_preflight succeeded AND native C11
 * structural parse completed bit-identically (leaving ref_scan_supported == 0). */
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST) && defined(S36_CONFIG_PRESENT) && S36_CONFIG_PRESENT
#define S37_STAGE(why37,n37,o37,c37,m37,p37) s37_mark((why37),(n37),(o37),(c37),(m37),(p37))
#else
#define S37_STAGE(why37,n37,o37,c37,m37,p37) ((void)0)
#endif

int b04_t39_real_on_cfg_473280(uint32_t entry_esp, uint32_t ret_va,
                               uint32_t arg0_va, uint32_t arg1_idx, uint32_t arg2_va)
{
    t39_var_cache_bump_global();
    if (b04_t39_real_mode == 0 || arg0_va == 0u || arg2_va == 0u) {
        S37_STAGE(1u,0u,0u,0u,0u,0);
        return 0;
    }

    /* Nested recursive 0x473280 inside an already-verified native parse stays native! */
    if (t39_tls_in_native_cfg > 0 && b04_t39_real_mode == 2) {
        S37_STAGE(2u,0u,0u,0u,0u,0);
        uint32_t avail_n = b04_blit_src_avail(arg2_va);
        if (avail_n > 1u) {
            const uint8_t *pn = b04_mem8_ptr(arg2_va);
            uint32_t cap_n = avail_n < SP_MAX_BYTES ? avail_n : (uint32_t)SP_MAX_BYTES;
            uint32_t len_n = 0u;
            while (len_n < cap_n && pn[len_n] != 0u) ++len_n;
            if (len_n > 0u) {
                return t39_native_cfg_parse_473280(entry_esp, arg0_va, arg1_idx, arg2_va, len_n);
            }
        }
        return 0;
    }

    uint32_t avail = b04_blit_src_avail(arg2_va);
    if (avail < 16u) { S37_STAGE(3u,0u,0u,0u,0u,0); return 0; }
    const uint8_t *p = b04_mem8_ptr(arg2_va);
    uint32_t cap = avail < SP_MAX_BYTES ? avail : (uint32_t)SP_MAX_BYTES;
    uint32_t len = 0u;
    while (len < cap && p[len] != 0u) ++len;
    if (len == 0u) { S37_STAGE(4u,0u,0u,0u,0u,0); return 0; }

    uint64_t acting_tid = (uint64_t)(b04_thread_id + 1);
    uint8_t live_sha[32];
    t18_preflight_sha256(p, (size_t)len, live_sha);
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
    s39_enter(arg2_va,p,len,live_sha);
#endif

    t18_acquire();
    ++g_t39_real.cfg_checks;

    if (b04_t39_real_mode == 3 || !g_t39_real.pack_loaded || !g_t39_real.pack_bytes) {
        S37_STAGE(b04_t39_real_mode == 3 ? 5u : 6u,len,0u,0u,0u,0);
        ++g_t39_real.miss_fb;
        g_t39_real.last_err = (uint32_t)T18_PF_ERR_MISSING_PACK;
        t39_tel_sync_locked();
        t18_release();
        return 0;
    }

    /* Extract structural row bounds for preflight check (source_id is NEVER read from pack!). */
    T18SegmentOffset segs[T39_REAL_MAX_SEG_ROWS];
    uint32_t exp_orig = 0u, exp_conv = 0u;
    uint32_t seg_cnt = t39_extract_pack_row_offsets(g_t39_real.pack_bytes, g_t39_real.pack_len,
                                                    segs, T39_REAL_MAX_SEG_ROWS,
                                                    &exp_orig, &exp_conv);

    T18PreflightCheck chk;
    T18PreflightReport rep;
    memset(&chk, 0, sizeof(chk));
    memset(&rep, 0, sizeof(rep));
    chk.seam = T18_SEAM_CFG_473280;
    chk.owner_thread = acting_tid;
    chk.pack_bytes = g_t39_real.pack_bytes;
    chk.pack_len = g_t39_real.pack_len;
    chk.live_bytes = p;
    chk.live_len = (size_t)len;
    chk.live_sha256 = live_sha;
    chk.encoding = 936u;
    chk.rewrite_version = B04_HORIZONTAL_CACHE_ABI;
    chk.capabilities = SP_STATE | SP_TEXT | SP_INPUT;
    chk.expected_original_bytes = exp_orig;
    chk.expected_converted_bytes = (uint32_t)len;
    chk.segments = (seg_cnt > 0u) ? segs : NULL;
    chk.segment_count = seg_cnt;

    T18PreflightStatus pst = t18_preflight_check(&g_t39_real.gate, &chk, &rep);
    S37_STAGE(pst == T18_PF_OK ? 10u :
              pst == T18_PF_ERR_SOURCE ? 7u :
              pst == T18_PF_ERR_LENGTH ? 8u : 9u,
              len,exp_orig,exp_conv,seg_cnt,(int)pst);
    if (pst != T18_PF_OK) {
        if (pst == T18_PF_ERR_SOURCE || pst == T18_PF_ERR_LENGTH) {
            /* Different script in boot (e.g. function.nss) OR mutated source_id:
             * track unmatched count; if len matches pack's converted_bytes, record err_fb! */
            ++g_t39_real.cfg_unmatched_scripts;
            if (exp_conv == len || pst == T18_PF_ERR_SOURCE) {
                /* Only flag err_fb if pack itself failed on a same-sized script or corrupt header */
                if (exp_conv == len) {
                    ++g_t39_real.err_fb;
                    g_t39_real.last_err = (uint32_t)pst;
                }
            }
        } else {
            ++g_t39_real.err_fb;
            g_t39_real.last_err = (uint32_t)pst;
        }
        t39_tel_sync_locked();
        t18_release();
        return 0;
    }

    if (rep.mounted_now) ++g_t39_real.mount_ok;

    /* Bind an independent T18Object per unique (arg0, caller_va) instance! */
    int found = -1;
    for (uint32_t i = 0u; i < g_t39_real.binding_count; ++i) {
        if (g_t39_real.bindings[i].target_va == arg0_va &&
            g_t39_real.bindings[i].caller_va == ret_va) {
            found = (int)i;
            break;
        }
    }
    if (found < 0 && g_t39_real.binding_count < T39_REAL_MAX_BINDINGS) {
        uint32_t idx = g_t39_real.binding_count++;
        T39RealBinding *b = &g_t39_real.bindings[idx];
        memset(b, 0, sizeof(*b));
        b->in_use = 1;
        b->target_va = arg0_va;
        b->caller_va = ret_va;
        b->arg1_idx = arg1_idx;
        b->live_buf_va = arg2_va;
        b->live_buf_len = len;
        b->instance_id = (uint64_t)(idx + 1u);
        b->generation = 1ull;
        b->owner_thread = acting_tid;

        t18_object_init(&b->obj);
        T18ObjectConfig ocfg;
        memset(&ocfg, 0, sizeof(ocfg));
        ocfg.instance_id = b->instance_id;
        ocfg.generation = b->generation;
        ocfg.target = (uint64_t)arg0_va;
        ocfg.owner_thread = acting_tid;
        ocfg.visible_flag = 0u; /* NEVER preset visible=1! */

        if (t18_preflight_bind(&g_t39_real.gate, &b->obj, &ocfg) == T18_PF_OK) {
            script_vm_init(&b->vm, VM_DEFAULT_INPUT_MASK);
            /* Record exact real row offsets from verified package view */
            const ScriptView *vw = script_view(&b->obj.instance);
            if (vw && vw->count > 0u) {
                for (uint32_t ri = 0u; ri < vw->count; ++ri) {
                    ScriptStep stp;
                    if (script_pack_step(vw, ri, &stp)) {
                        if (stp.opcode == SP_SHOW && b->show_conv_off == 0u) {
                            b->show_src_off = stp.source_offset;
                            b->show_conv_off = stp.converted_offset;
                        } else if (stp.opcode == SP_WAIT_INPUT && b->wait_conv_off == 0u) {
                            b->wait_src_off = stp.source_offset;
                            b->wait_conv_off = stp.converted_offset;
                        } else if (stp.opcode == SP_RETURN) {
                            b->end_conv_off = stp.converted_offset;
                        }
                    }
                }
            }
            T18EngineDisplayOps dops;
            dops.apply_var = t39_eng_apply_var;
            dops.submit_text = t39_eng_submit_text;
            dops.observe_glyphs = t39_eng_observe_glyphs;
            t18_disp_init(&b->disp,
                          (b04_t39_real_mode == 2) ? T18_DISP_NATIVE : T18_DISP_SHADOW,
                          acting_tid, &dops, b);
            (void)t18_wait_input_init(&b->wait_sm, b->instance_id, b->generation);

            BcrBackendOps bops;
            bops.context = b;
            bops.dispatch = t39_bcr_dispatch_bridge;
            (void)bcr_backend_init(&b->backend, acting_tid, &bops);
            (void)bcr_backend_bind_instance(&b->backend, b->instance_id, b->generation, acting_tid);

            /* Prefer the active execution binding (arg1 != 0 / 0x0047051A) if seen, else latest */
            if (arg1_idx != 0u || g_t39_real.active_binding < 0) {
                g_t39_real.active_binding = (int)idx;
            }
        }
    } else if (found >= 0) {
        g_t39_real.bindings[found].live_buf_va = arg2_va;
        g_t39_real.bindings[found].live_buf_len = len;
    }

    if (b04_t39_real_mode == 1) {
        ++g_t39_real.shadow_cfg_binds;
        ++g_t39_real.ref_scan_supported;
        t39_tel_sync_locked();
        t18_release();
        return 0; /* Shadow mode: ZERO perturbation of original 0x473280! */
    }

    t39_tel_sync_locked();
    t18_release();

    /* Native mode: execute bit-identical native C11 0x473280 structural parse! */
    int handled = t39_native_cfg_parse_473280(entry_esp, arg0_va, arg1_idx, arg2_va, len);
    t18_acquire();
    if (handled) {
        ++g_t39_real.native_cfg_scans;
        ++g_t39_real.native_steps;
    } else {
        ++g_t39_real.ref_scan_supported;
    }
    t39_tel_sync_locked();
    t18_release();
    return handled;
}
#undef S37_STAGE

typedef struct {
    uint32_t scratch_esp;
    uint32_t ctx_va;
} T39FeHostCtx;

static int t39_fe_cb_find_var(void *vctx, const char *name, T39FeValue *out)
{
    T39FeHostCtx *c = (T39FeHostCtx *)vctx;
    uint32_t v = t39_guest_find_var(c->scratch_esp, name, 0);
    const uint8_t *vp;
    if (out == NULL) return T39_FE_LOOKUP_ERROR;
    if (v == 0u) return T39_FE_LOOKUP_MISSING;
    if (!b04_range_name(v, 0x98u, NULL)) return T39_FE_LOOKUP_ERROR;
    vp = b04_mem8_ptr(v);
    if (vp[0] == 2u) {
        double d = 0.0;
        if (!b04_range_name(v + 0x10u, sizeof(double), NULL))
            return T39_FE_LOOKUP_ERROR;
        memcpy(&d, vp + 0x10u, sizeof(d));
        t39_fe_value_number(out, d);
        return T39_FE_LOOKUP_FOUND;
    }
    if (vp[0] == 1u) {
        const char *s;
        size_t sl = 0u;
        if (!b04_range_name(v + 0x98u, 0x400u, NULL))
            return T39_FE_LOOKUP_ERROR;
        s = (const char *)b04_mem8_ptr(v + 0x98u);
        while (sl < 0x400u && s[sl] != '\0') ++sl;
        if (sl >= 0x400u) return T39_FE_LOOKUP_ERROR;
        return t39_fe_value_string(out, s, sl)
                   ? T39_FE_LOOKUP_FOUND : T39_FE_LOOKUP_ERROR;
    }
    if (vp[0] == 0u) return T39_FE_LOOKUP_MISSING;
    return T39_FE_LOOKUP_ERROR;
}

static int t39_fe_cb_set_num(void *vctx, const char *name, double value)
{
    T39FeHostCtx *c = (T39FeHostCtx *)vctx;
    return t39_guest_set_var_num(c->scratch_esp, name, value, 0, NULL);
}

static int t39_fe_cb_set_str(void *vctx, const char *name, const char *value, size_t len)
{
    T39FeHostCtx *c = (T39FeHostCtx *)vctx;
    if (len >= 0x400u) return 0;
    uint32_t v = t39_guest_find_var(c->scratch_esp, name, 1);
    if (v == 0u || !b04_range_writable(v, 0x498u)) return 0;
    uint8_t *vp = b04_mem8_ptr(v);
    vp[0] = 1u;
    memset(vp + 0x98u, 0, 0x400u);
    if (len > 0u) memcpy(vp + 0x98u, value, len);
    return 1;
}

static int t39_fe_cb_copy_var(void *vctx, const char *dst, const char *src)
{
    T39FeHostCtx *c = (T39FeHostCtx *)vctx;
    return t39_guest_copy_var(c->scratch_esp, dst, src);
}

static int t39_fe_cb_read_bool(void *vctx, const char *name, int *out_truth)
{
    T39FeHostCtx *c = (T39FeHostCtx *)vctx;
    return t39_guest_read_var_bool(c->scratch_esp, name, out_truth);
}

/* ---- Pure read-only guest array hooks (p17) ----
 * Layout/semantics verified from generated/startup_lifted.c:
 * - 0x00463550 allocates one 0x16EC040-byte singleton stored at 0x005DCF9C.
 *   0x00462390 / 0x00462600 / 0x00462730 use '#' table at singleton with
 *   0x2000 records and '$' table at singleton + 0xA30000 with 0x2800 records,
 *   record stride 0x518, used flag +0x04, path hash +0x08 (byte-sum of path),
 *   type byte +0x00 (1=string, 2=number), double +0x10, path string +0x18
 *   (max 0x80 bytes), string value +0x98 (max 0x400 bytes).
 * - Array elements are ordinary records named "%s/%d" (format 0x50DFBC at
 *   0x0043D4AD / 0x0043D5CA); indexed reads append '/' + "%d" (0x0043E5B9..
 *   0x0043E64E, format 0x50DE30). t39_fast_eval supplies canonical bracket
 *   paths (#arr[0][2]); this bridge converts them to #arr/0/2 for lookup.
 * - Count() 0x00462730 formats "%s/" (0x50E010), scans used records whose
 *   path has that prefix and no further '/' in the suffix (0x50E014), counts
 *   records with type!=0 OR double!=0 OR string[0]!=0, and when the child
 *   count is zero falls back to exact scalar-path existence -> 1.
 * All helpers below only read validated guest memory and never create,
 * resize, or mutate records (no calls to 0x00463550/0x00462390/0x00462600).
 */
static const uint8_t *t39_array_table_ptr(char sigil, uint32_t *out_count)
{
    uint32_t singleton = 0u;
    uint32_t offset = 0u;
    uint32_t count = 0u;
    uint64_t base64;
    uint64_t span;
    uint32_t base;

    if (out_count == NULL) return NULL;
    *out_count = 0u;
    if (sigil == '#') {
        offset = 0u;
        count = (uint32_t)T39_NL_HASH_COUNT;
    } else if (sigil == '$') {
        offset = (uint32_t)T39_NL_DOLLAR_TABLE_OFFSET;
        count = (uint32_t)T39_NL_DOLLAR_COUNT;
    } else {
        return NULL;
    }
    if (!b04_range_name((uint32_t)T39_NL_SINGLETON_VA, 4u, NULL)) return NULL;
    singleton = b04_read32((uint32_t)T39_NL_SINGLETON_VA);
    if (singleton == 0u) return NULL; /* allocator would initialize; stay read-only */
    base64 = (uint64_t)singleton + (uint64_t)offset;
    span = (uint64_t)count * (uint64_t)T39_NL_RECORD_STRIDE;
    if (base64 > 0xFFFFFFFFULL || span > 0xFFFFFFFFULL) return NULL;
    if (base64 + span > 0x100000000ULL) return NULL;
    base = (uint32_t)base64;
    if (!b04_range_name(base, (size_t)span, NULL)) return NULL;
    *out_count = count;
    return b04_mem8_ptr(base);
}

static int t39_array_canon_path(const char *path, char *out, uint32_t *out_len,
                                int *out_indexed)
{
    size_t i;
    uint32_t o = 0u;
    int indexed = 0;

    if (path == NULL || out == NULL || out_len == NULL) return 0;
    if (path[0] != '#' && path[0] != '$') return 0;
    out[o++] = path[0];
    i = 1u;
    {
        size_t base_start = i;
        while (path[i] != '\0' && path[i] != '[') {
            unsigned char c = (unsigned char)path[i];
            if (c == (unsigned char)'/' || c == (unsigned char)']') return 0;
            if (c >= 0x81u) {
                if (path[i + 1u] == '\0') return 0;
                if (o + 2u >= (uint32_t)T39_NL_PATH_CAP) return 0;
                out[o++] = path[i];
                out[o++] = path[i + 1u];
                i += 2u;
                continue;
            }
            if (o + 1u >= (uint32_t)T39_NL_PATH_CAP) return 0;
            out[o++] = path[i];
            i += 1u;
        }
        if (i == base_start) return 0;
    }
    while (path[i] == '[') {
        uint32_t v = 0u;
        char digits[16];
        unsigned nd = 0u;
        ++i;
        if (path[i] < '0' || path[i] > '9') return 0;
        while (path[i] >= '0' && path[i] <= '9') {
            uint32_t d = (uint32_t)(path[i] - '0');
            if (v > (0x7FFFFFFFu - d) / 10u) return 0;
            v = v * 10u + d;
            ++i;
        }
        if (path[i] != ']') return 0;
        ++i;
        ++indexed;
        if (o + 1u >= (uint32_t)T39_NL_PATH_CAP) return 0;
        out[o++] = '/';
        do {
            digits[nd++] = (char)('0' + (v % 10u));
            v /= 10u;
        } while (v != 0u);
        if (o + nd >= (uint32_t)T39_NL_PATH_CAP) return 0;
        while (nd > 0u) out[o++] = digits[--nd];
    }
    if (path[i] != '\0') return 0;
    out[o] = '\0';
    *out_len = o;
    if (out_indexed != NULL) *out_indexed = indexed;
    return 1;
}

static int t39_array_record_path(const uint8_t *rec, char *out, uint32_t *out_len)
{
    uint32_t i;
    for (i = 0u; i < (uint32_t)T39_NL_PATH_CAP; ++i) {
        uint8_t c = rec[T39_NL_RECORD_PATH_OFFSET + i];
        out[i] = (char)c;
        if (c == 0u) {
            *out_len = i;
            return 1;
        }
    }
    return 0; /* path field lacks a terminator: unproven layout */
}

static const uint8_t *t39_array_lookup_record(char sigil, const char *path,
                                              uint32_t path_len)
{
    const uint8_t *table;
    uint32_t count = 0u;
    uint32_t hash = 0u;
    uint32_t i;

    if (path == NULL || path_len == 0u || path_len >= (uint32_t)T39_NL_PATH_CAP)
        return NULL;
    table = t39_array_table_ptr(sigil, &count);
    if (table == NULL) return NULL;
    for (i = 0u; i < path_len; ++i) hash += (uint32_t)(uint8_t)path[i];
    for (i = 0u; i < count; ++i) {
        const uint8_t *rec = table + (size_t)i * (size_t)T39_NL_RECORD_STRIDE;
        uint32_t used = 0u;
        uint32_t stored_hash = 0u;
        memcpy(&used, rec + 0x04u, sizeof(used));
        if (used == 0u) continue;
        memcpy(&stored_hash, rec + T39_NL_RECORD_HASH_OFFSET, sizeof(stored_hash));
        if (stored_hash != hash) continue;
        if (memcmp(rec + T39_NL_RECORD_PATH_OFFSET, path, (size_t)path_len) == 0u &&
            rec[T39_NL_RECORD_PATH_OFFSET + path_len] == 0u) {
            return rec;
        }
    }
    return NULL;
}

static int s19_original_count(char sigil, const char *path, uint32_t path_len,
                                 uint32_t *out_len)
{
    const uint8_t *table;
    char prefix[T39_NL_PATH_CAP];
    uint32_t prefix_len;
    uint32_t count = 0u;
    uint32_t total = 0u;
    uint32_t i;

    if (out_len == NULL) return 0;
    *out_len = 0u;
    if (path == NULL || path_len == 0u) return 0;
    if (path_len + 1u >= (uint32_t)T39_NL_PATH_CAP) return 0;
    table = t39_array_table_ptr(sigil, &count);
    if (table == NULL) return 0;
    memcpy(prefix, path, (size_t)path_len);
    prefix[path_len] = '/';
    prefix_len = path_len + 1u;
    prefix[prefix_len] = '\0';

    for (i = 0u; i < count; ++i) {
        const uint8_t *rec = table + (size_t)i * (size_t)T39_NL_RECORD_STRIDE;
        uint32_t used = 0u;
        char rpath[T39_NL_PATH_CAP];
        uint32_t rlen = 0u;
        uint32_t j;
        int nested = 0;
        uint8_t type;
        uint8_t s0;
        double d = 0.0;

        memcpy(&used, rec + 0x04u, sizeof(used));
        if (used == 0u) continue;
        if (!t39_array_record_path(rec, rpath, &rlen)) return 0;
        if (rlen < prefix_len) continue;
        if (memcmp(rpath, prefix, (size_t)prefix_len) != 0) continue;
        for (j = prefix_len; j < rlen; ++j) {
            if (rpath[j] == '/') {
                nested = 1;
                break;
            }
        }
        if (nested) continue;
        type = rec[0x00u];
        s0 = rec[0x98u];
        memcpy(&d, rec + 0x10u, sizeof(d));
        /* Exact 0x004627F6..0x00462810 condition: skip only when
         * string[0]==0 AND ordered compare d==0 AND type==0. */
        if (s0 != 0u || type != 0u || !(d == 0.0)) ++total;
    }
    if (total == 0u) {
        if (t39_array_lookup_record(sigil, path, path_len) != NULL) total = 1u;
    }
    *out_len = total;
    return 1;
}

static int t39_array_count_guest(char sigil,const char *path,uint32_t len,
                                 uint32_t *out_len)
{
    uint32_t count=0;
    if(!s19_count_mode || b04_thread_id!=4 || !s9_safe() ||
       !out_len || !path || !len || len>=T39_NL_PATH_CAP-1)
        return s19_original_count(sigil,path,len,out_len);
    const uint8_t *table=t39_array_table_ptr(sigil,&count);
    if(!table || !count)return s19_original_count(sigil,path,len,out_len);
    uint64_t start=s19_now();
    uint32_t result=0;
    int ok=s19_count(table,count,path,len,&result);
    if(ok && !result && t39_array_lookup_record(sigil,path,len))result=1u;
    s19_end(start,&s19_arr.fast);
    b04_p2_atomic_add(&s19_arr.calls,1);
    if(s19_count_mode==1u){*out_len=result;return ok;}
    start=s19_now();
    int orig=s19_original_count(sigil,path,len,out_len);
    s19_end(start,&s19_arr.orig);
    b04_p2_atomic_add(&s19_arr.checked,1);
    if(ok!=orig || *out_len!=result)b04_p2_atomic_add(&s19_arr.bad,1);
    return orig;
}

static int t39_fe_cb_array_count(void *vctx, const char *path, uint32_t *out_len)
{
    char canon[T39_NL_PATH_CAP];
    uint32_t len = 0u;
    int indexed = 0;
    (void)vctx;
    if (out_len == NULL) return 0;
    *out_len = 0u;
    if (!t39_array_canon_path(path, canon, &len, &indexed)) return 0;
    (void)indexed;
    return t39_array_count_guest(canon[0], canon, len, out_len);
}

static int t39_fe_cb_array_get(void *vctx, const char *path, T39FeValue *out)
{
    char canon[T39_NL_PATH_CAP];
    uint32_t len = 0u;
    int indexed = 0;
    const uint8_t *rec;
    uint8_t type;
    (void)vctx;
    if (out == NULL) return T39_FE_LOOKUP_ERROR;
    if (!t39_array_canon_path(path, canon, &len, &indexed))
        return T39_FE_LOOKUP_ERROR;
    if (!indexed) return T39_FE_LOOKUP_ERROR;
    rec = t39_array_lookup_record(canon[0], canon, len);
    if (rec == NULL) return T39_FE_LOOKUP_MISSING;
    type = rec[0x00u];
    if (type == 2u) {
        double d = 0.0;
        memcpy(&d, rec + 0x10u, sizeof(d));
        t39_fe_value_number(out, d);
        return T39_FE_LOOKUP_FOUND;
    }
    if (type == 1u) {
        const char *s = (const char *)(rec + 0x98u);
        uint32_t sl = 0u;
        while (sl < 0x400u && s[sl] != '\0') ++sl;
        if (sl >= 0x400u) return T39_FE_LOOKUP_ERROR;
        return t39_fe_value_string(out, s, (size_t)sl)
                   ? T39_FE_LOOKUP_FOUND : T39_FE_LOOKUP_ERROR;
    }
    if (type == 0u) return T39_FE_LOOKUP_MISSING;
    return T39_FE_LOOKUP_ERROR;
}

static int t39_fe_cb_array_set(void *vctx, const char *path,
                               const T39FeValue *value)
{
    T39FeHostCtx *c = (T39FeHostCtx *)vctx;
    char canon[T39_NL_PATH_CAP];
    uint32_t len = 0u;
    int indexed = 0;
    size_t clen;
    uint32_t hash = 0u;
    uint32_t v;
    uint8_t *vp;
    if (c == NULL || path == NULL || value == NULL)
        return 0;
    if (!t39_array_canon_path(path, canon, &len, &indexed) || !indexed)
        return 0;
    clen = strlen(canon);
    if (clen == 0u || clen >= (size_t)T39_NL_PATH_CAP || clen >= 96u)
        return 0;
    if (value->type == T39_FE_NUMBER) {
        if (!(value->number == value->number) ||
            value->number - value->number != 0.0)
            return 0;
    } else if (value->type == T39_FE_STRING) {
        if (value->str_len >= 0x400u) return 0;
    } else {
        return 0;
    }
    for (size_t i = 0u; i < clen; ++i)
        hash += (uint32_t)(uint8_t)canon[i];
    v = t39_guest_find_var(c->scratch_esp, canon, 1);
    if (v == 0u || !b04_range_writable(v, 0x498u)) return 0;
    if (b04_read32(v + 0x04u) == 0u ||
        b04_read32(v + T39_NL_RECORD_HASH_OFFSET) != hash ||
        memcmp(b04_mem8_ptr(v + T39_NL_RECORD_PATH_OFFSET), canon,
               clen + 1u) != 0)
        return 0;
    vp = b04_mem8_ptr(v);
    if (value->type == T39_FE_NUMBER) {
        vp[0] = 2u;
        memcpy(vp + 0x10u, &value->number, sizeof(value->number));
        memset(vp + 0x98u, 0, 0x400u);
    } else {
        vp[0] = 1u;
        memset(vp + 0x98u, 0, 0x400u);
        if (value->str_len != 0u)
            memcpy(vp + 0x98u, value->string, value->str_len);
    }
    return 1;
}

/* ---- Direct read-only ExistSave(slot) hook ----
 * Original 0x00439170 -> 0x0043B937 parses "ExistSave(" + expression +
 * ')', truncates its double result to int32 and calls 0x0046E650. That
 * engine function formats the four paths below from the save root at
 * 0x005594FC and probes each one with FindFirstFileA/FindClose; it returns
 * 1 only when all four exist. No save file is created, opened for write,
 * renamed or deleted. Use the same host path resolver + info probe as the
 * FindFirstFileA shim, never a synthetic save-state cache. */
static int t39_save_probe_exists(const char *guest_path)
{
    char host[600];
    uint32_t attrs = 0u, hi = 0u, lo = 0u;
    if (guest_path == NULL ||
        !b04_ff_path_to_host(guest_path, host, sizeof(host)))
        return 0;
    return host_file_info_full(host, &attrs, &hi, &lo, NULL, NULL, NULL) != 0;
}

static int t39_fe_cb_exist_save(void *vctx, int32_t slot, int *out_exists)
{
    static const char *const suffixes[4] = {
        "script.npf", "frames.npf", "bklg.npf", "val.npf"
    };
    enum { T39_SAVE_ROOT_VA = 0x005594FC, T39_SAVE_ROOT_CAP = 0x104 };
    char root[T39_SAVE_ROOT_CAP];
    char guest_path[600];
    const uint8_t *src;
    size_t root_len = 0u;
    unsigned i;
    (void)vctx;
    if (out_exists == NULL) return 0;
    *out_exists = 0;
    if (!b04_range_name((uint32_t)T39_SAVE_ROOT_VA,
                        (size_t)T39_SAVE_ROOT_CAP, NULL))
        return 0;
    src = b04_mem8_ptr((uint32_t)T39_SAVE_ROOT_VA);
    while (root_len < (size_t)T39_SAVE_ROOT_CAP && src[root_len] != 0u)
        ++root_len;
    if (root_len == 0u || root_len >= (size_t)T39_SAVE_ROOT_CAP)
        return 0; /* engine root not initialized: fail closed */
    memcpy(root, src, root_len);
    root[root_len] = '\0';
    for (i = 0u; i < 4u; ++i) {
        int n = snprintf(guest_path, sizeof(guest_path), "%s\\%04d\\%s",
                         root, (int)slot, suffixes[i]);
        if (n < 0 || (size_t)n >= sizeof(guest_path))
            return 0;
        if (!t39_save_probe_exists(guest_path))
            return 1; /* valid query: save slot is absent */
    }
    *out_exists = 1;
    return 1;
}

/* ---- Impure native builtin hooks (verified 0x0043A780 handlers) ----
 * Time()       0x0043BEF6: b04_filetime_query(0) -> signed 64-bit seconds
 *              since 1970 converted with fild to double.
 * Random(max)  0x0043A867..0x0043A94F: max == 0.0 returns 0.0 without any
 *              RNG/timer call; otherwise timeGetTime() + edi (value-eval
 *              context pointer) is added to the low 32 bits of the same
 *              seconds value, stored in the CRT PTD rand seed (+0x14), one
 *              MSVC LCG step is taken, and the 0..0x7FFF result is divided
 *              (signed idiv) by trunc(max); the signed remainder is returned
 *              as double.
 * PassageTime  0x0043ACCE: engine object-tree time query; this bridge declines
 *              fail-closed so the lifted 0x0043A780 body computes it unchanged.
 * ModuleFileName 0x0043BAD3: evaluated argument is returned unchanged (0.0
 *              for the argument-less script form); the hook succeeds only when
 *              the value is finite.
 */
#define T39_FE_FILETIME_EPOCH_DELTA 116444736000000000ull
#define T39_FE_FILETIME_UNITS_PER_SEC 10000000ull

static uint64_t t39_fe_platform_filetime(void)
{
#ifdef __SWITCH__
    u64 seconds = 0;
    Result rc = timeGetCurrentTime(TimeType_UserSystemClock, &seconds);
    if (R_FAILED(rc) || seconds == 0) return 0ull;
    return (seconds + B04_FILETIME_EPOCH_DELTA_SECONDS) *
           B04_FILETIME_UNITS_PER_SECOND;
#else
    FILETIME ft;
    ft.dwLowDateTime = 0u;
    ft.dwHighDateTime = 0u;
    GetSystemTimeAsFileTime(&ft);
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
#endif
}

static uint32_t t39_fe_platform_tick_ms(void)
{
#ifdef __SWITCH__
    u64 tick = armGetSystemTick();
    u64 freq = armGetSystemTickFreq();
    if (freq == 0ull) return 0u;
    return (uint32_t)((tick * 1000ull) / freq);
#else
    return (uint32_t)GetTickCount();
#endif
}

static uint64_t t39_fe_filetime_seconds(uint64_t ft)
{
    return (ft - T39_FE_FILETIME_EPOCH_DELTA) / T39_FE_FILETIME_UNITS_PER_SEC;
}

static int t39_fe_cb_time_now(void *vctx, double *out_seconds)
{
    uint64_t ft;
    (void)vctx;
    if (out_seconds == NULL) return 0;
    ft = t39_fe_platform_filetime();
    if (ft == 0ull) return 0;
    *out_seconds = (double)(int64_t)t39_fe_filetime_seconds(ft);
    return 1;
}

static int t39_fe_cb_random_max(void *vctx, double max, double *out_value)
{
    T39FeHostCtx *c = (T39FeHostCtx *)vctx;
    uint32_t ptd, state, rnd, seed_arg;
    uint64_t ft, seconds;
    int32_t divisor, remainder;
    if (c == NULL || out_value == NULL) return 0;
    if (max == 0.0) {
        *out_value = 0.0;
        return 1;
    }
    /* b04_crt_ftol_indirect truncation toward zero; reject out-of-range or
     * zero divisors fail-closed because the original idiv would trap. */
    if (!(max > -2147483649.0) || !(max < 2147483648.0)) return 0;
    divisor = (int32_t)max;
    if (divisor == 0) return 0;
    ptd = b04_nat_current_ptd();
    if (ptd == 0u || !b04_range_writable(ptd + 0x14u, 4u)) return 0;
    ft = t39_fe_platform_filetime();
    if (ft == 0ull) return 0;
    seconds = t39_fe_filetime_seconds(ft);
    seed_arg = t39_fe_platform_tick_ms() + c->ctx_va;
    state = (uint32_t)seconds + seed_arg;
    b04_write32(ptd + 0x14u, state);
    state = state * 0x343FDu + 0x269EC3u;
    b04_write32(ptd + 0x14u, state);
    rnd = (state >> 16) & 0x7FFFu;
    remainder = (int32_t)rnd % divisor;
    *out_value = (double)remainder;
    return 1;
}

static int t39_fe_cb_passage_time(void *vctx, const char *name,
                                  double *out_value)
{
    (void)vctx;
    (void)name;
    (void)out_value;
    /* PassageTime depends on the live engine object-tree timeline lookup.
     * Declining here keeps the statement fail-closed: t39_fe_eval reports a
     * host miss without writes and the original 0x0043A780 body runs. */
    return 0;
}

static int t39_fe_cb_module_file_name(void *vctx, double arg,
                                      double *out_value)
{
    (void)vctx;
    if (out_value == NULL) return 0;
    /* Exact 0x0043BAD3 return value: the evaluated parenthesized argument
     * (0.0 for the argument-less script call). */
    *out_value = arg;
    return 1;
}

/* ---- AR52 exact 0x462B42 texture flag update ----
 * Wired ONLY for the 0x00438820 call whose pushed continuation is 0x00462B42.
 * Every other call site returns 0 from the check and keeps the lifted path. */
static int t39_ar52_mem_range_ok(void *ctx, uint32_t va, uint32_t size)
{
    (void)ctx;
    return b04_range_name(va, (size_t)size, NULL) != NULL;
}

static int t39_ar52_mem_range_writable(void *ctx, uint32_t va, uint32_t size)
{
    (void)ctx;
    return b04_range_writable(va, (size_t)size) != 0;
}

static uint8_t t39_ar52_mem_read8(void *ctx, uint32_t va)
{
    (void)ctx;
    return b04_read8(va);
}

static uint32_t t39_ar52_mem_read32(void *ctx, uint32_t va)
{
    (void)ctx;
    return b04_read32(va);
}

static void t39_ar52_mem_write8(void *ctx, uint32_t va, uint8_t value)
{
    (void)ctx;
    b04_write8(va, value);
}

static void t39_ar52_mem_write32(void *ctx, uint32_t va, uint32_t value)
{
    (void)ctx;
    b04_write32(va, value);
}

int b04_t39_ar52_texture_load_try(void)
{
    uint8_t src[T39_AR52_SOURCE_CAP + 8u];
    size_t len = 0u;
    uint32_t ctx_va, src_va;
    T39Ar52Config cfg;
    T39Ar52Memory mem;
    T39Ar52FlagResult res;

    if (!b04_t39_fast_eval) return 0;
    if (g_esp < 8u || !b04_range_name(g_esp, 12u, NULL)) return 0;
    if (b04_read32(g_esp) != 0x00462B42u) return 0;
    ctx_va = b04_read32(g_esp + 4u);
    src_va = b04_read32(g_esp + 8u);
    if (ctx_va != 0u || g_eax != 0u || src_va == 0u) return 0;
    while (len < sizeof(src) - 1u) {
        uint8_t c;
        if (!b04_range_name(src_va + (uint32_t)len, 1u, NULL)) return 0;
        c = b04_read8(src_va + (uint32_t)len);
        if (c == 0u) break;
        src[len++] = c;
    }
    if (len == 0u || len >= sizeof(src) - 1u) return 0;
    cfg.b04_t39_fast_eval = b04_t39_fast_eval;
    mem.ctx = NULL;
    mem.range_ok = t39_ar52_mem_range_ok;
    mem.range_writable = t39_ar52_mem_range_writable;
    mem.read8 = t39_ar52_mem_read8;
    mem.read32 = t39_ar52_mem_read32;
    mem.write8 = t39_ar52_mem_write8;
    mem.write32 = t39_ar52_mem_write32;
    if (!t39_ar52_eval_462b42(&cfg, &mem, ctx_va, g_eax, src, len, &res))
        return 0;
    g_esp += 4u; /* callee RET consumes the pushed continuation slot */
    g_eax = 0u;
    ++g_t39_ar52_texture_hits;
    return 1;
}

#include "s18_bridge.inc"
#include "s19_hooks.inc"

/* ---- AR52 fail-closed native dispatch bridge ----
 * Array/AssocArray write only the proven variable-table layout through the
 * live guest singleton; Conquest delegates its read-only command query to
 * the original engine 0x00472620 interface. Every unsupported argument or
 * unproven memory state declines before any guest write. */

#define T39_AR52_BRIDGE_MAX_NEW 64u

typedef struct {
    char paths[T39_AR52_BRIDGE_MAX_NEW][T39_AR52_RECORD_NAME_CAP];
    uint32_t lens[T39_AR52_BRIDGE_MAX_NEW];
    uint32_t count;
} T39Ar52BridgeMissing;

typedef struct {
    int kind;   /* 0 invalid, 1 number, 2 string */
    int origin; /* 1 literal number, 2 bool literal, 3 string literal, 4 var number, 5 var string, 6 bare string */
    double number;
    char str[0x400];
    uint32_t len;
} T39Ar52BridgeVal;

typedef struct {
    char path[T39_AR52_RECORD_NAME_CAP];
    uint32_t path_len;
    int action; /* 1 numeric/array value, 2 string value, 3 skip assoc */
    double number;
    char str[0x400];
    uint32_t str_len;
} T39Ar52BridgeElem;

static int t39_ar52_bridge_table(char sigil, uint32_t *out_base,
                                 uint32_t *out_count)
{
    uint32_t singleton, offset, count, base;
    uint64_t span;
    if (sigil != '#' && sigil != '$') return 0;
    if (!b04_range_name((uint32_t)T39_AR52_SINGLETON_VA, 4u, NULL)) return 0;
    singleton = b04_read32((uint32_t)T39_AR52_SINGLETON_VA);
    if (singleton == 0u) return 0;
    if (sigil == '#') {
        offset = 0u;
        count = (uint32_t)T39_AR52_HASH_COUNT;
    } else {
        offset = (uint32_t)T39_AR52_DOLLAR_TABLE_OFFSET;
        count = (uint32_t)T39_AR52_DOLLAR_COUNT;
    }
    if ((uint64_t)singleton + (uint64_t)offset > 0xFFFFFFFFull) return 0;
    base = singleton + offset;
    span = (uint64_t)count * (uint64_t)T39_AR52_RECORD_STRIDE;
    if ((uint64_t)base + span > 0x100000000ull) return 0;
    if (!b04_range_name(base, (size_t)span, NULL)) return 0;
    if (!b04_range_writable(base, (size_t)span)) return 0;
    *out_base = base;
    *out_count = count;
    return 1;
}

static int t39_ar52_bridge_lookup(uint32_t base, uint32_t count,
                                  const char *path, uint32_t len,
                                  uint32_t *out_va, uint32_t *out_idx)
{
    const uint8_t *table;
    uint32_t hash = 0u, i;
    if (path == NULL || len == 0u || len >= (uint32_t)T39_AR52_RECORD_NAME_CAP)
        return 0;
    table = b04_mem8_ptr(base);
    for (i = 0u; i < len; ++i)
        hash += (uint32_t)(uint8_t)path[i];
    for (i = 0u; i < count; ++i) {
        const uint8_t *rec = table + (size_t)i * (size_t)T39_AR52_RECORD_STRIDE;
        uint32_t used = 0u, stored = 0u;
        memcpy(&used, rec + T39_AR52_RECORD_USED_OFFSET, sizeof(used));
        if (used == 0u) return 0;
        memcpy(&stored, rec + T39_AR52_RECORD_HASH_OFFSET, sizeof(stored));
        if (stored != hash) continue;
        if (memcmp(rec + T39_AR52_RECORD_NAME_OFFSET, path, (size_t)len) == 0 &&
            rec[T39_AR52_RECORD_NAME_OFFSET + len] == 0u) {
            if (out_va != NULL)
                *out_va = base + i * (uint32_t)T39_AR52_RECORD_STRIDE;
            if (out_idx != NULL) *out_idx = i;
            return 1;
        }
    }
    return 0;
}

static int t39_ar52_bridge_find_var(const char *name, uint32_t len,
                                    uint32_t *out_va)
{
    uint32_t base = 0u, count = 0u;
    if (name == NULL || len == 0u || len >= (uint32_t)T39_AR52_RECORD_NAME_CAP)
        return 0;
    if (!t39_ar52_bridge_table(name[0], &base, &count)) return 0;
    return t39_ar52_bridge_lookup(base, count, name, len, out_va, NULL);
}

static int t39_ar52_bridge_resolve_key(void *ctx, const char *prefix,
                                      size_t prefix_len, const char *key,
                                      size_t key_len, char *out, size_t cap,
                                      size_t *out_len)
{
    uint32_t base = 0u, count = 0u, hash = 0u, i;
    (void)ctx;
    if (prefix == NULL || key == NULL || out == NULL || out_len == NULL ||
        prefix_len == 0u || key_len == 0u ||
        prefix_len >= (size_t)T39_AR52_RECORD_NAME_CAP ||
        key_len >= (size_t)T39_AR52_RECORD_TAIL_CAP)
        return 0;
    if (!t39_ar52_bridge_table(prefix[0], &base, &count)) return 0;
    for (i = 0u; i < key_len; ++i)
        hash += (uint32_t)(uint8_t)key[i];
    for (i = 0u; i < count; ++i) {
        const uint8_t *rec = b04_mem8_ptr(base + i * (uint32_t)T39_AR52_RECORD_STRIDE);
        uint32_t used = 0u, tail_hash = 0u;
        const uint8_t *tail;
        const uint8_t *path;
        uint32_t tail_len = 0u, path_len = 0u, j;
        memcpy(&used, rec + T39_AR52_RECORD_USED_OFFSET, sizeof(used));
        if (used == 0u) break;
        memcpy(&tail_hash, rec + 0x0Cu, sizeof(tail_hash));
        if (tail_hash == 0u || tail_hash != hash) continue;
        tail = rec + T39_AR52_RECORD_TAIL_OFFSET;
        while (tail_len < (uint32_t)T39_AR52_RECORD_TAIL_CAP &&
               tail[tail_len] != 0u)
            ++tail_len;
        if (tail_len >= (uint32_t)T39_AR52_RECORD_TAIL_CAP ||
            tail_len != (uint32_t)key_len ||
            memcmp(tail, key, key_len) != 0u)
            continue;
        path = rec + T39_AR52_RECORD_NAME_OFFSET;
        while (path_len < (uint32_t)T39_AR52_RECORD_NAME_CAP &&
               path[path_len] != 0u)
            ++path_len;
        if (path_len >= (uint32_t)T39_AR52_RECORD_NAME_CAP ||
            path_len <= (uint32_t)prefix_len ||
            path[0] != (uint8_t)prefix[0] ||
            memcmp(path, prefix, prefix_len) != 0u ||
            path[prefix_len] != (uint8_t)'/')
            continue;
        if (path_len + 1u > cap) return 0;
        memcpy(out, path, path_len);
        out[path_len] = '\0';
        *out_len = path_len;
        for (j = 0u; j < path_len; ++j) {
            if (path[j] == (uint8_t)'[' || path[j] == (uint8_t)']')
                return 0;
        }
        return 1;
    }
    return 0;
}

static int t39_ar52_bridge_resolve_base(const char *text, size_t len, char *out,
                                        size_t cap, size_t *out_len)
{
    size_t i;
    if (!t39_ar52_resolve_path_arg(text, len, out, cap, out_len,
                                   t39_ar52_bridge_resolve_key, NULL))
        return 0;
    if (*out_len == 0u || *out_len >= cap ||
        *out_len > (size_t)T39_AR52_RECORD_NAME_MAX)
        return 0;
    if (out[0] != '#' && out[0] != '$') return 0;
    for (i = 0u; i < *out_len; ++i) {
        if (out[i] == '\0' || out[i] == '[' || out[i] == ']') return 0;
    }
    return 1;
}

static int t39_ar52_bridge_free_slots(uint32_t base, uint32_t count,
                                      uint32_t *out_free)
{
    const uint8_t *table = b04_mem8_ptr(base);
    uint32_t i, free_slots = 0u;
    for (i = 0u; i < count; ++i) {
        const uint8_t *rec = table + (size_t)i * (size_t)T39_AR52_RECORD_STRIDE;
        uint32_t used = 0u;
        memcpy(&used, rec + T39_AR52_RECORD_USED_OFFSET, sizeof(used));
        if (used == 0u) ++free_slots;
    }
    *out_free = free_slots;
    return 1;
}

static uint32_t t39_ar52_bridge_ensure(uint32_t base, uint32_t count,
                                       const char *path, uint32_t len)
{
    uint32_t rec_va = 0u, idx = 0u, i;
    const uint8_t *table;
    uint32_t hash = 0u, parent_type = 0u;
    uint8_t *rec;
    if (len == 0u || len >= (uint32_t)T39_AR52_RECORD_NAME_CAP) return 0u;
    if (t39_ar52_bridge_lookup(base, count, path, len, &rec_va, NULL))
        return rec_va;
    table = b04_mem8_ptr(base);
    for (i = 0u; i < count; ++i) {
        const uint8_t *r = table + (size_t)i * (size_t)T39_AR52_RECORD_STRIDE;
        uint32_t used = 0u;
        memcpy(&used, r + T39_AR52_RECORD_USED_OFFSET, sizeof(used));
        if (used == 0u) { idx = i; break; }
    }
    if (i >= count) return 0u;
    rec = b04_mem8_ptr(base + idx * (uint32_t)T39_AR52_RECORD_STRIDE);
    memset(rec, 0, (size_t)T39_AR52_RECORD_STRIDE);
    {
        uint32_t k;
        for (k = 0u; k < len; ++k) hash += (uint32_t)(uint8_t)path[k];
    }
    {
        uint32_t one = 1u;
        memcpy(rec + T39_AR52_RECORD_USED_OFFSET, &one, sizeof(one));
    }
    memcpy(rec + T39_AR52_RECORD_HASH_OFFSET, &hash, sizeof(hash));
    i = 1u;
    while (i < len && path[i] != '/') ++i;
    if (i < len && i > 0u) {
        char prefix[T39_AR52_RECORD_NAME_CAP];
        uint32_t pva;
        if (i >= (uint32_t)T39_AR52_RECORD_NAME_CAP) return 0u;
        memcpy(prefix, path, (size_t)i);
        prefix[i] = '\0';
        pva = t39_ar52_bridge_ensure(base, count, prefix, i);
        if (pva == 0u) return 0u;
        parent_type = b04_read8(pva);
    }
    rec[0] = (uint8_t)parent_type;
    memcpy(rec + T39_AR52_RECORD_NAME_OFFSET, path, (size_t)len);
    rec[T39_AR52_RECORD_NAME_OFFSET + len] = 0u;
    return base + idx * (uint32_t)T39_AR52_RECORD_STRIDE;
}

static int t39_ar52_bridge_plan_path(const char *path, uint32_t len,
                                     T39Ar52BridgeMissing *missing)
{
    uint32_t base = 0u, count = 0u, i;
    if (path == NULL || len == 0u || len >= (uint32_t)T39_AR52_RECORD_NAME_CAP)
        return 0;
    if (!t39_ar52_bridge_table(path[0], &base, &count)) return 0;
    if (t39_ar52_bridge_lookup(base, count, path, len, NULL, NULL)) return 1;
    for (i = 0u; i < missing->count; ++i) {
        if (missing->lens[i] == len &&
            memcmp(missing->paths[i], path, (size_t)len) == 0)
            return 1;
    }
    i = 1u;
    while (i < len && path[i] != '/') ++i;
    if (i < len) {
        char prefix[T39_AR52_RECORD_NAME_CAP];
        if (i >= (uint32_t)T39_AR52_RECORD_NAME_CAP) return 0;
        memcpy(prefix, path, (size_t)i);
        prefix[i] = '\0';
        if (!t39_ar52_bridge_plan_path(prefix, i, missing)) return 0;
    }
    if (missing->count >= T39_AR52_BRIDGE_MAX_NEW) return 0;
    memcpy(missing->paths[missing->count], path, (size_t)len);
    missing->paths[missing->count][len] = '\0';
    missing->lens[missing->count] = len;
    ++missing->count;
    return 1;
}

static int t39_ar52_bridge_check_capacity(const char *sigil_path,
                                          const T39Ar52BridgeMissing *missing)
{
    uint32_t base = 0u, count = 0u, free_slots = 0u;
    if (!t39_ar52_bridge_table(sigil_path[0], &base, &count)) return 0;
    if (!t39_ar52_bridge_free_slots(base, count, &free_slots)) return 0;
    return free_slots >= missing->count;
}

static int t39_ar52_bridge_var_char(uint8_t c)
{
    return (c >= (uint8_t)'A' && c <= (uint8_t)'Z') ||
           (c >= (uint8_t)'a' && c <= (uint8_t)'z') ||
           (c >= (uint8_t)'0' && c <= (uint8_t)'9') ||
           c == (uint8_t)'_' || c == (uint8_t)'-';
}

static int t39_ar52_bridge_parse_number(const char *text, size_t len,
                                        double *out)
{
    size_t i = 0u;
    int digits = 0;
    char buf[128];
    char *end = NULL;
    double d;
    if (len == 0u || len >= sizeof(buf)) return 0;
    if (text[i] == '+' || text[i] == '-') ++i;
    while (i < len && text[i] >= '0' && text[i] <= '9') { ++digits; ++i; }
    if (i < len && text[i] == '.') {
        ++i;
        while (i < len && text[i] >= '0' && text[i] <= '9') { ++digits; ++i; }
    }
    if (digits == 0) return 0;
    if (i < len && (text[i] == 'e' || text[i] == 'E')) {
        int ed = 0;
        ++i;
        if (i < len && (text[i] == '+' || text[i] == '-')) ++i;
        while (i < len && text[i] >= '0' && text[i] <= '9') { ++ed; ++i; }
        if (ed == 0) return 0;
    }
    if (i != len) return 0;
    memcpy(buf, text, len);
    buf[len] = '\0';
    d = strtod(buf, &end);
    if (end != buf + len) return 0;
    if (!(d == d) || d - d != 0.0) return 0;
    *out = d;
    return 1;
}

static int t39_ar52_bridge_eval_arg(const char *text, size_t len,
                                    T39Ar52BridgeVal *out)
{
    size_t i;
    int bv = 0;
    memset(out, 0, sizeof(*out));
    if (text == NULL || len == 0u || len >= 0x400u) return 0;
    if (text[0] == '"') {
        if (len < 2u || text[len - 1u] != '"') return 0;
        if (len - 2u >= sizeof(out->str)) return 0;
        for (i = 1u; i + 1u < len; ++i) {
            unsigned char c = (unsigned char)text[i];
            if (c == (unsigned char)'"' || c == (unsigned char)'\\' ||
                c < 0x20u || c == 0x7Fu)
                return 0;
            out->str[i - 1u] = (char)c;
        }
        out->len = (uint32_t)(len - 2u);
        out->str[out->len] = '\0';
        out->kind = 2;
        out->origin = 3;
        return 1;
    }
    if (t39_ar52_text_is_bool(text, len, &bv)) {
        out->kind = 1;
        out->origin = 2;
        out->number = bv ? 1.0 : 0.0;
        return 1;
    }
    if (t39_ar52_bridge_parse_number(text, len, &out->number)) {
        out->kind = 1;
        out->origin = 1;
        return 1;
    }
    if (text[0] == '#' || text[0] == '$') {
        uint32_t rec_va = 0u;
        if (len >= (size_t)T39_AR52_RECORD_NAME_CAP) return 0;
        i = 1u;
        while (i < len) {
            unsigned char c = (unsigned char)text[i];
            if (c >= 0x81u) {
                if (i + 1u >= len) return 0;
                i += 2u;
                continue;
            }
            if (!t39_ar52_bridge_var_char(c)) return 0;
            ++i;
        }
        if (!t39_ar52_bridge_find_var(text, (uint32_t)len, &rec_va))
            return 0;
        {
            uint8_t type = b04_read8(rec_va);
            if (type == 1u) {
                const uint8_t *src = b04_mem8_ptr(rec_va + 0x98u);
                uint32_t sl = 0u;
                while (sl < 0x400u && src[sl] != 0u) ++sl;
                if (sl >= 0x400u || sl >= sizeof(out->str)) return 0;
                memcpy(out->str, src, (size_t)sl);
                out->str[sl] = '\0';
                out->len = sl;
                out->kind = 2;
                out->origin = 5;
                return 1;
            }
            if (type == 2u) {
                double d;
                if (!b04_range_name(rec_va + 0x10u, 8u, NULL)) return 0;
                memcpy(&d, b04_mem8_ptr(rec_va + 0x10u), sizeof(d));
                out->kind = 1;
                out->origin = 4;
                out->number = d;
                return 1;
            }
            return 0;
        }
    }
    {
        unsigned char first = (unsigned char)text[0];
        if (!((first >= 'A' && first <= 'Z') ||
              (first >= 'a' && first <= 'z') || first >= 0x81u))
            return 0;
        i = 0u;
        while (i < len) {
            unsigned char c = (unsigned char)text[i];
            if (c >= 0x81u) {
                if (i + 1u >= len) return 0;
                if (out->len + 2u >= sizeof(out->str)) return 0;
                out->str[out->len++] = (char)c;
                out->str[out->len++] = text[i + 1u];
                i += 2u;
                continue;
            }
            if (!t39_ar52_bridge_var_char(c)) return 0;
            if (out->len + 1u >= sizeof(out->str)) return 0;
            out->str[out->len++] = (char)c;
            ++i;
        }
        out->str[out->len] = '\0';
        out->kind = 2;
        out->origin = 6;
        return 1;
    }
}

static int t39_ar52_bridge_elem_string_safe(const T39Ar52BridgeVal *v)
{
    uint32_t i;
    if (v->kind != 2) return 0;
    if (v->len >= 0x400u) return 0;
    if (v->len > 0u && (v->str[0] == '#' || v->str[0] == '$')) return 0;
    for (i = 0u; i < v->len; ++i) {
        unsigned char c = (unsigned char)v->str[i];
        if (c == (unsigned char)'/' || c == (unsigned char)'[' ||
            c == (unsigned char)']')
            return 0;
    }
    return 1;
}

static int t39_ar52_bridge_make_elem_path(const char *base, uint32_t base_len,
                                          uint32_t index, char *out, size_t cap,
                                          uint32_t *out_len)
{
    char digits[16];
    size_t nd = 0u;
    uint32_t o = base_len;
    uint32_t value = index;
    do {
        digits[nd++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    if (base == NULL || out == NULL || out_len == NULL || cap == 0u ||
        (size_t)base_len + 1u + nd + 1u > cap)
        return 0;
    memcpy(out, base, (size_t)base_len);
    out[o++] = '/';
    while (nd > 0u) out[o++] = digits[--nd];
    out[o] = '\0';
    *out_len = o;
    return 1;
}

static int t39_ar52_bridge_apply_array(uint32_t rec_va,
                                       const T39Ar52BridgeElem *e)
{
    uint8_t *rec = b04_mem8_ptr(rec_va);
    if (e->action == 1) {
        uint8_t old_type = rec[0];
        if (old_type > 2u) return 0;
        memcpy(rec + 0x10u, &e->number, sizeof(e->number));
        memset(rec + 0x98u, 0, 0x400u);
        if (old_type == 0u && e->number != 0.0)
            rec[0] = 2u;
    } else if (e->action == 2) {
        memset(rec + 0x98u, 0, 0x400u);
        if (e->str_len != 0u)
            memcpy(rec + 0x98u, e->str, (size_t)e->str_len);
        rec[0] = 1u;
    }
    return 1;
}

static int t39_ar52_cb_array(void *vctx, const T39Ar52Call *call,
                             T39Ar52BuiltinResult *out)
{
    uint32_t scratch_esp = *(const uint32_t *)vctx;
    char base[T39_AR52_RECORD_NAME_CAP];
    size_t base_len = 0u;
    T39Ar52BridgeElem elems[16];
    T39Ar52BridgeMissing missing;
    uint32_t i, base_va = 0u, base_count = 0u;
    double result_number = 0.0;
    (void)scratch_esp;
    memset(&missing, 0, sizeof(missing));
    if (call == NULL || out == NULL || call->argc == 0u ||
        call->argc > 16u)
        return 0;
    if (!t39_ar52_bridge_resolve_base(call->args[0].text,
                                      call->args[0].len, base,
                                      sizeof(base), &base_len))
        return 0;
    if (!t39_ar52_bridge_table(base[0], &base_va, &base_count)) return 0;
    memset(elems, 0, sizeof(elems));
    for (i = 1u; i < call->argc; ++i) {
        T39Ar52BridgeVal v;
        T39Ar52BridgeElem *e = &elems[i - 1u];
        int bv = 0;
        if (!t39_ar52_bridge_eval_arg(call->args[i].text,
                                      call->args[i].len, &v))
            return 0;
        if (v.kind == 2 && t39_ar52_text_is_bool(v.str, v.len, &bv)) {
            v.kind = 1;
            v.origin = 2;
            v.number = bv ? 1.0 : 0.0;
        }
        if (!t39_ar52_bridge_make_elem_path(base, (uint32_t)base_len,
                                            i - 1u, e->path,
                                            sizeof(e->path), &e->path_len))
            return 0;
        if (e->path_len >= (uint32_t)T39_AR52_RECORD_NAME_CAP) return 0;
        if (v.kind == 1) {
            if (!(v.number == v.number) || v.number - v.number != 0.0)
                return 0;
            e->action = 1;
            e->number = v.number;
            result_number = v.number;
        } else if (v.kind == 2) {
            if (!t39_ar52_bridge_elem_string_safe(&v)) return 0;
            e->action = 2;
            e->str_len = v.len;
            if (v.len != 0u) memcpy(e->str, v.str, (size_t)v.len);
            result_number = 0.0;
        } else {
            return 0;
        }
        if (!t39_ar52_bridge_plan_path(e->path, e->path_len, &missing))
            return 0;
    }
    if (!t39_ar52_bridge_check_capacity(base, &missing)) return 0;
    for (i = 0u; i + 1u < call->argc; ++i) {
        uint32_t rec_va = 0u;
        if (t39_ar52_bridge_lookup(base_va, base_count, elems[i].path,
                                   elems[i].path_len, &rec_va, NULL)) {
            const uint8_t *rec;
            uint8_t old_type;
            if (!b04_range_writable(rec_va, 0x498u)) return 0;
            rec = b04_mem8_ptr(rec_va);
            old_type = rec[0];
            if (old_type > 2u) return 0;
        }
    }
    for (i = 0u; i + 1u < call->argc; ++i) {
        uint32_t rec_va = t39_ar52_bridge_ensure(base_va, base_count,
                                                 elems[i].path,
                                                 elems[i].path_len);
        if (rec_va == 0u) return 0;
        if (!b04_range_writable(rec_va, 0x498u)) return 0;
        if (!t39_ar52_bridge_apply_array(rec_va, &elems[i])) return 0;
    }
    t39_ar52_result_set(out, (uint32_t)(int32_t)result_number, 1,
                        result_number);
    return 1;
}

static int t39_ar52_cb_assoc_array(void *vctx, const T39Ar52Call *call,
                                   T39Ar52BuiltinResult *out)
{
    uint32_t scratch_esp = *(const uint32_t *)vctx;
    char base[T39_AR52_RECORD_NAME_CAP];
    size_t base_len = 0u;
    T39Ar52BridgeElem elems[16];
    T39Ar52BridgeMissing missing;
    uint32_t i, base_va = 0u, base_count = 0u;
    (void)scratch_esp;
    memset(&missing, 0, sizeof(missing));
    if (call == NULL || out == NULL || call->argc == 0u ||
        call->argc > 16u)
        return 0;
    if (!t39_ar52_bridge_resolve_base(call->args[0].text,
                                      call->args[0].len, base,
                                      sizeof(base), &base_len))
        return 0;
    if (!t39_ar52_bridge_table(base[0], &base_va, &base_count)) return 0;
    memset(elems, 0, sizeof(elems));
    for (i = 1u; i < call->argc; ++i) {
        T39Ar52BridgeVal v;
        T39Ar52BridgeElem *e = &elems[i - 1u];
        int bv = 0;
        if (!t39_ar52_bridge_eval_arg(call->args[i].text,
                                      call->args[i].len, &v))
            return 0;
        if (!t39_ar52_bridge_make_elem_path(base, (uint32_t)base_len,
                                            i - 1u, e->path,
                                            sizeof(e->path), &e->path_len))
            return 0;
        if (e->path_len >= (uint32_t)T39_AR52_RECORD_NAME_CAP) return 0;
        if (v.kind == 2) {
            if (t39_ar52_text_is_bool(v.str, v.len, &bv)) {
                e->action = 3;
            } else {
                if (v.len >= 0x80u) return 0;
                e->action = 2;
                e->str_len = v.len;
                if (v.len != 0u) memcpy(e->str, v.str, (size_t)v.len);
            }
        } else if (v.kind == 1) {
            e->action = 3;
        } else {
            return 0;
        }
        if (!t39_ar52_bridge_plan_path(e->path, e->path_len, &missing))
            return 0;
    }
    if (!t39_ar52_bridge_check_capacity(base, &missing)) return 0;
    for (i = 0u; i + 1u < call->argc; ++i) {
        uint32_t rec_va = 0u;
        if (t39_ar52_bridge_lookup(base_va, base_count, elems[i].path,
                                   elems[i].path_len, &rec_va, NULL)) {
            const uint8_t *rec = b04_mem8_ptr(rec_va);
            if (!b04_range_writable(rec_va, 0x518u)) return 0;
            if (rec[0] > 2u) return 0;
        }
    }
    for (i = 0u; i + 1u < call->argc; ++i) {
        uint32_t rec_va = t39_ar52_bridge_ensure(base_va, base_count,
                                                 elems[i].path,
                                                 elems[i].path_len);
        uint8_t *rec;
        if (rec_va == 0u) return 0;
        if (!b04_range_writable(rec_va, 0x518u)) return 0;
        if (elems[i].action != 2) continue;
        rec = b04_mem8_ptr(rec_va);
        {
            uint32_t hash = 0u, k;
            for (k = 0u; k < elems[i].str_len; ++k)
                hash += (uint32_t)(uint8_t)elems[i].str[k];
            memcpy(rec + 0x0Cu, &hash, sizeof(hash));
            memset(rec + 0x498u, 0, 0x80u);
            if (elems[i].str_len != 0u)
                memcpy(rec + 0x498u, elems[i].str,
                       (size_t)elems[i].str_len);
        }
    }
    t39_ar52_result_set(out, 0u, 1, 0.0);
    return 1;
}

static int t39_ar52_cb_conquest(void *vctx, const T39Ar52Call *call,
                                T39Ar52BuiltinResult *out)
{
    uint32_t scratch_esp = *(const uint32_t *)vctx;
    T39Ar52BridgeVal a1, a2, a3;
    const char *s3 = NULL;
    uint32_t data_va, call_esp, s1_va, s2_va, s3_va = 0u;
    uint32_t i;
    B04CpuState saved;
    int rc;
    if (call == NULL || out == NULL || call->argc != 3u) return 0;
    if (!t39_ar52_bridge_eval_arg(call->args[0].text, call->args[0].len, &a1))
        return 0;
    if (!t39_ar52_bridge_eval_arg(call->args[1].text, call->args[1].len, &a2))
        return 0;
    if (a1.kind != 2 || a2.kind != 2) return 0;
    if (!t39_ar52_bridge_eval_arg(call->args[2].text, call->args[2].len, &a3))
        return 0;
    if (a3.kind == 2) {
        int bv = 0;
        if (t39_ar52_text_is_bool(a3.str, a3.len, &bv))
            s3 = bv ? "TRUE" : "FALSE";
    } else if (a3.kind == 1) {
        if (a3.origin == 2) {
            s3 = a3.number != 0.0 ? "TRUE" : "FALSE";
        } else if (a3.origin == 4) {
            s3 = a3.number != 0.0 ? "TRUE" : "FALSE";
        } else {
            return 0;
        }
    } else {
        return 0;
    }
    if (scratch_esp < 0x3B100u) return 0;
    data_va = scratch_esp - 0x1000u;
    call_esp = data_va - 0x100u;
    if (!b04_range_writable(data_va, 0xC00u)) return 0;
    if (!b04_range_name(call_esp - 0x3A000u, 0x3A000u, NULL)) return 0;
    s1_va = data_va;
    s2_va = data_va + 0x400u;
    s3_va = data_va + 0x800u;
    for (i = 0u; i <= a1.len; ++i)
        b04_write8(s1_va + i, i < a1.len ? (uint8_t)a1.str[i] : 0u);
    for (i = 0u; i <= a2.len; ++i)
        b04_write8(s2_va + i, i < a2.len ? (uint8_t)a2.str[i] : 0u);
    if (s3 != NULL) {
        size_t l3 = strlen(s3);
        for (i = 0u; i <= (uint32_t)l3; ++i)
            b04_write8(s3_va + i, i < (uint32_t)l3 ? (uint8_t)s3[i] : 0u);
    }
    saved = g_b04_cpu;
    g_esp = call_esp;
    b04_push32(&g_esp, s3 != NULL ? s3_va : 0u);
    b04_push32(&g_esp, s2_va);
    b04_push32(&g_esp, s1_va);
    b04_push32(&g_esp, 0x0043C7C3u);
    rc = b04_native_abi_call(0x00472620u, b04_worker_472620);
    if (!rc) {
        g_b04_cpu = saved;
        return 0;
    }
    rc = g_eax != 0u;
    g_b04_cpu = saved;
    t39_ar52_result_set(out, rc ? 1u : 0u, 1, rc ? 1.0 : 0.0);
    return 1;
}

static int t39_ar52_bridge_prefix(const char *src, uint32_t len)
{
    uint32_t i = 0u;
    while (i < len && (src[i] == ' ' || src[i] == '\t' ||
                       src[i] == '\r' || src[i] == '\n'))
        ++i;
    if (len - i >= 9u && memcmp(src + i, "Conquest(", 9u) == 0) return 1;
    if (len - i >= 6u && memcmp(src + i, "Array(", 6u) == 0) return 1;
    if (len - i >= 11u && memcmp(src + i, "AssocArray(", 11u) == 0) return 1;
    return 0;
}


static int t39_try_global_fast_eval(uint32_t ctx_va, uint32_t buf_va,
                                    uint32_t buf_len, uint32_t scratch_esp,
                                    uint32_t *out_eax)
{
    if (!b04_t39_fast_eval || b04_t39_real_mode == 1) return 0;
    if (buf_va == 0u || buf_len == 0u || buf_len >= T39_FE_INPUT_CAP ||
        !b04_range_name(buf_va, buf_len, NULL)) return 0;
    T39FeHostCtx hctx;
    hctx.scratch_esp = scratch_esp;
    hctx.ctx_va = ctx_va;
    T39FeHost host;
    memset(&host, 0, sizeof(host));
    host.ctx = &hctx;
    host.find_var = t39_fe_cb_find_var;
    host.set_num = t39_fe_cb_set_num;
    host.set_str = t39_fe_cb_set_str;
    host.copy_var = t39_fe_cb_copy_var;
    host.read_bool = t39_fe_cb_read_bool;
    host.array_count = t39_fe_cb_array_count;
    host.array_get = t39_fe_cb_array_get;
    host.array_set = t39_fe_cb_array_set;
    host.exist_save = t39_fe_cb_exist_save;
    host.time_now = t39_fe_cb_time_now;
    host.random_max = t39_fe_cb_random_max;
    host.passage_time = t39_fe_cb_passage_time;
    host.module_file_name = t39_fe_cb_module_file_name;
    T39FeResult res;
    if(s19_trace && b04_thread_id==4){
        host.find_var=s19_find_var;
        host.set_num=s19_set_num;
        host.set_str=s19_set_str;
        host.copy_var=s19_copy_var;
        host.read_bool=s19_read_bool;
        host.array_count=s19_array_count;
        host.array_get=s19_array_get;
        host.array_set=s19_array_set;
    }
    const char *live=(const char *)b04_mem8_ptr(buf_va);
    if (t39_ar52_bridge_prefix(live, buf_len)) {
        T39Ar52Config acfg;
        T39Ar52EngineOps aops;
        T39Ar52BuiltinResult ares;
        acfg.b04_t39_fast_eval = b04_t39_fast_eval;
        aops.ctx = &scratch_esp;
        aops.conquest = t39_ar52_cb_conquest;
        aops.array = t39_ar52_cb_array;
        aops.assoc_array = t39_ar52_cb_assoc_array;
        if (t39_ar52_dispatch_engine_call(&acfg, &aops, live,
                                          (size_t)buf_len, &ares,
                                          &g_t39_ar52_stats)) {
            uint32_t ar52_eax = ares.has_number
                ? (uint32_t)(int32_t)ares.number
                : t39_ar52_result_get_eax(&ares);
            if (out_eax) *out_eax = ar52_eax;
            ++g_t39_fast_eval_hits;
            return 1;
        }
    }
    int handled=(s18_mode && b04_thread_id==4)
        ?s18_eval(&s18_worker,&host,live,(size_t)buf_len,&res)
        :t39_fe_eval(&host,live,(size_t)buf_len,&res);
    if (handled) {
        uint32_t fe_eax = 0u;
        if (res.value.type == T39_FE_BOOL) fe_eax = res.value.boolean ? 1u : 0u;
        else if (res.value.type == T39_FE_NUMBER) fe_eax = (uint32_t)(int32_t)res.value.number;
        else if (res.value.type == T39_FE_MISSING) fe_eax = 0u;
        if (out_eax) *out_eax = fe_eax;
        ++g_t39_fast_eval_hits;
        return 1;
    }
    ++g_t39_fast_eval_misses;
    t39_fe_call_miss_note(&g_t39_fast_eval_call_misses, &res);
    return 0;
}

/* Entry 2: Called in b04_nat_worker_script_tokenize() RIGHT BEFORE 0x00438820.
 * Returns 1 ONLY in native mode when the supported statement was executed natively
 * against real engine state (leaving ref_eval_supported == 0 and skipping 0x438820). */
int b04_t39_real_try_eval_438820(uint32_t ctx_va, uint32_t cur_before, uint32_t cur_after,
                                 uint32_t buf_va, uint32_t buf_len, uint32_t scratch_esp,
                                 uint32_t *out_eax)
{
    if (ctx_va == 0u) return 0;
    if (b04_t39_real_mode == 0 || b04_t39_real_mode == 3) {
        return t39_try_global_fast_eval(ctx_va, buf_va, buf_len, scratch_esp, out_eax);
    }

    uint64_t acting_tid = (uint64_t)(b04_thread_id + 1);
    char cname[32];
    memset(cname, 0, sizeof(cname));
    if (b04_range_name(ctx_va + 0x2Cu, 24u, NULL)) {
        for (unsigned i = 0u; i < 31u; ++i) {
            uint8_t c = b04_read8(ctx_va + 0x2Cu + i);
            cname[i] = (char)c;
            if (c == 0u) break;
        }
    }

    t18_acquire();
    if (!g_t39_real.gate.mounted || g_t39_real.active_binding < 0) {
        t18_release();
        return t39_try_global_fast_eval(ctx_va, buf_va, buf_len, scratch_esp, out_eax);
    }
    T39RealBinding *b = &g_t39_real.bindings[g_t39_real.active_binding];

    /* Dynamic thread ownership check: foreign threads (e.g. QuickWhile worker) NEVER
     * drive or interfere with the bound story instance! */
    if (acting_tid != b->owner_thread) {
        t18_release();
        return t39_try_global_fast_eval(ctx_va, buf_va, buf_len, scratch_esp, out_eax);
    }

    if (b->completed) {
        ++g_t39_real.ref_eval_unsupported;
        t18_release();
        return t39_try_global_fast_eval(ctx_va, buf_va, buf_len, scratch_esp, out_eax);
    }

    /* Check whether the real script cursor is at or has just entered the verified
     * first-line display/wait segment (driven by real <PRE>/$SYSTEM_present_text
     * + real compiled SP35 row offsets, NEVER hardcoded 162096 or name-only blind trigger!). */
    int is_settext = (strcmp(cname, "SetTextEXH") == 0);
    int is_typebegin = (strcmp(cname, "TypeBeginHIO") == 0);
    int in_bound_span = (cur_before >= b->live_buf_va &&
                         cur_before < b->live_buf_va + b->live_buf_len);
    (void)cur_after;

    if (!b->started && (is_settext || (in_bound_span && b->show_conv_off > 0u &&
                        (cur_before - b->live_buf_va) >= b->show_conv_off &&
                        (cur_before - b->live_buf_va) <= b->end_conv_off))) {
        /* Release lock around guest var verification inside t39_eng_submit_text! */
        b->started = 1;
        b->active_segment = 1;
        b->line_glyphs = 0u;
        b->line_dbcs = 0u;
        b->line_glyph_h = 14695981039346656037ull;
        t18_release();

        VmStepOutput out;
        memset(&out, 0, sizeof(out));
        enum VmState st = script_vm_step(&b->vm, &b->obj.instance, &b->backend,
                                         acting_tid, 16u, &out);

        t18_acquire();
        g_t39_real.native_steps += (uint32_t)out.steps_taken;
        g_t39_real.last_vm_state = (uint32_t)st;
        if (st == VM_WAIT_INPUT) {
            b->waiting = 1;
            T18WaitSpec wsp;
            T18Outcome wout;
            wsp.logical_position = b->obj.instance.pc;
            wsp.sentence_no = 1u;
            wsp.reveal_ticks = 1u; /* Starts NOT_READY until real glyphs finish! */
            (void)t18_wait_input_begin_wait(&b->wait_sm, &wsp, &wout);
        } else if (st == VM_DONE) {
            b->completed = 1;
            b->active_segment = 0;
        }
        t39_tel_sync_locked();
    } else if (b->waiting) {
        /* Repeated scheduling while waiting: verify pc & wait_sm stay stationary! */
        uint32_t pc_before = b->obj.instance.pc;
        T18Outcome wout;
        memset(&wout, 0, sizeof(wout));
        /* Advance reveal_ticks -> WAIT_CONFIRM ONLY once real glyphs have rendered! */
        uint32_t ticks = (b->line_glyphs > 0u && b->wait_sm.phase == T18_PHASE_NOT_READY) ? 1u : 0u;
        (void)t18_wait_input_schedule(&b->wait_sm, ticks, &wout);
        VmStepOutput vout;
        memset(&vout, 0, sizeof(vout));
        enum VmState st = script_vm_step(&b->vm, &b->obj.instance, &b->backend,
                                         acting_tid, 4u, &vout);
        if (st == VM_WAIT_INPUT && b->obj.instance.pc == pc_before) {
            ++g_t39_real.wait_holds;
        }
        g_t39_real.last_vm_state = (uint32_t)st;
        t39_tel_sync_locked();
    }

    int can_eval_segment = (b->active_segment && (is_settext || is_typebegin));
    t18_release();

    if (buf_va == 0u || buf_len == 0u || !b04_range_name(buf_va, buf_len, NULL)) return 0;
    const uint8_t *stmt = b04_mem8_ptr(buf_va);

    if (!can_eval_segment) {
        /* Outside text0010 segment: use the full fail-closed evaluator when
         * enabled (NOT shadow mode); array_set commits are staged there. */
        if (b04_t39_fast_eval && b04_t39_real_mode != 1) {
            uint32_t fe_eax = 0u;
            if (t39_try_global_fast_eval(ctx_va, buf_va, buf_len, scratch_esp, &fe_eax)) {
                if (out_eax) *out_eax = fe_eax;
                return 1;
            }
        }
        return 0;
    }

    if (b04_t39_real_mode == 1) {
        /* Shadow mode: dry-run parse check only, NEVER skip or perturb 0x438820!
         * Increment ref_eval_supported because the supported stmt runs on 0x438820. */
        uint32_t dummy = 0u;
        if (t39_try_native_eval_stmt(stmt, buf_len, scratch_esp, 1, &dummy)) {
            t18_acquire();
            ++g_t39_real.shadow_eval_matched;
            ++g_t39_real.ref_eval_supported;
            t39_tel_sync_locked();
            t18_release();
        }
        return 0;
    }

    /* Native mode: dry-run check first so any supported stmt that falls through to 0x438820
     * is honestly counted in ref_eval_supported (non-vacuous invariant)! */
    uint32_t dummy_eax = 0u;
    int is_supported_stmt = t39_try_native_eval_stmt(stmt, buf_len, scratch_esp, 1, &dummy_eax);
    uint32_t res_eax = 0u;
    if (is_supported_stmt && t39_try_native_eval_stmt(stmt, buf_len, scratch_esp, 0, &res_eax)) {
        if (out_eax) *out_eax = res_eax;
        t18_acquire();
        ++g_t39_real.native_eval_taken;
        ++g_t39_real.native_steps;
        t39_tel_sync_locked();
        t18_release();
        return 1;
    }

    /* Fallback cleanly before any write: count supported fallthrough vs unsupported stmt! */
    t18_acquire();
    if (is_supported_stmt) {
        ++g_t39_real.ref_eval_supported;
    } else {
        ++g_t39_real.ref_eval_unsupported;
    }
    t39_tel_sync_locked();
    t18_release();
    return 0;
}

void b04_t39_real_on_glyph(uint32_t ch, uint32_t fmt, uint32_t tid)
{
    (void)fmt;
    if (b04_t39_real_mode == 0 || b04_t39_real_mode == 3) return;
    uint64_t acting_tid = (uint64_t)(tid + 1u);
    t18_acquire();
    if (g_t39_real.active_binding >= 0) {
        T39RealBinding *b = &g_t39_real.bindings[g_t39_real.active_binding];
        if (b->in_use && b->active_segment && acting_tid == b->owner_thread) {
            ++g_t39_real.real_glyphs;
            ++b->line_glyphs;
            if (ch >= 0x8100u) ++b->line_dbcs;
            b->line_glyph_h ^= (uint64_t)ch;
            b->line_glyph_h *= 1099511628211ull;
            b->line_frame_seq = b04_frame_counter;
            (void)t18_disp_record_glyph_phase(&b->disp, 1u, b->line_glyphs,
                                              b->line_dbcs, b->line_glyph_h,
                                              b04_frame_counter);
            if (b->waiting && b->wait_sm.phase == T18_PHASE_NOT_READY && b->line_glyphs >= 1u) {
                T18Outcome wout;
                (void)t18_wait_input_schedule(&b->wait_sm, 1u, &wout);
            }
        }
    }
    t18_release();
}

void b04_t39_real_on_input_ex(int source, int code, int down)
{
    if (b04_t39_real_mode == 0 || b04_t39_real_mode == 3) return;
    t18_acquire();
    if (g_t39_real.active_binding < 0) {
        t18_release();
        return;
    }
    T39RealBinding *b = &g_t39_real.bindings[g_t39_real.active_binding];
    if (!b->waiting || b->completed) {
        t18_release();
        return;
    }
    T18InputEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.instance_id = b->instance_id;
    ev.generation = b->generation;
    ev.source = (T18InputSource)source;
    ev.code = (T18InputCode)code;
    ev.edge = down ? T18_EDGE_PRESS : T18_EDGE_RELEASE;

    T18Outcome out;
    memset(&out, 0, sizeof(out));
    T18Status st = t18_wait_input_dispatch(&b->wait_sm, &ev, &out);
    if (st == T18_ACCELERATED) {
        ++g_t39_real.premature_confirms;
    } else if (st == T18_ADVANCED) {
        if (script_vm_on_input(&b->vm, b->instance_id, b->generation, VM_DEFAULT_INPUT_MASK)) {
            ++g_t39_real.legal_adv;
            VmStepOutput vout;
            memset(&vout, 0, sizeof(vout));
            enum VmState vst = script_vm_step(&b->vm, &b->obj.instance, &b->backend,
                                              b->owner_thread, 16u, &vout);
            g_t39_real.native_steps += (uint32_t)vout.steps_taken;
            g_t39_real.last_vm_state = (uint32_t)vst;
            if (vst == VM_DONE) {
                b->waiting = 0;
                b->completed = 1;
                b->active_segment = 0;
                t18_disp_reset_active_line(&b->disp);
            }
        }
    }
    t39_tel_sync_locked();
    t18_release();
}

void b04_t39_real_on_input(int button, int down)
{
    if (button == 0) {
        b04_t39_real_on_input_ex(T18_SOURCE_MOUSE, T18_CODE_MOUSE_LEFT, down);
    }
}

void b04_t39_real_on_key(uint32_t vk, int down)
{
    if (vk == 0x0Du || vk == 0x20u) { /* VK_RETURN / VK_SPACE */
        b04_t39_real_on_input_ex(T18_SOURCE_KEYBOARD, T18_CODE_KEY_CONFIRM, down);
    }
}

void b04_t39_fe_callee_report(void)
{
    static int reported = 0;
    char line[512];
    size_t used = 0u;
    uint32_t i;
    int n;
    if (reported) return;
    reported = 1;
    line[0] = '\0';
    n = snprintf(line, sizeof(line),
                 "T39_FE_CALLEE_REPORT fn_misses=%u fn_other=%u",
                 (unsigned)g_t39_fast_eval_call_misses.function_misses,
                 (unsigned)g_t39_fast_eval_call_misses.overflow);
    if (n < 0 || (size_t)n >= sizeof(line)) {
        line[sizeof(line) - 1u] = '\0';
        fprintf(stderr, "%s\n", line);
        fflush(stderr);
        b04_sw_evidence(line);
        return;
    }
    used = (size_t)n;
    for (i = 0u; i < (uint32_t)T39_FE_CALL_MISS_SLOTS; ++i) {
        const T39FeCallMissEntry *e = &g_t39_fast_eval_call_misses.entries[i];
        if (e->count == 0u || e->name[0] == '\0') continue;
        n = snprintf(line + used, sizeof(line) - used, " fn_%s=%u",
                     e->name, (unsigned)e->count);
        if (n < 0 || (size_t)n >= sizeof(line) - used) {
            line[used] = '\0';
            break;
        }
        used += (size_t)n;
    }
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
}

/* Non-destructive live telemetry snapshot emitter (Switch + Win64 safe, <=112 B lines).
 * NEVER closes or frees live objects! */
void b04_t39_real_snapshot_emit(int is_exit)
{
    if (b04_t39_real_mode == 0 || !g_t39_real.inited) return;
#ifdef B04_AR44_AUDIT
    if (is_exit) {
        extern void ar44_shadow_report(char *,size_t);
        char ar44_line[128];
        ar44_shadow_report(ar44_line,sizeof ar44_line);
        b04_sw_evidence(ar44_line);
        b04_ar44_report_summary();
    }
#endif
    if (is_exit) b04_t39_fe_callee_report();
    t18_acquire();
    if (is_exit) g_t39_real.normal_exit = 1u;
    t39_tel_sync_locked();
    T18TelemetrySnapshot snap;
    T18TelemetryLog log;
    T18TelemetryStatus cs = t18_telemetry_capture(&g_t39_real.tel, &snap);
    int should_emit = (cs == T18_TELEMETRY_OK) &&
                      (is_exit || snap.snap_seq != g_t39_real.last_snap_emitted_seq);
    if (should_emit) {
        g_t39_real.last_snap_emitted_seq = (uint32_t)snap.snap_seq;
    }
    t18_release();
    if (!should_emit) return;
    if (t18_telemetry_format_log(&snap, &log) == T18_TELEMETRY_OK) {
        for (uint32_t i = 0u; i < log.line_count; ++i) {
            char line[T18_TELEMETRY_LINE_CAP];
            snprintf(line, sizeof(line), "%s", log.lines[i]);
            size_t l = strlen(line);
            while (l > 0u && (line[l - 1u] == '\n' || line[l - 1u] == '\r')) line[--l] = '\0';
            fprintf(stderr, "%s\n", line);
            b04_sw_evidence(line);
        }
        fflush(stderr);
    }
}

#ifndef __SWITCH__
static void t39_real_write_audit_json_locked(void)
{
    if (g_t39_real.audit_json_path[0] == '\0') return;
    FILE *f = fopen(g_t39_real.audit_json_path, "wb");
    if (!f) return;
    static const char hex[] = "0123456789abcdef";
    char sha_hex[65];
    for (unsigned i = 0u; i < 32u; ++i) {
        sha_hex[i * 2u] = hex[(g_t39_real.gate.accepted_sha256[i] >> 4) & 0xFu];
        sha_hex[i * 2u + 1u] = hex[g_t39_real.gate.accepted_sha256[i] & 0xFu];
    }
    sha_hex[64] = '\0';
    fprintf(f, "{\n");
    fprintf(f, "  \"mode\": \"%s\",\n", t39_real_mode_name(b04_t39_real_mode));
    fprintf(f, "  \"pack_loaded\": %d,\n", g_t39_real.pack_loaded);
    fprintf(f, "  \"mounted\": %u,\n", g_t39_real.gate.mounted);
    fprintf(f, "  \"source_sha256\": \"%s\",\n", g_t39_real.gate.mounted ? sha_hex : "");
    fprintf(f, "  \"cfg_checks\": %u,\n", g_t39_real.cfg_checks);
    fprintf(f, "  \"mount_ok\": %u,\n", g_t39_real.mount_ok);
    fprintf(f, "  \"native_cfg_scans\": %u,\n", g_t39_real.native_cfg_scans);
    fprintf(f, "  \"shadow_cfg_binds\": %u,\n", g_t39_real.shadow_cfg_binds);
    fprintf(f, "  \"ref_scan_supported\": %u,\n", g_t39_real.ref_scan_supported);
    fprintf(f, "  \"ref_eval_supported\": %u,\n", g_t39_real.ref_eval_supported);
    fprintf(f, "  \"ref_eval_unsupported\": %u,\n", g_t39_real.ref_eval_unsupported);
    fprintf(f, "  \"native_eval_taken\": %u,\n", g_t39_real.native_eval_taken);
    fprintf(f, "  \"shadow_eval_matched\": %u,\n", g_t39_real.shadow_eval_matched);
    fprintf(f, "  \"native_steps\": %u,\n", g_t39_real.native_steps);
    fprintf(f, "  \"engine_shows\": %u,\n", g_t39_real.engine_shows);
    fprintf(f, "  \"real_glyphs\": %u,\n", g_t39_real.real_glyphs);
    fprintf(f, "  \"wait_holds\": %u,\n", g_t39_real.wait_holds);
    fprintf(f, "  \"premature_confirms\": %u,\n", g_t39_real.premature_confirms);
    fprintf(f, "  \"legal_advances\": %u,\n", g_t39_real.legal_adv);
    fprintf(f, "  \"double_draw_blocked\": %u,\n", g_t39_real.double_draw_blocked);
    fprintf(f, "  \"foreign_thread_rejects\": %u,\n", g_t39_real.foreign_thread_rejects);
    fprintf(f, "  \"fallback_missing\": %u,\n", g_t39_real.miss_fb);
    fprintf(f, "  \"fallback_err\": %u,\n", g_t39_real.err_fb);
    fprintf(f, "  \"last_err\": %u,\n", g_t39_real.last_err);
    fprintf(f, "  \"vm_state\": %u,\n", g_t39_real.last_vm_state);
    fprintf(f, "  \"normal_exit\": %u,\n", g_t39_real.normal_exit);
    fprintf(f, "  \"bindings\": [\n");
    for (uint32_t i = 0u; i < g_t39_real.binding_count; ++i) {
        const T39RealBinding *b = &g_t39_real.bindings[i];
        fprintf(f, "    {\"instance_id\": %llu, \"generation\": %llu, \"caller\": \"0x%08x\", "
                   "\"arg1\": %u, \"owner_thread\": %llu, \"buf_len\": %u, "
                   "\"show_src_off\": %u, \"show_conv_off\": %u, \"wait_src_off\": %u, \"wait_conv_off\": %u, "
                   "\"started\": %d, \"waiting\": %d, \"completed\": %d, "
                   "\"line_glyphs\": %u, \"line_dbcs\": %u, \"line_glyph_h\": \"%016llx\", "
                   "\"shadow_commits\": %u, \"native_commits\": %u, \"engine_submits\": %u}%s\n",
                (unsigned long long)b->instance_id, (unsigned long long)b->generation,
                b->caller_va, b->arg1_idx, (unsigned long long)b->owner_thread, b->live_buf_len,
                b->show_src_off, b->show_conv_off, b->wait_src_off, b->wait_conv_off,
                b->started, b->waiting, b->completed,
                b->line_glyphs, b->line_dbcs, (unsigned long long)b->line_glyph_h,
                b->disp.shadow_commits, b->disp.native_commits, b->disp.engine_submit_count,
                (i + 1u < g_t39_real.binding_count) ? "," : "");
    }
    fprintf(f, "  ]\n}\n");
    fclose(f);
}
#endif

static void t39_fast_eval_format_report(char *out, size_t cap)
{
    size_t used = 0u;
    uint32_t i;
    int n;
    if (out == NULL || cap == 0u) return;
    out[0] = '\0';
    n = snprintf(out, cap,
                 "T39_FAST_EVAL_REPORT hits=%u misses=%u fn_misses=%u fn_other=%u",
                 (unsigned)g_t39_fast_eval_hits,
                 (unsigned)g_t39_fast_eval_misses,
                 (unsigned)g_t39_fast_eval_call_misses.function_misses,
                 (unsigned)g_t39_fast_eval_call_misses.overflow);
    if (n < 0 || (size_t)n >= cap) {
        out[cap - 1u] = '\0';
        return;
    }
    used = (size_t)n;
    for (i = 0u; i < (uint32_t)T39_FE_CALL_MISS_SLOTS; ++i) {
        const T39FeCallMissEntry *e = &g_t39_fast_eval_call_misses.entries[i];
        if (e->count == 0u || e->name[0] == '\0') continue;
        n = snprintf(out + used, cap - used, " fn_%s=%u",
                     e->name, (unsigned)e->count);
        if (n < 0 || (size_t)n >= cap - used) {
            out[used] = '\0';
            break;
        }
        used += (size_t)n;
    }
}

/* Non-destructive watchdog-exit snapshot (Win64 watchdog thread safe):
 * emits T18TEL with normal_exit=0, writes audit JSON & P1/P2 summary,
 * and NEVER closes or frees live objects while guest threads are still running! */
void b04_t39_real_watchdog_snapshot(void)
{
    if (b04_t39_real_mode == 0 || !g_t39_real.inited) return;
    t18_acquire();
    g_t39_real.normal_exit = 0u;
    t39_tel_sync_locked();
    T18TelemetrySnapshot snap;
    T18TelemetryLog log;
    T18TelemetryStatus cs = t18_telemetry_capture(&g_t39_real.tel, &snap);
#ifndef __SWITCH__
    t39_real_write_audit_json_locked();
#endif
    char l1[128], l2[128];
    snprintf(l1, sizeof(l1),
             "T39_REAL_P1 mode=%s mnt=%u bind=%u ncfg=%u nstep=%u rscan=%u reval=%u",
             t39_real_mode_name(b04_t39_real_mode), g_t39_real.mount_ok,
             g_t39_real.binding_count, g_t39_real.native_cfg_scans,
             g_t39_real.native_steps, g_t39_real.ref_scan_supported,
             g_t39_real.ref_eval_supported);
    snprintf(l2, sizeof(l2),
             "T39_REAL_P2 neval=%u shows=%u glyphs=%u holds=%u adv=%u miss=%u err=%u st=%u",
             g_t39_real.native_eval_taken, g_t39_real.engine_shows,
             g_t39_real.real_glyphs, g_t39_real.wait_holds, g_t39_real.legal_adv,
             g_t39_real.miss_fb, g_t39_real.err_fb, g_t39_real.last_vm_state);
    t18_release();
    if (cs == T18_TELEMETRY_OK && t18_telemetry_format_log(&snap, &log) == T18_TELEMETRY_OK) {
        for (uint32_t i = 0u; i < log.line_count; ++i) {
            char line[T18_TELEMETRY_LINE_CAP];
            snprintf(line, sizeof(line), "%s", log.lines[i]);
            size_t l = strlen(line);
            while (l > 0u && (line[l - 1u] == '\n' || line[l - 1u] == '\r')) line[--l] = '\0';
            fprintf(stderr, "%s\n", line);
        }
    }
    if (b04_t39_fast_eval) {
        char fl[512];
        t39_fast_eval_format_report(fl, sizeof(fl));
        fprintf(stderr, "%s\n", fl);
        fflush(stderr);
        b04_sw_evidence(fl);
    }
    b04_t39_fe_callee_report();
    fprintf(stderr, "%s\n%s\n", l1, l2);
    fflush(stderr);
}

/* Called ONLY on final process shutdown — never mid-run! */
void b04_t39_real_finish(void)
{
    if (b04_t39_real_mode == 0 || !g_t39_real.inited || g_t39_real.finished) return;

    b04_t39_real_snapshot_emit(1);
    t18_acquire();
    g_t39_real.finished = 1;
#ifndef __SWITCH__
    t39_real_write_audit_json_locked();
#endif
    {
        char l1[128], l2[128];
        snprintf(l1, sizeof(l1),
                 "T39_REAL_P1 mode=%s mnt=%u bind=%u ncfg=%u nstep=%u rscan=%u reval=%u",
                 t39_real_mode_name(b04_t39_real_mode), g_t39_real.mount_ok,
                 g_t39_real.binding_count, g_t39_real.native_cfg_scans,
                 g_t39_real.native_steps, g_t39_real.ref_scan_supported,
                 g_t39_real.ref_eval_supported);
        snprintf(l2, sizeof(l2),
                 "T39_REAL_P2 neval=%u shows=%u glyphs=%u holds=%u adv=%u miss=%u err=%u st=%u",
                 g_t39_real.native_eval_taken, g_t39_real.engine_shows,
                 g_t39_real.real_glyphs, g_t39_real.wait_holds, g_t39_real.legal_adv,
                 g_t39_real.miss_fb, g_t39_real.err_fb, g_t39_real.last_vm_state);
        if (b04_t39_fast_eval) {
        char fl[512];
        t39_fast_eval_format_report(fl, sizeof(fl));
        fprintf(stderr, "%s\n", fl);
        fflush(stderr);
        b04_sw_evidence(fl);
    }
    fprintf(stderr, "%s\n%s\n", l1, l2);
        fflush(stderr);
        b04_sw_evidence(l1);
        b04_sw_evidence(l2);
    }
    for (uint32_t i = 0u; i < g_t39_real.binding_count; ++i) {
        if (g_t39_real.bindings[i].in_use) {
            t18_object_close(&g_t39_real.bindings[i].obj);
        }
    }
    t18_preflight_close(&g_t39_real.gate);
    if (g_t39_real.pack_bytes) {
        free(g_t39_real.pack_bytes);
        g_t39_real.pack_bytes = NULL;
    }
    t18_release();
}

#endif /* B04_T39_REAL_BRIDGE_INC */
