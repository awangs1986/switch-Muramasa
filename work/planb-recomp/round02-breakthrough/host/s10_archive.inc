/* Stage 10. Private directory index on the existing preload thread. No
 * guest access or LRU mutation on that thread. The foreground owns all
 * publication, applies source-generation checks and retains its file. */
#ifdef __SWITCH__
#include <unistd.h>
/* newlib hides this POSIX declaration under strict -std=c11. */
extern int fileno(FILE *);
#endif
enum { S10_PROFILE=1, S10_VERIFY, S10_INDEX, S10_NATIVE };
static unsigned s10_mode;

/* Both walks are positioned just after the length word. */
static int s10_name_fits(uint32_t remaining,uint32_t bytes)
{
    return remaining>=17u && bytes && bytes<=remaining-17u;
}
static int npa_index_build(B04NpaArchive *arc,int private_build);
typedef struct {
    B04NpaEntryIndex *entries;
    uint32_t *slots;
    uint32_t mask,count,source_count;
    uint64_t build_us;
} S10Index;
static uint32_t s10_reserved;
#define S10_LIMIT (4u*1024u*1024u)
typedef struct {
    uint64_t start,open,lock,lookup,fd,stat,index,total,build,cpu0,cpu,statcpu;
    uint32_t n,staged,stamp,adopt,checked,bad,cpuflag;
} S10Measure;
typedef struct { volatile uint32_t ready; S10Measure m; } S10Published;
static S10Published s10_log[32];
static volatile uint32_t s10_count;

static void s10_init(void)
{
#ifdef __SWITCH__
    char buf[24]={0};
    FILE *f=fopen("sdmc:/muramasa/b04-s10.txt","rb");
    if(f){if(fgets(buf,sizeof buf,f))buf[strcspn(buf,"\r\n \t")]=0;fclose(f);}
    const char *v=buf;
#else
    const char *v=getenv("B04_S10");
#endif
    if(!v)return;
    if(!strcmp(v,"profile"))s10_mode=S10_PROFILE;
    if(!strcmp(v,"verify"))s10_mode=S10_VERIFY;
    if(!strcmp(v,"index"))s10_mode=S10_INDEX;
    if(!strcmp(v,"native"))s10_mode=S10_NATIVE;
}

static uint64_t s10_now(void){return s10_mode?b04_p2_now_us():0;}
static uint64_t s10_elapsed(uint64_t start)
{
    uint64_t end=s10_now();
    return end>=start?end-start:0;
}
static void s10_start(S10Measure *m)
{
    if(!s10_mode)return;
    m->cpuflag=(uint32_t)b04_t04r_thread_tick(&m->cpu0);
    m->start=s10_now();
}
static void s10_publish(S10Measure *m)
{
    if(!s10_mode)return;
    m->total=s10_elapsed(m->start);
    uint64_t tick=0;
    if(m->cpuflag && b04_t04r_thread_tick(&tick) && tick>=m->cpu0)
        m->cpu=(tick-m->cpu0)*10ull/192ull;
    else m->cpuflag=0;
    /* Calls are serialized by the archive lock. Publish last. */
    uint32_t i=b04_t26_ld32(&s10_count);
    if(i>=32u)return;
    s10_log[i].m=*m;
    b04_t26_st32(&s10_log[i].ready,1u);
    b04_t26_st32(&s10_count,i+1u);
}
static void s10_report(void)
{
#ifdef __SWITCH__
    if(!s10_mode)return;
    FILE *f=fopen("sdmc:/muramasa/b04-s10.csv","wx");
    if(!f)return;
    fprintf(f,"mode,start_us,count,staged,stamp,adopt,checked,bad,open_us,lock_us,lookup_us,fd_us,stat_us,index_us,total_us,build_us,cpu_ok,cpu_us,stat_cpu_us\n");
    uint32_t n=b04_t26_ld32(&s10_count);
    for(uint32_t i=0;i<n && i<32u;i++){
        if(!b04_t26_ld32(&s10_log[i].ready))continue;
        S10Measure *m=&s10_log[i].m;
#define P10(key) (unsigned long long)m->key
        fprintf(f,"%u,%llu,%u,%u,%u,%u,%u,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%u,%llu,%llu\n",
                s10_mode,P10(start),m->n,m->staged,m->stamp,m->adopt,m->checked,m->bad,
                P10(open),P10(lock),P10(lookup),P10(fd),P10(stat),P10(index),
                P10(total),P10(build),m->cpuflag,P10(cpu),P10(statcpu));
#undef P10
    }
    fclose(f);
#endif
}

