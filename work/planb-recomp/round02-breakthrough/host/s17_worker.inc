/* Thread 4 is a singleton consumer of the worker command wait. A sample
 * starts at the WMO entry and is published only on return. Group the work
 * AFTER each outcome up to the next wait separately from waiting itself. */
enum {S17_WS=65536};
typedef struct {
    uint64_t enter,leave,cpu0,cpu1;
    uint32_t pc,rc,ok,reserved;
} S17Wake;
static S17Wake *s17_wake;
#ifdef B04_S41_PROBE
/* Committed with the existing release store for each completed wait. */
static unsigned char s42_wake_core[S17_WS][2];
#endif
static volatile uint32_t s17_nwake;
/* S23 records only thread 4. Row i belongs to the work after wait i-1
 * and before entry to wait i. Commit with S17's existing release store.
 * In-flight tail work has no following wait, hence no published row. */
enum { S23_BAL, S23_SCAN, S23_FAST, S23_FALLBACK, S23_FIND, S23_KINDS };
typedef struct {
    uint64_t ticks[S23_KINDS];
    uint32_t calls[S23_KINDS], invalid;
} S23Row;
typedef char S23Layout[(sizeof(S23Row)==64u)?1:-1];
static S23Row *s23_rows,s23_cur;
static unsigned s23_depth,s23_epoch;
static uint64_t s23_covered;
#ifdef B04_S27_PROBE
#include "s27_work.inc"
#endif
/* Optional S26 attribution. Snapshot the issuing worker's existing T24
 * counters. Do not time more individual calls or record save filenames.
 * Row i is committed by S17 after the wait at its right edge returns. */
typedef struct {
    T24Totals totals;
    uint32_t sites,other,nested,bad;
} S26FileRow;
typedef char S26FileLayout[(sizeof(S26FileRow)==64u && T24_N==4)?1:-1];
static S26FileRow *s26f_rows;
static T24Totals s26f_start;

static void s26f_note(uint32_t site)
{
    if(!s26f_rows || b04_thread_id!=4 || !s23_epoch || s23_epoch>=S17_WS)return;
    S26FileRow *z=s26f_rows+s23_epoch;
    if(s23_depth)z->nested++;
    switch(site){
    case 0x46e6b6u:z->sites|=1u;break;
    case 0x46e714u:z->sites|=2u;break;
    case 0x46e772u:z->sites|=4u;break;
    case 0x46e7d0u:z->sites|=8u;break;
    case 0x46e82eu:z->sites|=16u;break;
    default:z->other++;break;
    }
}
static void s26f_close(unsigned i)
{
    if(!s26f_rows || !i)return;
    S26FileRow *z=s26f_rows+i;
    const T24Totals *a=&s26f_start,*b=&t24_totals[4];
    for(unsigned k=0;k<T24_N;k++){
        if(b->ticks[k]<a->ticks[k] || b->calls[k]<a->calls[k]){z->bad=1;continue;}
        z->totals.ticks[k]=b->ticks[k]-a->ticks[k];
        z->totals.calls[k]=b->calls[k]-a->calls[k];
    }
}
static void s26f_dump(unsigned n)
{
    if(!s26f_rows)return;
    FILE *fp=fopen("sdmc:/muramasa/b04-s26-files.bin","wbx");
    int ok=fp && n>0 && n<S17_WS && fwrite(s26f_rows,sizeof *s26f_rows,n,fp)==n;
    if(fp && fclose(fp))ok=0;
    char line[108];
    snprintf(line,sizeof line,"S26_FILES rows=%u stride=64 ok=%u",n,(unsigned)ok);
    b04_sw_evidence(line);
}

