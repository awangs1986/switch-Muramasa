#pragma once
/* Stage 34: exact static plan for pure 0x414690 block matching.
 *
 * Plans are learned only from a real successful original result while the
 * real render gate event is open (SET -> renderer released, OUTSIDE), and are
 * usable only inside the immediately following closed gate generation
 * (RESET -> renderer parked, INSIDE).  The table is private, fixed-size and
 * contains only guest identities/bytes/lead bytes: no host pointer survives.
 * Validation is fail-closed on gate observation, source/allocation identity,
 * stack/watch/alias bounds, content, lookahead, mbcs and the full lead table.
 */
#include <stdint.h>
#include <string.h>
#include <stdio.h>

#ifdef _MSC_VER
#include <windows.h>
#endif

#define S34_PLAN_SLOTS 8u
#define S34_MAX_BYTES 512u
#define S34_LEAD_BYTES 256u
#define S34_BUF_BYTES (S34_MAX_BYTES + 2u)
#define S34_RET_TEMP 0x004146BDu

enum { S34_G_UNKNOWN = 0, S34_G_OUTSIDE = 1, S34_G_INSIDE = 2, S34_G_FAILED = 3 };
enum { S34_REJ_NONE = 0, S34_REJ_GATE, S34_REJ_TID, S34_REJ_CONTEXT,
       S34_REJ_BOUNDS, S34_REJ_ALLOC, S34_REJ_STACK, S34_REJ_WATCH,
       S34_REJ_ALIAS, S34_REJ_LEAD, S34_REJ_MBCS, S34_REJ_CONTENT,
       S34_REJ_LOOKAHEAD, S34_REJ_EPOCH, S34_REJ_REENTRY, S34_REJ_TOO_LONG,
       S34_REJ_SHAPE, S34_REJ_RESULT };

typedef struct {
    /* alloc_token is the allocator/heap handle kind, NOT a unique allocation
     * ID; req/flags/va/size plus live byte/lead/bound checks are all required. */
    uint32_t va, alloc_token, alloc_va, alloc_size, alloc_req, alloc_flags;
    uint32_t len, result_off, epoch; /* len = successful block prefix incl. '}' */
    uint8_t mbcs, lookahead, lookahead2, valid;
    uint8_t bytes[S34_BUF_BYTES];
    uint8_t lead[S34_LEAD_BYTES];
} S34Plan;

typedef struct {
    unsigned mode;                  /* 0 off, 1 native, 2 verify */
    volatile uint32_t gate_word;    /* low 2 bits state, upper 30 bits epoch */
    uint32_t busy;                  /* private thread-4 reentry guard */
    uint32_t next_plan;
    S34Plan plans[S34_PLAN_SLOTS];
    /* counters (only thread 4 updates; finish reads after the walk) */
    volatile uint32_t tried, taken, checked, bad, active;
    volatile uint32_t builds, guard_rej, unlearned, lookup_miss;
    volatile uint32_t rejected, late, unverified, closed_hits;
    volatile uint64_t bytes;
    volatile uint32_t source_epoch;
    uint32_t pred_eax, pred_esp, pred_slot, pred_ret;
    uint32_t pred_entry_epoch, pred_gate_epoch;
} S34Engine;

static inline uint32_t s34_ld32(const volatile uint32_t *p)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedCompareExchange((volatile LONG *)(uintptr_t)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

static inline void s34_st32(volatile uint32_t *p, uint32_t v)
{
#ifdef _MSC_VER
    InterlockedExchange((volatile LONG *)(uintptr_t)p, (LONG)v);
#else
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
#endif
}

static inline uint32_t s34_cas32(volatile uint32_t *p, uint32_t exp, uint32_t val)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedCompareExchange((volatile LONG *)(uintptr_t)p,
                                                (LONG)val, (LONG)exp);
#else
    (void)__atomic_compare_exchange_n(p, &exp, val, 0,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    return exp;
#endif
}

static inline uint64_t s34_ld64(const volatile uint64_t *p)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64 *)(uintptr_t)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

