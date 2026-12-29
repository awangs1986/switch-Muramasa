/* PLANB-56 M12 Phase 1: single-boot multi-window per-frame ring capture.
 *
 * Included once in b04_probe.c after every counter it reads is declared
 * (blit C2/A2/F, b52 421BD0/41DF90/422EC0, the M0 P2 bucket table, the
 * render-gate state and the NPA member index).
 *
 * Why this exists
 * ---------------
 * The PLANB-55 evidence could only say "P52PRES 1410 -> 1440 took 32.3 s".
 * Everything after that was inference: the 5 s LIVE/GATE/BLIT snapshots are
 * cumulative since boot and the presenter's `presents` counter counts
 * presentations, not *content changes*.  This ring answers the three
 * questions the 5 s snapshots cannot:
 *
 *   1. what happened between frame N-1 and frame N (one row per frame);
 *   2. did the canvas actually change (content hash, so a re-presented
 *      identical canvas can never be counted as a new frame);
 *   3. where the time went, split into gate / guest-sleep / guest-wait /
 *      asset decode / draw / host present, with the pixel volume of every
 *      blitter family regardless of which thread issued it.
 *
 * Cost model
 * ----------
 * Nothing here runs unless b04_ring_on != 0.  When enabled, a frame costs a
 * sampled 64x32 content hash, one pass over 33 P2 buckets and ~30 scalar
 * deltas: tens of microseconds.  Each configured window owns its
 * own bounded array. Flush them once the last capture has closed and the
 * presenter has had eight additional published frames to report delivery.
 * No CSV write is on the measured path. An early exit drains partial windows.
 *
 * Window spec
 * -----------
 *   Switch : sdmc:/muramasa/b04-ring.txt
 *   Win64  : B04_RING="seq 1395 1475 load; seq 1715 1845 dip"
 *   either : b04-ring.txt in the working directory
 *   file   : one window per line, '#' starts a comment
 *     seq <first_publish_seq> <last_publish_seq> <label>
 *     ms  <t_from_ms>         <t_to_ms>           <label>
 * The publish sequence is the same ordinal P52PRES prints as `pub=`/`seq=`.
 * Both keys are monotone and are evaluated in file order.  `ms` is measured
 * from the moment the ring is initialised (the first guest frame), so the same
 * spec means the same thing on both hosts. */

#define B04_RING_CAP 512u
#define B04_RING_GRACE 8u           /* frames to wait before closing a window */
#define B04_RING_WIN_MAX 8u
#define B04_RING_DRAW_KINDS 6u      /* C2 A2 F 421BD0 41DF90 422EC0 */
#define B04_RING_MEMBER_RING 64u
#define B04_RING_NAME 24u

/* b04_probe.c compiles with MSVC on Win64 and with gcc on Switch.  The
 * __ATOMIC_* constants are a GCC/clang extension unless <stdatomic.h> is in
 * scope, and the GPU capture translation unit (which happens to pull it in) is
 * not part of every build.  Defining them here with the standard values keeps
 * this file self-contained in both targets. */
#ifndef __ATOMIC_RELAXED
#define __ATOMIC_RELAXED 0
#endif
#ifndef __ATOMIC_CONSUME
#define __ATOMIC_CONSUME 1
#endif
#ifndef __ATOMIC_ACQUIRE
#define __ATOMIC_ACQUIRE 2
#endif
#ifndef __ATOMIC_RELEASE
#define __ATOMIC_RELEASE 3
#endif
#ifndef __ATOMIC_ACQ_REL
#define __ATOMIC_ACQ_REL 4
#endif
#ifndef __ATOMIC_SEQ_CST
#define __ATOMIC_SEQ_CST 5
#endif

static const char *const b04_ring_draw_name[B04_RING_DRAW_KINDS] = {
    "c2", "a2", "f", "421bd0", "41df90", "422ec0"
};

typedef struct {
    uint32_t seq;        /* ring publish ordinal (window key)             */
    uint32_t guest_seq;  /* the guest present-call ordinal, for P52PRES    */
    uint16_t path;       /* 1 = present A 0x44B510, 2 = present B         */
    uint16_t gate;       /* 1 = render gate 0x534818 closed at publish    */
    uint32_t member;     /* id of the last NPA member served              */
    uint32_t gate_sets;  /* monotone script-event counter                 */
    uint32_t shot;       /* alignment key: hash(path, member, gate_sets)  */
    uint32_t hash;       /* sampled content fingerprint of the canvas     */
    uint32_t dt_us;      /* publish interval (this seq - previous seq)    */
    uint32_t drops;      /* producer found no FREE slot (delta)           */
    uint32_t overw;      /* a READY slot was superseded (delta)           */
    uint32_t delivered;  /* 1 = a presenter claimed and finished it       */
    uint32_t submitted;  /* 1 = framebufferEnd returned for it            */
    uint32_t changed;    /* 1 = hash differs from the previous presented  */
    uint32_t hostcalls;  /* guest -> host import calls, any thread        */
    uint32_t calls[B04_RING_DRAW_KINDS];
    uint32_t px[B04_RING_DRAW_KINDS];    /* pixels, every thread         */
    uint32_t us[B04_RING_DRAW_KINDS];    /* wall time in the native draw */
    uint32_t gate_us;    /* render gate closed during this frame          */
    uint32_t sleep_us;   /* guest Sleep() wall time                       */
    uint32_t pace_us;    /* 0x4809A2 frame-pacing wait (16 ms poll)       */
    uint32_t gatewait_us;/* gate wake wait at 0x44B390 / 0x44B40F         */
    uint32_t wmo_us;     /* guest WaitForMultipleObjects() wall time      */
    uint32_t wso_us;     /* guest WaitForSingleObject() wall time         */
    uint32_t gma_us;     /* guest GetMessageA() wall time                 */
    uint32_t host_wait_us;      /* presenter: nothing READY, napping      */
    uint32_t host_present_us;   /* presenter: claim -> framebufferEnd     */
    uint32_t hash_us;           /* cost of the content fingerprint        */
    uint32_t p2[B04_P2_COUNT];  /* P2 self-time per bucket, us            */
    uint32_t t08_tid;
    uint64_t t08_lost, t08_self[T08_COUNT];
} B04RingRec;

