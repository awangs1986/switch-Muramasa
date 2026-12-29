/* T10-T12. Only a synchronous native draw boundary may commit to Guest.
 * No CPU write is suppressed in verify or multi-layer queue mode. */
#include "t11.h"
#include "t15_resident.h"
enum { T11_FRAME_BYTES=GW*GH*4u };
static struct {
    atomic_uint owner,foreign;
    unsigned active, compare, failed, count, checked, applied, rejected;
    unsigned begin_foreign, checked_layers, misses[8], totals[6];
    unsigned frame;
    uint64_t begin_tick, ref_tick, prep_ticks, cpu_ticks, upload_ticks, wait_ticks, read_ticks;
    uint64_t reused, copied, commit_ticks;
    T11Cost cost;
    T11Draw draw;
    const uint8_t *table;
    uint32_t table_n,table_va;
    bool prebound;
    uint32_t *result, *snapshot;
} t11;
/* Both issuer identity and availability change in a single CAS. No
 * non-atomic draw or helper state may be inspected before acquisition. */
enum { T11_CLOSED=1u };
static atomic_uint t11_lease;   /* 0 free, 1 closed, guest tid + 2 held */
static struct {
    atomic_uint claims,denied,contended,no_park,no_mutex;
    unsigned issued,verified,applied,by[5];
    uint64_t ticks;
} t14_loans;
/* Hand the snapshot request to the issuer. Reading non-atomic worker
 * statistics from the presentation thread can race a job in flight. */
static atomic_bool t14_snapshot_requested;
void b04_t11_prefix_request(void)
{
    if (b04_t14_live) atomic_store_explicit(&t14_snapshot_requested,true,memory_order_release);
}
static bool t14_bands_open(void);
static void t14_bands_close(void);
static void t14_bands_report(void);
static bool t14_bands_execute(void);
static void t14_save_cf(const B04BlitRow *r,unsigned y);
static bool t14_cpu(void) {return b04_t11_mode>=T11_BANDS_VERIFY;}
bool b04_t11_release(void)
{
    unsigned idle=0;
    if (!atomic_compare_exchange_strong(&t11_lease,&idle,T11_CLOSED)) return idle==T11_CLOSED;
    t14_bands_close();
    free(t11.result); free(t11.snapshot);
    t11.result=t11.snapshot=NULL;
    return true;
}
static unsigned t11_tid(void) {return (unsigned)b04_thread_id+1u;}
static bool t11_ours(void) {
    return (unsigned)b04_thread_id<B04_LIVE_MAX && atomic_load(&t11_lease)==t11_tid()+1u;
}
static bool t14_borrowable(unsigned kind)
{
    unsigned who=t11_tid();
    if (!(b04_t14_options&8192u) || !t14_cpu() || atomic_load(&t11.owner)!=3u ||
        (who!=4u && who!=6u) || kind>=5u) return false;
    uint32_t token=atomic_load_explicit(&t14_park_token,memory_order_acquire);
    if (!token || token!=b04_read32(0x00534818u)) {
        ++t14_loans.no_park;
        return false;
    }
    uint32_t lock=b04_read32(0x005d490cu);
    if (!lock) {++t14_loans.no_mutex;return false;}
    b04_obj_lock();
    const B04GuestHandle *ev=find_guest_handle(token),*mu=find_guest_handle(lock);
    bool ok=ev && ev->kind==B04_HANDLE_EVENT && ev->event_manual && !ev->event_signaled &&
            mu && mu->kind==B04_HANDLE_MUTEX && mu->mutex_owner==who &&
            mu->mutex_recursion && token==atomic_load_explicit(&t14_park_token,memory_order_acquire);
    b04_obj_unlock();
    if (!ok) ++t14_loans.no_mutex;
    return ok;
}
static uint64_t t11_us(uint64_t ticks) {return ticks*5ull/96ull;}

/* Exclude orphaned stages from the matched comparison. Time all the
 * active CPU capture/validation, staging, dispatch, fence and readback,
 * plus the CPU reference for the very same layers. Per-layer expected
 * canvas copies are purely a diagnostic expense and shown separately.
 * GPU execution cannot suppress a CPU draw in either queue mode. */
