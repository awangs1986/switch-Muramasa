/* Stage 7: batch plain bytes in 474920 without replacing the parser.
 * Keep the final iteration in the lifted body: it restores the exact
 * register outputs and the original return slot, even at the range end.
 * No memoized guest pointers. Mode is set once, before guest startup. */
unsigned b04_s7_scan;
static volatile uint64_t s7_outer, s7_inner;

static void b04_s7_init(void)
{
    const char *opt;
#ifdef __SWITCH__
    char buf[24] = {0};
    FILE *f = fopen("sdmc:/muramasa/b04-s7-scan.txt", "rb");
    if (f) {
        if (fgets(buf, sizeof buf, f)) buf[strcspn(buf, "\r\n \t")] = 0;
        fclose(f);
    }
    opt = buf;
#else
    opt = getenv("B04_S7_SCAN");
#endif
    b04_s7_scan = 0;
    if (opt) {
        if (strcmp(opt, "cfg") == 0) b04_s7_scan = 1u;
        else if (strcmp(opt, "rewrite") == 0) b04_s7_scan = 2u;
        else if (strcmp(opt, "both") == 0) b04_s7_scan = 3u;
    }
    b04_horizontal_prefix_filter((b04_s7_scan & 2u) != 0u);
    if (b04_s7_scan) b04_sw_evidence("S7_SCAN enabled");
}

void b04_s7_report(void)
{
    if (!b04_s7_scan) return;
    char line[128];
    snprintf(line, sizeof line, "S7_SCAN mode=%u outer_bytes=%llu inner_bytes=%llu",
             b04_s7_scan, (unsigned long long)t28_cfg_ld64(&s7_outer),
             (unsigned long long)t28_cfg_ld64(&s7_inner));
    b04_sw_evidence(line);
}

/* Limit the read to one live allocation, away from the caller stack and
 * all mutable remap entries. Only the native ordinary-byte leaf is pure. */
uint32_t b04_s7_last_plain(uint32_t ptr, uint32_t ctx, uint32_t sp, int inner)
{
    if (!ptr || !b04_native_leaves_enabled || b04_mem_bookkeeping || g_pc ||
        b04_pc_diag_active || watch_active || startupinfo_watch_active ||
        obj_watch_on || b04_slot_on || sp < 64u || sp > UINT32_MAX - 32u)
        return ptr;
#ifndef __SWITCH__
    if (b04_t29_trace_active) return ptr;
#endif
    uint32_t n = b04_blit_avail(ptr);
    if (n > 4096u) n = 4096u;
    if (n < 3u || ptr > UINT32_MAX - n ||
        !(ptr + n <= sp - 64u || ptr >= sp + 32u)) return ptr;
    const uint8_t *src = t14_heap_known(ptr, n);
    if (!src) return ptr;
    uint32_t pos = 0u, last = 0u;
    if (inner) {
        /* Match b04_nat_mbbtombc_lead exactly. A nontrivial CRT locale or
         * an incomplete trailing pair must execute through the original. */
        if (!tls_mbc_ptd) return ptr;
        uint32_t table = b04_read32(tls_mbc_ptd + 0x68u);
        if (!table || table > UINT32_MAX - 0x11du ||
            table != b04_read32(0x00533518u) ||
            b04_read32(tls_mbc_ptd + 0x6cu) != b04_read32(0x005336f8u) ||
            b04_blit_avail(table + 0x1du) < 256u) return ptr;
        const uint8_t *lead = b04_mem8_ptr(table + 0x1du);
        if (!lead) return ptr;
        while (pos + 1u < n) {
            uint8_t c = src[pos];
            if (!c || c == '[' || c == '<' || c == '/' || c == '{') break;
            last = pos;
            pos += ((lead[c] & 4u) && src[pos + 1u]) ? 2u : 1u;
        }
    } else {
        /* 474980 compares against end-4, performs a remap lookup, then
         * scans for quotes, PRE, comments and newlines. Stop before all
         * of them. The remap table is neither sorted nor persistent. */
        if (!ctx || ctx > UINT32_MAX - 0x1e8cu ||
            !(ctx + 0x1e8cu <= sp - 64u || ctx >= sp + 32u)) return ptr;
        const uint8_t *obj = t14_heap_known(ctx, 0x1e8cu);
        if (!obj) return ptr;
        uint32_t end;
        memcpy(&end, obj + 0xdf8u, sizeof end);
        if (end < 4u || ptr >= end - 4u) return ptr;
        if (n > end - 4u - ptr) n = end - 4u - ptr;
        while (pos < n) {
            uint8_t c = src[pos];
            if (!c || c == '"' || c == '<' || c == '/' || c == '\r' || c == '\n') break;
            last = pos++;
        }
        if (last < 2u) return ptr;
        for (unsigned i = 0; i < 512u; ++i) {
            uint32_t key;
            memcpy(&key, obj + 0xe8cu + 4u*i, sizeof key);
            if (!key) break;
            if (key >= ptr && key - ptr <= last) {
                if (key - ptr <= 2u) return ptr;
                last = key - ptr - 1u;
            }
        }
    }
    if (last) t28_cfg_add64(inner ? &s7_inner : &s7_outer, last);
    return ptr + last;
}
