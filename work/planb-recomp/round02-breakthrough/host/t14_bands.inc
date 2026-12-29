/* T14 experimental intra-call rasterization. Geometry and source ranges
 * have already been checked by t11_geometry / t11_source. Each descriptor
 * refers to one disjoint destination row; only the original pointer-only
 * kernels are admitted. No guest dispatch, heap lookup, allocation, file
 * access, or TLS guest state on either helper. The issuing thread owns
 * each borrowed view until both jobs complete, before any guest return.
 * No state is reused to skip a later draw or a layer boundary.
 */
typedef struct {
    Thread native;
    UEvent wake,complete;
    atomic_uint state;
    unsigned first,end,core,observed;
    unsigned jobs,stolen;
    atomic_uint asleep,joining;
    unsigned no_signal,spin_join,withheld;
    uint64_t posted,started,ended;
} T14Worker;
enum { T14_IDLE, T14_POSTED, T14_RUNNING, T14_DONE, T14_STOPPED };
typedef struct {
    B04BlitRow cf[GH];
    B04B52Row b52[GH];
    T14Worker helper[2];
    unsigned count;
    uint8_t *out;
    uint64_t ticks, volume, d2_pixels[2];
    unsigned calls,verified;
    unsigned hit[6];
} T14Bands;
static T14Bands *bands;
#include "t14_map.inc"
#include "t14_d2.inc"
#include "t14_full.inc"
#include "t14_shuffle.inc"
#include "t14_twice.inc"
#include "t14_mix.inc"
static void t14_bands_run(unsigned first,unsigned end)
{
    unsigned k=t11.draw.kind,paired=0u,solid=0u,mixed=0u;
    for (unsigned y=first;y<end;++y) {
        const GpuRow *op=&t11.draw.rows[y].cmd;
        if (!op->mode) continue;
        uint8_t *dst=bands->out+(y*GW+op->x)*4u;
        if (t14_shuffle.valid) {
            t14_shuffle_row(k,dst,y);
        } else if ((b04_t14_options&512u) && y+1u<end && t14_pair_rows(k,y,dst)) {
            paired+=op->count;
            ++y;
        } else if (k<3u) {
            B04BlitRow r=bands->cf[y];
            r.dst=dst;
            if (((k==B04_BLIT_A2 && (b04_t14_options&2048u)) ||
                 (k==B04_BLIT_C2 && (b04_t14_options&4096u))) &&
                t14_mix_row(k,&r,op->count)) {
                mixed+=op->count;
            } else if (t14_map.valid) {
                t14_run_map(k,&r);
            } else if (k==B04_BLIT_A2) {
                if ((b04_t14_options&1024u) && r.variant==B04_BV_SOLID &&
                    !r.pa && !(r.n&63u) && r.n==op->count*4u) {
                    t14_solid_row(&r,dst);
                    solid+=op->count;
                } else t07_reference(&r);
            } else if (k==B04_BLIT_C2) {
                if (r.variant==B04_BV_LINEAR) b04_blit_c2_linear_neon(&r);
                else b04_blit_c2_page_neon(&r);
            } else {
                if (r.variant==B04_BV_LINEAR) b04_blit_f_linear_neon(&r);
                else b04_blit_f_flat_neon(&r);
            }
        } else {
            B04B52Row r=bands->b52[y];
            r.dst=dst;
            if (r.kind==B04_B52_DRAW421) {
                switch(r.variant) {
                case B04_B52_V_LIN_A: b04_b52_lin_a_421(&r); break;
                case B04_B52_V_LIN: b04_b52_lin_421(&r); break;
                case B04_B52_V_PAGE_A: b04_b52_pair_421_samp(&r,0); break;
                default: b04_b52_copy8_421(&r,0); break;
                }
            } else if (t14_d2_quad_ok(&r,op->count)) {
                t14_d2_row(&r);
            } else {
                switch(r.variant) {
                case B04_B52_V_LIN_A: b04_b52_lin_a_d2(&r); break;
                case B04_B52_V_LIN: b04_b52_lin_d2(&r); break;
                case B04_B52_V_PAGE_A: b04_b52_pair_d2a_samp(&r,0); break;
                default: b04_b52_pair_d2c_samp(&r,0); break;
                }
            }
        }
    }
    if (mixed && k<2u) atomic_fetch_add_explicit(&t14_mix_pixels[k],mixed,memory_order_relaxed);
    if (paired) atomic_fetch_add_explicit(&t14_paired[k],paired,memory_order_relaxed);
    if (solid) atomic_fetch_add_explicit(&t14_solid_pixels,solid,memory_order_relaxed);
}