typedef struct {
    uint32_t kind;       /* 0 = seq window, 1 = ms window                 */
    uint32_t from, to;
    char label[B04_RING_NAME];
    uint32_t used;       /* records stored for this window                */
    uint32_t seen;       /* frames that matched the window                */
    uint32_t flushed;
} B04RingWindow;

static int b04_ring_inited;
/* Master switch: set once b04-ring.txt / B04_RING named at least one window
 * and the RAM ring exists.  A zero here means every entry point below costs
 * one predictable load and a return. */
static int b04_ring_on;
/* True while at least one window is still open.  The blitter entry points use
 * it as the draw-timing gate, so outside the capture windows a blit pays one
 * load and nothing else. */
static volatile uint32_t b04_ring_draw_live;
#ifdef __SWITCH__
static B04HostSpin ring_mutex;
static void ring_lock(void)   { b04_host_spin_acquire(&ring_mutex); }
static void ring_unlock(void) { b04_host_spin_release(&ring_mutex); }
static unsigned ring_state(void) { return __atomic_load_n(&b04_ring_draw_live,__ATOMIC_ACQUIRE); }
static void ring_set_live(unsigned v) { __atomic_store_n(&b04_ring_draw_live,v,__ATOMIC_RELEASE); }
#else
static SRWLOCK ring_mutex=SRWLOCK_INIT;
static void ring_lock(void)   { AcquireSRWLockExclusive(&ring_mutex); }
static void ring_unlock(void) { ReleaseSRWLockExclusive(&ring_mutex); }
static unsigned ring_state(void) { return InterlockedCompareExchange((volatile LONG*)&b04_ring_draw_live,0,0); }
static void ring_set_live(unsigned v) { InterlockedExchange((volatile LONG*)&b04_ring_draw_live,(LONG)v); }
#endif
static int ring_live(void) { return ring_state()==1u; }
static unsigned ring_sealed;
static uint32_t ring_grace_left;

static uint32_t b04_ring_frames;          /* publish ordinal               */
/* Time origin for `ms` windows.  b04_p2_now_us() is time-since-boot on the
 * Switch but an absolute QPC value on Win64, so `ms` windows are defined
 * relative to the moment the ring is initialised (the first guest frame). */
static uint64_t b04_ring_t0_us;
static uint32_t b04_ring_windows;
static B04RingWindow b04_ring_win[B04_RING_WIN_MAX];
static B04RingRec *b04_ring_rec;
static uint32_t b04_ring_last_hash;
static int b04_ring_have_hash;
static uint32_t b04_ring_prev_drops;
static uint32_t b04_ring_prev_overw;
static uint32_t b04_ring_last_seq_written;
/* Cumulative snapshots the per-frame deltas are taken against. */
static uint64_t b04_ring_prev_hostcalls;
static uint64_t b04_ring_prev_px[B04_RING_DRAW_KINDS];
static uint64_t b04_ring_prev_us[B04_RING_DRAW_KINDS];
static uint64_t b04_ring_prev_calls[B04_RING_DRAW_KINDS];
static uint64_t b04_ring_prev_p2[B04_P2_COUNT];
static uint64_t b04_ring_prev_gate_us;
static uint64_t b04_ring_prev_blk_us[4];
static uint64_t b04_ring_prev_pace_ms;
static uint64_t b04_ring_prev_gatewait_ms;
static uint64_t b04_ring_prev_t_us;
/* Per-kind native-draw accumulators (all threads), fed by the
 * b04_nat_* wrappers through b04_ring_add_draw(). */
static uint64_t b04_ring_draw_us[B04_RING_DRAW_KINDS];
static uint64_t b04_ring_draw_calls[B04_RING_DRAW_KINDS];
static uint64_t b04_ring_draw_tid_calls[B04_LIVE_MAX];
/* Last NPA member served, by id, so a window can name the script it covers. */
static volatile uint32_t b04_member_seq;
static volatile uint32_t b04_member_last;
static char b04_member_name[B04_RING_MEMBER_RING][56];
static uint32_t b04_member_id[B04_RING_MEMBER_RING];

static void b04_ring_flush(uint32_t index);
static void b04_ring_emit(const char *line);
/* Forward declarations: b04_ring_reset_delta_base() calls these before their
 * definitions, and an implicit `int` declaration is an error on MSVC. */
static void b04_ring_p2_snapshot(uint64_t out[B04_P2_COUNT]);
static uint64_t b04_ring_gate_closed_us(uint64_t now_us);
static uint64_t b04_ring_total_hostcalls(void);

/* --- small helpers the ring needs from the host ---------------------- */
static uint64_t b04_ring_total_hostcalls(void)
{
    /* `result.platform_call_total` is the always-on counter of guest -> host
     * import transitions.  A true per-lifted-block counter does not exist in a
     * build without B04_PROF_HIST, and inventing one would perturb exactly what
     * this ring measures, so the column is named for what it really is. */
    return (uint64_t)result.platform_call_total;
}