static void s10_free(S10Index *x)
{
    free(x->entries);
    free(x->slots);
    memset(x,0,sizeof(*x));
}

static void s10_prepare(S10Index *x,
                        const uint8_t *head,uint8_t *dir,uint32_t len)
{
    if(s10_mode<S10_VERIFY)return;
    uint64_t t=s10_now();
    B04NpaArchive tmp={0};
    tmp.count=npa_u32(head+17);
    tmp.key=npa_u32(head+7)*npa_u32(head+11);
    tmp.dir=dir;
    tmp.dir_size=len;
    if(!tmp.count || tmp.count>100000u)return;
    uint32_t cap=64u;
    while(cap<tmp.count*2u)cap<<=1;
    uint32_t charge=tmp.count*sizeof(B04NpaEntryIndex)+cap*sizeof(uint32_t);
    /* One producer, cumulative cap, never rely on a racing deallocation. */
    if(charge>S10_LIMIT-s10_reserved)return;
    if(!npa_index_build(&tmp,1))return;
    x->entries=tmp.entries;x->slots=tmp.slots;
    x->mask=tmp.slot_mask;x->count=tmp.count;
    x->source_count=npa_u32(head+17); /* includes folders and duplicates */
    s10_reserved+=charge;
    x->build_us=s10_elapsed(t);
}

/* A metadata fast path must cover every field in s8_same. In particular
 * never use just file size, or assume fsdev fstat supplies mtime. */
static int s10_confirm(const char *path,FILE *f,const struct stat *stamp,
                       const S10Index *x,S10Measure *m)
{
    struct stat now={0};
    int ok=0;
#ifdef __SWITCH__
    if((s10_mode==S10_VERIFY || s10_mode==S10_NATIVE) && x->entries && f){
        uint64_t t=s10_now();
        struct stat fd={0};
        int got=fstat(fileno(f),&fd)==0;
        m->fd=s10_elapsed(t);
        /* Use only the exact metadata path exercised in verification.
         * With incomplete descriptor metadata defer to the original stat.
         * Like T27/S8, archives must stay immutable during a session. */
        if(got && stamp->st_mtime>0 && s8_same(stamp,&fd)){
            ok=1;
            m->stamp=1;
        }
        if(ok && s10_mode==S10_NATIVE)return 1;
    }
#else
    (void)f;(void)x;
#endif
    uint64_t before=0,after=0;
    int cpu=s10_mode && b04_t04r_thread_tick(&before);
    uint64_t t=s10_now();
    int same=stat(path,&now)==0 && s8_same(stamp,&now);
    m->stat=s10_elapsed(t);
    if(cpu && b04_t04r_thread_tick(&after) && after>=before)
        m->statcpu=(after-before)*10ull/192ull;
    if(ok && !same)m->bad=1;
    return same;
}

static void s10_finish_index(B04NpaArchive *arc,S10Index *x,S10Measure *m)
{
    if(!x->entries)return;
    if(s10_mode==S10_VERIFY){
        m->checked=1;
        if(!arc->entries || !arc->slots || arc->count!=x->count ||
           arc->slot_mask!=x->mask ||
           memcmp(arc->entries,x->entries,x->count*sizeof(*x->entries)) ||
           memcmp(arc->slots,x->slots,(x->mask+1u)*sizeof(*x->slots)))m->bad=1;
    }
    s10_free(x);
}
