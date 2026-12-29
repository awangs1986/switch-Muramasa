/* PLANB T29-C stage 02/04: Win64 differential fixture for cfg_apply.
 * Included only by host/t29_config.inc (#ifndef __SWITCH__).
 *
 * Each case runs the real lifted 0x474920 wrapper (t29 mode=0) and the native
 * fast body from identical guest CPU/stack/text/ctx/node state, then compares:
 *   - eax/esp + callee-saved registers (ecx/edx are cdecl caller-clobbered)
 *   - active guest stack frame bytes (saved regs, locals, buffer, args, ret)
 *   - entire text and context objects (sentinel-padded to catch over-writes)
 *   - linked PRE nodes (same addresses via heap reclaim, same 0x180 bytes)
 *   - state-changing nested call sequence (memset/memcpy/memset_aligned,
 *     find_block, GetProcessHeap/HeapAlloc IAT sites)
 * The real config file is read only when B04_T29_CONFIG_REAL_FILE names it;
 * its bytes are never printed or committed. */

#define T29C_TEXT_CAP 0x8000u
#define T29C_CTX_CAP  0x4000u
#define T29C_STACK_CAP 0x200u
#define T29C_NODE_CAP 16u
#define T29C_TRACE_CAP 512u

typedef struct {
    const char *name;
    const char *text;
    uint32_t start_off;
    uint32_t end_off;      /* 0 => strlen(text)+1 */
    int pre_nodes;
    int map_key_off;       /* -1 => none */
    int map_val_off;
} T29Case;

static uint8_t t29c_ref_text[T29C_TEXT_CAP];
static uint8_t t29c_ref_ctx[T29C_CTX_CAP];
static uint8_t t29c_ref_stack[0xA0];
static uint8_t t29c_ref_nodes[T29C_NODE_CAP][0x180];
static uint32_t t29c_ref_node_addr[T29C_NODE_CAP];
static uint32_t t29c_ref_node_count;
static uint32_t t29c_ref_trace[T29C_TRACE_CAP];
static uint32_t t29c_ref_trace_n;
typedef struct {
    uint32_t v_eax, v_ebx, v_ecx, v_edx, v_esi, v_edi, v_ebp, v_esp;
} T29Regs;
static T29Regs t29c_ref_regs;
static B04CpuState t29c_base_cpu;
static uint32_t t29c_stack_top, t29c_text_va, t29c_ctx_va;
static uint32_t t29c_node_va[2];
static uint32_t t29c_fake_ptd, t29c_fake_mbc, t29c_fake_info;
static uint8_t t29c_pre_bytes[2][0x180];
static uint32_t t29c_saved_info, t29c_saved_table, t29c_saved_tls_ptd;
static int t29c_init_done;
static int t29c_saved_t27_on;

static uint32_t t29c_edge32(const uint8_t *p) { return t29_cfg_ld32p(p, 0u); }
static void t29c_put32(uint32_t va, uint32_t v) { b04_write32(va, v); }
static uint32_t t29c_get32(uint32_t va) { return b04_read32(va); }

static int t29c_is_pre_node(uint32_t node, const uint32_t *pre, uint32_t pre_n)
{
    for (uint32_t i = 0u; i < pre_n; ++i)
        if (pre[i] == node) return 1;
    return 0;
}

static int t29c_free_new_nodes(uint32_t ctx, const uint32_t *pre, uint32_t pre_n)
{
    HeapHandle *h = register_process_heap();
    uint32_t node, tok;
    if (h == NULL) return 0;
    tok = h->token;
    node = b04_read32(ctx + 0x1E9Cu);
    for (uint32_t guard = 0u; node != 0u && guard < 1024u; ++guard) {
        uint32_t next = b04_read32(node + 0x110u);
        if (!t29c_is_pre_node(node, pre, pre_n)) {
            int ok = 0;
            uint32_t lo = 0u, hi = 0u;
            (void)heap_free_op(tok, 0u, node, &ok, &lo, &hi);
            if (!ok) return 0;
        }
        node = next;
    }
    return node == 0u;
}

static int t29c_snap_nodes(uint32_t ctx, uint8_t *bytes, uint32_t *addrs,
                           uint32_t *count)
{
    uint32_t node = b04_read32(ctx + 0x1E9Cu);
    uint32_t n = 0u;
    while (node != 0u) {
        uint8_t *p;
        if (n >= T29C_NODE_CAP) return 0;
        p = t29_cfg_span_ptr(node, 0x180u);
        if (p == NULL) return 0;
        addrs[n] = node;
        memcpy(bytes + n * 0x180u, p, 0x180u);
        ++n;
        node = t29_cfg_ld32p(p, 0x110u);
    }
    *count = n;
    return 1;
}