static void b04_ring_reset_delta_base(uint64_t now_us)
{
    uint64_t snap[B04_P2_COUNT];
    uint32_t k;
    b04_ring_p2_snapshot(snap);
    memcpy(b04_ring_prev_p2, snap, sizeof(snap));
    b04_ring_prev_gate_us = b04_ring_gate_closed_us(now_us);
    b04_ring_prev_hostcalls = b04_ring_total_hostcalls();
    for (k = 0; k < 4u; ++k) b04_ring_prev_blk_us[k] = b04_diag_blk_ms[k];
    b04_ring_prev_pace_ms = b04_diag_blk_ms_pace;
    b04_ring_prev_gatewait_ms = b04_diag_blk_ms_gatewait;
    for (k = 0; k < B04_RING_DRAW_KINDS; ++k) {
        b04_ring_prev_us[k] = t08_add(&b04_ring_draw_us[k],0);
        b04_ring_prev_calls[k] = t08_add(&b04_ring_draw_calls[k],0);
        b04_ring_prev_px[k] = (k < 3u)
            ? (uint64_t)b04_blit_pixels_done[k]
            : (uint64_t)b04_b52_wbytes[k - 3u] / 4u;
    }
    {
        uint32_t drops = 0u, overw = 0u;
        b04_host_stage_delivery(&drops, &overw);
        b04_ring_prev_drops = drops;
        b04_ring_prev_overw = overw;
    }
    b04_ring_prev_t_us = now_us;
}

static void b04_member_note(const char *name)
{
    uint32_t id;
    size_t i;
    if (name == NULL || name[0] == 0) return;
    /* Only a *different* member starts a new episode.  A script that re-reads
     * the same file every frame must not scroll the alignment table. */
    id = b04_member_last;      /* aligned 32-bit; torn reads are not possible */
    if (id != 0u) {
        const char *prev = b04_member_name[(id - 1u) % B04_RING_MEMBER_RING];
        if (b04_member_id[(id - 1u) % B04_RING_MEMBER_RING] == id &&
            strcmp(prev, name) == 0) return;
    }
#ifdef _MSC_VER
    id = (uint32_t)InterlockedIncrement((volatile LONG *)&b04_member_seq);
#else
    id = __atomic_add_fetch(&b04_member_seq, 1u, __ATOMIC_RELAXED);
#endif
    i = (size_t)(id - 1u) % B04_RING_MEMBER_RING;
    snprintf(b04_member_name[i], 56, "%s", name);
    b04_member_id[i] = id;
    b04_member_last = id;
}

/* Every native blitter entry times itself here when the ring is live.  The
 * wrappers are one-line functions called from the generated dispatch:
 *     if (b04_native_leaves_enabled && b04_nat_blit_C2()) return;
 * so this is the only place where *every* draw of *every* guest thread can be
 * counted without touching the lifted body. */
static uint64_t b04_ring_draw_begin(void)
{
    if (!ring_live() && !b04_t25_frame_on && !b04_t26_on) return 0u;
    return b04_p2_now_us();
}

static void b04_ring_add_draw(unsigned kind, uint64_t t0)
{
    uint64_t dt;
    if ((!ring_live() && !b04_t25_frame_on && !b04_t26_on) || t0 == 0u) return;
    if (kind >= B04_RING_DRAW_KINDS) return;
    dt = b04_p2_now_us() - t0;
    if (b04_t25_frame_on) b04_t25_frame_add_draw_us(dt);
    if (b04_t26_on) b04_t26_frame_add_draw_us(dt);
    if (!ring_live()) return;
    t08_add(&b04_ring_draw_calls[kind],1u);
    t08_add(&b04_ring_draw_us[kind],dt);
    if (b04_thread_id >= 0 && (unsigned)b04_thread_id < B04_LIVE_MAX) {
        ++b04_ring_draw_tid_calls[b04_thread_id];
    }
}

/* The P2 bucket table is per thread; a window needs the sum over the threads
 * that belong to the current segment generation (same rule b04_p2_report
 * uses, so a segment boundary cannot mix two wall windows). */
static void b04_ring_p2_snapshot(uint64_t out[B04_P2_COUNT])
{
    uint32_t si, b;
    memset(out, 0, sizeof(uint64_t) * (size_t)B04_P2_COUNT);
    if (g_p2_on == 0u) return;
    for (si = 0; si < B04_P2_MAX_SLOTS; ++si) {
        B04P2Slot *s = &g_p2_slots[si];
        if (!s->used || s->gen != g_p2_gen) continue;
        for (b = 0; b < B04_P2_COUNT; ++b) out[b] += s->excl[b];
    }
}

/* Total time the render gate has been closed since boot, in microseconds. */
static uint64_t b04_ring_gate_closed_us(uint64_t now_us)
{
    uint64_t total = b04_diag_gate_closing_us;
    uint64_t since = b04_diag_gate_closed_since_us;
    if (since != 0u && now_us > since) total += now_us - since;
    return total;
}

/* --- config ---------------------------------------------------------- */
static const char *b04_ring_file_path(void)
{
#ifdef __SWITCH__
    return "sdmc:/muramasa/b04-ring.txt";
#else
    return "b04-ring.txt";
#endif
}

static void b04_ring_out_path(char *dst, size_t cap, const char *label,
                              const char *ext)
{
#ifdef __SWITCH__
    snprintf(dst, cap, "sdmc:/muramasa/b04-ring-%s.%s", label, ext);
#else
    snprintf(dst, cap, "b04-ring-%s.%s", label, ext);
#endif
}

static void b04_ring_add_window(int kind, long from, long to, const char *label)
{
    B04RingWindow *w;
    size_t i;
    if (b04_ring_windows >= B04_RING_WIN_MAX) return;
    if (from < 0 || to <= from) return;
    w = &b04_ring_win[b04_ring_windows];
    memset(w, 0, sizeof(*w));
    w->kind = (uint32_t)kind;
    w->from = (uint32_t)from;
    w->to = (uint32_t)to;
    if (label != NULL) {
        for (i = 0; i + 1u < B04_RING_NAME && label[i] != 0 &&
                    label[i] != ' ' && label[i] != '\t' &&
                    label[i] != '\r' && label[i] != '\n'; ++i) {
            w->label[i] = label[i];
        }
    }
    if (w->label[0] == 0) snprintf(w->label, sizeof(w->label), "win%d",
                                   (int)b04_ring_windows);
    for (i=0; i<b04_ring_windows; ++i) {
        if (strcmp(w->label,b04_ring_win[i].label)==0) {
            b04_ring_emit("RING ignored duplicate label");
            return;
        }
    }
    ++b04_ring_windows;
}

