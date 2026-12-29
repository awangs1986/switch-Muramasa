/* Stage 34 glue: only thread 4, only inside the native 0x414690 matcher.
 * The pure plan/gate logic lives in host/s34_gates.h. */
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
#include "s34_gates.h"

static B04CpuState s34_expected_cpu;
static uint32_t s34_verify_pending;

static int s34_context_ok(uint32_t entry_esp, uint32_t p, const uint8_t *base,
                          uint32_t avail, uint32_t len, uint32_t span,
                          const uint8_t *lead, uint32_t mbctype, int mbcs,
                          uint32_t *out_token, uint32_t *out_va,
                          uint32_t *out_size, uint32_t *out_req,
                          uint32_t *out_flags)
{
    T08Stack *st;
    GuestHeapAlloc *a;
    uint64_t stack_end, lead_end;
    uint32_t canvas = 0u;
    /* S34 callers check mode. S43 also uses this pure validator. */
    if (b04_thread_id != 4) return 0;
    if (b04_mem_bookkeeping || g_pc != 0u || g_esp != entry_esp || g_df ||
        !b04_native_leaves_enabled || !b04_nat_gbal_test_ok ||
        t34_gbal_mode == 1u || b04_pc_diag_active || watch_active ||
        startupinfo_watch_active || obj_watch_on || b04_slot_on ||
        !s9_safe() || g_iat_watch_enabled != 2) return 0;
    if (!base || !lead || mbcs < 0 || mbcs > 1 ||
        len < 2u || len > UINT32_MAX - 2u || span != len + 2u ||
        avail < span || p > UINT32_MAX - span) return 0;
    if (mbctype > UINT32_MAX - 0x11Du) return 0;
    st = &t08_stacks[4];
    if (!st->ptr || !st->va || st->size < 0x40u ||
        st->size > UINT32_MAX - st->va) return 0;
    if ((entry_esp & 3u) != 0u || entry_esp < st->va ||
        entry_esp - st->va < 0x40u ||
        entry_esp - st->va > st->size - 0x10u) return 0;
    stack_end = (uint64_t)st->va + (uint64_t)st->size;
    if (p < B04_GUEST_HEAP_BASE ||
        p - B04_GUEST_HEAP_BASE >= B04_GUEST_HEAP_SIZE ||
        span > B04_GUEST_HEAP_SIZE - (p - B04_GUEST_HEAP_BASE)) return 0;
    if (b04_blit_avail(p) < span) return 0;
    if (b04_mem8_ptr(p) != base || b04_mem8_ptr(p + span - 1u) != base + span - 1u)
        return 0;
    if (t14_heap_known(p, span) != base) return 0;
    a = find_alloc_by_guest(p, span);
    if (!a || !a->active || !a->native_ptr || !a->token ||
        a->guest_size < span || p - a->guest_va > a->guest_size - span) return 0;
    if ((uint8_t *)a->native_ptr + (p - a->guest_va) != base) return 0;
    lead_end = (uint64_t)mbctype + 0x1Du + S34_LEAD_BYTES;
    if (lead_end > 0x100000000ull) return 0;
    if (b04_blit_avail(mbctype + 0x1Du) < S34_LEAD_BYTES) return 0;
    if (b04_mem8_ptr(mbctype + 0x1Du) != lead ||
        b04_mem8_ptr(mbctype + 0x11Cu) != lead + S34_LEAD_BYTES - 1u) return 0;
    /* Heap source and PTD lead table must not alias the worker stack, the
     * watched IAT slot, the resident canvas or each other. */
    if (g_iat_watch_slot >= st->va &&
        (uint64_t)g_iat_watch_slot + 4ull <= stack_end) return 0;
#if defined(B04_GPU)
    if (t15_in_blit_capture) return 0;
    canvas = atomic_load_explicit(&b04_t15_resident_va, memory_order_acquire);
#endif
    if (!s34_alias_ok(p, span, mbctype + 0x1Du, st->va, st->size,
                      g_iat_watch_slot, canvas,
#if defined(B04_GPU)
                      T15_CANVAS_BYTES
#else
                      0u
#endif
                      )) return 0;
    if (out_token) *out_token = a->token;
    if (out_va) *out_va = a->guest_va;
    if (out_size) *out_size = a->guest_size;
    if (out_req) *out_req = a->requested_size;
    if (out_flags) *out_flags = a->flags;
    return 1;
}