typedef struct {
    unsigned groups,layers;
    uint64_t total,upload,wait,read,ref,expect;
} T14QueueCost;
static T14QueueCost t14_group,t14_matched;
static unsigned t14_depth_seen;
static void t14_queue_stage(uint64_t now)
{
    if (b04_t11_mode!=T11_QUEUE) return;
    if (t11.cost.staged==1u) memset(&t14_group,0,sizeof(t14_group));
    ++t14_group.layers;
    t14_depth_seen=t11.cost.depth;
    t14_group.total+=now-t11.begin_tick;
    t14_group.upload+=t11.cost.upload_ticks;
    t14_group.wait+=t11.cost.wait_ticks;
    t14_group.read+=t11.cost.read_ticks;
}
static void t14_queue_match(void)
{
    if (b04_t11_mode!=T11_QUEUE) return;
    if (t14_group.layers!=t11.cost.layers || t11.cost.layers!=t11.cost.depth) {
        t11.failed=1;
        return;
    }
    ++t14_matched.groups;
    t14_matched.layers+=t14_group.layers;
    t14_matched.total+=t14_group.total;
    t14_matched.upload+=t14_group.upload;
    t14_matched.wait+=t14_group.wait;
    t14_matched.read+=t14_group.read;
    t14_matched.ref+=t14_group.ref;
    t14_matched.expect+=t14_group.expect;
}
void b04_t11_report(void)
{
    if (!t11.owner) return;
    bool held=t11_ours();
    unsigned idle=0;
    if (!held && !atomic_compare_exchange_strong(&t11_lease,&idle,UINT32_MAX)) return;
    if (t14_cpu()) t14_bands_report();
    char msg[672];
    if (t14_depth_seen) {
        snprintf(msg,sizeof(msg),"T14_QUEUE depth=%u groups=%u layers=%u staged=%u unmatched=%u "
                 "total_us=%llu upload_us=%llu wait_us=%llu read_us=%llu ref_us=%llu snapshot_us=%llu "
                 "bad=%u apply=%u",t14_depth_seen,t14_matched.groups,t14_matched.layers,t11.count,
                 t11.count-t14_matched.layers,(unsigned long long)t11_us(t14_matched.total),
                 (unsigned long long)t11_us(t14_matched.upload),(unsigned long long)t11_us(t14_matched.wait),
                 (unsigned long long)t11_us(t14_matched.read),(unsigned long long)t11_us(t14_matched.ref),
                 (unsigned long long)t11_us(t14_matched.expect),t11.failed,t11.applied);
        b04_sw_evidence(msg);
    }
    if (t14_cpu() && (b04_t14_options&8192u)) {
        snprintf(msg,sizeof(msg),"T14_OWNER claims=%u denied=%u busy=%u issued=%u verify=%u apply=%u "
                 "c2=%u a2=%u f=%u fade=%u d2=%u kernel_us=%llu no_park=%u no_mutex=%u",
                 atomic_load(&t14_loans.claims),atomic_load(&t14_loans.denied),
                 atomic_load(&t14_loans.contended),t14_loans.issued,t14_loans.verified,t14_loans.applied,
                 t14_loans.by[0],t14_loans.by[1],t14_loans.by[2],t14_loans.by[3],t14_loans.by[4],
                 (unsigned long long)t11_us(t14_loans.ticks),
                 atomic_load(&t14_loans.no_park),atomic_load(&t14_loans.no_mutex));
        b04_sw_evidence(msg);
    }
    snprintf(msg,sizeof(msg),
        "T11_RESULT frame=%u n=%u compare=%u layers=%u apply=%u bad=%u reject=%u "
        "foreign=%u c2=%u a2=%u f=%u fade=%u d2=%u sprite=%u "
        "copied=%llu reused=%llu prep_us=%llu upload_us=%llu wait_us=%llu read_us=%llu commit_us=%llu ref_us=%llu "
        "skip=geometry:%u,alias:%u,mode:%u,span:%u,small:%u,foreign:%u,submit:%u,debug:%u",
        t11.frame,t11.count,t11.checked,t11.checked_layers,t11.applied,t11.failed,t11.rejected,
        (unsigned)t11.foreign,t11.totals[0],t11.totals[1],t11.totals[2],t11.totals[3],t11.totals[4],t11.totals[5],
        (unsigned long long)t11.copied,(unsigned long long)t11.reused,
        (unsigned long long)t11_us(t11.prep_ticks),(unsigned long long)t11_us(t11.upload_ticks),
        (unsigned long long)t11_us(t11.wait_ticks),(unsigned long long)t11_us(t11.read_ticks),
        (unsigned long long)t11_us(t11.commit_ticks),(unsigned long long)t11_us(t11.cpu_ticks),
        t11.misses[0],t11.misses[1],t11.misses[2],t11.misses[3],t11.misses[4],t11.misses[5],t11.misses[6],t11.misses[7]);
    b04_sw_evidence(msg);
    if (!held) atomic_store(&t11_lease,0u);
}
static struct {
    unsigned kind[6], s_nz, flags5, var_other, words_ovf, nb_ne_wb;
} t15_rej_det;
static void b04_t15_rej_report(void)
{
    if (!atomic_load_explicit(&b04_t15_mode, memory_order_relaxed)) return;
    char msg[320];
    snprintf(msg, sizeof(msg),
             "T15_REJ rej=%u skip=g:%u,a:%u,m:%u,s:%u,sm:%u,f:%u,sub:%u,d:%u "
             "kind=c2:%u,a2:%u,f:%u,421:%u,d2:%u,422:%u det=S:%u,f5:%u,var:%u,w:%u,nb:%u",
             t11.rejected,
             t11.misses[0], t11.misses[1], t11.misses[2], t11.misses[3],
             t11.misses[4], t11.misses[5], t11.misses[6], t11.misses[7],
             t15_rej_det.kind[0], t15_rej_det.kind[1], t15_rej_det.kind[2],
             t15_rej_det.kind[3], t15_rej_det.kind[4], t15_rej_det.kind[5],
             t15_rej_det.s_nz, t15_rej_det.flags5, t15_rej_det.var_other,
             t15_rej_det.words_ovf, t15_rej_det.nb_ne_wb);
    b04_sw_evidence(msg);
}
static void t11_reject(unsigned why)
{
    t15_in_blit_capture=0;
    if (!t11.active) return;
    uint32_t va=t11.draw.va;
    if (t11.draw.kind<6u) ++t15_rej_det.kind[t11.draw.kind];
    t11.active=0;
    t11.compare=0;
    t11.misses[why]++;
    ++t11.rejected;
    b04_t11_cancel();
    if (atomic_load_explicit(&b04_t15_mode,memory_order_acquire)==T15_RESIDENT && va) {
        b04_t15_sync_to_cpu(va,T15_SYNC_DRAW_FALLBACK);
    }
    if (t11.rejected==1 || (!b04_t14_live && !atomic_load_explicit(&b04_t15_mode,memory_order_relaxed) && !(t11.rejected&255u))) b04_t11_report();
    atomic_store(&t11_lease,0);
}
static void t11_abort_owner(void)
{
    if (t11_ours()) t11_reject(7);
}

