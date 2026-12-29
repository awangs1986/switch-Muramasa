/* Stage32 runtime: immutable offline pure-scan boundaries.
 * Default off.  Only pure-scan bytes from the thread-3 loader stack/heap are
 * ever written by the explicit capture mode.  No guest pointer survives a
 * call; every hit re-resolves the live heap mapping and checks independent
 * heap/stack/watch/canvas disjointness before comparing or writing. */
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
#include "host/s32_pack.h"

static unsigned s32_mode;            /* 0 off, 1 native, 2 verify */
static int s32_capture_enabled;
static int s32_pack_loaded;
static S32Pack s32_pack;
static int s32_busy_gbal, s32_busy_block, s32_busy_line;
static int s32_pack_entries, s32_pack_bytes;

enum { S32_ST_GBAL = 0, S32_ST_BLOCK = 1, S32_ST_LINE = 2, S32_ST_N };
typedef struct {
    volatile uint32_t tried, taken, checked, bad;
    volatile uint64_t bytes;
} S32Stats;
static S32Stats s32_stats[S32_ST_N];

static void s32_stat_add32(volatile uint32_t *p, uint32_t v)
{
    b04_p2_atomic_add(p, v);
}
static void s32_stat_add64(volatile uint64_t *p, uint64_t v)
{
    __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
}

/* ---------------- capture (debug only, exclusive create) --------------- */
static FILE *s32_cap_f;
static uint32_t s32_cap_count, s32_cap_bytes, s32_cap_crc;
static int s32_cap_failed, s32_cap_full;
/* Per-kind independent budgets; short records cannot exhaust the reserve
 * needed by longer chapter segments. */
enum {
    S32_CAP_KIND_BYTES = S32_CAPTURE_MAX_BYTES / 2u,
    S32_CAP_KIND_RECORDS = S32_CAPTURE_MAX_RECORDS / 2u,
    S32_CAP_SHORT_BYTES = 32768u,
    S32_CAP_SHORT_RECORDS = 128u,
    S32_CAP_LONG_LEN = 128u,
    S32_CAP_MIN_GBAL = 8u,
    S32_CAP_MIN_LINE = 16u
};
static uint32_t s32_cap_seen[256][4]; /* tag,flags,len,crc ring: debug dedup */
static unsigned s32_cap_seen_n, s32_cap_seen_at;
static uint32_t s32_cap_kind_bytes[4], s32_cap_kind_records[4];
static uint32_t s32_cap_short_bytes[4], s32_cap_short_records[4];
static uint8_t s32_cap_scratch[32 + S32_CAPTURE_MAX_RECORD];

static void s32_cap_open(void)
{
    uint8_t hdr[16];
    if (s32_cap_f || s32_cap_failed) return;
    s32_cap_f = fopen("sdmc:/muramasa/b04-s32-source.bin", "wbx");
    if (!s32_cap_f) { s32_cap_failed = 1; return; }
    memcpy(hdr, S32_SOURCE_MAGIC, 8);
    hdr[8] = S32_FORMAT_VERSION; hdr[9] = 0; hdr[10] = 0; hdr[11] = 0;
    hdr[12] = 0; hdr[13] = 0; hdr[14] = 0; hdr[15] = 0;
    if (fwrite(hdr, 1, 16, s32_cap_f) != 16) { s32_cap_failed = 1; return; }
    s32_cap_crc = s32_crc32(hdr, 16);
    s32_cap_bytes = 16;
}