static void t29c_fill_case(const T29Case *c, const uint8_t *bytes, uint32_t len)
{
    uint32_t end_off;
    uint8_t *tp = b04_mem8_ptr(t29c_text_va);
    uint8_t *cp = b04_mem8_ptr(t29c_ctx_va);
    uint8_t *sp;
    memset(tp, 0xA5, T29C_TEXT_CAP);
    if (len != 0u) memcpy(tp, bytes, len);
    if (len < T29C_TEXT_CAP) tp[len] = 0u;
    memset(cp, 0x5A, T29C_CTX_CAP);
    memset(cp + 0xE8Cu, 0, 0x1000u); /* keys/vals + node head area */
    end_off = (c->end_off != 0u) ? c->end_off : (len + 1u);
    t29c_put32(t29c_ctx_va + 0xDFCu, t29c_text_va + c->start_off);
    t29c_put32(t29c_ctx_va + 0xDF8u, t29c_text_va + end_off);
    t29c_put32(t29c_ctx_va + 0x1E9Cu, 0u);
    if (c->pre_nodes > 0) {
        uint32_t n0 = t29c_node_va[0], n1 = t29c_node_va[1];
        memset(b04_mem8_ptr(n0), 0x40, 0x180u);
        memset(b04_mem8_ptr(n1), 0x41, 0x180u);
        t29c_put32(n0 + 0x10Cu, 0u);
        t29c_put32(n0 + 0x110u, c->pre_nodes > 1 ? n1 : 0u);
        t29c_put32(n1 + 0x10Cu, n0);
        t29c_put32(n1 + 0x110u, 0u);
        t29c_put32(t29c_ctx_va + 0x1E9Cu, n0);
    }
    if (c->map_key_off >= 0) {
        t29c_put32(t29c_ctx_va + 0xE8Cu, t29c_text_va + (uint32_t)c->map_key_off);
        t29c_put32(t29c_ctx_va + 0x168Cu,
                   t29c_text_va + (uint32_t)c->map_val_off);
    }
    sp = b04_mem8_ptr(t29c_stack_top - 0xC0u);
    memset(sp, 0xA5, T29C_STACK_CAP);
    t29c_put32(t29c_stack_top, 0x00400000u);
    t29c_put32(t29c_stack_top + 4u, 0u);
    t29c_put32(t29c_stack_top + 8u, t29c_ctx_va);
    t29c_put32(t29c_stack_top + 12u, 0x44444444u);
}

static void t29c_set_cpu(void)
{
    g_b04_cpu = t29c_base_cpu;
    g_eax = 0x11111111u; g_ebx = 0x22222222u;
    g_ecx = 0x33333333u; g_edx = 0x44444444u;
    g_esi = 0x55555555u; g_edi = 0x66666666u;
    g_ebp = 0x77777777u; g_esp = t29c_stack_top;
    g_seh_ebp = 0x88888888u;
    g_pc = 0u; g_expected_ret = 0u;
}

static void t29c_read_regs(T29Regs *r)
{
    r->v_eax = g_eax; r->v_ebx = g_ebx; r->v_ecx = g_ecx; r->v_edx = g_edx;
    r->v_esi = g_esi; r->v_edi = g_edi; r->v_ebp = g_ebp; r->v_esp = g_esp;
}

