/* Stage 27. Thread 4 only, under the explicit build + route flags.
 * Row i describes work between WAIT i-1 and WAIT i, plus the actual
 * handle scan of WAIT i. S17 publishes only after that wait returns.
 * No token, serial, path, script data, or game memory is exported.
 * Durations include the cost of tracing. Never used for a speed claim. */
enum { S27_CAP=16384, S27_STACK=32, S27_N=10 };
typedef struct {
    uint64_t wall[S27_N],cpu[S27_N],own_wall[S27_N],own_cpu[S27_N];
    uint32_t count[S27_N];
    uint32_t sets,changed,valid,manual,scans,same,sig,first;
    uint32_t resets,res_changed,failed,abnormal,timeouts,depth_max;
} S27Row;
typedef char S27Layout[(sizeof(S27Row)==416u)?1:-1];
typedef struct {
    uint64_t tick,cpu,child_tick,child_cpu;
    unsigned slot,epoch;
} S27Call;
static S27Row *s27_rows;
static S27Call s27_stack[S27_STACK];
static unsigned s27_depth;
static uint32_t s27_token,s27_serial;
static S27Row *s27_here(void)
{
    if(!s27_rows || b04_thread_id!=4 || !s23_epoch || s23_epoch>=S27_CAP)return NULL;
    return s27_rows+s23_epoch;
}
/* While the single-consumer S23 work epoch closes at WMO entry,
 * this separate row index remains valid through handle selection.
 * Event mutations run on all threads under the original object lock.
 * Handle/serial and generation are used for identity, never addresses. */
typedef struct {
    uint32_t serial,version,writer,site,edge_writer,edge_site,reset_writer,reset_site;
} S27Event;
typedef struct {
    uint32_t generation,observed,manual,ready,first,same_event,same_version;
    uint32_t writer,site,edge_writer,edge_site,reset_writer,reset_site;
    uint32_t other_zero,overflow,reserved;
    struct {uint32_t pc,calls;} sites[16];
} S27Origin;
typedef char S27SourceLayout[(sizeof(S27Origin)==192u)?1:-1];
static S27Origin *s27_origins;
static S27Event *s27_events;
static unsigned s27_scan;
static uint32_t s27_prev_token,s27_prev_serial,s27_prev_version,s27_prev_gen;

static S27Event *s27_history(uint32_t token,const B04GuestHandle *h)
{
    uint32_t idx=token-B04_GUEST_HANDLE_BASE-1u;
    if(idx>=B04_MAX_GUEST_HANDLES || !h || !s27_events || !h->serial ||
       h!=guest_handles+idx || h->kind!=B04_HANDLE_EVENT)return NULL;
    S27Event *e=s27_events+idx;
    if(e->serial!=h->serial){
        memset(e,0,sizeof *e);
        e->serial=h->serial;
    }
    return e;
}
static void s27_open_scan(unsigned i)
{
    s27_scan=0;
    if(!s27_rows || i>=S27_CAP)return;
    s27_origins[i].generation=t26_thread_gen[4];
    s27_scan=i;
}
static void s27_other(uint32_t pc,uint32_t ms)
{
    if(!s27_here())return;
    S27Origin *v=s27_origins+s23_epoch;
    v->other_zero+=!ms;
    for(unsigned i=0;i<16;i++){
        if(!v->sites[i].calls || v->sites[i].pc==pc){
            v->sites[i].pc=pc;
            v->sites[i].calls++;
            return;
        }
    }
    v->overflow++;
}
static void s27_init(void)
{
    if(s23_rows && t26_read_on_option("sdmc:/muramasa/b04-s27-trace.txt",NULL)){
        s27_origins=calloc(S27_CAP,sizeof *s27_origins);
        s27_events=calloc(B04_MAX_GUEST_HANDLES,sizeof *s27_events);
        if(s27_origins && s27_events)s27_rows=calloc(S27_CAP,sizeof *s27_rows);
        if(!s27_rows){
            free(s27_origins);s27_origins=NULL;
            free(s27_events);s27_events=NULL;
        }
        if(!s27_rows)b04_sw_evidence("S27_WORK allocation_failed");
    }
}
static unsigned s27_begin(unsigned slot)
{
    S27Row *z=s27_here();
    if(!z)return 0;
    if(s27_depth>=S27_STACK || slot>=S27_N){z->abnormal++;return 0;}
    S27Call *c=&s27_stack[s27_depth];
    c->slot=slot;c->epoch=s23_epoch;
    c->child_tick=0;c->child_cpu=0;
    c->tick=armGetSystemTick();
    if(!b04_t04r_thread_tick(&c->cpu)){z->abnormal++;return 0;}
    ++s27_depth;
    if(z->depth_max<s27_depth)z->depth_max=s27_depth;
    return s27_depth;
}
unsigned b04_s27_direct(uint32_t address)
{
    switch(address){
    case 0x47af90u:return s27_begin(0);
    case 0x47b270u:return s27_begin(1);
    case 0x447150u:return s27_begin(2);
    case 0x44a1d0u:return s27_begin(3);
    case 0x4487f0u:return s27_begin(4);
    case 0x44c6f0u:return s27_begin(5);
    case 0x44cb80u:return s27_begin(6);
    default:return 0;
    }
}
void b04_s27_finish(unsigned depth)
{
    if(!depth)return;
    S27Row *z=s27_here();
    if(!z)return;
    if(depth!=s27_depth || depth>S27_STACK){z->abnormal++;return;}
    S27Call *c=&s27_stack[--s27_depth];
    uint64_t cpu=0;
    int ok=b04_t04r_thread_tick(&cpu);
    uint64_t tick=armGetSystemTick();
    if(!ok || c->epoch!=s23_epoch || cpu<c->cpu || tick<c->tick ||
       cpu-c->cpu<c->child_cpu || tick-c->tick<c->child_tick){
        z->abnormal++;return;
    }
    uint64_t dt=tick-c->tick,dc=cpu-c->cpu;
    unsigned i=c->slot;
    ++z->count[i];
    z->wall[i]+=dt;z->cpu[i]+=dc;
    z->own_wall[i]+=dt-c->child_tick;z->own_cpu[i]+=dc-c->child_cpu;
    if(s27_depth){
        S27Call *parent=&s27_stack[s27_depth-1u];
        parent->child_tick+=dt;parent->child_cpu+=dc;
    }
}
static unsigned s27_single(uint32_t pc,uint32_t milliseconds)
{
    if(pc!=0x47aa51u && pc!=0x4471a4u)s27_other(pc,milliseconds);
    return s27_begin(pc==0x47aa51u ? 7u : pc==0x4471a4u ? 8u : 9u);
}
static void s27_single_end(unsigned depth,uint32_t outcome)
{
    if(!depth)return;
    b04_s27_finish(depth);
    S27Row *z=s27_here();
    if(!z)return;
    if(outcome==0x102u)z->timeouts++;
    else if(outcome!=0)z->failed++;
}
/* Called while the original object lock is already held, using only
 * values the host just used. No second guest read or extra lock. */