static void s32_cap_write(uint32_t tag, uint32_t flags,
                          const uint8_t *payload, uint32_t len)
{
    uint8_t hdr[16];
    uint32_t crc, need;
    int is_long;
    if (!s32_capture_enabled || s32_cap_failed || s32_cap_full) return;
    if (tag < 1u || tag > 3u || !payload || !len ||
        len > S32_CAPTURE_MAX_RECORD) return;
    need = 16u + len;
    if (s32_cap_count >= S32_CAPTURE_MAX_RECORDS ||
        s32_cap_bytes > S32_CAPTURE_MAX_BYTES - 16u - need) {
        s32_cap_full = 1;
        return;
    }
    if (s32_cap_kind_records[tag] >= S32_CAP_KIND_RECORDS ||
        s32_cap_kind_bytes[tag] > S32_CAP_KIND_BYTES - need)
        return;
    is_long = len >= S32_CAP_LONG_LEN;
    if (!is_long &&
        (s32_cap_short_records[tag] >= S32_CAP_SHORT_RECORDS ||
         s32_cap_short_bytes[tag] > S32_CAP_SHORT_BYTES - need))
        return;
    crc = s32_crc32(payload, len);
    for (unsigned i = 0; i < s32_cap_seen_n; ++i) {
        if (s32_cap_seen[i][0] == tag && s32_cap_seen[i][1] == flags &&
            s32_cap_seen[i][2] == len && s32_cap_seen[i][3] == crc) return;
    }
    if (!s32_cap_f) s32_cap_open();
    if (s32_cap_failed || !s32_cap_f) return;
    hdr[0]=(uint8_t)tag; hdr[1]=(uint8_t)(tag>>8); hdr[2]=(uint8_t)(tag>>16); hdr[3]=(uint8_t)(tag>>24);
    hdr[4]=(uint8_t)len; hdr[5]=(uint8_t)(len>>8); hdr[6]=(uint8_t)(len>>16); hdr[7]=(uint8_t)(len>>24);
    hdr[8]=(uint8_t)crc; hdr[9]=(uint8_t)(crc>>8); hdr[10]=(uint8_t)(crc>>16); hdr[11]=(uint8_t)(crc>>24);
    hdr[12]=(uint8_t)flags; hdr[13]=(uint8_t)(flags>>8); hdr[14]=(uint8_t)(flags>>16); hdr[15]=(uint8_t)(flags>>24);
    if (fwrite(hdr, 1, 16, s32_cap_f) != 16 ||
        (len && fwrite(payload, 1, len, s32_cap_f) != len)) {
        s32_cap_failed = 1;
        return;
    }
    s32_cap_crc = s32_crc32_update(s32_cap_crc, hdr, 16);
    s32_cap_crc = s32_crc32_update(s32_cap_crc, payload, len);
    s32_cap_bytes += need;
    ++s32_cap_count;
    ++s32_cap_kind_records[tag];
    s32_cap_kind_bytes[tag] += need;
    if (!is_long) {
        ++s32_cap_short_records[tag];
        s32_cap_short_bytes[tag] += need;
    }
    {
        unsigned slot = s32_cap_seen_at++ & 255u;
        s32_cap_seen[slot][0] = tag;
        s32_cap_seen[slot][1] = flags;
        s32_cap_seen[slot][2] = len;
        s32_cap_seen[slot][3] = crc;
        if (s32_cap_seen_n < 256u) ++s32_cap_seen_n;
    }
}

static void s32_cap_finish(void)
{
    uint8_t end[16];
    if (s32_cap_f) {
        memset(end, 0, sizeof end);
        end[0]=0xFF; end[1]=0xFF; end[2]=0xFF; end[3]=0xFF;
        end[4]=(uint8_t)s32_cap_count; end[5]=(uint8_t)(s32_cap_count>>8);
        end[6]=(uint8_t)(s32_cap_count>>16); end[7]=(uint8_t)(s32_cap_count>>24);
        end[8]=(uint8_t)s32_cap_crc; end[9]=(uint8_t)(s32_cap_crc>>8);
        end[10]=(uint8_t)(s32_cap_crc>>16); end[11]=(uint8_t)(s32_cap_crc>>24);
        if (fwrite(end, 1, 16, s32_cap_f) != 16) s32_cap_failed = 1;
        if (fclose(s32_cap_f) != 0) s32_cap_failed = 1;
        s32_cap_f = NULL;
    }
    if (s32_capture_enabled) {
        char line[192];
        snprintf(line, sizeof line,
                 "S32_CAPTURE records=%u bytes=%u status=%s gbal=%u line=%u",
                 (unsigned)s32_cap_count, (unsigned)s32_cap_bytes,
                 s32_cap_failed ? "fail" : (s32_cap_full ? "full" : "ok"),
                 (unsigned)s32_cap_kind_records[S32_KIND_GBAL],
                 (unsigned)s32_cap_kind_records[S32_KIND_LINE]);
        b04_sw_evidence(line);
    }
}

/* ---------------- guards and source/lead helpers ----------------------- */
static int s32_guard(uint32_t sp, uint32_t below, uint32_t above)
{
    const T08Stack *s = &t08_stacks[3];
    if (b04_thread_id != 3 || !s9_safe() || g_pc || g_df ||
        b04_pc_mode != 1 || b04_verify_mem || g_iat_watch_enabled != 2 ||
        (b04_t08_flags & (T08_ABI | T08_VERIFY | T08_MEASURE)) != T08_ABI)
        return 0;
    if (!s->ptr || !s->va || s->size < above ||
        s->size > UINT32_MAX - s->va || (sp & 3u) || sp < s->va ||
        sp - s->va < below || sp - s->va > s->size - above) return 0;
    if (b04_mem8_ptr(s->va) != s->ptr ||
        b04_mem8_ptr(s->va + s->size - 1u) != s->ptr + s->size - 1u)
        return 0;
    if (g_iat_watch_slot >= s->va && g_iat_watch_slot - s->va < s->size) return 0;
#if defined(B04_GPU)
    if (t15_in_blit_capture) return 0;
#endif
    return 1;
}