/* One spec: "seq|ms <from> <to> <label>". */
static void b04_ring_parse_one(const char *line)
{
    long v[2] = {0, 0};
    char kind[8], label[B04_RING_NAME];
    const char *p = line;
    int n;
    if (line == NULL) return;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p == 0 || *p == '#' || *p == '\r' || *p == '\n') return;
    memset(label, 0, sizeof(label));
    n = sscanf(p, "%7s %ld %ld %23s", kind, &v[0], &v[1], label);
    if (n < 3) return;
    if (strcmp(kind, "seq") == 0) {
        b04_ring_add_window(0, v[0], v[1], label);
    } else if (strcmp(kind, "ms") == 0) {
        b04_ring_add_window(1, v[0], v[1], label);
    }
    /* Anything else is ignored on purpose: a typo must not enable capture
     * with a silently different window. */
}

static void b04_ring_load_specs(void)
{
    FILE *f = fopen(b04_ring_file_path(), "rb");
    char line[192];
    if (f != NULL) {
        while (fgets(line, (int)sizeof(line), f) != NULL) b04_ring_parse_one(line);
        fclose(f);
    }
#ifndef __SWITCH__
    {
        const char *v = getenv("B04_RING");
        char buf[1024];
        char *tok;
        if (v == NULL || v[0] == 0 || v[0] == '0') return;
        snprintf(buf, sizeof(buf), "%s", v);
        for (tok = strtok(buf, ";"); tok != NULL; tok = strtok(NULL, ";")) {
            b04_ring_parse_one(tok);
        }
    }
#endif
}

/* --- content fingerprint --------------------------------------------- */
/* 64 x 32 point sample over the real canvas.  A text box, a cursor, a scene
 * change or an animation moves thousands of these; a re-presented identical
 * canvas moves none, which is exactly the distinction "effective FPS" needs.
 * Cost is one pass over 2048 cache lines; it is reported per window. */
static uint32_t b04_ring_hash(const uint8_t *bgra, uint32_t w, uint32_t h,
                             uint32_t pitch)
{
    uint32_t hash = 2166136261u;
    uint32_t gy, gx;
    if (bgra == NULL || w < 64u || h < 32u) return 0u;
    for (gy = 0u; gy < 32u; ++gy) {
        const uint8_t *row = bgra + (size_t)((gy * h) / 32u) * (size_t)pitch;
        for (gx = 0u; gx < 64u; ++gx) {
            uint32_t x = (gx * w) / 64u;
            uint32_t px = (uint32_t)row[x * 4u] |
                          ((uint32_t)row[x * 4u + 1u] << 8) |
                          ((uint32_t)row[x * 4u + 2u] << 16) |
                          ((uint32_t)row[x * 4u + 3u] << 24);
            hash = (hash ^ px) * 16777619u;
            hash ^= hash >> 15;
        }
    }
    return hash != 0u ? hash : 1u;
}

/* --- window bookkeeping ---------------------------------------------- */
static B04RingWindow *b04_ring_window_for(uint32_t seq, uint64_t now_us,
                                          int *index)
{
    uint32_t i;
    for (i = 0; i < b04_ring_windows; ++i) {
        B04RingWindow *w = &b04_ring_win[i];
        uint32_t key;
        if (w->flushed) continue;
        key = (w->kind == 0u)
                  ? seq : (uint32_t)((now_us - b04_ring_t0_us) / 1000ull);
        if (key < w->from) return NULL;   /* windows are ordered, no reopen */
        if (key > w->to) continue;
        if (index != NULL) *index = (int)i;
        return w;
    }
    return NULL;
}

/* The millisecond domain must never be used as a frame count. */
static int ring_expired(uint32_t seq, uint64_t now_us)
{
    for (uint32_t i=0; i<b04_ring_windows; ++i) {
        const B04RingWindow *w=&b04_ring_win[i];
        uint64_t key=w->kind==0 ? seq : (now_us-b04_ring_t0_us)/1000ull;
        if (key<=w->to) return 0;
    }
    return 1;
}

static int b04_ring_cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static uint32_t b04_ring_pct(const uint32_t *sorted, uint32_t n, uint32_t pct)
{
    uint32_t idx;
    if (n == 0u) return 0u;
    idx = (uint32_t)(((uint64_t)pct * n + 99ull) / 100ull);
    if (idx == 0u) idx = 1u;
    if (idx > n) idx = n;
    return sorted[idx - 1u];
}

static void b04_ring_emit(const char *line)
{
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
}

