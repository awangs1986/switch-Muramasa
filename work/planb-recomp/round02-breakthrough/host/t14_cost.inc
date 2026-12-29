/* T14 optional diagnostic build. A reset opens an interval for the
 * initiating script thread only. Charge each elapsed tick to the innermost
 * direct/indirect call that is wholly or partially inside this interval.
 * Code entered before reset stays in the unattributed bucket. Closing
 * the event cuts active calls at that instant. A token issued in an old
 * interval can never pop a new interval, including after another reset.
 * No allocation, synchronization or file access at dispatch time.
 *
 * Times include scheduler stalls, instrumentation and unwrapped native
 * children. They are exclusive elapsed times, never per-function CPU time. */
enum { T14_COST_SLOTS=4096, T14_COST_DEPTH=192, T14_COST_KEEP=12 };
typedef struct {
    uint32_t target,kind,calls,caller;
    uint64_t ticks;
} T14Cost;
typedef struct {
    T14Cost best[T14_COST_KEEP];
    uint32_t n,frames,nested,errors,available,targets;
    uint64_t start,cpu,total,root,remainder;
} T14Summary;
typedef struct {
    T14Cost table[T14_COST_SLOTS];
    T14Cost *stack[T14_COST_DEPTH];
    T14Summary result[T14_GATE_CAP];
    unsigned active,epoch,depth;
    uint64_t last;
    T14Summary *out;
} T14CostTrace;
static T14CostTrace *t14_costs;

static T14CostTrace *t14_cost_thread(unsigned tid)
{
    if (!t14_costs || (tid!=3u && tid!=5u)) return NULL;
    return t14_costs+(tid==5u);
}
static uint64_t t14_cost_tick(void)
{
#ifdef __SWITCH__
    return armGetSystemTick();
#else
    return b04_p2_now_us();
#endif
}
static uint64_t t14_cost_us(uint64_t value)
{
#ifdef __SWITCH__
    return value/96u*5u+(value%96u)*5u/96u;
#else
    return value;
#endif
}
static void t14_cost_charge(T14CostTrace *s,uint64_t now)
{
    T14Summary *r=s->out;
    if (now<s->last) {++r->errors; return;}
    uint64_t dt=now-s->last;
    if (s->depth) s->stack[s->depth-1u]->ticks+=dt;
    else r->root+=dt;
    s->last=now;
}
static void t14_cost_reset(unsigned tid,unsigned index,unsigned gate)
{
    T14CostTrace *s=t14_cost_thread(tid);
    if (!s || index>=T14_GATE_CAP) return;
    s->active=s->depth=0u;
    if (gate<1u || gate>35u) return;
    if (s->epoch>=0x00ffffffu) return;
    ++s->epoch;
    memset(s->table,0,sizeof(s->table));
    T14Summary *r=&s->result[index];
    memset(r,0,sizeof(*r));
    s->out=r;
    r->available=b04_t04r_thread_tick(&r->cpu);
    r->start=s->last=t14_cost_tick();
    s->active=1u;
}
unsigned b04_t14_cost_enter(unsigned tid,uint32_t target,uint32_t caller,unsigned kind)
{
    T14CostTrace *s=t14_cost_thread(tid);
    if (!s || !s->active) return 0;
    T14Summary *r=s->out;
    if (s->depth>=T14_COST_DEPTH || r->errors) {++r->errors;return 0;}
    uint64_t tick=t14_cost_tick();
    unsigned key=(target^(target>>8)^(kind<<6))*2654435761u;
    for (unsigned i=0;i<T14_COST_SLOTS;++i) {
        T14Cost *p=&s->table[(key+i)&(T14_COST_SLOTS-1u)];
        if (!p->kind) {
            p->target=target;p->kind=kind;p->caller=caller;
            ++r->targets;
        } else if (p->target!=target || p->kind!=kind) continue;
        else if (p->caller!=caller) p->caller=0;
        t14_cost_charge(s,tick);
        ++p->calls;
        ++r->frames;
        s->stack[s->depth++]=p;
        return (s->epoch<<8u)|s->depth;
    }
    ++r->errors;return 0;
}
void b04_t14_cost_leave(unsigned tid,unsigned token)
{
    T14CostTrace *s=t14_cost_thread(tid);
    if (!token || !s || !s->active || (token>>8u)!=s->epoch) return;
    if (!s->depth || (token&255u)!=s->depth) {++s->out->errors;return;}
    t14_cost_charge(s,t14_cost_tick());
    --s->depth;
}
static void t14_cost_finish(unsigned tid)
{
    T14CostTrace *s=t14_cost_thread(tid);
    if (!s || !s->active) return;
    uint64_t end=t14_cost_tick(),cpu=0;
    s->active=0;
    T14Summary *r=s->out;
    t14_cost_charge(s,end);
    if (!r->available || !b04_t04r_thread_tick(&cpu) || cpu<r->cpu) {
        r->available=0; r->cpu=0;
    } else r->cpu=cpu-r->cpu;
    r->nested=s->depth;
    if (end<r->start) ++r->errors;
    else r->total=end-r->start;
    uint64_t sum=r->root;
    for (unsigned i=0;i<T14_COST_SLOTS;++i) {
        const T14Cost *p=&s->table[i];
        if (!p->kind) continue;
        sum+=p->ticks;
        unsigned j=0;
        while (j<r->n && p->ticks<=r->best[j].ticks) ++j;
        if (j==T14_COST_KEEP) continue;
        if (r->n<T14_COST_KEEP) ++r->n;
        for (unsigned k=r->n-1u;k>j;--k) r->best[k]=r->best[k-1u];
        r->best[j]=*p;
    }
    if (sum!=r->total) ++r->errors;
    else {
        r->remainder=r->total-r->root;
        for (unsigned i=0;i<r->n;++i) r->remainder-=r->best[i].ticks;
    }
}
static void t14_cost_report(unsigned tid,unsigned index,unsigned gate,unsigned reset,unsigned ok)
{
    T14CostTrace *s=t14_cost_thread(tid);
    if (!s || index>=T14_GATE_CAP) return;
    const T14Summary *r=&s->result[index];
    if (!r->start) return;
    char line[364];
#define T14_US(v) ((unsigned long long)t14_cost_us(v))
    snprintf(line,sizeof(line),"T14_COST tid=%u gate=%u reset=%u paired=%u captures=%u targets=%u "
             "active=%u kept=%u errors=%u total_us=%llu outside_us=%llu rest_us=%llu cpu_available=%u cpu_us=%llu",
             tid,gate,reset,ok,r->frames,r->targets,r->nested,r->n,r->errors,T14_US(r->total),
             T14_US(r->root),T14_US(r->remainder),r->available,T14_US(r->cpu));
    t08_emit(line);
    for (unsigned i=0;i<r->n;++i) {
        const T14Cost *p=&r->best[i];
        snprintf(line,sizeof(line),"T14_COST_ITEM tid=%u gate=%u reset=%u rank=%u kind=%u "
                 "target=%08x caller=%08x calls=%u self_us=%llu",
                 tid,gate,reset,i+1u,p->kind,p->target,p->caller,p->calls,T14_US(p->ticks));
        t08_emit(line);
    }
#undef T14_US
}
