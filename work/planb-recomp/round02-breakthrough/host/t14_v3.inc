/* T14: sufficient, linear-time proof for D2 variant 3. The original
 * plan already verified both signed phase endpoints and the table span.
 * Every destination write lies inside both envelopes below. An entire
 * conservative source row must miss BOTH the guest and host envelopes.
 * A gap or an unproved alias takes the original exact path, not a guess.
 * No arithmetic changes in the execution kernel. */
enum { T14_V3_LIMIT=1024u };
static unsigned t14_v3_mode;
static volatile uint32_t t14_v3_attempt,t14_v3_pass,t14_v3_verify,t14_v3_bad;
static volatile uint32_t t14_v3_skip[6];
typedef struct {
    const uint8_t *page[T14_V3_LIMIT];
} T14V3Receipt;
static void t14_v3_init(void)
{
    char opt[15]={0};
#ifdef __SWITCH__
    FILE *f=fopen("sdmc:/muramasa/b04-t14-v3.txt","rb");
    if (f) {
        if (!fgets(opt,sizeof(opt),f)) opt[0]=0;
        opt[strcspn(opt,"\r\n")]=0; fclose(f);
    }
#else
    const char *env=getenv("B04_T14_V3");
    if (env && strlen(env)<sizeof(opt)) memcpy(opt,env,strlen(env)+1u);
#endif
    if (!strcmp(opt,"native")) t14_v3_mode=1u;
    else if (!strcmp(opt,"verify")) t14_v3_mode=2u;
}
typedef struct {
    uint64_t vlo,vhi,hlo,hhi;
    unsigned valid;
} T14Envelope;
static volatile uint32_t t14_v3_pages,t14_v3_tested;
static T14Envelope t14_v3_envelope(const B04D2V3Plan *p)
{
    T14Envelope out={0};
    if (!t14_v3_mode || !p->dst_n || p->dst_n>B04_D2V3_DST_MAX ||
        !t13_fast_ok() || b04_d2v3_capture_on) return out;
    uint64_t vlo=UINT64_MAX,vhi=0,hlo=UINT64_MAX,hhi=0;
    for (unsigned i=0;i<p->dst_n;++i) {
        uint64_t va=p->dst[i].va,host=(uintptr_t)p->dst[i].host;
        uint32_t n=p->dst[i].len;
        if (!host || !n || host>UINTPTR_MAX-n || va+n>(1ull<<32)) return out;
        if (va<vlo) vlo=va;
        if (va+n>vhi) vhi=va+n;
        if (host<hlo) hlo=host;
        if (host+n>hhi) hhi=host+n;
    }
    out.vlo=vlo; out.vhi=vhi; out.hlo=hlo; out.hhi=hhi; out.valid=1u;
    return out;
}
/* Tight or sparse mappings keep the general builder. They can still
 * prove disjointness in O(1) per page after that builder has resolved
 * the actual, narrower span. Any overlap falls through to the original
 * exact test, which correctly handles gaps in the destination. */
