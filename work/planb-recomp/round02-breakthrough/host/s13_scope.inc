/* Optional reference-only breakdown at publish time. A single writer
 * (guest 2) owns the array. Include partial active scopes as in T14 and
 * discard intervals crossing an unwind or an invalid snapshot. */
#ifdef __SWITCH__
typedef struct {
    uint64_t tick,lost,self[T08_COUNT];
    uint32_t seq;
    volatile uint32_t ready;
} S13Scope;
static S13Scope *s13_rows;
static uint32_t s13_count;

static void s13_scope_init(void)
{
    if((b04_t08_flags&T08_MEASURE) &&
       t26_read_on_option("sdmc:/muramasa/b04-s13-trace.txt",NULL))
        s13_rows=calloc(T26_FRAME_CAP,sizeof(S13Scope));
}
static void s13_snap(uint32_t seq)
{
    if(!s13_rows || b04_thread_id!=2 || s13_count>=T26_FRAME_CAP)return;
    T08Thread *th=&t08_times[2];
    S13Scope *r=s13_rows+s13_count;
    r->tick=b04_p2_now_us();
    r->lost=t08_add(&th->lost,0);
    r->seq=seq;
    if(th->depth>T08_DEPTH)return;
    for(unsigned k=0;k<T08_COUNT;k++)r->self[k]=t08_add(&th->sum[k].self,0);
    uint64_t active=0;
    for(unsigned d=th->depth;d;d--){
        T08Scope *s=&th->stack[d-1];
        if(s->id>=T08_COUNT || s->start>r->tick)return;
        uint64_t dt=r->tick-s->start;
        if(dt<s->children || dt-s->children<active)return;
        r->self[s->id]+=dt-s->children-active;
        active=dt;
    }
    b04_t26_st32(&r->ready,1);
    ++s13_count;
}
static void s13_scope_dump(void)
{
    if(!s13_rows)return;
    FILE *f=fopen("sdmc:/muramasa/b04-s13-scopes.csv","wx");
    if(!f)return;
    fprintf(f,"seq,tick_us,lost");
#define S13_COLUMN(id,fn) fprintf(f,"," #id);
    T08_SCOPES(S13_COLUMN)
#undef S13_COLUMN
    fputc('\n',f);
    for(unsigned i=1;i<T26_FRAME_CAP;i++){
        const S13Scope *r=s13_rows+i,*prev=r-1;
        if(!b04_t26_ld32(&r->ready))break;
        if(prev->seq+1u!=r->seq || prev->lost!=r->lost || r->tick<=prev->tick)continue;
        int ok=1;
        for(unsigned k=0;k<T08_COUNT;k++)if(r->self[k]<prev->self[k])ok=0;
        if(!ok)continue;
        fprintf(f,"%u,%llu,%llu",r->seq,(unsigned long long)(r->tick-prev->tick),
                (unsigned long long)r->lost);
        for(unsigned k=0;k<T08_COUNT;k++)
            fprintf(f,",%llu",(unsigned long long)(r->self[k]-prev->self[k]));
        fputc('\n',f);
    }
    fclose(f);
}
#else
#define s13_scope_init() ((void)0)
#define s13_snap(s) ((void)0)
#define s13_scope_dump() ((void)0)
#endif