static void b04_ring_flush(uint32_t index)
{
    B04RingWindow *w = &b04_ring_win[index];
    B04RingRec *r = b04_ring_rec + index*B04_RING_CAP;
    uint32_t n = w->used, i, k, b;
    uint64_t sum_dt = 0u, gate_us = 0u, sleep_us = 0u, wmo_us = 0u;
    uint64_t pace_us = 0u, gatewait_us = 0u;
    uint64_t wso_us = 0u, gma_us = 0u, wait_us = 0u, pres_us = 0u;
    uint64_t p2[B04_P2_COUNT];
    uint64_t dl_calls[B04_RING_DRAW_KINDS], dl_px[B04_RING_DRAW_KINDS];
    uint64_t dl_us[B04_RING_DRAW_KINDS];
    uint64_t changed = 0u, submitted = 0u, never = 0u, drops = 0u, overw = 0u;
    uint64_t hostcalls = 0u, longest = 0u, longest_seq = 0u, hash_us = 0u;
    uint64_t slow = 0u;
    uint32_t *dts = NULL;
    char path[128];
    char line[1024];
    FILE *f;

    memset(p2, 0, sizeof(p2));
    memset(dl_calls, 0, sizeof(dl_calls));
    memset(dl_px, 0, sizeof(dl_px));
    memset(dl_us, 0, sizeof(dl_us));

    if (n != 0u) {
        dts = (uint32_t *)malloc(sizeof(uint32_t) * n);
        if (dts != NULL) {
            for (i = 0; i < n; ++i) dts[i] = r[i].dt_us;
            qsort(dts, n, sizeof(uint32_t), b04_ring_cmp_u32);
        }
    }

    b04_ring_out_path(path, sizeof(path), w->label, "csv");
    f = fopen(path, "wb");
    if (f != NULL) {
        fprintf(f, "# PLANB-56 M12 ring window label=%s kind=%s from=%u to=%u"
                   " frames=%u matched=%u overflow=%u\n",
                w->label, w->kind == 0u ? "seq" : "ms", w->from, w->to, n, w->seen, w->seen-n);
        fprintf(f, "# member ids are dense since boot; the newest %u names are"
                   " listed below (older ids wrapped)\n",
                (unsigned)B04_RING_MEMBER_RING);
        for (i = 0; i < B04_RING_MEMBER_RING; ++i) {
            if (b04_member_name[i][0] == 0) continue;
            fprintf(f, "# member %u %s\n", b04_member_id[i], b04_member_name[i]);
        }
        fprintf(f, "seq,guest_seq,path,gate,gate_sets,member,shot,hash,changed,"
                   "delivered,submitted,dt_ms,drops,overw,hostcalls");
        for (k = 0; k < B04_RING_DRAW_KINDS; ++k) {
            fprintf(f, ",%s_calls,%s_px,%s_ms", b04_ring_draw_name[k],
                    b04_ring_draw_name[k], b04_ring_draw_name[k]);
        }
        fprintf(f, ",gate_ms,sleep_ms,pace_ms,gatewait_ms,wmo_ms,wso_ms,gma_ms,"
                   "host_wait_ms,host_present_ms,hash_ms");
        for (b = 0; b < B04_P2_COUNT; ++b) fprintf(f, ",p2_%s", b04_p2_names[b]);
        if (b04_t08_flags & T08_MEASURE) {
            fprintf(f,",t08_tid,t08_lost");
#define T08_COLUMN(tag,fn) fprintf(f,",t08_" #tag "_self_us");
            T08_SCOPES(T08_COLUMN)
#undef T08_COLUMN
        }
        fprintf(f, "\n");
    }
    for (i = 0; i < n; ++i) {
        B04RingRec *x = &r[i];
        sum_dt += x->dt_us;
        gate_us += x->gate_us;
        sleep_us += x->sleep_us;
        pace_us += x->pace_us;
        gatewait_us += x->gatewait_us;
        wmo_us += x->wmo_us;
        wso_us += x->wso_us;
        gma_us += x->gma_us;
        wait_us += x->host_wait_us;
        pres_us += x->host_present_us;
        hash_us += x->hash_us;
        hostcalls += x->hostcalls;
        changed += x->changed;
        submitted += x->submitted;
        drops += x->drops;
        overw += x->overw;
        if (x->delivered == 0u) ++never;
        if (x->dt_us > longest) { longest = x->dt_us; longest_seq = x->seq; }
        if (x->dt_us >= 100000u) ++slow;      /* >= 100 ms between frames */
        for (k = 0; k < B04_RING_DRAW_KINDS; ++k) {
            dl_calls[k] += x->calls[k];
            dl_px[k] += x->px[k];
            dl_us[k] += x->us[k];
        }
        for (b = 0; b < B04_P2_COUNT; ++b) p2[b] += x->p2[b];
        if (f != NULL) {
            fprintf(f, "%u,%u,%u,%u,%u,%u,%08x,%08x,%u,%u,%u,%.3f,%u,%u,%u",
                    x->seq, x->guest_seq, (unsigned)x->path, (unsigned)x->gate,
                    x->gate_sets, x->member, x->shot, x->hash, x->changed,
                    x->delivered, x->submitted, (double)x->dt_us / 1000.0,
                    x->drops, x->overw, x->hostcalls);
            for (k = 0; k < B04_RING_DRAW_KINDS; ++k) {
                fprintf(f, ",%u,%u,%.3f", x->calls[k], x->px[k],
                        (double)x->us[k] / 1000.0);
            }
            fprintf(f, ",%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f",
                    (double)x->gate_us / 1000.0, (double)x->sleep_us / 1000.0,
                    (double)x->pace_us / 1000.0,
                    (double)x->gatewait_us / 1000.0,
                    (double)x->wmo_us / 1000.0, (double)x->wso_us / 1000.0,
                    (double)x->gma_us / 1000.0,
                    (double)x->host_wait_us / 1000.0,
                    (double)x->host_present_us / 1000.0,
                    (double)x->hash_us / 1000.0);
            for (b = 0; b < B04_P2_COUNT; ++b) {
                fprintf(f, ",%.3f", (double)x->p2[b] / 1000.0);
            }
            if (b04_t08_flags & T08_MEASURE) {
                fprintf(f,",%u,%llu",x->t08_tid,(unsigned long long)x->t08_lost);
                for (b=0; b<T08_COUNT; ++b)
                    fprintf(f,",%llu",(unsigned long long)x->t08_self[b]);
            }
            fprintf(f, "\n");
        }
    }
    if (f != NULL) {
        fprintf(f, "# summary frames=%u span_ms=%.3f eff_fps=%.3f changed=%llu"
                   " never_shown=%llu drops=%llu overw=%llu submitted=%llu"
                   " slow_frames=%llu\n",
                n, (double)sum_dt / 1000.0,
                sum_dt != 0u ? (double)n * 1000000.0 / (double)sum_dt : 0.0,
                (unsigned long long)changed, (unsigned long long)never,
                (unsigned long long)drops, (unsigned long long)overw,
                (unsigned long long)submitted, (unsigned long long)slow);
        fclose(f);
    }

    snprintf(line, sizeof(line),
             "RING win=%.16s frames=%u span_ms=%.1f eff_fps=%.2f changed=%llu"
             " never_shown=%llu drops=%llu overw=%llu submitted=%llu"
             " hostcalls=%llu csv=%s",
             w->label, n, (double)sum_dt / 1000.0,
             sum_dt != 0u ? (double)n * 1000000.0 / (double)sum_dt : 0.0,
             (unsigned long long)changed, (unsigned long long)never,
             (unsigned long long)drops, (unsigned long long)overw,
             (unsigned long long)submitted, (unsigned long long)hostcalls, path);
    b04_ring_emit(line);
    if (n != 0u && dts != NULL) {
        snprintf(line, sizeof(line),
                 "RING dt_ms win=%.16s p50=%.1f p95=%.1f p99=%.1f max=%.1f"
                 " at_seq=%u slow_frames=%llu",
                 w->label, (double)b04_ring_pct(dts, n, 50u) / 1000.0,
                 (double)b04_ring_pct(dts, n, 95u) / 1000.0,
                 (double)b04_ring_pct(dts, n, 99u) / 1000.0,
                 (double)longest / 1000.0, (unsigned)longest_seq,
                 (unsigned long long)slow);
        b04_ring_emit(line);
    }
    snprintf(line, sizeof(line),
             "RING wait_ms win=%.16s gate=%.1f sleep=%.1f pace=%.1f"
             " gatewait=%.1f wmo=%.1f wso=%.1f gma=%.1f host_idle=%.1f"
             " host_present=%.1f hash=%.1f",
             w->label, (double)gate_us / 1000.0, (double)sleep_us / 1000.0,
             (double)pace_us / 1000.0, (double)gatewait_us / 1000.0,
             (double)wmo_us / 1000.0, (double)wso_us / 1000.0,
             (double)gma_us / 1000.0, (double)wait_us / 1000.0,
             (double)pres_us / 1000.0, (double)hash_us / 1000.0);
    b04_ring_emit(line);
    snprintf(line, sizeof(line),
             "RING asset_ms win=%.16s npa=%.1f npa_dir=%.1f zlib=%.1f horiz=%.1f"
             " png=%.1f jpeg_idct=%.1f jpeg_coef=%.1f jpeg_merge=%.1f"
             " jpeg_up=%.1f jpeg_hot=%.1f jpeg_roww=%.1f ogg_open=%.1f"
             " ogg_pcm=%.1f",
             w->label,
             (double)p2[B04_P2_NPA_READ] / 1000.0,
             (double)p2[B04_P2_NPA_DIR] / 1000.0,
             (double)p2[B04_P2_ZLIB] / 1000.0,
             (double)p2[B04_P2_HORIZ] / 1000.0,
             (double)p2[B04_P2_PNG_FILTER] / 1000.0,
             (double)p2[B04_P2_JPEG_IDCT] / 1000.0,
             (double)p2[B04_P2_JCOEF] / 1000.0,
             (double)p2[B04_P2_JMERGE] / 1000.0,
             (double)p2[B04_P2_JUPSAMP] / 1000.0,
             (double)p2[B04_P2_JHOT] / 1000.0,
             (double)p2[B04_P2_JROWW] / 1000.0,
             (double)p2[B04_P2_OGG_OPEN] / 1000.0,
             (double)p2[B04_P2_OGG_PCM] / 1000.0);
    b04_ring_emit(line);
    snprintf(line, sizeof(line),
             "RING draw win=%.16s c2=%llu/%llupx/%.1fms a2=%llu/%llupx/%.1fms"
             " f=%llu/%llupx/%.1fms 421bd0=%llu/%llupx/%.1fms"
             " 41df90=%llu/%llupx/%.1fms 422ec0=%llu/%llupx/%.1fms",
             w->label,
             (unsigned long long)dl_calls[0], (unsigned long long)dl_px[0],
             (double)dl_us[0] / 1000.0,
             (unsigned long long)dl_calls[1], (unsigned long long)dl_px[1],
             (double)dl_us[1] / 1000.0,
             (unsigned long long)dl_calls[2], (unsigned long long)dl_px[2],
             (double)dl_us[2] / 1000.0,
             (unsigned long long)dl_calls[3], (unsigned long long)dl_px[3],
             (double)dl_us[3] / 1000.0,
             (unsigned long long)dl_calls[4], (unsigned long long)dl_px[4],
             (double)dl_us[4] / 1000.0,
             (unsigned long long)dl_calls[5], (unsigned long long)dl_px[5],
             (double)dl_us[5] / 1000.0);
    b04_ring_emit(line);
    free(dts);
    w->flushed = 1u;
}

