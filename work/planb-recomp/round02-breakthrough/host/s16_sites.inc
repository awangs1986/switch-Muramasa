/* Stage 16. Optional attribution only. No kernel handle is borrowed from
 * another thread. All file access is after the measured route. */
enum { S16_SLOTS=512,S16_TIDS=10,S16_BINS=14000 };
typedef struct {
    uint32_t site,target,n,reserved;
    uint64_t inclusive,self;
} S16Entry;
typedef struct {
    uint64_t covered;
    uint32_t lost,invalid;
    S16Entry slot[S16_SLOTS];
} S16Group;
typedef struct {uint64_t begin,covered,gate;} S16Span;
typedef struct {uint64_t tick,cpu;uint32_t pc,kind;} S16Sample;
typedef struct {
    uint64_t next_us;
    volatile uint32_t done;
    S16Sample row[S16_BINS];
} S16Stream;
static S16Group *s16_groups;
static S16Stream *s16_cpu;
/* GPU queue sync is serialized by the existing T15 lock. An unfinished
 * entry is excluded with release/acquire. The thread-local PC is the
 * calling site's last recorded block, not a GPU execution address. */
enum { S16_GPU_CAP=4096 };
typedef struct {
    uint64_t start,locked,flushed,end;
    uint32_t tid,pc,reason,layers,ok,pad;
} S16Gpu;
static S16Gpu *s16_gpu;
uint32_t b04_s16_gpu_active;
static volatile uint32_t s16_syncs,s16_restarts;
void b04_s16_gpu(uint64_t a,uint64_t b,uint64_t c,uint64_t d,
                 unsigned why,unsigned layers,unsigned ok)
{
    if(!s16_gpu)return;
    uint32_t n=b04_t26_ld32(&s16_syncs);
    if(n>=S16_GPU_CAP)return;
    S16Gpu *r=s16_gpu+n;
    r->start=a;r->locked=b;r->flushed=c;r->end=d;
    r->tid=(uint32_t)b04_thread_id;r->pc=g_insn_pc;r->reason=why;
    r->layers=layers;r->ok=ok;
    b04_t26_st32(&s16_syncs,n+1u);
}

#include "s17_worker.inc"

static void s16_init(void)
{
    if(!t26_read_on_option("sdmc:/muramasa/b04-s16-trace.txt",NULL))return;
    s16_gpu=calloc(S16_GPU_CAP,sizeof(S16Gpu));
    if(s16_gpu)__atomic_store_n(&b04_s16_gpu_active,1,__ATOMIC_RELEASE);
    s16_groups=calloc(S11_GATE_CAP,sizeof(S16Group));
    s16_cpu=calloc(S16_TIDS,sizeof(S16Stream));
    s17_wake=calloc(S17_WS,sizeof(S17Wake));
    s23_init();
}

/* Wait entry is a sampling opportunity, never a claim of idle time.
 * Recycled ids are rejected offline when the CPU counter drops. */
static inline void s16_observe(uint64_t us,unsigned kind)
{
    unsigned tid=(unsigned)b04_thread_id;
    if(!s16_cpu || !us || tid>=S16_TIDS)return;
    S16Stream *stream=s16_cpu+tid;
    if(us<stream->next_us)return;
    stream->next_us=us+10000u;
    unsigned i=b04_t26_ld32(&stream->done);
    if(i>=S16_BINS)return;
    S16Sample *p=stream->row+i;
    p->tick=armGetSystemTick();
    if(!b04_t04r_thread_tick(&p->cpu))return;
    p->pc=g_insn_pc;p->kind=kind;
    b04_t26_st32(&stream->done,i+1u);
}

/* Meter only guest 3 while the measured gate is closed. Each returning
 * call adds elapsed minus all nested self times to covered. Skip calls
 * crossing an edge. No stack pointers retained across guest unwinds. */
static inline S16Span s16_begin(void)
{
    S16Span z={0};
    if(!s16_groups || b04_thread_id!=3 || !s11_active)return z;
    S16Group *g=s16_groups+(s11_active-s11_gates);
    z.covered=g->covered;
    z.gate=s11_active->start;
    z.begin=armGetSystemTick();
    return z;
}

