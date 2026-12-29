/* 419210 is an unweighted saturated byte add, including alpha.
 * Only three unmasked loops enter this file. Keep the original prologue,
 * cropping, masks, all odd tails, MMX register and
 * condition-code effects, and the entire guest epilogue. Never treat this
 * operation as A2(F=255), which rounds a source byte down by one. */
unsigned b04_t14_add;
#include "gpu/fx/t29b_host.inc"
static volatile uint32_t add_rows[3],add_bytes,add_fallback,add_checked,add_bad;
static volatile uint64_t add_time;
typedef struct {
    uint8_t *dst;
    uint32_t bytes,src_end,dst_end,phase_end,kind;
    uint32_t expect_si,expect_di,dx,sp;
    uint64_t terminal[8];
    uint8_t shadow[4096];
} T14AddCheck;
static T14AddCheck *add_checks;

void b04_t14_add_init(void)
{
    char selection[16]={0};
#ifdef __SWITCH__
    FILE *f=fopen("sdmc:/muramasa/b04-t14-add.txt","rb");
    if (f) {
        if (!fgets(selection,sizeof(selection),f)) selection[0]=0;
        selection[strcspn(selection,"\r\n")]=0;
        fclose(f);
    }
#else
    const char *v=getenv("B04_T14_ADD");
    if (v && strlen(v)<sizeof(selection)) memcpy(selection,v,strlen(v)+1);
#endif
    if (!strcmp(selection,"native")) b04_t14_add=T14_ADD_NATIVE;
    else if (!strcmp(selection,"complete")) b04_t14_add=T14_ADD_COMPLETE;
    else if (!strcmp(selection,"verify")) {
        add_checks=calloc(B04_LIVE_MAX,sizeof(*add_checks));
        if (add_checks) b04_t14_add=T14_ADD_VERIFY;
    }
    t29b_host_init();
}

#include "t14_add_native.inc"

static int t14_prepare_add(unsigned kind,uint32_t bp,uint64_t fixed)
{
    unsigned tid=(unsigned)b04_thread_id;
    if (tid>=B04_LIVE_MAX || kind>T14_LINEAR || !t13_fast_ok() ||
        g_eax<=1u || bp<112u || bp>UINT32_MAX-20u) return 0;
    const uint32_t group_bytes=kind==T14_PAGE ? 32u : 64u;
    if (g_eax>4096u/group_bytes) return 0;
    uint32_t span=g_eax*group_bytes;
    uint32_t n=span/4u, phase=0,step=0,advance=0,src_words=0;
    if (g_ebx>UINT32_MAX-span || (g_ebx<bp+20u && bp-112u<g_ebx+span)) return 0;
    uint8_t *dst=t08_heap_span(g_ebx,span,NULL);
    if (!dst) return 0;
    const uint8_t *src=NULL;
    if (kind!=T14_SOLID) {
        uint32_t start=g_ecx,extent=span;
        if (kind==T14_PAGE) {
            uint32_t p=b04_read32(bp+16u);
            step=b04_read32(bp-16u);
            int64_t last=(int64_t)p+(int64_t)(int32_t)step*(n-1u);
            if (last<0 || last>UINT32_MAX) return 0;
            uint32_t a=p>>16,b=(uint32_t)last>>16;
            uint32_t lo=a<b?a:b,hi=a>b?a:b;
            if (start>UINT32_MAX-lo*4u) return 0;
            start+=lo*4u;
            extent=(hi-lo+1u)*4u;
            phase=p-(lo<<16);
            advance=p+step*n;
        }
        if (start>UINT32_MAX-extent || (start<bp+20u && bp-112u<start+extent)) return 0;
        src=t08_heap_span(start,extent,NULL);
        if (!src) return 0;
        src_words=extent/4u;
        uintptr_t s=(uintptr_t)src,d=(uintptr_t)dst;
        if (s<d ? d-s<extent : s-d<span) return 0;
    }
    unsigned entire=b04_t14_add==T14_ADD_COMPLETE;
    uint32_t done=entire?span:span-group_bytes;
    if (b04_t14_add==T14_ADD_VERIFY) {
        T14AddCheck *ref=&add_checks[tid];
        if (ref->bytes) return 0;
        memcpy(ref->shadow,dst,span);
        t14_add_span(ref->shadow,src,span,kind,phase,step,fixed);
        ref->kind=kind;
        ref->dst=dst;
        ref->bytes=span;
        ref->src_end=g_ecx+(kind==T14_LINEAR ? span : 0u);
        ref->dst_end=g_ebx+span;
        ref->phase_end=advance;
        ref->expect_si=kind==T14_PAGE?(advance-step)>>16:g_esi;
        ref->expect_di=kind==T14_PAGE?advance:g_edi;
        ref->dx=g_edx;ref->sp=g_esp;
        t14_add_ends(ref->terminal,ref->shadow,src,span,kind,phase,step,fixed);
    } else {
        bool t29b=t29b_host_begin(kind,dst,src,src_words,done,phase,step,fixed);
        t14_add_span(dst,src,done,kind,phase,step,fixed);
        if (t29b) t29b_host_finish(dst);
        if (kind==T14_LINEAR) g_ecx+=done;
        if (kind==T14_PAGE) b04_write32(bp+16u,entire?advance:advance-step*(group_bytes/4u));
        g_ebx+=done;
        if (entire) {
            uint64_t regs[8];
            t14_add_ends(regs,dst,src,span,kind,phase,step,fixed);
            memcpy(B04_CPU->r_mm,regs,sizeof(regs));
            if (kind==T14_PAGE) {g_esi=(advance-step)>>16;g_edi=advance;}
            g_eax=0u;
        } else g_eax=1u;
    }
    b04_p2_atomic_add(&add_rows[kind],1);
    b04_p2_atomic_add(&add_bytes,b04_t14_add==T14_ADD_VERIFY ? span : done);
    return 1;
}

