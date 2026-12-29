#include "s14_e2.h"
static unsigned s14_mode,s14_self;
static volatile uint32_t s14_rows,s14_bad,s14_checked;
static volatile uint64_t s14_bytes;

static void s14_start(void)
{
    s14_mode=t14_switch_mode("sdmc:/muramasa/b04-s14.txt","B04_S14");
    if(s14_mode==2u)s14_self=(unsigned)s14_selftest();
}

/* The oracle owns the visible output in verify. No static scratch buffer,
 * guest address, cross-row ordering change, or worker hand-off. */
static void s14_verify_row(uint8_t *d,const uint8_t *s,uint32_t n,uint16_t a)
{
    uint8_t check[512];
    int bad=0;
    while(n){
        uint32_t take=n>sizeof check?(uint32_t)sizeof check:n;
        memcpy(check,d,take);
        s14_blend(check,s,take,a);
        for(uint32_t i=0;i<take;i++)d[i]=s14_ref(d[i],s[i],a);
        if(memcmp(check,d,take))bad=1;
        n-=take;d+=take;s+=take;
    }
    b04_p2_atomic_add(&s14_checked,1u);
    if(bad)b04_p2_atomic_add(&s14_bad,1u);
}

static void s14_finish(void)
{
    if(!s14_mode)return;
    char line[180];
#if defined(B04_BLIT_NEON)
    const unsigned neon=1u;
#else
    const unsigned neon=0u;
#endif
    snprintf(line,sizeof line,"S14_E2 mode=%u neon=%u rows=%u bytes=%llu checked=%u bad=%u self=%u",
        s14_mode,neon,b04_p2_atomic_add(&s14_rows,0),(unsigned long long)t08_add(&s14_bytes,0),
        b04_p2_atomic_add(&s14_checked,0),b04_p2_atomic_add(&s14_bad,0),s14_self);
    b04_sw_evidence(line);
}
