/* PLANB T28 stage 02: opt-in equivalent fast paths for the startup config
 * lexical scanners (0x474620 config_block and 0x4746F0 config_tokens).
 * Default OFF.  Marker sdmc:/muramasa/b04-t28-config.txt (Switch) or
 * B04_T28_CONFIG (Win64) enables; marker absent runs the original lifted
 * wrappers unchanged.  The fast bodies only replace the pure byte-scan loops
 * while preserving the same guest-memory writes, return values, call order
 * and nested guest calls (the same block-balance / recursive parse entries
 * with the same stack arguments and continuation addresses).  Any input whose
 * whole scan span cannot be resolved before the first side effect falls back
 * to the original wrapper. */
#ifndef B04_T28_CONFIG_INC
#define B04_T28_CONFIG_INC

static int t28_cfg_mode = -1;
static int t28_cfg_banner;
static int t28_cfg_reported;
static volatile uint64_t t28_cfg_tokens_fast_calls;
static volatile uint64_t t28_cfg_tokens_fallbacks;
static volatile uint64_t t28_cfg_blocks_fast_calls;
static volatile uint64_t t28_cfg_blocks_fallbacks;
static volatile uint64_t t28_cfg_token_bytes;
static volatile uint64_t t28_cfg_block_bytes;

static uint64_t t28_cfg_add64(volatile uint64_t *p, uint64_t v)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedExchangeAdd64((volatile LONG64 *)p, (LONG64)v);
#else
    return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static uint64_t t28_cfg_ld64(const volatile uint64_t *p)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64 *)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

#include "t32_scan_runtime.inc"

int b04_t28_cfg_enabled(void)
{
    if (t28_cfg_mode < 0) {
        int on = 0;
#ifdef __SWITCH__
        FILE *f = fopen("sdmc:/muramasa/b04-t28-config.txt", "rb");
        if (f != NULL) {
            char buf[16] = {0};
            if (fgets(buf, sizeof(buf), f) != NULL) {
                buf[strcspn(buf, "\r\n \t")] = 0;
                on = buf[0] != 0 && buf[0] != '0' && strcmp(buf, "off") != 0;
            }
            fclose(f);
        }
#else
        const char *v = getenv("B04_T28_CONFIG");
        on = v != NULL && v[0] != 0 && v[0] != '0' && strcmp(v, "off") != 0;
#endif
        t28_cfg_mode = on ? 1 : 0;
        if (on && !t28_cfg_banner) {
            static const char msg[] = "T28_CONFIG mode=native";
            fprintf(stderr, "%s\n", msg);
            fflush(stderr);
            b04_sw_evidence(msg);
            t28_cfg_banner = 1;
        }
    }
    return t28_cfg_mode;
}

/* Guest byte read inside a prevalidated span, falling back to the checked
 * accessor only at the rare edge (e.g. a malformed comment running past the
 * validated window). */
static uint32_t t28_cfg_rd8(uint32_t va, uint32_t base_va, const uint8_t *base,
                            uint32_t span)
{
    if (base != NULL && va >= base_va && (va - base_va) < span) {
        return (uint32_t)base[va - base_va];
    }
    return (uint32_t)b04_read8(va);
}

static int t28_cfg_delim(uint32_t at, uint32_t base_va, const uint8_t *base,
                         uint32_t span)
{
    uint32_t c = t28_cfg_rd8(at, base_va, base, span);
    if (c == 0x20u || c == 0x09u || c == 0x0Du || c == 0x0Au) return 1;
    if (c == 0x81u && t28_cfg_rd8(at + 1u, base_va, base, span) == 0x40u) return 1;
    return 0;
}

static int t28_cfg_line_scan(uint32_t *pc, uint32_t base_va, const uint8_t *base,
                             uint32_t span)
{
    uint32_t p = *pc;
    uint32_t c0, c1, pair;
    if (p == 0u) return 0;
    c0 = t28_cfg_rd8(p, base_va, base, span);
    if (c0 == 0u) return 0;
    c1 = t28_cfg_rd8(p + 1u, base_va, base, span);
    pair = (c0 << 8) | c1;
    if (pair == 0x2F2Fu) {                    /* "//" */
        for (;;) {
            p = *pc;
            c0 = t28_cfg_rd8(p, base_va, base, span);
            if (c0 == 0x0Du || c0 == 0x0Au) break;
            ++p;
            *pc = p;
            if (t28_cfg_rd8(p, base_va, base, span) == 0u) break;
        }
        p = *pc + 1u;
        *pc = p;
    } else if (pair == 0x2F2Au) {             /* "/*" */
        uint32_t depth = 1u;
        p += 2u;
        *pc = p;
        if (t28_cfg_rd8(p, base_va, base, span) != 0u) {
            for (;;) {
                uint32_t q = *pc;
                uint32_t q0 = t28_cfg_rd8(q, base_va, base, span);
                uint32_t q1 = t28_cfg_rd8(q + 1u, base_va, base, span);
                uint32_t qpair = (q0 << 8) | q1;
                if (qpair == 0x2F2Au) {
                    ++depth;
                    q += 2u;
                    *pc = q;
                } else if (qpair == 0x2A2Fu) {
                    --depth;
                    if (depth == 0u) break;
                    q += 2u;
                    *pc = q;
                } else {
                    *pc = q + 1u;
                }
                if (t28_cfg_rd8(*pc, base_va, base, span) == 0u) break;
            }
        }
        p = *pc + 2u;
        *pc = p;
        if (t28_cfg_rd8(p, base_va, base, span) == 0x0Du) {
            ++p;
            *pc = p;
        }
    } else if (c0 == 0x0Du || c0 == 0x0Au) {  /* line ending, maybe '.' */
        p = p + 1u;
        *pc = p;
        if (t28_cfg_rd8(p, base_va, base, span) == 0x0Au) {
            ++p;
            *pc = p;
        }
        if (t28_cfg_rd8(p, base_va, base, span) != '.') return 1;
        for (;;) {
            uint32_t q = *pc;
            uint32_t qc = t28_cfg_rd8(q, base_va, base, span);
            if (qc == 0x0Du || qc == 0x0Au) break;
            ++q;
            *pc = q;
            if (t28_cfg_rd8(q, base_va, base, span) == 0u) break;
        }
        return 1;
    } else {
        return 0;
    }
    p = *pc;
    if (t28_cfg_rd8(p, base_va, base, span) == 0x0Au) {
        ++p;
        *pc = p;
    }
    return 1;
}