static bool t11_disjoint(const void *p,uint32_t bytes)
{
    uintptr_t src=(uintptr_t)p,dst=(uintptr_t)t11.draw.canvas;
    if (!src || !bytes) return false;
    return src<=dst ? dst-src>=bytes : src-dst>=T11_FRAME_BYTES;
}
static bool t11_meta(uint32_t va,uint32_t bytes)
{
    if (!va || !bytes || va>UINT32_MAX-(bytes-1u) || b04_blit_src_avail(va)<bytes) return false;
    return t11_disjoint(b04_mem8_ptr(va),bytes);
}

static void t11_begin(const B04BlitHead *h,unsigned kind)
{
    unsigned t15m=atomic_load_explicit(&b04_t15_mode,memory_order_acquire);
    if (!b04_t11_mode && !t15m) return;
    unsigned frame=b04_frame_counter, zero=0;
    if (kind>=6) return;
    if (!t15m) {
        if (frame<b04_t11_from || frame>b04_t11_until) return;
        if (!(b04_t11_mask&(1u<<kind))) return;
    }
    if (!t11.owner) atomic_compare_exchange_strong(&t11.owner,&zero,t11_tid());
    bool other=atomic_load(&t11.owner)!=t11_tid();
    if (other && (t15m || !t14_borrowable(kind))) {
        if (t15m==T15_RESIDENT) {
            uint32_t fva=b04_read32(h->A+0x14u);
            if (fva) b04_t15_sync_to_cpu(fva,T15_SYNC_FOREIGN);
        } else if (t14_cpu() && (b04_t14_options&8192u)) ++t14_loans.denied;
        ++t11.foreign;
        return;
    }
    if (t11_ours()) { t11_reject(7); return; }
    zero=0;
    if (!atomic_compare_exchange_strong(&t11_lease,&zero,t11_tid()+1u)) {
        ++t14_loans.contended;
        ++t11.foreign;
        return;
    }
    if (!t15m && (t11.failed || (!b04_t14_live && t11.count>=b04_t11_limit))) {
        atomic_store(&t11_lease,0u);
        return;
    }
    if (other) ++t14_loans.claims;
    t11.active=1;
    t11.compare=0;
    t11.frame=frame;
    t11.begin_foreign=t11.foreign;
    t11.begin_tick=armGetSystemTick();
    if (t15m) t15_in_blit_capture=1;
    if (b04_mem_bookkeeping || b04_pc_diag_active || m10.enabled || t07_mode!=T07_OFF ||
        h->trace>0 || h->mode || h->maxh<0 || h->rowE>GH || h->rowE<=(uint32_t)h->maxh) {
        t11_reject(7);return;
    }
    if (!t15m && t14_cpu() && !t14_bands_open()) {
        t11.failed=1; t11_reject(6); return;
    }
    if (!t15m && !t11.result && b04_t11_mode!=T11_BANDS) t11.result=malloc(T11_FRAME_BYTES);
    if (!t15m && b04_t11_mode==T11_APPLY && !t11.snapshot) t11.snapshot=malloc(T11_FRAME_BYTES);
    if (!t15m && ((!t11.result && b04_t11_mode!=T11_BANDS) || (b04_t11_mode==T11_APPLY && !t11.snapshot))) {
        t11.failed=1;t11_reject(6);return;
    }
    T11Draw *d=&t11.draw;
    memset(d,0,sizeof(*d));
    d->frame=frame; d->kind=kind;
    t11.prebound=!t15m && t14_cpu() && (b04_t14_options&1u);
    t11.table=NULL;
    if (t11.prebound) {
        t11.table=t08_heap_span(h->tbl,4u,&t11.table_n);
        t11.table_va=h->tbl;
    }
    d->va=b04_read32(h->A+0x14u);
    if (!d->va || d->va>UINT32_MAX-T11_FRAME_BYTES ||
        h->rowbase!=d->va+((uint32_t)h->maxh<<12) ||
        !b04_blit_span(d->va,T11_FRAME_BYTES,&d->canvas)) {
        t11_reject(0);return;
    }
    if (!t11_meta(h->T,0x51f4u+h->rowE*4u) ||
        (h->descBbase && !t11_meta(h->descBbase,h->rowE*20u))) {t11_reject(1);return;}
}

