/* Included once in b04_probe.c after B04BlitHead and B04BlitRow.
 * Every real write and register epilogue still runs on the original CPU path.
 * Never infer absence of CPU reads from equality between two snapshots.
 */
#include "gpu.h"
#include "add_cached.inc"
#include <stdatomic.h>

enum { PIXELS=GW*GH, CANVAS=4*PIXELS, M10_N=120 };
typedef struct {
    Batch batch, previous;
    uint32_t pool[B04_POOL_WORDS], saved[B04_POOL_WORDS];
    uint32_t before[PIXELS], expected[PIXELS], gpu[PIXELS], delta[PIXELS], cache[PIXELS];
} M10Buffers;

static struct {
    atomic_bool enabled;
    atomic_uint frames, owner, foreign;
    unsigned start,count,first,depth,current,ordinal,done,used,prev_used;
    unsigned hits,n,ncache,fail,badcache,skipped,rows,pixels,variants,foreign0;
    bool invalid,open,selected,started,only_add,prev_valid,trace;
    uint32_t target,kind,flags,factor,pc;
    uint32_t pattern[MAX_LAYERS][3];
    bool pattern_set;
    uint8_t *base;
    uint64_t prep,neon,t0;
    uint64_t cpu[M10_N],gpu[M10_N],cached[M10_N];
    FILE *log;
    M10Buffers *buf;
    /* PLANB-56 M12 Phase 1: the baseline could only say "n=0 shadow
     * samples".  These counters answer the question that was actually being
     * asked: *how much compositing happened anyway*.  Every field below is
     * fed from counters that already exist and are maintained for every guest
     * thread, so a foreign-thread blitter can never hide behind n=0 again. */
    uint64_t st_calls[8], st_px[8];      /* per family, all threads       */
    uint64_t st_prev_calls[8], st_prev_px[8];
    uint64_t st_frame_foreign;           /* foreign calls in the last frame */
    uint64_t st_all_foreign;             /* foreign calls since enable    */
    uint64_t st_all_owner;               /* owner-thread calls since enable */
    uint32_t st_rej[16];                 /* shadow reject reasons         */
    uint32_t st_invalid_why;
    uint32_t st_stat_lines;
    uint64_t st_prev_frame_tick;
    unsigned st_last_stat_frame;
} m10;

static uint64_t m10_us(uint64_t dt) {
    return dt*1000000ull/armGetSystemTickFreq();
}

/* Shadow rejection reasons.  `skipped` alone made every rejection look the
 * same, which is why "M10 n=0" could not be told apart from "no compositing
 * happened".  Each place that invalidates a window names its own reason. */
enum { M10W_NONE = 0, M10W_FOREIGN, M10W_DST, M10W_OP, M10W_SRC, M10W_RESTART,
       M10W_OPEN, M10W_SHORT, M10W_PATTERN, M10W_NONEON, M10W_GPU,
       M10W_COUNT };
static const char *const m10_why_name[M10W_COUNT] = {
    "none", "foreign", "dst", "op", "src", "restart", "open", "short",
    "pattern", "noneon", "gpu"
};
static void m10_why(unsigned w) {
    if (w && w < M10W_COUNT) ++m10.st_rej[w];
}
/* Family index of a blitter entry point: 0 C2 1 A2 2 F 3 421BD0 4 41DF90
 * 5 422EC0 6 unknown. */
static unsigned m10_kind_index(unsigned op) {
    switch (op) {
    case 0x42B320u: return 0u;
    case 0x41A510u: return 1u;
    case 0x425BA0u: return 2u;
    case 0x421BD0u: return 3u;
    case 0x41DF90u: return 4u;
    case 0x422EC0u: return 5u;
    default: return 6u;
    }
}
/* Snapshot the per-family call/pixel counters that the native blitters
 * maintain for every thread (b04_blit_calls / b04_blit_pixels_done and the
 * b52 pair).  Reproduced here instead of added to them, so there is exactly
 * one source of truth. */