static int t28_cfg_call_balance(uint32_t entry_esp, uint32_t ptr, uint32_t *out)
{
    /* Same frame layout as the lifted call site: [E-0x14] is the callee
     * entry, arg at E-0x18, return continuation at E-0x1C (0x4748D5). */
    b04_write32(entry_esp - 0x18u, ptr);
    b04_write32(entry_esp - 0x1Cu, 0x004748D5u);
    g_esp = entry_esp - 0x1Cu;
    if (!b04_native_abi_call(0x00414690u, b04_config_block_balance)) return 0;
    *out = g_eax;
    g_esp = entry_esp - 0x14u;
    return 1;
}

static int t28_cfg_call_parse(uint32_t entry_esp, uint32_t arg0, uint32_t arg2,
                              uint32_t ptr, uint32_t *ok_out)
{
    /* Same frame as 0x4748DE: parser continuation 0x4748F1.  Returns 0 only
     * when the callee diverted through g_pc (the caller must return at once
     * without restoring the guest stack). */
    b04_write32(entry_esp - 0x18u, ptr);
    b04_write32(entry_esp - 0x1Cu, arg2);
    b04_write32(entry_esp - 0x20u, arg0);
    b04_write32(entry_esp - 0x24u, 0x004748F1u);
    g_esp = entry_esp - 0x24u;
    if (!b04_native_abi_call(0x00473280u, b04_archive_config_parse)) return 0;
    *ok_out = g_eax;
    g_esp = entry_esp - 0x14u;
    return 1;
}

