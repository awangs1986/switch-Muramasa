/* PLANB T29-C stage 03: opt-in native C fast path for the config PRE/apply
 * scanner (0x474920 b04_archive_config_apply).
 *
 * Default OFF.  Marker sdmc:/muramasa/b04-t29-config.txt (Switch) or
 * B04_T29_CONFIG (Win64) enables it.  T28 already covers the pure lexical
 * scanners 0x474620 block and 0x4746F0 tokens; this file does not alter
 * either of them and leaves config_parse/line_apply/key_lookup untouched.
 *
 * The fast body mirrors the lifted cfg_apply state machine exactly:
 *   - parser tables ctx+0xE8C/0x168C, linked nodes at ctx+0x1E9C
 *   - text delimiter zeroing with 0x10, quote/comment/continuation rules
 *   - CP936 lead-byte skipping, <PRE headers, [tag] extraction, /PRE> closes
 *   - all state-changing guest calls (memset/memset_aligned/memcpy_entry,
 *     archive_find_block, GetProcessHeap/HeapAlloc) in the original order
 * Pure cursor helpers config_line_scan/dbs_str_end are inlined because they
 * only read text and advance the caller cursor.
 *
 * Every pointer, mapping span, parser table and linked-list node is validated
 * before the first guest write.  Any unknown mapping, bookkeeping mode,
 * malformed/unbalanced tag, oversized local token, or unsupported context
 * declines before side effects and lets the original lifted body run.
 */
#ifndef B04_T29_CONFIG_INC
#define B04_T29_CONFIG_INC

static int t29_cfg_mode = -1;
static int t29_cfg_banner;
static int t29_cfg_reported;
static volatile uint64_t t29_cfg_apply_fast_calls;
static volatile uint64_t t29_cfg_apply_fallbacks;
static volatile uint64_t t29_cfg_apply_bytes;
static volatile uint64_t t29_cfg_apply_nodes;

#ifndef __SWITCH__
int b04_t29_trace_active;
uint32_t b04_t29_trace_buf[512];
uint32_t b04_t29_trace_n;
uint32_t b04_t29_trace_overflow;
#endif

static uint64_t t29_cfg_add64(volatile uint64_t *p, uint64_t v)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedExchangeAdd64((volatile LONG64 *)p, (LONG64)v);
#else
    return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static uint64_t t29_cfg_ld64(const volatile uint64_t *p)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64 *)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

static void t29_cfg_fail(int line)
{
    (void)line;
    t29_cfg_add64(&t29_cfg_apply_fallbacks, 1ull);
}

int b04_t29_cfg_enabled(void)
{
    if (t29_cfg_mode < 0) {
        int on = 0;
#ifdef __SWITCH__
        FILE *f = fopen("sdmc:/muramasa/b04-t29-config.txt", "rb");
        if (f != NULL) {
            char buf[16] = {0};
            if (fgets(buf, sizeof(buf), f) != NULL) {
                buf[strcspn(buf, "\r\n \t")] = 0;
                on = buf[0] != 0 && buf[0] != '0' && strcmp(buf, "off") != 0;
            }
            fclose(f);
        }
#else
        const char *v = getenv("B04_T29_CONFIG");
        on = v != NULL && v[0] != 0 && v[0] != '0' && strcmp(v, "off") != 0;
#endif
        t29_cfg_mode = on ? 1 : 0;
        if (on && !t29_cfg_banner) {
            static const char msg[] = "T29_CONFIG mode=native";
            fprintf(stderr, "%s\n", msg);
            fflush(stderr);
            b04_sw_evidence(msg);
            t29_cfg_banner = 1;
        }
    }
    return t29_cfg_mode;
}

#ifndef __SWITCH__
/* Trace only cfg_apply's state-changing guest calls.  Pure lexical helpers
 * are intentionally inlined in the fast body and are not state-changing. */
void b04_t29_trace_abi(uint32_t addr)
{
    uint32_t tok;
    if (!b04_t29_trace_active) return;
    if (addr == 0x004D82E0u) tok = 0x1001u;       /* b04_memset */
    else if (addr == 0x004675C0u) tok = 0x1002u;  /* b04_memset_aligned */
    else if (addr == 0x004DB9C0u) tok = 0x1003u;  /* b04_memcpy_entry */
    else if (addr == 0x00473790u) tok = 0x1004u;  /* b04_archive_find_block */
    else return;
    if (b04_t29_trace_n < (uint32_t)(sizeof(b04_t29_trace_buf) / sizeof(b04_t29_trace_buf[0]))) {
        b04_t29_trace_buf[b04_t29_trace_n++] = tok;
    } else {
        b04_t29_trace_overflow = 1u;
    }
}