#include "t14_team.inc"
#include "t14_schedule.inc"
#include "t14_layers.inc"

static void t14_bands_main(void *arg)
{
    T14Worker *w=(T14Worker*)arg;
    unsigned hot=0;
    for (;;) {
        unsigned expected=T14_POSTED;
        if (atomic_compare_exchange_strong_explicit(&w->state,&expected,T14_RUNNING,
                                                    memory_order_acquire,memory_order_relaxed)) {
            if (b04_t08_flags&T08_MEASURE) w->started=armGetSystemTick();
            w->observed=(unsigned)svcGetCurrentProcessorNumber();
            t14_dispatch_rows(1u+(unsigned)(w-bands->helper),w->first,w->end);
            ++w->jobs;
            if (b04_t08_flags&T08_MEASURE) w->ended=armGetSystemTick();
            t14_finish_signal(w);
            hot=1;
        } else {
            if (expected==T14_STOPPED) return;
            t14_sleep_helper(w,hot);
            hot=0;
        }
    }
}

static void t14_bands_report(void)
{
    if (!bands) return;
    char line[448];
    T14Worker *a=&bands->helper[0],*b=&bands->helper[1];
    snprintf(line,sizeof(line),"T14_TILE workers=%u calls=%u verify=%u pixels=%llu kernel_us=%llu "
        "jobs1=%u jobs2=%u steals1=%u steals2=%u core1=%u core2=%u "
        "c2=%u a2=%u f=%u fade=%u d2=%u sprite=%u",
        bands->count,bands->calls,bands->verified,(unsigned long long)bands->volume,
        (unsigned long long)t11_us(bands->ticks),a->jobs,b->jobs,a->stolen,b->stolen,
        a->observed,b->observed,bands->hit[0],bands->hit[1],bands->hit[2],
        bands->hit[3],bands->hit[4],bands->hit[5]);
    b04_sw_evidence(line);
    if (b04_t14_options) {
        t14_team_report();
        t14_schedule_report();
        if (b04_t14_options&196608u) {
            snprintf(line,sizeof(line),"T14_SPLIT choice=%u skipped1=%u skipped2=%u",
                     (b04_t14_options>>16u)&3u,a->withheld,b->withheld);
            b04_sw_evidence(line);
        }
        if (b04_t14_options&6144u) {
            snprintf(line,sizeof(line),"T14_MIX c2_px=%llu a2_px=%llu",
                     (unsigned long long)atomic_load(&t14_mix_pixels[B04_BLIT_C2]),
                     (unsigned long long)atomic_load(&t14_mix_pixels[B04_BLIT_A2]));
            b04_sw_evidence(line);
        }
        if (b04_t14_options&1536u) t14_pair_report();
        if (b04_t14_options&32u) t14_shuffle_report();
        if (b04_t14_options&(16u|64u)) t14_full_report();
        if (b04_t14_options&8u) {
            snprintf(line,sizeof(line),"T14_QUAD linear_px=%llu page_px=%llu",
                     (unsigned long long)bands->d2_pixels[0],(unsigned long long)bands->d2_pixels[1]);
            b04_sw_evidence(line);
        }
        T14Map *m=&t14_map;
        snprintf(line,sizeof(line),"T14_MAP options=%u rows=%llu eligible=%llu linear_px=%llu "
                 "constant=%llu within1024=%llu within4096=%llu within8192=%llu within16384=%llu other=%llu",
                 b04_t14_options,(unsigned long long)m->used_rows,(unsigned long long)m->eligible_rows,
                 (unsigned long long)m->linear_pixels,(unsigned long long)m->groups[0],
                 (unsigned long long)m->groups[1],(unsigned long long)m->groups[2],
                 (unsigned long long)m->groups[3],(unsigned long long)m->groups[4],
                 (unsigned long long)m->groups[5]);
        b04_sw_evidence(line);
    }
}