int b04_t28_cfg_block_fast(void)
{
    uint32_t entry_esp = g_esp;
    uint32_t start = g_eax;
    uint32_t ctx = g_edi;
    uint32_t avail, p, cursor, limit, result;
    uint8_t *base = NULL;
    uint32_t saved_eax, saved_ecx, saved_edx, saved_ebx, saved_esi, saved_edi, saved_ebp;

    if (!b04_t28_cfg_enabled() || start == 0u) {
        if (b04_t28_cfg_enabled()) t28_cfg_add64(&t28_cfg_blocks_fallbacks, 1ull);
        return 0;
    }
    if (b04_mem_bookkeeping) {
        t28_cfg_add64(&t28_cfg_blocks_fallbacks, 1ull);
        return 0;
    }
    avail = b04_blit_avail(start);
    if (avail == 0u) {
        t28_cfg_add64(&t28_cfg_blocks_fallbacks, 1ull);
        return 0;
    }
    base = b04_mem8_ptr(start);
    if (base == NULL) {
        t28_cfg_add64(&t28_cfg_blocks_fallbacks, 1ull);
        return 0;
    }
    p = 0u;
    while (p < avail && base[p] != 0u && base[p] != '{') ++p;
    if (p >= avail || base[p] == 0u) {
        if (p >= avail) {
            t28_cfg_add64(&t28_cfg_blocks_fallbacks, 1ull);
            return 0;
        }
        /* Original returns eax=0 without touching memory. */
        saved_eax = g_eax; (void)saved_eax;
        g_eax = 0u;
        g_esp = entry_esp + 4u;
        t28_cfg_add64(&t28_cfg_blocks_fast_calls, 1ull);
        return 1;
    }
    cursor = start + p;
    saved_eax = g_eax; saved_ecx = g_ecx; saved_edx = g_edx;
    saved_ebx = g_ebx; saved_esi = g_esi; saved_edi = g_edi; saved_ebp = g_ebp;

    /* Side effects after the first '{' in the lifted body. */
    b04_write32(ctx + 0xDF0u, cursor + 1u);
    b04_write32(ctx + 0xDF4u, cursor + 1u);
    b04_write32(ctx + 0xDFCu, cursor + 1u);
    b04_write32(ctx + 0xE00u, cursor + 1u);
    t28_cfg_add64(&t28_cfg_block_bytes, (uint64_t)(cursor - start) + 1ull);

    if (!t28_cfg_call_balance(entry_esp, cursor, &result)) return 1;
    b04_write32(ctx + 0xDF8u, result);
    if (result == 0u) {
        g_eax = 0u;
        g_ecx = saved_ecx; g_edx = saved_edx;
        g_ebx = saved_ebx; g_esi = saved_esi; g_edi = saved_edi; g_ebp = saved_ebp;
        g_esp = entry_esp + 4u;
        t28_cfg_add64(&t28_cfg_blocks_fast_calls, 1ull);
        return 1;
    }
    limit = result - 6u;
    uint32_t indexed = 0u, scan_start = cursor;
    int hit = 0;
    if (t32_mode && result >= 6u && cursor < limit && cursor >= start &&
        cursor - start < avail) {
        uint32_t remaining = b04_blit_avail(cursor);
        const uint8_t *current = remaining ? b04_mem8_ptr(cursor) : NULL;
        if (current == base + (cursor - start)) {
            uint32_t original_available = avail - (cursor - start);
            if (remaining > original_available) remaining = original_available;
            t28_cfg_add64(&t32_lookups, 1u);
            hit = t32_index_find(&t32_index, current, remaining, limit - cursor, &indexed);
            if (hit) t28_cfg_add64(&t32_hits, 1u);
        }
    }
    if (hit && t32_mode == 2u) {
        cursor += indexed;
        b04_write32(ctx + 0xDF4u, cursor + 6u);
        t28_cfg_add64(&t32_used, 1u);
    } else {
        while (cursor < limit) {
            if (t28_cfg_rd8(cursor + 0u, start, base, avail) == 'b' &&
                t28_cfg_rd8(cursor + 1u, start, base, avail) == 'e' &&
                t28_cfg_rd8(cursor + 2u, start, base, avail) == 'g' &&
                t28_cfg_rd8(cursor + 3u, start, base, avail) == 'i' &&
                t28_cfg_rd8(cursor + 4u, start, base, avail) == 'n' &&
                t28_cfg_rd8(cursor + 5u, start, base, avail) == ':') {
                uint32_t c6 = t28_cfg_rd8(cursor + 6u, start, base, avail);
                uint32_t c7 = t28_cfg_rd8(cursor + 7u, start, base, avail);
                if (c6 == 0x20u || c6 == 0x09u || c6 == 0x0Du || c6 == 0x0Au ||
                    ((c6 << 8) | c7) == 0x8140u) {
                    b04_write32(ctx + 0xDF4u, cursor + 6u);
                    break;
                }
            }
            ++cursor;
        }
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
        if (!hit && !t32_mode) s39_note(start,base,avail,scan_start,result,cursor);
#endif
        if (hit && (cursor >= limit || cursor - scan_start != indexed))
            t28_cfg_add64(&t32_diffs, 1u);
    }
    t28_cfg_add64(&t28_cfg_block_bytes, (uint64_t)(cursor - start));
    g_eax = 1u;
    g_ecx = saved_ecx; g_edx = saved_edx;
    g_ebx = saved_ebx; g_esi = saved_esi; g_edi = saved_edi; g_ebp = saved_ebp;
    g_esp = entry_esp + 4u;
    t28_cfg_add64(&t28_cfg_blocks_fast_calls, 1ull);
    (void)saved_eax;
    return 1;
}

