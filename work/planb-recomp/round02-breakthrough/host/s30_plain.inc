/* Stage 30. Reuse the Stage 29 thread, stack and allocation guards.
 * Private temporary state is used only in verify mode. No writes to script
 * strings, flags or nodes are performed by the prefix finder. */
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
#include "s30_plain.h"
unsigned b04_s30_mode;
static S29Probe s30_sites[S30_N];

/* kind 0: EAX is the byte being normalized.
 * kind 1: ESI is the source, EBX advances with it.
 * kind 2: ESI is quoted source, EBP is the live context.
 * These entry points are internal to the lifted compilation unit. */
uint32_t b04_s30_step(unsigned kind,uint32_t va,uint32_t aux,uint32_t sp)
{
    static const uint32_t pcs[S30_N]={0x475350u,0x47541au,0x474980u};
    if(kind>=S30_N || !b04_s30_mode || b04_thread_id!=3 ||
       g_insn_pc!=pcs[kind])return 0;
    S29Probe *v=&s30_sites[kind];
    if(__atomic_load_n(&v->active,__ATOMIC_ACQUIRE)){
        if(v->expect!=va || sp!=v->saved_sp ||
           (kind==S30_LINE && aux!=v->base+(va-v->node)) ||
           (kind==S30_QUOTED && aux!=v->base)){
            b04_p2_atomic_add(&v->bad,1u);
            __atomic_store_n(&v->active,0u,__ATOMIC_RELEASE);
        }else if(va==v->last){
            __atomic_store_n(&v->active,0u,__ATOMIC_RELEASE);
            b04_p2_atomic_add(&v->checked,1u);
        }else v->expect++;
        return 0;
    }
    if(!va || !s29_guard(sp,0x20u))return 0;
    if(kind==S30_LINE && (b04_read32(sp+0x10u)!=0u || b04_read32(sp+0x14u)!=va))
        return 0;
    if(kind==S30_QUOTED && (g_ebx!=UINT32_MAX || b04_read32(sp+0x10u)!=va ||
                           b04_read32(sp+0x18u)!=UINT32_MAX))return 0;
    b04_p2_atomic_add(&v->tried,1u);
    uint32_t n=b04_blit_avail(va);
    if(n>32768u)n=32768u;
    if(kind==S30_QUOTED){
        /* Stop on any remap table, even if no key appears to match. */
        const uint8_t *obj=s29_span(aux,0x1e8cu,0);
        if(!obj)return 0;
        uint32_t end,first;
        memcpy(&end,obj+0xdf8u,sizeof end);
        memcpy(&first,obj+0xe8cu,sizeof first);
        if(first || end<=4u || va>=end-4u)return 0;
        if(n>end-4u-va)n=end-4u-va;
    }
    if(n<5u || (kind==S30_LINE && aux>UINT32_MAX-n))return 0;
    const uint8_t *src=s29_span(va,n,0);
    if(!src)return 0;
    const uint32_t advance=s30_plain_count(kind,src,n);
    if(!advance)return 0;
    b04_p2_atomic_add(&v->taken,1u);
    t08_add(&v->bytes,advance);
    if(b04_s30_mode==2u){
        v->expect=va+1u;v->last=va+advance;
        v->saved_sp=sp;v->base=aux;v->node=va;
        __atomic_store_n(&v->active,1u,__ATOMIC_RELEASE);
        return 0;
    }
    return advance;
}

static void s30_start(void)
{
    b04_s30_mode=t14_switch_mode("sdmc:/muramasa/b04-s30.txt",NULL);
    if(b04_s30_mode>2u)b04_s30_mode=0u;
}
static void s30_finish(void)
{
    if(!b04_s30_mode)return;
    for(unsigned i=0;i<S30_N;i++){
        const S29Probe *v=&s30_sites[i];
        char line[208];
#define S30_R(m) ((unsigned)__atomic_load_n(&v->m,__ATOMIC_ACQUIRE))
        snprintf(line,sizeof line,
                "S30_SITE%u mode=%u tried=%u taken=%u bytes=%llu checked=%u bad=%u active=%u",
                i,b04_s30_mode,S30_R(tried),S30_R(taken),
                (unsigned long long)__atomic_load_n(&v->bytes,__ATOMIC_ACQUIRE),
                S30_R(checked),S30_R(bad),S30_R(active));
#undef S30_R
        b04_sw_evidence(line);
    }
}
#else
#define s30_start() ((void)0)
#define s30_finish() ((void)0)
#endif
