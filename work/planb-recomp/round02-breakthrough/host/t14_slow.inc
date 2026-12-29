/* T14: locate long indirect guest calls under UPDATE/OBJECT without
 * touching storage on the render path. One publishing guest thread per
 * slot, release/acquire publication, one monitor. Never subtract a wait
 * from an unrelated thread or sum a parent and its nested call. */
#define T14_CALL_CAP 96u
typedef struct {
    uint32_t site, target, frame, depth, parent;
    uint64_t elapsed;
} T14Call;
typedef struct {
    volatile uint64_t published;
    uint64_t reported;
    T14Call slow[T14_CALL_CAP];
} T14Trace;
static T14Trace t14_calls[B04_LIVE_MAX];

static uint64_t t14_icall_begin(unsigned tid, uint32_t site)
{
    if (tid>=B04_LIVE_MAX) return 0;
    T08Thread *th=&t08_times[tid];
    if (!th->depth || th->depth>T08_DEPTH) return 0;
    unsigned parent=th->stack[th->depth-1u].id;
    if (parent!=T08_S_OBJECT && parent!=T08_S_UPDATE &&
        parent!=T08_S_SETUP && parent!=T08_S_RENDER &&
        (site<0x415DA0u || site>=0x4161BAu)) return 0;
    return b04_p2_now_us();
}

#include "t14_update.inc"
static void t14_icall_end(unsigned tid, uint32_t frame, uint32_t site, uint32_t target, uint64_t t)
{
    uint64_t elapsed=b04_p2_now_us()-t;
    t14_hot_add(tid,site,target,elapsed);
    /* Routine 1-4 ms blends filled the bounded trace before a long
     * transition. Keep the 12 ms tail across all scenes. */
    if (elapsed<12000u || tid>=B04_LIVE_MAX) return;
    T14Trace *q=&t14_calls[tid];
    uint64_t n=t08_add(&q->published,0);
    if (n>=T14_CALL_CAP) return;
    T14Call *r=&q->slow[n];
    T08Thread *th=&t08_times[tid];
    r->frame=frame; r->site=site; r->target=target; r->elapsed=elapsed;
    r->depth=th->depth;
    r->parent=th->depth && th->depth<=T08_DEPTH ? th->stack[th->depth-1u].id : T08_COUNT;
#ifdef _MSC_VER
    InterlockedExchange64((volatile LONG64*)&q->published,(LONG64)(n+1u));
#else
    __atomic_store_n(&q->published,n+1u,__ATOMIC_RELEASE);
#endif
}

static void t14_slow_report(void)
{
    t14_hot_report();
    static const char *const names[]={
#define T14_NAME(id,fn) #id,
        T08_SCOPES(T14_NAME)
#undef T14_NAME
        "unwound"
    };
    for (unsigned i=0;i<B04_LIVE_MAX;++i) {
        T14Trace *q=&t14_calls[i];
#ifdef _MSC_VER
        uint64_t n=t08_add(&q->published,0);
#else
        uint64_t n=__atomic_load_n(&q->published,__ATOMIC_ACQUIRE);
#endif
        uint64_t first=t08_add(&q->reported,0);
        if (n<=first) continue;
#ifdef _MSC_VER
        if ((uint64_t)InterlockedCompareExchange64((volatile LONG64*)&q->reported,n,first)!=first) continue;
#else
        if (!__atomic_compare_exchange_n(&q->reported,&first,n,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) continue;
#endif
        for (uint64_t j=first;j<n;++j) {
            const T14Call *r=&q->slow[j];
            char line[192];
            snprintf(line,sizeof(line),"T14_SLOW tid=%u frame=%u site=%08x target=%08x parent=%s depth=%u us=%llu sample=%u cap=%u",
                    i,r->frame,r->site,r->target,names[r->parent],r->depth,
                    (unsigned long long)r->elapsed,(unsigned)(j+1u),T14_CALL_CAP);
            t08_emit(line);
        }
    }
}