int b04_t28_cfg_tokens_fast(void)
{
    uint32_t entry_esp = g_esp;
    uint32_t arg0 = b04_read32(entry_esp + 4u);
    uint32_t ctx = b04_read32(entry_esp + 8u);
    uint32_t arg2 = b04_read32(entry_esp + 12u);
    uint32_t start, endp, limit, cursor, edi_ptr;
    uint32_t avail, span;
    uint8_t *base = NULL;
    uint32_t quote = 0u;
    uint32_t saved_eax, saved_ecx, saved_edx, saved_ebx, saved_esi, saved_edi, saved_ebp;
    uint64_t scanned = 0ull;
    int coalesce = 0;

    if (!b04_t28_cfg_enabled()) return 0;
    if (b04_mem_bookkeeping) {
        t28_cfg_add64(&t28_cfg_tokens_fallbacks, 1ull);
        return 0;
    }
    if (ctx == 0u || b04_blit_avail(ctx + 0xDF0u) < 0x10u) {
        t28_cfg_add64(&t28_cfg_tokens_fallbacks, 1ull);
        return 0;
    }
    start = b04_read32(ctx + 0xDF0u);
    if (start == 0u) {
        /* Original returns 1 immediately, restoring the saved registers. */
        g_eax = 1u;
        g_esp = entry_esp + 4u;
        t28_cfg_add64(&t28_cfg_tokens_fast_calls, 1ull);
        return 1;
    }
    endp = b04_read32(ctx + 0xDF8u);
    limit = endp - 10u;
    if (start >= limit) {
        g_eax = 1u;
        g_esp = entry_esp + 4u;
        t28_cfg_add64(&t28_cfg_tokens_fast_calls, 1ull);
        return 1;
    }
    avail = b04_blit_avail(start);
    if (avail == 0u || (limit - start) + 10u > avail) {
        t28_cfg_add64(&t28_cfg_tokens_fallbacks, 1ull);
        return 0;
    }
    base = b04_mem8_ptr(start);
    if (base == NULL || memchr(base, 0, avail) == NULL) {
        t28_cfg_add64(&t28_cfg_tokens_fallbacks, 1ull);
        return 0;
    }
    span = avail;
    saved_eax = g_eax; saved_ecx = g_ecx; saved_edx = g_edx;
    saved_ebx = g_ebx; saved_esi = g_esi; saved_edi = g_edi; saved_ebp = g_ebp;
    cursor = start;
    /* No handlers or nested calls see the private cursor inside an ordinary run. */
    coalesce = (b04_s7_scan & 1u) && entry_esp >= 4u && limit >= start &&
        ((uint64_t)start + span <= entry_esp - 4u || start >= entry_esp) &&
        !b04_pc_diag_active && !watch_active && !startupinfo_watch_active &&
        !obj_watch_on && !b04_slot_on;
    edi_ptr = ctx + 0x168Cu;
    b04_write32(entry_esp - 4u, cursor); /* local cursor slot at E-4 */

    for (;;) {
        uint32_t c, first;
        if (cursor >= limit) { g_eax = 1u; goto tokens_done; }
        if (coalesce && cursor >= start && cursor - start < span && limit - start <= span) {
            uint32_t idx = cursor - start, stop = limit - start;
            while (idx < stop) {
                const uint8_t x = base[idx];
                if (x <= 0x20u || x == 0x22u || x == '/' || x == 0x81u) break;
                ++idx;
            }
            if (idx > cursor - start) {
                scanned += idx - (cursor - start);
                cursor = start + idx;
                b04_write32(entry_esp - 4u, cursor);
                if (cursor >= limit) { g_eax = 1u; goto tokens_done; }
            }
        }
        c = t28_cfg_rd8(cursor, start, base, span);
        if (c == 0x22u) quote = ~quote;

        if (c == 0x20u || c == 0x09u || c == 0x0Du || c == 0x0Au ||
            (c == 0x81u && t28_cfg_rd8(cursor + 1u, start, base, span) == 0x40u)) {
            int kw = 0;
            cursor += 1u;
            first = t28_cfg_rd8(cursor, start, base, span);
            if (first == 'c') {
                if (t28_cfg_rd8(cursor + 1u, start, base, span) == 'h' &&
                    t28_cfg_rd8(cursor + 2u, start, base, span) == 'a' &&
                    t28_cfg_rd8(cursor + 3u, start, base, span) == 'p' &&
                    t28_cfg_rd8(cursor + 4u, start, base, span) == 't' &&
                    t28_cfg_rd8(cursor + 5u, start, base, span) == 'e' &&
                    t28_cfg_rd8(cursor + 6u, start, base, span) == 'r' &&
                    t28_cfg_delim(cursor + 7u, start, base, span)) {
                    kw = 1;
                }
            }
            if (kw == 0 && first == 's') {
                if (t28_cfg_rd8(cursor + 1u, start, base, span) == 'c' &&
                    t28_cfg_rd8(cursor + 2u, start, base, span) == 'e' &&
                    t28_cfg_rd8(cursor + 3u, start, base, span) == 'n' &&
                    t28_cfg_rd8(cursor + 4u, start, base, span) == 'e' &&
                    t28_cfg_delim(cursor + 5u, start, base, span)) {
                    kw = 2;
                }
            }
            if (kw == 0 && first == 'c') {
                if (t28_cfg_rd8(cursor + 1u, start, base, span) == 'u' &&
                    t28_cfg_rd8(cursor + 2u, start, base, span) == 't' &&
                    t28_cfg_delim(cursor + 3u, start, base, span)) {
                    kw = 3;
                }
            }
            if (kw == 0 && first == 'f') {
                if (t28_cfg_rd8(cursor + 1u, start, base, span) == 'u' &&
                    t28_cfg_rd8(cursor + 2u, start, base, span) == 'n' &&
                    t28_cfg_rd8(cursor + 3u, start, base, span) == 'c' &&
                    t28_cfg_rd8(cursor + 4u, start, base, span) == 't' &&
                    t28_cfg_rd8(cursor + 5u, start, base, span) == 'i' &&
                    t28_cfg_rd8(cursor + 6u, start, base, span) == 'o' &&
                    t28_cfg_rd8(cursor + 7u, start, base, span) == 'n' &&
                    t28_cfg_delim(cursor + 8u, start, base, span)) {
                    kw = 4;
                }
            }
            if (kw != 0 && quote == 0u) {
                uint32_t block_end = 0u, parse_ok = 0u;
                scanned += (uint64_t)(cursor - start);
                b04_write32(edi_ptr - 2048u, cursor);
                if (!t28_cfg_call_balance(entry_esp, cursor, &block_end)) return 1;
                b04_write32(edi_ptr, block_end);
                if (block_end == 0u) { g_eax = 0u; goto tokens_done; }
                if (!t28_cfg_call_parse(entry_esp, arg0, arg2, cursor - 1u, &parse_ok))
                    return 1;
                if (parse_ok == 0u) { g_eax = 0u; goto tokens_done; }
                cursor = b04_read32(edi_ptr);
                edi_ptr += 4u;
                b04_write32(entry_esp - 4u, cursor);
                if (cursor == 0u) { g_eax = 1u; goto tokens_done; }
                continue;
            }
            b04_write32(entry_esp - 4u, cursor);
            if (cursor == 0u) { g_eax = 1u; goto tokens_done; }
            continue;
        }

        if (quote != 0u) {
            cursor += 1u;
            b04_write32(entry_esp - 4u, cursor);
            scanned += 1ull;
            if (cursor == 0u) { g_eax = 1u; goto tokens_done; }
            continue;
        }
        {
            uint32_t old = cursor;
            if (t28_cfg_line_scan(&cursor, start, base, span))
                cursor -= 1u;
            else
                cursor += 1u;
            scanned += (uint64_t)(cursor >= old ? cursor - old : old - cursor);
        }
        b04_write32(entry_esp - 4u, cursor);
        if (cursor == 0u) { g_eax = 1u; goto tokens_done; }
    }

tokens_done:
    t28_cfg_add64(&t28_cfg_token_bytes, scanned);
    g_ecx = saved_ecx; g_edx = saved_edx;
    g_ebx = saved_ebx; g_esi = saved_esi; g_edi = saved_edi; g_ebp = saved_ebp;
    g_esp = entry_esp + 4u;
    t28_cfg_add64(&t28_cfg_tokens_fast_calls, 1ull);
    (void)saved_eax;
    return 1;
}