static int s32_stack_span(uint32_t va, uint32_t n, uint32_t *off_out)
{
    const T08Stack *s = &t08_stacks[3];
    if (b04_thread_id != 3 || !s->ptr || !s->va || !n || s->size < n ||
        s->size > UINT32_MAX - s->va || (va & 3u) || va < s->va ||
        va - s->va > s->size - n) return 0;
    if (b04_mem8_ptr(va) != s->ptr + (va - s->va)) return 0;
    if (off_out) *off_out = va - s->va;
    return 1;
}

static int s32_stack_read32(uint32_t va, uint32_t *out)
{
    uint32_t off;
    const uint8_t *p;
    if (!out || !s32_stack_span(va, 4u, &off)) return 0;
    p = t08_stacks[3].ptr + off;
    *out = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    return 1;
}

/* Production guest_stack creation paths are exactly:
 *   b04_thread_reserve_worker() -> calloc(1, 0x4000)
 *     requested_size=0x4000, guest_size=align_up(0x4000+64,16)=0x4040
 *   b04_thread_spawn()          -> calloc(1, 0x180000)
 *     requested_size=0x180000, guest_size=align_up(0x180000+64,16)=0x180040
 * The zeroing guest_stack stores in recycle/join only release those
 * allocations.  Reject any live allocation with either stack request or
 * guest size as a whole; equal-sized non-stack allocations are
 * conservatively excluded too (a missed fast hit returns to the original
 * path).  Other threads' t08_stacks slots are never read: only thread 3's
 * own slot is inspected. */
static int s32_stack_alloc_size(const GuestHeapAlloc *a)
{
    if (!a) return 0;
    if (a->requested_size == 0x4000u || a->requested_size == 0x180000u)
        return 1;
    if (a->guest_size == 0x4040u || a->guest_size == 0x180040u)
        return 1;
    return 0;
}

static int s32_span_disjoint(uint32_t va, uint32_t n)
{
    const T08Stack *own = &t08_stacks[3];
    if (!n || va > UINT32_MAX - n) return 0;
    if (own->ptr && own->va && own->size &&
        !s29_disjoint(va, n, own->va, own->size)) return 0;
    if (g_iat_watch_slot >= va && g_iat_watch_slot - va < n) return 0;
    if (watch_active && watch_lo < va + n && va < watch_hi) return 0;
    if (startupinfo_watch_active &&
        startupinfo_watch_lo < va + n && va < startupinfo_watch_hi) return 0;
#if defined(B04_GPU)
    {
        uint32_t canvas = atomic_load_explicit(&b04_t15_resident_va,
                                               memory_order_acquire);
        if (canvas && !s29_disjoint(va, n, canvas, T15_CANVAS_BYTES)) return 0;
    }
#endif
    return 1;
}

/* A source span must be one complete live heap allocation range, distinct
 * from the thread-3 stack, watch word and resident canvas, and never an
 * allocation with guest-stack request/size.  This is the only way raw
 * bytes are touched by the runtime. */
static const uint8_t *s32_contig(uint32_t va, uint32_t n, uint32_t *room)
{
    GuestHeapAlloc *a;
    uint32_t off;
    uint8_t *p;
    if (!n || va < B04_GUEST_HEAP_BASE ||
        va - B04_GUEST_HEAP_BASE >= B04_GUEST_HEAP_SIZE ||
        n > B04_GUEST_HEAP_SIZE - (va - B04_GUEST_HEAP_BASE)) return NULL;
    a = find_alloc_by_guest(va, n);
    if (!a || !a->used || !a->active || !a->native_ptr ||
        a->t15_immutable_img || s32_stack_alloc_size(a) ||
        a->guest_size < n || va < a->guest_va ||
        va - a->guest_va > a->guest_size - n) return NULL;
    off = va - a->guest_va;
    p = (uint8_t *)a->native_ptr + off;
    if (b04_mem8_ptr(va) != p || b04_mem8_ptr(va + n - 1u) != p + n - 1u ||
        b04_blit_avail(va) < n) return NULL;
    if (!s32_span_disjoint(va, n)) return NULL;
    {
        const T08Stack *own = &t08_stacks[3];
        if (own->ptr && own->size && s9_alias(p, n, own->ptr, own->size))
            return NULL;
    }
#if defined(B04_GPU)
    {
        uint32_t canvas = atomic_load_explicit(&b04_t15_resident_va,
                                               memory_order_acquire);
        if (canvas) {
            GuestHeapAlloc *ca = find_alloc_by_guest(canvas, T15_CANVAS_BYTES);
            if (ca && ca->active && ca->native_ptr &&
                s9_alias(p, n, (uint8_t *)ca->native_ptr +
                                     (canvas - ca->guest_va), T15_CANVAS_BYTES))
                return NULL;
        }
    }
#endif
    if (room) *room = a->guest_size - off;
    return p;
}