static T11Row *t11_geometry(unsigned y,unsigned xs,unsigned n,uint8_t *dst)
{
    if (y>=GH || !n || (xs&3u) || xs>=GW*4u || n>GW-xs/4u ||
        dst!=t11.draw.canvas+y*GW*4u+xs || t11.draw.rows[y].cmd.mode) {
        t11_reject(0);return NULL;
    }
    T11Row *p=&t11.draw.rows[y];
    p->cmd.x=xs/4u; p->cmd.count=n;
    t11.draw.pixels+=n; ++t11.draw.touched;
    return p;
}
static void t11_source(T11Row *p,const uint8_t *linear,const uint8_t *validated,
                       uint32_t tbl,uint32_t page,uint32_t second,
                       uint32_t P,uint32_t Q,uint32_t R,bool filtered)
{
    unsigned n=p->cmd.count;
    uint32_t index=(Q>>16)*4u;
    if (t11.table && !filtered && t11.table_va==tbl && index<=t11.table_n-4u) {
        if (!t11_disjoint(t11.table+index,4u)) {t11_reject(1);return;}
    } else if (tbl>UINT32_MAX-index || !t11_meta(tbl+index,filtered?8u:4u)) {
        t11_reject(1);return;
    }
    if (linear) {
        if (filtered || !t11_disjoint(linear,n*4u)) {t11_reject(1);return;}
        p->a=linear; p->n=n; p->cmd.step=65536u; return;
    }
    int64_t end=(int64_t)P+(int64_t)(int32_t)R*(n-1u);
    if (end<0 || end>UINT32_MAX) {t11_reject(3);return;}
    uint32_t a=P>>16,b=(uint32_t)end>>16;
    uint32_t lo=a<b?a:b,hi=a>b?a:b;
    uint32_t words=hi-lo+1u+(filtered?1u:0u);
    /* The original walker bound sbase only after validating every
     * address through the high sampled endpoint in one live allocation.
     * Reuse that proof for CPU-only PAGE descriptors, never for 422. */
    if (t11.prebound && !filtered && validated && words<=T11_STRIDE && page &&
        page<=UINT32_MAX-hi*4u-3u) {
        if (!t11_disjoint(validated+lo*4u,words*4u)) {t11_reject(1);return;}
        p->a=validated+lo*4u; p->n=words;
        p->cmd.phase=P-(lo<<16); p->cmd.step=R;
        return;
    }
    if (words>T11_STRIDE || !page || page>UINT32_MAX-lo*4u ||
        !t11_meta(page+lo*4u,words*4u)) {
        if (words>T11_STRIDE) ++t15_rej_det.words_ovf;
        t11_reject(3);return;
    }
    p->n=words; p->a=b04_mem8_ptr(page+lo*4u);
    p->cmd.phase=P-(lo<<16); p->cmd.step=R;
    if (filtered) {
        if (!second || second>UINT32_MAX-lo*4u || !t11_meta(second+lo*4u,words*4u)) {
            t11_reject(3);return;
        }
        p->b=b04_mem8_ptr(second+lo*4u);
        p->cmd.factor=(Q>>8)&255u;
    }
}
static void t11_cf(unsigned kind,const B04BlitHead *h,const B04BlitRow *r,
                   uint32_t y,uint32_t xs,uint32_t xe)
{
    if (!t11_ours() || !t11.active) return;
    if (((xe|xs)&3u) || xe<=xs) {t11_reject(0);return;}
    T11Row *p=t11_geometry(y,xs,(xe-xs)/4u,r->dst);
    if (!p) return;
    p->cmd.factor=r->F;
    if (t14_cpu()) {
        t14_save_cf(r,y);
        if (!t11.active) return;
    }
    if (r->variant==B04_BV_SOLID && kind==B04_BLIT_A2) {
        if (!t11_meta(h->tbl,4u) || !t11_meta(b04_read32(h->tbl),8u)) {t11_reject(1);return;}
        p->cmd.mode=ADD_SOLID; p->cmd.base=r->color; p->cmd.aux=r->color2;
        return;
    }
    if (r->variant==B04_BV_SOLID &&
        atomic_load_explicit(&b04_t15_mode,memory_order_relaxed) &&
        atomic_load_explicit(&b04_t15_fx_mode,memory_order_relaxed)) {
        if (!t11_meta(h->tbl,4u) || !t11_meta(b04_read32(h->tbl),8u)) {t11_reject(1);return;}
        if (kind==B04_BLIT_F) {
            p->cmd.mode=T15_FX_FADE_PAIR; p->cmd.base=r->color; p->cmd.aux=r->color2;
            return;
        }
        if (kind==B04_BLIT_C2) {
            p->cmd.mode=T15_FX_CURVE_COLOR; p->cmd.base=r->color; p->cmd.aux=0u;
            return;
        }
    }
    if (r->S || h->flags==5u || (r->variant!=B04_BV_LINEAR && r->variant!=B04_BV_PAGE)) {
        if (r->S) ++t15_rej_det.s_nz;
        else if (h->flags==5u) ++t15_rej_det.flags5;
        else ++t15_rej_det.var_other;
        t11_reject(2);return;
    }
    p->cmd.mode=(kind==B04_BLIT_A2 ? ADD : kind==B04_BLIT_C2 ? CURVE : LERP) |
                (r->pa?USE_ALPHA:0u);
    t11_source(p,r->src,r->sbase,r->tbl,r->page,0,r->P,r->Q,r->R,false);
}