static inline uint32_t s34_add32(volatile uint32_t *p, uint32_t v)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedExchangeAdd((volatile LONG *)(uintptr_t)p, (LONG)v);
#else
    return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static inline uint64_t s34_add64(volatile uint64_t *p, uint64_t v)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedExchangeAdd64((volatile LONG64 *)(uintptr_t)p,
                                              (LONG64)v);
#else
    return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static inline uint32_t s34_gate_state(uint32_t w) { return w & 3u; }
static inline uint32_t s34_gate_epoch(uint32_t w) { return w >> 2; }

static inline int s34_disjoint_range(uint32_t a, uint64_t an,
                                     uint32_t b, uint64_t bn)
{
    uint64_t ae = (uint64_t)a + an;
    uint64_t be = (uint64_t)b + bn;
    return ae <= (uint64_t)b || be <= (uint64_t)a;
}

/* Shared stack/watch/canvas/lead alias check.  Overlap with the registered
 * worker stack, the watched IAT slot, the resident canvas or the PTD lead
 * table rejects takeover before any lookup. */
static inline int s34_alias_ok(uint32_t p, uint32_t span, uint32_t lead_va,
                               uint32_t stack_va, uint32_t stack_size,
                               uint32_t watch_slot, uint32_t canvas_va,
                               uint32_t canvas_size)
{
    uint64_t stack_end, lead_end, watch_end, canvas_end;
    if (span == 0u || p > UINT32_MAX - (span - 1u) ||
        lead_va > UINT32_MAX - (S34_LEAD_BYTES - 1u) ||
        stack_size > UINT32_MAX - stack_va ||
        canvas_size > UINT32_MAX - canvas_va) return 0;
    stack_end = (uint64_t)stack_va + stack_size;
    lead_end = (uint64_t)lead_va + S34_LEAD_BYTES;
    watch_end = (uint64_t)watch_slot + 4ull;
    canvas_end = (uint64_t)canvas_va + canvas_size;
    if (watch_slot >= stack_va && watch_end <= stack_end) return 0;
    if (!s34_disjoint_range(p, span, stack_va, stack_size)) return 0;
    if (!s34_disjoint_range(p, span, lead_va, S34_LEAD_BYTES)) return 0;
    if (!s34_disjoint_range(p, span, watch_slot, 4u)) return 0;
    if (!s34_disjoint_range(lead_va, S34_LEAD_BYTES, stack_va, stack_size)) return 0;
    if (!s34_disjoint_range(lead_va, S34_LEAD_BYTES, watch_slot, 4u)) return 0;
    if (!s34_disjoint_range(stack_va, stack_size, watch_slot, 4u)) return 0;
    if (canvas_va && canvas_size) {
        if (!s34_disjoint_range(p, span, canvas_va, canvas_size)) return 0;
        if (!s34_disjoint_range(lead_va, S34_LEAD_BYTES, canvas_va, canvas_size)) return 0;
        if (!s34_disjoint_range(stack_va, stack_size, canvas_va, canvas_size)) return 0;
    }
    (void)lead_end; (void)canvas_end;
    return 1;
}

static inline void s34_engine_init(S34Engine *e, unsigned mode)
{
    memset(e, 0, sizeof(*e));
    e->mode = mode;
}

static inline void s34_gate_fail(S34Engine *e)
{
    uint32_t old, exp, next;
    uint32_t limit = 0x3FFFFFFFu;
    for (;;) {
        old = s34_ld32(&e->gate_word);
        exp = old;
        next = s34_gate_epoch(old);
        if (s34_gate_state(old) == S34_G_FAILED) return;
        if (next >= limit) next = limit;
        else ++next;
        if (s34_cas32(&e->gate_word, exp, (next << 2) | S34_G_FAILED) == exp)
            return;
    }
}

/* Called from the real SetEvent/ResetEvent path, under the object lock,
 * only for the target render-gate token and only on an actual value change. */
static inline void s34_plan_clear(S34Engine *e)
{
    unsigned i;
    for (i = 0u; i < S34_PLAN_SLOTS; ++i) e->plans[i].valid = 0u;
    e->next_plan = 0u;
}