static int s32_locale_raw(const uint8_t **lead_out, uint32_t *mbcs_out)
{
    uint32_t ptd = b04_nat_current_ptd();
    uint32_t mbctype;
    const uint8_t *lead;
    if (!ptd) return 0;
    mbctype = b04_read32(ptd + 0x68u);
    if ((mbctype != b04_read32(0x00533518u) ||
         b04_read32(ptd + 0x6Cu) != b04_read32(0x005336F8u)) &&
        (b04_read32(ptd + 0x70u) & b04_read32(0x00533610u)) == 0u) return 0;
    if (mbctype > UINT32_MAX - 0x11Du) return 0;
    if (b04_blit_avail(mbctype + 0x1Du) < 0x100u) return 0;
    lead = b04_mem8_ptr(mbctype + 0x1Du);
    if (!lead || b04_mem8_ptr(mbctype + 0x11Cu) != lead + 0xffu) return 0;
    *lead_out = lead;
    *mbcs_out = (b04_read32(mbctype + 8u) != 0u) ? 1u : 0u;
    return 1;
}

static void s32_mask_from_lead(uint8_t mask[32], const uint8_t *lead)
{
    memset(mask, 0, 32);
    for (uint32_t i = 0; i < 256u; ++i)
        if (lead[i] & 4u) mask[i >> 3] |= (uint8_t)(1u << (i & 7u));
}

static int s32_match_gbal_prefix(const uint8_t *src, uint32_t n,
                                 const S32Entry *e, const uint8_t *lead)
{
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t c = e->payload[i];
        int stored, live;
        if (src[i] != c) return 0;
        stored = s32_lead(e->leadmask, c) ? 1 : 0;
        live = (lead[c] & 4u) ? 1 : 0;
        if (stored != live) return 0;
    }
    return 1;
}

/* ---------------- capture callbacks ----------------------------------- */
static void s32_capture_gbal_rt(uint32_t entry_esp, uint32_t p, uint32_t avail,
                                uint32_t len)
{
    const uint8_t *lead, *base;
    uint8_t mask[32];
    S32GbalRef gr;
    uint32_t mbcs = 0, span, maxwin, win;
    if (!s32_capture_enabled || s32_cap_failed || s32_cap_full) return;
    if (b04_thread_id != 3 || b04_ui_scene_mode() != 0 ||
        !b04_nat_gbal_tested || !b04_nat_gbal_test_ok)
        return;
    if (!s32_guard(entry_esp, 0x40u, 0x20u)) return;
    if (!p || !avail || len < 1u || len > UINT32_MAX - 2u ||
        len + 2u > avail) return;
    if (!s32_locale_raw(&lead, &mbcs)) return;
    maxwin = S32_CAPTURE_MAX_RECORD - 32u;
    span = len + 2u;
    if (span > maxwin) span = maxwin;
    if (span < 3u) return;
    base = s32_contig(p, span, NULL);
    if (!base) return;
    s32_mask_from_lead(mask, lead);
    s32_ref_gbal(base, span, 0u, mask, mbcs, &gr);
    if (!gr.ok || gr.result_off == S32_NONE ||
        gr.cursor_off != gr.result_off || gr.max_read >= span) return;
    win = gr.max_read + 1u;
    if (win < S32_CAP_MIN_GBAL || win > maxwin) return;
    for (uint32_t i = 0; i < win; ++i) {
        if (base[i] != 0u) continue;
        if (i + 1u != win || win != gr.result_off + 2u) return;
    }
    memcpy(s32_cap_scratch, mask, 32);
    memcpy(s32_cap_scratch + 32, base, win);
    s32_cap_write(S32_KIND_GBAL, mbcs & 1u, s32_cap_scratch, 32u + win);
}

