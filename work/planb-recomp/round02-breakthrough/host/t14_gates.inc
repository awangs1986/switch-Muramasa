/* T14 trace of the actual event contract. Sample only the calling
 * thread at each reset and set. Counters include partial active scopes
 * at the boundary: at each depth subtract both completed children and
 * the single active child. Cross-thread / superseded resets are invalid.
 * These intervals are elapsed times, not thread CPU tick counts. */
enum { T14_GATE_CAP=48, T14_GATE_FIELDS=16 };
enum { T14_GAP_TOP=6 };
/* Intervals between direct-call entries on the same guest. These are
 * landmarks, never self times. The last interval can include a return to
 * the caller, another indirect function, a wait or descheduling. */
typedef struct { uint32_t previous,next,caller,top; uint64_t us; } T14Gap;
static const unsigned t14_gate_ids[T14_GATE_FIELDS]={
    T08_S_WSO,T08_S_WMO,T08_S_SLEEP,T08_S_WAIT,
    T08_S_LOOKUP,T08_S_REC,T08_S_EXPR,T08_S_VALUE,
    T08_S_EXEC,T08_S_CMD,T08_S_TOKEN,T08_S_EVAL,
    T08_S_PATH,T08_S_TREE,T08_S_RENDER,T08_S_FILL
};
typedef struct {
    uint64_t tick,us;
    unsigned reset,gate,pc,frame,end,endpc;
    uint32_t part[T14_GATE_FIELDS],self[T08_COUNT];
    unsigned ok;
    uint64_t prev_tick;
    unsigned prev,caller,marks;
    T14Gap gap[T14_GAP_TOP];
} T14GateRow;
typedef struct {
    T14GateRow rows[T14_GATE_CAP];
    uint64_t start[T08_COUNT];
    volatile uint64_t published;
    unsigned n,pending,drained;
} T14GateTrace;
static T14GateTrace *t14_gates;
#ifdef B04_T14_COST
#include "t14_cost.inc"
#endif
static void t14_call_mark(unsigned t,uint32_t callee,uint32_t caller)
{
    if (!t14_gates || (t!=3u && t!=5u)) return;
    T14GateTrace *g=&t14_gates[t];
    if (!g->pending || g->n>=T14_GATE_CAP) return;
    T14GateRow *r=&g->rows[g->n];
    if (r->gate<18u || r->gate>31u) return;
    uint64_t tick=b04_p2_now_us();
    if (tick>r->prev_tick && tick-r->prev_tick>=300u) {
        uint64_t dt=tick-r->prev_tick;
        unsigned i=0;
        while (i<T14_GAP_TOP && dt<=r->gap[i].us) ++i;
        if (i<T14_GAP_TOP) {
            for (unsigned j=T14_GAP_TOP-1u;j>i;--j) r->gap[j]=r->gap[j-1u];
            T08Thread *th=&t08_times[t];
            unsigned top=th->depth && th->depth<=T08_DEPTH ? th->stack[th->depth-1u].id : T08_COUNT;
            r->gap[i]=(T14Gap){r->prev,callee,r->caller,top,dt};
        }
    }
    ++r->marks;
    r->prev_tick=tick; r->prev=callee;
    r->caller=caller;
}
static void t14_gate_init(void)
{
    if (b04_t08_flags&T08_MEASURE)
        t14_gates=calloc(B04_LIVE_MAX,sizeof(*t14_gates));
#ifdef B04_T14_COST
    if (t14_gates) t14_costs=calloc(2,sizeof(*t14_costs));
    t08_emit(t14_costs?"T14_ACCOUNT instrumented=1 enabled=1":"T14_ACCOUNT instrumented=1 enabled=0");
#endif
}
static int t14_snapshot(unsigned tid,uint64_t now,uint64_t *out)
{
    T08Thread *t=&t08_times[tid];
    if (t->depth>T08_DEPTH || t08_add(&t->lost,0)) return 0;
    for (unsigned i=0;i<T08_COUNT;++i) out[i]=t08_add(&t->sum[i].self,0);
    uint64_t active=0;
    for (unsigned i=t->depth;i;--i) {
        T08Scope *s=&t->stack[i-1];
        if (s->id>=T08_COUNT || s->start>now) return 0;
        uint64_t elapsed=now-s->start;
        if (elapsed<s->children || elapsed-s->children<active) return 0;
        out[s->id]+=elapsed-s->children-active;
        active=elapsed;
    }
    return 1;
}
static void t14_gate_mark(int set,unsigned pc)
{
    unsigned t=(unsigned)b04_thread_id;
    if (!t14_gates || t>=B04_LIVE_MAX) return;
    T14GateTrace *g=&t14_gates[t];
    if (g->n>=T14_GATE_CAP) return;
    T14GateRow *r=&g->rows[g->n];
    uint64_t now=b04_p2_now_us();
    if (!set) {
        /* Repeated resets supersede the pending diagnostic sample. */
        memset(r,0,sizeof(*r));
        r->prev_tick=now;
        r->tick=now; r->reset=b04_diag_gate_resets; r->gate=b04_diag_gate_sets;
        r->frame=b04_frame_counter; r->pc=pc;
        r->ok=t14_snapshot(t,now,g->start);
        g->pending=1;
#ifdef B04_T14_COST
        t14_cost_reset(t,g->n,r->gate);
#endif
        return;
    }
    if (!g->pending) return;
#ifdef B04_T14_COST
    t14_cost_finish(t);
#endif
    t14_call_mark(t,0,0);
    g->pending=0;
    r->end=b04_frame_counter; r->endpc=pc; r->us=now-r->tick;
    uint64_t snap[T08_COUNT];
    if (r->reset!=b04_diag_gate_resets || r->gate+1u!=b04_diag_gate_sets ||
        now<r->tick || !t14_snapshot(t,now,snap)) r->ok=0;
    if (r->ok) {
        uint64_t total=0;
        for (unsigned k=0;k<T08_COUNT;++k) {
            if (snap[k]<g->start[k] || snap[k]-g->start[k]>UINT32_MAX) {
                r->ok=0;
                break;
            }
            r->self[k]=(uint32_t)(snap[k]-g->start[k]);
            total+=r->self[k];
        }
        for (unsigned i=0;i<T14_GATE_FIELDS;++i) r->part[i]=r->self[t14_gate_ids[i]];
        if (total>r->us) r->ok=0;
    }
    ++g->n;
#ifdef _MSC_VER
    InterlockedExchange64((volatile LONG64*)&g->published,g->n);
#else
    __atomic_store_n(&g->published,g->n,__ATOMIC_RELEASE);
#endif
}
static void t14_gate_report(void)
{
    if (!t14_gates) return;
    for (unsigned t=0;t<B04_LIVE_MAX;++t) {
        T14GateTrace *g=&t14_gates[t];
#ifdef _MSC_VER
        unsigned end=(unsigned)t08_add(&g->published,0);
#else
        unsigned end=(unsigned)__atomic_load_n(&g->published,__ATOMIC_ACQUIRE);
#endif
        while (g->drained<end) {
            const T14GateRow *r=&g->rows[g->drained++];
            const uint32_t *u=r->part;
            char line[520];
            snprintf(line,sizeof(line),"T14_GATE tid=%u gate=%u reset=%u from=%u to=%u "
                "pc=%08x endpc=%08x begin_us=%llu span_us=%llu ok=%u "
                "wso=%u wmo=%u sleep=%u wait=%u lookup=%u rec=%u expr=%u value=%u "
                "exec=%u cmd=%u token=%u eval=%u path=%u tree=%u render=%u fill=%u",
                t,r->gate,r->reset,r->frame,r->end,r->pc,r->endpc,
                (unsigned long long)r->tick,(unsigned long long)r->us,r->ok,
                u[0],u[1],u[2],u[3],u[4],u[5],u[6],u[7],
                u[8],u[9],u[10],u[11],u[12],u[13],u[14],u[15]);
            t08_emit(line);
            /* Even with a superseded reset, same-thread intervals are
             * useful leads. Do not attribute them to a paired gate. */
            if (r->marks) {
                for (unsigned i=0;i<T14_GAP_TOP && r->gap[i].us;++i) {
                    const T14Gap *k=&r->gap[i];
                    snprintf(line,sizeof(line),"T14_TRACE tid=%u gate=%u reset=%u rank=%u paired=%u "
                             "previous=%08x caller=%08x next=%08x scope_at_end=%u gap_us=%llu",
                             t,r->gate,r->reset,i+1u,r->ok,k->previous,k->caller,k->next,k->top,
                             (unsigned long long)k->us);
                    t08_emit(line);
                }
            }
#ifdef B04_T14_COST
            t14_cost_report(t,g->drained-1u,r->gate,r->reset,r->ok);
#endif
            if (!r->ok) continue;
            const uint32_t *a=r->self;
            if (r->marks) {
                snprintf(line,sizeof(line),"T14_BLEND tid=%u gate=%u reset=%u marks=%u "
                         "a2=%u c2=%u f=%u d2=%u fade=%u sprite=%u namehash=%u namecmp=%u locale_wrap=%u strstr=%u",
                         t,r->gate,r->reset,r->marks,a[T08_S_A2],a[T08_S_C2],a[T08_S_F],a[T08_S_D2],
                         a[T08_S_FADE],a[T08_S_SPRITE],a[T08_S_NAMEHASH],a[T08_S_NAMECMP],
                         a[T08_S_STRES],a[T08_S_STRSTR]);
                t08_emit(line);

            }
            uint64_t measured=0;
            for (unsigned i=0;i<T08_COUNT;++i) measured+=a[i];
            snprintf(line,sizeof(line),"T14_EXTRA tid=%u gate=%u reset=%u other=%llu "
                 "move=%u image=%u names=%u scan=%u strings=%u thumb=%u lock=%u unlock=%u "
                 "object=%u timer=%u present2=%u blend=%llu geom=%llu actions=%llu",
                 t,r->gate,r->reset,(unsigned long long)(r->us-measured),
                 a[T08_S_MOVE],a[T08_S_M16IMG],a[T08_S_NAMEHASH]+a[T08_S_NAMECMP],
                 a[T08_S_FILESCAN],a[T08_S_STRES]+a[T08_S_STRSTR],a[T08_S_THUMB],
                 a[T08_S_SLOCK],a[T08_S_SUNLOCK],a[T08_S_PRESENT]+a[T08_S_OBJECT],
                 a[T08_S_TIMER],a[T08_S_PRESENT2],
                 (unsigned long long)a[T08_S_A2]+a[T08_S_C2]+a[T08_S_D2]+a[T08_S_F]+a[T08_S_FADE]+a[T08_S_SPRITE],
                 (unsigned long long)a[T08_S_MAT]+a[T08_S_MCOPY]+a[T08_S_EDGE]+a[T08_S_SETUP]+a[T08_S_BOUNDS]+a[T08_S_RECT]+a[T08_S_UPDCLIP],
                 (unsigned long long)a[T08_S_ACT]+a[T08_S_FX]+a[T08_S_ANIM]+a[T08_S_UPDATE]+a[T08_S_UPA]+a[T08_S_UPB]);
            t08_emit(line);
        }
    }
}