static inline void s16_end(S16Span span,uint32_t site,uint32_t target)
{
    if(!span.begin || b04_thread_id!=3 || !s11_active || s11_active->start!=span.gate)return;
    uint64_t dt=armGetSystemTick()-span.begin;
    S16Group *g=s16_groups+(s11_active-s11_gates);
    uint64_t nested=g->covered-span.covered;
    if(nested>dt){g->invalid++;return;}
    uint64_t self=dt-nested;
    g->covered+=self;
    unsigned h=((site*2654435761u)^(target*2246822519u))>>23;
    for(unsigned i=0;i<S16_SLOTS;i++){
        S16Entry *p=&g->slot[(i+h)&(S16_SLOTS-1u)];
        if(!p->n || (site==p->site && target==p->target)){
            p->site=site;p->target=target;p->n++;
            p->inclusive+=dt;p->self+=self;
            return;
        }
    }
    g->lost++;
}

/* Only the five script phases take this path. In particular there is
 * no per-instruction trace, new CPU query or change to wait semantics. */
static inline S16Span s23_begin(void)
{
    if(!s23_rows || b04_thread_id!=4)return s16_begin();
    S16Span z={0};
    if(!s23_epoch || s23_epoch>=S17_WS)return z;
    z.gate=s23_epoch;
    z.covered=s23_covered;
    ++s23_depth;
    z.begin=armGetSystemTick();
    return z;
}
static inline void s23_end(S16Span z,uint32_t site,uint32_t target)
{
    if(!s23_rows || b04_thread_id!=4){s16_end(z,site,target);return;}
    if(!z.begin)return;
    uint64_t dt=armGetSystemTick()-z.begin;
    if(!s23_depth || z.gate!=s23_epoch || s23_covered<z.covered ||
       s23_covered-z.covered>dt){s23_cur.invalid=1;return;}
    --s23_depth;
    unsigned kind;
    if(site==0x21u && target==0x414690u)kind=S23_BAL;
    else if(site==0x21u && target==0x472e50u)kind=S23_SCAN;
    else if(site==0x21u && target==0x438820u)kind=S23_FAST;
    else if(site==0x22u && target==0x438820u)kind=S23_FALLBACK;
    else if(site==0x21u && target==0x462600u)kind=S23_FIND;
    else {s23_cur.invalid=1;return;}
    uint64_t own=dt-(s23_covered-z.covered);
    s23_covered+=own;
    s23_cur.ticks[kind]+=own;
    s23_cur.calls[kind]++;
}

static void s16_dump(unsigned n)
{
    if(!s16_groups || !s16_cpu)return;
    s17_w_dump();
    int ok=1;
    unsigned lost=0,invalid=0,full=0;
    FILE *f=fopen("sdmc:/muramasa/b04-s16-sites.bin","wbx");
    if(!f)return;
    for(unsigned i=0;i<n;i++){
        const S16Group *g=s16_groups+i;
        lost+=g->lost;
        invalid+=g->invalid;
        for(unsigned j=0;j<S16_SLOTS;j++){
            S16Entry item=g->slot[j];
            if(!item.n)continue;
            item.reserved=i;
            if(fwrite(&item,sizeof item,1,f)!=1)ok=0;
        }
    }
    if(fclose(f))ok=0;
    f=fopen("sdmc:/muramasa/b04-s16-threads.bin","wbx");
    if(!f)return;
    for(unsigned tid=0;tid<S16_TIDS;tid++){
        const S16Stream *s=s16_cpu+tid;
        uint32_t count=__atomic_load_n(&s->done,__ATOMIC_ACQUIRE);
        if(count==S16_BINS)full++;
        if(fwrite(&count,4,1,f)!=1 || fwrite(s->row,sizeof(S16Sample),count,f)!=count)ok=0;
    }
    if(fclose(f))ok=0;
    uint32_t gpu=b04_t26_ld32(&s16_syncs);
    f=fopen("sdmc:/muramasa/b04-s16-gpu.bin","wbx");
    if(!f)return;
    if(!s16_gpu || gpu==S16_GPU_CAP || fwrite(s16_gpu,sizeof(S16Gpu),gpu,f)!=gpu)ok=0;
    if(fclose(f))ok=0;
    char msg[148];
    snprintf(msg,sizeof msg,"S16_SITES n=%u lost=%u invalid=%u threads=%u gpu=%u full=%u restarted=%u ok=%u",
        n,lost,invalid,(unsigned)S16_TIDS,gpu,full,(unsigned)b04_t26_ld32(&s16_restarts),(unsigned)ok);
    b04_sw_evidence(msg);
}
