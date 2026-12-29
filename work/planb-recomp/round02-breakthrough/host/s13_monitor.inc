/* Stage 13. All storage is private to the existing monitor. Leave guest,
 * input and audio thread affinities, the clock and the input pump alone.
 * No new thread. The comparison modes use the original polling period. */
enum { S13_MAX_PC=90000u,S13_MAX_FLUSH=3000u };
typedef struct { uint64_t tick; uint32_t frame,pc2,pc3,core; } S13PC;
typedef struct { uint64_t start,mid,end,cpu0,cpu1; unsigned cpu_ok,core; } S13Flush;
static struct {
    int enabled,probe,core,priority,fallback;
    uint32_t count,flushes,overflow;
    S13PC *pc;
    uint32_t *pc4;
    S13Flush *io;
} s13;
static void s13_init(void)
{
    char v[24]={0};
    s13.core=-2;s13.priority=0x1c;
    FILE *f=fopen("sdmc:/muramasa/b04-s13.txt","rb");
    if(!f)return;
    if(fgets(v,sizeof v,f))v[strcspn(v,"\r\n \t")]=0;
    fclose(f);
    if(!strcmp(v,"probe"))s13.probe=1;
    else if(!strcmp(v,"core1"))s13.core=1;
    else if(!strcmp(v,"core2"))s13.core=2;
    else if(strcmp(v,"base"))return;
    if(s13.core>=0)s13.priority=0x2c;
    s13.enabled=1;
    f=fopen("sdmc:/muramasa/b04-s13-trace.txt","rb");
    if(!f)return;
    fclose(f);
    s13.pc=calloc(S13_MAX_PC,sizeof(S13PC));
    if(s13.probe)s13.pc4=calloc(S13_MAX_PC,sizeof(uint32_t));
    s13.io=calloc(S13_MAX_FLUSH,sizeof(S13Flush));
}
static void s13_sample(void)
{
    if(!s13.pc)return;
    if(s13.count>=S13_MAX_PC){s13.overflow++;return;}
    S13PC *p=s13.pc+s13.count++;
    p->tick=armGetSystemTick();
    p->frame=b04_frame_count();
    p->pc2=b04_live_pc[2];
    p->pc3=b04_live_pc[3];
    if(s13.pc4)s13.pc4[s13.count-1u]=b04_live_pc[4];
    p->core=svcGetCurrentProcessorNumber();
}
static int s13_cpu(uint64_t *out)
{
    return R_SUCCEEDED(svcGetInfo(out,(InfoType)25,threadGetCurHandle(),~0ull)) ||
           R_SUCCEEDED(svcGetInfo(out,(InfoType)0xF0000002u,threadGetCurHandle(),~0ull));
}
static S13Flush *s13_open(void)
{
    if(!s13.io)return NULL;
    if(s13.flushes>=S13_MAX_FLUSH){s13.overflow++;return NULL;}
    S13Flush *p=s13.io+s13.flushes++;
    p->core=svcGetCurrentProcessorNumber();
    p->cpu_ok=s13_cpu(&p->cpu0);
    p->start=armGetSystemTick();
    return p;
}
static void s13_close(S13Flush *p)
{
    if(!p)return;
    p->end=armGetSystemTick();
    p->cpu_ok=p->cpu_ok && s13_cpu(&p->cpu1) && p->cpu1>=p->cpu0;
}
static void s13_dump(void)
{
    if(!s13.enabled)return;
    int ok=s13.pc && s13.io;
    if(ok){
        FILE *f=fopen("sdmc:/muramasa/b04-s13-pc.bin","wbx");
        if(!f)ok=0;
        else{
            if(fwrite(s13.pc,sizeof(S13PC),s13.count,f)!=s13.count)ok=0;
            if(fclose(f))ok=0;
        }
        if(s13.pc4){
            f=fopen("sdmc:/muramasa/b04-s17-pc4.bin","wbx");
            if(!f)ok=0;
            else{
                if(fwrite(s13.pc4,sizeof(uint32_t),s13.count,f)!=s13.count)ok=0;
                if(fclose(f))ok=0;
            }
        }
        f=fopen("sdmc:/muramasa/b04-s13-monitor.csv","wx");
        if(!f)ok=0;
        else{
            fprintf(f,"start,mid,end,cpu_ok,cpu,core\n");
            for(unsigned i=0;i<s13.flushes;i++){
                const S13Flush *r=s13.io+i;
                if(!r->end)continue;
                fprintf(f,"%llu,%llu,%llu,%u,%llu,%u\n",
                    (unsigned long long)r->start,(unsigned long long)r->mid,
                    (unsigned long long)r->end,r->cpu_ok,
                    (unsigned long long)(r->cpu_ok?r->cpu1-r->cpu0:0),r->core);
            }
            if(ferror(f))ok=0;
            if(fclose(f))ok=0;
        }
    }
    char line[200];
    snprintf(line,sizeof line,"S13_MON core=%u prio=%u fallback=%u probe=%u samples=%u loops=%u overflow=%u ok=%u",
             (unsigned)g_sw_core_mon,(unsigned)s13.priority,(unsigned)s13.fallback,
             (unsigned)s13.probe,s13.count,s13.flushes,s13.overflow,(unsigned)ok);
    b04_sw_evidence(line);
}