void b04_t32_config_report(void) { t32_cfg_report(); }

void b04_t28_config_report(void)
{
    char line[260];
    if (t28_cfg_reported || !b04_t28_cfg_enabled()) return;
    t28_cfg_reported = 1;
    snprintf(line, sizeof(line),
             "T28_CONFIG_REPORT tokens_fast=%llu tokens_fallbacks=%llu "
             "blocks_fast=%llu blocks_fallbacks=%llu token_bytes=%llu "
             "block_bytes=%llu",
             (unsigned long long)t28_cfg_ld64(&t28_cfg_tokens_fast_calls),
             (unsigned long long)t28_cfg_ld64(&t28_cfg_tokens_fallbacks),
             (unsigned long long)t28_cfg_ld64(&t28_cfg_blocks_fast_calls),
             (unsigned long long)t28_cfg_ld64(&t28_cfg_blocks_fallbacks),
             (unsigned long long)t28_cfg_ld64(&t28_cfg_token_bytes),
             (unsigned long long)t28_cfg_ld64(&t28_cfg_block_bytes));
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
}

#ifndef __SWITCH__
/* Differential self-test: run the lifted wrappers and the fast wrappers from
 * identical guest memory and CPU state; compare return/esp/callee-saved
 * registers, written parser-context bytes and text bytes. */
typedef struct {
    uint32_t v_eax, v_ebx, v_ecx, v_edx, v_esi, v_edi, v_ebp, v_esp;
} T28CfgSnap;

static void t28_cfg_snap(T28CfgSnap *s, int include_caller)
{
    s->v_eax = g_eax; s->v_ebx = g_ebx; s->v_ecx = g_ecx; s->v_edx = g_edx;
    s->v_esi = g_esi; s->v_edi = g_edi; s->v_ebp = g_ebp; s->v_esp = g_esp;
    if (!include_caller) { s->v_ecx = 0u; s->v_edx = 0u; }
}

static int t28_cfg_run_case(int tokens, uint32_t text_va, uint32_t text_len,
                            uint32_t ctx_va, uint32_t stack_top,
                            B04CpuState *entry_state, T28CfgSnap *out)
{
    uint8_t *ctxp = b04_mem8_ptr(ctx_va);
    uint32_t saved_esp;
    (void)text_len;
    g_b04_cpu = *entry_state;
    saved_esp = stack_top;
    b04_write32(saved_esp, 0x00400000u);
    if (tokens) {
        b04_write32(saved_esp + 4u, 0u);
        b04_write32(saved_esp + 8u, ctx_va);
        b04_write32(saved_esp + 12u, 0u);
        g_esp = saved_esp;
        g_eax = 0u;
        g_edi = ctx_va;
        b04_archive_config_tokens();
    } else {
        g_esp = saved_esp;
        g_eax = text_va;
        g_edi = ctx_va;
        b04_archive_config_block();
    }
    /* ecx/edx are caller-clobbered in the cdecl lifted ABI; the semantic
     * contract is eax/esp + callee-saved regs + parser guest memory. */
    t28_cfg_snap(out, 0);
    (void)ctxp;
    return 0;
}