static void s27_mutation(unsigned set,uint32_t token,const B04GuestHandle *h,int valid,int before)
{
    if(!s27_rows)return;
    if(valid){
        S27Event *e=s27_history(token,h);
        if(e){
            if(set){
                e->writer=(unsigned)b04_thread_id;e->site=g_insn_pc;
                if(!before){e->edge_writer=e->writer;e->edge_site=e->site;}
            }else{
                e->reset_writer=(unsigned)b04_thread_id;e->reset_site=g_insn_pc;
            }
            /* Count even redundant writes. Constant version implies
             * no SetEvent/ResetEvent shim called between these scans. */
            ++e->version;
        }
    }
    S27Row *z=s27_here();
    if(!z)return;
    if(set && g_insn_pc==0x47aa03u){
        z->sets++;
        if(valid){
            z->valid++;z->manual+=!!h->event_manual;z->changed+=!before;
            s27_token=token;s27_serial=h->serial;
        }
    }else if(!set && g_insn_pc==0x47ad87u){
        z->resets++;z->res_changed+=valid && before;
    }
}
static void s27_check_slot(uint32_t token,const B04GuestHandle *h,int ready,uint32_t first)
{
    if(!s27_rows || b04_thread_id!=4 || !s27_scan || g_insn_pc!=0x47aaa6u)return;
    S27Row *z=s27_rows+s27_scan;
    z->scans++;
    S27Origin *v=s27_origins+s27_scan;
    S27Event *e=s27_history(token,h);
    if(e){
        v->observed++;
        v->manual+=!!h->event_manual;
        v->ready+=!!ready;
        v->first+=(first==5u);
        v->writer=e->writer;
        v->site=e->site;
        v->edge_writer=e->edge_writer;
        v->edge_site=e->edge_site;
        v->reset_writer=e->reset_writer;
        v->reset_site=e->reset_site;
        if(z->scans==1u && v->generation && v->generation==s27_prev_gen &&
           token==s27_prev_token && h->serial==s27_prev_serial){
            v->same_event=1;
            v->same_version=(e->version==s27_prev_version);
        }
        s27_prev_gen=v->generation;
        s27_prev_token=token;s27_prev_serial=h->serial;s27_prev_version=e->version;
        if(z->valid && token==s27_token && h->serial==s27_serial){
            z->same++;
            if(ready)z->sig++;
            if(first==5u)z->first++;
        }
    }else s27_prev_gen=0;
}
static void s27_dump(unsigned n)
{
    if(!s27_rows)return;
    int ok=n>1 && n<S27_CAP;
    FILE *f=ok?fopen("sdmc:/muramasa/b04-s27-work.bin","wbx"):NULL;
    ok=f && fwrite(s27_rows,sizeof *s27_rows,n,f)==n;
    if(f && fclose(f))ok=0;
    f=ok?fopen("sdmc:/muramasa/b04-s27-origin.bin","wbx"):NULL;
    ok=f && fwrite(s27_origins,sizeof *s27_origins,n,f)==n;
    if(f && fclose(f))ok=0;
    char line[96];
    snprintf(line,sizeof line,"S27_WORK rows=%u stride=416 origin=192 ok=%u",n,(unsigned)ok);
    b04_sw_evidence(line);
}