static void s32_capture_line_rt(uint32_t entry_esp, uint32_t cur, uint32_t p)
{
    const uint8_t *base;
    S32LineRef lr;
    uint32_t room, cap, win;
    if (!s32_capture_enabled || s32_cap_failed || s32_cap_full) return;
    if (b04_thread_id != 3 || b04_ui_scene_mode() != 0) return;
    if (!s32_guard(entry_esp, 0x20u, 0x20u)) return;
    if (!s32_stack_span(cur, 4u, NULL)) return;
    if (!p) return;
    base = s32_contig(p, 1u, &room);
    if (!base || room < 2u) return;
    cap = room < 4096u ? room : 4096u;
    base = s32_contig(p, cap, NULL);
    if (!base) return;
    s32_ref_line(base, cap, 0u, &lr);
    if (!lr.ok || lr.ret != 1 || lr.max_read >= cap) return;
    win = lr.max_read + 1u;
    if (win < S32_CAP_MIN_LINE || win > S32_CAPTURE_MAX_RECORD) return;
    for (uint32_t i = 0; i < win; ++i) if (base[i] == 0u) return;
    s32_cap_write(S32_KIND_LINE, 0u, base, win);
}

/* ---------------- pack load / option parse ---------------------------- */
/* Full-width size gate: reject errors/negative/empty/oversize before any
 * seek-back or allocation, even when a 64-bit long is truncated to 32 bits. */
static int s32_pack_size_ok(int64_t sz)
{
    return sz >= 32L && sz <= (long)S32_MAX_PACK;
}

static void s32_start(void)
{
    FILE *f;
    s32_mode = 0u;
    s32_capture_enabled = 0;
    f = fopen("sdmc:/muramasa/b04-s32.txt", "rb");
    if (f) {
        char buf[96] = {0};
        if (fgets(buf, sizeof buf, f)) {
            char *tok;
            tok = strtok(buf, " \t\r\n+,;");
            while (tok) {
                if (!strcmp(tok, "verify") || !strcmp(tok, "2")) s32_mode = 2u;
                else if (!strcmp(tok, "native") || !strcmp(tok, "1")) s32_mode = 1u;
                else if (!strcmp(tok, "capture")) s32_capture_enabled = 1;
                else if (!strcmp(tok, "off") || !strcmp(tok, "0")) s32_mode = 0u;
                tok = strtok(NULL, " \t\r\n+,;");
            }
        }
        fclose(f);
    }
    f = fopen("sdmc:/muramasa/b04-s32-capture.txt", "rb");
    if (f) {
        char buf[32] = {0};
        if (fgets(buf, sizeof buf, f)) {
            buf[strcspn(buf, "\r\n \t")] = 0;
            if (buf[0] && strcmp(buf, "0") && strcmp(buf, "off")) s32_capture_enabled = 1;
        }
        fclose(f);
    }
    s32_pack_loaded = 0;
    s32_pack_entries = 0;
    s32_pack_bytes = 0;
    if (s32_mode) {
        FILE *pf = fopen("sdmc:/muramasa/b04-s32-pack.bin", "rb");
        uint8_t *image = NULL;
        long sz = 0;
        if (pf) {
            if (fseek(pf, 0, SEEK_END) == 0) sz = ftell(pf);
            if (s32_pack_size_ok(sz) &&
                fseek(pf, 0, SEEK_SET) == 0) {
                image = (uint8_t *)malloc((size_t)sz);
                if (image &&
                    (fread(image, 1, (size_t)sz, pf) != (size_t)sz ||
                     fgetc(pf) != EOF || ferror(pf) ||
                     !s32_pack_parse(&s32_pack, image, (uint32_t)sz))) {
                    free(image);
                    image = NULL;
                }
            }
            fclose(pf);
        }
        if (image) {
            s32_pack_loaded = 1;
            s32_pack_entries = (int)s32_pack.count;
            s32_pack_bytes = (int)sz;
        }
        {
            char line[192];
            snprintf(line, sizeof line,
                     "S32_PACK mode=%u status=%s entries=%d bytes=%d",
                     s32_mode, s32_pack_loaded ? "ok" : "reject",
                     s32_pack_entries, s32_pack_bytes);
            b04_sw_evidence(line);
        }
    }
}