/* Only run on the owner, between jobs or after the guest has stopped. */
static void t14_bands_close(void)
{
    if (!bands) return;
    for (unsigned i=0;i<bands->count;++i) {
        T14Worker *w=&bands->helper[i];
        atomic_store_explicit(&w->state,T14_STOPPED,memory_order_release);
        ueventSignal(&w->wake);
        threadWaitForExit(&w->native);
        threadClose(&w->native);
    }
    free(bands); bands=NULL;
}

static bool t14_bands_open(void)
{
    if (bands) return true;
    bands=calloc(1,sizeof(*bands));
    if (!bands) return false;
    if ((b04_t14_options&8u) && b04_t11_mode==T11_BANDS_VERIFY && !t14_d2_vectors()) {
        t14_bands_close();
        return false;
    }
    if ((b04_t14_options&6144u) && b04_t11_mode==T11_BANDS_VERIFY && !t14_mix_vectors()) {
        t14_bands_close();
        return false;
    }
    unsigned tile_choice=(b04_t14_options>>7)&3u;
    t14_team.chunk=tile_choice==1u?24u:tile_choice==2u?48u:tile_choice==3u?12u:0u;
    atomic_init(&t14_team.next,0u);
    /* 19.2 MHz: 20, 60, or 120 us maximum, independent of game time. */
    unsigned poll=(b04_t14_options>>14u)&3u;
    t14_poll_ticks=poll==1u?384u:poll==2u?1152u:poll==3u?2304u:0u;
    unsigned wanted=b04_t14_helpers;
    for (unsigned i=0;i<wanted && i<2u;++i) {
        T14Worker *w=&bands->helper[bands->count];
        w->core=(b04_t14_options&4u)?2u-i:i+1u;
        atomic_init(&w->state,T14_IDLE);
        atomic_init(&w->asleep,0u);
        atomic_init(&w->joining,0u);
        ueventCreate(&w->wake,true);
        ueventCreate(&w->complete,true);
        /* Lower priority than presenter and audout. Never re-pin guests.
         * Admission failure is not an excuse to spawn an unpinned worker. */
        if (R_FAILED(threadCreate(&w->native,t14_bands_main,w,NULL,65536u,0x36,(int)w->core))) break;
        if (R_FAILED(threadStart(&w->native))) { threadClose(&w->native); break; }
        ++bands->count;
    }
    if (bands->count!=wanted) { t14_bands_close(); return false; }
    return true;
}

static void t14_save_cf(const B04BlitRow *r,unsigned y)
{
    if (!t11.active) return;
    if (r->variant==B04_BV_PAGE && !r->sbase) {t11_reject(3);return;}
    bands->cf[y]=*r;
}
static void t14_save_b52(const B04B52Row *r,unsigned y)
{
    if (!t11.active) return;
    if (r->kind==B04_B52_DRAW422 ||
        ((r->variant==B04_B52_V_PAGE || r->variant==B04_B52_V_PAGE_A) && !r->sbase)) {
        t11_reject(2);return;
    }
    bands->b52[y]=*r;
}

/* The CPU presenter and helper 0 normally share Core 1. In particular the
 * F pass can be returned almost entirely to the issuer. Compare a two-way
 * split for F and/or C2 with a mild weight increase for Core 2 on the
 * expensive alpha layers. No dependency on the current scene or frame.
 * Only the contiguous boundaries change. Every non-empty band joins. */
static unsigned t14_band_target(const T11Draw *d,unsigned i,unsigned n)
{
    unsigned mode=(b04_t14_options>>16u)&3u;
    if (!mode || n!=2u || (b04_t14_options&4u) || t14_team.chunk)
        return d->pixels*(i+1u)/(n+1u);
    if (d->kind==B04_BLIT_F || (d->kind==B04_BLIT_C2 && mode==2u))
        return i?d->pixels/2u:0u;
    if (mode!=3u && (d->kind==B04_BLIT_A2 || d->kind==4u))
        return d->pixels*(i?69u:31u)/100u;
    return d->pixels*(i+1u)/(n+1u);
}