static int t29c_run_case(const T29Case *c, const uint8_t *bytes, uint32_t len,
                         int verbose, int *out_ok, const char **out_why,
                         uint32_t *out_where)
{
    uint32_t pre[2], pre_n = 0u;
    int ok = 1;
    if (c->pre_nodes > 0) {
        pre[pre_n++] = t29c_node_va[0];
        if (c->pre_nodes > 1) pre[pre_n++] = t29c_node_va[1];
    }
    /* ---- reference original lifted call ---- */
    t29c_fill_case(c, bytes, len);
    t29c_set_cpu();
    t29_cfg_mode = 0;
    b04_t29_trace_n = 0u; b04_t29_trace_overflow = 0u;
    b04_t29_trace_active = 1;
    b04_archive_config_apply();
    b04_t29_trace_active = 0;
    t29c_read_regs(&t29c_ref_regs);
    memcpy(t29c_ref_text, b04_mem8_ptr(t29c_text_va), T29C_TEXT_CAP);
    memcpy(t29c_ref_ctx, b04_mem8_ptr(t29c_ctx_va), T29C_CTX_CAP);
    memcpy(t29c_ref_stack, b04_mem8_ptr(t29c_stack_top - 0x9Cu), 0xA0u);
    memcpy(t29c_ref_trace, b04_t29_trace_buf, sizeof(t29c_ref_trace));
    t29c_ref_trace_n = b04_t29_trace_n;
    if (b04_t29_trace_overflow ||
        !t29c_snap_nodes(t29c_ctx_va, &t29c_ref_nodes[0][0],
                         t29c_ref_node_addr, &t29c_ref_node_count)) {
        ok = 0; *out_why = "reference snapshot failed"; *out_where = 0u;
    }
    if (!t29c_free_new_nodes(t29c_ctx_va, pre, pre_n)) {
        ok = 0; *out_why = "reference heap free failed"; *out_where = 0u;
    }
    if (!ok) { *out_ok = 0; return 0; }

    /* ---- native fast call through the integrated wrapper ---- */
    t29c_fill_case(c, bytes, len);
    t29c_set_cpu();
    t29_cfg_mode = 1;
    b04_t29_trace_n = 0u; b04_t29_trace_overflow = 0u;
    b04_t29_trace_active = 1;
    {
        uint64_t fc0 = t29_cfg_ld64(&t29_cfg_apply_fast_calls);
        uint64_t fc1;
        b04_archive_config_apply();
        b04_t29_trace_active = 0;
        fc1 = t29_cfg_ld64(&t29_cfg_apply_fast_calls);
        if (fc1 != fc0 + 1ull) {
            ok = 0; *out_why = "fast not taken"; *out_where = 0u;
        }
    }
    {
        T29Regs fr;
        uint8_t *cur_text = b04_mem8_ptr(t29c_text_va);
        uint8_t *cur_ctx = b04_mem8_ptr(t29c_ctx_va);
        uint8_t *cur_stack = b04_mem8_ptr(t29c_stack_top - 0x9Cu);
        t29c_read_regs(&fr);
        if (ok && (fr.v_eax != t29c_ref_regs.v_eax ||
                   fr.v_ebx != t29c_ref_regs.v_ebx ||
                   fr.v_esi != t29c_ref_regs.v_esi ||
                   fr.v_edi != t29c_ref_regs.v_edi ||
                   fr.v_ebp != t29c_ref_regs.v_ebp ||
                   fr.v_esp != t29c_ref_regs.v_esp)) {
            fprintf(stderr, "T29_REG_DIFF case=%s fast=%08x/%08x/%08x/%08x/%08x/%08x/%08x/%08x ref=%08x/%08x/%08x/%08x/%08x/%08x/%08x/%08x\n",
                    c->name, fr.v_eax, fr.v_ebx, fr.v_ecx, fr.v_edx,
                    fr.v_esi, fr.v_edi, fr.v_ebp, fr.v_esp,
                    t29c_ref_regs.v_eax, t29c_ref_regs.v_ebx,
                    t29c_ref_regs.v_ecx, t29c_ref_regs.v_edx,
                    t29c_ref_regs.v_esi, t29c_ref_regs.v_edi,
                    t29c_ref_regs.v_ebp, t29c_ref_regs.v_esp);
            fflush(stderr);
            ok = 0; *out_why = "register mismatch"; *out_where = 0u;
        }
        if (ok && memcmp(cur_text, t29c_ref_text, T29C_TEXT_CAP) != 0) {
            uint32_t k = 0u;
            while (k < T29C_TEXT_CAP && cur_text[k] == t29c_ref_text[k]) ++k;
            ok = 0; *out_why = "text byte mismatch"; *out_where = k;
        }
        if (ok && memcmp(cur_ctx, t29c_ref_ctx, T29C_CTX_CAP) != 0) {
            uint32_t k = 0u;
            while (k < T29C_CTX_CAP && cur_ctx[k] == t29c_ref_ctx[k]) ++k;
            ok = 0; *out_why = "ctx byte mismatch"; *out_where = k;
        }
        if (ok && memcmp(cur_stack, t29c_ref_stack, 0xA0u) != 0) {
            uint32_t k = 0u;
            while (k < 0xA0u && cur_stack[k] == t29c_ref_stack[k]) ++k;
            ok = 0; *out_why = "stack frame mismatch"; *out_where = k;
        }
        if (ok && (b04_t29_trace_overflow || b04_t29_trace_n != t29c_ref_trace_n)) {
            ok = 0; *out_why = "call trace length mismatch";
            *out_where = b04_t29_trace_n;
        }
        if (ok && b04_t29_trace_n != 0u &&
            memcmp(b04_t29_trace_buf, t29c_ref_trace,
                   (size_t)b04_t29_trace_n * sizeof(uint32_t)) != 0) {
            uint32_t k = 0u;
            while (k < b04_t29_trace_n &&
                   b04_t29_trace_buf[k] == t29c_ref_trace[k]) ++k;
            ok = 0; *out_why = "call trace token mismatch"; *out_where = k;
        }
        if (ok) {
            uint8_t nbytes[T29C_NODE_CAP][0x180];
            uint32_t naddr[T29C_NODE_CAP], ncount = 0u;
            if (!t29c_snap_nodes(t29c_ctx_va, &nbytes[0][0], naddr, &ncount)) {
                ok = 0; *out_why = "fast node snapshot failed"; *out_where = 0u;
            } else if (ncount != t29c_ref_node_count) {
                ok = 0; *out_why = "node count mismatch"; *out_where = ncount;
            } else {
                for (uint32_t n = 0u; n < ncount && ok; ++n) {
                    if (naddr[n] != t29c_ref_node_addr[n]) {
                        ok = 0; *out_why = "node address mismatch"; *out_where = n;
                    } else if (memcmp(nbytes[n], t29c_ref_nodes[n], 0x180u) != 0) {
                        uint32_t k = 0u;
                        while (k < 0x180u &&
                               nbytes[n][k] == t29c_ref_nodes[n][k]) ++k;
                        ok = 0; *out_why = "node byte mismatch"; *out_where = k;
                    }
                }
            }
        }
    }
    if (!t29c_free_new_nodes(t29c_ctx_va, pre, pre_n)) {
        ok = 0; *out_why = "fast heap free failed"; *out_where = 0u;
    }
    if (verbose && !ok) {
        fprintf(stderr, "T29_CONFIG_DIFF_FAIL case=%s why=%s where=%u\n",
                c->name, *out_why, (unsigned)*out_where);
    }
    *out_ok = ok;
    return ok;
}