static void s32_finish(void)
{
    if (s32_capture_enabled) s32_cap_finish();
    if (!s32_mode) return;
    {
        uint32_t tried = 0, taken = 0, checked = 0, bad = 0;
        uint64_t bytes = 0;
        uint32_t active = (uint32_t)(!!__atomic_load_n(&s32_busy_gbal, __ATOMIC_ACQUIRE)) +
                          (uint32_t)(!!__atomic_load_n(&s32_busy_block, __ATOMIC_ACQUIRE)) +
                          (uint32_t)(!!__atomic_load_n(&s32_busy_line, __ATOMIC_ACQUIRE));
        for (unsigned k = 0; k < (unsigned)S32_ST_N; ++k) {
            tried += __atomic_load_n(&s32_stats[k].tried, __ATOMIC_ACQUIRE);
            taken += __atomic_load_n(&s32_stats[k].taken, __ATOMIC_ACQUIRE);
            checked += __atomic_load_n(&s32_stats[k].checked, __ATOMIC_ACQUIRE);
            bad += __atomic_load_n(&s32_stats[k].bad, __ATOMIC_ACQUIRE);
            bytes += __atomic_load_n(&s32_stats[k].bytes, __ATOMIC_ACQUIRE);
        }
        {
            char line[512];
            snprintf(line, sizeof line,
                     "S32_END mode=%u active=%u tried=%u taken=%u checked=%u bad=%u "
                     "bytes=%llu gbal=%u block=%u line=%u "
                     "gbal_checked=%u block_checked=%u line_checked=%u "
                     "gbal_bad=%u block_bad=%u line_bad=%u "
                     "gbal_bytes=%llu block_bytes=%llu line_bytes=%llu "
                     "pack=%d entries=%d",
                     s32_mode, (unsigned)active, (unsigned)tried,
                     (unsigned)taken, (unsigned)checked, (unsigned)bad,
                     (unsigned long long)bytes,
                     (unsigned)__atomic_load_n(&s32_stats[S32_ST_GBAL].taken, __ATOMIC_ACQUIRE),
                     (unsigned)__atomic_load_n(&s32_stats[S32_ST_BLOCK].taken, __ATOMIC_ACQUIRE),
                     (unsigned)__atomic_load_n(&s32_stats[S32_ST_LINE].taken, __ATOMIC_ACQUIRE),
                     (unsigned)__atomic_load_n(&s32_stats[S32_ST_GBAL].checked, __ATOMIC_ACQUIRE),
                     (unsigned)__atomic_load_n(&s32_stats[S32_ST_BLOCK].checked, __ATOMIC_ACQUIRE),
                     (unsigned)__atomic_load_n(&s32_stats[S32_ST_LINE].checked, __ATOMIC_ACQUIRE),
                     (unsigned)__atomic_load_n(&s32_stats[S32_ST_GBAL].bad, __ATOMIC_ACQUIRE),
                     (unsigned)__atomic_load_n(&s32_stats[S32_ST_BLOCK].bad, __ATOMIC_ACQUIRE),
                     (unsigned)__atomic_load_n(&s32_stats[S32_ST_LINE].bad, __ATOMIC_ACQUIRE),
                     (unsigned long long)__atomic_load_n(&s32_stats[S32_ST_GBAL].bytes, __ATOMIC_ACQUIRE),
                     (unsigned long long)__atomic_load_n(&s32_stats[S32_ST_BLOCK].bytes, __ATOMIC_ACQUIRE),
                     (unsigned long long)__atomic_load_n(&s32_stats[S32_ST_LINE].bytes, __ATOMIC_ACQUIRE),
                     s32_pack_loaded, s32_pack_entries);
            b04_sw_evidence(line);
        }
    }
}

/* ---------------- 0x414690 gbal --------------------------------------- */
static int s32_gbal_prepare(uint32_t entry_esp, S32GbalPending *pend)
{
    uint32_t p = 0, room = 0, mbcs = 0, max_l;
    const uint8_t *base, *lead;
    const S32Entry *best = NULL;
    uint32_t best_i = UINT32_MAX;
    if (!s32_mode || !s32_pack_loaded || b04_thread_id != 3) return 0;
    memset(pend, 0, sizeof *pend);
    if (!b04_nat_gbal_tested || !b04_nat_gbal_test_ok) return 0;
    if (!s32_guard(entry_esp, 0x40u, 0x20u)) return 0;
    if (__atomic_exchange_n(&s32_busy_gbal, 1, __ATOMIC_ACQ_REL)) return 0;
    s32_stat_add32(&s32_stats[S32_ST_GBAL].tried, 1u);
    if (!s32_stack_read32(entry_esp + 4u, &p) || !p) goto decline;
    base = s32_contig(p, 1u, &room);
    if (!base || !room) goto decline;
    if (!s32_locale_raw(&lead, &mbcs)) goto decline;
    max_l = room < 8u ? room : 8u;
    if (!max_l || s32_contig(p, max_l, NULL) != base) goto decline;
    for (uint32_t l = 1u; l <= max_l; ++l) {
        uint32_t b;
        if (!s32_keylen_present(&s32_pack, S32_KIND_GBAL, l)) continue;
        b = s32_hash_slot(S32_KIND_GBAL, base, l);
        for (uint16_t idx = s32_pack.hash_head[b]; idx != S32_HASH_NIL;
             idx = s32_pack.hash_next[idx]) {
            const S32Entry *e = &s32_pack.entries[idx];
            if (e->kind != S32_KIND_GBAL) continue;
            if (s32_entry_keylen(e) != l) continue;
            if (e->aux[2] != mbcs || e->payload_len > room) continue;
            if (s32_contig(p, e->payload_len, NULL) != base) continue;
            if (!s32_match_gbal_prefix(base, e->payload_len, e, lead)) continue;
            if ((uint32_t)idx < best_i) { best_i = idx; best = e; }
        }
    }
    if (!best) goto decline;
    if (p > UINT32_MAX - best->aux[0] || p > UINT32_MAX - best->aux[1])
        goto decline;
    pend->mode = s32_mode;
    pend->entry_esp = entry_esp;
    pend->p = p;
    pend->exp_eax = p + best->aux[0];
    pend->exp_slot = p + best->aux[1];
    pend->bytes = best->payload_len;
    pend->saved_ebx = g_ebx; pend->saved_esi = g_esi; pend->saved_edi = g_edi;
    pend->saved_ebp = g_ebp; pend->saved_ecx = g_ecx; pend->saved_edx = g_edx;
    return 1;
decline:
    __atomic_store_n(&s32_busy_gbal, 0, __ATOMIC_RELEASE);
    return 0;
}

