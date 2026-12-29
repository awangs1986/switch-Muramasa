/* Stage 29: two independent, exact-site shortcuts. No cross-call data
 * cache. Thread 3 owns the diagnostic row and the stack cursor. Do not
 * change script calls, input or wait functions. One original iteration
 * always follows a prefix. */
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
#include "s29_prefix.h"
unsigned b04_s29_flags;
typedef struct {
    volatile uint32_t tried,taken,checked,bad;
    volatile uint64_t bytes;
    uint32_t active,last,expect,saved_sp,base,size,node,value;
} S29Probe;
static S29Probe s29f,s29s;

static int s29_guard(uint32_t sp,uint32_t stack_bytes)
{
    if(b04_thread_id!=3 || !s9_safe() || g_pc || g_df ||
       b04_pc_mode!=1 || b04_verify_mem || g_iat_watch_enabled!=2 ||
       (b04_t08_flags&(T08_ABI|T08_VERIFY|T08_MEASURE))!=T08_ABI)return 0;
    const T08Stack *s=&t08_stacks[3];
    if(!s->ptr || !s->va || (sp&3u) || s->size<stack_bytes ||
       s->size>UINT32_MAX-s->va || sp<s->va || sp-s->va>s->size-stack_bytes ||
       (g_iat_watch_slot>=s->va && g_iat_watch_slot-s->va<s->size))return 0;
#if defined(B04_GPU)
    if(t15_in_blit_capture)return 0;
#endif
    return 1;
}

/* This is used only for a single contiguous, currently live guest
 * allocation. Exclude stack/native alias, IAT watch and resident image.
 * The raw pointers never survive the call. */
static uint8_t *s29_span(uint32_t va,uint32_t n,unsigned write)
{
    const T08Stack *s=&t08_stacks[3];
    if(!n || va<B04_GUEST_HEAP_BASE || va-B04_GUEST_HEAP_BASE>=B04_GUEST_HEAP_SIZE ||
       n>B04_GUEST_HEAP_SIZE-(va-B04_GUEST_HEAP_BASE) ||
       !s29_disjoint(va,n,s->va,s->size) ||
       (g_iat_watch_slot>=va && g_iat_watch_slot-va<n))return NULL;
#if defined(B04_GPU)
    uint32_t canvas=atomic_load_explicit(&b04_t15_resident_va,memory_order_acquire);
    if(canvas && !s29_disjoint(va,n,canvas,T15_CANVAS_BYTES))return NULL;
#endif
    GuestHeapAlloc *a=find_alloc_by_guest(va,n);
    if(!a || !a->active || !a->native_ptr || (write && a->t15_immutable_img) ||
       a->guest_size<n || va-a->guest_va>a->guest_size-n)return NULL;
    uint8_t *p=(uint8_t*)a->native_ptr+(va-a->guest_va);
    if(s9_alias(p,n,s->ptr,s->size) || b04_mem8_ptr(va)!=p ||
       b04_mem8_ptr(va+n-1u)!=p+n-1u)return NULL;
    return p;
}

/* Only follow the unquoted fall-through to 0x47323C. Observe every
 * original invocation during verify. In native mode change only the
 * private cursor, immediately before the final original line scan. */
static uint32_t s29_plain(uint32_t cur,uint32_t p)
{
    if(!s29_scan || b04_thread_id!=3 || g_insn_pc!=0x47323cu ||
       g_expected_ret!=0x473248u)return p;
    S29Probe *v=&s29s;
    uint32_t sp=g_esp;
    if(__atomic_load_n(&v->active,__ATOMIC_ACQUIRE)){
        if(p!=v->expect || g_esi!=p || sp!=v->saved_sp || g_ebx || cur!=sp+0x11cu){
            b04_p2_atomic_add(&v->bad,1u);
            __atomic_store_n(&v->active,0u,__ATOMIC_RELEASE);
        }else if(p==v->last){
            __atomic_store_n(&v->active,0u,__ATOMIC_RELEASE);
            b04_p2_atomic_add(&v->checked,1u);
        }else v->expect++;
        return p;
    }
    if(!p || p!=g_esi || g_ebx || cur!=sp+0x11cu || !s29_guard(sp,0x120u) ||
       b04_read32(sp)!=0x473248u)return p;
    b04_p2_atomic_add(&v->tried,1u);
    uint32_t avail=b04_blit_avail(p);
    if(avail>8192u)avail=8192u;
    if(avail<3u)return p;
    const uint8_t *src=s29_span(p,avail,0);
    if(!src)return p;
    uint32_t n=s29_include_prefix(src,avail);
    if(n<3u)return p;
    b04_p2_atomic_add(&v->taken,1u);
    t08_add(&v->bytes,n);
    if(s29_scan==2u){
        __atomic_store_n(&v->active,1u,__ATOMIC_RELEASE);v->expect=p+1u;v->last=p+n;v->saved_sp=sp;
        return p;
    }
    b04_write32(cur,p+n);
    return p+n;
}