static int t28_cfg_diff_case(int tokens, const uint8_t *text, uint32_t len,
                             uint32_t stack_top, uint32_t text_va, uint32_t ctx_va,
                             uint32_t text_len)
{
    B04CpuState entry = g_b04_cpu;
    T28CfgSnap a, b;
    uint8_t *tp = b04_mem8_ptr(text_va);
    uint8_t *cp = b04_mem8_ptr(ctx_va);
    uint8_t text_before[4096];
    uint8_t ctx_before[16384];
    uint8_t ctx_after_a[16384], ctx_after_b[16384];
    uint32_t text_bytes = len + 16u;
    uint32_t ctx_bytes = 0x3000u; /* covers 0xDF0..0xE00 and the 0xE8C/0x168C tables */
    int ok = 1;
    if (text_bytes > sizeof(text_before) || ctx_bytes > sizeof(ctx_before)) return 0;
    memset(tp, 0, 0x1000u);
    memcpy(tp, text, len);
    memset(cp, 0, 0x4000u);
    if (tokens) {
        b04_write32(ctx_va + 0xDF0u, text_va);
        b04_write32(ctx_va + 0xDF8u, text_va + len + text_len);
    }
    memcpy(text_before, tp, text_bytes);
    memcpy(ctx_before, cp, ctx_bytes);

    t28_cfg_mode = 0;
    memset(cp, 0, 0x4000u); memcpy(cp, ctx_before, ctx_bytes);
    memset(tp, 0, 0x1000u); memcpy(tp, text_before, text_bytes);
    b04_mem_bookkeeping = 0;
    t28_cfg_run_case(tokens, text_va, len, ctx_va, stack_top, &entry, &a);
    memcpy(ctx_after_a, b04_mem8_ptr(ctx_va), ctx_bytes);

    t28_cfg_mode = 1;
    memset(cp, 0, 0x4000u); memcpy(cp, ctx_before, ctx_bytes);
    memset(tp, 0, 0x1000u); memcpy(tp, text_before, text_bytes);
    b04_mem_bookkeeping = 0;
    t28_cfg_run_case(tokens, text_va, len, ctx_va, stack_top, &entry, &b);
    memcpy(ctx_after_b, b04_mem8_ptr(ctx_va), ctx_bytes);
    t28_cfg_mode = 0;

    if (a.v_eax != b.v_eax || a.v_esp != b.v_esp || a.v_ebx != b.v_ebx ||
        a.v_ecx != b.v_ecx || a.v_esi != b.v_esi || a.v_edi != b.v_edi ||
        a.v_ebp != b.v_ebp) ok = 0;
    if (memcmp(ctx_after_a, ctx_after_b, ctx_bytes) != 0) ok = 0;
    if (memcmp(tp, text_before, text_bytes) != 0) ok = 0; /* fast must not edit text */
    if (!ok) {
        uint32_t ci = 0u;
        while (ci < ctx_bytes && ctx_after_a[ci] == ctx_after_b[ci]) ++ci;
        fprintf(stderr, "T28_CONFIG_DIFF_DETAIL tokens=%d a=%08x/%08x/%08x/%08x/%08x/%08x/%08x b=%08x/%08x/%08x/%08x/%08x/%08x/%08x ctxdiff=%u\n",
                tokens, a.v_eax, a.v_esp, a.v_ebx, a.v_ecx, a.v_esi, a.v_edi, a.v_ebp,
                b.v_eax, b.v_esp, b.v_ebx, b.v_ecx, b.v_esi, b.v_edi, b.v_ebp, (unsigned)ci);
    }
    g_b04_cpu = entry;
    return ok;
}

static uint32_t t28_cfg_time_call(int tokens, uint32_t text_va, uint32_t len,
                                  uint32_t ctx_va, uint32_t stack_top,
                                  B04CpuState *entry_state, int loops)
{
    uint32_t i;
    clock_t t0 = clock();
    for (i = 0u; i < (uint32_t)loops; ++i) {
        uint8_t *cp = b04_mem8_ptr(ctx_va);
        g_b04_cpu = *entry_state;
        memset(cp, 0, 0x20u);
        if (tokens) {
            memcpy(cp + 0xDF0u, &text_va, 4u);
            { uint32_t e = text_va + len; memcpy(cp + 0xDF8u, &e, 4u); }
            b04_write32(stack_top + 4u, 0u);
            b04_write32(stack_top + 8u, ctx_va);
            b04_write32(stack_top + 12u, 0u);
            g_esp = stack_top;
            g_eax = 0u; g_edi = ctx_va;
            b04_archive_config_tokens();
        } else {
            g_esp = stack_top;
            g_eax = text_va; g_edi = ctx_va;
            b04_archive_config_block();
        }
    }
    { clock_t t1 = clock(); return (uint32_t)((t1 - t0) * 1000 / (CLOCKS_PER_SEC ? CLOCKS_PER_SEC : 1)); }
}