static int s32_gbal_apply(const S32GbalPending *pend)
{
    if (pend->mode != 1u) return 0;
    if (!s32_guard(pend->entry_esp, 0x40u, 0x20u) ||
        !s32_stack_span(pend->entry_esp - 4u, 4u, NULL) ||
        !s32_stack_span(pend->entry_esp + 4u, 4u, NULL)) {
        __atomic_store_n(&s32_busy_gbal, 0, __ATOMIC_RELEASE);
        return 0;
    }
    b04_write32(pend->entry_esp - 4u, 0x004146BDu);
    b04_write32(pend->entry_esp + 4u, pend->exp_slot);
    g_eax = pend->exp_eax;
    g_esp = pend->entry_esp + 4u;
    s32_stat_add32(&s32_stats[S32_ST_GBAL].taken, 1u);
    s32_stat_add64(&s32_stats[S32_ST_GBAL].bytes, (uint64_t)pend->bytes);
    __atomic_store_n(&s32_busy_gbal, 0, __ATOMIC_RELEASE);
    return 1;
}

static void s32_gbal_verify(const S32GbalPending *pend, int handled)
{
    int ok;
    if (!handled) {
        __atomic_store_n(&s32_busy_gbal, 0, __ATOMIC_RELEASE);
        return;
    }
    ok = s32_guard(pend->entry_esp, 0x40u, 0x20u) &&
         s32_stack_span(pend->entry_esp - 4u, 4u, NULL) &&
         s32_stack_span(pend->entry_esp + 4u, 4u, NULL) &&
         g_eax == pend->exp_eax && g_esp == pend->entry_esp + 4u &&
         g_pc == 0u && g_ebx == pend->saved_ebx && g_esi == pend->saved_esi &&
         g_edi == pend->saved_edi && g_ebp == pend->saved_ebp &&
         g_ecx == pend->saved_ecx && g_edx == pend->saved_edx &&
         b04_read32(pend->entry_esp + 4u) == pend->exp_slot &&
         b04_read32(pend->entry_esp - 4u) == 0x004146BDu;
    s32_stat_add32(&s32_stats[S32_ST_GBAL].taken, 1u);
    s32_stat_add32(&s32_stats[S32_ST_GBAL].checked, 1u);
    s32_stat_add64(&s32_stats[S32_ST_GBAL].bytes, (uint64_t)pend->bytes);
    if (!ok) s32_stat_add32(&s32_stats[S32_ST_GBAL].bad, 1u);
    __atomic_store_n(&s32_busy_gbal, 0, __ATOMIC_RELEASE);
}