/* Sealing prevents late presenter updates. Never take the ring lock
 * across writes to the SD card. Records remain available until process exit. */
void b04_ring_finish(void)
{
    ring_lock();
    if (ring_sealed || !b04_ring_on) { ring_unlock(); return; }
    ring_sealed=1;
    ring_set_live(2);
    ring_unlock();
    for (uint32_t i=0; i<b04_ring_windows; ++i)
        if (b04_ring_win[i].used) b04_ring_flush(i);
}

/* --- public entry points --------------------------------------------- */
static void b04_ring_init(void)
{
    uint64_t t0;
    if (b04_ring_inited) return;
    b04_ring_inited = 1;
    b04_ring_load_specs();
    if (b04_ring_windows == 0u) return;
    b04_ring_rec = (B04RingRec *)calloc((size_t)B04_RING_CAP*b04_ring_windows, sizeof(B04RingRec));
    if (b04_ring_rec == NULL) {
        b04_ring_windows = 0u;
        b04_ring_emit("RING disabled: no memory");
        return;
    }
    b04_ring_on = 1;
    ring_set_live(1);
    t0 = b04_p2_now_us();
    b04_ring_t0_us = t0;
    b04_ring_reset_delta_base(t0);
    {
        char msg[512];
        uint32_t i;
        int off = snprintf(msg, sizeof(msg), "RING enabled cap=%u windows=%u:",
                           (unsigned)B04_RING_CAP, (unsigned)b04_ring_windows);
        for (i = 0; i < b04_ring_windows && off > 0 &&
                    (size_t)off < sizeof(msg); ++i) {
            off += snprintf(msg + off, sizeof(msg) - (size_t)off,
                            " %s(%s %u..%u)", b04_ring_win[i].label,
                            b04_ring_win[i].kind == 0u ? "seq" : "ms",
                            b04_ring_win[i].from, b04_ring_win[i].to);
            if (off < 0) break;
        }
        b04_ring_emit(msg);
    }
}