void b04_t29_trace_icall(uint32_t site)
{
    if (!b04_t29_trace_active) return;
    if (site != 0x00474B8Eu && site != 0x00474B95u &&
        site != 0x00474C06u && site != 0x00474C0Du) return;
    if (b04_t29_trace_n < (uint32_t)(sizeof(b04_t29_trace_buf) / sizeof(b04_t29_trace_buf[0]))) {
        b04_t29_trace_buf[b04_t29_trace_n++] = 0x20000000u | (site & 0xFFFFu);
    } else {
        b04_t29_trace_overflow = 1u;
    }
}
#endif

/* Little-endian direct helpers for spans already proven contiguous and
 * writable by t29_cfg_span_ptr(). */
static uint32_t t29_cfg_ld32p(const uint8_t *p, uint32_t off)
{
    uint32_t v;
    memcpy(&v, p + off, 4u);
    return v;
}

static void t29_cfg_st32p(uint8_t *p, uint32_t off, uint32_t v)
{
    memcpy(p + off, &v, 4u);
}

static uint8_t *t29_cfg_span_ptr(uint32_t va, uint32_t len)
{
    uint8_t *p;
    if (va == 0u || b04_mem_bookkeeping) return NULL;
    if (len == 0u) len = 1u;
    if (b04_blit_avail(va) < len) return NULL;
    p = b04_mem8_ptr(va);
    return p;
}

static int t29_cfg_lower_is(uint8_t c, uint8_t lo)
{
    if (c >= 'A' && c <= 'Z') c = (uint8_t)(c + 32);
    return c == lo;
}

static int t29_cfg_delim_at(const uint8_t *tp, uint32_t pos, uint32_t span)
{
    uint8_t c;
    if (pos >= span) return 0;
    c = tp[pos];
    if (c == 0x20u || c == 0x09u || c == 0x0Du || c == 0x0Au) return 1;
    if (c == 0x81u && pos + 1u < span && tp[pos + 1u] == 0x40u) return 1;
    return 0;
}

static uint32_t t29_cfg_dbs_end(const uint8_t *tp, uint32_t span,
                                uint32_t pos, const uint8_t *mb_table)
{
    uint8_t c;
    if (pos >= span) return pos;
    c = tp[pos];
    pos += 1u;
    if ((mb_table[c + 0x1Du] & 4u) == 0u) return pos;
    if (pos < span && tp[pos] != 0u) pos += 1u;
    return pos;
}

/* Inlined pure version of 0x414730.  Only reads text and advances *ppos;
 * returns the original eax (1 when a comment/continuation was consumed). */
static int t29_cfg_line_scan(const uint8_t *tp, uint32_t span, uint32_t *ppos)
{
    uint32_t p = *ppos;
    uint32_t c0;
    if (p >= span) return 0;
    c0 = tp[p];
    if (c0 == 0u) return 0;
    if (c0 == '/' && p + 1u < span && tp[p + 1u] == '/') {
        for (;;) {
            p = *ppos;
            if (p >= span) break;
            c0 = tp[p];
            if (c0 == 0x0Du || c0 == 0x0Au) break;
            ++p;
            *ppos = p;
            if (p >= span || tp[p] == 0u) break;
        }
        p = *ppos + 1u;
        *ppos = p;
    } else if (c0 == '/' && p + 1u < span && tp[p + 1u] == '*') {
        uint32_t depth = 1u;
        p += 2u;
        *ppos = p;
        if (p < span && tp[p] != 0u) {
            for (;;) {
                uint32_t q = *ppos;
                uint32_t q0 = (q < span) ? tp[q] : 0u;
                uint32_t q1 = (q + 1u < span) ? tp[q + 1u] : 0u;
                uint32_t qpair = (q0 << 8) | q1;
                if (qpair == 0x2F2Au) {
                    ++depth;
                    q += 2u;
                    *ppos = q;
                } else if (qpair == 0x2A2Fu) {
                    --depth;
                    if (depth == 0u) break;
                    q += 2u;
                    *ppos = q;
                } else {
                    *ppos = q + 1u;
                }
                if (*ppos >= span || tp[*ppos] == 0u) break;
            }
        }
        p = *ppos + 2u;
        *ppos = p;
        if (p < span && tp[p] == 0x0Du) {
            ++p;
            *ppos = p;
        }
    } else if (c0 == 0x0Du || c0 == 0x0Au) {
        p += 1u;
        *ppos = p;
        if (p < span && tp[p] == 0x0Au) {
            ++p;
            *ppos = p;
        }
        if (p >= span || tp[p] != '.') return 1;
        for (;;) {
            uint32_t q = *ppos;
            uint32_t qc = (q < span) ? tp[q] : 0u;
            if (qc == 0x0Du || qc == 0x0Au) break;
            ++q;
            *ppos = q;
            if (q >= span || tp[q] == 0u) break;
        }
        return 1;
    } else {
        return 0;
    }
    p = *ppos;
    if (p < span && tp[p] == 0x0Au) {
        ++p;
        *ppos = p;
    }
    return 1;
}