static int t29c_fallback_unchanged(const char *name, const char *why,
                                   uint32_t *wb)
{
    uint8_t before_text[T29C_TEXT_CAP], before_ctx[T29C_CTX_CAP];
    uint8_t before_stack[T29C_STACK_CAP];
    int handled;
    memcpy(before_text, b04_mem8_ptr(t29c_text_va), T29C_TEXT_CAP);
    memcpy(before_ctx, b04_mem8_ptr(t29c_ctx_va), T29C_CTX_CAP);
    memcpy(before_stack, b04_mem8_ptr(t29c_stack_top - 0xC0u), T29C_STACK_CAP);
    t29c_set_cpu();
    t29_cfg_mode = 1;
    handled = b04_t29_cfg_apply_fast();
    if (handled != 0 ||
        memcmp(before_text, b04_mem8_ptr(t29c_text_va), T29C_TEXT_CAP) != 0 ||
        memcmp(before_ctx, b04_mem8_ptr(t29c_ctx_va), T29C_CTX_CAP) != 0 ||
        memcmp(before_stack, b04_mem8_ptr(t29c_stack_top - 0xC0u),
               T29C_STACK_CAP) != 0) {
        fprintf(stderr, "T29_CONFIG_FALLBACK_FAIL name=%s handled=%d\n",
                name, handled);
        (void)why; (void)wb;
        return 0;
    }
    return 1;
}

static const T29Case t29c_cases[] = {
    {"empty", "", 0u, 0u, 0, -1, 0},
    {"plain_lines", "alpha=1\r\nbeta=2\ngamma=3\r\n", 0u, 0u, 0, -1, 0},
    {"comments_dot",
     "// comment\r\n/* outer /* nested */ still */\r\nalpha=1\r\n.continued\r\nomega",
     0u, 0u, 0, -1, 0},
    {"cp936_comment",
     "\x81\x40" "// cp comment\r\n\x81\x40" "key=val\r\n" "tail",
     0u, 0u, 0, -1, 0},
    {"simple_pre", "<PRE>\r\nfoo=1\r\n</PRE>\r\ntail", 0u, 0u, 0, -1, 0},
    {"pre_named_bracket",
     "<pre Name>\r\n[tag1]\r\nvalue=1\r\n</pre>\r\ntail",
     0u, 0u, 0, -1, 0},
    {"pre_two_brackets",
     "<PRE A>\r\n[first one]\r\nx\r\n[second]\r\ny\r\n</PRE>\r\n",
     0u, 0u, 0, -1, 0},
    {"pre_duplicate_keys",
     "<PRE A>[same]\nfoo\n[other]\nbar\n</PRE>\n<PRE A>[same]\nbaz\n</PRE>\n",
     0u, 0u, 0, -1, 0},
    {"pre_nodes_two", "<PRE X>[one]\n[two]\n</PRE>\n", 0u, 0u, 2, -1, 0},
    {"pre_nodes_one_map", "<PRE old>[a]\nbody\n</PRE>\n<PRE new>[b]\nend\n</PRE>\n",
     0u, 0u, 1, 0, 25},
    {"remap_existing", "lead\n<PRE old>[a]\nbody\n</PRE>\n<PRE new>[b]\nend\n</PRE>\n",
     0u, 0u, 0, 5, 30},
    {"cp936_delims_pre",
     "<PRE\x81\x40Name\x81\x40>\r\n[Tag\x81\x40One]\r\nbody\r\n</PRE>\r\n",
     0u, 0u, 0, -1, 0},
    {"quoted_pre",
     "\"<PRE fake>\"\r\n</PRE>\r\n\"tail\"", 0u, 0u, 0, -1, 0},
    {"slash_close", "<PRE x>[a]/PRE>tail", 0u, 0u, 0, -1, 0},
    {"empty_tag", "<PRE X>[]</PRE>", 0u, 0u, 0, -1, 0},
    {"multi_sections",
     "head\n<PRE one>[a]\r\nline\r\n</PRE>\r\nmid\n<PRE two>[b]\r\nline\r\n</PRE>\r\ntail",
     0u, 0u, 0, -1, 0},
    {"continuation_in_pre",
     "<PRE x>\r\n.a\r\nb\r\n</PRE>", 0u, 0u, 0, -1, 0},
    {"pre_inside_bracket",
     "<PRE x>[t]<PRE inner> /PRE></PRE>", 0u, 0u, 0, -1, 0},
    {"all_ascii_comment_lines",
     "line1\r\n// c1\r\nline2\r\n/* b1 /* b2 */ b3 */\r\nline3\r\n",
     0u, 0u, 0, -1, 0},
    {"trunc_boundary", "abcdef", 5u, 9u, 0, -1, 0},
    {"start_at_nul", "abc", 3u, 0u, 0, -1, 0}
};