int b04_t28_config_selftest(void)
{
    B04CpuState saved = g_b04_cpu;
    uint32_t stack_top, text_va, ctx_va;
    uint32_t saved_getter_idx, saved_ptd_idx;
    uint32_t saved_kind, saved_getter, saved_gbal_tested, saved_gbal_ok;
    uint32_t fake_getter_fls = 0xFFFFFFFFu, fake_ptd_fls = 0xFFFFFFFFu;
    uint32_t fake_ptd, fake_mbc;
    int ok = 1, cases = 0, real_cases = 0;
    uint32_t tokens_ref_ms = 0u, tokens_fast_ms = 0u;
    uint32_t blocks_ref_ms = 0u, blocks_fast_ms = 0u;
    uint64_t fb_tokens0 = 0ull, fb_blocks0 = 0ull;
    static const struct { const char *s; uint32_t tail; } block_cases[] = {
        {"", 0u},
        {"abc", 0u},
        {"{ }", 0u},
        {"{ abc }", 0u},
        {"xx { a = \"b\"; } yy", 0u},
        {"/* { not a block? } */ tail", 0u},
        {"{\r\n begin:\x81\x40value }", 0u},
        {"{ begin:abc }", 0u},
        {"{ begin:xyz } tail begin: second", 0u},
        {"{ unclosed", 0u},
        {"a{b}begin:  ok", 0u}
    };
    static const struct { const char *s; uint32_t extra; } token_cases[] = {
        {"abcdefghijklmnop", 0u},
        {"   // comment\r\nabcdefghijklmnop", 0u},
        {"/* block /* nested */ comment */ abcdefghij", 0u},
        {"abcdefghij chapter nope", 0u},
        {"abcdefghij\x81\x40scene nope", 0u},
        {"abcdefghij cut nope", 0u},
        {"abcdefghij function nope", 0u},
        {"\"  // not comment  \" abcdefghij", 0u},
        {"abc\r\n.continued line\r\nabcdefghij", 0u},
        {"abc\r.cont\nabcdefghij", 0u},
        {"abc\ndefghijklmnop", 0u},
        {"abcdefghij\r\nchapter nope\r\nfunction nope", 0u},
        {"abcdefghij\"chapter nope\" tail", 0u},
        {"abcdefghij /* a /* b */ c */ tail", 0u},
        {"short", 0u}
    };
    if (getenv("B04_NATIVE_SELFTEST") != NULL && getenv("B04_NATIVE_SELFTEST")[0] == '0')
        return 1;
    fb_tokens0 = t28_cfg_ld64(&t28_cfg_tokens_fallbacks);
    fb_blocks0 = t28_cfg_ld64(&t28_cfg_blocks_fallbacks);
    stack_top = b04_nat_scratch_alloc(0x4000u) + 0x3000u;
    text_va = b04_nat_scratch_alloc(0x1000u);
    ctx_va = b04_nat_scratch_alloc(0x4000u);
    fake_ptd = b04_nat_scratch_alloc(0x400u);
    fake_mbc = b04_nat_scratch_alloc(0x400u);
    if (stack_top == 0u || text_va == 0u || ctx_va == 0u ||
        fake_ptd == 0u || fake_mbc == 0u) return 0;
    /* The native block-balance leaf needs a CRT PTD + mbctype table.  At
     * probe time the guest CRT has not run yet, so install a private fake
     * PTD/FLS binding for the duration of the differential test and restore
     * every global/FLS slot afterwards.  This lets both the original and the
     * fast wrappers use the same already-supported native balance leaf. */
    saved_getter_idx = b04_read32(0x0053370Cu);
    saved_ptd_idx = b04_read32(0x00533708u);
    saved_kind = b04_nat_getptd_kind;
    saved_getter = b04_nat_getptd_getter;
    saved_gbal_tested = (uint32_t)b04_nat_gbal_tested;
    saved_gbal_ok = (uint32_t)b04_nat_gbal_test_ok;
    fake_getter_fls = host_fls_alloc(0u);
    fake_ptd_fls = host_fls_alloc(0u);
    if (fake_getter_fls == 0xFFFFFFFFu || fake_ptd_fls == 0xFFFFFFFFu) return 0;
    memset(b04_mem8_ptr(fake_ptd), 0, 0x400u);
    memset(b04_mem8_ptr(fake_mbc), 0, 0x400u);
    b04_write32(fake_ptd + 0x68u, fake_mbc);
    b04_write32(fake_ptd + 0x70u, 0xFFFFFFFFu);
    b04_write32(fake_mbc + 8u, 0u);
    host_fls_set(fake_getter_fls, 0x11111111u);
    host_fls_set(fake_ptd_fls, fake_ptd);
    b04_nat_getptd_kind = 2u;
    b04_nat_getptd_getter = 0x11111111u;
    b04_nat_gbal_tested = 1;
    b04_nat_gbal_test_ok = 1;
    b04_write32(0x0053370Cu, fake_getter_fls);
    b04_write32(0x00533708u, fake_ptd_fls);

    for (unsigned i = 0; i < sizeof(block_cases) / sizeof(block_cases[0]); ++i) {
        uint32_t len = (uint32_t)strlen(block_cases[i].s);
        if (!t28_cfg_diff_case(0, (const uint8_t *)block_cases[i].s, len,
                               stack_top, text_va, ctx_va, block_cases[i].tail)) {
            ok = 0;
            fprintf(stderr, "T28_CONFIG_DIFF block case=%u\n", (unsigned)i);
        }
        ++cases;
    }
    for (unsigned i = 0; i < sizeof(token_cases) / sizeof(token_cases[0]); ++i) {
        uint32_t len = (uint32_t)strlen(token_cases[i].s);
        if (!t28_cfg_diff_case(1, (const uint8_t *)token_cases[i].s, len,
                               stack_top, text_va, ctx_va, token_cases[i].extra)) {
            ok = 0;
            fprintf(stderr, "T28_CONFIG_DIFF tokens case=%u\n", (unsigned)i);
        }
        ++cases;
    }
    /* Optional real config text (path from B04_T28_CONFIG_REAL_FILE): the
     * 2080-byte shipped system.ini exercises CP936 comments, CRLF, INI
     * sections and long lines without exposing the bytes in logs. */
    {
        const char *real_path = getenv("B04_T28_CONFIG_REAL_FILE");
        if (real_path != NULL && real_path[0] != 0) {
            FILE *rf = fopen(real_path, "rb");
            if (rf != NULL) {
                uint8_t *rb = (uint8_t *)malloc(4096u);
                size_t got = rb ? fread(rb, 1u, 4096u, rf) : 0u;
                fclose(rf);
                if (rb != NULL && got > 0u && got < 4096u) {
                    if (!t28_cfg_diff_case(1, rb, (uint32_t)got, stack_top, text_va, ctx_va, 0u)) {
                        ok = 0;
                        fprintf(stderr, "T28_CONFIG_DIFF real tokens bytes=%u\n", (unsigned)got);
                    }
                    if (!t28_cfg_diff_case(0, rb, (uint32_t)got, stack_top, text_va, ctx_va, 0u)) {
                        ok = 0;
                        fprintf(stderr, "T28_CONFIG_DIFF real block bytes=%u\n", (unsigned)got);
                    }
                    real_cases = 2;
                    cases += 2u;
                } else if (rb != NULL) {
                    ok = 0;
                }
                free(rb);
            } else {
                ok = 0;
            }
        }
    }
    /* Original vs fast CPU cost on fixed in-memory inputs (no I/O; clock()
     * resolution compensated by looping enough for ms-scale totals). */
    {
        static const char timing_tokens[] =
            "   // c\r\nabcdefghij klmnopqrst 1234567890 /* x */ tail";
        uint32_t pl = (uint32_t)strlen(timing_tokens);
        uint32_t tl = 3000u, bl = 1502u;
        B04CpuState e = g_b04_cpu;
        uint8_t *tp = b04_mem8_ptr(text_va);
        uint32_t i;
        for (i = 0u; i < tl; ++i) tp[i] = (uint8_t)timing_tokens[i % pl];
        tp[tl] = 0u;
        t28_cfg_mode = 0; tokens_ref_ms = t28_cfg_time_call(1, text_va, tl, ctx_va, stack_top, &e, 500);
        t28_cfg_mode = 1; tokens_fast_ms = t28_cfg_time_call(1, text_va, tl, ctx_va, stack_top, &e, 500);
        memset(tp, 'a', 1500u); tp[1500] = '{'; tp[1501] = '}'; tp[bl] = 0u;
        t28_cfg_mode = 0; blocks_ref_ms = t28_cfg_time_call(0, text_va, bl, ctx_va, stack_top, &e, 500);
        t28_cfg_mode = 1; blocks_fast_ms = t28_cfg_time_call(0, text_va, bl, ctx_va, stack_top, &e, 500);
    }
    /* Forced fallback: an unmapped text cursor must be declined before any
     * side effect and counted, leaving the original wrapper to run. */
    {
        uint64_t before_t = t28_cfg_ld64(&t28_cfg_tokens_fallbacks);
        uint64_t before_b = t28_cfg_ld64(&t28_cfg_blocks_fallbacks);
        B04CpuState e = g_b04_cpu;
        g_b04_cpu = e; g_esp = stack_top; g_eax = 0x10u; g_edi = ctx_va;
        t28_cfg_mode = 1;
        if (b04_t28_cfg_block_fast() != 0) ok = 0;
        b04_write32(stack_top + 4u, 0u);
        b04_write32(stack_top + 8u, ctx_va);
        b04_write32(stack_top + 12u, 0u);
        b04_write32(ctx_va + 0xDF0u, 0x10u);
        b04_write32(ctx_va + 0xDF8u, 0x100u);
        g_esp = stack_top; g_eax = 0u; g_edi = ctx_va;
        if (b04_t28_cfg_tokens_fast() != 0) ok = 0;
        if (t28_cfg_ld64(&t28_cfg_blocks_fallbacks) <= before_b) ok = 0;
        if (t28_cfg_ld64(&t28_cfg_tokens_fallbacks) <= before_t) ok = 0;
        g_b04_cpu = e;
    }
    /* Default-off marker check: with no env/marker the gate must stay off. */
    t28_cfg_mode = -1;
    {
        int off = b04_t28_cfg_enabled() == 0 ? 1 : 0;
        if (!off) ok = 0;
    }
    t28_cfg_mode = 0;
    g_b04_cpu = saved;
    b04_write32(0x0053370Cu, saved_getter_idx);
    b04_write32(0x00533708u, saved_ptd_idx);
    b04_nat_getptd_kind = saved_kind;
    b04_nat_getptd_getter = saved_getter;
    b04_nat_gbal_tested = (int)saved_gbal_tested;
    b04_nat_gbal_test_ok = (int)saved_gbal_ok;
    if (fake_getter_fls != 0xFFFFFFFFu) host_fls_free(fake_getter_fls);
    if (fake_ptd_fls != 0xFFFFFFFFu) host_fls_free(fake_ptd_fls);
    fprintf(stderr, "T28_CONFIG_SELFTEST ok=%d cases=%u real_cases=%d "
                    "tokens_fast=%llu blocks_fast=%llu tokens_fallbacks=%llu "
                    "blocks_fallbacks=%llu token_bytes=3000 token_loops=500 "
                    "block_bytes=1502 block_loops=500 tokens_ref_ms=%u tokens_fast_ms=%u "
                    "blocks_ref_ms=%u blocks_fast_ms=%u\n",
            ok, (unsigned)cases, real_cases,
            (unsigned long long)(t28_cfg_ld64(&t28_cfg_tokens_fast_calls) - 0ull),
            (unsigned long long)(t28_cfg_ld64(&t28_cfg_blocks_fast_calls) - 0ull),
            (unsigned long long)(t28_cfg_ld64(&t28_cfg_tokens_fallbacks) - fb_tokens0),
            (unsigned long long)(t28_cfg_ld64(&t28_cfg_blocks_fallbacks) - fb_blocks0),
            tokens_ref_ms, tokens_fast_ms, blocks_ref_ms, blocks_fast_ms);
    fflush(stderr);
    return ok;
}
#endif /* !__SWITCH__ */

#endif /* B04_T28_CONFIG_INC */