static int t14_v3_clear_page(T14Envelope env,const uint8_t *p,uint32_t va,uint32_t n)
{
    uint64_t host=(uintptr_t)p;
    if (!env.valid || !n || !host || host>UINTPTR_MAX-n) return 0;
    return (va>=env.vhi || (uint64_t)va+n<=env.vlo) &&
           (host>=env.hhi || host+n<=env.hlo);
}
static unsigned t14_v3_build(B04D2V3Plan *p)
{
    if (!p->qcount || p->qcount>T14_V3_LIMIT || !p->v3_n ||
        p->v3_n>B04_D2V3_ROW_MAX || !p->dst_n || p->dst_n>B04_D2V3_DST_MAX ||
        !p->tbl_host || b04_d2v3_capture_on || !t13_fast_ok()) return 1u;
    T14Envelope env=t14_v3_envelope(p);
    if (!env.valid) return 1u;
    /* With |S|<=1 each integer source-row index between the endpoints
     * occurs at least once. A difference array constructs their union.
     * For larger steps use the old sparse per-pixel builder. */
    int16_t visits[T14_V3_LIMIT+1u];
    memset(visits,0,(p->qcount+1u)*sizeof(*visits));
    uint32_t low=UINT32_MAX,high=0;
    for (unsigned i=0;i<p->v3_n;++i) {
        const B04D2V3V3Row *r=&p->v3[i];
        int64_t step=(int32_t)r->S;
        if (step < -65536 || step>65536 || !r->npix) return 2u;
        int64_t last_q=(int64_t)r->Q+step*(r->npix-1u);
        int64_t last_p=(int64_t)r->P+(int64_t)(int32_t)r->R*(r->npix-1u);
        if (last_q<0 || last_q>UINT32_MAX || last_p<0 || last_p>UINT32_MAX) return 2u;
        unsigned a=r->Q>>16,b=(uint32_t)last_q>>16;
        unsigned first=a<b?a:b,last=a>b?a:b;
        if (first<p->qmin || last-p->qmin>=p->qcount) return 2u;
        ++visits[first-p->qmin]; --visits[last-p->qmin+1u];
        a=r->P>>16; b=(uint32_t)last_p>>16;
        if (a<low) low=a;
        if (b<low) low=b;
        if (a>high) high=a;
        if (b>high) high=b;
    }
    if (low>high) return 2u;
    const uint32_t size=(high+1u)*4u;
    int active=0;
    for (unsigned i=0;i<p->qcount;++i) {
        active+=visits[i];
        p->page_host[i]=NULL;
        p->used[i]=(uint8_t)(active!=0);
        p->page_va[i]=0u;
        p->pi_min[i]=UINT32_MAX;
        p->pi_max[i]=0u;
        if (!active) continue;
        uint32_t page;
        memcpy(&page,p->tbl_host+4u*i,4u);
        if (!page || page>UINT32_MAX-size || b04_blit_src_avail(page)<size) return 3u;
        uint64_t begin=page+4u*low,end=page+size;
        if (begin<env.vhi && env.vlo<end) return 4u;
        const uint8_t *base=b04_mem8_ptr(page);
        uint64_t host=(uintptr_t)base;
        if (!host || host>UINTPTR_MAX-size) return 3u;
        if (host+low*4u<env.hhi && env.hlo<host+size) return 5u;
        p->pi_min[i]=low; p->pi_max[i]=high;
        p->page_va[i]=page; p->page_host[i]=base;
    }
    return 0;
}
static int t14_v3_try(B04D2V3Plan *p,T14V3Receipt **receipt)
{
    if (!t14_v3_mode || b04_d2v3_hard_fail) return 0;
    b04_p2_atomic_add(&t14_v3_attempt,1);
    unsigned reason=t14_v3_build(p);
    if (reason) { b04_p2_atomic_add(&t14_v3_skip[reason],1); return 0; }
    b04_p2_atomic_add(&t14_v3_pass,1);
    if (t14_v3_mode==1u) return 1;
    *receipt=(T14V3Receipt*)malloc(sizeof(T14V3Receipt));
    if (*receipt) {
        /* Do not lose the pointed-to const qualifier through MSVC's
         * void* memcpy conversion. qcount was bounded by t14_v3_build. */
        for (unsigned i=0;i<p->qcount;++i) (*receipt)->page[i]=p->page_host[i];
    }
    else b04_p2_atomic_add(&t14_v3_skip[0],1);
    return 0;
}
static void t14_v3_compare(const B04D2V3Plan *p,T14V3Receipt *ref)
{
    if (!ref) return;
    int bad=!p->guard_ok;
    for (unsigned i=0;!bad && i<p->qcount;++i) {
        if (ref->page[i]!=p->page_host[i] || !!p->used[i]!=(ref->page[i]!=NULL)) bad=1;
    }
    if (bad) b04_p2_atomic_add(&t14_v3_bad,1);
    b04_p2_atomic_add(&t14_v3_verify,1);
    free(ref);
}
static void t14_v3_report(void)
{
    if (!t14_v3_mode) return;
    char line[240];
    snprintf(line,sizeof(line),"T14_V3 mode=%u attempts=%u eligible=%u checked=%u bad=%u page_hits=%u page_checks=%u "
        "skip=alloc:%u,shape:%u,step:%u,span:%u,guest:%u,host:%u",
        t14_v3_mode,b04_p2_atomic_add(&t14_v3_attempt,0),b04_p2_atomic_add(&t14_v3_pass,0),
        b04_p2_atomic_add(&t14_v3_verify,0),b04_p2_atomic_add(&t14_v3_bad,0),
        b04_p2_atomic_add(&t14_v3_pages,0),b04_p2_atomic_add(&t14_v3_tested,0),
        b04_p2_atomic_add(t14_v3_skip,0),b04_p2_atomic_add(t14_v3_skip+1,0),
        b04_p2_atomic_add(t14_v3_skip+2,0),b04_p2_atomic_add(t14_v3_skip+3,0),
        b04_p2_atomic_add(t14_v3_skip+4,0),b04_p2_atomic_add(t14_v3_skip+5,0));
    t08_emit(line);
}