/* ---------------- 0x414730 line scan ---------------------------------- */
static int s32_line_prepare(uint32_t entry_esp, S32LinePending *pend,
                            uint32_t phase, uint32_t expect_cur,
                            uint32_t expect_p)
{
    uint32_t cur, p = 0, room = 0, max_l;
    const uint8_t *base;
    const S32Entry *best = NULL;
    uint32_t best_i = UINT32_MAX;
    if (!s32_mode && !s32_capture_enabled) return 0;
    if (b04_thread_id != 3) return 0;
    memset(pend, 0, sizeof *pend);
    if (phase == 0u) {
        /* Original entry capture location: capture-only and verify/native
         * capture both happen exactly once here, before the leaf runs. */
        if (!s32_capture_enabled) return 0;
        if (!s32_guard(entry_esp, 0x20u, 0x20u)) return 0;
        cur = g_eax;
        if (!cur || (cur & 3u)) return 0;
        if (!s32_stack_read32(cur, &p) || !p) return 0;
        if (s32_capture_enabled) s32_capture_line_rt(entry_esp, cur, p);
        return 0;
    }
    if (!s32_mode || !s32_pack_loaded) return 0;
    if (!s32_pack.kind_count[S32_KIND_LINE]) return 0;
    if (!s32_guard(entry_esp, 0x20u, 0x20u)) return 0;
    cur = g_eax;
    if (!cur || (cur & 3u) || cur != expect_cur) return 0;
    if (!s32_stack_read32(cur, &p) || !p || p != expect_p) return 0;
    /* Validate the full mapping/allocation/disjoint guard before any raw
     * source byte read; the first byte check below uses only s32_contig. */
    base = s32_contig(p, 1u, &room);
    if (!base || !room) return 0;
    if (!(base[0] == '/' || base[0] == '\r' || base[0] == '\n')) return 0;
    max_l = room < 8u ? room : 8u;
    if (!max_l || s32_contig(p, max_l, NULL) != base) return 0;
    if (__atomic_exchange_n(&s32_busy_line, 1, __ATOMIC_ACQ_REL)) return 0;
    s32_stat_add32(&s32_stats[S32_ST_LINE].tried, 1u);
    if (!s32_stack_span(cur, 4u, NULL)) goto decline;
    for (uint32_t l = 1u; l <= max_l; ++l) {
        uint32_t b;
        if (!s32_keylen_present(&s32_pack, S32_KIND_LINE, l)) continue;
        b = s32_hash_slot(S32_KIND_LINE, base, l);
        for (uint16_t idx = s32_pack.hash_head[b]; idx != S32_HASH_NIL;
             idx = s32_pack.hash_next[idx]) {
            const S32Entry *e = &s32_pack.entries[idx];
            if (e->kind != S32_KIND_LINE || e->aux[1] != 1u) continue;
            if (s32_entry_keylen(e) != l) continue;
            if (e->payload_len > room) continue;
            if (s32_contig(p, e->payload_len, NULL) != base) continue;
            if (!s32_stack_span(cur, 4u, NULL)) continue;
            if (!s29_disjoint(cur, 4u, p, e->payload_len)) continue;
            if (memcmp(base, e->payload, e->payload_len) != 0) continue;
            if ((uint32_t)idx < best_i) { best_i = idx; best = e; }
        }
    }
    if (!best) goto decline;
    if (p > UINT32_MAX - best->aux[0]) goto decline;
    pend->mode = s32_mode;
    pend->entry_esp = entry_esp;
    pend->cur = cur;
    pend->p = p;
    pend->advance = best->aux[0];
    pend->retv = best->aux[1];
    pend->bytes = best->payload_len;
    return 1;
decline:
    __atomic_store_n(&s32_busy_line, 0, __ATOMIC_RELEASE);
    return 0;
}

static int s32_line_apply(const S32LinePending *pend)
{
    uint32_t next;
    if (pend->mode != 1u || !pend->retv || pend->p > UINT32_MAX - pend->advance) {
        __atomic_store_n(&s32_busy_line, 0, __ATOMIC_RELEASE);
        return 0;
    }
    if (!s32_guard(pend->entry_esp, 0x20u, 0x20u) ||
        !s32_stack_span(pend->cur, 4u, NULL)) {
        __atomic_store_n(&s32_busy_line, 0, __ATOMIC_RELEASE);
        return 0;
    }
    next = pend->p + pend->advance;
    b04_write32(pend->cur, next);
    g_eax = 1u;
    g_esp = pend->entry_esp + 4u;
    s32_stat_add32(&s32_stats[S32_ST_LINE].taken, 1u);
    s32_stat_add64(&s32_stats[S32_ST_LINE].bytes, (uint64_t)pend->bytes);
    __atomic_store_n(&s32_busy_line, 0, __ATOMIC_RELEASE);
    return 1;
}

static void s32_line_verify(const S32LinePending *pend)
{
    uint32_t next = pend->p + pend->advance;
    int ok = s32_guard(pend->entry_esp, 0x20u, 0x20u) &&
             s32_stack_span(pend->cur, 4u, NULL) &&
             g_eax == 1u && g_esp == pend->entry_esp + 4u && g_pc == 0u &&
             b04_read32(pend->cur) == next;
    s32_stat_add32(&s32_stats[S32_ST_LINE].taken, 1u);
    s32_stat_add32(&s32_stats[S32_ST_LINE].checked, 1u);
    s32_stat_add64(&s32_stats[S32_ST_LINE].bytes, (uint64_t)pend->bytes);
    if (!ok) s32_stat_add32(&s32_stats[S32_ST_LINE].bad, 1u);
    __atomic_store_n(&s32_busy_line, 0, __ATOMIC_RELEASE);
}

#else
static void s32_start(void) { }
static void s32_finish(void) { }
#endif