static int t29c_bench_workload(char *dst, uint32_t cap)
{
    const char *part =
        "// bench comment\r\n"
        "<PRE first>\r\n[alpha]\r\nline one=1\r\n[beta]\r\nline two=2\r\n</PRE>\r\n"
        "/* outer /* nested */ block */\r\n"
        "<PRE second>\r\n[gamma]\r\nbody=\x81\x40" "value\r\n</PRE>\r\n"
        "tail=1\r\n";
    uint32_t n = 0u, plen = (uint32_t)strlen(part);
    while (n + plen + 1u <= cap) {
        memcpy(dst + n, part, plen);
        n += plen;
    }
    dst[n] = 0;
    return (int)n;
}

static void t29c_sort_u64(uint64_t *a, uint32_t n)
{
    for (uint32_t i = 0u; i < n; ++i)
        for (uint32_t j = i + 1u; j < n; ++j)
            if (a[j] < a[i]) { uint64_t t = a[i]; a[i] = a[j]; a[j] = t; }
}

int b04_t29_config_selftest(void)
{
    int ok = 1;
    uint32_t passed = 0u, fallback_passed = 0u, real_cases = 0u;
    uint32_t trace_tokens = 0u, trace_cases = 0u;
    uint32_t node_cases = 0u, max_nodes = 0u;
    uint64_t fast_total0 = 0ull, fast_total1 = 0ull;
    uint32_t i;
    int default_off = 0;
    B04CpuState saved_cpu = g_b04_cpu;
    uint32_t saved_pc = g_pc, saved_expected = g_expected_ret;
    uint32_t saved_esp = g_esp, saved_eax = g_eax;
    int saved_trace = b04_t29_trace_active;
    int saved_book = b04_mem_bookkeeping;
    const char *why = "";
    uint32_t where = 0u;

    if (getenv("B04_NATIVE_SELFTEST") != NULL &&
        getenv("B04_NATIVE_SELFTEST")[0] == '0') return 1;
    b04_mem_bookkeeping = 0;
    t29c_saved_t27_on = b04_t27_on;
    b04_t27_on = 0;
    t29c_base_cpu = saved_cpu;

    if (!t29c_init_done) {
        uint32_t *nodes = t29c_node_va;
        t29c_stack_top = b04_nat_scratch_alloc(0x4000u) + 0x3000u;
        t29c_text_va = b04_nat_scratch_alloc(T29C_TEXT_CAP);
        t29c_ctx_va = b04_nat_scratch_alloc(T29C_CTX_CAP);
        nodes[0] = b04_nat_scratch_alloc(0x180u);
        nodes[1] = b04_nat_scratch_alloc(0x180u);
        t29c_fake_ptd = b04_nat_scratch_alloc(0x400u);
        t29c_fake_mbc = b04_nat_scratch_alloc(0x400u);
        if (!t29c_stack_top || !t29c_text_va || !t29c_ctx_va ||
            !nodes[0] || !nodes[1] || !t29c_fake_ptd || !t29c_fake_mbc) {
            b04_t27_on = t29c_saved_t27_on;
            return 0;
        }
        t29c_saved_info = b04_read32(0x005336F8u);
        t29c_saved_table = b04_read32(0x00533518u);
        t29c_saved_tls_ptd = tls_mbc_ptd;
        t29c_fake_info = t29c_fake_mbc + 0x200u;
        memset(b04_mem8_ptr(t29c_fake_ptd), 0, 0x400u);
        memset(b04_mem8_ptr(t29c_fake_mbc), 0, 0x400u);
        b04_write32(t29c_fake_ptd + 0x6Cu, t29c_fake_info);
        b04_write32(t29c_fake_ptd + 0x68u, t29c_fake_mbc);
        b04_write32(0x005336F8u, t29c_fake_info);
        b04_write32(0x00533518u, t29c_fake_mbc);
        for (i = 0u; i < 0x100u; ++i) {
            uint32_t is_lead = (i >= 0x81u && i <= 0xFEu) ? 4u : 0u;
            b04_write8(t29c_fake_mbc + 0x1Du + i, (uint8_t)is_lead);
        }
        tls_mbc_ptd = t29c_fake_ptd;
        t29c_init_done = 1;
    }


    /* Default OFF gate: no env marker -> mode -1 must resolve to 0. */
    t29_cfg_mode = -1;
    default_off = (b04_t29_cfg_enabled() == 0) ? 1 : 0;
    if (!default_off) ok = 0;
    fast_total0 = t29_cfg_ld64(&t29_cfg_apply_fast_calls);

    for (i = 0u; i < (uint32_t)(sizeof(t29c_cases) / sizeof(t29c_cases[0])); ++i) {
        const T29Case *c = &t29c_cases[i];
        const uint8_t *bytes = (const uint8_t *)c->text;
        uint32_t len = (uint32_t)strlen(c->text);
        if (!t29c_run_case(c, bytes, len, 1, &ok, &why, &where)) {
            fprintf(stderr, "T29_CONFIG_DIFF_FAIL case=%s why=%s where=%u\n",
                    c->name, why, (unsigned)where);
            ok = 0;
            break;
        }
        if (t29c_ref_trace_n != 0u) { trace_tokens += t29c_ref_trace_n; ++trace_cases; }
        if (t29c_ref_node_count > max_nodes) max_nodes = t29c_ref_node_count;
        if (t29c_ref_node_count != 0u) ++node_cases;
        ++passed;
    }

    /* Optional real config text: path only; bytes are never logged/committed. */
    {
        const char *real_path = getenv("B04_T29_CONFIG_REAL_FILE");
        if (ok && real_path != NULL && real_path[0] != 0) {
            FILE *rf = fopen(real_path, "rb");
            if (rf != NULL) {
                static uint8_t real_buf[T29C_TEXT_CAP];
                size_t got = fread(real_buf, 1u, T29C_TEXT_CAP - 1u, rf);
                fclose(rf);
                if (got > 0u && got < T29C_TEXT_CAP - 1u) {
                    T29Case rc = {"real_config", "", 0u, 0u, 0, -1, 0};
                    if (!t29c_run_case(&rc, real_buf, (uint32_t)got, 1,
                                       &ok, &why, &where)) {
                        fprintf(stderr,
                                "T29_CONFIG_DIFF_FAIL case=real_config why=%s where=%u\n",
                                why, (unsigned)where);
                        ok = 0;
                    } else {
                        real_cases = 1u;
                        if (t29c_ref_trace_n != 0u) {
                            trace_tokens += t29c_ref_trace_n; ++trace_cases;
                        }
                        if (t29c_ref_node_count > max_nodes)
                            max_nodes = t29c_ref_node_count;
                        if (t29c_ref_node_count != 0u) ++node_cases;
                    }
                } else {
                    ok = 0;
                    fprintf(stderr, "T29_CONFIG_REAL_READ_FAIL\n");
                }
            } else {
                ok = 0;
                fprintf(stderr, "T29_CONFIG_REAL_OPEN_FAIL\n");
            }
        }
    }


    fast_total1 = t29_cfg_ld64(&t29_cfg_apply_fast_calls);
    if (fast_total1 - fast_total0 != (uint64_t)passed + (uint64_t)real_cases) {
        ok = 0;
        fprintf(stderr, "T29_CONFIG_COVERAGE_FAIL fast_delta=%llu expected=%u\n",
                (unsigned long long)(fast_total1 - fast_total0),
                (unsigned)(passed + real_cases));
    }
    if (trace_cases == 0u || trace_tokens == 0u || max_nodes == 0u ||
        node_cases == 0u) {
        ok = 0;
        fprintf(stderr, "T29_CONFIG_COVERAGE_FAIL trace_cases=%u tokens=%u max_nodes=%u node_cases=%u\n",
                (unsigned)trace_cases, (unsigned)trace_tokens,
                (unsigned)max_nodes, (unsigned)node_cases);
    }

    /* ---- fallback-before-write counterexamples ---- */
    if (ok) {
        /* 1: ctx pointer unavailable / too small */
        T29Case base = {"valid_plain", "alpha=1\r\n", 0u, 0u, 0, -1, 0};
        t29c_fill_case(&base, (const uint8_t *)base.text,
                       (uint32_t)strlen(base.text));
        {
            uint32_t old_ctx = t29c_ctx_va;
            t29c_put32(t29c_stack_top + 8u, 0u);
            if (!t29c_fallback_unchanged("ctx_null", "null ctx", &where)) ok = 0;
            else ++fallback_passed;
            t29c_put32(t29c_stack_top + 8u, old_ctx);
        }
        if (ok) {
            /* 2: bookkeeping active */
            b04_mem_bookkeeping = 1;
            if (!t29c_fallback_unchanged("bookkeeping", "bookkeeping", &where)) ok = 0;
            else ++fallback_passed;
            b04_mem_bookkeeping = 0;
        }
        if (ok) {
            /* 3: unmapped start pointer */
            t29c_put32(t29c_ctx_va + 0xDFCu, 0x10u);
            if (!t29c_fallback_unchanged("start_unmapped", "um", &where)) ok = 0;
            else ++fallback_passed;
            t29c_put32(t29c_ctx_va + 0xDFCu, t29c_text_va);
        }
        if (ok) {
            /* 4: header token >=128 bytes */
            static char long_hdr[512];
            uint32_t n = 0u;
            T29Case lc = {"long_hdr", "", 0u, 0u, 0, -1, 0};
            memcpy(long_hdr + n, "<PRE ", 5u); n += 5u;
            memset(long_hdr + n, 'A', 130u); n += 130u;
            memcpy(long_hdr + n, ">\n</PRE>\n", 9u); n += 9u;
            long_hdr[n] = 0;
            t29c_fill_case(&lc, (const uint8_t *)long_hdr, n);
            if (!t29c_fallback_unchanged("long_header", "long header", &where)) ok = 0;
            else ++fallback_passed;
        }
        if (ok) {
            /* 5: bracket tag >=128 bytes */
            static char long_tag[512];
            uint32_t n = 0u;
            T29Case lc = {"long_tag", "", 0u, 0u, 0, -1, 0};
            memcpy(long_tag + n, "<PRE x>[", 8u); n += 8u;
            memset(long_tag + n, 'B', 130u); n += 130u;
            memcpy(long_tag + n, "]</PRE>\n", 8u); n += 8u;
            long_tag[n] = 0;
            t29c_fill_case(&lc, (const uint8_t *)long_tag, n);
            if (!t29c_fallback_unchanged("long_tag", "long tag", &where)) ok = 0;
            else ++fallback_passed;
        }
        if (ok) {
            /* 6: unbalanced open PRE */
            T29Case uc = {"unbalanced", "<PRE x>[a]", 0u, 0u, 0, -1, 0};
            t29c_fill_case(&uc, (const uint8_t *)uc.text,
                           (uint32_t)strlen(uc.text));
            if (!t29c_fallback_unchanged("unbalanced", "unbalanced", &where)) ok = 0;
            else ++fallback_passed;
        }
        if (ok) {
            /* 7: key table full */
            uint32_t *cp = (uint32_t *)b04_mem8_ptr(t29c_ctx_va);
            T29Case fc = {"keys_full", "alpha=1\r\n", 0u, 0u, 0, -1, 0};
            t29c_fill_case(&fc, (const uint8_t *)fc.text,
                           (uint32_t)strlen(fc.text));
            for (i = 0u; i < 512u; ++i)
                cp[(0xE8Cu / 4u) + i] = 0x12340000u + i;
            if (!t29c_fallback_unchanged("keys_full", "keys full", &where)) ok = 0;
            else ++fallback_passed;
        }
        if (ok) {
            /* 8: invalid existing node pointer */
            T29Case nc = {"bad_node", "<PRE x>[a]</PRE>", 0u, 0u, 0, -1, 0};
            t29c_fill_case(&nc, (const uint8_t *)nc.text,
                           (uint32_t)strlen(nc.text));
            t29c_put32(t29c_ctx_va + 0x1E9Cu, 0x10u);
            if (!t29c_fallback_unchanged("bad_node", "bad node", &where)) ok = 0;
            else ++fallback_passed;
        }
        if (ok) {
            /* 9: end pointer beyond validated mapping */
            T29Case ec = {"bad_end", "alpha=1\r\n", 0u, 0u, 0, -1, 0};
            t29c_fill_case(&ec, (const uint8_t *)ec.text,
                           (uint32_t)strlen(ec.text));
            t29c_put32(t29c_ctx_va + 0xDF8u, t29c_text_va + 0x20000u);
            if (!t29c_fallback_unchanged("bad_end", "bad end", &where)) ok = 0;
            else ++fallback_passed;
        }
        if (ok) {
            /* 10: ctx.DFC=0 returns success through the fast body (handled) */
            T29Case zc = {"start_zero_ctx", "alpha=1\r\n", 0u, 0u, 0, -1, 0};
            t29c_fill_case(&zc, (const uint8_t *)zc.text,
                           (uint32_t)strlen(zc.text));
            t29c_put32(t29c_ctx_va + 0xDFCu, 0u);
            t29c_set_cpu();
            t29_cfg_mode = 1;
            if (b04_t29_cfg_apply_fast() != 1 || g_eax != 1u) {
                ok = 0;
                fprintf(stderr, "T29_CONFIG_FALLBACK_FAIL name=start_zero_ctx\n");
            } else ++fallback_passed;
        }
        if (ok) {
            /* 11: mode disabled returns 0 without write */
            t29c_fill_case(&base, (const uint8_t *)base.text,
                           (uint32_t)strlen(base.text));
            t29c_set_cpu();
            t29_cfg_mode = 0;
            {
                uint8_t before_ctx[T29C_CTX_CAP];
                memcpy(before_ctx, b04_mem8_ptr(t29c_ctx_va), T29C_CTX_CAP);
                if (b04_t29_cfg_apply_fast() != 0 ||
                    memcmp(before_ctx, b04_mem8_ptr(t29c_ctx_va), T29C_CTX_CAP) != 0) {
                    ok = 0;
                    fprintf(stderr, "T29_CONFIG_FALLBACK_FAIL name=disabled\n");
                } else ++fallback_passed;
            }
        }
    }

    /* ---- fixed workload timing: 7 samples per path, median and tail ---- */
    {
        static char bench_tpl[4096];
        static uint64_t ref_us[7], fast_us[7];
        uint32_t wlen = 0u, samples = 7u, loops = 300u;
        int bench_ok = 1;
        uint32_t k;
        T29Case bc = {"bench", "", 0u, 0u, 0, -1, 0};
        wlen = (uint32_t)t29c_bench_workload(bench_tpl, sizeof(bench_tpl));
        if (ok) {
            for (uint32_t s = 0u; s < samples; ++s) {
                uint64_t acc = 0ull;
                for (k = 0u; k < loops; ++k) {
                    uint64_t t0, t1;
                    t29c_fill_case(&bc, (const uint8_t *)bench_tpl, wlen);
                    t29c_set_cpu();
                    t29_cfg_mode = 0;
                    t0 = b04_t26_tick();
                    b04_archive_config_apply();
                    t1 = b04_t26_tick();
                    acc += (t1 >= t0) ? (t1 - t0) : 0ull;
                    if (!t29c_free_new_nodes(t29c_ctx_va, NULL, 0u)) bench_ok = 0;
                }
                ref_us[s] = acc;
                acc = 0ull;
                for (k = 0u; k < loops; ++k) {
                    uint64_t t0, t1;
                    t29c_fill_case(&bc, (const uint8_t *)bench_tpl, wlen);
                    t29c_set_cpu();
                    t29_cfg_mode = 1;
                    t0 = b04_t26_tick();
                    if (b04_t29_cfg_apply_fast() != 1) bench_ok = 0;
                    t1 = b04_t26_tick();
                    acc += (t1 >= t0) ? (t1 - t0) : 0ull;
                    if (!t29c_free_new_nodes(t29c_ctx_va, NULL, 0u)) bench_ok = 0;
                }
                fast_us[s] = acc;
            }
            t29c_sort_u64(ref_us, samples);
            t29c_sort_u64(fast_us, samples);
            if (!bench_ok || fast_us[0] == 0ull) ok = 0;
            fprintf(stderr,
                    "T29_CONFIG_BENCH ok=%d workload_bytes=%u loops=%u samples=%u "
                    "ref_min_us=%llu ref_median_us=%llu ref_p95_us=%llu ref_max_us=%llu "
                    "fast_min_us=%llu fast_median_us=%llu fast_p95_us=%llu fast_max_us=%llu "
                    "speedup_x100=%llu\n",
                    bench_ok, (unsigned)wlen, (unsigned)loops, (unsigned)samples,
                    (unsigned long long)ref_us[0],
                    (unsigned long long)ref_us[samples / 2u],
                    (unsigned long long)ref_us[(samples * 95u + 99u) / 100u - 1u],
                    (unsigned long long)ref_us[samples - 1u],
                    (unsigned long long)fast_us[0],
                    (unsigned long long)fast_us[samples / 2u],
                    (unsigned long long)fast_us[(samples * 95u + 99u) / 100u - 1u],
                    (unsigned long long)fast_us[samples - 1u],
                    (unsigned long long)(fast_us[samples / 2u] ?
                        (ref_us[samples / 2u] * 100ull / fast_us[samples / 2u]) : 0ull));
        }
    }

    /* restore environment/state */
    b04_write32(0x005336F8u, t29c_saved_info);
    b04_write32(0x00533518u, t29c_saved_table);
    tls_mbc_ptd = t29c_saved_tls_ptd;
    b04_mem_bookkeeping = saved_book;
    b04_t27_on = t29c_saved_t27_on;
    t29_cfg_mode = 0;
    b04_t29_trace_active = saved_trace;
    b04_t29_trace_n = 0u;
    b04_t29_trace_overflow = 0u;
    g_b04_cpu = saved_cpu;
    g_pc = saved_pc;
    g_expected_ret = saved_expected;
    g_eax = saved_eax;
    g_esp = saved_esp;

    fprintf(stderr,
            "T29_CONFIG_SELFTEST ok=%d cases=%u fallback_cases=%u real_cases=%u "
            "default_off=%d fast_calls=%llu trace_tokens=%u trace_cases=%u "
            "node_cases=%u max_nodes=%u\n",
            ok, (unsigned)passed, (unsigned)fallback_passed, (unsigned)real_cases,
            default_off,
            (unsigned long long)(fast_total1 - fast_total0),
            (unsigned)trace_tokens, (unsigned)trace_cases,
            (unsigned)node_cases, (unsigned)max_nodes);
    fflush(stderr);
    return ok;
}