static void m10_snapshot_families(uint64_t calls[8], uint64_t px[8]) {
    b04_m12_family_counters(calls, px);
}
static void m10_stat_line(const char *tag, unsigned frame) {
    if (!m10.log || m10.st_stat_lines >= 64u) return;
    ++m10.st_stat_lines;
    fprintf(m10.log,
            "# M10STAT %s frame=%u all=c2:%llu/%llupx a2:%llu/%llupx"
            " f:%llu/%llupx 421bd0:%llu/%llupx 41df90:%llu/%llupx"
            " 422ec0:%llu/%llupx owner=%llu foreign=%llu last_frame_foreign=%llu"
            " shadow n=%u skipped=%u rej=foreign:%u,dst:%u,op:%u,src:%u,"
            "restart:%u,open:%u,short:%u,pattern:%u,noneon:%u,gpu:%u\n",
            tag, frame,
            (unsigned long long)m10.st_calls[0], (unsigned long long)m10.st_px[0],
            (unsigned long long)m10.st_calls[1], (unsigned long long)m10.st_px[1],
            (unsigned long long)m10.st_calls[2], (unsigned long long)m10.st_px[2],
            (unsigned long long)m10.st_calls[3], (unsigned long long)m10.st_px[3],
            (unsigned long long)m10.st_calls[4], (unsigned long long)m10.st_px[4],
            (unsigned long long)m10.st_calls[5], (unsigned long long)m10.st_px[5],
            (unsigned long long)m10.st_all_owner,
            (unsigned long long)m10.st_all_foreign,
            (unsigned long long)m10.st_frame_foreign, m10.n, m10.skipped,
            m10.st_rej[M10W_FOREIGN], m10.st_rej[M10W_DST], m10.st_rej[M10W_OP],
            m10.st_rej[M10W_SRC], m10.st_rej[M10W_RESTART],
            m10.st_rej[M10W_OPEN], m10.st_rej[M10W_SHORT],
            m10.st_rej[M10W_PATTERN], m10.st_rej[M10W_NONEON],
            m10.st_rej[M10W_GPU]);
    fflush(m10.log);
}
static int m10_cmp(const void *p,const void *q) {
    uint64_t a=*(const uint64_t *)p,b=*(const uint64_t *)q;
    return (a>b)-(a<b);
}

static void m10_totals(void) {
    if (!m10.log) return;
    char msg[256];
    unsigned n=m10.n;
    double a=0,b=0,c=0;
    for (unsigned i=0;i<n;i++) {
        a+=m10.cpu[i]; b+=m10.gpu[i]; c+=m10.cached[i];
    }
    if (n) { a/=n; b/=n; c/=n; }
    qsort(m10.cpu,n,sizeof(uint64_t),m10_cmp);
    qsort(m10.gpu,n,sizeof(uint64_t),m10_cmp);
    qsort(m10.cached,n,sizeof(uint64_t),m10_cmp);
    unsigned j=n?(95*n+99)/100-1:0;
    bool complete=n>=30 && n==m10.count && !m10.fail && !m10.badcache && a>0;
    bool cache_ok=m10.ncache==n && n && !m10.badcache && c>0;
    // Require GPU to beat the faster valid CPU path as well as the NEON gate.
    double ref=cache_ok && c<a ? c : a;
    uint64_t p95=cache_ok && c<a ? m10.cached[j] : m10.cpu[j];
    bool candidate=complete && (ref-b>=2000.0 || b<=ref*0.85) &&
                   m10.gpu[j]<=p95 && m10.gpu[j]<=m10.cpu[j];
    snprintf(msg,sizeof msg,"M10 %s n=%u skip=%u bad=%u cache_bad=%u hits=%u "
             "mean_us=%.1f/%.1f/%.1f p95_us=%llu/%llu/%llu candidate=%d live=cpu",
             m10.trace?"trace":"shadow",n,m10.skipped,m10.fail,m10.badcache,m10.hits,
             a,cache_ok?c:0,b,(unsigned long long)m10.cpu[j],
             (unsigned long long)(cache_ok?m10.cached[j]:0),
             (unsigned long long)m10.gpu[j],candidate);
    b04_sw_evidence(msg);
    fprintf(m10.log,"# %s\n",msg);
    /* PLANB-56 M12: the aggregate that stops `n=0` from hiding a real
     * compositing hotspot.  It is printed on the console evidence channel too,
     * so an unflushed/timed-out capture still carries it. */
    m10_stat_line("final", m10.current);
    {
        char line[224];
        snprintf(line, sizeof line,
                 "M10 COUNTS all_owner=%llu all_foreign=%llu c2=%llu/%llupx "
                 "a2=%llu/%llupx f=%llu/%llupx 421bd0=%llu/%llupx "
                 "41df90=%llu/%llupx 422ec0=%llu/%llupx shadow_n=%u skip=%u",
                 (unsigned long long)m10.st_all_owner,
                 (unsigned long long)m10.foreign,
                 (unsigned long long)m10.st_calls[0], (unsigned long long)m10.st_px[0],
                 (unsigned long long)m10.st_calls[1], (unsigned long long)m10.st_px[1],
                 (unsigned long long)m10.st_calls[2], (unsigned long long)m10.st_px[2],
                 (unsigned long long)m10.st_calls[3], (unsigned long long)m10.st_px[3],
                 (unsigned long long)m10.st_calls[4], (unsigned long long)m10.st_px[4],
                 (unsigned long long)m10.st_calls[5], (unsigned long long)m10.st_px[5],
                 m10.n, m10.skipped);
        b04_sw_evidence(line);
        fprintf(stderr, "%s\n", line);
        fflush(stderr);
    }
    fclose(m10.log); m10.log=NULL;
}