/* 0x472906. Every iteration reloads the pointer at node+4, then writes
 * precisely one flag. Exclude descriptor aliases and do not cache a
 * pointer across calls. The last iteration is always the lifted one. */
uint32_t b04_s29_arm(uint32_t node,uint32_t n,uint32_t value,uint32_t sp)
{
    if(!b04_s29_flags || b04_thread_id!=3 || !s29_guard(sp,32u) ||
       n<64u || n>0x2000000u || value>1u || (node&3u) ||
       g_insn_pc!=0x472902u || g_eax!=0u)return 0;
    S29Probe *v=&s29f;
    b04_p2_atomic_add(&v->tried,1u);
    uint8_t *desc=s29_span(node,0x110u,0);
    if(!desc || ((uintptr_t)desc&3u) || b04_read32(node)!=n)return 0;
    const volatile uint32_t *slot=(const volatile uint32_t *)(const void *)(desc+4u);
    uint32_t dst=*slot;
    if(!s29_disjoint(node,0x110u,dst,n))return 0;
    uint8_t *data=s29_span(dst,n,1);
    if(!data || s9_alias(desc,0x110u,data,n) || *slot!=dst)return 0;
    if(__atomic_load_n(&v->active,__ATOMIC_ACQUIRE)){b04_p2_atomic_add(&v->bad,1u);return 0;}
    if(b04_s29_flags==2u){
        __atomic_store_n(&v->active,1u,__ATOMIC_RELEASE);v->saved_sp=sp;v->base=dst;v->size=n;v->node=node;v->value=value;
        b04_p2_atomic_add(&v->taken,1u);
        t08_add(&v->bytes,n-1u);
        return 0;
    }
    B04_SET_PC(0x00472906u);
    uint32_t done=s29_flags_prefix(slot,dst,data,n,(uint8_t)value);
    if(done){
        b04_p2_atomic_add(&v->taken,1u);
        t08_add(&v->bytes,done);
    }
    if(done!=n-1u)b04_p2_atomic_add(&v->bad,1u);
    return done;
}
void b04_s29_done(uint32_t node,uint32_t n,uint32_t end,uint32_t addr,uint32_t value,uint32_t sp)
{
    if(b04_thread_id!=3 || b04_s29_flags!=2u || !__atomic_load_n(&s29f.active,__ATOMIC_ACQUIRE))return;
    S29Probe *v=&s29f;
    __atomic_store_n(&v->active,0u,__ATOMIC_RELEASE);
    uint8_t *data=NULL;
    if(sp==v->saved_sp && end==n && n==v->size && node==v->node &&
       addr==v->base && value==v->value && s29_guard(sp,32u) &&
       b04_read32(node+4u)==addr && b04_read32(node)==n)
        data=s29_span(addr,n,1);
    unsigned bad=data==NULL;
    if(data)for(uint32_t i=0;i<n;i++)bad|=data[i]!=(uint8_t)value;
    if(bad)b04_p2_atomic_add(&v->bad,1u);
    b04_p2_atomic_add(&v->checked,1u);
}
static void s29_start(void)
{
    s29_scan=t14_switch_mode("sdmc:/muramasa/b04-s29-scan.txt",NULL);
    b04_s29_flags=t14_switch_mode("sdmc:/muramasa/b04-s29-flags.txt",NULL);
    if(s29_scan>2)s29_scan=0;
    if(b04_s29_flags>2)b04_s29_flags=0;
}
static void s29_finish(void)
{
    for(unsigned k=0;k<2;k++){
        S29Probe *v=k?&s29s:&s29f;
        unsigned mode=k?s29_scan:b04_s29_flags;
        if(!mode)continue;
        char line[218];
#define S29_R(member) ((unsigned)__atomic_load_n(&v->member,__ATOMIC_ACQUIRE))
        snprintf(line,sizeof line,
          "S29_%s mode=%u tried=%u taken=%u bytes=%llu checked=%u bad=%u active=%u",
          k?"SCAN":"FLAGS",mode,S29_R(tried),S29_R(taken),
          (unsigned long long)__atomic_load_n(&v->bytes,__ATOMIC_ACQUIRE),
          S29_R(checked),S29_R(bad),S29_R(active));
#undef S29_R
        b04_sw_evidence(line);
    }
}
#else
#define s29_start() ((void)0)
#define s29_finish() ((void)0)
#endif