static void b04_ring_delta_draws(B04RingRec *x)
{
    uint32_t k;
    for (k = 0; k < B04_RING_DRAW_KINDS; ++k) {
        uint64_t calls = t08_add(&b04_ring_draw_calls[k],0);
        uint64_t us = t08_add(&b04_ring_draw_us[k],0);
        uint64_t px = (k < 3u) ? (uint64_t)b04_blit_pixels_done[k]
                               : (uint64_t)b04_b52_wbytes[k - 3u] / 4u;
        if (px >= b04_ring_prev_px[k]) x->px[k] = (uint32_t)(px - b04_ring_prev_px[k]);
        if (calls >= b04_ring_prev_calls[k]) {
            x->calls[k] = (uint32_t)(calls - b04_ring_prev_calls[k]);
        }
        if (us >= b04_ring_prev_us[k]) x->us[k] = (uint32_t)(us - b04_ring_prev_us[k]);
        b04_ring_prev_px[k] = px;
        b04_ring_prev_calls[k] = calls;
        b04_ring_prev_us[k] = us;
    }
}

/* Called once per guest frame, from the one place both platforms present
 * through (b04_present_surface -> b04_host_present_frame). */
static void ring_record(const uint8_t *bgra, uint32_t w, uint32_t h,
                      uint32_t pitch, uint32_t guest_seq, int path)
{
    B04RingRec *x;
    B04RingWindow *win;
    uint64_t now_us, snap[B04_P2_COUNT], gate_total, hostcalls;
    uint32_t hash, k;
    int wi = -1;

    if (!b04_ring_on) {
        b04_ring_init();
        if (!b04_ring_on) return;
    }
    if (bgra == NULL || w < 64u || h < 64u) { ++b04_ring_frames; return; }
    now_us = b04_p2_now_us();
    ++b04_ring_frames;
    if (ring_expired(b04_ring_frames,now_us)) {
        ++ring_grace_left;
        return;
    }
    win = b04_ring_window_for(b04_ring_frames, now_us, &wi);
    if (win == NULL) {
        /* Keep the delta base moving even outside a window so the first frame
         * of the next window does not carry minutes of backlog. */
        uint64_t g = b04_ring_gate_closed_us(now_us);
        uint32_t drops = 0u, overw = 0u;
        b04_ring_p2_snapshot(snap);
        memcpy(b04_ring_prev_p2, snap, sizeof(snap));
        b04_ring_prev_gate_us = g;
        b04_ring_prev_hostcalls = b04_ring_total_hostcalls();
        for (k = 0; k < 4u; ++k) b04_ring_prev_blk_us[k] = b04_diag_blk_ms[k];
        b04_ring_prev_pace_ms = b04_diag_blk_ms_pace;
        b04_ring_prev_gatewait_ms = b04_diag_blk_ms_gatewait;
        for (k = 0; k < B04_RING_DRAW_KINDS; ++k) {
            b04_ring_prev_us[k] = t08_add(&b04_ring_draw_us[k],0);
            b04_ring_prev_calls[k] = t08_add(&b04_ring_draw_calls[k],0);
            b04_ring_prev_px[k] = (k < 3u)
                ? (uint64_t)b04_blit_pixels_done[k]
                : (uint64_t)b04_b52_wbytes[k - 3u] / 4u;
        }
        b04_host_stage_delivery(&drops, &overw);
        b04_ring_prev_drops = drops;
        b04_ring_prev_overw = overw;
        b04_ring_prev_t_us = now_us;
        return;
    }
    ++win->seen;
    if (win->used >= B04_RING_CAP) return;

    x = &b04_ring_rec[(uint32_t)wi*B04_RING_CAP+win->used];
    memset(x, 0, sizeof(*x));
    /* Cumulative completed self times, not per-frame costs. Difference
     * consecutive rows only when the publisher, path and window agree. */
    if (b04_t08_flags & T08_MEASURE) {
        x->t08_tid = (unsigned)b04_thread_id;
        if (x->t08_tid < B04_LIVE_MAX) {
            T08Thread *th=&t08_times[x->t08_tid];
            x->t08_lost=t08_add(&th->lost,0);
            for (k=0;k<T08_COUNT;++k) x->t08_self[k]=t08_add(&th->sum[k].self,0);
        }
    }
    x->seq = b04_ring_frames;
    x->guest_seq = guest_seq;
    x->path = (uint16_t)(path > 0 ? path : 1);
    x->gate = (b04_diag_gate_closed_since_us != 0u) ? 1u : 0u;
    x->gate_sets = b04_diag_gate_sets;
    x->member = b04_member_last;
    x->dt_us = (b04_ring_prev_t_us != 0u && now_us > b04_ring_prev_t_us)
                   ? (uint32_t)(now_us - b04_ring_prev_t_us) : 0u;
    {
        uint64_t t0 = b04_p2_now_us();
        hash = b04_ring_hash(bgra, w, h, pitch);
        x->hash_us = (uint32_t)(b04_p2_now_us() - t0);
    }
    x->hash = hash;
    {
        uint32_t drops = 0u, overw = 0u;
        b04_host_stage_delivery(&drops, &overw);
        x->drops = (drops >= b04_ring_prev_drops)
                       ? drops - b04_ring_prev_drops : 0u;
        x->overw = (overw >= b04_ring_prev_overw)
                       ? overw - b04_ring_prev_overw : 0u;
        b04_ring_prev_drops = drops;
        b04_ring_prev_overw = overw;
    }
    hostcalls = b04_ring_total_hostcalls();
    if (hostcalls >= b04_ring_prev_hostcalls) {
        x->hostcalls = (uint32_t)(hostcalls - b04_ring_prev_hostcalls);
    }
    b04_ring_prev_hostcalls = hostcalls;
    b04_ring_delta_draws(x);

    gate_total = b04_ring_gate_closed_us(now_us);
    if (gate_total >= b04_ring_prev_gate_us) {
        uint64_t d = gate_total - b04_ring_prev_gate_us;
        x->gate_us = (d > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)d;
    }
    b04_ring_prev_gate_us = gate_total;
    for (k = 0; k < 4u; ++k) {
        uint64_t cur = b04_diag_blk_ms[k];
        uint64_t d = (cur >= b04_ring_prev_blk_us[k])
                         ? (cur - b04_ring_prev_blk_us[k]) : 0u;
        if (d > 4294967ull) d = 4294967ull;      /* clamp to 4294 s in us */
        b04_ring_prev_blk_us[k] = cur;
        switch (k) {
        case B04_BLK_SLP: x->sleep_us = (uint32_t)(d * 1000ull); break;
        case B04_BLK_WMO: x->wmo_us = (uint32_t)(d * 1000ull); break;
        case B04_BLK_WSO: x->wso_us = (uint32_t)(d * 1000ull); break;
        default: x->gma_us = (uint32_t)(d * 1000ull); break;
        }
    }
    /* PLANB-56: split the two waits the baseline could only sum.  `pace` is
     * the frame thread's own 16 ms poll at 0x4809A2 (a deliberate pacing
     * wait, never a bottleneck on its own); `gatewait` is a blocking wake at
     * the render gate (0x44B390 / 0x44B40F), the wait that owns a stall. */
    {
        uint64_t cur = b04_diag_blk_ms_pace;
        uint64_t d = (cur >= b04_ring_prev_pace_ms) ? cur - b04_ring_prev_pace_ms : 0u;
        if (d > 4294967ull) d = 4294967ull;
        b04_ring_prev_pace_ms = cur;
        x->pace_us = (uint32_t)(d * 1000ull);
    }
    {
        uint64_t cur = b04_diag_blk_ms_gatewait;
        uint64_t d = (cur >= b04_ring_prev_gatewait_ms)
                        ? cur - b04_ring_prev_gatewait_ms : 0u;
        if (d > 4294967ull) d = 4294967ull;
        b04_ring_prev_gatewait_ms = cur;
        x->gatewait_us = (uint32_t)(d * 1000ull);
    }
    b04_ring_p2_snapshot(snap);
    for (k = 0; k < B04_P2_COUNT; ++k) {
        uint64_t d = (snap[k] >= b04_ring_prev_p2[k])
                         ? (snap[k] - b04_ring_prev_p2[k]) : 0u;
        b04_ring_prev_p2[k] = snap[k];
        x->p2[k] = (d > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)d;
    }
    /* Stable alignment key across runs: which script member, which present
     * path, how many gate transitions had happened. */
    x->shot = (uint32_t)(x->member * 2654435761u) ^
              (uint32_t)(x->gate_sets * 2246822519u) ^
              (uint32_t)(x->path * 3266489917u);
    b04_ring_prev_t_us = now_us;
    ++win->used;
    b04_ring_last_seq_written = x->seq;
}

