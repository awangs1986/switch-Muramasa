/* Native prefixes in the record table and CRT memset. Zero and hash
 * matches still go to the original path, which owns string comparison,
 * script state and any side effects. No cross-command lookup cache. */
unsigned b04_t14_record;
typedef struct {
    uint8_t *dst;
    uint32_t length,pattern,end;
} T14FillCheck;
static T14FillCheck t14_fill_ref[B04_LIVE_MAX];
static volatile uint32_t rec_scans,rec_skips,rec_checks,rec_declines,rec_bad;
static volatile uint32_t fill_fast,fill_checks,fill_declines,fill_bad;
static volatile uint64_t fill_bytes;
void b04_t14_record_init(void)
{
    char opt[16]={0};
#ifdef __SWITCH__
    FILE *f=fopen("sdmc:/muramasa/b04-t14-record.txt","rb");
    if (f) {
        if (!fgets(opt,sizeof(opt),f)) opt[0]=0;
        opt[strcspn(opt,"\r\n")]=0;
        fclose(f);
    }
#else
    const char *v=getenv("B04_T14_RECORD");
    if (v && strlen(v)<sizeof(opt)) memcpy(opt,v,strlen(v)+1u);
#endif
    if (!strcmp(opt,"native")) b04_t14_record=T14_ADD_NATIVE;
    if (!strcmp(opt,"verify")) b04_t14_record=T14_ADD_VERIFY;
}

static void t14_scan_records(unsigned mode,unsigned second)
{
    if (!t13_fast_ok() || obj_watch_on || g_esi!=0u || g_edi<20u ||
        (g_ebx!=0x2000u && g_ebx!=0x2800u) || g_esp>UINT32_MAX-0x14u) return;
    uint32_t va=g_edi-20u;
    uint32_t room=0;
    const uint8_t *table=t08_heap_span(va,8u,&room);
    if (!table) {
        room=b04_blit_src_avail(va);
        if (room>=8u) table=b04_mem8_ptr(va);
    }
    if (!table || room<8u) {b04_p2_atomic_add(&rec_declines,1u);return;}
    uint32_t key=b04_read32(g_esp+0x10u);
    uint32_t n=(room-8u)/0x518u+1u;
    if (n>=g_ebx) n=g_ebx-1u;
    if (n>(UINT32_MAX-g_edi)/0x518u) return;
    uint32_t i=0;
    while (i<n) {
        const uint8_t *pair=table+i*0x518u;
        if (t08_word(pair+4u)==key || !t08_word(pair)) break;
        ++i;
    }
    if (mode==T14_ADD_VERIFY) {
        uint32_t ref=0;
        while (ref<n) {
            uint32_t pos=g_edi+ref*0x518u;
            if (b04_read32(pos-16u)==b04_read32(g_esp+0x10u) || !b04_read32(pos-20u)) break;
            ++ref;
        }
        if (ref!=i) b04_p2_atomic_add(second?&t14_text_rec_bad:&rec_bad,1u);
        b04_p2_atomic_add(second?&t14_text_rec_checks:&rec_checks,1u);
    } else {
        /* No calls, stores or ECX/EAX writes occur before a match. On
         * entry to the first remaining original iteration EDX (first) or EAX (second) is reloaded
         * and both comparison flags are immediately overwritten. */
        g_esi=i;
        g_edi+=i*0x518u;
    }
    if (second) {
        b04_p2_atomic_add(&t14_text_rec,1u);
        if (i) t08_add(&t14_text_rec_skipped,i);
    } else {
        b04_p2_atomic_add(&rec_scans,1u);
        if (i) b04_p2_atomic_add(&rec_skips,i);
    }
}

void b04_t14_record_prefix(void)
{
    t14_scan_records(b04_t14_record,0u);
}

void b04_t14_second_record(void)
{
    t14_scan_records(b04_t14_text,1u);
}

int b04_t14_fill(void)
{
    unsigned tid=(unsigned)b04_thread_id;
    if (tid>=B04_LIVE_MAX || !t13_fast_ok() || obj_watch_on || g_df ||
        g_ecx<4u || g_ecx>(8u<<20) || (g_edi&3u) ||
        g_edi>UINT32_MAX-g_ecx*4u || (uint8_t)g_eax*0x01010101u!=g_eax) {
        b04_p2_atomic_add(&fill_declines,1u);
        return 0;
    }
    uint32_t n=g_ecx*4u;
    uint8_t *dst=t08_heap_span(g_edi,n,NULL);
    if (!dst) {b04_p2_atomic_add(&fill_declines,1u);return 0;}
    b04_p2_atomic_add(&fill_fast,1u);
    t08_add(&fill_bytes,n);
    if (b04_t14_record==T14_ADD_VERIFY) {
        T14FillCheck *p=&t14_fill_ref[tid];
        if (p->dst) {b04_p2_atomic_add(&fill_bad,1u);return 0;}
        p->dst=dst;
        p->length=n; p->pattern=g_eax; p->end=g_edi+n;
        return 0;
    }
    memset(dst,(uint8_t)g_eax,n);
    g_edi+=n;
    return 1;
}
void b04_t14_fill_end(void)
{
    unsigned tid=(unsigned)b04_thread_id;
    if (tid>=B04_LIVE_MAX) return;
    T14FillCheck *p=&t14_fill_ref[tid];
    if (!p->dst) return;
    int ok=g_edi==p->end && !g_ecx && g_eax==p->pattern;
    for (uint32_t i=0;ok && i<p->length;i+=4u)
        if (t08_word(p->dst+i)!=p->pattern) ok=0;
    if (!ok) b04_p2_atomic_add(&fill_bad,1u);
    p->dst=NULL;
    b04_p2_atomic_add(&fill_checks,1u);
}
void b04_t14_record_report(void)
{
    if (!b04_t14_record) return;
    char line[328];
    snprintf(line,sizeof(line),"T14_RECORD mode=%u scans=%u skipped=%u checked=%u declines=%u bad=%u "
             "fills=%u fill_bytes=%llu fill_checks=%u fill_declines=%u fill_bad=%u",
             b04_t14_record,b04_p2_atomic_add(&rec_scans,0),b04_p2_atomic_add(&rec_skips,0),
             b04_p2_atomic_add(&rec_checks,0),b04_p2_atomic_add(&rec_declines,0),
             b04_p2_atomic_add(&rec_bad,0),b04_p2_atomic_add(&fill_fast,0),
             (unsigned long long)t08_add(&fill_bytes,0),b04_p2_atomic_add(&fill_checks,0),
             b04_p2_atomic_add(&fill_declines,0),b04_p2_atomic_add(&fill_bad,0));
    t08_emit(line);
}