static bool t14_bands_execute(void)
{
    T11Draw *d=&t11.draw;
    bool check=b04_t11_mode==T11_BANDS_VERIFY;
    if (!bands || d->kind>=5u || d->touched<8u) {t11_reject(2);return false;}
    unsigned n=bands->count, first=0, total=0;
    if (check) memcpy(t11.result,d->canvas,T11_FRAME_BYTES);
    bands->out=check ? (uint8_t*)t11.result : d->canvas;
    uint64_t t=armGetSystemTick();
    t14_shuffle.valid=0;
    if (b04_t14_options&32u) {
        unsigned reason=t14_permute(d);
        ++t14_shuffle.skip[reason];
    }
    if (!t14_shuffle.valid) t14_prepare_map();
    else t14_map.valid=0;
    if (t14_team.chunk) atomic_store_explicit(&t14_team.next,0u,memory_order_relaxed);
    for (unsigned i=0;i<n;++i) {
        T14Worker *w=&bands->helper[i];
        w->first=first;
        unsigned target=t14_band_target(d,i,n);
        if (!t14_team.chunk)
            while (first<GH && total<target) total+=d->rows[first++].cmd.count;
        w->end=first;
        if (b04_t08_flags&T08_MEASURE) {
            w->started=0; w->ended=0; w->posted=armGetSystemTick();
        }
        if (!t14_team.chunk && w->first==w->end) {
            ++w->withheld;
            continue;
        }
        t14_wake_worker(w);
    }
    uint64_t issued=(b04_t08_flags&T08_MEASURE)?armGetSystemTick():0;
    t14_dispatch_rows(0u,first,GH);
    uint64_t local=(b04_t08_flags&T08_MEASURE)?armGetSystemTick():0;
    for (unsigned i=0;i<n;++i) {
        T14Worker *w=&bands->helper[i];
        if (!t14_team.chunk && w->first==w->end) continue;
        unsigned expected=T14_POSTED;
        /* The issuer can reclaim only a job which has not started. A
         * running job retains the loan until its final release-store. */
        if (atomic_compare_exchange_strong(&w->state,&expected,T14_IDLE)) {
            /* In dynamic mode the issuer reached the end of the shared
             * range before join. No unclaimed fixed band remains. */
            if (!t14_team.chunk) t14_bands_run(w->first,w->end);
            ++w->stolen;
        } else {
            t14_wait_worker(w);
            atomic_store(&w->state,T14_IDLE);
        }
    }
    bands->out=NULL;
    uint64_t finish=armGetSystemTick();
    bands->ticks+=finish-t;
    if (t11.owner!=t11_tid()) {
        ++t14_loans.issued;
        ++t14_loans.by[d->kind];
        t14_loans.ticks+=finish-t;
        if (check) ++t14_loans.verified;
        else ++t14_loans.applied;
    }
    if (b04_t08_flags&T08_MEASURE) {
        t14_cost_schedule(d->kind,t,issued,local,finish);
        t14_layer_sample(d,t,finish);
    }
    bands->volume+=d->pixels;
    ++bands->calls; ++bands->hit[d->kind];
    if ((b04_t14_options&8u) && d->kind==4u) {
        for (unsigned y=0;y<GH;++y) {
            const GpuRow *op=&d->rows[y].cmd;
            const B04B52Row *r=&bands->b52[y];
            if (op->mode && t14_d2_quad_ok(r,op->count))
                bands->d2_pixels[r->variant==B04_B52_V_PAGE_A]+=op->count;
        }
    }
    ++t11.count; ++t11.totals[d->kind];
    if (check) {
        ++bands->verified;
        t11.cost.layers=1;
        t11.compare=1;
        t11.ref_tick=armGetSystemTick();
        return false;
    }
    /* Keep per-row accounting comparable to the original execution walk. */
    for (unsigned y=0;y<GH;++y) {
        const GpuRow *r=&d->rows[y].cmd;
        if (!r->mode) continue;
        if (d->kind<3u) ++b04_blit_variant[d->kind][bands->cf[y].variant];
        else {
            unsigned k=d->kind-3u;
            ++b04_b52_var[k][bands->b52[y].variant];
            ++b04_b52_rows[k];
            b04_b52_wbytes[k]+=r->count*4u;
        }
    }
    ++t11.applied;
    t11.active=0;
    if (t11.count<=2u || (!b04_t14_live && (!(t11.count&127u) || t11.count==b04_t11_limit)) ||
        (b04_t14_live && atomic_load_explicit(&t14_snapshot_requested,memory_order_acquire) &&
         atomic_exchange_explicit(&t14_snapshot_requested,false,memory_order_relaxed)))
        b04_t11_report();
    return true;
}