/* Called by the Switch presenter once a frame really went through
 * framebufferBegin/End (submitted != 0) or once it was claimed but could not
 * be shown (submitted == 0).  `guest_seq` is the guest's own publish ordinal
 * (the same number P52PRES prints as seq=), not the ring ordinal: a producer
 * that found every slot taken still takes a ring row, so the two can diverge
 * and the guest ordinal is the one both sides really agree on. */
static void ring_delivery(uint32_t guest_seq, uint32_t host_wait_us,
                      uint32_t host_present_us, int submitted)
{
    B04RingWindow *win;
    B04RingRec *x = NULL;
    uint32_t i, j;
    if (!b04_ring_on) return;
    for (i = 0; i < b04_ring_windows && x == NULL; ++i) {
        win = &b04_ring_win[i];
        if (win->flushed || win->used == 0u) continue;
        for (j = win->used; j > 0u; --j) {
            B04RingRec *c = &b04_ring_rec[i*B04_RING_CAP+j-1u];
            if (c->guest_seq != guest_seq) continue;
            x = c;
            break;
        }
    }
    if (x == NULL) return;
    x->delivered = 1u;
    x->submitted = submitted != 0 ? 1u : 0u;
    x->host_wait_us = host_wait_us;
    x->host_present_us = host_present_us;
    x->changed = (b04_ring_have_hash && x->hash == b04_ring_last_hash) ? 0u : 1u;
    b04_ring_have_hash = 1;
    b04_ring_last_hash = x->hash;
}

void b04_ring_publish(const uint8_t *bgra, uint32_t w, uint32_t h,
                      uint32_t pitch, uint32_t guest_seq, int path)
{
    if (ring_state()==2u) return;
    ring_lock();
    if (!ring_sealed) ring_record(bgra,w,h,pitch,guest_seq,path);
    if (!b04_ring_on) ring_set_live(2);
    int finish = !ring_sealed && ring_grace_left>=B04_RING_GRACE;
    ring_unlock();
    if (finish) b04_ring_finish();
}

void b04_ring_deliver(uint32_t guest_seq, uint32_t wait_us, uint32_t present_us, int submitted)
{
    if (!ring_live()) return;
    ring_lock();
    if (!ring_sealed) ring_delivery(guest_seq,wait_us,present_us,submitted);
    ring_unlock();
}

/* Win64 has no separate presenter: publication *is* presentation. */
void b04_ring_deliver_direct(uint32_t guest_seq)
{
    b04_ring_deliver(guest_seq, 0u, 0u, 1);
}