static int s34_gbal_attempt(uint32_t entry_esp, uint32_t p, uint8_t *base,
                            uint32_t avail, uint32_t len, uint32_t span,
                            const uint8_t *lead, int mbcs, uint32_t mbctype)
{
    uint32_t token = 0u, ava = 0u, asz = 0u, req = 0u, flags = 0u;
    uint32_t result = 0u, gw;
    unsigned gs;
    if (!s34_engine.mode || b04_thread_id != 4) return 0;
    gw = s34_ld32(&s34_engine.gate_word);
    gs = s34_gate_state(gw);
    if (gs == S34_G_UNKNOWN || gs == S34_G_FAILED) {
        s34_plan_clear(&s34_engine);
        return 0;
    }
    if (gs != S34_G_INSIDE || s34_gate_epoch(gw) == 0u) return 0;
    if (!s34_context_ok(entry_esp, p, base, avail, len, span, lead,
                        mbctype, mbcs, &token, &ava, &asz, &req, &flags)) {
        s34_add32(&s34_engine.tried, 1u);
        s34_add32(&s34_engine.guard_rej, 1u);
        return 0;
    }
    if (!s34_plan_hit(&s34_engine, p, base, avail, len, span, lead, mbcs,
                      token, ava, asz, req, flags, entry_esp, &result)) return 0;
    if (s34_engine.mode == 2u) {
        s34_expected_cpu = g_b04_cpu;
        s34_expected_cpu.r_eax = result;
        s34_expected_cpu.r_esp = entry_esp + 4u;
        s34_verify_pending = 1u;
        return 0; /* verify: reference path still runs exactly once */
    }
    if (s34_engine.mode == 1u) {
        b04_write32(entry_esp + 4u, result);
        b04_write32(entry_esp - 4u, S34_RET_TEMP);
        g_eax = result;
        g_esp = entry_esp + 4u;
        return 1;
    }
    return 0;
}

static void s34_gbal_success(uint32_t entry_esp, uint32_t p, const uint8_t *base,
                             uint32_t avail, uint32_t len, uint32_t span,
                             const uint8_t *lead, int mbcs, uint32_t mbctype,
                             uint32_t result)
{
    uint32_t token = 0u, ava = 0u, asz = 0u, req = 0u, flags = 0u, gw;
    unsigned gs;
    if (!s34_engine.mode || b04_thread_id != 4) return;
    gw = s34_ld32(&s34_engine.gate_word);
    gs = s34_gate_state(gw);
    if (gs == S34_G_UNKNOWN || gs == S34_G_FAILED) {
        s34_plan_clear(&s34_engine);
        return;
    }
    if (gs != S34_G_OUTSIDE || s34_gate_epoch(gw) == 0u) return;
    if (!s34_context_ok(entry_esp, p, base, avail, len, span, lead,
                        mbctype, mbcs, &token, &ava, &asz, &req, &flags)) {
        s34_add32(&s34_engine.guard_rej, 1u);
        return;
    }
    /* The result slot is guest stack state; read it only after every mode,
     * thread, gate and full-context guard has passed, never in an argument. */
    {
        uint32_t slot = b04_read32(entry_esp + 4u);
        (void)s34_plan_learn(&s34_engine, p, base, avail, len, span, lead, mbcs,
                             token, ava, asz, req, flags, result, slot);
    }
}

static void s34_after_call(uint32_t entry_esp, int handled)
{
    int extra;
    if (!s34_engine.mode || b04_thread_id != 4 || !s34_verify_pending) return;
    s34_verify_pending = 0u;
    extra = (handled == 1) &&
            memcmp(&s34_expected_cpu, &g_b04_cpu, sizeof(s34_expected_cpu)) == 0;
    (void)s34_verify_finish(&s34_engine, g_eax, g_esp,
                            b04_read32(entry_esp + 4u),
                            b04_read32(entry_esp - 4u), extra);
}

static void s34_start(void)
{
    s34_engine_init(&s34_engine, 0u);
    s34_engine.mode = t14_switch_mode("sdmc:/muramasa/b04-s34.txt", "B04_S34");
    if (s34_engine.mode > 2u) s34_engine.mode = 0u;
    if (s34_engine.mode)
        b04_sw_evidence(s34_engine.mode == 2u ? "S34_GATES mode=verify"
                                              : "S34_GATES mode=native");
}

static void s34_finish(void)
{
    char line[640];
    int n;
    if (!s34_engine.mode) return;
    n = s34_format_end(&s34_engine, line, sizeof(line));
    if (n > 0 && (size_t)n < sizeof(line)) b04_sw_evidence(line);
}
#else
#define s34_start() ((void)0)
#define s34_finish() ((void)0)
#define s34_gate_event(set,valid,changed,tid) ((void)0)
#define s34_gbal_attempt(esp,p,b,a,l,s,ld,m,mt) (0)
#define s34_gbal_success(esp,p,b,a,l,s,ld,m,mt,r) ((void)0)
#define s34_after_call(esp,h) ((void)0)
#endif