int b04_t14_add_start(unsigned kind,uint32_t bp,uint64_t fixed)
{
    uint64_t t=b04_p2_now_us();
    int ok=t14_prepare_add(kind,bp,fixed);
    if (!ok) b04_p2_atomic_add(&add_fallback,1);
    t08_add(&add_time,b04_p2_now_us()-t);
    return ok && b04_t14_add==T14_ADD_COMPLETE;
}

void b04_t14_add_end(uint32_t bp)
{
    unsigned tid=(unsigned)b04_thread_id;
    if (!add_checks || tid>=B04_LIVE_MAX) return;
    T14AddCheck *ref=&add_checks[tid];
    if (!ref->bytes) return;
    if (g_eax || g_ebx!=ref->dst_end || g_ecx!=ref->src_end ||
        g_esi!=ref->expect_si || g_edi!=ref->expect_di || g_edx!=ref->dx || g_esp!=ref->sp ||
        memcmp(ref->terminal,B04_CPU->r_mm,sizeof(ref->terminal)) ||
        (ref->kind==T14_PAGE && b04_read32(bp+16u)!=ref->phase_end) ||
        memcmp(ref->dst,ref->shadow,ref->bytes)) b04_p2_atomic_add(&add_bad,1);
    b04_p2_atomic_add(&add_checked,1);
    ref->bytes=0;
}

void b04_t14_add_report(void)
{
    if (!b04_t14_add) return;
    char line[256];
    snprintf(line,sizeof(line),"T14_ADD mode=%u solid=%u page=%u linear=%u bytes=%u fallback=%u verify=%u bad=%u helper_us=%llu",
             b04_t14_add,b04_p2_atomic_add(&add_rows[0],0),b04_p2_atomic_add(&add_rows[1],0),
             b04_p2_atomic_add(&add_rows[2],0),b04_p2_atomic_add(&add_bytes,0),
             b04_p2_atomic_add(&add_fallback,0),b04_p2_atomic_add(&add_checked,0),
             b04_p2_atomic_add(&add_bad,0),(unsigned long long)t08_add(&add_time,0));
    t08_emit(line);
}