static int t29_cfg_abi(uint32_t addr, void (*fn)(void))
{
#ifdef __SWITCH__
    (void)addr;
#else
    B04_T29_TRACE_ABI_CALL(addr);
#endif
    return b04_native_abi_call(addr, fn);
}

int b04_t29_cfg_apply_fast(void)
{
    uint32_t entry_esp = g_esp;
    uint32_t arg0, ctx, arg2, frame, start, end, count, slot_idx;
    uint32_t avail, text_len, need, text_span, i, occ_open, occ_close;
    uint32_t quote, cur, node, ptable, pinfo, steps;
    uint32_t saved_ebx, saved_seh, saved_esi, saved_edi, saved_ecx, saved_edx;
    uint8_t *ctxp, *tp, *fp, *bp, *node_base;
    const uint8_t *mb_table;
    uint32_t buf_len;

    if (!b04_t29_cfg_enabled()) return 0;
    if (b04_mem_bookkeeping) {
        { t29_cfg_fail(__LINE__); return 0; }
    }
    /* Validate the active stack frame and caller arguments before writing. */
    if (entry_esp < 0x200u ||
        b04_blit_avail(entry_esp - 0x120u) < 0x180u) {
        { t29_cfg_fail(__LINE__); return 0; }
    }
    fp = b04_mem8_ptr(entry_esp - 0x120u);
    if (fp == NULL) {
        { t29_cfg_fail(__LINE__); return 0; }
    }
    frame = entry_esp - 0x9Cu;
    arg0 = t29_cfg_ld32p(fp, 0x120u + 4u);
    ctx  = t29_cfg_ld32p(fp, 0x120u + 8u);
    arg2 = t29_cfg_ld32p(fp, 0x120u + 12u);

    ctxp = t29_cfg_span_ptr(ctx, 0x1EA0u);
    if (ctxp == NULL) {
        { t29_cfg_fail(__LINE__); return 0; }
    }
    /* The original lead-byte leaf requires the live CP936 table. */
    ptable = 0u;
    if (tls_mbc_ptd != 0u) {
        pinfo = b04_read32(tls_mbc_ptd + 0x6Cu);
        ptable = b04_read32(tls_mbc_ptd + 0x68u);
        if (pinfo != b04_read32(0x005336F8u) ||
            ptable == 0u || ptable != b04_read32(0x00533518u)) {
            ptable = 0u;
        }
    }
    if (ptable == 0u || ptable > UINT32_MAX - 0x11Du) {
        { t29_cfg_fail(__LINE__); return 0; }
    }
    mb_table = t29_cfg_span_ptr(ptable, 0x11Du);
    if (mb_table == NULL) {
        { t29_cfg_fail(__LINE__); return 0; }
    }

    /* Validate the existing PRE-node linked list before any write. */
    node = t29_cfg_ld32p(ctxp, 0x1E9Cu);
    steps = 0u;
    while (node != 0u) {
        uint8_t *np;
        if (node > UINT32_MAX - 0x180u ||
            t29_cfg_span_ptr(node, 0x180u) == NULL) {
            { t29_cfg_fail(__LINE__); return 0; }
        }
        np = b04_mem8_ptr(node);
        node = t29_cfg_ld32p(np, 0x110u);
        if (++steps > 65536u) {
            { t29_cfg_fail(__LINE__); return 0; }
        }
    }

    /* Initial contiguous key count, exactly as 0x474944..0x474966. */
    count = 0u;
    while (count < 512u && t29_cfg_ld32p(ctxp, 0xE8Cu + count * 4u) != 0u)
        ++count;
    if (count >= 512u) {
        { t29_cfg_fail(__LINE__); return 0; }
    }

    start = t29_cfg_ld32p(ctxp, 0xDFCu);
    end = t29_cfg_ld32p(ctxp, 0xDF8u);
    text_span = 0u;
    tp = NULL;
    if (start != 0u) {
        if (t29_cfg_span_ptr(start, 1u) == NULL) {
            { t29_cfg_fail(__LINE__); return 0; }
        }
        tp = b04_mem8_ptr(start);
        if (tp[0] != 0u && !(start >= (uint32_t)(end - 4u))) {
            uint8_t *zero;
            avail = b04_blit_avail(start);
            zero = (avail != 0u) ? (uint8_t *)memchr(tp, 0, avail) : NULL;
            if (zero == NULL) {
                { t29_cfg_fail(__LINE__); return 0; }
            }
            text_len = (uint32_t)(zero - tp);
            need = text_len + 16u;
            if (end > start) {
                uint64_t e = (uint64_t)(end - start) + 16ull;
                if (e > (uint64_t)need) {
                    if (e > 0xFFFFFFFFu) {
                        { t29_cfg_fail(__LINE__); return 0; }
                    }
                    need = (uint32_t)e;
                }
            }
            if (need > avail || need < text_len) {
                { t29_cfg_fail(__LINE__); return 0; }
            }
            text_span = need;

            /* Existing remap targets must stay inside the validated span. */
            for (i = 0u; i < count; ++i) {
                if (t29_cfg_ld32p(ctxp, 0xE8Cu + i * 4u) != 0u) {
                    uint32_t v = t29_cfg_ld32p(ctxp, 0x168Cu + i * 4u);
                    if (v == 0u || v < start ||
                        (uint64_t)(v - start) >= (uint64_t)text_span) {
                        { t29_cfg_fail(__LINE__); return 0; }
                    }
                }
            }

            /* Conservative pre-scan for local buffer bounds, slot overflow,
             * and unmatched opening tags.  Anything outside falls back before
             * any guest write. */
            occ_open = 0u;
            occ_close = 0u;
            for (i = 0u; i < text_len; ++i) {
                uint8_t c = tp[i];
                if (c == '<' && i + 3u < text_len &&
                    t29_cfg_lower_is(tp[i + 1u], 'p') &&
                    t29_cfg_lower_is(tp[i + 2u], 'r') &&
                    t29_cfg_lower_is(tp[i + 3u], 'e')) {
                    uint32_t j = i + 4u, n = 0u;
                    ++occ_open;
                    while (j < text_len && t29_cfg_delim_at(tp, j, text_span))
                        ++j;
                    while (j < text_len && tp[j] != 0u && tp[j] != '>' &&
                           !t29_cfg_delim_at(tp, j, text_span)) {
                        ++j;
                        ++n;
                        if (n >= 128u) {
                            { t29_cfg_fail(__LINE__); return 0; }
                        }
                    }
                } else if (c == '/' && i + 4u < text_len &&
                           t29_cfg_lower_is(tp[i + 1u], 'p') &&
                           t29_cfg_lower_is(tp[i + 2u], 'r') &&
                           t29_cfg_lower_is(tp[i + 3u], 'e') &&
                           tp[i + 4u] == '>') {
                    ++occ_close;
                } else if (c == '[') {
                    uint32_t j = i + 1u, n = 0u;
                    while (j < text_len && t29_cfg_delim_at(tp, j, text_span))
                        ++j;
                    while (j < text_len && tp[j] != 0u && tp[j] != ']' &&
                           !t29_cfg_delim_at(tp, j, text_span)) {
                        ++j;
                        ++n;
                        if (n >= 128u) {
                            { t29_cfg_fail(__LINE__); return 0; }
                        }
                    }
                }
            }
            if (occ_open > occ_close || count + occ_open > 512u) {
                { t29_cfg_fail(__LINE__); return 0; }
            }
        }
    }

    /* All spans proven.  Reproduce prologue/frame & registers. */
    saved_ebx = g_ebx; saved_seh = g_seh_ebp;
    saved_esi = g_esi; saved_edi = g_edi;
    saved_ecx = g_ecx; saved_edx = g_edx;
    t29_cfg_st32p(fp, 0x120u - 0x9Cu + 0x0Cu, saved_ebx);
    t29_cfg_st32p(fp, 0x120u - 0x9Cu + 0x08u, saved_seh);
    t29_cfg_st32p(fp, 0x120u - 0x9Cu + 0x04u, saved_esi);
    t29_cfg_st32p(fp, 0x120u - 0x9Cu + 0x00u, saved_edi);
    fp = b04_mem8_ptr(frame);
    if (fp == NULL) {
        { t29_cfg_fail(__LINE__); return 0; }
    }
    g_esp = frame;
    t29_cfg_st32p(fp, 0x18u, 0u);
    t29_cfg_st32p(fp, 0x14u, count);
    t29_cfg_st32p(fp, 0x10u, start);

#define T29_CFG_RETURN(res) do { \
        t29_cfg_add64(&t29_cfg_apply_fast_calls, 1ull); \
        g_eax = (uint32_t)(res); \
        g_ebx = saved_ebx; g_esi = saved_esi; g_edi = saved_edi; \
        g_ecx = saved_ecx; g_edx = saved_edx; \
        g_esp = entry_esp + 4u; \
        return 1; \
    } while (0)

    cur = start;
    quote = 0u;
    slot_idx = count;
    if (start == 0u) {
        T29_CFG_RETURN(1u);
    }
    tp = b04_mem8_ptr(start);
    if (tp == NULL) T29_CFG_RETURN(1u);
    if (tp[0] == 0u || start >= (uint32_t)(end - 4u)) {
        T29_CFG_RETURN(1u);
    }

    {
        uint32_t base = start;
        const uint8_t *text = tp;
        uint32_t span = text_span;
        uint32_t buf_base = 0x1Cu;
        bp = fp + buf_base;

        /* ---- outer loop 0x474980 ---- */
        for (;;) {
            uint8_t al;

            if (cur >= base + span) T29_CFG_RETURN(1u);
            al = text[cur - base];
            if (al == 0u) T29_CFG_RETURN(1u);
            if (cur >= (uint32_t)(end - 4u)) T29_CFG_RETURN(1u);

            /* 0x47499A remap helper inlined (same 512-entry search). */
            {
                uint32_t idx = 0u, k;
                for (; idx < 512u; ++idx) {
                    k = t29_cfg_ld32p(ctxp, 0xE8Cu + idx * 4u);
                    if (k == cur) {
                        cur = t29_cfg_ld32p(ctxp, 0x168Cu + idx * 4u);
                        t29_cfg_st32p(fp, 0x10u, cur);
                        break;
                    }
                    if (k == 0u) break;
                }
            }

            al = text[cur - base];
            if (al == '"') {
                quote = ~quote;
                t29_cfg_st32p(fp, 0x18u, quote);
            }
            if (al == '<' && cur + 3u < base + span &&
                t29_cfg_lower_is(text[cur + 1u - base], 'p') &&
                t29_cfg_lower_is(text[cur + 2u - base], 'r') &&
                t29_cfg_lower_is(text[cur + 3u - base], 'e')) {
                /* opening <PRE...> at 0x474A04 */
                t29_cfg_st32p(ctxp, 0xE8Cu + slot_idx * 4u, cur);
                al = text[cur + 4u - base];
                cur += 4u;
                quote = 1u;
                t29_cfg_st32p(fp, 0x10u, cur);
                if (al != 0u) {
                    while (t29_cfg_delim_at(text, cur - base, span)) {
                        ++cur;
                        al = text[cur - base];
                        if (al == 0u) break;
                    }
                }
                t29_cfg_st32p(fp, 0x10u, cur);
                /* 0x474A6C memset(B,0,0x80) */
                b04_push32(&g_esp, 0x80u);
                b04_push32(&g_esp, 0u);
                b04_push32(&g_esp, frame + buf_base);
                b04_push32(&g_esp, 0x00474A7Fu);
                if (!t29_cfg_abi(0x004D82E0u, b04_memset)) return 1;
                g_esp = frame;
                al = text[cur - base];
                if (al == 0u || t29_cfg_delim_at(text, cur - base, span)) {
                    t29_cfg_st32p(fp, 0x10u, cur);
                } else if (al == '>') {
                    cur += 1u;
                    t29_cfg_st32p(fp, 0x10u, cur);
                } else {
                    buf_len = 0u;
                    for (;;) {
                        if (al == 0u || t29_cfg_delim_at(text, cur - base, span)) {
                            t29_cfg_st32p(fp, 0x10u, cur);
                            break;
                        }
                        if (al == '>') {
                            cur += 1u;
                            t29_cfg_st32p(fp, 0x10u, cur);
                            break;
                        }
                        if (buf_len >= 128u) T29_CFG_RETURN(0u);
                        bp[buf_len++] = al;
                        ++cur;
                        al = text[cur - base];
                    }
                }
                /* 0x474ACC skip delimiter run after header; zero it. */
                {
                    uint32_t dstart = cur;
                    for (;;) {
                        al = text[cur - base];
                        if (al == 0u) break;
                        if (!t29_cfg_delim_at(text, cur - base, span)) break;
                        ++cur;
                    }
                    t29_cfg_st32p(fp, 0x10u, cur);
                    b04_push32(&g_esp, cur - dstart);
                    b04_push32(&g_esp, 0x10u);
                    b04_push32(&g_esp, dstart);
                    b04_push32(&g_esp, 0x00474B1Du);
                    if (!t29_cfg_abi(0x004D82E0u, b04_memset)) return 1;
                    g_esp = frame;
                    t29_cfg_add64(&t29_cfg_apply_bytes, (uint64_t)(cur - base));
                }

                /* ---- inner loop 0x474B20 ---- */
                for (;;) {
                    if (cur == 0u) break;
                    al = text[cur - base];
                    if (al == 0u) break;
                    if (cur >= (uint32_t)(end - 4u)) break;
                    if (al != '[') {
                        /* 0x474E34 </PRE> close or pure scan advance */
                        if (al == '/' && cur + 4u < base + span &&
                            t29_cfg_lower_is(text[cur + 1u - base], 'p') &&
                            t29_cfg_lower_is(text[cur + 2u - base], 'r') &&
                            t29_cfg_lower_is(text[cur + 3u - base], 'e') &&
                            text[cur + 4u - base] == '>') {
                            cur += 5u;
                            t29_cfg_st32p(fp, 0x10u, cur);
                            t29_cfg_st32p(ctxp, 0x168Cu + slot_idx * 4u, cur);
                            break;
                        }
                        {
                            int lret;
                            uint32_t off = cur - base;
                            lret = t29_cfg_line_scan(text, span, &off);
                            cur = base + off;
                            t29_cfg_st32p(fp, 0x10u, cur);
                            if (lret == 0) {
                                off = t29_cfg_dbs_end(text, span, off, mb_table);
                                cur = base + off;
                                t29_cfg_st32p(fp, 0x10u, cur);
                            }
                            continue;
                        }
                    }
                    /* opening '[': skip delimiters after it */
                    ++cur;
                    for (;;) {
                        al = text[cur - base];
                        if (al == 0u) break;
                        if (!t29_cfg_delim_at(text, cur - base, span)) break;
                        ++cur;
                    }
                    t29_cfg_st32p(fp, 0x10u, cur);
                    /* allocate new node or append after tail */
                    node = t29_cfg_ld32p(ctxp, 0x1E9Cu);
                    if (node == 0u) {
                        uint32_t saved_ic = g_esp, target, new_node;
                        b04_push32(&g_esp, 0x180u);
                        b04_push32(&g_esp, 0u);
                        target = b04_read32(0x004F9064u);
                        b04_push32(&g_esp, 0x00474B94u);
                        RECOMP_ICALL_SAFE_AT(target, saved_ic, 0x00474B8Eu);
                        {
                            uint32_t saved_ic2 = g_esp;
                            b04_push32(&g_esp, g_eax);
                            target = b04_read32(0x004F9068u);
                            b04_push32(&g_esp, 0x00474B9Bu);
                            RECOMP_ICALL_SAFE_AT(target, saved_ic2, 0x00474B95u);
                        }
                        new_node = g_eax;
                        node = new_node;
                        if (node != 0u) {
                            b04_push32(&g_esp, 0x180u);
                            b04_push32(&g_esp, node);
                            b04_push32(&g_esp, 0x00474BACu);
                            if (!t29_cfg_abi(0x004675C0u, b04_memset_aligned))
                                return 1;
                            g_esp = frame;
                        }
                        t29_cfg_st32p(ctxp, 0x1E9Cu, node);
                        if (node == 0u) T29_CFG_RETURN(0u);
                        t29_cfg_st32p(b04_mem8_ptr(node), 0x10Cu, 0u);
                        t29_cfg_st32p(b04_mem8_ptr(node), 0x110u, 0u);
                        t29_cfg_add64(&t29_cfg_apply_nodes, 1ull);
                    } else {
                        uint32_t last = node, new_node, target, saved_ic, saved_ic2;
                        node_base = b04_mem8_ptr(last);
                        while (t29_cfg_ld32p(node_base, 0x110u) != 0u) {
                            last = t29_cfg_ld32p(node_base, 0x110u);
                            node_base = b04_mem8_ptr(last);
                        }
                        saved_ic = g_esp;
                        b04_push32(&g_esp, 0x180u);
                        b04_push32(&g_esp, 0u);
                        target = b04_read32(0x004F9064u);
                        b04_push32(&g_esp, 0x00474C0Cu);
                        RECOMP_ICALL_SAFE_AT(target, saved_ic, 0x00474C06u);
                        saved_ic2 = g_esp;
                        b04_push32(&g_esp, g_eax);
                        target = b04_read32(0x004F9068u);
                        b04_push32(&g_esp, 0x00474C13u);
                        RECOMP_ICALL_SAFE_AT(target, saved_ic2, 0x00474C0Du);
                        new_node = g_eax;
                        node = new_node;
                        if (node != 0u) {
                            b04_push32(&g_esp, 0x180u);
                            b04_push32(&g_esp, node);
                            b04_push32(&g_esp, 0x00474C24u);
                            if (!t29_cfg_abi(0x004675C0u, b04_memset_aligned))
                                return 1;
                            g_esp = frame;
                        }
                        if (node == 0u) T29_CFG_RETURN(0u);
                        node_base = b04_mem8_ptr(last);
                        t29_cfg_st32p(node_base, 0x110u, node);
                        node_base = b04_mem8_ptr(node);
                        t29_cfg_st32p(node_base, 0x110u, 0u);
                        t29_cfg_st32p(node_base, 0x10Cu, last);
                        t29_cfg_add64(&t29_cfg_apply_nodes, 1ull);
                    }
                    node_base = b04_mem8_ptr(node);
                    t29_cfg_st32p(node_base, 0u, t29_cfg_ld32p(fp, 0x14u));
                    /* strlen(local buffer), memcpy(node+4, buffer, len) */
                    buf_len = 0u;
                    while (buf_len < 128u && bp[buf_len] != 0u) ++buf_len;
                    b04_push32(&g_esp, buf_len);
                    b04_push32(&g_esp, frame + buf_base);
                    b04_push32(&g_esp, node + 4u);
                    b04_push32(&g_esp, 0x00474C7Eu);
                    if (!t29_cfg_abi(0x004DB9C0u, b04_memcpy_entry)) return 1;
                    g_esp = frame;
                    /* copy [tag] bytes into node+0x84 */
                    {
                        uint32_t dst = 0u;
                        al = text[cur - base];
                        if (al == ']') {
                            cur += 1u;
                            t29_cfg_st32p(fp, 0x10u, cur);
                        } else {
                            for (;;) {
                                if (al == 0u || t29_cfg_delim_at(text, cur - base, span)) {
                                    t29_cfg_st32p(fp, 0x10u, cur);
                                    if (al == ']') {
                                        cur += 1u;
                                        t29_cfg_st32p(fp, 0x10u, cur);
                                    }
                                    break;
                                }
                                if (dst >= 0x80u) T29_CFG_RETURN(0u);
                                node_base[0x84u + dst++] = al;
                                ++cur;
                                al = text[cur - base];
                                if (al == ']') {
                                    t29_cfg_st32p(fp, 0x10u, cur);
                                    cur += 1u;
                                    t29_cfg_st32p(fp, 0x10u, cur);
                                    break;
                                }
                            }
                        }
                    }
                    /* 0x474CCF skip delimiter run after [tag], zero it */
                    {
                        uint32_t dstart = cur, pair;
                        al = text[cur - base];
                        pair = ((uint32_t)al << 8) |
                            ((cur + 1u < base + span) ?
                             text[cur + 1u - base] : 0u);
                        if (pair != 0x8140u &&
                            (al == 0x20u || al == 0x09u ||
                             al == 0x0Du || al == 0x0Au)) {
                            for (;;) {
                                ++cur;
                                al = text[cur - base];
                                pair = ((uint32_t)al << 8) |
                                    ((cur + 1u < base + span) ?
                                     text[cur + 1u - base] : 0u);
                                if (pair == 0x8140u) break;
                                if (!(al == 0x20u || al == 0x09u ||
                                      al == 0x0Du || al == 0x0Au)) break;
                            }
                        }
                        t29_cfg_st32p(fp, 0x10u, cur);
                        b04_push32(&g_esp, cur - dstart);
                        b04_push32(&g_esp, 0x10u);
                        b04_push32(&g_esp, dstart);
                        b04_push32(&g_esp, 0x00474D26u);
                        if (!t29_cfg_abi(0x004D82E0u, b04_memset)) return 1;
                        g_esp = frame;
                    }
                    t29_cfg_st32p(node_base, 0x104u, cur);
                    /* 0x474D41 scan bracket content until '[' or /PRE> */
                    {
                        uint32_t cl = text[cur - base];
                        if (cl != '[') {
                            for (;;) {
                                if (cl == 0u) break;
                                if (cl == '/') {
                                    if (cur + 4u < base + span &&
                                        t29_cfg_lower_is(text[cur + 1u - base], 'p') &&
                                        t29_cfg_lower_is(text[cur + 2u - base], 'r') &&
                                        t29_cfg_lower_is(text[cur + 3u - base], 'e') &&
                                        text[cur + 4u - base] == '>') {
                                        if (quote != 0u) break;
                                        quote = 1u;
                                        cur += 5u;
                                        goto tag_next_4E13;
                                    }
                                } else if (cl == '<') {
                                    if (cur + 3u < base + span &&
                                        t29_cfg_lower_is(text[cur + 1u - base], 'p') &&
                                        t29_cfg_lower_is(text[cur + 2u - base], 'r') &&
                                        t29_cfg_lower_is(text[cur + 3u - base], 'e')) {
                                        quote = (quote == 0u) ? 1u : 0u;
                                        cur += 4u;
                                        al = text[cur - base];
                                        if (al != 0u) {
                                            while (t29_cfg_delim_at(text, cur - base, span)) {
                                                ++cur;
                                                al = text[cur - base];
                                                if (al == 0u) break;
                                            }
                                        }
                                        goto tag_next_4E13;
                                    }
                                } else if (cl == '{') {
                                    g_eax = cur;
                                    b04_push32(&g_esp, arg2);
                                    b04_push32(&g_esp, arg0);
                                    b04_push32(&g_esp, 0x00474E03u);
                                    if (!t29_cfg_abi(0x00473790u, b04_archive_find_block))
                                        return 1;
                                    g_esp = frame;
                                    cur = g_eax;
                                    goto tag_next_4E13;
                                }
                                {
                                    uint32_t off = t29_cfg_dbs_end(text, span,
                                                                   cur - base, mb_table);
                                    cur = base + off;
                                }
tag_next_4E13:
                                if (cur == 0u) { cl = 0u; break; }
                                cl = text[cur - base];
                                if (cl == '[') break;
                            }
                        }
                    }
                    t29_cfg_st32p(fp, 0x10u, cur);
                    t29_cfg_st32p(node_base, 0x108u, cur - 1u);
                    /* continue inner loop at 0x474B20 */
                }

                /* 0x474EA1 inner completion */
                if (t29_cfg_ld32p(ctxp, 0x168Cu + slot_idx * 4u) == 0u)
                    T29_CFG_RETURN(0u);
                ++slot_idx;
                t29_cfg_st32p(fp, 0x14u, slot_idx);
                quote = t29_cfg_ld32p(fp, 0x18u);
                if (cur == 0u) T29_CFG_RETURN(1u);
                /* 0x474EDA -> outer loop 0x474980 */
                continue;
            }

            /* non-PRE outer path at 0x474EBE */
            if (quote != 0u) {
                cur += 1u;
                t29_cfg_st32p(fp, 0x10u, cur);
            } else {
                int lret;
                uint32_t off = cur - base;
                lret = t29_cfg_line_scan(text, span, &off);
                cur = base + off;
                t29_cfg_st32p(fp, 0x10u, cur);
                if (lret == 0) {
                    cur += 1u;
                    t29_cfg_st32p(fp, 0x10u, cur);
                }
            }
            /* 0x474EDA */
            if (cur == 0u) T29_CFG_RETURN(1u);
        }
    }

#undef T29_CFG_RETURN
}

void b04_t29_config_report(void)
{
    char line[280];
    if (t29_cfg_reported || !b04_t29_cfg_enabled()) return;
    t29_cfg_reported = 1;
    snprintf(line, sizeof(line),
             "T29_CONFIG_REPORT apply_fast=%llu apply_fallbacks=%llu "
             "bytes=%llu nodes=%llu",
             (unsigned long long)t29_cfg_ld64(&t29_cfg_apply_fast_calls),
             (unsigned long long)t29_cfg_ld64(&t29_cfg_apply_fallbacks),
             (unsigned long long)t29_cfg_ld64(&t29_cfg_apply_bytes),
             (unsigned long long)t29_cfg_ld64(&t29_cfg_apply_nodes));
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
}

#ifndef __SWITCH__
#include "host/t29_config_test.inc"
#endif

#endif /* B04_T29_CONFIG_INC */