// File contains: first_present frame_count first_call layer_count.
// first_present is the global ordinal across both present event names (from 1).
// first_call is one-based per frame. 0 0 for the last two fields selects trace.
bool b04_m10_init(void) {
    FILE *in=fopen("sdmc:/muramasa/b04-m10.txt","rb");
    if (!in) return false;
    int n=fscanf(in,"%u %u %u %u",&m10.start,&m10.count,&m10.first,&m10.depth);
    fclose(in);
    /* PLANB-56 M12: trace mode does not touch the cpu/gpu/cached arrays, so the
     * 120-frame shadow limit does not apply there.  A single boot can now trace
     * a 500-frame span (both the 1410..1440 gate stall and the 1740..1800
     * compositing dip) instead of needing two boots. */
    m10.trace = (n == 4 && m10.depth == 0);
    if (n!=4 || m10.start==0 || m10.count<30 ||
        m10.count > (m10.trace ? 4096u : M10_N) ||
        m10.start>UINT32_MAX-m10.count || m10.first>65535 || m10.depth>MAX_LAYERS ||
        (!!m10.first != !!m10.depth)) {
        b04_sw_evidence("M10 invalid config, disabled");
        return false;
    }
    m10.buf=calloc(1,sizeof *m10.buf);
    if (!m10.buf) { b04_sw_evidence("M10 no capture memory"); return false; }
    /* Prime the per-family delta base so the first frame does not inherit the
     * whole boot's blit history. */
    m10_snapshot_families(m10.st_prev_calls, m10.st_prev_px);
    char path[128];
    snprintf(path,sizeof path,"sdmc:/muramasa/m10-%llu.csv",(unsigned long long)armGetSystemTick());
    m10.log=fopen(path,"w");
    if (!m10.log) { free(m10.buf); m10.buf=NULL; return false; }
    setvbuf(m10.log,NULL,_IOFBF,65536);
    b04_sw_evidence(path);
    fprintf(m10.log,"frame,tid,call,pc,kind,flags,F,target,rows,pixels,variants,"
                    "same_bytes,neon_us,prep_us,cache_us,gpu_total_us,bad_bytes,first_byte,status\n");
    m10.enabled=true;
    return !m10.trace;
}

/* PLANB-56 M12: entry point for the plain CPU presenter.  Identical capture,
 * no deko3d device and no swapchain, so a shadow/trace run measures the default
 * render path instead of replacing it. */
bool b04_m10_init_cpu(void) { return b04_m10_init(); }

void b04_m10_end(void) {
    m10.enabled=false;
    m10_totals();
    free(m10.buf); m10.buf=NULL;
}

static void m10_build_delta(M10Buffers *z) {
    memset(z->delta,0,CANVAS);
    for (unsigned k=0;k<z->batch.layers;k++) for (unsigned y=0;y<GH;y++) {
        GpuRow r=z->batch.row[k][y];
        if (!r.mode) continue;
        for (uint32_t i=0;i<r.count;i++) {
            uint32_t s;
            if (r.mode==ADD_SOLID)
                s=i<(r.count&~15u) && (i&1u) ? r.aux : r.base;
            else s=z->pool[r.base+((r.phase+i*r.step)>>16)];
            uint32_t w=(r.mode&USE_ALPHA)?((s>>24)*r.factor)>>8:r.factor;
            unsigned pos=y*GW+r.x+i;
            z->delta[pos]=b04_blit_px_add(z->delta[pos],s,w);
        }
    }
    z->previous=z->batch;
    memcpy(z->saved,z->pool,m10.used*4u);
    m10.prev_used=m10.used;
    m10.prev_valid=true;
}

