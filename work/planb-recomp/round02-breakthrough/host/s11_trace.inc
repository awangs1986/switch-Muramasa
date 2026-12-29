/* Stage 11. Bounded, no file access from GPU/guest during measurement.
 * Each guest sequence has its own cells. A failed direct attempt is NOT
 * terminal. A terminal publish failure is recorded only by the upload path.
 * Fields are individual atomic snapshots. Exclude the in-flight tail in QA. */
#include "s11_api.h"
enum { S11_GLYPH,S11_GBAL,S11_NPA,S11_IMAGE,S11_ZERO,S11_PHASES };
#ifdef __SWITCH__
enum { S11_CAP=8192, S11_GATE_CAP=256 };
typedef struct {uint64_t v[S11_N];} S11Receipt;
static S11Receipt *s11_receipts;
static uint32_t s11_overflow,s11_reused;
typedef struct {
    uint64_t start,end,cpu0,cpu;
    uint64_t ticks[S11_PHASES];
    uint32_t calls[S11_PHASES],cpu_ok;
    T24Totals heap;
    uint64_t bytes;
} S11Gate;
static S11Gate s11_gates[S11_GATE_CAP];
static S11Gate *s11_active; /* guest tid 3 is the sole owner */
static volatile uint32_t s11_done;
#include "s16_sites.inc"
static void s11_trace_init(void)
{
    if(!t26_read_on_option("sdmc:/muramasa/b04-s11-trace.txt",NULL))return;
    s16_init();
    S11Receipt *p=calloc(S11_CAP,sizeof(*p));
    __atomic_store_n(&s11_receipts,p,__ATOMIC_RELEASE);
}
void b04_s11_stamp(unsigned seq,unsigned field,uint64_t value)
{
    S11Receipt *p=__atomic_load_n(&s11_receipts,__ATOMIC_ACQUIRE);
    if(!p || !seq || field>=S11_N)return;
    if(seq>=S11_CAP){__atomic_add_fetch(&s11_overflow,1,__ATOMIC_RELAXED);return;}
    uint64_t *cell=p[seq].v+field;
    if(field==S11_PUBLISH && __atomic_exchange_n(cell,value,__ATOMIC_RELEASE))
        __atomic_add_fetch(&s11_reused,1,__ATOMIC_RELAXED);
    else if(field!=S11_PUBLISH)__atomic_store_n(cell,value,__ATOMIC_RELEASE);
}
static void s11_edge(unsigned tid,int set,uint64_t tick)
{
    if(tid!=3u || !__atomic_load_n(&s11_receipts,__ATOMIC_ACQUIRE))return;
    uint32_t n=b04_t26_ld32(&s11_done);
    if(n>=S11_GATE_CAP)return;
    if(!set){
        /* A gate can be opened by a different guest worker. S11 records
         * only guest 3 pairs and reuses n on the next reset. Never attach
         * an abandoned interval to the new pair's exclusive totals. */
        if(s16_groups && s11_active){
            memset(s16_groups+n,0,sizeof(*s16_groups));
            b04_p2_atomic_add(&s16_restarts,1u);
        }
        s11_active=&s11_gates[n];
        memset(s11_active,0,sizeof(*s11_active));
        s11_active->start=tick;
        s11_active->cpu_ok=b04_t04r_thread_tick(&s11_active->cpu0);
        s11_active->heap=t24_totals[tid];
    }else if(s11_active){
        S11Gate *g=s11_active;
        s11_active=NULL;
        g->end=tick;
        uint64_t now;
        if(g->cpu_ok && b04_t04r_thread_tick(&now) && now>=g->cpu0)
            g->cpu=now-g->cpu0;
        else g->cpu_ok=0;
        for(unsigned j=0;j<T24_N;j++){
            g->heap.calls[j]=t24_totals[tid].calls[j]-g->heap.calls[j];
            g->heap.ticks[j]=t24_totals[tid].ticks[j]-g->heap.ticks[j];
        }
        b04_t26_st32(&s11_done,n+1u);
    }
}
static inline uint64_t s11_begin(void)
{
    return b04_thread_id==3 && s11_active ? armGetSystemTick() : 0;
}
static inline void s11_stop(unsigned kind,uint64_t t)
{
    if(!t || b04_thread_id!=3 || !s11_active || t<s11_active->start)return;
    s11_active->ticks[kind]+=armGetSystemTick()-t;
    ++s11_active->calls[kind];
}
static void s11_dump(void)
{
    S11Receipt *p=__atomic_load_n(&s11_receipts,__ATOMIC_ACQUIRE);
    if(!p)return;
    FILE *f=fopen("sdmc:/muramasa/b04-s11-frames.bin","wbx");
    if(!f)return;
    uint32_t saved=0;
    /* A sequence-indexed snapshot in little-endian u64 words. */
    uint64_t row[S11_N+1];
    for(unsigned i=1;i<S11_CAP;i++){
        if(!__atomic_load_n(&p[i].v[S11_PUBLISH],__ATOMIC_ACQUIRE))continue;
        row[0]=i;
        for(unsigned k=0;k<S11_N;k++)
            row[k+1]=__atomic_load_n(&p[i].v[k],__ATOMIC_ACQUIRE);
        if(fwrite(row,sizeof(row),1,f)!=1)break;
        saved++;
    }
    int ok=!ferror(f);
    if(fclose(f))ok=0;
    f=fopen("sdmc:/muramasa/b04-s11-gates.csv","wx");
    if(!f)return;
    fprintf(f,"start,end,cpu_ok,cpu,alloc_n,alloc,free_n,free,glyph_n,glyph,gbal_n,gbal,npa_n,npa,image_n,image,zero_n,zero,zero_bytes\n");
    uint32_t n=b04_t26_ld32(&s11_done);
    s16_dump(n);
    for(unsigned i=0;i<n;i++){
        const S11Gate *g=s11_gates+i;
        fprintf(f,"%llu,%llu,%u,%llu",(unsigned long long)g->start,(unsigned long long)g->end,
                g->cpu_ok,(unsigned long long)g->cpu);
        for(unsigned j=T24_ALLOC;j<=T24_FREE;j++)
            fprintf(f,",%u,%llu",g->heap.calls[j],(unsigned long long)g->heap.ticks[j]);
        for(unsigned j=0;j<S11_PHASES;j++)
            fprintf(f,",%u,%llu",g->calls[j],(unsigned long long)g->ticks[j]);
        fprintf(f,",%llu\n",(unsigned long long)g->bytes);
    }
    if(ferror(f))ok=0;
    if(fclose(f))ok=0;
    char msg[176];
    snprintf(msg,sizeof msg,"S11_TRACE frames=%u gates=%u overflow=%u reused=%u ok=%u",
        saved,n,__atomic_load_n(&s11_overflow,__ATOMIC_RELAXED),
        __atomic_load_n(&s11_reused,__ATOMIC_RELAXED),(unsigned)(ok && n<S11_GATE_CAP));
    b04_sw_evidence(msg);
}
#else
#define s11_trace_init() ((void)0)
#define s16_observe(a,b) ((void)0)
typedef unsigned S16Span;
#define s16_begin() 0u
#define s16_end(a,b,c) ((void)(a))
#define s23_begin() s16_begin()
#define s23_end(a,b,c) s16_end(a,b,c)
#define s11_edge(t,s,i) ((void)0)
#define s11_begin() 0ull
#define s11_stop(k,t) ((void)(t))
#define s11_dump() ((void)0)
#define b04_s11_stamp(s,k,v) ((void)0)
#endif