static inline void s34_gate_edge(S34Engine *e, int set, int valid, int changed,
                                 uint32_t tid)
{
    uint32_t old, exp, state, epoch, target;
    if (!e->mode || !changed) return;
    if (!valid) { s34_gate_fail(e); return; }
    for (;;) {
        old = s34_ld32(&e->gate_word);
        exp = old;
        state = s34_gate_state(old);
        epoch = s34_gate_epoch(old);
        if (state == S34_G_FAILED) return;
        if (epoch >= 0x3FFFFFFEu) { s34_gate_fail(e); return; }
        /* Other guest threads legally Set/Reset the same real gate.  Enter a
         * recoverable UNKNOWN/quarantine segment and advance the epoch so old
         * plans cannot match; never touch the private worker-4 table here. */
        if (tid != 3u) {
            if (s34_cas32(&e->gate_word, exp,
                          ((epoch + 1u) << 2) | S34_G_UNKNOWN) == exp)
                return;
            continue;
        }
        target = set ? S34_G_OUTSIDE : S34_G_INSIDE;
        if (state != S34_G_UNKNOWN && state == target) {
            s34_gate_fail(e);
            return;
        }
        if (s34_cas32(&e->gate_word, exp, ((epoch + 1u) << 2) | target) == exp)
            return;
    }
}

/* Learn one successful prefix ('{' ... matching '}') observed on thread 4
 * while the gate is in a reliable OUTSIDE (open) generation.  The stored plan
 * is only the block prefix plus two lookahead bytes, never the whole script
 * suffix. */
static inline int s34_plan_learn(S34Engine *e, uint32_t va, const uint8_t *base,
                                 uint32_t avail, uint32_t len, uint32_t span,
                                 const uint8_t *lead, int mbcs,
                                 uint32_t alloc_token, uint32_t alloc_va,
                                 uint32_t alloc_size, uint32_t alloc_req,
                                 uint32_t alloc_flags, uint32_t result_va,
                                 uint32_t result_slot)
{
    uint32_t w, state, epoch, off, plen;
    unsigned i;
    S34Plan *slot = NULL;
    if (!e->mode || !base || !lead) return 0;
    if (e->busy) { s34_add32(&e->unverified, 1u); return 0; }
    w = s34_ld32(&e->gate_word);
    state = s34_gate_state(w);
    epoch = s34_gate_epoch(w);
    if (state != S34_G_OUTSIDE || epoch == 0u) return 0;
    if (len < 2u || len > UINT32_MAX - 2u || span != len + 2u ||
        avail < len + 2u || base[len] != 0u ||
        mbcs < 0 || mbcs > 1 || result_va != result_slot ||
        result_va <= va || result_va > UINT32_MAX || alloc_token == 0u) {
        s34_add32(&e->unverified, 1u);
        return 0;
    }
    off = result_va - va;
    if (off > S34_MAX_BYTES - 1u) {
        s34_add32(&e->unverified, 1u);
        return 0;
    }
    plen = off + 1u;
    if (plen < 2u || plen > S34_MAX_BYTES || plen > len ||
        va > UINT32_MAX - (plen + 1u) || avail < plen + 2u ||
        base[0] != '{' || base[off] != '}' ||
        memchr(base, 0, (size_t)plen) != NULL) {
        s34_add32(&e->unverified, 1u);
        return 0;
    }
    e->busy = 1u;
    for (i = 0u; i < S34_PLAN_SLOTS; ++i) {
        S34Plan *p = &e->plans[i];
        if (!p->valid) continue;
        if (p->va == va && p->alloc_token == alloc_token &&
            p->alloc_va == alloc_va && p->alloc_size == alloc_size &&
            p->alloc_req == alloc_req && p->alloc_flags == alloc_flags &&
            p->len == plen && p->mbcs == (uint8_t)mbcs &&
            p->result_off == off &&
            memcmp(p->bytes, base, (size_t)plen + 2u) == 0 &&
            memcmp(p->lead, lead, S34_LEAD_BYTES) == 0) {
            slot = p;
            break;
        }
    }
    if (!slot) {
        for (i = 0u; i < S34_PLAN_SLOTS; ++i) {
            if (!e->plans[i].valid) { slot = &e->plans[i]; break; }
        }
    }
    if (!slot) {
        slot = &e->plans[e->next_plan % S34_PLAN_SLOTS];
        e->next_plan = (e->next_plan + 1u) % S34_PLAN_SLOTS;
    }
    memset(slot, 0, sizeof(*slot));
    slot->va = va;
    slot->alloc_token = alloc_token;
    slot->alloc_va = alloc_va;
    slot->alloc_size = alloc_size;
    slot->alloc_req = alloc_req;
    slot->alloc_flags = alloc_flags;
    slot->len = plen;
    slot->result_off = off;
    slot->epoch = epoch;
    slot->mbcs = (uint8_t)mbcs;
    slot->lookahead = base[plen];
    slot->lookahead2 = base[plen + 1u];
    memcpy(slot->bytes, base, (size_t)plen + 2u);
    memcpy(slot->lead, lead, S34_LEAD_BYTES);
    slot->valid = 1u;
    s34_add32(&e->builds, 1u);
    s34_st32(&e->source_epoch, epoch);
    e->busy = 0u;
    return 1;
}

