/* Use the T08 FILL wrapper only, with S25 and S28 independently off.
 * No memoization, skipped polls, delayed writes or persistent guest
 * pointers. The normal bulk kernel and the original T15 checks remain. */
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
#include "s28_script_fill.h"
unsigned b04_fill_enabled;
static unsigned s28_mode;
static S25Stats s28_stats;
static volatile uint32_t s28_high;

static int s28_script_clear(void (*original)(void))
{
    B04CpuState *c=B04_CPU_PIN();
    if(c->r_thread_id!=4 || c->r_insn_pc!=0x405250u || c->r_expected_ret!=S28_RETURN)
        return 0;
    b04_p2_atomic_add(&s28_stats.tried,1u);
    if(!s9_safe() || c->r_df || c->r_eip ||
       (b04_t08_flags&(T08_ABI|T08_VERIFY|T08_MEASURE))!=T08_ABI ||
       b04_pc_mode!=1 || t14_bulk_mode!=T14_ADD_NATIVE || g_iat_watch_enabled!=2 ||
       s28_mode<1 || s28_mode>2)return 0;
    T08Stack *s=&t08_stacks[4];
    uint32_t sp=c->r_esp;
    if(!s->ptr || !s->va || (sp&3u) || s->size<S25_DEPTH+16u ||
       s->size>UINT32_MAX-s->va || sp<s->va || sp-s->va<S25_DEPTH ||
       sp-s->va>s->size-16u || (g_iat_watch_slot>=s->va && g_iat_watch_slot-s->va<s->size))
        return 0;
    uint32_t *args=(uint32_t *)(void *)(s->ptr+(sp-s->va));
    uint32_t target=args[1],ctxt=c->r_esi;
    if(args[0]!=S28_RETURN || target!=c->r_eax || args[2] || args[3]!=S28_BUF ||
       ctxt<B04_GUEST_HEAP_BASE || ctxt-B04_GUEST_HEAP_BASE>=B04_GUEST_HEAP_SIZE ||
       S28_OFFSET+S28_BUF>B04_GUEST_HEAP_SIZE-(ctxt-B04_GUEST_HEAP_BASE) ||
       target!=ctxt+S28_OFFSET || !b04_read32(0x5dcfe4u))return 0;
    GuestHeapAlloc *a=find_alloc_by_guest(ctxt,S28_OFFSET+S28_BUF);
    if(!a || !a->active || !a->native_ptr || a->t15_immutable_img)return 0;
    S25Plan p;
    if(!s28_prepare(&p,sp,a->guest_va,a->guest_size,ctxt,target,args[2],args[3],args[0]))
        return 0;
    if((g_iat_watch_slot>=target && g_iat_watch_slot-target<S28_BUF) ||
       (target<s->va+s->size && s->va<target+S28_BUF))return 0;
    uint8_t *data=(uint8_t *)a->native_ptr+(target-a->guest_va);
    if(s9_alias(data,S28_BUF,s->ptr,s->size))return 0;
#if defined(B04_GPU)
    if(t15_in_blit_capture)return 0;
    uint32_t va=atomic_load_explicit(&b04_t15_resident_va,memory_order_acquire);
    if(va && (target<=va ? va-target<S28_BUF : target-va<T15_CANVAS_BYTES))return 0;
#endif
    uint32_t *scratch=args-S25_WORDS;
    b04_p2_atomic_add(&s28_stats.taken,1u);
    if(p.lead)b04_p2_atomic_add(&s28_stats.prefix,1u);
    if(target>=0x80000000u)b04_p2_atomic_add(&s28_high,1u);
    t08_add(&s28_stats.bytes,S28_BUF);
    if(s28_mode==2u){
        s25_verify(original,&p,c,scratch,data,&s28_stats);
        return 1;
    }
    /* After the first store never fall back to the lifted routine.
     * Preserve prefix -> T15/SSE body -> tail including the same guest
     * pointer accessors and the bulk kernel's own mapping checks. */
    if(p.lead)memset((void*)XBOX_PTR(target),0,p.lead);
#if defined(B04_GPU)
    b04_t15_check_span_va(p.aligned,p.body,T15_SYNC_CLEAR);
    b04_t15_bump_gen_va(p.aligned,p.body);
#endif
    t14_clear_blocks(p.aligned,p.body>>7,128u);
    if(p.tail)memset((void*)XBOX_PTR(p.aligned+p.body),0,p.tail);
    s25_stack_effect(&p,scratch,c->r_ebp,c->r_edi);
    s25_registers(&p,c);
    b04_live_pc[4]=c->r_insn_pc;
    return 1;
}

int b04_special_fill(void (*original)(void))
{
    if(s28_mode && s28_script_clear(original))return 1;
    return b04_s25_stack && b04_s25_fill(original);
}

static void s28_finish(void)
{
    if(!s28_mode)return;
    char line[248];
#define S28_R(x) ((unsigned)__atomic_load_n(&s28_stats.x,__ATOMIC_ACQUIRE))
    snprintf(line,sizeof line,
        "S28_FILL mode=%u tried=%u taken=%u prefix=%u high=%u checked=%u regs=%u scratch=%u data=%u bytes=%llu",
        s28_mode,S28_R(tried),S28_R(taken),S28_R(prefix),
        (unsigned)__atomic_load_n(&s28_high,__ATOMIC_ACQUIRE),
        S28_R(checked),S28_R(regs),S28_R(scratch),S28_R(data),
        (unsigned long long)__atomic_load_n(&s28_stats.bytes,__ATOMIC_ACQUIRE));
#undef S28_R
    b04_sw_evidence(line);
}
#else
#define s28_finish() ((void)0)
#endif