static void m10_evaluate(void) {
    M10Buffers *z=m10.buf;
    /* PLANB-56 M12: charge the frame that just ended to the per-family totals
     * *before* any early return, so trace and shadow runs both report how
     * much compositing really happened (and from whose thread). */
    {
        uint64_t calls[8], px[8];
        m10_snapshot_families(calls, px);
        for (unsigned k = 0; k < 8u; ++k) {
            if (calls[k] >= m10.st_prev_calls[k])
                m10.st_calls[k] += calls[k] - m10.st_prev_calls[k];
            if (px[k] >= m10.st_prev_px[k])
                m10.st_px[k] += px[k] - m10.st_prev_px[k];
            m10.st_prev_calls[k] = calls[k];
            m10.st_prev_px[k] = px[k];
        }
        m10.st_frame_foreign = m10.foreign - m10.foreign0;
        m10.st_all_foreign = m10.foreign;
        if (m10.st_last_stat_frame == 0u ||
            m10.current >= m10.st_last_stat_frame + 30u) {
            m10.st_last_stat_frame = m10.current;
            m10_stat_line(m10.trace ? "trace" : "shadow", m10.current);
        }
    }
    if (m10.trace) {
        if (m10.foreign!=m10.foreign0)
            fprintf(m10.log,"# frame=%u foreign=%u\n",m10.current,m10.foreign-m10.foreign0);
        return;
    }
    if (m10.invalid || m10.open || m10.done!=m10.depth ||
        m10.foreign!=m10.foreign0 || !m10.neon) {
        ++m10.skipped;
        if (m10.foreign!=m10.foreign0) m10_why(M10W_FOREIGN);
        else if (m10.open) m10_why(M10W_OPEN);
        else if (m10.done!=m10.depth) m10_why(M10W_SHORT);
        else if (!m10.neon) m10_why(M10W_NONEON);
        else m10_why(m10.st_invalid_why ? m10.st_invalid_why : M10W_DST);
        fprintf(m10.log,"# frame=%u rejected completed=%u foreign=%u why=%s\n",
                m10.current,m10.done,m10.foreign-m10.foreign0,
                m10_why_name[m10.st_invalid_why ? m10.st_invalid_why : M10W_DST]);
        return;
    }
    m10.pattern_set=true;
    unsigned i=m10.n;
    m10.cpu[i]=m10_us(m10.neon);
    if (m10.only_add) {
        uint64_t t=armGetSystemTick();
        if (m10.prev_valid && m10.prev_used==m10.used &&
            !memcmp(&z->previous,&z->batch,sizeof(Batch)) &&
            !memcmp(z->pool,z->saved,m10.used*4u)) ++m10.hits;
        else m10_build_delta(z);
        memcpy(z->cache,z->before,CANVAS);
        add_cached_a2((uint8_t *)z->cache,(const uint8_t *)z->delta,CANVAS);
        m10.cached[i]=m10_us(m10.prep+armGetSystemTick()-t);
        ++m10.ncache;
        if (memcmp(z->expected,z->cache,CANVAS)) ++m10.badcache;
    }
    uint64_t t=armGetSystemTick();
    bool ok=b04_gpu_compute(&z->batch,z->pool,m10.used,z->before,z->gpu);
    m10.gpu[i]=m10_us(m10.prep+armGetSystemTick()-t);
    unsigned bad=0,first=UINT32_MAX;
    if (ok) {
        const uint8_t *a=(const uint8_t *)z->expected,*b=(const uint8_t *)z->gpu;
        for (unsigned k=0;k<CANVAS;k++) if (a[k]!=b[k]) {
            if (!bad) first=k;
            ++bad;
        }
    }
    if (bad) fprintf(m10.log,"# mismatch frame=%u x=%u y=%u channel=%u cpu=%02x gpu=%02x\n",
                     m10.current,(first/4)%GW,(first/4)/GW,first%4,
                     ((const uint8_t *)z->expected)[first],((const uint8_t *)z->gpu)[first]);
    if (!ok || bad) ++m10.fail;
    fprintf(m10.log,"%u,%u,%u,0,batch,0,0,%08x,0,0,0,1,%llu,%llu,%llu,%llu,%u,%u,%s\n",
            m10.current,m10.owner-1u,m10.first,m10.target,
            (unsigned long long)m10.cpu[i],(unsigned long long)m10_us(m10.prep),
            (unsigned long long)m10.cached[i],(unsigned long long)m10.gpu[i],
            bad,first,!ok?"gpu_error":bad?"mismatch":"ok");
    ++m10.n;
    if (!ok) { m10.enabled=false; m10_totals(); }
}