static void s23_init(void)
{
    if(!s17_wake || !s16_groups || !s16_cpu ||
       !t26_read_on_option("sdmc:/muramasa/b04-s23-trace.txt",NULL))return;
    s23_rows=calloc(S17_WS,sizeof *s23_rows);
    if(!s23_rows)b04_sw_evidence("S23_WORK allocation_failed");
#ifdef B04_S27_PROBE
    s27_init();
#endif
    if(s23_rows && t24_events &&
       t26_read_on_option("sdmc:/muramasa/b04-s26f-trace.txt",NULL)){
        s26f_rows=calloc(S17_WS,sizeof *s26f_rows);
        if(!s26f_rows)b04_sw_evidence("S26_FILES allocation_failed");
    }
}
static void s23_dump(unsigned n)
{
    if(!s23_rows)return;
    FILE *fp=fopen("sdmc:/muramasa/b04-s23-work.bin","wbx");
    if(!fp){b04_sw_evidence("S23_WORK open_failed");return;}
    int ok=n>0 && n<S17_WS && fwrite(s23_rows,sizeof *s23_rows,n,fp)==n;
    if(fclose(fp))ok=0;
    char line[96];
    snprintf(line,sizeof line,"S23_WORK rows=%u stride=64 ok=%u",n,(unsigned)ok);
    b04_sw_evidence(line);
}
static S17Wake *s17_w_start(void)
{
    if(!s17_wake || b04_thread_id!=4 || g_insn_pc!=0x0047aaa6u)return NULL;
    unsigned i=b04_t26_ld32(&s17_nwake);
    if(i>=S17_WS)return NULL;
    S17Wake *w=s17_wake+i;
    w->pc=g_insn_pc;
#ifdef B04_S41_PROBE
    s42_wake_core[i][0]=(unsigned char)(1u+svcGetCurrentProcessorNumber());
#endif
#ifdef B04_S27_PROBE
    s27_open_scan(i);
#endif
    w->enter=armGetSystemTick();
    w->ok=b04_t04r_thread_tick(&w->cpu0);
    if(s23_rows){
        if(s23_depth || s23_epoch!=i)s23_cur.invalid=1;
        s26f_close(i);
#ifdef B04_S27_PROBE
        if(s27_rows && i<S27_CAP && s27_depth)s27_rows[i].abnormal++;
#endif
        s23_rows[i]=s23_cur;
        s23_epoch=0;
    }
    return w;
}
static void s17_w_end(S17Wake *w)
{
    if(!w)return;
    w->leave=armGetSystemTick();
    w->ok=w->ok && b04_t04r_thread_tick(&w->cpu1) && w->cpu1>=w->cpu0;
    w->rc=g_eax;
#ifdef B04_S41_PROBE
    s42_wake_core[w-s17_wake][1]=(unsigned char)(1u+svcGetCurrentProcessorNumber());
#endif
#ifdef B04_S27_PROBE
    s27_scan=0;
#endif
    if(s23_rows){
        memset(&s23_cur,0,sizeof s23_cur);
        s23_depth=0;
        s23_covered=0;
        if(s26f_rows)s26f_start=t24_totals[4];
        s23_epoch=(unsigned)(w-s17_wake)+1u;
    }
    b04_t26_st32(&s17_nwake,(unsigned)(w-s17_wake)+1u);
}
static void s17_w_dump(void)
{
    if(!s17_wake)return;
    FILE *fp=fopen("sdmc:/muramasa/b04-s17-worker.bin","wbx");
    if(!fp)return;
    unsigned n=b04_t26_ld32(&s17_nwake);
    int ok=fwrite(s17_wake,sizeof(*s17_wake),n,fp)==n && n<S17_WS;
    if(fclose(fp))ok=0;
#ifdef B04_S41_PROBE
    unsigned count42[5]={0};
    for(unsigned j=0;j<n && j<S17_WS;++j)for(unsigned k=0;k<2;++k){
        unsigned id=s42_wake_core[j][k]-1u;
        ++count42[id<4u?id:4u];
    }
    char msg42[128];
    snprintf(msg42,sizeof msg42,"S42_EDGE tid=4 c0=%u c1=%u c2=%u c3=%u other=%u",
        count42[0],count42[1],count42[2],count42[3],count42[4]);
    b04_sw_evidence(msg42);
#endif
    s23_dump(n);
    s26f_dump(n);
#ifdef B04_S27_PROBE
    s27_dump(n);
#endif
    char line[96];
    snprintf(line,sizeof line,"S17_WORK waits=%u ok=%u",n,(unsigned)ok);
    b04_sw_evidence(line);
}
