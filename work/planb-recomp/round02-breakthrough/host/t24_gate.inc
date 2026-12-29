/* T24. Optional, bounded trace. Capture both sides of the actual event
 * mutation while serialized under the object lock. No I/O or allocation
 * there. Counters belong to the issuing guest thread, never the monitor. */
#ifdef __SWITCH__
enum { T24_CAP=2048, T24_FIND=0, T24_ALLOC, T24_FREE, T24_REBUILD, T24_N };
typedef struct { uint64_t ticks[T24_N]; uint32_t calls[T24_N]; } T24Totals;
typedef struct {
    uint64_t tick, cpu;
    unsigned tid, pc, set;
    T24Totals totals;
} T24Event;
static T24Totals t24_totals[B04_LIVE_MAX];
static T24Event *t24_events;
static unsigned t24_count;
static void t24_init(void)
{
    if (b04_p2_marker("sdmc:/muramasa/b04-t24-trace.txt",NULL)) {
        T24Event *buf=calloc(T24_CAP,sizeof(*buf));
        if (buf) t24_waits=calloc(T24_WAIT_CAP,sizeof(*t24_waits));
        if (!buf || !t24_waits) b04_sw_evidence("T24 allocation_failed");
        __atomic_store_n(&t24_events,buf,__ATOMIC_RELEASE);
    }
}
static inline uint64_t t24_begin(void)
{
    return t24_events && (unsigned)b04_thread_id<B04_LIVE_MAX ? armGetSystemTick() : 0;
}
static inline void t24_end(unsigned k,uint64_t start)
{
    if (!start || (unsigned)b04_thread_id>=B04_LIVE_MAX) return;
    T24Totals *t=t24_totals+b04_thread_id;
    t->ticks[k]+=armGetSystemTick()-start;
    ++t->calls[k];
}
static void t24_edge(int set,uint32_t token)
{
    if (!t24_events || !token) return;
    unsigned n=__atomic_load_n(&t24_count,__ATOMIC_RELAXED);
    if (n>=T24_CAP) return;
    T24Event *r=t24_events+n;
    r->tick=armGetSystemTick();
    r->tid=(unsigned)b04_thread_id;
    r->pc=(unsigned)g_insn_pc;
    r->set=set;
    if (r->tid<B04_LIVE_MAX) r->totals=t24_totals[r->tid];
    b04_t04r_thread_tick(&r->cpu);
    __atomic_store_n(&t24_count,n+1u,__ATOMIC_RELEASE);
}

/* Only the Switch monitor calls this. Do not append to an old run. */
void b04_t24_flush(void)
{
    static FILE *out;
    static unsigned sent;
    static int failed;
    if (failed || !__atomic_load_n(&t24_events,__ATOMIC_ACQUIRE)) return;
    t24_flush_waits();
    if (!out) {
        out=fopen("sdmc:/muramasa/b04-t24.csv","wx");
        if (!out) { failed=1; b04_sw_evidence("T24 open_failed"); return; }
        fprintf(out,"i,tick,tid,pc,set,cpu,find_n,find,alloc_n,alloc,free_n,free,rebuild_n,rebuild\n");
    }
    unsigned n=__atomic_load_n(&t24_count,__ATOMIC_ACQUIRE);
    if (n==sent) return;
    while (sent<n) {
        const T24Event *r=t24_events+sent;
        fprintf(out,"%u,%llu,%u,%u,%u,%llu",sent,(unsigned long long)r->tick,
                r->tid,r->pc,r->set,(unsigned long long)r->cpu);
        for (unsigned j=0;j<T24_N;++j)
            fprintf(out,",%u,%llu",r->totals.calls[j],(unsigned long long)r->totals.ticks[j]);
        fputc('\n',out);
        ++sent;
    }
    if (fflush(out) || ferror(out) || n==T24_CAP) {
        b04_sw_evidence("T24 write_failed_or_full");
        fclose(out); failed=1;
    }
}
#else
#define t24_init() ((void)0)
#define t24_edge(s,t) ((void)0)
#define t24_begin() 0ull
#define t24_end(k,t) ((void)(t))
#endif