static void m10_frame(void) {
    if (!m10.enabled) return;
    unsigned tid=(unsigned)b04_thread_id+1;
    if (!m10.owner) {
        unsigned frame=++m10.frames;
        if (frame<m10.start) return;
        unsigned empty=0;
        if (!atomic_compare_exchange_strong(&m10.owner,&empty,tid)) return;
        m10.current=frame;
    } else if (m10.owner!=tid) {
        ++m10.foreign;
        return;
    } else {
        m10_evaluate();
        if (!m10.enabled) return;
        if (++m10.current>=m10.start+m10.count) {
            m10.enabled=false;
            m10_totals(); return;
        }
    }
    m10.foreign0=m10.foreign;
    m10.done=m10.used=m10.ordinal=0;
    m10.invalid=m10.open=m10.started=false;
    m10.st_invalid_why=M10W_NONE;
    m10.only_add=true;
    m10.base=NULL;
    m10.prep=m10.neon=0;
    uint64_t t=armGetSystemTick();
    memset(&m10.buf->batch,0,sizeof(Batch));
    m10.prep=armGetSystemTick()-t;
}

static bool m10_ours(void) {
    return m10.enabled && m10.owner==(unsigned)b04_thread_id+1u;
}
static bool m10_collecting(void) {
    return m10_ours() && m10.open && m10.selected && !m10.invalid;
}

static bool m10_same;
static void m10_begin(const B04BlitHead *h,unsigned kind) {
    if (!m10.enabled || !m10.owner) return;
    if (!m10_ours()) { ++m10.foreign; return; }
    ++m10.st_all_owner;
    if (m10.open && m10.selected) { m10.invalid=true; m10.st_invalid_why=M10W_RESTART; }
    ++m10.ordinal;
    m10.selected=!m10.trace && m10.ordinal>=m10.first &&
                 m10.ordinal<m10.first+m10.depth;
    if (m10.trace && m10.open) m10.base=NULL;
    m10.open=false;
    if (!m10.selected && !m10.trace) return;
    if (m10.trace) {
        m10.invalid=false;
    }
    m10.open=true;
    m10.kind=kind; m10.flags=h->flags; m10.factor=h->F;
    m10.pc=b04_read32(g_esp);
    m10.pixels=m10.rows=m10.variants=0;
    uint64_t t=armGetSystemTick();
    uint32_t va=b04_read32(h->A+0x14u);
    uint8_t *base=NULL;
    if (h->mode || !b04_blit_span(va,CANVAS,&base)) {
        m10.invalid=true; m10.st_invalid_why=M10W_DST;
    }
    uint64_t dt=armGetSystemTick()-t;
    /* PLANB-56 M12: `same_bytes` is only meaningful for a selected shadow
     * window.  In trace mode `m10.selected` is false by definition, so the
     * 2.36 MB memcmp used to be paid on every blit for a column nobody reads --
     * 4.2 GB of compares in the 1740..1800 window, which is what made the
     * trace run slower than the shadow-free baseline.  Trace rows now report
     * same_bytes=0. */
    m10_same = !m10.trace && !m10.invalid && m10.base==base && va==m10.target &&
               !memcmp(m10.buf->expected,base,CANVAS);
    if (m10.selected && !m10.invalid) {
        if (m10.started && !m10_same) {
            m10.invalid=true; m10.st_invalid_why=M10W_RESTART;
        }
        if (!m10.started) {
            t=armGetSystemTick();
            memcpy(m10.buf->before,base,CANVAS);
            dt+=armGetSystemTick()-t;
            m10.started=true;
        }
    }
    m10.base=base; m10.target=va;
    m10.prep+=dt;
    m10.t0=armGetSystemTick();
}