static bool t11_before(void)
{
    unsigned t15m=atomic_load_explicit(&b04_t15_mode,memory_order_acquire);
    if (!t11_ours() || !t11.active) { t15_in_blit_capture=0; return false; }
    T11Draw *d=&t11.draw;
    if (t15m) {
        if (d->touched == 0u) {
            /* Completely clipped 0-row draw is a no-op; never force a CPU readback. */
            t11.active=0;
            atomic_store(&t11_lease,0);
            if (t15m==T15_RESIDENT) { t15_in_blit_capture=0; return true; }
            return false;
        }
        if (d->pixels<b04_t15_min_pixels) {t11_reject(4);return false;}
        if (t11.foreign!=t11.begin_foreign) {t11_reject(5);return false;}
        t11.prep_ticks+=armGetSystemTick()-t11.begin_tick;
        if (!b04_t15_enqueue(d)) {t11_reject(6);return false;}
        ++t11.count; ++t11.totals[d->kind];
        t11.active=0;
        atomic_store(&t11_lease,0);
        if (t15m==T15_RESIDENT) {
            t15_in_blit_capture=0;
            return true;
        }
        /* T15_VERIFY: keep t15_in_blit_capture=1 across the CPU reference walk
         * so CPU's own reference draw does not invalidate the GPU canvas. */
        return false;
    }
    t15_in_blit_capture=0;
    if (d->pixels<65536u) {t11_reject(4);return false;}
    if (t11.foreign!=t11.begin_foreign) {t11_reject(5);return false;}
    t11.prep_ticks+=armGetSystemTick()-t11.begin_tick;
    if (t14_cpu()) {
        /* The issuer owns the game's render mutex through the call.
         * Reconfirm the manual event and park before touching any pixels. */
        if (t11.owner!=t11_tid() && !t14_borrowable(d->kind)) {t11_reject(5);return false;}
        bool taken=t14_bands_execute();
        if (taken) atomic_store(&t11_lease,0);
        return taken;
    }
    if (b04_t11_mode==T11_APPLY) memcpy(t11.snapshot,d->canvas,T11_FRAME_BYTES);
    memset(&t11.cost,0,sizeof(t11.cost));
    if (!b04_t11_submit(d,t11.result,&t11.cost)) {t11_reject(6);return false;}
    ++t11.count; ++t11.totals[d->kind];
    t11.copied+=t11.cost.upload_bytes;
    t11.reused+=t11.cost.reused_bytes;
    t11.upload_ticks+=t11.cost.upload_ticks;
    t11.wait_ticks+=t11.cost.wait_ticks;
    t11.read_ticks+=t11.cost.read_ticks;
    if (b04_t11_mode!=T11_APPLY) {
        t11.compare=1;
        t11.ref_tick=armGetSystemTick();
        t14_queue_stage(t11.ref_tick);
        return false;
    }
    /* No deferred application or multi-layer CPU elision. Do not expose the
     * private buffer on an invalid target, fence failure or observed race. */
    uint64_t begin=armGetSystemTick();
    if (t11.cost.layers!=1u || t11.foreign!=t11.begin_foreign ||
        memcmp(d->canvas,t11.snapshot,T11_FRAME_BYTES)) {
        t11_reject(5);return false;
    }
    for (unsigned y=0;y<GH;y++) {
        const GpuRow *r=&d->rows[y].cmd;
        if (r->mode) {
            size_t pos=y*GW+r->x;
            memcpy(d->canvas+pos*4u,t11.result+pos,r->count*4u);
        }
    }
    t11.commit_ticks+=armGetSystemTick()-begin;
    ++t11.applied;
    t11.active=0;
    if (t11.count<=2u || !(t11.count&63u) || t11.count==b04_t11_limit) b04_t11_report();
    atomic_store(&t11_lease,0);
    return true;
}

