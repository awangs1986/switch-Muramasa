/* Included from b04_probe.c. Only the T08 FILL wrapper calls this path.
 * Zero the real destination once. Verification executes the reference once
 * and compares it with a private predicted register/scratch image. */
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
#include "s25_stack.h"

static unsigned b04_s25_stack;
typedef struct {
    volatile uint32_t tried, taken, prefix, checked, regs, scratch, data;
    volatile uint64_t bytes;
} S25Stats;
static S25Stats s25_stats[2];
static const uint8_t s25_zero[S25_LIMIT];

static inline void s25_registers(const S25Plan *p, B04CpuState *c)
{
    c->r_ebp=c->r_seh_ebp=p->inner_sp-36u;
    c->r_esp=p->sp+4u;
    c->r_eax=p->dst;
    c->r_ecx=p->tail?0u:p->body;
    c->r_edx=p->tail;
    memset(&c->r_xmm[0],0,sizeof c->r_xmm[0]);
    c->r_insn_pc=0x004e6248u;
}

static B04_NOINLINE void s25_verify(void (*original)(void), const S25Plan *p,
                 B04CpuState *c, uint32_t *scratch, uint8_t *dest, S25Stats *st)
{
    B04CpuState predicted;
    uint32_t words[S25_WORDS];
    /* Do not compare platform TLS storage or rely on padding copies made
     * by a struct assignment. Only this guest thread uses its CPU state. */
    const size_t first=offsetof(B04CpuState,r_eflags);
    memcpy((uint8_t*)&predicted+first,(const uint8_t*)c+first,sizeof predicted-first);
    memcpy(words,scratch,sizeof words);
    s25_stack_effect(p,words,c->r_ebp,c->r_edi);
    s25_registers(p,&predicted);
    original();
    if(memcmp((const uint8_t*)&predicted+first,(const uint8_t*)c+first,sizeof predicted-first))
        b04_p2_atomic_add(&st->regs,1u);
    if(memcmp(words,scratch,sizeof words))b04_p2_atomic_add(&st->scratch,1u);
    if(memcmp(s25_zero,dest,p->len))b04_p2_atomic_add(&st->data,1u);
    b04_p2_atomic_add(&st->checked,1u);
}

static int b04_s25_fill(void (*original)(void))
{
    B04CpuState *c=B04_CPU_PIN();
    unsigned tid=(unsigned)c->r_thread_id;
    if((tid!=3 && tid!=4) || !s9_safe() || c->r_eip || c->r_df ||
       (b04_t08_flags&(T08_ABI|T08_VERIFY|T08_MEASURE))!=T08_ABI ||
       b04_pc_mode!=1 || t14_bulk_mode!=T14_ADD_NATIVE ||
       g_iat_watch_enabled!=2 || b04_s25_stack<1 || b04_s25_stack>2)return 0;
    T08Stack *s=&t08_stacks[tid];
    uint32_t sp=c->r_esp;
    S25Stats *st=&s25_stats[tid-3];
    b04_p2_atomic_add(&st->tried,1u);
    if(!s->ptr || s->size<S25_DEPTH+16u || (sp&3u) || sp-s->va<S25_DEPTH ||
       sp-s->va>s->size-16u || s->size>UINT32_MAX-s->va)return 0;
    uint32_t *args=(uint32_t *)(void *)(s->ptr+(sp-s->va));
    if((args[2]&255u) || args[3]<256u || args[3]>S25_LIMIT || args[1]<sp+16u ||
       (g_iat_watch_slot>=s->va && g_iat_watch_slot-s->va<s->size))return 0;
    S25Plan p;
    if(!s25_prepare(&p,s->va,s->size,sp,args[1],args[2],args[3],c->r_df,b04_read32(0x5dcfe4u)))
        return 0;
    uint8_t *dest=s->ptr+(p.dst-s->va);
    uint32_t *scratch=args-S25_WORDS;
#if defined(B04_GPU)
    if(t15_in_blit_capture)return 0;
    uint32_t va=atomic_load_explicit(&b04_t15_resident_va,memory_order_acquire);
    if(va && (p.dst<=va ? va-p.dst<p.len : p.dst-va<T15_CANVAS_BYTES))return 0;
#endif
    b04_p2_atomic_add(&st->taken,1u);
    if(p.lead)b04_p2_atomic_add(&st->prefix,1u);
    t08_add(&st->bytes,p.len);
    if(b04_s25_stack==2u){
        s25_verify(original,&p,c,scratch,dest,st);
        return 1;
    }
#if defined(B04_GPU)
    /* Preserve the zero-block kernel's coherence checks. A registered
     * thread stack cannot be an immutable source or a resident canvas. */
    b04_t15_check_span_va(p.aligned,p.body,T15_SYNC_CLEAR);
    b04_t15_bump_gen_va(p.aligned,p.body);
#endif
    s25_stack_effect(&p,scratch,c->r_ebp,c->r_edi);
    memset(dest,0,p.len);
    s25_registers(&p,c);
    b04_live_pc[tid]=c->r_insn_pc;
    return 1;
}

static void s25_finish(void)
{
    if(!b04_s25_stack)return;
    for(unsigned i=0;i<2;i++){
        const S25Stats *p=s25_stats+i;
        char line[236];
#define S25_R(k) ((unsigned)__atomic_load_n(&p->k,__ATOMIC_ACQUIRE))
        snprintf(line,sizeof line,
            "S25_STACK%u mode=%u tried=%u taken=%u prefix=%u checked=%u regs=%u scratch=%u data=%u bytes=%llu",
            i+3u,b04_s25_stack,S25_R(tried),S25_R(taken),S25_R(prefix),S25_R(checked),
            S25_R(regs),S25_R(scratch),S25_R(data),
            (unsigned long long)__atomic_load_n(&p->bytes,__ATOMIC_ACQUIRE));
#undef S25_R
        b04_sw_evidence(line);
    }
}
#else
#define s25_finish() ((void)0)
#endif