static void m10_row_meta(unsigned variant,unsigned n) {
    ++m10.rows; m10.pixels+=n;
    if (variant<32) m10.variants|=1u<<variant;
}

static bool m10_disjoint(const uint8_t *src,size_t bytes) {
    uintptr_t a=(uintptr_t)src,b=(uintptr_t)m10.base;
    if (!a || !bytes || a>UINTPTR_MAX-bytes) return false;
    return a+bytes<=b || b+CANVAS<=a;
}
static bool m10_source(const uint8_t *linear,const uint8_t *page,
                       uint32_t phase,uint32_t step,uint32_t n) {
    if (linear) return m10_disjoint(linear,(size_t)n*4);
    if (!page || !n || n>GW) return false;
    int64_t end=(int64_t)phase+(int64_t)(int32_t)step*(n-1u);
    if (end<0 || end>UINT32_MAX) return false;
    unsigned a=phase>>16,b=(uint32_t)end>>16;
    unsigned lo=a<b?a:b, hi=a>b?a:b;
    return m10_disjoint(page+4u*lo,(hi-lo+1u)*4u);
}

#include "blend_encode.inc"
static void m10_cf_row(unsigned kind,const B04BlitHead *h,const B04BlitRow *r,
                       unsigned y,uint32_t xs,uint32_t xe) {
    if (!m10_ours() || !m10.open) return;
    unsigned n=(xe-xs)/4u;
    m10_row_meta(r->variant,n);
    if (!m10_collecting()) return;
    if (y>=GH || ((xs|xe)&3u) || xe>GW*4u || m10.done>=MAX_LAYERS ||
        r->dst!=m10.base+y*GW*4u+xs ||
        (r->variant!=B04_BV_SOLID && !m10_source(r->src,r->sbase,r->P,r->R,n))) {
        m10.invalid=true;
        m10.st_invalid_why = (r->dst!=m10.base+y*GW*4u+xs) ? M10W_DST : M10W_SRC;
        return;
    }
    if (!encode_cf(kind,h,r,xs/4u,m10.buf->pool,B04_POOL_WORDS,
                   &m10.used,&m10.buf->batch.row[m10.done][y])) {
        m10.invalid=true; m10.st_invalid_why=M10W_OP;
    }
}

// Pre-walk and row packing are charged to the GPU path. Comparison snapshots
// and reference execution are excluded. No replay mutates guest memory.
static void m10_start_exec(void) {
    if (!m10_ours() || !m10.open) return;
    uint64_t now=armGetSystemTick();
    m10.prep+=now-m10.t0; m10.t0=now;
}
static void m10_finish_exec(void) {
    if (!m10_ours() || !m10.open) return;
    uint64_t dt=armGetSystemTick()-m10.t0;
    m10.open=false;
    if (!m10.rows) { m10.invalid=true; m10.st_invalid_why=M10W_SHORT; }
    if (!m10.invalid) memcpy(m10.buf->expected,m10.base,CANVAS);
    else m10.base=NULL;
    if (m10.trace) {
        fprintf(m10.log,"%u,%u,%u,%08x,%x,%04x,%u,%08x,%u,%u,%x,%u,%llu,0,0,0,0,0,%s\n",
                m10.current,m10.owner-1u,m10.ordinal,m10.pc,m10.kind,m10.flags,
                m10.factor,m10.target,m10.rows,m10.pixels,m10.variants,m10_same,
                (unsigned long long)m10_us(dt),m10.invalid?"reject":"trace");
    } else if (m10.selected && !m10.invalid) {
        uint32_t signature[]={m10.kind,m10.pc,m10.flags};
        if (!m10.pattern_set) memcpy(m10.pattern[m10.done],signature,sizeof signature);
        else if (memcmp(m10.pattern[m10.done],signature,sizeof signature)) {
            m10.invalid=true; m10.st_invalid_why=M10W_PATTERN; return;
        }
        m10.only_add &= m10.kind==0x41A510u;
        m10.buf->batch.layers=++m10.done;
        m10.neon+=dt;
    }
}