static void t11_after(void)
{
    t15_in_blit_capture=0;
    if (!t11_ours() || !t11.active || !t11.compare) return;
    uint64_t duration=armGetSystemTick()-t11.ref_tick;
    t11.cpu_ticks+=duration;
    if (b04_t11_mode==T11_QUEUE) t14_group.ref+=duration;
    T11Draw *d=&t11.draw;
    if (t11.foreign!=t11.begin_foreign) {t11_reject(5);return;}
    if (t11.cost.layers==0u) {
        uint64_t tick=armGetSystemTick();
        b04_t11_expect(d->canvas);
        t14_group.expect+=armGetSystemTick()-tick;
    } else {
        ++t11.checked;
        t11.checked_layers+=t11.cost.layers;
        if (!memcmp(d->canvas,t11.result,T11_FRAME_BYTES)) t14_queue_match();
        else {
            unsigned i=0;
            const uint8_t *gpu=(const uint8_t *)t11.result;
            while (i<T11_FRAME_BYTES && gpu[i]==d->canvas[i]) i++;
            t11.failed=1;
            if (i<T11_FRAME_BYTES) {
                char msg[192];
                snprintf(msg,sizeof(msg),"T11_DIFF frame=%u op=%u layers=%u byte=%u cpu=%u gpu=%u",
                         d->frame,d->kind,t11.cost.layers,i,(unsigned)d->canvas[i],(unsigned)gpu[i]);
                b04_sw_evidence(msg);
            }
        }
    }
    t11.active=t11.compare=0;
    if (t11.failed || t11.count<=2u || !(t11.count&31u) || t11.count==b04_t11_limit)
        b04_t11_report();
    atomic_store(&t11_lease,0);
}