/* Validate a current object against the private table.  A hit requires:
 * reliable INSIDE gate snapshot, matching thread-4 context (checked by the
 * caller), exact allocation identity, exact successful block prefix + two
 * lookahead bytes, exact mbcs and full lead table, and a plan learned in the
 * immediately preceding OUTSIDE (gate-open) generation.  Anything else
 * returns 0 for fallback. */
static inline int s34_plan_hit(S34Engine *e, uint32_t va, const uint8_t *base,
                               uint32_t avail, uint32_t len, uint32_t span,
                               const uint8_t *lead, int mbcs,
                               uint32_t alloc_token, uint32_t alloc_va,
                               uint32_t alloc_size, uint32_t alloc_req,
                               uint32_t alloc_flags, uint32_t entry_esp,
                               uint32_t *result_out)
{
    uint32_t w, state, epoch, result;
    unsigned i;
    int va_seen = 0, identity = 0, any_valid = 0, stale_seen = 0, bad_seen = 0;
    if (!e->mode) return 0;
    w = s34_ld32(&e->gate_word);
    state = s34_gate_state(w);
    epoch = s34_gate_epoch(w);
    if (state != S34_G_INSIDE || epoch == 0u) {
        if (state != S34_G_INSIDE) s34_add32(&e->closed_hits, 1u);
        return 0;
    }
    if (e->busy) { s34_add32(&e->rejected, 1u); return 0; }
    if (e->mode == 2u && s34_ld32(&e->active) != 0u) {
        s34_add32(&e->rejected, 1u);
        return 0;
    }
    if (!base || !lead || len < 2u || len > UINT32_MAX - 2u ||
        span != len + 2u || avail < len + 2u ||
        mbcs < 0 || mbcs > 1 || alloc_token == 0u) {
        s34_add32(&e->tried, 1u);
        s34_add32(&e->rejected, 1u);
        return 0;
    }
    e->busy = 1u;
    s34_add32(&e->tried, 1u);
    for (i = 0u; i < S34_PLAN_SLOTS; ++i) {
        uint32_t plen;
        S34Plan *p = &e->plans[i];
        if (!p->valid) continue;
        any_valid = 1;
        if (p->va != va) continue;
        va_seen = 1;
        if (p->alloc_token != alloc_token || p->alloc_va != alloc_va ||
            p->alloc_size != alloc_size || p->alloc_req != alloc_req ||
            p->alloc_flags != alloc_flags) continue;
        identity = 1;
        plen = p->len;
        if (plen < 2u || plen > S34_MAX_BYTES || plen > len ||
            va > UINT32_MAX - (plen + 1u) || avail < plen + 2u) {
            bad_seen = 1;
            continue;
        }
        if (p->mbcs != (uint8_t)mbcs || base[len] != 0u ||
            base[plen] != p->lookahead ||
            base[plen + 1u] != p->lookahead2 ||
            memcmp(p->bytes, base, (size_t)plen + 2u) != 0 ||
            memcmp(p->lead, lead, S34_LEAD_BYTES) != 0) {
            bad_seen = 1;
            continue;
        }
        if (p->epoch == 0u || p->epoch >= epoch ||
            p->epoch + 1u != epoch) {
            stale_seen = 1;
            s34_add32(&e->late, 1u);
            continue;
        }
        if (p->result_off != plen - 1u || base[p->result_off] != '}') {
            bad_seen = 1;
            continue;
        }
        result = va + p->result_off;
        if (result < va || result <= va || result > UINT32_MAX) {
            bad_seen = 1;
            continue;
        }
        s34_add32(&e->taken, 1u);
        s34_add64(&e->bytes, (uint64_t)plen + 2u);
        if (e->mode == 2u) {
            e->pred_eax = result;
            e->pred_esp = entry_esp + 4u;
            e->pred_slot = result;
            e->pred_ret = S34_RET_TEMP;
            e->pred_entry_epoch = p->epoch;
            e->pred_gate_epoch = epoch;
            s34_st32(&e->active, 1u);
        }
        e->busy = 0u;
        if (result_out) *result_out = result;
        return 1;
    }
    if (!any_valid) s34_add32(&e->unlearned, 1u);
    else if (!va_seen) s34_add32(&e->lookup_miss, 1u);
    else if (bad_seen || !identity) s34_add32(&e->rejected, 1u);
    else if (!stale_seen) s34_add32(&e->rejected, 1u);
    e->busy = 0u;
    return 0;
}

/* Verify mode: compare the actual original result and slots against the saved
 * prediction.  extra_ok covers the full register snapshot taken by the glue. */
static inline int s34_verify_finish(S34Engine *e, uint32_t actual_eax,
                                    uint32_t actual_esp, uint32_t actual_slot,
                                    uint32_t actual_ret, int extra_ok)
{
    int ok;
    if (!e->mode) return 1;
    if (s34_ld32(&e->active) == 0u) return 1;
    s34_st32(&e->active, 0u);
    s34_add32(&e->checked, 1u);
    ok = extra_ok && actual_eax == e->pred_eax &&
         actual_esp == e->pred_esp &&
         actual_slot == e->pred_slot &&
         actual_ret == e->pred_ret &&
         e->pred_gate_epoch == e->pred_entry_epoch + 1u;
    if (!ok) s34_add32(&e->bad, 1u);
    return ok;
}

/* One-line summary used by the Stage-29-shaped evidence exit.  Returns the
 * snprintf length; the caller must only emit it when it is < cap. */
static inline int s34_format_end(const S34Engine *e, char *buf, size_t cap)
{
    uint32_t w = s34_ld32(&e->gate_word);
    uint32_t unlearned = s34_ld32(&e->unlearned);
    uint32_t lookup = s34_ld32(&e->lookup_miss);
    return snprintf(buf, cap,
        "S34_END mode=%u tried=%u taken=%u checked=%u bad=%u active=%u "
        "built=%u bytes=%llu late=%u unverified=%u guard=%u unlearned=%u "
        "lookup=%u miss=%u rejected=%u closed_hits=%u source_epoch=%u "
        "gate_epoch=%u gate_state=%u",
        e->mode, s34_ld32(&e->tried), s34_ld32(&e->taken),
        s34_ld32(&e->checked), s34_ld32(&e->bad), s34_ld32(&e->active),
        s34_ld32(&e->builds), (unsigned long long)s34_ld64(&e->bytes),
        s34_ld32(&e->late), s34_ld32(&e->unverified),
        s34_ld32(&e->guard_rej), unlearned, lookup, unlearned + lookup,
        s34_ld32(&e->rejected), s34_ld32(&e->closed_hits),
        s34_ld32(&e->source_epoch), s34_gate_epoch(w), s34_gate_state(w));
}
